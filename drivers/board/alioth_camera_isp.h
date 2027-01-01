/*
 * Titan 480 lite, RDI0 / WM0. Adapted from the K40 16.5 port's
 * hakios.camera.c and umi_camera_dma.c. The SM7325 has different
 * reset, IRQ, update, clock and address registers.
 */
#ifndef HAKIOS_ALIOTH_CAMERA_ISP_H
#define HAKIOS_ALIOTH_CAMERA_ISP_H

/* CSID gen2, the lite one (camss-csid-gen2.c; Android's cam_ife_csid_lite480.h for the counters) */
#define K_CSID_HW_VERSION         0x000
#define K_CSID_RST_STROBES        0x010
#define K_CSID_CSI2_RX_IRQ_STATUS 0x020
#define K_CSID_CSI2_RX_IRQ_MASK   0x024
#define K_CSID_CSI2_RX_IRQ_CLEAR  0x028
#define K_CSID_RDI0_IRQ_STATUS    0x030
#define K_CSID_RDI0_IRQ_MASK      0x034
#define K_CSID_RDI0_IRQ_CLEAR     0x038
#define K_CSID_TOP_IRQ_STATUS     0x070
#define K_CSID_TOP_IRQ_MASK       0x074
#define K_CSID_TOP_IRQ_CLEAR      0x078
#define K_CSID_IRQ_CMD            0x080
#define K_CSID_CSI2_RX_CFG0       0x100           /* [1:0] lanes - 1, [19:4] the lanes' assignment, [22:20] the PHY, [24] C-PHY */
#define K_CSID_CSI2_RX_CFG1       0x104
#define K_CSID_CSI2_RX_LONG_PKT   0x128           /* the last long packet's header (captured) */
#define K_CSID_CSI2_RX_PKTS       0x160
#define K_CSID_CSI2_RX_ECC        0x164
#define K_CSID_CSI2_RX_CRC        0x168
#define K_CSID_RDI0_CFG0          0x200
#define K_CSID_RDI0_CFG1          0x204
#define K_CSID_RDI0_CTRL          0x208
#define K_CSID_RDI0_FRM_DROP_PATTERN 0x20c
#define K_CSID_RDI0_FRM_DROP_PERIOD  0x210
#define K_CSID_RDI0_IRQ_SUB_PATTERN  0x214
#define K_CSID_RDI0_IRQ_SUB_PERIOD   0x218
#define K_CSID_RDI0_PIX_DROP_PATTERN 0x224
#define K_CSID_RDI0_PIX_DROP_PERIOD  0x228
#define K_CSID_RDI0_LINE_DROP_PATTERN 0x22c
#define K_CSID_RDI0_LINE_DROP_PERIOD  0x230
#define K_CSID_RDI0_STATUS        0x250
#define K_CSID_RDI0_FORMAT        0x278           /* the frame as measured: [29:16] lines, [15:0] the line's pixels */
#define K_CSID_RDI0_BYTES_PING    0x2e0
#define K_CSID_RDI0_BYTES_PONG    0x2e4
#define K_CSID_TPG_CTRL           0x600
#define K_CSID_TPG_VC_CFG0        0x604
#define K_CSID_TPG_VC_CFG1        0x608
#define K_CSID_TPG_LFSR_SEED      0x60c
#define K_CSID_TPG_DT0_CFG0       0x610
#define K_CSID_TPG_DT0_CFG1       0x614
#define K_CSID_TPG_DT0_CFG2       0x618
#define K_CSID_TPG_COLOR_BARS_CFG 0x640
#define K_CSID_TPG_COMMON_GEN_CFG 0x648
#define K_RDI_IRQ_OVERFLOW        (1u << 2)       /* (Android's CSID_PATH_*: the path's FIFO) */
#define K_RDI_IRQ_EOF             (1u << 9)
#define K_RDI_IRQ_SOF             (1u << 12)
#define K_RDI_IRQ_PIX_COUNT       (1u << 13)
#define K_RDI_IRQ_LINE_COUNT      (1u << 14)
#define K_TPG_VC                  0xa
#define K_RAW10_DT                0x2b
/*
 * A line's bytes as the write master lays them out: RAW10 (four pixels in five bytes), the line rounded
 * up to 16 bytes, the bus's width -- a 4000-pixel line takes 5008, not 5000. (Taken for 5000, the IMX582's
 * own colour bars came out slanted, and the frame ran 24 KB past its place.)
 */
