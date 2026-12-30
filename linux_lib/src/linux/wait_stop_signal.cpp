#include "nio/linux_lib/wait_stop_signal.hpp"

#include <csignal>
#include <cstring>
#include <utility>

#include <sys/signalfd.h>
#include <unistd.h>

#include "nio/core/error.hpp"
#include "nio/core/invariant.hpp"
#include "nio/core/scope_exit.hpp"
#include "nio/io/cancel_scope.hpp"
#include "nio/io/suspend_and_awaiter.hpp"

namespace nio::linux_lib
{

namespace
{
    sigset_t make_mask()
    {
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGINT);
        sigaddset(&mask, SIGTERM);
        return mask;
    }

    void block_signals()
    {
        sigset_t mask = make_mask();
        pthread_sigmask(SIG_BLOCK, &mask, NULL);
        if (sigprocmask(SIG_BLOCK, &mask, nullptr) == -1)
            throw core::error("sigprocmask() block failed. Details: {}", strerror(errno));
    }

    void unblock_signals()
    {
        sigset_t mask = make_mask();
        pthread_sigmask(SIG_UNBLOCK, &mask, NULL);
        if (sigprocmask(SIG_UNBLOCK, &mask, nullptr) == -1)
            throw core::error("sigprocmask() unblock failed", strerror(errno));
    }
}

io::task<void> wait_stop_signal(linux_lib::executor& e, io::errc& ec)
{
    block_signals();
    NIO_ON_SCOPE_EXIT
    {
        unblock_signals();
    };

    sigset_t mask = make_mask();
    os::posix::scoped_fd fd = os::posix::scoped_fd(signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC));
    if (!fd)
        throw core::error("signalfd() failed. Details: {}", strerror(errno));

    // outlives the watcher and the scope_timer that resume it
    io::task_node waiter;
    executor::fd_watcher fd_watcher = e.fd_watch(fd.get());
    // the signal and the scope race for the wait: the first one resumes it
    bool waiting = false;

    // an event other than readability fails the wait
    fd_watcher.on_fd_update() = [&](io::errc ec) {
        if (!std::exchange(waiting, false)) {
            return;
        }
        waiter.status = ec == io::errc::ok && !fd_watcher.events().readable ? io::errc::unknown : ec;
        fd_watcher.set_interest(false, false);
        e.attach(&waiter);
    };

    // the scope ends the wait the same way the signal does
    io::cancel_scope* const scope = co_await io::this_coro::scope;
    io::scope_timer<linux_lib::executor> scope_timer;
    auto on_scope_end = [&](io::cancel_reason_e reason) {
        if (!std::exchange(waiting, false)) {
            return;
        }
        waiter.status = io::to_errc(reason);
        fd_watcher.set_interest(false, false);
        e.attach(&waiter);
    };

    auto after_suspend = [&] {
        waiting = true;
        fd_watcher.set_interest(true, false);
    };

    // a signal that came already is read at once
    for (;;) {
        struct signalfd_siginfo info;
        ssize_t n = ::read(fd.get(), &info, sizeof(info));

        if (n == sizeof(info)) {
            auto& signal = info.ssi_signo;
            if (signal == SIGINT || signal == SIGTERM) {
                ec = io::errc::ok;
                co_return;
            }
        } else if (n == -1) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                // one wait per arm: a scope that has ended while nobody waited leaves the timer disarmed
                scope_timer.arm(e, scope, on_scope_end);
                io::errc local_ec = co_await io::suspend_and_awaiter(waiter, after_suspend);
                scope_timer.disarm();
                if (local_ec != io::errc::ok) {
                    ec = local_ec;
                    co_return;
                }
                continue;
            } else {
                throw core::error("read() from signalfd failed: {}", strerror(errno));
            }
        } else {
            throw core::error("Partial read from signalfd: expected {}, got {}", sizeof(info), n);
        }
    }
}

}
