#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <utility>

#include "nio/core/invariant.hpp"
#include "nio/core/ip/ipv4.hpp"
#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/io/base/readiness/impl/base.hpp"
#include "nio/io/concepts.hpp"
#include "nio/io/datagram_batch.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/tasks.hpp"
#include "nio/os/posix/scoped_fd.hpp"

namespace nio::io
{

template <readiness_udp_ops_like Ops>
struct readiness_udp_socket_impl : readiness_impl_base<readiness_udp_socket_impl<Ops>, typename Ops::executor>
{
    using base = readiness_impl_base<readiness_udp_socket_impl, typename Ops::executor>;
    using executor = typename Ops::executor;

    readiness_udp_socket_impl(executor& e, os::posix::scoped_fd fd)
        : base(e, fd.get())
        , fd_(std::move(fd))
    {
    }

    ~readiness_udp_socket_impl()
    {
        close_impl();
    }

    bool closed() const noexcept { return !fd_.has_value(); }
    int fd() const noexcept { return fd_.get(); }

    // An error that goes to the next operation, as Linux leaves one that came during recvmmsg()
    void put_off_error(io::errc ec)
    {
        if (pending_error_ == io::errc::ok) {
            pending_error_ = ec;
        }
    }

    bool take_pending_error(io::errc& ec)
    {
        if (pending_error_ == io::errc::ok) {
            return false;
        }
        ec = std::exchange(pending_error_, io::errc::ok);
        return true;
    }

    // The error is taken out of the socket, so poll() stops reporting it, and goes to the first operation
    void on_fd_update(io::errc ec)
    {
        auto _ = intrusive_from_this();
        if (ec != io::errc::ok) {
            notify_all(ec);
            return;
        }
        if (closed()) {
            return;
        }

        if (Ops::has_fatal_event(fd_watcher_.events())) {
            notify_all(io::errc::connection_broken);
            close_impl();
            return;
        }
        if (Ops::has_error_event(fd_watcher_.events())) {
            pending_error_ = Ops::take_socket_error(fd_.get());
        }

        if (pending_error_ != io::errc::ok) {
            // the waiter wakes up and finds the error in pending_error_
            if (!readers_.empty()) {
                io::task_node* waiter = readers_.pop_front();
                update_interest_events();
                waiter->status = io::errc::ok;
                waiter->task.resume();
            } else if (!que_writers_.empty()) {
                io::task_node* waiter = que_writers_.pop_front();
                update_interest_events();
                waiter->status = io::errc::ok;
                waiter->task.resume();
            }
        }
        wake_ready();
    }

    void close_impl()
    {
        if (closed()) {
            return;
        }
        // detached before the waiters are woken: a woken one that sends or receives again finds the socket closed
        fd_watcher_.reset();
        os::posix::scoped_fd fd = std::move(fd_);
        notify_all_later(io::errc::cancelled);
    }

private:
    using base::fd_watcher_;
    using base::intrusive_from_this;
    using base::notify_all;
    using base::notify_all_later;
    using base::que_writers_;
    using base::readers_;
    using base::update_interest_events;
    using base::wake_ready;

    os::posix::scoped_fd fd_;
    io::errc pending_error_ = io::errc::ok;
};

/*
Errors do not close it: ICMP errors of a connected socket (connection_refused, network_unreachable) go once to the
first operation after they arrived, any other error of a datagram is io::errc::unknown. A datagram longer than the
buffer is cut to it
*/
template <readiness_udp_ops_like Ops>
struct readiness_udp_socket
{
    using executor = typename Ops::executor;
    using impl_ptr = core::intrusive_ptr<readiness_udp_socket_impl<Ops>>;

    readiness_udp_socket() = default;
    readiness_udp_socket(readiness_udp_socket&&) noexcept = default;
    readiness_udp_socket& operator=(readiness_udp_socket&&) noexcept = default;

