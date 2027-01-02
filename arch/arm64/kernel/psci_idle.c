/*
 * The cores in rail power collapse while they are idle (boot-arg cpu_suspend=MASK), on the SM8250 of the Redmi K40.
 *
 * XNU's idle processor waits in WFI, its clock stopped and its power on. That costs more than power: a Snapdragon 870
 * gives its fastest core the top row of its table (3187 MHz, core count 3) only while another of the four big ones is
 * down, and a core in WFI is not down. Linux takes an idle core down by the firmware (PSCI CPU_SUSPEND with the state
 * 0x40000004, "rail-pc" in the phone's qcom,lpm-levels: the core loses its registers, its caches and its timer), and so
 * does this.
 *
 * XNU has the road back: cpu_idle() runs on a saved idle context and calls a platform's notifier right before its WFI,
 * with interrupts off; a core that comes back through the reset vector finds resume_idle_cpu as its cpu_reset_handler
 * (cpu_machine_idle_init()), goes through arm_init_idle_cpu() and calls the notifier again from cpu_idle_exit(TRUE).
 * Nothing of cpu_idle()'s frame is needed again. What the platform has to put back is the core's interrupt interface
 * (gic_v3_irq_cpu_resume()) and its timer.
 *
 * The core's own timer stops down there. Its deadline goes to the SoC's memory-mapped timer (the QTimer's frame 0,
 * "arm,armv7-timer-mem" in the phone's device tree; Linux's broadcast timer too), whose interrupt the boot processor
 * takes: it wakes the sleeper with a signal. The deadline is taken early by what coming back takes. The boot processor
 * never goes down.
 *
 * boot-arg cpu_suspend=MASK: the cores (by their number in the SoC, MPIDR Aff1) that go down in idle, 0 or none: nobody.
 * boot-arg cpu_suspend_min=US: only when the core's next timer is at least so far away (10000; coming back pays from
 * 3934 us on a small core and 4488 on a big one, says the phone's device tree).
 */
#include <mach/mach_types.h>
#include <kern/clock.h>
#include <kern/cpu_number.h>
#include <kern/misc_protos.h>
#include <kern/processor.h>
#include <kern/thread.h>
#include <kern/timer_queue.h>
#include <machine/atomic.h>
#include <arm/cpu_data_internal.h>
#include <arm/cpu_internal.h>
#include <arm/machine_routines.h>
#include <arm/rtclock.h>
#include <arm64/proc_reg.h>
#include <arm64/psci_smp.h>
#include <pexpert/pexpert.h>

#define IDLE_CORES              8
#define IDLE_STATE_RAIL_PC      0x40000004ll
#define QTIMER_CTL_PHYS         0x17c20000ull           /* CNTCTLBase */
#define QTIMER_FRAME0_PHYS      0x17c21000ull           /* CNTBase of frame 0 */
#define QT_CNTNSAR              0x004
#define QT_CNTACR0              0x040
#define QT_CNTPCT_LO            0x000
#define QT_CNTVCT_LO            0x008
#define QT_CNTP_CVAL_LO         0x020
#define QT_CNTP_CTL             0x02c
#define QT_CNTV_CVAL_LO         0x030
#define QT_CNTV_CTL             0x03c
#define QT_CTL_ENABLE           1u
#define QT_CTL_IMASK            2u
#define QT_ACR_RPCT             (1u << 0)
#define QT_ACR_RVCT             (1u << 1)
#define QT_ACR_RWVT             (1u << 4)
#define QT_ACR_RWPT             (1u << 5)
#define QTIMER_INTID_PHYS       (32 + 8)
#define QTIMER_INTID_VIRT       (32 + 6)

extern void loader_log_line(const char *line);          /* osfmk/arm64/loader_return.c */
extern kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *context, uint32_t intid), void *context);
extern void gic_v3_irq_cpu_resume(void);

struct idle_counts {
	uint64_t entered, refused, back, soon, signals, late_us, late_most_us;
};

