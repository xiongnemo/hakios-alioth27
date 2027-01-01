/*
 * The video unit of the SM8250 on alioth (Qualcomm's "Venus", here the IRIS2; qcom,vidc@aa00000), which encodes and decodes
 * H.264 and HEVC: powered, its firmware started and spoken to, in steps, and offered to programs: the camera makes its movies with it.
 *
 * Boot-arg venus=2 offers the video unit's encoder to programs (board/venus_service.h), the default on alioth; 1 asks for the steps below, 0 for nothing.
 * Boot-arg venus_step=N performs the steps up to N, each run one more than the run before it proved. Missing or unsupported steps do nothing.
 *
 *   1  powers   the unit: bus votes, its two power domains, its clock controller's PLL, its clocks; reads its version
 *   2  starts   its firmware: the header and the image to TrustZone, which checks them and lets the unit's processor run.
 *               That waits for a word of ours and is given none
 *   3  speaks   to it: a shared region behind the SMMU, the word given, its first message answered, its version asked
 *   4  reads    what it says it can do: the properties behind that first answer
 *   5  encodes  one made-up picture as H.264 (board/venus_encode.h), and puts the bytes into the log
 *
 * All of it is undone when the last of the steps is over, however they went, and on a panic's way back to the loader: the
 * firmware shut down by TrustZone first, then the unit emptied and its clocks, domains and votes taken back in the order the
 * vendor's driver has, then the SMMU. What was found is compared with what is left, and a difference is said. One thing
 * stays: the two supply levels all of multimedia shares, MMCX and MX, asked for as the camera and the 120 Hz panel ask for
 * them (alioth_camera_votes.h says why nobody can take that back).
 *
 * If TrustZone does not shut the firmware down, nothing below it is touched any more: a unit that may still write to memory
 * keeps its tables, its clocks and the memory it was given until the phone restarts.
 *
 * Boot-arg venus_pause=MS: how long the run waits after each line that says what it is about to do, for the loader to have it (default 2200).
 *
 * The steps run on a thread of their own beside the system's start, about 20 s with the pauses. The unit's interrupt is not
 * used: it stays masked in the unit, and the driver looks at the message ring instead.
 *
 * Numbers and order: the phone's tree (kona.dtsi, kona-vidc.dtsi), its own kernel (techpack/video: hfi_iris2.c, hfi_common.c;
 * videocc-kona.c; subsys-pil-tz.c) and Linux (v6.12 videocc-sm8250.c, gcc-sm8250.c, interconnect/qcom/sm8250.c; v6.18
 * media/platform/qcom/iris, which encodes on this SoC). Which is from where is said at each. All five steps have run on the
 * phone (2027-01-02).
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <vm/memory_types.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>
#include "board.h"
#include "cache.h"
#include "cmd_db.h"
#include "image.h"
#include "kernel.h"
#include "log.h"
#include "mdt.h"
#include "scm.h"
#include "smmu.h"
#include "time.h"
#define HAKIOS_MMIO_EXACT
#include "mmio.h"
#include "qcom_icc.h"
#define HAKIOS_CC_JOURNAL_SIZE  24
#include "qcom_pll.h"
#include "venus_hfi.h"

extern lck_mtx_t hakios_scm_lock, hakios_smmu_lock;     /* board/soc.c */
extern boolean_t pmap_valid_page(ppnum_t pn);

void hakios_venus_init(void);
void hakios_venus_stop(void);
void hakios_venus_quiesce(void);

#define VENUS_LAST_STEP         5u
#define VENUS_PAS               9u              /* kona.dtsi: qcom,pas-id of qcom,venus@aab0000 */

static uint32_t last_step, pause_ms = 2200;
static uint32_t begin_us = 1000000;             /* the firmware begins within that time: on the phone in 11 to 14 ms */
static uint32_t step;                           /* the one being performed */
static bool leaving;                            /* on a panic's way back: no lock is taken, nothing sleeps, nothing is freed */
static volatile bool ending;                    /* the run ends: the steps stop where they are */
static volatile bool steps_run;                 /* their thread, or the one of venus=2 */
static bool for_programs, service_on;           /* venus=2 (board/venus_service.h), and the unit is on for it */
static const char *why = "";                    /* what stopped a step */

HAKIOS_DEFINE_SAY(!leaving && ml_get_interrupts_enabled())

static bool
no(const char *reason)
{
	why = reason;
	return false;
}

static void
rest_us(uint32_t us)
{
	if (leaving) {
		spin_us(us);
	} else {
		sleep_us(us);
	}
}

/* Said, and time for the loader to have it, before something that could stop the phone. */
static void
announce(const char *what)
{
	say("venus: %u: about to %s\n", step, what);
	if (pause_ms != 0 && !ending && !leaving) {
		sleep_ms(pause_ms);
	}
}

/* ---- where things are ---- */

#define REGION_AT               0x25800000u     /* the first of the addresses its plain stream may use (kona-vidc.dtsi,
	                                         * non_secure_cb): on a megabyte, as the unit wants its region. What lies
	                                         * below is for protected video */
#define PROTECTED_BYTES         REGION_AT
#define PROTECTED_DATA          0x01000000u     /* secure_non_pixel_cb's, as Linux's tz_cp_config_sm8250 */
#define PROTECTED_DATA_BYTES    0x24800000u

/* The blocks and the memory of this phone, and no other's. */
static bool
venus_layout(const struct hakios_board *b)
{
	return b != NULL && (b->features & HAKIOS_HAS_VENUS) != 0 && strcmp(b->name, "alioth") == 0 && strcmp(b->soc, "sm8250") == 0 &&
	       b->video.core == 0x0aa00000 && b->video.clocks == 0x0abf0000 && b->clocks.gcc == 0x00100000 &&
	       b->venus.memory == 0x86e00000 && b->venus.memory_size == 0x00500000 && b->venus.firmware != NULL &&
	       b->smmu.apps == 0x15000000 && b->smmu.venus_stream[0] == 0x2100 && b->smmu.venus_stream[1] == 0x400 &&
	       b->rpmh.cmd_db == 0x80860000 && b->rpmh.cmd_db_size == 0x00020000 && b->rpmh.rsc == 0x18220000 &&
	       b->rpmh.tcs_offset == 0xd00;
}

static const struct cmd_db_header *cmd_db;
static vm_offset_t rsc, unit;
static struct hakios_cc gcc = { .name = "gcc" }, videocc = { .name = "videocc" };

/* ---- the supply levels all of multimedia shares ---- */

#define CMD_DB_PHYS             (hakios_board()->rpmh.cmd_db)
#define CMD_DB_SIZE             (hakios_board()->rpmh.cmd_db_size)
#define RSC_PHYS                (hakios_board()->rpmh.rsc)
#define RSC_TCS_BASE            (hakios_board()->rpmh.tcs_offset)
#define KONA_NOM_WHO            "venus"
#include "alioth_camera_votes.h"

/* ---- the buses between the unit and the memory ---- */

/*
 * The unit is on MM3, and MM2 is the way from there to the memory's network (Linux: bcm_mm3's qnm_video0, bcm_mm2's
 * qns_mem_noc_sf). Nothing else of ours is behind either, so that what is voted here may be taken back. The memory's own
 * vote is board/ddr.c's. As much as both drivers ask when they power the unit: 15 GB/s on average, no peak.
 */
#define BUS_KBPS                15000000u
static struct hakios_icc_bcm bus[2];

static bool
bus_votes(bool on)
{
	static const struct hakios_icc_demand demand[2] = {
		{ .avg_kbps = BUS_KBPS, .buswidth = 32, .channels = 1 }, { .avg_kbps = BUS_KBPS, .buswidth = 32, .channels = 2 },
	};
	static const char *const names[2] = { "MM3", "MM2" };
	struct hakios_icc_bcm *both[2] = { &bus[0], &bus[1] };
	const char *problem;

	if (!on && !bus[0].voted && !bus[1].voted) {
		return true;
	}
	for (unsigned i = 0; i < 2; i++) {
		if (on && (!hakios_icc_find(&bus[i], cmd_db, CMD_DB_SIZE, names[i], 0) || bus[i].address >> 16 != CMD_DB_BCM)) {
			bus[i].address = 0;
			return no("RPMh does not know the unit's buses");
		}
		hakios_icc_aggregate(&bus[i], &demand[i], on ? 1 : 0);
	}
	if (!leaving) {
		hakios_rpmh_lock();
	}
	problem = hakios_icc_send(rsc, RSC_TCS_BASE, both, 2);
	if (!leaving) {
		hakios_rpmh_unlock();
	}
	say("venus: %u: the buses MM3 (%#x) and MM2 (%#x) at %u and %u: %s\n", step, bus[0].address, bus[1].address, bus[0].x, bus[1].x,
	    problem != NULL ? problem : "done");
	return problem == NULL || no("the bus votes are not taken");
}

/* ---- clocks and power domains ---- */

