/*
 * The cores in rail power collapse while idle (arch/arm64/kernel/psci_idle.c), compiled as it is, one thread playing every
 * core: the firmware's CPU_SUSPEND is a function here (the core goes down, or comes straight back), the SoC's timer a few
 * words of memory with a counter of its own (19.2 MHz, while mach_absolute_time() counts 24 MHz, as on the phone).
 *
 *   psci_idle_test SCENARIO         one scenario a process: the code keeps its state in statics
 */
#include <setjmp.h>
#include <unistd.h>

#include "fakekernel.h"

extern char log_text[];                         /* (the loader's log, which the fake kernel keeps) */
static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

/* ---- the clock: mach_absolute_time() at 24 MHz, the SoC's timer at 19.2 from a start of its own --- */

static uint64_t now_abs = 24000000ull * 100;            /* 100 s */
#define MS              24000ull                        /* a millisecond in mach_absolute_time() */
#define FRAME_START     777777ull
static uint64_t frame_count(void) { return FRAME_START + now_abs * 4 / 5; }
#define mach_absolute_time()                    (now_abs)
#define absolutetime_to_nanoseconds(abs, ns)    (*(ns) = (uint64_t)(abs) * 125 / 3)
#define nanoseconds_to_absolutetime(ns, abs)    (*(abs) = (uint64_t)(ns) * 3 / 125)
#define EndOfAllTime                            0xFFFFFFFFFFFFFFFFull

/* ---- the processors: the kernel's 0 is the SoC's core 7, 1 to 6 are cores 1 to 6 (the loader keeps core 0) ------- */

#define CPUS    7
typedef struct { uint32_t cpu_phys_id; uint64_t rtcPop; } cpu_data_t;
static cpu_data_t cpu_data[CPUS] = { { 7 << 8, 0 }, { 1 << 8, 0 }, { 2 << 8, 0 }, { 3 << 8, 0 }, { 4 << 8, 0 }, { 5 << 8, 0 },
	{ 6 << 8, 0 } };
static int this_cpu;
#define getCpuDatap()                           (&cpu_data[this_cpu])
static cpu_data_t *cpu_datap(int cpu) { return cpu >= 0 && cpu < CPUS ? &cpu_data[cpu] : NULL; }
static int ml_get_max_cpu_number(void) { return CPUS - 1; }
typedef struct { int cpu_id; } *processor_t;
static struct { int cpu_id; } boot_processor;
#define master_processor                        ((processor_t)&boot_processor)
#define PROCESSOR_NULL                          ((processor_t)0)
static int bound_to = -1, bound_at_attach = -2;
static void thread_bind(processor_t processor) { bound_to = processor != NULL ? processor->cpu_id : -1; }
#define thread_block(continuation)              ((void)(continuation))  /* (over to the processor it is bound to) */

/* the lock: nobody takes it twice, and nobody sleeps or wakes another with it */
static int held;
#define decl_simple_lock_data(storage, name)    storage int name
#define simple_lock_init(lock, tag)             (*(lock) = 0)
#define LCK_GRP_NULL                            NULL
static void simple_lock(int *lock, void *group) { (void)group; CHECK(*lock == 0, "taken twice"); *lock = held = 1; }
static void simple_unlock(int *lock) { CHECK(*lock == 1, "not held"); *lock = held = 0; }

static uint32_t signalled;
#define SIGPnop         0
static kern_return_t
cpu_signal(cpu_data_t *target, unsigned int signal, void *a, void *b)
{
	(void)signal, (void)a, (void)b;
	CHECK(!held, "a signal with the lock held");
	signalled |= 1u << (target->cpu_phys_id >> 8);
	return KERN_SUCCESS;
}

static unsigned timers_set, interfaces_restored;
static void timer_resync_deadlines(void)
{
	CHECK(interfaces_restored != 0, "the interrupt interface before the timer");
	CHECK(getCpuDatap()->rtcPop == 0, "the kernel made to set it: rtcPop %llu", (unsigned long long)getCpuDatap()->rtcPop);
	timers_set++;
}
void gic_v3_irq_cpu_resume(void) { interfaces_restored++; }

