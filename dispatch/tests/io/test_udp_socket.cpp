#include <array>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <nio/core/ip/ipv4.hpp>
#include <nio/core/memory/bytes.hpp>
#include <nio/io/cancel_scope.hpp>
#include <nio/io/datagram_batch.hpp>
#include <nio/io/udp_socket.hpp>

#include <gtest/gtest.h>
#include <result.hpp>

#include "test_io.hpp"

#ifdef _WIN32
#include "utils_win.hpp"
#endif

using namespace nio;
using namespace std::chrono_literals;

namespace
{

const core::ipv4 loopback = core::ipv4::from_native(0x7F000001);

struct udp_pair
{
    io::udp_socket server;
    io::udp_socket client;
};

udp_pair make_pair(io::executor& e)
{
    io::errc ec = io::errc::ok;
    udp_pair p;
    p.server = io::udp_socket::bind(e, loopback, 0, ec);
    EXPECT_EQ(ec, io::errc::ok);
    p.client = io::udp_socket::bind(e, loopback, 0, ec);
    EXPECT_EQ(ec, io::errc::ok);
    p.server.connect(loopback, p.client.local_port(), ec);
    EXPECT_EQ(ec, io::errc::ok);
    p.client.connect(loopback, p.server.local_port(), ec);
    EXPECT_EQ(ec, io::errc::ok);
    return p;
}

// Wine (it runs the Windows tests in CI) keeps the ICMP error of a UDP socket in SO_ERROR, but no receive reports it,
// unlike Windows, where the next receive fails with WSAECONNRESET
bool icmp_errors_are_not_reported() noexcept
{
#ifdef _WIN32
    return running_under_wine();
#else
    return false;
#endif
}

std::string_view text(std::span<const std::byte> bytes)
{
    return core::to_string_view(bytes);
}

using datagrams_t = std::vector<std::vector<std::byte>>;

void append_datagrams(datagrams_t& to, io::datagram_vector& batch)
{
    for (std::size_t i = 0; i < batch.count(); ++i) {
        to.emplace_back(batch[i].begin(), batch[i].end());
    }
}

}

TEST_F(Io, UdpSingleDatagram)
{
    result<void> done;

    [](io::executor& e, result<void>& done) -> io::bg_task {
        co_await e.jump_to_return_void();
        udp_pair p = make_pair(e);
        io::errc ec = io::errc::ok;

        co_await p.client.async_send("ping" | core::to_bytes, ec);
        EXPECT_EQ(ec, io::errc::ok);

        std::array<std::byte, 64> buffer {};
        std::size_t size = 0;
        co_await p.server.async_recv(buffer, size, ec).with_timeout(5s);
        EXPECT_EQ(ec, io::errc::ok);
        EXPECT_EQ(text(std::span(buffer).first(size)), "ping");

        co_await p.server.async_send("pong" | core::to_bytes, ec);
        co_await p.client.async_recv(buffer, size, ec).with_timeout(5s);
        EXPECT_EQ(ec, io::errc::ok);
        EXPECT_EQ(text(std::span(buffer).first(size)), "pong");
        done.set();
    }(e, done);

    done.get();
}

TEST_F(Io, UdpZeroLengthDatagramIsADatagram)
{
    result<void> done;

    [](io::executor& e, result<void>& done) -> io::bg_task {
        co_await e.jump_to_return_void();
        udp_pair p = make_pair(e);
        io::errc ec = io::errc::ok;

        co_await p.client.async_send(std::span<const std::byte> {}, ec);
        EXPECT_EQ(ec, io::errc::ok);

        std::array<std::byte, 8> buffer {};
        std::size_t size = 99;
        co_await p.server.async_recv(buffer, size, ec).with_timeout(5s);
        EXPECT_EQ(ec, io::errc::ok);
        EXPECT_EQ(size, 0u);
        done.set();
    }(e, done);

    done.get();
}

