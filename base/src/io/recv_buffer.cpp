#include <algorithm>
#include <cstring>

#include <nio/io/recv_buffer.hpp>

namespace nio::io
{

recv_buffer::recv_buffer(std::vector<std::byte> received, std::size_t keep_capacity)
    : buf_(std::move(received))
    , end_(buf_.size())
    , keep_capacity_(keep_capacity)
{
}

std::span<std::byte> recv_buffer::prepare(std::size_t min_room)
{
    // once the data and the room asked for fit into half of it, so the smaller storage does not have to grow at once
    if (buf_.size() > keep_capacity_ && end_ - pos_ <= keep_capacity_ / 2 && min_room <= keep_capacity_ / 2) {
        std::vector<std::byte> smaller(keep_capacity_);
        std::copy(buf_.begin() + pos_, buf_.begin() + end_, smaller.begin());
        end_ -= pos_;
        pos_ = 0;
        buf_ = std::move(smaller);
    }

    if (buf_.size() - end_ < min_room) {
        if (pos_ > 0) {
            std::memmove(buf_.data(), buf_.data() + pos_, end_ - pos_);
            end_ -= pos_;
            pos_ = 0;
        }
        if (buf_.size() - end_ < min_room)
            buf_.resize(std::max(buf_.size() * 2, end_ + min_room));
    }
    return { buf_.data() + end_, buf_.size() - end_ };
}

}
