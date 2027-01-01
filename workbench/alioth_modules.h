/*
 * The K40's four camera modules for the tests, and a file for each as the driver reads it (RWCTAB02), made up here: the
 * wiring, the supplies and the power sequences are the phone's (its device tree, by components/camera/tools/alioth_camera.py),
 * written down apart from the driver's own rows (board/alioth_camera_parts.h) so that the two can disagree. So is each mode's
 * timing: what the driver says of a frame follows from it, and the capture service takes the phone's own numbers and no others
 * (hakios_camera_loan_shape()). What a file says of its registers is invented.
 */
#ifndef ALIOTH_MODULES_H
#define ALIOTH_MODULES_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct step { uint8_t kind, on; uint32_t ms; };         /* kind: RWCTAB02's (0 clock, 1 VANA, 2 VDIG, 3 VIO, 6 CUSTOM1, 8 reset) */
struct module {
	const char *chip, *tab;
	unsigned slave, id_at, id, sda, reset, clock, phy, lanes;
	struct { uint8_t kind; uint16_t ldo; const char *rail; uint32_t mv; } supply[4];
	struct step up[8], down[8];
	unsigned data_bytes, stream, hold, width, height, fps_milli, line, frame, settle, order;
	uint32_t clock_hz;
};
#define END { 0xff, 0, 0 }
static const struct module modules[4] = {
	{ "IMX582", "camera-imx582.tab", 0x10, 0x16, 0x0582, 101, 93, 0, 1, 4,
	  { { 1, 0x4600, NULL, 2900 }, { 6, 0x4500, NULL, 1800 }, { 2, 0x4100, NULL, 1100 }, { 3, 0, "ldoc5", 1800 } },
	  { { 8, 0, 1 }, { 1, 1, 0 }, { 6, 1, 0 }, { 2, 1, 0 }, { 3, 1, 1 }, { 0, 1, 1 }, { 8, 1, 2 }, END },
	  { { 8, 0, 2 }, { 0, 0, 0 }, { 3, 0, 0 }, { 2, 0, 0 }, { 6, 0, 0 }, { 1, 0, 0 }, END },
	  1, 1, 1, 4000, 3000, 30020, 7872, 3054, 14, 0, 478080000 },
	{ "S5K3T2", "camera-s5k3t2.tab", 0x10, 0, 0x3142, 107, 109, 3, 4, 4,
	  { { 1, 0x4400, NULL, 2800 }, { 2, 0x4000, NULL, 1050 }, { 3, 0, "ldoc5", 1800 } },
	  { { 8, 0, 1 }, { 1, 1, 0 }, { 3, 1, 0 }, { 2, 1, 0 }, { 0, 1, 1 }, { 8, 1, 2 }, END },
	  { { 8, 0, 1 }, { 2, 0, 0 }, { 3, 0, 0 }, { 1, 0, 0 }, { 0, 0, 1 }, END },
	  2, 0x103, 0x100, 2592, 1940, 30130, 10880, 2064, 19, 2, 248320000 },
	{ "IMX355", "camera-imx355.tab", 0x1a, 0x16, 0x0355, 105, 78, 2, 2, 4,
	  { { 1, 0x4200, NULL, 2700 }, { 2, 0, "ldoc3", 1200 }, { 3, 0, "ldoc5", 1800 } },
	  { { 8, 0, 1 }, { 1, 1, 0 }, { 2, 1, 0 }, { 3, 1, 1 }, { 0, 1, 1 }, { 8, 1, 10 }, END },
	  { { 0, 0, 1 }, { 8, 0, 1 }, { 3, 0, 0 }, { 2, 0, 0 }, { 1, 0, 0 }, END },
	  1, 1, 1, 3280, 2464, 30020, 3672, 2506, 14, 0, 691200000 },
	{ "S5K5E9", "camera-s5k5e9.tab", 0x2d, 0, 0x559b, 103, 92, 1, 0, 2,
	  { { 1, 0x4300, NULL, 2800 }, { 2, 0, "ldoc2", 1200 }, { 3, 0, "ldoc5", 1800 } },
	  { { 8, 0, 1 }, { 1, 1, 1 }, { 2, 1, 1 }, { 3, 1, 1 }, { 0, 1, 10 }, { 8, 1, 18 }, END },
	  { { 8, 0, 1 }, { 3, 0, 0 }, { 2, 0, 0 }, { 1, 0, 0 }, { 0, 0, 1 }, END },
	  1, 1, 0, 2592, 1944, 30050, 3112, 2030, 14, 1, 175200000 },
};

/* The front one's file has four modes, and the picture taken is the second's: the whole of it unbinned, the same again at twice
 * the rate, and a small fast one are not (a mode is a width, a height and where they begin, a line, a frame, a rate, a clock). */
