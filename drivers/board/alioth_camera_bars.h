/*
 * What a RAW10 picture of a sensor's says of the way it came: read where the camera wrote it, a few lines of it, no copy.
 *
 * A sensor told to (0x0600 = 2, SMIA's test_pattern_mode) sends eight upright bars in place of its picture, each primary of
 * them nearly nothing or nearly all: white, yellow, cyan, green, magenta, red, blue, black. Every one of them in its turn,
 * with its edges at the same place at the top and at the bottom, is a receiver that has the lanes in their order, a line's
 * length and a line's stride right, and which site of a cell is which colour. A sensor that turns its picture round may send
 * them the other way round or with another colour first: found out here and said, not assumed.
 */
#ifndef HAKIOS_ALIOTH_CAMERA_BARS_H
#define HAKIOS_ALIOTH_CAMERA_BARS_H

#include "cache.h"

#define AC_BANDS        7               /* pairs of lines looked at, from top to bottom */
#define AC_RUNS         24              /* more changes of colour than that in a line are no bars */
#define AC_RUN_CELLS    4               /* a colour counts from its fourth cell on: an edge between two cells is none */
#define AC_BARS_RANGE   512             /* bars lie at least half the scale apart */

struct alioth_cam_look {
	uint16_t low, high;             /* between which 96 of 100 values lie */
	uint16_t mean[4];               /* of a cell's four sites: the upper left, the upper right, the lower two */
	uint16_t eighth[8][4];          /* the same for each eighth of the width, from the left */
	int order;                      /* the order the bars are whole in: 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR; -1: in none */
	bool mirrored;                  /* black first */
	unsigned runs, strange, drift;  /* bars in a line; cells in a thousand that are no bar's; how far an edge moves, in cells */
	bool bars;
};

static inline unsigned
ac_raw10(const uint8_t *line, uint32_t x)
{
	const uint8_t *group = line + x / 4 * 5;

	return (unsigned)group[x & 3] << 2 | (group[4] >> 2 * (x & 3) & 3);
}

static inline const uint8_t *
ac_band(const uint8_t *frame, uint32_t height, uint32_t stride, unsigned band)
{
	return frame + (uint64_t)stride * ((uint64_t)height * (2 * band + 1) / (2 * AC_BANDS) & ~1u);
}

/* the bars in one order of colours; false where a line is no row of bars, or another line's are elsewhere */
static bool
ac_bars_in(const uint8_t *frame, uint32_t width, uint32_t height, uint32_t stride, unsigned order, struct alioth_cam_look *l)
{
	static const uint8_t place[8] = { 7, 5, 3, 1, 6, 4, 2, 0 };     /* of red | green << 1 | blue << 2 in the row of bars */
	const unsigned quarter = (l->high - l->low) / 4u, red = order, blue = 3 - order, green = red == 0 || red == 3 ? 1 : 0;
	uint8_t colour[AC_RUNS] = { 0 };
	uint16_t edge[AC_RUNS] = { 0 };
	unsigned strange = 0, drift = 0, first_runs = 0, step = 0;

	for (unsigned band = 0; band < AC_BANDS; band++) {
		const uint8_t *upper = ac_band(frame, height, stride, band), *lower = upper + stride;
		unsigned runs = 0, now = 8, next = 8, count = 0;
		uint32_t at = 0;

		for (uint32_t cell = 0; cell < width / 2; cell++) {
			const unsigned v[4] = { ac_raw10(upper, 2 * cell), ac_raw10(upper, 2 * cell + 1), ac_raw10(lower, 2 * cell),
			                        ac_raw10(lower, 2 * cell + 1) };
			unsigned full = 0, grey = 0;

			for (unsigned i = 0; i < 4; i++) {
				full |= (v[i] + quarter >= l->high) << i;
				grey |= v[i] + quarter < l->high && v[i] > l->low + quarter;
			}
			if (grey || (full >> green & 1) != (full >> (3 - green) & 1)) {
				strange++;
				continue;
			}
			const unsigned c = place[(full >> red & 1) | (full >> green & 1) << 1 | (full >> blue & 1) << 2];

			if (c == now) {
				count = 0;
				next = 8;
				continue;
			}
			if (c != next) {
				next = c;
				count = 0;
				at = cell;
			}
			if (++count < AC_RUN_CELLS) {
				continue;
			}
			if (runs == AC_RUNS) {
				return false;
			}
			if (band == 0) {
				/* (each bar the next of the row, always the same way round; after the last the first again) */
				if (runs == 1) {
					step = (c - now) & 7;
				}
				if (runs && (((c - now) & 7) != step || (step != 1 && step != 7))) {
					return false;
				}
				colour[runs] = (uint8_t)c;
				edge[runs] = (uint16_t)at;
			} else {
				unsigned moved = runs < first_runs ? (at > edge[runs] ? at - edge[runs] : edge[runs] - at) : ~0u;

				if (runs >= first_runs || colour[runs] != c) {
					return false;
				}
				drift = moved > drift ? moved : drift;
			}
			runs++;
			now = c;
			next = 8;
			count = 0;
		}
		if (band == 0) {
			first_runs = runs;
		}
		if (runs != first_runs) {
			return false;
		}
	}
	l->runs = first_runs;
	l->drift = drift;
	l->strange = (unsigned)((uint64_t)strange * 1000 / (AC_BANDS * (uint64_t)(width / 2)));
	l->mirrored = step == 7;
	return first_runs >= 8 && drift <= AC_RUN_CELLS && l->strange <= 20;
}