/* GCC (Linux: gcc-sm8250.c) */
#define GCC_VIDEO_AHB           0xb004
#define GCC_VIDEO_AXI0          0xb024          /* bit 2: GCC_VIDEO_AXI0_CLK_ARES, its reset */
#define GCC_VIDEO_XO            0xb03c
/*
 * hlos1_vote_mmnoc_mmu_tbu_sf0_gdsc and _sf1_gdsc: the two parts of the SMMU the unit's streams 0x2100 and 0x2500 come
 * through (the vendor's msm-arm-smmu-kona.dtsi: mnoc_sf_0_tbu has 0x2000 to 0x23ff, mnoc_sf_1_tbu 0x2400 to 0x27ff). Votes:
 * the domain is on while anybody's stands. The panel and the camera come through two others.
 */
#define GCC_TBU_SF0             0x7d054
#define GCC_TBU_SF1             0x7d06c
/* VIDEOCC (videocc-sm8250.c) */
#define CC_PLL0                 0x42c
#define CC_ROOT                 0xb94           /* video_cc_mvs0_clk_src: 0 the crystal, 1 PLL0 */
#define CC_MVS0C_DOMAIN         0xbf8           /* the unit's control part: its processor, its registers */
#define CC_MVS0C                0xc34           /* ... its clock, and in bit 2 its reset */
#define CC_MVS0C_DIVIDER        0xc54
#define CC_MVS0_DOMAIN          0xd18           /* the codec behind it */
#define CC_MVS0                 0xd34
#define CC_MVS0_DIVIDER         0xd54
#define CC_AHB                  0xe58
#define CC_XO                   0xeec
#define CC_RESET                (1u << 2)
#define CC_DOMAIN_WAITS         (CC_GDSC_EN_REST_WAIT(2) | CC_GDSC_EN_FEW_WAIT(8) | CC_GDSC_CLK_DIS_WAIT(2))    /* gdsc.c's */
#define CC_GDSC_SW_OVERRIDE     (1u << 2)
#define PLL_PCAL_DONE           (1u << 27)      /* LUCID_PCAL_DONE in the PLL's STATUS: it has been calibrated */

static const struct hakios_pll pll0 = { .cc = &videocc, .offset = CC_PLL0, .type = HAKIOS_PLL_LUCID, .name = "pll0" };
/* video_pll0_config, the same in Linux's and the phone's kernel: 37.5 times 19.2 MHz, 720 MHz, for 240 MHz in the unit, the
 * lowest of its four rates */
static const struct hakios_pll_config pll0_720 = {
	.l = 0x25, .alpha = 0x8000, .config_ctl = 0x20485699, .config_ctl_hi = 0x00002261, .config_ctl_hi1 = 0x329a699c,
	.user_ctl_hi = 0x00000805,
};

/*
 * What of the two controllers this driver writes, as it was found and as it is left. `same': the bits that must be as they
 * were; the others say how things stand, or are commands. A vote's domain may stay on for somebody else.
 */
static struct {
	struct hakios_cc *cc;
	uint32_t at, same, found;
} held[] = {
	{ &gcc, GCC_VIDEO_AHB, 0x7ffffff7, 0 }, { &gcc, GCC_VIDEO_XO, 0x7ffffff7, 0 }, { &gcc, GCC_VIDEO_AXI0, 0x0ffffff7, 0 },
	{ &gcc, GCC_TBU_SF0, 0x7, 0 }, { &gcc, GCC_TBU_SF1, 0x7, 0 },
#define HELD_IN_GCC     5
	{ &videocc, CC_AHB, 0x0ffffff7, 0 }, { &videocc, CC_XO, 0x0ffffff7, 0 },
	{ &videocc, CC_MVS0C_DOMAIN, 0x80fff007, 0 }, { &videocc, CC_MVS0_DOMAIN, 0x80fff007, 0 },
	{ &videocc, CC_MVS0C, 0x8ffffff7, 0 }, { &videocc, CC_MVS0, 0x0ffffff7, 0 },
	{ &videocc, CC_ROOT, CC_RCG_CMD_ROOT_EN, 0 }, { &videocc, CC_ROOT + CC_RCG_CFG, CC_RCG_CFG_MASK, 0 },
	{ &videocc, CC_PLL0 + PLL_MODE, PLL_OUTCTRL | PLL_BYPASSNL | PLL_RESET_N | PLL_UPDATE_BYPASS, 0 },
	{ &videocc, CC_PLL0 + 0x04, ~0u, 0 }, { &videocc, CC_PLL0 + 0x38, 1, 0 }, { &videocc, CC_PLL0 + 0x40, ~0u, 0 },
};
#define HELD            (sizeof(held) / sizeof(held[0]))

static struct hakios_cc_journal access_on, domains_on, pll_on, branches_on;
static uint32_t root_was;
static struct {
	bool gcc, videocc;                      /* looked at: to be compared */
	bool root, tbu[2];                      /* changed: to be put back */
	bool unit;                              /* the unit's own registers may be read */
} up;

/*
 * A write of a sequence of qcom_cc.h's or qcom_pll.h's, read back: `check' is what it sets. A PLL's registers are checked
 * whole there, and some hold bits that are not ours to set: said, and the PLL's lock decides.
 */
static bool
cc_put(const struct hakios_cc *cc, uint32_t at, uint32_t value, uint32_t check, const char *name)
{
	uint32_t back;

	wr(cc->base + at, value);
	hakios_barrier();
	back = rd(cc->base + at);
	if (((back ^ value) & check) == 0) {
		return true;
	}
	say("venus: %u: %s %s (%#x) reads %#x after %#x was written\n", step, cc->name, name, at, back, value);
	return check == ~0u;
}

static bool
cc_bit(const struct hakios_cc *cc, uint32_t at, uint32_t bit, bool on, const char *name)
{
	uint32_t was = rd(cc->base + at);

	return cc_put(cc, at, on ? was | bit : was & ~bit, bit, name);
}

/* As found, or as left: how many differ, each said. */
static unsigned
held_look(unsigned from, unsigned to, bool compare)
{
	unsigned different = 0;

	for (unsigned i = from; i < to; i++) {
		const uint32_t now = rd(held[i].cc->base + held[i].at);

		if (!compare) {
			held[i].found = now;
		} else if (((now ^ held[i].found) & held[i].same) != 0) {
			say("venus: %u: %s %#x is %#x and was %#x\n", step, held[i].cc->name, held[i].at, now, held[i].found);
			different++;
		}
	}
	return different;
}

/* Nobody uses the unit, and nobody has left it on: it is looked at once its clock controller can be read. */
static bool
unit_is_free(void)
{
	held_look(HELD_IN_GCC, HELD, false);
	up.videocc = true;
	say("venus: %u: found: gcc ahb %#x xo %#x axi0 %#x, the SMMU's domains %#x %#x\n", step, held[0].found, held[1].found, held[2].found,
	    held[3].found, held[4].found);
	say("venus: %u: found: domains %#x %#x, clocks %#x %#x, root %#x %#x, pll mode %#x l %#x, dividers %#x %#x\n", step,
	    rd(videocc.base + CC_MVS0C_DOMAIN), rd(videocc.base + CC_MVS0_DOMAIN), rd(videocc.base + CC_MVS0C), rd(videocc.base + CC_MVS0),
	    rd(videocc.base + CC_ROOT), rd(videocc.base + CC_ROOT + CC_RCG_CFG), rd(videocc.base + CC_PLL0), rd(videocc.base + CC_PLL0 + 4),
	    rd(videocc.base + CC_MVS0C_DIVIDER), rd(videocc.base + CC_MVS0_DIVIDER));
	for (unsigned i = HELD_IN_GCC; i < HELD; i++) {
		if (held[i].found == ~0u) {
			return no("the clock controller does not answer");
		}
	}
	if ((rd(videocc.base + CC_MVS0C_DOMAIN) & (CC_GDSC_PWR_ON | CC_GDSC_HW_CTL | CC_GDSC_SW_COLLAPSE)) != CC_GDSC_SW_COLLAPSE ||
	    (rd(videocc.base + CC_MVS0_DOMAIN) & (CC_GDSC_PWR_ON | CC_GDSC_HW_CTL | CC_GDSC_SW_COLLAPSE)) != CC_GDSC_SW_COLLAPSE ||
	    ((rd(videocc.base + CC_MVS0C) | rd(videocc.base + CC_MVS0) | rd(gcc.base + GCC_VIDEO_AXI0)) & (CC_CBCR_ENABLE | CC_RESET)) != 0 ||
	    hakios_pll_running(&pll0) || hakios_pll_voted(&pll0)) {
		return no("somebody uses the unit, or a kernel before this one has left it on");
	}
	/* 720, 1014, 1098 and 1332 MHz are the root's rates and 240, 338, 366 and 444 the codec's: its divider is by three, and
	 * the control part's by two, as its name says (video_cc_mvs0c_div2_div_clk_src, in both drivers; the phone: 1 and 2, vn1
	 * 2027-01-02). They are read only to both drivers, and with another one the codec would run too fast */
	if ((rd(videocc.base + CC_MVS0C_DIVIDER) & 3) != 1 || (rd(videocc.base + CC_MVS0_DIVIDER) & 3) != 2) {
		return no("the unit's clock dividers are not by two and by three");
	}
	return true;
}

