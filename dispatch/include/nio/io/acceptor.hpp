#pragma once

#include "nio/io/concepts.hpp"
#include "nio/io/socket.hpp"

#if defined(NIO_IO_LINUX)
#include <nio/io/base/readiness/acceptor.hpp>
#include <nio/linux_lib/basic_acceptor.hpp>
#elif defined(NIO_IO_KQUEUE)
#include <nio/io/base/readiness/acceptor.hpp>
#include <nio/kqueue_lib/basic_acceptor.hpp>
#elif defined(NIO_IO_WIN)
#include <nio/io/base/operation_based/acceptor.hpp>
#include <nio/win_lib/basic_acceptor.hpp>
#endif

namespace nio::io
{

#if defined(NIO_IO_LINUX)
using acceptor = io::readiness_acceptor<linux_lib::basic_acceptor>;
static_assert(acceptor_like<acceptor, socket>);
#elif defined(NIO_IO_KQUEUE)
using acceptor = io::readiness_acceptor<kqueue_lib::basic_acceptor>;
static_assert(acceptor_like<acceptor, socket>);
#elif defined(NIO_IO_WIN)
using acceptor = io::operation_based_acceptor<win_lib::basic_acceptor>;
static_assert(acceptor_like<acceptor, socket>);
#endif

}
