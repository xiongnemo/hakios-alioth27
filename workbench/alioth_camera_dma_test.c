/* The real dual-stream DMA owner with synthetic APPS registers and non-contiguous physical pages. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board/smmu.h"
typedef uintptr_t vm_offset_t;
#define PAGE_SIZE               16384u
#define PAGE_MASK               (PAGE_SIZE - 1)
#define round_page(b)           (((b) + PAGE_MASK) & ~(uint64_t)PAGE_MASK)
#define RING                    3
#define FRAME_ADDRESSES         0x40000000ull
#define PLACE_SPARE             (256u << 10)
#define CAM_PTE                 (3ull | 1ull << 6 | 2ull << 8 | 1ull << 10 | 1ull << 11)
#define SMMU_SCTLR_ON           (1u << 0 | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 8 | 1u << 12)
#define SMMU_PHYS               0x15000000ul
#define KMA_KOBJECT             1
#define KMA_ZERO                2
#define KMA_DATA                4
#define VM_KERN_MEMORY_IOKIT    0
#define KERN_SUCCESS            0
#define say(...)                ((void)0)
#define CB(n)                   (SMMU_PHYS + 0x80000 + 4096 * (n))
#define BANK                    CB(4)
#define CFG                     (SMMU_PHYS + 4096)
#define CELL(a)                 registers[((a) - SMMU_PHYS) / 4]

static uint64_t frames_bytes, ring_place_bytes, ring_tables_bytes;
static uint32_t ring_frame_bytes, smmu_context_n;
static vm_offset_t smmu, smmu_second, smmu_context, page_tables, frames;
static uint32_t registers[0x100000 / 4], saved[0x100000 / 4];
#define TABLE_BYTES (128 * 1024)
static uint8_t backing[TABLE_BYTES + PAGE_SIZE];
#define storage ((uint8_t *)round_page((uintptr_t)backing))
static int kernel_map, hakios_smmu_lock, depth;
static unsigned checks, failures, writes, syncs, delay, skips, flush, locks, reads;
static vm_offset_t fail_map, bad_pa;
static uint64_t pa_value;
static vm_offset_t change_at, reacquire_at, stuck_at;
static uint32_t changed_bits;
static unsigned reacquire;
static bool leaving, timeout, no_mem, refuse_fault;
#define CHECK(expr) do { checks++; if (!(expr)) { failures++; fprintf(stderr, "failed at line %u\n", (unsigned)__LINE__); } } while (0)

static void
lck_mtx_lock(int *lock)
{
	CHECK(lock == &hakios_smmu_lock && !depth && !leaving);
	depth++;
	locks++;
}

static void
lck_mtx_unlock(int *lock)
{
	CHECK(lock == &hakios_smmu_lock && depth == 1 && !leaving);
	depth--;
}

static vm_offset_t
ml_io_map(vm_offset_t addr, unsigned len)
{
	CHECK(depth && len == 4096 && addr >= SMMU_PHYS && addr <= CB(127));
	return addr == fail_map ? 0 : addr;
}

static int
kmem_alloc(int map, vm_offset_t *at, uint64_t size, int flags, int tag)
{
	CHECK(!map && !tag && !depth && flags == 7 && size == ring_tables_bytes && size <= TABLE_BYTES);
	if (no_mem || size > TABLE_BYTES) {
		return 1;
	}
	memset(storage, 0, size);
	*at = (vm_offset_t)storage;
	return 0;
}

static void
hakios_cache_flush(vm_offset_t addr, vm_offset_t end)
{
	CHECK(!writes && addr == (vm_offset_t)storage && end - addr == ring_tables_bytes);
	flush++;
}

static void
spin_us(unsigned us)
{
	CHECK(us == 10);
	delay++;
}

static uint64_t
kvtophys(vm_offset_t addr)
{
	if (addr == bad_pa) {
		return pa_value;
	}
	/* Consecutive 16K pages are deliberately not neighbours in RAM. */
	bool frame = addr >= frames && addr - frames < frames_bytes;
	vm_offset_t offset = frame ? addr - frames : addr - (vm_offset_t)storage;
	if (frame) {
		CHECK(offset % ring_place_bytes < ring_frame_bytes);
	} else {
		CHECK(offset < ring_tables_bytes);
	}
	CHECK(!(addr & 4095));
	return (frame ? 0x150000000ull : 0x240000000ull) + (offset / PAGE_SIZE) * 2 * PAGE_SIZE + (offset & PAGE_MASK);
}

