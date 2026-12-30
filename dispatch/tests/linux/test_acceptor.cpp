#include <fcntl.h>

#include <nio/io/acceptor.hpp>
#include <nio/io/cancel_scope.hpp>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>
#include <sys/resource.h>

#include "nio/core/scope_exit.hpp"
#include "test_io.hpp"
#include "utils.hpp"
#include "utils_posix.hpp"

TEST_F(Io, BasicAcceptor)
{
    temp_socket_path path;
    result<void> started;
    result<bool> accepted;
    result<void> connected;

    auto task = [](linux_lib::executor& e, result<void>& started, result<bool>& accepted, const std::string& path) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::unix_domain, path);
        started.set();
        os::posix::scoped_fd client;
        io::errc ec = io::errc::ok;
        co_await acceptor.accept(client, ec);
        accepted.set(ec == nio::io::errc::ok);
    };
    task(e, started, accepted, path.str());

    jthread client([&path](result<void>& started, result<void>& connected) {
        started.wait();
        (void) connect_unix_socket(path.str().c_str());
        connected.set();
    },
        std::ref(started), std::ref(connected));

    connected.get();
    ASSERT_TRUE(accepted.get());
}

TEST_F(Io, TcpAcceptorBasic)
{
    result<std::uint16_t> port;
    result<void> accept_ok;
    result<void> client_connected;

    [](io::executor& e,
        result<std::uint16_t>& port,
        result<void>& accept_ok) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);
        port.set(acceptor.local_port());

        os::posix::scoped_fd client_fd;
        io::errc ec = io::errc::ok;
        co_await acceptor.accept(client_fd, ec);
        if (ec != io::errc::ok)
            co_return;
        accept_ok.set();
    }(e, port, accept_ok);

    jthread client_thread([&]() {
        auto sock = connect_tcp_socket("127.0.0.1", port.get());
        if (sock.has_value()) {
            client_connected.set();
        }
    });

    accept_ok.get();
    client_connected.get();
}

TEST_F(Io, AcceptorOutOfDescriptorsGivesNoResources)
{
    using namespace std::chrono_literals;

    result<io::errc> exhausted;
    result<io::errc> after;

    auto start_task = [](io::executor& e, result<io::errc>& exhausted, result<io::errc>& after) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);
        os::posix::scoped_fd client = connect_tcp_socket("127.0.0.1", acceptor.local_port());

        rlimit old {};
        ::getrlimit(RLIMIT_NOFILE, &old);
        os::posix::scoped_fd lowest_free(::dup(client.get()));
        rlimit low { static_cast<rlim_t>(lowest_free.get()), old.rlim_max };
        lowest_free.reset();

        os::posix::scoped_fd fd;
        io::errc ec = io::errc::ok;
        {
            ::setrlimit(RLIMIT_NOFILE, &low);
            // A failed accept must not leave the rest of the tests without descriptors
            NIO_ON_SCOPE_EXIT
            {
                ::setrlimit(RLIMIT_NOFILE, &old);
            };
            co_await acceptor.accept(fd, ec).with_timeout(1s);
        }
        exhausted.set(ec);

        co_await acceptor.accept(fd, ec).with_timeout(1s);
        after.set(ec);
    };
    start_task(e, exhausted, after);

    EXPECT_EQ(exhausted.get(), io::errc::no_resources);
    EXPECT_EQ(after.get(), io::errc::ok);
}

TEST_F(Io, AcceptedSocketIsCloseOnExec)
{
    using namespace std::chrono_literals;

    result<int> fd_flags;

    auto start_task = [](io::executor& e, result<int>& fd_flags) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::acceptor acceptor(e, io::tcp, "127.0.0.1", 0);
        os::posix::scoped_fd client = connect_tcp_socket("127.0.0.1", acceptor.local_port());

        os::posix::scoped_fd fd;
        io::errc ec = io::errc::ok;
        co_await acceptor.accept(fd, ec).with_timeout(1s);
        fd_flags.set(ec == io::errc::ok ? ::fcntl(fd.get(), F_GETFD) : -1);
    };
    start_task(e, fd_flags);

    EXPECT_EQ(fd_flags.get(), FD_CLOEXEC);
}

TEST(UnixAcceptor, TooLongPathThrows)
{
    const std::string path = "/tmp/" + std::string(200, 'a');
    EXPECT_THROW(linux_lib::basic_acceptor(io::unix_domain, path), nio::core::error);
}
