#include <chrono>
#include <memory>
#include <vector>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>

#include "nio/io/timer_queue.hpp"

using namespace std::chrono_literals;
namespace io = nio::io;

namespace
{
io::deadline_t past_deadline()
{
    return io::deadline_t(std::chrono::steady_clock::now() - 1h);
}

io::deadline_t future_deadline()
{
    return io::deadline_t(std::chrono::steady_clock::now() + 1h);
}
}

TEST(TimerQueue, ExpiredNodeFiresAndUnlinks)
{
    io::timer_queue q;
    io::timer_node node;
    bool fired = false;

    q.add(node, past_deadline(), [&](io::timer_fired_e) { fired = true; });
    EXPECT_TRUE(node.is_linked());

    q.run_expired();

    ASSERT_TRUE(fired);
    EXPECT_FALSE(node.is_linked());
}

TEST(TimerQueue, FutureNodeSurvivesRunExpired)
{
    io::timer_queue q;
    io::timer_node node;
    bool fired = false;

    q.add(node, future_deadline(), [&](io::timer_fired_e) { fired = true; });
    q.run_expired();

    EXPECT_FALSE(fired);
    EXPECT_TRUE(node.is_linked());

    q.cancel(node);
}

TEST(TimerQueue, MinDeadlineTracksEarliestRegardlessOfInsertionOrder)
{
    io::timer_queue q;
    io::timer_node a, b, c;

    EXPECT_EQ(q.min_deadline(), io::deadline_t::never);

    auto t0 = std::chrono::steady_clock::now();
    io::deadline_t earliest(t0 + 10min);
    q.add(a, io::deadline_t(t0 + 30min), [](io::timer_fired_e) {});
    q.add(b, earliest, [](io::timer_fired_e) {});
    q.add(c, io::deadline_t(t0 + 20min), [](io::timer_fired_e) {});

    EXPECT_EQ(q.min_deadline(), earliest);

    q.cancel(a);
    q.cancel(b);
    q.cancel(c);
    EXPECT_EQ(q.min_deadline(), io::deadline_t::never);
}

TEST(TimerQueue, RunExpiredOnlyPopsExpiredOnes)
{
    io::timer_queue q;
    io::timer_node past_node, future_node;
    bool past_fired = false;
    bool future_fired = false;

    q.add(past_node, past_deadline(), [&](io::timer_fired_e) { past_fired = true; });
    q.add(future_node, future_deadline(), [&](io::timer_fired_e) { future_fired = true; });

    q.run_expired();

    EXPECT_TRUE(past_fired);
    EXPECT_FALSE(future_fired);
    EXPECT_FALSE(past_node.is_linked());
    EXPECT_TRUE(future_node.is_linked());

    q.cancel(future_node);
}

TEST(TimerQueue, CancelBeforeExpiryPreventsCallback)
{
    io::timer_queue q;
    io::timer_node node;
    bool fired = false;

    q.add(node, future_deadline(), [&](io::timer_fired_e) { fired = true; });
    EXPECT_TRUE(q.cancel(node));
    EXPECT_FALSE(node.is_linked());

    q.run_expired();
    EXPECT_FALSE(fired);
}

TEST(TimerQueue, CancelIsNoOpOnceAlreadyFired)
{
    io::timer_queue q;
    io::timer_node node;

    q.add(node, past_deadline(), [](io::timer_fired_e) {});
    q.run_expired();

    EXPECT_FALSE(node.is_linked());
    EXPECT_FALSE(q.cancel(node));
}

TEST(TimerQueue, DoubleCancelIsSafe)
{
    io::timer_queue q;
    io::timer_node node;

    q.add(node, future_deadline(), [](io::timer_fired_e) {});
    EXPECT_TRUE(q.cancel(node));
    EXPECT_FALSE(q.cancel(node));
}

TEST(TimerQueue, CancelReleasesCapturedState)
{
    io::timer_queue q;
    io::timer_node node;

    auto marker = std::make_shared<int>(42);
    EXPECT_EQ(marker.use_count(), 1);

    q.add(node, future_deadline(), [marker](io::timer_fired_e) {});
    EXPECT_EQ(marker.use_count(), 2);

    q.cancel(node);
    EXPECT_EQ(marker.use_count(), 1);
}

