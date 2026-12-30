#include <atomic>
#include <cstring>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <nio/core/ip/ipv4.hpp>
#include <nio/io/cancel_scope.hpp>
#include <nio/io/socket.hpp>
#include <nio/linux_lib/basic_socket.hpp>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "nio/core/scope_exit.hpp"
#include "nio/os/posix/poll.hpp"
#include "test_io.hpp"
#include "utils.hpp"
#include "utils_posix.hpp"

TEST_F(Io, SocketBasic)
{
    auto [fd1, fd2] = create_socket_pair();

    result<void> read_ok;
    result<void> write_ok;
    result<void> client_write_ok;
    result<void> client_read_ok;

    [](io::executor& e,
        os::posix::scoped_fd fd,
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

    jthread client_thread([fd = std::move(fd2), &client_write_ok, &client_read_ok]() mutable {
        std::string data = "Hello from client";
        if (!write_all(fd.get(), data))
            return;
        client_write_ok.set();

        std::array<char, 64> response {};
        ssize_t received = ::read(fd.get(), response.data(), response.size());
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
        os::posix::scoped_fd fd,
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
        if (!write_all(fd.get(), data))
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
        os::posix::scoped_fd fd,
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
        os::posix::scoped_fd fd,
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

TEST_F(Io, SocketReleaseFd)
{
    auto [fd1, fd2] = create_socket_pair();

    result<void> read_ok;
    result<void> release_ok;
    result<void> new_socket_ok;
    result<void> write_ok;
    result<void> client_write_ok;
    result<void> client_read_ok;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<void>& read_ok,
        result<void>& release_ok,
        result<void>& new_socket_ok,
        result<void>& write_ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        std::array<std::byte, 64> buffer {};
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_read_some(buffer, read, ec);
        if (ec != io::errc::ok || read == 0)
            co_return;
        read_ok.set();

        os::posix::scoped_fd released = sock.release_fd();
        if (!released.has_value() || !sock.closed())
            co_return;
        release_ok.set();

        io::socket new_sock(e, std::move(released));
        if (new_sock.closed())
            co_return;
        new_socket_ok.set();

        std::array<std::byte, 64> response;
        std::fill(response.begin(), response.end(), std::byte { 0x42 });
        std::size_t written = 0;
        co_await new_sock.async_write(response, written, ec);
        if (ec != io::errc::ok || written != response.size())
            co_return;
        write_ok.set();
    }(e, std::move(fd1), read_ok, release_ok, new_socket_ok, write_ok);

    jthread client_thread([fd = std::move(fd2), &client_write_ok, &client_read_ok]() mutable {
        std::array<std::byte, 64> data;
        std::fill(data.begin(), data.end(), std::byte { 0x13 });
        if (!write_all(fd.get(), data))
            return;
        client_write_ok.set();

        std::array<std::byte, 64> response {};
        ssize_t received = ::read(fd.get(), response.data(), response.size());
        if (received != static_cast<ssize_t>(response.size()))
            return;
        client_read_ok.set();
    });

    read_ok.get();
    release_ok.get();
    new_socket_ok.get();
    write_ok.get();
    client_write_ok.get();
    client_read_ok.get();
}

TEST_F(Io, SocketConnectionClosed)
{
    auto [fd1, fd2] = create_socket_pair();

    result<io::errc> read_error;

    [](io::executor& e,
        os::posix::scoped_fd fd,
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
        os::posix::scoped_fd fd,
        result<void>& peer_closed,
        result<io::errc>& write_error) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        peer_closed.get();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

        auto data = string_to_bytes("Should fail due to broken connection");
        std::size_t written = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_write(data, written, ec);

        write_error.set(ec);
    }(e, std::move(fd1), peer_closed, write_error);

    jthread client_thread([fd = std::move(fd2), &peer_closed]() mutable {
        fd.reset();
        peer_closed.set();
    });

    ASSERT_EQ(write_error.get(), io::errc::connection_broken);
}

TEST_F(Io, SocketWritePartialBeforeConnectionBroken)
{
    auto [fd1, fd2] = create_socket_pair();

    constexpr int small_buf = 4096;
    ASSERT_EQ(::setsockopt(fd1.get(), SOL_SOCKET, SO_SNDBUF, &small_buf, sizeof(small_buf)), 0);
    ASSERT_EQ(::setsockopt(fd2.get(), SOL_SOCKET, SO_RCVBUF, &small_buf, sizeof(small_buf)), 0);

    constexpr std::size_t total_size = 1 * 1024 * 1024;

    result<void> write_started;
    result<io::errc> write_ec;
    result<std::size_t> written_bytes;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<void>& write_started,
        result<io::errc>& write_ec,
        result<std::size_t>& written_bytes) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        std::vector<std::byte> data(total_size);
        std::size_t written = 0;
        io::errc ec = io::errc::ok;
        write_started.set();
        co_await sock.async_write(data, written, ec);

        write_ec.set(ec);
        written_bytes.set(written);
    }(e, std::move(fd1), write_started, write_ec, written_bytes);

    // the peer closes in the middle of the write, with the socket buffer full
    jthread peer([fd = std::move(fd2), &write_started]() mutable {
        write_started.get();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    });

    ASSERT_EQ(write_ec.get(), io::errc::connection_broken);
    std::size_t written = written_bytes.get();
    ASSERT_GT(written, 0u);
    ASSERT_LT(written, total_size);
}

