/*
 * The K40's four camera modules (board/alioth_camera_parts.h): each row against the phone's wiring, supplies and power
 * sequences as the tests have them (alioth_modules.h), and each module's file taken by its own row and by no other. No
 * firmware, no device, no kernel: the files are made up.
 */
#include <stdio.h>
#include <string.h>
#include "board/alioth_camera_parts.h"
#include "alioth_modules.h"

static unsigned checks, failures;
#define CHECK(expr, ...) do { checks++; if (!(expr)) { failures++; fprintf(stderr, "line %u: %s: ", (unsigned)__LINE__, #expr); \
	fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static void
poke(size_t at, uint32_t v)
{
	for (unsigned i = 0; i < 4; i++) {
		table[at + i] = (uint8_t)(v >> 8 * i);
	}
}

/* the file with one word changed is refused; the word goes back */
static void
refused(const struct alioth_cam_part *part, size_t at, uint32_t v, const char *why)
{
	uint32_t was = alioth_cam_u32(table + at);

	poke(at, v);
	CHECK(!alioth_cam_part_table(part, table, table_at), "%s: %s taken", part->at.chip, why);
	poke(at, was);
}

/* where a block's first entry is */
static size_t
find(const char *name)
{
	char want[8] = { 0 };

	memcpy(want, name, strlen(name));
	for (size_t at = 40; at + 12 <= table_at; at += 4) {
		if (!memcmp(table + at, want, 8)) {
			return at + 12;
		}
	}
	fprintf(stderr, "no block %s\n", name);
	return 0;
}

static void
row(unsigned n)
{
	const struct alioth_cam_part *p = &alioth_cam_parts[n];
	const struct module *m = &modules[n];

	CHECK(!strcmp(p->at.chip, m->chip) && !strcmp(p->tab, m->tab), "row %u is %s", n, p->at.chip);
	CHECK(p->at.address == m->slave && p->at.reg == m->id_at && p->at.id == m->id, "%s: who it is", m->chip);
	CHECK(p->at.sda == m->sda && p->at.scl == m->sda + 1 && p->at.reset == m->reset && p->at.mclk == m->clock && p->at.pin == 94 + m->clock,
	    "%s: its pins", m->chip);
	CHECK(p->at.phy == m->phy && p->at.lanes == m->lanes && alioth_cam_lanes(p) == (m->lanes == 4 ? 0x3210u : 0x10u), "%s: its receiver", m->chip);
	for (unsigned i = 0; i < 4; i++) {
		const struct alioth_cam_supply *s = &p->supply[i];
		unsigned k;

		for (k = 0; k < 4 && !(m->supply[k].mv == s->mv && m->supply[k].ldo == s->base && m->supply[k].kind == s->kind); k++) { }
		CHECK(k < 4 && (!s->rail ? !m->supply[k].rail : m->supply[k].rail && !strcmp(s->rail, m->supply[k].rail)), "%s: supply %u", m->chip, i);
		CHECK(s->keep == (s->rail && !strcmp(s->rail, "ldoc2")), "%s: whose supply %u is", m->chip, i);
		CHECK(!s->rail || s->spmi == 0x440u + (unsigned)(s->rail[4] - '0') - 1, "%s: where supply %u is seen", m->chip, i);
	}
	for (unsigned way = 0; way < 2; way++) {
		const struct step *s = way ? m->down : m->up;
		const struct alioth_cam_step *mine = way ? p->down : p->up;
		unsigned count = way ? p->downs : p->ups, k;

		for (k = 0; s[k].kind != 0xff; k++) {
			CHECK(k < count && mine[k].kind == s[k].kind && mine[k].wait == s[k].ms * 1000 &&
			    mine[k].value == (s[k].on ? s[k].kind ? 1 : 19200 : 0), "%s: %s step %u", m->chip, way ? "down" : "up", k);
		}
		CHECK(k == count, "%s: %u steps %s", m->chip, count, way ? "down" : "up");
	}
}

