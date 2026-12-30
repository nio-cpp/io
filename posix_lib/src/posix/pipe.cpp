#include "nio/posix_lib/pipe.hpp"

#include <csignal>
#include <cstring>
#include <format>
#include <optional>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nio/core/log.hpp>

#include "nio/core/error.hpp"
#include "nio/io/base/intrusive_impl.hpp"
#include "nio/io/base/wait_queue.hpp"
#include "nio/os/posix/scoped_fd.hpp"

namespace nio::posix_lib
{
struct async_pipe_impl : io::intrusive_impl<async_pipe_impl>
{
    async_pipe_impl(io::executor& e, os::posix::scoped_fd fd)
        : e_(e)
    {
        replace(std::move(fd));
    }

    async_pipe_impl(io::executor& e, std_in_t)
        : e_(e)
    {
        replace(own_std_stream(STDIN_FILENO));
    }

    async_pipe_impl(io::executor& e, std_out_t)
        : e_(e)
    {
        replace(own_std_stream(STDOUT_FILENO));
    }

    /*
    A descriptor of the pipe's own, so the stream stays open after the pipe. A pipe, a FIFO or a terminal is opened
    again, so that O_NONBLOCK does not reach the other holders of the stream; a regular file keeps the shared offset and
    a socket can not be opened again, so both are duplicated
    */
    static os::posix::scoped_fd own_std_stream(int std_fd)
    {
        struct stat st {};
        if (::fstat(std_fd, &st) == -1) {
            throw core::error("fstat({}) failed: {}", std_fd, strerror(errno));
        }
        if (const std::optional<std::string> path = reopen_path(std_fd, st)) {
            const int flags = ::fcntl(std_fd, F_GETFL);
            // O_NOCTTY keeps a session leader from taking the terminal, O_NONBLOCK keeps open() of a FIFO from waiting for
            // the other end; a write end without a reader fails with ENXIO and is duplicated
            os::posix::scoped_fd fd(::open(path->c_str(), (flags & (O_ACCMODE | O_APPEND)) | O_CLOEXEC | O_NOCTTY | O_NONBLOCK));
            if (fd) {
                return fd;
            }
        }
        os::posix::scoped_fd fd(::fcntl(std_fd, F_DUPFD_CLOEXEC, 0));
        if (!fd) {
            throw core::error("dup({}) failed: {}", std_fd, strerror(errno));
        }
        return fd;
    }

    // nullopt: duplicate the stream
    static std::optional<std::string> reopen_path(int std_fd, const struct stat& st)
    {
#if defined(__linux__)
        if (S_ISFIFO(st.st_mode) || S_ISCHR(st.st_mode)) {
            return std::format("/proc/self/fd/{}", std_fd);
        }
#else
        // /dev/fd/N of macOS duplicates the descriptor; a terminal is opened again by its name
        if (S_ISCHR(st.st_mode)) {
            if (const char* name = ::ttyname(std_fd)) {
                return name;
            }
        }
#endif
        return std::nullopt;
    }

    void set_nonblocking(os::posix::scoped_fd& fd)
    {
        int flags = fcntl(fd.get(), F_GETFL, 0);
        if (flags == -1)
            throw std::runtime_error("fcntl F_GETFL failed");
        if (fcntl(fd.get(), F_SETFL, flags | O_NONBLOCK) == -1)
            throw std::runtime_error("fcntl F_SETFL O_NONBLOCK failed");
    }

    void on_fd_update(io::errc ec)
    {
        auto _ = intrusive_from_this();
        if (ec != io::errc::ok) {
            notify_all(ec);
            return;
        }
        // copied: a woken waiter may close or replace the descriptor, the watcher with it
        const io::fd_events events = fd_watcher_.events();
        if (!closed() && events.wakes_reader() && !readers_.empty()) {
            io::task_node* waiter = readers_.pop_front();
            update_interest_events();
            NIO_INVARIANT(waiter->task);
            waiter->status = io::errc::ok;
            waiter->task.resume();
        }
        if (!closed() && events.wakes_writer() && !writers_.empty()) {
            io::task_node* waiter = writers_.pop_front();
            update_interest_events();
            NIO_INVARIANT(waiter->task);
            // the readers are gone, and write() would raise SIGPIPE, so the writer does not try
            waiter->status = events.error || events.broken ? io::errc::connection_broken : io::errc::ok;
            waiter->task.resume();
        }
        // also drops the interest of a waiter whose frame was destroyed while it waited
        update_interest_events();
    }

    void update_interest_events()
    {
        if (!closed()) {
            fd_watcher_.set_interest(!readers_.empty(), !writers_.empty());
        }
    }

    void close_impl()
    {
        (void) release_fd();
    }

    // The new descriptor is prepared before the old one is touched: if that throws, the pipe stays as it was
    void replace(os::posix::scoped_fd fd)
    {
        set_nonblocking(fd);
        io::executor::fd_watcher watcher = e_.fd_watch(fd.get());
        watcher.on_fd_update() = [&](io::errc ec) {
            on_fd_update(ec);
        };
        fd_watcher_ = std::move(watcher); // the old descriptor is not watched when it is closed
        fd_ = std::move(fd);
        // the ones that wait go on waiting on the new descriptor
        update_interest_events();
    }

    /*
    Wakes only those who wait now, so the ones who start waiting after a replace() get the new descriptor. They do not
    hold the pipe, the task that wakes them does
    */
    os::posix::scoped_fd release_fd(io::errc ec = io::errc::cancelled)
    {
        fd_watcher_.reset();
        os::posix::scoped_fd fd = std::move(fd_);
        io::resume_chain_later(e_, readers_.take_all(writers_.take_all()), ec, intrusive_from_this());
        return fd;
    }

