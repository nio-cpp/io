#include "nio/linux_lib/udp_ops.hpp"

#include <algorithm>
#include <array>

#include <sys/socket.h>

#include "nio/io/details/posix/udp.hpp"
#include "nio/linux_lib/socket_ops.hpp"

namespace nio::linux_lib
{

os::posix::scoped_fd udp_ops::open(io::errc& ec)
{
    os::posix::scoped_fd fd = make_nonblock_socket(AF_INET, SOCK_DGRAM);
    ec = fd.has_value() ? io::errc::ok : core::posix::udp::to_errc(errno);
    return fd;
}

io::errc udp_ops::send_batch(int fd, io::datagram_batch_ref batch, std::size_t& sent)
{
    const std::size_t total = batch.count();
    while (sent < total) {
        const std::size_t n = std::min(total - sent, io::max_datagram_batch);
        std::array<iovec, io::max_datagram_batch> iov;
        std::array<mmsghdr, io::max_datagram_batch> msgs {};
        for (std::size_t i = 0; i < n; ++i) {
            const std::span<std::byte> datagram = batch[sent + i];
            iov[i] = iovec { .iov_base = datagram.data(), .iov_len = datagram.size() };
            msgs[i].msg_hdr.msg_iov = &iov[i];
            msgs[i].msg_hdr.msg_iovlen = 1;
        }
        // an error after some datagrams of the call went out is lost, the call tells how many went; the next call
        // starts with the datagram that failed, an error that persists stops the batch there
        const int r = ::sendmmsg(fd, msgs.data(), static_cast<unsigned>(n), MSG_NOSIGNAL | MSG_DONTWAIT);
        if (r < 0)
            return core::posix::udp::to_errc(errno);
        sent += static_cast<std::size_t>(r);
    }
    return io::errc::ok;
}

// An error after some datagrams were taken is kept by the system itself for the next call
io::errc udp_ops::recv_batch(int fd, io::datagram_batch_ref batch, io::errc&)
{
    const std::size_t n = std::min(batch.count(), io::max_datagram_batch);
    std::array<iovec, io::max_datagram_batch> iov;
    std::array<mmsghdr, io::max_datagram_batch> msgs {};
    for (std::size_t i = 0; i < n; ++i) {
        const std::span<std::byte> slot = batch[i];
        iov[i] = iovec { .iov_base = slot.data(), .iov_len = slot.size() };
        msgs[i].msg_hdr.msg_iov = &iov[i];
        msgs[i].msg_hdr.msg_iovlen = 1;
    }
    const int r = ::recvmmsg(fd, msgs.data(), static_cast<unsigned>(n), MSG_DONTWAIT, nullptr);
    if (r < 0)
        return core::posix::udp::to_errc(errno);
    const std::size_t received = static_cast<std::size_t>(r);
    for (std::size_t i = 0; i < received; ++i)
        batch.narrow(i, 0, msgs[i].msg_len);
    batch.truncate(received);
    return io::errc::ok;
}

io::errc udp_ops::take_socket_error(int fd)
{
    return core::posix::udp::take_socket_error(fd);
}

}
