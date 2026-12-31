/*
 * What can be worked out of a Cirrus CS35L41 amplifier without one: its volume register, the records of its DSP's
 * firmware and tuning files and where in the DSP's memory each may go, the speaker's calibration, and the chip's fuses taken
 * apart. board/speaker_cs35l41.h drives the chip with it; workbench/cs35l41_test.c checks it on a host. Nothing of the
 * kernel's is included.
 *
 * From the 16.5 port of the Redmi K40, which has it from JopangJovan's Mi 10 (umi) port. The files' layouts are those of
 * Linux's wmfw.h and cs_dsp.c (Cirrus Logic): "WMFW" version 3 for a HALO core, "WMDR" version 1.
 */
#ifndef HAKIOS_CS35L41_CORE_H
#define HAKIOS_CS35L41_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline uint32_t
cs35l41_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* (the chip's registers, and its DSP's memory read through them, are big-endian on I2C) */
static inline uint32_t
cs35l41_be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* ---- the volume ---------------------------------------------------------------------------------------------- */

/*
 * AMP_DIG_VOL_CTRL: bits 13:3 a signed number of eighths of a dB, bits 2:0 the soft ramp (4: 4 ms). Only turned down here.
 * Codes under -102 dB are reserved, or the mute.
 */
#define CS35L41_BELOW_MOST      816u            /* -102 dB, in eighths of a dB */
#define CS35L41_VOLUME_FIELD    0x3fffu         /* what of the register is written */
#define CS35L41_VOLUME_MUTED    0x2004u
#define CS35L41_VOLUME_STEP     48u             /* 6 dB: the most the volume moves at once */

static inline uint32_t
cs35l41_volume_register(uint32_t below)
{
	if (below > CS35L41_BELOW_MOST) {
		below = CS35L41_BELOW_MOST;
	}
	return ((2048u - below) & 0x7ffu) << 3 | 4u;
}

/* what is asked for as the chip is given it: never at 0 dB itself, never under the lowest */
static inline uint32_t
cs35l41_volume_wanted(uint32_t below)
{
	return below == 0 ? 1 : below > CS35L41_BELOW_MOST ? CS35L41_BELOW_MOST : below;
}

/* the next step on the way from `now' to `wanted' */
static inline uint32_t
cs35l41_volume_next(uint32_t now, uint32_t wanted)
{
	if (now > wanted) {
		return now - wanted > CS35L41_VOLUME_STEP ? now - CS35L41_VOLUME_STEP : wanted;
	}
	return wanted - now > CS35L41_VOLUME_STEP ? now + CS35L41_VOLUME_STEP : wanted;
}

/* ---- the speaker's calibration --------------------------------------------------------------------------------- */

/*
 * What Android's calibration left for one speaker: its resistance, a little-endian 32-bit number and nothing else. One that
 * is not of a speaker (or no file) is 0; the protection is then given the default, and the caller plays quieter.
 */
#define CS35L41_RESISTANCE_LEAST        2000u
#define CS35L41_RESISTANCE_MOST         30000u
#define CS35L41_RESISTANCE_DEFAULT      8392u

static inline uint32_t
cs35l41_calibration(const uint8_t *file, uint64_t size)
{
	uint32_t resistance = file != NULL && size == 4 ? cs35l41_le32(file) : 0;

	return resistance >= CS35L41_RESISTANCE_LEAST && resistance <= CS35L41_RESISTANCE_MOST ? resistance : 0;
}

/* ---- the DSP's memory ------------------------------------------------------------------------------------------- */

/* the kinds of a file's records that go into memory */
#define CS35L41_XM              0x05u           /* data, a 24-bit word in four bytes */
#define CS35L41_YM              0x06u
#define CS35L41_PM_PACKED       0x10u           /* the program, five bytes for a word of it */
#define CS35L41_XM_PACKED       0x11u           /* data, four words in twelve bytes */
#define CS35L41_YM_PACKED       0x12u
#define CS35L41_XM_REGISTER     0x02800000u     /* where XM begins, for who reads words of it */

/*
 * Where `length' bytes at byte `at' of a memory are among the chip's registers. False for all that is not wholly inside that
 * memory: a file can so never write one of the amplifier's own registers.
 */
