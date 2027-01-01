#include "camera_photo.h"

/* Local persistence is a CameraUI callback. The service's picture
 * delivery and encoder completion say nothing about a successful save.
 * Time the same request, with no UUID, photo or response inspection. */
static IMP photo_original[3];

static void
photo_begin(id self, SEL cmd, id request)
{
	photo_mark(PHOTO_BEGIN, (uintptr_t)request, clock_gettime_nsec_np(CLOCK_MONOTONIC));
	((void (*)(id, SEL, id))photo_original[0])(self, cmd, request);
}

typedef void (*photo_result_fn)(id, SEL, id, id, id);
static void
photo_captured(id self, SEL cmd, id request, id response, id error)
{
	photo_mark(response && !error ? PHOTO_CAPTURED : PHOTO_CANCEL, (uintptr_t)request,
	    clock_gettime_nsec_np(CLOCK_MONOTONIC));
	((photo_result_fn)photo_original[1])(self, cmd, request, response, error);
}

static void
photo_local(id self, SEL cmd, id request, id response, id error)
{
	uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC);
	struct photo_time t = photo_mark(PHOTO_LOCAL, (uintptr_t)request, now);
	if (t.number)
		say("hakios: photo app=%u stage=saved ms=%.1f from=%s total_ms=%.1f local=1 ok=%d\n",
		    t.number, photo_ms(now, t.middle ? t.middle : t.start), t.middle ? "capture" : "begin",
		    photo_ms(now, t.start), response != NULL && error == NULL);
	((photo_result_fn)photo_original[2])(self, cmd, request, response, error);
}

static void
photo_app_install(void)
{
	static const char *const names[] = {
		"stillImageRequestDidBeginCaptureBeforeResolvingSettings:",
		"stillImageRequestDidCompleteStillImageCapture:withResponse:error:",
		"stillImageRequestDidCompleteStillImageLocalPersistence:withResponse:error:"
	};
	static const IMP hooks[] = { (IMP)photo_begin, (IMP)photo_captured, (IMP)photo_local };
	Class cls = objc_getClass("CAMViewfinderViewController");
	Method methods[3];
	for (unsigned i = 0; i < 3; i++) {
		SEL sel = sel_registerName(names[i]);
		Method m = cls ? class_getInstanceMethod(cls, sel) : NULL;
		const char *abi = m ? method_getTypeEncoding(m) : NULL;
		if (!abi || strcmp(abi, i ? "v40@0:8@16@24@32" : "v24@0:8@16") ||
		    m == class_getInstanceMethod(class_getSuperclass(cls), sel)) {
			say("hakios: photo local persistence timing unavailable\n");
			return;
		}
		methods[i] = m;
		photo_original[i] = method_getImplementation(m);
	}
	for (unsigned i = 0; i < 3; i++) method_setImplementation(methods[i], hooks[i]);
}