static uint32_t
rd(vm_offset_t addr)
{
	if ((!depth && !leaving && addr != BANK + SMMU_CB_FSR) || addr < SMMU_PHYS || addr >= SMMU_PHYS + sizeof(registers)) {
		abort();
	}
	reads++;
	return CELL(addr);
}

static void
wr(vm_offset_t addr, uint32_t value)
{
	CHECK((depth || leaving) && flush == 1 && !(addr & 3));
	if (addr == BANK + SMMU_CB_TLBIASID) {
		CHECK(value == 4);
		return;
	}
	if (addr == BANK + SMMU_CB_TLBSYNC) {
		CHECK(value == 1 && !(CELL(BANK + SMMU_CB_SCTLR) & 1));
		CELL(BANK + SMMU_CB_TLBSTATUS) = timeout;
		syncs++;
		return;
	}
	if (addr == BANK + SMMU_CB_FSR) {
		if (!refuse_fault) {
			CELL(addr) &= ~value;
		}
		return;
	}
	CHECK((addr >= BANK && addr <= BANK + SMMU_CB_MAIR1) || addr == CFG + SMMU_CBAR(4) ||
	    addr == CFG + SMMU_CBA2R(4) || addr == SMMU_PHYS + SMMU_SMR(1) || addr == SMMU_PHYS + SMMU_SMR(3) ||
	    addr == SMMU_PHYS + SMMU_S2CR(1) || addr == SMMU_PHYS + SMMU_S2CR(3));
	if (addr >= BANK && addr != BANK + SMMU_CB_SCTLR) {
		CHECK(!(CELL(BANK + SMMU_CB_SCTLR) & 1));
	}
	if (addr == BANK + SMMU_CB_SCTLR && !(value & 1)) {
		CHECK(!(CELL(SMMU_PHYS + SMMU_SMR(1)) >> 31) && !(CELL(SMMU_PHYS + SMMU_SMR(3)) >> 31));
	}
	if (++writes == skips) {
		return;
	}
	if (addr == BANK + SMMU_CB_TCR2) {
		value |= 0x60;
	}
	if (addr == SMMU_PHYS + SMMU_S2CR(1) || addr == SMMU_PHYS + SMMU_S2CR(3)) {
		value &= ~0x300u; /* implementation-defined upper index bits, 16.5 checks the low eight */
	}
	if (addr == change_at) {
		value ^= changed_bits;
	}
	if (addr != stuck_at) {
		CELL(addr) = value;
	}
	if (addr == reacquire_at) {
		/* After the routes, SCTLR and TLB have already been restored. */
		if (!reacquire) {
			CELL(BANK + SMMU_CB_SCTLR) |= 1;
		} else {
			CELL(SMMU_PHYS + SMMU_S2CR(reacquire)) = 4;
			CELL(SMMU_PHYS + SMMU_SMR(reacquire)) |= 1u << 31;
		}
	}
}

#include "board/alioth_camera_dma.h"

static void
setup(void)
{
	CHECK(depth == 0);
	memset(&kona_dma, 0, sizeof(kona_dma));
	memset(registers, 0, sizeof(registers));
	smmu = smmu_second = smmu_context = page_tables = 0;
	smmu_context_n = 0;
	leaving = timeout = no_mem = refuse_fault = false;
	writes = reads = delay = skips = syncs = flush = locks = 0;
	fail_map = bad_pa = pa_value = 0;
	change_at = reacquire_at = stuck_at = changed_bits = reacquire = 0;
	frames = 0x40000000;
	ring_frame_bytes = 5008u * 3000u;
	ring_place_bytes = round_page(ring_frame_bytes) + PLACE_SPARE;
	frames_bytes = RING * ring_place_bytes;
	ring_tables_bytes = (2 + ((frames_bytes + 0x1fffff) >> 21)) * 4096;
	CELL(SMMU_PHYS + SMMU_SCR0) = 0x2e0406;
	CELL(SMMU_PHYS + SMMU_IDR0) = 6;
	CELL(SMMU_PHYS + SMMU_IDR1) = 6u << 28 | 5;
	for (unsigned i = 0; i < 6; i++) {
		CELL(SMMU_PHYS + SMMU_S2CR(i)) = 0x200ff;
		CELL(SMMU_PHYS + SMMU_SMR(i)) = i;
	}
	CELL(SMMU_PHYS + SMMU_SMR(0)) = 0x80000101;
	CELL(SMMU_PHYS + SMMU_S2CR(0)) = 0;
	CELL(SMMU_PHYS + SMMU_SMR(2)) = 0x80000103;
	CELL(SMMU_PHYS + SMMU_S2CR(2)) = 1;
	CELL(CB(2) + SMMU_CB_SCTLR) = 1;
	CELL(CB(3) + SMMU_CB_FSR) = 2;
	CELL(CFG + SMMU_CBAR(4)) = 0x20000;
	CELL(BANK + SMMU_CB_TCR2) = 0x60;
	CELL(BANK + SMMU_CB_TTBR1) = 0x420000;
	CELL(BANK + SMMU_CB_TTBR1 + 4) = 1;
	CELL(BANK + SMMU_CB_MAIR1) = 0x11111111;
	memcpy(saved, registers, sizeof(saved));
}

