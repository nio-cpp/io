#include <atomic>
#include <chrono>
#include <expected>
#include <latch>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "nio/io/blocking_pool.hpp"
#include "nio/io/cancel_scope.hpp"
#include "nio/io/mutex.hpp"
#include "test_io.hpp"

using namespace std::chrono_literals;

namespace
{

static_assert(std::same_as<io::details::blocking_result_t<int (*)()>, int>);
static_assert(std::same_as<io::details::blocking_result_t<void (*)(std::stop_token)>, void>);
static_assert(std::same_as<decltype(std::declval<io::blocking_pool&>().run(std::declval<io::executor&>(), [] { return 1; })), io::task<std::expected<int, io::errc>>>);

struct gate_t
{
    void wait()
    {
        entered.set(true);
        std::unique_lock lock(mutex);
        cv.wait(lock, [this] { return open; });
    }

    void release()
    {
        std::lock_guard lock(mutex);
        open = true;
        cv.notify_all();
    }

    std::mutex mutex;
    std::condition_variable cv;
    bool open = false;
    result<bool> entered;
};

}

TEST_F(Io, BlockingPoolReturnsTheValue)
{
    io::blocking_pool pool;
    result<std::pair<std::expected<int, io::errc>, bool>> got;

    [](io::executor& e, io::blocking_pool& pool, result<std::pair<std::expected<int, io::errc>, bool>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        const std::thread::id executor_thread = std::this_thread::get_id();
        std::thread::id pool_thread;
        std::expected<int, io::errc> r = co_await pool.run(e, [&] {
            pool_thread = std::this_thread::get_id();
            return 42;
        });
        got.set(std::pair { r, pool_thread != executor_thread && pool_thread != std::thread::id {} });
    }(e, pool, got);

    EXPECT_EQ(got.get(), (std::pair { std::expected<int, io::errc>(42), true }));
}

TEST_F(Io, BlockingPoolRunsVoid)
{
    io::blocking_pool pool;
    result<std::pair<bool, int>> got;

    [](io::executor& e, io::blocking_pool& pool, result<std::pair<bool, int>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        int called = 0;
        std::expected<void, io::errc> r = co_await pool.run(e, [&] { ++called; });
        got.set(std::pair { r.has_value(), called });
    }(e, pool, got);

    EXPECT_EQ(got.get(), (std::pair { true, 1 }));
}

TEST_F(Io, BlockingPoolRethrows)
{
    io::blocking_pool pool;
    result<std::string> got;

    [](io::executor& e, io::blocking_pool& pool, result<std::string>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        try {
            (void) co_await pool.run(e, []() -> int { throw std::runtime_error("boom"); });
            got.set(std::string("no throw"));
        } catch (const std::runtime_error& exc) {
            got.set(std::string(exc.what()));
        }
    }(e, pool, got);

    EXPECT_EQ(got.get(), "boom");
}

TEST_F(Io, BlockingPoolDoesNotBlockTheExecutor)
{
    io::blocking_pool pool;
    gate_t gate;
    result<bool> slept;
    result<std::expected<int, io::errc>> got;

    [](io::executor& e, io::blocking_pool& pool, gate_t& gate, result<std::expected<int, io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        got.set(co_await pool.run(e, [&] {
            gate.wait();
            return 1;
        }));
    }(e, pool, gate, got);

    [](io::executor& e, result<bool>& slept) -> io::bg_task {
        co_await e.jump_to_return_void();
        slept.set(co_await e.async_sleep_for(10ms) == io::errc::ok);
    }(e, slept);

    EXPECT_TRUE(slept.get());
    gate.release();
    EXPECT_EQ(got.get(), 1);
}

