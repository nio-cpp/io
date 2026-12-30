#pragma once

#include <cstring>

#include <sys/socket.h>
#include <sys/un.h>

#include <nio/core/error.hpp>
#include <nio/core/string/zstring_view.hpp>

namespace nio::core::posix
{

// A path that does not fit sun_path with its zero throws: cut short, it would name another file
inline sockaddr_un unix_address(core::zstring_view path)
{
    sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        throw core::error("Unix socket path `{}` is too long", path);
    }
    std::memcpy(addr.sun_path, path.data(), path.size());
    return addr;
}

}
