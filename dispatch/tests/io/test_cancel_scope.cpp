#include <chrono>
#include <coroutine>
#include <exception>
#include <format>
#include <latch>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "nio/io/base/event.hpp"
#include "nio/io/cancel_scope.hpp"
#include "nio/io/tasks.hpp"
#include "test_io.hpp"

using namespace std::chrono_literals;

namespace
{

using event_t = io::event<io::executor>;

// not io::cancellable: what io::uncancellable() lets through
struct handoff
{
    struct awaiter
    {
        handoff& h;

        static bool await_ready() noexcept { return false; }
        void await_suspend(std::coroutine_handle<> waiter) noexcept { h.waiter = waiter; }
        int await_resume() const noexcept { return h.value; }
    };

    awaiter wait() noexcept { return { *this }; }

    // Precondition: somebody waits
    void put(int v)
    {
        value = v;
        std::exchange(waiter, {}).resume();
    }

    std::coroutine_handle<> waiter;
    int value = 0;
};

static_assert(io::cancellable<io::task<int>>);
static_assert(io::cancellable<std::suspend_always>);
static_assert(io::cancellable<io::executor_timer<io::executor>>);
static_assert(io::cancellable<io::event_wait_awaiter<io::executor>>);
static_assert(io::cancellable<decltype(io::uncancellable(std::declval<handoff::awaiter>()))>);
static_assert(!io::cancellable<dd::task<int>>);
static_assert(!io::cancellable<handoff::awaiter>);
static_assert(!io::cancellable<io::uncancellable_task<int>>);
static_assert(io::cancellable<decltype(io::uncancellable(std::declval<io::uncancellable_task<int>>()))>);
static_assert(io::cancellable<io::unscoped_task<int>>);
static_assert(io::details::task_context_like<io::rethrow_context>);
// without the scope the tasks would lose it silently
static_assert(!io::details::task_context_like<dd::null_context>);

template <typename T>
concept uncancellable_again = requires(T t) { std::move(t).uncancellable(); };

template <typename T>
concept limited = requires(T t) { std::move(t).with_timeout(1s); } || requires(T t) { std::move(t).with_deadline(io::deadline_t {}); };

// what is under no scope already gets no limit and no second uncancellable(): they would change nothing
static_assert(uncancellable_again<io::task<int>>);
static_assert(limited<io::task<int>>);
static_assert(!uncancellable_again<io::unscoped_task<int>>);
static_assert(!limited<io::unscoped_task<int>>);

// the timer fires on the next iteration
io::deadline_t past_deadline()
{
    return io::deadline_t(std::chrono::steady_clock::now() - 1h);
}

io::task<int> answer()
{
    co_return 42;
}

}

TEST_F(Io, ScopeCutsTheWait)
{
    result<io::errc> got;

    [](io::executor& e, result<io::errc>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        got.set(co_await io::with_timeout(10ms, e.async_sleep_for(1h)));
    }(e, got);

    EXPECT_EQ(got.get(), io::errc::timeout);
}

TEST_F(Io, ScopeWithoutLimitLetsTheWaitEnd)
{
    result<io::errc> got;

    [](io::executor& e, result<io::errc>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        got.set(co_await io::with_timeout({}, e.async_sleep_for(10ms)));
    }(e, got);

    EXPECT_EQ(got.get(), io::errc::ok);
}

TEST_F(Io, ScopeFreeFunctionsTakeATask)
{
    result<std::vector<int>> got;

    [](io::executor& e, result<std::vector<int>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        std::vector<int> r;
        r.push_back(co_await io::with_timeout(1h, answer()));
        r.push_back(co_await io::with_deadline(io::timeout_t(1h).to_deadline(), answer()));
        r.push_back(co_await io::uncancellable(answer()));
        got.set(r);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<int> { 42, 42, 42 }));
}

TEST_F(Io, ScopeMethodsGiveBackTheResult)
{
    result<std::vector<int>> got;

    [](io::executor& e, result<std::vector<int>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        std::vector<int> r;
        r.push_back(co_await answer().with_timeout(1h));
        r.push_back(co_await answer().with_deadline(io::timeout_t(1h).to_deadline()));
        r.push_back(co_await answer().uncancellable());
        got.set(r);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<int> { 42, 42, 42 }));
}

