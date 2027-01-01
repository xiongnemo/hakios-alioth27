/*
 * The separate sensor DSP on alioth (SM8250, qcom,ssc@5c00000), Android's "slpi": looked at, started, linked, its
 * sensors' process given its files, and its light sensor, accelerometer and gyroscope read. All of it off by default.
 *
 * Boot-arg slpi=1 requests the sensor DSP on alioth. Off by default.
 * Boot-arg sensors=1 must also be present for the sensor DSP.
 * Boot-arg slpi_step=N performs the steps up to N, each run one more than the run before it proved. Missing or unsupported steps do nothing.
 *
 *   1  reads   the shared memory (SMEM) and the command database. No doorbell is rung.
 *   2  reads   the firmware in the small image: its layout, in place
 *   3  reads   the private catalogue of the sensors' files, fw/slpi.registry (with N = 4 or 5 it is not needed)
 *   4  starts  the DSP: its header and image to TrustZone, our two items into the shared memory, its rails, out of
 *              reset, and its first words (SMP2P, "ready") waited for
 *   5  links   GLINK, and on it QRTR: hello both ways and the services the DSP tells of
 *   6  serves  its sensors' process those files over FastRPC (board/slpi_rpc.h), and with N = 6 asks the sensor hub which
 *              sensors it has (board/ssc.c), none started
 *   7  reads   the accelerometer, the gyroscope and the light sensor for slpi_seconds, a line a second; nobody else is
 *              given them
 *   8  gives   them to the system (sysctl kern.hakios.motion and its ring, sensors_wanted; the light to the panel's
 *              automatic brightness) until the run ends. Without step 7.
 *
 * Steps 4 and up run on a thread beside the system's start. What is started is stopped when the steps are over -- at once
 * with N = 4 to 7, however they went, and at the end of the run with N = 8 -- and on a panic's way back to the loader:
 * the hub's client and the calls closed, the link taken down, the DSP asked to stop (bit 0 of our entry "master-kernel")
 * and its acknowledgement waited for, TrustZone asked to shut it down, the SMMU put back, "slpi: off" said to the
 * always-on processor. The sensors' process gives up some 40 s after the start if nobody serves it (seen on Linux on
 * this phone): steps 4 and 5 are over long before that. A DSP that a kernel before this one left running is stopped the
 * same way first; one that was shut down without having said it stopped is not started again unless it is asked for.
 *
 * Boot-arg slpi_seconds=S: how long step 7 samples (default 30).
 * Boot-arg slpi_als_hz=N: the light sensor at N readings a second, 100 at most (default 0: when the light changes).
 * Boot-arg slpi_pause=MS: how long the run's last step waits after each line that says what it is about to do, for the loader to have it (default 2200; none with slpi_step=8).
 * Boot-arg slpi_again=1: a sensor DSP that was shut down without having said it stopped is started again all the same.
 *
 * With the audio DSP (adsp=1) or without it. The two have their own partition, items, doorbells, queues and tables; what
 * they share is each behind a lock both take: the mailbox to the always-on processor, the allocation in the shared
 * memory, RPMh's command slots and the request for LCX and LMX (board/dsp_rails.h), a call to TrustZone, the SMMU's free
 * registers. IPCC's registers take one word a write and need none.
 *
 * The way is the audio DSP's (board/adsp.c), as the phone's 16.5 port drives this DSP every day (devices/redmi-k40,
 * hakios.slpi.c); the numbers are the phone's device tree's (qcom,smp2p-dsps, qcom,glink/dsps, qcom,ssc).
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <sys/board/motion.h>
#include <sys/board/qrtr.h>
#include <vm/memory_types.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>
#include "board.h"
#include "power_rest.h"
#include "cache.h"
#include "cmd_db.h"
#include "dsp_rails.h"
#include "image.h"
#include "ipc.h"
#include "kernel.h"
#include "log.h"
#include "scm.h"
#include "slpi_image.h"
#include "slpi_link.h"
#include "slpi_catalog.h"
#include "time.h"
#define HAKIOS_MMIO_EXACT
#include "mmio.h"
#include "rpmh.h"

/* What the other DSPs' drivers use as well (board/soc.c). */
extern lck_mtx_t hakios_aop_mailbox_lock, hakios_smem_alloc_lock, hakios_scm_lock, hakios_smmu_lock;

extern boolean_t pmap_valid_page(ppnum_t pn);
void hakios_slpi_init(void);
void hakios_slpi_stop(void);
void hakios_slpi_quiesce(void);

#define SLPI_LAST_STEP          8u
#ifndef SLPI_WATCH_US
#define SLPI_WATCH_US           3000000ull      /* how long the DSP is watched after its "up", as the audio DSP is */
#endif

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
	plan->header = header;
	plan->header_size = (uint32_t)size;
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

/* ---- from here on the DSP is started (slpi_step=4 and up) ----------------------------------------------- */

static LCK_GRP_DECLARE(slpi_lock_group, "hakios-slpi");

static uint32_t last_step, pause_ms = 2200;
static uint32_t step;                   /* the one being performed */
static bool quiet;                      /* the system has the sensors: only what matters goes to the loader's log */
static bool leaving;                    /* on the way back to the loader after a panic: no lock is taken, nothing sleeps */
static volatile bool ending;            /* the run ends: the steps stop where they are, and the DSP is stopped */
static volatile bool steps_run;         /* the steps' thread */
static char last_write[96] = "nothing written";
static struct slpi_image_plan image;    /* step 2's: its files lie in the RAM disk */

static int
say_list(bool aloud, const char *format, va_list list)
{
	char line[400];
	int length = vsnprintf(line, sizeof(line), format, list);

	if (aloud || !quiet || leaving) {
		loader_log_line(line);
	}
	if (!leaving && ml_get_interrupts_enabled()) {
		printf("%s", line);
	}
	return length;
}

static int say(const char *format, ...) __printflike(1, 2);
static int tell(const char *format, ...) __printflike(1, 2);

static int
say(const char *format, ...)
{
	va_list list;
	int length;

	va_start(list, format);
	length = say_list(false, format, list);
	va_end(list);
	return length;
}

static int
tell(const char *format, ...)
{
	va_list list;
	int length;

	va_start(list, format);
	length = say_list(true, format, list);
	va_end(list);
	return length;
}
#define printf say

/* Text the DSP writes, made fit for the log (board/adsp.c): up to a zero, every byte that is not printable ASCII a '?'. */
static char *
printable(char *to, size_t to_size, const void *from, size_t size)
{
	const uint8_t *in = from;
	size_t n;

	for (n = 0; n < size && n < to_size - 1 && in[n] != 0; n++) {
		to[n] = in[n] >= 0x20 && in[n] <= 0x7e ? (char)in[n] : '?';
	}
	to[n] = 0;
	return to;
}

struct block {
	const char *name;
	uint32_t phys, size;
	vm_offset_t base;
};
/* where they are: the SoC file's ipc { } and rpmh { }, at the start */
static struct block aoss = { "mailbox", 0, 0x400, 0 }, ipcc = { "ipcc", 0, 0x1000, 0 }, rsc = { "rsc", 0, 0x10000, 0 };
static struct block smem_lock = { "shared memory's lock", 0, 0x1000, 0 };

static void
need(struct block *b)
{
	if (b->base == 0) {
		b->base = ml_io_map(b->phys, b->size);
	}
}

