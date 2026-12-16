// EcoFlex-HDP, RTL v0.5: time per sample of encoding, training and inference,
// for tasks of the shape used with the HDCU (CARDIO, EMG, UCIHAR).
//
//   encoding   the samples go to the HPU in batches; one result per sample
//   training   encoding, then the encoded vectors of each class are bundled
//              on the HPU (the vectors go from the receive buffer back into
//              the item memory, the keep bit holds the counters)
//   inference  encoding, then the nearest class vector is searched on the CPU
//
// Every result of the HPU is compared with a software model on the CPU.
//
// usage: hdc_bench [-s cardio|emg|ucihar] [-d file] [-n name] [-f F] [-t T] [-l L] [-c C]
//                  [-a train samples] [-b test samples] [-i items] [-w counter width]
//                  [-B batch] [-K chunk] [-r repetitions] [-q] [-m item memory] [-C class vectors]
//   -s  synthetic data of the shape of a task        -d  data file (see below)
//   -i  item memory entries of the bitstream (512 or 1024, default 1024)
//   -w  width of the bound counters of the bitstream (default 16)
//   -B  samples per transfer (default 4096; at most the results that fit into the receive
//       buffer: 4096 with 1024 bits, 8192 with 512 bits, 16384 with 256 bits)
//   -K  vectors per training chunk (default: item memory entries, rounded down to 10)
//   -q  no batch size sweep
//   -m  item memory image to use in place of the random one: as many items as the bitstream
//       has (-i), each of HDC_DIM / 32 words; feature vectors from item 0, level vectors in
//       the last L items (the layout of v5_init). For vectors trained on a PC.
//   -C  class vectors trained together with that item memory (C vectors of HDC_DIM / 32
//       words). The accuracy with them is reported next to the accuracy with the class
//       vectors that the HPU makes by one-pass training.
//
// Data file (little endian): "HDCDATA1", then the 32-bit numbers F, T, L, C,
// train samples, test samples, then 32 bytes with the name, then the train labels
// (one byte each), the train samples (E level bytes each), the test labels and the
// test samples. E = F * max(T, 1); element j is feature j % F of time step j / F.
#include <time.h>
#include <unistd.h>
#include "hdc_v05.h"
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define HAM_KIND "NEON"
#else
#define HAM_KIND "popcount"
#endif

typedef struct
{
	char name[33];
	int F, T, L, C, E;
	unsigned ntr, nte;
	uint8_t *ytr, *xtr, *yte, *xte;
} ds_t;

typedef struct
{
	double prog, prep, run, load, bundle, restore, read, search, sort;
} tm_t;

static double now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static double tm_sum(const tm_t *t)
{
	return t->prog + t->prep + t->run + t->load + t->bundle + t->restore + t->read + t->search + t->sort;
}

static inline unsigned ham(const uint32_t *a, const uint32_t *b)
{
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
	const uint8_t *pa = (const uint8_t *)a, *pb = (const uint8_t *)b;
	uint8x16_t acc = vdupq_n_u8(0);
	for (int i = 0; i < V5_BYTES; i += 16)
	{
		acc = vaddq_u8(acc, vcntq_u8(veorq_u8(vld1q_u8(pa + i), vld1q_u8(pb + i))));
	}
	const uint64x2_t s = vpaddlq_u32(vpaddlq_u16(vpaddlq_u8(acc)));
	return (unsigned)(vgetq_lane_u64(s, 0) + vgetq_lane_u64(s, 1));
#else
	unsigned n = 0;
	for (int w = 0; w < V5_W; w++)
	{
		n += (unsigned)__builtin_popcount(a[w] ^ b[w]);
	}
	return n;
#endif
}

static inline uint8_t nearest(const uint32_t *q, const uint32_t *cv, int C)
{
	unsigned best = ham(q, cv);
	int at = 0;
	for (int c = 1; c < C; c++)
	{
		const unsigned d = ham(q, cv + (size_t)c * V5_W);
		if (d < best)
		{
			best = d;
			at = c;
		}
	}
	return (uint8_t)at;
}

