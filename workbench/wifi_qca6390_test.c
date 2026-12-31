/*
 * A Wi-Fi radio behind a PCIe port, brought up and taken down by the kernel's own driver (drivers/board/wifi.c with
 * board/wifi_qca6390.h, board/qca6390_pcie.h and board/mhi.h, compiled as they are), against a model of everything on the
 * way: the port's switches in the clock controller, the pins, RPMh with the supplies, the port and its PHY, the link, the
 * SMMU with the driver's own page tables, and the radio -- its configuration space, its boot ROM, MHI with its rings in
 * memory, and the first of QRTR's words. On a test phone wired otherwise than the one phone that has the radio.
 *
 * The model is strict where the hardware is: a register of the port reached while its power domain or clocks are off, or one
 * of the radio's while the link is down, is an access that hangs the bus (`hung'), and no scenario may have one; the radio
 * reaches memory only through the port's table of streams, a match register and a context that is on, where a page of the
 * driver's tables says so, and only while it may be on the bus. What a stop must leave is the same everywhere (quieted()):
 * the radio off the bus and in reset, its enable low, the port's training off, the SMMU as it was found.
 *
 * The driver above (kernel/lx, ath11k) is played by the test: hakios_lx_start() is a function of each scenario's.
 *
 *   wifi_qca6390_test SCENARIO      one scenario a process: the driver keeps its state in statics
 */
#include <sys/wait.h>
#include <unistd.h>

#include "fakekernel.h"
#include "board/board.h"
/* (two of the models' names are the driver's for things of its own) */
#define image           cmd_db_bytes
#include "cmd_db_image.h"
static struct cmd_db_header *const made_up_db = DB;
#undef image
#define rsc             rpmh_model
#include "rsc_model.h"
#undef rsc
#include "tlmm_model.h"

extern char log_text[];

/* ---- the made-up SoC's blocks (workbench/devices/phone-i2c) ----------------------------------------------- */

#define GCC_AT          0x02100000u
#define GCC_BYTES       0xa0000u
#define TLMM_AT         0x03400000u
#define RSC_AT          0x1a200000u
#define CMD_DB_AT       0x85fe0000u
#define SMMU_AT         0x16000000u
#define SMMU_BYTES      0x100000u
#define CONTEXT_AT(n)   (SMMU_AT + (128u + (n)) * 0x1000u)
#define PARF_AT         0x02c00000u
#define PHY_AT          0x02c06000u
#define DBI_AT          0x50000000u
#define ATU_AT          0x50001000u
#define CONFIG_AT       0x50100000u
#define BAR_AT          0x50400000u
#define STREAM          0x1d03u
#define PIN_ENABLE_AT   100
#define PIN_PERST_AT    101
#define NOBODY          0xffffffffu

static uint32_t gcc_regs[GCC_BYTES / 4], smmu_regs[SMMU_BYTES / 4], parf[0x3000 / 4], phy[0x1000 / 4], dbi[0x1000 / 4], atu[0x1000 / 4];
static pthread_mutex_t bus_mutex;               /* one access at a time, whoever makes it: a recursive one */

/* what a scenario breaks */
static struct {
	bool domain_dead, clock_dead, phy_dead, link_dead, other_device, no_msi;
	bool sbl_refused, sbl_error, never_ready, m0_error, amss_refused, amss_silent, amss_crashes;
	unsigned late_ee, premature, ignore_starts, drop_command, late_m0, stale_event;
	bool suppress_ee, need_bells, stale_bhie;
	unsigned fresh_bells;
	bool commands_silent, commands_refused, no_service, silent;
	unsigned drop_reset;                    /* lose the link at RESET (1) or after a busy reply (2) */
	bool sticky_reset;                      /* MHI's reset is never answered */
	bool holds_messages;                    /* it takes no message of ours */
	bool table_of_junk;                     /* out of its reset the port's table of streams holds something, and is passed by */
	int restarts_that_fail;                 /* that many starts of the firmware after the first give up */
} wrong;

/* what the model counts */
static unsigned hung, port_writes, any_writes, refused_dma, scribbled;
/* An endpoint can disappear before the root's link status catches up.
 * Count every attempt, even reads, from the last outgoing bell onward. */
static bool cut_on_off, stale_link, panic_check, stale_boot, stuck_perst;
static unsigned late_io, panic_io, disabled_before_start, early_access;
static bool cut_at_sctlr;

static void
audit_access(vm_offset_t at)
{
	bool ep = (at >= CONFIG_AT && at < CONFIG_AT + 0x1000) || (at >= BAR_AT && at < BAR_AT + 0x100000);
	if (stale_link && ep) late_io++;
	if (panic_check && (ep || (at >= DBI_AT && at < DBI_AT + 0x1000))) panic_io++;
	if (stale_boot && !disabled_before_start && (ep || (at >= RSC_AT && at < RSC_AT + 0x10000))) early_access++;
}
static uint32_t last_stray;                     /* the address of the last access that hung */
static unsigned amss_starts, sbl_starts, mhi_resets, hellos, frames_in;
static uint32_t writes_to_go;                   /* the panic scenarios: a panic at that many writes from now; 0: none */
static void (*panic_now)(void);

static uint32_t *
smmu_reg(uint32_t address)
{
	return &smmu_regs[(address - SMMU_AT) / 4];
}

/* ---- power, clocks, pins ---------------------------------------------------------------------------------- */

#define GCC(offset)     gcc_regs[(offset) / 4]
#define P               (hakios_board()->pcie)

static bool
branch_on(uint32_t offset)
{
	return (GCC(offset) & 1) != 0;
}

static bool
voted_on(unsigned i)
{
	return !wrong.clock_dead && (GCC(P.vote_register) & 1u << P.vote[i]) != 0;
}

static bool
domain_on(void)
{
	return !(GCC(P.gdscr) & 1) && !wrong.domain_dead;
}

static uint32_t
gcc_rd(uint32_t offset)
{
	uint32_t value = GCC(offset);

	if (offset == P.gdscr) {
		return domain_on() ? value | 1u << 31 : value & ~(1u << 31);
	}
	if (offset == P.refclk_branch || offset == P.refgen_branch || offset == P.tbu_branch[0] || offset == P.tbu_branch[1]) {
		return branch_on(offset) ? value & ~(1u << 31) : value | 1u << 31;
	}
	for (unsigned i = 0; i < 6; i++) {
		if (offset == P.branch[i]) {
			return voted_on(i) && domain_on() ? value & ~(1u << 31) : value | 1u << 31;
		}
	}
	return value;
}

static bool
rails_on(void)
{
	const struct hakios_board *b = hakios_board();
	unsigned on = 0;

	for (unsigned i = 0; i < b->wifi.rail_count; i++) {
		uint32_t address = hakios_cmd_db_address(made_up_db, SIZE, b->wifi.rail[i]);

		for (unsigned s = 0; s < rpmh_model.sends; s++) {
			on += rpmh_model.sent[s].address == address + 4 && rpmh_model.sent[s].data == 1;
		}
	}
	return on >= b->wifi.rail_count;
}

static bool
pin_high(unsigned pin)
{
	return (model.cfg[pin] & 1u << 9) && (model.io[pin] & 2);
}

/* the port's registers answer: in its power domain, with the clocks they are reached through */
static bool
port_answers(void)
{
	return domain_on() && voted_on(1) && voted_on(3) && !(GCC(P.reset) & 1);
}

/* ---- the radio ---------------------------------------------------------------------------------------------- */

static struct {
	bool out_of_reset;
	uint32_t config[0x100 / 4];
	uint32_t regs[0x1000 / 4];              /* its first page: MHI */
	uint32_t window[2];                     /* the power control behind its movable window, and what it was written */
	uint32_t environment;
	uint32_t command_read, event_write[3], out_read, in_read;
	uint32_t out_bell, in_bell;
	bool out_open, in_open;
	uint8_t log[64][64];                    /* the first bytes of the frames it was sent */
	uint32_t lengths[64];
	unsigned frames;
} radio;

#define REG(offset)     radio.regs[(offset) / 4]
#define BHI_AT          0x100u
#define BHIE_AT         0x224u
#define CHANNEL_BELLS   0x300u
#define EVENT_BELLS     0x700u
#define MSI_AT          0x50u

static void radio_reset(void);
static void radio_event(unsigned ring, uint64_t pointer, uint32_t dword0, uint32_t dword1);

/* the link: up while everything it needs is there */
static bool
link_up(void)
{
	return !wrong.link_dead && port_answers() && (parf[0x1b0 / 4] & 1u << 8) && radio.out_of_reset && rails_on() &&
	       branch_on(P.refclk_branch) && branch_on(P.refgen_branch) && voted_on(5) && !(GCC(P.phy_reset) & 1) && phy[0x844 / 4] == 3;
}

/* the pins and the port's reset, looked at after each write: what they do to the radio */
static void
settle(void)
{
	bool out = pin_high(PIN_ENABLE_AT) && pin_high(PIN_PERST_AT);

	if (radio.out_of_reset && !out) {
		radio_reset();
	}
	radio.out_of_reset = out;
	if (GCC(P.reset) & 1) {
		memset(parf, 0, sizeof(parf));
		if (wrong.table_of_junk) {
			memset(&parf[0x2000 / 4], 0x5a, 256 * 4);
			parf[0x2c00 / 4] = 1;
		}
		memset(dbi, 0, sizeof(dbi));
		memset(atu, 0, sizeof(atu));
	}
	if (GCC(P.phy_reset) & 1) {
		memset(phy, 0, sizeof(phy));
	}
}

static void
radio_reset(void)
{
	unsigned frames = radio.frames;
	uint8_t log[64][64];
	uint32_t lengths[64];

	memcpy(log, radio.log, sizeof(log));
	memcpy(lengths, radio.lengths, sizeof(lengths));
	memset(&radio, 0, sizeof(radio));
	radio.frames = frames;
	memcpy(radio.log, log, sizeof(log));
	memcpy(radio.lengths, lengths, sizeof(lengths));
	radio.config[0] = wrong.other_device ? 0x110317cb : 0x110117cb;
	radio.config[1] = 0x00100000;
	radio.config[0x10 / 4] = 0x00000004;            /* a window of 64-bit addresses */
	radio.config[0x34 / 4] = 0x40;
	radio.config[0x40 / 4] = 0x00005001;            /* power management, then: */
	radio.config[MSI_AT / 4] = wrong.no_msi ? 0x00000010 : 0x018a0005;      /* MSI: 32 vectors, 64-bit, each to be masked */
	REG(0x00) = 0x100;
	REG(0x08) = 0xdeadbeef;
	REG(0x10) = 0x00800080;
	REG(0x18) = CHANNEL_BELLS;
	REG(0x20) = EVENT_BELLS;
	REG(0x28) = BHI_AT;
	REG(0x2c) = BHIE_AT;
	REG(BHI_AT + 4) = 1;
	if (wrong.stale_bhie && amss_starts) REG(BHIE_AT + 0x44) = 0x80000002;
	radio.window[0] = 6;
}

/* An address of the radio's, as memory of ours: NULL where it may not go. The way the hardware takes it. */
static uint8_t *
dma(uint64_t address, uint64_t size)
{
	uint8_t hash = 0;
	const uint8_t number[2] = { 1, 0 };
	uint32_t stream, context = ~0u;
	const uint64_t *root;
	uint8_t *first = NULL;

	if (!link_up() || !(radio.config[1] & 4) || !(dbi[1] & 4)) {
		refused_dma++;
		return NULL;
	}
	for (unsigned i = 0; i < 2; i++) {
		hash ^= number[i];
		for (unsigned b = 0; b < 8; b++) {
			hash = (uint8_t)(hash << 1 ^ (hash & 0x80 ? 7 : 0));
		}
	}
	/* (the entry: the number, then the stream's low byte; passed by, every request is stream 0x1d00's) */
	stream = parf[0x2c00 / 4] & 1 ? 0x1d00 : 0x1d00 | (parf[0x2000 / 4 + hash] >> 8 & 0xff);
	if (!(parf[0x2c00 / 4] & 1) && parf[0x2000 / 4 + hash] >> 16 != 0x100) {
		refused_dma++;
		return NULL;
	}
	for (unsigned i = 0; i < 256; i++) {
		if (i != hash && parf[0x2000 / 4 + i] != 0) {
			fprintf(stderr, "MODEL: the port's table of streams has an entry %u that nobody set\n", i);
			refused_dma++;
			return NULL;
		}
	}
	for (unsigned n = 0; n < 32; n++) {
		uint32_t smr = *smmu_reg(SMMU_AT + 0x800 + 4 * n), s2cr = *smmu_reg(SMMU_AT + 0xc00 + 4 * n);

		if ((smr >> 31) && ((smr ^ stream) & ~(smr >> 16) & 0x7fff) == 0 && (s2cr >> 16 & 3) == 0) {
			context = s2cr & 0xff;
		}
	}
	if (context == ~0u || !(*smmu_reg(CONTEXT_AT(context)) & 1)) {
		refused_dma++;
		return NULL;
	}
	root = (const uint64_t *)(uintptr_t)((*smmu_reg(CONTEXT_AT(context) + 0x20) | (uint64_t)*smmu_reg(CONTEXT_AT(context) + 0x24) << 32) &
	    0x0000fffffffff000ull);
	for (uint64_t at = address & ~4095ull; at < address + size; at += 4096) {
		uint64_t entry = root[at >> 30 & 0x1ff];
		const uint64_t *table = (const uint64_t *)(uintptr_t)(entry & 0x0000fffffffff000ull);

		entry = entry & 1 ? table[at >> 21 & 0x1ff] : 0;
		table = (const uint64_t *)(uintptr_t)(entry & 0x0000fffffffff000ull);
		entry = entry & 1 ? table[at >> 12 & 0x1ff] : 0;
		if (!(entry & 1)) {
			fprintf(stderr, "MODEL: the radio reaches for %#llx, which no page of its tables shows\n", (unsigned long long)at);
			refused_dma++;
			return NULL;
		}
		if (first == NULL) {
			first = (uint8_t *)(uintptr_t)(entry & 0x0000fffffffff000ull) + (address & 4095);
		}
	}
	return first;
}

