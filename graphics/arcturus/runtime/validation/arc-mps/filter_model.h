// SPDX-License-Identifier: MIT
#pragma once
#include "models.h"

// A signed non-affine pattern. Every channel has a different phase and slope.
// The exact quarter sums fit into Float32, including values outside [0,1].
static inline float
filter_texel(unsigned x, unsigned y, unsigned channel)
{
	return ((float)((x * (9 + channel * 4) + y * (23 + channel * 6) + 3 * x * y + 21 * channel) % 241) - 119) / 64;
}

static inline float
filter_reference(unsigned x, unsigned y, unsigned channel, unsigned channels)
{
	if (channel >= channels) return channel == 3 ? 1.0f : 0.0f;
	return 0.25f * (filter_texel(2 * x, 2 * y, channel) + filter_texel(2 * x + 1, 2 * y, channel) +
	    filter_texel(2 * x, 2 * y + 1, channel) + filter_texel(2 * x + 1, 2 * y + 1, channel));
}
