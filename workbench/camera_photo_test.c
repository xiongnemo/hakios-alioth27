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
static bool inherited;
static Class objc_getClass(const char *s)
{
	Class classes[] = { &encoder, &controller, &persistence, &capture, &local };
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

#include <sys/resource.h>
static uint64_t user_us, system_us;
static unsigned usage_reads;
static bool usage_failed;
static int mock_usage(int who, struct rusage *out)
{
	CHECK(who == RUSAGE_SELF);
	usage_reads++;
	if (usage_failed) return -1;
	*out = (struct rusage){0};
	out->ru_utime.tv_sec = user_us / 1000000;
	out->ru_utime.tv_usec = user_us % 1000000;
	out->ru_stime.tv_sec = system_us / 1000000;
	out->ru_stime.tv_usec = system_us % 1000000;
	return 0;
}
#define getrusage mock_usage
#include "../components/camera/src/camera_photo_capture.h"
#undef getrusage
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
	CHECK(!usage_reads);
	AT(715);
	user_us = 3980000;
	system_us = 900000;
	photo_render(NULL, NULL, &a, NULL);
	AT(720);
	user_us += 20000;
	photo_render(NULL, NULL, &a, NULL);
	photo_emit(&controller, &a);
	photo_emit(&encoder, &b);
	CHECK(lines == 2 && renders == 2);
	hakios_photo_given(b, now_ns - 1000);
	photo_render(NULL, NULL, &b, NULL);
	AT(800);
	user_us += 270000;
	system_us += 50000;
	photo_emit(&encoder, &b);
	CHECK(lines == 4 && strstr(line, "service=2 stage=encode ms=80.0 "));
	CHECK(strstr(line, "proc_ms=320.0 cores=4.00 overlap=1"));
	AT(900);
	user_us += 25000;
	system_us += 5000;
	photo_emit(&encoder, &rescaled);
	CHECK(lines == 5 && !strcmp(line, "hakios: photo service=1 stage=encode ms=185.0 from=encoder-input given_ms=200.0 proc_ms=370.0 cores=2.00 overlap=1\n"));
	unsigned reads = node_reads;
	photo_emit(&encoder, &a);
	CHECK(lines == 5 && node_reads == reads);
	unsigned used = usage_reads;
	photo_emit(&encoder, &a);
	CHECK(used == usage_reads);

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
	/* Another input opens the global window again. The late sample
	 * still belongs to the earlier encoder and cannot give a valid reading. */
	CMTime last = { 4, 5, 0 };
	hakios_photo_given(last, now_ns - 1000);
	user_us = system_us = 0;
	photo_render(NULL, NULL, &last, NULL);
	AT(32100);
	photo_emit(&encoder, &other);
	CHECK(lines == 13);
	AT(33400);
	user_us = 6500000;
	system_us = 500000;
	photo_emit(&encoder, &last);
	CHECK(lines == 14 && strstr(line, "service=8 stage=encode ms=1400.0 ") &&
	    strstr(line, "proc_ms=7000.0 cores=5.00 overlap=0"));
	for (unsigned i = 0; i < 10; i++) {
		AT(33500);
		deliver(0, &other_req, &good);
		AT(33540);
		deliver(1, &other_req, &saved);
	}
	CHECK(lines == 14);
	struct photo_time t = { .number = 1, .start = 1, .middle = 1000000, .cpu_us = 7000001 };
	photo_encode_report(t, 2000000);
	CHECK(strstr(line, "ms=1.0 ") && strstr(line, "proc_ms=unknown") && !strstr(line, "cores="));
	t.cpu_us = UINT64_MAX;
	photo_encode_report(t, 2000000);
	CHECK(strstr(line, "proc_ms=unknown"));
	t.cpu_us = 7000000;
	photo_encode_report(t, 1000000);
	CHECK(strstr(line, "proc_ms=unknown"));
	photo_encode_report(t, 2000000);
	CHECK(strstr(line, "proc_ms=0.0 cores=0.00"));
	usage_failed = true;
	photo_encode_report(t, 2000000);
	CHECK(strstr(line, "proc_ms=unknown") && !strstr(line, "cores="));
	printf("camera_photo: %u checks passed\n", checks);
	return 0;
}
