/* The IMX582 photo path delivers a still, never a paired movie. In 24B119
 * AVFCapture derives the session flag from the active Fig format, while
 * CameraUI makes a separate decision from its model's camera capabilities.
 * Set both before the first session. Do not alter the device-wide model. */
#ifndef HAKIOS_CAMERA_IRIS_H
#define HAKIOS_CAMERA_IRIS_H
#include "camera_live_options.h"

/* The K40's live rear camera (alioth_cam=1 cam=5 on the boot line) asks for it by itself since the phone showed it right
 * (no badge, stills opened in Photos). cam_noiris=0 leaves the answers alone, cam_noiris=1 asks for it without those two
 * words. A word given twice or with another value changes nothing. */
static bool
iris_requested(const char *args)
{
	static const char *const keys[] = { "cam_noiris=", "alioth_cam=", "cam=" };
	int value[3] = { -1, -1, -1 };
	while (*args) {
		args += strspn(args, " \t");
		size_t n = strcspn(args, " \t");
		for (unsigned k = 0; k < 3; ++k) {
			size_t l = strlen(keys[k]);
			if (n < l || memcmp(args, keys[k], l)) continue;
			if (value[k] != -1 || n != l + 1 || args[l] < '0' || args[l] > '9') return false;
			value[k] = args[l] - '0';
		}
		args += n;
	}
	return value[0] == 1 || (value[0] == -1 && value[1] == 1 && value[2] == 5);
}

static bool
camera_unsupported(id self, SEL cmd)
{
	(void)self;
	(void)cmd;
	return false;
}

/* Never change an inherited method or a getter with an unknown ABI. */
static Method
camera_boolean_getter(Class cls, const char *name)
{
	SEL sel = sel_registerName(name);
	Method m = cls ? class_getInstanceMethod(cls, sel) : NULL;
	const char *types = m ? method_getTypeEncoding(m) : NULL;
	Class parent = cls ? class_getSuperclass(cls) : NULL;
	return types && !strcmp(types, "B16@0:8") && (!parent || class_getInstanceMethod(parent, sel) != m) ? m : NULL;
}

static bool
iris_install(bool app, bool single)
{
	static const char *const names[] = {
		"isIrisSupported", "isBackLivePhotoSupported", "isFrontLivePhotoSupported", "isLivePhotoAutoModeSupported"
	};
	Method methods[sizeof(names) / sizeof(*names)];
	unsigned count = app ? sizeof(methods) / sizeof(*methods) : 1;

	if (!single) return false;
	/* Validate the whole set in this process before changing any getter.
	 * Never change an implementation belonging to a superclass. */
	for (unsigned i = 0; i < count; ++i) {
		Class cls = objc_getClass(i ? "CAMCaptureCapabilities" : "FigCaptureSourceVideoFormat");
		methods[i] = camera_boolean_getter(cls, names[i]);
		if (!methods[i]) {
			say("hakios: IMX582 noiris unchanged, no matching %s\n", names[i]);
			return false;
		}
	}
	for (unsigned i = 0; i < count; ++i) method_setImplementation(methods[i], (IMP)camera_unsupported);
	return true;
}

/* CameraUI 24B119, preferredDeviceForPosition...: a portrait depth
 * suggestion can select Pearl (9) instead of RGB (8) even for Photo.
 * This board has one RGB front module, fixed focus, no depth or front
 * lamp, and one active capture path. Preserve device discovery, native
 * switching and mirroring. In particular never force a camera present. */
static inline bool
front_capabilities_install(const char *args, bool loan_node)
{
	static const char *const names[] = {
		"isFrontPearlSupported", "isFrontTimeOfFlightSupported",
		"isFrontPortraitModeSupported", "isFrontSingleCameraPortraitModeSupported",
		"_frontPhotoModeDepthSuggestionSupported", "_frontCameraAutoFocusSupported",
		"isFrontTorchSupported", "isFrontFlashSupported",
		"isFrontRearSimultaneousVideoSupported", "isFrontSuperWideSupported",
		"isFrontSpatialOverCaptureSupported", "isFrontCinematicModeSupported"
	};
	if (!loan_node || !preview_live_front(args)) return false;
	Class cls = objc_getClass("CAMCaptureCapabilities");
	Method methods[sizeof(names) / sizeof(*names)];
	for (unsigned i = 0; i < sizeof(names) / sizeof(*names); ++i) {
		methods[i] = camera_boolean_getter(cls, names[i]);
		if (!methods[i]) {
			say("hakios: Camera: front capabilities unchanged, no matching %s\n", names[i]);
			return false;
		}
	}
	for (unsigned i = 0; i < sizeof(names) / sizeof(*names); ++i)
		method_setImplementation(methods[i], (IMP)camera_unsupported);
	say("hakios: Camera: front RGB capabilities applied, native switch and mirroring\n");
	return true;
}

