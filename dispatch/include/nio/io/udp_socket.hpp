#pragma once

#include "nio/io/concepts.hpp"

#if defined(NIO_IO_LINUX)
#include <nio/io/base/readiness/udp_socket.hpp>
#include <nio/linux_lib/udp_ops.hpp>
#elif defined(NIO_IO_KQUEUE)
#include <nio/io/base/readiness/udp_socket.hpp>
#include <nio/kqueue_lib/udp_ops.hpp>
#elif defined(NIO_IO_WIN)
#include <nio/io/base/operation_based/udp_socket.hpp>
#include <nio/win_lib/basic_udp_socket.hpp>
#endif

namespace nio::io
{

#if defined(NIO_IO_LINUX)
using udp_socket = readiness_udp_socket<linux_lib::udp_ops>;
static_assert(udp_socket_like<udp_socket>);
#elif defined(NIO_IO_KQUEUE)
using udp_socket = readiness_udp_socket<kqueue_lib::udp_ops>;
static_assert(udp_socket_like<udp_socket>);
#elif defined(NIO_IO_WIN)
using udp_socket = operation_based_udp_socket<win_lib::basic_udp_socket>;
static_assert(udp_socket_like<udp_socket>);
#endif

}
