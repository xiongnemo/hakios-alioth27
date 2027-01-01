/*
 * SM8250 ISP clocks, CSI and single-frame DMA. Model the MMIO boundaries,
 * including delayed/lost acknowledgments and poisoned readback. No camera.
 */
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#ifdef NDEBUG
#error "alioth_camera_isp_test requires assertions"
#endif

typedef uintptr_t vm_offset_t;
#define camcc 0x10000u
#define gcc 0x20000u
#define csid 0x30000u
#define ife 0x40000u
/* The Lucid layout in camera.c. */
#define PLL_MODE 0
#define PLL_L_VAL 4
#define PLL_CAL_L_VAL 8
#define PLL_USER_CTL 0xc
#define PLL_USER_CTL_U 0x10
#define PLL_USER_CTL_U1 0x14
#define PLL_CONFIG_CTL 0x18
#define PLL_CONFIG_CTL_U 0x1c
#define PLL_CONFIG_CTL_U1 0x20
#define PLL_OPMODE 0x38
#define PLL_ALPHA_VAL 0x40
#define HIGH (1u << 31)
#define DEST 0x40001000ull
static bool csid_running, tpg_running, ife_running;
static uint32_t rd(vm_offset_t);
static void wr(vm_offset_t, uint32_t);
static void say(const char *format, ...) { (void)format; }
static void give_up(const char *reason) { assert(reason && *reason); }
static uint64_t elapsed;
static void spin_us(unsigned us) { elapsed += us; }

static bool
wait_reg(vm_offset_t base, uint32_t reg, uint32_t mask, uint32_t wanted, unsigned us)
{
	for (unsigned i = 0; i <= us; i += 10) {
		if ((rd(base + reg) & mask) == wanted) return true;
		spin_us(10);
	}
	return false;
}

static bool
wait_bits(uint32_t reg, uint32_t mask, uint32_t wanted, unsigned us)
{
	return wait_reg(camcc, reg, mask, wanted, us);
}

/* Model a write that landed but whose readback was wrong. */
static unsigned checked, fail_check;
static bool
checked_put(vm_offset_t address, uint32_t value, uint32_t mask)
{
	wr(address, value);
	uint32_t observed = rd(address);
	if (++checked == fail_check) observed ^= mask;
	return (observed & mask) == (value & mask);
}

static bool
camcc_any(uint32_t offset, uint32_t value, uint32_t mask)
{
	return checked_put(camcc + offset, value, mask);
}

static bool
blk_put(vm_offset_t base, const char *name, uint32_t off, uint32_t v, bool check)
{
	assert((base == csid && !strcmp(name, "CSID")) || (base == ife && !strcmp(name, "IFE")));
	if (check) return checked_put(base + off, v, ~0u);
	wr(base + off, v);
	return true;
}

#include "board/alioth_camera_isp.h"

#define REG(a) regs[((a) - camcc) / 4]
static uint32_t regs[(ife + 0x2000 - camcc) / 4], initial[(csid - camcc) / 4];
static unsigned scenarios, writes, csid_resets, ife_resets, armed, updates;
static bool no_lock, stuck_lock, stale_ife, stale_csid;
static unsigned ignore_reset;
static vm_offset_t jam, corrupt, stuck_rcg;
static bool damaged;
static vm_offset_t trace[512];

static vm_offset_t cb[] = {
	camcc + 0xc0f4, camcc + 0xc040, camcc + 0xc018, camcc + 0xc034, camcc + 0xc03c, camcc + 0x603c,
	camcc + 0x6038, camcc + 0xc11c, camcc + 0xc114, camcc + 0xc044, gcc + 0xb02c, gcc + 0xb030
};
static uint16_t rcg[] = { 0x7058, 0xc0f8, 0xa068, 0x6020, 0xc01c, 0xc000 };
static const uint16_t source[] = { 0x20e, 0x301, 0x301, 0x203, 0x301, 0x301 };

