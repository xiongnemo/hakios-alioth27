/*
 * The SM8250's video unit switched on, its firmware started, spoken to and stopped (drivers/board/venus.c with venus_hfi.h),
 * unchanged and as a boot runs it: hakios_venus_init() with venus_step=1 to the last, on a model of everything it touches.
 * The model is written from Linux's drivers and the phone's own kernel, not from the driver, and it does not forgive what
 * the hardware would not:
 *
 *   clocks     a register of the clock controller without its bus clock, one of the unit without its domain, its clock, its
 *              root and a reset since the domain came on -- on the phone each is the end of the run -- fails the test; so does a
 *              PLL changed or stopped under a clock that runs from it, a domain collapsed under a clock or under a bus that has
 *              not come to rest; a root changes its source only while it is forced on and both sources run
 *   TrustZone  header, place, image, start, in that order, the image compared with the files; from the start on the image's
 *              memory is its own; the stop with the unit's clocks on; the protected addresses before the firmware begins
 *   SMMU       the firmware reaches our memory through the tables as they stand when it does, and through nothing else; its
 *              stream is not taken from it while its clock runs
 *   memory     what our processors write reaches nobody else, and nobody else's writes reach them, but through a flush, an
 *              invalidate or an uncached mapping
 *   firmware   waits for its word, looks at what it was given, and answers over the rings
 *   after      what is given back while the unit could still reach it fails the test
 *
 *   venus_driver_test SCENARIO       one scenario a process: the driver keeps its state in statics
 */
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include "fakekernel.h"

extern char log_text[];

#pragma GCC diagnostic ignored "-Wformat"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define __offsetof offsetof
#define KERNEL 1
#define HAKIOS_MMIO_TEST 1
#define PAGE_SHIFT 14
typedef unsigned int ppnum_t;

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)
#define WAIT_FOR(cond, ms) do { for (int waited = 0; !(cond) && waited < (ms); waited += 5) usleep(5000); } while (0)

/* On a panic's way back the other processors stand still: here the driver's thread does, where it next looks. */
static volatile bool in_quiesce;
static pthread_t quiescer;
static unsigned quiesce_locks;

static void
stand_still(void)
{
	while (in_quiesce && !pthread_equal(pthread_self(), quiescer)) {
		pause();
	}
}

static void
test_lock(lck_mtx_t *lock)
{
	stand_still();
	quiesce_locks += in_quiesce;
	pthread_mutex_lock(&lock->mutex);
}
#undef lck_mtx_lock
#define lck_mtx_lock(lock) test_lock(lock)

#include "board/board.c"
#include "board/soc.c"
#include "board/scm.h"
static int test_scm(uint64_t function, uint64_t arguments, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t *answer);
static int test_contig(void *map, vm_offset_t *address, vm_size_t size, vm_offset_t mask, int max, int pnum, int flags, int tag);
#define hakios_scm_call4 test_scm
static bool no_contig;
static int
test_one_piece(void *map, vm_offset_t *address, vm_size_t size, vm_offset_t mask, int max, int pnum, int flags, int tag)
{
	return no_contig ? KERN_FAILURE : test_contig(map, address, size, mask, max, pnum, flags, tag);
}
#define kmem_alloc_contig test_one_piece
#include "board/cache.h"
static void test_barrier(void), test_flush(uintptr_t start, uintptr_t end), test_invalidate(uintptr_t start, uintptr_t end), test_clean(uintptr_t start, uintptr_t end);
#define hakios_barrier test_barrier
#define hakios_cache_flush test_flush
#define hakios_cache_invalidate test_invalidate
#define hakios_cache_clean test_clean
#include "board/venus.c"
#undef hakios_scm_call4
#undef kmem_alloc_contig
#undef hakios_barrier
#undef hakios_cache_flush
#undef hakios_cache_invalidate
#undef hakios_cache_clean

/* ---- what this scenario's hardware is like ---------------------------------------------------------------- */

static struct {
	bool in_use, divider, ahb_shown, xo_stuck, pll_stuck, domain_stuck, tbu_stuck, clock_stuck, root_stuck, no_version, controller_dead;      /* the unit */
	bool never_rests, nom_deaf, bus_deaf, no_bus;
	bool no_call, refuses_header, refuses_place, refuses_image, refuses_protect, keeps_it;                          /* TrustZone */
	bool image_rots, lost_part, wrong_kind, overlaps, outside;                                                      /* the image */
	bool never_begins, bad_region, begins_wrong, silent, late, deaf, error, lies, crashes, strange, no_codecs, other_answer;        /* the firmware */
	bool holds_back, header_apart, no_session, no_picture, flat, encodes_wrong, too_many_bytes, unknown_property, mild_property, no_end;    /* the encoder */
	bool wanders, stream_taken, no_context, smmu_drops, smmu_hangs, no_memory;                                                  /* the SMMU, us */
} as;

static pthread_mutex_t model = PTHREAD_MUTEX_INITIALIZER;

/* ---- memory: one piece of the host's, which the phone has at 0x1_0000_0000 -------------------------------- */

/*
 * Twice: as our processors see it through their caches, and as it is, which is what the unit, the SMMU, TrustZone and an
 * uncached mapping of ours have. Nothing gets from the one to the other but by a flush or an invalidate.
 */
#ifndef ARENA
#define ARENA           (96u << 20)
#endif
#define ARENA_PHYS      0x100000000ull
static uint8_t *arena, *beneath;
static size_t arena_used;
static struct { vm_offset_t at; size_t size; bool given, flushed; } blocks[256];
static unsigned block_count;
static unsigned maps, unmaps;
static uint8_t *image_bytes, *db_bytes;         /* the unit's reserved memory, and RPMh's database */
static bool image_mapped;
#define IMAGE_AT        0x86e00000u
#define IMAGE_BYTES     0x00500000u

static bool firmware_can_write(void);
#ifdef VENUS_FOR_PROGRAMS
static bool unit_has(vm_offset_t address, vm_size_t size);
#endif

static int
test_contig(void *map __unused, vm_offset_t *address, vm_size_t size, vm_offset_t mask __unused, int max __unused, int pnum __unused,
    int flags __unused, int tag __unused)
{
	CHECK(!in_quiesce, "no memory is asked for on a panic's way");
	size = round_page(size);
	if (as.no_memory || arena_used + size > ARENA || block_count == 256) {
		return KERN_FAILURE;
	}
	*address = (vm_offset_t)arena + arena_used;
	arena_used += size + PAGE_SIZE;         /* (a page between any two: nobody's) */
	blocks[block_count].at = *address;
	blocks[block_count].size = size;
	blocks[block_count].flushed = false;
	blocks[block_count++].given = true;
	memset(beneath + (*address - (vm_offset_t)arena), 0xee, size);  /* (its zeroes are in the caches) */
	return KERN_SUCCESS;
}

int
kmem_alloc(void *map, vm_offset_t *address, vm_size_t size, int flags, int tag)
{
	return test_contig(map, address, size, 0, 0, 0, flags, tag);
}

void
kmem_free(void *map __unused, vm_offset_t address, vm_size_t size)
{
	CHECK(!in_quiesce, "no memory is given back on a panic's way");
#ifdef VENUS_FOR_PROGRAMS
	CHECK(!firmware_can_write() || !unit_has(address, size), "memory given back while the unit could still write to it");
#else
	CHECK(!firmware_can_write(), "memory given back while the unit could still write to it");
#endif
	for (unsigned i = 0; i < block_count; i++) {
		if (blocks[i].at == address) {
			CHECK(blocks[i].given && blocks[i].size == round_page(size), "given back once, and whole");
			blocks[i].given = false;
			memset((void *)address, 0xdd, size);    /* (whoever still looks sees it) */
			memset(beneath + (address - (vm_offset_t)arena), 0xdd, size);
			return;
		}
	}
	CHECK(false, "no memory of ours at %#lx", address);
}

static unsigned
memory_out(void)
{
	unsigned n = 0;

	for (unsigned i = 0; i < block_count; i++) {
		n += blocks[i].given;
	}
	return n;
}

uint64_t
kvtophys(vm_offset_t va)
{
	return va >= (vm_offset_t)arena && va < (vm_offset_t)arena + ARENA ? ARENA_PHYS + (va - (vm_offset_t)arena) : 0;
}

static void
test_flush(uintptr_t start, uintptr_t end)
{
	CHECK(start >= (uintptr_t)arena && start < end && end <= (uintptr_t)arena + ARENA, "a flush of memory of ours");
	memcpy(beneath + (start - (uintptr_t)arena), (void *)start, end - start);
	for (unsigned i = 0; i < block_count; i++) {
		blocks[i].flushed = blocks[i].flushed || (start <= blocks[i].at && end >= blocks[i].at + blocks[i].size);
	}
}

static void
test_clean(uintptr_t start, uintptr_t end)
{
	test_flush(start, end);
}

static void
test_invalidate(uintptr_t start, uintptr_t end)
{
	CHECK(start >= (uintptr_t)arena && start < end && end <= (uintptr_t)arena + ARENA, "an invalidate of memory of ours");
	memcpy((void *)start, beneath + (start - (uintptr_t)arena), end - start);
}

/* a place of the phone's memory, if it is ours and has not been given back */
static uint8_t *
phys(uint64_t at)
{
	for (unsigned i = 0; i < block_count; i++) {
		const uint64_t from = ARENA_PHYS + (blocks[i].at - (vm_offset_t)arena);

		if (blocks[i].given && at >= from && at < from + blocks[i].size) {
			return beneath + (at - ARENA_PHYS);
		}
	}
	return NULL;
}

vm_offset_t
ml_io_map(vm_offset_t at, vm_size_t size __unused)
{
	CHECK(!in_quiesce, "nothing is mapped on a panic's way");
	return at;
}

vm_offset_t
ml_io_map_unmappable(vm_offset_t at, vm_size_t size, unsigned int flags)
{
	CHECK(flags == VM_WIMG_WCOMB && !in_quiesce, "how, and when");
	maps++;
	if (at == 0x80860000 && size == 0x20000) {
		return (vm_offset_t)db_bytes;
	}
	if (at == IMAGE_AT && size == IMAGE_BYTES) {
		CHECK(!firmware_can_write(), "the image's memory while it is TrustZone's");
		image_mapped = true;
		return (vm_offset_t)image_bytes;
	}
	CHECK(at >= ARENA_PHYS && phys(at) != NULL && phys(at + size - 1) != NULL, "a mapping of nobody's memory %#lx", at);
	for (unsigned i = 0; i < block_count; i++) {
		CHECK(!blocks[i].given || ARENA_PHYS + (blocks[i].at - (vm_offset_t)arena) != at || blocks[i].flushed,
		    "an uncached mapping with zeroes still in the caches: written over it later");
	}
	return (vm_offset_t)phys(at);
}

void
ml_io_unmap(vm_offset_t at, vm_size_t size __unused)
{
	unmaps++;
	image_mapped = image_mapped && at != (vm_offset_t)image_bytes;
}

