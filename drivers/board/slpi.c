/*
 * The separate sensor DSP on alioth (SM8250, qcom,ssc@5c00000). The firmware's
 * shared tables can be checked without ringing a doorbell or waking the DSP.
 * Its memory is a board reservation, never a mapping made by this survey.
 *
 * Boot-arg slpi=1 requests the sensor DSP checks on alioth. Off by default.
 * Boot-arg sensors=1 must also be present for the SLPI checks.
 * Boot-arg slpi_step=1 reads SMEM and the command database, slpi_step=2 adds the in-place firmware layout, and slpi_step=3 checks the private sensor catalogue.
 * Missing or unsupported steps do nothing.
 */
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <vm/memory_types.h>
#include "board.h"
#include "cmd_db.h"
#include "image.h"
#include "kernel.h"
#include "log.h"
#include "slpi_image.h"
#include "slpi_link.h"
#include "slpi_catalog.h"

extern boolean_t pmap_valid_page(ppnum_t pn);
void hakios_slpi_init(void);

/* The sensor DSP has its own endpoints. The GLINK queues use the same item
 * numbers on other edges, so search only the private partition of AP and SLPI.
 */
#define SLPI_PAS                12u
#define SLPI_IPCC_CLIENT        4u
#define SLPI_SMP2P_REMOTE       481u
#define SLPI_REASON             424u
#define SLPI_BOOT_LEVEL         384u

/* Refuse a different board or memory layout before mapping even a table.
 * An unmanaged page is necessary, not evidence of exclusive ownership.
 */
static bool
slpi_layout(const struct hakios_board *b)
{
	return b != NULL && (b->features & HAKIOS_HAS_SLPI) != 0 && strcmp(b->name, "alioth") == 0 &&
	       strcmp(b->soc, "sm8250") == 0 &&
	       b->slpi.memory == 0x88c00000 && b->slpi.memory_size == 0x02f00000 &&
	       b->ipc.smem == 0x80900000 && b->ipc.smem_size == 0x00200000 &&
	       b->rpmh.cmd_db == 0x80860000 && b->rpmh.cmd_db_size == 0x00020000 &&
	       b->ipc.ipcc == 0x00408000 && b->ipc.aoss == 0x0c300000 &&
	       b->ipc.smem_lock == 0x01f43000 && b->rpmh.rsc == 0x18220000 && b->rpmh.tcs_offset == 0xd00;
}

static bool
slpi_outside_xnu(uint32_t base, uint32_t size)
{
	for (uint64_t at = base; at < (uint64_t)base + size; at += PAGE_SIZE) {
		if (pmap_valid_page((ppnum_t)(at >> PAGE_SHIFT))) {
			hakios_say("slpi: XNU manages a page at %#x in the range starting at %#x\n", (uint32_t)at, base);
			return false;
		}
	}
	return true;
}

static bool
slpi_partition(const struct hakios_smem *area)
{
	struct smem_partition header;
	uint32_t line = 0, size = 0;
	uint32_t start = hakios_smem_partition(area, 0, SLPI_HOST, &line, &size);

	if (!start || size < sizeof(header) || !hakios_smem_peek(area, start, &header, sizeof(header)) ||
	    !((header.host0 == 0 && header.host1 == SLPI_HOST) || (header.host1 == 0 && header.host0 == SLPI_HOST)) ||
	    header.free_uncached < sizeof(header) || header.free_uncached > header.free_cached ||
	    header.free_cached > size || !line || (line & (line - 1)) || line > size) {
		hakios_say("slpi: no valid private SMEM partition for AP and host %u\n", SLPI_HOST);
		return false;
	}
	hakios_say("slpi: SMEM 0/%u offset=%#x size=%#x free=%#x cacheline=%u\n",
	    SLPI_HOST, start, size, header.free_cached - header.free_uncached, line);

	/* A cold DSP need not have published any of these. Report lengths, never
	 * payloads. In particular, the crash item need not contain printable data.
	 */
	static const uint32_t ids[] = { SLPI_SMP2P_AP, SLPI_SMP2P_REMOTE, SLPI_REASON, 478, SLPI_QUEUE_AP, 480 };
	uint32_t lengths[6] = { 0 };

	for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
		struct smem_item item;

		unsigned count = hakios_smem_items_of(area, start, line, &item, 1, ids[i]);
		if (count > 1 || (count == 1 && (!item.size || item.offset < start ||
		    (uint64_t)item.offset + item.size > (uint64_t)start + size))) {
			hakios_say("slpi: invalid private SMEM item %u count=%u\n", ids[i], count);
			return false;
		}
		if (count == 1) {
			lengths[i] = item.size;
		}
	}
	hakios_say("slpi: private item bytes 430=%u 481=%u 424=%u 478=%u 479=%u 480=%u\n",
	    lengths[0], lengths[1], lengths[2], lengths[3], lengths[4], lengths[5]);

	/* An occupied partition is a valid survey result. A cold-start plan
	 * is optional, and conveys neither ownership nor permission to write. */
	struct slpi_link_plan plan;
	if (slpi_first_link(area, &plan)) {
		hakios_say("slpi: cold link plan 430=+%u 479=+%u space=%u (read only)\n",
		    plan.smp_data, plan.queue_data, plan.end - plan.initial);
	} else {
		hakios_say("slpi: no cold link plan (read only)\n");
	}
	return true;
}

