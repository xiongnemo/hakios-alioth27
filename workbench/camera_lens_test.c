/*
 * The K40's camera stages from the boot arguments to the last register put back: the driver (drivers/board/camera.c)
 * as the kernel compiles it, over a model of the phone it meets. Every access it makes is an access of the model, in a
 * clock that only the model moves, so two drivers that do the same leave the same trace:
 *
 *   the gates    GCC's two camera branches; the clock controller, CSID, IFE and CSIPHY behind them are counted as a
 *                fault when they are asked while their clocks or their domain are off (on the phone that is an abort)
 *   the pins     the three tiles, with four sensors and the PM8008 as I2C devices on their own pairs of pins. A sensor
 *                answers once all it needs is there: its supplies at their voltage, its clock on its pin, its reset high
 *                for as long as its module file says
 *   the rails    the PM8008's LDOs, and RPMh's through the sequencer's first command slot
 *   the frames   RAW10 written through the driver's own page tables, at the address the write master took
 *
 * The tables are made up here (RWCTAB02 as the driver reads it), nothing of a phone's.
 *
 *   camera_lens_test SCENARIO      one scenario a process (LENS_SHOW=1: with what the driver said)
 */
#include <setjmp.h>
#include <sys/mman.h>

#include "fakekernel.h"

extern char log_text[];

/* ---- a clock of the model's ------------------------------------------------------------------------------------ */

static uint64_t now_ns = 1000000;
static void frames_until_now(void);

#define HAKIOS_TIME_H
static void way_out(void);
static void spin_us(uint32_t us) { now_ns += (uint64_t)us * 1000; frames_until_now(); way_out(); }
static inline void __unused sleep_us(uint32_t us) { spin_us(us); }
static void service_turn(void);
static inline void hakios_wait_ms(uint32_t ms, bool spin __unused) { spin_us(ms * 1000); service_turn(); }
static inline uint64_t __unused now_us(void) { return now_ns / 1000; }

#include "board/kernel.h"

static jmp_buf driver_done;
static int run_here(thread_continue_t fn, void *arg, thread_t *thread)
{
	*thread = NULL;
	if (setjmp(driver_done) == 0) {
		fn(arg, 0);
	}
	return KERN_SUCCESS;
}
#define kernel_thread_start(fn, arg, thread)    run_here(fn, arg, thread)
#define thread_terminate(thread)                longjmp(driver_done, 1)
#define mach_absolute_time()                    now_ns
/* (when nobody asks for more frames the driver's thread would sleep here for good) */
static bool reader_comes(void);
#define msleep(channel, lock, priority, why, time) ((void)(time), reader_comes() ? 0 : (lck_mtx_unlock(lock), longjmp(driver_done, 1), 0))

/* ---- memory the camera can reach ------------------------------------------------------------------------------- */

#define MEMORY          0x20000000ul
#define MEMORY_BYTES    (96u << 20)
static size_t memory_used;

vm_offset_t ml_io_map(vm_offset_t phys, vm_size_t size __unused) { return phys; }
uint64_t kvtophys(vm_offset_t va) { return va; }

int
kmem_alloc(void *map __unused, vm_offset_t *address, vm_size_t size, int flags __unused, int tag __unused)
{
	*address = MEMORY + memory_used;
	memory_used += round_page(size);
	if (memory_used > MEMORY_BYTES) {
		abort();
	}
	return KERN_SUCCESS;
}

static unsigned frees;
void kmem_free(void *map __unused, vm_offset_t address __unused, vm_size_t size __unused) { frees++; }

static const uint8_t *table_file;
static uint64_t table_size;
static char table_name[32];
static const uint8_t *other_file[3];                    /* the front and the ultra-wide module's own, where the main one is served as well */
static uint64_t other_size[3];

const uint8_t *
hakios_wifi_file(const char *name, uint64_t *size)
{
	snprintf(table_name, sizeof(table_name), "%s", name);
	for (unsigned i = 1; i < 3; i++) {
		if (other_file[i] && strstr(name, i == 1 ? "s5k3t2" : "imx355")) {
			*size = other_size[i];
			return other_file[i];
		}
	}
	*size = table_size;
	return table_file;
}

static unsigned rpmh_held;
void hakios_rpmh_lock(void) { rpmh_held++; }
void hakios_rpmh_unlock(void) { rpmh_held--; }
void hakios_spmi_lock(void) { }
void hakios_spmi_unlock(void) { }
struct fake_lock hakios_smmu_lock = { PTHREAD_MUTEX_INITIALIZER };

/* the live stream's memory and its loans, as camera_map.h asks for them: one ring at a time, and one of its places lent */
static size_t storage_from;
static unsigned loans;
static uint64_t loan_bytes;
/* what goes wrong in the session that runs: the module answers nothing at all; it acknowledges nothing it is sent from that byte of the
 * session's on, so many times; camcc's PLL does not lock; the domain does not go off; a loan whose end nobody confirms */
#define AT_EXPOSURE     ~0u                             /* (from the first exposure the service asks for) */
static struct ill {
	bool deaf, unlocked, stays_on, held;
	unsigned mute, times;
} ill;
void *
hakios_cam_storage(uint64_t n, vm_offset_t *a)
{
	storage_from = memory_used;
	return kmem_alloc(NULL, a, n, 0, 0) == KERN_SUCCESS ? (void *)*a : NULL;
}
/* (the page tables that came after it are given back before it) */
void hakios_cam_drop(void *m __unused) { frees++; memory_used = storage_from; }
void *hakios_cam_readonly(void *m, uint64_t o, uint64_t n, uint64_t *a) { loans++; loan_bytes = n; *a = (uint64_t)m + o; return &loans; }
bool hakios_cam_revoke(void *m) { loans -= m == &loans; return m == &loans && !ill.held; }
/* (no preview goes straight to a surface here: cam_gpu=1 is the capture service's, camera_device_test) */
bool hakios_cam_direct(uint32_t sid __unused) { return false; }

/* ---- the driver ------------------------------------------------------------------------------------------------- */

#pragma GCC diagnostic ignored "-Wformat"
#ifndef __clang__
#pragma GCC diagnostic ignored "-Wclobbered"
#endif
#define KERNEL 1
#define HAKIOS_MMIO_TEST 1
#define KONA_CAMERA_MAP_TEST 1
typedef uint64_t vm_map_offset_t;
typedef int vm_prot_t;
#define VM_WIMG_IO 2
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define PE_boot_args() boot_args
#include <sys/proc_private.h>
#include <sys/vnode.h>
/* (the one program that may open the node: the fake kernel's lookup knows another) */
static int
service_file(const char *path, int flags __unused, vnode_t *file, vfs_context_t context __unused)
{
	if (strcmp(path, "/usr/libexec/cameracaptured")) {
		return ENOENT;
	}
	*file = fake_executable;
	return 0;
}
#define vnode_lookup service_file
vm_offset_t io_map(vm_map_offset_t p __unused, vm_size_t s __unused, unsigned int f __unused, vm_prot_t prot __unused,
    bool temporary __unused) { abort(); }
void ml_io_unmap(vm_offset_t addr __unused, vm_size_t size __unused) { abort(); }
#include "board/board.c"
vm_offset_t ml_io_map_unmappable(vm_offset_t phys, vm_size_t size, unsigned int flags);
#include "board/camera.c"
#undef printf
#undef mach_absolute_time
#undef vnode_lookup
#include "cmd_db_image.h"

uint64_t loader_recording[3];

vm_offset_t
ml_io_map_unmappable(vm_offset_t phys, vm_size_t size __unused, unsigned int flags __unused)
{
	return phys == 0x80860000 ? (vm_offset_t)DB : 0;
}

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

/* something the phone would have answered with an abort, a wrong voltage or a wrong picture */
static unsigned faults;
static void
amiss(const char *what, uint64_t where)
{
	if (faults++ < 12) {
		fprintf(stderr, "model: %s (%#llx)\n", what, (unsigned long long)where);
	}
}

#include "alioth_modules.h"

static const struct module *lens = &modules[0];         /* the one the scenario asks for: the others must stay dark */

/* ---- what happened, in order --------------------------------------------------------------------------------------- */

static struct { uint8_t kind, on; uint64_t at; } happened[64];
static unsigned happenings;

static void
happen(uint8_t kind, bool on)
{
	if (happenings < 64) {
		happened[happenings].kind = kind;
		happened[happenings].on = on;
		happened[happenings++].at = now_ns;
	}
}

/* (the writes in their order; the reads between two of them as a sum, since a compiler may ask two arguments in either order) */
static struct { uint64_t hash, between; unsigned reads, writes; } trace = { .hash = 14695981039346656037ull };

static uint64_t
mixed(uint64_t h, uint64_t v)
{
	for (unsigned i = 0; i < 8; i++) {
		h = (h ^ (v >> 8 * i & 255)) * 1099511628211ull;
	}
	return h;
}

static void
traced(vm_offset_t address, uint32_t value, bool write)
{
	uint64_t one = mixed(mixed(14695981039346656037ull, address), value);

	if (write) {
		trace.hash = mixed(mixed(mixed(trace.hash, trace.between), one), now_ns);
		trace.between = 0;
		trace.writes++;
	} else {
		trace.between += one;
		trace.reads++;
	}
}
/* ---- registers that keep what they are given ------------------------------------------------------------------------ */

#define CELLS 16384
static struct { vm_offset_t address; uint32_t value; } cells[CELLS];

static uint32_t *
cell(vm_offset_t address)
{
	unsigned at = (unsigned)((address >> 2) * 2654435761u) % CELLS;

	while (cells[at].address != 0 && cells[at].address != address) {
		at = (at + 1) % CELLS;
	}
	cells[at].address = address;
	return &cells[at].value;
}

/* ---- the rails ------------------------------------------------------------------------------------------------------ */

#define OFF             0x80000000u
#define GCC_AT          0x100000ul
#define CC_AT           0xad00000ul
#define TITAN_AT        (CC_AT + 0xc144)
static uint8_t pm[0x4700], pm_found[sizeof(pm)];
static uint32_t votes[3][3];                            /* ldoc2, ldoc3, ldoc5: voltage, enable, mode */
static unsigned vote_count[3], withdrawn[3];
static const char *const rail_name[3] = { "ldoc2", "ldoc3", "ldoc5" };
static int silent_rail = -1;                            /* a rail whose request RPMh never answers */
static int shown_rail = -1;                             /* a rail the PMIC arbiter has a channel for (this phone's firmware has none) */
static uint32_t others_mv;                              /* ... and what somebody else has it at, 0: nobody does */

static uint32_t
rail_mv(unsigned r)
{
	return votes[r][1] ? votes[r][0] : (int)r == shown_rail ? others_mv : 0;
}
static uint64_t pm_awake_at;

static uint32_t
supply_mv(unsigned i)
{
	if (lens->supply[i].ldo) {
		unsigned base = lens->supply[i].ldo;

		return pm[base + 0x46] & 0x80 ? pm[base + 0x40] | (unsigned)pm[base + 0x41] << 8 : 0;
	}
	for (unsigned r = 0; r < 3; r++) {
		if (lens->supply[i].rail && !strcmp(rail_name[r], lens->supply[i].rail)) {
			return rail_mv(r);
		}
	}
	return lens->supply[i].mv;
}

static void
supply_changed(unsigned ldo, int rail, bool on)
{
	for (unsigned i = 0; i < 4 && lens->supply[i].mv; i++) {
		if (ldo ? lens->supply[i].ldo == ldo : lens->supply[i].rail && !strcmp(lens->supply[i].rail, rail_name[rail])) {
			happen(lens->supply[i].kind, on);
			if (on && supply_mv(i) != lens->supply[i].mv) {
				amiss("a supply at the wrong voltage", supply_mv(i));
			}
			return;
		}
	}
	amiss("a supply that is not this sensor's", ldo ? ldo : (unsigned)rail);
}

/* RPMh's sequencer: the first slot for supplies, the second for the two shared corners */
#define RSC_AT          0x18220000ul
#define SLOT0           (RSC_AT + 0xd00)
#define SLOT1           (SLOT0 + 0x2a0)
static unsigned corner_requests;