TEST_F(Io, BlockingPoolScopeEndsQueuedWait)
{
    io::blocking_pool pool;
    gate_t gate;
    result<bool> second_called;
    result<std::expected<int, io::errc>> second;
    result<std::expected<int, io::errc>> first;

    [](io::executor& e, io::blocking_pool& pool, gate_t& gate, result<std::expected<int, io::errc>>& first) -> io::bg_task {
        co_await e.jump_to_return_void();
        first.set(co_await pool.run(e, [&gate] {
            gate.wait();
            return 1;
        }));
    }(e, pool, gate, first);

    [](io::executor& e, io::blocking_pool& pool, result<bool>& called, result<std::expected<int, io::errc>>& second) -> io::bg_task {
        co_await e.jump_to_return_void();
        second.set(co_await pool.run(e, [called](std::stop_token token) mutable {
                                    called.set(token.stop_requested());
                                    return 2;
                                })
                .with_timeout(20ms));
    }(e, pool, second_called, second);

    EXPECT_EQ(second.get(), std::unexpected(io::errc::timeout));
    gate.release();
    EXPECT_EQ(first.get(), 1);
    EXPECT_TRUE(second_called.get());
}

TEST_F(Io, BlockingPoolScopeEndsRunningWait)
{
    io::blocking_pool pool;
    result<std::pair<std::expected<int, io::errc>, bool>> got;
    result<bool> stopped;

    [](io::executor& e, io::blocking_pool& pool, result<bool>& stopped, result<std::pair<std::expected<int, io::errc>, bool>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        const auto start = std::chrono::steady_clock::now();
        std::expected<int, io::errc> r = co_await pool.run(e, [stopped](std::stop_token token) mutable {
                                                          while (!token.stop_requested()) {
                                                              std::this_thread::sleep_for(1ms);
                                                          }
                                                          // the waiter is gone by now
                                                          std::this_thread::sleep_for(50ms);
                                                          stopped.set(true);
                                                          return 1;
                                                      })
                                             .with_timeout(20ms);
        got.set(std::pair { r, std::chrono::steady_clock::now() - start < 50ms });
    }(e, pool, stopped, got);

    EXPECT_EQ(got.get(), (std::pair { std::expected<int, io::errc>(std::unexpected(io::errc::timeout)), true }));
    EXPECT_TRUE(stopped.get());
}

TEST_F(Io, BlockingPoolScopeDoesNotWaitForTheFunction)
{
    io::blocking_pool pool;
    result<std::pair<std::expected<int, io::errc>, bool>> got;

    [](io::executor& e, io::blocking_pool& pool, result<std::pair<std::expected<int, io::errc>, bool>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        const auto start = std::chrono::steady_clock::now();
        std::expected<int, io::errc> r = co_await pool.run(e, [] {
                                                          std::this_thread::sleep_for(200ms);
                                                          return 1;
                                                      })
                                             .with_timeout(10ms);
        got.set(std::pair { r, std::chrono::steady_clock::now() - start < 100ms });
    }(e, pool, got);

    EXPECT_EQ(got.get(), (std::pair { std::expected<int, io::errc>(std::unexpected(io::errc::timeout)), true }));
}

TEST_F(Io, BlockingJobWaitsAgainAfterTheScope)
{
    io::blocking_pool pool;
    gate_t gate;
    result<std::pair<std::expected<int, io::errc>, std::expected<int, io::errc>>> got;

    [](io::executor& e, io::blocking_pool& pool, gate_t& gate, result<std::pair<std::expected<int, io::errc>, std::expected<int, io::errc>>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        auto job = pool.submit([&gate] {
            gate.wait();
            return 1;
        });
        std::expected<int, io::errc> first = co_await job.wait(e).with_timeout(20ms);
        gate.release();
        got.set(std::pair { first, co_await job.wait(e) });
    }(e, pool, gate, got);

    EXPECT_EQ(got.get(), (std::pair { std::expected<int, io::errc>(std::unexpected(io::errc::timeout)), std::expected<int, io::errc>(1) }));
}

// without the mutex one increment is lost, and the plain int is a data race
TEST_F(Io, BlockingPoolRunUnderMutexSerializes)
{
    io::blocking_pool pool({ .min_threads = 2, .max_threads = 2 });
    io::mutex mutex(e);
    int value = 0;
    result<std::expected<void, io::errc>> first;
    result<std::expected<void, io::errc>> second;

    const auto increment = [](io::executor& e, io::blocking_pool& pool, io::mutex& mutex, int& value, result<std::expected<void, io::errc>>& done) -> io::bg_task {
        co_await e.jump_to_return_void();
        done.set(co_await pool.run(mutex, [&value] {
            const int was = value;
            std::this_thread::sleep_for(10ms);
            value = was + 1;
        }));
    };
    increment(e, pool, mutex, value, first);
    increment(e, pool, mutex, value, second);

    EXPECT_TRUE(first.get());
    EXPECT_TRUE(second.get());
    EXPECT_EQ(value, 2);
}

