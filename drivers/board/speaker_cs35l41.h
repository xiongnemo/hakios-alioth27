/*
 * Two Cirrus CS35L41 where board/speaker.c's first amplifiers are two Awinic AW88261 (feature speaker-cs35l41): on two of
 * the SoC's pins as I2C too, but with a DSP of their own each (a "HALO" core) that runs Cirrus's speaker protection, one reset
 * pin they share, and the sound on an MI2S interface. Part of board/speaker.c, whose functions for board/sound.c come here on
 * a board that lists these. Bus pins, addresses, interrupts and the reset are the board's speaker { }: the first address is the
 * top speaker (the receiver, slot 0, left), the second the bottom one (slot 1, right).
 *
 * What is held to, whatever asks:
 *   - an output is on (GLOBAL_EN) only while that amplifier's protection runs: its firmware read back as written, the core
 *     started, its state said by itself, its answer to "resume" seen before the mute is let go;
 *   - on anything else -- a register that does not read back, a protection's error, a fault of the chip's -- the shared reset
 *     goes low, which switches both off without the bus; so do a stop that did not switch an output off, and a panic;
 *   - the volume begins at -40 dB, moves 6 dB at a time and never reaches 0 dB (board/sound.c keeps it lower where a speaker's
 *     calibration is missing: hakios_speaker_calibrated());
 *   - the reset pin is given back as it was found when the sound is taken down.
 *
 * The files are the phone's own, in the small image's fw/cs35l41/ and not in this repository: the protection's firmware
 * (cs35l41-dsp1-spk-prot-revb2.wmfw), its tuning for the top and the bottom speaker (cs35l41-dsp1-spk-prot-RCV-revb2.bin,
 * cs35l41-dsp1-spk-prot-revb2.bin) from /vendor/firmware, and what the factory measured of each (cs35l41_cal_right.bin,
 * cs35l41_cal.bin) from /mnt/vendor/persist. One beside them is not: trims.bin, where the chip's fuses go
 * (darwin/tools/cs35l41_trims.py).
 *
 * From the 16.5 port of the Redmi K40, whose code for these began as that of JopangJovan's Mi 10 (umi) port; the sequences are
 * those of Cirrus Logic's driver as Linux (sound/soc/codecs/cs35l41.c, cs35l41-lib.c, wm_adsp.c) and Xiaomi's kernel have it.
 * The bus is board/i2c_gpio.h's careful one: with a shorter low time before a repeated START an amplifier now and then took a
 * read for a write, and its protection's words were overwritten. (Unlike 16.5's the pins' own pull-ups are on, beside the
 * board's, while a transaction has them.)
 *
 *   speaker_probe=1    the pins, only looked at
 *   speaker_probe=2    ... the shared reset let go for a moment, and each chip asked who it is, a thousand times
 *   speaker_probe=3    ... and the firmware and tuning written into each DSP's memory and read back; no core is started
 */
#ifndef HAKIOS_SPEAKER_CS35L41_H
#define HAKIOS_SPEAKER_CS35L41_H

#include "cs35l41_core.h"

extern const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);     /* board/image.c */

/* the registers, as Linux's include/sound/cs35l41.h names them */
#define CS_DEVID                0x00000000u
#define CS_REVID                0x00000004u
#define CS_OTPID                0x00000010u
#define CS_TEST_KEY             0x00000040u     /* two words open the test registers, two others close them */
#define CS_OTP_MEM              0x00000400u     /* 32 words of fuses */
#define CS_PWR_CTRL1            0x00002014u     /* [0] GLOBAL_EN: the output's power, ours alone to set */
#define CS_PWR_CTRL2            0x00002018u     /* what the protection's firmware switches on for itself */
#define CS_PWR_CTRL3            0x0000201cu
#define CS_AMP_OUT_MUTE         0x00002024u     /* [4] */
#define CS_PUP                  0x00002084u
#define CS_PLL_CLK_CTRL         0x00002c04u
#define CS_GLOBAL_CLK_CTRL      0x00002c0cu
#define CS_BST_PEAK_CUR         0x00003808u
#define CS_BST_COEFF            0x00003810u
#define CS_BST_SLOPE_LBST       0x00003814u
#define CS_SP_ENABLES           0x00004800u
#define CS_SP_FORMAT            0x00004808u
#define CS_SP_RX_SLOTS          0x00004820u
#define CS_SP_RX_WIDTH          0x00004840u
#define CS_DAC_SOURCE           0x00004c00u     /* 0x32: the protection's DSP */
#define CS_DSP_RX1_SOURCE       0x00004c40u
#define CS_DSP_RX2_SOURCE       0x00004c44u
#define CS_DSP_RX5_SOURCE       0x00004c50u     /* ... to RX8: what the protection measures */
#define CS_VOLUME               0x00006000u
#define CS_VPBR_CFG             0x00006404u
#define CS_AMP_GAIN             0x00006c04u
#define CS_IRQ1_STATUS1         0x00010010u     /* the chip's faults */
#define CS_IRQ1_STATUS2         0x00010014u     /* [21] the DSP has answered */
#define CS_IRQ1_STATUS3         0x00010018u     /* [31] the fuses could not be read */
#define CS_IRQ1_STATUS4         0x0001001cu     /* [1] the fuses have been read: the chip has started */
#define CS_IRQ2_STATUS2         0x00010814u
#define CS_IRQ2_MASK2           0x00010914u
#define CS_DSP_STATE            0x00013004u     /* (DSP_MBOX_2) */
#define CS_DSP_COMMAND          0x00013020u     /* (DSP_VIRT1_MBOX_1) */
#define CS_XM_SIZE              0x025e0010u
#define CS_YM_SIZE              0x025e0018u
#define CS_XM_BANK              0x025e0038u
#define CS_YM_BANK              0x025e003cu
#define CS_DSP                  0x02b80000u     /* the core's own registers */
#define CS_DSP_CORE             0x02bc1000u     /* [0] the core runs */

