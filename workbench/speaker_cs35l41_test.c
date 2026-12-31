/*
 * The speaker amplifiers' driver on a board with two Cirrus CS35L41 (drivers/board/speaker.c with speaker_cs35l41.h), run
 * as a host program against the model of the SoC's pins with both chips on them: I2C devices with registers of four bytes
 * at addresses of four, a reset pin that clears them, a DSP that runs once a firmware is in its memory and its core is
 * started. The firmware, tuning and calibration files are made up here. What is tested: the looks (speaker_probe=1 to 3) and
 * what they leave; the set-up, in which order and with which values; that no output ever has its power without its
 * protection running; the volume's steps; that every way anything can go wrong ends with both in reset; a set-up given
 * up, a panic in the middle of one, and the reset pin as it was found at the end.
 *
 *   speaker_cs35l41_test SCENARIO     one scenario a process: the driver keeps its state in statics
 */
#include <unistd.h>

#include "fakekernel.h"
#include "tlmm_model.h"

extern char log_text[];

/* ---- the two chips ------------------------------------------------------------------------------------------------- */

#define SDA             80u             /* phone-i2c's speaker { }: nothing of the K40's */
#define SCL             81u
#define RESET           84u
#define AS_FOUND        (1u << 2 | 3u)          /* the bus's pins: the serial engine's function, pulled up */
#define RESET_AS_FOUND  0x5u                    /* the reset pin: some function, pulled down */

#define XM              0x02800000u
#define CORE            0x02bc1000u
#define CSPL            (XM + 4 * 100)          /* where the made-up firmware has its protection's words */
#define COUNTER         (XM + 4 * 20 + 4)       /* ... and its own count */

struct chip {
	struct { uint32_t reg, value; } word[1 << 14];  /* its registers and its DSP's memory, by a hash of the address */
	unsigned resets, writes, volumes;
	uint32_t loudest;               /* the largest volume code heard: with the power on and the mute off */
	unsigned unprotected;           /* writes after which its output had power and its protection did not run */
	unsigned early;                 /* ... after which it had power and no mute, its protection not yet having said that it runs */
	bool said;                      /* (it has, since the power came on) */
	uint32_t commands[8];
	unsigned command_count;
	uint32_t order[4096];           /* the registers written, in order */
};
static struct chip chips[2];

static struct {
	bool active, reading, first, sda_low, was_sda, was_scl, acked;
	unsigned bit, address_bytes, data_bytes;
	uint8_t shift, out;
	uint32_t reg, word;
	struct chip *chip;
	unsigned starts, stops, driven_high;
} bus;

/* what goes wrong, as a scenario says */
static bool absent[2], bus_stuck, no_protection;
static uint32_t firmware_version = 0xd00;
static uint32_t deaf_register;          /* a register that keeps what it has */
static uint32_t wrong_at, wrong_times;  /* a register whose next so many writes arrive with a bit turned */
static uint32_t ones_at, ones_times;    /* a register whose next so many reads are all ones */
static unsigned silent_transfers;       /* the next so many transfers are not acknowledged */
static unsigned hook_at, memory_writes; /* at the so-many-eth word of DSP memory written ... */
static void (*hook)(void);              /* ... this */

static uint32_t *
word(struct chip *c, uint32_t reg)
{
	uint32_t i = (reg >> 2) * 2654435761u >> 18;

	while (c->word[i].reg != reg + 1 && c->word[i].reg != 0) {
		i = (i + 1) & ((1 << 14) - 1);
	}
	c->word[i].reg = reg + 1;
	return &c->word[i].value;
}

/* a power-on's: everything clear, the chip's identity and fuses */
static void
power_on(struct chip *c)
{
	memset(c->word, 0, sizeof(c->word));
	*word(c, 0x0) = 0x35a40;
	*word(c, 0x4) = 0xb2;
	*word(c, 0x10) = 1;
	for (uint32_t i = 0; i < 32; i++) {
		*word(c, 0x400 + 4 * i) = (i + 1) * 0x9e3779b9u;
	}
	*word(c, 0x2024) = 0;                   /* (not muted: the driver has to) */
	*word(c, 0x6000) = 0;                   /* (at 0 dB) */
	*word(c, 0x10010) = 0x00000040;         /* (a fault latched as its supplies came up: the driver clears it) */
	*word(c, 0x1001c) = 2;
	*word(c, 0x025e0010) = 4096;
	*word(c, 0x025e0018) = 2048;
	*word(c, 0x025e0038) = 1024;
	*word(c, 0x025e003c) = 1024;
}

static bool
in_reset(void)
{
	return !(model.cfg[RESET] & 1u << 9) || !(model.io[RESET] & 2);        /* (the board pulls it down) */
}

static bool
runs(struct chip *c)
{
	return (*word(c, CORE) & 1) && *word(c, XM + 12) == 0x400a4 && !no_protection;
}

/* the DSP's memory, not its registers */
static bool
dsp_memory(uint32_t reg)
{
	return (reg >= 0x02000000 && reg < 0x025e0000) || (reg >= XM && reg < 0x02b80000) || reg >= 0x02c00000;
}

static uint32_t
chip_read(struct chip *c, uint32_t reg)
{
	if (reg == ones_at && ones_times != 0) {
		ones_times--;
		return 0xffffffffu;
	}
	if (reg == COUNTER && runs(c)) {
		++*word(c, reg);
	}
	return *word(c, reg);
}

