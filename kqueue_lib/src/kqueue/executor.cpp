#include "nio/kqueue_lib/executor.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <utility>
#include <vector>

#include <unistd.h>

#include <nio/core/error.hpp>
#include <nio/core/invariant.hpp>

#include <sys/event.h>

#include "nio/os/posix/timespec.hpp"

namespace nio::kqueue_lib
{

static constexpr uintptr_t WAKEUP_IDENT = 1;

namespace
{
    // Adds the filter on the first use, then switches it on and off
    void change(std::vector<struct kevent>& changes, int fd, short filter, bool& added, bool& on, bool want)
    {
        if (want == on) {
            return;
        }
        struct kevent kev;
        if (want) {
            EV_SET(&kev, fd, filter, added ? EV_ENABLE : EV_ADD | EV_ENABLE, 0, 0, nullptr);
            added = true;
        } else {
            EV_SET(&kev, fd, filter, EV_DISABLE, 0, 0, nullptr);
        }
        on = want;
        changes.push_back(kev);
    }
}

executor::executor()
{
    kq_ = os::posix::scoped_fd(::kqueue());
    if (!kq_)
        throw core::error("kqueue() failed: {}", strerror(errno));

    struct kevent kev;
    EV_SET(&kev, WAKEUP_IDENT, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, nullptr);
    if (::kevent(kq_.get(), &kev, 1, nullptr, 0, nullptr) == -1)
        throw core::error("kevent EVFILT_USER setup failed: {}", strerror(errno));
}

executor::~executor()
{
    cancel_all();
}

void executor::wakeup()
{
    struct kevent kev;
    EV_SET(&kev, WAKEUP_IDENT, EVFILT_USER, 0, NOTE_TRIGGER, 0, nullptr);
    NIO_INVARIANT(::kevent(kq_.get(), &kev, 1, nullptr, 0, nullptr) != -1);
}

void executor::poller_register(int, kqueue_slot&)
{
    // the filters are added when first switched on
}

void executor::poller_deregister(int fd, kqueue_slot& slot)
{
    // a filter whose addition is still in changes_ does not exist in the kqueue yet
    std::erase_if(changes_, [&](const struct kevent& kev) {
        if (static_cast<int>(kev.ident) != fd) {
            return false;
        }
        if (kev.flags & EV_ADD) {
            (kev.filter == EVFILT_READ ? slot.read_added : slot.write_added) = false;
        }
        return true;
    });

    struct kevent kev[2];
    int n = 0;
    if (slot.read_added)
        EV_SET(&kev[n++], fd, EVFILT_READ, EV_DELETE, 0, 0, nullptr);
    if (slot.write_added)
        EV_SET(&kev[n++], fd, EVFILT_WRITE, EV_DELETE, 0, 0, nullptr);
    // not checked: the filters of a descriptor closed meanwhile are gone with it
    if (n > 0)
        (void) ::kevent(kq_.get(), kev, n, nullptr, 0, nullptr);
    slot = {};
}

void executor::poller_reregister(int fd, kqueue_slot& slot, bool read, bool write)
{
    change(changes_, fd, EVFILT_READ, slot.read_added, slot.read_on, read);
    change(changes_, fd, EVFILT_WRITE, slot.write_added, slot.write_on, write);
}

void executor::wait_events(std::optional<std::chrono::nanoseconds> wait)
{
    struct timespec ts {};
    if (wait)
        ts = os::posix::to_timespec(*wait);

    // a callback below may run a nested wait_events()
    std::vector<struct kevent> changes = std::exchange(changes_, {});
    std::vector<struct kevent> events_buf(64);

    // the changes are applied before the wait; one that fails comes back as an event with EV_ERROR
    int n = ::kevent(kq_.get(), changes.data(), static_cast<int>(changes.size()), events_buf.data(), static_cast<int>(events_buf.size()), wait ? &ts : nullptr);
    if (n < 0) {
        if (errno == EINTR)
            return;
        throw core::error("kevent() failed: {}", strerror(errno));
    }

    // a descriptor may come twice, for reading and for writing: its events are merged, its callback runs once
    std::vector<int> ready;
    for (int i = 0; i < n; i++) {
        const struct kevent& ev = events_buf[static_cast<std::size_t>(i)];
        if (ev.filter == EVFILT_USER)
            continue;

        int fd = static_cast<int>(ev.ident);
        io::fd_events* events = events_of(fd);
        if (!events)
            continue;

        if (ev.flags & EV_ERROR) {
            events->error = true;
            events->broken = true;
        } else if (ev.filter == EVFILT_READ) {
            events->readable = true;
        } else if (ev.filter == EVFILT_WRITE) {
            events->writable = true;
            if (ev.flags & EV_EOF)
                events->broken = true;
        }
        if (std::ranges::find(ready, fd) == ready.end())
            ready.push_back(fd);
    }
    dispatch(ready);
}

} // namespace nio::kqueue_lib
