/*
 * Every frame's own deadline, as iOS tells it (boot-arg frames=N).
 *
 * The window server (QuartzCore) and UIKit say of each frame they make when it begins, when it is to be ready, and when it
 * is done: work_interval_instance_start(), _update() and _finish() of libsystem_kernel, operations 6, 7 and 8 of
 * work_interval_ctl(). On an iPhone they go to the performance controller, which sets the cores' speed and the threads'
 * places by them. That is closed, so are the three operations, and this kernel refused them: the one thing that knows
 * beforehand whether a frame will be late was thrown away. The message's form is read from the library (16.5 and 27 have
 * the same first 56 bytes; 27 adds 40 for telemetry, which are left alone): the work interval's id, the instance's, start,
 * finish, deadline (mach_absolute_time()), "complexity", and the interval's flags. Only an instance that was given an
 * id at its start is heard of again.
 *
 * frames=1: the three are answered, and every ten seconds a line says for each kind of work (1 audio, 2 the window server's
 * frames, 3 an application's, 4 touches, 5 media, 7 a compositor's) how many there were, how many were done after their
 * deadline, and how long they took against how long the thread ran in that time: `tl: F`.
 * frames=2: and a line for each that was late, `tl: L`: whose, when it was to begin and did, how long it took, how much
 * of that it ran (the rest it waited), how long it was allowed, how late it was, and the cores it began and ended on.
 * Without it, or 0, they are refused as before, which both take calmly (sched_prime=3 is frames=1 at least).
 */
#include <stddef.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <kern/clock.h>
#include <kern/cpu_number.h>
#include <kern/thread.h>
#include <machine/atomic.h>
#include <pexpert/pexpert.h>

extern void hakios_tl(const char *format, ...) __printflike(1, 2);
extern uint64_t thread_get_runtime_self(void);
extern void sched_thread_makes_frames(void);            /* osfmk/kern/sched_prim.c: for sched_prime=3 */

#define FRAME_START     6
#define FRAME_UPDATE    7
#define FRAME_FINISH    8
#define FRAME_KINDS     16
#define FRAME_SLOTS     64              /* instances begun and not done at a time: a screen's few, and their applications' */
#define FRAME_SAY_S     10

struct frame_message {
	uint64_t interval, id, start, finish, deadline, complexity;
	uint32_t flags, unused;
};
_Static_assert(sizeof(struct frame_message) == 56, "work_interval_instance_t, as libsystem_kernel sends it");

static struct frame_slot {
	uint64_t id;                    /* whose slot it is now: 0 nobody's */
	uint64_t thread, start, deadline, began, ran;
	uint32_t kind, core;
} frame_slots[FRAME_SLOTS];

static struct frame_kind {
	uint64_t done, late, worst, took, ran, allowed;
} frame_kinds[FRAME_KINDS];

static uint64_t frame_ids, frame_lost, frame_said;
static uint32_t frame_mode = UINT32_MAX;        /* (read at the first call: from a system call, long after the start) */

static uint64_t
frame_us(uint64_t abstime)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(abstime, &ns);
	return ns / NSEC_PER_USEC;
}

/* every ten seconds, by whoever finishes a frame then: what came since the last time (and the counters back to 0) */
static void
frame_say(uint64_t now)
{
	uint64_t last = os_atomic_load(&frame_said, relaxed), span;

	nanoseconds_to_absolutetime(FRAME_SAY_S * (uint64_t)NSEC_PER_SEC, &span);
	if (now - last < span || !os_atomic_cmpxchg(&frame_said, last, now, relaxed) || last == 0) {
		return;
	}
	for (uint32_t k = 0; k < FRAME_KINDS; k++) {
		struct frame_kind *s = &frame_kinds[k];
		uint64_t done = os_atomic_xchg(&s->done, 0, relaxed), late = os_atomic_xchg(&s->late, 0, relaxed);
		uint64_t worst = os_atomic_xchg(&s->worst, 0, relaxed), took = os_atomic_xchg(&s->took, 0, relaxed);
		uint64_t ran = os_atomic_xchg(&s->ran, 0, relaxed), allowed = os_atomic_xchg(&s->allowed, 0, relaxed);

		if (done != 0) {
			hakios_tl("tl: F kind %u: %llu done in %llu s, %llu late (at most %llu us), each took %llu us and ran %llu of "
			    "them, allowed %llu\n", k, done, frame_us(now - last) / 1000000, late, frame_us(worst),
			    frame_us(took / done), frame_us(ran / done), frame_us(allowed / done));
		}
	}
	if (os_atomic_load(&frame_lost, relaxed) != 0) {
		hakios_tl("tl: F %llu were not found again\n", os_atomic_xchg(&frame_lost, 0, relaxed));
	}
}

