#pragma once

#include <cstdint>
#include <string_view>

#include "nio/core/ip/ipv6.hpp"
#include "nio/core/string/zstring_view.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/tags.hpp"
#include "nio/kqueue_lib/basic_socket.hpp"
#include "nio/kqueue_lib/executor.hpp"

namespace nio::kqueue_lib
{

struct basic_acceptor
{
    using executor = kqueue_lib::executor;
    using socket = basic_socket;

    basic_acceptor() = default;
    explicit basic_acceptor(os::posix::scoped_fd fd);
    basic_acceptor(io::tcp_t, std::string_view address, int port);
    basic_acceptor(io::tcp6_t, core::ipv6 address, int port);
    basic_acceptor(io::unix_domain_t, core::zstring_view socket_path);

    basic_acceptor(basic_acceptor&&) noexcept = default;
    basic_acceptor& operator=(basic_acceptor&&) noexcept = default;

    bool closed() const noexcept;
    void close();
    int get_fd() const noexcept;
    os::posix::scoped_fd release_fd();
    // Precondition: !closed(), TCP
    std::uint16_t local_port() const noexcept;

    os::posix::scoped_fd accept_one(io::errc& ec);

private:
    os::posix::scoped_fd fd_;
};

}