static uint32_t
rd(vm_offset_t a)
{
	assert(a >= camcc && a < ife + 0x2000 && !(a & 3));
	/* CSID and IFE registers are not touched until their five clocks
	 * are running. They may not be read after those clocks stop. */
	if (a >= csid) {
		for (unsigned i = 0; i < 5; i++) assert((REG(cb[i]) & (HIGH | 1)) == 1);
	}
	return REG(a);
}

static void
wr(vm_offset_t a, uint32_t v)
{
	uint32_t old = rd(a);
	assert(writes < sizeof(trace) / sizeof(trace[0]));
	trace[writes++] = a;
	if (jam == a) return;
	if (a == corrupt) {
		v ^= 1;
		damaged = true;
	}
	for (unsigned i = 0; i < 12; i++) {
		if (a != cb[i]) continue;
		if (v & 1) {
			assert((REG(camcc + PLL_MODE) & (HIGH | 5)) == (HIGH | 5));
			for (unsigned j = 0; j < i; j++) assert(REG(cb[j]) & 1);
			for (unsigned j = 0; j < 6; j++) assert((REG(camcc + rcg[j] + 4) & 0x371f) == source[j]);
		} else {
			for (unsigned j = i + 1; j < 12; j++) assert(!(REG(cb[j]) & 1));
		}
		REG(a) = v & 1 ? v & ~HIGH : v | HIGH;
		return;
	}
	for (unsigned i = 0; i < 6; i++) {
		if (a == camcc + rcg[i]) {
			assert((v & 1) && !(old & 1));
			REG(a) = a == stuck_rcg ? v : v & ~1u;
			return;
		}
		if (a == camcc + rcg[i] + 4) assert(!(REG(a - 4) & 1));
	}
	if (a == camcc + PLL_OPMODE) {
		assert(!(REG(camcc + PLL_MODE) & 1));
		if (v && !no_lock) REG(camcc + PLL_MODE) |= HIGH;
		if (!v && !stuck_lock) REG(camcc + PLL_MODE) &= ~HIGH;
	}
	if (a == camcc + PLL_MODE) v = (v & ~HIGH) | (old & HIGH);
	for (unsigned i = 0; i < 9; i++) {
		if (a != camcc + kona_pll[i]) continue;
		if (a == camcc + PLL_USER_CTL && !((v ^ old) & ~7u)) continue;
		assert(!REG(camcc + PLL_OPMODE) && !(REG(camcc + PLL_MODE) & (HIGH | 1)));
	}

	if (a == csid + K_CSID_IRQ_CMD && !stale_csid) {
		REG(csid + K_CSID_TOP_IRQ_STATUS) &= ~REG(csid + K_CSID_TOP_IRQ_CLEAR);
		REG(csid + K_CSID_TOP_IRQ_CLEAR) = 0;
	}
	if (a == csid + K_CSID_RST_STROBES) {
		assert(v == (csid_resets ? 1u : 0x1eu));
		if (++csid_resets != ignore_reset) REG(csid + K_CSID_TOP_IRQ_STATUS) |= 1;
	}
	if (a == ife + K_IFE_IRQ_CMD && !stale_ife) {
		REG(ife + K_IFE_IRQ_STATUS0) &= ~REG(ife + K_IFE_IRQ_CLEAR0);
		REG(ife + K_IFE_IRQ_CLEAR0) = 0;
	}
	if (a == ife + K_IFE_GLOBAL_RESET) {
		assert(v == 2 && REG(ife + K_IFE_IRQ_MASK0) == K_IFE_RESET_DONE);
		if (++ife_resets != ignore_reset) REG(ife + K_IFE_IRQ_STATUS0) |= K_IFE_RESET_DONE;
	}
	if (a == ife + K_WM0_CFG && (v & 1)) {
		assert(!damaged && v == 0x10001 && ife_resets == 1);
		assert(REG(ife + K_WM0_IMAGE_ADDR) == DEST && !REG(ife + K_WM0_FRAME_INC));
		assert(REG(ife + K_WM0_IMAGE_CFG_0) == 0xffff && !REG(ife + K_WM0_IMAGE_CFG_1));
		assert(!REG(ife + K_WM0_PACKER) && !REG(ife + K_BUS_ADDR_SYNC));
		armed++;
	}
	if (a == ife + K_IFE_REG_UPDATE) {
		assert(v == 1);
		updates++;
	}
	if (a == csid + K_CSID_TPG_CTRL && v) assert(armed && updates);
	REG(a) = v;
}