    // Wakes only those who wait now: the ones that start waiting while being woken are left for the next event
    void notify_all(io::errc ec)
    {
        io::task_node* waiters = readers_.take_all(writers_.take_all());
        if (!waiters) {
            return;
        }
        update_interest_events();
        auto _ = intrusive_from_this();
        io::resume_chain(waiters, ec);
    }

    bool closed() const noexcept
    {
        return !fd_.has_value();
    }

    void read(std::span<std::byte> buffer, std::size_t& read, io::errc& ec)
    {
        ssize_t n = ::read(fd_.get(), buffer.data(), buffer.size());
        if (n == 0) {
            ec = io::errc::connection_closed; // EOF
            read = 0;
            return;
        }

        if (n == -1) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                ec = io::errc::would_block;
                read = 0;
                return;
            }
            if (errno == EINTR) {
                ec = io::errc::would_block;
                read = 0;
                return;
            }

            // errc has no room for it: the log keeps what it was
            NIO_LOG_DEBUG("[pipe] read failed: {}", strerror(errno));
            ec = io::errc::unknown;
            return;
        }

        read = static_cast<std::size_t>(n);
        ec = io::errc::ok;
    }

    void write(std::span<const std::byte> data, std::size_t& writed, io::errc& ec)
    {
        ssize_t n = ::write(fd_.get(), data.data(), data.size());

        if (n > 0) {
            writed += n;
            ec = io::errc::ok;
        } else if (n == 0) {
            ec = io::errc::connection_closed;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            ec = io::errc::would_block;
        } else if (errno == ECONNRESET || errno == EPIPE || errno == ECONNREFUSED) {
            ec = io::errc::connection_broken;
        } else {
            NIO_LOG_DEBUG("[pipe] write failed: {}", strerror(errno));
            ec = io::errc::unknown;
        }
    }

    io::task<void> async_read(std::span<std::byte> out_buffer, std::size_t& read, io::errc& ec);
    io::task<void> async_write(std::span<const std::byte> write_buffer, std::size_t& writed, io::errc& ec);

private:
    io::wait_queue<> readers_;
    io::wait_queue<> writers_;
    io::executor& e_;
    os::posix::scoped_fd fd_;
    io::executor::fd_watcher fd_watcher_;
};

io::task<void> async_pipe_impl::async_read(std::span<std::byte> out_buffer, std::size_t& read, io::errc& ec)
{
    read = 0;

    bool need_yield = true;
    for (;;) {
        this->read(out_buffer, read, ec);
        if (ec != io::errc::would_block) {
            break;
        }
        need_yield = false;
        ec = co_await readers_.wait(e_, io::queue_place_e::to_back, [this] { update_interest_events(); });
        if (ec != io::errc::ok) {
            co_return;
        }
    }
    if (need_yield) {
        co_await e_.yield();
    }
}

/*
Writes all of `data`. Unlike async_read(), waits for the readiness before each write: write() to a pipe whose readers
are gone raises SIGPIPE (a pipe has no MSG_NOSIGNAL), while the wait sees them gone (POLLERR) and fails the writer
without writing
*/
io::task<void> async_pipe_impl::async_write(std::span<const std::byte> data, std::size_t& writed, io::errc& ec)
{
    writed = 0;

    for (io::queue_place_e place = io::queue_place_e::to_back;; place = io::queue_place_e::to_front) {
        ec = co_await writers_.wait(e_, place, [this] { update_interest_events(); });
        if (ec != io::errc::ok || data.empty()) {
            co_return;
        }
        this->write(data.subspan(writed), writed, ec);
        if (ec != io::errc::ok && ec != io::errc::would_block) {
            co_return;
        }
        if (writed == data.size()) {
            ec = io::errc::ok;
            co_return;
        }
    }
}

async_pipe::async_pipe() = default;

async_pipe::async_pipe(io::executor& e, os::posix::scoped_fd fd)
    : pimpl_(core::make_intrusive<async_pipe_impl>(core::add_ref, e, std::move(fd)))
{
}

async_pipe::async_pipe(io::executor& e, std_in_t)
    : pimpl_(core::make_intrusive<async_pipe_impl>(core::add_ref, e, std_in))
{
}

async_pipe::async_pipe(io::executor& e, std_out_t)
    : pimpl_(core::make_intrusive<async_pipe_impl>(core::add_ref, e, std_out))
{
}

async_pipe::async_pipe(async_pipe&&) noexcept = default;
async_pipe& async_pipe::operator=(async_pipe&&) noexcept = default;

bool async_pipe::closed() const noexcept
{
    return !pimpl_ || pimpl_->closed();
}

void async_pipe::close()
{
    if (pimpl_) {
        pimpl_->close();
    }
}

void async_pipe::replace(os::posix::scoped_fd fd)
{
    NIO_INVARIANT(pimpl_);
    pimpl_->replace(std::move(fd));
}

io::task<void> async_pipe::async_read(std::span<std::byte> out_buffer, std::size_t& read, io::errc& ec)
{
    if (!closed()) {
        auto impl = pimpl_;
        co_return co_await impl->async_read(out_buffer, read, ec);
    }
    ec = io::errc::connection_closed;
    read = 0;
}

io::task<void> async_pipe::async_write(std::span<const std::byte> in_buffer, std::size_t& writed, io::errc& ec)
{
    if (!closed()) {
        auto impl = pimpl_;
        co_return co_await impl->async_write(in_buffer, writed, ec);
    }
    ec = io::errc::connection_closed;
    writed = 0;
}

async_pipe::~async_pipe()
{
    close();
}

}