// ---- files with vectors -----------------------------------------------------------
static void read_exact(const char *path, void *to, size_t bytes, const char *what)
{
	FILE *f = fopen(path, "rb");
	if (!f)
	{
		perror(path);
		exit(2);
	}
	if (fread(to, 1, bytes, f) != bytes || fgetc(f) != EOF)
	{
		fprintf(stderr, "ERROR: %s: %s must have exactly %zu bytes (%d bits per vector)\n", path, what, bytes, V5_N);
		exit(2);
	}
	fclose(f);
}

// ---- data ----------------------------------------------------------------------
static void ds_alloc(ds_t *d)
{
	d->E = d->T > 0 ? d->F * d->T : d->F;
	d->ytr = malloc(d->ntr + 1);
	d->yte = malloc(d->nte + 1);
	d->xtr = malloc((size_t)d->ntr * (size_t)d->E + 1);
	d->xte = malloc((size_t)d->nte * (size_t)d->E + 1);
	if (!d->ytr || !d->yte || !d->xtr || !d->xte)
		v5_fail("out of memory for the data");
}

// Each class has a random level per element; a sample takes that level with a
// change of -1, 0 or +1, and 30 % of its elements are random.
static void ds_synth(ds_t *d, uint32_t seed)
{
	ds_alloc(d);
	v5_rng_state = seed;
	uint8_t *proto = malloc((size_t)d->C * (size_t)d->E);
	for (size_t i = 0; i < (size_t)d->C * (size_t)d->E; i++)
	{
		proto[i] = (uint8_t)(v5_rand() % (uint32_t)d->L);
	}
	for (int part = 0; part < 2; part++)
	{
		const unsigned n = part ? d->nte : d->ntr;
		uint8_t *y = part ? d->yte : d->ytr, *x = part ? d->xte : d->xtr;
		for (unsigned s = 0; s < n; s++)
		{
			const int c = (int)(v5_rand() % (uint32_t)d->C);
			y[s] = (uint8_t)c;
			for (int j = 0; j < d->E; j++)
			{
				const uint32_t r = v5_rand();
				int q;
				if (r % 100 < 30)
				{
					q = (int)((r >> 8) % (uint32_t)d->L);
				}
				else
				{
					q = proto[(size_t)c * (size_t)d->E + (size_t)j] + (int)((r >> 8) % 3) - 1;
					q = q < 0 ? 0 : q >= d->L ? d->L - 1 : q;
				}
				x[(size_t)s * (size_t)d->E + (size_t)j] = (uint8_t)q;
			}
		}
	}
	free(proto);
}

static void ds_load(ds_t *d, const char *path)
{
	FILE *f = fopen(path, "rb");
	uint32_t h[6];
	char magic[8];
	if (!f)
	{
		perror(path);
		exit(2);
	}
	if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "HDCDATA1", 8) || fread(h, 4, 6, f) != 6 || fread(d->name, 1, 32, f) != 32)
		v5_fail("the data file has no valid header");
	d->name[32] = 0;
	d->F = (int)h[0];
	d->T = (int)h[1];
	d->L = (int)h[2];
	d->C = (int)h[3];
	d->ntr = h[4];
	d->nte = h[5];
	if (d->F < 1 || d->F > 1024 || d->T < 0 || d->T > 256 || d->L < 1 || d->L > 256 || d->C < 1 || d->C > 256 || d->ntr > 10000000 || d->nte > 10000000)
		v5_fail("the data file has numbers out of range");
	ds_alloc(d);
	if (fread(d->ytr, 1, d->ntr, f) != d->ntr || fread(d->xtr, (size_t)d->E, d->ntr, f) != d->ntr ||
		fread(d->yte, 1, d->nte, f) != d->nte || fread(d->xte, (size_t)d->E, d->nte, f) != d->nte)
		v5_fail("the data file is too short");
	fclose(f);
	for (int part = 0; part < 2; part++)
	{
		const unsigned n = part ? d->nte : d->ntr;
		const uint8_t *y = part ? d->yte : d->ytr, *x = part ? d->xte : d->xtr;
		for (unsigned s = 0; s < n; s++)
		{
			if (y[s] >= d->C)
				v5_fail("the data file has a label out of range");
		}
		for (size_t i = 0; i < (size_t)n * (size_t)d->E; i++)
		{
			if (x[i] >= d->L)
				v5_fail("the data file has a level out of range");
		}
	}
}

