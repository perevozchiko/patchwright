// patchwright command-line tool: diff, apply and inspect binary patches.

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "patchwright/patchwright.hpp"

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr std::string_view kUsage = R"(patchwright - content-defined binary delta patches

Usage:
  patchwright diff  <old> <new> <patch> [--avg-chunk <bytes>]
  patchwright apply <old> <patch> <out>
  patchwright info  <patch>

Options:
  --avg-chunk <bytes>  average chunk size, a power of two (default 8192);
                       smaller chunks find more matches, larger ones diff faster
)";

[[noreturn]] void fail(std::string_view message) {
    std::cerr << "error: " << message << '\n';
    std::exit(EXIT_FAILURE);
}

std::vector<std::byte> read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        fail(std::format("cannot open '{}'", path.string()));
    }
    const auto size = fs::file_size(path);
    std::vector<std::byte> data(static_cast<std::size_t>(size));
    in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!in) {
        fail(std::format("cannot read '{}'", path.string()));
    }
    return data;
}

void write_file(const fs::path& path, std::span<const std::byte> data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
    if (!out) {
        fail(std::format("cannot write '{}'", path.string()));
    }
}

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

std::size_t parse_size(std::string_view text) {
    std::size_t value = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || ptr != text.data() + text.size()) {
        fail(std::format("'{}' is not a valid size", text));
    }
    return value;
}

int cmd_diff(const std::vector<std::string_view>& args) {
    if (args.size() != 3 && args.size() != 5) {
        fail("diff expects <old> <new> <patch> [--avg-chunk <bytes>]");
    }

    patchwright::DiffOptions options;
    if (args.size() == 5) {
        if (args[3] != "--avg-chunk") {
            fail(std::format("unknown option '{}'", args[3]));
        }
        const std::size_t avg = parse_size(args[4]);
        options.chunker = {.min_size = avg / 4, .avg_size = avg, .max_size = avg * 8};
    }

    const auto old_data = read_file(args[0]);
    const auto new_data = read_file(args[1]);

    const auto start = Clock::now();
    std::vector<std::byte> patch;
    try {
        patch = patchwright::make_patch(old_data, new_data, options);
    } catch (const std::invalid_argument& e) {
        fail(e.what());
    }
    const double elapsed = ms_since(start);
    write_file(args[2], patch);

    const double ratio = new_data.empty() ? 0.0
                                          : 100.0 * static_cast<double>(patch.size()) /
                                                static_cast<double>(new_data.size());
    std::cout << std::format("patch: {} ({:.2f}% of new file), built in {:.1f} ms\n",
                             human_size(patch.size()), ratio, elapsed);
    return EXIT_SUCCESS;
}

int cmd_apply(const std::vector<std::string_view>& args) {
    if (args.size() != 3) {
        fail("apply expects <old> <patch> <out>");
    }
    const auto old_data = read_file(args[0]);
    const auto patch = read_file(args[1]);

    const auto start = Clock::now();
    auto result = patchwright::apply_patch(old_data, patch);
    if (!result) {
        fail(patchwright::to_string(result.error()));
    }
    const double elapsed = ms_since(start);
    write_file(args[2], *result);

    std::cout << std::format("wrote {} ({}), verified, in {:.1f} ms\n", args[2],
                             human_size(result->size()), elapsed);
    return EXIT_SUCCESS;
}

int cmd_info(const std::vector<std::string_view>& args) {
    if (args.size() != 1) {
        fail("info expects <patch>");
    }
    const auto patch = read_file(args[0]);
    auto info = patchwright::read_patch_info(patch);
    if (!info) {
        fail(patchwright::to_string(info.error()));
    }

    std::cout << std::format(
        "format version : {}\n"
        "old file       : {} (hash {:016x})\n"
        "new file       : {} (hash {:016x})\n"
        "copy ops       : {} ({} reused)\n"
        "insert ops     : {} ({} new data)\n"
        "patch size     : {}\n",
        info->version, human_size(info->old_size), info->old_hash, human_size(info->new_size),
        info->new_hash, info->copy_ops, human_size(info->copied_bytes), info->insert_ops,
        human_size(info->inserted_bytes), human_size(patch.size()));
    return EXIT_SUCCESS;
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string_view> args(argv + 1, argv + argc);
    if (args.empty() || args[0] == "-h" || args[0] == "--help") {
        std::cout << kUsage;
        return args.empty() ? EXIT_FAILURE : EXIT_SUCCESS;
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
