/*
 * A Wi-Fi radio at the end of a PCIe port (a QCA6390 on an SM8250's first one, as the Redmi K40 has it): the
 * port switched on, the link trained, the one device behind it given its window and its stream of the SMMU, and
 * all of it quieted again. Part of board/wifi.c (board/wifi_qca6390.h uses it); nothing here is for a port with
 * more than that one device on it, and the SoC's other ports (the modem is on one) are never looked at.
 *
 * Where the port's blocks are, and what of the global clock controller switches it, is the SoC file's pcie { };
 * the radio's pins are the board's wifi { }. The supplies are asked of RPMh by who uses this file.
 *
 * WHAT MUST NOT HAPPEN: a register of the port read or written while its power domain is off or its clocks
 * stand still is an access nobody answers. The bus hangs, the loader with it, and only a person at the phone
 * can end that. So pcie_dark() is asked first, every time: it reads the global clock controller, which always
 * answers, and says why the port would not. The device behind the link is a second such step: its registers
 * are reached only while pcie_linked() says the link is up. Once on, the clocks, the domain and the supplies
 * stay on until the phone restarts, also when the radio is off: a late access then finds somebody.
 *
 * pcie_quiet() is the way out, from any point of the way in: no more requests from the device, the device in
 * reset and its enable low, the link's training off, the port itself put through its reset. With `spin' (a
 * panic's way back to the loader: one processor, interrupts off) it touches the device's registers not at all;
 * its reset stops it as surely.
 *
 * Registers: Linux drivers/pci/controller/dwc/pcie-qcom.c (PARF), pcie-designware.h (the port's own),
 * drivers/phy/qualcomm/phy-qcom-qmp-pcie.c; the device's window and its power control: Linux ath11k's pci.c.
 * The order and the values are those of the iOS 16.5 port of the Redmi K40, whose file for this began as that
 * of JopangJovan's Mi 10 port (umi_pcie.c, from that phone's device tree and its register definitions).
 *
 * The file that includes this one has rd() and wr() (board/mmio.h), and says where the pins are mapped
 * (HAKIOS_TLMM, for board/tlmm.h).
 */
#ifndef HAKIOS_QCA6390_PCIE_H
#define HAKIOS_QCA6390_PCIE_H

#include <stdbool.h>
#include <stdint.h>

#include "board.h"
#include "kernel.h"
#include "log.h"
#include "pcie_phy_sm8250.h"
#include "time.h"
#include "gcc_votes.h"
#include "tlmm.h"

#define PCIE_BIT(n)             (1u << (n))
#define PCIE_NOBODY             0xffffffffu     /* what a read is answered with that reaches no device */

/* PARF: Qualcomm's part of the port */
#define PARF_SYS_CTRL           0x000
#define PARF_PHY_CTRL           0x040           /* bit 0: the PHY kept powered down */
#define PARF_MHI_CLOCK_RESET_CTRL 0x174         /* bit 4: BYPASS */
#define PARF_AXI_MSTR_WR_ADDR_HALT 0x1a8        /* bit 31 */
#define PARF_LTSSM              0x1b0           /* bit 8: the link's training on */
#define PARF_INT_ALL_MASK       0x22c
#define PARF_DBI_BASE_ADDR      0x350
#define PARF_SLV_ADDR_SPACE_SIZE 0x358
#define PARF_DEVICE_TYPE        0x1000          /* 4: a root complex */
#define PARF_BDF_TO_SID(n)      (0x2000 + 4 * (n))      /* 256 of them: which stream a device's requests are */
#define PARF_BDF_TO_SID_CFG     0x2c00          /* bit 0: the table passed by */
#define PARF_SIZE               0x3000

/* the port's own configuration space (DesignWare's) */
#define DBI_COMMAND             0x004
#define DBI_BUS_NUMBERS         0x018
#define DBI_MEMORY_WINDOW       0x020
#define DBI_DEVICE_CONTROL      0x078           /* [14:12] the longest read asked for; [31:16] status, cleared by writing 1 */
#define DBI_LINK                0x080           /* [31:16] status: [19:16] speed, [25:20] width, bit 29 the data link is up */
#define DBI_LINK_CONTROL_2      0x0a0           /* [3:0] the speed aimed at */
#define DBI_LANE_EQUALIZATION   0x154
#define DBI_LINK_WIDTH          0x80c           /* [12:8] lanes */
#define DBI_GEN3_RELATED        0x890
#define DBI_GEN3_EQ_CONTROL     0x8a8
#define DBI_MISC_CONTROL_1      0x8bc           /* bit 0: what is read-only can be written */
#define DBI_AUX_CLOCK_MHZ       0xb40
#define DBI_ELBI_STATUS         0xf28           /* bit 10: the physical link is up */
#define DBI_LINK_ACTIVE         PCIE_BIT(29)

