# Module base of the io group (nio::io::base)
#   include:   nio/io/, nio/io/base/ (the templates over an executor)
#   namespace: nio::io
# everything platform-independent: tasks, basic_X<Executor>, readiness, operations, timers
add_library(nio-io-base
    src/io/blocking_pool.cpp
    src/io/cancel_scope.cpp
    src/io/resolve.cpp
    src/io/timeout.cpp
    src/io/timer_queue.cpp
    src/io/recv_buffer.cpp
    src/io/wait_queue.cpp
)
add_library(nio::io::base ALIAS nio-io-base)
target_include_directories(nio-io-base PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(nio-io-base PUBLIC nio::core::base nio::core::os kelcoro::kelcorolib Boost::headers)
target_compile_options(nio-io-base PRIVATE -Wall -Wextra -Werror)
if(WIN32)
    # PUBLIC: the headers call max() of std, which the macros of windows.h would replace
    target_compile_definitions(nio-io-base PUBLIC NOMINMAX)
endif()
# PUBLIC: the headers need the flag too, the installed targets carry it to the consumer
include(${PROJECT_SOURCE_DIR}/cmake/stop-token.cmake)
target_compile_options(nio-io-base PUBLIC ${NIO_IO_STOP_TOKEN_OPTIONS})
target_link_options(nio-io-base PUBLIC ${NIO_IO_STOP_TOKEN_OPTIONS})
set_target_properties(nio-io-base PROPERTIES
    OUTPUT_NAME nio-io
    VERSION 1.0.0
    SOVERSION 1
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)


nio_group_component(io base nio-io-base INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/include
    DEPENDS "nio-core COMPONENTS base os" kelcoro "Boost CONFIG COMPONENTS headers")
