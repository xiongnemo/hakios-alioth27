/*
 * The fuel gauge's driver itself (drivers/board/fuel_gauge.c), run as a host program: the kernel's interfaces are
 * workbench/fakekernel, the registers a model of the SoC's PMIC arbiter (spmi_model.h) with the gauge's and the
 * charger's four blocks behind it, and what the driver hands on is caught here in place of board/battery.c.
 *
 *   fuel_gauge_driver_test SCENARIO      one scenario a process: the driver keeps what it found in statics
 */
#include <unistd.h>

#include "fakekernel.h"

extern char log_text[];

#include "spmi_model.h"

static struct spmi_peripheral charge_model, info_model, charger_model, usb_model;

uint32_t hakios_test_rd(vm_offset_t address) { return spmi_model_rd(address); }
void hakios_test_wr(vm_offset_t address, uint32_t value) { spmi_model_wr(address, value); }
vm_offset_t ml_io_map(vm_offset_t phys, vm_size_t size __unused) { return phys; }

static int bus_held;
void hakios_spmi_lock(void) { bus_held++; }
void hakios_spmi_unlock(void) { bus_held--; }

#pragma GCC diagnostic ignored "-Wformat"
#define KERNEL 1
#define HAKIOS_MMIO_TEST 1
#include "board/board.c"
#include "board/fuel_gauge.c"

static int failures_seen;
#define CHECK(cond, ...) do { if (!(cond)) { failures_seen++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

/* board/battery.c's side */
static struct hakios_battery_state told;
static unsigned times_told, times_looked;
static const char *reporter;
void hakios_battery_report(const struct hakios_battery_state *state) { told = *state; times_told++; }
void hakios_battery_reporter(const char *name) { reporter = name; }
int hakios_battery_temperature(void) { times_looked++; return -273; }

static void
bytes(struct spmi_peripheral *p, uint8_t reg, uint8_t low, uint8_t high)
{
	p->reg[reg] = low;
	p->reg[reg + 1] = high;
}

/* a phone: 50 %, 4003.8 mV, 250 mA out of the battery, nothing plugged in; another system's channels first */
static void
phone(const char *name)
{
	const struct hakios_board *b;

	board = name;
	boot_args = "battery=1";
	b = hakios_board();
	if (b == NULL) {
		return;
	}
	spmi.core = b->spmi.core;
	spmi.cnfg = b->spmi.cnfg;
	spmi.channels = b->spmi.channels;
	spmi.ee = b->spmi.ee;
	spmi.observer = b->spmi.observer + 0x10000 * spmi.ee;
	charge_model.id = b->fuel_gauge.charge;
	info_model.id = b->fuel_gauge.info;
	charger_model.id = b->fuel_gauge.charger;
	usb_model.id = b->fuel_gauge.usb;
	spmi_channel(3, &charge_model, 5);
	spmi_channel(7, &charge_model, spmi.ee);
	spmi_channel(9, &info_model, spmi.ee);
	spmi_channel(11, &charger_model, spmi.ee);
	spmi_channel(12, &usb_model, 5);        /* (read through another system's channel: reading is anybody's) */
	bytes(&charge_model, 0x09, 128, 128);
	bytes(&info_model, 0xa0, 0x20, 0x80);
	bytes(&info_model, 0xa2, 0x00, 0x02);
}

static void
no_write(void)
{
	CHECK(spmi.writes == 0 && spmi.denied == 0 && charge_model.writes + info_model.writes + charger_model.writes + usb_model.writes == 0,
	    "the driver wrote to the PMIC (%u writes, %u refused)", spmi.writes, spmi.denied);
	CHECK(spmi.elsewhere == 0, "the driver read or wrote where nothing of the arbiter is (%u)", spmi.elsewhere);
	CHECK(bus_held == 0, "the bus given back as often as it was taken (%d)", bus_held);
}

/* ---- scenarios ---------------------------------------------------------------------------------- */

