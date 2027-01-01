/* cc -std=c11 -Wall -Wextra -Werror motion_pace_test.c -o /tmp/motion_pace_test: how many samples a second go on, and who wants them */
#include <assert.h>
#include <stdio.h>
#include "motion_pace.h"

#define MS 19200u       /* a millisecond of the 19.2 MHz clock */

/* SECONDS of a hub with SPACING between samples that come BUNCH at a time, all with the last one's stamp, each off by up to JITTER */
static unsigned
given(unsigned seconds, unsigned spacing, unsigned bunch, unsigned jitter, unsigned interval)
{
	uint64_t pace = 0, before = 0;
	unsigned n = 0;

	for (uint64_t i = 1; i * spacing < (uint64_t)seconds * 1000 * MS; i++) {
		uint64_t taken = 1000000 + (i + bunch - 1) / bunch * bunch * spacing + (i * 7919) % (jitter + 1), time = taken;

		if (!motion_pace(&pace, interval, &time)) continue;
		assert(time <= taken && taken - time <= 5u * interval);
		assert(before == 0 || time >= before + interval);
		before = time;
		n++;
	}
	return n;
}

int
main(void)
{
	const unsigned chip[] = { 98 * MS / 10, 96 * MS / 10, 49 * MS / 10 };   /* 102, 104 and 204 a second for the 100 asked for */

	for (unsigned c = 0; c < 3; c++) {
		for (unsigned bunch = 1; bunch <= 4; bunch++) {
			for (unsigned jitter = 0; jitter <= 3 * MS; jitter += MS) {
				unsigned n = given(20, chip[c], bunch, jitter, 10 * MS);

				assert(n >= 1985 && n <= 2001);
			}
		}
	}
	assert(given(20, 20 * MS, 1, 0, 10 * MS) == 999);       /* a slower hub: all it has */
	assert(motion_hz(10000) == 100 && motion_hz(5000) == 100 && motion_hz(1) == 100);
	assert(!motion_hz(10001) && !motion_hz(16667) && !motion_hz(50000) && !motion_hz(0) && !motion_hz(-1));
	assert(motion_rate_wanted("cpus=7 sensors=1 slpi=1 slpi_step=8 ddr=2") && motion_rate_wanted("slpi_step=8 slpi=1 sensors=1 motion_rate=1"));
	assert(!motion_rate_wanted("sensors=1 slpi=1 slpi_step=8 motion_rate=0") && !motion_rate_wanted("sensors=1 slpi=1 slpi_step=7"));
	assert(!motion_rate_wanted("sensors=1") && !motion_rate_wanted("") && !motion_rate_wanted("sensors=1 slpi=10 slpi_step=8"));
	puts("motion_pace: OK");
}
