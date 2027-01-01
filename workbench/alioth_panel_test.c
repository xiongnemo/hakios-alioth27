/* K11A timing and MMCX guards. No register mappings outside this model. */
#include "fakekernel.h"
#include "board/board.h"
#include "board/time.h"
#include "board/cmd_db.h"
#ifndef HAKIOS_MMIO_TEST
#define HAKIOS_MMIO_TEST 1
#endif
#include "board/mmio.h"
#include <assert.h>
#ifdef NDEBUG
#error "alioth_panel_test requires assertions"
#endif

enum { CC = 0xaf00000, DSI = 0xae94000, INTF = 0xae6b800, RSC = 0x18220000, GCC = 0x10b00c,
       G = 0x100000, CONTROL = G + 0x62038, STATUS = G + 0x6203c, XO = G + 0x4300c,
       TCS = RSC + 0xd00, SLOT = TCS + 0x2a0, CBCR_ENABLE = 1 };
#define CBCR_OFF (1u << 31)

struct alioth_display {
	vm_offset_t gcc_ahb, gdsc, ahb, intf, vig, ctl;
};

static const struct alioth_display display = { GCC, CC + 0x3000, CC + 0x2080, INTF, 0xae05000, 0xae02000 };
static const struct hakios_board sample_board = {
	.name = "alioth", .soc = "sm8250", .clocks = { .gcc = G, .dispcc = CC,
	    .gcc_xo_div4_cbcr = 0x4300c, .dispcc_mdss_gdscr = 0x3000, .dispcc_mdss_mdp_cbcr = 0x200c },
	.backlight = { .dsi = DSI }, .rpmh = { .rsc = RSC, .tcs_offset = 0xd00, .cmd_db = 0x80860000, .cmd_db_size = 0x20000 }
};

static bool alioth_layout(const struct hakios_board *b) { return b && !strcmp(b->name, "alioth"); }
static bool alioth_clocked(const struct alioth_display *d) {
	return rd(d->gcc_ahb) == 1 && (rd(d->gdsc) & (1u << 31)) && rd(d->ahb) == 1;
}

static uint32_t vig[16], ctl[16];
static LCK_GRP_DECLARE(measure_lck_grp, "test");
static LCK_MTX_DECLARE(measure_lock, &measure_lck_grp);
static unsigned meter_writes, drop_meter, measurements, fail_meter, fake_rate;
static uint64_t completes;
static bool stale_done, fixed_count, meter_scope, wrong_route;
static uint32_t raw_count;
static const struct {
	uint32_t addr, mask, selected, initial;
} debug[] = {
	{ CC + 0x7000, 0xff, 0x11, 0x40000013 },    /* MDP, not the LUT */
	{ CC + 0x5008, 0x3, 3, 0x4 },
	{ CC + 0x500c, 1, 1, 0x80 },
	{ G + 0x62000, 0x3ff, 0x56, 0x4146 },
	{ G + 0x62004, 0xf, 1, 0x80 },
	{ G + 0x62008, 1, 1, 0x80 },
	{ XO, 1, 1, 0x40 },
	{ CONTROL, 0x1fffff, 0, 0x80000200 },
	{ STATUS, 0, 0, 0 }
};
enum { DEBUG_WORDS = sizeof(debug) / sizeof(debug[0]) };
static uint32_t debug_values[DEBUG_WORDS];
static uint32_t cc[4096], dsi[256], intf[256], rsc[4096], db[0x20000 / 4], bus;
static uint64_t us;
static bool locked, stale_vote, timeout_vote, stuck_rcg, no_fast, no_frames, te_run, te_bad, lost, stuck_dma, frozen;
static unsigned votes, packets, edges, transfers, writes, fifo, fail_at, ignored, bad_mapping;
static uint32_t words[2], sent[32], first_addr, first_data;
static unsigned rpmh_seen, update_reads;
/* One fault at a time. Count attempts separately from the driver's completed packets. */
enum packet_fault { MISSING_COMPLETION, CLOCK_LOST, DMA_BUSY, FOREIGN_IRQ };
static enum packet_fault fault;
static bool exiting, latch_irq, slot_contended, frame_changed, fail_fast_period, fail_fast_te;
static unsigned tcs_writes, drop_tcs_write;
extern char log_text[];
static unsigned bw_votes;
static bool bw_timeout, bw_partial, bw_irq_invalid;
static uint32_t bw_addr[2], bw_data[2];
static uint32_t latched_mdp;     /* separate the applied clock from the configuration register */

static vm_offset_t
ml_io_map(uint32_t addr, uint32_t size)
{
	assert(!exiting);
	if (meter_scope) assert(addr != RSC && addr != DSI);
	assert(((addr == RSC || addr == CC + 0x4000 || addr == G + 0x60000 || addr == G + 0x40000) &&
	    size == 0x4000) || (addr == DSI && size == 0x400));
	return bad_mapping == addr ? 0 : addr;
}

static vm_offset_t
ml_io_map_wcomb(uint32_t addr, uint32_t size)
{
	assert(!meter_scope && !exiting && addr == 0x80860000 && size == sizeof(db));
	return bad_mapping == addr ? 0 : (vm_offset_t)db;
}

static void
advance(unsigned delta)
{
	us += delta;
	if (delta < 50000) return;
	bool fast = intf[0x288 / 4] == 0x180040;
	if (fast && delta == 500000) {
		frozen = fail_fast_period;
		te_bad = fail_fast_te;
	}
	unsigned n = (unsigned)((uint64_t)delta * (fast ? 122 : 60) / 1000000);
	if (!no_frames) transfers += (no_fast && fast) ? n / 2 : n;
	if (te_run) edges += te_bad ? n / 2 : n;
}

#define sleep_ms(n) do { assert(!exiting); advance((n) * 1000); } while (0)
#define spin_us(n) advance(n)
#define now_us() us
#include "board/alioth_panel.h"

static uint32_t *
reg(vm_offset_t a)
{
	assert(!(a & 3));
	if (a == GCC) return &bus;
	for (unsigned i = 0; i < DEBUG_WORDS; ++i) {
		if (a == debug[i].addr) {
			assert(a < CC || bus);
			return &debug_values[i];
		}
	}
	if (a >= RSC && a < RSC + sizeof(rsc)) return &rsc[(a - RSC) / 4];
	assert(bus && "display access without the GCC branch");
	if (a >= display.vig && a < display.vig + sizeof(vig)) return &vig[(a - display.vig) / 4];
	if (a >= display.ctl && a < display.ctl + sizeof(ctl)) return &ctl[(a - display.ctl) / 4];
	if (a >= CC && a < CC + sizeof(cc)) return &cc[(a - CC) / 4];
	if (a >= INTF && a < INTF + sizeof(intf)) return &intf[(a - INTF) / 4];
	assert(a >= DSI && a < DSI + sizeof(dsi));
	return &dsi[(a - DSI) / 4];
}

