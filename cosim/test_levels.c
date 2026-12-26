// Comparing the HPU with the software model alone cannot detect identical
// level vectors, since the two use the same item memory.
#include "hdc_v05.h"

int main(void)
{
	const int levels = 22; // EMG
	v5_t v;
	v5_init(&v, 1024, 4, 3, levels, 1);
	for (int i = 1; i < levels; i++)
	{
		if (!v5_differ(v.im[v.LB + i - 1], v.im[v.LB + i]))
		{
			fprintf(stderr, "Levels %d and %d have identical vectors\n", i - 1, i);
			return 1;
		}
	}
	free(v.im);
	free(v.tmpl);
	free(v.lvl_at);
	return 0;
}