TEST(TimerQueue, RunExpiredReleasesCapturedStateAfterInvoking)
{
    io::timer_queue q;
    io::timer_node node;

    auto marker = std::make_shared<int>(7);
    q.add(node, past_deadline(), [marker](io::timer_fired_e) {});
    EXPECT_EQ(marker.use_count(), 2);

    q.run_expired();
    EXPECT_EQ(marker.use_count(), 1);
}

TEST(TimerQueue, ClearReleasesCapturedState)
{
    io::timer_queue q;
    io::timer_node node;

    auto marker = std::make_shared<int>(7);
    q.add(node, future_deadline(), [marker](io::timer_fired_e) {});
    EXPECT_EQ(marker.use_count(), 2);

    q.clear();
    EXPECT_EQ(marker.use_count(), 1);
}

// An expired one not yet picked up by run_expired() is unlinked too, uncalled
TEST(TimerQueue, ClearCallsNobodyAndEmptiesQueue)
{
    io::timer_queue q;
    io::timer_node a, b;
    int calls = 0;

    q.add(a, future_deadline(), [&](io::timer_fired_e) { ++calls; });
    q.add(b, past_deadline(), [&](io::timer_fired_e) { ++calls; });

    q.clear();

    EXPECT_EQ(calls, 0);
    EXPECT_TRUE(q.empty());
    EXPECT_FALSE(a.is_linked());
    EXPECT_FALSE(b.is_linked());
}

TEST(TimerQueue, ReentrantAddOfAlreadyExpiredNodeIsPickedUpBySameSweep)
{
    io::timer_queue q;
    io::timer_node a, b;
    std::vector<int> order;

    // like a woken coroutine that at once starts an operation with an expired deadline
    q.add(a, past_deadline(), [&](io::timer_fired_e) {
        order.push_back(1);
        q.add(b, past_deadline(), [&](io::timer_fired_e) { order.push_back(2); });
    });

    q.run_expired();

    ASSERT_EQ(order.size(), 2u);
    EXPECT_EQ(order[0], 1);
    EXPECT_EQ(order[1], 2);
    EXPECT_FALSE(b.is_linked());
}

TEST(TimerQueue, ReentrantCancelOfSiblingInSameBatchPreventsItsCallback)
{
    io::timer_queue q;
    io::timer_node a, b;
    bool b_fired = false;

    auto now = std::chrono::steady_clock::now();
    q.add(a, io::deadline_t(now - 2h), [&](io::timer_fired_e) {
        q.cancel(b);
    });
    q.add(b, io::deadline_t(now - 1h), [&](io::timer_fired_e) { b_fired = true; });

    q.run_expired();

    EXPECT_FALSE(b_fired);
    EXPECT_FALSE(b.is_linked());
}

TEST(TimerQueue, ReentrantClearFromWithinACallbackIsSafe)
{
    io::timer_queue q;
    io::timer_node a, b, c;
    bool b_seen = false, c_seen = false;

    auto now = std::chrono::steady_clock::now();
    q.add(a, io::deadline_t(now - 3h), [&](io::timer_fired_e) {
        q.clear();
    });
    q.add(b, io::deadline_t(now - 2h), [&](io::timer_fired_e) { b_seen = true; });
    q.add(c, io::deadline_t(now + 1h), [&](io::timer_fired_e) { c_seen = true; });

    q.run_expired();

    EXPECT_FALSE(b_seen);
    EXPECT_FALSE(c_seen);
    EXPECT_TRUE(q.empty());
}

TEST(TimerQueue, ReentrantRunExpiredNestedCallDoesNotDoubleInvoke)
{
    io::timer_queue q;
    io::timer_node a, b;
    int b_calls = 0;

    auto now = std::chrono::steady_clock::now();
    q.add(a, io::deadline_t(now - 2h), [&](io::timer_fired_e) {
        q.run_expired();
    });
    q.add(b, io::deadline_t(now - 1h), [&](io::timer_fired_e) { ++b_calls; });

    q.run_expired();

    EXPECT_EQ(b_calls, 1);
}

