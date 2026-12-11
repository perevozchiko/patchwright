// patchwright command-line tool: diff, apply and inspect binary patches.

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "patchwright/patchwright.hpp"

namespace {

namespace fs = std::filesystem;
using patchwright::MappedFile;
using Clock = std::chrono::steady_clock;

constexpr std::string_view kUsage = R"(patchwright - content-defined binary delta patches

Usage:
  patchwright diff  [options] <old> <new> <patch>
  patchwright apply <old> <patch> <out>
  patchwright info  <patch>
  patchwright --version

<old> and <new> are files or directories. For two directories, one patch
covers the whole tree: changed, added, moved and removed files.

Diff options:
  --avg-chunk <bytes>  average chunk size, a power of two (default 1024);
                       smaller chunks find more matches, larger ones diff faster
  --level <1-22>       zstd level for the patch body (default 19)
  --no-compress        store the patch body uncompressed

Input files are memory-mapped and output is streamed to disk, so files do not
need to fit in RAM. `apply` writes to a temporary file next to <out> and
renames it only after the result is verified. For a directory patch, <out>
must not exist yet and is created with the whole new tree.
)";

[[noreturn]] void fail(std::string_view message) {
    std::cerr << "error: " << message << '\n';
    std::exit(EXIT_FAILURE);
}

MappedFile map_file(const fs::path& path) {
    try {
        return MappedFile(path);
    } catch (const std::system_error& e) {
        fail(std::format("{}: {}", path.string(), e.what()));
    }
}

void write_file(const fs::path& path, std::span<const std::byte> data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
    if (!out) {
        fail(std::format("cannot write '{}'", path.string()));
    }
}

/// Writes patched output to a file through a large buffer.
class FileSink final : public patchwright::OutputSink {
public:
    explicit FileSink(const fs::path& path) : out_(path, std::ios::binary | std::ios::trunc) {
        if (!out_) {
            fail(std::format("cannot create '{}'", path.string()));
        }
        out_.rdbuf()->pubsetbuf(buffer_.data(), static_cast<std::streamsize>(buffer_.size()));
    }

    void write(std::span<const std::byte> data) override {
        out_.write(reinterpret_cast<const char*>(data.data()),
                   static_cast<std::streamsize>(data.size()));
        written_ += data.size();
    }

    [[nodiscard]] bool close() {
        out_.close();
        return !out_.fail();
    }

    [[nodiscard]] std::uint64_t written() const noexcept { return written_; }

private:
    std::vector<char> buffer_ = std::vector<char>(1 << 20);
    std::ofstream out_;
    std::uint64_t written_ = 0;
};

std::string human_size(std::uint64_t bytes) {
    constexpr std::string_view kUnits[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    auto value = static_cast<double>(bytes);
    std::size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < std::size(kUnits)) {
        value /= 1024.0;
        ++unit;
    }
    return unit == 0 ? std::format("{} B", bytes) : std::format("{:.1f} {}", value, kUnits[unit]);
}

double ms_since(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

template <typename T>
T parse_number(std::string_view text) {
    T value{};
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || ptr != text.data() + text.size()) {
        fail(std::format("'{}' is not a valid number", text));
    }
    return value;
}

int diff_directories(const fs::path& old_dir, const fs::path& new_dir, const fs::path& patch_path,
                     const patchwright::DiffOptions& options) {
    fs::path temp_path = patch_path;
    temp_path += ".partial";
    const auto start = Clock::now();
    std::optional<FileSink> sink(std::in_place, temp_path);
    auto stats = patchwright::make_directory_patch(old_dir, new_dir, *sink, options);
    const bool written = sink->close();
    sink.reset();

    std::error_code ec;
    if (!stats || !written) {
        fs::remove(temp_path, ec);
        fail(stats ? std::format("cannot write '{}'", temp_path.string())
                   : stats.error().message());
    }
    fs::remove(patch_path, ec);
    fs::rename(temp_path, patch_path);

    const double ratio = stats->new_tree_size == 0
                             ? 0.0
                             : 100.0 * static_cast<double>(stats->patch_size) /
                                   static_cast<double>(stats->new_tree_size);
    std::cout << std::format(
        "files: {} unchanged, {} patched, {} moved, {} added, {} removed\n"
        "patch: {} ({:.2f}% of new tree, {}), built in {:.1f} ms\n",
        stats->unchanged, stats->patched, stats->moved, stats->added, stats->removed,
        human_size(stats->patch_size), ratio, human_size(stats->new_tree_size), ms_since(start));
    return EXIT_SUCCESS;
}

int cmd_diff(const std::vector<std::string_view>& args) {
    patchwright::DiffOptions options;
    std::vector<std::string_view> files;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto arg = args[i];
        auto value = [&]() -> std::string_view {
            if (i + 1 >= args.size()) {
                fail(std::format("{} needs a value", arg));
            }
            return args[++i];
        };
        if (arg == "--avg-chunk") {
            const auto avg = parse_number<std::size_t>(value());
            options.chunker = {.min_size = avg / 4, .avg_size = avg, .max_size = avg * 8};
        } else if (arg == "--level") {
            options.zstd_level = parse_number<int>(value());
        } else if (arg == "--no-compress") {
            options.compression = patchwright::Compression::none;
        } else if (arg.starts_with("--")) {
            fail(std::format("unknown option '{}'", arg));
        } else {
            files.push_back(arg);
        }
    }
    if (files.size() != 3) {
        fail("diff expects <old> <new> <patch>");
    }
    const bool old_is_dir = fs::is_directory(files[0]);
    if (old_is_dir != fs::is_directory(files[1])) {
        fail("diff expects two files or two directories");
    }
    if (old_is_dir) {
        return diff_directories(files[0], files[1], files[2], options);
    }

    const auto old_file = map_file(files[0]);
    const auto new_file = map_file(files[1]);

    const auto start = Clock::now();
    std::vector<std::byte> patch;
    try {
        patch = patchwright::make_patch(old_file.bytes(), new_file.bytes(), options);
    } catch (const std::invalid_argument& e) {
        fail(e.what());
    }
    const double elapsed = ms_since(start);
    write_file(files[2], patch);

    const auto new_size = new_file.bytes().size();
    const double ratio =
        new_size == 0 ? 0.0
                      : 100.0 * static_cast<double>(patch.size()) / static_cast<double>(new_size);
    std::cout << std::format("patch: {} ({:.2f}% of new file), built in {:.1f} ms\n",
                             human_size(patch.size()), ratio, elapsed);
    return EXIT_SUCCESS;
}

