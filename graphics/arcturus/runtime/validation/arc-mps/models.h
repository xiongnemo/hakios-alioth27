// SPDX-License-Identifier: MIT
// Independent numerical references shared by the console probe and host tests.
#pragma once

#include <math.h>
#include <stdint.h>

enum { HSide = 64, Bins = 256, Width = 32, Height = 16, MatSize = 16 };

static inline int
equalf(float a, float b)
{
	return isfinite(a) && isfinite(b) && fabsf(a - b) < 0.0002f;
}

// The sweep visits every bin equally. The tagged image distinguishes R from B
// and both from G. The endpoints avoid quantisation ambiguity.
static inline void
make_hist(unsigned tagged, uint8_t *r, uint8_t *bgra, uint32_t *want)
{
	for (unsigned i = 0; i < 4 * Bins; ++i) want[i] = 0;
	for (unsigned i = 0; i < HSide * HSide; ++i) {
		r[i] = (uint8_t)i;
		const uint8_t red = tagged ? 255 : (uint8_t)(7 * i);
		const uint8_t green = tagged ? 0 : (uint8_t)(255 - i);
		const uint8_t blue = tagged ? (i & 1 ? 255 : 0) : (uint8_t)i;
		bgra[4 * i] = blue;
		bgra[4 * i + 1] = green;
		bgra[4 * i + 2] = red;
		bgra[4 * i + 3] = 255;
		want[r[i]]++;
		want[Bins + red]++;
		want[2 * Bins + green]++;
		want[3 * Bins + blue]++;
	}
}

static inline float
ramp(int x, int y)
{
	return x < 0 || x >= Width || y < 0 || y >= Height ? 0.0f : x / 32.0f + y / 64.0f;
}

// Test two different hypotheses for the same four bilinear taps. A hardware
// linear sample at integer coordinates with a zero border mixes four neighbours
// instead of fetching the one texel centred at (x+1/2, y+1/2).
static inline float
scale_model(unsigned x, unsigned y, int twice)
{
	float sum = 0;
	for (int j = 0; j < 2; j++) {
		for (int i = 0; i < 2; i++) {
			int u = 2 * (int)x + i, v = 2 * (int)y + j;
			if (!twice) sum += ramp(u, v);
			else sum += 0.25f * (ramp(u, v) + ramp(u - 1, v) + ramp(u, v - 1) + ramp(u - 1, v - 1));
		}
	}
	return sum * 0.25f;
}

// The left matrix is n by k, the right matrix k by n. Model rows and inner
// products in scalar elements independently of the descriptor's byte stride.
static inline void
make_matrix(unsigned n, unsigned k, unsigned stride, int identity, float *a, float *b)
{
	for (unsigned i = 0; i < n * stride; ++i) {
		unsigned row = i / stride, col = i % stride;
		a[i] = col < k ? (float)((row * k + col) % 7) - 3 : 11;
		b[i] = col >= n || row >= k ? 13 : identity ? (float)(row == col) : (float)((row * n + col) % 5) - 2;
	}
}

static inline float
element(const float *a, const float *b, unsigned stride, unsigned k, unsigned row, unsigned col)
{
	float result = 0;
	for (unsigned i = 0; i < k; ++i) result += a[row * stride + i] * b[i * stride + col];
	return result;
}