/* (between the image's writing and its comparison there is one) */
static void
test_barrier(void)
{
	hakios_barrier();
	if (as.image_rots && image_mapped) {
		image_bytes[0x20ffb] = 1;
	}
}

static uint32_t managed_page;
boolean_t pmap_valid_page(ppnum_t pn) { return managed_page != 0 && pn == managed_page >> 14; }

/* ---- RPMh: two of its command slot sets, and the database -------------------------------------------------- */

#define RSC_AT          0x18220000u
#define TCS(n)          (0xd00 / 4 + 0x2a0 / 4 * (n))
static uint32_t rsc_words[0x4000];
static bool slot_busy[2];
static uint32_t nom[2];                         /* MMCX's and MX's index, as last acknowledged */
static uint32_t bus_vote[2];                    /* MM3's and MM2's words */
static unsigned bus_requests, rpmh_held;

void hakios_rpmh_lock(void) { lck_mtx_lock(&hakios_rsc_lock); rpmh_held++; }
void hakios_rpmh_unlock(void) { rpmh_held--; lck_mtx_unlock(&hakios_rsc_lock); }

static void
rpmh_triggered(unsigned slot)
{
	uint32_t *tcs = rsc_words + TCS(slot);

	for (unsigned c = 0; c < 16; c++) {
		const uint32_t address = tcs[0x34 / 4 + 5 * c], data = tcs[0x38 / 4 + 5 * c];

		if (!(tcs[0x1c / 4] & 1u << c)) {
			continue;
		}
		CHECK(address == 0x30080 || address == 0x30010 || address == 0x50020 || address == 0x50024, "RPMh is asked for %#x", address);
		if (address >> 16 == 3) {
			CHECK(data == (address == 0x30080 ? 4 : 5), "MMCX or MX at index %u: not the camera's level", data);
			nom[address == 0x30010] = as.nom_deaf ? 0 : data;
		} else {
			bus_vote[address == 0x50024] = as.bus_deaf ? bus_vote[address == 0x50024] : data;
			bus_requests++;
		}
		tcs[0x3c / 4 + 5 * c] = 0;
	}
	slot_busy[slot] = true;
	if (!(slot ? as.nom_deaf : as.bus_deaf)) {
		rsc_words[TCS(0) + 1] |= 1u << slot;
	}
}

static uint32_t
rsc_read(uint32_t at)
{
	const uint32_t w = at / 4;

	CHECK(rpmh_held != 0 || in_quiesce || at < 0xd00, "the slots without their lock");
	for (unsigned slot = 0; slot < 2; slot++) {
		if (w == TCS(slot) + 0x18 / 4) {        /* (busy for one look, then done) */
			const bool busy = slot_busy[slot];

			if (!(slot ? as.nom_deaf : as.bus_deaf)) {
				slot_busy[slot] = false;
				for (unsigned c = 0; c < 16; c++) {
					rsc_words[TCS(slot) + 0x3c / 4 + 5 * c] = 0x10100;
				}
			}
			return !busy;
		}
	}
	return rsc_words[w];
}

static void
rsc_write(uint32_t at, uint32_t value)
{
	const uint32_t w = at / 4;

	CHECK(rpmh_held != 0 || in_quiesce, "the slots without their lock");
	if (w == TCS(0) + 2) {
		rsc_words[TCS(0) + 1] &= ~value;
		return;
	}
	for (unsigned slot = 0; slot < 2; slot++) {
		if (w == TCS(slot) + 0x14 / 4 && (value & 1u << 24) && (value & 1u << 16) && !(rsc_words[w] & 1u << 24)) {
			rpmh_triggered(slot);
		}
	}
	rsc_words[w] = value;
}

static void
database(void)
{
	struct cmd_db_header *db = (struct cmd_db_header *)db_bytes;
	struct cmd_db_entry *e = (struct cmd_db_entry *)db->data;
	static const uint16_t lists[2][16] = { { 0, 64, 128, 192, 256, 384 }, { 0, 16, 128, 192, 224, 256, 320, 384, 416 } };
	static const uint8_t mm[2][8] = { { 0x40, 0x42, 0x0f, 0, 32, 0, 1, 0 }, { 0x40, 0x42, 0x0f, 0, 32, 0, 1, 0 } };   /* unit 1000000, width 32, domain 1 */

	db->version = 1;
	memcpy(db->magic, "\xdb\x30\x03\x0c", 4);
	db->slave[0] = (struct cmd_db_slave){ .id = CMD_DB_ARC, .count = 2, .header_offset = 0, .data_offset = 256 };
	db->slave[1] = (struct cmd_db_slave){ .id = CMD_DB_BCM, .count = as.no_bus ? 1 : 2, .header_offset = 64, .data_offset = 512 };
	e[0] = (struct cmd_db_entry){ .id = "mmcx.lvl", .length = 32, .address = 0x30080 };
	e[1] = (struct cmd_db_entry){ .id = "mx.lvl", .length = 32, .address = 0x30010, .offset = 32 };
	e = (struct cmd_db_entry *)(db->data + 64);
	e[0] = (struct cmd_db_entry){ .id = "MM3", .length = 8, .address = 0x50020 };
	e[1] = (struct cmd_db_entry){ .id = "MM2", .length = 8, .address = 0x50024, .offset = 8 };
	memcpy(db->data + 256, lists, sizeof(lists));
	memcpy(db->data + 512, mm, sizeof(mm));
	rsc_words[0] = 0x20000;
	rsc_words[1] = 0x4010100;
	rsc_words[3] = 0x800c8104;
	rsc_words[TCS(0)] = 7;
	rsc_words[TCS(1) + 0x14 / 4] = 1u << 16;
}

/* ---- the clock controllers ---------------------------------------------------------------------------------- */

#define GCC_AT          0x00100000u
#define CC_AT           0x0abf0000u
#define UNIT_AT         0x0aa00000u
static uint32_t gcc_words[0x20000], cc_words[0x400];
static unsigned cc_writes, unit_touches;
static bool was_reset, rested, used_unit, preset;       /* since the unit's domain came on */
static unsigned resets;
static bool tbu_vote_of_another;                /* ... which keeps the domain on */
static uint32_t unit_words[0x40000];            /* the unit's registers */
static bool bell_on;
#define OFF             (1u << 31)

enum { FW_NONE, FW_HEADER, FW_PLACED, FW_WAITS, FW_RUNS };
static int fw_state;
static bool firmware_can_write(void) { return fw_state >= FW_WAITS; }

static bool pll_locked(void) { return !as.pll_stuck && (cc_words[0x42c / 4] & 4) && (cc_words[0x464 / 4] & 1); }
static bool pll_on_bus(void) { return pll_locked() && (cc_words[0x42c / 4] & 1) && (cc_words[0x438 / 4] & 7) == 7; }
static bool cc_branch(uint32_t at) { return (cc_words[at / 4] & 5) == 1; }
static uint32_t root_source(void) { return cc_words[0xb98 / 4] >> 8 & 7; }
static bool domain_has_power(uint32_t at) { return !(cc_words[at / 4] & 1) && !(as.domain_stuck && at == 0xbf8); }
static bool root_runs(void) { return root_source() == 0 || (root_source() == 1 && pll_on_bus()); }
static bool mvs0c_runs(void) { return cc_branch(0xc34) && domain_has_power(0xbf8) && root_runs() && !as.clock_stuck; }

static uint32_t
gcc_read(uint32_t at)
{
	const uint32_t v = gcc_words[at / 4];

	switch (at) {
	case 0xb004:
	case 0xb024:
	case 0xb03c:
		return v & 1 ? v & ~OFF : v | OFF;
	case 0x7d054:
	case 0x7d06c:
		return (!(v & 1) || tbu_vote_of_another) && !as.tbu_stuck ? v | OFF : v & ~OFF;
	}
	CHECK(false, "a look at nobody's register of GCC's, %#x", at);
	return 0;
}

static void
gcc_write(uint32_t at, uint32_t value)
{
	const uint32_t was = gcc_words[at / 4];

	switch (at) {
	case 0xb004:
		CHECK((value & 1) || !(cc_branch(0xc34) || cc_branch(0xd34)), "the bus clock taken from under the unit");
		break;
	case 0xb024:
		CHECK(!(value & 1) || domain_has_power(0xbf8), "the unit's bus clock before its domain");
		CHECK((value & 1) || fw_state < FW_WAITS, "the bus clock taken from a firmware that runs");
		resets += (was & 4) && !(value & 4);
		break;
	case 0xb03c:
		break;
	case 0x7d054:
	case 0x7d06c:
		CHECK(!(value & 1) || fw_state < FW_WAITS, "the SMMU's part taken from a firmware that runs");
		break;
	default:
		CHECK(false, "a write to nobody's register of GCC's: %#x", at);
	}
	gcc_words[at / 4] = value & ~OFF;
}

static void
cc_usable(uint32_t at)
{
	CHECK(gcc_words[0xb004 / 4] & 1, "the clock controller without its bus clock: the phone would stand still (%#x)", at);
	CHECK(nom[0] == 4 && nom[1] == 5, "the clock controller before the supply levels (%#x)", at);
}

static uint32_t
cc_read(uint32_t at)
{
	const uint32_t v = cc_words[at / 4];

	cc_usable(at);
	if (as.controller_dead) {
		return ~0u;
	}
	switch (at) {
	case 0x42c:
		return pll_locked() ? v | OFF : v & ~OFF;
	case 0x45c:
		return v;                               /* the PLL's status */
	case 0xb94:
		return v & 2 || cc_branch(0xc34) || cc_branch(0xd34) ? v & ~OFF : v | OFF;
	case 0xbf8:
	case 0xd18:
		return domain_has_power(at) ? v | OFF : v & ~OFF;
	case 0xc34:
		return mvs0c_runs() ? v & ~OFF : v | OFF;
	case 0xe58:                                     /* (the phone: 0 whatever is written, unless as.ahb_shown) */
		return !as.ahb_shown ? 0 : v & 1 ? v & ~OFF : v | OFF;
	case 0xeec:
		return v & 1 && !as.xo_stuck ? v & ~OFF : v | OFF;
	case 0xd34:
		return v & 1 ? v & ~OFF : v | OFF;
	}
	return v;
}

