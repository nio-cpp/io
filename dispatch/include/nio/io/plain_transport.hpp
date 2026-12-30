#pragma once

#include <span>

#include <nio/io/errc.hpp>
#include <nio/io/socket.hpp>
#include <nio/io/transport.hpp>

namespace nio::io
{

struct plain_transport : transport_base
{
    plain_transport(io::executor& executor, io::socket socket);
    plain_transport(plain_transport&&) = default;
    ~plain_transport();

    io::task<std::size_t> async_read_some(std::span<std::byte> buffer, io::errc& ec);
    io::task<std::size_t> async_write(std::span<const std::byte> data, io::errc& ec);
    // Always succeeds
    io::task<handshake_result> handshake();

    void close();
    bool closed() const noexcept;

private:
    io::socket socket_;
};

io_transport make_plain_transport(io::executor& executor, io::socket socket);

} // namespace nio::io
