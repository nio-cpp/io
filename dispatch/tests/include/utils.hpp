#pragma once

#include <chrono>
#include <cstddef>
#include <latch>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef __APPLE__
// TODO
struct jthread
{
    jthread() = default;

    template <typename F, typename... Args>
    explicit jthread(F&& f, Args&&... args)
        : t_(std::forward<F>(f), std::forward<Args>(args)...)
    {
    }

    jthread(jthread&&) = default;
    jthread& operator=(jthread&& rhs) noexcept
    {
        if (t_.joinable())
            t_.join();
        t_ = std::move(rhs.t_);
        return *this;
    }

    ~jthread()
    {
        if (t_.joinable())
            t_.join();
    }

    void join() { t_.join(); }
    bool joinable() const { return t_.joinable(); }
    std::thread::id get_id() const { return t_.get_id(); }

private:
    std::thread t_;
};
#else
#include <stop_token>
using jthread = std::jthread;
#endif

#include "consts.hpp"

using namespace std::chrono;

bool wait_until(const std::latch& flag, milliseconds timeout = default_timeout, milliseconds interval = default_interval);

std::vector<std::byte> string_to_bytes(std::string_view str);
std::string bytes_to_string(std::span<const std::byte> bytes);
