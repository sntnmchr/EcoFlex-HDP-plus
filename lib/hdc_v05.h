// EcoFlex-HDP, RTL v0.5: shared code of the benchmark and the self-test.
//
//   - software model of the encodings and of the class training (bit-sliced counters)
//   - item memory image (base vectors from item 0, level vectors at the top)
//   - sequencer programs and the layout of the data bytes
//   - calls of the board library for encoding and class training
//
// Encodings (as in the HDCU library, hdc_class.cpp):
//   record-based  bound over the F features of     B[i] ^ L[q[i]]
//   temporal      bound over T time steps and F features of  rot(B[i] ^ L[q[t][i]], t)
// A sample is E = F * max(T, 1) level bytes; element j is feature j % F of time step j / F.
// The result bit is 1 if more than half of the E elements have a 1 (a tie gives 0).
#ifndef HDC_V05_H_
#define HDC_V05_H_
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "hdc_processor.h"
#include "hdc_seq.h"
#pragma GCC diagnostic ignored "-Wunused-function"

#define V5_W HDC_WORDS      // words of a vector
#define V5_N (HDC_DIM)      // bits of a vector (set with -DHDC_DIM)
#define V5_BYTES HDC_VBYTES  // bytes of a vector
#define V5_STAGE 0x40000u   // byte offset of the send buffer used for training chunks
#define V5_PLANES 20        // bit planes of the software counters (up to 2^20 - 1 vectors)

typedef struct
{
	int items;                 // item memory entries of the bitstream (512 or 1024)
	int F, T, L;               // features, time steps (0: record-based), levels
	int E;                     // elements of a sample
	int LB;                    // item index of level 0
	uint32_t (*im)[V5_W];      // item memory image, items entries
	unsigned bytes_per_sample; // data bytes of one sample in the stream
	uint8_t *tmpl;             // temporal: the data bytes of a sample without the levels
	uint16_t *lvl_at;          // temporal: position of the level byte of element j
	int prog_state;            // 1: the encoding program is in the program memory
	unsigned prog_s;           // sample count of that program
	unsigned max_chunk;        // largest training chunk loaded into the item memory so far
} v5_t;

// ---- random numbers -------------------------------------------------------
static uint32_t v5_rng_state = 0x2545F491u;
static inline uint32_t v5_rand(void)
{
	uint32_t x = v5_rng_state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return v5_rng_state = x;
}

// ---- software model -----------------------------------------------------
// r bit i = x bit (i + t) mod V5_N
static inline void v5_rotr(const uint32_t *x, unsigned t, uint32_t *r)
{
	const unsigned q = (t % V5_N) / 32, s = t % 32;
	for (unsigned w = 0; w < V5_W; w++)
	{
		const uint32_t lo = x[(w + q) % V5_W], hi = x[(w + q + 1) % V5_W];
		r[w] = s ? (lo >> s) | (hi << (32 - s)) : lo;
	}
}

static inline void v5_cnt_add(uint32_t (*pl)[V5_W], const uint32_t *v)
{
	for (unsigned w = 0; w < V5_W; w++)
	{
		uint32_t c = v[w];
		for (int p = 0; c && p < V5_PLANES; p++)
		{
			const uint32_t t = pl[p][w] & c;
			pl[p][w] ^= c;
			c = t;
		}
	}
}

// out bit = 1 where the count is larger than thr
static inline void v5_cnt_gt(uint32_t (*pl)[V5_W], uint32_t thr, uint32_t *out)
{
	for (unsigned w = 0; w < V5_W; w++)
	{
		uint32_t gt = 0, eq = 0xFFFFFFFFu;
		for (int p = V5_PLANES - 1; p >= 0; p--)
		{
			const uint32_t x = pl[p][w];
			if ((thr >> p) & 1)
			{
				eq &= x;
			}
			else
			{
				gt |= eq & x;
				eq &= ~x;
			}
		}
		out[w] = gt;
	}
}

