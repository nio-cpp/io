#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <concepts>
#include <coroutine>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include <boost/intrusive/list.hpp>

#include "nio/core/invariant.hpp"
#include "nio/io/base/executor_awaiters.hpp"
#include "nio/io/task_list.hpp"
#include "nio/io/task_node.hpp"
#include "nio/io/tasks.hpp"
#include "nio/io/timer_queue.hpp"

namespace nio::io
{

// What the executor backends share, so that a backend only waits for its IO
template <typename Derived>
struct executor_base
{

    executor_base()
    {
        // NOTE: private hooks need friend executor_base<Derived>
        static_assert(
            requires(Derived& d, std::optional<std::chrono::nanoseconds> wait) {
                d.wakeup(); // makes a wait in poll() return; called from any thread
                d.poll(wait); // waits for I/O at most `wait` (nullopt: until an event) and dispatches it; EINTR is no error
                d.cancel_io(); // hands every pending I/O stopping_executor
                { d.finish_cancelled_io() } -> std::same_as<bool>; // dispatches the cancelled I/O in flight, whether some is left
            },
            "Derived must provide wakeup(), poll(wait), cancel_io(), finish_cancelled_io()");
    }

    executor_base(executor_base&&) = delete;
    executor_base& operator=(executor_base&&) = delete;

    auto async_sleep_for(std::chrono::nanoseconds ns) noexcept
    {
        return io::executor_timer<Derived>(self(), std::chrono::steady_clock::now() + ns);
    }

    auto async_sleep_until(std::chrono::steady_clock::time_point tp) noexcept
    {
        return io::executor_timer<Derived>(self(), tp);
    }

    // Thread-safe; the tasks queued before it still run, the rest end with io::errc::stopping_executor
    // NOTE: a stopped executor is not restarted
    void stop()
    {
        auto pusher = [](Derived& e) -> io::task<void> {
            co_await io::deadpill_pusher<Derived> { e };
        }; // -V591
        pusher(self()).start_and_detach();
    }

    // NOTE: an exception from a task leaves run(), see io::rethrow_context
    void run()
    {
        while (iterate()) {}
    }

    // nullopt: until an event; zero: does not wait
    bool iterate(std::optional<std::chrono::nanoseconds> timeout = std::nullopt)
    {
        if (depth_++ == 0) {
            owner_.store(std::this_thread::get_id(), std::memory_order_relaxed);
        }

        if (!stopped()) {
            // the tasks are taken after poll(), so a wakeup it spends always finds its tasks, in a nested iterate() too
            self().poll(poll_timeout(timeout));
            timers_.run_expired();
            run_ready();
        }

        bool keep_going = !stopped();
        if (--depth_ == 0) {
            owner_.store(std::thread::id {}, std::memory_order_relaxed);
            if (!keep_going)
                cancel_all();
        }
        return keep_going;
    }

    bool running_in_this_thread() const noexcept
    {
        return owner_.load(std::memory_order_relaxed) == std::this_thread::get_id();
    }

    // Thread-safe
    void attach(io::task_node* node) noexcept
    {
        NIO_INVARIANT(node && node->task && !node->next);
        push_list(node, node);
    }

    // Thread-safe
    void push_list(io::task_node* first, io::task_node* last)
    {
        NIO_INVARIANT(first && last && !last->next);
        if (running_in_this_thread()) {
            local_.incorporate_after(local_.last(), first, last);
            return;
        }
        std::lock_guard l { mtx_ };
        remote_.incorporate_after(remote_.last(), first, last);
        // Under the lock: the executor thread cannot take these tasks before it, so a stop() from another thread does not
        // touch an executor already destroyed after its run() returned
        self().wakeup();
    }

    // on_fired at `deadline` or at the stop of the executor; deadline_t::never for the stop only
    void timer_add(io::timer_node& node, io::deadline_t deadline, io::timer_node::on_fired_fn on_fired)
    {
        timers_.add(node, deadline, std::move(on_fired));
    }

    bool timer_cancel(io::timer_node& node)
    {
        return timers_.cancel(node);
    }

