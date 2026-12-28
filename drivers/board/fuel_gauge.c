/*
 * The battery through the fuel gauge of the charger's PMIC, over SPMI (feature battery-fg-gen4): for a phone whose
 * battery Linux reads itself (the vendor's qcom,fg-gen4 on a PM8150B), not through the audio DSP or the UEFI
 * (board/battery.c has those two). Every five seconds the charge, the voltage, the current and whether a charger is
 * on are read and handed to board/battery.c (hakios_battery_report()), which passes them on to Darwin's power source.
 *
 *   battery=1  starts it, on a board that lists the feature and has a fuel-gauge { }
 *   power_rest=1   alioth reports existing gauge samples, CPU idle and GPU work and OPP time every 30 s.
 *
 * THIS DRIVER ONLY READS. The gauge, the charger and their limits stay the firmware's: the one thing written is the
 * command word that asks the arbiter for a read. What needs more than that is not read: the battery's temperature is
 * in the gauge's own memory, behind a window that is asked for with writes, and is said to be unknown.
 *
 * Where the four peripherals are is the board's (slave << 8 | the high byte of its registers). Within them, from the
 * vendor's qpnp-fg-gen4.c, fg-reg.h and smb5-reg.h, as the 16.5 port of the Redmi K40 reads them on the phone:
 *   the gauge's charge     0x09 the charge shown, 0 to 255, and 0x0a its copy (two that differ: a read in between)
 *   the gauge's readings   0x07 [2:0] the battery is missing; 0xa0 two bytes, 122.07 uV a step; 0xa2 two bytes,
 *                          signed, 488.281 uA a step, more than 0 while the battery gives charge
 *   the charger            0x06 [2:0] 1 to 4 charging (trickle, pre, fast, taper), 5 ended, others not
 *   the USB port           0x10 [4] something is plugged in
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/board/input.h>        /* hakios_spmi_lock(), hakios_battery_report() */
#include <sys/systm.h>

#include "kernel.h"
#include "board.h"
#include "power_rest.h"
#include "log.h"

HAKIOS_DEFINE_SAY(true)

#include "mmio.h"
#include "spmi.h"

#define FG_CHARGE               0x09
#define FG_INFO_STATUS          0x07
#define FG_INFO_MISSING         0x07
#define FG_INFO_VOLTAGE         0xa0
#define FG_INFO_CURRENT         0xa2
#define CHARGER_STATE           0x06
#define USB_STATE               0x10
#define USB_PLUGGED             0x10

#define FG_UNKNOWN_C            (-273)
#define FG_POLL_MS              5000
#define FG_LINE_EVERY           12      /* a line a minute */

/* Linux's POWER_SUPPLY_STATUS_* */
enum { CHARGING = 1, DISCHARGING = 2, NOT_CHARGING = 3, FULL = 4 };

static struct hakios_spmi arb;
static int charge_channel, info_channel, charger_channel, usb_channel;  /* -1: the arbiter has none for it */
static int plugged;                     /* as last read: a dropped read does not pull the charger out */
static unsigned reads, failures;

static const char *
fg_read(int channel, uint8_t reg, uint8_t *bytes, uint32_t n)
{
	const char *problem = "no channel";

	/* (a transfer is dropped now and then while the phone's firmware asks the same PMIC: once more) */
	for (unsigned attempt = 0; channel >= 0 && attempt < 2 && problem != NULL; attempt++) {
		hakios_spmi_lock();
		problem = hakios_spmi_read(hakios_spmi_observer(&arb, (uint32_t)channel), reg, bytes, n);
		hakios_spmi_unlock();
	}
	return problem;
}

/* The vendor's conversion (fg_get_msoc()): 255 is 100 per cent, 0 is 0, and what is between is 1 to 99. */
static int
fg_percent(uint8_t raw)
{
	return raw == 255 ? 100 : raw == 0 ? 0 : ((int)raw - 1) * 98 / 253 + 1;
}

