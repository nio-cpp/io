#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "nio/core/compat/anyany.hpp"
#include "nio/core/invariant.hpp"

namespace nio::io
{

namespace datagram_methods
{

    anyany_method(count, (const& self) requires(self.count())->std::size_t);
    // NOTE: invalidates the spans of the earlier datagrams
    anyany_method(append, (&self, std::size_t size) requires(self.append(size))->std::span<std::byte>);
    // the i-th datagram becomes its bytes [offset, offset + size)
    anyany_method(narrow, (&self, std::size_t i, std::size_t offset, std::size_t size) requires(self.narrow(i, offset, size))->void);
    anyany_method(truncate, (&self, std::size_t n) requires(self.truncate(n))->void);

    struct subscript
    {
        using signature_type = auto(aa::erased_self_t&, std::size_t) -> std::span<std::byte>;

        template <typename T>
        static auto do_invoke(T& self, std::size_t i) -> decltype(static_cast<std::span<std::byte>>(self[i]))
        {
            return self[i];
        }

        template <typename CRTP>
        struct plugin
        {
            std::span<std::byte> operator[](std::size_t i) { return aa::invoke<subscript>(*static_cast<CRTP*>(this), i); }
        };
    };

}

// per system call (sendmmsg/recvmmsg), or per receive where there are no such calls
inline constexpr std::size_t max_datagram_batch = 64;

/*
The caller owns the storage. To receive, it appends a slot of the largest size it takes for each datagram, and the
socket narrows the filled ones to their lengths and truncates the rest
*/
using datagram_batch_ref = aa::ref<datagram_methods::count, datagram_methods::subscript, datagram_methods::append, datagram_methods::narrow, datagram_methods::truncate>;

// The buffer is kept after clear(), so a reused batch neither allocates nor zero-fills it again
struct datagram_vector
{
    std::size_t count() const noexcept { return slots_.size(); }
    bool empty() const noexcept { return slots_.empty(); }

    std::span<std::byte> operator[](std::size_t i) noexcept
    {
        NIO_INVARIANT(i < slots_.size());
        return std::span(bytes_).subspan(slots_[i].offset, slots_[i].size);
    }

    std::span<const std::byte> operator[](std::size_t i) const noexcept
    {
        NIO_INVARIANT(i < slots_.size());
        return std::span(bytes_).subspan(slots_[i].offset, slots_[i].size);
    }

    // NOTE: invalidates the spans of the earlier datagrams
    std::span<std::byte> append(std::size_t size)
    {
        const std::size_t offset = used_;
        if (bytes_.size() < offset + size) {
            bytes_.resize(offset + size);
        }
        slots_.push_back(slot { .offset = offset, .size = size });
        used_ = offset + size;
        return std::span(bytes_).subspan(offset, size);
    }

    void narrow(std::size_t i, std::size_t offset, std::size_t size) noexcept
    {
        NIO_INVARIANT(i < slots_.size() && offset <= slots_[i].size && size <= slots_[i].size - offset);
        slots_[i].offset += offset;
        slots_[i].size = size;
    }

    // The room of the dropped datagrams is not reused until clear()
    void truncate(std::size_t n) noexcept
    {
        NIO_INVARIANT(n <= slots_.size());
        slots_.erase(slots_.begin() + static_cast<std::ptrdiff_t>(n), slots_.end());
    }

    void clear() noexcept
    {
        used_ = 0;
        slots_.clear();
    }

private:
    struct slot
    {
        std::size_t offset;
        std::size_t size;
    };

    std::vector<std::byte> bytes_;
    std::size_t used_ = 0;
    std::vector<slot> slots_;
};

}
