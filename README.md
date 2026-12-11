# patchwright

[![CI](https://github.com/perevozchiko/patchwright/actions/workflows/ci.yml/badge.svg)](https://github.com/perevozchiko/patchwright/actions/workflows/ci.yml)
![C++23](https://img.shields.io/badge/C%2B%2B-23-blue)
![License: MIT](https://img.shields.io/badge/license-MIT-green)
[![Release](https://img.shields.io/github/v/release/perevozchiko/patchwright)](https://github.com/perevozchiko/patchwright/releases)

**Binary delta patches for game updates, asset packs and firmware.**

When a 2 GB asset pack changes by a few textures, players should not download 2 GB again.
patchwright compares the old and the new version of a file and writes a small patch that
contains only what changed. The client applies the patch to the file it already has and gets
the new version, verified byte for byte.

```
$ patchwright diff assets-v1.pak assets-v2.pak update.pwp
patch: 1.7 KiB (0.01% of new file), built in 45.0 ms

$ patchwright apply assets-v1.pak update.pwp assets-v2.pak
wrote assets-v2.pak (12.4 MiB), verified, in 14.7 ms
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
game client or a device updater: one small library whose only optional dependency is zstd,
deterministic output, and an apply step that treats every patch as untrusted input.

## Typical pipeline

1. **Build server:** after building version N, diff the whole build directory against version
   N-1 (`patchwright diff build-41/ build-42/ 41-to-42.pwp`) and upload one patch next to the
   full build.
2. **Client:** download the patch and apply it to the installed version. The new version is
   built next to the old one and every file is checked against the hash stored in the patch;
   then the client switches to it (A/B slots on a device, a directory swap in a game launcher).
   If anything fails, nothing is left behind and the client falls back to a full download.
3. **Inspection:** `patchwright info` shows what a patch reuses and what it adds, which helps
   find content changes that blow up update size, such as a re-encoded texture atlas.

## Features

- **Whole build directories.** One patch covers a directory tree: changed files are patched,
  unchanged ones cost a few bytes, moved and renamed files are found by content or by
  file name, removed files are dropped. Executable bits are kept.
- **Content-defined chunking.** Chunk boundaries come from the data itself (a Gear rolling
  hash with normalized chunking, as in FastCDC), so inserting or deleting bytes only affects
  the chunks around the edit. Moved and reordered blocks are still found.
- **Byte-exact match extension.** Every chunk match is grown backwards and forwards byte by
  byte, so the patch carries only the bytes that really changed, not whole chunks.
- **Byte differences for shifted code.** When new data lines up with old data but differs in a
  few bytes per block, as in recompiled binaries where addresses moved, it is stored as an
  `ADD` of byte differences instead of raw bytes. The differences are mostly zeros, so they
  compress far better.
- **zstd compression.** The op stream is compressed with zstd when that makes it smaller.
  Patches without compression stay readable, and the library builds without zstd if needed.
- **Files larger than RAM.** The command-line tool memory-maps its inputs and streams the result
  to disk through an `OutputSink`, then renames it into place only after the hash checks pass.
- **Safe to apply untrusted patches.** Every field is bounds-checked, the old file and the
  result are verified against 64-bit hashes stored in the patch, and a broken patch never
  produces output. Covered by truncation, corruption and random-mutation tests.
- **Portable format.** Little-endian, varint-encoded, the same on every platform. Documented
  below.
- **Small modern C++23 library.** `std::span`, errors returned as `std::expected` instead of
  exceptions. CMake install target `patchwright::patchwright`.
- **Prebuilt binaries.** Every release ships the command-line tool for Linux, macOS and
  Windows with zstd linked in statically.

## Measured

Compared with the usual tools on three updates. Patch size is what a client downloads; peak
memory is for building the patch. Every result was applied and checked with `cmp`.

| Update | Tool | Patch | Build patch | Apply | Peak memory |
| :--- | :--- | ---: | ---: | ---: | ---: |
| **Asset pack**, 262 MiB, 10 files replaced, 3 added, 2 removed | patchwright | 14.8 MiB | **4.3 s** | **0.32 s** | **663 MiB** |
| | bsdiff 4.3 | 14.9 MiB | 258 s | 2.82 s | 2.3 GiB |
| | xdelta3 -9 | 14.8 MiB | 8.6 s | 0.45 s | 1.4 GiB |
| | zstd -19 --patch-from | 15.1 MiB | 61.6 s | 0.42 s | 978 MiB |
| **Native library**, numpy 2.1.0 → 2.1.1 `_multiarray_umath.so`, 10.1 MiB | patchwright | 268 KiB | 1.2 s | 0.01 s | 116 MiB |
| | bsdiff 4.3 | **73 KiB** | 4.1 s | 0.08 s | 92 MiB |
| | xdelta3 -9 | 397 KiB | 1.0 s | 0.06 s | 188 MiB |
| | zstd -19 --patch-from | 274 KiB | 4.1 s | 0.02 s | 195 MiB |
| **Package tree**, numpy 2.1.0 → 2.1.1 as a tar, 53 MiB | patchwright | 309 KiB | 1.5 s | 0.06 s | 204 MiB |
| | bsdiff 4.3 | **79 KiB** | 24.5 s | 0.31 s | 479 MiB |
| | xdelta3 -9 | 394 KiB | 1.5 s | 0.12 s | 231 MiB |
| | zstd -19 --patch-from | 281 KiB | 18.6 s | 0.10 s | 328 MiB |

What this means in practice:

- On large asset packs, where most of the data is already compressed, every tool produces the
  same patch size. patchwright builds it 2 to 60 times faster and with the least memory, which
  matters when a build server diffs dozens of packs per release.
- On recompiled native code bsdiff still makes patches about 3.5 times smaller, because it
  aligns code by suffix sorting. It pays for that with much longer build times and memory that
  grows with file size. patchwright is ahead of xdelta3 and close to zstd here.

Datasets and scripts are in [`bench/`](bench): `prepare_datasets.sh` downloads the numpy wheels
and generates the asset pack, `run_benchmarks.sh` runs all tools and prints the table above.
Measured on a 4-core x86-64 Linux machine, release build with GCC 13.

### Directory updates

Two real releases of a Python package with native code, numpy 2.1.0 and 2.1.1 unpacked (819
files, 52.5 MiB):

| | Size | Time |
| :--- | ---: | ---: |
| Full download (wheel) | 15.3 MiB | |
| Directory patch | **324 KiB** | build 1.0 s, apply 0.12 s |

The patch reuses 797 unchanged files, patches 15, finds 5 that moved with the renamed
`dist-info` directory and adds 2. Applying it needs 28 MiB of memory.

## Command line

```
patchwright diff  [--avg-chunk <bytes>] [--level <1-22>] [--no-compress] <old> <new> <patch>
patchwright apply <old> <patch> <out>
patchwright info  <patch>
patchwright --version
```

`<old>` and `<new>` are two files or two directories. For directories, `apply` creates `<out>`
with the whole new tree; it must not exist yet.

```
$ patchwright diff numpy-2.1.0/ numpy-2.1.1/ update.pwp
files: 797 unchanged, 15 patched, 5 moved, 2 added, 0 removed
patch: 323.6 KiB (0.60% of new tree, 52.5 MiB), built in 983.9 ms

$ patchwright apply numpy-2.1.0/ update.pwp numpy-new/
wrote numpy-new/ (819 files, 52.5 MiB), verified, in 124.8 ms
```

`--avg-chunk` sets the average chunk size (default 1024 bytes). Smaller chunks find more
matches, larger ones keep the index smaller on very large files. `--level` is the zstd level
(default 19). Prebuilt binaries are on the [releases page](https://github.com/perevozchiko/patchwright/releases).

`info` validates a patch and shows what it does without needing the old file:

```
$ patchwright info update.pwp
format version : 2
old file       : 12.4 MiB (hash f2e74e8b8372a6dc)
new file       : 12.4 MiB (hash b5ed2f7ad72d7023)
copy ops       : 9 (12.4 MiB reused)
insert ops     : 5 (9.8 KiB new data)
add ops        : 3 (1.1 KiB stored as differences)
op stream      : 11.1 KiB, stored 1.6 KiB (zstd)
patch size     : 1.7 KiB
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

For files that do not fit in memory, pass an `OutputSink` and the result is written as it is
produced. The patch is fully validated before the first byte is written:

```cpp
struct FileSink final : patchwright::OutputSink {
    std::ofstream out;
    void write(std::span<const std::byte> bytes) override {
        out.write(reinterpret_cast<const char*>(bytes.data()), std::ssize(bytes));
    }
};

FileSink sink{std::ofstream("assets.pak.partial", std::ios::binary)};
if (auto ok = patchwright::apply_patch(mapped_old_pack, patch, sink); !ok) { /* ... */ }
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

For a whole tree, `make_directory_patch` writes the patch to any `OutputSink`, and
`apply_directory_patch` builds the new tree:

```cpp
auto stats = patchwright::apply_directory_patch("game/v41", patch, "game/v42");
if (!stats) {
    log_error("update rejected: {}", stats.error().message());  // game/v42 was not created
}
```

## How it works

1. The old file is split into content-defined chunks, and each chunk is indexed by its hash.
2. The new file is split the same way. Each chunk is looked up in the index and, on a hash
   hit, confirmed with a byte comparison.
3. A confirmed match is extended backwards into the bytes not yet covered and forwards past
   the chunk end, then emitted as `COPY(old_offset, length)`. Adjacent copies are merged.
4. Everything between matches would be an `INSERT(bytes)`. Before that, each gap is compared
   with the old bytes at the same position relative to the neighbouring copies. If at least
   30% of the bytes are equal, the gap becomes `ADD(old_offset, differences)`.
5. The op stream is compressed with zstd, and kept raw if compression does not help.

Applying a patch is two passes over the op stream: the first validates every op against the
sizes in the header, the second writes the output and hashes it on the fly. It needs no index
and only a small fixed buffer.

### Patch format, version 2

All integers are unsigned LEB128 varints unless noted. Version 1 patches (no flags, no body
sizes, no `ADD`) are still read.

| Field | Encoding | Meaning |
| :--- | :--- | :--- |
| magic | 4 bytes `PWPT` | identifies a patchwright patch |
| version | u8 | `2` |
| flags | u8 | bit 0: body is zstd-compressed |
| old_size | varint | size of the file the patch applies to |
| new_size | varint | size of the result |
| old_hash | u64 LE | `hash64` of the old file |
| new_hash | u64 LE | `hash64` of the result |
| op_count | varint | number of ops in the body |
| body_size | varint | size of the op stream after decompression |
| stored_size | varint | size of the body as stored |
| body | `stored_size` bytes | the op stream, raw or a zstd frame |

| Op | Encoding | Result |
| :--- | :--- | :--- |
| COPY | `0x00 old_offset length` | `length` bytes of the old file |
| INSERT | `0x01 length bytes…` | the bytes as given |
| ADD | `0x02 old_offset length differences…` | `old[i] + difference[i]` modulo 256 |

### Directory patch format, version 1

```
"PWDR" version=1 | file patches, back to back | file list | trailer
```

The file list comes last, so the file patches can be streamed out while the list is collected,
the same way zip puts its central directory at the end. The 37-byte trailer holds the list's
offset, its size before and after compression, its `hash64`, a flags byte (bit 0: zstd) and
`PWDR` again. The list is a varint file count followed by one entry per file, sorted by path:

| Field | Encoding | Meaning |
| :--- | :--- | :--- |
| path | varint length + UTF-8 | relative, `/`-separated |
| kind | u8 | `0` copy the source, `1` apply a file patch to the source |
| source | u8 | `0` none (new file), `1` same path, `2` the path that follows |
| flags | u8 | bit 0: executable |
| size, hash | varint, u64 LE | size and `hash64` of the resulting file |
| source path | varint length + UTF-8 | only when source is `2` |
| patch size | varint | only for kind `1`; file patches are stored in list order |

Files of the old tree that no entry mentions are not carried over. Every path is checked before
anything is written: no absolute paths, `..`, `.`, empty components, backslashes or colons, no
duplicates, and no file that is also another file's directory. The list hash covers every path,
and each file's own hash covers its contents, so any corruption is caught before the new tree
is used.

## Design decisions

- **Content-defined chunks, not fixed blocks.** rsync-style fixed blocks lose alignment after
  the first inserted byte and need a rolling hash at every offset. CDC boundaries move with
  the content, so one pass over each file is enough.
- **Hashes find candidates, bytes decide.** A hash hit is always confirmed with a byte
  comparison, so patch correctness never depends on the hash function.
- **Memory maps instead of reading files.** The tool maps both inputs and lets the OS page
  them in. Diff memory is the chunk index plus the patch, not the two files.
- **Compress the whole op stream, once.** A single zstd frame over all ops compresses better
  than compressing each insert, and keeps apply to one decompression call. The decompressed
  size is in the header and bounded by the result size, so a hostile patch cannot make apply
  allocate without limit.
- **Small chunks by default.** 1 KiB average chunks find many more matches in binaries than
  the 8 KiB used in v1, for an index that is still a fraction of the file size.
- **A directory patch builds a new tree instead of editing the old one.** Updating in place
  leaves a half-updated install if the process dies or a file is locked. Building next to the
  old version needs disk space for both, but the old version stays usable until the switch,
  which is how A/B firmware slots and most game launchers already work.
- **Each file is patched against one old file.** Patching across files would compress better
  (a single tar diff of the numpy example is 309 KiB instead of 324 KiB), but per-file patches
  keep memory bounded by the largest file and let apply skip unchanged files entirely.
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

Tests use GoogleTest: an installed one if CMake finds it, otherwise it is downloaded. zstd is
found the same way (a CMake package, then pkg-config, then built from source).
`-DPATCHWRIGHT_WITH_ZSTD=OFF` builds without it, `-DPATCHWRIGHT_VENDOR_ZSTD=ON` always builds a
static copy, as the release binaries do.
`-DPATCHWRIGHT_SANITIZE=ON` builds everything with AddressSanitizer and
UndefinedBehaviorSanitizer. CI runs GCC, Clang, Apple Clang and MSVC, plus a sanitizer job.

## Roadmap

- Better alignment for native code, to close the gap to bsdiff on executables
- Patch chains (v1 → v2 → v3) and choosing the cheapest path on the client
- Python bindings for build pipelines

## License

MIT
