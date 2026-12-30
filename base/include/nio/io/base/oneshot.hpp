#pragma once

#include <coroutine>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <type_traits>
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

namespace details
{
    // The first result set stays
    template <typename T>
    struct oneshot_state
    {
        using result_type = std::expected<T, io::errc>;

        // false if there is a result already
        bool finish(result_type result)
        {
            auto shared = shared_.lock();
            if (shared->result) {
                return false;
            }
            shared->result.emplace(std::move(result));
            if (shared->on_finished) {
                std::exchange(shared->on_finished, {})();
            }
            return true;
        }

        // On the thread of `e`; false if there is a result already
        template <io::executor_like Executor>
        bool wait(Executor& e, io::task_node& node)
        {
            auto shared = shared_.lock();
            if (shared->result) {
                return false;
            }
            NIO_INVARIANT_MSG("oneshot has one waiter at a time", !shared->on_finished);
            shared->on_finished = [&e, &node] {
                e.attach(&node);
            };
            return true;
        }

        // false if there is a result already
        bool stop_waiting()
        {
            auto shared = shared_.lock();
            if (shared->result) {
                return false;
            }
            shared->on_finished = {};
            return true;
        }

        // false if there is a result already
        bool give_up(io::errc reason)
        {
            auto shared = shared_.lock();
            if (shared->result) {
                return false;
            }
            shared->result.emplace(std::unexpected(reason));
            shared->on_finished = {};
            return true;
        }

        bool finished()
        {
            return shared_.lock()->result.has_value();
        }

        bool taken()
        {
            return shared_.lock()->taken;
        }

        // Precondition: finished()
        result_type take()
        {
            auto shared = shared_.lock();
            NIO_INVARIANT(shared->result);
            shared->taken = true;
            return std::move(*shared->result);
        }

    private:
        using on_finished_fn = std::function<void()>;

        struct shared_t
        {
            // set while the one who waits is suspended
            on_finished_fn on_finished;
            std::optional<result_type> result;
            bool taken = false;
        };

        core::guarded<shared_t> shared_;
    };
}

// Sends once, from any thread, even after the waiter is gone. Destroyed unsent, it ends the wait with
// io::errc::cancelled
template <typename T = void>
struct oneshot_sender
{
    explicit oneshot_sender(std::shared_ptr<io::details::oneshot_state<T>> state) noexcept
        : state_(std::move(state))
    {
    }

    oneshot_sender(oneshot_sender&&) noexcept = default;
    oneshot_sender& operator=(oneshot_sender&&) = delete;

    ~oneshot_sender()
    {
        if (state_) {
            (void) state_->finish(std::unexpected(io::errc::cancelled));
        }
    }

    // false if the oneshot is gone
    template <typename U = T>
        requires(!std::is_void_v<U>)
    bool send(U value) &&
    {
        NIO_INVARIANT_MSG("oneshot_sender sends once", state_);
        return std::exchange(state_, nullptr)->finish(std::move(value));
    }

    bool send() &&
        requires(std::is_void_v<T>)
    {
        NIO_INVARIANT_MSG("oneshot_sender sends once", state_);
        return std::exchange(state_, nullptr)->finish({});
    }

private:
    std::shared_ptr<io::details::oneshot_state<T>> state_;
};

template <io::executor_like Executor, typename T>
struct [[nodiscard("co_await this!")]] oneshot_wait_awaiter
{
    using io_cancellable = void;

    oneshot_wait_awaiter(Executor& e, std::shared_ptr<io::details::oneshot_state<T>> state) noexcept
        : e_(e)
        , state_(std::move(state))
    {
    }

    oneshot_wait_awaiter(oneshot_wait_awaiter&&) = delete;
    oneshot_wait_awaiter& operator=(oneshot_wait_awaiter&&) = delete;

    ~oneshot_wait_awaiter()
    {
        (void) state_->stop_waiting();
    }

    bool await_ready()
    {
        return state_->finished();
    }

    template <typename P>
    bool await_suspend(std::coroutine_handle<P> waiter)
    {
        node_.task = waiter;
        scope_timer_.arm(e_, io::details::scope_of(waiter), [this](io::cancel_reason_e reason) {
            if (!state_->stop_waiting()) {
                return; // sent or dropped
            }
            scope_end_ = io::to_errc(reason);
            node_.task.resume();
        });
        if (state_->wait(e_, node_)) {
            return true;
        }
        // sent or dropped meanwhile
        scope_timer_.disarm();
        return false;
    }

    std::expected<T, io::errc> await_resume()
    {
        scope_timer_.disarm();
        if (scope_end_) {
            return std::unexpected(*scope_end_);
        }
        return state_->take();
    }

private:
    Executor& e_;
    std::shared_ptr<io::details::oneshot_state<T>> state_;
    io::task_node node_;
    io::scope_timer<Executor> scope_timer_;
    std::optional<io::errc> scope_end_;
};

/*
One value, or just a wakeup for T = void, from any thread to one coroutine. A send before the wait is kept

    // the one who waits
    io::oneshot<std::string> line;
    std::thread([sender = line.take_sender()]() mutable {
        (void) std::move(sender).send(read_line()); // the one who sends
    }).detach();
    std::expected<std::string, io::errc> got = co_await line.wait(e);
*/
template <typename T = void>
struct oneshot
{
    oneshot()
        : state_(std::make_shared<io::details::oneshot_state<T>>())
    {
    }

    oneshot(oneshot&& other) noexcept
        : state_(std::exchange(other.state_, nullptr))
        , sender_taken_(other.sender_taken_)
    {
    }

    oneshot& operator=(oneshot&&) = delete;

    ~oneshot()
    {
        if (state_) {
            (void) state_->give_up(io::errc::cancelled);
        }
    }

    io::oneshot_sender<T> take_sender()
    {
        NIO_INVARIANT_MSG("oneshot has one sender", !sender_taken_);
        sender_taken_ = true;
        return io::oneshot_sender<T>(state_);
    }

    bool finished()
    {
        return state_->finished();
    }

    // A wait ended by its scope leaves the oneshot open: the value that comes later is for the next wait()
    // NOTE: on the thread of `e`, one wait at a time, none after the one that got the value
    template <io::executor_like Executor>
    io::oneshot_wait_awaiter<Executor, T> wait(Executor& e)
    {
        NIO_INVARIANT_MSG("oneshot is waited for again only after a wait ended by its scope", !state_->taken());
        return io::oneshot_wait_awaiter<Executor, T>(e, state_);
    }

private:
    std::shared_ptr<io::details::oneshot_state<T>> state_;
    bool sender_taken_ = false;
};

}
