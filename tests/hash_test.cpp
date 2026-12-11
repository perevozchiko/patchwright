#include "patchwright/hash.hpp"

#include <gtest/gtest.h>

#include "test_util.hpp"

namespace patchwright {
namespace {

TEST(Hash64, IsDeterministic) {
    const auto data = test::random_bytes(1000, 1);
    EXPECT_EQ(hash64(data), hash64(data));
}

TEST(Hash64, MatchesReferenceValues) {
    // Patches store these hashes, so the function must give the same values
    // on every platform and in every release of format version 1.
    EXPECT_EQ(hash64({}), 0xd8a310150df90781ULL);
    EXPECT_EQ(hash64(test::bytes_of("abc")), 0xfed2fc3392fbbdadULL);

    std::vector<std::byte> sequence(256);
    for (std::size_t i = 0; i < sequence.size(); ++i) {
        sequence[i] = static_cast<std::byte>(i);
    }
    EXPECT_EQ(hash64(sequence), 0x03eb0583da12ea85ULL);
}

TEST(Hash64, DependsOnSeedAndLength) {
    const auto data = test::random_bytes(64, 2);
    EXPECT_NE(hash64(data, 0), hash64(data, 1));
    // A trailing zero byte must change the hash.
    auto longer = data;
    longer.push_back(std::byte{0});
    EXPECT_NE(hash64(data), hash64(longer));
}

TEST(Hash64, SingleBitFlipChangesHash) {
    const auto data = test::random_bytes(4096, 3);
    const auto base = hash64(data);
    for (std::size_t i = 0; i < data.size(); i += 97) {
        auto copy = data;
        copy[i] ^= std::byte{0x01};
        EXPECT_NE(hash64(copy), base) << "flip at byte " << i;
    }
}

}  // namespace
}  // namespace patchwright

namespace patchwright {
namespace {

TEST(Hasher64, IncrementalMatchesOneShot) {
    const auto data = test::random_bytes(10'000, 4);
    const auto expected = hash64(data);
    for (std::size_t piece : {1U, 3U, 7U, 8U, 9U, 64U, 1000U, 4099U}) {
        Hasher64 hasher(data.size());
        for (std::size_t pos = 0; pos < data.size(); pos += piece) {
            const auto n = std::min(piece, data.size() - pos);
            hasher.update(std::span<const std::byte>(data).subspan(pos, n));
        }
        EXPECT_EQ(hasher.finish(), expected) << "piece size " << piece;
    }
}

TEST(Hasher64, EmptyUpdatesDoNotChangeResult) {
    const auto data = test::random_bytes(100, 5);
    Hasher64 hasher(data.size());
    hasher.update({});
    hasher.update(data);
    hasher.update({});
    EXPECT_EQ(hasher.finish(), hash64(data));
}

}  // namespace
}  // namespace patchwright
