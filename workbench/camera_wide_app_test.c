/*
 * 24B119's CameraUI on the K40's two rear cameras (cam_wide=1): what it is told of them (components/camera/src/camera_iris.h), the
 * dial it then has (camera_zoom.h), and where each button of it leads, by CameraUI's own rules written down here from its code:
 * the lens, and how much of that lens's picture.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "%s:%d %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
#define LIVE "alioth_cam=1 cam=5 alioth_cam_nom=1 "
#define WIDE LIVE "cam_wide=1"

typedef void *id;
typedef const char *Class, *SEL;
typedef void (*IMP)(void);
typedef struct method { Class cls; SEL name; const char *type; IMP fn; } *Method;

/* the model's answers: an iPhone with both single cameras, a dual wide one and no telephoto */
static bool yes(id obj, SEL cmd) { (void)obj; (void)cmd; return true; }
static bool no(id obj, SEL cmd) { (void)obj; (void)cmd; return false; }
#define CAP(key) { "CAMCaptureCapabilities", key, "B16@0:8", (IMP)yes }
static struct method answers[] = {
	CAP("isBackWideDualSupported"), CAP("isBackSuperWideSupported"), CAP("zoomControlSupported"),
	CAP("isBackCameraSupported"), CAP("isBackDualSupported"), CAP("isBackTripleCameraSupported"), CAP("isBackTelephotoSupported"),
	CAP("isFrontCameraSupported"), CAP("isFrontSuperWideSupported"), CAP("isFrontPearlSupported"), CAP("isFrontTimeOfFlightSupported"),
	CAP("isFrontPortraitModeSupported"), CAP("isFrontSingleCameraPortraitModeSupported"),
	CAP("_frontPhotoModeDepthSuggestionSupported"), CAP("_frontCameraAutoFocusSupported"), CAP("isFrontTorchSupported"),
	CAP("isFrontFlashSupported"), CAP("isFrontRearSimultaneousVideoSupported"), CAP("isFrontSpatialOverCaptureSupported"),
	CAP("isFrontCinematicModeSupported"), CAP("isBackTorchSupported"),
};
#undef CAP
#define ANSWERS (sizeof(answers) / sizeof(*answers))
static bool inherited;
static Class objc_getClass(const char *name) { return name; }
static Class class_getSuperclass(Class c) { return inherited ? c : NULL; }
static SEL sel_registerName(const char *name) { return name; }
static Method class_getInstanceMethod(Class c, SEL sel)
{
	for (size_t i = 0; i < ANSWERS; ++i)
		if (c && !strcmp(c, answers[i].cls) && !strcmp(sel, answers[i].name)) return &answers[i];
	return NULL;
}
static const char *method_getTypeEncoding(Method m) { return m->type; }
static IMP method_getImplementation(Method m) { return m->fn; }
static void method_setImplementation(Method m, IMP f) { m->fn = f; }
static void say(const char *format, ...) { (void)format; }
#include "../components/camera/src/camera_iris.h"
#include "../components/camera/src/camera_zoom.h"

static bool there;
static unsigned asked;
static bool device_there(void) { asked++; return there; }
static bool ask(unsigned i) { return ((bool (*)(id, SEL))answers[i].fn)(&answers[i], answers[i].name); }

static void
native(bool model)
{
	for (size_t i = 0; i < ANSWERS; ++i) answers[i].fn = (IMP)(model ? yes : no);
	wide_device = NULL;
	asked = 0;
}

static void
told(const char *args, bool node, bool installed)
{
	for (int model = 0; model < 2; model++) {
		for (int device = 0; device < 2; device++) {
			native(model);
			there = device;
			CHECK(wide_capabilities_install(args, node, device_there) == installed);
			CHECK(asked == 0);              /* (not at the start: when CameraUI wants to know) */
			CHECK(wide_published() == (installed && device));
			CHECK(ask(0) == (installed && device ? false : (bool)model));
			CHECK(ask(1) == (installed && device ? true : (bool)model));
			CHECK(ask(2) == (installed && device ? true : (bool)model));      /* the dial, or the old slider (wide1) */
			for (unsigned i = 3; i < ANSWERS; ++i) CHECK(ask(i) == (bool)model);
		}
	}
}

/* ---- CameraUI's part ---- */

enum { MAIN = 2, ULTRA = 5, DUAL = 6 };

/* +shouldEmulateWideDualCameraZoomForMode: in Photo, for an identity without a telephoto */
static bool emulates(void) { return !ask(0) && ask(1) && ask(3); }

/* -preferredDeviceForPosition: for Photo's [triple, dual wide, dual]: else the main one. What the session finds of it is another matter. */
static long preferred(void) { return ask(0) ? DUAL : MAIN; }

/* +shouldApplyContinuousZoomForMode: for such an identity: its relative factor 2, its dual camera's end 10 */
static unsigned
lists(long device, struct camera_zoom_points *p)
{
	memset(p, 0, sizeof(*p));
	if (!emulates() && device != DUAL) {
		*p = (struct camera_zoom_points){ { 1, 5 }, { 1, 5 } };
		return 2;
	}
	const double unit = device == MAIN ? 0.5 : 1;
	*p = (struct camera_zoom_points){ { unit, 2 * unit, 10 * unit }, { 0.5, 1, 5 } };
	return 3;
}