/* ---- the SoC's timer, and its interrupt ---------------------------------------------------------- */

static uint32_t frame[0x40 / 4], frame_rights = 0x33;
static uint32_t
qt_read(uint32_t reg)
{
	uint64_t count = frame_count();

	switch (reg) {
	case 0x00: case 0x08: return (uint32_t)count;
	case 0x04: case 0x0c: return (uint32_t)(count >> 32);
	default: return frame[reg / 4];
	}
}
#define qt_write(reg, value)    (frame[(reg) / 4] = (value))
#define qt_control(ctl, reg)    ((reg) == 0x040 ? frame_rights : 0)
#define PSCI_IDLE_TEST          1
static bool timer_on(void) { return frame[0x2c / 4] == 1; }
static uint64_t timer_at(void) { return (uint64_t)frame[0x24 / 4] << 32 | frame[0x20 / 4]; }
/* (to a hundredth of a millisecond: the code counts in microseconds and tenths of a tick) */
static bool timer_in(double ms) { double at = ((double)timer_at() - (double)frame_count()) / 19200.0; return at > ms - 0.01 && at < ms + 0.01; }

static void (*timer_handler)(void *context, uint32_t intid);
static uint32_t timer_intid;
static kern_return_t attach_answer;
kern_return_t
gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *context, uint32_t intid), void *context)
{
	(void)edge, (void)context;
	timer_intid = intid;
	timer_handler = handler;
	bound_at_attach = bound_to;
	return attach_answer;
}
static vm_offset_t no_map;
#define ml_io_map(phys, size)                   ((vm_offset_t)(phys) == no_map ? 0 : (vm_offset_t)(phys))

#undef __builtin_arm_rsr64
#define __builtin_arm_rsr64(name)               (strcmp((name), "CNTFRQ_EL0") == 0 ? 19200000ull : 0)
#define __builtin_arm_dsb(what)                 ((void)(what), __sync_synchronize())
#define DSB_SY                                  0xf
#undef boolean_t
#define boolean_t                               int

/* ---- the firmware ------------------------------------------------------------------------------- */

static bool refuses;
static unsigned suspends;
static int64_t asked_state;
static jmp_buf down[8];
static void (*before_down)(void);
int64_t
psci_cpu_suspend(int64_t power_state)
{
	suspends++;
	CHECK(!held, "down with the lock held");
	asked_state = power_state;
	if (before_down != NULL) {
		before_down();
	}
	if (refuses) {
		return -3;
	}
	longjmp(down[getCpuDatap()->cpu_phys_id >> 8], 1);      /* gone: nothing of the caller's frame is used again */
}

#pragma GCC diagnostic ignored "-Wformat"
#include "../arch/arm64/kernel/psci_idle.c"

/* ---- what the scenarios do ------------------------------------------------------------------------ */

static void
start(const char *arguments)
{
	boot_args = arguments;
	psci_idle_start();
	for (int i = 0; i < 200 && log_text[0] == 0; i++) {
		usleep(5000);
	}
	for (int i = 0; i < 200 && !idle.on && strstr(log_text, "not started") == NULL; i++) {
		usleep(5000);
	}
}

/* that core idles, its next timer so many milliseconds away (0: none at all): true when it went down */
static bool
idles(int core, double ms)
{
	uint64_t ticks = 0;

	this_cpu = core == 7 ? 0 : core;
	getCpuDatap()->rtcPop = ms == 0 ? EndOfAllTime : now_abs + (uint64_t)(ms * MS);
	if (setjmp(down[core]) != 0) {
		return true;
	}
	psci_processor_idle(NULL, 1, &ticks);
	return false;
}

/* ... and is back: through the reset vector, or from its WFI */
static void
back(int core)
{
	uint64_t ticks = 0;

	this_cpu = core == 7 ? 0 : core;
	psci_processor_idle(NULL, 0, &ticks);
}

/* ---- scenarios ------------------------------------------------------------------------------------ */

