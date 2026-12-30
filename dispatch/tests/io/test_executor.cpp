#include <array>
#include <atomic>
#include <chrono>
#include <optional>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <csignal>

#include <pthread.h>
#endif

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>

#include "nio/core/ip/ipv4.hpp"
#include "nio/core/scope_exit.hpp"
#include "nio/io/acceptor.hpp"
#include "nio/io/executor.hpp"
#include "nio/io/executor_with_context.hpp"
#include "nio/io/socket.hpp"
#include "utils.hpp"

#ifndef _WIN32
#include "utils_posix.hpp"
#endif

using namespace std::chrono_literals;
using namespace nio::io;
namespace io = nio::io;
namespace core = nio::core;

TEST(Executor, RunningInThisThread)
{
    executor ex;
    EXPECT_FALSE(ex.running_in_this_thread());

    std::optional<bool> inside;
    std::optional<bool> other_thread;
    auto probe = [](executor& e, std::optional<bool>& inside, std::optional<bool>& other_thread) -> bg_task {
        co_await e.jump_to_return_void();
        inside = e.running_in_this_thread();
        std::thread([&] { other_thread = e.running_in_this_thread(); }).join();
    };
    probe(ex, inside, other_thread);
    ex.iterate(0ns);

    EXPECT_EQ(inside, true);
    EXPECT_EQ(other_thread, false);
    EXPECT_FALSE(ex.running_in_this_thread());
}

TEST(Executor, TaskQueuedFromItsOwnThreadDoesNotWaitForIo)
{
    executor ex;
    int steps = 0;
    auto two_steps = [](executor& e, int& steps) -> bg_task {
        co_await e.jump_to_return_void();
        ++steps;
        co_await e.jump_to_return_void();
        ++steps;
    };
    two_steps(ex, steps);

    const auto start = std::chrono::steady_clock::now();
    ex.iterate(1s);
    EXPECT_EQ(steps, 1);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 500ms);
    ex.iterate(0ns);
    EXPECT_EQ(steps, 2);
}

TEST(Executor, PerThreadFifoOrder)
{
    executor ex;
    std::vector<std::pair<int, int>> results;
    std::latch done_latch(10);

    auto task_fn = [](
                       executor& e,
                       std::vector<std::pair<int, int>>& out,
                       std::latch& latch,
                       int thread_id,
                       int task_num) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
        out.emplace_back(thread_id, task_num);
        latch.count_down();
    };

    jthread producer1([&] {
        for (int i = 0; i < 5; ++i) {
            task_fn(ex, results, done_latch, 0, i).start_and_detach();
        }
    });

    jthread producer2([&] {
        for (int i = 0; i < 5; ++i) {
            task_fn(ex, results, done_latch, 1, i).start_and_detach();
        }
    });

    jthread runner([&] { ex.run(); });

    ASSERT_TRUE(wait_until(done_latch, 1s));

    int last0 = -1, last1 = -1;
    for (auto [tid, num] : results) // -V1078
    {
        if (tid == 0) {
            EXPECT_EQ(num, last0 + 1);
            last0 = num;
        } else if (tid == 1) {
            EXPECT_EQ(num, last1 + 1);
            last1 = num;
        }
    }

    ex.stop();
    producer1.join();
    producer2.join();
    runner.join();
}

TEST(Executor, JumpOnRunsOnExecutorThread)
{
    executor e;
    std::atomic<std::thread::id> executor_tid;
    std::atomic<std::thread::id> after_jump_tid;

    jthread runner([&] {
        executor_tid = std::this_thread::get_id();
        e.run();
    });

    auto check_thread_task = [](executor& e,
                                 std::atomic<std::thread::id>& out_tid) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
        out_tid = std::this_thread::get_id();
    };

    jthread submitter([&] {
        check_thread_task(e, after_jump_tid).start_and_detach();
    });

    for (int i = 0; i < 100 && after_jump_tid.load() == std::thread::id {}; ++i)
        std::this_thread::sleep_for(10ms);

    EXPECT_EQ(after_jump_tid.load(), executor_tid.load());

    e.stop();
    submitter.join();
    runner.join();
}

