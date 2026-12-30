/*
 * Alioth, CCI0 master 0 only. Follows the K40 16.5 driver's
 * hakios.camera.c and umi_rpmh_camera_ldo(). Clock and rail ownership
 * must be exclusive until power_off(), including any frame DMA.
 * Nothing here starts a stream or grants the lens motor a vote.
 */
#ifndef HAKIOS_ALIOTH_CAMERA_POWER_H
#define HAKIOS_ALIOTH_CAMERA_POWER_H

#include "alioth_camera_id.h"

/* No sleep in the last RPMh request on the way back to the loader. */
#ifndef HAKIOS_RPMH_H
#define sleep_us spin_us
#include "rpmh.h"
#undef sleep_us
#endif

struct alioth_cam_pin {
	uint32_t cfg, io;
};

struct alioth_cam_ldo {
	uint8_t original[4];
	unsigned dirty;
};

struct alioth_cam_power {
	unsigned limit, stage;  /* 1 bus, 2 domain, 3 PM8008, 4 or 0 through ID */
	bool active, verified, restored;
	uint16_t id;
	uint32_t ahb, xo, domain, mclk_cfg, branch, vio;
	int observer;
	struct alioth_cam_pin reset, mclk, pm_reset;
	struct alioth_cam_ldo ldo[3];
	uint8_t chip;
	bool ahb_set, xo_set, domain_set, pm_set, chip_set, reset_set, vio_set;
	bool cfg_set, branch_set, mclk_set, pin_error;
};

#define AC_AHB    (gcc + 0xb008)
#define AC_XO     (gcc + 0xb040)
#define AC_TITAN  (camcc + 0xc144)
#define AC_CMD    (camcc + 0x5000)
#define AC_CFG    (camcc + 0x5004)
#define AC_CBCR   (camcc + 0x5018)
#define AC_OFF    (1u << 31)
#define AC_XO_DIV 0x371fu
#define AC_CHIP   0x0950u
#define AC_L5     0x444u

static const struct {
	uint16_t base, mv;
} ac_supply[] = { { 0x4600, 2900 }, { 0x4500, 1800 }, { 0x4100, 1100 } };
static const uint8_t ac_offsets[] = { 0x40, 0x41, 0x45, 0x46 };

static inline bool
ac_bus_running(void)
{
	return rd(AC_AHB) == 1 && rd(AC_XO) == 1;
}

/* No access to CAMCC without both GCC branch readbacks. */
static bool
ac_wait(vm_offset_t reg, uint32_t mask, uint32_t wanted, unsigned us)
{
	for (;;) {
		if (!ac_bus_running()) return false;
		if ((rd(reg) & mask) == wanted) return true;
		if (us < 10) return false;
		spin_us(10);
		us -= 10;
	}
}

static bool
ac_root(uint32_t cfg)
{
	if (!ac_wait(AC_CMD, 1, 0, 500)) return false;
	wr(AC_CFG, cfg);
	if (rd(AC_CFG) != cfg || (rd(AC_CMD) & 1)) return false;
	wr(AC_CMD, rd(AC_CMD) | 1u);
	return ac_wait(AC_CMD, 1, 0, 500) && rd(AC_CFG) == cfg;
}

static struct alioth_cam_pin
ac_pin(unsigned pin)
{
	return (struct alioth_cam_pin){ rd(GPIO_CFG(pin)), rd(GPIO_IO(pin)) & 2 };
}

static bool
ac_pin_same(unsigned pin, struct alioth_cam_pin original)
{
	return rd(GPIO_CFG(pin)) == original.cfg && (rd(GPIO_IO(pin)) & 2) == original.io;
}

static bool
ac_pin_set(unsigned pin, struct alioth_cam_pin cfg)
{
	if (pin != 94) wr(GPIO_IO(pin), cfg.io);
	wr(GPIO_CFG(pin), cfg.cfg);
	return ac_pin_same(pin, cfg);
}

