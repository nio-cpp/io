#include <chrono>
#include <csignal>
#include <cstdlib>
#include <thread>
#include <utility>

#include <sys/wait.h>
#include <unistd.h>

#include <gtest/gtest.h>
#include <gtest_formatter.hpp>
#include <result.hpp>

#include "nio/io/cancel_scope.hpp"
#include "nio/io/executor.hpp"
#include "nio/kqueue_lib/wait_stop_signal.hpp"
#include "nio/os/posix/scoped_fd.hpp"
#include "test_io.hpp"
#include "utils_posix.hpp"

using namespace std::chrono_literals;

namespace
{

io::bg_task wait_and_stop(io::executor& e, bool& got)
{
    io::errc ec = io::errc::ok;
    co_await kqueue_lib::wait_stop_signal(e, ec);
    got = ec == io::errc::ok;
    e.stop();
}

[[noreturn]] void child(int ready_fd)
{
    std::thread worker([] {
        for (;;) {
            ::pause();
        }
    });
    worker.detach();
    io::executor e;
    bool got = false;
    wait_and_stop(e, got);
    if (!write_all(ready_fd, "r")) {
        std::_Exit(2);
    }
    e.run();
    std::_Exit(got ? 0 : 1);
}

}

TEST(WaitStopSignal, ThreadStartedBeforeTheCallDoesNotTakeTheSignal)
{
    int fds[2];
    ASSERT_EQ(::pipe(fds), 0);
    os::posix::scoped_fd ready_read(fds[0]);
    os::posix::scoped_fd ready_write(fds[1]);

    const pid_t pid = ::fork();
    ASSERT_NE(pid, -1);
    if (pid == 0) {
        child(ready_write.get());
    }
    // the read below gets EOF if the child dies before it writes
    ready_write.reset();

    char byte = 0;
    ASSERT_EQ(::read(ready_read.get(), &byte, 1), 1);
    ASSERT_EQ(::kill(pid, SIGTERM), 0);

    int status = 0;
    ASSERT_EQ(::waitpid(pid, &status, 0), pid);
    EXPECT_FALSE(WIFSIGNALED(status)) << "killed by signal " << WTERMSIG(status);
    EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

TEST_F(Io, WaitStopSignalScopeEndsTheWait)
{
    result<std::pair<io::errc, bool>> got;

    [](io::executor& e, result<std::pair<io::errc, bool>>& got) -> io::bg_task {
        co_await e.jump_to_return_void();
        io::errc ec = io::errc::ok;
        co_await kqueue_lib::wait_stop_signal(e, ec).with_timeout(10ms);
        struct sigaction now {};
        ::sigaction(SIGTERM, nullptr, &now);
        got.set(std::pair { ec, now.sa_handler == SIG_DFL });
    }(e, got);

    EXPECT_EQ(got.get(), (std::pair { io::errc::timeout, true }));
}
