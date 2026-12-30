#pragma once

#include <cerrno>
#include <cstring>

#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <nio/core/error.hpp>
#include <nio/core/ip/ipv4.hpp>
#include <nio/core/ip/ipv6.hpp>
#include <nio/core/string/zstring_view.hpp>
#include <nio/io/details/posix/unix_address.hpp>
#include <nio/io/errc.hpp>
#include <nio/io/tags.hpp>

namespace nio::core::posix
{

template <typename MakeSocket>
auto start_connect(MakeSocket&& make_socket, int domain, int type, const sockaddr* addr, socklen_t addr_len, io::errc& ec)
{
    auto fd = make_socket(domain, type);
    if (!fd) {
        throw core::error("socket() failed: {}", strerror(errno));
    }

    int ret = ::connect(fd.get(), addr, addr_len);
    if (ret == -1 && errno != EINPROGRESS) {
        ec = io::errc::connection_broken;
        fd = {};
        return fd;
    }

    ec = ret == 0 ? io::errc::ok : io::errc::would_block;
    return fd;
}

template <typename MakeSocket>
auto connect(io::tcp_t, MakeSocket&& make_socket, core::ipv4 ip, std::uint16_t port, io::errc& ec)
{
    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = ip.as_big_endian();
    return start_connect(make_socket, AF_INET, SOCK_STREAM, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr), ec);
}

template <typename MakeSocket>
auto connect(io::tcp6_t, MakeSocket&& make_socket, core::ipv6 ip, std::uint16_t port, io::errc& ec)
{
    sockaddr_in6 addr {};
    addr.sin6_family = AF_INET6;
    addr.sin6_port = htons(port);
    std::memcpy(&addr.sin6_addr, ip.bytes().data(), ip.bytes().size());
    return start_connect(make_socket, AF_INET6, SOCK_STREAM, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr), ec); //-V641
}

template <typename MakeSocket>
auto connect(io::unix_domain_t, MakeSocket&& make_socket, core::zstring_view path, io::errc& ec)
{
    const sockaddr_un addr = unix_address(path);
    return start_connect(make_socket, AF_UNIX, SOCK_STREAM, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr), ec);
}

}