#define K_RAW10_STRIDE(width)     (((width) * 10 / 8 + 15) & ~15u)

/* VFE lite 480 and its bus, version 3 (camss-vfe-480.c, the lite one's offsets; RDI 0's write master is 0) */
#define K_IFE_HW_VERSION          0x0000
#define K_IFE_GLOBAL_RESET        0x000c          /* 2: the hardware and the registers */
#define K_IFE_REG_UPDATE          0x0020          /* [n] RDI n */
#define K_IFE_IRQ_CMD             0x0024          /* [0] the clears take effect */
#define K_IFE_IRQ_MASK0           0x0028          /* [17] the reset done, [4] the bus's */
#define K_IFE_IRQ_MASK1           0x002c
#define K_IFE_IRQ_CLEAR0          0x0034
#define K_IFE_IRQ_CLEAR1          0x0038
#define K_IFE_IRQ_STATUS0         0x0040
#define K_IFE_IRQ_STATUS1         0x0044
#define K_IFE_RESET_DONE          (1u << 17)
#define K_BUS_HW_VERSION          0x1a00
#define K_BUS_CGC_OVERRIDE        0x1a08
#define K_BUS_IRQ_MASK0           0x1a18          /* [n] RDI n's register update taken, [4 + n] its frame written */
#define K_BUS_IRQ_MASK1           0x1a1c
#define K_BUS_IRQ_CLEAR0          0x1a20
#define K_BUS_IRQ_CLEAR1          0x1a24
#define K_BUS_IRQ_STATUS0         0x1a28
#define K_BUS_IRQ_STATUS1         0x1a2c
#define K_BUS_IRQ_GLOBAL_CLEAR    0x1a30
#define K_BUS_ADDR_SYNC           0x1a34          /* (umi_camera_dma.c writes 0) */
#define K_BUS_VIOLATION0          0x1a68          /* (umi_camera_dma.c reads these after its frame) */
#define K_BUS_VIOLATION1          0x1a70
#define K_BUS_TEST_CTRL           0x1adc
#define K_WM0_CFG                 0x1c00          /* [0] on, [16] 1 MIPI RAW */
#define K_WM0_IMAGE_ADDR          0x1c04
#define K_WM0_FRAME_INC           0x1c08
#define K_WM0_IMAGE_CFG_0         0x1c0c          /* 0xffff: the frame as it comes */
#define K_WM0_IMAGE_CFG_1         0x1c10
#define K_WM0_IMAGE_CFG_2         0x1c14          /* the stride */
#define K_WM0_PACKER              0x1c18
#define K_WM0_IRQ_SUB_PERIOD      0x1c30
#define K_WM0_IRQ_SUB_PATTERN     0x1c34
#define K_WM0_FRAMEDROP_PERIOD    0x1c38
#define K_WM0_FRAMEDROP_PATTERN   0x1c3c
#define K_WM0_BURST_LIMIT         0x1c64
#define K_BUS_RUP0                1u              /* RDI 0's register update taken: the address given is the frame's now */
#define K_BUS_DONE0               (1u << 4)       /* RDI 0's (comp group 0's) frame written */

/* Record ownership before the first write, even if readback fails. */
static struct {
	uint32_t mode, pll[9], cfg[6], cb[12];
	unsigned rcgs, branches;
	bool saved, ready;
} kona_clk;

static const uint16_t kona_pll[] = { PLL_L_VAL, PLL_CAL_L_VAL, PLL_ALPHA_VAL, PLL_CONFIG_CTL, PLL_CONFIG_CTL_U,
	PLL_CONFIG_CTL_U1, PLL_USER_CTL, PLL_USER_CTL_U, PLL_USER_CTL_U1 };
static const struct { uint16_t cmd, value; } kona_rcgs[] = {
	{ 0x7058, 0x20e }, { 0xc0f8, 0x301 }, { 0xa068, 0x301 },
	{ 0x6020, 0x203 }, { 0xc01c, 0x301 }, { 0xc000, 0x301 }
};
/* CPAS, AHB, IFE-lite0, CSID, CPHY, PHY1, timer1, DCD, AXI, HF and SF. */
static const uint16_t kona_branches[] = {
	0xc0f4, 0xc040, 0xc018, 0xc034, 0xc03c, 0x603c, 0x6038, 0xc11c, 0xc114, 0xc044, 0xb02c, 0xb030
};

/* The CSI PHY the sensor is wired to and its data lanes. The tables above have the
 * main module's, PHY1. PHYn's timer root and two branches are at 0x20 n from PHY0's
 * (camcc-sm8250.c), as 16.5's clocks_up() has them. */
