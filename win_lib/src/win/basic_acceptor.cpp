#include "nio/win_lib/basic_acceptor.hpp"

#include <nio/core/log.hpp>

#include "nio/os/win/error_message.hpp"

namespace nio::win_lib
{

namespace
{
    io::errc accept_errc(int error) noexcept
    {
        switch (error) {
            case WSA_OPERATION_ABORTED:
                return io::errc::cancelled;
            case WSAEMFILE:
            case WSAENOBUFS:
                return io::errc::no_resources;
            default:
                return io::errc::unknown;
        }
    }

    // The client dropped its queued connection before it was accepted, the next one may be queued already.
    // ERROR_* are what IOCP gives when the code is not translated to WSA.
    bool accept_should_retry(int error) noexcept
    {
        switch (error) {
            case WSAECONNRESET:
            case WSAECONNABORTED:
            case ERROR_NETNAME_DELETED:
            case ERROR_CONNECTION_ABORTED:
                return true;
            default:
                return false;
        }
    }
}

basic_acceptor::basic_acceptor(executor& e, io::tcp_t, core::zstring_view address, int port)
    : sock_(os::win::make_shared_socket(os::win::scoped_socket(WSASocketW(AF_INET, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_OVERLAPPED))))
{
    if (!sock_ || !sock_->has_value()) {
        throw core::error("Failed to create socket on port {}: {}", port, os::win::GetLastErrorAsString());
    }

    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);

    if (inet_pton(AF_INET, address.c_str(), &addr.sin_addr) != 1) {
        throw core::error("Can't parse address: `{}`", address);
    }

    if (bind(sock_->get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        throw core::error("Failed to bind socket to {}:{}: {}", address, port, os::win::GetLastErrorAsString());
    }

    if (listen(sock_->get(), SOMAXCONN) == SOCKET_ERROR) {
        throw core::error("Failed to listen on {}:{}: {}", address, port, os::win::GetLastErrorAsString());
    }

    e.attach_socket(sock_->get());
}

bool basic_acceptor::closed() const noexcept
{
    return !sock_ || !sock_->has_value();
}

std::uint16_t basic_acceptor::local_port() const
{
    NIO_INVARIANT(!closed());
    sockaddr_storage addr {};
    int len = sizeof(addr);
    NIO_INVARIANT(::getsockname(sock_->get(), reinterpret_cast<sockaddr*>(&addr), &len) != SOCKET_ERROR);
    if (addr.ss_family == AF_INET) {
        return ntohs(reinterpret_cast<const sockaddr_in*>(&addr)->sin_port);
    }
    NIO_INVARIANT(addr.ss_family == AF_INET6);
    return ntohs(reinterpret_cast<const sockaddr_in6*>(&addr)->sin6_port);
}

void basic_acceptor::close()
{
    if (pending_) {
        pending_->cancel(io::errc::cancelled);
    }
    pending_.reset();
    sock_.reset();
}

io::task<void> basic_acceptor::accept(executor& e, os::win::scoped_socket& out_sock, io::errc& ec)
{
    NIO_INVARIANT(!pending_);

    for (;;) {
        // A retry comes after a resume, the acceptor may have been closed in between
        if (closed()) {
            ec = io::errc::connection_closed;
            co_return;
        }
        out_sock = os::win::scoped_socket(WSASocketW(AF_INET, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_OVERLAPPED));
        if (!out_sock) {
            ec = accept_errc(WSAGetLastError());
            co_return;
        }

        auto ovl = e.make_op();
        ovl->sock = sock_;

        char address_buffer[256];
        DWORD bytes;
        BOOL result = AcceptEx(
            sock_->get(),
            out_sock.get(),
            address_buffer,
            0,
            128,
            128,
            &bytes,
            ovl->ovl_ptr());

        if (!result) {
            const int last_error = WSAGetLastError();
            if (last_error != WSA_IO_PENDING) {
                out_sock.reset();
                if (accept_should_retry(last_error)) {
                    continue;
                }
                ec = accept_errc(last_error);
                co_return;
            }
        }

        pending_ = ovl;

        co_await e.wait(ovl, ec);

        if (pending_.get() == ovl.get()) {
            pending_.reset();
        }

        if (ec != io::errc::ok) {
            out_sock.reset();
            co_return;
        }

        DWORD transferred = 0;
        if (const int error = ovl->result(transferred)) {
            out_sock.reset();
            if (accept_should_retry(error)) {
                continue;
            }
            ec = accept_errc(error);
            co_return;
        }
        break;
    }

    // completed in a race with close(): the acceptor is gone, the connection with it
    if (closed()) {
        ec = io::errc::cancelled;
        out_sock.reset();
        co_return;
    }
    SOCKET acceptor_sock = sock_->get();

    if (setsockopt(out_sock.get(), SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT,
            (char*) &acceptor_sock, sizeof(acceptor_sock))
        == SOCKET_ERROR) {
        ec = io::errc::unknown;
        out_sock.reset();
        co_return;
    }

    // the socket from AcceptEx is not associated with the IOCP
    if (!e.try_attach_socket(out_sock.get())) {
        ec = io::errc::unknown;
        out_sock.reset();
        co_return;
    }

    ec = io::errc::ok;
}

}
