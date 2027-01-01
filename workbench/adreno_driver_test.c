/*
 * The GPU's driver (drivers/board/adreno.c), compiled as it is, its pieces called one at a time
 * against a model of the registers they touch: the clock controllers' (a power switch that follows
 * its collapse bit, the frequency counter counting what is selected onto it), the SMMU's, the
 * GMU's message queues in memory of the test's, and the display interface's counters. The steps
 * as a whole, the GMU's firmware and the 3D core are not modelled; what is tested is the way back
 * (a panic's quiesce, the stop at the end of a run, the next kernel's stop of what an earlier one
 * left running) and the parts that read what the GPU block or a file hands them.
 *
 *   adreno_driver_test SCENARIO      one scenario a process: the driver keeps its state in statics
 */
#include <unistd.h>

#include "fakekernel.h"

extern char log_text[];

/* ---- the registers: every address a word, 0 until written; what writing some of them does ----------- */

#define REGS            8192
static struct {
	vm_offset_t address;
	uint32_t value;
	bool used;
} regs[REGS];

static uint32_t *
reg(vm_offset_t address)
{
	unsigned at = (unsigned)(address >> 2) % REGS;

	while (regs[at].used && regs[at].address != address) {
		at = (at + 1) % REGS;
	}
	if (!regs[at].used) {
		regs[at].used = true;
		regs[at].address = address;
		regs[at].value = 0;
	}
	return &regs[at].value;
}

/* every write, in order */
#define WRITES          8192
static struct {
	vm_offset_t address;
	uint32_t value;
} writes[WRITES];
static unsigned write_count;

/* the first write of `value` to `address` from write number `from` on; -1: none */
static int
written(vm_offset_t address, uint32_t value, unsigned from)
{
	for (unsigned i = from; i < write_count && i < WRITES; i++) {
		if (writes[i].address == address && writes[i].value == value) {
			return (int)i;
		}
	}
	return -1;
}

static unsigned
writes_to(vm_offset_t from, vm_offset_t to)
{
	unsigned n = 0;

	for (unsigned i = 0; i < write_count && i < WRITES; i++) {
		n += writes[i].address >= from && writes[i].address < to;
	}
	return n;
}

/* where the model's blocks are: the test's phone's SoC file, as blocks_of_board() takes them */
static void (*observe_write)(vm_offset_t, uint32_t);
static void (*observe_read)(vm_offset_t);
static bool watch_tsens;
static unsigned tsens_maps, tsens_reads, tsens_other;
static vm_offset_t tsens_map_fail;

#define GCC             0x00100000ul
#define GPUCC           0x03d90000ul
#define GMU             0x03d6a000ul
#define SMMU            0x03da0000ul
#define DISPCC          0x0af00000ul
#define INTF            0x0ae36000ul

static bool clock_runs[256];            /* which of the GPU clock controller's debug selections has a running clock */
static bool frames_run;                 /* the display interface's frame counter moves between any two reads */
static unsigned frame_reads;
#define CMD_INTF 0x0ae6b800ul
static unsigned cmd_reads, cc_reads, cmd_frames;
static uint64_t cmd_us;
static bool cmd_model, cmd_stuck, cmd_lose_clock;
static uint32_t cmd_high_hz;

uint32_t
hakios_test_rd(vm_offset_t address)
{
	if (observe_read) {
		observe_read(address);
	}
	if (address >= 0x0ae00000 && address < DISPCC) {
		cmd_reads++;
	}
	if (address >= DISPCC && address < DISPCC + 0x4000) {
		cc_reads++;
	}
	if (address == CMD_INTF + 0xac) {
		return (cmd_frames++ & 1) ? 20 : 0xfffffff6u;
	}
	if (address == CMD_INTF + 0x298) {
		uint32_t hi = (uint32_t)(cmd_us * cmd_high_hz / 1000000) + 0xfff6u;
		uint32_t lo = cmd_stuck ? 1500 : (uint32_t)(cmd_us * 60 % 1000000) * 2400 / 1000000;
		return (hi << 16) | lo;
	}
	if (address == INTF + 0xac) {           /* INTF_FRAME_COUNT */
		frame_reads++;
		if (frames_run && frame_reads < 100000) {
			(*reg(address))++;
		}
	}
	if (watch_tsens) {
		tsens_reads++;
		tsens_other += address != 0x0c2630dc && address != 0x0c2650c0;
	}
	return *reg(address);
}

void
hakios_test_wr(vm_offset_t address, uint32_t value)
{
	if (write_count < WRITES) {
		writes[write_count].address = address;
		writes[write_count].value = value;
	}
	write_count++;
	/* a power switch (CX, GX): on while its collapse bit is clear, at once */
	if (address == GPUCC + 0x106c || address == GPUCC + 0x100c) {
		value = value & 1 ? value & ~(1u << 31) : value | 1u << 31;
	}
	/* the frequency counter: started, it is done at once with a count of the ticks it ran for, 10 a tick of a clock that runs */
	if (address == GCC + 0x62038 && (value & 1u << 20)) {
		uint32_t select = *reg(GPUCC + 0x1568) & 0xff;

		*reg(GCC + 0x6203c) = 1u << 25 | (clock_runs[select] ? (value & 0xfffff) * 10 : 0);
	}
	*reg(address) = value;
	if (observe_write) {
		observe_write(address, value);
	}
}

/* ---- what the driver has of the kernel and the rest of the system --------------------------------------- */

vm_offset_t
ml_io_map(vm_offset_t phys, vm_size_t size)
{
	if (watch_tsens) {
		tsens_maps++;
		tsens_other += (phys != 0x0c263000 && phys != 0x0c265000) || size != 0x100;
		if (phys == tsens_map_fail) {
			return 0;
		}
	}
	return phys;
}
vm_offset_t ml_io_map_wcomb(vm_offset_t phys, vm_size_t size __unused) { return phys; }
uint64_t kvtophys(vm_offset_t va) { return va; }

/* The fake GPU maps test memory. Its unmanaged-page diagnostic uses XNU's 16 KiB page numbers. */
typedef unsigned int ppnum_t;
#define PAGE_SHIFT 14
_Static_assert((1u << PAGE_SHIFT) == PAGE_SIZE, "fake page size");
boolean_t pmap_valid_page(ppnum_t pn) { (void)pn; return 1; }
void loader_return(void) {}
void MiniIOMobileFramebufferShow(const uint8_t *pixels __unused, uint32_t width __unused, uint32_t height __unused,
    uint32_t row_bytes __unused) {}
bool HakiosGPUStart(void) { return false; }
void HakiosGPUStop(void) {}
/* what the GPU's user clients hold, from BoardGPU.cpp (for the log at a fault): none here */
int hakios_gpu_memory_report(char *out, size_t room) { if (room > 0) { out[0] = 0; } return 0; }
static char clock_line[192];
void
hakios_tl(const char *format, ...)
{
	va_list args;
	va_start(args, format);
	vsnprintf(clock_line, sizeof(clock_line), format, args);
	va_end(args);
}

/* the small image's files: none, unless a scenario puts one there */
static const uint8_t *image_data;
static uint64_t image_size;

const uint8_t *
hakios_image_file(const char *dir __unused, const char *name __unused, uint64_t *size, int *disk_out)
{
	*disk_out = 1;
	*size = image_size;
	return image_data;
}

/* allocations of the kernel's memory, of which the one numbered fail_allocation (from 1) is refused */
static unsigned allocations, fail_allocation;

int
kmem_alloc(void *map, vm_offset_t *address, vm_size_t size, int flags, int tag)
{
	if (++allocations == fail_allocation) {
		return KERN_FAILURE;
	}
	return kmem_alloc_contig(map, address, size, PAGE_MASK, 0, 0, flags, tag);
}

/* TrustZone: no call is answered, and none is made on the host (an SMC there is not ours to make) */
#include "board/scm.h"
static unsigned scm_calls;
static int
test_scm_call(uint64_t function __unused, uint64_t arguments __unused, uint64_t first __unused, uint64_t second __unused,
    uint64_t third __unused, uint64_t *answer)
{
	scm_calls++;
	*answer = ~0ull;
	return -1;
}
#define hakios_scm_call test_scm_call

/*
 * Memory as the SMMU sees it: what this processor's cache held of a 4K page when it was last written
 * out (to_memory()). A page never written out holds, for the SMMU, whatever it held before.
 */
#include "board/cache.h"
#define SNAPSHOTS       64
static struct {
	vm_offset_t address;
	uint8_t bytes[4096];
} snapshots[SNAPSHOTS];
static unsigned snapshot_count;

static void
test_cache_flush(uintptr_t start, uintptr_t end)
{
	for (uintptr_t page = (start + 4095) & ~(uintptr_t)4095; page + 4096 <= end; page += 4096) {
		unsigned i;

		for (i = 0; i < snapshot_count && snapshots[i].address != page; i++) {
		}
		if (i == SNAPSHOTS) {
			continue;
		}
		snapshot_count += i == snapshot_count;
		snapshots[i].address = page;
		memcpy(snapshots[i].bytes, (const void *)page, 4096);
	}
}
#define hakios_cache_flush test_cache_flush

static bool
in_memory(const void *table)
{
	for (unsigned i = 0; i < snapshot_count; i++) {
		if (snapshots[i].address == (vm_offset_t)table) {
			return memcmp(snapshots[i].bytes, table, 4096) == 0;
		}
	}
	return false;
}

#pragma GCC diagnostic ignored "-Wformat"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define KERNEL 1
#define HAKIOS_MMIO_TEST 1
#define get adreno_get
#define set adreno_set
#include "board/board.c"
#include "board/time.h"

/* Drive the half-second display sample and the HFI timeout replay with synthetic time. */
static unsigned cmd_oversleeps;
static uint64_t cmd_from;
static void
test_sleep_us(uint32_t us)
{
	if (!cmd_model) {
		sleep_us(us);
		return;
	}
	cmd_us += us;
	if (cmd_oversleeps && cmd_us - cmd_from >= 465000) {
		cmd_us += 34500;   /* the processor taken away over two refreshes at the end of the window */
		cmd_from = cmd_us;
		cmd_oversleeps--;
	}
	if (cmd_lose_clock && cmd_us >= 100000) {
		*reg(GCC + 0xb00c) = 1u << 31;
	}
}
#define now_us() (cmd_model ? cmd_us : now_us())
/* A counter polling delay advances the same simulated clock as now_us. */
#define spin_us(us) do { if (cmd_model) cmd_us += (us); else spin_us(us); } while (0)
#define sleep_us test_sleep_us

/* The optional array of table descriptors, separately from the pages that hold the hardware tables. */
static unsigned index_allocations;
static bool refuse_index;
#undef kalloc_type
#define kalloc_type(type, count, flags) (index_allocations++, refuse_index ? NULL : (type *)calloc((count), sizeof(type)))
#include "board/adreno.c"

/* The read-only probe may never acquire an RPMh vote. */
void hakios_rpmh_lock(void) { abort(); }
void hakios_rpmh_unlock(void) { abort(); }
#undef spin_us
#undef sleep_us
#undef now_us
#undef get
#undef set

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

/* the test's phone with a GPU: its blocks where its SoC file has them, nothing said aloud waited for */
static void
phone(void)
{
	board = "phone-video";
	fake_delay_divisor = 100;
	gpu_profile = adreno_profile_for_board();
	CHECK(gpu_profile != NULL && blocks_of_board(), "the test's phone has a GPU and says where its blocks are");
	CHECK(gcc.phys == GCC && gpucc.phys == GPUCC && gmu.phys == GMU && smmu.phys == SMMU,
	    "the model is where the phone's SoC file puts the blocks");
	pause_ms = 0;
	*reg(GCC + GCC_GPU_CFG_AHB_CBCR) = CBCR_ENABLE;         /* (step 3: the clock controller's registers answer) */
	*reg(SMMU + SMMU_IDR0) = 16;                            /* 16 stream match registers */
	*reg(SMMU + SMMU_IDR1) = 3u << 28 | 7;                  /* 16 pages of 4K before the contexts, 7 contexts */
}

/* ---- scenarios ---------------------------------------------------------------------------------- */

/*
 * A panic's quiesce with the core's second stream sent through context 0 (adreno_stream1=1, the
 * default): that stream is sent to fault too, before context 0 stops translating
 */
static void
quiesce_second_stream(void)
{
	phone();
	need(&smmu);
	smmu_page = 0x1000;
	smmu_pages = 16;
	core_space_is_on = second_stream_is_on = true;
	*reg(SMMU + SMMU_SMR(CORE_MATCH)) = SMMU_SMR_VALID | SMMU_STREAM_MASK << 16 | CORE_STREAM;
	*reg(SMMU + SMMU_SMR(SECOND_MATCH)) = SMMU_SMR_VALID | SMMU_STREAM_MASK << 16 | 1;
	*reg(SMMU + SMMU_S2CR(SECOND_MATCH)) = core_space.context;
	*reg(SMMU + smmu_context(&core_space) + SMMU_CB_SCTLR) = SMMU_SCTLR_ON | core_space.control;
	hakios_adreno_quiesce();

	int smr = written(SMMU + SMMU_SMR(SECOND_MATCH), 0, 0), s2cr = written(SMMU + SMMU_S2CR(SECOND_MATCH), SMMU_S2CR_FAULT, 0);
	int sctlr = written(SMMU + smmu_context(&core_space) + SMMU_CB_SCTLR, 0, 0);

	CHECK(*reg(SMMU + SMMU_SMR(SECOND_MATCH)) == 0 && *reg(SMMU + SMMU_S2CR(SECOND_MATCH)) == SMMU_S2CR_FAULT,
	    "the second stream matches nothing and faults: smr %#x, s2cr %#x", *reg(SMMU + SMMU_SMR(SECOND_MATCH)),
	    *reg(SMMU + SMMU_S2CR(SECOND_MATCH)));
	CHECK(sctlr >= 0 && smr >= 0 && s2cr >= 0 && smr < sctlr && s2cr < sctlr,
	    "before context 0's translation is off (writes %d, %d; sctlr %d)", smr, s2cr, sctlr);
	CHECK(*reg(SMMU + SMMU_SMR(CORE_MATCH)) == 0 && *reg(SMMU + SMMU_S2CR(CORE_MATCH)) == SMMU_S2CR_FAULT,
	    "and the core's own stream as before");
}

/* every table the SMMU can reach from the root is in memory as it is here, or is marked to go there with the next commit */
static unsigned
tables_not_in_memory(const struct gpu_space *space)
{
	unsigned missing = 0;

	for (uint32_t i = 0; i < space->table_count; i++) {
		const uint64_t *table = space->tables[i].table;
		bool reachable = table == space->root;

		for (uint32_t j = 0; j < space->table_count && !reachable; j++) {
			if (j != i && space->tables[j].table != NULL) {
				for (unsigned e = 0; e < 512; e++) {
					if ((space->tables[j].table[e] & 1) && (space->tables[j].table[e] & PTE_ADDRESS) == space->tables[i].phys) {
						reachable = true;
					}
				}
			}
		}
		if (reachable && !space->tables[i].changed && !in_memory(table)) {
			fprintf(stderr, "table %u (%p) is reached and neither in memory nor marked changed\n", i, (const void *)table);
			missing++;
		}
	}
	return missing;
}

/*
 * A mapping whose table at the last level cannot be made, after the one above it has been made and
 * linked into the root: that table, empty here, is not empty in memory until it is written out
 */
static void
map_fails_between_levels(void)
{
	static struct gpu_space space = { .name = "the test's", .context = 0 };

	phone();
	/* a page of the kernel's holds four tables: the root and two below it for the first page mapped, one more for the next */
	CHECK(space_map(&space, 0x01000000, 0x80000000, PTE_CORE), "the first page is mapped");
	CHECK(space.table_count == 3 && allocations == 1, "with three tables of one page (%u, %u)", space.table_count, allocations);
	space_commit(&space);
	CHECK(tables_not_in_memory(&space) == 0, "all three in memory");
	fail_allocation = 2;
	CHECK(!space_map(&space, 0x40000000, 0x80001000, PTE_CORE), "a page a gigabyte on is not, there being no memory");
	CHECK(space.table_count == 4, "a table below the root was made before (%u)", space.table_count);
	CHECK(tables_not_in_memory(&space) == 0, "what the SMMU can reach is in memory or goes there with the next commit");
	space_commit(&space);
	CHECK(tables_not_in_memory(&space) == 0 && in_memory(space.tables[3].table), "and after that commit, in memory");
}

/* Only the tables are allocated. Map the same fake page once per 2 MB of GPU addresses. */
static void
map_table_limit(void)
{
	uint64_t at = GPU_ADDRESSES_START;
	char reason[80], expected[80];

	phone();
	core_table_setup();
	CHECK(index_allocations == 0, "without the argument there is no extra allocation");
	while (core_space.table_count < SPACE_TABLES && at < GPU_ADDRESSES_START + GPU_ADDRESSES_SIZE) {
		if (!hakios_gpu_map(at, 0x80000000, false)) {
			break;
		}
		at += 2u << 20;
	}
	CHECK(core_space.table_count == SPACE_TABLES, "all tables in use (%u)", core_space.table_count);
	CHECK(!hakios_gpu_map(at, 0x80000000, false), "a new table is refused");
	hakios_gpu_map_reason(reason, sizeof(reason), false);
	snprintf(expected, sizeof(expected), "why=table-limit tables=%u/%u table_kr=0", SPACE_TABLES, SPACE_TABLES);
	CHECK(!strcmp(reason, expected), "table cap: %s", reason);
	CHECK(hakios_gpu_map(GPU_ADDRESSES_START + 4096, 0x80001000, false), "an existing table still works");
}

static void
map_full_tables(void)
{
	const uint64_t leaf = 2u << 20, end = GPU_ADDRESSES_START + GPU_ADDRESSES_SIZE;
	char reason[80];

	phone();
	boot_args = "gpu_full_tables=1";
	core_table_setup();
	CHECK(index_allocations == 1 && allocations == 0, "only the index, no tables yet");
	CHECK(core_space.table_limit == CORE_FULL_TABLES, "extended cap");
	CHECK(hakios_gpu_map(CORE_RING_ADDRESS, 0x80000000, false) &&
	    hakios_gpu_map(CORE_SQE_ADDRESS, 0x80000000, true) &&
	    hakios_gpu_map(CORE_SCRATCH_ADDRESS, 0x80000000, false), "the startup blocks fit");
	CHECK(core_space.table_count == 4, "root, level 2, two leaves");
	fail_allocation = SPACE_TABLES / (PAGE_SIZE / 4096) + 1;
	for (uint64_t at = GPU_ADDRESSES_START; at < end; at += leaf) {
		if (core_space.table_count == SPACE_TABLES) {
			CHECK(!hakios_gpu_map(at, 0x80000000, false), "the injected allocation failure blocks growth");
			hakios_gpu_map_reason(reason, sizeof(reason), false);
			CHECK(strstr(reason, "why=table-alloc tables=1024/1804 ") == reason, "the actual limit: %s", reason);
		}
		CHECK(hakios_gpu_map(at, 0x80000000, false), "a page per client leaf");
	}
	CHECK(core_space.table_count == 1799 && allocations > fail_allocation, "all client leaves and one retry");
	for (uint64_t at = 0; at < TARGET_ROW * TARGET_HEIGHT; at += leaf) {
		CHECK(hakios_gpu_map(CORE_TARGET_ADDRESS + at, 0x80000000, false), "step 22's optional frame fits");
	}
	CHECK(core_space.table_count == CORE_FULL_TABLES, "the whole range uses %u tables", core_space.table_count);
	CHECK(!hakios_gpu_map(end, 0x80000000, false), "no growth beyond the bound");
	hakios_gpu_map_reason(reason, sizeof(reason), false);
	CHECK(!strcmp(reason, "why=table-limit tables=1804/1804 table_kr=0"), "the extended cap: %s", reason);
	hakios_gpu_mapped();
	snapshot_count = 0;
	CHECK(hakios_gpu_map(end - 4096, 0x80001000, true), "the final page in an existing table");
	uint64_t *last = core_space.last_table;
	hakios_gpu_mapped();
	CHECK((last[511] & PTE_ADDRESS) == 0x80001000 && (last[511] & PTE_READ_ONLY) && in_memory(last),
	    "a page beyond the old cap reached memory read-only");
	CHECK(hakios_gpu_unmap(end - 4096, 4096) && last[511] == 0 && in_memory(last), "and so did its unmap");
	CHECK(hakios_gpu_map(end - 4096, 0x80002000, false) && core_space.last_table == last &&
	    !(last[511] & PTE_READ_ONLY) && core_space.table_count == CORE_FULL_TABLES, "the leaf was reused");
	core_table_setup();
	CHECK(index_allocations == 1, "no replacement index while live");
	CHECK(space_new_table(&gmu_space) && space_new_table(&second_space) &&
	    gmu_space.table_limit == SPACE_TABLES && second_space.table_limit == SPACE_TABLES, "other limits are unchanged");
}

static void
map_full_fallback(void)
{
	phone();
	boot_args = "gpu_full_tables=0";
	core_table_setup();
	boot_args = "gpu_full_tables=2";
	core_table_setup();
	CHECK(index_allocations == 0, "off or unknown values leave the original index alone");
	boot_args = "gpu_full_tables=1";
	refuse_index = true;
	core_table_setup();
	CHECK(index_allocations == 1 && hakios_gpu_map(0, 0x80000000, false), "a failed index allocation still allows maps");
	refuse_index = false;
	core_table_setup();
	CHECK(index_allocations == 1 && core_space.tables == core_space.original &&
	    core_space.table_limit == SPACE_TABLES, "the original index and limit remain");
}

static struct hakios_board sensor_board = {
	.name = "alioth", .soc = "sm8250", .features = HAKIOS_HAS_GPU_A660, .gpu = { .chip_id = 0x06050002 },
	.adreno = { .tsens_tm = { 0x0c263000, 0x0c265000 } },
};

/* The phone's active GPU at the end of step 18. Read back all four
 * banks, including a disagreement invisible at the broadcast address. */
static void
llc_setup(void)
{
	board = "alioth";
	gpu_profile = adreno_profile_for_board();
	CHECK(gpu_profile && blocks_of_board(), "alioth GPU fixture");
	smmu.base = smmu.phys;
	gbif.base = gbif.phys;
	smmu_pages = 8;
	smmu_page = 4096;
	core_is_on = core_space_is_on = core_takes_stream1 = true;
	*reg(0x03da8030) = SMMU_TCR_39_BITS;
	*reg(0x03da8038) = SMMU_MAIR0;
	*reg(0x03da8000) = 0x127;
	*reg(0x09630000) = 0x02000000;
	for (unsigned i = 0; i < 4; i++) {
		vm_offset_t b = 0x9200000 + 0x80000 * i;
		*reg(b + 0x3000c) = 4u << 28;
		*reg(b + 0xb004) = *reg(b + 0xc004) = 2;
	}
	boot_args = "gpu_llc_probe=1";
}

static void
llc_off(void)
{
	llc_setup();
	boot_args = "";
	kll_probe();
	boot_args = "gpu_llc_probe=2";
	kll_probe();
	boot_args = "gpu_llc_probe=1";
	core_is_on = false;
	kll_probe();
	core_is_on = true;
	gbif.phys += 4;
	kll_probe();
	CHECK(!kll_bank[0] && !kll_bc && !write_count, "no speculative mappings or writes");
}