TEST(TimerQueue, FireStoppingFiresEveryoneWithTheReason)
{
    io::timer_queue q;
    io::timer_node a, b;
    std::vector<io::timer_fired_e> fired;

    q.add(a, future_deadline(), [&](io::timer_fired_e why) { fired.push_back(why); });
    q.add(b, io::deadline_t::never, [&](io::timer_fired_e why) { fired.push_back(why); });
    q.fire_stopping();

    EXPECT_EQ(fired, (std::vector { io::timer_fired_e::stopping_executor, io::timer_fired_e::stopping_executor }));
    EXPECT_TRUE(q.empty());
}

TEST(TimerQueue, NeverWaitsForTheStopOnly)
{
    io::timer_queue q;
    io::timer_node node;
    std::vector<io::timer_fired_e> fired;

    q.add(node, io::deadline_t::never, [&](io::timer_fired_e why) { fired.push_back(why); });
    q.run_expired();
    EXPECT_EQ(q.min_deadline(), io::deadline_t::never);
    q.fire_stopping();

    EXPECT_EQ(fired, (std::vector { io::timer_fired_e::stopping_executor }));
}

TEST(TimerQueue, NeverGoesAfterTheDeadlines)
{
    io::timer_queue q;
    io::timer_node never, soon;
    const io::deadline_t deadline = future_deadline();

    q.add(never, io::deadline_t::never, [](io::timer_fired_e) {});
    q.add(soon, deadline, [](io::timer_fired_e) {});

    EXPECT_EQ(q.min_deadline(), deadline);
    q.clear();
}

TEST(TimerQueue, FireStoppingLeavesTheOnesAddedMeanwhile)
{
    io::timer_queue q;
    io::timer_node a, b;
    int b_calls = 0;

    q.add(a, io::deadline_t::never, [&](io::timer_fired_e) {
        q.add(b, io::deadline_t::never, [&](io::timer_fired_e) { ++b_calls; });
    });
    q.fire_stopping();
    EXPECT_EQ(b_calls, 0);
    EXPECT_TRUE(b.is_linked());

    q.fire_stopping();
    EXPECT_EQ(b_calls, 1);
}

TEST(TimerQueue, CancelDuringFireStoppingPreventsTheCallback)
{
    io::timer_queue q;
    io::timer_node a, b;
    bool cancelled = false;
    bool b_fired = false;

    q.add(a, future_deadline(), [&](io::timer_fired_e) { cancelled = q.cancel(b); });
    q.add(b, io::deadline_t::never, [&](io::timer_fired_e) { b_fired = true; });
    q.fire_stopping();

    EXPECT_TRUE(cancelled);
    EXPECT_FALSE(b_fired);
    EXPECT_TRUE(q.empty());
}

// with a deadline it is in the snapshot of the stop, not in the queue
TEST(TimerQueue, CancelDuringFireStoppingPreventsTheCallbackOfADeadline)
{
    io::timer_queue q;
    io::timer_node a, b, c;
    bool cancelled = false;
    bool b_fired = false;

    q.add(a, past_deadline(), [&](io::timer_fired_e) { cancelled = q.cancel(b); });
    q.add(b, future_deadline(), [&](io::timer_fired_e) { b_fired = true; });
    q.add(c, future_deadline(), [](io::timer_fired_e) {});
    q.fire_stopping();

    EXPECT_TRUE(cancelled);
    EXPECT_FALSE(b_fired);
    EXPECT_TRUE(q.empty());
}

TEST(TimerQueue, DestroyedNodeLeavesTheQueue)
{
    io::timer_queue q;
    {
        io::timer_node node;
        q.add(node, future_deadline(), [](io::timer_fired_e) {});
    }
    EXPECT_TRUE(q.empty());

    io::timer_node a;
    auto b = std::make_unique<io::timer_node>();
    bool b_fired = false;
    q.add(a, io::deadline_t::never, [&](io::timer_fired_e) { b.reset(); });
    q.add(*b, io::deadline_t::never, [&](io::timer_fired_e) { b_fired = true; });
    q.fire_stopping();

    EXPECT_FALSE(b_fired);
    EXPECT_TRUE(q.empty());
}
