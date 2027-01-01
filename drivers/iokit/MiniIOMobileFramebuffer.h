/*
 * Selecting the display path and checking the bytes the display controller may read.
 * Included after board.h by the framebuffer and by workbench/alioth_flip_test.c.
 */
#ifndef HAKIOS_MINI_IO_MOBILE_FRAMEBUFFER_H
#define HAKIOS_MINI_IO_MOBILE_FRAMEBUFFER_H

/* Microseconds of uptime. Only confirmed flips near the start of a scan
 * can discipline the clock. Line 2400 can stand still for over 1 ms. */
#define FB_PHASE_DELAY_US 350
struct fb_phase {
	uint64_t anchor, base;
	uint32_t frame, first, period;
};

static inline bool
fb_phase_start(struct fb_phase *p, uint32_t mode, bool fast, uint32_t measured)
{
	/* The flip path also tests period directly. A rejected restart must
	 * disarm it, and a verified restart needs a new frame counter base. */
	p->anchor = p->base = 0;
	p->frame = p->first = p->period = 0;
	if (mode != 1 || !fast || measured < 8000 || measured > 8500) return false;
	p->period = measured;
	return true;
}

static inline bool
fb_phase_latch(struct fb_phase *p, uint64_t at, uint32_t frame, uint32_t line)
{
	if (!p->period || !at || line == 0 || line > 128) return false;
	const uint32_t elapsed = frame - p->frame; /* includes wrap */
	if (!p->anchor || at > p->anchor + 64ull * p->period) {
		p->first = frame;
		p->base = at;
	} else {
		if (!elapsed || elapsed > 65 || at <= p->anchor) return false;
		const uint64_t expected = p->anchor + (uint64_t)elapsed * p->period;
		if (at + 1000 < expected || at > expected + 1000) return false;
		/* Use hardware frames, not the number of submitted swaps. */
		const uint32_t frames = frame - p->first;
		if (frames >= 32) {
			const uint64_t us = (at - p->base + frames / 2) / frames;
			if (us >= 8000 && us <= 8500) p->period = (uint32_t)us;
			p->first = frame;
			p->base = at;
		}
	}
	p->anchor = at;
	p->frame = frame;
	return true;
}

static inline uint64_t
fb_phase_next(const struct fb_phase *p, uint64_t now, uint64_t last)
{
	const uint32_t period = p->period;
	if (!period) return 0;
	if (!p->anchor) return last && last + period > now ? last + period : now + period;
	uint64_t next = p->anchor + FB_PHASE_DELAY_US;
	uint64_t earliest = now + 1;
	if (last && earliest < last + period / 2) earliest = last + period / 2;
	if (next < earliest) next += ((earliest - next + period - 1) / period) * period;
	return next;
}

static inline bool
fb_info_ready(bool registered, bool callback, bool port, bool closed, uint64_t mask)
{
	return registered && callback && port && !closed && (mask & 1);
}

/* A short diagnostic on the verified 120 Hz path. Bound both the time
 * and each source of messages, even for a client spinning in SwapWait. */
static inline bool
fb_time_window(uint32_t first, uint64_t us)
{
	return first && first <= 86400 && us >= (uint64_t)first * 1000000 &&
	    us - (uint64_t)first * 1000000 < 4000000;
}

