/*
 * The PCIe port an external modem hangs on (an SDX55 on an SM8250's third one, as the Redmi K40 has it): switched on, the
 * link trained, the modem behind it found, given its window, its interrupts' address and its stream of the SMMU, and all
 * of it taken back. Part of board/sdx55.c. Where the port's blocks are and what switches it is the SoC file's
 * pcie-modem { }; the modem's pins are the board's modem { }.
 *
 * board/qca6390_pcie.h does the same for the Wi-Fi radio's port, by the same registers (named there). This is code of its
 * own and not that one made to take either: the PHY is another, and a change there would be one to a radio that works. The
 * two share the source of the PHYs' reference clock, that clock's branch and the SMMU's two, and the PHYs' supplies: those
 * are switched on by whoever comes first, to the same values, and by nobody off.
 *
 * WHAT MUST NOT HAPPEN, as there: a register of the port touched while its power domain is off or its clocks stand still is
 * an access nobody answers, and the phone hangs. So `on' says when they may be: from the end of port_clocks() until
 * port_dark(). The modem behind the link (its configuration space and its window) is reached only in between, by the steps
 * that run while the link is up; port_quiet() never touches it.
 *
 * The order, the values and the waits are the 16.5 port's for this phone, whose modem comes up this way every day.
 */
#ifndef HAKIOS_SDX55_PCIE_H
#define HAKIOS_SDX55_PCIE_H

#include <stdbool.h>
#include <stdint.h>

#include "board.h"
#include "cache.h"
#include "gcc_votes.h"
#include "kernel.h"
#include "log.h"
#include "pcie_phy_sm8250_x2.h"
#include "time.h"
#include "tlmm.h"

#define BIT32(n)                (1u << (n))
#define NOBODY                  0xffffffffu     /* what a read is answered with that reaches nobody */
#define MODEM_SDX55             0x030617cbu     /* 17cb:0306 */
#define MODEM_BAR_SIZE          0x100000u       /* what of the modem's registers is mapped, and the window it is given */
#define PORT                    (hakios_board()->pcie_modem)
#define WIRED                   (hakios_board()->modem)
#define X2_PHY_STATUS           0xa14           /* bit 6: not ready yet (the one-lane PHY has it at 0x814) */

static struct {
	vm_offset_t gcc, parf, phy, dbi, atu, config, bar;
	bool on;                        /* the domain has power and the clocks run: the port's own registers answer */
	bool master;                    /* the modem may make requests */
	uint32_t bar_size;
	/* what of the clock controller was found otherwise, and is put back */
	uint32_t votes_added, gdsc_found, refclk_found;
	bool switched;
} port;

static void rest_us(uint32_t us);       /* (board/sdx55.c: slept, or spun on the way back to the loader) */
static int say(const char *format, ...) __printflike(1, 2);

/* ---- registers: every write has reached its device before anything after it ------------------------------ */

static uint32_t
get32(vm_offset_t at)
{
	uint32_t value = rd(at);

	hakios_barrier();
	return value;
}

static void
put32(vm_offset_t at, uint32_t value)
{
	hakios_barrier();
	wr(at, value);
	hakios_barrier();
}

static void
change32(vm_offset_t at, uint32_t clear, uint32_t set)
{
	put32(at, (get32(at) & ~clear) | set);
}

static bool
wait32(vm_offset_t at, uint32_t mask, uint32_t want, uint32_t us, const char *what)
{
	uint32_t value = 0;

	for (uint32_t waited = 0; waited < us; waited += 10) {
		value = get32(at);
		if (value != NOBODY && (value & mask) == want) {
			return true;
		}
		rest_us(10);
	}
	say("mdm: %s: not within %u us (it reads %#x)\n", what, us, value);
	return false;
}

/* ---- pins ---------------------------------------------------------------------------------------------- */

#define PIN_OURS                0x3ffu          /* pull, function, drive, output: what of a pin's configuration is written */

/* an output at that level: the level first, so that the pin never drives the other one */
static void
pin_drive(unsigned pin, bool high, uint32_t pull)
{
	change32(GPIO_IO(pin), 2, high ? 2 : 0);
	change32(GPIO_CFG(pin), PIN_OURS, pull | CFG_OUTPUT);
}

