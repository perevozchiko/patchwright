#include "patchwright/patch.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <unordered_map>

#include "byte_io.hpp"
#include "patchwright/hash.hpp"

#if PATCHWRIGHT_HAS_ZSTD
#include <zstd.h>
#endif

namespace patchwright {
namespace {

// Wire format, version 2 (all integers are LEB128 varints unless noted):
//
//   magic        4 bytes  "PWPT"
//   version      u8       2
//   flags        u8       bit 0: op stream is zstd-compressed
//   old_size     varint
//   new_size     varint
//   old_hash     u64 LE   hash64 of the old file
//   new_hash     u64 LE   hash64 of the new file
//   op_count     varint
//   body_size    varint   op stream size before compression
//   stored_size  varint   op stream size as stored below
//   body         stored_size bytes, the op stream:
//     0x00 COPY    varint old_offset, varint length (length > 0)
//     0x01 INSERT  varint length (> 0), then `length` raw bytes
//     0x02 ADD     varint old_offset, varint length (> 0), then `length`
//                  bytes; output byte i = old[old_offset + i] + byte i (mod 256)
//
// Version 1 had no flags, body_size or stored_size: the uncompressed op
// stream followed op_count directly. It is still accepted on input.
constexpr std::array<std::byte, 4> kMagic{std::byte{'P'}, std::byte{'W'}, std::byte{'P'},
                                          std::byte{'T'}};
constexpr std::uint8_t kVersion1 = 1;
constexpr std::uint8_t kVersion2 = 2;
constexpr std::uint8_t kFlagZstd = 0x01;
constexpr std::uint8_t kKnownFlags = kFlagZstd;
constexpr std::uint8_t kOpCopy = 0x00;
constexpr std::uint8_t kOpInsert = 0x01;
constexpr std::uint8_t kOpAdd = 0x02;

// Largest encoding of one op that produces at least one byte of output:
// tag + two 10-byte varints for COPY, or tag + two varints + 1 byte for ADD.
constexpr std::uint64_t kMaxOpOverhead = 22;

enum class OpKind : std::uint8_t { copy, insert, add };

struct Op {
    OpKind kind;
    std::size_t old_offset;  // COPY and ADD only
    std::size_t new_offset;  // position in the new file where the op starts
    std::size_t length;
};

struct Header {
    std::uint8_t version = 0;
    std::uint8_t flags = 0;
    std::uint64_t old_size = 0;
    std::uint64_t new_size = 0;
    std::uint64_t old_hash = 0;
    std::uint64_t new_hash = 0;
    std::uint64_t op_count = 0;
    std::uint64_t body_size = 0;
    std::uint64_t stored_size = 0;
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

// Share of equal bytes from which an INSERT is stored as an ADD against the
// old data instead. Below it, the byte differences compress no better than
// the literal bytes.
constexpr std::size_t kAddMinMatchPercent = 30;

[[nodiscard]] std::size_t count_equal(std::span<const std::byte> a,
                                      std::span<const std::byte> b) noexcept {
    std::size_t equal = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        equal += static_cast<std::size_t>(a[i] == b[i]);
    }
    return equal;
}

// Compiled code changes in a particular way between versions: an edit
// shifts addresses, so many instructions keep their bytes except for a
// pointer or an offset. Chunk matching cannot reuse such regions, but they
// still line up with the old file. For every INSERT, try the old bytes at the
// aligned position (right after the previous COPY, or right before the next
// one). If enough bytes are equal, store the region as ADD: byte-wise
// differences that are mostly zeros and compress very well.
std::vector<Op> delta_code_inserts(std::vector<Op> ops, std::span<const std::byte> old_data,
                                   std::span<const std::byte> new_data) {
    for (std::size_t i = 0; i < ops.size(); ++i) {
        Op& op = ops[i];
        if (op.kind != OpKind::insert) {
            continue;
        }
        const auto literal = new_data.subspan(op.new_offset, op.length);

        std::size_t best_equal = 0;
        std::size_t best_offset = 0;
        auto consider = [&](std::size_t old_offset) {
            if (old_offset > old_data.size() || op.length > old_data.size() - old_offset) {
                return;
            }
            const std::size_t equal = count_equal(literal, old_data.subspan(old_offset, op.length));
            if (equal > best_equal) {
                best_equal = equal;
                best_offset = old_offset;
            }
        };

        if (i > 0 && ops[i - 1].kind != OpKind::insert) {
            consider(ops[i - 1].old_offset + ops[i - 1].length);
        } else if (i == 0) {
            consider(op.new_offset);
        }
        if (i + 1 < ops.size() && ops[i + 1].kind == OpKind::copy &&
            ops[i + 1].old_offset >= op.length) {
            consider(ops[i + 1].old_offset - op.length);
        }

        if (best_equal * 100 >= op.length * kAddMinMatchPercent && best_equal > 0) {
            op.kind = OpKind::add;
            op.old_offset = best_offset;
        }
    }
    return ops;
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
    return delta_code_inserts(builder.ops(), old_data, new_data);
}

// ---------------------------------------------------------------------------
// Compression
// ---------------------------------------------------------------------------

#if PATCHWRIGHT_HAS_ZSTD

std::vector<std::byte> zstd_compress(std::span<const std::byte> data, int level) {
    level = std::clamp(level, ZSTD_minCLevel(), ZSTD_maxCLevel());
    std::vector<std::byte> out(ZSTD_compressBound(data.size()));
    const std::size_t written =
        ZSTD_compress(out.data(), out.size(), data.data(), data.size(), level);
    if (ZSTD_isError(written) != 0U) {
        return {};
    }
    out.resize(written);
    return out;
}

std::expected<std::vector<std::byte>, Error> zstd_decompress(std::span<const std::byte> data,
                                                             std::uint64_t expected_size) {
    const unsigned long long frame_size = ZSTD_getFrameContentSize(data.data(), data.size());
    if (frame_size == ZSTD_CONTENTSIZE_ERROR || frame_size == ZSTD_CONTENTSIZE_UNKNOWN ||
        frame_size != expected_size) {
        return std::unexpected(Error::decompression_failed);
    }
    std::vector<std::byte> out(static_cast<std::size_t>(expected_size));
    const std::size_t written = ZSTD_decompress(out.data(), out.size(), data.data(), data.size());
    if (ZSTD_isError(written) != 0U || written != out.size()) {
        return std::unexpected(Error::decompression_failed);
    }
    return out;
}

#endif

// ---------------------------------------------------------------------------
// Parsing
// ---------------------------------------------------------------------------

std::expected<Header, Error> read_header(detail::ByteReader& reader) {
    auto magic = reader.get_bytes(kMagic.size());
    if (!magic || !std::ranges::equal(*magic, kMagic)) {
        return std::unexpected(Error::bad_magic);
    }

    Header h;
    auto version = reader.get_u8();
    if (!version) {
        return std::unexpected(version.error());
    }
    h.version = *version;
    if (h.version != kVersion1 && h.version != kVersion2) {
        return std::unexpected(Error::unsupported_version);
    }

    if (h.version == kVersion2) {
        auto flags = reader.get_u8();
        if (!flags) {
            return std::unexpected(flags.error());
        }
        if ((*flags & ~kKnownFlags) != 0) {
            return std::unexpected(Error::unsupported_version);
        }
        h.flags = *flags;
    }

    auto read_varint = [&](std::uint64_t& field) -> std::expected<void, Error> {
        auto value = reader.get_varint();
        if (!value) {
            return std::unexpected(value.error());
        }
        field = *value;
        return {};
    };
    auto read_u64 = [&](std::uint64_t& field) -> std::expected<void, Error> {
        auto value = reader.get_u64_le();
        if (!value) {
            return std::unexpected(value.error());
        }
        field = *value;
        return {};
    };

    if (auto r = read_varint(h.old_size); !r)
        return std::unexpected(r.error());
    if (auto r = read_varint(h.new_size); !r)
        return std::unexpected(r.error());
    if (auto r = read_u64(h.old_hash); !r)
        return std::unexpected(r.error());
    if (auto r = read_u64(h.new_hash); !r)
        return std::unexpected(r.error());
    if (auto r = read_varint(h.op_count); !r)
        return std::unexpected(r.error());

    if (h.version == kVersion2) {
        if (auto r = read_varint(h.body_size); !r)
            return std::unexpected(r.error());
        if (auto r = read_varint(h.stored_size); !r)
            return std::unexpected(r.error());
    } else {
        h.body_size = reader.remaining();
        h.stored_size = reader.remaining();
    }
    return h;
}

// A patch with its header parsed and its op stream ready to read.
class ParsedPatch {
public:
    Header header;

