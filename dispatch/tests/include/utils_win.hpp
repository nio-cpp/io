#pragma once

#include <atomic>
#include <chrono>
#include <latch>
#include <span>
#include <thread>

#include <nio/io/executor.hpp>
#include <nio/os/win/scoped_socket.hpp>

#include "consts.hpp"

using namespace std::chrono;
using namespace nio;

namespace io = nio::io;
namespace iow = nio::win_lib;

nio::os::win::scoped_socket connect_tcp_socket(const char* address, int port, std::chrono::milliseconds timeout = default_timeout);
std::pair<nio::os::win::scoped_socket, nio::os::win::scoped_socket> create_socket_pair();

void close_with_reset(nio::os::win::scoped_socket sock);

// Wine runs the Windows tests in CI
bool running_under_wine() noexcept;
