// Check of a learned item memory with the software model of hdc_v05.h (the model the HPU
// results are compared with). Software only, no hardware.
//
// usage: ldc_check <data file> <item memory image> <class vectors> [predictions]
//   item memory image  1024 items of V5_W words (feature vectors from item 0, level vectors at the top)
//   class vectors      C vectors of V5_W words (trained together with the item memory)
//   predictions        one byte per test sample, to be compared with the predictions made here
// Prints the test accuracy with the given class vectors and with class vectors made by
// one-pass training (majority of the encoded train samples of a class, as on the HPU).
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

static void *slurp(const char *path, size_t bytes)
{
	FILE *f = fopen(path, "rb");
	void *p = malloc(bytes + 1);
	if (!f || fread(p, 1, bytes, f) != bytes || fgetc(f) != EOF)
	{
		fprintf(stderr, "%s: expected exactly %zu bytes\n", path, bytes);
		exit(2);
	}
	fclose(f);
	return p;
}

int main(int argc, char **argv)
{
	if (argc < 4)
	{
		fprintf(stderr, "usage: ldc_check data item_memory class_vectors [predictions]\n");
		return 2;
	}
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
	v5_init(&v, 1024, F, T, L, 1);
	uint32_t *im = slurp(argv[2], (size_t)1024 * V5_BYTES);
	memcpy(v.im, im, (size_t)1024 * V5_BYTES);
	uint32_t *cv = slurp(argv[3], (size_t)C * V5_BYTES);
	uint8_t *pred_ref = argc > 4 ? slurp(argv[4], nte) : NULL;

	uint32_t *ete = malloc((size_t)nte * V5_BYTES), *etr = malloc((size_t)ntr * V5_BYTES), *cls = malloc((size_t)(ntr + 1) * V5_BYTES);
	for (unsigned s = 0; s < nte; s++)
		v5_sw_encode(&v, xte + (size_t)s * E, ete + (size_t)s * V5_W);
	for (unsigned s = 0; s < ntr; s++)
		v5_sw_encode(&v, xtr + (size_t)s * E, etr + (size_t)s * V5_W);

	unsigned ok = 0, differ = 0;
	for (unsigned s = 0; s < nte; s++)
	{
		const int p = nearest(ete + (size_t)s * V5_W, cv, C);
		ok += p == yte[s];
		if (pred_ref)
			differ += p != pred_ref[s];
	}
	// one-pass class vectors with v5_sw_bundle, the model of the bundling on the HPU
	uint32_t *cv1 = calloc((size_t)C, V5_BYTES);
	for (int c = 0; c < C; c++)
	{
		unsigned n = 0;
		for (unsigned s = 0; s < ntr; s++)
			if (ytr[s] == c)
				memcpy(cls + (size_t)n++ * V5_W, etr + (size_t)s * V5_W, V5_BYTES);
		if (n)
			v5_sw_bundle(cls, n, cv1 + (size_t)c * V5_W);
	}
	unsigned ok1 = 0;
	for (unsigned s = 0; s < nte; s++)
		ok1 += nearest(ete + (size_t)s * V5_W, cv1, C) == yte[s];
	printf("%s,%d,%u,%.4f,%.4f,%d\n", name, V5_N, nte, 100.0 * ok / nte, 100.0 * ok1 / nte, pred_ref ? (int)differ : -1);
	return 0;
}