static void
frame_done(const struct frame_slot *f, uint64_t id)
{
	const uint64_t now = mach_absolute_time(), took = now - f->began;
	const uint64_t allowed = f->deadline > f->start ? f->deadline - f->start : 0;
	const uint64_t late = f->deadline != 0 && now > f->deadline ? now - f->deadline : 0;
	/* (another thread may finish what one began: then nobody knows how much of it was run) */
	const uint64_t ran = f->thread == thread_tid(current_thread()) ? thread_get_runtime_self() - f->ran : 0;
	struct frame_kind *s = &frame_kinds[f->kind];
	uint64_t worst = os_atomic_load(&s->worst, relaxed);

	os_atomic_inc(&s->done, relaxed);
	os_atomic_add(&s->took, took, relaxed);
	os_atomic_add(&s->ran, ran, relaxed);
	os_atomic_add(&s->allowed, allowed, relaxed);
	if (late != 0) {
		os_atomic_inc(&s->late, relaxed);
		while (late > worst && !os_atomic_cmpxchgv(&s->worst, worst, late, &worst, relaxed)) {
		}
		if (frame_mode >= 2) {
			char name[33] = "?";

			proc_selfname(name, sizeof(name));
			hakios_tl("tl: L %u %s %llu at %llu: to begin at %llu, began %llu us %s, took %llu ran %llu allowed %llu late %llu us, "
			    "core %u to %u\n", f->kind, name, id, frame_us(now), frame_us(f->start),
			    frame_us(f->began > f->start ? f->began - f->start : f->start - f->began), f->began > f->start ? "after" : "before",
			    frame_us(took), frame_us(ran), frame_us(allowed), frame_us(late), f->core, (uint32_t)cpu_number());
		}
	}
	frame_say(now);
}

/* Operations 6 to 8 of work_interval_ctl() for everything but audio (bsd/kern/sys_work_interval.c). */
int
hakios_frame_call(uint32_t operation, user_addr_t where, size_t length)
{
	struct frame_message m;
	struct frame_slot *f;
	uint64_t id;
	int error;

	if (frame_mode == UINT32_MAX) {
		uint32_t mode = 0, prime = 0;

		PE_parse_boot_argn("frames", &mode, sizeof(mode));
		if (PE_parse_boot_argn("sched_prime", &prime, sizeof(prime)) && prime >= 3) {
			mode = MAX(mode, 1);    /* (it has to hear which threads make frames) */
		}
		frame_mode = MIN(mode, 2);
	}
	if (frame_mode == 0) {
		return ENOTSUP;
	}
	if (where == USER_ADDR_NULL || length < sizeof(m)) {
		return EINVAL;
	}
	if ((error = copyin(where, &m, sizeof(m))) != 0) {
		return error;
	}
	if (operation == FRAME_START) {
		id = os_atomic_inc(&frame_ids, relaxed);
		f = &frame_slots[id % FRAME_SLOTS];
		if (os_atomic_xchg(&f->id, 0, acquire) != 0) {
			os_atomic_inc(&frame_lost, relaxed);            /* (begun 64 instances ago and never finished) */
		}
		f->thread = thread_tid(current_thread());
		f->start = m.start;
		f->deadline = m.deadline;
		f->kind = m.flags >> 28;
		if (f->kind == 2 || f->kind == 3 || f->kind == 7) {
			sched_thread_makes_frames();
		}
		f->core = (uint32_t)cpu_number();
		f->ran = thread_get_runtime_self();
		f->began = mach_absolute_time();
		os_atomic_store(&f->id, id, release);
		return copyout(&id, where + offsetof(struct frame_message, id), sizeof(id));
	}
	/* (the id comes back from the program: it chooses a slot, and the slot says whether it is that one's) */
	f = &frame_slots[m.id % FRAME_SLOTS];
	if (m.id == 0 || os_atomic_load(&f->id, acquire) != m.id) {
		return 0;
	}
	if (operation == FRAME_UPDATE) {
		f->start = m.start;
		f->deadline = m.deadline;
		return 0;
	}
	struct frame_slot done = { .thread = f->thread, .start = f->start, .deadline = m.deadline != 0 ? m.deadline : f->deadline,
		.began = f->began, .ran = f->ran, .kind = f->kind, .core = f->core };
	if (os_atomic_cmpxchg(&f->id, m.id, 0, acq_rel)) {
		frame_done(&done, m.id);
	}
	return 0;
}
