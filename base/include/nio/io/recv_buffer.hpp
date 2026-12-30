#pragma once

#include <cstddef>
#include <span>
#include <vector>

#include "nio/core/invariant.hpp"

namespace nio::io
{

// Bytes from the transport not consumed yet, kept contiguous so that frames are parsed in place
struct recv_buffer
{
    // A storage grown past it shrinks back, so a big frame does not pin the memory for the lifetime of the connection
    static constexpr std::size_t default_keep_capacity = 64 * 1024;

    recv_buffer() = default;

    // `received`: bytes that have already arrived
    explicit recv_buffer(std::vector<std::byte> received, std::size_t keep_capacity = default_keep_capacity);

    recv_buffer(recv_buffer&&) = delete;
    recv_buffer& operator=(recv_buffer&&) = delete;

    std::span<std::byte> data() noexcept { return { buf_.data() + pos_, end_ - pos_ }; }

    bool empty() const noexcept { return pos_ == end_; }

    void consume(std::size_t n) noexcept
    {
        NIO_INVARIANT(n <= end_ - pos_);
        pos_ += n;
        if (pos_ == end_)
            pos_ = end_ = 0;
    }

    // NOTE: invalidates the spans from data() and prepare() before it
    std::span<std::byte> prepare(std::size_t min_room);

    void commit(std::size_t n) noexcept
    {
        NIO_INVARIANT(n <= buf_.size() - end_);
        end_ += n;
    }

private:
    std::vector<std::byte> buf_; // its size is the capacity
    std::size_t pos_ = 0;
    std::size_t end_ = 0;
    std::size_t keep_capacity_ = default_keep_capacity;
};

}
