#include "nio/win_lib/basic_pipe.hpp"

#include <algorithm>
#include <string>
#include <utility>

#include <nio/core/error.hpp>
#include <nio/core/invariant.hpp>

#include "nio/os/win/error_message.hpp"
#include "nio/win_lib/pipe_ops.hpp"

namespace nio::win_lib
{

basic_pipe::basic_pipe(executor& e, os::win::scoped_handle pipe)
    : pipe_(os::win::make_shared_handle(std::move(pipe)))
{
    NIO_INVARIANT(pipe_ && pipe_->has_value());
    if (!e.try_attach_handle(pipe_->get())) {
        throw core::error("Failed to associate the pipe with IOCP: {}", os::win::GetLastErrorAsString());
    }
}

basic_pipe::basic_pipe(os::win::scoped_handle pipe)
    : pipe_(os::win::make_shared_handle(std::move(pipe)))
{
}

basic_pipe::basic_pipe(os::win::shared_handle pipe) noexcept
    : pipe_(std::move(pipe))
{
}

bool basic_pipe::closed() const noexcept
{
    return !pipe_ || !pipe_->has_value();
}

void basic_pipe::close()
{
    if (read_pending_) {
        read_pending_->cancel(io::errc::cancelled);
    }
    if (write_pending_) {
        write_pending_->cancel(io::errc::cancelled);
    }
    read_pending_.reset();
    write_pending_.reset();
    // an operation in flight holds the handle until its completion
    pipe_.reset();
}

io::task<void> basic_pipe::async_read_some(executor& e, std::span<std::byte> buffer, std::size_t& read, io::errc& ec)
{
    read = 0;
    if (closed()) {
        ec = io::errc::cancelled;
        co_return;
    }
    NIO_INVARIANT(!read_pending_);
    auto ovl = e.make_op();
    ovl->handle = pipe_;

    const DWORD size = static_cast<DWORD>(std::min<std::size_t>(buffer.size(), MAXDWORD));
    if (!ReadFile(pipe_->get(), buffer.data(), size, nullptr, ovl->ovl_ptr())) {
        const DWORD error = GetLastError();
        if (error != ERROR_IO_PENDING) {
            ec = pipe_errc(error);
            co_return;
        }
    }

    read_pending_ = ovl;
    co_await e.wait(ovl, ec);
    if (read_pending_.get() == ovl.get()) {
        read_pending_.reset();
    }
    if (ec != io::errc::ok) {
        co_return;
    }

    DWORD transferred = 0;
    if (const int error = ovl->result(transferred)) {
        ec = pipe_errc(static_cast<DWORD>(error));
        co_return;
    }
    read = transferred;
    ec = read == 0 ? io::errc::connection_closed : io::errc::ok;
}

io::task<void> basic_pipe::async_write_some(executor& e, std::span<const std::byte> data, std::size_t& written, io::errc& ec)
{
    written = 0;
    if (closed()) {
        ec = io::errc::cancelled;
        co_return;
    }
    NIO_INVARIANT(!write_pending_);
    auto ovl = e.make_op();
    ovl->handle = pipe_;

    const DWORD size = static_cast<DWORD>(std::min<std::size_t>(data.size(), MAXDWORD));
    if (!WriteFile(pipe_->get(), data.data(), size, nullptr, ovl->ovl_ptr())) {
        const DWORD error = GetLastError();
        if (error != ERROR_IO_PENDING) {
            ec = pipe_errc(error);
            co_return;
        }
    }

    write_pending_ = ovl;
    co_await e.wait(ovl, ec);
    if (write_pending_.get() == ovl.get()) {
        write_pending_.reset();
    }
    if (ec != io::errc::ok) {
        co_return;
    }

    DWORD transferred = 0;
    if (const int error = ovl->result(transferred)) {
        ec = pipe_errc(static_cast<DWORD>(error));
        co_return;
    }
    if (transferred == 0) {
        ec = io::errc::connection_broken;
        co_return;
    }
    written = transferred;
    ec = io::errc::ok;
}

basic_pipe basic_pipe::connect(executor& e, std::string_view name, io::errc& ec)
{
    os::win::scoped_handle pipe(CreateFileA(std::string(name).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
    if (!pipe) {
        ec = pipe_errc(GetLastError());
        return basic_pipe {};
    }
    if (!e.try_attach_handle(pipe.get())) {
        ec = io::errc::unknown;
        return basic_pipe {};
    }
    ec = io::errc::ok;
    return basic_pipe(std::move(pipe));
}

std::optional<unsigned long> basic_pipe::server_process_id() const
{
    ULONG pid = 0;
    if (closed() || !GetNamedPipeServerProcessId(pipe_->get(), &pid)) {
        return std::nullopt;
    }
    return pid;
}

std::optional<unsigned long> basic_pipe::client_process_id() const
{
    ULONG pid = 0;
    if (closed() || !GetNamedPipeClientProcessId(pipe_->get(), &pid)) {
        return std::nullopt;
    }
    return pid;
}

}