#define CS_CHIP                 0x00035a40u
#define CS_REVISION             0xb2u
#define CS_FAULTS               0x800281c0u     /* of IRQ1_STATUS1: the output shorted, too hot, the boost's voltage and current */
#define CS_PROTECTION           0x400a4u        /* the protection's firmware ... */
#define CS_PROTECTION_MI10      0x300u          /* ... its version on the Mi 10 */
#define CS_PROTECTION_K40       0xd00u          /* ... and on the Redmi K40 */
#define CS_CSPL                 0xcdu           /* its one algorithm */
#define CS_PROTECTION_RUNS      0x3321u         /* PWR_CTRL2 once that firmware has run */
#define CS_PAUSE                1u              /* commands, and the states that follow: 1 paused, 0 running */
#define CS_RESUME               2u
#define CS_CHUNK                60u             /* the most bytes in one transfer */
#define CS_START_BELOW          320u            /* where the volume begins: -40 dB */
#define CS_FILES                "fw/cs35l41"

struct cs_amplifier {
	uint8_t address;
	const char *where, *tuning, *calibration;
	uint32_t slots;                 /* SP_RX_SLOTS: which slot its first input takes (its own), and its second */
	uint32_t firmware_xm, cspl_xm;  /* where the firmware's words and its protection's are among the registers */
	uint32_t version;
	bool calibrated;                /* the protection has what the factory measured of this speaker */
};

static struct cs_amplifier cs_amplifiers[2] = {
	{ .where = "top, slot 0", .tuning = "cs35l41-dsp1-spk-prot-RCV-revb2.bin", .calibration = "cs35l41_cal_right.bin", .slots = 0x0100 },
	{ .where = "bottom, slot 1", .tuning = "cs35l41-dsp1-spk-prot-revb2.bin", .calibration = "cs35l41_cal.bin", .slots = 0x0001 },
};

static struct {
	bool pin_taken;                 /* the reset pin is ours; as it was found: */
	uint32_t pin_cfg, pin_io;
	volatile bool in_reset;         /* ... and holds both chips in reset */
	volatile bool ready;            /* both set up, their protection running */
	volatile bool on;               /* both outputs on */
	volatile bool given_up;         /* the sound is being taken down: a set-up on the way ends, and none begins */
	uint32_t below;                 /* the volume, eighths of a dB under 0 dB */
	unsigned again;                 /* pieces of DSP memory written once more, in this set-up */
	unsigned waited;                /* for the files, in tenths of a second */
	uint64_t test_fault_at;
} cs;

static bool
cs_listed(void)
{
	return hakios_board_has(HAKIOS_HAS_SPEAKER_CS35L41);
}

/* ---- the bus ---------------------------------------------------------------------------------------------------- */

/* `length' bytes from register `reg' on: a register is four, the first the most significant, at an address of four */
static bool
cs_bytes(uint8_t address, uint32_t reg, uint8_t *bytes, uint32_t length, bool write)
{
	bool answered;

	if (length == 0 || length > CS_CHUNK || (length & 3) != 0 || (reg & 3) != 0 || !bus_take()) {
		return false;
	}
	i2c_gpio_start(&i2c_bus);
	answered = i2c_gpio_write(&i2c_bus, (uint8_t)(address << 1));
	for (int shift = 24; answered && shift >= 0; shift -= 8) {
		answered = i2c_gpio_write(&i2c_bus, (uint8_t)(reg >> shift));
	}
	if (answered && !write) {
		i2c_gpio_start(&i2c_bus);
		answered = i2c_gpio_write(&i2c_bus, (uint8_t)(address << 1 | 1));
	}
	for (uint32_t i = 0; answered && i < length; i++) {
		if (write) {
			answered = i2c_gpio_write(&i2c_bus, bytes[i]);
		} else {
			bytes[i] = i2c_gpio_read(&i2c_bus, i + 1 < length);
		}
	}
	i2c_gpio_stop(&i2c_bus);
	bus_give_back();
	return answered && !i2c_bus.fault;
}

static bool
cs_read(const struct cs_amplifier *a, uint32_t reg, uint32_t *value)
{
	uint8_t bytes[4];

	if (!cs_bytes(a->address, reg, bytes, sizeof(bytes), false)) {
		return false;
	}
	*value = cs35l41_be32(bytes);
	return true;
}

static bool
cs_write(const struct cs_amplifier *a, uint32_t reg, uint32_t value)
{
	uint8_t bytes[4] = { (uint8_t)(value >> 24), (uint8_t)(value >> 16), (uint8_t)(value >> 8), (uint8_t)value };

	if (cs_bytes(a->address, reg, bytes, sizeof(bytes), true)) {
		return true;
	}
	say("speaker: the amplifier %#x: %#x <- %#x NOT ACKNOWLEDGED\n", a->address, reg, value);
	return false;
}

/*
 * Some bits of a register, the others as they are -- read twice, and the same both times, before they are written back: a
 * read that went wrong must not set bits nobody asked for. Then read back.
 */
static bool
cs_update(const struct cs_amplifier *a, uint32_t reg, uint32_t mask, uint32_t value)
{
	uint32_t old = 0, again = 0, after = 0;
	bool read = cs_read(a, reg, &old), same = read && cs_read(a, reg, &again) && again == old;

	if (same && cs_write(a, reg, (old & ~mask) | (value & mask)) && cs_read(a, reg, &after) && (after & mask) == (value & mask)) {
		return true;
	}
	say("speaker: the amplifier %#x: %#x: bits %#x to be %#x: it read %#x%s, and then %#x: NOT DONE\n", a->address, reg, mask,
	    value & mask, old, !read ? " (not answered)" : same ? "" : " and then something else (nothing written)", after);
	return false;
}