static void
llc_probe(void)
{
	llc_setup();
	*reg(0x03d0f008) = 0x12345678;
	kll_probe();
	CHECK(logged("read-only gbif=0/0x12345678 cb0 tcr=0x803519 mair=0xf404ff44/0") &&
	    logged("bank=3 ctrl=0/0 state=2/2") && logged("uniform=1 inactive=1") && !write_count, "snapshot: %s", log_text);
}

static void
llc_mixed(void)
{
	llc_setup();
	*reg(0x938c004) = 1;
	*reg(0x92a1058) = 0xfff0000;
	kll_probe();
	CHECK(logged("uniform=0 inactive=0") && logged("bank=3 ctrl=0/0 state=2/1") && !write_count, "mixed state");
}

static void
llc_geometry(void)
{
	llc_setup();
	*reg(0x923000c) = 2u << 28;
	kll_probe();
	CHECK(!kll_bank[1] && logged("probe refused") && !write_count, "stop at bank zero");
}

/* Model the broadcast port and a per-bank activation ACK, independently
 * of the driver's tables. No test relies on broadcast status being an OR. */
enum cache_fault { K_OK, K_ATTR, K_ACT, K_ROUTE, K_DRAIN, K_DEACT, K_LATE, K_RESTORE, K_DIS, K_DIS_BACK };
static enum cache_fault cache_fault;

static void
llc_write(vm_offset_t addr, uint32_t value)
{
	if (addr == 0x03d0f008 && cache_fault == K_ROUTE) *reg(addr) = 0xa0000000;
	if (addr == 0x03d0f008 && cache_fault == K_RESTORE && value == 0xa0000000) *reg(addr) = 0xa0c6318c;
	if (addr == 0x03d0f114) *reg(addr + 4) = cache_fault == K_DRAIN ? 1 :
	    (cache_fault == K_LATE && value == 1 ? 0 : (value ? 3 : 0));
	if (addr < 0x09600000 || addr >= 0x09650000) return;
	unsigned off = addr - 0x09600000;
	for (unsigned i = 0; i < 4; i++) {
		unsigned a = 0x9200000 + 0x80000 * i + off;
		if (off == 0x21f00 && i == 2 &&
		    ((cache_fault == K_DIS && value == 0xffffe7ff) || (cache_fault == K_DIS_BACK && value == 0xffffffff))) continue;
		if (cache_fault == K_ATTR && i == 2 && off == 0x21064 && value) continue;
		*reg(a) = value;
		if ((off == 0xb000 || off == 0xc000) && (value & 1)) {
			if (cache_fault == K_ACT && off == 0xc000 && i == 3 && value == 3) continue;
			if (cache_fault == K_DEACT && i == 0 && value == 5) continue;
			*reg(a + 4) = value == 3 ? 1 : 2;
		}
	}
}

static void
llc_prepare(enum cache_fault fault)
{
	llc_setup();
	boot_args = "gpu_llc=1";
	kll_mair = kll_requested();
	*reg(0x03da803c) = 0xe4;
	*reg(0x03d0f008) = 0xa0000000;
	cache_fault = fault;
	observe_write = llc_write;
	for (unsigned i = 0; i < 4; i++) {
		*reg(0x9221f20 + 0x80000*i) = 0x80;
		*reg(0x9221f04 + 0x80000*i) = 0x04;
	}
}

static void
llc_restored(void)
{
	CHECK(!kll.changed && !kll.online && !kll.poisoned && *reg(0x03d0f008) == 0xa0000000, "restored route and ownership");
	for (unsigned i = 0; i < 4; i++) {
		unsigned b = 0x9200000 + i * 0x80000;
		CHECK(*reg(b + 0xb000) == 0 && *reg(b + 0xc000) == 0 && *reg(b + 0xb004) == 2 && *reg(b + 0xc004) == 2,
		    "bank %u back to idle", i);
		CHECK(!*reg(b + 0x21058) && !*reg(b + 0x2105c) && !*reg(b + 0x21060) && !*reg(b + 0x21064) &&
		    *reg(b + 0x21f04) == 4 && *reg(b + 0x21f20) == 0x80, "bank %u exact restoration", i);
	}
	CHECK(!writes_to(0x03d0f000, 0x03d0f007) && !writes_to(0x03d9e000, 0x03d9e100), "no CX or CNTL0 writes");
}

static void
llc_policy(void)
{
	llc_prepare(K_OK);
	const char *off[] = { "", "gpu_llc=2", "gpu_llc=1 gpu_llc_probe=1", "gpu_llc=1 gpu_recover=1",
	    "gpu_llc=1 gpu_cached=1", "gpu_llc=1 llcc=2", "gpu_llc=1 adreno_protect=0",
	    "gpu_llc=1 adreno_dirty=1", "gpu_llc=1 adreno_blind=1" };
	for (unsigned i = 0; i < sizeof(off)/sizeof(*off); i++) {
		boot_args = off[i];
		CHECK(!kll_requested(), "disabled for %s", off[i]);
	}
	*reg(0x03da803c) = 0;
	CHECK(!kll_start(), "no NWA attribute");
	*reg(0x03da803c) = 0xe4;
	*reg(0x03d0f008) |= 3;
	CHECK(!kll_start(), "another route");
	*reg(0x03d0f008) = 0;
	*reg(0x928b004) = 1;
	CHECK(!kll_start(), "mixed bank status");
	for (unsigned i = 0; i < 4; i++) *reg(0x920b004 + i*0x80000) = 1;
	CHECK(!kll_start(), "all active");
	for (unsigned i = 0; i < 4; i++) {
		*reg(0x920b004 + i*0x80000) = 2;
		*reg(0x922105c + i*0x80000) = 0x08000018;
	}
	CHECK(!kll_start() && !write_count, "incompatible slice geometry, no writes");
}

static void
llc_owned(void)
{
	llc_prepare(K_OK);
	CHECK(kll_start() && kll.online && *reg(0x03d0f008) == 0xa0c6318c, "five data IDs, high bits intact");
	CHECK(*reg(0x93a1058) == 0xfff0000 && *reg(0x93a105c) == 0x10000018 && *reg(0x93a1064) == 0x10000010 &&
	    *reg(0x93a1f04) == 0x1804 && *reg(0x93a1f20) == 0x1080, "Kona attributes, preserve unrelated bits");
	CHECK(written(0x0960b000, 3, 0) < written(0x0960c000, 3, 0) &&
	    written(0x0960c000, 3, 0) < written(0x03d0f008, 0xa0c6318c, 0), "activate before route");
	CHECK(!hakios_gpu_map_owned(CORE_RING_ADDRESS, 0x80000000, false), "no control page");
	CHECK(hakios_gpu_map_owned(GPU_ADDRESSES_START, 0x80000000, true) &&
	    hakios_gpu_map(GPU_ADDRESSES_START+4096, 0x80001000, false) &&
	    hakios_gpu_map_owned(GPU_ADDRESSES_START+8192, 0x80002000, false), "owned and imported mappings");
	uint64_t *pte = core_space.last_table;
	CHECK((pte[0] & (7u << 2)) == 16 && (pte[0] & PTE_READ_ONLY) && !(pte[1] & (7u << 2)) &&
	    (pte[2] & (7u << 2)) == 16 && !(pte[2] & PTE_READ_ONLY) && kll.pages == 2, "index 4 only on owned pages");
	CHECK(core_bus_halt(false), "drain");
	CHECK(written(0x03d0f008, 0xa0000000, 0) < written(0x0960c000, 5, 0) &&
	    written(0x0960c000, 5, 0) < written(0x0960b000, 5, 0) &&
	    written(0x0960b000, 5, 0) < written(0x03d0f114, 0, 0), "restore in reverse order under halt");
	llc_restored();
}

static void
llc_alias(void)
{
	llc_prepare(K_OK);
	CHECK(kll_start(), "online");
	uint64_t v = GPU_ADDRESSES_START, p = 0x80000000;
	CHECK(hakios_gpu_map_owned(v, p, false) && !hakios_gpu_map(v+4096, p, true) &&
	    !hakios_gpu_map_owned(v+4096, p, true), "no aliases of a private page");
	CHECK(hakios_gpu_unmap(v, 4096) && hakios_gpu_map(v, p, false) &&
	    hakios_gpu_map(v+4096, p, true), "same attribute after release");
	CHECK(!hakios_gpu_map_owned(v+8192, p, false) && hakios_gpu_unmap(v, 4096) &&
	    !hakios_gpu_map_owned(v+8192, p, false), "imports pinned to the last alias");
	CHECK(hakios_gpu_unmap(v+4096, 4096) && hakios_gpu_map_owned(v, p, false), "can reuse after both unmaps");
	refuse_index = true;
	CHECK(!hakios_gpu_map_owned(v+4096, p+0x2000000, false), "no tracking memory means no mapping");
	refuse_index = false;
	CHECK(hakios_gpu_map(v+4096, p+0x2000000, false) && !hakios_gpu_llc_quarantined(), "no stale tag");
	gpu_kept = true;
	*reg(SMMU + smmu_context(&core_space) + SMMU_CB_TLBSTATUS) = 1;
	CHECK(!hakios_gpu_unmap(v, 4096) && hakios_gpu_llc_quarantined() && logged("TLB sync failed, quarantine=1") &&
	    !hakios_gpu_map(v, p, false) && !hakios_gpu_map_owned(v, p+4096, true), "failed sync blocks new aliases");
}

static void
llc_late(void)
{
	llc_prepare(K_LATE);
	CHECK(kll_start() && !core_bus_halt(false) && kll.poisoned && written(0x0960c000, 5, 0) < 0,
	    "a late combined ACK does not certify the first halt");
}

static void
llc_restore_fault(void)
{
	llc_prepare(K_RESTORE);
	CHECK(kll_start() && !core_bus_halt(false) && kll.poisoned && kll.routed && written(0x0960c000, 5, 0) < 0,
	    "keep slices up if the route could not be returned");
}

static void
llc_quiesce(void)
{
	llc_prepare(K_OK);
	CHECK(kll_start(), "online");
	gpucc.base = GPUCC;
	gpu.base = gpu.phys;
	*reg(GPUCC + GPUCC_GX_GDSCR) = GDSC_POWER_ON;
	*reg(gpu.base + RBBM_GBIF_HALT_ACK) = 1;
	core_runs = true;
	hakios_adreno_quiesce();
	CHECK(logged("gpu-llc: cb0 off mair1=0") && !kll_mair && !*reg(0x03da803c), "confirmed context teardown");
	llc_restored();
}

/* Values from the read-only probe on alioth. Model per-bank loss of a
 * broadcast at both edges. All other clients must retain their bits. */
static void
llc_firmware(enum cache_fault fault)
{
	llc_prepare(fault);
	for (unsigned i = 0; i < 4; i++) {
		unsigned b = 0x9200000 + i * 0x80000;
		*reg(b + 0x21f00) = 0xffffffff;
		*reg(b + 0x21f04) = 0xffffdfff;
		*reg(b + 0x21f20) = 0x1800;
	}
}

static void
llc_firmware_restored(void)
{
	CHECK(!kll.changed && !kll.online && !kll.poisoned && *reg(0x03d0f008) == 0xa0000000, "route and ownership");
	for (unsigned i = 0; i < 4; i++) {
		unsigned b = 0x9200000 + i * 0x80000;
		CHECK(*reg(b + 0x21f00) == 0xffffffff && *reg(b + 0x21f04) == 0xffffdfff &&
		    *reg(b + 0x21f20) == 0x1800 && !*reg(b + 0xb000) && !*reg(b + 0xc000) &&
		    *reg(b + 0xb004) == 2 && *reg(b + 0xc004) == 2 && !*reg(b + 0x21058) &&
		    !*reg(b + 0x2105c) && !*reg(b + 0x21060) && !*reg(b + 0x21064), "bank %u fully restored", i);
	}
}

static void
llc_firmware_off(void)
{
	llc_firmware(K_OK);
	*reg(0x9221f00) = 0;
	CHECK(!kll_start() && !write_count, "no mixed banks");
	for (unsigned i = 0; i < 4; i++) *reg(0x9221f00 + 0x80000*i) = 0x1800;
	CHECK(!kll_start() && !write_count, "no arbitrary disabled allocations");
	llc_firmware(K_OK);
	CHECK(kll_start(), "all-ones reset state accepted");
	int clear = written(0x09621f00, 0xffffe7ff, 0);
	CHECK(clear >= 0 && clear < written(0x0960b000, 3, 0), "enable allocation before activation");
	for (unsigned i = 0; i < 4; i++) {
		unsigned b = 0x9200000 + i * 0x80000;
		CHECK(*reg(b + 0x21f00) == 0xffffe7ff && *reg(b + 0x21f04) == 0xffffdfff &&
		    *reg(b + 0x21f20) == 0x1000, "bank %u Kona settings", i);
	}
	gpucc.base = GPUCC;
	gpu.base = gpu.phys;
	*reg(GPUCC + GPUCC_GX_GDSCR) = GDSC_POWER_ON;
	*reg(gpu.base + RBBM_GBIF_HALT_ACK) = 1;
	core_runs = true;
	hakios_adreno_quiesce();
	CHECK(written(0x09621f00, 0xffffffff, 0) > written(0x0960b000, 5, 0) &&
	    !kll_mair && logged("restored=1"), "restore after deactivation");
	llc_firmware_restored();
}

static void
llc_firmware_partial(void)
{
	llc_firmware(K_DIS);
	CHECK(!kll_start() && written(0x09621f00, 0xffffe7ff, 0) >= 0 &&
	    written(0x09621f00, 0xffffffff, 0) >= 0 && written(0x0960b000, 3, 0) < 0,
	    "one dropped write requires repair before any activation");
	llc_firmware_restored();
}

static void
llc_firmware_activation(void)
{
	llc_firmware(K_ACT);
	CHECK(!kll_start() && written(0x0960c000, 3, 0) >= 0 && logged("timed out"), "second activation failed");
	llc_firmware_restored();
}

static void
llc_firmware_stuck(void)
{
	llc_firmware(K_DIS_BACK);
	CHECK(kll_start() && !kll_stop(true) && kll.poisoned && !kll_start() &&
	    !logged("restored=1") && logged("quarantine=1"), "cannot verify original word, stay off");
}

static void
llc_rollback(void)
{
	for (unsigned i = K_ATTR; i <= K_ROUTE; i++) {
		llc_prepare((enum cache_fault)i);
		CHECK(!kll_start(), "fault %u refused", i);
		llc_restored();
	}
}

static void
llc_stuck(void)
{
	llc_prepare(K_DRAIN);
	CHECK(kll_start() && !core_bus_halt(false) && kll.poisoned && !kll.online && kll.changed &&
	    written(0x0960c000, 5, 0) < 0 && *reg(0x03d0f008) == 0xa0c6318c, "never disable under in-flight accesses");
}

static void
llc_busy(void)
{
	llc_prepare(K_DEACT);
	CHECK(kll_start() && !kll_stop(true) && kll.poisoned && !kll.online && *reg(0x03d0f008) == 0xa0000000 &&
	    *reg(0x9221064) == 0x10000010 && !kll_start(), "no reconfiguration of a busy slice");
}

static void
map_alioth_defaults(void)
{
	phone();
	looked = true;
	found = &sensor_board;
	boot_args = "gpu_full_tables=0";
	core_table_setup();
	CHECK(index_allocations == 0, "alioth opt-out keeps the original table limit");
	boot_args = "gpu_full_tables=2";
	core_table_setup();
	CHECK(index_allocations == 0, "unknown values do not opt in");
	boot_args = "";
	core_table_setup();
	CHECK(index_allocations == 1 && core_space.table_limit == CORE_FULL_TABLES && allocations == 0,
	    "alioth gets a full index with no pages allocated until the first mapping");
}

static void
gpu_health(void)
{
	struct hakios_board b = sensor_board;
	struct sysctl_req req = { 0 };

	phone();
	gpu_kept = true;
	gpu_health_start(NULL);
	gpu_health_start(hakios_board());
	b.gpu.chip_id++;
	gpu_health_start(&b);
	CHECK(sysctl_gpu_health(NULL, &gpu_hangs, 0, &req) == ENOENT, "no result for other profiles");
	CHECK(fake_oid__kern_hakios_gpu_hangs.flags == CTLFLAG_RD &&
	    fake_oid__kern_hakios_gpu_dropped.flags == CTLFLAG_RD, "both counters are read-only");
	gpu_health_start(&sensor_board);
	CHECK(!sysctl_gpu_health(NULL, &gpu_hangs, 0, &req) && req.oldidx == sizeof(uint32_t),
	    "read returns one word");
	CHECK(get("gpu_hangs") == 0 && get("gpu_dropped") == 0, "clean start");
	gpu_gx_lost = true; /* report a stall without touching the unpowered core */
	hakios_gpu_report("no answer");
	CHECK(get("gpu_hangs") == 1 && get("gpu_dropped") == 0, "stall alone did not drop a new submission");
	hakios_gpu_submission_dropped();
	hakios_gpu_submission_dropped();
	gpu_health_start(&sensor_board);
	CHECK(get("gpu_hangs") == 1 && get("gpu_dropped") == 2, "distinct cumulative events");
	gpu_kept = false;
	hakios_gpu_submission_dropped();
	hakios_gpu_report("late wait");
	CHECK(get("gpu_hangs") == 1 && get("gpu_dropped") == 2, "no reports after shutdown");
	gpu_kept = true;
	gpu_dropped = UINT32_MAX;
	hakios_gpu_submission_dropped();
	CHECK(get("gpu_dropped") == UINT32_MAX, "saturates instead of wrapping through zero");
}

static void
alioth_tsens_off(void)
{
	struct hakios_board b = sensor_board;
	int32_t values[2];

	watch_tsens = gpu_kept = true;
	alioth_gpu_temp_start(&b);
	boot_args = "alioth_tsens=0";
	alioth_gpu_temp_start(&b);
	boot_args = "alioth_tsens=2";
	alioth_gpu_temp_start(&b);
	boot_args = "alioth_tsens=1";
	alioth_gpu_temp_start(NULL);
	b.name = "other";
	alioth_gpu_temp_start(&b);
	b = sensor_board;
	b.soc = "other";
	alioth_gpu_temp_start(&b);
	b = sensor_board;
	b.gpu.chip_id++;
	alioth_gpu_temp_start(&b);
	b = sensor_board;
	b.adreno.tsens_tm[1] = b.adreno.tsens_tm[0];
	alioth_gpu_temp_start(&b);
	hakios_adreno_minute();
	CHECK(!tsens_maps && !tsens_reads && !write_count, "no accesses without the boot argument and an exact layout");

	tsens_map_fail = 0x0c265000;
	alioth_gpu_temp_start(&sensor_board);
	CHECK(tsens_maps == 2 && !hakios_alioth_gpu_tenths(values) && values[0] == TH_NONE && values[1] == TH_NONE,
	    "a missing second mapping leaves both unavailable");
	hakios_adreno_minute();
	CHECK(!tsens_reads && !tsens_other && !write_count && !logged("gpuss-0="), "no sampling through a partial mapping");
}

static void
alioth_guard_off(void)
{
	struct hakios_board b = sensor_board;

	watch_tsens = gpu_kept = core_is_on = core_runs = gmu_talks = true;
	alioth_gpu_temp_start(&b);
	boot_args = "alioth_gpu_guard=0";
	alioth_gpu_temp_start(&b);
	boot_args = "alioth_gpu_guard=2";
	alioth_gpu_temp_start(&b);
	boot_args = "alioth_gpu_guard=1";
	b.name = "other";
	alioth_gpu_temp_start(&b);
	b = sensor_board;
	b.adreno.tsens_tm[0] += 4;
	alioth_gpu_temp_start(&b);
	CHECK(!hakios_alioth_gpu_guard_requested() && !alioth_guard_tick(0) && !tsens_maps,
	    "no timer or mapping until explicitly requested on the right board");
	tsens_map_fail = 0x0c263000;
	alioth_gpu_temp_start(&sensor_board);
	CHECK(!hakios_alioth_gpu_guard_requested() && !alioth_guard_tick(10) && tsens_maps == 1 &&
	    !tsens_reads && !write_count, "a partial mapping cannot arm the monitor");
}

static void
alioth_guard_window(void)
{
	watch_tsens = core_is_on = core_runs = gmu_talks = true;
	boot_args = "alioth_gpu_guard=1 alioth_hfi_trace=1";
	alioth_gpu_temp_start(&sensor_board);
	CHECK(!alioth_hfi_watch && hakios_alioth_gpu_guard_requested() && !alioth_guard_tick(0) && !tsens_reads,
	    "the GPU has yet to be kept");
	gpu_kept = true;
	boot_ack_level = 1;
	core_khz = 305000;
	boot_core_hz = 304999640;
	*reg(0x0c2630dc) = TSENS_VALID | 346;
	*reg(0x0c2650c0) = TSENS_VALID | 347;
	CHECK(alioth_guard_tick(0) == 250 && logged("startup ack_level=1 requested_khz=305000 measured_hz=304999640 match_305=1") &&
	    logged("gpuss-0=346 gpuss-1=347 peak=347") && tsens_reads == 2, "first reading and startup evidence");
	hakios_adreno_minute();
	CHECK(!logged("alioth_tsens=1") && tsens_reads == 2, "the independent minute option stays off");
	for (unsigned i = 1; i < 40; i++) {
		*reg(0x0c2630dc) = i == 1 ? 0 : TSENS_VALID | 380;
		*reg(0x0c2650c0) = TSENS_VALID | (i == 1 ? 950 : 390);
		CHECK(alioth_guard_tick(250 * i) == 250 && !logged("peak=950"), "no intermediate report");
	}
	CHECK(alioth_guard_tick(10000) == 250 && logged("peak=950 tenths C, valid=3 samples=40 incomplete=1 max_gap_ms=250 late=0"),
	    "a transient peak on either channel survives a missing neighbour");
	*reg(0x0c2630dc) = *reg(0x0c2650c0) = 0;
	CHECK(alioth_guard_tick(20001) == 250 && logged("gpuss-0=n/a gpuss-1=n/a peak=n/a") &&
	    logged("samples=1 incomplete=1 max_gap_ms=10001 late=1"), "invalid windows and delays stay visible");
	unsigned reads = tsens_reads;
	core_is_on = false;
	CHECK(!alioth_guard_tick(20100) && tsens_reads == reads, "no access without core power");
	core_is_on = true;
	gmu_talks = false;
	CHECK(!alioth_guard_tick(20100) && tsens_reads == reads, "no access after slumber");
	gmu_talks = true;
	gpu_gx_lost = true;
	CHECK(!alioth_guard_tick(20100) && tsens_reads == reads, "no rearm after power loss");
	gpu_gx_lost = false;
	hakios_adreno_stop();
	CHECK(!hakios_alioth_gpu_guard_requested() && !hakios_alioth_gpu_guard_tick() && tsens_reads == reads,
	    "a pending callback sees stop even before the service tears down");
	CHECK(!tsens_other && !write_count && !hfi_number && core_khz == 305000, "two sensor words only, no votes or writes");
}

