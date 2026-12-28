/*
 * Boot-arg cputop=S: every S seconds, the processes that took the most CPU time since the last time, by name and pid,
 * and how many processes came and went meanwhile. (All cores at 98-100 % for the first minute and
 * more after boot -- the governor's own line says how busy each CPU is, not for whom.)
 *
 * A process's time is its task's (recount_task_times: every thread's, the ones that are gone too), taken from each live
 * process in turn (proc_iterate holds a reference to it meanwhile). A process that came and went between two looks is
 * not seen, only counted: what each process had at the last look is kept by pid.
 */
#include <sys/param.h>
#include <kern/kalloc.h>
#include <kern/task.h>
#include "cputop_threads.h"
#include <sys/systm.h>
#include <sys/proc_internal.h>
#include <kern/recount.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>

#define CPUTOP_PROCS            640
#define CPUTOP_SHOWN            12
#define CPUTOP_MAX_SECONDS      3600

extern void hakios_tl(const char *format, ...) __printflike(1, 2);
extern task_t proc_task(proc_t);

struct cputop_entry {
	int             pid;
	uint64_t        total;          /* user and system, absolute time */
	uint64_t        took;           /* since the last look */
	char            name[24];
};

static struct cputop_entry cputop_was[CPUTOP_PROCS], cputop_now[CPUTOP_PROCS];
static uint32_t cputop_was_count, cputop_now_count, cputop_new;
static uint32_t cputop_seconds;

static int
cputop_one(proc_t p, void *arg __unused)
{
	struct cputop_entry *e;
	struct recount_times_mach times;
	task_t task = proc_task(p);
	int pid = proc_pid(p);
	uint32_t i;

	if (task == TASK_NULL || cputop_now_count >= CPUTOP_PROCS) {
		return PROC_RETURNED;
	}
	times = recount_task_times(task);
	e = &cputop_now[cputop_now_count++];
	e->pid = pid;
	e->total = times.rtm_user + times.rtm_system;
	e->took = e->total;
	for (i = 0; i < cputop_was_count; i++) {
		if (cputop_was[i].pid == pid) {
			e->took = e->total >= cputop_was[i].total ? e->total - cputop_was[i].total : 0;
			break;
		}
	}
	if (i == cputop_was_count && cputop_was_count != 0) {
		cputop_new++;
	}
	strlcpy(e->name, proc_best_name(p), sizeof(e->name));
	return PROC_RETURNED;
}

/* One reader, the existing cputop worker. Allocate the two snapshots only
 * when requested. Recount excludes idle threads from task totals but still
 * charges them to their own thread counters. Keep them out of both sums.
 * No thread pointers, user stack data or kernel addresses escape the lock. */
struct cputop_kernel {
	struct kcpu_sample snapshots[2];
	char names[KCPU_LIMIT][KCPU_NAME];
	unsigned round;
	uint64_t last;
};

extern void hakios_visit_kernel_threads(void (*)(void *, uint64_t, uint64_t, const char *), void *);

static void
cputop_note_thread(void *arg, uint64_t tid, uint64_t ticks, const char *name)
{
	struct cputop_kernel *state = arg;
	struct kcpu_sample *now = &state->snapshots[state->round & 1];
	unsigned i = now->count;

	if (kcpu_add(now, tid, ticks)) {
		strlcpy(state->names[i], name, sizeof(state->names[i]));
	}
}

static uint64_t
cputop_ms(uint64_t ticks)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(ticks, &ns);
	return ns / NSEC_PER_MSEC;
}

static void
cputop_kernel_sample(struct cputop_kernel *state)
{
	unsigned round = state->round;
	struct kcpu_sample *now = &state->snapshots[round & 1];
	struct kcpu_sample *prev = round ? &state->snapshots[(round & 1) ^ 1] : NULL;
	struct recount_times_mach total = recount_task_times(kernel_task);
	struct kcpu_top top;
	uint64_t at_tick = mach_absolute_time();
	uint64_t span = cputop_ms(at_tick - state->last);
	state->last = at_tick;

	kcpu_start(now, total.rtm_user + total.rtm_system);
	hakios_visit_kernel_threads(cputop_note_thread, state);
	state->round++;

	/* Sampling task and thread counters is not atomic. Exits between
	 * snapshots also contribute to the residual. Never force it to zero. */
	kcpu_diff(now, prev, &top);
	int64_t gap = top.task >= top.live ? (int64_t)cputop_ms(top.task - top.live) :
	    -(int64_t)cputop_ms(top.live - top.task);
	/* Close any truncated console line before the window header. */
	hakios_tl("\nkcpu: r=%u %s span_ms=%llu task_ms=%llu live_ms=%llu gap_ms=%lld n=%u new=%u gone=%u omitted=%u unknown=%u top=%u\n",
	    round + 1, prev ? "delta" : "boot", span, cputop_ms(top.task), cputop_ms(top.live), gap, now->count,
	    top.added, top.gone, now->omitted, top.unknown, top.shown);
	/* hakios_tl has 192 bytes including the terminator. Two names per line. */
	for (unsigned i = 0; i < top.shown; i += 2) {
		char line[160] = "";
		int at = 0;
		for (unsigned j = i; j < i + 2 && j < top.shown; j++) {
			uint64_t tid = top.best[j].tid;
			const char *name = "-";
			for (unsigned k = 0; k < now->count; k++) {
				if (now->thread[k].tid == tid && state->names[k][0]) {
					for (char *p = state->names[k]; *p; p++) {
						if (*p < 32 || *p > 126 || *p == '(' || *p == ')') {
							*p = '_';
						}
					}
					name = state->names[k];
					break;
				}
			}
			at += snprintf(line + at, sizeof(line) - (size_t)at, " 0x%llx=%llu(%s)", tid,
			    cputop_ms(top.best[j].time), name);
		}
		hakios_tl("kcpu: r=%u #%u ms%s\n", round + 1, i + 1, line);
	}
}

