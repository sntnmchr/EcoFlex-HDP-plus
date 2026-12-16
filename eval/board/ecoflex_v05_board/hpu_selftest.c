// HPU self-test: checks the data path CPU -> DMA -> HPU -> DMA -> CPU.
//
// Test 1: bound of ten copies of one item vector must return that vector.
// Test 2: bound of a x4, b x3, c x3 must return the bitwise majority of a, b, c
//         (the sums are 0, 3, 4, 6, 7 or 10 out of 10, so there is no tie).
//
// Build: gcc -O2 -DHDC_DEVMEM -o hpu_selftest hdc_processor.c hpu_selftest.c
// Run  : ./hpu_selftest

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "hdc_processor.h"

#define RANNUM 512
#define WORDS 32

extern int *dst;

static uint32_t imem[RANNUM][WORDS];

static uint32_t xor128(void)
{
	static uint32_t x = 123456789, y = 362436069, z = 521288629, w = 88675123;
	uint32_t t = x ^ (x << 11);
	x = y;
	y = z;
	z = w;
	return w = (w ^ (w >> 19)) ^ (t ^ (t >> 8));
}

// Run one bound over the ten address slots (5 threads x 2 cores) and copy the result.
static void run_bound(uint16_t addr[THREADS_NUM][2], uint32_t out[WORDS])
{
	hdc_init(0);
	hdc_start();
	hdc_load_thread(THREADS_NUM, 2, addr);
	hdc_store_thread(THREADS_NUM, 2);
	hdc_last();
	hdc_compute();
	for (int i = 0; i < WORDS; i++)
	{
		out[i] = (uint32_t)dst[i];
	}
	hdc_finish();
}

// Compare with the expected vector in the same and in the reversed word order.
// Returns 0 (same order), 1 (reversed order) or -1 (mismatch).
static int compare(const uint32_t got[WORDS], const uint32_t exp[WORDS], int *bad_same, int *bad_rev)
{
	int s = 0, r = 0;
	for (int i = 0; i < WORDS; i++)
	{
		s += (got[i] != exp[i]);
		r += (got[i] != exp[WORDS - 1 - i]);
	}
	*bad_same = s;
	*bad_rev = r;
	return s == 0 ? 0 : (r == 0 ? 1 : -1);
}

static void dump(const char *name, const uint32_t v[WORDS])
{
	printf("    %s:", name);
	for (int i = 0; i < 4; i++)
	{
		printf(" %08x", v[i]);
	}
	printf(" ...");
	for (int i = WORDS - 2; i < WORDS; i++)
	{
		printf(" %08x", v[i]);
	}
	printf("\n");
}

int main(void)
{
	int fail = 0;

	hdc_setup();

	// Item memory: same word sequence as the micro benchmarks, kept for the reference.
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

	// Test 1
	const int ks[] = {0, 1, 2, 255, 511};
	for (unsigned t = 0; t < sizeof(ks) / sizeof(ks[0]); t++)
	{
		uint16_t addr[THREADS_NUM][2];
		uint32_t got[WORDS];
		int bs, br;
		for (int i = 0; i < THREADS_NUM; i++)
		{
			addr[i][0] = addr[i][1] = (uint16_t)ks[t];
		}
		run_bound(addr, got);
		int m = compare(got, imem[ks[t]], &bs, &br);
		printf("test1 item %3d: %s (mismatched words: same order %d, reversed %d)\n", ks[t],
			   m == 0 ? "PASS, same word order" : (m == 1 ? "PASS, reversed word order" : "FAIL"), bs, br);
		if (m < 0)
		{
			fail++;
			dump("got     ", got);
			dump("expected", imem[ks[t]]);
		}
	}

	// Test 2
	const int abc[][3] = {{3, 7, 11}, {100, 200, 300}, {509, 510, 511}};
	for (unsigned t = 0; t < sizeof(abc) / sizeof(abc[0]); t++)
	{
		const int a = abc[t][0], b = abc[t][1], c = abc[t][2];
		uint16_t addr[THREADS_NUM][2] = {{a, a}, {a, a}, {b, b}, {b, c}, {c, c}};
		uint32_t got[WORDS], exp[WORDS];
		int bs, br;
		for (int i = 0; i < WORDS; i++)
		{
			exp[i] = (imem[a][i] & imem[b][i]) | (imem[b][i] & imem[c][i]) | (imem[a][i] & imem[c][i]);
		}
		run_bound(addr, got);
		int m = compare(got, exp, &bs, &br);
		printf("test2 maj(%d,%d,%d): %s (mismatched words: same order %d, reversed %d)\n", a, b, c,
			   m == 0 ? "PASS, same word order" : (m == 1 ? "PASS, reversed word order" : "FAIL"), bs, br);
		if (m < 0)
		{
			fail++;
			dump("got     ", got);
			dump("expected", exp);
		}
	}

	printf("\n%s\n", fail == 0 ? "ALL PASS" : "SOME TESTS FAILED");
	return fail != 0;
}
