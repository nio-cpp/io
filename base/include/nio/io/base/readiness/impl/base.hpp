#pragma once

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <utility>

#include "nio/core/invariant.hpp"
#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/io/base/intrusive_impl.hpp"
#include "nio/io/base/readiness/fd_events.hpp"
#include "nio/io/base/wait_queue.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/executor_like.hpp"
#include "nio/io/tasks.hpp"

namespace nio::io
{

namespace details
{
    // What readiness_impl_base takes from the socket that derives from it
    template <typename D>
    concept readiness_impl_like = requires(D& d, io::errc& ec) {
        { std::as_const(d).closed() } -> std::same_as<bool>;
        d.on_fd_update(ec); // what the events of the descriptor mean; wake_ready() wakes the waiters
        // an error the next operation gets without a syscall; none by default
        { d.take_pending_error(ec) } -> std::same_as<bool>;
    };
}

/*
Readers and writers and their wakeup for the IO objects of readiness backends; `Derived` owns the descriptor. An attempt of read_loop()/write_loop() is one system call, `bool attempt(io::errc& ec)`: true when the
operation is complete, ec == would_block to wait for readiness.
*/
template <typename Derived, io::executor_like Executor>
struct readiness_impl_base : io::intrusive_impl<Derived>
{
    using executor = Executor;
    using fd_watcher = typename executor::fd_watcher;

    readiness_impl_base(executor& e, int fd)
        : e_(e)
        , fd_watcher_(e.fd_watch(fd))
    {
        static_assert(io::details::readiness_impl_like<Derived>, "Derived must provide closed(), on_fd_update(ec), take_pending_error(ec)");
        fd_watcher_.on_fd_update() = [this](io::errc ec) {
            self().on_fd_update(ec);
        };
    }

    using io::intrusive_impl<Derived>::intrusive_from_this;

    bool take_pending_error(io::errc&) { return false; }

    // Makes attempts, waiting for readiness after each one that would block, until one completes or fails
    template <typename Attempt>
    io::task<void> read_loop(Attempt attempt, io::errc& ec)
    {
        auto _ = intrusive_from_this();

        bool need_yield = true;
        for (;;) {
            if (self().take_pending_error(ec)) {
                break;
            }
            const bool complete = attempt(ec);
            if (ec == io::errc::ok && !complete) {
                continue; // a part is done, the rest at once
            }
            if (ec != io::errc::would_block) {
                break; // complete or failed
            }
            // would block: wait for the readiness
            need_yield = false;
            ec = co_await readers_.wait(e_, io::queue_place_e::to_back, [this] { update_interest_events(); });
            if (ec != io::errc::ok) {
                co_return;
            }
        }
        if (need_yield) {
            co_await e_.yield();
        }
    }

    // Writers go in turn; `progress` is what this one has written so far
    template <typename Attempt>
    io::task<void> write_loop(Attempt attempt, const std::size_t& progress, io::errc& ec)
    {
        auto _ = intrusive_from_this();

        bool need_yield = true;
        bool may_try = que_writers_.empty();
        for (;;) {
            if (may_try) {
                if (self().take_pending_error(ec)) {
                    break;
                }
                const bool complete = attempt(ec);
                if (ec == io::errc::ok && !complete) {
                    continue; // a part is done, the rest at once
                }
                if (ec != io::errc::would_block) {
                    break; // complete or failed
                }
            }
            // would block, or others wait ahead: wait for the turn and the readiness
            may_try = true;
            const io::queue_place_e place = [&] {
                // waited already or wrote a part: ahead of the others, so the data is not interleaved
                if (!need_yield || progress != 0) {
                    return io::queue_place_e::to_front;
                }
                return io::queue_place_e::to_back;
            }();
            need_yield = false;
            ec = co_await que_writers_.wait(e_, place, [this] { update_interest_events(); });
            if (ec != io::errc::ok) {
                co_return;
            }
        }
        if (need_yield) {
            co_await e_.yield();
        }
    }

protected:
    /*
    Wakes the reader and only the first writer: what it leaves unwritten keeps the descriptor writable, so the next
    wait wakes the next writer. On a breakage their attempts get the error from the system
    */
    void wake_ready()
    {
        // a waiter woken by the caller just before may have closed the socket, the watcher with it
        if (self().closed()) {
            return;
        }
        // copied: a woken waiter may close the socket, the watcher with it
        const io::fd_events events = fd_watcher_.events();
        if (!self().closed() && events.wakes_reader() && !readers_.empty()) {
            io::task_node* waiter = readers_.pop_front();
            update_interest_events();
            NIO_INVARIANT(waiter->task);
            waiter->status = io::errc::ok;
            waiter->task.resume();
        }
        if (!self().closed() && events.wakes_writer() && !que_writers_.empty()) {
            io::task_node* waiter = que_writers_.pop_front();
            update_interest_events();
            NIO_INVARIANT(waiter->task);
            waiter->status = io::errc::ok;
            waiter->task.resume();
        }
        // also drops the interest of a waiter whose frame was destroyed while it waited
        update_interest_events();
    }

    // NOTE: Derived calls it when it changes the waiters
    void update_interest_events()
    {
        if (!self().closed()) {
            fd_watcher_.set_interest(!readers_.empty(), !que_writers_.empty());
        }
    }

    // Resumes all the waiters with `ec` from within this call: for what the executor reports on the descriptor
    void notify_all(io::errc ec)
    {
        if (readers_.empty() && que_writers_.empty()) {
            return;
        }
        auto _ = intrusive_from_this(); // a resumed waiter may drop the last reference
        io::task_node* waiters = readers_.take_all(que_writers_.take_all());
        update_interest_events();
        io::resume_chain(waiters, ec);
    }

    /*
    Resumes all the waiters with `ec` after the caller goes on, so that none runs inside close(). Callable from the
    destructor of `Derived`: every waiter holds a reference, so there are none by then
    */
    void notify_all_later(io::errc ec)
    {
        io::task_node* waiters = readers_.take_all(que_writers_.take_all());
        if (!waiters) {
            return;
        }
        NIO_INVARIANT(this->use_count() > 0);
        update_interest_events();
        io::resume_chain_later(e_, waiters, ec, intrusive_from_this());
    }

    executor& e_;
    // NOTE: Derived resets it before it closes the descriptor
    fd_watcher fd_watcher_;
    io::wait_queue<> readers_;
    io::wait_queue<> que_writers_;

private:
    Derived& self() noexcept { return static_cast<Derived&>(*this); }
};

}
