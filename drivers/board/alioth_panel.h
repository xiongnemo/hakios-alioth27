/*
 * K11A 38 08 0a only. Include in adreno.c after alioth_measure(). The caller
 * owns display start/stop and VIG0. No concurrent flips or DSI writers while
 * changing timing. Switch only after the firmware scanout and flip buffers
 * have been checked. An optional one-way comparison keeps the published
 * mode and the held surface while changing panel timing. On exit restore
 * VIG0 first, then call alioth_panel_restore() while its clocks are still on.
 *
 * Timings, DCS packets, PLL1, DRV2 and MMCX from the same board's measured
 * iOS 16.5 path (alioth_dsi.c and umi_rpmh.c). No PLL programming or changes
 * to the GIC, DSI link rate, DPU fetch addresses or shared DDR bandwidth votes.
 */
#ifndef HAKIOS_ALIOTH_PANEL_H
#define HAKIOS_ALIOTH_PANEL_H
#include "cmd_db.h"
#include "rpmh.h"
#include "qcom_icc.h"

enum {
	K11A_SYNC60 = 0x180085, K11A_SYNC120 = 0x180040,
	K11A_MDP300 = 0x100403, K11A_MDP400 = 0x100402,
	K11A_MDP_CMD = 0x20c8, K11A_MDP_CFG = 0x20cc,
	K11A_DMA = 0x03c, K11A_LENGTH = 0x04c, K11A_INT = 0x110,
	K11A_TPG = 0x15c, K11A_FIFO = 0x17c, K11A_RESET = 0x1ec,
	K11A_MMCX = 0x30080, K11A_ACTIVE1 = 0x2a0, K11A_CMD_STATUS = 0x3c
};

struct alioth_panel_sample {
	uint32_t edges, sent, periods, period_us, mdp_hz;
	uint64_t us;
};

struct alioth_panel {
	const char *error;
	struct alioth_display display;
	vm_offset_t cc, dsi, tcs;
	vm_offset_t meter_cc, meter_gcc, meter_xo;
	uint32_t sync, cfg, irq, length, level, packets;
	uint32_t version, ctrl, dma, trig, tpg, pll, rcg, solver, geometry, int_ctrl;
	struct alioth_panel_sample before, after, restored;
	uint32_t brief_hz, disp_sel, gcc_sel;
	bool tried, voted, quarantined, active, meter_only, measured;
	volatile bool pending, panel_changed, fifo_dirty;
};

/* adreno.c uses exact ldr/str forms. Boundaries between devices and
 * commands also need device barriers, including on the single-CPU exit. */
static inline void
k11a_write(vm_offset_t reg, uint32_t value)
{
#ifndef HAKIOS_MMIO_TEST
	__asm__ volatile("dmb oshst" ::: "memory");
#endif
	wr(reg, value);
#ifndef HAKIOS_MMIO_TEST
	__asm__ volatile("dsb sy" ::: "memory");
#endif
}

static inline bool
k11a_live(const struct alioth_panel *p)
{
	return alioth_clocked(&p->display) && rd(p->display.gdsc) != 0xffffffffu &&
	    (rd(p->cc + 0x200c) & (CBCR_ENABLE | CBCR_OFF)) == CBCR_ENABLE;
}

static inline bool
k11a_pll(const struct alioth_panel *p)
{
	/* Lucid PLL1: locked, output enabled, 19.2 MHz * (31 + 1/4). */
	return k11a_live(p) && (rd(p->cc + 0x1000) & 0x80000001u) == 0x80000001u &&
	    (rd(p->cc + 0x1004) & 0xffff) == 31 && (rd(p->cc + 0x1040) & 0xffff) == 0x4000;
}

/* K11A's write pointer climbs to 2400 and holds until the next
 * transfer. Use that independent observation to reject a frozen or
 * implausible counter even when the TE count field stays at zero. */
static bool
k11a_period(struct alioth_panel *p, struct alioth_panel_sample *s, uint32_t hz)
{
	uint64_t start = now_us(), last = 0;
	uint32_t total = 0, previous = 0;
	for (unsigned i = 0; i < 1500; i++) {
		if (!k11a_live(p)) return false;
		uint32_t line = rd(p->display.intf + 0x2b0) & 0xffff;
		uint64_t now = now_us();
		if (line > 2400) return false;
		if (now - start > 60000) break;
		if (previous == 2400 && line < 128) {
			if (last) {
				uint64_t interval = now - last;
				if (interval * (hz - 5) >= 1000000 || interval * (hz + 6) <= 1000000) return false;
				total += (uint32_t)interval;
				s->periods++;
			}
			last = now;
		}
		previous = line;
		spin_us(40);
	}
	if (s->periods) s->period_us = total / s->periods;
	return s->periods >= (hz == 120 ? 4u : 2u);
}

