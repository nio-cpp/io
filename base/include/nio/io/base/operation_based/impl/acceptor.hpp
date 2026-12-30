#pragma once

#include <utility>

#include <nio/core/log.hpp>

#include "nio/core/invariant.hpp"
#include "nio/io/base/intrusive_impl.hpp"
#include "nio/io/base/mutex.hpp"
#include "nio/io/base/operation_based/acceptor.hpp"
#include "nio/io/errc.hpp"

namespace nio::io
{

template <operation_based_acceptor_like BasicAcceptor>
struct operation_based_acceptor_impl : io::intrusive_impl<operation_based_acceptor_impl<BasicAcceptor>>
{
    using executor = typename BasicAcceptor::executor;
    using basic_socket_type = typename BasicAcceptor::socket;
    using raw_socket_type = typename BasicAcceptor::raw_socket_type;

    operation_based_acceptor_impl(executor& e, BasicAcceptor basic)
        : e_(e)
        , basic_(std::move(basic))
        , accept_mutex_(e)
    {
    }

    bool closed() const noexcept
    {
        return basic_.closed();
    }

    std::uint16_t local_port() const
    {
        return basic_.local_port();
    }

    io::task<void> accept(raw_socket_type& out_sock, io::errc& ec)
    {
        auto _ = intrusive_from_this();
        auto held = co_await accept_mutex_.acquire(ec);
        if (ec != io::errc::ok) {
            co_return;
        }
        co_await basic_.accept(e_, out_sock, ec);
    }

    io::task<void> accept(operation_based_socket<basic_socket_type>& sock, io::errc& ec)
    {
        auto _ = intrusive_from_this();
        raw_socket_type raw;
        co_await accept(raw, ec);
        if (ec == io::errc::ok)
            sock = operation_based_socket<basic_socket_type> { e_, basic_socket_type { std::move(raw) } };
    }

    void close_impl()
    {
        basic_.close();
        accept_mutex_.cancel_waiting(io::errc::cancelled);
    }

    ~operation_based_acceptor_impl()
    {
        close_impl();
    }

private:
    using io::intrusive_impl<operation_based_acceptor_impl>::intrusive_from_this;

    executor& e_;
    BasicAcceptor basic_;
    io::basic_mutex<executor> accept_mutex_;
};

template <operation_based_acceptor_like BasicAcceptor>
operation_based_acceptor<BasicAcceptor>::operation_based_acceptor(executor& e, BasicAcceptor basic)
    : pimpl_(core::make_intrusive<operation_based_acceptor_impl<BasicAcceptor>>(core::add_ref, e, std::move(basic)))
{
}

template <operation_based_acceptor_like BasicAcceptor>
operation_based_acceptor<BasicAcceptor>::operation_based_acceptor(executor& e, io::tcp_t, std::string address, int port)
    : operation_based_acceptor(e, BasicAcceptor(e, io::tcp, address, port))
{
}

template <operation_based_acceptor_like BasicAcceptor>
std::uint16_t operation_based_acceptor<BasicAcceptor>::local_port() const
{
    NIO_INVARIANT(!closed());
    return pimpl_->local_port();
}

template <operation_based_acceptor_like BasicAcceptor>
bool operation_based_acceptor<BasicAcceptor>::closed() const noexcept
{
    return !pimpl_ || pimpl_->closed();
}

template <operation_based_acceptor_like BasicAcceptor>
void operation_based_acceptor<BasicAcceptor>::close()
{
    if (!closed()) {
        pimpl_->close();
    }
}

template <operation_based_acceptor_like BasicAcceptor>
io::task<void> operation_based_acceptor<BasicAcceptor>::accept(raw_socket_type& out_sock, io::errc& ec)
{
    if (!closed()) {
        co_return co_await pimpl_->accept(out_sock, ec);
    }
    ec = io::errc::connection_closed;
}

template <operation_based_acceptor_like BasicAcceptor>
io::task<void> operation_based_acceptor<BasicAcceptor>::accept(socket& sock, io::errc& ec)
{
    if (!closed()) {
        co_return co_await pimpl_->accept(sock, ec);
    }
    ec = io::errc::connection_closed;
}

}