#define PHY_STATUS              0x814           /* bit 6: not ready yet */

/* a window of the port's address translation */
#define ATU_TYPE                0x00            /* 0 memory, 4 configuration of a device on the next bus */
#define ATU_ENABLE              0x04            /* bit 31 */
#define ATU_FROM                0x08
#define ATU_TO                  0x10
#define ATU_TARGET              0x14
#define ATU_STRIDE              0x200

/* the device's configuration space */
#define DEVICE_COMMAND          0x04            /* bit 1 answers in its window, bit 2 may make requests, bit 10 no line interrupts */
#define DEVICE_BAR              0x10
#define DEVICE_CAPABILITIES     0x34
#define DEVICE_QCA6390          0x110117cbu     /* 17cb:1101 */
#define COMMAND_MEMORY          PCIE_BIT(1)
#define COMMAND_MASTER          PCIE_BIT(2)
#define COMMAND_NO_LINES        PCIE_BIT(10)
#define BAR_SIZE                0x100000u

/* the device's registers behind its window: the first 512K are the first of the chip's, the second 512K what this chooses */
#define RADIO_WINDOW_SELECT     0x310c          /* bit 30 on, [5:0] which 512K of the chip */
#define RADIO_WINDOW_ON         0x40000000u
#define RADIO_WINDOW_AT         0x80000u
#define RADIO_WLAON_WINDOW      0x3fu           /* the chip's 0x01f80000 */
#define RADIO_WLAON_POWER       0x31c           /* ... + 0x31c: WLAON_QFPROM_PWR_CTRL; bits 0 and 2 off: no shutdown, no fuse supply */

struct pcie_port {
	vm_offset_t gcc, parf, phy, dbi, atu, config, bar;
	bool mapped;
	bool guard;                     /* wifi_off_guard: GPIO first, never probe a retired endpoint */
	bool sealed;                    /* under qca_lock, reopened only by successful training */
	bool lost;                      /* sticky until another PERST and training */
	bool touched;                   /* something of the port was written: pcie_quiet() has work */
	bool enumerated;                /* the device has answered and has its window */
	bool master;                    /* the device may make requests */
	bool spin;                      /* on the way back to the loader: nothing sleeps */
	uint32_t msi;                   /* where its MSI capability is, once it is on; 0: off */
	uint32_t link;                  /* the link's status when it came up */
	uint32_t at, read;              /* the register a wait gave up at, and what it said */
};

static void
pcie_pause(const struct pcie_port *p, uint32_t us)
{
	if (p->spin || us < 1000) {
		spin_us(us);
	} else {
		sleep_us(us);
	}
}

/* Where everything is; nothing is touched. */
static bool
pcie_map(struct pcie_port *p)
{
	const struct hakios_board *b = hakios_board();

	if (p->mapped) {
		return true;
	}
	p->gcc = ml_io_map(b->clocks.gcc, 0xa0000);
	p->parf = ml_io_map(b->pcie.parf, PARF_SIZE);
	p->phy = ml_io_map(b->pcie.phy, 0x1000);
	p->dbi = ml_io_map(b->pcie.dbi, 0x1000);
	p->atu = ml_io_map(b->pcie.atu, 0x1000);
	p->config = ml_io_map(b->pcie.config, 0x1000);
	p->bar = ml_io_map(b->pcie.bar, BAR_SIZE);
	p->mapped = p->gcc != 0 && p->parf != 0 && p->phy != 0 && p->dbi != 0 && p->atu != 0 && p->config != 0 && p->bar != 0;
	return p->mapped;
}

/*
 * Whether the port's registers would answer: NULL, or why not. Its power domain has power, the two clocks they are
 * reached through run (one the hardware gates while idle reads as standing still: it is not relied on), and the port is
 * not held in its reset.
 * Reads the global clock controller only.
 */
static const char *
pcie_dark(const struct pcie_port *p)
{
	const struct hakios_board *b = hakios_board();
	uint32_t domain = rd(p->gcc + b->pcie.gdscr);

	if (domain == PCIE_NOBODY || !(domain & PCIE_BIT(31)) || (domain & 1)) {
		return "its power domain is off";
	}
	if ((rd(p->gcc + b->pcie.branch[1]) & PCIE_BIT(31)) || (rd(p->gcc + b->pcie.branch[3]) & PCIE_BIT(31))) {
		return "the clocks its registers are reached through stand still";
	}
	if (rd(p->gcc + b->pcie.reset) & 1) {
		return "it is held in reset";
	}
	return NULL;
}