static bool
k11a_sample(struct alioth_panel *p, struct alioth_panel_sample *s, uint32_t hz, bool exiting)
{
	vm_offset_t i = p->display.intf;
	if (!k11a_live(p)) return false;
	uint32_t edges = rd(i + 0x298) >> 16, sent = rd(i + 0xac);
	uint64_t start = now_us();
	/* Keep the loader path bounded, with interrupts off. */
	if (exiting) spin_us(68000);
	else sleep_ms(500);
	if (!k11a_live(p)) return false;
	s->edges = ((rd(i + 0x298) >> 16) - edges) & 0xffff;
	s->sent = rd(i + 0xac) - sent;
	s->us = now_us() - start;
	if (exiting) return s->us >= 68000 && s->us <= 76000 && s->sent >= 3 && s->sent <= 5;
	/* The high half of 0x298 stayed zero even at 61 transfers in 501 ms
	 * on K11A. A nonzero edge count must agree with INTF_FRAME_COUNT.
	 * With TE from the pin and autorefresh=1, count transfers, not UI frames. */
	uint32_t diff = s->edges > s->sent ? s->edges - s->sent : s->sent - s->edges;
	return s->us >= 450000 && s->us <= 1000000 && (!s->edges || diff <= 1) &&
	    (uint64_t)s->sent * 1000000 >= (hz - 4) * s->us &&
	    (uint64_t)s->sent * 1000000 <= (hz + 5) * s->us &&
	    k11a_period(p, s, hz);
}

/* Never use a hard-coded voltage index. The measured command database has
 * a 32-byte table, containing 0,64,128,192,256,384 and padding. A different
 * layout, an alias, a changed address or an unaudited level is diagnostic only. */
static bool
k11a_nom(const struct cmd_db_header *db, uint32_t size, uint32_t *index)
{
	static const uint16_t corners[16] = { 0, 64, 128, 192, 256, 384 };
	unsigned matches = 0;
	if (!db || size != 0x20000 || !hakios_cmd_db_valid(db) || db->version != 1 || (db->reserved & 1)) return false;
	for (unsigned s = 0; s < CMD_DB_SLAVES; ++s) {
		const struct cmd_db_slave *slave = &db->slave[s];
		if (!slave->id) continue;
		if (slave->id < CMD_DB_ARC || slave->id > CMD_DB_BCM || (slave->header_offset & 3) ||
		    slave->count > CMD_DB_MOST_ENTRIES || slave->data_offset > size - sizeof(*db)) return false;
		for (unsigned j = 0; j < slave->count; ++j) {
			const struct cmd_db_entry *entry = hakios_cmd_db_entry(db, size, s, j);
			if (!entry) return false;
			if (memcmp(entry->id, "mmcx.lvl", 8)) continue;
			unsigned length;
			const uint8_t *data = hakios_cmd_db_data(db, size, s, entry, &length);
			if (++matches > 1 || slave->id != CMD_DB_ARC || entry->address != K11A_MMCX ||
			    !data || length != sizeof(corners) || memcmp(data, corners, sizeof(corners))) return false;
		}
	}
	if (matches != 1) return false;
	for (unsigned i = 0; i < 16; i++) {
		if (corners[i] == 256) {
			*index = i;
			return true;
		}
	}
	return false;
}

static bool
k11a_sync(vm_offset_t addr, uint32_t value)
{
	k11a_write(addr, value);
	for (unsigned i = 0; i < 1000; i++) {
		if (rd(addr) == value) return true;
		spin_us(1);
	}
	return false;
}

/* Require both ACTIVE slots idle under the common lock. Use only the second
 * so an indeterminate command never leaves the generic clients' slot busy. */
static bool
k11a_slots(vm_offset_t tcs)
{
	if (rd(tcs + TCS_IRQ_ENABLE) == 0xffffffffu || (rd(tcs + TCS_IRQ_STATUS) & 3)) return false;
	for (unsigned n = 0; n < 2; ++n) {
		vm_offset_t slot = tcs + n * K11A_ACTIVE1;
		if (rd(slot + TCS_STATUS) != 1 || (rd(slot + TCS_CONTROL) & ~TCS_CONTROL_ENABLE) ||
		    rd(slot + TCS_WAIT_FOR_COMPLETION) || rd(slot + TCS_CMD_ENABLE)) return false;
	}
	return true;
}

/* The regular lookup takes the first match. Require exactly one entry
 * with this name or address, to avoid touching a different shared vote. */
static bool
k11a_unique_bcm(const struct cmd_db_header *db, uint32_t size, const struct hakios_icc_bcm *b)
{
	unsigned matches = 0;
	for (unsigned s = 0; s < CMD_DB_SLAVES; ++s) {
		if (!db->slave[s].id) continue;
		for (unsigned i = 0; i < db->slave[s].count; ++i) {
			const struct cmd_db_entry *e = hakios_cmd_db_entry(db, size, s, i);
			if (!e) return false;
			if (e->address == b->address || !strncmp((const char *)e->id, b->name, sizeof(e->id))) ++matches;
		}
	}
	return matches == 1;
}

/* board/rpmh.h's normal sender enables completion IRQs and can reuse the
 * first slot after a timeout. Here require the stronger 16.5 conditions.
 * Mask only our source. With no IRQ latch, require observed progress before
 * trusting the command status. Never retry or dismantle an uncertain TCS. */
