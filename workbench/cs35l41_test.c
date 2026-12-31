/*
 * Host tests of what board/cs35l41_core.h works out of a CS35L41 without one: the volume register and its steps, the places
 * a firmware's and a tuning's records may go to and those they may not, files cut short, the speaker's calibration, the fuses.
 * The files are made up here. workbench/run.sh builds this against the kernel's own headers.
 */
#include <stdio.h>
#include <string.h>

#include "board/cs35l41_core.h"
#include "board/cs35l41_otp.h"

static int failures, checks;

#define CHECK(cond, ...) do { \
	checks++; \
	if (!(cond)) { \
		failures++; \
		printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
		printf(__VA_ARGS__); \
		printf("\n"); \
	} \
} while (0)

static void
the_volume_register(void)
{
	/* bits 13:3: eighths of a dB, two's complement of 11 bits; the ramp's 4 under them */
	CHECK(cs35l41_volume_register(0) == 0x0004, "0 dB: %#x", cs35l41_volume_register(0));
	CHECK(cs35l41_volume_register(1) == 0x3ffc, "-0.125 dB: %#x", cs35l41_volume_register(1));
	CHECK(cs35l41_volume_register(96) == (0x7a0 << 3 | 4), "-12 dB: %#x", cs35l41_volume_register(96));
	CHECK(cs35l41_volume_register(320) == (0x6c0 << 3 | 4), "-40 dB: %#x", cs35l41_volume_register(320));
	CHECK(cs35l41_volume_register(816) == (0x4d0 << 3 | 4), "-102 dB: %#x", cs35l41_volume_register(816));
	CHECK(cs35l41_volume_register(817) == cs35l41_volume_register(816) && cs35l41_volume_register(~0u) == cs35l41_volume_register(816),
	    "no code past the lowest (they are the mute's and reserved)");
	for (uint32_t below = 0; below <= 1000; below++) {
		const uint32_t code = cs35l41_volume_register(below) >> 3;
		const int eighths = code & 0x400 ? (int)code - 0x800 : (int)code;

		CHECK(eighths <= 0 && eighths == -(int)(below > 816 ? 816 : below), "%u eighths under: %d", below, eighths);
		CHECK((cs35l41_volume_register(below) & ~CS35L41_VOLUME_FIELD) == 0, "inside the register's field: %#x", cs35l41_volume_register(below));
	}
	CHECK(cs35l41_volume_wanted(0) == 1 && cs35l41_volume_wanted(1) == 1, "0 dB is never asked of the chip");
	CHECK(cs35l41_volume_wanted(240) == 240 && cs35l41_volume_wanted(960) == 816 && cs35l41_volume_wanted(0xfffffff8u) == 816,
	    "nor less than its lowest");
}

static void
the_volume_moves_six_decibels_at_most(void)
{
	static const uint32_t ways[][2] = { { 320, 96 }, { 96, 320 }, { 320, 1 }, { 1, 816 }, { 320, 320 }, { 320, 319 }, { 100, 148 }, { 100, 149 } };

	for (unsigned i = 0; i < sizeof(ways) / sizeof(ways[0]); i++) {
		uint32_t now = ways[i][0], steps = 0;

		while (now != ways[i][1] && steps < 100) {
			const uint32_t next = cs35l41_volume_next(now, ways[i][1]);

			CHECK((next > now ? next - now : now - next) <= 48 && next != now, "%u to %u on the way to %u", now, next, ways[i][1]);
			CHECK((next >= now) == (ways[i][1] >= now), "towards it: %u to %u", now, next);
			now = next;
			steps++;
		}
		CHECK(now == ways[i][1], "it gets there: %u, not %u", now, ways[i][1]);
	}
}