TEST(Executor, NoRunKeepsTasksQueued)
{
    executor e;
    std::atomic<int> counter = 0;

    auto inc_task = [](executor& e, std::atomic<int>& cnt) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
        ++cnt;
    };

    inc_task(e, counter).start_and_detach();
    inc_task(e, counter).start_and_detach();
    inc_task(e, counter).start_and_detach();

    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(counter.load(), 0);

    jthread runner([&] { e.run(); });

    for (int i = 0; i < 100 && counter.load() < 3; ++i)
        std::this_thread::sleep_for(10ms);

    EXPECT_EQ(counter.load(), 3);

    e.stop();
    runner.join();
}

TEST(Executor, ExpiredDeadlineYieldsToEnd)
{
    executor ex;
    std::atomic<int> last_written { 0 };
    std::latch done_latch(2);

    auto sleeper_expired = [](
                               executor& e,
                               std::atomic<int>& target,
                               std::latch& latch) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
        auto past = steady_clock::now() - 1ms;
        (void) co_await e.async_sleep_until(past);
        target = 2;
        latch.count_down();
    };

    auto immediate_task = [](
                              executor& e,
                              std::atomic<int>& target,
                              std::latch& latch) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
        target = 1;
        latch.count_down();
    };

    sleeper_expired(ex, last_written, done_latch).start_and_detach();
    immediate_task(ex, last_written, done_latch).start_and_detach();

    jthread runner([&] { ex.run(); });

    ASSERT_TRUE(wait_until(done_latch, 1s));

    // an expired timer yields to the back of the queue
    EXPECT_EQ(last_written.load(), 2);

    ex.stop();
    runner.join();
}

TEST(Executor, PendingDeadlinesWakeInOrder)
{
    executor ex;
    std::atomic<int> last_written { 0 };
    std::latch done_latch(3);

    auto sleeper_tagged = [](
                              executor& e,
                              std::atomic<int>& target,
                              std::latch& latch,
                              int tag,
                              steady_clock::time_point deadline) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
        (void) co_await e.async_sleep_until(deadline);
        target.store(tag, std::memory_order_relaxed);
        latch.count_down();
    };

    auto now = steady_clock::now();
    sleeper_tagged(ex, last_written, done_latch, 1, now + 150ms).start_and_detach();
    sleeper_tagged(ex, last_written, done_latch, 2, now + 50ms).start_and_detach();
    sleeper_tagged(ex, last_written, done_latch, 3, now + 100ms).start_and_detach();

    jthread runner([&] { ex.run(); });

    ASSERT_TRUE(wait_until(done_latch, 1s));

    EXPECT_EQ(last_written.load(std::memory_order_relaxed), 1);

    ex.stop();
    runner.join();
}

TEST(Executor, ExpiredTimersPreserveDeadlineOrder)
{
    executor ex;
    std::vector<int> wake_order;
    std::latch done_latch(3);

    auto tagged_sleep_until = [](
                                  executor& e,
                                  std::vector<int>& order_out,
                                  std::latch& latch,
                                  int tag,
                                  steady_clock::time_point deadline) -> task<void> {
        (void) co_await e.async_sleep_until(deadline);
        order_out.push_back(tag);
        latch.count_down();
    };

    auto now = steady_clock::now();
    tagged_sleep_until(ex, wake_order, done_latch, 1, now - 150ms).start_and_detach();
    tagged_sleep_until(ex, wake_order, done_latch, 2, now - 50ms).start_and_detach();
    tagged_sleep_until(ex, wake_order, done_latch, 3, now - 100ms).start_and_detach();

    jthread runner([&] { ex.run(); });

    ASSERT_TRUE(wait_until(done_latch, 1s));

    ASSERT_EQ(wake_order.size(), 3u);
    EXPECT_EQ(wake_order[0], 1);
    EXPECT_EQ(wake_order[1], 3);
    EXPECT_EQ(wake_order[2], 2);

    ex.stop();
    runner.join();
}

