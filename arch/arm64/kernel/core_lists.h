/*
 * Which cores of a cluster a thread takes first, and which it leaves for others (osfmk/kern/sched_prim.c,
 * choose_processor()).
 *
 * XNU has two lists for a cluster, which Apple's performance controller would set and board/cpufreq.c does
 * (sched_prime=): the cores to take first, and those to leave as soon as another is idle. With sched_prime=3 they are for
 * the threads that make frames alone, the window server's and the applications' (they tell the kernel of each one:
 * board/frames.c). For every other thread the fastest core is the one left: taken only when no other is idle, so that it is
 * free when a frame begins.
 */
#ifndef _ARM64_CORE_LISTS_H_
#define _ARM64_CORE_LISTS_H_

#include <stdbool.h>
#include <stdint.h>

static inline void
core_lists(uint64_t first, uint64_t left, bool for_frames, bool makes_frames, uint64_t *take, uint64_t *leave)
{
	if (for_frames && !makes_frames) {
		*take = 0;
		*leave = first;
	} else {
		*take = first;
		*leave = left;
	}
}

#endif /* _ARM64_CORE_LISTS_H_ */
