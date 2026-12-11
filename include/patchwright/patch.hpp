#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <vector>

#include "patchwright/chunker.hpp"

namespace patchwright {

/// Reasons a patch can be rejected.
enum class Error {
    bad_magic,
    unsupported_version,
    truncated,
    malformed_varint,
    unknown_op,
    invalid_op,
    op_out_of_range,
    old_size_mismatch,
    old_hash_mismatch,
    new_size_mismatch,
    new_hash_mismatch,
    trailing_data,
    compression_unsupported,
    decompression_failed,
};

[[nodiscard]] std::string_view to_string(Error error) noexcept;

enum class Compression {
    none,
    zstd,  ///< falls back to `none` when the library is built without zstd
};

/// True when this build of the library can write and read zstd-compressed patches.
[[nodiscard]] bool has_zstd() noexcept;

struct DiffOptions {
    ChunkerOptions chunker{};
    Compression compression = Compression::zstd;
    int zstd_level = 19;
};

/// Summary of a patch, read from its header and op stream.
struct PatchInfo {
    std::uint8_t version = 0;
    bool compressed = false;
    std::uint64_t old_size = 0;
    std::uint64_t new_size = 0;
    std::uint64_t old_hash = 0;
    std::uint64_t new_hash = 0;
    std::uint64_t copy_ops = 0;
    std::uint64_t insert_ops = 0;
    std::uint64_t copied_bytes = 0;
    std::uint64_t inserted_bytes = 0;
    std::uint64_t add_ops = 0;  ///< regions stored as differences to old data
    std::uint64_t added_bytes = 0;
    std::uint64_t body_size = 0;    ///< op stream size before compression
    std::uint64_t stored_size = 0;  ///< op stream size as stored in the patch
};

/// Receives the patched output in order, piece by piece.
class OutputSink {
public:
    virtual ~OutputSink() = default;
    virtual void write(std::span<const std::byte> data) = 0;
};

/// Builds a patch that turns `old_data` into `new_data`. Both inputs may be
/// memory-mapped files: they are only read.
[[nodiscard]] std::vector<std::byte> make_patch(std::span<const std::byte> old_data,
                                                std::span<const std::byte> new_data,
                                                const DiffOptions& options = {});

/// Applies `patch` to `old_data` and streams the result into `out`, so the
/// output never has to fit in memory. The input is verified before anything
/// is written. The output hash can only be checked at the end: if this
/// returns an error, discard whatever `out` received (write to a temporary
/// file and rename it on success).
[[nodiscard]] std::expected<void, Error> apply_patch(std::span<const std::byte> old_data,
                                                     std::span<const std::byte> patch,
                                                     OutputSink& out);

/// Applies `patch` to `old_data` in memory. Returns the verified result.
[[nodiscard]] std::expected<std::vector<std::byte>, Error> apply_patch(
    std::span<const std::byte> old_data, std::span<const std::byte> patch);

/// Validates the structure of `patch` and returns its summary without
/// needing the old file.
[[nodiscard]] std::expected<PatchInfo, Error> read_patch_info(std::span<const std::byte> patch);

}  // namespace patchwright
