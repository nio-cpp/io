#pragma once

#include <utility>

#include <nio/core/log.hpp>

#include "nio/core/invariant.hpp"
#include "nio/io/base/intrusive_impl.hpp"
#include "nio/io/base/mutex.hpp"
#include "nio/io/base/operation_based/socket.hpp"
#include "nio/io/errc.hpp"

namespace nio::io
{

template <operation_based_socket_like BasicSocket>
struct operation_based_socket_impl : io::intrusive_impl<operation_based_socket_impl<BasicSocket>>
{
    using executor = typename BasicSocket::executor;

    operation_based_socket_impl(executor& e, BasicSocket basic)
        : e_(e)
        , basic_(std::move(basic))
        , read_mutex_(e)
        , write_mutex_(e)
    {
    }

    bool closed() const noexcept
    {
        return basic_.closed();
    }

    const BasicSocket& basic() const noexcept
    {
        return basic_;
    }

    io::task<void> async_read_some(std::span<std::byte> out_buffer, std::size_t& read, io::errc& ec)
    {
        auto _ = intrusive_from_this();
        read = 0;

        auto held = co_await read_mutex_.acquire(ec);
        if (ec != io::errc::ok) {
            co_return;
        }
        co_await basic_.async_read_some(e_, out_buffer, read, ec);
    }

    io::task<void> async_write(std::span<const std::byte> data, std::size_t& writed, io::errc& ec)
    {
        auto _ = intrusive_from_this();
        writed = 0;

        auto held = co_await write_mutex_.acquire(ec);
        if (ec != io::errc::ok) {
            co_return;
        }

        while (!data.empty()) {
            std::size_t n = 0;
            co_await basic_.async_write_some(e_, data, n, ec);
            if (ec != io::errc::ok) {
                co_return;
            }
            writed += n;
            data = data.subspan(n);
        }
        ec = io::errc::ok;
    }

    ~operation_based_socket_impl()
    {
        close_impl();
    }

    void close_impl()
    {
        basic_.close();
        read_mutex_.cancel_waiting(io::errc::cancelled);
        write_mutex_.cancel_waiting(io::errc::cancelled);
    }

private:
    using io::intrusive_impl<operation_based_socket_impl>::intrusive_from_this;

    executor& e_;
    BasicSocket basic_;
    io::basic_mutex<executor> read_mutex_;
    io::basic_mutex<executor> write_mutex_;
};

template <operation_based_socket_like BasicSocket>
operation_based_socket<BasicSocket>::operation_based_socket(executor& e, BasicSocket basic)
    : pimpl_(core::make_intrusive<operation_based_socket_impl<BasicSocket>>(core::add_ref, e, std::move(basic)))
{
}

template <operation_based_socket_like BasicSocket>
operation_based_socket<BasicSocket>::operation_based_socket(executor& e, raw_socket_type fd)
    : operation_based_socket(e, BasicSocket(e, std::move(fd)))
{
}

template <operation_based_socket_like BasicSocket>
operation_based_socket<BasicSocket>::operation_based_socket(executor& e, io::already_attached_t, raw_socket_type fd)
    : operation_based_socket(e, BasicSocket(std::move(fd)))
{
}

template <operation_based_socket_like BasicSocket>
bool operation_based_socket<BasicSocket>::closed() const noexcept
{
    return !pimpl_ || pimpl_->closed();
}

template <operation_based_socket_like BasicSocket>
const BasicSocket& operation_based_socket<BasicSocket>::basic() const noexcept
{
    NIO_INVARIANT(pimpl_);
    return pimpl_->basic();
}

template <operation_based_socket_like BasicSocket>
void operation_based_socket<BasicSocket>::close()
{
    if (!closed()) {
        pimpl_->close();
    }
}

template <operation_based_socket_like BasicSocket>
io::task<void> operation_based_socket<BasicSocket>::async_read_some(std::span<std::byte> out_buffer, std::size_t& read, io::errc& ec)
{
    if (!closed()) {
        co_return co_await pimpl_->async_read_some(out_buffer, read, ec);
    }
    ec = io::errc::connection_closed;
    read = 0;
}

template <operation_based_socket_like BasicSocket>
io::task<void> operation_based_socket<BasicSocket>::async_write(std::span<const std::byte> data, std::size_t& writed, io::errc& ec)
{
    if (!closed()) {
        co_return co_await pimpl_->async_write(data, writed, ec);
    }
    ec = io::errc::connection_closed;
    writed = 0;
}

template <operation_based_socket_like BasicSocket>
io::task<operation_based_socket<BasicSocket>> operation_based_socket<BasicSocket>::async_connect(io::tcp_t, executor& e, core::ipv4 ip, uint16_t port, io::errc& ec)
{
    BasicSocket basic = co_await BasicSocket::async_connect(io::tcp, e, ip, port, ec);
    if (ec != io::errc::ok) {
        co_return operation_based_socket {};
    }
    co_return operation_based_socket { e, std::move(basic) };
}

}
