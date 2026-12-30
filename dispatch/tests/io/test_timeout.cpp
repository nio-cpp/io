#include <chrono>

#include <gtest/gtest.h>

#include "nio/io/timeout.hpp"

using namespace std::chrono_literals;
namespace io = nio::io;

TEST(Timeout, ToDeadlineFromGivenNow)
{
    const auto now = std::chrono::steady_clock::time_point {} + 1h;
    const auto deadline = io::timeout_t(5s).to_deadline(now);
    EXPECT_EQ(deadline, io::deadline_t(now + 5s));
}

TEST(Timeout, InfiniteToDeadlineIsNever)
{
    EXPECT_EQ(io::timeout_t::infinity.to_deadline(), io::deadline_t::never);
    EXPECT_EQ(io::timeout_t::infinity.to_deadline(std::chrono::steady_clock::time_point {}), io::deadline_t::never);
}

TEST(Timeout, TooLongIsInfinite)
{
    EXPECT_TRUE(io::timeout_t(std::chrono::hours::max()).is_infinity());
    EXPECT_TRUE(io::timeout_t(std::chrono::nanoseconds::max()).is_infinity());
    EXPECT_FALSE(io::timeout_t(std::chrono::nanoseconds::max() - std::chrono::nanoseconds(1)).is_infinity());
}

TEST(Timeout, TooLongToDeadlineIsNever)
{
    EXPECT_EQ(io::timeout_t(std::chrono::nanoseconds::max() - std::chrono::nanoseconds(1)).to_deadline(), io::deadline_t::never);
}

TEST(Deadline, DefaultIsNever)
{
    EXPECT_EQ(io::deadline_t(), io::deadline_t::never);
    EXPECT_TRUE(io::deadline_t::never.is_never());
    EXPECT_EQ(io::deadline_t::never.timeout_left().is_infinity(), true);
}

TEST(Deadline, ExpiredHasPassed)
{
    EXPECT_EQ(io::deadline_t::expired, io::deadline_t(std::chrono::steady_clock::time_point {}));
    EXPECT_TRUE(io::deadline_t::expired.is_expired());
}

// Everything but the clock is constexpr: settings with a timeout can be constexpr
TEST(Timeout, Constexpr)
{
    constexpr std::chrono::steady_clock::time_point now {};
    constexpr io::timeout_t timeout(5s);
    static_assert(!timeout.is_infinity() && *timeout == 5s);
    static_assert(timeout.to_deadline(now) == io::deadline_t(now + 5s));
    static_assert(io::timeout_t::infinity.to_deadline(now).is_never());
    static_assert(io::timeout_t(std::chrono::hours::max()).is_infinity());
    static_assert(*io::deadline_t(now + 1s) == now + 1s);
    static_assert([] {
        io::deadline_t deadline(std::chrono::steady_clock::time_point {});
        deadline.reset();
        return deadline.is_never();
    }());
}
