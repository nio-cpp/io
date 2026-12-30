include(GoogleTest)

if(NIO_IO_BACKEND STREQUAL "OFF")
    return()   # tests run on the backend executor
endif()

add_executable(nio-io-tests
    ${CMAKE_CURRENT_SOURCE_DIR}/main.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/test_datagram_batch.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/test_recv_buffer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_await_result.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_blocking_pool.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_resolve.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_cancel_scope.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_wait_queue.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_event.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_notify.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_task_group.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_oneshot.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_executor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_operation_based_executor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_operation_based_udp_socket.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_timeout.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_timer_queue.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/io/test_mutex.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/utils.cpp
)
target_compile_options(nio-io-tests PRIVATE -Wall -Wextra -Werror)

if(NIO_IO_BACKEND STREQUAL "LINUX")
    target_sources(nio-io-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/linux/test_acceptor.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/linux/test_socket.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/linux/test_wait_stop_signal.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/posix/test_pipe.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/io/test_acceptor.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/io/test_acceptor_tcp6.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/io/test_socket.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/io/test_udp_batch_one_by_one.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/io/test_udp_socket.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/utils_posix.cpp
    )
elseif(NIO_IO_BACKEND STREQUAL "WIN")
    target_sources(nio-io-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/win/test_acceptor.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/win/test_named_pipe.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/win/test_socket.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/io/test_acceptor.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/io/test_socket.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/io/test_udp_socket.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/utils_win.cpp
    )
    # -Wno-maybe-uninitialized is GCC only, clang rejects it under -Werror
    target_compile_options(nio-io-tests PRIVATE -Wno-sign-compare $<$<CXX_COMPILER_ID:GNU>:-Wno-maybe-uninitialized>) # mingw: a million false positives
    target_link_options(nio-io-tests PRIVATE -static)
elseif(NIO_IO_BACKEND STREQUAL "KQUEUE")
    target_sources(nio-io-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/kqueue/test_acceptor.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/kqueue/test_socket.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/kqueue/test_wait_stop_signal.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/posix/test_pipe.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/io/test_acceptor.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/io/test_acceptor_tcp6.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/io/test_socket.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/io/test_udp_batch_one_by_one.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/io/test_udp_socket.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/utils_posix.cpp
    )
endif()

target_include_directories(nio-io-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nio-io-tests PUBLIC nio-io-dispatch GTest::gtest)
set_target_properties(nio-io-tests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_test(NAME nio-io-tests COMMAND nio-io-tests)
set_tests_properties(nio-io-tests PROPERTIES TIMEOUT 300)

if(NIO_IO_BACKEND STREQUAL "WIN" AND NIO_ENABLE_WINE_SETUP)
    # the environment may set WINEDEBUG=-all for all tests, and the report of a crash of this one is needed
    set_tests_properties(nio-io-tests PROPERTIES ENVIRONMENT "WINEDEBUG=err+seh,err+module")
endif()
