/*
 * The CPU frequency driver itself (drivers/board/cpufreq.c), run as a host program
 * against a model of the frequency block, EPSS's or the OSM's (board/cpufreq_hw.h): a frequency table, a
 * "row wanted" register and an enable bit for each group of cores, where the board's SoC file says they are
 * and laid out as it says. What is tested: every group that has a core of the
 * kernel's is asked for the top row of its own table, a group without one is left alone, and nothing
 * is written on a board that does not list the feature or without the boot argument.
 *
 *   cpufreq_driver_test SCENARIO     one scenario a process: the driver looks its board up once
 */
#include <unistd.h>

#include "fakekernel.h"

extern char log_text[];

/* ---- the hardware's model ----------------------------------------------------------------------- */

#define GROUPS          4
#define ROWS            40

static struct {
	uint32_t base[GROUPS], size;    /* where the test put each group's block: from the board the driver reads */
	uint32_t table_at, row_size, perf_at;   /* the layout: EPSS's 0x100, 4, 0x320; the OSM's 0x110, 32, 0x920 */
	uint32_t table[GROUPS][ROWS];   /* [31:30] the clock source, [7:0] the multiple of 19.2 MHz */
	uint32_t wanted[GROUPS];
	uint32_t enable[GROUPS];        /* [0]: the hardware is in charge of the group's clock */
	uint32_t dcvs[GROUPS];          /* (EPSS) [0]: each core of the group votes in a word of its own */
	uint32_t core_wanted[GROUPS][8];
	unsigned core_writes[GROUPS];
	unsigned writes[GROUPS], elsewhere;
} epss;

/* the group whose block ADDRESS is in, and where in it; GROUPS for none */
static unsigned
group_at(vm_offset_t address, uint32_t *offset)
{
	for (unsigned g = 0; g < GROUPS; g++) {
		if (epss.size != 0 && epss.base[g] != 0 && address >= epss.base[g] && address < epss.base[g] + epss.size) {
			*offset = (uint32_t)(address - epss.base[g]);
			return g;
		}
	}
	return GROUPS;
}

/* a group's table: 300 MHz from the fixed source, then the multiples given, then the last repeated to the end */
static void
table(unsigned group, unsigned count, const uint8_t *multiples)
{
	epss.table[group][0] = 0;
	for (unsigned row = 1; row < ROWS; row++) {
		epss.table[group][row] = 1u << 30 | multiples[row - 1 < count ? row - 1 : count - 1];
	}
}

uint32_t
hakios_test_rd(vm_offset_t address)
{
	uint32_t offset = 0;
	unsigned group = group_at(address, &offset);

	if (group < GROUPS) {
		if (offset >= epss.table_at && offset < epss.table_at + epss.row_size * ROWS && (offset - epss.table_at) % epss.row_size == 0) {
			return epss.table[group][(offset - epss.table_at) / epss.row_size];
		}
		if (offset == epss.perf_at) {
			return epss.wanted[group];
		}
		if (offset == 0) {
			return epss.enable[group];
		}
		if (offset == 0xb0 && epss.perf_at == 0x320) {
			return epss.dcvs[group];
		}
	}
	epss.elsewhere++;
	fprintf(stderr, "MODEL: a read at %#lx, where nothing of the frequency block is\n", (unsigned long)address);
	return 0;
}

void
hakios_test_wr(vm_offset_t address, uint32_t value)
{
	uint32_t offset = 0;
	unsigned group = group_at(address, &offset);

	if (group < GROUPS && offset == epss.perf_at) {
		epss.wanted[group] = value;
		epss.writes[group]++;
		return;
	}
	/* (per-core DCVS: the other cores' words) */
	if (group < GROUPS && (epss.dcvs[group] & 1) && offset > epss.perf_at && offset < epss.perf_at + 4 * 8 && offset % 4 == 0) {
		epss.core_wanted[group][(offset - epss.perf_at) / 4] = value;
		epss.core_writes[group]++;
		return;
	}
	epss.elsewhere++;
	fprintf(stderr, "MODEL: a write of %#x at %#lx, which is not a group's row register\n", value, (unsigned long)address);
}

vm_offset_t ml_io_map(vm_offset_t phys, vm_size_t size __unused) { return phys; }

/* the driver's neighbours, which its start calls (bsd/dev/board/ddr.c, board/bench.c) */
static unsigned load_meters, memory_votes, benchmarks;
static bool vote_with_cpufreq;
void hakios_cpuload_start(void) { load_meters++; }
void hakios_ddr_init(bool with_cpufreq) { memory_votes++; vote_with_cpufreq = with_cpufreq; }
void hakios_membench(void) { benchmarks++; }
void hakios_cpufreq_init(void);
static bool backlight_off;
static unsigned backlight_checks;
static unsigned idle_starts;
void psci_idle_start(void) { idle_starts++; }
size_t psci_idle_text(char *text, size_t size) { (void)text; (void)size; return 0; }
bool hakios_alioth_dark(void) { backlight_checks++; return backlight_off; }

#pragma GCC diagnostic ignored "-Wformat"
#define KERNEL 1
#define HAKIOS_MMIO_TEST 1
/* the kernel's log beside the console (board/input.c): what the parking of the small cores says there is not looked at */
void hakios_tl(const char *format, ...) __printflike(1, 2);
void hakios_tl(const char *format __unused, ...) {}

/*
 * (cpu_gov=0 in every scenario that raises the clocks: the governor board/cpufreq.c starts after them looks at the
 * cores' load in a thread of its own, and here, where no core is ever busy, would take the rows down while a
 * scenario reads them. What is checked is what the driver sets at its start.)
 */
#include "board/board.c"

/* Interpose once on the last instruction before the scheduler blocks.
 * A wake here must be effective even on a host too slow to race timers. */
