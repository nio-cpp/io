#include <chrono>
#include <expected>
#include <string>
#include <thread>
#include <tuple>
#include <utility>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "nio/io/base/oneshot.hpp"
#include "nio/io/cancel_scope.hpp"
#include "test_io.hpp"

using namespace std::chrono_literals;

namespace
{
using got_t = std::expected<std::string, io::errc>;

io::task<got_t> wait_for(io::executor& e, io::oneshot<std::string>& line)
{
    co_return co_await line.wait(e);
}
}

TEST_F(Io, OneshotGivesWhatAnotherThreadSends)
{
    result<std::pair<got_t, bool>> got;

    [](io::executor& e, result<std::pair<got_t, bool>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::oneshot<std::string> line;
        bool taken = false;
        std::jthread sender([sender = line.take_sender(), &taken]() mutable {
            std::this_thread::sleep_for(10ms);
            taken = std::move(sender).send("hello");
        });
        got_t value = co_await line.wait(e);
        sender.join();
        got.set(std::pair { value, taken });
    }(e, got);

    EXPECT_EQ(got.get(), (std::pair { got_t("hello"), true }));
}

TEST_F(Io, OneshotKeepsWhatIsSentBeforeTheWait)
{
    result<got_t> got;

    [](io::executor& e, result<got_t>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::oneshot<std::string> line;
        EXPECT_TRUE(line.take_sender().send("early"));
        got.set(co_await line.wait(e));
    }(e, got);

    EXPECT_EQ(got.get(), got_t("early"));
}

TEST_F(Io, OneshotOfVoidWakes)
{
    result<std::expected<void, io::errc>> got;

    [](io::executor& e, result<std::expected<void, io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::oneshot<> wakeup;
        std::jthread sender([sender = wakeup.take_sender()]() mutable { (void) std::move(sender).send(); });
        got.set(co_await wakeup.wait(e));
    }(e, got);

    EXPECT_EQ(got.get(), (std::expected<void, io::errc>()));
}

TEST_F(Io, OneshotScopeEndsTheWaitButNotTheValue)
{
    result<std::tuple<got_t, bool, got_t>> got;

    [](io::executor& e, result<std::tuple<got_t, bool, got_t>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::oneshot<std::string> line;
        io::oneshot_sender<std::string> sender = line.take_sender();
        got_t first = co_await wait_for(e, line).with_timeout(10ms);
        const bool sent = std::move(sender).send("late");
        got.set(std::tuple { first, sent, co_await line.wait(e) });
    }(e, got);

    EXPECT_EQ(got.get(), (std::tuple { got_t(std::unexpected(io::errc::timeout)), true, got_t("late") }));
}

TEST_F(Io, OneshotMovedBetweenWaits)
{
    result<got_t> got;

    [](io::executor& e, result<got_t>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::oneshot<std::string> line;
        io::oneshot_sender<std::string> sender = line.take_sender();
        (void) co_await wait_for(e, line).with_timeout(10ms);
        io::oneshot<std::string> moved = std::move(line);
        EXPECT_TRUE(std::move(sender).send("moved"));
        got.set(co_await moved.wait(e));
    }(e, got);

    EXPECT_EQ(got.get(), got_t("moved"));
}

TEST(Oneshot, SendAfterTheOneshotIsGoneFindsNobody)
{
    std::optional<io::oneshot_sender<std::string>> sender;
    {
        io::oneshot<std::string> line;
        sender.emplace(line.take_sender());
    }
    EXPECT_FALSE(std::move(*sender).send("late"));
}

TEST(Oneshot, StopEndsTheWait)
{
    std::optional<io::oneshot_sender<std::string>> sender;
    std::optional<got_t> got;
    {
        io::executor e;
        [](io::executor& e, std::optional<io::oneshot_sender<std::string>>& sender, std::optional<got_t>& got) -> io::bg_task {
            co_await e.jump_to_return_void();
            io::oneshot<std::string> line;
            sender.emplace(line.take_sender());
            got = co_await line.wait(e);
        }(e, sender, got);
        e.iterate(0ns);
    } // the destructor of the executor stops it

    EXPECT_EQ(got, got_t(std::unexpected(io::errc::stopping_executor)));
    EXPECT_FALSE(std::move(*sender).send("late")); //-V1007
}

TEST_F(Io, OneshotSenderGoneUnsentCancels)
{
    result<std::pair<got_t, got_t>> got;

    [](io::executor& e, result<std::pair<got_t, got_t>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::oneshot<std::string> before;
        (void) before.take_sender();
        io::oneshot<std::string> during;
        std::jthread sender([sender = during.take_sender()] { std::this_thread::sleep_for(10ms); });
        got_t first = co_await before.wait(e);
        got_t second = co_await during.wait(e);
        got.set(std::pair { first, second });
    }(e, got);

    EXPECT_EQ(got.get(), (std::pair { got_t(std::unexpected(io::errc::cancelled)), got_t(std::unexpected(io::errc::cancelled)) }));
}
