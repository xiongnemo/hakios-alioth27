#ifndef HAKIOS_STATUSBAR_NATIVE_LAYOUT_H
#define HAKIOS_STATUSBAR_NATIVE_LAYOUT_H
#include <string.h>

/* An ambiguous command line is off. Only the loader's whole word counts. */
static inline int
statusbar_option(const char *args, const char *key)
{
	const size_t n = strlen(key);
	const char *delims = " \t\r\n";
	int mode = 0;
	while (*(args += strspn(args, delims))) {
		size_t len = strcspn(args, delims);
		if (len >= n && !memcmp(args, key, n)) {
			if (mode || len != n + 1 || (args[n] != '1' && args[n] != '2')) return 0;
			mode = args[n] - '0';
		}
		args += len;
	}
	return mode;
}

static inline int
statusbar_mode(const char *args)
{
	return statusbar_option(args, "statusbar_native=");
}

enum statusbar_layout { KEEP_LAYOUT, SPLIT_1080_WIDE, SPLIT_1125 };

/* Match the two full-resolution phone presets exactly. The wider side regions
 * of 1080_Wide leave room for the native items on a 360 point screen. */
static inline enum statusbar_layout
statusbar_layout(int mode, int embedded, int matched, double w, double h, double scale, double native)
{
	if (mode != 1 || !embedded || matched || scale != 3 || native != 3) return KEEP_LAYOUT;
	if (w == 1080 && h == 2400) return SPLIT_1080_WIDE;
	if (w == 1125 && h == 2436) return SPLIT_1125;
	return KEEP_LAYOUT;
}

/* The adjustment is a distance towards the centre in screen points.
 * 0 restores the stock trailing metric but keeps the native clock.
 * A malformed or repeated override also leaves the metric alone. */
static inline double
statusbar_trailing(const char *args)
{
	const char key[] = "statusbar_trailing=", *delims = " \t\r\n";
	const size_t n = sizeof(key) - 1;
	double points = 55.0 / 3.0;
	int seen = 0;
	if (statusbar_mode(args) != 1) return 0;
	while (*(args += strspn(args, delims))) {
		size_t len = strcspn(args, delims);
		if (len >= n && !memcmp(args, key, n)) {
			if (seen++ || len == n || len > n + 6) return 0;
			unsigned value = 0, divisor = 1;
			int dot = 0;
			for (size_t i = n; i < len; ++i) {
				if (args[i] == '.' && !dot && i > n && i + 1 < len) {
					dot = 1;
					continue;
				}
				if (args[i] < '0' || args[i] > '9') return 0;
				value = value * 10 + (unsigned)(args[i] - '0');
				if (dot) divisor *= 10;
			}
			if (divisor > 1000 || value > 32 * divisor) return 0;
			points = (double)value / divisor;
		}
		args += len;
	}
	return points;
}

/* Only the compact Wide constraint uses this reference scale. The status
 * bar later scales its container by reference/native. Shift its right-hand
 * centre, preserving the sum of its two edge insets (the region width). */
static inline double
statusbar_trailing_delta(enum statusbar_layout layout, double points, double reference)
{
	if (layout != SPLIT_1080_WIDE || reference != 2.88 || !(points > 0 && points <= 32)) return 0;
	return points * 3 / reference;
}
#endif