static void
cc_write(uint32_t at, uint32_t value)
{
	const uint32_t was = cc_words[at / 4];
	const bool from_pll = root_source() == 1 && ((cc_words[0xb94 / 4] & 2) || cc_branch(0xc34) || cc_branch(0xd34));

	cc_usable(at);
	cc_writes++;
	if (at >= 0x42c && at <= 0x46c) {
		if (at != 0x42c && at != 0x438 && at != 0x464) {
			CHECK(!pll_locked(), "the PLL's %#x changed while it runs", at);
		}
		if (at == 0x42c && (value & 1) && !(was & 1)) {
			CHECK(pll_locked(), "the PLL's output before it has locked");
			cc_words[0x45c / 4] |= 1u << 27;        /* (calibrated) */
		}
		cc_words[at / 4] = at == 0x42c ? value & ~(OFF | 3u << 29) : value;
		CHECK(!from_pll || pll_on_bus(), "the PLL stopped under the clocks that run from it (%#x)", at);
		return;
	}
	switch (at) {
	case 0xb94: {
		const uint32_t next = cc_words[0xb98 / 4] >> 8 & 7;

		value &= ~OFF;
		if (value & 1) {
			/* (clk-rcg2.c, "rcg didn't update its configuration": with the root off or a source that does not run) */
			if ((value & 2) && (next == 0 || (next == 1 && pll_on_bus())) && !as.root_stuck) {
				value &= ~1u;
			}
		}
		break;
	}
	case 0xb98:
		CHECK(((value >> 8 & 7) == 1 && (value & 0x1f) == 1) || value == 0, "the root at %#x", value);
		break;
	case 0xbf8:
	case 0xd18:
		CHECK(!(value & 2), "the domain given to the hardware");
		if ((was & 1) && !(value & 1)) {
			CHECK((value >> 12 & 0xfff) == 0x282, "the domain's waits: %#x", value);
			if (at == 0xbf8) {
				was_reset = rested = used_unit = preset = false;
			}
		}
		if (!(was & 1) && (value & 1)) {
			CHECK(!cc_branch(at == 0xbf8 ? 0xc34 : 0xd34), "the domain %#x collapsed under its clock", at);
			CHECK(at != 0xbf8 || !used_unit || rested, "the unit's domain collapsed before its bus has come to rest");
			CHECK(fw_state < FW_WAITS, "the domain taken from a firmware that runs");
			if (at == 0xbf8) {
				const uint32_t aon = unit_words[0xe0000 / 4];

				memset(unit_words, 0, sizeof(unit_words));      /* (and with it what its registers held) ... */
				unit_words[0xe0000 / 4] = aon;                  /* ... but for the wrapper that is always on */
				bell_on = false;
			}
		}
		break;
	case 0xc34:
	case 0xd34:
		CHECK((value & 1) || fw_state < FW_WAITS, "a clock taken from a firmware that runs");
		CHECK(!(value & 1) || domain_has_power(at == 0xc34 ? 0xbf8 : 0xd18), "a clock before its domain");
		CHECK(!(value & 1) || root_source() == 1, "a clock before its root");
		if (at == 0xc34 && (was & 4) && !(value & 4)) {
			CHECK(!(was & 1), "the unit's reset under its clock");
			was_reset = true;
		}
		break;
	case 0xe58:
		if (!as.ahb_shown) {
			return;
		}
		break;
	case 0xeec:
		break;
	default:
		CHECK(false, "a write to nobody's register of the clock controller: %#x", at);
	}
	cc_words[at / 4] = value & ~OFF;
}

/* ---- the SMMU ------------------------------------------------------------------------------------------------- */

#define SMMU_AT         0x15000000u
static uint32_t smmu_words[0x40000], smmu_first[0x40000];
static unsigned smmu_writes, smmu_forgets;
static bool smmu_locked_when_written = true;

static uint32_t
smmu_read(uint32_t at)
{
	if (as.smmu_hangs && at >= 0x80000 && at % 0x1000 == SMMU_CB_TLBSTATUS && !mvs0c_runs()) {
		return 1;
	}
	return smmu_words[at / 4];
}

static void
smmu_write(uint32_t at, uint32_t value)
{
	if (at >= 0x80000 && at % 0x1000 == SMMU_CB_FSR) {
		value = smmu_words[at / 4] & ~value;            /* (what it refused, cleared by writing it back) */
	}
	if (at >= 0x80000 && at % 0x1000 == SMMU_CB_TLBIASID) {
		smmu_forgets++;
	}
	if (at >= 0x800 && at < 0xc00 && smmu_words[at / 4] == (OFF | 0x400u << 16 | 0x2100)) {
		CHECK(!mvs0c_runs(), "the unit's stream taken from it while its clock runs");
	}
	if (!in_quiesce && pthread_mutex_trylock(&hakios_smmu_lock.mutex) == 0) {
		pthread_mutex_unlock(&hakios_smmu_lock.mutex);
		smmu_locked_when_written = smmu_locked_when_written && at >= 0x80000 && at % 0x1000 >= SMMU_CB_TLBIASID;
	}
	smmu_writes++;
	if (as.smmu_drops && at >= 0x800 && at < 0xc00) {
		return;
	}
	smmu_words[at / 4] = value;
}

/* The unit's stream through the tables, a page at a time; NULL, and the fault noted, where nothing is shown to it. */
static uint8_t *
unit_sees(uint32_t address)
{
	uint32_t context = ~0u;
	uint64_t entry;

	CHECK(!(gcc_words[0x7d054 / 4] & 1) && !(gcc_words[0x7d06c / 4] & 1), "the unit at the SMMU without its parts of it");
	CHECK((bus_vote[0] & 0x3fffffff) != 0 && (bus_vote[1] & 0x3fffffff) != 0 && (gcc_words[0xb024 / 4] & 5) == 1, "the unit at the memory without its buses");
	for (unsigned m = 0; m < 0x57; m++) {
		if (smmu_words[(0x800 + 4 * m) / 4] == (OFF | 0x400u << 16 | 0x2100)) {
			context = smmu_words[(0xc00 + 4 * m) / 4];
		}
	}
	if (context >= 0x4a) {
		CHECK(false, "the unit's stream goes nowhere (%#x)", address);
		return NULL;
	}
	const uint32_t *bank = smmu_words + 0x80000 / 4 + context * 0x400;

	CHECK(smmu_words[(0x1000 + 4 * context) / 4] == SMMU_CBAR_STAGE_1 && smmu_words[(0x1800 + 4 * context) / 4] == 1, "the context's kind");
	CHECK((bank[0] & 1) && bank[0x30 / 4] == SMMU_TCR_39_BITS && bank[0x10 / 4] == SMMU_TCR2 && bank[0x38 / 4] == SMMU_MAIR0, "the context");
	CHECK(bank[0x24 / 4] >> 16 == context, "its tag");
	entry = ((uint64_t)(bank[0x24 / 4] & 0xffff) << 32 | bank[0x20 / 4]) | 3;
	for (int shift = 30; shift >= 12; shift -= 9) {
		const uint64_t *table = (const uint64_t *)phys(entry & 0xfffffffff000ull);

		if (!(entry & 1) || table == NULL) {
			smmu_words[0x80000 / 4 + context * 0x400 + SMMU_CB_FSR / 4] = 0x80000402;
			smmu_words[0x80000 / 4 + context * 0x400 + SMMU_CB_FAR / 4] = address;
			return NULL;
		}
		entry = table[address >> shift & 0x1ff];
	}
	if ((entry & 0x443) != 0x443) {                 /* a page, accessed, for requests of either privilege */
		smmu_words[0x80000 / 4 + context * 0x400 + SMMU_CB_FSR / 4] = 0x80000402;
		return NULL;
	}
	return phys((entry & 0xfffffffff000ull) + (address & 0xfff));
}

/* ---- the firmware's files ------------------------------------------------------------------------------------- */

enum { SEGMENTS = 7, TABLE_BYTES = MDT_ELF_HEADER + SEGMENTS * MDT_SEGMENT, HASHES = 48 };
static uint8_t mdt[TABLE_BYTES + HASHES], part2[300], part3[20], part4[0x9003], part6[32];
#define FW_LINK         0x0f500000u

static void
image_files(void)
{
	/* (the phone's own has the same features: parts at odd places, one to be cleared, an empty one, the last near the end) */
	const struct { uint32_t type, paddr, file, memory, flags; uint8_t *bytes; } s[SEGMENTS] = {
		{ 0, 0, TABLE_BYTES, 0, 0x07000000, NULL }, { 0, 0xfa00000, HASHES, 0x1000, 0x02200000, NULL },
		{ MDT_LOAD, FW_LINK, sizeof(part2), sizeof(part2), 0x08000005, part2 },
		{ MDT_LOAD, FW_LINK + (as.overlaps ? 0x120 : 0x308), sizeof(part3), sizeof(part3), 0x08000005, part3 },
		{ MDT_LOAD, FW_LINK + 0x1000, sizeof(part4), 0x20000, 0x08000005, part4 }, { MDT_LOAD, FW_LINK, 0, 0, 0x08000000, NULL },
		{ MDT_LOAD, FW_LINK + (as.outside ? 0x4fffff : 0x4ff000), sizeof(part6), sizeof(part6), 0x08000006, part6 },
	};
	uint8_t n = 1;

	memcpy(mdt, "\177ELF\1\1\1", 7);
	mdt[18] = as.wrong_kind ? 164 : 94;
	mdt[28] = MDT_ELF_HEADER;
	mdt[42] = MDT_SEGMENT;
	mdt[44] = SEGMENTS;
	for (unsigned i = 0; i < SEGMENTS; i++) {
		const struct elf_segment e = { s[i].type, i == 1 ? 0x1000 : 0x100000, s[i].paddr, s[i].paddr, s[i].file, s[i].memory, s[i].flags, 4 };

		memcpy(mdt + MDT_ELF_HEADER + i * MDT_SEGMENT, &e, sizeof(e));
		for (uint32_t b = 0; s[i].bytes != NULL && b < s[i].file; b++) {
			s[i].bytes[b] = n = (uint8_t)(n * 73 + 11);
		}
	}
	memset(mdt + TABLE_BYTES, 0x5a, HASHES);
}

dev_t mdevlookup(int disk __unused) { return (dev_t)1; }

const uint8_t *
hakios_image_plain_file(int disk, const char *dir, const char *name, uint64_t *size)
{
	static const struct { const char *name; const uint8_t *bytes; size_t size; } files[] = {
		{ "venus.mdt", mdt, sizeof(mdt) }, { "venus.b02", part2, sizeof(part2) }, { "venus.b03", part3, sizeof(part3) },
		{ "venus.b04", part4, sizeof(part4) }, { "venus.b06", part6, sizeof(part6) },
	};

	CHECK(disk == 1 && !strcmp(dir, "fw"), "from the small image");
	for (unsigned i = 0; i < 5; i++) {
		if (!strcmp(name, files[i].name) && !(as.lost_part && i == 3)) {
			*size = files[i].size;
			return files[i].bytes;
		}
	}
	return NULL;
}

static uint64_t
image_differs(void)
{
	static uint8_t want[IMAGE_BYTES];
	uint64_t n = 0;

	memset(want, 0, sizeof(want));
	memcpy(want, part2, sizeof(part2));
	memcpy(want + 0x308, part3, sizeof(part3));
	memcpy(want + 0x1000, part4, sizeof(part4));
	memcpy(want + 0x4ff000, part6, sizeof(part6));
	for (uint32_t i = 0; i < IMAGE_BYTES; i++) {
		const bool somebodys = i < 300 || (i >= 0x308 && i < 0x31c) || (i >= 0x1000 && i < 0x21000) || (i >= 0x4ff000 && i < 0x4ff020);

		n += somebodys ? image_bytes[i] != want[i] : image_bytes[i] != 0xcc;    /* (what is between them is not written) */
	}
	return n;
}