static bool
k11a_vote_locked(struct alioth_panel *p, const uint32_t *address, const uint32_t *data, unsigned count)
{
	vm_offset_t base = p->tcs, slot = base + K11A_ACTIVE1;
	/* One MMCX command, or both MM commands in one trigger. */
	if ((count != 1 && count != 2) || !k11a_slots(base) || p->quarantined) return false;
	uint32_t mask = (1u << count) - 1;
	uint32_t irq = rd(base + TCS_IRQ_ENABLE), control = rd(slot + TCS_CONTROL);
	p->quarantined = true;
	if (!k11a_sync(base + TCS_IRQ_ENABLE, irq & ~2u)) return false;
	if (!k11a_slots(base)) {
		p->quarantined = !k11a_sync(base + TCS_IRQ_ENABLE, (rd(base + TCS_IRQ_ENABLE) & ~2u) | (irq & 2));
		return false;
	}
	for (unsigned n = 0; n < count; n++) {
		if (!k11a_sync(slot + TCS_CMD_MSGID(n), MSGID_WRITE_4_BYTES | MSGID_RESPONSE) ||
		    !k11a_sync(slot + TCS_CMD_ADDR(n), address[n]) ||
		    !k11a_sync(slot + TCS_CMD_DATA(n), data[n])) return false;
	}
	if (!k11a_sync(slot + TCS_WAIT_FOR_COMPLETION, mask) || !k11a_sync(slot + TCS_CMD_ENABLE, mask) ||
	    !k11a_sync(slot + TCS_CONTROL, 0) || !k11a_sync(slot + TCS_CONTROL, TCS_CONTROL_ENABLE)) return false;
	k11a_write(slot + TCS_CONTROL, TCS_CONTROL_ENABLE | TCS_CONTROL_TRIGGER);
	bool progress = false, done = false;
	for (unsigned i = 0; i < 100000; ++i) {
		uint32_t idle = rd(slot + TCS_STATUS), cmd = rd(slot + K11A_CMD_STATUS), pending = rd(base + TCS_IRQ_STATUS);
		if (idle == 0xffffffffu || cmd == 0xffffffffu || pending == 0xffffffffu) break;
		bool complete = (cmd & 0x10100) == 0x10100;
		if (count == 2) {
			uint32_t second = rd(slot + K11A_CMD_STATUS + (TCS_CMD_MSGID(1) - TCS_CMD_MSGID(0)));
			if (second == 0xffffffffu) break;
			complete &= (second & 0x10100) == 0x10100;
		}
		progress |= !idle || !complete;
		if (idle == 1 && complete && (progress || (pending & 2))) {
			done = true;
			break;
		}
		spin_us(1);
	}
	if (!done) {
		if (count == 2) p->error = "fb_bw timeout, vote unknown";
		return false;
	}
	if (count == 1) p->voted = true;
	else p->error = "fb_bw acknowledged, slot cleanup failed";
	if (!k11a_sync(slot + TCS_CONTROL, TCS_CONTROL_ENABLE) || !k11a_sync(slot + TCS_CONTROL, control) ||
	    !k11a_sync(slot + TCS_CMD_ENABLE, 0) || !k11a_sync(slot + TCS_WAIT_FOR_COMPLETION, 0)) return false;
	k11a_write(base + TCS_IRQ_CLEAR, 2);
	if ((rd(base + TCS_IRQ_STATUS) & 2) ||
	    !k11a_sync(base + TCS_IRQ_ENABLE, (rd(base + TCS_IRQ_ENABLE) & ~2u) | (irq & 2))) return false;
	p->quarantined = false;
	return true;
}

/* fb_bw=1 (default off) requests maximum average and peak bandwidth on
 * MM0/MM1 once before the K11A 120 Hz switch, held until reset. */
/* kona-bus.dtsi puts MDP0/1 on MM1 and their HF outlet on MM0.
 * Neither resource is a mask in sm8250's ICC driver. As with ddr.c,
 * request both 14-bit maxima.
 * No previous APPS aggregate is known. Keep this request until reset,
 * even if a later step fails. Neither restore nor loader exit sends it. */
static bool
k11a_fb_bw(struct alioth_panel *p, const struct cmd_db_header *db, uint32_t size)
{
	uint32_t enable = 0;
	if (!PE_parse_boot_argn("fb_bw", &enable, sizeof(enable)) || enable != 1) return true;

	struct hakios_icc_bcm mm[2] = { 0 };
	struct hakios_icc_bcm *both[] = { &mm[0], &mm[1] };
	p->error = "fb_bw refused";
	for (unsigned i = 0; i < 2; ++i) {
		struct hakios_icc_bcm *b = both[i];
		const char *name = i ? "MM1" : "MM0";
		if (!hakios_icc_find(b, db, size, name, 0)) {
			hakios_say("fb_bw: %s missing or invalid BCM, nothing sent\n", name);
			return false;
		}
		hakios_say("fb_bw: %s address=%#x unit=%u width=%u vcd=%u\n",
		    name, b->address, b->unit, b->width, b->vcd);
		/* Reject mask-like data (e.g. ACV), unaligned and non-BCM addresses. */
		if (b->unit <= 1 || b->width <= 1 || (b->address >> 16) != CMD_DB_BCM || (b->address & 3)) {
			hakios_say("fb_bw: %s invalid bandwidth resource, nothing sent\n", name);
			return false;
		}
		if (!k11a_unique_bcm(db, size, b)) {
			hakios_say("fb_bw: ambiguous %s name or address, nothing sent\n", name);
			return false;
		}
		hakios_icc_raw(b, BCM_TCS_CMD_VOTE_MASK, BCM_TCS_CMD_VOTE_MASK);
	}

	/* Keep the ICC encoding and VCD order, but leave ACTIVE0 to DDR.
	 * No other client may recycle an outstanding request on timeout. */
	uint32_t address[2], data[2];
	unsigned order[2];
	if (hakios_icc_commands(both, 2, address, data, order) != 2) return false;
	hakios_rpmh_lock();
	bool ok = k11a_vote_locked(p, address, data, 2);
	hakios_rpmh_unlock();
	if (!ok) {
		hakios_say("fb_bw: MM0 MM1 %s, no retry\n", p->error);
		return false;
	}
	hakios_say("fb_bw: MM0 MM1 X=Y=16383 acknowledged, held until reset\n");
	return true;
}

