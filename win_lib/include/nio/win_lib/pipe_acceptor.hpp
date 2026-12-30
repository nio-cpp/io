#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "nio/core/memory/intrusive_ptr.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/named_pipe.hpp"
#include "nio/io/tasks.hpp"
#include "nio/os/win/shared_handle.hpp"
#include "nio/win_lib/executor.hpp"

namespace nio::win_lib
{

// Server of a local named pipe: each client gets an instance of its own, remote clients are rejected
struct pipe_acceptor
{
    using executor = win_lib::executor;

    /*
    `name` is \\.\pipe\<name> in the code page of the process. `sddl` is who may connect; empty gives the default
    descriptor, where only the creator, SYSTEM and the administrators may write. Throws when the pipe can not be
    created, also when another server of the same name exists
    */
    pipe_acceptor(executor& e, std::string name, std::string_view sddl);

    pipe_acceptor(pipe_acceptor&&) = delete;
    pipe_acceptor& operator=(pipe_acceptor&&) = delete;

    ~pipe_acceptor();

    bool closed() const noexcept;
    void close();

    io::task<void> accept(io::named_pipe& out, io::errc& ec);

private:
    // An instance waiting for a client; nothing if it can not be created now
    os::win::shared_handle create_instance(bool first, io::errc& ec);

    struct local_free
    {
        void operator()(void* p) const noexcept;
    };

    executor& e_;
    std::string name_;
    std::unique_ptr<void, local_free> security_;
    os::win::shared_handle next_;
    core::intrusive_ptr<overlapped_t> pending_;
    bool closed_ = false;
};

}
