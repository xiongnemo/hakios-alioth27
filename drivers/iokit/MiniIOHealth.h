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
	uint32_t top_or, enable_or, irq_enabled, intf_mode, lm_mode, intf_frames, lm_frames;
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
	uint32_t enable = top[0x10/4];
	h->irq_enabled = (enable >> 26) & 1;
	if (enable != ~0u) h->enable_or |= enable;
	uint32_t status = top[0x14/4];
	unsigned events = 0;
	if (status == ~0u) {
		h->invalid++;
		h->consecutive = 0;
		return 0;
	}
	h->top_or |= status;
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

/* DSI0 v2.4, K11A autorefresh. No new interrupts. The TE read pointer
 * (+298 low) wraps on panel sync. The write pointer (+2b0) climbs to
 * 2400, holding there between transfers. See sde_hw_intf.c:624-631.
 * The DONE interrupt (TOP0.8) may be sticky, never use it as a clock.
 * Bracket both transitions. A second start inside a sampled burst is
 * ambiguous (could have missed a short idle); discard the joined time. */
struct fb_link_times {
	uint32_t n, min, max, uncertainty, over, near, lost;
	uint16_t us[640]; /* five seconds at up to 128 Hz */
};
struct fb_link_edge {
	uint64_t before, first;
	bool active;
};
struct fb_link_window {
	struct fb_link_times mdp, pp;
	uint32_t reads, errors, fifo, ack, timeout, phy, clk, conflict, lp, hs;
	uint32_t ticks, invalid, gaps, te, wr, late, cross, restart, pending, busy;
};
struct fb_link {
	struct fb_link_window w;
	struct fb_link_edge mdp, pp;
	uint64_t last, last_te;
	uint32_t rd, wr, windows, bad_windows, sampled, prior;
	bool valid, busy, late;
};

/* Xiaomi alioth-r-oss 2fdca387, techpack/display/msm/dsi/
 * dsi_ctrl_reg.h:11-12,35,54-57,75 and dsi_ctrl_hw_cmn.c:1021-1083.
 * Shared with backlight DCS. Even the ACK latch belongs to that client,
 * so these counts are windows WITH an error, not fresh occurrences. */
static inline bool
fb_link_errors(struct fb_link *t, const volatile uint32_t *d, uint32_t status)
{
	struct fb_link_window *w = &t->w;
	uint32_t fifo = d[0x00c/4], ack = d[0x068/4], timeout = d[0x0c0/4];
	uint32_t phy = d[0x0b4/4], clk = d[0x120/4];
	if (status == ~0u || fifo == ~0u || ack == ~0u || timeout == ~0u || phy == ~0u || clk == ~0u) {
		w->invalid++;
		return false;
	}
	w->reads++;
	w->lp = d[0x0b8/4];
	w->hs = d[0x0bc/4];
	fifo &= 0xcccc0480u;
	ack &= 0x01938000u;
	timeout &= 0x111u;
	phy &= 0x11111u;
	clk &= 0x10000u;
	status &= 0x80000000u;
	w->fifo |= fifo;
	w->ack |= ack;
	w->timeout |= timeout;
	w->phy |= phy;
	w->clk |= clk;
	w->conflict |= status;
	bool error = (fifo | ack | timeout | phy | clk | status) != 0;
	if (!t->sampled) {
		t->sampled = 1;
		t->prior = error;
	}
	if (!error) return false;
	return ++w->errors == 1;
}

static inline void
fb_link_close(struct fb_link *t)
{
	if (t->w.reads) t->windows++;
	if (t->w.errors) t->bad_windows++;
}

static inline uint32_t
fb_link_median(const struct fb_link_times *a)
{
	uint32_t lo = a->min, hi = a->max;
	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2, count = 0;
		for (uint32_t i = 0; i < a->n; i++) count += a->us[i] <= mid;
		if (count > a->n / 2) hi = mid;
		else lo = mid + 1;
	}
	return lo;
}