static void
setup(void)
{
	scenarios++;
	memset(regs, 0, sizeof(regs));
	memset(&kona_clk, 0, sizeof(kona_clk));
	memset(&kona_frame, 0, sizeof(kona_frame));
	csid_running = tpg_running = ife_running = false;
	checked = fail_check = writes = csid_resets = ife_resets = armed = updates = ignore_reset = 0;
	no_lock = stuck_lock = stale_ife = stale_csid = damaged = false;
	jam = corrupt = stuck_rcg = elapsed = 0;
	for (unsigned i = 0; i < 9; i++) REG(camcc + kona_pll[i]) = 0x3500 + 8*i;
	for (unsigned i = 0; i < 12; i++) REG(cb[i]) = HIGH | 0x20;
	for (unsigned i = 0; i < 6; i++) REG(camcc + rcg[i] + 4) = 0x8107;
	REG(camcc + PLL_MODE) = 0x400;
	REG(ife + K_IFE_HW_VERSION) = 0x10000001;
	REG(ife + K_BUS_HW_VERSION) = 0x20000000;
	REG(csid + K_CSID_HW_VERSION) = 0x20000001;
	memcpy(initial, regs, sizeof(initial));
}

static void
restored(void)
{
	assert(kona_clocks_down() && !kona_clk.ready && !kona_clk.saved);
	assert(!kona_clk.branches && !kona_clk.rcgs);
	assert(!memcmp(regs, initial, sizeof(initial)));
	unsigned n = writes;
	assert(kona_paths_down() && kona_clocks_down() && writes == n);
}

static void
check_clocks(void)
{
	setup();
	assert(kona_clocks_up());
	assert(!kona_clocks_up() && kona_clk.ready && kona_clk.saved);
	assert(kona_clk.branches == 12 && kona_clk.rcgs == 6);
	assert(rd(camcc + PLL_L_VAL) == 0x3e && rd(camcc + PLL_ALPHA_VAL) == 0x8000);
	assert(rd(camcc + PLL_USER_CTL) == 0x3107 && rd(camcc + PLL_OPMODE) == 1);
	unsigned up = checked, start = writes;
	restored();
	for (unsigned i = 12; i; --i) assert(trace[start++] == cb[i-1]);
	for (unsigned i = 6; i; --i) {
		assert(trace[start++] == camcc + rcg[i-1] + 4);
		assert(trace[start++] == camcc + rcg[i-1]);
	}
	unsigned down = checked - up;
	/* Every checked register operation, on startup and restoration. */
	for (unsigned i = 1; i <= up + down; i++) {
		setup();
		fail_check = i;
		assert(kona_clocks_up() == (i > up));
		if (i > up) assert(!kona_clocks_down() && kona_clk.saved);
		restored();
	}
	setup();
	no_lock = true;
	assert(!kona_clocks_up() && elapsed >= 1000);
	restored();
	for (unsigned i = 0; i < 6; i++) {
		setup();
		stuck_rcg = camcc + rcg[i];
		assert(!kona_clocks_up() && !kona_clocks_down() && kona_clk.saved);
		REG(stuck_rcg) &= ~1u;
		stuck_rcg = 0;
		restored();
	}
	for (unsigned i = 0; i < 12; i++) {
		setup();
		jam = cb[i];
		assert(!kona_clocks_up() && kona_clk.branches == i + 1);
		jam = 0;
		restored();
		setup();
		assert(kona_clocks_up());
		jam = cb[i];
		assert(!kona_clocks_down() && kona_clk.branches == i + 1 && kona_clk.saved);
		assert(rd(camcc + PLL_OPMODE) == 1);
		jam = 0;
		restored();
	}
	for (unsigned i = 0; i < 2; i++) {
		setup();
		assert(kona_clocks_up());
		if (i) stuck_lock = true;
		else jam = camcc + PLL_OPMODE;
		assert(!kona_clocks_down() && kona_clk.saved && (rd(camcc + PLL_MODE) & HIGH));
		assert(rd(camcc + PLL_L_VAL) == 0x3e);
		jam = 0;
		stuck_lock = false;
		restored();
	}
}