/* Whether the device behind the port can be reached: the port answers and says its link is up. */
static bool
pcie_linked(const struct pcie_port *p)
{
	uint32_t link;

	if (!p->mapped || pcie_dark(p) != NULL) {
		return false;
	}
	if (p->guard) {
		uint32_t physical = rd(p->dbi + DBI_ELBI_STATUS);
		if (physical == PCIE_NOBODY || !(physical & PCIE_BIT(10))) return false;
	}
	link = rd(p->dbi + DBI_LINK);
	return link != PCIE_NOBODY && (link & DBI_LINK_ACTIVE) != 0;
}

/* Only the local controller can be polled without a live link.
 * The caller owns the port or holds qca_lock through the access.
 * A transient return of DLL active does not restore an enumeration. */
static bool
pcie_endpoint(struct pcie_port *p)
{
	if (p->sealed) return false;   /* no link test either, the controller may be going away */
	if (!p->lost && pcie_linked(p)) return true;
	p->lost = true;
	return false;
}

static uint32_t
pcie_ep_read(struct pcie_port *p, vm_offset_t address)
{
	return pcie_endpoint(p) ? rd(address) : PCIE_NOBODY;
}

static void
pcie_ep_write(struct pcie_port *p, vm_offset_t address, uint32_t value)
{
	if (pcie_endpoint(p)) wr(address, value);
}

/* A register's bits changed, the others kept. False: nobody answers there, and nothing was written. */
static bool
pcie_change(struct pcie_port *p, vm_offset_t at, uint32_t clear, uint32_t set)
{
	uint32_t was = rd(at);

	if (was == PCIE_NOBODY) {
		p->at = (uint32_t)at;
		p->read = was;
		return false;
	}
	wr(at, (was & ~clear) | set);
	return true;
}

/* the port's votes, in the word all our drivers vote in (board/gcc_votes.h) */
static bool
pcie_vote(struct pcie_port *p, vm_offset_t at, uint32_t set)
{
	if (rd(at) == PCIE_NOBODY) {
		p->at = (uint32_t)at;
		p->read = PCIE_NOBODY;
		return false;
	}
	hakios_gcc_votes_change(at, set, 0);
	return true;
}

static bool
pcie_wait(struct pcie_port *p, vm_offset_t at, uint32_t mask, uint32_t want, uint32_t us)
{
	for (uint32_t waited = 0;; waited += 10) {
		uint32_t value = rd(at);

		if (value != PCIE_NOBODY && (value & mask) == want) {
			return true;
		}
		if (value == PCIE_NOBODY || waited >= us) {
			p->at = (uint32_t)at;
			p->read = value;
			return false;
		}
		pcie_pause(p, 10);
	}
}

/* ---- pins --------------------------------------------------------------------------------------------- */

#define PIN_FIELDS              0x3ffu          /* pull, function, drive, output: what of a pin's configuration is ours */

/* An output at that level: the level first, so that the pin never drives the other one. */
static bool
pcie_drive(struct pcie_port *p, unsigned pin, bool high, uint32_t configuration)
{
	return pcie_change(p, GPIO_IO(pin), 2, high ? 2 : 0) && pcie_change(p, GPIO_CFG(pin), PIN_FIELDS, configuration | CFG_OUTPUT);
}

#define PIN_RESET               (PULL_DOWN | CFG_DRIVE_MA(2))           /* the link's reset (PERST), low: in reset */
#define PIN_ENABLE              (PULL_UP | CFG_DRIVE_MA(16))            /* the radio's enable */
#define PIN_CLOCK_REQUEST       (PULL_UP | CFG_FUNCTION(1))             /* CLKREQ, the port's own */
#define PIN_WAKE                PULL_UP                                 /* an input */

/* ---- the way in --------------------------------------------------------------------------------------- */

/* The crystal, undivided (19.2 MHz), as a clock's source. */
static bool
pcie_from_crystal(struct pcie_port *p, uint32_t rcg)
{
	return pcie_change(p, p->gcc + rcg + 4, 0x371f, 1) && pcie_change(p, p->gcc + rcg, 0, 1) && pcie_wait(p, p->gcc + rcg, 1, 0, 10000);
}

static bool
pcie_branch(struct pcie_port *p, uint32_t branch)
{
	return pcie_change(p, p->gcc + branch, 0, 1) && pcie_wait(p, p->gcc + branch, PCIE_BIT(31), 0, 10000);
}

/* The port's power domain and clocks on (but the PIPE clock, which the PHY makes), and its two resets given: only the
 * global clock controller is touched. */
