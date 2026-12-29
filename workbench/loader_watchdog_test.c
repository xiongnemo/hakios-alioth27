/*
 * The loader's watchdogs (arch/arm64/boot/src/watchdog.c), compiled as they are into a host program: a hypervisor that has one
 * or answers -1, and a model of the SoC's own block, which counts at 32765 Hz, is fed by one register and resets the phone at
 * its bite time. What must hold: nothing is touched unless the host asks; a block that does not count is not trusted; a loader
 * that stands still, or that the host has left, is reset; one that feeds it is not.
 *
 *   loader_watchdog_test SCENARIO
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"

#define CHECK(x) do { if (!(x)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

struct platform { const char *name; uint64_t watchdog; };
static const struct platform platform_qemu_virt = { "qemu-virt", 0 };
static const struct platform with = { "with", 0x17c10000 }, without = { "without", 0 };

static uint64_t now_us;                 /* the phone's time */
static uint64_t now_ticks;
#define READ_SYSREG(r) fake_##r
#define fake_CNTFRQ_EL0 19200000ull
#define fake_CNTVCT_EL0 (now_us * 192 / 10)
#define HOST_SILENCE_SECONDS 180
static uint64_t host_last_cmd;

/* the block: written and read through a cell each, looked at when time passes */
static uint32_t cell[6];
static uint64_t fed_us, writes;
static bool stuck, reset;
static bool bitten(void) { return (cell[2] & 1) && !stuck && (now_us - fed_us) * 32765 / 1000000 >= cell[5] && cell[5] != 0; }
static uint32_t *
reg(uint64_t at)
{
	CHECK(at >= 0x17c10000 && at < 0x17c10018 && (at & 3) == 0);
	unsigned i = (unsigned)(at - 0x17c10000) / 4;

	if (cell[1] != 0) {                     /* (the write before this one was to RST) */
		cell[1] = 0;
		fed_us = now_us;
	}
	if (i == 3) {
		cell[3] = (cell[2] & 1) && !stuck ? (uint32_t)((now_us - fed_us) * 32765 / 1000000) << 1 : 0;
	}
	writes++;
	return &cell[i];
}
#define WDT_REG(offset) (*(volatile uint32_t *)reg(PLAT->watchdog + (offset)))

static void
pass(uint64_t us)
{
	if (cell[1] != 0) {
		cell[1] = 0;
		fed_us = now_us;
	}
	for (uint64_t end = now_us + us; now_us < end; now_us += 1000) {
		reset |= bitten();
	}
}
static uint64_t stall(uint64_t us) { pass(us); return 0; }
static struct { uint64_t (*stall)(uint64_t); } services = { stall }, *BS = &services;

static bool hypervisor;
static unsigned pets;
#define smc_call(id, a, b, c, d) fake_smc(id)
static uint64_t
fake_smc(uint64_t id)
{
	pets += id == 0x86000007u;
	return hypervisor ? 0 : ~0ull;
}
static void print(const char *format, ...) { (void)format; }

static int str_eq(const char *a, const char *b) { return !strcmp(a,b); }
#include "src/watchdog.c"

/* a phone like the K40: nothing is touched at the start; asked, it is on for 30 s */
static void
on(const struct platform *p)
{
	PLAT = p;
	now_us = 5000000;
	wdt_arm();
	CHECK(writes == 0);
}

static void
stands_still(void)
{
	on(&with);
	CHECK(wdt_armed == 0 && soc_wdt_on() == NULL && wdt_armed == WDT_SOC && cell[2] == 1 && cell[5] == 982950 && cell[4] == cell[5]);
	pass(29000000);
	CHECK(!reset);
	pass(2000000);
	CHECK(reset);
}

static void
fed(void)
{
	on(&with);
	CHECK(soc_wdt_on() == NULL);
	for (int i = 0; i < 60; i++) {          /* five minutes, the host asking every now and then */
		host_last_cmd = READ_SYSREG(CNTVCT_EL0);
		wdt_pet();
		pass(5000000);
	}
	CHECK(!reset);
	wdt_set_ms(60000);                      /* more than the counter holds: 30 s */
	CHECK(cell[5] == 982950 && cell[2] == 1);
	pass(29000000);
	CHECK(!reset);
}

/* fed all the time, but the host has gone: three minutes, then the bite */
static void
host_gone(void)
{
	on(&with);
	CHECK(soc_wdt_on() == NULL);
	for (int i = 0; i < 35; i++) {
		wdt_pet();
		pass(5000000);
	}
	CHECK(!reset);
	for (int i = 0; i < 8; i++) {
		wdt_pet();
		pass(5000000);
	}
	CHECK(reset);
}

static void
does_not_count(void)
{
	on(&with);
	stuck = true;
	CHECK(soc_wdt_on() != NULL && wdt_armed == 0 && cell[2] == 0);
	wdt_pet();
	pass(60000000);
	CHECK(!reset);
}

static void
not_named(void)
{
	on(&without);
	CHECK(soc_wdt_on() != NULL && wdt_armed == 0 && writes == 0);
}

/* a kernel that takes this core: nobody would feed it */
static void
switched_off(void)
{
	on(&with);
	CHECK(soc_wdt_on() == NULL);
	soc_wdt_off();
	CHECK(wdt_armed == 0 && cell[2] == 0);
	pass(60000000);
	CHECK(!reset);
}

