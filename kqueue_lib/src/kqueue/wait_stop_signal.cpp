#include "nio/kqueue_lib/wait_stop_signal.hpp"

#include <array>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <utility>

#include <sys/event.h>

#include "nio/core/error.hpp"
#include "nio/io/cancel_scope.hpp"
#include "nio/io/suspend_and_awaiter.hpp"
#include "nio/os/posix/scoped_fd.hpp"

namespace nio::kqueue_lib
{

namespace
{
    constexpr std::array stop_signals { SIGINT, SIGTERM };

    // A kqueue of its own that gets readable when a stop signal comes
    os::posix::scoped_fd watch_stop_signals()
    {
        os::posix::scoped_fd kq(::kqueue());
        if (!kq) {
            throw core::error("kqueue() failed: {}", strerror(errno));
        }
        std::array<struct kevent, stop_signals.size()> changes {};
        for (std::size_t i = 0; i < stop_signals.size(); ++i) {
            EV_SET(&changes[i], stop_signals[i], EVFILT_SIGNAL, EV_ADD, 0, 0, nullptr);
        }
        if (::kevent(kq.get(), changes.data(), static_cast<int>(changes.size()), nullptr, 0, nullptr) == -1) {
            throw core::error("kevent() EVFILT_SIGNAL failed: {}", strerror(errno));
        }
        return kq;
    }

    // The stop signals ignored while it lives: kqueue records them anyway, their default action would kill the process
    struct ignored_stop_signals
    {
        ignored_stop_signals()
        {
            struct sigaction ignore {};
            ignore.sa_handler = SIG_IGN;
            sigemptyset(&ignore.sa_mask);
            for (std::size_t i = 0; i < stop_signals.size(); ++i) {
                if (::sigaction(stop_signals[i], &ignore, &old_[i]) == -1) {
                    restore(i);
                    throw core::error("sigaction({}) failed: {}", stop_signals[i], strerror(errno));
                }
            }
        }

        ignored_stop_signals(ignored_stop_signals&&) = delete;
        ignored_stop_signals& operator=(ignored_stop_signals&&) = delete;

        ~ignored_stop_signals()
        {
            restore(stop_signals.size());
        }

    private:
        void restore(std::size_t n) noexcept
        {
            for (std::size_t i = 0; i < n; ++i) {
                (void) ::sigaction(stop_signals[i], &old_[i], nullptr);
            }
        }

        std::array<struct sigaction, stop_signals.size()> old_ {};
    };
}

io::task<void> wait_stop_signal(kqueue_lib::executor& e, io::errc& ec)
{
    // watched before they are ignored: one that comes in between is not lost
    os::posix::scoped_fd kq = watch_stop_signals();
    ignored_stop_signals ignored;

    // outlives the watcher and the scope_timer that resume it
    io::task_node waiter;
    executor::fd_watcher fd_watcher = e.fd_watch(kq.get());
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
    io::scope_timer<kqueue_lib::executor> scope_timer;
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

    // a signal that came already is taken at once
    for (;;) {
        struct kevent event {};
        const struct timespec now {};
        const int n = ::kevent(kq.get(), nullptr, 0, &event, 1, &now);
        if (n == 1) {
            ec = io::errc::ok;
            co_return;
        }
        if (n == -1 && errno != EINTR) {
            throw core::error("kevent() for the stop signals failed: {}", strerror(errno));
        }
        // one wait per arm: a scope that has ended while nobody waited leaves the timer disarmed
        scope_timer.arm(e, scope, on_scope_end);
        const io::errc local_ec = co_await io::suspend_and_awaiter(waiter, after_suspend);
        scope_timer.disarm();
        if (local_ec != io::errc::ok) {
            ec = local_ec;
            co_return;
        }
    }
}

}
