#include "patchwright/chunker.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <stdexcept>

namespace patchwright {
namespace {

// 256 pseudo-random 64-bit values for the Gear hash, generated at compile
// time with SplitMix64 so the table is fixed and identical on every platform.
consteval std::array<std::uint64_t, 256> make_gear_table() {
    std::array<std::uint64_t, 256> table{};
    std::uint64_t state = 0x5041544348575254ULL;  // "PATCHWRT"
    for (auto& value : table) {
        state += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        value = z ^ (z >> 31);
    }
    return table;
}

constexpr auto kGear = make_gear_table();

// Gear hash shifts left on every byte, so the high bits depend on the most
// history. Masks therefore select the top `bits` bits.
[[nodiscard]] constexpr std::uint64_t top_bits_mask(unsigned bits) noexcept {
    if (bits == 0) {
        return 0;
    }
    return ~std::uint64_t{0} << (64U - bits);
}

// Returns the length of the next chunk of `window` (which is already limited
// to max_size). Hashing starts at min_size: earlier boundaries are not allowed.
[[nodiscard]] std::size_t find_boundary(std::span<const std::byte> window, std::size_t min_size,
                                        std::size_t normal_size, std::uint64_t strict_mask,
                                        std::uint64_t loose_mask) noexcept {
    std::uint64_t hash = 0;
    std::size_t i = min_size;
    for (; i < normal_size; ++i) {
        hash = (hash << 1) + kGear[std::to_integer<std::uint8_t>(window[i])];
        if ((hash & strict_mask) == 0) {
            return i + 1;
        }
    }
    for (; i < window.size(); ++i) {
        hash = (hash << 1) + kGear[std::to_integer<std::uint8_t>(window[i])];
        if ((hash & loose_mask) == 0) {
            return i + 1;
        }
    }
    return window.size();
}

}  // namespace

void validate(const ChunkerOptions& options) {
    if (options.min_size < 64) {
        throw std::invalid_argument("chunker: min_size must be at least 64 bytes");
    }
    if (!std::has_single_bit(options.avg_size)) {
        throw std::invalid_argument("chunker: avg_size must be a power of two");
    }
    if (!(options.min_size < options.avg_size && options.avg_size < options.max_size)) {
        throw std::invalid_argument("chunker: expected min_size < avg_size < max_size");
    }
}

std::vector<Chunk> split_into_chunks(std::span<const std::byte> data,
                                     const ChunkerOptions& options) {
    validate(options);

    // Normalized chunking: a stricter mask before the average size and a
    // looser one after it pulls chunk sizes towards the average.
    const auto avg_bits = static_cast<unsigned>(std::countr_zero(options.avg_size));
    const std::uint64_t strict_mask = top_bits_mask(avg_bits + 1);
    const std::uint64_t loose_mask = top_bits_mask(avg_bits - 1);

    std::vector<Chunk> chunks;
    chunks.reserve(data.size() / options.avg_size + 1);

    std::size_t start = 0;
    while (start < data.size()) {
        const std::size_t remaining = data.size() - start;
        if (remaining <= options.min_size) {
            chunks.push_back({start, remaining});
            break;
        }

        const std::size_t limit = remaining < options.max_size ? remaining : options.max_size;
        const std::size_t normal = options.avg_size < limit ? options.avg_size : limit;

        const std::size_t size = find_boundary(data.subspan(start, limit), options.min_size, normal,
                                               strict_mask, loose_mask);
        chunks.push_back({start, size});
        start += size;
    }

    return chunks;
}

}  // namespace patchwright
