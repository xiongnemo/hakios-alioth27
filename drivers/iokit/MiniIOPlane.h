/*
 * One optional overlay for the K40's boot configuration. Included after
 * MiniIOMobileFramebuffer.h's geometry checks. Off on every other board.
 *
 * Register definitions follow SM8250 DPU 6 in Linux msm/disp/dpu1
 * (catalog/dpu_6_0_sm8250.h, dpu_hw_catalog.c, dpu_hw_ctl.c,
 * dpu_hw_lm.c, dpu_hw_sspp.c, dpu_hw_util.c and dpu_crtc.c).
 * Do not use the later DPU's active-fetch or interface flush registers.
 */
#ifndef HAKIOS_MINI_IO_PLANE_H
#define HAKIOS_MINI_IO_PLANE_H

enum {
	FB_HWC_TOP = 0x0ae01000, FB_HWC_DMA = FB_HWC_TOP + 0x24000,
	FB_HWC_LM = FB_HWC_TOP + 0x44000,
	FB_HWC_SIZE = (2400u << 16) | 1080u,
	FB_HWC_ROUTE = 0x01000005, /* border and VIG0 at stage 4, exactly as observed */
	FB_HWC_PAIR = FB_HWC_ROUTE | (6u << 18), /* DMA0 at stage 5 */
	FB_HWC_BITS = (1u << 17) | (1u << 11) | (1u << 6) | 1u, /* CTL, DMA0, LM0, VIG0 */
};

static inline bool
fb_hwc_allowed(unsigned mode, bool alioth, bool native, unsigned hz, bool fast,
    unsigned slots, unsigned guard, unsigned wait_mode)
{
	return (mode == 1 || mode == 2) && alioth && native && hz == 60 && !fast &&
	    slots == 4 && guard == 2 && wait_mode == 1;
}

/* Offsets in the 24B119 packet before the driver's 0x48 displacement.
 * The presenter sees a retained 0x46c-byte slice, not the original. */
static inline bool
fb_hwc_events_clear(const uint8_t *slice, size_t bytes, size_t shift, bool known)
{
	if (!known || !slice || bytes != 0x46c || shift != 0x48) return false;
	for (unsigned i = 0; i < 2; i++) {
		uint32_t wait, signal;
		memcpy(&wait, slice + 0x2a8 - shift + 4 * i, sizeof(wait));
		memcpy(&signal, slice + 0x2bc - shift + 4 * i, sizeof(signal));
		if (wait || signal) return false;
	}
	return true;
}

/* A census match alone is insufficient. No retained layers, events (including
 * signal events the driver cannot retire), or synthetic completion. A second
 * check of both fences is made under the submission lock when taking readers. */
static inline bool
fb_hwc_frame(const struct fb_plane_set *s, unsigned fresh, bool events_clear,
    unsigned enabled0, unsigned enabled1, uint32_t old0, uint32_t old1, uint32_t next0, uint32_t next1)
{
	return s->mask == 3 && s->found == 3 && !s->alias && !(s->format | s->rect | s->pool | s->yuv) &&
	    (fresh & 3) == 3 && !(fresh & ~15u) && events_clear && enabled0 == 1 && enabled1 == 1 &&
	    next0 && next1 && next0 != old0 && next1 != old1;
}

/* Linux's ARGB8888 in memory is B,G,R,A. The two LUT
 * halves correspond to SM8250's linear table (sc7180_qos_linear).
 * No scaling, rotation, UBWC, multiple rectangles or colour processing. */
struct fb_hwc_field { uint16_t offset; uint32_t value; };
static const struct fb_hwc_field fb_hwc_dma[] = {
	{0x00, FB_HWC_SIZE}, {0x08, 0}, {0x0c, FB_HWC_SIZE}, {0x10, 0}, {0x24, 4352},
	{0x30, 0x237ff}, {0x34, 0x03020001}, {0x38, 1u << 31},
	{0x100, 0}, {0x104, 0}, {0x108, FB_HWC_SIZE},
	{0x110, 0}, {0x114, 0}, {0x118, FB_HWC_SIZE},
	{0x120, 0}, {0x124, 0}, {0x128, FB_HWC_SIZE},
	{0x60, 0xf}, {0x64, 0xfff0}, {0x74, 0x22335777}, {0x78, 0x00112222}, {0x6c, 1}, {0x134, 9},
};
enum { FB_HWC_FIELDS = sizeof(fb_hwc_dma) / sizeof(fb_hwc_dma[0]) };
struct fb_hwc {
	volatile uint32_t *ctl, *vig, *dma, *lm, *top;
	uint32_t saved[FB_HWC_FIELDS], address, op, blend, alpha;
	uint32_t frame, upper;
	bool audited, enabled, dirty, quarantine, timed;
	unsigned candidates, pairs, retired, fallback;
};