static void
rsc_wr(vm_offset_t a, uint32_t v)
{
	if (!rpmh_held && !leaving) {
		amiss("the sequencer written without its lock", a);
	}
	if (a == SLOT0 + 8) {
		*cell(SLOT0 + 4) &= ~v;
		return;
	}
	*cell(a) = v;
	if ((a != SLOT0 + 0x14 && a != SLOT1 + 0x14) || !(v & 1u << 24)) {
		return;
	}
	vm_offset_t slot = a - 0x14;
	for (unsigned c = 0; c < 16; c++) {
		if (!(*cell(slot + 0x1c) >> c & 1)) {
			continue;
		}
		uint32_t where = *cell(slot + 0x34 + 20 * c), value = *cell(slot + 0x38 + 20 * c);

		*cell(slot + 0x3c + 20 * c) = 0x10100;
		if (slot == SLOT1) {
			if ((c ? 0x30010u : 0x30080u) != where || value != (c ? 5u : 4u)) {
				amiss("a shared corner at another level", where);
			}
			corner_requests += c == 0;
			continue;
		}
		unsigned r = (where - 0x42000) >> 8, field = (where & 0xff) / 4;

		if (r > 2 || field > 2) {
			amiss("a request for a resource the camera has not", where);
			continue;
		}
		bool was = votes[r][1] != 0;

		votes[r][field] = value;
		if (field == 1) {
			vote_count[r]++;
			withdrawn[r] += !value;
			if (!value && r == 0) {
				amiss("the panel's supply voted off", where);
			}
			if (was != (value != 0)) {
				supply_changed(0, (int)r, value != 0);
			}
		} else if (field == 2 && value != 7) {
			amiss("a supply not in its high power mode", value);
		}
	}
	if (slot == SLOT1) {
		*cell(SLOT0 + 4) |= 2;
	} else if (silent_rail < 0 || !votes[silent_rail][1]) {
		*cell(SLOT0 + 4) |= 1;
	}
}

/* ---- the pins, and what hangs on them --------------------------------------------------------------------------------- */

static struct { uint32_t cfg, io; } pin[128], pin_found[128];
static uint64_t running_at;                             /* since when the sensor is out of reset, 0: it is not */
static uint8_t chip_reg[65536];
static unsigned chip_writes, sent_early, wrong_chip_asked;
static unsigned writes_before;                          /* ... and how many there were when the session began */
static bool pictures;                                   /* the sensor is streaming */
static uint64_t stopped_at;                             /* ... and when it was told to stop */
static void stream_changed(void);

static unsigned
pin_at(vm_offset_t a)
{
	unsigned n = (unsigned)((a & 0xfffff) >> 12);
	vm_offset_t tile = n == 48 || n == 49 ? 0xf500000 : 0xf900000;

	return (a & ~(vm_offset_t)0xfffff) == tile && (a & 0xffb) == 0 && n < 128 ? n : 999;
}

/* a pin a master drives low; or lets go, and its pull-up has it high */
static bool
let_go(unsigned n)
{
	return !(pin[n].cfg & 1u << 9) || (pin[n].io & 2);
}

static bool
clock_on_pin(void)
{
	return (pin[94 + lens->clock].cfg & 0x3c) == 4 && !(*cell(CC_AT + 0x5018 + 0x1c * lens->clock) & OFF) &&
	       (*cell(CC_AT + 0x5018 + 0x1c * lens->clock) & 1);
}

static bool
sensor_lives(void)
{
	for (unsigned i = 0; i < 4 && lens->supply[i].mv; i++) {
		if (supply_mv(i) != lens->supply[i].mv) {
			return false;
		}
	}
	uint32_t ms = 0;
	for (const struct step *s = lens->up; s->kind != 0xff; s++) {
		ms = s->ms;             /* (the last step's: how long after its reset it listens) */
	}
	return clock_on_pin() && running_at && now_ns - running_at >= ms * 1000000ull;
}

/* five pairs of pins, a device each (the PM8008 is two): what the bits on them say */
enum { AT_REST, STARTED, TAKES, ANSWERS, GIVES, LISTENS };
static struct wire {
	unsigned sda;
	bool was_sda, was_scl, pull, reading;
	unsigned state, bits, bytes, who;
	uint8_t shift;
	uint32_t at;
} wires[5] = { { .sda = 48 }, { .sda = 101 }, { .sda = 103 }, { .sda = 105 }, { .sda = 107 } };
static uint8_t
device_read(struct wire *w)
{
	uint32_t at = w->at++;

	if (w->sda == 48) {
		if (at >= sizeof(pm)) {
			return 0xff;
		}
		if (w->who == 9 && (at & 0xff) == 8) {
			return pm[(at & ~0xffu) + 0x46] & 0x80 ? 0x87 : 0;
		}
		return pm[at];
	}
	return chip_reg[at & 0xffff];
}

static void
device_written(struct wire *w, uint8_t v)
{
	uint32_t at = w->at++;

	if (w->sda != 48) {
		chip_writes++;
		chip_reg[at & 0xffff] = v;
		if ((at & 0xffff) == 0x100) {
			stopped_at = pictures && !(v & 1) ? now_ns : stopped_at;
			pictures = v & 1;
			stream_changed();
		}
		return;
	}
	if (at >= sizeof(pm)) {
		amiss("a PM8008 register it has not", at);
		return;
	}
	uint8_t was = pm[at];

	pm[at] = v;
	if (w->who == 8 && at != 0x950) {
		amiss("a register of the PM8008's chip that is not its enable", at);
	}
	if (w->who == 9) {
		unsigned base = at & ~0xffu, o = at & 0xff;

		if (o != 0x40 && o != 0x41 && o != 0x45 && o != 0x46) {
			amiss("a register of an LDO that is not its own", at);
		}
		if (o == 0x46 && ((was ^ v) & 0x80)) {
			supply_changed(base, -1, v & 0x80);
		} else if (o != 0x46 && (pm[base + 0x46] & 0x80)) {
			amiss("an LDO changed while it is on", at);
		}
	}
}

/* the device of these pins answers to that address now */
static bool
device_there(struct wire *w, unsigned address)
{
	if (w->sda == 48) {
		w->who = address;
		return (address == 8 || address == 9) && (pin[77].cfg & 0x23c) == 0x200 && (pin[77].io & 2) &&
		       now_ns - pm_awake_at >= 5000000;
	}
	if (w->sda != lens->sda || address != lens->slave) {
		wrong_chip_asked++;
		amiss("a sensor that is not the one asked for, spoken to", address | w->sda << 8);
		return false;
	}
	if (ill.deaf) {
		return false;
	}
	if (!sensor_lives()) {
		sent_early++;
		amiss("the sensor spoken to before it listens", address);
		return false;
	}
	return true;
}

/* a whole byte from the master: the address, the register's two, then what is written there. True: acknowledged */
static bool
byte_taken(struct wire *w, uint8_t v)
{
	if (w->bytes++ == 0) {
		w->reading = v & 1;
		if (!device_there(w, v >> 1)) {
			return false;
		}
		if (!w->reading) {
			w->at = 0;
		}
	} else if (w->bytes <= 3) {
		w->at = (w->at << 8 | v) & 0xffff;
	} else if (w->sda != 48 && ill.times && ill.mute != AT_EXPOSURE && chip_writes - writes_before >= ill.mute) {
		ill.times -= ill.times != ~0u;
		return false;
	} else {
		device_written(w, v);
	}
	return true;
}

static void
wire_moved(struct wire *w)
{
	bool scl = let_go(w->sda + 1), sda = let_go(w->sda) && !w->pull;

	if (scl && w->was_scl && sda != w->was_sda) {
		w->state = sda ? AT_REST : STARTED;     /* (the data line moved under a high clock: a stop, or a start) */
		w->bits = w->bytes = 0;
	} else if (scl && !w->was_scl) {
		if (w->state == TAKES) {
			w->shift = (uint8_t)(w->shift << 1 | sda);
			w->bits++;
		} else if (w->state == LISTENS) {
			w->reading = !sda;              /* (acknowledged: the master wants another) */
		}
	} else if (!scl && w->was_scl) {
		/* the clock has fallen: the device changes what it holds */
		switch (w->state) {
		case STARTED:
			w->state = TAKES;
			w->bits = 0;
			break;
		case TAKES:
			if (w->bits == 8) {
				w->pull = byte_taken(w, w->shift);
				w->state = w->pull ? ANSWERS : AT_REST;
			}
			break;
		case GIVES:
			if (++w->bits < 8) {
				w->pull = !(w->shift >> (7 - w->bits) & 1);
			} else {
				w->pull = false;
				w->state = LISTENS;
			}
			break;
		case ANSWERS:
		case LISTENS:
			w->bits = 0;
			if (w->state == LISTENS && !w->reading) {
				w->state = AT_REST;
			} else if (w->reading) {
				w->shift = device_read(w);
				w->pull = !(w->shift >> 7);
				w->state = GIVES;
			} else {
				w->pull = false;
				w->state = TAKES;
			}
			break;
		default:
			break;
		}
	}
	w->was_scl = scl;
	w->was_sda = let_go(w->sda) && !w->pull;
}
static void
pin_wr(vm_offset_t a, uint32_t v)
{
	unsigned n = pin_at(a);

	if (n == 999 || (n != 48 && n != 49 && n != 77 && n != lens->reset && n != 94 + lens->clock && n != lens->sda && n != lens->sda + 1)) {
		amiss("a pin that is not the camera's", a);
		return;
	}
	bool low = (pin[n].cfg & 1u << 9) && !(pin[n].io & 2), high = (pin[n].cfg & 1u << 9) && (pin[n].io & 2);
	bool clocked = clock_on_pin();

	if (a & 4) {
		pin[n].io = v;
	} else {
		pin[n].cfg = v;
	}
	bool low_now = (pin[n].cfg & 1u << 9) && !(pin[n].io & 2), high_now = (pin[n].cfg & 1u << 9) && (pin[n].io & 2);

	if (n == 77 && high_now && !high) {
		pm_awake_at = now_ns;
	}
	if (n == lens->reset) {
		if (low_now && !low) {
			happen(8, false);
		}
		if (high_now && !high) {
			happen(8, true);
			running_at = now_ns;
		}
		if (!high_now) {
			running_at = 0;
			pictures = false;       /* (held in reset it sends nothing, whether or not it was told to stop) */
			stream_changed();
		}
	}
	if (clocked != clock_on_pin()) {
		happen(0, !clocked);
	}
	for (unsigned i = 0; i < 5; i++) {
		if (n == wires[i].sda || n == wires[i].sda + 1) {
			wire_moved(&wires[i]);
		}
	}
}

static uint32_t
pin_rd(vm_offset_t a)
{
	unsigned n = pin_at(a);

	if (n == 999) {
		amiss("a pin outside the tiles", a);
		return 0;
	}
	if (!(a & 4)) {
		return pin[n].cfg;
	}
	for (unsigned i = 0; i < 5; i++) {
		if (n == wires[i].sda) {
			return (pin[n].io & 2) | (let_go(n) && !wires[i].pull);
		}
	}
	return (pin[n].io & 2) | let_go(n);
}

/* ---- the clock controller --------------------------------------------------------------------------------------------- */

static bool
bus_runs(void)
{
	return *cell(GCC_AT + 0xb008) == 1 && *cell(GCC_AT + 0xb040) == 1;
}

static bool
is_root(uint32_t o)
{
	static const uint16_t cmd[] = { 0x5000, 0x501c, 0x5038, 0x5054, 0x6000, 0x6020, 0x6040, 0x6060, 0x6080, 0x60a0, 0x7058, 0xc0f8,
		                            0xa068, 0xc01c, 0xc000 };
	for (unsigned i = 0; i < sizeof(cmd) / sizeof(cmd[0]); i++) {
		if (cmd[i] == o) {
			return true;
		}
	}
	return false;
}

static bool
is_branch(uint32_t o)
{
	static const uint16_t at[] = { 0x5018, 0x5034, 0x5050, 0x506c, 0xc0f4, 0xc040, 0xc018, 0xc034, 0xc03c, 0xc11c, 0xc114, 0xc044 };
	for (unsigned i = 0; i < sizeof(at) / sizeof(at[0]); i++) {
		if (at[i] == o) {
			return true;
		}
	}
	for (unsigned phy = 0; phy < 6; phy++) {
		if (o == 0x6018 + 0x20 * phy || o == 0x601c + 0x20 * phy) {
			return true;
		}
	}
	return false;
}

static void
cc_check(vm_offset_t a)
{
	if (!bus_runs()) {
		amiss("the clock controller asked while its bus is gated", a);
	} else if (a != TITAN_AT && !(*cell(TITAN_AT) & OFF)) {
		amiss("a clock asked while the domain is off", a);
	}
}

