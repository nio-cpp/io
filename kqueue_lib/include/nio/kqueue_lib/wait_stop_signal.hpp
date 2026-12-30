#pragma once

#include "nio/io/errc.hpp"
#include "nio/io/tasks.hpp"
#include "nio/kqueue_lib/executor.hpp"

namespace nio::kqueue_lib
{

// Waits for SIGINT or SIGTERM sent to the process, which ignores them while it waits and restores the handlers after
io::task<void> wait_stop_signal(kqueue_lib::executor& e, io::errc& ec);

}