static void
reads_the_battery(void)
{
	phone("phone-keys");
	CHECK(fg_find(), "found: %s", log_text);
	CHECK(logged("the PMX300's fuel gauge on channels 7 and 9, the charger on 11, the USB port on 12"), "said: %s", log_text);
	CHECK(reporter != NULL && strcmp(reporter, "the PMX300's fuel gauge") == 0, "whose readings they are");
	CHECK(fg_poll(true) && times_told == 1, "a reading handed on");
	CHECK(told.size == sizeof(told) && told.percent_hundredths == 5000, "the charge: %d", told.percent_hundredths);
	CHECK(told.voltage_uv == 4003896, "the voltage: %d", told.voltage_uv);
	CHECK(told.current_ua == -249999, "out of the battery is less than 0: %d", told.current_ua);
	CHECK(told.temperature_hundredths == -27300, "the temperature is not known: %d", told.temperature_hundredths);
	CHECK(told.present == 1 && told.external == 0 && told.status == 2, "there, no charger, giving charge: %d %d %d", told.present,
	    told.external, told.status);
	CHECK(logged("battery: 50% (raw 0x80), 4003 mV, -249 mA, battery 1, charger 0, status 2"), "said: %s", log_text);
	no_write();
}

/* the ends of the vendor's scale: only 255 is full, only 0 is empty */
static void
the_scale(void)
{
	static const struct { uint8_t raw; int percent; } points[] = { { 0, 0 }, { 1, 1 }, { 2, 1 }, { 128, 50 }, { 253, 98 }, { 254, 99 }, { 255, 100 } };

	phone("phone-keys");
	CHECK(fg_find(), "found");
	for (unsigned i = 0; i < sizeof(points) / sizeof(points[0]); i++) {
		bytes(&charge_model, 0x09, points[i].raw, points[i].raw);
		CHECK(fg_poll(false) && told.percent_hundredths == points[i].percent * 100, "%u is %d: %d", points[i].raw, points[i].percent,
		    told.percent_hundredths);
	}
	no_write();
}

/* a small charge current: 16 bits with a sign. Taken as 15, 0xffe8 is a discharge of 16 A (seen on the K40, 16.5) */
static void
charging(void)
{
	static const struct { uint8_t state; int status; } states[] = { { 0, 3 }, { 1, 1 }, { 3, 1 }, { 4, 1 }, { 5, 4 }, { 6, 3 }, { 7, 3 }, { 0xf3, 1 } };

	phone("phone-keys");
	bytes(&info_model, 0xa2, 0xe8, 0xff);
	usb_model.reg[0x10] = 0x10;
	CHECK(fg_find(), "found");
	for (unsigned i = 0; i < sizeof(states) / sizeof(states[0]); i++) {
		charger_model.reg[0x06] = states[i].state;
		CHECK(fg_poll(false) && told.external == 1 && told.status == states[i].status, "state %#x is %d: %d", states[i].state,
		    states[i].status, told.status);
		CHECK(told.current_ua == 11718, "11.7 mA into the battery: %d", told.current_ua);
	}
	usb_model.reg[0x10] = 0xef;             /* the port's other bits say nothing of a plug */
	CHECK(fg_poll(false) && told.external == 0 && told.status == 2, "pulled out: %d %d", told.external, told.status);
	no_write();
}

/* the gauge writes a new charge between the two bytes' reads: not a charge, and nothing is handed on */
static void
copies_differ(void)
{
	phone("phone-keys");
	bytes(&charge_model, 0x09, 128, 127);
	CHECK(fg_find() && !fg_poll(true) && times_told == 0, "not handed on");
	CHECK(logged("its two copies differ (1 of 1 reads)") && times_looked == 1, "said, and looked at for quiet: %s", log_text);
	no_write();
}

/* one dropped transfer is asked again; two in a row are a reading missed, not a charge of 0 */
static void
dropped(void)
{
	phone("phone-keys");
	CHECK(fg_find(), "found");
	spmi.drop_reads = 1;
	CHECK(fg_poll(false) && told.percent_hundredths == 5000, "asked again");
	times_told = 0;
	spmi.drop_reads = 2;
	CHECK(!fg_poll(true) && times_told == 0 && logged("the transfer was dropped"), "not handed on: %s", log_text);
	no_write();
}

