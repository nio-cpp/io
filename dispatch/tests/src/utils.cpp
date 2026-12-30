#include "utils.hpp"

#include <thread>

#include <nio/core/memory/bytes.hpp>

bool wait_until(const std::latch& flag, milliseconds timeout, milliseconds interval)
{
    const auto start = steady_clock::now();
    while (!flag.try_wait()) {
        if (steady_clock::now() - start > timeout)
            return false;
        std::this_thread::sleep_for(interval);
    }
    return true;
}

std::vector<std::byte> string_to_bytes(std::string_view str)
{
    auto bytes = str | nio::core::to_bytes;
    return { bytes.begin(), bytes.end() };
}

std::string bytes_to_string(std::span<const std::byte> bytes)
{
    return std::string(bytes | nio::core::to_string_view);
}