void hakios_rpmh_lock(void) { assert(!meter_scope && !exiting && !locked); locked = true; }
void
hakios_rpmh_unlock(void)
{
	assert(locked);
	locked = false;
	if (frame_changed) ctl[0x18 / 4] = 1;     /* another writer armed a flush during the vote */
}

uint32_t
hakios_test_rd(vm_offset_t a)
{
	assert(!exiting || a < RSC);
	if (meter_scope) assert(a < RSC && (a < DSI || a >= DSI + sizeof(dsi)));
	if (wrong_route && a == CC + 0x7000 && meter_writes == 7) return 0x13; /* same-rate LUT */
	if (a == STATUS) {
		if (stale_done) return K11A_COUNT_DONE;
		if (completes && us >= completes) {
			completes = 0;
			*reg(a) = K11A_COUNT_DONE | raw_count;
		}
	}
	if (a >= INTF && a < INTF + sizeof(intf)) assert(bus);
	if (a == INTF + 0x298) return (edges << 16) | 0xa72;
	if (a == INTF + 0xac) return transfers;
	if (a == INTF + 0x2b0) {
		if (frozen) return 2400;
		bool fast = intf[0x288 / 4] == K11A_SYNC120;
		unsigned line = (unsigned)(us % (fast ? 8235 : 16667)) * 2400 / (fast ? 6480 : 8640);
		return line > 2400 ? 2400 : line;
	}
	if (a == CC + K11A_MDP_CMD && update_reads && !stuck_rcg && !--update_reads) {
		*reg(a) = 0;
		latched_mdp = *reg(CC + K11A_MDP_CFG);
	}
	if (a == SLOT + TCS_STATUS && rpmh_seen && !timeout_vote && !--rpmh_seen) {
		*reg(a) = 1;
		*reg(SLOT + K11A_CMD_STATUS) = 0x10101;
		if (*reg(SLOT + TCS_CMD_ENABLE) == 3) {
			*reg(SLOT + K11A_CMD_STATUS + 20) = bw_partial ? 0x100 : 0x10101;
			if (bw_irq_invalid) *reg(TCS + TCS_IRQ_STATUS) = ~0u;
		}
		if (latch_irq) *reg(TCS + TCS_IRQ_STATUS) |= 2;
	}
	return *reg(a);
}

/* The counter sees the applied divider only. The command register and
 * shadow configuration never enter the rate calculation. */
static bool
meter_write(vm_offset_t a, uint32_t value)
{
	for (unsigned i = 0; i < DEBUG_WORDS; ++i) {
		if (a != debug[i].addr) continue;
		assert(!locked && a != STATUS && !((value ^ *reg(a)) & ~debug[i].mask));
		if (++meter_writes == drop_meter) return true;
		if (a == CONTROL) {
			if (value & K11A_COUNT_RUN) {
				for (unsigned j = 0; j < DEBUG_WORDS - 2; ++j) {
					assert((*reg(debug[j].addr) & debug[j].mask) == debug[j].selected);
				}
				assert(!completes);
				unsigned ticks = value & K11A_TICKS;
				assert(ticks == 0x800 || ticks == 0x1000);
				unsigned rate = fake_rate ? fake_rate : latched_mdp == K11A_MDP400 ? 400 : 300;
				raw_count = fixed_count ? 32000 : (rate * ticks * 10 + 192) / 384;
				if (++measurements != fail_meter) completes = us + (ticks * 10 + 47) / 48;
			} else {
				completes = 0;
				*reg(STATUS) = 0;
			}
		}
		*reg(a) = value;
		return true;
	}
	return false;
}

static void
meter_restored(void)
{
	assert(!completes && lck_mtx_try_lock(&measure_lock));
	lck_mtx_unlock(&measure_lock);
	for (unsigned i = 0; i < DEBUG_WORDS - 1; ++i) assert(*reg(debug[i].addr) == debug[i].initial);
}