TEST_F(Io, SocketStoppingExecutor)
{
    io::executor e;
    jthread runner([&]() { e.run(); });

    auto [fd1, fd2] = create_socket_pair();

    result<void> read_started;
    result<io::errc> stopping_error;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<void>& read_started,
        result<io::errc>& stopping_error) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        read_started.set();

        std::array<std::byte, 64> buffer {};
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_read_some(buffer, read, ec);

        stopping_error.set(ec);
    }(e, std::move(fd1), read_started, stopping_error);

    jthread stopper([&]() {
        read_started.get();
        std::this_thread::sleep_for(25ms);
        e.stop();
    });

    ASSERT_EQ(stopping_error.get(), io::errc::stopping_executor);
}

TEST_F(Io, SocketWriteStoppingExecutor)
{
    io::executor e;

    result<void> write_started;
    result<io::errc> stopping_error;

    auto [fd1, fd2] = create_socket_pair();

    jthread buffer_filler([&fd1]() {
        std::vector<char> data(1024 * 1024, 'X');
        while (true) {
            ssize_t sent = ::send(fd1.get(), data.data(), data.size(), MSG_DONTWAIT);
            if (sent == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                break;
            }
            if (sent == -1) {
                break;
            }
        }
    });
    buffer_filler.join();

    jthread runner([&]() { e.run(); });

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<void>& write_started,
        result<io::errc>& stopping_error) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        write_started.set();

        std::vector<std::byte> data(1024 * 1024, std::byte { 0xAA });
        std::size_t written = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_write(data, written, ec);

        stopping_error.set(ec);
    }(e, std::move(fd1), write_started, stopping_error);

    jthread stopper([&]() {
        write_started.get();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        e.stop();
    });

    ASSERT_EQ(stopping_error.get(), io::errc::stopping_executor);
}

TEST_F(Io, SocketReadAfterPeerShutdown)
{
    auto [fd1, fd2] = create_socket_pair();

    result<io::errc> read_result;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<io::errc>& read_result) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        std::array<std::byte, 64> buffer {};
        std::size_t read = 0;
        io::errc ec = io::errc::ok;

        co_await sock.async_read_some(buffer, read, ec);

        read_result.set(ec);
    }(e, std::move(fd1), read_result);

    jthread peer([fd = std::move(fd2)]() mutable {
        ::shutdown(fd.get(), SHUT_WR);
    });

    io::errc ec = read_result.get();
    ASSERT_EQ(ec, io::errc::connection_closed);
}