static void
pin_input(unsigned pin, uint32_t configuration)
{
	change32(GPIO_CFG(pin), PIN_OURS, configuration);
}

static bool
pin_high(unsigned pin)
{
	return (get32(GPIO_IO(pin)) & 1) != 0;
}

/* the modem's reset on the link (PERST), low: in reset */
static void
modem_reset(bool held)
{
	pin_drive(WIRED.perst, !held, PULL_DOWN);
}

/* ---- the port ------------------------------------------------------------------------------------------- */

static bool
port_map(void)
{
	const struct hakios_board *b = hakios_board();

	port.gcc = ml_io_map(b->clocks.gcc, 0xa0000);
	port.parf = ml_io_map(PORT.parf, 0x3000);
	port.phy = ml_io_map(PORT.phy, 0x2000);
	port.dbi = ml_io_map(PORT.dbi, 0x1000);
	port.atu = ml_io_map(PORT.atu, 0x1000);
	port.config = ml_io_map(PORT.config, 0x1000);
	port.bar = ml_io_map(PORT.bar, MODEM_BAR_SIZE);
	return port.gcc && port.parf && port.phy && port.dbi && port.atu && port.config && port.bar;
}

/* the crystal, undivided (19.2 MHz), as a clock's source */
static bool
from_crystal(uint32_t rcg)
{
	change32(port.gcc + rcg + 4, 0x371f, 1);
	change32(port.gcc + rcg, 0, 1);
	return wait32(port.gcc + rcg, 1, 0, 10000, "a clock's source");
}

static bool
branch_on(uint32_t branch)
{
	change32(port.gcc + branch, 0, 1);
	return wait32(port.gcc + branch, BIT32(31), 0, 10000, "a clock's branch");
}

static void
port_votes(uint32_t set, uint32_t clear)
{
	hakios_barrier();
	hakios_gcc_votes_change(port.gcc + PORT.vote_register, set, clear);
	hakios_barrier();
}

/* The port's power domain and its clocks, but the PIPE clock, which its PHY makes; then the port and the PHY through their
 * resets. The clock controller alone is touched. */
static bool
port_clocks(void)
{
	uint32_t votes = 0, resets[2] = { PORT.reset, PORT.phy_reset };

	if (!port.switched) {
		port.gdsc_found = get32(port.gcc + PORT.gdscr) & 7;
		port.refclk_found = get32(port.gcc + PORT.refclk_branch) & 1;
		port.switched = true;
	}
	change32(port.gcc + PORT.gdscr, 7, 0);          /* on, neither collapsed nor left to the hardware */
	rest_us(1);
	if (!wait32(port.gcc + PORT.gdscr, BIT32(31), BIT32(31), 10000, "the port's power domain") || !from_crystal(PORT.aux_rcg) ||
	    !from_crystal(PORT.refgen_rcg)) {
		return false;
	}
	/* the modem's reference clock, the PHY's, the SMMU's two for the port */
	if (!branch_on(PORT.refclk_branch) || !branch_on(PORT.refgen_branch) || !branch_on(PORT.tbu_branch[0]) || !branch_on(PORT.tbu_branch[1])) {
		return false;
	}
	/* (no memory kept powered in the AXI and PIPE clocks' blocks, and the two the registers are reached through not gated) */
	change32(port.gcc + PORT.branch[2], 0x6000, 0);
	change32(port.gcc + PORT.branch[1], 0x6002, 0);
	change32(port.gcc + PORT.branch[3], BIT32(1), 0);
	change32(port.gcc + PORT.branch[5], 0x6000, 0);
	for (unsigned i = 0; i < 5; i++) {
		votes |= BIT32(PORT.vote[i]);
	}
	port.votes_added |= votes & ~get32(port.gcc + PORT.vote_register);
	port_votes(votes, 0);
	for (unsigned i = 0; i < 5; i++) {
		if (!wait32(port.gcc + PORT.branch[i], BIT32(31), 0, 10000, "a clock of the port")) {
			return false;
		}
	}
	for (unsigned i = 0; i < 2; i++) {
		change32(port.gcc + resets[i], 0, 1);
		rest_us(1000);
		change32(port.gcc + resets[i], 1, 0);
	}
	port.on = true;
	return true;
}

