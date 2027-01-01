/* K11A linear scanout. No colours are retained, only the exact-black mask.
 * State and event ordering belong to the framebuffer's flip lock. */
#ifndef HAKIOS_MINI_IO_BLACK_H
#define HAKIOS_MINI_IO_BLACK_H

enum fb_black_kind { FB_BLACK_OK, FB_BLACK_RACE, FB_BLACK_BUSY, FB_BLACK_UBWC, FB_BLACK_SKIP };
struct fb_black_frame {
	uint32_t row[28], black;
};
struct fb_black_event {
	struct fb_black_frame frame;
	uint64_t at, stood;
	uint32_t swap, sid, fence, start, end, step;
	int whole;
	bool layout, copy;
};
struct fb_black_window {
	uint32_t zero, low, high, race, skip, edges, back, min, max, n, lost;
	uint32_t times[672]; /* 5 s at 121 Hz, plus scheduling slack */
};
struct fb_black {
	struct fb_black_window w;
	uint64_t began;
	uint32_t events, step, layouts, windows;
	bool clean, pending, armed;
};

static inline bool
fb_black_enable(uint32_t mode, bool alioth, uint32_t width, uint32_t height)
{
	return mode == 1 && alioth && width == 1080 && height == 2400;
}

static inline bool
fb_black_stable(uint32_t expected, uint32_t current, uint32_t seed, uint32_t after,
    uint32_t writing, uint32_t still_writing)
{
	return expected == current && seed == after && !writing && !still_writing;
}

/* Fixed cell centres on [0,1080) x [482,1768). Step downs retain the
 * original bit positions (column 0 in bit 0). Pitch 4320 includes the
 * firmware buffer, where the driver uses only aligned 64-bit reads. */
static inline bool
fb_black_map(struct fb_black_frame *f, const void *pixels, uint32_t pitch, uint64_t bytes, unsigned step)
{
	if (!pixels || ((uintptr_t)pixels & 7) || (pitch != 4320 && pitch != 4352) ||
	    bytes < 2400ull * pitch || step > 4) return false;
	const unsigned dx = 1u << ((step + 1) / 2), dy = 1u << (step / 2);
	f->black = 0;
	for (unsigned r = 0; r < 28; ++r) {
		uint32_t bits = 0;
		if (!(r & (dy - 1))) {
			const unsigned y = 482 + (2 * r + 1) * 1286 / 56;
			const uint8_t *line = (const uint8_t *)pixels + y * pitch;
			for (unsigned c = 0; c < 24; c += dx) {
				const unsigned x = 22 + c * 45;
				uint32_t px;
				if (pitch == 4320) {
					uint64_t pair = ((const volatile uint64_t *)line)[x / 2];
					px = (uint32_t)(pair >> ((x & 1) * 32));
				} else {
					px = ((const volatile uint32_t *)line)[x];
				}
				if (!(px & 0xffffff)) {
					bits |= 1u << c;
					++f->black;
				}
			}
		}
		f->row[r] = bits;
	}
	return true;
}

static inline uint32_t
fb_black_mid(const struct fb_black_window *w)
{
	uint32_t lo = w->min, hi = w->max;
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2, count = 0;
		for (unsigned i = 0; i < w->n; ++i) count += w->times[i] <= mid;
		if (count > w->n / 2) hi = mid;
		else lo = mid + 1;
	}
	return lo;
}

/* A missing immediate successor is unknown, never matched to the next
 * usable picture. The original latch to its successor measures one swap's
 * dwell, including any intervening refreshes of the very same front. */
static inline void
fb_black_record(struct fb_black *b, struct fb_black_event *e, const struct fb_black_frame *f,
    enum fb_black_kind kind, uint64_t at, uint32_t us)
{
	struct fb_black_window *w = &b->w;
	e->start = e->end = 0;
	e->step = b->step;
	e->at = at;
	e->layout = false;
	if (kind == FB_BLACK_UBWC || kind == FB_BLACK_OK) {
		unsigned bit = kind == FB_BLACK_UBWC ? 2u : 1u;
		e->layout = !(b->layouts & bit);
		b->layouts |= bit;
	}
	if (b->pending) {
		e->whole = kind == FB_BLACK_OK ? (int)!f->black : -1;
		e->stood = at - b->began;
		if (e->whole == 1) ++w->back;
		if (b->events <= 20) e->end = b->events;
		b->pending = false;
	}
	if (kind == FB_BLACK_OK || kind == FB_BLACK_RACE) {
		if (!w->n || us < w->min) w->min = us;
		if (us > w->max) w->max = us;
		if (w->n < sizeof(w->times)/sizeof(w->times[0])) w->times[w->n++] = us;
		else ++w->lost;
		if (us > 300 && b->step < 4) ++b->step;
	}
	if (kind != FB_BLACK_OK) {
		if (kind == FB_BLACK_RACE || kind == FB_BLACK_BUSY) ++w->race;
		else ++w->skip;
		b->clean = false;
		return;
	}
	if (!f->black) ++w->zero;
	else if (f->black <= 20) ++w->low;
	else ++w->high;
	if (b->clean && f->black > 8) {
		b->pending = true;
		b->began = at;
		++w->edges;
		if (++b->events <= 20) e->start = b->events;
	}
	b->clean = !f->black;
}

#endif
