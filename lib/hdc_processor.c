// include
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#define HDC_PROCESSOR_IMPL
#include "hdc_processor.h"

// ---- register access (added) ------------------------------------------------
// -DHDC_DEVMEM: map the DMA and HPU registers through /dev/mem at their
// physical addresses instead of /dev/uio0 and /dev/uio1 (no device tree needed).
// The addresses are the ones in the Vivado address map; override with
// -DHDC_DMA_ADDR=... -DHDC_TOP_ADDR=... if the block design changes.
#ifdef HDC_DEVMEM
#ifndef HDC_DMA_ADDR
#define HDC_DMA_ADDR 0x40400000
#endif
#ifndef HDC_TOP_ADDR
#define HDC_TOP_ADDR 0x60000000
#endif
#define HDC_REG_DEV0 "/dev/mem"
#define HDC_REG_DEV1 "/dev/mem"
#define HDC_DMA_OFF HDC_DMA_ADDR
#define HDC_TOP_OFF HDC_TOP_ADDR
#else
#define HDC_REG_DEV0 "/dev/uio0"
#define HDC_REG_DEV1 "/dev/uio1"
#define HDC_DMA_OFF 0
#define HDC_TOP_OFF 0
#endif
// -----------------------------------------------------------------------------

// ---- simulation (added) -----------------------------------------------------
// -DHDC_SIM: the HPU is an RTL simulation model linked into the program
// (hdc_sim.cpp). Registers and DMA transfers go through the sim_* functions.
#ifdef HDC_SIM
extern void sim_init(void);
extern void sim_top_write(unsigned addr, unsigned val);
extern unsigned sim_top_read(unsigned addr);
// send nbytes as 32-bit stream words; with want_result, also receive 32 words into out
extern void sim_stream(const void *buf, unsigned nbytes, int run_mode, int want_result, int *out);
// send nbytes (may be 0) and receive nresults results (32 words each, may be 0); TLAST is checked
extern void sim_stream_n(const void *buf, unsigned nbytes, unsigned nresults, int *out);
#define TOP_WR(i, v) sim_top_write((i) * 4, (unsigned)(v))
#define TOP_RD(i) ((int)sim_top_read((i) * 4))
#else
#define TOP_WR(i, v) (top[(i)] = (v))
#define TOP_RD(i) (top[(i)])
#endif
// -----------------------------------------------------------------------------

// ---- profiling (added) ------------------------------------------------------
// HDC_STUB を定義すると実機なしで命令数だけ数える (DMA/UIO に触らない)
static int prof_mode; // top[0] に書いた値 (1: run, 2: com, 3: com+run)
unsigned long long SEND_NUM_ref(void);
static double prof_t0, prof_dma_run, prof_dma_com;
// build time: from the start of a stream (hdc_init or the end of the previous
// transfer) to the call that sends it. This is the CPU time spent preparing
// the instruction stream, including the application code that walks the data.
static double prof_mark, prof_build_run, prof_build_com;
static unsigned long long prof_words_run, prof_words_com, prof_xfer_run, prof_xfer_com, prof_words_max;
static double prof_now(void);
// Wall-clock replacement for clock() in the applications. They call clock() in
// pairs around file loading only, and loading happens after hdc_init(), i.e.
// inside a stream-build interval. The second call of each pair therefore moves
// the build mark forward so that loading is not counted as stream building.
clock_t hdc_wall_clock(void)
{
	static int calls;
	static double base, region_start;
	const double now = prof_now();
	if (calls == 0) base = now;
	if (calls++ % 2 == 0) region_start = now;
	else if (prof_mark <= region_start) prof_mark += now - region_start;
	return (clock_t)((now - base) * CLOCKS_PER_SEC);
}
static double prof_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}
static void prof_build(double t_entry)
{
	if (prof_mode & 2) prof_build_com += t_entry - prof_mark;
	else prof_build_run += t_entry - prof_mark;
}
static void prof_count(double t)
{
	if (prof_mode & 2) { prof_dma_com += t; prof_words_com += SEND_NUM_ref(); prof_xfer_com++; }
	else { prof_dma_run += t; prof_words_run += SEND_NUM_ref(); prof_xfer_run++; }
	if (SEND_NUM_ref() > prof_words_max) prof_words_max = SEND_NUM_ref();
}
// -----------------------------------------------------------------------------

