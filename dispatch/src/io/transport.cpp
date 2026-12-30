#include "nio/io/transport.hpp"

#include <utility>

#include <nio/core/invariant.hpp>

namespace nio::io
{

namespace
{
    constexpr int yield_every = 64;
}

std::string_view to_string(certificate_problem_e problem)
{
    switch (problem) {
        case certificate_problem_e::untrusted:
            return "untrusted";
        case certificate_problem_e::name_mismatch:
            return "name_mismatch";
        case certificate_problem_e::expired:
            return "expired";
        case certificate_problem_e::not_yet_valid:
            return "not_yet_valid";
        case certificate_problem_e::revoked:
            return "revoked";
        case certificate_problem_e::invalid:
            return "invalid";
        case certificate_problem_e::other:
            return "other";
    }

    NIO_FATAL_ERROR("unexpected certificate_problem_e: {:x}", std::to_underlying(problem));
}

bool transport_base::should_yield()
{
    return ++raw_io_count_ % yield_every == 0;
}

} // namespace nio::io
