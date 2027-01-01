/*
 * The K40's four camera modules, a row each in the order of Android's cells: where the fitted tree wires them, which
 * supplies they take at which voltage, and in what order and with what waits they are switched. From the 16.5 K40
 * driver's sensors[] and the checks of components/camera/tools/alioth_camera.py, which holds the same facts against a
 * device tree and the module files. No register is reached here: what is written to hardware is decided by comparing
 * these rows with the board's (alioth_cam_plan()) and with the module's own file (alioth_cam_table_valid()).
 *
 * Cells 0 and 1 answer to the same address, 0x10, on two masters: a sensor is spoken to on its own pins, never by its
 * address alone. The macro module's digital supply, PM8150A L2, is the panel's DVDD too, at the same 1.2 V: it may be
 * asked for and is never given back. L5 is the input/output supply of all four and of nothing else, L3 the ultra-wide
 * sensor's alone.
 */
#ifndef HAKIOS_ALIOTH_CAMERA_PARTS_H
#define HAKIOS_ALIOTH_CAMERA_PARTS_H

#include "alioth_camera_table.h"

/* the module file's kinds of a power step */
enum { AC_CLOCK = 0, AC_VANA = 1, AC_VDIG = 2, AC_VIO = 3, AC_CUSTOM1 = 6, AC_RESET = 8 };

struct alioth_cam_step {
	uint8_t kind;
	uint16_t value;                 /* 0 off or low; the clock's in kHz */
	uint32_t wait;                  /* in us, after it */
};
struct alioth_cam_supply {
	uint8_t kind;
	uint16_t base, mv;              /* base: an LDO of the PM8008, 0: a rail of RPMh's */
	const char *rail;
	uint16_t spmi;                  /* where the arbiter would show that rail */
	bool keep;                      /* somebody else's too: never voted off */
};
#define AC_SUPPLIES     4
struct alioth_cam_part {
	struct alioth_cam_cell at;
	const char *name, *tab, *bus;
	struct alioth_cam_supply supply[AC_SUPPLIES];   /* the PM8008's first, in the order they come on */
	uint8_t ups, downs;
	struct alioth_cam_step up[7], down[6];
	/* how the module's file writes: bytes of data, those of its pattern's table, 0x0100 to stream, 0x0104 to hold; whether
	 * its tables stop the stream themselves, and whether they say the picture's format (a part starts in RAW10 otherwise) */
	uint8_t data_bytes, pattern_bytes;
	uint16_t stream, hold;
	bool stops, format;
	/* the picture taken, its order of colours, the gain register's way (a Sony's is a code) and how long a stop takes */
	uint16_t width, height;
	uint8_t bayer;
	bool sony;
	uint16_t gain_unity, gain_max;
	uint32_t stop_us;
};

#define AC_L5_VIO       { AC_VIO, 0, 1800, "ldoc5", 0x444, false }

