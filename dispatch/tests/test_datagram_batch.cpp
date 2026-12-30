#include <cstddef>
#include <span>
#include <vector>

#include <gtest/gtest.h>

#include "nio/io/datagram_batch.hpp"

using namespace nio::io;

namespace
{

using datagrams_t = std::vector<std::vector<int>>;

datagrams_t datagrams(datagram_batch_ref batch)
{
    datagrams_t result(batch.count());
    for (std::size_t i = 0; i < batch.count(); ++i) {
        for (std::byte value : batch[i]) {
            result[i].push_back(std::to_integer<int>(value));
        }
    }
    return result;
}

void fill(std::span<std::byte> slot, int first)
{
    for (std::size_t i = 0; i < slot.size(); ++i) {
        slot[i] = static_cast<std::byte>(first + static_cast<int>(i));
    }
}

}

TEST(DatagramBatch, VectorKeepsBoundaries)
{
    datagram_vector batch;
    fill(batch.append(3), 1);
    fill(batch.append(5), 10);

    EXPECT_EQ(datagrams(batch), (datagrams_t { { 1, 2, 3 }, { 10, 11, 12, 13, 14 } }));
}

TEST(DatagramBatch, ErasedRefSeesAndChangesTheCallersVector)
{
    datagram_vector batch;
    datagram_batch_ref ref = batch;

    fill(ref.append(4), 1);
    fill(ref.append(6), 10);
    ref[1][0] = std::byte { 9 };
    ref.narrow(1, 0, 2);

    EXPECT_EQ(datagrams(batch), (datagrams_t { { 1, 2, 3, 4 }, { 9, 11 } }));
}

// as a payload decrypted in place, without the header and the tag around it
TEST(DatagramBatch, NarrowToAPartInTheMiddle)
{
    datagram_vector batch;
    fill(batch.append(3), 0);
    fill(batch.append(8), 0);

    datagram_batch_ref ref = batch;
    ref.narrow(1, 2, 4);
    EXPECT_EQ(datagrams(batch), (datagrams_t { { 0, 1, 2 }, { 2, 3, 4, 5 } }));

    ref.narrow(1, 1, 0);
    EXPECT_EQ(datagrams(batch), (datagrams_t { { 0, 1, 2 }, {} }));
}

TEST(DatagramBatch, TruncateDropsTheEmptySlots)
{
    datagram_vector batch;
    datagram_batch_ref ref = batch;
    fill(ref.append(4), 1);
    ref.append(4);
    ref.append(4);

    ref.narrow(0, 0, 2);
    ref.truncate(1);
    EXPECT_EQ(datagrams(batch), (datagrams_t { { 1, 2 } }));

    ref.truncate(0);
    EXPECT_TRUE(batch.empty());
}

TEST(DatagramBatch, ClearKeepsNothingButTheCapacity)
{
    datagram_vector batch;
    const std::span<std::byte> first = batch.append(100);
    const std::byte* storage = first.data();
    batch.clear();

    EXPECT_TRUE(batch.empty());
    EXPECT_EQ(batch.append(100).data(), storage);
}