static void
a_place_in_the_dsps_memory(void)
{
	uint32_t reg = 0;

	CHECK(cs35l41_window(CS35L41_XM, 0, 4, &reg) && reg == 0x02800000, "XM: %#x", reg);
	CHECK(cs35l41_window(CS35L41_YM, 8, 4, &reg) && reg == 0x03400008, "YM: %#x", reg);
	CHECK(cs35l41_window(CS35L41_PM_PACKED, 20, 20, &reg) && reg == 0x03800014, "the program: %#x", reg);
	CHECK(cs35l41_window(CS35L41_XM_PACKED, 12, 12, &reg) && reg == 0x0200000c, "XM packed: %#x", reg);
	CHECK(cs35l41_window(CS35L41_YM_PACKED, 0, 24, &reg) && reg == 0x02c00000, "YM packed: %#x", reg);
	/* to the last byte and no further */
	CHECK(cs35l41_window(CS35L41_XM, 0x3ff4, 4, &reg) && reg == 0x02803ff4, "XM's last word: %#x", reg);
	CHECK(!cs35l41_window(CS35L41_XM, 0x3ff8, 4, &reg) && !cs35l41_window(CS35L41_XM, 0x3ff4, 8, &reg), "past XM's end");
	CHECK(!cs35l41_window(CS35L41_XM, 0, 0x3ffc, &reg) && cs35l41_window(CS35L41_XM, 0, 0x3ff8, &reg), "longer than XM");
	CHECK(!cs35l41_window(CS35L41_XM, ~0ull - 3, 4, &reg) && !cs35l41_window(CS35L41_XM, 0x100000000ull, 4, &reg), "a place that would wrap");
	CHECK(!cs35l41_window(CS35L41_XM, 4, 0xfffffffcu, &reg), "a length that would wrap");
	CHECK(!cs35l41_window(CS35L41_XM, 2, 4, &reg) && !cs35l41_window(CS35L41_XM, 0, 6, &reg) && !cs35l41_window(CS35L41_XM, 0, 0, &reg),
	    "whole registers only, and at least one");
	CHECK(!cs35l41_window(CS35L41_PM_PACKED, 0, 16, &reg) && !cs35l41_window(CS35L41_XM_PACKED, 0, 16, &reg), "whole packed words only");
	/* no kind of record reaches the amplifier's own registers */
	for (uint32_t type = 0; type < 256; type++) {
		reg = 0;
		CHECK(!cs35l41_window(type, 0, 60, &reg) || reg >= 0x02000000, "type %#x: %#x", type, reg);
	}
	/* a place given in the memory's words: five bytes, three (from a register's start), four */
	CHECK(cs35l41_words(CS35L41_PM_PACKED, 8) == 40 && cs35l41_words(CS35L41_XM_PACKED, 5) == 12 && cs35l41_words(CS35L41_YM_PACKED, 4) == 12 &&
	    cs35l41_words(CS35L41_XM, 7) == 28 && cs35l41_words(CS35L41_YM, 0xffffff) == 0x3fffffcull, "words as bytes");
}

static uint8_t file[4096];
static uint32_t length;

static void
put32(uint32_t value)
{
	for (unsigned i = 0; i < 4; i++) {
		file[length++] = (uint8_t)(value >> (8 * i));
	}
}

static void
firmware_file(void)
{
	memset(file, 0, sizeof(file));
	length = 0;
	memcpy(file, "WMFW", 4);
	length = 4;
	put32(40);
	file[10] = 4;                           /* a HALO core ... */
	file[11] = 3;                           /* ... and its files' version */
	length = 40;
}

static void
firmware_record(uint32_t type, uint32_t words, uint32_t bytes)
{
	put32(type << 24 | words);
	put32(bytes);
	for (uint32_t i = 0; i < bytes; i++) {
		file[length++] = (uint8_t)(0x40 + i);
	}
}

/* how many records go into memory; -1: refused */
static int
firmware_pieces(uint64_t size)
{
	uint64_t at = CS35L41_FIRMWARE_HEADER;
	struct cs35l41_record r;
	int more, pieces = 0;

	while ((more = cs35l41_firmware_next(file, size, &at, &r)) > 0) {
		pieces += r.reg != 0;
	}
	return more < 0 ? -1 : pieces;
}

static void
a_firmware_gone_through(void)
{
	uint64_t at = CS35L41_FIRMWARE_HEADER;
	struct cs35l41_record r;

	firmware_file();
	firmware_record(0xfe, 0, 7);            /* its name: text, of any length */
	firmware_record(CS35L41_PM_PACKED, 4, 20);
	firmware_record(CS35L41_XM, 10, 8);
	firmware_record(0xf2, 0, 13);
	CHECK(cs35l41_firmware_header(file, length), "a header");
	CHECK(cs35l41_firmware_next(file, length, &at, &r) == 1 && r.reg == 0 && r.type == 0xfe, "a text is nobody's memory");
	CHECK(cs35l41_firmware_next(file, length, &at, &r) == 1 && r.reg == 0x03800014 && r.length == 20 && r.data[0] == 0x40, "the program at %#x", r.reg);
	CHECK(cs35l41_firmware_next(file, length, &at, &r) == 1 && r.reg == 0x02800028 && r.length == 8, "data at %#x", r.reg);
	CHECK(cs35l41_firmware_next(file, length, &at, &r) == 1 && r.reg == 0, "its controls' descriptions");
	CHECK(cs35l41_firmware_next(file, length, &at, &r) == 0, "and the end");
	CHECK(firmware_pieces(length) == 2, "two of the four go into memory");
	/* cut short anywhere but between two records */
	for (uint64_t size = CS35L41_FIRMWARE_HEADER + 1; size < length; size++) {
		const bool between = size == 40 + 15 || size == 40 + 15 + 28 || size == 40 + 15 + 28 + 16;

		CHECK((firmware_pieces(size) < 0) == !between, "cut to %llu bytes: %d", (unsigned long long)size, firmware_pieces(size));
	}
	/* a length that would wrap a 32-bit sum */
	firmware_file();
	put32((uint32_t)CS35L41_XM << 24);
	put32(0xfffffff8u);
	length += 64;
	CHECK(firmware_pieces(length) == -1, "a record of four gigabytes");
	firmware_file();
	firmware_record(CS35L41_XM, 0xffffff, 8);
	CHECK(firmware_pieces(length) == -1, "data past its memory's end");
	firmware_file();
	firmware_record(0x03, 0, 8);
	CHECK(firmware_pieces(length) == -1, "a record of a kind not known");
}