/* Time for the loader to note what has just been said, in the step this run is for. */
static void
hold(void)
{
	if (step >= last_step && pause_ms && !quiet && !leaving && !ending) {
		sleep_ms(pause_ms);
	}
}

static void
announce(const char *what)
{
	printf("slpi: step %u: %s\n", step, what);
	hold();
}

/* ---- the shared memory: our partition with the DSP (0 and 3) ---- */

#define SMEM_PHYS               ((unsigned long)hakios_board()->ipc.smem)
#define SMEM_SIZE               (hakios_board()->ipc.smem_size)

static const volatile uint8_t *smem;

static struct hakios_smem
smem_area(void)
{
	if (smem == NULL) {
		smem = (const volatile uint8_t *)ml_io_map_unmappable(SMEM_PHYS, SMEM_SIZE, VM_WIMG_WCOMB);
	}
	return (struct hakios_smem){ smem, SMEM_SIZE };
}

static bool
smem_peek(uint64_t offset, void *to, uint32_t size)
{
	struct hakios_smem area = smem_area();

	return hakios_smem_peek(&area, offset, to, size);
}

static void
smem_poke(uint32_t offset, uint32_t value)
{
	wr((vm_offset_t)smem + offset, value);
}

static uint32_t
smem_word(uint32_t offset)
{
	return rd((vm_offset_t)smem + offset);
}

static uint32_t
smem_item(uint32_t item, uint32_t *size)
{
	struct hakios_smem area = smem_area();

	return hakios_smem_item(&area, 0, SLPI_HOST, item, size);
}

#define LOCK_OWNER              0x000
#define LOCK_US                 1u

/* An item of ours made in the partition, as Linux's qcom_smem_alloc_private() makes one (board/adsp.c: item_make()). */
static bool
item_make(uint32_t item, uint32_t bytes)
{
	struct hakios_smem area = smem_area();
	struct smem_partition header;
	struct smem_entry entry;
	const uint32_t item_size = (bytes + 7) & ~7u, need_bytes = sizeof(entry) + item_size;
	uint32_t owner = ~0u, at, line = 0, size = 0, partition = hakios_smem_partition(&area, 0, SLPI_HOST, &line, &size);
	bool made = false;

	if (partition == 0) {
		printf("slpi: %u: there is no partition for us and the sensor DSP\n", step);
		return false;
	}
	lck_mtx_lock(&hakios_smem_alloc_lock);  /* (the other DSPs' drivers take the hardware's lock under the same number) */
	need(&smem_lock);
	for (uint32_t ms = 0; ms <= 1000; ms++) {
		wr(smem_lock.base + LOCK_OWNER, LOCK_US);
		owner = rd(smem_lock.base + LOCK_OWNER);
		if (owner == LOCK_US) {
			break;
		}
		sleep_ms(1);
	}
	if (owner != LOCK_US) {
		printf("slpi: %u: THE LOCK IS HELD BY PROCESSOR %u AND STAYS SO FOR A SECOND: nothing is written\n", step, owner);
		lck_mtx_unlock(&hakios_smem_alloc_lock);
		return false;
	}
	if (!smem_peek(partition, &header, sizeof(header)) || header.size != size || header.free_uncached > header.free_cached ||
	    header.free_cached > header.size) {
		printf("slpi: %u: the partition's marks make no sense: nothing is written\n", step);
		goto out;
	}
	for (at = sizeof(header); at < header.free_uncached;) {
		if (!smem_peek((uint64_t)partition + at, &entry, sizeof(entry)) || entry.canary != SMEM_CANARY || entry.item == item ||
		    entry.size > header.size) {
			break;
		}
		at += sizeof(entry) + entry.padding_header + entry.size;
	}
	if (at != header.free_uncached || need_bytes > header.free_cached - at) {
		printf("slpi: %u: item %u: the partition's entries end at +%#x and its mark is +%#x, %u bytes wanted of %u: nothing is "
		    "written\n", step, item, at, header.free_uncached, need_bytes, header.free_cached - header.free_uncached);
		goto out;
	}
	snprintf(last_write, sizeof(last_write), "step %u made item %u in the shared memory", step, item);
	smem_poke(partition + at, SMEM_CANARY | item << 16);
	smem_poke(partition + at + 4, item_size);
	smem_poke(partition + at + 8, item_size - bytes);
	smem_poke(partition + at + 12, 0);
	hakios_barrier();
	smem_poke(partition + (uint32_t)__offsetof(struct smem_partition, free_uncached), at + need_bytes);
	hakios_barrier();
	made = true;
out:
	wr(smem_lock.base + LOCK_OWNER, 0);
	lck_mtx_unlock(&hakios_smem_alloc_lock);
	return made;
}

/* ---- SMP2P ---- */

/* The bits of the DSP's entry "slave-kernel" (dt: the interrupts of qcom,ssc@5c00000). */
#define DSP_FATAL               (1u << 0)
#define DSP_READY               (1u << 1)
#define DSP_HANDOVER            (1u << 2)
#define DSP_STOP_ACK            (1u << 3)
#define OUR_ENTRY_STOP          "master-kernel" /* dt: qcom,force-stop */
#define DSP_STOP                (1u << 0)

static uint32_t our_item;
static bool smp2p_agreed, smp2p_restart_acks, smp2p_restart_acked;

static bool
dsp_words(struct smp2p *words)
{
	static uint32_t at;
	uint32_t size = 0;

	if (at == 0) {
		at = smem_item(SLPI_SMP2P_REMOTE, &size);
		if (at == 0 || size < sizeof(*words)) {
			at = 0;
			return false;
		}
	}
	return smem_peek(at, words, sizeof(*words)) && words->magic == SMP2P_MAGIC;
}

static uint32_t
dsp_state(const struct smp2p *words)
{
	int entry = smp2p_entry(words, "slave-kernel");

	return entry < 0 ? 0 : words->entry[entry].value;
}

static void
show_words(const char *prefix, const struct smp2p *words)
{
	char line[320];
	int at = 0;

	line[0] = 0;
	for (unsigned i = 0; i < words->valid && i < 16 && at < (int)sizeof(line) - 40; i++) {
		char name[sizeof(words->entry[i].name) + 1];

		at += snprintf(line + at, sizeof(line) - (size_t)at, " %s = %#x;", printable(name, sizeof(name), words->entry[i].name,
		    sizeof(words->entry[i].name)), words->entry[i].value);
	}
	printf("slpi: %u: %s: SMP2P version %u, features %#x, from processor %u to %u, flags %#x, %u of %u entries:%s\n", step, prefix,
	    words->version & 0xff, words->version >> 8, words->local, words->remote, words->flags, words->valid, words->total, line);
}

static void
show_crash_reason(void)
{
	char raw[80], text[81];
	uint32_t size = 0, at = smem_item(SLPI_REASON, &size);

	size = size < sizeof(raw) ? size : sizeof(raw);
	if (at == 0 || size == 0 || !smem_peek(at, raw, size)) {
		printf("slpi: %u: item %u, the DSP's last words: not there\n", step, SLPI_REASON);
		return;
	}
	printf("slpi: %u: THE SENSOR DSP'S LAST WORDS (item %u): \"%s\"\n", step, SLPI_REASON, printable(text, sizeof(text), raw, size));
}

/* ---- the doorbells, and the mailbox to the always-on processor ---- */

static struct {
	uint32_t glink, smp2p, said;
	uint64_t since;
} doorbell;