static void v5_sw_encode(const v5_t *v, const uint8_t *x, uint32_t *out)
{
	uint32_t pl[V5_PLANES][V5_W];
	memset(pl, 0, sizeof pl);
	for (int j = 0; j < v->E; j++)
	{
		const int i = v->T > 0 ? j % v->F : j, t = v->T > 0 ? j / v->F : 0;
		const uint32_t *b = v->im[i], *l = v->im[v->LB + x[j]];
		uint32_t e[V5_W], r[V5_W];
		for (unsigned w = 0; w < V5_W; w++)
		{
			e[w] = b[w] ^ l[w];
		}
		if (t)
		{
			v5_rotr(e, (unsigned)t, r);
			v5_cnt_add(pl, r);
		}
		else
		{
			v5_cnt_add(pl, e);
		}
	}
	v5_cnt_gt(pl, (uint32_t)v->E / 2, out);
}

// majority of n vectors (V5_W words each, one after another)
static void v5_sw_bundle(const uint32_t *vecs, unsigned n, uint32_t *out)
{
	uint32_t pl[V5_PLANES][V5_W];
	memset(pl, 0, sizeof pl);
	for (unsigned i = 0; i < n; i++)
	{
		v5_cnt_add(pl, vecs + (size_t)i * V5_W);
	}
	v5_cnt_gt(pl, n / 2, out);
}

static inline unsigned v5_differ(const uint32_t *a, const uint32_t *b)
{
	return memcmp(a, b, V5_W * 4) != 0;
}

// ---- setup ------------------------------------------------------------------
static void v5_fail(const char *msg)
{
	fprintf(stderr, "ERROR: %s\n", msg);
	exit(2);
}

// Item memory image: random base vectors; level 0 is random and each further
// level flips the next group of bits in a random permutation.
static void v5_init(v5_t *v, int items, int F, int T, int L, uint32_t seed)
{
	memset(v, 0, sizeof *v);
	v->items = items;
	v->F = F;
	v->T = T;
	v->L = L;
	v->E = T > 0 ? F * T : F;
	v->LB = items - L;
	if (items != 512 && items != 1024)
		v5_fail("the item memory has 512 or 1024 entries");
	if (F < 1 || L < 1 || L > 256 || F + L > items)
		v5_fail("features + levels must fit into the item memory (levels <= 256)");
	if (L - 1 > V5_N)
		v5_fail("each level transition needs at least one distinct bit");
	if (T > 0 && (F > 256 || T > 256))
		v5_fail("temporal encoding: at most 256 features and 256 time steps");
	if (v->E >= (1 << V5_PLANES))
		v5_fail("too many elements per sample");
	v->im = malloc(sizeof(uint32_t[V5_W]) * (size_t)items);
	v5_rng_state = seed ? seed : 1;
	for (int i = 0; i < items; i++)
	{
		for (int w = 0; w < V5_W; w++)
		{
			v->im[i][w] = v5_rand();
		}
	}
	uint16_t order[V5_N];
	for (int i = 0; i < V5_N; i++)
	{
		order[i] = (uint16_t)i;
	}
	for (int i = V5_N - 1; i > 0; i--)
	{
		const int j = (int)(v5_rand() % (uint32_t)(i + 1));
		const uint16_t t = order[i];
		order[i] = order[j];
		order[j] = t;
	}
	// For short vectors (e.g. 32 bits and 22 levels), rounding down to
	// zero would give every level the same vector.
	const int step = L > 1 ? V5_N / (2 * (L - 1)) : 0;
	const int flips = step > 0 ? step : 1;
	for (int q = 1; q < L; q++)
	{
		memcpy(v->im[v->LB + q], v->im[v->LB + q - 1], V5_W * 4);
		for (int k = (q - 1) * flips; k < q * flips; k++)
		{
			v->im[v->LB + q][order[k] / 32] ^= 1u << (order[k] % 32);
		}
	}
	// data bytes of a sample
	if (T == 0)
	{
		v->bytes_per_sample = (unsigned)v->E;
	}
	else
	{
		// per group of n elements: n base indices, n time steps, n levels, n time steps
		v->bytes_per_sample = 4u * (unsigned)v->E;
		v->tmpl = calloc(v->bytes_per_sample, 1);
		v->lvl_at = malloc(sizeof(uint16_t) * (size_t)v->E);
		if (v->bytes_per_sample > 65535)
			v5_fail("temporal encoding: at most 16383 elements per sample");
		unsigned pos = 0;
		for (int g = 0; g * 10 < v->E; g++)
		{
			const int n = v->E - g * 10 < 10 ? v->E - g * 10 : 10;
			for (int j = 0; j < n; j++)
				v->tmpl[pos++] = (uint8_t)((g * 10 + j) % F);
			for (int j = 0; j < n; j++)
				v->tmpl[pos++] = (uint8_t)((g * 10 + j) / F);
			for (int j = 0; j < n; j++)
				v->lvl_at[g * 10 + j] = (uint16_t)pos++;
			for (int j = 0; j < n; j++)
				v->tmpl[pos++] = (uint8_t)((g * 10 + j) / F);
		}
	}
}