static unsigned kona_phy = 1, kona_lanes = 4;

static inline uint32_t
kona_root_at(unsigned i)
{
	return i == 3 ? 0x6000 + 0x20 * kona_phy : kona_rcgs[i].cmd;
}

static inline uint32_t
kona_branch_at(unsigned i)
{
	return i == 5 ? 0x601c + 0x20 * kona_phy : i == 6 ? 0x6018 + 0x20 * kona_phy : kona_branches[i];
}

static inline uint32_t
kona_lane_order(void)
{
	return kona_lanes == 4 ? 0x3210 : 0x10;
}

/* Another module's receiver, while nothing of this one's runs. Only the four pairs the phone is wired with. */
static bool
kona_receiver(unsigned phy, unsigned lanes)
{
	static const uint8_t wired[][2] = { { 1, 4 }, { 4, 4 }, { 2, 4 }, { 0, 2 } };
	if (kona_clk.saved || csid_running || ife_running || tpg_running) return false;
	for (unsigned i = 0; i < 4; i++) {
		if (wired[i][0] != phy || wired[i][1] != lanes) continue;
		kona_phy = phy;
		kona_lanes = lanes;
		return true;
	}
	return false;
}

static bool
kona_idle(void)
{
	uint32_t core = rd(ife + K_IFE_HW_VERSION), bus = rd(ife + K_BUS_HW_VERSION), rx = rd(csid + K_CSID_HW_VERSION);
	say("camera: lite0 IFE=%#x BUS=%#x CSID=%#x\n", core, bus, rx);
	if (core != 0x10000001 || bus != 0x20000000 || rx != 0x20000001 ||
	    (rd(ife + K_IFE_IRQ_MASK0) & ~K_IFE_RESET_DONE) || rd(ife + K_IFE_IRQ_MASK1) ||
	    rd(ife + K_BUS_IRQ_MASK0) || rd(ife + K_BUS_IRQ_MASK1) ||
	    rd(csid + K_CSID_CSI2_RX_IRQ_MASK) || rd(csid + K_CSID_TOP_IRQ_MASK) || (rd(csid + K_CSID_TPG_CTRL) & 1)) return false;
	for (unsigned i = 0; i < 4; i++) {
		if ((rd(ife + K_WM0_CFG + 0x100*i) & 1) || (rd(csid + K_CSID_RDI0_CFG0 + 0x100*i) & (1u << 31)) ||
		    rd(csid + K_CSID_RDI0_IRQ_MASK + 0x10*i)) return false;
	}
	return true;
}

static bool
kona_pll0_up(void)
{
	static const struct {
		uint32_t offset, value;
	} config[] = {                  /* camcc-sm8250.c: cam_cc_pll0_config (1200 MHz); CAL_L as clk-alpha-pll.c's Lucid default */
		{ PLL_L_VAL, 0x3e }, { PLL_CAL_L_VAL, 0x44 }, { PLL_ALPHA_VAL, 0x8000 }, { PLL_CONFIG_CTL, 0x20485699 },
		{ PLL_CONFIG_CTL_U, 0x00002261 }, { PLL_CONFIG_CTL_U1, 0x329a699c }, { PLL_USER_CTL, 0x00003100 },
		{ PLL_USER_CTL_U, 0x00000805 }, { PLL_USER_CTL_U1, 0x00000000 },
	};

	if (rd(camcc + PLL_MODE) != kona_clk.mode || rd(camcc + PLL_OPMODE)) {
		give_up("camcc's PLL0 is running already (somebody else's)");
		return false;
	}
	kona_clk.saved = true;
	for (unsigned i = 0; i < sizeof(config) / sizeof(config[0]); i++) {
		if (!camcc_any(config[i].offset, config[i].value, ~0u)) {
			return false;
		}
	}
	/* clk_lucid_pll_configure(): update bypass, outputs off, standby, out of reset */
	if (!camcc_any(PLL_MODE, rd(camcc + PLL_MODE) | 1u << 23, 1u << 23) || !camcc_any(PLL_MODE, rd(camcc + PLL_MODE) & ~1u, 1) ||
	    !camcc_any(PLL_OPMODE, 0, 1) || !camcc_any(PLL_MODE, rd(camcc + PLL_MODE) | 1u << 2, 1u << 2)) {
		return false;
	}
	/* alpha_pll_lucid_enable(): run, locked, the outputs on */
	if (!camcc_any(PLL_OPMODE, 1, 1)) {
		return false;
	}
	if (!wait_bits(PLL_MODE, 1u << 31, 1u << 31, 1000)) {
		say("camera: camcc's PLL0 does not lock (mode %#x)\n", rd(camcc + PLL_MODE));
		give_up("a PLL that does not lock");
		return false;
	}
	if (!camcc_any(PLL_USER_CTL, rd(camcc + PLL_USER_CTL) | 7, 7) || !camcc_any(PLL_MODE, rd(camcc + PLL_MODE) | 1, 1)) {
		return false;
	}
	say("camera: camcc's PLL0 locked at 1200 MHz (mode %#x, user_ctl %#x)\n", rd(camcc + PLL_MODE), rd(camcc + PLL_USER_CTL));
	return true;
}

