# Module dispatch of the io group (nio::io::dispatch)
#   include:   nio/io/
#   namespace: nio::io
# platform selection: executor, socket, acceptor, udp_socket, named_pipe and aliases io::executor, io::mutex,
# io::task_group. Linked to the backend at the group root.
# transport (io_transport) and plain_transport include io/executor.hpp and io/socket.hpp, i.e. depend on the selected platform:
# they need a backend, so dispatch is a library when NIO_IO_BACKEND != OFF (the backend is linked to it at the group root).
# Without a backend dispatch is empty (INTERFACE).
if(NIO_IO_BACKEND STREQUAL "OFF")
    add_library(nio-io-dispatch INTERFACE)
    target_link_libraries(nio-io-dispatch INTERFACE nio-io-base)
else()
    add_library(nio-io-dispatch
        src/io/plain_transport.cpp
        src/io/transport.cpp
    )
    target_include_directories(nio-io-dispatch PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
    target_link_libraries(nio-io-dispatch PUBLIC nio-io-base)
    target_compile_options(nio-io-dispatch PRIVATE -Wall -Wextra -Werror)
    set_target_properties(nio-io-dispatch PROPERTIES
        OUTPUT_NAME nio-io-dispatch
        VERSION 1.0.0
        SOVERSION 1
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
endif()
add_library(nio::io::dispatch ALIAS nio-io-dispatch)

# The dispatch target in the package is linked to the platform backend (and posix_lib), so the component requires them to be loaded
set(NIO_IO_DISPATCH_REQUIRES base)
if(NIO_IO_BACKEND STREQUAL "LINUX")
    list(APPEND NIO_IO_DISPATCH_REQUIRES linux_lib posix_lib)
elseif(NIO_IO_BACKEND STREQUAL "KQUEUE")
    list(APPEND NIO_IO_DISPATCH_REQUIRES kqueue_lib posix_lib)
elseif(NIO_IO_BACKEND STREQUAL "WIN")
    list(APPEND NIO_IO_DISPATCH_REQUIRES win_lib)
endif()
nio_group_component(io dispatch nio-io-dispatch INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/include
    REQUIRES ${NIO_IO_DISPATCH_REQUIRES})
