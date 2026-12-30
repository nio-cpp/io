#pragma once

#include <concepts>
#include <coroutine>
#include <exception>
#include <format>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

#include <kelcoro/task.hpp>

#include "nio/core/invariant.hpp"
#include "nio/core/unreachable.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/timeout.hpp"

namespace nio::io
{

enum struct cancel_reason_e
{
    manual, // cancel_scope::cancel()
    timeout, // the deadline of a cancel_scope
    stopping_executor,
};

inline std::string_view to_string(cancel_reason_e reason)
{
    switch (reason) {
        case cancel_reason_e::manual:
            return "manual";
        case cancel_reason_e::timeout:
            return "timeout";
        case cancel_reason_e::stopping_executor:
            return "stopping_executor";
    }
    core::unreachable();
}

inline io::errc to_errc(cancel_reason_e reason) noexcept
{
    switch (reason) {
        case cancel_reason_e::manual:
            return io::errc::cancelled;
        case cancel_reason_e::timeout:
            return io::errc::timeout;
        case cancel_reason_e::stopping_executor:
            return io::errc::stopping_executor;
    }
    core::unreachable();
}

// Thrown by executor::jump_to_or_throw_cancel(); io::cancellable_bg_task ends quietly on it
struct cancelled : std::exception
{
    explicit cancelled(cancel_reason_e reason) noexcept
        : reason(reason)
    {
    }

    const char* what() const noexcept override
    {
        switch (reason) {
            case cancel_reason_e::manual:
                return "Task was cancelled: manual";
            case cancel_reason_e::timeout:
                return "Task was cancelled: timeout";
            case cancel_reason_e::stopping_executor:
                return "Task was cancelled: stopping_executor";
        }
        core::unreachable();
    }

    cancel_reason_e reason;
};

struct cancel_scope;

namespace this_coro
{
    // the innermost cancel_scope of the io::task, nullptr if none
    struct scope_t
    {
        explicit scope_t() = default;
    };

    inline constexpr scope_t scope {};

    /*
        auto found = co_await lookup(name).with_timeout(1s);
        if (!found && !co_await scope_end)
            co_return fallback; // the 1s has passed, the caller's has not
    */
    struct scope_end_t
    {
        explicit scope_end_t() = default;
    };

    inline constexpr scope_end_t scope_end {};
}

namespace details
{
    // nullptr for a coroutine that is not an io::task
    template <typename P>
    io::cancel_scope* scope_of(std::coroutine_handle<P> h) noexcept
    {
        if constexpr (requires { { h.promise().ctx.current_scope } -> std::convertible_to<io::cancel_scope*>; }) {
            return h.promise().ctx.current_scope;
        } else {
            return nullptr;
        }
    }

    // What io::uncancellable() awaits: lets what is not io::cancellable through await_transform
    template <typename A>
    struct unchecked
    {
        A&& awaitable;
    };

    template <typename T>
    inline constexpr bool is_unchecked = false;

    template <typename A>
    inline constexpr bool is_unchecked<unchecked<A>> = true;

    struct scope_awaiter
    {
        io::cancel_scope* scope;

        static bool await_ready() noexcept
        {
            return true;
        }

        static void await_suspend(std::coroutine_handle<>) noexcept {}

        io::cancel_scope* await_resume() const noexcept
        {
            return scope;
        }
    };

    template <typename Scope>
    struct scope_end_awaiter
    {
        const Scope* scope;

        static bool await_ready() noexcept
        {
            return true;
        }

        static void await_suspend(std::coroutine_handle<>) noexcept {}

        std::optional<io::cancel_reason_e> await_resume() const noexcept
        {
            if (!scope || !scope->ends_at().is_expired())
                return std::nullopt;
            return scope->reason();
        }
    };
}

/*
What an io::task may co_await: an awaitable whose wait ends with the cancel_scope of the task (or that waits only for
the executor). The rest goes through io::uncancellable()

    struct my_awaiter
    {
        using io_cancellable = void; // its wait is armed with io::scope_timer
        ...
    };
*/
template <typename A>
concept cancellable = requires { typename std::remove_cvref_t<A>::io_cancellable; } || std::same_as<std::remove_cvref_t<A>, std::suspend_always> || std::same_as<std::remove_cvref_t<A>, std::suspend_never>;

/*
A task started without an owner (start(), start_and_detach()) runs under no scope, also when it is awaited later.

    struct quiet_context : io::task_context
    {
        template <typename P>
        static void on_ignored_exception(std::coroutine_handle<P>) noexcept {}
    };
    using quiet_task = io::basic_task<void, quiet_context>;
*/
struct task_context : dd::null_context
{
    io::cancel_scope* current_scope = nullptr;

    // A task awaited after start() is in its own scopes already: the owner's would cut them off
    template <typename OwnerPromise, typename P>
    void on_owner_setted(std::coroutine_handle<OwnerPromise> owner, std::coroutine_handle<P>) noexcept
    {
        if (!started_) {
            current_scope = io::details::scope_of(owner);
        }
    }

    // kelcoro calls it after on_owner_setted(), and again when a started task is awaited
    // NOTE: a derived context with its own on_start() calls this one
    template <typename P>
    void on_start(std::coroutine_handle<P>) noexcept
    {
        started_ = true;
    }

private:
    bool started_ = false;
};

/*
An exception that leaves a detached task leaves executor::run() uncaught: executors are actors pinned to their threads,
and the program terminates then. There is no UB: the task stays suspended at its final point, so only its frame leaks.
Freeing it would need the handle of the task that threw, while run() knows only the task it resumed, which may be a
nested one that only passed it on
*/
struct rethrow_context : io::task_context
{
    template <typename P>
    static void on_ignored_exception(std::coroutine_handle<P>)
    {
        throw;
    }
};

namespace details
{
    template <typename Ctx>
    concept task_context_like = std::derived_from<Ctx, io::task_context>;
}

// await_transform lets through only what is io::cancellable
template <typename T, io::details::task_context_like Ctx>
struct task_promise : dd::task_promise<T, Ctx>
{
    using base = dd::task_promise<T, Ctx>;

