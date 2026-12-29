#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
/* Alioth camera's shared MM and memory corners. Synthetic DRV2 and ARC db. */
#include "fakekernel.h"
#include "board/cmd_db.h"
#include <assert.h>
#ifdef NDEBUG
#error "alioth_camera_votes_test requires assertions"
#endif

#define CMD_DB_SIZE 0x20000u
#define CMD_DB_PHYS 0x80860000u
#define RSC_PHYS 0x18220000u
#define RSC_TCS_BASE 0xd00u
#define HAKIOS_TIME_H
#define sleep_us spin_us
#define say(...) ((void)0)
static bool locked, leaving;
static unsigned us, writes, triggers, locks, ignored;
static void spin_us(unsigned d) { us += d; }
static uint32_t rd(vm_offset_t);
static void wr(vm_offset_t, uint32_t);
static uint32_t registers[0x4000 / 4], db[CMD_DB_SIZE / 4];
static const struct cmd_db_header *cmd_db;
static vm_offset_t rsc;

#include "board/alioth_camera_votes.h"

#define T (RSC_PHYS + RSC_TCS_BASE)
#define S (T + 0x2a0)
#define REG(addr) registers[((addr) - RSC_PHYS) / 4]
#define CMD(n) (S + TCS_CMD_DATA(n) + 4)
enum scenario {
	OK, BUSY0, BUSY1, ENABLED, PENDING, MISSING_MX, ALIAS, WRONG_ADDR, WRONG_KIND,
	CORRUPT_TABLE, BAD_LENGTH, BAD_RSC, BAD_ADDRESS, BAD_CMD, NO_DB, EXITING, NO_WRITE,
	STALE, MX_PENDING, LOST, BAD_RESTORE, TRIGGER_NOT_TAKEN, IRQ_FRESH, ACK_NO_IRQ
};
static enum scenario fault;

void hakios_rpmh_lock(void) { assert(!locked && !leaving); locked = true; locks++; }
void hakios_rpmh_unlock(void) { assert(locked); locked = false; }

static uint32_t
rd(vm_offset_t a)
{
	assert(a >= RSC_PHYS && a < RSC_PHYS + sizeof(registers) && !(a & 3));
	if (a >= T) assert(locked);
	if (a == S + TCS_STATUS && triggers && fault != STALE && fault != TRIGGER_NOT_TAKEN) {
		if (fault == LOST) return 0xffffffffu;
		if (fault == IRQ_FRESH || us >= 2) {
			REG(CMD(0)) = 0x10100;
			REG(CMD(1)) = fault == MX_PENDING ? 0x100 : 0x10100;
			if (fault == IRQ_FRESH) REG(T + TCS_IRQ_STATUS) |= 2;
			REG(a) = 1;
		}
	}
	return REG(a);
}

static void
wr(vm_offset_t a, uint32_t value)
{
	assert(locked);
	assert((a >= S && a < S + 0x58) || a == T + TCS_IRQ_ENABLE || a == T + TCS_IRQ_CLEAR);
	writes++;
	if (a == T + TCS_IRQ_CLEAR) {
		assert(value == 2);
		REG(T + TCS_IRQ_STATUS) &= ~value;
		return;
	}
	if (a == T + TCS_IRQ_ENABLE) assert((value & ~2u) == 5);
	if ((fault == NO_WRITE && a == S + TCS_CMD_DATA(1) && !triggers) ||
	    (fault == BAD_RESTORE && a == S + TCS_CMD_ADDR(1) && triggers)) {
		ignored++;
		return;
	}
	if (a == S + TCS_CONTROL && (value & TCS_CONTROL_TRIGGER)) {
		assert(++triggers == 1 && value == (TCS_CONTROL_TRIGGER | TCS_CONTROL_ENABLE));
		assert(REG(T + TCS_IRQ_ENABLE) == 5);
		assert(REG(S + TCS_CMD_ENABLE) == 3 && REG(S + TCS_WAIT_FOR_COMPLETION) == 3);
		for (unsigned i = 0; i < 2; i++) {
			assert(REG(S + TCS_CMD_MSGID(i)) == (MSGID_WRITE_4_BYTES | MSGID_RESPONSE));
			assert(REG(S + TCS_CMD_ADDR(i)) == (i ? 0x30010u : 0x30080u));
			assert(REG(S + TCS_CMD_DATA(i)) == (i ? 5u : 4u));
		}
		if (fault == TRIGGER_NOT_TAKEN) return;
		if (fault != STALE) {
			REG(S + TCS_STATUS) = 0;
			REG(CMD(0)) = REG(CMD(1)) = 0;
		}
	}
	REG(a) = value;
}