static void (*on_block)(void);
static unsigned blocks, cancels, wakes;
static wait_result_t
nap_block(thread_continue_t cont)
{
	blocks++;
	if (on_block) {
		on_block();
	}
	return thread_block(cont);
}
static kern_return_t
nap_clear(thread_t thread, wait_result_t why)
{
	cancels++;
	return clear_wait(thread, why);
}
static void
nap_wake(void *event)
{
	wakes++;
	thread_wakeup(event);
}
#define thread_block nap_block
#define clear_wait nap_clear
#define thread_wakeup nap_wake
#include "board/cpufreq.c"
#undef thread_block
#undef clear_wait
#undef thread_wakeup

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

static unsigned
all_writes(void)
{
	return epss.writes[0] + epss.writes[1] + epss.writes[2] + epss.writes[3];
}

/* a phone: the block where its SoC file has it, each group left at a low row by the boot loader */
static void
phone(const char *name, unsigned cores)
{
	static const uint8_t small[] = { 30, 40, 53, 65, 78, 89, 94 };         /* ... 1804 MHz */
	static const uint8_t big[] = { 37, 49, 63, 80, 94, 104, 114, 125 };    /* ... 2400 MHz */
	static const uint8_t prime[] = { 44, 62, 85, 109, 125, 141 };          /* ... 2707 MHz */
	const struct hakios_board *b;

	board = name;
	fake_cores = cores;
	fake_delay_divisor = 20;
	b = hakios_board();
	/* (the model's layout and places from the board, but written out here: not the driver's own arithmetic) */
	epss.table_at = 0x100, epss.row_size = 4, epss.perf_at = 0x320;
	if (b != NULL && b->cpufreq.block == HAKIOS_CPUFREQ_OSM) {
		epss.table_at = 0x110, epss.row_size = 32, epss.perf_at = 0x920;
	}
	if (b != NULL) {
		epss.size = b->cpufreq.epss_domain_size;
		for (unsigned g = 0; g < GROUPS && b->cpufreq.domain_cores[g] != 0; g++) {
			epss.base[g] = b->cpufreq.domains[g] ? b->cpufreq.domains[g] : b->cpufreq.epss + g * epss.size;
		}
	}
	for (unsigned g = 0; g < GROUPS; g++) {
		epss.enable[g] = 1;
	}
	table(0, sizeof(small), small);
	table(1, sizeof(big), big);
	table(2, sizeof(prime), prime);
	table(3, sizeof(small), small);
	epss.wanted[0] = 2;
	epss.wanted[1] = 1;
	epss.wanted[2] = 1;
	epss.wanted[3] = 3;
}

/* ---- scenarios ---------------------------------------------------------------------------------- */

/* cpufreq=1 on a phone with all eight cores: each of its three groups at the top of its own table */
static void
every_group(void)
{
	phone("phone-cmd", 8);
	boot_args = "cpufreq=1 cpu_gov=0";
	hakios_cpufreq_init();
	CHECK(epss.wanted[0] == 7 && epss.wanted[1] == 8 && epss.wanted[2] == 6, "rows %u %u %u", epss.wanted[0], epss.wanted[1],
	    epss.wanted[2]);
	CHECK(epss.writes[0] == 1 && epss.writes[1] == 1 && epss.writes[2] == 1 && epss.writes[3] == 0, "one write a group");
	CHECK(logged("cpufreq: group 0 (4 of our cores): row 2 -> 7 of the frequency table, 1804 MHz"), "the small cores: %s", log_text);
	CHECK(logged("cpufreq: group 1 (3 of our cores): row 1 -> 8 of the frequency table, 2400 MHz"), "the big cores");
	CHECK(logged("cpufreq: group 2 (1 of our cores): row 1 -> 6 of the frequency table, 2707 MHz"), "the biggest");
	CHECK(logged("cpufreq: on core 0 a loop ran at"), "the loop's speed before and after is said");
	CHECK(load_meters == 1 && memory_votes == 1 && vote_with_cpufreq && benchmarks == 1, "the neighbours are started: %u %u %u",
	    load_meters, memory_votes, benchmarks);
	CHECK(epss.elsewhere == 0, "%u accesses where nothing of the block is", epss.elsewhere);
}

/* cpus=1: the kernel has one core, and only that core's group is raised */
static void
one_core(void)
{
	phone("phone-cmd", 1);
	boot_args = "cpufreq=1 cpu_gov=0";
	hakios_cpufreq_init();
	CHECK(epss.wanted[0] == 7 && epss.writes[0] == 1, "the first group: row %u", epss.wanted[0]);
	CHECK(epss.wanted[1] == 1 && epss.wanted[2] == 1 && epss.writes[1] + epss.writes[2] == 0, "the groups without a core of ours "
	    "are as the boot loader left them (%u %u)", epss.wanted[1], epss.wanted[2]);
	CHECK(logged("group 0 (1 of our cores)") && !logged("group 1") && !logged("group 2"), "said for that group only");
	CHECK(epss.elsewhere == 0, "%u accesses where nothing of the block is", epss.elsewhere);
}

/* five cores: the four small ones and one big one */
static void
some_cores(void)
{
	phone("phone-cmd", 5);
	boot_args = "cpufreq=1 cpu_gov=0";
	hakios_cpufreq_init();
	CHECK(epss.wanted[0] == 7 && epss.wanted[1] == 8 && epss.wanted[2] == 1, "rows %u %u %u", epss.wanted[0], epss.wanted[1],
	    epss.wanted[2]);
	CHECK(logged("group 1 (1 of our cores)"), "the big group with the one core the kernel has of it");
}

/* a chip of before EPSS with two groups, six and two cores: the OSM's layout, its blocks elsewhere and not one size apart */
static void
another_soc(void)
{
	phone("phone-keys", 8);
	boot_args = "cpufreq=1 cpu_gov=0";
	hakios_cpufreq_init();
	CHECK(epss.base[0] == 0x05591000 && epss.base[1] == 0x05593800 && epss.size == 0x1400 && epss.perf_at == 0x920,
	    "the blocks are where that SoC file has them: %#x %#x, %#x", epss.base[0], epss.base[1], epss.size);
	CHECK(epss.wanted[0] == 7 && epss.wanted[1] == 8, "rows %u %u", epss.wanted[0], epss.wanted[1]);
	CHECK(epss.writes[2] + epss.writes[3] == 0, "it has no third group");
	CHECK(logged("group 0 (6 of our cores)") && logged("group 1 (2 of our cores)"), "six and two: %s", log_text);
	CHECK(epss.elsewhere == 0, "%u accesses where nothing of the block is", epss.elsewhere);
}