// ---- HPU phases -----------------------------------------------------------------
static unsigned short_transfers; // transfers that returned fewer bytes than expected

// Encode n samples (x + idx[k] * E, or x + k * E without idx) in batches of at most B.
// capture: copy of all results (not timed).
static void encode_set(v5_t *v, const uint8_t *x, const unsigned *idx, unsigned n, unsigned B, uint32_t *capture, tm_t *tm)
{
	for (unsigned done = 0; done < n; done += B)
	{
		const unsigned nb = n - done < B ? n - done : B;
		const double t0 = now();
		v5_prog_for(v, nb);
		const double t1 = now();
		for (unsigned s = 0; s < nb; s++)
		{
			v5_put_sample(v, s, x + (size_t)(idx ? idx[done + s] : done + s) * (size_t)v->E);
		}
		const double t2 = now();
		const unsigned got = v5_encode_run(v, nb, 0);
		const double t3 = now();
		tm->prog += t1 - t0;
		tm->prep += t2 - t1;
		tm->run += t3 - t2;
		if (got != nb * (unsigned)V5_BYTES)
		{
			short_transfers++;
		}
		if (capture)
		{
			memcpy(capture + (size_t)done * V5_W, v5_results(nb), (size_t)nb * V5_BYTES);
		}
	}
}

// One class: bundle its n encoded vectors. They are results first .. first + n - 1 of
// the receive buffer, or, with vecs, in ordinary memory. The class vector is read
// from result 0.
static void train_class(v5_t *v, const uint32_t *vecs, unsigned first, unsigned n, unsigned K, uint32_t *cv, tm_t *tm)
{
	for (unsigned done = 0; done < n; done += K)
	{
		const unsigned nn = n - done < K ? n - done : K;
		const double t0 = now();
		if (vecs)
		{
			memcpy(hdc_src_bytes(V5_STAGE), vecs + (size_t)done * V5_W, (size_t)nn * V5_BYTES);
			hdc_items_send(V5_STAGE, nn, 1);
		}
		else
		{
			hdc_items_from_results(first + done, nn, 1);
		}
		const double t1 = now();
		const unsigned got = v5_bundle_run(v, nn, done + nn >= n);
		const double t2 = now();
		tm->load += t1 - t0;
		tm->bundle += t2 - t1;
		if (done + nn >= n && got != (unsigned)V5_BYTES)
		{
			short_transfers++;
		}
	}
	const double t3 = now();
	memcpy(cv, v5_results(1), V5_BYTES);
	tm->read += now() - t3;
}

static void restore_items(v5_t *v, tm_t *tm)
{
	const double t0 = now();
	v5_im_restore(v);
	tm->restore += now() - t0;
}

// The train samples are put in the order of their classes. Classes that fit
// together into the receive buffer are encoded in one transfer; then each class
// is bundled from the receive buffer. The item memory is put back once per group.
static void train_all(v5_t *v, const ds_t *d, unsigned B, unsigned K, uint32_t *cv, uint32_t *encbuf, unsigned *order, tm_t *tm)
{
	unsigned start[257];
	const double t0 = now();
	memset(start, 0, sizeof start);
	for (unsigned s = 0; s < d->ntr; s++)
	{
		start[d->ytr[s] + 1]++;
	}
	for (int c = 0; c < d->C; c++)
	{
		start[c + 1] += start[c];
	}
	{
		unsigned fill[256];
		memcpy(fill, start, sizeof fill);
		for (unsigned s = 0; s < d->ntr; s++)
		{
			order[fill[d->ytr[s]]++] = s;
		}
	}
	tm->sort += now() - t0;
	int c = 0;
	while (c < d->C)
	{
		const unsigned n = start[c + 1] - start[c];
		if (n > B)
		{
			// the class does not fit into the receive buffer: keep its encoded vectors in ordinary memory
			for (unsigned done = 0; done < n; done += B)
			{
				const unsigned nb = n - done < B ? n - done : B;
				encode_set(v, d->xtr, order + start[c] + done, nb, B, NULL, tm);
				const double t1 = now();
				memcpy(encbuf + (size_t)done * V5_W, v5_results(nb), (size_t)nb * V5_BYTES);
				tm->read += now() - t1;
			}
			train_class(v, encbuf, 0, n, K, cv + (size_t)c * V5_W, tm);
			restore_items(v, tm);
			c++;
			continue;
		}
		int c1 = c;
		while (c1 < d->C && start[c1 + 1] - start[c] <= B)
		{
			c1++;
		}
		const unsigned tot = start[c1] - start[c];
		if (tot)
		{
			encode_set(v, d->xtr, order + start[c], tot, B, NULL, tm);
		}
		for (int k = c; k < c1; k++)
		{
			const unsigned nk = start[k + 1] - start[k];
			if (nk == 0)
			{
				memset(cv + (size_t)k * V5_W, 0, V5_BYTES);
				continue;
			}
			train_class(v, NULL, start[k] - start[c], nk, K, cv + (size_t)k * V5_W, tm);
		}
		restore_items(v, tm);
		c = c1;
	}
}

