// Sequencer self-test: small cases in which the result is known in advance,
// or can be produced with the original instruction stream on the same HPU.
//
// S1: bound of ten copies of one item, the address taken from the data bytes.
// S2: bound of a x4, b x3, c x3, the addresses taken from the data bytes.
// S3: bound of nine consecutive items, the addresses taken from the counter.
// S4: rotate each item by the amount in the data bytes ('0' or '1'), then bound.
//     Compared with the result of the original instruction stream.
// S5: the same as S4 over three groups of ten, with a loop, a skip of unused
//     data bytes and a second, partial group. Compared in the same way.
// S6: one item rotated by 32, 132, 300 and 1000 bits, compared with the rotation
//     computed here. The DATE version of the HPU rotated these amounts wrongly,
//     so S6 passes only on the corrected HPU (RTL v0.4 or later).
//
// Build: gcc -O2 -DHDC_DEVMEM -o hpu_selftest_seq hdc_processor.c hpu_selftest_seq.c
// Run  : ./hpu_selftest_seq
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "hdc_processor.h"
#include "hdc_seq.h"

#define RANNUM 512
#define WORDS 32

extern int *dst;
static uint32_t imem[RANNUM][WORDS];
static int fail;

static uint32_t xor128(void)
{
	static uint32_t x = 123456789, y = 362436069, z = 521288629, w = 88675123;
	uint32_t t = x ^ (x << 11);
	x = y;
	y = z;
	z = w;
	return w = (w ^ (w >> 19)) ^ (t ^ (t >> 8));
}

static void get_result(uint32_t out[WORDS])
{
	for (int i = 0; i < WORDS; i++)
	{
		out[i] = (uint32_t)dst[i];
	}
}

// Run a sequencer program over nbytes of data (already in hdc_seq_data()).
static void run_seq(const uint32_t *prog, int n, unsigned nbytes, uint32_t out[WORDS])
{
	hdc_init(0);
	hdc_start();
	hdc_seq_start(prog, n);
	hdc_seq_compute(nbytes);
	get_result(out);
	hdc_finish();
}

static void check(const char *name, const uint32_t got[WORDS], const uint32_t exp[WORDS])
{
	int bad = 0;
	for (int i = 0; i < WORDS; i++)
	{
		bad += (got[i] != exp[i]);
	}
	printf("%-34s: %s (mismatched words %d)\n", name, bad == 0 ? "PASS" : "FAIL", bad);
	if (bad)
	{
		fail++;
		printf("    got     : %08x %08x %08x %08x ... %08x\n", got[0], got[1], got[2], got[3], got[WORDS - 1]);
		printf("    expected: %08x %08x %08x %08x ... %08x\n", exp[0], exp[1], exp[2], exp[3], exp[WORDS - 1]);
	}
}

// Original instruction stream for S4/S5: for each group of up to ten elements,
// load item (base + i), rotate by bits[i], bound. Mirrors the image application.
static void legacy_rotate_bound(const unsigned char *bits, int groups, int base_step, int tail, const int *skip, uint32_t out[WORDS])
{
	int pos = 0;
	hdc_init(0);
	hdc_start();
	for (int g = 0; g < groups; g++)
	{
		uint16_t addr[THREADS_NUM][2];
		for (int k = 0; k < THREADS_NUM; k++)
		{
			for (int i = 0; i < 2; i++)
			{
				addr[k][i] = (uint16_t)(g * base_step + 2 * k + i);
			}
		}
		hdc_load_thread(THREADS_NUM, 2, addr);
		for (int i = 0; i < 10; i++)
		{
			hdc_permute((uint16_t)(bits[pos++] - '0'));
		}
		hdc_simd_pstore_thread();
		if (skip) pos += skip[g];
	}
	if (tail)
	{ // partial group: tail elements = tail / 2 threads x 2 cores
		const uint16_t tn = (uint16_t)(tail / 2);
		uint16_t addr[tn][2];
		for (int k = 0; k < tn; k++)
		{
			for (int i = 0; i < 2; i++)
			{
				addr[k][i] = (uint16_t)(groups * base_step + 2 * k + i);
			}
		}
		hdc_load_thread(tn, 2, addr);
		for (int i = 0; i < tail; i++)
		{
			hdc_permute((uint16_t)(bits[pos++] - '0'));
		}
		for (int i = tail; i < 10; i++)
		{
			hdc_nop();
		}
		hdc_pstore_thread(tn, 2);
	}
	hdc_last();
	hdc_compute();
	get_result(out);
	hdc_finish();
}