    // a limit for the tasks that keep waking each other as the stop ends them
    static constexpr int max_stop_rounds = 64;

    auto jump_to_or_throw_cancel()
    {
        return io::jump_on_or_throw_cancel<Derived>(self());
    }

    auto jump_to_return_bool()
    {
        return io::jump_on_return_bool<Derived>(self());
    }

    auto jump_to_return_errc()
    {
        return io::jump_on_return_errc<Derived>(self());
    }

    auto jump_to_return_void()
    {
        return io::jump_on_return_void<Derived>(self());
    }

    // Lets the other queued tasks run first
    auto yield()
    {
        return io::jump_on_return_void<Derived>(self());
    }

protected:
    ~executor_base() = default;

    /*
    Ends everything with stopping_executor in rounds while the woken add more; what is left after max_stop_rounds leaks.
    The IO in flight is waited for: the kernel may still write into the frames.
    NOTE: the destructor of Derived calls it while its IO resources are alive
    */
    void cancel_all()
    {
        io::task_list top;
        bool io_left = false;
        for (int round = 0; round < max_stop_rounds; ++round) {
            timers_.fire_stopping();
            self().cancel_io();
            while (!top.empty()) {
                io::task_node& node = top.front();
                top.pop_front();
                // the node is invalidated by resume()
                std::coroutine_handle task = node.task;
                node.next = nullptr;
                node.status = io::errc::stopping_executor;
                // a dead pill of another stop() has no task
                if (task)
                    task.resume();
            }
            io_left = self().finish_cancelled_io();
            top = take_all();
            if (top.empty() && !io_left && timers_.empty()) {
                return;
            }
        }
        while (io_left) {
            io_left = self().finish_cancelled_io();
        }
    }

private:
    Derived& self() noexcept
    {
        return static_cast<Derived&>(*this);
    }

    bool stopped() const noexcept
    {
        return stopped_.load(std::memory_order_acquire);
    }

    // The queue of other threads first: what this thread queued came after the last wait
    [[nodiscard]] io::task_list take_all()
    {
        io::task_list all;
        {
            std::lock_guard l { mtx_ };
            all.swap(remote_);
        }
        all.splice_after(all.last(), local_);
        return all;
    }

    void run_ready()
    {
        io::task_list batch = take_all();
        while (!batch.empty()) {
            io::task_node& node = batch.front();
            batch.pop_front();
            // the node is invalidated by resume()
            std::coroutine_handle task = node.task;
            node.next = nullptr;
            if (!task) [[unlikely]] {
                // the rest is ended by the outermost run()/iterate()
                stopped_.store(true, std::memory_order_release);
                local_.splice_after(local_.before_begin(), batch);
                return;
            }
            task.resume();
        }
    }

    // `timeout` cut by the nearest timer, never negative
    std::optional<std::chrono::nanoseconds> poll_timeout(std::optional<std::chrono::nanoseconds> timeout) const
    {
        constexpr auto zero = std::chrono::nanoseconds::zero();
        if (!local_.empty())
            return zero; // tasks queued by this thread do not wake poll()
        if (timeout)
            timeout = std::max(*timeout, zero);
        io::deadline_t nearest = timers_.min_deadline();
        if (nearest.is_never())
            return timeout;
        auto left = std::max(std::chrono::ceil<std::chrono::nanoseconds>(*nearest - std::chrono::steady_clock::now()), zero);
        return timeout ? std::min(*timeout, left) : left;
    }

    // queued by other threads
    io::task_list remote_;
    std::mutex mtx_;
    // queued by the thread running the executor, touched by it only
    io::task_list local_;

    std::atomic<bool> stopped_ = false;
    // nested run()/iterate() calls, all on the owner thread
    int depth_ = 0;
    /*
    The thread inside run()/iterate(), none outside. Relaxed: a thread finds its own id here only if it has stored it
    itself, and it sees its own stores in order
    */
    std::atomic<std::thread::id> owner_;

    io::timer_queue timers_;
};

}