static void
cc_wr(vm_offset_t a, uint32_t v)
{
	uint32_t o = (uint32_t)(a - CC_AT);
	bool clocked = clock_on_pin();

	cc_check(a);
	if (a == TITAN_AT) {
		*cell(a) = v & 1 ? (ill.stays_on ? *cell(a) : v & ~OFF) : v | OFF;
	} else if (is_root(o)) {
		*cell(a) = v & ~1u;
	} else if (is_branch(o)) {
		*cell(a) = v & 1 ? v & ~OFF : v | OFF;
	} else {
		*cell(a) = v;
	}
	if (o == 0x38) {
		*cell(CC_AT) = v & 1 && !ill.unlocked ? *cell(CC_AT) | OFF : *cell(CC_AT) & ~OFF;
	}
	if (o == 0) {
		*cell(a) = (v & ~OFF) | (*cell(CC_AT + 0x38) & 1 ? OFF : 0);
	}
	if (clocked != clock_on_pin()) {
		happen(0, !clocked);
	}
}

/* ---- the receiver, the write master and the PHY ------------------------------------------------------------------------ */

#define IFE_AT          0xacd9000ul
#define CSID_AT         (IFE_AT + 0x200)
#define PHY_AT(n)       (0xac6a000ul + 0x2000 * (n))
#define SMMU_AT         0x15000000ul
#define PAGES           128
static uint64_t next_start, done_at;
static uint32_t taken_address, written_address, frames_made, frames_wanted;  /* (wanted: the service's reader goes away after that many) */
static uint32_t leave_at;                               /* the kernel leaves at that frame, its threads where they are */
static bool address_waiting;
static uint8_t bars_order = 0xff;                       /* 0xff: the module's own */
static unsigned damage;                                 /* 1: lines too short; 2: seven colours; 3: a short frame; 4: all black; 5: no frame;
                                                         * 6: the first frame short; 7: one frame's end said twice */
static uint32_t line_errors;

static uint8_t *
dma(uint32_t address)
{
	for (unsigned n = 0; n < 16; n++) {
		uint32_t smr = *cell(SMMU_AT + SMMU_SMR(n));

		if (!(smr >> 31) || ((smr ^ 0x800) & 0x7fff & ~(smr >> 16))) {
			continue;
		}
		uint32_t bank = *cell(SMMU_AT + SMMU_S2CR(n)) & 255;
		vm_offset_t cb = SMMU_AT + (PAGES + bank) * 4096ul;

		if (!(*cell(cb + SMMU_CB_SCTLR) & 1)) {
			break;
		}
		const uint64_t *table = (const uint64_t *)(uintptr_t)(*cell(cb + SMMU_CB_TTBR0) & ~4095u);

		for (int shift = 30; shift >= 12; shift -= 9) {
			uint64_t entry = table[address >> shift & 511];

			if ((entry & 3) != 3) {
				return NULL;
			}
			table = (const uint64_t *)(uintptr_t)(entry & 0xffffff000ull);
		}
		return (uint8_t *)(uintptr_t)table + (address & 4095);
	}
	return NULL;
}

static bool
phy_runs(void)
{
	vm_offset_t p = PHY_AT(lens->phy);
	uint32_t want = lens->lanes == 4 ? 0xd5 : 0x85;

	return *cell(p + 0x814) == want && *cell(p + 0x800) == 2 && *cell(p + 0x8) == lens->settle &&
	       *cell(CSID_AT + 0x100) == ((lens->lanes - 1) | (lens->lanes == 4 ? 0x3210u : 0x10u) << 4 | lens->phy << 20);
}

static bool
inside_pattern(void)
{
	return *cell(CSID_AT + K_CSID_TPG_CTRL) & 1;
}

static bool
frames_come(void)
{
	return damage != 5 && (*cell(IFE_AT + K_WM0_CFG) & 1) && (inside_pattern() || (pictures && phy_runs()));
}

static void
stream_changed(void)
{
	if (!frames_come()) {
		next_start = done_at = 0;
	} else if (!next_start) {
		next_start = now_ns + 1000000;
	}
}

static unsigned
frame_width(void)
{
	return inside_pattern() ? *cell(CSID_AT + K_CSID_TPG_DT0_CFG0) >> 16 : lens->width;
}
static unsigned
frame_height(void)
{
	return inside_pattern() ? *cell(CSID_AT + K_CSID_TPG_DT0_CFG0) & 0xffff : lens->height;
}

/* one line of the picture: SMIA's eight bars, or a ramp that no one takes for them */
static void
line(uint8_t *to, unsigned width, unsigned y)
{
	static const uint8_t bar[8] = { 7, 3, 6, 2, 5, 1, 4, 0 };       /* white yellow cyan green magenta red blue black: [0] R, [1] G, [2] B */
	unsigned order = bars_order != 0xff ? bars_order : lens->order;
	unsigned red = (const uint8_t[]){ 0, 1, 2, 3 }[order & 3], blue = red ^ 3;
	bool bars = chip_reg[0x600] == 0 && chip_reg[0x601] == 2;

	for (unsigned x = 0; x < width; x += 4) {
		uint16_t v[4];

		for (unsigned i = 0; i < 4; i++) {
			unsigned site = (y & 1) << 1 | ((x + i) & 1), c = site == red ? 0 : site == blue ? 2 : 1;
			unsigned column = ((x + i) & ~1u) * 8 / width;

			if (damage == 2 && column == 7) {
				column = 6;
			}
			v[i] = bars ? (bar[column] >> c & 1 ? 1023 : 0) : (uint16_t)(64 + (x + i) * 800 / width + (y & 15));
			if (damage == 4) {
				v[i] = 64;
			}
		}
		uint8_t *g = to + x / 4 * 5;

		for (unsigned i = 0; i < 4; i++) {
			g[i] = (uint8_t)(v[i] >> 2);
		}
		g[4] = (uint8_t)((v[0] & 3) | (v[1] & 3) << 2 | (v[2] & 3) << 4 | (v[3] & 3) << 6);
	}
}

static void
frame_written(uint32_t address)
{
	static uint8_t pair[2][8192 * 10 / 8 + 16];
	unsigned width = frame_width(), height = frame_height(), stride = *cell(IFE_AT + K_WM0_IMAGE_CFG_2);
	unsigned bytes = width * 10 / 8;

	line(pair[0], width, 0);
	line(pair[1], width, 1);
	for (unsigned y = 0; y < height; y++) {
		if (!(chip_reg[0x601] == 2) && !inside_pattern() && y % 64 < 2) {
			line(pair[y & 1], width, y);
		}
		uint64_t at = (uint64_t)address + (uint64_t)y * stride;

		if (damage == 1) {
			at = (uint64_t)address + (uint64_t)y * (bytes & ~15u);
		}
		for (unsigned done = 0; done < bytes;) {
			unsigned n = MIN(bytes - done, 4096 - (unsigned)((at + done) & 4095));
			uint8_t *to = dma((uint32_t)(at + done));

			if (!to) {
				amiss("the write master past its memory", at + done);
				return;
			}
			memcpy(to, pair[y & 1] + done, n);
			done += n;
		}
	}
}

static void
frames_until_now(void)
{
	if (!next_start) {
		return;
	}
	uint32_t fps = inside_pattern() ? 30000 : lens->fps_milli;
	uint64_t period = 1000000000000ull / fps;

	for (;;) {
		if (done_at && done_at <= now_ns) {
			frame_written(taken_address);
			written_address = taken_address;
			frames_made++;
			done_at = 0;
			*cell(IFE_AT + K_BUS_IRQ_STATUS0) |= K_BUS_DONE0;
			if (frames_made == frames_wanted) {
				darwin_open = false;
			}
		} else if (!done_at && next_start <= now_ns) {
			if (address_waiting) {
				taken_address = *cell(IFE_AT + K_WM0_IMAGE_ADDR);
				address_waiting = false;
				*cell(IFE_AT + K_BUS_IRQ_STATUS0) |= K_BUS_RUP0;
			}
			done_at = next_start + period * 98 / 100;
			next_start += period;
		} else {
			return;
		}
	}
}

static void service_dies(void);

static void
way_out(void)
{
	service_dies();
	if (leave_at && frames_made >= leave_at) {
		leave_at = 0;
		hakios_camera_quiesce();
		longjmp(driver_done, 1);
	}
}

static void
block_check(vm_offset_t a)
{
	static const uint16_t five[] = { 0xc0f4, 0xc040, 0xc018, 0xc034, 0xc03c };

	for (unsigned i = 0; i < 5; i++) {
		if ((*cell(CC_AT + five[i]) & (OFF | 1)) != 1) {
			amiss("the receiver asked while its clocks are off", a);
			return;
		}
	}
}

static uint32_t
ife_rd(vm_offset_t a)
{
	block_check(a);
	if (a == CSID_AT + K_CSID_RDI0_BYTES_PING || a == CSID_AT + K_CSID_RDI0_BYTES_PONG) {
		/* (two counters in turn: the frame just done, and the one before it) */
		unsigned frame = frames_made - (a == CSID_AT + K_CSID_RDI0_BYTES_PONG);

		return frame ? frame_width() * 10 / 8 * (frame_height() - (damage == 3 || (damage == 6 && frame == 1))) : 0;
	}
	if (a == CSID_AT + K_CSID_CSI2_RX_CRC) {
		return line_errors;
	}
	if (a == CSID_AT + K_CSID_CSI2_RX_PKTS) {
		return frames_made * (frame_height() + 2);
	}
	return *cell(a);
}

static void
ife_wr(vm_offset_t a, uint32_t v)
{
	block_check(a);
	if (a == CSID_AT + K_CSID_IRQ_CMD) {
		*cell(CSID_AT + K_CSID_TOP_IRQ_STATUS) &= ~*cell(CSID_AT + K_CSID_TOP_IRQ_CLEAR);
		*cell(CSID_AT + K_CSID_TOP_IRQ_CLEAR) = 0;
	} else if (a == CSID_AT + K_CSID_RST_STROBES) {
		*cell(CSID_AT + K_CSID_TOP_IRQ_STATUS) |= 1;
	} else if (a == IFE_AT + K_IFE_IRQ_CMD) {
		*cell(IFE_AT + K_IFE_IRQ_STATUS0) &= ~*cell(IFE_AT + K_IFE_IRQ_CLEAR0);
		*cell(IFE_AT + K_IFE_IRQ_CLEAR0) = 0;
	} else if (a == IFE_AT + K_IFE_GLOBAL_RESET) {
		*cell(IFE_AT + K_IFE_IRQ_STATUS0) |= K_IFE_RESET_DONE;
		*cell(IFE_AT + K_WM0_CFG) = 0;
	} else if (a == IFE_AT + K_BUS_IRQ_GLOBAL_CLEAR) {
		bool end = (*cell(IFE_AT + K_BUS_IRQ_STATUS0) & (K_BUS_DONE0 | K_BUS_RUP0)) == K_BUS_DONE0;

		*cell(IFE_AT + K_BUS_IRQ_STATUS0) &= ~*cell(IFE_AT + K_BUS_IRQ_CLEAR0);
		*cell(IFE_AT + K_BUS_IRQ_CLEAR0) = 0;
		if (damage == 7 && end && frames_made > 1) {
			*cell(IFE_AT + K_BUS_IRQ_STATUS0) |= K_BUS_DONE0;
			damage = 0;
			now_ns += 100;  /* (and the poll after it comes before the next start) */
			next_start += 2000000;
		}
	} else if (a == IFE_AT + K_IFE_REG_UPDATE) {
		address_waiting = v & 1;
	} else {
		*cell(a) = v;
	}
	stream_changed();
}

/* the arbiter, and its seventh channel: the rail shown, its status, its enable and its set point as the PMIC has them */
#define ARB_AT          0xc440000ul
#define SHOWN_AT        (0xe600000ul + 0x80 * 7)

static void
shown_asked(uint32_t command)
{
	unsigned reg = command >> 4 & 0xff;
	uint32_t mv = rail_mv((unsigned)shown_rail);

	if (!(command & 1u << 27)) {
		amiss("the PMIC written through a channel for looking", command);
	}
	*cell(SHOWN_AT + 0x18) = reg == 0x40 ? mv : reg == 0x46 || reg == 0x08 ? (mv ? 0x80 : 0) : 0xff;
	*cell(SHOWN_AT + 0x08) = 1;
}

/* ---- every access ------------------------------------------------------------------------------------------------------- */