static inline bool
fb_time_take(uint32_t first, uint64_t us, uint32_t *count, uint32_t limit)
{
	if (!fb_time_window(first, us)) return false;
	uint32_t n = __atomic_load_n(count, __ATOMIC_RELAXED);
	while (n < limit) {
		if (__atomic_compare_exchange_n(count, &n, n + 1, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return true;
	}
	return false;
}

/* Mode 1 remains the explicit wait test. Mode 2 is the narrow policy
 * for a verified native fast panel. A slot count is capacity, not proof
 * of rotation. The compositor chooses its own IOSurfaces. */
enum { FB_WAIT_DEFAULT = 2 };

static inline bool
fb_wait_enabled(unsigned mode, bool alioth, bool verified120, bool direct, unsigned slots,
    unsigned width, unsigned height)
{
	if (mode != 2) return mode != 0;
	return alioth && verified120 && direct && slots >= 3 && width == 1080 && height == 2400;
}

enum fb_swap_reply { FB_SWAP_DONE, FB_SWAP_BUSY, FB_SWAP_SLEEP };
enum { FB_WAIT_POLLS = 100, FB_WAIT_OLD_US = 100000 };

/* Compare serials modulo 2^32. The current surface has been shown but
 * cannot yet be reused. An old 'shown' query must not retire that page. */
static inline enum fb_swap_reply
fb_swap_answer(uint32_t panel, uint32_t swap, uint32_t options, uint32_t polls, uint64_t age_us)
{
	const bool shown = (options & 1u) != 0;
	const uint32_t past = panel - swap;
	if (!swap || (past < 0x80000000u && (shown || past != 0)) || (shown && age_us > FB_WAIT_OLD_US))
		return FB_SWAP_DONE;
	if (options & 0x80000000u) return FB_SWAP_BUSY;
	return polls >= FB_WAIT_POLLS ? FB_SWAP_DONE : FB_SWAP_SLEEP;
}

/* Whether to stay with a "no" for a moment (fb_swap_grace=US). CoreAnimation asks at its own tick, 120.0 Hz, whether the
 * frame before is on the panel, some seven times 150 us apart, and leaves the refresh out if it is not. The K40's panel
 * runs at 121.3 Hz, so the tick drifts through the panel's own beat every 0.8 s, and a frame that was handed to the
 * controller long ago was asked for up to a few ms before it was taken (2026-12-30: given up 0.2 and 0.5 ms too early).
 * Only for that question, only without waiting, and only for the frame ISSUED to the panel and not taken yet. */
static inline bool
fb_swap_lingers(uint32_t swap, uint32_t options, bool issued, uint32_t issued_swap, uint64_t waited_us, uint32_t grace_us)
{
	return grace_us != 0 && (options & 0x80000001u) == 0x80000001u && swap && issued && issued_swap == swap &&
	    waited_us < (grace_us > 2000 ? 2000 : grace_us);
}

enum fb_flip_action { FB_FLIP_IDLE, FB_FLIP_WAIT, FB_FLIP_ACCEPT, FB_FLIP_TIMEOUT };
enum { FB_FLIP_POLLS = 250 };

/* Check the current pending flip under the lock after each 100 us delay.
 * A client may have accepted it already, including in the last delay. */
static inline enum fb_flip_action
fb_flip_check(bool pending, bool taken, unsigned waited)
{
	if (!pending) return FB_FLIP_IDLE;
	if (taken) return FB_FLIP_ACCEPT;
	return waited >= FB_FLIP_POLLS ? FB_FLIP_TIMEOUT : FB_FLIP_WAIT;
}

/* One user client per counter set. Bucket by completion time, not GPU
 * time. A successful asynchronous send is not a user-space receipt. */
enum fb_pulse_event { FB_PULSE_VBL, FB_PULSE_END, FB_PULSE_WAIT };
struct fb_pulse {
	uint64_t bucket, due, end_us, wait_us, late_us;
	unsigned sends, errors, single, twice, other, ends, waits, busy, blocked;
};

static inline bool
fb_pulse_note(struct fb_pulse *p, struct fb_pulse *out, enum fb_pulse_event event,
    uint64_t now, uint64_t stamp, unsigned hz, bool error)
{
	const uint64_t bucket = now / 500000;
	const uint64_t us = now > stamp ? now - stamp : 0;
	const bool report = bucket != p->bucket && (p->sends || p->ends || p->waits);
	if (bucket != p->bucket) {
		if (report) *out = *p;
		p->bucket = bucket;
		p->due = p->end_us = p->wait_us = p->late_us = 0;
		p->sends = p->errors = p->single = p->twice = p->other = 0;
		p->ends = p->waits = p->busy = p->blocked = 0;
	}
	if (event == FB_PULSE_VBL) {
		if (p->sends) {
			const uint64_t d = stamp > p->due ? stamp - p->due : 0;
			const uint64_t scaled = d < 1000000 && hz <= 240 ? d * hz : 0;
			if (scaled >= 750000 && scaled < 1250000) p->single++;
			else if (scaled >= 1750000 && scaled < 2250000) p->twice++;
			else p->other++;
		}
		p->due = stamp;
		p->sends++;
		p->errors += error;
		if (us > p->late_us) p->late_us = us;
	} else if (event == FB_PULSE_END) {
		p->ends++;
		p->end_us += us;
	} else {
		p->waits++;
		p->busy += error;
		p->blocked += us >= 500;
		p->wait_us += us;
	}
	return report;
}

/* Count actual direct issues, never assume that an allocated slot is in use.
 * Each report starts a new sample. A copied frame breaks the sequence.
 * overflow counts issues with an unlisted ID, not unique IDs. */
struct fb_rotation {
	unsigned id[8], recent[4], distance[5], count, overflow;
};

static inline void
fb_rotation_issue(struct fb_rotation *r, unsigned sid)
{
	unsigned i;
	if (!sid) {
		for (i = 0; i < 4; i++) r->recent[i] = 0;
		return;
	}
	for (i = 0; i < r->count && r->id[i] != sid; i++) {}
	if (i == r->count) {
		if (i < 8) r->id[r->count++] = sid;
		else r->overflow++;
	}
	for (i = 0; i < 4 && r->recent[i] != sid; i++) {}
	r->distance[i < 4 ? i + 1 : 0]++;
	for (i = 3; i; i--) r->recent[i] = r->recent[i - 1];
	r->recent[0] = sid;
}

/* The 24B119 display client's colour requests. Observe only the inline
 * shapes we know. Never map an input descriptor or interpret floats in
 * the kernel. The signatures stay local and can only suppress log lines. */
struct fb_color_note {
	uint32_t signature;
	unsigned key;
	const char *shape;
};

static inline bool
fb_color_note_make(unsigned selector, const uint64_t *in, unsigned ni, unsigned no,
    const void *data, unsigned bytes, unsigned out_bytes, struct fb_color_note *note)
{
	unsigned required;
	note->key = 0;
	note->signature = 1;
	note->shape = "query";
	if (selector == 27) return !ni && !no && !bytes && out_bytes == 3084;
	if (selector == 57) return !ni && no == 1 && !bytes && !out_bytes;
	if (no || out_bytes || (ni && !in)) return false;
	switch (selector) {
	case 17: required = 3084; break; /* gamma */
	case 84: required = 4; break;    /* contrast path */
	case 50:                         /* brightness correction */
		if (ni != 2 || bytes) return false;
		note->signature = in[0] == 0x10000 && !in[1] ? 1 : 2;
		note->shape = note->signature == 1 ? "65536/0" : "other";
		return true;
	case 55: case 68:
		if (ni != 1 || in[0] > 255 || (selector == 68 && in[0] != 6)) return false;
		note->key = (unsigned)in[0];
		required = selector == 55 ? 72 : 8;
		break;
	default: return false;
	}
	if ((ni && selector != 55 && selector != 68) || !data || bytes != required) return false;
	const uint8_t *v = (const uint8_t *)data;
	uint32_t sig = 2166136261u ^ note->key;
	unsigned any = 0, other = 0;
	for (unsigned i = 0; i < bytes; i++) {
		any |= v[i];
		sig = (sig ^ v[i]) * 16777619u;
		if (selector == 55) {
			/* Three identical eight-byte groups separated by three
			 * groups of zeros. No assumption of a numeric encoding. */
			other |= (i / 8) % 4 ? v[i] : (v[i] ^ v[i % 8]);
		}
	}
	note->signature = sig ? sig : 1u;
	note->shape = !any ? "zero" : selector == 55 && !other ? "equal-diagonal64" : "other";
	return true;
}

struct fb_flush {
	uint32_t pipe;          /* the bit to wait for in CTL_FLUSH */
	uint32_t intf;          /* CTL_INTF_FLUSH, zero when this register must not be touched */
	uint32_t trigger;       /* CTL_FLUSH */
	bool alioth;
};

/* DPU 6 on alioth uses the command panel's auto-refresh. Only the VIG0 flush bit is written.
 * Deriving an interface index as for DPU 7 would give 55 for this board's INTF1. */
static inline bool
fb_flush_for_board(const struct hakios_board * board, uint32_t mode, struct fb_flush * flush)
{
	if (board == NULL || board->name == NULL || board->display.scanout_pipe == 0 || board->display.ctl0 == 0 ||
	    board->display.flip_region == 0 || board->display.scanout_flush_bit >= 32) {
		return false;
	}
	flush->alioth = strcmp(board->name, "alioth") == 0;
	flush->pipe = 1u << board->display.scanout_flush_bit;
	if (flush->alioth) {
		if ((mode != 1 && mode != 2) || board->soc == NULL || strcmp(board->soc, "sm8250") != 0 ||
		    !(board->features & HAKIOS_HAS_DISPLAY_SCAN) || board->backlight.type != HAKIOS_BACKLIGHT_DCS ||
		    board->backlight.video_mode || board->backlight.dsi != 0x0ae94000 || board->display.intf != 0x0ae6b800 ||
		    board->display.scanout_pipe != 0x0ae05000 || board->display.ctl0 != 0x0ae02000 ||
		    board->display.flip_region != 0x2300000 || flush->pipe != 1) {
			return false;
		}
		flush->intf = 0;
		flush->trigger = flush->pipe;
	} else {
		/* DPU 7: interfaces 0x1000 apart from 0x34000 in the display block. */
		const uint32_t offset = board->display.intf & 0xfffff;
		const uint32_t index = offset >= 0x34000 ? (offset - 0x34000) >> 12 : 1;

		if (index >= 32) {
			return false;
		}
		flush->intf = 1u << index;
		flush->trigger = flush->pipe | (1u << 31);
	}
	return true;
}

static inline bool
fb_alioth_boot(uint64_t base, uint32_t width, uint32_t height, uint32_t stride, uint32_t hz)
{
	return base == 0x9c000000 && width == 1080 && height == 2400 && stride == 4320 && hz == 60;
}

static inline bool
fb_alioth_source(uint32_t src, uint32_t xy, uint32_t stride, uint32_t dst, uint32_t scaler, uint32_t layer, uint32_t pending)
{
	const uint32_t panel = (2400u << 16) | 1080u;
	return src == panel && xy == 0 && (stride & 0xffff) == 4320 && dst == panel &&
	    (scaler & 1u) == 0 && (layer & 7u) != 0 && (pending & 1u) == 0;
}

/* Only kernel allocations in the 32-bit part of XNU's RAM. No second frame is assumed accessible in
 * the firmware reservation. Use subtraction so an untrusted address cannot wrap past the limit. */
static inline bool
fb_alioth_dma(uint64_t phys, uint64_t bytes)
{
	return phys >= 0xc0000000ULL && phys < 0x100000000ULL && (phys & 63) == 0 &&
	    bytes != 0 && bytes <= 0x100000000ULL - phys;
}

#include "MiniIOScanout.h"

#define FB_ALIOTH_PRELOAD 0x02040204u

static inline bool
fb_alioth_unscaled(uint32_t width, uint32_t height)
{
	return width == 1080 && height == 2400;
}

static inline uint32_t
fb_phase_step(uint32_t src, uint32_t dst)
{
	return (uint32_t)(((uint64_t)src << 21) / dst);
}

/* Source centre at (x + 1/2) * step - 1/2. QSEED has 24-bit steps
 * but takes just the low 21 bits of the signed initial phase. */
static inline uint32_t
fb_alioth_initial(uint32_t step)
{
	return (uint32_t)(((int32_t)step - (1 << 21)) / 2) & 0x1fffffu;
}

/* Disjoint half-open physical ranges in the 32-bit part of RAM. Do not
 * mistake the radio's or the audio DSP's device addresses for physical RAM. */
static inline bool
fb_alioth_separate(uint64_t first, uint64_t end, uint64_t start, uint64_t size)
{
	return start && start < 0x100000000ULL && size && size <= 0x100000000ULL - start &&
	    (start >= end || start + size <= first);
}

/* The parts that can use fixed physical memory are checked even if their
 * drivers start later. The QCA6390 uses lx_os_radio_memory (kernel pages
 * mapped into the radio's SMMU), and sound uses kmem_alloc. The page walk
 * in aliothPool excludes those allocations, including future ones. */
static inline bool
fb_alioth_pool_ok(const struct hakios_board *b, const char *args, uint64_t base, uint64_t length,
    uint32_t slot, uint64_t zap, uint32_t zap_size)
{
	static const char prefix[] = "debug=0x8 lowdma=0xe8000000 lowdma_mb=128 ";
	const uint64_t first = fb_alioth_pool_base(slot), end = fb_alioth_pool_limit(slot, length);
	if (base != FB_ALIOTH_XNU_BASE || !end || !args || strncmp(args, prefix, sizeof(prefix) - 1) != 0 ||
	    !b || !b->name || strcmp(b->name, "alioth") || !b->soc || strcmp(b->soc, "sm8250")) {
		return false;
	}
	/* Accept only the loader's single reservation, never a second handoff
	 * appended by the payload. Client on/off switches do not own memory. */
	for (const char *c = args + sizeof(prefix) - 1; *c;) {
		if (!strncmp(c, "lowdma", 6)) {
			return false;
		}
		while (*c && *c != ' ' && *c != '\t') {
			c++;
		}
		if (*c) {
			c++;
		}
	}
	if ((b->features & HAKIOS_HAS_WIFI_WCN6750) ||
	    ((b->features & HAKIOS_HAS_WIFI_QCA6390) && b->wifi.radio_model != 2)) {
		return false;
	}
	return fb_alioth_dma(first, end - first) &&
	    fb_alioth_separate(first, end, b->ipc.smem, b->ipc.smem_size) &&
	    fb_alioth_separate(first, end, b->rpmh.cmd_db, b->rpmh.cmd_db_size) &&
	    fb_alioth_separate(first, end, zap, zap_size) &&
	    (!(b->features & HAKIOS_HAS_ADSP) || fb_alioth_separate(first, end, b->adsp.memory, b->adsp.memory_size)) &&
	    (!(b->features & HAKIOS_HAS_SLPI) || fb_alioth_separate(first, end, b->slpi.memory, b->slpi.memory_size)) &&
	    ((!b->wifi.dsp_memory && !b->wifi.dsp_memory_size) ||
	    fb_alioth_separate(first, end, b->wifi.dsp_memory, b->wifi.dsp_memory_size));
}

/* Geometry as negotiated at flipStart, not just a plausible address. */
static inline bool
fb_alioth_frame(uint32_t enabled, uint64_t address, uint32_t width, uint32_t height, uint32_t stride, uint32_t format,
    uint32_t offset, uint32_t allocation)
{
	const uint64_t bytes = (uint64_t) height * stride;
	return stride && fb_alioth_slot(enabled, width, height, stride) && format == 0x42475241u /* BGRA */ &&
	    offset == 0 && bytes <= allocation && fb_alioth_dma(address, bytes);
}

/* A large frame always comes from a whole loader slot. In particular, no
 * address inside the copy buffer or its neighbour can qualify by alignment. */
static inline bool
fb_alioth_big_frame(uint64_t address, uint32_t allocation, uint32_t page)
{
	const uint64_t first = FB_ALIOTH_BIG_BASE + FB_ALIOTH_COPY_SIZE + page;
	return (page == 16384 || page == 4096) && address >= first && address < FB_ALIOTH_POOL_END &&
	    (address - first) % FB_ALIOTH_BIG_SLOT == 0 && allocation <= FB_ALIOTH_BIG_SLOT - page;
}


/* 24B119 kern_SwapEnd sends the 0x6e0 bytes at connection+0x18. Read
 * the original packet here, before SWAP26_SHIFT. Only the bottom layer.
 * Never guess an event from a shorter or a newer format. */
static inline bool
fb_wait_event(const uint8_t *packet, size_t len, uint32_t *port, uint64_t *target)
{
	if (!packet || len != 0x6e0) return false;
	memcpy(port, packet + 0x2a8, sizeof(*port));
	memcpy(target, packet + 0x50, sizeof(*target));
	return true;
}

/* fb_swap_guard on alioth. A pending direct flip has no buffer number. A
 * front being retired is not a repeat: by show time its successor can latch. */
enum fb_scan_role { FB_SAME, FB_NEXT, FB_ELSE, FB_ROLES };

static inline enum fb_scan_role
fb_scan_role_of(bool front, bool next, bool pending)
{
	return next ? FB_NEXT : front && !pending ? FB_SAME : FB_ELSE;
}

static inline bool
fb_full_rect(const int32_t *r, uint32_t w, uint32_t h)
{
	return r[2] <= 0 || r[3] <= 0 || (!r[0] && !r[1] && (uint32_t)r[2] == w && (uint32_t)r[3] == h);
}

/* fb_planes observes a *complete* presentation, including unchanged layers.
 * A layout match says nothing about opacity, fences or the availability of
 * a second pipe. Never use it to authorise a scanout. */
struct fb_plane_set {
	unsigned mask, found, yuv, format, rect, pool;
	uint64_t first;
	bool alias;
};

/* Zeroed rectangles are the implicit whole surface. Do not classify
 * malformed rectangles as fitting, even where the copy path tolerates them. */
static inline bool
fb_plane_whole(const int32_t *r)
{
	return !r[0] && !r[1] && ((!r[2] && !r[3]) || (r[2] == 1080 && r[3] == 2400));
}

static inline void
fb_plane_layer(struct fb_plane_set *s, unsigned i, uint64_t address, unsigned page, uint32_t format,
    unsigned planes, unsigned element, unsigned width, unsigned height, unsigned pitch,
    unsigned offset, unsigned size, uint64_t protection, const int32_t *src, const int32_t *dst)
{
	if (i >= 4) return;
	const unsigned bit = 1u << i;
	s->found |= bit;
	if (planes == 2 && (format == 0x34323066u || format == 0x34323076u)) s->yuv |= bit;
	if (protection || format != 0x42475241u || planes || element != 4) s->format |= bit;
	if (!fb_alioth_unscaled(width, height) || !fb_plane_whole(src) || !fb_plane_whole(dst)) s->rect |= bit;
	if (!fb_alioth_frame(1, address, width, height, pitch, format, offset, size) ||
	    !fb_alioth_big_frame(address, size, page)) s->pool |= bit;
	if (i == 0) s->first = address;
	if (i == 1 && address && address == s->first) s->alias = true;
}

struct fb_plane_stats {
	unsigned count[5], upper, pair01, missing, video, format, rect, pool, alias, fit;
};

static inline bool
fb_plane_note(struct fb_plane_stats *r, const struct fb_plane_set *s, bool native)
{
	unsigned n = 0;
	if (s->mask > 15) return false;
	for (unsigned v = s->mask; v; v >>= 1) n += v & 1u;
	r->count[n]++;
	r->upper += (s->mask & ~1u) != 0;
	r->missing += s->found != s->mask;
	r->video += s->yuv != 0;
	if (s->mask != 3) return false;
	r->pair01++;
	r->format += s->format != 0;
	r->rect += s->rect != 0;
	r->pool += s->pool != 0;
	r->alias += s->alias;
	if (!native || s->found != 3 || s->format || s->rect || s->pool || s->alias) return false;
	r->fit++;
	return true;
}

/* A swap can move or clear layers without drawing, or retain an old layer
 * beneath a new one. Reject only a complete replacement of the single page. */
static inline bool
fb_swap_reject(unsigned mode, enum fb_scan_role role, bool page, uint32_t previous,
    uint32_t current, uint32_t last_unlock, uint32_t unlock)
{
	return mode == 2 && role == FB_ELSE && page && previous && current == previous && unlock == last_unlock;
}

/* A second swap of the very same direct page cannot release its
 * reader. Waiting here for the next GPU write also holds up the swap
 * that could actually release it. Skip only the speculative wait. */
static inline bool
fb_repeat_direct(unsigned enabled, unsigned guard, enum fb_scan_role role, bool page,
    bool direct, bool no_event, uint32_t previous, uint32_t current, uint32_t seed, uint32_t unlock)
{
	return enabled == 1 && guard == 2 && (role == FB_SAME || role == FB_NEXT) &&
	       page && direct && no_event && previous && previous == current && seed == unlock;
}

/* A page that is neither on the panel nor next, drawn and shown before and not drawn since: CoreAnimation has gone round its
 * pages with nothing new to draw and hands over the one whose turn it is, which already holds this picture. In 326 logs of
 * iOS 27 no such swap's GPU work ever came within 16 ms of it (2027-01-01). What came later, while the page was waited for
 * 33 ms, was the beginning of the NEXT picture, and the page went on the panel half drawn. So do not wait: 1 shows it at
 * once, 2 keeps the picture that is there (CoreAnimation then takes that one for free, and draws over it). */
enum { FB_RETURN_WAIT, FB_RETURN_SHOW, FB_RETURN_KEEP, FB_RETURN_LOOK = 4 };
static inline unsigned
fb_return_direct(unsigned mode, unsigned guard, enum fb_scan_role role, bool page, bool direct, bool no_event,
    uint32_t previous, uint32_t current, uint32_t seed, uint32_t unlock)
{
	const unsigned what = mode & 3u;
	return mode < 8 && what != 3 && guard == 2 && role == FB_ELSE && page && direct && no_event && previous &&
	       previous == current && seed == unlock ? what : FB_RETURN_WAIT;
}

/* How many of 48 by 60 points, in the middle of equal cells, differ between two linear pages. */
static inline unsigned
fb_points_apart(const volatile uint8_t *a, const volatile uint8_t *b, uint32_t pitch, uint32_t width, uint32_t height)
{
	unsigned apart = 0;
	for (unsigned y = 0; y < 60; y++) {
		for (unsigned x = 0; x < 48; x++) {
			const uint64_t at = (uint64_t)((2 * y + 1) * height / 120) * pitch + (2 * x + 1) * width / 96 * 4;
			apart += *(const volatile uint32_t *)(a + at) != *(const volatile uint32_t *)(b + at);
		}
	}
	return apart;
}

/* An IOLog on this path can lose everything past byte 191. Repeat
 * (swap, sid, entered_us) so reader and console replay may interleave,
 * and mark both ends explicitly to catch a clipped last number.
 * 2a then has tid, depth, queued_us, show_us, end_us, queue_q, show_q.
 * 2b has used, write_us, prev, by, pin_us, pend_us, pwrite_us, held. */
#define FB_PAIR_LINE_A "fb-pair: 2a %u %u %llu %llu %u %llu %llu %llu %u %u!\n"
#define FB_PAIR_LINE_B "fb-pair: 2b %u %u %llu %u %llu %u %u %llu %llu %llu %u!\n"

/* Presenter-only trace. A recycled surface ID must also match the accepted
 * fence on the current object. No pointers or references survive show(). */
struct fb_pair {
	uint64_t entered, used, written;
	uint32_t sid, fence, swap;
};
struct fb_pairs {
	struct fb_pair entries[8];
	unsigned next;
};

static inline struct fb_pair *
fb_pair_prior(struct fb_pairs *p, uint32_t sid, uint32_t fence)
{
	if (sid && fence) {
		for (unsigned i = 0; i < 8; ++i) {
			if (p->entries[i].sid == sid && p->entries[i].fence == fence) return &p->entries[i];
		}
	}
	return NULL;
}

static inline void
fb_pair_accept(struct fb_pairs *p, struct fb_pair current)
{
	if (!current.sid) return;
	for (unsigned i = 0; i < 8; ++i) {
		if (p->entries[i].sid == current.sid) {
			p->entries[i] = current;
			return;
		}
	}
	p->entries[p->next++ % 8] = current;
}

static inline unsigned
fb_submit_bucket(uint64_t us)
{
	return us < 1000 ? 0 : us < 4000 ? 1 : us < 8000 ? 2 : us < 16000 ? 3 : us < 33000 ? 4 : 5;
}

#include "MiniIOPlane.h"

#endif