TEST_F(Io, BlockingPoolRunUnderMutexHoldsItUntilTheWorkEnds)
{
    io::blocking_pool pool({ .min_threads = 2, .max_threads = 2 });
    io::mutex mutex(e);
    gate_t gate;
    bool first_ended = false;
    result<std::expected<int, io::errc>> first;
    result<std::pair<std::expected<bool, io::errc>, std::expected<bool, io::errc>>> next;

    [](io::executor& e, io::blocking_pool& pool, io::mutex& mutex, gate_t& gate, bool& first_ended, result<std::expected<int, io::errc>>& first)
        -> io::bg_task {
        co_await e.jump_to_return_void();
        first.set(co_await pool.run(mutex, [&gate, &first_ended] {
                                   gate.wait();
                                   first_ended = true;
                                   return 1;
                               })
                .with_timeout(20ms));
    }(e, pool, mutex, gate, first_ended, first);
    EXPECT_EQ(first.get(), std::unexpected(io::errc::timeout));

    [](io::executor& e,
        io::blocking_pool& pool,
        io::mutex& mutex,
        gate_t& gate,
        bool& first_ended,
        result<std::pair<std::expected<bool, io::errc>, std::expected<bool, io::errc>>>& next) -> io::bg_task {
        co_await e.jump_to_return_void();
        const auto read = [&first_ended] { return first_ended; };
        auto blocked = co_await pool.run(mutex, read).with_timeout(50ms);
        gate.release();
        auto after = co_await pool.run(mutex, read);
        next.set(std::pair { blocked, after });
    }(e, pool, mutex, gate, first_ended, next);

    EXPECT_EQ(next.get(), (std::pair { std::expected<bool, io::errc>(std::unexpected(io::errc::timeout)), std::expected<bool, io::errc>(true) }));
}

TEST_F(Io, BlockingPoolRunUnderMutexEndsTheWaitForTheMutex)
{
    io::blocking_pool pool;
    io::mutex mutex(e);
    bool called = false;
    result<std::expected<void, io::errc>> got;

    [](io::executor& e, io::blocking_pool& pool, io::mutex& mutex, bool& called, result<std::expected<void, io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::errc ec = io::errc::ok;
        std::expected<void, io::errc> r;
        {
            auto held = co_await mutex.acquire(ec);
            r = co_await pool.run(mutex, [&called] { called = true; }).with_timeout(10ms);
        }
        got.set(r);
    }(e, pool, mutex, called, got);

    EXPECT_EQ(got.get(), std::unexpected(io::errc::timeout));
    EXPECT_FALSE(called);
}

TEST_F(Io, BlockingPoolRunUnderMutexPassesOnAfterTheWorkError)
{
    io::blocking_pool pool;
    io::mutex mutex(e);
    result<std::pair<std::expected<int, io::errc>, std::expected<int, io::errc>>> got;

    [](io::executor& e, io::blocking_pool& pool, io::mutex& mutex, result<std::pair<std::expected<int, io::errc>, std::expected<int, io::errc>>>& got)
        -> io::bg_task {
        co_await e.jump_to_return_void();
        auto first = co_await pool.run(mutex, [] { return std::expected<int, io::errc>(std::unexpected(io::errc::timeout)); });
        auto second = co_await pool.run(mutex, [] { return 2; }).with_timeout(1s);
        got.set(std::pair { first, second });
    }(e, pool, mutex, got);

    EXPECT_EQ(got.get(), (std::pair { std::expected<int, io::errc>(std::unexpected(io::errc::timeout)), std::expected<int, io::errc>(2) }));
}

