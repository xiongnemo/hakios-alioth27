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
bt6390_loader_identity(uint8_t *little)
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
	if (memcmp(bt, wifi, 6) == 0) {
		return "duplicate";
	}
	if (little) {
		/* The loader stores the address MSB first, the controller's tag 2 and Read_BD_ADDR LSB first. */
		for (unsigned i = 0; i < 6; i++) {
			little[i] = ((const uint8_t *)bt)[5 - i];
		}
	}
	return "ok";
}

/* Boot-arg bt_step=N takes precedence on alioth, including zero and unsupported steps. */
static void
bt6390_host_or_step(void (*step_init)(void), void (*host_init)(void))
{
	unsigned step = 0;
	int mode = 0;

	if (PE_parse_boot_argn("bt_step", &step, sizeof(step))) {
		step_init();      /* the diagnostic owns its own validation and all hardware access */
		return;
	}
	/* Boot-arg bt=1 checks only alioth's loader identity, bt=2 requires the separate experimental H4BC opt-in. */
	if (!PE_parse_boot_argn("bt", &mode, sizeof(mode))) {
		return;
	}
	if (mode == 1) {
		hakios_say("bt6390: H4BC /chosen identity=%s (read only, no controller handoff)\n", bt6390_loader_identity(NULL));
	} else if (mode == 2) {
		int allow = 0;
		/* Boot-arg bt_handoff=1 with bt=2 opts into the alioth firmware and H4BC trial, requiring bt_rx_byte=1 touchscreen=0 wifi=0 and no bt_step or wifi_step. */
		if (PE_parse_boot_argn("bt_handoff", &allow, sizeof(allow)) && allow == 1) {
			host_init();
		} else {
			hakios_say("bt6390: bt=2 unavailable without bt_handoff=1, no controller handoff\n");
		}
	}
}

#endif /* HAKIOS_BT_HOST_PROBE_H */
