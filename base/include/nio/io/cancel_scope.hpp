#pragma once

#include <coroutine>
#include <functional>
#include <utility>

#include <boost/intrusive/list.hpp>

#include "nio/core/invariant.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/executor_like.hpp"
#include "nio/io/tasks.hpp"
#include "nio/io/timeout.hpp"
#include "nio/io/timer_queue.hpp"

namespace nio::io
{

namespace details
{

    using scope_hook_t = boost::intrusive::list_base_hook<boost::intrusive::link_mode<boost::intrusive::auto_unlink>>;

    // A wait or a nested scope, re-armed when the deadline of the scope changes
    struct scope_node : scope_hook_t
    {
        using on_deadline_changed_fn = void (*)(scope_node&);

        explicit scope_node(on_deadline_changed_fn on_deadline_changed) noexcept
            : on_deadline_changed(on_deadline_changed)
        {
        }

        scope_node(scope_node&&) = delete;
        scope_node& operator=(scope_node&&) = delete;

        on_deadline_changed_fn on_deadline_changed;
    };

    template <typename Scope>
    struct scope_enter_awaiter;

    template <typename Scope>
    struct [[nodiscard("the scope is left at once")]] scope_holder
    {
        explicit scope_holder(Scope& scope) noexcept
            : scope(scope)
        {
        }

        scope_holder(scope_holder&&) = delete;
        scope_holder& operator=(scope_holder&&) = delete;

        ~scope_holder() { scope.leave(); }

        Scope& scope;
    };

}

/*
A time limit on the waits of an io::task and of the tasks it awaits; scopes nest, the nearest deadline wins.

    io::cancel_scope idle(30s);
    auto entered = co_await idle.enter();
    for (;;) {
        co_await socket.async_read_some(buffer, n, ec);
        if (ec == io::errc::timeout && idle.expired())
            break; // silent for 30s
        idle.set_expires_after(30s);
    }
*/
struct cancel_scope
{
    explicit cancel_scope(io::timeout_t timeout = {})
        : deadline_(timeout.to_deadline())
    {
    }

    explicit cancel_scope(io::deadline_t deadline) noexcept
        : deadline_(deadline)
    {
    }

    cancel_scope(cancel_scope&&) = delete;
    cancel_scope& operator=(cancel_scope&&) = delete;

    // Precondition: the holder of enter() is destroyed
    ~cancel_scope();

    // NOTE: one task at a time
    [[nodiscard]] details::scope_enter_awaiter<cancel_scope> enter() noexcept;

    // Precondition: nothing is under it
    void reset_cancelled() noexcept;

    // Precondition: once, before anybody is under it
    void nest_in(io::cancel_scope& parent) noexcept;

    io::deadline_t ends_at() const noexcept;

    // its own, not a parent's
    bool expired() const noexcept;
    bool cancelled() const noexcept;

    void set_expires_after(io::timeout_t timeout);
    void set_expires_at(io::deadline_t deadline);

    void cancel();

    io::cancel_reason_e reason() const noexcept;

    void add_node(details::scope_node& w) noexcept;

private:
    template <typename>
    friend struct details::scope_enter_awaiter;
    template <typename>
    friend struct details::scope_holder;

    // re-arms the waits under this scope when the deadline of the parent changes
    struct parent_link : details::scope_node
    {
        explicit parent_link(cancel_scope& self) noexcept
            : scope_node(&on_deadline_changed)
            , self(self)
        {
        }

        static void on_deadline_changed(details::scope_node& w)
        {
            static_cast<parent_link&>(w).self.rearm_all();
        }

        cancel_scope& self;
    };

    void enter(io::cancel_scope*& current) noexcept;
    void leave() noexcept;
    void rearm_all();

    io::deadline_t deadline_;
    bool cancelled_ = false;
    cancel_scope* parent_ = nullptr;
    // nullptr while nobody is under it
    cancel_scope** task_current_scope_ = nullptr;
    parent_link node_in_parent_ { *this };
    // the waits and the nested scopes
    boost::intrusive::list<details::scope_node, boost::intrusive::base_hook<details::scope_hook_t>, boost::intrusive::constant_time_size<false>> nodes_;
};

namespace details
{
    template <typename Scope>
    struct [[nodiscard("co_await this!")]] scope_enter_awaiter
    {
        using io_cancellable = void;

        Scope& scope;

        static bool await_ready() noexcept
        {
            return false;
        }

        template <typename P>
        bool await_suspend(std::coroutine_handle<P> h) noexcept
        {
            static_assert(requires { { h.promise().ctx.current_scope } -> std::same_as<io::cancel_scope*&>; }, "only an io::task enters a cancel_scope");
            scope.enter(h.promise().ctx.current_scope);
            return false;
        }

        scope_holder<Scope> await_resume() const noexcept
        {
            return scope_holder<Scope>(scope);
        }
    };

    // cancel_scope::enter() to no scope: the scopes entered under it nest in none
    struct no_scope
    {
        no_scope() = default;

        no_scope(no_scope&&) = delete;
        no_scope& operator=(no_scope&&) = delete;

        ~no_scope();

        [[nodiscard]] scope_enter_awaiter<no_scope> enter() noexcept
        {
            return { *this };
        }

        void enter(io::cancel_scope*& current) noexcept;
        void leave() noexcept;

        io::cancel_scope* outer = nullptr;
        // nullptr while nobody is under it
        io::cancel_scope** task_current_scope = nullptr;
    };

