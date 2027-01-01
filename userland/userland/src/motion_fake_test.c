/* cc -std=c11 -Wall -Wextra -Werror motion_fake_test.c -lm: the three made-up sensors tell of one and the same movement */
#include <assert.h>
#include <stdio.h>
#define _USE_MATH_DEFINES
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include "motion_fake.h"

int
main(void)
{
	const double dt = 1e-5;
	double most = 0;

	assert(motion_fake == 0);
	for (double t = 0; t < 30; t += 0.037) {
		double w[3], v[3], n[3];
		motion_made_up_at(1, t, &w[0], &w[1], &w[2]);
		/* a direction fixed in the world, seen from the body, changes by -w x v */
		for (int sensor = 0; sensor < 3; sensor += 2) {
			motion_made_up_at(sensor, t, &v[0], &v[1], &v[2]);
			motion_made_up_at(sensor, t + dt, &n[0], &n[1], &n[2]);
			const double c[3] = { w[1] * v[2] - w[2] * v[1], w[2] * v[0] - w[0] * v[2], w[0] * v[1] - w[1] * v[0] };
			double size = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
			for (int i = 0; i < 3; i++) most = fmax(most, fabs((n[i] - v[i]) / dt + c[i]) / size);
			assert(fabs(size - (sensor ? sqrt(25. * 25 + 35 * 35) : 9.80665)) < 1e-9);
		}
	}
	assert(most < 1e-4);
	printf("motion_fake: one movement, off by %.1e of a radian a second at most\n", most);
	return 0;
}