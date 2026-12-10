#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <vector>

#include "patchwright/chunker.hpp"

namespace patchwright {

/// Reasons a patch can be rejected. A rejected patch never produces output.
enum class Error {
    bad_magic,
    unsupported_version,
    truncated,
    malformed_varint,
    unknown_op,
    op_out_of_range,
    old_size_mismatch,
    old_hash_mismatch,
    new_size_mismatch,
    new_hash_mismatch,
    trailing_data,
};

[[nodiscard]] std::string_view to_string(Error error) noexcept;

struct DiffOptions {
    ChunkerOptions chunker{};
};

/// Summary of a patch, read from its header and op stream.
struct PatchInfo {
    std::uint8_t version = 0;
    std::uint64_t old_size = 0;
    std::uint64_t new_size = 0;
    std::uint64_t old_hash = 0;
    std::uint64_t new_hash = 0;
    std::uint64_t copy_ops = 0;
    std::uint64_t insert_ops = 0;
    std::uint64_t copied_bytes = 0;
    std::uint64_t inserted_bytes = 0;
};

/// Builds a patch that turns `old_data` into `new_data`.
[[nodiscard]] std::vector<std::byte> make_patch(std::span<const std::byte> old_data,
                                                std::span<const std::byte> new_data,
                                                const DiffOptions& options = {});

/// Applies `patch` to `old_data`. Every field is bounds-checked and both the
/// input and the output are verified against the hashes stored in the patch.
[[nodiscard]] std::expected<std::vector<std::byte>, Error> apply_patch(
    std::span<const std::byte> old_data, std::span<const std::byte> patch);

/// Validates the structure of `patch` and returns its summary without
/// needing the old file.
[[nodiscard]] std::expected<PatchInfo, Error> read_patch_info(std::span<const std::byte> patch);

}  // namespace patchwright
