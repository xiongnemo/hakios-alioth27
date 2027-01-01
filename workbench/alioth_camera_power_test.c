/* K40 IMX582 power and rollback. No hardware. Model ACKs at the I2C
 * transaction boundary and use the real TLMM offsets and RPMh requests. */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "board/board.h"

#ifdef NDEBUG
#error "alioth_camera_power_test requires assertions"
#endif

typedef uintptr_t vm_offset_t;
typedef uintptr_t vm_size_t;
static vm_offset_t gcc = 0x100000, camcc = 0xad00000, tlmm = 0xf100000, rsc = 0x18220000;
static bool leaving, busy, voted;
static unsigned writes, transfers, locks, tests;
static uint64_t elapsed, enabled_at, mclk_at, reset_at;
static struct hakios_board phone;
static char events[96];
static unsigned event_count;
static unsigned fail_write;
static bool hit_write;
static int observer;
static uint32_t gates[2], titan, branch, cmd, cfg;
static uint32_t pins[128][2], tcs[64];
static uint8_t pm[0x4700], initial[sizeof(pm)];
static unsigned id_reads;
static uint32_t rd(vm_offset_t address);
static void wr(vm_offset_t address, uint32_t v);
static void spin_us(uint32_t n) { elapsed += n; }
static void say(const char *msg, ...) { (void)msg; }
const struct hakios_board *hakios_board(void) { return &phone; }
static bool alioth_cam_plan(const struct hakios_board *b) { return b == &phone && !strcmp(b->soc, "sm8250"); }

#define HAKIOS_TLMM tlmm
#define HAKIOS_TIME_H
#include "board/tlmm.h"
static bool
alioth_cam_pair(vm_offset_t a, vm_offset_t b, uint32_t wanted)
{
	for (unsigned i = 0; i < 10; i++) {
		spin_us(10);
		if (rd(a) == wanted && rd(b) == wanted) return true;
	}
	return false;
}

#define RSC_TCS_BASE 0xd00
#define CMD_DB_SIZE 0x20000
#define CMD_DB_VRM 4
#define ARB_VERSION_5 0x50000000u
#define ARB_VERSION_7 0x70000000u
#define ARB_MAX_CHANNELS 512
#define SPMI_ID_OF(v) (((v) >> 8) & 0xfffu)
static struct { unsigned core, cnfg, observer, version, channels; } arb = { 1, 1, 1, ARB_VERSION_5, 32 };
static const struct cmd_db_entry { uint32_t address; } ldo = { 0x42000 };
static const void *cmd_db = &ldo;
static bool spmi_locked;
static void lock(void) { assert(!spmi_locked); spmi_locked = true; }
static void unlock(void) { assert(spmi_locked); spmi_locked = false; }
void hakios_rpmh_lock(void) { assert(!busy && !leaving); busy = true; locks++; }
void hakios_rpmh_unlock(void) { assert(busy); busy = false; }

enum failure {
	NONE, AHB, XO, DOMAIN, RESET77, PMIC, REVISION, CHIP, CHIP_ALREADY, BAD_ENABLE,
	RESET93, L7, L6, L2, OVER, ALLONES, WAIT, TCS_BUSY, TCS_READBACK, SPMI_DISABLED,
	SPMI_FAILED, SPMI_LIVE, SPMI_VOLTAGE, SPMI_OWNER, DB, DB_TYPE, CFG, UPDATE, BRANCH,
	MUX, RELEASE, CCI, WRONG_ID, STRETCH, ONE_RETRY, BAD_CFG, MCLK_BUSY, TITAN_BUSY, CLEANUP
};
static enum failure fault;

static const struct cmd_db_entry *
hakios_cmd_db_find(const void *db, uint32_t size, const char *key, unsigned kind, unsigned *n)
{
	assert(db == &ldo && size == CMD_DB_SIZE && !strcmp(key, "ldoc5") && kind == CMD_DB_VRM && !n);
	return fault == DB_TYPE ? NULL : &ldo;
}

static uint32_t
rpmh_resource(const char *key, uint16_t *levels, unsigned max, unsigned *n)
{
	assert(!strcmp(key, "ldoc5") && !levels && !max && !n);
	return fault == DB ? 0 : ldo.address;
}

static int
hakios_spmi_find(const void *a, unsigned id, bool *mine)
{
	assert(a == &arb && id == 0x444 && !mine);
	return observer;
}

