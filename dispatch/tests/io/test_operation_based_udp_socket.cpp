#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "nio/io/base/operation_based/udp_socket.hpp"
#include "test_io.hpp"

using namespace nio;

namespace
{

// What the fake socket does: which datagrams fail and how many times, what goes out
struct script_t
{
    std::map<int, int> failures; // the first byte of a datagram -> how many times its send fails
    io::errc fail_with = io::errc::connection_refused;
    io::errc received_later = io::errc::ok; // the error after the datagrams of a batch receive
    std::vector<int> sent;
};

script_t* script = nullptr;

struct fake_basic_udp_socket
{
    using executor = io::executor;

    static fake_basic_udp_socket bind(executor&, core::ipv4, uint16_t, io::errc& ec)
    {
        ec = io::errc::ok;
        return {};
    }

    static fake_basic_udp_socket connect(executor&, core::ipv4, uint16_t, io::errc& ec)
    {
        ec = io::errc::ok;
        return {};
    }

    void connect(core::ipv4, uint16_t, io::errc& ec) { ec = io::errc::ok; }
    uint16_t local_port() const { return 0; }
    bool closed() const noexcept { return closed_; }
    void close() { closed_ = true; }

    io::task<void> async_send_one(executor&, std::span<const std::byte> datagram, io::errc& ec)
    {
        const int id = std::to_integer<int>(datagram[0]);
        if (script->failures[id] > 0) {
            --script->failures[id];
            ec = script->fail_with;
            co_return;
        }
        script->sent.push_back(id);
        ec = io::errc::ok;
    }

    io::task<void> async_recv_one(executor&, std::span<std::byte>, std::size_t& size, io::errc& ec)
    {
        size = 0;
        ec = io::errc::ok;
        co_return;
    }

    io::task<void> async_recv_batch(executor&, io::datagram_batch_ref batch, io::errc& ec, io::errc& later)
    {
        batch.narrow(0, 0, 0);
        batch.truncate(1);
        later = script->received_later;
        ec = io::errc::ok;
        co_return;
    }

private:
    bool closed_ = false;
};

using socket_t = io::operation_based_udp_socket<fake_basic_udp_socket>;

struct send_result_t
{
    io::errc ec = io::errc::unknown;
    std::size_t sent = 0;
    std::vector<int> out;

    bool operator==(const send_result_t&) const = default;
};

send_result_t send_batch(io::executor& e, script_t& s, int count)
{
    result<send_result_t> got;
    [](io::executor& e, script_t& s, int count, result<send_result_t>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        script = &s;
        io::errc ec = io::errc::ok;
        socket_t sock = socket_t::connect(e, core::ipv4::from_native(0x7F000001), 1, ec);

        io::datagram_vector batch;
        for (int i = 0; i < count; ++i) {
            batch.append(1)[0] = static_cast<std::byte>(i);
        }
        send_result_t r;
        co_await sock.async_send(batch, r.sent, r.ec);
        r.out = s.sent;
        script = nullptr;
        got.set(r);
    }(e, s, count, got);
    return got.get();
}

std::vector<int> numbers(int from, int to)
{
    std::vector<int> v;
    for (int i = from; i < to; ++i) {
        v.push_back(i);
    }
    return v;
}

}

// As sendmmsg() on Linux: an error after some datagrams of the call went out is lost, the next call starts with that
// datagram, and a one-time error is not seen at all
TEST_F(Io, OperationBasedUdpLosesAnErrorAfterSomeWentOut)
{
    script_t s;
    s.failures[3] = 1;
    EXPECT_EQ(send_batch(e, s, 10), (send_result_t { io::errc::ok, 10, numbers(0, 10) }));
}

TEST_F(Io, OperationBasedUdpPersistentErrorStopsTheBatchAtTheNextCall)
{
    script_t s;
    s.failures[3] = 2;
    EXPECT_EQ(send_batch(e, s, 10), (send_result_t { io::errc::connection_refused, 3, numbers(0, 3) }));
}

TEST_F(Io, OperationBasedUdpErrorOfTheFirstDatagramIsReported)
{
    script_t s;
    s.failures[0] = 1;
    EXPECT_EQ(send_batch(e, s, 10), (send_result_t { io::errc::connection_refused, 0, {} }));
}

TEST_F(Io, OperationBasedUdpCallsAreUpToTheBatchLimit)
{
    const int count = static_cast<int>(io::max_datagram_batch) + 10;
    const int first_of_the_second_call = static_cast<int>(io::max_datagram_batch);
    script_t s;
    s.failures[first_of_the_second_call] = 1;
    EXPECT_EQ(send_batch(e, s, count),
        (send_result_t { io::errc::connection_refused, io::max_datagram_batch, numbers(0, first_of_the_second_call) }));
}

// Only the errors of a datagram are lost, not those of the operation
TEST_F(Io, OperationBasedUdpTimeoutIsNotLost)
{
    script_t s;
    s.failures[3] = 1;
    s.fail_with = io::errc::timeout;
    EXPECT_EQ(send_batch(e, s, 10), (send_result_t { io::errc::timeout, 3, numbers(0, 3) }));
}

// As recvmmsg() on Linux: an error after some datagrams were taken goes to the next operation, once
TEST_F(Io, OperationBasedUdpErrorAfterReceivedGoesToTheNextOperation)
{
    result<std::vector<io::errc>> got;
    script_t s;
    s.received_later = io::errc::connection_refused;

    [](io::executor& e, script_t& s, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        script = &s;
        io::errc ec = io::errc::ok;
        socket_t sock = socket_t::connect(e, core::ipv4::from_native(0x7F000001), 1, ec);

        std::vector<io::errc> results;
        io::datagram_vector batch;
        batch.append(8);
        co_await sock.async_recv(batch, ec);
        results.push_back(ec);
        s.received_later = io::errc::ok;

        std::array<std::byte, 8> buffer {};
        std::size_t size = 0;
        co_await sock.async_recv(buffer, size, ec);
        results.push_back(ec);
        co_await sock.async_recv(buffer, size, ec);
        results.push_back(ec);
        script = nullptr;
        got.set(results);
    }(e, s, got);

    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::ok, io::errc::connection_refused, io::errc::ok }));
}