TEST_F(Io, UdpBatchKeepsDatagramBoundaries)
{
    result<void> done;

    [](io::executor& e, result<void>& done) -> io::bg_task {
        co_await e.jump_to_return_void();
        udp_pair p = make_pair(e);
        io::errc ec = io::errc::ok;

        constexpr std::size_t count = 100; // more than one system call takes
        io::datagram_vector out;
        for (std::size_t i = 0; i < count; ++i) {
            std::span<std::byte> datagram = out.append(1 + i % 7);
            for (std::size_t j = 0; j < datagram.size(); ++j) {
                datagram[j] = static_cast<std::byte>(i * 8 + j); // a glued or damaged tail shows
            }
        }
        datagrams_t sent_datagrams;
        append_datagrams(sent_datagrams, out);

        std::size_t sent = 0;
        co_await p.client.async_send(out, sent, ec).with_timeout(5s);
        EXPECT_EQ(ec, io::errc::ok);
        EXPECT_EQ(sent, count);

        datagrams_t received;
        while (received.size() < count) {
            io::datagram_vector in;
            for (int i = 0; i < 16; ++i)
                in.append(64);

            co_await p.server.async_recv(in, ec).with_timeout(5s);
            EXPECT_EQ(ec, io::errc::ok);
            if (ec != io::errc::ok || in.empty())
                break;
            append_datagrams(received, in);
        }
        EXPECT_EQ(received, sent_datagrams);
        done.set();
    }(e, done);

    done.get();
}

TEST_F(Io, UdpLongDatagramIsCutToTheBuffer)
{
    result<void> done;

    [](io::executor& e, result<void>& done) -> io::bg_task {
        co_await e.jump_to_return_void();
        udp_pair p = make_pair(e);
        io::errc ec = io::errc::ok;

        co_await p.client.async_send("0123456789" | core::to_bytes, ec);
        EXPECT_EQ(ec, io::errc::ok);
        co_await p.client.async_send("abcdefghij" | core::to_bytes, ec);
        EXPECT_EQ(ec, io::errc::ok);
        co_await p.client.async_send("ok" | core::to_bytes, ec);
        EXPECT_EQ(ec, io::errc::ok);

        std::array<std::byte, 4> buffer {};
        std::size_t size = 0;
        co_await p.server.async_recv(buffer, size, ec).with_timeout(5s);
        EXPECT_EQ(ec, io::errc::ok);
        EXPECT_EQ(text(std::span(buffer).first(size)), "0123");

        io::datagram_vector in;
        in.append(4);
        in.append(4);
        datagrams_t received;
        while (received.size() < 2) {
            co_await p.server.async_recv(in, ec).with_timeout(5s);
            EXPECT_EQ(ec, io::errc::ok);
            if (ec != io::errc::ok)
                break;
            append_datagrams(received, in);
            in.clear();
            in.append(4);
        }
        EXPECT_EQ(received, (datagrams_t { { "abcd" | core::to_bytes | std::ranges::to<std::vector>() }, { "ok" | core::to_bytes | std::ranges::to<std::vector>() } }));
        done.set();
    }(e, done);

    done.get();
}

TEST_F(Io, UdpTooLongDatagramIsNotSentAndTheSocketGoesOn)
{
    result<void> done;

    [](io::executor& e, result<void>& done) -> io::bg_task {
        co_await e.jump_to_return_void();
        udp_pair p = make_pair(e);
        io::errc ec = io::errc::ok;

        const std::vector<std::byte> too_long(70000);
        co_await p.client.async_send(too_long, ec).with_timeout(5s);
        EXPECT_EQ(ec, io::errc::unknown);

        co_await p.client.async_send("ok" | core::to_bytes, ec).with_timeout(5s);
        EXPECT_EQ(ec, io::errc::ok);
        std::array<std::byte, 16> buffer {};
        std::size_t size = 0;
        co_await p.server.async_recv(buffer, size, ec).with_timeout(5s);
        EXPECT_EQ(ec, io::errc::ok);
        EXPECT_EQ(text(std::span(buffer).first(size)), "ok");
        done.set();
    }(e, done);

    done.get();
}

