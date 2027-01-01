/* Still timing hooks in cameracaptured, after the existing GNR bypass. */
#include "camera_photo.h"
#include <sys/resource.h>

static Class photo_encoder;
static IMP was_photo_render;

/* Match equivalent time scales, never the order of concurrent callbacks. */
static uint64_t
photo_key(CMTime pts)
{
	if (!CMTIME_IS_NUMERIC(pts) || pts.epoch || pts.value <= 0) return 0;
	CMTime ns = CMTimeConvertScale(pts, 1000000000, kCMTimeRoundingMethod_Default);
	return CMTIME_IS_NUMERIC(ns) && ns.value > 0 ? (uint64_t)ns.value : 0;
}

void hakios_photo_given(CMTime, uint64_t);
void
hakios_photo_given(CMTime pts, uint64_t requested)
{
	uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC);
	if (!requested || now < requested) return;
	struct photo_time t = photo_mark(PHOTO_BEGIN, photo_key(pts), now);
	if (t.number)
		say("hakios: photo service=%u stage=given ms=%.1f from=request\n", t.number, photo_ms(now, requested));
}

/* The preview stitcher uses gnr_render too. Only BWGNRNode enters here.
 * Measure arrival, since emitSampleBuffer: can run the next node inline. */
static void
photo_gnr(id node, SEL cmd, void *sample, id input)
{
	if (sample) {
		uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC);
		struct photo_time t = photo_mark(PHOTO_GNR, photo_key(CMSampleBufferGetPresentationTimeStamp(sample)), now);
		if (t.number)
			say("hakios: photo service=%u stage=noise-reduction ms=%.1f from=given bypass=1\n",
			    t.number, photo_ms(now, t.start));
	}
	gnr_render(node, cmd, sample, input);
}

/* RUSAGE_SELF includes worker threads which have already exited. The
 * process also runs preview and may have another still in progress. */
static uint64_t
photo_cpu_us(void)
{
	struct rusage r;
	if (getrusage(RUSAGE_SELF, &r)) return UINT64_MAX;
	return ((uint64_t)r.ru_utime.tv_sec + (uint64_t)r.ru_stime.tv_sec) * UINT64_C(1000000) +
	    r.ru_utime.tv_usec + r.ru_stime.tv_usec;
}

static void
photo_render(id node, SEL cmd, void *sample, id input)
{
	if (sample) {
		uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC);
		uint64_t key = photo_key(CMSampleBufferGetPresentationTimeStamp(sample));
		if (key) photo_record_at(PHOTO_ENCODE, key, now, 0, photo_cpu_us());
	}
	((void (*)(id, SEL, void *, id))was_photo_render)(node, cmd, sample, input);
}

static void
photo_encode_report(struct photo_time t, uint64_t now)
{
	uint64_t end = photo_cpu_us();
	double wall = photo_ms(now, t.middle);
	if (end == UINT64_MAX || end < t.cpu_us || !wall) {
		say("hakios: photo service=%u stage=encode ms=%.1f from=encoder-input given_ms=%.1f proc_ms=unknown overlap=%u\n",
		    t.number, wall, photo_ms(now, t.start), t.overlap);
		return;
	}
	double cpu = (end - t.cpu_us) / 1000.0;
	say("hakios: photo service=%u stage=encode ms=%.1f from=encoder-input given_ms=%.1f proc_ms=%.1f cores=%.2f overlap=%u\n",
	    t.number, wall, photo_ms(now, t.start), cpu, cpu / wall, t.overlap);
}

/* Use the encoder's first matching output, including asynchronous ones.
 * No pixel/image-buffer requirement on a compressed sample. Limit extra
 * node lookups even if an encoder never produces its output. */
static void
photo_emit(id output, void *sample)
{
	uint64_t until = __atomic_load_n(&photo_until, __ATOMIC_ACQUIRE);
	if (!until) return;
	uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC);
	if (now > until || object_getClass(graph_object(output, "node")) != photo_encoder) return;
	struct photo_time t = photo_mark(PHOTO_ENCODED, photo_key(CMSampleBufferGetPresentationTimeStamp(sample)), now);
	if (t.number) photo_encode_report(t, now);
}

static void
photo_encoder_install(void)
{
	Class cls = objc_getClass("BWPhotoEncoderNode");
	SEL sel = sel_registerName("renderSampleBuffer:forInput:");
	Method m = cls ? class_getInstanceMethod(cls, sel) : NULL;
	if (!types_are(m, "v@:^{}@") || m == class_getInstanceMethod(class_getSuperclass(cls), sel)) {
		say("hakios: photo encoder timing unavailable\n");
		return;
	}
	photo_encoder = cls;
	was_photo_render = method_getImplementation(m);
	method_setImplementation(m, (IMP)photo_render);
}
