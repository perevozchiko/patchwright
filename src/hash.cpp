#include "patchwright/hash.hpp"

namespace patchwright {
namespace {

constexpr std::uint64_t kPrime1 = 0x9E3779B185EBCA87ULL;
constexpr std::uint64_t kPrime2 = 0xC2B2AE3D27D4EB4FULL;
constexpr std::uint64_t kPrime3 = 0x165667B19E3779F9ULL;

[[nodiscard]] constexpr std::uint64_t round(std::uint64_t acc, std::uint64_t lane) noexcept {
    acc ^= std::rotl(lane * kPrime2, 31) * kPrime1;
    return std::rotl(acc, 27) * kPrime1 + kPrime3;
}

[[nodiscard]] constexpr std::uint64_t avalanche(std::uint64_t h) noexcept {
    h ^= h >> 33;
    h *= kPrime2;
    h ^= h >> 29;
    h *= kPrime3;
    h ^= h >> 32;
    return h;
}

}  // namespace

Hasher64::Hasher64(std::uint64_t total_size, std::uint64_t seed) noexcept
    : state_(seed ^ kPrime3 ^ (total_size * kPrime1)) {}

void Hasher64::update(std::span<const std::byte> data) noexcept {
    const std::byte* p = data.data();
    std::size_t remaining = data.size();

    // Complete a lane left over from the previous call.
    while (pending_bytes_ != 0 && remaining > 0) {
        pending_ |= static_cast<std::uint64_t>(std::to_integer<std::uint8_t>(*p))
                    << (8U * pending_bytes_);
        ++p;
        --remaining;
        if (++pending_bytes_ == 8) {
            state_ = round(state_, pending_);
            pending_ = 0;
            pending_bytes_ = 0;
        }
    }

    while (remaining >= 8) {
        state_ = round(state_, detail::load_u64_le(p));
        p += 8;
        remaining -= 8;
    }

    for (; remaining > 0; --remaining, ++p) {
        pending_ |= static_cast<std::uint64_t>(std::to_integer<std::uint8_t>(*p))
                    << (8U * pending_bytes_);
        ++pending_bytes_;
    }
}

std::uint64_t Hasher64::finish() const noexcept {
    std::uint64_t h = state_;
    if (pending_bytes_ > 0) {
        h = round(h, pending_);
    }
    return avalanche(h);
}

std::uint64_t hash64(std::span<const std::byte> data, std::uint64_t seed) noexcept {
    Hasher64 hasher(data.size(), seed);
    hasher.update(data);
    return hasher.finish();
}

}  // namespace patchwright