static uint32_t
model_rd(vm_offset_t a)
{
	if (a == GCC_AT + 0xb008 || a == GCC_AT + 0xb040 || a == GCC_AT + 0xb02c || a == GCC_AT + 0xb030) {
		return *cell(a);
	}
	if (a >= CC_AT && a < CC_AT + 0x10000) {
		cc_check(a);
		return *cell(a);
	}
	if (a >= 0xf100000 && a < 0xfa00000) {
		return pin_rd(a);
	}
	if (a >= RSC_AT && a < RSC_AT + 0x10000) {
		return a == SLOT0 + 0x18 || a == SLOT1 + 0x18 ? 1 : *cell(a);
	}
	if (a >= IFE_AT && a < IFE_AT + 0x2200) {
		return ife_rd(a);
	}
	if (a >= PHY_AT(0) && a < PHY_AT(6)) {
		unsigned n = (unsigned)((a - PHY_AT(0)) >> 13);

		/* (its own branch, and its timer's, from PLL0's 600 MHz by two) */
		if (n != lens->phy || (*cell(CC_AT + 0x601c + 0x20 * n) & (OFF | 1)) != 1 || (*cell(CC_AT + 0x6018 + 0x20 * n) & (OFF | 1)) != 1 ||
		    (*cell(CC_AT + 0x6004 + 0x20 * n) & 0x371f) != 0x203) {
			amiss("a PHY that is not the sensor's or has no clock", a);
		}
		return *cell(a);
	}
	if (a >= SMMU_AT && a < SMMU_AT + 0x100000) {
		return *cell(a);
	}
	if (a == ARB_AT + 0x900 + 4 * 7 && shown_rail >= 0) {
		return (const uint32_t[]){ 0x441, 0x442, 0x444 }[shown_rail] << 8;
	}
	if ((a >= ARB_AT && a < ARB_AT + 0x1100) || (a >= 0xc40a000 && a < 0xc40b000) || (a >= SHOWN_AT && a < SHOWN_AT + 0x80)) {
		return *cell(a);        /* (the arbiter: no channel of the supplies, unless a scenario says so) */
	}
	amiss("a register nobody knows, read", a);
	return 0;
}

uint32_t
hakios_test_rd(vm_offset_t address)
{
	now_ns += 100;
	frames_until_now();
	uint32_t v = model_rd(address);

	traced(address, v, false);
	return v;
}

void
hakios_test_wr(vm_offset_t a, uint32_t v)
{
	now_ns += 100;
	frames_until_now();
	traced(a, v, true);
	if (a == GCC_AT + 0xb008 || a == GCC_AT + 0xb040) {
		*cell(a) = v & 1 ? 1 : OFF;
	} else if (a == GCC_AT + 0xb02c || a == GCC_AT + 0xb030) {
		*cell(a) = v & 1 ? v & ~OFF : v | OFF;
	} else if (a >= CC_AT && a < CC_AT + 0x10000) {
		cc_wr(a, v);
		stream_changed();
	} else if (a >= 0xf100000 && a < 0xfa00000) {
		pin_wr(a, v);
	} else if (a >= RSC_AT && a < RSC_AT + 0x10000) {
		rsc_wr(a, v);
	} else if (a >= IFE_AT && a < IFE_AT + 0x2200) {
		ife_wr(a, v);
	} else if (a >= PHY_AT(0) && a < PHY_AT(6)) {
		(void)model_rd(a);
		*cell(a) = v;
		stream_changed();
	} else if (a == SHOWN_AT && shown_rail >= 0) {
		shown_asked(v);
	} else if (a >= SMMU_AT && a < SMMU_AT + 0x100000) {
		if ((a & 0xfff) == SMMU_CB_FSR && a >= SMMU_AT + PAGES * 4096ul) {
			*cell(a) &= ~v;
		} else {
			*cell(a) = v;
		}
	} else {
		amiss("a register nobody knows, written", a);
	}
}

/* ---- the phone as the loader leaves it --------------------------------------------------------------------------------------- */

