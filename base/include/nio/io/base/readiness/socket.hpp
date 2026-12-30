#pragma once

#include <cstdint>
#include <list>
#include <span>
#include <string>

#include "nio/core/ip/ipv4.hpp"
#include "nio/core/ip/ipv6.hpp"
#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/io/concepts.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/tags.hpp"
#include "nio/io/tasks.hpp"

namespace nio::io
{

template <basic_socket_like BasicSocket>
struct readiness_socket_impl;

template <basic_socket_like BasicSocket>
struct readiness_socket
{
    using executor = typename BasicSocket::executor;
    using fd_type = typename BasicSocket::fd_type;
    using fd_watcher = typename executor::fd_watcher;

    readiness_socket() = default;
    readiness_socket(executor& e, BasicSocket basic);
    readiness_socket(executor& e, fd_type fd);

    readiness_socket(readiness_socket&&) noexcept = default;
    readiness_socket& operator=(readiness_socket&&) noexcept = default;

    bool closed() const noexcept;
    void close();

    int get_fd();
    auto release_fd();

    // Several reads may wait at once: they go in order, and the stream is split between them as it comes

    // only unix domain socket
    io::task<void> async_read_some(std::span<std::byte> out_buffer, fd_type& out_fd, std::size_t& read, io::errc& ec);
    io::task<void> async_read_some(std::span<std::byte> out_buffer, std::size_t& read, io::errc& ec);

    io::task<void> async_peek_some(std::span<std::byte> out_buffer, std::size_t& peeked, io::errc& ec);

    io::task<void> async_read_exactly(std::span<std::byte> out_buffer, io::errc& ec);

    io::task<void> async_write(std::span<const std::byte> data, std::size_t& writed, io::errc& ec);

    // only unix domain socket; `fd` goes with the first bytes written
    io::task<void> async_write(std::span<const std::byte> data, int fd, std::size_t& writed, io::errc& ec);

    static io::task<readiness_socket> async_connect(io::tcp_t, executor& e, core::ipv4 ip, uint16_t port, io::errc& ec);

    static io::task<readiness_socket> async_connect(io::tcp6_t, executor& e, core::ipv6 ip, uint16_t port, io::errc& ec);

    static io::task<readiness_socket> async_connect(io::unix_domain_t, executor& e, std::string path, io::errc& ec);

    // The pending operations of the old connection end with io::errc::cancelled
    io::task<void> reconnect(io::tcp_t, executor& e, core::ipv4 ip, uint16_t port, io::errc& ec);

    io::task<void> reconnect(io::tcp6_t, executor& e, core::ipv6 ip, uint16_t port, io::errc& ec);

    io::task<void> reconnect(io::unix_domain_t, executor& e, std::string path, io::errc& ec);

    ~readiness_socket() = default;

private:
    template <typename StartConnect>
    static io::task<readiness_socket> async_connect_impl(executor& e, StartConnect start, io::errc& ec);

    core::intrusive_ptr<readiness_socket_impl<BasicSocket>> pimpl_;
};

}

#include "nio/io/base/readiness/impl/socket.hpp"
