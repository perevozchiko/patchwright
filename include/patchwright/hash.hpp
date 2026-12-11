#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace patchwright {

/// Incremental form of hash64() for data that arrives in pieces, for example
/// output written to disk while a patch is applied. The total length must be
/// known up front because it seeds the state; feeding the same bytes in any
/// split gives the same result as hash64().
class Hasher64 {
public:
    explicit Hasher64(std::uint64_t total_size, std::uint64_t seed = 0) noexcept;

    void update(std::span<const std::byte> data) noexcept;

    /// Returns the hash of everything passed to update().
    [[nodiscard]] std::uint64_t finish() const noexcept;

private:
    std::uint64_t state_;
    std::uint64_t pending_ = 0;  // up to 7 bytes waiting for a full lane
    unsigned pending_bytes_ = 0;
};

/// Fast non-cryptographic 64-bit hash used to index chunks and to verify
/// patch input and output. It is stable across platforms (data is read as
/// little-endian), so a patch built on one machine applies on any other.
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
