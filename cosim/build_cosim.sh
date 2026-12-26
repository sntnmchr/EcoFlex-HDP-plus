#!/bin/bash
# Build a program that uses the library (lib/) together with the RTL model of the HPU (src/),
# so that the program runs on a PC without the board. Needs Verilator and gcc.
#
# usage: build_cosim.sh <vector bits> <IAW> <CW> <program to write> <main .c> [more .c]
#   vector bits  powers of two from 32 to 1024 with lib/ (board snapshots may be narrower)
#   IAW          address bits of the item memory (10: 1024 entries, 9: 512 entries)
#   CW           width of the bound counters (for example 16 or 26)
# example (self test of RTL v0.5, 1024 bits, 1024 entries, 16-bit counters):
#   bash cosim/build_cosim.sh 1024 10 16 /tmp/selftest eval/board/ecoflex_v05c_board/hpu_selftest_v05.c
#   /tmp/selftest 1024 16 64
# The library is taken from lib/ (set LIB to use another copy). XFLAGS is added to the gcc flags.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(dirname "$HERE")
R=$REPO/src
L=${LIB:-$REPO/lib}
DIMV=$1; IAWV=$2; CWV=$3; OUT=$4; shift 4
O=$(mktemp -d "${TMPDIR:-/tmp}/ecoflex_cosim.XXXXXX")
OBJS=""
for c in "$L/hdc_processor.c" "$@"; do
	c=$(cd "$(dirname "$c")" && pwd)/$(basename "$c")
	gcc -c -O2 -Wall -Wextra ${XFLAGS:-} -DHDC_SIM -DHDC_DIM="$DIMV" -I"$L" -I"$(dirname "$c")" -o "$O/$(basename "$c" .c).o" "$c"
	OBJS="$OBJS $O/$(basename "$c" .c).o"
done
SRC="$R/top.v $R/main/get_enable.sv $R/main/stream_ctrl.sv $R/main/buffer_ctrl.sv $R/main/core.sv $R/main/central_core.sv $R/main/seq.sv $R/kit/counter.sv $R/kit/selector.sv $R/kit/agu.sv $R/kit/permute.sv"
verilator --cc --exe -O3 --x-assign fast --x-initial fast -Wno-fatal -Wno-WIDTH -Wno-lint \
	-GDIM="$((DIMV - 1))" -GIAW="$IAWV" -GCW="$CWV" --top-module top \
	-CFLAGS "-O2 -DHDC_DIM=$DIMV -I$L" --Mdir "$O/v" $SRC "$HERE/hdc_sim.cpp" $OBJS
make -s -C "$O/v" -f Vtop.mk -j2 OPT_FAST="-O1"
cp "$O/v/Vtop" "$OUT"
echo "wrote $OUT (build folder: $O)"
