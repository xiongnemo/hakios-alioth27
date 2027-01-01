/*
 * Alioth, one of its four modules at a time (alioth_camera_parts.h), the
 * main one on CCI0 master 0 unless a caller names another. Follows the
 * K40 16.5 driver's hakios.camera.c and umi_rpmh_camera_ldo(). Clock and
 * rail ownership must be exclusive until power_off(), including any frame
 * DMA. Nothing here starts a stream or grants the lens motor a vote.
 */
#ifndef HAKIOS_ALIOTH_CAMERA_POWER_H
#define HAKIOS_ALIOTH_CAMERA_POWER_H

#include "alioth_camera_parts.h"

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
	const struct alioth_cam_part *part;     /* which module; none named: the main one */
	unsigned limit, stage;  /* 1 bus, 2 domain, 3 PM8008, 4 or 0 through ID */
	bool active, verified, restored;
	uint16_t id;
	uint32_t ahb, xo, domain, mclk_cfg, branch, vio, dig;
	int observer, dig_observer;
	struct alioth_cam_pin reset, mclk, pm_reset;
	struct alioth_cam_ldo ldo[AC_SUPPLIES];
	unsigned supplied;      /* how many of its supplies are on */
	uint8_t chip;
	bool ahb_set, xo_set, domain_set, pm_set, chip_set, reset_set, vio_set;
	bool dig_set, dig_found;        /* VDIG from RPMh: voted on here, or somebody else's already */
	bool cfg_set, branch_set, mclk_set, pin_error;
	const char *why;        /* what stopped the start, for the modules whose first runs are still to come */
};

#define AC_AHB    (gcc + 0xb008)
#define AC_XO     (gcc + 0xb040)
#define AC_TITAN  (camcc + 0xc144)
#define AC_CMD    (camcc + 0x5000)      /* MCLK0's root and branch, the others' ac_clock() further on */
#define AC_CFG    (camcc + 0x5004)
#define AC_CBCR   (camcc + 0x5018)
#define AC_OFF    (1u << 31)
#define AC_XO_DIV 0x371fu
#define AC_CHIP   0x0950u

static const uint8_t ac_offsets[] = { 0x40, 0x41, 0x45, 0x46 };

static inline const struct alioth_cam_part *
ac_part(const struct alioth_cam_power *p)
{
	return p->part ? p->part : &alioth_cam_parts[0];
}

static inline vm_offset_t
ac_clock(const struct alioth_cam_power *p)
{
	return 0x1c * ac_part(p)->at.mclk;
}

static inline bool
ac_no(struct alioth_cam_power *p, const char *why)
{
	p->why = why;
	return false;
}

