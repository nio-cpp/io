#pragma once

#include <chrono>
#include <functional>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "nio/core/error.hpp"
#include "nio/core/invariant.hpp"
#include "nio/io/base/readiness/fd_events.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/executor_base.hpp"

namespace nio::io
{

/*
Descriptor registry and event dispatch of readiness backends. A descriptor is watched only for the directions set by
fd_watcher::set_interest(), so poll() does not report POLLERR/POLLHUP nobody waits for.
`Slot` is what Derived keeps for a descriptor.
*/
template <typename Derived, typename Slot>
struct readiness_executor : io::executor_base<Derived>
{
    struct fd_watcher
    {
        fd_watcher() = default;

        fd_watcher(readiness_executor& e, int fd)
            : executor_(&e)
            , fd_(fd)
        {
            NIO_INVARIANT(fd != -1);
            executor_->fd_add(fd);
        }

        fd_watcher(fd_watcher&& rhs) noexcept
            : executor_(std::exchange(rhs.executor_, nullptr))
            , fd_(std::exchange(rhs.fd_, -1))
        {
        }

        fd_watcher& operator=(fd_watcher&& rhs) noexcept
        {
            if (this != &rhs) {
                reset();
                executor_ = std::exchange(rhs.executor_, nullptr);
                fd_ = std::exchange(rhs.fd_, -1);
            }
            return *this;
        }

        ~fd_watcher()
        {
            reset();
        }

        bool has_value() const noexcept { return executor_ != nullptr; }

        void reset()
        {
            if (executor_) {
                executor_->fd_drop(fd_);
                executor_ = nullptr;
                fd_ = -1;
            }
        }

        // io::errc::ok when the descriptor got events, io::errc::stopping_executor when the executor stops
        std::function<void(io::errc)>& on_fd_update() { return executor_->fd_get(fd_).on_fd_update; }

        // The directions to watch, none by default; nothing on an empty watcher
        void set_interest(bool read, bool write)
        {
            if (executor_) {
                executor_->fd_set_interest(fd_, read, write);
            }
        }

        // What the last wait reported, valid in the callback only
        const io::fd_events& events() const { return executor_->fd_get(fd_).events; }

    private:
        readiness_executor* executor_ = nullptr;
        int fd_ = -1;
    };

    fd_watcher fd_watch(int fd)
    {
        return fd_watcher(*this, fd);
    }

protected:
    // Private hooks are fine if Derived befriends readiness_executor<Derived, Slot> and executor_base<Derived>
    readiness_executor()
    {
        static_assert(
            requires(Derived& d, int fd, Slot& slot, bool read, bool write, std::optional<std::chrono::nanoseconds> wait) {
                d.wakeup(); // as for executor_base
                d.poller_register(fd, slot); // starts watching the descriptor, for no direction
                d.poller_deregister(fd, slot);
                d.poller_reregister(fd, slot, read, write); // the directions from now on, applied by the next wait
                d.wait_events(wait); // waits, writes into events_of(fd), dispatch() with the descriptors that got some
            },
            "Derived must provide wakeup(), poller_register/deregister/reregister(), wait_events(wait)");
    }

    ~readiness_executor() = default;

    // The events of `fd` for the current dispatch, nullptr if it is not watched
    io::fd_events* events_of(int fd)
    {
        auto it = fd_entries_.find(fd);
        return it == fd_entries_.end() ? nullptr : &it->second.events;
    }

    Slot* slot_of(int fd)
    {
        auto it = fd_entries_.find(fd);
        return it == fd_entries_.end() ? nullptr : &it->second.slot;
    }

    // Runs the callback of each of `fds` once, then forgets their events
    void dispatch(std::span<const int> fds)
    {
        for (int fd : fds) {
            auto it = fd_entries_.find(fd);
            if (it == fd_entries_.end()) {
                continue;
            }
            if (it->second.on_fd_update) {
                it->second.on_fd_update(io::errc::ok);
            }
            // the callback may have dropped the descriptor or run a nested wait
            it = fd_entries_.find(fd);
            if (it != fd_entries_.end()) {
                it->second.events = {};
            }
        }
    }

private:
    friend io::executor_base<Derived>;

    struct fd_entry
    {
        std::function<void(io::errc)> on_fd_update;
        io::fd_events events;
        Slot slot;
    };

    Derived& self() noexcept
    {
        return static_cast<Derived&>(*this);
    }

    void fd_add(int fd)
    {
        auto [it, inserted] = fd_entries_.try_emplace(fd);
        if (!inserted) {
            throw core::error("fd {} is watched already", fd);
        }
        try {
            self().poller_register(fd, it->second.slot);
        } catch (...) {
            fd_entries_.erase(it);
            throw;
        }
    }

    // A descriptor dropped already (by a callback of the stop) is not an error
    void fd_drop(int fd)
    {
        auto it = fd_entries_.find(fd);
        if (it == fd_entries_.end()) {
            return;
        }
        self().poller_deregister(fd, it->second.slot);
        fd_entries_.erase(it);
    }

    void fd_set_interest(int fd, bool read, bool write)
    {
        self().poller_reregister(fd, fd_get(fd).slot, read, write);
    }

    fd_entry& fd_get(int fd)
    {
        auto it = fd_entries_.find(fd);
        NIO_INVARIANT(it != fd_entries_.end());
        return it->second;
    }

    void poll(std::optional<std::chrono::nanoseconds> wait)
    {
        self().wait_events(wait);
    }

    // A snapshot: a callback may close its socket, which drops the descriptor from the registry
    void cancel_io()
    {
        std::vector<int> fds;
        fds.reserve(fd_entries_.size());
        for (const auto& [fd, _] : fd_entries_) {
            fds.push_back(fd);
        }
        for (int fd : fds) {
            auto it = fd_entries_.find(fd);
            if (it != fd_entries_.end() && it->second.on_fd_update) {
                it->second.on_fd_update(io::errc::stopping_executor);
            }
        }
    }

    static bool finish_cancelled_io() noexcept
    {
        return false;
    }

    std::unordered_map<int, fd_entry> fd_entries_;
};

}