static bool
kona_rcg(unsigned i, uint32_t value)
{
	uint32_t cmd = kona_root_at(i);
	/* In particular, don't replace an RCG configuration while a
	 * timed-out update still owns it on the way back. */
	if (!wait_bits(cmd, 1, 0, 500) || !camcc_any(cmd + 4, value, 0x371f)) return false;
	wr(camcc + cmd, rd(camcc + cmd) | 1);
	return wait_bits(cmd, 1, 0, 500) && rd(camcc + cmd + 4) == value;
}

static bool
kona_clocks_up(void)
{
	if (kona_clk.saved || csid_running || ife_running || tpg_running) return false;
	kona_clk.mode = rd(camcc + PLL_MODE);
	if ((kona_clk.mode & ((1u << 31) | (1u << 20) | 1)) || rd(camcc + PLL_OPMODE)) return false;
	for (unsigned i = 0; i < 12; i++) {
		kona_clk.cb[i] = rd((i < 10 ? camcc : gcc) + kona_branch_at(i));
		if (kona_clk.cb[i] & 1) return false;
	}
	for (unsigned i = 0; i < 6; i++) {
		if (rd(camcc + kona_root_at(i)) & 1) return false;
		kona_clk.cfg[i] = rd(camcc + kona_root_at(i) + 4);
	}
	for (unsigned i = 0; i < 9; i++) kona_clk.pll[i] = rd(camcc + kona_pll[i]);
	if (!kona_pll0_up()) return false;
	for (unsigned i = 0; i < 6; i++) {
		kona_clk.rcgs = i + 1;
		if (!kona_rcg(i, (kona_clk.cfg[i] & ~0x371fu) | kona_rcgs[i].value)) return false;
	}
	for (unsigned i = 0; i < 12; i++) {
		vm_offset_t base = i < 10 ? camcc : gcc;
		uint32_t off = kona_branch_at(i);
		kona_clk.branches = i + 1;
		wr(base + off, kona_clk.cb[i] | 1);
		if (!wait_reg(base, off, 0x80000001, 1, 500)) return false;
		/* No inherited writer may gain access to AXI. */
		if (i == 4 && !kona_idle()) return false;
	}
	kona_clk.ready = true;
	return true;
}

/* Keep the ownership record on any failed release. The caller must
 * retain the parent supplies, domain and mappings in that case. */
static bool
kona_clocks_down(void)
{
	if (csid_running || ife_running || tpg_running) return false;
	if (!kona_clk.saved) return true;
	kona_clk.ready = false;
	while (kona_clk.branches) {
		unsigned i = kona_clk.branches - 1;
		vm_offset_t base = i < 10 ? camcc : gcc;
		wr(base + kona_branch_at(i), kona_clk.cb[i]);
		if (!wait_reg(base, kona_branch_at(i), 0x80000001, kona_clk.cb[i] & 0x80000001, 500)) return false;
		kona_clk.branches--;
	}
	while (kona_clk.rcgs) {
		unsigned i = kona_clk.rcgs - 1;
		if (!kona_rcg(i, kona_clk.cfg[i])) return false;
		kona_clk.rcgs--;
	}
	/* Lucid disable, then verify that the PLL really left RUN and
	 * unlocked before restoring even one multiplier or divider. */
	if (!camcc_any(PLL_MODE, rd(camcc + PLL_MODE) & ~1u, 1) ||
	    !camcc_any(PLL_USER_CTL, rd(camcc + PLL_USER_CTL) & ~7u, 7) ||
	    !camcc_any(PLL_OPMODE, 0, ~0u) ||
	    !camcc_any(PLL_MODE, rd(camcc + PLL_MODE) & ~4u, 5) ||
	    !wait_bits(PLL_MODE, (1u << 31) | (1u << 20) | 5, 0, 1000)) return false;
	for (unsigned i = 9; i; i--) {
		if (!camcc_any(kona_pll[i-1], kona_clk.pll[i-1], ~0u)) return false;
	}
	if (!camcc_any(PLL_MODE, kona_clk.mode, (1u << 31) | (1u << 23) | (1u << 20) | 5) ||
	    rd(camcc + PLL_OPMODE)) return false;
	kona_clk.saved = false;
	return true;
}

