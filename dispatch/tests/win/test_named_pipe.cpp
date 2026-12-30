#include <array>
#include <string>

#include <nio/io/cancel_scope.hpp>
#include <nio/io/named_pipe.hpp>
#include <nio/win_lib/pipe_acceptor.hpp>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "test_io.hpp"
#include "utils.hpp"
#include "utils_win.hpp"

namespace
{

std::string test_pipe_name()
{
    return "\\\\.\\pipe\\nio-common-test-" + std::to_string(GetCurrentProcessId());
}

}

TEST_F(Io, NamedPipeEcho)
{
    using namespace std::chrono_literals;
    result<std::string> echoed;
    result<bool> same_process;

    [](io::executor& e, result<std::string>& echoed, result<bool>& same_process) -> io::bg_task {
        co_await e.jump_to_return_void();
        const std::string name = test_pipe_name();
        win_lib::pipe_acceptor acceptor(e, name, "");
        if (!running_under_wine()) { // wine ignores FILE_FLAG_FIRST_PIPE_INSTANCE
            EXPECT_THROW(win_lib::pipe_acceptor(e, name, ""), nio::core::error);
        }

        io::errc ec = io::errc::ok;
        win_lib::basic_pipe client_end = win_lib::basic_pipe::connect(e, name, ec);
        EXPECT_EQ(ec, io::errc::ok);
        same_process.set(client_end.server_process_id() == GetCurrentProcessId());
        io::named_pipe client(e, std::move(client_end));

        io::named_pipe server;
        co_await acceptor.accept(server, ec).with_timeout(1s);
        EXPECT_EQ(ec, io::errc::ok);

        const std::string text = "hello";
        std::size_t n = 0;
        co_await client.async_write(std::as_bytes(std::span(text)), n, ec);
        EXPECT_EQ(ec, io::errc::ok);
        std::array<std::byte, 16> buffer {};
        co_await server.async_read_some(buffer, n, ec).with_timeout(1s);
        EXPECT_EQ(ec, io::errc::ok);
        echoed.set(bytes_to_string(std::span(buffer.data(), n)));
    }(e, echoed, same_process);

    EXPECT_EQ(echoed.get(), "hello");
    EXPECT_TRUE(same_process.get());
}

TEST_F(Io, NamedPipeNobodyListens)
{
    io::errc ec = io::errc::ok;
    (void) win_lib::basic_pipe::connect(e, test_pipe_name() + "-none", ec);
    EXPECT_EQ(ec, io::errc::connection_refused);
}

TEST_F(Io, NamedPipeAcceptCancelledByClose)
{
    result<io::errc> accept_ec;

    [](io::executor& e, result<io::errc>& accept_ec) -> io::bg_task {
        co_await e.jump_to_return_void();
        win_lib::pipe_acceptor acceptor(e, test_pipe_name(), "D:(A;;GA;;;WD)");
        auto close_soon = [](io::executor& e, win_lib::pipe_acceptor& acceptor) -> io::bg_task {
            using namespace std::chrono_literals;
            if (co_await e.async_sleep_for(10ms) == io::errc::ok)
                acceptor.close();
        };
        close_soon(e, acceptor);
        io::named_pipe server;
        io::errc ec = io::errc::ok;
        co_await acceptor.accept(server, ec);
        accept_ec.set(ec);
    }(e, accept_ec);

    EXPECT_EQ(accept_ec.get(), io::errc::cancelled);
}
