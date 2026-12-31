/* A magnetic bearing for the Compass display only. No synthetic motion,
 * calibration or true north data is ever returned to a client. */
#ifndef HAKIOS_COMPASS_DIAL_H
#define HAKIOS_COMPASS_DIAL_H
#include <math.h>
#include <string.h>

static inline int
dial_enabled(const char *args)
{
	int mag = 0, dial = 0;
	while (*args) {
		args += strspn(args, " \t");
		size_t n = strcspn(args, " \t");
		if (n >= 8 && (n == 8 || args[8] == '=')) {
			int *slot = !memcmp(args, "slpi_mag", 8) ? &mag : !memcmp(args, "mag_dial", 8) ? &dial : NULL;
			if (slot) {
				if (*slot || n != 10 || args[9] != '1') return 0;
				*slot = 1;
			}
		}
		args += n;
	}
	return mag && dial;
}

struct dial_state { double since; };
static inline int
dial_poll(struct dial_state *s, int foreground, int active, unsigned long reference, int native, double now)
{
	if (!foreground || !active || reference != 4 || native || !(now > 0) || !isfinite(now)) {
		s->since = 0;
		return 0;
	}
	if (!s->since || s->since > now) s->since = now;
	return now - s->since >= .5;
}

struct dial_vec { double x, y, z; };
enum dial_result { DIAL_OK, DIAL_AGE, DIAL_ACCEL, DIAL_TILT, DIAL_FIELD };
static inline enum dial_result
dial_project(struct dial_vec a, struct dial_vec m, double ta, double tm, double start, double now, double *degrees)
{
	/* CoreMotion seconds since boot. Accelerations in g point down,
	 * magnetic field in microtesla. Restrict to quiet, face-up use. */
	if (!(start > 0 && ta >= start && tm >= start && ta <= now && tm <= now && now - ta <= .15 &&
	    now - tm <= .15 && fabs(ta - tm) <= .055)) return DIAL_AGE;
	double g = sqrt(a.x*a.x + a.y*a.y + a.z*a.z);
	if (!(g >= .88 && g <= 1.12)) return DIAL_ACCEL;
	struct dial_vec up = {-a.x/g, -a.y/g, -a.z/g};
	if (!(up.z >= .5)) return DIAL_TILT;
	double strength = m.x*m.x + m.y*m.y + m.z*m.z;
	double vertical = m.x*up.x + m.y*up.y + m.z*up.z;
	if (!(strength >= 225 && strength <= 8100 && strength - vertical*vertical >= 25)) return DIAL_FIELD;
	/* Bearing of the top edge (+Y). North is the horizontal projection
	 * of the field, east is north cross up. Both have the same norm. */
	double north_y = m.y - vertical*up.y;
	double east_y = m.z*up.x - m.x*up.z;
	double angle = atan2(east_y, north_y) * 57.29577951308232;
	if (angle < 0) angle += 360;
	*degrees = angle >= 360 ? 0 : angle;
	return DIAL_OK;
}
#endif
