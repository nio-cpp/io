#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nio/posix_lib/pipe.hpp>

#include <gtest/gtest.h>

#include "nio/core/scope_exit.hpp"
#include "nio/os/posix/scoped_fd.hpp"
#include "result.hpp"
#include "test_io.hpp"
#include "utils.hpp"
#include "utils/sig_workarounds.hpp"
#include "utils_posix.hpp"

constexpr char test_text[] = "Hello from pipe!\n";

using namespace nio::posix_lib;

TEST_F(Io, AsyncPipeRead)
{
    auto [fd_read, fd_write] = create_pipe();
    result<void> read_ok;
    result<void> client_write_ok;

    [](io::executor& e, os::posix::scoped_fd fd, result<void>& read_ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe async_pipe(e, std::move(fd));

        std::string text;
        text.resize(1024);

        std::span<std::byte> view = std::as_writable_bytes(std::span(text));
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        co_await async_pipe.async_read(view, read, ec);

        if (strlen(test_text) != read)
            co_return;

        text.resize(read);

        if (ec != io::errc::ok || read == 0)
            co_return;

        if (text.compare(test_text))
            co_return;

        read_ok.set();
    }(e, std::move(fd_read), read_ok);

    jthread client_thread([fd = std::move(fd_write), &client_write_ok]() mutable {
        std::string data = test_text;
        if (!write_all(fd.get(), test_text))
            return;
        client_write_ok.set();
    });

    read_ok.get();
    client_write_ok.get();
}

TEST_F(Io, AsyncPipeWrite)
{
    auto [fd_read, fd_write] = create_pipe();
    result<void> client_read_ok;
    result<void> write_ok;

    [](io::executor& e, os::posix::scoped_fd fd, result<void>& write_ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe async_pipe(e, std::move(fd));

        std::string text = test_text;
        text.resize(strlen(test_text));

        std::span<const std::byte> view = std::as_writable_bytes(std::span(text));
        std::size_t writed = 0;
        io::errc ec = io::errc::ok;
        co_await async_pipe.async_write(view, writed, ec);

        if (strlen(test_text) != writed)
            co_return;

        write_ok.set();
    }(e, std::move(fd_write), write_ok);

    jthread client_thread([fd = std::move(fd_read), &client_read_ok]() mutable {
        std::string data;
        std::string text = test_text;
        data.resize(1024);
        ssize_t received = ::read(fd.get(), data.data(), data.size());

        if (received != strlen(test_text))
            return;

        data.resize(received);

        if (data.compare(text))
            return;

        client_read_ok.set();
    });

    write_ok.wait();
    client_read_ok.wait();
    write_ok.get();
    client_read_ok.get();
}

TEST_F(Io, AsyncPipeCloseCancelsRead)
{
    auto [fd_read, fd_write] = create_pipe();
    result<io::errc> read_ec;

    [](io::executor& e, os::posix::scoped_fd fd, result<io::errc>& read_ec) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe pipe(e, std::move(fd));

        // waits on the pipe by the time the call returns
        [](async_pipe& pipe, result<io::errc>& read_ec) -> io::bg_task {
            std::array<std::byte, 16> buffer;
            std::size_t read = 0;
            io::errc ec = io::errc::ok;
            co_await pipe.async_read(buffer, read, ec);
            read_ec.set(ec);
        }(pipe, read_ec);

        pipe.close(); // the reader is woken right here
        EXPECT_TRUE(pipe.closed());
        pipe.close();
    }(e, std::move(fd_read), read_ec);

    EXPECT_EQ(read_ec.get(), io::errc::cancelled);
}

