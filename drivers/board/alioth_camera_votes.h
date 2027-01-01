/*
 * SM8250 IFE prerequisite. Like 16.5 hakios.camera.c:rails and this
 * board's alioth_panel_restore(), DRV2's shared ACTIVE votes stay at NOM
 * until reset. TCS1 is a command slot, not a second voter. A zero vote
 * or guessing the previous level could undervolt the display or memory.
 * VIO, the sensor LDOs, domains and clocks have separate lifetimes.
 *
 * Call once with alioth_cam_nom=1 before starting a capture session.
 * camera.c has mapped cmd_db and rsc. Use the same guarded ACTIVE1
 * protocol as alioth_panel.h, issuing both commands in one request.
 */
#ifndef HAKIOS_ALIOTH_CAMERA_VOTES_H
#define HAKIOS_ALIOTH_CAMERA_VOTES_H

#include "rpmh.h"

/* who asks, in the log: the camera, or a driver of another multimedia block that includes this and says so first */
#ifndef KONA_NOM_WHO
#define KONA_NOM_WHO "camera: alioth"
#endif

enum { KONA_MMCX = 0x30080, KONA_MX = 0x30010, KONA_ACTIVE1 = 0x2a0 };
static bool kona_nom_attempted, kona_nom_taken;

/* Accept only the two K40 ARC tables, including their zero padding.
 * Read the index of corner 256 from each. Never send 256 as an index. */
static bool
kona_nom_table(uint32_t levels[2])
{
	static const uint16_t table[2][16] = {
		{ 0, 64, 128, 192, 256, 384 },
		{ 0, 16, 128, 192, 224, 256, 320, 384, 416 },
	};
	unsigned found = 0;
	if (!hakios_cmd_db_valid(cmd_db) || cmd_db->version != 1 || (cmd_db->reserved & 1)) return false;
	for (unsigned s = 0; s < CMD_DB_SLAVES; s++) {
		const struct cmd_db_slave *slave = &cmd_db->slave[s];
		if (!slave->id) continue;
		if (slave->id < CMD_DB_ARC || slave->id > CMD_DB_BCM || (slave->header_offset & 3) ||
		    slave->count > CMD_DB_MOST_ENTRIES) return false;
		for (unsigned j = 0; j < slave->count; j++) {
			const struct cmd_db_entry *e = hakios_cmd_db_entry(cmd_db, CMD_DB_SIZE, s, j);
			if (!e) return false;
			unsigned n;
			if (!memcmp(e->id, "mmcx.lvl", 8)) n = 0;
			else if (!memcmp(e->id, "mx.lvl\0", 8)) n = 1;
			else {
				if (e->address == KONA_MMCX || e->address == KONA_MX) return false;
				continue;
			}
			unsigned len;
			const uint8_t *data = hakios_cmd_db_data(cmd_db, CMD_DB_SIZE, s, e, &len);
			if (slave->id != CMD_DB_ARC || (found & (1u << n)) ||
			    e->address != (n ? KONA_MX : KONA_MMCX) || !data ||
			    len != sizeof(table[n]) || memcmp(data, table[n], len)) return false;
			for (unsigned k = 0; k < 16; k++) {
				if (table[n][k] == 256) {
					levels[n] = k;
					found |= 1u << n;
				}
			}
		}
	}
	return found == 3;
}

static bool
kona_nom_write(vm_offset_t reg, uint32_t value)
{
	wr(reg, value);
	for (unsigned i = 0; i < 1000; i++) {
		if (rd(reg) == value) return true;
		spin_us(1);
	}
	return false;
}

static bool
kona_nom_idle(vm_offset_t tcs)
{
	if (rd(tcs + TCS_IRQ_STATUS) & 3) return false;
	for (unsigned n = 0; n < 2; n++) {
		vm_offset_t slot = tcs + KONA_ACTIVE1 * n;
		if (rd(slot + TCS_STATUS) != 1 || (rd(slot + TCS_CONTROL) & ~TCS_CONTROL_ENABLE) ||
		    rd(slot + TCS_WAIT_FOR_COMPLETION) || rd(slot + TCS_CMD_ENABLE)) return false;
	}
	return true;
}