void
hakios_test_wr(vm_offset_t a, uint32_t v)
{
	++writes;
	if (meter_scope) {
		assert(meter_write(a, v));  /* exhaustive whitelist, including cleanup */
		return;
	}
	if (a == ignored || meter_write(a, v)) return;
	if (a >= RSC) {
		/* Nothing in ACTIVE0, even if ACTIVE1 times out. Shared IRQ bit 1 only. */
		assert(!exiting && locked && (a == TCS || a == TCS + 8 || (a >= SLOT && a < SLOT + 0x50)));
		if (++tcs_writes == drop_tcs_write) return;
		if (slot_contended && tcs_writes == 1) *reg(TCS + TCS_IRQ_STATUS) |= 1;
		if (a == TCS + 8) {
			assert(v == 2);
			*reg(TCS + 4) &= ~v;
			return;
		}
		if (a == SLOT + TCS_CONTROL && (v & TCS_CONTROL_TRIGGER) && *reg(SLOT + TCS_CMD_ENABLE) == 3) {
			assert(!bw_votes++ && !votes && !packets && measurements == 2 && !(*reg(TCS) & 2));
			assert(*reg(SLOT + TCS_WAIT_FOR_COMPLETION) == 3);
			for (unsigned i = 0; i < 2; ++i) {
				assert(*reg(SLOT + TCS_CMD_MSGID(i)) == 0x10108);
				bw_addr[i] = *reg(SLOT + TCS_CMD_ADDR(i));
				bw_data[i] = *reg(SLOT + TCS_CMD_DATA(i));
			}
			if (!stale_vote) {
				*reg(SLOT + TCS_STATUS) = 0;
				rpmh_seen = bw_timeout ? 0 : 2;
			}
		} else if (a == SLOT + TCS_CONTROL && (v & TCS_CONTROL_TRIGGER)) {
			assert(!votes++ && *reg(SLOT + TCS_CMD_MSGID(0)) == 0x10108);
			first_addr = *reg(SLOT + TCS_CMD_ADDR(0));
			first_data = *reg(SLOT + TCS_CMD_DATA(0));
			assert(first_addr == 0x30080 && first_data == 4 && !(*reg(TCS) & 2));
			assert(*reg(SLOT + TCS_WAIT_FOR_COMPLETION) == 1 && *reg(SLOT + TCS_CMD_ENABLE) == 1);
			if (!stale_vote) {
				*reg(SLOT + TCS_STATUS) = 0;
				rpmh_seen = 2;
			}
		}
	} else if (a >= CC) {
		assert(!locked && votes && (a == CC + K11A_MDP_CFG || a == CC + K11A_MDP_CMD));
		if (a == CC + K11A_MDP_CMD) {
			assert(v == 1);
			update_reads = 3;
		} else {
			assert(v == K11A_MDP400 || v == K11A_MDP300);
			if (v == K11A_MDP300) assert(*reg(INTF + 0x288) == K11A_SYNC60);
		}
	} else if (a == INTF + 0x288) {
		assert(v == K11A_SYNC60 || v == K11A_SYNC120);
		assert(*reg(CC + K11A_MDP_CFG) == K11A_MDP400);
	} else {
		assert(a >= DSI && a < DSI + sizeof(dsi));
		assert(*reg(CC + K11A_MDP_CFG) == K11A_MDP400 && !*reg(CC + K11A_MDP_CMD));
		switch (a - DSI) {
		case K11A_INT:
			assert(v == 0x81);
			*reg(a) &= ~1u;
			return;
		case K11A_FIFO:
			assert(fifo < 2);
			words[fifo++] = v;
			break;
		case K11A_RESET:
			if (v) fifo = 0;
			break;
		case 0x90:
			assert(v == 1 && fifo == 2 && *reg(DSI + K11A_LENGTH) == 8);
			assert(*reg(DSI + K11A_TPG) == 0x30006 && packets < 32);
			assert(words[0] == (words[1] > 65535 ? 0xc0390003u : 0xc0390002u));
			sent[packets++] = words[1];
			if (packets != fail_at) {
				*reg(DSI + K11A_INT) |= 1;
			} else if (fault == CLOCK_LOST) {
				lost = true;
			} else if (fault == DMA_BUSY) {
				stuck_dma = true;
			} else if (fault == FOREIGN_IRQ) {
				*reg(DSI + K11A_INT) |= (1u << 24) | 1;
			}
			if (lost) bus = 0;
			if (stuck_dma) dsi[2] |= 2;
			break;
		case K11A_TPG:
		case K11A_LENGTH:
			break;
		default: assert(0);
		}
	}
	if (a == DSI + 0x90 && lost) return;
	*reg(a) = v;
}

static struct alioth_panel p;

static void
reset(void)
{
	p = (struct alioth_panel){0};
	fault = MISSING_COMPLETION;
	exiting = latch_irq = slot_contended = frame_changed = fail_fast_period = fail_fast_te = false;
	tcs_writes = drop_tcs_write = bw_votes = 0;
	bw_timeout = bw_partial = bw_irq_invalid = false;
	latched_mdp = K11A_MDP300;
	meter_writes = drop_meter = measurements = fail_meter = fake_rate = 0;
	stale_done = fixed_count = wrong_route = false;
	completes = 0;
	for (unsigned i = 0; i < DEBUG_WORDS; ++i) debug_values[i] = debug[i].initial;
	memset(cc, 0, sizeof(cc));
	memset(intf, 0, sizeof(intf));
	memset(dsi, 0, sizeof(dsi));
	memset(rsc, 0, sizeof(rsc));
	memset(db, 0, sizeof(db));
	bus = 1; us = 0;
	memset(vig, 0, sizeof(vig));
	memset(ctl, 0, sizeof(ctl));
	vig[0] = vig[3] = (2400u << 16) | 1080u;
	vig[0x14 / 4] = 0x9c000000;
	vig[0x24 / 4] = 4320;
	vig[0x30 / 4] = 0x237ff;
	ctl[0] = 0x1000005;
	locked = stale_vote = timeout_vote = stuck_rcg = no_fast = no_frames = te_run = te_bad = lost = stuck_dma = frozen = false;
	votes = packets = writes = fifo = fail_at = ignored = bad_mapping = update_reads = rpmh_seen = 0;
	transfers = 0xfffffff0u;
	edges = 0xfff0;
	boot_args = "backlight=0";
	*reg(CC + 0x3000) = 0x80000000;
	*reg(CC + 0x2080) = *reg(CC + 0x200c) = 1;
	*reg(CC + 0x1000) = 0xd9000005;
	*reg(CC + 0x1004) = 31;
	*reg(CC + 0x1040) = 0x4000;
	*reg(CC + K11A_MDP_CFG) = K11A_MDP300;
	*reg(INTF + 0x288) = K11A_SYNC60;
	*reg(INTF + 0x28c) = 0xffff;
	*reg(INTF + 0x294) = *reg(INTF + 0x2a0) = 2400;
	*reg(INTF + 0x2b4) = 0x80000001;
	*reg(DSI) = 0x20040000;
	*reg(DSI + 4) = 0x1f5;
	*reg(DSI + K11A_DMA) = 0x14000000;
	*reg(DSI + 0x84) = 4;
	*reg(DSI + K11A_INT) = 0x80;
	*reg(DSI + K11A_LENGTH) = 4;
	*reg(RSC) = 0x20000;
	*reg(RSC + 4) = 0x4010100;
	*reg(RSC + 0xc) = 0x800c8104;
	*reg(TCS) = 7;
	*reg(TCS + TCS_STATUS) = *reg(SLOT + TCS_STATUS) = 1;
	*reg(SLOT + TCS_CONTROL) = TCS_CONTROL_ENABLE;
	*reg(SLOT + K11A_CMD_STATUS) = 0x10101;
	struct cmd_db_header *hdr = (struct cmd_db_header *)db;
	hdr->version = 1; db[1] = 0xc0330db;
	hdr->slave[0] = (struct cmd_db_slave){ .id = 3, .count = 1, .data_offset = 24 };
	struct cmd_db_entry entry = { .id = "mmcx.lvl", .address = 0x30080, .length = 32 };
	uint16_t levels[16] = { 0, 64, 128, 192, 256, 384 };
	memcpy(hdr->data, &entry, sizeof(entry));
	memcpy(hdr->data + 24, levels, sizeof(levels));
}

static bool start(void) { return alioth_panel_start(&p, &sample_board, &display, 120, true); }