/* DSP memory, a piece at a time, each read back; one that does not read back as written is written again, twice at most */
static bool
cs_memory(const struct cs_amplifier *a, uint32_t reg, const uint8_t *data, uint32_t length)
{
	uint8_t piece[CS_CHUNK], back[CS_CHUNK];

	for (uint32_t done = 0; done < length;) {
		uint32_t n = length - done < CS_CHUNK ? length - done : CS_CHUNK, at = 0;

		memcpy(piece, data + done, n);
		for (unsigned tries = 1;; tries++) {
			bool wrote, read;

			if (cs.given_up) {
				say("speaker: the amplifier %#x: its set-up ends here: the sound is being taken down\n", a->address);
				return false;
			}
			wrote = cs_bytes(a->address, reg + done, piece, n, true);
			read = wrote && cs_bytes(a->address, reg + done, back, n, false);
			if (read && memcmp(piece, back, n) == 0) {
				break;
			}
			if (tries < 3) {
				cs.again++;
				continue;
			}
			while (read && at < n && piece[at] == back[at]) {
				at++;
			}
			say("speaker: the amplifier %#x: its DSP's memory at %#x %s, three times\n", a->address, reg + done, !wrote ?
			    "DOES NOT TAKE A WRITE" : !read ? "COULD NOT BE READ BACK" : "DOES NOT READ BACK AS WRITTEN");
			return false;
		}
		done += n;
		wait_ms(1);                     /* (others run between two pieces) */
	}
	return true;
}

/* ---- the reset pin -------------------------------------------------------------------------------------------------- */

#define PIN_RESET               (hakios_board()->speaker.reset)

/* both held in reset: off, whatever they were doing. Without the bus, without sleeping: also on a panic's way out. */
static void
cs_hold_in_reset(void)
{
	gpio_output(PIN_RESET, false, PULL_NONE, 2);
	(void)rd(GPIO_CFG(PIN_RESET));          /* (it has reached the pin once this is read) */
	cs.in_reset = true;
	cs.on = false;
}

/* both reset and let go, everything in them as at power-on */
static void
cs_reset(void)
{
	if (!cs.pin_taken) {
		cs.pin_cfg = rd(GPIO_CFG(PIN_RESET));
		cs.pin_io = rd(GPIO_IO(PIN_RESET));
		cs.pin_taken = true;
	}
	say("speaker: gpio%u, the reset the two share, goes low for 2 ms, then high\n", PIN_RESET);
	cs_hold_in_reset();
	spin_us(2000);
	cs.in_reset = false;                    /* (before it is let go: a panic from here on pulls it low again) */
	gpio_set(PIN_RESET, true);
	wait_ms(10);
}

static void
cs_give_the_pin_back(void)
{
	if (!cs.pin_taken) {
		return;
	}
	cs_hold_in_reset();
	spin_us(2000);
	wr(GPIO_IO(PIN_RESET), cs.pin_io & 2);
	wr(GPIO_CFG(PIN_RESET), cs.pin_cfg);
	cs.pin_taken = false;
	say("speaker: both amplifiers reset, and gpio%u as it was found\n", PIN_RESET);
}

/* the board's wiring taken, the pins mapped */
static bool
cs_wired(void)
{
	const struct hakios_board *b = hakios_board();

	if (b == NULL || b->pins.tlmm == 0 || b->speaker.sda == b->speaker.scl) {
		say("speaker: the board file does not say which pins the amplifiers are on (speaker { }), or its SoC file where the pins are\n");
		return false;
	}
	i2c_bus.sda = b->speaker.sda;
	i2c_bus.scl = b->speaker.scl;
	i2c_bus.careful = true;
	for (unsigned i = 0; i < 2; i++) {
		cs_amplifiers[i].address = b->speaker.address[i];
	}
	if (tlmm == 0) {
		tlmm = ml_io_map(TLMM_PHYS, TLMM_SIZE);
	}
	return tlmm != 0;
}

/* a CS35L41 of the revision all this is for answers there */
static bool
cs_answers(const struct cs_amplifier *a)
{
	uint32_t id = 0, revision = 0;

	if (!cs_read(a, CS_DEVID, &id) || !cs_read(a, CS_REVID, &revision)) {
		say("speaker: nobody at I2C address %#x (%s): not powered, or not there\n", a->address, a->where);
		return false;
	}
	say("speaker: the amplifier %#x (%s): chip ID %#x, revision %#x%s\n", a->address, a->where, id, revision,
	    id == CS_CHIP && revision == CS_REVISION ? ", a CS35L41" : ": NOT THE CS35L41 EXPECTED");
	return id == CS_CHIP && revision == CS_REVISION;
}

/* ---- setting one up ---------------------------------------------------------------------------------------------------- */

static const uint8_t *cs_file(const char *name, uint64_t *size);

/* the chip's trims out of its fuses, into the registers the file says */
static bool
cs_trims(const struct cs_amplifier *a)
{
	uint32_t id = 0, words[CS35L41_FUSE_WORDS];
	const uint8_t *file, *fields = NULL;
	uint64_t size = 0;
	unsigned count, bit = 80;               /* (all these layouts begin at bit 16 of the third word) */
	bool done = true, closed;

	if (!cs_read(a, CS_OTPID, &id)) {
		return false;
	}
	if (id != 1 && id != 8 && id != 2 && id != 6) {
		say("speaker: the amplifier %#x: its fuses' layout %#x is not one known\n", a->address, id);
		return false;
	}
	if ((file = cs_file("trims.bin", &size)) == NULL) {
		say("speaker: no trims.bin in the small image's fw/cs35l41/ (darwin/tools/cs35l41_trims.py makes it)\n");
		return false;
	}
	if ((count = cs35l41_trims(file, size, id, &fields)) == 0) {
		say("speaker: trims.bin IS NOT WHAT IT SHOULD BE (%llu bytes)\n", (unsigned long long)size);
		return false;
	}
	for (unsigned i = 0; i < CS35L41_FUSE_WORDS; i++) {
		if (!cs_read(a, CS_OTP_MEM + 4 * i, &words[i])) {
			return false;
		}
	}
	if (!cs_write(a, CS_TEST_KEY, 0x55) || !cs_write(a, CS_TEST_KEY, 0xaa)) {
		return false;
	}
	for (unsigned i = 0; done && i < count; i++) {
		const struct cs35l41_trim t = cs35l41_trim_at(fields, i);
		uint32_t value = 0;

		done = cs35l41_fuses(words, bit, t.size, &value) &&
		    (t.reg == 0 || cs_update(a, t.reg, (uint32_t)((1ull << t.size) - 1) << t.shift, value << t.shift));
		bit += t.size;
	}
	closed = cs_write(a, CS_TEST_KEY, 0xcc) && cs_write(a, CS_TEST_KEY, 0x33);
	say("speaker: the amplifier %#x: %u trims of its fuses (layout %#x) %s\n", a->address, count, id, done && closed ? "are in place" :
	    "COULD NOT BE PUT IN PLACE");
	return done && closed;
}