unsigned long src_phys;
unsigned long dst_phys;

volatile int *top;
volatile int *dma;
uint16_t *src;
int *dst;

// ---- result log (added) -----------------------------------------------------
// If the environment variable HDC_RESULT names a file, the 32 words of every
// result are appended to it. Used to compare the two ways of running a task.
static void result_log(void)
{
	const char *path = getenv("HDC_RESULT");
	if (path == NULL || path[0] == 0) return;
	FILE *f = fopen(path, "ab");
	if (f == NULL) { perror("HDC_RESULT"); return; }
	uint32_t w[HDC_WORDS];
	for (int i = 0; i < HDC_WORDS; i++) w[i] = (uint32_t)dst[i];
	fwrite(w, 4, HDC_WORDS, f);
	fclose(f);
}
// -----------------------------------------------------------------------------

// DMAで送るバイト数
int SEND_NUM = 0;
unsigned long long SEND_NUM_ref(void) { return (unsigned long long)SEND_NUM; }

void hdc_print(void)
{
	printf("SEND_NUM: %d\n", SEND_NUM);
}

// UIO, DMA メモリマップドIO設定
void hdc_setup(void)
{
	prof_t0 = prof_now();
	prof_mark = prof_t0;
#ifdef HDC_STUB
	static volatile int dummy_reg[0x80];
	top = dummy_reg;
	dma = dummy_reg;
	src = (uint16_t *)malloc(0x20000000); // 512MB (実機は64MB。超過は prof_words_max で検出)
	dst = (int *)calloc(HDC_RESULT_BYTES, 1);
	return;
#endif
#ifdef HDC_SIM
	src = (uint16_t *)malloc(0x4000000); // 64MB, as on the board
	dst = (int *)calloc(HDC_RESULT_BYTES, 1);
	sim_init();
	return;
#endif
	int udmabuf0, udmabuf1, uio0, uio1;

	// src_physにアドレス格納
	if ((udmabuf0 = open("/sys/class/u-dma-buf/udmabuf0/phys_addr", O_RDONLY)) != -1)
	{
		char attr[1024];
		ssize_t done = read(udmabuf0, attr, 1024);
		if (done < 0)
		{
			perror("Failed: read /sys/class/u-dma-buf/udmabuf0/phys_addr");
		}
		sscanf(attr, "%lx", &src_phys);
		close(udmabuf0);
	}

	// dst_physにアドレス格納
	if ((udmabuf1 = open("/sys/class/u-dma-buf/udmabuf1/phys_addr", O_RDONLY)) != -1)
	{
		char attr[1024];
		ssize_t done = read(udmabuf1, attr, 1024);
		if (done < 0)
		{
			perror("Failed: read /sys/class/u-dma-buf/udmabuf1/phys_addr");
		}
		sscanf(attr, "%lx", &dst_phys);
		close(udmabuf1);
	}

	// ファイルオープン
	if ((udmabuf0 = open("/dev/udmabuf0", O_RDWR)) < 0)
	{
		perror("Failed: open /dev/udmabuf0");
		return;
	}
	if ((udmabuf1 = open("/dev/udmabuf1", O_RDWR)) < 0)
	{
		perror("Failed: open /dev/udmabuf1");
		return;
	}
	if ((uio0 = open(HDC_REG_DEV0, O_RDWR | O_SYNC)) < 0)
	{
		perror("Falied: open /dev/uio0");
		return;
	}
	if ((uio1 = open(HDC_REG_DEV1, O_RDWR | O_SYNC)) < 0)
	{
		perror("Failed: open /dev/uio1");
		return;
	}

	// mmap
	dma = (int *)mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, uio0, HDC_DMA_OFF);
	if (dma == MAP_FAILED)
	{
		perror("mmap dma");
		close(uio0);
		return;
	}
	top = (int *)mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, uio1, HDC_TOP_OFF);
	if (top == MAP_FAILED)
	{
		perror("mmap top");
		close(uio1);
		return;
	}
	// 64MB
	src = (uint16_t *)mmap(NULL, 0x4000000, PROT_READ | PROT_WRITE, MAP_SHARED, udmabuf0, 0);
	if (src == MAP_FAILED)
	{
		perror("mmap src");
		close(udmabuf0);
		return;
	}
	// 512KB
	dst = (int *)mmap(NULL, HDC_RESULT_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, udmabuf1, 0);
	if (dst == MAP_FAILED)
	{
		perror("mmap dst");
		close(udmabuf1);
		return;
	}
}