/* a core goes down with the SoC's timer at its deadline less what coming back takes, and has its own timer again after */
static void
down_and_back(void)
{
	start("cpu_suspend=0x70");
	CHECK(strstr(log_text, "cores 0x70 go down") != NULL && strstr(log_text, "core 7 never") != NULL, "said: %s", log_text);
	CHECK(bound_at_attach == 0 && timer_intid == 40 && bound_to == -1, "the interrupt taken on the boot processor: %d, %u, then %d",
	    bound_at_attach, timer_intid, bound_to);
	CHECK(idles(5, 50), "it went down");
	CHECK(asked_state == 0x40000004, "rail-pc: %#llx", (unsigned long long)asked_state);
	CHECK(timer_on() && timer_in(50 - 1.061), "the timer at its deadline less 1061 us: on %d, in %.3f ms", timer_on(),
	    ((double)timer_at() - (double)frame_count()) / 19200.0);
	now_abs += 49 * MS;
	this_cpu = 0;
	timer_handler(NULL, 40);
	CHECK(signalled == 1u << 5 && !timer_on(), "core 5 woken: %#x, timer on %d", signalled, timer_on());
	now_abs += 2 * MS;
	back(5);
	CHECK(interfaces_restored == 1 && timers_set == 1, "put back: interface %u, timer %u", interfaces_restored, timers_set);
	char text[300];
	CHECK(psci_idle_text(text, sizeof(text)) != 0 && strstr(text, " c5 1 down 0 refused (0) 0 soon late 1000/1000 us") != NULL, "text: %s", text);
	CHECK(psci_idle_text(text, sizeof(text)) == 0, "nothing new: %s", text);
}

/* of two asleep the earlier one's time is the timer's, and only that one is woken; then the other's */
static void
two_asleep(void)
{
	start("cpu_suspend=0x7e");
	CHECK(idles(2, 80) && idles(6, 30), "both went down");
	CHECK(timer_in(30 - 1.061), "the earlier one's");
	now_abs += 29 * MS;
	this_cpu = 0;
	timer_handler(NULL, 40);
	CHECK(signalled == 1u << 6, "core 6 alone: %#x", signalled);
	CHECK(timer_on() && timer_in(51 - 0.531), "then core 2's, 531 us early");
	now_abs += 2 * MS;
	back(6);
	CHECK(timer_on() && timer_in(49 - 0.531), "still core 2's after core 6 is back");
	back(2);                                        /* (something else woke it: its time is taken back) */
	CHECK(!timer_on() && timers_set == 2, "nobody asleep: the timer off");
}

/* (whichever of the two has the lower number) */
static void
two_asleep_other_way(void)
{
	start("cpu_suspend=0x7e");
	CHECK(idles(1, 30) && idles(6, 80), "both went down");
	CHECK(timer_in(30 - 0.531), "the earlier one's");
}

/* no timer at all: it sleeps until something wakes it, and the SoC's timer stays off */
static void
without_a_deadline(void)
{
	start("cpu_suspend=0x10");
	CHECK(idles(4, 0), "it went down");
	CHECK(!timer_on(), "the timer off");
	back(4);
	CHECK(interfaces_restored == 1 && timers_set == 1, "put back");
	char text[300];
	psci_idle_text(text, sizeof(text));
	CHECK(strstr(text, "late 0/0 us") != NULL, "late for nothing: %s", text);
}

/* its next timer too near, a core that is not in the mask, and the boot processor whatever the mask says: WFI as ever */
static void
stays_up(void)
{
	start("cpu_suspend=0xf0");
	CHECK(strstr(log_text, "cores 0x70 go down") != NULL, "said: %s", log_text);
	CHECK(!idles(4, 9.9) && !idles(3, 50) && !idles(7, 50) && !idles(7, 0), "none went down");
	CHECK(suspends == 0 && !timer_on(), "the firmware not asked: %u", suspends);
	back(4), back(3), back(7);
	CHECK(interfaces_restored == 0 && timers_set == 0, "nothing to put back");
	CHECK(idles(4, 10.1), "far enough");
}

/* cpu_suspend_min: another distance, never less than coming back takes */
static void
another_distance(void)
{
	start("cpu_suspend=0x70 cpu_suspend_min=5000");
	CHECK(!idles(4, 4.9) && idles(4, 5.1), "from 5 ms");
}