/* the port not answering for once does not pull the charger out; the charger not answering is no charge going in */
static void
silent_charger(void)
{
	phone("phone-keys");
	usb_model.reg[0x10] = 0x10;
	charger_model.reg[0x06] = 3;
	CHECK(fg_find() && fg_poll(false) && told.external == 1 && told.status == 1, "charging");
	usb_model.silent = true;
	CHECK(fg_poll(false) && told.external == 1 && told.status == 1, "still plugged in: %d %d", told.external, told.status);
	charger_model.silent = true;
	CHECK(fg_poll(false) && told.external == 1 && told.status == 3, "not charging, as far as is known: %d", told.status);
	no_write();
}

/* no battery: the readings of nothing are not taken for a voltage */
static void
no_battery(void)
{
	phone("phone-keys");
	info_model.reg[0x07] = 0x02;
	CHECK(fg_find() && fg_poll(false) && told.present == 0 && told.voltage_uv == 0 && told.current_ua == 0, "%d %d %d", told.present,
	    told.voltage_uv, told.current_ua);
	no_write();
}

/* a tree whose charger has no channel: the gauge alone is read */
static void
gauge_alone(void)
{
	phone("phone-keys");
	spmi.map[11] = spmi.map[12] = 0;
	CHECK(fg_find() && logged("the charger on -1, the USB port on -1"), "said: %s", log_text);
	CHECK(fg_poll(false) && told.percent_hundredths == 5000 && told.external == 0 && told.status == 2, "the charge");
	no_write();
}

static void
no_gauge(void)
{
	phone("phone-keys");
	spmi.map[9] = 0;
	CHECK(!fg_find() && reporter == NULL && spmi.transfers == 0, "not read");
	CHECK(logged("no channel of the arbiter is the PMX300's fuel gauge (0x350, 0x352)"), "said: %s", log_text);
	no_write();
}

/* off without battery=1, and on a board that does not list it: not a read, not a word */
static void
off_when_not_asked(void)
{
	phone("phone-keys");
	boot_args = "";
	hakios_fuel_gauge_init();
	boot_args = "battery=0";
	hakios_fuel_gauge_init();
	CHECK(spmi.transfers == 0 && log_text[0] == 0 && reporter == NULL, "said: %s", log_text);
	no_write();
}

static void
board_without(void)
{
	phone("phone-cmd");
	hakios_fuel_gauge_init();
	CHECK(spmi.transfers == 0 && log_text[0] == 0 && reporter == NULL, "said: %s", log_text);
	no_write();
}

static void
rest_off(void)
{
	phone("alioth");
	rest_start();
	CHECK(!rest_enabled(), "opt in");
	boot_args = "battery=1 power_rest=2";
	rest_start();
	CHECK(!rest_enabled(), "exact value");
	no_write();
}

static void
rest_foreign(void)
{
	phone("phone-keys");
	boot_args = "battery=1 power_rest=1 power_polls=1";
	rest_start();
	CHECK(!rest_enabled() && !hakios_polls_enabled, "board scope");
	no_write();
}

