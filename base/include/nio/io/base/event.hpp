#pragma once

#include <coroutine>
#include <functional>
#include <utility>

#include "nio/io/base/wait_queue.hpp"
#include "nio/io/concepts.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/task_node.hpp"
#include "nio/io/timeout.hpp"
#include "nio/io/timer_queue.hpp"

namespace nio::io
{

template <io::executor_like Executor>
struct event;

template <io::executor_like Executor>
struct [[nodiscard("co_await this!")]] event_wait_awaiter
{
    using io_cancellable = void;

    explicit event_wait_awaiter(io::event<Executor>& ev)
        : ev_(ev)
        , wait_(ev.waiters_.wait(ev.e_))
    {
    }

    bool await_ready() noexcept
    {
        return std::exchange(ev_.permit_, false);
    }

    template <typename P>
    void await_suspend(std::coroutine_handle<P> waiter)
    {
        waited_ = true;
        wait_.await_suspend(waiter);
    }

    io::errc await_resume()
    {
        return waited_ ? wait_.await_resume() : io::errc::ok;
    }

private:
    io::event<Executor>& ev_;
    io::queue_wait_awaiter<Executor> wait_;
    bool waited_ = false;
};

/*
"Something has changed, look again" between coroutines of one executor. A notify() with nobody waiting leaves a permit
for the next wait(), any number of them leave one: the waiter rechecks its state after every wakeup

    io::event ready(e);
    std::deque<item_t> pending;

    // the one who waits
    while (co_await ready.wait() == io::errc::ok) {
        while (!pending.empty())
            handle(take_front(pending));
    }

    // the one who wakes
    pending.push_back(std::move(item));
    ready.notify_later(); // notify() to resume it from within this call
*/
template <io::executor_like Executor>
struct event
{
    explicit event(Executor& e) noexcept
        : e_(e)
    {
    }

    event(event&&) = delete;
    event& operator=(event&&) = delete;

    io::event_wait_awaiter<Executor> wait()
    {
        return io::event_wait_awaiter<Executor>(*this);
    }

    void notify()
    {
        if (io::task_node* waiter = take_waiter()) {
            waiter->task.resume();
        }
    }

    void notify_later()
    {
        if (io::task_node* waiter = take_waiter()) {
            e_.attach(waiter);
        }
    }

private:
    friend struct io::event_wait_awaiter<Executor>;

    io::task_node* take_waiter()
    {
        if (waiters_.empty()) {
            permit_ = true;
            return nullptr;
        }
        io::task_node* waiter = waiters_.pop_front();
        waiter->status = io::errc::ok;
        return waiter;
    }

    Executor& e_;
    bool permit_ = false;
    io::wait_queue<> waiters_;
};

}