/*
 * Independent clock observation. On SM8250 the MDP branch at DISPCC
 * 0x200c reaches the XO/4 counter through
 * two debug outputs. MiCode/Xiaomi_Kernel_OpenSource, alioth-r-oss,
 * drivers/clk/qcom/{dispcc-kona.c:659-685,1163-1178,debugcc-kona.c:
 * 58-62,313,325-335,499,648-657,clk-debug.c:21-61,91-107,167-169}.
 * Neither the root's shadow CFG nor a low UPDATE bit proves a rate.
 *
 * The scan maps cover only GCC's low 48 KiB and DISPCC's first 16 KiB.
 * Map the three other 16 KiB pages once, before voting. No new mapping
 * in the exit path. All offsets below are relative to those pages.
 */
static bool
k11a_map_meter(struct alioth_panel *p, const struct hakios_board *b)
{
	if (b->clocks.gcc_xo_div4_cbcr != 0x4300c) return false;
	p->meter_cc = ml_io_map(b->clocks.dispcc + 0x4000, 0x4000);
	p->meter_gcc = ml_io_map(b->clocks.gcc + 0x60000, 0x4000);
	p->meter_xo = ml_io_map(b->clocks.gcc + 0x40000, 0x4000);
	return p->meter_cc && p->meter_gcc && p->meter_xo;
}

enum {
	K11A_CONTROL = 0x2038, K11A_STATUS = 0x203c,
	K11A_COUNT_RUN = 1u << 20, K11A_COUNT_CLEAR = 1u << 21, K11A_COUNT_DONE = 1u << 25,
	K11A_TICKS = 0xfffff, K11A_COUNT = 0x1ffffff
};

/* Do not write STATUS. Require a low-to-high DONE transition for each
 * window and always stop the counter before restoring the debug route.
 * Bound each wait by the poll count even with interrupts off. */
static bool
k11a_count(vm_offset_t g, uint32_t base, uint32_t ticks, uint32_t *hz)
{
	uint32_t stop = base | ticks, status = 0;
	k11a_write(g + K11A_CONTROL, stop);
	if (rd(g + K11A_CONTROL) != stop) return false;
	for (unsigned n = 0; n < 16; n++) {
		status = rd(g + K11A_STATUS);
		if (status == 0xffffffffu) return false;
		if (!(status & K11A_COUNT_DONE)) break;
		spin_us(4);
	}
	if (status & K11A_COUNT_DONE) return false;
	k11a_write(g + K11A_CONTROL, stop | K11A_COUNT_RUN);
	for (unsigned n = 0; n < 320; n++) {
		spin_us(4);
		status = rd(g + K11A_STATUS);
		if (status & K11A_COUNT_DONE) break;
	}
	k11a_write(g + K11A_CONTROL, stop);
	if (rd(g + K11A_CONTROL) != stop || !(status & K11A_COUNT_DONE) || status == 0xffffffffu) return false;
	/* 4.8 MHz reference. DISPCC divides by four, GCC by two. */
	uint64_t rate = ((uint64_t)(status & K11A_COUNT) * 10 + 15) * 4800000 / (ticks * 10 + 35) * 8;
	if (!rate || rate > 1000000000) return false;
	*hz = (uint32_t)rate;
	return true;
}

struct k11a_mux {
	vm_offset_t reg;
	uint32_t mask, select, saved;
};

/* CBCR contains live status bits. Only change and verify our own fields. */
static bool
k11a_field(const struct k11a_mux *m, uint32_t value)
{
	uint32_t old = rd(m->reg);
	if (old == 0xffffffffu) return false;
	k11a_write(m->reg, (old & ~m->mask) | value);
	uint32_t check = rd(m->reg);
	return check != 0xffffffffu && (check & m->mask) == value;
}