// DMAリセット
void hdc_dma_reset(void)
{
#if defined(HDC_STUB) || defined(HDC_SIM)
	return;
#endif
	dma[0xc] = 4;
	dma[0x00] = 4;
	while (dma[0x00] & 0x4)
		;
}

// SEND_NUM初期化 & DMAリセット
void hdc_init(const int N)
{
	prof_mark = prof_now();
	SEND_NUM = N;
	hdc_dma_reset();
}

// HDCプロセッサ起動
void hdc_start(void)
{
	// run <- 1;
	TOP_WR(0x00, 1);
	prof_mode = 1;
}

// DMA送信開始 & 計算開始 & 受信完了
void hdc_compute(void)
{
	double prof_s = prof_now();
	prof_build(prof_s);
#if defined(HDC_SIM)
	sim_stream(src, SEND_NUM * 2, 1, 1, dst);
#elif !defined(HDC_STUB)
	// AXI DMA 送信設定（UIO経由）
	dma[0x00] = 1;
	dma[0x6] = src_phys;
	dma[0xa] = SEND_NUM * 2; // 16ビット命令の数 * 2 = バイト数

	// AXI DMA 受信設定 (UIO経由)
	dma[0xc] = 1;
	dma[0x12] = dst_phys;
	dma[0x16] = HDC_VBYTES; // 1024ビットのとき128バイト

	// 演算終了を待つ
	while ((dma[0xd] & 0x1000) != 0x1000)
		;
#endif
	prof_mark = prof_now();
	prof_count(prof_mark - prof_s);
	result_log();
}

// DMA送信開始 & 計算開始
void hdc_compute_only(void)
{
	double prof_s = prof_now();
	prof_build(prof_s);
#if defined(HDC_SIM)
	sim_stream(src, SEND_NUM * 2, (prof_mode & 2) == 0, 0, NULL);
#elif !defined(HDC_STUB)
	// AXI DMA 送信設定（UIO経由）
	dma[0x00] = 1;
	dma[0x6] = src_phys;
	dma[0xa] = SEND_NUM * 2; // 16ビット命令の数 * 2 = バイト数

	// 送信終了
	while ((dma[0x1] & 0x1000) != 0x1000)
		;
#endif
	prof_mark = prof_now();
	prof_count(prof_mark - prof_s);
}

// SEQ =========================================================================================
// Sequencer (specification v0.3): the CPU writes a short program and sends the
// raw bytes of the data; the HPU builds the instructions itself.

// Data area: 1 MB into the send buffer. The first megabyte stays free for the
// item-memory streams, which are sent between the two passes over the same data.
#define HDC_SEQ_DATA_OFF 0x100000

unsigned char *hdc_seq_data(void)
{
	return (unsigned char *)src + HDC_SEQ_DATA_OFF;
}

unsigned long hdc_seq_data_max(void)
{
	return 0x4000000 - HDC_SEQ_DATA_OFF - 64;
}

static unsigned long long prof_seq_bytes, prof_seq_xfer;