static const char *
pcie_clocks(struct pcie_port *p)
{
	const struct hakios_board *b = hakios_board();
	uint32_t votes = 0;

	/* the domain: switched on by hand, neither collapsed nor left to the hardware */
	if (!pcie_change(p, p->gcc + b->pcie.gdscr, 7, 0)) {
		return "the clock controller does not answer";
	}
	pcie_pause(p, 1);
	if (!pcie_wait(p, p->gcc + b->pcie.gdscr, PCIE_BIT(31), PCIE_BIT(31), 10000)) {
		return "its power domain does not come on";
	}
	if (!pcie_from_crystal(p, b->pcie.aux_rcg) || !pcie_from_crystal(p, b->pcie.refgen_rcg)) {
		return "a clock's source does not take";
	}
	if (!pcie_branch(p, b->pcie.refclk_branch) || !pcie_branch(p, b->pcie.refgen_branch) || !pcie_branch(p, b->pcie.tbu_branch[0]) ||
	    !pcie_branch(p, b->pcie.tbu_branch[1])) {
		return "a clock does not come on";
	}
	/* (no memory kept powered; and the two clocks the registers are reached through not gated by the hardware: their "off"
	 * would then say only that the bus is idle, and pcie_dark() goes by it) */
	if (!pcie_change(p, p->gcc + b->pcie.branch[2], 0x6000, 0) || !pcie_change(p, p->gcc + b->pcie.branch[1], 0x6002, 0) ||
	    !pcie_change(p, p->gcc + b->pcie.branch[3], 2, 0) || !pcie_change(p, p->gcc + b->pcie.branch[5], 0x6000, 0)) {
		return "the clock controller does not answer";
	}
	for (unsigned i = 0; i < 5; i++) {
		votes |= PCIE_BIT(b->pcie.vote[i]);
	}
	if (!pcie_vote(p, p->gcc + b->pcie.vote_register, votes)) {
		return "the clock controller does not answer";
	}
	for (unsigned i = 0; i < 5; i++) {
		if (!pcie_wait(p, p->gcc + b->pcie.branch[i], PCIE_BIT(31), 0, 10000)) {
			return "a clock of the port does not come on";
		}
	}
	return NULL;
}

/* The port and its PHY through their resets, the clocks running: as after a restart of the phone, no link, no requests. */
static bool
pcie_reset_port(struct pcie_port *p)
{
	const uint32_t resets[2] = { hakios_board()->pcie.reset, hakios_board()->pcie.phy_reset };

	for (unsigned i = 0; i < 2; i++) {
		if (!pcie_change(p, p->gcc + resets[i], 0, 1)) {
			return false;
		}
		pcie_pause(p, 1000);
		if (!pcie_change(p, p->gcc + resets[i], 1, 0)) {
			return false;
		}
	}
	return true;
}

/* Addresses from `from' to `to' of the port's space, turned into requests of that type for `target' on. */
static bool
pcie_window(struct pcie_port *p, unsigned window, uint32_t type, uint32_t from, uint32_t to, uint32_t target)
{
	vm_offset_t at = p->atu + window * ATU_STRIDE;

	wr(at + ATU_ENABLE, 0);
	wr(at + ATU_TYPE, type);
	wr(at + ATU_FROM, from);
	wr(at + ATU_FROM + 4, 0);
	wr(at + ATU_TO, to);
	wr(at + ATU_TARGET, target);
	wr(at + ATU_TARGET + 4, 0);
	wr(at + ATU_ENABLE, PCIE_BIT(31));
	return pcie_wait(p, at + ATU_ENABLE, PCIE_BIT(31), PCIE_BIT(31), 1000);
}

/* Check the TLMM output latch AND GPIO mux/direction. This cannot tell
 * us the electrical level on a broken wire. No access to the port here. */
static bool
pcie_pin_low(unsigned pin)
{
	uint32_t cfg = rd(GPIO_CFG(pin));
	return cfg != PCIE_NOBODY && (cfg & (CFG_OUTPUT | CFG_FUNCTION(15))) == CFG_OUTPUT && !(rd(GPIO_IO(pin)) & 2);
}

static bool
pcie_low(struct pcie_port *p, unsigned pin, uint32_t configuration)
{
	return pcie_drive(p, pin, false, configuration) && pcie_pin_low(pin);
}

/*
 * Before the supplies are asked for: the device in reset. Pins only.
 */
