/* Reuse the host CameraUI method table and log sink. Keep the device boot
 * argument reader out of this process while exercising the iOS 27 callback. */
#include "../components/camera/src/camera_photo.h"

typedef const void *CFTypeRef;
typedef const struct info { CFTypeRef finished; } *CFDictionaryRef;
typedef const struct error { long code; CFDictionaryRef info; } *CFErrorRef;
static const bool yes = true, no = false;
static unsigned releases;
#define CFSTR(s) (s)
#define kCFBooleanTrue (&yes)
static long CFErrorGetCode(CFErrorRef e) { return e->code; }
static CFDictionaryRef CFErrorCopyUserInfo(CFErrorRef e) { return e->info; }
static CFTypeRef CFDictionaryGetValue(CFDictionaryRef d, const char *key)
{
	return !strcmp(key, "AVErrorRecordingSuccessfullyFinishedKey") ? d->finished : NULL;
}
static bool CFEqual(CFTypeRef a, CFTypeRef b) { return a == b; }
static void CFRelease(CFTypeRef info) { if (info) releases++; }

typedef const struct list { long count; const void *v[6]; } *CFArrayRef;
static long CFArrayGetCount(CFArrayRef a) { return a->count; }
static const void *CFArrayGetValueAtIndex(CFArrayRef a, long i) { return a->v[i]; }
#define class_getClassMethod(c, s) class_getInstanceMethod(c, s)

#define HAKIOS_IOS27 1
#define main camera_photo_test_main
#include "camera_photo_test.c"
#undef main

static unsigned forwarded;
static int output, url, connections;
static id expected_error;
static void
native_finished(id self, SEL cmd, id sink, id location, id sources, id error)
{
	CHECK(self == &controller && cmd == controller.methods[0].sel);
	CHECK(sink == &output && location == &url && sources == &connections && error == expected_error);
	forwarded++;
}

static void
finish(struct error *error, const char *expected)
{
	Method m = controller.methods;
	unsigned calls = forwarded, logs = lines, freed = releases;
	expected_error = error;
	((video_finish_fn)m->fn)(&controller, m->sel, &output, &url, &connections, error);
	CHECK(forwarded == calls + 1 && lines == logs + 1);
	CHECK(!strcmp(line, expected));
	CHECK(releases == freed + (error && error->info));
}

#include "../components/camera/src/camera_video.h"

/* vid2 had 14 more inputs in the log after the camera went idle. They were
 * the movie's: the coordinator lets nothing else through. Play what the
 * compressor is given, in order, with the graph stopped 2 s after the end of
 * the recording while all of it still waits: every picture before the marker
 * is encoded, and of any behind it only the last 100 ms. */
static void
drain_test(void)
{
	const uint64_t stop = UINT64_C(400000000000), end = stop - UINT64_C(2000000000);
	for (unsigned hz = 15; hz <= 30; hz += 15) {
		const uint64_t frame = UINT64_C(1000000000) / hz;
		uint64_t ended = 0;
		unsigned recorded = 0, after = 0;
		CHECK(video_marker("Start") < 0);
		for (int i = 13; i >= 0; --i)
			recorded += !video_backlog(stop, ended, end - i * frame, 1920, 1080, 0x34323076, 1);
		CHECK(recorded == 14);
		if (video_marker("Stop") > 0) ended = end;
		for (uint64_t pts = end + frame; pts <= stop; pts += frame)
			after += !video_backlog(stop, ended, pts, 1920, 1080, 0x34323076, 1);
		CHECK(after && after * 900 < 10000);
	}
	CHECK(video_marker("Terminate") > 0 && video_marker("Resume") < 0);
	CHECK(!video_marker("Flush") && !video_marker("Pause") && !video_marker("Prewarm") && !video_marker("StreamForcedOff") && !video_marker(""));
	const uint64_t pts = stop - UINT64_C(900000000);
	CHECK(video_backlog(stop, end, pts, 1280, 720, 0x34323076, 1));
	CHECK(!video_backlog(stop, 0, pts, 1280, 720, 0x34323076, 1));
	CHECK(!video_backlog(stop, pts, pts, 1280, 720, 0x34323076, 1));
	CHECK(!video_backlog(stop, end, stop - UINT64_C(100000000), 1920, 1080, 0x34323076, 1));
	CHECK(!video_backlog(stop, end, stop + 1, 1920, 1080, 0x34323076, 1));
	CHECK(!video_backlog(0, end, pts, 1920, 1080, 0x34323076, 1));
	CHECK(!video_backlog(stop, end, 0, 1920, 1080, 0x34323076, 1));
	CHECK(!video_backlog(stop, 1, 100, 1920, 1080, 0x34323076, 1));
	CHECK(!video_backlog(stop, end, pts, 1920, 1080, 0x34323066, 1));
	CHECK(!video_backlog(stop, end, pts, 3840, 2160, 0x34323076, 1));
	CHECK(!video_backlog(stop, end, pts, 1920, 1080, 0x34323076, 0));
	CHECK(!video_backlog(stop, end, pts, 1920, 1080, 0x34323076, 2));
}

static unsigned picked;
static id
native_pick(id self, SEL cmd, id list, long behavior)
{
	CHECK(self == &controller && cmd == controller.methods[0].sel);
	++picked;
	return list ? (id)((CFArrayRef)list)->v[behavior] : NULL;
}

