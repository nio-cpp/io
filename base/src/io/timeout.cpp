#include "nio/io/timeout.hpp"

namespace nio::io
{

bool deadline_t::is_expired() const noexcept
{
    return value_ <= std::chrono::steady_clock::now();
}

io::timeout_t deadline_t::timeout_left() const noexcept
{
    if (is_never())
        return io::timeout_t::infinity;

    auto now = std::chrono::steady_clock::now();
    if (value_ <= now)
        return io::timeout_t(std::chrono::nanoseconds(0));

    return io::timeout_t(value_ - now);
}

}
