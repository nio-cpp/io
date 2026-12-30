#pragma once

#include <cstdint>
#include <optional>
#include <span>

#include "nio/core/ip/ipv4.hpp"
#include "nio/core/ip/ipv6.hpp"
#include "nio/core/string/zstring_view.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/tags.hpp"
#include "nio/linux_lib/executor.hpp"
#include "nio/os/posix/scoped_fd.hpp"

namespace nio::linux_lib
{

using os::posix::scoped_fd;

struct basic_socket
{
    using executor = linux_lib::executor;
    using fd_type = os::posix::scoped_fd;

    basic_socket() = default;
    explicit basic_socket(os::posix::scoped_fd fd) noexcept;

    basic_socket(basic_socket&&) noexcept = default;
    basic_socket& operator=(basic_socket&&) noexcept = default;

    bool closed() const noexcept;
    void close();
    int get_fd() const noexcept;
    os::posix::scoped_fd release_fd();

    // core::error on an unexpected failure of the system
    void recv_some(std::span<std::byte> out_buffer, std::size_t& read, io::errc& ec);
    void peek_some(std::span<std::byte> out_buffer, std::size_t& peeked, io::errc& ec);
    void read_some(std::span<std::byte> out_buffer, os::posix::scoped_fd& out_fd, std::size_t& read, io::errc& ec);
    // NOTE: `fd` goes out with the first bytes written, so the rest is sent without it
    void write_some(std::span<const std::byte> data, std::optional<int> fd, std::size_t& writed, io::errc& ec);

    static basic_socket connect(io::tcp_t, core::ipv4 ip, uint16_t port, io::errc& ec);
    static basic_socket connect(io::tcp6_t, core::ipv6 ip, uint16_t port, io::errc& ec);
    static basic_socket connect(io::unix_domain_t, core::zstring_view path, io::errc& ec);

    void check_connect_result(io::errc& ec);

private:
    os::posix::scoped_fd fd_;
};

}
