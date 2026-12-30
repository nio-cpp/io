#pragma once

#include <boost/intrusive/slist.hpp>
#include <boost/intrusive/trivial_value_traits.hpp>

#include "nio/io/task_node.hpp"

namespace nio::io
{

namespace details
{
    // boost::intrusive over task_node::next itself
    struct task_node_traits
    {
        using node = task_node;
        using node_ptr = task_node*;
        using const_node_ptr = const task_node*;

        static node_ptr get_next(const_node_ptr n) noexcept { return n->next; }
        static void set_next(node_ptr n, node_ptr next) noexcept { n->next = next; }
    };
}

// Never owns the nodes; a popped node keeps its `next`
using task_list = boost::intrusive::slist<task_node,
    boost::intrusive::value_traits<boost::intrusive::trivial_value_traits<details::task_node_traits, boost::intrusive::normal_link>>,
    boost::intrusive::linear<true>,
    boost::intrusive::cache_last<true>,
    boost::intrusive::constant_time_size<false>>;

}