static void
chip_write(struct chip *c, uint32_t reg, uint32_t value)
{
	c->order[c->writes++ & 4095] = reg;
	if (dsp_memory(reg) && ++memory_writes == hook_at) {
		hook();
	}
	if (reg == deaf_register && deaf_register != 0) {
		return;
	}
	if (reg == wrong_at && wrong_times != 0) {
		wrong_times--;
		value ^= 0x100;
	}
	if (reg == 0x10010 || reg == 0x10014 || reg == 0x10814) {
		*word(c, reg) &= ~value;                /* (latched: a one clears it) */
		return;
	}
	*word(c, reg) = value;
	if (reg == CORE && runs(c)) {
		*word(c, 0x2018) = 0x3321;
	}
	if (reg == 0x13020) {
		if (c->command_count < 8) {
			c->commands[c->command_count++] = value;
		}
		/* (the K40's version answers only once the output has its power) */
		if (runs(c) && ((*word(c, 0x2014) & 1) || firmware_version == 0x300)) {
			*word(c, 0x10014) |= 1u << 21;
			*word(c, 0x13004) = value == 1 ? 1 : 0;
			c->said = value == 2;
		}
	}
	c->volumes += reg == 0x6000;
	c->unprotected += (*word(c, 0x2014) & 1) && !runs(c);
	c->said = c->said && (*word(c, 0x2014) & 1);
	c->early += (*word(c, 0x2014) & 1) && !(*word(c, 0x2024) & 0x10) && !c->said;
	if ((*word(c, 0x2014) & 1) && !(*word(c, 0x2024) & 0x10)) {
		const uint32_t code = *word(c, 0x6000) >> 3 & 0x7ff, loud = code & 0x400 ? code - 0x400 : code + 0x400;

		c->loudest = loud > c->loudest ? loud : c->loudest;
	}
}

static bool
soc_low(unsigned pin)
{
	return (model.cfg[pin] & 1u << 9) && !(model.io[pin] & 2);
}

static void
lines(void)
{
	model.input[SDA] = !(soc_low(SDA) || bus.sda_low || bus_stuck);
	model.input[SCL] = !soc_low(SCL);
}

/* a byte the SoC has sent: true to acknowledge it */
static bool
byte_in(uint8_t byte)
{
	if (bus.first) {
		const uint8_t address = byte >> 1;
		const unsigned which = address == 0x42 ? 0 : 1;

		bus.first = false;
		if ((address != 0x42 && address != 0x43) || absent[which] || in_reset()) {
			return false;
		}
		if (silent_transfers != 0) {
			silent_transfers--;
			return false;
		}
		bus.chip = &chips[which];
		bus.reading = byte & 1;
		bus.address_bytes = bus.reading ? 4 : 0;
		bus.data_bytes = 0;
		if (!bus.reading) {
			bus.reg = 0;
		}
		return true;
	}
	if (bus.address_bytes < 4) {
		bus.reg = bus.reg << 8 | byte;
		bus.address_bytes++;
		return true;
	}
	bus.word = bus.word << 8 | byte;
	if (++bus.data_bytes % 4 == 0) {
		chip_write(bus.chip, bus.reg, bus.word);
		bus.reg += 4;
	}
	return true;
}

static uint8_t
byte_out(void)
{
	if (bus.data_bytes % 4 == 0) {
		bus.word = chip_read(bus.chip, bus.reg);
		bus.reg += 4;
	}
	return (uint8_t)(bus.word >> (24 - 8 * (bus.data_bytes++ % 4)));
}

static void
changed(void)
{
	static bool was_reset = true;
	bool sda, scl, master_low_acks;

	if (in_reset() && !was_reset) {
		for (unsigned i = 0; i < 2; i++) {
			chips[i].resets++;
			power_on(&chips[i]);
		}
		bus.active = bus.sda_low = false;
	}
	was_reset = in_reset();
	for (unsigned pin = SDA; pin <= SCL; pin++) {
		bus.driven_high += (model.cfg[pin] & 1u << 9) && (model.io[pin] & 2);
	}
	lines();
	sda = model.input[SDA];
	scl = model.input[SCL];
	if (scl && bus.was_scl && bus.was_sda && !sda) {
		bus.starts++;
		bus.active = bus.first = true;
		bus.reading = bus.sda_low = false;
		bus.bit = 0;
	} else if (scl && bus.was_scl && !bus.was_sda && sda) {
		bus.stops++;
		bus.active = bus.sda_low = false;
	} else if (scl && !bus.was_scl && bus.active) {
		if (bus.bit < 8 && !(bus.reading && !bus.first)) {
			bus.shift = (uint8_t)(bus.shift << 1 | sda);
		} else if (bus.bit == 8) {
			master_low_acks = !sda;
			bus.acked = master_low_acks;
		}
		bus.bit++;
	} else if (!scl && bus.was_scl && bus.active) {
		static bool sending;            /* (the byte on its way is the chip's) */

		if (bus.bit == 0) {
			sending = false;        /* (the START's own fall of the clock) */
		} else if (bus.bit == 8) {
			if (sending) {
				bus.sda_low = false;                    /* the SoC's turn to acknowledge */
			} else {
				bus.sda_low = bus.active = byte_in(bus.shift);
			}
		} else if (bus.bit == 9) {
			bus.bit = 0;
			bus.sda_low = false;
			if (bus.reading && (!sending || bus.acked)) {
				sending = true;
				bus.out = byte_out();
				bus.sda_low = !(bus.out & 0x80);
			} else if (sending) {
				bus.active = sending = false;           /* (its last byte was said to be the last) */
			}
		} else if (sending) {
			bus.sda_low = !(bus.out & 0x80 >> bus.bit);
		}
	}
	lines();
	bus.was_sda = model.input[SDA];
	bus.was_scl = model.input[SCL];
}