/* ---- TrustZone ------------------------------------------------------------------------------------------------- */

static char scm_calls[64];                      /* a letter a call, in order */
static bool protected_told;

static bool
unit_reachable(void)
{
	return mvs0c_runs() && was_reset && !(cc_words[0xc34 / 4] & 4) && (gcc_words[0xb004 / 4] & 1);
}

static int
test_scm(uint64_t function, uint64_t arguments, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t *answer)
{
	const uint64_t call = function & 0xffff;
	char letter = '?';

	stand_still();
	pthread_mutex_lock(&model);
	CHECK((function & ~0xffffull) == (SCM_64 | SCM_SIP), "the call's number: %#llx", (unsigned long long)function);
	*answer = 0;
	switch (call) {
	case 0x601:
		letter = '?';
		CHECK(arguments == 1 && a == 0x02000c08, "which call: %#llx", (unsigned long long)a);
		*answer = !as.no_call;
		break;
	case 0x201:
		letter = 'h';
		CHECK(arguments == (2 | 2 << 6) && a == 9 && b != 0 && (b & 0xfff) == 0 && phys(b) != NULL && !memcmp(phys(b), mdt, sizeof(mdt)), "the header");
		CHECK(fw_state == FW_NONE, "a header for a firmware that is there");
		if (as.refuses_header) {
			*answer = 0xfffffff8;
		} else {
			fw_state = FW_HEADER;
			memset(phys(b), 0xbb, sizeof(mdt));     /* (TrustZone may write there) */
		}
		break;
	case 0x202:
		letter = 'p';
		CHECK(arguments == 3 && a == 9 && b == IMAGE_AT && c == IMAGE_BYTES && fw_state == FW_HEADER, "the place: %#llx %#llx", (unsigned long long)b,
		    (unsigned long long)c);
		*answer = as.refuses_place ? 1 : 0;
		fw_state = as.refuses_place ? fw_state : FW_PLACED;
		break;
	case 0x205:
		letter = 's';
		CHECK(arguments == 1 && a == 9 && fw_state == FW_PLACED, "the start, after the place");
		CHECK(!image_mapped, "the image's memory still mapped when it becomes TrustZone's");
		CHECK(unit_reachable() && preset, "the start without the unit's clock or its preset: TrustZone would hang");
		CHECK(image_differs() == 0, "%llu bytes of the image are not the files'", (unsigned long long)image_differs());
		*answer = as.refuses_image ? 0xfffffff7 : 0;
		fw_state = as.refuses_image ? FW_NONE : FW_WAITS;
		break;
	case 0x206:
		letter = 'x';
		CHECK(arguments == 1 && a == 9 && fw_state >= FW_WAITS, "the stop of a firmware that runs");
		CHECK(unit_reachable(), "the stop without the unit's clock: TrustZone would hang");
		*answer = as.keeps_it ? 1 : 0;
		fw_state = as.keeps_it ? fw_state : FW_NONE;
		break;
	case 0xc08:
		letter = 'v';
		CHECK(arguments == 4 && a == 0 && b == 0x25800000 && c == 0x01000000 && d == 0x24800000 && fw_state == FW_WAITS, "the protected addresses");
		*answer = as.refuses_protect ? 1 : 0;
		protected_told = !as.refuses_protect;
		break;
	default:
		CHECK(false, "a call nobody knows: %#llx", (unsigned long long)function);
	}
	scm_calls[strlen(scm_calls)] = letter;
	pthread_mutex_unlock(&model);
	return 0;
}

/* ---- the firmware ------------------------------------------------------------------------------------------------ */

static uint32_t region_at;
static unsigned bells, answered;
static bool a_message;

static uint32_t
fw_word(uint32_t address)
{
	const uint8_t *at = unit_sees(address);
	uint32_t v = 0;

	if (at != NULL) {
		memcpy(&v, at, 4);
	}
	return v;
}

static void
fw_store(uint32_t address, uint32_t value)
{
	uint8_t *at = unit_sees(address);

	if (at != NULL) {
		memcpy(at, &value, 4);
	}
}

/* where ring q's header and words are, by the table it was given (the sizes are the table's own, as the firmware takes them) */
static uint32_t header(unsigned q, unsigned word) { return region_at + fw_word(region_at + 8) + q * fw_word(region_at + 12) + 4 * word; }

static void
fw_says(unsigned q, const uint32_t *packet, uint32_t words)
{
	const uint32_t at = fw_word(header(q, 1)), size = fw_word(header(q, 3));
	uint32_t write = fw_word(header(q, 13));

	CHECK((fw_word(header(q, 2)) & 0xff) == q && size != 0, "ring %u", q);
	for (uint32_t i = 0; i < words; i++) {
		fw_store(at + 4 * write, packet[i]);
		write = (write + 1) % size;
	}
	fw_store(header(q, 13), write);
	a_message = a_message || q == 1;
}

static const uint32_t its_properties[] = {
	0x1009, 0x7012, 0x3002, 0x1010, 16, 0x100e, 0x2002, 1, 0x1007, 4, 1, 128, 8192, 1, 2, 128, 8192, 1, 3, 64, 138240, 1, 4, 64, 7833600, 1, 0x1016, 1,
};

/* ---- its encoder: a session goes through these, and no command is taken out of turn ---- */

enum { S_NONE, S_OPEN, S_LOADED, S_STARTED, S_STOPPED, S_UNLOADED, S_ENDED };
static struct {
	int state;
	uint32_t id, properties, buffers, freed, room[4][3], rooms, pictures;
	bool held, ended;
} session;
static uint8_t stream[3000];                    /* what it "encodes": parameters, then a picture */
#define STREAM_HEADER   32u

/* what Linux's iris sets on this SoC for 640 x 480 (iris_hfi_gen1_command.c, inst_fw_cap_sm8250_enc), written out again here */
static const struct { uint32_t id, words, value[16]; } wanted_properties[] = {
	{ 0x1002, 6, { 1, 2, 640, 480, 640, 240 } }, { 0x1001, 3, { 1, 640, 480 } }, { 0x1001, 3, { 2, 640, 480 } }, { 0x1003, 2, { 1, 2 } },
	{ 0x201001, 3, { 1, 32, 32 } }, { 0x201001, 3, { 2, 32, 32 } }, { 0x2001, 2, { 2, 30 << 16 } }, { 0x1005, 2, { 4, 0x800 } }, { 0x1015, 1, { 2 } },
	{ 0x2006008, 1, { 1 } }, { 0x2006001, 2, { 2000000, 0 } }, { 0x2005004, 1, { 0x1000003 } }, { 0x2005002, 2, { 1, 0 } },
	{ 0x2005009, 16, { 0x010101, 255, 7, 0, 0, 0, 0x333333, 255, 7 } },
};
#define WANTED_PROPERTIES (sizeof(wanted_properties) / sizeof(wanted_properties[0]))

static bool
fw_shown(uint32_t address, uint32_t bytes)
{
	for (uint32_t at = 0; at < bytes; at += 4096) {
		if (unit_sees(address + at) == NULL) {
			return false;
		}
	}
	return bytes != 0 && unit_sees(address + bytes - 1) != NULL;
}

/* A room given back with some of the stream in it. */
static void
fw_room_back(uint32_t from, uint32_t bytes, uint32_t flags, uint32_t kind, uint32_t error)
{
	const uint32_t *room = session.room[2 - session.rooms];         /* (the first one given is the first used) */
	const uint32_t m[19] = { 76, 0x221008, session.id, 0, 0, error, flags, 0, 0, 0, 0, room[1], as.too_many_bytes ? room[1] + 1 : bytes, 2, room[2], kind, room[0] };

	session.rooms--;
	for (uint32_t i = 0; i < bytes; i++) {
		uint8_t *to = unit_sees(room[0] + i);

		if (to != NULL) {
			*to = stream[from + i];
		}
	}
	fw_says(1, m, 19);
}

static void
fw_encodes(void)
{
	const uint32_t bytes = sizeof(stream) - STREAM_HEADER;

	if (as.encodes_wrong) {
		fw_room_back(0, 0, 0, 0x7f002000, 0x100c);
	} else if (as.header_apart) {
		fw_room_back(0, STREAM_HEADER, 0x80, 0x7f002000, 0);
		fw_room_back(STREAM_HEADER, bytes, 0x30, 8, 0);
	} else {
		fw_room_back(0, sizeof(stream), 0x30, 8, 0);
	}
}

/* The picture as it lies in memory: 640 x 480 of light, then 320 x 240 of both colours. Its checksum is the one of the picture
 * tools/venus-stream.py compares a decoder's with (workbench/tools_test.py has the same number). */
#define PICTURE_CRC     0xf7203747u
static uint32_t
picture_wrong(uint32_t address)
{
	uint32_t wrong = 0, crc = 0;

	for (uint32_t i = 0; i < 640 * 720; i++) {
		static const uint8_t *page;
		const uint32_t y = i / 640, x = i % 640, bar = x / 80, line = y < 480 ? y : (y - 480) * 2;
		uint8_t want = line < 16 ? 235 : line >= 464 ? 16 : line < 240 ? 40 + 24 * bar : 232 - 24 * bar;

		if (y >= 480) {
			want = x & 1 ? (bar & 2 ? 158 : 98) : (bar & 1 ? 168 : 88);
		}
		if ((i & 4095) == 0) {
			page = unit_sees(address + i);
			crc = page == NULL ? 0 : crc32(crc, page, 640 * 720 - i < 4096 ? 640 * 720 - i : 4096);
		}
		wrong += page == NULL || page[i & 4095] != want;
	}
	CHECK(wrong != 0 || crc == PICTURE_CRC, "the picture's checksum is %08x", crc);
	return wrong;
}