static uint32_t
dma_word(uint64_t address)
{
	uint8_t *at = dma(address, 4);
	uint32_t value = 0;

	if (at != NULL) {
		memcpy(&value, at, 4);
	}
	return value;
}

static uint64_t
reg64(uint32_t offset)
{
	return REG(offset) | (uint64_t)REG(offset + 4) << 32;
}

/* the word of a table: `which' the register with the table's address, `entry' of 11 words, `word' */
static uint64_t
table_at(uint32_t which, unsigned entry, unsigned word)
{
	return reg64(which) + entry * 44 + word * 4;
}

static uint64_t
table_address(uint32_t which, unsigned entry, unsigned word)
{
	return dma_word(table_at(which, entry, word)) | (uint64_t)dma_word(table_at(which, entry, word + 1)) << 32;
}

static void
dma_put(uint64_t address, uint32_t value)
{
	uint8_t *at = dma(address, 4);

	if (at != NULL) {
		memcpy(at, &value, 4);
	}
}

/* an event into one of the rings the driver set up, and its place told in the ring's entry of the table */
static void
radio_event(unsigned ring, uint64_t pointer, uint32_t dword0, uint32_t dword1)
{
	uint64_t base = table_address(0x60, ring, 3), length = table_address(0x60, ring, 5), at = base + radio.event_write[ring] * 16;

	/* (its own place at the one given back to is a ring with no room: the hardware waits there for good) */
	if (at == table_address(0x60, ring, 9)) {
		fprintf(stderr, "MODEL: the radio has something to tell and no room in event ring %u\n", ring);
		scribbled++;
		return;
	}
	dma_put(at, (uint32_t)pointer);
	dma_put(at + 4, (uint32_t)(pointer >> 32));
	dma_put(at + 8, dword0);
	dma_put(at + 12, dword1);
	radio.event_write[ring] = (radio.event_write[ring] + 1) % (uint32_t)(length ? length / 16 : 1);
	at = base + radio.event_write[ring] * 16;
	dma_put(table_at(0x60, ring, 7), (uint32_t)at);
	dma_put(table_at(0x60, ring, 8), (uint32_t)(at >> 32));
}

/* a frame of the radio's into the next buffer it was given */
static void
radio_says(const void *frame, uint32_t length)
{
	uint64_t ring = table_address(0x58, 21, 3), entry = ring + radio.in_read * 16;
	uint64_t buffer = dma_word(entry) | (uint64_t)dma_word(entry + 4) << 32;
	uint8_t *to;

	if (!radio.in_open || radio.in_read == radio.in_bell) {
		fprintf(stderr, "MODEL: the radio has something to say and no buffer for it\n");
		scribbled++;
		return;
	}
	if ((to = dma(buffer, length)) != NULL) {
		memcpy(to, frame, length);
	}
	radio.in_read = (radio.in_read + 1) % 32;
	frames_in++;
	radio_event(1, entry, 2u << 24 | length, 21u << 24 | 0x22u << 16);
}

struct frame {
	uint32_t version, type, from_node, from_port, confirm, size, to_node, to_port;
	uint32_t words[8];
};

static void
radio_says_service(void)
{
	struct frame server = { 1, 4, 7, 0xfffffffe, 0, 20, 1, 0xfffffffe, { 4, 0x45, 1 | 1u << 8, 7, 0x4010 } };

	radio_says(&server, 52);
}

/* what the radio makes of a frame of ours: the first of QRTR's words, and an echo of what goes to its service */
static void
radio_hears(const uint8_t *bytes, uint32_t length)
{
	struct frame frame = { 0 };

	memcpy(&frame, bytes, length < sizeof(frame) ? length : sizeof(frame));
	if (radio.frames < 64) {
		memcpy(radio.log[radio.frames], bytes, length < 64 ? length : 64);
		radio.lengths[radio.frames] = length;
	}
	radio.frames++;
	if (cut_on_off && frame.type == 1 && frame.size == 14) {
		wrong.link_dead = stale_link = true;
		return;
	}
	if (frame.type == 2) {
		struct frame hello = { 1, 2, 7, 0xfffffffe, 0, 20, 1, 0xfffffffe, { 2 } };

		hellos++;
		radio_says(&hello, 52);
		if (!wrong.no_service) {
			radio_says_service();
		}
	} else if (frame.type == 1 && frame.to_port == 0x4010 && !wrong.silent) {
		struct frame echo = { 1, 1, 7, 0x4010, 1, frame.size, 1, frame.from_port, { 0 } };

		memcpy(echo.words, frame.words, sizeof(echo.words));
		radio_says(&echo, 32 + ((frame.size + 3) & ~3u));
	}
}

static void
radio_takes(void)
{
	uint64_t ring = table_address(0x58, 20, 3);

	while (radio.out_open && radio.out_read != radio.out_bell && !wrong.holds_messages) {
		uint64_t entry = ring + radio.out_read * 16, buffer = dma_word(entry) | (uint64_t)dma_word(entry + 4) << 32;
		uint32_t length = dma_word(entry + 8);
		uint8_t *from = dma(buffer, length);

		radio.out_read = (radio.out_read + 1) % 32;
		radio_event(1, entry, 2u << 24 | length, 20u << 24 | 0x22u << 16);
		if (from != NULL) {
			radio_hears(from, length);
		}
	}
}

/* the firmware image a scenario gives: MHI's pieces are held against it */
static uint8_t *firmware;
static uint64_t firmware_size;
static uint8_t board_file[100], sleep_file[300], rules_file[50];

static void
radio_wr(uint32_t offset, uint32_t value)
{
	REG(offset) = value;
	if (offset == BHI_AT + 0x18) {                          /* the first piece */
		uint8_t *piece = dma(reg64(BHI_AT + 8), REG(BHI_AT + 0x10));

		sbl_starts++;
		if (wrong.sbl_refused || piece == NULL || REG(BHI_AT + 0x10) != 512 * 1024 || memcmp(piece, firmware, 512 * 1024) != 0) {
			REG(BHI_AT + 0x2c) = 3u << 30;
			REG(BHI_AT + 0x30) = 0x42;
			return;
		}
		REG(BHI_AT + 0x2c) = 2u << 30 | 1;
		radio.environment = 1;
		REG(0x48) = wrong.sbl_error ? 0x104 : wrong.never_ready ? 0 : 0x101;
	} else if (offset == 0x38) {                            /* the state asked for, or a reset */
		if (value & 2) {
			mhi_resets++;
			if (wrong.drop_reset == 1) wrong.link_dead = true;
			if (!wrong.sticky_reset) {
				radio.out_open = radio.in_open = false;
				REG(0x38) = 0;
				REG(0x48) = 0;
			}
		} else if ((value >> 8 & 0xff) == 2) {
			REG(0x48) = wrong.m0_error ? 0xff05 : 0x201;
			if (!wrong.m0_error) {
				radio_event(0, 0, 2u << 24, 0x20u << 16);
			}
		}
	} else if (offset == BHIE_AT + 0x3c) {                  /* the whole of it */
		uint64_t table = reg64(BHIE_AT + 0x2c), got = 0;
		bool good = REG(BHIE_AT + 0x34) == (firmware_size + 512 * 1024 - 1) / (512 * 1024) * 16;

		for (uint32_t i = 0; good && i < REG(BHIE_AT + 0x34) / 16; i++) {
			uint64_t at = dma_word(table + i * 16) | (uint64_t)dma_word(table + i * 16 + 4) << 32;
			uint64_t length = dma_word(table + i * 16 + 8);
			uint8_t *piece = dma(at, length);

			good = piece != NULL && got + length <= firmware_size && memcmp(piece, firmware + got, length) == 0;
			got += length;
		}
		if (wrong.stale_bhie && amss_starts && value == 2) wrong.premature++;
		if (wrong.amss_refused || !good || got != firmware_size) {
			REG(BHIE_AT + 0x44) = 3u << 30 | (value & 0x3fffffff);
			return;
		}
		REG(BHIE_AT + 0x44) = 2u << 30 | (value & 0x3fffffff);
		amss_starts++;
		radio_event(0, 0, 1u << 24, 0x40u << 16);
		if (amss_starts > 1 && wrong.restarts_that_fail > 0) {
			wrong.restarts_that_fail--;
			radio.environment = 5;
		} else if (wrong.amss_crashes) {
			radio.environment = 3;
		} else if (!wrong.amss_silent) {
			radio.environment = 2;
			wrong.fresh_bells = 0;
			if (!wrong.late_ee && !wrong.suppress_ee)
				radio_event(0, 0, 2u << 24, 0x40u << 16);
			if (wrong.late_m0) REG(0x48) = 0x101;
		}
	} else if (offset >= EVENT_BELLS && offset < EVENT_BELLS + 24 && !(offset & 7) && radio.environment == 2) {
		unsigned r = (offset - EVENT_BELLS) / 8;
		if (reg64(offset) == table_address(0x60, r, 9))
			wrong.fresh_bells |= 1u << r;
	} else if (offset == 0x74 && wrong.drop_command) {
		wrong.link_dead = true;         /* high word landed, low word must not */
	} else if (offset == 0x70) {                            /* a command */
		uint64_t ring = table_address(0x68, 0, 3);

		while (ring + radio.command_read * 16 != reg64(0x70)) {
			uint64_t entry = ring + radio.command_read * 16;
			uint32_t word = dma_word(entry + 12), channel = word >> 24;

			radio.command_read = (radio.command_read + 1) % 128;
			if (wrong.late_ee || wrong.suppress_ee || wrong.late_m0 || (wrong.need_bells && wrong.fresh_bells != 7)) {
				wrong.premature++;
				continue;
			}
			if (wrong.stale_event && radio.command_read == 2) {
				radio_event(0, entry - 16, 1u << 24, 0x21u << 16);
				continue;
			}
			if (wrong.commands_silent || amss_starts <= wrong.ignore_starts) {
				continue;
			}
			if ((word >> 16 & 0xff) == 18) {
				/* (the channel's entry is to be there, on, and its ring where memory is shown) */
				if (!(dma_word(table_at(0x58, channel, 0)) & 1) || dma(table_address(0x58, channel, 3), 512) == NULL) {
					scribbled++;
				}
				*(channel == 20 ? &radio.out_open : &radio.in_open) = true;
			}
			radio_event(0, entry, (wrong.commands_refused ? 17u : 1u) << 24, 0x21u << 16);
		}
	} else if (offset == CHANNEL_BELLS + 20 * 8) {
		radio.out_bell = (uint32_t)((reg64(offset) - table_address(0x58, 20, 3)) / 16);
		radio_takes();
	} else if (offset == CHANNEL_BELLS + 21 * 8) {
		radio.in_bell = (uint32_t)((reg64(offset) - table_address(0x58, 21, 3)) / 16);
	}
}

/* ---- the bus ------------------------------------------------------------------------------------------------- */

static uint32_t
hangs(vm_offset_t address)
{
	hung++;
	last_stray = (uint32_t)address;
	return 0;
}

static uint32_t *
answers_at(uint32_t address)
{
	if (address >= PARF_AT && address < PARF_AT + sizeof(parf)) {
		return &parf[(address - PARF_AT) / 4];
	}
	if (address >= PHY_AT && address < PHY_AT + sizeof(phy)) {
		return &phy[(address - PHY_AT) / 4];
	}
	if (address >= DBI_AT && address < DBI_AT + sizeof(dbi)) {
		return &dbi[(address - DBI_AT) / 4];
	}
	if (address >= ATU_AT && address < ATU_AT + sizeof(atu)) {
		return &atu[(address - ATU_AT) / 4];
	}
	return NULL;
}