TEST_F(Io, SocketPollHupWithoutWaiters)
{
    auto [fd1, fd2] = create_socket_pair();

    result<void> socket_created;
    result<void> can_shutdown;
    result<io::errc> read_ec;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<void>& socket_created,
        result<void>& can_shutdown,
        result<io::errc>& read_ec) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));
        socket_created.set();

        can_shutdown.get();
        (void) co_await e.async_sleep_for(std::chrono::milliseconds(100));

        std::array<std::byte, 16> buf {};
        std::size_t n = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_read_some(buf, n, ec);
        read_ec.set(ec);
    }(e, std::move(fd1), socket_created, can_shutdown, read_ec);

    socket_created.get();

    jthread peer([fd = std::move(fd2), &can_shutdown]() mutable {
        can_shutdown.set();
        ::shutdown(fd.get(), SHUT_WR);
    });

    ASSERT_EQ(read_ec.get(), io::errc::connection_closed);
}

TEST_F(Io, SocketPollErrWithoutWaiters)
{
    // the descriptor is not watched with nobody waiting: the write itself finds it broken
    auto [fd1, fd2] = create_socket_pair();

    result<void> socket_created;
    result<void> can_close;
    result<io::errc> write_ec;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<void>& socket_created,
        result<void>& can_close,
        result<io::errc>& write_ec) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));
        socket_created.set();

        can_close.get();
        (void) co_await e.async_sleep_for(std::chrono::milliseconds(100));

        auto data = string_to_bytes("x");
        std::size_t written = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_write(data, written, ec);
        write_ec.set(ec);
    }(e, std::move(fd1), socket_created, can_close, write_ec);

    socket_created.get();

    jthread peer([fd = std::move(fd2), &can_close]() mutable {
        can_close.set();
        fd.reset();
    });

    ASSERT_EQ(write_ec.get(), io::errc::connection_broken);
}

TEST_F(Io, SocketWriteAfterConnectRefused)
{
    os::posix::scoped_fd client = create_refused_connection_socket();

    result<io::errc> write_result;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<io::errc>& write_result) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        auto data = string_to_bytes("test data");
        std::size_t written = 0;
        io::errc ec = io::errc::ok;

        co_await sock.async_write(data, written, ec);

        write_result.set(ec);
    }(e, std::move(client), write_result);

    io::errc ec = write_result.get();
    ASSERT_EQ(ec, io::errc::connection_broken);
}

TEST_F(Io, TcpAsyncConnectSuccess)
{
    os::posix::scoped_fd listener(::socket(AF_INET, SOCK_STREAM, 0));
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
        int conn = ::accept(fd.get(), nullptr, nullptr);
        if (conn == -1)
            return;
        os::posix::scoped_fd cfd(conn);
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
    // bind and immediately close -- the port will refuse connections
    os::posix::scoped_fd tmp(::socket(AF_INET, SOCK_STREAM, 0));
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

TEST_F(Io, SocketPeekBasic)
{
    auto [fd1, fd2] = create_socket_pair();

    result<void> peek_ok;
    result<void> read_ok;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<void>& peek_ok,
        result<void>& read_ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        std::array<std::byte, 64> buffer {};
        std::size_t peeked = 0;
        io::errc ec = io::errc::ok;

        co_await sock.async_peek_some(buffer, peeked, ec);
        if (ec != io::errc::ok || peeked == 0)
            co_return;
        if (bytes_to_string(std::span(buffer.data(), peeked)) != "Hello")
            co_return;
        peek_ok.set();

        buffer.fill(std::byte { 0 });
        std::size_t read = 0;
        co_await sock.async_read_some(buffer, read, ec);
        if (ec != io::errc::ok || read == 0)
            co_return;
        if (bytes_to_string(std::span(buffer.data(), read)) != "Hello")
            co_return;
        read_ok.set();
    }(e, std::move(fd1), peek_ok, read_ok);

    jthread writer([fd = std::move(fd2)]() mutable {
        auto data = string_to_bytes("Hello");
        EXPECT_TRUE(write_all(fd.get(), data));
    });

    peek_ok.get();
    read_ok.get();
}

