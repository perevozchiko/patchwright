#include "patchwright/chunker.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <stdexcept>

#include "test_util.hpp"

namespace patchwright {
namespace {

void expect_covers(const std::vector<Chunk>& chunks, std::size_t total) {
    std::size_t expected_offset = 0;
    for (const auto& c : chunks) {
        EXPECT_EQ(c.offset, expected_offset);
        EXPECT_GT(c.size, 0U);
        expected_offset += c.size;
    }
    EXPECT_EQ(expected_offset, total);
}

TEST(Chunker, EmptyInputHasNoChunks) {
    EXPECT_TRUE(split_into_chunks({}).empty());
}

TEST(Chunker, SmallInputIsOneChunk) {
    const auto data = test::random_bytes(100, 1);
    const auto chunks = split_into_chunks(data);
    ASSERT_EQ(chunks.size(), 1U);
    EXPECT_EQ(chunks[0], (Chunk{0, 100}));
}

TEST(Chunker, ChunksCoverInputAndRespectLimits) {
    const ChunkerOptions options{};
    const auto data = test::random_bytes(2 * 1024 * 1024, 2);
    const auto chunks = split_into_chunks(data, options);
    expect_covers(chunks, data.size());

    for (std::size_t i = 0; i + 1 < chunks.size(); ++i) {
        EXPECT_GE(chunks[i].size, options.min_size);
        EXPECT_LE(chunks[i].size, options.max_size);
    }
}

TEST(Chunker, AverageSizeIsNearTarget) {
    const ChunkerOptions options{};
    const auto data = test::random_bytes(8 * 1024 * 1024, 3);
    const auto chunks = split_into_chunks(data, options);
    const double average = static_cast<double>(data.size()) / static_cast<double>(chunks.size());
    EXPECT_GT(average, static_cast<double>(options.avg_size) * 0.5);
    EXPECT_LT(average, static_cast<double>(options.avg_size) * 2.0);
}

TEST(Chunker, ConstantInputIsCutAtMaxSize) {
    const ChunkerOptions options{};
    const std::vector<std::byte> data(options.max_size * 3, std::byte{0});
    const auto chunks = split_into_chunks(data, options);
    expect_covers(chunks, data.size());
    for (const auto& c : chunks) {
        EXPECT_LE(c.size, options.max_size);
    }
}

TEST(Chunker, BoundariesResyncAfterInsertion) {
    // Content-defined chunking: after an insertion near the start, most
    // chunks later in the file must be identical (just shifted).
    const auto original = test::random_bytes(1024 * 1024, 4);
    auto edited = original;
    const auto extra = test::random_bytes(37, 5);
    edited.insert(edited.begin() + 1000, extra.begin(), extra.end());

    const auto a = split_into_chunks(original);
    const auto b = split_into_chunks(edited);

    std::size_t shared = 0;
    for (const auto& cb : b) {
        if (cb.offset < 1000 + extra.size()) {
            continue;
        }
        const Chunk shifted{cb.offset - extra.size(), cb.size};
        if (std::ranges::find(a, shifted) != a.end()) {
            ++shared;
        }
    }
    EXPECT_GE(shared + 3, b.size());
}

TEST(Chunker, RejectsInvalidOptions) {
    EXPECT_THROW(validate({.min_size = 16, .avg_size = 64, .max_size = 128}),
                 std::invalid_argument);
    EXPECT_THROW(validate({.min_size = 1024, .avg_size = 3000, .max_size = 8192}),
                 std::invalid_argument);
    EXPECT_THROW(validate({.min_size = 4096, .avg_size = 4096, .max_size = 8192}),
                 std::invalid_argument);
    EXPECT_NO_THROW(validate({.min_size = 256, .avg_size = 1024, .max_size = 8192}));
}

}  // namespace
}  // namespace patchwright
