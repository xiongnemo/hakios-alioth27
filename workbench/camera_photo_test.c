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
typedef void (*completion)(id, SEL, id, id);
static id last_request, last_result;
static void result(id a, SEL b, id c, id d)
{
	(void)a;
	(void)b;
	last_request = c;
	last_result = d;
	results++;
}
static struct owner encoder = { "BWPhotoEncoderNode", 1, {
	{ "renderSampleBuffer:forInput:", "v@:^{}@", (IMP)render }
} }, controller = { "CUCaptureController", 1, {
	{ "stillImageRequestDidBeginCaptureBeforeResolvingSettings:", "v24@0:8@16", (IMP)begin }
} }, persistence = { "CAMPersistenceController", 2, {
	{ "stillImageRequest:didCompleteStillImageCaptureWithResult:", "v32@0:8@16@24", (IMP)result },
	{ "_notifyDelegateOfCompletedStillImageLocalPersistenceForRequest:withResult:", "v32@0:8@16@24", (IMP)result }
} }, capture = { "CAMStillImageCaptureResult", 1, {
	{ "error", "@16@0:8", NULL }
} }, local = { "CAMStillImageLocalPersistenceResult", 2, {
	{ "error", "@16@0:8", NULL }, { "captureResult", "@16@0:8", NULL }
} };
static struct owner quality = { "BWPhotoEncoderController", 1, {
	{ "_addQualityOptionsToDictionary:codecType:pixelBuffer:imageDimensions:metadata:requestedStillImageCaptureSettings:"
	  "resolvedStillImageCaptureSettings:enableHEIFTiling:enableHEIFOrientation:auxImageType:",
	  "v80@0:8@16I24^{__CVBuffer=}28{?=ii}36@44@52@60B68B72i76", NULL }
} };
typedef uint32_t *CVPixelBufferRef;
typedef struct { int32_t width, height; } CMVideoDimensions;
static bool inherited, back;
static bool hakios_camera_single_live(void) { return back; }
static uint32_t CVPixelBufferGetPixelFormatType(CVPixelBufferRef b) { return *b; }
static Class objc_getClass(const char *s)
{
	Class classes[] = { &quality, &encoder, &controller, &persistence, &capture, &local };
	for (unsigned i = 0; i < sizeof(classes) / sizeof(*classes); i++)
		if (!strcmp(s, classes[i]->name)) return classes[i];
	return NULL;
}
struct reply { Class cls; id capture, error; };
static struct reply good = { &capture, NULL, NULL }, failed = { &capture, NULL, &failed },
    second = { &capture, NULL, NULL }, saved = { &local, &good, NULL },
    rejected = { &local, &second, &failed }, wrong = { &local, &failed, NULL };
static Class reply_class(id object)
{
	if (object == &good || object == &failed || object == &second || object == &saved ||
	    object == &rejected || object == &wrong) return ((struct reply *)object)->cls;
	return object;
}
static inline id objc_msgSend(id object, SEL selector)
{
	struct reply *r = object;
	if (!strcmp(selector, "error")) return r->error;
	CHECK(!strcmp(selector, "captureResult") && r->cls == &local);
	return r->capture;
}
static void deliver(unsigned i, id request, id reply)
{
	Method m = persistence.methods + i;
	unsigned before = results;
	((completion)m->fn)(&persistence, m->sel, request, reply);
	CHECK(results == before + 1 && last_request == request && last_result == reply);
}
static Class class_getSuperclass(Class c) { return inherited ? c : NULL; }
static Class object_getClass(id object) { return reply_class(object); }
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

/* Replay the exact 24B119 main-image call, including the tail arguments
 * that travel on the stack. Changing the grid must preserve everything else. */
static struct {
	uint32_t codec;
	CVPixelBufferRef image;
	CMVideoDimensions size;
	bool orientation, tiled;
	int aux, calls;
} expected;