/* Preserve Kona's high bits and enable the matching override for bit 11. */
static struct alioth_cam_pin
ac_gpio(struct alioth_cam_pin original, uint32_t low, uint32_t io)
{
	uint32_t cfg = original.cfg & ~0x3ffu;
	if (cfg & (1u << 11)) cfg |= 1u << 12;
	return (struct alioth_cam_pin){ cfg | low, io };
}

static bool
ac_transfer(struct alioth_cam_power *p, uint8_t addr, const uint8_t *out, unsigned n, uint8_t *in, unsigned count)
{
	unsigned first = addr == 0x10 ? 101 : 48;
	struct bus bus = { .name = first == 101 ? "CCI0.0" : "PM8008",
	    .pins = { .sda = first, .scl = first + 1, .careful = true } };
	struct alioth_cam_pin a = ac_pin(first), b = ac_pin(first + 1);

	/* i2c_gpio_line sets the low fields only. Do not take a driven
	 * bus, or lose an upper configuration bit, even for one edge. */
	if (!alioth_imx582_cci_idle(a.cfg, b.cfg)) return false;
	bool ok = i2c_transfer(&bus, addr, out, n, in, count);
	if (!ac_pin_same(first, a) || !ac_pin_same(first + 1, b)) {
		bool x = ac_pin_set(first + 1, b);
		if (!ac_pin_set(first, a) || !x) p->pin_error = true;
		return false;
	}
	return ok && !bus.pins.fault;
}

/* After identification only. No addressing another sensor or an actuator. */
static inline bool
alioth_cam_cci(struct alioth_cam_power *p, const uint8_t *out, unsigned n, uint8_t *in, unsigned count)
{
	return p && p->verified && out && n >= 2 && (in || !count) &&
	       ac_bus_running() && ac_transfer(p, 0x10, out, n, in, count);
}

static bool
ac_get(struct alioth_cam_power *p, uint16_t reg, uint8_t *in, unsigned count)
{
	uint8_t out[] = { (uint8_t)(reg >> 8), (uint8_t)reg };
	for (unsigned n = 0; n < 4; n++) {
		if (ac_transfer(p, reg < 0x4000 ? 8 : 9, out, 2, in, count)) return true;
		spin_us(1000);
	}
	return false;
}

static bool
ac_put(struct alioth_cam_power *p, uint16_t reg, uint8_t value)
{
	bool allowed = reg == AC_CHIP;
	for (unsigned i = 0; i < 3; i++) {
		for (unsigned j = 0; j < 4; j++) allowed |= reg == ac_supply[i].base + ac_offsets[j];
	}
	if (!allowed) return false;
	uint8_t out[] = { (uint8_t)(reg >> 8), (uint8_t)reg, value }, back;
	for (unsigned n = 0; n < 4; n++) {
		if (ac_transfer(p, reg == AC_CHIP ? 8 : 9, out, 3, NULL, 0) &&
		    ac_get(p, reg, &back, 1) && back == value) return true;
		spin_us(1000);
	}
	return false;
}

static bool
ac_status(struct alioth_cam_power *p, uint16_t base, bool on)
{
	for (unsigned i = 0; i < 10; i++) {
		uint8_t status;
		if (!ac_get(p, (uint16_t)(base + 8), &status, 1)) return false;
		if (status != 0xff) {
			if (on && (status & 0x20)) {
				say("camera: IMX582 PM8008 L%u over-current\n", ((unsigned)base - 0x4000) / 256 + 1);
				return false;
			}
			if (((status & 0x80) != 0) == on) return true;
		}
		spin_us(100);
	}
	return false;
}