/* The place of one kind of supply in the module's row. */
static inline unsigned
ac_supply_of(const struct alioth_cam_part *part, uint8_t kind)
{
	unsigned i = 0;
	while (i < AC_SUPPLIES && (!part->supply[i].mv || part->supply[i].kind != kind)) i++;
	return i;
}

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
ac_root(vm_offset_t clock, uint32_t cfg)
{
	const vm_offset_t cmd = AC_CMD + clock, at = AC_CFG + clock;
	if (!ac_wait(cmd, 1, 0, 500)) return false;
	wr(at, cfg);
	if (rd(at) != cfg || (rd(cmd) & 1)) return false;
	wr(cmd, rd(cmd) | 1u);
	return ac_wait(cmd, 1, 0, 500) && rd(at) == cfg;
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
	if (pin < 94 || pin > 97) wr(GPIO_IO(pin), cfg.io);     /* (the four MCLK pins have no level of ours) */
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

/* The module's sensor on its own master's pins, or the PM8008 on its bus. The
 * address alone would not say which: two of the sensors have the same one. */
static bool
ac_transfer(struct alioth_cam_power *p, bool sensor, uint8_t addr, const uint8_t *out, unsigned n, uint8_t *in, unsigned count)
{
	const struct alioth_cam_part *part = ac_part(p);
	unsigned first = sensor ? part->at.sda : 48;
	struct bus bus = { .name = sensor ? part->bus : "PM8008",
	    .pins = { .sda = first, .scl = first + 1, .careful = true } };
	if (sensor != (addr == part->at.address) || (!sensor && addr != 8 && addr != 9)) return false;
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
	       ac_bus_running() && ac_transfer(p, true, ac_part(p)->at.address, out, n, in, count);
}

static bool
ac_get(struct alioth_cam_power *p, uint16_t reg, uint8_t *in, unsigned count)
{
	uint8_t out[] = { (uint8_t)(reg >> 8), (uint8_t)reg };
	for (unsigned n = 0; n < 4; n++) {
		if (ac_transfer(p, false, reg < 0x4000 ? 8 : 9, out, 2, in, count)) return true;
		spin_us(1000);
	}
	return false;
}

static bool
ac_put(struct alioth_cam_power *p, uint16_t reg, uint8_t value)
{
	const struct alioth_cam_supply *supply = ac_part(p)->supply;
	bool allowed = reg == AC_CHIP;
	for (unsigned i = 0; i < AC_SUPPLIES; i++) {
		for (unsigned j = 0; supply[i].base && j < 4; j++) allowed |= reg == supply[i].base + ac_offsets[j];
	}
	if (!allowed) return false;
	uint8_t out[] = { (uint8_t)(reg >> 8), (uint8_t)reg, value }, back;
	for (unsigned n = 0; n < 4; n++) {
		if (ac_transfer(p, false, reg == AC_CHIP ? 8 : 9, out, 3, NULL, 0) &&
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
				say("camera: %s PM8008 L%u over-current\n", ac_part(p)->at.chip, ((unsigned)base - 0x4000) / 256 + 1);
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
	uint16_t base = ac_part(p)->supply[i].base, mv = ac_part(p)->supply[i].mv;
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
	uint16_t base = ac_part(p)->supply[i].base;
	for (unsigned j = 4; j-- > 0;) {
		if (!(l->dirty & (1u << j))) continue;
		bool ok = ac_put(p, (uint16_t)(base + ac_offsets[j]), l->original[j]);
		/* Never restore the set point underneath a live regulator. */
		if (j == 3 && (!ok || !ac_status(p, base, false))) return false;
		if (ok) l->dirty &= ~(1u << j);
	}
	return !l->dirty;
}


/* RPMh owns the PM8150A's LDOs. Some K40 firmware supplies no SPMI observer
 * channel for them. Distinguish a completed request from a voltage register
 * read. Never write the PMIC through that channel. */
static bool
ac_rail_state(int observer, const struct alioth_cam_supply *s, bool on)
{
	if (observer < 0) return true;
	uint32_t channel = (uint32_t)observer;
	if (SPMI_ID_OF(hakios_spmi_channel_map(&arb, channel)) != s->spmi) return false;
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
			return !on || (!(ready & 0x20) && ((unsigned)v[1] << 8 | v[0]) == s->mv);
		}
		spin_us(100);
	}
	return false;
}

static bool
ac_rail_find(const struct alioth_cam_supply *s, uint32_t *at, int *observer)
{
	uint32_t base = rpmh_resource(s->rail, NULL, 0, NULL);
	const struct cmd_db_entry *entry = hakios_cmd_db_find(cmd_db, CMD_DB_SIZE, s->rail, CMD_DB_VRM, NULL);
	if (!entry || !base || base != entry->address || (base & 3) || base > 0xfffffff7u ||
	    !rsc || RSC_TCS_BASE != 0xd00 || !arb.core || !arb.cnfg || !arb.observer ||
	    arb.version < ARB_VERSION_5 || arb.version >= ARB_VERSION_7 ||
	    !arb.channels || arb.channels > ARB_MAX_CHANNELS) return false;
	*at = base;
	*observer = hakios_spmi_find(&arb, s->spmi, NULL);
	return true;
}

/* The input/output supply is found off, or the camera is not for us. The
 * digital one may be somebody else's as well: looked at when it is its turn. */
static bool
ac_rails_prepare(struct alioth_cam_power *p)
{
	const struct alioth_cam_supply *s = ac_part(p)->supply;
	unsigned vio = ac_supply_of(ac_part(p), AC_VIO), dig = ac_supply_of(ac_part(p), AC_VDIG);
	if (vio == AC_SUPPLIES || dig == AC_SUPPLIES || !s[vio].rail || !ac_rail_find(&s[vio], &p->vio, &p->observer) ||
	    !ac_rail_state(p->observer, &s[vio], false)) return ac_no(p, "ldoc5 unknown, or on already");
	return !s[dig].rail || ac_rail_find(&s[dig], &p->dig, &p->dig_observer) || ac_no(p, "no such rail for VDIG");
}

static bool
ac_rail(struct alioth_cam_power *p, const struct alioth_cam_supply *s, uint32_t base, int observer, bool *set, bool on)
{
	/* Same order as 16.5 umi_rpmh_camera_ldo, including withdrawal.
	 * A timeout after trigger still needs a matching disable. */
	const uint32_t a[] = { base, base + 8, base + 4 }, d[] = { s->mv, 7, on ? 1u : 0u };
	vm_offset_t t = rsc + RSC_TCS_BASE;
	if (!on && s->keep) return false;
	bool held = !leaving;
	if (held) hakios_rpmh_lock();
	struct hakios_rpmh_layout l = RSC_MAJOR(rd(rsc)) >= 3 ? RPMH_LAYOUT_V3 : RPMH_LAYOUT_V2;
	const char *error = hakios_rpmh_send_with(t, l, a, d, 3);
	if (on && (!error || !strcmp(error, RPMH_SAYS_NO_ANSWER))) *set = true;
	bool ok = !error;
	for (unsigned i = 0; ok && i < 3; i++) {
		vm_offset_t slot = t + l.msgid + l.stride * i;
		ok = rd(slot + 4) == a[i] && rd(slot + 8) == d[i];
	}
	if (held) hakios_rpmh_unlock();
	if (!ok) return on ? ac_no(p, "RPMh did not take a rail") : false;
	spin_us(500);
	return ac_rail_state(observer, s, on) || (on && ac_no(p, "a rail is not as asked for"));
}

/* VDIG from RPMh. Found on, it is somebody's and stays as it is. The macro
 * module's is the panel's too, but without a request of the camera's own its
 * sensor held the bus down on 16.5: asked for at the panel's 1.2 V, and kept. */
static bool
ac_dig(struct alioth_cam_power *p, const struct alioth_cam_supply *s, bool on)
{
	if (on && p->dig_observer >= 0) {
		p->dig_found = ac_rail_state(p->dig_observer, s, true);
		if (p->dig_found) return true;
		if (!ac_rail_state(p->dig_observer, s, false)) return ac_no(p, "VDIG's rail is on, and not as the sensor has it");
	}
	if (!on && s->keep) {
		if (p->dig_set) say("camera: %s %s stays on, the panel has it too\n", ac_part(p)->at.chip, s->rail);
		return true;
	}
	return !on && !p->dig_set ? true : ac_rail(p, s, p->dig, p->dig_observer, &p->dig_set, on);
}

static bool
ac_supply_on(struct alioth_cam_power *p, unsigned i)
{
	const struct alioth_cam_supply *s = &ac_part(p)->supply[i];
	if (s->base) return ac_ldo_on(p, i) || ac_no(p, "an LDO of the PM8008 is not as asked for");
	return s->kind == AC_VIO ? ac_rail(p, s, p->vio, p->observer, &p->vio_set, true) : ac_dig(p, s, true);
}

static bool
ac_supply_off(struct alioth_cam_power *p, unsigned i)
{
	const struct alioth_cam_supply *s = &ac_part(p)->supply[i];
	if (s->base) return ac_ldo_off(p, i);
	if (s->kind != AC_VIO) return ac_dig(p, s, false);
	return !p->vio_set || ac_rail(p, s, p->vio, p->observer, &p->vio_set, false);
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
	    !ac_get(p, AC_CHIP, &p->chip, 1) || p->chip == 0xff) return ac_no(p, "the PM8008 does not answer");
	if (!(p->chip & 1)) {
		p->chip_set = true;
		if (!ac_put(p, AC_CHIP, (uint8_t)(p->chip | 1))) return ac_no(p, "the PM8008 does not take its enable");
	}
	say("camera: %s PM8008 enabled revision=%02x.%02x.%02x.%02x\n", ac_part(p)->at.chip, rev[0], rev[1], rev[2], rev[3]);
	return true;
}