static void
alioth_guard_unmeasured(void)
{
	watch_tsens = gpu_kept = core_is_on = core_runs = gmu_talks = true;
	board = "alioth";
	boot_args = "alioth_tsens=1 alioth_gpu_guard=1 alioth_hfi_trace=1 alioth_hfi_watch=1";
	boot_ack_level = 1;
	core_khz = 305000;
	boot_core_hz = MEASURE_FAILED;
	alioth_gpu_temp_start(&sensor_board);
	CHECK(alioth_guard_tick(1) == 250 && logged("measured_hz=0 match_305=0"),
	    "a request and ACK alone are not a measured clock");
	hakios_adreno_minute();
	CHECK(logged("alioth_tsens=1: gpuss-0=n/a") && tsens_maps == 2, "both options share the mappings");
	CHECK(alioth_hfi_watch && alioth_guard_tick(10001) == 250 &&
	    logged("alioth_hfi_watch=1: samples=1 ready=0 busy=0 queued=0 invalid=1 longest_unready=1"),
	    "missing readings never produce a candidate");
	unsigned reads = tsens_reads;
	cx_off = true;
	hakios_adreno_quiesce();
	CHECK(!hakios_alioth_gpu_guard_requested() && !alioth_guard_tick(10251) && tsens_reads == reads &&
	    !tsens_other && !write_count, "panic quiesce disarms without waiting for the GPU lock");
}

static void
alioth_tsens_pair(void)
{
	int32_t values[2];

	watch_tsens = gpu_kept = true;
	boot_args = "alioth_tsens=1";
	alioth_gpu_temp_start(&sensor_board);
	*reg(0x0c2630dc) = TSENS_VALID | 478;
	*reg(0x0c2650c0) = TSENS_VALID | (-3 & 0xfff);
	CHECK(!hakios_alioth_gpu_guard_requested() && !alioth_guard_tick(0) && !tsens_reads,
	    "the minute option does not arm the faster timer");
	CHECK(hakios_alioth_gpu_tenths(values) == 3 && values[0] == 478 && values[1] == -3,
	    "gpuss-0 and gpuss-1 in order and sign extended");
	CHECK(tsens_reads == 2 && !logged("gpuss-0="), "sampling by itself has no log");
	hakios_adreno_minute();
	CHECK(logged("gpuss-0=478 gpuss-1=-3 tenths C, valid mask 3"), "one periodic report");

	*reg(0x0c2630dc) = 478;        /* no valid bit */
	*reg(0x0c2650c0) = TSENS_VALID | 1501;
	CHECK(!hakios_alioth_gpu_tenths(values) && values[0] == TH_NONE && values[1] == TH_NONE &&
	    tsens_reads == 12, "four attempts per missing or implausible reading");
	*reg(0x0c2650c0) = TSENS_VALID | 481;
	hakios_adreno_minute();
	CHECK(logged("gpuss-0=n/a gpuss-1=481 tenths C, valid mask 2"), "missing is distinct from cool");
	gpu_kept = false;
	hakios_adreno_minute();
	CHECK(!hakios_alioth_gpu_tenths(values) && tsens_reads == 17, "no accesses after stopping");
	CHECK(tsens_maps == 2 && !tsens_other && !write_count, "only the two verified status words, no writes");
}

static void
map_failure_reasons(void)
{
	char reason[80], expected[80];

	phone();
	fail_allocation = 1;
	CHECK(!hakios_gpu_map(0, 0x80000000, false), "no memory for the root");
	hakios_gpu_map_reason(reason, sizeof(reason), false);
	snprintf(expected, sizeof(expected), "why=table-alloc tables=0/%u table_kr=%d", SPACE_TABLES, KERN_FAILURE);
	CHECK(!strcmp(reason, expected), "table allocation: %s", reason);
	hakios_gpu_map_reason(reason, sizeof(reason), true);
	snprintf(expected, sizeof(expected), "why=physical-segment tables=0/%u table_kr=0", SPACE_TABLES);
	CHECK(!strcmp(reason, expected), "a missing segment cannot repeat an old error: %s", reason);

	CHECK(hakios_gpu_map(0, 0x80000000, false), "a retry succeeds");
	CHECK(!hakios_gpu_map(1ull << 39, 0x80000000, false), "out of range");
	hakios_gpu_map_reason(reason, sizeof(reason), false);
	CHECK(strstr(reason, "why=address-range ") == reason, "address range: %s", reason);
	core_space.root[1] = PTE_TABLE;       /* marked as a table, but none of ours */
	CHECK(!hakios_gpu_map(1ull << 30, 0x80000000, false), "table not found");
	hakios_gpu_map_reason(reason, sizeof(reason), false);
	CHECK(strstr(reason, "why=table-lookup ") == reason, "missing table: %s", reason);
}

/* hakios_gpu_unmap() of addresses nothing was mapped at: no tables are made for them */
static void
unmap_makes_no_tables(void)
{
	phone();
	CHECK(hakios_gpu_map(0x01000000, 0x80000000, false), "a page is mapped");
	CHECK(core_space.table_count == 3, "with three tables (%u)", core_space.table_count);
	hakios_gpu_unmap(0x40000000, 0x10000);
	CHECK(core_space.table_count == 3, "an unmap where nothing was mapped makes none (%u tables)", core_space.table_count);
	CHECK(core_space.root[1] == 0, "nor an entry in the root for them: %#llx", (unsigned long long)core_space.root[1]);
	hakios_gpu_unmap(0x01200000, 0x1000);
	CHECK(core_space.table_count == 3, "nor where the level above has a table and the level below none (%u)",
	    core_space.table_count);
	hakios_gpu_unmap(0x01000000, 0x1000);
	CHECK(core_space.table_count == 3 && core_space.tables[2].table[0] == 0, "the page mapped is unmapped (%#llx)",
	    (unsigned long long)core_space.tables[2].table[0]);
	allocations = 0;
	fail_allocation = 0;
	hakios_gpu_unmap(0x7f00000000ull, 0x4000);
	CHECK(allocations == 0, "and no memory was asked for (%u)", allocations);
}

/*
 * The next kernel's step 4 finds CX on with the GMU's clocks running: the register bus's clock reads
 * 0 in its control register, as on the phone, but measures running. The whole of the stop is done
 */
static void
stale_stop_measures_ahb(void)
{
	phone();
	step = newest_step = 4;
	*reg(GPUCC + GPUCC_CX_GDSCR) = GDSC_POWER_ON;
	*reg(GPUCC + GPUCC_CX_GMU_CBCR) = CBCR_ENABLE;
	*reg(GPUCC + GPUCC_HUB_AON_CBCR) = CBCR_ENABLE;
	*reg(GPUCC + GPUCC_AHB_CBCR) = 0;
	clock_runs[GPUCC_DEBUG_AHB] = true;
	*reg(SMMU + SMMU_SMR(0)) = SMMU_SMR_VALID | SMMU_STREAM_MASK << 16;
	*reg(SMMU + SMMU_SMR(1)) = SMMU_SMR_VALID | SMMU_STREAM_MASK << 16 | GMU_STREAM;
	*reg(SMMU + SMMU_SMR(2)) = SMMU_SMR_VALID | SMMU_STREAM_MASK << 16 | 1;
	CHECK(step_cx_power(), "step 4 goes on");
	CHECK(written(GMU + GMU_CM3_SYSRESET, 1, 0) >= 0, "the GMU's processor is put into reset: %s", log_text);
	for (uint32_t match = 0; match < 3; match++) {
		CHECK(written(SMMU + SMMU_SMR(match), 0, 0) >= 0 && written(SMMU + SMMU_S2CR(match), SMMU_S2CR_FAULT, 0) >= 0,
		    "stream table entry %u is taken away", match);
	}
	CHECK(!logged("the GMU's clocks are off"), "the clocks are not said to be off: %s", log_text);
	CHECK(*reg(GPUCC + GPUCC_CX_GDSCR) & GDSC_POWER_ON, "CX is on again for the steps");
}

/* ... and one whose register bus has no clock by measurement either: CX alone is switched off, nothing of the GMU touched */
static void
stale_stop_without_ahb(void)
{
	phone();
	step = newest_step = 4;
	*reg(GPUCC + GPUCC_CX_GDSCR) = GDSC_POWER_ON;
	*reg(GPUCC + GPUCC_CX_GMU_CBCR) = CBCR_ENABLE;
	*reg(GPUCC + GPUCC_HUB_AON_CBCR) = CBCR_ENABLE;
	CHECK(step_cx_power(), "step 4 goes on");
	CHECK(logged("the GMU's clocks are off"), "said: %s", log_text);
	CHECK(writes_to(GMU, GPUCC) == 0 && writes_to(SMMU, SMMU + 0x20000) == 0, "the GMU and the SMMU are not written");
	CHECK(written(GPUCC + GPUCC_CX_GDSCR, GDSC_POWER_ON | GDSC_SW_COLLAPSE, 0) >= 0, "CX is switched off first");
}

/*
 * The steps from 4 on (adreno_skip=0xe: the earlier ones read what the model does not have), on a phone whose GPU bus
 * clock does not come on: step 5 fails, after CX and the memory interconnect's clock were switched on by the run
 */
static void
steps_from_4(const char *arguments)
{
	phone();
	boot_args = arguments;
	*reg(GPUCC + GPUCC_CX_GDSCR) = GDSC_SW_COLLAPSE;
	*reg(GCC + GCC_GPU_SNOC_DVM_GFX_CBCR) = CBCR_OFF;      /* (stays off, and step 5 must have it) */
	hakios_adreno_init();
}

/* a step fails after CX was switched on (here 5; the same for 6 to 13): CX goes off again, and the clocks step 5 voted for */
static void
stop_after_cx(void)
{
	steps_from_4("adreno=5 adreno_skip=0xe adreno_watch=0 adreno_pause=0");
	CHECK(logged("step 5: FAILED") && written(GPUCC + GPUCC_CX_GDSCR, 0, 0) >= 0, "CX was switched on, and step 5 failed: %s",
	    log_text);
	CHECK(!(*reg(GPUCC + GPUCC_CX_GDSCR) & GDSC_POWER_ON), "CX is off at the end: %#x", *reg(GPUCC + GPUCC_CX_GDSCR));
	CHECK(!(*reg(GCC + GCC_GPU_MEMNOC_GFX_CBCR) & CBCR_ENABLE), "and the bus clock step 5 turned on");
}

/* a run that stops where adreno=N asked, before step 13, nothing failed: CX stays on, for the next kernel's adreno_only=N+1 */
static void
stop_as_asked_keeps_cx(void)
{
	steps_from_4("adreno=4 adreno_skip=0xe adreno_watch=0 adreno_pause=0");
	CHECK(logged("step 4: done") && !logged("FAILED"), "step 4 done: %s", log_text);
	CHECK(*reg(GPUCC + GPUCC_CX_GDSCR) & GDSC_POWER_ON, "CX is on at the end: %#x", *reg(GPUCC + GPUCC_CX_GDSCR));
}

/* ... and one that found CX on and could not switch it off: it is not switched off at the end either (it was not ours) */
static void
stop_with_cx_not_ours(void)
{
	phone();
	step = newest_step = 4;
	*reg(GPUCC + GPUCC_CX_GDSCR) = 0;
	*reg(GPUCC + GPUCC_CX_HW_CTRL) = GDSC_POWER_ON;         /* (on by the other register, which a collapse does not change here) */
	CHECK(step_cx_power(), "step 4 goes on with CX as it is");
	write_count = 0;
	gpu_block_stop();
	CHECK(writes_to(GPUCC, GPUCC + 0x9000) == 0, "nothing of the GPU's clock controller is written at the end");
}

/* the GMU's message queues, in memory of the test's */
static void
queues(void)
{
	phone();
	step = newest_step = 17;
	hfi = calloc(1, HFI_QUEUE_AT(HFI_QUEUES));
	hfi->queues = hfi->active_queues = HFI_QUEUES;
	for (unsigned i = 0; i < HFI_QUEUES; i++) {
		hfi->queue[i].status = 1;
		hfi->queue[i].words = HFI_QUEUE_WORDS;
	}
}

static void
answer(uint32_t *words, unsigned count)
{
	volatile uint32_t *data = (volatile uint32_t *)((vm_offset_t)hfi + HFI_QUEUE_AT(1));

	for (unsigned i = 0; i < count; i++) {
		data[hfi->queue[1].write % HFI_QUEUE_WORDS] = words[i];
		hfi->queue[1].write = (hfi->queue[1].write + 1) % HFI_QUEUE_WORDS;
	}
	hfi->queue[1].write = (hfi->queue[1].write + 3) / 4 * 4 % HFI_QUEUE_WORDS;
}

/* Host-only GMU traffic. Verify the stricter evidence has no effect on
 * startup acceptance or the number of MMIO reads and writes. */
static void
gpu_opp_replies(void)
{
	uint32_t msg[4] = { 0, 1, 1, HFI_NO_INDEX };
	unsigned reads = 0, writes_seen = 0;

	queues();
	gmu.base = GMU;
	*reg(GMU + GMU_GMU2HOST_INTR_INFO) = 1;
	watch_tsens = true;    /* count every model register read */
	for (unsigned i = 0; i < 6; i++) {
		uint32_t header = ((i + 1) << 20) | (4 << 8) | HFI_GX_BW_PERF_VOTE;
		uint32_t reply[] = { HFI_ANSWER << 16 | 3 << 8, header, 0 };
		bool exact = false;
		if (i == 2) {
			reply[1] ^= 1;
		}
		if (i == 5) {
			reply[0] = HFI_ANSWER << 16 | 5 << 8; /* exceeds the published span */
		}
		answer(reply, 3);
		if (i == 3) {
			answer(reply, 3);
		}
		*reg(GMU + GMU_CM3_FW_INIT_RESULT) = i == 4 ? GMU_FAILED : 0;
		write_count = tsens_reads = 0;
		CHECK(hfi_send("test", HFI_GX_BW_PERF_VOTE, msg, 4, i ? &exact : NULL), "unchanged startup decision");
		CHECK(exact == (i == 1), "only one exact reply without a firmware fault confirms the vote");
		if (!i) {
			reads = tsens_reads;
			writes_seen = write_count;
		}
		CHECK(tsens_reads == reads && reads && write_count == writes_seen && writes_seen && hfi_number == i + 1,
		    "no extra I/O or messages");
	}
}

/* The non-vote trace uses replies already read. It neither changes the
 * original sequence check nor causes additional register accesses. */
static void
hfi_ack_trace(void)
{
	uint32_t msg[2] = { 0 };
	unsigned reads = 0, writes_seen = 0;

	queues();
	looked = true;
	found = &sensor_board;
	gmu.base = GMU;
	*reg(GMU + GMU_GMU2HOST_INTR_INFO) = 1;
	watch_tsens = true;
	for (unsigned i = 0; i < 3; i++) {
		uint32_t header = (i + 1) << 20 | 2 << 8 | HFI_CORE_FW_START;
		uint32_t reply[] = { HFI_ANSWER << 16 | 3 << 8, header ^ (i == 2), 0 };

		boot_args = i == 0 ? "" : i == 1 ? "alioth_hfi_trace=2" : "alioth_hfi_trace=1";
		answer(reply, 3);
		write_count = tsens_reads = 0;
		CHECK(hfi_send("test", HFI_CORE_FW_START, msg, 2, NULL), "tracing alone preserves acceptance");
		CHECK(logged("alioth-hfi-ack:") == (i == 2) && !logged("alioth-hfi: level"), "independent opt-in trace");
		if (!i) {
			reads = tsens_reads;
			writes_seen = write_count;
		}
		CHECK(reads == tsens_reads && writes_seen == write_count && hfi_number == i + 1, "no added MMIO");
	}
	CHECK(logged("alioth-hfi-ack: request 0x30020e replies 1 header 0x10300 echo 0x30020f verdict 0 "
	    "incomplete 0 failed 0 echo-ok 0"), "distinguish a sequence match from the full echo");
}

/* Build the sent table from the generated alioth board and packed RPMh votes.
 * The rail and MX indices in the low half must never become the public levels. */
static const struct hakios_board *
opp_fixture(struct hfi_perf_table *perf)
{
	const uint16_t rail[] = { 0, 16, 64, 128, 160, 192, 256, 320 };
	const uint16_t mx[] = { 0, 16, 128, 320 };

	board = "alioth";
	const struct hakios_board *b = hakios_board();
	if (!b || b->gpu.speed_count != 5) {
		CHECK(false, "missing generated alioth table");
		return NULL;
	}
	perf->gpu_levels = 6;
	for (unsigned i = 0; i < 5; i++) {
		perf->gpu[i + 1].khz = b->gpu.speeds_khz[i];
		CHECK(rail_vote(b->gpu.speed_levels[i], rail, 8, mx, 4, &perf->gpu[i + 1].vote), "rail level %u", i + 1);
	}
	boot_ack_level = 1;
	core_khz = 305000;
	boot_core_hz = 304999640;
	return b;
}

static void
gpu_opp_record(void)
{
	struct hfi_perf_table perf = { 0 };
	const struct hakios_board *b = opp_fixture(&perf);
	const uint32_t expected[] = { 1, 0x06050002, 5, 1, 305000, 304999640,
	    305000, 64, 400000, 128, 490000, 192, 587000, 256, 670000, 320 };
	uint32_t out[16] = { 0 };
	struct sysctl_req size = { 0 }, req = { .oldptr = out, .oldlen = sizeof(out) };

	if (!b) return;
	watch_tsens = true;
	CHECK(fake_oid__kern_hakios_gpu_opp_v1.flags == CTLFLAG_RD, "read-only access");
	CHECK(sysctl_gpu_opp_v1(NULL, NULL, 0, &req) == ENOENT, "no GPU evidence yet");
	CHECK(gpu_opp_stage(b, &perf, true, true), "acknowledged 5-level table");
	CHECK(sysctl_gpu_opp_v1(NULL, NULL, 0, &size) == ENOENT, "unavailable until service start");
	gpu_opp_service(true);
	CHECK(!sysctl_gpu_opp_v1(NULL, NULL, 0, &size) && size.oldidx == sizeof(out), "64 byte size query");
	CHECK(!sysctl_gpu_opp_v1(NULL, NULL, 0, &req) && req.oldidx == sizeof(expected) &&
	    !memcmp(expected, out, sizeof(out)), "all 16 words including Hz and qcom,level in order");

	/* Recovery or a repeated startup cannot change even the raw counter value. */
	boot_core_hz++;
	CHECK(!gpu_opp_stage(b, &perf, true, true), "only one publication");
	gpu_opp_service(false);
	bzero(&perf, sizeof(perf));
	bzero(out, sizeof(out));
	req.oldidx = 0;
	CHECK(!sysctl_gpu_opp_v1(NULL, NULL, 0, &req) && !memcmp(expected, out, sizeof(out)), "immutable private copy");
	hakios_gpu_stop();
	CHECK(sysctl_gpu_opp_v1(NULL, NULL, 0, &req) == ENOENT, "shutdown closes the record");
	CHECK(!tsens_maps && !tsens_reads && !write_count && !hfi_number, "no hardware access on publication or read");
}

static void
gpu_opp_reject(void)
{
	struct hfi_perf_table perf = { 0 };
	const struct hakios_board *b = opp_fixture(&perf);
	struct sysctl_req req = { 0 };
	if (!b) return;

	struct hakios_board other = *b;
	other.name = "other";
	CHECK(!gpu_opp_stage(&other, &perf, true, true), "other board");
	other = *b;
	other.gpu.chip_id++;
	CHECK(!gpu_opp_stage(&other, &perf, true, true), "other chip");
	CHECK(!gpu_opp_stage(b, &perf, false, true) && !gpu_opp_stage(b, &perf, true, false), "both echoes required");
	perf.gpu_levels = 8;
	CHECK(!gpu_opp_stage(b, &perf, true, true), "a seven-speed table cannot satisfy this ABI");
	perf.gpu_levels = 6;
	perf.gpu[5].vote ^= 1u << 16;
	CHECK(!gpu_opp_stage(b, &perf, true, true), "sent level must match the board");
	perf.gpu[5].vote ^= 1u << 16;
	perf.gpu[2].khz++;
	CHECK(!gpu_opp_stage(b, &perf, true, true), "sent frequency must match the board");
	perf.gpu[2].khz--;
	boot_ack_level = 0;
	CHECK(!gpu_opp_stage(b, &perf, true, true), "off");
	boot_ack_level = UINT32_MAX;
	CHECK(!gpu_opp_stage(b, &perf, true, true), "out of range");
	boot_ack_level = 5;
	CHECK(!gpu_opp_stage(b, &perf, true, true), "request did not match the selected index");
	core_khz = perf.gpu[5].khz;
	boot_core_hz = MEASURE_FAILED;
	CHECK(!gpu_opp_stage(b, &perf, true, true), "failed counter");
	boot_core_hz = 0;
	CHECK(!gpu_opp_stage(b, &perf, true, true), "stopped clock");
	boot_core_hz = 304999640;
	CHECK(gpu_opp_stage(b, &perf, true, true), "the observed clock need not equal the request");
	gpu_opp_service(false);
	gpu_opp_service(true);
	CHECK(sysctl_gpu_opp_v1(NULL, NULL, 0, &req) == ENOENT, "failed service start permanently withholds evidence");
}

/* Only one writer may stage the startup evidence, even under competing
 * calls. Readers see ENOENT or a complete, immutable set of words. */
struct opp_reader {
	const struct hakios_board *board;
	const struct hfi_perf_table *perf;
	bool published, bad;
};

static void *
opp_thread(void *arg)
{
	struct opp_reader *r = arg;

	r->published = gpu_opp_stage(r->board, r->perf, true, true);
	if (r->published) {
		gpu_opp_service(true);
	}
	for (unsigned i = 0; i < 1000; i++) {
		struct gpu_opp_v1 copy = { 0 };
		struct sysctl_req req = { .oldptr = &copy, .oldlen = sizeof(copy) };
		int err = sysctl_gpu_opp_v1(NULL, NULL, 0, &req);
		if (err == ENOENT && !r->published) {
			continue;
		}
		if (err || req.oldidx != 64 || copy.version != 1 || copy.level_count != 5 ||
		    copy.measured_hz != 304999640 || copy.levels[4].rail_level != 320) {
			r->bad = true;
		}
	}
	return NULL;
}

static void
gpu_opp_race(void)
{
	struct hfi_perf_table perf = { 0 };
	const struct hakios_board *b = opp_fixture(&perf);
	pthread_t workers[4];
	struct opp_reader readers[4];
	unsigned started = 0, published = 0;

	if (!b) return;
	for (; started < 4; started++) {
		readers[started] = (struct opp_reader){ .board = b, .perf = &perf };
		if (pthread_create(&workers[started], NULL, opp_thread, &readers[started])) {
			break;
		}
	}
	for (unsigned i = 0; i < started; i++) {
		pthread_join(workers[i], NULL);
		published += readers[i].published;
		CHECK(!readers[i].bad, "reader %u saw no partial data", i);
	}
	CHECK(started == 4 && published == 1, "exactly one publication");
}

static void
gpu_opp_stop(void)
{
	struct hfi_perf_table perf = { 0 };
	const struct hakios_board *b = opp_fixture(&perf);
	struct sysctl_req req = { 0 };
	if (!b) return;
	CHECK(gpu_opp_stage(b, &perf, true, true), "staged before shutdown");
	cx_off = true;
	hakios_adreno_quiesce();
	gpu_opp_service(true);
	CHECK(!gpu_opp_stage(b, &perf, true, true) && sysctl_gpu_opp_v1(NULL, NULL, 0, &req) == ENOENT,
	    "late service acknowledgement cannot reopen the record");
}

