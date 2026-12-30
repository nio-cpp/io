#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

#include "nio/core/invariant.hpp"
#include "nio/core/ip/ipv4.hpp"
#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/io/base/intrusive_impl.hpp"
#include "nio/io/base/mutex.hpp"
#include "nio/io/concepts.hpp"
#include "nio/io/datagram_batch.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/tasks.hpp"

namespace nio::io
{

template <operation_based_udp_socket_like BasicUdpSocket>
struct operation_based_udp_socket_impl : io::intrusive_impl<operation_based_udp_socket_impl<BasicUdpSocket>>
{
    using executor = typename BasicUdpSocket::executor;

    operation_based_udp_socket_impl(executor& e, BasicUdpSocket basic)
        : e_(e)
        , basic_(std::move(basic))
        , read_mutex_(e)
        , write_mutex_(e)
    {
    }

    ~operation_based_udp_socket_impl()
    {
        close_impl();
    }

    BasicUdpSocket& basic() noexcept { return basic_; }
    const BasicUdpSocket& basic() const noexcept { return basic_; }
    bool closed() const noexcept { return basic_.closed(); }

    io::task<void> async_send(std::span<const std::byte> datagram, io::errc& ec)
    {
        auto _ = intrusive_from_this();
        if (take_later_error(ec)) {
            co_return;
        }
        auto held = co_await write_mutex_.acquire(ec);
        if (ec != io::errc::ok) {
            co_return;
        }
        co_await basic_.async_send_one(e_, datagram, ec);
    }

    // A call is up to io::max_datagram_batch datagrams, one after another. As sendmmsg() on Linux, a call loses the
    // error of a datagram after others went out, and the next call starts with that datagram
    io::task<void> async_send(io::datagram_batch_ref batch, std::size_t& sent, io::errc& ec)
    {
        auto _ = intrusive_from_this();
        if (take_later_error(ec)) {
            co_return;
        }
        auto held = co_await write_mutex_.acquire(ec);
        if (ec != io::errc::ok) {
            co_return;
        }
        while (sent < batch.count()) {
            const std::size_t call_start = sent;
            const std::size_t call_end = (std::min) (batch.count(), call_start + io::max_datagram_batch);
            for (; sent < call_end; ++sent) {
                co_await basic_.async_send_one(e_, batch[sent], ec);
                if (ec != io::errc::ok) {
                    break;
                }
            }
            if (ec != io::errc::ok && (sent == call_start || !datagram_error(ec))) {
                co_return; // batch[sent] is the one that failed
            }
            ec = io::errc::ok; // lost, the next call starts with batch[sent]
        }
    }

    io::task<void> async_recv(std::span<std::byte> buffer, std::size_t& size, io::errc& ec)
    {
        auto _ = intrusive_from_this();
        if (take_later_error(ec)) {
            co_return;
        }
        auto held = co_await read_mutex_.acquire(ec);
        if (ec != io::errc::ok) {
            co_return;
        }
        co_await basic_.async_recv_one(e_, buffer, size, ec);
    }

    io::task<void> async_recv(io::datagram_batch_ref batch, io::errc& ec)
    {
        auto _ = intrusive_from_this();
        if (take_later_error(ec)) {
            co_return;
        }
        auto held = co_await read_mutex_.acquire(ec);
        if (ec != io::errc::ok) {
            co_return;
        }
        io::errc later = io::errc::ok;
        co_await basic_.async_recv_batch(e_, batch, ec, later);
        if (later_ == io::errc::ok) {
            later_ = later;
        }
    }

    void close_impl()
    {
        basic_.close();
        read_mutex_.cancel_waiting(io::errc::cancelled);
        write_mutex_.cancel_waiting(io::errc::cancelled);
    }

private:
    using io::intrusive_impl<operation_based_udp_socket_impl>::intrusive_from_this;

