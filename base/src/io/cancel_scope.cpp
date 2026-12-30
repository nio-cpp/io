#include "nio/io/cancel_scope.hpp"

#include <algorithm>
#include <chrono>

namespace nio::io
{

cancel_scope::~cancel_scope()
{
    NIO_INVARIANT_MSG("cancel_scope is left before it is destroyed", !task_current_scope_);
}

void cancel_scope::reset_cancelled() noexcept
{
    NIO_INVARIANT_MSG("cancel_scope is reset with nothing under it", !task_current_scope_ && nodes_.empty());
    cancelled_ = false;
}

void cancel_scope::nest_in(io::cancel_scope& parent) noexcept
{
    NIO_INVARIANT_MSG("cancel_scope is nested once, before anybody is under it", !task_current_scope_ && !parent_);
    parent_ = &parent;
    parent.add_node(node_in_parent_);
}

void cancel_scope::enter(io::cancel_scope*& current) noexcept
{
    NIO_INVARIANT_MSG("cancel_scope is entered by one task at a time", !task_current_scope_);
    parent_ = current;
    if (parent_) {
        parent_->add_node(node_in_parent_);
    }
    task_current_scope_ = &current;
    current = this;
}

void cancel_scope::leave() noexcept
{
    NIO_INVARIANT_MSG("cancel_scope is left in the reverse order of entering", *task_current_scope_ == this);
    *task_current_scope_ = parent_;
    node_in_parent_.unlink();
    parent_ = nullptr;
    task_current_scope_ = nullptr;
}

io::deadline_t cancel_scope::ends_at() const noexcept
{
    io::deadline_t nearest;
    for (const cancel_scope* s = this; s; s = s->parent_) {
        if (s->cancelled_) {
            return io::deadline_t::expired;
        }
        nearest = std::min(nearest, s->deadline_);
    }
    return nearest;
}

bool cancel_scope::expired() const noexcept
{
    return deadline_.is_expired();
}

bool cancel_scope::cancelled() const noexcept
{
    return cancelled_;
}

void cancel_scope::set_expires_after(io::timeout_t timeout)
{
    set_expires_at(timeout.to_deadline());
}

void cancel_scope::set_expires_at(io::deadline_t deadline)
{
    deadline_ = deadline;
    rearm_all();
}

void cancel_scope::cancel()
{
    cancelled_ = true;
    rearm_all();
}

io::cancel_reason_e cancel_scope::reason() const noexcept
{
    for (const cancel_scope* s = this; s; s = s->parent_) {
        if (s->cancelled_) {
            return io::cancel_reason_e::manual;
        }
    }
    return io::cancel_reason_e::timeout;
}

void cancel_scope::add_node(details::scope_node& w) noexcept
{
    NIO_INVARIANT(!w.is_linked());
    nodes_.push_back(w);
}

// a timer moved into the past fires from the executor, so nobody is woken while the list is walked
void cancel_scope::rearm_all()
{
    for (details::scope_node& w : nodes_) {
        w.on_deadline_changed(w);
    }
}

namespace details
{

    no_scope::~no_scope()
    {
        NIO_INVARIANT_MSG("no_scope is left before it is destroyed", !task_current_scope);
    }

    void no_scope::enter(io::cancel_scope*& current) noexcept
    {
        NIO_INVARIANT_MSG("no_scope is entered by one task at a time", !task_current_scope);
        outer = current;
        task_current_scope = &current;
        current = nullptr;
    }

    void no_scope::leave() noexcept
    {
        NIO_INVARIANT_MSG("cancel_scope is left in the reverse order of entering", !*task_current_scope);
        *task_current_scope = outer;
        outer = nullptr;
        task_current_scope = nullptr;
    }

}

}