/* a window of the port's: on, of that kind, over that address, and for whom */
static bool
window_open(unsigned n, uint32_t type, uint32_t from, uint32_t target)
{
	const uint32_t *w = &atu[n * 0x200 / 4];

	return (w[1] >> 31) && w[0] == type && w[2] == from && w[5] == target;
}

static bool
registers_open(void)
{
	return window_open(1, 0, BAR_AT, BAR_AT) && (radio.config[1] & 2) && (radio.config[0x10 / 4] & ~15u) == BAR_AT && (dbi[1] & 2);
}

static uint32_t
bus_rd(vm_offset_t address)
{
	audit_access(address);
	uint32_t *reg;

	if (address >= GCC_AT && address < GCC_AT + GCC_BYTES) {
		return gcc_rd((uint32_t)address - GCC_AT);
	}
	if (address >= TLMM_AT && address < TLMM_AT + 0x100000) {
		return tlmm_model_rd(address);
	}
	if (address >= RSC_AT && address < RSC_AT + 0x10000) {
		return address == RSC_AT ? 0x20000 : rsc_model_rd(address);
	}
	if (address >= SMMU_AT && address < SMMU_AT + SMMU_BYTES) {
		return *smmu_reg((uint32_t)address);
	}
	if ((reg = answers_at((uint32_t)address)) != NULL) {
		if (!port_answers()) {
			return hangs(address);
		}
		if (address == DBI_AT + 0x80) {
			return stale_link || link_up() ? 0x30120000 : 0x10010000;
		}
		if (address == DBI_AT + 0xf28) {
			return stale_link || link_up() ? 1u << 10 : 0;
		}
		if (address == PHY_AT + 0x814) {
			return wrong.phy_dead || phy[0x844 / 4] != 3 || !branch_on(P.refgen_branch) ? 1u << 6 : 0;
		}
		return *reg;
	}
	if (address >= CONFIG_AT && address < CONFIG_AT + 0x1000) {
		if (!link_up()) {
			return hangs(address);
		}
		return window_open(0, 4, CONFIG_AT, 0x01000000) && address < CONFIG_AT + 0x100 ? radio.config[(address - CONFIG_AT) / 4] : NOBODY;
	}
	if (address >= BAR_AT && address < BAR_AT + 0x100000) {
		uint32_t offset = (uint32_t)address - BAR_AT;

		if (!link_up()) {
			return hangs(address);
		}
		if (!registers_open()) {
			return NOBODY;
		}
		if (offset == 0x48 && radio.environment == 2) {
			if (wrong.late_ee && !--wrong.late_ee)
				radio_event(0, 0, 2u << 24, 0x40u << 16);
			else if (wrong.late_m0 && !--wrong.late_m0)
				REG(0x48) = 0x201;
		}
		if (offset == 0x38 && wrong.drop_reset == 2 && mhi_resets) wrong.link_dead = true;
		return offset == BHI_AT + 0x28 ? radio.environment : offset < 0x1000 ? REG(offset) : offset == 0x310c ? radio.window[1] :
		       offset == 0x8031c && radio.window[1] == 0x4000003f ? radio.window[0] : 0xdeadbeef;
	}
	return 0;
}

static void
bus_wr(vm_offset_t address, uint32_t value)
{
	uint32_t *reg;

	audit_access(address);
	any_writes++;
	if (address >= GCC_AT && address < GCC_AT + GCC_BYTES) {
		uint32_t offset = (uint32_t)address - GCC_AT;

		/* (a clock's source takes at once; the hardware's bits are not the driver's) */
		GCC(offset) = offset == P.aux_rcg || offset == P.refgen_rcg ? value & ~1u : value & ~(1u << 31);
	} else if (address >= TLMM_AT && address < TLMM_AT + 0x100000) {
		if (stuck_perst && address == TLMM_AT + PIN_PERST_AT * 0x1000 + 4) value |= 2;
		tlmm_model_wr(address, value);
		if (stale_boot && !pin_high(PIN_ENABLE_AT) && !pin_high(PIN_PERST_AT)) disabled_before_start++;
	} else if (address >= RSC_AT && address < RSC_AT + 0x10000) {
		rsc_model_wr(address, value);
	} else if (address >= SMMU_AT && address < SMMU_AT + SMMU_BYTES) {
		if (address >= CONTEXT_AT(0) && (address & 0xfff) == 0x58) {
			*smmu_reg((uint32_t)address) &= ~value;
		} else {
			*smmu_reg((uint32_t)address) = value;
		}
	} else if ((reg = answers_at((uint32_t)address)) != NULL) {
		port_writes++;
		if (!port_answers()) {
			(void)hangs(address);
			return;
		}
		*reg = value;
	} else if (address >= CONFIG_AT && address < CONFIG_AT + 0x100) {
		uint32_t offset = (uint32_t)address - CONFIG_AT;

		if (!link_up()) {
			(void)hangs(address);
			return;
		}
		if (offset == 4) {
			radio.config[1] = (radio.config[1] & 0xffff0000u) | (value & 0xffff);
		} else if (offset != 0) {
			radio.config[offset / 4] = value;
		}
	} else if (address >= BAR_AT && address < BAR_AT + 0x100000) {
		uint32_t offset = (uint32_t)address - BAR_AT;

		if (!link_up()) {
			(void)hangs(address);
			return;
		}
		if (!registers_open()) {
			return;
		}
		if (offset < 0x1000) {
			radio_wr(offset, value);
		} else if (offset == 0x310c) {
			radio.window[1] = value;
		} else if (offset == 0x8031c && radio.window[1] == 0x4000003f) {
			radio.window[0] = value;
		} else {
			scribbled++;
		}
	}
	settle();
}

uint32_t
hakios_test_rd(vm_offset_t address)
{
	uint32_t value;

	pthread_mutex_lock(&bus_mutex);
	value = bus_rd(address);
	pthread_mutex_unlock(&bus_mutex);
	return value;
}

void
hakios_test_wr(vm_offset_t address, uint32_t value)
{
	pthread_mutex_lock(&bus_mutex);
	bus_wr(address, value);
	if (cut_at_sctlr && address == CONTEXT_AT(6) && (value & 1)) {
		cut_at_sctlr = false;
		panic_now();
	}
	if (writes_to_go != 0 && --writes_to_go == 0) {
		panic_now();                    /* (does not come back) */
	}
	pthread_mutex_unlock(&bus_mutex);
}

/* ---- the kernel around the driver ----------------------------------------------------------------------------- */

vm_offset_t ml_io_map(vm_offset_t phys, vm_size_t size __unused) { return phys; }
vm_offset_t ml_io_map_wcomb(vm_offset_t phys, vm_size_t size __unused) { return phys == CMD_DB_AT ? (vm_offset_t)made_up_db : phys; }
vm_offset_t ml_io_map_unmappable(vm_offset_t phys, vm_size_t size __unused, unsigned int flags __unused) { return phys; }
void ml_io_unmap(vm_offset_t address __unused, vm_size_t size __unused) { }
uint64_t kvtophys(vm_offset_t va) { return va; }

struct fake_lock hakios_aop_mailbox_lock = { PTHREAD_MUTEX_INITIALIZER }, hakios_smem_alloc_lock = { PTHREAD_MUTEX_INITIALIZER },
		 hakios_smmu_lock = { PTHREAD_MUTEX_INITIALIZER }, hakios_rsc_lock = { PTHREAD_MUTEX_INITIALIZER };
void hakios_rpmh_lock(void) { lck_mtx_lock(&hakios_rsc_lock); }
void hakios_rpmh_unlock(void) { lck_mtx_unlock(&hakios_rsc_lock); }
void hakios_spmi_lock(void) { }
void hakios_spmi_unlock(void) { }
void hakios_apple80211_summary(void) { }

static unsigned files_asked;
const uint8_t *
hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk __unused)
{
	files_asked++;
	if (strcmp(dir, "fw/radio") != 0) {
		return NULL;
	}
	if (strcmp(name, "radio.bin") == 0 && firmware != NULL) {
		*size = firmware_size;
		return firmware;
	}
	if (strcmp(name, "board.elf") == 0) {
		*size = sizeof(board_file);
		return board_file;
	}
	if (strcmp(name, "sleep.bin") == 0) {
		*size = sizeof(sleep_file);
		return sleep_file;
	}
	if (strcmp(name, "rules.bin") == 0) {
		*size = sizeof(rules_file);
		return rules_file;
	}
	return NULL;
}

/* board/lx.c's part: memory shown to the radio, and the driver, which the scenario plays */
bool hakios_wifi_radio_map(uint64_t physical, uint64_t size, unsigned long long *address);
static unsigned memory_pieces;
static uint64_t memory_most;            /* a piece larger than this is not to be had; 0: any is */
void *
lx_os_radio_memory(unsigned long size, unsigned long long *address)
{
	void *memory = NULL;

	size = round_page(size);
	if ((memory_most != 0 && size > memory_most) || posix_memalign(&memory, PAGE_SIZE, size) != 0) {
		return NULL;
	}
	memset(memory, 0, size);
	memory_pieces++;
	return hakios_wifi_radio_map((uint64_t)(uintptr_t)memory, size, address) ? memory : NULL;
}
static int (*driver_starts)(void);
static unsigned driver_started, driver_stopped;
void hakios_lx_net_early(void) { }
static void *pool;
static unsigned long long pool_address;
int
hakios_lx_prepare(void)
{
	return pool != NULL || (pool = lx_os_radio_memory(64u << 20, &pool_address)) != NULL ? 0 : ENOMEM;
}
int
hakios_lx_start(void)
{
	driver_started++;
	return driver_starts != NULL ? driver_starts() : 0;
}
void hakios_lx_stop(void) { driver_stopped++; }
struct hakios_qrtr_ops;
static const struct hakios_qrtr_ops *transport;
void hakios_qmi_set_transport(const struct hakios_qrtr_ops *ops) { transport = ops; }
struct hakios_sta_join;
struct hakios_sta_state;
int hakios_sta_ask_join_standing(const struct hakios_sta_join *what __unused) { return ENXIO; }
bool hakios_sta_busy(void) { return false; }
int hakios_sta_ask_leave(void) { return 0; }
void hakios_sta_state(struct hakios_sta_state *state __unused) { }
bool hakios_wlfw_exchange(uint32_t s __unused) { return false; }
bool hakios_wlfw_registers(uint64_t *address __unused, uint32_t *size __unused, bool *mission __unused) { return false; }
void hakios_wlfw_stop(uint32_t s __unused) { }
static unsigned returned;
void loader_return(void) { returned++; }

#pragma GCC diagnostic ignored "-Wformat"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define __offsetof offsetof
#define VM_WIMG_IO 2
#define KERNEL 1
#define HAKIOS_MMIO_TEST 1
#include "board/board.c"
#define get wifi_get
#include "board/wifi.c"
bool hakios_alioth_dark(void) { abort(); } /* none of these scenarios opt into panel power save */
static struct hakios_lx_irq_stats mock_lx;
void hakios_lx_irq_snapshot(struct hakios_lx_irq_stats *s) { *s = mock_lx; }
#undef get
#undef printf

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)
#define WAIT_FOR(cond, ms) do { for (int waited = 0; !(cond) && waited < (ms); waited += 2) usleep(2000); } while (0)
#define SAID(text)      (strstr(log_text, (text)) != NULL)

/* ---- the phone, as its firmware leaves it ---------------------------------------------------------------------- */

static const struct resource supplies[] = {
	{ "smpa2", 0x40100, NULL, 0 }, { "smpa3", 0x40200, NULL, 0 }, { "smpc1", 0x40400, NULL, 0 }, { "ldoa3", 0x41600, NULL, 0 },
	{ "ldoa4", 0x41700, NULL, 0 }, { "ldoa5", 0x41800, NULL, 0 },
};

static uint32_t smmu_found[SMMU_BYTES / 4];
static const char *which_board = "phone-i2c";

