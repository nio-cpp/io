#pragma once

#include <atomic>
#include <chrono>
#include <latch>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include <nio/os/posix/scoped_fd.hpp>

#include "consts.hpp"

using namespace std::chrono;
using namespace nio;

os::posix::scoped_fd connect_unix_socket(const char* socket_path, std::chrono::milliseconds timeout = default_timeout);
os::posix::scoped_fd connect_tcp_socket(const char* address, int port, std::chrono::milliseconds timeout = default_timeout);
std::pair<os::posix::scoped_fd, os::posix::scoped_fd> create_pipe();
std::pair<os::posix::scoped_fd, os::posix::scoped_fd> create_socket_pair();
os::posix::scoped_fd create_refused_connection_socket();

bool write_all(int fd, std::span<const std::byte> data);
bool write_all(int fd, std::string_view data);

void close_with_reset(os::posix::scoped_fd fd);

struct temp_socket_path
{
    temp_socket_path();
    ~temp_socket_path();
    temp_socket_path(const temp_socket_path&) = delete;
    temp_socket_path& operator=(const temp_socket_path&) = delete;

    const std::string& str() const noexcept
    {
        return path_;
    }

private:
    std::string path_;
};