/*
 * The clock controller's own two clocks, VIDEO_CC_AHB_CLK and VIDEO_CC_XO_CLK. Both drivers set their bits once, for good, and
 * never look whether they hold. On this phone the first reads 0 whatever is written to it (vn1, 2027-01-02): it is not the
 * kernel's to switch, and it runs, or nothing else here would answer. So the bits are asked for, and what counts is that
 * neither clock says it stands still.
 */
static const uint32_t kept_at[2] = { CC_AHB, CC_XO };
static bool kept_asked[2];

static bool
kept_on(void)
{
	for (unsigned i = 0; i < 2; i++) {
		const uint32_t was = rd(videocc.base + kept_at[i]);

		if (!(was & CC_CBCR_ENABLE)) {
			kept_asked[i] = true;
			wr(videocc.base + kept_at[i], was | CC_CBCR_ENABLE);
			hakios_barrier();
		}
		if (!hakios_cc_wait(&videocc, kept_at[i], CC_CBCR_OFF, 0, CC_BRANCH_US)) {
			return false;
		}
		if (!(rd(videocc.base + kept_at[i]) & CC_CBCR_ENABLE)) {
			say("venus: %u: videocc %#x reads %#x after its bit was set: not ours to switch, and it runs\n", step, kept_at[i],
			    rd(videocc.base + kept_at[i]));
		}
	}
	return true;
}

static void
kept_back(void)
{
	for (unsigned i = 2; i-- > 0;) {
		if (kept_asked[i]) {
			wr(videocc.base + kept_at[i], rd(videocc.base + kept_at[i]) & ~CC_CBCR_ENABLE);
			hakios_barrier();
			kept_asked[i] = false;
		}
	}
}

/* A power domain of the unit's: how it is to come up, as both drivers set it, then on. */
static bool
domain_on(uint32_t at, const char *name)
{
	const uint32_t was = rd(videocc.base + at);
	const uint32_t want = (was & ~(CC_GDSC_WAITS_MASK | CC_GDSC_SW_OVERRIDE)) | CC_DOMAIN_WAITS;

	return (want == was || hakios_cc_put(&domains_on, &videocc, at, want, name)) && hakios_cc_gdsc_on(&domains_on, &videocc, at, name);
}

/* The unit and its way to the bus held in reset for 150 us and let go (mi: __reset_ahb2axi_bridge_common(); Linux: both ARES). */
static bool
unit_reset(void)
{
	static const struct { struct hakios_cc *cc; uint32_t at; const char *name; } resets[2] = {
		{ &gcc, GCC_VIDEO_AXI0, "the bus's reset" }, { &videocc, CC_MVS0C, "the unit's reset" },
	};
	bool ok = true;

	for (unsigned i = 0; i < 2; i++) {
		ok = cc_bit(resets[i].cc, resets[i].at, CC_RESET, true, resets[i].name) && ok;
		rest_us(200);
		ok = cc_bit(resets[i].cc, resets[i].at, CC_RESET, false, resets[i].name) && ok;
	}
	return ok;
}

/*
 * The root clock to another source, divided by one. The root is forced on meanwhile: without a clock that wants it, it
 * would not take the change (clk-rcg2.c: clk_rcg2_shared_enable(), and the phone's own enable_safe_config). Both the source
 * it has and the one it gets must run.
 */
static bool
root_set(uint32_t cfg)
{
	bool ok = cc_bit(&videocc, CC_ROOT, CC_RCG_CMD_ROOT_EN, true, "the root") &&
	    hakios_cc_wait(&videocc, CC_ROOT, CC_RCG_CMD_ROOT_OFF, 0, CC_RCG_US) &&
	    cc_put(&videocc, CC_ROOT + CC_RCG_CFG, cfg, CC_RCG_CFG_MASK, "the root's source") &&
	    cc_put(&videocc, CC_ROOT, rd(videocc.base + CC_ROOT) | CC_RCG_CMD_UPDATE, 0, "the root") &&
	    hakios_cc_wait(&videocc, CC_ROOT, CC_RCG_CMD_UPDATE, 0, CC_RCG_US);

	return cc_bit(&videocc, CC_ROOT, CC_RCG_CMD_ROOT_EN, false, "the root") && ok;
}

/* The PLL at 720 MHz. One that has never run since the phone was started is run once for its calibration (Linux:
 * alpha_pll_lucid_prepare()). */
static bool
pll_start(void)
{
	if (!hakios_pll_configure(&pll_on, &pll0, &pll0_720)) {
		return no("the PLL is not to be had");
	}
	if (!(hakios_pll_rd(&pll0, hakios_pll_layout(&pll0)->status) & PLL_PCAL_DONE)) {
		if (!hakios_pll_enable(&pll_on, &pll0) || !hakios_pll_disable(&pll0)) {
			return no("the PLL does not lock to be calibrated");
		}
		say("venus: %u: the PLL has been calibrated\n", step);
	}
	if (!hakios_pll_enable(&pll_on, &pll0)) {
		return no("the PLL does not lock");
	}
	return hakios_pll_khz(&pll0, 19200) == 720000 || no("the PLL is not at 720 MHz");
}

/* ---- the unit's registers (mi: hfi_iris2.c; Linux: iris_vpu_common.c) ---- */

#define U_MESSAGE_CLEAR         0xa001c         /* CPU_CS_A2HSOFTINTCLR */
#define U_BEGIN                 0xa0048         /* CTRL_INIT: 1, and the waiting firmware begins */
#define U_STATUS                0xa004c         /* CTRL_STATUS: 0 until it has; [7:1] what is wrong; bit 30 idle */
#define U_STATUS_ERRORS         0xfeu
#define U_STATUS_BAD_REGION     0x04u
#define U_TABLE_THERE           0xa0050         /* QTBL_INFO */
#define U_TABLE                 0xa0054
#define U_CRASH                 0xa005c         /* SFR_ADDR */
#define U_REGION                0xa0064
#define U_REGION_SIZE           0xa0068
#define U_BELL_ON               0xa0148         /* CPU_CS_H2XSOFTINTEN */
#define U_BELL                  0xa0150         /* CPU_IC_SOFTINT */
#define U_SLEEP_SIGNALS         0xa0168         /* CPU_CS_X2RPMh: bits 0 and 1 mask what the unit tells RPMh */
#define U_VERSION               0xb0000         /* WRAPPER_HW_VERSION */
#define U_INTERRUPTS            0xb000c
#define U_INTERRUPT_MASK        0xb0010
#define U_MASK_AT_RESET         0x1f6u          /* hfi_iris2.c, __interrupt_init_iris2(): "0x1F6 : Reset value" */
#define U_DEBUG_BRIDGE          0xb0054         /* WRAPPER_DEBUG_BRIDGE_LPI_CONTROL, and its status behind it */
#define U_DEBUG_BRIDGE_IS       0xb0058
#define U_PRESET                0xb0088         /* qcom,reg-presets: 0 after every power-up */
#define U_PROCESSOR             0xc0010         /* WRAPPER_TZ_CPU_STATUS: bit 0, it waits for an interrupt */
#define U_NOC                   0xe0000         /* AON_WRAPPER_MVP_NOC_LPI_CONTROL, and its status behind it */
#define U_NOC_IS                0xe0004

static uint32_t unit_rd(uint32_t at) { return rd(unit + at); }
static void unit_wr(uint32_t at, uint32_t value) { wr(unit + at, value); hakios_barrier(); }

static bool
unit_wait(uint32_t at, uint32_t mask, uint32_t want, uint32_t us)
{
	for (uint32_t waited = 0;; waited += 50) {
		if ((unit_rd(at) & mask) == want) {
			return true;
		}
		if (waited >= us) {
			return false;
		}
		rest_us(50);
	}
}

/* Nothing of the unit's is under way on its buses any more, before its clocks go (hfi_iris2.c: __power_off_iris2(), the
 * hardware guide's steps 1 to 4). */
static bool
unit_quiet(void)
{
	bool ok;

	unit_wr(U_SLEEP_SIGNALS, 3);
	unit_wr(U_NOC, 1);
	ok = unit_wait(U_NOC_IS, 1, 1, 2000);
	if (!ok) {
		say("venus: %u: THE UNIT'S BUS DOES NOT COME TO REST: %#x\n", step, unit_rd(U_NOC_IS));
	}
	unit_wr(U_DEBUG_BRIDGE, 7);
	if (!unit_wait(U_DEBUG_BRIDGE_IS, 7, 7, 2000)) {        /* (Linux does not look at this one) */
		say("venus: %u: the debug bridge says %#x and not 7\n", step, unit_rd(U_DEBUG_BRIDGE_IS));
	}
	unit_wr(U_DEBUG_BRIDGE, 0);
	if (!unit_wait(U_DEBUG_BRIDGE_IS, ~0u, 0, 2000)) {
		say("venus: %u: THE DEBUG BRIDGE DOES NOT LET GO: %#x\n", step, unit_rd(U_DEBUG_BRIDGE_IS));
		ok = false;
	}
	return ok;
}