/* Replay only the HFI exchange at step 17 and the normal slumber at stop.
 * The driver builds the messages from the generated board and a model command
 * database. The answers except the recorded startup vote are synthetic. */
#include "cmd_db_image.h"
static uint32_t startup_vote[4];

static void
boot_hfi_write(vm_offset_t address, uint32_t value)
{
	if (address == GCC + GCC_MEASURE_CTL && value == (MEASURE_RUN | MEASURE_FULL) &&
	    (*reg(GPUCC + GPUCC_DEBUG_MUX) & 0xff) == GPUCC_DEBUG_GX_GFX3D) {
		*reg(GCC + GCC_MEASURE_STATUS) = MEASURE_DONE | 2082188;   /* 305000080 Hz */
	}
	if (address == GMU + GMU_GMU2HOST_INTR_CLR) {
		*reg(GMU + GMU_GMU2HOST_INTR_INFO) &= ~value;
	}
	if (address != GMU + GMU_HOST2GMU_INTR_SET) {
		return;
	}
	if (value == GMU_CORE_REQUEST) {
		*reg(GMU + GMU_GMU2HOST_INTR_INFO) |= GMU_CORE_GRANTED;
	}
	if (value != 1) {
		return;
	}
	const uint32_t headers[] = { 0, 0x103b04, 0x20a003, 0x30020e, 0x40041e, 0x50010a, 0x600321 };
	volatile struct hfi_queue *q = &hfi->queue[0];
	const volatile uint32_t *packet = (volatile uint32_t *)((vm_offset_t)hfi + HFI_QUEUE_AT(0));
	uint32_t at = q->read, sent = packet[at], n = sent >> 20;
	uint32_t reply[] = { HFI_ANSWER << 16 | 3 << 8, sent, 0 };

	CHECK(n && n < sizeof(headers) / sizeof(headers[0]) && headers[n] == sent && n == hfi_number,
	    "step 17 then slumber, no intervening vote (header %#x)", sent);
	CHECK(q->write == at + ((((sent >> 8) & 255) + 3) & ~3u), "published padded span");
	if (n == 4) {
		CHECK(at + 3 < HFI_QUEUE_WORDS && packet[at + 1] == 1 && packet[at + 2] == 1 &&
		    packet[at + 3] == HFI_NO_INDEX, "only the 305 MHz startup request");
		if (at <= HFI_QUEUE_WORDS - 4) {
			for (unsigned i = 0; i < 4; i++) startup_vote[i] = packet[at + i];
		}
		reply[0] = 0x31031e;  /* outer number 3, request number 4 in the echo */
		reply[1] = 0x40041e;
	}
	q->read = q->write;
	answer(reply, 3);
	*reg(GMU + GMU_GMU2HOST_INTR_INFO) |= 1;
}

static struct hfi_cursor
boot_cursor(unsigned which)
{
	const volatile struct hfi_queue *q = &hfi->queue[which];
	return (struct hfi_cursor){ .words = q->words, .read = q->read, .write = q->write };
}

static void
floor_outcomes(struct hfi_transaction plan)
{
	struct hfi_transaction t = plan;
	struct hfi_cursor received = boot_cursor(1), next = boot_cursor(0);
	uint32_t ring[HFI_RING_WORDS] = { 0 }, at = received.read;
	struct alioth_gpu_guard reduction = { 0 };

	if (at > HFI_RING_WORDS - 16 || at != received.write) {
		CHECK(false, "unexpected startup reply cursor");
		return;
	}
	CHECK(floor_preflight(&t, 101) == HFI_WATCH_INVALID && t.state == HFI_TX_WAIT, "cannot replace a pending request");
	next.read = next.write = plan.next_write;
	received.write += 4;
	ring[at] = 0x31031e;
	ring[at + 1] = 0x40041e;
	CHECK(!hfi_tx_begin(&t, true, next, HFI_PREPARE_SLUMBER, 3, 101, 1000), "one request in flight");
	CHECK(hfi_tx_poll(&t, true, 102, received, ring, HFI_RING_WORDS) == HFI_TX_WAIT, "late startup echo");
	at = received.read = received.write;
	received.write += 4;
	ring[at] = 0x31031e;
	ring[at + 1] = plan.request;
	CHECK(hfi_tx_poll(&t, true, 103, received, ring, HFI_RING_WORDS) == HFI_TX_ACK, "exact hypothetical echo");
	CHECK(hfi_tx_begin(&t, true, next, HFI_PREPARE_SLUMBER, 3, 104, 1000) && t.request == 0x700321,
	    "a published sixth message would require slumber number seven");

	t = plan;
	CHECK(hfi_tx_poll(&t, true, plan.deadline_us, received, ring, HFI_RING_WORDS) == HFI_TX_EXPIRED &&
	    hfi_tx_poll(&t, true, plan.deadline_us + 1, received, ring, HFI_RING_WORDS) != HFI_TX_ACK &&
	    !hfi_tx_begin(&t, true, next, HFI_GX_BW_PERF_VOTE, 4, 1200, 1000), "no retry or late confirmation");
	/* Even a future reduction from an already higher level remains unconfirmed
	 * on timeout. A missing sensor sample cannot justify another submission. */
	CHECK(alioth_gpu_guard_step(&reduction, hakios_board(), 2, 1, NULL) && reduction.ceiling == 1 &&
	    floor_preflight(&t, 1200) == HFI_WATCH_INVALID && t.state == HFI_TX_EXPIRED, "a requested reduction is not an ACK");
	t = plan;
	ring[at + 2] = 1;
	CHECK(hfi_tx_poll(&t, true, 102, received, ring, HFI_RING_WORDS) == HFI_TX_REFUSED, "GMU refusal");
	t = plan;
	ring[at + 2] = 0;
	ring[at + 4] = ring[at];
	ring[at + 5] = plan.request;
	received.write += 4;
	CHECK(hfi_tx_poll(&t, true, 102, received, ring, HFI_RING_WORDS) == HFI_TX_INVALID &&
	    !hfi_tx_begin(&t, true, next, HFI_PREPARE_SLUMBER, 3, 103, 1000), "ambiguous replies poison this session");
}

/* Drive the real guard callback after the startup replay. Only the simulated
 * producers change the counters and queues. The disabled guard stays silent. */
static void
hfi_watch_windows(uint32_t *done)
{
	struct hfi_cursor a[HFI_QUEUES], b[HFI_QUEUES];
	struct hfi_transaction plan = { 0 };

	CHECK(hfi_watch_heads(a) && hfi_watch_heads(b), "three active queues");
	*done = gpu_fence + 1;
	CHECK(floor_preflight(&plan, 100) == HFI_WATCH_INVALID, "impossible fence");
	*done = gpu_fence;
	hfi->active_queues--;
	CHECK(floor_preflight(&plan, 100) == HFI_WATCH_INVALID, "incomplete queue table");
	hfi->active_queues++;
	for (unsigned i = 0; i < HFI_QUEUES; i++) {
		b[i].read += 4;
		b[i].write += 4;
		CHECK(hfi_watch_compare(a, b) == HFI_WATCH_INVALID, "moving empty queue %u", i);
		b[i] = a[i];
	}
	for (unsigned i = 1; i <= 40; i++) {
		*done = i <= 2 ? gpu_fence - 1 : gpu_fence;
		*reg(0x0c2630dc) = i == 7 ? 0 : TSENS_VALID | 420;
		if (i >= 3 && i <= 5) {
			hfi->queue[i - 3].write += 4;
		}
		if (i == 6) {
			hfi->queue[2].write = HFI_QUEUE_WORDS;
		}
		CHECK(!logged("alioth_hfi_watch=1:") && alioth_guard_tick(i * 250) == 250, "no early report");
		for (unsigned q = 0; q < HFI_QUEUES; q++) {
			uint32_t expected = i == 6 && q == 2 ? HFI_QUEUE_WORDS : a[q].write + (i == q + 3 ? 4 : 0);
			CHECK(hfi->queue[q].read == a[q].read && hfi->queue[q].write == expected, "no index changed");
			hfi->queue[q].write = a[q].write;
		}
	}
	CHECK(logged("alioth_hfi_watch=1: samples=40 ready=33 busy=2 queued=3 invalid=2 longest_unready=7"),
	    "exclude the first callback, classify each remaining sample once");
	for (unsigned i = 45; i <= 80; i++) {
		CHECK(alioth_guard_tick(i * 250) == 250, "guard still running");
	}
	CHECK(logged("alioth_hfi_watch=1: samples=36 ready=35 busy=0 queued=0 invalid=1 longest_unready=1"),
	    "one late sample in a fresh window");
	CHECK(tsens_reads == 2 * (1 + 40 + 36) + 3 && !tsens_other, "only guard reads, one sensor retried three times");
	gpu_hangs = 1;
	CHECK(floor_preflight(&plan, 100) == HFI_WATCH_INVALID, "hang");
	gpu_hangs = 0;
	hakios_gpu_submission_dropped();
	CHECK(floor_preflight(&plan, 100) == HFI_WATCH_INVALID, "submission dropped");
	gpu_dropped = 0;
}

static void
gpu_hfi_watch_off(void)
{
	struct hfi_perf_table perf = { 0 };
	const struct hakios_board *b = opp_fixture(&perf);

	if (!b) return;
	watch_tsens = gpu_kept = core_is_on = gmu_talks = true;
	boot_args = "alioth_hfi_watch=1 alioth_hfi_trace=1";
	alioth_gpu_temp_start(b);
	CHECK(!alioth_hfi_watch && !tsens_maps, "no guard, no mappings");
	boot_args = "alioth_gpu_guard=1 alioth_hfi_watch=1";
	alioth_gpu_temp_start(b);
	CHECK(!alioth_hfi_watch && alioth_guard_tick(0) == 250 && alioth_guard_tick(10000) == 250 &&
	    !logged("alioth_hfi_watch=1:"), "the watch also needs startup tracing");
	cx_off = true;
	hakios_adreno_quiesce();
	CHECK(!alioth_guard_tick(10250) && !tsens_other && !write_count, "panic disarms the timer");
}

static uint32_t *
gpu_hfi_start_args(const char *service)
{
	static const uint16_t levels[] = { 0, 48, 64, 128, 160, 192, 256, 320 };
	static const struct resource rails[] = {
		{ "gfx.lvl", 1, levels, sizeof(levels) }, { "cx.lvl", 2, levels, sizeof(levels) },
		{ "mx.lvl", 3, levels, sizeof(levels) },
	};
	static const struct resource buses[] = { { "SH0", 1 }, { "MC0", 2 }, { "ACV", 3 }, { "CN0", 4 } };
	static uint32_t scratch[1024];

	queues();
	board = "alioth";
	looked = false;
	found = NULL;
	gpu_profile = adreno_profile_for_board();
	CHECK(gpu_profile && GPU_IS_A650 && blocks_of_board(), "generated K40 GPU profile");
	empty();
	slave(0, CMD_DB_ARC, rails, 3);
	slave(1, CMD_DB_BCM, buses, 4);
	cmd_db = DB;
	gmu.base = GMU;
	*reg(GPUCC + GPUCC_CX_GDSCR) = GDSC_POWER_ON;
	*reg(GPUCC + GPUCC_CX_GMU_CBCR) = *reg(GPUCC + GPUCC_AHB_CBCR) = CBCR_ENABLE;
	gmu_runs = gmu_talks = true;
	observe_write = boot_hfi_write;
	boot_args = service ? service : "alioth_hfi_trace=1";
	CHECK(step_core_power() && hfi_number == 5 && gpu_opp_state == OPP_STAGED && canary_whole(),
	    "completed the five HFI startup messages: %s", log_text);
	CHECK(boot_core_hz == 305000080 && (service || logged("table-echo=1 vote-echo=1 staged=1")), "startup evidence");
	if (!service) CHECK(logged("alioth-hfi-ack: request 0x103b04") && logged("alioth-hfi-ack: request 0x20a003") &&
	    logged("alioth-hfi-ack: request 0x30020e") && logged("alioth-hfi-ack: request 0x50010a") &&
	    !logged("alioth-hfi-ack: request 0x40041e"), "separate diagnostics for the non-speed replies");

	/* Service callback boundaries. The first timer call precedes OPP_READY. */
	core_scratch.memory = (vm_offset_t)scratch;
	core_runs = gpu_kept = true;
	gpu_health_start(hakios_board());
	if (service) {
		alioth_default_cap = alioth_service_cap(hakios_board(), true);
	} else {
		boot_args = "alioth_gpu_guard=1 alioth_hfi_trace=1 alioth_hfi_watch=1";
	}
	alioth_gpu_temp_start(hakios_board());
	CHECK(alioth_hfi_watch == !service, "only the explicit watcher observes HFI");
	*reg(0x0c2630dc) = TSENS_VALID | 420;
	*reg(0x0c2650c0) = TSENS_VALID | 430;
	return scratch;
}

static uint32_t *
gpu_hfi_start(void)
{
	return gpu_hfi_start_args(NULL);
}

/* Only the previously sampled register set, once per snapshot. In
 * particular GMU_AHB_FENCE_RANGE_0 is programmed but never read. */
static unsigned rest_seen;
static bool rest_move;
static void
rest_read(vm_offset_t address)
{
	const vm_offset_t expected[] = {
		gcc.base + GCC_GPU_CFG_AHB_CBCR, gpucc.base + GPUCC_CX_GDSCR, gpucc.base + GPUCC_CX_HW_CTRL,
		gpucc.base + GPUCC_AHB_CBCR, gpucc.base + GPUCC_CX_GMU_CBCR, gpucc.base + GPUCC_GX_GDSCR,
		gmu.base + GMU_SPTPRAC_PWR_CLK_STATUS, gmu.base + GMU_AHB_FENCE_STATUS,
		rscc.base + RSCC_RSC_STATUS0_DRV0, rscc.base + RSCC_SEQ_BUSY_DRV0, gmu.base + GMU_RSCC_CONTROL_ACK,
	};
	for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
		if (expected[i] == address) {
			CHECK(!(rest_seen & (1u << i)), "no polling, duplicate read %u", i);
			rest_seen |= 1u << i;
			if (rest_move && address == rscc.base + RSCC_SEQ_BUSY_DRV0) {
				hfi->queue[1].write += 4;     /* simulated firmware */
			}
			return;
		}
	}
	CHECK(false, "unexpected MMIO read %#lx", (unsigned long)address);
}

static void
rest_fixture(void)
{
	(void)gpu_hfi_start_args("gpu_rest_probe=1");
	rscc.base = rscc.phys;
	rsc_awake = core_space_is_on = gmu_space_is_on = true;
	*reg(gpucc.base + GPUCC_GX_GDSCR) = GDSC_POWER_ON;
	*reg(gmu.base + GMU_AHB_FENCE_STATUS) = 3;
	*reg(rscc.base + RSCC_RSC_STATUS0_DRV0) = 0x1000000;
	*reg(gmu.base + GMU_RSCC_CONTROL_ACK) = 2;
	CHECK(alioth_default_cap == 5, "the diagnostic preserves the normal governor");
	observe_read = rest_read;
}

/* Exercise exactly the register order at the pre-SQE boundary. The host
 * only models register latches, not the power savings of clock gating. */
static void
clock_gate_setup(void)
{
	board = "alioth";
	gpu_profile = adreno_profile_for_board();
	CHECK(gpu_profile && blocks_of_board(), "K40");
	gpu.base = gpu.phys;
	gpucc.base = gpucc.phys;
	gmu.base = gmu.phys;
	core_is_on = gmu_talks = true;
	*reg(gpucc.base + GPUCC_GX_GDSCR) = GDSC_POWER_ON;
	*reg(gmu.base + GMU_GX_SPTPRAC_CLOCK_CONTROL) = 0x19;
	boot_args = "gpu_hwcg=1";
}

static void
clock_gate_scope(void)
{
	clock_gate_setup();
	boot_args = "";
	CHECK(alioth_clock_gating() && !write_count && !logged("gpu-hwcg:"), "inert by default");
	boot_args = "gpu_hwcg=99";
	CHECK(alioth_clock_gating() && !write_count && !logged("gpu-hwcg:"), "exact argument");
	boot_args = "gpu_hwcg=1 gpu_hwcg_probe=1";
	CHECK(alioth_clock_gating() && !write_count && logged("gpu-hwcg: read-only control=0 sp=0x19 ready=1"), "probe wins");
	boot_args = "gpu_hwcg=1";
	core_runs = true;
	CHECK(alioth_clock_gating() && !write_count, "never change a live SQE");
	core_runs = false;
	*reg(gmu.base + GMU_SPTPRAC_PWR_CLK_STATUS) = 0xc0;
	CHECK(alioth_clock_gating() && !write_count, "no clock");
	*reg(gmu.base + GMU_SPTPRAC_PWR_CLK_STATUS) = 0;
	*reg(gpu.base + RBBM_CLOCK_CNTL) = 12;
	CHECK(alioth_clock_gating() && !write_count, "respect existing gating");
	*reg(gpu.base + RBBM_CLOCK_CNTL) = 0;
	*reg(gmu.base + GMU_GX_SPTPRAC_CLOCK_CONTROL) = 0;
	CHECK(alioth_clock_gating() && !write_count, "no initial SP clock");
	*reg(gmu.base + GMU_GX_SPTPRAC_CLOCK_CONTROL) = 0x19;
	struct hakios_board other = *hakios_board();
	other.name = "other";
	found = &other;
	CHECK(alioth_clock_gating() && !write_count, "same GPU on another board");
	found = NULL;
}

static void
clock_gate_order(void)
{
	clock_gate_setup();
	CHECK(alioth_clock_gating() && write_count == 52 && !quiet && logged("gpu-hwcg: applied 49"), "sequence: %s", log_text);
	CHECK(writes[0].address == GMU + 0x200 && writes[0].value == 0x18, "only bit 0 paused");
	for (unsigned n = 0; n < 49; n++) {
		CHECK(writes[n + 1].address == gpu.base + 4 * a650_hwcg[n][0] && writes[n + 1].value == a650_hwcg[n][1],
		    "clock configuration %u", n);
	}
	CHECK(writes[50].address == GMU + 0x200 && writes[50].value == 0x19, "restored first");
	CHECK(writes[51].address == gpu.base + 0x2b8 && writes[51].value == 0x8aa8aa82, "global control last");
	CHECK(*reg(gpu.base + 0x2c0) == 0x02222222 && *reg(gpu.base + 0x468) == 0x555, "SP and GX");
	CHECK(alioth_clock_gating() && write_count == 52, "no double programming");
}

static unsigned gate_bad;
static void
clock_gate_fault(vm_offset_t address, uint32_t value)
{
	if (write_count == gate_bad) *reg(address) = value ^ 1;
}

static void
clock_gate_faults(void)
{
	clock_gate_setup();
	observe_write = clock_gate_fault;
	gate_bad = 1;
	CHECK(!alioth_clock_gating() && write_count == 2 && !quiet && *reg(GMU + 0x200) == 0x19, "no table without pause");
	write_count = 0;
	gate_bad = 51;
	CHECK(!alioth_clock_gating() && write_count == 51 && !quiet && !*reg(gpu.base + 0x2b8), "restore failed, no master");
	write_count = 0;
	*reg(GMU + 0x200) = 0x19;
	gate_bad = 52;
	CHECK(!alioth_clock_gating() && write_count == 53 && !*reg(gpu.base + 0x2b8), "master rollback");
	write_count = 0;
	gate_bad = 2;
	CHECK(!alioth_clock_gating() && write_count == 53 && !*reg(gpu.base + 0x2b8), "SP0 rollback");
}

static void
gpu_rest_snapshots(void)
{
	static uint8_t bytes[HFI_QUEUE_AT(HFI_QUEUES)];
	rest_fixture();
	unsigned before = write_count;
	memcpy(bytes, (const void *)hfi, sizeof(bytes));
	gpu_rest_probe("start");
	CHECK(rest_seen == 0x7ff && logged("start gx=0x80000000 sptprac=0 ahb_programmed=0x80a008a0 ahb_status=0x3 ") &&
	    logged("rscc=0x1000000 seq_busy=0 ack=0x2") && logged("start hfi=empty sequence=5"),
	    "clock, RSCC, fence and queue snapshot");
	CHECK(!memcmp(bytes, (const void *)hfi, sizeof(bytes)), "no HFI traffic");
	rest_seen = 0;
	hfi->queue[2].write = 4;
	memcpy(bytes, (const void *)hfi, sizeof(bytes));
	gpu_rest_probe("stop");
	CHECK(rest_seen == 0x7ff && logged("stop hfi=queued sequence=5") && logged("debug=0/4"),
	    "a debug message is not idle");
	CHECK(!memcmp(bytes, (const void *)hfi, sizeof(bytes)), "do not consume debug messages");
	rest_seen = 0;
	rest_move = true;
	gpu_rest_probe("stop");
	CHECK(logged("stop hfi=invalid-or-moving"), "cursor moved between samples");
	rest_seen = 0;
	rest_move = false;
	hfi->queue[0].read = HFI_QUEUE_WORDS;
	gpu_rest_probe("start");
	CHECK(logged("start hfi=invalid-or-moving"), "no wrap on malformed indices");
	CHECK(write_count == before && hfi_number == 5 && canary_whole(), "no writes, packets or clobbered canaries");
}

static void
gpu_rest_inert(void)
{
	rest_fixture();
	unsigned before = write_count;
	const char *off[] = { "", "gpu_rest_probe=0", "gpu_rest_probe=2" };
	for (unsigned i = 0; i < sizeof(off) / sizeof(off[0]); ++i) {
		boot_args = off[i];
		gpu_rest_probe("start");
	}
	boot_args = "gpu_rest_probe=1";
	struct hakios_board other = *hakios_board();
	found = &other;
	other.name = "phone-cmd";
	gpu_rest_probe("start");
	other.name = "alioth";
	other.soc = "other";
	gpu_rest_probe("start");
	other.soc = "sm8250";
	other.gpu.chip_id++;
	gpu_rest_probe("start");
	CHECK(!rest_seen && !logged("gpu_rest_probe=1"), "silent unless selected on alioth A650");
	other.gpu.chip_id--;
	core_stuck = true;
	gpu_rest_probe("stop");
	core_stuck = false;
	gpu_gx_lost = true;
	gpu_rest_probe("stop");
	gpu_gx_lost = false;
	rscc.base = 0;
	gpu_rest_probe("start");
	CHECK(!rest_seen && !rscc.base && logged("stop skipped state"), "no mapping or reads with incomplete state");
	rscc.base = rscc.phys;
	*reg(gcc.base + GCC_GPU_CFG_AHB_CBCR) = CBCR_OFF;
	gpu_rest_probe("stop");
	CHECK(rest_seen == 1 && logged("stop skipped clocks"), "stop at the first clock gate");
	rest_seen = 0;
	*reg(gcc.base + GCC_GPU_CFG_AHB_CBCR) = CBCR_ENABLE;
	*reg(gpucc.base + GPUCC_GX_GDSCR) = 0;
	gpu_rest_probe("stop");
	CHECK(rest_seen == 0x3f && logged("stop skipped GX"), "no GMU or RSCC reads with GX off");
	rest_seen = 0;
	*reg(gpucc.base + GPUCC_GX_GDSCR) = GDSC_POWER_ON;
	*reg(gmu.base + GMU_SPTPRAC_PWR_CLK_STATUS) = 0xc0;
	gpu_rest_probe("start");
	CHECK(rest_seen == 0x7f && logged("start skipped GX"), "stop at the power/clock status");
	CHECK(write_count == before && hfi_number == 5 && canary_whole(), "no writes or packets on negative cases");
	found = NULL;
}

