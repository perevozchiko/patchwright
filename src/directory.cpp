#include "patchwright/directory.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <exception>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "byte_io.hpp"
#include "compression.hpp"
#include "patchwright/hash.hpp"
#include "patchwright/mapped_file.hpp"

namespace patchwright {

namespace fs = std::filesystem;

namespace {

constexpr std::array<std::byte, 4> kDirMagic = {std::byte{'P'}, std::byte{'W'}, std::byte{'D'},
                                                std::byte{'R'}};
constexpr std::uint8_t kDirVersion = 1;
constexpr std::size_t kHeaderBytes = kDirMagic.size() + 1;
// metadata_offset, metadata_size, metadata_stored, metadata_hash, flags, magic.
constexpr std::size_t kTrailerBytes = 8 + 8 + 8 + 8 + 1 + kDirMagic.size();
constexpr std::uint8_t kTrailerCompressed = 0x01;
constexpr std::uint8_t kFlagExecutable = 0x01;
constexpr std::size_t kMaxPathBytes = 4096;
constexpr std::uint64_t kMaxMetadataBytes = std::uint64_t{256} << 20;
// path_len, path, kind, source_mode, flags, size, hash: the smallest entry.
constexpr std::size_t kMinEntryBytes = 1 + 1 + 1 + 1 + 1 + 1 + 8;

enum class SourceMode : std::uint8_t { none = 0, same_path = 1, other_path = 2 };

using Kind = DirectoryError::Kind;

DirectoryError make_error(Kind kind, std::string path = {}, std::string detail = {}) {
    return DirectoryError{.kind = kind,
                          .patch_error = Error::bad_magic,
                          .path = std::move(path),
                          .detail = std::move(detail)};
}

DirectoryError patch_error(Error error, std::string path = {}) {
    return DirectoryError{
        .kind = Kind::bad_patch, .patch_error = error, .path = std::move(path), .detail = {}};
}

std::string as_string(std::span<const std::byte> bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

std::span<const std::byte> as_bytes(std::string_view text) {
    return std::as_bytes(std::span(text.data(), text.size()));
}

/// Converts a validated UTF-8 relative path from a patch to a native path.
fs::path to_native(std::string_view utf8) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string to_utf8(const fs::path& path) {
    const std::u8string text = path.generic_u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

bool is_executable(const fs::path& path) {
#ifdef _WIN32
    (void)path;
    return false;
#else
    std::error_code ec;
    const auto perms = fs::status(path, ec).permissions();
    return !ec && (perms & fs::perms::owner_exec) != fs::perms::none;
#endif
}

void make_executable(const fs::path& path) {
#ifndef _WIN32
    std::error_code ec;
    fs::permissions(path, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec,
                    fs::perm_options::add, ec);
#else
    (void)path;
#endif
}

/// Writes a file through a large buffer and remembers whether anything failed.
class FileWriter final : public OutputSink {
public:
    explicit FileWriter(const fs::path& path) : buffer_(std::size_t{1} << 20) {
        out_.rdbuf()->pubsetbuf(buffer_.data(), static_cast<std::streamsize>(buffer_.size()));
        out_.open(path, std::ios::binary | std::ios::trunc);
    }

    void write(std::span<const std::byte> data) override {
        out_.write(reinterpret_cast<const char*>(data.data()),
                   static_cast<std::streamsize>(data.size()));
    }

    [[nodiscard]] bool ok() const { return out_.good(); }

    [[nodiscard]] bool close() {
        out_.close();
        return !out_.fail();
    }

private:
    std::vector<char> buffer_;
    std::ofstream out_;
};

/// Removes a directory on scope exit unless released.
class RemoveOnExit {
public:
    explicit RemoveOnExit(fs::path path) : path_(std::move(path)) {}
    ~RemoveOnExit() {
        if (!path_.empty()) {
            std::error_code ec;
            fs::remove_all(path_, ec);
        }
    }
    RemoveOnExit(const RemoveOnExit&) = delete;
    RemoveOnExit& operator=(const RemoveOnExit&) = delete;

    void release() { path_.clear(); }

private:
    fs::path path_;
};

struct ScannedFile {
    std::string path;  // relative, '/'-separated UTF-8
    fs::path full;
    std::uint64_t size = 0;
    bool executable = false;
};

std::expected<std::vector<ScannedFile>, DirectoryError> scan_tree(const fs::path& root) {
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        return std::unexpected(make_error(Kind::io_error, to_utf8(root), "not a directory"));
    }

    std::vector<ScannedFile> files;
    fs::recursive_directory_iterator it(root, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) {
            break;
        }
        const std::string rel = to_utf8(it->path().lexically_relative(root));
        if (fs::is_directory(status)) {
            continue;
        }
        if (!fs::is_regular_file(status)) {
            return std::unexpected(make_error(Kind::unsupported_file, rel));
        }
        if (!is_safe_relative_path(rel)) {
            return std::unexpected(make_error(Kind::invalid_path, rel));
        }
        files.push_back({.path = rel,
                         .full = it->path(),
                         .size = static_cast<std::uint64_t>(it->file_size()),
                         .executable = is_executable(it->path())});
    }
    if (ec) {
        return std::unexpected(make_error(Kind::io_error, to_utf8(root), ec.message()));
    }
    std::ranges::sort(files, {}, &ScannedFile::path);
    return files;
}

std::string_view file_name(std::string_view path) {
    const auto slash = path.rfind('/');
    return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

std::expected<MappedFile, DirectoryError> open_mapped(const fs::path& path, std::string_view name) {
    try {
        return MappedFile(path);
    } catch (const std::system_error& e) {
        return std::unexpected(make_error(Kind::io_error, std::string(name), e.what()));
    }
}

std::expected<void, DirectoryError> check_no_file_dir_clash(
    const std::vector<DirectoryEntry>& entries) {
    std::unordered_set<std::string_view> files;
    files.reserve(entries.size());
    for (const auto& entry : entries) {
        files.insert(entry.path);
    }
    for (const auto& entry : entries) {
        for (auto slash = entry.path.find('/'); slash != std::string_view::npos;
             slash = entry.path.find('/', slash + 1)) {
            if (files.contains(entry.path.substr(0, slash))) {
                return std::unexpected(make_error(Kind::invalid_path, std::string(entry.path)));
            }
        }
    }
    return {};
}

}  // namespace

std::string DirectoryError::message() const {
    const std::string where = path.empty() ? std::string() : std::format(": {}", path);
    switch (kind) {
        case Kind::bad_patch:
            return std::format("invalid patch ({}){}", to_string(patch_error), where);
        case Kind::invalid_path:
            return std::format("unsafe or conflicting path in patch{}", where);
        case Kind::unsupported_file:
            return std::format("only regular files are supported, found a link or special file{}",
                               where);
        case Kind::source_missing:
            return std::format("file needed by the patch is missing from the old tree{}", where);
        case Kind::source_mismatch:
            return std::format("file in the old tree differs from the one the patch expects{}",
                               where);
        case Kind::output_exists:
            return std::format("output already exists{}", where);
        case Kind::io_error:
            return std::format("{}{}", detail.empty() ? "I/O error" : detail, where);
    }
    return "unknown error";
}

bool is_safe_relative_path(std::string_view path) noexcept {
    if (path.empty() || path.size() > kMaxPathBytes || path.front() == '/') {
        return false;
    }
    if (path.find_first_of(std::string_view("\\:\0", 3)) != std::string_view::npos) {
        return false;
    }
    std::size_t start = 0;
    while (true) {
        const auto end = path.find('/', start);
        const auto part =
            path.substr(start, end == std::string_view::npos ? path.npos : end - start);
        if (part.empty() || part == "." || part == "..") {
            return false;
        }
        if (end == std::string_view::npos) {
            return true;
        }
        start = end + 1;
    }
}

bool is_directory_patch(std::span<const std::byte> patch) noexcept {
    return patch.size() >= kDirMagic.size() &&
           std::equal(kDirMagic.begin(), kDirMagic.end(), patch.begin());
}

std::expected<ParsedDirectoryPatch, DirectoryError> parse_directory_patch(
    std::span<const std::byte> patch) {
    if (!is_directory_patch(patch)) {
        return std::unexpected(patch_error(Error::bad_magic));
    }
    if (patch.size() < kHeaderBytes + kTrailerBytes) {
        return std::unexpected(patch_error(Error::truncated));
    }
    if (std::to_integer<std::uint8_t>(patch[kDirMagic.size()]) != kDirVersion) {
        return std::unexpected(patch_error(Error::unsupported_version));
    }

    // The trailer at the end says where the file list starts.
    detail::ByteReader trailer(patch.last(kTrailerBytes));
    const std::uint64_t metadata_offset = *trailer.get_u64_le();
    const std::uint64_t metadata_size = *trailer.get_u64_le();
    const std::uint64_t metadata_stored = *trailer.get_u64_le();
    const std::uint64_t metadata_hash = *trailer.get_u64_le();
    const std::uint8_t flags = *trailer.get_u8();
    const auto end_magic = *trailer.get_bytes(kDirMagic.size());
    if (!std::ranges::equal(end_magic, kDirMagic)) {
        return std::unexpected(patch_error(Error::truncated));
    }
    const std::uint64_t list_end = patch.size() - kTrailerBytes;
    if ((flags & ~kTrailerCompressed) != 0 || metadata_offset < kHeaderBytes ||
        metadata_offset > list_end || metadata_stored != list_end - metadata_offset) {
        return std::unexpected(patch_error(Error::invalid_op));
    }
    const bool compressed = (flags & kTrailerCompressed) != 0;
    if (metadata_size > kMaxMetadataBytes || (!compressed && metadata_size != metadata_stored)) {
        return std::unexpected(patch_error(Error::invalid_op));
    }

    ParsedDirectoryPatch parsed;
    parsed.compressed = compressed;
    parsed.metadata_size = metadata_size;
    parsed.metadata_stored = metadata_stored;
    const auto stored = patch.subspan(static_cast<std::size_t>(metadata_offset),
                                      static_cast<std::size_t>(metadata_stored));
    std::span<const std::byte> metadata = stored;
    if (compressed) {
#if PATCHWRIGHT_HAS_ZSTD
        auto raw = detail::zstd_decompress(stored, metadata_size);
        if (!raw) {
            return std::unexpected(patch_error(raw.error()));
        }
        parsed.metadata = std::make_shared<const std::vector<std::byte>>(std::move(*raw));
        metadata = *parsed.metadata;
#else
        return std::unexpected(patch_error(Error::compression_unsupported));
#endif
    }

    // File data is covered by the hashes of the files it produces; the file
    // list, with every path, is covered by this one.
    if (hash64(metadata) != metadata_hash) {
        return std::unexpected(patch_error(Error::new_hash_mismatch));
    }

    const auto blobs =
        patch.subspan(kHeaderBytes, static_cast<std::size_t>(metadata_offset) - kHeaderBytes);
    std::size_t blob_pos = 0;

    detail::ByteReader in(metadata);
    const auto count = in.get_varint();
    if (!count) {
        return std::unexpected(patch_error(count.error()));
    }
    if (*count > in.remaining() / kMinEntryBytes) {
        return std::unexpected(patch_error(Error::truncated));
    }
    auto& entries = parsed.entries;
    entries.reserve(static_cast<std::size_t>(*count));

    auto read_path = [&]() -> std::expected<std::string_view, DirectoryError> {
        const auto length = in.get_varint();
        if (!length) {
            return std::unexpected(patch_error(length.error()));
        }
        if (*length > kMaxPathBytes) {
            return std::unexpected(make_error(Kind::invalid_path));
        }
        const auto bytes = in.get_bytes(*length);
        if (!bytes) {
            return std::unexpected(patch_error(bytes.error()));
        }
        const std::string_view text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
        if (!is_safe_relative_path(text)) {
            return std::unexpected(make_error(Kind::invalid_path, as_string(*bytes)));
        }
        return text;
    };

    for (std::uint64_t i = 0; i < *count; ++i) {
        DirectoryEntry entry;
        const auto path = read_path();
        if (!path) {
            return std::unexpected(path.error());
        }
        entry.path = *path;
        const std::string name(entry.path);
        // Sorted, strictly increasing paths: deterministic and no duplicates.
        if (!entries.empty() && entries.back().path >= entry.path) {
            return std::unexpected(make_error(Kind::invalid_path, name));
        }

        std::uint8_t fields[3] = {};
        for (auto& field : fields) {
            const auto value = in.get_u8();
            if (!value) {
                return std::unexpected(patch_error(value.error(), name));
            }
            field = *value;
        }
        const auto [kind, mode, entry_flags] = fields;
        const auto size = in.get_varint();
        if (!size) {
            return std::unexpected(patch_error(size.error(), name));
        }
        const auto hash = in.get_u64_le();
        if (!hash) {
            return std::unexpected(patch_error(hash.error(), name));
        }
        if (kind > static_cast<std::uint8_t>(EntryKind::patch) ||
            mode > static_cast<std::uint8_t>(SourceMode::other_path) ||
            (entry_flags & ~kFlagExecutable) != 0 ||
            (kind == static_cast<std::uint8_t>(EntryKind::copy) &&
             mode == static_cast<std::uint8_t>(SourceMode::none))) {
            return std::unexpected(patch_error(Error::invalid_op, name));
        }
        entry.kind = static_cast<EntryKind>(kind);
        entry.executable = (entry_flags & kFlagExecutable) != 0;
        entry.size = *size;
        entry.hash = *hash;

        switch (static_cast<SourceMode>(mode)) {
            case SourceMode::none:
                break;
            case SourceMode::same_path:
                entry.source = entry.path;
                break;
            case SourceMode::other_path: {
                const auto source = read_path();
                if (!source) {
                    return std::unexpected(source.error());
                }
                entry.source = *source;
                break;
            }
        }

        if (entry.kind == EntryKind::patch) {
            const auto length = in.get_varint();
            if (!length) {
                return std::unexpected(patch_error(length.error(), name));
            }
            if (*length > blobs.size() - blob_pos) {
                return std::unexpected(patch_error(Error::op_out_of_range, name));
            }
            entry.file_patch = blobs.subspan(blob_pos, static_cast<std::size_t>(*length));
            blob_pos += static_cast<std::size_t>(*length);

            const auto info = read_patch_info(entry.file_patch);
            if (!info) {
                return std::unexpected(patch_error(info.error(), name));
            }
            if (info->new_size != entry.size || info->new_hash != entry.hash) {
                return std::unexpected(patch_error(Error::new_hash_mismatch, name));
            }
            if (entry.source.empty() && info->old_size != 0) {
                return std::unexpected(patch_error(Error::old_size_mismatch, name));
            }
        }
        entries.push_back(entry);
    }
    if (!in.at_end() || blob_pos != blobs.size()) {
        return std::unexpected(patch_error(Error::trailing_data));
    }
    if (auto clash = check_no_file_dir_clash(entries); !clash) {
        return std::unexpected(clash.error());
    }
    return parsed;
}

std::expected<DirectoryPatchInfo, DirectoryError> read_directory_patch_info(
    std::span<const std::byte> patch) {
    auto entries = parse_directory_patch(patch);
    if (!entries) {
        return std::unexpected(entries.error());
    }
    DirectoryPatchInfo info{.version = kDirVersion,
                            .compressed = entries->compressed,
                            .metadata_size = entries->metadata_size,
                            .metadata_stored = entries->metadata_stored};
    for (const auto& entry : entries->entries) {
        ++info.files;
        info.total_size += entry.size;
        if (entry.source.empty()) {
            ++info.added;
        } else if (entry.source != entry.path) {
            ++info.moved;
        } else if (entry.kind == EntryKind::copy) {
            ++info.unchanged;
        } else {
            ++info.patched;
        }
    }
    return info;
}

std::expected<DirectoryDiffStats, DirectoryError> make_directory_patch(const fs::path& old_dir,
                                                                       const fs::path& new_dir,
                                                                       OutputSink& out,
                                                                       const DiffOptions& options) {
    try {
        auto old_files = scan_tree(old_dir);
        if (!old_files) {
            return std::unexpected(old_files.error());
        }
        auto new_files = scan_tree(new_dir);
        if (!new_files) {
            return std::unexpected(new_files.error());
        }

        // Index the old tree by path, by content and by file name.
        struct ContentKey {
            std::uint64_t hash;
            std::uint64_t size;
            bool operator==(const ContentKey&) const = default;
        };
        struct ContentKeyHash {
            std::size_t operator()(const ContentKey& key) const noexcept {
                return static_cast<std::size_t>(key.hash ^ (key.size * 0x9E3779B97F4A7C15ULL));
            }
        };
        std::unordered_map<std::string_view, std::size_t> by_path;
        std::unordered_map<ContentKey, std::size_t, ContentKeyHash> by_content;
        std::unordered_map<std::string_view, std::optional<std::size_t>> by_name;
        std::vector<std::uint64_t> old_hashes(old_files->size());
        for (std::size_t i = 0; i < old_files->size(); ++i) {
            const auto& file = (*old_files)[i];
            auto mapped = open_mapped(file.full, file.path);
            if (!mapped) {
                return std::unexpected(mapped.error());
            }
            old_hashes[i] = hash64(mapped->bytes());
            by_path.emplace(file.path, i);
            by_content.try_emplace({old_hashes[i], file.size}, i);
            const auto [it, inserted] = by_name.try_emplace(file_name(file.path), i);
            if (!inserted) {
                it->second.reset();  // ambiguous: several old files share the name
            }
        }

        DirectoryDiffStats stats;
        std::uint64_t written = 0;
        auto emit = [&](std::span<const std::byte> bytes) {
            out.write(bytes);
            written += bytes.size();
        };

        {
            detail::ByteWriter header;
            header.put_bytes(kDirMagic);
            header.put_u8(kDirVersion);
            emit(std::move(header).take());
        }
        // The file list goes after the file data, so the data can be streamed
        // out while the list, which needs every patch size, is collected.
        detail::ByteWriter list;
        list.put_varint(new_files->size());

        // Old paths that survive in some form: kept, or used as a source.
        std::unordered_set<std::string_view> reused;
        for (const auto& file : *new_files) {
            reused.insert(file.path);
            auto mapped = open_mapped(file.full, file.path);
            if (!mapped) {
                return std::unexpected(mapped.error());
            }
            const auto data = mapped->bytes();
            const std::uint64_t hash = hash64(data);

            std::optional<std::size_t> source;
            EntryKind kind = EntryKind::patch;
            if (const auto it = by_path.find(file.path);
                it != by_path.end() && old_hashes[it->second] == hash &&
                (*old_files)[it->second].size == file.size) {
                source = it->second;
                kind = EntryKind::copy;
            } else if (const auto same = by_content.find({hash, file.size});
                       same != by_content.end()) {
                source = same->second;
                kind = EntryKind::copy;
            } else if (const auto by = by_path.find(file.path); by != by_path.end()) {
                source = by->second;
            } else if (const auto named = by_name.find(file_name(file.path));
                       named != by_name.end() && named->second) {
                source = *named->second;
            }

            const std::string_view source_path =
                source ? std::string_view((*old_files)[*source].path) : std::string_view();
            if (source) {
                reused.insert(source_path);
            }
            ++stats.files;
            stats.new_tree_size += file.size;
            if (!source) {
                ++stats.added;
            } else if (source_path != file.path) {
                ++stats.moved;
            } else if (kind == EntryKind::copy) {
                ++stats.unchanged;
            } else {
                ++stats.patched;
            }

            const SourceMode mode = !source                    ? SourceMode::none
                                    : source_path == file.path ? SourceMode::same_path
                                                               : SourceMode::other_path;
            list.put_varint(file.path.size());
            list.put_bytes(as_bytes(file.path));
            list.put_u8(static_cast<std::uint8_t>(kind));
            list.put_u8(static_cast<std::uint8_t>(mode));
            list.put_u8(file.executable ? kFlagExecutable : 0);
            list.put_varint(file.size);
            list.put_u64_le(hash);
            if (mode == SourceMode::other_path) {
                list.put_varint(source_path.size());
                list.put_bytes(as_bytes(source_path));
            }

            if (kind == EntryKind::patch) {
                std::optional<MappedFile> old_mapped;
                std::span<const std::byte> old_data;
                if (source) {
                    auto opened = open_mapped((*old_files)[*source].full, source_path);
                    if (!opened) {
                        return std::unexpected(opened.error());
                    }
                    old_mapped.emplace(std::move(*opened));
                    old_data = old_mapped->bytes();
                }
                const auto blob = make_patch(old_data, data, options);
                list.put_varint(blob.size());
                emit(blob);
            }
        }

        for (const auto& file : *old_files) {
            if (!reused.contains(file.path)) {
                ++stats.removed;
            }
        }

        const std::uint64_t metadata_offset = written;
        const auto raw_list = std::move(list).take();
        std::vector<std::byte> stored_list;
        bool compressed = false;
#if PATCHWRIGHT_HAS_ZSTD
        if (options.compression == Compression::zstd) {
            stored_list = detail::zstd_compress(raw_list, options.zstd_level);
            compressed = !stored_list.empty() && stored_list.size() < raw_list.size();
        }
#endif
        if (!compressed) {
            stored_list = raw_list;
        }
        emit(stored_list);

        detail::ByteWriter trailer;
        trailer.put_u64_le(metadata_offset);
        trailer.put_u64_le(raw_list.size());
        trailer.put_u64_le(stored_list.size());
        trailer.put_u64_le(hash64(raw_list));
        trailer.put_u8(compressed ? kTrailerCompressed : 0);
        trailer.put_bytes(kDirMagic);
        emit(std::move(trailer).take());
        stats.patch_size = written;
        return stats;
    } catch (const fs::filesystem_error& e) {
        return std::unexpected(make_error(Kind::io_error, to_utf8(e.path1()), e.what()));
    }
}

std::expected<DirectoryApplyStats, DirectoryError> apply_directory_patch(
    const fs::path& old_dir, std::span<const std::byte> patch, const fs::path& out_dir) {
    auto parsed = parse_directory_patch(patch);
    if (!parsed) {
        return std::unexpected(parsed.error());
    }

    std::error_code ec;
    if (!fs::is_directory(old_dir, ec)) {
        return std::unexpected(make_error(Kind::io_error, to_utf8(old_dir), "not a directory"));
    }
    fs::path partial = out_dir;
    partial += ".partial";
    for (const auto& path : {out_dir, partial}) {
        if (fs::exists(fs::symlink_status(path, ec))) {
            return std::unexpected(make_error(Kind::output_exists, to_utf8(path)));
        }
    }

    try {
        if (out_dir.has_parent_path()) {
            fs::create_directories(out_dir.parent_path());
        }
        if (!fs::create_directory(partial)) {
            return std::unexpected(make_error(Kind::output_exists, to_utf8(partial)));
        }
        RemoveOnExit cleanup(partial);

        DirectoryApplyStats stats;
        for (const auto& entry : parsed->entries) {
            const std::string name(entry.path);
            const fs::path target = partial / to_native(entry.path);
            fs::create_directories(target.parent_path());
            // Paths that differ only in case land on the same file on Windows
            // and macOS; refuse instead of silently overwriting.
            if (fs::exists(fs::symlink_status(target, ec))) {
                return std::unexpected(make_error(Kind::invalid_path, name));
            }

            std::optional<MappedFile> source;
            if (!entry.source.empty()) {
                const fs::path source_path = old_dir / to_native(entry.source);
                if (!fs::is_regular_file(fs::symlink_status(source_path, ec))) {
                    return std::unexpected(
                        make_error(Kind::source_missing, std::string(entry.source)));
                }
                auto opened = open_mapped(source_path, entry.source);
                if (!opened) {
                    return std::unexpected(opened.error());
                }
                source.emplace(std::move(*opened));
            }
            const auto old_data = source ? source->bytes() : std::span<const std::byte>();

            FileWriter writer(target);
            if (!writer.ok()) {
                return std::unexpected(make_error(Kind::io_error, name, "cannot create file"));
            }
            if (entry.kind == EntryKind::copy) {
                if (old_data.size() != entry.size || hash64(old_data) != entry.hash) {
                    return std::unexpected(DirectoryError{.kind = Kind::source_mismatch,
                                                          .patch_error = Error::old_hash_mismatch,
                                                          .path = std::string(entry.source),
                                                          .detail = {}});
                }
                writer.write(old_data);
            } else if (auto applied = apply_patch(old_data, entry.file_patch, writer); !applied) {
                const bool wrong_source = applied.error() == Error::old_size_mismatch ||
                                          applied.error() == Error::old_hash_mismatch;
                return std::unexpected(
                    DirectoryError{.kind = wrong_source ? Kind::source_mismatch : Kind::bad_patch,
                                   .patch_error = applied.error(),
                                   .path = wrong_source ? std::string(entry.source) : name,
                                   .detail = {}});
            }
            if (!writer.close()) {
                return std::unexpected(make_error(Kind::io_error, name, "cannot write file"));
            }
            if (entry.executable) {
                make_executable(target);
            }
            ++stats.files;
            stats.bytes += entry.size;
        }

        fs::rename(partial, out_dir);
        cleanup.release();
        return stats;
    } catch (const fs::filesystem_error& e) {
        return std::unexpected(make_error(Kind::io_error, to_utf8(e.path1()), e.what()));
    }
}

}  // namespace patchwright