TEST_F(Io, AsyncPipeDestroyedCancelsRead)
{
    auto [fd_read, fd_write] = create_pipe();
    result<io::errc> read_ec;

    [](io::executor& e, os::posix::scoped_fd fd, result<io::errc>& read_ec) -> io::bg_task {
        co_await e.jump_to_return_void();

        std::optional<async_pipe> pipe(std::in_place, e, std::move(fd));
        [](async_pipe& pipe, result<io::errc>& read_ec) -> io::bg_task {
            std::array<std::byte, 16> buffer;
            std::size_t read = 0;
            io::errc ec = io::errc::ok;
            co_await pipe.async_read(buffer, read, ec);
            read_ec.set(ec);
        }(*pipe, read_ec);
        pipe.reset();
    }(e, std::move(fd_read), read_ec);

    EXPECT_EQ(read_ec.get(), io::errc::cancelled);
}

TEST_F(Io, AsyncPipeCloseCancelsAllReads)
{
    auto [fd_read, fd_write] = create_pipe();
    result<io::errc> first;
    result<io::errc> second;

    [](io::executor& e, os::posix::scoped_fd fd, result<io::errc>& first, result<io::errc>& second) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe pipe(e, std::move(fd));

        // each waits on the pipe by the time the call returns
        auto reader = [](async_pipe& pipe, result<io::errc>& got) -> io::bg_task {
            std::array<std::byte, 16> buffer;
            std::size_t read = 0;
            io::errc ec = io::errc::ok;
            co_await pipe.async_read(buffer, read, ec);
            got.set(ec);
        };
        reader(pipe, first);
        reader(pipe, second);

        pipe.close();
    }(e, std::move(fd_read), first, second);

    EXPECT_EQ(first.get(), io::errc::cancelled);
    EXPECT_EQ(second.get(), io::errc::cancelled);
}

static void fill_pipe(const os::posix::scoped_fd& fd)
{
    ASSERT_NE(::fcntl(fd.get(), F_SETFL, ::fcntl(fd.get(), F_GETFL, 0) | O_NONBLOCK), -1);
    std::array<char, 4096> chunk {};
    while (::write(fd.get(), chunk.data(), chunk.size()) > 0) {}
    ASSERT_EQ(errno, EAGAIN);
}

TEST_F(Io, AsyncPipeCloseCancelsWrite)
{
    auto [fd_read, fd_write] = create_pipe();
    fill_pipe(fd_write);
    result<io::errc> write_ec;

    [](io::executor& e, os::posix::scoped_fd fd, result<io::errc>& write_ec) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe pipe(e, std::move(fd));

        // waits on the full pipe by the time the call returns
        [](async_pipe& pipe, result<io::errc>& write_ec) -> io::bg_task {
            std::array<std::byte, 16> buffer {};
            std::size_t writed = 0;
            io::errc ec = io::errc::ok;
            co_await pipe.async_write(buffer, writed, ec);
            write_ec.set(ec);
        }(pipe, write_ec);

        pipe.close(); // the writer is woken right here
    }(e, std::move(fd_write), write_ec);

    EXPECT_EQ(write_ec.get(), io::errc::cancelled);
}

TEST_F(Io, AsyncPipeReplaceKeepsReadWaiting)
{
    auto [first_read, first_write_unused] = create_pipe();
    auto [second_read, second_write] = create_pipe();
    result<io::errc> read_ec;
    result<char> got;

    [](io::executor& e, os::posix::scoped_fd first, os::posix::scoped_fd second_fd, os::posix::scoped_fd second_write, result<io::errc>& read_ec, result<char>& got) -> io::bg_task {
        co_await e.jump_to_return_void();

        const int old_fd = first.get();
        async_pipe pipe(e, std::move(first));

        // runs once the read below waits
        [](io::executor& e, async_pipe& pipe, os::posix::scoped_fd second_fd, os::posix::scoped_fd second_write, int old_fd) -> io::bg_task {
            co_await e.jump_to_return_void();
            pipe.replace(std::move(second_fd)); // the reader still waits, now on the second descriptor
            EXPECT_EQ(::fcntl(old_fd, F_GETFD), -1);
            EXPECT_TRUE(write_all(second_write.get(), "y"));
        }(e, pipe, std::move(second_fd), std::move(second_write), old_fd);

        std::array<std::byte, 16> buffer;
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        co_await pipe.async_read(buffer, read, ec);
        read_ec.set(ec);
        got.set(read == 1 ? static_cast<char>(buffer[0]) : '?');
    }(e, std::move(first_read), std::move(second_read), std::move(second_write), read_ec, got);

    EXPECT_EQ(read_ec.get(), io::errc::ok);
    EXPECT_EQ(got.get(), 'y');
}