TEST_F(Io, UdpConcurrentBatchesAreNotInterleaved)
{
    result<void> done;

    [](io::executor& e, result<void>& done) -> io::bg_task {
        co_await e.jump_to_return_void();
        udp_pair p = make_pair(e);

        constexpr int writers = 3;
        constexpr int per_writer = 20;
        int finished = 0;
        // each waits for its turn or for the socket by the time the call returns
        auto writer = [](io::udp_socket& sock, int id, int& finished) -> io::bg_task {
            io::datagram_vector out;
            for (int i = 0; i < per_writer; ++i) {
                std::span<std::byte> datagram = out.append(2);
                datagram[0] = static_cast<std::byte>(id);
                datagram[1] = static_cast<std::byte>(i);
            }
            io::errc ec = io::errc::ok;
            std::size_t sent = 0;
            co_await sock.async_send(out, sent, ec).with_timeout(5s);
            EXPECT_EQ(ec, io::errc::ok);
            EXPECT_EQ(sent, static_cast<std::size_t>(per_writer));
            ++finished;
        };
        for (int id = 0; id < writers; ++id) {
            writer(p.client, id, finished);
        }

        datagrams_t expected;
        for (int id = 0; id < writers; ++id) {
            for (int i = 0; i < per_writer; ++i) {
                expected.push_back({ static_cast<std::byte>(id), static_cast<std::byte>(i) });
            }
        }

        datagrams_t received;
        io::errc ec = io::errc::ok;
        while (received.size() < expected.size()) {
            io::datagram_vector in;
            for (int i = 0; i < 16; ++i)
                in.append(8);
            co_await p.server.async_recv(in, ec).with_timeout(5s);
            EXPECT_EQ(ec, io::errc::ok);
            if (ec != io::errc::ok)
                break;
            append_datagrams(received, in);
        }
        EXPECT_EQ(received, expected);

        // the writers use the socket of this frame: it lives until the last of them is over
        while (finished < writers) {
            co_await e.jump_to_return_void();
        }
        done.set();
    }(e, done);

    done.get();
}

TEST_F(Io, UdpReceiveTimesOut)
{
    result<void> done;

    [](io::executor& e, result<void>& done) -> io::bg_task {
        co_await e.jump_to_return_void();
        udp_pair p = make_pair(e);
        io::errc ec = io::errc::ok;

        std::array<std::byte, 8> buffer {};
        std::size_t size = 0;
        co_await p.server.async_recv(buffer, size, ec).with_timeout(50ms);
        EXPECT_EQ(ec, io::errc::timeout);
        done.set();
    }(e, done);

    done.get();
}

TEST_F(Io, UdpCloseCancelsThePendingReceive)
{
    result<void> done;

    [](io::executor& e, result<void>& done) -> io::bg_task {
        co_await e.jump_to_return_void();
        udp_pair p = make_pair(e);

        // runs once the receive below waits
        [](io::executor& e, io::udp_socket& sock) -> io::bg_task {
            co_await e.jump_to_return_void();
            sock.close();
        }(e, p.server);

        io::errc ec = io::errc::ok;
        std::array<std::byte, 8> buffer {};
        std::size_t size = 0;
        co_await p.server.async_recv(buffer, size, ec).with_timeout(5s);
        EXPECT_EQ(ec, io::errc::cancelled);
        // the woken receive finds the socket closed when it receives again
        co_await p.server.async_recv(buffer, size, ec).with_timeout(1s);
        EXPECT_EQ(ec, io::errc::connection_closed);
        done.set();
    }(e, done);

    done.get();
}

// ICMP "port unreachable"
TEST_F(Io, UdpRefusedPortIsReportedAndTheSocketGoesOn)
{
    if (icmp_errors_are_not_reported())
        GTEST_SKIP() << "wine does not report ICMP errors to a receive";

    result<void> done;

    [](io::executor& e, result<void>& done) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::errc ec = io::errc::ok;

        io::udp_socket first = io::udp_socket::bind(e, loopback, 0, ec);
        const uint16_t port = first.local_port();
        first.close();

        io::udp_socket client = io::udp_socket::connect(e, loopback, port, ec);
        EXPECT_EQ(ec, io::errc::ok);

        co_await client.async_send("hello" | core::to_bytes, ec);
        EXPECT_EQ(ec, io::errc::ok);

        std::array<std::byte, 16> buffer {};
        std::size_t size = 0;
        co_await client.async_recv(buffer, size, ec).with_timeout(2s);
        EXPECT_EQ(ec, io::errc::connection_refused);
        EXPECT_FALSE(client.closed());

        io::udp_socket second = io::udp_socket::bind(e, loopback, port, ec);
        EXPECT_EQ(ec, io::errc::ok);
        co_await client.async_send("again" | core::to_bytes, ec);
        EXPECT_EQ(ec, io::errc::ok);
        co_await second.async_recv(buffer, size, ec).with_timeout(2s);
        EXPECT_EQ(ec, io::errc::ok);
        EXPECT_EQ(text(std::span(buffer).first(size)), "again");
        done.set();
    }(e, done);

    done.get();
}

