
#include <nio/io/cancel_scope.hpp>
#include <nio/io/socket.hpp>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "nio/core/scope_exit.hpp"
#include "test_io.hpp"
#include "utils.hpp"
#include "utils_win.hpp"

TEST_F(Io, SocketBasicReadWrite)
{
    auto [fd1, fd2] = create_socket_pair();

    result<void> read_ok;
    result<void> write_ok;
    result<void> client_write_ok;
    result<void> client_read_ok;

    [](io::executor& e,
        nio::os::win::scoped_socket fd,
        result<void>& read_ok,
        result<void>& write_ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        std::array<std::byte, 64> buffer {};
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_read_some(buffer, read, ec);
        if (ec != io::errc::ok || read == 0)
            co_return;

        std::string received = bytes_to_string(std::span(buffer.data(), read));
        if (received != "Hello from client")
            co_return;
        read_ok.set();

        auto response = string_to_bytes("Hello from server");
        std::size_t written = 0;
        co_await sock.async_write(response, written, ec);
        if (ec != io::errc::ok || written != response.size())
            co_return;
        write_ok.set();
    }(e, std::move(fd1), read_ok, write_ok);

    jthread client_thread([server_fd = std::move(fd2), &client_write_ok, &client_read_ok]() mutable {
        std::string data = "Hello from client";
        int sent = ::send(server_fd.get(), data.data(), data.size(), 0);
        if (sent != static_cast<int>(data.size()))
            return;
        client_write_ok.set();

        std::array<char, 64> response {};
        int received = ::recv(server_fd.get(), response.data(), response.size(), 0);
        if (received <= 0)
            return;

        std::string response_str(response.data(), received);
        if (response_str == "Hello from server")
            client_read_ok.set();
    });

    read_ok.get();
    write_ok.get();
    client_write_ok.get();
    client_read_ok.get();
}

TEST_F(Io, SocketMove)
{
    auto [fd1, fd2] = create_socket_pair();

    result<void> move_ok;
    result<void> read_ok;
    result<void> client_write_ok;

    [](io::executor& e,
        nio::os::win::scoped_socket fd,
        result<void>& move_ok,
        result<void>& read_ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock1(e, std::move(fd));
        io::socket sock2 = std::move(sock1);

        if (!sock1.closed() || sock2.closed())
            co_return;
        move_ok.set();

        std::array<std::byte, 64> buffer {};
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        co_await sock2.async_read_some(buffer, read, ec);
        if (ec != io::errc::ok || read == 0)
            co_return;
        read_ok.set();
    }(e, std::move(fd1), move_ok, read_ok);

    jthread client_thread([fd = std::move(fd2), &client_write_ok]() mutable {
        std::array<std::byte, 64> data;
        std::fill(data.begin(), data.end(), std::byte { 0xAA });
        int sent = ::send(fd.get(), (const char*) data.data(), data.size(), 0);
        if (sent != static_cast<int>(data.size()))
            return;
        client_write_ok.set();
    });

    move_ok.get();
    read_ok.get();
    client_write_ok.get();
}

TEST_F(Io, SocketCloseWhileReading)
{
    auto [fd1, fd2] = create_socket_pair();

    result<void> read_started;
    result<void> read_finished;

    [](io::executor& e,
        nio::os::win::scoped_socket fd,
        result<void>& read_started,
        result<void>& read_finished) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        read_started.set();
        std::array<std::byte, 64> buffer {};
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_read_some(buffer, read, ec);

        if (ec != io::errc::ok || read == 0) {
            read_finished.set();
        }
    }(e, std::move(fd1), read_started, read_finished);

    jthread client_thread([fd = std::move(fd2), &read_started]() mutable {
        read_started.get();
        fd.reset();
    });

    read_finished.get();
}

TEST_F(Io, SocketOperationOnClosedSocket)
{
    auto [fd1, fd2] = create_socket_pair();

    result<void> close_ok;
    result<void> read_error_ok;
    result<void> write_error_ok;

    [](io::executor& e,
        nio::os::win::scoped_socket fd,
        result<void>& close_ok,
        result<void>& read_error_ok,
        result<void>& write_error_ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));
        sock.close();

        if (!sock.closed())
            co_return;
        close_ok.set();

        std::array<std::byte, 64> buffer {};
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_read_some(buffer, read, ec);
        if (ec != io::errc::ok) {
            read_error_ok.set();
        }

        std::array<std::byte, 64> data;
        std::size_t written = 0;
        ec = io::errc::ok;
        co_await sock.async_write(data, written, ec);
        if (ec != io::errc::ok) {
            write_error_ok.set();
        }
    }(e, std::move(fd1), close_ok, read_error_ok, write_error_ok);

    close_ok.get();
    read_error_ok.get();
    write_error_ok.get();
}