TEST_F(Io, AsyncPipeReplaceKeepsWriteWaiting)
{
    auto [first_read_unused, first_write] = create_pipe();
    auto [second_read, second_write] = create_pipe();
    fill_pipe(first_write);
    result<io::errc> write_ec;
    result<char> got;

    [](io::executor& e, os::posix::scoped_fd first, os::posix::scoped_fd second_fd, os::posix::scoped_fd second_read, result<io::errc>& write_ec, result<char>& got) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe pipe(e, std::move(first));

        // runs once the write below waits
        [](io::executor& e, async_pipe& pipe, os::posix::scoped_fd second_fd) -> io::bg_task {
            co_await e.jump_to_return_void();
            pipe.replace(std::move(second_fd)); // the writer still waits, now on the empty second pipe
        }(e, pipe, std::move(second_fd));

        const std::array<std::byte, 1> buffer { std::byte { 'w' } };
        std::size_t writed = 0;
        io::errc ec = io::errc::ok;
        co_await pipe.async_write(buffer, writed, ec);
        write_ec.set(ec);

        char c = '?';
        if (ec == io::errc::ok) { // a blocking read would hang the executor if the write did not reach the second pipe
            EXPECT_EQ(::read(second_read.get(), &c, 1), 1);
        }
        got.set(c);
    }(e, std::move(first_write), std::move(second_write), std::move(second_read), write_ec, got);

    EXPECT_EQ(write_ec.get(), io::errc::ok);
    EXPECT_EQ(got.get(), 'w');
}

TEST_F(Io, AsyncPipeReplaceAfterClose)
{
    auto [first_read, first_write_unused] = create_pipe();
    auto [second_read, second_write] = create_pipe();
    result<io::errc> read_ec;
    result<char> got;

    [](io::executor& e, os::posix::scoped_fd first, os::posix::scoped_fd second_fd, os::posix::scoped_fd second_write, result<io::errc>& read_ec, result<char>& got) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe pipe(e, std::move(first));
        pipe.close();
        pipe.replace(std::move(second_fd));
        EXPECT_FALSE(pipe.closed());

        EXPECT_TRUE(write_all(second_write.get(), "z"));

        std::array<std::byte, 16> buffer;
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        co_await pipe.async_read(buffer, read, ec);
        read_ec.set(ec);
        got.set(read == 1 ? static_cast<char>(buffer[0]) : '?');
    }(e, std::move(first_read), std::move(second_read), std::move(second_write), read_ec, got);

    EXPECT_EQ(read_ec.get(), io::errc::ok);
    EXPECT_EQ(got.get(), 'z');
}

