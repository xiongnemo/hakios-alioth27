/* 24B119 CameraUI uses separate front RGB and Pearl answers. The rear
 * camera and the system's mirror preference must not change with either. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "%s:%d %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
#define LIVE "alioth_cam=1 cam=5 alioth_cam_nom=1 "
#define FRONT LIVE "cam_front=1"

typedef void *id;
typedef const char *Class, *SEL;
typedef void (*IMP)(void);
typedef struct method { Class cls; SEL name; const char *type; IMP fn; } *Method;

static bool supported(id obj, SEL cmd) { (void)obj; (void)cmd; return true; }
#define CAP(key) { "CAMCaptureCapabilities", key, "B16@0:8", (IMP)supported }
static struct method answers[] = {
	CAP("isFrontPearlSupported"), CAP("isFrontTimeOfFlightSupported"),
	CAP("isFrontPortraitModeSupported"), CAP("isFrontSingleCameraPortraitModeSupported"),
	CAP("_frontPhotoModeDepthSuggestionSupported"), CAP("_frontCameraAutoFocusSupported"),
	CAP("isFrontTorchSupported"), CAP("isFrontFlashSupported"),
	CAP("isFrontRearSimultaneousVideoSupported"), CAP("isFrontSuperWideSupported"),
	CAP("isFrontSpatialOverCaptureSupported"), CAP("isFrontCinematicModeSupported"),
	CAP("isFrontCameraSupported"), CAP("isMirroredFrontCapturesSupported"),
	CAP("isBackCameraSupported"), CAP("isBackTorchSupported"), CAP("isBackFlashSupported"),
	CAP("isBackLivePhotoSupported"), CAP("isFrontLivePhotoSupported"), CAP("isLivePhotoAutoModeSupported"),
	{ "FigCaptureSourceVideoFormat", "isIrisSupported", "B16@0:8", (IMP)supported }
};
#undef CAP
static bool inherited;
static Class objc_getClass(const char *name) { return name; }
static Class class_getSuperclass(Class c) { return inherited ? c : NULL; }
static SEL sel_registerName(const char *name) { return name; }
static Method class_getInstanceMethod(Class c, SEL sel)
{
	for (size_t i = 0; i < sizeof(answers) / sizeof(*answers); ++i)
		if (c && !strcmp(c, answers[i].cls) && !strcmp(sel, answers[i].name)) return &answers[i];
	return NULL;
}
static const char *method_getTypeEncoding(Method m) { return m->type; }
static IMP method_getImplementation(Method m) { return m->fn; }
static void method_setImplementation(Method m, IMP f) { m->fn = f; }
static void say(const char *format, ...) { (void)format; }
#include "../components/camera/src/camera_iris.h"
#include "../components/camera/src/camera_zoom.h"

static void run(const char *args, bool node, bool limit)
{
	for (size_t i = 0; i < sizeof(answers) / sizeof(*answers); ++i) answers[i].fn = (IMP)supported;
	CHECK(front_capabilities_install(args, node) == limit);
	if (iris_requested(args)) iris_install(true, node);
	for (unsigned i = 0; i < 17; ++i) {
		Method m = answers + i;
		CHECK(((bool (*)(id, SEL))m->fn)(m, m->name) == (i >= 12 || !limit));
	}
	CHECK((answers[18].fn == (IMP)supported) == (!node || inherited || !iris_requested(args)));
}

int main(void)
{
	run(FRONT, true, true);
	run(FRONT " cam_noiris=0", true, true);
	run(LIVE, true, false);
	run(LIVE "cam_front=0", true, false);
	run(LIVE "xcam_front=1", true, false);
	run(FRONT " cam_front=1", true, false);
	run(FRONT " cam_lens=1", true, false);
	run(FRONT " cam_fake=1", true, false);
	run("cam_front=1", true, false);
	run(FRONT, false, false);
	inherited = true;
	run(FRONT, true, false);
	inherited = false;
	answers[11].type = "q16@0:8";
	run(FRONT, true, false);
	answers[11].type = NULL;
	run(FRONT, true, false);

	struct camera_zoom_points in = {{1,5}, {1,5}}, out = {{0}, {0}};
	for (int d = 8; d <= 13; ++d) CHECK(!camera_zoom_plan(1, 0, d, false, 2, &in, &out));
	CHECK(!camera_zoom_plan(1, 0, 1, false, 2, &in, &out));
	CHECK(camera_zoom_plan(1, 0, 2, false, 2, &in, &out));
	printf("camera_front_app: %u checks passed\n", checks);
	return 0;
}