static void
check_inherited(void)
{
	static const vm_offset_t masked[] = { ife + K_IFE_IRQ_MASK0, ife + K_IFE_IRQ_MASK1,
	    ife + K_BUS_IRQ_MASK0, ife + K_BUS_IRQ_MASK1, csid + K_CSID_CSI2_RX_IRQ_MASK,
	    csid + K_CSID_TOP_IRQ_MASK, csid + K_CSID_TPG_CTRL };
	for (unsigned i = 0; i < 22; i++) {
		setup();
		if (i < 3) REG(camcc + PLL_MODE) |= i == 0 ? 1 : i == 1 ? HIGH : 1u << 20;
		else if (i == 3) REG(camcc + PLL_OPMODE) = 1;
		else if (i < 16) REG(cb[i-4]) |= 1;
		else REG(camcc + rcg[i-16]) = 1;
		assert(!kona_clocks_up() && !writes && !kona_clk.saved);
	}
	for (unsigned i = 0; i < 22; i++) {
		setup();
		if (i < 7) REG(masked[i]) = 1;
		else if (i < 11) REG(ife + K_WM0_CFG + 0x100*(i-7)) = 1;
		else if (i < 15) REG(csid + K_CSID_RDI0_CFG0 + 0x100*(i-11)) = HIGH;
		else if (i < 19) REG(csid + K_CSID_RDI0_IRQ_MASK + 0x10*(i-15)) = 1;
		else if (i == 19) REG(ife + K_IFE_HW_VERSION) = 0;
		else if (i == 20) REG(ife + K_BUS_HW_VERSION) = ~0u;
		else REG(csid + K_CSID_HW_VERSION) ^= 1;
		assert(!kona_clocks_up() && kona_clk.branches == 5);
		assert(!armed && !csid_resets && !ife_resets);
		restored();
	}
}

static bool
path(bool pattern)
{
	return kona_csid_reset() && kona_csid_config(pattern ? -1 : 1, 4, 0x3210, pattern ? K_TPG_VC : 0,
	    4000, 3000, false) && kona_ife_config(DEST, 5008, 0) && (!pattern || kona_tpg_start());
}

