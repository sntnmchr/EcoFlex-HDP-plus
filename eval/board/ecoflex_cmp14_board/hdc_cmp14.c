// hdc_cmp14: the encoding of a dataset in three ways, for the comparison with the DATE version [14].
//
//   A  the CPU builds the 16-bit configuration signals with the library functions of the DATE
//      version (hdc_load_thread, hdc_simd_move_thread, ...) and sends them; one execution of
//      the HPU for each sample (hdc_init, hdc_start, ..., hdc_last, hdc_compute, hdc_finish)
//   B  the sequencer builds the signals; one transfer for each sample
//   C  the sequencer builds the signals; up to 4096 samples in one transfer (as hdc_bench)
//
// The item memory, the instructions that the HD cores receive and the results are the same
// in the three ways. Every result of A, B and C is compared with the software model.
// The inference is the encoding plus the search of the nearest class vector on the CPU.
//
//   hdc_cmp14 <data file> [item memory entries] [repetitions] [samples, 0 = all]
//
// Output: readable lines and one "[csv] dataset,bits,items,samples,quantity,median,minimum"
// line for each quantity (microseconds for each sample).
#define main hdc_bench_main
#include "hdc_bench.c"
#undef main

// ---- A: configuration signals of one sample, built on the CPU ----------------------
static void fill(int n, uint16_t th, uint16_t co, uint16_t a[th][co], const uint16_t *val)
{
	for (int p = 0; p < n; p++)
	{
		a[p / 2][p % 2] = val[p];
	}
}

static void legacy_build(const v5_t *v, const uint8_t *x)
{
	const int E = v->E, F = v->F, LB = v->LB;
	hdc_init(0);
	hdc_start();
	for (int g = 0; g * 10 < E; g++)
	{
		const int n = E - g * 10 < 10 ? E - g * 10 : 10;
		if (n != 1 && (n & 1))
		{
			v5_fail("the library of the DATE version cannot address a last group of 3, 5, 7 or 9 inputs");
		}
		const uint16_t th = (uint16_t)((n + 1) / 2), co = (uint16_t)(n == 1 ? 1 : 2);
		uint16_t a[th][co], val[10];
		if (v->T == 0)
		{
			// feature vector, bound to the vector of its level
			for (int p = 0; p < n; p++)
				val[p] = (uint16_t)(g * 10 + p);
			fill(n, th, co, a, val);
			hdc_load_thread(th, co, a);
			if (n == 10)
				hdc_simd_move_thread();
			else
				hdc_move_thread(th, co);
			for (int p = 0; p < n; p++)
				val[p] = (uint16_t)(LB + x[g * 10 + p]);
			fill(n, th, co, a, val);
			hdc_load_thread(th, co, a);
			if (n == 10)
				hdc_simd_xor_thread();
			else
				hdc_xor_thread(th, co);
		}
		else
		{
			// base vector of the channel and vector of the level, both rotated by the time step
			for (int p = 0; p < n; p++)
				val[p] = (uint16_t)((g * 10 + p) % F);
			fill(n, th, co, a, val);
			hdc_load_thread(th, co, a);
			for (int p = 0; p < 10; p++)
				if (p < n)
					hdc_permute((uint16_t)((g * 10 + p) / F));
				else
					hdc_nop();
			if (n == 10)
				hdc_simd_pmove_thread();
			else
				hdc_pmove_thread(th, co);
			for (int p = 0; p < n; p++)
				val[p] = (uint16_t)(LB + x[g * 10 + p]);
			fill(n, th, co, a, val);
			hdc_load_thread(th, co, a);
			for (int p = 0; p < 10; p++)
				if (p < n)
					hdc_permute((uint16_t)((g * 10 + p) / F));
				else
					hdc_nop();
			if (n == 10)
				hdc_simd_pxor_thread();
			else
				hdc_pxor_thread(th, co);
		}
		if (n == 10)
			hdc_simd_store_thread();
		else
			hdc_store_thread(th, co);
	}
	hdc_last();
}