/* Synthetic BCM addresses and auxiliary data. Place the second VCD first
 * to catch sorting and then repeat with a shared VCD to check commit. */
static struct cmd_db_entry *
bw_setup(void)
{
	reset();
	boot_args = "fb_bw=1";
	*reg(TCS + TCS_CONTROL) = TCS_CONTROL_ENABLE;
	*reg(SLOT + K11A_CMD_STATUS + 20) = 0x10101;
	struct cmd_db_header *hdr = (struct cmd_db_header *)db;
	hdr->slave[1] = (struct cmd_db_slave){ .id = CMD_DB_BCM, .count = 2, .header_offset = 64, .data_offset = 112 };
	struct cmd_db_entry *e = (struct cmd_db_entry *)(hdr->data + 64);
	e[0] = (struct cmd_db_entry){ .id = "MM0", .address = 0x50040, .length = 8 };
	e[1] = (struct cmd_db_entry){ .id = "MM1", .address = 0x50044, .length = 8, .offset = 8 };
	const uint8_t aux[16] = { 0x40, 0x42, 0x0f, 0, 32, 0, 4, 0, 0x40, 0x42, 0x0f, 0, 16, 0, 3, 0 };
	memcpy(hdr->data + 112, aux, sizeof(aux));
	return e;
}

static void
bw_checks(void)
{
	bw_setup();
	assert(start() && bw_votes == 1 && votes == 1 && !locked);
	assert(strstr(log_text, "MM0 address=0x50040 unit=1000000 width=32 vcd=4"));
	assert(strstr(log_text, "MM1 address=0x50044 unit=1000000 width=16 vcd=3"));
	assert(strstr(log_text, "MM0 MM1 X=Y=16383 acknowledged, held until reset"));
	assert(bw_addr[0] == 0x50044 && bw_addr[1] == 0x50040);
	assert(*reg(TCS + TCS_CONTROL) == TCS_CONTROL_ENABLE && !*reg(TCS + TCS_CMD_ENABLE));
	assert(bw_data[0] == 0x6fffffff && bw_data[1] == 0x6fffffff && *reg(TCS) == 7);
	assert(!start() && alioth_panel_restore(&p) && bw_votes == 1);
	assert(!start() && bw_votes == 1);

	bw_setup();
	struct cmd_db_header *hdr = (struct cmd_db_header *)db;
	hdr->data[112 + 6] = 3;
	assert(start() && bw_votes == 1 && bw_addr[0] == 0x50040 && bw_addr[1] == 0x50044);
	assert(bw_data[0] == 0x2fffffff && bw_data[1] == 0x6fffffff);
	assert(alioth_panel_restore(&p) && bw_votes == 1);

	bw_setup(); boot_args = "fb_bw=0"; assert(start() && !bw_votes);
	bw_setup(); boot_args = "fb_bw=2"; assert(start() && !bw_votes);
	bw_setup(); assert(!alioth_panel_start(&p, &sample_board, &display, 1, false) && !bw_votes && !writes);
	bw_setup(); fail_meter = 1; assert(!start() && !bw_votes && !votes);
	bw_setup(); struct hakios_board other = sample_board;
	other.name = "other";
	assert(!alioth_panel_start(&p, &other, &display, 120, true) && !bw_votes && !writes);
	for (unsigned fault = 0; fault < 14; ++fault) {
		struct cmd_db_entry *e = bw_setup();
		switch (fault) {
		case 0: e[0].id[0] = 'X'; break;
		case 1: e[1].id[0] = 'X'; break;
		case 2: hdr->slave[1].id = CMD_DB_VRM; break;
		case 3: e[0].length = 6; break;
		case 4: memset(hdr->data + 112, 0, 4); break;
		case 5: hdr->data[120 + 4] = 0; break;
		case 6: e[0].address = e[1].address; break;
		case 7: e[0].address = 0; break;
		case 8: hdr->data[120 + 4] = 1; break;
		case 9: memset(hdr->data + 112, 0, 4); hdr->data[112] = 1; break;
		case 10: e[0].address = 0x30080; break;
		case 11: e[0].address |= 1; break;
		case 12: case 13:
			hdr->slave[2] = (struct cmd_db_slave){ .id = fault == 13 ? CMD_DB_VRM : CMD_DB_BCM, .count = 1, .header_offset = 128 };
			memcpy(hdr->data + 128, e, sizeof(*e));
			break;
		}
		assert(!start() && !bw_votes && !votes && !tcs_writes && !packets && !locked && !p.pending);
		assert(!start() && !bw_votes);
	}
	/* Keep a stalled or ambiguous pair entirely isolated. A late reply
	 * cannot release it, send MMCX or start panel timing changes. */
	for (unsigned fault = 0; fault < 4; ++fault) {
		bw_setup();
		bw_timeout = fault == 0;
		stale_vote = fault == 1;
		bw_irq_invalid = fault == 2;
		bw_partial = latch_irq = fault == 3;
		assert(!start() && p.quarantined && bw_votes == 1 && !votes && !locked && !packets);
		assert(strstr(log_text, "fb_bw timeout, vote unknown") && strstr(log_text, "no retry"));
		assert(strstr(p.error, "unknown") && !p.pending && latched_mdp == K11A_MDP300);
		assert(*reg(TCS) == 5 && !*reg(TCS + TCS_CMD_ENABLE) && *reg(TCS + TCS_CONTROL) == TCS_CONTROL_ENABLE);
		assert(*reg(SLOT + TCS_CMD_ENABLE) == 3 && *reg(SLOT + TCS_WAIT_FOR_COMPLETION) == 3);
		unsigned previous = writes;
		*reg(SLOT + TCS_STATUS) = 1;
		*reg(TCS + TCS_IRQ_STATUS) |= 2;
		assert(!start() && alioth_panel_restore(&p) && bw_votes == 1 && !votes && writes == previous);
	}
	for (unsigned n = 1; n <= 18; ++n) {
		bw_setup();
		latch_irq = true;
		*reg(TCS + TCS_IRQ_STATUS) = 4;
		if (n == 14) *reg(SLOT + TCS_CONTROL) = 0;
		drop_tcs_write = n;
		assert(!start() && !locked && !votes && !packets && !p.pending && p.quarantined);
		assert(tcs_writes == n && bw_votes == (n > 12) && !p.voted);
		assert((*reg(TCS + TCS_IRQ_STATUS) & 4) && *reg(TCS + TCS_CONTROL) == TCS_CONTROL_ENABLE);
		unsigned previous = writes;
		assert(!start() && alioth_panel_restore(&p) && writes == previous);
	}
	bw_setup(); no_fast = true;
	assert(!start() && bw_votes == 1 && votes == 1 && !p.pending && !p.active);
	assert(!start() && bw_votes == 1);
	puts("alioth_panel_test: MM0/MM1 checked, including commit grouping, invalid resources, timeout and no release");
}