    auto await_transform(dd::this_coro::get_context_t t) noexcept
    {
        return base::await_transform(t);
    }

    auto await_transform(dd::this_coro::get_handle_t t) noexcept
    {
        return base::await_transform(t);
    }

    auto await_transform(dd::this_coro::get_return_place_t t) noexcept
    {
        return base::await_transform(t);
    }

    io::details::scope_awaiter await_transform(io::this_coro::scope_t) noexcept
    {
        return { this->ctx.current_scope };
    }

    io::details::scope_end_awaiter<io::cancel_scope> await_transform(io::this_coro::scope_end_t) noexcept
    {
        return { this->ctx.current_scope };
    }

    template <typename A>
    decltype(auto) await_transform(A&& a) noexcept
    {
        if constexpr (io::details::is_unchecked<std::remove_cvref_t<A>>) {
            return std::forward<decltype(a.awaitable)>(a.awaitable);
        } else {
            static_assert(io::cancellable<A>, "io::task awaits only what its cancel_scope applies to; wrap it in io::uncancellable()");
            return std::forward<A>(a);
        }
    }
};

template <typename T>
struct unscoped_task;

// io_cancellable: the task it waits for obeys the scope itself
template <typename Awaiter>
struct task_wait_awaiter : Awaiter
{
    using io_cancellable = void;
};

// What it awaits obeys the cancel_scopes of the awaiting task
template <typename T, io::details::task_context_like Ctx>
struct [[nodiscard]] basic_task : dd::task<T, Ctx>
{
    using promise_type = io::task_promise<T, Ctx>;
    using io_cancellable = void;

    using dd::task<T, Ctx>::task;

    io::basic_task<T, io::rethrow_context> with_timeout(io::timeout_t timeout) &&;

    io::basic_task<T, io::rethrow_context> with_deadline(io::deadline_t deadline) &&;

    io::unscoped_task<T> uncancellable() &&;

    // Waits without taking the result; get() gives it or rethrows
    auto wait() noexcept
    {
        return io::task_wait_awaiter<decltype(dd::task<T, Ctx>::wait())> { dd::task<T, Ctx>::wait() };
    }

    // TODO: dd::task has them since kelcoro 1.7.1
    // Precondition: it has ended
    [[nodiscard]] bool has_exception() const noexcept
    {
        NIO_INVARIANT(this->raw_handle().done());
        return this->raw_handle().promise().has_exception();
    }

    // Precondition: has_exception()
    [[nodiscard]] std::exception_ptr take_exception() const noexcept
    {
        NIO_INVARIANT(has_exception());
        return this->raw_handle().promise().take_exception();
    }
};

template <typename T>
using task = io::basic_task<T, rethrow_context>;

// A limit or another uncancellable() on it would change nothing, so they do not compile
template <typename T>
struct [[nodiscard]] unscoped_task : io::task<T>
{
    using base = io::task<T>;
    using base::base;

    template <typename... Args>
    void with_timeout(Args&&...) && = delete;

    template <typename... Args>
    void with_deadline(Args&&...) && = delete;

    template <typename... Args>
    void uncancellable(Args&&...) && = delete;
};

/*
For a wrapper over an API without cancellation; an io::task awaits it only through io::uncancellable()

    range::Response r = co_await io::uncancellable(conn.Range(std::move(req)));
*/
template <typename T>
using uncancellable_task = dd::task<T, rethrow_context>;

struct bg_task_promise;

struct bg_task
{
    using promise_type = bg_task_promise;
};

struct bg_task_promise
{
    static constexpr std::suspend_never initial_suspend() noexcept
    {
        return {};
    }

    static constexpr std::suspend_never final_suspend() noexcept
    {
        return {};
    }

    bg_task get_return_object() noexcept
    {
        return bg_task {};
    }

    static constexpr void return_void() noexcept
    {
    }

    [[noreturn]] static void unhandled_exception()
    {
        throw;
    }
};

struct cancellable_bg_task_promise;

// An io::bg_task that ends quietly on io::cancelled
struct cancellable_bg_task
{
    using promise_type = cancellable_bg_task_promise;
};

struct cancellable_bg_task_promise
{
    static constexpr std::suspend_never initial_suspend() noexcept
    {
        return {};
    }

    static constexpr std::suspend_never final_suspend() noexcept
    {
        return {};
    }

    cancellable_bg_task get_return_object() noexcept
    {
        return cancellable_bg_task {};
    }

    static constexpr void return_void() noexcept
    {
    }

    static void unhandled_exception()
    {
        try {
            throw;
        } catch (cancelled&) {
        } catch (...) {
            throw;
        }
    }
};

}

namespace std
{

template <>
struct formatter<nio::io::cancel_reason_e> : formatter<std::string_view>
{
    static auto format(nio::io::cancel_reason_e reason, auto& ctx) -> decltype(ctx.out()) { return std::format_to(ctx.out(), "{}", to_string(reason)); }
};

}

// the bodies of the methods of basic_task that put a cancel_scope on it
#include "nio/io/cancel_scope.hpp"