TEST_F(Io, ScopeNestedObeysTheNearest)
{
    struct outcome
    {
        io::errc ec = io::errc::unknown;
        bool outer_expired = false;
        bool inner_expired = true;

        bool operator==(const outcome&) const = default;
    };
    result<outcome> got;

    [](io::executor& e, result<outcome>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        auto inner = [](io::executor& e, io::cancel_scope& outer) -> io::task<outcome> {
            io::cancel_scope scope(1h);
            auto scope_entered = co_await scope.enter();
            auto sleep = [](io::executor& e) -> io::task<io::errc> {
                co_return co_await e.async_sleep_for(1h);
            };
            outcome r;
            r.ec = co_await sleep(e);
            r.outer_expired = outer.expired();
            r.inner_expired = scope.expired();
            co_return r;
        };
        auto outer = [](io::executor& e, decltype(inner) inner) -> io::task<outcome> {
            io::cancel_scope scope(10ms);
            auto scope_entered = co_await scope.enter();
            co_return co_await inner(e, scope);
        };
        got.set(co_await outer(e, inner));
    }(e, got);

    EXPECT_EQ(got.get(), (outcome { io::errc::timeout, true, false }));
}

TEST_F(Io, ScopeIsLeftWhenHolderDestroyed)
{
    result<std::vector<bool>> got;

    [](io::executor& e, result<std::vector<bool>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        auto check = []() -> io::task<std::vector<bool>> {
            std::vector<bool> r;
            r.push_back(co_await io::this_coro::scope == nullptr);
            io::cancel_scope outer;
            auto outer_entered = co_await outer.enter();
            {
                io::cancel_scope inner;
                auto inner_entered = co_await inner.enter();
                r.push_back(co_await io::this_coro::scope == &inner);
            }
            r.push_back(co_await io::this_coro::scope == &outer);
            co_return r;
        };
        got.set(co_await check());
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<bool> { true, true, true }));
}

TEST_F(Io, ScopeEndTellsWhoseLimitHasPassed)
{
    using end_t = std::optional<io::cancel_reason_e>;
    result<std::vector<end_t>> got;

    [](io::executor& e, result<std::vector<end_t>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        auto under_none = []() -> io::task<end_t> {
            co_return co_await io::this_coro::scope_end;
        };
        auto inner_passes = [](io::executor& e) -> io::task<end_t> {
            (void) co_await io::with_timeout(10ms, e.async_sleep_for(1h));
            co_return co_await io::this_coro::scope_end;
        };
        auto outer_passes = [](io::executor& e) -> io::task<end_t> {
            (void) co_await io::with_timeout(1h, e.async_sleep_for(1h));
            co_return co_await io::this_coro::scope_end;
        };
        auto cancelled = []() -> io::task<end_t> {
            io::cancel_scope scope;
            auto entered = co_await scope.enter();
            scope.cancel();
            co_return co_await io::this_coro::scope_end;
        };
        std::vector<end_t> r;
        r.push_back(co_await under_none());
        r.push_back(co_await inner_passes(e).with_timeout(1h));
        r.push_back(co_await outer_passes(e).with_timeout(10ms));
        r.push_back(co_await cancelled());
        got.set(std::move(r));
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<end_t> { std::nullopt, std::nullopt, io::cancel_reason_e::timeout, io::cancel_reason_e::manual }));
}

TEST_F(Io, ScopeIsEnteredAgainAfterLeft)
{
    result<std::vector<bool>> got;

    [](io::executor& e, result<std::vector<bool>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::cancel_scope scope;
        auto under = [](io::cancel_scope& scope) -> io::task<bool> {
            auto entered = co_await scope.enter();
            co_return co_await io::this_coro::scope == &scope;
        };
        auto twice = [](io::cancel_scope& scope, decltype(under) under) -> io::task<std::vector<bool>> {
            std::vector<bool> r;
            r.push_back(co_await under(scope));
            r.push_back(co_await io::this_coro::scope == nullptr);
            r.push_back(co_await under(scope));
            co_return r;
        };
        got.set(co_await twice(scope, under));
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<bool> { true, true, true }));
}

TEST_F(Io, ScopeResetIsNotCancelled)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::cancel_scope scope;
        auto sleep_under = [](io::executor& e, io::cancel_scope& scope) -> io::task<io::errc> {
            auto entered = co_await scope.enter();
            co_return co_await e.async_sleep_for(10ms);
        };
        std::vector<io::errc> r;
        scope.cancel();
        r.push_back(co_await sleep_under(e, scope));
        scope.reset_cancelled();
        r.push_back(co_await sleep_under(e, scope));
        got.set(std::move(r));
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::cancelled, io::errc::ok }));
}