static void
gpu_hfi_preflight(void)
{
	static uint8_t bytes[HFI_QUEUE_AT(HFI_QUEUES)];
	struct hfi_transaction plan = { 0 }, blocked = { 0 };
	struct alioth_gpu_guard guard = { 0 };
	uint32_t *scratch = gpu_hfi_start();
	unsigned before = write_count;

	memcpy(bytes, (const void *)hfi, sizeof(bytes));
	watch_tsens = true;
	CHECK(alioth_guard_tick(0) == 250 && floor_preflight(&plan, 100) == HFI_WATCH_INVALID, "service start is still in progress");
	gpu_opp_service(true);
	CHECK(floor_preflight(&plan, 100) == HFI_WATCH_INVALID, "no submission yet");
	CHECK(!alioth_gpu_guard_step(&guard, hakios_board(), gpu_opp.boot_index, 1, NULL) && guard.ceiling == 1,
	    "the thermal guard never requests the already active floor");
	gpu_fence = 1;
	CHECK(floor_preflight(&plan, 100) == HFI_WATCH_BUSY, "work in flight");
	scratch[GPU_FENCE_AT / 4] = gpu_fence;
	CHECK(floor_preflight(&plan, 100) == HFI_WATCH_READY && plan.request == 0x60041e && !hfi_ring_used(boot_cursor(0)),
	    "an idle sixth header in the model only");
	floor_outcomes(plan);
	hfi_watch_windows(&scratch[GPU_FENCE_AT / 4]);
	gpu_recoveries = 1;
	scratch[GPU_FENCE_AT / 4] = ++gpu_fence; /* recovery abandons the fence and writes it as done */
	gpu_timed = gpu_fence;
	CHECK(hakios_gpu_done(gpu_fence) && floor_preflight(&blocked, 100) == HFI_WATCH_INVALID,
	    "an abandoned fence does not establish idleness");
	CHECK(write_count == before && hfi_number == 5 && !memcmp(bytes, (const void *)hfi, sizeof(bytes)),
	    "planning never changes the driver's sequence, queue bytes or MMIO");
	watch_tsens = false;
	*reg(gbif.base + GBIF_HALT_ACK) = 3;
	hakios_gpu_stop();
	CHECK(hfi_number == 6 && !gmu_talks && !gpu_kept && gpu_opp_state == OPP_CLOSED &&
	    floor_preflight(&blocked, 101) == HFI_WATCH_INVALID,
	    "real stop still uses sequence six since no extra message was sent");
	CHECK(logged("alioth-hfi-ack: request 0x600321") && logged("echo 0x600321 verdict 0 incomplete 0 failed 0 echo-ok 1"),
	    "slumber echo");
	CHECK(hfi_tx_poll(&plan, hakios_gpu_ready(), 102, boot_cursor(1), NULL, 0) == HFI_TX_STOPPED,
	    "a pending operation sees stop before looking at any reply storage");
}

/*
 * Host-only counterexamples to using the startup sender during rendering.
 * Replay the level-1 packet against fake MMIO. One process per scenario.
 * The strong check sees the same reply bytes as the legacy sender. Its 1 ms
 * deadline is a replay parameter, not a measured firmware response bound.
 */
enum repeat_case { REPEAT_OK, REPEAT_LATE, REPEAT_UNREAD, REPEAT_DRAINED, REPEAT_PANIC };
static enum repeat_case repeat_case;
static unsigned repeat_bells, repeat_polls, repeat_after_reset;

static void
repeat_reply(uint32_t header)
{
	uint32_t reply[] = { HFI_ANSWER << 16 | 3 << 8, header, 0 };

	answer(reply, 3);
	*reg(GMU + GMU_GMU2HOST_INTR_INFO) |= 1;
}

static void
repeat_read(vm_offset_t address)
{
	if (address != GMU + GMU_GMU2HOST_INTR_INFO) {
		return;
	}
	repeat_polls++;
	if (!gmu_runs) {
		repeat_after_reset++;
	}
	if (repeat_case == REPEAT_LATE && repeat_polls == 10) {
		repeat_reply(0x60041e);
	}
}

static void
repeat_write(vm_offset_t address, uint32_t value)
{
	if (address != GMU + GMU_HOST2GMU_INTR_SET || value != 1) {
		boot_hfi_write(address, value);
		return;
	}
	volatile struct hfi_queue *q = &hfi->queue[0];
	const volatile uint32_t *ring = (volatile uint32_t *)((vm_offset_t)hfi + HFI_QUEUE_AT(0));
	uint32_t at = (q->write + HFI_RING_WORDS - 4) % HFI_RING_WORDS;
	repeat_bells++;
	CHECK(at <= HFI_RING_WORDS - 4, "padded four-word position");
	if (at > HFI_RING_WORDS - 4) return;

	if (repeat_bells == 1) {
		CHECK(hfi_number == 6 && ring[at] == 0x60041e && q->read == at, "one extra speed packet");
		for (unsigned i = 1; i < 4; i++) {
			CHECK(ring[at + i] == startup_vote[i], "same vote word %u as at startup", i);
		}
		if (repeat_case == REPEAT_PANIC) {
			/* Another CPU disarms the observer and resets the GMU between
			 * the doorbell and the first poll. No real concurrency required. */
			hakios_adreno_quiesce();
			return;
		}
		if (repeat_case == REPEAT_UNREAD) return;
		q->read = q->write;
		if (repeat_case == REPEAT_OK) repeat_reply(ring[at]);
		return;
	}

	CHECK(repeat_bells == 2 && hfi_number == 7 && ring[at] == 0x700321, "slumber with the next number");
	CHECK(hfi_ring_used(boot_cursor(0)) == (repeat_case == REPEAT_UNREAD ? 8u : 4u),
	    "slumber can follow an unread vote");
	if (repeat_case == REPEAT_UNREAD || repeat_case == REPEAT_DRAINED) {
		repeat_reply(0x60041e);  /* the missing answer appears only now */
	}
	q->read = q->write;
	repeat_reply(ring[at]);
}

static void
repeat_replay(enum repeat_case which)
{
	static uint32_t log[GMU_LOG_SIZE / 4];
	uint32_t vote[4], snapshot[HFI_RING_WORDS];
	struct hfi_transaction plan = { 0 }, again = { 0 };
	uint32_t *scratch = gpu_hfi_start();
	bool echoed = false;
	bool timeout = which == REPEAT_UNREAD || which == REPEAT_DRAINED;

	if (failures) return;
	CHECK(alioth_guard_tick(0) == 250, "initial callback");
	gpu_opp_service(true);
	scratch[GPU_FENCE_AT / 4] = gpu_fence = 1;
	if (which == REPEAT_OK) {
		/* End a padded request and its answer exactly at the wrap. */
		for (unsigned i = 0; i < 2; i++) {
			hfi->queue[i].write = hfi->queue[i].read = HFI_RING_WORDS - 4;
		}
	}
	if (alioth_guard_tick(250) != 250 || floor_preflight(&plan, 0) != HFI_WATCH_READY ||
	    startup_vote[2] != 1 || core_khz != ALIOTH_GPU_FLOOR_KHZ) {
		CHECK(false, "requires the confirmed 305 MHz startup");
		return;
	}
	struct hfi_cursor answers = boot_cursor(1);
	memcpy(vote, startup_vote, sizeof(vote));
	gmu_log.memory = (vm_offset_t)log;
	repeat_case = which;
	cmd_us = 0;
	cmd_model = true;
	observe_write = repeat_write;
	observe_read = repeat_read;
	bool accepted = hfi_send("host replay", HFI_GX_BW_PERF_VOTE, vote, 4, &echoed);
	observe_read = NULL;
	CHECK(vote[0] == plan.request && hfi_number == 6 && repeat_bells == 1 &&
	    hfi->queue[0].write == plan.next_write, "one planned packet, no retry");
	CHECK(floor_preflight(&again, cmd_us) == HFI_WATCH_INVALID, "cannot plan a second vote");

	/* Read the unchanged bytes behind the receiver's advanced index. */
	memcpy(snapshot, (const void *)((vm_offset_t)hfi + HFI_QUEUE_AT(1)), sizeof(snapshot));
	answers.write = hfi->queue[1].write;
	enum hfi_tx_state state = hfi_tx_poll(&plan, hakios_alioth_gpu_guard_requested(), cmd_us,
	    answers, snapshot, HFI_RING_WORDS);
	if (which == REPEAT_PANIC) {
		CHECK(!accepted && !echoed && state == HFI_TX_STOPPED && !gmu_runs && repeat_after_reset &&
		    *reg(GMU + GMU_CM3_SYSRESET) == 1, "startup sender still polls after panic reset in the model");
		return;
	}
	if (which == REPEAT_LATE) {
		CHECK(accepted && echoed && cmd_us == plan.deadline_us && state == HFI_TX_EXPIRED,
		    "exact echo at the deadline is late even when startup accepts it");
	} else if (timeout) {
		CHECK(!accepted && !echoed && state == HFI_TX_EXPIRED && cmd_us == 1000000 && gmu_talks &&
		    hfi_ring_used(boot_cursor(0)) == (which == REPEAT_UNREAD ? 4u : 0u),
		    "the same timeout with and without a consumed vote");
	} else {
		CHECK(accepted && echoed && state == HFI_TX_ACK && !plan.next_write && !answers.write, "acknowledged wrap");
	}
	bool can_follow = hfi_tx_begin(&plan, true, boot_cursor(0), HFI_PREPARE_SLUMBER, 3, cmd_us + 1, 1000);
	CHECK(can_follow == (which == REPEAT_OK) && (!can_follow || plan.request == 0x700321),
	    "only the confirmed transaction admits another message in the private model");

	/* Exercise the *existing* stop path, including the unresolved case. It
	 * has no such interlock. This is why there is no runtime switch. */
	*reg(gbif.base + GBIF_HALT_ACK) = 3;
	hakios_gpu_stop();
	CHECK(repeat_bells == 2 && hfi_number == 7 && !gmu_talks && !hfi_ring_used(boot_cursor(1)) &&
	    logged("the GMU accepts \"slumber\""), "actual driver attempts slumber even after an uncertain vote");
}

static void hfi_repeat_ok(void) { repeat_replay(REPEAT_OK); }
static void hfi_repeat_late(void) { repeat_replay(REPEAT_LATE); }
static void hfi_repeat_unread(void) { repeat_replay(REPEAT_UNREAD); }
static void hfi_repeat_drained(void) { repeat_replay(REPEAT_DRAINED); }
static void hfi_repeat_panic(void) { repeat_replay(REPEAT_PANIC); }

/*
 * Drive the runtime timer and driver with the same simulated GMU as step 17.
 * Check the packet on each doorbell and supply clock counts independently of
 * the driver's selected rate. Each scenario starts a fresh process.
 */
static uint64_t physical_touch, finger_down;
static unsigned thermal_cut, boost_wakes;
uint64_t hakios_alioth_down_at(void) { return finger_down; }
uint32_t hakios_thermal_step(uint32_t *of) { return thermal_cut; }
void hakios_alioth_wake_boost(void) { boost_wakes++; }

uint64_t
hakios_alioth_touch_at(void)
{
	return physical_touch;
}

enum clock_case {
	CLOCK_FIXED, CLOCK_FLOOR, CLOCK_LOAD, CLOCK_BUSY, CLOCK_BAD_BIN,
	CLOCK_SENSOR0, CLOCK_SENSOR1, CLOCK_REJECT, CLOCK_SILENT, CLOCK_ECHO,
	CLOCK_MISMATCH, CLOCK_STUCK, CLOCK_NO_FLOOR, CLOCK_PANIC, CLOCK_RESET_MUX, CLOCK_RESET_COUNT, CLOCK_STALE, CLOCK_LATE, CLOCK_PREFILLED, CLOCK_RING, CLOCK_UNREAD, CLOCK_FLOW, CLOCK_TOUCH, CLOCK_WRAP, CLOCK_WRAP_BAD, CLOCK_SWEEP,
	CLOCK_RECOUNT, CLOCK_RECOUNT_WRONG, CLOCK_NO_DONE, CLOCK_RECOUNT_TIMEOUT, CLOCK_COUNTER_BUSY,
	CLOCK_RESET_RECOUNT, CLOCK_FLOOR_COUNT,
	CLOCK_REARM, CLOCK_REARM_OFF, CLOCK_REARM_GPU, CLOCK_REARM_HEALTH, CLOCK_REARM_FENCE, CLOCK_REARM_NACK,
	CLOCK_FRAME, CLOCK_FRAME_HOT, CLOCK_FRAME_120, CLOCK_FRAME_OFF, CLOCK_FRAME_STALL, CLOCK_FRAME_FIXED, CLOCK_FRAME_TOP
};
static struct {
	enum clock_case scenario;
	unsigned bells, counts[8], after_reset;
	uint64_t first_pair_end;
	bool reset;
} clock_test;

static void
runtime_clock_read(vm_offset_t address)
{
	if (clock_test.scenario == CLOCK_LATE && address == GMU + GMU_CM3_FW_INIT_RESULT) cmd_us += 51000;
	if (clock_test.reset) {
		clock_test.after_reset++;
	} else if ((clock_test.scenario == CLOCK_RESET_MUX && address == GPUCC + GPUCC_DEBUG_MUX) ||
	    (clock_test.scenario == CLOCK_RESET_COUNT && address == GCC + GCC_MEASURE_STATUS) ||
	    (clock_test.scenario == CLOCK_RESET_RECOUNT && clock_test.counts[0] == 2 && address == GPUCC + GPUCC_DEBUG_MUX)) {
		clock_test.scenario = CLOCK_PANIC;
		hakios_adreno_quiesce();
		clock_test.reset = true;
	}
}

/* Independent expected rows and measured counts from the 4.8 MHz
 * reference. Four promotions, two thermal cuts and a hard floor. */
static const unsigned sweep[] = { 2, 3, 4, 5, 4, 3, 1 };

static void
runtime_clock_write(vm_offset_t address, uint32_t value)
{
	enum clock_case which = clock_test.scenario;
	unsigned limit = which == CLOCK_SWEEP ? sizeof(sweep) / sizeof(*sweep) :
	    (which == CLOCK_REARM || which == CLOCK_REARM_NACK) ? 3 : 2;

	if (clock_test.reset) {
		clock_test.after_reset++;
		return;
	}
	if (address == GCC + GCC_MEASURE_CTL && (value & MEASURE_RUN)) {
		/* With the two dividers and a 4.8 MHz reference these counts
		 * at 512 and 4096 ticks give 305.001 and 400.001 MHz. */
		static const uint32_t counts[2][2] = { { 8187, 65121 }, { 10738, 85405 } };
		unsigned n = clock_test.bells;
		CHECK(n && n <= limit, "no counter until a speed request");
		if (!n || n > limit) return;
		unsigned index = clock_test.counts[n - 1]++;
		unsigned i = index % 2;
		CHECK(index < 4 && (value & 0xfffff) == (i ? 4096u : 512u), "brief then full runtime count");
		if (n == 1 && index == 1) clock_test.first_pair_end = cmd_us;
		if (n == 1 && index == 2) {
			CHECK(cmd_us >= clock_test.first_pair_end + 50, "let the clock settle before a fresh pair");
		}
		CHECK((*reg(GPUCC + GPUCC_DEBUG_MUX) & 0xff) == GPUCC_DEBUG_GX_GFX3D &&
		    (*reg(GCC + GCC_DEBUG_MUX) & 0x3ff) == GCC_DEBUG_MUX_GPUCC, "measure the 3D core");
		bool fast = (n == 1 && which != CLOCK_FLOOR && which != CLOCK_MISMATCH) || (which == CLOCK_REARM && n == 3);
		uint32_t count = counts[fast][i != 0];
		if (which == CLOCK_SWEEP || which == CLOCK_FRAME_TOP) {
			static const uint32_t khz[] = { 0, 305000, 400000, 490000, 587000, 670000 };
			unsigned ticks = i ? 4096 : 512;
			count = (uint32_t)((uint64_t)khz[which == CLOCK_FRAME_TOP ? (n == 1 ? 5 : 1) : sweep[n-1]] * (ticks * 10 + 35) / 192000) - 1;
		}
		if (n == 1 && which == CLOCK_STALE && !i) count = counts[0][0];
		if (n == 1 && which == CLOCK_STUCK) count = counts[1][0];
		if (n == 1 && !index && (which == CLOCK_RECOUNT || which == CLOCK_RECOUNT_WRONG ||
		    which == CLOCK_RESET_RECOUNT)) count = counts[0][0];
		if (n == 1 && index >= 2 && which == CLOCK_RECOUNT_WRONG) count = counts[0][i];
		if (n == 1 && i && (which == CLOCK_RECOUNT_TIMEOUT || (which == CLOCK_NO_DONE && index == 1))) {
			*reg(GCC + GCC_MEASURE_STATUS) = 0;
			return;
		}
		if (which == CLOCK_FLOOR_COUNT) count = counts[0][0];
		*reg(GCC + GCC_MEASURE_STATUS) = MEASURE_DONE | count;
		return;
	}
	if (address != GMU + GMU_HOST2GMU_INTR_SET || value != 1) {
		boot_hfi_write(address, value);
		return;
	}
	volatile struct hfi_queue *q = &hfi->queue[0];
	const volatile uint32_t *ring = (volatile uint32_t *)((vm_offset_t)hfi + HFI_QUEUE_AT(0));
	uint32_t at = q->read;
	unsigned n = ++clock_test.bells;
	if (which == CLOCK_UNREAD && n == 2) {
		CHECK(ring[at] == 0x60041e && hfi_ring_used(boot_cursor(0)) == 8, "valid unread first command");
		at = (at + 4) % HFI_RING_WORDS;
	}
	CHECK(n <= limit && at <= HFI_RING_WORDS - 4 && q->write == (at + 4) % HFI_RING_WORDS,
	    "one four-word request per bell, no retries");
	if (at > HFI_RING_WORDS - 4 || n > limit) return;
	unsigned level = which == CLOCK_SWEEP ? sweep[n-1] : n == 1 && which != CLOCK_FLOOR ? 2 : 1;
	if (which == CLOCK_FRAME_TOP && n == 1) level = 5;
	if (which == CLOCK_REARM && n == 3) level = 2;
	CHECK(ring[at] == (((5u + n) << 20) | 0x41eu) && ring[at + 1] == 1 &&
	    ring[at + 2] == level && ring[at + 3] == 255, "runtime request %u for level %u", n, level);
	if (which == CLOCK_PANIC) {
		hakios_adreno_quiesce();
		clock_test.reset = true;
		return;
	}
	if (which == CLOCK_UNREAD && n == 1) return;
	q->read = q->write;
	if (which == CLOCK_UNREAD) {
		uint32_t delayed[] = { 0x31031e, 0x60041e, 0 };
		answer(delayed, 3);
	}
	if (which == CLOCK_SILENT && n == 1) return;  /* consumed but never answered */
	uint32_t reply[] = { 0x31031e, ring[at], 0 };
	if (which == CLOCK_ECHO && n == 1) reply[1] ^= 1;  /* right sequence, wrong command */
	if ((which == CLOCK_REJECT && n == 1) || which == CLOCK_NO_FLOOR ||
	    (which == CLOCK_REARM_NACK && n == 2)) reply[2] = 1;
	answer(reply, 3);
	*reg(GMU + GMU_GMU2HOST_INTR_INFO) |= 1;
}

static unsigned
runtime_clock_tick(unsigned ms)
{
	cmd_us = (uint64_t)ms * 1000;
	return alioth_guard_tick(ms);
}

/* Use the actual generated board, including the real step 17 echo check,
 * without enabling the diagnostic queues or boot-time clock tracing. */
static void
service_run(const char *args, bool enabled)
{
	uint32_t *scratch = gpu_hfi_start_args(args);
	if (failures) return;
	uint32_t *done = &scratch[GPU_FENCE_AT / 4];
	speed_bin = 2;
	cmd_model = true;
	cmd_us = 0;
	clock_test.scenario = CLOCK_FRAME;
	observe_write = runtime_clock_write;
	observe_read = runtime_clock_read;
	alioth_runtime_start(hakios_board());
	CHECK(hakios_alioth_gpu_guard_requested() == enabled && alioth_frame_enabled == enabled &&
	    !dvfs.touch_enabled && !alioth_hfi_watch && !logged("alioth-hfi") && !logged("alioth-opp:"),
	    "plain guard and frame vote, no touch or trace");
	CHECK(!clock_test.bells && hfi_number == 5 && boot_ack_level == 1, "boot at the floor");
	runtime_clock_tick(0);
	gpu_opp_service(true);
	gpu_fence = *done = 1;
	if (!enabled) {
		CHECK(!runtime_clock_tick(250) && !dvfs_armed && !dvfs.policy.mode && !clock_test.bells &&
		    !logged("alioth-dvfs:"), "opt-out never probes the floor or arms the timer");
		return;
	}
	CHECK(dvfs.policy.mode == ALIOTH_GPU_LOAD && dvfs.policy.max_level == 5 &&
	    runtime_clock_tick(250) == 50 && !clock_test.bells, "guarded load control, ceiling 5, idle at boot");
	cmd_us = 253000;
	alioth_frame_tag(2, true);
	gpu_fence = *done = 2;
	cmd_us = 267000;
	alioth_frame_done(2, 192000);
	CHECK(alioth_frame_submit() && dvfs.confirmed == 2 && clock_test.bells == 1,
	    "a 10 ms window server submission raises by one row");
	CHECK(!logged("alioth_gpu_guard=1:") && !logged("alioth-dvfs: current=") && !logged("alioth-dvfs: vote") &&
	    logged("armed mode=2 max=5"), "no periodic or per-change diagnostics");
	*reg(0x0c2650c0) = 0;
	runtime_clock_tick(320);
	CHECK(dvfs.policy.locked && dvfs.confirmed == 1 && clock_test.bells == 2 && logged("alioth-dvfs: locked"),
	    "a lost sensor still locks at a measured floor and reports the failure");
}

