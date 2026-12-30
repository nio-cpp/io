#pragma once

#include "nio/io/errc.hpp"
#include "nio/os/win/winsocket.hpp"

namespace nio::win_lib
{

// The ERROR_* code of an operation on a named pipe, at its start or at its completion
inline io::errc pipe_errc(DWORD error) noexcept
{
    switch (error) {
        case ERROR_BROKEN_PIPE:
        case ERROR_PIPE_NOT_CONNECTED:
        case ERROR_NO_DATA:
            return io::errc::connection_closed;
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PIPE_BUSY:
            return io::errc::connection_refused;
        case ERROR_OPERATION_ABORTED:
            return io::errc::cancelled;
        case ERROR_NOT_ENOUGH_MEMORY:
        case ERROR_NO_SYSTEM_RESOURCES:
        case ERROR_TOO_MANY_OPEN_FILES:
            return io::errc::no_resources;
        default:
            return io::errc::unknown;
    }
}

}