static bool
ac_ldo_on(struct alioth_cam_power *p, unsigned i)
{
	struct alioth_cam_ldo *l = &p->ldo[i];
	uint16_t base = ac_supply[i].base, mv = ac_supply[i].mv;
	uint8_t wanted[] = { (uint8_t)mv, (uint8_t)(mv >> 8), (uint8_t)(l->original[2] | 7), (uint8_t)(l->original[3] | 0x80) };
	for (unsigned j = 0; j < 4; j++) {
		if (l->original[j] == wanted[j]) continue;
		l->dirty |= 1u << j;   /* even a lost ACK may have changed it */
		if (!ac_put(p, (uint16_t)(base + ac_offsets[j]), wanted[j])) return false;
	}
	spin_us(21 + (uint32_t)mv * 1000 / 38400);    /* PM8008 38.4 mV/us */
	return ac_status(p, base, true);
}

static bool
ac_ldo_off(struct alioth_cam_power *p, unsigned i)
{
	struct alioth_cam_ldo *l = &p->ldo[i];
	uint16_t base = ac_supply[i].base;
	for (unsigned j = 4; j-- > 0;) {
		if (!(l->dirty & (1u << j))) continue;
		bool ok = ac_put(p, (uint16_t)(base + ac_offsets[j]), l->original[j]);
		/* Never restore the set point underneath a live regulator. */
		if (j == 3 && (!ok || !ac_status(p, base, false))) return false;
		if (ok) l->dirty &= ~(1u << j);
	}
	return !l->dirty;
}


/* RPMh owns PM8150A L5. Some K40 firmware supplies no SPMI observer
 * channel for it. Distinguish a completed 1800 mV request from a
 * voltage register read. Never write the PMIC through that channel. */
static bool
ac_vio_state(struct alioth_cam_power *p, bool on)
{
	if (p->observer < 0) return true;
	uint32_t channel = (uint32_t)p->observer;
	if (SPMI_ID_OF(hakios_spmi_channel_map(&arb, channel)) != AC_L5) return false;
	vm_offset_t at = hakios_spmi_observer(&arb, channel);
	for (unsigned i = 0; i < 20; i++) {
		uint8_t v[2], enabled, ready;
		lock();
		bool read_ok = hakios_spmi_read(at, 0x46, &enabled, 1) == NULL &&
		    hakios_spmi_read(at, 0x08, &ready, 1) == NULL &&
		    (!on || hakios_spmi_read(at, 0x40, v, 2) == NULL);
		unlock();
		if (!read_ok || ready == 0xff || enabled == 0xff) return false;
		if (!!(ready & 0x80) == on && !!(enabled & 0x80) == on) {
			return !on || (!(ready & 0x20) && ((unsigned)v[1] << 8 | v[0]) == 1800);
		}
		spin_us(100);
	}
	return false;
}

static bool
ac_vio_prepare(struct alioth_cam_power *p)
{
	uint32_t base = rpmh_resource("ldoc5", NULL, 0, NULL);
	const struct cmd_db_entry *entry = hakios_cmd_db_find(cmd_db, CMD_DB_SIZE, "ldoc5", CMD_DB_VRM, NULL);
	if (!entry || !base || base != entry->address || (base & 3) || base > 0xfffffff7u ||
	    !rsc || RSC_TCS_BASE != 0xd00 || !arb.core || !arb.cnfg || !arb.observer ||
	    arb.version < ARB_VERSION_5 || arb.version >= ARB_VERSION_7 ||
	    !arb.channels || arb.channels > ARB_MAX_CHANNELS) return false;
	p->vio = base;
	p->observer = hakios_spmi_find(&arb, AC_L5, NULL);
	return ac_vio_state(p, false);
}