static const struct alioth_cam_part alioth_cam_parts[] = {
	{ .at = { "IMX582", 0, 0, 101, 102, 93, 0, 94, 1, 4, 0x10, 0x16, 0x0582 },
	  .name = "wide", .tab = "camera-imx582.tab", .bus = "CCI0.0",
	  .supply = { { AC_VANA, 0x4600, 2900, NULL, 0, false }, { AC_CUSTOM1, 0x4500, 1800, NULL, 0, false },
	              { AC_VDIG, 0x4100, 1100, NULL, 0, false }, AC_L5_VIO },
	  .ups = 7, .up = { { AC_RESET, 0, 1000 }, { AC_VANA, 1, 0 }, { AC_CUSTOM1, 1, 0 }, { AC_VDIG, 1, 0 }, { AC_VIO, 1, 1000 },
	                    { AC_CLOCK, 19200, 1000 }, { AC_RESET, 1, 2000 } },
	  .downs = 6, .down = { { AC_RESET, 0, 2000 }, { AC_CLOCK, 0, 0 }, { AC_VIO, 0, 0 }, { AC_VDIG, 0, 0 }, { AC_CUSTOM1, 0, 0 },
	                        { AC_VANA, 0, 0 } },
	  .data_bytes = 1, .pattern_bytes = 1, .stream = 1, .hold = 1, .format = true,
	  .width = 4000, .height = 3000, .bayer = 0, .sony = true, .gain_unity = 256, .gain_max = 4096 },
	{ .at = { "S5K3T2", 1, 1, 107, 108, 109, 3, 97, 4, 4, 0x10, 0, 0x3142 },
	  .name = "front", .tab = "camera-s5k3t2.tab", .bus = "CCI1.1",
	  .supply = { { AC_VANA, 0x4400, 2800, NULL, 0, false }, { AC_VDIG, 0x4000, 1050, NULL, 0, false }, AC_L5_VIO },
	  .ups = 6, .up = { { AC_RESET, 0, 1000 }, { AC_VANA, 1, 0 }, { AC_VIO, 1, 0 }, { AC_VDIG, 1, 0 }, { AC_CLOCK, 19200, 1000 },
	                    { AC_RESET, 1, 2000 } },
	  .downs = 5, .down = { { AC_RESET, 0, 1000 }, { AC_VDIG, 0, 0 }, { AC_VIO, 0, 0 }, { AC_VANA, 0, 0 }, { AC_CLOCK, 0, 1000 } },
	  .data_bytes = 2, .pattern_bytes = 2, .stream = 0x0103, .hold = 0x0100,
	  .width = 2592, .height = 1940, .bayer = 2, .gain_unity = 32, .gain_max = 0x200 },
	{ .at = { "IMX355", 1, 0, 105, 106, 78, 2, 96, 2, 4, 0x1a, 0x16, 0x0355 },
	  .name = "ultra-wide", .tab = "camera-imx355.tab", .bus = "CCI1.0",
	  .supply = { { AC_VANA, 0x4200, 2700, NULL, 0, false }, { AC_VDIG, 0, 1200, "ldoc3", 0x442, false }, AC_L5_VIO },
	  .ups = 6, .up = { { AC_RESET, 0, 1000 }, { AC_VANA, 1, 0 }, { AC_VDIG, 1, 0 }, { AC_VIO, 1, 1000 }, { AC_CLOCK, 19200, 1000 },
	                    { AC_RESET, 1, 10000 } },
	  .downs = 5, .down = { { AC_CLOCK, 0, 1000 }, { AC_RESET, 0, 1000 }, { AC_VIO, 0, 0 }, { AC_VDIG, 0, 0 }, { AC_VANA, 0, 0 } },
	  .data_bytes = 1, .pattern_bytes = 1, .stream = 1, .hold = 1, .format = true,
	  .width = 3280, .height = 2464, .bayer = 0, .sony = true, .gain_unity = 256, .gain_max = 4096 },
	{ .at = { "S5K5E9", 0, 1, 103, 104, 92, 1, 95, 0, 2, 0x2d, 0, 0x559b },
	  .name = "macro", .tab = "camera-s5k5e9.tab", .bus = "CCI0.1",
	  .supply = { { AC_VANA, 0x4300, 2800, NULL, 0, false }, { AC_VDIG, 0, 1200, "ldoc2", 0x441, true }, AC_L5_VIO },
	  .ups = 6, .up = { { AC_RESET, 0, 1000 }, { AC_VANA, 1, 1000 }, { AC_VDIG, 1, 1000 }, { AC_VIO, 1, 1000 },
	                    { AC_CLOCK, 19200, 10000 }, { AC_RESET, 1, 18000 } },
	  .downs = 5, .down = { { AC_RESET, 0, 1000 }, { AC_VIO, 0, 0 }, { AC_VDIG, 0, 0 }, { AC_VANA, 0, 0 }, { AC_CLOCK, 0, 1000 } },
	  .data_bytes = 1, .pattern_bytes = 2, .stream = 1, .hold = 0, .stops = true, .format = true,
	  .width = 2592, .height = 1944, .bayer = 1, .gain_unity = 32, .gain_max = 0x200, .stop_us = 30000 },
};
#define AC_PARTS        (sizeof(alioth_cam_parts) / sizeof(alioth_cam_parts[0]))

static inline uint32_t
alioth_cam_lanes(const struct alioth_cam_part *part)
{
	return part->at.lanes == 4 ? 0x3210 : 0x10;
}

