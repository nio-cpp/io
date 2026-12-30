#pragma once

#include <atomic>
#include <condition_variable>
#include <coroutine>
#include <cstddef>
#include <exception>
#include <expected>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>
#include <type_traits>
#include <utility>

#include "nio/core/compat/anyany.hpp"
#include "nio/core/invariant.hpp"
#include "nio/core/scope_exit.hpp"
#include "nio/core/sync/mpmc_queue.hpp"
#include "nio/core/unreachable.hpp"
#include "nio/io/base/mutex.hpp"
#include "nio/io/base/oneshot.hpp"
#include "nio/io/cancel_scope.hpp"
#include "nio/io/concepts.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/tasks.hpp"
#include "nio/io/timeout.hpp"
#include "nio/io/timer_queue.hpp"

namespace nio::io
{

struct blocking_pool_settings_t
{
    // started with the pool, live until it stops
    std::size_t min_threads = 1;
    // extra threads start while every thread is busy; past it works are queued
    std::size_t max_threads = 1;
    // a thread above min_threads ends after it idles that long
    io::timeout_t idle_timeout = io::timeout_t::infinity;
};

struct blocking_pool;

namespace details
{
    template <typename F>
    inline constexpr bool takes_stop_token = std::is_invocable_v<F, std::stop_token>;

    template <typename F>
    using blocking_result_t = typename std::conditional_t<takes_stop_token<F>, std::invoke_result<F, std::stop_token>, std::invoke_result<F>>::type;

    template <typename T>
    struct blocking_expected
    {
        using type = std::expected<T, io::errc>;

        static type from(type r)
        {
            return r;
        }
    };

    template <typename T>
    struct blocking_expected<std::expected<T, io::errc>>
    {
        using type = std::expected<T, io::errc>;

        static type from(std::expected<std::expected<T, io::errc>, io::errc> r)
        {
            return std::move(r).and_then(std::identity {});
        }
    };

    template <typename F>
    using blocking_expected_t = typename blocking_expected<io::details::blocking_result_t<F>>::type;

    using blocking_work_t = aa::any_with<aa::call<void()>, aa::move>;

    // Destroyed uncalled when the pool stops, so the wait gets io::errc::cancelled
    template <typename F>
    struct blocking_call
    {
        using value_type = io::details::blocking_result_t<F>;
        using result_type = std::expected<value_type, std::exception_ptr>;

        F f;
        io::oneshot_sender<result_type> sender;
        std::stop_token stop;

        void operator()()
        {
            (void) std::move(sender).send(call());
        }

    private:
        result_type call()
        {
            try {
                return std::expected<void, std::exception_ptr> {}.transform([&] {
                    return invoke();
                });
            } catch (...) {
                return std::unexpected(std::current_exception());
            }
        }

        value_type invoke()
        {
            if constexpr (io::details::takes_stop_token<F>) {
                return std::move(f)(stop);
            } else {
                return std::move(f)();
            }
        }
    };
}

/*
A wait ended by its scope leaves the work running: wait() again gets the result

    auto done = co_await job.wait(e).with_timeout(1s);
    if (!done)
        done = co_await job.wait(e);
*/
template <typename T>
struct blocking_job
{
    using result_type = std::expected<T, std::exception_ptr>;

    // NOTE: one wait at a time, none after the one that got the result
    template <io::executor_like Executor>
    io::task<typename io::details::blocking_expected<T>::type> wait(Executor& e)
    {
        std::expected<result_type, io::errc> got = co_await result.wait(e);
        if (!got) {
            co_return std::unexpected(got.error());
        }
        if (!got->has_value()) {
            std::rethrow_exception(got->error());
        }
        co_return io::details::blocking_expected<T>::from(std::move(*got).transform_error([](std::exception_ptr) -> io::errc {
            core::unreachable();
        }));
    }

    // without the result and its exception
    template <io::executor_like Executor>
    io::task<std::expected<void, io::errc>> wait_end(Executor& e)
    {
        const auto got = co_await result.wait(e);
        co_return got.transform([](const result_type&) {});
    }

    bool finished()
    {
        return result.finished();
    }

    // through the std::stop_token of the work, if it takes one
    void request_stop()
    {
        stop.request_stop();
    }

    io::oneshot<result_type> result;
    std::stop_source stop;
};

/*
Threads for blocking calls, so the executor goes on meanwhile.
NOTE: stop or destroy it before the executors that wait in it
*/
struct blocking_pool
{
    explicit blocking_pool(io::blocking_pool_settings_t settings = {});

    blocking_pool(blocking_pool&&) = delete;
    blocking_pool& operator=(blocking_pool&&) = delete;

    // stop(io::timeout_t::infinity)
    ~blocking_pool();

    /*
    io::errc::cancelled if the pool stops first; a std::expected<T, io::errc> of `f` is not nested.
    NOTE: `f` may outlive a cancelled wait, so it must not refer to the frame; its std::stop_token parameter, if any, is
    asked to stop then
    */
    template <io::executor_like Executor, typename F>
    io::task<io::details::blocking_expected_t<F>> run(Executor& e, F f);

    // The wait ending before `f` does keeps `mutex` until `f` ends
    template <io::executor_like Executor, typename F>
    io::task<io::details::blocking_expected_t<F>> run(io::basic_mutex<Executor>& mutex, F f);

    // NOTE: `f` may outlive the job, so it must not refer to the frame
    template <typename F>
    io::blocking_job<io::details::blocking_result_t<F>> submit(F f);

    // false if the running works have not ended within `timeout`
    // NOTE: not from a thread of the pool
    bool stop(io::timeout_t timeout);

private:
    // A stopped pool destroys `w`
    void push(io::details::blocking_work_t w) noexcept;

    void start_thread_locked();
    void work_loop();
    bool may_end_idle();
    bool try_end_idle();

    io::blocking_pool_settings_t settings_;
    core::mpmc_queue<io::details::blocking_work_t> queue_;
    std::mutex mutex_;
    std::condition_variable threads_ended_;
    // under mutex_
    std::size_t threads_ = 0;
};

namespace details
{
    template <io::executor_like Executor, typename T>
    io::bg_task release_after(Executor& e, io::blocking_job<T> job, typename io::basic_mutex<Executor>::holder /*released at the end*/)
    {
        (void) co_await job.wait_end(e);
    }
}

template <typename F>
io::blocking_job<io::details::blocking_result_t<F>> blocking_pool::submit(F f)
{
    using call_t = io::details::blocking_call<F>;
    io::blocking_job<typename call_t::value_type> job;
    push(call_t { .f = std::move(f), .sender = job.result.take_sender(), .stop = job.stop.get_token() });
    return job;
}

template <io::executor_like Executor, typename F>
io::task<io::details::blocking_expected_t<F>> blocking_pool::run(Executor& e, F f)
{
    auto job = submit(std::move(f));
    // the wait may end before `f` does
    NIO_ON_SCOPE_EXIT
    {
        job.request_stop();
    };
    co_return co_await job.wait(e);
}

template <io::executor_like Executor, typename F>
io::task<io::details::blocking_expected_t<F>> blocking_pool::run(io::basic_mutex<Executor>& mutex, F f)
{
    Executor& e = mutex.executor();
    io::errc ec = io::errc::ok;
    auto held = co_await mutex.acquire(ec);
    if (ec != io::errc::ok) {
        co_return std::unexpected(ec);
    }
    auto job = submit(std::move(f));
    auto done = co_await job.wait(e);
    if (!job.finished()) {
        job.request_stop();
        io::details::release_after(e, std::move(job), std::move(held));
    }
    co_return done;
}

}