static inline bool
cs35l41_window(uint32_t type, uint64_t at, uint32_t length, uint32_t *reg)
{
	uint32_t base, limit;

	switch (type) {
	case CS35L41_PM_PACKED: base = 0x03800000; limit = 0x4fec; break;
	case CS35L41_XM_PACKED: base = 0x02000000; limit = 0x2ff4; break;
	case CS35L41_YM_PACKED: base = 0x02c00000; limit = 0x17f4; break;
	case CS35L41_XM: base = CS35L41_XM_REGISTER; limit = 0x3ff8; break;
	case CS35L41_YM: base = 0x03400000; limit = 0x1ff8; break;
	default: return false;
	}
	if ((type == CS35L41_PM_PACKED && length % 20 != 0) ||
	    ((type == CS35L41_XM_PACKED || type == CS35L41_YM_PACKED) && length % 12 != 0)) {
		return false;
	}
	if ((at & 3) != 0 || (length & 3) != 0 || length == 0 || at > limit || length > limit - at) {
		return false;
	}
	*reg = base + (uint32_t)at;
	return true;
}

/* a place given in the memory's words, as bytes */
static inline uint64_t
cs35l41_words(uint32_t type, uint32_t words)
{
	switch (type) {
	case CS35L41_PM_PACKED: return (uint64_t)words * 5;
	case CS35L41_XM_PACKED:
	case CS35L41_YM_PACKED: return ((uint64_t)words * 3) & ~3ull;
	default: return (uint64_t)words * 4;
	}
}

/* ---- the firmware's file ("WMFW") ---------------------------------------------------------------------------------- */

#define CS35L41_FIRMWARE_HEADER 40u
#define CS35L41_FIRMWARE_MOST   (128u * 1024)

struct cs35l41_record {
	uint32_t type, length;
	uint32_t reg;                   /* where it goes; 0: a description, nothing to write */
	const uint8_t *data;
};

/* a file for a HALO core (version 3, core 4) of a size that can be one */
static inline bool
cs35l41_firmware_header(const uint8_t *file, uint64_t size)
{
	return file != NULL && size >= CS35L41_FIRMWARE_HEADER && size <= CS35L41_FIRMWARE_MOST && file[0] == 'W' && file[1] == 'M' &&
	       file[2] == 'F' && file[3] == 'W' && cs35l41_le32(file + 4) == CS35L41_FIRMWARE_HEADER && file[10] == 4 && file[11] == 3;
}

/*
 * The record at *at (CS35L41_FIRMWARE_HEADER for the first), and *at moved to the next: 1, or 0 at the end, or -1 for one that
 * is cut short or would go where no memory is.
 */
static inline int
cs35l41_firmware_next(const uint8_t *file, uint64_t size, uint64_t *at, struct cs35l41_record *r)
{
	uint32_t head;

	if (*at >= size) {
		return 0;
	}
	if (size - *at < 8) {
		return -1;
	}
	head = cs35l41_le32(file + *at);
	r->type = head >> 24;
	r->length = cs35l41_le32(file + *at + 4);
	r->data = file + *at + 8;
	r->reg = 0;
	if (r->length > size - *at - 8) {
		return -1;
	}
	if (r->type != 0xf2 && r->type != 0xfe && r->type != 0xff &&    /* (its controls' descriptions, and text) */
	    !cs35l41_window(r->type, cs35l41_words(r->type, head & 0xffffff), r->length, &r->reg)) {
		return -1;
	}
	*at += 8 + (uint64_t)r->length;
	return 1;
}

/* ---- the tuning's file ("WMDR") -------------------------------------------------------------------------------------- */

#define CS35L41_TUNING_HEADER   16u
#define CS35L41_TUNING_MOST     (64u * 1024)
#define CS35L41_ALGORITHMS_MOST 16u

/* an algorithm of the firmware that runs: its number, and where its words of XM and YM begin */
struct cs35l41_algorithm { uint32_t id, xm, ym; };

static inline bool
cs35l41_tuning_header(const uint8_t *file, uint64_t size)
{
	return file != NULL && size >= CS35L41_TUNING_HEADER && size <= CS35L41_TUNING_MOST && file[0] == 'W' && file[1] == 'M' &&
	       file[2] == 'D' && file[3] == 'R' && cs35l41_le32(file + 4) == CS35L41_TUNING_HEADER && file[11] == 1;
}

/*
 * As cs35l41_firmware_next(), for a tuning file and the `count' algorithms of the firmware it is for; also -1 for a record of
 * an algorithm the firmware has not got.
 */
static inline int
cs35l41_tuning_next(const uint8_t *file, uint64_t size, const struct cs35l41_algorithm *algorithms, unsigned count, uint64_t *at,
    struct cs35l41_record *r)
{
	uint32_t offset, type, id;
	uint64_t next;