/* The sensor DSP's rings, counted and cleared; another's is left for whoever listens for it (board/adsp.c). */
static bool
doorbells(void)
{
	for (unsigned i = 0; i < 8; i++) {
		uint32_t who = rd(ipcc.base + IPCC_RECEIVED);

		if (who == IPCC_NOBODY || who >> 16 != SLPI_IPCC_CLIENT) {
			return i != 0;
		}
		wr(ipcc.base + IPCC_CLEAR, who);
		doorbell.glink += (who & 0xffff) == IPCC_GLINK;
		doorbell.smp2p += (who & 0xffff) == IPCC_SMP2P;
		if (doorbell.said++ < 16) {
			uint64_t now = now_us() - doorbell.since;

			printf("slpi: doorbell: +%llu.%03llu ms: signal %u of the sensor DSP; heard and cleared\n", now / 1000, now % 1000,
			    who & 0xffff);
		}
	}
	return true;
}

static void
ring_dsp(uint32_t signal)
{
	hakios_barrier();
	wr(ipcc.base + IPCC_SEND, SLPI_IPCC_CLIENT << 16 | signal);
}

static void
listen_to_doorbells(bool on)
{
	need(&ipcc);
	doorbells();
	wr(ipcc.base + (on ? IPCC_ENABLE : IPCC_DISABLE), SLPI_IPCC_CLIENT << 16 | IPCC_SMP2P);
	wr(ipcc.base + (on ? IPCC_ENABLE : IPCC_DISABLE), SLPI_IPCC_CLIENT << 16 | IPCC_GLINK);
	doorbells();
}

static uint32_t our_box;                /* where in the message memory our mailbox is; 0: not open */

static bool
mailbox_wait(uint32_t offset, uint32_t value, uint32_t ms)
{
	for (uint32_t i = 0; i < ms * 10; i++) {
		if (rd(aoss.base + offset) == value) {
			return true;
		}
		sleep_us(100);
	}
	return rd(aoss.base + offset) == value;
}

/* One of our words of the mailbox set, its doorbell rung and the always-on processor's own word waited for. */
static bool
mailbox_step(uint32_t ours, uint32_t theirs, const char *what)
{
	wr(aoss.base + ours, QMP_UP);
	hakios_barrier();
	wr(ipcc.base + IPCC_SEND, IPCC_AOP << 16 | 0);
	if (mailbox_wait(theirs, QMP_UP, 1000)) {
		return true;
	}
	printf("slpi: %u: THE ALWAYS-ON PROCESSOR DOES NOT %s within a second; our side is taken down again\n", step, what);
	wr(aoss.base + QMP_OUR_CHANNEL, QMP_DOWN);
	wr(aoss.base + QMP_OUR_LINK, QMP_DOWN);
	hakios_barrier();
	wr(ipcc.base + IPCC_SEND, IPCC_AOP << 16 | 0);
	return false;
}

/* Linux's qmp_open(), as board/adsp.c does it; what is done already is found done. Under the mailbox's lock. */
static bool
mailbox_open(void)
{
	uint32_t box, size;

	need(&aoss);
	need(&ipcc);
	box = rd(aoss.base + QMP_OUR_BOX);
	size = rd(aoss.base + QMP_OUR_BOX_SIZE);
	if (rd(aoss.base + QMP_MAGIC) != QMP_MAGIC_VALUE || rd(aoss.base + QMP_VERSION) != 1 || !qmp_box_usable(box, size, aoss.size)) {
		printf("slpi: %u: not a mailbox this knows (magic %#x, version %u, ours %u bytes at +%#x)\n", step, rd(aoss.base + QMP_MAGIC),
		    rd(aoss.base + QMP_VERSION), size, box);
		return false;
	}
	if (rd(aoss.base + QMP_OUR_LINK) == QMP_UP && rd(aoss.base + QMP_OUR_LINK_ACK) == QMP_UP &&
	    rd(aoss.base + QMP_OUR_CHANNEL) == QMP_UP && rd(aoss.base + QMP_THEIR_CHANNEL) == QMP_UP &&
	    rd(aoss.base + QMP_OUR_CHANNEL_ACK) == QMP_UP) {
		printf("slpi: %u: the mailbox to the always-on processor is open already\n", step);
		our_box = box;
		return true;
	}
	snprintf(last_write, sizeof(last_write), "step %u opened the always-on processor's mailbox", step);
	wr(aoss.base + QMP_THEIR_LINK_ACK, rd(aoss.base + QMP_THEIR_LINK));
	if (!mailbox_step(QMP_OUR_LINK, QMP_OUR_LINK_ACK, "ACKNOWLEDGE OUR LINK") ||
	    !mailbox_step(QMP_OUR_CHANNEL, QMP_THEIR_CHANNEL, "OPEN ITS CHANNEL") ||
	    !mailbox_step(QMP_THEIR_CHANNEL_ACK, QMP_OUR_CHANNEL_ACK, "ACKNOWLEDGE OUR CHANNEL")) {
		return false;
	}
	printf("slpi: %u: THE MAILBOX TO THE ALWAYS-ON PROCESSOR IS OPEN\n", step);
	our_box = box;
	return true;
}

/* A message to the always-on processor (Linux's qmp_send()). */
static bool
mailbox_send(const char *text)
{
	uint32_t words[QMP_MESSAGE / 4] = { 0 };
	bool sent = false;

	if (!leaving) {
		lck_mtx_lock(&hakios_aop_mailbox_lock);
	}
	if ((our_box == 0 && (leaving || !mailbox_open())) || rd(aoss.base + our_box) != 0) {
		printf("slpi: %u: the mailbox is not open, or still holds a message: not sent: %s\n", step, text);
		goto out;
	}
	strlcpy((char *)words, text, sizeof(words));
	snprintf(last_write, sizeof(last_write), "step %u sent the always-on processor a message", step);
	for (unsigned i = 0; i < QMP_MESSAGE / 4; i++) {
		wr(aoss.base + our_box + 4 + 4 * i, words[i]);
	}
	wr(aoss.base + our_box, QMP_MESSAGE);
	(void)rd(aoss.base + our_box);
	wr(ipcc.base + IPCC_SEND, IPCC_AOP << 16 | 0);
	sent = mailbox_wait(our_box, 0, 1000);
	if (!sent) {
		wr(aoss.base + our_box, 0);
	}
	printf("slpi: %u: the always-on processor %s \"%s\"\n", step, sent ? "has taken" : "DOES NOT TAKE", text);
out:
	if (!leaving) {
		lck_mtx_unlock(&hakios_aop_mailbox_lock);
	}
	return sent;
}

/* ---- RPMh: the two rails the DSP starts on, LCX and LMX (board/adsp.c says why; board/dsp_rails.h: shared with it) ---- */

