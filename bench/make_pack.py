#!/usr/bin/env python3
"""Generates two versions of a synthetic game asset pack for benchmarks.

The pack is a sequence of "files" (header + payload) of 64 KiB to 4 MiB.
Payloads mix incompressible data (like compressed textures and audio) with
repetitive data (like meshes and configs). Version 2 replaces some files,
adds new ones and removes a few, the way a content update does.

Usage: make_pack.py <out_dir> [size_mib]
"""

import os
import random
import sys


def make_file(rng: random.Random, index: int) -> bytes:
    size = rng.randint(64 * 1024, 4 * 1024 * 1024)
    if rng.random() < 0.7:
        payload = rng.randbytes(size)
    else:
        line = f"vertex {index} {rng.random():.6f} {rng.random():.6f}\n".encode()
        payload = (line * (size // len(line) + 1))[:size]
    header = f"FILE {index:06d} {size}\n".encode()
    return header + payload


def main() -> None:
    out_dir = sys.argv[1]
    size_mib = int(sys.argv[2]) if len(sys.argv) > 2 else 256
    rng = random.Random(2026)
    os.makedirs(out_dir, exist_ok=True)

    files = []
    total = 0
    while total < size_mib * 1024 * 1024:
        data = make_file(rng, len(files))
        files.append(data)
        total += len(data)

    with open(os.path.join(out_dir, "v1.pack"), "wb") as f:
        for data in files:
            f.write(data)

    updated = list(files)
    for _ in range(10):  # replace content of existing files
        i = rng.randrange(len(updated))
        updated[i] = make_file(rng, i)
    for _ in range(2):  # remove files
        del updated[rng.randrange(len(updated))]
    for k in range(3):  # add new files at random places
        updated.insert(rng.randrange(len(updated)), make_file(rng, 100000 + k))

    with open(os.path.join(out_dir, "v2.pack"), "wb") as f:
        for data in updated:
            f.write(data)


if __name__ == "__main__":
    main()