static const char *
pcie_hold(struct pcie_port *p)
{
	const struct hakios_board *b = hakios_board();
	p->touched = true;
	p->lost = false;
	p->sealed = p->guard;
	if (p->guard) {
		/* A panic can leave both enables high and the old DLL status
		 * asserted. Give that case the full cold restart interval. */
		bool cold = !pcie_pin_low(b->wifi.perst) || !pcie_pin_low(b->wifi.enable);
		bool held = pcie_low(p, b->wifi.perst, PIN_RESET);
		pcie_pause(p, 1000);
		if (!pcie_low(p, b->wifi.enable, PIN_ENABLE) || !held) return "PERST or WLAN_EN not low";
		if (cold) pcie_pause(p, 100000);
		if (!pcie_pin_low(b->wifi.perst) || !pcie_pin_low(b->wifi.enable)) return "radio did not stay in reset";
		tell("wifi-start: PERST=low enable=low cold=%u guard=1\n", (unsigned)cold);
		return NULL;
	}
	if (!pcie_drive(p, hakios_board()->wifi.perst, false, PIN_RESET)) {
		return "the pin controller does not answer";
	}
	pcie_pause(p, 1000);
	return NULL;
}

/*
 * The link, with the radio's supplies on: the radio's enable high, the port's clocks, its PHY, the device out of reset,
 * the link trained at Gen2 on one lane (the phone's own rate). NULL when it is up, or what went wrong.
 */
static const char *
pcie_train(struct pcie_port *p)
{
	const struct hakios_board *b = hakios_board();
	const char *problem;
	uint32_t control;

	if (!pcie_change(p, GPIO_CFG(b->wifi.clkreq), PIN_FIELDS, PIN_CLOCK_REQUEST) ||
	    !pcie_change(p, GPIO_CFG(b->wifi.wake), PIN_FIELDS, PIN_WAKE) || !pcie_drive(p, b->wifi.enable, true, PIN_ENABLE)) {
		return "the pin controller does not answer";
	}
	pcie_pause(p, 1000);
	if ((problem = pcie_clocks(p)) != NULL) {
		return problem;
	}
	if (!pcie_reset_port(p)) {
		return "the port's reset does not answer";
	}
	if ((problem = pcie_dark(p)) != NULL) {
		return problem;                 /* (the first access to the port's own registers is the next line) */
	}
	wr(p->parf + PARF_DEVICE_TYPE, 4);
	if (!pcie_change(p, p->parf + PARF_PHY_CTRL, 1, 0)) {
		return "the port does not answer";
	}
	wr(p->parf + PARF_DBI_BASE_ADDR, 0);
	wr(p->parf + PARF_SYS_CTRL, 0x365e);
	if (!pcie_change(p, p->parf + PARF_MHI_CLOCK_RESET_CTRL, 0, PCIE_BIT(4))) {
		return "the port does not answer";
	}
	wr(p->parf + PARF_INT_ALL_MASK, 0);     /* (no interrupt of the port's: nobody takes one) */
	wr(p->parf + PARF_SLV_ADDR_SPACE_SIZE, 0x04000000);
	if (!pcie_change(p, p->parf + PARF_AXI_MSTR_WR_ADDR_HALT, 0, PCIE_BIT(31))) {
		return "the port does not answer";
	}
	for (unsigned i = 0; i < sizeof(pcie_phy_sm8250) / sizeof(pcie_phy_sm8250[0]); i++) {
		wr(p->phy + pcie_phy_sm8250[i].offset, pcie_phy_sm8250[i].value);
	}
	pcie_pause(p, 1000);
	/* the PIPE clock is the PHY's: it runs once the PHY is ready, so its own word is not waited for */
	if (!pcie_vote(p, p->gcc + b->pcie.vote_register, PCIE_BIT(b->pcie.vote[5]))) {
		return "the clock controller does not answer";
	}
	if (!pcie_wait(p, p->phy + PHY_STATUS, PCIE_BIT(6), 0, 100000)) {
		return "its PHY does not get ready";
	}
	pcie_pause(p, 10000);                   /* (dt: qcom,ep-latency, 10 ms) */
	if (!pcie_drive(p, b->wifi.perst, true, PIN_RESET)) {
		return "the pin controller does not answer";
	}
	pcie_pause(p, 1000);
	if (!pcie_change(p, p->dbi + DBI_LINK_WIDTH, 0x1f00, 0x100)) {
		return "the port does not answer";
	}
	wr(p->dbi + DBI_GEN3_EQ_CONTROL, 0x20);
	if (!pcie_change(p, p->dbi + DBI_GEN3_RELATED, 1, 0) || !pcie_change(p, p->dbi + DBI_MISC_CONTROL_1, 0, 1)) {
		return "the port does not answer";
	}
	wr(p->dbi + DBI_LANE_EQUALIZATION, 0x55555555);
	if (!pcie_change(p, p->dbi + DBI_MISC_CONTROL_1, 1, 0) || !pcie_change(p, p->dbi + DBI_LINK_CONTROL_2, 0xf, 2)) {
		return "the port does not answer";
	}
	/* (the control half only: the upper is status, cleared by what is written) */
	if ((control = rd(p->dbi + DBI_DEVICE_CONTROL)) == PCIE_NOBODY) {
		return "the port does not answer";
	}
	wr(p->dbi + DBI_DEVICE_CONTROL, (control & 0xffff) & ~0x7000u);
	if (!pcie_change(p, p->parf + PARF_LTSSM, 0, PCIE_BIT(8))) {
		return "the port does not answer";
	}
	if (!pcie_wait(p, p->dbi + DBI_ELBI_STATUS, PCIE_BIT(10), PCIE_BIT(10), 100000) ||
	    !pcie_wait(p, p->dbi + DBI_LINK, DBI_LINK_ACTIVE, DBI_LINK_ACTIVE, 100000)) {
		return "THE LINK DOES NOT COME UP";
	}
	p->link = rd(p->dbi + DBI_LINK);
	if (p->guard) {
		if (p->link == PCIE_NOBODY || !(p->link & DBI_LINK_ACTIVE) || !pcie_linked(p)) return "link fell during training";
		p->sealed = false;
		tell("wifi-start: PHY and DLL up, opening endpoint for enumeration\n");
	}
	return NULL;
}

