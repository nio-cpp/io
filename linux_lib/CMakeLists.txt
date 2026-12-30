# Module linux_lib of the io group (nio::io::linux_lib)
#   include:   nio/linux_lib/
#   namespace: nio::linux_lib
# executor, sockets, udp, wait_stop_signal on epoll
add_library(nio-linux_lib
    src/linux/basic_acceptor.cpp
    src/linux/basic_socket.cpp
    src/linux/executor.cpp
    src/linux/udp_ops.cpp
    src/linux/wait_stop_signal.cpp
)
add_library(nio::io::linux_lib ALIAS nio-linux_lib)
target_include_directories(nio-linux_lib PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(nio-linux_lib PUBLIC nio::io::base)
target_compile_definitions(nio-linux_lib PUBLIC NIO_IO_LINUX=1)
target_compile_options(nio-linux_lib PRIVATE -Wall -Wextra -Werror)
set_target_properties(nio-linux_lib PROPERTIES VERSION 1.0.0 SOVERSION 1 CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

nio_group_component(io linux_lib nio-linux_lib INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/include REQUIRES base)
