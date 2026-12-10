#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace patchwright {

/// Fast non-cryptographic 64-bit hash used to index chunks and to verify
/// patch input/output. It is stable across platforms (reads data as
/// little-endian), so patches produced on one machine apply on any other.
[[nodiscard]] std::uint64_t hash64(std::span<const std::byte> data,
                                   std::uint64_t seed = 0) noexcept;

namespace detail {

[[nodiscard]] inline std::uint64_t load_u64_le(const std::byte* p) noexcept {
    std::uint64_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    if constexpr (std::endian::native == std::endian::big) {
        v = std::byteswap(v);
    }
    return v;
}

}  // namespace detail
}  // namespace patchwright