// the socket is closed before it handles the rest of the same events
TEST_F(Io, UdpRefusedPortClosedByTheWokenReceive)
{
    if (icmp_errors_are_not_reported())
        GTEST_SKIP() << "wine does not report ICMP errors to a receive";

    result<void> done;

    [](io::executor& e, result<void>& done) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::errc ec = io::errc::ok;

        io::udp_socket first = io::udp_socket::bind(e, loopback, 0, ec);
        const uint16_t port = first.local_port();
        first.close();

        io::udp_socket client = io::udp_socket::connect(e, loopback, port, ec);

        // runs once the receive below waits, so the error wakes it
        [](io::executor& e, io::udp_socket& sock) -> io::bg_task {
            co_await e.jump_to_return_void();
            io::errc ec = io::errc::ok;
            co_await sock.async_send("hello" | core::to_bytes, ec);
            EXPECT_EQ(ec, io::errc::ok);
        }(e, client);

        std::array<std::byte, 16> buffer {};
        std::size_t size = 0;
        co_await client.async_recv(buffer, size, ec).with_timeout(2s);
        EXPECT_EQ(ec, io::errc::connection_refused);
        client.close();
        done.set();
    }(e, done);

    done.get();
}

TEST_F(Io, UdpRefusedPortWithNobodyWaitingIsReportedByTheNextOperation)
{
    if (icmp_errors_are_not_reported())
        GTEST_SKIP() << "wine does not report ICMP errors to a receive";

    result<void> done;

    [](io::executor& e, result<void>& done) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::errc ec = io::errc::ok;

        io::udp_socket first = io::udp_socket::bind(e, loopback, 0, ec);
        const uint16_t port = first.local_port();
        first.close();

        io::udp_socket client = io::udp_socket::connect(e, loopback, port, ec);
        co_await client.async_send("hello" | core::to_bytes, ec);
        // on a slow machine the ICMP may come later, while the receive below waits: the test passes then too,
        // but checks the other case
        (void) co_await e.async_sleep_for(500ms);

        EXPECT_FALSE(client.closed());
        std::array<std::byte, 16> buffer {};
        std::size_t size = 0;
        co_await client.async_recv(buffer, size, ec).with_timeout(2s);
        EXPECT_EQ(ec, io::errc::connection_refused);
        done.set();
    }(e, done);

    done.get();
}

TEST_F(Io, UdpTwoReceiversAtOnce)
{
    result<std::vector<std::string>> got;

    [](io::executor& e, result<std::vector<std::string>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        udp_pair p = make_pair(e);

        auto receive = [](io::udp_socket& s, std::string& out) -> io::task<void> {
            std::array<std::byte, 16> buffer {};
            std::size_t size = 0;
            io::errc ec = io::errc::ok;
            co_await s.async_recv(buffer, size, ec).with_timeout(5s);
            out = ec == io::errc::ok ? std::string(text(std::span(buffer).first(size))) : std::format("{}", ec);
        };
        std::vector<std::string> r(2);
        auto first = receive(p.server, r[0]).start();
        auto second = receive(p.server, r[1]).start();

        io::errc ec = io::errc::ok;
        co_await p.client.async_send("a" | core::to_bytes, ec);
        co_await p.client.async_send("b" | core::to_bytes, ec);
        co_await first;
        co_await second;
        got.set(r);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<std::string> { "a", "b" }));
}