static void
phone(const struct module *m)
{
	static const uint16_t mmcx[16] = { 0, 64, 128, 192, 256, 384 }, mx[16] = { 0, 16, 128, 192, 224, 256, 320, 384, 416 };
	static const struct resource arc[] = { { "mmcx.lvl", 0x30080, mmcx, sizeof(mmcx) }, { "mx.lvl", 0x30010, mx, sizeof(mx) } };
	static const struct resource vrm[] = { { "ldoc2", 0x42000, NULL, 0 }, { "ldoc3", 0x42100, NULL, 0 }, { "ldoc5", 0x42200, NULL, 0 } };

	if (mmap((void *)MEMORY, MEMORY_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != (void *)MEMORY) {
		fprintf(stderr, "no memory at %#lx\n", MEMORY);
		exit(2);
	}
	board = "alioth";
	lens = m;
	make_table(m);
	table_file = table;
	table_size = table_at;
	empty();
	DB->version = 1;
	slave(0, CMD_DB_ARC, arc, 2);
	slave(1, CMD_DB_VRM, vrm, 3);
	*cell(GCC_AT + 0xb008) = *cell(GCC_AT + 0xb040) = OFF;
	*cell(GCC_AT + 0xb02c) = *cell(GCC_AT + 0xb030) = OFF | 0x10;
	*cell(TITAN_AT) = 0x801;
	for (uint32_t o = 0; o < 0x10000; o += 4) {
		if (is_branch(o)) {
			*cell(CC_AT + o) = OFF;
		}
		if (is_root(o)) {
			*cell(CC_AT + o + 4) = 0x3117;
		}
	}
	*cell(RSC_AT) = 0x20000;
	*cell(RSC_AT + 4) = 0x4010100;
	*cell(RSC_AT + 0xc) = 0x800c8104;
	*cell(SLOT0) = 8;
	*cell(0xc440000) = 0x50000000;
	*cell(0xc440004) = 64;
	*cell(IFE_AT) = 0x10000001;
	*cell(IFE_AT + K_BUS_HW_VERSION) = 0x20000000;
	*cell(CSID_AT) = 0x20000001;
	*cell(SMMU_AT + SMMU_IDR0) = 16;
	*cell(SMMU_AT + SMMU_IDR1) = 6u << 28 | 64;
	*cell(SMMU_AT + SMMU_SMR(0)) = OFF | 0x1801;    /* (the sound's, and the radio's) */
	*cell(SMMU_AT + SMMU_S2CR(0)) = 3;
	*cell(SMMU_AT + SMMU_SMR(1)) = OFF | 0x1c01;
	*cell(SMMU_AT + SMMU_S2CR(1)) = 0;
	for (unsigned i = 0; i < 128; i++) {
		pin[i].cfg = i == 94 || i == 95 || i == 96 || i == 97 ? 0x801 : 1;
	}
	memcpy(pin_found, pin, sizeof(pin));
	for (unsigned i = 0; i < 5; i++) {
		wires[i].was_sda = wires[i].was_scl = true;
	}
	pm[0x100] = 0x10;
	pm[0x950] = 2;
	for (unsigned ldo = 1; ldo <= 7; ldo++) {
		unsigned base = 0x3f00 + 0x100 * ldo;

		pm[base + 0x40] = 0x11;
		pm[base + 0x41] = 9;
		pm[base + 0x45] = 0x24;
		pm[base + 0x46] = 1;
	}
	memcpy(pm_found, pm, sizeof(pm));
	chip_reg[m->id_at] = (uint8_t)(m->id >> 8);
	chip_reg[m->id_at + 1] = (uint8_t)m->id;
}

/* nothing of the phone left as it was not found, but what must stay: the shared corners, and the panel's supply */
static void
all_back(void)
{
	CHECK(*cell(GCC_AT + 0xb008) == OFF && *cell(GCC_AT + 0xb040) == OFF, "the camera's bus left on");
	CHECK(*cell(GCC_AT + 0xb02c) == (OFF | 0x10) && *cell(GCC_AT + 0xb030) == (OFF | 0x10), "its way to memory left on");
	CHECK(*cell(TITAN_AT) == 0x801, "the domain left at %#x", *cell(TITAN_AT));
	for (uint32_t o = 0; o < 0x10000; o += 4) {
		if (is_branch(o)) {
			CHECK(*cell(CC_AT + o) == OFF, "the branch %#x left at %#x", o, *cell(CC_AT + o));
		}
		if (is_root(o)) {
			CHECK(*cell(CC_AT + o + 4) == 0x3117, "the root %#x left at %#x", o, *cell(CC_AT + o + 4));
		}
	}
	CHECK(!memcmp(pin, pin_found, sizeof(pin)), "a pin left as it was not found");
	CHECK(!memcmp(pm, pm_found, sizeof(pm)), "a register of the PM8008 left as it was not found");
	CHECK(!votes[1][1] && !votes[2][1], "a supply of the camera's left on");
	CHECK(!withdrawn[0], "the panel's supply voted off");
	for (unsigned n = 2; n < 16; n++) {
		CHECK(!(*cell(SMMU_AT + SMMU_SMR(n)) >> 31), "stream %u left in the SMMU", n);
	}
	CHECK(!pictures, "the sensor left streaming");
}

/* a start with these arguments, up to where the driver's thread ends */
static void
boot(const char *args)
{
	boot_args = args;
	hakios_camera_init();
}

/* ---- the main camera, as it was before there were others ------------------------------------------------------------------------ */

static uint64_t
log_hash(void)
{
	uint64_t h = 14695981039346656037ull;

	for (const char *c = log_text; *c; c++) {
		h = (h ^ (uint8_t)*c) * 1099511628211ull;
	}
	return h;
}

/* (recorded with the driver of 10a9c093, the last that knew one sensor: the same registers in the same order with the same
 * values at the same moments, and the same log. Who changes the main camera on purpose records them again: LENS_RECORD=1) */
static void
same_as_before(const char *args, unsigned reads, unsigned writes, uint64_t hash, uint64_t said, bool live)
{
	phone(&modules[0]);
	if (live) {
		darwin_open = darwin_wanted = true;
		frames_wanted = 6;
	}
	boot(args);
	if (getenv("LENS_RECORD")) {
		fprintf(stderr, "\"%s\", %u, %u, %#llxull, %#llxull\n%s", args, trace.reads, trace.writes, (unsigned long long)trace.hash,
		    (unsigned long long)log_hash(), log_text);
		return;
	}
	CHECK(trace.reads == reads && trace.writes == writes, "%u reads and %u writes, not %u and %u", trace.reads, trace.writes, reads, writes);
	CHECK(trace.hash == hash, "the accesses are not those of before (%#llx)", (unsigned long long)trace.hash);
	CHECK(log_hash() == said, "the log is not that of before:\n%s", log_text);
	CHECK(!faults, "%u accesses the phone would not have taken", faults);
	all_back();
}

/* ---- the capture service: /dev/hakios-camera as components/camera/src/camera_device.c calls it ------------------------- */

/* Its sessions, one after another. The driver's thread and the service's are one here, so its calls come between two looks of the
 * driver's: its blocked read of a header is the asking (reader_comes()) and, once there is a frame, the reading (service_turn()). */
struct turn {
	unsigned sensor, frames;                        /* how many it is lent; ~0u: no more sessions */
	enum { WHOLE, KEEPS_ONE, CHOOSES_NONE, LEAVES_EARLY } how;      /* (dies with a frame lent; never chooses; dies while the sensor is set up) */
	struct ill ill;
};
static const struct turn *turn;
static unsigned turns, lent;                            /* its sessions over; frames lent in this one */
static int told[16];                                    /* what each ended with: 0 its own close, else the answer that ended it */
static bool holding, headed, calling;
static int waiting = -1;                                /* what a read says that waits while the driver has a fault and puts its session back */
#define TURN(module, many, ...) { .sensor = (module), .frames = (many), __VA_ARGS__ }
#define NO_MORE { .sensor = ~0u }

static int
ask(bool write, void *data, size_t size)
{
	struct uio uio = { data, size, write, 0 };

	calling = true;
	int error = write ? camdev_write(0, &uio, 0) : camdev_read(0, &uio, 0);
	calling = false;
	return error ? error : uio.resid ? -1 : 0;
}

static int
command(unsigned number, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	struct hakios_camera_command what = { .command = number, .a = a, .b = b, .c = c, .d = d };

	return ask(true, &what, sizeof(what));
}

static int
pick_up(void)
{
	fake_uid = KONA_CAMERA_UID;
	fake_parent = 1;
	fake_readonly = true;
	fake_executable = (vnode_t)&fake_pid;
	calling = true;
	int error = camdev_open(0, 0, 0, current_proc());
	calling = false;
	holding = !error;
	headed = false;
	lent = 0;
	writes_before = chip_writes;
	return error;
}

static void
hang_up(int why)
{
	if (holding) {
		calling = true;
		(void)camdev_close(0, 0, 0, NULL);
		calling = false;
	}
	holding = false;
	if (turns < sizeof(told) / sizeof(told[0])) {
		told[turns] = why;
	}
	turns++;
}

/* an open, a module by its number, and a close: what the driver says of it, with nothing started */
static int
choose(unsigned sensor)
{
	unsigned before = turns;
	int error = pick_up();

	if (!error) {
		error = command(HAKIOS_CAMERA_SENSOR, sensor, ~0u, 0, 0);
		CHECK(kona_loan.selected == !error && (error || kona_loan.sensor == sensor), "sensor %u answers %d", sensor, error);
	}
	hang_up(error);
	turns = before;
	return error;
}

/* the next of its sessions, up to the read that starts the sensor; false: there are no more */
static bool
next_session(void)
{
	if (holding) {          /* the last ended under its reader, which is told so, and closes */
		struct hakios_camera_frame head;
		int error = ask(false, &head, sizeof(head));

		CHECK(error > 0, "session %u: a header after its end", turns);
		hang_up(error);
	}
	for (; turn && turn->sensor != ~0u; turn++) {
		if (!kprog.quarantine) {
			all_back();     /* (the session before is over in every step, before the next one's sensor is chosen) */
		}
		CHECK(!kona_loan.serving && !darwin_open && !loans, "session %u while the last is served", turns);
		int error = pick_up();

		if (!error && turn->how != CHOOSES_NONE) {
			error = command(HAKIOS_CAMERA_SENSOR, turn->sensor, ~0u, 0, 0);
			CHECK(error || command(HAKIOS_CAMERA_SENSOR, turn->sensor, ~0u, 0, 0) == EBUSY, "session %u: chosen twice", turns);
		}
		if (error) {
			hang_up(error);
			continue;
		}
		lens = &modules[turn->sensor];
		memset(chip_reg, 0, sizeof(chip_reg));
		chip_reg[lens->id_at] = (uint8_t)(lens->id >> 8);
		chip_reg[lens->id_at + 1] = (uint8_t)lens->id;
		happenings = 0;
		ill = turn->ill;
		turn++;
		darwin_wanted = true;
		darwin_last_read = darwin_ms();
		return true;
	}
	return false;
}

static bool
reader_comes(void)
{
	if (calling) {          /* (one of its own calls waits, a tenth of a second at a time) */
		now_ns += 100000000;
		return true;
	}
	lck_mtx_unlock(&darwin_lock);
	bool comes = next_session();
	lck_mtx_lock(&darwin_lock);
	return comes;
}

/* it dies while the sensor is set up, and is launched again at once: it waits for the session in its way, and then is told the camera is
 * busy, never given a second one */
static void
service_dies(void)
{
	if (!holding || calling) {
		return;
	}
	if (broken && kona_loan.serving && waiting < 0 && !pthread_mutex_trylock(&darwin_lock.mutex)) {
		struct hakios_camera_frame head;

		pthread_mutex_unlock(&darwin_lock.mutex);
		waiting = ask(false, &head, sizeof(head));
	}
	if ((turn - 1)->how != LEAVES_EARLY || chip_writes < writes_before + 2 || pictures) {
		return;
	}
	uint64_t then = now_ns;

	hang_up(0);
	CHECK(pick_up() == EBUSY && now_ns - then <= 2100000000ull, "a second session, or a wait of %llu ms", (unsigned long long)(now_ns - then) / 1000000);
}

/* what it does with a frame: the header before the first, then each lent, looked at where it lies, and given back */
static void
service_turn(void)
{
	static uint8_t want[8192 * 10 / 8 + 16];
	struct hakios_camera_lease l = { 0 };
	bool ready = false;

	if (!holding || calling) {
		return;
	}
	const struct turn *t = turn - 1;

	for (unsigned i = 0; i < RING && darwin_streaming; i++) {
		ready |= place[i].state == PLACE_READY && place[i].sequence > darwin_given;
	}
	if (!ready) {
		return;
	}
	if (!headed) {
		struct hakios_camera_frame head;

		CHECK(!ask(false, &head, sizeof(head)) && hakios_camera_loan_shape(&head) && head.sensor == t->sensor &&
		    !strncmp(head.chip, lens->chip, sizeof(head.chip)), "session %u: %.12s %ux%u stride %u, %u lines of %u ns, gain %u to %u, "
		    "back %u front %u: not taken", turns, head.chip, head.width, head.height, head.stride, head.frame_lines_min, head.line_ns,
		    head.gain_unity, head.gain_max, head.darwin_back, head.darwin_front);
		headed = true;
		return;
	}
	int error = ask(false, &l, sizeof(l));

	CHECK(!error && hakios_camera_lease_valid(&l) && l.frame.sensor == t->sensor && loans == 1 &&
	    loan_bytes == round_page((uint64_t)l.frame.stride * l.frame.height), "session %u: no frame lent (%d)", turns, error);
	if (error) {
		hang_up(error);
		return;
	}
	for (unsigned y = 0; y < 2; y++) {      /* (its first line and its 66th, as the model's sensor draws them) */
		line(want, l.frame.width, 65 * y);
		CHECK(!memcmp((const uint8_t *)(uintptr_t)l.address + 65 * y * l.frame.stride, want, l.frame.width * 10 / 8), "session %u: line %u of %s",
		    turns, 65 * y, lens->chip);
	}
	CHECK(command(HAKIOS_CAMERA_GPU, (uint32_t)l.token, (uint32_t)(l.token >> 32), l.slot, 7) == (t->sensor ? EPERM : EINVAL), "lent to the GPU");
	if (++lent == 2) {
		CHECK(!command(HAKIOS_CAMERA_EXPOSURE, 400 + t->sensor, lens->data_bytes == 2 ? 64 : 512, 0, 0), "no exposure taken");
		if (ill.mute == AT_EXPOSURE) {
			ill.mute = 0;
		}
	}
	if (lent == 5) {
		CHECK((unsigned)(chip_reg[0x202] << 8 | chip_reg[0x203]) == 400 + t->sensor && l.frame.exposure_lines == 400 + t->sensor,
		    "%s: %u lines written, %u said", lens->chip, chip_reg[0x202] << 8 | chip_reg[0x203], l.frame.exposure_lines);
	}
	if (ill.held) {
		CHECK(command(HAKIOS_CAMERA_RELEASE, (uint32_t)l.token, (uint32_t)(l.token >> 32), l.slot, 0) == EIO, "its end confirmed");
	} else if (lent < t->frames || t->how != KEEPS_ONE) {
		CHECK(!command(HAKIOS_CAMERA_RELEASE, (uint32_t)l.token, (uint32_t)(l.token >> 32), l.slot, 0) && !loans, "not given back");
	}
	if (lent >= t->frames) {
		hang_up(0);
		CHECK(!loans, "a frame still lent after the close");
	}
}

static unsigned
said(const char *what)
{
	unsigned n = 0;

	for (const char *at = log_text; (at = strstr(at, what)) != NULL; at++) {
		n++;
	}
	return n;
}

#define LIVE            "alioth_cam=1 cam=5 alioth_cam_nom=1"
static unsigned in_order(unsigned from, const struct step *s, bool keeps_digital, const char *what);
static void untouched(const char *what);

static void
all_modules(void)
{
	static uint8_t file[3][sizeof(table)] __attribute__((aligned(8)));

	for (unsigned i = 1; i < 3; i++) {
		make_table(&modules[i]);
		memcpy(file[i], table, sizeof(table));
		other_size[i] = table_at;
	}
	phone(&modules[0]);
	other_file[1] = file[1];
	other_file[2] = file[2];
}

/* the phone with these files and words, and the service's sessions on it */
static void
served(const char *args, const struct turn *t)
{
	turn = t;
	boot(args);
	while (next_session()) { }      /* (where the driver's thread ended first) */
}

static void
in_turn(const char *args, const struct turn *t)
{
	unsigned n = 0, of[3] = { 0 };

	all_modules();
	for (; t[n].sensor != ~0u; n++) {
		of[t[n].sensor]++;
	}
	served(args, t);
	CHECK(turns == n, "%u sessions, not %u:\n%s", turns, n, log_text);
	for (unsigned i = 0; i < n && i < turns; i++) {
		CHECK(!told[i], "session %u, sensor %u, ended with %d", i, t[i].sensor, told[i]);
	}
	CHECK(said("restored=1 quarantine=0") == n && !said("restored=0") && !broken, "not every session put back:\n%s", log_text);
	CHECK(said("S5K3T2 mclk3 XO /1 running id=0x3142 verified=1") == of[1] && said("IMX355 mclk2 XO /1 running id=0x0355 verified=1") == of[2] &&
	    said("running id=0x0582 verified=1") == of[0], "not the sensors asked for:\n%s", log_text);
	CHECK(!faults, "%u accesses the phone would not have taken", faults);
	all_back();
}

static void switch_front(void) { in_turn(LIVE " cam_front=1", (const struct turn[]){ TURN(1, 6), TURN(0, 6), TURN(1, 6), NO_MORE }); }
static void switch_back(void) { in_turn(LIVE " cam_front=1", (const struct turn[]){ TURN(0, 6), TURN(1, 6), NO_MORE }); }
static void switch_wide(void) { in_turn(LIVE " cam_wide=1", (const struct turn[]){ TURN(2, 6), TURN(0, 6), TURN(2, 6), NO_MORE }); }
/* (0.5x, the front one from there, back to 0.5x, and the main one) */
static void
switch_all(void)
{
	in_turn(LIVE " cam_front=1 cam_wide=1", (const struct turn[]){ TURN(0, 6), TURN(2, 6), TURN(1, 6), TURN(2, 6), TURN(0, 6), NO_MORE });
}

/* a service that dies with a frame lent, and one that never chooses (the main camera is the one there without a word) */
static void
switch_untidy(void)
{
	in_turn(LIVE " cam_front=1 cam_wide=1", (const struct turn[]){ TURN(1, 3, .how = KEEPS_ONE), TURN(0, 2, .how = CHOOSES_NONE),
	    TURN(2, 1, .how = KEEPS_ONE), TURN(1, 2), TURN(0, 2, .how = KEEPS_ONE), TURN(2, 2), NO_MORE });
}

/* ... and one that dies while the sensor is still being set up, of each */
static void
switch_early(void)
{
	in_turn(LIVE " cam_front=1 cam_wide=1", (const struct turn[]){ TURN(0, 2), TURN(1, 9, .how = LEAVES_EARLY),
	    TURN(0, 9, .how = LEAVES_EARLY), TURN(2, 9, .how = LEAVES_EARLY), TURN(1, 2), TURN(2, 2), TURN(0, 2), NO_MORE });
}

#define ALL_THREE       LIVE " cam_front=1 cam_wide=1"

static void
told_all(const int *with, unsigned n)
{
	CHECK(turns == n, "%u sessions, not %u:\n%s", turns, n, log_text);
	for (unsigned i = 0; i < n && i < turns; i++) {
		CHECK(told[i] == with[i], "session %u ended with %d, not %d:\n%s", i, told[i], with[i], log_text);
	}
	CHECK(!faults, "%u accesses the phone would not have taken", faults);
}

/* One write of a module's that is not acknowledged -- of a table, or of an exposure while it streams -- ends that session. It may be opened
 * again, and the other modules never know. */
static void
module_lost_one(void)
{
	static const int with[] = { 0, EPIPE, 0, EPIPE, 0, 0, EPIPE, 0 };

	all_modules();
	served(ALL_THREE, (const struct turn[]){ TURN(0, 3), TURN(1, 9, .ill = { .mute = 4, .times = 1 }), TURN(0, 3),
	    TURN(1, 9, .ill = { .mute = AT_EXPOSURE, .times = 1 }), TURN(1, 3), TURN(2, 3), TURN(2, 9, .ill = { .mute = AT_EXPOSURE, .times = 1 }),
	    TURN(2, 3), NO_MORE });
	told_all(with, 8);
	CHECK(!broken && kona_there == 7 && said("restored=1 quarantine=0") == 8, "not put back, or more refused than this:\n%s", log_text);
	CHECK(said("close and reopen (1/3)") == 2 && said("close and reopen (2/3)") == 1, "not each module's own count:\n%s", log_text);
	all_back();
}

/* A module that stops answering for good while it streams cannot acknowledge its standby either. Its supplies are off: it is refused from
 * then on, by its number, and the other two are served. */
static void
module_gone(void)
{
	static const int with[] = { 0, EPIPE, 0, ENXIO, 0, EPIPE, 0, ENXIO, 0 };

	all_modules();
	served(ALL_THREE, (const struct turn[]){ TURN(1, 3), TURN(1, 9, .ill = { .mute = AT_EXPOSURE, .times = ~0u }), TURN(0, 3), TURN(1, 3), TURN(2, 3),
	    TURN(2, 9, .ill = { .mute = AT_EXPOSURE, .times = ~0u }), TURN(0, 3), TURN(2, 3), TURN(0, 3), NO_MORE });
	told_all(with, 9);
	CHECK(!broken && kona_there == 1 && said("S5K3T2 is refused for the rest of this run") == 1 && said("IMX355 is refused for the rest") == 1 &&
	    !said("close and reopen"), "not each refused, once:\n%s", log_text);
	all_back();
}

/* A module that does not answer at all (not fitted, a loose cable) is tried as often as its own count allows, and no other's is spent: the
 * main one's three are still there after it, and the ultra-wide's. */
static void
module_deaf(void)
{
#define DEAF(module) TURN(module, 1, .ill = { .deaf = true })
	static const int with[] = { EPIPE, 0, EPIPE, EPIPE, 0, EPIPE, ENXIO, EPIPE, 0, EPIPE, 0 };

	all_modules();
	served(ALL_THREE, (const struct turn[]){ DEAF(1), TURN(0, 3), DEAF(1), DEAF(1), TURN(0, 3), DEAF(1), DEAF(1), DEAF(2), TURN(2, 3), DEAF(0), TURN(0, 3),
	    NO_MORE });
	told_all(with, 11);
	CHECK(!broken && kona_there == 5 && said("S5K3T2 is refused for the rest of this run") == 1 && said("is refused for") == 1 &&
	    said("close and reopen (1/3)") == 3 && said("close and reopen (3/3)") == 1, "not its own count alone:\n%s", log_text);
	all_back();
}

/* A fault of a block all three share is not tried again with that module, and its reader is not told the camera is gone before the session is
 * down; the others are tried with it, and here they run. */
static void
module_fault(void)
{
	static const int with[] = { 0, EPIPE, 0, ENXIO, 0 };

	all_modules();
	served(ALL_THREE, (const struct turn[]){ TURN(0, 2), TURN(2, 2, .ill = { .unlocked = true }), TURN(0, 2), TURN(2, 2), TURN(1, 2), NO_MORE });
	told_all(with, 5);
	CHECK(logged("a PLL that does not lock") && !broken && kona_there == 3, "not the ultra-wide one alone:\n%s", log_text);
	CHECK(waiting == EAGAIN, "a read under it was told %d", waiting);
	all_back();
}

/* What ends every camera still does, whichever module it was: a step that is not confirmed down, and memory somebody may still read. */
static void
module_not_down(void)
{
	static const int with[] = { 0, 0, EIO, EIO };

	all_modules();
	served(ALL_THREE, (const struct turn[]){ TURN(0, 2), TURN(1, 2, .ill = { .stays_on = true }), TURN(0, 2), TURN(2, 2), NO_MORE });
	told_all(with, 4);
	CHECK(broken && kprog.quarantine && said("restored=0 quarantine=1") == 1 && !said("is refused for"), "forgiven:\n%s", log_text);
}

static void
module_still_lent(void)
{
	static const int with[] = { 0, 0, EIO };

	all_modules();
	served(ALL_THREE, (const struct turn[]){ TURN(0, 2), TURN(1, 1, .ill = { .held = true }), TURN(0, 2), NO_MORE });
	told_all(with, 3);
	CHECK(broken && logged("camera mapping release unconfirmed") && !said("is refused for"), "forgiven:\n%s", log_text);
	all_back();
}

/* The main camera alone is as it was: one write not acknowledged ends it, and so does the fourth start that brings no answer. */
static void
main_alone(void)
{
	static const int with[] = { 0, EIO, EIO };

	all_modules();
	served(LIVE, (const struct turn[]){ TURN(0, 2, .how = CHOOSES_NONE), TURN(0, 9, .how = CHOOSES_NONE, .ill = { .mute = AT_EXPOSURE, .times = 1 }),
	    TURN(0, 2, .how = CHOOSES_NONE), NO_MORE });
	told_all(with, 3);
	CHECK(broken && logged("a sensor write nobody acknowledged: nothing more is written in this run"), "not as before:\n%s", log_text);
	all_back();
}

static void
main_deaf(void)
{
	static const int with[] = { EPIPE, EPIPE, EPIPE, EIO, EIO };
	const struct turn none = TURN(0, 1, .how = CHOOSES_NONE, .ill = { .deaf = true });

	all_modules();
	served(LIVE, (const struct turn[]){ none, none, none, none, none, NO_MORE });
	told_all(with, 5);
	CHECK(broken && logged("clean restart limit reached (3)") && logged("alioth session refused"), "not as before:\n%s", log_text);
	all_back();
}

/* without the front module's file there is no second sensor, and the main one is served as ever */
static void
no_front_file(void)
{
	all_modules();
	other_size[1]--;
	served(LIVE " cam_front=1", (const struct turn[]){ TURN(0, 6), TURN(1, 6), TURN(0, 2), NO_MORE });
	CHECK(logged("S5K3T2 table missing or rejected: no front camera in this run") && sensor_count == 1, "taken:\n%s", log_text);
	CHECK(turns == 3 && !told[0] && told[1] == ENXIO && !told[2] && said("restored=1 quarantine=0") == 2 && !faults, "the main one not served:\n%s",
	    log_text);
	CHECK(!kona_take(1) && kona_part == &alioth_cam_parts[0] && hw_index == 0, "a sensor without its file taken");
	all_back();
}

/* A file of the front module that is whole, and whose picture is not the one the capture service takes: at 30.000 frames a second instead
 * of 30.130 each line is 16149 ns, not 16080, and with the 60 a second in both modes there is no such picture. The service asks before it
 * shows the camera, and is told there is none; and the ultra-wide one after it is looked at all the same. */
static void
other_timing_file(void)
{
	all_modules();
	for (unsigned i = 0; i < 4; i++) {
		((uint8_t *)(uintptr_t)other_file[1])[40 + 48 + 40 + i] = (uint8_t)((getenv("LENS_FAST") ? 60000u : 30000u) >> 8 * i);
	}
	CHECK(alioth_cam_table_valid(&alioth_cam_parts[1], other_file[1], other_size[1]), "the file itself is refused");
	served(LIVE " cam_front=1 cam_wide=1", (const struct turn[]){ TURN(1, 1), TURN(2, 3), TURN(0, 3), NO_MORE });
	CHECK(turns == 3 && told[0] == ENXIO && !told[1] && !told[2] && kona_there == 5 && !faults, "taken, or the others not:\n%s", log_text);
	CHECK(logged("S5K3T2 table missing or rejected: no front camera in this run") && !said("S5K3T2 mclk3"), "not said:\n%s", log_text);
	CHECK(getenv("LENS_FAST") || logged("camera: S5K3T2: 2592x1940, 2064 lines of 16149 ns are not what"), "not why:\n%s", log_text);
	all_back();
}

static void
no_mode_file(void)
{
	setenv("LENS_FAST", "1", 1);
	other_timing_file();
}

/* ... and so for the ultra-wide one's, with the front one there: the two do not stand or fall together */
static void
no_wide_file(void)
{
	all_modules();
	other_size[2]--;
	served(LIVE " cam_front=1 cam_wide=1", (const struct turn[]){ TURN(1, 6), TURN(2, 6), TURN(0, 6), NO_MORE });
	CHECK(logged("IMX355 table missing or rejected: no ultra-wide camera in this run") && kona_there == 3, "taken:\n%s", log_text);
	CHECK(turns == 3 && !told[0] && told[1] == ENXIO && !told[2] && said("restored=1 quarantine=0") == 2 && !faults,
	    "the other two not served:\n%s", log_text);
	CHECK(choose(2) == ENXIO && !kona_take(2) && kona_part == &alioth_cam_parts[0], "a sensor without its file taken");
	all_back();
}

/* cam_wide=1 alone is not cam_front=1, and the other way round: a module nobody asked for at the start is never switched to */
static void
not_asked_for(void)
{
	all_modules();
	served(LIVE " cam_wide=1", (const struct turn[]){ TURN(2, 6), NO_MORE });
	CHECK(turns == 1 && !told[0] && kona_there == 5 && !logged("S5K3T2"), "the front one touched:\n%s", log_text);
	CHECK(choose(1) == ENXIO && choose(3) == ENXIO && choose(~0u) == ENXIO && !kona_take(1), "a sensor that is none");
	CHECK(!choose(0) && !choose(2), "the two there refused");
	all_back();
}

/* without either word there is no choosing at all, whoever asks */
static void
no_choice(void)
{
	all_modules();
	boot(LIVE);
	CHECK(kona_there == 1 && choose(0) == EPERM && choose(1) == EPERM && choose(2) == EPERM, "a choice");
	CHECK(!logged("S5K3T2") && !logged("IMX355"), "another module named:\n%s", log_text);
	untouched("no choice");
}

/* the kernel leaves in the middle of the ultra-wide's live frames: the same way down as the main one's */
static void
wide_gone(void)
{
	all_modules();
	leave_at = 9;
	served(LIVE " cam_wide=1", (const struct turn[]){ TURN(0, 2), TURN(2, 99), NO_MORE });
	CHECK(turns == 2 && !told[0] && told[1] == EIO && lent && frames_made == 9 && !faults, "%u sessions, %u frames, %u faults", turns,
	    frames_made, faults);
	CHECK(in_order(in_order(0, lens->up, false, "up"), lens->down, false, "down") == happenings, "%s: other steps than its file's", lens->chip);
	all_back();
}

/* nothing is switched under a session: its sensor stays until it is down */
static void
no_switch_running(void)
{
	all_modules();
	served(LIVE " cam_front=1 cam_wide=1", (const struct turn[]){ TURN(0, 6), NO_MORE });
	CHECK(kona_there == 7 && turns == 1, "no second and third sensor:\n%s", log_text);
	kprog.last = K_START;
	CHECK(!kona_take(1) && !kona_take(2) && kona_part == &alioth_cam_parts[0], "switched under a started session");
	kprog.last = 0;
	ring = MEMORY;
	CHECK(!kona_take(1) && !kona_take(2) && kona_part == &alioth_cam_parts[0], "switched over the ring");
	ring = 0;
	CHECK(!kona_take(3) && !kona_take(~0u), "a sensor that is none");
	CHECK(kona_take(2) && kona_part == &alioth_cam_parts[2] && hw_index == 2 && darwin_mode->width == 3280 && kona_phy == 2, "not switched at rest");
	CHECK(kona_take(1) && kona_part == &alioth_cam_parts[1] && hw_index == 1 && darwin_mode->width == 2592 && kona_phy == 4, "not switched at rest");
	CHECK(kona_take(0) && kona_part == &alioth_cam_parts[0] && hw_index == 0 && darwin_mode->width == 4000 && kona_phy == 1, "not switched back");
}

static void main_power(void) { same_as_before("alioth_cam=1 cam=1", 19712, 23000, 0xebfdedf4df1dcd78ull, 0xcbef3f9e2eabf262ull, false); }
static void main_tables(void) { same_as_before("alioth_cam=1 cam=2", 22802, 26570, 0xde406cc634026b56ull, 0x16c0a0477206fc67ull, false); }
static void main_inside(void) { same_as_before("alioth_cam=1 cam=3 alioth_cam_nom=1", 914, 256, 0x44580d44a8d9e78full, 0xe647c006cba9a5c8ull, false); }
static void main_frames(void) { same_as_before("alioth_cam=1 cam=4 alioth_cam_nom=1", 25341, 28764, 0x4f124b90272e7e50ull, 0x8fe8f4448d352893ull, false); }
static void main_live(void) { same_as_before("alioth_cam=1 cam=5 alioth_cam_nom=1", 26147, 28788, 0xf1d98a1fb20c3134ull, 0x9fec5fab6e31cfecull, true); }
static void main_leaving(void) { leave_at = 3; same_as_before("alioth_cam=1 cam=5 alioth_cam_nom=1", 25533, 28768, 0xf39e99467803be8ull, 0x48da6b4f8cba4ce3ull, true); }

/* ---- the other three, powered and let go ---------------------------------------------------------------------------- */

/* what happened from `from' on is the module's own sequence: its steps, no others, and each no sooner than the last one's wait */
static unsigned
in_order(unsigned from, const struct step *s, bool keeps_digital, const char *what)
{
	uint64_t due = 0;
	unsigned at = from;

	for (; s->kind != 0xff; s++) {
		if (keeps_digital && s->kind == 2) {
			continue;               /* (the panel's supply: asked for, and then left) */
		}
		if (at >= happenings || happened[at].kind != s->kind || happened[at].on != s->on) {
			CHECK(false, "%s %s: step %u is kind %u %s, not kind %u %s", lens->chip, what, at - from, at < happenings ? happened[at].kind : 99,
			    at < happenings && happened[at].on ? "on" : "off", s->kind, s->on ? "on" : "off");
			return at;
		}
		CHECK(happened[at].at >= due, "%s %s: step %u comes %llu us early", lens->chip, what, at - from,
		    (unsigned long long)(due - happened[at].at) / 1000);
		due = happened[at].at + s->ms * 1000000ull;
		at++;
	}
	return at;
}

static bool
power_on(struct alioth_cam_power *p, unsigned n)
{
	phone(&modules[n]);
	kona = true;
	level = 1;
	kr.limit = 4;
	CHECK(kona_prepare(), "no mappings");
	p->part = &alioth_cam_parts[n];
	return alioth_cam_power_on(p, hakios_board(), true);
}

static void
up_and_down(unsigned n)
{
	struct alioth_cam_power p = { 0 };
	const struct module *m = &modules[n];
	char line[96];

	CHECK(power_on(&p, n), "%s does not come up:\n%s", m->chip, log_text);
	CHECK(p.verified && p.id == m->id && p.stage == 4, "%s: id %#x", m->chip, p.id);
	snprintf(line, sizeof(line), "camera: %s mclk%u XO /1 running id=0x%04x verified=1", m->chip, m->clock, m->id);
	CHECK(logged(line), "no \"%s\" in\n%s", line, log_text);
	unsigned up = in_order(0, m->up, false, "up");

	CHECK(up == happenings, "%s: %u more steps than its file has", m->chip, happenings - up);
	CHECK(sensor_lives() && !sent_early && !wrong_chip_asked && !chip_writes, "%s: not as its file has it", m->chip);
	for (unsigned i = 0; i < 4 && m->supply[i].mv; i++) {
		CHECK(supply_mv(i) == m->supply[i].mv, "%s: supply %u at %u mV, not %u", m->chip, m->supply[i].kind, supply_mv(i), m->supply[i].mv);
	}
	/* one at a time: a second start, of any module, is refused while this one is up */
	unsigned writes = trace.writes;

	CHECK(!alioth_cam_power_on(&p, hakios_board(), true) && trace.writes == writes, "%s: started twice", m->chip);
	CHECK(alioth_cam_power_off(&p) && p.restored && !p.active, "%s: not put back:\n%s", m->chip, log_text);
	CHECK(in_order(up, m->down, n == 3, "down") == happenings, "%s: more steps down than its file has", m->chip);
	all_back();
	CHECK(votes[0][1] == (n == 3) && vote_count[0] == (n == 3) && (n != 3 || logged("S5K5E9 ldoc2 stays on, the panel has it too")),
	    "the panel's supply: %u requests, %s", vote_count[0], votes[0][1] ? "on" : "off");
	CHECK(vote_count[1] == 2u * (n == 2), "L3: %u requests", vote_count[1]);
	CHECK(vote_count[2] == 2, "L5: %u requests", vote_count[2]);
	CHECK(!faults, "%s: %u accesses the phone would not have taken", m->chip, faults);
}

static void front_power(void) { up_and_down(1); }
static void ultra_power(void) { up_and_down(2); }
static void macro_power(void) { up_and_down(3); }

/* a start that stops on the way says why, and leaves nothing behind */
static void
stopped(const char *why)
{
	char line[128];

	snprintf(line, sizeof(line), "camera: %s stopped: %s", lens->chip, why);
	CHECK(logged(line), "no \"%s\" in\n%s", line, log_text);
	all_back();
	CHECK(!vote_count[0] || lens == &modules[3], "the panel's supply asked for by %s", lens->chip);
}

/* the sensor that answers is the front one's place with another sensor in it: the same address, another number */
static void
other_sensor(void)
{
	struct alioth_cam_power p = { .part = &alioth_cam_parts[1] };

	phone(&modules[1]);
	chip_reg[0] = 0x05;
	chip_reg[1] = 0x82;
	kona = true;
	level = 1;
	kr.limit = 4;
	CHECK(kona_prepare() && !alioth_cam_power_on(&p, hakios_board(), true) && p.id == 0x0582 && !p.verified, "taken: id %#x", p.id);
	stopped("another sensor than the one fitted");
	CHECK(!faults && p.restored, "%u faults", faults);
}

/* RPMh never answers for the ultra-wide sensor's digital supply: it may be on all the same, so it is asked off as well */
static void
silent_digital(void)
{
	struct alioth_cam_power p = { 0 };

	silent_rail = 1;
	CHECK(!power_on(&p, 2) && !p.verified, "taken");
	stopped("RPMh did not take a rail");
	CHECK(vote_count[1] == 2 && withdrawn[1] == 1 && !vote_count[2] && !faults, "L3: %u requests, %u of them off", vote_count[1], withdrawn[1]);
}

/* ... and for the panel's: asked for once, and not withdrawn whatever became of it */
static void
silent_panel(void)
{
	struct alioth_cam_power p = { 0 };

	silent_rail = 0;
	CHECK(!power_on(&p, 3) && !p.verified, "taken");
	stopped("RPMh did not take a rail");
	CHECK(vote_count[0] == 1 && !withdrawn[0] && !faults, "L2: %u requests, %u of them off", vote_count[0], withdrawn[0]);
}

/* A phone whose arbiter shows the rails. VDIG on already at the sensor's voltage is somebody's: not asked for, not let go.
 * Off, it is asked for and seen to be on and off again; at another voltage, and for L5 on at all, the sensor stays off. */
static void
rails_shown(void)
{
	static const struct { unsigned module; int rail; uint32_t others; bool up, asked; } cases[] = {
		{ 2, 1, 1200, true, false }, { 2, 1, 0, true, true }, { 2, 1, 1304, false, false },
		{ 3, 0, 1200, true, false }, { 3, 0, 0, true, true }, { 3, 0, 1304, false, false },
		{ 1, 2, 1800, false, false }, { 1, 2, 0, true, true },
	};

	for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		struct alioth_cam_power p = { 0 };
		const unsigned r = (unsigned)cases[i].rail;

		memset(votes, 0, sizeof(votes));
		memset(vote_count, 0, sizeof(vote_count));
		memset(withdrawn, 0, sizeof(withdrawn));
		happenings = 0;
		shown_rail = cases[i].rail;
		others_mv = cases[i].others;
		CHECK(power_on(&p, cases[i].module) == cases[i].up, "case %u: %s", i, p.why ? p.why : "up");
		CHECK((vote_count[r] != 0) == cases[i].asked, "case %u: %u requests", i, vote_count[r]);
		CHECK(p.dig_found == (cases[i].up && cases[i].others == 1200), "case %u: found %u", i, p.dig_found);
		if (cases[i].up) {
			CHECK(in_order(0, lens->up, cases[i].others != 0, "up") == happenings && alioth_cam_power_off(&p), "case %u: other steps", i);
		}
		CHECK(p.restored && rail_mv(r) == (r == 0 && cases[i].asked ? 1200 : cases[i].others), "case %u: left at %u mV", i, rail_mv(r));
		all_back();
	}
	CHECK(logged("ldoc3=1200mV-on-already") && logged("ldoc2=1200mV-on-already") && logged("ldoc3=1200mV-register-ready") &&
	    logged("IMX355 stopped: VDIG's rail is on, and not as the sensor has it") && logged("S5K3T2 stopped: ldoc5 unknown, or on already"),
	    "not said:\n%s", log_text);
	CHECK(!faults, "%u faults", faults);
}