int cmd_apply(const std::vector<std::string_view>& args) {
    if (args.size() != 3) {
        fail("apply expects <old> <patch> <out>");
    }
    const auto patch_file = map_file(args[1]);
    if (patchwright::is_directory_patch(patch_file.bytes())) {
        const auto start = Clock::now();
        auto stats = patchwright::apply_directory_patch(args[0], patch_file.bytes(), args[2]);
        if (!stats) {
            fail(stats.error().message());
        }
        std::cout << std::format("wrote {} ({} files, {}), verified, in {:.1f} ms\n", args[2],
                                 stats->files, human_size(stats->bytes), ms_since(start));
        return EXIT_SUCCESS;
    }
    const auto old_file = map_file(args[0]);
    const fs::path out_path(args[2]);
    fs::path temp_path = out_path;
    temp_path += ".partial";

    const auto start = Clock::now();
    std::optional<FileSink> sink(std::in_place, temp_path);
    auto result = patchwright::apply_patch(old_file.bytes(), patch_file.bytes(), *sink);
    const bool written = sink->close();
    const auto size = sink->written();
    sink.reset();

    std::error_code ec;
    if (!result || !written) {
        fs::remove(temp_path, ec);
        fail(result ? std::format("cannot write '{}'", temp_path.string())
                    : std::string(patchwright::to_string(result.error())));
    }
    fs::remove(out_path, ec);  // rename() does not replace files on Windows
    fs::rename(temp_path, out_path, ec);
    if (ec) {
        fail(std::format("cannot rename '{}' to '{}': {}", temp_path.string(), out_path.string(),
                         ec.message()));
    }

    std::cout << std::format("wrote {} ({}), verified, in {:.1f} ms\n", out_path.string(),
                             human_size(size), ms_since(start));
    return EXIT_SUCCESS;
}

int cmd_info(const std::vector<std::string_view>& args) {
    if (args.size() != 1) {
        fail("info expects <patch>");
    }
    const auto patch = map_file(args[0]);
    if (patchwright::is_directory_patch(patch.bytes())) {
        auto dir = patchwright::read_directory_patch_info(patch.bytes());
        if (!dir) {
            fail(dir.error().message());
        }
        std::cout << std::format(
            "directory patch, format version {}\n"
            "files          : {} ({})\n"
            "unchanged      : {}\n"
            "patched        : {}\n"
            "moved          : {}\n"
            "added          : {}\n"
            "file list      : {}, stored {}{}\n"
            "patch size     : {}\n",
            dir->version, dir->files, human_size(dir->total_size), dir->unchanged, dir->patched,
            dir->moved, dir->added, human_size(dir->metadata_size), human_size(dir->metadata_stored),
            dir->compressed ? " (zstd)" : "", human_size(patch.bytes().size()));
        return EXIT_SUCCESS;
    }
    auto info = patchwright::read_patch_info(patch.bytes());
    if (!info) {
        fail(patchwright::to_string(info.error()));
    }

    std::cout << std::format(
        "format version : {}\n"
        "old file       : {} (hash {:016x})\n"
        "new file       : {} (hash {:016x})\n"
        "copy ops       : {} ({} reused)\n"
        "insert ops     : {} ({} new data)\n"
        "add ops        : {} ({} stored as differences)\n"
        "op stream      : {}, stored {}{}\n"
        "patch size     : {}\n",
        info->version, human_size(info->old_size), info->old_hash, human_size(info->new_size),
        info->new_hash, info->copy_ops, human_size(info->copied_bytes), info->insert_ops,
        human_size(info->inserted_bytes), info->add_ops, human_size(info->added_bytes),
        human_size(info->body_size), human_size(info->stored_size),
        info->compressed ? " (zstd)" : "", human_size(patch.bytes().size()));
    return EXIT_SUCCESS;
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string_view> args(argv + 1, argv + argc);
    if (args.empty() || args[0] == "-h" || args[0] == "--help") {
        std::cout << kUsage;
        return args.empty() ? EXIT_FAILURE : EXIT_SUCCESS;
    }
    if (args[0] == "--version") {
        std::cout << std::format("patchwright {} (zstd: {})\n", PATCHWRIGHT_VERSION,
                                 patchwright::has_zstd() ? "yes" : "no");
        return EXIT_SUCCESS;
    }

    const std::string_view command = args[0];
    args.erase(args.begin());

    try {
        if (command == "diff")
            return cmd_diff(args);
        if (command == "apply")
            return cmd_apply(args);
        if (command == "info")
            return cmd_info(args);
    } catch (const std::exception& e) {
        fail(e.what());
    }

    std::cerr << kUsage;
    return EXIT_FAILURE;
}