/* What its supplies are at, once the last of them is on. */
static void
ac_supplies_say(const struct alioth_cam_power *p)
{
	const struct alioth_cam_part *part = ac_part(p);
	char ldos[48], rails[96];
	size_t n = 0, m = 0;
	ldos[0] = rails[0] = 0;
	for (unsigned i = 0; i < AC_SUPPLIES; i++) {
		const struct alioth_cam_supply *s = &part->supply[i];
		if (s->base && n < sizeof(ldos)) {
			n += (size_t)snprintf(ldos + n, sizeof(ldos) - n, " L%u %u", ((unsigned)s->base - 0x4000) / 256 + 1, s->mv);
		} else if (s->rail && m < sizeof(rails)) {
			int observer = s->kind == AC_VIO ? p->observer : p->dig_observer;
			m += (size_t)snprintf(rails + m, sizeof(rails) - m, " %s=%umV-%s", s->rail, s->mv,
			    s->kind == AC_VDIG && p->dig_found ? "on-already" : observer < 0 ? "request-ack-only" : "register-ready");
		}
	}
	say("camera: %s%s mV ready%s\n", part->at.chip, ldos, rails);
}

/* MCLKn from XO at divide-by-one. Read back the source, the
 * update completion and the branch, not a measured frequency. */
static bool
ac_clock_on(struct alioth_cam_power *p)
{
	const vm_offset_t clock = ac_clock(p);
	const unsigned pin = ac_part(p)->at.pin;
	p->cfg_set = true;
	if (!ac_root(clock, (p->mclk_cfg & ~AC_XO_DIV) | 1u) || rd(AC_CBCR + clock) != p->branch) return ac_no(p, "its clock's root");
	p->branch_set = true;
	wr(AC_CBCR + clock, p->branch | 1u);
	if (!ac_wait(AC_CBCR + clock, AC_OFF | 1, 1, 500) || !ac_pin_same(pin, p->mclk)) return ac_no(p, "its clock's branch");
	p->mclk_set = true;
	return ac_pin_set(pin, ac_gpio(p->mclk, 0x44, p->mclk.io)) || ac_no(p, "its clock's pin");
}

