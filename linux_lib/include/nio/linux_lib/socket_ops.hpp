#pragma once

#include <sys/socket.h>

#include "nio/os/posix/scoped_fd.hpp"

namespace nio::linux_lib
{

using os::posix::scoped_fd;

inline os::posix::scoped_fd make_nonblock_socket(int domain, int type)
{
    return os::posix::scoped_fd(::socket(domain, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
}

}
