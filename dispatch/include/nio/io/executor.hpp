#pragma once

#include "nio/io/concepts.hpp"

#if defined(NIO_IO_LINUX)
#include <nio/linux_lib/executor.hpp>
#elif defined(NIO_IO_WIN)
#include <nio/win_lib/executor.hpp>
#elif defined(NIO_IO_KQUEUE)
#include <nio/kqueue_lib/executor.hpp>
#endif

namespace nio::io
{

#if defined(NIO_IO_LINUX)
using executor = nio::linux_lib::executor;
static_assert(executor_like<executor>);
#elif defined(NIO_IO_WIN)
using executor = nio::win_lib::executor;
static_assert(executor_like<executor>);
#elif defined(NIO_IO_KQUEUE)
using executor = nio::kqueue_lib::executor;
static_assert(executor_like<executor>);
#endif

}