static bool
k11a_rate_locked(struct alioth_panel *p, uint32_t want, uint32_t *hz)
{
	vm_offset_t c = p->meter_cc, g = p->meter_gcc;
	struct k11a_mux route[] = {
		{ c + 0x3000, 0xff, 0x11, 0 },   /* DISPCC 0x7000: disp_cc_mdss_mdp_clk */
		{ c + 0x1008, 3, 3, 0 },
		{ c + 0x100c, 1, 1, 0 },
		{ g + 0x2000, 0x3ff, 0x56, 0 },  /* GCC 0x62000: disp_cc_debug_mux */
		{ g + 0x2004, 0xf, 1, 0 },
		{ g + 0x2008, 1, 1, 0 },
		{ p->meter_xo + 0x300c, 1, 1, 0 }
	};
	const unsigned count = sizeof(route) / sizeof(route[0]);
	if (!c || !g || !p->meter_xo || !k11a_pll(p)) return false;
	uint32_t ctl = rd(g + K11A_CONTROL);
	if (ctl & (K11A_COUNT_RUN | K11A_COUNT_CLEAR)) return false;
	for (unsigned n = 0; n < count; n++) {
		if (n < 3 && !alioth_clocked(&p->display)) return false;
		uint32_t value = rd(route[n].reg);
		if (value == 0xffffffffu) return false;
		route[n].saved = value & route[n].mask;
	}
	if (route[2].saved || route[5].saved) return false;  /* another debug user */
	bool ok = false;
	uint32_t full, base = ctl & ~K11A_TICKS;
	unsigned changed = 0;
	while (changed < count) {
		if (changed < 3 && !alioth_clocked(&p->display)) goto restore;
		const struct k11a_mux *m = &route[changed++];
		if (!k11a_field(m, m->select)) goto restore;
	}
	/* Read both selectors again with the route enabled. The MDP and
	 * LUT branches could have indistinguishable frequencies. */
	if (!alioth_clocked(&p->display)) goto restore;
	p->disp_sel = rd(route[0].reg) & route[0].mask;
	p->gcc_sel = rd(route[3].reg) & route[3].mask;
	if (p->disp_sel != route[0].select || p->gcc_sel != route[3].select) goto restore;
	/* Two unequal, short windows (about 0.43 and 0.85 ms). Reject a
	 * frozen or gated counter and require both readings within 2%. */
	if (k11a_count(g, base, 0x800, &p->brief_hz) && k11a_count(g, base, 0x1000, &full)) {
		*hz = full;
		ok = p->brief_hz >= want - want / 50 && p->brief_hz <= want + want / 50 &&
		    full >= want - want / 50 && full <= want + want / 50;
	}
	k11a_write(g + K11A_CONTROL, ctl);
	if (rd(g + K11A_CONTROL) != ctl) {
		k11a_write(g + K11A_CONTROL, ctl);
		ok = false;
	}
restore:
	while (changed) {
		const struct k11a_mux *m = &route[--changed];
		if (changed < 3 && !alioth_clocked(&p->display)) return false;
		if (!k11a_field(m, m->saved)) {
			if (changed < 3 && !alioth_clocked(&p->display)) return false;
			(void)k11a_field(m, m->saved);
			ok = false;
		}
	}
	return ok && k11a_pll(p);
}

/* Share adreno.c's GCC counter lock. Try once even at loader return,
 * where the owner may be a stopped CPU. Never wait or call the logging
 * and sleeping GPU measurement helper from here. */
static bool
k11a_rate(struct alioth_panel *p, uint32_t want, uint32_t *hz)
{
	*hz = p->brief_hz = p->disp_sel = p->gcc_sel = 0;
	if (!lck_mtx_try_lock(&measure_lock)) return false;
	bool ok = k11a_rate_locked(p, want, hz);
	lck_mtx_unlock(&measure_lock);
	return ok;
}

static bool
k11a_update_idle(struct alioth_panel *p)
{
	for (unsigned i = 0; i < 500; ++i) {
		if (!k11a_live(p)) return false;
		if (rd(p->cc + K11A_MDP_CMD) == 0) return true;
		spin_us(1);
	}
	return false;
}

static bool
k11a_clock(struct alioth_panel *p, uint32_t cfg)
{
	bool fast = cfg == K11A_MDP400;
	uint32_t *hz = fast ? &p->after.mdp_hz : &p->restored.mdp_hz;
	*hz = 0;
	if ((!fast && cfg != K11A_MDP300) || !k11a_pll(p) || !k11a_update_idle(p)) return false;
	uint32_t old = rd(p->cc + K11A_MDP_CFG);
	if ((old != K11A_MDP300 && old != K11A_MDP400) || (cfg == K11A_MDP400 && !p->voted)) return false;
	k11a_write(p->cc + K11A_MDP_CFG, cfg);
	if (!k11a_live(p) || rd(p->cc + K11A_MDP_CFG) != cfg) return false;
	k11a_write(p->cc + K11A_MDP_CMD, 1);
	return k11a_update_idle(p) && k11a_pll(p) && rd(p->cc + K11A_MDP_CFG) == cfg &&
	    k11a_rate(p, fast ? 400000000 : 300000000, hz) && !rd(p->cc + K11A_MDP_CMD) &&
	    rd(p->cc + K11A_MDP_CFG) == cfg;
}

static bool
k11a_dsi(struct alioth_panel *p)
{
	return k11a_live(p) && rd(p->dsi) == 0x20040000 && rd(p->dsi + 4) == 0x1f5 &&
	    rd(p->dsi + K11A_DMA) == 0x14000000 && rd(p->dsi + 0x84) == 4;
}

