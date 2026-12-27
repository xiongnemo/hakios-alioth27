/* The K40's QCA6390, shared between the PCIe WLAN port and Bluetooth.
 * Validate the entire list before sending anything. The requester supplies
 * only its own resources. The votes are held until reset as the shared
 * resources can already be on for other devices. Never change their mode. */
#ifndef HAKIOS_QCA6390_POWER_H
#define HAKIOS_QCA6390_POWER_H

#include "qcom_vreg.h"

static bool
qca6390_power(const struct cmd_db_header *header, vm_offset_t sequencer, bool bt, unsigned phase)
{
	const struct hakios_board *b = hakios_board();
	const char *who = bt ? "bt6390" : "wifi";
	unsigned count = bt ? b->bluetooth.supply_count : b->wifi.rail_count;
	const char *const *names = bt ? b->bluetooth.supplies : b->wifi.rail;
	const uint16_t *mv = bt ? b->bluetooth.supply_mv : b->wifi.rail_mv;
	struct hakios_vreg supplies[8] = { 0 };

	if (!sequencer || !hakios_cmd_db_valid(header) || count == 0 || count > 8) {
		return false;
	}
	for (unsigned i = 0; i < count; i++) {
		if (!names[i] || !mv[i] || !hakios_vreg_find(&supplies[i], header, b->rpmh.cmd_db_size, names[i], CMD_DB_VRM)) {
			printf("%s: %u: RPMh does not have the radio's supply \"%s\": none is asked for\n", who, phase, names[i] ? names[i] : "-");
			return false;
		}
		for (unsigned k = 0; k < i; k++) {
			if (supplies[k].address == supplies[i].address) {
				return false;
			}
		}
	}
	for (unsigned i = 0; i < count; i++) {
		struct hakios_vreg_request request = { 0 };
		const char *problem;

		if (!hakios_vreg_add(&request, &supplies[i], VRM_VOLTAGE, mv[i], true) ||
		    !hakios_vreg_add(&request, &supplies[i], VRM_ENABLE, 1, true)) {
			return false;
		}
		hakios_rpmh_lock();
		problem = hakios_vreg_send(sequencer, b->rpmh.tcs_offset, &request);
		hakios_rpmh_unlock();
		if (problem != NULL) {
			printf("%s: %u: RPMh does not give %s at %u mV: %s\n", who, phase, names[i], mv[i], problem);
			return false;
		}
		printf("%s: %u: RPMh gives %s (%#x) at %u mV\n", who, phase, names[i], supplies[i].address, mv[i]);
	}
	return true;
}
#endif
