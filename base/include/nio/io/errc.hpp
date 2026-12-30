#pragma once

#include <format>
#include <string_view>

#include "nio/core/unreachable.hpp"

namespace nio::io
{

enum struct [[nodiscard]] errc : int
{
    connection_broken = -255,
    would_block,
    connection_closed,
    stopping_executor,
    cancelled,
    timeout,
    /*
    Datagram sockets only, the socket stays usable: the peer's port answered with ICMP "port unreachable"
    (ECONNREFUSED, WSAECONNRESET). It is reported by the first operation after the ICMP arrived, which is not
    necessarily the one that sent the datagram. On Windows only a receive reports it: a send in between goes on as if
    there were no error
    */
    connection_refused,
    // Datagram sockets only, the socket stays usable: no route to the peer or the interface is down
    // (ENETUNREACH, EHOSTUNREACH, ENETDOWN, EHOSTDOWN, EADDRNOTAVAIL)
    network_unreachable,
    unknown,
    /*
    Acceptors only, the acceptor stays usable: out of descriptors or memory (EMFILE, ENFILE, ENOBUFS, ENOMEM; WSAEMFILE,
    WSAENOBUFS). The connection stays in the backlog and the listening socket stays readable, so an accept() right away
    fails the same: retry after a pause or once a connection is closed
    */
    no_resources,
    ok = 0,
};

inline std::string_view to_string(errc ec)
{
#define CASE(X)   \
    case errc::X: \
        return #X

    switch (ec) {
        CASE(connection_broken);
        CASE(would_block);
        CASE(connection_closed);
        CASE(stopping_executor);
        CASE(cancelled);
        CASE(timeout);
        CASE(connection_refused);
        CASE(network_unreachable);
        CASE(ok);
        CASE(unknown);
        CASE(no_resources);
    }

    core::unreachable();
}
#undef CASE

}

namespace std
{

template <>
struct formatter<nio::io::errc> : formatter<std::string_view>
{
    static auto format(nio::io::errc ec, auto& ctx) -> decltype(ctx.out()) { return std::format_to(ctx.out(), "{}", to_string(ec)); }
};

}