TEST_F(Io, BlockingPoolStopCancelsQueued)
{
    io::blocking_pool pool;
    gate_t gate;
    result<std::expected<int, io::errc>> first;
    result<std::expected<int, io::errc>> second;
    result<std::expected<int, io::errc>> late;

    [](io::executor& e, io::blocking_pool& pool, gate_t& gate, result<std::expected<int, io::errc>>& first) -> io::bg_task {
        co_await e.jump_to_return_void();
        first.set(co_await pool.run(e, [&] {
            gate.wait();
            return 1;
        }));
    }(e, pool, gate, first);

    [](io::executor& e, io::blocking_pool& pool, result<std::expected<int, io::errc>>& second) -> io::bg_task {
        co_await e.jump_to_return_void();
        second.set(co_await pool.run(e, [] { return 2; }));
    }(e, pool, second);

    // the first one is called, the second one is queued by the executor thread before the stop below takes the queue
    ASSERT_TRUE(gate.entered.get());
    result<bool> queued;
    [](io::executor& e, result<bool>& queued) -> io::bg_task {
        co_await e.jump_to_return_void();
        queued.set(true);
    }(e, queued);
    ASSERT_TRUE(queued.get());

    EXPECT_FALSE(pool.stop(20ms));
    EXPECT_EQ(second.get(), std::unexpected(io::errc::cancelled));
    gate.release();
    EXPECT_TRUE(pool.stop(io::timeout_t::infinity));
    EXPECT_EQ(first.get(), 1);

    [](io::executor& e, io::blocking_pool& pool, result<std::expected<int, io::errc>>& late) -> io::bg_task {
        co_await e.jump_to_return_void();
        late.set(co_await pool.run(e, [] { return 3; }));
    }(e, pool, late);
    EXPECT_EQ(late.get(), std::unexpected(io::errc::cancelled));
}

TEST_F(Io, BlockingPoolGrowsToMaxThreads)
{
    constexpr int works = 4;
    io::blocking_pool pool({ .min_threads = 0, .max_threads = works });
    std::latch all_called(works);
    std::vector<result<std::expected<int, io::errc>>> got(works);

    for (int i = 0; i < works; ++i) {
        [](io::executor& e, io::blocking_pool& pool, std::latch& all_called, int i, result<std::expected<int, io::errc>>& got) -> io::bg_task {
            co_await e.jump_to_return_void();
            got.set(co_await pool.run(e, [&all_called, i] {
                all_called.arrive_and_wait();
                return i;
            }));
        }(e, pool, all_called, i, got[i]);
    }

    for (int i = 0; i < works; ++i) {
        EXPECT_EQ(got[i].get(), i);
    }
}

TEST_F(Io, BlockingPoolIdleThreadEnds)
{
    io::blocking_pool pool({ .min_threads = 0, .max_threads = 1, .idle_timeout = 0ms });

    for (int i = 0; i < 2; ++i) {
        result<std::expected<int, io::errc>> got;
        [](io::executor& e, io::blocking_pool& pool, int i, result<std::expected<int, io::errc>>& got) -> io::bg_task {
            co_await e.jump_to_return_void();
            got.set(co_await pool.run(e, [i] { return i; }));
        }(e, pool, i, got);
        EXPECT_EQ(got.get(), i);
        std::this_thread::sleep_for(50ms);
    }
    // nothing left to wait for: the thread has ended by itself
    EXPECT_TRUE(pool.stop(0ms));
}

TEST_F(Io, BlockingPoolDoesNotNestExpected)
{
    static_assert(std::same_as<decltype(std::declval<io::blocking_pool&>().run(std::declval<io::executor&>(), [] { return std::expected<int, io::errc>(1); })), io::task<std::expected<int, io::errc>>>);

    io::blocking_pool pool;
    result<std::pair<std::expected<int, io::errc>, std::expected<int, io::errc>>> got;

    [](io::executor& e, io::blocking_pool& pool, result<std::pair<std::expected<int, io::errc>, std::expected<int, io::errc>>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        std::expected<int, io::errc> value = co_await pool.run(e, [] { return std::expected<int, io::errc>(42); });
        std::expected<int, io::errc> error = co_await pool.run(e, [] { return std::expected<int, io::errc>(std::unexpected(io::errc::timeout)); });
        got.set(std::pair { value, error });
    }(e, pool, got);

    EXPECT_EQ(got.get(), (std::pair { std::expected<int, io::errc>(42), std::expected<int, io::errc>(std::unexpected(io::errc::timeout)) }));
}