static bool
ac_vio(struct alioth_cam_power *p, bool on)
{
	/* Same order as 16.5 umi_rpmh_camera_ldo, including withdrawal.
	 * A timeout after trigger still needs a matching disable. */
	const uint32_t a[] = { p->vio, p->vio + 8, p->vio + 4 }, d[] = { 1800, 7, on ? 1u : 0u };
	vm_offset_t t = rsc + RSC_TCS_BASE;
	bool held = !leaving;
	if (held) hakios_rpmh_lock();
	struct hakios_rpmh_layout l = RSC_MAJOR(rd(rsc)) >= 3 ? RPMH_LAYOUT_V3 : RPMH_LAYOUT_V2;
	const char *error = hakios_rpmh_send_with(t, l, a, d, 3);
	if (on && (!error || !strcmp(error, RPMH_SAYS_NO_ANSWER))) p->vio_set = true;
	bool ok = !error;
	for (unsigned i = 0; ok && i < 3; i++) {
		vm_offset_t slot = t + l.msgid + l.stride * i;
		ok = rd(slot + 4) == a[i] && rd(slot + 8) == d[i];
	}
	if (held) hakios_rpmh_unlock();
	if (!ok) return false;
	spin_us(500);
	return ac_vio_state(p, on);
}

static bool
ac_power_chip(struct alioth_cam_power *p)
{
	p->pm_reset = ac_pin(77);
	if ((p->pm_reset.cfg & 0x23cu) != 0x200 || p->pm_reset.io != 2) {
		p->pm_set = true;
		if (!ac_pin_set(77, ac_gpio(p->pm_reset, 0x203, 2))) return false;
		spin_us(5000);
	}
	uint8_t rev[4];
	if (!ac_get(p, 0x0100, rev, 4) || !(rev[0] | rev[1] | rev[2] | rev[3]) ||
	    (rev[0] & rev[1] & rev[2] & rev[3]) == 0xff ||
	    !ac_get(p, AC_CHIP, &p->chip, 1) || p->chip == 0xff) return false;
	if (!(p->chip & 1)) {
		p->chip_set = true;
		if (!ac_put(p, AC_CHIP, (uint8_t)(p->chip | 1))) return false;
	}
	say("camera: IMX582 PM8008 enabled revision=%02x.%02x.%02x.%02x\n", rev[0], rev[1], rev[2], rev[3]);
	return true;
}

static bool
ac_power_sensor(struct alioth_cam_power *p)
{
	if (!ac_wait(AC_CBCR, AC_OFF | 1, AC_OFF, 0) || (rd(AC_CMD) & 1)) return false;
	p->mclk_cfg = rd(AC_CFG);
	p->branch = rd(AC_CBCR);
	p->reset = ac_pin(93);
	p->mclk = ac_pin(94);
	if ((p->mclk.cfg & 0x23cu) || ((p->reset.cfg & CFG_OUTPUT) && p->reset.io)) return false;

	/* Save all set points before the first write. Refuse to take
	 * over, or to disable on exit, any rail which was already on. */
	for (unsigned i = 0; i < 3; i++) {
		uint8_t *v = p->ldo[i].original;
		uint16_t reg = ac_supply[i].base;
		if (!ac_get(p, (uint16_t)(reg + 0x46), &v[3], 1) || (v[3] & 0x80) ||
		    !ac_get(p, (uint16_t)(reg + 0x45), &v[2], 1) || v[2] == 0xff ||
		    !ac_get(p, (uint16_t)(reg + 0x40), v, 2) || v[1] == 0xff ||
		    !ac_status(p, reg, false)) return false;
	}

	p->reset_set = true;
	if (!ac_pin_set(93, ac_gpio(p->reset, CFG_OUTPUT, 0))) return false;
	spin_us(1000);
	for (unsigned i = 0; i < 3; i++) {
		if (!ac_ldo_on(p, i)) return false;
	}
	if (!ac_vio(p, true)) return false;
	say("camera: IMX582 L7 2900 L6 1800 L2 1100 mV ready ldoc5=%s\n",
	    p->observer < 0 ? "1800mV-request-ack-only" : "1800mV-register-ready");
	spin_us(1000);

	/* MCLK0 from XO at divide-by-one. Read back the source, the
	 * update completion and the branch, not a measured frequency. */
	p->cfg_set = true;
	if (!ac_root((p->mclk_cfg & ~AC_XO_DIV) | 1u) || rd(AC_CBCR) != p->branch) return false;
	p->branch_set = true;
	wr(AC_CBCR, p->branch | 1u);
	if (!ac_wait(AC_CBCR, AC_OFF | 1, 1, 500) || !ac_pin_same(94, p->mclk)) return false;
	p->mclk_set = true;
	if (!ac_pin_set(94, ac_gpio(p->mclk, 0x44, p->mclk.io))) return false;
	spin_us(1000);
	if (!ac_pin_set(93, ac_gpio(p->reset, CFG_OUTPUT, 2))) return false;
	spin_us(2000);
	uint8_t en;
	if (!ac_wait(AC_TITAN, AC_OFF | 1, AC_OFF, 0) || (rd(AC_CBCR) & (AC_OFF | 1)) != 1 ||
	    (rd(AC_CFG) & AC_XO_DIV) != 1 || (rd(AC_CMD) & 1) ||
	    !ac_pin_same(93, ac_gpio(p->reset, CFG_OUTPUT, 2)) || !ac_pin_same(94, ac_gpio(p->mclk, 0x44, p->mclk.io)) ||
	    !ac_get(p, AC_CHIP, &en, 1) || en != (p->chip | 1) || !ac_vio_state(p, true)) return false;
	for (unsigned i = 0; i < 3; i++) {
		uint8_t mv[2];
		if (!ac_status(p, ac_supply[i].base, true) ||
		    !ac_get(p, (uint16_t)(ac_supply[i].base + 0x40), mv, 2) ||
		    ((unsigned)mv[1] << 8 | mv[0]) != ac_supply[i].mv) return false;
	}
	uint8_t where[2] = { 0, 0x16 }, id[2];
	for (unsigned i = 0; i < 20; i++) {
		if (ac_transfer(p, 0x10, where, 2, id, 2)) {
			p->id = (uint16_t)((uint16_t)id[0] << 8 | id[1]);
			return p->id == 0x0582 && !p->pin_error;
		}
		spin_us(2000);
	}
	return false;
}