static void
normal(bool counter)
{
	reset();
	te_run = counter;
	assert(start() && p.active && p.pending && p.voted && !p.quarantined && !p.error);
	assert(measurements == 4 && p.before.mdp_hz > 299000000 && p.before.mdp_hz < 301000000);
	assert(p.after.mdp_hz > 399000000 && p.after.mdp_hz < 401000000);
	meter_restored();
	assert(p.before.sent == 30 && p.after.sent == 61 && p.after.edges == (counter ? 61u : 0u));
	assert(p.before.period_us >= 16620 && p.before.period_us <= 16710);
	assert(p.after.period_us >= 8190 && p.after.period_us <= 8280);
	assert(*reg(TCS) == 7 && *reg(SLOT + TCS_CONTROL) == TCS_CONTROL_ENABLE && !locked);
	assert(*reg(CC + K11A_MDP_CFG) == K11A_MDP400 && *reg(INTF + 0x288) == K11A_SYNC120);
	assert(packets == 7 && !start() && alioth_panel_restore(&p));
	assert(!p.active && !p.pending && p.voted && packets == 14);
	assert(measurements == 6 && p.restored.mdp_hz > 299000000 && p.restored.mdp_hz < 301000000);
	meter_restored();
	unsigned n = writes;
	assert(alioth_panel_restore(&p) && writes == n);
	assert(*reg(CC + K11A_MDP_CFG) == K11A_MDP300 && *reg(INTF + 0x288) == K11A_SYNC60);
	assert(*reg(DSI + K11A_TPG) == 0 && *reg(DSI + K11A_LENGTH) == 4 && *reg(DSI + K11A_INT) == 0x80);
	const uint32_t commands[] = { 0x1060, 0x5a5af0, 0x5a5afc, 0x16b0, 0x2ed1, 0xa5a5fc, 0xa5a5f0 };
	for (unsigned i = 0; i < 7; ++i) {
		assert(sent[i] == commands[i] && sent[7+i] == (i ? commands[i] : 0x60));
	}
}

static void
guards(void)
{
	reset();
	assert(!alioth_panel_start(&p, NULL, NULL, 0, false) && !writes && !p.tried);
	assert(!alioth_panel_start(&p, &sample_board, &display, 1, false) && !writes && p.before.sent == 30);
	assert(!strcmp(p.error, "read-only") && !p.voted && !p.pending && !start() && !writes);
	reset();
	assert(!alioth_panel_start(&p, &sample_board, &display, 119, true) && !writes && !strcmp(p.error, "layout"));
	reset();
	assert(!alioth_panel_start(&p, &sample_board, &display, 120, false) && !writes);
	reset(); boot_args = "backlight=2"; assert(start() && p.active);
	reset(); bus = 0; assert(!start() && !writes);
	reset(); frozen = true; assert(!start() && !writes && !strcmp(p.error, "60 Hz baseline"));
	reset(); no_frames = true; assert(!start() && !writes);
	reset(); te_run = te_bad = true; assert(!start() && !writes);
	reset(); bad_mapping = RSC; assert(!start() && !writes && !strcmp(p.error, "unmapped"));
	reset(); bad_mapping = DSI; assert(!start() && !writes);
	reset(); bad_mapping = 0x80860000; assert(!start() && !writes);
	const uint32_t corrupt[] = { CC + 0x3000, CC + 0x2080, CC + 0x200c, CC + 0x1004, CC + 0x1040,
	    CC + K11A_MDP_CMD, CC + K11A_MDP_CFG, DSI, DSI + 4, DSI + K11A_TPG, DSI + K11A_DMA, DSI + 0x84,
	    DSI + K11A_INT, INTF + 0x288, INTF + 0x2b4, INTF + 0x294, RSC, RSC + 0xc, TCS + TCS_STATUS,
	    TCS + TCS_CMD_ENABLE, SLOT + TCS_CONTROL, SLOT + TCS_WAIT_FOR_COMPLETION, TCS + TCS_IRQ_STATUS };
	for (unsigned i = 0; i < sizeof(corrupt)/sizeof(corrupt[0]); ++i) {
		reset(); *reg(corrupt[i]) ^= 1;
		if (!i) *reg(corrupt[i]) = 0;
		assert(!start() && !writes && !locked);
	}
	const vm_offset_t changed[] = { display.vig, display.vig + 8, display.vig + 0xc, display.vig + 0x14,
	    display.vig + 0x24, display.vig + 0x30, display.ctl, display.ctl + 0x18 };
	for (unsigned i = 0; i < sizeof(changed) / sizeof(changed[0]); ++i) {
		reset(); *reg(changed[i]) ^= 1;
		assert(!start() && !writes && !votes && !p.pending);
	}
	reset(); *reg(DSI + 8) = 2; assert(!start() && !writes);
	reset(); *reg(DSI + 8) = 4; assert(!start() && !writes);
	reset(); db[1] ^= 1; assert(!start() && !writes && !strcmp(p.error, "DRV2 or MMCX"));
	reset(); db[40] ^= 16; assert(!start() && !writes);
	reset(); db[44] ^= 1; assert(!start() && !writes);
	reset(); db[10] = db[2]; db[11] = db[3]; assert(!start() && !writes);
}