static void
clock_trace(bool fixed, bool exact, bool timeline, bool requested)
{
	uint32_t *scratch = gpu_hfi_start_args(fixed ?
	    "gpu=1 alioth_gpu_guard=1 adreno_gov=1 adreno_max=2 gpu_log_hz=1" :
	    requested ? "gpu=1 gpu_log_hz=1" : "gpu=1");
	if (failures) return;
	speed_bin = 2;
	cmd_model = true;
	cmd_us = 0;
	gpu_log = timeline;
	gpu_exact = exact;
	clock_test.scenario = CLOCK_FRAME;
	observe_write = runtime_clock_write;
	observe_read = runtime_clock_read;
	alioth_runtime_start(hakios_board());
	gpu_opp_service(true);
	uint32_t *done = &scratch[GPU_FENCE_AT / 4];
	volatile uint64_t *t = (volatile uint64_t *)((vm_offset_t)scratch + GPU_TIMES_AT);
	CHECK(alioth_frame_log == (timeline && exact && requested), "explicit exact trace only");
	CHECK(alioth_frame_enabled == (!fixed && exact), "logging never enables frame votes");
	if (!alioth_frame_log) return;
	hakios_rest_enabled = true;
	gpu_fence = *done = 1;
	gpu_timed = 1;
	runtime_clock_tick(250);
	CHECK(dvfs.confirmed == (fixed ? 2u : 1u), "verified starting level");
	cmd_us = 260000;
	alioth_frame_tag(2, true);
	t[4] = 100;
	t[5] = 100 + 192000;
	gpu_fence = *done = 2;
	cmd_us = 271000;
	unsigned before = write_count;
	gpu_times();
	CHECK(hakios_rest_gpu.ticks == 192000 && !hakios_rest_gpu.lost, "retirement counted once");
	if (fixed) CHECK(hakios_rest_gpu.level == 2, "account the confirmed rise");
	char expected[192];
	snprintf(expected, sizeof(expected), "tl: GX 2 hz=%u level=%u gen=%u\n", dvfs.measured, fixed ? 2 : 1, fixed ? 1 : 0);
	CHECK(!strcmp(clock_line, expected) && before == write_count && dvfs.measured,
	    "fence has its confirmed rate without a counter write");
	CHECK(frame_peak_us == (fixed ? 0u : 10000u), "fixed trace cannot vote");
	clock_line[0] = 0;
	alioth_frame_done(2, 100);
	alioth_frame_tag(3, false);
	alioth_frame_done(3, 100);
	CHECK(!clock_line[0], "no duplicates or background jobs");
	alioth_frame_tag(4, true);
	dvfs.transitions += 2;
	alioth_frame_done(4, 100);
	CHECK(strstr(clock_line, "tl: GX 4 hz=0 level=0 gen="), "a rate round trip cannot be counted as stable");
	alioth_frame_tag(5, true);
	cmd_us += 201000;
	alioth_frame_done(5, 100);
	CHECK(strstr(clock_line, "tl: GX 5 hz=0 level=0 gen="), "unknown when stale");
	alioth_frame_tag(6, true);
	dvfs.policy.locked = true;
	alioth_frame_done(6, 100);
	CHECK(strstr(clock_line, "tl: GX 6 hz=0 level=0 gen="), "unknown after failure");
}

static void dvfs_trace(void) { clock_trace(false, true, true, true); }
static void dvfs_trace_fixed(void) { clock_trace(true, true, true, true); }
static void dvfs_trace_off(void) { clock_trace(false, true, true, false); }
static void dvfs_trace_no_log(void) { clock_trace(false, true, false, true); }
static void dvfs_trace_inexact(void) { clock_trace(false, false, true, true); }

/* The same input at 60 Hz, on an ordinary 120 Hz boot, or after an
 * explicit frame opt-out cannot produce the experimental 1 -> 5 vote. */
static void
frame_boost(const char *args, bool fast, unsigned expected)
{
	uint32_t *scratch = gpu_hfi_start_args(args);
	if (failures) return;
	uint32_t *done = &scratch[GPU_FENCE_AT / 4];
	speed_bin = 2;
	cmd_model = true;
	cmd_us = 0;
	clock_test.scenario = expected == 5 ? CLOCK_FRAME_TOP : CLOCK_FRAME;
	observe_write = runtime_clock_write;
	observe_read = runtime_clock_read;
	alioth_runtime_start(hakios_board());
	gpu_opp_service(true);
	gpu_fence = *done = 1;
	CHECK(runtime_clock_tick(250) == 50 && !clock_test.bells && !dvfs.touch_enabled, "no speculative start");
	alioth_panel_fast = fast;
	cmd_us = 253000;
	alioth_frame_tag(2, true);
	gpu_fence = *done = 2;
	cmd_us = 264000;
	alioth_frame_done(2, fast ? 96000 : 192000);
	CHECK(alioth_frame_submit() && dvfs.confirmed == expected && clock_test.bells == (unsigned)(expected > 1) &&
	    !dvfs.policy.locked, "one verified vote on the next compositor submission, if eligible");
	CHECK(logged("adreno_frame_top=1 enabled") == dvfs.frame_top && !dvfs.touch_enabled, "independent switches");
	if (expected == 5) {
		CHECK(dvfs.measured >= 669500000 && dvfs.measured < 670500000 && clock_test.counts[0] == 2,
		    "top row requires both count windows");
		*reg(0x0c2650c0) = 0;
		runtime_clock_tick(300);
		CHECK(dvfs.policy.locked && dvfs.confirmed == 1 && clock_test.bells == 2,
		    "lost sensor overrides the hold at the ceiling");
	}
}

static void dvfs_top(void) { frame_boost("gpu=1 adreno_frame_top=1", true, 5); }
static void dvfs_top_60(void) { frame_boost("gpu=1 adreno_frame_top=1", false, 2); }
static void dvfs_top_default(void) { frame_boost("gpu=1", true, 2); }
static void dvfs_top_off(void) { frame_boost("gpu=1 adreno_frame=0 adreno_frame_top=1", true, 1); }
static void dvfs_top_bad(void) { frame_boost("gpu=1 adreno_frame_top=2", true, 2); }

/* Same fake GMU and two physical counter windows as dvfs_top. Input is
 * absolute time, whereas the synthetic command clock is in microseconds. */
static void
boost_start(const char *args)
{
	uint32_t *scratch = gpu_hfi_start_args(args);
	if (failures) return;
	speed_bin = 2;
	cmd_model = true;
	cmd_us = 0;
	clock_test.scenario = CLOCK_FRAME_TOP;
	observe_write = runtime_clock_write;
	observe_read = runtime_clock_read;
	alioth_runtime_start(hakios_board());
	gpu_opp_service(true);
	gpu_fence = scratch[GPU_FENCE_AT / 4] = 1;
	if (dvfs.policy.mode == ALIOTH_GPU_LOAD) CHECK(runtime_clock_tick(250) == 50 && !clock_test.bells, "idle floor");
	dvfs.touch_cutoff = 0;
}

static void
boost_down(void)
{
	boost_start("gpu=1 adreno_boost=64");
	nanoseconds_to_absolutetime(250010000, &finger_down);
	cmd_us = 250020;
	CHECK(hakios_alioth_gpu_boost_tick() && !clock_test.bells, "defer a same-ms contact");
	cmd_us += 1000;
	CHECK(!hakios_alioth_gpu_boost_tick() && clock_test.bells == 1 && clock_test.counts[0] == 2 &&
	    dvfs.confirmed == 5 && dvfs.measured > 669500000 && logged("alioth-boost: down") &&
	    boost.downs == 1 && !boost.blocked && !boost.late, "fresh contact, one verified 1 to 5 transition");
	CHECK(!hakios_alioth_gpu_boost_tick() && boost.downs == 1, "coalesced callback");
	CHECK(boost_active(314009) && !boost_active(314010), "hold is measured from DOWN");
	runtime_clock_tick(301);
	CHECK(dvfs.confirmed == 5 && !dvfs.policy.idle_ms, "timer observes the active request");
	runtime_clock_tick(351);
	runtime_clock_tick(401);
	CHECK(clock_test.bells == 2 && dvfs.confirmed == 1 && !dvfs.policy.locked, "normal idle release");
}

static void
boost_pair(void)
{
	boost_start("gpu=1 adreno_boost=64");
	cmd_us = 251000;
	CHECK(alioth_boost_submit() && !clock_test.bells, "first compositor job");
	cmd_us += 12000;
	CHECK(alioth_boost_submit() && !clock_test.bells, "12ms does not qualify");
	cmd_us += 11999;
	CHECK(alioth_boost_submit() && dvfs.confirmed == 5 && boost.pairs == 1 && logged("alioth-boost: pair"),
	    "11999us qualifies");
	for (unsigned i = 0; i < 10; ++i) {
		cmd_us += 8100;
		CHECK(alioth_boost_submit(), "subsequent draw");
	}
	CHECK(clock_test.bells == 1 && boost.pairs == 1 && !boost_active(cmd_us), "no endless light-work hold");
	cmd_us += 12000;
	CHECK(alioth_boost_submit(), "quiet gap");
	cmd_us += 5000;
	CHECK(alioth_boost_submit() && boost.pairs == 2 && boost_active(cmd_us), "new burst");
}

static void
boost_block(void)
{
	boost_start("gpu=1 adreno_boost=64");
	cmd_us = 260000;
	nanoseconds_to_absolutetime(261000000, &finger_down);
	CHECK(!hakios_alioth_gpu_boost_tick() && !boost.downs, "future input");
	cmd_us = 330000;
	CHECK(!hakios_alioth_gpu_boost_tick() && !clock_test.bells && !boost.start, "expired event");
	thermal_cut = 1;
	nanoseconds_to_absolutetime(331000000, &finger_down);
	cmd_us = 331500;
	CHECK(!hakios_alioth_gpu_boost_tick() && !clock_test.bells && !boost.start, "thermal=2 has priority");
	thermal_cut = 0;
	*reg(0x0c2650c0) = TSENS_VALID | 660;
	nanoseconds_to_absolutetime(332000000, &finger_down);
	cmd_us = 332500;
	CHECK(!hakios_alioth_gpu_boost_tick() && dvfs.policy.ceiling == 1 && !clock_test.bells, "warm sensor veto");
	*reg(0x0c2650c0) = 0;
	runtime_clock_tick(350);
	CHECK(dvfs.policy.locked && !clock_test.bells, "lost sensor overrides the hold");
}

static void
boost_busy(void)
{
	boost_start("gpu=1 adreno_boost=64");
	gpu_fence++;
	cmd_us = 251000;
	CHECK(alioth_boost_submit(), "first job");
	cmd_us += 6000;
	CHECK(alioth_boost_submit() && boost_wakes == 1 && !clock_test.bells, "unadvanced queue retries off caller");
	cmd_us += 7000;
	CHECK(!hakios_alioth_gpu_boost_tick() && !clock_test.bells && boost.blocked == 1, "bounded retry, stalled queue");
	rest_policy_prepared = true;
	nanoseconds_to_absolutetime(265000000, &finger_down);
	cmd_us += 1000;
	CHECK(!hakios_alioth_gpu_boost_tick() && !boost.downs, "no vote during sleep");
	rest_policy_prepared = false;
	__atomic_store_n(&dvfs_quiesced, true, __ATOMIC_RELEASE);
	CHECK(!hakios_alioth_gpu_boost_tick() && !clock_test.bells && !boost.downs, "late callback after stop");
}

static void
boost_cap(void)
{
	boost_start("gpu=1 adreno_max=2 adreno_boost=64");
	clock_test.scenario = CLOCK_FRAME;
	cmd_us = 251000;
	nanoseconds_to_absolutetime(cmd_us * 1000, &finger_down);
	CHECK(!hakios_alioth_gpu_boost_tick() && clock_test.bells == 1 && dvfs.confirmed == 2 &&
	    dvfs.policy.ceiling == 2 && !boost.blocked, "the requested cap stays authoritative");
	thermal_cut = 1;
	runtime_clock_tick(301);
	CHECK(!boost.start && dvfs.policy.idle_ms == 50, "thermal cut cancels the tail");
	runtime_clock_tick(351);
	CHECK(dvfs.confirmed == 1 && !dvfs.policy.locked, "normal idle clock after thermal veto");
}

static void
boost_progress(void)
{
	boost_start("gpu=1 adreno_boost=64");
	uint32_t *done = (uint32_t *)((uintptr_t)core_scratch.memory + GPU_FENCE_AT);
	gpu_fence += 2;
	cmd_us = 255000;
	nanoseconds_to_absolutetime(cmd_us * 1000, &finger_down);
	CHECK(hakios_alioth_gpu_boost_tick() && !clock_test.bells, "pending without progress");
	*done = gpu_fence - 1;
	cmd_us += 1000;
	CHECK(!hakios_alioth_gpu_boost_tick() && clock_test.bells == 1 && dvfs.confirmed == 5 &&
	    !boost.blocked && !boost.late, "advancing queue permits the deferred vote");
}

static void boost_bad(void) { boost_start("gpu=1 adreno_boost=501"); CHECK(!hakios_alioth_gpu_boost_enabled(), "out of range"); }
static void boost_off(void) { boost_start("gpu=1"); CHECK(!hakios_alioth_gpu_boost_enabled(), "default off"); }
static void boost_fixed(void) {
	boost_start("alioth_gpu_guard=1 adreno_gov=1 adreno_max=5 adreno_boost=64");
	CHECK(!hakios_alioth_gpu_boost_enabled(), "fixed trial is independent");
}

static void dvfs_default(void) { service_run("gpu=1", true); }
static void dvfs_disabled(void) { service_run("gpu=1 adreno_gov=0", false); }

static void
dvfs_overrides(void)
{
	board = "alioth";
	looked = false;
	found = NULL;
	const struct hakios_board *b = hakios_board();
	CHECK(b && b->gpu.governor_max == 5, "generated governor ceiling");
	if (!b) return;
	struct hakios_board other = *b;
	other.name = "other";
	boot_args = "gpu=1";
	CHECK(!alioth_service_cap(&other, true) && !alioth_service_cap(b, false), "board and automatic start only");
	const char *off[] = { "adreno_speed=1", "adreno_speed=2", "adreno_only=21", "adreno_dirty=1",
	    "adreno_gov=1", "adreno_gov=2", "alioth_hfi_watch=1", "alioth_gpu_guard=0", "alioth_gpu_guard=1",
	    "alioth_tsens=1", "adreno_max=0", "adreno_max=6" };
	for (unsigned i = 0; i < sizeof(off) / sizeof(*off); i++) {
		boot_args = off[i];
		CHECK(!alioth_service_cap(b, true), "no implicit policy with %s", boot_args);
	}
	boot_args = "gpu=1 adreno_max=2 adreno_frame=0";
	alioth_default_cap = alioth_service_cap(b, true);
	CHECK(alioth_default_cap == 2 && !alioth_runtime_frame_requested(), "explicit lower cap and frame opt-out");
}

/* Longer than even a thermal stop. A hard lock has no release path. */
static void
runtime_hard_lock(unsigned ms)
{
	unsigned bells = clock_test.bells;
	for (unsigned i = 1; i <= 250; ++i) runtime_clock_tick(ms + 50 * i);
	CHECK(dvfs.policy.locked && clock_test.bells == bells && !logged("alioth-dvfs: recovered"),
	    "no new vote after a hard failure, even with good sensors");
}

/* Interrupt a healthy L2 vote with a 201 ms gap. A transient sampling
 * failure needs its own normal HFI acknowledgement at L1. Reusing a
 * terminal fallback would leave a hole in the very next vote sequence. */
static void
runtime_rearm(enum clock_case which, uint32_t *done)
{
	dvfs_ticks += 900000;
	*done = ++gpu_fence;
	runtime_clock_tick(300);
	CHECK(clock_test.bells == 1 && dvfs.confirmed == 2 && dvfs.epoch.acknowledged == 6, "verified first promotion");
	runtime_clock_tick(501);
	unsigned bells = which == CLOCK_REARM_NACK ? 3 : 2;
	CHECK(dvfs.policy.locked && !dvfs_blocked && dvfs.confirmed == 1 && hakios_adreno_core_mhz() == 305 &&
	    clock_test.bells == bells && logged("alioth-dvfs: locked"), "late poll returns to a measured floor");
	if (which == CLOCK_REARM_NACK) {
		CHECK(dvfs.epoch.failed && clock_test.counts[1] == 0 && clock_test.counts[2] == 2,
		    "failed L1 request allows only a terminal fallback");
	} else if (which != CLOCK_REARM_OFF) {
		CHECK(logged("condition=timer-gap gap_ms=201 sample_gap_ms=201 age_ms=") &&
		    logged("valid=3 temp=420/430 prior=2 target=2"), "trip records timing, sensors and previous vote");
		CHECK(dvfs.epoch.acknowledged == 7 && !dvfs.epoch.failed && clock_test.counts[1] == 2,
		    "cooldown floor belongs to the normal HFI epoch");
	}
	for (unsigned i = 1; i <= 40; ++i) {
		if (i == 20) {
			if (which == CLOCK_REARM_GPU) alioth_runtime_fault();
			if (which == CLOCK_REARM_HEALTH) gpu_health_started = false;
			if (which == CLOCK_REARM_FENCE) *done = gpu_fence + 1;
		}
		if (i == 40) *done = ++gpu_fence;  /* cooling progress cannot pay for a later promotion */
		runtime_clock_tick(501 + 50 * i);
		if (i == 20) {
			gpu_health_started = true;
			*done = gpu_fence;
		}
		if (i < 40) CHECK(dvfs.policy.locked && dvfs.confirmed == 1 && clock_test.bells == bells, "cooling %u", i);
	}
	if (which != CLOCK_REARM) {
		runtime_hard_lock(2501);
		CHECK(dvfs.confirmed == 1 && clock_test.bells == bells,
		    "a disabled guard or hardware fault during cooling stays locked");
		return;
	}
	CHECK(!dvfs.policy.locked && dvfs.policy.ceiling == 2 && dvfs.policy.target == 1 &&
	    dvfs.confirmed == 1 && logged("alioth-dvfs: recovered count=1 locked_ms=2000"), "forty good ticks reopen only L2");
	dvfs_ticks += 900000;
	runtime_clock_tick(2551);
	CHECK(clock_test.bells == 2 && dvfs.confirmed == 1 && dvfs.policy.target == 1,
	    "even an empty queue with high utilisation needs a new completion");
	dvfs_ticks += 900000;
	*done = ++gpu_fence;
	runtime_clock_tick(2601);
	CHECK(clock_test.bells == 3 && clock_test.counts[2] == 2 && dvfs.confirmed == 2 &&
	    hfi_number == 8 && dvfs.epoch.acknowledged == 8 && !dvfs.epoch.failed && canary_whole(),
	    "first fresh fence promotes one row without skipping an HFI sequence");
}