static void
a_firmware_of_another_kind(void)
{
	firmware_file();
	CHECK(!cs35l41_firmware_header(NULL, 100) && !cs35l41_firmware_header(file, 39) && cs35l41_firmware_header(file, 40), "its least size");
	CHECK(!cs35l41_firmware_header(file, 128 * 1024 + 1), "and its most");
	file[10] = 3;
	CHECK(!cs35l41_firmware_header(file, 40), "another core's");
	file[10] = 4;
	file[11] = 2;
	CHECK(!cs35l41_firmware_header(file, 40), "another version's");
	file[11] = 3;
	file[4] = 44;
	CHECK(!cs35l41_firmware_header(file, 40), "another header's");
	file[4] = 40;
	file[3] = 'X';
	CHECK(!cs35l41_firmware_header(file, 40), "another file");
}

static void
tuning_file(void)
{
	memset(file, 0, sizeof(file));
	memcpy(file, "WMDR", 4);
	length = 4;
	put32(16);
	file[11] = 1;
	length = 16;
}

static void
tuning_record(uint32_t type, uint32_t offset, uint32_t id, uint32_t bytes)
{
	put32(type << 16 | offset);
	put32(id);
	put32(0);
	put32(0);
	put32(bytes);
	length += bytes;
	length = (length + 3) & ~3u;
}

static const struct cs35l41_algorithm algorithms[] = { { 0x400a4, 0, 0 }, { 0xcd, 100, 10 } };

static int
tuning_pieces(uint64_t size)
{
	uint64_t at = CS35L41_TUNING_HEADER;
	struct cs35l41_record r;
	int more, pieces = 0;

	while ((more = cs35l41_tuning_next(file, size, algorithms, 2, &at, &r)) > 0) {
		pieces += r.reg != 0;
	}
	return more < 0 ? -1 : pieces;
}

static void
a_tuning_gone_through(void)
{
	uint64_t at = CS35L41_TUNING_HEADER;
	struct cs35l41_record r;

	tuning_file();
	tuning_record(0xfe00, 0, 0, 5);
	tuning_record(CS35L41_XM, 16, 0xcd, 8);
	tuning_record(CS35L41_YM, 0, 0xcd, 4);
	tuning_record(CS35L41_XM_PACKED, 12, 0xcd, 12);
	CHECK(cs35l41_tuning_header(file, length), "a header");
	CHECK(cs35l41_tuning_next(file, length, algorithms, 2, &at, &r) == 1 && r.reg == 0, "a text");
	CHECK((at & 3) == 0, "the next begins at a multiple of four: %llu", (unsigned long long)at);
	CHECK(cs35l41_tuning_next(file, length, algorithms, 2, &at, &r) == 1 && r.reg == 0x02800000 + 400 + 16 && r.length == 8,
	    "in XM, from its algorithm's words on: %#x", r.reg);
	CHECK(cs35l41_tuning_next(file, length, algorithms, 2, &at, &r) == 1 && r.reg == 0x03400000 + 40, "in YM: %#x", r.reg);
	CHECK(cs35l41_tuning_next(file, length, algorithms, 2, &at, &r) == 1 && r.reg == 0x02000000 + 300 + 12, "packed: %#x", r.reg);
	CHECK(cs35l41_tuning_next(file, length, algorithms, 2, &at, &r) == 0 && tuning_pieces(length) == 3, "and the end");
	CHECK(tuning_pieces(length - 1) == -1 && tuning_pieces(16 + 19) == -1, "cut short");
	CHECK(!cs35l41_tuning_header(file, 15) && !cs35l41_tuning_header(file, 64 * 1024 + 1) && !cs35l41_tuning_header(NULL, 100), "its sizes");
	file[11] = 2;
	CHECK(!cs35l41_tuning_header(file, length), "another version's");
	tuning_file();
	tuning_record(CS35L41_XM, 0, 0xce, 4);
	CHECK(tuning_pieces(length) == -1, "for an algorithm the firmware has not got");
	tuning_file();
	tuning_record(CS35L41_XM, 0x3ffc, 0xcd, 4);
	CHECK(tuning_pieces(length) == -1, "past its memory's end");
	tuning_file();
	tuning_record(CS35L41_PM_PACKED, 0, 0xcd, 20);
	CHECK(tuning_pieces(length) == -1, "into the program");
	tuning_file();
	tuning_record(CS35L41_XM, 0, 0xcd, 4);
	file[16 + 16] = file[16 + 17] = file[16 + 18] = file[16 + 19] = 0xff;
	CHECK(tuning_pieces(length) == -1, "a length that would wrap");
}

