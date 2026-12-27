// SPDX-License-Identifier: MIT
// Rasterize the actual vertex data by winding and compare with the analytic
// pixel test. This exercises the fixture and its oracle without an iOS SDK.
#include "draw.h"
#include <assert.h>
#include <stdio.h>

static uint32_t pixels[DrawHeight * DrawWidth];
static float depths[DrawHeight][DrawWidth];

static void
rasterize(Triangle t)
{
	int x[3], y[3];
	for (int i = 0; i < 3; i++) {
		assert(t.positions[i][3] == 1);
		x[i] = 2 * DrawX + (int)((t.positions[i][0] + 1) * DrawViewW);
		y[i] = 2 * DrawY + (int)((1 - t.positions[i][1]) * DrawViewH);
	}
	for (int row = y[0] / 2; row < y[2] / 2; ++row) {
		for (int col = x[0] / 2; col < x[1] / 2; ++col) {
			bool inside = true;
			for (int i = 0; i < 3; ++i) {
				int j = (i + 1) % 3;
				int area = (x[j] - x[i]) * (2 * row + 1 - y[i]) -
				    (y[j] - y[i]) * (2 * col + 1 - x[i]);
				if (area < 0) inside = false;
			}
			if (!inside || t.positions[0][2] >= depths[row][col]) continue;
			depths[row][col] = t.positions[0][2];
			float alpha = t.color[3];
			uint32_t out = 0xff000000u;
			for (unsigned i = 0; i < 3; ++i) {
				float dest = (pixels[(row) * DrawWidth + col] >> (8 * i)) & 255;
				float channel = 255 * t.color[2 - i] * alpha + dest * (1 - alpha);
				out |= (uint32_t)(channel + 0.5f) << (8 * i);
			}
			pixels[(row) * DrawWidth + col] = out;
		}
	}
}

static void
bad(unsigned draws, unsigned x, unsigned y, uint32_t value)
{
	DrawStats s;
	uint32_t saved = pixels[(y) * DrawWidth + x];
	pixels[(y) * DrawWidth + x] = value;
	assert(!check_draw(pixels, draws, &s));
	assert(s.x == x && s.y == y && s.actual == value);
	pixels[(y) * DrawWidth + x] = saved;
}

int
main(void)
{
	DrawStats s;
	for (unsigned n = 31; n <= 33; ++n) {
		for (int y = 0; y < DrawHeight; ++y) {
			for (int x = 0; x < DrawWidth; ++x) {
				pixels[(y) * DrawWidth + x] = 0xff0000ffu;
				depths[y][x] = 1;
			}
		}
		for (unsigned i = 0; i < n; ++i) rasterize(triangle(i, n));
		assert(check_draw(pixels, n, &s));
		printf("%u %u %u %u %u %u\n", n, s.checked, s.outside, s.blended, s.rejected, s.far);
		bad(n, 5, 5, 0xff00ff00u); // a draw escaped the viewport
		bad(n, DrawX + 20, DrawY + 35, 0xffff0000u); // missing blend
		bad(n, DrawX + 20, DrawY + 35, 0xff800180u); // stray green
		bad(n, DrawX + 20, DrawY + 35, 0xff80007eu); // two UNORM steps off
		bad(n, DrawX + 200, DrawY + 20, 0xff0000ffu); // missing triangle
		bad(n, DrawX + 1250, DrawY + 300, n == 31 ? 0xffff0000u : 0xff0000ffu);
		if (n == 33) {
			bad(n, DrawX + 20, DrawY + 35, 0xffffff00u); // far draw passed depth
			bad(n, DrawX + 80, DrawY + 80, 0xff0000ffu); // far draw entirely absent
		}
		pixels[(DrawY + 35) * DrawWidth + DrawX + 20] = 0xff80007fu;
		assert(check_draw(pixels, n, &s));
	}
}