static void
phone(const char *arguments)
{
	pthread_mutexattr_t recursive;

	pthread_mutexattr_init(&recursive);
	pthread_mutexattr_settype(&recursive, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(&bus_mutex, &recursive);
	board = which_board;
	boot_args = arguments;
	fake_delay_divisor = 1000;
	empty();
	slave(0, CMD_DB_VRM, supplies, sizeof(supplies) / sizeof(supplies[0]));
	rpmh_model.base = RSC_AT + hakios_board()->rpmh.tcs_offset;
	tlmm_model_at(TLMM_AT);
	GCC(P.gdscr) = 0x0022f001;                      /* the domain collapsed */
	GCC(P.reset) = GCC(P.phy_reset) = 0;
	*smmu_reg(SMMU_AT + 0x20) = 32;                 /* 32 match registers */
	*smmu_reg(SMMU_AT + 0x24) = 6u << 28 | 16;      /* 4K pages, 128 a half; 16 contexts */
	for (unsigned n = 0; n < 32; n++) {
		*smmu_reg(SMMU_AT + 0x800 + 4 * n) = n < 7 ? 1u << 31 | (0x100u + n) : 0;
		*smmu_reg(SMMU_AT + 0xc00 + 4 * n) = n < 7 ? (n < 6 ? n : 5) : 0x200ff;
	}
	for (unsigned c = 0; c < 6; c++) {
		*smmu_reg(CONTEXT_AT(c)) = 1;
	}
	memcpy(smmu_found, smmu_regs, sizeof(smmu_found));
	radio_reset();
	firmware_size = 3 * 512 * 1024 + 4321;
	firmware = malloc(firmware_size);
	for (uint64_t i = 0; i < firmware_size; i++) {
		firmware[i] = (uint8_t)(i * 131 + (i >> 11));
	}
}

/* What every end must leave: nothing hung on the way, the radio off the bus and in reset, the port's training off, no request
 * of it accepted anywhere, the SMMU's match and context as they were found. */
static bool
quiet_now(void)
{
	bool as_found = true;

	for (unsigned n = 0; n < 32; n++) {
		as_found = as_found && *smmu_reg(SMMU_AT + 0x800 + 4 * n) == smmu_found[(0x800 + 4 * n) / 4] &&
		    *smmu_reg(SMMU_AT + 0xc00 + 4 * n) == smmu_found[(0xc00 + 4 * n) / 4];
	}
	for (unsigned c = 0; c < 16; c++) {
		as_found = as_found && *smmu_reg(CONTEXT_AT(c)) == smmu_found[(CONTEXT_AT(c) - SMMU_AT) / 4];
	}
	return as_found && !pin_high(PIN_PERST_AT) && !pin_high(PIN_ENABLE_AT) && !(radio.config[1] & 4) && !link_up() &&
	       !(parf[0x1b0 / 4] & 1u << 8);
}

static void
quieted(const char *when)
{
	CHECK(hung == 0, "%s: %u accesses nobody answers, the last at %#x", when, hung, last_stray);
	CHECK(quiet_now(), "%s: the radio is not off: reset pin %s, enable %s, command %#x, training %#x", when, pin_high(PIN_PERST_AT) ? "HIGH" :
	    "low", pin_high(PIN_ENABLE_AT) ? "HIGH" : "low", radio.config[1] & 0xffff, parf[0x1b0 / 4]);
	CHECK(refused_dma == 0 && scribbled == 0, "%s: %u requests of the radio's refused, %u accesses where nothing is", when, refused_dma,
	    scribbled);
	CHECK(rpmh_model.elsewhere == 0 && model.elsewhere == 0 && model.drove_wrong == 0, "%s: RPMh or a pin reached where nothing is, or a pin driven "
	    "before its level was said", when);
}

/* ---- a driver above, as ath11k goes ---------------------------------------------------------------------------- */

static volatile unsigned services_up, services_gone, answers;
static uint32_t service_node, service_port;
static uint8_t answer[64];

static void
driver_server(void *context __unused, bool arrived, uint32_t service, uint32_t version, uint32_t instance, uint32_t node, uint32_t port)
{
	CHECK(service == 0x45 && version == 1 && instance == 1, "the service looked up: %#x, version %u, instance %u", service, version, instance);
	service_node = node;
	service_port = port;
	*(arrived ? &services_up : &services_gone) += 1;
}

static void
driver_hears(void *context __unused, uint32_t node, uint32_t port, const void *data, size_t length)
{
	CHECK(node == service_node && port == service_port, "an answer from where the question went");
	memcpy(answer, data, length < sizeof(answer) ? length : sizeof(answer));
	answers++;
}

static struct hakios_qrtr_port *driver_port;

/* the exchange: the service found, a question and its answer; then the firmware restarted, as after a calibration, and again */
static int
exchange(void)
{
	const struct hakios_qrtr_ops *ops = transport;
	uint8_t question[20] = "who is it that asks";
	unsigned before = answers;
	void *memory = NULL, *again = NULL;
	unsigned long long address = 0, address_again = 0;
	uint32_t size = 0;

	CHECK(hakios_wifi_radio_up() == 0, "the firmware's processor is up when the driver asks");
	driver_port = ops->open(driver_hears, driver_server, NULL);
	CHECK(driver_port != NULL && ops->lookup(driver_port, 0x45, 1, 1) == 0, "a port and a lookup");
	WAIT_FOR(services_up == 1, 2000);
	CHECK(services_up == 1 && service_node == 7 && service_port == 0x4010, "the service is told of (%u)", services_up);
	CHECK(ops->send(driver_port, service_node, service_port, question, sizeof(question)) == 0, "a question goes");
	WAIT_FOR(answers == before + 1, 2000);
	CHECK(answers == before + 1 && memcmp(answer, question, sizeof(question)) == 0, "and its answer comes");

	/* what the firmware asks for: at the place the phone's driver gives it, the same each time, no more than there is */
	CHECK(hakios_wifi_radio_firmware_memory(1, 0x5e0000, &memory, &address) == 0 && address == 0xa1000000 && memory != NULL, "its memory");
	memset(memory, 0x5a, 0x5e0000);
	CHECK(hakios_wifi_radio_firmware_memory(4, 0xd8000, &again, &address_again) == 0 && address_again == 0xa1600000, "its calibration's");
	memset(again, 0xa5, 0xd8000);
	CHECK(hakios_wifi_radio_firmware_memory(1, 0x700000, &memory, &address) != 0, "more than there is is refused");
	CHECK(hakios_wifi_radio_firmware_memory(9, 4096, &memory, &address) != 0, "a kind nobody knows is refused");
	CHECK(dma(0xa1000000 + 0x5e0000 - 4, 4) != NULL && dma(0xa1600000, 0xd8000) != NULL && dma(pool_address, 64u << 20) != NULL,
	    "the radio sees all three");
	CHECK(hakios_wifi_radio_registers(&size) == BAR_AT && size == 0x100000, "its registers are where the port shows them");
	return 0;
}

static int
exchange_and_restart(void)
{
	uint64_t next = radio_space.next;
	unsigned pieces = memory_pieces;
	void *memory = NULL;
	unsigned long long address = 0;

	exchange();
	for (unsigned i = 0; i < 2; i++) {
		hakios_wifi_radio_down();
		CHECK(services_gone == i + 1, "the driver is told that the service has gone (%u)", services_gone);
		CHECK(!pin_high(PIN_PERST_AT) && !(radio.config[1] & 4), "the radio is in reset between");
		CHECK(hakios_wifi_radio_registers(&(uint32_t){ 0 }) == 0, "and has no registers");
		CHECK(transport->send(driver_port, 7, 0x4010, "x", 1) == ENOTCONN, "a question goes nowhere meanwhile");
		CHECK(hakios_wifi_radio_up() == 0, "and up again");
		WAIT_FOR(services_up == i + 2, 2000);
		CHECK(services_up == i + 2, "its service is told of again (%u)", services_up);
	}
	CHECK(radio_space.next == next && memory_pieces == pieces, "the restarts take no memory more (%u pieces)", memory_pieces - pieces);
	CHECK(hakios_wifi_radio_firmware_memory(4, 0xd8000, &memory, &address) == 0 && address == 0xa1600000 && *(uint8_t *)memory == 0xa5,
	    "what it left in its calibration's memory is there after them");
	transport->close(driver_port);
	return 0;
}

/* ---- scenarios -------------------------------------------------------------------------------------------------- */

/* Without a boot argument nothing is read, written or taken. */
static void
nothing_asked(void)
{
	phone("gpu=1 battery=1");
	hakios_wifi_init();
	CHECK(any_writes == 0 && hung == 0 && memory_pieces == 0 && files_asked == 0 && model.reads == 0 && fake_threads_started == 0, "untouched");
	hakios_wifi_stop();
	hakios_wifi_quiesce();
	CHECK(any_writes == 0 && hung == 0, "nor by a run's end");
}

/* Step 1 on a phone just started: the port is dark and is not reached for; nothing at all is written. */
static void
look(void)
{
	phone("wifi_step=1 wifi_pause=0");
	hakios_wifi_init();
	CHECK(any_writes == 0, "%u writes", any_writes);
	CHECK(hung == 0, "the dark port was reached for at %#x", last_stray);
	CHECK(SAID("own registers are NOT read: its power domain is off"), "it says why it did not look");
	CHECK(SAID("step 1: done") && SAID("every supply is known") && SAID("over after step 1 of 1"), "the survey is done");
	CHECK(memory_pieces == 0 && driver_started == 0, "nothing taken");
	hakios_wifi_stop();
	hakios_wifi_quiesce();
	CHECK(any_writes == 0, "nor written at the end");
}

/* The same where the port was left on, by a kernel before this one: its link's state is read, and only that. */
static void
look_at_a_port_left_on(void)
{
	phone("wifi_step=1 wifi_pause=0");
	GCC(P.gdscr) = 0x0022f000;
	GCC(P.vote_register) = 1u << P.vote[1] | 1u << P.vote[3];
	hakios_wifi_init();
	CHECK(any_writes == 0 && hung == 0, "only read");
	CHECK(SAID("the link is down") && SAID("step 1: done"), "it says so");
}

static void
look_finds_a_wrong_supply(void)
{
	phone("wifi_step=1 wifi_pause=0");
	empty();
	slave(0, CMD_DB_VRM, supplies, 4);              /* (ldoa4 is not there) */
	hakios_wifi_init();
	CHECK(SAID("HAS NO \"ldoa4\"") && SAID("step 1: FAILED") && any_writes == 0, "said, and nothing written");
}

/* Step 2: the supplies as the board says, the link, who is there; nothing of the SMMU's, no request of the radio's. */
static void
link_and_name(void)
{
	static const uint32_t wanted[][2] = { { 0x40100, 1804 }, { 0x40104, 1 }, { 0x40200, 948 }, { 0x40204, 1 }, { 0x40400, 1356 }, { 0x40404, 1 },
		                              { 0x41600, 1200 }, { 0x41604, 1 }, { 0x41700, 880 }, { 0x41704, 1 } };

	phone("wifi_step=2 wifi_pause=0 wifi_return=1");
	hakios_wifi_init();
	CHECK(rpmh_model.sends == 10 && rpmh_model.triggers == 5, "%u commands in %u requests", rpmh_model.sends, rpmh_model.triggers);
	for (unsigned i = 0; i < 10 && i < rpmh_model.sends; i++) {
		CHECK(rpmh_model.sent[i].address == wanted[i][0] && rpmh_model.sent[i].data == wanted[i][1], "supply command %u: %#x = %u", i, rpmh_model.sent[i].address,
		    rpmh_model.sent[i].data);
	}
	CHECK(SAID("THE LINK IS UP: Gen2, 1 lane") && SAID("A QCA6390 IS BEHIND THE LINK") && SAID("step 2: done"), "the link and the name");
	CHECK(memcmp(smmu_regs, smmu_found, sizeof(smmu_found)) == 0 && memory_pieces == 0, "the SMMU is not written, no memory taken");
	CHECK(mhi_resets == 0 && sbl_starts == 0, "the radio is not spoken to");
	CHECK(SAID("over after step 2 of 2; the radio is off") && returned == 1, "off again, and back to the loader");
	/* (left on: a late access finds somebody) */
	CHECK(domain_on() && voted_on(1), "the port's domain and clocks stay on");
	quieted("step 2");
}

/* Step 3: the context, the firmware in its pieces, until it runs; MHI's reset at the end, the SMMU after the radio. */
static void
firmware_runs(void)
{
	phone("wifi_step=3 wifi_pause=0");
	hakios_wifi_init();
	CHECK(sbl_starts == 1 && amss_starts == 1, "the first piece %u times, the whole %u times", sbl_starts, amss_starts);
	CHECK(SAID("THE RADIO'S FIRMWARE RUNS") && SAID("step 3: done"), "said");
	CHECK(mhi_resets == 1 && SAID("MHI's reset answered"), "%u resets of MHI", mhi_resets);
	CHECK(radio.window[0] == 6 && memory_pieces == 1 && hellos == 0 && driver_started == 0, "one piece of memory, nothing said to it");
	CHECK(SAID("gives the radio nothing") == false && SAID("THE RADIO'S STREAM GOES THROUGH CONTEXT 6"), "its stream has a context");
	CHECK(strstr(log_text, "in reset, its enable low") != NULL && strstr(log_text, "in reset, its enable low") <
	    strstr(log_text, "are put back as they were found"), "the radio is off before its context goes");
	quieted("step 3");
}

/* A port that wakes up with its table of streams passed by and full of something: emptied, and used. */
static void
a_table_of_junk(void)
{
	wrong.table_of_junk = true;
	phone("wifi_step=3 wifi_pause=0");
	hakios_wifi_init();
	CHECK(amss_starts == 1 && SAID("step 3: done"), "the firmware runs all the same");
	quieted("a table of junk");
}

/* Step 4: the channel, hello, the service, the driver's exchange and its two restarts of the firmware. */
static void
talk_and_restart(void)
{
	phone("wifi_step=4 wifi_pause=0");
	driver_starts = exchange_and_restart;
	hakios_wifi_init();
	CHECK(hakios_wifi_option("wifi_lx") == 1 && hakios_wifi_option("wifi_scan") == 0, "the driver leaves the radio's registers alone");
	CHECK(driver_started == 1 && amss_starts == 3 && hellos == 3, "the firmware ran %u times, %u hellos", amss_starts, hellos);
	CHECK(SAID("THE FIRMWARE'S SERVICE FOR A WI-FI DRIVER IS THERE") && SAID("THE FIRMWARE IS READY for a driver") && SAID("step 4: done"),
	    "said");
	CHECK(services_up == 3 && driver_stopped == 1 && !link_runs, "the thread has ended");
	CHECK(mhi_resets == 3, "%u resets of MHI", mhi_resets);
	quieted("step 4");
}

/* Hello is QRTR's, to everybody, as the phone's own driver says it; and what the radio wants confirmed is. */
static void
words_on_the_wire(void)
{
	static const uint32_t hello[13] = { 1, 2, 1, 0xfffffffe, 0, 20, 0xffffffff, 0xfffffffe, 2, 0, 0, 0, 0 };
	uint32_t resume[13], question[8];

	phone("wifi_step=4 wifi_pause=0");
	driver_starts = exchange;
	hakios_wifi_init();
	CHECK(radio.lengths[0] == 52 && memcmp(radio.log[0], hello, 52) == 0, "hello, %u bytes", radio.lengths[0]);
	memcpy(question, radio.log[1], sizeof(question));
	CHECK(radio.lengths[1] == 52 && question[1] == 1, "then the question");
	memcpy(resume, radio.log[2], sizeof(resume));
	CHECK(radio.lengths[2] == 52 && resume[1] == 7 && resume[6] == 7 && resume[7] == 0x4010 && resume[8] == 7 && resume[9] == 1,
	    "then \"go on\" for the answer that wanted it (type %u to %u:%#x)", resume[1], resume[6], resume[7]);
	CHECK(radio.frames == 3, "%u frames", radio.frames);
	quieted("the words");
}

/* wifi=1: beside the system's start, the driver left up with the radio, and all of it taken down at the run's end. */
static void
whole_session(void)
{
	phone("wifi=1");
	driver_starts = exchange;
	hakios_wifi_init();
	WAIT_FOR(!whole_runs, 5000);
	CHECK(SAID("THE RADIO IS UP") && !SAID("DID NOT"), "up");
	CHECK(hakios_wifi_option("wifi_lx") == 2 && hakios_wifi_option("wifi_station") == 1 && hakios_wifi_option("wifi_scan") == 0 &&
	    hakios_wifi_option("wifi_irq") == 0 && hakios_wifi_option("wifi_ba") == 1, "the driver's options");
	CHECK(link_up() && (radio.config[1] & 4) && driver_stopped == 0 && link_runs, "the radio stays");
	lck_mtx_lock(&qca_lock);
	CHECK(qca.mhi.events_taken > qca.mhi.received && !qca_irq.survey,
	    "command and transfer entries, no reporting by default");
	lck_mtx_unlock(&qca_lock);
	CHECK(dma(pool_address, 4096) != NULL && dma(0xa0fff000, 4096) == NULL, "it sees what it is shown and nothing else");
	refused_dma = 0;
	hakios_wifi_stop();
	CHECK(driver_stopped == 1 && !link_runs && SAID("the radio is off: in reset"), "taken down in order");
	quieted("a session's end");
	hakios_wifi_quiesce();
	quieted("and again");
}

/* wifi=1 in an image without the firmware: said in a line, and the radio left alone. */
static void
no_firmware(void)
{
	phone("wifi=1");
	firmware = NULL;
	hakios_wifi_init();
	CHECK(SAID("not in the small image (fw/radio/radio.bin)") && any_writes == 0 && fake_threads_started == 0, "said, and nothing done");
	CHECK(!whole_runs, "nothing runs");
}

static void
no_firmware_in_steps(void)
{
	phone("wifi_step=3 wifi_pause=0");
	firmware_size = 1000;                   /* (not a firmware) */
	hakios_wifi_init();
	CHECK(SAID("or no such file") && SAID("step 3: FAILED") && sbl_starts == 0, "said");
	quieted("no firmware");
}

/* The firmware does not come up after a restart, twice: each says so, and a third brings it. */
static int
restarts_until_it_is_there(void)
{
	unsigned failed = 0;

	exchange();
	wrong.restarts_that_fail = 2;
	for (unsigned i = 0; i < 3; i++) {
		hakios_wifi_radio_down();
		if (hakios_wifi_radio_up() != 0) {
			failed++;
			CHECK(quiet_now() == false || radio_space.on, "its context stays for the next try");
			CHECK(!pin_high(PIN_PERST_AT) && !pin_high(PIN_ENABLE_AT), "a start that failed leaves the radio in reset");
		}
	}
	CHECK(failed == 2 && qca.mhi.open, "%u failed, then it is there", failed);
	transport->close(driver_port);
	return 0;
}

static void
a_restart_that_fails(void)
{
	phone("wifi_step=5 wifi_pause=0");
	driver_starts = restarts_until_it_is_there;
	hakios_wifi_init();
	CHECK(hakios_wifi_option("wifi_lx") == 2 && hakios_wifi_option("wifi_scan") == 1, "step 5 is the driver for real, for a scan");
	CHECK(SAID("the firmware gives up as it starts") && SAID("step 5: done"), "said");
	quieted("restarts that failed");
}

/* Whatever breaks on the way in, a step at a time: the step says what, the ones after it are not tried, and the radio is off. */
static void
broken(uint32_t steps, const char *words)
{
	static char arguments[64];

	snprintf(arguments, sizeof(arguments), "wifi_step=%u wifi_pause=0", steps);
	phone(arguments);
	driver_starts = exchange;
	hakios_wifi_init();
	CHECK(SAID(words), "it says \"%s\"", words);
	CHECK(SAID("FAILED; the steps after it are not attempted") && !SAID("over after step 5"), "the step fails");
	CHECK(!link_runs && !whole_runs, "nothing of it goes on running");
	quieted(words);
}

static void breaks_domain(void) { wrong.domain_dead = true; broken(5, "its power domain does not come on"); }
static void breaks_clock(void) { wrong.clock_dead = true; broken(5, "a clock of the port does not come on"); }
static void breaks_phy(void) { wrong.phy_dead = true; broken(5, "its PHY does not get ready"); }
static void breaks_link(void) { wrong.link_dead = true; broken(5, "THE LINK DOES NOT COME UP"); }
static void breaks_name(void) { wrong.other_device = true; broken(5, "NOT A QCA6390"); }
static void breaks_msi(void) { wrong.no_msi = true; broken(5, "the radio has no MSI capability"); }
static void breaks_sbl(void) { wrong.sbl_refused = true; broken(5, "the device does not take the firmware"); }
static void breaks_sbl_later(void) { wrong.sbl_error = true; broken(5, "the first piece of the firmware gives up"); }
static void breaks_ready(void) { wrong.never_ready = true; broken(5, "the first piece of the firmware does not get ready"); }
static void breaks_m0(void) { wrong.m0_error = true; broken(5, "the device gives up on its way to M0"); }
static void breaks_amss(void) { wrong.amss_refused = true; broken(5, "the device does not take the firmware"); }
static void breaks_amss_later(void) { wrong.amss_silent = true; broken(5, "the firmware does not start"); }
static void breaks_amss_crash(void) { wrong.amss_crashes = true; broken(5, "the firmware gives up as it starts"); }
static void breaks_commands(void) { wrong.commands_silent = true; broken(5, "the device does not answer a command"); }
static void breaks_commands_refused(void) { wrong.commands_refused = true; broken(5, "the device refuses a command"); }
static void breaks_service(void) { wrong.no_service = true; broken(5, "does not tell of its service"); }
static void breaks_memory(void) { memory_most = 1u << 20; broken(5, "no memory in one piece"); }
static void breaks_memory_later(void) { memory_most = 5u << 20; broken(4, "no memory in one piece for the firmware to run in"); }

/* RPMh does not answer: no supply is there, and nothing beyond the reset pin was touched */
static void
breaks_supplies(void)
{
	rpmh_model.deaf = true;
	broken(5, "RPMh does not give smpa2");
	CHECK(port_writes == 0 && !domain_on(), "the port was not touched");
}

/* a reset of MHI's that is never answered: the reset pin ends it all the same */
static void
reset_not_answered(void)
{
	wrong.sticky_reset = true;
	phone("wifi_step=3 wifi_pause=0");
	hakios_wifi_init();
	CHECK(mhi_resets == 1 && SAID("MHI's reset not answered"), "said");
	quieted("a reset that is not answered");
}

static void
reset_disconnect(unsigned where)
{
	wrong.drop_reset = where;
	wrong.sticky_reset = true;
	phone("wifi_step=3 wifi_pause=0");
	hakios_wifi_init();
	CHECK(wrong.link_dead && mhi_resets == 1, "the link dropped during RESET");
	CHECK(SAID("MHI reset: link lost") && SAID("MHI's reset not answered"), "reported interrupted reset");
	quieted("link lost while waiting for RESET");
}

static void reset_drop_write(void) { reset_disconnect(1); }
static void reset_drop_poll(void) { reset_disconnect(2); }

/* mhi_look closes the channel before qca_thread drops qca_lock and
 * reports the event. In both tests inspect the log after the thread
 * has stopped, not while the message can still be on its way. */
/* The firmware gives up while the radio is in use: said once, what is sent then comes back at once, the end is in order. */
static int
crash_in_use(void)
{
	exchange();
	pthread_mutex_lock(&bus_mutex);
	REG(0x48) = 0xff05;
	radio_event(0, 0, 0xffu << 24, 0x20u << 16);
	pthread_mutex_unlock(&bus_mutex);
	WAIT_FOR(!qca.mhi.open, 2000);
	CHECK(transport->send(driver_port, 7, 0x4010, "x", 1) != 0, "nothing goes any more");
	transport->close(driver_port);
	return EIO;
}

static void
firmware_gives_up(void)
{
	phone("wifi_step=5 wifi_pause=0");
	driver_starts = crash_in_use;
	hakios_wifi_init();
	quieted("a firmware that gave up");
	CHECK(SAID("THE RADIO'S LINK IS GONE: THE FIRMWARE HAS GIVEN UP"), "said");
}

/* ... and when it was asked to switch off, that is how it does, and no fault */
static int
off_as_it_does(void)
{
	exchange();
	hakios_wifi_radio_off_asked();
	pthread_mutex_lock(&bus_mutex);
	radio_event(0, 0, 0xffu << 24, 0x20u << 16);
	pthread_mutex_unlock(&bus_mutex);
	WAIT_FOR(!qca.mhi.open, 2000);
	transport->close(driver_port);
	return 0;
}

static void
switched_off(void)
{
	phone("wifi_step=5 wifi_pause=0");
	driver_starts = off_as_it_does;
	hakios_wifi_init();
	quieted("switched off");
	CHECK(!SAID("THE RADIO'S LINK IS GONE") && SAID("this is how it does"), "no alarm");
}

/* QRTR DATA, QMI WLAN_MODE_REQ (0x22), TLV 1 = OFF. */
static const uint8_t mode_off[] = { 0, 5, 0, 0x22, 0, 7, 0, 1, 4, 0, 4, 0, 0, 0 };

static int
drop_at_off(void)
{
	exchange();
	hakios_wifi_radio_off_asked();
	uint32_t n;
	CHECK(!hakios_wifi_radio_registers(&n), "the driver cannot get the window after asking for OFF");
	CHECK(transport->send(driver_port, 7, 0x4010, "other", 5) != 0, "no competing message takes the last bell");
	pthread_mutex_lock(&bus_mutex);
	cut_on_off = true;
	pthread_mutex_unlock(&bus_mutex);
	CHECK(!transport->send(driver_port, 7, 0x4010, mode_off, sizeof(mode_off)), "OFF still delivered");
	lck_mtx_lock(&qca_lock);
	CHECK(stale_link && !qca.mhi.open && !qca.mhi.ready, "link sealed in the last send");
	lck_mtx_unlock(&qca_lock);
	CHECK(transport->send(driver_port, 7, 0x4010, mode_off, sizeof(mode_off)) != 0, "no second OFF");
	CHECK(lx_os_radio_io(0, 0x48, 0, &n) != 0, "a late window worker is refused");
	transport->close(driver_port);
	hakios_wifi_radio_down();
	CHECK(!late_io && !mhi_resets, "OFF must be the last endpoint access (%u late)", late_io);
	return 0;
}

static void
off_fast_drop(void)
{
	phone("wifi_step=5 wifi_pause=0");
	driver_starts = drop_at_off;
	hakios_wifi_init();
	quieted("the endpoint vanishes at OFF with DLL still active");
}

static int
remove_service(void)
{
	exchange();
	struct frame gone = { 1, 5, 7, 0xfffffffe, 0, 20, 1, 0xfffffffe, { 5, 0x45, 0x101, 7, 0x4010 } };
	lck_mtx_lock(&qca_lock);
	pthread_mutex_lock(&bus_mutex);
	radio_says(&gone, 52);
	wrong.link_dead = stale_link = true;
	pthread_mutex_unlock(&bus_mutex);
	(void)mhi_look(&qca.mhi);
	CHECK(!qca.mhi.open && !qca.mhi.ready, "no ring after disconnect");
	lck_mtx_unlock(&qca_lock);
	WAIT_FOR(services_gone, 2000);
	CHECK(services_gone, "service withdrawal still delivered");
	transport->close(driver_port);
	hakios_wifi_radio_down();
	CHECK(!late_io, "no transfer/event bell or configuration after WLFW leaves (%u late)", late_io);
	return 0;
}

static void
wlfw_fast_drop(void)
{
	phone("wifi_step=5 wifi_pause=0 wifi_mhi_start=1");
	driver_starts = remove_service;
	hakios_wifi_init();
	quieted("WLFW disconnect with DLL still active");
}

/* The previous CPU stopped with both output latches high. A new
 * session must observe BOTH low before reapplying the supplies. */
static void
inherited(bool stuck)
{
	phone("wifi_step=3 wifi_pause=0");
	model.cfg[PIN_PERST_AT] = model.cfg[PIN_ENABLE_AT] = 1u << 9;
	model.io[PIN_PERST_AT] = model.io[PIN_ENABLE_AT] = 2;
	stale_boot = true;
	stuck_perst = stuck;
	settle();
	hakios_wifi_init();
	CHECK(!early_access, "no power-up or endpoint access before cold reset (%u)", early_access);
	if (stuck) {
		CHECK(!sbl_starts && !port_writes && !pin_high(PIN_ENABLE_AT), "stuck PERST: no training, enable low");
	} else {
		CHECK(disabled_before_start && sbl_starts == 1, "radio held off before new start");
		quieted("fresh start after panic");
	}
}

static void previous_panic(void) { inherited(false); }
static void perst_stuck(void) { inherited(true); }

static int
close_and_reopen(void)
{
	exchange();
	hakios_wifi_radio_off_asked();
	/* mode + optional hw_debug, as in a real request. */
	uint8_t off[18];
	memcpy(off, mode_off, sizeof(mode_off));
	off[5] = 11;
	memcpy(off + 14, (uint8_t[]){ 0x10, 1, 0, 0 }, 4);
	CHECK(!transport->send(driver_port, 7, 0x4010, off, sizeof(off)), "OFF with option");
	hakios_wifi_radio_down();
	CHECK(!mhi_resets && !pin_high(PIN_PERST_AT), "no RESET after OFF");
	CHECK(hakios_wifi_radio_up() == 0, "retrain may reopen the endpoint");
	WAIT_FOR(services_up == 2, 2000);
	CHECK(services_up == 2 && hakios_wifi_radio_registers(&(uint32_t){ 0 }) == BAR_AT, "fresh window");
	transport->close(driver_port);
	return 0;
}

static void
off_restart(void)
{
	phone("wifi_step=5 wifi_pause=0 wifi_mhi_start=1");
	driver_starts = close_and_reopen;
	hakios_wifi_init();
	quieted("retrain after a sealed endpoint");
}

static int
legacy_off(void)
{
	exchange();
	hakios_wifi_radio_off_asked();
	CHECK(!transport->send(driver_port, 7, 0x4010, mode_off, sizeof(mode_off)), "legacy OFF");
	transport->close(driver_port);
	return 0;
}

static void
off_opt_out(void)
{
	phone("wifi_step=5 wifi_pause=0 wifi_off_guard=0");
	driver_starts = legacy_off;
	hakios_wifi_init();
	CHECK(mhi_resets == 1 && !SAID("endpoint closed"), "comparison keeps the old handshake");
	quieted("comparison");
}

static void
panic_no_dbi(void)
{
	phone("wifi=1");
	driver_starts = exchange;
	hakios_wifi_init();
	WAIT_FOR(!whole_runs, 5000);
	CHECK(link_up(), "test requires a live link");
	/* Freeze the receiver as on the one remaining CPU. */
	lck_mtx_lock(&qca_lock);
	panic_check = true;
	hakios_wifi_quiesce();
	CHECK(!panic_io, "panic made %u endpoint or DBI accesses", panic_io);
	quieted("panic with a live port");
	lck_mtx_unlock(&qca_lock);
}

/* What the radio writes is not believed: a place outside its ring, a message in no buffer, one too long, one never given. */
static int
lies(void)
{
	const struct {
		const char *what;
		unsigned kind;
		const char *said;
	} told[] = {
		{ "a place outside the ring", 0, "is not in it" }, { "a place between two entries", 1, "is not in it" },
		{ "a message in no buffer of ours", 2, "given no buffer" }, { "a message longer than a buffer", 3, "given no buffer" },
		{ "a message gone that was not given", 4, "was not given to it" },
	};

	for (unsigned i = 0; i < sizeof(told) / sizeof(told[0]); i++) {
		uint64_t base, in;

		CHECK(hakios_wifi_radio_up() == 0, "up for %s", told[i].what);
		WAIT_FOR(hellos == i + 1, 2000);
		pthread_mutex_lock(&bus_mutex);
		base = table_address(0x60, 1, 3);
		in = table_address(0x58, 21, 3);
		if (told[i].kind == 0) {
			dma_put(table_at(0x60, 1, 7), (uint32_t)base + 0x100000);
		} else if (told[i].kind == 1) {
			dma_put(table_at(0x60, 1, 7), (uint32_t)base + 8);
		} else {
			radio_event(1, told[i].kind == 2 ? in + 31 * 16 * 64 : told[i].kind == 3 ? in + radio.in_read * 16 : 0xa0000000, 2u << 24 |
			    (told[i].kind == 3 ? 0xffff : 52), (told[i].kind == 4 ? 20u : 21u) << 24 | 0x22u << 16);
		}
		pthread_mutex_unlock(&bus_mutex);
		WAIT_FOR(!qca.mhi.open, 2000);
		CHECK(!qca.mhi.open && qca.mhi.broken != NULL && strstr(qca.mhi.broken, told[i].said) != NULL, "%s ends the link (%s)",
		    told[i].what, qca.mhi.broken != NULL ? qca.mhi.broken : "not at all");
		hakios_wifi_radio_down();
	}
	return 0;
}

static void
the_radio_lies(void)
{
	phone("wifi_step=5 wifi_pause=0");
	driver_starts = lies;
	hakios_wifi_init();
	CHECK(SAID("step 5: done"), "through all of them");
	quieted("lies");
}

/* A radio that takes no messages: 31 places, then the 32nd waits and is told so; the end does not wait with it. */
static int
not_taken(void)
{
	unsigned given = 0;

	exchange();
	wrong.holds_messages = true;
	fake_delay_divisor = 100000;
	while (transport->send(driver_port, 7, 0x4010, "hello", 6) == 0 && given < 100) {
		given++;
	}
	CHECK(given == 31, "%u messages found a place", given);
	/* ... and taken again, they all go, in their order */
	wrong.holds_messages = false;
	pthread_mutex_lock(&bus_mutex);
	radio_takes();
	pthread_mutex_unlock(&bus_mutex);
	WAIT_FOR(answers >= 32, 3000);
	CHECK(answers == 32, "%u answers", answers);
	CHECK(transport->send(driver_port, 7, 0x4010, "again", 6) == 0, "and there is room again");
	fake_delay_divisor = 1000;
	transport->close(driver_port);
	return 0;
}

static void
rings_go_round(void)
{
	phone("wifi_step=5 wifi_pause=0");
	driver_starts = not_taken;
	hakios_wifi_init();
	quieted("a full ring");
}

/* Many messages each way: every ring goes round several times, and nothing is lost or doubled. */
static int
many(void)
{
	exchange();
	for (unsigned i = 0; i < 700; i++) {
		uint32_t question[4] = { i, ~i, i * 7, 0 };
		unsigned before = answers;

		CHECK(transport->send(driver_port, 7, 0x4010, question, 13) == 0, "message %u", i);
		WAIT_FOR(answers == before + 1, 2000);
		if (answers != before + 1 || memcmp(answer, question, 13) != 0) {
			CHECK(false, "answer %u", i);
			break;
		}
	}
	transport->close(driver_port);
	return 0;
}

static void
seven_hundred_messages(void)
{
	phone("wifi_step=5 wifi_pause=0");
	driver_starts = many;
	hakios_wifi_init();
	CHECK(frames_in > 700, "%u frames from the radio", frames_in);
	quieted("many messages");
}

static unsigned stop_took_ms;

/* The run ends while the firmware is waited for: the step gives up at once, and the end is in order. */
static void *
ends_the_run(void *argument __unused)
{
	struct timespec from, to;

	WAIT_FOR(sbl_starts == 1, 5000);
	usleep(20000);
	clock_gettime(CLOCK_MONOTONIC, &from);
	hakios_wifi_stop();
	clock_gettime(CLOCK_MONOTONIC, &to);
	stop_took_ms = (unsigned)((to.tv_sec - from.tv_sec) * 1000 + (to.tv_nsec - from.tv_nsec) / 1000000);
	return NULL;
}

static void
the_run_ends_meanwhile(void)
{
	pthread_t other;

	wrong.never_ready = true;
	phone("wifi=1 wifi_loud=1");
	fake_delay_divisor = 5;                 /* (the 20 s that the first piece has are four) */
	pthread_create(&other, NULL, ends_the_run, NULL);
	hakios_wifi_init();
	pthread_join(other, NULL);
	CHECK(!whole_runs && SAID("the run ends"), "given up");
	CHECK(stop_took_ms < 1500, "the wait for the firmware is not sat out: the end took %u ms", stop_took_ms);
	quieted("a run that ends meanwhile");
}

/*
 * A panic at any point of the way in, or while the radio is up: the kernel goes back to the loader from where it is, with one
 * processor, whoever holds a lock never letting it go. The radio must be off after hakios_wifi_quiesce(), without one access that
 * nobody answers. Each in a process of its own, at every 7th write of all there are.
 */
static unsigned panics_at;

/* (on the thread that made the write, which has the bus: nobody else reaches it from here on) */
static void
panics(void)
{
	hakios_wifi_quiesce();
	failures = 0;
	CHECK(hung == 0, "a panic at write %u: an access nobody answers, at %#x", panics_at, last_stray);
	CHECK(quiet_now(), "a panic at write %u: the radio is not off", panics_at);
	_exit(failures != 0);
}

static void
panic_enabling_dma(void)
{
	phone("wifi_step=3 wifi_pause=0");
	panic_now = panics;
	cut_at_sctlr = true;
	hakios_wifi_init();
	CHECK(false, "did not reach the enabling write");
}

static unsigned
writes_of_all(const char *arguments)
{
	int pipes[2], status;
	unsigned count = 0;
	pid_t child;

	if (pipe(pipes) != 0 || (child = fork()) < 0) {
		return 0;
	}
	if (child == 0) {
		phone(arguments);
		driver_starts = exchange_and_restart;
		hakios_wifi_init();
		(void)!write(pipes[1], &any_writes, sizeof(any_writes));
		_exit(0);
	}
	(void)!read(pipes[0], &count, sizeof(count));
	waitpid(child, &status, 0);
	return count;
}

static void
a_panic_anywhere(void)
{
	const char *arguments = "wifi_step=5 wifi_pause=0";
	unsigned all = writes_of_all(arguments), bad = 0, tried = 0;

	CHECK(all > 1000, "%u writes in a whole run", all);
	for (unsigned at = 1; at < all; at += 7, tried++) {
		pid_t child = fork();
		int status = 0;

		if (child == 0) {
			phone(arguments);
			driver_starts = exchange_and_restart;
			panic_now = panics;
			panics_at = writes_to_go = at;
			hakios_wifi_init();
			_exit(0);                       /* (a run of fewer writes than the first: the threads take turns otherwise) */
		}
		waitpid(child, &status, 0);
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			fprintf(stderr, "FAIL a panic at write %u: the kernel does not come back (%#x)\n", at, (unsigned)status);
			bad++;
		}
	}
	CHECK(bad == 0, "%u of %u panics leave the radio on", bad, tried);
	fprintf(stderr, "%u panics\n", tried);
}

