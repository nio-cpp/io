#include "nio/kqueue_lib/basic_socket.hpp"

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <sys/socket.h>

#include <nio/core/error.hpp>
#include <nio/io/details/posix/connect.hpp>
#include <nio/io/details/posix/scm_rights.hpp>
#include <nio/io/details/posix/stream.hpp>

#include "nio/kqueue_lib/socket_ops.hpp"

namespace nio::kqueue_lib
{

basic_socket::basic_socket(os::posix::scoped_fd fd)
    : fd_(std::move(fd))
{
    NIO_INVARIANT(fd_.has_value());
    int flags = ::fcntl(fd_.get(), F_GETFL);
    NIO_INVARIANT(flags != -1);
    NIO_INVARIANT(::fcntl(fd_.get(), F_SETFL, flags | O_NONBLOCK) != -1);
    int one = 1;
    // XNU refuses socket options with EINVAL once the connection is shut down both ways (a reset came already)
    sigpipe_off_ = ::setsockopt(fd_.get(), SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) == 0;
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

void basic_socket::recv_some(std::span<std::byte> out, std::size_t& read, io::errc& ec)
{
    const ssize_t n = ::recv(fd_.get(), out.data(), out.size(), MSG_DONTWAIT);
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
            throw core::error("recv() failed: {}", strerror(errno));
    }
}

void basic_socket::peek_some(std::span<std::byte> out, std::size_t& peeked, io::errc& ec)
{
    const ssize_t n = ::recv(fd_.get(), out.data(), out.size(), MSG_DONTWAIT | MSG_PEEK);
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
            throw core::error("recv(MSG_PEEK) failed: {}", strerror(errno));
    }
}

void basic_socket::read_some(std::span<std::byte> out, os::posix::scoped_fd& out_fd, std::size_t& read, io::errc& ec)
{
    alignas(alignof(struct cmsghdr)) unsigned char cmsg_buf[CMSG_SPACE(sizeof(int))];

    iovec iov { out.data(), out.size() };
    msghdr msg {};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cmsg_buf;
    msg.msg_controllen = sizeof(cmsg_buf);

    ssize_t n = ::recvmsg(fd_.get(), &msg, MSG_DONTWAIT);
    if (n == 0) {
        ec = io::errc::connection_closed;
        read = 0;
        return;
    }
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            ec = io::errc::would_block;
            read = 0;
            return;
        }
        if (core::posix::stream::connection_lost(errno)) {
            ec = io::errc::connection_broken;
            read = 0;
            return;
        }
        throw core::error("recvmsg() failed: {}", strerror(errno));
    }
    ec = io::errc::ok;
    read = static_cast<std::size_t>(n);
    out_fd = core::posix::take_passed_fd<os::posix::scoped_fd>(msg);
    // macOS has no MSG_CMSG_CLOEXEC
    if (out_fd.has_value()) {
        ::fcntl(out_fd.get(), F_SETFD, FD_CLOEXEC);
    }
}

// sendmsg() without msg_control is equivalent to send(); SIGPIPE is off on the socket (SO_NOSIGPIPE)
void basic_socket::write_some(std::span<const std::byte> data, std::optional<int> fd_to_send, std::size_t& writed, io::errc& ec)
{
    if (!sigpipe_off_) {
        writed = 0;
        ec = io::errc::connection_broken;
        return;
    }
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

    ssize_t n = ::sendmsg(fd_.get(), &msg, MSG_DONTWAIT);
    writed = 0;
    if (n > 0) {
        writed = static_cast<std::size_t>(n);
        ec = io::errc::ok;
        return;
    }
    if (n == 0) {
        ec = io::errc::connection_closed;
        return;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
        ec = io::errc::would_block;
        return;
    }
    if (core::posix::stream::connection_lost(errno)) {
        ec = io::errc::connection_broken;
        return;
    }
    throw core::error("send() failed: {}", strerror(errno));
}

namespace
{
    // the constructor from a descriptor requires a valid one
    basic_socket wrap_connect_result(os::posix::scoped_fd fd)
    {
        if (!fd) {
            return basic_socket {};
        }
        return basic_socket { std::move(fd) };
    }
}

basic_socket basic_socket::connect(io::tcp_t, core::ipv4 ip, uint16_t port, io::errc& ec)
{
    return wrap_connect_result(core::posix::connect(io::tcp, make_nonblock_socket, ip, port, ec));
}

basic_socket basic_socket::connect(io::tcp6_t, core::ipv6 ip, uint16_t port, io::errc& ec)
{
    return wrap_connect_result(core::posix::connect(io::tcp6, make_nonblock_socket, ip, port, ec));
}

basic_socket basic_socket::connect(io::unix_domain_t, core::zstring_view path, io::errc& ec)
{
    return wrap_connect_result(core::posix::connect(io::unix_domain, make_nonblock_socket, path, ec));
}

void basic_socket::check_connect_result(io::errc& ec)
{
    int so_err = 0;
    socklen_t len = sizeof(so_err);
    if (::getsockopt(fd_.get(), SOL_SOCKET, SO_ERROR, &so_err, &len) == -1) {
        throw core::error("getsockopt(SO_ERROR) failed: {}", strerror(errno));
    }
    ec = so_err != 0 ? io::errc::connection_broken : io::errc::ok;
}

}
