#pragma once

#include <utility>

#include "nio/core/invariant.hpp"
#include "nio/io/base/wait_queue.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/executor_like.hpp"
#include "nio/io/tasks.hpp"

namespace nio::io
{

/*
Mutex for coroutines of one executor; the waiting ones get it in the order they came

    auto held = co_await read_mutex_.acquire(ec);
    if (ec != io::errc::ok)
        co_return;
    co_await basic_.async_read_some(e_, buffer, n, ec);
    // `held` passes the lock on

    void close() { read_mutex_.cancel_waiting(io::errc::cancelled); }
*/
template <io::executor_like Executor>
struct basic_mutex
{
    explicit basic_mutex(Executor& e) noexcept
        : e_(e)
    {
    }

    basic_mutex(basic_mutex&&) = delete;
    basic_mutex& operator=(basic_mutex&&) = delete;

    Executor& executor() const noexcept
    {
        return e_;
    }

    struct [[nodiscard("the lock is passed on at once")]] holder
    {
        holder() = default;

        explicit holder(basic_mutex* m) noexcept
            : m(m)
        {
        }

        holder(holder&& other) noexcept
            : m(std::exchange(other.m, nullptr))
        {
        }

        holder& operator=(holder&& other) noexcept
        {
            std::swap(m, other.m);
            return *this;
        }

        ~holder() { release(); }

        void release()
        {
            if (m)
                std::exchange(m, nullptr)->pass_on();
        }

        basic_mutex* m = nullptr;
    };

    io::task<holder> acquire(io::errc& ec)
    {
        ec = io::errc::ok;
        if (!busy_ && waiting_.empty()) {
            busy_ = true;
            co_return holder(this);
        }

        ec = co_await waiting_.wait(e_);
        if (ec != io::errc::ok)
            co_return holder();
        // the one before passed the lock on, busy_ stays set
        co_return holder(this);
    }

    // NOTE: the waiting ones keep the owner of the mutex alive themselves
    void cancel_waiting(io::errc ec)
    {
        NIO_INVARIANT_MSG("io::mutex::cancel_waiting() with io::errc::ok would make every waiting one a holder", ec != io::errc::ok);
        io::resume_chain_later(e_, waiting_.take_all(), ec);
    }

private:
    void pass_on()
    {
        if (waiting_.empty()) {
            busy_ = false;
            return;
        }
        io::task_node* next = waiting_.pop_front();
        next->status = io::errc::ok;
        next->task.resume();
    }

    Executor& e_;
    bool busy_ = false;
    io::wait_queue<> waiting_;
};

}