static void
alioth_station(void)
{
	struct hakios_board b = { .name = "alioth", .soc = "sm8250", .features = HAKIOS_HAS_WIFI_QCA6390,
		.wifi = { .radio_model = LX_RADIO_QCA6390 } };

	board = "phone-i2c";
	boot_args = "wifi_mimo=1 wifi_ht_ampdu=3";
	CHECK(!alioth_station_option(&b, "wifi_mimo"), "no change to individual steps");
	whole = true;
	CHECK(!hakios_wifi_option("wifi_mimo") && !hakios_wifi_option("wifi_ht_ampdu"), "other PCIe board");
	CHECK(alioth_station_option(&b, "wifi_mimo") == 1 && alioth_station_option(&b, "wifi_ht_ampdu") == 3,
	    "K40, two streams and a 64 KiB aggregate");
	boot_args = "wifi_prefer5=1";
	CHECK(alioth_station_option(&b, "wifi_prefer5") == 1 && !hakios_wifi_option("wifi_prefer5") &&
	    !alioth_station_option(&b, "wifi_mimo"), "band choice is a separate, board-specific request");
	boot_args = "wifi_prefer5=2";
	CHECK(!alioth_station_option(&b, "wifi_prefer5"), "no other number selects the preference");
	boot_args = "wifi_prefer5=0";
	CHECK(!alioth_station_option(&b, "wifi_prefer5"), "nought turns the preference off");
	boot_args = "wifi_mimo=1 wifi_ht_ampdu=3";
	b.wifi.radio_model = LX_RADIO_WCN6750;
	CHECK(!alioth_station_option(&b, "wifi_ht_ampdu"), "other radio");
	b.wifi.radio_model = LX_RADIO_QCA6390;
	boot_args = "wifi_mimo=2 wifi_ht_ampdu=4";
	CHECK(!alioth_station_option(&b, "wifi_mimo") && !alioth_station_option(&b, "wifi_ht_ampdu"), "out of bounds");
	boot_args = "";
	CHECK(!alioth_station_option(&b, "wifi_mimo") && !alioth_station_option(&b, "wifi_ht_ampdu"), "default off");
	CHECK(alioth_station_option(&b, "wifi_prefer5") == 1 && !hakios_wifi_option("wifi_prefer5"),
	    "5 GHz is favoured on this board unless told otherwise");
	CHECK(alioth_station_option(&b, "wifi_m4_ack") == 1 && !hakios_wifi_option("wifi_m4_ack"),
	    "the keys wait for message 4's acknowledgement on this board, on others at a boot argument's word");
	boot_args = "wifi_m4_ack=1";
	CHECK(hakios_wifi_option("wifi_m4_ack") == 1, "another board asked to wait");
	boot_args = "wifi_m4_ack=0";
	CHECK(!hakios_wifi_option("wifi_m4_ack"), "nought keeps the fixed pause");
	boot_args = "";
	CHECK(alioth_station_option(&b, "wifi_off_ms") == 100 && !hakios_wifi_option("wifi_off_ms"),
	    "the radio is off for 100 ms before its firmware is started again on this board");
	boot_args = "wifi_off_ms=250";
	CHECK(hakios_wifi_option("wifi_off_ms") == 250, "or for what a boot argument says, on any");
	boot_args = "wifi_off_ms=0";
	CHECK(!hakios_wifi_option("wifi_off_ms"), "nought: at once");
}

