#!/bin/bash
# EcoFlex-HDP RTL v0.5 on PYNQ-Z1: item memories trained on a PC, run on the board.
# For every bitstream: the v0.5 self-test, then for CARDIO and UCIHAR the benchmark
# (hdc_bench) with the random item memory and with the trained one. Both use the receive
# buffer with the CPU cache on and 4096 samples per transfer (setting 2 of the earlier runs).
#
# Usage (on the board, as root):
#   cd /home/xilinx/jupyter_notebooks/ecoflex_v05c_board
#   bash run_v05c.sh
#
# Bitstreams: the *.bit files of this folder (each with its .hwh file) and, if these
# folders are next to this one, the bitstreams of the two earlier packages:
#   ../ecoflex_v05b_board/*.bit                            512 and 256 bits
#   ../ecoflex_v05_board/ecoflex_v05_cw16_m1024.bit        1024 bits
# so nothing has to be uploaded again. The name of a bitstream gives the vector size
# (_d512, _d256; 1024 bits without such a part), the counter width and the item memory entries.
#
# Trained vectors in this folder, per task and vector size:
#   im_<task>_d<bits>.bin   item memory image (1024 items; feature vectors from item 0, level
#                           vectors in the last 16 items)
#   cv_<task>_d<bits>.bin   class vectors trained together with the item memory
# Results go to v05c_results.tgz in this folder.

set -u
REPS=${REPS:-5}
HERE=$(cd "$(dirname "$0")" && pwd)
UP=$(dirname "$HERE")
KO=${KO:-$(ls "$UP"/udmabuf-master/u-dma-buf.ko "$HERE"/u-dma-buf.ko 2>/dev/null | head -1)}
BASEFLAGS=${FLAGS:--DHDC_DEVMEM}
OUT=$HERE/v05c_out
CSV=$OUT/v05c_bench.csv
LOG=$OUT/v05c_log.txt
SUM=$OUT/v05c_summary.txt
STUB=0; [[ "$BASEFLAGS" == *HDC_STUB* ]] && STUB=1
SYS=/sys/class/u-dma-buf
TASKS=${TASKS:-cardio ucihar}

for f in hdc_processor.c hdc_processor.h hdc_seq.h hdc_seq_progs.h hdc_v05.h hdc_bench.c hpu_selftest_v05.c; do
	[ -f "$HERE/$f" ] || { echo "ERROR: $f is missing in $HERE"; exit 1; }
done
rm -rf "$OUT"; mkdir -p "$OUT"
exec > >(tee "$LOG") 2>&1

finish() {
	echo "== summary"
	cat "$SUM" 2>/dev/null
	rm -f "$OUT/bench_tmp.txt"
	(cd "$OUT" && tar czf "$HERE/v05c_results.tgz" --exclude='bin_*' .)
	echo "== done: $HERE/v05c_results.tgz"
}

dim_of() { local d; d=$(echo "$1" | sed -n 's/.*_d\([0-9][0-9]*\).*/\1/p'); echo "${d:-1024}"; }

echo "== environment"
date; uname -rm; gcc --version | head -1
echo "bench repetitions: $REPS"
NEON=""; [ "$(uname -m)" = armv7l ] && NEON="-mfpu=neon"

if [ $STUB = 1 ]; then
	BITS=${STUBNAMES:-none_cw16_m1024 none_d512_cw16_m1024 none_d256_cw16_m1024}
