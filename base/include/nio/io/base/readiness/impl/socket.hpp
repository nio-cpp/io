#pragma once

#include <algorithm>
#include <optional>
#include <utility>

#include "nio/core/invariant.hpp"
#include "nio/core/scope_exit.hpp"
#include "nio/io/base/readiness/impl/base.hpp"
#include "nio/io/base/readiness/socket.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/shared_waiter.hpp"
#include "nio/io/suspend_and_awaiter.hpp"
#include "nio/io/timer_queue.hpp"

namespace nio::io
{

template <basic_socket_like BasicSocket>
struct readiness_socket_impl : readiness_impl_base<readiness_socket_impl<BasicSocket>, typename BasicSocket::executor>
{
    using base = readiness_impl_base<readiness_socket_impl, typename BasicSocket::executor>;
    using executor = typename BasicSocket::executor;
    using fd_type = typename BasicSocket::fd_type;

    readiness_socket_impl(executor& e, BasicSocket basic)
        : base(e, basic.get_fd())
        , basic_(std::move(basic))
    {
    }

    void close_impl()
    {
        (void) release_fd_impl();
    }

    // Detached before the waiters are woken, so a woken one finds it closed
    fd_type release_fd_impl()
    {
        if (basic_.closed()) {
            return basic_.release_fd();
        }
        fd_watcher_.reset();
        fd_type fd = basic_.release_fd();
        notify_all_later(io::errc::cancelled);
        return fd;
    }

    fd_type release_fd()
    {
        auto _ = intrusive_from_this();
        return release_fd_impl();
    }

    int get_fd()
    {
        return basic_.get_fd();
    }

    bool closed() const noexcept
    {
        return basic_.closed();
    }

    void on_fd_update(io::errc ec)
    {
        auto _ = intrusive_from_this();
        if (ec != io::errc::ok) {
            notify_all(ec);
            return;
        }
        wake_ready();
    }

    io::task<void> async_read_some(std::span<std::byte> out_buffer, fd_type& out_fd, std::size_t& read, io::errc& ec)
    {
        read = 0;
        co_await read_loop(
            [&](io::errc& e) {
                basic_.read_some(out_buffer, out_fd, read, e);
                return true;
            },
            ec);
    }

    io::task<void> async_peek_some(std::span<std::byte> out_buffer, std::size_t& read, io::errc& ec)
    {
        read = 0;
        co_await read_loop(
            [&](io::errc& e) {
                basic_.peek_some(out_buffer, read, e);
                return true;
            },
            ec);
    }

    io::task<void> async_read_exactly(std::span<std::byte> out_buffer, io::errc& ec)
    {
        if (out_buffer.empty()) {
            ec = io::errc::ok;
            co_return;
        }
        co_await read_loop(
            [&](io::errc& e) {
                std::size_t read = 0;
                basic_.recv_some(out_buffer, read, e);
                out_buffer = out_buffer.subspan(read);
                return out_buffer.empty();
            },
            ec);
    }

    // `fd` (Unix domain only) goes with the first bytes written
    io::task<void> async_write(std::span<const std::byte> data, std::optional<int> fd, std::size_t& writed, io::errc& ec)
    {
        NIO_INVARIANT(!fd || !data.empty());
        writed = 0;
        ec = io::errc::ok;
        if (data.empty()) {
            co_return;
        }
        co_await write_loop(
            [&](io::errc& e) {
                std::size_t n = 0;
                basic_.write_some(data, fd, n, e);
                if (e == io::errc::ok) {
                    fd.reset(); // went out with the first bytes; would_block sends nothing, fd included
                }
                writed += n;
                data = data.subspan(n);
                return data.empty();
            },
            writed, ec);
    }

    ~readiness_socket_impl()
    {
        close_impl();
    }

private:
    using base::fd_watcher_;
    using base::intrusive_from_this;
    using base::notify_all;
    using base::notify_all_later;
    using base::read_loop;
    using base::wake_ready;
    using base::write_loop;

