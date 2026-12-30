#pragma once

#include "nio/io/concepts.hpp"

#if defined(NIO_IO_LINUX)
#include <nio/io/base/readiness/socket.hpp>
#include <nio/linux_lib/basic_socket.hpp>
#elif defined(NIO_IO_KQUEUE)
#include <nio/io/base/readiness/socket.hpp>
#include <nio/kqueue_lib/basic_socket.hpp>
#elif defined(NIO_IO_WIN)
#include <nio/io/base/operation_based/socket.hpp>
#include <nio/win_lib/basic_socket.hpp>
#endif

namespace nio::io
{

#if defined(NIO_IO_LINUX)
using socket = io::readiness_socket<linux_lib::basic_socket>;
static_assert(socket_like<socket>);
#elif defined(NIO_IO_KQUEUE)
using socket = io::readiness_socket<kqueue_lib::basic_socket>;
static_assert(socket_like<socket>);
#elif defined(NIO_IO_WIN)
using socket = io::operation_based_socket<win_lib::basic_socket>;
static_assert(socket_like<socket>);
#endif

}
