#include "nio/win_lib/executor.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <vector>

#include <nio/core/error.hpp>
#include <nio/core/invariant.hpp>
#include <nio/core/log.hpp>
#include <nio/core/string/formatters.hpp>

#include "nio/os/win/error_message.hpp"

namespace nio::win_lib
{

executor::executor()
{
    WSADATA _;
    if (WSAStartup(MAKEWORD(2, 2), &_) != 0) {
        throw core::error("WSAStartup failed: {}", os::win::GetLastErrorAsString());
    }
    iocp_ = os::win::scoped_handle(CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 0));
    if (!iocp_.has_value()) {
        throw core::error("CreateIoCompletionPort failed: {}", os::win::GetLastErrorAsString());
    }
}

void executor::wakeup()
{
    PostQueuedCompletionStatus(iocp_.get(), 0, 0, NULL);
}

void executor::wait_completions(std::optional<std::chrono::nanoseconds> wait)
{
    DWORD timeout_ms = INFINITE;
    if (wait) {
        // rounded up: a timer due in less than a millisecond must not spin the loop with zero waits
        auto ms = std::chrono::ceil<std::chrono::milliseconds>(*wait).count();
        timeout_ms = static_cast<DWORD>(std::min<long long>(ms, INFINITE - 1));
    }

    unsigned long count = 0;

    // a waiter resumed below may run a nested wait_completions()
    std::vector<OVERLAPPED_ENTRY> entries(entries_capacity_);

    bool ok = GetQueuedCompletionStatusEx(iocp_.get(), entries.data(), entries.size(), &count, timeout_ms, FALSE);
    const DWORD last_error = ok ? ERROR_SUCCESS : GetLastError();

    if (!ok) {
        count = 0;
        if (last_error != WAIT_TIMEOUT) {
            throw core::error("poll GetQueuedCompletionStatusEx: {}", os::win::GetLastErrorAsString());
        }
    }

    for (std::size_t i = 0; i < count; i++) {
        // a wakeup packet carries no OVERLAPPED
        if (OVERLAPPED* ovl = entries[i].lpOverlapped) {
            auto& op = static_cast<overlapped_t&>(*ovl);
            complete(op, op.succeeded());
        }
    }

    if (count == entries.size()) {
        entries_capacity_ = entries.size() * 2;
    }
}

executor::~executor()
{
    cancel_all();
    WSACleanup();
}

HANDLE executor::iocp()
{
    return iocp_.get();
}

bool executor::try_attach_socket(SOCKET s) noexcept
{
    return try_attach_handle((HANDLE) s);
}

bool executor::try_attach_handle(HANDLE h) noexcept
{
    return CreateIoCompletionPort(h, iocp_.get(), 0, 0) != NULL;
}

void executor::attach_socket(SOCKET s)
{
    if (!try_attach_socket(s)) {
        throw core::error("Failed to associate socket with IOCP: {}", os::win::GetLastErrorAsString());
    }
}

}