TEST_F(Io, AsyncPipeCloseThenReplaceWakesOnlyTheOldRead)
{
    auto [first_read, first_write_unused] = create_pipe();
    auto [second_read, second_write] = create_pipe();
    result<std::vector<io::errc>> got;

    [](io::executor& e, os::posix::scoped_fd first, os::posix::scoped_fd second_fd, os::posix::scoped_fd second_write, result<std::vector<io::errc>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe pipe(e, std::move(first));
        auto read = [](async_pipe& pipe, io::errc& ec, bool& done) -> io::task<void> {
            std::array<std::byte, 16> buffer;
            std::size_t n = 0;
            co_await pipe.async_read(buffer, n, ec);
            done = true;
        };
        io::errc old_ec = io::errc::unknown;
        io::errc new_ec = io::errc::unknown;
        bool old_done = false;
        bool new_done = false;
        auto old_read = read(pipe, old_ec, old_done).start();
        pipe.close();
        const io::errc old_at_close = old_done ? old_ec : io::errc::unknown;
        pipe.replace(std::move(second_fd));
        auto new_read = read(pipe, new_ec, new_done).start();
        co_await old_read;
        const io::errc new_after_close = new_done ? new_ec : io::errc::unknown; // waits on the new descriptor

        EXPECT_TRUE(write_all(second_write.get(), "z"));
        co_await new_read;
        got.set(std::vector<io::errc> { old_at_close, old_ec, new_after_close, new_ec });
    }(e, std::move(first_read), std::move(second_read), std::move(second_write), got);

    // unknown: still waits
    EXPECT_EQ(got.get(), (std::vector<io::errc> { io::errc::unknown, io::errc::cancelled, io::errc::unknown, io::errc::ok }));
}

// the old end must neither close the new descriptor nor wake the new read
TEST_F(Io, AsyncPipeReplaceFromBrokenRead)
{
    auto [first_read, first_write] = create_pipe();
    auto [second_read, second_write] = create_pipe();
    result<void> first_started;
    result<io::errc> first_ec;
    result<void> second_started;
    result<io::errc> second_ec;
    result<char> got;

    [](io::executor& e,
        os::posix::scoped_fd first,
        os::posix::scoped_fd second_fd,
        result<void>& first_started,
        result<io::errc>& first_ec,
        result<void>& second_started,
        result<io::errc>& second_ec,
        result<char>& got) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe pipe(e, std::move(first));

        std::array<std::byte, 16> buffer;
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        first_started.set();
        co_await pipe.async_read(buffer, read, ec);
        first_ec.set(ec);

        pipe.replace(std::move(second_fd));
        second_started.set();
        co_await pipe.async_read(buffer, read, ec);
        second_ec.set(ec);
        got.set(read == 1 ? static_cast<char>(buffer[0]) : '?');
    }(e, std::move(first_read), std::move(second_read), first_started, first_ec, second_started, second_ec, got);

    first_started.get();
    first_write.reset(); // the writer is gone: a bare POLLHUP if the reader waits already, the read gets the end anyway
    EXPECT_EQ(first_ec.get(), io::errc::connection_closed);

    second_started.get();
    auto [newset, oldset] = block_thread_sig_pipe(); // the write must fail, not kill the tests, if the second pipe was closed
    EXPECT_TRUE(write_all(second_write.get(), "x"));
    clear_thread_sigs(newset);
    unblock_thread_sigs(oldset);

    EXPECT_EQ(second_ec.get(), io::errc::ok);
    EXPECT_EQ(got.get(), 'x');
}

TEST_F(Io, AsyncPipeBrokenWhileWriteWaits)
{
    auto [fd_read, fd_write] = create_pipe();
    fill_pipe(fd_write);
    result<void> write_started;
    result<io::errc> write_ec;

    [](io::executor& e, os::posix::scoped_fd fd, result<void>& write_started, result<io::errc>& write_ec) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe pipe(e, std::move(fd));

        std::array<std::byte, 16> buffer {};
        std::size_t writed = 0;
        io::errc ec = io::errc::ok;
        write_started.set();
        co_await pipe.async_write(buffer, writed, ec);
        write_ec.set(ec);
    }(e, std::move(fd_write), write_started, write_ec);

    write_started.get();
    fd_read.reset(); // the reader is gone, the writer gets a bare POLLERR

    EXPECT_EQ(write_ec.get(), io::errc::connection_broken);
}

namespace
{
std::atomic<int> sigpipe_count { 0 };
}

