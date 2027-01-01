/* Still timing hooks in cameracaptured, after the existing GNR bypass. */
#include "camera_photo.h"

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

static void
photo_render(id node, SEL cmd, void *sample, id input)
{
	if (sample) {
		uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC);
		photo_mark(PHOTO_ENCODE, photo_key(CMSampleBufferGetPresentationTimeStamp(sample)), now);
	}
	((void (*)(id, SEL, void *, id))was_photo_render)(node, cmd, sample, input);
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
	if (t.number)
		say("hakios: photo service=%u stage=encode ms=%.1f from=encoder-input given_ms=%.1f\n",
		    t.number, photo_ms(now, t.middle), photo_ms(now, t.start));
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

/* 24B119 uses the same selector for prewarm (no buffer) and encode.
 * Only change the main HEIC grid. Pass the orientation and all quality
 * inputs through to the original implementation, including for JPEG.
 * Do not use types_are here: it hides the layout of the by-value size. */
typedef void (*photo_options_fn)(id, SEL, id, uint32_t, CVPixelBufferRef, CMVideoDimensions,
    id, id, id, bool, bool, int);
static photo_options_fn original_photo_options;
static bool photo_whole;

static void
photo_options(id self, SEL sel, id dict, uint32_t codec, CVPixelBufferRef image,
    CMVideoDimensions size, id metadata, id request, id resolved, bool tiled, bool orientation, int aux)
{
	if (!aux && codec == 0x68766331 /* hvc1 */ && hakios_camera_single_live()) {
		static unsigned lines;
		bool full = !image || CVPixelBufferGetPixelFormatType(image) == 0x34323066 /* 420f */;
		bool eligible = full && size.width == 4032 && size.height == 3024;
		bool whole = photo_whole && eligible;
		if (__atomic_fetch_add(&lines, 1, __ATOMIC_RELAXED) < 16)
			say("hakios: photo hvc1 size=%dx%d buffer=%u eligible=%u tiling=%u->%u\n",
			    size.width, size.height, image != NULL, eligible,
			    tiled, tiled && !whole);
		if (whole) tiled = false;
	}
	original_photo_options(self, sel, dict, codec, image, size, metadata, request, resolved, tiled, orientation, aux);
}

static void
photo_options_install(bool fast)
{
	Class cls = objc_getClass("BWPhotoEncoderController");
	SEL sel = sel_registerName("_addQualityOptionsToDictionary:codecType:pixelBuffer:imageDimensions:metadata:"
	    "requestedStillImageCaptureSettings:resolvedStillImageCaptureSettings:enableHEIFTiling:enableHEIFOrientation:auxImageType:");
	Method m = cls ? class_getInstanceMethod(cls, sel) : NULL;
	const char *abi = m ? method_getTypeEncoding(m) : NULL;
	if (!abi || strcmp(abi, "v80@0:8@16I24^{__CVBuffer=}28{?=ii}36@44@52@60B68B72i76") ||
	    m == class_getInstanceMethod(class_getSuperclass(cls), sel) || !method_getImplementation(m)) {
		say("hakios: photo hvc1 options unavailable, unchanged\n");
		return;
	}
	photo_whole = fast;
	original_photo_options = (photo_options_fn)method_getImplementation(m);
	method_setImplementation(m, (IMP)photo_options);
	say("hakios: photo hvc1 options armed fast=%u\n", fast);
}
