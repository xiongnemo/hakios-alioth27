/* Opt-in Compass diagnostics. No field, direction, position, timestamp
 * or identifier is ever included in an observation line. */
#ifndef HAKIOS_HEADING_STATS_H
#define HAKIOS_HEADING_STATS_H
#include <stdint.h>
#include <string.h>
static inline int
heading_enabled(const char *args)
{
	int mag = 0, trace = 0;
	while (*args) {
		args += strspn(args, " \t");
		size_t n = strcspn(args, " \t");
		if (n >= 8 && !memcmp(args, "slpi_mag", 8) && (n == 8 || args[8] == '=')) {
			if (mag || n != 10 || memcmp(args, "slpi_mag=1", 10)) return 0;
			mag = 1;
		}
		if (n >= 9 && !memcmp(args, "mag_trace", 9) && (n == 9 || args[9] == '=')) {
			if (trace || n != 11 || memcmp(args, "mag_trace=1", 11)) return 0;
			trace = 1;
		}
		args += n;
	}
	return mag && trace;
}

struct heading_stats {
	unsigned calls, samples, progress, calibrated, valid;
	double last;
};
static inline void
heading_observe(struct heading_stats *s, int sample, double stamp, int calibrated, int valid)
{
	++s->calls;
	if (!sample) return;
	++s->samples;
	if (stamp > 0 && stamp > s->last) { ++s->progress; s->last = stamp; }
	if (calibrated > 0) ++s->calibrated;
	if (valid > 0) ++s->valid;
}

struct heading_source {
	uint64_t last[3];
	unsigned seen[3], advances[3], positive, built[3], accepted[3];
};
static inline void
heading_received(struct heading_source *s, unsigned i, uint64_t time, int accuracy)
{
	++s->seen[i];
	if (time > s->last[i]) { s->last[i] = time; ++s->advances[i]; }
	if (i == 2 && accuracy > 0 && accuracy <= 3) ++s->positive;
}
#endif
