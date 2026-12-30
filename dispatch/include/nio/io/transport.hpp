#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <string_view>

#include <nio/core/compat/anyany.hpp>
#include <nio/io/errc.hpp>
#include <nio/io/executor.hpp>
#include <nio/io/tasks.hpp>

namespace nio::io
{

enum struct handshake_error_e
{
    io, // see `ec`
    protocol, // TLS: no common version or ALPN, an alert of the peer
    certificate, // the certificate of the server did not pass `tls_verify`
};

enum struct certificate_problem_e
{
    untrusted, // the chain does not reach a root of `trust_store`: the root is missing or an intermediate is not sent
    name_mismatch, // issued for another name or IP
    expired, // any of the chain
    not_yet_valid, // any of the chain; often the clock of the machine is wrong
    revoked, // when revocation is checked
    invalid, // a broken signature, a wrong purpose or constraints
    other, // see `message`
};

std::string_view to_string(certificate_problem_e problem);

struct handshake_error //-V730
{
    handshake_error_e kind;
    // for `io`; io::errc::connection_broken for the others
    io::errc ec = io::errc::connection_broken;
    // for `protocol` and `certificate`: what OpenSSL said, e.g. "certificate has expired"
    std::string message = "";
    // for `certificate`
    certificate_problem_e certificate = certificate_problem_e::other;

    auto operator<=>(const handshake_error&) const = default;
};

using handshake_result = std::expected<void, handshake_error>;

namespace transport_methods
{

    anyany_method(async_read_some, (&self, std::span<std::byte> buffer, io::errc& ec) requires(self.async_read_some(buffer, ec))->io::task<std::size_t>);
    anyany_method(async_write, (&self, std::span<const std::byte> data, io::errc& ec) requires(self.async_write(data, ec))->io::task<std::size_t>);
    anyany_method(handshake, (&self) requires(self.handshake())->io::task<handshake_result>);
    anyany_method(close, (&self) requires(self.close())->void);
    anyany_method(closed, (const& self) requires(self.closed())->bool);
    anyany_method(executor, (&self) requires(self.executor())->io::executor&);
    anyany_method(should_yield, (&self) requires(self.should_yield())->bool);
    anyany_method(yield, (&self) requires(self.yield())->io::task<void>);

}

/*
Byte stream of a connection: any type with the methods above, moved in

    io::io_transport t = tls::make_tls_transport(e, std::move(socket), tls);
    auto* tls = aa::any_cast<tls::tls_transport>(&t);
*/
using io_transport = aa::any_with<
    transport_methods::async_read_some,
    transport_methods::async_write,
    transport_methods::handshake,
    transport_methods::close,
    transport_methods::closed,
    transport_methods::executor,
    transport_methods::should_yield,
    transport_methods::yield,
    aa::move>;

struct transport_base
{
    explicit transport_base(io::executor& executor)
        : executor_(executor)
    {
    }

    io::executor& executor() noexcept { return executor_; }

    // true: a busy connection should co_await yield() to let the executor run other tasks
    bool should_yield();

    io::task<void> yield()
    {
        co_await executor_.jump_to_return_void();
    }

protected:
    io::executor& executor_;

private:
    int raw_io_count_ = 0;
};

} // namespace nio::io