uint32_t hakios_test_rd(vm_offset_t address) { return tlmm_model_rd(address); }
void hakios_test_wr(vm_offset_t address, uint32_t value) { tlmm_model_wr(address, value); }
vm_offset_t ml_io_map(vm_offset_t phys, vm_size_t size __unused) { return phys; }
vm_offset_t ml_io_map_wcomb(vm_offset_t phys, vm_size_t size __unused) { return phys; }

/* ---- the phone's files, made up --------------------------------------------------------------------------------------- */

static uint8_t firmware[2048], tuning[2][512], calibration[2][4];
static uint32_t firmware_size, tuning_size[2];
static bool file_missing[6];            /* the firmware, the two tunings, the two calibrations, where the fuses go */

static void
le32_at(uint8_t *at, uint32_t value)
{
	for (unsigned i = 0; i < 4; i++) {
		at[i] = (uint8_t)(value >> (8 * i));
	}
}

static void
be32_at(uint8_t *at, uint32_t value)
{
	for (unsigned i = 0; i < 4; i++) {
		at[i] = (uint8_t)(value >> (24 - 8 * i));
	}
}

static uint8_t *
firmware_record(uint32_t type, uint32_t words, uint32_t bytes)
{
	uint8_t *data = firmware + firmware_size + 8;

	le32_at(firmware + firmware_size, type << 24 | words);
	le32_at(firmware + firmware_size + 4, bytes);
	for (uint32_t i = 0; i < bytes; i++) {
		data[i] = (uint8_t)(i * 7 + type);
	}
	firmware_size += 8 + bytes;
	return data;
}

static void
files(void)
{
	uint8_t *xm;

	memset(firmware, 0, sizeof(firmware));
	memcpy(firmware, "WMFW", 4);
	le32_at(firmware + 4, 40);
	firmware[10] = 4;
	firmware[11] = 3;
	firmware_size = 40;
	firmware_record(0xfe, 0, 9);
	firmware_record(0x10, 0, 200);          /* the program */
	xm = firmware_record(0x05, 0, 64);      /* what it says of itself: its number, version, and one algorithm */
	be32_at(xm + 4, 0x30000);
	be32_at(xm + 12, 0x400a4);
	be32_at(xm + 16, firmware_version);
	be32_at(xm + 20, 20);
	be32_at(xm + 28, 0);
	be32_at(xm + 36, 1);
	be32_at(xm + 40, 0xcd);
	be32_at(xm + 48, 100);
	be32_at(xm + 56, 10);
	firmware_record(0x12, 0, 120);
	/* its protection's words, clear */
	memset(firmware_record(0x05, 100, 64), 0, 64);
	for (unsigned i = 0; i < 2; i++) {
		memset(tuning[i], 0, sizeof(tuning[i]));
		memcpy(tuning[i], "WMDR", 4);
		le32_at(tuning[i] + 4, 16);
		tuning[i][11] = 1;
		tuning[i][16] = 64;             /* at byte 64 of the algorithm's XM ... */
		tuning[i][18] = 0x05;
		le32_at(tuning[i] + 20, 0xcd);
		le32_at(tuning[i] + 32, 8);     /* ... eight bytes, each speaker's own */
		be32_at(tuning[i] + 36, 0x1000 + i);
		be32_at(tuning[i] + 40, 0x2000 + i);
		tuning_size[i] = 44;
	}
	le32_at(calibration[0], 7100);
	le32_at(calibration[1], 9200);
}

/* trims.bin as darwin/tools/cs35l41_trims.py makes it */
#include "board/cs35l41_otp.h"
static uint8_t trims_file[12 + 8 * 512];

static uint32_t
trims_size(void)
{
	const unsigned first = sizeof(cs35l41_trims_1) / sizeof(cs35l41_trims_1[0]), second = sizeof(cs35l41_trims_2) / sizeof(cs35l41_trims_2[0]);

	memcpy(trims_file, "CS41TRM1", 8);
	le32_at(trims_file + 8, first | second << 16);
	for (unsigned i = 0; i < first + second; i++) {
		const struct cs35l41_trim *t = i < first ? &cs35l41_trims_1[i] : &cs35l41_trims_2[i - first];

		le32_at(trims_file + 12 + 8 * i, t->reg);
		le32_at(trims_file + 16 + 8 * i, t->shift | (uint32_t)t->size << 8);
	}
	return 12 + 8 * (first + second);
}

const uint8_t *
hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk __unused)
{
	static const char *const names[] = { "cs35l41-dsp1-spk-prot-revb2.wmfw", "cs35l41-dsp1-spk-prot-RCV-revb2.bin",
		                             "cs35l41-dsp1-spk-prot-revb2.bin", "cs35l41_cal_right.bin", "cs35l41_cal.bin", "trims.bin" };
	const uint8_t *const data[] = { firmware, tuning[0], tuning[1], calibration[0], calibration[1], trims_file };
	const uint32_t sizes[] = { firmware_size, tuning_size[0], tuning_size[1], 4, 4, trims_size() };

	for (unsigned i = 0; i < 6; i++) {
		if (strcmp(dir, "fw/cs35l41") == 0 && strcmp(name, names[i]) == 0 && !file_missing[i]) {
			*size = sizes[i];
			return data[i];
		}
	}
	return NULL;
}

