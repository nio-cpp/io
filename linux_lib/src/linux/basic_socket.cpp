#include "nio/linux_lib/basic_socket.hpp"

#include <cstring>
#include <optional>

#include <sys/socket.h>

#include <nio/core/error.hpp>
#include <nio/io/details/posix/connect.hpp>
#include <nio/io/details/posix/scm_rights.hpp>
#include <nio/io/details/posix/stream.hpp>

#include "nio/linux_lib/socket_ops.hpp"

namespace nio::linux_lib
{

basic_socket::basic_socket(os::posix::scoped_fd fd) noexcept
    : fd_(std::move(fd))
{
}

bool basic_socket::closed() const noexcept
{
    return !fd_.has_value();
}

void basic_socket::close()
{
    fd_.reset();
}

int basic_socket::get_fd() const noexcept
{
    return fd_.get();
}

os::posix::scoped_fd basic_socket::release_fd()
{
    return std::move(fd_);
}

void basic_socket::recv_some(std::span<std::byte> out_buffer, std::size_t& read, io::errc& ec)
{
    const ssize_t n = ::recv(fd_.get(), out_buffer.data(), out_buffer.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
    read = 0;

    if (n > 0) {
        read = static_cast<std::size_t>(n);
        return;
    }
    if (n == 0) {
        ec = io::errc::connection_closed;
        return;
    }

    switch (errno) {
        case EAGAIN:
        case EINTR:
            ec = io::errc::would_block;
            return;
        default:
            if (core::posix::stream::connection_lost(errno)) {
                ec = io::errc::connection_broken;
                return;
            }
            throw core::error("failed recv(): {}", strerror(errno));
    }
}

void basic_socket::peek_some(std::span<std::byte> out_buffer, std::size_t& peeked, io::errc& ec)
{
    const ssize_t n = ::recv(fd_.get(), out_buffer.data(), out_buffer.size(), MSG_NOSIGNAL | MSG_DONTWAIT | MSG_PEEK);
    peeked = 0;

    if (n > 0) {
        peeked = static_cast<std::size_t>(n);
        return;
    }
    if (n == 0) {
        ec = io::errc::connection_closed;
        return;
    }

    switch (errno) {
        case EAGAIN:
        case EINTR:
            ec = io::errc::would_block;
            return;
        default:
            if (core::posix::stream::connection_lost(errno)) {
                ec = io::errc::connection_broken;
                return;
            }
            throw core::error("failed recv(MSG_PEEK): {}", strerror(errno));
    }
}

void basic_socket::read_some(std::span<std::byte> out_buffer, os::posix::scoped_fd& out_fd, std::size_t& read, io::errc& ec)
{
    constexpr std::size_t cmsg_size = CMSG_SPACE(sizeof(int));
    constexpr std::size_t cmsg_align = CMSG_ALIGN(sizeof(int));
    alignas(cmsg_align) unsigned char cmsg_buf[cmsg_size];

    msghdr msg {};
    iovec iov { out_buffer.data(), out_buffer.size() };

    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = &cmsg_buf[0];
    msg.msg_controllen = cmsg_size;

    ssize_t n = ::recvmsg(fd_.get(), &msg, MSG_NOSIGNAL | MSG_DONTWAIT | MSG_CMSG_CLOEXEC);

    if (n == 0) {
        ec = io::errc::connection_closed;
        read = 0;
        return;
    } else if (n == -1) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            ec = io::errc::would_block;
            read = 0;
            return;
        } else if (core::posix::stream::connection_lost(errno)) {
            ec = io::errc::connection_broken;
            read = 0;
            return;
        }
        throw core::error("failed recvmsg(). Details: {}", strerror(errno));
    } else {
        ec = io::errc::ok;
        read = (size_t) n;
    }

    out_fd = core::posix::take_passed_fd<os::posix::scoped_fd>(msg);
}

namespace
{
    void map_send_result(ssize_t n, std::size_t& writed, io::errc& ec)
    {
        writed = 0;
        if (n > 0) {
            writed = static_cast<std::size_t>(n);
            ec = io::errc::ok;
        } else if (n == 0) {
            ec = io::errc::connection_closed;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            ec = io::errc::would_block;
        } else if (core::posix::stream::connection_lost(errno)) {
            ec = io::errc::connection_broken;
        } else {
            throw core::error("failed sendmsg(). Details: {}", strerror(errno));
        }
    }
}

// sendmsg() without msg_control is equivalent to send()
void basic_socket::write_some(std::span<const std::byte> data, std::optional<int> fd_to_send, std::size_t& writed, io::errc& ec)
{
    alignas(alignof(cmsghdr)) unsigned char cmsg_buf[CMSG_SPACE(sizeof(int))];

    iovec iov { const_cast<std::byte*>(data.data()), data.size() };

    msghdr msg {};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (fd_to_send) {
        msg.msg_control = cmsg_buf;
        msg.msg_controllen = sizeof(cmsg_buf);

        cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(cmsg), &*fd_to_send, sizeof(int));
    }

    ssize_t n = ::sendmsg(fd_.get(), &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
    map_send_result(n, writed, ec);
}

basic_socket basic_socket::connect(io::tcp_t, core::ipv4 ip, uint16_t port, io::errc& ec)
{
    return basic_socket { core::posix::connect(io::tcp, make_nonblock_socket, ip, port, ec) };
}

basic_socket basic_socket::connect(io::tcp6_t, core::ipv6 ip, uint16_t port, io::errc& ec)
{
    return basic_socket { core::posix::connect(io::tcp6, make_nonblock_socket, ip, port, ec) };
}

basic_socket basic_socket::connect(io::unix_domain_t, core::zstring_view path, io::errc& ec)
{
    return basic_socket { core::posix::connect(io::unix_domain, make_nonblock_socket, path, ec) };
}

void basic_socket::check_connect_result(io::errc& ec)
{
    int so_err = 0;
    socklen_t len = sizeof(so_err);
    if (::getsockopt(fd_.get(), SOL_SOCKET, SO_ERROR, &so_err, &len) == -1) {
        throw core::error("failed getsockopt(SO_ERROR). Details: {}", strerror(errno));
    }
    ec = so_err != 0 ? io::errc::connection_broken : io::errc::ok;
}

}
