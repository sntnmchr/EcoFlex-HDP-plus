// EcoFlex-HDP, RTL v0.5: self-test of the result stream (EMIT), the keep bit and
// the counter width, against a software model.
//
// usage: hpu_selftest_v05 [items [counter width [max results]]]
//   items          item memory entries of the bitstream (512 or 1024; default 1024)
//   counter width  expected width of the bound counters (0: only report it)
//   max results    size of the largest transfer test (default: the whole receive buffer,
//                  4096 results with 1024 bits)
// The vector size is set when compiling (-DHDC_DIM=256, 512 or 1024).
// Exit code 0: all tests passed.
#include "hdc_v05.h"

static int tests, failed;

static void report(const char *name, int ok, const char *detail)
{
	tests++;
	if (!ok)
	{
		failed++;
	}
	printf("%-4s %s%s%s\n", ok ? "PASS" : "FAIL", name, detail[0] ? ": " : "", detail);
	fflush(stdout);
}

// Encode ns random samples in one transfer and compare every result with the model.
static void test_encode(const char *name, int items, int F, int T, int L, unsigned ns, uint32_t seed)
{
	v5_t v;
	char detail[160];
	v5_init(&v, items, F, T, L, seed);
	uint8_t *x = malloc((size_t)ns * (size_t)v.E);
	for (size_t i = 0; i < (size_t)ns * (size_t)v.E; i++)
	{
		x[i] = (uint8_t)(v5_rand() % (uint32_t)L);
	}
	v5_im_load(&v);
	v5_prog_for(&v, ns);
	for (unsigned s = 0; s < ns; s++)
	{
		v5_put_sample(&v, s, x + (size_t)s * (size_t)v.E);
	}
	const unsigned got = v5_encode_run(&v, ns, 0);
	const uint32_t *r = v5_results(ns);
	unsigned wrong = 0, first_wrong = 0;
	for (unsigned s = 0; s < ns; s++)
	{
		uint32_t e[V5_W];
		v5_sw_encode(&v, x + (size_t)s * (size_t)v.E, e);
		if (v5_differ(e, r + (size_t)s * V5_W))
		{
			if (!wrong)
			{
				first_wrong = s;
			}
			wrong++;
		}
	}
	snprintf(detail, sizeof detail, "%d features, %d time steps, %d levels, %u samples, %u bytes received, %u wrong%s",
			 F, T, L, ns, got, wrong, wrong ? " (first wrong sample in the next line)" : "");
	report(name, wrong == 0 && got == ns * (unsigned)V5_BYTES, detail);
	if (wrong)
	{
		printf("     sample %u: word 0 is %08x\n", first_wrong, (unsigned)r[(size_t)first_wrong * V5_W]);
	}
	free(x);
	free(v.im);
	free(v.tmpl);
	free(v.lvl_at);
}

// n copies of one vector are bundled; the result must be that vector.
// Returns 1 if it is. The item memory holds copies of it; keep holds the counters between runs.
static int bundle_same(v5_t *v, const uint32_t *vec, unsigned n, unsigned copies)
{
	unsigned left = n;
	while (left)
	{
		const unsigned nn = left < copies ? left : copies;
		left -= nn;
		hdc_ctrl(HDC_CTRL_KEEP);
		v5_bundle_run(v, nn, left == 0);
	}
	return !v5_differ(vec, v5_results(1));
}