TEST_F(Io, SocketConnectionClosed)
{
    auto [fd1, fd2] = create_socket_pair();

    result<io::errc> read_error;

    [](io::executor& e,
        nio::os::win::scoped_socket fd,
        result<io::errc>& read_error) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        std::array<std::byte, 64> buffer {};
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_read_some(buffer, read, ec);

        read_error.set(ec);
    }(e, std::move(fd1), read_error);

    jthread client_thread([fd = std::move(fd2)]() mutable {
        fd.reset();
    });

    ASSERT_EQ(read_error.get(), io::errc::connection_closed);
}

TEST_F(Io, SocketConnectionBroken)
{
    auto [fd1, fd2] = create_socket_pair();

    result<void> peer_closed;
    result<io::errc> write_error;

    [](io::executor& e,
        nio::os::win::scoped_socket fd,
        result<void>& peer_closed,
        result<io::errc>& write_error) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        peer_closed.get();
        (void) co_await e.async_sleep_for(50ms);

        auto data = string_to_bytes("Should fail due to broken connection");
        std::size_t written = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_write(data, written, ec);

        co_await sock.async_write(data, written, ec);

        write_error.set(ec);
    }(e, std::move(fd1), peer_closed, write_error);

    jthread client_thread([fd = std::move(fd2), &peer_closed]() mutable {
        fd.reset();
        peer_closed.set();
    });

    ASSERT_EQ(write_error.get(), io::errc::connection_broken);
}

TEST_F(Io, SocketStoppingExecutor)
{
    io::executor e;
    jthread runner([&]() { e.run(); });

    auto [fd1, fd2] = create_socket_pair();

    result<void> read_started;
    result<io::errc> stopping_error;

    [](io::executor& e,
        nio::os::win::scoped_socket fd,
        result<void>& read_started,
        result<io::errc>& stopping_error) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        std::array<std::byte, 64> buffer {};
        std::size_t read = 0;
        io::errc ec = io::errc::ok;

        [](io::executor& e, result<void>& read_started) -> io::bg_task {
            co_await e.jump_to_return_void();
            read_started.set();
        }(e, read_started);
        co_await sock.async_read_some(buffer, read, ec);

        stopping_error.set(ec);
    }(e, std::move(fd1), read_started, stopping_error);

    jthread stopper([&]() {
        read_started.get();
        e.stop();
    });

    ASSERT_EQ(stopping_error.get(), io::errc::stopping_executor);
}

