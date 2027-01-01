#include "camera_photo.h"

/* 24B119 delivers a capture result to the persistence controller, then
 * notifies it on the main queue with a local result wrapping that same
 * capture. A further message to the viewfinder delegate is conditional.
 * Keep the early capture notification only for the optional total. */
static IMP photo_original[3];
static Class photo_capture_class, photo_local_class;
static SEL photo_error_sel, photo_result_sel;

static id
photo_get(id object, SEL selector)
{
	return ((id (*)(id, SEL))objc_msgSend)(object, selector);
}

static void
photo_begin(id self, SEL cmd, id request)
{
	photo_mark(PHOTO_BEGIN, (uintptr_t)request, clock_gettime_nsec_np(CLOCK_MONOTONIC));
	((void (*)(id, SEL, id))photo_original[0])(self, cmd, request);
}

typedef void (*photo_result_fn)(id, SEL, id, id);
static void
photo_captured(id self, SEL cmd, id request, id result)
{
	uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC);
	bool ok = result && object_getClass(result) == photo_capture_class && !photo_get(result, photo_error_sel);
	struct photo_time t = photo_record(ok ? PHOTO_CAPTURED : PHOTO_CANCEL, (uintptr_t)request, now,
	    ok ? (uintptr_t)result : 0);
	if (t.number) say("hakios: photo app=%u stage=capture ok=%d\n", t.number, ok);
	((photo_result_fn)photo_original[1])(self, cmd, request, result);
}

static void
photo_local(id self, SEL cmd, id request, id result)
{
	uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC);
	if (result && object_getClass(result) == photo_local_class) {
		id capture = photo_get(result, photo_result_sel);
		struct photo_time t = photo_record(PHOTO_LOCAL, (uintptr_t)request, now, (uintptr_t)capture);
		if (t.number) {
			char total[48] = "";
			if (t.start) snprintf(total, sizeof(total), " total_ms=%.1f", photo_ms(now, t.start));
			say("hakios: photo app=%u stage=saved ms=%.1f from=capture%s local=1 ok=%d\n",
			    t.number, photo_ms(now, t.middle), total, !photo_get(result, photo_error_sel));
		}
	}
	((photo_result_fn)photo_original[2])(self, cmd, request, result);
}

static Method
photo_method(Class cls, SEL sel, const char *types)
{
	Method m = cls ? class_getInstanceMethod(cls, sel) : NULL;
	const char *abi = m ? method_getTypeEncoding(m) : NULL;
	if (!abi || strcmp(abi, types) || m == class_getInstanceMethod(class_getSuperclass(cls), sel)) return NULL;
	return m;
}

static void
photo_app_install(void)
{
	Class cls = objc_getClass("CAMPersistenceController");
	Method captured = photo_method(cls, sel_registerName("stillImageRequest:didCompleteStillImageCaptureWithResult:"),
	    "v32@0:8@16@24");
	Method local = photo_method(cls,
	    sel_registerName("_notifyDelegateOfCompletedStillImageLocalPersistenceForRequest:withResult:"),
	    "v32@0:8@16@24");
	photo_capture_class = objc_getClass("CAMStillImageCaptureResult");
	photo_local_class = objc_getClass("CAMStillImageLocalPersistenceResult");
	photo_error_sel = sel_registerName("error");
	photo_result_sel = sel_registerName("captureResult");
	if (!captured || !local || !photo_method(photo_capture_class, photo_error_sel, "@16@0:8") ||
	    !photo_method(photo_local_class, photo_error_sel, "@16@0:8") ||
	    !photo_method(photo_local_class, photo_result_sel, "@16@0:8")) {
		say("hakios: photo local persistence timing unavailable\n");
		return;
	}
	Method begin = photo_method(objc_getClass("CUCaptureController"),
	    sel_registerName("stillImageRequestDidBeginCaptureBeforeResolvingSettings:"), "v24@0:8@16");
	photo_original[1] = method_getImplementation(captured);
	photo_original[2] = method_getImplementation(local);
	method_setImplementation(local, (IMP)photo_local);
	method_setImplementation(captured, (IMP)photo_captured);
	if (begin) {
		photo_original[0] = method_getImplementation(begin);
		method_setImplementation(begin, (IMP)photo_begin);
	}
	say("hakios: photo local persistence timing armed begin=%d\n", begin != NULL);
}
