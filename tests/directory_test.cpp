#include "patchwright/directory.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "byte_io.hpp"
#include "patchwright/hash.hpp"
#include "test_util.hpp"

namespace fs = std::filesystem;
using patchwright::DirectoryError;
using patchwright::test::bytes_of;
using patchwright::test::random_bytes;

namespace {

class VectorSink final : public patchwright::OutputSink {
public:
    void write(std::span<const std::byte> data) override {
        bytes.insert(bytes.end(), data.begin(), data.end());
    }
    std::vector<std::byte> bytes;
};

void write_file(const fs::path& path, std::span<const std::byte> data) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
}

std::vector<std::byte> read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<char> chars((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<std::byte> bytes(chars.size());
    if (!chars.empty()) {
        std::memcpy(bytes.data(), chars.data(), chars.size());
    }
    return bytes;
}

/// Lists a tree as sorted (relative path, contents) pairs.
std::vector<std::pair<std::string, std::vector<std::byte>>> snapshot(const fs::path& root) {
    std::vector<std::pair<std::string, std::vector<std::byte>>> files;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (entry.is_regular_file()) {
            files.emplace_back(entry.path().lexically_relative(root).generic_string(),
                               read_file(entry.path()));
        }
    }
    std::ranges::sort(files);
    return files;
}

class DirectoryPatch : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        root_ = fs::temp_directory_path() /
                (std::string("patchwright-") + info->test_suite_name() + "-" + info->name() + "-" +
                 std::to_string(std::random_device{}()));
        fs::remove_all(root_);
        fs::create_directories(old_dir());
        fs::create_directories(new_dir());
    }
    void TearDown() override { fs::remove_all(root_); }

    [[nodiscard]] fs::path old_dir() const { return root_ / "old"; }
    [[nodiscard]] fs::path new_dir() const { return root_ / "new"; }
    [[nodiscard]] fs::path out_dir() const { return root_ / "out"; }

    std::vector<std::byte> diff(patchwright::DirectoryDiffStats* stats = nullptr) {
        VectorSink sink;
        auto result = patchwright::make_directory_patch(old_dir(), new_dir(), sink);
        EXPECT_TRUE(result.has_value()) << (result ? "" : result.error().message());
        if (result && stats != nullptr) {
            *stats = *result;
        }
        if (result) {
            EXPECT_EQ(result->patch_size, sink.bytes.size());
        }
        return std::move(sink.bytes);
    }

    void build_sample_trees() {
        const auto atlas = random_bytes(300'000, 1);
        const auto level = random_bytes(80'000, 2);
        write_file(old_dir() / "data/atlas.pak", atlas);
        write_file(old_dir() / "data/level1.pak", level);
        write_file(old_dir() / "config.json", bytes_of(R"({"version": 1})"));
        write_file(old_dir() / "obsolete.bin", random_bytes(1000, 3));

        auto atlas2 = atlas;
        for (std::size_t i = 100'000; i < 100'100; ++i) {
            atlas2[i] = std::byte{0x42};
        }
        write_file(new_dir() / "data/atlas.pak", atlas2);                      // patched
        write_file(new_dir() / "levels/level1.pak", level);                    // moved
        write_file(new_dir() / "config.json", bytes_of(R"({"version": 1})"));  // unchanged
        write_file(new_dir() / "data/new.pak", random_bytes(5000, 4));         // added
        write_file(new_dir() / "empty.txt", {});                               // added, empty
    }

    fs::path root_;
};

TEST_F(DirectoryPatch, RoundTripsATree) {
    build_sample_trees();
    patchwright::DirectoryDiffStats stats;
    const auto patch = diff(&stats);

    EXPECT_EQ(stats.files, 5U);
    EXPECT_EQ(stats.unchanged, 1U);
    EXPECT_EQ(stats.patched, 1U);
    EXPECT_EQ(stats.moved, 1U);
    EXPECT_EQ(stats.added, 2U);
    EXPECT_EQ(stats.removed, 1U);
    EXPECT_LT(patch.size(), 20'000U);  // the 300 KB atlas changed by 100 bytes

    auto applied = patchwright::apply_directory_patch(old_dir(), patch, out_dir());
    ASSERT_TRUE(applied.has_value()) << applied.error().message();
    EXPECT_EQ(applied->files, 5U);
    EXPECT_EQ(snapshot(out_dir()), snapshot(new_dir()));
    EXPECT_FALSE(fs::exists(root_ / "out.partial"));
}

TEST_F(DirectoryPatch, InfoMatchesDiffStats) {
    build_sample_trees();
    patchwright::DirectoryDiffStats stats;
    const auto patch = diff(&stats);
    auto info = patchwright::read_directory_patch_info(patch);
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->files, stats.files);
    EXPECT_EQ(info->unchanged, stats.unchanged);
    EXPECT_EQ(info->patched, stats.patched);
    EXPECT_EQ(info->moved, stats.moved);
    EXPECT_EQ(info->added, stats.added);
    EXPECT_EQ(info->total_size, stats.new_tree_size);
    EXPECT_TRUE(patchwright::is_directory_patch(patch));
}

TEST_F(DirectoryPatch, DiffIsDeterministic) {
    build_sample_trees();
    EXPECT_EQ(diff(), diff());
}

TEST_F(DirectoryPatch, EmptyTrees) {
    const auto patch = diff();
    auto applied = patchwright::apply_directory_patch(old_dir(), patch, out_dir());
    ASSERT_TRUE(applied.has_value());
    EXPECT_EQ(applied->files, 0U);
    EXPECT_TRUE(fs::is_directory(out_dir()));
}

#ifndef _WIN32
TEST_F(DirectoryPatch, KeepsExecutableBit) {
    write_file(new_dir() / "bin/tool", bytes_of("#!/bin/sh\necho hi\n"));
    fs::permissions(new_dir() / "bin/tool", fs::perms::owner_exec, fs::perm_options::add);
    write_file(new_dir() / "notes.txt", bytes_of("plain"));
    const auto patch = diff();
    ASSERT_TRUE(patchwright::apply_directory_patch(old_dir(), patch, out_dir()).has_value());
    EXPECT_NE(fs::status(out_dir() / "bin/tool").permissions() & fs::perms::owner_exec,
              fs::perms::none);
    EXPECT_EQ(fs::status(out_dir() / "notes.txt").permissions() & fs::perms::owner_exec,
              fs::perms::none);
}

TEST_F(DirectoryPatch, RejectsSymlinksWhenDiffing) {
    write_file(new_dir() / "real.txt", bytes_of("x"));
    fs::create_symlink("real.txt", new_dir() / "link.txt");
    VectorSink sink;
    auto result = patchwright::make_directory_patch(old_dir(), new_dir(), sink);
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().kind, DirectoryError::Kind::unsupported_file);
    EXPECT_EQ(result.error().path, "link.txt");
}
#endif