/* ---- the driver, its microseconds left out: the model goes by the lines, not by time ------------------------------------ */

#pragma GCC diagnostic ignored "-Wformat"
#define KERNEL 1
#define HAKIOS_MMIO_TEST 1
#include "board/time.h"
static unsigned long long spun;
#define spin_us(us) ((void)(spun += (us)))
#define get speaker_get
#define put speaker_put
#include "board/board.c"
void hakios_speaker_init(void);
#include "board/speaker.c"
#undef get
#undef put

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)
#define WAIT_FOR(cond, ms) do { for (int waited = 0; !(cond) && waited < (ms); waited += 5) usleep(5000); } while (0)

/* a phone with both chips held in reset by the board, the bus at rest */
static void
phone(void)
{
	board = "phone-i2c";
	fake_delay_divisor = 100;
	tlmm_model_at(hakios_board()->pins.tlmm);
	model.after_write = changed;
	model.cfg[SDA] = model.cfg[SCL] = AS_FOUND;
	model.cfg[RESET] = RESET_AS_FOUND;
	power_on(&chips[0]);
	power_on(&chips[1]);
	lines();
	bus.was_sda = bus.was_scl = true;
	files();
}

/* what no run ever does: a line of the bus driven high, another pin touched, an output with power and no protection */
static void
never(void)
{
	CHECK(bus.driven_high == 0, "a line of the bus was driven high %u times", bus.driven_high);
	CHECK(model.elsewhere == 0, "%u accesses outside the pins' registers", model.elsewhere);
	CHECK(model.cfg[SDA] == AS_FOUND && model.cfg[SCL] == AS_FOUND, "the bus's pins are not as they were found");
	for (unsigned i = 0; i < PINS; i++) {
		if (i != SDA && i != SCL && i != RESET && (model.cfg[i] != 0 || model.io[i] != 0)) {
			CHECK(false, "pin %u was touched", i);
		}
	}
	for (unsigned i = 0; i < 2; i++) {
		CHECK(chips[i].unprotected == 0, "chip %u: its output had power without its protection, %u times", i, chips[i].unprotected);
		CHECK(chips[i].early == 0, "chip %u: its mute was off before its protection had said that it runs, %u times", i, chips[i].early);
		/* (loudness as 0x400 for 0 dB: at most an eighth of a dB under it) */
		CHECK(chips[i].loudest < 0x400, "chip %u: as loud as %#x", i, chips[i].loudest);
	}
}

static bool
reset_as_found(void)
{
	return model.cfg[RESET] == RESET_AS_FOUND && !(model.io[RESET] & 2);
}

static bool
held(void)
{
	return (model.cfg[RESET] & 1u << 9) && !(model.io[RESET] & 2);
}

static bool
output_off(unsigned i)
{
	return !(*word(&chips[i], 0x2014) & 1);
}

static void
look(const char *args)
{
	boot_args = args;
	hakios_speaker_init();
	WAIT_FOR(logged("speaker: done"), 60000);
	CHECK(logged("speaker: done"), "the look ended: %s", log_text);
}

static void
set_up(void)
{
	phone();
	CHECK(hakios_speaker_prepare(NULL, 0), "set up: %s", log_text);
}

static void
playing(void)
{
	set_up();
	CHECK(hakios_speaker_start(), "started: %s", log_text);
}

/* where a register was first written, counted from the set-up's beginning; -1: never */
static int
first_write(const struct chip *c, uint32_t reg)
{
	for (unsigned n = 0; n < c->writes && n < 4096; n++) {
		if (c->order[n] == reg) {
			return (int)n;
		}
	}
	return -1;
}

/* ---- scenarios ---------------------------------------------------------------------------------------------------------- */

static void
off_by_default(void)
{
	phone();
	boot_args = "";
	hakios_speaker_init();
	boot_args = "speaker_probe=0";
	hakios_speaker_init();
	usleep(20000);
	hakios_speaker_quiesce();
	hakios_speaker_stop();
	hakios_speaker_abort();                 /* (the end of a run with sound=1 or 2, which leave the amplifiers alone) */
	hakios_speaker_shutdown();
	CHECK(model.writes == 0 && model.reads == 0 && !logged("speaker:"), "nothing read, written or said: %s", log_text);
	CHECK(!hakios_speaker_healthy() && !hakios_speaker_start() && !hakios_speaker_volume(100, 1) && !hakios_speaker_calibrated() &&
	    model.writes == 0, "nor is anything started that was not set up");
}

static void
the_pins_looked_at(void)
{
	phone();
	look("speaker_probe=1");
	CHECK(model.writes == 0 && bus.starts == 0, "nothing written, the bus not used: %u", model.writes);
	CHECK(logged("gpio80 (I2C data): function 1") && logged("gpio81 (I2C clock)") && logged("gpio84 (the reset the two share)") &&
	    logged("gpio82 (the top amplifier's interrupt)") && logged("gpio83 (the bottom amplifier's interrupt)") &&
	    logged("gpio90 (the sound's bit clock)") && logged("gpio91 (the sound's word select)") && logged("gpio92 (the sound's data out)"),
	    "this board's pins: %s", log_text);
	never();
}

