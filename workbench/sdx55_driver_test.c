/*
 * An SDX55 modem behind a PCIe port of its own, brought up, served and taken down by the kernel's own driver
 * (drivers/board/sdx55.c with board/sdx55_pcie.h, board/mhi_sdx55.h, board/sahara.h, and board/gnss.c over board/loc.c, compiled
 * as they are), against a model of everything on the way: the PMIC arbiter with the modem's power-on block, the port's
 * switches in the clock controller, the pins, RPMh, the port and its PHY, the link, the SMMU with the driver's own page tables,
 * and the modem -- its configuration space, its boot ROM, MHI with its rings in memory, the Sahara side of its loader, and in
 * its system the router's first words, a management and a location service, its files over TFTP and its file system's copies.
 * On a test phone wired otherwise than the one phone that has the modem.
 *
 * The model is strict where the hardware is: a register of the port reached while its power domain or clocks are off, or one of
 * the modem's while the link is down, is an access that hangs the bus (`hung'), and no scenario may have one; the modem reaches
 * memory only through the port's table of streams, a match register and a context that is on, where a page of the driver's
 * tables says so. Its boot ROM refuses a program that is not the file's bytes, and any while it cannot raise an interrupt, as
 * the real one does. What every end must leave is the same everywhere (quieted()): the modem in reset, no request of its
 * passed on, the SMMU and the port's clocks and domain as they were found.
 *
 *   sdx55_driver_test SCENARIO      one scenario a process: the driver keeps its state in statics
 */
#include <sys/wait.h>
#include <unistd.h>

#include "fakekernel.h"
#include "board/board.h"
#include "spmi_model.h"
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
#define PARF_AT         0x02d10000u
#define PHY_AT          0x02d16000u
#define DBI_AT          0x54000000u
#define ATU_AT          0x54001000u
#define CONFIG_AT       0x54100000u
#define BAR_AT          0x54300000u
#define STREAMS         0x1e00u                 /* the port's; the modem's is 5 on */
#define NODE_A          2u                      /* the modem's two processors' nodes */
#define NODE_B          3u

static uint32_t gcc_regs[GCC_BYTES / 4], smmu_regs[SMMU_BYTES / 4], parf[0x3000 / 4], phy[0x2000 / 4], dbi[0x1000 / 4], atu[0x1000 / 4];
static pthread_mutex_t bus_mutex;               /* one access at a time, whoever makes it: a recursive one */
static struct spmi_peripheral pon = { .id = 0x909, .reg = { [4] = 0x01, [5] = 0x14 } };

/* what a scenario breaks */
static struct {
	bool domain_dead, clock_dead, phy_dead, link_dead, other_device, no_msi, no_capability;
	bool program_refused, never_ready, m0_error, commands_silent, no_mission;
	bool window_gone;                       /* the modem's registers read all ones: it has restarted */
	bool sahara_silent, sahara_past_end, sahara_unknown, sahara_wraps, sahara_crash, sahara_junk;
	bool takes_nothing;                     /* the loader's channel takes no element any more, in the middle of a program */
	bool low_power_refused, mode_unchanged, revision_error, revision_silent, uim_lost;
	uint8_t card_state, qm_fault;
} wrong;

/* what the model counts */
static unsigned hung, any_writes, refused_dma, scribbled, resets_given, programs_given, mission_starts;
static uint32_t last_stray;
static uint32_t writes_to_go;                   /* the panic scenarios: a panic at that many writes from now; 0: none */
static void (*panic_now)(void);

#define P               (hakios_board()->pcie_modem)
#define M               (hakios_board()->modem)
#define GCC(offset)     gcc_regs[(offset) / 4]

static uint32_t *
smmu_reg(uint32_t address)
{
	return &smmu_regs[(address - SMMU_AT) / 4];
}

/* ---- power, clocks, pins ---------------------------------------------------------------------------------- */

static bool
on_branch(uint32_t offset)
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
		return on_branch(offset) ? value & ~(1u << 31) : value | 1u << 31;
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
	unsigned on = 0;

	for (unsigned i = 0; i < M.rail_count; i++) {
		uint32_t address = hakios_cmd_db_address(made_up_db, SIZE, M.rail[i]);

		for (unsigned s = 0; s < rpmh_model.sends; s++) {
			on += rpmh_model.sent[s].address == address + 4 && rpmh_model.sent[s].data == 1;
		}
	}
	return on >= M.rail_count;
}

/* the last vote on the bus to the memory: 0 none was cast */
static uint32_t
bus_voted(void)
{
	uint32_t vote = 0;

	for (unsigned s = 0; s < rpmh_model.sends; s++) {
		vote = rpmh_model.sent[s].address == 0x50500 ? rpmh_model.sent[s].data : vote;
	}
	return vote;
}

static bool
drives_high(unsigned pin)
{
	return (model.cfg[pin] & 1u << 9) && (model.io[pin] & 2);
}

static bool
drives_low(unsigned pin)
{
	return (model.cfg[pin] & 1u << 9) && !(model.io[pin] & 2);
}

static bool
port_answers(void)
{
	return domain_on() && voted_on(1) && voted_on(3) && !(GCC(P.reset) & 1);
}

/* ---- the modem: what of it is there after a reset ----------------------------------------------------------- */

static struct {
	bool powered;                           /* its PMIC's reset was given in this run */
	bool out;                               /* of the link's reset */
	uint32_t config[0x100 / 4];
	uint32_t regs[0x1000 / 4];
	uint32_t environment;
	uint32_t command_read, event_write[3];
	struct { bool on; uint32_t at; } channel[128];
	unsigned wakes;
	/* the loader's side of Sahara */
	unsigned asked, part, resets;
	uint64_t got, wanted;                   /* of the read that is going on */
	unsigned hellos;
	/* the transfer that is coming on a channel */
	uint8_t *coming;
	uint32_t coming_length;
} modem;

#define REG(offset)     modem.regs[(offset) / 4]
#define BHI_AT          0x100u
#define CHANNEL_BELLS   0x300u
#define EVENT_BELLS     0x700u
#define MSI_AT          0x50u

/* the modem's programs, as the image has them, and the files it reads */
static struct made_file {
	const char *dir, *name;
	uint32_t size;
	uint8_t *bytes;
	unsigned asked;
} files[] = {
	{ "fw/mdmprog", "sahara.txt", 0, NULL, 0 },
	{ "fw/mdmprog", "first.mbn", 300000, NULL, 0 }, { "fw/mdmprog", "ddr.img", 40, NULL, 0 }, { "fw/mdmprog", "fs1.img", 200001, NULL, 0 },
	{ "fw/mdmprog", "modem.mbn", (5u << 20) + 77, NULL, 0 }, { "fw/mdmprog", "apps.mbn", 70000, NULL, 0 },
	{ "fw/mdmfiles", "modem_pr/so/563_0_0.mbn", 7680 + 100, NULL, 0 }, { "fw/mdmfiles", "modem_pr/mcfg/mbn_sw.dig", 7680, NULL, 0 },
	{ "fw/mdmfiles", "h/b0166138", 321, NULL, 0 },
};
#define FILES           (sizeof(files) / sizeof(files[0]))
static const char programs_text[] = "# a table\n bhi first.mbn\n34\tddr.img # the memory's\r\n16 fs1.img\n8 modem.mbn\nnonsense\n6 apps.mbn\n77 gone.mbn\n5";
static unsigned files_asked;
static bool no_table;

static struct made_file *
made_file(const char *name)
{
	for (unsigned i = 0; i < FILES; i++) {
		if (strcmp(files[i].name, name) == 0) {
			return &files[i];
		}
	}
	return NULL;
}

/* what its loader asks for, in the order it does; the last after a HELLO that says it is about to be over */
static const struct { uint32_t number; const char *name; bool wide; } asks[] = {
	{ 34, "ddr.img", false }, { 16, "fs1.img", false }, { 8, "modem.mbn", true }, { 6, "apps.mbn", false },
};
#define ASKS            (sizeof(asks) / sizeof(asks[0]))

static void modem_reset_now(bool out);

static bool
link_up(void)
{
	return !wrong.link_dead && port_answers() && (parf[0x1b0 / 4] & 1u << 8) && parf[0x1000 / 4] == 4 && modem.out && modem.powered && rails_on() &&
	       on_branch(P.refclk_branch) && on_branch(P.refgen_branch) && voted_on(5) && !(GCC(P.phy_reset) & 1) && phy[0xa44 / 4] == 3;
}

/* the pins and the port's resets, looked at after each write: what they do to the modem */
static void
settle(void)
{
	bool out = drives_high(M.perst);

	if (modem.out && !out) {
		modem_reset_now(false);
	}
	modem.out = out;
	if (GCC(P.reset) & 1) {
		memset(parf, 0x5a, sizeof(parf));       /* (whatever it wakes up with) */
		parf[0x1b0 / 4] = 0;
		memset(dbi, 0, sizeof(dbi));
		memset(atu, 0, sizeof(atu));
	}
	if (GCC(P.phy_reset) & 1) {
		memset(phy, 0, sizeof(phy));
	}
}

static void
modem_reset_now(bool powered)
{
	uint8_t *coming = modem.coming;

	powered = powered || modem.powered;
	memset(&modem, 0, sizeof(modem));
	modem.coming = coming != NULL ? coming : malloc(8u << 20);
	modem.powered = powered;
	modem.config[0] = wrong.other_device ? 0x030417cb : 0x030617cb;
	modem.config[1] = 0x00100000;
	modem.config[0x10 / 4] = modem.config[0x18 / 4] = 0x00000004;   /* two windows of 64-bit addresses, a page each */
	modem.config[0x34 / 4] = 0x40;
	modem.config[0x40 / 4] = 0x00005001;
	modem.config[MSI_AT / 4] = wrong.no_capability ? 0x00000010 : 0x018a0005;       /* MSI: 32 vectors, 64-bit */
	REG(0x00) = 0x100;
	REG(0x08) = 0xdeadbeef;
	REG(0x10) = 0x00800080;
	REG(0x18) = CHANNEL_BELLS;
	REG(0x20) = EVENT_BELLS;
	REG(0x28) = BHI_AT;
	REG(BHI_AT + 4) = 1;
	model.input[M.status_in] = false;
}

/* the modem's PMIC: Xiaomi's way of the reset, in its order */
static uint8_t pon_order[8][2];
static unsigned pon_writes;

static void
pon_written(struct spmi_peripheral *p, uint8_t reg, uint8_t value)
{
	p->reg[reg] = value;
	if (pon_writes < 8) {
		pon_order[pon_writes][0] = reg;
		pon_order[pon_writes][1] = value;
	}
	pon_writes++;
	if (reg == 0x64 && value == 0xa5 && p->reg[0x62] == 0x01 && p->reg[0x63] == 0x80) {
		resets_given++;
		modem_reset_now(true);
	}
}

/* ---- its way to memory ----------------------------------------------------------------------------------------- */

