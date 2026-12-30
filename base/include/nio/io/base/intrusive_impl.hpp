#pragma once

#include "nio/core/memory/intrusive_ref_counter.hpp"

namespace nio::io
{

/*
The impl behind an IO handle: each pending operation holds a reference, so the impl outlives the handle until its
operations end.
*/
template <typename Derived>
struct intrusive_impl : core::intrusive_ref_counter<Derived>
{
    intrusive_impl()
    {
        static_assert(requires(Derived& d) { d.close_impl(); }, "Derived must provide close_impl()");
    }

    // A woken waiter may drop the last reference
    // NOTE: Derived::close_impl() takes no keepalive, so that the destructor of Derived may call it with no references left
    void close()
    {
        auto _ = this->intrusive_from_this();
        static_cast<Derived&>(*this).close_impl();
    }

protected:
    ~intrusive_impl() = default;
};

}