/* what the vendor's driver corrects of revision B2, the trims, and the board's limits. Nothing is switched on. */
static bool
cs_limits(const struct cs_amplifier *a)
{
	static const uint32_t corrections[][2] = {
		{ CS_TEST_KEY, 0x5555 }, { CS_TEST_KEY, 0xaaaa }, { 0x4100, 0 }, { 0x4310, 0 }, { 0x4400, 0 }, { 0x381c, 0x51 },
		{ 0x02bc20e0, 0 }, { 0x02bc2020, 0 }, { 0x4854, 0x01010000 }, { CS_TEST_KEY, 0xcccc }, { CS_TEST_KEY, 0x3333 },
	};
	uint32_t status = 0;
	unsigned ms = 0;

	while (cs_read(a, CS_IRQ1_STATUS4, &status) && !(status & 2) && ms++ < 100) {
		wait_ms(1);
	}
	if (!(status & 2) || !cs_read(a, CS_IRQ1_STATUS3, &status) || (status & 0x80000000u)) {
		say("speaker: the amplifier %#x HAS NOT STARTED after its reset (its fuses not read)\n", a->address);
		return false;
	}
	for (unsigned i = 0; i < sizeof(corrections) / sizeof(corrections[0]); i++) {
		if (!cs_write(a, corrections[i][0], corrections[i][1])) {
			return false;
		}
	}
	/* the boost: 1 uH, 15 uF, 4 A at its peak; turned down as the battery's voltage falls */
	return cs_trims(a) && cs_update(a, CS_BST_COEFF, 0xffff, 0x2424) && cs_update(a, CS_BST_SLOPE_LBST, 0xff03, 0x7500) &&
	       cs_update(a, CS_BST_PEAK_CUR, 0x7f, 0x40) && cs_update(a, CS_PWR_CTRL3, 0x1000, 0x1000) && cs_write(a, CS_VPBR_CFG, 0x0200530e);
}

static const uint8_t *
cs_file(const char *name, uint64_t *size)
{
	const uint8_t *file;

	/* (the small image may still be on its way in when the first set-up begins: ten seconds in all) */
	while ((file = hakios_image_file(CS_FILES, name, size, NULL)) == NULL && cs.waited < 100 && !cs.given_up) {
		cs.waited++;
		wait_ms(100);
	}
	return file;
}

/*
 * The protection's firmware and this speaker's tuning into the DSP's memory, every byte read back, the core stopped. Both
 * files are gone through whole before the first byte is written.
 */
static bool
cs_load(struct cs_amplifier *a)
{
	uint64_t size = 0, tuning_size = 0, at, began = now_us();
	const uint8_t *firmware = cs_file("cs35l41-dsp1-spk-prot-revb2.wmfw", &size), *tuning = cs_file(a->tuning, &tuning_size);
	struct cs35l41_algorithm known[2];
	struct cs35l41_record r;
	uint32_t value = 0, bytes = 0;
	uint8_t header[40], entry[24];
	unsigned pieces = 0, tunings = 0;
	int more;

	if (firmware == NULL || tuning == NULL) {
		say("speaker: no %s in the small image's " CS_FILES "/: the phone's own, from its /vendor/firmware\n", firmware == NULL ?
		    "cs35l41-dsp1-spk-prot-revb2.wmfw" : a->tuning);
		return false;
	}
	if (!cs35l41_firmware_header(firmware, size) || !cs35l41_tuning_header(tuning, tuning_size)) {
		say("speaker: %s is not of the shape known\n", cs35l41_firmware_header(firmware, size) ? a->tuning : "the protection's firmware");
		return false;
	}
	for (at = CS35L41_FIRMWARE_HEADER; (more = cs35l41_firmware_next(firmware, size, &at, &r)) > 0;) {
		pieces += r.reg != 0;
	}
	if (more < 0 || pieces == 0) {
		say("speaker: the protection's firmware is cut short, or has a piece for no memory: nothing of it is written\n");
		return false;
	}
	if (!cs_read(a, CS_IRQ1_STATUS4, &value) || !(value & 2) || !cs_read(a, CS_IRQ1_STATUS3, &value) || (value & 0x80000000u) ||
	    !cs_read(a, CS_PWR_CTRL1, &value) || (value & 1) || !cs_write(a, CS_DSP_CORE, 0) || !cs_read(a, CS_DSP_CORE, &value) || value != 0) {
		say("speaker: the amplifier %#x is not as after a reset (%#x): no firmware for it\n", a->address, value);
		return false;
	}
	say("speaker: the amplifier %#x: %u pieces of the protection's firmware are written into its DSP and read back; output off\n",
	    a->address, pieces);
	for (at = CS35L41_FIRMWARE_HEADER; cs35l41_firmware_next(firmware, size, &at, &r) > 0;) {
		if (r.reg != 0 && !cs_memory(a, r.reg, r.data, r.length)) {
			return false;
		}
		bytes += r.reg != 0 ? r.length : 0;
	}
	/* what it says of itself, in its own memory: one firmware is known, with one algorithm */
	if (!cs_bytes(a->address, CS35L41_XM_REGISTER, header, sizeof(header), false) ||
	    !cs_bytes(a->address, CS35L41_XM_REGISTER + sizeof(header), entry, sizeof(entry), false)) {
		return false;
	}
	known[0] = (struct cs35l41_algorithm){ cs35l41_be32(header + 12), cs35l41_be32(header + 20), cs35l41_be32(header + 28) };
	known[1] = (struct cs35l41_algorithm){ cs35l41_be32(entry), cs35l41_be32(entry + 8), cs35l41_be32(entry + 16) };
	a->version = cs35l41_be32(header + 16);
	if (cs35l41_be32(header + 4) >> 16 != 3 || known[0].id != CS_PROTECTION || (a->version != CS_PROTECTION_MI10 && a->version !=
	    CS_PROTECTION_K40) || cs35l41_be32(header + 36) != 1 || known[1].id != CS_CSPL || known[0].xm > 4082 || known[0].ym > 2046 ||
	    known[1].xm > 4082 || known[1].ym > 2046) {
		say("speaker: the amplifier %#x: firmware %#x version %#x, %u algorithms, the first %#x: NOT THE PROTECTION KNOWN\n", a->address,
		    known[0].id, a->version, cs35l41_be32(header + 36), known[1].id);
		return false;
	}
	a->firmware_xm = CS35L41_XM_REGISTER + 4 * known[0].xm;
	a->cspl_xm = CS35L41_XM_REGISTER + 4 * known[1].xm;
	for (at = CS35L41_TUNING_HEADER; (more = cs35l41_tuning_next(tuning, tuning_size, known, 2, &at, &r)) > 0;) {
		tunings += r.reg != 0;
	}
	if (more < 0 || tunings == 0) {
		say("speaker: %s is cut short, or not for this firmware: nothing of it is written\n", a->tuning);
		return false;
	}
	for (at = CS35L41_TUNING_HEADER; cs35l41_tuning_next(tuning, tuning_size, known, 2, &at, &r) > 0;) {
		if (r.reg != 0 && !cs_memory(a, r.reg, r.data, r.length)) {
			return false;
		}
		bytes += r.reg != 0 ? r.length : 0;
	}
	say("speaker: the amplifier %#x: firmware %#x version %#x and %u pieces of tuning are in its DSP, %u bytes read back as written, in "
	    "%llu ms; the core stopped, output off\n", a->address, known[0].id, a->version, tunings, bytes, (now_us() - began) / 1000);
	return true;
}

