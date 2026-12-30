#pragma once

#include <coroutine>

#include "nio/io/errc.hpp"

namespace nio::io
{

struct task_node
{
    task_node* next = nullptr;
    std::coroutine_handle<> task = nullptr;
    errc status = errc::ok;

    static task_node deadpill()
    {
        return task_node { .next = nullptr, .task = nullptr };
    }

    bool is_deadpill() const noexcept
    {
        return task == nullptr;
    }
};

}
