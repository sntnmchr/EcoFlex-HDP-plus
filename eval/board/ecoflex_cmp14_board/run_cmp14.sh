#!/bin/bash
# EcoFlex-HDP RTL v0.5 on PYNQ-Z1: the encoding of the three datasets with the method of the
# DATE version [14] (the CPU builds the configuration signals, one execution for each sample)
# and with the sequencer (one sample or 4096 samples in one transfer), on the same bitstream.
#
# Usage (on the board, as root, in a Jupyter terminal):
#   cd /home/xilinx/jupyter_notebooks/ecoflex_cmp14_board
#   bash run_cmp14.sh
#
# Nothing has to be typed while it runs (about five minutes). No power meter is needed.
# Bitstream: ../ecoflex_v05_board/ecoflex_v05_cw16_m1024.bit (1024 bits, 16-bit counters,
# 1024 entries), or a *.bit file with its .hwh file in this folder.
# Each dataset is run with two settings of the receive buffer:
#   1  as in the DATE version (CPU cache off)
#   2  CPU cache on (the setting of the times in the article)
# Results go to cmp14_results.tgz in this folder. Nothing outside this folder is changed.

set -u
REPS=${REPS:-5}
HERE=$(cd "$(dirname "$0")" && pwd)
UP=$(dirname "$HERE")
KO=${KO:-$(ls "$UP"/udmabuf-master/u-dma-buf.ko "$HERE"/u-dma-buf.ko 2>/dev/null | head -1)}
BASEFLAGS=${FLAGS:--DHDC_DEVMEM}
OUT=$HERE/cmp14_out
CSV=$OUT/cmp14.csv
LOG=$OUT/cmp14_log.txt
SUM=$OUT/cmp14_summary.txt
STUB=0; [[ "$BASEFLAGS" == *HDC_STUB* ]] && STUB=1
SYS=/sys/class/u-dma-buf
LIMIT=${LIMIT:-0}

for f in hdc_processor.c hdc_processor.h hdc_seq.h hdc_seq_progs.h hdc_v05.h hdc_bench.c hdc_cmp14.c data_cardio.bin data_emg.bin data_ucihar.bin; do
	[ -f "$HERE/$f" ] || { echo "ERROR: $f is missing in $HERE"; exit 1; }
done
rm -rf "$OUT"; mkdir -p "$OUT"
exec > >(tee "$LOG") 2>&1

echo "== environment"
date; uname -rm; gcc --version | head -1
echo "repetitions: $REPS"
NEON=""; [ "$(uname -m)" = armv7l ] && NEON="-mfpu=neon"

if [ $STUB = 1 ]; then
	BIT=none_cw16_m1024