static void options(id self, SEL cmd, id dict, uint32_t codec, CVPixelBufferRef image,
    CMVideoDimensions size, id metadata, id request, id resolved, bool tiled, bool orientation, int aux)
{
	CHECK(self == &quality && cmd == quality.methods[0].sel && dict == &good);
	CHECK(image == expected.image && codec == expected.codec && aux == expected.aux);
	CHECK(size.width == expected.size.width && size.height == expected.size.height);
	CHECK(metadata == &second && request == &failed && resolved == &saved && orientation == expected.orientation);
	CHECK(tiled == expected.tiled);
	expected.calls++;
}
static void call_options(uint32_t codec, CVPixelBufferRef image, int w, int h, int aux, bool input, bool output)
{
	Method m = quality.methods;
	int before = expected.calls;
	expected.codec = codec;
	expected.image = image;
	expected.size = (CMVideoDimensions){ w, h };
	expected.aux = aux;
	expected.tiled = output;
	expected.orientation = (before & 1) != 0;
	((void (*)(id, SEL, id, uint32_t, CVPixelBufferRef, CMVideoDimensions, id, id, id, bool, bool, int))m->fn)(
	    &quality, m->sel, &good, codec, image, expected.size, &second, &failed, &saved, input, expected.orientation, aux);
	CHECK(expected.calls == before + 1);
}

static void fast_replay(void)
{
	uint32_t full = 0x34323066, video = 0x34323076, hevc = 0x68766331;
	Method m = quality.methods;
	m->fn = (IMP)options;
	back = true;
	call_options(hevc, &full, 4032, 3024, 0, true, true);
	const char *abi = m->abi;
	m->abi = "v80@0:8@16I24^{__CVBuffer=}28{?=dd}36@44@52@60B68B72i76";
	photo_options_install(true);
	CHECK(m->fn == (IMP)options);
	m->abi = abi;
	inherited = true;
	photo_options_install(true);
	CHECK(m->fn == (IMP)options);
	inherited = false;
	photo_options_install(false);
	call_options(hevc, &full, 4032, 3024, 0, true, true);
	m->fn = (IMP)options; /* next process */
	photo_options_install(true);
	call_options(hevc, NULL, 4032, 3024, 0, true, false);
	call_options(hevc, &full, 4032, 3024, 0, true, false);
	call_options(hevc, &full, 4032, 3024, 0, false, false);
	call_options(hevc, &video, 4032, 3024, 0, true, true);
	call_options(hevc, &full, 4032, 3024, 1, true, true);
	call_options(0x6a706567, &full, 4032, 3024, 0, true, true);
	call_options(hevc, NULL, 512, 384, 0, true, true);
	call_options(hevc, &full, 4224, 2376, 0, true, true);
	call_options(hevc, &full, 3024, 4032, 0, true, true);
	back = false;
	call_options(hevc, &full, 4032, 3024, 0, true, true);
}

