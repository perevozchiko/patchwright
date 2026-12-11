# patchwright

[![CI](https://github.com/perevozchiko/patchwright/actions/workflows/ci.yml/badge.svg)](https://github.com/perevozchiko/patchwright/actions/workflows/ci.yml)
![C++23](https://img.shields.io/badge/C%2B%2B-23-blue)
![License: MIT](https://img.shields.io/badge/license-MIT-green)

**Binary delta patches for game updates, asset packs and firmware.**

When a 2 GB asset pack changes by a few textures, players should not download 2 GB again.
patchwright compares the old and the new version of a file and writes a small patch that
contains only what changed. The client applies the patch to the file it already has and gets
the new version, verified byte for byte.

```
$ patchwright diff assets-v1.pak assets-v2.pak update.pwp
patch: 21.7 KiB (0.17% of new file), built in 39.0 ms

$ patchwright apply assets-v1.pak update.pwp assets-v2.pak
wrote assets-v2.pak (12.4 MiB), verified, in 15.9 ms
```

## Why

Shipping an update to a mobile game or an embedded device has the same shape: the client
already holds almost every byte of the new version. Re-downloading whole asset packs costs
players mobile data and time, costs the publisher CDN traffic, and over a slow radio link
(drones, IoT) turns a seconds-long update into minutes.

Existing tools did not fit an embedded update path. bsdiff builds a suffix array and needs
memory many times the file size, which hurts on multi-gigabyte packs. General-purpose delta
tools are command-line programs first, with large dependencies and no simple, defensive API
for applying a patch that came over the network. patchwright is designed to live inside a
game client or a device updater: one small library with no dependencies, deterministic
output, and an apply step that treats every patch as untrusted input.

## Typical pipeline

1. **Build server:** after building version N, diff every changed asset pack or firmware image
   against version N-1 and upload the patches next to the full files.
2. **Client:** download the patch, apply it to the installed file, check the result against
   the hash stored in the patch, then atomically replace the old file. If anything fails,
   fall back to downloading the full file.
3. **Inspection:** `patchwright info` shows what a patch reuses and what it adds, which helps
   find content changes that blow up update size, such as a re-encoded texture atlas.

## Features

- **Content-defined chunking.** Chunk boundaries come from the data itself (a Gear rolling
  hash with normalized chunking, as in FastCDC), so inserting or deleting bytes only affects
  the chunks around the edit. Moved and reordered blocks are still found.
- **Byte-exact match extension.** Every chunk match is grown backwards and forwards byte by
  byte, so the patch carries only the bytes that really changed, not whole chunks.
- **Safe to apply untrusted patches.** Every field is bounds-checked, the old file and the
  result are verified against 64-bit hashes stored in the patch, and a broken patch never
  produces output. Covered by truncation, corruption and random-mutation tests.
- **Portable format.** Little-endian, varint-encoded, the same on every platform. Documented
  below.
- **Small modern C++23 library.** `std::span`, errors returned as `std::expected` instead of
  exceptions, no dependencies. CMake install target `patchwright::patchwright`.

## Measured

Two tar archives of the libstdc++ headers (12.4 MiB), where the second has a few headers
edited, one file added and one removed:

| Average chunk | Patch size | Share of new file | Diff time | Apply time |
| ---: | ---: | ---: | ---: | ---: |
| 8 KiB (default) | 21.7 KiB | 0.17% | 39 ms | 16 ms |
| 2 KiB | 14.2 KiB | 0.11% | 36 ms | 16 ms |

Release build, GCC 13, one core. Smaller chunks find more matches; larger ones use less memory
for the index.

## Command line

```
patchwright diff  <old> <new> <patch> [--avg-chunk <bytes>]
patchwright apply <old> <patch> <out>
patchwright info  <patch>
```

`info` validates a patch and shows what it does without needing the old file:

```
$ patchwright info update.pwp
format version : 1
old file       : 12.4 MiB (hash f2e74e8b8372a6dc)
new file       : 12.4 MiB (hash b5ed2f7ad72d7023)
copy ops       : 5 (12.4 MiB reused)
insert ops     : 4 (21.6 KiB new data)
patch size     : 21.7 KiB
```

## Library

```cpp
#include <patchwright/patchwright.hpp>

// On the build server:
std::vector<std::byte> patch = patchwright::make_patch(old_pack, new_pack);

// On the device:
auto result = patchwright::apply_patch(installed_pack, patch);
if (!result) {
    log_error("update rejected: {}", patchwright::to_string(result.error()));
    return;
}
save(*result);
```

With CMake:

```cmake
include(FetchContent)
FetchContent_Declare(patchwright
    GIT_REPOSITORY https://github.com/perevozchiko/patchwright.git
    GIT_TAG main)
FetchContent_MakeAvailable(patchwright)

target_link_libraries(my_game PRIVATE patchwright::patchwright)
```

## How it works

1. The old file is split into content-defined chunks, and each chunk is indexed by its hash.
2. The new file is split the same way. Each chunk is looked up in the index and, on a hash
   hit, confirmed with a byte comparison.
3. A confirmed match is extended backwards into the bytes not yet covered and forwards past
   the chunk end, then emitted as `COPY(old_offset, length)`. Adjacent copies are merged.
4. Everything between matches is emitted as `INSERT(bytes)`.

Applying a patch is a single pass over the op stream, so it is fast and needs no index.

### Patch format, version 1

All integers are unsigned LEB128 varints unless noted.

| Field | Encoding | Meaning |
| :--- | :--- | :--- |
| magic | 4 bytes `PWPT` | identifies a patchwright patch |
| version | u8 | `1` |
| old_size | varint | size of the file the patch applies to |
| new_size | varint | size of the result |
| old_hash | u64 LE | `hash64` of the old file |
| new_hash | u64 LE | `hash64` of the result |
| op_count | varint | number of ops that follow |
| ops | | `0x00 old_offset length` = COPY, `0x01 length bytes…` = INSERT |

## Design decisions

- **Content-defined chunks, not fixed blocks.** rsync-style fixed blocks lose alignment after
  the first inserted byte and need a rolling hash at every offset. CDC boundaries move with
  the content, so one pass over each file is enough.
- **Hashes find candidates, bytes decide.** A hash hit is always confirmed with a byte
  comparison, so patch correctness never depends on the hash function.
- **Whole files in memory (v1).** Simple and fast for files up to a few hundred megabytes,
  which covers typical asset packs and firmware images. Streaming is next on the roadmap.
- **No compression inside the format (v1).** Inserted data is stored raw, so the transport
  (HTTP, CDN) or a later zstd stage can compress it. This keeps apply simple and fast.
- **Integrity, not authenticity.** `hash64` detects corruption and wrong base files. It is not
  a cryptographic signature: sign patches in your update pipeline if they cross a network you
  do not trust.

## Building

Requires CMake 3.25+ and a C++23 compiler: GCC 13+, Clang 19+, Apple Clang 16+ or MSVC 19.3x+.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Tests use GoogleTest: an installed one if CMake finds it, otherwise it is downloaded.
`-DPATCHWRIGHT_SANITIZE=ON` builds everything with AddressSanitizer and
UndefinedBehaviorSanitizer. CI runs GCC, Clang, Apple Clang and MSVC, plus a sanitizer job.

## Roadmap

- Streaming and memory-mapped diff and apply for files larger than RAM
- zstd compression of inserted data
- Multi-file manifests: patch a whole build directory, skip unchanged files
- Patch chains (v1 → v2 → v3) and choosing the cheapest path on the client
- Benchmarks against bsdiff, xdelta3 and zstd `--patch-from`
- Python bindings for build pipelines

## License

MIT