/* CameraUI 24B119 finds 0.5x for two rear cameras that are no dual one
 * (+[CAMZoomControlUtilities shouldEmulateWideDualCameraZoomForMode:...],
 * 1bf721928) when the mode has both of them and has no dual wide camera.
 * Both answers come from the model, an iPhone with all three, whatever the
 * session finds. Here CMCapture disables the dual one (its streams would
 * have to run together), and the ultra-wide is there when AVFoundation has
 * it. So ask for that device, and with it say what is true of both. Without
 * it nothing changes: no camera is claimed that the session cannot open.
 * -zoomControlSupported (1bf83d9b0) is a third one: it knows dual, triple and
 * quad cameras, and with none of them CameraUI leaves the whole dial out and
 * goes back to the old slider (wide1: no 1x and no 2x either). */
static bool (*wide_device)(void);
static bool (*native_answer[3])(id, SEL);

static inline bool
wide_published(void)
{
	return wide_device && wide_device();
}

static bool
wide_dual_supported(id self, SEL cmd)
{
	return !wide_published() && native_answer[0](self, cmd);
}

static bool
wide_supported(id self, SEL cmd)
{
	return wide_published() || native_answer[1](self, cmd);
}

static bool
wide_dial_supported(id self, SEL cmd)
{
	return wide_published() || native_answer[2](self, cmd);
}

static inline bool
wide_capabilities_install(const char *args, bool loan_node, bool (*there)(void))
{
	static const char *const names[] = { "isBackWideDualSupported", "isBackSuperWideSupported", "zoomControlSupported" };
	static const IMP answers[] = { (IMP)wide_dual_supported, (IMP)wide_supported, (IMP)wide_dial_supported };
	if (!loan_node || !preview_live_wide(args)) return false;
	Class cls = objc_getClass("CAMCaptureCapabilities");
	Method methods[3];
	for (unsigned i = 0; i < 3; ++i) {
		methods[i] = camera_boolean_getter(cls, names[i]);
		if (!methods[i]) {
			say("hakios: Camera: no 0.5x, no matching %s\n", names[i]);
			return false;
		}
	}
	for (unsigned i = 0; i < 3; ++i) native_answer[i] = (bool (*)(id, SEL))method_getImplementation(methods[i]);
	wide_device = there;
	for (unsigned i = 0; i < 3; ++i) method_setImplementation(methods[i], answers[i]);
	say("hakios: Camera: two rear cameras, the ultra-wide when AVFoundation has it\n");
	return true;
}

#ifdef __APPLE__
#include <sys/stat.h>
#include <sys/sysctl.h>
#include "../../../include/board/camera_map.h"
#include <dlfcn.h>

/* Asked once, when CameraUI first wants to know: by then it is about to
 * look for its cameras in the same way. */
static bool
wide_in_avfoundation(void)
{
	static int known;       /* 1: there, 2: not */
	int is = __atomic_load_n(&known, __ATOMIC_ACQUIRE);

	if (!is) {
		Class cls = objc_getClass("AVCaptureDevice");
		SEL sel = sel_registerName("defaultDeviceWithDeviceType:mediaType:position:");
		const id *type = dlsym(RTLD_DEFAULT, "AVCaptureDeviceTypeBuiltInUltraWideCamera");
		const id *video = dlsym(RTLD_DEFAULT, "AVMediaTypeVideo");
		id device = cls && type && video && class_getClassMethod(cls, sel) ?
		    ((id (*)(id, SEL, id, id, long))objc_msgSend)((id)cls, sel, *type, *video, 1 /* back */) : NULL;

		is = device ? 1 : 2;
		if (!__atomic_exchange_n(&known, is, __ATOMIC_ACQ_REL))
			say("hakios: Camera: the ultra-wide is %s\n", device ? "there: 0.5x" : "not among AVFoundation's cameras: no 0.5x");
	}
	return is == 1;
}

static void
camera_capabilities_install(bool app)
{
	char args[2048] = "";
	size_t size = sizeof(args) - 1;
	struct stat st;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0)) return;
	bool no_iris = iris_requested(args);
	if (!no_iris && !(app && (preview_live_front(args) || preview_live_wide(args)))) return;
	/* Same live node test as the vendor factory, before it opens the sensor. */
	bool single = stat(HAKIOS_CAMERA_DEVICE, &st) == 0 && S_ISCHR(st.st_mode) &&
	    st.st_uid == HAKIOS_CAMERA_LOAN_UID && (st.st_mode & 0777) == 0600;
	if (app) {
		front_capabilities_install(args, single);
		wide_capabilities_install(args, single, wide_in_avfoundation);
	}
	if (!no_iris) return;
	bool set = iris_install(app, single);
	say("hakios: IMX582 noiris app=%d single=%d format=%d modes=%d\n", app, single, set, set && app);
}
#endif
#endif