// with room in the pipe poll() gives POLLOUT with POLLERR: the writer must not write
TEST_F(Io, AsyncPipeWriteWithoutReaderRaisesNoSigpipe)
{
    struct sigaction counting {};
    counting.sa_handler = [](int) { sigpipe_count.fetch_add(1); };
    struct sigaction old {};
    ASSERT_EQ(::sigaction(SIGPIPE, &counting, &old), 0);
    NIO_ON_SCOPE_EXIT
    {
        ::sigaction(SIGPIPE, &old, nullptr);
    };
    sigpipe_count = 0;

    auto [fd_read, fd_write] = create_pipe();
    fd_read.reset();
    result<io::errc> write_ec;

    [](io::executor& e, os::posix::scoped_fd fd, result<io::errc>& write_ec) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe pipe(e, std::move(fd));

        std::array<std::byte, 16> buffer {};
        std::size_t writed = 0;
        io::errc ec = io::errc::ok;
        co_await pipe.async_write(buffer, writed, ec);
        write_ec.set(ec);
    }(e, std::move(fd_write), write_ec);

    EXPECT_EQ(write_ec.get(), io::errc::connection_broken);
    EXPECT_EQ(sigpipe_count.load(), 0);
}

TEST_F(Io, AsyncStdInRead)
{
    bool redirected = false;
    auto [fd_read, fd_write] = create_pipe();

    auto old_stdin = nio::os::posix::scoped_fd(dup(STDIN_FILENO));

    ASSERT_TRUE(old_stdin);

    if (dup2(fd_read.get(), STDIN_FILENO) != -1)
        redirected = true;

    NIO_ON_SCOPE_EXIT
    {
        if (redirected)
            dup2(old_stdin.get(), STDIN_FILENO);
    };

    result<void> read_ok;
    result<void> client_write_ok;

    [](io::executor& e, result<void>& read_ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe async_pipe(e, std_in);

        std::string text;
        text.resize(1024);

        std::span<std::byte> view = std::as_writable_bytes(std::span(text));
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        co_await async_pipe.async_read(view, read, ec);

        if (strlen(test_text) != read)
            co_return;

        text.resize(read);

        if (ec != io::errc::ok || read == 0)
            co_return;

        if (text.compare(test_text))
            co_return;

        read_ok.set();
    }(e, read_ok);

    jthread client_thread([fd = std::move(fd_write), &client_write_ok]() mutable {
        std::string data = test_text;
        if (!write_all(fd.get(), test_text))
            return;
        client_write_ok.set();
    });

    read_ok.get();
    client_write_ok.get();
}

TEST_F(Io, AsyncPipeWriteMoreThanThePipeHolds)
{
    constexpr std::size_t size = 1024 * 1024;
    auto [fd_read, fd_write] = create_pipe();
    result<io::errc> write_ec;
    result<std::size_t> writed;
    // a pattern: a piece repeated or skipped by the write shows in the bytes read
    std::vector<std::byte> data(size);
    for (std::size_t i = 0; i < size; ++i) {
        data[i] = static_cast<std::byte>(i % 251);
    }

    [](io::executor& e, os::posix::scoped_fd fd, std::span<const std::byte> data, result<io::errc>& write_ec, result<std::size_t>& writed)
        -> io::bg_task {
        co_await e.jump_to_return_void();
        async_pipe pipe(e, std::move(fd));
        std::size_t n = 0;
        io::errc ec = io::errc::ok;
        co_await pipe.async_write(data, n, ec);
        write_ec.set(ec);
        writed.set(n);
    }(e, std::move(fd_write), data, write_ec, writed);

    std::vector<std::byte> got(size);
    std::size_t got_size = 0;
    while (got_size < size) {
        const ssize_t n = ::read(fd_read.get(), got.data() + got_size, size - got_size);
        ASSERT_GT(n, 0);
        got_size += static_cast<std::size_t>(n);
    }

    EXPECT_EQ(write_ec.get(), io::errc::ok);
    EXPECT_EQ(writed.get(), size);
    EXPECT_TRUE(got == data);
}

