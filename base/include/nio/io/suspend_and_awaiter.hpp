#pragma once

#include <coroutine>
#include <type_traits>
#include <utility>

#include "nio/io/task_node.hpp"

namespace nio::io
{

/*
The waker hands the result over in `node`; one node in the frame does for all the waits of a coroutine.
NOTE: arm an io::scope_timer for the wait yourself

    io::task_node waiter;
    ec = co_await io::suspend_and_awaiter(waiter, [&] { op->waiter_ = &waiter; });
*/
template <typename AfterSuspend>
    requires std::is_invocable_r_v<void, AfterSuspend>
struct suspend_and_awaiter
{
    using io_cancellable = void;

    suspend_and_awaiter(io::task_node& node, AfterSuspend after_suspend)
        : node_(node)
        , after_suspend_(std::move(after_suspend))
    {
    }

    static bool await_ready() noexcept
    {
        return false;
    }

    // the status of the previous wait is not handed over: a waker may leave it as it is
    void await_suspend(std::coroutine_handle<> waiter)
    {
        node_.task = waiter;
        node_.status = io::errc::ok;
        after_suspend_();
    }

    io::errc await_resume() const noexcept
    {
        return node_.status;
    }

private:
    io::task_node& node_;
    AfterSuspend after_suspend_;
};

}
