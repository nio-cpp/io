# Module posix_lib of the io group (nio::io::posix_lib)
#   include:   nio/posix_lib/
#   namespace: nio::posix_lib
# pipe (async_pipe) for Linux and kqueue platforms; runs on the platform io::executor, so it is linked to the backend at the group root
add_library(nio-posix_lib src/posix/pipe.cpp)
add_library(nio::io::posix_lib ALIAS nio-posix_lib)
target_include_directories(nio-posix_lib PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
# headers of dispatch: the module includes them
target_include_directories(nio-posix_lib PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/dispatch/include>)
target_link_libraries(nio-posix_lib PUBLIC nio::io::base)
target_compile_options(nio-posix_lib PRIVATE -Wall -Wextra -Werror)
set_target_properties(nio-posix_lib PROPERTIES VERSION 1.0.0 SOVERSION 1 CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
nio_group_component(io posix_lib nio-posix_lib INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/include REQUIRES base ${NIO_IO_BACKEND_COMPONENT})
# the backend (platform executor) is linked to posix_lib at the group root; in package components this is a dependency on linux_lib or kqueue_lib