#if defined(__linux__)
// macOS can not open an anonymous pipe again: it is duplicated, O_NONBLOCK is shared
TEST_F(Io, AsyncStdInStaysOpenAndBlocking)
{
    auto [fd_read, fd_write] = create_pipe();
    auto old_stdin = nio::os::posix::scoped_fd(dup(STDIN_FILENO));
    ASSERT_TRUE(old_stdin);
    ASSERT_NE(dup2(fd_read.get(), STDIN_FILENO), -1);
    NIO_ON_SCOPE_EXIT
    {
        dup2(old_stdin.get(), STDIN_FILENO);
    };

    // the status flags while the pipe is open, the descriptor flags after it is destroyed
    result<std::pair<int, int>> flags;
    [](io::executor& e, result<std::pair<int, int>>& flags) -> io::bg_task {
        co_await e.jump_to_return_void();
        int status_flags = 0;
        {
            async_pipe pipe(e, std_in);
            status_flags = ::fcntl(STDIN_FILENO, F_GETFL);
        }
        flags.set(std::pair { status_flags, ::fcntl(STDIN_FILENO, F_GETFD) });
    }(e, flags);

    const auto [status_flags, fd_flags] = flags.get();
    EXPECT_FALSE(status_flags & O_NONBLOCK);
    EXPECT_EQ(fd_flags, 0) << "stdin was closed";
}
#endif

TEST_F(Io, AsyncStdInFromFifoWithoutWriterDoesNotBlock)
{
    const std::string path = std::format("/tmp/nio-common-test-{}.fifo", ::getpid());
    ::unlink(path.c_str());
    ASSERT_EQ(::mkfifo(path.c_str(), 0600), 0);
    NIO_ON_SCOPE_EXIT
    {
        ::unlink(path.c_str());
    };
    os::posix::scoped_fd reader(::open(path.c_str(), O_RDONLY | O_NONBLOCK));
    ASSERT_TRUE(reader);

    auto old_stdin = nio::os::posix::scoped_fd(dup(STDIN_FILENO));
    ASSERT_TRUE(old_stdin);
    ASSERT_NE(dup2(reader.get(), STDIN_FILENO), -1);
    NIO_ON_SCOPE_EXIT
    {
        dup2(old_stdin.get(), STDIN_FILENO);
    };

    result<void> opened;
    [](io::executor& e, result<void>& opened) -> io::bg_task {
        co_await e.jump_to_return_void();
        async_pipe pipe(e, std_in);
        opened.set();
    }(e, opened);

    EXPECT_NO_THROW(opened.get(1s));
    // a writer lets an open() that waits for one go on, the executor thread is not left stuck
    os::posix::scoped_fd writer(::open(path.c_str(), O_WRONLY | O_NONBLOCK));
}

TEST_F(Io, AsyncStdOutWrite)
{
    bool redirected = false;
    auto [fd_read, fd_write] = create_pipe();

    auto old_stdout = nio::os::posix::scoped_fd(dup(STDOUT_FILENO));

    ASSERT_TRUE(old_stdout);

    if (dup2(fd_write.get(), STDOUT_FILENO) != -1)
        redirected = true;

    NIO_ON_SCOPE_EXIT
    {
        if (redirected)
            dup2(old_stdout.get(), STDOUT_FILENO);
    };

    result<void> client_read_ok;
    result<void> write_ok;

    [](io::executor& e, os::posix::scoped_fd /*fd_write*/, result<void>& write_ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe async_pipe(e, std_out);

        std::string text = test_text;
        text.resize(strlen(test_text));

        std::span<const std::byte> view = std::as_writable_bytes(std::span(text));
        std::size_t writed = 0;
        io::errc ec = io::errc::ok;
        co_await async_pipe.async_write(view, writed, ec);

        if (strlen(test_text) != writed)
            co_return;

        write_ok.set();
    }(e, std::move(fd_write), write_ok);

    jthread client_thread([fd = std::move(fd_read), &client_read_ok]() mutable {
        std::string data;
        std::string text = test_text;
        data.resize(1024);
        ssize_t received = ::read(fd.get(), data.data(), data.size());

        if (received != strlen(test_text))
            return;

        data.resize(received);

        if (data.compare(text))
            return;

        client_read_ok.set();
    });

    write_ok.wait();
    client_read_ok.wait();
    write_ok.get();
    client_read_ok.get();
}