TEST_F(Io, SocketPeekDoesNotConsumeMultipleTimes)
{
    auto [fd1, fd2] = create_socket_pair();

    result<void> ok;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<void>& ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        std::array<std::byte, 64> buf1 {};
        std::array<std::byte, 64> buf2 {};
        std::size_t p1 = 0, p2 = 0;
        io::errc ec = io::errc::ok;

        co_await sock.async_peek_some(buf1, p1, ec);
        if (ec != io::errc::ok || p1 == 0)
            co_return;

        co_await sock.async_peek_some(buf2, p2, ec);
        if (ec != io::errc::ok || p2 == 0)
            co_return;

        if (p1 != p2)
            co_return;
        if (bytes_to_string(std::span(buf1.data(), p1)) != bytes_to_string(std::span(buf2.data(), p2)))
            co_return;

        ok.set();
    }(e, std::move(fd1), ok);

    jthread writer([fd = std::move(fd2)]() mutable {
        auto data = string_to_bytes("PeekMe");
        EXPECT_TRUE(write_all(fd.get(), data));
    });

    ok.get();
}

TEST_F(Io, SocketReadExactlyFull)
{
    auto [fd1, fd2] = create_socket_pair();

    result<void> read_ok;
    result<void> write_ok;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<void>& read_ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        std::array<std::byte, 16> buffer {};
        io::errc ec = io::errc::ok;

        co_await sock.async_read_exactly(buffer, ec);
        if (ec != io::errc::ok)
            co_return;

        if (bytes_to_string(buffer) != "0123456789ABCDEF")
            co_return;
        read_ok.set();
    }(e, std::move(fd1), read_ok);

    jthread writer([fd = std::move(fd2), &write_ok]() mutable {
        auto part1 = string_to_bytes("01234567");
        auto part2 = string_to_bytes("89ABCDEF");

        if (!write_all(fd.get(), part1))
            return;

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!write_all(fd.get(), part2))
            return;
        write_ok.set();
    });

    read_ok.get();
    write_ok.get();
}

TEST_F(Io, SocketReadExactlyEofMidway)
{
    auto [fd1, fd2] = create_socket_pair();

    result<void> ec_ok;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<void>& ec_ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        std::array<std::byte, 32> buffer {};
        io::errc ec = io::errc::ok;

        co_await sock.async_read_exactly(buffer, ec);
        if (ec != io::errc::ok)
            ec_ok.set();
    }(e, std::move(fd1), ec_ok);

    jthread writer([fd = std::move(fd2)]() mutable {
        auto data = string_to_bytes("OnlyHalf");
        EXPECT_TRUE(write_all(fd.get(), data));
    });

    ec_ok.get();
}

TEST_F(Io, SocketReadExactlyEmptyBuffer)
{
    auto [fd1, fd2] = create_socket_pair();

    result<void> ok;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<void>& ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        std::span<std::byte> empty {};
        io::errc ec = io::errc::ok;

        co_await sock.async_read_exactly(empty, ec);
        if (ec == io::errc::ok)
            ok.set();
    }(e, std::move(fd1), ok);

    (void) fd2;
    ok.get();
}

TEST_F(Io, SocketPeekThenReadExactly)
{
    auto [fd1, fd2] = create_socket_pair();

    result<void> ok;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<void>& ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        // 4-byte header: big-endian body size
        std::array<std::byte, 4> peek_buf {};
        std::size_t peeked = 0;
        io::errc ec = io::errc::ok;

        co_await sock.async_peek_some(peek_buf, peeked, ec);
        if (ec != io::errc::ok || peeked < 4)
            co_return;

        uint32_t body_size = 0;
        memcpy(&body_size, peek_buf.data(), 4);
        body_size = ntohl(body_size);

        std::vector<std::byte> full(4 + body_size);
        co_await sock.async_read_exactly(full, ec);
        if (ec != io::errc::ok)
            co_return;

        if (bytes_to_string(std::span(full.data() + 4, body_size)) == "payload")
            ok.set();
    }(e, std::move(fd1), ok);

    jthread writer([fd = std::move(fd2)]() mutable {
        auto body = string_to_bytes("payload");
        uint32_t sz = htonl(static_cast<uint32_t>(body.size()));
        EXPECT_TRUE(write_all(fd.get(), std::span { (std::byte*) &sz, 4 }));
        EXPECT_TRUE(write_all(fd.get(), body));
    });

    ok.get();
}