else
	BIT=$(ls "$HERE"/*cw16_m1024*.bit "$UP"/ecoflex_v05_board/ecoflex_v05_cw16_m1024.bit 2>/dev/null | grep -v "_d[0-9]" | head -1)
	if [ -z "$BIT" ]; then echo "ERROR: ecoflex_v05_cw16_m1024.bit was not found in $HERE or $UP/ecoflex_v05_board"; exit 1; fi
	if [ ! -e /dev/udmabuf0 ]; then
		echo "== loading u-dma-buf"
		[ -n "$KO" ] || { echo "ERROR: u-dma-buf.ko not found"; exit 1; }
		insmod "$KO" udmabuf0=67108864 udmabuf1=524288 || { echo "ERROR: insmod failed"; dmesg | tail -5; exit 1; }
	fi
	echo 6 > $SYS/udmabuf0/sync_mode
	echo 6 > $SYS/udmabuf1/sync_mode
fi
NAME=$(basename "$BIT" .bit)
ITEMS=$(echo "$NAME" | sed -n 's/.*_m\([0-9][0-9]*\).*/\1/p'); ITEMS=${ITEMS:-1024}
echo "bitstream: $BIT (item memory $ITEMS entries)"
FLAGS="$BASEFLAGS -DHDC_DIM=1024"
if [ $STUB = 0 ]; then
	[ -f "${BIT%.bit}.hwh" ] || { echo "ERROR: ${BIT%.bit}.hwh not found"; exit 1; }
	echo "== loading bitstream ($(md5sum < "$BIT" | cut -c1-12))"
	ADDR=$(cd "$(dirname "$BIT")" && python3 -c "
from pynq import Overlay, Clocks
ol = Overlay('$(basename "$BIT")')
print('fclk0 =', Clocks.fclk0_mhz)
d = ol.ip_dict
dma = [d[k]['phys_addr'] for k in d if 'dma' in k.lower() and 'phys_addr' in d[k]]
top = [d[k]['phys_addr'] for k in d if 'hpu' in k.lower() and 'phys_addr' in d[k]]
if dma and top:
    print('ADDRFLAGS -DHDC_DMA_ADDR=%s -DHDC_TOP_ADDR=%s' % (hex(dma[0]), hex(top[0])))
") || { echo "ERROR: bitstream load failed"; echo "$ADDR"; exit 1; }
	echo "$ADDR"
	AF=$(echo "$ADDR" | sed -n 's/^ADDRFLAGS //p')
	if [ -n "$AF" ]; then FLAGS="$FLAGS $AF"; else echo "note: register addresses not found in the hardware description; using the defaults"; fi
fi
echo "flags: $FLAGS $NEON"

echo "== build (about half a minute)"
BIN=$OUT/bin; mkdir -p "$BIN"
(cd "$HERE" && gcc -O2 $FLAGS $NEON -o "$BIN/hdc_cmp14" hdc_processor.c hdc_cmp14.c -lm) || { echo "ERROR: build failed"; exit 1; }

echo "setting,dataset,bits,items,samples,quantity,median,minimum" > "$CSV"
: > "$SUM"
run() { # setting number, text
	local st=$1 text=$2 t f rc res
	echo
	echo "######## setting $st: $text"
	for t in cardio emg ucihar; do
		f=$HERE/data_$t.bin
		echo "== $t"
		timeout 3600 "$BIN/hdc_cmp14" "$f" "$ITEMS" "$REPS" "$LIMIT" > "$OUT/tmp.txt" 2>&1; rc=$?
		grep -av '^\[csv\]' "$OUT/tmp.txt"
		grep -a '^\[csv\]' "$OUT/tmp.txt" | sed "s/^\[csv\] /$st,/" >> "$CSV"
		res=$(grep -a '^RESULT' "$OUT/tmp.txt" | sed 's/^RESULT //'); [ -n "$res" ] || res="no result (exit code $rc) $(grep -a -m1 '^ERROR' "$OUT/tmp.txt")"
		echo "setting $st, $t: $res; $(grep -a '^  [ABC] ' "$OUT/tmp.txt" | sed 's/^  \([ABC]\) .*encoding *\([0-9.]*\).*inference *\([0-9.]*\).*/\1 \2 \/ \3/' | tr '\n' ';')" >> "$SUM"
	done
}
run 1 "receive buffer with the CPU cache off (as in the DATE version)"
if [ $STUB = 0 ]; then
	echo 4 > $SYS/udmabuf1/sync_mode
	export HDC_DST_SYNC=1
fi
run 2 "receive buffer with the CPU cache on"
if [ $STUB = 0 ]; then
	unset HDC_DST_SYNC
	echo 6 > $SYS/udmabuf1/sync_mode
fi
rm -f "$OUT/tmp.txt"
echo
echo "== summary (microseconds for each sample: encoding / inference; A = method of the DATE version, B = sequencer with one sample in one transfer, C = sequencer with 4096 samples in one transfer)"
cat "$SUM"
(cd "$OUT" && tar czf "$HERE/cmp14_results.tgz" --exclude='bin' .)
echo "== done: $HERE/cmp14_results.tgz"