/* The codec's choice is said, and changed only when asked. */
static void
pick_test(void)
{
	static const struct list both = { 2, { "avc1", "hvc1" } }, many = { 6, { "a", "b", "c", "d", "e", "f" } }, none = { 0, { NULL } },
	    large = { 2, { "jpeg", "hvc1" } };
	controller = (struct owner){ "CAMCaptureEncodingUtilities", 1, {
		{ "selectVideoCodecFromAvailableCodecs:withBehavior:", "@32@0:8@16i24", (IMP)native_pick }
	} };
	Method m = controller.methods;
	video_pick_install(false);
	CHECK(m->fn == (IMP)native_pick);
	m->abi = "@32@0:8@16q24";
	video_pick_install(false);
	video_pick_install(true);
	CHECK(m->fn == (IMP)video_pick && !video_avc);
	CHECK(!strcmp(line, "hakios: video app codec armed=1 avc=0\n"));
	CHECK(video_pick(&controller, m->sel, (id)&both, 1) == (id)both.v[1] && picked == 1);
	CHECK(!strcmp(line, "hakios: video app codec wanted=1->1 list=avc1,hvc1 of 2 chosen=hvc1\n"));
	CHECK(video_pick(&controller, m->sel, (id)&many, 5) == (id)many.v[5]);
	CHECK(!strcmp(line, "hakios: video app codec wanted=5->5 list=a,b,c,d of 6 chosen=f\n"));
	CHECK(video_pick(&controller, m->sel, (id)&none, 0) == NULL && video_pick(&controller, m->sel, NULL, 0) == NULL);
	CHECK(!strcmp(line, "hakios: video app codec wanted=0->0 list=- of 0 chosen=-\n"));
	/* H.264 in HEVC's place, and only where the list has it: a large movie's has not. ProRes stays what was asked for. */
	video_avc = true;
	CHECK(video_pick(&controller, m->sel, (id)&both, 1) == (id)both.v[0]);
	CHECK(!strcmp(line, "hakios: video app codec wanted=1->0 list=avc1,hvc1 of 2 chosen=avc1\n"));
	CHECK(video_pick(&controller, m->sel, (id)&both, 0) == (id)both.v[0]);
	CHECK(video_pick(&controller, m->sel, (id)&large, 1) == (id)large.v[1]);
	CHECK(!strcmp(line, "hakios: video app codec wanted=1->1 list=jpeg,hvc1 of 2 chosen=hvc1\n"));
	CHECK(video_pick(&controller, m->sel, (id)&many, 2) == (id)many.v[2] && video_pick(&controller, m->sel, NULL, 1) == NULL);
}

int main(void)
{
	pick_test();
	drain_test();
	CHECK(video_trace_option("cam_photo_trace=0 cam_video_trace=1"));
	CHECK(!video_trace_option("cam_video_trace=1 cam_video_trace=0"));
	struct video_window w = {0}, done;
	for (unsigned i = 0; i < 15; ++i) {
		uint64_t stamp = 1 + i * UINT64_C(66666667);
		CHECK(!video_update(&w, &done, stamp, VIDEO_PRIMARY, 1920, 1080, 1, false, stamp, 1));
		CHECK(!video_update(&w, &done, stamp, VIDEO_ENCODE, 1920, 1080, 1, false, stamp, 1));
		CHECK(!video_update(&w, &done, stamp, VIDEO_FILE, 1920, 1080, 2, false, stamp, 1));
	}
	CHECK(!video_update(&w, &done, 999999998, VIDEO_FILE, 1920, 1080, 2, false, w.path[VIDEO_FILE].last, 1));
	CHECK(!video_update(&w, &done, 999999999, VIDEO_ENCODE, 0, 0, 0, false, 0, 0));
	CHECK(video_update(&w, &done, 1000000001, VIDEO_PRIMARY, 1504, 1128, 3, true, 1, 1));
	CHECK(done.path[VIDEO_FILE].frames == 16 && done.path[VIDEO_FILE].repeated == 1);
	CHECK(done.path[VIDEO_ENCODE].drops == 1 && done.path[VIDEO_ENCODE].frames == 15);
	CHECK(video_period_ms(done.path) > 66 && video_period_ms(done.path) < 67);
	CHECK(w.path[0].gpu == 1 && !w.path[1].frames);
	video_app_install();
	CHECK(!video_original_finish);
	controller = (struct owner){ "CAMCaptureMovieFileOutput", 1, {
		{ "captureOutput:didFinishRecordingToOutputFileAtURL:fromConnections:error:",
		    "v40@0:8@16@24@32", (IMP)native_finished }
	} };
	video_app_install();
	CHECK(!video_original_finish && controller.methods[0].fn == (IMP)native_finished);
	controller.methods[0].abi = "v48@0:8@16@24@32@40";
	inherited = true;
	video_app_install();
	CHECK(!video_original_finish && controller.methods[0].fn == (IMP)native_finished);
	inherited = false;
	video_app_install();
	video_app_install();
	CHECK(video_original_finish == native_finished && controller.methods[0].fn == (IMP)video_finished);

	struct info absent = { NULL }, failed_info = { &no }, completed = { &yes };
	finish(NULL, "hakios: video app stage=closed ok=1 error=0\n");
	finish(&(struct error){ -20, NULL }, "hakios: video app stage=closed ok=0 error=-20\n");
	finish(&(struct error){ -21, &absent }, "hakios: video app stage=closed ok=0 error=-21\n");
	finish(&(struct error){ -22, &failed_info }, "hakios: video app stage=closed ok=0 error=-22\n");
	finish(&(struct error){ -23, &completed }, "hakios: video app stage=closed ok=1 error=-23\n");
	printf("camera_video_app: %u checks passed\n", checks);
	return 0;
}