TEST(Executor, SameDeadlineKeepsFifoOrder)
{
    executor ex;
    std::vector<int> wake_order;
    std::latch done_latch(3);

    auto sleep_task = [](
                          executor& e,
                          std::vector<int>& order_out,
                          std::latch& latch,
                          int tag,
                          steady_clock::time_point deadline) -> task<void> {
        (void) co_await e.async_sleep_until(deadline);
        order_out.push_back(tag);
        latch.count_down();
    };

    auto now = steady_clock::now();
    auto same_deadline = now + 100ms;

    sleep_task(ex, wake_order, done_latch, 1, same_deadline).start_and_detach();
    sleep_task(ex, wake_order, done_latch, 2, same_deadline).start_and_detach();
    sleep_task(ex, wake_order, done_latch, 3, same_deadline).start_and_detach();

    jthread runner([&] { ex.run(); });

    ASSERT_TRUE(wait_until(done_latch, 1s));

    ASSERT_EQ(wake_order.size(), 3u);
    EXPECT_EQ(wake_order[0], 1);
    EXPECT_EQ(wake_order[1], 2);
    EXPECT_EQ(wake_order[2], 3);

    ex.stop();
    runner.join();
}

TEST(Executor, ShortTimerThenImmediateThenLongTimer)
{
    executor ex;
    std::vector<int> exec_order; // 1 = short timer, 2 = regular task, 3 = long timer
    std::latch done_latch(3);

    auto timer_task = [](
                          executor& e,
                          std::vector<int>& order_out,
                          std::latch& latch,
                          int tag,
                          steady_clock::time_point deadline) -> task<void> {
        (void) co_await e.async_sleep_until(deadline);
        order_out.push_back(tag);
        latch.count_down();
    };

    auto immediate_task = [](
                              executor& e,
                              std::vector<int>& order_out,
                              std::latch& latch,
                              int tag) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
        order_out.push_back(tag);
        latch.count_down();
    };

    auto now = steady_clock::now();
    timer_task(ex, exec_order, done_latch, 1, now + 50ms).start_and_detach();
    timer_task(ex, exec_order, done_latch, 3, now + 500ms).start_and_detach();

    jthread runner([&] { ex.run(); });

    std::this_thread::sleep_for(100ms);

    immediate_task(ex, exec_order, done_latch, 2).start_and_detach();

    ASSERT_TRUE(wait_until(done_latch, 1s));

    ASSERT_EQ(exec_order.size(), 3u);
    EXPECT_EQ(exec_order[0], 1);
    EXPECT_EQ(exec_order[1], 2);
    EXPECT_EQ(exec_order[2], 3);

    ex.stop();
    runner.join();
}

TEST(Executor, SleepsApproximatelyRequestedTime)
{
    executor ex;
    std::atomic<long long> elapsed_ms { 0 };
    std::latch done_latch(1);

    auto timer_task = [](
                          executor& e,
                          std::atomic<long long>& elapsed_out,
                          std::latch& latch) -> task<void> {
        auto start = steady_clock::now();
        (void) co_await e.async_sleep_for(150ms);
        auto end = steady_clock::now();
        elapsed_out.store(std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count());
        latch.count_down();
    };

    timer_task(ex, elapsed_ms, done_latch).start_and_detach();

    jthread runner([&] { ex.run(); });

    ASSERT_TRUE(wait_until(done_latch, 1s));

    auto ms = elapsed_ms.load();
    EXPECT_GE(ms, 150);
    EXPECT_LE(ms, 160);

    ex.stop();
    runner.join();
}