/*
 * Who is there: the device behind the link is asked its name, and given its window of a megabyte. It may answer there
 * and make no request of its own, and no stream of the SMMU is its yet. NULL, or what went wrong.
 */
static const char *
pcie_find_radio(struct pcie_port *p)
{
	const struct hakios_board *b = hakios_board();
	uint32_t id = 0, command, bar;

	wr(p->dbi + DBI_BUS_NUMBERS, 0x00010100);       /* this port on bus 0, the device's bus 1, and none behind it */
	wr(p->dbi + DBI_MEMORY_WINDOW, (b->pcie.bar >> 16 & 0xfff0) | (b->pcie.bar & 0xfff00000));
	wr(p->dbi + DBI_AUX_CLOCK_MHZ, 0x14);
	if (!pcie_window(p, 0, 4, b->pcie.config, b->pcie.config + 0xfff, 0x01000000)) {
		return "the port's first window does not open";
	}
	for (unsigned ms = 0; ms < 1000 && (id = pcie_ep_read(p, p->config)) != DEVICE_QCA6390; ms++) {
		if (p->lost) {
			break;
		}
		pcie_pause(p, 1000);
	}
	p->at = b->pcie.config;
	p->read = id;
	if (id != DEVICE_QCA6390) {
		return "NOT A QCA6390 is behind the link";
	}
	command = pcie_ep_read(p, p->config + DEVICE_COMMAND);
	bar = pcie_ep_read(p, p->config + DEVICE_BAR);
	if (command == PCIE_NOBODY || bar == PCIE_NOBODY || (bar & 1) || ((bar >> 1) & 1)) {
		return "the radio does not say how its window is to be set";
	}
	pcie_ep_write(p, p->config + DEVICE_COMMAND, ((command & 0xffff) & ~7u) | COMMAND_NO_LINES);
	if (pcie_ep_read(p, p->config + DEVICE_COMMAND) & COMMAND_MASTER) {
		return "the radio does not let go of the bus";
	}
	/* the table of streams holds whatever it woke up with: emptied, so that no request of anybody's is taken for one */
	for (unsigned i = 0; i < 256; i++) {
		wr(p->parf + PARF_BDF_TO_SID(i), 0);
		if (rd(p->parf + PARF_BDF_TO_SID(i)) != 0) {
			return "the port's table of streams does not take what is written";
		}
	}
	pcie_ep_write(p, p->config + DEVICE_BAR, b->pcie.bar | (bar & 15));
	if ((bar & 6) == 4) {
		pcie_ep_write(p, p->config + DEVICE_BAR + 4, 0);
	}
	if (!pcie_window(p, 1, 0, b->pcie.bar, b->pcie.bar + BAR_SIZE - 1, b->pcie.bar)) {
		return "the port's second window does not open";
	}
	wr(p->dbi + DBI_COMMAND, COMMAND_MEMORY);
	pcie_ep_write(p, p->config + DEVICE_COMMAND, ((command & 0xffff) & ~7u) | COMMAND_MEMORY | COMMAND_NO_LINES);
	if ((pcie_ep_read(p, p->config + DEVICE_COMMAND) & 7) != COMMAND_MEMORY || (pcie_ep_read(p, p->config + DEVICE_BAR) & ~15u) != b->pcie.bar) {
		return "the radio does not take its window";
	}
	p->enumerated = true;
	return NULL;
}

