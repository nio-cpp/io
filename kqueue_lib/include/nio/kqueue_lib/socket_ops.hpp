#pragma once

#include <fcntl.h>
#include <sys/socket.h>

#include <nio/core/invariant.hpp>

#include "nio/os/posix/scoped_fd.hpp"

namespace nio::kqueue_lib
{

inline os::posix::scoped_fd make_nonblock_socket(int domain, int type)
{
    int fd = ::socket(domain, type, 0);
    if (fd == -1)
        return {};
    os::posix::scoped_fd sfd(fd);
    int flags = ::fcntl(fd, F_GETFL);
    NIO_INVARIANT(flags != -1);
    NIO_INVARIANT(::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != -1);
    NIO_INVARIANT(::fcntl(fd, F_SETFD, FD_CLOEXEC) != -1);
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    return sfd;
}

} // namespace nio::kqueue_lib
