#include <chrono>
#include <vector>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "nio/io/base/event.hpp"
#include "nio/io/cancel_scope.hpp"
#include "test_io.hpp"

using namespace std::chrono_literals;

using event_t = io::event<io::executor>;

TEST_F(Io, EventPermitsCollapse)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        event_t ev(e);
        ev.notify();
        ev.notify();
        ev.notify();
        std::vector<io::errc> r;
        r.push_back(co_await ev.wait());
        r.push_back(co_await io::with_timeout(10ms, ev.wait()));
        got.set(r);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::ok, io::errc::timeout }));
}

TEST_F(Io, EventNotifyWakesTheFirst)
{
    result<std::vector<int>> got;

    [](io::executor& e, result<std::vector<int>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        event_t ev(e);
        std::vector<int> woken;
        auto start_waiting = [](event_t& ev, std::vector<int>& woken, int id) -> io::bg_task {
            const io::errc ec = co_await ev.wait();
            EXPECT_EQ(ec, io::errc::ok);
            woken.push_back(id);
        };
        start_waiting(ev, woken, 1);
        start_waiting(ev, woken, 2);

        std::vector<int> r;
        ev.notify();
        r.insert(r.end(), woken.begin(), woken.end());
        r.push_back(0);
        ev.notify();
        r.insert(r.end(), woken.begin(), woken.end());
        got.set(r);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<int> { 1, 0, 1, 2 }));
}

TEST_F(Io, EventNotifyLaterResumesThroughTheExecutor)
{
    result<std::vector<bool>> got;

    [](io::executor& e, result<std::vector<bool>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        event_t ev(e);
        bool woken = false;
        auto start_waiting = [](event_t& ev, bool& woken) -> io::bg_task {
            (void) co_await ev.wait();
            woken = true;
        };
        start_waiting(ev, woken);

        std::vector<bool> r;
        ev.notify_later();
        r.push_back(woken);
        co_await e.jump_to_return_void();
        r.push_back(woken);
        got.set(r);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<bool> { false, true }));
}

TEST_F(Io, EventWaitEndedByTheScopeLeavesTheQueue)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        event_t ev(e);
        std::vector<io::errc> r;
        r.push_back(co_await io::with_timeout(10ms, ev.wait()));
        ev.notify();
        r.push_back(co_await io::with_timeout(10ms, ev.wait()));
        got.set(r);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::timeout, io::errc::ok }));
}

TEST_F(Io, EventWaiterDestroyed)
{
    result<io::errc> got;

    [](io::executor& e, result<io::errc>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        event_t ev(e);
        {
            auto waiting = io::with_timeout(10ms, ev.wait());
            waiting.raw_handle().resume(); // waits, its timer armed
        } // the frame is destroyed while it waits

        // a timer left behind would fire within this sleep
        (void) co_await e.async_sleep_for(30ms);
        ev.notify(); // nobody waits: a permit
        got.set(co_await ev.wait());
    }(e, got);

    EXPECT_EQ(got.get(), io::errc::ok);
}
