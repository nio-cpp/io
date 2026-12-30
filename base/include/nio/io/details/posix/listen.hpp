#pragma once

#include <cstdint>
#include <cstring>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "nio/core/error.hpp"
#include "nio/core/invariant.hpp"
#include "nio/core/ip/ipv4.hpp"
#include "nio/core/ip/ipv6.hpp"

namespace nio::core::posix
{

template <typename ScopedFd>
void bind_and_listen(ScopedFd& fd, const sockaddr* addr, socklen_t addr_len, core::ipv4 ip, std::uint16_t port)
{
    if (::bind(fd.get(), addr, addr_len) == -1) {
        throw core::error("bind() failed on {}:{}: {}", ip, port, strerror(errno));
    }
    if (::listen(fd.get(), SOMAXCONN) == -1) {
        throw core::error("listen() failed on {}:{}: {}", ip, port, strerror(errno));
    }
}

template <typename ScopedFd>
void bind_and_listen(ScopedFd& fd, const sockaddr* addr, socklen_t addr_len, core::ipv6 ip, std::uint16_t port)
{
    if (::bind(fd.get(), addr, addr_len) == -1) {
        throw core::error("bind() failed on [{}]:{}: {}", ip, port, strerror(errno));
    }
    if (::listen(fd.get(), SOMAXCONN) == -1) {
        throw core::error("listen() failed on [{}]:{}: {}", ip, port, strerror(errno));
    }
}

template <typename MakeSocket>
auto listen_tcp(MakeSocket&& make_socket, core::ipv4 ip, std::uint16_t port)
{
    auto fd = make_socket(AF_INET, SOCK_STREAM);
    if (!fd) {
        throw core::error("socket() failed: {}", strerror(errno));
    }

    int optval = 1;
    if (::setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(optval)) == -1) {
        throw core::error("setsockopt(SO_REUSEADDR) failed on {}:{}: {}", ip, port, strerror(errno));
    }

    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = ip.as_big_endian();
    bind_and_listen(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr), ip, port);
    return fd;
}

template <typename MakeSocket>
auto listen_tcp6(MakeSocket&& make_socket, core::ipv6 ip, std::uint16_t port)
{
    auto fd = make_socket(AF_INET6, SOCK_STREAM);
    if (!fd) {
        throw core::error("socket() failed: {}", strerror(errno));
    }

    int v6only = 1;
    if (::setsockopt(fd.get(), IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only)) == -1) {
        throw core::error("setsockopt(IPV6_V6ONLY) failed on [{}]:{}: {}", ip, port, strerror(errno));
    }

    int optval = 1;
    if (::setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(optval)) == -1) {
        throw core::error("setsockopt(SO_REUSEADDR) failed on [{}]:{}: {}", ip, port, strerror(errno));
    }

    sockaddr_in6 addr {};
    addr.sin6_family = AF_INET6;
    addr.sin6_port = htons(port);
    std::memcpy(&addr.sin6_addr, ip.bytes().data(), ip.bytes().size());
    bind_and_listen(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr), ip, port); //-V641
    return fd;
}

// the one picked for port 0 too
// Precondition: an open IPv4 or IPv6 socket
inline std::uint16_t local_port(int fd) noexcept
{
    sockaddr_storage addr {};
    socklen_t len = sizeof(addr);
    NIO_INVARIANT(::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
    if (addr.ss_family == AF_INET) {
        return ntohs(reinterpret_cast<const sockaddr_in*>(&addr)->sin_port); //-V641
    }
    NIO_INVARIANT(addr.ss_family == AF_INET6);
    return ntohs(reinterpret_cast<const sockaddr_in6*>(&addr)->sin6_port); //-V641
}

}
