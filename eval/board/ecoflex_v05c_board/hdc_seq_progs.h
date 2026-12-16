// Programs of the three tasks (shared by the reference model and the RTL test benches)
#ifndef HDC_SEQ_PROGS_H_
#define HDC_SEQ_PROGS_H_
#include "hdc_seq.h"
// ---- programs for the three tasks ------------------------------------------------------------
static int prog_image(uint32_t *p, int pass, long n_img)
{
    int n = 0, sub = (-'0') & 0x3FF;
    p[n++] = sq_loop(n_img, 0, 0);
    p[n++] = sq_cntset(0);
    if (pass == 1) {
        p[n++] = sq_loop(50, 10, 10);
        p[n++] = sq_step(0, OP_LOAD, SQ_CNT, 0, 0);
        p[n++] = sq_step(0, OP_PERMUTE, SQ_DATA, 0, sub);
        p[n++] = sq_step(SQ_E, OP_PSTORE, SQ_IMM, 0, 0);
        p[n++] = sq_adv(284, 0);
        p[n++] = sq_endl();
    } else {
        p[n++] = sq_adv(500, 0);
        p[n++] = sq_mask(0x3FF);
        p[n++] = sq_loop(28, 10, 10);
        p[n++] = sq_step(0, OP_LOAD, SQ_CNT, 0, 0);
        p[n++] = sq_step(0, OP_PERMUTE, SQ_DATA, 0, sub);
        p[n++] = sq_step(SQ_E, OP_PSTORE, SQ_IMM, 0, 0);
        p[n++] = sq_mask(0x00F); // last 4 pixels
        p[n++] = sq_step(0, OP_LOAD, SQ_CNT, 0, 0);
        p[n++] = sq_step(0, OP_PERMUTE, SQ_DATA, 0, sub);
        p[n++] = sq_step(0, OP_PSTORE, SQ_IMM, 0, 0);
        p[n++] = sq_adv(4, 0);
        p[n++] = sq_endl();
        p[n++] = sq_last();
    }
    p[n++] = sq_halt();
    return n;
}
static int voice_body(uint32_t *p, int n, int end, int lvl)
{
    p[n++] = sq_step(0, OP_LOAD, SQ_CNT, 0, 0);
    p[n++] = sq_step(0, OP_MOVE, SQ_IMM, 0, 0);
    p[n++] = sq_step(0, OP_LOAD, SQ_DATA, 0, (lvl - '0') & 0x3FF);
    p[n++] = sq_step(0, OP_XOR, SQ_IMM, 0, 0);
    p[n++] = sq_step(end, OP_STORE, SQ_IMM, 0, 0);
    return n;
}
static int prog_voice(uint32_t *p, int pass, long n_smp)
{
    int n = 0;
    p[n++] = sq_loop(n_smp, 0, 0);
    p[n++] = sq_cntset(0);
    if (pass == 1) {
        p[n++] = sq_loop(50, 10, 10);
        n = voice_body(p, n, SQ_E, 500);
        p[n++] = sq_adv(117, 0);
        p[n++] = sq_endl();
    } else {
        p[n++] = sq_adv(500, 0);
        p[n++] = sq_mask(0x3FF);
        p[n++] = sq_loop(11, 10, 10);
        n = voice_body(p, n, SQ_E, 117);
        p[n++] = sq_mask(0x03F); // 6 features
        n = voice_body(p, n, 0, 117);
        p[n++] = sq_adv(6, 6);
        p[n++] = sq_mask(0x001); // last feature
        n = voice_body(p, n, 0, 117);
        p[n++] = sq_adv(1, 0);
        p[n++] = sq_endl();
        p[n++] = sq_last();
    }
    p[n++] = sq_halt();
    return n;
}
static int lang_body(uint32_t *p, int n, int end)
{
    int sub = (-97) & 0x3FF;
    p[n++] = sq_step(0, OP_LOAD, SQ_DATA, 0, sub);
    p[n++] = sq_step(0, OP_MOVE, SQ_IMM, 0, 0);
    p[n++] = sq_step(0, OP_LOAD, SQ_DATA, 1, sub);
    p[n++] = sq_step(0, OP_PERMUTE, SQ_IMM, 0, 1);
    p[n++] = sq_step(0, OP_PXOR, SQ_IMM, 0, 0);
    p[n++] = sq_step(0, OP_MOVE, SQ_IMM, 0, 0);
    p[n++] = sq_step(0, OP_LOAD, SQ_DATA, 2, sub);
    p[n++] = sq_step(0, OP_PERMUTE, SQ_IMM, 0, 2);
    p[n++] = sq_step(0, OP_PXOR, SQ_IMM, 0, 0);
    p[n++] = sq_step(end, OP_STORE, SQ_IMM, 0, 0);
    return n;
}
static int prog_language(uint32_t *p, long n_char)
{
    long all = n_char - 3 + 1; int n = 0, rem = (int)(all % 10);
    p[n++] = sq_loop(all / 10, 10, 0);
    n = lang_body(p, n, SQ_E);
    if (rem / 5) { p[n++] = sq_mask(0x155); n = lang_body(p, n, 0); } // core 0 of the five threads
    else if (rem) { p[n++] = sq_mask(0x000); n = lang_body(p, n, 0); } // the original sends 50 words of nop here; kept only to compare word for word
    if (all % 2 == 0) { // tie breaker
        p[n++] = sq_mask(0x001);
        p[n++] = sq_step(0, OP_LOAD, SQ_IMM, 0, 26);
        p[n++] = sq_step(0, OP_STORE, SQ_IMM, 0, 0);
    }
    p[n++] = sq_last();
    p[n++] = sq_halt();
    return n;
}

#endif