    // An error of the datagram; an error of the operation ends the batch at once
    static bool datagram_error(io::errc ec) noexcept
    {
        return ec == io::errc::connection_refused || ec == io::errc::network_unreachable || ec == io::errc::unknown;
    }

    // An error put off for the next operation, as Linux leaves one that came during recvmmsg()
    bool take_later_error(io::errc& ec)
    {
        if (later_ == io::errc::ok) {
            return false;
        }
        ec = std::exchange(later_, io::errc::ok);
        return true;
    }

    executor& e_;
    BasicUdpSocket basic_;
    io::basic_mutex<executor> read_mutex_;
    io::basic_mutex<executor> write_mutex_;
    io::errc later_ = io::errc::ok;
};

template <operation_based_udp_socket_like BasicUdpSocket>
struct operation_based_udp_socket
{
    using executor = typename BasicUdpSocket::executor;
    using impl_ptr = core::intrusive_ptr<operation_based_udp_socket_impl<BasicUdpSocket>>;

    operation_based_udp_socket() = default;
    operation_based_udp_socket(operation_based_udp_socket&&) noexcept = default;
    operation_based_udp_socket& operator=(operation_based_udp_socket&&) noexcept = default;

    static operation_based_udp_socket bind(executor& e, core::ipv4 ip, uint16_t port, io::errc& ec)
    {
        BasicUdpSocket basic = BasicUdpSocket::bind(e, ip, port, ec);
        if (ec != io::errc::ok) {
            return {};
        }
        return operation_based_udp_socket(e, std::move(basic));
    }

    static operation_based_udp_socket connect(executor& e, core::ipv4 ip, uint16_t port, io::errc& ec)
    {
        BasicUdpSocket basic = BasicUdpSocket::connect(e, ip, port, ec);
        if (ec != io::errc::ok) {
            return {};
        }
        return operation_based_udp_socket(e, std::move(basic));
    }

    void connect(core::ipv4 ip, uint16_t port, io::errc& ec)
    {
        if (closed()) {
            ec = io::errc::connection_closed;
            return;
        }
        pimpl_->basic().connect(ip, port, ec);
    }

    bool closed() const noexcept { return !pimpl_ || pimpl_->closed(); }

    void close()
    {
        if (!closed()) {
            pimpl_->close();
        }
    }

    uint16_t local_port() const { return closed() ? 0 : pimpl_->basic().local_port(); }

    io::task<void> async_send(std::span<const std::byte> datagram, io::errc& ec)
    {
        if (closed()) {
            ec = io::errc::connection_closed;
            co_return;
        }
        co_await pimpl_->async_send(datagram, ec);
    }

    io::task<void> async_recv(std::span<std::byte> buffer, std::size_t& size, io::errc& ec)
    {
        size = 0;
        if (closed()) {
            ec = io::errc::connection_closed;
            co_return;
        }
        co_await pimpl_->async_recv(buffer, size, ec);
    }

    io::task<void> async_send(io::datagram_batch_ref batch, std::size_t& sent, io::errc& ec)
    {
        sent = 0;
        if (closed()) {
            ec = io::errc::connection_closed;
            co_return;
        }
        if (batch.count() == 0) {
            ec = io::errc::ok;
            co_return;
        }
        co_await pimpl_->async_send(batch, sent, ec);
    }

    io::task<void> async_recv(io::datagram_batch_ref batch, io::errc& ec)
    {
        if (closed()) {
            ec = io::errc::connection_closed;
            co_return;
        }
        NIO_INVARIANT(batch.count() > 0); // nowhere to put a datagram
        co_await pimpl_->async_recv(batch, ec);
    }

private:
    operation_based_udp_socket(executor& e, BasicUdpSocket basic)
        : pimpl_(core::make_intrusive<operation_based_udp_socket_impl<BasicUdpSocket>>(core::add_ref, e, std::move(basic)))
    {
    }

    impl_ptr pimpl_;
};

}
