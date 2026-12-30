#include "utils_posix.hpp"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <format>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "nio/core/error.hpp"

os::posix::scoped_fd connect_unix_socket(const char* socket_path, std::chrono::milliseconds timeout)
{
    if (!socket_path || socket_path[0] == '\0') {
        throw core::error("Socket path cannot be empty");
    }

    os::posix::scoped_fd sock(::socket(AF_UNIX, SOCK_STREAM, 0));
    if (!sock) {
        throw core::error("Failed to create socket: {}", std::strerror(errno));
    }

    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;

    if (std::strlen(socket_path) >= sizeof(addr.sun_path)) {
        throw core::error("Socket path too long (max {} bytes)", sizeof(addr.sun_path) - 1);
    }

    std::strcpy(addr.sun_path, socket_path);

    int flags = ::fcntl(sock.get(), F_GETFL, 0);
    if (flags == -1) {
        throw core::error("Failed to get socket flags: {}", std::strerror(errno));
    }

    if (::fcntl(sock.get(), F_SETFL, flags | O_NONBLOCK) == -1) {
        throw core::error("Failed to set socket non-blocking: {}", std::strerror(errno));
    }

    int ret = ::connect(sock.get(), reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));

    if (ret == -1 && errno != EINPROGRESS) {
        throw core::error("Failed to connect to {}: {}", socket_path, std::strerror(errno));
    }

    if (ret == -1) {
        struct pollfd pfd {};
        pfd.fd = sock.get();
        pfd.events = POLLOUT;

        ret = ::poll(&pfd, 1, static_cast<int>(timeout.count()));

        if (ret == -1) {
            throw core::error("poll() failed: {}", std::strerror(errno));
        }

        if (ret == 0) {
            throw core::error("Connection to {} timed out after {} ms", socket_path, timeout.count());
        }

        int sock_error = 0;
        socklen_t len = sizeof(sock_error);

        if (::getsockopt(sock.get(), SOL_SOCKET, SO_ERROR, &sock_error, &len) == -1) {
            throw core::error("getsockopt() failed: {}", std::strerror(errno));
        }

        if (sock_error != 0) {
            throw core::error("Failed to connect to {}: {}", socket_path, std::strerror(sock_error));
        }
    }

    if (::fcntl(sock.get(), F_SETFL, flags) == -1) {
        throw core::error("Failed to restore socket flags: {}", std::strerror(errno));
    }

    return sock;
}

os::posix::scoped_fd connect_tcp_socket(const char* address, int port, std::chrono::milliseconds timeout)
{
    if (!address || address[0] == '\0') {
        throw core::error("Address cannot be empty");
    }

    os::posix::scoped_fd sock(::socket(AF_INET, SOCK_STREAM, 0));
    if (!sock) {
        throw core::error("Failed to create socket: {}", std::strerror(errno));
    }

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);

    if (::inet_pton(AF_INET, address, &addr.sin_addr) <= 0) {
        throw core::error("Invalid address: {}", address);
    }

    int flags = ::fcntl(sock.get(), F_GETFL, 0);
    if (flags == -1) {
        throw core::error("Failed to get socket flags: {}", std::strerror(errno));
    }

    if (::fcntl(sock.get(), F_SETFL, flags | O_NONBLOCK) == -1) {
        throw core::error("Failed to set socket non-blocking: {}", std::strerror(errno));
    }

    int ret = ::connect(sock.get(), reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));

    if (ret == -1 && errno != EINPROGRESS) {
        throw core::error("Failed to connect to {}:{}: {}", address, port, std::strerror(errno));
    }

    if (ret == -1) {
        struct pollfd pfd {};
        pfd.fd = sock.get();
        pfd.events = POLLOUT;

        ret = ::poll(&pfd, 1, static_cast<int>(timeout.count()));

        if (ret == -1) {
            throw core::error("poll() failed: {}", std::strerror(errno));
        }

        if (ret == 0) {
            throw core::error("Connection to {}:{} timed out after {} ms", address, port, timeout.count());
        }

        int sock_error = 0;
        socklen_t len = sizeof(sock_error);

        if (::getsockopt(sock.get(), SOL_SOCKET, SO_ERROR, &sock_error, &len) == -1) {
            throw core::error("getsockopt() failed: {}", std::strerror(errno));
        }

        if (sock_error != 0) {
            throw core::error("Failed to connect to {}:{}: {}", address, port, std::strerror(sock_error));
        }
    }

    if (::fcntl(sock.get(), F_SETFL, flags) == -1) {
        throw core::error("Failed to restore socket flags: {}", std::strerror(errno));
    }

    return sock;
}

std::pair<os::posix::scoped_fd, os::posix::scoped_fd> create_pipe()
{
    int pipe_fd[2];
    if (::pipe(pipe_fd) == -1) {
        throw core::error("pipe failed: {}", std::strerror(errno));
    }

    return { os::posix::scoped_fd(pipe_fd[0]), os::posix::scoped_fd(pipe_fd[1]) };
}

std::pair<os::posix::scoped_fd, os::posix::scoped_fd> create_socket_pair()
{
    int fds[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == -1) {
        throw core::error("socketpair failed: {}", std::strerror(errno));
    }
    return { os::posix::scoped_fd(fds[0]), os::posix::scoped_fd(fds[1]) };
}

os::posix::scoped_fd create_refused_connection_socket()
{
    os::posix::scoped_fd listener(::socket(AF_INET, SOCK_STREAM, 0));
    if (!listener) {
        throw core::error("Failed to create listener socket: {}", std::strerror(errno));
    }

    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (::bind(listener.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == -1) {
        throw core::error("Failed to bind listener: {}", std::strerror(errno));
    }

    socklen_t addr_len = sizeof(addr);
    if (::getsockname(listener.get(), reinterpret_cast<sockaddr*>(&addr), &addr_len) == -1) {
        throw core::error("Failed to get socket name: {}", std::strerror(errno));
    }
    uint16_t port = ntohs(addr.sin_port);

    listener.reset();

    os::posix::scoped_fd client(::socket(AF_INET, SOCK_STREAM, 0));
    if (!client) {
        throw core::error("Failed to create client socket: {}", std::strerror(errno));
    }

    int flags = ::fcntl(client.get(), F_GETFL, 0);
    if (flags == -1) {
        throw core::error("Failed to get socket flags: {}", std::strerror(errno));
    }

    if (::fcntl(client.get(), F_SETFL, flags | O_NONBLOCK) == -1) {
        throw core::error("Failed to set socket non-blocking: {}", std::strerror(errno));
    }

    sockaddr_in dst {};
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    dst.sin_port = htons(port);

    ::connect(client.get(), reinterpret_cast<sockaddr*>(&dst), sizeof(dst));

    return client;
}

bool write_all(int fd, std::span<const std::byte> data)
{
    while (!data.empty()) {
        const ssize_t n = ::write(fd, data.data(), data.size());
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        data = data.subspan(static_cast<std::size_t>(n));
    }
    return true;
}

bool write_all(int fd, std::string_view data)
{
    return write_all(fd, std::as_bytes(std::span(data)));
}

void close_with_reset(os::posix::scoped_fd fd)
{
    linger hard { .l_onoff = 1, .l_linger = 0 };
    ::setsockopt(fd.get(), SOL_SOCKET, SO_LINGER, &hard, sizeof(hard));
}

temp_socket_path::temp_socket_path()
{
    static std::atomic<int> counter { 0 };
    path_ = std::format("/tmp/nio-common-test-{}-{}.sock", ::getpid(), counter.fetch_add(1));
}

temp_socket_path::~temp_socket_path()
{
    ::unlink(path_.c_str());
}
