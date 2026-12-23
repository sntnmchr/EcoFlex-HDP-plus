#!/bin/bash
# EcoFlex-HDP RTL v0.5 on PYNQ-Z1: loads for reading the power of the board on a USB power meter.
#
# The script puts the board into one state after another. In each state it waits a few
# seconds, then asks for the reading of the meter. The load keeps running until the
# reading is typed and Enter is pressed. Type the reading as the meter shows it, for example
#   5.08 0.47      (volts and amperes)
#   2.39           (watts)
# An empty line records no reading for that state.
#
# Usage (on the board, as root, in a Jupyter terminal):
#   cd /home/xilinx/jupyter_notebooks/ecoflex_power_board
#   bash run_power.sh
#
# States:
#   bitstream with 26-bit counters (../ecoflex_v05_board/ecoflex_v05_cw26_m1024.bit):
#     idle; then the image, voice and language tasks of the DATE paper, each with the
#     control signals from the CPU and with the sequencer. The task program reads its
#     first data file once and repeats the execution phase for that file (hold mode,
#     hdc_hold.h), so no file is read while the meter is read. Every result is compared
#     with the result of the earlier runs on the board (ref_result_*.bin).
#   bitstreams with 16-bit counters, 1024, 512 and 256 bits
#   (../ecoflex_v05_board/ecoflex_v05_cw16_m1024.bit and ../ecoflex_v05b_board/*.bit):
#     idle; software encoding of UCIHAR on the CPU; learning and inference on the HPU for
#     CARDIO, EMG and UCIHAR (hdc_power, the functions of hdc_bench, receive buffer with
#     the CPU cache on, 4096 samples in one transfer).
# Bitstreams (*.bit with .hwh) in this folder are used too. Nothing outside this folder is changed.
# Results go to power_results.tgz in this folder.
#
# Options (environment): SETTLE=10 seconds before the question; HOLDMAX=600 longest time of
# one state; SKIP_TASKS=1 leaves out the bitstream with 26-bit counters; HOLD=40 is the
# time of a state when the script is not run in a terminal (then no reading is asked).

set -u
SETTLE=${SETTLE:-10}
HOLDMAX=${HOLDMAX:-600}
HOLD=${HOLD:-40}
HERE=$(cd "$(dirname "$0")" && pwd)
UP=$(dirname "$HERE")
REPO=${REPO:-$(ls -d "$UP"/EcoFlex-HDP* "$HERE"/EcoFlex-HDP* 2>/dev/null | head -1)}
KO=${KO:-$(ls "$UP"/udmabuf-master/u-dma-buf.ko "$HERE"/u-dma-buf.ko 2>/dev/null | head -1)}
BASEFLAGS=${FLAGS:--DHDC_DEVMEM}
OUT=$HERE/power_out
LOG=$OUT/power_log.txt
TSV=$OUT/power_readings.tsv
STUB=0; [[ "$BASEFLAGS" == *HDC_STUB* ]] && STUB=1
SYS=/sys/class/u-dma-buf
ASK=0; [ -t 0 ] && ASK=1
[ -n "${NOASK:-}" ] && ASK=0

for f in hdc_processor.c hdc_processor.h hdc_seq.h hdc_seq_progs.h hdc_v05.h hdc_hold.h hdc_bench.c hdc_power.c mnist_hdc.c isolet_hdc.c ohashi_ngram.c data_cardio.bin data_emg.bin data_ucihar.bin ref_result_image.bin ref_result_voice.bin ref_result_language.bin; do
	[ -f "$HERE/$f" ] || { echo "ERROR: $f is missing in $HERE"; exit 1; }
done
rm -rf "$OUT"; mkdir -p "$OUT"
exec 3>&1
exec > >(tee "$LOG") 2>&1

dim_of() { local d; d=$(echo "$1" | sed -n 's/.*_d\([0-9][0-9]*\).*/\1/p'); echo "${d:-1024}"; }
dir_of() { case $1 in image) echo Image;; voice) echo Voice;; language) echo Language;; esac; }

