# Module kqueue_lib of the io group (nio::io::kqueue_lib)
#   include:   nio/kqueue_lib/
#   namespace: nio::kqueue_lib
# executor, sockets, udp, wait_stop_signal on kqueue (macOS, BSD)
add_library(nio-kqueue_lib
    src/kqueue/basic_acceptor.cpp
    src/kqueue/basic_socket.cpp
    src/kqueue/executor.cpp
    src/kqueue/udp_ops.cpp
    src/kqueue/wait_stop_signal.cpp
)
add_library(nio::io::kqueue_lib ALIAS nio-kqueue_lib)
target_include_directories(nio-kqueue_lib PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(nio-kqueue_lib PUBLIC nio::io::base)
target_compile_definitions(nio-kqueue_lib PUBLIC NIO_IO_KQUEUE=1)
target_compile_options(nio-kqueue_lib PRIVATE -Wall -Wextra -Werror)
set_target_properties(nio-kqueue_lib PROPERTIES VERSION 1.0.0 SOVERSION 1 CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
nio_group_component(io kqueue_lib nio-kqueue_lib INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/include REQUIRES base)
