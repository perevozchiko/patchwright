#include "patchwright/patch.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_map>

#include "byte_io.hpp"
#include "patchwright/hash.hpp"

namespace patchwright {
namespace {

// Wire format, version 1 (all integers are LEB128 varints unless noted):
//
//   magic        4 bytes  "PWPT"
//   version      u8       1
//   old_size     varint
//   new_size     varint
//   old_hash     u64 LE   hash64 of the old file
//   new_hash     u64 LE   hash64 of the new file
//   op_count     varint
//   ops          op_count times:
//     0x00 COPY    varint old_offset, varint length
//     0x01 INSERT  varint length, then `length` raw bytes
constexpr std::array<std::byte, 4> kMagic{std::byte{'P'}, std::byte{'W'}, std::byte{'P'},
                                          std::byte{'T'}};
constexpr std::uint8_t kVersion = 1;
constexpr std::uint8_t kOpCopy = 0x00;
constexpr std::uint8_t kOpInsert = 0x01;

// Upper bound for the up-front reservation of the output buffer, so a forged
// header cannot make us allocate gigabytes before any op is validated.
constexpr std::uint64_t kMaxReserve = 256ULL * 1024 * 1024;

enum class OpKind : std::uint8_t { copy, insert };

struct Op {
    OpKind kind;
    std::size_t old_offset;  // COPY only
    std::size_t new_offset;  // position in the new file where the op starts
    std::size_t length;
};

struct Header {
    std::uint8_t version = 0;
    std::uint64_t old_size = 0;
    std::uint64_t new_size = 0;
    std::uint64_t old_hash = 0;
    std::uint64_t new_hash = 0;
    std::uint64_t op_count = 0;
};

// ---------------------------------------------------------------------------
// Diff
// ---------------------------------------------------------------------------

struct ChunkRef {
    std::size_t offset;
    std::size_t size;
};

class OpBuilder {
public:
    void copy(std::size_t old_offset, std::size_t new_offset, std::size_t length) {
        if (length == 0) {
            return;
        }
        if (!ops_.empty()) {
            Op& last = ops_.back();
            if (last.kind == OpKind::copy && last.old_offset + last.length == old_offset &&
                last.new_offset + last.length == new_offset) {
                last.length += length;
                return;
            }
        }
        ops_.push_back({OpKind::copy, old_offset, new_offset, length});
    }

    void insert(std::size_t new_offset, std::size_t length) {
        if (length == 0) {
            return;
        }
        ops_.push_back({OpKind::insert, 0, new_offset, length});
    }