static void
rest_window(void)
{
	phone("alioth");
	boot_args = "battery=1 power_rest=1";
	CHECK(fg_find(), "find");
	rest_start();
	CHECK(rest_enabled(), "alioth");
	/* fake absolute ticks are ns */
	const uint64_t sec = 1000000000;
	fake_cores = 2;
	fake_idle_kept = true;
	rest_sample(sec, true, 10000, 0, 0);
	hakios_rest_light = 4 + REST_LIT;
	rest_change_at(1, 2 * sec);
	rest_change_at(5, 7 * sec);
	rest_job(1920000, 0);
	for (unsigned i = 1; i <= 5; i++) rest_sample((i * 5 + 1) * sec, true, 400000, 0, 0);
	CHECK(!logged("power-rest:"), "no early line");
	rest_sample(31 * sec, true, -200000, 1, 1);
	CHECK(logged("power-rest: ms=30000 avg_out_ua=300000 n=6 bad=0 usb=2 charging=2 suspend=hw-only light=2"),
	    "net current and mixed supply: %s", log_text);
	CHECK(!logged("power-polls:") && !hakios_polls_enabled, "separate opt in");
	CHECK(logged("gpu_ms_1_5=5000,0,0,0,24000 unknown=1000 work_us=100000 lost=0"), "closed and open rows: %s", log_text);
	CHECK(logged("seq=1 out_ua=400000,400000,400000,400000,400000,-200000 end"), "unaveraged samples");
	rest_job(0, 4);
	fake_idle_kept = false;
	rest_sample(61 * sec, false, 123, -1, -1);
	CHECK(logged("seq=2 out_ua=- end") && logged("avg_out_ua=na n=0 bad=1 usb=-1 charging=-1"), "no fabricated zero");
	CHECK(logged("cpu_idle_ms=-1,-1,-1,-1,-1,-1,-1,-1 gpu_ms_1_5=0,0,0,0,30000 unknown=0 work_us=0 lost=4"),
	    "unavailable / crossing an edge: %s", log_text);
	hakios_rest_gpu.version++;
	rest_sample(91 * sec, true, 0, 0, 0);
	CHECK(logged("gpu_ms_1_5=-1,-1,-1,-1,-1 unknown=-1"), "writer in flight");
	no_write();
}

static void
rest_sleep_windows(void)
{
	phone("alioth");
	boot_args = "battery=1 power_rest=1 gpu_rest=2";
	rest_start();
	const uint64_t ms = 1000000;
	hakios_rest_light = REST_LIT;
	rest_change_at(1, ms);
	rest_sample(ms, true, 0, 0, 0);
	for (unsigned i = 1; i <= 12; ++i) {
		/* The same sleep straddles the edge between the two windows. */
		if (i == 1) {
			rest_state_at(REST_GX_SWITCH, 2001 * ms);
			rest_state_at(REST_GX_ASLEEP, 2004 * ms);
		}
		if (i == 7) {
			rest_state_at(REST_GX_SWITCH, 33001 * ms);
			rest_change_at(1, 33026 * ms);
		}
		rest_sample((1 + i * 5000) * ms, true, 250000, 0, 0);
	}
	CHECK(logged("gpu_ms_1_5=2000,0,0,0,0 unknown=0 gx_off_ms=27997 gx_switch_ms=3"), "sleep entry: %s", log_text);
	CHECK(logged("gpu_ms_1_5=26975,0,0,0,0 unknown=0 gx_off_ms=3000 gx_switch_ms=25"), "wake: %s", log_text);
	rest_change_at(6, 60002 * ms);
	CHECK(hakios_rest_gpu.level == 0, "invalid OPP cannot be counted as GX off");
	no_write();
}

static void
rest_counts(void)
{
	phone("alioth");
	boot_args = "battery=1 power_polls=1";
	rest_start();
	rest_count(REST_CPU_LOOK);
	CHECK(!hakios_polls_enabled && !hakios_polls[REST_CPU_LOOK], "needs the gauge windows");
	boot_args = "battery=1 power_rest=1 power_polls=2";
	rest_start();
	CHECK(!hakios_polls_enabled, "only one");
	boot_args = "battery=1 power_rest=1 power_polls=1";
	rest_start();
	hakios_polls[REST_CPU_LOOK] = UINT32_MAX;
	rest_sample(0, true, 0, 0, 0);
	for (unsigned i = 1; i <= 6; i++) rest_sample(i * 5000000000ull, true, 400000, 0, 0);
	CHECK(logged("power-polls: seq=1 ms=30000 cpu=0 adsp=0 slpi=0 mhi=0"), "paired with the gauge window");
	rest_count(REST_CPU_LOOK);
	for (unsigned i = 0; i < 2; i++) rest_count(REST_ADSP_LOOK);
	for (unsigned i = 0; i < 3; i++) rest_count(REST_SLPI_LOOK);
	for (unsigned i = 0; i < 4; i++) rest_count(REST_MHI_LOOK);
	rest_count(REST_WQ_TIMEOUT);
	rest_count(REST_WQ_TIMEOUT);
	rest_count(REST_WQ_OTHER);
	rest_sample(60000000000ull, true, 0, 1, 1);
	CHECK(logged("power-polls: seq=2 ms=30000 cpu=1 adsp=2 slpi=3 mhi=4 wq_timeout=2 wq_other=1 end"), "delta through counter wrap");
	CHECK(logged("usb=2 charging=2"), "source change still marked");
	rest_sample(90000000000ull, true, 0, 1, 1);
	CHECK(logged("power-polls: seq=3 ms=30000 cpu=0 adsp=0 slpi=0 mhi=0"), "no double counting");
	no_write();
}

