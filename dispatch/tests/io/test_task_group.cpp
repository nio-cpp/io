#include <chrono>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "nio/io/task_group.hpp"
#include "test_io.hpp"

using namespace std::chrono_literals;

namespace
{
using group_t = io::task_group<int>;
using errc_group_t = io::task_group<io::errc>;

io::task<int> value_after(io::executor& e, std::chrono::milliseconds delay, int value)
{
    if (co_await e.async_sleep_for(delay) != io::errc::ok)
        co_return -1;
    co_return value;
}

io::task<io::errc> sleep(io::executor& e, std::chrono::milliseconds delay)
{
    co_return co_await e.async_sleep_for(delay);
}

io::task<int> throw_after(io::executor& e, std::chrono::milliseconds delay)
{
    (void) co_await e.async_sleep_for(delay);
    throw std::runtime_error("failed");
}

io::task<void> void_throw_after(io::executor& e, std::chrono::milliseconds delay)
{
    (void) co_await e.async_sleep_for(delay);
    throw std::runtime_error("failed");
}

template <typename T, std::same_as<io::task<std::optional<T>>>... Tasks>
io::task<std::optional<T>> first_value(io::executor& e, Tasks... tasks)
{
    io::task_group<std::optional<T>> group(e, co_await io::this_coro::scope);
    (group.start(std::move(tasks)), ...);
    for (;;) {
        auto done = co_await io::uncancellable(group.next());
        if (done->value || group.empty()) {
            group.cancel();
            co_await group.close();
            co_return std::move(done->value);
        }
    }
}

io::task<std::optional<int>> optional_after(io::executor& e, std::chrono::milliseconds delay, std::optional<int> value)
{
    if (co_await e.async_sleep_for(delay) != io::errc::ok)
        co_return std::nullopt;
    co_return value;
}

// An object that owns a group and is kept by the task it runs there
struct group_owner
{
    explicit group_owner(io::executor& e)
        : group(e)
    {
    }

    io::task_group<> group;
};

io::task<void> keep_owner(io::executor& e, std::unique_ptr<group_owner> /*owner*/, result<void>& ended)
{
    (void) co_await e.async_sleep_for(10ms);
    ended.set();
}

// Waits once more after the stop has ended the first wait, as a soft close does: that wait ends in the next round of the stop
io::task<void> sleep_twice(io::executor& e)
{
    (void) co_await e.async_sleep_for(1h);
    (void) co_await e.async_sleep_for(1h);
}

io::task<std::vector<io::errc>> sleep_under_caller(io::executor& e)
{
    errc_group_t group(e, co_await io::this_coro::scope);
    group.start(sleep(e, 1h));
    group.start(sleep(e, 1h));
    std::vector<io::errc> ends;
    while (!group.empty())
        ends.push_back((co_await io::uncancellable(group.next()))->value);
    co_await group.close();
    co_return ends;
}
}

TEST_F(Io, TaskGroupNextInOrderOfEnding)
{
    result<std::vector<io::task_done<int>>> got;

    [](io::executor& e, result<std::vector<io::task_done<int>>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        group_t group(e);
        group.start(value_after(e, 60ms, 10));
        group.start(value_after(e, 20ms, 11));
        group.start(value_after(e, 40ms, 12));
        std::vector<io::task_done<int>> ended;
        while (!group.empty())
            ended.push_back(*co_await group.next());
        co_await group.close();
        got.set(std::move(ended));
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<io::task_done<int>> { { 1, 11 }, { 2, 12 }, { 0, 10 } }));
}

TEST_F(Io, TaskGroupCancelEndsTheTasks)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        errc_group_t group(e);
        group.start(sleep(e, 1h));
        group.start(sleep(e, 1h));
        group.cancel();
        std::vector<io::errc> ends;
        while (!group.empty())
            ends.push_back((co_await group.next())->value);
        co_await group.close();
        got.set(std::move(ends));
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector { io::errc::cancelled, io::errc::cancelled }));
}

TEST_F(Io, TaskGroupParentEndsTheTasks)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        got.set(co_await sleep_under_caller(e).with_timeout(20ms));
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector { io::errc::timeout, io::errc::timeout }));
}

TEST_F(Io, TaskGroupNextTimeoutLeavesTheTasks)
{
    result<std::pair<io::errc, int>> got;

    [](io::executor& e, result<std::pair<io::errc, int>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        group_t group(e);
        group.start(value_after(e, 40ms, 7));
        auto first = co_await io::with_timeout(10ms, group.next());
        auto second = co_await group.next();
        co_await group.close();
        got.set(std::pair { first.error(), second->value });
    }(e, got);

    EXPECT_EQ(got.get(), (std::pair { io::errc::timeout, 7 }));
}

