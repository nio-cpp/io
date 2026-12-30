#include <csignal>
#include <cstdlib>
#include <thread>

#include <sys/wait.h>
#include <unistd.h>

#include <gtest/gtest.h>

#include "nio/io/executor.hpp"
#include "nio/linux_lib/wait_stop_signal.hpp"
#include "nio/os/posix/scoped_fd.hpp"
#include "utils_posix.hpp"

using namespace nio;

namespace
{

io::bg_task wait_and_stop(io::executor& e, bool& got)
{
    io::errc ec = io::errc::ok;
    co_await linux_lib::wait_stop_signal(e, ec);
    got = ec == io::errc::ok;
    e.stop();
}

[[noreturn]] void child(int ready_fd)
{
    io::executor e;
    bool got = false;
    wait_and_stop(e, got); // the main thread, before the thread below
    std::thread worker([] { ::pause(); });
    worker.detach();
    if (!write_all(ready_fd, "r")) {
        std::_Exit(2);
    }
    e.run();
    std::_Exit(got ? 0 : 1);
}

}

// a new thread inherits the blocked signals
TEST(WaitStopSignal, ThreadStartedAfterTheCallDoesNotTakeTheSignal)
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
