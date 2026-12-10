#pragma once

#include <cstddef>
#include <span>
#include <vector>

namespace patchwright {

/// Parameters of content-defined chunking.
///
/// Chunk boundaries depend on the bytes around them, not on absolute
/// offsets, so inserting or removing data only changes the chunks near the
/// edit. `avg_size` must be a power of two and
/// `min_size < avg_size < max_size`.
struct ChunkerOptions {
    std::size_t min_size = 2 * 1024;
    std::size_t avg_size = 8 * 1024;
    std::size_t max_size = 64 * 1024;
};

struct Chunk {
    std::size_t offset = 0;
    std::size_t size = 0;

    friend bool operator==(const Chunk&, const Chunk&) = default;
};

/// Throws std::invalid_argument if the options are inconsistent.
void validate(const ChunkerOptions& options);

/// Splits `data` into content-defined chunks using a Gear rolling hash with
/// normalized chunking (two masks around the average size, as in FastCDC).
/// The chunks cover `data` completely and in order.
[[nodiscard]] std::vector<Chunk> split_into_chunks(std::span<const std::byte> data,
                                                   const ChunkerOptions& options = {});

}  // namespace patchwright