/* CTL0 through CTL5 fit in the existing 4 KiB mapping. A free DMA0
 * cannot be inferred from CTL0 alone. Reject other active mixers too. */
static inline bool
fb_hwc_routes(const struct fb_hwc *h, unsigned route)
{
	for (unsigned c = 0; c < 6; c++) {
		volatile uint32_t *ctl = h->ctl + c * (0x200 / 4);
		if (ctl[0x18 / 4]) return false;
		for (unsigned l = 0; l < 6; l++) {
			const unsigned layer = ctl[l == 5 ? 0x24 / 4 : l];
			if ((c || l) ? (layer & ~(1u << 24)) != 0 : layer != route) return false;
			if (ctl[0x40 / 4 + l] || ctl[0x70 / 4 + l] || ctl[0xa0 / 4 + l]) return false;
		}
	}
	return true;
}

/* Only after the board verifies GDSC, AHB and 60 Hz panel progress. Keep automatic
 * clock gating. A forced DMA0 clock, secure source or foreign routing means
 * we cannot establish ownership. Never write any of those controls. */
static inline bool
fb_hwc_layout(const struct fb_hwc *h)
{
	return !(h->top[0x2ac / 4] & (1u << 8)) &&
	    h->lm[1] == FB_HWC_SIZE && !h->vig[0x70 / 4] && !h->dma[0x70 / 4] &&
	    h->vig[0] == FB_HWC_SIZE && !h->vig[2] && h->vig[3] == FB_HWC_SIZE && !h->vig[4] &&
	    h->vig[0x30 / 4] == 0x237ff && h->vig[0x34 / 4] == 0x03020001 &&
	    !(h->vig[0x38 / 4] & 0x7fffffff) && !h->dma[0x40 / 4] &&
	    !h->dma[0xb4 / 4] && !h->dma[0x170 / 4];
}

static inline bool
fb_hwc_save(struct fb_hwc *h)
{
	if (!fb_hwc_routes(h, FB_HWC_ROUTE) || !fb_hwc_layout(h) ||
	    (h->lm[0] & ~(1u << 4)) || (h->dma[0x38 / 4] & 0x7fffffff)) return false;
	h->address = h->dma[0x14 / 4];
	h->op = h->lm[0];
	h->blend = h->lm[0x80 / 4];
	h->alpha = h->lm[0x84 / 4];
	for (unsigned i = 0; i < FB_HWC_FIELDS; i++)
		h->saved[i] = h->dma[fb_hwc_dma[i].offset / 4];
	return true;
}

/* LM0 stage 5 is at 0x80. Pixel premultiplied over the previous stages:
 * foreground constant 255, background one minus the foreground pixel alpha. */
static inline bool
fb_hwc_matches(const struct fb_hwc *h, uint32_t upper)
{
	if (!fb_hwc_routes(h, upper ? FB_HWC_PAIR : FB_HWC_ROUTE) || !fb_hwc_layout(h) ||
	    h->dma[0x14 / 4] != (upper ? upper : h->address) ||
	    h->lm[0] != (upper ? h->op | (1u << 5) : h->op) ||
	    h->lm[0x80 / 4] != (upper ? 0x600 : h->blend) ||
	    h->lm[0x84 / 4] != (upper ? 0xff0000 : h->alpha)) return false;
	for (unsigned i = 0; i < FB_HWC_FIELDS; i++) {
		if (h->dma[fb_hwc_dma[i].offset / 4] != (upper ? fb_hwc_dma[i].value : h->saved[i])) return false;
	}
	return true;
}

/* Called only with both sources held, or to remove the overlay. Mark dirty
 * before changing even one shadow register so hand-back always restores it.
 * VIG0's pitch and address join the same flush. */
static inline void
fb_hwc_stage(struct fb_hwc *h, uint32_t upper, uint32_t frame)
{
	h->dirty = true;
	h->timed = false;
	h->upper = upper;
	h->frame = frame;
	for (unsigned i = 0; i < FB_HWC_FIELDS; i++)
		h->dma[fb_hwc_dma[i].offset / 4] = upper ? fb_hwc_dma[i].value : h->saved[i];
	h->dma[0x14 / 4] = upper ? upper : h->address;
	h->lm[0x84 / 4] = upper ? 0xff0000 : h->alpha;
	h->lm[0x80 / 4] = upper ? 0x600 : h->blend;
	h->lm[0] = upper ? h->op | (1u << 5) : h->op;
	h->ctl[0] = upper ? FB_HWC_PAIR : FB_HWC_ROUTE;
}

static inline bool
fb_hwc_latched(const struct fb_hwc *h, uint32_t frame, uint32_t bottom, uint32_t stride)
{
	return h->timed && frame != h->frame && h->vig[0x14 / 4] == bottom && h->vig[0x24 / 4] == stride &&
	    fb_hwc_matches(h, h->upper);
}

#endif
