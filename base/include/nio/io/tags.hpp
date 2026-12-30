#pragma once

namespace nio::io
{

struct tcp_t
{
};
struct tcp6_t
{
};
struct unix_domain_t
{
};
inline constexpr tcp_t tcp;
inline constexpr tcp6_t tcp6;
inline constexpr unix_domain_t unix_domain;

}
