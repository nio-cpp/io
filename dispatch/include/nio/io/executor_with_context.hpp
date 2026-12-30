#pragma once

#include <ranges>
#include <span>
#include <utility>

#include "nio/core/memory/shared_function.hpp"
#include "nio/io/executor.hpp"
#include "nio/io/task_node.hpp"

namespace nio::io
{

template <typename Context>
struct jumper_with_context
{
    // waits for nothing but the executor
    using io_cancellable = void;

    jumper_with_context(executor& e, Context& context)
        : e(e)
        , context(context)
    {
    }

    bool await_ready() const noexcept
    {
        return false;
    }

    void await_suspend(std::coroutine_handle<> waiter) noexcept
    {
        node = io::task_node {
            .task = waiter
        };
        e.attach(&node);
    }

    [[nodiscard]] Context* await_resume()
    {
        return node.status == errc::ok ? &context : nullptr;
    }

private:
    executor& e;
    io::task_node node;
    Context& context;
};

namespace details
{
    // A base before the executor: destroyed after it, so the tasks its stop resumes still find the context
    template <typename Context>
    struct context_holder
    {
        template <typename... Args>
        explicit context_holder(std::in_place_t, Args&&... args)
            : context(std::forward<Args>(args)...)
        {
        }

        Context context;
    };
}

/*
An executor with a Context that its tasks use without locks: jump_to() moves the task onto the executor and gives the
context, nullptr if the executor stops
*/
template <typename Context>
struct executor_with_context : private details::context_holder<Context>, executor
{
    using context_type = Context;

    template <typename... Args>
    executor_with_context(Args&&... args)
        : details::context_holder<Context>(std::in_place, std::forward<Args>(args)...)
    {
    }

    jumper_with_context<Context> jump_to()
    {
        return jumper_with_context<Context> { *this, context };
    }

    Context& get_context() noexcept
    {
        return context;
    }

    const Context& get_context() const noexcept
    {
        return context;
    }

private:
    using details::context_holder<Context>::context;
};

template <typename Rng>
concept range_executors_with_context = std::ranges::range<Rng> && requires {
    typename std::ranges::range_value_t<Rng>::context_type;
};

template <typename Rng>
using range_executors_context_t = std::ranges::range_value_t<Rng>::context_type;

template <typename F, typename Context>
concept executor_context_visitor = std::invocable<F, Context&> || std::invocable<F, Context*>;

template <typename F, typename R>
concept range_executor_context_visitor = executor_context_visitor<F, range_executors_context_t<R>>;

/*
Runs `f` on the thread of each executor; `f(Context*)` gets nullptr if the executor stops, `f(Context&)` is not called then.
NOTE: returns before `f` runs
*/
template <range_executors_with_context R, range_executor_context_visitor<R> F>
void on_all_contexts(R&& r, F f)
{
    core::shared_function<F> sf(std::move(f));
    using Context = range_executors_context_t<R>;

    auto task = [](executor_with_context<Context>& e, core::shared_function<F> cb) -> io::task<void> {
        Context* c = co_await e.jump_to();
        if constexpr (std::invocable<F, Context&>) {
            if (c) {
                cb(*c);
            }
        } else {
            cb(c);
        }
    };
    for (auto& executor : r) {
        task(executor, sf).start_and_detach();
    }
}

template <typename Context, executor_context_visitor<Context> F>
void on_context(executor_with_context<Context>& e, F f)
{
    on_all_contexts(std::span(&e, 1), std::move(f));
}

}
