/* Replay only callback boundaries. No images, device inputs or framework needed. */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>

static unsigned checks, lines, renders, passes, begins, results, node_reads;
static char line[192];
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); exit(1); } } while (0)
static void
say(const char *format, ...)
{
	va_list ap;
	va_start(ap, format);
	vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	lines++;
}

typedef void *id;
typedef const char *SEL;
typedef void (*IMP)(void);
typedef struct method { SEL sel; const char *abi; IMP fn; } *Method;
typedef struct owner { const char *name; unsigned count; struct method methods[3]; } *Class;
static void render(id a, SEL b, void *c, id d) { (void)a; (void)b; (void)c; (void)d; renders++; }
static void gnr_render(id a, SEL b, void *c, id d) { (void)a; (void)b; (void)c; (void)d; passes++; }
static void begin(id a, SEL b, id c) { (void)a; (void)b; (void)c; begins++; }
static void result(id a, SEL b, id c, id d, id e) { (void)a; (void)b; (void)c; (void)d; (void)e; results++; }
static struct owner encoder = { "BWPhotoEncoderNode", 1, {
	{ "renderSampleBuffer:forInput:", "v@:^{}@", (IMP)render }
} }, view = { "CAMViewfinderViewController", 3, {
	{ "stillImageRequestDidBeginCaptureBeforeResolvingSettings:", "v24@0:8@16", (IMP)begin },
	{ "stillImageRequestDidCompleteStillImageCapture:withResponse:error:", "v40@0:8@16@24@32", (IMP)result },
	{ "stillImageRequestDidCompleteStillImageLocalPersistence:withResponse:error:", "v40@0:8@16@24@32", (IMP)result }
} };
static bool inherited;
static Class objc_getClass(const char *s) { return !strcmp(s, encoder.name) ? &encoder : !strcmp(s, view.name) ? &view : NULL; }
static Class class_getSuperclass(Class c) { return inherited ? c : NULL; }
static Class object_getClass(id object) { return object; }
static id graph_object(id object, const char *getter) { CHECK(!strcmp(getter, "node")); node_reads++; return object; }
static SEL sel_registerName(const char *name) { return name; }
static Method class_getInstanceMethod(Class c, SEL s)
{
	for (unsigned i = 0; c && i < c->count; i++)
		if (!strcmp(s, c->methods[i].sel)) return &c->methods[i];
	return NULL;
}
static const char *method_getTypeEncoding(Method m) { return m->abi; }
static bool types_are(Method m, const char *abi) { return m && !strcmp(abi, m->abi); }
static IMP method_getImplementation(Method m) { return m->fn; }
static void method_setImplementation(Method m, IMP fn) { m->fn = fn; }
typedef struct { int64_t value; int32_t scale, epoch; } CMTime;
#define CMTIME_IS_NUMERIC(t) ((t).scale > 0)
#define kCMTimeRoundingMethod_Default 1
static CMTime CMTimeConvertScale(CMTime t, int scale, int round)
{
	CHECK(round == 1);
	return (CMTime){ t.value * scale / t.scale, scale, t.epoch };
}
static CMTime CMSampleBufferGetPresentationTimeStamp(void *sample) { return *(CMTime *)sample; }
static uint64_t now_ns;
#define clock_gettime_nsec_np(which) now_ns
#define AT(ms) (now_ns = (ms) * UINT64_C(1000000))

#include "../components/camera/src/camera_photo_capture.h"
#include "../components/camera/src/camera_photo_app.h"