static void
runtime_clock(enum clock_case which)
{
	uint32_t *scratch = gpu_hfi_start();
	if (failures) return;
	uint32_t *done = &scratch[GPU_FENCE_AT / 4];
	struct gpu_opp_v1 boot = gpu_opp;
	speed_bin = which == CLOCK_BAD_BIN ? 255 : 2;
	alioth_hfi_watch = false;
	bool frame_case = which >= CLOCK_FRAME;
	bool rearm = which >= CLOCK_REARM && which <= CLOCK_REARM_NACK;
	if (which == CLOCK_FRAME_OFF) gpu_exact = 0;
	boot_args = which == CLOCK_REARM_OFF ? "alioth_gpu_guard=1 adreno_gov=2 adreno_max=5 adreno_rearm=0" :
	    which == CLOCK_REARM ? "alioth_gpu_guard=1 adreno_gov=2 adreno_max=5" :
	    rearm ? "alioth_gpu_guard=1 adreno_gov=2 adreno_max=5 adreno_rearm=1" :
	    which == CLOCK_FRAME_FIXED ? "alioth_gpu_guard=1 adreno_gov=1 adreno_max=2 adreno_frame=1" :
	    frame_case ? "alioth_gpu_guard=1 adreno_gov=2 adreno_max=2 adreno_frame=1" :
	    which == CLOCK_SWEEP ? "alioth_gpu_guard=1 adreno_gov=2 adreno_max=5" :
	    which == CLOCK_TOUCH ? "alioth_gpu_guard=1 adreno_gov=2 adreno_max=2 adreno_touch=1" :
	    (which == CLOCK_LOAD || which == CLOCK_FLOW) ? "alioth_gpu_guard=1 adreno_gov=2 adreno_max=2" :
	    which == CLOCK_FLOOR ? "alioth_gpu_guard=1 adreno_gov=1 adreno_max=1" :
	    "alioth_gpu_guard=1 adreno_gov=1 adreno_max=2";
	cmd_model = true;
	cmd_us = 0;
	clock_test.scenario = which;
	observe_write = runtime_clock_write;
	observe_read = runtime_clock_read;
	alioth_runtime_start(hakios_board());
	runtime_clock_tick(0);
	CHECK(!clock_test.bells && hfi_number == 5 && boot_ack_level == 1, "no vote before service readiness");
	gpu_opp_service(true);
	gpu_fence = 1;
	*done = which == CLOCK_BUSY ? 0 : 1;
	if (which == CLOCK_PREFILLED) {
		uint32_t future[] = { 0x31031e, 0x70041e, 0 };
		answer(future, 3);
	}
	if (which == CLOCK_WRAP || which == CLOCK_WRAP_BAD) {
		hfi_number = HFI_VOTE_LAST;
		dvfs.epoch.acknowledged = hfi_number;
		dvfs.epoch.last_us = 200000;
		dvfs.epoch.command_end = hfi->queue[0].read;
		dvfs.epoch.answer_end = hfi->queue[1].read;
		if (which == CLOCK_WRAP_BAD) dvfs.epoch.answer_end ^= 4;
	}
	if (which == CLOCK_COUNTER_BUSY) *reg(GCC + GCC_MEASURE_CTL) = MEASURE_RUN;
	CHECK(alioth_frame_enabled == (frame_case && which != CLOCK_FRAME_OFF && which != CLOCK_FRAME_FIXED),
	    "frame samples require load mode, exact time and opt in");
	unsigned period = runtime_clock_tick(250);
	if (rearm) {
		CHECK(period == 50 && !clock_test.bells, "load baseline at L1");
		runtime_rearm(which, done);
		return;
	}
	if (which == CLOCK_FRAME_OFF) {
		CHECK(!clock_test.bells && !logged("frame_us="), "inexact CP stamps cannot change the policy");
		return;
	}
	if (alioth_frame_enabled) {
		CHECK(period == 50 && !clock_test.bells, "baseline with no frame");
		cmd_us = 100000;
		alioth_frame_tag(3, true);
		alioth_frame_done(3, 230400);
		cmd_us = 145000;
		alioth_frame_tag(4, true);
		alioth_frame_done(4, 19200);
		CHECK(!alioth_frame_peak(151), "a short job cannot refresh old demand");
		alioth_frame_tag(5, true);
		alioth_frame_done(5, 211200);
		CHECK(alioth_frame_peak(150) == 12000 && alioth_frame_peak(151) == 11000,
		    "expiry of the maximum leaves a fresh smaller slow job");
		frame_peak_us = frame_latest_slow_us = 0;
		cmd_us = 252000;
		alioth_frame_tag(2, true);
		alioth_frame_tag(2 + GPU_TIMES, false);
		alioth_frame_done(2, 320000);
		alioth_frame_tag(3, false);
		alioth_frame_done(3, 320000);
		CHECK(!frame_peak_us, "reused slots and background work cannot vote");
		alioth_frame_tag(2, true);
		alioth_frame_done(2, 190000);
		alioth_frame_done(2, 380000);
		CHECK(frame_peak_us == 9895 && !alioth_frame_peak(303) && alioth_frame_submit() &&
		    !clock_test.bells, "smaller duration, duplicate and expired result");
		if (which == CLOCK_FRAME_120) {
			alioth_panel_fast = true;
			frame_peak_us = 0;
		}
		/* Exercise the actual CP timing collector. The same completion
		 * can arrive on either a stats read or the next submission. */
		volatile uint64_t *t = (volatile uint64_t *)((vm_offset_t)scratch + GPU_TIMES_AT);
		unsigned ticks = which == CLOCK_FRAME_120 ? 96000 : 192000;
		alioth_frame_tag(2, true);
		t[4] = 100000;
		t[5] = 100000 + ticks;
		gpu_fence = 2;
		*done = 2;
		cmd_us = 267000;
		gpu_times();
		CHECK(frame_peak_us == ticks * 10 / 192 && !clock_test.bells, "statistics alone never issue a vote");
		if (which == CLOCK_FRAME_HOT) {
			*reg(0x0c2630dc) = TSENS_VALID | (10 * ALIOTH_GPU_HOT + 100);
			CHECK(alioth_frame_submit() && dvfs.policy.locked && !clock_test.bells, "fresh heat check overrides submission");
			return;
		}
		if (which == CLOCK_FRAME_STALL) {
			dvfs.completed = 2;
			gpu_fence = 3;
			CHECK(alioth_frame_submit() && !dvfs.policy.locked && !clock_test.bells, "no progress, no boost");
			return;
		}
		alioth_frame_tag(3, true);
		CHECK(alioth_frame_submit() && dvfs.confirmed == 2 && clock_test.bells == 1 &&
		    logged(which == CLOCK_FRAME_120 ? "frame_us=5000 frame_hz=120 frame_hold=1" :
		    "frame_us=10000 frame_hz=60 frame_hold=1"), "next submission sees slow work before the timer");
		alioth_frame_done(3, 290000);
		CHECK(!frame_peak_us, "previous speed's sample cannot boost twice");
		cmd_us = 289000;
		alioth_frame_tag(4, true);
		alioth_frame_done(4, 192000);
		runtime_clock_tick(300);
		CHECK(frame_peak_us == 10000 && clock_test.bells == 1,
		    "an early tick after a boost cannot consume the next sample");
		for (unsigned ms = 350; ms <= 550; ms += 50) {
			runtime_clock_tick(ms);
			CHECK(dvfs.confirmed == 2 && clock_test.bells == 1, "no downshift during hold");
		}
		runtime_clock_tick(600);
		runtime_clock_tick(650);
		CHECK(dvfs.confirmed == 1 && clock_test.bells == 2 && !dvfs.policy.locked, "idle after hold");
		return;
	}
	if (which == CLOCK_SWEEP) {
		CHECK(!clock_test.bells && period == 50, "baseline only");
		for (unsigned i = 0; i < sizeof(sweep) / sizeof(*sweep); i++) {
			if (i == 4) *reg(0x0c2630dc) = TSENS_VALID | (10 * ALIOTH_GPU_HOT);
			if (i == 6) *reg(0x0c2650c0) = TSENS_VALID | (10 * ALIOTH_GPU_HOT + 100);
			dvfs_ticks += 900000;
			*done = ++gpu_fence;
			runtime_clock_tick(300 + i * 50);
			CHECK(clock_test.bells == i + 1 && dvfs.confirmed == sweep[i] && clock_test.counts[i] == 2,
			    "two clock counts and a confirmed row at step %u", i);
		}
		CHECK(!dvfs_blocked && dvfs.policy.locked && dvfs.confirmed == 1 && dvfs.epoch.acknowledged == 12 && !dvfs.epoch.failed,
		    "hard trip locks to a measured floor despite heavy load");
		*reg(0x0c2630dc) = *reg(0x0c2650c0) = TSENS_VALID | 400;
		dvfs_ticks += 900000;
		runtime_clock_tick(650);
		for (unsigned ms = 700; ms < 10650; ms += 50) runtime_clock_tick(ms);
		CHECK(dvfs.policy.locked && clock_test.bells == 7 && dvfs.confirmed == 1, "no early release after STOP");
		runtime_clock_tick(10650);
		CHECK(!dvfs.policy.locked && dvfs.policy.ceiling == 2 && dvfs.confirmed == 1 && clock_test.bells == 7 &&
		    canary_whole(), "ten seconds after first cool reading, no automatic boost");
		return;
	}
	if (which == CLOCK_WRAP_BAD) {
		CHECK(!clock_test.bells && dvfs.policy.locked && hfi_number == HFI_VOTE_LAST,
		    "no vote after ambiguous wrap");
		return;
	}
	if (which == CLOCK_WRAP) {
		CHECK(clock_test.bells == 1 && hfi_number == 6 && dvfs.epoch.acknowledged == 6 &&
		    logged("rollover previous=4093 next=6") && dvfs.confirmed == 2, "reply verified across epoch");
		return;
	}
	if (which == CLOCK_FLOW) {
		gpu_fence = 4;
		dvfs_ticks += 900000;
		runtime_clock_tick(300);
		CHECK(!clock_test.bells, "no progress yet");
		dvfs_ticks += 1000;
		runtime_clock_tick(350);
		CHECK(!clock_test.bells, "never reward a stalled queue");
		*done = 2;
		runtime_clock_tick(400);
		CHECK(clock_test.bells == 1 && dvfs.confirmed == 2 && logged("advance=1 full=1 touch=0"),
		    "backlog with progress can promote between submissions");
		*done = 4;
		runtime_clock_tick(450);
		runtime_clock_tick(500);
		CHECK(clock_test.bells == 2 && dvfs.confirmed == 1 && !dvfs.policy.locked, "idle releases the vote");
		return;
	}
	if (which == CLOCK_TOUCH) {
		uint64_t half;
		nanoseconds_to_absolutetime(500 * NSEC_PER_MSEC, &half);
		CHECK(!dvfs_recent(0, 0) && !dvfs_recent(2, 1) && !dvfs_recent(1, 1 + half) &&
		    dvfs_recent(1, half), "half-second real touch window, no boot or future event");
		cmd_us = 251000;
		CHECK(alioth_runtime_new_touch() && !clock_test.bells, "no finger yet");
		physical_touch = mach_absolute_time();
		CHECK(alioth_runtime_new_touch() && clock_test.bells == 1 && dvfs.confirmed == 2 && logged("touch=1"),
		    "first active submission boosts within the timer interval");
		runtime_clock_tick(300);
		physical_touch = 0;
		runtime_clock_tick(350);
		runtime_clock_tick(400);
		CHECK(clock_test.bells == 2 && dvfs.confirmed == 1 && !dvfs.policy.locked, "release after idle");
		return;
	}
	if (which == CLOCK_LATE || which == CLOCK_PREFILLED) {
		CHECK(!clock_test.bells && hfi_number == 5 && dvfs.policy.locked && !dvfs_blocked && dvfs.confirmed == 1,
		    "stale sensor or pre-filled answer cannot publish any command");
		return;
	}
	if (which == CLOCK_RING) {
		cmd_us = 349000;
		CHECK(alioth_runtime_ring_ok() && clock_test.bells == 1, "ring is still allowed");
		cmd_us = 350000;
		CHECK(alioth_runtime_ring_ok() && dvfs.policy.locked && dvfs.confirmed == 1 && clock_test.bells == 2,
		    "long ring wait releases the boost");
		runtime_hard_lock(350);
		return;
	}
	if (which == CLOCK_BAD_BIN) {
		runtime_clock_tick(300);
		CHECK(!clock_test.bells && hfi_number == 5, "unsupported fuse bin cannot vote");
		return;
	}
	if (which == CLOCK_PANIC || which == CLOCK_RESET_MUX || which == CLOCK_RESET_COUNT || which == CLOCK_RESET_RECOUNT) {
		CHECK(clock_test.reset && !gmu_runs && *reg(GMU + GMU_CM3_SYSRESET) == 1, "quiesced at the bell");
		CHECK(!runtime_clock_tick(300) && clock_test.bells == 1 && !clock_test.after_reset,
		    "no polling, measurement or fallback after reset");
		return;
	}
	if (which == CLOCK_BUSY || which == CLOCK_LOAD) {
		CHECK(period == 50 && !clock_test.bells, "no raise on a pending fence or first load sample");
		if (which == CLOCK_LOAD) {
			dvfs_ticks += 900000;  /* 93.75% of 50 ms at 19.2 MHz */
			gpu_fence++;
		}
		*done = gpu_fence;
		period = runtime_clock_tick(300);
	}
	if (which == CLOCK_RECOUNT || which == CLOCK_NO_DONE) {
		CHECK(clock_test.bells == 1 && clock_test.counts[0] == 4 && !dvfs.policy.locked &&
		    dvfs.confirmed == 2 && hfi_number == 6 && dvfs.epoch.acknowledged == 6 &&
		    logged("second=ok") && logged(which == CLOCK_RECOUNT ? "first=windows-apart" : "first=long-no-done"),
		    "fresh pair passes on a single ACK and one epoch advance");
		CHECK(!(*reg(GCC + GCC_MEASURE_CTL) & MEASURE_RUN) && canary_whole(), "counter restored");
		runtime_clock_tick(300);
		CHECK(clock_test.bells == 1 && clock_test.counts[0] == 4, "no further vote or measurement");
		return;
	}
	if (which == CLOCK_COUNTER_BUSY || which == CLOCK_FLOOR_COUNT) {
		CHECK(clock_test.bells == 2 && dvfs_blocked && !dvfs.confirmed && dvfs.policy.locked,
		    "unverifiable fallback cannot run");
		runtime_hard_lock(250);
		if (which == CLOCK_COUNTER_BUSY) {
			CHECK(!clock_test.counts[0] && !clock_test.counts[1] && logged("first=counter-busy") &&
			    *reg(GCC + GCC_MEASURE_CTL) == MEASURE_RUN, "busy counter untouched");
		} else {
			CHECK(clock_test.counts[0] == 4 && clock_test.counts[1] == 2, "no second pair on fallback");
		}
		return;
	}
	bool fault = which == CLOCK_UNREAD || which == CLOCK_REJECT || which == CLOCK_SILENT || which == CLOCK_ECHO ||
	    which == CLOCK_MISMATCH || which == CLOCK_STUCK || which == CLOCK_NO_FLOOR || which == CLOCK_STALE ||
	    which == CLOCK_RECOUNT_WRONG || which == CLOCK_RECOUNT_TIMEOUT;
	if (fault) {
		CHECK(clock_test.bells == 2 && logged("alioth-dvfs: locked"), "one floor attempt and lock on failure");
		unsigned first = which == CLOCK_MISMATCH ? 2 :
		    which == CLOCK_STUCK || which == CLOCK_STALE || which == CLOCK_RECOUNT_WRONG || which == CLOCK_RECOUNT_TIMEOUT ? 4 : 0;
		if (which == CLOCK_MISMATCH || which == CLOCK_RECOUNT_WRONG) {
			CHECK(logged("check=wrong-rate"), "a coherent wrong row cannot pass");
		}
		if (which == CLOCK_RECOUNT_TIMEOUT) {
			CHECK(logged("second=long-no-done") && cmd_us - 250000 < 5500, "two misses share the polling budget");
		}
		CHECK(clock_test.counts[0] == first, "only an acknowledged vote may start measurement");
	} else {
		CHECK(period == 50 && clock_test.bells == 1 && clock_test.counts[0] == 2, "one confirmed vote");
		CHECK(which == CLOCK_FLOOR || logged("alioth-dvfs: vote level=2"), "confirmed second level");
	}
	bool sensor = which == CLOCK_SENSOR0 || which == CLOCK_SENSOR1;
	if (sensor) {
		*reg(which == CLOCK_SENSOR0 ? 0x0c2630dc : 0x0c2650c0) = 0;
		runtime_clock_tick(300);
		CHECK(clock_test.bells == 2, "loss of either sensor requests the floor");
		*reg(0x0c2630dc) = TSENS_VALID | 420;
		*reg(0x0c2650c0) = TSENS_VALID | 430;
	}
	runtime_clock_tick(350);
	runtime_clock_tick(400);
	unsigned expected = fault || sensor || which == CLOCK_LOAD ? 2 : 1;
	CHECK(clock_test.bells == expected && hfi_number == 5 + expected, "exact sequence, no retries");
	if (expected == 2) {
		CHECK(clock_test.counts[1] == (which == CLOCK_NO_FLOOR ? 0u : 2u),
		    "only measure the floor after an affirmative reply");
	}
	if (fault) runtime_hard_lock(400);
	if (which == CLOCK_NO_FLOOR) {
		CHECK(dvfs_blocked && !dvfs.confirmed && !dvfs.measured && !hakios_adreno_core_mhz(),
		    "no claimed floor following a second refusal");
		CHECK(!hakios_gpu_submit(NULL, NULL, 0, false) && !hakios_gpu_recover(), "no further submissions or recovery");
	} else if (fault || sensor) {
		CHECK(!dvfs_blocked && dvfs.policy.locked && dvfs.confirmed == 1 && hakios_adreno_core_mhz() == 305,
		    "positive fallback requires the measured floor and locks it");
	}
	CHECK(!memcmp(&gpu_opp, &boot, sizeof(boot)) && canary_whole(), "startup evidence and HFI bounds intact");
}

static void dvfs_rearm(void) { runtime_clock(CLOCK_REARM); }
static void dvfs_rearm_off(void) { runtime_clock(CLOCK_REARM_OFF); }
static void dvfs_rearm_gpu(void) { runtime_clock(CLOCK_REARM_GPU); }
static void dvfs_rearm_health(void) { runtime_clock(CLOCK_REARM_HEALTH); }
static void dvfs_rearm_fence(void) { runtime_clock(CLOCK_REARM_FENCE); }
static void dvfs_rearm_nack(void) { runtime_clock(CLOCK_REARM_NACK); }
static void dvfs_recount(void) { runtime_clock(CLOCK_RECOUNT); }
static void dvfs_recount_wrong(void) { runtime_clock(CLOCK_RECOUNT_WRONG); }
static void dvfs_no_done(void) { runtime_clock(CLOCK_NO_DONE); }
static void dvfs_recount_timeout(void) { runtime_clock(CLOCK_RECOUNT_TIMEOUT); }
static void dvfs_counter_busy(void) { runtime_clock(CLOCK_COUNTER_BUSY); }
static void dvfs_reset_recount(void) { runtime_clock(CLOCK_RESET_RECOUNT); }
static void dvfs_floor_count(void) { runtime_clock(CLOCK_FLOOR_COUNT); }
static void dvfs_frame(void) { runtime_clock(CLOCK_FRAME); }
static void dvfs_frame_hot(void) { runtime_clock(CLOCK_FRAME_HOT); }
static void dvfs_frame_120(void) { runtime_clock(CLOCK_FRAME_120); }
static void dvfs_frame_off(void) { runtime_clock(CLOCK_FRAME_OFF); }
static void dvfs_frame_stall(void) { runtime_clock(CLOCK_FRAME_STALL); }
static void dvfs_frame_fixed(void) { runtime_clock(CLOCK_FRAME_FIXED); }
static void dvfs_stale(void) { runtime_clock(CLOCK_STALE); }
static void dvfs_reset_mux(void) { runtime_clock(CLOCK_RESET_MUX); }
static void dvfs_reset_count(void) { runtime_clock(CLOCK_RESET_COUNT); }
static void dvfs_unread(void) { runtime_clock(CLOCK_UNREAD); }
static void dvfs_late(void) { runtime_clock(CLOCK_LATE); }
static void dvfs_prefilled(void) { runtime_clock(CLOCK_PREFILLED); }
static void dvfs_ring(void) { runtime_clock(CLOCK_RING); }
static void dvfs_touch(void) { runtime_clock(CLOCK_TOUCH); }
static void dvfs_flow(void) { runtime_clock(CLOCK_FLOW); }
static void dvfs_wrap(void) { runtime_clock(CLOCK_WRAP); }
static void dvfs_wrap_bad(void) { runtime_clock(CLOCK_WRAP_BAD); }
static void dvfs_sweep(void) { runtime_clock(CLOCK_SWEEP); }
static void dvfs_fixed(void) { runtime_clock(CLOCK_FIXED); }
static void dvfs_floor(void) { runtime_clock(CLOCK_FLOOR); }
static void dvfs_load(void) { runtime_clock(CLOCK_LOAD); }
static void dvfs_busy(void) { runtime_clock(CLOCK_BUSY); }
static void dvfs_bad_bin(void) { runtime_clock(CLOCK_BAD_BIN); }
static void dvfs_sensor0(void) { runtime_clock(CLOCK_SENSOR0); }
static void dvfs_sensor1(void) { runtime_clock(CLOCK_SENSOR1); }
static void dvfs_reject(void) { runtime_clock(CLOCK_REJECT); }
static void dvfs_silent(void) { runtime_clock(CLOCK_SILENT); }
static void dvfs_echo(void) { runtime_clock(CLOCK_ECHO); }
static void dvfs_mismatch(void) { runtime_clock(CLOCK_MISMATCH); }
static void dvfs_stuck(void) { runtime_clock(CLOCK_STUCK); }
static void dvfs_no_floor(void) { runtime_clock(CLOCK_NO_FLOOR); }
static void dvfs_panic(void) { runtime_clock(CLOCK_PANIC); }

/* an answer of two words has no verdict: it is not a yes; one of three with a 0 in its third is */
static void
short_answer(void)
{
	uint32_t verdict = 0, two[2] = { HFI_ANSWER << 16 | 2 << 8 | HFI_PERF_TABLE, 5u << 20 },
	         three[3] = { HFI_ANSWER << 16 | 3 << 8 | HFI_PERF_TABLE, 6u << 20, 0 };
	bool answered;

	queues();
	answer(two, 2);
	answered = hfi_receive(1, 5, &verdict, NULL);
	CHECK(!(answered && verdict == 0), "an answer of two words is not taken for a yes (answered %d, verdict %#x)", answered,
	    verdict);
	CHECK(hfi->queue[1].read == hfi->queue[1].write, "it is read past");
	verdict = ~0u;
	answer(three, 3);
	CHECK(hfi_receive(1, 6, &verdict, NULL) && verdict == 0, "one of three words with a 0 is (verdict %#x)", verdict);
}

static void
vote_observation(void)
{
	const uint32_t n = 0xfffu, request = n << 20 | 4 << 8 | HFI_GX_BW_PERF_VOTE;
	uint32_t reply[] = { HFI_ANSWER << 16 | 3 << 8 | HFI_GX_BW_PERF_VOTE, request, 0 }, verdict;
	struct hfi_observation o = { .request = request };
	const unsigned size = HFI_QUEUE_WORDS;

	queues();
	boot_args = "alioth_hfi_trace=1";
	CHECK(!hfi_observe_vote(HFI_GX_BW_PERF_VOTE, 4), "other boards");
	looked = true;
	found = &sensor_board;
	CHECK(hfi_observe_vote(HFI_GX_BW_PERF_VOTE, 4) && !hfi_observe_vote(HFI_START, 4) &&
	    !hfi_observe_vote(HFI_GX_BW_PERF_VOTE, 1), "only the speed vote");
	boot_args = "";
	CHECK(!hfi_observe_vote(HFI_GX_BW_PERF_VOTE, 4), "default off");
	CHECK(hfi_vote_fits(size, 0, 0) && hfi_vote_fits(size, 4, size - 4), "empty and wrapped writes");
	CHECK(!hfi_vote_fits(size, 0, size - 4) && !hfi_vote_fits(size, 4, 0), "keep a gap");
	CHECK(!hfi_vote_fits(size, 1, 0) && !hfi_vote_fits(size, size, 0) &&
	    !hfi_vote_fits(0, 0, 0) && !hfi_vote_fits(size, 0, size), "invalid queues");
	hfi->queue[1].read = hfi->queue[1].write = size - 4;
	answer(reply, 3);
	CHECK(hfi_receive(1, n, &verdict, &o) && hfi_observed_echo(&o) &&
	    hfi->queue[1].read == 0 && !verdict, "full echoed request at a wrap");
	answer(reply, 3);
	CHECK(hfi_receive(1, n, &verdict, &o) && !hfi_observed_echo(&o), "duplicate answer");
	o.matching = 0;
	reply[1] ^= 1;
	answer(reply, 3);
	CHECK(hfi_receive(1, n, &verdict, &o) && !verdict && !hfi_observed_echo(&o),
	    "same sequence, different command does not confirm the vote");
	o.matching = 0;
	reply[1] = request;
	reply[2] = 1;
	answer(reply, 3);
	CHECK(hfi_receive(1, n, &verdict, &o) && verdict && !hfi_observed_echo(&o), "firmware rejected");
	o.matching = 0;
	reply[0] = HFI_ANSWER << 16 | 2 << 8;
	answer(reply, 2);
	CHECK(hfi_receive(1, n, &verdict, &o) && !hfi_observed_echo(&o), "no verdict");
	o.matching = 0;
	answer(reply, 2);
	CHECK(!hfi_receive(1, n - 1, &verdict, &o) && !o.matching, "unrelated sequence");
}

/* the GMU's report of an error: its text goes into the log without what is not a printable character */
static void
error_text(void)
{
	volatile uint32_t *data;
	uint32_t ignored = 0, message[8] = { HFI_ERROR | 8 << 8, 7u << 16 | 3 };

	queues();
	memcpy(&message[2], "\x1b[2Jbad\n\xff\x7fok", 13);
	data = (volatile uint32_t *)((vm_offset_t)hfi + HFI_QUEUE_AT(2));
	for (unsigned i = 0; i < 8; i++) {
		data[i] = message[i];
	}
	hfi->queue[2].write = 8;
	hfi_receive(2, ~0u, &ignored, NULL);
	CHECK(logged("THE GMU REPORTS AN ERROR: 7, 3, \"?[2Jbad???ok\""), "said, filtered: %s", log_text);
	CHECK(strchr(log_text, 0x1b) == NULL && strchr(log_text, 0x7f) == NULL && strchr(log_text, (char)0xff) == NULL,
	    "no escape, DEL or byte above 0x7e in the log");
}

/* a zap shader's header file of three bytes: refused, and no byte past its end is read (the sanitizers say so) */
static void
zap_header_short(void)
{
	uint8_t *file = malloc(3);
	uint64_t phys = 0;

	phone();
	memcpy(file, "\177EL", 3);
	image_data = file;
	image_size = 3;
	CHECK(!zap_header(&phys), "refused");
	CHECK(logged("that is not such a header"), "and said: %s", log_text);
	free(file);
}

/* display_probe=1 on an interface whose frame counter never holds still between two reads: it gives up, and does not hang */
static void
display_probe_bounded(void)
{
	phone();
	CHECK(display_layout_known(), "the test's phone has a display");
	*reg(GCC + GCC_DISP_AHB_CBCR) = CBCR_ENABLE;
	*reg(DISPCC + DISPCC_MDSS_CORE_GDSCR) = GDSC_POWER_ON;
	*reg(DISPCC + DISPCC_MDSS_AHB_CBCR) = CBCR_ENABLE;
	frames_run = true;
	display_probe();
	CHECK(frame_reads < 1000, "the frame counter was read %u times", frame_reads);
	CHECK(logged("the interface's counters"), "and the probe got to its end: %s", log_text);
}

/* Model the display counter only while the alioth probe owns this hook.
 * The full panel model separately checks every address written. */
static void
probe_count(vm_offset_t address, uint32_t value)
{
	if (address == GCC + GCC_MEASURE_CTL) {
		uint32_t ticks = value & 0xfffff;
		*reg(GCC + GCC_MEASURE_STATUS) = value & MEASURE_RUN ? MEASURE_DONE | (ticks * 125 / 16) : 0;
	}
	if (address == DISPCC + K11A_MDP_CMD) *reg(address) = 0;
}

