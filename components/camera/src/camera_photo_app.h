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

/* The file type AVFoundation reports for the finished photograph, which is
 * also where CameraUI takes the file's name from ("public.jpeg"). */
static const char *
photo_type(id result, char out[32])
{
	SEL photo_sel = sel_registerName("capturePhoto"), type_sel = sel_registerName("processedFileType");
	Method m = class_getInstanceMethod(object_getClass(result), photo_sel);
	const char *abi = m ? method_getTypeEncoding(m) : NULL;
	id photo = abi && !strcmp(abi, "@16@0:8") ? photo_get(result, photo_sel) : NULL;
	m = photo ? class_getInstanceMethod(object_getClass(photo), type_sel) : NULL;
	abi = m ? method_getTypeEncoding(m) : NULL;
	id type = abi && !strcmp(abi, "@16@0:8") ? photo_get(photo, type_sel) : NULL;
	return type && CFStringGetCString((CFStringRef)type, out, 32, kCFStringEncodingUTF8) ? out : "-";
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
	char type[32];
	if (t.number)
		say("hakios: photo app=%u stage=capture ok=%d type=%s\n", t.number, ok, ok ? photo_type(result, type) : "-");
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

/* 24B119 CameraUI asks this getter for every photograph, and while it sets
 * up the session: 0 is JPEG, 1 HEVC, 2 RAW. It answers 0 by itself when
 * Settings > Camera > Formats says Most Compatible. Give the same answer
 * and leave the user's choice as it is: the capture service then makes a
 * JPEG with Apple's own encoder, and the file's type comes from the
 * finished photograph, not from here. Movies have a getter of their own. */
typedef long (*photo_codec_fn)(id, SEL);
static photo_codec_fn photo_original_codec;

static long
photo_codec(id self, SEL cmd)
{
	static bool said;
	long behavior = photo_original_codec(self, cmd);
	if (behavior != 1) return behavior;
	if (!__atomic_exchange_n(&said, true, __ATOMIC_RELAXED))
		say("hakios: photo app jpeg behavior=1->0\n");
	return 0;
}

static void
photo_jpeg_install(void)
{
	if (photo_original_codec) return;
	Method m = photo_method(objc_getClass("CAMUserPreferences"), sel_registerName("photoEncodingBehavior"), "q16@0:8");
	if (!m || !(photo_original_codec = (photo_codec_fn)method_getImplementation(m))) {
		say("hakios: photo app jpeg preference unavailable\n");
		return;
	}
	method_setImplementation(m, (IMP)photo_codec);
	say("hakios: photo app jpeg armed=1\n");
}

#ifdef HAKIOS_IOS27
/* 24B119 CameraUI. For ordinary 720p30 and 1080p30 movies only,
 * ask the native codec chooser for the same preference as Most
 * Compatible. It still checks the available codecs before choosing.
 * Leave the user's saved preferences and photo encoding alone. */
typedef long (*video_choice_fn)(id, SEL, long, long, long, bool, bool);
static video_choice_fn video_original_choice;

static long
video_choose(id self, SEL cmd, long config, long mode, long pro, bool external, bool pair)
{
	static unsigned logged;
	long behavior = video_original_choice(self, cmd, config, mode, pro, external, pair);
	if (mode != 1 || (config != 6 && config != 7) || pro || external || pair) return behavior;
	long preference = behavior == 1 ? 0 : behavior;
	unsigned bit = 1u << config;
	if (!(__atomic_fetch_or(&logged, bit, __ATOMIC_RELAXED) & bit))
		say("hakios: video app avc mode=%ld config=%ld behavior=%ld->%ld\n",
		    mode, config, behavior, preference);
	return preference;
}

static void
video_avc_install(void)
{
	if (video_original_choice) return;
	Method m = photo_method(objc_getClass("CAMUserPreferences"), sel_registerName(
	    "videoEncodingBehaviorForConfiguration:mode:desiredProResVideoMode:outputToExternalStorage:"
	    "frontRearSimultaneousVideoEnabled:"), "q48@0:8q16q24q32B40B44");
	if (!m || !(video_original_choice = (video_choice_fn)method_getImplementation(m))) {
		say("hakios: video app avc preference unavailable\n");
		return;
	}
	method_setImplementation(m, (IMP)video_choose);
	say("hakios: video app avc armed=1\n");
}

/* 24B119 CameraUI: the start of a recording asks this class method for the
 * codec: the wanted one if the movie output's list has it, else the list's
 * first. Say what it was given and what it chose; change nothing. */
typedef id (*video_pick_fn)(id, SEL, id, long);
static video_pick_fn video_original_pick;

static const char *
video_codec_name(id codec, char out[24])
{
	return codec && CFStringGetCString((CFStringRef)codec, out, 24, kCFStringEncodingUTF8) ? out : "-";
}

static id
video_pick(id self, SEL cmd, id available, long behavior)
{
	id chosen = video_original_pick(self, cmd, available, behavior);
	char list[96] = "", name[24];
	long count = available ? CFArrayGetCount((CFArrayRef)available) : 0;
	for (long i = 0; i < count && i < 4; ++i) {
		size_t used = strlen(list);
		snprintf(list + used, sizeof(list) - used, "%s%s", i ? "," : "",
		    video_codec_name((id)CFArrayGetValueAtIndex((CFArrayRef)available, i), name));
	}
	say("hakios: video app codec wanted=%ld list=%s of %ld chosen=%s\n", behavior, *list ? list : "-", count,
	    video_codec_name(chosen, name));
	return chosen;
}

static void
video_pick_install(void)
{
	if (video_original_pick) return;
	Method m = class_getClassMethod(objc_getClass("CAMCaptureEncodingUtilities"),
	    sel_registerName("selectVideoCodecFromAvailableCodecs:withBehavior:"));
	const char *abi = m ? method_getTypeEncoding(m) : NULL;
	if (!abi || strcmp(abi, "@32@0:8@16q24") || !(video_original_pick = (video_pick_fn)method_getImplementation(m))) {
		say("hakios: video app codec choice unavailable\n");
		return;
	}
	method_setImplementation(m, (IMP)video_pick);
}

/* 24B119: CAMCaptureMovieFileOutput forwards this final notification
 * to its wrapped delegate. Observe just the outer call, once per file.
 * A completed movie can carry a warning. This says nothing about Photos. */
typedef void (*video_finish_fn)(id, SEL, id, id, id, id);
static video_finish_fn video_original_finish;

static void
video_finished(id self, SEL cmd, id output, id url, id connections, id error)
{
	long code = 0;
	bool ok = !error;
	if (error) {
		code = CFErrorGetCode((CFErrorRef)error);
		CFDictionaryRef info = CFErrorCopyUserInfo((CFErrorRef)error);
		if (info) {
			CFTypeRef finished = CFDictionaryGetValue(info, CFSTR("AVErrorRecordingSuccessfullyFinishedKey"));
			ok = finished && CFEqual(finished, kCFBooleanTrue);
			CFRelease(info);
		}
	}
	video_original_finish(self, cmd, output, url, connections, error);
	say("hakios: video app stage=closed ok=%d error=%ld\n", ok, code);
}

static void
video_app_install(void)
{
	if (video_original_finish) return;
	Method finish = photo_method(objc_getClass("CAMCaptureMovieFileOutput"),
	    sel_registerName("captureOutput:didFinishRecordingToOutputFileAtURL:fromConnections:error:"),
	    "v48@0:8@16@24@32@40");
	if (!finish || !(video_original_finish = (video_finish_fn)method_getImplementation(finish))) {
		say("hakios: video app movie completion unavailable\n");
		return;
	}
	method_setImplementation(finish, (IMP)video_finished);
}
#endif
