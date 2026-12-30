#pragma once

#include <cstdint>
#include <string>

#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/io/base/operation_based/socket.hpp"
#include "nio/io/concepts.hpp"
#include "nio/io/tags.hpp"
#include "nio/io/tasks.hpp"

namespace nio::io
{

template <operation_based_acceptor_like BasicAcceptor>
struct operation_based_acceptor_impl;

template <operation_based_acceptor_like BasicAcceptor>
struct operation_based_acceptor
{
    using executor = typename BasicAcceptor::executor;
    using basic_socket_type = typename BasicAcceptor::socket;
    using socket = operation_based_socket<basic_socket_type>;
    using raw_socket_type = typename BasicAcceptor::raw_socket_type;

    operation_based_acceptor() = default;
    operation_based_acceptor(executor& e, BasicAcceptor basic);
    operation_based_acceptor(executor& e, io::tcp_t, std::string address, int port);

    operation_based_acceptor(operation_based_acceptor&&) noexcept = default;
    operation_based_acceptor& operator=(operation_based_acceptor&&) noexcept = default;

    bool closed() const noexcept;
    void close();
    // Precondition: !closed()
    std::uint16_t local_port() const;

    io::task<void> accept(raw_socket_type& out_sock, io::errc& ec);
    io::task<void> accept(socket& sock, io::errc& ec);

    ~operation_based_acceptor() = default;

private:
    core::intrusive_ptr<operation_based_acceptor_impl<BasicAcceptor>> pimpl_;
};

}

#include "nio/io/base/operation_based/impl/acceptor.hpp"
