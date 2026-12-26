// SPDX-License-Identifier: MIT
#pragma once

#include "../arc-mps/models.h"

// Pixel coordinates use centres n + 1/2. The first pass samples at exact
// integer taps with a zero border. A linear sampler averages four texels
// there. A nearest sampler selects the texel at floor(coord).
static inline float
scale_tap(int x, int y, int filtered)
{
	if (!filtered) return ramp(x, y);
	return (ramp(x - 1, y - 1) + ramp(x, y - 1) + ramp(x - 1, y) + ramp(x, y)) * 0.25f;
}

static inline float
scale_reference(unsigned x, unsigned y, unsigned w, unsigned h, int filtered)
{
	const float u = (x + 0.5f) * Width / w - 0.5f, v = (y + 0.5f) * Height / h - 0.5f;
	const int i = (int)floorf(u), j = (int)floorf(v);
	const float a = u - i, b = v - j;
	const float top = scale_tap(i, j, filtered) * (1 - a) + scale_tap(i + 1, j, filtered) * a;
	const float bot = scale_tap(i, j + 1, filtered) * (1 - a) + scale_tap(i + 1, j + 1, filtered) * a;
	return top * (1 - b) + bot * b;
}

// In the controls the two dynamic indices are swapped for a second dispatch.
// Channels 2 and 3 always use the same two independent constexpr samplers.
static inline float
scale_control(unsigned x, unsigned y, unsigned op, unsigned channel, unsigned swap)
{
	const int linear = channel < 2 ? channel == swap : channel == 2;
	if (op == 2 && !linear) return ramp(2 * x + 1, 2 * y + 1);
	return scale_model(x, y, op == 0 && linear);
}
