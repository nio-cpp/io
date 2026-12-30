#pragma once

#include <utility>

#include "nio/io/base/readiness/acceptor.hpp"
#include "nio/io/base/readiness/impl/base.hpp"
#include "nio/io/errc.hpp"

namespace nio::io
{

template <basic_acceptor_like BasicAcceptor>
struct readiness_acceptor_impl : readiness_impl_base<readiness_acceptor_impl<BasicAcceptor>, typename BasicAcceptor::executor>
{
    using base = readiness_impl_base<readiness_acceptor_impl, typename BasicAcceptor::executor>;
    using executor = typename BasicAcceptor::executor;
    using basic_socket_type = typename BasicAcceptor::socket;
    using fd_type = typename basic_socket_type::fd_type;

    readiness_acceptor_impl(executor& e, BasicAcceptor basic)
        : base(e, basic.get_fd())
        , basic_(std::move(basic))
    {
    }

    // A broken listening descriptor fails the waiting accept()
    void on_fd_update(io::errc ec)
    {
        auto _ = intrusive_from_this();
        if (ec != io::errc::ok) {
            notify_all(ec);
            return;
        }
        if (fd_watcher_.events().broken && !readers_.empty()) {
            notify_all(io::errc::unknown);
            return;
        }
        wake_ready();
    }

    bool closed() const noexcept
    {
        return basic_.closed();
    }

    std::uint16_t local_port() const noexcept
    {
        return basic_.local_port();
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

    io::task<void> accept(fd_type& out_fd, io::errc& ec)
    {
        co_await read_loop(
            [&](io::errc& e) {
                out_fd = basic_.accept_one(e);
                return true;
            },
            ec);
    }

    io::task<void> accept(readiness_socket<basic_socket_type>& sock, io::errc& ec)
    {
        // the nested accept() releases its keepalive on return, and e_ is used after it
        auto _ = intrusive_from_this();
        fd_type fd;
        co_await accept(fd, ec);
        if (ec == io::errc::ok)
            sock = readiness_socket<basic_socket_type> { e_, basic_socket_type { std::move(fd) } };
    }

    ~readiness_acceptor_impl()
    {
        close_impl();
    }

private:
    using base::e_;
    using base::fd_watcher_;
    using base::intrusive_from_this;
    using base::notify_all;
    using base::notify_all_later;
    using base::read_loop;
    using base::readers_;
    using base::wake_ready;

    BasicAcceptor basic_;
};

template <basic_acceptor_like BasicAcceptor>
readiness_acceptor<BasicAcceptor>::readiness_acceptor(executor& e, BasicAcceptor basic)
    : pimpl_(core::make_intrusive<readiness_acceptor_impl<BasicAcceptor>>(core::add_ref, e, std::move(basic)))
{
}

template <basic_acceptor_like BasicAcceptor>
readiness_acceptor<BasicAcceptor>::readiness_acceptor(executor& e, io::unix_domain_t, std::string socket_path)
    : readiness_acceptor(e, BasicAcceptor(io::unix_domain, socket_path))
{
}

template <basic_acceptor_like BasicAcceptor>
readiness_acceptor<BasicAcceptor>::readiness_acceptor(executor& e, io::tcp_t, std::string address, int port)
    : readiness_acceptor(e, BasicAcceptor(io::tcp, address, port))
{
}

template <basic_acceptor_like BasicAcceptor>
readiness_acceptor<BasicAcceptor>::readiness_acceptor(executor& e, io::tcp6_t, core::ipv6 address, int port)
    : readiness_acceptor(e, BasicAcceptor(io::tcp6, address, port))
{
}

template <basic_acceptor_like BasicAcceptor>
bool readiness_acceptor<BasicAcceptor>::closed() const noexcept
{
    return !pimpl_ || pimpl_->closed();
}

template <basic_acceptor_like BasicAcceptor>
std::uint16_t readiness_acceptor<BasicAcceptor>::local_port() const
{
    NIO_INVARIANT(!closed());
    return pimpl_->local_port();
}

template <basic_acceptor_like BasicAcceptor>
void readiness_acceptor<BasicAcceptor>::close()
{
    if (!closed()) {
        pimpl_->close();
    }
}

template <basic_acceptor_like BasicAcceptor>
auto readiness_acceptor<BasicAcceptor>::release_fd()
{
    if (pimpl_) {
        auto ret = pimpl_->release_fd();
        pimpl_.reset();
        return ret;
    }
    return fd_type {};
}

template <basic_acceptor_like BasicAcceptor>
io::task<void> readiness_acceptor<BasicAcceptor>::accept(fd_type& out_fd, io::errc& ec)
{
    if (!closed()) {
        co_return co_await pimpl_->accept(out_fd, ec);
    }
    ec = io::errc::connection_closed;
}

template <basic_acceptor_like BasicAcceptor>
io::task<void> readiness_acceptor<BasicAcceptor>::accept(socket& sock, io::errc& ec)
{
    if (!closed()) {
        co_return co_await pimpl_->accept(sock, ec);
    }
    ec = io::errc::connection_closed;
}

}