static uint32_t kona_mask;
static struct {
	bool reset, configured, pattern, writer;
	uint32_t stride, lines;
} kona_frame;

static bool
kona_csid_reset(void)
{
	if (!kona_clk.ready || csid_running || ife_running || tpg_running || !kona_idle()) return false;
	kona_frame.reset = kona_frame.configured = kona_frame.pattern = kona_frame.writer = false;
	csid_running = true;
	blk_put(csid, "CSID", K_CSID_CSI2_RX_IRQ_MASK, 0, false);
	blk_put(csid, "CSID", K_CSID_RDI0_IRQ_MASK, 0, false);
	blk_put(csid, "CSID", K_CSID_TOP_IRQ_CLEAR, 1, false);
	blk_put(csid, "CSID", K_CSID_CSI2_RX_IRQ_CLEAR, 0x0fffffff, false);
	for (unsigned r = 0; r < 4; r++) {
		blk_put(csid, "CSID", K_CSID_RDI0_IRQ_CLEAR + 0x10 * r, 0x7fff, false);
	}
	blk_put(csid, "CSID", K_CSID_IRQ_CMD, 1, false);
	blk_put(csid, "CSID", K_CSID_CSI2_RX_CFG1, 0x80, false);
	for (unsigned r = 0; r < 4; r++) {
		blk_put(csid, "CSID", K_CSID_RDI0_CFG0 + 0x100 * r, 2, false);
	}
	for (unsigned hw = 0; hw < 2; hw++) {
		blk_put(csid, "CSID", K_CSID_TOP_IRQ_CLEAR, 1, false);
		blk_put(csid, "CSID", K_CSID_IRQ_CMD, 1, false);
		if (!wait_reg(csid, K_CSID_TOP_IRQ_STATUS, 1, 0, 1000)) {
			say("camera: the CSID's top status does not clear (%#x)\n", rd(csid + K_CSID_TOP_IRQ_STATUS));
			return false;
		}
		if (hw == 0) {
			blk_put(csid, "CSID", K_CSID_TOP_IRQ_MASK, 1, false);
			blk_put(csid, "CSID", K_CSID_IRQ_CMD, 1, false);
		}
		blk_put(csid, "CSID", K_CSID_RST_STROBES, hw == 0 ? 0x1e : 0x1, false);
		if (hw == 1) {
			blk_put(csid, "CSID", K_CSID_TOP_IRQ_MASK, 1, false);
			blk_put(csid, "CSID", K_CSID_IRQ_CMD, 1, false);
		}
		if (!wait_reg(csid, K_CSID_TOP_IRQ_STATUS, 1, 1, 100000)) {
			say("camera: the CSID's %s reset does not finish (top irq %#x)\n", hw == 0 ? "hardware" : "registers'",
			    rd(csid + K_CSID_TOP_IRQ_STATUS));
			give_up("a CSID that does not reset");
			return false;
		}
		blk_put(csid, "CSID", K_CSID_TOP_IRQ_CLEAR, 1, false);
		blk_put(csid, "CSID", K_CSID_IRQ_CMD, 1, false);
	}
	if (!blk_put(csid, "CSID", K_CSID_TOP_IRQ_MASK, 0, true)) return false;
	kona_frame.reset = true;
	say("camera: CSID-lite 0 reset (version %#x)\n", rd(csid + K_CSID_HW_VERSION));
	return true;
}