// Write the program and switch the HPU to sequencer mode (run and seq bits).
void hdc_seq_start(const uint32_t *prog, int n)
{
	if (n > 32)
	{
		fprintf(stderr, "hdc_seq_start: program too long (%d words)\n", n);
		exit(2);
	}
#ifndef HDC_STUB
	for (int i = 0; i < n; i++)
	{
		TOP_WR(0x40 + i, (int)prog[i]); // 0x100 + 4 * i
	}
#endif
	TOP_WR(0x00, 5);
	prof_mode = 1;
}

#if !defined(HDC_STUB) && !defined(HDC_SIM)
// Busy-wait with a time limit, so that a fault stops the program with a message.
#define SEQ_WAIT(cond, what)                                                                         \
	do                                                                                               \
	{                                                                                                \
		unsigned spin = 0;                                                                           \
		const double t_wait = prof_now();                                                            \
		while (!(cond))                                                                              \
		{                                                                                            \
			if ((++spin & 0xfffff) == 0 && prof_now() - t_wait > 30.0)                               \
			{                                                                                        \
				fprintf(stderr, "hdc_seq: timeout waiting for %s (status %08x, mm2s %08x, s2mm %08x)\n", \
						what, (unsigned)TOP_RD(0x01), (unsigned)dma[0x1], (unsigned)dma[0xd]);       \
				exit(3);                                                                             \
			}                                                                                        \
		}                                                                                            \
	} while (0)
#endif

static void seq_transfer(unsigned nbytes, int want_result)
{
	double prof_s = prof_now();
	prof_build(prof_s);
	const unsigned len = (nbytes + 3) & ~3u; // whole 32-bit words
	if (len > hdc_seq_data_max())
	{
		fprintf(stderr, "hdc_seq: data too long (%u bytes)\n", nbytes);
		exit(2);
	}
#if defined(HDC_SIM)
	sim_stream(hdc_seq_data(), len, 1, want_result, dst);
	if (!want_result)
	{
		while ((TOP_RD(0x01) & 1) == 0)
			;
	}
#elif !defined(HDC_STUB)
	if (want_result)
	{
		// AXI DMA 受信設定
		dma[0xc] = 1;
		dma[0x12] = dst_phys;
		dma[0x16] = HDC_VBYTES; // 1024ビットのとき128バイト
	}
	// AXI DMA 送信設定
	dma[0x00] = 1;
	dma[0x6] = src_phys + HDC_SEQ_DATA_OFF;
	dma[0xa] = len;
	if (want_result)
	{
		SEQ_WAIT((dma[0xd] & 0x1000) == 0x1000, "the result");
	}
	SEQ_WAIT((dma[0x1] & 0x1000) == 0x1000, "the end of the data transfer");
	// the sequencer still holds up to 64 bytes when the DMA has finished
	SEQ_WAIT((TOP_RD(0x01) & 1) == 1, "the sequencer to stop");
#endif
	prof_mark = prof_now();
	prof_dma_run += prof_mark - prof_s;
	prof_xfer_run++;
	prof_seq_bytes += len;
	prof_seq_xfer++;
	if (want_result) result_log();
}

// Send the data and receive the result (the program ends with LAST).
void hdc_seq_compute(unsigned nbytes)
{
	seq_transfer(nbytes, 1);
}

// Send the data only (the program ends without LAST).
void hdc_seq_compute_only(unsigned nbytes)
{
	seq_transfer(nbytes, 0);
}

// ---- result stream (RTL v0.5) ------------------------------------------------
// Before a transfer. As before, the DMA is reset every time. With HDC_FAST_DMA=1
// (environment) it is reset only the first time; afterwards the two channels are
// idle after the last transfer and only their completion flags are cleared.
static void dma_prepare(void)
{
#if !defined(HDC_STUB) && !defined(HDC_SIM)
	static int fast = -1;
	if (fast < 0)
	{
		const char *e = getenv("HDC_FAST_DMA");
		fast = (e && atoi(e)) ? 1 : 0;
		hdc_dma_reset();
		return;
	}
	if (!fast)
	{
		hdc_dma_reset();
		return;
	}
	dma[0x1] = 0x1000; // MM2S status: clear the completion flag
	dma[0xd] = 0x1000; // S2MM status: clear the completion flag
#endif
}

