#pragma once

#include <atomic>
#include <functional>
#include <memory>

#include "nio/core/invariant.hpp"
#include "nio/io/executor_like.hpp"
#include "nio/io/task_node.hpp"

namespace nio::io
{

// Resumes one coroutine from a callback on any thread: set_waiter() before suspending, try_schedule() from the callback
struct shared_waiter
{
    shared_waiter() = default;

    static shared_waiter make()
    {
        shared_waiter res;
        res.waiter = std::make_shared<std::atomic<task_node *>>();
        return res;
    }

    template <io::executor_like Executor>
    bool try_schedule(Executor &e, std::optional<errc> status = std::nullopt)
    {
        task_node *waiter = extract();
        if (waiter) {
            if (status)
                waiter->status = status.value();
            e.attach(waiter);
        }
        return waiter != nullptr;
    }

    void set_waiter(task_node *node)
    {
        NIO_INVARIANT(node && node->task);
        [[maybe_unused]] task_node *old_waiter = waiter->exchange(node);
        NIO_INVARIANT_MSG("io::shared_waiter has one waiter at a time", !old_waiter);
    }
    task_node *extract()
    {
        return waiter ? waiter->exchange(nullptr) : nullptr;
    }

    bool has_value() const noexcept
    {
        return (bool) waiter;
    }

    friend std::hash<shared_waiter>;

    bool operator==(const shared_waiter &) const noexcept = default;

private:
    std::shared_ptr<std::atomic<task_node *>> waiter;
};

}

namespace std
{
template <>
struct hash<nio::io::shared_waiter>
{
    std::size_t operator()(const nio::io::shared_waiter &waiter) const
    {
        return hash<std::shared_ptr<std::atomic<nio::io::task_node *>>> {}(waiter.waiter);
    }
};

}
