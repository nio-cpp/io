#pragma once

#include <algorithm>
#include <chrono>
#include <concepts>
#include <optional>
#include <utility>

#include <boost/intrusive/list.hpp>

#include "nio/core/invariant.hpp"
#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/core/memory/intrusive_ref_counter.hpp"
#include "nio/core/scope_exit.hpp"
#include "nio/io/cancel_scope.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/executor_base.hpp"
#include "nio/io/suspend_and_awaiter.hpp"
#include "nio/io/task_node.hpp"
#include "nio/io/tasks.hpp"
#include "nio/io/timer_queue.hpp"

namespace nio::io
{

template <typename Op>
struct completion_op;

namespace details
{
    // An operation of a completion backend: what completion_op and operation_based_executor take from it
    template <typename Op>
    concept completion_op_like = std::derived_from<Op, io::completion_op<Op>> && requires(Op& op) {
        op.abort(); // asks the kernel to abort it, nothing if too late
    };
}

template <typename Derived, io::details::completion_op_like Op>
struct operation_based_executor;

using completion_op_hook_t = boost::intrusive::list_base_hook<boost::intrusive::link_mode<boost::intrusive::auto_unlink>>;

/*
An I/O operation handed to the kernel, which owns its memory until the completion arrives, whatever happens to the
socket or the coroutine meanwhile. Made by operation_based_executor::make_op()
*/
template <typename Op>
struct completion_op : io::completion_op_hook_t, core::intrusive_ref_counter<Op>
{
    // Why the operation did not complete by itself, ok if it did
    io::errc ec = io::errc::ok;

    void set_ec(io::errc new_ec) noexcept
    {
        if (ec == io::errc::ok) {
            ec = new_ec;
        }
    }

    bool in_flight() const noexcept
    {
        return self_.get() != nullptr;
    }

    // the completion decides: if the operation was done anyway, the waiter gets io::errc::ok and the result
    void cancel(io::errc reason)
    {
        if (!in_flight()) {
            return;
        }
        set_ec(reason);
        self().abort();
    }

protected:
    completion_op()
    {
        static_assert(io::details::completion_op_like<Op>, "Op must derive from completion_op<Op> and provide abort()");
    }

    ~completion_op() = default;

private:
    template <typename, io::details::completion_op_like>
    friend struct operation_based_executor;

    Op& self() noexcept
    {
        return static_cast<Op&>(*this);
    }

    // Set while in flight: the kernel's reference, so the operation outlives its waiter even if the waiter is gone
    core::intrusive_ptr<Op> self_;
    io::task_node* waiter_ = nullptr;
};

/*
Operations in flight of a completion backend and the shutdown that cancels them and drains the completions, because
the kernel writes into them until then. The backend starts an operation, then co_awaits wait().
*/
template <typename Derived, io::details::completion_op_like Op>
struct operation_based_executor : io::executor_base<Derived>
{
    template <typename... Args>
    core::intrusive_ptr<Op> make_op(Args&&... args)
    {
        auto op = core::make_intrusive<Op>(core::add_ref, std::forward<Args>(args)...);
        ops_.push_back(*op);
        return op;
    }

    // Precondition: `op` is started, and its completion is sure to come
    io::task<void> wait(core::intrusive_ptr<Op> op, io::errc& ec)
    {
        NIO_INVARIANT(op && !op->in_flight());
        io::scope_timer<Derived> scope_timer;
        // the abort is a request: the result is that of the completion, the operation may have been done anyway
        scope_timer.arm(self(), co_await io::this_coro::scope, [op](io::cancel_reason_e reason) {
            op->cancel(io::to_errc(reason));
        });
        io::task_node waiter;
        NIO_ON_SCOPE_EXIT
        {
            // the frame is destroyed while the operation is in flight: its completion has nobody to resume
            if (op->waiter_) {
                op->waiter_ = nullptr;
                op->cancel(io::errc::cancelled);
            }
        };

        ec = co_await io::suspend_and_awaiter(waiter, [&] {
            op->waiter_ = &waiter;
            op->self_ = op;
        });
    }

protected:
    // Private hooks are fine if Derived befriends operation_based_executor<Derived, Op> and executor_base<Derived>
    operation_based_executor()
    {
        static_assert(
            requires(Derived& d, std::optional<std::chrono::nanoseconds> wait) {
                d.wakeup(); // as for executor_base
                d.wait_completions(wait); // waits at most `wait` (nullopt: until one), complete(op, succeeded) for every one taken
            },
            "Derived must provide wakeup(), wait_completions(wait)");
    }

    ~operation_based_executor() = default;

    /*
    Resumes the waiter of `op`, whose completion has arrived; the result of the operation is in `op` already.
    `succeeded`: the kernel did the operation, a cancel requested meanwhile came too late and its reason is dropped
    */
    void complete(Op& op, bool succeeded)
    {
        NIO_INVARIANT(op.in_flight());
        // dropped after the waiter has run: the waiter may hold no reference of its own any more
        core::intrusive_ptr<Op> self = std::move(op.self_);
        io::task_node* waiter = std::exchange(op.waiter_, nullptr);
        if (waiter) {
            waiter->status = succeeded ? io::errc::ok : op.ec;
            waiter->task.resume();
        }
    }

private:
    friend io::executor_base<Derived>;

    Derived& self() noexcept
    {
        return static_cast<Derived&>(*this);
    }

    void poll(std::optional<std::chrono::nanoseconds> wait)
    {
        self().wait_completions(wait);
    }

    void cancel_io()
    {
        for (Op& op : ops_) {
            if (op.in_flight()) {
                // overrides an earlier reason: whoever waits learns that the executor stops
                op.ec = io::errc::stopping_executor;
                op.abort();
            }
        }
    }

    // An operation that is not in flight any more may be kept by its socket for long, it is not waited for
    bool finish_cancelled_io()
    {
        auto in_flight = [this] { return std::ranges::any_of(ops_, [](const Op& op) { return op.in_flight(); }); };
        if (!in_flight()) {
            return false;
        }
        self().wait_completions(cancelled_io_wait_step);
        return in_flight();
    }

    static constexpr std::chrono::milliseconds cancelled_io_wait_step { 100 };

    // unlinked by the destructor of an operation
    boost::intrusive::list<Op, boost::intrusive::base_hook<io::completion_op_hook_t>, boost::intrusive::constant_time_size<false>> ops_;
};

}