static void
restored(void)
{
	CHECK(kona_dma_down());
	CHECK(!depth && !kona_dma_fault(NULL) && !kona_dma.quarantine && !kona_dma.active && !kona_dma.taken);
	CHECK(!memcmp(saved, registers, sizeof(saved)));
	unsigned before = writes;
	CHECK(kona_dma_down() && writes == before);
}

static void
normal(void)
{
	setup();
	CHECK(kona_dma_up() && !depth && locks == 1 && writes == KONA_DMA_REGS && syncs == 1);
	CHECK(!kona_dma_up() && !kona_dma_fault(NULL));
	CHECK(smmu_context == BANK && smmu_context_n == 4);
	CHECK(CELL(SMMU_PHYS + SMMU_SMR(1)) == 0x84000800 && CELL(SMMU_PHYS + SMMU_SMR(3)) == 0x84000840);
	CHECK(CELL(SMMU_PHYS + SMMU_S2CR(1)) == 4 && CELL(SMMU_PHYS + SMMU_S2CR(3)) == 4);
	CHECK(CELL(BANK + SMMU_CB_TTBR0) == (uint32_t)kvtophys(page_tables));
	CHECK(CELL(BANK + SMMU_CB_TTBR0 + 4) == (4u << 16 | 2));
	CHECK(CELL(BANK + SMMU_CB_SCTLR) == SMMU_SCTLR_ON && CELL(BANK + SMMU_CB_TCR2) == 0x38071);
	CHECK(CELL(BANK + SMMU_CB_TCR) == SMMU_TCR_39_BITS && CELL(BANK + SMMU_CB_MAIR0) == SMMU_MAIR0);
	uint64_t *root = (uint64_t *)page_tables, *second = root + 512, *leaf = second + 512;
	for (unsigned i = 0; i < 512; i++) {
		CHECK(root[i] == (i == 1 ? (kvtophys(page_tables + 4096) | 3) : 0));
		CHECK(second[i] == ((2 + i) * 4096u < ring_tables_bytes ?
		    (kvtophys(page_tables + (2 + i) * 4096) | 3) : 0));
	}
	for (unsigned i = 0; i < (ring_tables_bytes - 8192) / 8; i++) {
		uint64_t addr = i * 4096ull;
		if (addr < frames_bytes && (addr % ring_place_bytes) < ring_frame_bytes) {
			CHECK(leaf[i] == (kvtophys(frames + addr) | CAM_PTE));
		} else {
			CHECK(leaf[i] == 0);
		}
	}
	CELL(BANK + SMMU_CB_FSR) = 0x402;
	CHECK(kona_dma_fault(NULL));
	/* Only W1C fault bits are the owner's. */
	saved[(BANK + SMMU_CB_FSR - SMMU_PHYS) / 4] = 0x400;
	restored();
	CHECK(syncs == 2 && locks == 2);
	setup();
	CHECK(kona_dma_up());
	leaving = true;
	restored();
	CHECK(locks == 1);
}

static void
refused(void)
{
	CHECK(!kona_dma_up() && !depth && !writes);
	/* Somebody took the slot after refusal. A cleanup must not restore over them. */
	CELL(SMMU_PHYS + SMMU_SMR(1)) = 0x80000017;
	CHECK(kona_dma_down() && !writes && !depth && CELL(SMMU_PHYS + SMMU_SMR(1)) == 0x80000017);
}