static void
who_is_there(void)
{
	phone();
	look("speaker_probe=2");
	CHECK(logged("the amplifier 0x42 (top, slot 0): chip ID 0x35a40, revision 0xb2, a CS35L41") &&
	    logged("the amplifier 0x43 (bottom, slot 1): chip ID 0x35a40, revision 0xb2, a CS35L41"), "both: %s", log_text);
	CHECK(logged("0x42 asked 1000 times") && logged(": 0 wrong answers, 0 times none"), "and each time: %s", log_text);
	CHECK(chips[0].writes == 0 && chips[1].writes == 0, "no register was written");
	CHECK(reset_as_found(), "the reset as it was found: %#x", model.cfg[RESET]);
	never();
}

static void
one_is_missing(void)
{
	phone();
	absent[1] = true;
	look("speaker_probe=3");
	CHECK(logged("nobody at I2C address 0x43 (bottom, slot 1)") && !logged("pieces of the protection's firmware"), "said, and nothing written: %s", log_text);
	CHECK(chips[0].writes == 0 && reset_as_found(), "the first's registers left alone");
	never();
}

/* speaker_probe=3: the firmware in, read back, and gone again: no core is started */
static void
firmware_in_and_out(void)
{
	phone();
	look("speaker_probe=3");
	CHECK(logged("the amplifier 0x42: firmware 0x400a4 version 0xd00 and 1 pieces of tuning are in its DSP") &&
	    logged("the amplifier 0x43: firmware 0x400a4 version 0xd00 and 1 pieces of tuning are in its DSP"), "both: %s", log_text);
	for (unsigned i = 0; i < 2; i++) {
		CHECK(!logged("core is started") && first_write(&chips[i], 0x2014) == -1, "chip %u: no core started, no power touched", i);
		/* (in reset when the look began; let go, and reset once more after it) */
		CHECK(chips[i].resets == 1 && *word(&chips[i], XM + 12) == 0, "chip %u: reset after it: %u resets", i, chips[i].resets);
	}
	CHECK(reset_as_found(), "the reset as it was found");
	never();
}

static void
no_look_beside_the_sound(void)
{
	phone();
	boot_args = "speaker_probe=3 sound=4 adsp=1";
	hakios_speaker_init();
	usleep(20000);
	CHECK(logged("speaker_probe=3 is not looked at in a run with sound=4") && model.writes == 0, "said, nothing done: %s", log_text);
}

static void
prepared(void)
{
	set_up();
	CHECK(logged("BOTH AMPLIFIERS ARE SET UP, their protection running, the outputs off"), "said: %s", log_text);
	for (unsigned i = 0; i < 2; i++) {
		struct chip *c = &chips[i];

		CHECK(c->resets == 0, "chip %u: (it was in reset already; let go once)", i);
		CHECK(first_write(c, 0x2014) == -1 && output_off(i), "chip %u: its output's power was not touched", i);
		CHECK(*word(c, 0x6000) == 0x2004 && first_write(c, 0x6000) < first_write(c, 0x4c40), "chip %u: muted before it has an input", i);
		CHECK((*word(c, 0x3810) & 0xffff) == 0x2424 && (*word(c, 0x3814) & 0xff03) == 0x7500 && (*word(c, 0x3808) & 0x7f) == 0x40 &&
		    *word(c, 0x6404) == 0x0200530e, "chip %u: the board's limits", i);
		CHECK((*word(c, 0x4820) & 0x3f3f) == (i == 0 ? 0x0100 : 0x0001), "chip %u: its own slot first: %#x", i, *word(c, 0x4820));
		CHECK((*word(c, 0x4808) & 0xff000755) == 0x10000200 && (*word(c, 0x4840) & 0x3f) == 16 && (*word(c, 0x2c0c) & 0x1f) == 3,
		    "chip %u: I2S of 16 bits at 48 kHz", i);
		CHECK(first_write(c, 0x3810) >= 0 && first_write(c, 0x3810) < first_write(c, XM), "chip %u: its limits before its firmware", i);
		CHECK(*word(c, CORE) == 1 && runs(c), "chip %u: its core runs", i);
		CHECK(*word(c, CSPL + 64) == 0x1000 + i && *word(c, CSPL + 68) == 0x2000 + i, "chip %u: its own speaker's tuning: %#x", i,
		    *word(c, CSPL + 64));
		CHECK(*word(c, CSPL + 28) == (i == 0 ? 7100 : 9200) && *word(c, CSPL + 36) == 1 && *word(c, CSPL + 40) == (i == 0 ? 7101 : 9201),
		    "chip %u: its own speaker's calibration, valid, with its check: %u", i, *word(c, CSPL + 28));
		CHECK(*word(c, 0x02b80000 + 0x43000) == 0xf && *word(c, 0x02b80000 + 0x43004) == 0x3, "chip %u: its memory's banks", i);
		CHECK(c->command_count == 0, "chip %u: no command while its output is off: %u", i, c->command_count);
	}
	/* a field of the first trims: the first four bits from bit 80 on */
	CHECK((*word(&chips[0], 0x2030) & 0xf) == ((3u * 0x9e3779b9u) >> 16 & 0xf), "the trims out of the fuses: %#x", *word(&chips[0], 0x2030));
	CHECK(hakios_speaker_calibrated() && hakios_speaker_healthy(), "calibrated, and well");
	CHECK(!logged("7100") && !logged("9200"), "the calibration's numbers are not said");
	hakios_speaker_shutdown();
	CHECK(reset_as_found() && !hakios_speaker_calibrated() && !hakios_speaker_healthy(), "the reset as it was found in the end");
	never();
}

