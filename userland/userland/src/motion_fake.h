/*
 * Boot-arg motion_fake=1 (tests, off): the phone turned by nobody. Each sample's own time says how the phone lies: it turns
 * to the left at half a radian a second round the vertical and nods by 35 degrees every eight seconds, in a field of 25
 * microtesla along the ground and 35 into it. The three sensors say the same movement in Android's frame and units, as the
 * kernel gives them, so a heading that follows goes down by 28.6 degrees a second. Where it stands still, the fault is on
 * iOS's side of the event server and not in the sensors.
 */
#ifndef HAKIOS_MOTION_FAKE_H
#define HAKIOS_MOTION_FAKE_H
#include <math.h>
#include <stdint.h>

#define MOTION_FAKE_TURN        0.5             /* rad/s */

static int motion_fake;

/* SENSOR: 0 accelerometer (m/s2), 1 gyroscope (rad/s), 2 magnetometer (microtesla); T in seconds */
static void
motion_made_up_at(int sensor, double t, double *x, double *y, double *z)
{
	const double turn = MOTION_FAKE_TURN * t, rate = 2 * M_PI / 8, nod = 0.61 * sin(rate * t), nodding = 0.61 * rate * cos(rate * t);
	const double s = sin(nod), c = cos(nod);

	if (sensor == 0) {
		*x = 0;
		*y = 9.80665 * s;
		*z = 9.80665 * c;
	} else if (sensor == 1) {
		*x = nodding;
		*y = MOTION_FAKE_TURN * s;
		*z = MOTION_FAKE_TURN * c;
	} else {
		const double ahead = 25 * cos(turn), down = -35;
		*x = 25 * sin(turn);
		*y = ahead * c + down * s;
		*z = -ahead * s + down * c;
	}
}
#endif