TEST_F(DirectoryPatch, RefusesExistingOutput) {
    build_sample_trees();
    const auto patch = diff();
    fs::create_directories(out_dir());
    write_file(out_dir() / "keep.txt", bytes_of("user data"));
    auto applied = patchwright::apply_directory_patch(old_dir(), patch, out_dir());
    ASSERT_FALSE(applied.has_value());
    EXPECT_EQ(applied.error().kind, DirectoryError::Kind::output_exists);
    EXPECT_EQ(read_file(out_dir() / "keep.txt"), bytes_of("user data"));
}

TEST_F(DirectoryPatch, ChangedOldTreeLeavesNothingBehind) {
    build_sample_trees();
    const auto patch = diff();
    write_file(old_dir() / "config.json", bytes_of(R"({"version": 2})"));

    auto applied = patchwright::apply_directory_patch(old_dir(), patch, out_dir());
    ASSERT_FALSE(applied.has_value());
    EXPECT_EQ(applied.error().kind, DirectoryError::Kind::source_mismatch);
    EXPECT_EQ(applied.error().path, "config.json");
    EXPECT_FALSE(fs::exists(out_dir()));
    EXPECT_FALSE(fs::exists(root_ / "out.partial"));
}

TEST_F(DirectoryPatch, MissingSourceIsReported) {
    build_sample_trees();
    const auto patch = diff();
    fs::remove(old_dir() / "data/level1.pak");
    auto applied = patchwright::apply_directory_patch(old_dir(), patch, out_dir());
    ASSERT_FALSE(applied.has_value());
    EXPECT_EQ(applied.error().kind, DirectoryError::Kind::source_missing);
    EXPECT_EQ(applied.error().path, "data/level1.pak");
}

TEST_F(DirectoryPatch, TruncatedPatchesAreRejected) {
    build_sample_trees();
    const auto patch = diff();
    for (std::size_t size = 0; size < patch.size(); size += 97) {
        auto parsed = patchwright::parse_directory_patch(std::span(patch).first(size));
        EXPECT_FALSE(parsed.has_value()) << "size " << size;
    }
    auto extra = patch;
    extra.push_back(std::byte{0});
    EXPECT_FALSE(patchwright::parse_directory_patch(extra).has_value());
}

