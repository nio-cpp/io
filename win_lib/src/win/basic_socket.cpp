#include "nio/win_lib/basic_socket.hpp"

#include <nio/core/log.hpp>

#include "nio/os/win/error_message.hpp"
#include "nio/os/win/winsocket.hpp"

namespace nio::win_lib
{

namespace
{
    // The error of a stream operation, at its start or at its completion
    io::errc stream_errc(int error) noexcept
    {
        switch (error) {
            case WSAECONNRESET:
            case WSAECONNABORTED:
            case WSAENETRESET:
            case WSAETIMEDOUT:
            case WSAECONNREFUSED:
            case WSAENOTCONN:
            case WSAEHOSTUNREACH:
            case WSAEHOSTDOWN:
            case WSAENETUNREACH:
            case WSAENETDOWN:
            // what IOCP gives for a reset connection when the code is not translated to WSA
            case ERROR_NETNAME_DELETED:
            case ERROR_CONNECTION_ABORTED:
                return io::errc::connection_broken;
            case WSAESHUTDOWN:
            case WSAEDISCON:
                return io::errc::connection_closed;
            case WSA_OPERATION_ABORTED:
                return io::errc::cancelled;
            default:
                NIO_LOG_DEBUG("[win_lib] unexpected error of a stream operation: {}", error);
                return io::errc::unknown;
        }
    }
}

basic_socket::basic_socket(executor& e, os::win::scoped_socket sock)
    : sock_(os::win::make_shared_socket(std::move(sock)))
{
    NIO_INVARIANT(sock_ && sock_->has_value());
    e.attach_socket(sock_->get());
}

basic_socket::basic_socket(os::win::scoped_socket sock)
    : sock_(os::win::make_shared_socket(std::move(sock)))
{
}

basic_socket::basic_socket(os::win::shared_socket sock) noexcept
    : sock_(std::move(sock))
{
}

bool basic_socket::closed() const noexcept
{
    return !sock_ || !sock_->has_value();
}

// Does not wait: each waiter is resumed by its completion
void basic_socket::close()
{
    if (read_pending_) {
        read_pending_->cancel(io::errc::cancelled);
    }
    if (write_pending_) {
        write_pending_->cancel(io::errc::cancelled);
    }
    read_pending_.reset();
    write_pending_.reset();

    sock_.reset(); // the operations in flight hold the socket until they complete
}

io::task<void> basic_socket::async_read_some(executor& e, std::span<std::byte> buffer, std::size_t& read, io::errc& ec)
{
    read = 0;
    if (closed()) {
        ec = io::errc::cancelled;
        co_return;
    }
    NIO_INVARIANT(!read_pending_);
    auto ovl = e.make_op();
    ovl->sock = sock_;

    WSABUF wsabuf;
    wsabuf.buf = (char*) buffer.data();
    wsabuf.len = buffer.size();

    DWORD flags = 0;
    DWORD received = 0;

    int result = WSARecv(
        sock_->get(),
        &wsabuf,
        1,
        &received,
        &flags,
        ovl->ovl_ptr(),
        NULL);

    if (result == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        if (error != WSA_IO_PENDING) {
            ec = stream_errc(error);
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
        ec = stream_errc(error);
        co_return;
    }
    read = transferred;
    ec = read == 0 ? io::errc::connection_closed : io::errc::ok;
}

// A write of several portions may find the socket closed between them: its previous portion completed in a race with close()
io::task<void> basic_socket::async_write_some(executor& e, std::span<const std::byte> data, std::size_t& writed, io::errc& ec)
{
    writed = 0;
    if (closed()) {
        ec = io::errc::cancelled;
        co_return;
    }
    NIO_INVARIANT(!write_pending_);

    auto ovl = e.make_op();
    ovl->sock = sock_;

    WSABUF wsabuf;
    wsabuf.buf = (char*) data.data();
    wsabuf.len = data.size();

    DWORD sent = 0;

    int result = WSASend(
        sock_->get(),
        &wsabuf,
        1,
        &sent,
        0,
        ovl->ovl_ptr(),
        NULL);

    if (result == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        if (error != WSA_IO_PENDING) {
            ec = stream_errc(error);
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
        ec = stream_errc(error);
        co_return;
    }
    if (transferred == 0) {
        ec = io::errc::connection_broken;
        co_return;
    }
    writed = transferred;
    ec = io::errc::ok;
}

io::task<basic_socket> basic_socket::async_connect(io::tcp_t, executor& e, core::ipv4 ip, uint16_t port, io::errc& ec)
{
    os::win::scoped_socket sock(WSASocketW(AF_INET, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_OVERLAPPED));
    if (!sock.has_value()) {
        throw core::error("Failed to create socket: {}", os::win::GetLastErrorAsString());
    }

    // ConnectEx requires a prior bind()
    sockaddr_in local_addr {};
    local_addr.sin_family = AF_INET;
    local_addr.sin_addr.s_addr = INADDR_ANY;
    local_addr.sin_port = 0;
    if (bind(sock.get(), reinterpret_cast<sockaddr*>(&local_addr), sizeof(local_addr)) == SOCKET_ERROR) {
        ec = io::errc::connection_broken;
        co_return basic_socket {};
    }

    auto shared_sock = os::win::make_shared_socket(std::move(sock));
    e.attach_socket(shared_sock->get());

    LPFN_CONNECTEX connect_ex = nullptr;
    GUID guid = WSAID_CONNECTEX;
    DWORD bytes = 0;
    if (WSAIoctl(shared_sock->get(), SIO_GET_EXTENSION_FUNCTION_POINTER,
            &guid, sizeof(guid),
            &connect_ex, sizeof(connect_ex),
            &bytes, NULL, NULL)
        == SOCKET_ERROR) {
        throw core::error("Failed to get ConnectEx: {}", os::win::GetLastErrorAsString());
    }

    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = ip.as_big_endian();

    auto ovl = e.make_op();
    ovl->sock = shared_sock;

    BOOL result = connect_ex(
        shared_sock->get(),
        reinterpret_cast<sockaddr*>(&addr),
        sizeof(addr),
        NULL, 0, NULL,
        ovl->ovl_ptr());

    if (!result) {
        DWORD err = WSAGetLastError();
        if (err != WSA_IO_PENDING) {
            ec = io::errc::connection_broken;
            co_return basic_socket {};
        }
    }

    co_await e.wait(ovl, ec);

    if (ec != io::errc::ok) {
        co_return basic_socket {};
    }

    DWORD transferred = 0;
    if (ovl->result(transferred) != 0) {
        ec = io::errc::connection_broken;
        co_return basic_socket {};
    }

    // without it getpeername() and shutdown() fail on the socket
    if (setsockopt(shared_sock->get(), SOL_SOCKET, SO_UPDATE_CONNECT_CONTEXT, NULL, 0) == SOCKET_ERROR) {
        ec = io::errc::connection_broken;
        co_return basic_socket {};
    }

    ec = io::errc::ok;
    co_return basic_socket { shared_sock };
}

}
