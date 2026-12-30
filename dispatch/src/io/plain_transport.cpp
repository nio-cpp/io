#include "nio/io/plain_transport.hpp"

namespace nio::io
{

plain_transport::plain_transport(io::executor& executor, io::socket socket)
    : transport_base(executor)
    , socket_(std::move(socket))
{
}

plain_transport::~plain_transport()
{
    plain_transport::close();
}

io::task<std::size_t> plain_transport::async_read_some(std::span<std::byte> buffer, io::errc& ec)
{
    if (should_yield())
        co_await executor_.jump_to_return_void();
    std::size_t read = 0;
    co_await socket_.async_read_some(buffer, read, ec);
    co_return read;
}

io::task<std::size_t> plain_transport::async_write(std::span<const std::byte> data, io::errc& ec)
{
    if (should_yield())
        co_await executor_.jump_to_return_void();
    std::size_t written = 0;
    co_await socket_.async_write(data, written, ec);
    co_return written;
}

io::task<handshake_result> plain_transport::handshake()
{
    co_return handshake_result {};
}

void plain_transport::close()
{
    socket_.close();
}

bool plain_transport::closed() const noexcept
{
    return socket_.closed();
}

io_transport make_plain_transport(io::executor& executor, io::socket socket)
{
    return plain_transport(executor, std::move(socket));
}

}
