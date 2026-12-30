/*
 * Alioth only. VIG0, single rectangle, 1080 x 2400, lossless UBWC 4.0.
 * The presenter owns the clock check, reader holds, SRC0 and CTL flush.
 * Do not mix this transaction with a scaler, CPU capture or second plane.
 */
#ifndef HAKIOS_MINI_IO_UBWC_H
#define HAKIOS_MINI_IO_UBWC_H

#include "MiniIOScanout.h"
#include "MiniIOShot.h"

#define FB_UBWC_PAGE        FB_SCAN_HEADER
#define FB_UBWC_PITCH       4352u
#define FB_UBWC_META_PITCH  128u
#define FB_UBWC_META        FB_SCAN_FLAGS
#define FB_UBWC_PAYLOAD     FB_SCAN_BODY
#define FB_UBWC_MAP         FB_SCAN_MAPPING

static inline bool
fb_ubwc_allowed(unsigned mode, bool alioth, bool native, unsigned slots, unsigned hwc)
{
	return mode == 1 && alioth && native && slots == FB_ALIOTH_SLOTS && !hwc;
}

/* Only omission takes the automatic path. An explicit trial can still
 * run at 60 Hz. A request for 120 is not a successful timing change. */
static inline const char *
fb_ubwc_auto_refusal(uint64_t loader, bool fast, unsigned slots, bool direct, bool saved)
{
	if (loader != SCAN_SHOT_MAGIC) return "loader ABI";
	if (!fast) return "120 Hz unverified";
	if (slots != FB_ALIOTH_SLOTS) return "four slots required";
	if (!direct) return "no direct scanout";
	if (!saved) return "native/guard/pipe checks";
	return NULL;
}

/* Linear boot still paints one frame before enabling flips. An armed UBWC
 * bottom layer cannot be painted by the CPU. Let it TRY the normal scanout
 * checks with a completed submission, without giving up the console yet. */
static inline bool
fb_try_direct(bool graphics, unsigned flips, bool saved, bool trial, bool encoded, uint32_t fence, bool quiescing)
{
	if (graphics) return flips != 0;
	return flips == 2 && saved && trial && encoded && fence && !quiescing;
}

/* MDSS globals are NOT VIG0 shadow fields. Require firmware's active
 * decoder to match Kona's UBWC 4.0 configuration before exposing any
 * compressed surface. No global write or decoder reconfiguration. See
 * sde_hw_reset_ubwc in sde_hw_top.c. Only read after the MDSS power and
 * both AHB clocks have been checked on the command-mode path. */
#define FB_UBWC_MDSS        0x0ae00000u
static inline bool
fb_ubwc_global_ok(const volatile uint32_t *mdss)
{
	return mdss && (mdss[0] >> 16) == 0x6000 && (mdss[0x58 / 4] >> 16) == 0x4000 &&
	    mdss[0x144 / 4] == (6u | (1u << 3) | (3u << 4) | (1u << 12)) &&
	    mdss[0x150 / 4] == 2 && mdss[0x154 / 4] == 1;
}

/* Four physical slots. The first page holds IOSurface state. Accept only
 * the true metadata base. Never truncate to a 32-bit bus address first. */
static inline bool
fb_ubwc_slot(uint64_t meta)
{
	const uint64_t first = FB_ALIOTH_BIG_BASE + FB_ALIOTH_COPY_SIZE + FB_UBWC_PAGE;
	return meta >= first && meta <= FB_ALIOTH_POOL_END - (FB_UBWC_MAP - FB_UBWC_PAGE) &&
	    (meta - first) % FB_ALIOTH_BIG_SLOT == 0 && FB_UBWC_MAP <= FB_ALIOTH_BIG_SLOT;
}

static inline uint32_t
fb_ubwc_pixels(uint64_t meta)
{
	return fb_ubwc_slot(meta) ? (uint32_t)(meta + FB_UBWC_META) : 0;
}

/* See Linux msm dpu_formats.c and Kona sde_formats.c. RGB payload is
 * SRC0, RGB flags SRC2. SRC1 and SRC3 stay unused, pitches 0 and 2
 * occupy the low halves of successive words. UBWC ARGB8888 and ABGR8888
 * use the same native ABGR unpack, unlike firmware's linear ARGB8888.
 * HBB is 16 - 13 on this board. SM8250 has the sc7180 macrotile QoS LUT. */
struct fb_ubwc_field { uint16_t offset; uint32_t encoded; };
static const struct fb_ubwc_field fb_ubwc_vig[] = {
	{0x18, 0}, {0x1c, 0}, {0x20, 0}, /* SRC2 substituted per flip */
	{0x24, FB_UBWC_PITCH}, {0x28, FB_UBWC_META_PITCH},
	{0x48, 0x87u | (3u << 18)}, {0x44, 1u << 30},
	{0x30, 0x800237ffu}, {0x34, 0x03010002u},
	{0x100, 0}, {0x104, 0}, {0x108, (2400u << 16) | 1080u},
	{0x110, 0}, {0x114, 0}, {0x118, (2400u << 16) | 1080u},
	{0x120, 0}, {0x124, 0}, {0x128, (2400u << 16) | 1080u},
	{0x134, 0xf}, /* CDP read, metadata, tile amortization, 64 ahead */
	{0x60, 0xffff}, {0x64, 0xff00}, {0x74, 0x44556677}, {0x78, 0x00112233}, {0x6c, 1},
	{0x38, 0x80000001u}, /* pixel extension override, BWC_EN */
};
enum { FB_UBWC_FIELDS = sizeof(fb_ubwc_vig) / sizeof(fb_ubwc_vig[0]) };
struct fb_ubwc {
	volatile uint32_t *vig;
	uint32_t linear[FB_UBWC_FIELDS];
	uint32_t meta, frame;
	bool saved, dirty, timed;
};

