#include "utils_win.hpp"

#include <cerrno>
#include <chrono>
#include <cstring>

#include "nio/core/error.hpp"
#include "nio/os/win/winsocket.hpp"

std::string wsa_strerror(int code)
{
    char* msg = nullptr;
    FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<char*>(&msg), 0, nullptr);
    std::string result(msg ? msg : "unknown error");
    LocalFree(msg);
    return result;
}

nio::os::win::scoped_socket connect_tcp_socket(const char* address, int port, std::chrono::milliseconds timeout)
{
    if (!address || address[0] == '\0') {
        throw core::error("Address cannot be empty");
    }

    nio::os::win::scoped_socket sock(::socket(AF_INET, SOCK_STREAM, 0));
    if (!sock) {
        throw core::error("Failed to create socket: {}", ::WSAGetLastError());
    }

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);

    if (::inet_pton(AF_INET, address, &addr.sin_addr) <= 0) {
        throw core::error("Invalid address: {}", address);
    }

    u_long mode = 1;
    if (::ioctlsocket(sock.get(), FIONBIO, &mode) == SOCKET_ERROR) {
        throw core::error("ioctlsocket failed: {}", ::WSAGetLastError());
    }

    int ret = ::connect(sock.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr));

    if (ret == SOCKET_ERROR && ::WSAGetLastError() != WSAEWOULDBLOCK) {
        throw core::error("Failed to connect to {}:{}: {}", address, port, ::WSAGetLastError());
    }

    if (ret == SOCKET_ERROR) {
        fd_set wfds, efds;
        FD_ZERO(&wfds);
        FD_SET(sock.get(), &wfds);
        FD_ZERO(&efds);
        FD_SET(sock.get(), &efds);

        TIMEVAL tv;
        tv.tv_sec = static_cast<long>(timeout.count() / 1000);
        tv.tv_usec = static_cast<long>((timeout.count() % 1000) * 1000);

        ret = ::select(0, nullptr, &wfds, &efds, &tv);

        if (ret == SOCKET_ERROR) {
            throw core::error("select() failed: {}", ::WSAGetLastError());
        }

        if (ret == 0) {
            throw core::error("Connection to {}:{} timed out after {} ms", address, port, timeout.count());
        }

        int sock_error = 0;
        socklen_t len = sizeof(sock_error);

        if (::getsockopt(sock.get(), SOL_SOCKET, SO_ERROR,
                reinterpret_cast<char*>(&sock_error), &len)
            == SOCKET_ERROR) {
            throw core::error("getsockopt() failed: {}", ::WSAGetLastError());
        }

        if (sock_error != 0) {
            throw core::error("Failed to connect to {}:{}: {}", address, port, wsa_strerror(sock_error));
        }
    }

    mode = 0;
    if (::ioctlsocket(sock.get(), FIONBIO, &mode) == SOCKET_ERROR) {
        throw core::error("ioctlsocket failed: {}", ::WSAGetLastError());
    }

    return sock;
}

std::pair<nio::os::win::scoped_socket, nio::os::win::scoped_socket> create_socket_pair()
{
    // Create listener with overlapped flag so accepted sockets inherit it
    nio::os::win::scoped_socket listener(::WSASocketW(AF_INET, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_OVERLAPPED));
    if (!listener) {
        throw core::error("Failed to create listener socket: {}", ::WSAGetLastError());
    }

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (::bind(listener.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        throw core::error("bind failed: {}", ::WSAGetLastError());
    }

    if (::listen(listener.get(), 1) == SOCKET_ERROR) {
        throw core::error("listen failed: {}", ::WSAGetLastError());
    }

    socklen_t len = sizeof(addr);
    if (::getsockname(listener.get(), reinterpret_cast<sockaddr*>(&addr), &len) == SOCKET_ERROR) {
        throw core::error("getsockname failed: {}", ::WSAGetLastError());
    }

    nio::os::win::scoped_socket client(::WSASocketW(AF_INET, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_OVERLAPPED));
    if (!client) {
        throw core::error("Failed to create client socket: {}", ::WSAGetLastError());
    }

    if (::connect(client.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        throw core::error("connect failed: {}", ::WSAGetLastError());
    }

    nio::os::win::scoped_socket server(::accept(listener.get(), nullptr, nullptr));
    if (!server) {
        throw core::error("accept failed: {}", ::WSAGetLastError());
    }

    return { std::move(client), std::move(server) };
}

void close_with_reset(nio::os::win::scoped_socket sock)
{
    linger hard { .l_onoff = 1, .l_linger = 0 };
    ::setsockopt(sock.get(), SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&hard), sizeof(hard));
}

bool running_under_wine() noexcept
{
    const HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version");
}
