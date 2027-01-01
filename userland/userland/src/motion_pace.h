/*
 * One rate for everybody who adds the gyroscope up: 100 samples a second, the most an application may ask for on an iPhone.
 *
 * CoreMotion's fusion counts every sample as long as the interval it asked for, whatever its time and however many come: the
 * gyroscope's 5 ms in an application (CMDeviceMotion), 20 in locationd, whose compass takes its direction from there. One hub
 * feeds both. At 50 Hz the heading was right and an attitude turned by a quarter of the phone's turn; at 160 samples a second
 * the attitude turned by four fifths and the heading 2.5 times as far (both seen on the phone, 1 January 2027). So both are
 * made 10 ms (components/statusbar/app_motion.h, components/location/inject_locationd_gnss.c), and the hub gives 100 Hz
 * while one of them runs.
 */
#ifndef HAKIOS_MOTION_PACE_H
#define HAKIOS_MOTION_PACE_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Whether this boot line has the one rate: the K40's sensor hub given to the system, and no motion_rate=0. The kernel
 * (drivers/board/ssc.c) takes the rate, and the three sums are made one, by the same words. */
static inline bool
motion_rate_wanted(const char *args)
{
	static const char *const need[] = { "sensors=1", "slpi=1", "slpi_step=8" };
	unsigned seen = 0;

	while (*(args += strspn(args, " \t\r\n"))) {
		size_t length = strcspn(args, " \t\r\n");

		for (unsigned i = 0; i < 3; i++) {
			if (length == strlen(need[i]) && memcmp(args, need[i], length) == 0) seen |= 1u << i;
		}
		if (length >= 12 && memcmp(args, "motion_rate=", 12) == 0 && (length != 13 || args[12] != '1')) return false;
		args += length;
	}
	return seen == 7;
}

/* The hub's rate for a service's ReportInterval (microseconds): 0, its usual 50 Hz, unless more is asked for. Never more
 * than 100: a program that asked for more would have the sums above wrong again. */
static inline int
motion_hz(int interval)
{
	return interval <= 0 || interval > 10000 ? 0 : 100;
}

/* The chip runs a little faster than it is asked to, and samples come in bunches. What goes on is a grid INTERVAL apart,
 * never ahead of the samples: one is left out when the grid is there already, and after a pause the grid begins again. */
static inline bool
motion_pace(uint64_t *last, uint64_t interval, uint64_t *time)
{
	uint64_t due = *last + interval;

	if (*last == 0 || *time > due + 4 * interval) {
		due = *time;
	}
	if (due > *time) {
		return false;
	}
	*time = *last = due;
	return true;
}
#endif