    [[nodiscard]] const std::vector<Op>& ops() const noexcept { return ops_; }

private:
    std::vector<Op> ops_;
};

[[nodiscard]] bool equal_bytes(std::span<const std::byte> a, std::span<const std::byte> b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size()) == 0;
}

std::vector<Op> compute_ops(std::span<const std::byte> old_data,
                            std::span<const std::byte> new_data, const DiffOptions& options) {
    // Index every chunk of the old file by its hash. On a hash collision the
    // first chunk wins; matches are always confirmed byte by byte below.
    std::unordered_map<std::uint64_t, ChunkRef> index;
    const auto old_chunks = split_into_chunks(old_data, options.chunker);
    index.reserve(old_chunks.size());
    for (const Chunk& c : old_chunks) {
        index.try_emplace(hash64(old_data.subspan(c.offset, c.size)), ChunkRef{c.offset, c.size});
    }

    OpBuilder builder;
    std::size_t literal_start = 0;  // first byte of new_data not yet covered by an op

    for (const Chunk& c : split_into_chunks(new_data, options.chunker)) {
        if (c.offset < literal_start) {
            // Part of this chunk was already consumed by extending a match.
            continue;
        }

        const auto chunk_bytes = new_data.subspan(c.offset, c.size);
        const auto it = index.find(hash64(chunk_bytes));
        if (it == index.end() ||
            !equal_bytes(old_data.subspan(it->second.offset, it->second.size), chunk_bytes)) {
            continue;  // stays in the pending literal run
        }

        std::size_t new_pos = c.offset;
        std::size_t old_pos = it->second.offset;

        // Grow the match backwards into the pending literal bytes.
        while (new_pos > literal_start && old_pos > 0 &&
               old_data[old_pos - 1] == new_data[new_pos - 1]) {
            --new_pos;
            --old_pos;
        }

        // Grow the match forwards past the end of the chunk.
        std::size_t length = c.offset + c.size - new_pos;
        while (new_pos + length < new_data.size() && old_pos + length < old_data.size() &&
               old_data[old_pos + length] == new_data[new_pos + length]) {
            ++length;
        }

        builder.insert(literal_start, new_pos - literal_start);
        builder.copy(old_pos, new_pos, length);
        literal_start = new_pos + length;
    }

    builder.insert(literal_start, new_data.size() - literal_start);
    return builder.ops();
}

// ---------------------------------------------------------------------------
// Parsing
// ---------------------------------------------------------------------------

std::expected<Header, Error> read_header(detail::ByteReader& reader) {
    auto magic = reader.get_bytes(kMagic.size());
    if (!magic) {
        return std::unexpected(Error::bad_magic);
    }
    if (!std::ranges::equal(*magic, kMagic)) {
        return std::unexpected(Error::bad_magic);
    }

    Header h;
    auto version = reader.get_u8();
    if (!version) {
        return std::unexpected(version.error());
    }
    h.version = *version;
    if (h.version != kVersion) {
        return std::unexpected(Error::unsupported_version);
    }

    auto old_size = reader.get_varint();
    if (!old_size)
        return std::unexpected(old_size.error());
    auto new_size = reader.get_varint();
    if (!new_size)
        return std::unexpected(new_size.error());
    auto old_hash = reader.get_u64_le();
    if (!old_hash)
        return std::unexpected(old_hash.error());
    auto new_hash = reader.get_u64_le();
    if (!new_hash)
        return std::unexpected(new_hash.error());
    auto op_count = reader.get_varint();
    if (!op_count)
        return std::unexpected(op_count.error());

    h.old_size = *old_size;
    h.new_size = *new_size;
    h.old_hash = *old_hash;
    h.new_hash = *new_hash;
    h.op_count = *op_count;
    return h;
}

struct ParsedCopy {
    std::uint64_t old_offset;
    std::uint64_t length;
};

struct ParsedInsert {
    std::span<const std::byte> bytes;
};

// Reads every op after the header, checks it against the sizes declared in
// the header, and passes it to `on_copy` / `on_insert`.
template <typename OnCopy, typename OnInsert>
std::expected<void, Error> read_ops(detail::ByteReader& reader, const Header& header,
                                    OnCopy&& on_copy, OnInsert&& on_insert) {
    std::uint64_t produced = 0;
    for (std::uint64_t i = 0; i < header.op_count; ++i) {
        auto tag = reader.get_u8();
        if (!tag) {
            return std::unexpected(tag.error());
        }

        if (*tag == kOpCopy) {
            auto offset = reader.get_varint();
            if (!offset)
                return std::unexpected(offset.error());
            auto length = reader.get_varint();
            if (!length)
                return std::unexpected(length.error());
            if (*offset > header.old_size || *length > header.old_size - *offset) {
                return std::unexpected(Error::op_out_of_range);
            }
            if (*length > header.new_size - produced) {
                return std::unexpected(Error::new_size_mismatch);
            }
            produced += *length;
            on_copy(ParsedCopy{*offset, *length});
        } else if (*tag == kOpInsert) {
            auto length = reader.get_varint();
            if (!length)
                return std::unexpected(length.error());
            if (*length > header.new_size - produced) {
                return std::unexpected(Error::new_size_mismatch);
            }
            auto bytes = reader.get_bytes(*length);
            if (!bytes)
                return std::unexpected(bytes.error());
            produced += *length;
            on_insert(ParsedInsert{*bytes});
        } else {
            return std::unexpected(Error::unknown_op);
        }
    }

    if (!reader.at_end()) {
        return std::unexpected(Error::trailing_data);
    }
    if (produced != header.new_size) {
        return std::unexpected(Error::new_size_mismatch);
    }
    return {};
}

}  // namespace