static bool
k11a_idle(struct alioth_panel *p)
{
	for (unsigned i = 0; i < 1000; ++i) {
		if (!k11a_live(p)) return false;
		uint32_t status = rd(p->dsi + 8);
		if (!(status & 6)) return true;
		if ((status & 2) && i >= 249) return false;
		spin_us(20);
	}
	return false;
}

static bool
k11a_cleanup(struct alioth_panel *p)
{
	if (!p->fifo_dirty) return true;
	if (!k11a_dsi(p) || !k11a_idle(p)) return false;
	vm_offset_t d = p->dsi;
	uint32_t irq = rd(d + K11A_INT);
	if ((irq & 0xaaaaaaaau) != p->irq) return false;
	k11a_write(d + K11A_INT, p->irq | 1);
	k11a_write(d + K11A_TPG, 0);
	k11a_write(d + K11A_RESET, 1);
	spin_us(1);
	if (!k11a_live(p)) return false;
	k11a_write(d + K11A_RESET, 0);
	k11a_write(d + K11A_LENGTH, p->length);
	if (!k11a_live(p) || rd(d + K11A_LENGTH) != p->length || rd(d + K11A_TPG) ||
	    (rd(d + K11A_INT) & 1)) return false;
	p->fifo_dirty = false;
	return true;
}

/* The K11A timing sets use LP 0x39 long packets even for two-byte
 * commands. The firmware's DMA and trigger already have the required
 * settings. The status bits are W1C. Do not acknowledge another event. */
static bool
k11a_packet(struct alioth_panel *p, uint32_t payload, unsigned length)
{
	vm_offset_t d = p->dsi;
	if (!k11a_dsi(p) || !k11a_idle(p) || rd(d + K11A_TPG) || rd(d + K11A_LENGTH) != p->length ||
	    (rd(d + K11A_INT) & 0xabaaaaabu) != p->irq) return false;
	p->fifo_dirty = true;
	k11a_write(d + K11A_TPG, 0x30006);
	k11a_write(d + K11A_FIFO, 0xc0390000u | length);
	k11a_write(d + K11A_FIFO, payload);
	k11a_write(d + K11A_LENGTH, 8);
	if (!k11a_live(p) || rd(d + K11A_LENGTH) != 8 || (rd(d + 8) & 6)) return false;
	p->panel_changed = true;
	k11a_write(d + 0x90, 1);
	bool done = false;
	for (unsigned i = 0; i < 1250; ++i) {
		if (!k11a_live(p)) return false;
		uint32_t irq = rd(d + K11A_INT);
		if (irq & (1u << 24)) break;
		if (irq & 1) {
			done = true;
			break;
		}
		spin_us(20);
	}
	if (!k11a_cleanup(p) || !done) return false;
	++p->packets;
	return true;
}

static bool
k11a_timing(struct alioth_panel *p, bool fast)
{
	/* Little-endian payload words in the exact order of the panel DT.
	 * If any vendor command fails, still try both closing commands. */
	if (!k11a_packet(p, fast ? 0x1060 : 0x0060, 2)) return false;
	bool ok = k11a_packet(p, 0x5a5af0, 3) && k11a_packet(p, 0x5a5afc, 3) &&
	    k11a_packet(p, 0x16b0, 2) && k11a_packet(p, 0x2ed1, 2);
	if (p->fifo_dirty && !k11a_cleanup(p)) return false;
	if (!k11a_packet(p, 0xa5a5fc, 3)) ok = false;
	if (p->fifo_dirty && !k11a_cleanup(p)) return false;
	if (!k11a_packet(p, 0xa5a5f0, 3)) ok = false;
	return ok;
}

static bool
k11a_tear(struct alioth_panel *p, uint32_t sync)
{
	if (!k11a_live(p)) return false;
	vm_offset_t i = p->display.intf;
	uint32_t old = rd(i + 0x288);
	if ((old != K11A_SYNC60 && old != K11A_SYNC120) || rd(i + 0x2b4) != 0x80000001u) return false;
	k11a_write(i + 0x288, sync);
	return k11a_live(p) && rd(i + 0x288) == sync;
}

/* No blocking locks, sleeps, allocations, RPMh or console here. An incomplete
 * restore keeps pending set and the fast clock until 60 Hz is confirmed.
 * Always request the slower clock after that, even if the counter lock
 * is busy. Clear pending only when the branch really measures 300 MHz.
 * MMCX is a shared ACTIVE vote held to reset as on the verified 16.5 path.
 * Neither zero nor any other previous aggregate vote is known to be safe. */
static inline bool
alioth_panel_restore(struct alioth_panel *p)
{
	if (!p->pending) return true;
	p->active = false;
	if (!k11a_cleanup(p)) return false;
	if (p->panel_changed) {
		if (!k11a_timing(p, false) || !k11a_tear(p, p->sync)) return false;
		spin_us(50000);
		if (!k11a_sample(p, &p->restored, 60, true)) return false;
		p->panel_changed = false;
	}
	if (!k11a_clock(p, p->cfg)) return false;
	p->pending = false;
	return true;
}

