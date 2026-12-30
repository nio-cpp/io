#pragma once

#include <cstddef>
#include <cstdint>

#include "nio/core/ip/ipv4.hpp"
#include "nio/io/datagram_batch.hpp"
#include "nio/io/details/posix/udp.hpp"
#include "nio/io/errc.hpp"
#include "nio/linux_lib/executor.hpp"
#include "nio/os/posix/scoped_fd.hpp"

namespace nio::linux_lib
{

struct udp_ops : core::posix::udp::ops
{
    using executor = linux_lib::executor;

    static os::posix::scoped_fd open(io::errc& ec);
    static io::errc send_batch(int fd, io::datagram_batch_ref batch, std::size_t& sent);
    static io::errc recv_batch(int fd, io::datagram_batch_ref batch, io::errc& later);

    // poll() reports an error that came back for the socket (ICMP) as POLLERR again and again until it is read
    static bool has_error_event(const io::fd_events& events) { return events.error; }
    static io::errc take_socket_error(int fd);
    static bool has_fatal_event(const io::fd_events& events) { return events.invalid; }
};

}