    BasicSocket basic_;
};

template <basic_socket_like BasicSocket>
readiness_socket<BasicSocket>::readiness_socket(executor& e, BasicSocket basic)
    : pimpl_(core::make_intrusive<readiness_socket_impl<BasicSocket>>(core::add_ref, e, std::move(basic)))
{
}

template <basic_socket_like BasicSocket>
readiness_socket<BasicSocket>::readiness_socket(executor& e, fd_type fd)
    : readiness_socket(e, BasicSocket(std::move(fd)))
{
}

template <basic_socket_like BasicSocket>
bool readiness_socket<BasicSocket>::closed() const noexcept
{
    return !pimpl_ || pimpl_->closed();
}

template <basic_socket_like BasicSocket>
void readiness_socket<BasicSocket>::close()
{
    if (!closed()) {
        pimpl_->close();
    }
}

template <basic_socket_like BasicSocket>
int readiness_socket<BasicSocket>::get_fd()
{
    if (!closed()) {
        return pimpl_->get_fd();
    }
    return -1;
}

template <basic_socket_like BasicSocket>
auto readiness_socket<BasicSocket>::release_fd()
{
    if (!closed()) {
        return pimpl_->release_fd();
    }
    return fd_type {};
}

template <basic_socket_like BasicSocket>
io::task<void> readiness_socket<BasicSocket>::async_read_some(std::span<std::byte> out_buffer, fd_type& out_fd, std::size_t& read, io::errc& ec)
{
    if (!closed()) {
        co_return co_await pimpl_->async_read_some(out_buffer, out_fd, read, ec);
    }
    ec = io::errc::connection_closed;
    read = 0;
}

template <basic_socket_like BasicSocket>
io::task<void> readiness_socket<BasicSocket>::async_read_some(std::span<std::byte> out_buffer, std::size_t& read, io::errc& ec)
{
    fd_type out_fd;
    co_return co_await async_read_some(out_buffer, out_fd, read, ec);
}

template <basic_socket_like BasicSocket>
io::task<void> readiness_socket<BasicSocket>::async_peek_some(std::span<std::byte> out_buffer, std::size_t& read, io::errc& ec)
{
    if (!closed()) {
        co_return co_await pimpl_->async_peek_some(out_buffer, read, ec);
    }
    ec = io::errc::connection_closed;
    read = 0;
}

template <basic_socket_like BasicSocket>
io::task<void> readiness_socket<BasicSocket>::async_read_exactly(std::span<std::byte> out_buffer, io::errc& ec)
{
    if (!closed()) {
        co_return co_await pimpl_->async_read_exactly(out_buffer, ec);
    }
    ec = io::errc::connection_closed;
}

template <basic_socket_like BasicSocket>
io::task<void> readiness_socket<BasicSocket>::async_write(std::span<const std::byte> data, std::size_t& writed, io::errc& ec)
{
    if (!closed()) {
        co_return co_await pimpl_->async_write(data, std::nullopt, writed, ec);
    }
    ec = io::errc::connection_closed;
    writed = 0;
}

template <basic_socket_like BasicSocket>
io::task<void> readiness_socket<BasicSocket>::async_write(std::span<const std::byte> data, int fd, std::size_t& writed, io::errc& ec)
{
    if (!closed()) {
        co_return co_await pimpl_->async_write(data, fd, writed, ec);
    }
    ec = io::errc::connection_closed;
    writed = 0;
}

template <basic_socket_like BasicSocket>
template <typename StartConnect>
io::task<readiness_socket<BasicSocket>> readiness_socket<BasicSocket>::async_connect_impl(executor& e, StartConnect start, io::errc& ec)
{
    BasicSocket basic = start(ec);
    if (ec == io::errc::ok) {
        co_return readiness_socket { e, std::move(basic) };
    }
    if (ec != io::errc::would_block) {
        co_return readiness_socket {};
    }

    // outlives the watcher and the scope_timer that resume it
    io::task_node node;
    fd_watcher watcher = e.fd_watch(basic.get_fd());

    // the completion and the end of the scope race for the waiter
    auto shared_waiter = io::shared_waiter::make();

    watcher.on_fd_update() = [&e, shared_waiter](io::errc result) mutable {
        shared_waiter.try_schedule(e, result);
    };

    io::scope_timer<executor> scope_timer;
    scope_timer.arm(e, co_await io::this_coro::scope, [&e, shared_waiter](io::cancel_reason_e reason) mutable {
        shared_waiter.try_schedule(e, io::to_errc(reason));
    });

    ec = co_await io::suspend_and_awaiter(node, [&] {
        shared_waiter.set_waiter(&node);
        watcher.set_interest(false, true);
    });
    scope_timer.disarm();

    if (ec != io::errc::ok) {
        co_return readiness_socket {};
    }

    basic.check_connect_result(ec);
    if (ec != io::errc::ok) {
        co_return readiness_socket {};
    }

    watcher.reset();
    ec = io::errc::ok;
    co_return readiness_socket { e, std::move(basic) };
}

template <basic_socket_like BasicSocket>
io::task<readiness_socket<BasicSocket>> readiness_socket<BasicSocket>::async_connect(io::tcp_t, executor& e, core::ipv4 ip, uint16_t port, io::errc& ec)
{
    co_return co_await async_connect_impl(e, [ip, port](io::errc& ec) { return BasicSocket::connect(io::tcp, ip, port, ec); }, ec);
}

template <basic_socket_like BasicSocket>
io::task<readiness_socket<BasicSocket>> readiness_socket<BasicSocket>::async_connect(io::tcp6_t, executor& e, core::ipv6 ip, uint16_t port, io::errc& ec)
{
    co_return co_await async_connect_impl(e, [ip, port](io::errc& ec) { return BasicSocket::connect(io::tcp6, ip, port, ec); }, ec);
}

template <basic_socket_like BasicSocket>
io::task<readiness_socket<BasicSocket>> readiness_socket<BasicSocket>::async_connect(io::unix_domain_t, executor& e, std::string path, io::errc& ec)
{
    co_return co_await async_connect_impl(e, [path = std::move(path)](io::errc& ec) { return BasicSocket::connect(io::unix_domain, path, ec); }, ec);
}

template <basic_socket_like BasicSocket>
io::task<void> readiness_socket<BasicSocket>::reconnect(io::tcp_t, executor& e, core::ipv4 ip, uint16_t port, io::errc& ec)
{
    close();
    readiness_socket fresh = co_await async_connect(io::tcp, e, ip, port, ec);
    if (ec == io::errc::ok) {
        *this = std::move(fresh);
    }
}

template <basic_socket_like BasicSocket>
io::task<void> readiness_socket<BasicSocket>::reconnect(io::tcp6_t, executor& e, core::ipv6 ip, uint16_t port, io::errc& ec)
{
    close();
    readiness_socket fresh = co_await async_connect(io::tcp6, e, ip, port, ec);
    if (ec == io::errc::ok) {
        *this = std::move(fresh);
    }
}

template <basic_socket_like BasicSocket>
io::task<void> readiness_socket<BasicSocket>::reconnect(io::unix_domain_t, executor& e, std::string path, io::errc& ec)
{
    close();
    readiness_socket fresh = co_await async_connect(io::unix_domain, e, std::move(path), ec);
    if (ec == io::errc::ok) {
        *this = std::move(fresh);
    }
}

}
