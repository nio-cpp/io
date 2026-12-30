#pragma once

#include <chrono>
#include <optional>

namespace nio::io
{

struct timeout_t;

struct deadline_t
{
    static const deadline_t never;
    // not time_point::min(): now() - min() overflows
    static const deadline_t expired;

    // never
    constexpr deadline_t() noexcept = default;

    explicit constexpr deadline_t(std::chrono::steady_clock::time_point tp) noexcept
        : value_(tp)
    {
    }

    constexpr std::chrono::steady_clock::time_point operator*() const noexcept { return value_; }

    constexpr auto operator<=>(const deadline_t&) const noexcept = default;

    constexpr bool is_never() const noexcept { return value_ == std::chrono::steady_clock::time_point::max(); }
    bool is_expired() const noexcept;

    constexpr void reset() noexcept { value_ = std::chrono::steady_clock::time_point::max(); }

    io::timeout_t timeout_left() const noexcept;

private:
    std::chrono::steady_clock::time_point value_ = std::chrono::steady_clock::time_point::max();
};

inline constexpr deadline_t deadline_t::never {};
inline constexpr deadline_t deadline_t::expired { std::chrono::steady_clock::time_point {} };

struct timeout_t
{
    static const timeout_t infinity;

    // infinity
    constexpr timeout_t() noexcept = default;

    // A duration longer than nanoseconds hold is infinity
    template <typename Rep, typename Period>
    constexpr timeout_t(std::chrono::duration<Rep, Period> d) noexcept
    {
        if (d < std::chrono::duration_cast<std::chrono::duration<Rep, Period>>(std::chrono::nanoseconds::max())) {
            value_ = std::chrono::duration_cast<std::chrono::nanoseconds>(d);
        }
    }

    constexpr bool is_infinity() const noexcept { return !value_.has_value(); }
    constexpr std::chrono::nanoseconds operator*() const noexcept { return *value_; }

    // never if now + timeout overflows the clock
    constexpr deadline_t to_deadline(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const noexcept
    {
        if (!value_)
            return deadline_t::never;
        if (*value_ > std::chrono::nanoseconds::zero() && std::chrono::steady_clock::time_point::max() - now <= *value_)
            return deadline_t::never;
        return deadline_t { now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(*value_) };
    }

private:
    std::optional<std::chrono::nanoseconds> value_;
};

inline constexpr timeout_t timeout_t::infinity {};

}