static void
the_speakers_calibration(void)
{
	static const uint8_t good[] = { 0x40, 0x1f, 0, 0 }, least[] = { 0xd0, 0x07, 0, 0 }, under[] = { 0xcf, 0x07, 0, 0 };
	static const uint8_t most[] = { 0x30, 0x75, 0, 0 }, over[] = { 0x31, 0x75, 0, 0 }, wide[] = { 0x40, 0x1f, 1, 0, 0 };

	CHECK(cs35l41_calibration(good, 4) == 8000, "a speaker's: %u", cs35l41_calibration(good, 4));
	CHECK(cs35l41_calibration(least, 4) == 2000 && cs35l41_calibration(under, 4) == 0, "the least");
	CHECK(cs35l41_calibration(most, 4) == 30000 && cs35l41_calibration(over, 4) == 0, "the most");
	CHECK(cs35l41_calibration(NULL, 4) == 0 && cs35l41_calibration(NULL, 0) == 0, "no file");
	CHECK(cs35l41_calibration(good, 3) == 0 && cs35l41_calibration(wide, 5) == 0, "a file of another size");
	CHECK(cs35l41_calibration(wide, 4) == 0, "a number of another speaker's altogether");
	CHECK(CS35L41_RESISTANCE_DEFAULT > CS35L41_RESISTANCE_LEAST && CS35L41_RESISTANCE_DEFAULT < CS35L41_RESISTANCE_MOST, "the default is a speaker's");
}

static void
the_fuses_taken_apart(void)
{
	uint32_t words[32] = { 0 }, value = 0;

	words[2] = 0xabcd0000;
	words[3] = 0x00000012;
	words[31] = 0x80000000;
	CHECK(cs35l41_fuses(words, 80, 4, &value) && value == 0xd, "four bits: %#x", value);
	CHECK(cs35l41_fuses(words, 92, 12, &value) && value == 0x12a, "across two words: %#x", value);
	CHECK(cs35l41_fuses(words, 64, 32, &value) && value == 0xabcd0000, "a whole word: %#x", value);
	CHECK(cs35l41_fuses(words, 1023, 1, &value) && value == 1, "the last bit: %#x", value);
	CHECK(!cs35l41_fuses(words, 1023, 2, &value) && !cs35l41_fuses(words, 1024, 1, &value) && !cs35l41_fuses(words, ~0u, 4, &value), "past their end");
	CHECK(!cs35l41_fuses(words, 0, 0, &value) && !cs35l41_fuses(words, 0, 33, &value), "a size that is none");
}

/* each layout's fields fit their registers and, from bit 80 on, the fuses; none goes to a register the driver sets itself */
static void
the_trims_fit(void)
{
	static const struct { const struct cs35l41_trim *map; unsigned count; } maps[] = {
		{ cs35l41_trims_1, sizeof(cs35l41_trims_1) / sizeof(cs35l41_trims_1[0]) },
		{ cs35l41_trims_2, sizeof(cs35l41_trims_2) / sizeof(cs35l41_trims_2[0]) },
	};

	for (unsigned m = 0; m < 2; m++) {
		unsigned bits = 80;

		CHECK(maps[m].count > 80, "layout %u has %u fields", m, maps[m].count);
		for (unsigned i = 0; i < maps[m].count; i++) {
			const struct cs35l41_trim *t = &maps[m].map[i];

			CHECK(t->size != 0 && t->shift + t->size <= 32 && (t->reg & 3) == 0, "layout %u, field %u: %#x %u %u", m, i, t->reg, t->shift, t->size);
			CHECK(t->reg != 0x2014 && t->reg != 0x2024 && t->reg != 0x6000, "layout %u, field %u: the output's own register %#x", m, i, t->reg);
			bits += t->size;
		}
		CHECK(bits <= 1024, "layout %u: %u bits", m, bits);
	}
}

