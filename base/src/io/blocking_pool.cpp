#include "nio/io/blocking_pool.hpp"

#include <thread>

namespace nio::io
{

blocking_pool::blocking_pool(io::blocking_pool_settings_t settings)
    : settings_(settings)
{
    NIO_INVARIANT(settings_.max_threads >= 1 && settings_.min_threads <= settings_.max_threads);
    try {
        std::lock_guard lock(mutex_);
        while (threads_ < settings_.min_threads) {
            start_thread_locked();
        }
    } catch (...) {
        // the threads started already refer to this pool
        stop(io::timeout_t::infinity);
        throw;
    }
}

blocking_pool::~blocking_pool()
{
    stop(io::timeout_t::infinity);
}

bool blocking_pool::stop(io::timeout_t timeout)
{
    // what is left wakes its waiters as it is destroyed
    queue_.close();
    std::unique_lock lock(mutex_);
    const auto ended = [this] { return threads_ == 0; };
    if (timeout.is_infinity()) {
        threads_ended_.wait(lock, ended);
        return true;
    }
    return threads_ended_.wait_for(lock, *timeout, ended);
}

void blocking_pool::push(io::details::blocking_work_t w) noexcept
{
    std::lock_guard lock(mutex_);
    using push_e = core::mpmc_queue<io::details::blocking_work_t>::push_e;
    if (queue_.push(std::move(w)) == push_e::queued && threads_ < settings_.max_threads) {
        start_thread_locked();
    }
}

void blocking_pool::start_thread_locked()
{
    // detached: a thread above min_threads ends by itself and cannot join itself; stop() waits for threads_
    std::thread([this] { work_loop(); }).detach();
    ++threads_;
}

void blocking_pool::work_loop()
{
    for (;;) {
        if (std::optional<io::details::blocking_work_t> w = may_end_idle() ? queue_.pop_for(*settings_.idle_timeout) : queue_.pop()) {
            (*w)();
        } else if (try_end_idle()) {
            return;
        }
    }
}

bool blocking_pool::may_end_idle()
{
    std::lock_guard lock(mutex_);
    return !settings_.idle_timeout.is_infinity() && threads_ > settings_.min_threads;
}

bool blocking_pool::try_end_idle()
{
    std::lock_guard lock(mutex_);
    if (!queue_.closed()) {
        if (threads_ <= settings_.min_threads) {
            return false; // others above min_threads have ended meanwhile
        }
        if (!queue_.empty()) {
            return false; // a work has come that push() counted this thread for
        }
    }
    // the last touch of the pool: stop() may destroy it once the lock is released
    if (--threads_ == 0) {
        threads_ended_.notify_all();
    }
    return true;
}

}
