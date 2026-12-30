#include <nio/core/ip/ipv6.hpp>
#include <nio/io/acceptor.hpp>
#include <nio/io/socket.hpp>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "test_io.hpp"
#include "utils.hpp"

namespace core = nio::core;

TEST_F(Io, AcceptIntoSocketTcp6)
{
    result<std::uint16_t> port;
    result<io::errc> accept_ec;
    result<io::errc> connect_ec;
    result<std::string> received;

    [](io::executor& e,
        result<std::uint16_t>& port,
        result<io::errc>& accept_ec,
        result<std::string>& received) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::tcp6, core::ipv6("::1"), 0);
        port.set(acceptor.local_port());

        io::socket client;
        io::errc ec = io::errc::ok;
        co_await acceptor.accept(client, ec);
        accept_ec.set(ec);
        if (ec != io::errc::ok)
            co_return;

        std::array<std::byte, 64> buf {};
        std::size_t n = 0;
        co_await client.async_read_some(buf, n, ec);
        if (ec != io::errc::ok)
            co_return;
        received.set(bytes_to_string(std::span(buf.data(), n)));
    }(e, port, accept_ec, received);

    [](io::executor& e, std::uint16_t port, result<io::errc>& connect_ec) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::errc ec = io::errc::ok;
        auto client = co_await io::socket::async_connect(io::tcp6,
            e, core::ipv6("::1"), port, ec);
        connect_ec.set(ec);
        if (ec != io::errc::ok)
            co_return;

        auto data = string_to_bytes("hello");
        std::size_t written = 0;
        co_await client.async_write(data, written, ec);
    }(e, port.get(), connect_ec);

    ASSERT_EQ(accept_ec.get(), io::errc::ok);
    ASSERT_EQ(connect_ec.get(), io::errc::ok);
    ASSERT_EQ(received.get(), "hello");
}

TEST_F(Io, AcceptorTcp6WildcardDoesNotShadowTcpOnSamePort)
{
    result<bool> tcp4_bind_succeeded;

    [](io::executor& e, result<bool>& tcp4_bind_succeeded) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::acceptor tcp6_acceptor(e, io::tcp6, core::ipv6("::"), 0);
        try {
            io::acceptor tcp4_acceptor(e, io::tcp, "0.0.0.0", tcp6_acceptor.local_port());
            tcp4_bind_succeeded.set(true);
        } catch (const std::exception&) {
            tcp4_bind_succeeded.set(false);
        }
    }(e, tcp4_bind_succeeded);

    EXPECT_TRUE(tcp4_bind_succeeded.get());
}