TEST_F(Io, TcpAsyncConnectSuccess)
{
    nio::os::win::scoped_socket listener(::WSASocketW(AF_INET, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_OVERLAPPED));
    ASSERT_TRUE(listener.has_value());

    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    ASSERT_EQ(::bind(listener.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
    ASSERT_EQ(::listen(listener.get(), 1), 0);

    socklen_t addr_len = sizeof(addr);
    ASSERT_EQ(::getsockname(listener.get(), reinterpret_cast<sockaddr*>(&addr), &addr_len), 0);
    uint16_t port = ntohs(addr.sin_port);

    result<io::errc> connect_result;
    result<void> read_ok;
    result<void> server_ok;

    [](io::executor& e,
        core::ipv4 ip,
        uint16_t port,
        result<io::errc>& connect_result,
        result<void>& read_ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::errc ec {};
        io::socket sock = co_await io::socket::async_connect(io::tcp, e, ip, port, ec);
        connect_result.set(ec);
        if (ec != io::errc::ok) {
            co_return;
        }

        std::array<std::byte, 5> buf {};
        std::size_t read = 0;
        co_await sock.async_read_some(buf, read, ec);
        if (ec == io::errc::ok && read == 5) {
            read_ok.set();
        }
    }(e, core::ipv4 { 127, 0, 0, 1 }, port, connect_result, read_ok);

    jthread server([fd = std::move(listener), &server_ok]() mutable {
        SOCKET conn = ::accept(fd.get(), nullptr, nullptr);
        if (conn == INVALID_SOCKET)
            return;
        nio::os::win::scoped_socket cfd(conn);
        const char data[] = "hello";
        ::send(cfd.get(), data, 5, 0);
        server_ok.set();
    });

    ASSERT_EQ(connect_result.get(), io::errc::ok);
    read_ok.get();
    server_ok.get();
}

TEST_F(Io, TcpAsyncConnectRefused)
{
    nio::os::win::scoped_socket tmp(::WSASocketW(AF_INET, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_OVERLAPPED));
    ASSERT_TRUE(tmp.has_value());

    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    ASSERT_EQ(::bind(tmp.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);

    socklen_t addr_len = sizeof(addr);
    ASSERT_EQ(::getsockname(tmp.get(), reinterpret_cast<sockaddr*>(&addr), &addr_len), 0);
    uint16_t port = ntohs(addr.sin_port);
    tmp.reset();

    result<io::errc> connect_result;

    [](io::executor& e, core::ipv4 ip, uint16_t port, result<io::errc>& connect_result) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::errc ec {};
        io::socket sock = co_await io::socket::async_connect(io::tcp, e, ip, port, ec);
        connect_result.set(ec);
    }(e, core::ipv4 { 127, 0, 0, 1 }, port, connect_result);

    ASSERT_EQ(connect_result.get(), io::errc::connection_broken);
}

TEST_F(Io, ReadTimeout)
{
    using namespace std::chrono_literals;

    auto [fd1, fd2] = create_socket_pair();

    result<io::errc> read_ec;

    [](io::executor& e,
        nio::os::win::scoped_socket fd,
        result<io::errc>& read_ec) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        std::array<std::byte, 64> buf {};
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_read_some(buf, read, ec).with_timeout(100ms);
        read_ec.set(ec);
    }(e, std::move(fd1), read_ec);

    ASSERT_EQ(read_ec.get(), io::errc::timeout);
}

TEST_F(Io, ReadTimeoutThenSuccess)
{
    using namespace std::chrono_literals;

    auto [fd1, fd2] = create_socket_pair();

    result<io::errc> timeout_ec;
    result<io::errc> read_ec;
    result<void> start_send;

    [](io::executor& e,
        nio::os::win::scoped_socket fd,
        result<io::errc>& timeout_ec,
        result<io::errc>& read_ec,
        result<void>& start_send) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        std::array<std::byte, 64> buf {};
        std::size_t read = 0;
        io::errc ec = io::errc::ok;

        co_await sock.async_read_some(buf, read, ec).with_timeout(100ms);
        timeout_ec.set(ec);
        start_send.set();

        if (ec != io::errc::timeout)
            co_return;

        co_await sock.async_read_some(buf, read, ec);
        read_ec.set(ec);
    }(e, std::move(fd1), timeout_ec, read_ec, start_send);

    jthread sender([fd = std::move(fd2), &start_send]() mutable {
        start_send.get(1s);
        const char data[] = "hello";
        ::send(fd.get(), data, 5, 0);
    });

    ASSERT_EQ(timeout_ec.get(), io::errc::timeout);
    ASSERT_EQ(read_ec.get(), io::errc::ok);
}

TEST_F(Io, WriteTimeout)
{
    using namespace std::chrono_literals;

    auto [fd1, fd2] = create_socket_pair();

    result<io::errc> write_ec;

    [](io::executor& e,
        nio::os::win::scoped_socket fd,
        result<io::errc>& write_ec) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        std::vector<std::byte> big(16 * 1024 * 1024, std::byte { 0xAA });
        std::size_t written = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_write(big, written, ec).with_timeout(100ms);
        write_ec.set(ec);
    }(e, std::move(fd1), write_ec);

    io::errc result_ec = write_ec.get();
    ASSERT_TRUE(result_ec == io::errc::timeout || result_ec == io::errc::ok);
}

TEST_F(Io, ConnectTcpTimeout)
{
    using namespace std::chrono_literals;

    // Bind the port, but don't call listen -- on Windows the SYN will be rejected,
    // so both timeout and connection_broken are possible
    nio::os::win::scoped_socket tmp(::WSASocketW(AF_INET, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_OVERLAPPED));
    ASSERT_TRUE(tmp.has_value());

    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    ASSERT_EQ(::bind(tmp.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);

    socklen_t len = sizeof(addr);
    ASSERT_EQ(::getsockname(tmp.get(), reinterpret_cast<sockaddr*>(&addr), &len), 0);
    uint16_t port = ntohs(addr.sin_port);
    tmp.reset();

    result<io::errc> connect_ec;

    [](io::executor& e, core::ipv4 ip, uint16_t port, result<io::errc>& connect_ec) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::errc ec {};
        io::socket sock = co_await io::socket::async_connect(io::tcp, e, ip, port, ec).with_timeout(200ms);
        connect_ec.set(ec);
    }(e, core::ipv4 { 127, 0, 0, 1 }, port, connect_ec);

    io::errc result = connect_ec.get();
    ASSERT_TRUE(result == io::errc::timeout || result == io::errc::connection_broken);
}