TEST_F(DirectoryPatch, RandomCorruptionNeverEscapesOrCrashes) {
    build_sample_trees();
    const auto patch = diff();
    std::mt19937_64 rng(7);
    for (int round = 0; round < 300; ++round) {
        auto broken = patch;
        const int flips = 1 + static_cast<int>(rng() % 4);
        for (int i = 0; i < flips; ++i) {
            broken[rng() % broken.size()] ^= static_cast<std::byte>(1U << (rng() % 8));
        }
        auto parsed = patchwright::parse_directory_patch(broken);
        if (!parsed) {
            continue;
        }
        for (const auto& entry : parsed->entries) {
            EXPECT_TRUE(patchwright::is_safe_relative_path(entry.path));
        }
        const fs::path out = root_ / ("fuzz" + std::to_string(round));
        auto applied = patchwright::apply_directory_patch(old_dir(), broken, out);
        if (applied) {
            EXPECT_EQ(snapshot(out), snapshot(new_dir()));
        } else {
            EXPECT_FALSE(fs::exists(out));
        }
    }
}

TEST(DirectoryPaths, SafeRelativePaths) {
    using patchwright::is_safe_relative_path;
    EXPECT_TRUE(is_safe_relative_path("a"));
    EXPECT_TRUE(is_safe_relative_path("data/textures/atlas.pak"));
    EXPECT_TRUE(is_safe_relative_path("..hidden/file"));
    EXPECT_TRUE(is_safe_relative_path("name.with.dots"));

    EXPECT_FALSE(is_safe_relative_path(""));
    EXPECT_FALSE(is_safe_relative_path("/etc/passwd"));
    EXPECT_FALSE(is_safe_relative_path("../escape"));
    EXPECT_FALSE(is_safe_relative_path("a/../../escape"));
    EXPECT_FALSE(is_safe_relative_path("a/./b"));
    EXPECT_FALSE(is_safe_relative_path("a//b"));
    EXPECT_FALSE(is_safe_relative_path("a/"));
    EXPECT_FALSE(is_safe_relative_path(".."));
    EXPECT_FALSE(is_safe_relative_path("."));
    EXPECT_FALSE(is_safe_relative_path("C:/Windows"));
    EXPECT_FALSE(is_safe_relative_path("a\\..\\b"));
    EXPECT_FALSE(is_safe_relative_path(std::string_view("a\0b", 3)));
    EXPECT_FALSE(is_safe_relative_path(std::string(5000, 'a')));
}

struct HandEntry {
    std::string path;
    std::uint8_t kind = 0;  // copy
    std::uint8_t mode = 1;  // same path
    std::string source;     // for mode 2
    std::uint64_t size = 0;
    std::uint64_t hash = 0;
    std::vector<std::byte> blob;  // for kind 1
};

/// Builds an uncompressed directory patch by hand, the way an attacker could.
std::vector<std::byte> hand_made(const std::vector<HandEntry>& entries) {
    patchwright::detail::ByteWriter list;
    std::vector<std::byte> blobs;
    list.put_varint(entries.size());
    for (const auto& e : entries) {
        list.put_varint(e.path.size());
        list.put_bytes(bytes_of(e.path));
        list.put_u8(e.kind);
        list.put_u8(e.mode);
        list.put_u8(0);
        list.put_varint(e.size);
        list.put_u64_le(e.hash);
        if (e.mode == 2) {
            list.put_varint(e.source.size());
            list.put_bytes(bytes_of(e.source));
        }
        if (e.kind == 1) {
            list.put_varint(e.blob.size());
            blobs.insert(blobs.end(), e.blob.begin(), e.blob.end());
        }
    }
    const auto raw = std::move(list).take();
    patchwright::detail::ByteWriter w;
    w.put_bytes(bytes_of("PWDR"));
    w.put_u8(1);
    w.put_bytes(blobs);
    w.put_bytes(raw);
    w.put_u64_le(5 + blobs.size());
    w.put_u64_le(raw.size());
    w.put_u64_le(raw.size());
    w.put_u64_le(patchwright::hash64(raw));
    w.put_u8(0);
    w.put_bytes(bytes_of("PWDR"));
    return std::move(w).take();
}

