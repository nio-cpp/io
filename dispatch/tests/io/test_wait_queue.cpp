#include <chrono>
#include <coroutine>
#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/io/base/wait_queue.hpp"
#include "nio/io/cancel_scope.hpp"
#include "test_io.hpp"

#if defined(__SANITIZE_ADDRESS__)
#define NIO_TEST_LSAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define NIO_TEST_LSAN 1
#endif
#endif
#ifndef NIO_TEST_LSAN
#define NIO_TEST_LSAN 0
#endif
#if NIO_TEST_LSAN
#include <sanitizer/lsan_interface.h>
#endif

using namespace std::chrono_literals;

namespace
{
// std::noop_coroutine's handle is safe to .resume() any number of times without ever
// running real coroutine machinery -- exactly what task_node::task needs here.
io::task_node make_task_node()
{
    io::task_node n;
    n.task = std::noop_coroutine();
    return n;
}

std::vector<io::task_node*> to_vector(io::task_node* chain)
{
    std::vector<io::task_node*> out;
    for (io::task_node* n = chain; n; n = n->next) {
        out.push_back(n);
    }
    return out;
}

struct counted
{
    std::size_t refs = 0;
};

void intrusive_ptr_add_ref(counted* p)
{
    ++p->refs;
}

void intrusive_ptr_release(counted* p)
{
    --p->refs;
}

using int_result = std::expected<int, io::errc>;
}

TEST(WaitQueue, PushBackOrdersFifo)
{
    io::wait_queue<> q;
    io::queue_node wa, wb, wc;
    io::task_node a = make_task_node(), b = make_task_node(), c = make_task_node();

    q.push_back(wa, &a);
    q.push_back(wb, &b);
    q.push_back(wc, &c);

    EXPECT_EQ(q.pop_front(), &a);
    EXPECT_EQ(q.pop_front(), &b);
    EXPECT_EQ(q.pop_front(), &c);
    EXPECT_TRUE(q.empty());
}

TEST(WaitQueue, PushFrontPutsAtHead)
{
    io::wait_queue<> q;
    io::queue_node wa, wb, wc;
    io::task_node a = make_task_node(), b = make_task_node(), c = make_task_node();

    q.push_back(wa, &a);
    q.push_back(wb, &b);
    q.push_front(wc, &c);

    EXPECT_EQ(&q.front(), &wc);
    EXPECT_EQ(q.pop_front(), &c);
    EXPECT_EQ(q.pop_front(), &a);
    EXPECT_EQ(q.pop_front(), &b);
}

TEST(WaitQueue, PushFrontOnEmptyQueueSetsTailCorrectly)
{
    io::wait_queue<> q;
    io::queue_node wa, wb;
    io::task_node a = make_task_node(), b = make_task_node();

    q.push_front(wa, &a); // empty queue -- must set tail_ too, not just head_
    q.push_back(wb, &b); // if tail_ wasn't set above, this would be lost

    EXPECT_EQ(q.pop_front(), &a);
    EXPECT_EQ(q.pop_front(), &b);
    EXPECT_TRUE(q.empty());
}

TEST(WaitQueue, RemoveFromMiddleKeepsRestInOrder)
{
    io::wait_queue<> q;
    io::queue_node wa, wb, wc;
    io::task_node a = make_task_node(), b = make_task_node(), c = make_task_node();

    q.push_back(wa, &a);
    q.push_back(wb, &b);
    q.push_back(wc, &c);

    EXPECT_TRUE(q.remove(wb));

    EXPECT_EQ(q.pop_front(), &a);
    EXPECT_EQ(q.pop_front(), &c);
    EXPECT_TRUE(q.empty());
}

TEST(WaitQueue, RemoveTailThenPushBack)
{
    io::wait_queue<> q;
    io::queue_node wa, wb, wc;
    io::task_node a = make_task_node(), b = make_task_node(), c = make_task_node();

    q.push_back(wa, &a);
    q.push_back(wb, &b);

    EXPECT_TRUE(q.remove(wb));
    q.push_back(wc, &c);

    EXPECT_EQ(q.pop_front(), &a);
    EXPECT_EQ(q.pop_front(), &c);
    EXPECT_TRUE(q.empty());
}

TEST(WaitQueue, RemoveNotFoundReturnsFalse)
{
    io::wait_queue<> q;
    io::queue_node wa, wb;
    io::task_node a = make_task_node();

    q.push_back(wa, &a);

    EXPECT_FALSE(q.remove(wb));
    EXPECT_TRUE(q.remove(wa));
    EXPECT_FALSE(q.remove(wa));
}

TEST(WaitQueue, TakeAllReturnsEveryoneInFifoOrderAndEmptiesQueue)
{
    io::wait_queue<> q;
    io::queue_node wa, wb, wc;
    io::task_node a = make_task_node(), b = make_task_node(), c = make_task_node();

    q.push_back(wa, &a);
    q.push_back(wb, &b);
    q.push_back(wc, &c);

    EXPECT_EQ(to_vector(q.take_all()), (std::vector<io::task_node*> { &a, &b, &c }));
    EXPECT_TRUE(q.empty());
    EXPECT_FALSE(wa.is_linked());
}