int main(int argc, char **argv)
{
	const int items = argc > 1 ? atoi(argv[1]) : 1024;
	const int cw_expected = argc > 2 ? atoi(argv[2]) : 0;
	const unsigned max_results = argc > 3 ? (unsigned)atoi(argv[3]) : HDC_RESULT_MAX;
	char detail[200];

	hdc_setup();
	hdc_init(0);
	printf("EcoFlex-HDP v0.5 self-test: %d bits, item memory %d entries, receive buffer %u results\n", V5_N, items, (unsigned)HDC_RESULT_MAX);

	// V1: control register, keep bit
	hdc_ctrl(HDC_CTRL_KEEP);
	const unsigned c8 = (unsigned)hdc_ctrl_read();
	hdc_ctrl(0);
	const unsigned c0 = (unsigned)hdc_ctrl_read();
	snprintf(detail, sizeof detail, "read %x after writing 8, %x after writing 0", c8, c0);
	report("V1 keep bit of the control register", c8 == 8 && c0 == 0, detail);

	// V2 to V5: one result per sample, many samples in one transfer
	test_encode("V2 record-based, one group and a rest", items, 21, 0, 8, 5, 11);
	test_encode("V3 record-based, many features", items, 561 < items - 16 ? 561 : items - 16, 0, 16, 40, 12);
	test_encode("V4 temporal, 4 features x 3 time steps", items, 4, 3, 21, 7, 13);
	test_encode("V5 temporal, 7 features x 5 time steps (inner loop)", items, 7, 5, 9, 6, 14);
	test_encode("V6 record-based, a single sample", items, 21, 0, 8, 1, 15);

	// V7: the largest transfer (the whole receive buffer)
	test_encode("V7 record-based, the largest transfer", items, 21, 0, 8, max_results, 16);

	// V8, V9: class training with the keep bit, vectors taken from the receive buffer
	{
		v5_t v;
		const unsigned n = 25;
		v5_init(&v, items, 21, 0, 8, 17);
		uint8_t *x = malloc((size_t)n * 21);
		uint32_t *enc = malloc((size_t)n * V5_BYTES);
		uint32_t want[V5_W], last5[V5_W];
		for (unsigned i = 0; i < n * 21; i++)
		{
			x[i] = (uint8_t)(v5_rand() % 8);
		}
		for (unsigned s = 0; s < n; s++)
		{
			v5_sw_encode(&v, x + s * 21, enc + (size_t)s * V5_W);
		}
		v5_sw_bundle(enc, n, want);
		v5_sw_bundle(enc + 20 * V5_W, 5, last5);

		v5_im_load(&v);
		v5_prog_for(&v, n);
		for (unsigned s = 0; s < n; s++)
		{
			v5_put_sample(&v, s, x + s * 21);
		}
		v5_encode_run(&v, n, 0);
		v5_train_from_results(&v, 0, n, 10);
		report("V8 class training, 25 vectors in chunks of 10 with keep", !v5_differ(want, v5_results(1)), "");

		// the same without keep between the chunks: only the last chunk (5 vectors) counts
		v5_im_restore(&v);
		v5_prog_for(&v, n);
		for (unsigned s = 0; s < n; s++)
		{
			v5_put_sample(&v, s, x + s * 21);
		}
		v5_encode_run(&v, n, 0);
		for (unsigned done = 0; done < n; done += 10)
		{
			const unsigned nn = n - done < 10 ? n - done : 10;
			hdc_items_from_results(done, nn, 1);
			v5_bundle_run(&v, nn, done + nn >= n);
			hdc_ctrl(0); // counters cleared here
		}
		report("V9 without keep the counters are cleared between chunks", !v5_differ(last5, v5_results(1)), "");

		// V10: class training with the vectors in ordinary memory
		v5_train_from_memory(&v, enc, n, 7);
		report("V10 class training, vectors from ordinary memory, chunks of 7", !v5_differ(want, v5_results(1)), "");

		// V11: encoding still works after the item memory is put back
		v5_im_restore(&v);
		v5_prog_for(&v, 3);
		for (unsigned s = 0; s < 3; s++)
		{
			v5_put_sample(&v, s, x + s * 21);
		}
		v5_encode_run(&v, 3, 0);
		unsigned wrong = 0;
		for (unsigned s = 0; s < 3; s++)
		{
			wrong += v5_differ(enc + (size_t)s * V5_W, v5_results(3) + (size_t)s * V5_W);
		}
		report("V11 encoding after the item memory is put back", wrong == 0, "");

		// V12: counter width. n copies of a vector give the vector as long as
		// n <= 2^(width - 1) - 1.
		const unsigned copies = items >= 1000 ? 1000 : 500;
		uint32_t *same = malloc((size_t)copies * V5_BYTES);
		for (unsigned i = 0; i < copies; i++)
		{
			memcpy(same + (size_t)i * V5_W, enc, V5_BYTES);
		}
		memcpy(hdc_src_bytes(V5_STAGE), same, (size_t)copies * V5_BYTES);
		hdc_items_send(V5_STAGE, copies, 0);
		{
			const int ok2047 = bundle_same(&v, enc, 2047, copies), ok2048 = bundle_same(&v, enc, 2048, copies);
			const int ok32767 = bundle_same(&v, enc, 32767, copies), ok32768 = bundle_same(&v, enc, 32768, copies);
			const int cw = !ok2047 ? -1 : !ok2048 ? 12 : !ok32767 ? -1 : !ok32768 ? 16 : 17;
			snprintf(detail, sizeof detail, "2047 %s, 2048 %s, 32767 %s, 32768 %s -> counter width %s", ok2047 ? "ok" : "wrong",
					 ok2048 ? "ok" : "wrong", ok32767 ? "ok" : "wrong", ok32768 ? "ok" : "wrong",
					 cw == 12 ? "12" : cw == 16 ? "16" : cw == 17 ? "17 or more" : "unknown");
			report("V12 counter width", cw > 0 && (cw_expected == 0 || (cw_expected >= 17 ? cw == 17 : cw == cw_expected)), detail);
		}
		free(same);
		free(x);
		free(enc);
	}

	hdc_ctrl(0);
	printf("%s: %d of %d tests passed\n", failed ? "FAILED" : "ALL PASS", tests - failed, tests);
	return failed ? 1 : 0;
}