/* Observe the ordinary five-second gauge polls. The sign here is the one
 * useful when comparing unplugged runs: positive out of the battery.
 * USBIN_SUSPEND exists on SMB5 (USBIN_CMD_IL bit 0). No access to that
 * register here, even when the meter is requested. */
extern bool ml_cpu_idle_time(int cpu_id, uint64_t *idle);

struct rest_edge {
	uint64_t time, idle[8], level[REST_GPU_STATES], ticks, lost;
	unsigned idle_valid, light;
	bool gpu_valid;
};

static struct {
	struct rest_edge start;
	bool started;
	int usb, charger;
	int64_t sum;
	unsigned good, bad, seq;
	int samples[6];
} meter;

static unsigned
rest_ms(uint64_t ticks)
{
	uint64_t ns;
	absolutetime_to_nanoseconds(ticks, &ns);
	return (unsigned)(ns / NSEC_PER_MSEC);
}

static void
rest_edge(struct rest_edge *e, uint64_t now)
{
	const ml_topology_info_t *t = ml_get_topology_info();
	struct rest_gpu *g = &hakios_rest_gpu;
	*e = (struct rest_edge){ .time = now };
	for (unsigned i = 0; t && i < t->num_cpus && i < 8; i++) {
		if (ml_cpu_idle_time((int)i, &e->idle[i])) e->idle_valid |= 1u << i;
	}
	e->light = __atomic_load_n(&hakios_rest_light, __ATOMIC_ACQUIRE);
	e->ticks = __atomic_load_n(&g->ticks, __ATOMIC_RELAXED);
	e->lost = __atomic_load_n(&g->lost, __ATOMIC_RELAXED);
	for (unsigned retry = 0; retry < 3; retry++) {
		unsigned v = __atomic_load_n(&g->version, __ATOMIC_ACQUIRE);
		if (v & 1) continue;
		unsigned row = __atomic_load_n(&g->level, __ATOMIC_RELAXED);
		uint64_t since = __atomic_load_n(&g->change, __ATOMIC_RELAXED);
		for (unsigned i = 0; i < REST_GPU_STATES; i++) {
			e->level[i] = __atomic_load_n(&g->residence[i], __ATOMIC_RELAXED);
		}
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		if (v == __atomic_load_n(&g->version, __ATOMIC_RELAXED) && since <= now && row < REST_GPU_STATES) {
			e->level[row] += now - since;
			e->gpu_valid = true;
			break;
		}
	}
}

/* -1 unreadable, 0 off, 1 on, 2 changed in the window. */
static int
rest_merge(int old, int value)
{
	return old < 0 || value < 0 ? -1 : old == value ? old : 2;
}