/* a phone whose hypervisor has one keeps that, and the SoC's is left alone */
static void
hypervisors(void)
{
	hypervisor = true;
	on(&with);
	CHECK(wdt_armed == WDT_HYPERVISOR && soc_wdt_on() != NULL && writes == 0);
	unsigned was = pets;

	wdt_pet();
	soc_wdt_off();
	CHECK(pets == was + 1 && wdt_armed == WDT_HYPERVISOR && writes == 0);
}

static const struct platform k40 = { "alioth", 0x17c10000 };
#define WALL_BASE "bootcpu=7 battery=1 rd=md0 charger_look=1 "
#define WALL_TIMED WALL_BASE "loader_return_after=900 "
#define WALL_RUN WALL_TIMED "alioth_wall=1"

static void
wall_guard(void)
{
	static const char *bad[] = {
		WALL_RUN " alioth_wall=1", WALL_RUN " alioth_wall=0", WALL_TIMED "alioth_wall=11",
		WALL_TIMED "alioth_wall", WALL_BASE "alioth_wall=1", WALL_RUN " rd=md1", WALL_RUN " ufs=2",
		WALL_RUN " root_apfs=1", WALL_RUN " var_apfs=1", WALL_RUN " var_store=1",
		WALL_RUN " ufs_write=1", WALL_RUN " loader_return_after=900", WALL_RUN " bootcpu=0",
		WALL_RUN " return_panic=0", WALL_RUN " return_cpu=7", WALL_RUN " dsu_name=x",
		WALL_RUN " charger_look=1", WALL_RUN " battery=1", WALL_RUN "x",
		WALL_BASE "loader_return_after=0900 alioth_wall=1", WALL_BASE "loader_return_after=900x alioth_wall=1",
		WALL_BASE "loader_return_after=18446744073709552516 alioth_wall=1",
		WALL_BASE "loader_return_after alioth_wall=1",
		"loader_return_after=900 alioth_wall=1 bootcpu=7 rd=md0 battery=1",
		"loader_return_after=900 alioth_wall=1 bootcpu=7 rd=md0 charger_look=1",
		"loader_return_after=900 alioth_wall=1 bootcpu=7 battery=1 charger_look=1",
		"loader_return_after=900 alioth_wall=1 rd=md0 battery=1 charger_look=1"
	};
	on(&k40);
	CHECK(wall_request(WALL_TIMED,900,1)==0 && wall_request(WALL_TIMED "alioth_wall=0",900,1)==0);
	CHECK(wall_request(WALL_TIMED "xalioth_wall=1",900,1)==0);
	CHECK(wall_request(WALL_RUN,900,1)<0 && writes==0);
	CHECK(soc_wdt_on()==NULL);
	uint64_t prior = writes;
	for (unsigned i=0;i<sizeof(bad)/sizeof(*bad);i++) CHECK(wall_request(bad[i],900,1)<0);
	CHECK(wall_request(WALL_RUN,900,0)<0 && wall_request(WALL_RUN,60,1)<0);
	CHECK(wall_request(WALL_BASE "loader_return_after=59 alioth_wall=1",59,1)<0);
	CHECK(wall_request(WALL_BASE "loader_return_after=1201 alioth_wall=1",1201,1)<0);
	PLAT=&with;
	CHECK(wall_request(WALL_RUN,900,1)<0 && !wall_reset_needed() && writes==prior);
}

static void
wall_return(void)
{
	on(&k40);
	CHECK(soc_wdt_on()==NULL && wall_request(WALL_RUN " charger_type=1",900,1)==1);
	for (unsigned i=0;i<180;i++) {
		wdt_pet();
		pass(5000000);
	}
	CHECK(!reset && wall_reset_needed() && !wall_reset_needed());
}

static void
wall_lease(void)
{
	on(&k40);
	CHECK(soc_wdt_on()==NULL && wall_request(WALL_RUN,900,1)==1);
	for (unsigned i=0;i<196;i++) {
		if (i>180) host_last_cmd=READ_SYSREG(CNTVCT_EL0);   /* even a chatty host cannot extend it */
		wdt_pet();
		pass(5000000);
	}
	CHECK(!reset);
	wdt_pet();
	pass(6000000);
	CHECK(reset);
}

static void
wall_stall(void)
{
	on(&k40);
	CHECK(soc_wdt_on()==NULL && wall_request(WALL_RUN,900,1)==1);
	wdt_pet();
	pass(31000000);
	CHECK(reset);
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } all[] = { { "stands_still", stands_still }, { "fed", fed },
		{ "host_gone", host_gone }, { "does_not_count", does_not_count }, { "not_named", not_named },
		{ "switched_off", switched_off }, { "hypervisors", hypervisors },
		{ "wall_guard", wall_guard }, { "wall_return", wall_return }, { "wall_lease", wall_lease },
		{ "wall_stall", wall_stall } };

	for (unsigned i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
		if (argc < 2) {
			printf("%s\n", all[i].name);
		} else if (strcmp(argv[1], all[i].name) == 0) {
			all[i].run();
			printf("%-32s ok\n", argv[1]);
			return 0;
		}
	}
	return argc < 2 ? 0 : 2;
}