/* the Mi 10's version of the firmware answers before the output has its power, and is asked then */
static void
the_other_version_is_asked(void)
{
	firmware_version = 0x300;
	set_up();
	CHECK(chips[0].command_count == 2 && chips[0].commands[0] == 1 && chips[0].commands[1] == 2 && output_off(0), "paused, resumed, off: %u",
	    chips[0].command_count);
	never();
}

/* a speaker's calibration missing, or not one: set up with the default, and said not to be calibrated */
static void
without_a_calibration(void)
{
	const char *which = getenv("SPEAKER_CASE");

	phone();
	if (which[0] == '0') {
		file_missing[3] = true;
	} else if (which[0] == '1') {
		le32_at(calibration[1], 100);
	} else {
		file_missing[3] = file_missing[4] = true;
	}
	CHECK(hakios_speaker_prepare(NULL, 0) && logged("NO CALIBRATION OF ITS SPEAKER'S"), "set up all the same: %s", log_text);
	CHECK(!hakios_speaker_calibrated(), "and said not to be calibrated");
	CHECK(*word(&chips[which[0] == '1'], CSPL + 28) == 8392 && *word(&chips[which[0] == '1'], CSPL + 40) == 8393, "the default: %u",
	    *word(&chips[which[0] == '1'], CSPL + 28));
	never();
}

static void
started(void)
{
	playing();
	CHECK(logged("BOTH AMPLIFIERS ARE ON, their protection running, at -40 dB"), "said: %s", log_text);
	for (unsigned i = 0; i < 2; i++) {
		struct chip *c = &chips[i];

		CHECK(!output_off(i) && !(*word(c, 0x2024) & 0x10), "chip %u: on, the mute off", i);
		CHECK((*word(c, 0x6000) & 0x3fff) == (0x6c0 << 3 | 4), "chip %u: at -40 dB: %#x", i, *word(c, 0x6000));
		CHECK(c->loudest == 0x2c0, "chip %u: and never louder: %#x", i, c->loudest);
		CHECK(c->command_count == 1 && c->commands[0] == 2 && *word(c, 0x13004) == 0, "chip %u: its protection said that it runs", i);
		CHECK(*word(c, 0x4c00) == 0x32, "chip %u: what it plays is its protection's: %#x", i, *word(c, 0x4c00));
		CHECK(*word(c, 0x10010) == 0, "chip %u: what it had latched before is cleared", i);
	}
	CHECK(hakios_speaker_healthy() && hakios_speaker_start(), "well, and started already");
	never();
}

static void
the_volume_and_a_stop(void)
{
	unsigned before, resets;

	playing();
	before = chips[0].volumes;
	CHECK(hakios_speaker_volume(96, 1), "to -12 dB: %s", log_text);
	CHECK((*word(&chips[0], 0x6000) & 0x3fff) == (0x7a0 << 3 | 4) && *word(&chips[0], 0x6000) == *word(&chips[1], 0x6000), "there: %#x",
	    *word(&chips[0], 0x6000));
	CHECK(chips[0].volumes - before == 5, "in five steps of 6 dB at most: %u", chips[0].volumes - before);
	CHECK(hakios_speaker_volume(0, 10) && (*word(&chips[1], 0x6000) & 0x3fff) == 0x3ffc, "the loudest there is: an eighth of a dB under 0: %#x",
	    *word(&chips[1], 0x6000));
	CHECK(hakios_speaker_volume(0xfffffff0u, 0) && (*word(&chips[1], 0x6000) & 0x3fff) == (0x4d0 << 3 | 4), "and the quietest: %#x",
	    *word(&chips[1], 0x6000));
	CHECK(hakios_speaker_volume(100, 0), "and back");
	resets = chips[0].resets;
	hakios_speaker_stop();
	CHECK(logged("BOTH OUTPUTS ARE OFF"), "said: %s", log_text);
	CHECK(output_off(0) && output_off(1) && (*word(&chips[0], 0x2024) & 0x10) && *word(&chips[0], 0x6000) == 0x2004, "off, muted");
	CHECK(runs(&chips[0]) && chips[0].resets == resets && *word(&chips[0], 0x13004) == 1, "the protection still there, paused");
	CHECK(hakios_speaker_healthy() && !hakios_speaker_volume(96, 0), "well, and no volume for what is off");
	memory_writes = 0;
	CHECK(hakios_speaker_start() && memory_writes < 4, "started again without the firmware: %u words", memory_writes);
	CHECK((*word(&chips[0], 0x6000) & 0x3fff) == (0x6c0 << 3 | 4) && hakios_speaker_volume(320, 0), "at -40 dB again");
	hakios_speaker_shutdown();
	CHECK(output_off(0) && output_off(1) && reset_as_found(), "and at the end off, the reset as found");
	CHECK(logged("both amplifiers reset, and gpio84 as it was found"), "said: %s", log_text);
	never();
}

/* an output whose power does not go off when it is told to: the reset does it */
static void
an_output_that_stays_on(void)
{
	playing();
	deaf_register = 0x2014;
	hakios_speaker_stop();
	CHECK(logged("an output's power did not read back as off: BOTH AMPLIFIERS ARE HELD IN RESET") && held(), "said and done: %s", log_text);
	CHECK(output_off(0) && output_off(1), "both off");
	CHECK(!hakios_speaker_healthy() && !hakios_speaker_start(), "and not well, nor started again as they are");
	never();
}

