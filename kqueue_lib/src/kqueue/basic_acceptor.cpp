#include "nio/kqueue_lib/basic_acceptor.hpp"

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <nio/core/error.hpp>
#include <nio/core/invariant.hpp>
#include <nio/core/ip/ipv4.hpp>
#include <nio/io/details/posix/listen.hpp>
#include <nio/io/details/posix/stream.hpp>
#include <nio/io/details/posix/unix_address.hpp>

#include "nio/kqueue_lib/socket_ops.hpp"

namespace nio::kqueue_lib
{

namespace
{
    os::posix::scoped_fd portable_accept(int listen_fd)
    {
        int raw = ::accept(listen_fd, nullptr, nullptr);
        if (raw == -1)
            return {};
        os::posix::scoped_fd fd(raw);
        int flags = ::fcntl(raw, F_GETFL);
        NIO_INVARIANT(flags != -1);
        NIO_INVARIANT(::fcntl(raw, F_SETFL, flags | O_NONBLOCK) != -1);
        NIO_INVARIANT(::fcntl(raw, F_SETFD, FD_CLOEXEC) != -1);
        int one = 1;
        ::setsockopt(raw, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
        return fd;
    }
} // namespace

basic_acceptor::basic_acceptor(os::posix::scoped_fd fd)
    : fd_(std::move(fd))
{
    NIO_INVARIANT(fd_.has_value());
    int flags = ::fcntl(fd_.get(), F_GETFL);
    NIO_INVARIANT(flags != -1);
    NIO_INVARIANT(::fcntl(fd_.get(), F_SETFL, flags | O_NONBLOCK) != -1);
}

basic_acceptor::basic_acceptor(io::tcp_t, std::string_view address, int port)
{
    std::optional<core::ipv4> ip = core::ipv4::parse(address);
    if (!ip) {
        throw core::error("Invalid IPv4 address `{}`", address);
    }
    fd_ = core::posix::listen_tcp(make_nonblock_socket, *ip, static_cast<std::uint16_t>(port));
}

basic_acceptor::basic_acceptor(io::tcp6_t, core::ipv6 address, int port)
{
    fd_ = core::posix::listen_tcp6(make_nonblock_socket, address, static_cast<std::uint16_t>(port));
}

basic_acceptor::basic_acceptor(io::unix_domain_t, core::zstring_view socket_path)
{
    const sockaddr_un addr = core::posix::unix_address(socket_path);
    if (::unlink(socket_path.c_str()) < 0 && errno != ENOENT)
        throw core::error("unlink('{}') failed: {}", socket_path, strerror(errno));

    fd_ = make_nonblock_socket(AF_UNIX, SOCK_STREAM);
    if (!fd_)
        throw core::error("socket() failed for '{}': {}", socket_path, strerror(errno));

    if (::bind(fd_.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == -1)
        throw core::error("bind('{}') failed: {}", socket_path, strerror(errno));

    if (::listen(fd_.get(), SOMAXCONN) == -1)
        throw core::error("listen('{}') failed: {}", socket_path, strerror(errno));

    if (::chmod(socket_path.c_str(), 0660) == -1)
        throw core::error("chmod('{}') failed: {}", socket_path, strerror(errno));
}

bool basic_acceptor::closed() const noexcept
{
    return !fd_.has_value();
}

void basic_acceptor::close()
{
    fd_.reset();
}

int basic_acceptor::get_fd() const noexcept
{
    return fd_.get();
}

std::uint16_t basic_acceptor::local_port() const noexcept
{
    NIO_INVARIANT(!closed());
    return core::posix::local_port(fd_.get());
}

os::posix::scoped_fd basic_acceptor::release_fd()
{
    return std::move(fd_);
}

os::posix::scoped_fd basic_acceptor::accept_one(io::errc& ec)
{
    for (;;) {
        os::posix::scoped_fd fd = portable_accept(fd_.get());
        if (fd.has_value()) {
            ec = io::errc::ok;
            return fd;
        }
        if (core::posix::stream::accept_should_retry(errno))
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            ec = io::errc::would_block;
            return {};
        }
        if (core::posix::stream::out_of_resources(errno)) {
            ec = io::errc::no_resources;
            return {};
        }
        throw core::error("accept() failed: {}", strerror(errno));
    }
}

}
