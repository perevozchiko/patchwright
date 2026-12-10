#include "byte_io.hpp"

#include <gtest/gtest.h>

#include <array>
#include <limits>

namespace patchwright::detail {
namespace {

TEST(Varint, RoundTripsBoundaryValues) {
    const std::array<std::uint64_t, 10> values{0,
                                               1,
                                               127,
                                               128,
                                               16383,
                                               16384,
                                               (1ULL << 32) - 1,
                                               1ULL << 32,
                                               (1ULL << 63),
                                               std::numeric_limits<std::uint64_t>::max()};

    ByteWriter writer;
    for (auto v : values) {
        writer.put_varint(v);
    }
    const auto bytes = std::move(writer).take();

    ByteReader reader(bytes);
    for (auto v : values) {
        auto decoded = reader.get_varint();
        ASSERT_TRUE(decoded.has_value());
        EXPECT_EQ(*decoded, v);
    }
    EXPECT_TRUE(reader.at_end());
}

TEST(Varint, UsesMinimalBytesForSmallValues) {
    ByteWriter writer;
    writer.put_varint(127);
    EXPECT_EQ(std::move(writer).take().size(), 1U);
}

TEST(Varint, RejectsTruncatedInput) {
    const std::array<std::byte, 2> bytes{std::byte{0x80}, std::byte{0x80}};
    ByteReader reader(bytes);
    auto result = reader.get_varint();
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), Error::truncated);
}

TEST(Varint, RejectsOverlongEncoding) {
    std::array<std::byte, 11> bytes{};
    bytes.fill(std::byte{0xFF});
    bytes.back() = std::byte{0x01};
    ByteReader reader(bytes);
    auto result = reader.get_varint();
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), Error::malformed_varint);
}

TEST(Varint, RejectsOverflowInLastByte) {
    std::array<std::byte, 10> bytes{};
    bytes.fill(std::byte{0xFF});
    bytes.back() = std::byte{0x02};  // would set bit 64
    ByteReader reader(bytes);
    auto result = reader.get_varint();
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), Error::malformed_varint);
}

TEST(FixedWidth, U64IsLittleEndian) {
    ByteWriter writer;
    writer.put_u64_le(0x0102030405060708ULL);
    const auto bytes = std::move(writer).take();
    ASSERT_EQ(bytes.size(), 8U);
    EXPECT_EQ(bytes.front(), std::byte{0x08});
    EXPECT_EQ(bytes.back(), std::byte{0x01});

    ByteReader reader(bytes);
    EXPECT_EQ(reader.get_u64_le().value(), 0x0102030405060708ULL);
}

TEST(ByteReader, GetBytesChecksBounds) {
    const std::array<std::byte, 3> bytes{};
    ByteReader reader(bytes);
    EXPECT_FALSE(reader.get_bytes(4).has_value());
    EXPECT_TRUE(reader.get_bytes(3).has_value());
    EXPECT_TRUE(reader.at_end());
}

}  // namespace
}  // namespace patchwright::detail
