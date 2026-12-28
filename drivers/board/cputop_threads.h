/* CPU time in kernel_task. The recount counters belong to a thread ID for
 * its lifetime. A name is a label, never an identity. All times here are
 * absolute ticks, including the independently sampled task total. */
#ifndef HAKIOS_CPUTOP_THREADS_H
#define HAKIOS_CPUTOP_THREADS_H

#include <stdint.h>

#define KCPU_LIMIT 512
#define KCPU_SHOWN 8
#define KCPU_NAME  24

struct kcpu_tick {
	uint64_t tid;
	uint64_t time;
};

struct kcpu_sample {
	uint64_t task;
	unsigned count;
	unsigned omitted;
	struct kcpu_tick thread[KCPU_LIMIT];
};

struct kcpu_top {
	uint64_t task;
	uint64_t live;
	unsigned added;
	unsigned gone;
	unsigned unknown;
	unsigned shown;
	struct kcpu_tick best[KCPU_SHOWN];
};

static inline void
kcpu_start(struct kcpu_sample *now, uint64_t task)
{
	now->task = task;
	now->count = 0;
	now->omitted = 0;
}

/* The kernel skips idle threads before asking for their counters. */
static inline int
kcpu_add(struct kcpu_sample *now, uint64_t tid, uint64_t time)
{
	if (now->count >= KCPU_LIMIT) {
		now->omitted++;
		return 0;
	}
	now->thread[now->count++] = (struct kcpu_tick){ tid, time };
	return 1;
}

static inline void
kcpu_diff(const struct kcpu_sample *now, const struct kcpu_sample *prev, struct kcpu_top *out)
{
	unsigned same = 0;

	*out = (struct kcpu_top){ 0 };
	if (!prev || now->task >= prev->task) {
		out->task = now->task - (prev ? prev->task : 0);
	} else {
		out->unknown++;
	}
	for (unsigned i = 0; i < now->count; i++) {
		struct kcpu_tick t = now->thread[i];

		if (prev) {
			unsigned j;
			for (j = 0; j < prev->count && prev->thread[j].tid != t.tid; j++) {
			}
			if (j < prev->count) {
				same++;
				if (t.time < prev->thread[j].time) {
					out->unknown++;
					continue;
				}
				t.time -= prev->thread[j].time;
			} else if (prev->omitted) {
				/* No baseline. Charging its entire lifetime here could dwarf the window. */
				out->unknown++;
				continue;
			} else {
				out->added++;
			}
		}
		out->live += t.time;
		if (!t.time) {
			continue;
		}
		unsigned at = 0;
		while (at < out->shown && out->best[at].time >= t.time) {
			at++;
		}
		if (at < KCPU_SHOWN) {
			if (out->shown < KCPU_SHOWN) {
				out->shown++;
			}
			for (unsigned j = out->shown - 1; j > at; j--) {
				out->best[j] = out->best[j - 1];
			}
			out->best[at] = t;
		}
	}
	if (prev && !now->omitted) {
		out->gone = prev->count - same;
	}
}
#endif
