#pragma once

// zstd helpers shared by file and directory patches. Not part of the public API.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include "patchwright/patch.hpp"

namespace patchwright::detail {

#if PATCHWRIGHT_HAS_ZSTD

/// Compresses `data` into one zstd frame. Returns an empty vector on failure.
[[nodiscard]] std::vector<std::byte> zstd_compress(std::span<const std::byte> data, int level);

/// Decompresses one zstd frame whose content size must equal `expected_size`.
[[nodiscard]] std::expected<std::vector<std::byte>, Error> zstd_decompress(
    std::span<const std::byte> data, std::uint64_t expected_size);

#endif

}  // namespace patchwright::detail
