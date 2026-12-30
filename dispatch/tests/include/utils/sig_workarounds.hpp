#pragma once

#include <csignal>
#include <utility>

#include <pthread.h>

namespace nio::posix_lib
{

inline sigset_t block_thread_sigs(sigset_t& sigset)
{
    sigset_t oldset;

    pthread_sigmask(SIG_BLOCK, &sigset, &oldset);

    return oldset;
}

inline void block_thread_sigs(sigset_t& sigset, sigset_t& oldset)
{
    pthread_sigmask(SIG_BLOCK, &sigset, &oldset);
}

// macOS has no sigtimedwait()
inline void clear_thread_sigs(sigset_t& sigset)
{
    for (int sig = 1; sig < NSIG; ++sig) {
        sigset_t pending;
        sigpending(&pending);
        if (sigismember(&sigset, sig) == 1 && sigismember(&pending, sig) == 1) {
            sigset_t one;
            sigemptyset(&one);
            sigaddset(&one, sig);
            int got = 0;
            sigwait(&one, &got);
        }
    }
}

inline void unblock_thread_sigs(sigset_t& oldset)
{
    pthread_sigmask(SIG_SETMASK, &oldset, NULL);
}

[[nodiscard]] inline std::pair<sigset_t, sigset_t> block_thread_sig_pipe()
{
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGPIPE);
    sigset_t oldset = block_thread_sigs(set);
    return { set, oldset };
}
inline void block_thread_sig_pipe(sigset_t& sigset)
{
    sigaddset(&sigset, SIGPIPE);
    block_thread_sigs(sigset);
}

}