/* A word to the protection (pause, resume), its answer, and the state it then says it is in. */
static bool
cs_command(const struct cs_amplifier *a, uint32_t command, uint32_t wanted)
{
	uint32_t status = 0, state = 0;
	bool answered = false;

	if (!cs_write(a, CS_IRQ2_STATUS2, 1u << 20) || !cs_write(a, CS_IRQ1_STATUS2, 1u << 21) ||    /* (what was latched before) */
	    !cs_update(a, CS_IRQ2_MASK2, 1u << 20, 0) || !cs_write(a, CS_DSP_COMMAND, command)) {
		return false;
	}
	for (unsigned ms = 0; ms < 30 && !answered; ms++) {
		wait_ms(1);
		if (!cs_read(a, CS_IRQ1_STATUS2, &status)) {
			break;
		}
		answered = (status & 1u << 21) != 0;
	}
	(void)cs_write(a, CS_IRQ1_STATUS2, 1u << 21);
	(void)cs_update(a, CS_IRQ2_MASK2, 1u << 20, 1u << 20);
	if (!cs_read(a, CS_DSP_STATE, &state)) {
		return false;
	}
	if (!answered || state != wanted) {
		say("speaker: the amplifier %#x: its protection asked to %s: %s, its state is %u, not %u\n", a->address, command == CS_PAUSE ?
		    "pause" : "run", answered ? "answered" : "NO ANSWER", state, wanted);
	}
	return answered && state == wanted;
}

