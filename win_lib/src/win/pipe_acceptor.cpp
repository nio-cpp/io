#include "nio/win_lib/pipe_acceptor.hpp"

#include <utility>

#include <nio/core/error.hpp>
#include <nio/core/invariant.hpp>
#include <nio/core/log.hpp>

#include <sddl.h>

#include "nio/os/win/error_message.hpp"
#include "nio/win_lib/pipe_ops.hpp"

namespace nio::win_lib
{

namespace
{
    // The buffers of the kernel for an instance: only a hint, the pipe grows them as needed
    constexpr DWORD buffer_size = 64 * 1024;
}

void pipe_acceptor::local_free::operator()(void* p) const noexcept
{
    LocalFree(p);
}

pipe_acceptor::pipe_acceptor(executor& e, std::string name, std::string_view sddl)
    : e_(e)
    , name_(std::move(name))
{
    if (!sddl.empty()) {
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorA(std::string(sddl).c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
            throw core::error("Invalid security descriptor of the pipe `{}`: {}", name_, os::win::GetLastErrorAsString());
        }
        security_.reset(descriptor);
    }
    io::errc ec = io::errc::ok;
    next_ = create_instance(true, ec);
    if (!next_) {
        throw core::error("Failed to create the pipe `{}`: {}", name_, os::win::GetLastErrorAsString());
    }
}

pipe_acceptor::~pipe_acceptor()
{
    close();
}

bool pipe_acceptor::closed() const noexcept
{
    return closed_;
}

void pipe_acceptor::close()
{
    closed_ = true;
    if (pending_) {
        pending_->cancel(io::errc::cancelled);
    }
    pending_.reset();
    next_.reset();
}

os::win::shared_handle pipe_acceptor::create_instance(bool first, io::errc& ec)
{
    SECURITY_ATTRIBUTES attributes {
        .nLength = sizeof(SECURITY_ATTRIBUTES),
        .lpSecurityDescriptor = security_.get(),
        .bInheritHandle = FALSE,
    };
    const DWORD open_mode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
    const DWORD pipe_mode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;
    os::win::scoped_handle pipe(CreateNamedPipeA(name_.c_str(), open_mode, pipe_mode, PIPE_UNLIMITED_INSTANCES, buffer_size, buffer_size, 0,
        security_ ? &attributes : nullptr));
    if (!pipe) {
        ec = pipe_errc(GetLastError());
        return {};
    }
    if (!e_.try_attach_handle(pipe.get())) {
        ec = io::errc::unknown;
        return {};
    }
    ec = io::errc::ok;
    return os::win::make_shared_handle(std::move(pipe));
}

io::task<void> pipe_acceptor::accept(io::named_pipe& out, io::errc& ec)
{
    NIO_INVARIANT(!pending_);
    os::win::shared_handle instance;
    for (;;) {
        // a retry comes after a resume, the acceptor may have been closed in between
        if (closed_) {
            ec = io::errc::connection_closed;
            co_return;
        }
        if (!next_) {
            next_ = create_instance(false, ec);
            if (!next_) {
                co_return;
            }
        }
        instance = next_;

        auto ovl = e_.make_op();
        ovl->handle = instance;
        if (!ConnectNamedPipe(instance->get(), ovl->ovl_ptr())) {
            const DWORD error = GetLastError();
            // the client came between CreateNamedPipe and ConnectNamedPipe: connected, no completion is queued
            if (error == ERROR_PIPE_CONNECTED) {
                break;
            }
            // the client came and went: the instance is reused for the next one
            if (error == ERROR_NO_DATA) {
                DisconnectNamedPipe(instance->get());
                continue;
            }
            if (error != ERROR_IO_PENDING) {
                next_.reset();
                ec = pipe_errc(error);
                co_return;
            }
        }

        pending_ = ovl;
        co_await e_.wait(ovl, ec);
        if (pending_.get() == ovl.get()) {
            pending_.reset();
        }
        if (ec != io::errc::ok) {
            // cancelled: a fresh instance for the next accept()
            if (next_.get() == instance.get()) {
                next_.reset();
            }
            co_return;
        }

        DWORD transferred = 0;
        if (const int error = ovl->result(transferred)) {
            if (static_cast<DWORD>(error) == ERROR_NO_DATA) {
                DisconnectNamedPipe(instance->get());
                continue;
            }
            next_.reset();
            ec = pipe_errc(static_cast<DWORD>(error));
            co_return;
        }
        break;
    }

    // completed in a race with close(): the acceptor is gone, the connection with it
    if (closed_) {
        ec = io::errc::cancelled;
        co_return;
    }
    out = io::named_pipe(e_, basic_pipe(std::move(instance)));
    // at once, so a client that comes before the next accept() finds the pipe
    next_ = create_instance(false, ec);
    if (!next_) {
        NIO_LOG_DEBUG("The next instance of a pipe is not created now: {}, the next accept tries again", ec);
    }
    ec = io::errc::ok;
}

}
