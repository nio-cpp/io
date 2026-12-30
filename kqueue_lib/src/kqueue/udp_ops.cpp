#include "nio/kqueue_lib/udp_ops.hpp"

#include <sys/socket.h>

#include "nio/io/details/posix/udp.hpp"
#include "nio/kqueue_lib/socket_ops.hpp"

namespace nio::kqueue_lib
{

os::posix::scoped_fd udp_ops::open(io::errc& ec)
{
    os::posix::scoped_fd fd = make_nonblock_socket(AF_INET, SOCK_DGRAM);
    ec = fd.has_value() ? io::errc::ok : core::posix::udp::to_errc(errno);
    return fd;
}

io::errc udp_ops::send_batch(int fd, io::datagram_batch_ref batch, std::size_t& sent)
{
    return core::posix::udp::send_batch_one_by_one(batch, sent, [fd](std::span<const std::byte> datagram) { return send_one(fd, datagram); });
}

io::errc udp_ops::recv_batch(int fd, io::datagram_batch_ref batch, io::errc& later)
{
    return core::posix::udp::recv_batch_one_by_one(batch, later, [fd](std::span<std::byte> buffer, std::size_t& size) { return recv_one(fd, buffer, size); });
}

}
