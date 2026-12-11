#!/usr/bin/env bash
# Compares patchwright with bsdiff, xdelta3 and zstd --patch-from.
# Usage: run_benchmarks.sh <patchwright binary> <datasets dir>
# Prints a Markdown table: patch size, diff and apply wall time, peak memory.
# Every tool's output is checked against the new file with cmp.
set -euo pipefail

pw=$(realpath "$1")
datasets=$(realpath "$2")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

measure() {  # prints "seconds peak_kib" for the command
    /usr/bin/time -f "%e %M" -o "$work/time" "$@" >/dev/null 2>&1 || {
        echo "FAILED"
        return
    }
    cat "$work/time"
}

human() { numfmt --to=iec-i --suffix=B --format=%.1f "$1"; }

row() {  # dataset tool diff_cmd... -- apply_cmd...
    local dataset=$1 tool=$2 new=$3
    shift 3
    local diff_cmd=() apply_cmd=()
    while [[ $1 != -- ]]; do diff_cmd+=("$1"); shift; done
    shift
    apply_cmd=("$@")

    rm -f "$work/patch" "$work/out"
    read -r dt dm < <(measure "${diff_cmd[@]}")
    if [[ $dt == FAILED ]]; then
        echo "| $dataset | $tool | failed | | | |"
        return
    fi
    read -r at am < <(measure "${apply_cmd[@]}")
    cmp -s "$work/out" "$new" || { echo "| $dataset | $tool | wrong output | | | |"; return; }
    local size
    size=$(stat -c %s "$work/patch")
    local peak=$(( dm > am ? dm : am ))
    printf '| %s | %s | %s | %s s | %s s | %s |\n' "$dataset" "$tool" "$(human "$size")" \
        "$dt" "$at" "$(human $((peak * 1024)))"
}

echo "| Dataset | Tool | Patch | Diff | Apply | Peak memory |"
echo "| :--- | :--- | ---: | ---: | ---: | ---: |"
for dir in "$datasets"/*/; do
    name=$(basename "$dir")
    old=$(ls "$dir"/v1.*)
    new=$(ls "$dir"/v2.*)
    old_size=$(stat -c %s "$old")
    window=$(( old_size > 64*1024*1024 ? old_size : 64*1024*1024 ))

    echo "| $name | new file | $(human "$(stat -c %s "$new")") | | | |"
    row "$name" "patchwright" "$new" "$pw" diff "$old" "$new" "$work/patch" -- \
        "$pw" apply "$old" "$work/patch" "$work/out"
    row "$name" "bsdiff 4.3" "$new" bsdiff "$old" "$new" "$work/patch" -- \
        bspatch "$old" "$work/out" "$work/patch"
    row "$name" "xdelta3 -9" "$new" xdelta3 -e -9 -f -B "$window" -s "$old" "$new" "$work/patch" -- \
        xdelta3 -d -f -B "$window" -s "$old" "$work/patch" "$work/out"
    row "$name" "zstd -19 --patch-from" "$new" zstd -q -f -19 --long=31 --patch-from="$old" "$new" -o "$work/patch" -- \
        zstd -q -f -d --long=31 --patch-from="$old" "$work/patch" -o "$work/out"
done