/* a clock, a pin or an LDO that is somebody's already is not taken over, and nothing of the sensor's is switched */
static void
in_use(void)
{
	struct alioth_cam_power p = { .part = &alioth_cam_parts[1] };

	phone(&modules[1]);
	kona = true;
	level = 1;
	kr.limit = 4;
	CHECK(kona_prepare(), "no mappings");
	for (unsigned i = 0; i < 4; i++) {
		uint32_t *clock = cell(CC_AT + 0x506c);
		static const char *const why[] = { "its clock is somebody's", "its reset or clock pin is somebody's",
			"its reset or clock pin is somebody's", "an LDO of the PM8008 is on already, or does not answer" };

		if (i == 0) *clock = 1;
		if (i == 1) pin[97].cfg = 0x805;
		if (i == 2) { pin[109].cfg = 1u << 9; pin[109].io = 2; }
		if (i == 3) pm[0x4046] |= 0x80;
		memcpy(pin_found, pin, sizeof(pin));
		memcpy(pm_found, pm, sizeof(pm));
		happenings = 0;
		CHECK(!alioth_cam_power_on(&p, hakios_board(), true) && p.why && !strcmp(p.why, why[i]), "case %u: %s", i, p.why ? p.why : "nothing");
		CHECK(!happenings && !vote_count[2] && p.restored, "case %u: %u steps taken", i, happenings);
		CHECK(!memcmp(pin, pin_found, sizeof(pin)) && !memcmp(pm, pm_found, sizeof(pm)), "case %u: not as it was found", i);
		*clock = OFF;
		pin[97].cfg = 0x801;
		pin[109].cfg = 1;
		pin[109].io = 0;
		pm[0x4046] = 1;
	}
	CHECK(alioth_cam_power_on(&p, hakios_board(), true) && alioth_cam_power_off(&p) && !faults, "not free again");
}