/* ---- the unit on, and off ---- */

static bool
unit_on(void)
{
	static const uint32_t tbus[2] = { GCC_TBU_SF0, GCC_TBU_SF1 };

	announce("ask for the supply levels and the buses, and switch on the bus clock of the unit's clock controller");
	if (!kona_ife_votes()) {
		return no("the supply levels are not acknowledged");
	}
	if (!bus_votes(true)) {
		return false;
	}
	held_look(0, HELD_IN_GCC, false);
	up.gcc = true;
	if (!hakios_cc_branch_on(&access_on, &gcc, GCC_VIDEO_AHB, "video_ahb") || !hakios_cc_branch_on(&access_on, &gcc, GCC_VIDEO_XO, "video_xo")) {
		return no("the clock controller's bus clock does not run");
	}
	if (!unit_is_free()) {
		return false;
	}
	announce("switch on the unit's domains and clocks");
	for (unsigned i = 0; i < 2; i++) {
		const uint32_t was = rd(gcc.base + tbus[i]);

		if (was & CC_GDSC_SW_COLLAPSE) {
			up.tbu[i] = true;
			if (!cc_bit(&gcc, tbus[i], CC_GDSC_SW_COLLAPSE, false, "the SMMU's domain")) {
				return no("the vote for the SMMU's part is not taken");
			}
		}
		if (!hakios_cc_wait(&gcc, tbus[i], CC_GDSC_PWR_ON, CC_GDSC_PWR_ON, CC_GDSC_US)) {
			return no("the SMMU's part for the unit does not come on");
		}
	}
	if (!kept_on()) {
		return no("a clock of the unit's clock controller stands still");
	}
	if (!domain_on(CC_MVS0C_DOMAIN, "mvs0c") || !domain_on(CC_MVS0_DOMAIN, "mvs0")) {
		return no("a power domain of the unit does not come on");
	}
	if (!unit_reset()) {
		return no("the unit's resets do not read back");
	}
	if (!pll_start()) {
		return false;
	}
	root_was = rd(videocc.base + CC_ROOT + CC_RCG_CFG);
	up.root = true;
	if (!root_set((root_was & ~CC_RCG_CFG_MASK) | 1u << CC_RCG_CFG_SRC_SHIFT | hakios_cc_rcg_div_field(2))) {
		return no("the root clock does not take the PLL");
	}
	if (!hakios_cc_branch_on(&branches_on, &gcc, GCC_VIDEO_AXI0, "video_axi0") || !hakios_cc_branch_on(&branches_on, &videocc, CC_MVS0C, "mvs0c") ||
	    !hakios_cc_branch_on(&branches_on, &videocc, CC_MVS0, "mvs0")) {
		return no("a clock of the unit does not run");
	}
	announce("touch the unit's own registers for the first time");
	up.unit = true;
	unit_wr(U_PRESET, 0);
	/* The wrapper that is always on keeps what unit_quiet() told it, through the domain's off and on: a bus that is still at
	 * rest when the firmware is started again. Linux's driver for the next unit (iris_vpu3x.c) lets it go as well. */
	if (unit_rd(U_NOC) != 0) {
		say("venus: %u: the unit's bus was still told to rest (%#x, %#x): let go\n", step, unit_rd(U_NOC), unit_rd(U_NOC_IS));
		unit_wr(U_NOC, 0);
		if (!unit_wait(U_NOC_IS, 1, 0, 2000)) {
			say("venus: %u: THE UNIT'S BUS STAYS AT REST: %#x\n", step, unit_rd(U_NOC_IS));
		}
	}
	return true;
}

/*
 * Everything unit_on() did taken back, as far as it got: the vendor's order, and what has failed does not stop the rest.
 * True if all is as it was found. The firmware is not running, or has never been started.
 */
static bool
unit_off(void)
{
	static const uint32_t tbus[2] = { GCC_TBU_SF0, GCC_TBU_SF1 };
	unsigned wrong = 0;

	if (up.unit) {
		wrong += !unit_quiet();
		up.unit = false;
	}
	(void)hakios_cc_undo(&branches_on);
	hakios_barrier();
	if (up.root) {
		wrong += !root_set(root_was);
		up.root = false;
	}
	wrong += hakios_cc_undo(&pll_on);
	if (domains_on.count != 0) {
		wrong += !unit_reset();
		wrong += hakios_cc_undo(&domains_on);
		hakios_barrier();
	}
	kept_back();
	if (up.videocc) {                               /* (while its bus clock still runs) */
		wrong += held_look(HELD_IN_GCC, HELD, true);
		up.videocc = false;
	}
	for (unsigned i = 0; i < 2; i++) {
		if (up.tbu[i]) {                        /* (somebody else's vote may keep it on, and an off right before an on is not
			                                 * good for it: gdsc.c, gdsc_toggle_logic()) */
			wrong += !cc_bit(&gcc, tbus[i], CC_GDSC_SW_COLLAPSE, true, "the SMMU's domain");
			rest_us(500);
			up.tbu[i] = false;
		}
	}
	(void)hakios_cc_undo(&access_on);
	hakios_barrier();
	if (up.gcc) {
		wrong += held_look(0, HELD_IN_GCC, true);
		up.gcc = false;
	}
	wrong += !bus_votes(false);
	return wrong == 0;
}

static bool
step_look(void)
{
	uint32_t version, mask;

	if (!unit_on()) {
		return false;
	}
	version = unit_rd(U_VERSION);
	mask = unit_rd(U_INTERRUPT_MASK);
	say("venus: step=1 the unit says version %#010x (%u.%u.%u), interrupt mask %#x%s, interrupts %#x, status %#x; its root at "
	    "%u kHz\n", version, version >> 28 & 7, version >> 16 & 0xfff, version & 0xffff, mask, mask == U_MASK_AT_RESET ? " as after a reset" :
	    " AND NOT 0x1f6", unit_rd(U_INTERRUPTS), unit_rd(U_STATUS), hakios_pll_khz(&pll0, 19200));
	return (version != 0 && version != ~0u) || no("the unit's version is none");
}

/* ---- its firmware: fw/venus.mdt and its parts, used where they lie in the small image ---- */

#define FW_PIECES               32u
#define FW_XTENSA               94u             /* e_machine: the unit's processor */

static struct {
	unsigned count;
	uint32_t span, header_size;
	const uint8_t *header;
	struct { const uint8_t *file; uint32_t at, file_size, memory_size; } piece[FW_PIECES];
} fw;

/* Every segment checked, and every file found in its length, before the unit is touched. */
static bool
firmware_find(const struct hakios_board *b)
{
	/* (on a boot from one disk the small image is md0; two disks are never mixed: board/slpi.c) */
	const int disk = mdevlookup(1) == (dev_t)-1 ? 0 : 1;
	uint64_t size = 0, high = 0;
	uint32_t count, hashes = 0, base, files = 0, bytes = 0;

	fw.count = 0;
	fw.header = hakios_image_plain_file(disk, b->venus.firmware, "venus.mdt", &size);
	count = mdt_segment_count(fw.header, size, FW_PIECES, PAGE_SIZE);
	if (count == 0) {
		say("venus: md%d has no usable %s/venus.mdt in one piece\n", disk, b->venus.firmware);
		return no("no firmware");
	}
	if ((fw.header[18] | fw.header[19] << 8) != FW_XTENSA || !mdt_header_whole(fw.header, count, size, &hashes)) {
		return no("venus.mdt is not the header of this unit's firmware");
	}
	base = mdt_base(fw.header, count, b->venus.memory);
	for (uint32_t i = 0; i < count; i++) {
		struct elf_segment s;
		char name[16];
		uint64_t length = 0;
		const uint8_t *file = NULL;

		mdt_segment(fw.header, i, &s);
		if (!mdt_loaded(&s)) {
			continue;
		}
		if (!mdt_within(&s, base, b->venus.memory_size)) {
			return no("a segment of the firmware is outside the unit's memory");
		}
		for (unsigned j = 0; j < fw.count; j++) {
			if (!mdt_apart(s.paddr - base, s.memory_size, fw.piece[j].at, fw.piece[j].memory_size)) {
				return no("two segments of the firmware overlap");
			}
		}
		if (s.file_size != 0) {
			snprintf(name, sizeof(name), "venus.b%02u", i);
			file = hakios_image_plain_file(disk, b->venus.firmware, name, &length);
			if (file == NULL || length != s.file_size) {
				say("venus: md%d %s/%s: %llu bytes and not %u\n", disk, b->venus.firmware, name, (unsigned long long)length, s.file_size);
				return no("a part of the firmware is missing");
			}
			files++;
			bytes += s.file_size;
		}
		fw.piece[fw.count].file = file;
		fw.piece[fw.count].at = s.paddr - base;
		fw.piece[fw.count].file_size = s.file_size;
		fw.piece[fw.count++].memory_size = s.memory_size;
		high = (uint64_t)s.paddr - base + s.memory_size > high ? (uint64_t)s.paddr - base + s.memory_size : high;
	}
	if (files == 0) {
		return no("the firmware has no parts");
	}
	fw.span = (uint32_t)high;
	fw.header_size = (uint32_t)size;
	say("venus: firmware: header %u bytes with %u of hashes, %u pieces, %u files of %u bytes, span %#x\n", fw.header_size, hashes, fw.count, files,
	    bytes, fw.span);
	return true;
}