static bool
rails(uint32_t level)
{
	static const char *const names[2] = { "lcx.lvl", "lmx.lvl" };
	static const struct cmd_db_header *db;
	const struct hakios_board *b = hakios_board();
	uint32_t addresses[2] = { 0, 0 }, values[2] = { 0, 0 }, ask;
	const char *problem = NULL;

	if (db == NULL) {
		db = (const struct cmd_db_header *)ml_io_map_unmappable(b->rpmh.cmd_db, b->rpmh.cmd_db_size, VM_WIMG_WCOMB);
	}
	need(&rsc);
	if (!leaving) {
		hakios_rpmh_lock();
	}
	ask = dsp_rails_level(DSP_RAILS_SENSORS, level);
	for (unsigned r = 0; r < 2 && problem == NULL; r++) {
		uint16_t levels[16];
		unsigned count = 0, l = 0;

		addresses[r] = hakios_cmd_db_levels(db, b->rpmh.cmd_db_size, names[r], levels, 16, &count);
		while (l < count && levels[l] < ask) {
			l++;
		}
		values[r] = l;
		problem = addresses[r] == 0 || l == count ? "no such rail or level" : NULL;
	}
	if (problem == NULL) {
		snprintf(last_write, sizeof(last_write), "step %u asked RPMh for the DSP's rails at level %u", step, ask);
		problem = hakios_rpmh_send_rsc(rsc.base, b->rpmh.tcs_offset, addresses, values, 2);
	}
	if (problem != NULL) {
		(void)dsp_rails_level(DSP_RAILS_SENSORS, 0);
	}
	if (!leaving) {
		hakios_rpmh_unlock();
	}
	printf("slpi: %u: RPMh asked for lcx.lvl (%#x) = %u and lmx.lvl (%#x) = %u%s: %s\n", step, addresses[0], values[0], addresses[1],
	    values[1], level == 0 ? (ask == 0 ? ", given back" : ", ours given back and the audio DSP's kept") : "",
	    problem != NULL ? problem : "done");
	return problem == NULL;
}

/* ---- TrustZone, and stopping the DSP ---- */

static bool dsp_started;                /* TrustZone has been asked to let it out of reset, and has not said no */
static bool rails_asked;                /* our request for its rails stands (until it asks for its own, or is shut down) */
static bool stopped_by_its_word;

/* A call about the DSP's image (PAS 12): done, and answered with no error of its own. */
static bool
pas(const char *what, uint64_t function, uint64_t arguments, uint64_t second, uint64_t third)
{
	uint64_t answer = ~0ull;
	int result;

	printf("slpi: %u: about to ask TrustZone %s: %#llx(%u, %#llx, %#llx)\n", step, what, function, SLPI_PAS, second, third);
	snprintf(last_write, sizeof(last_write), "step %u asked TrustZone %s", step, what);
	if (!leaving) {
		lck_mtx_lock(&hakios_scm_lock);
	}
	result = hakios_scm_call(function | SCM_64 | SCM_SIP, arguments, SLPI_PAS, second, third, &answer);
	if (!leaving) {
		lck_mtx_unlock(&hakios_scm_lock);
	}
	printf("slpi: %u: TrustZone returns %d, answer %#llx\n", step, result, answer);
	return result == 0 && answer == 0;
}

static uint32_t
our_item_find(void)
{
	uint32_t size = 0, at = smem_item(SLPI_SMP2P_AP, &size);

	return at != 0 && size >= sizeof(struct smp2p) ? at : 0;
}

/* What Linux does when the DSP rings for SMP2P: agree on the features once, and answer a restart (board/adsp.c). */
static void
dsp_listen(const struct smp2p *theirs)
{
	struct smp2p ours;

	if (our_item == 0 || !smem_peek(our_item, &ours, sizeof(ours)) || ours.magic != SMP2P_MAGIC) {
		return;
	}
	if (!smp2p_agreed) {
		uint32_t features = (ours.version >> 8) & (theirs->version >> 8);

		if ((theirs->version & 0xff) != (ours.version & 0xff)) {
			return;
		}
		if (features != ours.version >> 8) {
			smem_poke(our_item + SMP2P_AT_VERSION, features << 8 | (ours.version & 0xff));
		}
		smp2p_restart_acks = features & SMP2P_RESTART_ACKS;
		smp2p_agreed = true;
		printf("slpi: %u: the DSP and we agree on SMP2P: version %u, features %#x\n", step, ours.version & 0xff, features);
	}
	if (smp2p_restart_acks && ((theirs->flags & SMP2P_RESTART_DONE) != 0) != smp2p_restart_acked) {
		smp2p_restart_acked = !smp2p_restart_acked;
		printf("slpi: %u: the DSP's flags say it has restarted (%#x): answered\n", step, theirs->flags);
		smem_poke(our_item + SMP2P_AT_FLAGS, (ours.flags & ~SMP2P_RESTART_ACK) | (smp2p_restart_acked ? SMP2P_RESTART_ACK : 0));
		ring_dsp(IPCC_SMP2P);
	}
}

/* Linux's qcom_q6v5_request_stop(): our bit "stop", the DSP's "stop ack" waited for, our bit taken back. */
static bool
dsp_ask_to_stop(uint32_t bound_ms)
{
	struct smp2p ours, theirs;
	uint32_t at = our_item_find(), state, value_at;
	uint64_t asked, now;
	int entry;

	if (at == 0 || !smem_peek(at, &ours, sizeof(ours)) || ours.magic != SMP2P_MAGIC || (ours.version & 0xff) != SMP2P_VERSION ||
	    (entry = smp2p_entry(&ours, OUR_ENTRY_STOP)) < 0 || !dsp_words(&theirs) || smp2p_entry(&theirs, "slave-kernel") < 0) {
		printf("slpi: %u: the DSP is not asked to stop first: one of the two has no SMP2P item to say it in\n", step);
		return false;
	}
	state = dsp_state(&theirs);
	if (state & DSP_STOP_ACK) {
		printf("slpi: %u: the DSP is not asked to stop: its entry says %#x, that it has stopped when asked before\n", step, state);
		return true;
	}
	if (!(state & DSP_READY) || (state & DSP_FATAL)) {
		printf("slpi: %u: the DSP is not asked to stop first: its entry says %#x, not \"up\"\n", step, state);
		return false;
	}
	need(&ipcc);
	value_at = at + SMP2P_AT_VALUE((uint32_t)entry);
	snprintf(last_write, sizeof(last_write), "step %u asked the sensor DSP to stop", step);
	smem_poke(value_at, ours.entry[entry].value | DSP_STOP);
	ring_dsp(IPCC_SMP2P);
	asked = now = now_us();
	while (now - asked < bound_ms * 1000ull && !(dsp_words(&theirs) && (dsp_state(&theirs) & (DSP_STOP_ACK | DSP_FATAL)))) {
		sleep_us(200);
		now = now_us();
	}
	state = dsp_words(&theirs) ? dsp_state(&theirs) : 0;
	printf("slpi: %u: THE SENSOR DSP %s THE STOP after %llu.%03llu ms; its entry says %#x\n", step, state & DSP_STOP_ACK ?
	    "ACKNOWLEDGES" : "DOES NOT ACKNOWLEDGE", (now - asked) / 1000, (now - asked) % 1000, state);
	smem_poke(value_at, ours.entry[entry].value & ~DSP_STOP);
	ring_dsp(IPCC_SMP2P);
	return (state & DSP_STOP_ACK) != 0;
}

/* ---- GLINK and QRTR (board/dsp_link.h; items 478 to 480 of our partition with the sensor DSP) ---- */

