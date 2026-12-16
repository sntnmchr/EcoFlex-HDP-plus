#!/bin/bash
# EcoFlex-HDP RTL v0.5 on PYNQ-Z1 with vectors of 256, 512 and 1024 bits: self-tests and
# the time per sample of encoding, training and inference (hdc_bench).
#
# Usage (on the board, as root):
#   cd /home/xilinx/jupyter_notebooks/ecoflex_v05b_board
#   bash run_v05b.sh
#
# This folder holds the files of the package and the bitstreams made by Vivado, each
# with its .hwh file. The name of a bitstream gives the vector size (_d512, _d256;
# 1024 bits when the name has no such part), the counter width and the item memory
# entries, for example ecoflex_v05_d512_cw16_m1024.bit. All bitstreams found are run
# one after another, the largest vectors first. The programs are compiled for the
# vector size of each bitstream (-DHDC_DIM). If the folder ecoflex_v05_board of the
# earlier package is next to this folder, its bitstream ecoflex_v05_cw16_m1024.bit
# (1024 bits) is run as well.
# Data files named data_*.bin in this folder are used; without them, synthetic data
# of the same shapes.
# Results go to v05b_results.tgz in this folder.

set -u
REPS=${REPS:-5}
HERE=$(cd "$(dirname "$0")" && pwd)
UP=$(dirname "$HERE")
KO=${KO:-$(ls "$UP"/udmabuf-master/u-dma-buf.ko "$HERE"/u-dma-buf.ko 2>/dev/null | head -1)}
BASEFLAGS=${FLAGS:--DHDC_DEVMEM}
OUT=$HERE/v05b_out
CSV=$OUT/v05b_bench.csv
LOG=$OUT/v05b_log.txt
SUM=$OUT/v05b_summary.txt
STUB=0; [[ "$BASEFLAGS" == *HDC_STUB* ]] && STUB=1
SYS=/sys/class/u-dma-buf

for f in hdc_processor.c hdc_processor.h hdc_seq.h hdc_seq_progs.h hdc_v05.h hdc_bench.c hpu_selftest.c hpu_selftest_seq.c hpu_selftest_v05.c; do
	[ -f "$HERE/$f" ] || { echo "ERROR: $f is missing in $HERE"; exit 1; }
done
rm -rf "$OUT"; mkdir -p "$OUT"
exec > >(tee "$LOG") 2>&1

finish() {
	echo "== summary"
	cat "$SUM" 2>/dev/null
	rm -f "$OUT/bench_tmp.txt"
	(cd "$OUT" && tar czf "$HERE/v05b_results.tgz" --exclude='bin_*' .)
	echo "== done: $HERE/v05b_results.tgz"
}

dim_of() { local d; d=$(echo "$1" | sed -n 's/.*_d\([0-9][0-9]*\).*/\1/p'); echo "${d:-1024}"; }

echo "== environment"
date; uname -rm; gcc --version | head -1
echo "bench repetitions: $REPS"
NEON=""; [ "$(uname -m)" = armv7l ] && NEON="-mfpu=neon"

if [ $STUB = 1 ]; then
	BITS=${STUBNAMES:-none_cw16_m1024 none_d512_cw16_m1024 none_d256_cw16_m1024}
