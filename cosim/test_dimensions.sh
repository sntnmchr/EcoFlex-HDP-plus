#!/bin/bash
# Run the v0.5 self-test with the current library, including single-word vectors.
set -eu
cd "$(dirname "$0")/.."
work=$(mktemp -d "${TMPDIR:-/tmp}/ecoflex_dims.XXXXXX")
trap 'rm -rf "$work"' EXIT
export TMPDIR="$work" LIB="$PWD/lib"

# Quoted includes would otherwise select the archived headers next to the test.
cp eval/board/ecoflex_v05c_board/hpu_selftest_v05.c "$work/"
if [ "$#" -eq 0 ]; then
    set -- 32 64 128 256 512 1024
fi
for bits in "$@"; do
    gcc -O2 -Wall -Wextra -DHDC_DIM="$bits" -I"$LIB" cosim/test_levels.c -o "$work/levels"
    "$work/levels"
    bash cosim/build_cosim.sh "$bits" 10 16 "$work/selftest" "$work/hpu_selftest_v05.c"
    "$work/selftest" 1024 16 64
done