// HDC_DST_SYNC=1 (environment): the receive buffer is mapped with the CPU cache on
// (u-dma-buf sync_mode 4). Before the CPU reads results first .. first + n - 1 that
// the DMA has written, their cache lines are invalidated. Without the variable
// (receive buffer in write combine mode, as before) this does nothing.
void hdc_results_sync(unsigned first, unsigned n)
{
#if !defined(HDC_STUB) && !defined(HDC_SIM)
	static int fd_off = -2, fd_size = -1, fd_cpu = -1; // fd_off -2: not looked at yet, -1: off
	char buf[24];
	if (fd_off == -2)
	{
		const char *e = getenv("HDC_DST_SYNC");
		fd_off = -1;
		if (e && atoi(e))
		{
			const int fd_dir = open("/sys/class/u-dma-buf/udmabuf1/sync_direction", O_WRONLY);
			if (fd_dir < 0 || write(fd_dir, "2", 1) != 1) // 2: from the device
			{
				perror("/sys/class/u-dma-buf/udmabuf1/sync_direction");
				exit(4);
			}
			close(fd_dir);
			fd_off = open("/sys/class/u-dma-buf/udmabuf1/sync_offset", O_WRONLY);
			fd_size = open("/sys/class/u-dma-buf/udmabuf1/sync_size", O_WRONLY);
			fd_cpu = open("/sys/class/u-dma-buf/udmabuf1/sync_for_cpu", O_WRONLY);
			if (fd_off < 0 || fd_size < 0 || fd_cpu < 0)
			{
				perror("/sys/class/u-dma-buf/udmabuf1/sync_*");
				exit(4);
			}
		}
	}
	if (fd_off < 0 || n == 0)
	{
		return;
	}
	int len = snprintf(buf, sizeof buf, "%u", first * HDC_VBYTES);
	int ok = pwrite(fd_off, buf, (size_t)len, 0) == len;
	len = snprintf(buf, sizeof buf, "%u", n * HDC_VBYTES);
	ok = ok && pwrite(fd_size, buf, (size_t)len, 0) == len;
	ok = ok && pwrite(fd_cpu, "1", 1, 0) == 1;
	if (!ok)
	{
		perror("u-dma-buf sync_for_cpu");
		exit(4);
	}
#else
	(void)first;
	(void)n;
#endif
}

void hdc_ctrl(int value)
{
	TOP_WR(0x00, value);
}

int hdc_ctrl_read(void)
{
	return TOP_RD(0x00);
}

void hdc_prog_word(int index, uint32_t word)
{
#ifndef HDC_STUB
	TOP_WR(0x40 + index, (int)word); // 0x100 + 4 * index
#endif
}

void hdc_prog(const uint32_t *prog, int n)
{
	if (n > 32)
	{
		fprintf(stderr, "hdc_prog: program too long (%d words)\n", n);
		exit(2);
	}
	for (int i = 0; i < n; i++)
	{
		hdc_prog_word(i, prog[i]);
	}
}

// com mode: nbytes from a physical address (board) or a pointer (simulation) into the item memory
static void items_transfer(unsigned phys, const void *ptr, unsigned nbytes, int keep)
{
	dma_prepare();
	TOP_WR(0x00, HDC_CTRL_COM | (keep ? HDC_CTRL_KEEP : 0));
#if defined(HDC_SIM)
	(void)phys;
	sim_stream(ptr, nbytes, 0, 0, NULL);
#elif !defined(HDC_STUB)
	(void)ptr;
	dma[0x00] = 1;
	dma[0x6] = phys;
	dma[0xa] = nbytes;
	SEQ_WAIT((dma[0x1] & 0x1000) == 0x1000, "the end of the item transfer");
#else
	(void)phys;
	(void)ptr;
	(void)nbytes;
#endif
	TOP_WR(0x00, keep ? HDC_CTRL_KEEP : 0);
}