/* what says that something is wrong while they play: each ends in reset at the next look */
static void
a_fault_while_playing(void)
{
	const int which = atoi(getenv("SPEAKER_CASE"));

	playing();
	switch (which) {
	case 0: *word(&chips[1], 0x10010) = 0x80000000; break;          /* its output is shorted */
	case 1: *word(&chips[0], 0x10010) = 0x00020000; break;          /* too hot */
	case 2: *word(&chips[1], CSPL + 12) = 5; break;                 /* its protection says an error */
	case 3: absent[0] = true; break;                                /* it answers no more */
	case 4: ones_at = 0x10010; ones_times = 1000; break;            /* all ones, and all ones again */
	case 5: bus_stuck = true; lines(); break;                       /* the data line is held */
	default: ones_at = CSPL + 12; ones_times = 1000; break;
	}
	CHECK(!hakios_speaker_healthy(), "case %d: seen: %s", which, log_text);
	CHECK(logged("BOTH AMPLIFIERS ARE HELD IN RESET") && held() && output_off(0) && output_off(1), "case %d: both off by the reset: %s", which, log_text);
	CHECK(!hakios_speaker_healthy() && !hakios_speaker_start() && !hakios_speaker_volume(96, 0) && held(), "case %d: and stay so", which);
	/* set up again from the beginning, they play again */
	absent[0] = bus_stuck = false;
	ones_times = 0;
	lines();
	CHECK(hakios_speaker_prepare(NULL, 0) && hakios_speaker_start() && hakios_speaker_healthy(), "case %d: set up again: %s", which, log_text);
	hakios_speaker_shutdown();
	CHECK(reset_as_found(), "case %d: the reset as it was before the first", which);
	never();
}

/* a transfer that goes wrong once is no fault of the chip's */
static void
one_bad_look(void)
{
	playing();
	silent_transfers = 2;
	CHECK(hakios_speaker_healthy(), "two transfers not acknowledged: asked again: %s", log_text);
	ones_at = 0x10010;
	ones_times = 1;
	CHECK(hakios_speaker_healthy() && logged("read as all ones; again: 0"), "all ones once: asked again: %s", log_text);
	ones_at = CSPL + 12;
	ones_times = 2;
	CHECK(hakios_speaker_healthy(), "of the protection's word too");
	CHECK(!held(), "and they play on");
	never();
}

/* a register read differently the second time is not written back */
static void
a_read_that_went_wrong_writes_nothing(void)
{
	playing();
	ones_at = 0x6000;
	ones_times = 1;
	CHECK(!hakios_speaker_volume(96, 0) && logged("nothing written"), "refused: %s", log_text);
	CHECK(held(), "and into reset: a volume that is not known is not left");
	never();
}

/* a start that fails half way: in reset, whatever was on already */
static void
a_start_that_fails(void)
{
	const int which = atoi(getenv("SPEAKER_CASE"));

	set_up();
	switch (which) {
	case 0: absent[1] = true; break;                /* the second does not answer, the first has its power already */
	case 1: *word(&chips[1], CORE) = 0; break;      /* the second's protection has stopped: no answer to "run" */
	default: deaf_register = 0x2014; break;         /* no power comes */
	}
	CHECK(!hakios_speaker_start() && logged("THE AMPLIFIERS DO NOT START: both are held in reset"), "case %d: said: %s", which, log_text);
	CHECK(held() && output_off(0) && output_off(1), "case %d: both off", which);
	CHECK(chips[0].loudest == 0 && chips[1].loudest == 0, "case %d: and never heard", which);
	if (which == 1) {
		chips[1].unprotected = 0;       /* (the model took its protection away; the driver's part is that it was never unmuted) */
	}
	never();
}

/* a set-up that does not come to its end: in reset, nothing on */
static void
a_set_up_that_fails(void)
{
	const int which = atoi(getenv("SPEAKER_CASE"));
	static const char *const said[] = {
		"NOT THE CS35L41 EXPECTED", "no cs35l41-dsp1-spk-prot-revb2.wmfw in the small image's fw/cs35l41/", "NOT THE PROTECTION KNOWN",
		"a piece for no memory", "not for this firmware", "DOES NOT READ BACK AS WRITTEN, three times", "ITS PROTECTION DOES NOT RUN",
		"HAS NOT STARTED after its reset", "nobody at I2C address 0x43", "fuses' layout 0x5 is not one known",
		"no trims.bin in the small image's fw/cs35l41/",
	};

	phone();
	switch (which) {
	case 0: *word(&chips[0], 0x4) = 0xb0; break;
	case 1: file_missing[0] = true; break;
	case 2: firmware_version = 0x100; files(); break;
	case 3: firmware_record(0x05, 0x3ff0, 64); break;
	case 4: le32_at(tuning[1] + 20, 0xce); break;
	case 5: wrong_at = XM + 40; wrong_times = 100; break;
	case 6: no_protection = true; break;
	case 7: *word(&chips[0], 0x1001c) = 0; break;
	case 8: absent[1] = true; break;
	case 10: file_missing[5] = true; break;
	default: *word(&chips[0], 0x10) = 5; break;
	}
	CHECK(!hakios_speaker_prepare(NULL, 0) && logged(said[which]), "case %d: said: %s", which, log_text);
	CHECK(logged("THE AMPLIFIERS ARE NOT SET UP: both are held in reset") && held(), "case %d: in reset", which);
	CHECK(first_write(&chips[0], 0x2014) == -1 && first_write(&chips[1], 0x2014) == -1, "case %d: no output had its power", which);
	if (which == 3) {
		CHECK(first_write(&chips[0], 0x03800000) == -1, "nothing of a file that is not whole goes in");
	}
	CHECK(!hakios_speaker_start() && !hakios_speaker_healthy() && !hakios_speaker_calibrated(), "case %d: nothing starts them", which);
	hakios_speaker_shutdown();
	CHECK(reset_as_found(), "case %d: the reset as it was found", which);
	never();
}

