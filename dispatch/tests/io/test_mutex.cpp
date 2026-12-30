#include <chrono>
#include <vector>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "nio/io/cancel_scope.hpp"
#include "nio/io/mutex.hpp"
#include "test_io.hpp"

using namespace std::chrono_literals;

using mutex_t = io::mutex;

namespace
{

// fires on the next iteration of the executor
io::deadline_t past_deadline()
{
    return io::deadline_t(std::chrono::steady_clock::now() - 1h);
}

}

TEST_F(Io, TurnGoesInOrder)
{
    result<std::vector<int>> order;

    [](io::executor& e, result<std::vector<int>>& order) -> io::bg_task {
        co_await e.jump_to_return_void();
        mutex_t mutex(e);

        io::errc ec = io::errc::ok;
        auto held = co_await mutex.acquire(ec);
        EXPECT_EQ(ec, io::errc::ok);

        std::vector<int> taken;
        // each waits for its turn by the time the call returns
        auto start_writing = [](mutex_t& mutex, std::vector<int>& taken, int id) -> io::bg_task {
            io::errc ec = io::errc::ok;
            auto held = co_await mutex.acquire(ec);
            EXPECT_EQ(ec, io::errc::ok);
            taken.push_back(id);
        };
        start_writing(mutex, taken, 1);
        start_writing(mutex, taken, 2);
        start_writing(mutex, taken, 3);
        EXPECT_TRUE(taken.empty());

        held.release(); // the lock goes to the writers one after another, right here
        order.set(taken);
    }(e, order);

    EXPECT_EQ(order.get(), (std::vector<int> { 1, 2, 3 }));
}

TEST_F(Io, TurnWaitTimesOut)
{
    result<io::errc> waited;

    [](io::executor& e, result<io::errc>& waited) -> io::bg_task {
        co_await e.jump_to_return_void();
        mutex_t mutex(e);

        io::errc ec = io::errc::ok;
        auto held = co_await mutex.acquire(ec);
        EXPECT_EQ(ec, io::errc::ok);

        auto waited_held = co_await mutex.acquire(ec).with_timeout(10ms);
        EXPECT_EQ(waited_held.m, nullptr);
        waited.set(ec);
    }(e, waited);

    EXPECT_EQ(waited.get(), io::errc::timeout);
}

TEST_F(Io, TurnPassesOverTheTimedOut)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        mutex_t mutex(e);

        io::errc ec = io::errc::ok;
        auto held = co_await mutex.acquire(ec);
        EXPECT_EQ(ec, io::errc::ok);

        std::vector<io::errc> results(2, io::errc::unknown);
        // each waits for the lock by the time the call returns
        auto start_writing = [](mutex_t& mutex, io::errc& result, io::deadline_t deadline) -> io::bg_task {
            io::errc ec = io::errc::ok;
            auto held = co_await mutex.acquire(ec).with_deadline(deadline);
            result = ec;
        };
        start_writing(mutex, results[0], past_deadline());
        start_writing(mutex, results[1], {});

        // two iterations: the expired timer has fired whatever the order of timers and tasks in an iteration
        co_await e.jump_to_return_void();
        co_await e.jump_to_return_void();
        EXPECT_EQ(results[0], io::errc::timeout);
        EXPECT_EQ(results[1], io::errc::unknown); // still waits

        held.release();
        got.set(results);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::timeout, io::errc::ok }));
}

TEST_F(Io, TurnTakenBeforeTheDeadline)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        mutex_t mutex(e);

        io::errc ec = io::errc::ok;
        auto held = co_await mutex.acquire(ec);
        EXPECT_EQ(ec, io::errc::ok);

        std::vector<io::errc> results(2, io::errc::unknown);
        // waits for the lock by the time the call returns
        [](mutex_t& mutex, std::vector<io::errc>& results) -> io::bg_task {
            io::errc ec = io::errc::ok;
            auto first = co_await mutex.acquire(ec).with_deadline(past_deadline());
            results[0] = ec;
            auto second = co_await mutex.acquire(ec); // it holds the lock itself, so this one waits until close()
            results[1] = ec;
        }(mutex, results);

        held.release(); // the lock goes to the waiting one before its expired timer fires
        EXPECT_EQ(results[0], io::errc::ok);

        // two iterations: a timer left behind would have fired and woken the second wait with timeout
        co_await e.jump_to_return_void();
        co_await e.jump_to_return_void();
        EXPECT_EQ(results[1], io::errc::unknown);

        mutex.cancel_waiting(io::errc::cancelled);
        co_await e.jump_to_return_void(); // close() wakes the waiting one once the caller has gone on
        got.set(results);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::ok, io::errc::cancelled }));
}

TEST_F(Io, TurnCloseWakesTheWaiting)
{
    result<io::errc> waited;

    [](io::executor& e, result<io::errc>& waited) -> io::bg_task {
        co_await e.jump_to_return_void();
        mutex_t mutex(e);

        io::errc ec = io::errc::ok;
        auto held = co_await mutex.acquire(ec);
        EXPECT_EQ(ec, io::errc::ok);

        io::errc woken = io::errc::unknown;
        // waits for the lock by the time the call returns
        [](mutex_t& mutex, io::errc& woken) -> io::bg_task {
            io::errc ec = io::errc::ok;
            auto held = co_await mutex.acquire(ec);
            woken = ec;
        }(mutex, woken);

        mutex.cancel_waiting(io::errc::cancelled);
        held.release();
        EXPECT_EQ(woken, io::errc::unknown); // not from within close()
        co_await e.jump_to_return_void();
        waited.set(woken);
    }(e, waited);

    EXPECT_EQ(waited.get(), io::errc::cancelled);
}

TEST_F(Io, TurnWaiterDestroyed)
{
    result<io::errc> got;

    [](io::executor& e, result<io::errc>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        mutex_t mutex(e);

        io::errc ec = io::errc::ok;
        auto held = co_await mutex.acquire(ec);
        EXPECT_EQ(ec, io::errc::ok);

        {
            io::errc waiting_ec = io::errc::unknown;
            auto waiting = mutex.acquire(waiting_ec).with_deadline(past_deadline());
            waiting.raw_handle().resume(); // in the queue, its timer armed
        } // the frame is destroyed while it waits

        held.release();
        // two iterations: a timer left behind would have fired here
        co_await e.jump_to_return_void();
        co_await e.jump_to_return_void();

        auto again = co_await mutex.acquire(ec);
        got.set(ec);
    }(e, got);

    EXPECT_EQ(got.get(), io::errc::ok);
}

TEST_F(Io, TurnHolderPassesOnWhenDestroyed)
{
    result<std::vector<int>> order;

    [](io::executor& e, result<std::vector<int>>& order) -> io::bg_task {
        co_await e.jump_to_return_void();
        mutex_t mutex(e);
        std::vector<int> taken;

        io::errc ec = io::errc::ok;
        {
            auto held = co_await mutex.acquire(ec);
            [](mutex_t& mutex, std::vector<int>& taken) -> io::bg_task {
                io::errc ec = io::errc::ok;
                auto held = co_await mutex.acquire(ec);
                taken.push_back(2);
            }(mutex, taken);
            auto moved = std::move(held);
            held.release(); // empty: the lock stays with `moved`
            taken.push_back(1);
        } // `moved` passes the lock on, right here

        auto again = co_await mutex.acquire(ec);
        taken.push_back(3);
        order.set(taken);
    }(e, order);

    EXPECT_EQ(order.get(), (std::vector<int> { 1, 2, 3 }));
}