/* ---- a trial of each, from the boot arguments on ------------------------------------------------------------------------ */

static void
start(unsigned n, const char *stage)
{
	static char args[128];

	phone(&modules[n]);
	snprintf(args, sizeof(args), "debug=0x14e %s cam_lens=%u alioth_cam=1 -v", stage, n);
	boot(args);
	CHECK(!strcmp(table_name, modules[n].tab), "%s: the file asked for is %s", lens->chip, table_name);
}

/* the last line of a session, and the phone as it was */
static void
ended(unsigned cam, unsigned stage, unsigned frames, bool ok)
{
	char line[160];

	snprintf(line, sizeof(line), "camera: alioth: cam=%u stage=%u power=4 frames=%u lent=0 ok=%u restored=1 quarantine=0 nom=%u", cam, stage, frames,
	    ok, cam == 4);
	CHECK(logged(line), "%s: no \"%s\" in\n%s", lens->chip, line, log_text);
	CHECK(!faults, "%s: %u accesses the phone would not have taken", lens->chip, faults);
	all_back();
}

static void
identified(unsigned n)
{
	start(n, "cam=1");
	ended(1, 1, 0, true);
	CHECK(in_order(in_order(0, lens->up, false, "up"), lens->down, n == 3, "down") == happenings, "%s: other steps than its file's", lens->chip);
	CHECK(!chip_writes && !corner_requests && !memory_used, "%s: %u writes to the sensor, %u requests, memory", lens->chip, chip_writes, corner_requests);
}
static void front_identified(void) { identified(1); }
static void ultra_identified(void) { identified(2); }
static void macro_identified(void) { identified(3); }

static void
set_up(unsigned n)
{
	start(n, "cam=2");
	ended(2, 3, 0, true);
	/* the initialisation and the picture's own table, to the last register; never a start */
	CHECK(chip_reg[0x3105] == (lens->data_bytes == 2 ? 0x42 : 0) && chip_reg[0x3104] == (lens->data_bytes == 2 ? 0 : 0x42), "%s: its initialisation", lens->chip);
	CHECK((chip_reg[0x034c] << 8 | chip_reg[0x034d]) == (int)lens->width && (chip_reg[0x0340] << 8 | chip_reg[0x0341]) == (int)lens->frame,
	    "%s: its picture is %u wide", lens->chip, chip_reg[0x034c] << 8 | chip_reg[0x034d]);
	CHECK(!chip_reg[0x100] && !frames_made, "%s: started", lens->chip);
}
static void front_set_up(void) { set_up(1); }
static void ultra_set_up(void) { set_up(2); }
static void macro_set_up(void) { set_up(3); }