/* The input's format, then the core with this speaker's calibration. The output stays off, muted before the DAC. */
static bool
cs_run(struct cs_amplifier *a)
{
	static const uint32_t guarded[] = {     /* (the memory protection unit's windows: none shut) */
		0x43008, 0x4300c, 0x43014, 0x43018, 0x4301c, 0x43020, 0x43024, 0x4302c, 0x43030, 0x43034, 0x43038, 0x4303c, 0x43044, 0x43048,
		0x4304c, 0x43050, 0x43054, 0x4305c,
	};
	uint32_t xm_size = 0, ym_size = 0, xm_bank = 0, ym_bank = 0, xm_banks, ym_banks, resistance;
	uint32_t power = 0, protection = 0, beat = 0, beat_after = 0, state = 0, error = 0;
	const uint8_t *calibration;
	uint64_t size = 0;
	bool runs;

	/* 48 kHz, I2S, 16 bits, the SoC the master; the PLL on the bit clock, 1.536 MHz (its code 0x1b) */
	if (!cs_write(a, CS_VOLUME, CS35L41_VOLUME_MUTED) || !cs_update(a, CS_GLOBAL_CLK_CTRL, 0x1f, 3) ||
	    !cs_update(a, CS_SP_FORMAT, 0xff000755, 0x10000200) || !cs_update(a, CS_SP_RX_WIDTH, 0x3f, 16) ||
	    !cs_update(a, CS_SP_RX_SLOTS, 0x3f3f, a->slots) || !cs_write(a, CS_DSP_RX1_SOURCE, 8) || !cs_write(a, CS_DSP_RX2_SOURCE, 8) ||
	    !cs_update(a, CS_SP_ENABLES, 0x30000, 0x10000) || !cs_update(a, CS_PLL_CLK_CTRL, 0x800, 0x800) ||
	    !cs_update(a, CS_PLL_CLK_CTRL, 0x7e0, 0x1b << 5) || !cs_update(a, CS_PLL_CLK_CTRL, 0x10, 0) ||
	    !cs_update(a, CS_PLL_CLK_CTRL, 7, 0) || !cs_update(a, CS_PLL_CLK_CTRL, 0x800, 0) ||
	    !cs_update(a, CS_PLL_CLK_CTRL, 0x10010, 0x10010)) {
		return false;
	}
	if (!cs_read(a, CS_XM_BANK, &xm_bank) || !cs_read(a, CS_YM_BANK, &ym_bank) || !cs_read(a, CS_XM_SIZE, &xm_size) ||
	    !cs_read(a, CS_YM_SIZE, &ym_size) || (xm_banks = cs35l41_banks(xm_size, xm_bank)) == 0 ||
	    (ym_banks = cs35l41_banks(ym_size, ym_bank)) == 0) {
		say("speaker: the amplifier %#x: its DSP's memory (XM %u in %u, YM %u in %u) makes no sense\n", a->address, xm_size, xm_bank, ym_size,
		    ym_bank);
		return false;
	}
	/* its streams' rates, its bus masters' windows empty, its memory open to it */
	for (unsigned i = 0; i < 8; i++) {
		if (!cs_update(a, CS_DSP + 0x80 + 8 * i, 0x1f, 1) || !cs_update(a, CS_DSP + 0x280 + 8 * i, 0x1f, 1)) {
			return false;
		}
	}
	for (unsigned i = 0; i < 18; i++) {
		if (!cs_write(a, CS_DSP + 0x45000 + 16 * (i / 3) + 4 * (i % 3), 0)) {
			return false;
		}
	}
	for (unsigned i = 0; i < 8; i++) {
		if (!cs_write(a, CS_DSP + 0x45200 + 8 * i, 0xfc) || !cs_write(a, CS_DSP + 0x45400 + 8 * i, 0xfc) ||
		    !cs_write(a, CS_DSP + 0x45600 + 16 * i, 0xfc) || !cs_write(a, CS_DSP + 0x45604 + 16 * i, 0)) {
			return false;
		}
	}
	if (!cs_write(a, CS_DSP + 0x46020, 0xffffff) || !cs_write(a, CS_DSP + 0x46008, 0) || !cs_write(a, CS_DSP + 0x43140, 0x5555) ||
	    !cs_write(a, CS_DSP + 0x43140, 0xaaaa) || !cs_write(a, CS_DSP + 0x43000, xm_banks) || !cs_write(a, CS_DSP + 0x43004, ym_banks)) {
		return false;
	}
	for (unsigned i = 0; i < sizeof(guarded) / sizeof(guarded[0]); i++) {
		if (!cs_write(a, CS_DSP + guarded[i], 0)) {
			return false;
		}
	}
	/* the resistance as Android's driver gives it: the number, "valid", and the check it is held to */
	calibration = hakios_image_file(CS_FILES, a->calibration, &size, NULL);
	resistance = cs35l41_calibration(calibration, size);
	a->calibrated = resistance != 0;
	say("speaker: the amplifier %#x: %s\n", a->address, a->calibrated ? "its speaker's own calibration goes to the protection" :
	    "NO CALIBRATION OF ITS SPEAKER'S, or not one: the protection's default goes in");
	resistance = a->calibrated ? resistance : CS35L41_RESISTANCE_DEFAULT;
	if (!cs_update(a, a->cspl_xm + 7 * 4, 0xffffff, resistance) || !cs_update(a, a->cspl_xm + 9 * 4, 0xffffff, 1) ||
	    !cs_update(a, a->cspl_xm + 10 * 4, 0xffffff, resistance + 1) || !cs_write(a, CS_DSP_RX5_SOURCE, 0x28) ||
	    !cs_write(a, CS_DSP_RX5_SOURCE + 4, 0x21) || !cs_write(a, CS_DSP_RX5_SOURCE + 8, 0x3a) ||
	    !cs_write(a, CS_DSP_RX5_SOURCE + 12, 0x3b)) {
		return false;
	}
	say("speaker: the amplifier %#x: its protection's core is started\n", a->address);
	if (!cs_write(a, CS_DSP + 0x43140, 0) || !cs_write(a, CS_DSP_CORE, 1)) {
		return false;
	}
	wait_ms(30);
	if (!cs_read(a, CS_PWR_CTRL1, &power) || !cs_read(a, CS_PWR_CTRL2, &protection) || (power & 1)) {
		say("speaker: the amplifier %#x: once started its power reads %#x\n", a->address, power);
		return false;
	}
	if (!cs_read(a, a->firmware_xm + 4, &beat)) {
		return false;
	}
	wait_ms(20);
	if (!cs_read(a, a->firmware_xm + 4, &beat_after) || !cs_read(a, a->cspl_xm + 8, &state) || !cs_read(a, a->cspl_xm + 12, &error)) {
		return false;
	}
	/*
	 * It has run if it brought the amplifier to its own state before power-up, and says no error. The K40's version
	 * takes no command while GLOBAL_EN is 0 (the vendor's driver asks only after it): cs_start() asks, muted. The
	 * Mi 10's is asked here.
	 */
	runs = (protection & 0xffff) == CS_PROTECTION_RUNS && error == 0;
	if (a->version == CS_PROTECTION_MI10) {
		runs = cs_command(a, CS_PAUSE, 1) && cs_command(a, CS_RESUME, 0);
	}
	say("speaker: the amplifier %#x: ITS PROTECTION %s (it counts %u, then %u; state %u, error %#x; power %#x), output off\n", a->address,
	    runs ? "RUNS" : "DOES NOT RUN", beat, beat_after, state, error, protection);
	return runs;
}