    // receives from anyone, sends only after connect()
    static readiness_udp_socket bind(executor& e, core::ipv4 ip, uint16_t port, io::errc& ec)
    {
        os::posix::scoped_fd fd = Ops::open(ec);
        if (ec != io::errc::ok)
            return {};
        ec = Ops::bind(fd.get(), ip, port);
        if (ec != io::errc::ok)
            return {};
        return readiness_udp_socket(e, std::move(fd));
    }

    // receives only from ip:port
    static readiness_udp_socket connect(executor& e, core::ipv4 ip, uint16_t port, io::errc& ec)
    {
        os::posix::scoped_fd fd = Ops::open(ec);
        if (ec != io::errc::ok)
            return {};
        ec = Ops::connect(fd.get(), ip, port);
        if (ec != io::errc::ok)
            return {};
        return readiness_udp_socket(e, std::move(fd));
    }

    // for a socket from bind()
    void connect(core::ipv4 ip, uint16_t port, io::errc& ec)
    {
        ec = closed() ? io::errc::connection_closed : Ops::connect(pimpl_->fd(), ip, port);
    }

    bool closed() const noexcept { return !pimpl_ || pimpl_->closed(); }

    void close()
    {
        if (!closed())
            pimpl_->close();
    }

    uint16_t local_port() const { return closed() ? 0 : Ops::local_port(pimpl_->fd()); }

    io::task<void> async_send(std::span<const std::byte> datagram, io::errc& ec)
    {
        if (closed()) {
            ec = io::errc::connection_closed;
            co_return;
        }
        auto impl = pimpl_;
        const std::size_t nothing_sent = 0;
        co_await impl->write_loop(
            [&](io::errc& e) {
                e = Ops::send_one(impl->fd(), datagram);
                return true;
            },
            nothing_sent, ec);
    }

    io::task<void> async_recv(std::span<std::byte> buffer, std::size_t& size, io::errc& ec)
    {
        size = 0;
        if (closed()) {
            ec = io::errc::connection_closed;
            co_return;
        }
        auto impl = pimpl_;
        co_await impl->read_loop(
            [&](io::errc& e) {
                e = Ops::recv_one(impl->fd(), buffer, size);
                return true;
            },
            ec);
    }

    /*
    Stops at the datagram that fails: batch[sent], with its error in ec.
    NOTE: as sendmmsg() on Linux, on every system: an error after some datagrams of the call went out is lost, and the
    next call starts with that datagram
    */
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
        auto impl = pimpl_;
        co_await impl->write_loop(
            [&](io::errc& e) {
                e = Ops::send_batch(impl->fd(), batch, sent);
                return true;
            },
            sent, ec);
    }

    /*
    Takes the datagrams that are ready, narrows each slot to its datagram and drops the unused slots; on an error the
    batch is unchanged. An error after some datagrams were taken goes to the next operation, as recvmmsg() on Linux

        batch.append(max_size);
        batch.append(max_size);
        co_await sock.async_recv(batch, ec); // batch.count() received
    */
    io::task<void> async_recv(io::datagram_batch_ref batch, io::errc& ec)
    {
        if (closed()) {
            ec = io::errc::connection_closed;
            co_return;
        }
        NIO_INVARIANT(batch.count() > 0); // nowhere to put a datagram
        auto impl = pimpl_;
        co_await impl->read_loop(
            [&](io::errc& e) {
                io::errc later = io::errc::ok;
                e = Ops::recv_batch(impl->fd(), batch, later);
                if (later != io::errc::ok) {
                    impl->put_off_error(later);
                }
                return true;
            },
            ec);
    }

private:
    readiness_udp_socket(executor& e, os::posix::scoped_fd fd)
        : pimpl_(core::make_intrusive<readiness_udp_socket_impl<Ops>>(core::add_ref, e, std::move(fd)))
    {
    }

    impl_ptr pimpl_;
};

}
