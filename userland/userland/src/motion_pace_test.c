/* cc -std=c11 -Wall -Wextra -Werror motion_pace_test.c -o /tmp/motion_pace_test: what reaches a program through the event server */
#include <assert.h>
#include <stdio.h>
#include "motion_pace.h"

/* The event server: a sample sooner than a client's interval after the last it was given is left out. */
static unsigned
given(unsigned samples, uint64_t spacing, uint64_t jitter, uint64_t interval, bool paced)
{
	uint64_t pace = 0, client = 0;
	unsigned n = 0;

	for (unsigned i = 1; i <= samples; i++) {
		uint64_t taken = 1000000 + i * spacing + (i % 2 ? jitter : 0), time = taken;

		if (paced && !motion_pace(&pace, interval, &time)) continue;
		assert(time >= taken && time - taken <= interval);
		if (client && time < client + interval) continue;
		assert(time > client);
		client = time;
		n++;
	}
	return n;
}

int
main(void)
{
	/* in ticks of 19.2 MHz: 5 ms are 96000. The chip runs a little faster than it is asked to, 4.9 ms */
	assert(given(2000, 94080, 0, 96000, false) <= 1000);
	assert(given(2000, 94080, 0, 96000, true) >= 1950);
	assert(given(2000, 96000, 4000, 96000, false) <= 1010 && given(2000, 96000, 4000, 96000, true) >= 1950);
	assert(given(2000, 97000, 0, 96000, true) == 2000);
	assert(motion_hz(5000) == 200 && motion_hz(2500) == 200 && motion_hz(10000) == 100 && motion_hz(5001) == 100);
	assert(!motion_hz(16667) && !motion_hz(50000) && !motion_hz(0) && !motion_hz(-1));
	puts("motion_pace: OK");
}