TEST_F(Io, ReadTimeout)
{
    using namespace std::chrono_literals;

    auto [fd1, fd2] = create_socket_pair();

    result<io::errc> read_ec;

    [](io::executor& e,
        os::posix::scoped_fd fd,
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

TEST_F(Io, WriteTimeout)
{
    using namespace std::chrono_literals;

    auto [fd1, fd2] = create_socket_pair();

    result<std::pair<io::errc, std::size_t>> write_result;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<std::pair<io::errc, std::size_t>>& write_result) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));

        // more than the buffers of the pair hold
        std::vector<std::byte> big(16 * 1024 * 1024, std::byte { 0xAA });
        std::size_t written = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_write(big, written, ec).with_timeout(100ms);
        write_result.set(std::pair { ec, written });
    }(e, std::move(fd1), write_result);

    const auto [ec, written] = write_result.get();
    EXPECT_EQ(ec, io::errc::timeout);
    EXPECT_GT(written, 0u);
    EXPECT_LT(written, 16u * 1024 * 1024);
}

TEST_F(Io, ReadTimeoutThenSuccess)
{
    using namespace std::chrono_literals;

    auto [fd1, fd2] = create_socket_pair();

    result<io::errc> timeout_ec;
    result<io::errc> read_ec;
    result<void> start_send;

    [](io::executor& e,
        os::posix::scoped_fd fd,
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
        ::send(fd.get(), data, 5, MSG_NOSIGNAL);
    });

    ASSERT_EQ(timeout_ec.get(), io::errc::timeout);
    ASSERT_EQ(read_ec.get(), io::errc::ok);
}

TEST_F(Io, ConnectTcpTimeout)
{
    using namespace std::chrono_literals;

    os::posix::scoped_fd tmp(::socket(AF_INET, SOCK_STREAM, 0));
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
        io::socket sock = co_await io::socket::async_connect(io::tcp, e, ip, port, ec).with_timeout(std::chrono::milliseconds(200));
        connect_ec.set(ec);
    }(e, core::ipv4 { 127, 0, 0, 1 }, port, connect_ec);

    io::errc result = connect_ec.get();
    ASSERT_TRUE(result == io::errc::timeout || result == io::errc::connection_broken);
}

TEST_F(Io, SocketWriteExactlySendsFdViaScmRights)
{
    auto [fd1, fd2] = create_socket_pair();
    auto [pipe_read, pipe_write] = create_pipe();

    // read back through the received fd: proves it is this very pipe
    const std::string marker = "fd passed via SCM_RIGHTS";
    ASSERT_TRUE(write_all(pipe_write.get(), marker));

    result<io::errc> write_ec;
    result<std::size_t> written_bytes;

    [](io::executor& e, os::posix::scoped_fd fd, int fd_to_send,
        result<io::errc>& write_ec, result<std::size_t>& written_bytes) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));
        auto data = string_to_bytes("X");
        std::size_t writed = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_write(data, fd_to_send, writed, ec);
        write_ec.set(ec);
        written_bytes.set(writed);
    }(e, std::move(fd1), pipe_read.get(), write_ec, written_bytes);

    result<void> received;
    std::string marker_seen;

    jthread client_thread([fd = std::move(fd2), &received, &marker_seen]() mutable {
        alignas(alignof(cmsghdr)) unsigned char control[CMSG_SPACE(sizeof(int))];
        char data_buf[16];
        iovec iov { data_buf, sizeof(data_buf) };
        msghdr msg {};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = control;
        msg.msg_controllen = sizeof(control);

        ssize_t n = ::recvmsg(fd.get(), &msg, 0);
        if (n <= 0) {
            return;
        }

        int received_fd = -1;
        for (cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
            if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
                std::memcpy(&received_fd, CMSG_DATA(cmsg), sizeof(received_fd));
            }
        }
        if (received_fd < 0) {
            return;
        }

        os::posix::scoped_fd owned(received_fd);
        char buf[64] = {};
        ssize_t got = ::read(owned.get(), buf, sizeof(buf));
        if (got > 0) {
            marker_seen.assign(buf, static_cast<std::size_t>(got));
        }
        received.set();
    });

    received.get();

    EXPECT_EQ(write_ec.get(), io::errc::ok);
    EXPECT_EQ(written_bytes.get(), 1u);
    EXPECT_EQ(marker_seen, marker);
}