static void
preflight(void)
{
	setup(); leaving = true; refused();
	setup(); no_mem = true; refused(); CHECK(kona_dma.no_tables);
	setup(); frames++; refused(); CHECK(!kona_dma.no_tables);
	setup(); frames_bytes--; refused();
	setup(); ring_frame_bytes = 0; refused();
	setup(); ring_tables_bytes--; refused();
	setup(); ring_place_bytes += 4096; refused();
	setup(); bad_pa = frames + ring_place_bytes; refused();
	setup(); bad_pa = frames; pa_value = 1ull << 36; refused();
	setup(); bad_pa = (vm_offset_t)storage; pa_value = 0x1001; refused();
	setup(); bad_pa = (vm_offset_t)storage + 8192; refused();
	setup(); fail_map = SMMU_PHYS; refused();
	setup(); fail_map = CFG; refused();
	setup(); CELL(SMMU_PHYS + SMMU_IDR0) = 3; refused();
	setup(); CELL(SMMU_PHYS + SMMU_IDR1) = 6u << 28 | 129; refused();
	setup(); CELL(SMMU_PHYS + SMMU_SCR0) |= 1; refused();
	setup(); CELL(SMMU_PHYS + SMMU_SCR0) |= 8; refused();
	setup(); CELL(BANK + SMMU_CB_SCTLR) = 1; refused();
	setup(); CELL(BANK + SMMU_CB_FSR) = 0x2; refused();
	setup(); CELL(BANK + SMMU_CB_TLBSTATUS) = 1; refused();
	for (unsigned i = 0; i < 4; i++) {
		setup();
		CELL(SMMU_PHYS + SMMU_SMR(5)) = 0x80000800 | (i & 1 ? 0x40 : 0) | (i & 2 ? 0x400 : 0);
		refused();
	}
	setup(); CELL(SMMU_PHYS + SMMU_SMR(5)) = 0x87ff0801; refused();
}

static void
quarantined(void)
{
	unsigned before = writes, old_reads = reads;
	CHECK(!depth && !kona_dma_down() && !kona_dma_up() && kona_dma.quarantine);
	CHECK(writes == before && reads == old_reads && page_tables);
}

static void
attributes(void)
{
	static const struct {
		unsigned step;
		uint32_t prior, diff;
		bool allow;
	} cases[] = {
		{ KONA_DMA_ATTR, 0x00f0ff12, 0x00f0ff00, true }, /* stage 2 */
		{ KONA_DMA_ATTR, 0x00f2ff00, 0x00f0ff00, true }, /* stage 2 fault */
		{ KONA_DMA_ATTR, 0x00f31234, 0x00f00000, true }, /* nested */
		{ KONA_DMA_ATTR2, 0xfffc, 0xfffc, true },
		{ KONA_DMA_ATTR, 0x20000, 0x20000, false }, /* lost TYPE */
		{ KONA_DMA_ATTR, 0x10001, 1, false }, /* lost VMID */
		{ KONA_DMA_ATTR, 0xff01, 0xff01, false }, /* reserved + VMID */
		{ KONA_DMA_ATTR, 0x30112, 0x100, false }, /* nested CBNDX */
		{ KONA_DMA_ATTR, 0x1f300, 0xf300, false }, /* bypass attributes */
		{ KONA_DMA_ATTR, 0x310000, 0x300000, false }, /* RACFG */
		{ KONA_DMA_ATTR, 0x1000000, 0x1000000, false }, /* interrupt index */
		{ KONA_DMA_ATTR2, 0x10000, 0x10000, false }, /* VMID16 */
		{ KONA_DMA_ATTR2, 2, 2, false }, /* MONC */
		{ KONA_DMA_ATTR2, 1, 1, false }, /* VA64 */
		{ KONA_DMA_TCR, 0x1000, 0x1000, false }, /* no masking other steps */
	};
	for (unsigned n = 0; n < sizeof(cases) / sizeof(cases[0]); n++) {
		setup();
		vm_offset_t addr = cases[n].step == KONA_DMA_ATTR ? CFG + SMMU_CBAR(4) :
		    cases[n].step == KONA_DMA_ATTR2 ? CFG + SMMU_CBA2R(4) : BANK + SMMU_CB_TCR;
		CELL(addr) = cases[n].prior;
		CHECK(kona_dma_up());
		change_at = addr;
		changed_bits = cases[n].diff;
		CHECK(kona_dma_down() == cases[n].allow);
		CHECK(CELL(addr) == (cases[n].prior ^ cases[n].diff));
		if (cases[n].allow) {
			CHECK(!kona_dma.quarantine && !kona_dma.taken && !kona_dma.active && writes == 2 * KONA_DMA_REGS);
		} else {
			quarantined();
		}
	}
	/* Recheck before each attribute, including in the lockless exit path.
	 * 0 re-enables M, 1 and 3 are ours, 5 is another stream to the same bank. */
	static const unsigned routes[] = { 0, 1, 3, 5 };
	for (unsigned i = KONA_DMA_ATTR2; i <= KONA_DMA_ATTR; i++) {
		for (unsigned j = 0; j < sizeof(routes) / sizeof(routes[0]); j++) {
			setup();
			CHECK(kona_dma_up());
			leaving = j & 1;
			reacquire = routes[j];
			reacquire_at = kona_dma.reg[i + 1].addr;
			CHECK(!kona_dma_down() && kona_dma.taken == i + 1);
			CHECK(writes == 2 * KONA_DMA_REGS - i - 1);
			quarantined();
		}
	}
}