static void
session_told(const uint32_t *p, uint32_t words)
{
	uint32_t m[16] = { 16, 0, p[2], 0 };

	CHECK(p[1] == 0x10007 || (p[2] == session.id && session.id != 0), "a command for session %#x", p[2]);
	switch (p[1]) {
	case 0x10007:
		CHECK(words == 5 && session.state == S_NONE && p[2] != 0 && p[3] == 1 && p[4] == 2, "a session that encodes H.264");
		session.id = p[2];
		session.state = S_OPEN;
		m[0] = 20;
		m[1] = 0x20006;
		m[3] = as.no_session ? 5 : 0;
		fw_says(1, m, 5);
		break;
	case 0x11001: {
		unsigned i = 0;

		CHECK(session.state == S_OPEN && session.buffers == 0 && p[3] == 1, "a property before the buffers, and alone");
		while (i < WANTED_PROPERTIES && ((session.properties >> i & 1) || wanted_properties[i].id != p[4])) {
			i++;
		}
		CHECK(i < WANTED_PROPERTIES && words == 5 + wanted_properties[i].words && !memcmp(p + 5, wanted_properties[i].value, 4 * wanted_properties[i].words),
		    "property %#x with %u words: %#x %#x %#x", p[4], words, p[5], p[6], p[7]);
		session.properties |= 1u << i;
		if (p[4] == 0x1015 && (as.unknown_property || as.mild_property)) {
			const uint32_t event[6] = { 24, 0x21001, session.id, 2, as.mild_property ? 0x1008 : 0x1007, 0x11001 };
			fw_says(1, event, 6);
		}
		break;
	}
	case 0x11002:
		/* (the sizes: the larger of what Linux's iris and the phone's own kernel ask for at this size, each computed by its own code) */
		CHECK(words == 9 && session.state == S_OPEN && session.properties == (1u << WANTED_PROPERTIES) - 1, "a buffer after every property: %#x",
		    session.properties);
		CHECK((p[3] == 4 && p[4] == 204800) || (p[3] == 6 && p[4] == 23787008) || (p[3] == 7 && p[4] == 3624032) || (p[3] == 8 && p[4] == 1921024),
		    "buffer %u of %u bytes", p[3], p[4]);
		CHECK(p[5] == 0 && p[6] == p[4] && p[7] == 1 && !(p[8] & 0xfff) && p[8] >= region_at + unit_words[0xa0068 / 4] && fw_shown(p[8], p[4]), "buffer %u at %#x",
		    p[3], p[8]);
		session.buffers |= 1u << p[3];
		break;
	case 0x211001:
		CHECK(words == 3 && session.state == S_OPEN && session.buffers == 0x1d0, "loaded with its buffers: %#x", session.buffers);
		session.state = S_LOADED;
		m[1] = 0x221001;
		fw_says(1, m, 4);
		break;
	case 0x211002:
		CHECK(words == 3 && session.state == S_LOADED, "started once loaded");
		session.state = S_STARTED;
		m[1] = 0x221002;
		fw_says(1, m, 4);
		break;
	case 0x211005:
		CHECK(words == 11 && session.state == S_STARTED && p[3] == 0 && p[4] == 0 && p[6] == 0 && fw_shown(p[8], p[5]) && session.rooms < 2, "room %u", p[7]);
		session.room[session.rooms][0] = p[8];
		session.room[session.rooms][1] = p[5];
		session.room[session.rooms++][2] = p[7];
		break;
	case 0x211004:
		CHECK(words == 16 && session.state == S_STARTED && session.rooms == 2 && p[3] == 0 && p[11] == 0, "a picture once there is room");
		if (p[13] == 0xdeadb000) {
			CHECK((p[6] & 1) && p[10] == 0 && session.held && !session.ended, "the end, once");
			session.ended = true;
			if (!as.no_picture) {
				fw_encodes();
			}
			break;
		}
		CHECK(p[6] == 0 && p[9] == 462848 && p[10] == 462848 && fw_shown(p[13], p[10]), "a picture of %u bytes", p[10]);
		CHECK(picture_wrong(p[13]) == 0, "%u of its bytes are not the picture's", picture_wrong(p[13]));
		CHECK(session.pictures++ == 0, "one picture");
		m[0] = 40;
		m[1] = 0x221007;
		m[6] = p[12];
		m[7] = p[13];
		fw_says(1, m, 10);
		session.held = as.holds_back || as.no_picture;
		if (!session.held) {
			fw_encodes();
		}
		break;
	case 0x211003:
		CHECK(words == 3 && session.state == S_STARTED && session.pictures == 1, "stopped once started");
		session.state = S_STOPPED;
		m[1] = 0x221003;
		fw_says(1, m, 4);
		break;
	case 0x21100c:
		CHECK(words == 3 && session.state == S_STOPPED, "unloaded once stopped");
		session.state = S_UNLOADED;
		m[1] = 0x22100a;
		fw_says(1, m, 4);
		break;
	case 0x21100b:
		CHECK(words == 9 && session.state == S_UNLOADED && p[6] == 1 && p[7] == 1 && (session.buffers & ~session.freed & 1u << p[3]), "buffer %u back", p[3]);
		session.freed |= 1u << p[3];
		m[0] = 24;
		m[1] = 0x22100c;
		m[4] = 1;
		m[5] = p[8];
		fw_says(1, m, 6);
		break;
	case 0x10008:
		CHECK(words == 3 && session.state == S_UNLOADED && session.freed == session.buffers, "the end, with every buffer back");
		session.state = S_ENDED;
		if (!as.no_end) {
			m[1] = 0x20007;
			fw_says(1, m, 4);
		}
		break;
	default:
		CHECK(false, "a command the encoder does not know: %#x", p[1]);
	}
}

#ifdef VENUS_FOR_PROGRAMS
static void programs_told(const uint32_t *p, uint32_t words);
#endif

static void
fw_answers(const uint32_t *p, uint32_t words)
{
	uint32_t m[64] = { 0 };

	answered++;
	switch (p[1]) {
	case 0x10001: {
		const uint32_t n = sizeof(its_properties) / 4;

		CHECK(words == 3 && p[2] == 1, "SYS_INIT: %u words", words);
		if (as.crashes) {
			static const char last[] = "Err_Fatal - Coe 0x1ff at\nvideo.c:12";
			const uint32_t sfr = unit_words[0xa005c / 4];

			CHECK(fw_word(sfr) == 4096, "the crash page's size");
			for (unsigned i = 0; i < sizeof(last); i += 4) {
				uint32_t w = 0;

				memcpy(&w, last + i, sizeof(last) - i < 4 ? sizeof(last) - i : 4);
				fw_store(sfr + 4 + i, w);
			}
			const uint32_t event[6] = { 24, 0x21001, 0, 1, 0xdead, 0xbeef };
			fw_says(1, event, 6);
			return;
		}
		if (as.lies) {
			m[0] = 4096;            /* longer than what is there */
			m[1] = 0x20001;
			fw_says(1, m, 4);
			return;
		}
		const uint32_t text[10] = { 40, 0x20004, 8, 15, 0, 0, 0x6c6c6568, 0x7266206f, 0x69206d6f, 0x00000a74 };       /* "hello from it\n" */
		fw_says(2, text, 10);
		if (as.other_answer) {
			const uint32_t idle[3] = { 12, 0x20008, 0x77 };
			fw_says(1, idle, 3);
		}
		m[0] = (4 + n) * 4;
		m[1] = 0x20001;
		m[2] = as.error ? 4 : 0;
		m[3] = 7;
		memcpy(m + 4, its_properties, sizeof(its_properties));
		if (as.strange) {
			m[4 + 5] = 0x1099;
		}
		if (as.no_codecs) {
			m[4 + 2] = 0x1000;
		}
		fw_says(1, m, 4 + n);
		break;
	}
	case 0x10006: {
		static const char version[132] = "14:VIDEO.VPU.1.0-00099-PROD-1\0:PROD";

		CHECK(words == 4 && p[2] == 1 && p[3] == 6, "the version asked for");
		m[0] = 16 + sizeof(version);
		m[1] = 0x2000a;
		m[2] = 1;
		m[3] = 6;
		memcpy(m + 4, version, sizeof(version));
		fw_says(1, m, 4 + sizeof(version) / 4);
		break;
	}
	case 0x10005:
		CHECK(p[2] == 1 && ((words == 6 && p[3] == 1 && p[4] == 0x18 && p[5] == 1) || (words == 5 && p[3] == 5 && p[4] == 0)),
		    "the debug level, or the codec's power");
		break;
	default:
#ifdef VENUS_FOR_PROGRAMS
		programs_told(p, words);
#else
		session_told(p, words);
#endif
	}
}

/* The commands that are there, read and answered. */
static void
fw_looks(void)
{
	uint32_t p[64], read, size, at;

	if (fw_state != FW_RUNS || as.deaf) {
		return;
	}
	if (as.wanders) {
		(void)fw_word(region_at + 0x400000);    /* past what it was given */
		as.wanders = false;
	}
	size = fw_word(header(0, 3));
	at = fw_word(header(0, 1));
	while ((read = fw_word(header(0, 12))) != fw_word(header(0, 13))) {
		const uint32_t words = fw_word(at + 4 * read) / 4;

		CHECK(words >= 2 && words < 64, "a command of %u words", words);
		for (uint32_t i = 0; i < words && i < 64; i++) {
			p[i] = fw_word(at + 4 * ((read + i) % size));
		}
		fw_store(header(0, 12), (read + words) % size);
		if (!as.silent) {
			fw_answers(p, words);
		}
	}
}

/* A firmware that takes its time answers from a thread of its own. */
static volatile unsigned late_bells;
static void *
late_firmware(void *none __unused)
{
	for (unsigned done = 0;; usleep(2000)) {
		if (late_bells != done) {
			usleep(60000);
			pthread_mutex_lock(&model);
			done = late_bells;
			fw_looks();
			pthread_mutex_unlock(&model);
		}
	}
	return NULL;
}

static unsigned begins_not;                     /* so many starts that come to nothing */

static void
fw_begins(void)
{
	const uint32_t size = unit_words[0xa0068 / 4];

	CHECK(fw_state == FW_WAITS && protected_told, "told to begin before its time");
	if (as.never_begins || (unit_words[0xe0000 / 4] & 1) || begins_not != 0) {      /* (or its bus is still at rest) */
		begins_not -= begins_not != 0;
		return;
	}
	region_at = unit_words[0xa0064 / 4];
	if ((region_at & 0xfffff) || (size & 0xfffff) || size == 0 || as.bad_region) {
		unit_words[0xa004c / 4] = 0x4;
		return;
	}
	CHECK(region_at >= 0x25800000 && unit_words[0xa0054 / 4] == region_at && unit_words[0xa0050 / 4] == 1, "the region and its table");
	CHECK(unit_words[0xa005c / 4] > region_at && unit_words[0xa005c / 4] < region_at + size && !(unit_words[0xa005c / 4] & 0xfff), "the crash page");
	CHECK(fw_word(region_at + 16) == 3 && fw_word(header(0, 1)) >= region_at, "the table as the firmware sees it: %u rings", fw_word(region_at + 16));
	fw_state = FW_RUNS;
	unit_words[0xa004c / 4] = as.begins_wrong ? 0x11 : 0x40000001;
}

static uint32_t
unit_read(uint32_t at)
{
	unit_touches++;
	used_unit = true;
	CHECK(unit_reachable(), "the unit's register %#x without its clock, its domain or its reset: the phone would stand still", at);
	switch (at) {
	case 0xb0000:
		return as.no_version ? ~0u : 0x56000020;
	case 0xb0010:
		return 0x1f6;
	case 0xc0010:
		CHECK(fw_state >= FW_WAITS, "TrustZone's part of the unit before there is a firmware");
		return 1;
	case 0xe0000:
	case 0xe0004:
		if (at == 0xe0000) {
			return unit_words[at / 4];
		}
		return unit_words[0xe0000 / 4] & 1 && !as.never_rests;
	case 0xb0058:
		return unit_words[0xb0054 / 4];
	case 0xb000c:
		return a_message ? 4 : 0;
	case 0xa004c:
	case 0xa0064:
	case 0xa0068:
	case 0xa0054:
	case 0xa0050:
	case 0xa005c:
		return unit_words[at / 4];
	}
	CHECK(false, "a look at nobody's register of the unit's: %#x", at);
	return 0;
}

