#pragma once

#include "nio/io/base/task_group.hpp"
#include "nio/io/executor.hpp"

namespace nio::io
{

template <typename T = void>
using task_group = io::basic_task_group<io::executor, T>;

} // namespace nio::io