// ---- sequencer programs ---------------------------------------------------------
static int v5_prog_temporal_body(uint32_t *p, int n, int cnt, int LB)
{
	p[n++] = sq_step(0, OP_LOAD, SQ_DATA, 0, 0);
	p[n++] = sq_step(0, OP_PERMUTE, SQ_DATA, cnt, 0);
	p[n++] = sq_step(0, OP_PMOVE, SQ_IMM, 0, 0);
	p[n++] = sq_adv(2 * cnt, 0);
	p[n++] = sq_step(0, OP_LOAD, SQ_DATA, 0, LB);
	p[n++] = sq_step(0, OP_PERMUTE, SQ_DATA, cnt, 0);
	p[n++] = sq_step(0, OP_PXOR, SQ_IMM, 0, 0);
	p[n++] = sq_step(0, OP_STORE, SQ_IMM, 0, 0);
	p[n++] = sq_adv(2 * cnt, 0);
	return n;
}

// S samples, one result per sample, TLAST with the last result
static int v5_prog_encode(const v5_t *v, unsigned S, uint32_t *p)
{
	const int G = v->E / 10, R = v->E % 10;
	int n = 0;
	p[n++] = sq_loop(S, 0, 0);
	if (v->T == 0)
	{
		p[n++] = sq_cntset(0);
		if (G > 0)
		{
			p[n++] = sq_loop((uint32_t)G, 10, 10);
			p[n++] = sq_step(0, OP_LOAD, SQ_CNT, 0, 0);
			p[n++] = sq_step(0, OP_MOVE, SQ_IMM, 0, 0);
			p[n++] = sq_step(0, OP_LOAD, SQ_DATA, 0, v->LB);
			p[n++] = sq_step(0, OP_XOR, SQ_IMM, 0, 0);
			p[n++] = sq_step(SQ_E, OP_STORE, SQ_IMM, 0, 0);
		}
		if (R > 0)
		{
			p[n++] = sq_mask((1 << R) - 1);
			p[n++] = sq_step(0, OP_LOAD, SQ_CNT, 0, 0);
			p[n++] = sq_step(0, OP_MOVE, SQ_IMM, 0, 0);
			p[n++] = sq_step(0, OP_LOAD, SQ_DATA, 0, v->LB);
			p[n++] = sq_step(0, OP_XOR, SQ_IMM, 0, 0);
			p[n++] = sq_step(0, OP_STORE, SQ_IMM, 0, 0);
			p[n++] = sq_adv(R, 0);
			p[n++] = sq_mask(0x3FF);
		}
	}
	else
	{
		if (G > 1)
		{
			p[n++] = sq_loop((uint32_t)G, 0, 0);
			n = v5_prog_temporal_body(p, n, 10, v->LB);
			p[n++] = sq_endl();
		}
		else if (G == 1)
		{
			n = v5_prog_temporal_body(p, n, 10, v->LB);
		}
		if (R > 0)
		{
			p[n++] = sq_mask((1 << R) - 1);
			n = v5_prog_temporal_body(p, n, R, v->LB);
			p[n++] = sq_mask(0x3FF);
		}
	}
	p[n++] = sq_emit(1);
	p[n++] = sq_endl();
	p[n++] = sq_halt();
	return n;
}

// bound <- bound + items 0 .. nn - 1; fin: send the result
static int v5_prog_bundle(unsigned nn, int fin, uint32_t *p)
{
	const unsigned g = nn / 10, r = nn % 10;
	int n = 0;
	p[n++] = sq_cntset(0);
	if (g > 0)
	{
		p[n++] = sq_loop(g, 0, 10);
		p[n++] = sq_step(0, OP_LOAD, SQ_CNT, 0, 0);
		p[n++] = sq_step(SQ_E, OP_STORE, SQ_IMM, 0, 0);
	}
	if (r > 0)
	{
		p[n++] = sq_mask((1 << r) - 1);
		p[n++] = sq_step(0, OP_LOAD, SQ_CNT, 0, 0);
		p[n++] = sq_step(0, OP_STORE, SQ_IMM, 0, 0);
		p[n++] = sq_mask(0x3FF);
	}
	if (fin)
	{
		p[n++] = sq_last();
	}
	p[n++] = sq_halt();
	return n;
}

