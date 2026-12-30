#include "nio/win_lib/basic_udp_socket.hpp"

#include <algorithm>

#include "nio/core/invariant.hpp"
#include "nio/io/cancel_scope.hpp"
#include "nio/os/win/winsocket.hpp"

namespace nio::win_lib
{

namespace
{
    // 65535 minus the IPv4 and UDP headers
    constexpr std::size_t max_datagram_size = 65507;

    io::errc udp_errc(int err) noexcept
    {
        switch (err) {
            case WSAECONNRESET: // ICMP "port unreachable" for a connected socket
            case WSAECONNREFUSED:
                return io::errc::connection_refused;
            case WSAENETUNREACH:
            case WSAEHOSTUNREACH:
            case WSAENETDOWN:
            case WSAEHOSTDOWN:
            case WSAEADDRNOTAVAIL:
            case WSAENETRESET:
                return io::errc::network_unreachable;
            default:
                return io::errc::unknown;
        }
    }

    sockaddr_in make_address(core::ipv4 ip, uint16_t port) noexcept
    {
        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        addr.sin_addr.s_addr = ip.as_big_endian();
        return addr;
    }

    os::win::scoped_socket open_socket(io::errc& ec)
    {
        os::win::scoped_socket s(WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_OVERLAPPED));
        ec = s.has_value() ? io::errc::ok : udp_errc(WSAGetLastError());
        return s;
    }

    /*
    One overlapped call made by `start`, awaited unless it failed at once, because no completion comes then. `err` is
    the WSA error of the datagram, `ec` the reason the call did not complete by itself
    */
    template <typename Start>
    io::task<void> overlapped(executor& e, const os::win::shared_socket& sock, core::intrusive_ptr<overlapped_t>& pending, Start start, std::size_t& bytes, int& err, io::errc& ec)
    {
        bytes = 0;
        err = 0;
        ec = io::errc::ok;

        auto ovl = e.make_op();
        ovl->sock = sock;
        if (start(*ovl) == SOCKET_ERROR) {
            const int error = WSAGetLastError();
            if (error != WSA_IO_PENDING) {
                err = error;
                co_return;
            }
        }
        pending = ovl;

        co_await e.wait(ovl, ec);
        if (pending.get() == ovl.get()) {
            pending.reset();
        }
        if (ec != io::errc::ok) {
            co_return;
        }

        DWORD transferred = 0;
        err = ovl->result(transferred);
        bytes = transferred;
    }

    // The operation finishes with cancelled when its completion arrives
    void cancel(core::intrusive_ptr<overlapped_t>& op)
    {
        if (op) {
            op->cancel(io::errc::cancelled);
        }
        op.reset();
    }
} // namespace

basic_udp_socket::basic_udp_socket(os::win::shared_socket sock) noexcept
    : sock_(std::move(sock))
{
}