unsigned char *hdc_src_bytes(unsigned off)
{
	return (unsigned char *)src + off;
}

const uint32_t *hdc_results(void)
{
	return (const uint32_t *)dst;
}

void hdc_items_send(unsigned off, unsigned nitems, int keep)
{
	if (off + nitems * HDC_VBYTES > HDC_SEQ_DATA_OFF)
	{
		fprintf(stderr, "hdc_items_send: %u items at offset %u do not fit\n", nitems, off);
		exit(2);
	}
	items_transfer(src_phys + off, (const char *)src + off, nitems * HDC_VBYTES, keep);
}

void hdc_items_load(const uint32_t *words, unsigned nitems)
{
	if (nitems * HDC_VBYTES > HDC_SEQ_DATA_OFF)
	{
		fprintf(stderr, "hdc_items_load: too many items (%u)\n", nitems);
		exit(2);
	}
	memcpy(src, words, nitems * HDC_VBYTES);
	items_transfer(src_phys, src, nitems * HDC_VBYTES, 0);
}

void hdc_items_from_results(unsigned first, unsigned nitems, int keep)
{
	if (first + nitems > HDC_RESULT_MAX)
	{
		fprintf(stderr, "hdc_items_from_results: outside the receive buffer\n");
		exit(2);
	}
	items_transfer(dst_phys + first * HDC_VBYTES, (const char *)dst + first * HDC_VBYTES, nitems * HDC_VBYTES, keep);
}

unsigned hdc_stream_run(unsigned nbytes, unsigned nresults, unsigned at, int keep)
{
	const unsigned len = (nbytes + 3) & ~3u; // whole 32-bit words
	unsigned got = nresults * HDC_VBYTES;
	if (len > hdc_seq_data_max() || at + nresults > HDC_RESULT_MAX)
	{
		fprintf(stderr, "hdc_stream_run: %u bytes, %u results at %u do not fit\n", nbytes, nresults, at);
		exit(2);
	}
	dma_prepare();
#if defined(HDC_SIM)
	TOP_WR(0x00, HDC_CTRL_RUN | HDC_CTRL_SEQ | (keep ? HDC_CTRL_KEEP : 0));
	sim_stream_n(hdc_seq_data(), len, nresults, dst + at * HDC_WORDS);
	while ((TOP_RD(0x01) & 1) == 0)
		;
#elif !defined(HDC_STUB)
	if (nresults)
	{
		dma[0xc] = 1;
		dma[0x12] = dst_phys + at * HDC_VBYTES;
		dma[0x16] = nresults * HDC_VBYTES;
	}
	TOP_WR(0x00, HDC_CTRL_RUN | HDC_CTRL_SEQ | (keep ? HDC_CTRL_KEEP : 0));
	if (len)
	{
		dma[0x00] = 1;
		dma[0x6] = src_phys + HDC_SEQ_DATA_OFF;
		dma[0xa] = len;
	}
	if (nresults)
	{
		SEQ_WAIT((dma[0xd] & 0x1000) == 0x1000, "the results");
		got = (unsigned)dma[0x16];
	}
	if (len)
	{
		SEQ_WAIT((dma[0x1] & 0x1000) == 0x1000, "the end of the data transfer");
	}
	SEQ_WAIT((TOP_RD(0x01) & 1) == 1, "the sequencer to stop");
#endif
	TOP_WR(0x00, keep ? HDC_CTRL_KEEP : 0);
	return got;
}
// -----------------------------------------------------------------------------
// 時間内訳の出力 (load_sec: アプリ側で測ったファイル読み込み時間[s])
void hdc_profile_report(double load_sec)
{
	const double total = prof_now() - prof_t0;
	const double clk = 125e6; // HPU クロック[Hz]。1ビート(32bit) = 16bit語 x 2
	const double ideal_run = prof_words_run / 2.0 / clk;
	const double ideal_com = prof_words_com / 2.0 / clk;
	const double dma = prof_dma_run + prof_dma_com;
	const double build = prof_build_run + prof_build_com;
	const double exec = total - load_sec;
	const double other = exec - dma - build;
	printf("[profile] total            : %.4f s\n", total);
	printf("[profile] file load        : %.4f s  (wall clock)\n", load_sec);
	printf("[profile] execution        : %.4f s  (= total - load)\n", exec);
	printf("[profile] DMA+HPU (run)    : %.4f s  (%llu transfers, %llu words, ideal %.4f s)\n", prof_dma_run, prof_xfer_run, prof_words_run, ideal_run);
	printf("[profile] DMA+HPU (com)    : %.4f s  (%llu transfers, %llu words, ideal %.4f s)\n", prof_dma_com, prof_xfer_com, prof_words_com, ideal_com);
	printf("[profile] stream build(run): %.4f s\n", prof_build_run);
	printf("[profile] stream build(com): %.4f s\n", prof_build_com);
	printf("[profile] other            : %.4f s  (= execution - DMA - build)\n", other);
	printf("[profile] max words/transfer: %llu (buffer limit 33554432)\n", prof_words_max);
	printf("[profile] sequencer        : %llu transfers, %llu data bytes\n", prof_seq_xfer, prof_seq_bytes);
	// one machine-readable line: total,load,exec,dma_run,dma_com,build_run,build_com,other,words_run,words_com,xfer_run,xfer_com,seq_xfer,seq_bytes
	printf("[csv] %.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%llu,%llu,%llu,%llu,%llu,%llu\n", total, load_sec, exec,
		   prof_dma_run, prof_dma_com, prof_build_run, prof_build_com, other,
		   prof_words_run, prof_words_com, prof_xfer_run, prof_xfer_com, prof_seq_xfer, prof_seq_bytes);
}