static void
check_frame(void)
{
	assert(K_RAW10_STRIDE(4000) == 5008 && K_RAW10_STRIDE(640) == 800);
	for (unsigned i = 0; i < 2; i++) {
		setup();
		uint32_t inherited = i ? K_IFE_RESET_DONE : 0;
		REG(ife + K_IFE_IRQ_MASK0) = inherited;
		assert(!kona_csid_reset() && !kona_tpg_start() && !writes);
		assert(kona_clocks_up());
		unsigned clocks = checked;
		assert(path(i));
		unsigned path_checks = checked - clocks;
		assert(armed == 1 && updates == 1 && csid_resets == 2 && ife_resets == 1);
		assert(rd(csid + K_CSID_CSI2_RX_CFG0) == (i ? 0x32103u : 0x132103u));
		assert(rd(csid + K_CSID_RDI0_CFG0) == (0x802bf007u | (i ? 10u << 22 : 0u)));
		assert(rd(csid + K_CSID_RDI0_CTRL) == 1 && rd(ife + K_WM0_IMAGE_CFG_2) == 5008);
		assert(rd(csid + K_CSID_TPG_CTRL) == (i ? 0x408037u : 0u));
		if (i) {
			assert(rd(csid + K_CSID_TPG_DT0_CFG0) == (4000u << 16 | 3000));
			assert(rd(csid + K_CSID_TPG_DT0_CFG1) == 0x2b);
		}
		assert(!kona_tpg_start() && !kona_clocks_down() && !kona_ife_config(DEST, 5008, 0));
		assert(kona_paths_down() && ife_resets == 2 && updates == 2 && kona_idle());
		assert(rd(ife + K_IFE_IRQ_MASK0) == inherited);
		restored();
		for (unsigned j = 1; j <= path_checks; j++) {
			setup();
			assert(kona_clocks_up());
			fail_check = checked + j;
			assert(!path(i) && kona_paths_down());
			restored();
		}
	}
	setup();
	assert(kona_clocks_up() && kona_csid_reset());
	unsigned n = writes;
	assert(!kona_csid_config(-1, 4, 0x3210, 0, 4000, 3000, false));
	assert(!kona_csid_config(1, 4, 0x3210, 0, 4002, 3000, false));
	assert(!kona_csid_config(1, 4, 0x3210, 0, 4000, 3000, true));
	assert(!kona_csid_config(1, 3, 0x3210, 0, 4000, 3000, false));
	assert(!kona_csid_config(1, 4, 0x1230, 0, 4000, 3000, false));
	assert(writes == n && kona_csid_config(1, 4, 0x3210, 0, 4000, 3000, false));
	n = writes;
	assert(!kona_ife_config(0, 5008, 0) && !kona_ife_config(DEST + 4, 5008, 0));
	assert(!kona_ife_config(DEST, 5000, 0) && !kona_ife_config(DEST, 4992, 0));
	assert(!kona_ife_config(DEST, 5008, 16) && !kona_ife_config(0xffff0000, 5008, 0));
	assert(!kona_ife_config(DEST + (1ull << 32), 5008, 0));
	assert(writes == n && kona_paths_down());
	restored();
}

static void
check_faults(void)
{
	const unsigned geometry[] = { K_BUS_ADDR_SYNC, K_BUS_TEST_CTRL, K_WM0_IMAGE_ADDR,
	    K_WM0_IMAGE_CFG_0, K_WM0_IMAGE_CFG_1, K_WM0_IMAGE_CFG_2, K_WM0_PACKER, K_WM0_FRAME_INC };
	for (unsigned i = 0; i < sizeof(geometry) / sizeof(geometry[0]); i++) {
		setup();
		assert(kona_clocks_up());
		corrupt = ife + geometry[i];
		assert(!path(true) && damaged && !armed && !updates);
		corrupt = 0;
		assert(kona_paths_down() && kona_idle());
		restored();
	}
	for (unsigned i = 0; i < 3; i++) {
		setup();
		assert(kona_clocks_up());
		if (!i) {
			REG(csid + K_CSID_TOP_IRQ_STATUS) = 1;
			stale_csid = true;
		} else {
			ignore_reset = i;
		}
		assert(!path(true) && !armed && csid_resets == i && !ife_resets);
		ignore_reset = 0;
		stale_csid = false;
		assert(kona_paths_down());
		restored();
	}
	for (unsigned i = 0; i < 2; i++) {
		setup();
		assert(kona_clocks_up() && kona_csid_reset() && kona_csid_config(-1, 4, 0x3210, K_TPG_VC, 640, 480, false));
		if (i) {
			ignore_reset = 1;
		} else {
			stale_ife = true;
			REG(ife + K_IFE_IRQ_STATUS0) = K_IFE_RESET_DONE;
		}
		assert(!kona_ife_config(DEST, 800, 0) && ife_resets == i && !armed);
		stale_ife = false;
		ignore_reset = 0;
		assert(kona_paths_down());
		restored();
	}
	/* The other blocks must still be drained; isolated failures stay
	 * owned on return so that no parent clock can be cut or DMA unmapped. */
	const vm_offset_t stuck[] = { csid + K_CSID_TPG_CTRL, csid + K_CSID_RDI0_CFG0,
	    csid + K_CSID_CSI2_RX_CFG0, csid + K_CSID_RDI0_IRQ_MASK, ife + K_WM0_CFG, ife + K_BUS_IRQ_MASK0 };
	for (unsigned i = 0; i < 8; i++) {
		setup();
		assert(kona_clocks_up() && path(true));
		if (i < 6) jam = stuck[i];
		if (i == 6) ignore_reset = 2;
		if (i == 7) {
			REG(ife + K_IFE_IRQ_STATUS0) = K_IFE_RESET_DONE;
			stale_ife = true;
		}
		assert(!kona_paths_down() && !kona_clocks_down() && kona_clk.saved && ife_resets == 2);
		assert(tpg_running == (i == 0) && csid_running == (i >= 1 && i < 4) && ife_running == (i >= 4));
		assert(!kona_tpg_start() && !kona_ife_config(DEST, 5008, 0));
		jam = ignore_reset = 0;
		stale_ife = false;
		assert(kona_paths_down() && kona_idle());
		restored();
	}
}

