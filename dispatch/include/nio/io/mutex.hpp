#pragma once

#include "nio/io/base/mutex.hpp"
#include "nio/io/executor.hpp"

namespace nio::io
{

using mutex = io::basic_mutex<io::executor>;

} // namespace nio::io
