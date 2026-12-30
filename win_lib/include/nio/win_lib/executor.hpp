#pragma once

#include <chrono>
#include <optional>

#include "nio/io/base/operation_based/executor.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/executor_base.hpp"
#include "nio/os/win/scoped_handle.hpp"
#include "nio/os/win/scoped_socket.hpp"
#include "nio/os/win/shared_handle.hpp"
#include "nio/os/win/shared_socket.hpp"
#include "nio/os/win/winsocket.hpp"

namespace nio::win_lib
{

/*
A pending overlapped operation on `sock` or, for a named pipe, on `handle`. Keeps them alive until it completes, so
CancelIoEx() never gets a handle closed and reused meanwhile
*/
struct overlapped_t : OVERLAPPED, io::completion_op<overlapped_t>
{
    overlapped_t()
        : OVERLAPPED {}
    {
    }

    os::win::shared_socket sock;
    os::win::shared_handle handle;

    OVERLAPPED* ovl_ptr() noexcept
    {
        return this;
    }

    void abort()
    {
        if (sock && sock->has_value()) {
            CancelIoEx((HANDLE) sock->get(), ovl_ptr());
        }
        if (handle && handle->has_value()) {
            CancelIoEx(handle->get(), ovl_ptr());
        }
    }

    /*
    The error of the completion, 0 if none: a WSA error for a socket, an ERROR_* code for a handle. Taken through
    (WSA)GetOverlappedResult(), because OVERLAPPED::Internal holds an NTSTATUS
    */
    int result(DWORD& transferred)
    {
        transferred = 0;
        if (handle) {
            return GetOverlappedResult(handle->get(), ovl_ptr(), &transferred, FALSE) ? 0 : static_cast<int>(GetLastError());
        }
        DWORD flags = 0;
        return WSAGetOverlappedResult((SOCKET) sock->get(), ovl_ptr(), &transferred, FALSE, &flags) ? 0 : WSAGetLastError();
    }

    // The kernel did the operation (STATUS_SUCCESS), whether it was cancelled meanwhile or not
    bool succeeded() const noexcept
    {
        return Internal == 0;
    }
};

struct executor : io::operation_based_executor<executor, overlapped_t>
{
    executor();
    ~executor();

    HANDLE iocp();

    void attach_socket(SOCKET s);
    [[nodiscard]] bool try_attach_socket(SOCKET s) noexcept;
    // A handle opened with FILE_FLAG_OVERLAPPED (a named pipe)
    [[nodiscard]] bool try_attach_handle(HANDLE h) noexcept;

private:
    friend io::executor_base<executor>;
    friend io::operation_based_executor<executor, overlapped_t>;

    void wakeup();
    void wait_completions(std::optional<std::chrono::nanoseconds> wait);

    os::win::scoped_handle iocp_;
    // entries taken by one GetQueuedCompletionStatusEx(), doubled when a batch fills them
    std::size_t entries_capacity_ = 64;
};

}
