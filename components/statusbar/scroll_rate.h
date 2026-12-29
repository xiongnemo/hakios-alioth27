#ifndef HAKIOS_SCROLL_RATE_H
#define HAKIOS_SCROLL_RATE_H

#include "native_layout.h"

/* Preferences only. 24B119 UIScrollView sets 0x0010001f on its variable-rate
 * link. Don't touch a fixed preference, a system cap, or an unknown range. */
struct scroll_range { float min, max, preferred; };
#define SCROLL_VFD_REASON 0x0010001fu

static inline int
scroll_rate_mode(const char *args, const char *program)
{
	return program && !strcmp(program, "Preferences") ? statusbar_option(args, "scroll_rate=") : 0;
}

static inline char
scroll_code(unsigned reason, struct scroll_range r)
{
	if (reason != SCROLL_VFD_REASON) return 'x';
	if (r.max != 120) return '?';
	if (r.min == 80 && r.preferred == 120) return 'c';
	if (r.min != r.preferred) return '?';
	if (r.min == 48) return '4';
	if (r.min == 60) return '6';
	if (r.min == 80) return '8';
	if (r.min == 120) return 'a';
	return '?';
}

static inline int
scroll_eligible(long hz, char code)
{
	return hz == 120 && (code == '4' || code == '6' || code == '8');
}

static inline int
scroll_request(int mode, long hz, char code, struct scroll_range *out)
{
	if (mode != 2 || !scroll_eligible(hz, code)) return 0;
	*out = (struct scroll_range){120, 120, 120};
	return 1;
}

/* Quantize the change in target timestamp, not time spent in the callback. */
static inline char
scroll_gap(double prev, double now)
{
	double d = (now - prev) * 120;
	if (!(prev > 0 && d >= 0.5 && d < 4.5)) return 'x';
	return (char)('0' + (int)(d + 0.5));
}
#endif
