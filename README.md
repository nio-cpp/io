<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="https://raw.githubusercontent.com/nio-cpp/logo/main/svg/nio-logo-dark-transparent.svg">
    <img alt="nio" src="https://raw.githubusercontent.com/nio-cpp/logo/main/svg/nio-logo-light-transparent.svg" height="88">
  </picture>
</p>

<h3 align="center">nio-io</h3>

<p align="center">Coroutine input and output on executors, with a backend per platform</p>

<p align="center">
  <img alt="C++23" src="https://img.shields.io/badge/C%2B%2B-23-A3A3A3">
  <img alt="Linux, macOS, Windows" src="https://img.shields.io/badge/Linux%20%7C%20macOS%20%7C%20Windows-22C55E">
  <img alt="MIT or Apache 2.0" src="https://img.shields.io/badge/license-MIT%20%7C%20Apache--2.0-FBBF24">
</p>

<!-- shared:usage -->

## Usage

```cpp
#include <nio/core/log.hpp>
#include <nio/io/executor.hpp>

#include <chrono>

namespace io = nio::io;
using namespace std::chrono_literals;

io::bg_task greet(io::executor& executor)
{
    co_await executor.async_sleep_for(100ms);
    NIO_LOG_INFO("hello after 100 ms");
    executor.stop();
}

int main()
{
    io::executor executor;
    greet(executor);
    executor.run();
}
```

<!-- /shared -->

## Get it

Requirements:

- CMake 3.24+
- [CPM.cmake](https://github.com/cpm-cmake/CPM.cmake) 0.40+

```cmake
CPMAddPackage("gh:nio-cpp/io#main")
target_link_libraries(app PRIVATE nio::io)
```

Dependencies, downloaded at configure time:

| Dependency | Used for |
|---|---|
| [nio-cpp/core](https://github.com/nio-cpp/core) | base and OS utilities, with its dependencies |
| [kelcoro](https://github.com/kelbon/kelcoro) | coroutines |
| [Boost](https://www.boost.org) | Boost.Intrusive |

To list a dependency explicitly, put it before the libraries which depend on it.

If you prefer to manage the dependencies yourself, set `NIO_FETCH_DEPENDENCIES=OFF`: nothing is downloaded,
and the library looks for them with `find_package()`.
See the [own-dependencies](https://github.com/nio-cpp/examples/tree/main/own-dependencies) example.

More examples are in [nio-cpp/examples](https://github.com/nio-cpp/examples).

<!-- shared:components -->

## Components

| Component | Target | Namespace | What it is |
|---|---|---|---|
| `base` | `nio::io::base` | `nio::io` | platform independent: tasks, timers, `cancel_scope`, `wait_queue` |
| `dispatch` | `nio::io::dispatch` | `nio::io` | picks the platform: `io::executor`, sockets, acceptors, UDP, pipes |
| backends | `nio::io::linux_lib`, `kqueue_lib`, `win_lib`, `posix_lib` | `nio::linux_lib`, `nio::kqueue_lib`, `nio::win_lib`, `nio::posix_lib` | epoll, kqueue, IOCP; only the one of the target OS is built |

<!-- /shared -->

<!-- shared:options -->

## Options

| Option | Own build | As a dependency | What it controls |
|---|---|---|---|
| `NIO_ENABLE_TESTING` | ON | OFF | tests |
| `NIO_ENABLE_INSTALL` | ON | OFF | install rules |
| `NIO_IO_BACKEND` | `AUTO` | `AUTO` | `LINUX`, `WIN`, `KQUEUE`, `OFF` |
| `NIO_ENABLE_WINE_SETUP` | ON | OFF | set up wine to run the tests of a Windows cross build |
| `NIO_DEPS_TAG` | `main` | `main` | git tag of the nio dependencies <!-- public --> |

<!-- /shared -->

## Development

```sh
cmake --preset debug-linux      # debug-macos, debug-windows
cmake --build build
ctest --test-dir build
```

<!-- shared:formatting -->

## Formatting

The code is formatted with `clang-format` of the major version pinned in `cmake/clang-format-version.cmake`.

```sh
cmake -S . -B build
cmake --build build --target format-check       # prints what differs
cmake --build build --target format             # reformats
cmake -DMODE=check -P cmake/format-run.cmake    # without configuring the project; -DMODE=format reformats
```

`clang-format-<version>` (or `clang-format` of that major version) is taken from `PATH`. Another path: `-DNIO_CLANG_FORMAT=<path>`, any version: `-DNIO_FORMAT_USE_SYSTEM=ON`.

<!-- /shared -->

### Installing clang-format

Static binaries of the pinned version for Linux, macOS and Windows: [clang-format-static](https://github.com/nio-cpp/clang-format-static/blob/main/docs/install.md).
