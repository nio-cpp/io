#pragma once

#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <utility>

#include "nio/core/ip/ipv4.hpp"
#include "nio/core/ip/ipv6.hpp"
#include "nio/core/string/zstring_view.hpp"
#include "nio/io/base/executor_awaiters.hpp"
#include "nio/io/base/readiness/fd_events.hpp"
#include "nio/io/datagram_batch.hpp"
#include "nio/io/errc.hpp"
#include "nio/io/executor_like.hpp"
#include "nio/io/tags.hpp"
#include "nio/io/task_node.hpp"
#include "nio/io/tasks.hpp"
#include "nio/io/timeout.hpp"
#include "nio/io/timer_queue.hpp"

namespace nio::io
{

/*
IO objects of the library (sockets, acceptors, pipes): an operation never completes inside the call that started it, and
close() ends the pending ones with io::errc::cancelled after the caller goes on
*/

// TCP or Unix domain; io::errc::connection_closed when the peer closes, connection_broken on an error
template <typename S>
concept socket_like = requires(S& s,
    std::span<std::byte> out,
    std::span<const std::byte> in,
    std::size_t& n,
    io::errc& ec) {
    { s.closed() } noexcept -> std::same_as<bool>;
    { s.close() };
    { s.async_read_some(out, n, ec) } -> std::same_as<io::task<void>>;
    // writes all of `in`, `n` is set when it fails too
    { s.async_write(in, n, ec) } -> std::same_as<io::task<void>>;
};

template <typename S>
concept udp_socket_like = requires(S& s,
    const S& cs,
    typename S::executor& e,
    core::ipv4 ip,
    uint16_t port,
    std::span<std::byte> out,
    std::span<const std::byte> in,
    io::datagram_batch_ref batch,
    std::size_t& n,
    io::errc& ec) {
    { S::bind(e, ip, port, ec) } -> std::same_as<S>;
    { S::connect(e, ip, port, ec) } -> std::same_as<S>;
    { s.connect(ip, port, ec) } -> std::same_as<void>;
    { cs.closed() } noexcept -> std::same_as<bool>;
    { s.close() };
    { cs.local_port() } -> std::same_as<uint16_t>;
    { s.async_send(in, ec) } -> std::same_as<io::task<void>>;
    { s.async_recv(out, n, ec) } -> std::same_as<io::task<void>>;
    { s.async_send(batch, n, ec) } -> std::same_as<io::task<void>>;
    { s.async_recv(batch, ec) } -> std::same_as<io::task<void>>;
};

template <typename A, typename S>
concept acceptor_like = socket_like<S> && requires(A& a, S& sock, io::errc& ec) {
    { a.closed() } noexcept -> std::same_as<bool>;
    { a.close() };
    { a.accept(sock, ec) } -> std::same_as<io::task<void>>;
};

/*
Under io::readiness_socket: each method is one attempt of a system call, io::errc::would_block means "wait for the
readiness and try again"
*/
template <typename T>
concept basic_socket_like = executor_like<typename T::executor> && requires(T& t, std::span<std::byte> out, std::span<const std::byte> in, typename T::fd_type& out_fd, std::optional<int> in_fd, core::ipv4 ip4, core::ipv6 ip6, uint16_t port, core::zstring_view path, std::size_t& n, io::errc& ec) {
    { t.closed() } noexcept -> std::same_as<bool>;
    { t.close() };
    { t.get_fd() } noexcept -> std::same_as<int>;
    { t.release_fd() } -> std::same_as<typename T::fd_type>;
    { t.recv_some(out, n, ec) };
    { t.peek_some(out, n, ec) };
    // out_fd and in_fd go with the data over a Unix domain socket
    { t.read_some(out, out_fd, n, ec) };
    { t.write_some(in, in_fd, n, ec) };
    // would_block: wait for writability, then check_connect_result()
    { T::connect(io::tcp, ip4, port, ec) } -> std::same_as<T>;
    { T::connect(io::tcp6, ip6, port, ec) } -> std::same_as<T>;
    { T::connect(io::unix_domain, path, ec) } -> std::same_as<T>;
    { t.check_connect_result(ec) };
};

template <typename T>
concept basic_acceptor_like = executor_like<typename T::executor> && basic_socket_like<typename T::socket> && requires(T& t, io::errc& ec) {
    { t.closed() } noexcept -> std::same_as<bool>;
    { t.close() };
    { t.get_fd() } noexcept -> std::same_as<int>;
    { t.release_fd() };
    { std::as_const(t).local_port() } noexcept -> std::same_as<std::uint16_t>;
    // one attempt of accept(), the descriptor for T::socket
    { t.accept_one(ec) };
};

// Under io::operation_based_socket of a completion backend: close() ends the pending operations when their completions
// arrive
template <typename T>
concept operation_based_socket_like = executor_like<typename T::executor> && requires(T& t, typename T::executor& e, std::span<std::byte> out, std::span<const std::byte> in, std::size_t& n, io::errc& ec) {
    { t.closed() } noexcept -> std::same_as<bool>;
    { t.close() };
    // NOTE: one at a time
    { t.async_read_some(e, out, n, ec) } -> std::same_as<io::task<void>>;
    // one write call of the system, `n` may be less than in.size()
    // NOTE: one at a time
    { t.async_write_some(e, in, n, ec) } -> std::same_as<io::task<void>>;
};

template <typename T>
concept operation_based_acceptor_like = executor_like<typename T::executor> && operation_based_socket_like<typename T::socket> && requires(T& t, typename T::executor& e, typename T::raw_socket_type& out_sock, io::errc& ec) {
    { t.closed() } noexcept -> std::same_as<bool>;
    { t.close() };
    { std::as_const(t).local_port() } -> std::same_as<std::uint16_t>;
    { t.accept(e, out_sock, ec) } -> std::same_as<io::task<void>>;
};

// Under io::readiness_udp_socket: each function is one attempt of a system call, as in io::basic_socket_like
template <typename T>
concept readiness_udp_ops_like = executor_like<typename T::executor> && requires(const io::fd_events& events, int fd, core::ipv4 ip, uint16_t port, std::span<std::byte> out, std::span<const std::byte> in, io::datagram_batch_ref batch, std::size_t& n, io::errc& ec) {
    { T::open(ec).get() } -> std::same_as<int>;
    { T::bind(fd, ip, port) } -> std::same_as<io::errc>;
    { T::connect(fd, ip, port) } -> std::same_as<io::errc>;
    { T::local_port(fd) } -> std::same_as<uint16_t>;
    { T::send_one(fd, in) } -> std::same_as<io::errc>;
    { T::recv_one(fd, out, n) } -> std::same_as<io::errc>;
    // `n` grows by the datagrams that went out
    { T::send_batch(fd, batch, n) } -> std::same_as<io::errc>;
    // as io::udp_socket::async_recv(batch); `ec` is an error after some datagrams were taken, where the system does not
    // keep it for the next call itself
    { T::recv_batch(fd, batch, ec) } -> std::same_as<io::errc>;
    // an ICMP error came back, it is reported until take_socket_error()
    { T::has_error_event(events) } -> std::same_as<bool>;
    // ok if there is none
    { T::take_socket_error(fd) } -> std::same_as<io::errc>;
    // the descriptor is not usable at all
    { T::has_fatal_event(events) } -> std::same_as<bool>;
};

// Under io::operation_based_udp_socket of a completion backend
template <typename T>
concept operation_based_udp_socket_like = executor_like<typename T::executor> && requires(T& t, const T& ct, typename T::executor& e, core::ipv4 ip, uint16_t port, std::span<std::byte> out, std::span<const std::byte> in, io::datagram_batch_ref batch, std::size_t& n, io::errc& ec, io::errc& later) {
    { T::bind(e, ip, port, ec) } -> std::same_as<T>;
    { T::connect(e, ip, port, ec) } -> std::same_as<T>;
    { t.connect(ip, port, ec) } -> std::same_as<void>;
    { ct.local_port() } -> std::same_as<uint16_t>;
    { ct.closed() } noexcept -> std::same_as<bool>;
    { t.close() };
    // NOTE: one send at a time
    { t.async_send_one(e, in, ec) } -> std::same_as<io::task<void>>;
    // NOTE: one receive at a time, async_recv_batch() included
    { t.async_recv_one(e, out, n, ec) } -> std::same_as<io::task<void>>;
    // as recv_batch() of io::readiness_udp_ops_like
    { t.async_recv_batch(e, batch, ec, later) } -> std::same_as<io::task<void>>;
};

} // namespace nio::io