/* The picture looked at. `width' is a multiple of four, and the lines looked at are `stride' apart from `frame' on. */
static void
alioth_cam_look(const uint8_t *frame, uint32_t width, uint32_t height, uint32_t stride, struct alioth_cam_look *l)
{
	static uint32_t often[1024];
	uint64_t sum[8][4] = { { 0 } };
	uint32_t cells[8] = { 0 }, all = AC_BANDS * (width / 2) * 4, seen = 0;

	*l = (struct alioth_cam_look){ .order = -1 };
	for (unsigned v = 0; v < 1024; v++) {
		often[v] = 0;
	}
	for (unsigned band = 0; band < AC_BANDS; band++) {
		const uint8_t *upper = ac_band(frame, height, stride, band);

		/* (the camera writes past the processor's caches) */
		hakios_cache_flush((uintptr_t)upper, (uintptr_t)upper + 2 * stride);
		for (uint32_t cell = 0; cell < width / 2; cell++) {
			unsigned e = (unsigned)((uint64_t)cell * 16 / width);

			for (unsigned i = 0; i < 4; i++) {
				unsigned v = ac_raw10(upper + (i >> 1) * stride, 2 * cell + (i & 1));

				often[v]++;
				sum[e][i] += v;
			}
			cells[e]++;
		}
	}
	l->high = 1023;
	for (unsigned v = 0; v < 1024; v++) {
		if (seen <= all / 50) {
			l->low = (uint16_t)v;
		}
		seen += often[v];
		if (seen >= all - all / 50) {
			l->high = (uint16_t)v;
			break;
		}
	}
	for (unsigned i = 0; i < 4; i++) {
		uint64_t whole = 0;

		for (unsigned e = 0; e < 8; e++) {
			l->eighth[e][i] = cells[e] ? (uint16_t)(sum[e][i] / cells[e]) : 0;
			whole += sum[e][i];
		}
		l->mean[i] = (uint16_t)(whole / (all / 4));
	}
	if (l->high < l->low + AC_BARS_RANGE) {
		return;
	}
	for (unsigned order = 0; order < 4 && !l->bars; order++) {
		l->bars = ac_bars_in(frame, width, height, stride, order, l);
		if (l->bars) {
			l->order = (int)order;
		}
	}
}

#endif /* HAKIOS_ALIOTH_CAMERA_BARS_H */