basic_udp_socket basic_udp_socket::bind(executor& e, core::ipv4 ip, uint16_t port, io::errc& ec)
{
    os::win::scoped_socket s = open_socket(ec);
    if (ec != io::errc::ok) {
        return {};
    }
    const sockaddr_in addr = make_address(ip, port);
    if (::bind((SOCKET) s.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        ec = udp_errc(WSAGetLastError());
        return {};
    }
    os::win::shared_socket shared = os::win::make_shared_socket(std::move(s));
    e.attach_socket((SOCKET) shared->get());
    return basic_udp_socket(std::move(shared));
}

basic_udp_socket basic_udp_socket::connect(executor& e, core::ipv4 ip, uint16_t port, io::errc& ec)
{
    os::win::scoped_socket s = open_socket(ec);
    if (ec != io::errc::ok) {
        return {};
    }
    const sockaddr_in addr = make_address(ip, port);
    if (::connect((SOCKET) s.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        ec = udp_errc(WSAGetLastError());
        return {};
    }
    os::win::shared_socket shared = os::win::make_shared_socket(std::move(s));
    e.attach_socket((SOCKET) shared->get());
    return basic_udp_socket(std::move(shared));
}

void basic_udp_socket::connect(core::ipv4 ip, uint16_t port, io::errc& ec)
{
    const sockaddr_in addr = make_address(ip, port);
    ec = ::connect(socket(), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ? udp_errc(WSAGetLastError()) : io::errc::ok;
}

bool basic_udp_socket::closed() const noexcept
{
    return !sock_ || !sock_->has_value();
}

void basic_udp_socket::close()
{
    cancel(read_pending_);
    cancel(write_pending_);
    sock_.reset(); // the operations in flight hold the socket until they complete
}

uint16_t basic_udp_socket::local_port() const
{
    sockaddr_in addr {};
    int len = sizeof(addr);
    if (::getsockname(socket(), reinterpret_cast<sockaddr*>(&addr), &len) == SOCKET_ERROR) {
        return 0;
    }
    return ntohs(addr.sin_port);
}

SOCKET basic_udp_socket::socket() const noexcept
{
    return (SOCKET) sock_->get();
}

io::task<void> basic_udp_socket::async_send_one(executor& e, std::span<const std::byte> datagram, io::errc& ec)
{
    if (closed()) {
        ec = io::errc::cancelled;
        co_return;
    }
    /*
    A datagram longer than UDP takes does not go to WSASend: its WSAEMSGSIZE fails the call at once, but whether a
    completion comes after that is not certain (wine queues one, as for a warning status), and it would come for an
    overlapped_t that is gone
    */
    if (datagram.size() > max_datagram_size) {
        ec = io::errc::unknown;
        co_return;
    }
    std::size_t bytes = 0;
    int err = 0;
    const SOCKET s = socket();
    auto start = [&](overlapped_t& o) {
        WSABUF buf { .len = static_cast<ULONG>(datagram.size()), .buf = (CHAR*) datagram.data() };
        DWORD sent = 0;
        return WSASend(s, &buf, 1, &sent, 0, o.ovl_ptr(), nullptr);
    };
    co_await overlapped(e, sock_, write_pending_, start, bytes, err, ec);
    if (ec == io::errc::ok && err != 0) {
        ec = udp_errc(err);
    }
}

io::task<void> basic_udp_socket::async_recv_one(executor& e, std::span<std::byte> buffer, std::size_t& size, io::errc& ec)
{
    size = 0;
    if (closed()) {
        ec = io::errc::cancelled;
        co_return;
    }
    NIO_INVARIANT(!read_pending_); // the read mutex of io::operation_based_udp_socket lets one through
    int err = 0;
    DWORD flags = 0; // in the frame: WSARecv may write it back when it completes
    const SOCKET s = socket();
    auto start = [&](overlapped_t& o) {
        WSABUF buf { .len = static_cast<ULONG>(buffer.size()), .buf = (CHAR*) buffer.data() };
        DWORD received = 0;
        const int r = WSARecv(s, &buf, 1, &received, &flags, o.ovl_ptr(), nullptr);
        // a datagram longer than the buffer completes with a warning status, which comes to the port as well. On send
        // WSAEMSGSIZE is a failure at once, with no completion
        return r == SOCKET_ERROR && WSAGetLastError() == WSAEMSGSIZE ? 0 : r;
    };
    co_await overlapped(e, sock_, read_pending_, start, size, err, ec);
    if (ec != io::errc::ok) {
        co_return;
    }
    if (err == WSAEMSGSIZE) {
        size = buffer.size(); // a datagram longer than the buffer is cut to it
    } else if (err != 0) {
        ec = udp_errc(err);
    }
}

io::task<void> basic_udp_socket::async_recv_batch(executor& e, io::datagram_batch_ref batch, io::errc& ec, io::errc& later)
{
    std::size_t size = 0;
    co_await async_recv_one(e, batch[0], size, ec);
    if (ec != io::errc::ok) {
        co_return;
    }
    batch.narrow(0, 0, size);
    std::size_t received = 1;

    // what is queued already, without waiting more. An error after some datagrams were taken does not hide them, it
    // goes to the next operation, as recvmmsg() on Linux leaves it
    const std::size_t n = (std::min) (batch.count(), io::max_datagram_batch);
    while (received < n && !closed()) {
        u_long queued = 0;
        if (ioctlsocket(socket(), FIONREAD, &queued) == SOCKET_ERROR || queued == 0) {
            break;
        }
        io::errc next_ec = io::errc::ok;
        // queued already: the scope that has ended meanwhile does not cut it
        co_await async_recv_one(e, batch[received], size, next_ec).uncancellable();
        if (next_ec != io::errc::ok) {
            if (next_ec != io::errc::cancelled) {
                later = next_ec;
            }
            break;
        }
        batch.narrow(received, 0, size);
        ++received;
    }
    batch.truncate(received);
}

}
