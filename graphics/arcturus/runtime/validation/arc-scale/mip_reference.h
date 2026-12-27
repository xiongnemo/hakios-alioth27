// SPDX-License-Identifier: MIT
#pragma once
#include "../arc-mps/models.h"

enum { MipWidth = 32, MipHeight = 16, MipLevels = 6, MipPoints = 128, MipPaths = 3, MipWords = MipPoints * MipPaths * 4 };

static inline unsigned
mip_span(unsigned size, unsigned level)
{
	return (size >> level) ? (size >> level) : 1;
}

// Powers of two keep the interpolation weights exact. A two-unit step
// separates levels even where the spatial pattern wraps. Values include
// negative and greater-than-one channel data.
static inline float
mip_value(unsigned l, unsigned x, unsigned y, unsigned c)
{
	unsigned code = (17 * x + 29 * y + 5 * x * y + 43 * c + l * 11 + 7 * c * y) % 113;
	return 2.0f * l + ((float)code - 56.0f) / 64;
}

static inline void
mip_point(unsigned index, float p[4])
{
	// Include border footprints, centres and several fractional weights.
	static const float uv[8][2] = {
	    {0, 0}, {1, 1}, {0.5f, 0.5f}, {0.25f, 0.75f},
	    {19.0f / 64, 13.0f / 32}, {63.0f / 64, 31.0f / 32},
	    {7.0f / 128, 39.0f / 64}, {23.0f / 32, 5.0f / 16},
	};
	const unsigned row = index / 8;
	p[0] = uv[index % 8][0];
	p[1] = uv[index % 8][1];
	p[2] = (float)(row % MipLevels);
	// Three fractions on every adjacent pair and a request past the tail.
	p[3] = row == 15 ? 7.0f : row / 3 + (row % 3 + 1) * 0.25f;
}

static inline unsigned
mip_edge(int index, unsigned span)
{
	return index < 0 ? 0 : (unsigned)index < span ? (unsigned)index : span - 1;
}

static inline float
mip_bilinear(const float p[4], unsigned l, unsigned c)
{
	const unsigned w = mip_span(MipWidth, l), h = mip_span(MipHeight, l);
	const float x = p[0] * w - 0.5f, y = p[1] * h - 0.5f;
	const int i = (int)floorf(x), j = (int)floorf(y);
	const float a = x - i, b = y - j;
	float value = 0;
	for (int dy = 0; dy < 2; ++dy) {
		for (int dx = 0; dx < 2; ++dx) {
			const float v = mip_value(l, mip_edge(i + dx, w), mip_edge(j + dy, h), c);
			value += v * (dx ? a : 1 - a) * (dy ? b : 1 - b);
		}
	}
	return value;
}

static inline float
mip_reference(const float p[4], unsigned path, unsigned c, unsigned channels)
{
	if (c >= channels) return c == 3 ? 1.0f : 0.0f;
	if (!path) return mip_bilinear(p, (unsigned)p[2], c);
	const float lod = path == 2 ? fminf(3, fmaxf(1, p[3])) : fminf(MipLevels - 1, p[3]);
	const unsigned low = (unsigned)lod;
	const unsigned high = low + 1 < MipLevels ? low + 1 : low;
	const float fraction = lod - low;
	return mip_bilinear(p, low, c) * (1 - fraction) + mip_bilinear(p, high, c) * fraction;
}