TEST(WaitQueue, TakeAllReturnsNullptrWhenEmpty)
{
    io::wait_queue<> q;
    EXPECT_EQ(q.take_all(), nullptr);
}

// One chain of two queues, the second one after the first, as a socket wakes its readers and writers
TEST(WaitQueue, TakeAllPutsTheRestAfter)
{
    io::wait_queue<> readers, writers;
    io::queue_node wa, wb, wc;
    io::task_node a = make_task_node(), b = make_task_node(), c = make_task_node();

    readers.push_back(wa, &a);
    writers.push_back(wb, &b);
    writers.push_back(wc, &c);

    EXPECT_EQ(to_vector(readers.take_all(writers.take_all())), (std::vector<io::task_node*> { &a, &b, &c }));
    EXPECT_TRUE(readers.empty());
    EXPECT_TRUE(writers.empty());

    writers.push_back(wb, &b);
    EXPECT_EQ(to_vector(readers.take_all(writers.take_all())), (std::vector<io::task_node*> { &b }));
}

TEST(WaitQueue, ResumeAllInvokesEveryoneWithGivenStatusAndEmptiesQueue)
{
    io::wait_queue<> q;
    io::queue_node wa, wb;
    io::task_node a = make_task_node(), b = make_task_node();

    q.push_back(wa, &a);
    q.push_back(wb, &b);

    q.resume_all(io::errc::cancelled);

    EXPECT_EQ(a.status, io::errc::cancelled);
    EXPECT_EQ(b.status, io::errc::cancelled);
    EXPECT_TRUE(q.empty());
}

TEST(WaitQueue, DestroyedNodeLeavesTheQueue)
{
    io::wait_queue<> q;
    io::queue_node wa;
    io::task_node a = make_task_node(), b = make_task_node();

    q.push_back(wa, &a);
    {
        io::queue_node wb;
        q.push_back(wb, &b);
    }

    EXPECT_EQ(q.pop_front(), &a);
    EXPECT_TRUE(q.empty());
}

TEST_F(Io, WaitQueueWaitIsWokenOrEndedByTheScope)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::wait_queue<> q;
        std::vector<int> order;
        auto start_waiting = [](io::executor& e, io::wait_queue<>& q, std::vector<int>& order, int id) -> io::bg_task {
            EXPECT_EQ(co_await q.wait(e), io::errc::ok);
            order.push_back(id);
        };
        start_waiting(e, q, order, 1);
        start_waiting(e, q, order, 2);
        q.pop_front()->task.resume();
        q.pop_front()->task.resume();
        EXPECT_EQ(order, (std::vector<int> { 1, 2 }));

        std::vector<io::errc> r;
        r.push_back(co_await io::with_timeout(10ms, q.wait(e)));
        r.push_back(q.empty() ? io::errc::ok : io::errc::unknown); // the ended wait has left the queue
        got.set(r);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::timeout, io::errc::ok }));
}

TEST_F(Io, WaitQueueValueGoesToTheFirst)
{
    result<std::vector<std::string>> got;

    [](io::executor& e, result<std::vector<std::string>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::wait_queue<std::string> q;
        std::vector<std::string> received;
        auto start_waiting = [](io::executor& e, io::wait_queue<std::string>& q, std::vector<std::string>& received, io::queue_place_e place) -> io::bg_task {
            std::expected<std::string, io::errc> v = co_await q.wait(e, place);
            received.push_back(v ? *v : "error");
        };
        start_waiting(e, q, received, io::queue_place_e::to_back);
        start_waiting(e, q, received, io::queue_place_e::to_back);
        start_waiting(e, q, received, io::queue_place_e::to_front);

        q.wake_one("first");
        EXPECT_EQ(received, (std::vector<std::string> { "first" }));
        q.wake_one("second");
        q.wake_one("third");
        EXPECT_TRUE(q.empty());
        got.set(received);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<std::string> { "first", "second", "third" }));
}

TEST_F(Io, WaitQueueValueErrors)
{
    result<std::vector<int_result>> got;

    [](io::executor& e, result<std::vector<int_result>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::wait_queue<int> q;
        std::vector<int_result> r;

        r.push_back(co_await io::with_timeout(10ms, q.wait(e)));
        EXPECT_TRUE(q.empty());

        auto start_waiting = [](io::executor& e, io::wait_queue<int>& q, std::vector<int_result>& r) -> io::bg_task {
            r.push_back(co_await q.wait(e));
        };
        start_waiting(e, q, r);
        q.resume_all(io::errc::cancelled);
        start_waiting(e, q, r);
        q.wake_one(7);
        got.set(r);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<int_result> { std::unexpected(io::errc::timeout), std::unexpected(io::errc::cancelled), 7 }));
}