/* One step of the module's own power-up. The steps are its row's, which
 * its file was held against; the waits are part of them. */
static bool
ac_step(struct alioth_cam_power *p, const struct alioth_cam_step *s)
{
	const struct alioth_cam_part *part = ac_part(p);
	if (s->kind == AC_RESET) {
		p->reset_set = true;
		if (!ac_pin_set(part->at.reset, ac_gpio(p->reset, CFG_OUTPUT, s->value ? 2 : 0))) return ac_no(p, "its reset pin");
	} else if (s->kind == AC_CLOCK) {
		if (!ac_clock_on(p)) return false;
	} else {
		unsigned i = ac_supply_of(part, s->kind), all = 0;
		if (i == AC_SUPPLIES) return ac_no(p, "a supply it has not");
		if (!ac_supply_on(p, i)) return false;
		for (unsigned k = 0; k < AC_SUPPLIES; k++) all += part->supply[k].mv != 0;
		if (++p->supplied == all) ac_supplies_say(p);
	}
	if (s->wait) spin_us(s->wait);
	return true;
}

static bool
ac_power_sensor(struct alioth_cam_power *p)
{
	const struct alioth_cam_part *part = ac_part(p);
	const struct alioth_cam_cell *cell = &part->at;
	const vm_offset_t clock = ac_clock(p);
	if (!ac_wait(AC_CBCR + clock, AC_OFF | 1, AC_OFF, 0) || (rd(AC_CMD + clock) & 1)) return ac_no(p, "its clock is somebody's");
	p->mclk_cfg = rd(AC_CFG + clock);
	p->branch = rd(AC_CBCR + clock);
	p->reset = ac_pin(cell->reset);
	p->mclk = ac_pin(cell->pin);
	if ((p->mclk.cfg & 0x23cu) || ((p->reset.cfg & CFG_OUTPUT) && p->reset.io)) return ac_no(p, "its reset or clock pin is somebody's");

	/* Save all set points before the first write. Refuse to take
	 * over, or to disable on exit, any rail which was already on. */
	for (unsigned i = 0; i < AC_SUPPLIES; i++) {
		uint8_t *v = p->ldo[i].original;
		uint16_t reg = part->supply[i].base;
		if (!reg) continue;
		if (!ac_get(p, (uint16_t)(reg + 0x46), &v[3], 1) || (v[3] & 0x80) ||
		    !ac_get(p, (uint16_t)(reg + 0x45), &v[2], 1) || v[2] == 0xff ||
		    !ac_get(p, (uint16_t)(reg + 0x40), v, 2) || v[1] == 0xff ||
		    !ac_status(p, reg, false)) return ac_no(p, "an LDO of the PM8008 is on already, or does not answer");
	}

	for (unsigned i = 0; i < part->ups; i++) {
		if (!ac_step(p, &part->up[i])) return false;
	}
	uint8_t en;
	if (!ac_wait(AC_TITAN, AC_OFF | 1, AC_OFF, 0) || (rd(AC_CBCR + clock) & (AC_OFF | 1)) != 1 ||
	    (rd(AC_CFG + clock) & AC_XO_DIV) != 1 || (rd(AC_CMD + clock) & 1) ||
	    !ac_pin_same(cell->reset, ac_gpio(p->reset, CFG_OUTPUT, 2)) ||
	    !ac_pin_same(cell->pin, ac_gpio(p->mclk, 0x44, p->mclk.io)) ||
	    !ac_get(p, AC_CHIP, &en, 1) || en != (p->chip | 1)) return ac_no(p, "not as it was switched");
	for (unsigned i = 0; i < AC_SUPPLIES; i++) {
		const struct alioth_cam_supply *s = &part->supply[i];
		if (s->rail && !ac_rail_state(s->kind == AC_VIO ? p->observer : p->dig_observer, s, true)) return ac_no(p, "a rail has gone");
	}
	for (unsigned i = 0; i < AC_SUPPLIES; i++) {
		const struct alioth_cam_supply *s = &part->supply[i];
		uint8_t mv[2];
		if (!s->base) continue;
		if (!ac_status(p, s->base, true) ||
		    !ac_get(p, (uint16_t)(s->base + 0x40), mv, 2) ||
		    ((unsigned)mv[1] << 8 | mv[0]) != s->mv) return ac_no(p, "an LDO of the PM8008 has gone");
	}
	uint8_t where[2] = { (uint8_t)(cell->reg >> 8), (uint8_t)cell->reg }, id[2];
	for (unsigned i = 0; i < 20; i++) {
		if (ac_transfer(p, true, cell->address, where, 2, id, 2)) {
			p->id = (uint16_t)((uint16_t)id[0] << 8 | id[1]);
			return (p->id == cell->id && !p->pin_error) || ac_no(p, "another sensor than the one fitted");
		}
		spin_us(2000);
	}
	return ac_no(p, "its sensor does not answer");
}