/* One-way visual comparison. The presenter holds the current scanout
 * and the DSI FIFO, with no outstanding CTL flush. Do not return VIG0
 * to the firmware, touch MMCX or lower MDP while a live scanout owns it.
 * Zero means no request sent; ~0 means the timing is uncertain. The
 * normal exit still owns the final clock restore in either case. */
static inline uint32_t
alioth_panel_compare60(struct alioth_panel *p)
{
	if (!p->active || !p->voted || p->quarantined || !p->pending || !p->panel_changed ||
	    p->fifo_dirty || p->sync != K11A_SYNC60 || !p->before.period_us || !k11a_pll(p)) return 0;
	vm_offset_t i = p->display.intf, d = p->dsi;
	if (rd(p->cc + K11A_MDP_CMD) || rd(p->cc + K11A_MDP_CFG) != K11A_MDP400 ||
	    rd(p->display.ctl + 0x18) || rd(i) || rd(i + 0x288) != K11A_SYNC120 ||
	    rd(i + 0x2b4) != 0x80000001 || !k11a_dsi(p) || rd(d + K11A_TPG) ||
	    rd(d + K11A_LENGTH) != p->length || (rd(d + K11A_INT) & 0xabaaaaabu) != p->irq ||
	    !k11a_idle(p)) return 0;

	p->active = false;
	if (!k11a_timing(p, false) || !k11a_tear(p, p->sync)) return ~0u;
	sleep_ms(50);
	if (!k11a_live(p)) return ~0u;
	uint32_t frame = rd(i + 0xac);
	uint64_t start = now_us();
	sleep_ms(68);
	if (!k11a_pll(p)) return ~0u;
	uint32_t sent = rd(i + 0xac) - frame;
	uint64_t elapsed = now_us() - start;
	p->restored.sent = sent;
	p->restored.us = elapsed;
	/* One boundary frame of uncertainty. A long preemption is not a
	 * measurement. Keep the restore pending if anything is doubtful. */
	if (elapsed < 60000 || elapsed > 100000 || sent < 3 ||
	    sent * 1000000ull + 1100000 < 60 * elapsed || sent * 1000000ull > 60 * elapsed + 1100000 ||
	    rd(i + 0x288) != p->sync || rd(i + 0x2b4) != 0x80000001 ||
	    rd(p->cc + K11A_MDP_CMD) || rd(p->cc + K11A_MDP_CFG) != K11A_MDP400) return ~0u;
	p->panel_changed = false;
	return p->before.period_us;
}

/* D0 measured the complete source format and route. Refuse a different plane,
 * an armed flush or an address changed by another writer during the preflight. */
static bool
k11a_boot_frame(struct alioth_panel *p)
{
	vm_offset_t vig = p->display.vig, ctl = p->display.ctl;
	uint32_t size = (2400u << 16) | 1080u;
	return vig && ctl && k11a_live(p) && rd(vig) == size && !rd(vig + 8) &&
	    rd(vig + 0xc) == size && rd(vig + 0x14) == 0x9c000000 && rd(vig + 0x24) == 4320 &&
	    rd(vig + 0x30) == 0x237ff && rd(ctl) == 0x1000005 && !rd(ctl + 0x18);
}

/* P0 is separate from timing setup. It never maps the panel FIFO,
 * the RPMh controller or the command database. Recheck the measured
 * 60 Hz route on both sides of the counter transaction. */
static bool
k11a_probe_state(struct alioth_panel *p)
{
	vm_offset_t i = p->display.intf;
	return k11a_boot_frame(p) && k11a_pll(p) && !rd(p->cc + K11A_MDP_CMD) &&
	    rd(p->cc + K11A_MDP_CFG) == K11A_MDP300 && !rd(i) &&
	    rd(i + 0x288) == K11A_SYNC60 && rd(i + 0x2b4) == 0x80000001u;
}

static inline bool
alioth_panel_meter(struct alioth_panel *p, const struct hakios_board *b,
    const struct alioth_display *display, uint32_t scan)
{
	if (scan != 1 || p->tried) return false;
	p->meter_only = true;
	p->tried = true;
	p->error = "layout";
	if (!display || !alioth_layout(b) || b->clocks.dispcc_mdss_mdp_cbcr != 0x200c ||
	    !display->intf || !display->gdsc || !alioth_clocked(display)) return false;
	p->display = *display;
	p->cc = display->gdsc - b->clocks.dispcc_mdss_gdscr;
	p->error = "60 Hz state";
	if (!k11a_probe_state(p)) return false;
	p->error = "meter mapping";
	if (!k11a_map_meter(p, b)) return false;
	p->error = "counter";
	if (!k11a_rate(p, 300000000, &p->before.mdp_hz)) return false;
	p->error = "state changed";
	if (!k11a_probe_state(p)) return false;
	p->error = NULL;
	p->measured = true;
	return true;
}

static bool
k11a_registers(struct alioth_panel *p)
{
	vm_offset_t i = p->display.intf, d = p->dsi;
	return k11a_boot_frame(p) && k11a_pll(p) && rd(p->cc + K11A_MDP_CMD) == 0 && rd(p->cc + K11A_MDP_CFG) == K11A_MDP300 &&
	    rd(i) == 0 && rd(i + 0x288) == K11A_SYNC60 && rd(i + 0x28c) == 0xffff &&
	    rd(i + 0x294) == 2400 && rd(i + 0x2a0) == 2400 && rd(i + 0x2b4) == 0x80000001 &&
	    k11a_dsi(p) && !rd(d + K11A_TPG) && !(rd(d + K11A_INT) & 0x01000001) &&
	    rd(d + K11A_LENGTH) <= 64 && k11a_idle(p);
}