/*
 * A piece at its place: written, or with `check' compared (how many words or bytes differ). Eight bytes at a time, and one
 * where it does not begin or end at a multiple of eight: what is past its end is another's (board/slpi.c has the same).
 */
static uint64_t
piece_pass(volatile uint8_t *memory, unsigned p, bool check)
{
	const uint32_t file_size = fw.piece[p].file_size, size = fw.piece[p].memory_size;
	uint64_t wrong = 0;

	for (uint32_t i = 0, n; i < size; i += n) {
		volatile uint8_t *at = memory + fw.piece[p].at + i;
		uint64_t word = 0;

		n = ((fw.piece[p].at + i) & 7) == 0 && size - i >= 8 ? 8 : 1;
		if (i < file_size) {
			memcpy(&word, fw.piece[p].file + i, file_size - i < n ? file_size - i : n);
		}
		if (n == 8 && check) {
			wrong += *(volatile uint64_t *)at != word;
		} else if (n == 8) {
			*(volatile uint64_t *)at = word;
		} else if (check) {
			wrong += *at != (uint8_t)word;
		} else {
			*at = (uint8_t)word;
		}
	}
	return wrong;
}

/* A call to TrustZone: made, and answered with `want'. */
static bool
secure(const char *what, uint64_t function, uint64_t arguments, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t want)
{
	uint64_t answer = ~0ull;
	int result;

	say("venus: %u: TrustZone is asked: %s\n", step, what);
	if (!leaving) {
		lck_mtx_lock(&hakios_scm_lock);
	}
	result = hakios_scm_call4(function | SCM_64 | SCM_SIP, arguments, a, b, c, d, &answer);
	if (!leaving) {
		lck_mtx_unlock(&hakios_scm_lock);
	}
	say("venus: %u: TrustZone returns %d and answers %#llx (%#llx: %#llx %#llx %#llx %#llx)\n", step, result, (unsigned long long)answer,
	    (unsigned long long)function,
	    (unsigned long long)a, (unsigned long long)b, (unsigned long long)c, (unsigned long long)d);
	return result == 0 && answer == want;
}

static bool fw_runs;                            /* TrustZone has been asked to let it run, and has not said no */