/*
 * Two bits of the chip's always-on part off, as the vendor's driver has them before the first word to the firmware (dt:
 * qcom,set-wlaon-pwr-ctrl): the one that lets it shut itself down, and the supply that burns fuses. Reached through the
 * chip's movable window, which is put back.
 */
static const char *
pcie_radio_power(struct pcie_port *p)
{
	uint32_t window = pcie_ep_read(p, p->bar + RADIO_WINDOW_SELECT), power, now;
	const char *problem = "the radio's window does not move";

	if (window == PCIE_NOBODY || window == 0xdeadbeef) {
		return "the radio's registers do not answer";
	}
	pcie_ep_write(p, p->bar + RADIO_WINDOW_SELECT, RADIO_WINDOW_ON | RADIO_WLAON_WINDOW);
	if ((pcie_ep_read(p, p->bar + RADIO_WINDOW_SELECT) & (RADIO_WINDOW_ON | RADIO_WLAON_WINDOW)) == (RADIO_WINDOW_ON | RADIO_WLAON_WINDOW)) {
		power = pcie_ep_read(p, p->bar + RADIO_WINDOW_AT + RADIO_WLAON_POWER);
		problem = "the radio's power control does not answer";
		if (power != PCIE_NOBODY && power != 0xdeadbeef) {
			pcie_ep_write(p, p->bar + RADIO_WINDOW_AT + RADIO_WLAON_POWER, power & ~5u);
			now = pcie_ep_read(p, p->bar + RADIO_WINDOW_AT + RADIO_WLAON_POWER);
			problem = now == (power & ~5u) ? NULL : "the radio's power control does not take what is written";
		}
	}
	pcie_ep_write(p, p->bar + RADIO_WINDOW_SELECT, window);
	return problem;
}

/*
 * Where the radio raises an interrupt, and what it writes there for its first vector: into its MSI capability, for the 32
 * vectors it has; the first three (MHI's) not masked. Nothing is raised before it may make requests.
 */
static const char *
pcie_msi_on(struct pcie_port *p, uint64_t address, uint32_t data)
{
	uint32_t at = pcie_ep_read(p, p->config + DEVICE_CAPABILITIES) & 0xff;

	if ((address & 3) || data > 0xffff || (data & 31)) {
		return "no address a vector can be raised at";
	}
	for (unsigned i = 0; i < 48 && at >= 0x40 && at <= 0xfc && !(at & 3); i++) {
		uint32_t header = pcie_ep_read(p, p->config + at);

		if (header == PCIE_NOBODY) {
			break;
		}
		if ((header & 0xff) == 5) {
			bool wide = (header & PCIE_BIT(23)) != 0;
			uint32_t word = at + (wide ? 12 : 8), mask = word + 4;

			if (((header >> 17) & 7) < 5 || !(header & PCIE_BIT(24)) || (!wide && address > 0xffffffffu) || mask > 0xfc) {
				return "the radio's interrupts are not of the kind this knows";
			}
			pcie_ep_write(p, p->config + at, header & ~PCIE_BIT(16));
			pcie_ep_write(p, p->config + mask, 0xffffffffu);
			pcie_ep_write(p, p->config + at + 4, (uint32_t)address);
			if (wide) {
				pcie_ep_write(p, p->config + at + 8, (uint32_t)(address >> 32));
			}
			pcie_ep_write(p, p->config + word, data);
			pcie_ep_write(p, p->config + mask, 0xfffffff8u);
			pcie_ep_write(p, p->config + at, (header & ~(0x71u << 16)) | (0x51u << 16));
			p->msi = at;
			header = pcie_ep_read(p, p->config + at);
			return header != PCIE_NOBODY && (header & PCIE_BIT(16)) ? NULL : "the radio's interrupts do not come on";
		}
		at = (header >> 8) & 0xff;
	}
	return "the radio has no MSI capability";
}

/*
 * The radio may make requests from here on, and each is one of `stream' of the SMMU: the caller has given that stream a
 * context of its own first. The port finds a device's stream by a hash of its number (bus 1, device 0) in the table.
 */
