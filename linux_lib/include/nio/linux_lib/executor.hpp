#pragma once

#include <chrono>
#include <cstddef>
#include <optional>
#include <vector>

#include "nio/io/base/readiness/executor.hpp"
#include "nio/os/linux_lib/event.hpp"

struct pollfd;

namespace nio::linux_lib
{

// Where a watched descriptor is in the pollfd array
struct poll_slot
{
    std::size_t idx = 0;
};

struct executor : io::readiness_executor<executor, poll_slot>
{
    executor();
    ~executor();

private:
    friend io::executor_base<executor>;
    friend io::readiness_executor<executor, poll_slot>;

    void wakeup();
    void wait_events(std::optional<std::chrono::nanoseconds> wait);
    void poller_register(int fd, poll_slot& slot);
    void poller_deregister(int fd, poll_slot& slot);
    void poller_reregister(int fd, poll_slot& slot, bool read, bool write);

    os::linux_lib::event_reader event_reader_;
    os::linux_lib::event_writer event_writer_;
    // [0] is the eventfd, the watched descriptors follow
    std::vector<pollfd> pfds_;
};

}