/* Addresses from `from' to `to' of the port's space, turned into requests of that type for `target' on. */
static bool
port_window(unsigned index, uint32_t type, uint32_t from, uint32_t to, uint32_t target)
{
	vm_offset_t at = port.atu + index * 0x200;

	put32(at + 0x04, 0);
	put32(at + 0x00, type);
	put32(at + 0x08, from);
	put32(at + 0x0c, 0);
	put32(at + 0x10, to);
	put32(at + 0x14, target);
	put32(at + 0x18, 0);
	put32(at + 0x04, BIT32(31));
	return wait32(at + 0x04, BIT32(31), BIT32(31), 1000, "a window of the port's");
}

/* The port and its PHY set up from scratch, the modem out of reset, the link trained at Gen2. The supplies are on. */
static bool
port_train(void)
{
	pin_input(WIRED.clkreq, PULL_UP | CFG_FUNCTION(1));     /* the port's own clock request */
	pin_input(WIRED.wake, PULL_UP);
	if (!port_clocks()) {
		return false;
	}
	/* (as after its reset, whatever a kernel before this one had it do: the training off, the PIPE clock off) */
	change32(port.parf + 0x1b0, BIT32(8), 0);
	port_votes(0, BIT32(PORT.vote[5]));
	put32(port.parf + 0x1000, 4);                           /* a root complex */
	change32(port.parf + 0x40, 1, 0);                       /* its PHY not kept powered down */
	put32(port.parf + 0x350, 0);
	put32(port.parf, 0x365e);
	change32(port.parf + 0x174, 0, BIT32(4));
	put32(port.parf + 0x22c, 0);                            /* no interrupt of the port's */
	put32(port.parf + 0x358, 0x04000000);
	change32(port.parf + 0x1a8, 0, BIT32(31));
	for (unsigned i = 0; i < sizeof(pcie_phy_sm8250_x2) / sizeof(pcie_phy_sm8250_x2[0]); i++) {
		put32(port.phy + pcie_phy_sm8250_x2[i].offset, pcie_phy_sm8250_x2[i].value);
	}
	rest_us(1000);
	port_votes(BIT32(PORT.vote[5]), 0);
	port.votes_added |= BIT32(PORT.vote[5]);
	if (!wait32(port.phy + X2_PHY_STATUS, BIT32(6), 0, 100000, "the port's PHY")) {
		return false;
	}
	say("mdm: 3: the port's domain and clocks are on, its PHY is ready (%#x)\n", get32(port.phy + X2_PHY_STATUS));
	rest_us(10000);                                         /* (dt: qcom,ep-latency, 10 ms) */
	modem_reset(false);
	rest_us(1000);
	change32(port.dbi + 0x80c, 0x1f00, 0x100);
	put32(port.dbi + 0x8a8, 0x20);
	change32(port.dbi + 0x890, BIT32(0), 0);
	change32(port.dbi + 0x8bc, 0, BIT32(0));
	put32(port.dbi + 0x154, 0x55555555);
	change32(port.dbi + 0x8bc, BIT32(0), 0);
	change32(port.dbi + 0xa0, 0xf, 2);                      /* Gen2 is aimed at: enough for this, and what has run */
	put32(port.dbi + 0x78, (get32(port.dbi + 0x78) & 0xffff) & ~0x7000u);   /* (the control half: the other is cleared by writing it) */
	change32(port.parf + 0x1b0, 0, BIT32(8));                 /* the training on */
	if (!wait32(port.dbi + 0xf28, BIT32(10), BIT32(10), 100000, "the link") ||
	    !wait32(port.dbi + 0x80, BIT32(29), BIT32(29), 100000, "the data link")) {
		say("mdm: 3: THE LINK DOES NOT COME UP: its status %#x, the training's state %#x\n", get32(port.dbi + 0x80), get32(port.parf + 0x24));
		return false;
	}
	return true;
}

