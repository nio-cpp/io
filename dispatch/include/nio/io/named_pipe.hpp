#pragma once

#include "nio/io/concepts.hpp"

#if defined(NIO_IO_WIN)
#include <nio/io/base/operation_based/socket.hpp>
#include <nio/win_lib/basic_pipe.hpp>
#endif

namespace nio::io
{

#if defined(NIO_IO_WIN)
// The server end comes from win_lib::pipe_acceptor, the client one from
// `named_pipe(e, win_lib::basic_pipe::connect(e, name, ec))`
using named_pipe = io::operation_based_socket<win_lib::basic_pipe>;
static_assert(socket_like<named_pipe>);
#endif

}