TEST_F(Io, TaskGroupCloseWaitsWithoutCancelling)
{
    using got_t = std::pair<std::vector<io::errc>, std::optional<std::size_t>>;
    result<got_t> got;

    [](io::executor& e, result<got_t>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        errc_group_t group(e);
        group.start(sleep(e, 20ms));
        group.start(sleep(e, 10ms));
        co_await group.close();
        std::optional<std::size_t> refused = group.start(sleep(e, 1ms));
        std::vector<io::errc> ends;
        while (!group.empty())
            ends.push_back((co_await group.next())->value);
        got.set(got_t { std::move(ends), refused });
    }(e, got);

    EXPECT_EQ(got.get(), (got_t { { io::errc::ok, io::errc::ok }, std::nullopt }));
}

TEST_F(Io, TaskGroupCloseWakesEveryone)
{
    result<int> got;

    [](io::executor& e, result<int>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        errc_group_t group(e);
        group.start(sleep(e, 20ms));
        int closed = 0;
        auto wait_closed = [](errc_group_t& group, int& closed) -> io::task<void> {
            co_await group.close();
            ++closed;
        };
        auto other = wait_closed(group, closed).start();
        co_await wait_closed(group, closed);
        co_await other;
        (void) co_await group.next();
        got.set(closed);
    }(e, got);

    EXPECT_EQ(got.get(), 2);
}

TEST_F(Io, TaskGroupCancelDoesNotReachLaterTasks)
{
    result<std::pair<io::errc, io::errc>> got;

    [](io::executor& e, result<std::pair<io::errc, io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        errc_group_t group(e);
        group.start(sleep(e, 1h));
        group.cancel();
        auto cancelled = co_await group.next();
        group.start(sleep(e, 10ms));
        auto later = co_await group.next();
        co_await group.close();
        got.set(std::pair { cancelled->value, later->value });
    }(e, got);

    EXPECT_EQ(got.get(), (std::pair { io::errc::cancelled, io::errc::ok }));
}

TEST_F(Io, TaskGroupNextRethrows)
{
    result<std::string> got;

    [](io::executor& e, result<std::string>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        group_t group(e);
        group.start(throw_after(e, 10ms));
        std::string what;
        try {
            (void) co_await group.next();
        } catch (const std::runtime_error& exc) {
            what = exc.what();
        }
        co_await group.close();
        got.set(std::move(what));
    }(e, got);

    EXPECT_EQ(got.get(), "failed");
}

TEST_F(Io, TaskGroupCloseRethrows)
{
    result<std::pair<std::string, bool>> got;

    [](io::executor& e, result<std::pair<std::string, bool>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::task_group<> group(e);
        group.start(void_throw_after(e, 10ms));
        std::string what;
        try {
            co_await group.close();
        } catch (const std::runtime_error& exc) {
            what = exc.what();
        }
        got.set(std::pair { std::move(what), group.empty() });
    }(e, got);

    EXPECT_EQ(got.get(), (std::pair { std::string("failed"), false }));
}

TEST_F(Io, TaskGroupFirstValueOverNext)
{
    using got_t = std::pair<std::optional<int>, bool>;
    result<got_t> got;

    [](io::executor& e, result<got_t>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        const auto started = std::chrono::steady_clock::now();
        std::optional<int> winner = co_await first_value<int>(e, optional_after(e, 1ms, std::nullopt), optional_after(e, 20ms, 7), optional_after(e, 1h, 9));
        got.set(got_t { winner, std::chrono::steady_clock::now() - started < 1s });
    }(e, got);

    EXPECT_EQ(got.get(), (got_t { 7, true }));
}

TEST_F(Io, TaskGroupDestroyedByTheEndOfItsTask)
{
    result<void> ended;

    [](io::executor& e, result<void>& ended) -> io::bg_task {
        co_await e.jump_to_return_void();
        auto owner = std::make_unique<group_owner>(e);
        group_owner& kept = *owner;
        kept.group.start(keep_owner(e, std::move(owner), ended));
    }(e, ended);

    ended.get();
    // the executor goes on after the owner is gone
    result<io::errc> slept;
    [](io::executor& e, result<io::errc>& slept) -> io::bg_task {
        co_await e.jump_to_return_void();
        slept.set(co_await e.async_sleep_for(1ms));
    }(e, slept);
    EXPECT_EQ(slept.get(), io::errc::ok);
}

// the stop of the executor may wake close() before the tasks
TEST_F(Io, TaskGroupCloseOutlastsTheStop)
{
    result<void> closing;
    result<std::size_t> after;

    [](io::executor& e, result<void>& closing, result<std::size_t>& after) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::task_group<> group(e);
        group.start(sleep_twice(e));
        closing.set();
        co_await group.close();
        after.set(group.running());
    }(e, closing, after);

    closing.get();
    e.stop();
    EXPECT_EQ(after.get(), 0u);
}
