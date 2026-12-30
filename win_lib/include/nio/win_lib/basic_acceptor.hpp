#pragma once

#include <cstdint>

#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/core/string/zstring_view.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/tags.hpp"
#include "nio/io/tasks.hpp"
#include "nio/os/win/scoped_socket.hpp"
#include "nio/win_lib/basic_socket.hpp"
#include "nio/win_lib/executor.hpp"

namespace nio::win_lib
{

struct basic_acceptor
{
    using executor = win_lib::executor;
    using socket = basic_socket;
    using raw_socket_type = os::win::scoped_socket;

    basic_acceptor() = default;
    basic_acceptor(executor& e, io::tcp_t, core::zstring_view address, int port);

    basic_acceptor(basic_acceptor&&) noexcept = default;
    basic_acceptor& operator=(basic_acceptor&&) noexcept = default;

    bool closed() const noexcept;
    void close();
    // Precondition: !closed()
    std::uint16_t local_port() const;
    // NOTE: one accept() at a time
    io::task<void> accept(executor& e, os::win::scoped_socket& out_sock, io::errc& ec);

private:
    os::win::shared_socket sock_;
    core::intrusive_ptr<overlapped_t> pending_;
};

}