/* Off is also the rollback of a partly acknowledged start, in the order of
 * the module's own power-down. Keep trying independent releases after an
 * error, without accessing a gated block. */
static bool
alioth_cam_power_off(struct alioth_cam_power *p)
{
	if (!p) return false;
	if (!p->active) return p->restored;
	const struct alioth_cam_part *part = ac_part(p);
	const struct alioth_cam_cell *cell = &part->at;
	const vm_offset_t clock = ac_clock(p);
	p->verified = false;
	bool ok = true;
	for (unsigned i = 0; i < part->downs; i++) {
		bool ours = true;
		switch (part->down[i].kind) {
		case AC_RESET:
			ours = p->reset_set;
			if (ours) ok &= ac_pin_set(cell->reset, ac_gpio(p->reset, CFG_OUTPUT, 0));
			break;
		case AC_CLOCK:
			ours = p->mclk_set || p->branch_set || p->cfg_set;
			if (p->mclk_set) ok &= ac_pin_set(cell->pin, p->mclk);
			if (p->branch_set) {
				if (ac_bus_running()) {
					wr(AC_CBCR + clock, rd(AC_CBCR + clock) & ~1u);
					ok &= ac_wait(AC_CBCR + clock, ~0u, p->branch, 500);
				} else {
					ok = false;
				}
			}
			if (p->cfg_set) ok &= ac_root(clock, p->mclk_cfg);
			break;
		default: {
			unsigned s = ac_supply_of(part, part->down[i].kind);
			if (s < AC_SUPPLIES) ok &= ac_supply_off(p, s);
			break;
		}
		}
		if (ours && part->down[i].wait) spin_us(part->down[i].wait);
	}
	if (p->reset_set) ok &= ac_pin_set(cell->reset, p->reset);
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
	say("camera: %s off stage=%u restored=%u\n", cell->chip, p->stage, (unsigned)p->restored);
	return p->restored;
}
static bool
ac_begin(struct alioth_cam_power *p, const struct hakios_board *b, bool owner, unsigned limit)
{
	if (!p || p->active || (p->ahb_set && !p->restored)) return false;
	const struct alioth_cam_part *part = ac_part(p);
	const struct alioth_cam_cell *cell = &part->at;
	*p = (struct alioth_cam_power){ .part = p->part, .limit = p->limit, .restored = true };
	if (leaving || !owner || !b || b != hakios_board() || !b->name || strcmp(b->name, "alioth") ||
	    b->clocks.gcc != 0x100000 || !alioth_cam_plan(b) || !gcc || limit > 4 ||
	    (limit != 1 && !camcc)) return false;
	if (limit >= 3) {
		const unsigned pins[] = { 48, 49, 77, cell->reset, cell->pin, cell->sda, cell->scl };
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
	    (limit == 4 && !alioth_imx582_cci_idle(rd(GPIO_CFG(cell->sda)), rd(GPIO_CFG(cell->scl))))) {
		say("camera: %s refused pins 48=%#x 49=%#x %u=%#x %u=%#x\n", cell->chip,
		    rd(GPIO_CFG(48)), rd(GPIO_CFG(49)), (unsigned)cell->sda, rd(GPIO_CFG(cell->sda)), (unsigned)cell->scl, rd(GPIO_CFG(cell->scl)));
		goto fail;
	}
	if (limit == 4 && !ac_rails_prepare(p)) goto fail;
	if (!ac_power_chip(p) || p->pin_error) goto fail;
	p->stage = 3;
	if (limit == 3) return true;
	if (!ac_power_sensor(p)) goto fail;
	p->verified = true;
	p->stage = 4;
	say("camera: %s mclk%u XO /1 running id=0x%04x verified=1\n", cell->chip, (unsigned)cell->mclk, (unsigned)p->id);
	return true;
fail:
	if (part != &alioth_cam_parts[0] && p->why) say("camera: %s stopped: %s\n", cell->chip, p->why);
	say("camera: %s start failed after stage=%u id=0x%04x\n", cell->chip, p->stage, (unsigned)p->id);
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
