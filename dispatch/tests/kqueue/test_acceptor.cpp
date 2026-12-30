#include <nio/io/acceptor.hpp>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "test_io.hpp"
#include "utils.hpp"
#include "utils_posix.hpp"

TEST_F(Io, BasicAcceptor)
{
    temp_socket_path path;
    result<void> started;
    result<bool> accepted;
    result<void> connected;

    auto task = [](io::executor& e, result<void>& started, result<bool>& accepted, const std::string& path) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::unix_domain, path);
        started.set();
        os::posix::scoped_fd client;
        io::errc ec = io::errc::ok;
        co_await acceptor.accept(client, ec);
        accepted.set(ec == nio::io::errc::ok);
    };
    task(e, started, accepted, path.str());

    jthread client([&path](result<void>& started, result<void>& connected) {
        started.wait();
        (void) connect_unix_socket(path.str().c_str());
        connected.set();
    },
        std::ref(started), std::ref(connected));

    connected.get();
    ASSERT_TRUE(accepted.get());
}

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

        os::posix::scoped_fd client_fd;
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