static bool
step_firmware(void)
{
	const struct hakios_board *b = hakios_board();
	volatile uint8_t *memory;
	vm_offset_t page = 0;
	uint64_t wrong = 0;
	bool taken;

	announce("give TrustZone the firmware's header, and say where the image will be");
	/* (not asked whether it "supports" the image: this phone's answers 0 for every one, those it starts as well: board/adreno.c) */
	if (last_step >= 3 && !secure("has it the call of step 3", SCM_IS_CALL_AVAILABLE, SCM_ONE_VALUE, SCM_SIP | SCM_PROTECT_VIDEO, 0, 0, 0, 1)) {
		return no("TrustZone has no call for the unit's protected addresses");
	}
	if (kmem_alloc(kernel_map, &page, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return no("no memory for the header");
	}
	memcpy((void *)page, fw.header, fw.header_size);        /* (a page of its own: TrustZone writes into what it is given) */
	hakios_cache_flush(page, page + PAGE_SIZE);
	taken = secure("the header", SCM_PAS_INIT_IMAGE, SCM_VALUE_AND_BUFFER, VENUS_PAS, kvtophys(page), 0, 0, 0);
	kmem_free(kernel_map, page, PAGE_SIZE);                 /* (it has its own copy by the time it returns: board/slpi.c) */
	if (!taken) {
		return no("TrustZone does not take the header");
	}
	if (!secure("the image's place", SCM_PAS_MEM_SETUP, SCM_THREE_VALUES, VENUS_PAS, b->venus.memory, (fw.span + 4095u) & ~4095u, 0, 0)) {
		return no("TrustZone does not take the image's place");
	}
	memory = (volatile uint8_t *)ml_io_map_unmappable(b->venus.memory, b->venus.memory_size, VM_WIMG_WCOMB);
	if (memory == NULL) {
		return no("the unit's memory cannot be mapped");
	}
	for (unsigned p = 0; p < fw.count; p++) {
		(void)piece_pass(memory, p, false);
	}
	hakios_barrier();
	for (unsigned p = 0; p < fw.count; p++) {
		wrong += piece_pass(memory, p, true);
	}
	hakios_barrier();
	ml_io_unmap((vm_offset_t)memory, b->venus.memory_size); /* (from the next call on a touch of it is an abort) */
	if (wrong != 0) {
		say("venus: %u: %llu words of the image read back different\n", step, (unsigned long long)wrong);
		return no("the image does not read back as written");
	}
	announce("have TrustZone check the image and let the unit's processor run");
	if (ending) {
		return no("the run ends");
	}
	fw_runs = true;                         /* (first: a panic in the middle shuts it down) */
	if (!secure("check the image and start it", SCM_PAS_AUTH_AND_RESET, SCM_ONE_VALUE, VENUS_PAS, 0, 0, 0, 0)) {
		fw_runs = false;
		return no("TrustZone does not start the firmware");
	}
	sleep_ms(20);                           /* (it is not told to begin: all it does is come to wait) */
	say("venus: step=2 TrustZone has checked the image and started it; status %#x, processor %#x\n", unit_rd(U_STATUS), unit_rd(U_PROCESSOR));
	return true;
}

/* The unit's clocks and domain are on, as the vendor's driver has them for this call (subsys-pil-tz.c: pil_shutdown_trusted()). */
static bool
firmware_off(void)
{
	if (fw_runs) {
		fw_runs = !secure("shut the firmware down", SCM_PAS_SHUTDOWN, SCM_ONE_VALUE, VENUS_PAS, 0, 0, 0, 0);
	}
	return !fw_runs;
}

/* ---- the unit's way to our memory: its stream of the SMMU ---- */

#define SPACE_PAGE              4096u
#define SPACE_ON                (1u << 0 | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 8 | 1u << 12)    /* as board/sound.c's */
#define SPACE_PTE               (3ull | 1ull << 6 | 2ull << 8 | 1ull << 10 | 1ull << 11)        /* uncached, read and written */

static struct {
	vm_offset_t global, second, bank;
	uint32_t match, context, was_match, was_route, was_attr, was_attr2, was_ctrl, was_regs[8];
	bool on;                                /* ours is written: to be put back */
	vm_offset_t tables;
	uint32_t tables_bytes, bytes;           /* ... and how much they can show */
} space;
static const uint16_t space_regs[8] = {
	SMMU_CB_TCR2, SMMU_CB_TCR, SMMU_CB_TTBR0, SMMU_CB_TTBR0 + 4, SMMU_CB_TTBR1, SMMU_CB_TTBR1 + 4, SMMU_CB_MAIR0, SMMU_CB_MAIR1,
};

static bool
space_forget(void)
{
	hakios_barrier();
	wr(space.bank + SMMU_CB_TLBIASID, space.context);
	wr(space.bank + SMMU_CB_TLBSYNC, 1);
	hakios_barrier();
	for (unsigned i = 0; i < 1000; i++) {
		if (!(rd(space.bank + SMMU_CB_TLBSTATUS) & 1)) {
			return true;
		}
		rest_us(20);
	}
	say("venus: %u: the SMMU does not finish forgetting translations\n", step);
	return false;
}

/* Tables for `bytes' of its addresses from REGION_AT on, all empty. */
static bool
space_tables(uint32_t bytes)
{
	const uint32_t thirds = (bytes + 0x1fffff) >> 21, first = REGION_AT >> 21 & 0x1ff;
	uint64_t *root, *second;

	space.tables_bytes = (uint32_t)round_page((2 + thirds) * SPACE_PAGE);
	if (first + thirds > 512 || kmem_alloc(kernel_map, &space.tables, space.tables_bytes, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		space.tables = 0;
		return no("no memory for the unit's tables");
	}
	root = (uint64_t *)space.tables;
	second = root + 512;
	root[REGION_AT >> 30] = kvtophys((vm_offset_t)second) | 3;
	for (uint32_t t = 0; t < thirds; t++) {
		second[first + t] = kvtophys((vm_offset_t)(second + 512 * (1 + t))) | 3;
	}
	space.bytes = thirds << 21;
	hakios_cache_flush(space.tables, space.tables + space.tables_bytes);
	return true;
}

/* `bytes' of ours written into its tables at `offset' into its addresses; `from' 0: nothing there any more. */
static bool
space_enter(uint32_t offset, vm_offset_t from, uint32_t bytes)
{
	uint64_t *thirds = (uint64_t *)(space.tables + 2 * SPACE_PAGE);

	if ((offset | bytes | (uint32_t)from) & (SPACE_PAGE - 1) || bytes == 0 || bytes > space.bytes || offset > space.bytes - bytes) {
		return no("a place outside the unit's addresses");
	}
	for (uint32_t at = 0; at < bytes; at += SPACE_PAGE) {
		const uint64_t page = from != 0 ? kvtophys(from + at) : 0;

		if (from != 0 && (page == 0 || page >> 36 != 0)) {
			return no("a page the SMMU cannot reach");
		}
		thirds[(offset + at) / SPACE_PAGE] = from != 0 ? page | SPACE_PTE : 0;
	}
	hakios_cache_flush((uintptr_t)&thirds[offset / SPACE_PAGE], (uintptr_t)&thirds[(offset + bytes) / SPACE_PAGE]);
	return true;
}

/* ... and the SMMU told, which may have kept what was there before. */
static bool
space_show(uint32_t offset, vm_offset_t from, uint32_t bytes)
{
	return space_enter(offset, from, bytes) && (!space.on || space_forget() || no("the SMMU does not forget"));
}

/* A free match register and a free context; only reads. With hakios_smmu_lock held. */
static bool
space_find(const struct hakios_board *b)
{
	const uint32_t stream = b->smmu.venus_stream[0], mask = b->smmu.venus_stream[1];
	uint32_t id0, id1, page, pages, count, match = ~0u, context;
	bool used[256] = { false };

	if (space.global == 0) {
		space.global = ml_io_map(b->smmu.apps, SPACE_PAGE);
	}
	id0 = rd(space.global + SMMU_IDR0) & 0xff;
	id1 = rd(space.global + SMMU_IDR1);
	page = id1 >> 31 ? 0x10000 : 0x1000;
	pages = 2u << (id1 >> 28 & 7);
	count = id1 & 0xff;
	if ((rd(space.global + SMMU_SCR0) & 9) != 0 || page != SPACE_PAGE || page * pages != 0x80000 || count > pages) {
		return no("not the SMMU this knows");
	}
	for (uint32_t n = 0; n < id0 && SMMU_SMR(n) < 0xc00; n++) {
		const uint32_t smr = rd(space.global + SMMU_SMR(n));

		if (!(smr >> 31)) {
			match = match == ~0u ? n : match;
		} else if (((smr ^ stream) & 0x7fff & ~(smr >> 16 | mask)) == 0) {
			say("venus: %u: match register %u has the unit's stream already: %#x, %#x\n", step, n, smr, rd(space.global + SMMU_S2CR(n)));
			return no("the unit's stream is somebody's");
		} else {
			used[rd(space.global + SMMU_S2CR(n)) & 0xff] = true;
		}
	}
	for (context = 0; context < count; context++) {
		if (used[context]) {
			continue;
		}
		space.bank = ml_io_map(b->smmu.apps + (pages + context) * page, SPACE_PAGE);
		if (space.bank != 0 && !(rd(space.bank + SMMU_CB_SCTLR) & 1) && !(rd(space.bank + SMMU_CB_FSR) & SMMU_FSR_ALL)) {
			break;
		}
	}
	if (match == ~0u || context == count) {
		return no("the SMMU has no match register or no context left");
	}
	if (space.second == 0) {
		space.second = ml_io_map(b->smmu.apps + page, SPACE_PAGE);
	}
	space.match = match;
	space.context = context;
	return true;
}

static bool
space_on(const struct hakios_board *b)
{
	const uint32_t sees = 1u << 31 | (uint32_t)b->smmu.venus_stream[1] << 16 | b->smmu.venus_stream[0];
	const uint64_t root = kvtophys(space.tables);
	uint32_t value[8] = { SMMU_TCR2, SMMU_TCR_39_BITS, (uint32_t)root, 0, 0, 0, SMMU_MAIR0, 0 };

	if (!space_find(b)) {
		return false;
	}
	value[3] = (uint32_t)(root >> 32) | space.context << 16;
	space.was_match = rd(space.global + SMMU_SMR(space.match));
	space.was_route = rd(space.global + SMMU_S2CR(space.match));
	space.was_attr = rd(space.second + SMMU_CBAR(space.context));
	space.was_attr2 = rd(space.second + SMMU_CBA2R(space.context));
	space.was_ctrl = rd(space.bank + SMMU_CB_SCTLR);
	for (unsigned i = 0; i < 8; i++) {
		space.was_regs[i] = rd(space.bank + space_regs[i]);
	}
	space.on = true;                        /* (even a setup that fails is undone) */
	wr(space.second + SMMU_CBA2R(space.context), SMMU_CBA2R_64_BIT);
	wr(space.second + SMMU_CBAR(space.context), SMMU_CBAR_STAGE_1);
	for (unsigned i = 0; i < 8; i++) {
		wr(space.bank + space_regs[i], value[i]);
	}
	hakios_barrier();
	if (!space_forget()) {
		return no("the SMMU does not forget");
	}
	wr(space.bank + SMMU_CB_SCTLR, SPACE_ON);
	wr(space.global + SMMU_S2CR(space.match), space.context);
	wr(space.global + SMMU_SMR(space.match), sees);
	hakios_barrier();
	if (rd(space.global + SMMU_SMR(space.match)) != sees || (rd(space.global + SMMU_S2CR(space.match)) & 0x300ff) != space.context ||
	    !(rd(space.bank + SMMU_CB_SCTLR) & 1) || rd(space.bank + SMMU_CB_TTBR0) != value[2] || rd(space.bank + SMMU_CB_TTBR0 + 4) != value[3]) {
		return no("the SMMU has not taken what was written");
	}
	say("venus: %u: the unit's stream %#x goes through context %u by match register %u\n", step, sees & 0x7fff, space.context, space.match);
	return true;
}

/* What the SMMU has refused the unit, if anything: said. */
static bool
space_clean(void)
{
	const uint32_t status = space.on ? rd(space.bank + SMMU_CB_FSR) : 0;

	if ((status & SMMU_FSR_ALL) != 0) {
		say("venus: %u: THE SMMU HAS REFUSED THE UNIT %#llx: status %#x, syndrome %#x\n", step,
		    (unsigned long long)rd(space.bank + SMMU_CB_FAR + 4) << 32 | rd(space.bank + SMMU_CB_FAR), status, rd(space.bank + SMMU_CB_FSYNR0));
		return false;
	}
	return true;
}

/* Once the unit has no clock any more: the stream first, so that the context is nobody's while it is put back. */
static bool
space_off(void)
{
	bool ok;

	if (!space.on) {
		return true;
	}
	(void)space_clean();
	if (!leaving) {
		lck_mtx_lock(&hakios_smmu_lock);
	}
	wr(space.global + SMMU_SMR(space.match), space.was_match);
	wr(space.global + SMMU_S2CR(space.match), space.was_route);
	wr(space.bank + SMMU_CB_SCTLR, 0);
	hakios_barrier();
	ok = space_forget();
	wr(space.bank + SMMU_CB_FSR, SMMU_FSR_ALL);
	for (unsigned i = 0; i < 8; i++) {
		wr(space.bank + space_regs[i], space.was_regs[i]);
	}
	wr(space.second + SMMU_CBAR(space.context), space.was_attr);
	wr(space.second + SMMU_CBA2R(space.context), space.was_attr2);
	wr(space.bank + SMMU_CB_SCTLR, space.was_ctrl);
	hakios_barrier();
	/* (a context's kind may keep our value: seen on this phone, alioth_camera_dma.h. It is off, and nobody's stream is on it) */
	ok = ok && rd(space.global + SMMU_SMR(space.match)) == space.was_match &&
	    ((rd(space.global + SMMU_S2CR(space.match)) ^ space.was_route) & 0x300ff) == 0 && !(rd(space.bank + SMMU_CB_SCTLR) & 1);
	if (!leaving) {
		lck_mtx_unlock(&hakios_smmu_lock);
	}
	space.on = !ok;
	if (!ok) {
		say("venus: %u: THE SMMU IS NOT AS IT WAS: its tables and the unit's memory are kept\n", step);
	}
	return ok;
}

/* ---- the region both sides see ---- */

static struct {
	vm_offset_t cached;                     /* memory of ours in one piece, used only ... */
	vm_offset_t at;                         /* ... through this mapping: both sides write words of the same lines */
	uint32_t bytes, space;                  /* space: how many of its addresses this run shows it anything at */
	bool kept;                              /* made once and used again for every start (venus=2): a piece of this size is hard
	                                         * to find once the system has run for some minutes (the phone, 2027-01-02) */
} region;

/* Memory of ours in one piece, and the mapping both sides' words go through. */
static bool
region_make(void)
{
	region.bytes = (uint32_t)round_page(HFI_REGION_BYTES);
	if (kmem_alloc_contig(kernel_map, &region.cached, region.bytes, PAGE_MASK, 0, 0, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) !=
	    KERN_SUCCESS) {
		region.cached = 0;
		return no("no memory for the shared region");
	}
	hakios_cache_flush(region.cached, region.cached + region.bytes);
	region.at = ml_io_map_unmappable(kvtophys(region.cached), region.bytes, VM_WIMG_WCOMB);
	return region.at != 0 || no("the shared region cannot be mapped");
}

static bool
region_on(const struct hakios_board *b)
{
	bool ok;

	if (!region.kept) {
		if (!region_make()) {
			return false;
		}
	} else {
		for (uint32_t at = 0; at < region.bytes; at += 4) {
			*(volatile uint32_t *)(region.at + at) = 0;
		}
		hakios_barrier();
	}
	hfi_region_make((volatile void *)region.at, REGION_AT);
	if (!space_tables(region.space) || !space_show(0, region.cached, region.bytes)) {
		return false;
	}
	lck_mtx_lock(&hakios_smmu_lock);
	ok = space_on(b);
	lck_mtx_unlock(&hakios_smmu_lock);
	return ok;
}

/* After the SMMU is as it was: nobody else has seen this memory. Not on a panic's way. */
static void
region_off(void)
{
	if (space.tables != 0) {
		kmem_free(kernel_map, space.tables, space.tables_bytes);
		space.tables = 0;
	}
	if (region.kept) {
		return;
	}
	if (region.at != 0) {
		ml_io_unmap(region.at, region.bytes);
	}
	if (region.cached != 0) {
		kmem_free(kernel_map, region.cached, region.bytes);
	}
	region.at = region.cached = 0;
}

/* ---- talking ---- */

static uint32_t message[HFI_MOST_WORDS];        /* the last one taken */
static uint32_t first_answer[HFI_MOST_WORDS], first_answer_words;      /* SYS_INIT's, for step 4 */
static unsigned debug_lines, other_lines;
static char fw_version[96];

static void
bell(void)
{
	hakios_barrier();
	unit_wr(U_BELL, 1);
}

static bool
tell(struct hfi_packet *p)
{
	const enum hfi_sent sent = hfi_send((volatile void *)region.at, p);

	if (sent == HFI_SENT) {
		bell();
		return true;
	}
	return no(sent == HFI_NO_ROOM ? "the firmware does not read its commands" : "the command ring is not whole");
}

/* Its debug text, into the log: forty lines of it, so that one that says too much does not push the rest out. */
static void
debug_drain(void)
{
	static uint32_t line[HFI_MOST_WORDS];
	char text[200];
	bool wants_room;
	int words;

	while ((words = hfi_take((volatile void *)region.at, HFI_DEBUG, line, &wants_room)) > 0) {
		if (line[1] == HFI_MSG_SYS_DEBUG && words > 6 && debug_lines++ < 40) {
			const uint32_t room = (uint32_t)(words - 6) * 4;

			say("venus: its debug %#x: %s\n", line[2], hfi_text(text, sizeof(text), line + 6, line[3] < room ? line[3] : room));
		}
		if (wants_room) {
			bell();
		}
	}
}

static void
where_it_stands(void)
{
	char text[200];

	debug_drain();
	say("venus: %u: status %#x, processor %#x, interrupts %#x; commands read %u of %u, messages written %u\n", step, unit_rd(U_STATUS),
	    unit_rd(U_PROCESSOR), unit_rd(U_INTERRUPTS), hfi_get(&hfi_table((volatile void *)region.at)->ring[HFI_COMMANDS].read),
	    hfi_get(&hfi_table((volatile void *)region.at)->ring[HFI_COMMANDS].write),
	    hfi_get(&hfi_table((volatile void *)region.at)->ring[HFI_MESSAGES].write));
	hakios_barrier();
	(void)hfi_text(text, sizeof(text), (const void *)(region.at + HFI_TABLE_AND_RINGS + 4), sizeof(text));
	if (text[0] != 0) {
		say("venus: %u: THE FIRMWARE'S LAST WORDS: %s\n", step, text);
	}
	(void)space_clean();
}

/* The next message, into `message': its words; 0: none within that time; -1: no more can be believed, or it says it has failed. */
static int
next_message(uint32_t ms)
{
	const uint64_t until = now_us() + ms * 1000ull;
	bool wants_room;
	int words;

	for (;;) {
		words = hfi_take((volatile void *)region.at, HFI_MESSAGES, message, &wants_room);
		if (words != 0) {
			break;
		}
		if (ending || now_us() >= until) {
			debug_drain();
			return 0;
		}
		rest_us(200);
	}
	unit_wr(U_MESSAGE_CLEAR, 1);            /* (its interrupt, which nobody is given) */
	if (words < 0) {
		(void)no("its message ring is not whole");
		return -1;
	}
	if (wants_room) {
		bell();
	}
	if (message[1] == HFI_MSG_EVENT && words >= 6 && (message[3] == HFI_EVENT_SYSTEM_ERROR ||
	    (message[3] == HFI_EVENT_SESSION_ERROR && !hfi_error_is_mild(message[4])))) {
		say("venus: %u: THE FIRMWARE REPORTS AN ERROR OF %s: %#x, with %#x\n", step, message[3] == HFI_EVENT_SYSTEM_ERROR ? "ITS OWN" :
		    "THE SESSION", message[4], message[5]);
		(void)no("the firmware reports an error");
		return -1;
	}
	return words;
}

/* The message of that type; others are said and passed over. 0 and -1 as above. */
static int
wait_for(uint32_t type, uint32_t ms)
{
	const uint64_t until = now_us() + ms * 1000ull;
	int words;

	for (;;) {
		const uint64_t now = now_us();

		words = next_message(now >= until ? 0 : (uint32_t)((until - now) / 1000));
		if (words <= 0 || message[1] == type) {
			break;
		}
		if (other_lines++ < 20) {
			say("venus: %u: it also says %#x in %d words: %#x\n", step, message[1], words, words > 2 ? message[2] : 0);
		}
	}
	if (words == 0) {
		(void)no(ending ? "the run ends" : "the firmware does not answer");
	}
	if (words <= 0) {
		where_it_stands();
	}
	return words;
}

/* ---- step 3: the firmware's first words ---- */

static bool
step_speak(void)
{
	static const struct { uint32_t at, value; } told[] = {
		{ U_REGION, REGION_AT }, { U_REGION_SIZE, HFI_REGION_SAID }, { U_TABLE, REGION_AT }, { U_TABLE_THERE, 1 },
		{ U_CRASH, REGION_AT + HFI_TABLE_AND_RINGS },
	};
	struct hfi_packet p;
	uint64_t began;
	uint32_t status = 0, asked;
	int words;

	announce("say which of its addresses are for protected video, where the shared region is, and let the firmware begin");
	if (!secure("its protected addresses", SCM_PROTECT_VIDEO, SCM_FOUR_VALUES, 0, PROTECTED_BYTES, PROTECTED_DATA, PROTECTED_DATA_BYTES, 0)) {
		return no("TrustZone does not take the protected addresses");
	}
	for (unsigned i = 0; i < sizeof(told) / sizeof(told[0]); i++) {
		unit_wr(told[i].at, told[i].value);
		if (unit_rd(told[i].at) != told[i].value) {
			say("venus: %u: register %#x reads %#x after %#x was written\n", step, told[i].at, unit_rd(told[i].at), told[i].value);
			return no("the unit does not keep where the region is");
		}
	}
	if (unit_rd(U_STATUS) != 0) {
		return no("the firmware has begun before it was told to");
	}
	began = now_us();
	unit_wr(U_BEGIN, 1);
	while ((status = unit_rd(U_STATUS)) == 0 && now_us() - began < begin_us && !ending) {
		rest_us(100);
	}
	say("venus: %u: the firmware %s after %llu us: status %#x\n", step, status != 0 ? "begins" : "DOES NOT BEGIN",
	    (unsigned long long)(now_us() - began), status);
	if (status == 0 || (status & U_STATUS_ERRORS) != 0) {
		where_it_stands();
		return no(status == 0 ? "the firmware does not begin" : (status & U_STATUS_ERRORS) == U_STATUS_BAD_REGION ?
		    "the firmware does not take the shared region" : "the firmware begins with an error");
	}
	unit_wr(U_BELL_ON, 1);
	unit_wr(U_SLEEP_SIGNALS, 0);

	began = now_us();
	hfi_sys_init(&p);
	if (!tell(&p) || (words = wait_for(HFI_MSG_SYS_INIT_DONE, 2000)) <= 0) {
		return false;
	}
	asked = (uint32_t)(now_us() - began);
	if (words < 4 || message[2] != 0) {
		say("venus: %u: its answer to the first command: %d words, error %#x\n", step, words, message[2]);
		return no("the firmware does not take the first command");
	}
	first_answer_words = (uint32_t)words;
	memcpy(first_answer, message, first_answer_words * 4);

	hfi_sys_version(&p);
	if (!tell(&p) || (words = wait_for(HFI_MSG_SYS_PROPERTY, 2000)) <= 0) {
		return false;
	}
	if (words < 5 || message[2] != 1 || message[3] != HFI_SYS_IMAGE_VERSION) {
		return no("its answer to the second command is another's");
	}
	(void)hfi_text(fw_version, sizeof(fw_version), message + 4, (uint32_t)(words - 4) * 4);
	hfi_sys_debug(&p, HFI_DEBUG_ERRORS);    /* (not answered) */
	if (!tell(&p)) {
		return false;
	}
	debug_drain();
	say("venus: step=3 the firmware has answered: the first command after %u us, error 0, %u properties in %u words; it is \"%s\"\n", asked,
	    first_answer[3], first_answer_words - 4, fw_version);
	return space_clean() || no("the SMMU has refused the unit something");
}

/* ---- step 4: what it says it can do ---- */

static bool
step_abilities(void)
{
	struct hfi_abilities a;
	const bool some = hfi_read_abilities(first_answer + 4, first_answer_words - 4, &a);

	say("venus: step=4 it decodes %#x and encodes %#x, %u sessions, by %u properties\n", a.decoded, a.encoded, a.sessions, a.blocks);
	for (unsigned c = 0; c < 2; c++) {
		say("venus: %u: %s encoder: at most %u wide, %u high, %u macroblocks a picture, %u a second\n", step, c ? "HEVC" : "H.264",
		    a.most[c][HFI_CAP_WIDTH], a.most[c][HFI_CAP_HEIGHT], a.most[c][HFI_CAP_MACROBLOCKS], a.most[c][HFI_CAP_MACROBLOCK_RATE]);
	}
	if (a.strange_at != ~0u) {
		/* (the numbers are then for the next version of this: the words as they are) */
		for (uint32_t at = a.strange_at & ~7u; at < first_answer_words - 4 && at < (a.strange_at & ~7u) + 64; at += 8) {
			char line[120];
			size_t n = 0;

			for (uint32_t i = at; i < at + 8 && i < first_answer_words - 4; i++) {
				n += (size_t)snprintf(line + n, sizeof(line) - n, " %x", first_answer[4 + i]);
			}
			say("venus: %u: word %u:%s\n", step, at, line);
		}
		return no(some ? "a property this does not know" : "none of its properties is known here");
	}
	if (!some) {
		return no("it says nothing of itself");
	}
	return (a.encoded & (HFI_CODEC_H264 | HFI_CODEC_HEVC)) == (HFI_CODEC_H264 | HFI_CODEC_HEVC) || no("it does not encode H.264 and HEVC");
}

/* ---- step 5 ---- */

#include "venus_encode.h"

/* ---- the steps, and their end ---- */

/* All of it, in its order; by the steps' thread, or on a panic's way back by the one processor left. */
static bool
put_back(void)
{
	bool ok;

	if (!firmware_off()) {
		say("venus: %u: TRUSTZONE DOES NOT SHUT THE FIRMWARE DOWN: the unit, its clocks and its memory are left as they are\n", step);
		return false;
	}
	ok = unit_off();
	if (!space_off()) {
		return false;
	}
	if (!leaving) {
		region_off();
		parts_off();
	}
	return ok;
}

static const struct {
	uint32_t number;
	bool (*run)(void);
} steps[] = {
	{ 1, step_look }, { 2, step_firmware }, { 3, step_speak }, { 4, step_abilities }, { 5, step_encode },
};

static void
steps_thread(__unused void *parameter, __unused wait_result_t result)
{
	uint32_t done = 0;
	bool ok = true, back;

	for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]) && ok && steps[i].number <= last_step; i++) {
		step = steps[i].number;
		why = "the run ends";
		ok = !ending && steps[i].run();
		say("venus: step=%u %s%s%s\n", step, ok ? "ok" : "failed", ok ? "" : ": ", ok ? "" : why);
		done = ok ? step : done;
		/* (the unit's way to our memory is ready before its processor runs, as with Linux, where it is from the start) */
		if (ok && step == 1 && last_step >= 3) {
			step = 3;
			announce("give the unit's stream a context of the SMMU, with the shared region alone in it");
			ok = region_on(hakios_board());
			if (!ok) {
				say("venus: step=3 failed before the firmware is started: %s\n", why);
			}
		}
	}
	back = put_back();
	say("venus: step=%u over, %u of %u done; %s\n", step, done, last_step, back ?
	    "everything is as it was found, but that MMCX and MX stay at the camera's level" : "NOT EVERYTHING IS AS IT WAS FOUND: see above");
	steps_run = false;
	thread_terminate(current_thread());
}

