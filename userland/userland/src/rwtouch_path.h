/* One uninterrupted contact. Reject the whole path before sending DOWN on a bad knot. */
#ifndef RWTOUCH_PATH_H
#define RWTOUCH_PATH_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct touch_knot {
	double x, y;
	unsigned ms;
};

static int
touch_knot(const char *s, struct touch_knot *k)
{
	char *end;
	if (strspn(s, "0123456789.") == 0) return 0;
	k->x = strtod(s, &end);
	if (end == s || *end != ',' || !(k->x >= 0 && k->x <= 1)) return 0;
	s = end + 1;
	if (strspn(s, "0123456789.") == 0) return 0;
	k->y = strtod(s, &end);
	if (end == s || *end != '@' || !(k->y >= 0 && k->y <= 1)) return 0;
	s = end + 1;
	if (!*s) return 0;
	k->ms = 0;
	for (; *s; s++) {
		if (*s < '0' || *s > '9') return 0;
		k->ms = 10 * k->ms + (*s - '0');
		if (k->ms > 60000) return 0;
	}
	return 1;
}

/* Monotone cubic Hermite interpolation per axis. At a turn the reversing axis
 * has zero velocity, the other keeps moving. Equal knots give an exact hold. */
static double
touch_slope(double a, double b)
{
	return a * b > 0 ? 2 * a * b / (a + b) : 0;
}

static double
touch_axis(const struct touch_knot *points, int n, int j, double t, int y)
{
	const struct touch_knot *k = points + j;
	double a = y ? k[0].y : k[0].x;
	double b = y ? k[1].y : k[1].x;
	if (a == b) return a;
	double width = k[1].ms - k[0].ms, slope = (b - a) / width;
	double left = slope, right = slope;
	if (j > 0)
		left = touch_slope((a - (y ? k[-1].y : k[-1].x)) / (k[0].ms - k[-1].ms), slope);
	if (j + 2 < n)
		right = touch_slope(slope, ((y ? k[2].y : k[2].x) - b) / (k[2].ms - k[1].ms));
	double u = 1 - t;
	return a + (b - a) * t * t * (1 + 2 * u) + width * u * t * (u * left - t * right);
}

static unsigned
touch_deadline(unsigned frame, unsigned total)
{
	unsigned us = (frame * 1000000ULL + 60) / 120;
	return us < total ? us : total;
}

/* The caller supplies the same clock, sleep and post as for swipe and flick.
 * Missed samples are counted, never sent in a burst to catch up. */
static int
touch_path(int left, char **args)
{
	struct touch_knot k[32];
	int n = 0;
	while (n < left && (strchr(args[n], '@') || strchr(args[n], ','))) {
		if (n == 32 || !touch_knot(args[n], k + n) ||
		    (n == 0 ? k[n].ms != 0 : k[n].ms <= k[n - 1].ms))
			return 0;
		n++;
	}
	if (n < 2) return 0;

	unsigned total = k[n - 1].ms * 1000, skipped = 0;
	post(HAKIOS_TOUCH_DOWN, k[0].x, k[0].y);
	uint64_t start = mach_absolute_time();
	int j = 0;
	for (unsigned frame = 1;; frame++) {
		unsigned at = touch_deadline(frame, total);
		sleep_until(start, at);
		uint64_t now = elapsed_us(start);
		while (at < total && now >= touch_deadline(frame + 1, total)) {
			at = touch_deadline(++frame, total);
			skipped++;
		}
		if (at == total) {
			post(HAKIOS_TOUCH_UP, k[n - 1].x, k[n - 1].y);
			printf("rwtouch: path ms=%u samples=%u skipped=%u elapsed_us=%llu\n",
			    total / 1000, frame + 1 - skipped, skipped, (unsigned long long)now);
			break;
		}
		while (at >= k[j + 1].ms * 1000) j++;
		double t = (at - k[j].ms * 1000) / (1000.0 * (k[j + 1].ms - k[j].ms));
		post(HAKIOS_TOUCH_MOVE, touch_axis(k, n, j, t, 0), touch_axis(k, n, j, t, 1));
	}
	return n;
}
#endif
