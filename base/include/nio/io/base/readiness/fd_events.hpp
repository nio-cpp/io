#pragma once

namespace nio::io
{

// One wait of poll or kqueue for a descriptor; only the directions it is watched for are reported
struct fd_events
{
    bool readable = false;
    bool writable = false;
    // POLLERR; kqueue reports such a socket readable and writable instead
    bool error = false;
    // the descriptor is not open (POLLNVAL)
    bool invalid = false;
    /*
    Not usable for the direction it is watched for: the next attempt fails, with the error of the system. poll(): an
    event other than readiness alone (POLLERR, POLLHUP, POLLNVAL without POLLIN and POLLOUT); kqueue: EV_EOF of the
    write filter, or EV_ERROR
    */
    bool broken = false;

    // the attempt reports a breakage with its error
    bool wakes_reader() const noexcept { return readable || broken; }
    bool wakes_writer() const noexcept { return writable || broken; }
};

}