static const struct mode { unsigned width, height, x, y, line, frame, fps_milli; uint32_t clock_hz; } front_modes[4] = {
	{ 5184, 3880, 0, 0, 5440, 4096, 30000, 716800000 }, { 2592, 1940, 0, 0, 10880, 2064, 30130, 248320000 },
	{ 2592, 1940, 0, 0, 5648, 1996, 60000, 716800000 }, { 1280, 720, 8, 225, 5664, 992, 120410, 240000000 },
};

/* ---- a module's file ---- */

static uint8_t table[65536] __attribute__((aligned(8)));
static size_t table_at;

static void
put32(uint32_t v)
{
	for (unsigned i = 0; i < 4; i++) {
		table[table_at++] = (uint8_t)(v >> 8 * i);
	}
}

static void
block(const char *name, unsigned entries)
{
	memset(table + table_at, 0, 8);
	memcpy(table + table_at, name, strlen(name));
	table_at += 8;
	put32(entries);
}

static void
entry(unsigned address, unsigned value, unsigned data_bytes, unsigned us)
{
	put32(address | value << 16);
	put32(2 | data_bytes << 8);
	put32(us);
}

/* a 16-bit register, as the module writes them: whole, or a byte at a time */
static void
word(const struct module *m, unsigned address, unsigned value)
{
	if (m->data_bytes == 2) {
		entry(address, value, 2, 0);
	} else {
		entry(address, value >> 8, 1, 0);
		entry(address + 1, value & 255, 1, 0);
	}
}

static void
make_table(const struct module *m)
{
	const struct mode own = { m->width, m->height, 0, 0, m->line, m->frame, m->fps_milli, m->clock_hz };
	const struct mode *mode = m == &modules[1] ? front_modes : &own;
	unsigned modes = m == &modules[1] ? 4 : 1, n;

	memset(table, 0, sizeof(table));
	memcpy(table, "RWCTAB02", 8);
	table_at = 8;
	put32(m->slave * 2); put32(2); put32(2); put32(m->id_at); put32(m->id); put32(0xffffffff);
	put32(m->lanes == 4 ? 0x3210 : 0x10);
	put32(modes);
	for (unsigned i = 0; i < modes; i++) {
		put32(mode[i].width); put32(mode[i].height); put32(mode[i].x); put32(mode[i].y); put32(m->lanes); put32(0); put32(m->settle);
		put32(mode[i].clock_hz); put32(mode[i].line); put32(mode[i].frame); put32(mode[i].fps_milli); put32(0x2b);
	}
	for (unsigned way = 0; way < 2; way++) {
		const struct step *s = way ? m->down : m->up;

		for (n = 0; s[n].kind != 0xff; n++) { }
		block(way ? "pwrdn" : "pwrup", n);
		for (n = 0; s[n].kind != 0xff; n++) {
			put32(s[n].kind | (uint32_t)(s[n].on ? s[n].kind == 0 ? 19200 : 1 : 0) << 16);
			put32(0);
			put32(s[n].ms * 1000);
		}
	}
	put32(modes + 6);
	for (unsigned i = 0; i < modes; i++) {
		char name[8];

		snprintf(name, sizeof(name), "res%u", i);
		block(name, m->data_bytes == 2 ? 6 : 12);
		if (m->data_bytes == 2) {
			entry(0x6028, 0x4000, 2, 0);
			entry(0x0114, (m->lanes - 1) << 8, 2, 0);
		} else {
			entry(0x0112, 10, 1, 0);
			entry(0x0113, 10, 1, 0);
			entry(0x0114, m->lanes - 1, 1, 0);
			entry(0x3000, 0x5a, 1, 0);
		}
		word(m, 0x0340, mode[i].frame);
		word(m, 0x0342, mode[i].line);
		word(m, 0x034c, mode[i].width);
		word(m, 0x034e, mode[i].height);
	}
	block("init", 3);
	for (unsigned i = 0; i < 3; i++) {
		entry(0x3100 + 2 * i, 0x40 + i, m->data_bytes, i == 1 ? 50 : 0);
	}
	block("on", 1);
	entry(0x0100, m->stream, m->data_bytes, 0);
	block("off", 1);
	entry(0x0100, 0, m->data_bytes, 0);
	block("holdon", 1);
	entry(0x0104, m->hold, m->data_bytes, 0);
	block("holdoff", 1);
	entry(0x0104, 0, m->data_bytes, 0);
	block("tpgon", 1);
	entry(m == &modules[1] ? 0 : 0x0600, 0, m == &modules[3] ? 2 : m->data_bytes, 0);
}

#endif /* ALIOTH_MODULES_H */
