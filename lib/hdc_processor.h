#ifndef HDC_PROCESSOR_h_
#define HDC_PROCESSOR_h_

// Bits of a vector. It must be the dimension of the bitstream (parameter DIM of top.v
// plus 1). Set it when compiling: -DHDC_DIM=512. The applications of the DATE paper
// (image, voice, language) and the two older self-tests are written for 1024 bits.
#ifndef HDC_DIM
#define HDC_DIM 1024
#endif
// Transfers use whole 32-bit words. A 10-bit rotation operand covers all
// shifts of a vector up to 1024 bits.
#if (HDC_DIM) < 32 || (HDC_DIM) > 1024 || ((HDC_DIM) & ((HDC_DIM) - 1))
#error "HDC_DIM must be a power of two from 32 to 1024 bits"
#endif
#define HDC_WORDS ((HDC_DIM) / 32) // 32-bit words of a vector
#define HDC_VBYTES ((HDC_DIM) / 8) // bytes of a vector

// バス幅
#define BUS_WIDTH 256

// 最大スレッド数
#define THREADS_NUM 5

extern int *dst;

extern void hdc_print(void);

extern void hdc_profile_report(double load_sec);

// The applications time file loading with clock(), which counts CPU time and
// misses the time spent waiting for the SD card. Redirect it to wall-clock time.
#include <time.h>
extern clock_t hdc_wall_clock(void);
#ifndef HDC_PROCESSOR_IMPL
#define clock() hdc_wall_clock()
#endif

extern void hdc_setup(void);

extern void hdc_dma_reset(void);

extern void hdc_init(const int N);

extern void hdc_start(void);

extern void hdc_compute(void);

extern void hdc_compute_only(void);

extern void hdc_finish(void);

// sequencer (specification v0.3)
#include <stdint.h>
extern unsigned char *hdc_seq_data(void);
extern unsigned long hdc_seq_data_max(void);
extern void hdc_seq_start(const uint32_t *prog, int n);
extern void hdc_seq_compute(unsigned nbytes);
extern void hdc_seq_compute_only(unsigned nbytes);

// result stream (RTL v0.5): many results in one transfer, keep bit
#define HDC_CTRL_RUN 1
#define HDC_CTRL_COM 2
#define HDC_CTRL_SEQ 4
#define HDC_CTRL_KEEP 8
// number of results that fit into the receive buffer (512 KB): 4096 with 1024 bits
#define HDC_RESULT_BYTES 0x80000u
#define HDC_RESULT_MAX (HDC_RESULT_BYTES / HDC_VBYTES)
extern void hdc_ctrl(int value);
extern int hdc_ctrl_read(void);
extern void hdc_prog(const uint32_t *prog, int n);
extern void hdc_prog_word(int index, uint32_t word);
// The send buffer from its start (byte offset off). Bytes 0 .. 0xFFFFF are free for item
// vectors; hdc_seq_data() starts at 0x100000.
extern unsigned char *hdc_src_bytes(unsigned off);
// The receive buffer: result i is words HDC_WORDS * i .. HDC_WORDS * i + HDC_WORDS - 1.
// Call hdc_results_sync(first, n) before the CPU reads results first .. first + n - 1
// (it does nothing unless the receive buffer is used with the CPU cache on).
extern const uint32_t *hdc_results(void);
extern void hdc_results_sync(unsigned first, unsigned n);
// Send nitems vectors (HDC_WORDS words each) that are at byte offset off of the send buffer
// into the item memory, starting at item 0. keep = 1 holds the bound counters.
extern void hdc_items_send(unsigned off, unsigned nitems, int keep);
// Copy nitems vectors to the start of the send buffer and send them (keep = 0).
extern void hdc_items_load(const uint32_t *words, unsigned nitems);
// The same, with the vectors taken from the receive buffer (results first .. first + nitems - 1).
extern void hdc_items_from_results(unsigned first, unsigned nitems, int keep);
// Run the program in the program memory: send nbytes of data (hdc_seq_data(), may be 0)
// and receive nresults results (may be 0) into the receive buffer from result index at.
// Returns the number of bytes received.
extern unsigned hdc_stream_run(unsigned nbytes, unsigned nresults, unsigned at, int keep);

extern void hdc_com_start(void);

extern void hdc_com_start_continue(void);

extern void hdc_com_gen(uint32_t num);

extern void hdc_nop(void);

extern void hdc_load_thread(uint16_t thread_num, uint16_t core_num, uint16_t addr_array[thread_num][core_num]);

extern void hdc_store_thread(uint16_t thread_num, uint16_t core_num);

extern void hdc_simd_store_thread(void);

extern void hdc_pstore_thread(uint16_t thread_num, uint16_t core_num);

extern void hdc_simd_pstore_thread(void);

extern void hdc_move_thread(uint16_t thread_num, uint16_t core_num);

extern void hdc_simd_move_thread(void);

extern void hdc_pmove_thread(uint16_t thread_num, uint16_t core_num);

extern void hdc_simd_pmove_thread(void);

extern void hdc_permute(uint16_t permute_num);

extern void hdc_permute_thread(uint16_t thread_num, uint16_t core_num, uint16_t permute_num);

extern void hdc_simd_permute_thread(uint16_t permute_num);

extern void hdc_xor_thread(uint16_t thread_num, uint16_t core_num);

extern void hdc_simd_xor_thread(void);

extern void hdc_pxor_thread(uint16_t thread_num, uint16_t core_num);

extern void hdc_simd_pxor_thread(void);

extern void hdc_last(void);

#endif