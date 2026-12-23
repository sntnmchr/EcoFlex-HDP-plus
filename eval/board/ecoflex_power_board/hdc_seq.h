// EcoFlex-HDP sequencer: micro-instruction encoding (specification v0.1)
//
// A micro-instruction is one 32-bit word of the program memory (32 entries).
// The sequencer expands the program into the 16-bit instructions of the two
// HD cores, which are unchanged.
//
//  [31:29] kind
//  STEP   [28] E  [27:23] op5  [22:21] sel  [20:17] woff  [9:0] imm
//  LOOP   [28:8] count  [7:4] adv  [3:0] cadd
//  ENDL   -
//  ADV    [21:10] data bytes  [9:0] counter increment
//  CNTSET [9:0] value
//  MASK   [9:0] one bit per thread and core pair (bit = 2 * thread + core)
//  LAST   -
//  HALT   -
#ifndef HDC_SEQ_H_
#define HDC_SEQ_H_
#include <stdint.h>

#define SQ_PROG_MAX 32 // program memory entries
#define SQ_WIN 32      // data window bytes
#define SQ_LOOP_DEPTH 2

enum { SQ_STEP, SQ_LOOP, SQ_ENDL, SQ_ADV, SQ_CNTSET, SQ_MASK, SQ_LAST, SQ_HALT };
enum { SQ_IMM, SQ_CNT, SQ_DATA }; // operand source of a STEP

// op5 = bits [15:11] of the 16-bit core instruction
#define OP_LOAD 0x14    // 0xA000: reg2 <- item_memory[operand]
#define OP_PERMUTE 0x11 // 0x8800: start rotating reg2 by operand
#define OP_XOR 0x04     // 0x2000: reg2 <- reg1 ^ reg2
#define OP_PXOR 0x0C    // 0x6000: reg2 <- reg1 ^ rotated
#define OP_MOVE 0x01    // 0x0800: reg1 <- reg2
#define OP_PMOVE 0x09   // 0x4800: reg1 <- rotated
#define OP_STORE 0x02   // 0x1000: bound <- reg2
#define OP_PSTORE 0x0A  // 0x5000: bound <- rotated
#define OP_NOP 0x00

#define SQ_E 1
static inline uint32_t sq_step(int e, int op5, int sel, int woff, int imm)
{
    return ((uint32_t)SQ_STEP << 29) | ((uint32_t)(e & 1) << 28) | ((uint32_t)(op5 & 31) << 23) |
           ((uint32_t)(sel & 3) << 21) | ((uint32_t)(woff & 15) << 17) | ((uint32_t)imm & 0x3FF);
}
static inline uint32_t sq_loop(uint32_t count, int adv, int cadd)
{
    return ((uint32_t)SQ_LOOP << 29) | ((count & 0x1FFFFF) << 8) | ((uint32_t)(adv & 15) << 4) | (uint32_t)(cadd & 15);
}
static inline uint32_t sq_endl(void) { return (uint32_t)SQ_ENDL << 29; }
static inline uint32_t sq_adv(int bytes, int cadd)
{
    return ((uint32_t)SQ_ADV << 29) | ((uint32_t)(bytes & 0xFFF) << 10) | ((uint32_t)cadd & 0x3FF);
}
static inline uint32_t sq_cntset(int v) { return ((uint32_t)SQ_CNTSET << 29) | ((uint32_t)v & 0x3FF); }
static inline uint32_t sq_mask(int mask) { return ((uint32_t)SQ_MASK << 29) | ((uint32_t)mask & 0x3FF); }
static inline uint32_t sq_last(void) { return (uint32_t)SQ_LAST << 29; }
// v0.5: send the result, clear the bound counters and continue with the next
// micro-instruction when the result has been sent. close = 1: the result gets
// TLAST if the innermost loop is in its last iteration (or outside any loop).
static inline uint32_t sq_emit(int close) { return ((uint32_t)SQ_LAST << 29) | 1u | (close ? 2u : 0u); }
static inline uint32_t sq_halt(void) { return (uint32_t)SQ_HALT << 29; }
#endif