static void
file(unsigned n)
{
	const struct alioth_cam_part *part = &alioth_cam_parts[n];
	const struct module *m = &modules[n];

	make_table(m);
	CHECK(alioth_cam_part_table(part, table, table_at) && alioth_cam_table_valid(part, table, table_at), "%s: its own file refused", m->chip);
	/* no module passes for another: two of them answer to the same address, and two have the same way of writing */
	for (unsigned other = 0; other < 4; other++) {
		CHECK(other == n || (!alioth_cam_part_table(&alioth_cam_parts[other], table, table_at) &&
		    !alioth_cam_table_valid(&alioth_cam_parts[other], table, table_at)), "%s's file taken for %s's", m->chip, modules[other].chip);
	}
	for (size_t k = 0; k < table_at; k++) {
		CHECK(!alioth_cam_part_table(part, table, k), "%s: taken at %zu bytes", m->chip, k);
	}
	CHECK(!alioth_cam_part_table(part, table, table_at + 1) && !alioth_cam_part_table(part, NULL, table_at) &&
	    !alioth_cam_part_table(part, table, UINT64_MAX), "%s: a wrong length", m->chip);
	/* who it is, and its power sequences: not one bit may differ */
	size_t up = find("pwrup") - 12, tables = find("res0") - 12;

	for (size_t k = 0; k < tables; k++) {
		if (k >= 36 && k < up && !(k >= 56 && k < 64)) {
			continue;               /* (the modes' sizes and rates: below, against their registers) */
		}
		table[k] ^= 1;
		CHECK(!alioth_cam_part_table(part, table, table_at), "%s: byte %zu changed", m->chip, k);
		table[k] ^= 1;
	}
	refused(part, 40, m->width + 4, "a width its registers do not say");
	refused(part, 44, m->height + 2, "a height its registers do not say");
	refused(part, 40 + 32, m->line + 1, "a line its registers do not say");
	refused(part, 40 + 36, m->frame + 1, "a frame its registers do not say");
	refused(part, 40 + 40, 0, "no rate");
	refused(part, 40 + 44, 0x2c, "another format");

	size_t on = find("on"), off = find("off"), hold = find("holdon"), init = find("init"), res = find("res0");

	refused(part, on, 0x0100 | (m->stream ^ 1) << 16, "a start that is no start");
	refused(part, off, 0x0100 | m->stream << 16, "a stop that starts");
	refused(part, hold, 0x0104 | (m->hold ^ (m->data_bytes == 2 ? 0x100 : 1)) << 16, "another hold");
	refused(part, on, 0x0102 | m->stream << 16, "a start somewhere else");
	refused(part, init, 0x0100 | (m->data_bytes == 2 ? 0x100 : 1) << 16, "a start in the initialisation");
	refused(part, res, 0x0100 | (m->data_bytes == 2 ? 0x100 : 1) << 16, "a start in a mode");
	refused(part, init, 0x0104, "a hold in the initialisation");
	refused(part, init + 4, 0x10000 | 2 | m->data_bytes << 8, "an operation that is no write");
	refused(part, init + 4, 2 | (3 - m->data_bytes) << 8, "the other module's way of writing");
	refused(part, init + 8, 100001, "a wait of more than a tenth of a second");
	if (m->data_bytes == 1) {
		refused(part, res, 0x0112 | 8 << 16, "another depth");
		refused(part, res + 24, 0x0114 | (4 - m->lanes) << 16, "another number of lanes");
		refused(part, init, 0x3100 | 0x140 << 16, "a byte of nine bits");
	} else {
		refused(part, res + 12, 0x0114 | 0x100 << 16, "another number of lanes");
		refused(part, init, 0x00ff | 1 << 16, "a start as the second of two bytes");
		/* the same register through the pages */
		uint32_t was[3];

		for (unsigned k = 0; k < 3; k++) {
			was[k] = alioth_cam_u32(table + init + 12 * k);
		}
		poke(init, 0x6028 | 0x4000u << 16);
		poke(init + 12, 0x602a | 0x0100 << 16);
		poke(init + 24, 0x6f12 | 0x0100 << 16);
		CHECK(!alioth_cam_part_table(part, table, table_at), "%s: a start through the pages", m->chip);
		poke(init, 0x6028 | 0x2000u << 16);
		CHECK(alioth_cam_part_table(part, table, table_at), "%s: memory taken for a register", m->chip);
		for (unsigned k = 0; k < 3; k++) {
			poke(init + 12 * k, was[k]);
		}
	}
	/* only the macro module's tables say stop themselves */
	uint32_t was = alioth_cam_u32(table + init);

	poke(init, 0x0100);
	CHECK(alioth_cam_part_table(part, table, table_at) == (n == 3), "%s: a stop in the initialisation", m->chip);
	poke(init, was);
	CHECK(alioth_cam_part_table(part, table, table_at), "%s: the file is not as it was", m->chip);
}

/* the main module's own check and the one the rows have say the same of its file, whatever byte of it is changed */
static void
two_checks(void)
{
	const struct alioth_cam_part *part = &alioth_cam_parts[0];

	make_table(&modules[0]);
	for (size_t k = 0; k < table_at; k++) {
		for (unsigned bit = 0; bit < 8; bit++) {
			table[k] ^= 1u << bit;
			CHECK(alioth_imx582_table_valid(table, table_at) == alioth_cam_part_table(part, table, table_at), "byte %zu bit %u", k, bit);
			table[k] ^= 1u << bit;
		}
	}
}

static void
pictures(void)
{
	for (unsigned n = 0; n < 4; n++) {
		const struct alioth_cam_part *p = &alioth_cam_parts[n];
		const struct module *m = &modules[n];
#define TAKEN(w, h, l, s, c, f) alioth_cam_part_mode(p, w, h, l, s, c, f)
		CHECK(TAKEN(m->width, m->height, m->lanes, m->settle, m->clock_hz, m->fps_milli), "%s: its picture", m->chip);
		CHECK(!TAKEN(m->width, m->height, m->lanes, m->settle, m->clock_hz, 2 * m->fps_milli), "%s: twice the rate", m->chip);
		CHECK(!TAKEN(m->width / 2, m->height / 2, m->lanes, m->settle, m->clock_hz, m->fps_milli), "%s: another size", m->chip);
		CHECK(!TAKEN(m->width, m->height, 6 - m->lanes, m->settle, m->clock_hz, m->fps_milli), "%s: another receiver", m->chip);
		CHECK(!TAKEN(m->width, m->height, m->lanes, 0, m->clock_hz, m->fps_milli), "%s: no settle count", m->chip);
		CHECK(!TAKEN(m->width, m->height, m->lanes, m->settle, 1100000000, m->fps_milli), "%s: faster than its lanes", m->chip);
		CHECK(!TAKEN(m->width, m->height, m->lanes, m->settle, 100000000, m->fps_milli), "%s: slower than its pixels", m->chip);
	}
}

int
main(void)
{
	CHECK(AC_PARTS == 4, "modules");
	for (unsigned n = 0; n < 4; n++) {
		row(n);
		file(n);
	}
	two_checks();
	pictures();
	printf("alioth_camera_parts_test: %u checks, %u failed\n", checks, failures);
	return failures != 0;
}