static bool
slpi_rail(const struct cmd_db_header *db, uint32_t size, const char *name)
{
	uint16_t levels[16];
	unsigned count;
	uint32_t addr = hakios_cmd_db_levels(db, size, name, levels, 16, &count);

	for (unsigned i = 0; addr && i < count; i++) {
		if (levels[i] >= SLPI_BOOT_LEVEL) {
			hakios_say("slpi: %s level=%u index=%u (read only)\n", name, (unsigned)levels[i], i);
			return true;
		}
	}
	hakios_say("slpi: missing %s at level %u or above\n", name, SLPI_BOOT_LEVEL);
	return false;
}

static bool
slpi_survey(const struct hakios_board *b)
{
	if (!slpi_layout(b)) {
		hakios_say("slpi: unsupported board or resource layout\n");
		return false;
	}
	hakios_say("slpi: survey PAS=%u IPCC=%u signals=0/2 PIL=%#x+%#x (read only)\n",
	    SLPI_PAS, SLPI_IPCC_CLIENT, b->slpi.memory, b->slpi.memory_size);

	if (!slpi_outside_xnu(b->slpi.memory, b->slpi.memory_size) ||
	    !slpi_outside_xnu(b->ipc.smem, b->ipc.smem_size) ||
	    !slpi_outside_xnu(b->rpmh.cmd_db, b->rpmh.cmd_db_size)) {
		return false;
	}

	vm_offset_t smem = ml_io_map_unmappable(b->ipc.smem, b->ipc.smem_size, VM_WIMG_WCOMB);
	if (!smem) {
		hakios_say("slpi: cannot map SMEM\n");
		return false;
	}
	bool partition = slpi_partition(&(struct hakios_smem){ (const volatile uint8_t *)smem, b->ipc.smem_size });
	ml_io_unmap(smem, b->ipc.smem_size);

	vm_offset_t mapping = ml_io_map_unmappable(b->rpmh.cmd_db, b->rpmh.cmd_db_size, VM_WIMG_WCOMB);
	if (!mapping) {
		hakios_say("slpi: cannot map command database\n");
		return false;
	}
	const struct cmd_db_header *db = (const struct cmd_db_header *)mapping;
	bool cx = slpi_rail(db, b->rpmh.cmd_db_size, "lcx.lvl");
	bool mx = slpi_rail(db, b->rpmh.cmd_db_size, "lmx.lvl");
	ml_io_unmap(mapping, b->rpmh.cmd_db_size);
	return partition && cx && mx;
}

/* The small image contains fw/slpi.mdt and one file for each backed load.
 * Check the entire layout before looking up any of the pieces. No firmware
 * bytes are copied into DSP memory and no authentication call is issued.
 */
#define SLPI_MDT_RELOCATABLE    (1u << 27)