std::vector<std::byte> hand_made_patch(const std::vector<std::string>& paths,
                                       const std::string& source = "") {
    std::vector<HandEntry> entries;
    for (const auto& path : paths) {
        HandEntry entry;
        entry.path = path;
        entry.mode = source.empty() ? 1 : 2;
        entry.source = source;
        entries.push_back(entry);
    }
    return hand_made(entries);
}

HandEntry new_file_entry(std::string_view contents) {
    HandEntry entry;
    entry.path = "a";
    entry.kind = 1;
    entry.mode = 0;
    entry.size = contents.size();
    entry.hash = patchwright::hash64(bytes_of(contents));
    entry.blob = patchwright::make_patch({}, bytes_of(contents));
    return entry;
}

TEST(DirectoryPaths, PatchCannotWriteOutsideTheOutput) {
    for (const std::string path : {"../evil", "/tmp/evil", "a/../../evil", "C:/evil", "a\\b"}) {
        auto parsed = patchwright::parse_directory_patch(hand_made_patch({path}));
        ASSERT_FALSE(parsed.has_value()) << path;
        EXPECT_EQ(parsed.error().kind, DirectoryError::Kind::invalid_path) << path;
    }
}

TEST(DirectoryPaths, PatchCannotReadOutsideTheOldTree) {
    auto parsed = patchwright::parse_directory_patch(hand_made_patch({"a"}, "../../etc/passwd"));
    ASSERT_FALSE(parsed.has_value());
    EXPECT_EQ(parsed.error().kind, DirectoryError::Kind::invalid_path);
}

TEST(DirectoryPaths, DuplicateAndUnsortedPathsAreRejected) {
    EXPECT_FALSE(patchwright::parse_directory_patch(hand_made_patch({"a", "a"})).has_value());
    EXPECT_FALSE(patchwright::parse_directory_patch(hand_made_patch({"b", "a"})).has_value());
    EXPECT_TRUE(patchwright::parse_directory_patch(hand_made_patch({"a", "b"})).has_value());
}

TEST(DirectoryPaths, FileCannotAlsoBeADirectory) {
    auto parsed = patchwright::parse_directory_patch(hand_made_patch({"a", "a/b"}));
    ASSERT_FALSE(parsed.has_value());
    EXPECT_EQ(parsed.error().kind, DirectoryError::Kind::invalid_path);
}

TEST(DirectoryPaths, FilePatchMustMatchItsEntry) {
    auto entry = new_file_entry("hello");
    ASSERT_TRUE(patchwright::parse_directory_patch(hand_made({entry})).has_value());

    entry.hash = 12345;
    auto parsed = patchwright::parse_directory_patch(hand_made({entry}));
    ASSERT_FALSE(parsed.has_value());
    EXPECT_EQ(parsed.error().kind, DirectoryError::Kind::bad_patch);

    // A copy needs a source.
    HandEntry copy;
    copy.path = "a";
    copy.mode = 0;
    EXPECT_FALSE(patchwright::parse_directory_patch(hand_made({copy})).has_value());
}

TEST(DirectoryPaths, FilePatchMustStayInsideTheDataArea) {
    auto patch = hand_made({new_file_entry("hello")});
    ASSERT_TRUE(patchwright::parse_directory_patch(patch).has_value());
    // Move the start of the file list one byte earlier, into the file data.
    auto& offset_low = patch[patch.size() - 37];
    offset_low = static_cast<std::byte>(std::to_integer<int>(offset_low) - 1);
    EXPECT_FALSE(patchwright::parse_directory_patch(patch).has_value());
}

TEST(DirectoryPaths, MetadataSizesMustAgree) {
    auto patch = hand_made({new_file_entry("hello")});
    // Claim a larger uncompressed file list than is stored.
    auto& size_low = patch[patch.size() - 29];
    size_low = static_cast<std::byte>(std::to_integer<int>(size_low) + 1);
    EXPECT_FALSE(patchwright::parse_directory_patch(patch).has_value());
}

TEST(DirectoryPaths, ErrorsHaveMessages) {
    using Kind = DirectoryError::Kind;
    for (auto kind :
         {Kind::bad_patch, Kind::invalid_path, Kind::unsupported_file, Kind::source_missing,
          Kind::source_mismatch, Kind::output_exists, Kind::io_error}) {
        DirectoryError error{
            .kind = kind, .patch_error = patchwright::Error::truncated, .path = "x", .detail = {}};
        EXPECT_FALSE(error.message().empty());
        EXPECT_NE(error.message().find('x'), std::string::npos);
    }
}

}  // namespace