/* each group's rows' core counts said, and rows of count 1 (Linux's turbo rows) named as such; nothing else changes */
static void
core_counts_said(void)
{
	phone("phone-cmd", 8);
	for (unsigned row = 0; row < ROWS; row++) {
		epss.table[1][row] |= (row >= 6 ? 1u : 3u) << 16;      /* the big group's last rows: one core at a time */
		epss.table[0][row] |= 4u << 16;
	}
	boot_args = "cpufreq=1 cpu_gov=0";
	hakios_cpufreq_init();
	CHECK(logged("cpufreq: group 0: the rows' core counts 44444444\n"), "the small group: %s", log_text);
	CHECK(logged("cpufreq: group 1: the rows' core counts 333333111 (1: a row Linux leaves out as turbo)"), "the big one");
	CHECK(epss.wanted[0] == 7 && epss.wanted[1] == 8, "still the top rows: %u %u", epss.wanted[0], epss.wanted[1]);
}

/* a group whose hardware is not in charge of its clock (its enable bit clear) is left alone and said, as Linux leaves it */
static void
not_in_charge(void)
{
	phone("phone-cmd", 8);
	epss.enable[1] = 0;
	boot_args = "cpufreq=1 cpu_gov=0 park_small=0";
	hakios_cpufreq_init();
	CHECK(epss.wanted[1] == 1 && epss.writes[1] == 0, "the big group untouched: row %u, %u writes", epss.wanted[1], epss.writes[1]);
	CHECK(logged("cpufreq: group 1 (3 of our cores): the hardware is not in charge of its clock: left alone"), "said: %s", log_text);
	CHECK(epss.wanted[0] == 7 && epss.wanted[2] == 6, "the others raised: %u %u", epss.wanted[0], epss.wanted[2]);
	boot_args = "";
	gov_start();
	CHECK(gov[1].base == 0 && gov[0].base != 0, "and not governed");
	CHECK(epss.elsewhere == 0, "%u accesses where nothing of the block is", epss.elsewhere);
}

/* where the vendor's tree says not to ask the enable bit (skip-enable-check, the Redmi K40), a group with it clear is raised */
static void
enable_not_asked(void)
{
	phone("alioth", 8);
	epss.enable[0] = epss.enable[1] = epss.enable[2] = 0;
	boot_args = "cpufreq=1 cpu_gov=0 park_small=0";
	hakios_cpufreq_init();
	CHECK(epss.perf_at == 0x320 && epss.base[0] == 0x18591000 && epss.base[2] == 0x18593000, "EPSS's layout: %#x at %#x", epss.perf_at,
	    epss.base[0]);
	CHECK(epss.wanted[0] == 7 && epss.wanted[1] == 8 && epss.wanted[2] == 6, "rows %u %u %u", epss.wanted[0], epss.wanted[1],
	    epss.wanted[2]);
	CHECK(epss.core_writes[0] + epss.core_writes[1] + epss.core_writes[2] == 0, "no per-core DCVS: one word a group");
	boot_args = "";
	gov_start();
	CHECK(gov[0].base != 0 && gov[1].base != 0 && gov[2].base != 0, "and governed");
	CHECK(epss.elsewhere == 0, "%u accesses where nothing of the block is", epss.elsewhere);
}

/* per-core DCVS: every core's word is written, by the raise, the governor and the way back; the other groups have one word */
static void
every_core_votes(void)
{
	phone("phone-cmd", 8);
	epss.dcvs[1] = 1;
	boot_args = "cpufreq=1 cpu_gov=0 park_small=0";
	hakios_cpufreq_init();
	CHECK(epss.wanted[1] == 8 && epss.core_wanted[1][1] == 8 && epss.core_wanted[1][2] == 8 && epss.core_writes[1] == 2,
	    "the three big cores: %u %u %u, %u more writes", epss.wanted[1], epss.core_wanted[1][1], epss.core_wanted[1][2], epss.core_writes[1]);
	CHECK(epss.core_writes[0] + epss.core_writes[2] == 0, "the others in one word");
	boot_args = "";
	gov_start();
	gov_set(&gov[1], 3);
	CHECK(epss.wanted[1] == 3 && epss.core_wanted[1][1] == 3 && epss.core_wanted[1][2] == 3, "governed: %u %u %u", epss.wanted[1],
	    epss.core_wanted[1][1], epss.core_wanted[1][2]);
	gov_quiesce();
	CHECK(epss.wanted[1] == 8 && epss.core_wanted[1][1] == 8 && epss.core_wanted[1][2] == 8, "back at the top: %u %u %u", epss.wanted[1],
	    epss.core_wanted[1][1], epss.core_wanted[1][2]);
	CHECK(epss.elsewhere == 0, "%u accesses where nothing of the block is", epss.elsewhere);
}

/* a table of one row above the fixed source, one that never repeats, and one of the fixed source alone: the top is still found */
static void
odd_tables(void)
{
	static const uint8_t one[] = { 50 };
	uint8_t rising[ROWS - 1];

	phone("phone-cmd", 8);
	table(0, sizeof(one), one);
	for (unsigned i = 0; i < ROWS - 1; i++) {
		rising[i] = (uint8_t)(20 + i);
	}
	table(1, sizeof(rising), rising);
	for (unsigned row = 0; row < ROWS; row++) {
		epss.table[2][row] = 0;         /* the third group has the fixed 300 MHz and nothing above it */
	}
	boot_args = "cpufreq=1 cpu_gov=0";
	hakios_cpufreq_init();
	CHECK(epss.wanted[0] == 1, "a table of one row: row %u", epss.wanted[0]);
	CHECK(logged("row 2 -> 1 of the frequency table, 960 MHz"), "... which is 50 x 19.2 MHz");
	CHECK(epss.wanted[1] == ROWS - 1, "a table that fills every row: row %u", epss.wanted[1]);
	CHECK(epss.wanted[2] == 0 && logged("-> 0 of the frequency table, 300 MHz"), "a table of the fixed source alone: row %u, said as 300 MHz: %s",
	    epss.wanted[2], log_text);
	CHECK(epss.elsewhere == 0, "the table is not read past its end (%u)", epss.elsewhere);
}