std::string_view to_string(Error error) noexcept {
    switch (error) {
        case Error::bad_magic:
            return "not a patchwright patch (bad magic)";
        case Error::unsupported_version:
            return "unsupported patch format version";
        case Error::truncated:
            return "patch is truncated";
        case Error::malformed_varint:
            return "patch contains a malformed integer";
        case Error::unknown_op:
            return "patch contains an unknown operation";
        case Error::op_out_of_range:
            return "patch copies bytes outside the old file";
        case Error::old_size_mismatch:
            return "old file has a different size than the patch expects";
        case Error::old_hash_mismatch:
            return "old file content does not match the patch";
        case Error::new_size_mismatch:
            return "patch produces a different size than declared";
        case Error::new_hash_mismatch:
            return "patched output failed verification";
        case Error::trailing_data:
            return "patch has unexpected trailing data";
    }
    return "unknown error";
}

std::vector<std::byte> make_patch(std::span<const std::byte> old_data,
                                  std::span<const std::byte> new_data, const DiffOptions& options) {
    const auto ops = compute_ops(old_data, new_data, options);

    detail::ByteWriter out;
    out.put_bytes(kMagic);
    out.put_u8(kVersion);
    out.put_varint(old_data.size());
    out.put_varint(new_data.size());
    out.put_u64_le(hash64(old_data));
    out.put_u64_le(hash64(new_data));
    out.put_varint(ops.size());

    for (const Op& op : ops) {
        if (op.kind == OpKind::copy) {
            out.put_u8(kOpCopy);
            out.put_varint(op.old_offset);
            out.put_varint(op.length);
        } else {
            out.put_u8(kOpInsert);
            out.put_varint(op.length);
            out.put_bytes(new_data.subspan(op.new_offset, op.length));
        }
    }
    return std::move(out).take();
}

std::expected<std::vector<std::byte>, Error> apply_patch(std::span<const std::byte> old_data,
                                                         std::span<const std::byte> patch) {
    detail::ByteReader reader(patch);
    auto header = read_header(reader);
    if (!header) {
        return std::unexpected(header.error());
    }
    if (header->old_size != old_data.size()) {
        return std::unexpected(Error::old_size_mismatch);
    }
    if (hash64(old_data) != header->old_hash) {
        return std::unexpected(Error::old_hash_mismatch);
    }

    std::vector<std::byte> out;
    out.reserve(static_cast<std::size_t>(std::min(header->new_size, kMaxReserve)));

    auto status = read_ops(
        reader, *header,
        [&](const ParsedCopy& copy) {
            const auto src = old_data.subspan(static_cast<std::size_t>(copy.old_offset),
                                              static_cast<std::size_t>(copy.length));
            out.insert(out.end(), src.begin(), src.end());
        },
        [&](const ParsedInsert& insert) {
            out.insert(out.end(), insert.bytes.begin(), insert.bytes.end());
        });
    if (!status) {
        return std::unexpected(status.error());
    }

    if (hash64(out) != header->new_hash) {
        return std::unexpected(Error::new_hash_mismatch);
    }
    return out;
}

std::expected<PatchInfo, Error> read_patch_info(std::span<const std::byte> patch) {
    detail::ByteReader reader(patch);
    auto header = read_header(reader);
    if (!header) {
        return std::unexpected(header.error());
    }

    PatchInfo info;
    info.version = header->version;
    info.old_size = header->old_size;
    info.new_size = header->new_size;
    info.old_hash = header->old_hash;
    info.new_hash = header->new_hash;

    auto status = read_ops(
        reader, *header,
        [&](const ParsedCopy& copy) {
            ++info.copy_ops;
            info.copied_bytes += copy.length;
        },
        [&](const ParsedInsert& insert) {
            ++info.insert_ops;
            info.inserted_bytes += insert.bytes.size();
        });
    if (!status) {
        return std::unexpected(status.error());
    }
    return info;
}

}  // namespace patchwright