enum { CHANNEL_QRTR, CHANNEL_FASTRPC, CHANNELS };
#define ITEM_GLINK_OUR_QUEUE    SLPI_QUEUE_AP
#define DSP_LINK                "slpi"
#define DSP_LINK_CLIENT         SLPI_IPCC_CLIENT
#define DSP_LINK_LOCKS          slpi_lock_group
/* (dt: qcom,intents of qcom,slpi_qrtr, and of qcom,msm_fastrpc_rpmsg: answers of a few words each) */
#define DSP_LINK_CHANNELS \
	[CHANNEL_QRTR] = { .name = "IPCRTR", .ours = 1, .intents = { { 0x800, 5 }, { 0x2000, 3 }, { 0x4400, 2 } } }, \
	[CHANNEL_FASTRPC] = { .name = "fastrpcglink-apps-dsp", .ours = 2, .intents = { { 0x80, 16 }, { 0, 0 }, { 0, 0 } } },
#include "dsp_link.h"

#include "slpi_rpc.h"

static volatile bool link_wanted, link_runs;

/* Service discovery and finite FastRPC setup calls stay at 1 ms.
 * The listener's next2 then waits indefinitely for work from the DSP. */
static const struct glink_idle_ops slpi_idle = { .feature = HAKIOS_HAS_SLPI };

static void
link_thread(__unused void *parameter, __unused wait_result_t result)
{
	struct smp2p words, last;
	struct glink_packet *packet;
	struct glink_poll poll = { 0 };

	link_thread_is = current_thread();
	bzero(&last, sizeof(last));
	dsp_words(&last);
	while (__atomic_load_n(&link_wanted, __ATOMIC_ACQUIRE)) {
		glink_idle_wait(&poll);
		rest_count(REST_SLPI_LOOK);
		bool busy = doorbells();
		if (!dsp_words(&words)) {
			busy = true;
		} else if (memcmp(&words, &last, sizeof(words)) != 0) {
			busy = true;
			last = words;
			dsp_listen(&words);
			if ((dsp_state(&words) & DSP_FATAL) && !glink.given_up) {
				/* (nothing sent waits for an intent or an answer of a DSP that has died) */
				lck_mtx_lock(&glink_lock);
				glink.given_up = true;
				lck_mtx_unlock(&glink_lock);
				tell("slpi: link: THE SENSOR DSP SAYS IT HAS GIVEN UP (\"slave-kernel\" = %#x)\n", dsp_state(&words));
				show_crash_reason();
			}
		}
		for (;;) {
			unsigned from = CHANNELS;

			lck_mtx_lock(&glink_lock);
			glink_pump();
			packet = NULL;
			for (unsigned c = 0; c < CHANNELS && packet == NULL; c++) {
				struct glink_channel *channel = &glink.channel[c];

				if ((packet = channel->first) != NULL) {
					channel->first = packet->next;
					channel->last = channel->first == NULL ? NULL : channel->last;
					from = c;
				}
			}
			if (packet == NULL) {
				glink_idle_polled(&poll, busy);
				lck_mtx_unlock(&glink_lock);
				break;
			}
			lck_mtx_unlock(&glink_lock);
			busy = true;
			if (from == CHANNEL_QRTR) {
				lck_mtx_lock(&qrtr_calling);
				qrtr_input(packet->data, packet->length);
				lck_mtx_unlock(&qrtr_calling);
			} else {
				rpc_input(packet->data, packet->length);
			}
			kfree_data(packet, sizeof(*packet) + packet->length);
		}
		lck_mtx_lock(&qrtr_calling);
		qrtr_fresh();
		lck_mtx_unlock(&qrtr_calling);
	}
	glink_idle_report(&poll);
	link_runs = false;
	thread_terminate(current_thread());
}

static void
link_stop(void)
{
	struct glink_packet *packet;

	if (link_runs) {
		__atomic_store_n(&link_wanted, false, __ATOMIC_RELEASE);
		glink_idle_stop();
		for (unsigned ms = 0; ms < 2000 && link_runs; ms++) {
			sleep_ms(1);
		}
		printf("slpi: link: %s; GLINK said %u and heard %u messages, QRTR sent %u and received %u datagrams, %u calls of ours; its "
		    "doorbells heard: GLINK %u, SMP2P %u\n", link_runs ? "THE THREAD DOES NOT END" : "down", glink.said, glink.heard, qrtr_out,
		    qrtr_in, rpc.calls, doorbell.glink, doorbell.smp2p);
	}
	lck_mtx_lock(&glink_lock);
	glink.up = false;
	for (unsigned c = 0; c < CHANNELS; c++) {
		struct glink_channel *channel = &glink.channel[c];

		channel->open = false;
		while ((packet = channel->first) != NULL) {
			channel->first = packet->next;
			kfree_data(packet, sizeof(*packet) + packet->length);
		}
		channel->last = NULL;
	}
	lck_mtx_unlock(&glink_lock);
	lck_mtx_lock(&qrtr_lock);
	bzero(qrtr_servers, sizeof(qrtr_servers));
	lck_mtx_unlock(&qrtr_lock);
	qrtr_peer = 0;
}

/*
 * The hub's client and the calls closed, the link taken down, the DSP asked to stop, then shut down by TrustZone, then
 * the SMMU put back and the always-on processor told that the image is gone. By the steps' thread, or on a panic's way
 * back to the loader (leaving) by the one processor left.
 */
static bool
dsp_shutdown(const char *why)
{
	printf("slpi: %u: %s: the sensor DSP is asked to stop, then TrustZone to shut it down\n", step, why);
	if (!leaving) {
		hakios_ssc_slpi_close();
		rpc_end();
		link_stop();
		rpc_wait();
	}
	stopped_by_its_word = dsp_ask_to_stop(leaving ? 2000 : 5000);
	if (!pas("to shut the sensor DSP down", SCM_PAS_SHUTDOWN, SCM_ONE_VALUE, 0, 0)) {
		/* (it may still run: its memory, its rails and the SMMU's tables stay as they are) */
		tell("slpi: %u: TRUSTZONE DOES NOT SHUT THE SENSOR DSP DOWN\n", step);
		return false;
	}
	dsp_started = false;
	printf("slpi: %u: THE SENSOR DSP IS SHUT DOWN\n", step);
	rpc_space_off();
	listen_to_doorbells(false);
	mailbox_send("{class: image, res: load_state, name: slpi, val: off}");
	if (rails_asked) {
		rails_asked = false;
		rails(0);
	}
	return true;
}

/* ---- step 4: the DSP started ---- */