TEST_F(Io, ScopeExtendMovesTheWait)
{
    result<io::errc> got;

    [](io::executor& e, result<io::errc>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        event_t ev(e);
        io::cancel_scope* waiting_scope = nullptr;

        auto waiter = [](event_t& ev, io::cancel_scope*& waiting_scope) -> io::task<io::errc> {
            io::cancel_scope scope(200ms);
            auto scope_entered = co_await scope.enter();
            waiting_scope = &scope;
            co_return co_await ev.wait();
        };
        auto mover = [](io::executor& e, event_t& ev, io::cancel_scope*& waiting_scope) -> io::bg_task {
            (void) co_await e.async_sleep_for(20ms);
            waiting_scope->set_expires_after(1h);
            (void) co_await e.async_sleep_for(400ms); // past the first deadline
            ev.notify();
        };
        mover(e, ev, waiting_scope);
        got.set(co_await waiter(ev, waiting_scope));
    }(e, got);

    EXPECT_EQ(got.get(), io::errc::ok);
}

TEST_F(Io, ScopeCancelEndsTheWaits)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::cancel_scope* outer_scope = nullptr;

        auto waiter = [](io::executor& e, io::cancel_scope*& outer_scope) -> io::task<std::vector<io::errc>> {
            io::cancel_scope scope;
            auto scope_entered = co_await scope.enter();
            outer_scope = &scope;
            std::vector<io::errc> r;
            r.push_back(co_await io::with_timeout(1h, e.async_sleep_for(1h)));
            r.push_back(co_await e.async_sleep_for(1h));
            r.push_back(scope.cancelled() ? io::errc::ok : io::errc::unknown);
            co_return r;
        };
        auto canceller = [](io::executor& e, io::cancel_scope*& outer_scope) -> io::bg_task {
            co_await e.jump_to_return_void();
            outer_scope->cancel();
        };
        canceller(e, outer_scope);
        got.set(co_await waiter(e, outer_scope));
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::cancelled, io::errc::cancelled, io::errc::ok }));
}

TEST_F(Io, ScopeDoesNotCutWhatDoesNotWait)
{
    result<io::errc> got;

    [](io::executor& e, result<io::errc>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        event_t ev(e);
        ev.notify(); // a permit: the wait takes it at once
        got.set(co_await io::with_deadline(past_deadline(), ev.wait()));
    }(e, got);

    EXPECT_EQ(got.get(), io::errc::ok);
}

TEST_F(Io, ScopeIsNotInheritedByBackgroundTasks)
{
    result<io::errc> background;
    result<io::errc> under_scope;

    [](io::executor& e, result<io::errc>& background, result<io::errc>& under_scope) -> io::bg_task {
        co_await e.jump_to_return_void();
        auto starter = [](io::executor& e, result<io::errc>& background) -> io::task<io::errc> {
            auto sleeper = [](io::executor& e, result<io::errc>& background) -> io::task<void> {
                background.set(co_await e.async_sleep_for(50ms));
            };
            sleeper(e, background).start_and_detach();
            co_return co_await e.async_sleep_for(1h);
        };
        under_scope.set(co_await starter(e, background).with_timeout(10ms));
    }(e, background, under_scope);

    EXPECT_EQ(under_scope.get(), io::errc::timeout);
    EXPECT_EQ(background.get(), io::errc::ok);
}

TEST_F(Io, NoScopeIsLeftAsACancelScope)
{
    result<std::vector<bool>> got;

    [](io::executor& e, result<std::vector<bool>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        auto check = [](io::executor& e) -> io::task<std::vector<bool>> {
            std::vector<bool> r;
            io::cancel_scope outer(past_deadline());
            auto outer_entered = co_await outer.enter();
            {
                io::details::no_scope none;
                auto none_entered = co_await none.enter();
                r.push_back(co_await io::this_coro::scope == nullptr);
                {
                    io::cancel_scope inner(1h);
                    auto inner_entered = co_await inner.enter();
                    r.push_back(co_await io::this_coro::scope == &inner);
                    // the outer deadline has passed, the wait obeys only the inner one
                    r.push_back(co_await e.async_sleep_for(10ms) == io::errc::ok);
                }
                r.push_back(co_await io::this_coro::scope == nullptr);
            }
            r.push_back(co_await io::this_coro::scope == &outer);
            r.push_back(co_await e.async_sleep_for(1h) == io::errc::timeout);
            co_return r;
        };
        got.set(co_await check(e));
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<bool> { true, true, true, true, true, true }));
}