static void
rest_sample(uint64_t now, bool valid, int ua, int usb, int charger)
{
	struct rest_edge *s = &meter.start, e;
	if (!meter.started) {
		meter.started = true;
		rest_edge(s, now);
		meter.usb = usb;
		meter.charger = charger;
		return;
	}
	if (valid) {
		if (meter.good < 6) meter.samples[meter.good] = ua;
		meter.sum += ua;
		meter.good++;
	} else {
		meter.bad++;
	}
	meter.usb = rest_merge(meter.usb, usb);
	meter.charger = rest_merge(meter.charger, charger);
	unsigned span = rest_ms(now - s->time);
	if (span < 30000) return;
	rest_edge(&e, now);
	int idle[8], level[REST_GPU_STATES];
	for (unsigned i = 0; i < 8; i++) {
		idle[i] = (s->idle_valid & e.idle_valid & (1u << i)) && e.idle[i] >= s->idle[i] ?
		    (int)rest_ms(e.idle[i] - s->idle[i]) : -1;
	}
	for (unsigned i = 0; i < REST_GPU_STATES; i++) {
		level[i] = s->gpu_valid && e.gpu_valid && e.level[i] >= s->level[i] ?
		    (int)rest_ms(e.level[i] - s->level[i]) : -1;
	}
	/* Keep the six currents so a median over all samples can be
	 * compared with the 16.5 trace. Never pool medians of means. */
	char average[20] = "na", raw[80] = "-";
	unsigned at = 0;
	for (unsigned i = 0; i < meter.good && i < 6 && at < sizeof(raw); i++) {
		at += snprintf(raw + at, sizeof(raw) - at, "%s%d", i ? "," : "", meter.samples[i]);
	}
	if (meter.good) snprintf(average, sizeof(average), "%d", (int)(meter.sum / meter.good));
	/* Preserve the original line on boots without GX slumber. Unknown
	 * time stays unknown, including when a transition fails. */
	char gx[64] = "";
	if (level[REST_GX_ASLEEP] > 0 || level[REST_GX_SWITCH] > 0)
		snprintf(gx, sizeof(gx), " gx_off_ms=%d gx_switch_ms=%d", level[REST_GX_ASLEEP], level[REST_GX_SWITCH]);
	say("power-rest: ms=%u avg_out_ua=%s n=%u bad=%u usb=%d charging=%d suspend=hw-only light=%d "
	    "cpu_idle_ms=%d,%d,%d,%d,%d,%d,%d,%d gpu_ms_1_5=%d,%d,%d,%d,%d unknown=%d%s work_us=%llu lost=%llu seq=%u out_ua=%s end\n",
	    span, average, meter.good, meter.bad, meter.usb, meter.charger,
	    s->light != e.light ? 2 : (e.light & 3) == REST_DARK ? 0 : (e.light & 3) == REST_LIT ? 1 : -1,
	    idle[0], idle[1], idle[2], idle[3], idle[4], idle[5], idle[6], idle[7],
	    level[1], level[2], level[3], level[4], level[5], level[0], gx,
	    (unsigned long long)((e.ticks - s->ticks) * 10 / 192), (unsigned long long)(e.lost - s->lost), ++meter.seq, raw);
	*s = e;
	meter.sum = meter.good = meter.bad = 0;
	meter.usb = usb;
	meter.charger = charger;
}

static void
rest_start(void)
{
	const struct hakios_board *b = hakios_board();
	uint32_t enabled = 0;
	if (b && !strcmp(b->name, "alioth") && !strcmp(b->soc, "sm8250") &&
	    PE_parse_boot_argn("power_rest", &enabled, sizeof(enabled)) && enabled == 1) {
		__atomic_store_n(&hakios_rest_enabled, true, __ATOMIC_RELEASE);
	}
}

