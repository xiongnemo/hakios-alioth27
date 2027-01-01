/* SM8250 only. Offsets from sde_hwio.h, sde_hw_interrupts.c,
 * sde_hw_intf.c, sde_hw_lm.c and sde_hw_util.h (Kona). The interrupt
 * belongs to MDP_SSPP_TOP0 at MDSS + 0x1000. INTF1 is not a DPU7 IRQ bank. */
#ifndef HAKIOS_MINI_IO_HEALTH_H
#define HAKIOS_MINI_IO_HEALTH_H

enum { FB_HEALTH_UR = 1u << 26, FB_HEALTH_UNDER = 1, FB_HEALTH_CHANGE = 2 };
struct fb_health_key {
	uint32_t latch, swap, sid, writer, seed;
};
struct fb_health {
	struct fb_health_key last;
	uint32_t frame, source, crc, consecutive;
	uint32_t polls, missed, previous, under, changed, compared, unavailable, invalid, raced;
	uint32_t irq_enabled, intf_mode, lm_mode, intf_frames, lm_frames;
	bool active;
};

/* Free-running one-frame data only. An unarmed MISR, static result of a
 * past capture or multi-frame accumulator cannot check repeat scans.
 * Never arm, clear, or change the input mux to get a result. */
static inline bool
fb_health_misr(uint32_t ctrl, bool intf)
{
	return (ctrl & 0x800007ffu) == 0x80000301u && (!intf || (ctrl & (1u << 24)));
}

static inline unsigned
fb_health_sample(struct fb_health *h, volatile uint32_t *top, const volatile uint32_t *intf,
    const volatile uint32_t *lm, uint32_t frame, struct fb_health_key k, bool quiet)
{
	if (h->active && frame == h->frame) return 0;
	uint32_t delta = frame - h->frame;
	bool first = !h->active || delta > 0x7fffffffu;
	if (!first) h->missed += delta - 1;
	h->active = true;
	h->polls++;
	h->frame = frame;
	h->irq_enabled = (top[0x10/4] >> 26) & 1;
	uint32_t status = top[0x14/4];
	unsigned events = 0;
	if (status == ~0u) {
		h->invalid++;
		h->consecutive = 0;
		return 0;
	}
	if (status & FB_HEALTH_UR) {
		/* W1C, never read/modify/write or acknowledge VSYNC (bit 27). */
		top[0x18/4] = FB_HEALTH_UR;
		if (first) ++h->previous;
		else {
			++h->under;
			events |= FB_HEALTH_UNDER;
		}
	}
	h->intf_mode = intf[0x180/4];
	h->lm_mode = lm[0x310/4];
	uint32_t src = fb_health_misr(h->intf_mode, true) ? 1u : fb_health_misr(h->lm_mode, false) ? 2u : 0u;
	uint32_t crc = 0;
	if (src == 1) {
		++h->intf_frames;
		crc = intf[0x184/4];
	} else if (src == 2) {
		++h->lm_frames;
		crc = lm[0x314/4];
	} else ++h->unavailable;

	/* The first MISR after a latch can still represent the previous
	 * transfer. Require one complete quiet transfer for the reference. */
	bool same = !first && delta == 1 && src == h->source && h->last.latch == k.latch &&
	    h->last.swap == k.swap && h->last.sid == k.sid && h->last.writer == k.writer &&
	    h->last.seed == k.seed;
	if (intf[0xac/4] != frame) {
		quiet = false;
		h->raced++;
	}
	if (!same) h->consecutive = 0;
	if (!quiet || !src) h->consecutive = 0;
	else if (h->consecutive < 2) ++h->consecutive;
	else {
		++h->compared;
		if (crc != h->crc) {
			++h->changed;
			events |= FB_HEALTH_CHANGE;
		}
	}
	h->last = k;
	h->source = src;
	h->crc = crc;
	return events;
}
#endif