static void infer_all(v5_t *v, const ds_t *d, unsigned B, const uint32_t *cv, uint8_t *pred, tm_t *tm)
{
	for (unsigned done = 0; done < d->nte; done += B)
	{
		const unsigned nb = d->nte - done < B ? d->nte - done : B;
		encode_set(v, d->xte + (size_t)done * (size_t)d->E, NULL, nb, B, NULL, tm);
		const double t0 = now();
		const uint32_t *r = v5_results(nb);
		for (unsigned s = 0; s < nb; s++)
		{
			pred[done + s] = nearest(r + (size_t)s * V5_W, cv, d->C);
		}
		tm->search += now() - t0;
	}
}

// ---- statistics -------------------------------------------------------------------
static int cmp_double(const void *a, const void *b)
{
	const double x = *(const double *)a, y = *(const double *)b;
	return x < y ? -1 : x > y;
}

static double median(const double *v, int n)
{
	double t[64];
	memcpy(t, v, sizeof(double) * (size_t)n);
	qsort(t, (size_t)n, sizeof(double), cmp_double);
	return n % 2 ? t[n / 2] : 0.5 * (t[n / 2 - 1] + t[n / 2]);
}

static double minimum(const double *v, int n)
{
	double m = v[0];
	for (int i = 1; i < n; i++)
	{
		m = v[i] < m ? v[i] : m;
	}
	return m;
}

#define NQ 21
static const char *const qname[NQ] = {
	"enc_total", "enc_prog", "enc_prep", "enc_run",
	"train_total", "train_sort", "train_prog", "train_prep", "train_run", "train_load", "train_bundle", "train_read", "train_restore",
	"infer_total", "infer_prog", "infer_prep", "infer_run", "infer_search",
	"im_load_ms", "search_memory", "accuracy_pct"};

