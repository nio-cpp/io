#pragma once

#include <chrono>
#include <concepts>
#include <functional>
#include <optional>

#include "nio/io/task_node.hpp"
#include "nio/io/timeout.hpp"
#include "nio/io/timer_queue.hpp"

namespace nio::io
{

template <typename E>
concept executor_like = !std::movable<E> && requires(E& e, io::task_node* node, io::timer_node& timer_node, io::timer_node::on_fired_fn on_fired, io::deadline_t deadline, std::optional<std::chrono::nanoseconds> timeout) {
    // thread-safe
    { e.attach(node) } noexcept;
    // thread-safe
    { e.push_list(node, node) };
    { e.timer_add(timer_node, deadline, on_fired) };
    { e.timer_cancel(timer_node) } -> std::same_as<bool>;
    // thread-safe
    { e.stop() };
    { e.run() };
    { e.iterate(timeout) } -> std::same_as<bool>;
};

}