static unsigned
hakios_spmi_channel_map(const void *a, unsigned c)
{
	assert(a == &arb && observer >= 0 && c == (unsigned)observer);
	return fault == SPMI_OWNER && voted ? 0 : 0x44400;
}
static vm_offset_t
hakios_spmi_observer(const void *a, unsigned c)
{
	assert(a == &arb && c == (unsigned)observer);
	return 123;
}

static const char *
hakios_spmi_read(vm_offset_t ch, uint8_t reg, uint8_t *b, unsigned n)
{
	assert(ch == 123 && spmi_locked);
	if (fault == SPMI_FAILED) return "denied";
	if (reg == 0x40) {
		assert(n == 2);
		b[0] = fault == SPMI_VOLTAGE ? 9 : 8;
		b[1] = 7;
	} else {
		assert(n == 1 && (reg == 0x46 || reg == 8));
		b[0] = (voted || fault == SPMI_LIVE) && fault != SPMI_DISABLED ? 0x80 : 0;
	}
	return NULL;
}

struct bus {
	const char *name;
	struct { unsigned sda, scl; bool careful, fault; } pins;
};
static bool i2c_transfer(struct bus *b, uint8_t addr, const uint8_t *out, unsigned n, uint8_t *in, unsigned count);

#include "board/alioth_camera_power.h"
/* (the main module's three LDOs: the other modules are camera_lens_test's) */
static const struct alioth_cam_supply *const ac_supply = alioth_cam_parts[0].supply;

static void mark(char c)
{
	assert(event_count + 1 < sizeof(events));
	events[event_count++] = c;
	events[event_count] = 0;
}

static uint32_t *
pin_cell(vm_offset_t a)
{
	unsigned n = (unsigned)((a & 0xfffff) >> 12);
	assert(n == 48 || n == 49 || n == 77 || n == 93 || n == 94 || n == 101 || n == 102);
	assert(a == (n < 50 ? 0xf500000u : 0xf900000u) + n * 4096u + (a & 4));
	return &pins[n][(a >> 2) & 1];
}

static uint32_t
rd(vm_offset_t a)
{
	if (a == AC_AHB) return gates[0];
	if (a == AC_XO) return gates[1];
	if (a == rsc) return 2u << 16;
	if (a >= rsc + RSC_TCS_BASE && a < rsc + RSC_TCS_BASE + 256) {
		unsigned o = (unsigned)(a - rsc - RSC_TCS_BASE);
		if (o == TCS_STATUS) return fault != TCS_BUSY;
		if (voted && fault == TCS_READBACK && o == TCS_CMD_DATA(0)) return 1801;
		return tcs[o / 4];
	}
	if (a >= tlmm) return *pin_cell(a);
	assert(gates[0] == 1 && gates[1] == 1);
	if (a == AC_TITAN) return titan;
	assert(titan & AC_OFF);
	if (a == AC_CBCR) return branch;
	if (a == AC_CFG) return cfg;
	assert(a == AC_CMD);
	return cmd;
}

