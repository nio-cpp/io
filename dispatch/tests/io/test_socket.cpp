#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include <nio/core/ip/ipv4.hpp>
#include <nio/io/acceptor.hpp>
#include <nio/io/socket.hpp>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "test_io.hpp"

#ifdef _WIN32
#include "utils_win.hpp"
#else
#include "utils_posix.hpp"
#endif

namespace core = nio::core;

namespace
{

std::byte pattern_byte(std::size_t i)
{
    // A value depending on the full index, not just the low byte -- catches
    // shift/duplication bugs that are multiples of powers of two.
    return static_cast<std::byte>((static_cast<uint32_t>(i) * 2654435761u) >> 24);
}

}

TEST_F(Io, SocketWriteLargeBufferFullyDelivered)
{
    constexpr std::size_t total_size = 4 * 1024 * 1024; // deliberately larger than the socket buffer

    result<std::uint16_t> port;
    result<io::errc> accept_ec;
    result<io::errc> read_ec;
    result<std::size_t> mismatch_offset; // offset of the first mismatch, or total_size if it all matches

    [](io::executor& e,
        result<std::uint16_t>& port,
        result<io::errc>& accept_ec,
        result<io::errc>& read_ec,
        result<std::size_t>& mismatch_offset) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);
        port.set(acceptor.local_port());

        io::socket server;
        io::errc ec = io::errc::ok;
        co_await acceptor.accept(server, ec);
        accept_ec.set(ec);
        if (ec != io::errc::ok)
            co_return;

        std::vector<std::byte> buf(total_size);
        std::size_t total = 0;
        while (total < total_size) {
            std::size_t n = 0;
            co_await server.async_read_some(std::span(buf).subspan(total), n, ec);
            if (ec != io::errc::ok)
                break;
            total += n;
        }
        read_ec.set(ec);

        std::size_t mismatch = total;
        for (std::size_t i = 0; i < total; ++i) {
            if (buf[i] != pattern_byte(i)) {
                mismatch = i;
                break;
            }
        }
        mismatch_offset.set(mismatch);
    }(e, port, accept_ec, read_ec, mismatch_offset);

    result<io::errc> write_ec;
    result<std::size_t> written_bytes;

    [](io::executor& e,
        std::uint16_t port,
        result<io::errc>& write_ec,
        result<std::size_t>& written_bytes) -> io::bg_task {
        co_await e.jump_to_return_void();

        io::errc ec = io::errc::ok;
        auto client = co_await io::socket::async_connect(io::tcp,
            e, core::ipv4(127, 0, 0, 1), port, ec);
        if (ec != io::errc::ok) {
            write_ec.set(ec);
            written_bytes.set(0);
            co_return;
        }

        std::vector<std::byte> data(total_size);
        for (std::size_t i = 0; i < data.size(); ++i)
            data[i] = pattern_byte(i);

        std::size_t written = 0;
        co_await client.async_write(data, written, ec);

        write_ec.set(ec);
        written_bytes.set(written);
    }(e, port.get(), write_ec, written_bytes);

    constexpr auto timeout = std::chrono::seconds(10);
    ASSERT_EQ(accept_ec.get(timeout), io::errc::ok);
    ASSERT_EQ(write_ec.get(timeout), io::errc::ok);
    ASSERT_EQ(written_bytes.get(timeout), total_size);
    ASSERT_EQ(read_ec.get(timeout), io::errc::ok);
    ASSERT_EQ(mismatch_offset.get(timeout), total_size);
}

TEST_F(Io, SocketReadOfAResetConnectionIsBroken)
{
    result<std::uint16_t> port;
    result<io::errc> accept_ec;
    result<io::errc> read_ec;

    [](io::executor& e, result<std::uint16_t>& port, result<io::errc>& accept_ec, result<io::errc>& read_ec)
        -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);
        port.set(acceptor.local_port());

        io::socket server;
        io::errc ec = io::errc::ok;
        co_await acceptor.accept(server, ec);
        accept_ec.set(ec);
        if (ec != io::errc::ok) {
            co_return;
        }
        std::array<std::byte, 16> buf {};
        std::size_t n = 0;
        co_await server.async_read_some(buf, n, ec);
        read_ec.set(ec);
    }(e, port, accept_ec, read_ec);

    auto client = connect_tcp_socket("127.0.0.1", port.get());
    ASSERT_TRUE(client.has_value());
    // a reset before the accept would make the acceptor skip the connection and wait for the next one
    ASSERT_EQ(accept_ec.get(), io::errc::ok);
    close_with_reset(std::move(client));