/* without the boot argument nothing is written; the memory vote is told that the cores are not raised */
static void
off_by_default(void)
{
	phone("phone-cmd", 8);
	boot_args = "";
	hakios_cpufreq_init();
	CHECK(all_writes() == 0 && !logged("cpufreq:"), "nothing written, nothing said: %s", log_text);
	CHECK(memory_votes == 1 && !vote_with_cpufreq && benchmarks == 0, "the memory is not asked for more either");
	boot_args = "cpufreq=0";
	hakios_cpufreq_init();
	CHECK(all_writes() == 0, "cpufreq=0 is off");
}

/* a board that does not list the feature: said, and nothing touched */
static void
not_listed(void)
{
	phone("qemu-virt", 8);
	for (unsigned g = 0; g < 3; g++) {
		epss.base[g] = 0x18591000 + g * 0x1000;
	}
	epss.size = 0x1000;
	boot_args = "cpufreq=1 cpu_gov=0";
	hakios_cpufreq_init();
	CHECK(logged("cpufreq: disabled: this board's board.dts lists no \"cpufreq-epss\""), "said: %s", log_text);
	CHECK(all_writes() == 0 && epss.elsewhere == 0, "nothing read or written");
}

/* a machine nobody described */
static void
unknown_board(void)
{
	phone("nobody-described-this", 8);
	boot_args = "cpufreq=1 cpu_gov=0";
	hakios_cpufreq_init();
	CHECK(logged("cpufreq: disabled"), "said: %s", log_text);
	CHECK(all_writes() == 0 && epss.elsewhere == 0, "nothing read or written");
}

/*
 * The governor (gov_start, gov_look), called here look by look rather than from its thread: the phone's eight
 * cores raised with cpu_gov=0, then the governor started on them as cpufreq=1 starts it. BUSY gives the share
 * of the last look of every core of the big group (cores 4 to 6), the others idle.
 */
static uint32_t busy_of[32];

static void
governed(void)
{
	phone("phone-cmd", 8);
	/* (park_small=0 as well: no thread that parks and looks, which would look too, between this test's looks, once
	 * gov_start() has put the governor on) */
	boot_args = "cpufreq=1 cpu_gov=0 park_small=0";
	hakios_cpufreq_init();
	boot_args = "";
	gov_start();
}

static void
look(uint32_t big_busy)
{
	for (unsigned i = 4; i < 7; i++) {
		busy_of[i] = big_busy;
	}
	gov_look(busy_of);
}

/* Run the governor one look at a time. Use synthetic timestamps for the
 * frame cadence so a busy host cannot change the pass/fail boundary. */
static void
panel_governor(const char *model, const char *args)
{
	phone(model, 8);
	boot_args = "cpufreq=1 cpu_gov=0 park_small=0";
	hakios_cpufreq_init();
	boot_args = args;
	gov_start();
	nanoseconds_to_absolutetime(GOV_HINT_MS * NSEC_PER_MSEC, &gov_hint_span);
}

static void
sparse_frames(void)
{
	panel_governor("alioth", "cpu_sparse=1");
	CHECK(gov_burst_span && logged("cpu_sparse=1"), "sparse policy starts");
	uint64_t ms;
	nanoseconds_to_absolutetime(NSEC_PER_MSEC, &ms);
	for (unsigned n = 1; n <= 10; ++n) {
		gov_frame(n * 100 * ms);
		look(0);
	}
	CHECK(!gov_hint_at && !gov[1].row && !gov[2].row, "ten isolated frames keep no floor");
	gov_frame(1041 * ms);
	CHECK(!gov_hint_at, "41 ms remains sparse");
	gov_frame(1081 * ms);
	CHECK(gov_hint_at == 1081 * ms, "40 ms starts a burst");
	gov_frame(1097 * ms);
	gov_frame(1082 * ms);
	CHECK(gov_hint_at == 1097 * ms && gov_frame_at == gov_hint_at, "16 ms renews, stale frame ignored");
	gov_frame(1197 * ms);
	CHECK(gov_hint_at == 1097 * ms, "isolated frame neither renews nor cancels");
	gov_frame_at = gov_hint_at = 0;
	hakios_cpufreq_input();
	look(0);
	CHECK(gov_hint_at && !gov_frame_at && gov[1].row == 8 && gov[2].row == 6, "input has no frame gate");
	gov_hint_at = 0;
	hakios_cpufreq_hint();
	CHECK(!gov_hint_at && gov_frame_at, "the display uses the frame gate");
	for (unsigned i = 0; i < GOV_DOWN_LOOKS; ++i) {
		look(0);
	}
	look(100);
	CHECK(gov[1].row == 8, "independent load demand still rises");
}

static void
panel_default(void)
{
	panel_governor("alioth", "");
	hakios_cpufreq_hint();
	look(0);
	CHECK(!gov_burst_span && gov_hint_at, "first frame boosts by default");
	CHECK(!backlight_checks && !gov_dark_on, "does not consult the backlight by default");
	CHECK(!gov_nap_on && !gov_events, "no idle backoff by default");
}

