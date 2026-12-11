#pragma once

// Patches for a whole directory tree, such as a game build or a firmware
// image unpacked into files. One patch file carries every changed, added and
// moved file; unchanged files are copied from the old tree and removed files
// are simply not written.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "patchwright/patch.hpp"

namespace patchwright {

/// Why a directory diff or apply failed.
struct DirectoryError {
    enum class Kind {
        bad_patch,         ///< the patch is malformed, see `patch_error`
        invalid_path,      ///< a path in the patch could escape the output directory
        unsupported_file,  ///< a symlink or special file in a tree being diffed
        source_missing,    ///< a file the patch needs is not in the old tree
        source_mismatch,   ///< a file in the old tree differs from the one the patch was built
                           ///< against
        output_exists,     ///< the output directory, or its temporary twin, already exists
        io_error,          ///< reading or writing a file failed
    };

    Kind kind = Kind::bad_patch;
    Error patch_error = Error::bad_magic;  ///< meaningful for bad_patch and source_mismatch
    std::string path;                      ///< the file involved, if any
    std::string detail;                    ///< OS error text for io_error

    [[nodiscard]] std::string message() const;
};

/// How a file in the new tree is produced.
enum class EntryKind : std::uint8_t {
    copy = 0,   ///< identical to `source` in the old tree
    patch = 1,  ///< `source` patched with `file_patch`; an empty `source` means a new file
};

/// One file of a parsed directory patch.
struct DirectoryEntry {
    std::string_view path;  ///< relative, '/'-separated, validated
    EntryKind kind = EntryKind::copy;
    bool executable = false;
    std::uint64_t size = 0;                 ///< size of the resulting file
    std::uint64_t hash = 0;                 ///< hash64 of the resulting file
    std::string_view source;                ///< path in the old tree, empty for new files
    std::span<const std::byte> file_patch;  ///< patch for EntryKind::patch
};

/// A parsed and validated directory patch. Entries point into the patch bytes
/// and into `metadata`, so keep the patch alive while using them.
struct ParsedDirectoryPatch {
    std::vector<DirectoryEntry> entries;
    std::shared_ptr<const std::vector<std::byte>> metadata;  ///< decompressed file list
    bool compressed = false;                                 ///< file list is zstd-compressed
    std::uint64_t metadata_size = 0;                         ///< file list size before compression
    std::uint64_t metadata_stored = 0;                       ///< file list size in the patch
};

struct DirectoryPatchInfo {
    std::uint8_t version = 0;
    std::uint64_t files = 0;       ///< files in the new tree
    std::uint64_t unchanged = 0;   ///< copied from the same path
    std::uint64_t moved = 0;       ///< copied or patched from another path
    std::uint64_t patched = 0;     ///< patched from the same path
    std::uint64_t added = 0;       ///< built from nothing
    std::uint64_t total_size = 0;  ///< size of the new tree
    bool compressed = false;
    std::uint64_t metadata_size = 0;
    std::uint64_t metadata_stored = 0;
};

/// Parses and validates a directory patch: the structure, every path, and the
/// header of every embedded file patch. Does not touch the file system.
[[nodiscard]] std::expected<ParsedDirectoryPatch, DirectoryError> parse_directory_patch(
    std::span<const std::byte> patch);

[[nodiscard]] std::expected<DirectoryPatchInfo, DirectoryError> read_directory_patch_info(
    std::span<const std::byte> patch);

/// True when `patch` starts with the directory patch magic.
[[nodiscard]] bool is_directory_patch(std::span<const std::byte> patch) noexcept;

/// Checks a relative path from a patch: '/'-separated, no empty, "." or ".."
/// components, no backslashes, colons or NUL bytes, not absolute.
[[nodiscard]] bool is_safe_relative_path(std::string_view path) noexcept;

struct DirectoryDiffStats {
    std::uint64_t files = 0;
    std::uint64_t unchanged = 0;
    std::uint64_t moved = 0;
    std::uint64_t patched = 0;
    std::uint64_t added = 0;
    std::uint64_t removed = 0;
    std::uint64_t new_tree_size = 0;
    std::uint64_t patch_size = 0;
};

/// Diffs two directory trees and writes the patch to `out`. Only regular
/// files are supported; empty directories are not recorded. Unchanged files
/// cost a few dozen bytes each, files that moved are found by content and by
/// file name.
[[nodiscard]] std::expected<DirectoryDiffStats, DirectoryError> make_directory_patch(
    const std::filesystem::path& old_dir, const std::filesystem::path& new_dir, OutputSink& out,
    const DiffOptions& options = {});

struct DirectoryApplyStats {
    std::uint64_t files = 0;
    std::uint64_t bytes = 0;
};

/// Builds the new tree in `out_dir`, which must not exist yet. Files are
/// written to `out_dir` with a ".partial" suffix and the directory is renamed
/// into place only after every file was verified, so a failed apply leaves
/// nothing behind. `old_dir` is only read.
[[nodiscard]] std::expected<DirectoryApplyStats, DirectoryError> apply_directory_patch(
    const std::filesystem::path& old_dir, std::span<const std::byte> patch,
    const std::filesystem::path& out_dir);

}  // namespace patchwright