static void
failures(void)
{
	reset(); stale_vote = true;
	assert(!start() && !p.voted && p.quarantined && !p.pending && !packets && !locked && votes == 1);
	assert(!start() && votes == 1 && !(*reg(TCS) & 2));
	reset(); timeout_vote = true;
	assert(!start() && p.quarantined && !packets && !p.voted && !locked);
	reset(); ignored = SLOT + TCS_CMD_DATA(0);
	assert(!start() && !votes && p.quarantined && !packets);
	reset(); stuck_rcg = true;
	assert(!start() && p.voted && !packets && p.pending && !strcmp(p.error, "MDP 400 MHz"));
	stuck_rcg = false;
	assert(alioth_panel_restore(&p) && !p.pending);
	reset(); ignored = CC + K11A_MDP_CFG;
	assert(!start() && !packets && !p.pending);
	reset(); ignored = INTF + 0x288;
	assert(!start() && packets == 14 && !p.pending && !strcmp(p.error, "K11A timing"));
	reset(); no_fast = true;
	assert(!start() && p.after.sent == 30 && !p.pending && !p.active && packets == 14);
	assert(*reg(INTF + 0x288) == K11A_SYNC60 && *reg(CC + K11A_MDP_CFG) == K11A_MDP300);
	for (unsigned packet = 1; packet <= 7; ++packet) {
		reset(); fail_at = packet;
		assert(!start() && !p.pending && !p.active && p.voted && packets >= 8);
		assert(sent[packets - 7] == 0x60 && sent[packets - 1] == 0xa5a5f0);
		assert(*reg(INTF + 0x288) == K11A_SYNC60 && *reg(CC + K11A_MDP_CFG) == K11A_MDP300);
	}
	reset(); lost = true;
	assert(!start() && p.pending && p.fifo_dirty && !bus);
	bus = 1; lost = false;
	assert(alioth_panel_restore(&p) && !p.pending);
	reset(); stuck_dma = true;
	assert(!start() && p.pending && p.fifo_dirty && packets == 1);
	stuck_dma = false; *reg(DSI + 8) = 0;
	assert(alioth_panel_restore(&p) && !p.pending);
	reset(); assert(start());
	fail_at = 8;
	assert(!alioth_panel_restore(&p) && p.pending && *reg(CC + K11A_MDP_CFG) == K11A_MDP400);
	assert(alioth_panel_restore(&p) && !p.pending);
}

/* Run the header's exit path with no sleeps, new mappings or RPMh access.
 * A second call below is a host retry after a fault is removed. The kernel
 * currently attempts the restore just once at loader return. */
static bool
try_exit(void)
{
	uint64_t began = us;
	exiting = true;
	bool restored = alioth_panel_restore(&p);
	exiting = false;
	assert(us - began < 500000 && !p.active && !locked && votes == 1);
	assert(restored == !p.pending);
	return restored;
}

static void
check_restored(void)
{
	assert(!p.pending && !p.active && !p.panel_changed && !p.fifo_dirty);
	meter_restored();
	assert(p.restored.mdp_hz > 299000000 && p.restored.mdp_hz < 301000000);
	assert(p.voted && !p.quarantined && p.restored.sent == 4 && p.restored.us == 68000);
	assert(latched_mdp == K11A_MDP300 && *reg(CC + K11A_MDP_CFG) == latched_mdp);
	assert(*reg(INTF + 0x288) == K11A_SYNC60 && !*reg(CC + K11A_MDP_CMD));
	assert(*reg(DSI + K11A_LENGTH) == 4 && !*reg(DSI + K11A_TPG) && *reg(DSI + K11A_INT) == 0x80);
	unsigned previous = writes;
	assert(try_exit() && !start() && writes == previous);
}

/* Lose one write at a time from setup through unmasking. Seed the old
 * control word so its restoration (write 11) is observable. The unrelated
 * pending IRQ must remain set, including on a missed write-one-to-clear. */
static void
vote_faults(void)
{
	reset(); slot_contended = true;
	assert(!start() && !votes && !p.voted && !p.quarantined && !locked && tcs_writes == 2);
	assert(*reg(TCS) == 7 && *reg(TCS + TCS_IRQ_STATUS) == 1 && !packets);
	reset(); frame_changed = true;
	assert(!start() && !strcmp(p.error, "firmware changed") && p.voted && !p.pending && !p.quarantined);
	assert(votes == 1 && !locked && !packets && latched_mdp == K11A_MDP300 && writes == tcs_writes + meter_writes);
	for (unsigned n = 1; n <= 15; ++n) {
		reset();
		latch_irq = true;
		*reg(TCS + TCS_IRQ_STATUS) = 4;
		if (n == 11) *reg(SLOT + TCS_CONTROL) = 0;
		drop_tcs_write = n;
		assert(!start() && !strcmp(p.error, "MMCX vote") && !locked);
		assert(tcs_writes == n && p.quarantined && !p.pending && !p.active);
		assert(p.voted == (n > 9) && votes == (n > 9) && !packets);
		assert((*reg(TCS + TCS_IRQ_STATUS) & 4) && latched_mdp == K11A_MDP300);
		unsigned previous = writes;
		assert(!start() && alioth_panel_restore(&p) && writes == previous);
	}
	puts("alioth_panel_test: all 15 dropped MMCX writes quarantined, no timing change or retry");
}

static void
packet_faults(void)
{
	static const uint32_t sequence[7] = { 0x1060, 0x5a5af0, 0x5a5afc, 0x16b0, 0x2ed1, 0xa5a5fc, 0xa5a5f0 };
	for (unsigned direction = 0; direction < 2; ++direction) {
		for (unsigned n = 1; n <= 7; ++n) {
			for (unsigned kind = MISSING_COMPLETION; kind <= FOREIGN_IRQ; ++kind) {
				reset();
				if (direction) assert(start());
				unsigned first = packets;
				fail_at = first + n;
				fault = (enum packet_fault)kind;
				if (direction) {
					assert(!try_exit());
				} else {
					assert(!start() && !strcmp(p.error, "K11A timing"));
				}
				for (unsigned i = 0; i < n; ++i) {
					assert(sent[first + i] == (direction && !i ? 0x60 : sequence[i]));
				}
				/* A lost completion with clean FIFO still permits the vendor
				 * close commands. Never send them into an unavailable FIFO. */
				unsigned next = fail_at;
				if (kind == MISSING_COMPLETION && n > 1) {
					if (n < 6) assert(sent[next++] == sequence[5]);
					if (n < 7) assert(sent[next++] == sequence[6]);
				}
				assert(!p.active && votes == 1 && p.voted && !p.quarantined);
				assert(p.packets + 1 == packets);
				if (direction || kind != MISSING_COMPLETION) {
					assert(p.pending && p.panel_changed && latched_mdp == K11A_MDP400 && packets == next);
					assert(p.fifo_dirty == (kind == CLOCK_LOST || kind == DMA_BUSY));
					if (kind != MISSING_COMPLETION) {
						unsigned previous = writes;
						assert(!try_exit() && writes == previous && packets == next);
						if (kind == FOREIGN_IRQ) assert(*reg(DSI + K11A_INT) & (1u << 24));
					}
					/* Release the fault outside the code under test. */
					lost = stuck_dma = false;
					bus = 1;
					*reg(DSI + 8) = 0;
					*reg(DSI + K11A_INT) &= ~(1u << 24);
					assert(try_exit());
				}
				assert(packets == next + 7 && sent[next] == 0x60);
				for (unsigned i = 1; i < 7; i++) assert(sent[next + i] == sequence[i]);
				check_restored();
			}
		}
	}
	puts("alioth_panel_test: 7 packets x 2 directions x 4 faults, checked completion loss, clock loss, DMA busy and foreign IRQ");
}