/* the file the driver reads them from: whole and right, or nothing at all */
static void
the_trims_as_a_file(void)
{
	static uint8_t file[12 + 8 * 512];
	const unsigned first = sizeof(cs35l41_trims_1) / sizeof(cs35l41_trims_1[0]), second = sizeof(cs35l41_trims_2) / sizeof(cs35l41_trims_2[0]);
	const uint64_t size = 12 + 8 * (first + second);
	const uint8_t *fields = NULL;
	uint8_t *p = file + 12;

	memcpy(file, "CS41TRM1", 8);
	file[8] = first & 0xff, file[9] = first >> 8, file[10] = second & 0xff, file[11] = second >> 8;
	for (unsigned i = 0; i < first + second; i++, p += 8) {
		const struct cs35l41_trim *t = i < first ? &cs35l41_trims_1[i] : &cs35l41_trims_2[i - first];

		p[0] = t->reg & 0xff, p[1] = t->reg >> 8 & 0xff, p[2] = t->reg >> 16 & 0xff, p[3] = t->reg >> 24;
		p[4] = t->shift, p[5] = t->size;
	}
	CHECK(cs35l41_trims(file, size, 1, &fields) == first && fields == file + 12 && cs35l41_trims(file, size, 8, &fields) == first, "the first");
	CHECK(cs35l41_trims(file, size, 2, &fields) == second && fields == file + 12 + 8 * first && cs35l41_trims(file, size, 6, &fields) == second, "the second");
	for (unsigned i = 0; i < second; i++) {
		struct cs35l41_trim t = cs35l41_trim_at(fields, i);

		CHECK(t.reg == cs35l41_trims_2[i].reg && t.shift == cs35l41_trims_2[i].shift && t.size == cs35l41_trims_2[i].size, "field %u", i);
	}
	CHECK(!cs35l41_trims(NULL, size, 1, &fields) && !cs35l41_trims(file, size, 5, &fields) && !cs35l41_trims(file, size, 0, &fields), "no file, no such layout");
	CHECK(!cs35l41_trims(file, size - 8, 1, &fields) && !cs35l41_trims(file, size + 1, 1, &fields) && !cs35l41_trims(file, 11, 1, &fields), "cut short, or longer");
	static const struct { uint32_t reg; uint8_t shift, size; } bad[] = {
		{ 0x2030, 0, 0 }, { 0x2030, 1, 32 }, { 0x2030, 32, 1 }, { 0x2030, 255, 2 }, { 0x2031, 0, 4 }, { 0x2014, 0, 1 }, { 0x2024, 0, 1 }, { 0x6000, 0, 1 },
	};
	p = file + 12 + 8 * 40;
	uint8_t kept[8];
	memcpy(kept, p, 8);
	for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		p[0] = bad[i].reg & 0xff, p[1] = bad[i].reg >> 8 & 0xff, p[4] = bad[i].shift, p[5] = bad[i].size;
		CHECK(!cs35l41_trims(file, size, 1, &fields) && cs35l41_trims(file, size, 2, &fields) == second, "a field that is none: %u", i);
	}
	memcpy(p, kept, 8);
	file[7] = '2';
	CHECK(!cs35l41_trims(file, size, 1, &fields), "another kind of file");
}

static void
a_memorys_banks(void)
{
	CHECK(cs35l41_banks(4096, 1024) == 0xf && cs35l41_banks(1024, 1024) == 1 && cs35l41_banks(31 * 8, 8) == 0x7fffffff, "a bit for each");
	CHECK(cs35l41_banks(4096, 0) == 0 && cs35l41_banks(0, 1024) == 0 && cs35l41_banks(4097, 1024) == 0 && cs35l41_banks(32 * 8, 8) == 0,
	    "none for what is no memory");
}

int
main(int argc, char **argv)
{
	if (argc < 2) {
		puts("all");
		return 0;
	}
	(void)argv;
	the_volume_register();
	the_volume_moves_six_decibels_at_most();
	a_place_in_the_dsps_memory();
	a_firmware_gone_through();
	a_firmware_of_another_kind();
	a_tuning_gone_through();
	the_speakers_calibration();
	the_fuses_taken_apart();
	the_trims_fit();
	the_trims_as_a_file();
	a_memorys_banks();
	fprintf(stderr, "cs35l41_test: %d checks, %d failed\n", checks, failures);
	return failures != 0;
}