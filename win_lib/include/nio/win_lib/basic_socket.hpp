#pragma once

#include <cstdint>
#include <span>

#include "nio/core/ip/ipv4.hpp"
#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/tags.hpp"
#include "nio/io/tasks.hpp"
#include "nio/os/win/scoped_socket.hpp"
#include "nio/os/win/shared_socket.hpp"
#include "nio/win_lib/executor.hpp"

namespace nio::win_lib
{

struct basic_socket
{
    using executor = win_lib::executor;
    using raw_socket_type = os::win::scoped_socket;

    basic_socket() = default;
    // Associates `sock` with the IOCP of `e`
    basic_socket(executor& e, os::win::scoped_socket sock);
    // `sock` is associated already
    explicit basic_socket(os::win::scoped_socket sock);
    explicit basic_socket(os::win::shared_socket sock) noexcept;

    basic_socket(basic_socket&&) noexcept = default;
    basic_socket& operator=(basic_socket&&) noexcept = default;

    bool closed() const noexcept;

    void close();

    // NOTE: one at a time
    io::task<void> async_read_some(executor& e, std::span<std::byte> out_buffer, std::size_t& read, io::errc& ec);
    // NOTE: one at a time
    io::task<void> async_write_some(executor& e, std::span<const std::byte> data, std::size_t& writed, io::errc& ec);

    static io::task<basic_socket> async_connect(io::tcp_t, executor& e, core::ipv4 ip, uint16_t port, io::errc& ec);

private:
    os::win::shared_socket sock_;
    core::intrusive_ptr<overlapped_t> read_pending_;
    core::intrusive_ptr<overlapped_t> write_pending_;
};

}