static struct {
	uint32_t        mask, boot_core, intid;
	bool            virt;                           /* frame 0's virtual timer (its physical one is not ours) */
	_Atomic bool    on;
	vm_offset_t     frame;
	uint64_t        min, exit[IDLE_CORES];          /* mach_absolute_time() */
	int             cpu_of[IDLE_CORES];             /* the kernel's number of a core, -1 none */
	uint64_t        want[IDLE_CORES];               /* when a sleeper is to be woken, 0 no time */
	uint64_t        pop[IDLE_CORES];                /* ... and the deadline that is for */
	volatile uint32_t down[IDLE_CORES];             /* set before CPU_SUSPEND: still set at the exit = it was down */
	int64_t         status[IDLE_CORES];             /* the firmware's last answer to one that did not go */
	struct idle_counts counts[IDLE_CORES], said[IDLE_CORES];
	uint64_t        fired;
} idle;
decl_simple_lock_data(static, idle_lock);

#ifndef PSCI_IDLE_TEST
#define qt_read(reg)            (*(volatile uint32_t *)(idle.frame + (reg)))
#define qt_write(reg, value)    (*(volatile uint32_t *)(idle.frame + (reg)) = (value))
#define qt_control(ctl, reg)    (*(volatile uint32_t *)((ctl) + (reg)))
#endif

/* The idle notifier is registered only for this (GenericARMPE.cpp): without the boot-arg, cpu_idle() is as it was. */
bool
psci_idle_wanted(void)
{
	uint32_t mask = 0;

	return PE_parse_boot_argn("cpu_suspend", &mask, sizeof(mask)) && mask != 0;
}

static uint64_t
qt_count(void)
{
	uint32_t at = idle.virt ? QT_CNTVCT_LO : QT_CNTPCT_LO, high, low;

	do {
		high = qt_read(at + 4);
		low = qt_read(at);
	} while (high != qt_read(at + 4));
	return (uint64_t)high << 32 | low;
}

/*
 * The QTimer at the earliest sleeper's time, or off (masked, which quiets a level interrupt). The time is told as so
 * many ticks from now: the frame counts 19.2 MHz and mach_absolute_time() here need not (24 MHz is what iOS is given).
 * idle_lock held.
 */
static void
qt_arm(uint64_t now)
{
	uint32_t ctl = idle.virt ? QT_CNTV_CTL : QT_CNTP_CTL, cval = idle.virt ? QT_CNTV_CVAL_LO : QT_CNTP_CVAL_LO;
	uint64_t next = UINT64_MAX, ns = 0, at;

	for (int i = 0; i < IDLE_CORES; i++) {
		if (idle.want[i] != 0 && idle.want[i] < next) {
			next = idle.want[i];
		}
	}
	qt_write(ctl, QT_CTL_IMASK);
	if (next != UINT64_MAX) {
		if (next > now) {
			absolutetime_to_nanoseconds(next - now, &ns);
		}
		at = qt_count() + ns / NSEC_PER_USEC * (__builtin_arm_rsr64("CNTFRQ_EL0") / 100000) / 10;
		qt_write(cval, (uint32_t)at);
		qt_write(cval + 4, (uint32_t)(at >> 32));
		qt_write(ctl, QT_CTL_ENABLE);
	}
	__builtin_arm_dsb(DSB_SY);
}

/* The QTimer's interrupt, on the boot processor: each sleeper whose time has come gets a signal. */
static void
qt_fired(void *context __unused, uint32_t intid __unused)
{
	uint32_t wake = 0;
	uint64_t now;

	simple_lock(&idle_lock, LCK_GRP_NULL);
	now = mach_absolute_time();
	idle.fired++;
	for (int i = 0; i < IDLE_CORES; i++) {
		/* (one whose time is a moment away goes with the others, not by an interrupt of its own) */
		if (idle.want[i] != 0 && idle.want[i] <= now + idle.exit[i] / 8) {
			idle.want[i] = 0;
			idle.counts[i].signals++;
			wake |= 1u << i;
		}
	}
	qt_arm(now);
	simple_unlock(&idle_lock);
	for (int i = 0; i < IDLE_CORES; i++) {
		if ((wake & 1u << i) && idle.cpu_of[i] >= 0) {
			(void)cpu_signal(cpu_datap(idle.cpu_of[i]), SIGPnop, NULL, NULL);
		}
	}
}

