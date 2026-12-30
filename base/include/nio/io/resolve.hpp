#pragma once

#include <expected>
#include <string>
#include <utility>
#include <vector>

#include "nio/core/ip/ipv4.hpp"
#include "nio/core/string/zstring_view.hpp"
#include "nio/io/blocking_pool.hpp"
#include "nio/io/concepts.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/tasks.hpp"

namespace nio::io
{

namespace blocking
{
    std::expected<std::vector<core::ipv4>, io::errc> resolve_ipv4(core::zstring_view host);
}

/*
Unique IPv4 addresses of a name or a textual address, empty if it has none.
NOTE: a cancelled call keeps a thread of `pool` until getaddrinfo() returns
*/
template <io::executor_like Executor>
io::task<std::expected<std::vector<core::ipv4>, io::errc>> resolve_ipv4(Executor& e, io::blocking_pool& pool, std::string host)
{
    return pool.run(e, [host = std::move(host)] {
        return io::blocking::resolve_ipv4(host);
    });
}

}
