#pragma once

#include "nio/linux_lib/executor.hpp"

namespace nio::linux_lib
{

/*
Waits for SIGINT or SIGTERM and unblocks them when the wait ends, so another one stops the process at once.
NOTE: call it on the thread that runs `e` before other threads start, because the signals are blocked only for the
calling thread and the threads started after it, and one sent to an earlier thread kills the process
*/
io::task<void> wait_stop_signal(linux_lib::executor& e, io::errc& ec);

}
