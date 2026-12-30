#include "nio/linux_lib/executor.hpp"

#include <cstring>

#include <poll.h>

#include <nio/core/error.hpp>
#include <nio/core/invariant.hpp>

#include "nio/os/posix/poll.hpp"
#include "nio/os/posix/timespec.hpp"

namespace nio::linux_lib
{

namespace
{
    constexpr std::size_t eventfd_slot = 0;
    constexpr std::size_t first_watched = eventfd_slot + 1;

    // ppoll() skips a negative descriptor; ~fd keeps the number, 0 included
    int real_fd(const pollfd& pfd) noexcept
    {
        return pfd.fd < 0 ? ~pfd.fd : pfd.fd;
    }

    io::fd_events to_events(short revents) noexcept
    {
        return io::fd_events {
            .readable = os::posix::poll_utils::is(revents, POLLIN),
            .writable = os::posix::poll_utils::is(revents, POLLOUT),
            .error = os::posix::poll_utils::is(revents, POLLERR),
            .invalid = os::posix::poll_utils::is(revents, POLLNVAL),
            .broken = !os::posix::poll_utils::is_expected(revents),
        };
    }
}

executor::executor()
    : event_reader_(os::linux_lib::event_reader::make())
    , event_writer_(event_reader_.make_writer())
{
    pfds_.emplace_back(pollfd {
        .fd = event_reader_.fd(),
        .events = POLLIN,
        .revents = 0,
    });
}

executor::~executor()
{
    cancel_all();
}

void executor::wakeup()
{
    event_writer_.signal();
}

void executor::wait_events(std::optional<std::chrono::nanoseconds> wait)
{
    timespec ts {};
    if (wait)
        ts = os::posix::to_timespec(*wait);
    int ret = ::ppoll(pfds_.data(), pfds_.size(), wait ? &ts : nullptr, nullptr);
    if (ret < 0) {
        // A signal with a handler interrupts ppoll() whatever SA_RESTART says: nothing is ready, the next iterate() polls
        // again
        if (errno == EINTR)
            return;
        throw core::error("ppoll failed: {}", strerror(errno));
    }

    if (pfds_[eventfd_slot].revents & POLLIN) {
        event_reader_.read();
    }

    // taken before the callbacks: a callback may add or drop descriptors, which moves the entries of pfds_
    std::vector<int> ready;
    for (std::size_t idx = first_watched; idx < pfds_.size(); idx++) {
        const pollfd& pfd = pfds_[idx];
        if (pfd.revents == 0)
            continue;
        io::fd_events* events = events_of(pfd.fd);
        NIO_INVARIANT(events);
        *events = to_events(pfd.revents);
        ready.push_back(pfd.fd);
    }
    dispatch(ready);
}

/*
Off until somebody waits (poller_reregister()): POLLERR/POLLHUP come even with events == 0, so a broken socket nobody
reads would wake every ppoll(). A negative descriptor is skipped, revents stays 0 (POSIX), and the entry keeps its
place in pfds_; ~fd, not -fd, so that descriptor 0 is off too
*/
void executor::poller_register(int fd, poll_slot& slot)
{
    pfds_.emplace_back(pollfd {
        .fd = ~fd,
        .events = 0,
        .revents = 0,
    });
    slot.idx = pfds_.size() - 1;
}

void executor::poller_deregister(int, poll_slot& slot)
{
    NIO_INVARIANT(first_watched <= slot.idx && slot.idx < pfds_.size());
    if (slot.idx != pfds_.size() - 1) {
        pfds_[slot.idx] = pfds_.back();
        poll_slot* moved = slot_of(real_fd(pfds_[slot.idx]));
        NIO_INVARIANT(moved);
        moved->idx = slot.idx;
    }
    pfds_.pop_back();
}

void executor::poller_reregister(int fd, poll_slot& slot, bool read, bool write)
{
    NIO_INVARIANT(first_watched <= slot.idx && slot.idx < pfds_.size());
    pollfd& pfd = pfds_[slot.idx];
    pfd.events = static_cast<short>((read ? POLLIN : 0) | (write ? POLLOUT : 0));
    pfd.fd = read || write ? fd : ~fd;
}

}