/* Mode 0 is inert. Mode 1 only reads. Mode 120 requires safe page flips
 * and the DSI FIFO, which the caller has taken (hakios_dsi_fifo_take()). A single attempt
 * per boot: no new request after an uncertain RPMh transaction. */
static inline bool
alioth_panel_start(struct alioth_panel *p, const struct hakios_board *b, const struct alioth_display *display,
    unsigned mode, bool flips_ready)
{
	if (mode == 0 || p->tried) return false;
	p->tried = true;
	p->error = "layout";
	if ((mode != 1 && mode != 120) || !display || !alioth_layout(b) || b->clocks.dispcc_mdss_mdp_cbcr != 0x200c ||
	    b->rpmh.rsc != 0x18220000 || b->rpmh.tcs_offset != 0xd00 ||
	    b->rpmh.cmd_db != 0x80860000 || b->rpmh.cmd_db_size != 0x20000 ||
	    !display->intf || !display->gdsc || !alioth_clocked(display)) return false;
	p->error = "needs flips";
	if (mode == 120 && !flips_ready) return false;
	p->display = *display;
	p->cc = display->gdsc - b->clocks.dispcc_mdss_gdscr;
	p->error = "unmapped";
	p->dsi = ml_io_map(b->backlight.dsi, 0x400);
	vm_offset_t rsc = ml_io_map(b->rpmh.rsc, 0x4000);
	const struct cmd_db_header *db = (const struct cmd_db_header *)ml_io_map_wcomb(b->rpmh.cmd_db, b->rpmh.cmd_db_size);
	if (!p->dsi || !rsc || !db) return false;
	p->tcs = rsc + b->rpmh.tcs_offset;
	p->error = "DRV2 or MMCX";
	p->solver = rd(rsc + 4);
	p->geometry = rd(rsc + 0xc);
	if (rd(rsc) != 0x20000 || p->solver != 0x4010100 || p->geometry != 0x800c8104u ||
	    !k11a_nom(db, b->rpmh.cmd_db_size, &p->level)) return false;
	p->error = "firmware state";
	if (!k11a_live(p)) return false;
	p->version = rd(p->dsi);
	p->ctrl = rd(p->dsi + 4);
	p->dma = rd(p->dsi + K11A_DMA);
	p->trig = rd(p->dsi + 0x84);
	p->tpg = rd(p->dsi + K11A_TPG);
	p->pll = rd(p->cc + 0x1000);
	p->rcg = rd(p->cc + K11A_MDP_CMD);
	p->sync = rd(display->intf + 0x288);
	p->cfg = rd(p->cc + K11A_MDP_CFG);
	p->int_ctrl = rd(p->dsi + K11A_INT);
	p->irq = p->int_ctrl & 0xaaaaaaaau;
	p->length = rd(p->dsi + K11A_LENGTH);
	if (p->sync != K11A_SYNC60 || p->cfg != K11A_MDP300 || p->length > 64 || !k11a_registers(p)) return false;
	p->error = "60 Hz baseline";
	if (!k11a_sample(p, &p->before, 60, false) || !k11a_registers(p)) return false;
	if (mode == 1) {
		p->error = "read-only";
		return false;
	}
	p->error = "MMCX vote";
	if (!k11a_slots(p->tcs)) return false;
	p->error = "MDP 300 MHz baseline";
	if (!k11a_map_meter(p, b) || !k11a_rate(p, 300000000, &p->before.mdp_hz) || !k11a_registers(p)) return false;
	if (!k11a_fb_bw(p, db, b->rpmh.cmd_db_size)) return false;
	p->error = "MMCX vote";
	hakios_rpmh_lock();
	uint32_t addr = K11A_MMCX, level = p->level;
	bool ok = k11a_vote_locked(p, &addr, &level, 1);
	hakios_rpmh_unlock();
	if (!ok) return false;
	p->error = "firmware changed";
	if (!k11a_registers(p)) return false;
	p->pending = true;
	p->error = "MDP 400 MHz";
	if (!k11a_clock(p, K11A_MDP400)) goto restore;
	p->error = "K11A timing";
	if (!k11a_timing(p, true) || !k11a_tear(p, K11A_SYNC120)) goto restore;
	sleep_ms(50);
	p->error = "120 Hz transfers";
	if (!k11a_sample(p, &p->after, 120, false) || !k11a_boot_frame(p) || !k11a_pll(p) ||
	    rd(p->cc + K11A_MDP_CMD) || rd(p->cc + K11A_MDP_CFG) != K11A_MDP400 ||
	    rd(display->intf + 0x288) != K11A_SYNC120 || rd(display->intf + 0x2b4) != 0x80000001u) goto restore;
	p->active = true;
	p->error = NULL;
	return true;
restore:
	(void)alioth_panel_restore(p);
	return false;
}
#endif