static void
panel_other_board(void)
{
	panel_governor("phone-cmd", "cpu_sparse=1 cpu_dark=1 cpu_nap=1 cpu_nap_dark=1");
	hakios_cpufreq_hint();
	look(0);
	CHECK(!gov_burst_span && gov_hint_at, "other boards keep their frame hint");
	CHECK(!backlight_checks && !gov_dark_on, "no K40 backlight on another board");
	CHECK(!gov_nap_on && !gov_events, "no backoff on another board");
}

static void
dark_ceiling(void)
{
	uint32_t top = 0;

	panel_governor("alioth", "cpu_dark=1");
	CHECK(gov_dark_on && logged("cpu_dark=1 group 1 ceiling 940 MHz") &&
	    logged("cpu_dark=1 group 2 ceiling 844 MHz"), "different tables: %s", log_text);
	hakios_cpufreq_input();
	look(100);
	CHECK(epss.wanted[1] == 8 && epss.wanted[2] == 6, "no cap while lit");
	backlight_off = true;
	unsigned small_writes = epss.writes[0];
	look(100);
	CHECK(epss.wanted[1] == 2 && epss.wanted[2] == 1 && epss.writes[0] == small_writes,
	    "one look: first A77 %u, prime %u, small unchanged", epss.wanted[1], epss.wanted[2]);
	CHECK(hakios_cpufreq_hold(1, 1, &top) && top == 8, "thermal hold");
	look(100);
	CHECK(epss.wanted[1] == 1, "stricter thermal ceiling");
	backlight_off = false;
	look(100);
	CHECK(epss.wanted[1] == 1 && epss.wanted[2] == 6, "relight leaves thermal cap intact");
	CHECK(hakios_cpufreq_hold(1, UINT32_MAX, &top), "thermal release");
	look(100);
	CHECK(epss.wanted[1] == 8 && backlight_checks == 5, "original demand after both caps released");
	gov_hint_at = 0;
	for (unsigned i = 1; i < GOV_DOWN_LOOKS; ++i) {
		look(50);
	}
	CHECK(gov[1].down_most > 2, "a pending downshift would still be too high in the dark");
	backlight_off = true;
	look(0);
	CHECK(epss.wanted[1] <= 2 && epss.wanted[2] <= 1, "pending requests respect the new cap");
	look(100);
	gov_quiesce();
	CHECK(epss.wanted[1] == 8 && epss.wanted[2] == 6, "loader gets top even in the dark");
}

static void
nap_eligibility(void)
{
	panel_governor("alioth", "cpu_nap=1");
	CHECK(gov_nap_on && logged("cpu_nap=1"), "armed on K40");
	CHECK(!gov_quiet(mach_absolute_time(), 0, true), "high rows still need normal looks");
	for (unsigned n = 0; n < GOV_DOWN_LOOKS; ++n) {
		look(0);
	}
	CHECK(gov_quiet(mach_absolute_time(), 29, true), "quiet at bottom");
	CHECK(!gov_quiet(mach_absolute_time(), 0, false), "incomplete or not parked");
	CHECK(!gov_quiet(mach_absolute_time(), 30, true), "busy core");
	hakios_cpufreq_input();
	CHECK(!gov_quiet(gov_hint_at + gov_hint_span - 1, 0, true), "moving, no backoff");
	CHECK(gov_quiet(gov_hint_at + gov_hint_span, 0, true), "hint expired");
}

static void
relight(void)
{
	backlight_off = false;
	hakios_cpufreq_relight();
}

static void
nap_dark(void)
{
	panel_governor("alioth", "cpu_nap_dark=1");
	CHECK(gov_nap_on && logged("cpu_nap_dark=1"), "dark policy armed");
	for (unsigned i = 0; i < GOV_DOWN_LOOKS; i++) look(0);
	CHECK(!gov_quiet(mach_absolute_time(), 0, true), "lit or unknown stays fast at bottom");
	backlight_off = true;
	CHECK(gov_quiet(mach_absolute_time(), 29, true), "dark and quiet");
	CHECK(!gov_quiet(mach_absolute_time(), 30, true), "busy while dark");
	CHECK(!gov_quiet(mach_absolute_time(), 0, false), "incomplete while dark");
	backlight_off = false;
	gov_nap_wait(gov_events);
	CHECK(!blocks && cancels == 1, "relit before arming");
	backlight_off = true;
	on_block = relight;
	gov_nap_wait(gov_events);
	CHECK(!gov_waiting && blocks == 1 && wakes == 1 && !gov_hint_at, "relight wakes without an input boost");
	backlight_off = true;
	uint64_t seen = gov_events;
	relight();
	backlight_off = true;
	gov_nap_wait(seen);
	CHECK(blocks == 1 && cancels == 2, "even a short relight between look and wait cancels");
	on_block = hakios_cpufreq_input;
	gov_nap_wait(gov_events);
	CHECK(!gov_waiting && blocks == 2 && wakes == 2 && gov_hint_at, "side key or touch wakes and boosts");
	CHECK(!gov_quiet(gov_hint_at + 1, 0, true), "the hint suppresses a new nap while still dark");
}

static void
nap_invalid(void)
{
	panel_governor("alioth", "cpu_nap_dark=2");
	hakios_cpufreq_input();
	CHECK(!gov_nap_on && !gov_events && !backlight_checks, "unsupported dark option");
}

static void
nap_both(void)
{
	panel_governor("alioth", "cpu_nap=1 cpu_nap_dark=1");
	for (unsigned i = 0; i < GOV_DOWN_LOOKS; i++) look(0);
	relight();
	CHECK(gov_quiet(mach_absolute_time(), 0, true) && !backlight_checks && !gov_events, "original all-day policy wins");
}

static void
nap_hold(void)
{
	uint32_t top;
	CHECK(hakios_cpufreq_hold(1, 1, &top), "the thermal group");
}