static bool
kona_csid_config(int phy, unsigned lanes, uint32_t lane_cfg, uint32_t vc, uint32_t width, uint32_t height, bool cphy)
{
	/* The board and RWCTAB02 validation only authorize these two inputs: the
	 * pattern made inside, and the sensor whose PHY has its clocks. */
	if (!csid_running || !kona_frame.reset || ife_running || tpg_running ||
	    !((phy == -1 && vc == K_TPG_VC && lanes == 4 && lane_cfg == 0x3210) ||
	    (phy == (int)kona_phy && vc == 0 && lanes == kona_lanes && lane_cfg == kona_lane_order())) ||
	    cphy || !width || width > 8192 || (width & 3) ||
	    !height || height > 8192 || (height & 1)) return false;
	kona_frame.reset = false;
	uint32_t cfg0 = vc << 22 | K_RAW10_DT << 16 | 0xfu << 12 | 1u << 2 | 3u;

	if (!blk_put(csid, "CSID", K_CSID_CSI2_RX_CFG0, (lanes - 1) | lane_cfg << 4 | (uint32_t)cphy << 24 |
	    (uint32_t)(phy < 0 ? 0 : (uint32_t)phy & 7) << 20, true) ||
	    !blk_put(csid, "CSID", K_CSID_CSI2_RX_CFG1, 1u << 6 | 1u, true)) {
		return false;
	}
	if (phy < 0) {
		/* one data type, frames without end, blanking 0x3ff lines and 0x740 pixels, RAW10, colour bars (umi_camera_dma.c's) */
		if (!blk_put(csid, "CSID", K_CSID_TPG_VC_CFG0, 1u << 10 | vc, true) ||
		    !blk_put(csid, "CSID", K_CSID_TPG_VC_CFG1, 0x3ffu << 12 | 0x740, true) ||
		    !blk_put(csid, "CSID", K_CSID_TPG_LFSR_SEED, 0x12345678, true) ||
		    !blk_put(csid, "CSID", K_CSID_TPG_DT0_CFG0, width << 16 | height, true) ||
		    !blk_put(csid, "CSID", K_CSID_TPG_DT0_CFG1, K_RAW10_DT, true) ||
		    !blk_put(csid, "CSID", K_CSID_TPG_DT0_CFG2, (3u - 1) << 16 | 0x8, true) ||
		    !blk_put(csid, "CSID", K_CSID_TPG_COLOR_BARS_CFG, 1u << 5, true) ||
		    !blk_put(csid, "CSID", K_CSID_TPG_COMMON_GEN_CFG, 0, true)) {
			return false;
		}
	}
	if (!blk_put(csid, "CSID", K_CSID_RDI0_CFG0, cfg0, true) || !blk_put(csid, "CSID", K_CSID_RDI0_CFG1, 2, true) ||
	    !blk_put(csid, "CSID", K_CSID_RDI0_FRM_DROP_PERIOD, 1, true) || !blk_put(csid, "CSID", K_CSID_RDI0_FRM_DROP_PATTERN, 0, true) ||
	    !blk_put(csid, "CSID", K_CSID_RDI0_IRQ_SUB_PERIOD, 1, true) || !blk_put(csid, "CSID", K_CSID_RDI0_IRQ_SUB_PATTERN, 0, true) ||
	    !blk_put(csid, "CSID", K_CSID_RDI0_PIX_DROP_PATTERN, 0, true) || !blk_put(csid, "CSID", K_CSID_RDI0_PIX_DROP_PERIOD, 1, true) ||
	    !blk_put(csid, "CSID", K_CSID_RDI0_LINE_DROP_PATTERN, 0, true) ||
	    !blk_put(csid, "CSID", K_CSID_RDI0_LINE_DROP_PERIOD, 1, true) || !blk_put(csid, "CSID", K_CSID_RDI0_CTRL, 0, true) ||
	    !blk_put(csid, "CSID", K_CSID_RDI0_CFG0, cfg0 | 1u << 31, true)) {
		return false;
	}
	/* (every RX event and error latched for a look, and the path's start and end of frame, overflow and count errors) */
	blk_put(csid, "CSID", K_CSID_CSI2_RX_IRQ_MASK, 0x0fffffff, false);
	blk_put(csid, "CSID", K_CSID_RDI0_IRQ_MASK, K_RDI_IRQ_OVERFLOW | K_RDI_IRQ_EOF | K_RDI_IRQ_SOF | K_RDI_IRQ_PIX_COUNT | K_RDI_IRQ_LINE_COUNT,
	    false);
	/* resume at the frame's boundary */
	if (!blk_put(csid, "CSID", K_CSID_RDI0_CTRL, 1, true)) return false;
	kona_frame.pattern = phy < 0;
	kona_frame.stride = K_RAW10_STRIDE(width);
	kona_frame.lines = height;
	kona_frame.configured = true;
	return true;
}

