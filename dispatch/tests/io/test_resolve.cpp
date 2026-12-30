#include <expected>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "nio/io/blocking_pool.hpp"
#include "nio/io/resolve.hpp"
#include "test_io.hpp"

namespace core = nio::core;

namespace
{

using ips_t = std::expected<std::vector<core::ipv4>, io::errc>;

ips_t resolve(io::executor& e, io::blocking_pool& pool, std::string host)
{
    result<ips_t> got;
    [](io::executor& e, io::blocking_pool& pool, std::string host, result<ips_t>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        got.set(co_await io::resolve_ipv4(e, pool, std::move(host)));
    }(e, pool, std::move(host), got);
    return got.get();
}

}

TEST_F(Io, ResolveIpv4GivesTheAddressOfItsText)
{
    io::blocking_pool pool;
    EXPECT_EQ(resolve(e, pool, "10.1.2.3"), (ips_t { std::vector { core::ipv4("10.1.2.3") } }));
}

// A name from /etc/hosts, given there more than once
TEST_F(Io, ResolveIpv4GivesTheAddressesOfAName)
{
    io::blocking_pool pool;
    EXPECT_EQ(resolve(e, pool, "localhost"), (ips_t { std::vector { core::ipv4("127.0.0.1") } }));
}

#ifndef _WIN32
// Windows gives the addresses of the machine for an empty name
TEST_F(Io, ResolveIpv4GivesNoneForNoName)
{
    io::blocking_pool pool;
    EXPECT_EQ(resolve(e, pool, ""), (ips_t {}));
}
#endif