static void
wr(vm_offset_t a, uint32_t v)
{
	writes++;
	if (a == AC_AHB || a == AC_XO) {
		unsigned index = a == AC_XO;
		assert((v & ~AC_OFF) <= 1);
		if ((v & 1) && fault == (index ? XO : AHB)) return;
		gates[index] = v & 1 ? 1 : AC_OFF;
		mark(index ? (v & 1 ? 'X' : 'x') : (v & 1 ? 'A' : 'a'));
		return;
	}
	if (a >= rsc + RSC_TCS_BASE && a < rsc + RSC_TCS_BASE + 256) {
		unsigned o = (unsigned)(a - rsc - RSC_TCS_BASE);
		assert((busy || leaving) && fault != TCS_BUSY);
		tcs[o / 4] = v;
		if (o == TCS_IRQ_CLEAR) tcs[TCS_IRQ_STATUS / 4] &= ~v;
		if (o == TCS_CONTROL && (v & TCS_CONTROL_TRIGGER)) {
			assert(tcs[TCS_CMD_ENABLE / 4] == 7 && tcs[TCS_WAIT_FOR_COMPLETION / 4] == 7);
			assert(tcs[TCS_CMD_ADDR(0) / 4] == 0x42000 && tcs[TCS_CMD_DATA(0) / 4] == 1800);
			assert(tcs[TCS_CMD_ADDR(1) / 4] == 0x42008 && tcs[TCS_CMD_DATA(1) / 4] == 7);
			assert(tcs[TCS_CMD_ADDR(2) / 4] == 0x42004 && tcs[TCS_CMD_DATA(2) / 4] == !voted);
			voted = !voted;
			mark(voted ? 'V' : 'v');
			if (!voted || fault != WAIT) tcs[TCS_IRQ_STATUS / 4] |= 1;
		}
		return;
	}
	if (a >= tlmm) {
		uint32_t *cell = pin_cell(a);
		if (a == GPIO_CFG(77)) {
			if (fault == RESET77 && v == 0x203) return;
			if (v == 0x203) enabled_at = elapsed;
			mark(v == 0x203 ? 'P' : 'p');
		}
		if (a == GPIO_CFG(93) && v != *cell) {
			if (fault == RESET93 && v == 0x200) return;
			mark(v == 0x200 ? 'R' : 'z');
		}
		if (a == GPIO_IO(93) && v != *cell) {
			if (fault == RELEASE && v) return;
			if (v) {
				assert(elapsed - mclk_at >= 1000 && pins[94][0] == 0x1844);
				reset_at = elapsed;
			}
			mark(v ? 'T' : 'r');
		}
		if (a == GPIO_CFG(94)) {
			assert(v == 0x1844 || v == 0x800);
			if (fault == MUX && v == 0x1844) return;
			if (v == 0x1844) {
				assert(branch == 1 && voted && !cmd && (cfg & AC_XO_DIV) == 1);
				mclk_at = elapsed;
			}
			mark(v == 0x1844 ? 'M' : 'm');
		}
		*cell = v;
		return;
	}
	assert(gates[0] == 1 && gates[1] == 1);
	if (a == AC_TITAN) {
		if (!(v & 1) && fault == DOMAIN) return;
		titan = v & 1 ? v & ~AC_OFF : v | AC_OFF;
		mark(v & 1 ? 'd' : 'D');
		return;
	}
	assert(titan & AC_OFF);
	if (a == AC_CBCR) {
		if (fault == BRANCH && (v & 1)) return;
		branch = v & 1 ? 1 : AC_OFF;
		mark(v & 1 ? 'B' : 'b');
	} else if (a == AC_CMD) {
		assert(v & 1);
		cmd = fault == UPDATE;
	} else {
		assert(a == AC_CFG && !cmd);
		if (fault == CFG && v != 0x3117) return;
		cfg = v;
		mark(v == 0x3117 ? 'f' : 'F');
	}
}

static bool
i2c_transfer(struct bus *b, uint8_t addr, const uint8_t *out, unsigned n, uint8_t *in, unsigned count)
{
	transfers++;
	assert((titan & AC_OFF) && pins[77][1] && (pins[77][0] & 0x23c) == 0x200);
	assert(b->pins.careful && b->pins.scl == b->pins.sda + 1);
	assert(n >= 2);
	unsigned reg = ((unsigned)out[0] << 8) | out[1];
	if (addr == 0x10) {
		assert(b->pins.sda == 101 && voted && pins[93][1] && elapsed - reset_at >= 2000);
		assert(reg == 0x16 && n == 2 && count == 2);
		id_reads++;
		if (fault == CCI || (fault == ONE_RETRY && id_reads == 1)) return false;
		if (fault == STRETCH) b->pins.fault = true;
		mark('I');
		in[0] = 5;
		in[1] = fault == WRONG_ID ? 0x86 : 0x82;
		return true;
	}
	assert(b->pins.sda == 48 && (addr == 8 || addr == 9));
	assert(reg < sizeof(pm) && reg + count <= sizeof(pm));
	assert(addr == 8 ? (reg == 0x0100 || reg == AC_CHIP) : reg > 0x4000);
	if (fault != CHIP_ALREADY) assert(elapsed - enabled_at >= 5000);
	if (fault == PMIC) return false;
	if (!count) {
		assert(n == 3 && !in);
		unsigned o = reg & 0xff, base = reg & ~255;
		if (addr == 9) {
			assert(base == 0x4600 || base == 0x4500 || base == 0x4100);
			assert(o == 0x40 || o == 0x41 || o == 0x45 || o == 0x46);
			assert(pins[93][0] == 0x200 && !pins[93][1]);
			if (o == 0x46) {
				if (fault == CLEANUP && base == 0x4100 && !(out[2] & 0x80)) return false;
				mark((char)('1' + (base - 0x4000) / 256));
				if (out[2] & 0x80) {
					unsigned mv = pm[base + 0x40] | (pm[base + 0x41] << 8);
					assert(mv == (base == 0x4600 ? 2900u : base == 0x4500 ? 1800u : 1100u));
					assert(pm[base + 0x45] == 0x27);
				}
			} else {
				assert(!(pm[base + 0x46] & 0x80));
			}
		} else {
			assert(reg == AC_CHIP);
			mark((out[2] & 1) ? 'E' : 'e');
		}
		pm[reg] = out[2]; /* A missed ACK does not mean the byte did not arrive. */
		if ((reg == fail_write || (fault == CHIP && reg == AC_CHIP)) && out[2] != initial[reg]) {
			hit_write = true;
			return false;
		}
		return true;
	}
	assert(in && n == 2);
	if (addr == 9 && (reg & 0xff) == 8) {
		bool on = !!(pm[reg + 0x3e] & 0x80);
		bool slow = (reg == 0x4608 && fault == L7) || (reg == 0x4508 && fault == L6) ||
		    (reg == 0x4108 && fault == L2);
		in[0] = !on ? 0 : slow ? 7 : fault == ALLONES ? 0xff : fault == OVER ? 0xa7 : 0x87;
		return true;
	}
	memcpy(in, pm + reg, count);
	return true;
}

