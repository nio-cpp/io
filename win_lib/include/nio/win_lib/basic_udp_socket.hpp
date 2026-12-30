#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "nio/core/ip/ipv4.hpp"
#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/io/datagram_batch.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/tasks.hpp"
#include "nio/win_lib/executor.hpp"

namespace nio::win_lib
{

// A batch is one overlapped call per datagram, because Windows has no sendmmsg/recvmmsg
struct basic_udp_socket
{
    using executor = win_lib::executor;

    basic_udp_socket() = default;
    basic_udp_socket(basic_udp_socket&&) noexcept = default;
    basic_udp_socket& operator=(basic_udp_socket&&) noexcept = default;

    static basic_udp_socket bind(executor& e, core::ipv4 ip, uint16_t port, io::errc& ec);
    static basic_udp_socket connect(executor& e, core::ipv4 ip, uint16_t port, io::errc& ec);
    void connect(core::ipv4 ip, uint16_t port, io::errc& ec);

    bool closed() const noexcept;
    void close();
    uint16_t local_port() const;

    // NOTE: one send at a time
    io::task<void> async_send_one(executor& e, std::span<const std::byte> datagram, io::errc& ec);
    // NOTE: one receive at a time, async_recv_batch() included
    io::task<void> async_recv_one(executor& e, std::span<std::byte> buffer, std::size_t& size, io::errc& ec);
    // `later` is an error that came after some datagrams were taken: it is for the next operation
    io::task<void> async_recv_batch(executor& e, io::datagram_batch_ref batch, io::errc& ec, io::errc& later);

private:
    explicit basic_udp_socket(os::win::shared_socket sock) noexcept;

    SOCKET socket() const noexcept;

    os::win::shared_socket sock_;
    core::intrusive_ptr<overlapped_t> read_pending_;
    core::intrusive_ptr<overlapped_t> write_pending_;
};

}
