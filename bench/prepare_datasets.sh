#!/usr/bin/env bash
# Builds the benchmark datasets in $1 (default: ./datasets). Each dataset is
# a directory with v1.* and v2.* files.
#   numpy-so    native library from two patch releases (numpy 2.1.0 -> 2.1.1)
#   numpy-tar   uncompressed tar of both whole packages (many files)
#   asset-pack  256 MiB synthetic game asset pack with a content update
set -euo pipefail

out=$(realpath -m "${1:-datasets}")
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

mkdir -p "$out/numpy-so" "$out/numpy-tar"
for v in 2.1.0 2.1.1; do
    pip download --quiet --no-deps --only-binary=:all: --python-version 3.12 \
        --platform manylinux2014_x86_64 "numpy==$v" -d "$work/$v"
    mkdir -p "$work/x$v"
    python3 -m zipfile -e "$work/$v"/numpy-*.whl "$work/x$v"
done
cp "$work"/x2.1.0/numpy/_core/_multiarray_umath.cpython-312-x86_64-linux-gnu.so "$out/numpy-so/v1.so"
cp "$work"/x2.1.1/numpy/_core/_multiarray_umath.cpython-312-x86_64-linux-gnu.so "$out/numpy-so/v2.so"
tar cf "$out/numpy-tar/v1.tar" --sort=name --mtime=@0 -C "$work/x2.1.0" .
tar cf "$out/numpy-tar/v2.tar" --sort=name --mtime=@0 -C "$work/x2.1.1" .

python3 "$here/make_pack.py" "$out/asset-pack" 256
ls -l "$out"/*/
