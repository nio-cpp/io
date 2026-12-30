#pragma once

#include <chrono>
#include <optional>
#include <vector>

#include "nio/io/base/readiness/executor.hpp"
#include "nio/os/posix/scoped_fd.hpp"

struct kevent;

namespace nio::kqueue_lib
{

// Which filters of a watched descriptor exist in the kqueue and which of them are on
struct kqueue_slot
{
    bool read_added = false;
    bool write_added = false;
    bool read_on = false;
    bool write_on = false;
};

// The filters are level-triggered; a change of the watched directions goes with the next waiting kevent(), so it costs
// no system call of its own
struct executor : io::readiness_executor<executor, kqueue_slot>
{
    executor();
    ~executor();

private:
    friend io::executor_base<executor>;
    friend io::readiness_executor<executor, kqueue_slot>;

    void wakeup();
    void wait_events(std::optional<std::chrono::nanoseconds> wait);
    void poller_register(int fd, kqueue_slot& slot);
    void poller_deregister(int fd, kqueue_slot& slot);
    void poller_reregister(int fd, kqueue_slot& slot, bool read, bool write);

    os::posix::scoped_fd kq_;
    // for the next kevent()
    std::vector<struct kevent> changes_;
};

} // namespace nio::kqueue_lib