/* ---- for programs ---- */

#include "venus_service.h"

/* When the run ends in order: the steps end where they are, and their thread puts everything back. */
void
hakios_venus_stop(void)
{
	if (!steps_run) {
		return;
	}
	ending = true;
	wakeup((void *)(uintptr_t)&steps_run);
	for (unsigned ms = 0; ms < 15000 && steps_run; ms++) {
		sleep_ms(1);
	}
	if (steps_run) {
		say("venus: THE STEPS' THREAD DOES NOT END (step %u): put back on the way out\n", step);
	}
}

/* On a panic's way back to the loader, or any that did not come by hakios_venus_stop(): one processor, no lock, no sleep. */
void
hakios_venus_quiesce(void)
{
	if (!steps_run || (for_programs && !service_on)) {
		return;
	}
	leaving = true;
	say("venus: step=%u cut off: %s\n", step, put_back() ? "put back" : "NOT PUT BACK");
}

void
hakios_venus_init(void)
{
	const struct hakios_board *b = hakios_board();
	uint32_t enable = 0, wanted = 0;
	thread_t thread;

	if (!PE_parse_boot_argn("venus", &enable, sizeof(enable)) || enable < 1 || enable > 2) {
		return;
	}
	for_programs = enable == 2;
	if (for_programs) {
		wanted = 3;                             /* (what it takes: board/venus_service.h) */
	} else if (!PE_parse_boot_argn("venus_step", &wanted, sizeof(wanted)) || wanted < 1 || wanted > VENUS_LAST_STEP) {
		return;
	}
	PE_parse_boot_argn("venus_pause", &pause_ms, sizeof(pause_ms));
	pause_ms = MIN(pause_ms, 10000u);
	if (!venus_layout(b)) {
		say("venus: step=%u refused: not the board, or not its layout\n", wanted);
		return;
	}
	for (uint64_t at = b->venus.memory; at < (uint64_t)b->venus.memory + b->venus.memory_size; at += PAGE_SIZE) {
		if (pmap_valid_page((ppnum_t)(at >> PAGE_SHIFT))) {
			say("venus: step=%u refused: the system has a page at %#llx of the unit's memory\n", wanted, (unsigned long long)at);
			return;
		}
	}
	if (wanted >= 2 && !firmware_find(b)) {
		say("venus: step=%u refused: %s\n", wanted, why);
		return;
	}
	cmd_db = (const struct cmd_db_header *)ml_io_map_unmappable(b->rpmh.cmd_db, b->rpmh.cmd_db_size, VM_WIMG_WCOMB);
	rsc = ml_io_map(b->rpmh.rsc, 0x10000);
	gcc.base = ml_io_map(b->clocks.gcc, 0x80000);
	videocc.base = ml_io_map(b->video.clocks, 0x1000);
	unit = ml_io_map(b->video.core, 0x100000);
	gcc.put = videocc.put = cc_put;
	if (cmd_db == NULL || rsc == 0 || gcc.base == 0 || videocc.base == 0 || unit == 0) {
		say("venus: step=%u refused: its registers cannot be mapped\n", wanted);
		return;
	}
	last_step = wanted;
	if (for_programs) {
		if (!service_init()) {
			say("venus: not for programs: %s\n", why);
		}
		return;
	}
	region.space = wanted >= 5 ? ENCODE_SPACE : (uint32_t)round_page(HFI_REGION_BYTES);
	steps_run = true;
	if (kernel_thread_start(steps_thread, NULL, &thread) != KERN_SUCCESS) {
		steps_run = false;
		say("venus: step=%u refused: no thread\n", wanted);
		return;
	}
	thread_set_thread_name(thread, "venus: the steps");
	thread_deallocate(thread);
}