TEST_F(Io, ScopeIsNotInheritedByAStartedTaskAwaitedLater)
{
    result<std::vector<bool>> got;

    [](io::executor& e, result<std::vector<bool>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        auto started = [](io::executor& e) -> io::task<std::vector<bool>> {
            std::vector<bool> r;
            io::cancel_scope own(1h);
            auto own_entered = co_await own.enter();
            r.push_back(co_await e.async_sleep_for(10ms) == io::errc::ok);
            r.push_back(co_await io::this_coro::scope == &own);
            co_return r;
        };
        auto owner = [](io::executor& e, auto started) -> io::task<std::vector<bool>> {
            auto running = started(e).start();
            io::cancel_scope outer(1h);
            auto outer_entered = co_await outer.enter();
            auto& done = co_await io::uncancellable(running.wait());
            co_return done.result_or_rethrow();
        };
        got.set(co_await owner(e, started));
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<bool> { true, true }));
}

TEST_F(Io, UncancellableShieldsFromTheScope)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        auto run = [](io::executor& e) -> io::task<std::vector<io::errc>> {
            std::vector<io::errc> r;
            r.push_back(co_await e.async_sleep_for(1h));
            r.push_back(co_await io::uncancellable(e.async_sleep_for(20ms)));

            handoff q;
            auto pusher = [](io::executor& e, handoff& q) -> io::bg_task {
                co_await e.jump_to_return_void();
                q.put(1);
            };
            pusher(e, q);
            r.push_back(co_await io::uncancellable(q.wait()) == 1 ? io::errc::ok : io::errc::unknown);
            co_return r;
        };
        got.set(co_await run(e).with_timeout(10ms));
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::timeout, io::errc::ok, io::errc::ok }));
}

TEST_F(Io, ScopeIsLeftByAnException)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        auto run = [](io::executor& e) -> io::task<std::vector<io::errc>> {
            std::vector<io::errc> r;
            io::cancel_scope outer;
            auto outer_entered = co_await outer.enter();
            try {
                io::cancel_scope inner(10ms);
                auto inner_entered = co_await inner.enter();
                r.push_back(co_await e.async_sleep_for(1h));
                throw std::runtime_error("after the timeout");
            } catch (const std::runtime_error&) {
            }
            r.push_back(co_await io::this_coro::scope == &outer ? io::errc::ok : io::errc::unknown);
            // a timer of the inner scope left behind would cut it
            r.push_back(co_await e.async_sleep_for(30ms));
            co_return r;
        };
        got.set(co_await run(e));
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::timeout, io::errc::ok, io::errc::ok }));
}

TEST_F(Io, ScopeLetsAnExceptionThrough)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        auto throwing = [](io::executor& e) -> io::task<void> {
            const io::errc ec = co_await e.async_sleep_for(1h);
            throw std::runtime_error(std::format("{}", ec));
        };
        auto run = [](io::executor& e, decltype(throwing) throwing) -> io::task<std::vector<io::errc>> {
            std::vector<io::errc> r;
            try {
                co_await throwing(e).with_timeout(10ms);
            } catch (const std::runtime_error& ex) {
                r.push_back(std::string_view(ex.what()) == std::format("{}", io::errc::timeout) ? io::errc::ok : io::errc::unknown);
            }
            r.push_back(co_await io::this_coro::scope == nullptr ? io::errc::ok : io::errc::unknown);
            r.push_back(co_await e.async_sleep_for(30ms));
            co_return r;
        };
        got.set(co_await run(e, throwing));
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::ok, io::errc::ok, io::errc::ok }));
}

TEST(CancelScope, ExceptionAfterTheScopeEndsLeavesRun)
{
    io::executor ex;
    std::exception_ptr eptr;
    std::latch latch(1);

    auto throwing_task = [](io::executor& e) -> io::task<void> {
        co_await e.jump_to_return_void();
        (void) co_await io::with_timeout(10ms, e.async_sleep_for(1h));
        throw std::runtime_error("boom");
    };

    // the frame of a detached task that threw is not destroyed, see rethrow_context
    auto handle = throwing_task(ex).start_and_detach();

    jthread runner([&] {
        try {
            ex.run();
        } catch (...) {
            eptr = std::current_exception();
        }
        latch.count_down();
    });

    ASSERT_TRUE(wait_until(latch, 500ms));
    ex.stop();

    ASSERT_TRUE(eptr != nullptr) << "run() finished without an exception";
    EXPECT_THROW(std::rethrow_exception(eptr), std::runtime_error);

    runner.join();
    handle.destroy();
}