static void
idle_awake(uint32_t core, uint64_t now)
{
	idle.want[core] = idle.pop[core] = 0;
	qt_arm(now);
}

/* cpu_idle()'s notifier, on the core itself, its interrupts off: ENTER before its WFI, else on the way out of idle */
void
psci_processor_idle(void *cpu_id __unused, boolean_t enter, uint64_t *new_timeout_ticks __unused)
{
	cpu_data_t *cdp;
	uint32_t core;
	uint64_t now, pop;
	int64_t status;

	if (!os_atomic_load(&idle.on, acquire)) {
		return;
	}
	cdp = getCpuDatap();
	core = (cdp->cpu_phys_id >> 8) & 0xff;
	if (core >= IDLE_CORES) {
		return;
	}
	if (!enter) {
		if (idle.down[core] == 0) {
			return;
		}
		/* back through the reset vector: the interrupt interface and the core's own timer were lost */
		idle.down[core] = 0;
		gic_v3_irq_cpu_resume();
		now = mach_absolute_time();
		simple_lock(&idle_lock, LCK_GRP_NULL);
		idle.counts[core].back++;
		if (idle.pop[core] != 0 && now > idle.pop[core]) {
			uint64_t late;

			absolutetime_to_nanoseconds(now - idle.pop[core], &late);
			late /= NSEC_PER_USEC;
			idle.counts[core].late_us += late;
			idle.counts[core].late_most_us = MAX(idle.counts[core].late_most_us, late);
		}
		idle_awake(core, now);
		simple_unlock(&idle_lock);
		cdp->rtcPop = 0;                /* (timer_resync_deadlines() sets the timer only to another time) */
		timer_resync_deadlines();
		return;
	}
	if ((idle.mask & 1u << core) == 0 || core == idle.boot_core) {
		return;
	}
	now = mach_absolute_time();
	pop = cdp->rtcPop;
	if (pop < now + idle.min) {             /* (EndOfAllTime, no timer at all, is the largest there is) */
		idle.counts[core].soon++;
		return;
	}
	simple_lock(&idle_lock, LCK_GRP_NULL);
	idle.pop[core] = pop == EndOfAllTime ? 0 : pop;
	idle.want[core] = pop == EndOfAllTime ? 0 : pop - idle.exit[core];
	idle.counts[core].entered++;
	qt_arm(now);
	simple_unlock(&idle_lock);
	idle.down[core] = 1;
	__builtin_arm_dsb(DSB_SY);
	status = psci_cpu_suspend(IDLE_STATE_RAIL_PC);
	/* here again: it did not go down (an interrupt was waiting, or the firmware refused). cpu_idle() goes on to its WFI */
	idle.down[core] = 0;
	idle.status[core] = status;
	simple_lock(&idle_lock, LCK_GRP_NULL);
	idle.counts[core].refused++;
	idle_awake(core, mach_absolute_time());
	simple_unlock(&idle_lock);
}

