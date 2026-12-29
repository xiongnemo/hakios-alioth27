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
#endif