static bool
cs_prepare(void)
{
	uint64_t began = now_us();
	uint32_t seconds = 0;
	bool done = true;

	if (cs.given_up || !cs_wired()) {
		return false;
	}
	cs.ready = false;
	cs.again = 0;
	say("speaker: two CS35L41 at %#x and %#x are set up: reset, limits, the protection's firmware (some seconds)\n",
	    cs_amplifiers[0].address, cs_amplifiers[1].address);
	cs_reset();
	for (unsigned i = 0; i < 2 && done; i++) {
		struct cs_amplifier *a = &cs_amplifiers[i];

		done = !cs.given_up && cs_answers(a) && cs_limits(a) && cs_load(a) && cs_run(a);
	}
	if (cs.again != 0) {
		say("speaker: %u pieces of DSP memory were written again: they had not read back as written\n", cs.again);
	}
	if (!done || cs.given_up) {
		cs_hold_in_reset();
		say("speaker: THE AMPLIFIERS ARE NOT SET UP: both are held in reset\n");
		return false;
	}
	/* boot-arg sound_test_fault=S: one look at the amplifiers S seconds after the first set-up fails, as a fault would */
	if (cs.test_fault_at == 0 && PE_parse_boot_argn("sound_test_fault", &seconds, sizeof(seconds)) && seconds != 0) {
		cs.test_fault_at = now_us() + (uint64_t)seconds * 1000000;
		say("speaker: sound_test_fault=%u: A LOOK AT THE AMPLIFIERS FAILS IN %u s, for a test\n", seconds, seconds);
	}
	cs.below = CS_START_BELOW;
	cs.ready = true;
	say("speaker: BOTH AMPLIFIERS ARE SET UP, their protection running, the outputs off, in %llu ms\n", (now_us() - began) / 1000);
	return true;
}

/* ---- playing ------------------------------------------------------------------------------------------------------------ */

/* (a transfer cut into by others may fail though the chip is well: asked three times. What it says is never asked again) */
static bool
cs_look_read(const struct cs_amplifier *a, uint32_t reg, uint32_t *value)
{
	for (unsigned tries = 0; tries < 3; tries++) {
		if (cs_read(a, reg, value)) {
			return true;
		}
		wait_ms(2);
	}
	say("speaker: the amplifier %#x: %#x NOT READ, three times\n", a->address, reg);
	return false;
}

/*
 * All ones is what a read gives that the chip never drove (and 24 of them what the DSP's words hold after one that went
 * wrong): read again, with the chip's ID beside it, before it counts.
 */
static bool
cs_look_word(const struct cs_amplifier *a, uint32_t reg, uint32_t *value)
{
	if (!cs_look_read(a, reg, value)) {
		return false;
	}
	for (unsigned again = 0; (*value == 0xffffffffu || *value == 0x00ffffffu) && again < 3; again++) {
		uint32_t id = 0;

		wait_ms(2);
		if (!cs_look_read(a, CS_DEVID, &id) || !cs_look_read(a, reg, value)) {
			return false;
		}
		say("speaker: the amplifier %#x: %#x read as all ones; again: %#x (chip ID %#x)\n", a->address, reg, *value, id);
	}
	return true;
}

/* Both amplifiers' faults and their protections' errors looked at; on one, both into reset. */
static bool
cs_look(void)
{
	if (cs.test_fault_at != 0 && now_us() >= cs.test_fault_at) {
		cs.test_fault_at = ~0ull;       /* (once) */
		cs_hold_in_reset();
		say("speaker: sound_test_fault: this look fails as a fault would: BOTH AMPLIFIERS ARE HELD IN RESET\n");
		return false;
	}
	for (unsigned i = 0; i < 2; i++) {
		const struct cs_amplifier *a = &cs_amplifiers[i];
		uint32_t status = 0, error = 0;

		if (cs_look_word(a, CS_IRQ1_STATUS1, &status) && !(status & CS_FAULTS) && cs_look_word(a, a->cspl_xm + 12, &error) && error == 0) {
			continue;
		}
		cs_hold_in_reset();
		say("speaker: the amplifier %#x (%s): status %#x (faults %#x), its protection's error %#x: BOTH AMPLIFIERS ARE HELD IN RESET\n",
		    a->address, a->where, status, status & CS_FAULTS, error);
		return false;
	}
	return true;
}

static bool
cs_healthy(void)
{
	return cs.ready && !cs.in_reset && (!cs.on || cs_look());
}

static bool
cs_start(void)
{
	bool done = true;

	if (!cs.ready || cs.in_reset || cs.given_up) {
		return false;
	}
	if (cs.on) {
		return cs_look();
	}
	for (unsigned i = 0; i < 2 && done; i++) {
		const struct cs_amplifier *a = &cs_amplifiers[i];

		/* muted while its power comes up, and until its protection has said that it runs */
		done = cs_update(a, CS_AMP_OUT_MUTE, 0x10, 0x10) && cs_write(a, CS_VOLUME, CS35L41_VOLUME_MUTED) &&
		    cs_write(a, CS_DAC_SOURCE, 0x32) && cs_update(a, CS_AMP_GAIN, 0x3e0, 18u << 5) &&
		    cs_update(a, CS_PWR_CTRL3, 0x100010, 0x100010) && cs_write(a, CS_IRQ1_STATUS1, 0xffffffffu) &&
		    cs_write(a, CS_TEST_KEY, 0x55) && cs_write(a, CS_TEST_KEY, 0xaa) && cs_write(a, CS_PUP, 0x002f1aa0) &&
		    cs_write(a, CS_TEST_KEY, 0xcc) && cs_write(a, CS_TEST_KEY, 0x33) && cs_update(a, CS_PWR_CTRL1, 1, 1);
		if (done) {
			wait_ms(2);
			done = cs_command(a, CS_RESUME, 0);
		}
	}
	done = done && cs_look();
	cs.below = CS_START_BELOW;
	for (unsigned i = 0; i < 2 && done; i++) {
		done = cs_update(&cs_amplifiers[i], CS_VOLUME, CS35L41_VOLUME_FIELD, cs35l41_volume_register(CS_START_BELOW)) &&
		    cs_update(&cs_amplifiers[i], CS_AMP_OUT_MUTE, 0x10, 0);
	}
	if (!done) {
		cs_hold_in_reset();
		say("speaker: THE AMPLIFIERS DO NOT START: both are held in reset\n");
		return false;
	}
	cs.on = true;
	say("speaker: BOTH AMPLIFIERS ARE ON, their protection running, at -%u dB\n", CS_START_BELOW / 8);
	return true;
}