int main(int argc, char **argv)
{
	ds_t d;
	const char *file = NULL, *shape = NULL, *im_file = NULL, *cv_file = NULL;
	int items = 1024, cw = 16, reps = 5, sweep = 1, opt;
	unsigned B = HDC_RESULT_MAX < 4096 ? HDC_RESULT_MAX : 4096, K = 0;
	memset(&d, 0, sizeof d);
	d.F = 21, d.T = 0, d.L = 10, d.C = 3, d.ntr = 1700, d.nte = 426;
	strcpy(d.name, "custom");
	while ((opt = getopt(argc, argv, "s:d:n:f:t:l:c:a:b:i:w:B:K:r:qm:C:")) != -1)
	{
		switch (opt)
		{
		case 's':
			shape = optarg;
			if (!strcmp(shape, "cardio"))
				d.F = 21, d.T = 0, d.L = 10, d.C = 3, d.ntr = 1700, d.nte = 426;
			else if (!strcmp(shape, "emg"))
				d.F = 4, d.T = 3, d.L = 21, d.C = 5, d.ntr = 2000, d.nte = 500;
			else if (!strcmp(shape, "ucihar"))
				d.F = 561, d.T = 0, d.L = 16, d.C = 6, d.ntr = 7352, d.nte = 2947;
			else
				v5_fail("-s takes cardio, emg or ucihar");
			snprintf(d.name, sizeof d.name, "%s-shape", shape);
			break;
		case 'd': file = optarg; break;
		case 'n': snprintf(d.name, sizeof d.name, "%s", optarg); break;
		case 'f': d.F = atoi(optarg); break;
		case 't': d.T = atoi(optarg); break;
		case 'l': d.L = atoi(optarg); break;
		case 'c': d.C = atoi(optarg); break;
		case 'a': d.ntr = (unsigned)atoi(optarg); break;
		case 'b': d.nte = (unsigned)atoi(optarg); break;
		case 'i': items = atoi(optarg); break;
		case 'w': cw = atoi(optarg); break;
		case 'B': B = (unsigned)atoi(optarg); break;
		case 'K': K = (unsigned)atoi(optarg); break;
		case 'r': reps = atoi(optarg); break;
		case 'q': sweep = 0; break;
		case 'm': im_file = optarg; break;
		case 'C': cv_file = optarg; break;
		default: v5_fail("unknown option (the usage is at the top of hdc_bench.c)");
		}
	}
	if (file)
	{
		ds_load(&d, file);
	}
	else
	{
		if (d.C < 1 || d.C > 256 || d.ntr < 1 || d.nte < 1)
			v5_fail("classes 1 to 256, at least one train and one test sample");
		ds_synth(&d, 12345);
	}
	if (B < 1 || B > HDC_RESULT_MAX)
		v5_fail("-B takes 1 to the number of results that fit into the receive buffer (4096 with 1024 bits)");
	if (K == 0)
		K = (unsigned)(items / 10) * 10;
	if (K < 1 || K > (unsigned)items)
		v5_fail("-K takes 1 to the number of item memory entries");
	if (reps < 1 || reps > 64)
		v5_fail("-r takes 1 to 64");
	const unsigned limit = cw >= 31 ? 0x3FFFFFFFu : (1u << (cw - 1)) - 1;

	v5_t v;
	v5_init(&v, items, d.F, d.T, d.L, 20261212u);
	if (im_file)
	{
		read_exact(im_file, v.im, (size_t)items * V5_BYTES, "the item memory image");
	}
	uint32_t *cv_given = NULL;
	if (cv_file)
	{
		cv_given = malloc((size_t)d.C * V5_BYTES + 1);
		read_exact(cv_file, cv_given, (size_t)d.C * V5_BYTES, "the class vector file");
	}
	if ((unsigned)d.E > limit)
		v5_fail("a sample has more elements than the bound counters can count");
	const unsigned ntot = d.ntr + d.nte;
	unsigned bytes_max = B * v.bytes_per_sample;
	if (bytes_max + 4 > hdc_seq_data_max())
		v5_fail("a batch does not fit into the send buffer; use a smaller -B");

	printf("== hdc_bench: %s: %d features, %d time steps, %d levels, %d classes, train %u, test %u\n", d.name, d.F, d.T, d.L, d.C, d.ntr, d.nte);
	printf("   %d bits, item memory %d entries, counter width %d, batch %u, training chunk %u, %d repetitions, search with %s, data %s\n", V5_N, items, cw, B, K,
		   reps, HAM_KIND, file ? file : "synthetic");
	printf("   item memory: %s%s%s\n", im_file ? im_file : "random vectors", cv_file ? ", class vectors for comparison: " : "", cv_file ? cv_file : "");

	// ---- software model on this CPU ----
	uint32_t *ref = malloc((size_t)ntot * V5_BYTES), *cv_ref = calloc((size_t)d.C, V5_BYTES), *cv = calloc((size_t)d.C, V5_BYTES);
	uint32_t *cap = malloc((size_t)ntot * V5_BYTES), *encbuf = malloc((size_t)(d.ntr + 1) * V5_BYTES);
	unsigned *order = malloc(sizeof(unsigned) * (d.ntr + 1));
	uint8_t *pred_ref = malloc(d.nte + 1), *pred = malloc(d.nte + 1);
	if (!ref || !cv_ref || !cv || !cap || !encbuf || !order || !pred_ref || !pred)
		v5_fail("out of memory");
	double t0 = now();
	for (unsigned s = 0; s < d.ntr; s++)
	{
		v5_sw_encode(&v, d.xtr + (size_t)s * (size_t)d.E, ref + (size_t)s * V5_W);
	}
	for (unsigned s = 0; s < d.nte; s++)
	{
		v5_sw_encode(&v, d.xte + (size_t)s * (size_t)d.E, ref + (size_t)(d.ntr + s) * V5_W);
	}
	const double sw_enc = (now() - t0) / ntot * 1e6;
	t0 = now();
	unsigned class_max = 0;
	for (int c = 0; c < d.C; c++)
	{
		unsigned n = 0;
		for (unsigned s = 0; s < d.ntr; s++)
		{
			if (d.ytr[s] == c)
			{
				memcpy(encbuf + (size_t)n++ * V5_W, ref + (size_t)s * V5_W, V5_BYTES);
			}
		}
		if (n)
		{
			v5_sw_bundle(encbuf, n, cv_ref + (size_t)c * V5_W);
		}
		class_max = n > class_max ? n : class_max;
	}
	const double sw_bundle = (now() - t0) / d.ntr * 1e6;
	if (class_max > limit)
		v5_fail("a class has more train samples than the bound counters can count");
	unsigned correct = 0;
	t0 = now();
	for (unsigned s = 0; s < d.nte; s++)
	{
		pred_ref[s] = nearest(ref + (size_t)(d.ntr + s) * V5_W, cv_ref, d.C);
	}
	const double sw_search = (now() - t0) / d.nte * 1e6;
	for (unsigned s = 0; s < d.nte; s++)
	{
		correct += pred_ref[s] == d.yte[s];
	}
	const double accuracy = 100.0 * correct / d.nte;
	if (getenv("HDC_BENCH_CONFUSION"))
	{
		// rows: true class, columns: class found by the software model
		for (int c = 0; c < d.C; c++)
		{
			printf("  class %d:", c);
			for (int k = 0; k < d.C; k++)
			{
				unsigned n = 0;
				for (unsigned s = 0; s < d.nte; s++)
				{
					n += d.yte[s] == c && pred_ref[s] == k;
				}
				printf(" %6u", n);
			}
			printf("\n");
		}
	}
	printf("software model on this CPU: encoding %.2f us/sample, class training %.3f us/sample (copy and bundle), search %.3f us/sample, accuracy %.2f %%\n",
		   sw_enc, sw_bundle, sw_search, accuracy);
	fflush(stdout);

	// ---- HPU ----
	int bad = 0;
#ifdef HDC_STUB
	const int stub = 1;
#else
	const int stub = 0;
#endif
	hdc_setup();
	hdc_init(0);
	t0 = now();
	v5_im_load(&v);
	const double im_ms = (now() - t0) * 1e3;

	// every encoded result against the model (not timed)
	{
		tm_t tm;
		memset(&tm, 0, sizeof tm);
		encode_set(&v, d.xtr, NULL, d.ntr, B, cap, &tm);
		encode_set(&v, d.xte, NULL, d.nte, B, cap + (size_t)d.ntr * V5_W, &tm);
		unsigned wrong = 0, first = 0;
		for (unsigned s = 0; s < ntot; s++)
		{
			if (v5_differ(ref + (size_t)s * V5_W, cap + (size_t)s * V5_W))
			{
				if (!wrong)
				{
					first = s;
				}
				wrong++;
			}
		}
		printf("check of every encoded result: %u results, %u wrong", ntot, wrong);
		if (wrong)
		{
			printf(" (first wrong: sample %u, word 0 is %08x, the model has %08x)", first, (unsigned)cap[(size_t)first * V5_W], (unsigned)ref[(size_t)first * V5_W]);
		}
		printf("%s\n", stub ? " (no hardware: not counted)" : "");
		bad += !stub && wrong != 0;
	}
	double acc_given = -1.0;
	if (cv_given)
	{
		// cap still holds every result of the HPU, the test samples after the train samples
		unsigned ok_hpu = 0, ok_model = 0;
		for (unsigned s = 0; s < d.nte; s++)
		{
			ok_hpu += nearest(cap + (size_t)(d.ntr + s) * V5_W, cv_given, d.C) == d.yte[s];
			ok_model += nearest(ref + (size_t)(d.ntr + s) * V5_W, cv_given, d.C) == d.yte[s];
		}
		acc_given = 100.0 * ok_hpu / d.nte;
		printf("accuracy with the given class vectors: %.2f %% with the results of the HPU, %.2f %% with the software model%s\n", acc_given,
			   100.0 * ok_model / d.nte, stub ? " (no hardware: the first value is not meaningful)" : "");
	}

	static double q[NQ][64];
	for (int r = 0; r < reps; r++)
	{
		tm_t te, tt, ti;
		memset(&te, 0, sizeof te);
		memset(&tt, 0, sizeof tt);
		memset(&ti, 0, sizeof ti);
		encode_set(&v, d.xtr, NULL, d.ntr, B, NULL, &te);
		train_all(&v, &d, B, K, cv, encbuf, order, &tt);
		infer_all(&v, &d, B, cv, pred, &ti);
		unsigned cv_wrong = 0, pred_wrong = 0;
		for (int c = 0; c < d.C; c++)
		{
			cv_wrong += v5_differ(cv + (size_t)c * V5_W, cv_ref + (size_t)c * V5_W);
		}
		for (unsigned s = 0; s < d.nte; s++)
		{
			pred_wrong += pred[s] != pred_ref[s];
		}
		// search on a copy of the results in ordinary memory, for reference
		const unsigned nm = d.nte < B ? d.nte : B;
		memcpy(cap, v5_results(nm), (size_t)nm * V5_BYTES);
		volatile unsigned sink = 0;
		t0 = now();
		for (unsigned s = 0; s < nm; s++)
		{
			sink += nearest(cap + (size_t)s * V5_W, cv, d.C);
		}
		const double search_mem = (now() - t0) / nm * 1e6;

		const double ue = 1e6 / d.ntr, ui = 1e6 / d.nte;
		const double vals[NQ] = {
			tm_sum(&te) * ue, te.prog * ue, te.prep * ue, te.run * ue,
			tm_sum(&tt) * ue, tt.sort * ue, tt.prog * ue, tt.prep * ue, tt.run * ue, tt.load * ue, tt.bundle * ue, tt.read * ue, tt.restore * ue,
			tm_sum(&ti) * ui, ti.prog * ui, ti.prep * ui, ti.run * ui, ti.search * ui,
			im_ms, search_mem, accuracy};
		for (int k = 0; k < NQ; k++)
		{
			q[k][r] = vals[k];
		}
		printf("rep %d: encoding %.3f | training %.3f | inference %.3f us/sample; class vectors %s, predictions %s%s\n", r + 1, vals[0], vals[4], vals[13],
			   cv_wrong ? "DIFFERENT" : "identical", pred_wrong ? "DIFFERENT" : "identical", stub ? " (no hardware: not counted)" : "");
		fflush(stdout);
		bad += !stub && (cv_wrong != 0 || pred_wrong != 0);
	}
	if (short_transfers)
	{
		printf("%u transfers returned fewer bytes than expected%s\n", short_transfers, stub ? " (no hardware: not counted)" : "");
		bad += !stub;
	}

	printf("median of %d repetitions, us/sample:\n", reps);
	printf("  encoding   %8.3f = program %.3f + data bytes %.3f + transfer and HPU %.3f\n", median(q[0], reps), median(q[1], reps), median(q[2], reps), median(q[3], reps));
	printf("  training   %8.3f = sort %.3f + program %.3f + data bytes %.3f + transfer and HPU %.3f + chunk load %.3f + bundle %.3f + read %.3f + item memory %.3f\n",
		   median(q[4], reps), median(q[5], reps), median(q[6], reps), median(q[7], reps), median(q[8], reps), median(q[9], reps), median(q[10], reps),
		   median(q[11], reps), median(q[12], reps));
	printf("  inference  %8.3f = program %.3f + data bytes %.3f + transfer and HPU %.3f + search on the CPU %.3f (search on a copy in ordinary memory: %.3f)\n",
		   median(q[13], reps), median(q[14], reps), median(q[15], reps), median(q[16], reps), median(q[17], reps), median(q[19], reps));
	printf("  item memory load %.3f ms, accuracy %.2f %%\n", im_ms, accuracy);

	const char *tag = getenv("HDC_BENCH_TAG") ? getenv("HDC_BENCH_TAG") : "-";
	printf("[csv] %s,%s,%d,%d,%d,%d,%d,%d,%u,%u,%u,%u,sw_enc,%.4f,%.4f\n", tag, d.name, items, cw, d.F, d.T, d.L, d.C, d.ntr, d.nte, B, K, sw_enc, sw_enc);
	printf("[csv] %s,%s,%d,%d,%d,%d,%d,%d,%u,%u,%u,%u,sw_bundle,%.4f,%.4f\n", tag, d.name, items, cw, d.F, d.T, d.L, d.C, d.ntr, d.nte, B, K, sw_bundle, sw_bundle);
	printf("[csv] %s,%s,%d,%d,%d,%d,%d,%d,%u,%u,%u,%u,sw_search,%.4f,%.4f\n", tag, d.name, items, cw, d.F, d.T, d.L, d.C, d.ntr, d.nte, B, K, sw_search, sw_search);
	if (cv_given)
	{
		printf("[csv] %s,%s,%d,%d,%d,%d,%d,%d,%u,%u,%u,%u,accuracy_given_pct,%.4f,%.4f\n", tag, d.name, items, cw, d.F, d.T, d.L, d.C, d.ntr, d.nte, B, K, acc_given, acc_given);
	}
	for (int k = 0; k < NQ; k++)
	{
		printf("[csv] %s,%s,%d,%d,%d,%d,%d,%d,%u,%u,%u,%u,%s,%.4f,%.4f\n", tag, d.name, items, cw, d.F, d.T, d.L, d.C, d.ntr, d.nte, B, K, qname[k],
			   median(q[k], reps), minimum(q[k], reps));
	}

	// ---- encoding time against the batch size ----
	if (sweep)
	{
		static const unsigned bs[] = {1, 2, 4, 16, 64, 256, 1024, 4096, 8192, 16384};
		printf("encoding against the samples per transfer (median of %d, us/sample):\n", reps);
		for (unsigned k = 0; k < sizeof bs / sizeof bs[0]; k++)
		{
			const unsigned b = bs[k];
			if (b > B || b > d.ntr || b * v.bytes_per_sample + 4 > hdc_seq_data_max())
			{
				continue;
			}
			unsigned n = d.ntr < 512 ? d.ntr : b < 512 ? 512 : b;
			n -= n % b;
			double tot[64];
			unsigned wrong = 0;
			for (int r = 0; r < reps; r++)
			{
				tm_t tm;
				memset(&tm, 0, sizeof tm);
				encode_set(&v, d.xtr, NULL, n, b, NULL, &tm);
				tot[r] = tm_sum(&tm) / n * 1e6;
				// the last batch is still in the receive buffer
				const uint32_t *res = v5_results(b);
				for (unsigned s = 0; s < b; s++)
				{
					wrong += v5_differ(res + (size_t)s * V5_W, ref + (size_t)(n - b + s) * V5_W);
				}
			}
			printf("  %4u samples per transfer: %9.3f (%u samples, %s)\n", b, median(tot, reps), n, wrong ? "results WRONG" : "results ok");
			printf("[csv] %s,%s,%d,%d,%d,%d,%d,%d,%u,%u,%u,%u,enc_batch_%u,%.4f,%.4f\n", tag, d.name, items, cw, d.F, d.T, d.L, d.C, d.ntr, d.nte, B, K, b,
				   median(tot, reps), minimum(tot, reps));
			bad += !stub && wrong != 0;
		}
	}
	hdc_ctrl(0);
	printf("RESULT %s: %s\n", d.name, bad ? "FAIL" : stub ? "no hardware" : "PASS");
	return bad ? 1 : 0;
}