static bool
kona_tpg_start(void)
{
	if (!csid_running || !ife_running || !kona_frame.writer || !kona_frame.pattern || tpg_running) return false;
	tpg_running = true;
	/* the test pattern on, its frame start and end packets, four lanes' worth (umi_camera_dma.c's) */
	if (!blk_put(csid, "CSID", K_CSID_TPG_CTRL, 4u << 20 | 0x80u << 8 | 3u << 4 | 7u, true)) {
		return false;
	}
	return true;
}

static bool
kona_ife_config(uint64_t address, uint32_t stride, uint32_t frame_inc)
{
	/* One IOVA programmed per frame. No implicit advance past the
	 * buffer selected by the DMA owner, including at 4 GiB. */
	if (!csid_running || !kona_frame.configured || ife_running || tpg_running ||
	    !address || address > 0xffffffffu || (address & 15) || stride != kona_frame.stride ||
	    frame_inc || address + (uint64_t)stride * kona_frame.lines > (1ull << 32)) return false;
	kona_mask = rd(ife + K_IFE_IRQ_MASK0);
	ife_running = true;
	blk_put(ife, "IFE", K_IFE_IRQ_CLEAR0, K_IFE_RESET_DONE, false);
	blk_put(ife, "IFE", K_IFE_IRQ_CMD, 1, false);
	if (!wait_reg(ife, K_IFE_IRQ_STATUS0, K_IFE_RESET_DONE, 0, 1000)) return false;
	blk_put(ife, "IFE", K_IFE_IRQ_MASK0, K_IFE_RESET_DONE, false);
	blk_put(ife, "IFE", K_IFE_GLOBAL_RESET, 2, false);
	if (!wait_reg(ife, K_IFE_IRQ_STATUS0, K_IFE_RESET_DONE, K_IFE_RESET_DONE, 100000)) {
		say("camera: the IFE does not reset (irq %#x)\n", rd(ife + K_IFE_IRQ_STATUS0));
		give_up("an IFE that does not reset");
		return false;
	}
	blk_put(ife, "IFE", K_IFE_IRQ_CLEAR0, 0xffffffff, false);
	blk_put(ife, "IFE", K_IFE_IRQ_CLEAR1, 0xffffffff, false);
	blk_put(ife, "IFE", K_IFE_IRQ_CMD, 1, false);
	say("camera: IFE-lite 0 reset (version %#x, bus %#x)\n", rd(ife + K_IFE_HW_VERSION), rd(ife + K_BUS_HW_VERSION));
	blk_put(ife, "IFE", K_BUS_CGC_OVERRIDE, 0x3ffffff, false);
	blk_put(ife, "IFE", K_BUS_ADDR_SYNC, 0, false);
	blk_put(ife, "IFE", K_BUS_TEST_CTRL, 0, false);
	blk_put(ife, "IFE", K_WM0_BURST_LIMIT, 0xf, false);
	blk_put(ife, "IFE", K_WM0_IMAGE_CFG_0, 0xffff, false);
	blk_put(ife, "IFE", K_WM0_IMAGE_CFG_1, 0, false);
	blk_put(ife, "IFE", K_WM0_IMAGE_CFG_2, stride, false);
	blk_put(ife, "IFE", K_WM0_PACKER, 0, false);
	blk_put(ife, "IFE", K_WM0_FRAME_INC, frame_inc, false);
	blk_put(ife, "IFE", K_WM0_FRAMEDROP_PERIOD, 0, false);
	blk_put(ife, "IFE", K_WM0_FRAMEDROP_PATTERN, 1, false);
	blk_put(ife, "IFE", K_WM0_IRQ_SUB_PERIOD, 0, false);
	blk_put(ife, "IFE", K_WM0_IRQ_SUB_PATTERN, 1, false);
	blk_put(ife, "IFE", K_BUS_IRQ_CLEAR0, K_BUS_RUP0 | K_BUS_DONE0, false);
	blk_put(ife, "IFE", K_BUS_IRQ_GLOBAL_CLEAR, 1, false);
	blk_put(ife, "IFE", K_BUS_IRQ_MASK0, K_BUS_RUP0 | K_BUS_DONE0, false);
	blk_put(ife, "IFE", K_WM0_IMAGE_ADDR, (uint32_t)address, false);

	/* Refuse to arm the master if any part of the destination, pack
	 * mode or single-frame geometry failed to latch. */
	if (rd(ife + K_BUS_ADDR_SYNC) || rd(ife + K_BUS_TEST_CTRL) ||
	    rd(ife + K_WM0_IMAGE_ADDR) != (uint32_t)address ||
	    rd(ife + K_WM0_IMAGE_CFG_0) != 0xffff || rd(ife + K_WM0_IMAGE_CFG_1) ||
	    rd(ife + K_WM0_IMAGE_CFG_2) != stride || rd(ife + K_WM0_PACKER) ||
	    rd(ife + K_WM0_FRAME_INC) != frame_inc || (rd(ife + K_WM0_CFG) & 1)) {
		say("camera: IFE-lite 0 write master geometry mismatch, not armed\n");
		return false;
	}
	if (!blk_put(ife, "IFE", K_WM0_CFG, 1u | 1u << 16, true) ||
	    !blk_put(ife, "IFE", K_IFE_REG_UPDATE, 1, false)) return false;
	kona_frame.writer = true;
	return true;
}

