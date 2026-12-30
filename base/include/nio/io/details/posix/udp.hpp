#pragma once

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include <netinet/in.h>
#include <sys/socket.h>

#include <nio/core/ip/ipv4.hpp>
#include <nio/core/log.hpp>
#include <nio/io/datagram_batch.hpp>
#include <nio/io/details/posix/listen.hpp>
#include <nio/io/errc.hpp>

// The parts of an IPv4 UDP socket that are the same on every POSIX backend
namespace nio::core::posix::udp
{

// The errno of a datagram socket call as errc. Any error that is not listed concerns one datagram, not the socket
inline io::errc to_errc(int err) noexcept
{
    switch (err) {
        case EAGAIN:
        case EINTR:
            return io::errc::would_block;
        case ECONNREFUSED:
            return io::errc::connection_refused;
        case ENETUNREACH:
        case EHOSTUNREACH:
        case ENETDOWN:
        case EHOSTDOWN:
        case EADDRNOTAVAIL:
            return io::errc::network_unreachable;
        default:
            // errc has no room for it: the log keeps what it was
            NIO_LOG_DEBUG("[udp] unexpected error: {}", std::strerror(err));
            return io::errc::unknown;
    }
}

inline sockaddr_in make_address(core::ipv4 ip, uint16_t port) noexcept
{
    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = ip.as_big_endian();
    return addr;
}

// The error that an ICMP message left in the socket, errc::ok if there is none. It is taken out of the socket
inline io::errc take_socket_error(int fd) noexcept
{
    int err = 0;
    socklen_t len = sizeof(err);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err == 0)
        return io::errc::ok;
    return to_errc(err);
}

/*
sendmmsg() made of single sends, where the system has none. A call is up to io::max_datagram_batch datagrams and
loses an error after some datagrams of the call went out, as sendmmsg() on Linux does; the next call starts with the
datagram that failed. `send_one(datagram)` returns errc
*/
template <typename SendOne>
io::errc send_batch_one_by_one(io::datagram_batch_ref batch, std::size_t& sent, SendOne send_one)
{
    const std::size_t total = batch.count();
    while (sent < total) {
        const std::size_t call_end = std::min(total, sent + io::max_datagram_batch);
        std::size_t i = sent;
        io::errc ec = io::errc::ok;
        for (; i < call_end; ++i) {
            ec = send_one(batch[i]);
            if (ec != io::errc::ok)
                break;
        }
        if (ec != io::errc::ok && i == sent)
            return ec;
        sent = i;
    }
    return io::errc::ok;
}

/*
recvmmsg() made of single receives, where the system has none: up to io::max_datagram_batch datagrams of what is ready
now. An error after some datagrams were taken goes to `later`, for the next operation, as recvmmsg() on Linux leaves
it. `recv_one(buffer, size&)` returns errc
*/
template <typename RecvOne>
io::errc recv_batch_one_by_one(io::datagram_batch_ref batch, io::errc& later, RecvOne recv_one)
{
    const std::size_t n = std::min(batch.count(), io::max_datagram_batch);
    std::size_t received = 0;
    for (std::size_t i = 0; i < n; ++i) {
        std::size_t size = 0;
        const io::errc ec = recv_one(batch[i], size);
        // what is ready now is enough: the first datagram is awaited, the next ones are not
        if (ec == io::errc::would_block && received > 0)
            break;
        if (ec != io::errc::ok && received > 0) {
            later = ec;
            break;
        }
        if (ec != io::errc::ok)
            return ec;
        batch.narrow(i, 0, size);
        ++received;
    }
    batch.truncate(received);
    return io::errc::ok;
}

struct ops
{
    static io::errc bind(int fd, core::ipv4 ip, uint16_t port) noexcept
    {
        const sockaddr_in addr = make_address(ip, port);
        return ::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0 ? io::errc::ok : to_errc(errno);
    }

    // UDP does not exchange anything here: it only sets the peer
    static io::errc connect(int fd, core::ipv4 ip, uint16_t port) noexcept
    {
        const sockaddr_in addr = make_address(ip, port);
        return ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0 ? io::errc::ok : to_errc(errno);
    }

    static uint16_t local_port(int fd) noexcept
    {
        return posix::local_port(fd);
    }

    // UDP takes a datagram whole or not at all
    static io::errc send_one(int fd, std::span<const std::byte> datagram) noexcept
    {
        if (::send(fd, datagram.data(), datagram.size(), MSG_DONTWAIT) >= 0)
            return io::errc::ok;
        return to_errc(errno);
    }

    // A zero-length datagram is a datagram, not the end of the stream
    static io::errc recv_one(int fd, std::span<std::byte> buffer, std::size_t& size) noexcept
    {
        const ssize_t n = ::recv(fd, buffer.data(), buffer.size(), MSG_DONTWAIT);
        if (n < 0)
            return to_errc(errno);
        size = static_cast<std::size_t>(n);
        return io::errc::ok;
    }
};

}