/* A register that keeps our value when the old one is written back. The two attributes of a bank that is off may, and the
 * camera opens again after it. A route, a match, the enable bit or a table register may not. */
static void
stuck(void)
{
	for (unsigned i = 0; i < KONA_DMA_REGS; i++) {
		bool attr = i == KONA_DMA_ATTR || i == KONA_DMA_ATTR2;
		setup();
		CHECK(kona_dma_up());
		vm_offset_t addr = kona_dma.reg[i].addr;
		uint32_t ours = CELL(addr);
		if (ours == kona_dma.reg[i].prior) {
			continue;
		}
		stuck_at = addr;
		CHECK(kona_dma_down() == attr);
		CHECK(CELL(addr) == ours);
		if (!attr) {
			quarantined();
			continue;
		}
		CHECK(!kona_dma.quarantine && !kona_dma.taken && !kona_dma.active);
		for (unsigned again = 0; again < 2; again++) {
			page_tables = 0; /* the driver's own close gives them back */
			writes = flush = 0;
			CHECK(kona_dma_up() && kona_dma.reg[i].prior == ours);
			CHECK(kona_dma_down() && !kona_dma.quarantine && !kona_dma.taken && !kona_dma.active);
		}
		/* the same register, the bank taken by somebody meanwhile: still refused */
		setup();
		CHECK(kona_dma_up());
		stuck_at = addr;
		reacquire = 5;
		reacquire_at = kona_dma.reg[i + 1].addr;
		CHECK(!kona_dma_down());
		quarantined();
	}
}

static void
rollback(void)
{
	/* Lose each ordinary MMIO write once, including the second stream's
	 * enable. The originals are all distinct from the programmed values. */
	for (unsigned i = 1; i <= KONA_DMA_REGS; i++) {
		setup();
		skips = i;
		CHECK(!kona_dma_up());
		CHECK(!memcmp(saved, registers, sizeof(saved)) && !depth);
		restored();
	}
	for (unsigned i = 1; i <= KONA_DMA_REGS; i++) {
		setup();
		CHECK(kona_dma_up());
		skips = writes + i;
		/* the last two are the bank's attributes: a bank that is off may keep ours (stuck) */
		bool attr = KONA_DMA_REGS - i <= KONA_DMA_ATTR;
		CHECK(kona_dma_down() == attr);
		if (attr) {
			CHECK(!kona_dma.quarantine && !kona_dma.taken && !kona_dma.active);
		} else {
			quarantined();
		}
	}
	for (unsigned i = 0; i < KONA_DMA_REGS; i++) {
		setup();
		CHECK(kona_dma_up());
		CELL(kona_dma.reg[i].addr) ^= 1;
		CHECK(!kona_dma_down() && writes == KONA_DMA_REGS);
		quarantined();
	}
	setup();
	CHECK(kona_dma_up());
	CELL(SMMU_PHYS + SMMU_SMR(5)) = 0x80000781;
	CELL(SMMU_PHYS + SMMU_S2CR(5)) = 4;
	CHECK(!kona_dma_down() && writes == KONA_DMA_REGS);
	quarantined();
	setup(); timeout = true;
	CHECK(!kona_dma_up() && delay == 1000);
	quarantined();
	setup(); CHECK(kona_dma_up());
	timeout = true;
	CHECK(!kona_dma_down() && delay == 1000);
	quarantined();
	setup(); CHECK(kona_dma_up());
	CELL(BANK + SMMU_CB_FSR) = 0x2;
	refuse_fault = true;
	CHECK(!kona_dma_down());
	quarantined();
}

int
main(void)
{
	preflight();
	normal();
	rollback();
	attributes();
	stuck();
	printf("alioth_camera_dma_test: %u checks, %u failed\n", checks, failures);
	return failures != 0;
}
