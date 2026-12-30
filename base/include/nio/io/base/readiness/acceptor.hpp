#pragma once

#include <cstdint>
#include <string>

#include "nio/core/ip/ipv6.hpp"
#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/io/base/readiness/socket.hpp"
#include "nio/io/concepts.hpp"
#include "nio/io/tags.hpp"
#include "nio/io/tasks.hpp"

namespace nio::io
{

template <basic_acceptor_like BasicAcceptor>
struct readiness_acceptor_impl;

template <basic_acceptor_like BasicAcceptor>
struct readiness_acceptor
{
    using executor = typename BasicAcceptor::executor;
    using basic_socket_type = typename BasicAcceptor::socket;
    using socket = readiness_socket<basic_socket_type>;
    using fd_type = typename basic_socket_type::fd_type;

    readiness_acceptor() = default;
    readiness_acceptor(executor& e, BasicAcceptor basic);

    readiness_acceptor(executor& e, io::unix_domain_t, std::string socket_path);
    readiness_acceptor(executor& e, io::tcp_t, std::string address, int port);
    readiness_acceptor(executor& e, io::tcp6_t, core::ipv6 address, int port);

    readiness_acceptor(readiness_acceptor&&) noexcept = default;
    readiness_acceptor& operator=(readiness_acceptor&&) noexcept = default;

    bool closed() const noexcept;
    void close();
    auto release_fd();
    // Precondition: !closed(), TCP
    std::uint16_t local_port() const;

    io::task<void> accept(fd_type& out_fd, io::errc& ec);
    io::task<void> accept(socket& sock, io::errc& ec);

    ~readiness_acceptor() = default;

private:
    core::intrusive_ptr<readiness_acceptor_impl<BasicAcceptor>> pimpl_;
};

}

#include "nio/io/base/readiness/impl/acceptor.hpp"