int main(void)
{
	const char *off[] = { "", "cam=5", "cam_photo_trace=0", "cam_photo_trace=2", "xcam_photo_trace=1",
	    "cam_photo_trace=11", "cam_photo_trace=1 cam_photo_trace=1", "cam_photo_trace cam_photo_trace=1",
	    "cam_photo_trace=1 cam_photo_trace=0", "cam_photo_trace=1x" };
	for (unsigned i = 0; i < sizeof(off) / sizeof(*off); i++) CHECK(!photo_option(off[i], "cam_photo_trace"));
	CHECK(photo_option("cam=5\tcam_photo_trace=1 cam_zoom=1", "cam_photo_trace"));
	inherited = true;
	photo_encoder_install();
	photo_app_install();
	CHECK(!photo_encoder && controller.methods[0].fn == (IMP)begin);
	inherited = false;
	encoder.methods[0].abi = "v@:@";
	photo_encoder_install();
	CHECK(!photo_encoder && encoder.methods[0].fn == (IMP)render);
	encoder.methods[0].abi = "v@:^{}@";
	persistence.methods[1].abi = "v40@0:8@16@24@32";
	photo_app_install();
	CHECK(controller.methods[0].fn == (IMP)begin && persistence.methods[0].fn == (IMP)result);
	persistence.methods[1].abi = "v32@0:8@16@24";
	local.methods[0].abi = "B16@0:8";
	photo_app_install();
	CHECK(controller.methods[0].fn == (IMP)begin && persistence.methods[0].fn == (IMP)result);
	local.methods[0].abi = "@16@0:8";
	local.methods[1].abi = "q16@0:8";
	photo_app_install();
	CHECK(controller.methods[0].fn == (IMP)begin && persistence.methods[1].fn == (IMP)result);
	local.methods[1].abi = "@16@0:8";
	/* A missing early notification must not disable both persistence callbacks. */
	controller.count = 0;
	photo_app_install();
	CHECK(persistence.methods[0].fn != (IMP)result && persistence.methods[1].fn != (IMP)result &&
	    strstr(line, "armed begin=0"));
	persistence.methods[0].fn = persistence.methods[1].fn = (IMP)result;
	controller.count = 1;
	photo_encoder_install();
	photo_app_install();
	CHECK(photo_encoder == &encoder && encoder.methods[0].fn == (IMP)photo_render);
	CHECK(controller.methods[0].fn != (IMP)begin && persistence.methods[0].fn != (IMP)result &&
	    persistence.methods[1].fn != (IMP)result && strstr(line, "armed begin=1"));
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
	photo_emit(&controller, &a);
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
	((void (*)(id, SEL, id))controller.methods[0].fn)(&controller, controller.methods[0].sel, &req);
	deliver(1, &req, &saved);
	CHECK(lines == 5);
	AT(1200);
	deliver(0, &req, &good);
	CHECK(lines == 6 && strstr(line, "app=3 stage=capture ok=1"));
	/* Capture and local persistence need no viewfinder or early begin.
	 * Interleaved shutters must match both request and capture result. */
	AT(1210);
	deliver(0, &other_req, &second);
	CHECK(lines == 7 && strstr(line, "app=4 stage=capture ok=1"));
	deliver(1, &other_req, &saved);
	deliver(1, &req, &rejected);
	deliver(1, &req, NULL);
	deliver(1, &req, &good);
	CHECK(lines == 7);
	AT(1240);
	deliver(1, &other_req, &rejected);
	CHECK(lines == 8 && !strcmp(line, "hakios: photo app=4 stage=saved ms=30.0 from=capture local=1 ok=0\n"));
	AT(1250);
	deliver(1, &req, &saved);
	deliver(1, &req, &saved);
	CHECK(lines == 9 && begins == 1 &&
	    !strcmp(line, "hakios: photo app=3 stage=saved ms=50.0 from=capture total_ms=250.0 local=1 ok=1\n"));
	deliver(0, &req, &failed);
	deliver(1, &req, &wrong);
	CHECK(lines == 10 && strstr(line, "stage=capture ok=0"));
	deliver(0, &req, NULL);
	deliver(1, &req, &saved);
	CHECK(lines == 11 && strstr(line, "stage=capture ok=0"));
	/* Stop extra node lookups after a missing encoder output. */
	hakios_photo_given(other, now_ns - 1000);
	photo_render(NULL, NULL, &other, NULL);
	AT(32000);
	photo_emit(&encoder, &other);
	CHECK(lines == 12 && node_reads == reads);
	for (unsigned i = 0; i < 10; i++) {
		AT(32100);
		deliver(0, &other_req, &good);
		AT(32140);
		deliver(1, &other_req, &saved);
	}
	CHECK(lines == 14 && !strcmp(line, "hakios: photo app=8 stage=saved ms=40.0 from=capture local=1 ok=1\n"));
	CHECK(!photo_option("cam_photo_trace=1", "cam_photo_fast"));
	CHECK(!photo_option("cam_photo_fast=0", "cam_photo_fast"));
	CHECK(!photo_option("cam_photo_fast=1 cam_photo_fast=1", "cam_photo_fast"));
	CHECK(photo_option("cam_photo_trace=0 cam_photo_fast=1", "cam_photo_fast"));
	fast_replay();
	printf("camera_photo: %u checks passed\n", checks);
	return 0;
}