// ---- HPU ----------------------------------------------------------------------
// results 0 .. n - 1 of the receive buffer, ready to be read by the CPU
static inline const uint32_t *v5_results(unsigned n)
{
	hdc_results_sync(0, n);
	return hdc_results();
}

static void v5_im_load(v5_t *v)
{
	hdc_items_load((const uint32_t *)v->im, (unsigned)v->items);
	v->max_chunk = 0;
}

// Put the items changed by training chunks back (the image is still in the send buffer).
static void v5_im_restore(v5_t *v)
{
	if (v->max_chunk)
	{
		hdc_items_send(0, v->max_chunk, 0);
		v->max_chunk = 0;
	}
}

// data bytes of sample x at position k of the stream
static inline void v5_put_sample(const v5_t *v, unsigned k, const uint8_t *x)
{
	unsigned char *d = hdc_seq_data() + (size_t)k * v->bytes_per_sample;
	if (v->T == 0)
	{
		memcpy(d, x, (size_t)v->E);
	}
	else
	{
		memcpy(d, v->tmpl, v->bytes_per_sample);
		for (int j = 0; j < v->E; j++)
		{
			d[v->lvl_at[j]] = x[j];
		}
	}
}

static void v5_prog_for(v5_t *v, unsigned ns)
{
	uint32_t p[SQ_PROG_MAX + 8];
	if (v->prog_state == 1 && v->prog_s == ns)
	{
		return;
	}
	if (v->prog_state == 1)
	{
		hdc_prog_word(0, sq_loop(ns, 0, 0));
	}
	else
	{
		const int n = v5_prog_encode(v, ns, p);
		if (n > SQ_PROG_MAX)
			v5_fail("the encoding program is too long");
		hdc_prog(p, n);
	}
	v->prog_state = 1;
	v->prog_s = ns;
}

// Encode the ns samples already placed with v5_put_sample; the results go to the
// receive buffer from result index at. Returns the number of result bytes received.
static unsigned v5_encode_run(v5_t *v, unsigned ns, unsigned at)
{
	unsigned bytes = ns * v->bytes_per_sample;
	unsigned char *d = hdc_seq_data();
	while (bytes % 4)
	{
		d[bytes++] = 0;
	}
	return hdc_stream_run(bytes, ns, at, 0);
}

// One training chunk: nn vectors are in the item memory (items 0 .. nn - 1).
// fin: the bundle of all chunks since the counters were cleared goes to result index 0.
static unsigned v5_bundle_run(v5_t *v, unsigned nn, int fin)
{
	uint32_t p[16];
	const int n = v5_prog_bundle(nn, fin, p);
	hdc_prog(p, n);
	v->prog_state = 0;
	if (nn > v->max_chunk)
	{
		v->max_chunk = nn;
	}
	const unsigned got = hdc_stream_run(0, fin ? 1 : 0, 0, 1);
	if (fin)
	{
		hdc_ctrl(0);
	}
	return got;
}

// Class training from the receive buffer: bundle results first .. first + n - 1
// in chunks of at most chunk vectors. The class vector is result 0 afterwards.
static void v5_train_from_results(v5_t *v, unsigned first, unsigned n, unsigned chunk)
{
	for (unsigned done = 0; done < n; done += chunk)
	{
		const unsigned nn = n - done < chunk ? n - done : chunk;
		hdc_items_from_results(first + done, nn, 1);
		v5_bundle_run(v, nn, done + nn >= n);
	}
}

// The same with the vectors in ordinary memory.
static void v5_train_from_memory(v5_t *v, const uint32_t *vecs, unsigned n, unsigned chunk)
{
	for (unsigned done = 0; done < n; done += chunk)
	{
		const unsigned nn = n - done < chunk ? n - done : chunk;
		memcpy(hdc_src_bytes(V5_STAGE), vecs + (size_t)done * V5_W, (size_t)nn * V5_BYTES);
		hdc_items_send(V5_STAGE, nn, 1);
		v5_bundle_run(v, nn, done + nn >= n);
	}
}
#endif