static void
unit_write(uint32_t at, uint32_t value)
{
	unit_touches++;
	used_unit = true;
	CHECK(unit_reachable(), "the unit's register %#x without its clock, its domain or its reset: the phone would stand still", at);
	unit_words[at / 4] = value;
	switch (at) {
	case 0xb0088:
		CHECK(value == 0, "the preset");
		preset = true;
		break;
	case 0xa0064:
	case 0xa0068:
	case 0xa0054:
	case 0xa0050:
	case 0xa005c:
		CHECK(fw_state == FW_WAITS, "where the region is, to a firmware that waits");
		break;
	case 0xa0048:
		CHECK(value == 1, "the word to begin");
		fw_begins();
		break;
	case 0xa0148:
		bell_on = value == 1;
		break;
	case 0xa0168:
		CHECK(value == 0 || (value == 3 && fw_state < FW_WAITS), "the unit's signals to RPMh: %u", value);
		break;
	case 0xa0150:
		CHECK(value == 1 && bell_on, "the bell before it is connected");
		bells++;
		if (as.late) {
			late_bells++;
		} else {
			fw_looks();
		}
		break;
	case 0xa001c:
		CHECK(value == 1, "a message's interrupt cleared");
		a_message = false;
		break;
	case 0xe0000:
		CHECK(value <= 1 && fw_state < FW_WAITS, "the bus to rest or not, with no firmware");
		break;
	case 0xb0054:
		rested = value == 0 && (unit_words[0xe0000 / 4] & 1);
		break;
	default:
		CHECK(false, "a write to nobody's register of the unit's: %#x", at);
	}
}

/* ---- all of it ------------------------------------------------------------------------------------------------- */

uint32_t
hakios_test_rd(vm_offset_t at)
{
	uint32_t v = 0;

	stand_still();
	pthread_mutex_lock(&model);
	if (at >= GCC_AT && at < GCC_AT + 0x80000) {
		v = gcc_read((uint32_t)(at - GCC_AT));
	} else if (at >= CC_AT && at < CC_AT + 0x1000) {
		v = cc_read((uint32_t)(at - CC_AT));
	} else if (at >= UNIT_AT && at < UNIT_AT + 0x100000) {
		v = unit_read((uint32_t)(at - UNIT_AT));
	} else if (at >= RSC_AT && at < RSC_AT + 0x10000) {
		v = rsc_read((uint32_t)(at - RSC_AT));
	} else if (at >= SMMU_AT && at < SMMU_AT + 0x100000) {
		v = smmu_read((uint32_t)(at - SMMU_AT));
	} else {
		CHECK(false, "a read of nobody's register %#lx", at);
	}
	pthread_mutex_unlock(&model);
	return v;
}

void
hakios_test_wr(vm_offset_t at, uint32_t value)
{
	stand_still();
	pthread_mutex_lock(&model);
	if (at >= GCC_AT && at < GCC_AT + 0x80000) {
		gcc_write((uint32_t)(at - GCC_AT), value);
	} else if (at >= CC_AT && at < CC_AT + 0x1000) {
		cc_write((uint32_t)(at - CC_AT), value);
	} else if (at >= UNIT_AT && at < UNIT_AT + 0x100000) {
		unit_write((uint32_t)(at - UNIT_AT), value);
	} else if (at >= RSC_AT && at < RSC_AT + 0x10000) {
		rsc_write((uint32_t)(at - RSC_AT), value);
	} else if (at >= SMMU_AT && at < SMMU_AT + 0x100000) {
		smmu_write((uint32_t)(at - SMMU_AT), value);
	} else {
		CHECK(false, "a write to nobody's register %#lx: %#x", at, value);
	}
	pthread_mutex_unlock(&model);
}

static uint32_t gcc_first[0x20000], cc_first[0x400];