TEST_F(Io, SocketWriteExactlyFdOnlyOnFirstSyscall)
{
    auto [fd1, fd2] = create_socket_pair();
    auto [pipe_read, pipe_write] = create_pipe();

    constexpr int small_buf = 4096;
    ASSERT_EQ(::setsockopt(fd1.get(), SOL_SOCKET, SO_SNDBUF, &small_buf, sizeof(small_buf)), 0);
    ASSERT_EQ(::setsockopt(fd2.get(), SOL_SOCKET, SO_RCVBUF, &small_buf, sizeof(small_buf)), 0);

    const std::string marker = "fd passed via SCM_RIGHTS";
    ASSERT_TRUE(write_all(pipe_write.get(), marker));

    constexpr std::size_t total_size = 1 * 1024 * 1024;

    result<io::errc> write_ec;
    result<std::size_t> written_bytes;

    [](io::executor& e, os::posix::scoped_fd fd, int fd_to_send,
        result<io::errc>& write_ec, result<std::size_t>& written_bytes) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock(e, std::move(fd));
        std::vector<std::byte> data(total_size);
        std::size_t writed = 0;
        io::errc ec = io::errc::ok;
        co_await sock.async_write(data, fd_to_send, writed, ec);
        write_ec.set(ec);
        written_bytes.set(writed);
    }(e, std::move(fd1), pipe_read.get(), write_ec, written_bytes);

    result<void> received;
    std::string marker_seen;
    std::size_t total_read = 0;
    int fds_seen = 0;

    jthread client_thread([fd = std::move(fd2), &received, &marker_seen, &total_read, &fds_seen]() mutable {
        alignas(alignof(cmsghdr)) unsigned char control[CMSG_SPACE(sizeof(int))];
        char data_buf[4096];

        while (total_read < total_size) {
            iovec iov { data_buf, sizeof(data_buf) };
            msghdr msg {};
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_control = control;
            msg.msg_controllen = sizeof(control);

            ssize_t n = ::recvmsg(fd.get(), &msg, 0);
            if (n <= 0) {
                break;
            }
            total_read += static_cast<std::size_t>(n);

            for (cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
                if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
                    fds_seen++;
                    int received_fd = -1;
                    std::memcpy(&received_fd, CMSG_DATA(cmsg), sizeof(received_fd));
                    os::posix::scoped_fd owned(received_fd);
                    char buf[64] = {};
                    ssize_t got = ::read(owned.get(), buf, sizeof(buf));
                    if (got > 0) {
                        marker_seen.assign(buf, static_cast<std::size_t>(got));
                    }
                }
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        received.set();
    });

    received.get();

    EXPECT_EQ(write_ec.get(), io::errc::ok);
    EXPECT_EQ(written_bytes.get(), total_size);
    EXPECT_EQ(total_read, total_size);
    EXPECT_EQ(fds_seen, 1); // fd rides only the first successful syscall
    EXPECT_EQ(marker_seen, marker);
}

namespace
{

os::posix::scoped_fd listen_unix(const std::string& path)
{
    ::unlink(path.c_str());
    sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.data(), path.size());