/* Off is also the rollback of a partly acknowledged start. Keep trying
 * independent releases after an error, without accessing a gated block. */
static bool
alioth_cam_power_off(struct alioth_cam_power *p)
{
	if (!p) return false;
	if (!p->active) return p->restored;
	p->verified = false;
	bool ok = true;
	if (p->reset_set) {
		ok &= ac_pin_set(93, ac_gpio(p->reset, CFG_OUTPUT, 0));
		spin_us(2000);
	}
	if (p->mclk_set) ok &= ac_pin_set(94, p->mclk);
	if (p->branch_set) {
		if (ac_bus_running()) {
			wr(AC_CBCR, rd(AC_CBCR) & ~1u);
			ok &= ac_wait(AC_CBCR, ~0u, p->branch, 500);
		} else {
			ok = false;
		}
	}
	if (p->cfg_set) ok &= ac_root(p->mclk_cfg);
	if (p->vio_set) ok &= ac_vio(p, false);
	for (unsigned i = 3; i-- > 0;) ok &= ac_ldo_off(p, i);
	if (p->reset_set) ok &= ac_pin_set(93, p->reset);
	if (p->chip_set) ok &= ac_put(p, AC_CHIP, p->chip);
	if (p->pm_set) ok &= ac_pin_set(77, p->pm_reset);
	if (p->domain_set) {
		if (ac_bus_running()) {
			wr(AC_TITAN, rd(AC_TITAN) | 1u);
			ok &= ac_wait(AC_TITAN, AC_OFF | 1, p->domain & (AC_OFF | 1), 100);
		} else {
			ok = false;
		}
	}
	if (p->xo_set) wr(AC_XO, rd(AC_XO) & ~1u);
	if (p->ahb_set) {
		wr(AC_AHB, rd(AC_AHB) & ~1u);
		ok &= alioth_cam_pair(AC_AHB, AC_XO, AC_OFF);
	}
	p->restored = ok && !p->pin_error;
	p->active = false;
	say("camera: IMX582 off stage=%u restored=%u\n", p->stage, (unsigned)p->restored);
	return p->restored;
}

