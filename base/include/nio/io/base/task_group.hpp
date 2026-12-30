#pragma once

#include <cstddef>
#include <deque>
#include <exception>
#include <expected>
#include <optional>
#include <type_traits>
#include <utility>

#include "nio/core/invariant.hpp"
#include "nio/io/base/wait_queue.hpp"
#include "nio/io/cancel_scope.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/executor_like.hpp"
#include "nio/io/tasks.hpp"

namespace nio::io
{

template <typename T>
struct task_done
{
    // as start() returned
    std::size_t index;
    T value;

    auto operator<=>(const task_done&) const = default;
};

namespace details
{
    template <typename T>
    struct kept_tasks
    {
        using next_result = std::expected<io::task_done<T>, io::errc>;

        static next_result failed(io::errc ec)
        {
            return std::unexpected(ec);
        }

        struct ended_t
        {
            std::size_t index;
            io::task<T> done;
        };

        void add(std::size_t index, io::task<T>& done)
        {
            tasks.push_back(ended_t { .index = index, .done = std::move(done) });
        }

        std::size_t size() const noexcept
        {
            return tasks.size();
        }

        // Rethrows what has left the task. Precondition: size() != 0
        next_result take()
        {
            NIO_INVARIANT(!tasks.empty());
            ended_t ended = std::move(tasks.front());
            tasks.pop_front();
            return io::task_done<T> { .index = ended.index, .value = ended.done.get() };
        }

        void rethrow_first()
        {
            for (auto it = tasks.begin(); it != tasks.end(); ++it) {
                if (it->done.has_exception()) {
                    std::exception_ptr failure = it->done.take_exception();
                    tasks.erase(it);
                    std::rethrow_exception(failure);
                }
            }
        }

        std::deque<ended_t> tasks;
    };

    // task_group<void>: of the ended tasks, only how many and the first exception
    struct dropped_tasks
    {
        using next_result = io::errc;

        static next_result failed(io::errc ec)
        {
            return ec;
        }

        void add(std::size_t /*index*/, io::task<void>& done)
        {
            ++count;
            if (!failure && done.has_exception()) {
                failure = done.take_exception();
            }
        }

        std::size_t size() const noexcept
        {
            return count;
        }

        // Rethrows the first exception of the group. Precondition: size() != 0
        next_result take()
        {
            NIO_INVARIANT(count != 0);
            --count;
            rethrow_first();
            return io::errc::ok;
        }

        void rethrow_first()
        {
            if (failure) {
                std::rethrow_exception(std::exchange(failure, nullptr));
            }
        }

        std::size_t count = 0;
        std::exception_ptr failure;
    };
}

/*
Tasks under one cancel_scope, taken as they end.
NOTE: a task keeps the owner of its group alive in a parameter: its locals are destroyed before the group learns it has
ended

    // the first that has a value wins
    io::task_group<std::optional<reason>> parts(e, co_await io::this_coro::scope);
    parts.start(read_side());
    parts.start(write_side());
    for (;;) {
        auto done = co_await parts.next().uncancellable();
        if (done->value || parts.empty()) {
            parts.cancel();
            co_await parts.close();
            co_return std::move(done->value);
        }
    }
*/
template <io::executor_like Executor, typename T = void>
struct basic_task_group
{
    using ended_tasks = std::conditional_t<std::is_void_v<T>, details::dropped_tasks, details::kept_tasks<T>>;
    // io::errc for task_group<void>
    using next_result = typename ended_tasks::next_result;

    explicit basic_task_group(Executor& e, io::cancel_scope* parent = nullptr) noexcept
        : e_(e)
    {
        if (parent) {
            scope_.nest_in(*parent);
        }
    }

    basic_task_group(basic_task_group&&) = delete;
    basic_task_group& operator=(basic_task_group&&) = delete;

    // Precondition: running() == 0, co_await close() first
    ~basic_task_group()
    {
        NIO_INVARIANT_MSG("io::task_group is destroyed while its tasks run: co_await close() first", running_ == 0);
    }

    // nullopt after close()
    std::optional<std::size_t> start(io::task<T> task)
    {
        if (closed_) {
            return std::nullopt;
        }
        const std::size_t index = started_++;
        ++running_;
        io::task<void> run = run_in_group(std::move(task), index);
        run.get_context()->current_scope = &scope_;
        run.start_and_detach();
        return index;
    }

    // cancel() would not reach it: await it in an io::task
    void start(io::unscoped_task<T>) = delete;

    std::size_t running() const noexcept
    {
        return running_;
    }

    // Ended, not taken by next() yet
    std::size_t ready() const noexcept
    {
        return ended_.size();
    }

    bool empty() const noexcept
    {
        return running_ == 0 && ready() == 0;
    }

    // Rethrows what has left the task; cancelling the wait leaves the tasks running
    // NOTE: one next() at a time. Precondition: !empty()
    io::task<next_result> next()
    {
        NIO_INVARIANT_MSG("io::task_group::next() on an empty group", !empty());
        NIO_INVARIANT_MSG("io::task_group::next() is waited for by one coroutine at a time", ending_.empty());
        if (ready() == 0) {
            if (const io::errc ec = co_await ending_.wait(e_); ec != io::errc::ok) {
                co_return ended_tasks::failed(ec);
            }
        }
        co_return ended_.take();
    }

    // the tasks started after all running ones have ended are not cancelled
    void cancel()
    {
        if (running_ != 0) {
            scope_.cancel();
        }
    }

    // refuses start() from now on; rethrows the first exception next() has not taken
    io::unscoped_task<void> close()
    {
        closed_ = true;
        return io::uncancellable(wait_closed());
    }

private:
    io::task<void> run_in_group(io::task<T> task, std::size_t index)
    {
        co_await task.wait();
        --running_;
        ended_.add(index, task);
        if (!ending_.empty()) {
            io::task_node* woken = ending_.pop_front();
            woken->status = io::errc::ok;
            e_.attach(woken);
        }
        if (running_ == 0) {
            // the next start() runs uncancelled
            scope_.reset_cancelled();
            io::resume_chain_later(e_, closing_.take_all(), io::errc::ok);
        }
        // `task` is destroyed with this frame, after the last touch of the group: its end may destroy the group
    }

    io::task<void> wait_closed()
    {
        // the stop of the executor may end this wait before the tasks end: each round of the stop wakes it again
        while (running_ != 0) {
            (void) co_await closing_.wait(e_);
        }
        ended_.rethrow_first();
    }

    Executor& e_;
    io::cancel_scope scope_;
    std::size_t started_ = 0;
    std::size_t running_ = 0;
    bool closed_ = false;
    io::wait_queue<> ending_;
    io::wait_queue<> closing_;
    ended_tasks ended_;
};

}