static void
nap_wakeups_for(bool dark_only)
{
	panel_governor("alioth", dark_only ? "cpu_sparse=1 cpu_nap_dark=1" : "cpu_sparse=1 cpu_nap=1");
	backlight_off = dark_only;
	uint64_t seen = gov_events;
	hakios_cpufreq_input();
	gov_nap_wait(seen);
	CHECK(!gov_waiting && !blocks && cancels == 1 && !wakes, "event before wait cancelled the nap");
	gov_hint_at = 0;
	on_block = hakios_cpufreq_hint;
	gov_nap_wait(gov_events);
	CHECK(!gov_waiting && blocks == 1 && wakes == 1 && !gov_hint_at, "isolated frame woke without boosting");
	on_block = hakios_cpufreq_input;
	gov_nap_wait(gov_events);
	CHECK(!gov_waiting && blocks == 2 && wakes == 2 && gov_hint_at, "touch woke with boost");
	on_block = nap_hold;
	gov_nap_wait(gov_events);
	look(100);
	CHECK(!gov_waiting && blocks == 3 && wakes == 3 && epss.wanted[1] == 1, "thermal change woke and capped");
	on_block = NULL;
	gov_nap_wait(gov_events);
	CHECK(!gov_waiting && blocks == 4 && wakes == 3 && cancels == 1, "bounded quiet timeout");
}

static void nap_wakeups(void) { nap_wakeups_for(false); }
static void nap_dark_wakeups(void) { nap_wakeups_for(true); }

/* each group the kernel has all of is governed, said with its table */
static void
governor_starts(void)
{
	governed();
	CHECK(gov_on && gov[0].base != 0 && gov[1].base != 0 && gov[2].base != 0 && gov[3].base == 0, "the three groups");
	CHECK(gov[1].rows == 9 && gov[1].top == 8 && gov[1].row == 8 && gov[1].cores == 0x70, "the big group: %u rows, at %u, cores %#x",
	    gov[1].rows, gov[1].row, gov[1].cores);
	CHECK(gov[1].khz[0] == 300000 && gov[1].khz[8] == 2400000, "its table: %u to %u kHz", gov[1].khz[0], gov[1].khz[8]);
}

/* a row register that reads past the table (a domain not enabled, a value with other bits): the governor's row is the top, and its
 * looks are counted inside the table -- the row was an index into khz[] and looks_at[] as it was read */
static void
governor_row_past_the_table(void)
{
	phone("phone-cmd", 8);
	boot_args = "cpufreq=1 cpu_gov=0 park_small=0";
	hakios_cpufreq_init();
	boot_args = "";
	epss.wanted[1] = 0x80000037;            /* (what the register says, whatever the kernel wrote) */
	gov_start();
	CHECK(gov[1].row == gov[1].top, "the big group taken at its top row, not at %u", gov[1].row);
	look(5);
	CHECK(gov[1].row <= gov[1].top && gov[1].looks_at[gov[1].row] == 1, "a look counted at row %u", gov[1].row);
}

/* down only after four looks that want it, and then to the most any of them wanted */
static void
governor_goes_down_slowly(void)
{
	governed();
	look(10);                               /* 2400 MHz * 10% * 1.25 = 300 MHz: row 0 */
	look(27);                               /* 810 MHz: row 2 (940.8) */
	look(23);                               /* 690 MHz: row 1 (710.4) */
	CHECK(epss.wanted[1] == 8, "three looks: still at the top: %u", epss.wanted[1]);
	look(10);
	CHECK(epss.wanted[1] == 2, "the fourth: the most of the four, row 2: %u", epss.wanted[1]);
	CHECK(epss.wanted[0] == 0 && epss.wanted[2] == 0, "the idle groups after the same four looks: rows %u %u", epss.wanted[0],
	    epss.wanted[2]);
	look(10);
	look(10);
	look(10);
	CHECK(epss.wanted[1] == 2, "three more: %u", epss.wanted[1]);
	look(10);
	CHECK(epss.wanted[1] == 0, "and four: row 0: %u", epss.wanted[1]);
}

/* up at once: to the row that covers the load, or to the top from 90% */
static void
governor_goes_up_at_once(void)
{
	governed();
	for (int i = 0; i < 8; i++) {
		look(0);
	}
	CHECK(epss.wanted[1] == 0, "idle: row 0: %u", epss.wanted[1]);
	look(89);                               /* 300 MHz * 89% * 1.25 = 333.75 MHz: row 1 */
	CHECK(epss.wanted[1] == 1, "busy: the row that covers it, at once: %u", epss.wanted[1]);
	look(0);
	look(0);
	look(0);
	look(50);                               /* 710.4 MHz * 50% * 1.25 = 444 MHz, row 1 again: the looks down start again */
	look(0);
	look(0);
	look(0);
	CHECK(epss.wanted[1] == 1, "not down: a look at its row came between: %u", epss.wanted[1]);
	look(90);
	CHECK(epss.wanted[1] == 8, "90%%: the top: %u", epss.wanted[1]);
}

/* at the run's end the governed groups at their top rows, and no other written */
static void
governor_quiesced(void)
{
	governed();
	for (int i = 0; i < 8; i++) {
		look(0);
	}
	CHECK(epss.wanted[0] == 0 && epss.wanted[1] == 0 && epss.wanted[2] == 0, "low: %u %u %u", epss.wanted[0], epss.wanted[1],
	    epss.wanted[2]);
	hakios_cpufreq_quiesce();
	CHECK(epss.wanted[0] == 7 && epss.wanted[1] == 8 && epss.wanted[2] == 6 && !gov_on, "at the tops again: %u %u %u",
	    epss.wanted[0], epss.wanted[1], epss.wanted[2]);
	CHECK(epss.writes[3] == 0 && epss.elsewhere == 0, "the fourth group and nothing else: %u, %u", epss.writes[3], epss.elsewhere);
}

/* a group with a core the kernel has not got (the loader's) is not governed */
static void
governor_leaves_a_shared_group(void)
{
	phone("phone-cmd", 5);
	boot_args = "cpufreq=1 cpu_gov=0";
	hakios_cpufreq_init();
	boot_args = "";
	gov_start();
	CHECK(gov[0].base != 0 && gov[1].base == 0 && gov[2].base == 0, "only the small group, all of whose cores are ours");
	look(0);
}

