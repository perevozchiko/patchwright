#pragma once

#include <cstddef>
#include <cstdint>
#include <random>
#include <string_view>
#include <vector>

namespace patchwright::test {

inline std::vector<std::byte> random_bytes(std::size_t size, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::vector<std::byte> data(size);
    for (auto& b : data) {
        b = static_cast<std::byte>(rng() & 0xFFU);
    }
    return data;
}

inline std::vector<std::byte> bytes_of(std::string_view text) {
    std::vector<std::byte> data(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        data[i] = static_cast<std::byte>(text[i]);
    }
    return data;
}

}  // namespace patchwright::test