TEST_F(Io, AsyncPipeMove)
{
    auto [fd_read, fd_write] = create_pipe();
    result<void> read_ok;
    result<void> client_write_ok;
    result<void> move_ok;

    [](io::executor& e, os::posix::scoped_fd fd, result<void>& read_ok, result<void> move_ok) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe async_pipe1(e, std::move(fd));
        async_pipe async_pipe2(std::move(async_pipe1));

        if (!async_pipe1.closed() || async_pipe2.closed())
            co_return;
        move_ok.set();

        std::string text;
        text.resize(1024);

        std::span<std::byte> view = std::as_writable_bytes(std::span(text));
        std::size_t read = 0;
        io::errc ec = io::errc::ok;
        co_await async_pipe2.async_read(view, read, ec);

        if (strlen(test_text) != read)
            co_return;

        text.resize(read);

        if (ec != io::errc::ok || read == 0)
            co_return;

        if (text.compare(test_text))
            co_return;

        read_ok.set();
    }(e, std::move(fd_read), read_ok, move_ok);

    jthread client_thread([fd = std::move(fd_write), &client_write_ok]() mutable {
        std::string data = test_text;
        if (!write_all(fd.get(), test_text))
            return;
        client_write_ok.set();
    });

    move_ok.get();
    read_ok.get();
    client_write_ok.get();
}

TEST_F(Io, AsyncPipeCloseOnReading)
{
    auto [fd_read, fd_write] = create_pipe();

    result<void> read_started;
    result<void> read_finished;

    [](io::executor& e, os::posix::scoped_fd fd, result<void>& read_started, result<void>& read_finished) -> io::bg_task {
        co_await e.jump_to_return_void();

        async_pipe async_pipe(e, std::move(fd));

        std::string text;
        text.resize(1024);

        std::span<std::byte> view = std::as_writable_bytes(std::span(text));
        std::size_t read = 0;
        io::errc ec = io::errc::ok;

        read_started.set();
        co_await async_pipe.async_read(view, read, ec);

        if (ec != io::errc::ok || read == 0) {
            read_finished.set();
        };
    }(e, std::move(fd_read), read_started, read_finished);

    jthread client_thread([fd = std::move(fd_write)]() mutable {
        fd.reset();
    });

    read_started.get();
    read_finished.get();
}

TEST_F(Io, AsyncPipeCloseOnWriting)
{
    auto [fd_read, fd_write] = create_pipe();

    result<void> write_started;
    result<void> write_finished;

    [](io::executor& e,
        os::posix::scoped_fd fd,
        result<void>& write_started,
        result<void>& write_finished) -> io::bg_task {
        co_await e.jump_to_return_void();
        auto [newset, oldset] = block_thread_sig_pipe();
        async_pipe async_pipe(e, std::move(fd));

        std::string text = test_text;
        text.resize(strlen(test_text));

        std::span<const std::byte> view = std::as_writable_bytes(std::span(text));
        std::size_t writed = 0;
        io::errc ec = io::errc::ok;

        std::this_thread::sleep_for(1s);

        write_started.set();
        co_await async_pipe.async_write(view, writed, ec);

        clear_thread_sigs(newset);
        unblock_thread_sigs(oldset);

        if (ec != io::errc::ok || writed == 0) {
            write_finished.set();
        };
    }(e, std::move(fd_write), write_started, write_finished);

    jthread client_thread([fd = std::move(fd_read)]() mutable {
        fd.reset();
    });

    write_started.get();
    write_finished.get();
}
