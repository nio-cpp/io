#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string_view>

#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/tasks.hpp"
#include "nio/os/win/scoped_handle.hpp"
#include "nio/os/win/shared_handle.hpp"
#include "nio/win_lib/executor.hpp"

namespace nio::win_lib
{

/*
One end of a local named pipe in byte mode. The server end comes from win_lib::pipe_acceptor, the client end from
connect().
*/
struct basic_pipe
{
    using executor = win_lib::executor;
    using raw_socket_type = os::win::scoped_handle;

    basic_pipe() = default;
    // Associates `pipe` with the IOCP of `e`
    basic_pipe(executor& e, os::win::scoped_handle pipe);
    // `pipe` is associated already
    explicit basic_pipe(os::win::scoped_handle pipe);
    explicit basic_pipe(os::win::shared_handle pipe) noexcept;

    basic_pipe(basic_pipe&&) noexcept = default;
    basic_pipe& operator=(basic_pipe&&) noexcept = default;

    bool closed() const noexcept;
    void close();

    // NOTE: one at a time
    io::task<void> async_read_some(executor& e, std::span<std::byte> buffer, std::size_t& read, io::errc& ec);
    // NOTE: one at a time
    io::task<void> async_write_some(executor& e, std::span<const std::byte> data, std::size_t& written, io::errc& ec);

    /*
    `name` is \\.\pipe\<name> in the code page of the process; connection_refused when nobody listens or every instance
    is busy. The server can identify the client but not impersonate it
    */
    static basic_pipe connect(executor& e, std::string_view name, io::errc& ec);

    // The process of the server end, for the client end: nothing if it is closed or the system does not tell
    std::optional<unsigned long> server_process_id() const;

    // The process of the client end, for the server end: nothing if it is closed or the system does not tell
    std::optional<unsigned long> client_process_id() const;

private:
    os::win::shared_handle pipe_;
    core::intrusive_ptr<overlapped_t> read_pending_;
    core::intrusive_ptr<overlapped_t> write_pending_;
};

}
