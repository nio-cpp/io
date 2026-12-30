#include "nio/io/timer_queue.hpp"

#include <utility>

#include "nio/core/invariant.hpp"
#include "nio/core/scope_exit.hpp"

namespace nio::io
{

bool timer_queue::by_deadline::operator()(const timer_node& l, const timer_node& r) const noexcept
{
    return l.deadline < r.deadline;
}

void timer_queue::add(timer_node& node, deadline_t deadline, timer_node::on_fired_fn on_fired)
{
    NIO_INVARIANT(!node.is_linked());
    node.deadline = deadline;
    node.on_fired = std::move(on_fired);
    if (deadline.is_never()) {
        never_timers_.push_back(node);
    } else {
        timers_.insert(node);
    }
}

bool timer_queue::cancel(timer_node& node)
{
    if (!node.is_linked())
        return false;
    if (!firing_ && node.hook.is_linked()) {
        // the container knows the root, unlink() would climb to it
        timers_.erase(timers_.iterator_to(node));
    } else {
        node.unlink();
    }
    node.on_fired = nullptr;
    return true;
}

bool timer_queue::empty() const noexcept
{
    return timers_.empty() && never_timers_.empty();
}

deadline_t timer_queue::min_deadline() const
{
    if (timers_.empty())
        return deadline_t::never;
    return timers_.begin()->deadline;
}

void timer_queue::run_expired()
{
    while (!timers_.empty() && timers_.begin()->deadline.is_expired()) {
        timer_node& node = *timers_.begin();
        auto on_fired = std::exchange(node.on_fired, nullptr);
        timers_.erase(timers_.begin());
        on_fired(timer_fired_e::deadline);
    }
}

void timer_queue::fire_stopping()
{
    // a callback may cancel or destroy another node of these: it unlinks itself from here
    const bool was_firing = std::exchange(firing_, true);
    NIO_ON_SCOPE_EXIT
    {
        firing_ = was_firing;
    };
    timers_t now;
    now.swap(timers_);
    never_timers_t never_now;
    never_now.swap(never_timers_);
    auto fire_all = [](auto& timers) {
        while (!timers.empty()) {
            timer_node& node = *timers.begin();
            auto on_fired = std::exchange(node.on_fired, nullptr);
            timers.erase(timers.begin());
            on_fired(timer_fired_e::stopping_executor);
        }
    };
    fire_all(now);
    fire_all(never_now);
}

void timer_queue::clear()
{
    auto unlink_all = [](auto& timers) {
        while (!timers.empty()) {
            timer_node& node = *timers.begin();
            // destroyed once unlinked: what it captures may touch the queue
            auto on_fired = std::exchange(node.on_fired, nullptr);
            timers.erase(timers.begin());
        }
    };
    unlink_all(timers_);
    unlink_all(never_timers_);
}

}