/* Who is behind the link: an SDX55, asked its name and given its window. It answers there and makes no request of its own. */
static bool
port_find_modem(void)
{
	uint32_t id = 0, command, bar, size, second;

	put32(port.dbi + 0x18, 0x00010100);             /* this port on bus 0, the modem's bus 1, none behind it */
	put32(port.dbi + 0x20, (PORT.bar >> 16 & 0xfff0) | (PORT.bar & 0xfff00000));
	put32(port.dbi + 0xb40, 0x14);
	if (!port_window(0, 4, PORT.config, PORT.config + 0xfff, 0x01000000)) {
		return false;
	}
	for (unsigned ms = 0; ms < 1000 && (get32(port.dbi + 0x80) & BIT32(29)) && (id = get32(port.config)) != MODEM_SDX55; ms++) {
		rest_us(1000);
	}
	say("mdm: 3: behind the link is %04x:%04x%s\n", id & 0xffff, id >> 16, id == MODEM_SDX55 ? ": THE SDX55" : ", NOT AN SDX55");
	if (id != MODEM_SDX55) {
		return false;
	}
	command = get32(port.config + 0x04);
	bar = get32(port.config + 0x10);
	put32(port.config + 0x04, ((command & 0xffff) & ~7u) | BIT32(10));        /* it answers nowhere, asks nobody, no line interrupts */
	put32(port.config + 0x10, NOBODY);                                      /* its window's size, the usual way */
	size = ~(get32(port.config + 0x10) & ~15u) + 1;
	port.bar_size = size > MODEM_BAR_SIZE ? MODEM_BAR_SIZE : size;
	if (bar == NOBODY || (bar & 1) || port.bar_size < 0x1000) {
		say("mdm: 3: its window is not an SDX55's: %#x, %u bytes\n", bar, size);
		return false;
	}
	/* (the port's table of streams holds whatever it woke up with: emptied while the modem can ask for nothing) */
	for (unsigned i = 0; i < 256; i++) {
		put32(port.parf + 0x2000 + 4 * i, 0);
	}
	put32(port.config + 0x10, PORT.bar | (bar & 15));
	if ((bar & 6) == 4) {
		put32(port.config + 0x14, 0);
		/* its second window, a page, right after the first, as Android places it; nothing here uses it */
		second = get32(port.config + 0x18);
		put32(port.config + 0x18, NOBODY);
		size = ~(get32(port.config + 0x18) & ~15u) + 1;
		if (size != 0 && size <= 0x1000) {
			put32(port.config + 0x18, (PORT.bar + 0x1000) | (second & 15));
			if ((second & 6) == 4) {
				put32(port.config + 0x1c, 0);
			}
		} else {
			put32(port.config + 0x18, second);
		}
	}
	if (!port_window(1, 0, PORT.bar, PORT.bar + MODEM_BAR_SIZE - 1, PORT.bar)) {
		return false;
	}
	put32(port.dbi + 0x04, 2);                                              /* the port: memory, and no requests passed up */
	put32(port.config + 0x04, ((command & 0xffff) & ~7u) | 2 | BIT32(10));    /* the modem: it answers in its window */
	return true;
}

/*
 * The modem's requests, and only they, are `stream' of the SMMU from here on: the port finds the stream by a hash of who asks
 * (bus 1, device 0) in its table. The caller has given that stream a context of its own.
 */
static bool
port_route(uint32_t stream)
{
	static const uint8_t number[2] = { 1, 0 };
	uint32_t entry = 0x01000000u | (stream & 0xff) << 8, found;
	uint8_t hash = 0;

	for (unsigned i = 0; i < 2; i++) {              /* (CRC-8, polynomial 0x07) */
		hash ^= number[i];
		for (unsigned b = 0; b < 8; b++) {
			hash = (uint8_t)((hash << 1) ^ ((hash & 0x80) ? 7 : 0));
		}
	}
	found = get32(port.parf + 0x2000 + 4u * hash);
	if (found != 0 && found != entry) {
		say("mdm: 4: the port's table of streams has %#x where the modem's entry goes\n", found);
		return false;
	}
	put32(port.parf + 0x2000 + 4u * hash, entry);
	change32(port.parf + 0x2c00, 1, 0);             /* (the table is passed by while this is set) */
	if (get32(port.parf + 0x2000 + 4u * hash) != entry || (get32(port.parf + 0x2c00) & 1)) {
		say("mdm: 4: the port's table of streams does not take what is written\n");
		return false;
	}
	return true;
}