static void
setup(enum failure f)
{
	phone = (struct hakios_board){
		.name = "alioth", .soc = "sm8250", .clocks.gcc = 0x100000,
		.pins = { .tlmm = 0xf100000, .tiles = { 0xf500000, 0xf900000 },
			.tile_ranges = 2, .tile_of = { { 48, 49, 0 }, { 77, 102, 1 } } }
	};
	fault = f;
	observer = 29;
	event_count = 0;
	events[0] = 0;
	writes = transfers = id_reads = locks = fail_write = 0;
	elapsed = enabled_at = mclk_at = reset_at = 0;
	hit_write = leaving = busy = spmi_locked = voted = false;
	memset(tcs, 0, sizeof(tcs));
	tcs[TCS_IRQ_ENABLE / 4] = 8;
	gates[0] = gates[1] = AC_OFF;
	titan = f == TITAN_BUSY ? 0x80000800 : 0x801;
	branch = f == MCLK_BUSY ? 1 : AC_OFF;
	cmd = 0;
	cfg = 0x3117;
	memset(pins, 0, sizeof(pins));
	pins[93][0] = pins[77][0] = 1;
	pins[94][0] = f == BAD_CFG ? 0x804 : 0x800;
	memset(pm, 0, sizeof(pm));
	pm[0x100] = f == REVISION ? 0 : 2;
	pm[AC_CHIP] = 2;
	if (f == CHIP_ALREADY) {
		pins[77][0] = 0x203;
		pins[77][1] = 2;
		pm[AC_CHIP] = 3;
	}
	for (unsigned i = 0; i < 3; i++) {
		unsigned base = ac_supply[i].base;
		pm[base + 0x40] = 0x11;
		pm[base + 0x41] = 9;
		pm[base + 0x45] = 0x24;
		pm[base + 0x46] = 1;
	}
	if (f == BAD_ENABLE) pm[0x4546] |= 0x80;
	memcpy(initial, pm, sizeof(pm));
	tests++;
}

static void
restored(struct alioth_cam_power *p)
{
	if (!p->restored) fprintf(stderr, "cleanup failed f=%d reg=%x events=%s\n", fault, fail_write, events);
	assert(!p->active && !p->verified && p->restored && alioth_cam_power_off(p));
	assert(!spmi_locked && !busy && !voted);
	assert(!tcs[TCS_CONTROL / 4] && !tcs[TCS_CMD_ENABLE / 4] && !tcs[TCS_IRQ_STATUS / 4]);
	assert(tcs[TCS_IRQ_ENABLE / 4] == 8);
	assert(!memcmp(pm, initial, sizeof(pm)));
	assert(gates[0] == AC_OFF && gates[1] == AC_OFF && titan == (fault == TITAN_BUSY ? 0x80000800 : 0x801));
	assert(!cmd && cfg == 0x3117 && branch == (fault == MCLK_BUSY ? 1 : AC_OFF));
	assert(pins[93][0] == 1 && !pins[93][1]);
	assert(pins[94][0] == (fault == BAD_CFG ? 0x804u : 0x800u) && !pins[94][1]);
	assert(pins[77][0] == (fault == CHIP_ALREADY ? 0x203u : 1u) && pins[77][1] == (fault == CHIP_ALREADY ? 2u : 0u));
}