static bool
fg_poll(bool say_it)
{
	uint8_t charge[2], voltage[2], current[2], b;
	struct hakios_battery_state state;
	const char *problem = fg_read(charge_channel, FG_CHARGE, charge, 2);

	reads++;
	if (problem != NULL || charge[0] != charge[1]) {
		failures++;
		if (say_it) {
			say("battery: %s's charge was not read: %s (%u of %u reads)\n", hakios_board()->fuel_gauge.name,
			    problem != NULL ? problem : "its two copies differ", failures, reads);
		}
		if (rest_enabled()) rest_sample(mach_absolute_time(), false, 0, -1, -1);
		(void)hakios_battery_temperature();     /* (looks whether it has been so for long, and says so) */
		return false;
	}
	memset(&state, 0, sizeof(state));
	state.size = sizeof(state);
	state.percent_hundredths = fg_percent(charge[0]) * 100;
	state.temperature_hundredths = FG_UNKNOWN_C * 100;
	bool status_ok = fg_read(info_channel, FG_INFO_STATUS, &b, 1) == NULL;
	state.present = !status_ok || (b & FG_INFO_MISSING) == 0;
	if (state.present && fg_read(info_channel, FG_INFO_VOLTAGE, voltage, 2) == NULL) {
		state.voltage_uv = (int)((int64_t)(voltage[0] | voltage[1] << 8) * 122070 / 1000);
	}
	bool current_ok = state.present && fg_read(info_channel, FG_INFO_CURRENT, current, 2) == NULL;
	if (current_ok) {
		/* (the gauge's is more than 0 while the battery gives charge, Darwin's while it takes it) */
		state.current_ua = -(int)((int64_t)(int16_t)(current[0] | current[1] << 8) * 488281 / 1000);
	}
	bool usb_ok = fg_read(usb_channel, USB_STATE, &b, 1) == NULL;
	if (usb_ok) {
		plugged = (b & USB_PLUGGED) != 0;
	}
	int charging = usb_ok && !plugged ? 0 : -1;
	state.external = plugged;
	state.status = DISCHARGING;
	if (plugged) {
		state.status = NOT_CHARGING;
		if (fg_read(charger_channel, CHARGER_STATE, &b, 1) == NULL) {
			b &= 7;
			if (usb_ok) charging = b >= 1 && b <= 4;
			state.status = b >= 1 && b <= 4 ? CHARGING : b == 5 ? FULL : NOT_CHARGING;
		}
	}
	if (rest_enabled()) rest_sample(mach_absolute_time(), status_ok && current_ok, -state.current_ua,
	    usb_ok ? plugged : -1, charging);
	hakios_battery_report(&state);
	if (say_it) {
		say("battery: %d%% (raw %#x), %d mV, %d mA, battery %d, charger %d, status %d (%u reads, %u failed)\n",
		    state.percent_hundredths / 100, charge[0], state.voltage_uv / 1000, state.current_ua / 1000, state.present,
		    state.external, state.status, reads, failures);
	}
	return true;
}

static void
fg_thread(__unused void *parameter, __unused wait_result_t result)
{
	for (unsigned tick = 0;; tick++) {
		(void)fg_poll(tick % FG_LINE_EVERY == 0);
		delay_for_interval(FG_POLL_MS, NSEC_PER_MSEC);
	}
}

/* The arbiter and the gauge's channels found: false, and said, where there is no battery to read. */
static bool
fg_find(void)
{
	const struct hakios_board *board = hakios_board();

	if (!hakios_spmi_map(&arb)) {
		say("battery: no PMIC arbiter this driver knows (version %#x): the gauge is not read\n", arb.version);
		return false;
	}
	charge_channel = hakios_spmi_find(&arb, board->fuel_gauge.charge, NULL);
	info_channel = hakios_spmi_find(&arb, board->fuel_gauge.info, NULL);
	charger_channel = hakios_spmi_find(&arb, board->fuel_gauge.charger, NULL);
	usb_channel = hakios_spmi_find(&arb, board->fuel_gauge.usb, NULL);
	if (charge_channel < 0 || info_channel < 0) {
		say("battery: no channel of the arbiter is %s (%#x, %#x): not read\n", board->fuel_gauge.name,
		    board->fuel_gauge.charge, board->fuel_gauge.info);
		return false;
	}
	say("battery: %s on channels %d and %d, the charger on %d, the USB port on %d: read every %u s, never written\n",
	    board->fuel_gauge.name, charge_channel, info_channel, charger_channel, usb_channel, FG_POLL_MS / 1000);
	hakios_battery_reporter(board->fuel_gauge.name);
	return true;
}

void
hakios_fuel_gauge_init(void)
{
	uint32_t enabled = 0;
	thread_t thread;

	if (!hakios_board_has(HAKIOS_HAS_BATTERY_FG_GEN4) || !PE_parse_boot_argn("battery", &enabled, sizeof(enabled)) || !enabled ||
	    !fg_find()) {
		return;
	}
	rest_start();
	if (kernel_thread_start(fg_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_set_thread_name(thread, "fuel gauge");
		thread_deallocate(thread);
	}
}
