#include "nio/linux_lib/basic_acceptor.hpp"

#include <cstring>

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

#include "nio/linux_lib/socket_ops.hpp"

namespace nio::linux_lib
{

basic_acceptor::basic_acceptor(os::posix::scoped_fd fd) noexcept
    : fd_(std::move(fd))
{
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
    if (::unlink(socket_path.data()) < 0 && errno != ENOENT) {
        throw core::error("Fail unlink '{}', error: '{}'", socket_path.data(), strerror(errno));
    }
    if (access(socket_path.c_str(), F_OK) == 0) {
        throw core::error("Socket path '{}' already exists, refusing to bind over it", socket_path);
    }

    fd_ = os::posix::scoped_fd(::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!fd_) {
        throw core::error("Fail create on `{}`. errno: `{}`, strerror: `{}`", socket_path, errno, strerror(errno));
    }

    if (bind(fd_.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == -1) {
        throw core::error("Fail bind socket on `{}`. errno: `{}`, strerror: `{}`", socket_path, errno, strerror(errno));
    }

    if (::listen(fd_.get(), SOMAXCONN) == -1) {
        throw core::error("Fail listen socket on `{}`. errno: `{}`, strerror: `{}`", socket_path, errno, strerror(errno));
    }

    if (chmod(socket_path.c_str(), 0660) == -1) {
        throw core::error("Fail chmod socket `{}`. errno: `{}`, strerror: `{}`", socket_path, errno, strerror(errno));
    }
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
        os::posix::scoped_fd fd(accept4(fd_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
        if (fd.has_value()) {
            ec = io::errc::ok;
            return fd;
        }
        if (core::posix::stream::accept_should_retry(errno)) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            ec = io::errc::would_block;
            return {};
        }
        if (core::posix::stream::out_of_resources(errno)) {
            ec = io::errc::no_resources;
            return {};
        }
        throw core::error("accept4() failed: {}", strerror(errno));
    }
}

}