static const char *
idle_set_up(char *line, size_t size)
{
	vm_offset_t ctl;
	uint32_t may, us = 10000;

	ctl = ml_io_map(QTIMER_CTL_PHYS, PAGE_SIZE);
	idle.frame = ml_io_map(QTIMER_FRAME0_PHYS, PAGE_SIZE);
	if (ctl == 0 || idle.frame == 0) {
		return "the QTimer could not be mapped";
	}
	may = qt_control(ctl, QT_CNTACR0);
	if ((may & (QT_ACR_RPCT | QT_ACR_RWPT)) == (QT_ACR_RPCT | QT_ACR_RWPT)) {
		idle.intid = QTIMER_INTID_PHYS;
	} else if ((may & (QT_ACR_RVCT | QT_ACR_RWVT)) == (QT_ACR_RVCT | QT_ACR_RWVT)) {
		idle.virt = true;
		idle.intid = QTIMER_INTID_VIRT;
	} else {
		return "the QTimer's frame 0 is not ours";
	}
	PE_parse_boot_argn("cpu_suspend_min", &us, sizeof(us));
	nanoseconds_to_absolutetime((uint64_t)us * NSEC_PER_USEC, &idle.min);
	for (int i = 0; i < IDLE_CORES; i++) {
		idle.cpu_of[i] = -1;
		nanoseconds_to_absolutetime((i < 4 ? 531 : 1061) * NSEC_PER_USEC, &idle.exit[i]);
		/* (a deadline less than that away would be told as one in the past: the distance is never let under it) */
		idle.min = MAX(idle.min, idle.exit[i]);
	}
	for (int n = 0; n <= ml_get_max_cpu_number(); n++) {
		cpu_data_t *cdp = cpu_datap(n);

		if (cdp != NULL && ((cdp->cpu_phys_id >> 8) & 0xff) < IDLE_CORES) {
			idle.cpu_of[(cdp->cpu_phys_id >> 8) & 0xff] = n;
		}
	}
	idle.boot_core = (cpu_datap(master_processor->cpu_id)->cpu_phys_id >> 8) & 0xff;
	simple_lock_init(&idle_lock, 0);
	qt_write(idle.virt ? QT_CNTV_CTL : QT_CNTP_CTL, QT_CTL_IMASK);
	if (gic_v3_spi_attach(idle.intid, false, qt_fired, NULL) != KERN_SUCCESS) {
		return "the QTimer's interrupt could not be taken";
	}
	snprintf(line, size, "hakios: cpu_suspend: cores %#x go down in idle when their next timer is %u us away; core %u never; "
	    "QTimer's %s timer\n", idle.mask & ~(1u << idle.boot_core), us, idle.boot_core, idle.virt ? "virtual" : "physical");
	return NULL;
}

/* on a thread bound to the boot processor: a shared interrupt goes to the processor that attaches it */
static void
idle_set_up_thread(void *arg __unused, wait_result_t wr __unused)
{
	static char line[200];
	const char *why;

	thread_bind(master_processor);
	thread_block(THREAD_CONTINUE_NULL);
	why = idle_set_up(line, sizeof(line));
	if (why != NULL) {
		snprintf(line, sizeof(line), "hakios: cpu_suspend: not started: %s\n", why);
	}
	loader_log_line(line);
	thread_bind(PROCESSOR_NULL);
	if (why == NULL) {
		os_atomic_store(&idle.on, true, release);
	}
}

/* From the board's CPU driver (board/cpufreq.c), once threads run. Only the board whose addresses these are calls it. */
void
psci_idle_start(void)
{
	thread_t thread;

	if (PE_parse_boot_argn("cpu_suspend", &idle.mask, sizeof(idle.mask)) && idle.mask != 0 &&
	    kernel_thread_start(idle_set_up_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

/*
 * What the cores did since this was last asked, for a line of the log: how often each went down, of these how often the
 * firmware sent it back at once, how often its timer was too near, and how late it was for its deadlines, in the mean and
 * at most. 0: none of this runs.
 */
size_t
psci_idle_text(char *text, size_t size)
{
	size_t at = 0;

	if (!os_atomic_load(&idle.on, acquire) || size == 0) {
		return 0;
	}
	for (int i = 0; i < IDLE_CORES && at + 1 < size; i++) {
		struct idle_counts now = idle.counts[i], *was = &idle.said[i];

		if (now.entered == was->entered && now.soon == was->soon) {
			continue;
		}
		at += (size_t)snprintf(text + at, size - at, " c%d %llu down %llu refused (%lld) %llu soon late %llu/%llu us", i,
		    now.entered - was->entered, now.refused - was->refused, idle.status[i], now.soon - was->soon,
		    now.back != was->back ? (now.late_us - was->late_us) / (now.back - was->back) : 0, now.late_most_us);
		*was = now;
	}
	return MIN(at, size - 1);
}