static void
phase_faults(void)
{
	reset(); ignored = DSI + K11A_LENGTH;
	assert(!start() && !strcmp(p.error, "K11A timing") && !packets && !p.pending && !p.fifo_dirty);
	assert(latched_mdp == K11A_MDP300 && *reg(DSI + K11A_LENGTH) == 4 && !*reg(DSI + K11A_TPG));

	for (unsigned period = 0; period < 2; ++period) {
		reset();
		te_run = true;
		fail_fast_te = !period;
		fail_fast_period = period;
		assert(!start() && !strcmp(p.error, "120 Hz transfers") && p.after.sent == 61 && packets == 14);
		assert(period ? !p.after.periods : p.after.edges == 30);
		check_restored();
	}

	reset(); assert(start()); ignored = INTF + 0x288;
	assert(!try_exit() && p.panel_changed && *reg(INTF + 0x288) == K11A_SYNC120);
	assert(!p.restored.us && latched_mdp == K11A_MDP400);
	ignored = 0;
	assert(try_exit() && packets == 21);
	check_restored();

	reset(); assert(start()); no_frames = true;
	assert(!try_exit() && p.panel_changed && !p.restored.sent && latched_mdp == K11A_MDP400);
	no_frames = false;
	assert(try_exit() && packets == 21);
	check_restored();

	/* Once 60 Hz transfers were confirmed, a retry only finishes the clock.
	 * A new configuration word is not proof the update was applied. */
	for (unsigned n = 0; n < 3; ++n) {
		reset(); assert(start());
		if (n == 0) *reg(CC + 0x1000) = 0;
		if (n == 1) ignored = CC + K11A_MDP_CFG;
		if (n == 2) stuck_rcg = true;
		assert(!try_exit() && !p.panel_changed && p.restored.sent == 4 && latched_mdp == K11A_MDP400);
		*reg(CC + 0x1000) = 0xd9000005;
		ignored = 0;
		stuck_rcg = false;
		assert(try_exit() && packets == 14);
		check_restored();
	}
	puts("alioth_panel_test: FIFO setup, fast counters and pointer, return sync, transfers, PLL and clock retries checked");
}

static void
probe_only(void)
{
	meter_scope = true;
	reset();
	assert(!alioth_panel_meter(&p, &sample_board, &display, 0));
	assert(!alioth_panel_meter(&p, &sample_board, &display, 2) && !writes && !p.tried);
	assert(alioth_panel_meter(&p, &sample_board, &display, 1));
	assert(p.meter_only && p.measured && !p.error && p.disp_sel == 0x11 && p.gcc_sel == 0x56);
	assert(p.brief_hz > 299000000 && p.brief_hz < 301000000);
	assert(p.before.mdp_hz > 299000000 && p.before.mdp_hz < 301000000);
	assert(measurements == 2 && writes && writes == meter_writes);
	assert(!p.voted && !p.pending && !p.active && !p.quarantined && !packets && !tcs_writes && !votes);
	assert(!p.dsi && !p.tcs && latched_mdp == K11A_MDP300);
	unsigned previous = writes;
	assert(!alioth_panel_meter(&p, &sample_board, &display, 1));
	assert(alioth_panel_restore(&p) && writes == previous);
	meter_restored();
	for (unsigned n = 1; n <= previous; ++n) {
		reset(); drop_meter = n;
		assert(!alioth_panel_meter(&p, &sample_board, &display, 1));
		assert(!p.measured && !p.pending && !votes && !packets && writes == meter_writes);
		meter_restored();
	}
	reset(); *reg(CC + K11A_MDP_CFG) = K11A_MDP400;
	assert(!alioth_panel_meter(&p, &sample_board, &display, 1) && !writes);
	reset(); *reg(INTF + 0x288) = K11A_SYNC120;
	assert(!alioth_panel_meter(&p, &sample_board, &display, 1) && !writes);
	reset(); wrong_route = true;
	assert(!alioth_panel_meter(&p, &sample_board, &display, 1));
	assert(!p.measured && p.disp_sel == 0x13 && !measurements && writes == meter_writes);
	meter_restored();
	reset(); fake_rate = 400;
	assert(!alioth_panel_meter(&p, &sample_board, &display, 1));
	assert(!p.measured && !p.pending && writes == meter_writes && !votes && !packets);
	meter_restored();
	meter_scope = false;
	puts("alioth_panel_test: P0 writes confined to the counter and its debug route");
}

