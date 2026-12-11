#include "patchwright/patch.hpp"

#include <gtest/gtest.h>

#include <random>

#include "byte_io.hpp"
#include "patchwright/hash.hpp"
#include "test_util.hpp"

namespace patchwright {
namespace {

void expect_round_trip(const std::vector<std::byte>& old_data,
                       const std::vector<std::byte>& new_data, const DiffOptions& options = {}) {
    const auto patch = make_patch(old_data, new_data, options);
    auto result = apply_patch(old_data, patch);
    ASSERT_TRUE(result.has_value()) << to_string(result.error());
    EXPECT_EQ(*result, new_data);

    auto info = read_patch_info(patch);
    ASSERT_TRUE(info.has_value()) << to_string(info.error());
    EXPECT_EQ(info->old_size, old_data.size());
    EXPECT_EQ(info->new_size, new_data.size());
    EXPECT_EQ(info->copied_bytes + info->inserted_bytes + info->added_bytes, new_data.size());
}

TEST(Patch, EmptyToEmpty) {
    expect_round_trip({}, {});
}

TEST(Patch, EmptyToData) {
    expect_round_trip({}, test::random_bytes(5000, 1));
}

TEST(Patch, DataToEmpty) {
    expect_round_trip(test::random_bytes(5000, 2), {});
}

TEST(Patch, IdenticalFilesProduceTinyPatch) {
    const auto data = test::random_bytes(1024 * 1024, 3);
    const auto patch = make_patch(data, data);
    EXPECT_LT(patch.size(), 64U);
    expect_round_trip(data, data);

    auto info = read_patch_info(patch);
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->copy_ops, 1U);
    EXPECT_EQ(info->insert_ops, 0U);
}

TEST(Patch, SmallEditInLargeFileProducesSmallPatch) {
    const auto old_data = test::random_bytes(4 * 1024 * 1024, 4);
    auto new_data = old_data;
    // Overwrite, insert and delete in different places.
    for (std::size_t i = 0; i < 100; ++i) {
        new_data[500'000 + i] ^= std::byte{0xFF};
    }
    const auto extra = test::random_bytes(300, 5);
    new_data.insert(new_data.begin() + 2'000'000, extra.begin(), extra.end());
    new_data.erase(new_data.begin() + 3'000'000, new_data.begin() + 3'000'500);

    const auto patch = make_patch(old_data, new_data);
    EXPECT_LT(patch.size(), 2'000U) << "patch should contain only the edited bytes";
    expect_round_trip(old_data, new_data);
}

TEST(Patch, ReorderedBlocksAreCopied) {
    const auto a = test::random_bytes(200'000, 6);
    const auto b = test::random_bytes(200'000, 7);
    std::vector<std::byte> old_data(a);
    old_data.insert(old_data.end(), b.begin(), b.end());
    std::vector<std::byte> new_data(b);
    new_data.insert(new_data.end(), a.begin(), a.end());

    const auto patch = make_patch(old_data, new_data);
    EXPECT_LT(patch.size(), 40'000U);
    expect_round_trip(old_data, new_data);
}

TEST(Patch, UnrelatedFilesStillRoundTrip) {
    expect_round_trip(test::random_bytes(300'000, 8), test::random_bytes(250'000, 9));
}

TEST(Patch, RandomEditsRoundTrip) {
    std::mt19937_64 rng(42);
    for (int round = 0; round < 25; ++round) {
        const auto old_data = test::random_bytes(rng() % 200'000, rng());
        auto new_data = old_data;
        const int edits = static_cast<int>(rng() % 8);
        for (int e = 0; e < edits; ++e) {
            const std::size_t pos = new_data.empty() ? 0 : rng() % new_data.size();
            switch (rng() % 3) {
                case 0: {
                    const auto extra = test::random_bytes(rng() % 5000, rng());
                    new_data.insert(new_data.begin() + static_cast<std::ptrdiff_t>(pos),
                                    extra.begin(), extra.end());
                    break;
                }
                case 1: {
                    const std::size_t len =
                        std::min<std::size_t>(rng() % 5000, new_data.size() - pos);
                    new_data.erase(new_data.begin() + static_cast<std::ptrdiff_t>(pos),
                                   new_data.begin() + static_cast<std::ptrdiff_t>(pos + len));
                    break;
                }
                default:
                    if (!new_data.empty()) {
                        new_data[pos] ^= std::byte{0x5A};
                    }
                    break;
            }
        }
        const DiffOptions options{.chunker = {.min_size = 256, .avg_size = 1024, .max_size = 8192}};
        SCOPED_TRACE(round);
        expect_round_trip(old_data, new_data, options);
    }
}

TEST(Patch, RejectsWrongOldFile) {
    const auto old_data = test::random_bytes(10'000, 10);
    const auto new_data = test::random_bytes(10'000, 11);
    const auto patch = make_patch(old_data, new_data);

    auto other = old_data;
    other[1234] ^= std::byte{1};
    EXPECT_EQ(apply_patch(other, patch).error(), Error::old_hash_mismatch);

    other.push_back(std::byte{0});
    EXPECT_EQ(apply_patch(other, patch).error(), Error::old_size_mismatch);
}

TEST(Patch, RejectsBadMagicAndVersion) {
    const auto old_data = test::random_bytes(1000, 12);
    auto patch = make_patch(old_data, old_data);

    auto bad_magic = patch;
    bad_magic[0] = std::byte{'X'};
    EXPECT_EQ(apply_patch(old_data, bad_magic).error(), Error::bad_magic);

    auto bad_version = patch;
    bad_version[4] = std::byte{99};
    EXPECT_EQ(apply_patch(old_data, bad_version).error(), Error::unsupported_version);

    EXPECT_EQ(apply_patch(old_data, {}).error(), Error::bad_magic);
}

TEST(Patch, RejectsTruncationAndTrailingData) {
    const auto old_data = test::random_bytes(50'000, 13);
    auto new_data = old_data;
    const auto extra = test::random_bytes(1000, 14);
    new_data.insert(new_data.begin() + 100, extra.begin(), extra.end());
    const auto patch = make_patch(old_data, new_data);

    for (std::size_t cut = 0; cut < patch.size(); ++cut) {
        const std::span<const std::byte> truncated(patch.data(), cut);
        EXPECT_FALSE(apply_patch(old_data, truncated).has_value()) << "cut at " << cut;
        EXPECT_FALSE(read_patch_info(truncated).has_value()) << "cut at " << cut;
    }

    auto longer = patch;
    longer.push_back(std::byte{0});
    EXPECT_EQ(apply_patch(old_data, longer).error(), Error::trailing_data);
}

TEST(Patch, CorruptedPayloadIsDetected) {
    const auto old_data = test::random_bytes(50'000, 15);
    const auto new_data = test::random_bytes(20'000, 16);  // mostly literal data
    auto patch = make_patch(old_data, new_data);
    patch[patch.size() - 10] ^= std::byte{0x01};
    EXPECT_EQ(apply_patch(old_data, patch).error(), Error::new_hash_mismatch);
}

TEST(Patch, RandomGarbageNeverCrashes) {
    const auto old_data = test::random_bytes(4096, 17);
    std::mt19937_64 rng(7);
    const auto valid = make_patch(old_data, test::random_bytes(4096, 18));
    for (int i = 0; i < 2000; ++i) {
        auto mutated = valid;
        const int flips = 1 + static_cast<int>(rng() % 4);
        for (int f = 0; f < flips; ++f) {
            mutated[rng() % mutated.size()] = static_cast<std::byte>(rng() & 0xFFU);
        }
        auto result = apply_patch(old_data, mutated);
        if (result) {
            // Only possible if the mutation did not change the meaning.
            EXPECT_EQ(result->size(), 4096U);
        }
        (void)read_patch_info(mutated);
    }
}

// Text-like data that compresses well, with a few edits between versions.
std::vector<std::byte> compressible(std::size_t size, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    constexpr std::string_view kWords[] = {"texture", "atlas", "sprite", "level", "quest",
                                           "reward",  "shop",  "map",    "event", "config"};
    std::string text;
    while (text.size() < size) {
        text += kWords[rng() % std::size(kWords)];
        text += (rng() % 8 == 0) ? '\n' : ' ';
    }
    text.resize(size);
    return test::bytes_of(text);
}

TEST(Compression, ShrinksCompressibleInserts) {
    if (!has_zstd()) {
        GTEST_SKIP() << "built without zstd";
    }
    const auto old_data = compressible(200'000, 20);
    const auto new_data = compressible(200'000, 21);  // different text, same vocabulary

    const auto raw = make_patch(old_data, new_data, {.compression = Compression::none});
    const auto packed = make_patch(old_data, new_data);
    EXPECT_LT(packed.size() * 3, raw.size()) << "zstd should shrink text inserts a lot";

    auto info = read_patch_info(packed);
    ASSERT_TRUE(info.has_value());
    EXPECT_TRUE(info->compressed);
    EXPECT_LT(info->stored_size, info->body_size);

    auto result = apply_patch(old_data, packed);
    ASSERT_TRUE(result.has_value()) << to_string(result.error());
    EXPECT_EQ(*result, new_data);
}

TEST(Compression, IncompressibleBodyIsStoredRaw) {
    const auto old_data = test::random_bytes(10'000, 22);
    const auto new_data = test::random_bytes(10'000, 23);
    auto info = read_patch_info(make_patch(old_data, new_data));
    ASSERT_TRUE(info.has_value());
    EXPECT_FALSE(info->compressed);
    EXPECT_EQ(info->stored_size, info->body_size);
}

TEST(Compression, CorruptedCompressedBodyIsRejected) {
    if (!has_zstd()) {
        GTEST_SKIP() << "built without zstd";
    }
    const auto old_data = compressible(50'000, 24);
    const auto new_data = compressible(50'000, 25);
    const auto patch = make_patch(old_data, new_data);
    ASSERT_TRUE(read_patch_info(patch)->compressed);

    for (std::size_t i = patch.size() / 2; i < patch.size(); i += 7) {
        auto broken = patch;
        broken[i] ^= std::byte{0x10};
        EXPECT_FALSE(apply_patch(old_data, broken).has_value()) << "flip at " << i;
    }
}

class ChunkCollector final : public OutputSink {
public:
    void write(std::span<const std::byte> data) override {
        ++writes;
        bytes.insert(bytes.end(), data.begin(), data.end());
    }
    std::size_t writes = 0;
    std::vector<std::byte> bytes;
};

TEST(Streaming, SinkReceivesTheSameBytes) {
    const auto old_data = test::random_bytes(500'000, 26);
    auto new_data = old_data;
    const auto extra = test::random_bytes(5'000, 27);
    new_data.insert(new_data.begin() + 250'000, extra.begin(), extra.end());

    const auto patch = make_patch(old_data, new_data);
    ChunkCollector sink;
    auto status = apply_patch(old_data, patch, sink);
    ASSERT_TRUE(status.has_value()) << to_string(status.error());
    EXPECT_EQ(sink.bytes, new_data);
    EXPECT_GE(sink.writes, 2U);
}

TEST(Streaming, InvalidPatchWritesNothing) {
    const auto old_data = test::random_bytes(100'000, 28);
    const auto new_data = test::random_bytes(100'000, 29);
    auto patch = make_patch(old_data, new_data, {.compression = Compression::none});
    patch.pop_back();  // last insert is now short

    ChunkCollector sink;
    EXPECT_FALSE(apply_patch(old_data, patch, sink).has_value());
    EXPECT_EQ(sink.writes, 0U);
}

// Builds a format version 1 patch by hand, as written by patchwright 0.1.
std::vector<std::byte> make_v1_patch(std::span<const std::byte> old_data,
                                     std::span<const std::byte> new_data,
                                     std::uint64_t copy_length) {
    detail::ByteWriter w;
    w.put_bytes(test::bytes_of("PWPT"));
    w.put_u8(1);
    w.put_varint(old_data.size());
    w.put_varint(new_data.size());
    w.put_u64_le(hash64(old_data));
    w.put_u64_le(hash64(new_data));
    w.put_varint(2);
    w.put_u8(0x00);  // COPY
    w.put_varint(0);
    w.put_varint(copy_length);
    w.put_u8(0x01);  // INSERT
    w.put_varint(new_data.size() - copy_length);
    w.put_bytes(new_data.subspan(static_cast<std::size_t>(copy_length)));
    return std::move(w).take();
}

TEST(Format, ReadsVersion1Patches) {
    const auto old_data = test::random_bytes(1000, 30);
    auto new_data = old_data;
    const auto extra = test::random_bytes(50, 31);
    new_data.insert(new_data.end(), extra.begin(), extra.end());

    const auto patch = make_v1_patch(old_data, new_data, old_data.size());
    auto result = apply_patch(old_data, patch);
    ASSERT_TRUE(result.has_value()) << to_string(result.error());
    EXPECT_EQ(*result, new_data);
    EXPECT_EQ(read_patch_info(patch)->version, 1U);
}

TEST(Format, RejectsEmptyOps) {
    const auto old_data = test::random_bytes(1000, 32);
    const auto patch = make_v1_patch(old_data, old_data, 0);  // zero-length COPY
    EXPECT_EQ(apply_patch(old_data, patch).error(), Error::invalid_op);
}

TEST(Format, WritesVersion2) {
    const auto data = test::random_bytes(1000, 33);
    EXPECT_EQ(read_patch_info(make_patch(data, data))->version, 2U);
}

TEST(Patch, ErrorsHaveMessages) {
    for (auto e : {Error::bad_magic, Error::unsupported_version, Error::truncated,
                   Error::malformed_varint, Error::unknown_op, Error::op_out_of_range,
                   Error::old_size_mismatch, Error::old_hash_mismatch, Error::new_size_mismatch,
                   Error::new_hash_mismatch, Error::trailing_data, Error::invalid_op,
                   Error::compression_unsupported, Error::decompression_failed}) {
        EXPECT_FALSE(to_string(e).empty());
    }
}

}  // namespace
}  // namespace patchwright
