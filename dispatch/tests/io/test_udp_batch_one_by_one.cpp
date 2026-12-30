#include <cstddef>
#include <deque>
#include <map>
#include <span>
#include <vector>

#include <gtest/gtest.h>

#include "nio/io/datagram_batch.hpp"
#include "nio/io/details/posix/udp.hpp"

using namespace nio;
namespace udp = nio::core::posix::udp;

namespace
{

struct send_result_t
{
    io::errc ec = io::errc::unknown;
    std::size_t sent = 0;
    std::vector<int> out;

    bool operator==(const send_result_t&) const = default;
};

// `failures`: datagram number -> how many times its send fails
send_result_t send_batch(int count, std::map<int, int> failures, io::errc fail_with = io::errc::connection_refused)
{
    io::datagram_vector batch;
    for (int i = 0; i < count; ++i) {
        batch.append(1)[0] = static_cast<std::byte>(i);
    }
    send_result_t r;
    r.ec = udp::send_batch_one_by_one(batch, r.sent, [&](std::span<const std::byte> datagram) {
        const int id = std::to_integer<int>(datagram[0]);
        if (failures[id] > 0) {
            --failures[id];
            return fail_with;
        }
        r.out.push_back(id);
        return io::errc::ok;
    });
    return r;
}

std::vector<int> numbers(int from, int to)
{
    std::vector<int> v;
    for (int i = from; i < to; ++i) {
        v.push_back(i);
    }
    return v;
}

struct incoming_t
{
    io::errc ec = io::errc::ok;
    std::size_t size = 0;
};

struct recv_result_t
{
    io::errc ec = io::errc::unknown;
    io::errc later = io::errc::ok;
    std::vector<std::size_t> sizes;

    bool operator==(const recv_result_t&) const = default;
};

recv_result_t recv_batch(std::size_t slots, std::deque<incoming_t> incoming)
{
    io::datagram_vector batch;
    for (std::size_t i = 0; i < slots; ++i) {
        batch.append(8);
    }
    recv_result_t r;
    r.ec = udp::recv_batch_one_by_one(batch, r.later, [&](std::span<std::byte>, std::size_t& size) {
        if (incoming.empty())
            return io::errc::would_block;
        const incoming_t next = incoming.front();
        incoming.pop_front();
        size = next.size;
        return next.ec;
    });
    for (std::size_t i = 0; i < batch.count(); ++i) {
        r.sizes.push_back(batch[i].size());
    }
    return r;
}

}

// As sendmmsg() on Linux: an error after some datagrams of the call went out is lost, the next call starts with that
// datagram, and a one-time error is not seen at all
TEST(UdpBatchOneByOne, SendLosesAnErrorAfterSomeWentOut)
{
    EXPECT_EQ(send_batch(10, { { 3, 1 } }), (send_result_t { io::errc::ok, 10, numbers(0, 10) }));
}

TEST(UdpBatchOneByOne, SendPersistentErrorStopsTheBatchAtTheNextCall)
{
    EXPECT_EQ(send_batch(10, { { 3, 2 } }), (send_result_t { io::errc::connection_refused, 3, numbers(0, 3) }));
}

TEST(UdpBatchOneByOne, SendErrorOfTheFirstDatagramIsReported)
{
    EXPECT_EQ(send_batch(10, { { 0, 1 } }), (send_result_t { io::errc::connection_refused, 0, {} }));
}

TEST(UdpBatchOneByOne, SendWouldBlockInTheMiddleKeepsWhatWentOut)
{
    EXPECT_EQ(send_batch(10, { { 3, 2 } }, io::errc::would_block), (send_result_t { io::errc::would_block, 3, numbers(0, 3) }));
}

TEST(UdpBatchOneByOne, SendCallsAreUpToTheBatchLimit)
{
    const int count = static_cast<int>(io::max_datagram_batch) + 10;
    const int first_of_the_second_call = static_cast<int>(io::max_datagram_batch);
    EXPECT_EQ(send_batch(count, { { first_of_the_second_call, 1 } }),
        (send_result_t { io::errc::connection_refused, io::max_datagram_batch, numbers(0, first_of_the_second_call) }));
}

TEST(UdpBatchOneByOne, RecvTakesWhatIsReady)
{
    EXPECT_EQ(recv_batch(8, { { .size = 3 }, { .size = 0 }, { .size = 8 } }),
        (recv_result_t { io::errc::ok, io::errc::ok, { 3, 0, 8 } }));
}

TEST(UdpBatchOneByOne, RecvWouldBlockWhenNothingIsReady)
{
    EXPECT_EQ(recv_batch(8, {}), (recv_result_t { io::errc::would_block, io::errc::ok, { 8, 8, 8, 8, 8, 8, 8, 8 } }));
}

TEST(UdpBatchOneByOne, RecvErrorOfTheFirstDatagramIsReported)
{
    EXPECT_EQ(recv_batch(8, { { .ec = io::errc::connection_refused }, { .size = 3 } }),
        (recv_result_t { io::errc::connection_refused, io::errc::ok, { 8, 8, 8, 8, 8, 8, 8, 8 } }));
}

// As recvmmsg() on Linux: an error after some datagrams were taken does not hide them, it is for the next operation
TEST(UdpBatchOneByOne, RecvErrorAfterReceivedGoesToLater)
{
    EXPECT_EQ(recv_batch(8, { { .size = 3 }, { .ec = io::errc::connection_refused }, { .size = 5 } }),
        (recv_result_t { io::errc::ok, io::errc::connection_refused, { 3 } }));
}

TEST(UdpBatchOneByOne, RecvIsUpToTheBatchLimit)
{
    std::deque<incoming_t> incoming(io::max_datagram_batch + 10, incoming_t { .size = 1 });
    EXPECT_EQ(recv_batch(io::max_datagram_batch + 10, incoming),
        (recv_result_t { io::errc::ok, io::errc::ok, std::vector<std::size_t>(io::max_datagram_batch, 1) }));
}