static void
meter_faults(void)
{
	const unsigned pages[] = { CC + 0x4000, G + 0x60000, G + 0x40000 };
	for (unsigned i = 0; i < 3; ++i) {
		reset(); bad_mapping = pages[i];
		assert(!start() && !writes && !votes && !p.pending);
	}
	for (unsigned n = 0; n < DEBUG_WORDS - 1; ++n) {
		reset(); *reg(debug[n].addr) = 0xffffffffu;
		assert(!start() && !writes && !votes && !p.pending);
	}
	reset(); *reg(CONTROL) |= K11A_COUNT_RUN;
	assert(!start() && !writes && !votes);
	reset(); *reg(CC + 0x500c) |= 1;
	assert(!start() && !writes && !votes);
	reset(); *reg(G + 0x62008) |= 1;
	assert(!start() && !writes && !votes);
	reset(); lck_mtx_lock(&measure_lock);
	assert(!start() && !writes && !votes);
	lck_mtx_unlock(&measure_lock);

	reset(); *reg(XO) |= 1;
	assert(start() && try_exit() && (*reg(XO) & 1));
	reset(); stale_done = true;
	assert(!start() && !votes && !measurements);
	meter_restored();
	reset(); fixed_count = true;
	assert(!start() && !votes && measurements == 2);
	meter_restored();
	reset(); fake_rate = 345;
	assert(!start() && !votes && !packets && measurements == 2);
	meter_restored();
	reset(); fake_rate = 300;
	assert(!start() && votes == 1 && !packets && !p.pending && measurements == 6);
	meter_restored();

	for (unsigned n = 1; n <= 6; ++n) {
		reset(); fail_meter = n;
		if (n <= 2) {
			assert(!start() && !votes && !packets && !p.pending);
		} else if (n <= 4) {
			assert(!start() && p.voted && !packets && !p.pending && latched_mdp == K11A_MDP300);
		} else {
			assert(start() && !try_exit() && p.pending && p.voted && !p.panel_changed && packets == 14);
			assert(try_exit() && packets == 14);
		}
		meter_restored();
	}
	/* Drop each mux, divider, branch and control write, including the
	 * cleanup writes. Initial words have unrelated bits set. */
	reset(); assert(start() && try_exit());
	assert(meter_writes && meter_writes % 3 == 0);
	unsigned per_rate = meter_writes / 3;
	for (unsigned n = 1; n <= 3 * per_rate; ++n) {
		reset(); drop_meter = n;
		if (n <= per_rate) {
			assert(!start() && !votes && !packets && !p.pending);
		} else if (n <= 2 * per_rate) {
			assert(!start() && p.voted && !packets && !p.pending && latched_mdp == K11A_MDP300);
		} else {
			assert(start() && !try_exit() && p.pending && !p.panel_changed && p.voted);
			meter_restored();
			assert(try_exit() && packets == 14);
		}
		meter_restored();
	}
	printf("alioth_panel_test: %u individual dropped meter writes detected and cleaned up\n", 3 * per_rate);
	reset(); assert(start());
	unsigned old = meter_writes;
	lck_mtx_lock(&measure_lock);
	assert(!try_exit() && p.pending && !p.panel_changed && p.voted && !p.restored.mdp_hz);
	assert(meter_writes == old && latched_mdp == K11A_MDP300);
	lck_mtx_unlock(&measure_lock);
	assert(try_exit() && packets == 14);
	check_restored();
	puts("alioth_panel_test: both meter windows, untrusted routes, contention and exit retry checked");
}

/* A deliberately stronger failure model: the clock update strobe never
 * reaches the device, while CFG reads back from its shadow. Report any
 * undetected mismatch separately from the regression checks. */
static int
audit_strobe(void)
{
	/* Isolate the clock helper. Do not assume what frame rate a panel
	 * would deliver if the faster clock had failed to take effect. */
	reset();
	assert(start() && try_exit());
	ignored = CC + K11A_MDP_CMD;
	bool faster = k11a_clock(&p, K11A_MDP400);
	bool mismatched = faster && latched_mdp != K11A_MDP400;
	printf("alioth_panel_test: lost fast clock strobe, acknowledged=%u applied=%u MHz\n",
	    (unsigned)faster, latched_mdp == K11A_MDP300 ? 300u : 400u);
	reset();
	assert(start());
	ignored = CC + K11A_MDP_CMD;
	bool restored = try_exit();
	printf("alioth_panel_test: lost return strobe, restore=%u pending=%u applied=%u MHz\n",
	    (unsigned)restored, (unsigned)p.pending, latched_mdp == K11A_MDP300 ? 300u : 400u);
	if (mismatched || restored || !p.pending || !p.voted || latched_mdp != K11A_MDP400) return 1;
	ignored = 0;
	assert(try_exit() && packets == 14);
	check_restored();
	reset(); ignored = CC + K11A_MDP_CMD;
	assert(!start() && !packets && p.voted && !p.pending && latched_mdp == K11A_MDP300);
	assert(p.after.mdp_hz > 299000000 && p.after.mdp_hz < 301000000);
	meter_restored();
	return 0;
}

/* Only a live, already verified K11A route may change. Current scanout
 * can be compressed. Never reprogram its pipe, drop its lease or change
 * the MDP clock while showing the second arm of the comparison. */
static void
live_compare(void)
{
	reset();
	assert(!alioth_panel_compare60(&p) && !writes);
	assert(start());
	unsigned before = writes;
	ctl[0x18 / 4] = 1;
	assert(!alioth_panel_compare60(&p) && writes == before && p.active);
	ctl[0x18 / 4] = 0;
	*reg(DSI + 8) = 2;
	assert(!alioth_panel_compare60(&p) && writes == before && p.active);
	*reg(DSI + 8) = 0;
	*reg(DSI + K11A_INT) |= 1u << 24;
	assert(!alioth_panel_compare60(&p) && writes == before && p.active);
	*reg(DSI + K11A_INT) &= ~(1u << 24);
	vig[5] = 0xa0000000;
	vig[12] = 42;
	assert(alioth_panel_compare60(&p) == p.before.period_us);
	assert(!p.active && p.pending && p.voted && !p.panel_changed && !p.fifo_dirty);
	assert(latched_mdp == K11A_MDP400 && measurements == 4 && votes == 1);
	assert(vig[5] == 0xa0000000 && vig[12] == 42 && packets == 14 && sent[7] == 0x60);
	assert(*reg(INTF+0x288) == K11A_SYNC60 && p.restored.sent == 4);
	before = writes;
	assert(!alioth_panel_compare60(&p) && before == writes);
	assert(try_exit() && packets == 14 && latched_mdp == K11A_MDP300);
	for (unsigned i=0; i<9; ++i) {
		reset();
		assert(start());
		if (i==7) ignored = INTF+0x288;
		else if (i==8) no_frames = true;
		else fail_at = 8+i;
		assert(alioth_panel_compare60(&p) == ~0u && !p.active);
		assert(p.pending && p.panel_changed && latched_mdp == K11A_MDP400);
		before = writes;
		assert(!alioth_panel_compare60(&p) && before == writes);
		ignored = fail_at = 0;
		no_frames = false;
		assert(try_exit() && latched_mdp == K11A_MDP300);
	}
	puts("alioth_panel_test: live 120 to 60, seven command faults, no progress and exit");
}

int
main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--audit-strobe")) return audit_strobe();
	if (argc != 1) return 2;
	guards();
	live_compare();
	bw_checks();
	normal(false);
	normal(true);
	failures();
	vote_faults();
	packet_faults();
	phase_faults();
	probe_only();
	meter_faults();
	if (audit_strobe()) return 1;
	puts("alioth_panel_test: host regressions passed, including lost clock updates");
	return 0;
}