/* The header to TrustZone, for its signature, and where the image will be. */
static bool
start_header(void)
{
	struct smp2p words;
	vm_offset_t page = 0;
	bool taken;

	if (dsp_words(&words)) {
		show_words("the DSP has left words in the shared memory", &words);
		announce("have a sensor DSP that a kernel before this one may have left running shut down");
		if (!dsp_shutdown("it may be running")) {
			return false;
		}
		if (!stopped_by_its_word) {
			uint32_t again = 0;

			if (!PE_parse_boot_argn("slpi_again", &again, sizeof(again)) || again == 0) {
				printf("slpi: %u: THE SENSOR DSP IS NOT STARTED AGAIN: it was shut down without having acknowledged a stop, and "
				    "with another DSP a start after that reset a phone (slpi_again=1 to try all the same)\n", step);
				return false;
			}
		}
	}
	announce("hand the image's header to TrustZone to check its signature, and say where the image will be");
	if (kmem_alloc(kernel_map, &page, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		printf("slpi: %u: no memory\n", step);
		return false;
	}
	memcpy((void *)page, image.header, image.header_size);
	hakios_cache_flush(page, page + PAGE_SIZE);
	taken = pas("to take the image's header", SCM_PAS_INIT_IMAGE, SCM_VALUE_AND_BUFFER, kvtophys(page), 0);
	kmem_free(kernel_map, page, PAGE_SIZE);         /* (TrustZone has taken its copy by the time the call returns) */
	return taken && pas("to take the image's place", SCM_PAS_MEM_SETUP, SCM_THREE_VALUES, hakios_board()->slpi.memory,
	           (image.span + 4095u) & ~4095u);
}

/*
 * A piece of the image at its place in the DSP's memory: written, or with `check' compared (how many words or bytes
 * differ). Eight bytes at a time, and one at a time where it does not begin or end at a multiple of eight: what is past
 * its end is another piece's, or nobody's, and is not written.
 */
static uint64_t
piece_pass(volatile uint8_t *memory, const struct slpi_image_piece *s, bool check)
{
	uint64_t wrong = 0;

	for (uint32_t i = 0; i < s->memory_size;) {
		volatile uint8_t *at = memory + s->offset + i;
		const uint32_t n = ((s->offset + i) & 7) == 0 && s->memory_size - i >= 8 ? 8 : 1;
		uint64_t word = 0;

		if (i < s->file_size) {
			memcpy(&word, s->data + i, s->file_size - i < n ? s->file_size - i : n);
		}
		if (n == 8 && check) {
			wrong += *(volatile uint64_t *)at != word;
		} else if (n == 8) {
			*(volatile uint64_t *)at = word;
		} else if (check) {
			wrong += *at != (uint8_t)word;
		} else {
			*at = (uint8_t)word;
		}
		i += n;
	}
	return wrong;
}

static bool
start_image(void)
{
	const struct hakios_board *b = hakios_board();
	volatile uint8_t *memory;
	uint64_t wrong = 0;

	announce("put the image into the sensor DSP's reserved memory, and read it back");
	memory = (volatile uint8_t *)ml_io_map_unmappable(b->slpi.memory, b->slpi.memory_size, VM_WIMG_WCOMB);
	if (memory == NULL) {
		printf("slpi: %u: cannot map the DSP's memory\n", step);
		return false;
	}
	snprintf(last_write, sizeof(last_write), "step %u wrote the image at %#x", step, b->slpi.memory);
	for (unsigned s = 0; s < image.count; s++) {
		(void)piece_pass(memory, &image.piece[s], false);
	}
	hakios_barrier();
	for (unsigned s = 0; s < image.count; s++) {
		wrong += piece_pass(memory, &image.piece[s], true);
	}
	hakios_barrier();
	ml_io_unmap((vm_offset_t)memory, b->slpi.memory_size);
	printf("slpi: %u: %u pieces, %#x bytes written; read back, %llu words differ\n", step, image.count, image.span, wrong);
	return wrong == 0;
}

/* Our SMP2P item (430), made if there is none and filled in, and our queue of GLINK's (479), before the DSP starts. */
static bool
start_items(void)
{
	struct smp2p state, back;
	uint32_t version = slpi_ap_state(&state), word, size = 0, queue;

	announce("make our SMP2P item (430) and our queue of GLINK's (479) in the shared memory, unless they are there");
	our_item = our_item_find();
	if (our_item == 0) {
		if (!item_make(SLPI_SMP2P_AP, sizeof(state)) || (our_item = our_item_find()) == 0) {
			return false;
		}
	}
	smem_poke(our_item + SMP2P_AT_VERSION, 0);              /* (not to be believed while it is written) */
	hakios_barrier();
	for (uint32_t at = 0; at < sizeof(state); at += 4) {
		memcpy(&word, (const uint8_t *)&state + at, 4);
		smem_poke(our_item + at, word);
	}
	hakios_barrier();
	smem_poke(our_item + SMP2P_AT_VERSION, version);
	hakios_barrier();
	smp2p_agreed = smp2p_restart_acks = smp2p_restart_acked = false;
	if (!smem_peek(our_item, &back, sizeof(back)) || back.version != version || smp2p_entry(&back, OUR_ENTRY_STOP) < 0) {
		printf("slpi: %u: OUR ITEM DOES NOT READ BACK AS WRITTEN\n", step);
		return false;
	}
	show_words("our item reads back", &back);
	queue = smem_item(SLPI_QUEUE_AP, &size);
	if (queue == 0) {
		if (!item_make(SLPI_QUEUE_AP, SLPI_TX_BYTES)) {
			return false;
		}
		queue = smem_item(SLPI_QUEUE_AP, &size);
	}
	if (queue == 0 || size != SLPI_TX_BYTES) {
		printf("slpi: %u: OUR QUEUE (item %u) IS NOT AS IT SHOULD BE: +%#x, %u bytes and not %u\n", step, SLPI_QUEUE_AP, queue, size,
		    SLPI_TX_BYTES);
		return false;
	}
	printf("slpi: %u: our item is at %#lx, our queue of %u bytes at %#lx\n", step, SMEM_PHYS + our_item, size, SMEM_PHYS + queue);
	glink_reset();
	return true;
}

static bool
start_dsp(void)
{
	struct smp2p words, last;
	uint64_t started, now, ready_at = 0, limit;
	uint32_t state = 0, changes = 0;
	bool have;

	announce("listen for the DSP's doorbells, ask RPMh for its rails, tell the always-on processor that its image is loaded, and "
	    "ask TrustZone to authenticate the image and let the DSP out of reset");
	if (ending) {
		return false;
	}
	bzero(&last, sizeof(last));
	have = dsp_words(&last);
	listen_to_doorbells(true);
	bzero(&doorbell, sizeof(doorbell));
	doorbell.since = now_us();
	rails_asked = true;                     /* (each said before it is done: a panic in the middle undoes it) */
	if (!rails(SLPI_BOOT_LEVEL)) {
		rails_asked = false;
		listen_to_doorbells(false);
		return false;
	}
	if (mailbox_send("{class: image, res: load_state, name: slpi, val: on}")) {
		dsp_started = true;
		if (!pas("to authenticate the image and start the sensor DSP", SCM_PAS_AUTH_AND_RESET, SCM_ONE_VALUE, 0, 0)) {
			dsp_started = false;
			printf("slpi: %u: TRUSTZONE DOES NOT START THE SENSOR DSP\n", step);
			mailbox_send("{class: image, res: load_state, name: slpi, val: off}");
		}
	}
	if (!dsp_started) {
		rails_asked = false;
		rails(0);
		listen_to_doorbells(false);
		return false;
	}
	started = doorbell.since = now_us();
	printf("slpi: %u: TRUSTZONE HAS AUTHENTICATED THE IMAGE AND LET THE SENSOR DSP OUT OF RESET; watching\n", step);
	limit = started + 10000000ull;
	for (now = started; now < limit && !ending && !(state & DSP_FATAL); now = now_us()) {
		doorbells();
		if (dsp_words(&words) && (!have || memcmp(&words, &last, sizeof(words)) != 0)) {
			char when[64];

			snprintf(when, sizeof(when), "+%llu.%03llu ms: the DSP's item %s", (now - started) / 1000, (now - started) % 1000,
			    have ? "changes" : "APPEARS");
			if (changes++ < 40) {
				show_words(when, &words);
			}
			last = words;
			have = true;
			dsp_listen(&words);
			state = dsp_state(&words);
			if ((state & DSP_READY) && ready_at == 0) {
				ready_at = now;
				limit = now + SLPI_WATCH_US;
				printf("slpi: %u: THE SENSOR DSP SAYS IT IS UP: \"slave-kernel\" says %#x, %llu.%03llu ms after TrustZone started "
				    "it\n", step, state, (now - started) / 1000, (now - started) % 1000);
			}
			if ((state & DSP_HANDOVER) && rails_asked) {
				printf("slpi: %u: the DSP says it has asked for its own power (bit 2): ours is given back\n", step);
				rails_asked = false;
				rails(0);
			}
		}
		sleep_us(200);
	}
	printf("slpi: %u: the watch is over after %llu ms; its doorbells heard: GLINK %u, SMP2P %u\n", step, (now_us() - started) / 1000,
	    doorbell.glink, doorbell.smp2p);
	if (ready_at == 0 || (state & DSP_FATAL)) {
		printf("slpi: %u: %s\n", step, state & DSP_FATAL ? "THE SENSOR DSP SAYS IT HAS GIVEN UP" : have ?
		    "THE SENSOR DSP RUNS BUT HAS NOT SAID \"UP\"" : "NOT A WORD FROM THE SENSOR DSP");
		show_crash_reason();
		return false;
	}
	return !ending;
}

static bool
step_start(void)
{
	bool open;

	lck_mtx_lock(&hakios_aop_mailbox_lock);
	open = mailbox_open();
	lck_mtx_unlock(&hakios_aop_mailbox_lock);
	return open && start_header() && start_image() && start_items() && start_dsp();
}

/* ---- step 5: GLINK, and QRTR's services ---- */

static unsigned
services_told(uint32_t service)
{
	unsigned n = 0;

	for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {
		n += qrtr_servers[i].there && (service == 0 || qrtr_servers[i].service == service);
	}
	return n;
}

static bool
step_link(void)
{
	thread_t thread;
	uint64_t began;

	if (!glink_find()) {
		printf("slpi: %u: GLINK's items are not all there, or not of a shape this knows (descriptor %#x, ours %#x of %u bytes, the "
		    "DSP's %#x of %u)\n", step, glink.descriptor, glink.ours, glink.ours_size, glink.theirs, glink.theirs_size);
		return false;
	}
	announce("take up GLINK with the sensor DSP: our version, then whatever its messages call for; a thread of ours listens from "
	    "here on, every millisecond");
	snprintf(last_write, sizeof(last_write), "step %u took up GLINK", step);
	lck_mtx_lock(&glink_lock);
	glink.features = GLINK_INTENT_REUSE;
	glink.trace = 40;
	glink.up = true;
	began = now_us();
	glink_say(GLINK_VERSION, GLINK_VERSION_1, glink.features, NULL, 0);
	lck_mtx_unlock(&glink_lock);
	link_wanted = link_runs = true;
	if (kernel_thread_start(link_thread, NULL, &thread) != KERN_SUCCESS) {
		link_wanted = link_runs = false;
		printf("slpi: %u: no thread\n", step);
		return false;
	}
	thread_set_thread_name(thread, "slpi: the link");
	thread_deallocate(thread);
	/* the channel, the hello and the services: a second and up to five, until the sensor hub (400) is among them */
	for (unsigned ms = 0; ms < 5000 && !ending && !glink.broken && !glink.given_up && (ms < 1000 || services_told(400) == 0); ms++) {
		sleep_ms(1);
	}
	printf("slpi: %u: %llu ms after our version: versions %s (features %#x); \"IPCRTR\" is %s, FastRPC's channel %s; the DSP also opened "
	    "\"%s\" \"%s\"\n", step, (now_us() - began) / 1000, glink.agreed ? "agreed" : "NOT AGREED", glink.features,
	    glink.channel[CHANNEL_QRTR].open ? "OPEN" : "NOT OPEN", glink.channel[CHANNEL_FASTRPC].open ? "open" : "NOT OPEN", glink.others[0],
	    glink.others[1]);
	printf("slpi: %u: %s; the DSP is node %u and has told of %u services, the sensor hub (400) %s; QRTR received %u and sent %u "
	    "datagrams\n", step, qrtr_hellos ? "HELLO BOTH WAYS" : "NO HELLO FROM THE DSP", qrtr_peer, services_told(0),
	    services_told(400) ? "AMONG THEM" : "NOT among them", qrtr_in, qrtr_out);
	return glink.channel[CHANNEL_QRTR].open && qrtr_hellos != 0 && services_told(400) != 0 && !glink.broken;
}

/* ---- step 6: the sensors' process served, and the sensors looked for ---- */

static bool
step_serve(void)
{
	uint64_t size = 0;
	const uint8_t *records = hakios_image_plain_file(mdevlookup(1) == (dev_t)-1 ? 0 : 1, "fw", "slpi.registry", &size);

	return records != NULL && rpc_start(records, size);
}

#define MOTION_MAIN             (1u << HAKIOS_MOTION_ACCEL | 1u << HAKIOS_MOTION_GYRO | 1u << HAKIOS_MOTION_LIGHT)

/* The hub's client opened, and ticked every 100 ms for as long as `more' says so. False: the DSP or the calls have ended. */
static bool
hub_client(enum hakios_ssc_slpi_use use, bool (*more)(const struct hakios_motion *m, unsigned tenths))
{
	static struct hakios_motion m;
	uint32_t hz = 0;
	int error;

	PE_parse_boot_argn("slpi_als_hz", &hz, sizeof(hz));
	error = hakios_ssc_slpi_open(&qrtr_ops, hz <= 100 ? hz : 0, use);
	if (error != 0) {
		printf("slpi: %u: the sensor hub's client does not open (%d)\n", step, error);
		return false;
	}
	for (unsigned tenths = 0, said = 0;; tenths++) {
		error = hakios_ssc_slpi_tick();
		if (error != 0 && said++ < 8) {
			printf("slpi: %u: the sensor hub's client: error %d, asked again\n", step, error);
		}
		if (glink.given_up || glink.broken || !rpc.listens) {
			tell("slpi: %u: THE SENSOR DSP IS NO LONGER THERE TO ASK\n", step);
			return false;
		}
		hakios_ssc_slpi_read(&m);
		if (ending || !more(&m, tenths)) {
			return true;
		}
		sleep_ms(100);
	}
}

static bool all_found;

static bool
more_looking(const struct hakios_motion *m, unsigned tenths)
{
	if (tenths % 50 == 49) {
		printf("slpi: %u: %u s on: %u of the DSP's calls answered, %u with an error, %u of them not served here; sensors found: %#x\n",
		    step, tenths / 10 + 1, rpc.session.calls, rpc.session.failed, rpc.session.unserved, m->found);
	}
	all_found = (m->found & MOTION_MAIN) == MOTION_MAIN;
	/* (five seconds in any case, for the others to be told as well: they come one by one as the registry is read) */
	return tenths < 600 && (!all_found || tenths < 50);
}

static bool
step_look(void)
{
	static const char *const names[HAKIOS_MOTION_SENSORS] = { "accelerometer", "gyroscope", "magnetometer", "light", "proximity",
		                                                  "step counter", "pick-up" };
	static struct hakios_motion m;
	bool there;

	announce("ask the sensor hub which of the sensors it has");
	all_found = false;
	there = hub_client(HAKIOS_SSC_LOOK, more_looking);
	hakios_ssc_slpi_read(&m);
	for (unsigned s = 0; s < HAKIOS_MOTION_SENSORS; s++) {
		printf("slpi: %u: %s: %s\n", step, names[s], m.found >> s & 1 ? "THERE" : "not there");
	}
	return there && all_found;
}

/* ---- step 7: the three sensors' readings, in the log ---- */

static uint32_t sample_tenths;          /* since the first sample */
static uint32_t sample_seconds = 30;
static struct hakios_motion sampled;

static bool
more_samples(const struct hakios_motion *m, unsigned tenths)
{
	sampled = *m;
	if (m->sample[HAKIOS_MOTION_ACCEL].count == 0 && m->sample[HAKIOS_MOTION_LIGHT].count == 0) {
		if (tenths % 50 == 49) {
			hakios_ssc_slpi_say("no sample yet");
		}
		return tenths < 600;
	}
	if (sample_tenths++ % 10 == 0) {
		hakios_ssc_slpi_say("sampled");
	}
	return sample_tenths <= sample_seconds * 10;
}

static bool
step_samples(void)
{
	PE_parse_boot_argn("slpi_seconds", &sample_seconds, sizeof(sample_seconds));
	sample_seconds = MIN(sample_seconds, 3600u);
	announce("switch the accelerometer, the gyroscope and the light sensor on, for this log alone");
	if (!hub_client(HAKIOS_SSC_TRY, more_samples)) {
		return false;
	}
	hakios_ssc_slpi_say("at the end");
	return sampled.sample[HAKIOS_MOTION_ACCEL].count >= 10 && sampled.sample[HAKIOS_MOTION_GYRO].count >= 10 &&
	       sampled.sample[HAKIOS_MOTION_LIGHT].count >= 1;
}

/* ---- step 8: the system has them ---- */

static bool
more_given(const struct hakios_motion *m, unsigned tenths)
{
	static uint32_t told;

	/* Five seconds for initial lookups at full cadence. Only the sensors
	 * requested by the system are looked up, sometimes none at all. */
	if (tenths == 50 && !ending) {
		glink_idle_start(&slpi_idle);
	}
	if (m->found & ~told) {
		told |= m->found;
		hakios_ssc_slpi_say("found");
	}
	if (tenths % 600 == 100) {
		hakios_ssc_slpi_say("given to the system");
	}
	return true;
}

static bool
step_give(void)
{
	announce("give the system the sensors, until the run ends");
	return hub_client(HAKIOS_SSC_GIVE, more_given);
}

/* ---- the steps, and their end ---- */

static const struct {
	uint32_t number, only;                  /* only: with that slpi_step alone; 0: with every one from its number on */
	bool (*run)(void);
	const char *what;
} steps[] = {
	{ 4, 0, step_start, "the sensor DSP is up" },
	{ 5, 0, step_link, "linked, and its services told" },
	{ 6, 0, step_serve, "its sensors' process attached to and served" },
	{ 6, 6, step_look, "the accelerometer, the gyroscope and the light sensor are there" },
	{ 7, 7, step_samples, "the three sampled" },
	{ 8, 8, step_give, "the system had them until the run's end" },
};

static void
steps_thread(__unused void *parameter, __unused wait_result_t result)
{
	uint32_t done = 3;
	bool ok = true, off = true;

	for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]) && ok; i++) {
		if (steps[i].number > last_step || (steps[i].only != 0 && steps[i].only != last_step)) {
			continue;
		}
		step = steps[i].number;
		ok = !ending && steps[i].run();
		tell("slpi: step %u %s (%s)%s%s\n", step, ok ? "ok" : "failed", steps[i].what, ok ? "" : "; the last thing written: ", ok ? "" :
		    last_write);
		done = ok ? step : done;
	}
	if (dsp_started) {
		off = dsp_shutdown(ending ? "the run is about to end" : "the steps are over");
		/* (said again at the end: a long run's log keeps its beginning and its end, and the middle may be gone) */
		tell("slpi: over after step %u; the sensor DSP %s, and TrustZone %s\n", done, stopped_by_its_word ? "stopped when asked" :
		    "DID NOT SAY IT HAD STOPPED", off ? "has shut it down" : "DID NOT SHUT IT DOWN");
	} else {
		tell("slpi: over after step %u; the sensor DSP is off\n", done);
	}
	steps_run = false;
	thread_terminate(current_thread());
}

