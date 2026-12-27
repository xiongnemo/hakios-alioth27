// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include "reference.h"

int
main(void)
{
	unsigned different = 0;
	for (unsigned y = 0; y < 2 * Height; ++y) {
		for (unsigned x = 0; x < 2 * Width; ++x) {
			float one = scale_reference(x, y, 2 * Width, 2 * Height, 0);
			float two = scale_reference(x, y, 2 * Width, 2 * Height, 1);
			// The log verifier uses this disjointness even with the half
			// tolerance of 0.0006 on both sides of each reference.
			if (x || y) assert(fabsf(one - two) > 0.0012f);
			else assert(equalf(one, two));
			different += !equalf(one, two);
			if (x > 2 && y > 2 && x < 2 * Width - 1 && y < 2 * Height - 1) {
				float sum = (x * 0.5f - 0.25f) / 32 + (y * 0.5f - 0.25f) / 64;
				assert(equalf(one, sum));
				assert(equalf(two, sum - 0.0234375f));
			}
		}
	}
	assert(different == 2047);
	assert(scale_reference(0, 0, 64, 32, 0) == 0.0f);
	assert(scale_reference(63, 31, 64, 32, 0) == 0.5625f * ramp(31, 15));
	for (unsigned y = 0; y < Height / 2; ++y) {
		for (unsigned x = 0; x < Width / 2; ++x) {
			const float ideal = scale_reference(x, y, 16, 8, 0);
			const float twice = scale_reference(x, y, 16, 8, 1);
			assert(ideal == scale_model(x, y, 0) && twice == scale_model(x, y, 1));
			assert(fabsf(ideal - twice) > 0.0012f);
			for (unsigned swap = 0; swap < 2; ++swap) {
				assert(scale_control(x, y, 0, swap, swap) == twice);
				assert(scale_control(x, y, 0, 1 - swap, swap) == ideal);
				assert(scale_control(x, y, 0, 2, swap) == twice);
				assert(scale_control(x, y, 0, 3, swap) == ideal);
				for (unsigned c = 0; c < 4; ++c) assert(scale_control(x, y, 1, c, swap) == ideal);
				assert(scale_control(x, y, 2, swap, swap) == ideal);
				assert(scale_control(x, y, 2, 1 - swap, swap) == ramp(2 * x + 1, 2 * y + 1));
			}
		}
	}
	assert(scale_control(0, 0, 0, 0, 0) == 0.0087890625f);
	assert(scale_control(0, 0, 1, 0, 0) == 0.0234375f);
	assert(scale_control(0, 0, 2, 0, 0) == 0.0234375f);
	printf("ArcScale reference PASS (%u upsample points distinguish both models)\n", different);
	return 0;
}