TEST_F(Io, CancelledEndsCancellableBgTaskQuietly)
{
    result<bool> started;
    result<io::errc> after;

    [](io::executor& e, result<bool>& started) -> io::cancellable_bg_task {
        co_await e.jump_to_return_void();
        started.set(true);
        throw io::cancelled { io::cancel_reason_e::timeout };
    }(e, started);

    [](io::executor& e, result<io::errc>& after) -> io::bg_task {
        co_await e.jump_to_return_void();
        after.set(co_await e.async_sleep_for(30ms));
    }(e, after);

    EXPECT_TRUE(started.get());
    EXPECT_EQ(after.get(), io::errc::ok);
}

TEST(CancelScope, JumpOnStoppedExecutorThrowsStoppingExecutor)
{
    std::optional<io::cancel_reason_e> reason;
    {
        io::executor ex;
        auto jumper = [](io::executor& e, std::optional<io::cancel_reason_e>& reason) -> io::bg_task {
            try {
                co_await e.jump_to_or_throw_cancel();
            } catch (const io::cancelled& c) {
                reason = c.reason;
            }
        };
        jumper(ex, reason);
    } // the destructor of the executor resumes it with stopping_executor

    EXPECT_EQ(reason, io::cancel_reason_e::stopping_executor);
}

TEST_F(Io, UncancellableTaskIsNotCutByTheScope)
{
    result<std::vector<int>> got;

    [](io::executor& e, result<std::vector<int>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        handoff q;
        auto bridge = [](handoff& q) -> io::uncancellable_task<int> {
            co_return co_await q.wait();
        };
        auto pusher = [](io::executor& e, handoff& q) -> io::bg_task {
            (void) co_await e.async_sleep_for(30ms);
            q.put(7);
        };
        auto run = [](handoff& q, decltype(bridge) bridge) -> io::task<std::vector<int>> {
            std::vector<int> r;
            r.push_back(co_await io::uncancellable(bridge(q)));
            co_return r;
        };
        pusher(e, q);
        got.set(co_await run(q, bridge).with_timeout(10ms));
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<int> { 7 }));
}

TEST_F(Io, ScopeSetExpiresAtCutsEarlier)
{
    result<io::errc> got;

    [](io::executor& e, result<io::errc>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        auto waiter = [](io::executor& e, io::cancel_scope*& waiting_scope) -> io::task<io::errc> {
            io::cancel_scope scope;
            auto scope_entered = co_await scope.enter();
            waiting_scope = &scope;
            co_return co_await e.async_sleep_for(1h);
        };
        auto mover = [](io::executor& e, io::cancel_scope*& waiting_scope) -> io::bg_task {
            co_await e.jump_to_return_void();
            waiting_scope->set_expires_at(io::timeout_t(10ms).to_deadline());
        };
        io::cancel_scope* waiting_scope = nullptr;
        mover(e, waiting_scope);
        got.set(co_await waiter(e, waiting_scope));
    }(e, got);

    EXPECT_EQ(got.get(), io::errc::timeout);
}

namespace
{

io::task<io::errc> sleep_long(io::executor& e)
{
    co_return co_await e.async_sleep_for(1h);
}

io::task<io::errc> sleep_short(io::executor& e)
{
    co_return co_await e.async_sleep_for(20ms);
}

}

TEST_F(Io, TaskMethodsPutTheScope)
{
    struct outcome
    {
        io::errc timeout = io::errc::unknown;
        io::errc deadline = io::errc::unknown;
        io::errc shielded = io::errc::unknown;

        bool operator==(const outcome&) const = default;
    };
    result<outcome> got;

    [](io::executor& e, result<outcome>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        outcome r;
        r.timeout = co_await sleep_long(e).with_timeout(10ms);
        r.deadline = co_await sleep_long(e).with_deadline(io::timeout_t(10ms).to_deadline());
        auto shielded = [](io::executor& e) -> io::task<io::errc> {
            co_return co_await sleep_short(e).uncancellable();
        };
        r.shielded = co_await shielded(e).with_timeout(10ms);
        got.set(r);
    }(e, got);

    EXPECT_EQ(got.get(), (outcome { io::errc::timeout, io::errc::timeout, io::errc::ok }));
}
