/*
 * How often the sensor hub is to give its samples, and when each is said to be. CoreMotion's fusion inside an application
 * wants the accelerometer every 10 ms and the gyroscope every 5, and counts each sample as that long, whatever its time:
 * from a hub at 50 Hz an attitude turned by a quarter of the phone's turn (72 degrees in ten seconds of 286, seen on the phone).
 */
#ifndef HAKIOS_MOTION_PACE_H
#define HAKIOS_MOTION_PACE_H
#include <stdbool.h>
#include <stdint.h>

/* The hub's rate for a service's ReportInterval (microseconds): 0, its usual 50 Hz, unless more is asked for. */
static inline int
motion_hz(int interval)
{
	return interval <= 0 || interval > 10000 ? 0 : interval > 5000 ? 100 : 200;
}

/* The event server leaves out a sample that is sooner after the last than the client's interval, by however little, and the
 * chip runs a little fast: most would go. So each is moved by up to an interval, and one left out when that is not enough: what
 * comes through is as many a second as was asked for. */
static inline bool
motion_pace(uint64_t *last, uint64_t interval, uint64_t *time)
{
	uint64_t due = *last + interval;

	if (*last != 0 && *time < due) {
		if (due - *time > interval) return false;
		*time = due;
	}
	*last = *time;
	return true;
}
#endif