/* a piece of memory that does not read back once is written again */
static void
a_piece_written_again(void)
{
	phone();
	wrong_at = XM + 40;
	wrong_times = 1;
	CHECK(hakios_speaker_prepare(NULL, 0) && logged("1 pieces of DSP memory were written again"), "set up: %s", log_text);
	never();
}

/* the sound taken down in the middle of a set-up: it ends there, and no other begins */
static void
given_up_on_the_way(void)
{
	unsigned writes;

	phone();
	hook_at = 30;
	hook = hakios_speaker_abort;
	CHECK(!hakios_speaker_prepare(NULL, 0) && logged("its set-up ends here: the sound is being taken down"), "said: %s", log_text);
	CHECK(memory_writes < 60 && held(), "soon, and in reset: %u words written", memory_writes);
	hakios_speaker_shutdown();
	CHECK(reset_as_found(), "the reset as it was found");
	writes = model.writes;
	CHECK(!hakios_speaker_prepare(NULL, 0) && model.writes == writes, "no other begins");
	never();
}

/* a panic in the middle of a set-up, in the middle of a transfer: in reset at once, the bus's pins given back */
static bool panic_held, panic_pins;

static void
panic(void)
{
	hakios_speaker_quiesce();
	panic_held = held();
	panic_pins = model.cfg[SDA] == AS_FOUND && model.cfg[SCL] == AS_FOUND;
}

static void
a_panic_in_a_set_up(void)
{
	phone();
	hook_at = 30;
	hook = panic;
	CHECK(!hakios_speaker_prepare(NULL, 0), "(what goes on after it in this model fails)");
	CHECK(panic_held && panic_pins, "both in reset, the bus's pins as they were found: %d %d", panic_held, panic_pins);
	CHECK(logged("the kernel is on its way out: both amplifiers are held in reset"), "said: %s", log_text);
}

static void
a_panic_while_playing(void)
{
	playing();
	hakios_speaker_quiesce();
	CHECK(held() && output_off(0) && output_off(1), "in reset: off");
	never();
}

/* sound_test_fault=S: one look fails as a fault would, and what follows is the recovery's */
static void
a_fault_for_a_test(void)
{
	phone();
	boot_args = "sound_test_fault=1";
	CHECK(hakios_speaker_prepare(NULL, 0) && hakios_speaker_start(), "set up and started: %s", log_text);
	cs.test_fault_at = now_us();
	CHECK(!hakios_speaker_healthy() && logged("this look fails as a fault would") && held(), "in reset: %s", log_text);
	CHECK(hakios_speaker_prepare(NULL, 0) && hakios_speaker_start() && hakios_speaker_healthy(), "once only: %s", log_text);
	never();
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); unsigned cases; } scenarios[] = {
		{ "off_by_default", off_by_default, 1 }, { "the_pins_looked_at", the_pins_looked_at, 1 }, { "who_is_there", who_is_there, 1 },
		{ "one_is_missing", one_is_missing, 1 }, { "firmware_in_and_out", firmware_in_and_out, 1 },
		{ "no_look_beside_the_sound", no_look_beside_the_sound, 1 }, { "prepared", prepared, 1 },
		{ "the_other_version_is_asked", the_other_version_is_asked, 1 }, { "without_a_calibration", without_a_calibration, 3 },
		{ "started", started, 1 }, { "the_volume_and_a_stop", the_volume_and_a_stop, 1 },
		{ "an_output_that_stays_on", an_output_that_stays_on, 1 }, { "a_fault_while_playing", a_fault_while_playing, 7 },
		{ "one_bad_look", one_bad_look, 1 }, { "a_read_that_went_wrong_writes_nothing", a_read_that_went_wrong_writes_nothing, 1 },
		{ "a_start_that_fails", a_start_that_fails, 3 }, { "a_set_up_that_fails", a_set_up_that_fails, 11 },
		{ "a_piece_written_again", a_piece_written_again, 1 }, { "given_up_on_the_way", given_up_on_the_way, 1 },
		{ "a_panic_in_a_set_up", a_panic_in_a_set_up, 1 }, { "a_panic_while_playing", a_panic_while_playing, 1 },
		{ "a_fault_for_a_test", a_fault_for_a_test, 1 },
	};
	char name[64];
	const char *colon;

	if (argc < 2) {
		/* (a scenario with several cases is listed once for each, NAME:N: the driver's state is a process's) */
		for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
			for (unsigned c = 0; c < scenarios[i].cases; c++) {
				if (scenarios[i].cases == 1) {
					printf("%s\n", scenarios[i].name);
				} else {
					printf("%s:%u\n", scenarios[i].name, c);
				}
			}
		}
		return 0;
	}
	snprintf(name, sizeof(name), "%s", argv[1]);
	if ((colon = strchr(argv[1], ':')) != NULL) {
		name[colon - argv[1]] = 0;
		setenv("SPEAKER_CASE", colon + 1, 1);
	}
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (strcmp(name, scenarios[i].name) == 0) {
			if (freopen("/dev/null", "w", stdout) == NULL) {
				return 2;
			}
			scenarios[i].run();
			fprintf(stderr, "%-36s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}