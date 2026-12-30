#pragma once

#include <cstdint>
#include <list>
#include <span>

#include "nio/core/ip/ipv4.hpp"
#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/io/concepts.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/tags.hpp"
#include "nio/io/tasks.hpp"

namespace nio::io
{

struct already_attached_t
{
};
inline constexpr already_attached_t already_attached;

template <operation_based_socket_like BasicSocket>
struct operation_based_socket_impl;

template <operation_based_socket_like BasicSocket>
struct operation_based_socket
{
    using executor = typename BasicSocket::executor;
    using raw_socket_type = typename BasicSocket::raw_socket_type;

    operation_based_socket() = default;
    operation_based_socket(executor& e, BasicSocket basic);
    operation_based_socket(executor& e, raw_socket_type fd);
    operation_based_socket(executor& e, io::already_attached_t, raw_socket_type fd);

    operation_based_socket(operation_based_socket&&) noexcept = default;
    operation_based_socket& operator=(operation_based_socket&&) noexcept = default;

    bool closed() const noexcept;
    void close();

    // Precondition: not default-constructed
    const BasicSocket& basic() const noexcept;

    // Several reads may wait at once: they go in order, and the stream is split between them as it comes
    io::task<void> async_read_some(std::span<std::byte> out_buffer, std::size_t& read, io::errc& ec);

    io::task<void> async_write(std::span<const std::byte> data, std::size_t& writed, io::errc& ec);

    static io::task<operation_based_socket> async_connect(io::tcp_t, executor& e, core::ipv4 ip, uint16_t port, io::errc& ec);

    ~operation_based_socket() = default;

private:
    core::intrusive_ptr<operation_based_socket_impl<BasicSocket>> pimpl_;
};

}

#include "nio/io/base/operation_based/impl/socket.hpp"