/* What the driver itself is told on this board, by the way it asks (the board is looked up once a process: a scenario alone). */
static void
alioth_defaults(void)
{
	board = "alioth";
	boot_args = "";
	whole = true;
	CHECK(hakios_wifi_option("wifi_off_ms") == 100, "off for 100 ms before the firmware is started again");
	CHECK(hakios_wifi_option("wifi_m4_ack") == 1, "the keys wait for message 4's acknowledgement");
	CHECK(hakios_wifi_option("wifi_early") == 1, "message 1 is left alone until the driver knows of the association");
	CHECK(hakios_wifi_option("wifi_prefer5") == 1, "5 GHz is favoured");
	boot_args = "wifi_off_ms=0 wifi_m4_ack=0 wifi_prefer5=0";
	CHECK(!hakios_wifi_option("wifi_off_ms") && !hakios_wifi_option("wifi_m4_ack") && !hakios_wifi_option("wifi_prefer5"),
	    "and each can be left out");
	boot_args = "wifi_early=2";
	CHECK(hakios_wifi_option("wifi_early") == 2, "or message 1 kept and answered then");
	boot_args = "wifi_early=0";
	CHECK(!hakios_wifi_option("wifi_early"), "or answered at once");
}

/* A board without the radio: the arguments do nothing to a port it does not have. */
static void
another_board(void)
{
	which_board = "phone-keys";
	phone("wifi_step=3 wifi=1 wifi_pause=0");
	hakios_wifi_init();
	CHECK(any_writes == 0 && hung == 0 && SAID("this is not one"), "left alone");
}