    // NOTE: unevaluated only
    template <typename A>
    decltype(auto) awaiter_of(A&& a)
    {
        if constexpr (requires { std::forward<A>(a).operator co_await(); }) {
            return std::forward<A>(a).operator co_await();
        } else if constexpr (requires { operator co_await(std::forward<A>(a)); }) {
            return operator co_await(std::forward<A>(a));
        } else {
            return std::forward<A>(a);
        }
    }

    // What co_await of an rvalue A gives: await_resume() is called on the awaiter as an lvalue
    template <typename A>
    using await_result_t = decltype(std::declval<std::remove_reference_t<decltype(io::details::awaiter_of(std::declval<A>()))>&>().await_resume());

    // T&& from await_resume() becomes T, because the awaiter dies with the wrapping task
    template <typename A>
    using wrapped_result_t = std::conditional_t<std::is_rvalue_reference_v<io::details::await_result_t<A>>, std::remove_cvref_t<io::details::await_result_t<A>>, std::remove_cv_t<io::details::await_result_t<A>>>;
}

inline details::scope_enter_awaiter<cancel_scope> cancel_scope::enter() noexcept
{
    return { *this };
}

/*
Ends one wait when the scope of the waiting coroutine ends or the executor stops

    scope_timer_.arm(e_, io::details::scope_of(waiter), [this](io::cancel_reason_e reason) {
        if (!queue_.remove(wait_))
            return; // woken already
        resume(io::to_errc(reason));
    });
*/
template <io::executor_like Executor>
struct scope_timer : details::scope_node
{
    scope_timer() noexcept
        : scope_node(&on_deadline_changed)
    {
    }

    // Precondition: `other` is not armed
    scope_timer(scope_timer&& other) noexcept
        : scope_node(&on_deadline_changed)
    {
        NIO_INVARIANT(!other.armed());
    }

    scope_timer& operator=(scope_timer&&) = delete;

    ~scope_timer()
    {
        disarm();
    }

    // NOTE: arm before each wait, because an end or the stop disarms it
    void arm(Executor& e, io::cancel_scope* scope, std::function<void(io::cancel_reason_e)> on_end)
    {
        NIO_INVARIANT_MSG("scope_timer is armed again before disarm()", !armed());
        e_ = &e;
        on_end_ = std::move(on_end);
        scope_ = scope;
        if (scope) {
            scope->add_node(*this);
        }
        add_timer();
    }

    void disarm()
    {
        if (timer_.is_linked()) {
            e_->timer_cancel(timer_);
        }
        if (details::scope_hook_t::is_linked()) {
            details::scope_hook_t::unlink();
        }
        scope_ = nullptr;
    }

private:
    bool armed() const noexcept
    {
        return timer_.is_linked();
    }

    static void on_deadline_changed(details::scope_node& w)
    {
        scope_timer& self = static_cast<scope_timer&>(w);
        (void) self.e_->timer_cancel(self.timer_);
        self.add_timer();
    }

    void add_timer()
    {
        const io::deadline_t deadline = scope_ ? scope_->ends_at() : io::deadline_t::never;
        e_->timer_add(timer_, deadline, [this](io::timer_fired_e fired) {
            const bool stopping = fired == io::timer_fired_e::stopping_executor;
            const io::cancel_reason_e reason = stopping ? io::cancel_reason_e::stopping_executor : scope_->reason();
            auto on_end = std::move(on_end_);
            disarm();
            // the woken one may destroy *this
            on_end(reason);
        });
    }

    Executor* e_ = nullptr;
    io::cancel_scope* scope_ = nullptr;
    std::function<void(io::cancel_reason_e)> on_end_;
    io::timer_node timer_;
};

// For an awaiter; an io::task has .with_timeout() and .with_deadline()
template <io::cancellable A>
io::task<io::details::wrapped_result_t<A>> with_deadline(io::deadline_t deadline, A awaitable)
{
    io::cancel_scope scope(deadline);
    auto entered = co_await scope.enter();
    co_return co_await std::move(awaitable);
}

template <io::cancellable A>
io::task<io::details::wrapped_result_t<A>> with_timeout(io::timeout_t timeout, A awaitable)
{
    io::cancel_scope scope(timeout);
    auto entered = co_await scope.enter();
    co_return co_await std::move(awaitable);
}

/*
Awaits `awaitable` under no scope: what is not io::cancellable, and what must finish after the scope has ended

    int v = co_await io::uncancellable(queue.await_back());
    co_await send_close_frame(socket).uncancellable();
*/
template <typename A>
io::unscoped_task<io::details::wrapped_result_t<A>> uncancellable(A awaitable)
{
    io::details::no_scope none;
    auto entered = co_await none.enter();
    co_return co_await io::details::unchecked<A> { std::move(awaitable) };
}

template <typename T, io::details::task_context_like Ctx>
io::task<T> basic_task<T, Ctx>::with_timeout(io::timeout_t timeout) &&
{
    return io::with_timeout(timeout, std::move(*this));
}

template <typename T, io::details::task_context_like Ctx>
io::task<T> basic_task<T, Ctx>::with_deadline(io::deadline_t deadline) &&
{
    return io::with_deadline(deadline, std::move(*this));
}

template <typename T, io::details::task_context_like Ctx>
io::unscoped_task<T> basic_task<T, Ctx>::uncancellable() &&
{
    return io::uncancellable(std::move(*this));
}

}
