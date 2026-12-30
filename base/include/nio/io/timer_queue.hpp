#pragma once

#include <functional>

#include <boost/intrusive/list.hpp>
#include <boost/intrusive/set.hpp>

#include "nio/io/timeout.hpp"

namespace nio::io
{

namespace bi = boost::intrusive;

enum struct timer_fired_e
{
    deadline,
    stopping_executor,
};

// Leaves the queue when destroyed; on_fired is called once, unlinked already
struct timer_node
{
    using on_fired_fn = std::function<void(io::timer_fired_e)>;
    using hook_t = bi::set_member_hook<bi::link_mode<bi::auto_unlink>>;
    // deadline_t::never, which every wait has: in and out in O(1)
    using never_hook_t = bi::list_member_hook<bi::link_mode<bi::auto_unlink>>;

    hook_t hook;
    never_hook_t never_hook;
    deadline_t deadline;
    on_fired_fn on_fired;

    bool is_linked() const noexcept { return hook.is_linked() || never_hook.is_linked(); }

    void unlink() noexcept
    {
        if (hook.is_linked()) {
            hook.unlink();
        } else {
            never_hook.unlink();
        }
    }
};

struct timer_queue
{
    void add(timer_node& node, deadline_t deadline, timer_node::on_fired_fn on_fired);

    // never calls on_fired; may be called from within fire_stopping()
    bool cancel(timer_node& node);

    bool empty() const noexcept;

    deadline_t min_deadline() const;

    void run_expired();

    // Fires every timer linked now with stopping_executor; those added meanwhile are left for the next call
    void fire_stopping();

    // calls no on_fired
    void clear();

private:
    struct by_deadline
    {
        bool operator()(const timer_node& l, const timer_node& r) const noexcept;
    };

    using timers_t = bi::multiset<timer_node, bi::member_hook<timer_node, timer_node::hook_t, &timer_node::hook>, bi::compare<by_deadline>, bi::constant_time_size<false>>;
    using never_timers_t = bi::list<timer_node, bi::member_hook<timer_node, timer_node::never_hook_t, &timer_node::never_hook>, bi::constant_time_size<false>>;

    timers_t timers_;
    never_timers_t never_timers_;
    // fire_stopping() is going through its snapshot: a node may be there instead of here
    bool firing_ = false;
};

}
