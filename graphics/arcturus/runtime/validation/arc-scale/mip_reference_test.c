// SPDX-License-Identifier: MIT
#include "mip_reference.h"
#include <assert.h>
#include <stdio.h>

int
main(void)
{
	assert(mip_span(32, 5) == 1 && mip_span(16, 5) == 1);
	assert(mip_value(0, 0, 0, 0) == -0.875f);
	unsigned levels = 0, pairs[5][3] = {{0}}, clipped = 0, interior = 0;
	for (unsigned i = 0; i < MipPoints; ++i) {
		float p[4];
		mip_point(i, p);
		unsigned l = (unsigned)p[2];
		assert(l < MipLevels && p[2] == l);
		levels |= 1u << l;
		unsigned lo = (unsigned)p[3];
		unsigned quarter = (unsigned)(p[3] * 4) % 4;
		if (lo < 5) {
			assert(quarter >= 1 && quarter <= 3);
			++pairs[lo][quarter - 1];
		}
		for (unsigned c = 0; c < 4; ++c) {
			float within = mip_reference(p, 0, c, 4);
			float across = mip_reference(p, 1, c, 4);
			float limited = mip_reference(p, 2, c, 4);
			assert(isfinite(within) && isfinite(across) && isfinite(limited));
			if (lo < 5) {
				float bottom = mip_bilinear(p, lo, c), top = mip_bilinear(p, lo + 1, c);
				assert(across > bottom && across < top);
				assert(equalf((across - bottom) * 4, (top - bottom) * quarter));
			} else {
				assert(across == mip_value(5, 0, 0, c));
			}
			if (p[3] < 1 || p[3] > 3) {
				assert(limited == mip_bilinear(p, p[3] < 1 ? 1 : 3, c));
				assert(!equalf(limited, across));
				++clipped;
			} else {
				assert(limited == across);
			}
			if (i % 8 == 0) assert(within == mip_value(l, 0, 0, c));
			if (i % 8 == 1) assert(within == mip_value(l, mip_span(32, l) - 1, mip_span(16, l) - 1, c));
			if (i % 8 == 2 && l < 4) {
				unsigned x = 16 >> l, y = 8 >> l;
				assert(within == (mip_value(l, x - 1, y - 1, c) + mip_value(l, x, y - 1, c) +
				    mip_value(l, x - 1, y, c) + mip_value(l, x, y, c)) * 0.25f);
				++interior;
			}
			for (unsigned k = 0; k < MipPaths; ++k) {
				for (unsigned channels = 1; channels <= 2; ++channels) {
					float v = mip_reference(p, k, c, channels);
					assert(v == (c < channels ? mip_reference(p, k, c, 4) : c == 3 ? 1.0f : 0.0f));
				}
			}
		}
	}
	assert(levels == 63 && interior && clipped == 320);
	for (unsigned l = 0; l < 5; ++l)
		for (unsigned j = 0; j < 3; ++j) assert(pairs[l][j] == 8);
	puts("ArcScale mip reference PASS (6 levels, 5 pairs x 3 weights, 128 points)");
	return 0;
}
