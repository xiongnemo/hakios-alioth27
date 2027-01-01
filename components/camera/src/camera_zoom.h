/* A live IMX582, with the N104 wide camera's graph scale. The last zoom
 * point bounds the dial. Each of the preceding points gets a button. */
#ifndef HAKIOS_CAMERA_ZOOM_H
#define HAKIOS_CAMERA_ZOOM_H
#include <math.h>
#include <stdbool.h>
#include <string.h>

#define CAMERA_WIDE_BASE 2.0

/* 1: the two buttons, 2: only traced, 0: as Apple has them. The K40's live rear camera (alioth_cam=1 cam=5) has the buttons
 * by itself since both were seen right on the phone. A word given twice or with another value leaves everything alone. */
static inline unsigned
camera_zoom_option(const char *args)
{
	static const char *const keys[] = { "cam_zoom=", "alioth_cam=", "cam=" };
	int value[3] = { -1, -1, -1 };
	for (const char *p = args; *p;) {
		while (*p == ' ') ++p;
		size_t n = strcspn(p, " ");
		for (unsigned k = 0; k < 3; ++k) {
			size_t l = strlen(keys[k]);
			if (n < l || memcmp(p, keys[k], l)) continue;
			if (value[k] != -1 || n != l + 1 || p[l] < '0' || p[l] > '9') return 0;
			value[k] = p[l] - '0';
		}
		p += n;
	}
	if (value[0] == -1) return value[1] == 1 && value[2] == 5;
	return value[0] <= 2 ? (unsigned)value[0] : 0;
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
	double raw[4], display[4];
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

/* Two rear cameras, each a device of its own: BackWide=2 and the
 * ultra-wide, BackSuperWide=5. CameraUI then shows the dial of the dual
 * camera it has not (+shouldApplyContinuousZoomForMode:..., 1bf722308):
 * 0.5x, 1x and the end, in the units of the device it is on, whose own
 * whole picture is 1. It changes device by itself, from the main camera
 * for anything under 1x and from the ultra-wide for 1x and more
 * (+deviceForEmulatingZoomFactor:..., 1bf7214c4), and changes the factor
 * by the same 2 as it does. So 2x is a point in between on either, and
 * always the middle of the main camera's picture. Returns how many
 * points there are, 0 to leave CameraUI's as they are. */
static inline unsigned
camera_two_plan(unsigned option, long mode, long device, bool simultaneous, unsigned count,
    const struct camera_zoom_points *in, struct camera_zoom_points *out)
{
	if (option != 1 || mode != 0 || simultaneous || count != 3 || (device != 2 && device != 5)) return 0;
	const double one = device == 2 ? 1 : 2, top = in->raw[2];       /* (1x on this device) */
	if (in->raw[0] != one / 2 || in->raw[1] != one || in->display[0] != 0.5 || in->display[1] != 1 ||
	    !isfinite(top) || top <= 2 * one || top > 16 || in->display[2] != top / one) return 0;
	*out = (struct camera_zoom_points) { { one / 2, one, 2 * one, top }, { 0.5, 1, 2, top / one } };
	return 4;
}
#endif
