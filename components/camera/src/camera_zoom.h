/* Single live IMX582, with the N104 wide camera's graph scale.
 * The last zoom point bounds the dial. The two preceding points get buttons. */
#ifndef HAKIOS_CAMERA_ZOOM_H
#define HAKIOS_CAMERA_ZOOM_H
#include <math.h>
#include <stdbool.h>
#include <string.h>

#define CAMERA_WIDE_BASE 2.0

static inline unsigned
camera_zoom_option(const char *args)
{
	unsigned mode = 0;
	for (const char *p = args; *p;) {
		while (*p == ' ') ++p;
		size_t n = strcspn(p, " ");
		if (n >= 9 && !memcmp(p, "cam_zoom=", 9)) {
			if (mode || n != 10 || (p[9] != '1' && p[9] != '2')) return 0;
			mode = (unsigned)(p[9] - '0');
		}
		p += n;
	}
	return mode;
}

static inline unsigned
camera_zoom_mode(void)
{
#ifdef __APPLE__
	char args[2048] = "";
	size_t size = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0) return camera_zoom_option(args);
#endif
	return 0;
}

struct camera_zoom_points {
	double raw[3], display[3];
};

/* 24B119 Photo=0, BackWide=2, BackWideDual=6. Only replace the plain
 * wide dial or the super-wide to wide dial with the expected scale.
 * In particular keep custom lenses and unknown arrays unmodified. */
static inline bool
camera_zoom_plan(unsigned option, long mode, long device, bool simultaneous, unsigned count,
    const struct camera_zoom_points *in, struct camera_zoom_points *out)
{
	if (option != 1 || mode != 0 || simultaneous || (count != 2 && count != 3)) return false;
	double top = in->raw[count - 1];
	if (!isfinite(top) || top <= 4 || top > 16) return false;
	if (device == 2) {
		if (count != 2 || in->raw[0] != 1 || in->display[0] != 1 || in->display[1] != top) return false;
	} else if (device == 6) {
		if (count == 3 && (in->raw[0] != 1 || in->display[0] != 0.5)) return false;
		if (in->raw[count - 2] != CAMERA_WIDE_BASE || in->display[count - 2] != 1 ||
		    in->display[count - 1] != top / CAMERA_WIDE_BASE) return false;
	} else return false;
	*out = (struct camera_zoom_points) { { CAMERA_WIDE_BASE, 2 * CAMERA_WIDE_BASE, top },
	    { 1, 2, top / CAMERA_WIDE_BASE } };
	return true;
}
#endif