/* The other three sensors' receivers: their PHY's root and branches in the
 * places of the main one's, no other PHY's touched, and the lanes they have. */
static void
check_receivers(void)
{
	static const struct { unsigned phy, lanes, assign, root, clock, timer; } wired[] = {
		{ 4, 4, 0x3210, 0x6080, 0x609c, 0x6098 }, { 2, 4, 0x3210, 0x6040, 0x605c, 0x6058 }, { 0, 2, 0x10, 0x6000, 0x601c, 0x6018 },
		{ 1, 4, 0x3210, 0x6020, 0x603c, 0x6038 },
	};
	setup();
	for (unsigned phy = 0; phy < 8; phy++) {
		for (unsigned lanes = 0; lanes < 6; lanes++) {
			bool known = (lanes == 4 && (phy == 1 || phy == 2 || phy == 4)) || (lanes == 2 && phy == 0);
			assert(kona_receiver(phy, lanes) == known);
		}
	}
	assert(!writes);
	for (unsigned i = 0; i < 4; i++) {
		rcg[3] = (uint16_t)wired[i].root;
		cb[5] = camcc + wired[i].clock;
		cb[6] = camcc + wired[i].timer;
		setup();
		assert(kona_receiver(wired[i].phy, wired[i].lanes));
		assert(kona_clocks_up() && !kona_receiver(1, 4) && kona_phy == wired[i].phy);
		for (unsigned o = 0x6000; o < 0x60c0; o += 4) {
			bool ours = o == wired[i].root || o == wired[i].root + 4 || o == wired[i].clock || o == wired[i].timer;
			bool moved = REG(camcc + o) != initial[o / 4];
			/* (the root's command is back at rest: its update is over) */
			assert(moved == (ours && o != wired[i].root));
		}
		assert(kona_csid_reset());
		unsigned n = writes;
		for (unsigned j = 0; j < 4; j++) {
			if (j != i) assert(!kona_csid_config((int)wired[j].phy, wired[j].lanes, wired[j].assign, 0, 2592, 1944, false));
		}
		assert(!kona_csid_config((int)wired[i].phy, 6 - wired[i].lanes, wired[i].assign, 0, 2592, 1944, false));
		assert(!kona_csid_config((int)wired[i].phy, wired[i].lanes, wired[i].lanes == 4 ? 0x10 : 0x3210, 0, 2592, 1944, false));
		assert(!kona_csid_config((int)wired[i].phy, wired[i].lanes, wired[i].assign, K_TPG_VC, 2592, 1944, false));
		assert(writes == n);
		assert(kona_csid_config((int)wired[i].phy, wired[i].lanes, wired[i].assign, 0, 2592, 1944, false));
		assert(rd(csid + K_CSID_CSI2_RX_CFG0) == ((wired[i].lanes - 1) | wired[i].assign << 4 | wired[i].phy << 20));
		assert(kona_ife_config(DEST, 3248, 0) && rd(ife + K_WM0_IMAGE_CFG_2) == 3248);
		assert(kona_paths_down());
		restored();
	}
}

int
main(void)
{
	check_clocks();
	check_inherited();
	check_frame();
	check_faults();
	check_receivers();
	printf("alioth_camera_isp_test: %u scenarios, 0 failed\n", scenarios);
	return 0;
}