/* When the run ends in order: the steps end where they are, and their thread stops the DSP. */
void
hakios_slpi_stop(void)
{
	if (!steps_run) {
		return;
	}
	ending = true;
	glink_idle_stop();
	/* (the longest a step goes on for: a message waiting for an intent, 5 s; the DSP's own word for its stop, 5 s) */
	for (unsigned ms = 0; ms < 20000 && steps_run; ms++) {
		sleep_ms(1);
	}
	if (steps_run) {
		tell("slpi: THE STEPS' THREAD DOES NOT END (step %u; %s): the DSP is shut down on the way back\n", step, last_write);
	}
}

/* On a panic's way back to the loader, or any other that did not come by hakios_slpi_stop(): one processor, no lock, no sleep. */
void
hakios_slpi_quiesce(void)
{
	if (!dsp_started) {
		return;
	}
	leaving = true;
	dsp_shutdown("the kernel is on its way back to the loader");
}

void
hakios_slpi_init(void)
{
	uint32_t enable = 0, sensors = 0, wanted = 0;
	const struct hakios_board *b;
	thread_t thread;
	bool ok;

	if (!PE_parse_boot_argn("slpi", &enable, sizeof(enable)) || enable != 1 ||
	    !PE_parse_boot_argn("sensors", &sensors, sizeof(sensors)) || sensors != 1 ||
	    !PE_parse_boot_argn("slpi_step", &wanted, sizeof(wanted)) || wanted < 1 || wanted > SLPI_LAST_STEP) {
		return;
	}
	b = hakios_board();
	ok = slpi_survey(b);
	hakios_say("slpi: step 1 %s (read only, DSP not started)\n", ok ? "ok" : "failed");
	if (ok && wanted >= 2) {
		ok = slpi_firmware(b, &image);
		hakios_say("slpi: step 2 %s (layout only, DSP not started)\n", ok ? "ok" : "failed");
	}
	if (ok && (wanted == 3 || wanted >= 6)) {
		ok = slpi_registry_check();
		hakios_say("slpi: step 3 %s (catalogue only, DSP not started)\n", ok ? "ok" : "failed");
	}
	if (!ok || wanted < 4) {
		return;
	}
	last_step = wanted;
	quiet = wanted == SLPI_LAST_STEP;       /* (every day's: its lines are in the kernel's own log) */
	PE_parse_boot_argn("slpi_pause", &pause_ms, sizeof(pause_ms));
	aoss.phys = b->ipc.aoss;
	ipcc.phys = b->ipc.ipcc;
	smem_lock.phys = b->ipc.smem_lock;
	rsc.phys = b->rpmh.rsc;
	apps_smmu.phys = b->smmu.apps;
	if (wanted >= 6 && apps_smmu.phys == 0) {
		hakios_say("slpi: the SoC file does not say where the SMMU is (smmu { apps }): not started\n");
		return;
	}
	steps_run = true;
	if (kernel_thread_start(steps_thread, NULL, &thread) != KERN_SUCCESS) {
		steps_run = false;
		hakios_say("slpi: no thread: the sensor DSP is not started\n");
		return;
	}
	thread_set_thread_name(thread, "slpi: the steps");
	thread_deallocate(thread);
}