static void
rest_polls(void)
{
	phone("alioth");
	boot_args = "battery=1 power_rest=1";
	CHECK(fg_find(), "find");
	rest_start();
	CHECK(fg_poll(false) && fg_poll(false), "two valid");
	CHECK(meter.sum == 249999 && meter.good == 1 && meter.usb == 0, "gauge sign");
	bytes(&info_model, 0xa2, 0, 0);
	bytes(&usb_model, USB_STATE, USB_PLUGGED, 0);
	bytes(&charger_model, CHARGER_STATE, 3, 0);
	CHECK(fg_poll(false) && meter.good == 2 && meter.sum == 249999 && meter.usb == 2 && meter.charger == 2,
	    "current zero counts, a charger appeared");
	bytes(&info_model, FG_INFO_STATUS, FG_INFO_MISSING, 0);
	CHECK(fg_poll(false) && meter.bad == 1 && meter.good == 2, "missing pack");
	bytes(&charge_model, FG_CHARGE, 1, 2);
	CHECK(!fg_poll(false) && meter.bad == 2 && meter.usb == -1 && meter.charger == -1, "missed read");
	no_write();
}

/* K40's SMB5 blocks. Extra channels belong to a different EE and
 * may be observed. They must never receive writes. */
static struct spmi_peripheral dcdc_model = { .id = 0x211 }, misc_model = { .id = 0x216 };

static void
charger_phone(void)
{
	phone("alioth");
	boot_args = "battery=1 charger_look=1";
	spmi_channel(14, &dcdc_model, 4);
	spmi_channel(15, &misc_model, 5);
	usb_model.reg[0x10] = 0x10;
	bytes(&usb_model, 0x07, 3, 0xc8);  /* done, QC, DCP + QC3, reserved bit */
	usb_model.reg[0x70] = 60;
	dcdc_model.reg[0x06] = 50;
	dcdc_model.reg[0x07] = 42;       /* a different part's ICL result */
	dcdc_model.reg[0x08] = 37;
	dcdc_model.reg[0x0a] = 1;
	charger_model.reg[0x06] = 3;
	charger_model.reg[0x0d] = 0xe0;
	charger_model.reg[0x61] = 120;
	charger_model.reg[0x70] = 86;
	bytes(&misc_model, 0x07, 0xf1, 2);
	bytes(&misc_model, 0x09, 4, 8);
}

static void
charger_off(void)
{
	charger_phone();
	boot_args = "battery=1";
	CHECK(fg_find(), "gauge");
	charger_look_start();
	CHECK(!look.enabled && fg_poll(false) && spmi.transfers == 6, "only normal reads");
	boot_args = "battery=1 charger_look=2 charger_type=2";
	charger_look_start();
	CHECK(!look.enabled && fg_poll(false) && spmi.transfers == 12 && !logged("charger-look:"), "no other mode");
	no_write();
}

static void
charger_foreign(void)
{
	phone("phone-keys");
	boot_args = "battery=1 charger_look=1 charger_type=1";
	usb_model.reg[0x10] = 0x10;
	bytes(&usb_model, 0x07, 1, 8);
	CHECK(fg_find(), "gauge");
	charger_look_start();
	CHECK(!look.enabled && fg_poll(false) && spmi.transfers == 6 && !told.usb_type && !logged("charger-look:"), "alioth only");
	no_write();
}

