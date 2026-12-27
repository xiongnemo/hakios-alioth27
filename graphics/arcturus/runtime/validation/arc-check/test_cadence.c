// SPDX-License-Identifier: MIT
#include "cadence.h"
#include <assert.h>
#include <stdio.h>

int
main(void)
{
	const uint64_t start = 2000000;
	Tick t[MaxTicks] = {0};
	Cadence s;
	// Both deadlines: one warmup outside and one exactly at the excluded end.
	for (unsigned rate = 60; rate <= 120; rate *= 2) {
		unsigned n = rate * SampleSeconds;
		for (unsigned i = 0; i <= n; ++i) {
			uint64_t at = start + 1000000ull * i / rate;
			t[i+1] = (Tick){at, at-500, at-500 + 1000000/rate, 8333, at+200, at+850, Completed};
		}
		t[0] = (Tick){.arrival=start-1, .result=Failed};
		assert(cadence(&s, t, n+2, start));
		assert(s.callbacks == n && s.submitted == n && s.completed == n);
		assert(s.completeInWindow == n && s.skippedSlots == 0);
		sort_samples(&s.interval);
		assert(quantile(&s.interval, 99) == (1000000+rate-1)/rate);
		assert(quantile(&s.completionLag, 50) == 650);
	}
	// No promise of 120 Hz just because the reported duration is 8333 us.
	uint64_t a = start;
	for (unsigned i = 0; i < 6; ++i) {
		if (i == 2) a += 33334;
		t[i] = (Tick){a, a-700, a-700+16667, 8333, a+100, a+1400, Completed};
		a += 16667;
	}
	t[1].arrival += 90;
	t[3].result = Busy;
	t[4].result = NoDrawable;
	t[3].submit = t[4].submit = 0;
	t[5].complete = start + 6000010;
	assert(cadence(&s, t, 6, start));
	assert(s.callbacks == 6 && s.busy == 1 && s.noDrawable == 1 && s.submitted == 4);
	assert(s.completed == 4 && s.completeInWindow == 3);
	assert(s.gaps == 1 && s.skippedSlots == 2 && s.missed.count == 5);
	sort_samples(&s.interval);
	sort_samples(&s.linkInterval);
	sort_samples(&s.missed);
	assert(quantile(&s.interval, 50) == 16667 && quantile(&s.interval, 99) == 49911);
	assert(quantile(&s.linkInterval, 95) == 50001 && quantile(&s.missed, 95) == 2);
	assert(quantile(&s.duration, 50) == 8333 && quantile(&s.targetSpan, 50) == 16667);
	t[5].result = Failed;
	assert(!cadence(&s, t, 6, start) && s.failed == 1);
	assert(!cadence(&s, t, 0, start));
	assert(!cadence(&s, t, MaxTicks + 1, start));
	puts("ArcCheck cadence fixtures passed");
}