	if (*at >= size) {
		return 0;
	}
	if (size - *at < 20) {
		return -1;
	}
	offset = file[*at] | (uint32_t)file[*at + 1] << 8;
	type = file[*at + 2] | (uint32_t)file[*at + 3] << 8;
	id = cs35l41_le32(file + *at + 4);
	r->type = type;
	r->length = cs35l41_le32(file + *at + 16);
	r->data = file + *at + 20;
	r->reg = 0;
	if (r->length > size - *at - 20) {
		return -1;
	}
	next = (*at + 20 + r->length + 3) & ~3ull;
	if (next > size) {
		return -1;
	}
	if (type != 0xfc00 && type != 0xfe00 && type != 0xff00) {       /* (what the file says of itself, and text) */
		unsigned a = 0;
		uint32_t words;

		while (a < count && algorithms[a].id != id) {
			a++;
		}
		/* (data only: a tuning has no business in the program) */
		if (a == count || type == CS35L41_PM_PACKED) {
			return -1;
		}
		words = type == CS35L41_XM || type == CS35L41_XM_PACKED ? algorithms[a].xm : algorithms[a].ym;
		if (!cs35l41_window(type, cs35l41_words(type, words) + offset, r->length, &r->reg)) {
			return -1;
		}
	}
	*at = next;
	return 1;
}

/* ---- the chip's fuses, and its DSP's banks -------------------------------------------------------------------------------- */

#define CS35L41_FUSE_WORDS      32u

/* `size' bits of the fuses from bit `bit' on; false past their end */
static inline bool
cs35l41_fuses(const uint32_t words[CS35L41_FUSE_WORDS], unsigned bit, unsigned size, uint32_t *value)
{
	uint64_t pair;

	if (size == 0 || size > 32 || bit > 32 * CS35L41_FUSE_WORDS - size) {
		return false;
	}
	pair = words[bit / 32];
	if (bit % 32 + size > 32) {
		pair |= (uint64_t)words[bit / 32 + 1] << 32;
	}
	*value = (uint32_t)(pair >> (bit % 32) & ((1ull << size) - 1));
	return true;
}

/*
 * Where the fuses' fields go, from the file darwin/tools/cs35l41_trims.py makes: "CS41TRM1", how many fields the first and the
 * second table have (16 bits each), then eight bytes a field: its register, its lowest bit, its size, two zeros. The tables are
 * Linux's under its licence, so they are given to the kernel as a file and never compiled into it.
 */
struct cs35l41_trim { uint32_t reg; uint8_t shift, size; };

static inline struct cs35l41_trim
cs35l41_trim_at(const uint8_t *fields, unsigned i)
{
	const uint8_t *p = fields + 8 * i;

	return (struct cs35l41_trim){ cs35l41_le32(p), p[4], p[5] };
}

/*
 * The fields of the chip's layout `id' (as its CS_OTPID says it) in FIELDS, and how many; 0 when the file is none, when it has
 * a field that cannot be one, or that would go to a register which switches an output or its clock (0x2014, 0x2024, 0x6000).
 */
static inline unsigned
cs35l41_trims(const uint8_t *file, uint64_t size, uint32_t id, const uint8_t **fields)
{
	static const char magic[8] = { 'C', 'S', '4', '1', 'T', 'R', 'M', '1' };
	unsigned first, second, count, bits = 80;

	if (file == NULL || size < 12 || (id != 1 && id != 8 && id != 2 && id != 6)) {
		return 0;
	}
	for (unsigned i = 0; i < sizeof(magic); i++) {
		if (file[i] != (uint8_t)magic[i]) {
			return 0;
		}
	}
	first = file[8] | (unsigned)file[9] << 8;
	second = file[10] | (unsigned)file[11] << 8;
	if (size != 12 + 8ull * (first + second)) {
		return 0;
	}
	*fields = file + 12 + (id == 1 || id == 8 ? 0 : 8 * first);
	count = id == 1 || id == 8 ? first : second;
	for (unsigned i = 0; i < count; i++) {
		struct cs35l41_trim t = cs35l41_trim_at(*fields, i);

		if (t.size == 0 || t.shift > 31 || t.size > 32 - t.shift || (t.reg & 3) != 0 || t.reg == 0x2014 || t.reg == 0x2024 ||
		    t.reg == 0x6000 || (bits += t.size) > 32 * CS35L41_FUSE_WORDS) {
			return 0;
		}
	}
	return count;
}

/* a bit for each bank of a memory of `size' in banks of `bank'; 0 for what cannot be a memory's */
static inline uint32_t
cs35l41_banks(uint32_t size, uint32_t bank)
{
	return bank == 0 || size % bank != 0 || size / bank == 0 || size / bank > 31 ? 0 : (1u << (size / bank)) - 1;
}

#endif /* HAKIOS_CS35L41_CORE_H */