static void
charger_sample(void)
{
	charger_phone();
	CHECK(fg_find(), "gauge");
	charger_look_start();
	CHECK(look.enabled && fg_poll(false) && !wall_history.enabled && !wall_history.count, "first sample");
	CHECK(logged("charger-look: poll=1 event=first usb=1 report=sent status=1 apsd=HVDCP3 raw=3/200"), "%s", log_text);
	CHECK(logged("icl_cfg_ma=3000 icl_max_ma=2500 aicl_done=1 aicl_ma=1850 fcc_ma=6000 ibat_ua=-249999 vbat_uv=4003896 fv_mv=4460"),
	    "set limits differ from net current: %s", log_text);
	CHECK(logged("temp_c=unknown temp_bits=32/1/2/4/8 bq25970=unknown end\n"), "no invented measurements");
	unsigned n = spmi.transfers;
	for (unsigned i = 0; i < 11; i++) CHECK(fg_poll(false), "poll %u", i);
	CHECK(spmi.transfers == n + 6*11 && !logged("event=minute"), "no extra reads before minute");
	bytes(&info_model, 0xa2, 0xe8, 0xff);
	dcdc_model.reg[0x0a] = 0x40;
	bytes(&usb_model, 0x07, 0, 8);
	CHECK(fg_poll(false) && logged("poll=13 event=minute usb=1 report=sent status=1 apsd=pending") &&
	    logged("aicl_done=0 aicl_ma=-1 fcc_ma=6000 ibat_ua=11718"), "reject stale result");
	CHECK(times_told == 13 && told.current_ua == 11718 && told.usb_type == 0 && told.temperature_hundredths == -27300,
	    "unchanged Darwin readings");
	no_write();
}

static void
charger_edges(void)
{
	charger_phone();
	CHECK(fg_find(), "gauge");
	charger_look_start();
	CHECK(fg_poll(false) && look.usb == 1 && told.external, "first");
	usb_model.silent = true;
	CHECK(fg_poll(false) && look.usb == 1 && told.external && !logged("event=unplug"), "a lost read is not a removal");
	usb_model.silent = false;
	usb_model.reg[0x10] = 0;
	CHECK(fg_poll(false) && !told.external && logged("poll=3 event=unplug usb=0 report=sent status=2 apsd=none") &&
	    logged("icl_max_ma=-1 aicl_done=-1 aicl_ma=-1"), "ignore old APSD and DCDC status");
	usb_model.reg[0x10] = 0x10;
	bytes(&usb_model, 0x07, 1, 4);
	bytes(&charge_model, 0x09, 128, 127);
	CHECK(!fg_poll(false) && times_told == 3 && !plugged && logged("poll=4 event=plug usb=1 report=none status=-1 apsd=CDP") &&
	    logged("ibat_ua=na vbat_uv=-1"), "a lost gauge round does not fabricate a report");
	bytes(&charge_model, 0x09, 128, 128);
	CHECK(fg_poll(false) && told.external && times_told == 4 && !logged("poll=5 event="), "only one line per change");
	no_write();
}

static void
charger_missing(void)
{
	charger_phone();
	spmi.map[14] = 0;
	misc_model.silent = true;
	usb_model.reg[0x70] = 101;
	charger_model.reg[0x61] = 161;
	charger_model.reg[0x70] = 120;
	bytes(&info_model, FG_INFO_STATUS, FG_INFO_MISSING, 0);
	CHECK(fg_find(), "gauge");
	charger_look_start();
	CHECK(fg_poll(false) && logged("icl_cfg_ma=-1 icl_max_ma=-1 aicl_done=-1 aicl_ma=-1 fcc_ma=-1 ibat_ua=na vbat_uv=-1 fv_mv=-1") &&
	    logged("temp_bits=32/-1/-1/-1/-1"), "absent channels and out of range values: %s", log_text);
	no_write();
}

