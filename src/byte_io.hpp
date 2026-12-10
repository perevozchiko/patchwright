#pragma once

// Internal helpers for the patch wire format: LEB128 varints and
// little-endian fixed-width integers. Not part of the public API.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include "patchwright/patch.hpp"

namespace patchwright::detail {

class ByteWriter {
public:
    void put_u8(std::uint8_t value) { bytes_.push_back(static_cast<std::byte>(value)); }

    void put_u64_le(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            put_u8(static_cast<std::uint8_t>(value >> (8 * i)));
        }
    }

    void put_varint(std::uint64_t value) {
        while (value >= 0x80) {
            put_u8(static_cast<std::uint8_t>(value | 0x80));
            value >>= 7;
        }
        put_u8(static_cast<std::uint8_t>(value));
    }

    void put_bytes(std::span<const std::byte> data) {
        bytes_.insert(bytes_.end(), data.begin(), data.end());
    }

    [[nodiscard]] std::vector<std::byte> take() && { return std::move(bytes_); }

private:
    std::vector<std::byte> bytes_;
};

class ByteReader {
public:
    explicit ByteReader(std::span<const std::byte> data) noexcept : data_(data) {}

    [[nodiscard]] bool at_end() const noexcept { return pos_ == data_.size(); }
    [[nodiscard]] std::size_t remaining() const noexcept { return data_.size() - pos_; }

    [[nodiscard]] std::expected<std::uint8_t, Error> get_u8() noexcept {
        if (remaining() < 1) {
            return std::unexpected(Error::truncated);
        }
        return std::to_integer<std::uint8_t>(data_[pos_++]);
    }

    [[nodiscard]] std::expected<std::uint64_t, Error> get_u64_le() noexcept {
        if (remaining() < 8) {
            return std::unexpected(Error::truncated);
        }
        std::uint64_t value = 0;
        for (int i = 0; i < 8; ++i) {
            value |= static_cast<std::uint64_t>(std::to_integer<std::uint8_t>(data_[pos_++]))
                     << (8 * i);
        }
        return value;
    }

    [[nodiscard]] std::expected<std::uint64_t, Error> get_varint() noexcept {
        std::uint64_t value = 0;
        for (unsigned shift = 0; shift < 64; shift += 7) {
            if (remaining() < 1) {
                return std::unexpected(Error::truncated);
            }
            const auto byte = std::to_integer<std::uint8_t>(data_[pos_++]);
            const std::uint64_t payload = byte & 0x7FU;
            // The 10th byte may only carry the single remaining bit.
            if (shift == 63 && payload > 1) {
                return std::unexpected(Error::malformed_varint);
            }
            value |= payload << shift;
            if ((byte & 0x80U) == 0) {
                return value;
            }
        }
        return std::unexpected(Error::malformed_varint);
    }

    [[nodiscard]] std::expected<std::span<const std::byte>, Error> get_bytes(
        std::uint64_t count) noexcept {
        if (count > remaining()) {
            return std::unexpected(Error::truncated);
        }
        const auto n = static_cast<std::size_t>(count);
        auto result = data_.subspan(pos_, n);
        pos_ += n;
        return result;
    }

private:
    std::span<const std::byte> data_;
    std::size_t pos_ = 0;
};

}  // namespace patchwright::detail
