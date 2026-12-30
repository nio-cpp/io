#include <nio/io/acceptor.hpp>
#include <nio/io/cancel_scope.hpp>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "nio/core/scope_exit.hpp"
#include "test_io.hpp"
#include "utils.hpp"
#include "utils_win.hpp"

TEST_F(Io, TcpAcceptorBasic)
{
    result<std::uint16_t> port;
    result<void> accept_ok;
    result<void> client_connected;

    [](io::executor& e,
        result<std::uint16_t>& port,
        result<void>& accept_ok) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);
        port.set(acceptor.local_port());

        nio::os::win::scoped_socket client_fd;
        io::errc ec = io::errc::ok;
        co_await acceptor.accept(client_fd, ec);

        if (ec != io::errc::ok)
            co_return;
        accept_ok.set();
    }(e, port, accept_ok);

    jthread client_thread([&]() {
        auto sock = connect_tcp_socket("127.0.0.1", port.get());
        if (sock.has_value()) {
            client_connected.set();
        }
    });

    accept_ok.get();
    client_connected.get();
}

TEST_F(Io, AcceptorTimeout)
{
    using namespace std::chrono_literals;

    result<io::errc> accept_ec;

    [](io::executor& e, result<io::errc>& accept_ec) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);

        nio::os::win::scoped_socket client_fd;
        io::errc ec = io::errc::ok;
        co_await acceptor.accept(client_fd, ec).with_timeout(100ms);
        accept_ec.set(ec);
    }(e, accept_ec);

    ASSERT_EQ(accept_ec.get(), io::errc::timeout);
}

TEST_F(Io, AcceptorTimeoutThenSuccess)
{
    using namespace std::chrono_literals;

    result<io::errc> timeout_ec;
    result<io::errc> accept_ec;
    result<std::uint16_t> start_connect; // the port

    [](io::executor& e,
        result<io::errc>& timeout_ec,
        result<io::errc>& accept_ec,
        result<std::uint16_t>& start_connect) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);

        nio::os::win::scoped_socket client_fd;
        io::errc ec = io::errc::ok;

        co_await acceptor.accept(client_fd, ec).with_timeout(100ms);
        timeout_ec.set(ec);
        start_connect.set(acceptor.local_port());

        if (ec != io::errc::timeout)
            co_return;

        co_await acceptor.accept(client_fd, ec);
        accept_ec.set(ec);
    }(e, timeout_ec, accept_ec, start_connect);

    jthread client_thread([&start_connect]() {
        auto sock = connect_tcp_socket("127.0.0.1", start_connect.get(1s));
        (void) sock;
    });

    ASSERT_EQ(timeout_ec.get(), io::errc::timeout);
    ASSERT_EQ(accept_ec.get(), io::errc::ok);
}