static void
distance_too_small(void)
{
	start("cpu_suspend=0x70 cpu_suspend_min=0");
	CHECK(!idles(4, 1) && idles(4, 1.1), "from what coming back takes");
}

/* an interrupt was waiting: the firmware sends the core back at once, and it is as if it had not been asked */
static void
refused(void)
{
	start("cpu_suspend=0x70");
	refuses = true;
	CHECK(!idles(6, 50) && suspends == 1, "asked and not gone");
	CHECK(!timer_on(), "its time taken back");
	back(6);                                        /* (from the WFI cpu_idle() goes on to) */
	CHECK(interfaces_restored == 0 && timers_set == 0, "nothing was lost");
	char text[300];
	psci_idle_text(text, sizeof(text));
	CHECK(strstr(text, " c6 1 down 1 refused (-3) 0 soon") != NULL, "text: %s", text);
}

/* before the firmware is asked, everything a core coming back needs is in place: the mark that it was down, and the timer */
static bool marked, armed;
static void look(void) { marked = idle.down[5] == 1; armed = timer_on(); }
static void
marked_first(void)
{
	start("cpu_suspend=0x70");
	before_down = look;
	idles(5, 50);
	CHECK(marked && armed, "marked %d, armed %d", marked, armed);
}

/* frame 0's physical timer is not ours: its virtual one, by its own interrupt; neither: nothing starts */
static void
virtual_timer(void)
{
	frame_rights = 0x12;
	start("cpu_suspend=0x70");
	CHECK(timer_intid == 38 && strstr(log_text, "virtual timer") != NULL, "interrupt %u: %s", timer_intid, log_text);
	CHECK(idles(5, 50) && frame[0x3c / 4] == 1 && frame[0x2c / 4] == 0, "the virtual one on: %u, %u", frame[0x3c / 4], frame[0x2c / 4]);
}

static void
timer_not_ours(void)
{
	frame_rights = 0x11;                            /* to read and not to set */
	start("cpu_suspend=0x70");
	CHECK(strstr(log_text, "not started: the QTimer's frame 0 is not ours") != NULL, "said: %s", log_text);
	CHECK(!idles(5, 50) && suspends == 0, "nobody goes down");
}

static void
no_interrupt(void)
{
	attach_answer = KERN_FAILURE;
	start("cpu_suspend=0x70");
	CHECK(strstr(log_text, "interrupt could not be taken") != NULL && !idles(5, 50), "said: %s", log_text);
}

static void
no_timer(void)
{
	no_map = 0x17c21000;
	start("cpu_suspend=0x70");
	CHECK(strstr(log_text, "could not be mapped") != NULL && !idles(5, 50), "said: %s", log_text);
}

/* without the boot-arg, or with 0: no notifier, no thread, nothing said */
static void
not_asked(void)
{
	char text[300];

	boot_args = "cpu_suspend_min=5000";
	CHECK(!psci_idle_wanted(), "not wanted");
	boot_args = "cpu_suspend=0";
	CHECK(!psci_idle_wanted(), "0: not wanted");
	psci_idle_start();
	usleep(50000);
	CHECK(fake_threads_started == 0 && log_text[0] == 0, "no thread");
	CHECK(!idles(5, 50) && suspends == 0 && psci_idle_text(text, sizeof(text)) == 0, "nothing");
	boot_args = "cpu_suspend=0x70";
	CHECK(psci_idle_wanted(), "wanted");
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "down_and_back", down_and_back }, { "two_asleep", two_asleep }, { "two_asleep_other_way", two_asleep_other_way }, { "without_a_deadline", without_a_deadline },
		{ "stays_up", stays_up }, { "another_distance", another_distance }, { "distance_too_small", distance_too_small },
		{ "refused", refused }, { "marked_first", marked_first }, { "virtual_timer", virtual_timer },
		{ "timer_not_ours", timer_not_ours }, { "no_interrupt", no_interrupt }, { "no_timer", no_timer }, { "not_asked", not_asked },
	};

	if (argc < 2) {
		for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
			printf("%s\n", scenarios[i].name);
		}
		return 0;
	}
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (strcmp(argv[1], scenarios[i].name) == 0) {
			scenarios[i].run();
			fprintf(stderr, "%-20s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}