/* the board's row is this module's, to the last number */
static inline bool
alioth_cam_same_cell(const struct alioth_cam_cell *a, const struct alioth_cam_cell *e)
{
	return a->chip && !strcmp(a->chip, e->chip) && a->cci == e->cci && a->master == e->master && a->sda == e->sda &&
	       a->scl == e->scl && a->reset == e->reset && a->mclk == e->mclk && a->pin == e->pin && a->phy == e->phy &&
	       a->lanes == e->lanes && a->address == e->address && a->reg == e->reg && a->id == e->id;
}

/* One power block: its name, then the steps of the row and no others. Where it ends, or 0. */
static inline uint32_t
alioth_cam_power_block(const uint8_t *base, uint64_t length, uint32_t at, const char name[8], const struct alioth_cam_step *steps,
    unsigned count)
{
	if (at > length || length - at < 12 + 12ull * count || memcmp(base + at, name, 8) || alioth_cam_u32(base + at + 8) != count) {
		return 0;
	}
	at += 12;
	for (unsigned i = 0; i < count; i++, at += 12) {
		if (alioth_cam_u32(base + at) != (steps[i].kind | (uint32_t)steps[i].value << 16) || alioth_cam_u32(base + at + 4) ||
		    alioth_cam_u32(base + at + 8) != steps[i].wait) {
			return 0;
		}
	}
	return at;
}

/*
 * A module's whole RWCTAB02 against its row, as alioth_imx582_table_valid() has it for the main one: who it is, its power
 * sequences step for step, a stream that only "on" starts, and modes whose geometry is what their own registers say. A
 * register is looked at a byte at a time, since the front module's file writes two at once. Its pages (0x6028 the page,
 * 0x602a where in it, 0x6f12 the data) lead to the same registers by another way, so those are followed too.
 */