#ifdef _WIN32
    // wine sometimes reports the reset as the end of the stream
    if (running_under_wine()) {
        const io::errc ec = read_ec.get();
        EXPECT_TRUE(ec == io::errc::connection_broken || ec == io::errc::connection_closed) << std::format("{}", ec);
        return;
    }
#endif
    EXPECT_EQ(read_ec.get(), io::errc::connection_broken);
}

TEST_F(Io, SocketCloseCancelsTheWaitingRead)
{
    result<std::uint16_t> port;
    result<io::errc> waiting_ec;
    result<io::errc> after_ec;

    [](io::executor& e, result<std::uint16_t>& port, result<io::errc>& waiting_ec, result<io::errc>& after_ec) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);
        port.set(acceptor.local_port());

        auto server = std::make_shared<io::socket>();
        io::errc ec = io::errc::ok;
        co_await acceptor.accept(*server, ec);
        if (ec != io::errc::ok) {
            waiting_ec.set(ec);
            after_ec.set(ec);
            co_return;
        }
        [](io::executor& e, std::shared_ptr<io::socket> server) -> io::bg_task {
            co_await e.jump_to_return_void();
            server->close();
        }(e, server);

        std::array<std::byte, 16> buf {};
        std::size_t n = 0;
        co_await server->async_read_some(buf, n, ec);
        waiting_ec.set(ec);
        co_await server->async_read_some(buf, n, ec);
        after_ec.set(ec);
    }(e, port, waiting_ec, after_ec);

    auto client = connect_tcp_socket("127.0.0.1", port.get());
    ASSERT_TRUE(client.has_value());

    EXPECT_EQ(waiting_ec.get(), io::errc::cancelled);
    EXPECT_EQ(after_ec.get(), io::errc::connection_closed);
}

TEST_F(Io, SocketCloseCancelsAllTheWaitingReads)
{
    result<std::uint16_t> port;
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::uint16_t>& port, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);
        port.set(acceptor.local_port());

        io::socket server;
        io::errc ec = io::errc::ok;
        co_await acceptor.accept(server, ec);
        if (ec != io::errc::ok) {
            got.set(std::vector<io::errc> { ec });
            co_return;
        }

        auto read = [](io::socket& s, io::errc& out) -> io::task<void> {
            std::array<std::byte, 16> buf {};
            std::size_t n = 0;
            co_await s.async_read_some(buf, n, out);
        };
        std::vector<io::errc> r(2, io::errc::unknown);
        auto first = read(server, r[0]).start();
        auto second = read(server, r[1]).start();
        server.close();
        co_await first;
        co_await second;
        got.set(r);
    }(e, port, got);

    auto client = connect_tcp_socket("127.0.0.1", port.get());
    ASSERT_TRUE(client.has_value());

    EXPECT_EQ(got.get(), (std::vector<io::errc>(2, io::errc::cancelled)));
}

TEST_F(Io, SocketCloseWakesNobodyFromWithin)
{
    result<std::uint16_t> port;
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::uint16_t>& port, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);
        port.set(acceptor.local_port());

        io::socket server;
        io::errc ec = io::errc::ok;
        co_await acceptor.accept(server, ec);
        if (ec != io::errc::ok) {
            got.set(std::vector<io::errc> { ec });
            co_return;
        }

        auto read = [](io::socket& s, io::errc& out, bool& done) -> io::task<void> {
            std::array<std::byte, 16> buf {};
            std::size_t n = 0;
            co_await s.async_read_some(buf, n, out);
            done = true;
        };
        io::errc read_ec = io::errc::unknown;
        bool done = false;
        auto reading = read(server, read_ec, done).start();
        server.close();
        const io::errc at_close = done ? read_ec : io::errc::unknown;
        co_await reading;
        got.set(std::vector<io::errc> { at_close, read_ec });
    }(e, port, got);

    auto client = connect_tcp_socket("127.0.0.1", port.get());
    ASSERT_TRUE(client.has_value());

    // unknown: still waits right after close()
    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::unknown, io::errc::cancelled }));
}
