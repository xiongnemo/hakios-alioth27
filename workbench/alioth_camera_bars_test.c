/*
 * What the K40's cameras' colour bars say (board/alioth_camera_bars.h): the eight bars of a sensor's own test pattern found in
 * the four modules' sizes, in any order of colours and either way round, and not found in a picture, in bars that lean, in
 * seven of them, or in ones with a line or a colour out of place. Frames made here.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board/alioth_camera_bars.h"

static unsigned checks, failures;
#define CHECK(expr, ...) do { checks++; if (!(expr)) { failures++; fprintf(stderr, "line %u: %s: ", (unsigned)__LINE__, #expr); \
	fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

#define STRIDE(w) (((w) * 10 / 8 + 15) & ~15u)
static uint8_t *frame;
static unsigned low = 0, high = 1023;

static void
put(uint8_t *at, uint32_t x, unsigned v)
{
	uint8_t *g = at + x / 4 * 5;

	g[x & 3] = (uint8_t)(v >> 2);
	g[4] = (uint8_t)((g[4] & ~(3u << 2 * (x & 3))) | (v & 3) << 2 * (x & 3));
}

/* bars: how many across; lean: pixels an edge moves from a line to the next, in 1/256 */
static void
bars(uint32_t w, uint32_t h, unsigned order, bool mirrored, unsigned across, unsigned lean)
{
	static const uint8_t row[8] = { 7, 3, 6, 2, 5, 1, 4, 0 };       /* red | green << 1 | blue << 2 */

	for (uint32_t y = 0; y < h; y++) {
		uint8_t *at = frame + (uint64_t)y * STRIDE(w);

		for (uint32_t x = 0; x < w; x++) {
			unsigned place = ((x + y / 2 * lean / 128) % w) * across / w & 7, site = (y & 1) << 1 | (x & 1);
			unsigned c = site == order ? 0 : site == 3 - order ? 2 : 1;

			put(at, x, row[mirrored ? 7 - place : place] >> c & 1 ? high : low);
		}
	}
}

static struct alioth_cam_look
look(uint32_t w, uint32_t h)
{
	struct alioth_cam_look l;

	alioth_cam_look(frame, w, h, STRIDE(w), &l);
	return l;
}

int
main(void)
{
	static const uint32_t size[4][2] = { { 4000, 3000 }, { 2592, 1940 }, { 3280, 2464 }, { 2592, 1944 } };
	struct alioth_cam_look l;

	/* (no byte past the last line's own: a read there is the sanitizers' or malloc's to find) */
	frame = malloc((size_t)STRIDE(4000) * 3000);
	for (unsigned n = 0; n < 4; n++) {
		uint32_t w = size[n][0], h = size[n][1];

		for (unsigned order = 0; order < 4; order++) {
			for (unsigned way = 0; way < 2; way++) {
				if (n && (order + way + n) % 3) {
					continue;       /* (every order at one size is enough, and some at each) */
				}
				bars(w, h, order, way, 8, 0);
				l = look(w, h);
				CHECK(l.bars && l.order == (int)order && l.mirrored == way && l.runs == 8 && !l.drift && l.strange <= 10,
				    "%ux%u order %u way %u: bars %u order %d runs %u drift %u strange %u", w, h, order, way, l.bars, l.order, l.runs, l.drift,
				    l.strange);
				CHECK(l.low == 0 && l.high == 1023, "levels %u to %u", l.low, l.high);
				CHECK(l.eighth[way ? 7 : 0][0] > 1000 && l.eighth[way ? 0 : 7][3] < 20, "white %u black %u", l.eighth[way ? 7 : 0][0],
				    l.eighth[way ? 0 : 7][3]);
			}
		}
	}
	uint32_t w = 2592, h = 1944;

	bars(w, h, 1, false, 16, 0);
	l = look(w, h);
	CHECK(l.bars && l.runs == 16 && l.order == 1, "the row twice over: %u bars", l.runs);
	low = 64;
	high = 960;
	bars(w, h, 1, false, 8, 0);
	l = look(w, h);
	CHECK(l.bars && l.low == 64 && l.high == 960, "a black that is not nothing: %u to %u", l.low, l.high);
	low = 200;
	high = 640;
	bars(w, h, 1, false, 8, 0);
	CHECK(!look(w, h).bars, "bars with no range");
	low = 0;
	high = 1023;
	bars(w, h, 1, false, 7, 0);
	l = look(w, h);
	CHECK(!l.bars && l.order == -1, "seven bars");
	bars(w, h, 1, false, 8, 16);
	CHECK(!look(w, h).bars, "bars that lean");
	/* a stride one step short: each line begins 16 bytes sooner, and so does every edge */
	bars(w, h, 1, false, 8, 0);
	alioth_cam_look(frame, w, h, STRIDE(w) - 16, &l);
	CHECK(!l.bars, "a wrong stride");
	/* the lower half with two colours changed for each other */
	bars(w, h, 1, false, 8, 0);
	for (uint32_t y = h / 2; y < h; y++) {
		uint8_t *at = frame + (uint64_t)y * STRIDE(w), *to = at + 2 * (w / 8) * 10 / 8;

		memcpy(to, at, w / 8 * 10 / 8);
	}
	CHECK(!look(w, h).bars, "two whites below");
	/* one lane of four dead: a byte in four is nothing */
	bars(w, h, 1, false, 8, 0);
	for (uint64_t i = 2; i < (uint64_t)h * STRIDE(w); i += 4) {
		frame[i] = 0;
	}
	CHECK(!look(w, h).bars, "a dead lane");
	/* lanes the wrong way round */
	bars(w, h, 1, false, 8, 0);
	for (uint64_t i = 0; i + 1 < (uint64_t)h * STRIDE(w); i += 2) {
		uint8_t b = frame[i];

		frame[i] = frame[i + 1];
		frame[i + 1] = b;
	}
	CHECK(!look(w, h).bars, "two lanes exchanged");
	/* pictures */
	for (uint32_t y = 0; y < h; y++) {
		for (uint32_t x = 0; x < w; x++) {
			put(frame + (uint64_t)y * STRIDE(w), x, 64 + x * 900 / w);
		}
	}
	l = look(w, h);
	CHECK(!l.bars && l.high > 900 && l.low < 110 && l.mean[0] > 480 && l.mean[0] < 540, "a ramp: %u to %u, %u", l.low, l.high, l.mean[0]);
	memset(frame, 0, (size_t)h * STRIDE(w));
	l = look(w, h);
	CHECK(!l.bars && !l.low && !l.high && !l.mean[3], "nothing at all");
	srand(1);
	for (uint64_t i = 0; i < (uint64_t)h * STRIDE(w); i++) {
		frame[i] = (uint8_t)(rand() >> 7);
	}
	CHECK(!look(w, h).bars, "noise");
	free(frame);
	printf("alioth_camera_bars_test: %u checks, %u failed\n", checks, failures);
	return failures != 0;
}