static inline bool
alioth_cam_part_table(const struct alioth_cam_part *part, const void *bytes, uint64_t length)
{
	static const char suffix[][8] = { "init", "on", "off", "holdon", "holdoff", "tpgon" };
	const uint8_t *base = (const uint8_t *)bytes;
	const struct alioth_cam_cell *at = &part->at;
	const uint32_t header[] = { 2u * at->address, 2, 2, at->reg, at->id, 0xffffffff, alioth_cam_lanes(part) };

	if (!base || ((uintptr_t)base & 3u) || length > (4u << 20) || length < 40 || memcmp(base, "RWCTAB02", 8)) {
		return false;
	}
	for (unsigned i = 0; i < sizeof(header) / sizeof(header[0]); i++) {
		if (alioth_cam_u32(base + 8 + i * 4) != header[i]) {
			return false;
		}
	}
	uint32_t modes = alioth_cam_u32(base + 36);

	if (modes == 0 || modes > 16 || length < 40 + 48 * modes) {
		return false;
	}
	for (uint32_t i = 0; i < modes; i++) {
		if (alioth_cam_u32(base + 40 + 48 * i + 16) != at->lanes || alioth_cam_u32(base + 40 + 48 * i + 20) != 0) {
			return false;
		}
	}
	uint32_t off = alioth_cam_power_block(base, length, 40 + 48 * modes, "pwrup\0\0", part->up, part->ups);

	if (off == 0 || (off = alioth_cam_power_block(base, length, off, "pwrdn\0\0", part->down, part->downs)) == 0 || length - off < 4) {
		return false;
	}
	uint32_t blocks = alioth_cam_u32(base + off);

	off += 4;
	if (blocks != modes + 5 && blocks != modes + 6) {
		return false;
	}
	for (uint32_t i = 0; i < blocks; i++) {
		char res[8] = { 'r', 'e', 's', (char)('0' + i) };

		if (i >= 10) {
			res[3] = '1';
			res[4] = (char)('0' + i - 10);
		}
		if (length - off < 12 || memcmp(base + off, i < modes ? res : suffix[i - modes], 8)) {
			return false;
		}
		uint32_t n = alioth_cam_u32(base + off + 8);

		off += 12;
		if (!n || n > 8192 || n > (length - off) / 12) {
			return false;
		}
		const unsigned data = i == modes + 5 ? part->pattern_bytes : part->data_bytes;
		uint32_t seen = 0, waits = 0, page = 0;
		uint16_t indirect = 0;
		uint8_t geometry[8] = { 0 };

		for (uint32_t j = 0; j < n; j++, off += 12) {
			const uint8_t *p = base + off;
			uint32_t address = p[0] | (uint32_t)p[1] << 8, value = p[2] | (uint32_t)p[3] << 8;
			uint32_t delay = alioth_cam_u32(p + 8);

			if (alioth_cam_u32(p + 4) != (2u | data << 8) || (data == 1 && p[3]) || delay > 100000 || (waits += delay) > 1000000) {
				return false;
			}
			if (i > modes && i <= modes + 4) {
				/* stream and grouped parameter hold are separate commands, and each is the part's own */
				uint32_t cmd = i - modes;
				uint32_t want = cmd == 1 ? part->stream : cmd == 3 ? part->hold : 0;

				if (n != 1 || address != (cmd < 3 ? 0x0100u : 0x0104u) || value != want) {
					return false;
				}
				continue;
			}
			if (data == 2 && address == 0x6028) {
				page = value;
			} else if (data == 2 && address == 0x602a) {
				indirect = (uint16_t)value;
			}
			for (unsigned b = 0; b < data; b++) {
				uint32_t where = address + b;
				uint8_t v = (uint8_t)(data == 2 ? value >> (8 - 8 * b) : value);

				if (data == 2 && address == 0x6f12) {
					where = page == 0x4000 ? indirect : 0x10000u;
					indirect++;
				}
				/* nothing but the two pairs of commands starts the stream or holds the registers */
				if (where == 0x0104 || (where == 0x0100 && (v || !part->stops))) {
					return false;
				}
				if (i >= modes) {
					continue;
				}
				if (where >= 0x0112 && where <= 0x0114) {
					if (v != (where == 0x0114 ? at->lanes - 1 : 10)) {
						return false;
					}
					seen |= 1u << (8 + where - 0x0112);
				} else if ((where >= 0x0340 && where <= 0x0343) || (where >= 0x034c && where <= 0x034f)) {
					unsigned byte = where < 0x034c ? where - 0x0340 : where - 0x034c + 4;

					geometry[byte] = v;
					seen |= 1u << byte;
				}
			}
		}
		if (i < modes) {
			const uint8_t *m = base + 40 + i * 48;
			uint32_t w = alioth_cam_u32(m), h = alioth_cam_u32(m + 4);
			uint32_t frame = alioth_cam_u32(m + 36), fps = alioth_cam_u32(m + 40);

			if ((seen | (part->format ? 0 : 0x300)) != 0x7ff || !w || (w & 3) || w > 8192 || !h || (h & 1) || h > 8192 ||
			    alioth_cam_u32(m + 8) > 8192 || alioth_cam_u32(m + 12) > 8192 ||
			    alioth_cam_u32(m + 24) > 255 || !alioth_cam_u32(m + 28) || !alioth_cam_u32(m + 32) ||
			    frame <= 40 || frame > 0xfff0 || !fps || fps > 500000 || alioth_cam_u32(m + 44) != 0x2b) {
				return false;
			}
			const uint32_t fields[] = { frame, alioth_cam_u32(m + 32), w, h };

			for (unsigned k = 0; k < 4; k++) {
				if (fields[k] != ((uint32_t)geometry[2 * k] << 8 | geometry[2 * k + 1])) {
					return false;
				}
			}
		}
	}
	return off == length;
}

/* (the main module's stays the check it has always had) */
static inline bool
alioth_cam_table_valid(const struct alioth_cam_part *part, const void *bytes, uint64_t length)
{
	return part == &alioth_cam_parts[0] ? alioth_imx582_table_valid(bytes, length) : alioth_cam_part_table(part, bytes, length);
}

/*
 * Whether a mode is the picture taken of this module: its size, at 30 frames a second or so (the front one's file has the same
 * picture at 60 as well), on D-PHY lanes the receiver's clocks carry (2.5 Gbit/s each at most, and enough for the pixels).
 */
static inline bool
alioth_cam_part_mode(const struct alioth_cam_part *part, uint32_t width, uint32_t height, uint32_t lanes, uint32_t settle,
    uint32_t pixel_clock, uint32_t fps_milli)
{
	return width == part->width && height == part->height && lanes == part->at.lanes && settle && settle <= 255 &&
	       fps_milli >= 1000 && fps_milli <= 31000 && (uint64_t)pixel_clock * 10 / lanes <= 2500000000ull &&
	       (uint64_t)width * height * fps_milli / 1000 <= pixel_clock;
}

#endif /* HAKIOS_ALIOTH_CAMERA_PARTS_H */