TEST_F(Io, ResumeChainLaterWakesOnceTheCallerHasGoneOn)
{
    result<std::vector<std::size_t>> got;

    [](io::executor& e, result<std::vector<std::size_t>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::wait_queue<> q;
        counted owner;
        std::vector<io::errc> woken;
        auto start_waiting = [](io::executor& e, io::wait_queue<>& q, std::vector<io::errc>& woken) -> io::bg_task {
            woken.push_back(co_await q.wait(e));
        };
        start_waiting(e, q, woken);
        start_waiting(e, q, woken);

        std::vector<std::size_t> r;
        io::resume_chain_later(e, q.take_all(), io::errc::cancelled, nio::core::intrusive_ptr<counted>(nio::core::add_ref, &owner));
        r.push_back(woken.size());
        r.push_back(owner.refs);
        co_await e.jump_to_return_void();
        r.push_back(woken.size());
        r.push_back(owner.refs);
        EXPECT_EQ(woken, (std::vector<io::errc> { io::errc::cancelled, io::errc::cancelled }));
        got.set(r);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<std::size_t> { 0, 1, 2, 0 }));
}

TEST_F(Io, ResumeChainLaterWinsOverTheScope)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::wait_queue<> q;
        std::vector<io::errc> woken;
        [](io::executor& e, io::wait_queue<>& q, std::vector<io::errc>& woken) -> io::bg_task {
            auto wait = [](io::executor& e, io::wait_queue<>& q) -> io::task<io::errc> {
                co_return co_await q.wait(e);
            };
            woken.push_back(co_await wait(e, q).with_deadline(io::deadline_t(std::chrono::steady_clock::now() - 1h)));
        }(e, q, woken);

        // the expired timer of the scope fires on the next iteration, after the chain is taken
        io::resume_chain_later(e, q.take_all(), io::errc::cancelled);
        co_await e.jump_to_return_void();
        co_await e.jump_to_return_void();
        got.set(woken);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::cancelled }));
}

namespace
{
struct frame_guard_t
{
    bool& destroyed;

    ~frame_guard_t()
    {
        destroyed = true;
    }
};

struct leak_check_disabler_t
{
#if NIO_TEST_LSAN
    leak_check_disabler_t()
    {
        __lsan_disable();
    }

    ~leak_check_disabler_t()
    {
        __lsan_enable();
    }
#endif
};
}

TEST(WaitQueue, StopEndsAWaitUnderNoScope)
{
    io::wait_queue<> queue;
    std::optional<io::errc> got;
    bool destroyed = false;
    {
        io::executor e;
        [](io::executor& e, io::wait_queue<>& queue, std::optional<io::errc>& got, bool& destroyed) -> io::bg_task {
            frame_guard_t guard { destroyed };
            co_await e.jump_to_return_void();
            got = co_await queue.wait(e);
        }(e, queue, got, destroyed);
        e.iterate(0ns);
        EXPECT_FALSE(got);
    } // the destructor of the executor stops it

    EXPECT_EQ(got, io::errc::stopping_executor);
    EXPECT_TRUE(destroyed);
}

TEST(WaitQueue, StopEndsAWaitUnderAScope)
{
    io::wait_queue<> queue;
    std::optional<io::errc> got;
    bool destroyed = false;
    {
        io::executor e;
        [](io::executor& e, io::wait_queue<>& queue, std::optional<io::errc>& got, bool& destroyed) -> io::bg_task {
            frame_guard_t guard { destroyed };
            co_await e.jump_to_return_void();
            got = co_await [](io::executor& e, io::wait_queue<>& queue) -> io::task<io::errc> {
                co_return co_await queue.wait(e);
            }(e, queue)
                                                                               .with_timeout(1h);
        }(e, queue, got, destroyed);
        e.iterate(0ns);
    }

    EXPECT_EQ(got, io::errc::stopping_executor);
    EXPECT_TRUE(destroyed);
}

TEST(WaitQueue, StopEndsTheWaitsOfTheUnwinding)
{
    io::wait_queue<> queue;
    std::vector<io::errc> got;
    bool destroyed = false;
    {
        io::executor e;
        [](io::executor& e, io::wait_queue<>& queue, std::vector<io::errc>& got, bool& destroyed) -> io::bg_task {
            frame_guard_t guard { destroyed };
            co_await e.jump_to_return_void();
            got.push_back(co_await queue.wait(e));
            got.push_back(co_await queue.wait(e));
        }(e, queue, got, destroyed);
        e.iterate(0ns);
    }

    EXPECT_EQ(got, (std::vector { io::errc::stopping_executor, io::errc::stopping_executor }));
    EXPECT_TRUE(destroyed);
}

TEST(WaitQueue, StopGivesUpOnAWaitThatComesBackForever)
{
    io::wait_queue<> queue;
    std::size_t ended = 0;
    {
        io::executor e;
        {
            // the frame is meant to stay
            [[maybe_unused]] const leak_check_disabler_t no_leak_check;
            [](io::executor& e, io::wait_queue<>& queue, std::size_t& ended) -> io::bg_task {
                co_await e.jump_to_return_void();
                while (co_await queue.wait(e) == io::errc::stopping_executor) {
                    ++ended;
                }
            }(e, queue, ended);
        }
        e.iterate(0ns);
    }

    // once a round, the last one leaves it waiting
    EXPECT_EQ(ended, std::size_t(io::executor::max_stop_rounds));
    EXPECT_FALSE(queue.empty());
}