static bool
ac_begin(struct alioth_cam_power *p, const struct hakios_board *b, bool owner, unsigned limit)
{
	if (!p || p->active || (p->ahb_set && !p->restored)) return false;
	*p = (struct alioth_cam_power){ .limit = p->limit, .restored = true };
	if (leaving || !owner || !b || b != hakios_board() || !b->name || strcmp(b->name, "alioth") ||
	    b->clocks.gcc != 0x100000 || !alioth_cam_plan(b) || !gcc || limit > 4 ||
	    (limit != 1 && !camcc)) return false;
	if (limit >= 3) {
		static const unsigned pins[] = { 48, 49, 77, 93, 94, 101, 102 };
		if (!tlmm) return false;
		for (unsigned i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
			unsigned n = pins[i];
			if (b->pins.tlmm + tlmm_pin_offset(n) != (n < 50 ? 0xf500000UL : 0xf900000UL) + 0x1000UL * n) return false;
		}
	}
	p->ahb = rd(AC_AHB);
	p->xo = rd(AC_XO);
	if (p->ahb != AC_OFF || p->xo != AC_OFF) return false;
	p->active = true;
	p->restored = false;
	p->ahb_set = true;
	wr(AC_AHB, p->ahb | 1u);
	if ((rd(AC_AHB) & ~AC_OFF) != 1 || rd(AC_XO) != p->xo) goto fail;
	p->xo_set = true;
	wr(AC_XO, p->xo | 1u);
	if (!alioth_cam_pair(AC_AHB, AC_XO, 1)) goto fail;
	p->stage = 1;
	if (limit == 1) return true;

	p->domain = rd(AC_TITAN);
	if ((p->domain & (AC_OFF | 1)) != 1) goto fail;
	p->domain_set = true;
	wr(AC_TITAN, p->domain & ~1u);
	spin_us(1);
	if (!ac_wait(AC_TITAN, AC_OFF | 1, AC_OFF, 100)) goto fail;
	p->stage = 2;
	if (limit == 2) return true;

	if (!alioth_imx582_cci_idle(rd(GPIO_CFG(48)), rd(GPIO_CFG(49))) ||
	    (limit == 4 && !alioth_imx582_cci_idle(rd(GPIO_CFG(101)), rd(GPIO_CFG(102))))) {
		say("camera: IMX582 refused pins 48=%#x 49=%#x 101=%#x 102=%#x\n",
		    rd(GPIO_CFG(48)), rd(GPIO_CFG(49)), rd(GPIO_CFG(101)), rd(GPIO_CFG(102)));
		goto fail;
	}
	if (limit == 4 && !ac_vio_prepare(p)) goto fail;
	if (!ac_power_chip(p) || p->pin_error) goto fail;
	p->stage = 3;
	if (limit == 3) return true;
	if (!ac_power_sensor(p)) goto fail;
	p->verified = true;
	p->stage = 4;
	say("camera: IMX582 mclk0 XO /1 running id=0x%04x verified=1\n", (unsigned)p->id);
	return true;
fail:
	say("camera: IMX582 start failed after stage=%u id=0x%04x\n", p->stage, (unsigned)p->id);
	(void)alioth_cam_power_off(p);
	return false;
}

static inline bool
alioth_cam_power_on(struct alioth_cam_power *p, const struct hakios_board *b, bool sole_owner)
{
	return ac_begin(p, b, sole_owner, p && p->limit ? p->limit : 4);
}

/* Exclusive caller for the CSI test pattern. Does not touch sensor
 * pins, PMIC, CCI, SPMI, RPMh or MCLK0. */
static inline bool
alioth_cam_domain_on(struct alioth_cam_power *p)
{
	return ac_begin(p, hakios_board(), true, 2);
}

#endif /* HAKIOS_ALIOTH_CAMERA_POWER_H */
