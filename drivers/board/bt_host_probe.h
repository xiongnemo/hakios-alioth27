/*
 * Alioth's read-only check before handing a UART to board_bt_start(). BoardBluetooth publishes the loader's
 * Bluetooth address and transport-encoding 3 (H4BC). Verify the loader contract in arch/arm64/boot/src/unit.c
 * without publishing an empty service, opening a socket or advancing the state BlueTool waits for.
 */
#ifndef HAKIOS_BT_HOST_PROBE_H
#define HAKIOS_BT_HOST_PROBE_H

#include <libkern/libkern.h>
#include <pexpert/device_tree.h>
#include <pexpert/pexpert.h>
#include "log.h"

static const char *
bt6390_loader_identity(void)
{
	DTEntry chosen;
	const void *bt, *wifi;
	unsigned int size;

	if (SecureDTLookupEntry(NULL, "/chosen", &chosen) != kSuccess ||
	    SecureDTGetProperty(chosen, "mac-address-bluetooth0", &bt, &size) != kSuccess) {
		return "missing";
	}
	/* The loader emits two different six-byte, locally administered unicast addresses. */
	if (size != 6 || !bt || (*(const uint8_t *)bt & 3) != 2) {
		return "invalid";
	}
	if (SecureDTGetProperty(chosen, "mac-address-wifi0", &wifi, &size) != kSuccess ||
	    size != 6 || !wifi || (*(const uint8_t *)wifi & 3) != 2) {
		return "wifi-unverified";
	}
	return memcmp(bt, wifi, 6) == 0 ? "duplicate" : "ok";
}

/* Boot-arg bt_step=N takes precedence on alioth, including zero and unsupported steps. */
static void
bt6390_host_or_step(void (*step_init)(void))
{
	unsigned step = 0;
	int mode = 0;

	if (PE_parse_boot_argn("bt_step", &step, sizeof(step))) {
		step_init();      /* the diagnostic owns its own validation and all hardware access */
		return;
	}
	/* Boot-arg bt=1 checks only alioth's H4BC loader identity. The radio stays off and bt=2 is unavailable. */
	if (!PE_parse_boot_argn("bt", &mode, sizeof(mode))) {
		return;
	}
	if (mode == 1) {
		hakios_say("bt6390: H4BC /chosen identity=%s (read only, no controller handoff)\n", bt6390_loader_identity());
	} else if (mode == 2) {
		hakios_say("bt6390: bt=2 unavailable, no controller handoff\n");
	}
}

#endif /* HAKIOS_BT_HOST_PROBE_H */