/* The modem may make requests from here on. */
static bool
port_let_go(void)
{
	uint32_t command = get32(port.config + 0x04);

	if (command == NOBODY || (command & 7) != 2) {
		say("mdm: 4: the modem does not answer as it was left (command %#x)\n", command);
		return false;
	}
	port.master = true;                             /* (first: from here there is something to stop) */
	put32(port.dbi + 0x04, 6);
	put32(port.config + 0x04, (command & 0xffff) | 4);
	command = get32(port.config + 0x04);
	if (command == NOBODY || (command & 7) != 6) {
		say("mdm: 4: the modem does not take leave to make requests (command %#x)\n", command);
		return false;
	}
	return true;
}

/*
 * Where the modem raises an interrupt and what it writes there for its first vector, into its MSI capability, with every
 * vector it offers. Nobody takes them here -- the driver looks --, but its boot ROM refuses the first program (error
 * 0xef0e0003) when it cannot raise one: on before that.
 */
static bool
port_msi(uint64_t address, uint32_t data)
{
	uint32_t at = get32(port.config + 0x34) & 0xfc;

	for (unsigned n = 0; at >= 0x40 && at < 0xf0 && n < 32; n++) {
		uint32_t head = get32(port.config + at);

		if (head == NOBODY) {
			break;
		}
		if ((head & 0xff) == 0x05) {
			uint32_t control = head >> 16, on = (control & ~0x70u) | (control >> 1 & 7u) << 4 | 1u;
			bool wide = (control & 0x80) != 0;

			put32(port.config + at + 4, (uint32_t)address);
			if (wide) {
				put32(port.config + at + 8, (uint32_t)(address >> 32));
			}
			put32(port.config + at + (wide ? 12 : 8), data);
			put32(port.config + at, (head & 0xffffu) | on << 16);
			control = get32(port.config + at) >> 16;
			say("mdm: 4: the modem's interrupts are on (control %#x, %u vectors): it writes %u at %#llx\n", control, 1u << (control >> 4 & 7),
			    data, (unsigned long long)address);
			return (control & 1) != 0;
		}
		at = (head >> 8) & 0xfc;
	}
	say("mdm: 4: THE MODEM HAS NO MSI CAPABILITY: its boot ROM would refuse its program\n");
	return false;
}

/* What the link's two ends have recorded of errors: for a step that failed while the link was up. Reads only. */
static void
port_errors(void)
{
	if (!port.on) {
		return;
	}
	say("mdm: the port: link %#x, training %#x, command and status %#x, its device status %#x; the modem's command and status %#x\n",
	    get32(port.dbi + 0x80), get32(port.parf + 0x24), get32(port.dbi + 0x04), get32(port.dbi + 0x78),
	    (get32(port.dbi + 0x80) & BIT32(29)) ? get32(port.config + 0x04) : NOBODY);
}

/*
 * The modem stopped, however far it had come: none of its requests is passed on, the training off, itself in reset. After
 * this it reaches no memory; the SMMU's context is the caller's to take away next. The modem's registers are not touched, no
 * lock is taken: also for the way back to the loader.
 */
static void
port_quiet(bool leaving)
{
	if (port.on && port.master) {
		put32(port.dbi + 0x04, 2);
	}
	if (port.on) {
		change32(port.parf + 0x1b0, BIT32(8), 0);
	}
	pin_drive(WIRED.status_out, false, PULL_NONE);
	modem_reset(true);
	rest_us(1000);                                  /* (its reset is there before anybody takes its memory away) */
	if (port.on && !leaving) {
		port_votes(0, BIT32(PORT.vote[5]));
		port.votes_added &= ~BIT32(PORT.vote[5]);
	}
	port.master = false;
}

/* The port's clocks and its power domain as they were found (what it shares with the Wi-Fi's stays on: see the top). The last
 * thing done to it. */
static void
port_dark(void)
{
	if (!port.switched) {
		return;
	}
	port.on = false;
	port_votes(0, port.votes_added);
	port.votes_added = 0;
	if (port.refclk_found == 0) {
		change32(port.gcc + PORT.refclk_branch, 1, 0);
	}
	change32(port.gcc + PORT.gdscr, 7, port.gdsc_found);
	port.switched = false;
}

#endif /* HAKIOS_SDX55_PCIE_H */