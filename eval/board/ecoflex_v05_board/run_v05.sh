#!/bin/bash
# EcoFlex-HDP RTL v0.5 on PYNQ-Z1: self-tests, the three tasks of the DATE paper,
# and the time per sample of encoding, training and inference (hdc_bench).
#
# Usage (on the board, as root):
#   cd /home/xilinx/jupyter_notebooks/ecoflex_v05_board
#   bash run_v05.sh          # 3 timed runs of the three tasks, 5 repetitions in hdc_bench
#   bash run_v05.sh 5
#
# This folder holds the files of the package and the bitstreams made by Vivado,
# each with its .hwh file. The name of a bitstream gives the counter width and the
# item memory entries, for example ecoflex_v05_cw16_m1024.bit. All bitstreams
# found are run one after another.
# Data files named data_*.bin in this folder are run in addition to the synthetic data.
# The EcoFlex-HDP folder next to this folder is only read (data files).
# Results go to v05_results.tgz in this folder.

set -u
RUNS=${1:-3}
REPS=${REPS:-5}
HERE=$(cd "$(dirname "$0")" && pwd)
UP=$(dirname "$HERE")
REPO=${REPO:-$(ls -d "$UP"/EcoFlex-HDP* "$HERE"/EcoFlex-HDP* 2>/dev/null | head -1)}
KO=${KO:-$(ls "$UP"/udmabuf-master/u-dma-buf.ko "$HERE"/u-dma-buf.ko 2>/dev/null | head -1)}
BASEFLAGS=${FLAGS:--DHDC_DEVMEM}
OUT=$HERE/v05_out
CSV=$OUT/v05_bench.csv
TCSV=$OUT/v05_tasks.csv
LOG=$OUT/v05_log.txt
SUM=$OUT/v05_summary.txt
STUB=0; [[ "$BASEFLAGS" == *HDC_STUB* ]] && STUB=1
SYS=/sys/class/u-dma-buf

for f in hdc_processor.c hdc_processor.h hdc_seq.h hdc_seq_progs.h hdc_v05.h hdc_bench.c hpu_selftest.c hpu_selftest_seq.c hpu_selftest_v05.c mnist_hdc.c isolet_hdc.c ohashi_ngram.c; do
	[ -f "$HERE/$f" ] || { echo "ERROR: $f is missing in $HERE"; exit 1; }
done
rm -rf "$OUT"; mkdir -p "$OUT"
exec > >(tee "$LOG") 2>&1

finish() {
	echo "== summary"
	cat "$SUM" 2>/dev/null
	rm -f "$OUT/bench_tmp.txt"
	(cd "$OUT" && tar czf "$HERE/v05_results.tgz" --exclude='bin_*' .)
	echo "== done: $HERE/v05_results.tgz"
}

echo "== environment"
date; uname -rm; gcc --version | head -1
echo "repo: ${REPO:-not found}"; echo "task runs: $RUNS, bench repetitions: $REPS"
NEON=""; [ "$(uname -m)" = armv7l ] && NEON="-mfpu=neon"

if [ $STUB = 1 ]; then
	BITS=${STUBNAMES:-none_cw16_m1024}