static void
probe_meter(struct hakios_board *b, const struct alioth_display *d)
{
	b->clocks.gcc_xo_div4_cbcr = 0x4300c;
	b->clocks.dispcc_mdss_mdp_cbcr = 0x200c;
	*reg(DISPCC + 0x200c) = CBCR_ENABLE;
	*reg(DISPCC + 0x1000) = 0xd9000005;
	*reg(DISPCC + 0x1004) = 31;
	*reg(DISPCC + 0x1040) = 0x4000;
	*reg(DISPCC + K11A_MDP_CFG) = K11A_MDP300;
	*reg(d->intf + ALIOTH_TEAR_SYNC) = K11A_SYNC60;
	*reg(d->vig + 0x30) = 0x237ff;
	*reg(d->ctl) = 0x1000005;
	observe_write = probe_count;
	const char *off[] = { "", "alioth_panel=2", "alioth_scan_probe=1", "alioth_scan_probe=2 alioth_panel=2",
	    "alioth_scan_probe=1 alioth_panel=120 backlight=0", "alioth_scan_probe=1 alioth_panel=3" };
	for (unsigned n = 0; n < sizeof(off) / sizeof(off[0]); ++n) {
		boot_args = off[n];
		alioth_panel_probe(d, alioth_scan_probe_mode());
		CHECK(!write_count && !alioth_timing.tried, "inert: %s", boot_args);
	}
	boot_args = "alioth_scan_probe=1 alioth_panel=2 fb_alioth_flip=1";
	CHECK(!hakios_alioth_flip_ready() && !hakios_alioth_fast_requested(), "P0 excludes flips and timing");
	alioth_panel_probe(d, alioth_scan_probe_mode());
	CHECK(alioth_timing.measured && logged("P0 verified DISPCC 0x11 GCC 0x56 MDP Hz"), "meter readback: %s", log_text);
	CHECK(write_count && !writes_to(DISPCC + 0x2000, DISPCC + 0x4000) &&
	    !writes_to(0x0ae00000, DISPCC), "no display controls written");
	unsigned done = write_count;
	alioth_panel_probe(d, alioth_scan_probe_mode());
	hakios_alioth_panel_quiesce();
	CHECK(done == write_count && logged("exit P0 verified 1 DISPCC 0x11 GCC 0x56"), "one measurement, exit record");

	/* A stopped owner cannot prevent the return request. Without a
	 * measurement the loader must still see pending=1. */
	alioth_timing.meter_only = false;
	alioth_timing.measured = false;
	alioth_timing.cfg = K11A_MDP300;
	alioth_timing.pending = alioth_timing.voted = true;
	*reg(DISPCC + K11A_MDP_CFG) = K11A_MDP400;
	lck_mtx_lock(&measure_lock);
	hakios_alioth_panel_quiesce();
	lck_mtx_unlock(&measure_lock);
	CHECK(*reg(DISPCC + K11A_MDP_CFG) == K11A_MDP300 && alioth_timing.pending &&
	    logged("exit active 0 needed 1 pending 1 vote 1"), "unverified return");
	hakios_alioth_panel_quiesce();
	CHECK(!alioth_timing.pending && alioth_timing.restored.mdp_hz > 299000000 &&
	    logged("exit active 0 needed 1 pending 0 vote 1"), "confirmed return");
	observe_write = NULL;
}

/* A command panel whose tear and transfer counters wrap while the probe sleeps. */
static void
alioth_probe(void)
{
	struct hakios_board b = {
		.name = "alioth", .soc = "sm8250", .features = HAKIOS_HAS_DISPLAY_SCAN,
		.backlight = { .type = HAKIOS_BACKLIGHT_DCS, .dsi = 0x0ae94000 },
		.display = { .intf = CMD_INTF, .scanout_pipe = 0x0ae05000, .ctl0 = 0x0ae02000 },
		.clocks = { .gcc = GCC, .gcc_disp_ahb_cbcr = 0xb00c, .dispcc = DISPCC,
		            .dispcc_mdss_gdscr = 0x3000, .dispcc_mdss_ahb_cbcr = 0x2080 },
	};
	uint32_t frame, line;
	struct alioth_display probe = { 0 };

	cmd_model = true;
	looked = true;
	found = &b;
	CHECK(!hakios_display_scan_start(), "adding display-scan alone does not enable the clocks");
	CHECK(!hakios_alioth_flip_ready(), "flips default off");
	boot_args = "alioth_scan_probe=1 fb_alioth_flip=1";
	CHECK(!hakios_alioth_flip_ready(), "the probe wins over a flip request");
	b.soc = "other";
	CHECK(!alioth_measure(&b, &probe), "other SoC");
	b.soc = "sm8250";
	b.display.intf++;
	CHECK(!alioth_measure(&b, &probe), "other interface");
	b.display.intf--;
	CHECK(!alioth_measure(&b, &probe), "no GCC clock");
	CHECK(!cmd_reads && !cc_reads, "no unclocked reads");
	*reg(GCC + 0xb00c) = CBCR_ENABLE;
	CHECK(!alioth_measure(&b, &probe), "no display power");
	*reg(DISPCC + 0x3000) = GDSC_POWER_ON;
	*reg(DISPCC + 0x2080) = CBCR_ENABLE | CBCR_OFF;
	CHECK(!alioth_measure(&b, &probe), "inactive AHB");
	CHECK(!cmd_reads, "the controller was not read");
	*reg(DISPCC + 0x2080) = CBCR_ENABLE;
	*reg(DISPCC + 0x3000) = ~0u;
	CHECK(!alioth_measure(&b, &probe) && !cmd_reads, "no controller access on invalid display power read");
	*reg(DISPCC + 0x3000) = GDSC_POWER_ON;
	*reg(b.display.scanout_pipe) = *reg(b.display.scanout_pipe + 0x0c) = (2400u << 16) | 1080u;
	*reg(b.display.scanout_pipe + 0x14) = 0x9c000000;
	*reg(b.display.scanout_pipe + 0x24) = 4320;
	*reg(b.display.ctl0) = 1;
	*reg(CMD_INTF + ALIOTH_TEAR_SYNC) = (3u << 19) | 89;
	*reg(CMD_INTF + ALIOTH_AUTOREFRESH) = 0x80000001;
	*reg(CMD_INTF + ALIOTH_TEAR_LINE) = 0xc0000123;
	CHECK(alioth_sixty(30, 29, 500000) && !alioth_sixty(30, 28, 500000), "a single edge may straddle the reads");
	CHECK(!alioth_sixty(30, 0, 500000) && !alioth_sixty(30, 30, 0) &&
	    !alioth_sixty(60, 60, 500000) && !alioth_sixty(~0u, ~0u, 500000), "reject stopped, short and wrong-rate samples");
	CHECK(alioth_measure(&b, &probe) && logged("30 wraps period 16655 us, high delta 0, 30 INTF frames"),
	    "an idle high word and moving read pointer, %s", log_text);
	cmd_from = cmd_us;
	cmd_oversleeps = 1;
	CHECK(alioth_measure(&b, &probe) && logged("unverified") && logged("30 wraps"), "one window that lost its end is measured again, %s", log_text);
	cmd_from = cmd_us;
	cmd_oversleeps = 3;
	CHECK(!alioth_measure(&b, &probe) && !cmd_oversleeps, "three such windows are not");
	cmd_high_hz = 120;
	CHECK(!alioth_measure(&b, &probe), "conflicting upper count");
	cmd_high_hz = 60;
	cmd_stuck = true;
	CHECK(!alioth_measure(&b, &probe), "a stuck read pointer even with the right upper count");
	cmd_stuck = false;
	cmd_lose_clock = true;
	cmd_us = 0;
	CHECK(!alioth_measure(&b, &probe) && logged("clock lost"), "clock lost during measurement");
	cmd_lose_clock = false;
	cmd_frames = 0;
	*reg(GCC + 0xb00c) = CBCR_ENABLE;
	CHECK(!hakios_display_scan_start(), "the read-only probe did not arm scan tracking");
	boot_args = "fb_alioth_flip=1";
	CHECK(hakios_alioth_flip_ready() && hakios_display_scan_start(), "explicit flip request, valid counters");
	CHECK(!hakios_alioth_fast_requested(), "page flips do not request a rate change");
	boot_args = "alioth_panel=120 alioth_scan_probe=1";
	CHECK(!hakios_alioth_fast_requested(), "read-only wins");
	boot_args = "alioth_panel=120 backlight=2";
	CHECK(hakios_alioth_fast_requested(), "the panel's brightness, in use, does not keep it from it");
	boot_args = "alioth_panel=120";
	CHECK(hakios_alioth_fast_requested(), "request accepted after measured scan");
	boot_args = "fb_alioth_flip=1";
	CHECK(hakios_display_scan(&frame, &line) && line == 0x123 && !hakios_display_scan_video(), "command write line");
	unsigned before = cmd_reads;
	*reg(GCC + 0xb00c) = CBCR_OFF;
	CHECK(!hakios_display_scan(&frame, &line) && cmd_reads == before, "loss of the clock stops reads");
	*reg(GCC + 0xb00c) = CBCR_ENABLE;
	CHECK(!hakios_display_scan_start() && !hakios_display_scan(&frame, &line), "no automatic re-arm");
	CHECK(write_count == 0, "no writes at any stage");
	probe_meter(&b, &probe);
	found = NULL;
}

#include "gpu_rest_hfi.inc"
#include "gpu_rest_llc.inc"
#include "gpu_rest_policy.inc"
#include "gpu_rest_cycle.inc"
#include "gpu_rest_recovery.inc"

static unsigned watch_reads, watch_syn;
static void
watch_read(vm_offset_t addr)
{
	const vm_offset_t cb = SMMU + smmu_context(&core_space);
	gx_model_read(addr);
	if (addr == cb + SMMU_CB_FSR) watch_reads++;
	if (addr == cb + SMMU_CB_FSYNR0) watch_syn++;
	CHECK(addr != cb + SMMU_CB_FAR && addr != cb + SMMU_CB_FAR + 4, "never read the fault address");
}
static void
watch_setup(void)
{
	gx_setup(true, false);
	observe_read = watch_read;
	const char *off[] = {"", "gpu_smmu_watch=0", "gpu_smmu_watch=2"};
	for (unsigned i = 0; i < sizeof(off)/sizeof(*off); i++) {
		boot_args = off[i];
		cb_watch_start();
		hakios_gpu_smmu_idle();
	}
	CHECK(!gpu_smmu_watching && !watch_reads, "off unless explicitly enabled");
	boot_args = "gpu_smmu_watch=1";
	gpu_recover = 1;
	cb_watch_start();
	CHECK(!gpu_smmu_watching && !watch_reads, "client recovery can clear the fault");
	gpu_recover = 0;
	*reg(SMMU + smmu_context(&core_space) + SMMU_CB_FSR) = 0x400;
	cb_watch_start();
	CHECK(gpu_smmu_watching && cbw.have_clean && cbw.clean == 41 && watch_reads == 1 &&
	    !watch_syn && !cbw.seen, "format bits do not make a fault");
}

static void
gpu_smmu_first(void)
{
	watch_setup();
	const unsigned before = write_count;
	const vm_offset_t cb = SMMU + smmu_context(&core_space);
	*reg(cb + SMMU_CB_FSR) = 0x80000402;
	*reg(cb + SMMU_CB_FSYNR0) = 0x13;
	hakios_gpu_smmu_submit(++gpu_fence, 23, "SystemCheck", 55088, false);
	hakios_gpu_smmu_idle();
	*gx_done = gpu_fence;
	*reg(GPUCC + GPUCC_SMMU_VOTE_CBCR) = CBCR_OFF;
	hakios_gpu_smmu_idle();
	*reg(GPUCC + GPUCC_SMMU_VOTE_CBCR) = CBCR_ENABLE;
	*reg(gpu.base + CP_RB_RPTR) = 0;
	hakios_gpu_smmu_idle();
	*reg(gpu.base + CP_RB_RPTR) = ring_at;
	*reg(gpu.base + RBBM_STATUS) = 2;
	hakios_gpu_smmu_idle();
	*reg(gpu.base + RBBM_STATUS) = 1;
	CHECK(watch_reads == 1, "no speculative read without completion, clocks, ring or idle");
	gpu_times();
	CHECK(watch_reads == 2 && watch_syn == 1 && cbw.seen && logged("first phase=idle fsr=0x80000402 syn=0x13") &&
	    logged("clean=41 sent=42") && logged("from=42 SystemCheck[23] to=42 SystemCheck[23] mixed=0 peakKB=55088 surface=0"),
	    "a single candidate and its window");
	hakios_gpu_smmu_submit(++gpu_fence, 24, "other", 3, true);
	*gx_done = gpu_fence;
	hakios_gpu_smmu_idle();
	CHECK(watch_reads == 2 && cbw.last == 42 && cbw.fsr == 0x80000402, "sticky sample not reattributed");
	CHECK(space_faulted(&core_space) && watch_syn == 2 && !logged("THE SMMU REFUSED"), "existing logger omits FAR too");
	hakios_gpu_report("watch test");
	CHECK(logged("gpu-smmu: hang") && !logged("in the first command buffer at") &&
	    watch_syn == 2 && watch_reads == 3, "a hang cannot turn the probe into a fault acknowledgement");
	CHECK(write_count == before && *reg(cb + SMMU_CB_FSR) == 0x80000402, "never acknowledge or write");
}

static void
gpu_smmu_mixed(void)
{
	watch_setup();
	hakios_gpu_smmu_submit(++gpu_fence, 32, "render", 1024, true);
	*gx_done = gpu_fence;
	hakios_gpu_smmu_idle();
	CHECK(cbw.clean == 42 && watch_reads == 2 && !cbw.first, "clean interval advances");
	hakios_gpu_smmu_submit(++gpu_fence, 32, "render\n!", 64, false);
	hakios_gpu_smmu_submit(++gpu_fence, 33, "transferred", 16, true);
	*gx_done = gpu_fence;
	*reg(SMMU + smmu_context(&core_space) + SMMU_CB_FSR) = 2;
	hakios_gpu_smmu_idle();
	CHECK(logged("from=43 render__[32] to=44 transferred[33] mixed=1 peakKB=64 surface=1"),
	    "multiple candidates are not assigned to a single client");
}

static void
gpu_smmu_exit(void)
{
	watch_setup();
	hakios_gpu_stop();
	CHECK(logged("gpu-smmu: stop sent=41") && logged("gpu-smmu: pre-slumber sent=41") &&
	    logged("gpu-smmu: pre-context sent=41") && logged("gpu-smmu: pre-cb0 sent=41") &&
	    !cbw.seen && !core_space_is_on, "sample before shutdown transitions and both contexts");
	unsigned n = watch_reads;
	hakios_gpu_smmu_idle();
	cb_watch_exit("off");
	CHECK(n == watch_reads && !watch_syn, "no register reads of a dead bank");
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		GPU_REST_POLICY_SCENARIOS
		GPU_REST_CYCLE_SCENARIOS
		{ "restart_plain", recovery_plain },
		{ "restart_llc", recovery_llc },
		{ "restart_off", recovery_off },
		{ "restart_halt", recovery_halt },
		{ "restart_power", recovery_power },
		{ "restart_cb0", recovery_cb0 },
		{ "restart_cb1", recovery_cb1 },
		{ "restart_gmu", recovery_gmu },
		{ "restart_stale", recovery_stale },
		{ "gpu_smmu_first", gpu_smmu_first }, { "gpu_smmu_mixed", gpu_smmu_mixed },
		{ "gpu_smmu_exit", gpu_smmu_exit },
		{ "gpu_rest_hfi_ok", gpu_rest_hfi_ok },
		{ "gpu_rest_hfi_state", gpu_rest_hfi_state },
		{ "gpu_rest_hfi_rsc", gpu_rest_hfi_rsc },
		{ "gpu_rest_hfi_echo", gpu_rest_hfi_echo },
		{ "gpu_rest_hfi_power", gpu_rest_hfi_power },
		{ "gpu_rest_llc_cycle", gpu_rest_llc_cycle }, { "gpu_rest_llc_off", gpu_rest_llc_off },
		{ "gpu_rest_llc_bad", gpu_rest_llc_bad }, { "gpu_rest_llc_release", gpu_rest_llc_release },
		{ "alioth_guard_off", alioth_guard_off }, { "alioth_guard_window", alioth_guard_window },
		{ "alioth_guard_unmeasured", alioth_guard_unmeasured },
		{ "quiesce_second_stream", quiesce_second_stream }, { "map_fails_between_levels", map_fails_between_levels },
		{ "alioth_tsens_off", alioth_tsens_off }, { "alioth_tsens_pair", alioth_tsens_pair },
		{ "map_table_limit", map_table_limit }, { "map_failure_reasons", map_failure_reasons },
		{ "gpu_health", gpu_health },
		{ "gpu_opp_replies", gpu_opp_replies }, { "gpu_opp_record", gpu_opp_record },
		{ "clock_gate_scope", clock_gate_scope }, { "clock_gate_order", clock_gate_order }, { "clock_gate_faults", clock_gate_faults },
		{ "gpu_rest_inert", gpu_rest_inert }, { "gpu_rest_snapshots", gpu_rest_snapshots },
		{ "gpu_hfi_preflight", gpu_hfi_preflight }, { "gpu_hfi_watch_off", gpu_hfi_watch_off },
		{ "hfi_repeat_ok", hfi_repeat_ok }, { "hfi_repeat_late", hfi_repeat_late },
		{ "hfi_repeat_unread", hfi_repeat_unread }, { "hfi_repeat_drained", hfi_repeat_drained },
		{ "hfi_repeat_panic", hfi_repeat_panic },
		{ "llc_off", llc_off },
		{ "llc_probe", llc_probe },
		{ "llc_mixed", llc_mixed },
		{ "llc_geometry", llc_geometry },
		{ "llc_policy", llc_policy },
		{ "llc_owned", llc_owned },
		{ "llc_alias", llc_alias },
		{ "llc_late", llc_late },
		{ "llc_restore_fault", llc_restore_fault },
		{ "llc_quiesce", llc_quiesce },
		{ "llc_firmware_off", llc_firmware_off },
		{ "llc_firmware_partial", llc_firmware_partial },
		{ "llc_firmware_activation", llc_firmware_activation },
		{ "llc_firmware_stuck", llc_firmware_stuck },
		{ "llc_rollback", llc_rollback },
		{ "llc_stuck", llc_stuck },
		{ "llc_busy", llc_busy },
		{ "boost_off", boost_off },
		{ "boost_bad", boost_bad },
		{ "boost_fixed", boost_fixed },
		{ "boost_down", boost_down },
		{ "boost_pair", boost_pair },
		{ "boost_block", boost_block },
		{ "boost_busy", boost_busy },
		{ "boost_cap", boost_cap },
		{ "boost_progress", boost_progress },
		{ "dvfs_top", dvfs_top }, { "dvfs_top_60", dvfs_top_60 },
		{ "dvfs_top_default", dvfs_top_default }, { "dvfs_top_off", dvfs_top_off },
		{ "dvfs_top_bad", dvfs_top_bad },
		{ "dvfs_trace", dvfs_trace }, { "dvfs_trace_fixed", dvfs_trace_fixed },
		{ "dvfs_trace_off", dvfs_trace_off }, { "dvfs_trace_no_log", dvfs_trace_no_log },
		{ "dvfs_trace_inexact", dvfs_trace_inexact },
		{ "dvfs_default", dvfs_default }, { "dvfs_disabled", dvfs_disabled }, { "dvfs_overrides", dvfs_overrides },
		{ "dvfs_fixed", dvfs_fixed }, { "dvfs_floor", dvfs_floor },
		{ "dvfs_load", dvfs_load }, { "dvfs_busy", dvfs_busy },
		{ "dvfs_bad_bin", dvfs_bad_bin }, { "dvfs_sensor0", dvfs_sensor0 },
		{ "dvfs_sensor1", dvfs_sensor1 }, { "dvfs_reject", dvfs_reject },
		{ "dvfs_silent", dvfs_silent }, { "dvfs_echo", dvfs_echo },
		{ "dvfs_rearm", dvfs_rearm },
		{ "dvfs_rearm_off", dvfs_rearm_off },
		{ "dvfs_rearm_gpu", dvfs_rearm_gpu },
		{ "dvfs_rearm_health", dvfs_rearm_health },
		{ "dvfs_rearm_fence", dvfs_rearm_fence },
		{ "dvfs_rearm_nack", dvfs_rearm_nack },
		{ "dvfs_recount", dvfs_recount },
		{ "dvfs_recount_wrong", dvfs_recount_wrong },
		{ "dvfs_no_done", dvfs_no_done },
		{ "dvfs_recount_timeout", dvfs_recount_timeout },
		{ "dvfs_counter_busy", dvfs_counter_busy },
		{ "dvfs_reset_recount", dvfs_reset_recount },
		{ "dvfs_floor_count", dvfs_floor_count },
		{ "dvfs_frame", dvfs_frame },
		{ "dvfs_frame_hot", dvfs_frame_hot },
		{ "dvfs_frame_120", dvfs_frame_120 },
		{ "dvfs_frame_off", dvfs_frame_off },
		{ "dvfs_frame_stall", dvfs_frame_stall },
		{ "dvfs_frame_fixed", dvfs_frame_fixed },
		{ "dvfs_stale", dvfs_stale }, { "dvfs_reset_mux", dvfs_reset_mux },
		{ "dvfs_reset_count", dvfs_reset_count },
		{ "dvfs_unread", dvfs_unread },
		{ "dvfs_late", dvfs_late },
		{ "dvfs_prefilled", dvfs_prefilled },
		{ "dvfs_ring", dvfs_ring },
		{ "dvfs_touch", dvfs_touch },
		{ "dvfs_flow", dvfs_flow },
		{ "dvfs_wrap", dvfs_wrap },
		{ "dvfs_wrap_bad", dvfs_wrap_bad },
		{ "dvfs_sweep", dvfs_sweep },
		{ "dvfs_mismatch", dvfs_mismatch }, { "dvfs_stuck", dvfs_stuck },
		{ "dvfs_no_floor", dvfs_no_floor }, { "dvfs_panic", dvfs_panic },
		{ "hfi_ack_trace", hfi_ack_trace }, { "gpu_opp_race", gpu_opp_race },
		{ "gpu_opp_reject", gpu_opp_reject }, { "gpu_opp_stop", gpu_opp_stop },
		{ "map_alioth_defaults", map_alioth_defaults },
		{ "map_full_tables", map_full_tables }, { "map_full_fallback", map_full_fallback },
		{ "unmap_makes_no_tables", unmap_makes_no_tables }, { "stale_stop_measures_ahb", stale_stop_measures_ahb },
		{ "stale_stop_without_ahb", stale_stop_without_ahb }, { "stop_after_cx", stop_after_cx },
		{ "stop_as_asked_keeps_cx", stop_as_asked_keeps_cx },
		{ "stop_with_cx_not_ours", stop_with_cx_not_ours }, { "vote_observation", vote_observation },
		{ "short_answer", short_answer }, { "error_text", error_text },
		{ "zap_header_short", zap_header_short }, { "display_probe_bounded", display_probe_bounded },
		{ "alioth_probe", alioth_probe },
	};

	if (argc < 2) {
		for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
			printf("%s\n", scenarios[i].name);
		}
		return 0;
	}
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (strcmp(argv[1], scenarios[i].name) == 0) {
			if (freopen("/dev/null", "w", stdout) == NULL) {
				return 2;
			}
			scenarios[i].run();
			fprintf(stderr, "%-24s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}