TEST(Executor, UncaughtExceptionPropagatesToRun)
{
    executor ex;
    std::exception_ptr eptr;
    std::latch latch(1);

    auto throwing_task = [](executor& e) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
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

TEST(Executor, Destructor)
{
    std::optional<errc> result;
    {
        executor ex;
        auto throwing_task = [](executor& e, std::optional<errc>& status) -> task<void> {
            status = co_await e.jump_to_return_errc();
        };

        throwing_task(ex, result).start_and_detach();
    }

    ASSERT_TRUE(result.has_value());
    ASSERT_EQ(result.value(), errc::stopping_executor);
}

TEST(Executor, IterateDrivesQueuedTasksWithoutRun)
{
    executor ex;
    std::atomic<int> counter = 0;

    auto inc_task = [](executor& e, std::atomic<int>& cnt) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
        ++cnt;
    };

    inc_task(ex, counter).start_and_detach();
    inc_task(ex, counter).start_and_detach();

    EXPECT_EQ(counter.load(), 0);

    // a non-blocking call (zero timeout) processes the whole current batch of tasks
    EXPECT_TRUE(ex.iterate(0ms));
    EXPECT_EQ(counter.load(), 2);

    ex.stop();
    // the deadpill is already queued (stop() puts it there synchronously), this call is the last one
    EXPECT_FALSE(ex.iterate());
}

TEST(Executor, StopUnwindsNestedRunCompletely)
{
    executor ex;
    std::vector<int> order;
    std::latch nested_entered(1);

    auto nested_task = [](executor& e, std::vector<int>& out, std::latch& entered) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
        out.push_back(1);
        entered.count_down();
        e.run();
        out.push_back(2);
    };

    nested_task(ex, order, nested_entered).start_and_detach();

    jthread runner([&] { ex.run(); });

    ASSERT_TRUE(wait_until(nested_entered, 1s));

    ex.stop();
    runner.join();

    ASSERT_EQ(order.size(), 2u);
    EXPECT_EQ(order[0], 1);
    EXPECT_EQ(order[1], 2);
}

TEST(Executor, NestedIterateSeesTasksFromAnotherThread)
{
    executor ex;
    std::atomic<bool> flag = false;
    std::vector<int> order;
    std::latch entered_pump(1);
    std::latch done_latch(1);

    auto outer_task = [](executor& e,
                          std::atomic<bool>& f,
                          std::vector<int>& out,
                          std::latch& entered,
                          std::latch& done) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
        out.push_back(1);
        entered.count_down();
        while (!f.load()) {
            e.iterate(1ms);
        }
        out.push_back(2);
        done.count_down();
    };

    outer_task(ex, flag, order, entered_pump, done_latch).start_and_detach();

    jthread runner([&] { ex.run(); });

    ASSERT_TRUE(wait_until(entered_pump, 1s));
    ASSERT_EQ(order.size(), 1u); // still inside the nested pumping loop

    auto setter_task = [](executor& e, std::atomic<bool>& f) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
        f.store(true);
    };
    setter_task(ex, flag).start_and_detach();

    ASSERT_TRUE(wait_until(done_latch, 1s));

    ASSERT_EQ(order.size(), 2u);
    EXPECT_EQ(order[0], 1);
    EXPECT_EQ(order[1], 2);

    ex.stop();
    runner.join();
}

// the nested iterate() spends the wakeup: the outer call must not wait for another one
TEST(Executor, TaskQueuedDuringNestedIterateIsNotLost)
{
    executor ex;
    std::latch nested_waits(1);
    std::latch queued_ran(1);

    auto nesting_task = [](executor& e, std::latch& nested_waits) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
        e.iterate(0ns); // spends the wakeup of the jump above
        nested_waits.count_down();
        e.iterate(500ms);
    };
    nesting_task(ex, nested_waits).start_and_detach();

    jthread runner([&] { ex.run(); });

    ASSERT_TRUE(wait_until(nested_waits, 1s));
    std::this_thread::sleep_for(100ms); // the nested iterate() is in its wait by now

    auto queued_task = [](executor& e, std::latch& ran) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
        ran.count_down();
    };
    queued_task(ex, queued_ran).start_and_detach();

    EXPECT_TRUE(wait_until(queued_ran, 2s));

    ex.stop();
    runner.join();
}