else
	BITS=$(ls "$HERE"/*cw16_m1024*.bit "$HERE"/*cw26_m1024*.bit "$HERE"/*cw26_m512*.bit 2>/dev/null; ls "$HERE"/*.bit 2>/dev/null | grep -v -e cw16_m1024 -e cw26_m1024 -e cw26_m512)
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
echo "bitstream,task,mode,run,total,load,exec,dma_run,dma_com,build_run,build_com,other,words_run,words_com,xfer_run,xfer_com,seq_xfer,seq_bytes" > "$TCSV"
: > "$SUM"

APP=${REPO:+$REPO/test/application}
dir_of() { case $1 in image) echo Image;; voice) echo Voice;; language) echo Language;; esac; }

for BIT in $BITS; do
	NAME=$(basename "$BIT" .bit)
	CW=$(echo "$NAME" | sed -n 's/.*cw\([0-9][0-9]*\).*/\1/p'); CW=${CW:-26}
	ITEMS=$(echo "$NAME" | sed -n 's/.*_m\([0-9][0-9]*\).*/\1/p'); ITEMS=${ITEMS:-512}
	BIN=$OUT/bin_$NAME; mkdir -p "$BIN"
	FLAGS=$BASEFLAGS
	echo
	echo "######## $NAME: counter width $CW, item memory $ITEMS entries"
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
	cc selftest_legacy "" hpu_selftest.c
	cc selftest_seq "" hpu_selftest_seq.c
	cc selftest_v05 "" hpu_selftest_v05.c
	cc hdc_bench "$NEON" hdc_bench.c
	for m in legacy seq; do
		x=""; [ $m = seq ] && x="-DHDC_SEQ"
		cc image_$m "$x" mnist_hdc.c
		cc voice_$m "$x" isolet_hdc.c
		cc language_$m "$x" ohashi_ngram.c
	done
	if [ $OKB = 0 ]; then echo "$NAME: build failed" >> "$SUM"; continue; fi

	# ---- self-tests ----
	ST="skipped"
	if [ $STUB = 0 ]; then
		echo "== self-test, original instruction stream"
		timeout 120 "$BIN/selftest_legacy"; S1=$?
		echo "== self-test, sequencer"
		timeout 120 "$BIN/selftest_seq"; S2=$?
		echo "== self-test, v0.5 (result stream, keep bit, counter width)"
		timeout 300 "$BIN/selftest_v05" "$ITEMS" "$CW"; S3=$?
		echo "exit codes: $S1 $S2 $S3"
		ST="legacy $([ $S1 = 0 ] && echo pass || echo FAIL), sequencer $([ $S2 = 0 ] && echo pass || echo FAIL), v0.5 $([ $S3 = 0 ] && echo pass || echo FAIL)"
		if [ $S1 != 0 ] || [ $S2 != 0 ] || [ $S3 != 0 ]; then
			echo "ERROR: a self-test failed; nothing else is run with this bitstream"
			echo "$NAME: self-tests: $ST" >> "$SUM"; continue
		fi
	fi
	echo "$NAME: self-tests: $ST" >> "$SUM"

	# ---- the three tasks of the DATE paper (they need counters of 24 bits) ----
	if [ "$CW" -ge 24 ] && [ -n "$APP" ] && [ -d "$APP" ]; then
		run_app() { (cd "$APP/$(dir_of "$1")" && timeout 600 "$BIN/$1_$2" 2>&1); }
		echo "== three tasks: results of the two modes and of the earlier bitstreams"
		SAME=1
		for t in image voice language; do
			for m in legacy seq; do
				rm -f "$OUT/result_${NAME}_${t}_$m.bin"
				HDC_RESULT="$OUT/result_${NAME}_${t}_$m.bin" run_app $t $m > "$OUT/verify_${NAME}_${t}_$m.txt"
				[ $? = 0 ] || { echo "ERROR: $t ($m) ended with an error:"; tail -3 "$OUT/verify_${NAME}_${t}_$m.txt"; }
			done
			a="$OUT/result_${NAME}_${t}_legacy.bin"; b="$OUT/result_${NAME}_${t}_seq.bin"
			if [ $STUB = 1 ]; then echo "$t: skipped (no hardware)"; continue; fi
			if [ -s "$a" ] && cmp -s "$a" "$b"; then r1="IDENTICAL"; else r1="DIFFERENT"; SAME=0; fi
			if [ -f "$HERE/ref_result_$t.bin" ]; then
				if cmp -s "$HERE/ref_result_$t.bin" "$a"; then r2="IDENTICAL"; else r2="DIFFERENT"; SAME=0; fi
			else r2="no reference file"; fi
			echo "$t: legacy and sequencer $r1, earlier bitstream $r2 ($(($(stat -c %s "$a" 2>/dev/null || echo 0) / 128)) results)"
		done
		if [ $STUB = 0 ]; then echo "$NAME: three tasks: $([ $SAME = 1 ] && echo "results identical" || echo "results DIFFERENT")" >> "$SUM"; fi
		if [ $SAME = 1 ]; then
			echo "== three tasks: timing ($RUNS runs, the two modes alternate)"
			for t in image voice language; do
				for r in $(seq 1 "$RUNS"); do
					for m in legacy seq; do
						line=$(run_app $t $m | grep -a '^\[csv\]' | sed 's/^\[csv\] //')
						if [ -z "$line" ]; then echo "ERROR: no result from $t $m run $r"; continue; fi
						echo "$NAME,$t,$m,$r,$line" >> "$TCSV"
						echo "$t $m run $r: $line"
					done
				done
			done
		fi
	else
		echo "== three tasks: not run (counter width $CW is below 24, or the EcoFlex-HDP folder was not found)"
	fi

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
	SHAPES="cardio emg"; [ "$ITEMS" -ge 1024 ] && SHAPES="$SHAPES ucihar"
	DATA=""
	for f in $(ls "$HERE"/data_*.bin 2>/dev/null); do # features + levels must fit into the item memory
		nf=$(od -An -tu4 -j8 -N4 "$f" | tr -d ' '); nl=$(od -An -tu4 -j16 -N4 "$f" | tr -d ' ')
		if [ $((nf + nl)) -le "$ITEMS" ]; then DATA="$DATA $f"; else echo "$(basename "$f"): not run with this bitstream ($nf features + $nl levels do not fit into $ITEMS entries)"; fi
	done
	echo "== time per sample (1): DMA reset before every transfer, receive buffer write combine (as in v0.4)"
	for s in $SHAPES; do bench "1 as v0.4" -s $s; done
	for f in $DATA; do bench "1 as v0.4" -d "$f"; done
	if [ $STUB = 0 ]; then
		echo "== time per sample (2): receive buffer with the CPU cache on"
		echo 4 > $SYS/udmabuf1/sync_mode
		echo "sync_mode of the receive buffer: $(cat $SYS/udmabuf1/sync_mode)"
		export HDC_DST_SYNC=1
		if [ -n "$DATA" ]; then for f in $DATA; do bench "2 cache" -q -d "$f"; done; else for s in $SHAPES; do bench "2 cache" -q -s $s; done; fi
		echo "== time per sample (3): receive buffer with the CPU cache on, DMA reset only once"
		export HDC_FAST_DMA=1
		if [ -n "$DATA" ]; then for f in $DATA; do bench "3 cache, one reset" -d "$f"; done; else for s in $SHAPES; do bench "3 cache, one reset" -s $s; done; fi
		unset HDC_DST_SYNC HDC_FAST_DMA
		echo 6 > $SYS/udmabuf1/sync_mode
	fi
done

# ---- three tasks: median of runs 2..N ----
if [ "$(wc -l < "$TCSV")" -gt 1 ]; then
	echo
	echo "== three tasks: median of runs 2..$RUNS (seconds)"
	awk -F, 'NR>1 && $4>1 { k=$1 SUBSEP $2 SUBSEP $3; n[k]++; v[k,n[k]]=$7; names[$1]=1 }
	function med(k,   i,j,m,a,tmp) { m=n[k]; for(i=1;i<=m;i++)a[i]=v[k,i];
	  for(i=1;i<=m;i++)for(j=i+1;j<=m;j++)if(a[j]<a[i]){tmp=a[i];a[i]=a[j];a[j]=tmp}
	  return (m%2)?a[(m+1)/2]:(a[m/2]+a[m/2+1])/2 }
	END { split("image voice language",T," ");
	  for (b in names) for(i=1;i<=3;i++){ kl=b SUBSEP T[i] SUBSEP "legacy"; ks=b SUBSEP T[i] SUBSEP "seq"; if(!n[kl]||!n[ks])continue;
	    printf "%s: %-9s exec legacy %.4f, sequencer %.4f, ratio %.2f\n", b, T[i], med(kl), med(ks), med(kl)/med(ks) } }' "$TCSV" | tee -a "$SUM"
fi
finish
