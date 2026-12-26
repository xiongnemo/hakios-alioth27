// SPDX-License-Identifier: MIT
// Shared by the device test and a small CPU rasterizer for the host test.
#ifndef ARC_CHECK_DRAW_H
#define ARC_CHECK_DRAW_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

enum {
	DrawWidth = 1536, DrawHeight = 448, DrawX = 64, DrawY = 32,
	DrawCols = 8, DrawRows = 4, DrawCells = DrawCols * DrawRows,
	DrawViewW = DrawWidth - 2 * DrawX, DrawViewH = DrawHeight - 2 * DrawY,
	DrawPitch = DrawWidth * 4
};

typedef struct {
	float positions[3][4];
	float color[4];
} Triangle;

static inline Triangle
triangle(unsigned index, unsigned draws)
{
	// The last draw is behind cell zero and covers its lower left half.
	bool far = index == DrawCells;
	unsigned cell = far ? 0 : index, col = cell % DrawCols, row = cell / DrawCols;
	float left = 2.f * col / DrawCols - 1, top = 1 - 2.f * row / DrawRows;
	float right = left + 2.f / DrawCols, bottom = top - 2.f / DrawRows;
	float z = far ? 0.75f : 0.5f;
	bool red = !cell || ((col + row + draws) & 1);
	return (Triangle){
		.positions = {{left, top, z, 1}, {right, far ? bottom : top, z, 1}, {left, bottom, z, 1}},
		.color = {red, far || !red, 0, !index ? 0.5f : 1.f}
	};
}

typedef struct {
	unsigned checked, outside, blended, rejected, far;
	unsigned x, y;
	uint32_t expected, actual;
} DrawStats;

// Independently classify pixel centres in the viewport. Leave two pixels
// around cell borders and diagonals to avoid top-left rasterization ties.
static inline bool
check_draw(const uint32_t *pixels, unsigned draws, DrawStats *s)
{
	enum { w = DrawViewW / DrawCols, h = DrawViewH / DrawRows, margin = 2 };
	*s = (DrawStats){0};
	for (unsigned y = 0; y < DrawHeight; ++y) {
		for (unsigned x = 0; x < DrawWidth; ++x) {
			unsigned u = x - DrawX, v = y - DrawY;
			uint32_t expected = 0xff0000ffu; // opaque blue, BGRA in memory
			bool blended = false;
			if (u >= DrawViewW || v >= DrawViewH) {
				++s->outside;
			} else {
				int dx = u % w, dy = v % h;
				if (dx < margin || dy < margin || dx >= w - margin || dy >= h - margin) continue;
				unsigned col = u / w, row = v / h, cell = row * DrawCols + col;
				int a = (2 * dx + 1) * h, b = (2 * dy + 1) * w;
				int diagonal = a + b - 2 * w * h;
				bool extra = draws > DrawCells && !cell;
				if (abs(diagonal) <= 2 * margin * (w + h) ||
				    (extra && abs(a - b) <= 2 * margin * (w + h))) continue;
				if (diagonal < 0 && cell < draws) {
					if (!cell) {
						blended = true;
						expected = 0xff800080u;
						++s->blended;
						if (extra && a < b) ++s->rejected;
					} else {
						expected = ((col + row + draws) & 1) ? 0xffff0000u : 0xff00ff00u;
					}
				} else if (extra && a < b) {
					expected = 0xffffff00u;
					++s->far;
				}
			}
			++s->checked;
			uint32_t got = pixels[y * DrawWidth + x];
			if (got == expected) continue;
			// 0.5 red over blue. Allow one UNORM step in those two channels only.
			if (blended && (got & 0xff00ff00u) == 0xff000000u &&
			    abs((int)(got & 255) - 128) <= 1 && abs((int)((got >> 16) & 255) - 128) <= 1) continue;
			s->x = x;
			s->y = y;
			s->actual = got;
			s->expected = expected;
			return false;
		}
	}
	return true;
}
#endif