/* (the rows' colour order: red first, green first of red's line, green first of blue's, blue first) */
static void
bars(unsigned n)
{
	char line[200];

	start(n, "cam=4 alioth_cam_nom=1 cam_bars=1");
	ended(4, 9, 8, true);
	snprintf(line, sizeof(line), "camera: %s trial: frames=8/8 %ux%u rate=", lens->chip, lens->width, lens->height);
	CHECK(logged(line) && logged(" ecc=0 crc=0 short=0 again=0 gaps=0"), "no \"%s\" in\n%s", line, log_text);
	snprintf(line, sizeof(line), "camera: %s bars=1 order=%u want=%u mirrored=0 runs=8 strange=", lens->chip, lens->order, lens->order);
	CHECK(logged(line) && logged("by eighths: 1023/1023/1023 "), "no \"%s\" in\n%s", line, log_text);
	snprintf(line, sizeof(line), "camera: %s trial: id=0x%04x whole=1 bars=1 ok=1", lens->chip, lens->id);
	CHECK(logged(line) && logged("copied 0"), "no \"%s\" in\n%s", line, log_text);
	unsigned up = in_order(0, lens->up, false, "up");
	CHECK(in_order(up, lens->down, n == 3, "down") == happenings, "%s: other steps than its file's", lens->chip);
	/* the exposure in the sensor's own way, all but 40 lines of the frame, eight times the gain: a Sony's register is a code */
	CHECK((chip_reg[0x0202] << 8 | chip_reg[0x0203]) == (int)lens->frame - 40 &&
	    (chip_reg[0x0204] << 8 | chip_reg[0x0205]) == (n == 1 || n == 3 ? 256 : 896), "%s: %u lines, gain %#x", lens->chip,
	    chip_reg[0x0202] << 8 | chip_reg[0x0203], chip_reg[0x0204] << 8 | chip_reg[0x0205]);
	CHECK(chip_reg[0x100] == 0 && chip_reg[0x101] == 0, "%s: its stop is not its own", lens->chip);
	CHECK(corner_requests == 1 && frees == 2, "%u requests, %u frees", corner_requests, frees);
	/* the picture looked at is the eighth, and the write master had been given another place by then */
	uint32_t place_bytes = (uint32_t)round_page(RAW10_STRIDE(lens->width) * lens->height) + PLACE_SPARE;
	snprintf(line, sizeof(line), "camera: %s picture in place %u, ", lens->chip, (written_address - 0x40000000u) / place_bytes);
	CHECK(logged(line) && written_address == 0x40000000u + 7 % 3 * place_bytes && *cell(IFE_AT + K_WM0_IMAGE_ADDR) == 0x40000000u + 8 % 3 * place_bytes,
	    "%s: written at %#x, the next at %#x:\n%s", lens->chip, written_address, *cell(IFE_AT + K_WM0_IMAGE_ADDR), log_text);
	CHECK(up < happenings && happened[up].at - stopped_at >= (n == 3 ? 30000000u : 0), "%s: switched off %llu us after its stop", lens->chip,
	    (unsigned long long)(happened[up].at - stopped_at) / 1000);
}
static void main_bars(void) { bars(0); }
static void front_bars(void) { bars(1); CHECK(logged("whenever it is read") && logged("(mode 1: 2592x1940"), "the other picture:\n%s", log_text); }
static void ultra_bars(void) { bars(2); }
static void macro_bars(void) { bars(3); }

/* its picture, which is no bars and is not asked to be */
static void
picture(unsigned n)
{
	char line[200];

	start(n, "cam=4 alioth_cam_nom=1");
	ended(4, 9, 8, true);
	snprintf(line, sizeof(line), "camera: %s trial: id=0x%04x whole=1 bars=not-asked ok=1", lens->chip, lens->id);
	CHECK(logged(line) && !logged(" bars=0") && !logged(" bars=1"), "no \"%s\" in\n%s", line, log_text);
	CHECK(!chip_reg[0x600] && !chip_reg[0x601], "%s: its pattern", lens->chip);
}
static void front_picture(void) { picture(1); }
static void ultra_picture(void) { picture(2); }
static void macro_picture(void) { picture(3); }

/* a sensor that turns its bars round, or has them in another order, is no fault of the receiver's: said, and taken */
static void
bars_turned(void)
{
	bars_order = 1;
	start(1, "cam=4 alioth_cam_nom=1 cam_bars=1");
	ended(4, 9, 8, true);
	CHECK(logged("S5K3T2 bars=1 order=1 want=2 "), "not said:\n%s", log_text);
}

/* what comes is not what was sent: found out, and everything put back all the same */
static void
not_bars(unsigned n, unsigned what)
{
	char line[200];

	damage = what;
	start(n, "cam=4 alioth_cam_nom=1 cam_bars=1");
	ended(4, 9, 8, false);
	snprintf(line, sizeof(line), "camera: %s trial: id=0x%04x whole=1 bars=0 ok=0", lens->chip, lens->id);
	CHECK(logged(line), "no \"%s\" in\n%s", line, log_text);
}
static void bars_leaning(void) { not_bars(2, 1); }
static void bars_seven(void) { not_bars(3, 2); }
static void bars_black(void) { not_bars(1, 4); }

static void
frames_short(void)
{
	damage = 3;
	start(3, "cam=4 alioth_cam_nom=1 cam_bars=1");
	ended(4, 9, 0, false);
	CHECK(logged("a short frame after 0: bytes=6295320/0 need=6298560") && logged("frame refused") &&
	    logged("S5K5E9 trial: no whole frames after 0:"), "taken:\n%s", log_text);
	CHECK(frames_made == 9, "%u frames", frames_made);
}

/* the first one short, the rest whole: looked at, said, and no success */
static void
frame_short_first(void)
{
	damage = 6;
	start(3, "cam=4 alioth_cam_nom=1 cam_bars=1");
	ended(4, 9, 8, false);
	CHECK(logged("frames=8/8") && logged(" short=1 ") && logged("S5K5E9 trial: id=0x559b whole=0 bars=1 ok=0"), "not said:\n%s", log_text);
}

/* a frame whose end is said twice before the next begins is one frame: another has to come for the eighth */
static void
frame_twice(void)
{
	damage = 7;
	start(2, "cam=4 alioth_cam_nom=1 cam_bars=1");
	ended(4, 9, 8, true);
	CHECK(!damage && logged(" short=0 again=1 gaps=0") && frames_made == 8, "%u frames made:\n%s", frames_made, log_text);
}

static void
frames_missing(void)
{
	damage = 5;
	start(2, "cam=4 alioth_cam_nom=1 cam_bars=1");
	ended(4, 9, 0, false);
	CHECK(logged("frame timeout") && logged("IMX355 trial: no whole frames after 0:") && logged("CSIPHY 2 with no whole frames"), "no reason:\n%s",
	    log_text);
}

static void
wires_noisy(void)
{
	line_errors = 3;
	start(2, "cam=4 alioth_cam_nom=1 cam_bars=1");
	ended(4, 9, 8, false);
	CHECK(logged("ecc=0 crc=3") && logged("whole=1 bars=1 ok=0"), "taken:\n%s", log_text);
}

/* the kernel leaves in the middle of it: the same way down, whichever sensor is up */
static void
leaves(unsigned n)
{
	leave_at = 3;
	start(n, "cam=4 alioth_cam_nom=1 cam_bars=1");
	CHECK(!faults && frames_made == 3, "%u faults, %u frames", faults, frames_made);
	CHECK(in_order(in_order(0, lens->up, false, "up"), lens->down, n == 3, "down") == happenings, "%s: other steps than its file's", lens->chip);
	all_back();
}
static void front_leaving(void) { leaves(1); }
static void ultra_leaving(void) { leaves(2); }
static void macro_leaving(void) { leaves(3); }

/* ---- what is not done ------------------------------------------------------------------------------------------------------- */

static void
untouched(const char *what)
{
	CHECK(!trace.reads && !trace.writes && !happenings && !memory_used, "%s: %u reads, %u writes", what, trace.reads, trace.writes);
	all_back();
}

/* an argument that says something else, or one of the other sensors' where there is no way for it: nothing is read or written */
static void
arguments(void)
{
	static const char *const no[] = {
		"alioth_cam=1 cam=5 alioth_cam_nom=1 cam_lens=1", "alioth_cam=1 cam=3 alioth_cam_nom=1 cam_lens=2", "alioth_cam=1 cam=1 cam_lens=4",
		"alioth_cam=1 cam=1 cam_lens=", "alioth_cam=1 cam=1 cam_lens", "alioth_cam=1 cam=1 cam_lens=01", "alioth_cam=1 cam=1 cam_lens=1 cam_lens=1",
		"alioth_cam=1 cam=1 cam_lens=1 cam_lens=2", "alioth_cam=1 cam=1 cam_lens=ultra", "alioth_cam=1 cam=1 cam_lens=-1",
		"alioth_cam=1 cam=1 cam_lens=1 cam_bars=1", "alioth_cam=1 cam=2 cam_bars=1", "alioth_cam=1 cam=4 cam_lens=1",
		"alioth_cam=1 cam=5 alioth_cam_nom=1 cam_bars=1", "alioth_cam=1 cam=4 alioth_cam_nom=1 cam_bars=2",
		"alioth_cam=1 cam=4 alioth_cam_nom=1 cam_step=3 cam_bars=1", "alioth_cam=1 cam=5 cam_fake=1 cam_lens=1", "cam=1 cam_lens=1",
		"cam_lens=1", "cam=0 cam_lens=1", "alioth_cam=1 cam=1 cam_lense=1",
	};

	phone(&modules[1]);
	for (unsigned i = 0; i < sizeof(no) / sizeof(no[0]); i++) {
		boot(no[i]);
		CHECK(!kona && !level, "\"%s\" taken", no[i]);
	}
	untouched("arguments");
	CHECK(!table_name[0], "the file %s asked for", table_name);
}

/* the board's row is not the fitted one's; the module's file is another's, or has one step of its power changed */
static void
another_board(void)
{
	phone(&modules[2]);
	static struct hakios_board copy;

	copy = *hakios_board();
	copy.alioth_camera.cell[2].reset++;
	found = &copy;
	boot("alioth_cam=1 cam=1 cam_lens=2");
	CHECK(logged("arguments or board refused, no start") && !kona, "taken");
	untouched("another board");
}

static void
another_file(void)
{
	phone(&modules[1]);
	make_table(&modules[0]);        /* (the same address, and the main module's file under the front one's name) */
	table_size = table_at;
	boot("alioth_cam=1 cam=1 cam_lens=1");
	CHECK(logged("S5K3T2 table rejected") && logged("the module's table or mode refused"), "taken:\n%s", log_text);
	untouched("another module's file");
}

static void
another_step(void)
{
	phone(&modules[3]);
	for (size_t at = 40; at < table_at; at += 4) {
		if (!memcmp(table + at, "pwrup", 6)) {
			table[at + 12 + 12 * 5 + 8]--;          /* the wait after its reset, a microsecond less */
		}
	}
	boot("alioth_cam=1 cam=2 cam_lens=3");
	CHECK(logged("S5K5E9 table rejected"), "taken:\n%s", log_text);
	untouched("another step");
}

static void
no_such_picture(void)
{
	phone(&modules[2]);
	table[40 + 40] = 0x60;          /* (a rate of 60000: 0xea60) */
	table[40 + 41] = 0xea;
	table[40 + 42] = 0;
	boot("alioth_cam=1 cam=4 alioth_cam_nom=1 cam_lens=2");
	CHECK(logged("the module's table or mode refused"), "taken:\n%s", log_text);
	untouched("no picture at 30 frames a second");
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "main_power", main_power }, { "main_tables", main_tables }, { "main_inside", main_inside }, { "main_frames", main_frames },
		{ "main_live", main_live }, { "main_leaving", main_leaving }, { "front_power", front_power }, { "ultra_power", ultra_power },
		{ "macro_power", macro_power }, { "other_sensor", other_sensor }, { "silent_digital", silent_digital },
		{ "silent_panel", silent_panel }, { "rails_shown", rails_shown }, { "in_use", in_use }, { "front_identified", front_identified },
		{ "ultra_identified", ultra_identified }, { "macro_identified", macro_identified }, { "front_set_up", front_set_up },
		{ "ultra_set_up", ultra_set_up }, { "macro_set_up", macro_set_up }, { "main_bars", main_bars }, { "front_bars", front_bars },
		{ "ultra_bars", ultra_bars }, { "macro_bars", macro_bars }, { "front_picture", front_picture }, { "ultra_picture", ultra_picture },
		{ "macro_picture", macro_picture }, { "bars_turned", bars_turned }, { "bars_leaning", bars_leaning }, { "bars_seven", bars_seven },
		{ "bars_black", bars_black }, { "frames_short", frames_short }, { "frame_short_first", frame_short_first }, { "frame_twice", frame_twice }, { "frames_missing", frames_missing }, { "wires_noisy", wires_noisy },
		{ "front_leaving", front_leaving }, { "ultra_leaving", ultra_leaving }, { "macro_leaving", macro_leaving }, { "arguments", arguments },
		{ "another_board", another_board }, { "another_file", another_file }, { "another_step", another_step },
		{ "no_such_picture", no_such_picture }, { "switch_front", switch_front }, { "switch_back", switch_back },
		{ "no_front_file", no_front_file }, { "other_timing_file", other_timing_file }, { "no_mode_file", no_mode_file }, { "no_switch_running", no_switch_running }, { "switch_wide", switch_wide },
		{ "switch_all", switch_all }, { "switch_untidy", switch_untidy }, { "switch_early", switch_early },
		{ "module_lost_one", module_lost_one }, { "module_gone", module_gone }, { "module_deaf", module_deaf }, { "module_fault", module_fault },
		{ "module_not_down", module_not_down }, { "module_still_lent", module_still_lent }, { "main_alone", main_alone }, { "main_deaf", main_deaf }, { "no_wide_file", no_wide_file },
		{ "not_asked_for", not_asked_for }, { "no_choice", no_choice }, { "wide_gone", wide_gone },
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
			if (getenv("LENS_SHOW")) {
				fputs(log_text, stderr);
			}
			fprintf(stderr, "%-24s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}
