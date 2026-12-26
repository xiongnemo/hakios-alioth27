// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include "models.h"

int
main(void)
{
	uint8_t r[HSide * HSide], bgra[4 * HSide * HSide];
	uint32_t want[4 * Bins];
	make_hist(0, r, bgra, want);
	for (unsigned i = 0; i < 4 * Bins; ++i) assert(want[i] == 16);
	make_hist(1, r, bgra, want);
	assert(bgra[0] == 0 && bgra[2] == 255 && bgra[4] == 255);
	assert(want[Bins] == 0 && want[2 * Bins - 1] == 4096 && want[2 * Bins] == 4096);
	assert(want[3 * Bins] == 2048 && want[4 * Bins - 1] == 2048);
	assert(!equalf(NAN, 0) && !equalf(INFINITY, INFINITY));
	assert(scale_model(0, 0, 0) == 0.0234375f && scale_model(0, 0, 1) == 0.0087890625f);
	for (unsigned y = 0; y < Height / 2; ++y) {
		for (unsigned x = 0; x < Width / 2; ++x) {
			assert(scale_model(x, y, 0) == (x * 2 + 0.5f) / 32 + (y * 2 + 0.5f) / 64);
			assert(!equalf(scale_model(x, y, 0), scale_model(x, y, 1)));
		}
	}
	float a[16 * 20], b[16 * 20];
	make_matrix(16, 16, 16, 0, a, b);
	assert(element(a, b, 16, 16, 0, 0) == -1 && element(a, b, 16, 16, 0, 1) == 9);
	assert(element(a, b, 16, 1, 0, 0) == 6);
	make_matrix(16, 16, 20, 1, a, b);
	for (unsigned i = 0; i < 256; ++i) {
		assert(element(a, b, 20, 16, i / 16, i % 16) == (float)(i % 7) - 3);
	}
	make_matrix(16, 1, 16, 0, a, b);
	assert(element(a, b, 16, 1, 2, 3) == -1);
	puts("ArcMPS CPU references PASS");
	return 0;
}
