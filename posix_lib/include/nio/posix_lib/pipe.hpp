#pragma once

#include <cstring>

#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/executor.hpp"
#include "nio/os/posix/scoped_fd.hpp"

namespace nio::posix_lib
{

struct std_in_t
{
};
struct std_out_t
{
};
inline constexpr std_in_t std_in;
inline constexpr std_out_t std_out;

struct async_pipe_impl;

struct async_pipe
{
    async_pipe();
    async_pipe(io::executor& e, os::posix::scoped_fd fd);
    // the pipe gets a descriptor of its own, so the stream stays open
    async_pipe(io::executor& e, std_in_t);
    async_pipe(io::executor& e, std_out_t);
    async_pipe(async_pipe&&) noexcept;
    async_pipe& operator=(async_pipe&&) noexcept;

    io::task<void> async_read(std::span<std::byte> out_buffer, std::size_t& read, io::errc& ec);
    // writes all of `write_buffer`
    // NOTE: block SIGPIPE (block_thread_sig_pipe() in sig_workaround.hpp): it comes when the readers are gone
    io::task<void> async_write(std::span<const std::byte> write_buffer, std::size_t& write, io::errc& ec);
    ~async_pipe();

    bool closed() const noexcept;

    // may be called twice
    void close();

    /*
    Closes the current descriptor; the pending operations go on with `fd`, and a closed pipe opens again.
    Precondition: not default-constructed
    */
    void replace(os::posix::scoped_fd fd);

private:
    core::intrusive_ptr<async_pipe_impl> pimpl_;
};

}
