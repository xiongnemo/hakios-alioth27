/*
 * IMX582, alioth cell 0. No MMIO, pin or regulator operations. The
 * separate power owner supplies the hardware observations. The 16.5 K40 driver's
 * sensors[], power_step(), healthy() and read_chip_id() and the fitted
 * table checks in components/camera/tools/alioth_camera.py are the
 * reference. No other sensor may use this profile, even at the same
 * address on another CCI master.
 */
#ifndef HAKIOS_ALIOTH_CAMERA_ID_H
#define HAKIOS_ALIOTH_CAMERA_ID_H

#include "board.h"
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <string.h>
#endif

/* The little-endian RWCTAB02 prefix only. A sensor profile never
 * supplies the address, mask or delays without an exact match. */
static inline uint32_t
alioth_cam_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline bool
alioth_imx582_prefix(const uint8_t *table, size_t bytes)
{
	static const uint32_t header[] = { 0x20, 2, 2, 0x16, 0x582, 0xffffffff, 0x3210 };
	/* Kind 6 is CUSTOM1. The clock's value is kHz, all waits are us. */
	static const struct {
		uint16_t kind, value;
		uint32_t wait;
	} steps[] = {
		{ 8, 0, 1000 }, { 1, 1, 0 }, { 6, 1, 0 }, { 2, 1, 0 }, { 3, 1, 1000 }, { 0, 19200, 1000 }, { 8, 1, 2000 },
		{ 8, 0, 2000 }, { 0, 0, 0 }, { 3, 0, 0 }, { 2, 0, 0 }, { 6, 0, 0 }, { 1, 0, 0 },
	};

	if (!table || bytes < 40 || memcmp(table, "RWCTAB02", 8)) {
		return false;
	}
	for (unsigned i = 0; i < sizeof(header) / sizeof(header[0]); i++) {
		if (alioth_cam_u32(table + 8 + i * 4) != header[i]) {
			return false;
		}
	}
	uint32_t modes = alioth_cam_u32(table + 36);
	if (modes == 0 || modes > 16 || bytes < 40 + 48 * modes + 12 * (2 + 7 + 6)) {
		return false;
	}
	const uint8_t *p = table + 40;
	for (unsigned i = 0; i < modes; i++, p += 48) {
		if (alioth_cam_u32(p + 16) != 4 || alioth_cam_u32(p + 20) != 0) {
			return false;
		}
	}
	for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); i++, p += 12) {
		if (i == 0 || i == 7) {
			if (memcmp(p, i ? "pwrdn\0\0" : "pwrup\0\0", 8) || alioth_cam_u32(p + 8) != (i ? 6u : 7u)) {
				return false;
			}
			p += 12;
		}
		if (alioth_cam_u32(p) != (steps[i].kind | (uint32_t)steps[i].value << 16) ||
		    alioth_cam_u32(p + 4) != 0 || alioth_cam_u32(p + 8) != steps[i].wait) {
			return false;
		}
	}
	return true;
}

/* The 16.5 cfg_put preserves high bits, and sets bit 12 if bit 11
 * was high. Generic i2c_gpio_line writes only the low fields. Refuse
 * upper bits and existing outputs until a Kona pin owner exists.
 * This is necessary but not sufficient for ownership. */
static inline bool
alioth_imx582_cci_idle(uint32_t sda_cfg, uint32_t scl_cfg)
{
	return ((sda_cfg | scl_cfg) & ~0x1ffu) == 0;
}

/* Required observations from an exclusive power owner. PM8008 L2
 * is the sensor's digital supply. No display regulator is represented.
 * 'settled' requires the recorded waits after each acknowledged step. */
struct alioth_imx582_state {
	bool sole_owner, pins_verified, cci_idle, pm8008_enabled, ldoc5_ready, reset_high, settled;
	uint32_t ahb, xo, titan, mclk0, mclk0_hz;
	uint16_t l7_mv, l6_mv, l2_mv, ldoc5_mv;
	uint8_t l7_status, l6_status, l2_status;
};

static inline bool
alioth_imx582_ready(const struct hakios_board *b, const struct alioth_imx582_state *s)
{
	/* The readbacks are input data. Never sample CAMCC to populate
	 * these fields while either branch is gated. */
	return b && b->name && !strcmp(b->name, "alioth") && b->soc && !strcmp(b->soc, "sm8250") &&
	       b->clocks.gcc == 0x100000 && !(b->features & HAKIOS_HAS_CAMERA_SM7325) &&
	       !b->camera.camcc && !b->cameras.sensor_count && !b->camera.gcc_ahb_branch && !b->camera.gcc_xo_branch &&
	       s && s->sole_owner && s->pins_verified && s->cci_idle && s->pm8008_enabled &&
	       s->ldoc5_ready && s->reset_high && s->settled && s->ahb == 1 && s->xo == 1 &&
	       (s->titan & 0x80000001u) == 0x80000000u && (s->mclk0 & 0x80000001u) == 1 &&
	       s->mclk0_hz == 19200000 && s->l7_mv == 2900 && s->l6_mv == 1800 &&
	       s->l2_mv == 1100 && s->ldoc5_mv == 1800 && (s->l7_status & 0xa0) == 0x80 &&
	       (s->l6_status & 0xa0) == 0x80 && (s->l2_status & 0xa0) == 0x80;
}

#endif /* HAKIOS_ALIOTH_CAMERA_ID_H */