/* `below': eighths of a dB under 0 dB; in steps of 6 dB, `step_ms' apart (the slow way looks at the amplifiers after each) */
static bool
cs_volume(uint32_t below, uint32_t step_ms)
{
	const uint32_t wanted = cs35l41_volume_wanted(below);

	if (!cs.ready || !cs.on || cs.in_reset) {
		return false;
	}
	while (cs.below != wanted) {
		const uint32_t next = cs35l41_volume_next(cs.below, wanted);

		for (unsigned i = 0; i < 2; i++) {
			if (!cs_update(&cs_amplifiers[i], CS_VOLUME, CS35L41_VOLUME_FIELD, cs35l41_volume_register(next))) {
				cs_hold_in_reset();
				say("speaker: the volume did not take: BOTH AMPLIFIERS ARE HELD IN RESET\n");
				return false;
			}
		}
		cs.below = next;
		if (step_ms != 0) {
			wait_ms(step_ms);
		}
		if (step_ms >= 10 && !cs_look()) {
			return false;
		}
	}
	if (!cs_look()) {
		return false;
	}
	say("speaker: the volume is -%u.%03u dB\n", wanted / 8, wanted % 8 * 125);
	return true;
}

/*
 * Muted, the protection paused, the outputs' power off; firmware and calibration stay, for the next start. An output whose
 * power is not read back as off is switched off by the reset.
 */
static void
cs_stop(void)
{
	bool off = true;

	if (!cs.ready || !cs.on || cs.in_reset) {
		return;
	}
	for (unsigned i = 0; i < 2; i++) {
		(void)cs_write(&cs_amplifiers[i], CS_VOLUME, CS35L41_VOLUME_MUTED);
		(void)cs_update(&cs_amplifiers[i], CS_AMP_OUT_MUTE, 0x10, 0x10);
	}
	wait_ms(5);
	for (unsigned i = 0; i < 2; i++) {
		bool one = false;

		(void)cs_command(&cs_amplifiers[i], CS_PAUSE, 1);
		for (unsigned tries = 0; tries < 3 && !one; tries++) {
			one = cs_update(&cs_amplifiers[i], CS_PWR_CTRL1, 1, 0);
		}
		off = off && one;
	}
	if (!off) {
		cs_hold_in_reset();
		say("speaker: an output's power did not read back as off: BOTH AMPLIFIERS ARE HELD IN RESET\n");
		return;
	}
	cs.on = false;
	say("speaker: BOTH OUTPUTS ARE OFF; the protection waits for the next start\n");
}

static void
cs_shutdown(void)
{
	cs_stop();
	cs.ready = false;
	cs_give_the_pin_back();
}

static bool
cs_calibrated(void)
{
	return cs.ready && cs_amplifiers[0].calibrated && cs_amplifiers[1].calibrated;
}

/*
 * On a panic's way out: into reset, whatever state they are in -- also in the middle of being set up. A transaction the
 * panic stopped on another CPU has the bus's pins: given back as it found them.
 */
static void
cs_quiesce(void)
{
	if (!cs.pin_taken || tlmm == 0) {
		return;
	}
	leaving = true;
	cs_hold_in_reset();
	if (in_transaction) {
		bus_give_back();
	}
	say("speaker: the kernel is on its way out: both amplifiers are held in reset\n");
}

/* ---- speaker_probe=N ------------------------------------------------------------------------------------------------------- */

#define CS_ASKED                1000u           /* how often each is asked who it is */

static void
cs_probe_thread(__unused void *parameter, __unused wait_result_t result)
{
	static const char *const sound[4] = { "the sound's bit clock", "the sound's word select", NULL, "the sound's data out" };
	const struct hakios_board *b = hakios_board();
	bool there = true;

	say("speaker: a look at the two CS35L41 (level %u); no output is switched on\n", probe_level);
	show_pin(PIN_SDA, "I2C data");
	show_pin(PIN_SCL, "I2C clock");
	show_pin(PIN_RESET, "the reset the two share");
	for (unsigned i = 0; i < 2; i++) {
		show_pin(b->speaker.interrupt[i], i == 0 ? "the top amplifier's interrupt" : "the bottom amplifier's interrupt");
	}
	for (unsigned i = 0; i < 4; i++) {
		if (sound[i] != NULL) {
			show_pin(b->speaker.sound_pin[i], sound[i]);
		}
	}
	if (probe_level >= 2) {
		cs_reset();
		for (unsigned i = 0; i < 2; i++) {
			const struct cs_amplifier *a = &cs_amplifiers[i];
			unsigned silent = 0, wrong = 0;
			uint64_t began = now_us();

			if (!cs_answers(a)) {
				there = false;
				continue;
			}
			for (unsigned n = 0; n < CS_ASKED; n++) {
				uint32_t id = 0;

				if (!cs_read(a, CS_DEVID, &id)) {
					silent++;
				} else if (id != CS_CHIP) {
					wrong++;
				}
			}
			say("speaker: the amplifier %#x asked %u times in %llu ms: %u wrong answers, %u times none\n", a->address, CS_ASKED,
			    (now_us() - began) / 1000, wrong, silent);
		}
		for (unsigned i = 0; probe_level >= 3 && there && i < 2; i++) {
			there = cs_load(&cs_amplifiers[i]);
		}
		cs_give_the_pin_back();         /* (reset again first: what was written is gone) */
	}
	say("speaker: done\n");
	thread_terminate(current_thread());
}

static void
cs_probe(void)
{
	uint32_t sound = 0;
	thread_t thread;

	if (PE_parse_boot_argn("sound", &sound, sizeof(sound)) && sound != 0) {
		/* with sound=N in the same run the look is not taken: the two would be on the bus at once, and this one resets the chips */
		say("speaker: speaker_probe=%u is not looked at in a run with sound=%u\n", probe_level, sound);
		return;
	}
	if (cs_wired() && kernel_thread_start(cs_probe_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

#endif /* HAKIOS_SPEAKER_CS35L41_H */