static bool
kona_paths_down(void)
{
	/* An unacknowledged stop stays owned. Do not unmap or shut
	 * down parent clocks while any source or DMA is still live. */
	kona_frame.reset = kona_frame.configured = kona_frame.writer = false;
	if (tpg_running) {
		wr(csid + K_CSID_TPG_CTRL, 0);
		tpg_running = !wait_reg(csid, K_CSID_TPG_CTRL, 1, 0, 1000);
	}
	if (csid_running) {
		wr(csid + K_CSID_TOP_IRQ_MASK, 0);
		wr(csid + K_CSID_RDI0_IRQ_MASK, 0);
		wr(csid + K_CSID_CSI2_RX_IRQ_MASK, 0);
		wr(csid + K_CSID_RDI0_CTRL, 2);
		wr(csid + K_CSID_RDI0_CFG0, rd(csid + K_CSID_RDI0_CFG0) & ~(1u << 31));
		wr(csid + K_CSID_CSI2_RX_CFG0, 0);
		wr(csid + K_CSID_TOP_IRQ_CLEAR, 1);
		wr(csid + K_CSID_CSI2_RX_IRQ_CLEAR, rd(csid + K_CSID_CSI2_RX_IRQ_STATUS));
		wr(csid + K_CSID_RDI0_IRQ_CLEAR, rd(csid + K_CSID_RDI0_IRQ_STATUS));
		wr(csid + K_CSID_IRQ_CMD, 1);
		csid_running = !wait_reg(csid, K_CSID_RDI0_CFG0, 1u << 31, 0, 1000) ||
		    rd(csid + K_CSID_TOP_IRQ_MASK) || rd(csid + K_CSID_RDI0_IRQ_MASK) ||
		    rd(csid + K_CSID_CSI2_RX_IRQ_MASK) || rd(csid + K_CSID_CSI2_RX_CFG0);
	}
	if (ife_running) {
		wr(ife + K_WM0_CFG, 0);
		wr(ife + K_IFE_REG_UPDATE, 1);
		spin_us(1000);
		wr(ife + K_BUS_IRQ_MASK0, 0);
		wr(ife + K_BUS_IRQ_CLEAR0, K_BUS_RUP0 | K_BUS_DONE0);
		wr(ife + K_BUS_IRQ_GLOBAL_CLEAR, 1);
		/* A shadow register reading zero alone does not drain a DMA
		 * master. Require a fresh reset acknowledgement before unmap. */
		wr(ife + K_IFE_IRQ_CLEAR0, K_IFE_RESET_DONE);
		wr(ife + K_IFE_IRQ_CMD, 1);
		bool clear = wait_reg(ife, K_IFE_IRQ_STATUS0, K_IFE_RESET_DONE, 0, 1000);
		wr(ife + K_IFE_IRQ_MASK0, K_IFE_RESET_DONE);
		wr(ife + K_IFE_GLOBAL_RESET, 2);
		bool reset = wait_reg(ife, K_IFE_IRQ_STATUS0, K_IFE_RESET_DONE, K_IFE_RESET_DONE, 100000);
		wr(ife + K_IFE_IRQ_CLEAR0, K_IFE_RESET_DONE);
		wr(ife + K_IFE_IRQ_CMD, 1);
		wr(ife + K_IFE_IRQ_MASK0, kona_mask);
		ife_running = !clear || !reset || (rd(ife + K_WM0_CFG) & 1) ||
		    rd(ife + K_BUS_IRQ_MASK0) || rd(ife + K_IFE_IRQ_MASK0) != kona_mask;
	}
	return !csid_running && !ife_running && !tpg_running;
}

#endif
