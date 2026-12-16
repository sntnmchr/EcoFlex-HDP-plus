// Accuracy of the software model of hdc_v05.h (the model the HPU results are compared
// with), with one-pass training and with retraining. Software only, no hardware.
//
// usage: acc_study <data file> <item memory seed> <epochs> <order seed> [mode]
//   order seed 0: the train samples are visited in the order of the file
//   mode 0 (default): the class vectors are made again after every wrong sample
//   mode 1: the class vectors stay fixed within an epoch and are made again at its end
//
// One-pass training: the class vector is the majority of the encoded train samples of
// the class (as hdc_bench does on the HPU).
// Retraining: for every class, a count per bit and the number of vectors counted. A
// train sample that the current class vectors assign to a wrong class is added to its
// own class and subtracted from the wrongly chosen class; both class vectors are made
// again (bit = 1 if the count is more than half of the number). The search is the
// Hamming distance to the binary class vectors, as on the board.
#include "hdc_v05.h"

static inline unsigned ham(const uint32_t *a, const uint32_t *b)
{
	unsigned n = 0;
	for (int w = 0; w < V5_W; w++)
		n += (unsigned)__builtin_popcount(a[w] ^ b[w]);
	return n;
}

static int nearest(const uint32_t *q, const uint32_t *cv, int C)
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
	return at;
}

static void binarize(const int32_t *cnt, int32_t n, uint32_t *out)
{
	for (int w = 0; w < V5_W; w++)
	{
		uint32_t x = 0;
		for (int b = 0; b < 32; b++)
			if (2 * cnt[w * 32 + b] > n)
				x |= 1u << b;
		out[w] = x;
	}
}

static void add_vec(int32_t *cnt, const uint32_t *v, int sign)
{
	for (int w = 0; w < V5_W; w++)
		for (int b = 0; b < 32; b++)
			cnt[w * 32 + b] += sign * (int32_t)((v[w] >> b) & 1);
}

static double accuracy(const uint32_t *enc, const uint8_t *y, unsigned n, const uint32_t *cv, int C)
{
	unsigned ok = 0;
	for (unsigned s = 0; s < n; s++)
		ok += nearest(enc + (size_t)s * V5_W, cv, C) == y[s];
	return 100.0 * ok / n;
}

int main(int argc, char **argv)
{
	if (argc < 5)
	{
		fprintf(stderr, "usage: acc_study file seed epochs order_seed\n");
		return 2;
	}
	const uint32_t seed = (uint32_t)strtoul(argv[2], NULL, 10);
	const int epochs = atoi(argv[3]);
	const uint32_t oseed = (uint32_t)strtoul(argv[4], NULL, 10);
	const int mode = argc > 5 ? atoi(argv[5]) : 0;
	FILE *f = fopen(argv[1], "rb");
	uint32_t h[6];
	char magic[8], name[33];
	if (!f || fread(magic, 1, 8, f) != 8 || memcmp(magic, "HDCDATA1", 8) || fread(h, 4, 6, f) != 6 || fread(name, 1, 32, f) != 32)
	{
		fprintf(stderr, "cannot read %s\n", argv[1]);
		return 2;
	}
	name[32] = 0;
	const int F = (int)h[0], T = (int)h[1], L = (int)h[2], C = (int)h[3];
	const unsigned ntr = h[4], nte = h[5];
	const int E = T > 0 ? F * T : F;
	uint8_t *ytr = malloc(ntr), *xtr = malloc((size_t)ntr * E), *yte = malloc(nte), *xte = malloc((size_t)nte * E);
	if (fread(ytr, 1, ntr, f) != ntr || fread(xtr, (size_t)E, ntr, f) != ntr || fread(yte, 1, nte, f) != nte || fread(xte, (size_t)E, nte, f) != nte)
	{
		fprintf(stderr, "%s is too short\n", argv[1]);
		return 2;
	}
	fclose(f);

	v5_t v;
	v5_init(&v, 1024, F, T, L, seed);
	uint32_t *etr = malloc((size_t)ntr * V5_BYTES), *ete = malloc((size_t)nte * V5_BYTES);
	for (unsigned s = 0; s < ntr; s++)
		v5_sw_encode(&v, xtr + (size_t)s * E, etr + (size_t)s * V5_W);
	for (unsigned s = 0; s < nte; s++)
		v5_sw_encode(&v, xte + (size_t)s * E, ete + (size_t)s * V5_W);

	// one-pass training
	int32_t *cnt = calloc((size_t)C * V5_N, sizeof(int32_t)), *num = calloc((size_t)C, sizeof(int32_t));
	uint32_t *cv = calloc((size_t)C, V5_BYTES);
	unsigned *per_class = calloc((size_t)C, sizeof(unsigned)), *per_class_te = calloc((size_t)C, sizeof(unsigned));
	for (unsigned s = 0; s < ntr; s++)
	{
		add_vec(cnt + (size_t)ytr[s] * V5_N, etr + (size_t)s * V5_W, 1);
		num[ytr[s]]++;
		per_class[ytr[s]]++;
	}
	for (unsigned s = 0; s < nte; s++)
		per_class_te[yte[s]]++;
	for (int c = 0; c < C; c++)
		binarize(cnt + (size_t)c * V5_N, num[c], cv + (size_t)c * V5_W);
	unsigned big = 0;
	for (int c = 0; c < C; c++)
		if (per_class[c] > per_class[big])
			big = (unsigned)c;
	printf("info,%s,%d,%d,%d,%d,%d,%u,%u,%u,%.4f\n", name, V5_N, F, T, L, C, ntr, nte, seed, 100.0 * per_class_te[big] / nte);
	printf("epoch,%s,%d,%u,%u,0,%.4f,%.4f,0\n", name, V5_N, seed, oseed, accuracy(etr, ytr, ntr, cv, C), accuracy(ete, yte, nte, cv, C));

	// retraining
	unsigned *order = malloc(sizeof(unsigned) * (ntr + 1));
	for (unsigned s = 0; s < ntr; s++)
		order[s] = s;
	v5_rng_state = oseed ? oseed : 1;
	for (int e = 1; e <= epochs; e++)
	{
		if (oseed)
		{
			for (unsigned i = ntr - 1; i > 0; i--)
			{
				const unsigned j = v5_rand() % (i + 1), t = order[i];
				order[i] = order[j];
				order[j] = t;
			}
		}
		unsigned updates = 0;
		for (unsigned k = 0; k < ntr; k++)
		{
			const unsigned s = order[k];
			const uint32_t *q = etr + (size_t)s * V5_W;
			const int p = nearest(q, cv, C), y = ytr[s];
			if (p != y)
			{
				add_vec(cnt + (size_t)y * V5_N, q, 1);
				num[y]++;
				add_vec(cnt + (size_t)p * V5_N, q, -1);
				num[p]--;
				if (mode == 0)
				{
					binarize(cnt + (size_t)y * V5_N, num[y], cv + (size_t)y * V5_W);
					binarize(cnt + (size_t)p * V5_N, num[p], cv + (size_t)p * V5_W);
				}
				updates++;
			}
		}
		if (mode == 1)
		{
			for (int c = 0; c < C; c++)
				binarize(cnt + (size_t)c * V5_N, num[c], cv + (size_t)c * V5_W);
		}
		printf("epoch,%s,%d,%u,%u,%d,%.4f,%.4f,%u\n", name, V5_N, seed, oseed, e, accuracy(etr, ytr, ntr, cv, C), accuracy(ete, yte, nte, cv, C), updates);
	}
	return 0;
}