else
	# this folder first, then the folders of the earlier packages; a name is taken once
	LIST=""; SEEN=" "
	for b in "$HERE"/*.bit "$UP"/ecoflex_v05b_board/*.bit "$UP"/ecoflex_v05_board/ecoflex_v05_cw16_m1024.bit; do
		[ -f "$b" ] || continue
		n=$(basename "$b")
		case "$SEEN" in *" $n "*) continue;; esac
		SEEN="$SEEN$n "; LIST="$LIST $b"
	done
	BITS=$(for b in $LIST; do echo "$(dim_of "$(basename "$b" .bit)") $b"; done | sort -k1,1nr -k2 | cut -d' ' -f2-)
	if [ -z "$BITS" ]; then echo "ERROR: no bitstream (*.bit) in $HERE, $UP/ecoflex_v05b_board or $UP/ecoflex_v05_board"; exit 1; fi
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
echo "bitstreams:"; for b in $BITS; do echo "  $b"; done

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
	if [ $OKB = 0 ]; then echo "$NAME: build failed" >> "$SUM"; continue; fi

	if [ $STUB = 0 ]; then
		echo "== self-test, v0.5 (result stream, keep bit, counter width)"
		timeout 300 "$BIN/selftest_v05" "$ITEMS" "$CW"; S3=$?
		echo "exit code: $S3"
		echo "$NAME: self-test v0.5 $([ $S3 = 0 ] && echo pass || echo FAIL)" >> "$SUM"
		if [ $S3 != 0 ]; then echo "ERROR: the self-test failed; nothing else is run with this bitstream"; continue; fi
	fi

	bench() { # tag, arguments of hdc_bench...
		local tag=$1; shift
		HDC_BENCH_TAG="$NAME/$tag" timeout 1800 "$BIN/hdc_bench" -i "$ITEMS" -w "$CW" -r "$REPS" "$@" > "$OUT/bench_tmp.txt" 2>&1; local rc=$?
		grep -av '^\[csv\]' "$OUT/bench_tmp.txt"
		grep -a '^\[csv\]' "$OUT/bench_tmp.txt" | sed 's/^\[csv\] //' >> "$CSV"
		local res; res=$(grep -a '^RESULT' "$OUT/bench_tmp.txt" | sed 's/^RESULT //')
		[ -n "$res" ] || res="no result (exit code $rc) $(grep -a -m1 '^ERROR' "$OUT/bench_tmp.txt")"
		local med; med=$(grep -a -A3 '^median of' "$OUT/bench_tmp.txt" | sed -n 's/^  \(encoding\|training\|inference\) *\([0-9.]*\) .*/\1 \2/p' | tr '\n' ' ')
		local acc; acc=$(grep -a 'item memory load' "$OUT/bench_tmp.txt" | sed -n 's/.*accuracy \([0-9.]*\) %.*/\1/p')
		local accg; accg=$(grep -a '^accuracy with the given class vectors' "$OUT/bench_tmp.txt" | sed -n 's/.*: \([0-9.]*\) % with the results of the HPU.*/\1/p')
		echo "$NAME: bench [$tag] $res; us/sample: $med; accuracy % with one-pass class vectors ${acc:--}${accg:+, with the trained class vectors $accg}" >> "$SUM"
	}
	if [ $STUB = 0 ]; then
		echo 4 > $SYS/udmabuf1/sync_mode
		echo "sync_mode of the receive buffer: $(cat $SYS/udmabuf1/sync_mode)"
		export HDC_DST_SYNC=1
	fi
	for t in $TASKS; do
		f=$HERE/data_$t.bin
		if [ ! -f "$f" ]; then echo "data_$t.bin: not found, skipped"; continue; fi
		nf=$(od -An -tu4 -j8 -N4 "$f" | tr -d ' '); nl=$(od -An -tu4 -j16 -N4 "$f" | tr -d ' ')
		if [ $((nf + nl)) -gt "$ITEMS" ]; then echo "data_$t.bin: not run with this bitstream ($nf features + $nl levels do not fit into $ITEMS entries)"; continue; fi
		echo "== $t: random item memory"
		bench "2 cache" -q -d "$f"
		im=$HERE/im_${t}_d${DIMV}.bin; cv=$HERE/cv_${t}_d${DIMV}.bin
		if [ -f "$im" ]; then
			echo "== $t: trained item memory ($(basename "$im"))"
			if [ -f "$cv" ]; then bench "5 cache and trained item memory" -q -d "$f" -m "$im" -C "$cv"; else bench "5 cache and trained item memory" -q -d "$f" -m "$im"; fi
		else
			echo "$(basename "$im"): not found, the trained item memory is not run for $t"
		fi
	done
	if [ $STUB = 0 ]; then
		unset HDC_DST_SYNC
		echo 6 > $SYS/udmabuf1/sync_mode
	fi
done
finish