static const char *
pcie_let_go(struct pcie_port *p, uint32_t stream)
{
	const uint8_t number[2] = { 1, 0 };
	uint32_t command, wanted = 0x01000000u | (stream & 0xff) << 8;
	uint8_t hash = 0;

	for (unsigned i = 0; i < 2; i++) {              /* (CRC-8, polynomial 0x07) */
		hash ^= number[i];
		for (unsigned b = 0; b < 8; b++) {
			hash = (uint8_t)(hash << 1 ^ (hash & 0x80 ? 7 : 0));
		}
	}
	if (!p->enumerated || p->master) {
		return "no radio was found";
	}
	wr(p->parf + PARF_BDF_TO_SID(hash), wanted);
	if (rd(p->parf + PARF_BDF_TO_SID(hash)) != wanted) {
		return "the port's table of streams does not take what is written";
	}
	/* (the table is passed by unless this is off, and the requests would then be of another stream) */
	if (!pcie_change(p, p->parf + PARF_BDF_TO_SID_CFG, 1, 0) || (rd(p->parf + PARF_BDF_TO_SID_CFG) & 1)) {
		return "the port passes its table of streams by";
	}
	command = pcie_ep_read(p, p->config + DEVICE_COMMAND);
	if (command == PCIE_NOBODY || (command & 7) != COMMAND_MEMORY) {
		return "the radio does not answer as it was left";
	}
	wr(p->dbi + DBI_COMMAND, COMMAND_MEMORY | COMMAND_MASTER);
	p->master = true;                               /* (set first: from here there is something to stop) */
	pcie_ep_write(p, p->config + DEVICE_COMMAND, (command & 0xffff) | COMMAND_MASTER);
	return (pcie_ep_read(p, p->config + DEVICE_COMMAND) & 7) == (COMMAND_MEMORY | COMMAND_MASTER) ? NULL :
	       "the radio does not take leave to make requests";
}

/* ---- the way out --------------------------------------------------------------------------------------- */

/*
 * The radio quieted, wherever the way in has got to: it makes no more requests, is held in reset and has its enable low;
 * the port's training is off and the port as its reset leaves it. The clocks, the domain and the supplies stay on (see the
 * top). The caller has ended what it had to say to the firmware before this, and takes the SMMU's context away after it.
 */
static void
pcie_quiet(struct pcie_port *p)
{
	const struct hakios_board *b = hakios_board();
	const char *dark;

	if (!p->touched || !p->mapped) {
		return;
	}
	if (p->guard && (p->spin || p->sealed)) {
		/* OFF and panic: no config, BAR, DBI or MHI handshake. Even
		 * local link status may still describe the previous endpoint.
		 * Stop DMA before returning its stream to the SMMU. */
		p->sealed = true;
		bool held = pcie_low(p, b->wifi.perst, PIN_RESET);
		pcie_pause(p, 1000);
		bool disabled = pcie_low(p, b->wifi.enable, PIN_ENABLE);
		hakios_barrier();
		tell("wifi-start: pins PERST_low=%u enable_low=%u panic=%u\n",
		    (unsigned)held, (unsigned)disabled, (unsigned)p->spin);
		/* PARF is local; only use it if the GCC says it is powered.
		 * A panic must not write clock or reset registers in the GCC. */
		if (pcie_dark(p) == NULL) (void)pcie_change(p, p->parf + PARF_LTSSM, PCIE_BIT(8), 0);
		if (!p->spin) (void)pcie_reset_port(p);
		goto quiet;
	}
	dark = pcie_dark(p);
	if (dark == NULL && !p->spin && p->enumerated && !p->lost) {
		uint32_t command = pcie_ep_read(p, p->config + DEVICE_COMMAND);

		if (p->msi != 0) {
			uint32_t msi = pcie_ep_read(p, p->config + p->msi);
			if (msi != PCIE_NOBODY) pcie_ep_write(p, p->config + p->msi, msi & ~PCIE_BIT(16));
		}
		if (command != PCIE_NOBODY) {
			pcie_ep_write(p, p->config + DEVICE_COMMAND, (command & 0xffff) & ~COMMAND_MASTER);
		}
	}
	if (dark == NULL) {
		wr(p->dbi + DBI_COMMAND, COMMAND_MEMORY);       /* (the port passes on no request of the device's any more) */
	}
	(void)pcie_drive(p, b->wifi.perst, false, PIN_RESET);
	pcie_pause(p, 1000);                            /* (its reset is there before anybody takes its memory away) */
	(void)pcie_drive(p, b->wifi.enable, false, PIN_ENABLE);
	if (dark == NULL) {
		(void)pcie_change(p, p->parf + PARF_LTSSM, PCIE_BIT(8), 0);
	}
	/* (always: a way in that ended inside this reset has left the port in it. Only the clock controller is written) */
	(void)pcie_reset_port(p);
quiet:
	p->sealed = p->guard;
	p->msi = 0;
	p->enumerated = p->master = p->touched = false;
}

#endif /* HAKIOS_QCA6390_PCIE_H */