static void
cputop_thread(void *arg __unused, wait_result_t w __unused)
{
	struct cputop_kernel *kernel = NULL;
	uint32_t detail = 0;

	/* Boot-arg cputop_kernel=1: with cputop, show the eight busiest live kernel threads by ID and CPU ms. The first sample is since boot. */
	if (PE_parse_boot_argn("cputop_kernel", &detail, sizeof(detail)) && detail == 1) {
		kernel = kalloc_data(sizeof(*kernel), Z_WAITOK | Z_ZERO);
		if (!kernel) {
			hakios_tl("kcpu: no space for thread snapshots\n");
		}
	}
	for (;;) {
		uint64_t all = 0, ns;
		uint32_t gone = 0;
		char line[640] = "";            /* (said as it is when no process took any time: empty, not whatever was there) */
		int at = 0;

		delay_for_interval(cputop_seconds * 1000, NSEC_PER_MSEC);
		if (kernel) {
			cputop_kernel_sample(kernel);
		}
		cputop_now_count = 0;
		cputop_new = 0;
		proc_iterate(PROC_ALLPROCLIST, cputop_one, NULL, NULL, NULL);
		for (uint32_t i = 0; i < cputop_was_count; i++) {
			uint32_t j;

			for (j = 0; j < cputop_now_count && cputop_now[j].pid != cputop_was[i].pid; j++) {
			}
			gone += j == cputop_now_count;
		}
		for (uint32_t i = 0; i < cputop_now_count; i++) {
			all += cputop_now[i].took;
		}
		/* the CPUTOP_SHOWN that took most, by selection: a few hundred processes */
		for (uint32_t shown = 0; shown < CPUTOP_SHOWN && shown < cputop_now_count; shown++) {
			uint32_t best = shown;

			for (uint32_t i = shown + 1; i < cputop_now_count; i++) {
				if (cputop_now[i].took > cputop_now[best].took) {
					best = i;
				}
			}
			if (best != shown) {
				struct cputop_entry t = cputop_now[shown];

				cputop_now[shown] = cputop_now[best];
				cputop_now[best] = t;
			}
			if (cputop_now[shown].took == 0) {
				break;
			}
			absolutetime_to_nanoseconds(cputop_now[shown].took, &ns);
			at += snprintf(line + at, sizeof(line) - (size_t)at, " %s[%d] %llu", cputop_now[shown].name,
			    cputop_now[shown].pid, ns / NSEC_PER_MSEC);
			if (at >= (int)sizeof(line) - 1) {
				break;
			}
		}
		absolutetime_to_nanoseconds(all, &ns);
		hakios_tl("cputop: %u s: %llu ms of CPU in %u processes (%u new, %u gone); most, ms:%s\n", cputop_seconds,
		    ns / NSEC_PER_MSEC, cputop_now_count, cputop_new, gone, line);
		bcopy(cputop_now, cputop_was, sizeof(cputop_now[0]) * cputop_now_count);
		cputop_was_count = cputop_now_count;
	}
}

void hakios_cputop_start(void);
void
hakios_cputop_start(void)
{
	thread_t thread;

	if (!PE_parse_boot_argn("cputop", &cputop_seconds, sizeof(cputop_seconds)) || cputop_seconds == 0) {
		return;
	}
	/* at most an hour: in milliseconds (the wait's unit) more than 49 days would not fit in 32 bits */
	cputop_seconds = cputop_seconds > CPUTOP_MAX_SECONDS ? CPUTOP_MAX_SECONDS : cputop_seconds;
	if (kernel_thread_start(cputop_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