static void
charger_history(void)
{
	charger_phone();
	boot_args = "battery=1 charger_look=1 alioth_wall=1";
	CHECK(fg_find(), "gauge");
	charger_look_start();
	CHECK(fg_poll(false) && wall_history.count == 1 && !logged("charger-prev:"), "no early replay");
	unsigned n = spmi.transfers;
	for (unsigned i=0; i<11; i++) CHECK(fg_poll(false), "poll");
	CHECK(spmi.transfers == n + 66 && wall_history.count == 1, "no extra reads");
	usb_model.reg[0x10] = 0;
	CHECK(fg_poll(false) && wall_history.count == 2 && !logged("charger-prev:"), "unplug");
	usb_model.reg[0x10] = 0x10;
	CHECK(fg_poll(false) && logged("charger-prev: poll=1 usb=1 pct=50 status=1 apsd=HVDCP3 cfg/max/done/ma=3000/2500/1/1850") &&
	    logged("charger-prev: poll=13 usb=0 pct=50 status=2 apsd=none"), "plug replays original numbers: %s", log_text);
	for (unsigned i=0; i<288; i++) CHECK(fg_poll(false), "wrap");
	CHECK(wall_history.count == 24 && wall_history.next == 3, "24 entries only");
	CHECK(!strncmp(wall_history.lines[3],"poll=25 ",8), "oldest after wrap");
	no_write();
}

static void
charger_types(void)
{
	static const struct { uint8_t status, result; int type; } cases[] = {
		{0, 8, 0}, {17, 1, 1}, {1, 4, 3}, {1, 8, 2}, {1, 0x88, 2},
		{3, 8, 2}, {3, 0x28, 2}, {3, 0x48, 2}, {3, 0xc8, 2},
		{1, 2, 0}, {1, 16, 0}, {1, 9, 0}, {3, 1, 0}, {1, 0x40, 0}, {255, 255, 0}
	};
	charger_phone();
	boot_args = "battery=1 charger_type=1";
	CHECK(fg_find(), "gauge");
	charger_look_start();
	for (unsigned i = 0; i < sizeof(cases)/sizeof(*cases); i++) {
		unsigned n = spmi.transfers;
		bytes(&usb_model, 0x07, cases[i].status, cases[i].result);
		CHECK(fg_poll(false) && told.external && told.status == 1 && told.usb_type == cases[i].type,
		    "APSD %u expected %d got %d", i, cases[i].type, told.usb_type);
		CHECK(spmi.transfers == n + 7 && !told.usb_current_ua && !told.usb_voltage_uv,
		    "one extra observer read, no invented current, voltage or PD");
	}
	CHECK(!look.enabled && !logged("charger-look:") && logged("charger-type:"), "independent switches");
	no_write();
}

/* Lose both attempts at APSD while the gauge, plug and charger still answer. */
static void
lose_apsd(struct spmi_peripheral *p, uint8_t reg)
{
	if (reg == CHARGER_STATE) {
		p->looked_at = NULL;
		spmi.drop_reads = 2;
	}
}

static void
charger_type_lost(void)
{
	charger_phone();
	boot_args = "battery=1 charger_type=1 charger_look=1";
	CHECK(fg_find(), "gauge");
	charger_look_start();
	CHECK(fg_poll(false) && told.usb_type == 2, "first DCP");
	charger_model.looked_at = lose_apsd;
	CHECK(fg_poll(false) && !told.usb_type && told.external && told.status == 1 &&
	    logged("event=type usb=1 report=sent status=1 apsd=unknown raw=-1/-1"),
	    "no stale type and no second observer snapshot after failure");
	CHECK(fg_poll(false) && told.usb_type == 2, "APSD recovered");
	no_write();
}

