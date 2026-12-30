#include <cstdio>
#include <exception>
#include <iostream>

#include <nio/core/log.hpp>
#include <nio/core/log/backend.hpp>
#include <nio/core/log/config.hpp>

#include <gtest/gtest.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#endif

void on_terminate()
{
    if (std::uncaught_exceptions() > 0) {
        try {
            std::rethrow_exception(std::current_exception());
        } catch (std::exception& exc) {
            NIO_LOG_FATAL("Terminate called with uncaught exception: {}, what: {}", typeid(exc).name(), exc.what());
        } catch (...) {
            NIO_LOG_FATAL("Terminate called with uncaught unknown exception");
        }
    } else {
        NIO_LOG_FATAL("Terminate called without active exception");
    }

    std::cout.flush();
    std::cerr.flush();
    std::abort();
}

#ifdef _WIN32
LONG WINAPI unhandled_exception_filter(EXCEPTION_POINTERS* info)
{
    std::fprintf(stderr, "\n*** FATAL: unhandled exception 0x%08lX at address %p ***\n",
        info->ExceptionRecord->ExceptionCode, info->ExceptionRecord->ExceptionAddress);
    std::fflush(stdout);
    std::fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}
#else
void fatal_signal_handler(int sig)
{
    std::fprintf(stderr, "\n*** FATAL: signal %d received ***\n", sig);
    std::fflush(stdout);
    std::fflush(stderr);
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}
#endif

int main(int argc, char** argv)
{
    std::fprintf(stderr, "*** nio-common-tests: main() entered ***\n");
    std::fflush(stderr);

    std::set_terminate(on_terminate);
#ifdef _WIN32
    SetUnhandledExceptionFilter(unhandled_exception_filter);
#else
    std::signal(SIGSEGV, fatal_signal_handler);
    std::signal(SIGABRT, fatal_signal_handler);
    std::signal(SIGFPE, fatal_signal_handler);
    std::signal(SIGILL, fatal_signal_handler);
#endif
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    nio::core::log::set_direct_sink_fn(nio::core::log::sink::std_out_colored);
    nio::core::log::set_log_level(nio::core::log::level::trace);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