/* cpu_gov=0: no governor, and nothing for board/thermal.c to hold through it */
static void
governor_not_asked(void)
{
	uint32_t top = 77;

	phone("phone-cmd", 8);
	boot_args = "cpufreq=1 cpu_gov=0";
	hakios_cpufreq_init();
	gov_start();
	CHECK(!gov_on && gov[1].base == 0, "a group governed");
	CHECK(!hakios_cpufreq_hold(1, 3, &top) && top == 77, "the row is the caller's to write");
}

/* the phone hot: a group goes no higher than it is allowed, however busy its cores and whatever moves; at once down to it,
 * and back up when it is allowed again. The other groups are as they were; at the run's end all at their tops */
static void
governor_held_back(void)
{
	uint32_t top = 0;

	governed();
	look(100);
	CHECK(gov[1].row == 8, "busy, at the top: %u", gov[1].row);
	CHECK(hakios_cpufreq_hold(1, 5, &top) && top == 8, "held: its top is %u", top);
	look(100);
	CHECK(gov[1].row == 5 && epss.wanted[1] == 5 && epss.wanted[0] == 7, "at the row allowed at the next look: %u", epss.wanted[1]);
	hakios_cpufreq_hint();
	look(100);
	CHECK(gov[1].row == 5, "no higher while the interface moves: %u", gov[1].row);
	for (unsigned i = 0; i < 2 * GOV_DOWN_LOOKS; i++) {
		os_atomic_store(&gov_hint_at, 0, relaxed);
		look(0);
	}
	CHECK(gov[1].row == 0, "idle, down as ever: %u", gov[1].row);
	CHECK(hakios_cpufreq_hold(1, UINT32_MAX, &top), "given back");
	look(100);
	CHECK(gov[1].row == 8, "at the top again: %u", gov[1].row);
	CHECK(!hakios_cpufreq_hold(CPUFREQ_GROUPS, 0, &top), "a group there is not");
	CHECK(hakios_cpufreq_hold(1, 2, &top), "held at the run's end");
	gov_quiesce();
	CHECK(epss.wanted[0] == 7 && epss.wanted[1] == 8 && epss.wanted[2] == 6, "all at their tops for the loader: %u %u %u", epss.wanted[0],
	    epss.wanted[1], epss.wanted[2]);
}

/*
 * The small cores parked (park_small, on by default): the eight-core phone with cores 0 to 3 small, each core
 * as busy as fake_busy_pct says, and the parking thread looking every 0.4 ms (fake_delay_divisor 20). Without
 * cpufreq=1: parking touches no clock.
 */
#define WAIT_FOR(cond, ms) do { for (int waited_ = 0; !(cond) && waited_ < (ms); waited_ += 5) usleep(5000); } while (0)

static uint32_t
recommended(void)
{
	return *(volatile uint32_t *)&fake_recommended_cores;
}

static void
big_cores_busy(unsigned pct)
{
	for (unsigned i = 4; i < 8; i++) {
		fake_busy_pct[i] = pct;
	}
}

static void
parking_phone(const char *arguments, unsigned small)
{
	phone("phone-cmd", 8);
	fake_small_cores = small;
	fake_idle_kept = true;
	big_cores_busy(10);
	boot_args = arguments;
	hakios_cpufreq_init();
}

/* parked from the start, given back when the least busy big core is busy, parked again once all are calm */
static void
small_cores_parked(void)
{
	parking_phone("", 0x0f);
	WAIT_FOR(recommended() == 0xf0, 1000);
	CHECK(recommended() == 0xf0, "the big ones only: %#x", recommended());
	big_cores_busy(95);
	WAIT_FOR(recommended() == 0xff, 1000);
	CHECK(recommended() == 0xff, "busy: every core: %#x", recommended());
	big_cores_busy(70);                     /* between calm (60) and busy (85): kept as it is */
	usleep(200000);
	CHECK(recommended() == 0xff, "not calm yet: %#x", recommended());
	big_cores_busy(30);
	WAIT_FOR(recommended() == 0xf0, 1000);
	CHECK(recommended() == 0xf0, "calm: parked again: %#x", recommended());
	CHECK(all_writes() == 0 && epss.elsewhere == 0, "no clock touched: %u", all_writes());
}

/* one big core idle is enough to keep them parked: it is the least busy that counts */
static void
small_cores_kept_parked(void)
{
	parking_phone("", 0x0f);
	WAIT_FOR(recommended() == 0xf0, 1000);
	big_cores_busy(95);
	fake_busy_pct[7] = 20;
	usleep(200000);
	CHECK(recommended() == 0xf0, "a big core has room: still parked: %#x", recommended());
}

/* park_small=0: never parked */
static void
small_cores_not_parked(void)
{
	parking_phone("park_small=0", 0x0f);
	usleep(200000);
	CHECK(recommended() == ~0u, "the scheduler never told: %#x", recommended());
}

/* a phone whose cores are all alike: nothing to park */
static void
nothing_to_park(void)
{
	parking_phone("", 0);
	usleep(200000);
	CHECK(recommended() == ~0u, "the scheduler never told: %#x", recommended());
}

static unsigned
rotations(void)
{
	return __atomic_load_n(&fake_rotations, __ATOMIC_ACQUIRE);
}

/* sched_prime=1: the one core with the highest table is the first the scheduler takes in the big cores' cluster */
static void
prime_first(void)
{
	parking_phone("cpufreq=1 sched_prime=1", 0x0f);
	WAIT_FOR(rotations() == 1, 1000);
	CHECK(rotations() == 1 && fake_rotation_cluster == 1, "told once, of the big cluster: %u, %u", rotations(), fake_rotation_cluster);
	CHECK(fake_rotation_preferred == 0x80 && fake_rotation_left == 0, "core 7 first, none left: %#llx %#llx",
	    (unsigned long long)fake_rotation_preferred, (unsigned long long)fake_rotation_left);
	WAIT_FOR(recommended() == 0xf0, 1000);
	CHECK(recommended() == 0xf0, "the small ones parked as ever: %#x", recommended());
}