/* An address of the modem's, as memory of ours: NULL where it may not go. The way the hardware takes it. */
static uint8_t *
dma(uint64_t address, uint64_t size)
{
	const uint8_t number[2] = { 1, 0 };
	uint32_t stream, context = ~0u;
	const uint64_t *root;
	uint8_t hash = 0, *first = NULL;

	if (!link_up() || !(modem.config[1] & 4) || !(dbi[1] & 4)) {
		refused_dma++;
		return NULL;
	}
	for (unsigned i = 0; i < 2; i++) {
		hash ^= number[i];
		for (unsigned b = 0; b < 8; b++) {
			hash = (uint8_t)(hash << 1 ^ (hash & 0x80 ? 7 : 0));
		}
	}
	/* (passed by, every request is the port's first stream's) */
	stream = parf[0x2c00 / 4] & 1 ? STREAMS : STREAMS | (parf[0x2000 / 4 + hash] >> 8 & 0xff);
	for (unsigned i = 0; i < 256; i++) {
		if ((i == hash && parf[0x2000 / 4 + i] >> 16 != 0x100) || (i != hash && parf[0x2000 / 4 + i] != 0)) {
			fprintf(stderr, "MODEL: the port's table of streams has %#x at %u\n", parf[0x2000 / 4 + i], i);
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

		for (unsigned level = 0; level < 2 && (entry & 1); level++) {
			entry = ((const uint64_t *)(uintptr_t)(entry & 0x0000fffffffff000ull))[at >> (level ? 12 : 21) & 0x1ff];
		}
		if (!(entry & 1)) {
			fprintf(stderr, "MODEL: the modem reaches for %#llx, which no page of its tables shows\n", (unsigned long long)at);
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
dma_word64(uint64_t address)
{
	return dma_word(address) | (uint64_t)dma_word(address + 4) << 32;
}

static void
dma_put(uint64_t address, uint32_t value)
{
	uint8_t *at = dma(address, 4);

	if (at != NULL) {
		memcpy(at, &value, 4);
	}
}

static uint64_t
reg64(uint32_t offset)
{
	return REG(offset) | (uint64_t)REG(offset + 4) << 32;
}

/* a word of an entry (11 words) of the table whose address the register `which' has */
static uint64_t
entry_at(uint32_t which, unsigned entry, unsigned word)
{
	return reg64(which) + entry * 44 + word * 4;
}

#define ENTRY64(which, entry, word)     dma_word64(entry_at(which, entry, word))

static void
modem_event(unsigned ring, uint64_t pointer, uint32_t word, uint32_t type)
{
	uint64_t base = ENTRY64(0x60, ring, 3), length = ENTRY64(0x60, ring, 5), at = base + modem.event_write[ring] * 16;

	if (at == ENTRY64(0x60, ring, 9)) {
		fprintf(stderr, "MODEL: the modem has something to tell and no room in event ring %u\n", ring);
		scribbled++;
		return;
	}
	dma_put(at, (uint32_t)pointer);
	dma_put(at + 4, (uint32_t)(pointer >> 32));
	dma_put(at + 8, word);
	dma_put(at + 12, type);
	modem.event_write[ring] = (modem.event_write[ring] + 1) % (uint32_t)(length ? length / 16 : 1);
	at = base + modem.event_write[ring] * 16;
	dma_put(entry_at(0x60, ring, 7), (uint32_t)at);
	dma_put(entry_at(0x60, ring, 8), (uint32_t)(at >> 32));
}

/* the element after that one of a channel's ring */
static uint32_t
element_after(unsigned channel, uint32_t at)
{
	uint32_t count = (uint32_t)(ENTRY64(0x58, channel, 5) / 16);

	return count == 0 ? 0 : (at + 1) % count;
}

static uint32_t
bell_at(unsigned channel)
{
	return (uint32_t)((reg64(CHANNEL_BELLS + channel * 8) - ENTRY64(0x58, channel, 3)) / 16);
}

/* bytes of the modem's on a channel, into the buffers it was given there: told of at the last */
static void
modem_says(unsigned channel, const void *bytes, uint32_t length)
{
	const uint8_t *from = bytes;

	while (modem.channel[channel].on) {
		uint64_t element = ENTRY64(0x58, channel, 3) + modem.channel[channel].at * 16;
		uint32_t room = dma_word(element + 8), n = length < room ? length : room;
		uint8_t *to;

		if (modem.channel[channel].at == bell_at(channel)) {
			fprintf(stderr, "MODEL: the modem has something to say on channel %u and no buffer for it\n", channel);
			scribbled++;
			return;
		}
		if ((to = dma(dma_word64(element), n)) != NULL) {
			memcpy(to, from, n);
		}
		modem.channel[channel].at = element_after(channel, modem.channel[channel].at);
		from += n;
		length -= n;
		if (length == 0) {
			modem_event(dma_word(entry_at(0x58, channel, 2)), element, 2u << 24 | n, channel << 24 | 0x22u << 16);
			return;
		}
	}
}

/* ---- its loader: Sahara ------------------------------------------------------------------------------------------ */

static uint32_t
word_of(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void
loader_hello(uint32_t mode)
{
	const uint32_t hello[12] = { 1, 0x30, 2, 1, 0x400, mode };

	modem.hellos++;
	modem_says(3, hello, sizeof(hello));
}

/* the next read of the program it is at: its first 64 bytes, then all the rest in one */
static void
loader_reads(void)
{
	const uint64_t size = made_file(asks[modem.asked].name)->size, first = size < 64 ? size : 64;
	uint64_t offset = modem.part == 0 ? 0 : first, length = modem.part == 0 ? first : size - first;
	uint32_t number = asks[modem.asked].number;

	if (wrong.sahara_past_end && modem.asked == 1) {
		offset = size - 10;
		length = 11;
	}
	if (wrong.sahara_unknown && modem.asked == 1) {
		number = 99;
	}
	modem.got = 0;
	modem.wanted = length;
	if (asks[modem.asked].wide || wrong.sahara_wraps) {
		uint32_t read[8] = { 0x12, 0x20, number, 0, (uint32_t)offset, 0, (uint32_t)length, 0 };

		if (wrong.sahara_wraps && modem.asked == 1) {
			read[4] = 0x10;                 /* 0x10 and 2^64 - 8: together 8, which is in the file */
			read[6] = 0xfffffff8;
			read[7] = 0xffffffff;
		}
		modem_says(3, read, sizeof(read));
	} else {
		const uint32_t read[5] = { 3, 0x14, number, (uint32_t)offset, (uint32_t)length };

		modem_says(3, read, sizeof(read));
	}
}

static void
modem_mission(void)
{
	mission_starts++;
	if (wrong.no_mission) {
		return;
	}
	modem.environment = 2;
	model.input[M.status_in] = true;
	modem_event(0, 0, 2u << 24, 0x40u << 16);
	modem_event(0, 0, 2u << 24, 0x20u << 16);
}

/* a transfer of ours to its loader */
static void
loader_hears(const uint8_t *p, uint32_t length)
{
	uint32_t command = length >= 8 ? word_of(p) : 0;

	if (modem.wanted != 0) {
		const struct made_file *f = made_file(asks[modem.asked].name);
		uint64_t offset = modem.part == 0 ? 0 : f->size < 64 ? f->size : 64;

		if (command == 7 && length == 8) {
			modem.wanted = 0;               /* (refused: below) */
		} else {
			if (length > 0x8000 || modem.got + length > modem.wanted || memcmp(p, f->bytes + offset + modem.got, length) != 0) {
				fprintf(stderr, "MODEL: %u bytes that are not the program's, at %llu\n", length, (unsigned long long)modem.got);
				scribbled++;
			}
			modem.got += length;
			if (modem.got == modem.wanted) {
				modem.wanted = 0;
				if (modem.part++ == 0 && f->size > 64) {
					loader_reads();
				} else {
					const uint32_t end[4] = { 4, 0x10, asks[modem.asked].number, 0 };

					modem_says(3, end, sizeof(end));
				}
			}
			return;
		}
	}
	if (command == 2) {
		if (length != 0x30 || word_of(p + 8) != 2 || word_of(p + 20) != (modem.asked == ASKS - 1 ? 1u : 0u)) {
			fprintf(stderr, "MODEL: a HELLO answered wrongly (%u bytes, mode %u)\n", length, word_of(p + 20));
			scribbled++;
		}
		modem.part = 0;
		if (!wrong.sahara_silent) {
			loader_reads();
		}
	} else if (command == 5) {
		const uint32_t done[3] = { 6, 0x0c, modem.asked == ASKS - 1 };

		modem_says(3, done, sizeof(done));
		modem.part = 0;
		if (++modem.asked == ASKS) {
			modem_mission();
		} else {
			loader_hello(modem.asked == ASKS - 1);
		}
	} else if (command == 7) {
		const uint32_t taken[2] = { 8, 8 };

		modem.resets++;
		modem_says(3, taken, sizeof(taken));
		loader_hello(0);
	} else {
		fprintf(stderr, "MODEL: the loader is sent %u bytes it did not ask for (command %#x)\n", length, command);
		scribbled++;
	}
}

/* ---- its system: the router, its services ---------------------------------------------------------------------------- */

struct frame {
	uint32_t version, type, from_node, from_port, confirm, size, to_node, to_port;
	uint8_t data[8192];
};

static struct {
	unsigned hellos, tftp_told[4], lookups_answered, resumes, total;
	/* what came for its ports of tests' own, the last of it */
	unsigned came;
	struct frame last;
	/* the management service, and the location service's requests in their order */
	uint32_t mode;
	unsigned mode_sets, revisions, cards;
	uint16_t asked[32];
	unsigned asked_count, loc_before_cards;
	uint32_t qm_port[4];
	uint32_t location_port;                 /* of ours, that the location service speaks to */
	/* the file system's channel */
	unsigned file_words;
	uint32_t file_word[12];
	uint32_t file_length;
} hears;

static void
router_says(uint32_t type, uint32_t from_node, uint32_t from_port, uint32_t to_port, const void *data, uint32_t size, bool confirm)
{
	static struct frame f;

	memset(&f, 0, 32);
	f = (struct frame){ .version = 1, .type = type, .from_node = from_node, .from_port = from_port, .confirm = confirm, .size = size, .to_node = 1,
		            .to_port = to_port };
	memcpy(f.data, data, size);
	modem_says(21, &f, 32 + ((size + 3) & ~3u));
}

static void
router_says_service(uint32_t service, uint32_t instance, uint32_t node, uint32_t port, uint32_t type)
{
	const uint32_t words[5] = { type, service, instance, node, port };

	router_says(type, node, 0xfffffffe, 0xfffffffe, words, sizeof(words), false);
}

/* (its answers come in the header's second version, as an SDX55 sends them) */
static void
router_says_hello(void)
{
	const uint8_t hello[16 + 20] = { 3, 2, 0, 0, 20, 0, 0, 0, NODE_A, 0, 0xfe, 0xff, 1, 0, 0xfe, 0xff, 2 };

	modem_says(21, hello, sizeof(hello));
}

static void
service_answers(const struct frame *f, const uint8_t *tlvs, uint16_t length)
{
	uint8_t answer[64] = { 2, f->data[1], f->data[2], f->data[3], f->data[4], (uint8_t)length, 0 };

	memcpy(answer + 7, tlvs, length);
	router_says(1, NODE_B, f->to_port, f->from_port, answer, 7u + length, true);
}

static void
location_says(uint16_t message, const uint8_t *tlvs, uint16_t length)
{
	uint8_t said[256] = { 4, 0, 0, (uint8_t)message, (uint8_t)(message >> 8), (uint8_t)length, (uint8_t)(length >> 8) };

	memcpy(said + 7, tlvs, length);
	router_says(1, NODE_B, 0x21, hears.location_port, said, 7u + length, false);
}

/* a position from the satellites, good to 14.5 m: nothing of the numbers may be in the log */
static void
location_says_fix(uint32_t status, uint32_t technology)
{
	const double lat = -12.3456789, lon = 98.7654321;
	const float good = 14.5f;
	uint8_t t[64];
	unsigned n = 0;

#define TLV(type, value, size) do { t[n] = type; t[n + 1] = size; t[n + 2] = 0; memcpy(t + n + 3, value, size); n += 3 + size; } while (0)
	TLV(0x01, &status, 4);
	TLV(0x10, &lat, 8);
	TLV(0x11, &lon, 8);
	TLV(0x12, &good, 4);
	TLV(0x23, &technology, 4);
#undef TLV
	location_says(0x24, t, (uint16_t)n);
}

static void
router_hears(const uint8_t *bytes, uint32_t length)
{
	static struct frame f;

	memset(&f, 0, 32);
	memcpy(&f, bytes, length < sizeof(f) ? length : sizeof(f));
	hears.total++;
	if (f.version != 1 || f.from_node != 1 || f.size == 0 || 32 + ((f.size + 3) & ~3u) != length) {
		fprintf(stderr, "MODEL: %u bytes that are no datagram of ours (version %u, size %u)\n", length, f.version, f.size);
		scribbled++;
		return;
	}
	if (f.type == 2) {
		hears.hellos++;
		router_says_hello();
		router_says_service(2, 1, NODE_B, 0x20, 4);
		if (strstr(boot_args, "mdm_probe=")) router_says_service(11, 1, NODE_B, 0x23, 4);
		router_says_service(0x10, 2 | 1 << 8, NODE_B, 0x21, 4);
		router_says_service(0, 0, 0, 0, 4);     /* (the list's end) */
	} else if (f.type == 4) {
		if (word_of(f.data + 4) == 4096 && word_of(f.data + 12) == 1 && word_of(f.data + 16) == 0x4002 && f.to_node < 4) {
			hears.tftp_told[f.to_node]++;
		} else if (word_of(f.data + 4) == 0) {
			hears.lookups_answered++;
		}
	} else if (f.type == 7) {
		hears.resumes += word_of(f.data) == 7 && word_of(f.data + 4) == 1 && word_of(f.data + 8) == f.from_port;
	} else if (f.type == 1 && f.to_node == NODE_B && f.to_port == 0x20) {
		if (f.data[3] == 0x23) {
			uint8_t reply[] = { 2, 4, 0, wrong.revision_error, 0, 0, 0, 1, 11, 0, 'n','o','t','-','f','o','r','-','l','o','g' };
			hears.revisions++;
			if (hears.revisions > 1 && hears.revisions <= 3) hears.qm_port[hears.revisions - 2] = f.from_port;
			if (hears.revisions > 1 && wrong.qm_fault == 2) reply[10] = 0;
			if (hears.revisions > 1 && wrong.qm_fault == 3) return;
			if (f.size != 7 || hears.mode != 1) scribbled++;
			if (!wrong.revision_silent) service_answers(&f, reply, sizeof(reply));
		} else if (word_of(f.data) >> 24 == 0x2d) {
			const uint8_t mode[11] = { 2, 4, 0, 0, 0, 0, 0, 1, 1, 0, hears.cards && wrong.qm_fault == 1 ? 3 : (uint8_t)hears.mode };

			service_answers(&f, mode, 11);
		} else {
			const uint8_t said[7] = { 2, 4, 0, wrong.low_power_refused, 0, wrong.low_power_refused ? 52 : 0, 0 };

			hears.mode_sets++;
			if (f.data[7] != 1 || f.data[10] != 1) {
				fprintf(stderr, "MODEL: THE MODEM IS ASKED INTO MODE %u\n", f.data[10]);
				scribbled++;
			}
			hears.mode = wrong.low_power_refused || wrong.mode_unchanged ? hears.mode : f.data[10];
			service_answers(&f, said, 7);
		}
	} else if (f.type == 1 && f.to_node == NODE_B && f.to_port == 0x23) {
		uint8_t reply[31] = { 2, 4, 0, 0, 0, 0, 0, 0x10, 21, 0, [18] = 2, [19] = wrong.card_state };
		if (hears.mode != 1 || !hears.revisions || f.size != 7 || f.data[3] != 0x2f) scribbled++;
		hears.cards++;
		if (hears.cards > 1 && hears.cards <= 3) hears.qm_port[hears.cards] = f.from_port;
		if (hears.cards > 1 && wrong.qm_fault == 4) reply[19] = 1;
		if (wrong.uim_lost || (hears.cards == 3 && wrong.qm_fault == 5)) router_says_service(11, 1, NODE_B, 0x23, 5);
		else service_answers(&f, reply, sizeof(reply));
	} else if (f.type == 1 && f.to_node == NODE_B && f.to_port == 0x21) {
		static const uint8_t good[7] = { 2, 4, 0, 0, 0, 0, 0 };
		uint16_t message = (uint16_t)(f.data[3] | f.data[4] << 8);

		if (!hears.cards) hears.loc_before_cards++;
		hears.location_port = f.from_port;
		if (hears.asked_count < 32) {
			hears.asked[hears.asked_count++] = message;
		}
		service_answers(&f, good, 7);
		if (message == 0x22) {
			static const uint8_t on[7] = { 1, 4, 0, 1, 0, 0, 0 };

			location_says(0x2b, on, 7);
			location_says_fix(1, 0x24);     /* (the rough position it was given, given back: no fix) */
		}
	} else if (f.type == 1) {
		hears.last = f;
		hears.came++;
	}
}

static void
modem_hears(unsigned channel, const uint8_t *bytes, uint32_t length)
{
	if (channel == 2) {
		loader_hears(bytes, length);
	} else if (channel == 20) {
		router_hears(bytes, length);
	} else if (channel == 10) {
		hears.file_words++;
		hears.file_length = length;
		memcpy(hears.file_word, bytes, length < sizeof(hears.file_word) ? length : sizeof(hears.file_word));
	}
}

/* what a doorbell of a channel to the modem brings: its elements, put together to their transfers' ends */
static void
modem_takes(unsigned channel)
{
	while (modem.channel[channel].on && modem.channel[channel].at != bell_at(channel)) {
		uint64_t element = ENTRY64(0x58, channel, 3) + modem.channel[channel].at * 16;
		uint32_t length = dma_word(element + 8), flags = dma_word(element + 12);
		uint8_t *from = dma(dma_word64(element), length);

		if (channel == 2 && wrong.takes_nothing && modem.asked == 2 && modem.got > 1u << 20) {
			return;
		}
		if (from == NULL || modem.coming_length + length > 8u << 20 || !(flags & (1u << 9)) == !(flags & 1)) {
			scribbled++;
			return;
		}
		memcpy(modem.coming + modem.coming_length, from, length);
		modem.coming_length += length;
		modem.channel[channel].at = element_after(channel, modem.channel[channel].at);
		if (flags & (1u << 9)) {
			uint32_t whole = modem.coming_length;

			modem.coming_length = 0;
			modem_event(dma_word(entry_at(0x58, channel, 2)), element, 2u << 24 | length, channel << 24 | 0x22u << 16);
			modem_hears(channel, modem.coming, whole);
		}
	}
}

/* ---- its registers ------------------------------------------------------------------------------------------------------ */

static void
modem_wr(uint32_t offset, uint32_t value)
{
	REG(offset) = value;
	if (offset == BHI_AT + 0x18) {
		const struct made_file *f = made_file("first.mbn");
		uint8_t *program = dma(reg64(BHI_AT + 8), REG(BHI_AT + 0x10));

		programs_given++;
		/* (as the real one: whole, checked, and refused where it cannot raise an interrupt when it is done) */
		if (wrong.program_refused || program == NULL || REG(BHI_AT + 0x10) != f->size || memcmp(program, f->bytes, f->size) != 0 ||
		    !(modem.config[MSI_AT / 4] & 1u << 16) || modem.config[MSI_AT / 4 + 3] != P.msi_spi + 32 ||
		    dma(modem.config[MSI_AT / 4 + 1], 4) == NULL) {
			REG(BHI_AT + 0x2c) = 3u << 30;
			REG(BHI_AT + 0x30) = 0xef0e0003;
			return;
		}
		REG(BHI_AT + 0x2c) = 2u << 30 | (value & 0x3fffffff);
		modem.environment = 1;
		REG(0x48) = wrong.never_ready ? 0 : 0x101;
	} else if (offset == 0x38 && (value >> 8 & 0xff) == 2) {
		REG(0x48) = wrong.m0_error ? 0xff04 : 0x201;
		if (!wrong.m0_error) {
			modem_event(0, 0, 2u << 24, 0x20u << 16);
			modem_event(0, 0, 1u << 24, 0x40u << 16);
		}
	} else if (offset == 0x70) {
		uint64_t ring = ENTRY64(0x68, 0, 3);

		while (ring + modem.command_read * 16 != reg64(0x70)) {
			uint64_t element = ring + modem.command_read * 16;
			uint32_t word = dma_word(element + 12), channel = word >> 24;

			modem.command_read = (modem.command_read + 1) % 128;
			if (wrong.commands_silent) {
				continue;
			}
			if ((word >> 16 & 0xff) != 0x12 || channel > 127 || !(dma_word(entry_at(0x58, channel, 0)) & 1) ||
			    dma(ENTRY64(0x58, channel, 3), ENTRY64(0x58, channel, 5)) == NULL) {
				scribbled++;
				continue;
			}
			modem.channel[channel].on = true;
			modem_event(0, element, 1u << 24, 0x21u << 16);
		}
	} else if (offset >= CHANNEL_BELLS && offset < CHANNEL_BELLS + 128 * 8 && !(offset & 7)) {
		unsigned channel = (offset - CHANNEL_BELLS) / 8;

		if (channel == 127) {
			modem.wakes++;
		} else if (channel == 3 && modem.hellos == 0 && !wrong.sahara_silent) {
			if (wrong.sahara_crash) {
				const uint32_t debug[6] = { 0x10, 0x18, 0, 0, 0x40, 0 };

				modem.hellos++;
				modem_says(3, debug, sizeof(debug));
			} else if (wrong.sahara_junk) {
				uint8_t junk[300] = { 1, 0, 0, 0, 0x2c, 1 };

				modem.hellos++;
				modem_says(3, junk, sizeof(junk));      /* (a packet longer than any is) */
			} else {
				loader_hello(0);
			}
		} else if (dma_word(entry_at(0x58, channel, 1)) == 1) {
			modem_takes(channel);
		}
	}
}

/* ---- the bus --------------------------------------------------------------------------------------------------------------- */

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

static bool
window_open(unsigned n, uint32_t type, uint32_t from, uint32_t target)
{
	const uint32_t *w = &atu[n * 0x200 / 4];

	return (w[1] >> 31) && w[0] == type && w[2] == from && w[5] == target;
}

static bool
registers_open(void)
{
	return window_open(1, 0, BAR_AT, BAR_AT) && (modem.config[1] & 2) && (modem.config[0x10 / 4] & ~15u) == BAR_AT && (dbi[1] & 2) &&
	       dbi[0x20 / 4] == ((BAR_AT >> 16) | (BAR_AT & 0xfff00000)) && dbi[0x18 / 4] == 0x00010100;
}

static uint32_t
bus_rd(vm_offset_t address)
{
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
	if (spmi_model_has(address)) {
		return spmi_model_rd(address);
	}
	if (address >= SMMU_AT && address < SMMU_AT + SMMU_BYTES) {
		return *smmu_reg((uint32_t)address);
	}
	if ((reg = answers_at((uint32_t)address)) != NULL) {
		if (!port_answers()) {
			return hangs(address);
		}
		if (address == DBI_AT + 0x80) {
			return link_up() ? 0x30220000 : 0x10010000;
		}
		if (address == DBI_AT + 0xf28) {
			return link_up() ? 1u << 10 : 0;
		}
		if (address == PHY_AT + 0xa14) {
			return wrong.phy_dead || phy[0xa44 / 4] != 3 || phy[0xa40 / 4] != 3 || !on_branch(P.refgen_branch) ? 1u << 6 : 0;
		}
		return *reg;
	}
	if (address >= CONFIG_AT && address < CONFIG_AT + 0x1000) {
		return !link_up() ? hangs(address) : window_open(0, 4, CONFIG_AT, 0x01000000) && address < CONFIG_AT + 0x100 ?
		       modem.config[(address - CONFIG_AT) / 4] : 0xffffffffu;
	}
	if (address >= BAR_AT && address < BAR_AT + 0x100000) {
		uint32_t offset = (uint32_t)address - BAR_AT;

		if (!link_up()) {
			return hangs(address);
		}
		return !registers_open() || wrong.window_gone ? 0xffffffffu : offset == BHI_AT + 0x28 ? modem.environment :
		       offset < 0x1000 ? REG(offset) : hangs(address);
	}
	return hangs(address);
}

static void
bus_wr(vm_offset_t address, uint32_t value)
{
	uint32_t *reg;

	any_writes++;
	if (address >= GCC_AT && address < GCC_AT + GCC_BYTES) {
		uint32_t offset = (uint32_t)address - GCC_AT;

		GCC(offset) = offset == P.aux_rcg || offset == P.refgen_rcg ? value & ~1u : value & ~(1u << 31);
	} else if (address >= TLMM_AT && address < TLMM_AT + 0x100000) {
		tlmm_model_wr(address, value);
	} else if (address >= RSC_AT && address < RSC_AT + 0x10000) {
		rsc_model_wr(address, value);
	} else if (spmi_model_has(address)) {
		spmi_model_wr(address, value);
	} else if (address >= SMMU_AT && address < SMMU_AT + SMMU_BYTES) {
		if (address >= CONTEXT_AT(0) && (address & 0xfff) == 0x58) {
			*smmu_reg((uint32_t)address) &= ~value;
		} else {
			*smmu_reg((uint32_t)address) = value;
		}
	} else if ((reg = answers_at((uint32_t)address)) != NULL) {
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
			modem.config[1] = (modem.config[1] & 0xffff0000u) | (value & 0xffff);
		} else if (offset == 0x10 || offset == 0x18) {
			modem.config[offset / 4] = (value & ~0xfffu) | 4;       /* (a window of a page) */
		} else if (offset != 0) {
			modem.config[offset / 4] = value;
		}
	} else if (address >= BAR_AT && address < BAR_AT + 0x1000) {
		if (!link_up()) {
			(void)hangs(address);
		} else if (registers_open() && !wrong.window_gone) {
			modem_wr((uint32_t)address - BAR_AT, value);
		}
	} else {
		(void)hangs(address);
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
	if (writes_to_go != 0 && --writes_to_go == 0) {
		panic_now();                    /* (does not come back) */
	}
	pthread_mutex_unlock(&bus_mutex);
}

/* ---- the kernel around the driver --------------------------------------------------------------------------------------------- */

static unsigned mapped;
vm_offset_t ml_io_map(vm_offset_t phys, vm_size_t size __unused) { mapped++; return phys; }
vm_offset_t ml_io_map_wcomb(vm_offset_t phys, vm_size_t size __unused) { return phys == CMD_DB_AT ? (vm_offset_t)made_up_db : phys; }
vm_offset_t ml_io_map_unmappable(vm_offset_t phys, vm_size_t size __unused, unsigned int flags __unused) { return phys; }
void ml_io_unmap(vm_offset_t address __unused, vm_size_t size __unused) { }
uint64_t kvtophys(vm_offset_t va) { return va; }

struct fake_lock hakios_smmu_lock = { PTHREAD_MUTEX_INITIALIZER };
static struct fake_lock rpmh_mutex = { PTHREAD_MUTEX_INITIALIZER }, spmi_mutex = { PTHREAD_MUTEX_INITIALIZER };
void hakios_rpmh_lock(void) { lck_mtx_lock(&rpmh_mutex); }
void hakios_rpmh_unlock(void) { lck_mtx_unlock(&rpmh_mutex); }
void hakios_spmi_lock(void) { lck_mtx_lock(&spmi_mutex); }
void hakios_spmi_unlock(void) { lck_mtx_unlock(&spmi_mutex); }

const uint8_t *
hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk __unused)
{
	files_asked++;
	for (unsigned i = 0; i < FILES; i++) {
		if (strcmp(files[i].dir, dir) == 0 && strcmp(files[i].name, name) == 0 && files[i].bytes != NULL && !(i == 0 && no_table)) {
			files[i].asked++;
			*size = files[i].size;
			return files[i].bytes;
		}
	}
	return NULL;
}

static char *
host_strnstr(const char *s, const char *find, size_t length)
{
	size_t n = strlen(find);

	for (size_t i = 0; n <= length && i <= length - n && s[i] != 0; i++) {
		if (strncmp(s + i, find, n) == 0) {
			return (char *)(uintptr_t)(s + i);
		}
	}
	return NULL;
}

#pragma GCC diagnostic ignored "-Wformat"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#define strnstr host_strnstr
#define VM_WIMG_IO 2
#define KERNEL 1
#define HAKIOS_MMIO_TEST 1
#include "board/board.c"
#include "board/loc.c"
#define say gnss_say
#define gnss_line gnss_line_of
#include "board/gnss.c"
#undef say
#undef gnss_line
#include "board/sdx55.c"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)
#define WAIT_FOR(cond, ms) do { for (int waited = 0; !(cond) && waited < (ms); waited += 2) usleep(2000); } while (0)
#define SAID(text)      (strstr(log_text, (text)) != NULL)

/* ---- the phone, as its firmware leaves it ------------------------------------------------------------------------------------- */

static const struct resource supplies[] = {
	{ "smpa2", 0x40100, NULL, 0 }, { "ldoa3", 0x41600, NULL, 0 }, { "ldoa4", 0x41700, NULL, 0 }, { "ldoa8", 0x41800, NULL, 0 },
};
static const uint8_t bus_data[8] = { 0x10, 0x27, 0, 0, 4, 0, 1, 0 };      /* unit 10000, width 4, domain 1 */
static const struct resource buses[] = { { "MC0", 0x50000, bus_data, 8 }, { "SN9", 0x50500, bus_data, 8 } };

static uint32_t smmu_found[SMMU_BYTES / 4], gcc_found[4];

static void
phone(const char *arguments)
{
	pthread_mutexattr_t recursive;

	pthread_mutexattr_init(&recursive);
	pthread_mutexattr_settype(&recursive, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(&bus_mutex, &recursive);
	board = "phone-i2c";
	boot_args = arguments;
	fake_delay_divisor = 1000;
	empty();
	slave(0, CMD_DB_VRM, supplies, sizeof(supplies) / sizeof(supplies[0]));
	slave(1, CMD_DB_BCM, buses, sizeof(buses) / sizeof(buses[0]));
	rpmh_model.base = RSC_AT + hakios_board()->rpmh.tcs_offset;
	tlmm_model_at(TLMM_AT);
	spmi.core = hakios_board()->spmi.core;
	spmi.cnfg = hakios_board()->spmi.cnfg;
	spmi.observer = hakios_board()->spmi.observer;
	spmi.channels = hakios_board()->spmi.channels;
	pon.written = pon_written;
	spmi_channel(9, &pon, 3);                       /* (somebody else's channel to it first, as on the phone) */
	if (spmi.owner[33] == 0) {
		spmi_channel(33, &pon, 0);
	}
	GCC(P.gdscr) = 0x0022f001;                      /* the domain collapsed */
	GCC(P.vote_register) = 0x3;                     /* two bits of others' */
	gcc_found[0] = GCC(P.gdscr);
	gcc_found[1] = GCC(P.vote_register);
	*smmu_reg(SMMU_AT + 0x00) = 1u << 10;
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
	modem_reset_now(false);
	hears.mode = 3;
	files[0].size = sizeof(programs_text) - 1;
	files[0].bytes = malloc(files[0].size);         /* (exactly as long as it is: what is past it, the sanitizers know) */
	memcpy(files[0].bytes, programs_text, files[0].size);
	for (unsigned i = 1; i < FILES; i++) {
		files[i].bytes = malloc(files[i].size);
		for (uint32_t b = 0; b < files[i].size; b++) {
			files[i].bytes[b] = (uint8_t)(b * 131 + (b >> 11) + i);
		}
	}
	memcpy(made_file("first.mbn")->bytes, "\177ELF", 4);
}

/* What every end must leave. `panicked': on a panic's way out the clocks stay, for the port's next owner. */
static bool
quiet_now(bool panicked)
{
	bool as_found = true;

	for (unsigned n = 0; n < 32; n++) {
		as_found = as_found && *smmu_reg(SMMU_AT + 0x800 + 4 * n) == smmu_found[(0x800 + 4 * n) / 4] &&
		    *smmu_reg(SMMU_AT + 0xc00 + 4 * n) == smmu_found[(0xc00 + 4 * n) / 4];
	}
	for (unsigned c = 0; c < 16; c++) {
		as_found = as_found && *smmu_reg(CONTEXT_AT(c)) == smmu_found[(CONTEXT_AT(c) - SMMU_AT) / 4];
	}
	return as_found && drives_low(M.perst) && drives_low(M.status_out) && !link_up() && !(modem.config[1] & 4) && !(dbi[1] & 4) &&
	       (panicked || (GCC(P.gdscr) == gcc_found[0] && GCC(P.vote_register) == gcc_found[1] && !(GCC(P.refclk_branch) & 1) &&
	       !(bus_voted() & 1u << 29)));
}

static void
quieted(const char *when)
{
	CHECK(hung == 0, "%s: %u accesses nobody answers, the last at %#x", when, hung, last_stray);
	CHECK(quiet_now(false), "%s: the modem is not off: its reset %s, command %#x, domain %#x, votes %#x, bus %#x", when, drives_low(M.perst) ? "held" :
	    "NOT HELD", modem.config[1] & 0xffff, GCC(P.gdscr), GCC(P.vote_register), bus_voted());
	CHECK(refused_dma == 0 && scribbled == 0, "%s: %u requests of the modem's refused, %u things it did not understand", when, refused_dma, scribbled);
	CHECK(rpmh_model.elsewhere == 0 && model.elsewhere == 0 && model.drove_wrong == 0 && spmi.elsewhere == 0 && spmi.denied == 0,
	    "%s: RPMh, a pin or the PMIC reached where nothing is, or a pin driven before its level was said", when);
	CHECK(!runs && !touched, "%s: the driver's thread has ended", when);
}

/* the driver started, and waited for to its end, or to where it serves the modem */
static void
goes(const char *arguments)
{
	phone(arguments);
	hakios_sdx55_init();
	WAIT_FOR(!runs || SAID("mdm: step 6: done"), 60000);
}

/* ---- scenarios ------------------------------------------------------------------------------------------------------------------- */

/* Without a boot argument nothing is read, written or mapped; nor on a board without the modem. */
static void
nothing_asked(void)
{
	static const struct hakios_board another = { .name = "another", .features = HAKIOS_HAS_MODEM_SM7325 };

	phone("gpu=1 modem=1");
	hakios_sdx55_init();
	boot_args = "mdm=0";
	hakios_sdx55_init();
	CHECK(log_text[0] == 0, "nothing is said: %s", log_text);
	hakios_board();
	found = &another;
	boot_args = "mdm=7";
	hakios_sdx55_init();
	CHECK(SAID("and this is not one"), "a board without it says so");
	hakios_sdx55_stop();
	hakios_sdx55_quiesce();
	CHECK(any_writes == 0 && hung == 0 && mapped == 0 && files_asked == 0 && model.reads == 0 && spmi.transfers == 0 && fake_threads_started == 0,
	    "untouched");
}

/* The first step only reads, and finds what there is. */
static void
look(void)
{
	goes("mdm=1");
	CHECK(SAID("the arbiter's channel 33, ours to write; type 0x01 subtype 0x14: a power-on block"), "the power-on block, by the channel that is ours");
	CHECK(SAID("RPMh knows the port's 2 supplies; the bus to the memory, SN9, is 0x50500"), "the supplies");
	CHECK(SAID("the SMMU: 7 of 32 match registers in use, none has the modem's stream 0x1e05; a stream nobody matches faults"), "the SMMU");
	CHECK(SAID("the first program first.mbn: 300000 bytes; 5 more by number, 1 of them missing") && SAID("gone.mbn (77) is NOT IN THE IMAGE"),
	    "the files, a table's comment and tabs passed over");
	CHECK(SAID("step 1: done") && SAID("over after step 1 of 1"), "said");
	CHECK(any_writes == 1 && spmi.transfers == 1 && spmi.writes == 0, "one read of the PMIC, and nothing written: %u, %u", any_writes, spmi.transfers);
	CHECK(rpmh_model.sends == 0 && model.writes == 0 && hung == 0 && !touched, "nothing asked, no pin");
	hakios_sdx55_quiesce();
	CHECK(any_writes == 1, "nor at the end");
}

static void
look_finds_it_not_ours(void)
{
	spmi.owner[33] = 5;
	spmi.map[33] = 0x909 << 8;
	goes("mdm=3");
	CHECK(SAID("NOT OURS to write") && SAID("mdm: step 1: STOPPED"), "said");
	CHECK(spmi.writes == 0 && model.writes == 0, "nothing written");
}

static void
look_finds_another_block(void)
{
	pon.reg[4] = 0x0d;
	goes("mdm=7");
	CHECK(SAID("NOT A POWER-ON BLOCK") && SAID("mdm: step 1: STOPPED") && spmi.writes == 0 && model.writes == 0, "said, nothing written");
}

/* The reset as Xiaomi's kernel gives it, in its order, and the two pins; then all of it back. */
static void
reset_alone(void)
{
	static const uint8_t order[4][2] = { { 0x63, 0 }, { 0x62, 1 }, { 0x63, 0x80 }, { 0x64, 0xa5 } };

	goes("mdm=2");
	CHECK(resets_given == 1 && pon_writes == 4 && memcmp(pon_order, order, sizeof(order)) == 0, "the reset once, in its order (%u writes)", pon_writes);
	CHECK(SAID("mdm: 2: 2000 ms: the modem's status 0") && SAID("step 2: done"), "watched for two seconds");
	CHECK(rpmh_model.sends == 0 && GCC(P.gdscr) == gcc_found[0], "the port not touched");
	quieted("a reset alone");
}

/* The link up and the modem found; it can reach no memory; all of it taken back. */
static void
link_alone(void)
{
	goes("mdm=3");
	CHECK(SAID("THE LINK IS UP") && SAID("Gen2, 2 lanes") && SAID("behind the link is 17cb:0306: THE SDX55"), "found");
	CHECK(SAID("its window is open, 4 KB: MHI's version 0xdeadbeef, what runs in it 0"), "its boot ROM");
	CHECK(programs_given == 0 && files_asked != 0 && rails_on(), "no program given; the supplies stay asked for");
	quieted("a link alone");
}

static void
first_program_alone(void)
{
	goes("mdm=4");
	CHECK(SAID("THE BOOT ROM TOOK THE FIRST PROGRAM") && SAID("THE MODEM'S FIRST PROGRAM RUNS, MHI IN M0"), "it runs");
	CHECK(SAID("goes through context 6 of the SMMU (match register 7): it sees 32 MB of addresses from 0x40000000"), "a context of its own");
	CHECK(bus_voted() == 1u << 30, "the bus voted for, and the vote taken back: %#x", bus_voted());
	CHECK(modem.hellos == 0 && SAID("over after step 4 of 4"), "no program more");
	quieted("a first program alone");
}

static void
all_programs(void)
{
	goes("mdm=5");
	CHECK(mission_starts == 1 && SAID("all images transferred: how many, bytes 0x4") && SAID("THE MODEM IS IN MISSION MODE (0)"), "mission mode");
	CHECK(SAID("asks for program 8: modem.mbn, 5242957 bytes") && SAID("a long read") == false, "each said once");
	CHECK(SAID("the modem's own word that its system runs, ms waited 0x2"), "its own word for it waited for");
	quieted("all programs");
}

/* Whatever breaks on the way in: the step says what, the ones after it are not tried, and the modem is off. */
static void
broken(const char *words, unsigned step)
{
	char stopped[40];

	goes("mdm=7");
	snprintf(stopped, sizeof(stopped), "mdm: step %u: STOPPED", step);
	CHECK(SAID(words), "it says \"%s\"", words);
	CHECK(SAID(stopped) && !SAID("step 6: done"), "step %u stops", step);
	quieted(words);
	hakios_sdx55_stop();
	hakios_sdx55_quiesce();
	quieted("and at the run's end");
}

static void breaks_domain(void) { wrong.domain_dead = true; broken("the port's power domain: not within", 3); }
static void breaks_clock(void) { wrong.clock_dead = true; broken("a clock of the port: not within", 3); }
static void breaks_phy(void) { wrong.phy_dead = true; broken("the port's PHY: not within", 3); }
static void breaks_link(void) { wrong.link_dead = true; broken("THE LINK DOES NOT COME UP", 3); }
static void breaks_name(void) { wrong.other_device = true; broken("behind the link is 17cb:0304, NOT AN SDX55", 3); }
static void breaks_capability(void) { wrong.no_capability = true; broken("NO MSI CAPABILITY", 4); CHECK(programs_given == 0, "no program given"); }
static void breaks_program(void) { wrong.program_refused = true; broken("THE BOOT ROM DID NOT TAKE THE FIRST PROGRAM: status, error, what runs 0xc0000000 0xef0e0003", 4); }
static void breaks_ready(void) { wrong.never_ready = true; broken("the device does not get ready", 4); }
static void breaks_m0(void) { wrong.m0_error = true; broken("THE DEVICE DOES NOT REACH M0", 4); }
static void breaks_commands(void) { wrong.commands_silent = true; broken("A COMMAND WAS NOT ANSWERED", 5); }
static void breaks_silent(void) { wrong.sahara_silent = true; broken("the device has said nothing for ms", 5); }
static void breaks_mission(void) { wrong.no_mission = true; broken("the modem's own system does not start", 5); }
static void breaks_taking(void) { wrong.takes_nothing = true; broken("THE DEVICE TAKES NOTHING MORE", 5); }

/* RPMh does not answer: nothing beyond the modem's reset was touched */
static void
breaks_supplies(void)
{
	rpmh_model.deaf = true;
	broken("RPMh does not give ldoa3 at 1200 mV", 3);
	CHECK(GCC(P.gdscr) == gcc_found[0] && GCC(P.refclk_branch) == 0, "the port was not touched");
}

/* The SMMU has the modem's stream already: somebody's, and left alone */
static void
breaks_stream(void)
{
	phone("mdm=7");
	*smmu_reg(SMMU_AT + 0x800 + 4 * 20) = 1u << 31 | 0x7u << 16 | 0x1e00;
	*smmu_reg(SMMU_AT + 0xc00 + 4 * 20) = 1u << 16;
	memcpy(smmu_found, smmu_regs, sizeof(smmu_found));
	hakios_sdx55_init();
	WAIT_FOR(!runs, 60000);
	CHECK(SAID("ONE HAS THE MODEM'S ALREADY") && SAID("MATCH REGISTER 20 HAS THE MODEM'S STREAM ALREADY") && programs_given == 0, "said");
	quieted("a stream that is somebody's");
}

/* What its loader asks for is held to the file: past its end, a sum that wraps, a number nobody knows. Not a byte goes, it is told
 * no, and a loader that goes on like that is given up. */
static void
loader_lies(const char *words)
{
	broken(words, 5);
	CHECK(modem.resets == 0 && SAID("sahara: too many resets: given up"), "given up");
	CHECK(mission_starts == 0, "no mission");
}
static void loader_past_the_end(void) { wrong.sahara_past_end = true; loader_lies("A READ PAST THE END OF THE IMAGE, or too long: offset, length 0x30d37 0xb"); }
static void loader_wraps(void) { wrong.sahara_wraps = true; loader_lies("A READ PAST THE END OF THE IMAGE, or too long: offset, length 0x10 0xfffffffffffffff8"); }
static void loader_unknown(void) { wrong.sahara_unknown = true; loader_lies("the modem asks for program 99, which sahara.txt does not name"); }

/* ... a loader that has crashed, and one that sends a packet longer than any is: told no, and it begins again */
static void loader_crashed(void)
{
	wrong.sahara_crash = true;
	goes("mdm=5");
	CHECK(SAID("THE CHIP HAS CRASHED and offers its memory: not taken") && SAID("THE MODEM IS IN MISSION MODE"), "not taken, and gone on");
	quieted("a loader that crashed");
}

static void loader_junk(void)
{
	wrong.sahara_junk = true;
	goes("mdm=5");
	CHECK(SAID("a packet whose length is not what it says") && SAID("THE MODEM IS IN MISSION MODE"), "refused, and gone on");
	quieted("a packet too long");
}

/* Nothing to start it with: the modem is not even reset. */
static void
files_missing(void)
{
	no_table = true;
	goes("mdm=7");
	CHECK(SAID("fw/mdmprog/sahara.txt is not in the image") && SAID("the modem is not reset"), "said");
	CHECK(spmi.writes == 0 && model.writes == 0 && rpmh_model.sends == 0, "nothing written");
}

static void
first_program_no_program(void)
{
	phone("mdm=4");
	memcpy(made_file("first.mbn")->bytes, "MZ\0\0", 4);
	hakios_sdx55_init();
	WAIT_FOR(!runs, 5000);
	CHECK(SAID("fw/mdmprog/first.mbn is not there, or no program") && spmi.writes == 0, "said, and not reset");
}

/* ---- the modem served ---- */

static void
serves(const char *arguments)
{
	goes(arguments);
	WAIT_FOR(hears.hellos >= 1 && hears.tftp_told[3] >= 11 && SAID("node 3 port 33: LOCATION"), 10000);
	CHECK(SAID("the router's channels are open and hello is said; the file system's are open too (0)"), "open");
	CHECK(SAID("HELLO FROM NODE 2") && SAID("a service: 16 (0x10), version 2, instance 1, at node 3 port 33: LOCATION"), "heard");
	CHECK(modem.wakes == 1, "the modem kept awake");
}

/* what a port of the modem's is answered with after a word of its own: waited for */
static void
modem_asks(uint32_t from_port, uint32_t to_port, const void *data, uint32_t size, unsigned answers)
{
	unsigned before;

	pthread_mutex_lock(&bus_mutex);
	before = hears.came;
	router_says(1, NODE_A, from_port, to_port, data, size, false);
	pthread_mutex_unlock(&bus_mutex);
	WAIT_FOR(hears.came >= before + answers, 3000);
	if (answers == 0) {
		usleep(30000);
	}
	CHECK(hears.came == before + answers, "%u answers to %u bytes: %u", answers, size, hears.came - before);
	CHECK(answers == 0 || (hears.last.to_port == from_port && hears.last.to_node == NODE_A && hears.last.from_port == to_port), "from there, to here");
}

#define ASK(port, text, answers)        modem_asks(port, 0x4002, text, sizeof(text) - 1, answers)
#define BLOCK(n)                        (hears.last.data[0] == 0 && hears.last.data[1] == 3 && hears.last.data[3] == (n))

static void
files_read(void)
{
	const struct made_file *so = made_file("modem_pr/so/563_0_0.mbn"), *dig = made_file("modem_pr/mcfg/mbn_sw.dig"), *far = made_file("h/b0166138");
	unsigned asked;

	serves("mdm=6");
	/* the way the modem reads one: the options answered, then a block for each acknowledgement, the last a short one */
	ASK(0x51, "\0\1/readonly/firmware/image/MODEM_PR/so/563_0_0.mbn\0octet\0blksize\0007680\0timeoutms\0001000\0tsize\0000\0wsize\00010\0", 1);
	CHECK(hears.last.size == 49 && memcmp(hears.last.data, "\0\6blksize\0007680\0tsize\0007780\0timeoutms\0001000\0wsize\0001\0", 49) == 0,
	    "the options as taken (%u bytes)", hears.last.size);
	ASK(0x51, "\0\4\0\0", 1);
	CHECK(BLOCK(1) && hears.last.size == 4 + 7680 && memcmp(hears.last.data + 4, so->bytes, 7680) == 0, "the first block");
	ASK(0x51, "\0\4\0\1", 1);
	CHECK(BLOCK(2) && hears.last.size == 4 + 100 && memcmp(hears.last.data + 4, so->bytes + 7680, 100) == 0, "the last");
	ASK(0x51, "\0\4\0\2", 0);
	/* a file of whole blocks ends with an empty one; one asked for without options begins at once, in blocks of 512 */
	ASK(0x52, "\0\1/readonly/vendor/firmware_mnt/image/modem_pr/mcfg/mbn_sw.dig\0octet\0", 1);
	CHECK(BLOCK(1) && hears.last.size == 4 + 512 && memcmp(hears.last.data + 4, dig->bytes, 512) == 0, "without options");
	ASK(0x52, "\0\4\0\17", 1);
	CHECK(BLOCK(16) && hears.last.size == 4, "an empty block ends it: %u bytes", hears.last.size);
	/* a piece of one, and a path too long to be kept as it is */
	ASK(0x53, "\0\1/readonly/firmware/image/modem_pr/so/563_0_0.mbn\0octet\0blksize\000512\0rsize\00020\0seek\0007770\0", 1);
	CHECK(memcmp(hears.last.data, "\0\6blksize\000512\0rsize\00020\0seek\0007770\0", 34) == 0, "a piece's options");
	ASK(0x53, "\0\4\0\0", 1);
	CHECK(BLOCK(1) && hears.last.size == 4 + 10 && memcmp(hears.last.data + 4, so->bytes + 7770, 10) == 0, "no more than there is: %u", hears.last.size);
	ASK(0x54, "\0\1/readonly/firmware/image/modem_pr/mcfg/configs/mcfg_sw/generic/a-carrier-with-a-long-name/its-country/mcfg_sw.mbn\0octet\0", 1);
	CHECK(BLOCK(1) && hears.last.size == 4 + 321 && memcmp(hears.last.data + 4, far->bytes, 321) == 0, "by its path's hash");
	/* what is not there, and what is not asked of the image at all */
	ASK(0x55, "\0\1/readonly/firmware/image/modem_pr/none.mbn\0octet\0", 1);
	CHECK(memcmp(hears.last.data, "\0\5\0\1File not found", 18) == 0, "not here");
	asked = files_asked;
	ASK(0x55, "\0\1/readonly/firmware/image/../../etc/passwd\0octet\0", 1);
	ASK(0x55, "\0\1/data/secret\0octet\0", 1);
	ASK(0x55, "\0\1/readonly/firmware/image/\0octet\0", 1);
	CHECK(files_asked == asked && hears.last.data[1] == 5, "no way out of the directory");
	hakios_sdx55_stop();
	quieted("files read");
}

static void
files_written(void)
{
	static uint8_t block[4 + 512] = { 0, 3, 0, 1 };

	serves("mdm=6");
	memset(block + 4, 0x5a, 512);
	/* kept in memory, and read back; a second write replaces the first */
	ASK(0x61, "\0\2/readwrite/server_check.txt\0octet\0", 1);
	CHECK(memcmp(hears.last.data, "\0\4\0\0", 4) == 0, "go on");
	modem_asks(0x61, 0x4002, block, 516, 1);
	CHECK(memcmp(hears.last.data, "\0\4\0\1", 4) == 0, "taken");
	ASK(0x61, "\0\3\0\2abc", 1);
	ASK(0x62, "\0\1/readwrite/server_check.txt\0octet\0blksize\0004096\0tsize\0000\0", 1);
	CHECK(memcmp(hears.last.data, "\0\6blksize\0004096\0tsize\000515\0", 25) == 0, "its size");
	ASK(0x62, "\0\4\0\0", 1);
	CHECK(BLOCK(1) && hears.last.size == 4 + 515 && hears.last.data[4] == 0x5a && memcmp(hears.last.data + 4 + 512, "abc", 3) == 0, "what was written");
	ASK(0x61, "\0\2/readwrite/server_check.txt\0octet\0", 1);
	ASK(0x61, "\0\3\0\1x", 1);
	ASK(0x62, "\0\1/readwrite/server_check.txt\0octet\0", 1);
	CHECK(BLOCK(1) && hears.last.size == 5, "replaced: %u", hears.last.size);
	/* elsewhere: taken and thrown away */
	ASK(0x63, "\0\2/readonly/firmware/image/modem_pr/so/563_0_0.mbn\0octet\0", 1);
	ASK(0x63, "\0\3\0\1x", 1);
	/* a block far past what is kept: acknowledged, and nowhere */
	ASK(0x64, "\0\2/readwrite/big\0octet\0blksize\0007680\0", 1);
	ASK(0x64, "\0\3\377\377yyyyyyyyyyyyyyyy", 1);
	ASK(0x65, "\0\1/readwrite/big\0octet\0", 1);
	CHECK(BLOCK(1) && hears.last.size == 4, "nothing of it kept");
	/* sixteen files are kept, and no more */
	for (unsigned i = 0; i < 20; i++) {
		char ask[64] = { 0, 2 };
		int n = snprintf(ask + 2, sizeof(ask) - 2, "/readwrite/file%u", i);

		memcpy(ask + 2 + n + 1, "octet", 6);
		modem_asks(0x70 + i, 0x4002, ask, (uint32_t)(2 + n + 1 + 6), 1);
	}
	hakios_sdx55_stop();
	quieted("files written");
}

/* Datagrams cut short, without their ends, or of nothing that is known: none is read past its last byte. */
static void
malformed(void)
{
	uint8_t junk[40] = { 0 };

	serves("mdm=6");
	ASK(0x81, "\0\1/readwrite/no end", 1);
	ASK(0x81, "\0\1/readwrite/x\0octet no end", 1);
	ASK(0x81, "\0\1/readwrite/x\0octet\0blksize", 1);
	ASK(0x81, "\0\1/readwrite/x\0octet\0blksize\00099", 1);
	ASK(0x81, "\0\1", 0);
	ASK(0x81, "\0\1\0\0", 1);
	ASK(0x81, "\0", 0);
	ASK(0x81, "\0\4\0\1", 0);                       /* an acknowledgement in no session */
	ASK(0x81, "\0\3\0\0", 1);
	ASK(0x81, "\0\5\0\11", 0);
	ASK(0x81, "\0\11\0\0", 0);
	pthread_mutex_lock(&bus_mutex);
	for (unsigned n = 1; n < sizeof(junk); n += 3) {
		modem_says(21, junk, n);
	}
	junk[0] = 1;                                    /* a size of 2^32 - 1 in a datagram of 40 bytes */
	junk[4] = 1;
	memset(junk + 20, 0xff, 4);
	modem_says(21, junk, 40);
	router_says(4, NODE_A, 0xfffffffe, 0xfffffffe, "\4\0\0\0", 4, false);
	router_says(1, NODE_A, 5, 0x4444, "hello", 5, true);    /* a port where nobody listens: its sender is answered all the same */
	pthread_mutex_unlock(&bus_mutex);
	WAIT_FOR(hears.resumes >= 1, 3000);
	CHECK(hears.resumes >= 1 && SAID("that are no datagram") && SAID("to our port 0x4444, where nobody listens"), "said, and gone on");
	hakios_sdx55_stop();
	quieted("malformed datagrams");
}

/* what was asked of the modem's memory by us, waited for */
static void
files_channel(const void *says, uint32_t length)
{
	unsigned before = hears.file_words;

	pthread_mutex_lock(&bus_mutex);
	modem_says(11, says, length);
	pthread_mutex_unlock(&bus_mutex);
	WAIT_FOR(hears.file_words > before, 3000);
	CHECK(hears.file_words == before + 1, "one answer (%u)", hears.file_words - before);
}

/* The modem hands its file systems over: answered, read to the end, thrown away, and nothing of them said. */
static void
file_system(void)
{
	const uint32_t hello[12] = { 1, 0x30, 2, 1, 0, 2 }, debug[6] = { 0x10, 0x18, 0x9000, 0, 128, 0 };
	uint32_t table[32] = { 0 };
	static uint8_t region[0x1000];
	uint64_t left[2] = { 0x2801, 0x30 };

	serves("mdm=6");
	memset(region, 'S', sizeof(region));
	files_channel(hello, sizeof(hello));
	CHECK(hears.file_length == 0x30 && hears.file_word[0] == 2 && hears.file_word[5] == 2, "its mode given back");
	files_channel(debug, sizeof(debug));
	CHECK(hears.file_length == 0x20 && hears.file_word[0] == 0x11 && hears.file_word[2] == 0x9000 && hears.file_word[4] == 128, "the table asked for");
	table[2] = 0x100000;
	table[4] = (uint32_t)left[0];
	table[16 + 2] = 0x200000;
	table[16 + 3] = 1;                              /* (above 4 GB) */
	table[16 + 4] = (uint32_t)left[1];
	files_channel(table, sizeof(table));
	for (unsigned r = 0; r < 2; r++) {
		for (uint64_t at = 0; at < left[r];) {
			uint32_t n = hears.file_word[4];

			CHECK(hears.file_word[0] == 0x11 && hears.file_word[2] == table[16 * r + 2] + at && hears.file_word[3] == r && n != 0 && n <= 0x1000 &&
			    at + n <= left[r], "region %u at %#llx: %#x, %u bytes", r, (unsigned long long)at, hears.file_word[2], n);
			if (failures) {
				return;
			}
			at += n;
			files_channel(region, n);
		}
	}
	CHECK(hears.file_length == 8 && hears.file_word[0] == 7, "then its reset");
	CHECK(SAID("time 1: 2 regions, 10289 bytes read and thrown away") && !SAID("SSS"), "counted");
	/* a table that asks for everything there is: given up at some point */
	files_channel(debug, sizeof(debug));
	table[4] = table[5] = 0xffffffff;
	files_channel(table, sizeof(table));
	efs.bytes = EFS_MOST - 0x1000;
	files_channel(region, sizeof(region));
	CHECK(hears.file_word[0] == 7, "no end to it, and ended");
	hakios_sdx55_stop();
	quieted("the file system's copies");
}

static uint32_t
the_fix(struct hakios_gnss_fix *fix)
{
	struct sysctl_req req = { .oldptr = fix, .oldlen = sizeof(*fix) };

	return (uint32_t)sysctl_gnss(NULL, NULL, 0, &req);
}

/* All of it: the modem into low power, the receiver started as an SDX55 wants it, a position for gpsd's device -- and nothing of
 * the position in the log. */
static void
receiver(void)
{
	static const uint16_t order[] = { 0x37, 0x36, 0x20, 0x21, 0x4a, 0x3a, 0x22 };
	struct hakios_gnss_fix fix = { 0 };

	phone("mdm=7");
	CHECK(the_fix(&fix) == ENODEV, "no receiver before");
	hakios_sdx55_init();
	WAIT_FOR(hears.asked_count >= 7, 20000);
	CHECK(hears.mode == 1 && hears.mode_sets == 1 && SAID("the modem's mode is 3") && SAID("low power asked for (time 1): TAKEN"), "low power, once");
	CHECK(hears.asked_count == 7 && memcmp(hears.asked, order, sizeof(order)) == 0, "asked in this order: %#x %#x %#x %#x %#x %#x %#x", hears.asked[0],
	    hears.asked[1], hears.asked[2], hears.asked[3], hears.asked[4], hears.asked[5], hears.asked[6]);
	WAIT_FOR(SAID("position report 1"), 3000);
	CHECK(SAID("the GNSS engine is ON") && the_fix(&fix) == 0 && fix.valid == 0, "the position it was given is no fix");
	pthread_mutex_lock(&bus_mutex);
	location_says_fix(0, 1);
	pthread_mutex_unlock(&bus_mutex);
	WAIT_FOR(SAID("that position is good to 14 m"), 3000);
	CHECK(SAID("A POSITION") && the_fix(&fix) == 0 && fix.valid == 1, "a fix for gpsd");
	CHECK(!SAID("12.34") && !SAID("98.76") && !SAID("c028b0fc"), "and nowhere in the log");
	/* a session the modem ends in a timeout is started again, and only that */
	pthread_mutex_lock(&bus_mutex);
	location_says_fix(3, 0);
	pthread_mutex_unlock(&bus_mutex);
	gnss_poke = true;
	WAIT_FOR(hears.asked_count >= 8, 5000);
	CHECK(hears.asked_count == 8 && hears.asked[7] == 0x22 && SAID("ended in a timeout: started again (sent)"), "started again");
	hakios_sdx55_stop();
	CHECK(hears.asked[hears.asked_count - 1] == 0x23, "the receiver is stopped first: %#x", hears.asked[hears.asked_count - 1]);
	CHECK(the_fix(&fix) == ENODEV && SAID("over after step 7 of 7"), "no receiver after");
	quieted("a receiver");
}

static int match_calls, match_fail;
int board_baseband_probe(void)
{
	match_calls++;
	CHECK(inventory.done && inventory.revision && !inventory.port, "inventory complete and port closed first");
	return match_fail ? 0 : 22;
}

static unsigned snapshot_calls;
int board_baseband_snapshot(unsigned mode, unsigned revision_bytes, unsigned slots, unsigned present)
{
	snapshot_calls++;
	CHECK(mode == 1 && revision_bytes == 11 && slots == 2 && !present, "only the real observations");
	CHECK(qm_trial.next == 6 && !qm_trial.running && !qm.failed, "complete before publication");
	return board_baseband_probe();
}

/* One independent inventory trip. In particular, a SET response is not the
 * readback: on a lying modem neither a revision nor a card is asked for. */
static void
probe_trial(const char *args, unsigned revision, unsigned cards, const char *line)
{
	phone(args);
	hakios_sdx55_init();
	WAIT_FOR(hears.asked_count >= 7 && (!line || SAID(line)), 5000);
	CHECK(hears.asked_count >= 7, "GNSS still available");
	CHECK(line ? SAID(line) : !SAID("mdm-probe:"), "expected inventory result");
	CHECK(hears.revisions == revision && hears.cards == cards && hears.mode_sets == 1, "read only, once");
	CHECK(!SAID("not-for-log") && !SAID("mdm-probe: slots=0"), "no dump or false empty");
	if (line && strstr(line, "stopped")) {
		CHECK(!SAID("mdm-probe: slots="), "never mistake an error for an absent SIM");
	}
	hakios_sdx55_stop();
	quieted("inventory");
	CHECK(!snapshot_calls, "no QMUX snapshot on a passive trial");
	CHECK(match_calls == (line && strstr(line, "mdm-match:") ? 1 : 0), "exactly one publication only when allowed");
}

#define PROBE_ARGS "mdm=7 mdm_probe=1"
#define MATCH_ARGS PROBE_ARGS " dt_baseband=1 cc_probe=1 mdm_match=1"
static void match_empty(void) { probe_trial(MATCH_ARGS, 1, 1, "mdm-match: published nodes=22 transport=off"); }
static void match_missing_dt(void) { probe_trial(PROBE_ARGS " cc_probe=1 mdm_match=1", 1, 1, "present=0 low_power=1 done"); }
static void match_missing_cc(void) { probe_trial(PROBE_ARGS " dt_baseband=1 mdm_match=1", 1, 1, "present=0 low_power=1 done"); }
static void match_missing_inventory(void) { probe_trial("mdm=7 dt_baseband=1 cc_probe=1 mdm_match=1", 0, 0, NULL); }
static void match_disabled(void) { probe_trial(PROBE_ARGS " dt_baseband=1 cc_probe=1 mdm_match=0", 1, 1, "present=0 low_power=1 done"); }
static void match_card(void) { wrong.card_state = 1; probe_trial(MATCH_ARGS, 1, 1, "present=1 low_power=1 done"); }
static void match_error(void) { wrong.card_state = 2; probe_trial(MATCH_ARGS, 1, 1, "stopped (invalid card status)"); }
static void match_denied(void) { match_fail = 1; probe_trial(MATCH_ARGS, 1, 1, "mdm-match: failed nodes=0 transport=off"); }
static void probe_default(void) { probe_trial("mdm=7", 0, 0, NULL); }
static void probe_bad_switch(void) { probe_trial("mdm=7 mdm_probe=2", 0, 0, NULL); }
static void probe_absent(void) { probe_trial(PROBE_ARGS, 1, 1, "slots=2 present=0 low_power=1 done"); }
static void probe_one(void) { wrong.card_state = 1; probe_trial(PROBE_ARGS, 1, 1, "slots=2 present=1 low_power=1 done"); }
static void probe_wrong_mode(void) { wrong.mode_unchanged = true; probe_trial(PROBE_ARGS, 0, 0, "stopped (low power not confirmed)"); }
static void probe_error(void) { wrong.card_state = 2; probe_trial(PROBE_ARGS, 1, 1, "stopped (invalid card status)"); }
static void probe_bad_result(void) { wrong.revision_error = true; probe_trial(PROBE_ARGS, 1, 0, "stopped (management reply)"); }
static void probe_silent(void) { wrong.revision_silent = true; probe_trial(PROBE_ARGS, 1, 0, "stopped (response timeout)"); }
static void probe_lost(void) { wrong.uim_lost = true; probe_trial(PROBE_ARGS, 1, 1, "stopped (UIM withdrawn)"); }

#define QM_ARGS MATCH_ARGS " mdm_qmux=1"

/* CC3: the location service was already known when the SET was
 * accepted. Exercise both orders without changing which services arrive. */
static void
probe_serial(void)
{
	probe_trial(PROBE_ARGS " mdm_probe_serial=1", 1, 1, "slots=2 present=0 low_power=1 done");
	CHECK(!hears.loc_before_cards, "LOC waited for the readback and slot inventory");
}

static void
probe_parallel(void)
{
	probe_trial(PROBE_ARGS " mdm_probe_serial=0", 1, 1, "slots=2 present=0 low_power=1 done");
	CHECK(hears.loc_before_cards, "unchanged order unless requested");
}

static void
probe_serial_rejected(void)
{
	wrong.mode_unchanged = true;
	phone(QM_ARGS " mdm_probe_serial=1");
	hears.mode = 5;
	hakios_sdx55_init();
	WAIT_FOR(SAID("stopped (low power not confirmed)"), 5000);
	CHECK(SAID("mode_bytes=1 mode=5") && SAID("low power not confirmed"), "distinguish an unconfirmed mode");
	hakios_sdx55_stop();
	quieted("probe failed");
	CHECK(hears.mode_sets == 1 && !hears.revisions && !hears.cards && !hears.asked_count, "no retry or LOC on failure");
	CHECK(!snapshot_calls && !match_calls, "no snapshot or service on failure");
}

static void
qm_check_closed(void)
{
	for (unsigned i = 0; i < QM_CHANS; i++) {
		for (unsigned j = 0; j < QM_SERVICES; j++) {
			struct qm_client *c = &qm.channel[i].client[j];
			uint8_t empty[QM_REPLY_MAX] = {0};
			CHECK(!c->port && !c->request && !c->length && !memcmp(c->bytes, empty, sizeof(empty)), "port and scratch cleared");
		}
	}
}

static void
qm_run(const char *result)
{
	phone(QM_ARGS);
	hakios_sdx55_init();
	WAIT_FOR(hears.asked_count >= 7 && SAID(result), 5000);
	CHECK(SAID(result), "expected %s", result);
	CHECK(hears.mode_sets == 1 && hears.mode == 1 && hears.asked_count >= 7, "only the existing low-power SET, GNSS available");
	CHECK(!SAID("not-for-log"), "no revision text");
	hakios_sdx55_stop();
	quieted("qmux");
	CHECK(snapshot_calls == !wrong.qm_fault, "snapshot once or not at all");
	CHECK(match_calls == !wrong.qm_fault, "publish only after all six answers, calls=%d", match_calls);
	CHECK(!qm_trial.running && qm.failed == !!wrong.qm_fault, "trial retired");
	qm_check_closed();
}

static void
qm_both(void)
{
	qm_run("mdm-match: published nodes=22 transport=off");
	CHECK(hears.revisions == 3 && hears.cards == 3 && qm.issued == 4, "one check and two independent reads");
	CHECK(SAID("6 replies mode=1 revision_present=1 slots=2 present=0 local_clients=0 done"), "both passed");
	for (unsigned i = 0; i < 4; i++) {
		CHECK(hears.qm_port[i] != 0, "used a QRTR port");
		for (unsigned j = 0; j < i; j++) CHECK(hears.qm_port[i] != hears.qm_port[j], "distinct QRTR ports");
	}
}
static void qm_bad_mode(void) { wrong.qm_fault = 1; qm_run("mdm-qmux: stopped (service or reply), replies=0"); }
static void qm_bad_revision(void) { wrong.qm_fault = 2; qm_run("mdm-qmux: stopped (service or reply), replies=1"); }
static void qm_silent(void) { wrong.qm_fault = 3; qm_run("mdm-qmux: stopped (timeout), replies=1"); }
static void qm_changed_card(void) { wrong.qm_fault = 4; qm_run("mdm-qmux: stopped (service or reply), replies=2"); }
static void qm_withdrawal(void) { wrong.qm_fault = 5; qm_run("mdm-qmux: stopped (service or reply), replies=5"); }
static void qm_disabled(void) { probe_trial(MATCH_ARGS " mdm_qmux=0", 1, 1, "mdm-match: published"); CHECK(!qm.issued, "off"); }
static void qm_not_requested(void) { probe_trial(PROBE_ARGS " mdm_qmux=1", 1, 1, "present=0 low_power=1 done"); CHECK(!qm.issued, "alone"); }
static void qm_initial_card(void) { wrong.card_state = 1; probe_trial(QM_ARGS, 1, 1, "present=1 low_power=1 done"); CHECK(!qm.issued, "card"); }

/* A GET reply starts the SET inside router_input, after the poll timestamp.
 * Crossing the next millisecond must not instantly time out the SET. */
static void
dms_same_poll(void)
{
	dms.there = true;
	dms.waiting = DMS_SET_OPERATING_MODE;
	dms.sent_at = 373;
	dms.again_at = 20000;
	receiver_tick(372);
	CHECK(dms.waiting && !dms.settled, "reply sent in the same poll is not late");
	receiver_tick(373 + DMS_ANSWER_MS - 1);
	CHECK(dms.waiting && !dms.settled, "reply still has one millisecond");
	receiver_tick(373 + DMS_ANSWER_MS);
	CHECK(!dms.waiting && dms.settled, "real timeout still at its deadline");
}

static void
qm_isolation(void)
{
	/* A fixture with no MHI device. All writes below are malformed or local. */
	mdm_thread_is = current_thread();
	router_up = true;
	dms.there = true;
	dms.node = inventory.node = NODE_B;
	dms.mode = 1;
	dms.number = 0x20;
	inventory.number = 0x23;
	for (unsigned i = 0; i < 2; i++) {
		router_servers[i].there = true;
		router_servers[i].node = NODE_B;
		router_servers[i].port = i ? 0x23 : 0x20;
		router_servers[i].service = qm_services[i];
		router_servers[i].instance = 1;
	}
	uint8_t f[18] = {1,15,0,0,0,0,0,1,QM_GET,0,4,0,1,1,0,3};
	for (unsigned n = 0; n < sizeof(f); n++) CHECK(!qm_write(0, f, n, 0), "refuse service 3 and bad lengths");
	CHECK(!qm_write(2, f, 16, 0), "no other channel");
	f[15] = DMS_SERVICE;
	CHECK(qm_write(0, f, 16, 0), "local allocation");
	uint8_t reply[64];
	CHECK(!qm_read(0, reply, 23) && !qm_read(1, reply, sizeof(reply)), "no truncation or other channel");
	CHECK(qm_read(0, reply, sizeof(reply)) == 24 && reply[23] == 1, "local CTL reply");
	CHECK(!qm_write(0, f, 16, 0) && qm_trial_ctl(1, QM_GET, 0, 0), "duplicate refused, other channel separate");
	uint8_t q[14] = {1,12,0,0,DMS_SERVICE,1,0,42,0,0x2e,0,0,0};
	CHECK(!qm_write(0, q, 13, 0), "no SET");
	q[9] = 0x25;
	CHECK(!qm_write(0, q, 13, 0), "no identities");
	q[9] = 0x2d;
	CHECK(!qm_write(1, q, 13, 0), "no other owner");
	q[1]++;
	CHECK(!qm_write(0, q, 14, 0), "no data following a GET");
	q[1]--;
	q[11] = 1;
	CHECK(!qm_write(0, q, 13, 0), "no body");
	q[11] = 0;
	q[6] = 1;
	CHECK(!qm_write(0, q, 13, 0), "no compound SDU");
	uint8_t del[17] = {1,16,0,0,0,0,0,8,QM_RELEASE,0,5,0,1,2,0,DMS_SERVICE,1};
	CHECK(!qm_write(1, del, 17, 0), "no release on another channel");
	struct qm_client *c = &qm.channel[0].client[0];
	c->request = DMS_GET_OPERATING_MODE;
	c->serial = 2;
	c->txn = 0x1234;
	c->sent = since_reset_ms();
	uint8_t packet[] = {2,2,0,0x2d,0,15,0, 2,4,0,0,0,0,0, 1,1,0,1, 9,1,0,0xac};
	qm_receive(c, NODE_B, 0x21, packet, sizeof(packet));
	packet[1] = 1;
	qm_receive(c, NODE_B, 0x20, packet, sizeof(packet));
	packet[1] = 2;
	packet[3] = 0x23;
	qm_receive(c, NODE_B, 0x20, packet, sizeof(packet));
	CHECK(c->request && !c->length, "an unrelated sender, late transaction or other operation cannot complete a read");
	packet[3] = 0x2d;
	qm_receive(c, NODE_B, 0x20, packet, sizeof(packet));
	CHECK(qm_read(0, reply, sizeof(reply)) == 24 && reply[23] == 1 && qm_get16(reply+7) == 0x1234, "only the selected TLV and original transaction");
	uint8_t sync[12] = {1,11,0,0,0,0,0,5,QM_SYNC,0,0,0};
	CHECK(qm_write(0, sync, sizeof(sync), 0) && qm_read(0, reply, sizeof(reply)) == 19, "local sync");
	CHECK(!c->port && qm.channel[1].client[0].port, "sync is local");
	CHECK(qm_trial_ctl(1, QM_RELEASE, 0, 0), "second channel release");
	CHECK(!router_out, "no radio requests");
	qm_check_closed();
	struct hakios_qrtr_port *occupied[7];
	for (unsigned i = 0; i < 7; i++) occupied[i] = qrtr_open(NULL, NULL, NULL);
	inventory.qmux = inventory.publish = true;
	qm_tick(1);
	CHECK(!inventory.publish && qm.failed && !qm_trial.running, "no partial table after running out of ports");
	qm_check_closed();
	for (unsigned i = 0; i < 7; i++) {
		CHECK(occupied[i] && occupied[i]->number, "a different client keeps its port");
		qrtr_close(occupied[i]);
	}
}

static void
probe_wire(void)
{
	uint8_t reply[] = { 2, 4, 0, 0, 0, 0, 0, 1, 1, 0, 1, 1, 1, 0, 2 };
	size_t size;
	unsigned present = 9;
	uint8_t slot[30] = { [8] = 1, [9] = 1, [14] = 1, [21] = 1 };

	for (unsigned n = 0; n < 11; n++) {
		CHECK(!inventory_field(reply, n, 1, &size), "short TLV at %u", n);
	}
	CHECK(inventory_field(reply, 11, 1, &size) == reply + 10 && size == 1, "one successful result and field");
	CHECK(!inventory_field(reply, sizeof(reply), 1, &size), "duplicate field");
	CHECK(!inventory_field(reply + 7, 4, 1, &size), "missing result");
	CHECK(inventory_cards(slot, sizeof(slot), &present) && present == 1, "one application");
	for (unsigned n = 0; n < sizeof(slot); n++) {
		CHECK(!inventory_cards(slot, n, &present), "short slot at %u", n);
	}
	slot[8] = 0;
	CHECK(!inventory_cards(slot, 9, &present), "zero slots unknown");
	slot[8] = 1;
	slot[9] = 0;
	CHECK(!inventory_cards(slot, sizeof(slot), &present), "absent with applications");
	inventory.request = PROBE_CARD_STATUS;
	inventory.node = 4;
	inventory.number = 30;
	inventory.sequence = 3;
	uint8_t msg[] = { 2, 3, 0, 0x2f, 0, 0, 0 };
	inventory_receive(NULL, 4, 31, msg, sizeof(msg));
	inventory_receive(NULL, 5, 30, msg, sizeof(msg));
	msg[1] = 2;
	inventory_receive(NULL, 4, 30, msg, sizeof(msg));
	CHECK(!inventory.done, "foreign port, node or old transaction ignored");
	msg[1] = 3;
	inventory_receive(NULL, 4, 30, msg, sizeof(msg));
	CHECK(inventory.done && SAID("stopped (card reply)"), "matching but malformed response stops");
}

/* Low power refused, as a modem without its configurations does: asked again, and the receiver tried meanwhile. */
static void
low_power_refused(void)
{
	wrong.low_power_refused = true;
	phone("mdm=7");
	hakios_sdx55_init();
	WAIT_FOR(hears.asked_count >= 7, 20000);
	CHECK(SAID("low power asked for (time 1): refused (QMI error 52)") && hears.asked_count >= 7, "gone on");
	wrong.low_power_refused = false;
	dms.again_at = 0;
	WAIT_FOR(hears.mode == 1, 5000);
	CHECK(hears.mode == 1 && hears.mode_sets == 2, "asked again (%u)", hears.mode_sets);
	hakios_sdx55_stop();
	quieted("low power refused at first");
}

/* The modem's services for another client of the kernel's: told of what was there and what comes, and of their going. */
static unsigned told_there, told_gone;

static void
client_server(void *context __unused, bool arrived, uint32_t service, uint32_t version, uint32_t instance, uint32_t node, uint32_t port)
{
	CHECK(service == 0x10 && version == 2 && instance == 1 && node == NODE_B && port == 0x21, "the one asked for");
	*(arrived ? &told_there : &told_gone) += 1;
}

static void client_hears(void *context __unused, uint32_t node __unused, uint32_t port __unused, const void *data __unused, size_t length __unused) { }

static struct hakios_qrtr_port *
client(void)
{
	const struct hakios_qrtr_ops *ops = hakios_sdx55_qrtr();
	struct hakios_qrtr_port *of = ops != NULL ? ops->open(client_hears, client_server, NULL) : NULL;

	CHECK(of != NULL && ops->lookup(of, 0x10, 0, 0) == 0, "a port and a lookup");
	WAIT_FOR(told_there == 1, 3000);
	CHECK(told_there == 1, "told once of what is there (%u)", told_there);
	return of;
}

/* The modem restarts by itself: its registers say so, everybody is told, and it is put into reset. */
static void
modem_restarts(void)
{
	struct hakios_qrtr_port *of;

	serves("mdm=7");
	of = client();
	wrong.window_gone = true;
	WAIT_FOR(!runs, 10000);
	CHECK(SAID("AN ERROR of the device's, or its link is down") && SAID("THE MODEM'S LINK IS GONE"), "said");
	CHECK(told_gone == 1 && hakios_sdx55_qrtr() == NULL && qrtr_send(of, NODE_B, 0x21, "x", 1) == ENOTCONN, "its services are gone (%u)", told_gone);
	quieted("a modem that restarts");
}

/* What the modem writes is not believed: a place outside an event ring, and a transfer that was never given to it. */
static void
place_outside_a_ring(void)
{
	serves("mdm=6");
	pthread_mutex_lock(&bus_mutex);
	dma_put(entry_at(0x60, 2, 7), (uint32_t)ENTRY64(0x60, 2, 3) + 256 * 16);
	pthread_mutex_unlock(&bus_mutex);
	WAIT_FOR(!runs, 10000);
	CHECK(SAID("THE DEVICE'S PLACE IN AN EVENT RING IS NOT IN IT") && SAID("THE MODEM'S LINK IS GONE"), "said");
	quieted("a place outside a ring");
}

static void
transfer_never_given(void)
{
	serves("mdm=6");
	pthread_mutex_lock(&bus_mutex);
	modem_event(2, ENTRY64(0x58, 21, 3) + 8, 2u << 24 | 32, 21u << 24 | 0x22u << 16);
	pthread_mutex_unlock(&bus_mutex);
	WAIT_FOR(!runs, 10000);
	CHECK(SAID("A TRANSFER TOLD OF THAT WAS NOT GIVEN TO THE DEVICE") && SAID("THE MODEM'S LINK IS GONE"), "said");
	quieted("a transfer never given");
}

/* ... and one longer than its buffer is cut to it */
static void
length_past_a_buffer(void)
{
	serves("mdm=6");
	pthread_mutex_lock(&bus_mutex);
	{
		uint64_t element = ENTRY64(0x58, 21, 3) + modem.channel[21].at * 16;

		memset(dma(dma_word64(element), 0x2000), 0, 0x2000);
		modem.channel[21].at = element_after(21, modem.channel[21].at);
		modem_event(2, element, 2u << 24 | 0xffff, 21u << 24 | 0x22u << 16);
	}
	pthread_mutex_unlock(&bus_mutex);
	WAIT_FOR(SAID("8192 bytes from the modem that are no datagram"), 3000);
	CHECK(SAID("8192 bytes from the modem that are no datagram"), "a buffer's worth");
	hakios_sdx55_stop();
	quieted("a length past a buffer");
}

/* Enough of them that every ring goes round: more datagrams than a ring has elements, both ways. */
static void
rings_go_round(void)
{
	serves("mdm=6");
	for (unsigned i = 0; i < 400; i++) {
		ASK(0x91, "\0\1/data/none\0octet\0", 1);
	}
	CHECK(router_in > 400 && from_router.dropped == 0, "%u in, %u dropped", router_in, from_router.dropped);
	hakios_sdx55_stop();
	quieted("rings that go round");
}

/* The run ends while a step waits: it gives up at once. */
static void
ends_while(const char *words)
{
	struct timespec from, to;

	phone("mdm=7");
	fake_delay_divisor = 5;
	hakios_sdx55_init();
	WAIT_FOR(SAID(words), 20000);
	usleep(50000);
	clock_gettime(CLOCK_MONOTONIC, &from);
	hakios_sdx55_stop();
	clock_gettime(CLOCK_MONOTONIC, &to);
	CHECK(to.tv_sec - from.tv_sec < 2, "not sat out: %ld s", (long)(to.tv_sec - from.tv_sec));
	quieted("a run that ends meanwhile");
}
static void ends_while_not_ready(void) { wrong.never_ready = true; ends_while("THE BOOT ROM TOOK THE FIRST PROGRAM"); }
static void ends_while_silent(void) { wrong.sahara_silent = true; ends_while("mdm: step 4: done"); }

/*
 * A panic at any point of the way in, and while the modem is served: the kernel goes back to the loader from where it is, with one
 * processor, whoever holds a lock never letting it go. The modem must be off after hakios_sdx55_quiesce(), without one access that
 * nobody answers. Each in a process of its own.
 */
static unsigned panics_at;

static void
panics(void)
{
	hakios_sdx55_quiesce();
	failures = 0;
	CHECK(hung == 0, "a panic at write %u: an access nobody answers, at %#x", panics_at, last_stray);
	CHECK(!touched && (pon_writes == 0 || quiet_now(true)), "a panic at write %u: the modem is not off", panics_at);
	_exit(failures != 0);
}

static void
a_panic_anywhere(void)
{
	unsigned bad = 0, tried = 0, all = 0;
	int pipes[2], status = 0;
	pid_t child;

	CHECK(pipe(pipes) == 0, "a pipe");
	if ((child = fork()) == 0) {
		serves("mdm=7");
		(void)!write(pipes[1], &any_writes, sizeof(any_writes));
		_exit(0);
	}
	close(pipes[1]);
	(void)!read(pipes[0], &all, sizeof(all));
	waitpid(child, &status, 0);
	CHECK(all > 1000, "%u writes in a whole run", all);
	/* (each of the first 700: the reset, the port, the SMMU; then one in 23) */
	for (unsigned at = 1; at < all; at += at < 700 ? 3 : 23, tried++) {
		if ((child = fork()) == 0) {
			phone("mdm=7");
			panic_now = panics;
			panics_at = writes_to_go = at;
			hakios_sdx55_init();
			WAIT_FOR(!runs || SAID("mdm: step 6: done"), 20000);
			usleep(200000);
			_exit(0);                       /* (a run of fewer writes than the first) */
		}
		waitpid(child, &status, 0);
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			fprintf(stderr, "FAIL a panic at write %u: the kernel does not come back (%#x)\n", at, (unsigned)status);
			bad++;
		}
	}
	CHECK(bad == 0, "%u of %u panics leave the modem on", bad, tried);
	fprintf(stderr, "%u panics\n", tried);
}

/* ---- Sahara alone (board/sahara.h) -------------------------------------------------------------------------------------------- */

static uint8_t sahara_said[64];
static uint32_t sahara_sent, sahara_packets, sahara_fails_at;

static int
sahara_test_send(const void *bytes, uint32_t length)
{
	memcpy(sahara_said, bytes, length < sizeof(sahara_said) ? length : sizeof(sahara_said));
	sahara_sent += length;
	return ++sahara_packets == sahara_fails_at ? EIO : 0;
}

static const uint8_t *
sahara_test_image(uint64_t number, uint64_t *size)
{
	static uint8_t bytes[100000];

	*size = sizeof(bytes);
	return number == 13 ? bytes : NULL;
}

static void sahara_test_say(const char *what __unused, uint64_t a __unused, uint64_t b __unused, uint64_t c __unused) { }

static uint32_t
sahara_packet(struct sahara *s, const uint32_t *words, uint32_t length)
{
	uint8_t bytes[64];

	memcpy(bytes, words, length < sizeof(bytes) ? length : sizeof(bytes));
	sahara_sent = 0;
	memset(sahara_said, 0, sizeof(sahara_said));
	(void)sahara_input(s, bytes, length);
	return word_of(sahara_said);
}

static void
sahara_words(void)
{
	struct sahara s;

#define SAY(...)        sahara_packet(&s, (const uint32_t[]){ __VA_ARGS__ }, sizeof((const uint32_t[]){ __VA_ARGS__ }))
	sahara_begin(&s, sahara_test_send, sahara_test_image, sahara_test_say);
	CHECK(SAY(1, 0x30, 2, 1, 0x400, 3, 0, 0, 0, 0, 0, 0) == 2 && word_of(sahara_said + 20) == 3, "HELLO in command mode is answered in it");
	CHECK(SAY(0x0b, 8) == 0x0c && word_of(sahara_said + 8) == 0, "and switched to the transfer");
	CHECK(SAY(1, 0x30, 3, 3, 0x400, 0, 0, 0, 0, 0, 0, 0) == 7, "a chip that speaks no version of ours");
	CHECK(SAY(1, 0x30, 2, 1, 0x400, 2, 0, 0, 0, 0, 0, 0) == 7, "a mode that is none");
	CHECK(SAY(3, 0x14, 13, 0, 80) == 0 && sahara_sent == 80, "a read");
	CHECK(SAY(3, 0x14, 13, 99999, 1) == 0 && sahara_sent == 1 && SAY(3, 0x14, 13, 99999, 2) == 7 && SAY(3, 0x14, 13, 100000, 1) == 7, "to its last byte");
	CHECK(SAY(3, 0x14, 13, 0, 0) == 7, "a read of nothing");
	CHECK(SAY(3, 0x14, 14, 0, 1) == 7, "another image meanwhile");
	CHECK(SAY(4, 0x10, 14, 0) == 7 && s.state != SAHARA_FAILED, "the end of another");
	sahara_begin(&s, sahara_test_send, sahara_test_image, sahara_test_say);
	sahara_packets = 0;
	CHECK(SAY(0x12, 0x20, 13, 0, 0, 0, 100000, 0) == 0 && sahara_sent == 100000 && sahara_packets == 4, "in packets of 32K: %u", sahara_packets);
	CHECK(SAY(4, 0x10, 13, 0) == 5 && s.images_done == 1, "done");
	CHECK(SAY(4, 0x10, 13, 1) == 0 && s.images_done == 1, "an end with an error is not answered");
	CHECK(SAY(3, 0x18, 13, 0, 80) == 7 && SAY(3, 0x18, 13, 0, 80, 0) == 7 && SAY(4, 0x0c, 13) == 7, "lengths that are not theirs");
	CHECK(sahara_input(&s, sahara_said, 0) == 0 && word_of(sahara_said) == 7, "no packet at all");
	CHECK(SAY(6, 0x0c, 0) == 0 && s.state != SAHARA_FINISHED && SAY(6, 0x0c, 1) == 0 && s.state == SAHARA_FINISHED, "more to come, then over");
	sahara_begin(&s, sahara_test_send, sahara_test_image, sahara_test_say);
	sahara_packets = 0;
	sahara_fails_at = 2;
	(void)SAY(3, 0x14, 13, 0, 99999);
	CHECK(s.state == SAHARA_FAILED && sahara_packets == 2, "a send that fails ends it");
	sahara_fails_at = 0;
	sahara_begin(&s, sahara_test_send, sahara_test_image, sahara_test_say);
	for (unsigned i = 0; i < 8; i++) {
		CHECK(SAY(0x55, 8) == 7 && s.state != SAHARA_FAILED, "reset %u", i);
	}
	CHECK(SAY(0x55, 8) == 0 && s.state == SAHARA_FAILED, "and no more");
#undef SAY
}

/* The one phone that has the modem: its board says what the 16.5 port has in its code. */
static void
the_k40(void)
{
	const struct hakios_board *b;

	board = "alioth";
	b = hakios_board();
	CHECK(b != NULL && hakios_board_has(HAKIOS_HAS_MODEM_SDX55), "listed");
	CHECK(b->pcie_modem.parf == 0x01c10000 && b->pcie_modem.phy == 0x01c16000 && b->pcie_modem.dbi == 0x64000000 && b->pcie_modem.bar == 0x64300000 &&
	    b->pcie_modem.gdscr == 0x6004 && b->pcie_modem.reset == 0x6000 && b->pcie_modem.phy_reset == 0x1f01c && b->pcie_modem.aux_rcg == 0x6038 &&
	    b->pcie_modem.refclk_branch == 0x8c00c && b->pcie_modem.vote_register == 0x52010 && b->pcie_modem.msi_spi + 32 == 864, "the port");
	CHECK(b->modem.pon == 0x808 && b->modem.status_out == 56 && b->modem.error_out == 57 && b->modem.status_in == 3 && b->modem.error_in == 1 &&
	    b->modem.perst == 85 && b->modem.clkreq == 86 && b->modem.wake == 87 && b->modem.window == 0x20000000, "its pins");
	CHECK(b->smmu.modem_stream[0] == 0x1d01 && b->smmu.modem_stream[1] == 0 && b->pcie.parf != b->pcie_modem.parf, "its stream");
}

static const struct {
	const char *name;
	void (*run)(void);
} scenarios[] = {
	{ "nothing_asked", nothing_asked }, { "look", look }, { "look_finds_it_not_ours", look_finds_it_not_ours },
	{ "look_finds_another_block", look_finds_another_block }, { "reset_alone", reset_alone }, { "link_alone", link_alone },
	{ "first_program_alone", first_program_alone }, { "all_programs", all_programs },
	{ "breaks_supplies", breaks_supplies }, { "breaks_domain", breaks_domain }, { "breaks_clock", breaks_clock }, { "breaks_phy", breaks_phy },
	{ "breaks_link", breaks_link }, { "breaks_name", breaks_name }, { "breaks_stream", breaks_stream },
	{ "breaks_capability", breaks_capability }, { "breaks_program", breaks_program }, { "breaks_ready", breaks_ready }, { "breaks_m0", breaks_m0 },
	{ "breaks_commands", breaks_commands }, { "breaks_silent", breaks_silent }, { "breaks_mission", breaks_mission },
	{ "breaks_taking", breaks_taking }, { "loader_past_the_end", loader_past_the_end }, { "loader_wraps", loader_wraps },
	{ "loader_unknown", loader_unknown }, { "loader_crashed", loader_crashed }, { "loader_junk", loader_junk },
	{ "files_missing", files_missing }, { "first_program_no_program", first_program_no_program },
	{ "files_read", files_read }, { "files_written", files_written }, { "malformed", malformed }, { "file_system", file_system },
	{ "probe_default", probe_default },
	{ "probe_bad_switch", probe_bad_switch },
	{ "dms_same_poll", dms_same_poll },
	{ "qm_both", qm_both },
	{ "qm_bad_mode", qm_bad_mode },
	{ "qm_bad_revision", qm_bad_revision },
	{ "qm_silent", qm_silent },
	{ "qm_changed_card", qm_changed_card },
	{ "qm_withdrawal", qm_withdrawal },
	{ "qm_disabled", qm_disabled },
	{ "qm_not_requested", qm_not_requested },
	{ "qm_initial_card", qm_initial_card },
	{ "qm_isolation", qm_isolation },
	{ "match_empty", match_empty },
	{ "match_missing_dt", match_missing_dt },
	{ "match_missing_cc", match_missing_cc },
	{ "match_missing_inventory", match_missing_inventory },
	{ "match_disabled", match_disabled },
	{ "match_card", match_card },
	{ "match_error", match_error },
	{ "match_denied", match_denied },
	{ "probe_absent", probe_absent },
	{ "probe_serial", probe_serial }, { "probe_parallel", probe_parallel }, { "probe_serial_rejected", probe_serial_rejected },
	{ "probe_one", probe_one },
	{ "probe_wrong_mode", probe_wrong_mode },
	{ "probe_error", probe_error },
	{ "probe_bad_result", probe_bad_result },
	{ "probe_silent", probe_silent },
	{ "probe_lost", probe_lost },
	{ "probe_wire", probe_wire },
	{ "receiver", receiver }, { "low_power_refused", low_power_refused }, { "modem_restarts", modem_restarts },
	{ "place_outside_a_ring", place_outside_a_ring }, { "transfer_never_given", transfer_never_given },
	{ "length_past_a_buffer", length_past_a_buffer }, { "rings_go_round", rings_go_round },
	{ "ends_while_not_ready", ends_while_not_ready }, { "ends_while_silent", ends_while_silent }, { "a_panic_anywhere", a_panic_anywhere },
	{ "sahara_words", sahara_words }, { "the_k40", the_k40 },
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
			fprintf(stderr, "%-26s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}