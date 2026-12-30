cmake_minimum_required(VERSION 3.24)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_LIST_DIR)
    list(APPEND CMAKE_PROJECT_TOP_LEVEL_INCLUDES ${CMAKE_CURRENT_LIST_DIR}/cmake/group-provider.cmake)
endif()

project(nio-io
    DESCRIPTION "Nio io libraries: coroutine io on executors"
    LANGUAGES CXX
)

option(NIO_ENABLE_TESTING "Set to ON to enable building of tests" ${PROJECT_IS_TOP_LEVEL})
option(NIO_ENABLE_INSTALL "Set to ON to enable gnu install" ${PROJECT_IS_TOP_LEVEL})
option(NIO_ENABLE_WINE_SETUP "Set up wine for the tests: the WINEPREFIX, WINEPATH, WINEDEBUG" ${PROJECT_IS_TOP_LEVEL})

# Platform backend: AUTO by build OS (CMAKE_SYSTEM_NAME: target OS for cross builds), OFF for no backend (base only)
set(NIO_IO_BACKEND "AUTO" CACHE STRING "IO backend: AUTO (by the target OS), LINUX, WIN, KQUEUE, OFF")
set(NIO_IO_BACKEND_ALLOWED_VALUES "AUTO" "LINUX" "WIN" "KQUEUE" "OFF")
if(NOT NIO_IO_BACKEND IN_LIST NIO_IO_BACKEND_ALLOWED_VALUES)
    message(FATAL_ERROR "NIO_IO_BACKEND must be one of ${NIO_IO_BACKEND_ALLOWED_VALUES}, got '${NIO_IO_BACKEND}'")
endif()
if(NIO_IO_BACKEND STREQUAL "AUTO")
    if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Android)$")
        set(NIO_IO_BACKEND "LINUX")
    elseif(CMAKE_SYSTEM_NAME MATCHES "^(Darwin|iOS|tvOS|watchOS|visionOS)$")
        set(NIO_IO_BACKEND "KQUEUE")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows")
        set(NIO_IO_BACKEND "WIN")
    else()
        message(FATAL_ERROR "NIO_IO_BACKEND=AUTO: no IO backend for ${CMAKE_SYSTEM_NAME}, set NIO_IO_BACKEND explicitly")
    endif()
endif()
message(STATUS "[nio-io] NIO_IO_BACKEND: ${NIO_IO_BACKEND}")

if(PROJECT_IS_TOP_LEVEL)
    include(cmake/format.cmake)
endif()
include(cmake/nio-group.cmake)
enable_testing()

if(NOT COMMAND nio_group_provide)
    message(FATAL_ERROR "The function nio_group_provide() is not defined: when the group is added as a subdirectory, the dependency provider of the consumer has to define it")
endif()

find_package(nio-core REQUIRED COMPONENTS base os)
find_package(kelcoro REQUIRED)
find_package(Boost CONFIG REQUIRED COMPONENTS headers)

# Order: base, dispatch, then backends, then linking dispatch with a backend
add_subdirectory(base)
add_subdirectory(dispatch)
if(NOT NIO_IO_BACKEND STREQUAL "OFF")
    if(NIO_IO_BACKEND STREQUAL "LINUX")
        add_subdirectory(linux_lib)
        set(NIO_IO_BACKEND_TARGET nio::io::linux_lib)
        set(NIO_IO_BACKEND_COMPONENT linux_lib)
    elseif(NIO_IO_BACKEND STREQUAL "KQUEUE")
        add_subdirectory(kqueue_lib)
        set(NIO_IO_BACKEND_TARGET nio::io::kqueue_lib)
        set(NIO_IO_BACKEND_COMPONENT kqueue_lib)
    elseif(NIO_IO_BACKEND STREQUAL "WIN")
        add_subdirectory(win_lib)
        set(NIO_IO_BACKEND_TARGET nio::io::win_lib)
        set(NIO_IO_BACKEND_COMPONENT win_lib)
    endif()
    target_link_libraries(nio-io-dispatch PUBLIC ${NIO_IO_BACKEND_TARGET})
    # pipe (async_pipe) on the platform io::executor: depends on the backend
    if(NOT NIO_IO_BACKEND STREQUAL "WIN")
        add_subdirectory(posix_lib)
        target_link_libraries(nio-posix_lib PUBLIC ${NIO_IO_BACKEND_TARGET})
        target_link_libraries(nio-io-dispatch PUBLIC nio::io::posix_lib)
    endif()
endif()

# Tests after the backends: the test set depends on the selected backend
if(NIO_ENABLE_TESTING)
    find_package(GTest REQUIRED)
    add_subdirectory(dispatch/tests)
endif()

nio_group_install_package(io)

# Group aggregate when built from source: nio::io = everything built
add_library(nio-io-all INTERFACE)
add_library(nio::io ALIAS nio-io-all)
target_link_libraries(nio-io-all INTERFACE nio::io::base nio::io::dispatch)