    os::posix::scoped_fd fd(::socket(AF_UNIX, SOCK_STREAM, 0));
    if (::bind(fd.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        throw core::error("bind() failed: {}", strerror(errno));
    }
    if (::listen(fd.get(), 4) != 0) {
        throw core::error("listen() failed: {}", strerror(errno));
    }
    return fd;
}

}

TEST_F(Io, ReconnectUnixKeepsIdentitySwitchesConnection)
{
    temp_socket_path path1;
    temp_socket_path path2;
    os::posix::scoped_fd listener1 = listen_unix(path1.str());
    os::posix::scoped_fd listener2 = listen_unix(path2.str());

    jthread server1([fd = std::move(listener1)]() mutable {
        os::posix::scoped_fd conn(::accept(fd.get(), nullptr, nullptr));
        if (conn.has_value())
            ::send(conn.get(), "one", 3, 0);
    });
    jthread server2([fd = std::move(listener2)]() mutable {
        os::posix::scoped_fd conn(::accept(fd.get(), nullptr, nullptr));
        if (conn.has_value())
            ::send(conn.get(), "two", 3, 0);
    });

    result<std::string> first;
    result<std::string> second;

    [](io::executor& e, std::string path1, std::string path2, result<std::string>& first, result<std::string>& second) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::socket sock;
        io::errc ec {};
        std::array<std::byte, 3> buf {};
        std::size_t read = 0;

        co_await sock.reconnect(io::unix_domain, e, path1, ec);
        if (ec != io::errc::ok)
            co_return;
        co_await sock.async_read_some(buf, read, ec);
        first.set(bytes_to_string(std::span(buf.data(), read)));

        co_await sock.reconnect(io::unix_domain, e, path2, ec);
        if (ec != io::errc::ok)
            co_return;
        co_await sock.async_read_some(buf, read, ec);
        second.set(bytes_to_string(std::span(buf.data(), read)));
    }(e, path1.str(), path2.str(), first, second);

    EXPECT_EQ(first.get(), "one");
    EXPECT_EQ(second.get(), "two");
}

TEST_F(Io, ReconnectClosesOldConnection)
{
    temp_socket_path path1;
    temp_socket_path path2;
    os::posix::scoped_fd listener1 = listen_unix(path1.str());
    os::posix::scoped_fd listener2 = listen_unix(path2.str());

    result<void> old_saw_eof;

    jthread server1([fd = std::move(listener1), &old_saw_eof]() mutable {
        os::posix::scoped_fd conn(::accept(fd.get(), nullptr, nullptr));
        if (!conn.has_value())
            return;
        char buf[8];
        if (::read(conn.get(), buf, sizeof(buf)) == 0) // reconnect should close the old fd -> EOF
            old_saw_eof.set();
    });
    jthread server2([fd = std::move(listener2)]() mutable {
        os::posix::scoped_fd conn(::accept(fd.get(), nullptr, nullptr));
    });

    [](io::executor& e, std::string path1, std::string path2) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::socket sock;
        io::errc ec {};
        co_await sock.reconnect(io::unix_domain, e, path1, ec);
        co_await sock.reconnect(io::unix_domain, e, path2, ec);
    }(e, path1.str(), path2.str());

    old_saw_eof.get();
}

