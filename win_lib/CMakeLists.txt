# Module win_lib of the io group (nio::io::win_lib)
#   include:   nio/win_lib/
#   namespace: nio::win_lib
# executor (IOCP), sockets, named pipes, udp; Winsock
add_library(nio-win_lib
    src/win/basic_acceptor.cpp
    src/win/basic_pipe.cpp
    src/win/basic_socket.cpp
    src/win/basic_udp_socket.cpp
    src/win/executor.cpp
    src/win/pipe_acceptor.cpp
)
add_library(nio::io::win_lib ALIAS nio-win_lib)
target_include_directories(nio-win_lib PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
# headers of dispatch: the module includes them
target_include_directories(nio-win_lib PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/dispatch/include>)
target_link_libraries(nio-win_lib PUBLIC nio::io::base
    ws2_32      # Winsock2 - WSAStartup, WSASocketW, bind, listen, etc
    mswsock     # AcceptEx, ConnectEx, WSASend, WSARecv extensions
    advapi32    # ConvertStringSecurityDescriptorToSecurityDescriptorA for the named pipes
)
target_compile_definitions(nio-win_lib PUBLIC NIO_IO_WIN=1)
target_compile_options(nio-win_lib PRIVATE -Wall -Wextra -Werror)
set_target_properties(nio-win_lib PROPERTIES VERSION 1.0.0 SOVERSION 1 CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
nio_group_component(io win_lib nio-win_lib INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/include REQUIRES base)
