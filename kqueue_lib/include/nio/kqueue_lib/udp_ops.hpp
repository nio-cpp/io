#pragma once

#include <cstddef>
#include <cstdint>

#include "nio/core/ip/ipv4.hpp"
#include "nio/io/datagram_batch.hpp"
#include "nio/io/details/posix/udp.hpp"
#include "nio/io/errc.hpp"
#include "nio/kqueue_lib/executor.hpp"
#include "nio/os/posix/scoped_fd.hpp"

namespace nio::kqueue_lib
{

// macOS has no public sendmmsg()/recvmmsg(), so a batch is a loop of single calls
struct udp_ops : core::posix::udp::ops
{
    using executor = kqueue_lib::executor;

    static os::posix::scoped_fd open(io::errc& ec);
    static io::errc send_batch(int fd, io::datagram_batch_ref batch, std::size_t& sent);
    static io::errc recv_batch(int fd, io::datagram_batch_ref batch, io::errc& later);

    // kqueue makes a socket with an error pending readable and writable, so the operation that wakes up gets the
    // error from its own system call, there is nothing to take beforehand
    static bool has_error_event(const io::fd_events&) { return false; }
    static io::errc take_socket_error(int) { return io::errc::ok; }
    static bool has_fatal_event(const io::fd_events&) { return false; }
};

}