/* The files the driver asks for by Linux's names, and one it has not. */
static void
the_drivers_files(void)
{
	uint64_t size = 0;

	phone("");
	CHECK(hakios_wifi_driver_file("ath11k/QCA6390/hw2.0/board.bin", &size) == board_file && size == sizeof(board_file), "the board's data");
	CHECK(hakios_wifi_driver_file("ath11k/QCA6390/hw2.0/regdb.bin", &size) == rules_file, "the rules");
	CHECK(hakios_wifi_driver_file("m3.bin", &size) == sleep_file && size == sizeof(sleep_file), "the program for its sleep");
	CHECK(hakios_wifi_driver_file("ath11k/QCA6390/hw2.0/board-2.bin", &size) == NULL &&
	    hakios_wifi_driver_file("ath11k/QCA6390/hw2.0/amss.bin", &size) == NULL, "and no other");
}

/* The GIC model owns precisely the three MHI lines. Their handler may
 * run as soon as attach unmasks the line, before it returns. */
static struct {
	unsigned attempts, detached, refuse;
	void (*handler[3])(void *, uint32_t);
} mhi_lines;

kern_return_t
gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *, uint32_t), void *context)
{
	unsigned i = intid - 800u;

	CHECK(i < 3 && edge && handler && !context, "MHI rising edge only");
	if (i >= 3 || !handler) return KERN_FAILURE;
	CHECK(!mhi_lines.handler[i], "no duplicate registration");
	if (++mhi_lines.attempts == mhi_lines.refuse) return KERN_FAILURE;
	mhi_lines.handler[i] = handler;
	handler(context, intid);
	return KERN_SUCCESS;
}

void
gic_v3_spi_detach(uint32_t intid)
{
	unsigned i = intid - 800u;

	CHECK(i < 3 && mhi_lines.handler[i], "detach only an owned line");
	if (i < 3) {
		mhi_lines.handler[i] = NULL;
		mhi_lines.detached++;
	}
}

static void
mhi_for_irq(void)
{
	board = "alioth";
	boot_args = "wifi=1 wifi_irq=2";
	whole = link_wanted = link_runs = qca.on = true;
	qca.mhi.ready = qca.mhi.open = qca.port.master = true;
	qca.port.msi = MSI_AT;
}

static void
mhi_irq_options(void)
{
	mhi_for_irq();
	const struct hakios_board *original = hakios_board();
	CHECK(original != NULL, "generated K40 board");
	if (!original) return;
	struct hakios_board bad = *original;
	found = &bad;
	bad.pcie.msi_spi++;
	qca_irq_start();
	bad = *original;
	bad.pcie.msi_register += 4;
	qca_irq_start();
	bad = *original;
	bad.wifi.radio_model = LX_RADIO_WCN6750;
	qca_irq_start();
	bad = *original;
	bad.name = "phone-i2c";
	qca_irq_start();
	found = original;
	whole = false;
	qca_irq_start();
	whole = true;
	qca.mhi.open = false;
	qca_irq_start();
	qca.mhi.open = true;
	qca.port.master = false;
	qca_irq_start();
	qca.port.master = true;
	ending = true;
	qca_irq_start();
	ending = false;
	const char *args[] = { "wifi=1", "wifi=1 wifi_irq=0", "wifi=1 wifi_irq=1", "wifi=1 wifi_irq=3" };
	for (unsigned i = 0; i < sizeof(args) / sizeof(args[0]); i++) {
		boot_args = args[i];
		qca_irq_start();
	}
	CHECK(!mhi_lines.attempts && !qca_irq_idle(100), "poll unless explicitly requested on the verified layout");
}

/* Collect a real no-interrupt baseline without opening an interrupt line. */
static void
poll_stats(void)
{
	struct qca_survey s = { 0 };
	struct qca_sample next;

	mhi_for_irq();
	boot_args = "wifi=1 wifi_irq_stats=1";
	CHECK(!hakios_wifi_option("wifi_irq_stats"), "poll baseline requires an explicit mode");
	boot_args = "wifi=1 wifi_irq=0 wifi_irq_stats=1";
	CHECK(!hakios_wifi_option("wifi_irq") && hakios_wifi_option("wifi_irq_stats"), "survey the unchanged poll loop");
	qca_irq_start();
	CHECK(qca_irq.survey && !qca_irq.survey_mode && !qca_irq.attached && !mhi_lines.attempts && !qca_irq_idle(99), "no MHI interrupt or sleep");
	mock_lx = (struct hakios_lx_irq_stats){ .link_us = 4, .irq_us = UINT64_MAX, .rings_us = 7 };
	CHECK(qca_survey_look(&s, &next, 0), "poll baseline");
	qca_survey_report(&s, &next);
	CHECK(!qca_survey_look(&s, &next, 9999999) && !SAID("wifi-irq:"), "no premature zero-mode window");
	mock_lx.link_us += 40;
	mock_lx.rings_us += 80;
	CHECK(qca_survey_look(&s, &next, 10000000), "poll interval");
	qca_survey_report(&s, &next);
	CHECK(SAID("wifi-irq: mode=0 span_us=10000000 looks=2") &&
	    SAID("ce_irq=-1 dp_irq=-1 link_cpu_us=40 irq_cpu_us=-1 rings_cpu_us=80"), "time the two workers and preserve unavailable counters");
	qca.starts++;
	CHECK(qca_survey_look(&s, &next, 10000001), "restart takes a baseline");
	qca_survey_report(&s, &next);
	CHECK(!SAID("span_us=1 "), "no delta across firmware restart");
}