/* Only called with the display clock checked. Never acknowledge or clear a
 * decoder fault: keep it visible, and still allow return to linear scanout. */
static inline uint32_t
fb_ubwc_error(const struct fb_ubwc *s)
{
	return s->vig[0x138 / 4];
}

static inline bool
fb_ubwc_geometry(const volatile uint32_t *vig)
{
	const uint32_t size = (2400u << 16) | 1080u;
	return vig[0] == size && !vig[2] && vig[3] == size && !vig[4] &&
	    !vig[0x40 / 4] && !vig[0x70 / 4] && !vig[0xb4 / 4] &&
	    !vig[0x170 / 4] && !(vig[0xa04 / 4] & 1u);
}

static inline uint32_t
fb_ubwc_value(const struct fb_ubwc *s, unsigned i)
{
	return !s->meta ? s->linear[i] :
	    fb_ubwc_vig[i].offset == 0x1c ? s->meta : fb_ubwc_vig[i].encoded;
}

static inline bool
fb_ubwc_matches(const struct fb_ubwc *s)
{
	if (!s->saved || !fb_ubwc_geometry(s->vig)) return false;
	for (unsigned i = 0; i < FB_UBWC_FIELDS; ++i) {
		if (s->vig[fb_ubwc_vig[i].offset / 4] != fb_ubwc_value(s, i)) return false;
	}
	return true;
}

/* Save the firmware state exactly once. Exclude unknown pipe ownership and
 * stale faults before allocating a single compressed slot. The caller has
 * already checked the CTL route, source address and progress. */
static inline bool
fb_ubwc_save(struct fb_ubwc *s, volatile uint32_t *vig)
{
	if (!s || s->saved || !vig || !fb_ubwc_geometry(vig) || vig[0x138 / 4] ||
	    vig[0x24 / 4] != 4320 || vig[0x30 / 4] != 0x237ff ||
	    vig[0x34 / 4] != 0x03020001 || (vig[0x38 / 4] & 0x7fffffffu)) return false;
	s->vig = vig;
	s->meta = 0;
	s->dirty = s->timed = false;
	for (unsigned i = 0; i < FB_UBWC_FIELDS; ++i) s->linear[i] = vig[fb_ubwc_vig[i].offset / 4];
	s->saved = true;
	if (!fb_ubwc_matches(s)) s->saved = false;
	return s->saved;
}

/* Caller follows with SRC0 and the usual CTL flush. A zero metadata base
 * requests a full restore, including after an interrupted shadow update.
 * While compressed, rotation changes only SRC2 here. The pipe never sees
 * the new SRC2 independently of SRC0. */
static inline bool
fb_ubwc_stage(struct fb_ubwc *s, uint64_t meta)
{
	if (!s->saved || !fb_ubwc_geometry(s->vig)) return false;
	if (meta && (!fb_ubwc_slot(meta) || fb_ubwc_error(s) || !fb_ubwc_matches(s) ||
	    (s->meta && s->vig[0x14 / 4] != fb_ubwc_pixels(s->meta)))) return false;
	const bool rotate = meta && s->meta;
	s->dirty = true;
	s->timed = false;
	s->meta = (uint32_t)meta;
	for (unsigned i = 0; i < FB_UBWC_FIELDS; ++i) {
		const unsigned off = fb_ubwc_vig[i].offset;
		if (!rotate || off == 0x1c) s->vig[off / 4] = fb_ubwc_value(s, i);
	}
	return true;
}

/* The caller also verifies CTL_FLUSH consumption. Check the address pair,
 * complete register set and frame advance before retiring either reader. */
/* Whether the presenter stays with a flip it has just issued until the panel has taken it (at most three refreshes, on
 * average most of one: 6 ms a frame, 2026-12-30, where a linear frame takes 0.04). MODE 1 always. MODE 0 for the first
 * frames and on the way back to the firmware's layout, which nothing else confirms; every other flip is confirmed with
 * the same checks by pollFlipSettle, and at the latest before the next one is issued. */
static inline bool
fb_ubwc_settles(const struct fb_ubwc *s, uint32_t mode, uint32_t confirmed)
{
	return s->dirty && (mode != 0 || !s->meta || confirmed < 8);
}

static inline bool
fb_ubwc_latched(const struct fb_ubwc *s, uint32_t frame, uint32_t address)
{
	return s->dirty && s->timed && s->frame != frame && address &&
	    (!s->meta || (fb_ubwc_pixels(s->meta) == address && !fb_ubwc_error(s))) &&
	    s->vig[0x14 / 4] == address && fb_ubwc_matches(s);
}

#endif
