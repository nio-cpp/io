#pragma once

#include <cstddef>
#include <cstring>

#include <sys/socket.h>
#include <unistd.h>

namespace nio::core::posix
{

/*
The first descriptor passed with a received message (SCM_RIGHTS); the others are closed: the kernel installs every
passed descriptor that fits the control buffer, so a peer that sends several would leak them into the process
*/
template <typename ScopedFd>
ScopedFd take_passed_fd(const msghdr& msg)
{
    ScopedFd first;
    for (const cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr; cmsg = CMSG_NXTHDR(const_cast<msghdr*>(&msg), const_cast<cmsghdr*>(cmsg))) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) {
            continue;
        }
        const std::size_t count = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        for (std::size_t i = 0; i < count; ++i) {
            int fd = -1;
            std::memcpy(&fd, CMSG_DATA(cmsg) + i * sizeof(int), sizeof(int));
            if (!first.has_value()) {
                first = ScopedFd(fd);
            } else {
                ::close(fd);
            }
        }
    }
    return first;
}

}
