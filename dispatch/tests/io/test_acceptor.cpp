#include <memory>
#include <thread>
#include <vector>

#include <nio/core/ip/ipv4.hpp>
#include <nio/io/acceptor.hpp>
#include <nio/io/cancel_scope.hpp>
#include <nio/io/socket.hpp>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "test_io.hpp"

namespace core = nio::core;

TEST_F(Io, AcceptIntoSocket)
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
        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);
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
        received.set(std::string(reinterpret_cast<char*>(buf.data()), n));
    }(e, port, accept_ec, received);

    [](io::executor& e, std::uint16_t port, result<io::errc>& connect_ec) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::errc ec = io::errc::ok;
        auto client = co_await io::socket::async_connect(io::tcp,
            e, core::ipv4(127, 0, 0, 1), port, ec);
        connect_ec.set(ec);
        if (ec != io::errc::ok)
            co_return;

        std::string_view msg = "hello";
        std::size_t written = 0;
        co_await client.async_write(
            { reinterpret_cast<const std::byte*>(msg.data()), msg.size() }, written, ec);
    }(e, port.get(), connect_ec);

    ASSERT_EQ(accept_ec.get(), io::errc::ok);
    ASSERT_EQ(connect_ec.get(), io::errc::ok);
    ASSERT_EQ(received.get(), "hello");
}

TEST_F(Io, AcceptIntoSocketTimeout)
{
    using namespace std::chrono_literals;

    result<io::errc> accept_ec;

    [](io::executor& e, result<io::errc>& accept_ec) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);

        io::socket client;
        io::errc ec = io::errc::ok;
        co_await acceptor.accept(client, ec).with_timeout(100ms);
        accept_ec.set(ec);
    }(e, accept_ec);

    ASSERT_EQ(accept_ec.get(), io::errc::timeout);
}

// e.stop() and runner.join() must not hang when the woken acceptors close one another
TEST_F(Io, StopWhileAcceptorsCloseOneAnother)
{
    using namespace std::chrono_literals;
    constexpr int decoys_count = 20;

    auto target = std::make_shared<io::acceptor>();
    result<void> created;
    [](io::executor& e, std::shared_ptr<io::acceptor> target, result<void>& created) -> io::bg_task {
        co_await e.jump_to_return_void();
        *target = io::acceptor(e, io::tcp, "127.0.0.1", 0);
        for (int i = 0; i < decoys_count; ++i) {
            [](io::acceptor decoy, std::shared_ptr<io::acceptor> target) -> io::bg_task {
                io::socket sock;
                io::errc ec = io::errc::ok;
                co_await decoy.accept(sock, ec);
                target->close();
            }(io::acceptor(e, io::tcp, "127.0.0.1", 0), target);
        }
        created.set();

        io::socket sock;
        io::errc ec = io::errc::ok;
        co_await target->accept(sock, ec);
    }(e, target, created);

    created.get();
    std::this_thread::sleep_for(50ms); // every accept() reaches its wait
}

TEST_F(Io, AcceptorCloseCancelsTheWaitingAccept)
{
    result<io::errc> accept_ec;
    result<io::errc> after_ec;

    [](io::executor& e, result<io::errc>& accept_ec, result<io::errc>& after_ec) -> io::bg_task {
        co_await e.jump_to_return_void();
        auto acceptor = std::make_shared<io::acceptor>(e, io::tcp, "127.0.0.1", 0);
        [](io::executor& e, std::shared_ptr<io::acceptor> acceptor) -> io::bg_task {
            co_await e.jump_to_return_void();
            acceptor->close();
        }(e, acceptor);

        io::socket sock;
        io::errc ec = io::errc::ok;
        co_await acceptor->accept(sock, ec);
        accept_ec.set(ec);
        co_await acceptor->accept(sock, ec);
        after_ec.set(ec);
    }(e, accept_ec, after_ec);

    EXPECT_EQ(accept_ec.get(), io::errc::cancelled);
    EXPECT_EQ(after_ec.get(), io::errc::connection_closed);
}

TEST_F(Io, TwoAcceptsAtOnce)
{
    using namespace std::chrono_literals;

    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);

        auto accept = [](io::acceptor& acceptor, io::socket& sock, io::errc& ec) -> io::task<void> {
            co_await acceptor.accept(sock, ec).with_timeout(5s);
        };
        auto connect = [](io::executor& e, std::uint16_t port, io::socket& sock, io::errc& ec) -> io::task<void> {
            sock = co_await io::socket::async_connect(io::tcp, e, core::ipv4(127, 0, 0, 1), port, ec).with_timeout(5s);
        };
        std::vector<io::errc> r(4, io::errc::unknown);
        io::socket accepted[2];
        io::socket connected[2];
        auto first = accept(acceptor, accepted[0], r[0]).start();
        auto second = accept(acceptor, accepted[1], r[1]).start();
        co_await connect(e, acceptor.local_port(), connected[0], r[2]);
        co_await connect(e, acceptor.local_port(), connected[1], r[3]);
        co_await first;
        co_await second;
        got.set(r);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<io::errc>(4, io::errc::ok)));
}

TEST_F(Io, AcceptorCloseCancelsAllTheWaitingAccepts)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);

        auto accept = [](io::acceptor& acceptor, io::socket& sock, io::errc& ec) -> io::task<void> {
            co_await acceptor.accept(sock, ec);
        };
        std::vector<io::errc> r(2, io::errc::unknown);
        io::socket accepted[2];
        auto first = accept(acceptor, accepted[0], r[0]).start();
        auto second = accept(acceptor, accepted[1], r[1]).start();
        acceptor.close();
        co_await first;
        co_await second;
        got.set(r);
    }(e, got);

    EXPECT_EQ(got.get(), (std::vector<io::errc>(2, io::errc::cancelled)));
}

TEST_F(Io, AcceptorCloseWakesNobodyFromWithin)
{
    result<std::vector<io::errc>> got;

    [](io::executor& e, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);

        auto accept = [](io::acceptor& acceptor, io::socket& sock, io::errc& ec, bool& done) -> io::task<void> {
            co_await acceptor.accept(sock, ec);
            done = true;
        };
        io::errc accept_ec = io::errc::unknown;
        bool done = false;
        io::socket accepted;
        auto accepting = accept(acceptor, accepted, accept_ec, done).start();
        acceptor.close();
        const io::errc at_close = done ? accept_ec : io::errc::unknown;
        co_await accepting;
        got.set(std::vector<io::errc> { at_close, accept_ec });
    }(e, got);

    // unknown: still waits right after close()
    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::unknown, io::errc::cancelled }));
}