int main(void)
{
	uint32_t p[SQ_PROG_MAX], got[WORDS], exp[WORDS];
	unsigned char *data;
	int n;
	char name[64];

	hdc_setup();
	data = hdc_seq_data();

	// Item memory, kept for the reference
	hdc_com_start();
	for (int k = 0; k < RANNUM; k++)
	{
		for (int j = 0; j < WORDS; j++)
		{
			imem[k][j] = (k == 0 && j == 0) ? 88675123u : xor128();
			hdc_com_gen(imem[k][j]);
		}
	}
	hdc_compute_only();
	hdc_finish();

	// S1
	const int ks[] = {0, 1, 255, 511};
	for (unsigned t = 0; t < sizeof(ks) / sizeof(ks[0]); t++)
	{
		memset(data, 7, 12);
		n = 0;
		p[n++] = sq_loop(1, 10, 0);
		p[n++] = sq_step(0, OP_LOAD, SQ_DATA, 0, ks[t] - 7);
		p[n++] = sq_step(SQ_E, OP_STORE, SQ_IMM, 0, 0);
		p[n++] = sq_last();
		p[n++] = sq_halt();
		run_seq(p, n, 10, got);
		snprintf(name, sizeof name, "S1 item %d from data", ks[t]);
		check(name, got, imem[ks[t]]);
	}

	// S2
	const int abc[][4] = {{3, 7, 11, 0}, {0, 1, 2, 509}};
	for (unsigned t = 0; t < sizeof(abc) / sizeof(abc[0]); t++)
	{
		const int a = abc[t][0], b = abc[t][1], c = abc[t][2], base = abc[t][3];
		const unsigned char seq[10] = {a, a, a, a, b, b, b, c, c, c};
		memcpy(data, seq, 10);
		for (int i = 0; i < WORDS; i++)
		{
			const uint32_t x = imem[base + a][i], y = imem[base + b][i], z = imem[base + c][i];
			exp[i] = (x & y) | (y & z) | (x & z);
		}
		n = 0;
		p[n++] = sq_step(0, OP_LOAD, SQ_DATA, 0, base);
		p[n++] = sq_step(0, OP_STORE, SQ_IMM, 0, 0);
		p[n++] = sq_last();
		p[n++] = sq_halt();
		run_seq(p, n, 10, got);
		snprintf(name, sizeof name, "S2 majority(%d,%d,%d) from data", base + a, base + b, base + c);
		check(name, got, exp);
	}

	// S3: nine items, no tie possible
	{
		const int base = 100;
		for (int i = 0; i < WORDS; i++)
		{
			exp[i] = 0;
			for (int bit = 0; bit < 32; bit++)
			{
				int ones = 0;
				for (int k = 0; k < 9; k++)
				{
					ones += (imem[base + k][i] >> bit) & 1;
				}
				if (ones >= 5) exp[i] |= 1u << bit;
			}
		}
		n = 0;
		p[n++] = sq_cntset(base);
		p[n++] = sq_mask(0x1FF);
		p[n++] = sq_step(0, OP_LOAD, SQ_CNT, 0, 0);
		p[n++] = sq_step(0, OP_STORE, SQ_IMM, 0, 0);
		p[n++] = sq_last();
		p[n++] = sq_halt();
		memset(data, 0, 8);
		run_seq(p, n, 4, got);
		check("S3 majority of items 100..108", got, exp);
	}

	// S4: one group
	{
		const unsigned char bits[] = "0110100111";
		legacy_rotate_bound(bits, 1, 10, 0, NULL, exp);
		memcpy(data, bits, 10);
		n = 0;
		p[n++] = sq_step(0, OP_LOAD, SQ_CNT, 0, 0);
		p[n++] = sq_step(0, OP_PERMUTE, SQ_DATA, 0, -'0');
		p[n++] = sq_step(0, OP_PSTORE, SQ_IMM, 0, 0);
		p[n++] = sq_last();
		p[n++] = sq_halt();
		run_seq(p, n, 10, got);
		check("S4 rotate by data, one group", got, exp);
	}

	// S5: three groups in a loop, five unused bytes after each, then four elements
	{
		const unsigned char used[] = "1011001110" "0001101011" "1110010001" "1011";
		const int skip[3] = {5, 5, 5};
		unsigned char stream[64];
		int w = 0;
		for (int g = 0; g < 3; g++)
		{
			memcpy(stream + w, used + 10 * g, 10);
			w += 10;
			memcpy(stream + w, "xxxxx", 5);
			w += 5;
		}
		memcpy(stream + w, used + 30, 4);
		w += 4;
		legacy_rotate_bound(stream, 3, 10, 4, skip, exp);
		memcpy(data, stream, w);
		n = 0;
		p[n++] = sq_loop(3, 15, 10); // ten used and five unused bytes per group
		p[n++] = sq_step(0, OP_LOAD, SQ_CNT, 0, 0);
		p[n++] = sq_step(0, OP_PERMUTE, SQ_DATA, 0, -'0');
		p[n++] = sq_step(SQ_E, OP_PSTORE, SQ_IMM, 0, 0);
		p[n++] = sq_mask(0x00F);
		p[n++] = sq_step(0, OP_LOAD, SQ_CNT, 0, 0);
		p[n++] = sq_step(0, OP_PERMUTE, SQ_DATA, 0, -'0');
		p[n++] = sq_step(0, OP_PSTORE, SQ_IMM, 0, 0);
		p[n++] = sq_last();
		p[n++] = sq_halt();
		run_seq(p, n, w, got);
		check("S5 loop, skip and partial group", got, exp);
	}

	// S6: rotation amounts that the DATE version handled wrongly
	{
		const int amounts[] = {32, 132, 300, 1000};
		const int k = 77;
		for (unsigned t = 0; t < sizeof(amounts) / sizeof(amounts[0]); t++)
		{
			const int r = amounts[t];
			for (int i = 0; i < WORDS; i++)
			{
				exp[i] = 0;
			}
			for (int i = 0; i < 32 * WORDS; i++)
			{ // right rotation: result bit i = item bit (i + r) mod 1024
				const int j = (i + r) % (32 * WORDS);
				if ((imem[k][j / 32] >> (j % 32)) & 1) exp[i / 32] |= 1u << (i % 32);
			}
			n = 0;
			p[n++] = sq_cntset(k);
			p[n++] = sq_mask(0x001);
			p[n++] = sq_step(0, OP_LOAD, SQ_CNT, 0, 0);
			p[n++] = sq_step(0, OP_PERMUTE, SQ_IMM, 0, r);
			p[n++] = sq_step(0, OP_PSTORE, SQ_IMM, 0, 0);
			p[n++] = sq_last();
			p[n++] = sq_halt();
			memset(data, 0, 8);
			run_seq(p, n, 4, got);
			snprintf(name, sizeof name, "S6 rotate item %d by %d", k, r);
			check(name, got, exp);
		}
	}

	printf("\n%s\n", fail == 0 ? "ALL PASS" : "SOME TESTS FAILED");
	return fail != 0;
}