    [[nodiscard]] std::span<const std::byte> body() const noexcept {
        return compressed_ ? std::span<const std::byte>(decompressed_) : raw_body_;
    }

    static std::expected<ParsedPatch, Error> parse(std::span<const std::byte> patch) {
        ParsedPatch parsed;
        detail::ByteReader reader(patch);
        auto header = read_header(reader);
        if (!header) {
            return std::unexpected(header.error());
        }
        parsed.header = *header;
        const Header& h = parsed.header;

        auto stored = reader.get_bytes(h.stored_size);
        if (!stored) {
            return std::unexpected(stored.error());
        }
        if (!reader.at_end()) {
            return std::unexpected(Error::trailing_data);
        }
        parsed.raw_body_ = *stored;

        if ((h.flags & kFlagZstd) == 0) {
            if (h.body_size != h.stored_size) {
                return std::unexpected(Error::truncated);
            }
            return parsed;
        }

#if PATCHWRIGHT_HAS_ZSTD
        // Every op produces at least one output byte, which bounds the size
        // of a valid op stream and therefore of the decompression buffer.
        const std::uint64_t limit =
            std::numeric_limits<std::uint64_t>::max() / (kMaxOpOverhead + 1);
        if (h.new_size > limit || h.body_size > h.new_size * (kMaxOpOverhead + 1) ||
            h.body_size > std::numeric_limits<std::size_t>::max()) {
            return std::unexpected(Error::decompression_failed);
        }
        auto body = zstd_decompress(parsed.raw_body_, h.body_size);
        if (!body) {
            return std::unexpected(body.error());
        }
        parsed.decompressed_ = std::move(*body);
        parsed.compressed_ = true;
        return parsed;
#else
        return std::unexpected(Error::compression_unsupported);
#endif
    }

private:
    std::span<const std::byte> raw_body_;
    std::vector<std::byte> decompressed_;
    bool compressed_ = false;
};

struct ParsedCopy {
    std::uint64_t old_offset;
    std::uint64_t length;
};

struct ParsedInsert {
    std::span<const std::byte> bytes;
};

struct ParsedAdd {
    std::uint64_t old_offset;
    std::span<const std::byte> deltas;
};

// Reads every op of the body, checks it against the sizes declared in the
// header, and passes it to `on_copy` / `on_insert`.
template <typename OnCopy, typename OnInsert, typename OnAdd>
std::expected<void, Error> read_ops(std::span<const std::byte> body, const Header& header,
                                    OnCopy&& on_copy, OnInsert&& on_insert, OnAdd&& on_add) {
    detail::ByteReader reader(body);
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
            if (*length == 0) {
                return std::unexpected(Error::invalid_op);
            }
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
            if (*length == 0) {
                return std::unexpected(Error::invalid_op);
            }
            if (*length > header.new_size - produced) {
                return std::unexpected(Error::new_size_mismatch);
            }
            auto bytes = reader.get_bytes(*length);
            if (!bytes)
                return std::unexpected(bytes.error());
            produced += *length;
            on_insert(ParsedInsert{*bytes});
        } else if (*tag == kOpAdd && header.version >= kVersion2) {
            auto offset = reader.get_varint();
            if (!offset)
                return std::unexpected(offset.error());
            auto length = reader.get_varint();
            if (!length)
                return std::unexpected(length.error());
            if (*length == 0) {
                return std::unexpected(Error::invalid_op);
            }
            if (*offset > header.old_size || *length > header.old_size - *offset) {
                return std::unexpected(Error::op_out_of_range);
            }
            if (*length > header.new_size - produced) {
                return std::unexpected(Error::new_size_mismatch);
            }
            auto deltas = reader.get_bytes(*length);
            if (!deltas)
                return std::unexpected(deltas.error());
            produced += *length;
            on_add(ParsedAdd{*offset, *deltas});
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

class VectorSink final : public OutputSink {
public:
    explicit VectorSink(std::vector<std::byte>& out) noexcept : out_(out) {}
    void write(std::span<const std::byte> data) override {
        out_.insert(out_.end(), data.begin(), data.end());
    }

private:
    std::vector<std::byte>& out_;
};

}  // namespace

std::string_view to_string(Error error) noexcept {
    switch (error) {
        case Error::bad_magic:
            return "not a patchwright patch (bad magic)";
        case Error::unsupported_version:
            return "unsupported patch format version or flags";
        case Error::truncated:
            return "patch is truncated";
        case Error::malformed_varint:
            return "patch contains a malformed integer";
        case Error::unknown_op:
            return "patch contains an unknown operation";
        case Error::invalid_op:
            return "patch contains an empty operation";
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
        case Error::compression_unsupported:
            return "patch is zstd-compressed, but this build has no zstd support";
        case Error::decompression_failed:
            return "patch body could not be decompressed";
    }
    return "unknown error";
}

bool has_zstd() noexcept {
    return PATCHWRIGHT_HAS_ZSTD != 0;
}

std::vector<std::byte> make_patch(std::span<const std::byte> old_data,
                                  std::span<const std::byte> new_data, const DiffOptions& options) {
    const auto ops = compute_ops(old_data, new_data, options);

    detail::ByteWriter body_writer;
    for (const Op& op : ops) {
        if (op.kind == OpKind::copy) {
            body_writer.put_u8(kOpCopy);
            body_writer.put_varint(op.old_offset);
            body_writer.put_varint(op.length);
        } else if (op.kind == OpKind::insert) {
            body_writer.put_u8(kOpInsert);
            body_writer.put_varint(op.length);
            body_writer.put_bytes(new_data.subspan(op.new_offset, op.length));
        } else {
            body_writer.put_u8(kOpAdd);
            body_writer.put_varint(op.old_offset);
            body_writer.put_varint(op.length);
            for (std::size_t i = 0; i < op.length; ++i) {
                body_writer.put_u8(static_cast<std::uint8_t>(
                    std::to_integer<unsigned>(new_data[op.new_offset + i]) -
                    std::to_integer<unsigned>(old_data[op.old_offset + i])));
            }
        }
    }
    const auto body = std::move(body_writer).take();

    std::uint8_t flags = 0;
    std::vector<std::byte> compressed;
#if PATCHWRIGHT_HAS_ZSTD
    if (options.compression == Compression::zstd && !body.empty()) {
        compressed = zstd_compress(body, options.zstd_level);
        if (!compressed.empty() && compressed.size() < body.size()) {
            flags |= kFlagZstd;
        }
    }
#endif
    const std::span<const std::byte> stored =
        (flags & kFlagZstd) != 0 ? std::span<const std::byte>(compressed) : body;

    detail::ByteWriter out;
    out.put_bytes(kMagic);
    out.put_u8(kVersion2);
    out.put_u8(flags);
    out.put_varint(old_data.size());
    out.put_varint(new_data.size());
    out.put_u64_le(hash64(old_data));
    out.put_u64_le(hash64(new_data));
    out.put_varint(ops.size());
    out.put_varint(body.size());
    out.put_varint(stored.size());
    out.put_bytes(stored);
    return std::move(out).take();
}

std::expected<void, Error> apply_patch(std::span<const std::byte> old_data,
                                       std::span<const std::byte> patch, OutputSink& out) {
    auto parsed = ParsedPatch::parse(patch);
    if (!parsed) {
        return std::unexpected(parsed.error());
    }
    const Header& header = parsed->header;
    if (header.old_size != old_data.size()) {
        return std::unexpected(Error::old_size_mismatch);
    }
    if (hash64(old_data) != header.old_hash) {
        return std::unexpected(Error::old_hash_mismatch);
    }

    // Validate the whole op stream before writing anything, so a malformed
    // patch never produces partial output.
    if (auto status = read_ops(
            parsed->body(), header, [](const ParsedCopy&) {}, [](const ParsedInsert&) {},
            [](const ParsedAdd&) {});
        !status) {
        return std::unexpected(status.error());
    }

    Hasher64 hasher(header.new_size);
    std::array<std::byte, 64 * 1024> buffer{};
    auto emit = [&](std::span<const std::byte> piece) {
        hasher.update(piece);
        out.write(piece);
    };
    auto status = read_ops(
        parsed->body(), header,
        [&](const ParsedCopy& copy) {
            emit(old_data.subspan(static_cast<std::size_t>(copy.old_offset),
                                  static_cast<std::size_t>(copy.length)));
        },
        [&](const ParsedInsert& insert) { emit(insert.bytes); },
        [&](const ParsedAdd& add) {
            const auto base =
                old_data.subspan(static_cast<std::size_t>(add.old_offset), add.deltas.size());
            for (std::size_t pos = 0; pos < base.size(); pos += buffer.size()) {
                const std::size_t n = std::min(buffer.size(), base.size() - pos);
                for (std::size_t i = 0; i < n; ++i) {
                    buffer[i] =
                        static_cast<std::byte>(std::to_integer<unsigned>(base[pos + i]) +
                                               std::to_integer<unsigned>(add.deltas[pos + i]));
                }
                emit(std::span<const std::byte>(buffer.data(), n));
            }
        });
    if (!status) {
        return std::unexpected(status.error());
    }

    if (hasher.finish() != header.new_hash) {
        return std::unexpected(Error::new_hash_mismatch);
    }
    return {};
}

std::expected<std::vector<std::byte>, Error> apply_patch(std::span<const std::byte> old_data,
                                                         std::span<const std::byte> patch) {
    std::vector<std::byte> out;
    VectorSink sink(out);
    if (auto status = apply_patch(old_data, patch, sink); !status) {
        return std::unexpected(status.error());
    }
    return out;
}

std::expected<PatchInfo, Error> read_patch_info(std::span<const std::byte> patch) {
    auto parsed = ParsedPatch::parse(patch);
    if (!parsed) {
        return std::unexpected(parsed.error());
    }
    const Header& header = parsed->header;

    PatchInfo info;
    info.version = header.version;
    info.compressed = (header.flags & kFlagZstd) != 0;
    info.old_size = header.old_size;
    info.new_size = header.new_size;
    info.old_hash = header.old_hash;
    info.new_hash = header.new_hash;
    info.body_size = header.body_size;
    info.stored_size = header.stored_size;

    auto status = read_ops(
        parsed->body(), header,
        [&](const ParsedCopy& copy) {
            ++info.copy_ops;
            info.copied_bytes += copy.length;
        },
        [&](const ParsedInsert& insert) {
            ++info.insert_ops;
            info.inserted_bytes += insert.bytes.size();
        },
        [&](const ParsedAdd& add) {
            ++info.add_ops;
            info.added_bytes += add.deltas.size();
        });
    if (!status) {
        return std::unexpected(status.error());
    }
    return info;
}

}  // namespace patchwright