// iterate() from a callback while the outer dispatch is still going over the batch of ready sockets
TEST(Executor, ReentrantIterateDuringMultiSocketDispatchIsSafe)
{
    constexpr int kReaders = 6;

    executor ex;

    std::vector<std::byte> results(kReaders, std::byte { 0xFF });
    std::latch done_latch(kReaders);
    std::vector<std::uint16_t> ports;

    // owned by its reader coroutine only: kept alive until after stop()/join(), an acceptor would make
    // cancel_all() spin forever waiting for ovls_ to empty
    for (int i = 0; i < kReaders; ++i) {
        acceptor listening(ex, tcp, "127.0.0.1", 0);
        ports.push_back(listening.local_port());
        [](executor& e, acceptor acc, int tag, std::vector<std::byte>& results, std::latch& done) -> bg_task {
            co_await e.jump_to_return_void();

            io::socket client;
            errc ec = errc::ok;
            co_await acc.accept(client, ec);
            if (ec != errc::ok) {
                done.count_down();
                co_return;
            }

            std::array<std::byte, 1> buf {};
            std::size_t n = 0;
            co_await client.async_read_some(buf, n, ec);

            e.iterate(0ms);

            if (ec == errc::ok && n == 1)
                results[static_cast<std::size_t>(tag)] = buf[0];
            done.count_down();
        }(ex, std::move(listening), i, results, done_latch);
    }

    [](executor& e, std::vector<std::uint16_t> ports) -> bg_task {
        co_await e.jump_to_return_void();

        const int n = static_cast<int>(ports.size());
        std::vector<io::socket> clients;
        for (std::uint16_t port : ports) {
            errc ec = errc::ok;
            auto client = co_await io::socket::async_connect(io::tcp,
                e, core::ipv4(127, 0, 0, 1), port, ec);
            if (ec != errc::ok)
                co_return;
            clients.push_back(std::move(client));
        }

        // back to back, so that the server side reads become ready in one poll() batch
        for (int i = 0; i < n; ++i) {
            std::byte b { static_cast<unsigned char>(i) };
            std::size_t written = 0;
            errc ec = errc::ok;
            co_await clients[static_cast<std::size_t>(i)].async_write({ &b, 1 }, written, ec);
        }
    }(ex, ports);

    jthread runner([&] { ex.run(); });

    ASSERT_TRUE(wait_until(done_latch, 2s));

    for (int i = 0; i < kReaders; ++i)
        EXPECT_EQ(results[static_cast<std::size_t>(i)], std::byte { static_cast<unsigned char>(i) }) << "reader " << i;

    ex.stop();
    runner.join();
}

#ifndef _WIN32
// a signal handler interrupts poll(), SA_RESTART or not
TEST(Executor, SignalInterruptingPollKeepsRunning)
{
    struct sigaction handler {};
    handler.sa_handler = [](int) {};
    sigemptyset(&handler.sa_mask);
    struct sigaction old {};
    ASSERT_EQ(::sigaction(SIGUSR1, &handler, &old), 0);
    NIO_ON_SCOPE_EXIT
    {
        ::sigaction(SIGUSR1, &old, nullptr);
    };

    executor ex;
    std::atomic<pthread_t> runner_id {};
    std::latch started(1);
    std::atomic<bool> threw = false;
    jthread runner([&] {
        runner_id = ::pthread_self();
        started.count_down();
        try {
            ex.run();
        } catch (...) {
            threw = true;
        }
    });
    started.wait();

    for (int i = 0; i < 3; ++i) {
        std::this_thread::sleep_for(20ms); // to be blocked in poll() again
        EXPECT_EQ(::pthread_kill(runner_id, SIGUSR1), 0);
    }

    std::latch done(1);
    auto jump = [](executor& e, std::latch& done) -> task<void> {
        co_await e.jump_to_or_throw_cancel();
        done.count_down();
    };
    jump(ex, done).start_and_detach();
    EXPECT_TRUE(wait_until(done, 1s));

    ex.stop();
    runner.join();
    EXPECT_FALSE(threw);
}

