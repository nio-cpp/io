#include <chrono>
#include <concepts>
#include <coroutine>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>
#include <kelcoro/task.hpp>

#include "nio/io/cancel_scope.hpp"
#include "nio/io/tasks.hpp"

namespace io = nio::io;
using namespace std::chrono_literals;

// io::uncancellable() and io::with_timeout() take their result type from io::details::await_result_t
namespace
{

struct ready_awaiter
{
    static bool await_ready() noexcept { return true; }
    static void await_suspend(std::coroutine_handle<>) noexcept {}
};

// await_resume() is called on the awaiter as an lvalue
struct ref_qualified_resume : ready_awaiter
{
    using io_cancellable = void;
    int await_resume() & { return 1; }
    long await_resume() && { return 2; }
};

struct lvalue_only_resume : ready_awaiter
{
    using io_cancellable = void;
    int await_resume() & { return 1; }
};

namespace adl
{
    struct awaitable
    {
        using io_cancellable = void;
    };

    struct awaiter : ready_awaiter
    {
        int await_resume() { return 1; }
    };

    awaiter operator co_await(awaitable)
    {
        return {};
    }
}

// the rvalue one is taken: co_await of an rvalue
struct ref_qualified_co_await
{
    using io_cancellable = void;

    struct lvalue_awaiter : ready_awaiter
    {
        int await_resume() { return 1; }
    };

    struct rvalue_awaiter : ready_awaiter
    {
        long await_resume() { return 2; }
    };

    lvalue_awaiter operator co_await() & { return {}; }
    rvalue_awaiter operator co_await() && { return {}; }
};

struct const_co_await
{
    using io_cancellable = void;

    struct awaiter : ready_awaiter
    {
        int await_resume() { return 1; }
    };

    awaiter operator co_await() const { return {}; }
};

struct co_await_by_reference
{
    using io_cancellable = void;

    struct awaiter : ready_awaiter
    {
        int await_resume() { return 1; }
    };

    awaiter& operator co_await() { return inner; }

    awaiter inner;
};

struct awaiter_with_co_await : ready_awaiter
{
    using io_cancellable = void;

    struct awaiter : ready_awaiter
    {
        long await_resume() { return 2; }
    };

    int await_resume() { return 1; }
    awaiter operator co_await() { return {}; }
};

// moved out of the awaiter: a wrapper gives back a value, the awaiter dies with it
struct moving_resume : ready_awaiter
{
    using io_cancellable = void;
    int v = 1;
    int&& await_resume() { return std::move(v); }
};

struct lvalue_resume : ready_awaiter
{
    using io_cancellable = void;
    int v = 1;
    int& await_resume() { return v; }
};

// a const prvalue of a class type keeps its const, the wrapper gives back a value it can move
struct const_resume : ready_awaiter
{
    using io_cancellable = void;
    const std::string await_resume() { return "1"; }
};

struct move_only_resume : ready_awaiter
{
    using io_cancellable = void;
    std::unique_ptr<int> await_resume() { return std::make_unique<int>(1); }
};

static_assert(std::same_as<io::details::await_result_t<ref_qualified_resume>, int>);
static_assert(std::same_as<io::details::await_result_t<lvalue_only_resume>, int>);
static_assert(std::same_as<io::details::await_result_t<adl::awaitable>, int>);
static_assert(std::same_as<io::details::await_result_t<ref_qualified_co_await>, long>);
static_assert(std::same_as<io::details::await_result_t<const_co_await>, int>);
static_assert(std::same_as<io::details::await_result_t<co_await_by_reference>, int>);
static_assert(std::same_as<io::details::await_result_t<awaiter_with_co_await>, long>);
static_assert(std::same_as<io::details::await_result_t<moving_resume>, int&&>);
static_assert(std::same_as<io::details::await_result_t<lvalue_resume>, int&>);
static_assert(std::same_as<io::details::await_result_t<std::suspend_always>, void>);
static_assert(std::same_as<io::details::await_result_t<io::task<int>>, int>);
static_assert(std::same_as<io::details::await_result_t<io::task<int&>>, int&>);

static_assert(std::same_as<io::details::wrapped_result_t<moving_resume>, int>);
static_assert(std::same_as<io::details::wrapped_result_t<lvalue_resume>, int&>);
static_assert(std::same_as<io::details::await_result_t<const_resume>, const std::string>);
static_assert(std::same_as<io::details::wrapped_result_t<const_resume>, std::string>);
static_assert(std::same_as<io::details::wrapped_result_t<std::suspend_always>, void>);

// nothing here suspends, so no executor is needed
template <typename A>
dd::task<void> compare_with_co_await()
{
    if constexpr (std::is_void_v<io::details::await_result_t<A>>) {
        co_await A {};
        co_await io::uncancellable(A {});
        co_await io::with_timeout(1s, A {});
    } else {
        decltype(auto) direct = co_await A {};
        static_assert(std::same_as<decltype(direct), io::details::await_result_t<A>>);

        decltype(auto) uncancellable = co_await io::uncancellable(A {});
        static_assert(std::same_as<decltype(uncancellable), io::details::wrapped_result_t<A>>);

        decltype(auto) limited = co_await io::with_timeout(1s, A {});
        static_assert(std::same_as<decltype(limited), io::details::wrapped_result_t<A>>);
    }
}

template <typename... A>
void compare_all()
{
    (compare_with_co_await<A>().start_and_detach(), ...);
}

}

TEST(AwaitResult, WrappersGiveWhatCoAwaitGives)
{
    compare_all<ref_qualified_resume, lvalue_only_resume, adl::awaitable, ref_qualified_co_await, const_co_await,
        co_await_by_reference, awaiter_with_co_await, moving_resume, const_resume, move_only_resume, std::suspend_never>();
}