static const char *
kona_nom_send(const uint32_t levels[2])
{
	const vm_offset_t tcs = rsc + RSC_TCS_BASE, slot = tcs + KONA_ACTIVE1;
	const uint32_t irq = rd(tcs + TCS_IRQ_ENABLE), control = rd(slot + TCS_CONTROL);
	const uint32_t words[] = { MSGID_WRITE_4_BYTES | MSGID_RESPONSE, KONA_MMCX, levels[0],
		MSGID_WRITE_4_BYTES | MSGID_RESPONSE, KONA_MX, levels[1] };
	const unsigned offsets[] = { TCS_CMD_MSGID(0), TCS_CMD_ADDR(0), TCS_CMD_DATA(0),
		TCS_CMD_MSGID(1), TCS_CMD_ADDR(1), TCS_CMD_DATA(1) };
	uint32_t old[6];
	if (irq == 0xffffffffu || (control & ~TCS_CONTROL_ENABLE) || !kona_nom_idle(tcs)) return "ACTIVE busy";
	for (unsigned i = 0; i < 6; i++) {
		old[i] = rd(slot + offsets[i]);
		if (old[i] == 0xffffffffu) return "ACTIVE1 unreadable";
	}
	bool progress = false, acknowledged = false;
	const char *problem = "setup";
	if (!kona_nom_write(tcs + TCS_IRQ_ENABLE, irq & ~2u) || !kona_nom_idle(tcs)) goto irq_only;
	for (unsigned i = 0; i < 6; i++) {
		if (!kona_nom_write(slot + offsets[i], words[i])) goto disarm;
	}
	if (!kona_nom_write(slot + TCS_WAIT_FOR_COMPLETION, 3) ||
	    !kona_nom_write(slot + TCS_CMD_ENABLE, 3) ||
	    !kona_nom_write(slot + TCS_CONTROL, 0) ||
	    !kona_nom_write(slot + TCS_CONTROL, TCS_CONTROL_ENABLE) ||
	    rd(slot + TCS_STATUS) != 1 || (rd(tcs + TCS_IRQ_STATUS) & 3) || leaving) goto disarm;

	wr(slot + TCS_CONTROL, TCS_CONTROL_ENABLE | TCS_CONTROL_TRIGGER);
	for (unsigned i = 0; i < 100000; i++) {
		uint32_t idle = rd(slot + TCS_STATUS), a = rd(slot + TCS_CMD_DATA(0) + 4);
		uint32_t b = rd(slot + TCS_CMD_DATA(1) + 4), pending = rd(tcs + TCS_IRQ_STATUS);
		if (idle > 1 || a == 0xffffffffu || b == 0xffffffffu || pending == 0xffffffffu) break;
		bool complete = (a & b & 0x10100u) == 0x10100u;
		progress |= !idle || !complete;
		if (idle && complete && (progress || (pending & 2))) {
			acknowledged = true;
			problem = NULL;
			goto disarm;
		}
		spin_us(1);
	}
	/* A triggered request without fresh completion might still reach
	 * RPMh. Do not overwrite, reset or re-enable this slot's IRQ. */
	return "ACTIVE1 uncertain, quarantined";

disarm:
	if (!kona_nom_write(slot + TCS_CONTROL, TCS_CONTROL_ENABLE) ||
	    !kona_nom_write(slot + TCS_CONTROL, control) ||
	    !kona_nom_write(slot + TCS_CMD_ENABLE, 0) ||
	    !kona_nom_write(slot + TCS_WAIT_FOR_COMPLETION, 0)) return "ACTIVE1 disarm";
	for (unsigned i = 0; i < 6; i++) {
		if (!kona_nom_write(slot + offsets[i], old[i])) problem = "ACTIVE1 restore";
	}
	if (acknowledged) wr(tcs + TCS_IRQ_CLEAR, 2);
	if (rd(tcs + TCS_IRQ_STATUS) & 2) return "ACTIVE1 IRQ pending";
irq_only:
	if ((rd(tcs + TCS_IRQ_ENABLE) & ~2u) != (irq & ~2u) || !kona_nom_write(tcs + TCS_IRQ_ENABLE, irq))
		return "ACTIVE1 IRQ restore";
	return problem;
}

static bool
kona_ife_votes(void)
{
	uint32_t levels[2] = { 0, 0 };
	if (leaving || !rsc || RSC_PHYS != 0x18220000 || RSC_TCS_BASE != 0xd00 ||
	    CMD_DB_PHYS != 0x80860000 || CMD_DB_SIZE != 0x20000 || !kona_nom_table(levels) ||
	    rd(rsc) != 0x20000 || rd(rsc + 4) != 0x4010100 || rd(rsc + 0xc) != 0x800c8104u) {
		say(KONA_NOM_WHO ": NOM refused (DRV2 or ARC table)\n");
		return false;
	}
	hakios_rpmh_lock();
	if (leaving || kona_nom_attempted) {
		hakios_rpmh_unlock();
		return !leaving && kona_nom_taken;
	}
	kona_nom_attempted = true;
	const char *error = kona_nom_send(levels);
	kona_nom_taken = !error;
	hakios_rpmh_unlock();
	say(KONA_NOM_WHO ": NOM mmcx=%u mx=%u %s (shared votes held until reset)\n",
	    levels[0], levels[1], error ? error : "acknowledged");
	return !error && !leaving;
}
#endif
