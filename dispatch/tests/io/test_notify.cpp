#include <atomic>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "nio/io/base/notify.hpp"
#include "test_io.hpp"

using namespace std::chrono_literals;

namespace
{
using notify_t = io::notify<io::executor>;

io::task<io::errc> wait_for(notify_t& n)
{
    co_return co_await n.wait();
}
}

TEST_F(Io, NotifyWakesFromAnotherThread)
{
    result<io::errc> got;

    [](io::executor& e, result<io::errc>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        notify_t ready(e);
        std::jthread waker([&ready] {
            std::this_thread::sleep_for(10ms);
            ready.notify_one();
        });
        got.set(co_await ready.wait());
    }(e, got);

    EXPECT_EQ(got.get(), io::errc::ok);
}

TEST_F(Io, NotifyWakesManyTimes)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        notify_t ready(e);
        std::atomic<int> woken = 0;
        std::jthread waker([&ready, &woken] {
            for (int i = 0; i < 3; ++i) {
                ready.notify_one();
                // the next one after the waiter has taken this one
                while (woken.load() == i)
                    std::this_thread::sleep_for(1ms);
            }
        });
        std::vector<io::errc> results;
        for (int i = 0; i < 3; ++i) {
            results.push_back(co_await ready.wait());
            woken.fetch_add(1);
        }
        got.set(std::move(results));
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector { io::errc::ok, io::errc::ok, io::errc::ok }));
}

TEST_F(Io, NotifyKeepsOnePermit)
{
    result<std::pair<io::errc, io::errc>> got;

    [](io::executor& e, result<std::pair<io::errc, io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        notify_t ready(e);
        ready.notify_one();
        ready.notify_one();
        io::errc first = co_await ready.wait();
        io::errc second = co_await wait_for(ready).with_timeout(10ms);
        got.set(std::pair { first, second });
    }(e, got);

    EXPECT_EQ(got.get(), (std::pair { io::errc::ok, io::errc::timeout }));
}

TEST_F(Io, NotifyScopeEndsOnlyThatWait)
{
    result<std::pair<io::errc, io::errc>> got;

    [](io::executor& e, result<std::pair<io::errc, io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        notify_t ready(e);
        io::errc first = co_await wait_for(ready).with_timeout(10ms);
        std::jthread waker([&ready] { ready.notify_one(); });
        io::errc second = co_await ready.wait();
        got.set(std::pair { first, second });
    }(e, got);

    EXPECT_EQ(got.get(), (std::pair { io::errc::timeout, io::errc::ok }));
}

TEST_F(Io, NotifyCloseEndsTheWaitAndTheLaterOnes)
{
    result<std::pair<io::errc, io::errc>> got;

    [](io::executor& e, result<std::pair<io::errc, io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        notify_t ready(e);
        std::optional<io::errc> during;
        [](notify_t& ready, std::optional<io::errc>& during) -> io::bg_task {
            during = co_await ready.wait();
        }(ready, during);
        ready.close();
        ready.notify_one();
        co_await e.yield();
        io::errc after = co_await ready.wait();
        got.set(std::pair { during.value_or(io::errc::ok), after });
    }(e, got);

    EXPECT_EQ(got.get(), (std::pair { io::errc::cancelled, io::errc::cancelled }));
}

TEST(Notify, StopEndsTheWait)
{
    std::optional<io::errc> got;
    {
        io::executor e;
        std::optional<notify_t> ready;
        ready.emplace(e);
        [](io::executor& e, notify_t& ready, std::optional<io::errc>& got) -> io::bg_task {
            co_await e.jump_to_return_void();
            got = co_await ready.wait();
        }(e, *ready, got);
        e.iterate(0ns);
        e.stop();
        e.iterate(0ns);
    }

    EXPECT_EQ(got, io::errc::stopping_executor);
}