typedef struct
{
	double build, run, search;
} ta_t;

// n samples one after another. capture: all results. cv: class vectors for the search (or NULL).
static void legacy_set(const v5_t *v, const uint8_t *x, unsigned n, uint32_t *capture, const uint32_t *cv, int C, uint8_t *pred, ta_t *t)
{
	for (unsigned s = 0; s < n; s++)
	{
		const double t0 = now();
		legacy_build(v, x + (size_t)s * (size_t)v->E);
		const double t1 = now();
		hdc_compute();
		const uint32_t *r = v5_results(1);
		hdc_finish();
		const double t2 = now();
		t->build += t1 - t0;
		t->run += t2 - t1;
		if (cv)
		{
			pred[s] = nearest(r, cv, C);
			t->search += now() - t2;
		}
		if (capture)
		{
			memcpy(capture + (size_t)s * V5_W, r, V5_BYTES);
		}
	}
}

static void put(const char *name, int bits, int items, unsigned n, const char *q, const double *v, int reps)
{
	printf("[csv] %s,%d,%d,%u,%s,%.4f,%.4f\n", name, bits, items, n, q, median(v, reps), minimum(v, reps));
}

int main(int argc, char **argv)
{
	if (argc < 2)
	{
		v5_fail("usage: hdc_cmp14 <data file> [item memory entries] [repetitions] [samples, 0 = all]");
	}
	const int items = argc > 2 ? atoi(argv[2]) : 1024;
	const int reps = argc > 3 ? atoi(argv[3]) : 5;
	ds_t d;
	memset(&d, 0, sizeof d);
	ds_load(&d, argv[1]);
	unsigned nlim = argc > 4 ? (unsigned)atoi(argv[4]) : 0;
	if (reps < 1 || reps > 64)
	{
		v5_fail("1 to 64 repetitions");
	}
	// with a limit, the first samples of the train set and of the test set are used
	if (nlim && nlim < d.ntr)
		d.ntr = nlim;
	if (nlim && nlim < d.nte)
		d.nte = nlim;
	const unsigned ntot = d.ntr + d.nte;
	const unsigned B = HDC_RESULT_MAX < 4096 ? HDC_RESULT_MAX : 4096, K = (unsigned)(items / 10) * 10;

	v5_t v;
	v5_init(&v, items, d.F, d.T, d.L, 20261212u);
	uint32_t *ref = malloc((size_t)ntot * V5_BYTES), *cap = malloc((size_t)ntot * V5_BYTES), *cv = calloc((size_t)d.C, V5_BYTES);
	uint32_t *encbuf = malloc((size_t)(d.ntr + 1) * V5_BYTES);
	unsigned *order = malloc(sizeof(unsigned) * (d.ntr + 1));
	uint8_t *pred = malloc(d.nte + 1), *pred_a = malloc(d.nte + 1);
	uint8_t *xall = malloc((size_t)ntot * (size_t)d.E);
	if (!ref || !cap || !cv || !encbuf || !order || !pred || !pred_a || !xall)
	{
		v5_fail("out of memory");
	}
	memcpy(xall, d.xtr, (size_t)d.ntr * (size_t)d.E);
	memcpy(xall + (size_t)d.ntr * (size_t)d.E, d.xte, (size_t)d.nte * (size_t)d.E);
	for (unsigned s = 0; s < ntot; s++)
	{
		v5_sw_encode(&v, xall + (size_t)s * (size_t)d.E, ref + (size_t)s * V5_W);
	}
	printf("== hdc_cmp14: %s: %d features, %d time steps, %d levels, %d classes, %u samples, %d bits, item memory %d entries, %d repetitions\n", d.name, d.F,
		   d.T, d.L, d.C, ntot, V5_N, items, reps);

	hdc_setup();
	hdc_init(0);
	v5_im_load(&v);

	// ---- every result of the three ways against the software model (not timed)
	unsigned wrong[3] = {0, 0, 0};
	ta_t ta;
	tm_t tm;
	memset(&ta, 0, sizeof ta);
	legacy_set(&v, xall, ntot, cap, NULL, 0, NULL, &ta);
	for (unsigned s = 0; s < ntot; s++)
		wrong[0] += v5_differ(cap + (size_t)s * V5_W, ref + (size_t)s * V5_W);
	for (int w = 1; w <= 2; w++)
	{
		memset(&tm, 0, sizeof tm);
		encode_set(&v, xall, NULL, ntot, w == 1 ? 1 : B, cap, &tm);
		for (unsigned s = 0; s < ntot; s++)
			wrong[w] += v5_differ(cap + (size_t)s * V5_W, ref + (size_t)s * V5_W);
	}
#ifdef HDC_STUB
	const int stub = 1;
#else
	const int stub = 0;
#endif
	printf("results that differ from the software model: A %u, B %u, C %u of %u%s\n", wrong[0], wrong[1], wrong[2], ntot, stub ? " (no hardware: not counted)" : "");

	// class vectors for the search (learned once with the sequencer, as in hdc_bench)
	memset(&tm, 0, sizeof tm);
	train_all(&v, &d, B, K, cv, encbuf, order, &tm);

	// ---- times
	static double q[12][64];
	unsigned pred_diff = 0;
	for (int r = 0; r < reps; r++)
	{
		// A: encoding of all samples, then inference of the test samples
		memset(&ta, 0, sizeof ta);
		legacy_set(&v, xall, ntot, NULL, NULL, 0, NULL, &ta);
		q[0][r] = ta.build * 1e6 / ntot;
		q[1][r] = ta.run * 1e6 / ntot;
		q[2][r] = (ta.build + ta.run) * 1e6 / ntot;
		memset(&ta, 0, sizeof ta);
		legacy_set(&v, d.xte, d.nte, NULL, cv, d.C, pred_a, &ta);
		q[3][r] = (ta.build + ta.run + ta.search) * 1e6 / d.nte;
		// B and C: encoding of all samples, then inference of the test samples
		for (int w = 1; w <= 2; w++)
		{
			const unsigned b = w == 1 ? 1 : B;
			memset(&tm, 0, sizeof tm);
			encode_set(&v, xall, NULL, ntot, b, NULL, &tm);
			q[4 + (w - 1) * 2][r] = tm_sum(&tm) * 1e6 / ntot;
			memset(&tm, 0, sizeof tm);
			infer_all(&v, &d, b, cv, pred, &tm);
			q[5 + (w - 1) * 2][r] = tm_sum(&tm) * 1e6 / d.nte;
			for (unsigned s = 0; s < d.nte; s++)
				pred_diff += pred[s] != pred_a[s];
		}
	}
	printf("classes found with A that differ from those with B or C: %u%s; transfers with a wrong length: %u\n", pred_diff, stub ? " (no hardware: not counted)" : "",
		   short_transfers);
	static const char *const qn[8] = {"A_build", "A_transfer_hpu", "A_encoding", "A_inference", "B_encoding", "B_inference", "C_encoding", "C_inference"};
	printf("median of %d repetitions, microseconds for each sample:\n", reps);
	printf("  A  CPU builds the signals, one execution for each sample: encoding %8.3f (build %.3f, transfer and HPU %.3f), inference %8.3f\n", median(q[2], reps),
		   median(q[0], reps), median(q[1], reps), median(q[3], reps));
	printf("  B  sequencer, one transfer for each sample:               encoding %8.3f, inference %8.3f\n", median(q[4], reps), median(q[5], reps));
	printf("  C  sequencer, %4u samples in one transfer:                encoding %8.3f, inference %8.3f\n", B, median(q[6], reps), median(q[7], reps));
	for (int i = 0; i < 8; i++)
	{
		put(d.name, V5_N, items, ntot, qn[i], q[i], reps);
	}
	const int bad = !stub && (wrong[0] || wrong[1] || wrong[2] || pred_diff || short_transfers);
	printf("RESULT %s\n", stub ? "no hardware" : bad ? "FAIL" : "PASS");
	return bad;
}
