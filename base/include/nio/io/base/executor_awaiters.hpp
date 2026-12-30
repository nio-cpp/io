#pragma once

#include <concepts>

#include <nio/core/invariant.hpp>
#include <nio/io/cancel_scope.hpp>
#include <nio/io/errc.hpp>
#include <nio/io/executor_like.hpp>
#include <nio/io/task_node.hpp>
#include <nio/io/tasks.hpp>
#include <nio/io/timer_queue.hpp>

namespace nio::io
{

namespace details
{
    struct jump_or_throw_cancel
    {
        // a jump fails only when the executor stops
        void operator()(io::errc ec)
        {
            if (ec != io::errc::ok) {
                throw io::cancelled { io::cancel_reason_e::stopping_executor };
            }
        }
    };

    struct jump_return_bool
    {
        bool operator()(io::errc ec)
        {
            return ec == io::errc::ok;
        }
    };

    struct jump_return_errc
    {
        io::errc operator()(io::errc ec)
        {
            return ec;
        }
    };

    struct jump_return_void
    {
        void operator()(io::errc)
        {
        }
    };
}

template <io::executor_like Executor, typename F>
    requires std::is_invocable_v<F, errc>
struct [[nodiscard("co_await this!")]] jump_on_and
{
    // waits for nothing but the executor
    using io_cancellable = void;

    Executor& e;
    task_node node;
    F f;

    jump_on_and(Executor& e, F f)
        : e(e)
        , f(std::move(f))
    {
    }

    jump_on_and(Executor& e)
        requires std::is_default_constructible_v<F>
        : e(e)
    {
    }

    bool await_ready() const noexcept
    {
        return false;
    }

    void await_suspend(std::coroutine_handle<> waiter) noexcept
    {
        node = io::task_node {
            .task = waiter
        };
        e.attach(&node);
    }

    [[nodiscard]] decltype(auto) await_resume()
    {
        return f(node.status);
    }
};

template <io::executor_like E>
using jump_on_or_throw_cancel = jump_on_and<E, details::jump_or_throw_cancel>;
template <io::executor_like E>
using jump_on_return_bool = jump_on_and<E, details::jump_return_bool>;
template <io::executor_like E>
using jump_on_return_errc = jump_on_and<E, details::jump_return_errc>;
template <io::executor_like E>
using jump_on_return_void = jump_on_and<E, details::jump_return_void>;

template <io::executor_like E>
struct [[nodiscard("co_await this!")]] deadpill_pusher
{
    using io_cancellable = void;

    E& exec;

    io::task_node pill = io::task_node::deadpill();
    io::task_node this_node {};

    static bool await_ready() noexcept
    {
        return false;
    }

    void await_suspend(std::coroutine_handle<> handle)
    {
        pill.next = &this_node;
        this_node.task = handle;
        // in one push, so that the executor cannot stop and be destroyed between the pill and this task
        exec.push_list(&pill, &this_node);
    }

    void await_resume() noexcept
    {
        assert(this_node.status == io::errc::stopping_executor);
    }
};

//////////////////////////////// TIMERS ////////////////////////////////

template <io::executor_like E>
struct [[nodiscard("co_await this!")]] executor_timer
{
    using io_cancellable = void;

    executor_timer(E& e, std::chrono::steady_clock::time_point deadline);
    // NOTE: move only before it is awaited
    executor_timer(executor_timer&&) = default;
    ~executor_timer();

    bool await_ready() const noexcept
    {
        return false;
    }

    template <typename P>
    void await_suspend(std::coroutine_handle<P> waiter);
    io::errc await_resume();

private:
    void wake(io::errc status);

    E& e_;
    std::chrono::steady_clock::time_point deadline_;
    io::task_node task_node_;
    io::timer_node timer_node_;
    io::scope_timer<E> scope_timer_;

    bool awaited = false;
};

template <io::executor_like E>
executor_timer<E>::executor_timer(E& e, std::chrono::steady_clock::time_point deadline)
    : e_(e)
    , deadline_(deadline)
{
}

template <io::executor_like E>
executor_timer<E>::~executor_timer()
{
    if (timer_node_.is_linked()) {
        e_.timer_cancel(timer_node_);
    }
}

template <io::executor_like E>
template <typename P>
void executor_timer<E>::await_suspend(std::coroutine_handle<P> waiter)
{
    NIO_INVARIANT_MSG("executor_timer is awaited by one coroutine at a time", !awaited);
    task_node_.task = waiter;
    awaited = true;
    e_.timer_add(timer_node_, io::deadline_t(deadline_), [this](io::timer_fired_e fired) {
        wake(fired == io::timer_fired_e::deadline ? io::errc::ok : io::errc::stopping_executor);
    });
    scope_timer_.arm(e_, io::details::scope_of(waiter), [this](io::cancel_reason_e reason) {
        wake(io::to_errc(reason));
    });
}

template <io::executor_like E>
void executor_timer<E>::wake(io::errc status)
{
    if (timer_node_.is_linked()) {
        e_.timer_cancel(timer_node_);
    }
    scope_timer_.disarm();
    task_node_.status = status;
    e_.attach(&task_node_);
}

template <io::executor_like E>
io::errc executor_timer<E>::await_resume()
{
    awaited = false;
    return task_node_.status;
}

}