static void
phone(void)
{
	arena = mmap(NULL, ARENA, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	beneath = mmap(NULL, ARENA, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	image_bytes = malloc(IMAGE_BYTES);
	memset(image_bytes, 0xcc, IMAGE_BYTES);
	db_bytes = calloc(1, 0x20000);
	database();
	image_files();
	for (unsigned i = 0; i < sizeof(stream); i++) {
		stream[i] = (uint8_t)(i * 7 + 3) | 1;   /* (no zero in it that is not meant) */
	}
	memcpy(stream, "\0\0\0\1\x67", 5);
	memcpy(stream + 20, "\0\0\0\1\x68", 5);
	memcpy(stream + STREAM_HEADER, as.flat ? "\0\0\0\1\x61" : "\0\0\0\1\x65", 5);
	gcc_words[0x7d054 / 4] = gcc_words[0x7d06c / 4] = 1;
	cc_words[0xbf8 / 4] = cc_words[0xd18 / 4] = 0x00222001;
	cc_words[0xc54 / 4] = 1;
	cc_words[0xd54 / 4] = as.divider ? 0 : 2;
	if (as.in_use) {
		gcc_words[0xb004 / 4] = 1;
		cc_words[0xbf8 / 4] = 0x00282000;
	}
	/* the SMMU: an MMU-500 of 0x57 match registers and 0x4a contexts, some of each somebody's */
	smmu_words[SMMU_IDR0 / 4] = 0x57;
	smmu_words[SMMU_IDR1 / 4] = 6u << 28 | 0x4a;
	for (unsigned n = 0; n < (as.no_context ? 0x4a : 5); n++) {
		smmu_words[(0x800 + 4 * n) / 4] = OFF | (0x800 + n);
		smmu_words[(0xc00 + 4 * n) / 4] = n;
		smmu_words[(0x80000 + 0x1000 * n) / 4] = 1;
	}
	smmu_words[(0x80000 + 0x1000 * 5) / 4] = 1;     /* a context switched on that no stream shows: not free either */
	for (unsigned n = 6; n < 0x4a; n++) {
		smmu_words[(0x80000 + 0x1000 * n + SMMU_CB_TCR) / 4] = 0x1000 + n;
	}
	if (as.stream_taken) {
		smmu_words[(0x800 + 4 * 9) / 4] = OFF | 0x404u << 16 | 0x2101;  /* TrustZone's: not ours ... */
		smmu_words[(0x800 + 4 * 11) / 4] = OFF | 0x2500;        /* ... and one that is */
	} else {
		smmu_words[(0x800 + 4 * 9) / 4] = OFF | 0x404u << 16 | 0x2101;
		smmu_words[(0xc00 + 4 * 9) / 4] = 7;
	}
	memcpy(smmu_first, smmu_words, sizeof(smmu_first));
	memcpy(gcc_first, gcc_words, sizeof(gcc_first));
	memcpy(cc_first, cc_words, sizeof(cc_first));
	if (as.late) {
		pthread_t t;

		pthread_create(&t, NULL, late_firmware, NULL);
	}
}

/* Everything as it was found, but for the two levels and the PLL's calibration. */
static void
as_found(void)
{
	cc_first[0x45c / 4] = cc_words[0x45c / 4];
	for (unsigned i = 0; i < 0x20000; i++) {
		CHECK(gcc_words[i] == gcc_first[i], "gcc %#x is %#x and was %#x", i * 4, gcc_words[i], gcc_first[i]);
	}
	for (unsigned i = 0; i < 0x400; i++) {
		CHECK(cc_words[i] == cc_first[i], "the clock controller's %#x is %#x and was %#x", i * 4, cc_words[i], cc_first[i]);
	}
	for (unsigned i = 0; i < 0x40000; i++) {
		const unsigned in_bank = i >= 0x80000 / 4 ? i % 0x400 * 4 : 0;

		if (in_bank == SMMU_CB_FSR) {
			CHECK((smmu_words[i] & SMMU_FSR_ALL) == 0, "a refusal left behind: %#x", smmu_words[i]);
		} else if (in_bank != SMMU_CB_TLBIASID && in_bank != SMMU_CB_TLBSYNC && in_bank != SMMU_CB_FAR) {
			CHECK(smmu_words[i] == smmu_first[i], "the SMMU's %#x is %#x and was %#x", i * 4, smmu_words[i], smmu_first[i]);
		}
	}
	CHECK(bus_vote[0] == 1u << 30 || bus_vote[0] == 0, "MM3's vote is %#x", bus_vote[0]);
	CHECK((bus_vote[1] & 0x3fffffff) == 0, "MM2's vote is %#x", bus_vote[1]);
	CHECK(fw_state < FW_WAITS, "the firmware is gone");
	CHECK(smmu_locked_when_written, "the SMMU's shared registers under their lock");
	CHECK(!image_mapped, "the image's memory is not mapped");
	CHECK(!a_message, "every message's interrupt was cleared");
	if (!in_quiesce) {
		CHECK(memory_out() == 0, "%u pieces of memory not given back", memory_out());
	}
	CHECK(logged("everything is as it was found") || in_quiesce, "and says so");
}

/* The run: with these boot arguments, until the steps are over. */
static void
run(const char *arguments)
{
	phone();
	board = "alioth";
	boot_args = arguments;
	fake_delay_divisor = 20;
	hakios_venus_init();
	WAIT_FOR(!steps_run, 30000);
	CHECK(!steps_run, "the steps come to an end");
}

static void
untouched(void)
{
	CHECK(cc_writes == 0 && unit_touches == 0 && smmu_writes == 0 && scm_calls[0] == 0 && bus_requests == 0, "nothing was touched: %u %u %u %s", cc_writes,
	    unit_touches, smmu_writes, scm_calls);
}

/* ---- the scenarios ----------------------------------------------------------------------------------------------- */

static void
off(void)
{
	run("venus_step=4");
	hakios_venus_init();
	untouched();
	for (const char *const *a = (const char *const[]){ "", "venus=1", "venus=1 venus_step=0", "venus=1 venus_step=99", "venus=0 venus_step=1", NULL }; *a; a++) {
		boot_args = *a;
		hakios_venus_init();
		CHECK(!steps_run, "no steps with \"%s\"", *a);
	}
	untouched();
	hakios_venus_stop();
	hakios_venus_quiesce();
	untouched();
}

static void
step1(void)
{
	run("venus=1 venus_step=1 venus_pause=0");
	CHECK(logged("venus: NOM mmcx=4 mx=5 acknowledged"), "the levels");
	CHECK(logged("version 0x56000020 (5.1536.32), interrupt mask 0x1f6 as after a reset") && logged("720000 kHz"), "the version");
	CHECK(logged("venus: step=1 ok") && logged("venus: step=1 over, 1 of 1 done; everything is as it was found"), "done");
	CHECK(scm_calls[0] == 0 && smmu_writes == 0, "neither TrustZone nor the SMMU");
	CHECK(unit_touches != 0 && bus_requests == 4 && rested && resets == 2, "on and off: %u %u %u", unit_touches, bus_requests, resets);
	CHECK((cc_words[0x45c / 4] & 1u << 27) && logged("has been calibrated"), "the PLL's first run");
	as_found();
}

static void
step2(void)
{
	run("venus=1 venus_step=2 venus_pause=0");
	CHECK(!strcmp(scm_calls, "hpsx"), "header, place, start, stop: %s", scm_calls);
	CHECK(logged("venus: step=2 ok") && logged("2 of 2 done"), "done");
	CHECK(unit_words[0xa0048 / 4] == 0 && smmu_writes == 0, "it is not told to begin");
	as_found();
}

static void
step3(void)
{
	run("venus=1 venus_step=3 venus_pause=0");
	CHECK(!strcmp(scm_calls, "?hpsvx"), "the calls: %s", scm_calls);
	CHECK(logged("the firmware begins after") && logged("status 0x40000001"), "it begins");
	CHECK(logged("7 properties in 28 words; it is \"14:VIDEO.VPU.1.0-00099-PROD-1 :PROD\""), "it answers");
	CHECK(logged("venus: its debug 0x8: hello from it"), "its text");
	CHECK(logged("venus: step=3 ok") && logged("3 of 3 done") && answered == 3, "done: %u commands", answered);
	CHECK(smmu_forgets >= 2, "the SMMU told to forget, before and after");
	as_found();
}

static void
step4(void)
{
	run("venus=1 venus_step=4 venus_pause=0");
	CHECK(logged("decodes 0x7012 and encodes 0x3002, 16 sessions, by 5 properties"), "what it can do");
	CHECK(logged("HEVC encoder: at most 8192 wide, 8192 high, 138240 macroblocks a picture, 7833600 a second"), "its most");
	CHECK(logged("venus: step=4 ok") && logged("4 of 4 done"), "done");
	as_found();
}

/* ... by a firmware that takes 60 ms for each answer, and says something else before the first */
static void
late(void)
{
	as.late = as.other_answer = true;
	run("venus=1 venus_step=4 venus_pause=0");
	CHECK(logged("it also says 0x20008 in 3 words: 0x77"), "the other one is told");
	CHECK(logged("venus: step=4 ok"), "done");
	as_found();
}

/* The stream as the log has it, line after line from the one that begins at 0. */
static uint32_t
stream_in_log(uint8_t *to, uint32_t room, unsigned which)
{
	uint32_t n = 0;

	for (const char *line = log_text; (line = strstr(line, "venus: h264 ")) != NULL; line += 12) {
		unsigned at = 0;
		int from = 0;

		sscanf(line, "venus: h264 %x %n", &at, &from);
		which -= at == 0;
		if (which != 0) {
			continue;
		}
		CHECK(at == n, "the line at %u after %u bytes", at, n);
		for (const char *hex = line + from; hex[0] != '\n' && n < room; hex += 2) {
			unsigned byte = 0;

			sscanf(hex, "%2x", &byte);
			to[n++] = (uint8_t)byte;
		}
	}
	return n;
}

static void
encoded(const char *steps_done)
{
	static uint8_t got[sizeof(stream) + 64];
	char says[120];

	CHECK(logged("venus: step=5 ok") && logged(steps_done), "done");
	CHECK(session.state == S_ENDED, "the session has ended: %d", session.state);
	CHECK(stream_in_log(got, sizeof(got), 1) == sizeof(stream) && !memcmp(got, stream, sizeof(stream)), "the stream is in the log as the unit wrote it");
	snprintf(says, sizeof(says), "the picture is %zu bytes of H.264, crc %08x, its parts' kinds 0x1a0", sizeof(stream), crc32(0, stream, sizeof(stream)));
	CHECK(logged(says), "%s", says);
	as_found();
}

static void
step5(void)
{
	run("venus=1 venus_step=5 venus_pause=0");
	encoded("5 of 5 done");
	CHECK(!session.ended, "the unit was not hurried");
}

static void
holds_back(void)
{
	as.holds_back = true;
	run("venus=1 venus_step=5 venus_pause=0");
	CHECK(session.ended && logged("the encoder is told that this was the last"), "told");
	encoded("5 of 5 done");
}

/* ... its parameters in a room of their own before the picture: both are in the log */
static void
header_apart(void)
{
	static uint8_t got[sizeof(stream)];

	as.header_apart = true;
	run("venus=1 venus_step=5 venus_pause=0");
	CHECK(logged("venus: step=5 ok") && logged("its parts' kinds 0x20"), "done");
	CHECK(stream_in_log(got, sizeof(got), 1) == STREAM_HEADER && !memcmp(got, stream, STREAM_HEADER), "the parameters");
	CHECK(stream_in_log(got, sizeof(got), 2) == sizeof(stream) - STREAM_HEADER && !memcmp(got, stream + STREAM_HEADER, sizeof(stream) - STREAM_HEADER), "the picture");
	as_found();
}

static void
mild_property(void)
{
	as.mild_property = true;
	run("venus=1 venus_step=5 venus_pause=0");
	CHECK(logged("it also says 0x21001 in 6 words"), "told");
	encoded("5 of 5 done");
}

static void refused(const char *arguments, const char *says, const char *calls);
#define ENCODER(name, says) static void name(void) { as.name = true; refused("venus=1 venus_step=5 venus_pause=0", "step=5 failed: " says, "?hpsvx"); as_found(); }
ENCODER(no_session, "the firmware does not take a command of the session")
ENCODER(no_picture, "the encoder gives nothing back")
ENCODER(flat, "what the encoder gave is no H.264 picture")
ENCODER(encodes_wrong, "the encoder has not encoded the picture")
ENCODER(too_many_bytes, "the encoder gives back what it was not given")
ENCODER(unknown_property, "the firmware reports an error")
ENCODER(no_end, "the firmware does not answer")

/* The unit as it should not be found, or as it should not behave: each refused where it shows, and what was done is undone. */
static void
refused(const char *arguments, const char *says, const char *calls)
{
	run(arguments);
	CHECK(logged(says), "says \"%s\"", says);
	CHECK(!strcmp(scm_calls, calls), "TrustZone was asked %s and not %s", scm_calls, calls);
}

static void in_use(void) { as.in_use = true; refused("venus=1 venus_step=4 venus_pause=0", "step=1 failed: somebody uses the unit", ""); CHECK(cc_writes == 0 && unit_touches == 0, "not touched"); as_found(); }
static void divider(void) { as.divider = true; refused("venus=1 venus_step=4 venus_pause=0", "step=1 failed: the unit's clock dividers are not by two and by three", ""); CHECK(cc_writes == 0, "not touched"); as_found(); }
static void xo_stuck(void) { as.xo_stuck = true; refused("venus=1 venus_step=4 venus_pause=0", "step=1 failed: a clock of the unit's clock controller stands still", ""); CHECK(unit_touches == 0, "not touched"); as_found(); }
static void ahb_shown(void) { as.ahb_shown = true; refused("venus=1 venus_step=1 venus_pause=0", "step=1 over, 1 of 1 done", ""); CHECK(!logged("not ours to switch"), "its bit holds"); as_found(); }
static void controller_dead(void) { as.controller_dead = true; refused("venus=1 venus_step=4 venus_pause=0", "step=1 failed: the clock controller does not answer", ""); CHECK(cc_writes == 0, "not touched"); as_found(); }
static void pll_stuck(void) { as.pll_stuck = true; refused("venus=1 venus_step=4 venus_pause=0", "step=1 failed: the PLL does not lock", ""); CHECK(unit_touches == 0, "not touched"); as_found(); }
static void domain_stuck(void) { as.domain_stuck = true; refused("venus=1 venus_step=4 venus_pause=0", "step=1 failed: a power domain", ""); CHECK(unit_touches == 0, "not touched"); as_found(); }
static void tbu_stuck(void) { as.tbu_stuck = true; refused("venus=1 venus_step=4 venus_pause=0", "step=1 failed: the SMMU's part for the unit", ""); CHECK(unit_touches == 0, "not touched"); as_found(); }
static void clock_stuck(void) { as.clock_stuck = true; refused("venus=1 venus_step=4 venus_pause=0", "step=1 failed: a clock of the unit does not run", ""); CHECK(unit_touches == 0, "not touched"); as_found(); }
static void no_version(void) { as.no_version = true; refused("venus=1 venus_step=4 venus_pause=0", "step=1 failed: the unit's version is none", ""); as_found(); }
static void no_bus(void) { as.no_bus = true; refused("venus=1 venus_step=4 venus_pause=0", "step=1 failed: RPMh does not know the unit's buses", ""); CHECK(cc_writes == 0 && bus_requests == 0, "nothing"); as_found(); }

static void
root_stuck(void)
{
	as.root_stuck = true;
	refused("venus=1 venus_step=4 venus_pause=0", "step=1 failed: the root clock does not take the PLL", "");
	CHECK(unit_touches == 0 && logged("NOT EVERYTHING IS AS IT WAS FOUND"), "its way back does not work either, and that is said");
}

static void
nom_deaf(void)
{
	as.nom_deaf = true;
	refused("venus=1 venus_step=4 venus_pause=0", "step=1 failed: the supply levels are not acknowledged", "");
	untouched();
}

static void
bus_deaf(void)
{
	as.bus_deaf = true;
	refused("venus=1 venus_step=4 venus_pause=0", "step=1 failed: the bus votes are not taken", "");
	CHECK(cc_writes == 0 && unit_touches == 0 && logged("NOT EVERYTHING IS AS IT WAS FOUND"), "a vote that may stand is said");
}

static void
never_rests(void)
{
	as.never_rests = true;
	run("venus=1 venus_step=1 venus_pause=0");
	CHECK(logged("THE UNIT'S BUS DOES NOT COME TO REST") && logged("NOT EVERYTHING IS AS IT WAS FOUND"), "said");
	CHECK(cc_words[0xbf8 / 4] & 1, "and it is switched off all the same, as the vendor's driver does");
}

static void no_call(void) { as.no_call = true; refused("venus=1 venus_step=3 venus_pause=0", "step=2 failed: TrustZone has no call", "?"); as_found(); }
static void refuses_header(void) { as.refuses_header = true; refused("venus=1 venus_step=4 venus_pause=0", "step=2 failed: TrustZone does not take the header", "?h"); as_found(); }
static void refuses_place(void) { as.refuses_place = true; refused("venus=1 venus_step=2 venus_pause=0", "step=2 failed: TrustZone does not take the image's place", "hp"); CHECK(image_bytes[0] == 0xcc, "no image"); as_found(); }
static void refuses_image(void) { as.refuses_image = true; refused("venus=1 venus_step=4 venus_pause=0", "step=2 failed: TrustZone does not start the firmware", "?hps"); as_found(); }
static void refuses_protect(void) { as.refuses_protect = true; refused("venus=1 venus_step=4 venus_pause=0", "step=3 failed: TrustZone does not take the protected addresses", "?hpsvx"); CHECK(unit_words[0xa0048 / 4] == 0, "not begun"); as_found(); }

static void image_rots(void) { as.image_rots = true; refused("venus=1 venus_step=4 venus_pause=0", "step=2 failed: the image does not read back as written", "?hp"); CHECK(logged("1 words of the image"), "how many"); as_found(); }

/* TrustZone does not stop it: nothing it uses is taken from it. */
static void
keeps_it(void)
{
	as.keeps_it = true;
	refused("venus=1 venus_step=3 venus_pause=0", "TRUSTZONE DOES NOT SHUT THE FIRMWARE DOWN", "?hpsvx");
	CHECK(logged("NOT EVERYTHING IS AS IT WAS FOUND"), "said");
	CHECK(unit_reachable() && (bus_vote[0] & 0x3fffffff) != 0 && memory_out() == 2 && fw_word(region_at + 16) == 3, "its clocks, votes, tables and memory stay");
}

static void
no_step(const char *says)
{
	run("venus=1 venus_step=2 venus_pause=0");
	CHECK(logged(says) && logged("venus: step=2 refused"), "says \"%s\"", says);
	untouched();
}

static void lost_part(void) { as.lost_part = true; no_step("a part of the firmware is missing"); }
static void wrong_kind(void) { as.wrong_kind = true; no_step("not the header of this unit's firmware"); }
static void overlaps(void) { as.overlaps = true; no_step("two segments of the firmware overlap"); }
static void outside(void) { as.outside = true; no_step("outside the unit's memory"); }

static void
managed(void)
{
	managed_page = IMAGE_AT + 0x4fc000;
	run("venus=1 venus_step=1 venus_pause=0");
	CHECK(logged("step=1 refused: the system has a page at 0x872fc000"), "the system's memory");
	untouched();
}

static void never_begins(void) { as.never_begins = true; refused("venus=1 venus_step=4 venus_pause=0", "step=3 failed: the firmware does not begin", "?hpsvx"); as_found(); }
static void bad_region(void) { as.bad_region = true; refused("venus=1 venus_step=4 venus_pause=0", "step=3 failed: the firmware does not take the shared region", "?hpsvx"); as_found(); }
static void begins_wrong(void) { as.begins_wrong = true; refused("venus=1 venus_step=4 venus_pause=0", "step=3 failed: the firmware begins with an error", "?hpsvx"); as_found(); }
static void error_answer(void) { as.error = true; refused("venus=1 venus_step=4 venus_pause=0", "step=3 failed: the firmware does not take the first command", "?hpsvx"); CHECK(logged("error 0x4"), "which"); as_found(); }
static void ring_lies(void) { as.lies = true; refused("venus=1 venus_step=4 venus_pause=0", "step=3 failed: its message ring is not whole", "?hpsvx"); as_found(); }

static void
silent(void)
{
	as.silent = true;
	refused("venus=1 venus_step=4 venus_pause=0", "step=3 failed: the firmware does not answer", "?hpsvx");
	CHECK(logged("commands read 3 of 3, messages written 0"), "where it stands: it has read the command");
	as_found();
}

static void
deaf(void)
{
	as.deaf = true;
	refused("venus=1 venus_step=4 venus_pause=0", "step=3 failed: the firmware does not answer", "?hpsvx");
	CHECK(logged("commands read 0 of 3"), "where it stands: it has not");
	as_found();
}

static void
crashes(void)
{
	as.crashes = true;
	refused("venus=1 venus_step=4 venus_pause=0", "step=3 failed: the firmware reports an error", "?hpsvx");
	CHECK(logged("AN ERROR OF ITS OWN: 0xdead, with 0xbeef") && logged("LAST WORDS: Err_Fatal - Coe 0x1ff at video.c:12"), "why");
	as_found();
}

static void
wanders(void)
{
	as.wanders = true;
	refused("venus=1 venus_step=4 venus_pause=0", "step=3 failed: the SMMU has refused the unit something", "?hpsvx");
	CHECK(logged("THE SMMU HAS REFUSED THE UNIT 0x25c00000"), "where");
	as_found();
}

static void
strange(void)
{
	as.strange = true;
	refused("venus=1 venus_step=4 venus_pause=0", "step=4 failed: a property this does not know", "?hpsvx");
	CHECK(logged("word 0: 1009 7012 3002 1010 10 1099 2002 1"), "the words themselves");
	as_found();
}

static void no_codecs(void) { as.no_codecs = true; refused("venus=1 venus_step=4 venus_pause=0", "step=4 failed: it does not encode H.264 and HEVC", "?hpsvx"); as_found(); }

static void
stream_taken(void)
{
	as.stream_taken = true;
	refused("venus=1 venus_step=3 venus_pause=0", "step=3 failed before the firmware is started: the unit's stream is somebody's", "");
	CHECK(smmu_writes == 0 && logged("match register 11 has the unit's stream already"), "left alone");
	as_found();
}

static void no_context(void) { as.no_context = true; refused("venus=1 venus_step=3 venus_pause=0", "no match register or no context left", ""); CHECK(smmu_writes == 0, "left alone"); as_found(); }
static void no_memory(void) { as.no_memory = true; refused("venus=1 venus_step=3 venus_pause=0", "no memory for the shared region", ""); as_found(); }
static void smmu_drops(void) { as.smmu_drops = true; refused("venus=1 venus_step=3 venus_pause=0", "the SMMU has not taken what was written", ""); as_found(); }

/* The SMMU does not say that it has forgotten our memory, once the unit is off: it is kept from everybody else. */
static void
smmu_hangs(void)
{
	as.smmu_hangs = true;
	run("venus=1 venus_step=3 venus_pause=0");
	CHECK(logged("venus: step=3 ok") && logged("THE SMMU IS NOT AS IT WAS") && logged("NOT EVERYTHING IS AS IT WAS FOUND"), "said");
	CHECK(memory_out() == 2 && !strcmp(scm_calls, "?hpsvx") && !mvs0c_runs(), "the region and the tables stay, the unit is off");
}

/* Another driver votes for the SMMU's two parts: they stay on after us, and that is no fault. */
static void
shared_part(void)
{
	tbu_vote_of_another = true;
	step3();
}

/* Another board, or this one laid out differently: nothing. */
static void
other_board(void)
{
	phone();
	board = "redmi-note-10-je";
	boot_args = "venus=1 venus_step=4";
	hakios_venus_init();
	CHECK(!steps_run && logged("refused: not the board"), "not here");
	untouched();
}

/* The run ends while a step is under way: it ends where it is, and everything is put back. */
static void
stopped(void)
{
	as.deaf = true;
	phone();
	board = "alioth";
	boot_args = "venus=1 venus_step=4 venus_pause=0";
	fake_delay_divisor = 1;
	hakios_venus_init();
	WAIT_FOR(bells != 0, 20000);
	CHECK(bells == 1 && steps_run, "it waits for an answer");
	hakios_venus_stop();
	CHECK(!steps_run && logged("step=3 failed: the run ends"), "it ends");
	CHECK(!strcmp(scm_calls, "?hpsvx"), "%s", scm_calls);
	as_found();
}

/* A panic in the middle: one processor, no lock, nothing mapped, asked for or given back; but the unit is off, and out of memory. */
static void
panicked(void)
{
	as.deaf = true;
	phone();
	board = "alioth";
	boot_args = "venus=1 venus_step=4 venus_pause=0";
	fake_delay_divisor = 1;
	hakios_venus_init();
	WAIT_FOR(bells != 0, 20000);
	CHECK(bells == 1 && steps_run, "it waits for an answer");
	quiescer = pthread_self();
	in_quiesce = true;
	hakios_venus_quiesce();
	CHECK(quiesce_locks == 0, "%u locks taken", quiesce_locks);
	CHECK(!strcmp(scm_calls, "?hpsvx") && logged("cut off: put back"), "%s", scm_calls);
	as_found();
}

/* (the steps know no surface: workbench/venus_service_test.c has them) */
#ifndef VENUS_FOR_PROGRAMS
void *hakios_video_hold(uint32_t sid, struct hakios_video_shape *to) { CHECK(false, "a surface %u asked for: %p", sid, (void *)to); return NULL; }
void hakios_video_drop(void *held) { CHECK(false, "a surface let go: %p", held); }
#endif

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "off", off }, { "step1", step1 }, { "step2", step2 }, { "step3", step3 }, { "step4", step4 }, { "step5", step5 }, { "late", late }, { "holds_back", holds_back }, { "header_apart", header_apart },
		{ "mild_property", mild_property }, { "no_session", no_session }, { "no_picture", no_picture }, { "flat", flat }, { "encodes_wrong", encodes_wrong },
		{ "too_many_bytes", too_many_bytes }, { "unknown_property", unknown_property }, { "no_end", no_end }, { "in_use", in_use },
		{ "divider", divider }, { "xo_stuck", xo_stuck }, { "ahb_shown", ahb_shown }, { "controller_dead", controller_dead }, { "pll_stuck", pll_stuck }, { "domain_stuck", domain_stuck },
		{ "tbu_stuck", tbu_stuck }, { "clock_stuck", clock_stuck }, { "no_version", no_version }, { "no_bus", no_bus }, { "root_stuck", root_stuck },
		{ "nom_deaf", nom_deaf }, { "bus_deaf", bus_deaf }, { "never_rests", never_rests }, { "no_call", no_call }, { "refuses_header", refuses_header },
		{ "refuses_place", refuses_place }, { "refuses_image", refuses_image }, { "refuses_protect", refuses_protect }, { "keeps_it", keeps_it },
		{ "image_rots", image_rots }, { "lost_part", lost_part }, { "wrong_kind", wrong_kind }, { "overlaps", overlaps }, { "outside", outside }, { "managed", managed },
		{ "never_begins", never_begins }, { "bad_region", bad_region }, { "begins_wrong", begins_wrong }, { "error_answer", error_answer },
		{ "ring_lies", ring_lies }, { "silent", silent }, { "deaf", deaf }, { "crashes", crashes }, { "wanders", wanders }, { "strange", strange },
		{ "no_codecs", no_codecs }, { "stream_taken", stream_taken }, { "no_context", no_context }, { "no_memory", no_memory }, { "smmu_drops", smmu_drops }, { "smmu_hangs", smmu_hangs },
		{ "shared_part", shared_part }, { "other_board", other_board }, { "stopped", stopped }, { "panicked", panicked },
	};

	setvbuf(stdout, NULL, _IONBF, 0);
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (argc < 2) {
			printf("%s\n", scenarios[i].name);
		} else if (!strcmp(argv[1], scenarios[i].name)) {
			scenarios[i].run();
			if (failures || getenv("SHOW")) {
				fprintf(stderr, "%s", log_text);
			}
			printf("venus_driver %s: %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures != 0;
		}
	}
	return argc >= 2;
}
