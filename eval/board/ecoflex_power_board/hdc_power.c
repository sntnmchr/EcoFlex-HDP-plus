// hdc_power: keeps one load on the board until it is stopped, so that a power meter can be read.
//
//   hdc_power idle <seconds>
//   hdc_power sw   <seconds> <data file> [item memory entries]
//   hdc_power hw   <seconds> <data file> [item memory entries]
//
// idle: nothing runs (the program sleeps).
// sw:   this CPU encodes the samples of the data file in software, one after another.
// hw:   learning with all train samples, then inference of all test samples, again and
//       again, with the functions of hdc_bench (train_all, infer_all; 4096 samples in
//       one transfer). The HPU encodes and bundles; the CPU searches the nearest class.
// The load ends after <seconds>, or earlier with SIGTERM or SIGINT; the pass that is
// running is finished first. One line is printed at the end:
//   POWER hw <name> seconds=.. passes=.. samples=.. learn_us=.. infer_us=.. check=ok
// learn_us and infer_us are the times for each sample in these passes.
// sw prints us=.. for each encoded sample.
#include <signal.h>
#define main hdc_bench_main
#include "hdc_bench.c"
#undef main

static volatile sig_atomic_t stop_now;
static void on_signal(int s)
{
	(void)s;
	stop_now = 1;
}

int main(int argc, char **argv)
{
	if (argc < 3)
	{
		v5_fail("usage: hdc_power idle|sw|hw <seconds> [data file] [item memory entries]");
	}
	const char *mode = argv[1];
	const double secs = atof(argv[2]);
	if (secs <= 0 || secs > 3600)
	{
		v5_fail("the time is 1 to 3600 seconds");
	}
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	if (!strcmp(mode, "idle"))
	{
		const double t0 = now();
		while (!stop_now && now() - t0 < secs)
		{
			usleep(100000);
		}
		printf("POWER idle - seconds=%.1f\n", now() - t0);
		return 0;
	}
	if (strcmp(mode, "sw") && strcmp(mode, "hw"))
	{
		v5_fail("the mode is idle, sw or hw");
	}
	if (argc < 4)
	{
		v5_fail("sw and hw need a data file");
	}
	const int items = argc > 4 ? atoi(argv[4]) : 1024;
	ds_t d;
	memset(&d, 0, sizeof d);
	ds_load(&d, argv[3]);
	v5_t v;
	v5_init(&v, items, d.F, d.T, d.L, 20261212u);
	uint32_t first_ref[V5_W];
	v5_sw_encode(&v, d.xtr, first_ref);

	if (!strcmp(mode, "sw"))
	{
		static uint32_t out[V5_W];
		volatile uint32_t sink = 0;
		unsigned long done = 0;
		const unsigned ntot = d.ntr + d.nte;
		const double t0 = now();
		while (!stop_now && now() - t0 < secs)
		{
			for (int k = 0; k < 8; k++, done++)
			{
				const unsigned s = (unsigned)(done % ntot);
				v5_sw_encode(&v, s < d.ntr ? d.xtr + (size_t)s * (size_t)d.E : d.xte + (size_t)(s - d.ntr) * (size_t)d.E, out);
				sink ^= out[0];
			}
		}
		const double el = now() - t0;
		printf("POWER sw %s seconds=%.1f samples=%lu us=%.3f\n", d.name, el, done, el * 1e6 / (double)done);
		return 0;
	}

	const unsigned B = HDC_RESULT_MAX < 4096 ? HDC_RESULT_MAX : 4096, K = (unsigned)(items / 10) * 10;
	if (B * v.bytes_per_sample + 4 > hdc_seq_data_max())
	{
		v5_fail("a batch does not fit into the send buffer");
	}
	uint32_t *cv = calloc((size_t)d.C, V5_BYTES), *cv0 = calloc((size_t)d.C, V5_BYTES), *encbuf = malloc((size_t)(d.ntr + 1) * V5_BYTES);
	unsigned *order = malloc(sizeof(unsigned) * (d.ntr + 1));
	uint8_t *pred = malloc(d.nte + 1), *pred0 = malloc(d.nte + 1);
	if (!cv || !cv0 || !encbuf || !order || !pred || !pred0)
	{
		v5_fail("out of memory");
	}
	hdc_setup();
	hdc_init(0);
	v5_im_load(&v);

	// before the load: the first train sample against the software model
	const char *check = "ok";
	{
		tm_t t;
		uint32_t got[V5_W];
		memset(&t, 0, sizeof t);
		encode_set(&v, d.xtr, NULL, 1, B, got, &t);
		if (v5_differ(got, first_ref))
		{
			check = "FIRST_SAMPLE_DIFFERS";
		}
	}
	tm_t tt, ti;
	memset(&tt, 0, sizeof tt);
	memset(&ti, 0, sizeof ti);
	unsigned long passes = 0;
	unsigned changed = 0;
	const double t0 = now();
	while (!stop_now && now() - t0 < secs)
	{
		train_all(&v, &d, B, K, cv, encbuf, order, &tt);
		infer_all(&v, &d, B, cv, pred, &ti);
		if (passes == 0)
		{
			memcpy(cv0, cv, (size_t)d.C * V5_BYTES);
			memcpy(pred0, pred, d.nte);
		}
		else if (memcmp(cv0, cv, (size_t)d.C * V5_BYTES) || memcmp(pred0, pred, d.nte))
		{
			changed++; // every pass must give the class vectors and classes of the first pass
		}
		passes++;
	}
	const double el = now() - t0;
	unsigned correct = 0;
	for (unsigned s = 0; s < d.nte; s++)
	{
		correct += pred0[s] == d.yte[s];
	}
#ifdef HDC_STUB
	check = "no_hardware";
#else
	if (short_transfers)
	{
		check = "SHORT_TRANSFER";
	}
	else if (changed)
	{
		check = "RESULTS_CHANGED";
	}
#endif
	printf("POWER hw %s seconds=%.1f passes=%lu samples=%lu learn_us=%.3f infer_us=%.3f accuracy=%.2f check=%s\n", d.name, el, passes,
		   passes * (unsigned long)(d.ntr + d.nte), passes ? tm_sum(&tt) * 1e6 / ((double)passes * d.ntr) : 0.0,
		   passes ? tm_sum(&ti) * 1e6 / ((double)passes * d.nte) : 0.0, 100.0 * correct / d.nte, check);
	return strcmp(check, "ok") && strcmp(check, "no_hardware") ? 1 : 0;
}
