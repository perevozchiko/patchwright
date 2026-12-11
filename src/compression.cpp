#include "compression.hpp"

#include <algorithm>

#if PATCHWRIGHT_HAS_ZSTD
#include <zstd.h>
#endif

namespace patchwright::detail {

#if PATCHWRIGHT_HAS_ZSTD

std::vector<std::byte> zstd_compress(std::span<const std::byte> data, int level) {
    level = std::clamp(level, ZSTD_minCLevel(), ZSTD_maxCLevel());
    std::vector<std::byte> out(ZSTD_compressBound(data.size()));
    const std::size_t written =
        ZSTD_compress(out.data(), out.size(), data.data(), data.size(), level);
    if (ZSTD_isError(written) != 0U) {
        return {};
    }
    out.resize(written);
    return out;
}

std::expected<std::vector<std::byte>, Error> zstd_decompress(std::span<const std::byte> data,
                                                             std::uint64_t expected_size) {
    const unsigned long long frame_size = ZSTD_getFrameContentSize(data.data(), data.size());
    if (frame_size == ZSTD_CONTENTSIZE_ERROR || frame_size == ZSTD_CONTENTSIZE_UNKNOWN ||
        frame_size != expected_size) {
        return std::unexpected(Error::decompression_failed);
    }
    std::vector<std::byte> out(static_cast<std::size_t>(expected_size));
    const std::size_t written = ZSTD_decompress(out.data(), out.size(), data.data(), data.size());
    if (ZSTD_isError(written) != 0U || written != out.size()) {
        return std::unexpected(Error::decompression_failed);
    }
    return out;
}

#endif

}  // namespace patchwright::detail
