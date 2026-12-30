#pragma once

#include <coroutine>
#include <cstddef>
#include <expected>
#include <optional>
#include <type_traits>
#include <utility>

#include <boost/intrusive/list.hpp>

#include "nio/core/invariant.hpp"
#include "nio/io/cancel_scope.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/executor_like.hpp"
#include "nio/io/task_node.hpp"
#include "nio/io/tasks.hpp"

namespace nio::io
{

// Kept by the one who waits; leaves the queue when destroyed
struct queue_node : boost::intrusive::list_base_hook<boost::intrusive::link_mode<boost::intrusive::auto_unlink>>
{
    task_node* task = nullptr;
};

template <typename T = void>
struct wait_queue;

enum struct queue_place_e
{
    to_back,
    to_front,
};

namespace details
{
    struct ignore_waiters_change
    {
        void operator()() const noexcept {}
    };

    template <typename T>
    struct value_queue_node : io::queue_node
    {
        std::optional<T> value;
    };
}

template <io::executor_like Executor, typename T = void, typename OnWaitersChanged = details::ignore_waiters_change>
struct [[nodiscard("co_await this!")]] queue_wait_awaiter
{
    using io_cancellable = void;
    using node_type = std::conditional_t<std::is_void_v<T>, io::queue_node, details::value_queue_node<T>>;
    using result_type = std::conditional_t<std::is_void_v<T>, io::errc, std::expected<T, io::errc>>;

    queue_wait_awaiter(Executor& e, io::wait_queue<T>& queue, io::queue_place_e place, OnWaitersChanged on_waiters_changed)
        : e_(e)
        , queue_(queue)
        , place_(place)
        , on_waiters_changed_(std::move(on_waiters_changed))
    {
    }

    // NOTE: move only before co_await
    queue_wait_awaiter(queue_wait_awaiter&& other) noexcept
        : queue_wait_awaiter(other.e_, other.queue_, other.place_, std::move(other.on_waiters_changed_))
    {
        NIO_INVARIANT(!other.wait_.is_linked());
    }

    queue_wait_awaiter& operator=(queue_wait_awaiter&&) = delete;

    static bool await_ready() noexcept
    {
        return false;
    }

    template <typename P>
    void await_suspend(std::coroutine_handle<P> waiter)
    {
        task_ = io::task_node { .task = waiter };
        if (place_ == io::queue_place_e::to_front) {
            queue_.push_front(wait_, &task_);
        } else {
            queue_.push_back(wait_, &task_);
        }
        scope_timer_.arm(e_, io::details::scope_of(waiter), [this](io::cancel_reason_e reason) {
            if (!queue_.remove(wait_)) {
                return; // woken already
            }
            on_waiters_changed_();
            task_.status = io::to_errc(reason);
            task_.task.resume();
        });
        on_waiters_changed_();
    }

    result_type await_resume()
    {
        scope_timer_.disarm();
        if constexpr (std::is_void_v<T>) {
            return task_.status;
        } else {
            if (task_.status != io::errc::ok) {
                return std::unexpected(task_.status);
            }
            // only wake_one() resumes with io::errc::ok
            NIO_INVARIANT(wait_.value);
            return std::move(*wait_.value);
        }
    }

private:
    Executor& e_;
    io::wait_queue<T>& queue_;
    io::queue_place_e place_;
    OnWaitersChanged on_waiters_changed_;
    io::task_node task_;
    node_type wait_;
    io::scope_timer<Executor> scope_timer_;
};

/*
Coroutines that wait for one thing, resumed in order with the io::errc the one who wakes picks

    // the one who waits
    io::errc ec = co_await readers_.wait(e_);

    // the one who wakes
    io::task_node* reader = readers_.pop_front();
    reader->status = io::errc::ok;
    reader->task.resume();

    void close() { io::resume_chain_later(e_, readers_.take_all(), io::errc::cancelled); }
*/
template <>
struct wait_queue<void>
{
    // on_waiters_changed runs when the wait enters the queue and when its scope takes it out
    template <io::executor_like Executor, typename OnWaitersChanged = details::ignore_waiters_change>
    io::queue_wait_awaiter<Executor, void, OnWaitersChanged> wait(Executor& e, io::queue_place_e place = io::queue_place_e::to_back, OnWaitersChanged on_waiters_changed = {})
    {
        return io::queue_wait_awaiter<Executor, void, OnWaitersChanged>(e, *this, place, std::move(on_waiters_changed));
    }

    void push_back(queue_node& w, task_node* task);
    void push_front(queue_node& w, task_node* task);
    // Precondition: !empty()
    task_node* pop_front();
    // Precondition: !empty()
    queue_node& front();

    bool remove(queue_node& w);

    bool empty() const noexcept;

    // for resume_chain() or resume_chain_later()
    [[nodiscard("ownership has been transferred to the caller")]]
    task_node* take_all(task_node* rest = nullptr);

    void resume_all(errc ec);

private:
    boost::intrusive::list<queue_node, boost::intrusive::constant_time_size<false>> waiters_;
};

/*
As wait_queue<void>, with a value for the one woken

    // the one who waits
    std::expected<frame_t, io::errc> frame = co_await frames_.wait(e_);

    // the one who wakes
    frames_.wake_one(std::move(received));
*/
template <typename T>
struct wait_queue
{
    template <io::executor_like Executor, typename OnWaitersChanged = details::ignore_waiters_change>
    io::queue_wait_awaiter<Executor, T, OnWaitersChanged> wait(Executor& e, io::queue_place_e place = io::queue_place_e::to_back, OnWaitersChanged on_waiters_changed = {})
    {
        return io::queue_wait_awaiter<Executor, T, OnWaitersChanged>(e, *this, place, std::move(on_waiters_changed));
    }

    void push_back(details::value_queue_node<T>& w, task_node* task) { queue_.push_back(w, task); }
    void push_front(details::value_queue_node<T>& w, task_node* task) { queue_.push_front(w, task); }
    bool remove(queue_node& w) { return queue_.remove(w); }
    bool empty() const noexcept { return queue_.empty(); }

    // Precondition: !empty()
    void wake_one(T value)
    {
        auto& w = static_cast<details::value_queue_node<T>&>(queue_.front());
        w.value.emplace(std::move(value));
        task_node* task = queue_.pop_front();
        task->status = io::errc::ok;
        task->task.resume();
    }
    // NOTE: resume the chain with an error, there is no value for it
    [[nodiscard("ownership has been transferred to the caller")]]
    task_node* take_all(task_node* rest = nullptr)
    {
        return queue_.take_all(rest);
    }

    // Precondition: ec != io::errc::ok
    void resume_all(errc ec)
    {
        NIO_INVARIANT(ec != io::errc::ok);
        queue_.resume_all(ec);
    }

private:
    wait_queue<void> queue_;
};

// Resumes a chain from take_all() with `ec`
void resume_chain(task_node* first, errc ec);

/*
As resume_chain(), once the executor gets to it, so the caller goes on first. `keep` lives until then. An empty chain
does not touch the executor

    io::resume_chain_later(e_, readers_.take_all(writers_.take_all()), io::errc::cancelled, intrusive_from_this());
*/
template <io::executor_like Executor, typename KeepAlive = std::nullptr_t>
void resume_chain_later(Executor& e, task_node* first, errc ec, KeepAlive keep = {})
{
    if (!first) {
        return;
    }
    [](Executor& e, task_node* first, errc ec, KeepAlive /*keep*/) -> io::bg_task {
        co_await e.yield();
        io::resume_chain(first, ec);
    }(e, first, ec, std::move(keep));
}

}