else
	LIST=$(ls "$HERE"/*.bit 2>/dev/null)
	# the 1024-bit bitstream of the earlier package (folder ecoflex_v05_board next to this
	# folder) is run too, as the reference of this session, unless it is in this folder
	REFBIT=${REFBIT:-$UP/ecoflex_v05_board/ecoflex_v05_cw16_m1024.bit}
	if [ -f "$REFBIT" ] && [ ! -f "$HERE/$(basename "$REFBIT")" ]; then LIST="$LIST $REFBIT"; fi
	BITS=$(for b in $LIST; do echo "$(dim_of "$(basename "$b" .bit)") $b"; done | sort -k1,1nr -k2 | cut -d' ' -f2-)
	if [ -z "$BITS" ]; then echo "ERROR: no bitstream (*.bit) in $HERE"; exit 1; fi
	if [ ! -e /dev/udmabuf0 ]; then
		echo "== loading u-dma-buf"
		[ -n "$KO" ] || { echo "ERROR: u-dma-buf.ko not found"; exit 1; }
		insmod "$KO" udmabuf0=67108864 udmabuf1=524288 || { echo "ERROR: insmod failed"; dmesg | tail -5; exit 1; }
	fi
	echo 6 > $SYS/udmabuf0/sync_mode
	echo 6 > $SYS/udmabuf1/sync_mode
	echo "sync_mode: $(cat $SYS/udmabuf0/sync_mode) $(cat $SYS/udmabuf1/sync_mode)"
	grep Cma /proc/meminfo
fi
echo "bitstreams:"; for b in $BITS; do echo "  $(basename "$b")"; done

echo "tag,task,items,cw,F,T,L,C,train,test,batch,chunk,quantity,median,minimum" > "$CSV"
: > "$SUM"

for BIT in $BITS; do
	NAME=$(basename "$BIT" .bit)
	DIMV=$(dim_of "$NAME")
	CW=$(echo "$NAME" | sed -n 's/.*cw\([0-9][0-9]*\).*/\1/p'); CW=${CW:-26}
	ITEMS=$(echo "$NAME" | sed -n 's/.*_m\([0-9][0-9]*\).*/\1/p'); ITEMS=${ITEMS:-512}
	BIN=$OUT/bin_$NAME; mkdir -p "$BIN"
	echo
	echo "######## $NAME: $DIMV bits, counter width $CW, item memory $ITEMS entries"
	if [ "$DIMV" != 256 ] && [ "$DIMV" != 512 ] && [ "$DIMV" != 1024 ]; then
		echo "ERROR: the vector size $DIMV in the name is not 256, 512 or 1024"; echo "$NAME: not run (vector size $DIMV)" >> "$SUM"; continue
	fi
	RMAX=$((524288 * 8 / DIMV)) # results that fit into the receive buffer
	FLAGS="$BASEFLAGS -DHDC_DIM=$DIMV"
	if [ $STUB = 0 ]; then
		if [ ! -f "${BIT%.bit}.hwh" ]; then echo "ERROR: ${BIT%.bit}.hwh not found"; echo "$NAME: no .hwh file" >> "$SUM"; continue; fi
		echo "== loading bitstream ($(md5sum < "$BIT" | cut -c1-12))"
		ADDR=$(cd "$(dirname "$BIT")" && python3 -c "
from pynq import Overlay, Clocks
ol = Overlay('$(basename "$BIT")')
print('fclk0 =', Clocks.fclk0_mhz)
d = ol.ip_dict
for k in d:
    if 'phys_addr' in d[k]:
        print('ip', k, hex(d[k]['phys_addr']))
dma = [d[k]['phys_addr'] for k in d if 'dma' in k.lower() and 'phys_addr' in d[k]]
top = [d[k]['phys_addr'] for k in d if 'hpu' in k.lower() and 'phys_addr' in d[k]]
if dma and top:
    print('ADDRFLAGS -DHDC_DMA_ADDR=%s -DHDC_TOP_ADDR=%s' % (hex(dma[0]), hex(top[0])))
") || { echo "ERROR: bitstream load failed"; echo "$ADDR"; echo "$NAME: bitstream load failed" >> "$SUM"; continue; }
		echo "$ADDR"
		AF=$(echo "$ADDR" | sed -n 's/^ADDRFLAGS //p')
		if [ -n "$AF" ]; then FLAGS="$FLAGS $AF"; else echo "note: register addresses not found in the hardware description; using the defaults"; fi
	fi
	echo "flags: $FLAGS $NEON"

	echo "== build"
	OKB=1
	cc() { # output, extra flags, sources...
		local o=$1 x=$2; shift 2
		(cd "$HERE" && gcc -O2 $FLAGS $x -o "$BIN/$o" hdc_processor.c "$@" -lm) || { echo "ERROR: build of $o failed"; OKB=0; }
	}
	cc selftest_v05 "" hpu_selftest_v05.c
	cc hdc_bench "$NEON" hdc_bench.c
	if [ "$DIMV" = 1024 ]; then # the two older self-tests are written for 1024 bits
		cc selftest_legacy "" hpu_selftest.c
		cc selftest_seq "" hpu_selftest_seq.c
	fi
	if [ $OKB = 0 ]; then echo "$NAME: build failed" >> "$SUM"; continue; fi

	# ---- self-tests ----
	ST="skipped"
	if [ $STUB = 0 ]; then
		S1=0; S2=0
		if [ "$DIMV" = 1024 ]; then
			echo "== self-test, original instruction stream"
			timeout 120 "$BIN/selftest_legacy"; S1=$?
			echo "== self-test, sequencer"
			timeout 120 "$BIN/selftest_seq"; S2=$?
		fi
		echo "== self-test, v0.5 (result stream, keep bit, counter width)"
		timeout 300 "$BIN/selftest_v05" "$ITEMS" "$CW"; S3=$?
		echo "exit codes: $S1 $S2 $S3"
		if [ "$DIMV" = 1024 ]; then
			ST="legacy $([ $S1 = 0 ] && echo pass || echo FAIL), sequencer $([ $S2 = 0 ] && echo pass || echo FAIL), v0.5 $([ $S3 = 0 ] && echo pass || echo FAIL)"
		else
			ST="v0.5 $([ $S3 = 0 ] && echo pass || echo FAIL)"
		fi
		if [ $S1 != 0 ] || [ $S2 != 0 ] || [ $S3 != 0 ]; then
			echo "ERROR: a self-test failed; nothing else is run with this bitstream"
			echo "$NAME: self-tests: $ST" >> "$SUM"; continue
		fi
	fi
	echo "$NAME: self-tests: $ST" >> "$SUM"

	# ---- time per sample ----
	bench() { # tag, arguments of hdc_bench...
		local tag=$1; shift
		HDC_BENCH_TAG="$NAME/$tag" timeout 1800 "$BIN/hdc_bench" -i "$ITEMS" -w "$CW" -r "$REPS" "$@" > "$OUT/bench_tmp.txt" 2>&1; local rc=$?
		grep -av '^\[csv\]' "$OUT/bench_tmp.txt"
		grep -a '^\[csv\]' "$OUT/bench_tmp.txt" | sed 's/^\[csv\] //' >> "$CSV"
		local res; res=$(grep -a '^RESULT' "$OUT/bench_tmp.txt" | sed 's/^RESULT //')
		[ -n "$res" ] || res="no result (exit code $rc) $(grep -a -m1 '^ERROR' "$OUT/bench_tmp.txt")"
		local med; med=$(grep -a -A3 '^median of' "$OUT/bench_tmp.txt" | sed -n 's/^  \(encoding\|training\|inference\) *\([0-9.]*\) .*/\1 \2/p' | tr '\n' ' ')
		echo "$NAME: bench [$tag] $res; us/sample: $med" >> "$SUM"
	}
	# what is measured: the data files that fit into the item memory, or synthetic data
	WHAT=()
	for f in $(ls "$HERE"/data_*.bin 2>/dev/null); do # features + levels must fit into the item memory
		nf=$(od -An -tu4 -j8 -N4 "$f" | tr -d ' '); nl=$(od -An -tu4 -j16 -N4 "$f" | tr -d ' ')
		if [ $((nf + nl)) -le "$ITEMS" ]; then WHAT+=("-d $f"); else echo "$(basename "$f"): not run with this bitstream ($nf features + $nl levels do not fit into $ITEMS entries)"; fi
	done
	if [ ${#WHAT[@]} = 0 ]; then
		WHAT=("-s cardio" "-s emg"); [ "$ITEMS" -ge 1024 ] && WHAT+=("-s ucihar")
	fi
	echo "== time per sample (1): DMA reset before every transfer, receive buffer write combine (as in v0.4)"
	for w in "${WHAT[@]}"; do bench "1 as v0.4" $w; done
	if [ $STUB = 0 ]; then
		echo "== time per sample (2): receive buffer with the CPU cache on"
		echo 4 > $SYS/udmabuf1/sync_mode
		echo "sync_mode of the receive buffer: $(cat $SYS/udmabuf1/sync_mode)"
		export HDC_DST_SYNC=1
		for w in "${WHAT[@]}"; do bench "2 cache" -q $w; done
		echo "== time per sample (3): receive buffer with the CPU cache on, DMA reset only once"
		export HDC_FAST_DMA=1
		for w in "${WHAT[@]}"; do bench "3 cache and one reset" $w; done
		unset HDC_FAST_DMA
		if [ "$RMAX" -gt 4096 ]; then
			echo "== time per sample (4): as (2), with up to $RMAX samples per transfer (the whole receive buffer)"
			for w in "${WHAT[@]}"; do bench "4 cache and largest batch" -q -B "$RMAX" $w; done
		fi
		unset HDC_DST_SYNC
		echo 6 > $SYS/udmabuf1/sync_mode
	elif [ "$RMAX" -gt 4096 ]; then
		for w in "${WHAT[@]}"; do bench "4 cache and largest batch" -q -B "$RMAX" $w; done
	fi
done
finish