int main(void)
{
	const char *off[] = { "", "cam=5", "cam_photo_trace=0", "cam_photo_trace=2", "xcam_photo_trace=1",
	    "cam_photo_trace=11", "cam_photo_trace=1 cam_photo_trace=1", "cam_photo_trace cam_photo_trace=1",
	    "cam_photo_trace=1 cam_photo_trace=0", "cam_photo_trace=1x" };
	for (unsigned i = 0; i < sizeof(off) / sizeof(*off); i++) CHECK(!photo_trace_option(off[i]));
	CHECK(photo_trace_option("cam=5\tcam_photo_trace=1 cam_zoom=1"));
	inherited = true;
	photo_encoder_install();
	photo_app_install();
	CHECK(!photo_encoder && view.methods[0].fn == (IMP)begin);
	inherited = false;
	encoder.methods[0].abi = "v@:@";
	photo_encoder_install();
	CHECK(!photo_encoder && encoder.methods[0].fn == (IMP)render);
	encoder.methods[0].abi = "v@:^{}@";
	view.methods[2].abi = "v24@0:8@16";
	photo_app_install();
	CHECK(view.methods[0].fn == (IMP)begin && view.methods[1].fn == (IMP)result);
	view.methods[2].abi = "v40@0:8@16@24@32";
	photo_encoder_install();
	photo_app_install();
	CHECK(photo_encoder == &encoder && encoder.methods[0].fn == (IMP)photo_render);
	CHECK(view.methods[0].fn == (IMP)photo_begin && view.methods[2].fn == (IMP)photo_local);
	lines = 0;

	CMTime a = { 1, 2, 0 }, rescaled = { 500, 1000, 0 }, b = { 2, 3, 0 }, other = { 1, 3, 0 };
	AT(700);
	hakios_photo_given((CMTime){ 0, 0, 0 }, 1);
	hakios_photo_given((CMTime){ 1, 2, 1 }, 1);
	hakios_photo_given(a, now_ns + 1);
	photo_emit(&encoder, &a);
	CHECK(!lines && !node_reads);
	hakios_photo_given(a, 4000000);
	CHECK(lines == 1 && !strcmp(line, "hakios: photo service=1 stage=given ms=696.0 from=request\n"));
	AT(710);
	photo_gnr(NULL, NULL, &other, NULL);
	photo_gnr(NULL, NULL, &rescaled, NULL);
	photo_gnr(NULL, NULL, &a, NULL);
	CHECK(lines == 2 && passes == 3 &&
	    !strcmp(line, "hakios: photo service=1 stage=noise-reduction ms=10.0 from=given bypass=1\n"));
	AT(715);
	photo_render(NULL, NULL, &a, NULL);
	AT(720);
	photo_render(NULL, NULL, &a, NULL);
	photo_emit(&view, &a);
	photo_emit(&encoder, &b);
	CHECK(lines == 2 && renders == 2);
	hakios_photo_given(b, now_ns - 1000);
	photo_render(NULL, NULL, &b, NULL);
	AT(800);
	photo_emit(&encoder, &b);
	CHECK(lines == 4 && strstr(line, "service=2 stage=encode ms=80.0 "));
	AT(900);
	photo_emit(&encoder, &rescaled);
	CHECK(lines == 5 && !strcmp(line, "hakios: photo service=1 stage=encode ms=185.0 from=encoder-input given_ms=200.0\n"));
	unsigned reads = node_reads;
	photo_emit(&encoder, &a);
	CHECK(lines == 5 && node_reads == reads);

	/* The host includes both headers in one process, so the app starts at ordinal 3 here. */
	int req, other_req;
	AT(1000);
	photo_begin(NULL, NULL, &req);
	AT(1200);
	photo_captured(NULL, NULL, &req, &req, NULL);
	photo_local(NULL, NULL, &other_req, &req, NULL);
	AT(1250);
	photo_local(NULL, NULL, &req, &req, NULL);
	photo_local(NULL, NULL, &req, &req, NULL);
	CHECK(lines == 6 && begins == 1 && results == 4 &&
	    !strcmp(line, "hakios: photo app=3 stage=saved ms=50.0 from=capture total_ms=250.0 local=1 ok=1\n"));
	photo_begin(NULL, NULL, &req);
	AT(1300);
	photo_local(NULL, NULL, &req, NULL, &other_req);
	CHECK(lines == 7 && strstr(line, "ms=50.0 from=begin total_ms=50.0 local=1 ok=0"));
	photo_begin(NULL, NULL, &req);
	photo_captured(NULL, NULL, &req, NULL, &other_req);
	photo_local(NULL, NULL, &req, &req, NULL);
	CHECK(lines == 7 && begins == 3 && results == 7);
	/* Stop extra node lookups after a missing encoder output. */
	hakios_photo_given(other, now_ns - 1000);
	photo_render(NULL, NULL, &other, NULL);
	AT(32000);
	photo_emit(&encoder, &other);
	CHECK(lines == 8 && node_reads == reads);
	for (unsigned i = 0; i < 10; i++) {
		photo_begin(NULL, NULL, &other_req);
		photo_local(NULL, NULL, &other_req, &req, NULL);
	}
	CHECK(lines == 10 && begins == 13 && results == 17);
	printf("camera_photo: %u checks passed\n", checks);
	return 0;
}