static bool
slpi_firmware(const struct hakios_board *b, struct slpi_image_plan *plan)
{
	const char *dir = b->slpi.firmware;
	/* On a single-disk boot the small image is md0. Never combine disks. */
	int disk = mdevlookup(1) == (dev_t)-1 ? 0 : 1;
	uint64_t size = 0, high = 0, bytes = 0;
	uint32_t low = ~0u, hashes = 0, loads = 0, files = 0;
	bool relocatable = false;
	uint8_t index[SLPI_MAX_SEGMENTS];

	/* Reusing a plan after a failed lookup cannot expose an earlier image. */
	plan->count = 0;
	plan->span = 0;

	if (!dir || strcmp(dir, "fw") != 0) {
		hakios_say("slpi: expected the small image's fw directory\n");
		return false;
	}
	const uint8_t *header = hakios_image_plain_file(disk, dir, "slpi.mdt", &size);
	uint32_t count = mdt_segment_count(header, size, SLPI_MAX_SEGMENTS, PAGE_SIZE);
	if (!count) {
		hakios_say("slpi: md%d missing or invalid in-place fw/slpi.mdt\n", disk);
		return false;
	}
	uint32_t table_end = MDT_ELF_HEADER + count * MDT_SEGMENT;
	for (uint32_t i = 0; i < count; i++) {
		struct elf_segment s;

		mdt_segment(header, i, &s);
		if (MDT_HASH(s.flags)) {
			/* In the split file the hash block immediately follows the
			 * table. Its original ELF offset can still be page aligned.
			 */
			if (hashes || !s.file_size || (uint64_t)table_end + s.file_size != size ||
			    (s.offset != table_end && s.offset != ((table_end + 4095u) & ~4095u))) {
				hakios_say("slpi: invalid MDT hash layout\n");
				return false;
			}
			hashes = s.file_size;
			continue;
		}
		if (s.type != MDT_LOAD) {
			continue;
		}
		uint64_t end = (uint64_t)s.paddr + s.memory_size;
		if (s.file_size > s.memory_size || end > 0xffffffffu) {
			hakios_say("slpi: invalid MDT segment %u\n", i);
			return false;
		}
		if (!s.memory_size) {
			continue;
		}
		/* Keep the original addresses until every load has contributed
		 * to the relocation base. The table need not be in address order.
		 */
		for (uint32_t j = 0; j < loads; j++) {
			const struct slpi_image_piece *prev = &plan->piece[j];

			if (!mdt_apart(s.paddr, s.memory_size, prev->offset, prev->memory_size)) {
				hakios_say("slpi: overlapping MDT segments %u and %u\n", (unsigned)index[j], i);
				return false;
			}
		}
		if (s.flags & SLPI_MDT_RELOCATABLE) {
			relocatable = true;
		}
		low = s.paddr < low ? s.paddr : low;
		high = end > high ? end : high;
		index[loads] = (uint8_t)i;
		plan->piece[loads++] = (struct slpi_image_piece){
			.offset = s.paddr, .file_size = s.file_size, .memory_size = s.memory_size,
		};
		bytes += s.file_size;
	}
	uint32_t base = relocatable ? low : b->slpi.memory;
	if (!hashes || !loads || !bytes || low < base || high <= base ||
	    ((high - base + 4095u) & ~4095ull) > b->slpi.memory_size) {
		hakios_say("slpi: incomplete MDT or image outside reservation\n");
		return false;
	}

	for (uint32_t i = 0; i < loads; i++) {
		struct slpi_image_piece *s = &plan->piece[i];
		char name[16];
		uint64_t length = 0;

		s->offset -= base;
		if (!s->file_size) {
			continue;       /* zero-filled memory has no backing file */
		}
		snprintf(name, sizeof(name), "slpi.b%02u", (unsigned)index[i]);
		s->data = hakios_image_plain_file(disk, dir, name, &length);
		if (!s->data || length != s->file_size) {
			hakios_say("slpi: md%d fw/%s missing, not in place or wrong length (got %llu, expected %u)\n",
			    disk, name, (unsigned long long)length, s->file_size);
			return false;
		}
		s->length = (uint32_t)length;
		files++;
	}
	plan->span = (uint32_t)(high - base);
	plan->count = loads;
	hakios_say("slpi: md%d in-place MDT=%u hash=%u entries=%u loads=%u files=%u bytes=%u span=%#x %s\n",
	    disk, (uint32_t)size, hashes, count, loads, files, (uint32_t)bytes, (uint32_t)(high - base),
	    relocatable ? "relocatable" : "fixed");
	return true;
}

static bool
slpi_registry_check(void)
{
	struct slpi_catalog table;
	int disk = mdevlookup(1) == (dev_t)-1 ? 0 : 1;
	uint64_t size = 0;
	const uint8_t *p = hakios_image_plain_file(disk, "fw", "slpi.registry", &size);
	if (!slpi_catalog_open(&table, p, size)) return false;
	hakios_say("slpi: checked %u private sensor records in place\n", table.count);
	return true;
}

void
hakios_slpi_init(void)
{
	uint32_t enable = 0, sensors = 0, step = 0;

	if (!PE_parse_boot_argn("slpi", &enable, sizeof(enable)) || enable != 1 ||
	    !PE_parse_boot_argn("sensors", &sensors, sizeof(sensors)) || sensors != 1 ||
	    !PE_parse_boot_argn("slpi_step", &step, sizeof(step)) || (step < 1 || step > 3)) {
		return;
	}
	const struct hakios_board *b = hakios_board();
	bool ok = slpi_survey(b);
	hakios_say("slpi: step 1 %s (read only, DSP not started)\n", ok ? "ok" : "failed");
	if (ok && step >= 2) {
		struct slpi_image_plan plan;

		ok = slpi_firmware(b, &plan);
		hakios_say("slpi: step 2 %s (layout only, DSP not started)\n", ok ? "ok" : "failed");
	}
	if (ok && step == 3) {
		ok = slpi_registry_check();
		hakios_say("slpi: step 3 %s (catalogue only, DSP not started)\n", ok ? "ok" : "failed");
	}
}
