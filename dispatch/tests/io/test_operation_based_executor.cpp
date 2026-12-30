#include <chrono>
#include <optional>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>

#include "nio/io/base/operation_based/executor.hpp"
#include "nio/io/cancel_scope.hpp"

using namespace nio;
using namespace std::chrono_literals;

namespace
{

struct fake_op;

struct fake_kernel
{
    // delivered on the next wait
    void finish(fake_op& op, bool succeeded = true);

    bool aborts_complete = true;
    std::vector<core::intrusive_ptr<fake_op>> done;
};

struct fake_op : io::completion_op<fake_op>
{
    explicit fake_op(fake_kernel& kernel)
        : kernel(kernel)
    {
    }

    void abort()
    {
        ++aborts;
        if (kernel.aborts_complete) {
            kernel.finish(*this, false);
        }
    }

    fake_kernel& kernel;
    int aborts = 0;
    bool queued = false;
    bool succeeded = false;
};

static_assert(io::details::completion_op_like<fake_op>);
static_assert(!io::details::completion_op_like<fake_kernel>);

void fake_kernel::finish(fake_op& op, bool succeeded)
{
    op.succeeded = succeeded;
    if (!std::exchange(op.queued, true)) {
        done.emplace_back(core::add_ref, &op);
    }
}

struct fake_executor : io::operation_based_executor<fake_executor, fake_op>
{
    ~fake_executor()
    {
        cancel_all();
    }

    fake_kernel kernel;

private:
    friend io::executor_base<fake_executor>;
    friend io::operation_based_executor<fake_executor, fake_op>;

    void wakeup() {}

    void wait_completions(std::optional<std::chrono::nanoseconds>)
    {
        for (auto& op : std::exchange(kernel.done, {})) {
            complete(*op, op->succeeded);
        }
    }
};

io::bg_task start_wait_for_op(fake_executor& e, core::intrusive_ptr<fake_op> op, std::optional<io::errc>& ec, io::deadline_t deadline)
{
    io::errc waited = io::errc::ok;
    co_await e.wait(std::move(op), waited).with_deadline(deadline);
    ec = waited;
}

io::task<void> wait_in_task(fake_executor& e, core::intrusive_ptr<fake_op> op, bool& resumed)
{
    io::errc ec = io::errc::ok;
    co_await e.wait(std::move(op), ec);
    resumed = true;
}

}

TEST(OperationBasedExecutor, CompletionResumesWaiter)
{
    fake_executor e;
    auto op = e.make_op(e.kernel);
    std::optional<io::errc> ec;
    start_wait_for_op(e, op, ec, {});
    EXPECT_TRUE(op->in_flight());

    e.iterate(0ns);
    EXPECT_FALSE(ec);

    e.kernel.finish(*op);
    e.iterate(0ns);
    EXPECT_EQ(ec, io::errc::ok);
    EXPECT_FALSE(op->in_flight());
    EXPECT_EQ(op->aborts, 0);
}

TEST(OperationBasedExecutor, CancelFinishesOnlyByCompletion)
{
    fake_executor e;
    e.kernel.aborts_complete = false;
    auto op = e.make_op(e.kernel);
    std::optional<io::errc> ec;
    start_wait_for_op(e, op, ec, {});

    op->cancel(io::errc::connection_closed);
    op->cancel(io::errc::cancelled); // the first reason wins
    EXPECT_EQ(op->aborts, 2);
    e.iterate(0ns);
    EXPECT_FALSE(ec);

    e.kernel.finish(*op, false);
    e.iterate(0ns);
    EXPECT_EQ(ec, io::errc::connection_closed);

    op->cancel(io::errc::cancelled); // completed already: nothing to abort
    EXPECT_EQ(op->aborts, 2);
}

TEST(OperationBasedExecutor, CancelledButDoneGivesTheResult)
{
    fake_executor e;
    e.kernel.aborts_complete = false;
    auto op = e.make_op(e.kernel);
    std::optional<io::errc> ec;
    start_wait_for_op(e, op, ec, {});

    op->cancel(io::errc::timeout);
    e.kernel.finish(*op, true);
    e.iterate(0ns);
    EXPECT_EQ(ec, io::errc::ok);
}

TEST(OperationBasedExecutor, DeadlineCancelsWithTimeout)
{
    fake_executor e;
    auto op = e.make_op(e.kernel);
    std::optional<io::errc> ec;
    start_wait_for_op(e, op, ec, io::deadline_t(std::chrono::steady_clock::now() - 1h));

    e.iterate(0ns); // the deadline fires after the wait: the completion of the abort comes with the next one
    EXPECT_FALSE(ec);
    e.iterate(0ns);
    EXPECT_EQ(ec, io::errc::timeout);
    EXPECT_EQ(op->aborts, 1);
}

TEST(OperationBasedExecutor, CompletedBeforeDeadline)
{
    fake_executor e;
    auto op = e.make_op(e.kernel);
    std::optional<io::errc> ec;
    start_wait_for_op(e, op, ec, io::deadline_t(std::chrono::steady_clock::now() + 1h));

    e.kernel.finish(*op);
    e.iterate(0ns);
    EXPECT_EQ(ec, io::errc::ok);
    EXPECT_EQ(op->aborts, 0);
}

TEST(OperationBasedExecutor, OperationOwnsItselfInFlight)
{
    fake_executor e;
    fake_op* raw = nullptr;
    std::optional<io::errc> ec;
    {
        auto op = e.make_op(e.kernel);
        raw = op.get();
        start_wait_for_op(e, std::move(op), ec, {});
    }
    EXPECT_TRUE(raw->in_flight());

    e.kernel.finish(*raw);
    e.iterate(0ns);
    EXPECT_EQ(ec, io::errc::ok);
}

TEST(OperationBasedExecutor, ShutdownDrainsOperationsInFlight)
{
    std::optional<fake_executor> e;
    e.emplace();
    auto op = e->make_op(e->kernel);
    std::optional<io::errc> ec;
    start_wait_for_op(*e, op, ec, {});
    e->kernel.aborts_complete = false;
    op->cancel(io::errc::connection_closed);
    e->kernel.aborts_complete = true;

    e.reset();
    // stopping overrides the earlier reason
    EXPECT_EQ(ec, io::errc::stopping_executor);
    EXPECT_FALSE(op->in_flight());
}

TEST(OperationBasedExecutor, ShutdownDoesNotWaitForCompletedOperations)
{
    std::optional<fake_executor> e;
    e.emplace();
    auto op = e->make_op(e->kernel);
    std::optional<io::errc> ec;
    start_wait_for_op(*e, op, ec, {});
    e->kernel.finish(*op);
    e->iterate(0ns);
    ASSERT_EQ(ec, io::errc::ok);

    e.reset();
    op.reset();
}

TEST(OperationBasedExecutor, FrameDestroyedWhileInFlight)
{
    fake_executor e;
    e.kernel.aborts_complete = false;
    auto op = e.make_op(e.kernel);
    bool resumed = false;
    auto frame = wait_in_task(e, op, resumed).start_and_detach(true);
    EXPECT_TRUE(op->in_flight());

    frame.destroy();
    EXPECT_EQ(op->aborts, 1);
    EXPECT_TRUE(op->in_flight());

    e.kernel.finish(*op, false);
    e.iterate(0ns);
    EXPECT_FALSE(op->in_flight());
    EXPECT_FALSE(resumed);
}