/* 2: and a thread leaves a slower big core for it */
static void
prime_gone_to(void)
{
	parking_phone("cpufreq=1 sched_prime=2", 0x0f);
	WAIT_FOR(rotations() == 1, 1000);
	CHECK(fake_rotation_preferred == 0x80 && fake_rotation_left == 0x70, "core 7 first, 4 to 6 left: %#llx %#llx",
	    (unsigned long long)fake_rotation_preferred, (unsigned long long)fake_rotation_left);
	usleep(20000);
	CHECK(!sched_prime_for_frames, "for every thread");
}

/* 3: the same lists, and the scheduler told whose they are (what it makes of them: core_lists_test) */
static void
prime_for_frames(void)
{
	parking_phone("cpufreq=1 sched_prime=3", 0x0f);
	WAIT_FOR(rotations() == 1, 1000);
	CHECK(fake_rotation_preferred == 0x80 && fake_rotation_left == 0x70, "the same two lists");
	WAIT_FOR(sched_prime_for_frames, 1000);
	CHECK(sched_prime_for_frames, "for the threads that make frames");
}

/* not asked, no governor (so no tables), or big cores that are alike: the scheduler is told nothing */
static void
prime_not_asked(void)
{
	parking_phone("cpufreq=1", 0x0f);
	usleep(200000);
	CHECK(rotations() == 0, "told %u times", rotations());
}

static void
prime_switched_off(void)
{
	parking_phone("cpufreq=1 sched_prime=0", 0x0f);
	usleep(200000);
	CHECK(rotations() == 0, "told %u times", rotations());
}

static void
prime_without_governor(void)
{
	parking_phone("cpufreq=1 cpu_gov=0 sched_prime=2", 0x0f);
	usleep(200000);
	CHECK(rotations() == 0, "told %u times", rotations());
}

/* the big cores' clocks are not the hardware's, so their tables are not read: nothing, and not the small cores either */
static void
prime_not_known(void)
{
	phone("phone-cmd", 8);
	epss.enable[1] = epss.enable[2] = 0;
	fake_small_cores = 0x0f;
	fake_idle_kept = true;
	big_cores_busy(10);
	boot_args = "cpufreq=1 sched_prime=2";
	hakios_cpufreq_init();
	WAIT_FOR(recommended() == 0xf0, 1000);
	CHECK(rotations() == 0, "told %u times: %#llx", rotations(), (unsigned long long)fake_rotation_preferred);
}

/* where the three are the faster ones, they are the ones taken first */
static void
prime_slower(void)
{
	phone("phone-cmd", 8);
	memcpy(epss.table[3], epss.table[1], sizeof(epss.table[3]));
	memcpy(epss.table[1], epss.table[2], sizeof(epss.table[1]));
	memcpy(epss.table[2], epss.table[3], sizeof(epss.table[2]));
	fake_small_cores = 0x0f;
	fake_idle_kept = true;
	big_cores_busy(10);
	boot_args = "cpufreq=1 sched_prime=2";
	hakios_cpufreq_init();
	WAIT_FOR(rotations() == 1, 1000);
	CHECK(fake_rotation_preferred == 0x70 && fake_rotation_left == 0x80, "4 to 6 first, 7 left: %#llx %#llx",
	    (unsigned long long)fake_rotation_preferred, (unsigned long long)fake_rotation_left);
}

static void
prime_alike(void)
{
	phone("phone-cmd", 8);
	memcpy(epss.table[2], epss.table[1], sizeof(epss.table[2]));
	fake_small_cores = 0x0f;
	fake_idle_kept = true;
	big_cores_busy(10);
	boot_args = "cpufreq=1 sched_prime=2";
	hakios_cpufreq_init();
	WAIT_FOR(recommended() == 0xf0, 1000);
	CHECK(rotations() == 0, "told %u times", rotations());
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "every_group", every_group }, { "one_core", one_core }, { "some_cores", some_cores }, { "another_soc", another_soc },
		{ "not_in_charge", not_in_charge }, { "enable_not_asked", enable_not_asked }, { "every_core_votes", every_core_votes }, { "core_counts_said", core_counts_said }, { "odd_tables", odd_tables }, { "off_by_default", off_by_default }, { "not_listed", not_listed },
		{ "unknown_board", unknown_board }, { "governor_starts", governor_starts }, { "governor_row_past_the_table", governor_row_past_the_table },
		{ "governor_goes_down_slowly", governor_goes_down_slowly }, { "governor_goes_up_at_once", governor_goes_up_at_once },
		{ "governor_quiesced", governor_quiesced }, { "governor_leaves_a_shared_group", governor_leaves_a_shared_group },
		{ "governor_not_asked", governor_not_asked }, { "governor_held_back", governor_held_back }, { "small_cores_parked", small_cores_parked },
		{ "small_cores_kept_parked", small_cores_kept_parked }, { "small_cores_not_parked", small_cores_not_parked },
		{ "nap_dark", nap_dark }, { "nap_invalid", nap_invalid }, { "nap_both", nap_both },
		{ "nap_eligibility", nap_eligibility }, { "nap_wakeups", nap_wakeups }, { "nap_dark_wakeups", nap_dark_wakeups },
		{ "nothing_to_park", nothing_to_park },
		{ "prime_first", prime_first }, { "prime_gone_to", prime_gone_to }, { "prime_for_frames", prime_for_frames }, { "prime_not_asked", prime_not_asked },
		{ "prime_without_governor", prime_without_governor }, { "prime_alike", prime_alike }, { "prime_not_known", prime_not_known }, { "prime_slower", prime_slower },
		{ "prime_switched_off", prime_switched_off }, { "dark_ceiling", dark_ceiling },
		{ "sparse_frames", sparse_frames }, { "panel_default", panel_default }, { "panel_other_board", panel_other_board },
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
			fprintf(stderr, "%-20s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}