TEST_F(Io, ReconnectCancelsInFlightOldRead)
{
    temp_socket_path path1;
    temp_socket_path path2;
    os::posix::scoped_fd listener1 = listen_unix(path1.str());
    os::posix::scoped_fd listener2 = listen_unix(path2.str());

    result<void> reconnect_done;

    jthread server1([fd = std::move(listener1), &reconnect_done]() mutable {
        os::posix::scoped_fd conn(::accept(fd.get(), nullptr, nullptr));
        // closing before the reconnect has cancelled the read would race it: connection_closed or
        // connection_broken instead of cancelled
        reconnect_done.get();
    });
    jthread server2([fd = std::move(listener2)]() mutable {
        os::posix::scoped_fd conn(::accept(fd.get(), nullptr, nullptr));
        if (conn.has_value())
            ::send(conn.get(), "hi", 2, 0);
    });

    result<void> connected_first;
    result<io::errc> old_read_ec;
    result<io::errc> reconnect_ec;
    result<std::string> new_data;

    io::socket sock;

    [](io::executor& e, io::socket& sock, std::string path1, result<void>& connected_first, result<io::errc>& old_read_ec) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::errc ec {};
        co_await sock.reconnect(io::unix_domain, e, path1, ec);
        connected_first.set();

        std::array<std::byte, 8> buf {};
        std::size_t read = 0;
        co_await sock.async_read_some(buf, read, ec);
        old_read_ec.set(ec);
    }(e, sock, path1.str(), connected_first, old_read_ec);

    connected_first.get();

    result<void> sock_released;

    [](io::executor& e, io::socket& sock, std::string path2, result<io::errc>& reconnect_ec, result<std::string>& new_data, result<void>& sock_released, result<void>& reconnect_done) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::errc ec {};
        co_await sock.reconnect(io::unix_domain, e, path2, ec);
        reconnect_ec.set(ec);
        reconnect_done.set(); // old read is already resolved now -- server1 may let go of it
        if (ec != io::errc::ok) {
            sock_released.set();
            co_return;
        }

        std::array<std::byte, 2> buf {};
        std::size_t read = 0;
        co_await sock.async_read_some(buf, read, ec);
        if (ec == io::errc::ok)
            new_data.set(bytes_to_string(std::span(buf.data(), read)));

        // sock belongs to T0: its destructor must not run there while the executor (T4) may still touch the fd
        // (e.g. POLLHUP from the server), so T4 takes pimpl_ before it wakes T0
        io::socket moved = std::move(sock);
        sock_released.set();
    }(e, sock, path2.str(), reconnect_ec, new_data, sock_released, reconnect_done);

    EXPECT_EQ(old_read_ec.get(), io::errc::cancelled);
    EXPECT_EQ(reconnect_ec.get(), io::errc::ok);
    EXPECT_EQ(new_data.get(), "hi");
    sock_released.get();
}

namespace
{

std::size_t open_fd_count()
{
    std::size_t n = 0;
    for ([[maybe_unused]] const auto& entry : std::filesystem::directory_iterator("/proc/self/fd"))
        ++n;
    return n;
}

void send_fds(int sock, std::span<const int> fds)
{
    char byte = 'x';
    iovec iov { &byte, 1 };
    std::vector<unsigned char> control(CMSG_SPACE(sizeof(int) * fds.size()));
    msghdr msg {};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control.data();
    msg.msg_controllen = control.size();
    cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int) * fds.size());
    std::memcpy(CMSG_DATA(cmsg), fds.data(), sizeof(int) * fds.size());
    ASSERT_EQ(::sendmsg(sock, &msg, 0), 1);
}

}

TEST(UnixBasicSocket, ExtraPassedDescriptorsAreClosed)
{
    for (std::size_t sent : { 1, 2, 3 }) {
        auto [a, b] = create_socket_pair();
        std::vector<os::posix::scoped_fd> to_send;
        std::vector<int> raw;
        for (std::size_t i = 0; i < sent; ++i) {
            to_send.emplace_back(::open("/dev/null", O_RDONLY | O_CLOEXEC));
            raw.push_back(to_send.back().get());
        }
        send_fds(a.get(), raw);

        linux_lib::basic_socket reader(std::move(b));
        const std::size_t before = open_fd_count();
        std::array<std::byte, 4> buf {};
        os::posix::scoped_fd received;
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        reader.read_some(buf, received, read, ec);

        EXPECT_EQ(ec, io::errc::ok) << sent << " sent";
        EXPECT_EQ(read, 1u) << sent << " sent";
        ASSERT_TRUE(received.has_value()) << sent << " sent";
        EXPECT_EQ(open_fd_count(), before + 1) << sent << " sent: only the received one is new";
        EXPECT_EQ(::fcntl(received.get(), F_GETFD), FD_CLOEXEC) << sent << " sent";
    }
}