echo "== environment"
date; uname -rm; gcc --version | head -1
echo "repo: ${REPO:-not found}"
echo "cpu frequency: $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null || echo "no governor") $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq 2>/dev/null)"
echo "readings are asked: $([ $ASK = 1 ] && echo yes || echo "no (not a terminal): each state lasts $HOLD s")"
NEON=""; [ "$(uname -m)" = armv7l ] && NEON="-mfpu=neon"

if [ $STUB = 1 ]; then
	BITS=${STUBNAMES:-none_cw26_m1024 none_cw16_m1024 none_d512_cw16_m1024 none_d256_cw16_m1024}
else
	LIST=""; SEEN=" "
	for b in "$HERE"/*.bit "$UP"/ecoflex_v05_board/ecoflex_v05_cw26_m1024.bit "$UP"/ecoflex_v05_board/ecoflex_v05_cw16_m1024.bit "$UP"/ecoflex_v05b_board/*.bit; do
		[ -f "$b" ] || continue
		n=$(basename "$b")
		case "$SEEN" in *" $n "*) continue;; esac
		SEEN="$SEEN$n "; LIST="$LIST $b"
	done
	# 26-bit counters first, then 16-bit counters from 1024 bits down
	BITS=$(for b in $LIST; do n=$(basename "$b" .bit); echo "$(echo "$n" | grep -q cw26 && echo 0 || echo 1) $(dim_of "$n") $b"; done | sort -k1,1n -k2,2nr -k3 | cut -d' ' -f3-)
	if [ -z "$BITS" ]; then echo "ERROR: no bitstream found in $HERE, $UP/ecoflex_v05_board or $UP/ecoflex_v05b_board"; exit 1; fi
	if [ ! -e /dev/udmabuf0 ]; then
		echo "== loading u-dma-buf"
		[ -n "$KO" ] || { echo "ERROR: u-dma-buf.ko not found"; exit 1; }
		insmod "$KO" udmabuf0=67108864 udmabuf1=524288 || { echo "ERROR: insmod failed"; dmesg | tail -5; exit 1; }
	fi
	echo 6 > $SYS/udmabuf0/sync_mode
	echo 6 > $SYS/udmabuf1/sync_mode
fi
if [ -n "${SKIP_TASKS:-}" ]; then BITS=$(for b in $BITS; do echo "$b" | grep -v cw26; done); fi
echo "bitstreams:"; for b in $BITS; do echo "  $b"; done

printf 'no\tbitstream\tbits\tcounter\tstate\treading\tseconds_before_reading\tresult\n' > "$TSV"
NO=0
READING=""; WAITED=0

say() { echo "$@"; }
# waits SETTLE seconds, then asks for the reading (or waits HOLD seconds without a terminal)
ask() { # text of the state
	local t0=$SECONDS
	NO=$((NO + 1)); READING=""
	echo
	echo "------------------------------------------------------------------"
	echo " state $NO: $1"
	echo "------------------------------------------------------------------"
	if [ $ASK = 1 ]; then
		local s
		for s in $(seq "$SETTLE" -1 1); do printf '\r   wait %2d s ...' "$s" >&3; sleep 1; done
		printf '\r   reading of the meter for state %d, then Enter: ' "$NO" >&3
		read -r READING
		if [ -z "$READING" ]; then
			printf '   nothing was typed. Type the reading, or press Enter again to leave this state out: ' >&3
			read -r READING
		fi
		echo "reading typed: $READING"
	else
		echo "   read the meter now ($HOLD s)"
		sleep "$HOLD"
	fi
	WAITED=$((SECONDS - t0))
}
record() { # state, result
	printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$NO" "$NAME" "$DIMV" "$CW" "$1" "$READING" "$WAITED" "$2" >> "$TSV"
}

state_idle() {
	ask "$NAME: idle (bitstream loaded, nothing runs)"
	record idle "-"
}

# one load of hdc_power: text, state name, arguments of hdc_power
state_power() {
	local text=$1 st=$2; shift 2
	"$BIN/hdc_power" "$@" > "$OUT/tmp_load.txt" 2>&1 &
	local pid=$!
	sleep 1
	if ! kill -0 $pid 2>/dev/null; then
		echo "ERROR: the load of [$text] ended at once:"; tail -3 "$OUT/tmp_load.txt"
		NO=$((NO + 1)); READING=""; WAITED=0; record "$st" "load failed: $(tail -1 "$OUT/tmp_load.txt")"; return
	fi
	ask "$text"
	local alive=1; kill -0 $pid 2>/dev/null || alive=0
	kill -TERM $pid 2>/dev/null; wait $pid; local rc=$?
	local line; line=$(grep -a '^POWER' "$OUT/tmp_load.txt" | tail -1)
	[ -n "$line" ] || line="no result (exit code $rc) $(grep -a -m1 '^ERROR' "$OUT/tmp_load.txt")"
	[ $alive = 1 ] || line="$line; THE LOAD HAD ENDED BEFORE THE READING"
	[ $rc = 0 ] || line="$line; exit code $rc"
	echo "$line"
	record "$st" "$line"
}

# one task of the DATE paper in hold mode: task, mode (legacy or seq)
state_task() {
	local t=$1 m=$2 text
	[ $m = seq ] && text="sequencer" || text="control signals from the CPU"
	local res=$OUT/hold_${NAME}_${t}_$m.bin
	rm -f "$res" "$OUT/tmp_task.txt"
	(cd "$APP/$(dir_of "$t")" && HDC_RESULT="$res" HDC_HOLD="$HOLDMAX" exec "$BIN/${t}_$m" > "$OUT/tmp_task.txt" 2>&1) &
	local pid=$!
	sleep 1
	if ! kill -0 $pid 2>/dev/null; then
		echo "ERROR: the $t task ($m) ended at once:"; tail -3 "$OUT/tmp_task.txt"
		NO=$((NO + 1)); READING=""; WAITED=0; record "$t $m" "load failed"; return
	fi
	ask "$NAME: $t task, $text"
	local alive=1; kill -0 $pid 2>/dev/null || alive=0
	kill -TERM $pid 2>/dev/null; wait $pid; local rc=$?
	local line; line=$(grep -a '^HOLD' "$OUT/tmp_task.txt" | tail -1)
	[ -n "$line" ] || line="no result (exit code $rc)"
	if [ $STUB = 0 ] || [ -n "${FORCE_CHECK:-}" ]; then
		line="$line; $(python3 - "$res" "$HERE/ref_result_$t.bin" <<'PYEOF'
import sys
try:
    d = open(sys.argv[1], 'rb').read(); r = open(sys.argv[2], 'rb').read()[:128]
    rec = [d[i:i + 128] for i in range(0, len(d) // 128 * 128, 128)]
    print('results=%d distinct=%d different_from_the_earlier_board_result=%d' % (len(rec), len(set(rec)), sum(x != r for x in rec)))
except Exception as e:
    print('results not checked (%s)' % e)
PYEOF
)"
	fi
	[ $alive = 1 ] || line="$line; THE LOAD HAD ENDED BEFORE THE READING"
	[ $rc = 0 ] || line="$line; exit code $rc"
	echo "$line"
	record "$t $m" "$line"
}

APP=${REPO:+$REPO/test/application}

for BIT in $BITS; do
	NAME=$(basename "$BIT" .bit)
	DIMV=$(dim_of "$NAME")
	CW=$(echo "$NAME" | sed -n 's/.*cw\([0-9][0-9]*\).*/\1/p'); CW=${CW:-26}
	ITEMS=$(echo "$NAME" | sed -n 's/.*_m\([0-9][0-9]*\).*/\1/p'); ITEMS=${ITEMS:-512}
	BIN=$OUT/bin_$NAME; mkdir -p "$BIN"
	echo
	echo "######## $NAME: $DIMV bits, counter width $CW, item memory $ITEMS entries"
	FLAGS="$BASEFLAGS -DHDC_DIM=$DIMV"
	if [ $STUB = 0 ]; then
		if [ ! -f "${BIT%.bit}.hwh" ]; then echo "ERROR: ${BIT%.bit}.hwh not found; bitstream skipped"; continue; fi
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
") || { echo "ERROR: bitstream load failed; bitstream skipped"; echo "$ADDR"; continue; }
		echo "$ADDR"
		AF=$(echo "$ADDR" | sed -n 's/^ADDRFLAGS //p')
		if [ -n "$AF" ]; then FLAGS="$FLAGS $AF"; else echo "note: register addresses not found in the hardware description; using the defaults"; fi
		echo 6 > $SYS/udmabuf0/sync_mode
		echo 6 > $SYS/udmabuf1/sync_mode
	fi
	echo "flags: $FLAGS $NEON"

	OKB=1
	cc() { # output, extra flags, sources...
		local o=$1 x=$2; shift 2
		(cd "$HERE" && gcc -O2 $FLAGS $x -o "$BIN/$o" hdc_processor.c "$@" -lm) || { echo "ERROR: build of $o failed"; OKB=0; }
	}

	if [ "$CW" -ge 24 ] && [ "$DIMV" = 1024 ]; then
		# ---- the three tasks of the DATE paper ----
		if [ -z "$APP" ] || [ ! -d "$APP" ]; then echo "the EcoFlex-HDP folder was not found: the tasks are not run"; continue; fi
		echo "== build (about one minute)"
		for m in legacy seq; do
			x="-Wno-format-truncation"; [ $m = seq ] && x="$x -DHDC_SEQ"
			cc image_$m "$x" mnist_hdc.c
			cc voice_$m "$x" isolet_hdc.c
			cc language_$m "$x" ohashi_ngram.c
		done
		if [ $OKB = 0 ]; then continue; fi
		state_idle
		for t in image voice language; do
			for m in legacy seq; do state_task $t $m; done
		done
		continue
	fi

	# ---- learning and inference of the three datasets ----
	echo "== build (about half a minute)"
	cc hdc_power "$NEON" hdc_power.c 2>&1 | grep -v "defined but not used\|^ *[0-9]* |\|^ *|\|In function\|At top level"
	if [ ! -x "$BIN/hdc_power" ]; then echo "ERROR: build of hdc_power failed"; continue; fi
	state_idle
	state_power "$NAME: software encoding of UCIHAR on the CPU (the HPU is not used)" "sw ucihar" sw "$HOLDMAX" "$HERE/data_ucihar.bin" "$ITEMS"
	if [ $STUB = 0 ]; then
		echo 4 > $SYS/udmabuf1/sync_mode
		export HDC_DST_SYNC=1
	fi
	for t in cardio emg ucihar; do
		f=$HERE/data_$t.bin
		nf=$(od -An -tu4 -j8 -N4 "$f" | tr -d ' '); nl=$(od -An -tu4 -j16 -N4 "$f" | tr -d ' ')
		if [ $((nf + nl)) -gt "$ITEMS" ]; then echo "data_$t.bin does not fit into $ITEMS entries: skipped"; continue; fi
		state_power "$NAME: learning and inference of $t on the HPU" "hw $t" hw "$HOLDMAX" "$f" "$ITEMS"
	done
	if [ $STUB = 0 ]; then
		unset HDC_DST_SYNC
		echo 6 > $SYS/udmabuf1/sync_mode
	fi
done

rm -f "$OUT/tmp_load.txt" "$OUT/tmp_task.txt"
echo
echo "== readings"
column -t -s "$(printf '\t')" "$TSV" 2>/dev/null || cat "$TSV"
(cd "$OUT" && tar czf "$HERE/power_results.tgz" --exclude='bin_*' --exclude='hold_*.bin' .)
echo "== done: $HERE/power_results.tgz"
