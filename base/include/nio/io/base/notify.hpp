#pragma once

#include <coroutine>
#include <utility>

#include "nio/core/invariant.hpp"
#include "nio/core/sync/guarded.hpp"
#include "nio/io/cancel_scope.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/executor_like.hpp"
#include "nio/io/task_node.hpp"
#include "nio/io/tasks.hpp"

namespace nio::io
{

template <io::executor_like Executor>
struct notify;

template <io::executor_like Executor>
struct [[nodiscard("co_await this!")]] notify_wait_awaiter
{
    using io_cancellable = void;

    explicit notify_wait_awaiter(io::notify<Executor>& n) noexcept
        : n_(n)
    {
    }

    notify_wait_awaiter(notify_wait_awaiter&&) = delete;
    notify_wait_awaiter& operator=(notify_wait_awaiter&&) = delete;

    ~notify_wait_awaiter()
    {
        (void) n_.take_back(node_);
    }

    bool await_ready()
    {
        return n_.take_permit(node_);
    }

    template <typename P>
    bool await_suspend(std::coroutine_handle<P> waiter)
    {
        node_.task = waiter;
        scope_timer_.arm(n_.e_, io::details::scope_of(waiter), [this](io::cancel_reason_e reason) {
            if (!n_.take_back(node_)) {
                return; // notified meanwhile
            }
            node_.status = io::to_errc(reason);
            node_.task.resume();
        });
        if (n_.wait(node_)) {
            return true;
        }
        // notified or closed meanwhile
        scope_timer_.disarm();
        return false;
    }

    io::errc await_resume()
    {
        scope_timer_.disarm();
        return node_.status;
    }

private:
    io::notify<Executor>& n_;
    io::task_node node_;
    io::scope_timer<Executor> scope_timer_;
};

/*
io::event that is notified from any thread

    co_await ready.wait(); // the one who waits
    ready.notify_one();    // the one who wakes
*/
template <io::executor_like Executor>
struct notify
{
    explicit notify(Executor& e) noexcept
        : e_(e)
    {
    }

    notify(notify&&) = delete;
    notify& operator=(notify&&) = delete;

    // NOTE: no notify_one() after it
    ~notify()
    {
        NIO_INVARIANT_MSG("io::notify is destroyed while a coroutine waits for it", !state_.lock()->waiter);
    }

    // NOTE: one coroutine at a time
    io::notify_wait_awaiter<Executor> wait()
    {
        return io::notify_wait_awaiter<Executor>(*this);
    }

    // Any thread
    void notify_one()
    {
        io::task_node* woken = nullptr;
        {
            auto state = state_.lock();
            if (state->closed) {
                return;
            }
            woken = std::exchange(state->waiter, nullptr);
            if (!woken) {
                state->permit = true;
                return;
            }
        }
        woken->status = io::errc::ok;
        e_.attach(woken);
    }

    void close()
    {
        io::task_node* woken = nullptr;
        {
            auto state = state_.lock();
            state->closed = true;
            state->permit = false;
            woken = std::exchange(state->waiter, nullptr);
        }
        if (woken) {
            woken->status = io::errc::cancelled;
            e_.attach(woken);
        }
    }

private:
    friend struct io::notify_wait_awaiter<Executor>;

    struct state_t
    {
        io::task_node* waiter = nullptr;
        bool permit = false;
        bool closed = false;
    };

    bool take_permit(io::task_node& node)
    {
        auto state = state_.lock();
        return take_permit(*state, node);
    }

    // false if there is no need to suspend
    bool wait(io::task_node& node)
    {
        auto state = state_.lock();
        if (take_permit(*state, node)) {
            return false;
        }
        NIO_INVARIANT_MSG("io::notify is waited for by one coroutine at a time", !state->waiter);
        state->waiter = &node;
        return true;
    }

    // false if notify_one() or close() has taken it
    bool take_back(io::task_node& node)
    {
        auto state = state_.lock();
        if (state->waiter != &node) {
            return false;
        }
        state->waiter = nullptr;
        return true;
    }

    static bool take_permit(state_t& state, io::task_node& node)
    {
        if (state.closed) {
            node.status = io::errc::cancelled;
            return true;
        }
        if (std::exchange(state.permit, false)) {
            node.status = io::errc::ok;
            return true;
        }
        return false;
    }

    Executor& e_;
    core::guarded<state_t> state_;
};

}
