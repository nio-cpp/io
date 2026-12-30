#include <algorithm>
#include <iterator>
#include <vector>

#include "gtest/gtest.h"
#include "nio/io/recv_buffer.hpp"

using nio::io::recv_buffer;

namespace
{

void append(recv_buffer& rb, std::size_t n, std::byte first)
{
    auto room = rb.prepare(n);
    ASSERT_GE(room.size(), n);
    for (std::size_t i = 0; i < n; i++)
        room[i] = static_cast<std::byte>(static_cast<unsigned char>(first) + i);
    rb.commit(n);
}

std::vector<std::byte> bytes(recv_buffer& rb)
{
    return { rb.data().begin(), rb.data().end() };
}

std::vector<std::byte> counting(std::size_t first, std::size_t n)
{
    std::vector<std::byte> out(n);
    for (std::size_t i = 0; i < n; i++)
        out[i] = static_cast<std::byte>(static_cast<unsigned char>(first + i));
    return out;
}

}

TEST(RecvBuffer, StartsEmpty)
{
    recv_buffer rb;
    EXPECT_TRUE(rb.empty());
    EXPECT_TRUE(rb.data().empty());
}

TEST(RecvBuffer, InitialBytesAreData)
{
    recv_buffer rb(std::vector<std::byte> { std::byte { 1 }, std::byte { 2 }, std::byte { 3 } });
    EXPECT_EQ(bytes(rb), counting(1, 3));
}

TEST(RecvBuffer, CommitAppendsAfterExistingData)
{
    recv_buffer rb;
    append(rb, 4, std::byte { 10 });
    append(rb, 3, std::byte { 20 });
    std::vector<std::byte> expected = counting(10, 4);
    std::ranges::copy(counting(20, 3), std::back_inserter(expected));
    EXPECT_EQ(bytes(rb), expected);
}

TEST(RecvBuffer, ConsumeMovesStartOnly)
{
    recv_buffer rb;
    append(rb, 10, std::byte { 0 });
    const std::span<std::byte> view = rb.data();
    const std::byte* before = view.data();
    rb.consume(4);
    EXPECT_EQ(rb.data().data(), before + 4);
    EXPECT_EQ(bytes(rb), counting(4, 6));
}

TEST(RecvBuffer, ConsumingEverythingRewinds)
{
    recv_buffer rb;
    append(rb, 100, std::byte { 0 });
    const std::span<std::byte> view = rb.data();
    const std::byte* start = view.data();
    rb.consume(100);
    EXPECT_TRUE(rb.empty());
    auto room = rb.prepare(100);
    EXPECT_EQ(room.data(), start);
    EXPECT_EQ(room.size(), 100u);
}

TEST(RecvBuffer, PrepareCompactsWhenOutOfRoomAtTheEnd)
{
    recv_buffer rb;
    auto room = rb.prepare(64);
    const std::size_t cap = room.size();
    append(rb, cap, std::byte { 0 }); // fills the storage completely
    rb.consume(cap - 5); // 5 bytes left, in the end of the storage
    ASSERT_EQ(rb.data().size(), 5u);

    auto more = rb.prepare(cap - 5); // fits only after the 5 bytes are moved to the front
    EXPECT_EQ(more.size(), cap - 5);
    EXPECT_EQ(bytes(rb), counting(cap - 5, 5));
}

TEST(RecvBuffer, PrepareGrowsAndKeepsTheData)
{
    recv_buffer rb;
    append(rb, 10, std::byte { 0 });
    rb.consume(3);
    auto room = rb.prepare(100000);
    EXPECT_EQ(room.size(), 100000u);
    EXPECT_EQ(bytes(rb), counting(3, 7));
}

TEST(RecvBuffer, CapacityStaysBoundedWhenFramesStraddleReads)
{
    // every round: a partial "frame" is left unconsumed, so the buffer is never empty and never rewinds by itself
    recv_buffer rb;
    std::size_t max_room = 0;
    for (int i = 0; i < 2000; i++) {
        auto room = rb.prepare(8192);
        max_room = std::max(max_room, room.size() + rb.data().size());
        append(rb, 1000, std::byte { 0 });
        rb.consume(rb.data().size() - 500);
    }
    EXPECT_EQ(rb.data().size(), 500u);
    EXPECT_LE(max_room, 4 * 8192u);
}

TEST(RecvBuffer, BigStorageShrinksOnceEmpty)
{
    recv_buffer rb;
    append(rb, 1 << 20, std::byte { 0 });
    rb.consume(1 << 20);

    auto room = rb.prepare(8192);
    EXPECT_EQ(room.size(), recv_buffer::default_keep_capacity);
}

TEST(RecvBuffer, BigStorageShrinksWithTheDataThatFits)
{
    // the stream goes on: the buffer is never empty after the big frame, a part of the next one is always there
    recv_buffer rb;
    append(rb, 1 << 20, std::byte { 0 });
    rb.consume((1 << 20) - 3);

    auto room = rb.prepare(8192);
    EXPECT_EQ(room.size() + rb.data().size(), recv_buffer::default_keep_capacity);
    EXPECT_EQ(bytes(rb), counting((1 << 20) - 3, 3));
}

TEST(RecvBuffer, BigStorageIsKeptWhileTheDataDoesNotFit)
{
    recv_buffer rb;
    append(rb, 1 << 20, std::byte { 0 });
    const std::size_t left = recv_buffer::default_keep_capacity; // over half of it
    rb.consume((1 << 20) - left);

    auto room = rb.prepare(8192);
    EXPECT_EQ(room.size() + rb.data().size(), 1u << 20);
    EXPECT_EQ(bytes(rb), counting((1 << 20) - left, left));
}

TEST(RecvBuffer, KeepCapacityIsSetByTheConstructor)
{
    recv_buffer rb({}, 1024);
    append(rb, 4096, std::byte { 0 });
    rb.consume(4096);

    auto room = rb.prepare(100);
    EXPECT_EQ(room.size(), 1024u);
}

TEST(RecvBuffer, NotCopyableOrMovable)
{
    static_assert(!std::is_copy_constructible_v<recv_buffer>);
    static_assert(!std::is_copy_assignable_v<recv_buffer>);
    static_assert(!std::is_move_constructible_v<recv_buffer>);
    static_assert(!std::is_move_assignable_v<recv_buffer>);
}
