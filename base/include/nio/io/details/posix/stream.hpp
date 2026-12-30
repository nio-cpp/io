#pragma once

#include <cerrno>

// The errno of a stream socket call that is the same on every POSIX backend
namespace nio::core::posix::stream
{

// The peer reset the connection, stopped answering (retransmits, TCP_USER_TIMEOUT, keepalive) or became unreachable:
// the socket is only good for closing
inline bool connection_lost(int err) noexcept
{
    switch (err) {
        case ECONNRESET:
        case ECONNABORTED:
        case ECONNREFUSED:
        case EPIPE:
        case ENOTCONN:
        case ETIMEDOUT:
        case EHOSTUNREACH:
        case EHOSTDOWN:
        case ENETUNREACH:
        case ENETDOWN:
            return true;
        default:
            return false;
    }
}

// accept(): the process or the system ran out of descriptors or memory
inline bool out_of_resources(int err) noexcept
{
    return err == EMFILE || err == ENFILE || err == ENOBUFS || err == ENOMEM;
}

/*
man 2 accept: Linux passes the network errors pending on the new connection through accept(), the application should
retry as on EAGAIN. Each of them consumes that connection, so the retry cannot spin. EOPNOTSUPP from the same list is left
out: on a socket that is not SOCK_STREAM it would repeat forever
*/
inline bool accept_should_retry(int err) noexcept
{
    switch (err) {
        case EINTR:
        case ECONNABORTED:
        case EPROTO:
        case ENOPROTOOPT:
        case EHOSTDOWN:
        case EHOSTUNREACH:
        case ENETDOWN:
        case ENETUNREACH:
#ifdef ENONET
        case ENONET:
#endif
            return true;
        default:
            return false;
    }
}

}