static void
irq_stats(void)
{
	struct qca_survey s = { 0 };
	struct qca_sample next;
	mhi_for_irq();
	const char *off[] = { "wifi=1 wifi_irq=1", "wifi=1 wifi_irq_stats=1", "wifi=1 wifi_irq=3 wifi_irq_stats=1",
	                      "wifi=1 wifi_irq=1 wifi_irq_stats=2" };
	for (unsigned i = 0; i < sizeof(off) / sizeof(off[0]); ++i) {
		boot_args = off[i];
		qca_irq_start();
		CHECK(!qca_irq.survey, "explicit supported modes only");
	}
	boot_args = "wifi=1 wifi_irq=1 wifi_irq_stats=1";
	const struct hakios_board *b = hakios_board();
	CHECK(b, "generated board");
	if (!b) return;
	struct hakios_board other = *b;
	other.name = "phone-i2c";
	CHECK(!alioth_station_option(&other, "wifi_irq_stats"), "not for another PCIe board");
	whole = false;
	CHECK(!hakios_wifi_option("wifi_irq_stats"), "not for steps");
	whole = true;
	qca_irq_start();
	CHECK(qca_irq.survey && qca_irq.survey_mode == 1 && !mhi_lines.attempts, "mode one attaches no MHI handlers");
	mock_lx = (struct hakios_lx_irq_stats){ .ce = 30, .dp = 22, .vectors = (1u << 3) | (1u << 14),
	    .link_us = 200, .irq_us = 100, .rings_us = 350 };
	qca.mhi.events_taken = UINT32_MAX - 1;
	CHECK(qca_survey_look(&s, &next, 10), "baseline");
	qca_survey_report(&s, &next);
	CHECK(!qca_survey_look(&s, &next, 10000009) && !SAID("wifi-irq:"), "no premature output");
	qca.mhi.events_taken = 2;
	qca.mhi.received = 1;
	mock_lx.ce += 7;
	mock_lx.dp += 12;
	mock_lx.link_us += 45;
	mock_lx.irq_us += 207;
	mock_lx.rings_us += 31;
	s.wait_us = 9123456;
	CHECK(qca_survey_look(&s, &next, 10000010), "ten seconds");
	qca_survey_report(&s, &next);
	CHECK(SAID("wifi-irq: mode=1 span_us=10000000 looks=2 wait_us=9123456 idle_waits=0 mhi_irq=0 mhi_entries=4 mhi_rx=1") &&
	    SAID("ce_irq=7 dp_irq=12 link_cpu_us=45 irq_cpu_us=207 rings_cpu_us=31"),
	    "MHI delta wraps, waits and CPU distinct, CE and DP separate");
	mock_lx.rings_generation++;
	mock_lx.vectors = 0;
	mock_lx.irq_us = UINT64_MAX;
	CHECK(qca_survey_look(&s, &next, 20100010), "overdue");
	qca_survey_report(&s, &next);
	CHECK(SAID("span_us=10100000 looks=1 wait_us=0") &&
	    SAID("ce_irq=-1 dp_irq=-1 link_cpu_us=0 irq_cpu_us=-1 rings_cpu_us=-1"), "window reset and unknown sources");

	qca.starts++;
	qca.mhi.received = qca.mhi.events_taken = 0;
	CHECK(qca_survey_look(&s, &next, 20100012), "new firmware needs a fresh baseline");
	qca_survey_report(&s, &next);
	CHECK(!SAID("span_us=2 ") && s.last.starts == qca.starts, "no unsigned delta across a restart");

	boot_args = "wifi=1 wifi_irq=2 wifi_irq_stats=1";
	qca_irq_start();
	CHECK(qca_irq.survey && qca_irq.survey_mode == 2 && qca_irq.attached == 3, "normal mode two");
	if (qca_irq.attached != 3) return;
	s = (struct qca_survey){ 0 };
	CHECK(qca_survey_look(&s, &next, 5), "mode two baseline");
	qca_survey_report(&s, &next);
	mhi_lines.handler[2](NULL, 802);
	mhi_lines.handler[0](NULL, 800);
	qca.mhi.received++;
	qca.mhi.events_taken++;
	CHECK(qca_irq_idle(11), "receive verified");
	qca_irq.waits++;
	CHECK(qca_survey_look(&s, &next, 10000005), "mode two interval");
	qca_survey_report(&s, &next);
	CHECK(SAID("wifi-irq: mode=2") && SAID("idle_waits=1 mhi_irq=2 mhi_entries=1 mhi_rx=1 attached=3 verified=1"),
	    "delivered MHI edges differ from entries");
	qca.mhi.received++;
	CHECK(!qca_irq_idle(12) && !qca_irq.attached && qca_irq.survey && qca_irq.survey_mode == 2, "poll fallback retains survey");
	CHECK(qca_survey_look(&s, &next, 20000005), "mode two after fallback");
	qca_survey_report(&s, &next);
	CHECK(SAID("mhi_irq=0 mhi_entries=0 mhi_rx=1 attached=0 verified=0"), "fallback visible");
}

static void
mhi_irq_partial(void)
{
	mhi_for_irq();
	for (unsigned i = 1; i <= 3; i++) {
		mhi_lines.attempts = mhi_lines.detached = 0;
		mhi_lines.refuse = i;
		qca_irq_start();
		CHECK(mhi_lines.attempts == i && mhi_lines.detached == i - 1 && !qca_irq.attached,
		    "rollback after refusal at line %u", i);
		CHECK(!qca_irq_idle(100), "partial setup keeps polling");
	}
}

static void
mhi_irq_wakeup(void)
{
	mhi_for_irq();
	qca_irq_start();
	CHECK(qca_irq.attached == 3 && !qca_irq_idle(100), "attachment alone does not extend waits");
	if (qca_irq.attached != 3) return;
	mhi_lines.handler[0](NULL, 800);
	mhi_lines.handler[1](NULL, 801);
	qca.mhi.received++;
	CHECK(!qca_irq_idle(20), "early or non-transfer edges do not verify RX");
	mhi_lines.handler[2](NULL, 802);
	CHECK(!qca_irq_idle(20), "a send completion alone does not verify RX");
	mhi_lines.handler[2](NULL, 802);
	qca.mhi.received++;
	CHECK(!qca_irq_idle(0) && qca_irq.verified && !qca_irq_idle(10) && qca_irq_idle(11),
	    "verified RX and ten quiet looks before a longer wait");
	uint32_t before = qca_irq.generation;
	mhi_lines.handler[2](NULL, 802);
	qca_irq_wait(before);
	CHECK(!qca_irq.waits, "an edge between polling and sleeping cancels the wait");
	qca_irq_wait(qca_irq.generation);
	CHECK(qca_irq.waits == 1, "quiet wait has a timeout");
	before = qca_irq.generation;
	qca_irq_kick();
	qca_irq_wait(before);
	link_wanted = false;
	qca_irq_wait(qca_irq.generation);
	CHECK(qca_irq.waits == 1, "a send or stop prevents sleep");
	qca_irq_off("stop");
	qca_irq_off("already stopped");
	CHECK(!qca_irq.attached && !qca_irq.verified && mhi_lines.detached == 3, "stop drains once");
}

static void
mhi_irq_silent(void)
{
	mhi_for_irq();
	qca_irq_start();
	for (unsigned i = 1; i <= QCA_MHI_PROBE; i++) {
		CHECK(!qca_irq_idle(i), "no transfer evidence, no extended wait");
	}
	CHECK(mhi_lines.detached == 3 && !qca_irq.attached && !qca_irq.waits, "unverified lines released");
}

static void
mhi_irq_lost(void)
{
	mhi_for_irq();
	qca_irq_start();
	CHECK(qca_irq.attached == 3, "three vectors");
	if (qca_irq.attached != 3) return;
	mhi_lines.handler[2](NULL, 802);
	qca.mhi.received++;
	CHECK(qca_irq_idle(11), "verified");
	qca.mhi.received++;
	CHECK(!qca_irq_idle(11) && !qca_irq.verified && !qca_irq.attached && mhi_lines.detached == 3,
	    "a receive found only by polling revokes longer waits");
	CHECK(!qca_irq_idle(100), "no automatic rearm");
}

/* The EE register can run ahead of its event and the new M0. No
 * command is accepted in that interval. Exercise the real wifi=1 path. */
static void
start_checked(bool success, unsigned starts)
{
	phone("wifi=1 wifi_mhi_start=1");
	driver_starts = exchange;
	hakios_wifi_init();
	WAIT_FOR(!whole_runs, 6000);
	CHECK(!whole_runs && !!SAID("THE RADIO IS UP") == success, "bring-up result");
	CHECK(sbl_starts == starts && !wrong.premature, "%u boots, %u premature commands", sbl_starts, wrong.premature);
	CHECK(SAID("wifi-start:") && !!SAID("retry 1/1") == (starts == 2 || wrong.drop_command), "live stages and one retry");
	if (!success) CHECK(!link_runs && !hellos, "nothing to deliver");
	hakios_wifi_stop();
	quieted("checked boot");
}
static void
lost_window(void)
{
	unsigned value = 0;

	phone("wifi=1 wifi_mhi_start=1");
	driver_starts = exchange;
	hakios_wifi_init();
	WAIT_FOR(!whole_runs, 5000);
	CHECK(qca.mhi.open && !lx_os_radio_io(0, MHI_REG_STATUS, 0, &value) && value == 0x201, "running");
	wrong.link_dead = true;
	CHECK(lx_os_radio_io(0x4000003fu, 0x8031c, 0, &value) == ENXIO && !value, "no read on link loss");
	wrong.link_dead = false;
	CHECK(lx_os_radio_io(0, 0x38, 1, &value) == ENXIO && !qca.mhi.open, "no resurrection without training");
	hakios_wifi_stop();
	CHECK(lx_os_radio_io(0, 0x38, 1, &value) == ENXIO, "no access through a cached mapping after stop");
	quieted("late driver access");
}
static void
warm_mission(void)
{
	phone("wifi_step=5 wifi_pause=0 wifi_mhi_start=1");
	driver_starts = exchange_and_restart;
	wrong.need_bells = wrong.stale_bhie = true;
	hakios_wifi_init();
	CHECK(!wrong.premature && sbl_starts == 3 && services_up == 3, "new image sequence, live ERs and channels after each reset");
	quieted("two warm restarts");
}
static void late_mission(void) { wrong.late_ee = 23; wrong.late_m0 = 12; wrong.need_bells = true; start_checked(true, 1); }
static void no_mission(void) { wrong.suppress_ee = true; start_checked(false, 2); }
static void late_command(void) { wrong.ignore_starts = 1; start_checked(true, 2); }
static void silent_command(void) { wrong.commands_silent = true; start_checked(false, 2); }
static void stale_command(void) { wrong.stale_event = 1; start_checked(false, 2); }
static void lost_doorbell(void)
{
	wrong.drop_command = 1;
	start_checked(false, 1); /* second train cannot find the absent endpoint */
	CHECK(wrong.link_dead && SAID("retry 1/1"), "lost link, retrained once");
}

static const struct {
	const char *name;
	void (*run)(void);
} scenarios[] = {
	{ "warm_mission", warm_mission }, { "lost_window", lost_window }, { "late_mission", late_mission }, { "no_mission", no_mission },
	{ "late_command", late_command }, { "silent_command", silent_command },
	{ "stale_command", stale_command }, { "lost_doorbell", lost_doorbell },
	{ "nothing_asked", nothing_asked },
	{ "look", look },
	{ "look_at_a_port_left_on", look_at_a_port_left_on },
	{ "look_finds_a_wrong_supply", look_finds_a_wrong_supply },
	{ "link_and_name", link_and_name },
	{ "firmware_runs", firmware_runs },
	{ "a_table_of_junk", a_table_of_junk },
	{ "talk_and_restart", talk_and_restart },
	{ "words_on_the_wire", words_on_the_wire },
	{ "whole_session", whole_session },
	{ "no_firmware", no_firmware },
	{ "no_firmware_in_steps", no_firmware_in_steps },
	{ "a_restart_that_fails", a_restart_that_fails },
	{ "breaks_supplies", breaks_supplies },
	{ "breaks_domain", breaks_domain },
	{ "breaks_clock", breaks_clock },
	{ "breaks_phy", breaks_phy },
	{ "breaks_link", breaks_link },
	{ "breaks_name", breaks_name },
	{ "breaks_msi", breaks_msi },
	{ "breaks_sbl", breaks_sbl },
	{ "breaks_sbl_later", breaks_sbl_later },
	{ "breaks_ready", breaks_ready },
	{ "breaks_m0", breaks_m0 },
	{ "breaks_amss", breaks_amss },
	{ "breaks_amss_later", breaks_amss_later },
	{ "breaks_amss_crash", breaks_amss_crash },
	{ "breaks_commands", breaks_commands },
	{ "breaks_commands_refused", breaks_commands_refused },
	{ "breaks_service", breaks_service },
	{ "breaks_memory", breaks_memory },
	{ "breaks_memory_later", breaks_memory_later },
	{ "reset_not_answered", reset_not_answered },
	{ "reset_drop_write", reset_drop_write },
	{ "reset_drop_poll", reset_drop_poll },
	{ "firmware_gives_up", firmware_gives_up },
	{ "switched_off", switched_off },
	{ "off_fast_drop", off_fast_drop }, { "wlfw_fast_drop", wlfw_fast_drop },
	{ "panic_enabling_dma", panic_enabling_dma }, { "off_restart", off_restart }, { "off_opt_out", off_opt_out },
	{ "previous_panic", previous_panic }, { "perst_stuck", perst_stuck }, { "panic_no_dbi", panic_no_dbi },
	{ "the_radio_lies", the_radio_lies },
	{ "rings_go_round", rings_go_round },
	{ "seven_hundred_messages", seven_hundred_messages },
	{ "the_run_ends_meanwhile", the_run_ends_meanwhile },
	{ "a_panic_anywhere", a_panic_anywhere },
	{ "alioth_station", alioth_station },
		{ "alioth_defaults", alioth_defaults },
	{ "another_board", another_board },
	{ "the_drivers_files", the_drivers_files },
	{ "mhi_irq_silent", mhi_irq_silent },
	{ "irq_stats", irq_stats }, { "poll_stats", poll_stats },
	{ "mhi_irq_options", mhi_irq_options }, { "mhi_irq_partial", mhi_irq_partial },
	{ "mhi_irq_wakeup", mhi_irq_wakeup }, { "mhi_irq_lost", mhi_irq_lost },
};

int
main(int argc, char **argv)
{
	if (argc < 2) {
		for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
			printf("%s\n", scenarios[i].name);
		}
		return 0;
	}
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (strcmp(argv[1], scenarios[i].name) == 0) {
			if (freopen("/dev/null", "w", stdout) == NULL) {
				return 2;
			}
			scenarios[i].run();
			if (failures) {
				fprintf(stderr, "%s", log_text);
			}
			fprintf(stderr, "%-28s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}