// The callbacks of the stop drop their watchers, as a closed socket does: each watcher still gets stopping_executor
TEST(Executor, StopReachesWatchersDroppedByCallbacks)
{
    constexpr std::size_t n = 6;
    executor ex;
    std::vector<std::pair<os::posix::scoped_fd, os::posix::scoped_fd>> pipes;
    std::vector<executor::fd_watcher> watchers;
    watchers.reserve(n); // the callbacks refer to the elements
    std::array<int, n> stopped {};

    for (std::size_t i = 0; i < n; ++i) {
        pipes.push_back(create_pipe());
        watchers.push_back(ex.fd_watch(pipes[i].first.get()));
    }
    for (std::size_t i = 0; i < n; ++i) {
        watchers[i].on_fd_update() = [&, i](errc ec) {
            if (ec == errc::stopping_executor) {
                ++stopped[i];
                watchers[i].reset();
            }
        };
    }

    ex.stop();
    ex.run();

    std::array<int, n> once {};
    once.fill(1);
    EXPECT_EQ(stopped, once);
}
TEST(Executor, StopFiresTheTimers)
{
    executor ex;
    timer_node node;
    std::vector<timer_fired_e> fired;
    ex.timer_add(node, deadline_t::never, [&](timer_fired_e why) { fired.push_back(why); });
    std::optional<errc> slept;
    [](executor& e, std::optional<errc>& slept) -> bg_task {
        co_await e.jump_to_return_void();
        slept = co_await e.async_sleep_for(1h);
    }(ex, slept);

    ex.stop();
    ex.run();

    EXPECT_EQ(fired, (std::vector { timer_fired_e::stopping_executor }));
    EXPECT_EQ(slept, errc::stopping_executor);
}

TEST(Executor, ContextOutlivesTheTasksStoppedByTheExecutor)
{
    struct context_t
    {
        bool& alive;
        ~context_t() { alive = false; }
    };

    bool alive = true;
    std::optional<bool> alive_when_resumed;
    {
        executor_with_context<context_t> ex(alive);
        [](executor_with_context<context_t>& e, std::optional<bool>& alive_when_resumed) -> bg_task {
            context_t* context = co_await e.jump_to();
            if (context) {
                bool& alive = context->alive; // the test's flag: read after the sleep without touching the context
                (void) co_await e.async_sleep_for(1h);
                alive_when_resumed = alive;
            }
        }(ex, alive_when_resumed);
        ex.iterate(0ns);
    }

    EXPECT_EQ(alive_when_resumed, true);
}

TEST(Executor, OnContextRunsOnTheContext)
{
    executor_with_context<int> ex(42);
    std::optional<int> seen;
    on_context(ex, [&seen](int& context) { seen = context; });
    ex.iterate(0ns);

    EXPECT_EQ(seen, 42);
}

// a socket nobody waits on is not watched
TEST(Executor, HungUpSocketWithoutWaitersDoesNotWakeTheLoop)
{
    executor ex;
    auto [fd1, fd2] = create_socket_pair();
    io::socket sock(ex, std::move(fd1));
    fd2.reset();

    const auto start = std::chrono::steady_clock::now();
    EXPECT_TRUE(ex.iterate(50ms));
    EXPECT_GE(std::chrono::steady_clock::now() - start, 40ms);

    std::optional<io::errc> read_ec;
    auto read = [](io::socket& sock, std::optional<io::errc>& read_ec) -> io::bg_task {
        std::array<std::byte, 16> buf {};
        std::size_t n = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_read_some(buf, n, ec);
        read_ec = ec;
    };
    read(sock, read_ec);
    // the end is there at once, the read still gives the control back before it returns
    EXPECT_FALSE(read_ec);
    ex.iterate(0ns);
    EXPECT_EQ(read_ec, io::errc::connection_closed);
}
#endif

TEST(Executor, YieldLetsQueuedTasksRunFirst)
{
    executor ex;
    std::vector<int> order;

    auto start_yielding = [](executor& e, std::vector<int>& order) -> bg_task {
        co_await e.jump_to_return_void();
        order.push_back(1);
        co_await e.yield();
        order.push_back(3);
    };
    auto start_other = [](executor& e, std::vector<int>& order) -> bg_task {
        co_await e.jump_to_return_void();
        order.push_back(2);
    };
    start_yielding(ex, order);
    start_other(ex, order);

    ex.iterate(0ns);
    ex.iterate(0ns);
    EXPECT_EQ(order, (std::vector<int> { 1, 2, 3 }));
}