enum { FB_LINK_SKEW_US = 50 };
/* A full pulse is bounded by the time from first to last busy sample
 * and that between the two enclosing idle samples. No interpolation
 * through a gap. Each timestamp is at the end of the MMIO reads, so
 * the actual separation can be up to FB_LINK_SKEW_US shorter or longer.
 * "over" requires even that lower bound to exceed a TE. */
static inline bool
fb_link_pulse(struct fb_link_times *a, struct fb_link_edge *e, uint64_t now,
    uint64_t last, uint32_t period, bool was, bool on, bool joined)
{
	if (joined) {
		e->active = false;
		a->lost++;
	} else if (!was && on) {
		e->before = last;
		e->first = now;
		e->active = true;
	} else if (was && !on && e->active) {
		e->active = false;
		uint64_t low = last - e->first, high = now - e->before;
		if (high > 65535 || a->n >= sizeof(a->us) / sizeof(a->us[0])) {
			a->lost++;
			return false;
		}
		uint32_t us = (uint32_t)((high + low) / 2), err = (uint32_t)((high - low + 1) / 2) + FB_LINK_SKEW_US;
		if (err > a->uncertainty) a->uncertainty = err;
		if (!a->n || us < a->min) a->min = us;
		if (us > a->max) a->max = us;
		a->us[a->n++] = (uint16_t)us;
		if (low > period + FB_LINK_SKEW_US) return ++a->over == 1;
		if (high + FB_LINK_SKEW_US > period) a->near++;
	}
	return false;
}

enum { FB_LINK_TE = 1, FB_LINK_RESTART = 2, FB_LINK_OVER = 4, FB_LINK_ERROR = 8 };
static inline unsigned
fb_link_tick(struct fb_link *t, uint64_t now, uint32_t period, uint32_t rd,
    uint32_t wr, uint32_t status)
{
	struct fb_link_window *w = &t->w;
	/* dsi_ctrl_hw_cmn.c:1561-1569 polls bit 2. Bit 1 is command
	 * DMA (for example brightness), not MDP pixel traffic. */
	bool busy = (status & 4) != 0;
	unsigned event = 0;
	if (status == ~0u || rd == 0xffff || wr > 2400 || !period) {
		++w->invalid;
		t->valid = false;
		return 0;
	}
	++w->ticks;
	w->busy += busy;
	if (t->valid && (now <= t->last || now - t->last > period / 4)) {
		t->valid = false;
		++w->gaps;
	}
	if (!t->valid) {
		t->mdp.active = t->pp.active = t->late = false;
		t->last_te = now;
	} else {
		bool start = t->wr > wr + 1024;
		if (t->rd > rd + 1024) {
			++w->te;
			if (t->busy && busy) ++w->cross;
			t->last_te = now;
			t->late = false;
		} else if (!t->late && now - t->last_te > 2 * period + FB_LINK_SKEW_US) {
			t->late = true;
			if (++w->late == 1) event |= FB_LINK_TE;
		}
		/* CTL autorefresh, not a new software start per flip. */
		bool joined = start && t->busy && busy && t->mdp.active && now - t->mdp.first > period / 2;
		if (start) {
			++w->wr;
			if (joined && ++w->restart == 1) event |= FB_LINK_RESTART;
			if (t->wr < 2400) ++w->pending;
		}
		if (fb_link_pulse(&w->pp, &t->pp, now, t->last, period, t->wr < 2400, wr < 2400,
		    start && t->wr < 2400)) event |= FB_LINK_OVER;
		if (fb_link_pulse(&w->mdp, &t->mdp, now, t->last, period, t->busy, busy, joined))
			event |= FB_LINK_OVER;
	}
	t->busy = busy;
	t->rd = rd;
	t->wr = wr;
	t->last = now;
	t->valid = true;
	return event;
}
#endif