// HDCプロセッサ停止 & アイテムメモリ初期化
void hdc_finish(void)
{
	// run <- 0;
	TOP_WR(0x00, 0);
}

// COM =========================================================================================

void hdc_com_start(void)
{
	hdc_init(0);

	// com <- 1;
	TOP_WR(0x00, 2);
	prof_mode = 2;
}

void hdc_com_start_continue(void)
{
	hdc_init(0);

	// com <- 2;
	// run <- 1;
	TOP_WR(0x00, 3);
	prof_mode = 3;
}

union
{
	struct
	{
		uint16_t data_0;
		uint16_t data_1;
	};
	uint32_t write_data;
} conv;

void hdc_com_gen(uint32_t num)
{
	conv.write_data = num;
	src[SEND_NUM++] = conv.data_0;
	src[SEND_NUM++] = conv.data_1;
}

// Nop =========================================================================================

void hdc_nop(void)
{
	src[SEND_NUM++] = 0;
}

// Load =========================================================================================

void hdc_load_thread(uint16_t thread_num, uint16_t core_num, uint16_t addr_array[thread_num][core_num])
{
	for (int k = 0; k < thread_num; k++)
	{
		for (int i = 0; i < core_num; i++)
		{
			src[SEND_NUM++] = 40960 | addr_array[k][i];
		}
		for (int i = core_num; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
	for (int k = thread_num; k < THREADS_NUM; k++)
	{
		for (int i = 0; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
}

// Store =========================================================================================

void hdc_store_thread(uint16_t thread_num, uint16_t core_num)
{
	for (int k = 0; k < thread_num; k++)
	{
		for (int i = 0; i < core_num; i++)
		{
			src[SEND_NUM++] = 4096;
		}
		for (int i = core_num; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
	for (int k = thread_num; k < THREADS_NUM; k++)
	{
		for (int i = 0; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
}

void hdc_simd_store_thread(void)
{
	for (int k = 0; k < THREADS_NUM; k++)
	{
		src[SEND_NUM] = 5120;
		SEND_NUM += 2;
	}
}

// pstore =========================================================================================

void hdc_pstore_thread(uint16_t thread_num, uint16_t core_num)
{
	for (int k = 0; k < thread_num; k++)
	{
		for (int i = 0; i < core_num; i++)
		{
			src[SEND_NUM++] = 20480;
		}
		for (int i = core_num; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
	for (int k = thread_num; k < THREADS_NUM; k++)
	{
		for (int i = 0; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
}

void hdc_simd_pstore_thread(void)
{
	for (int k = 0; k < THREADS_NUM; k++)
	{
		src[SEND_NUM] = 21504;
		SEND_NUM += 2;
	}
}

// move =========================================================================================

void hdc_move_thread(uint16_t thread_num, uint16_t core_num)
{
	for (int k = 0; k < thread_num; k++)
	{
		for (int i = 0; i < core_num; i++)
		{
			src[SEND_NUM++] = 2048;
		}
		for (int i = core_num; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
	for (int k = thread_num; k < THREADS_NUM; k++)
	{
		for (int i = 0; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
}

void hdc_simd_move_thread(void)
{
	for (int k = 0; k < THREADS_NUM; k++)
	{
		src[SEND_NUM] = 3072;
		SEND_NUM += 2;
	}
}

// pmove =========================================================================================

void hdc_pmove_thread(uint16_t thread_num, uint16_t core_num)
{
	for (int k = 0; k < thread_num; k++)
	{
		for (int i = 0; i < core_num; i++)
		{
			src[SEND_NUM++] = 18432;
		}
		for (int i = core_num; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
	for (int k = thread_num; k < THREADS_NUM; k++)
	{
		for (int i = 0; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
}

void hdc_simd_pmove_thread(void)
{
	for (int k = 0; k < THREADS_NUM; k++)
	{
		src[SEND_NUM] = 19456;
		SEND_NUM += 2;
	}
}

// permute =========================================================================================

void hdc_permute(uint16_t permute_num)
{
	src[SEND_NUM++] = 34816 | permute_num;
}

void hdc_permute_thread(uint16_t thread_num, uint16_t core_num, uint16_t permute_num)
{
	for (int k = 0; k < thread_num; k++)
	{
		for (int i = 0; i < core_num; i++)
		{
			src[SEND_NUM++] = 34816 | permute_num;
		}
		for (int i = core_num; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
	for (int k = thread_num; k < THREADS_NUM; k++)
	{
		for (int i = 0; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
}

void hdc_simd_permute_thread(uint16_t permute_num)
{
	for (int k = 0; k < THREADS_NUM; k++)
	{
		src[SEND_NUM] = 35840 | permute_num;
		SEND_NUM += 2;
	}
}

// xor =========================================================================================

void hdc_xor_thread(uint16_t thread_num, uint16_t core_num)
{
	for (int k = 0; k < thread_num; k++)
	{
		for (int i = 0; i < core_num; i++)
		{
			src[SEND_NUM++] = 8192;
		}
		for (int i = core_num; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
	for (int k = thread_num; k < THREADS_NUM; k++)
	{
		for (int i = 0; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
}

void hdc_simd_xor_thread(void)
{
	for (int k = 0; k < THREADS_NUM; k++)
	{
		src[SEND_NUM] = 9216;
		SEND_NUM += 2;
	}
}

// pxor =========================================================================================

void hdc_pxor_thread(uint16_t thread_num, uint16_t core_num)
{
	for (int k = 0; k < thread_num; k++)
	{
		for (int i = 0; i < core_num; i++)
		{
			src[SEND_NUM++] = 24576;
		}
		for (int i = core_num; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
	for (int k = thread_num; k < THREADS_NUM; k++)
	{
		for (int i = 0; i < 2; i++)
		{
			src[SEND_NUM++] = 0;
		}
	}
}

void hdc_simd_pxor_thread(void)
{
	for (int k = 0; k < THREADS_NUM; k++)
	{
		src[SEND_NUM] = 25600;
		SEND_NUM += 2;
	}
}

// last =========================================================================================

void hdc_last(void)
{
	src[SEND_NUM++] = 256;
	for (int i = 1; i < 2; i++)
	{
		src[SEND_NUM++] = 0;
	}
}