static void
charger_type_edges(void)
{
	charger_phone();
	boot_args = "battery=1 charger_type=1 charger_look=1 alioth_wall=1";
	CHECK(fg_find(), "gauge");
	charger_look_start();
	bytes(&usb_model, 0x07, 0, 8);
	CHECK(fg_poll(false) && !told.usb_type && logged("apsd=pending"), "DCP result still pending");
	bytes(&usb_model, 0x07, 1, 8);
	unsigned n = spmi.transfers;
	CHECK(fg_poll(false) && told.usb_type == 2 && logged("poll=2 event=type"), "completion before minute");
	CHECK(spmi.transfers == 2*n, "type and diagnostics share the APSD pair");
	CHECK(fg_poll(false) && spmi.transfers == 2*n + 7 && wall_history.count == 2, "quiet on a repeat");
	usb_model.reg[0x10] = 0;
	CHECK(fg_poll(false) && !told.usb_type && !told.external && told.status == 2, "ignore stale DCP on unplug");
	usb_model.reg[0x10] = 0x10;
	bytes(&usb_model, 0x07, 1, 4);
	charger_model.reg[0x06] = 5;
	CHECK(fg_poll(false) && told.usb_type == 3 && told.external && told.status == 4,
	    "CDP connected and full, no forced charge");
	CHECK(logged("charger-prev: poll=2 usb=1 pct=50 status=1 apsd=DCP") && logged("usb_type=2 pd=unknown end"),
	    "history includes the type reported while disconnected from PC");
	usb_model.silent = true;
	CHECK(fg_poll(false) && !told.usb_type && told.external && told.status == 4, "retain plug, drop stale type");
	usb_model.silent = false;
	CHECK(fg_poll(false) && told.usb_type == 3, "recover after missed read");
	bytes(&charge_model, 0x09, 128, 127);
	CHECK(!fg_poll(false) && times_told == 7, "no partial report");
	no_write();
}

static void
charger_apsd(void)
{
	static const struct { int status, result; const char *name; } table[] = {
		{1,1,"SDP"}, {1,2,"OCP"}, {1,4,"CDP"}, {1,8,"DCP"}, {1,16,"FLOAT"},
		{1,40,"HVDCP2"}, {3,8,"HVDCP2"}, {1,72,"HVDCP3"}, {0,8,"pending"},
		{1,9,"unknown"}, {-1,8,"unknown"}, {3,-1,"unknown"}
	};
	for (unsigned i = 0; i < sizeof(table)/sizeof(*table); ++i)
		CHECK(!strcmp(charger_source(1, table[i].status, table[i].result).name, table[i].name), "APSD %u", i);
	CHECK(!strcmp(charger_source(-1, 1, 8).name, "unknown") && !strcmp(charger_source(0, 1, 8).name, "none"), "port validity");
	CHECK(charger_ma(0, 5000) == 0 && charger_ma(100, 5000) == 5000 && charger_ma(-1, 5000) == -1, "ICL endpoints");
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "charger_types", charger_types }, { "charger_type_lost", charger_type_lost }, { "charger_type_edges", charger_type_edges },
		{ "charger_history", charger_history }, { "charger_off", charger_off }, { "charger_foreign", charger_foreign }, { "charger_sample", charger_sample },
		{ "charger_edges", charger_edges }, { "charger_missing", charger_missing }, { "charger_apsd", charger_apsd },
		{ "rest_sleep_windows", rest_sleep_windows }, { "rest_off", rest_off }, { "rest_foreign", rest_foreign }, { "rest_window", rest_window }, { "rest_polls", rest_polls },
		{ "rest_counts", rest_counts },
		{ "reads_the_battery", reads_the_battery }, { "the_scale", the_scale }, { "charging", charging },
		{ "copies_differ", copies_differ }, { "dropped", dropped }, { "silent_charger", silent_charger },
		{ "no_battery", no_battery }, { "gauge_alone", gauge_alone }, { "no_gauge", no_gauge },
		{ "off_when_not_asked", off_when_not_asked }, { "board_without", board_without },
	};

	if (argc < 2) {
		for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
			printf("%s\n", scenarios[i].name);
		}
		return 0;
	}
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (strcmp(argv[1], scenarios[i].name) == 0) {
			if (freopen("/dev/null", "w", stdout) == NULL) {
				return 2;
			}
			scenarios[i].run();
			fprintf(stderr, "%-20s %s\n", argv[1], failures_seen ? "FAILED" : "ok");
			return failures_seen ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}