/* +deviceForEmulatingZoomFactor:fromDevice: and +zoomScaleFromDevice:toDevice: */
static long
change(long from, double *factor)
{
	long to = from == MAIN && *factor < 1 ? ULTRA : from == ULTRA && *factor >= 2 ? MAIN : from;

	*factor *= to == from ? 1 : to == ULTRA ? 2 : 0.5;
	return to;
}

int
main(void)
{
	told(WIDE, true, true);
	told(WIDE " cam_front=1", true, true);
	told(LIVE, true, false);
	told(LIVE "cam_wide=0", true, false);
	told(LIVE "cam_wide=01", true, false);
	told(LIVE "xcam_wide=1", true, false);
	told(LIVE "cam_front=1", true, false);
	told(WIDE " cam_wide=1", true, false);
	told(WIDE " cam_lens=2", true, false);
	told(WIDE " cam_fake=1", true, false);
	told("cam_wide=1", true, false);
	told(WIDE, false, false);
	inherited = true;
	told(WIDE, true, false);
	inherited = false;
	for (unsigned i = 0; i < 3; i++) {      /* (one getter another than known: none is touched) */
		answers[i].type = i ? NULL : "q16@0:8";
		told(WIDE, true, false);
		answers[i].type = "B16@0:8";
	}

	/* The front module's answers are its own install's, with both words. */
	native(true);
	there = true;
	CHECK(front_capabilities_install(WIDE " cam_front=1", true) && wide_capabilities_install(WIDE " cam_front=1", true, device_there));
	CHECK(!ask(0) && ask(1) && ask(7) && !ask(8) && !ask(9) && ask(20));
	CHECK(iris_requested(WIDE) && !iris_install(true, true));       /* (no Live Photo getters in this model) */

	/* As it is today: a dual camera wanted that no session finds, and the dial of one lens. */
	struct camera_zoom_points in, out;
	native(true);
	CHECK(preferred() == DUAL && !emulates() && lists(DUAL, &in) == 3 && camera_zoom_plan(1, 0, DUAL, false, 3, &in, &out) && out.display[0] == 1);
	CHECK(!camera_two_plan(1, 0, DUAL, false, 3, &in, &out));

	/* With the device there CameraUI starts on the main camera, and every button from either of them leads where its label says. */
	CHECK(wide_capabilities_install(WIDE, true, device_there) && preferred() == MAIN && emulates());
	static const struct { double label; long device; double part; } buttons[3] = { { 0.5, ULTRA, 1 }, { 1, MAIN, 1 }, { 2, MAIN, 2 } };
	for (int k = 0; k < 2; k++) {
		const long on = k ? ULTRA : MAIN;
		const unsigned n = lists(on, &in);

		CHECK(n == 3 && !camera_zoom_plan(1, 0, on, false, n, &in, &out) && camera_two_plan(1, 0, on, false, n, &in, &out) == 4);
		CHECK(out.raw[3] == in.raw[2] && out.display[3] == in.display[2]);      /* (the end stays CameraUI's) */
		for (unsigned i = 0; i < 4; i++) CHECK(out.raw[i] == out.display[i] * (on == MAIN ? 1 : 2) && (!i || out.raw[i] > out.raw[i - 1]));
		for (unsigned i = 0; i < 3; i++) {
			double factor = out.raw[i];
			long to = change(on, &factor);

			/* (the service crops a camera's picture by the factor it is asked for: camera_device.c with a base of 1) */
			CHECK(out.display[i] == buttons[i].label && to == buttons[i].device && factor == buttons[i].part);
		}
		/* in between: the ultra-wide up to 1x, the main one from there on, and no jump in the field of view */
		for (double label = 0.5; label <= 5; label += 0.125) {
			double factor = label * (on == MAIN ? 1 : 2);
			long to = change(on, &factor);

			CHECK(to == (label < 1 ? ULTRA : MAIN) && factor >= 1 && factor == label * (to == MAIN ? 1 : 2));
		}
		CHECK(!camera_two_plan(0, 0, on, false, n, &in, &out) && !camera_two_plan(2, 0, on, false, n, &in, &out));
		CHECK(!camera_two_plan(1, 1, on, false, n, &in, &out) && !camera_two_plan(1, 0, on, true, n, &in, &out));
		CHECK(!camera_two_plan(1, 0, on, false, 2, &in, &out) && !camera_two_plan(1, 0, on, false, 4, &in, &out));
		CHECK(!camera_two_plan(1, 0, 7 - on, false, n, &in, &out));             /* (the other device's units) */
		for (unsigned i = 0; i < 6; i++) {
			struct camera_zoom_points odd = in;
			double *v = i < 3 ? &odd.raw[i] : &odd.display[i - 3];

			*v += 0.25;
			CHECK(!camera_two_plan(1, 0, on, false, n, &odd, &out));
		}
		in.raw[2] = NAN;
		CHECK(!camera_two_plan(1, 0, on, false, n, &in, &out));
	}
	for (long device = 8; device <= 13; ++device) CHECK(!camera_two_plan(1, 0, device, false, 3, &in, &out));
	printf("camera_wide_app: %u checks passed\n", checks);
	return 0;
}
