/* The K40's start menu drawn with the firmware's Blt: three cards, the chosen one lit, the seconds left as a bar and a number.
 * Host-testable: PICK_BLT(pixels, x, y, w, h) puts a picture on the screen. Colours stay low: an OLED, and maybe a dark room. */
#pragma once
#include "pick_text.h"

#define PICK_W 1080
#define PICK_CARD_W 860
#define PICK_CARD_H 250
#define PICK_CARD_X ((PICK_W - PICK_CARD_W) / 2)
#define PICK_CARD_Y 760
#define PICK_CARD_STEP 300
#define PICK_RADIUS 44

static uint32_t pick_canvas[PICK_CARD_W * PICK_CARD_H];

static uint32_t
pick_mix(uint32_t under, uint32_t over, unsigned a, unsigned most)
{
	uint32_t out = 0;
	for (unsigned s = 0; s < 24; s += 8) {
		unsigned u = under >> s & 0xff, o = over >> s & 0xff;
		out |= (uint32_t)((u * (most - a) + o * a + most / 2) / most) << s;
	}
	return out;
}

/* how much of the pixel at X, Y is inside a W x H rectangle with round corners, in sixteenths */
static unsigned
pick_inside(int x, int y, int w, int h, int r)
{
	unsigned in = 0;
	if ((x >= r && x < w - r) || (y >= r && y < h - r)) return x >= 0 && y >= 0 && x < w && y < h ? 16 : 0;
	int cx = (x < r ? r : w - r) * 8, cy = (y < r ? r : h - r) * 8;
	for (int j = 1; j < 8; j += 2) {
		for (int i = 1; i < 8; i += 2) {
			int dx = x * 8 + i - cx, dy = y * 8 + j - cy;
			in += dx * dx + dy * dy <= r * r * 64;
		}
	}
	return in;
}

static void
pick_write(uint32_t *to, unsigned stride, unsigned room, unsigned x, unsigned y, struct pick_text t, uint32_t colour)
{
	unsigned px = 0, py = 0;
	if (x + t.w > stride || (y + t.h) * stride > room) return;
	for (uint32_t i = 0; i < t.n; i++) {
		unsigned a = t.runs[i] >> 4;
		for (unsigned n = (t.runs[i] & 15u) + 1; n && py < t.h; n--) {
			if (a) {
				uint32_t *p = &to[(y + py) * stride + x + px];
				*p = pick_mix(*p, colour, a, 15);
			}
			if (++px == t.w) px = 0, py++;
		}
	}
}

static void
pick_card(unsigned row, struct pick_text t, int chosen)
{
	const uint32_t fill = chosen ? 0x0d2438 : 0x0b0b0c, edge = chosen ? 0x3d8fd1 : 0x1b1b1d, ink = chosen ? 0xd6dde3 : 0x707074;
	const int line = chosen ? 5 : 2;
	for (int y = 0; y < PICK_CARD_H; y++) {
		for (int x = 0; x < PICK_CARD_W; x++) {
			unsigned out = pick_inside(x, y, PICK_CARD_W, PICK_CARD_H, PICK_RADIUS);
			unsigned in = pick_inside(x - line, y - line, PICK_CARD_W - 2 * line, PICK_CARD_H - 2 * line, PICK_RADIUS - line);
			pick_canvas[y * PICK_CARD_W + x] = pick_mix(pick_mix(0, edge, out, 16), fill, in, 16);
		}
	}
	pick_write(pick_canvas, PICK_CARD_W, PICK_CARD_W * PICK_CARD_H, (PICK_CARD_W - t.w) / 2, (PICK_CARD_H - t.h) / 2, t, ink);
	PICK_BLT(pick_canvas, PICK_CARD_X, PICK_CARD_Y + row * PICK_CARD_STEP, PICK_CARD_W, PICK_CARD_H);
}

static void
pick_words(unsigned y, const struct pick_text *t, unsigned count, unsigned gap, uint32_t colour)
{
	unsigned w = 0, h = 0, x;
	for (unsigned i = 0; i < count; i++) {
		w += t[i].w + (i ? gap : 0);
		h = t[i].h > h ? t[i].h : h;
	}
	if (w > PICK_CARD_W || h > PICK_CARD_H) return;
	for (unsigned i = 0; i < PICK_CARD_W * h; i++) pick_canvas[i] = 0;
	x = (PICK_CARD_W - w) / 2;
	for (unsigned i = 0; i < count; i++) {
		pick_write(pick_canvas, PICK_CARD_W, PICK_CARD_W * PICK_CARD_H, x, (h - t[i].h) / 2, t[i], colour);
		x += t[i].w + gap;
	}
	PICK_BLT(pick_canvas, PICK_CARD_X, y, PICK_CARD_W, h);
}

/* FIRST: the words that never change too. SECONDS of WHOLE left before Android; more than WHOLE: no countdown is shown. */
static void
pick_draw(unsigned selected, unsigned seconds, unsigned whole, int first)
{
	static const struct pick_text title = PICK_TEXT_TITLE, keys = PICK_TEXT_KEYS;
	static const struct pick_text cards[] = { PICK_TEXT_IOS165, PICK_TEXT_IOS27, PICK_TEXT_ANDROID };
	static const struct pick_text digits[] = { PICK_TEXT_DIGIT0, PICK_TEXT_DIGIT1, PICK_TEXT_DIGIT2, PICK_TEXT_DIGIT3,
		PICK_TEXT_DIGIT4, PICK_TEXT_DIGIT5, PICK_TEXT_DIGIT6 };
	const struct pick_text left[] = { digits[seconds > 6 ? 6 : seconds], PICK_TEXT_LEFT };
	const int counting = seconds <= whole;
	const unsigned lit = whole && counting ? PICK_CARD_W * seconds / whole : 0;
	if (first) {
		pick_words(560, &title, 1, 0, 0xa0a0a4);
		pick_words(PICK_CARD_Y + 3 * PICK_CARD_STEP + 60, &keys, 1, 0, 0x86868a);
	}
	for (unsigned i = 0; i < 3; i++) pick_card(i, cards[i], i == selected);
	pick_words(PICK_CARD_Y + 3 * PICK_CARD_STEP + 180, left, 2, 16, counting ? 0x86868a : 0);
	for (unsigned y = 0; y < 8; y++)
		for (unsigned x = 0; x < PICK_CARD_W; x++) pick_canvas[y * PICK_CARD_W + x] = x < lit ? 0x2f6f9f : counting ? 0x141416 : 0;
	PICK_BLT(pick_canvas, PICK_CARD_X, PICK_CARD_Y + 3 * PICK_CARD_STEP + 270, PICK_CARD_W, 8);
}
