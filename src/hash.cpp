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

std::uint64_t hash64(std::span<const std::byte> data, std::uint64_t seed) noexcept {
    std::uint64_t h = seed ^ kPrime3 ^ (static_cast<std::uint64_t>(data.size()) * kPrime1);

    const std::byte* p = data.data();
    std::size_t remaining = data.size();
    while (remaining >= 8) {
        h = round(h, detail::load_u64_le(p));
        p += 8;
        remaining -= 8;
    }

    if (remaining > 0) {
        std::uint64_t tail = 0;
        for (std::size_t i = 0; i < remaining; ++i) {
            tail |= static_cast<std::uint64_t>(std::to_integer<std::uint8_t>(p[i])) << (8 * i);
        }
        h = round(h, tail);
    }

    return avalanche(h);
}

}  // namespace patchwright