static void
tried(enum failure f, unsigned reg)
{
	struct alioth_cam_power p = { 0 };
	setup(f);
	fail_write = reg;
	bool ok = alioth_cam_power_on(&p, &phone, true);
	assert(!reg || hit_write);
	assert(ok == (!reg && (f == NONE || f == CHIP_ALREADY || f == ONE_RETRY || f == CLEANUP)));
	if (ok) {
		assert(p.active && !p.restored && p.verified && p.id == 0x582 && p.stage == 4);
		assert(!alioth_cam_domain_on(&p) && !alioth_cam_power_on(&p, &phone, true));
		assert(locks == 1 && voted && !busy && id_reads == (f == ONE_RETRY ? 2u : 1u));
		if (f == NONE) assert(!strcmp(events, "AXDPER762VFBMTI"));
		assert(alioth_cam_power_off(&p) == (f != CLEANUP));
		if (f == NONE) assert(!strcmp(events, "AXDPER762VFBMTIrmbfv267zepdxa"));
	}
	if (f == RESET93 || f == UPDATE || f == CLEANUP) {
		if (p.restored || voted) fprintf(stderr, "f=%d restored=%d voted=%d events=%s\n", f, p.restored, voted, events);
		assert(!p.active && !p.restored && !p.verified && !voted);
		assert(gates[0] == AC_OFF && gates[1] == AC_OFF);
		assert(!alioth_cam_power_on(&p, &phone, true));
		if (f == CLEANUP) assert((pm[0x4146] & 0x80) && pm[0x4140] == (1100 & 0xff));
		return;
	}
	if (f == WRONG_ID) assert(p.id == 0x586 && id_reads == 1);
	if (f == CCI || f == STRETCH) assert(id_reads == 20);
	if (f == TCS_BUSY) assert(!p.vio_set);
	if (f == WAIT || f == TCS_READBACK) assert(p.vio_set && locks == 2);
	restored(&p);
}

int
main(void)
{
	for (unsigned f = NONE; f <= CLEANUP; f++) tried((enum failure)f, 0);
	for (unsigned i = 0; i < 3; i++) {
		for (unsigned j = 0; j < 4; j++) tried(NONE, ac_supply[i].base + ac_offsets[j]);
	}
	for (unsigned i = 1; i <= 4; i++) {
		setup(NONE);
		struct alioth_cam_power p = { .limit = i };
		assert(alioth_cam_power_on(&p, &phone, true) && p.stage == i && p.active);
		assert((transfers > 0) == (i >= 3) && p.verified == (i == 4) && voted == (i == 4));
		assert(alioth_cam_power_off(&p));
		restored(&p);
	}
	setup(NONE);
	struct alioth_cam_power p = { 0 };
	uint8_t reg[2] = { 0, 0x16 }, data[2];
	assert(!alioth_cam_power_on(&p, &phone, false));
	phone.pins.tiles[0] += 4096;
	assert(!alioth_cam_power_on(&p, &phone, true));
	assert(!writes && !transfers && !alioth_cam_cci(&p, reg, 2, data, 2));
	assert(alioth_cam_domain_on(&p) && p.stage == 2 && !p.verified);
	assert(alioth_cam_power_off(&p) && !transfers && !locks && !strcmp(events, "AXDdxa"));
	restored(&p);
	setup(NONE);
	pins[101][0] = CFG_OUTPUT;
	assert(!alioth_cam_power_on(&p, &phone, true) && !transfers);
	restored(&p);
	setup(NONE);
	observer = -1;
	assert(alioth_cam_power_on(&p, &phone, true) && p.observer < 0);
	assert(alioth_cam_cci(&p, reg, 2, data, 2) && data[0] == 5 && data[1] == 0x82);
	leaving = true;
	assert(alioth_cam_power_off(&p) && locks == 1);
	assert(!alioth_cam_cci(&p, reg, 2, data, 2));
	restored(&p);
	printf("alioth_camera_power_test: %u scenarios, 0 failed\n", tests);
	return 0;
}