static void
scenario(enum scenario f)
{
	memset(registers, 0, sizeof(registers));
	memset(db, 0, sizeof(db));
	locked = leaving = kona_nom_taken = kona_nom_attempted = false;
	triggers = writes = locks = us = ignored = 0;
	fault = f;
	rsc = RSC_PHYS;
	struct cmd_db_header *hdr = (struct cmd_db_header *)db;
	cmd_db = hdr;
	hdr->version = 1;
	memcpy(hdr->magic, "\xdb\x30\x03\x0c", 4);
	hdr->slave[0] = (struct cmd_db_slave){ .id = CMD_DB_ARC, .count = 2, .data_offset = 256 };
	struct cmd_db_entry *e = (struct cmd_db_entry *)hdr->data;
	e[0] = (struct cmd_db_entry){ .id = "mmcx.lvl", .length = 32, .address = 0x30080 };
	e[1] = (struct cmd_db_entry){ .id = "mx.lvl", .length = 32, .address = 0x30010, .offset = 32 };
	const uint16_t lists[2][16] = { { 0, 64, 128, 192, 256, 384 }, { 0, 16, 128, 192, 224, 256, 320, 384, 416 } };
	memcpy(hdr->data + 256, lists, sizeof(lists));
	REG(rsc) = 0x20000;
	REG(rsc + 4) = 0x4010100;
	REG(rsc + 0xc) = 0x800c8104;
	REG(T + TCS_IRQ_ENABLE) = f == ACK_NO_IRQ ? 5 : 7;
	REG(T + TCS_STATUS) = REG(S + TCS_STATUS) = 1;
	REG(S + TCS_CONTROL) = TCS_CONTROL_ENABLE;
	REG(CMD(0)) = REG(CMD(1)) = 0x10100;
	for (unsigned i = 0; i < 2; i++) {
		REG(S + TCS_CMD_MSGID(i)) = 0x10008;
		REG(S + TCS_CMD_ADDR(i)) = 0x43000 + 4 * i;
		REG(S + TCS_CMD_DATA(i)) = 7 + i;
	}
	switch (f) {
	case BUSY0: REG(T + TCS_STATUS) = 0; break;
	case BUSY1: REG(S + TCS_STATUS) = 0; break;
	case ENABLED: REG(S + TCS_CMD_ENABLE) = 2; break;
	case PENDING: REG(T + TCS_IRQ_STATUS) = 2; break;
	case MISSING_MX: hdr->slave[0].count = 1; break;
	case ALIAS: e[2] = e[1]; hdr->slave[0].count++; break;
	case WRONG_ADDR: e[1].address = 0x30000; break;
	case WRONG_KIND: hdr->slave[0].id = CMD_DB_VRM; break;
	case CORRUPT_TABLE: hdr->data[256 + 32 + 10] = 1; break;
	case BAD_LENGTH: e[1].length = 33; break;
	case BAD_RSC: REG(rsc + 4) = 0; break;
	case BAD_CMD: REG(S + TCS_CMD_ADDR(1)) = 0xffffffffu; break;
	case NO_DB: cmd_db = NULL; break;
	case BAD_ADDRESS: rsc = 0; break;
	case EXITING: leaving = true; break;
	default: break;
	}
	uint32_t initial[sizeof(registers) / sizeof(*registers)];
	memcpy(initial, registers, sizeof(initial));
	bool ok = f == OK || f == IRQ_FRESH || f == ACK_NO_IRQ;
	assert(kona_ife_votes() == ok);
	assert(kona_nom_taken == ok && !locked && us <= 102000);
	if (ok || f == NO_WRITE) assert(!memcmp(registers, initial, sizeof(initial)));
	if (f == NO_WRITE || f == BAD_RESTORE) assert(ignored);
	if (f >= BUSY0 && f <= EXITING) assert(!writes);
	assert(triggers == (unsigned)(f == OK || f > NO_WRITE));
	if (f >= STALE && f <= TRIGGER_NOT_TAKEN && f != BAD_RESTORE) assert(REG(T + TCS_IRQ_ENABLE) == 5);
	unsigned count = writes;
	assert(kona_ife_votes() == ok && count == writes && !locked);
	if (triggers) assert(locks == 2);
	leaving = true;
	assert(!kona_ife_votes() && writes == count && !locked);
}

int
main(void)
{
	for (int i = OK; i <= ACK_NO_IRQ; i++) scenario((enum scenario)i);
	printf("alioth_camera_votes: %u passed\n", (unsigned)ACK_NO_IRQ + 1);
	return 0;
}
