/* Observe the service's graph, never retain a frame. Arrival at the file
 * input does not mean the writer accepted it. CameraUI reports the close. */
enum video_point { VIDEO_PRIMARY, VIDEO_ENCODE, VIDEO_FILE, VIDEO_POINTS };
struct video_counts {
	uint32_t frames, drops, width, height, format, gpu, repeated;
	uint64_t first, last;
};
struct video_window {
	uint64_t start;
	struct video_counts path[VIDEO_POINTS];
};

static bool
video_update(struct video_window *w, struct video_window *done, uint64_t now, enum video_point where,
    uint32_t width, uint32_t height, uint32_t format, bool gpu, uint64_t pts, unsigned count)
{
	bool report = w->start && now >= w->start && now - w->start >= UINT64_C(1000000000);
	if (report) {
		*done = *w;
		memset(w, 0, sizeof(*w));
	}
	if (!w->start) w->start = now;
	struct video_counts *c = &w->path[where];
	if (!count) {
		++c->drops;
	} else {
		c->frames += count;
		c->width = width;
		c->height = height;
		c->format = format;
		if (gpu) c->gpu += count;
		if (pts) {
			if (!c->first) c->first = pts;
			if (pts == c->last) ++c->repeated;
			c->last = pts;
		}
	}
	return report;
}

static double
video_period_ms(const struct video_counts *c)
{
	return c->frames > 1 && c->last > c->first ?
	    (c->last - c->first) / ((c->frames - 1) * 1e6) : 0;
}

#ifdef __APPLE__
#include <dlfcn.h>

static pthread_mutex_t video_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct video_window video_stats;
static IMP video_renders[2], video_drops[2], video_release;
static SEL video_getter, video_is_video;
static unsigned video_releasing;
static CFTypeRef video_last; /* comparison only, forgotten before release */

static void
video_event(enum video_point where, uint32_t width, uint32_t height, uint32_t format,
    bool gpu, uint64_t pts, unsigned count)
{
	struct video_window done;
	pthread_mutex_lock(&video_mutex);
	uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC);
	bool report = video_update(&video_stats, &done, now, where, width, height, format, gpu, pts, count);
	pthread_mutex_unlock(&video_mutex);
	if (!report) return;
	struct video_counts *p = done.path, *e = p + VIDEO_ENCODE, *s = p + VIDEO_FILE;
#define VIDEO_FMT(x) ((x)->format ? (x)->format : 0x2d2d2d2du)
	/* PrimaryScaler buffers come exclusively from the graph's pool. */
	say("hakios: video ms=%.0f pool=%u@%ux%u/%08x gpu=%u in=%u@%ux%u/%08x sink=%u@%ux%u/%08x "
	    "drop=%u/%u/%u pts_ms=%.2f/%.2f/%.2f repeat=%u/%u/%u\n", (now - done.start) / 1e6,
	    p->frames, p->width, p->height, VIDEO_FMT(p), p->gpu, e->frames, e->width, e->height, VIDEO_FMT(e),
	    s->frames, s->width, s->height, VIDEO_FMT(s), p->drops, e->drops, s->drops,
	    video_period_ms(p), video_period_ms(e), video_period_ms(s), p->repeated, e->repeated, s->repeated);
#undef VIDEO_FMT
}

void hakios_video_given(uint32_t, uint32_t, uint32_t, bool, CMTime);
void
hakios_video_given(uint32_t w, uint32_t h, uint32_t pf, bool gpu, CMTime pts)
{
	video_event(VIDEO_PRIMARY, w, h, pf, gpu, photo_key(pts), w != 0);
}

static void
video_sample(enum video_point point, CMSampleBufferRef sample)
{
	if (!sample || !CMSampleBufferDataIsReady(sample)) return;
	CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(sample);
	if (!fmt || CMFormatDescriptionGetMediaType(fmt) != kCMMediaType_Video) return;
	CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(fmt);
	CMItemCount n = CMSampleBufferGetNumSamples(sample);
	if (n > 0 && n <= UINT32_MAX)
		video_event(point, size.width, size.height, CMFormatDescriptionGetMediaSubType(fmt),
		    false, photo_key(CMSampleBufferGetPresentationTimeStamp(sample)), (unsigned)n);
}

static void
video_session_end(id self, SEL cmd)
{
	pthread_mutex_lock(&video_mutex);
	++video_releasing;
	video_last = NULL;
	pthread_mutex_unlock(&video_mutex);
	((void (*)(id, SEL))video_release)(self, cmd);
	pthread_mutex_lock(&video_mutex);
	--video_releasing;
	pthread_mutex_unlock(&video_mutex);
}

/* The spelling and the borrowed getter are from BWVideoCompressorNode on
 * 24B119. Do not sample it unless the release path is observable too. */
static void
video_session(id self)
{
	if (!video_getter) return;
	pthread_mutex_lock(&video_mutex);
	CFTypeRef session = video_releasing ? NULL :
	    ((CFTypeRef (*)(id, SEL))objc_msgSend)(self, video_getter);
	if (!session || session == video_last) {
		pthread_mutex_unlock(&video_mutex);
		return;
	}
	video_last = CFRetain(session);
	pthread_mutex_unlock(&video_mutex);

	typedef int32_t (*copy_fn)(CFTypeRef, CFStringRef, CFAllocatorRef, CFTypeRef *);
	copy_fn copy = (copy_fn)dlsym(RTLD_DEFAULT, "VTSessionCopyProperty");
	CFStringRef *key = dlsym(RTLD_DEFAULT, "kVTCompressionPropertyKey_EncoderID");
	CFStringRef *hw = dlsym(RTLD_DEFAULT, "kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder");
	CFTypeRef name = NULL, hardware = NULL;
	char text[96] = "";
	if (copy && key && !copy(session, *key, NULL, &name) && name && CFGetTypeID(name) == CFStringGetTypeID()) {
		if (!CFStringGetCString(name, text, sizeof(text), kCFStringEncodingASCII) ||
		    strspn(text, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != strlen(text))
			text[0] = 0;
	}
	int active = -1;
	if (copy && hw && !copy(session, *hw, NULL, &hardware) && hardware &&
	    CFGetTypeID(hardware) == CFBooleanGetTypeID()) active = CFBooleanGetValue(hardware);
	say("hakios: video session encoder=%s hardware=%d\n", text[0] ? text : "unknown", active);
	if (hardware) CFRelease(hardware);
	if (name) CFRelease(name);
	CFRelease(session);
}

static void
video_compress(id self, SEL cmd, CMSampleBufferRef sample, id input)
{
	video_sample(VIDEO_ENCODE, sample);
	((void (*)(id, SEL, CMSampleBufferRef, id))video_renders[0])(self, cmd, sample, input);
	video_session(self);
}

static void
video_sink(id self, SEL cmd, CMSampleBufferRef sample, id input)
{
	video_sample(VIDEO_FILE, sample);
	((void (*)(id, SEL, CMSampleBufferRef, id))video_renders[1])(self, cmd, sample, input);
}

static void
video_drop_encoder(id self, SEL cmd, id sample, id input)
{
	video_event(VIDEO_ENCODE, 0, 0, 0, false, 0, 0);
	((void (*)(id, SEL, id, id))video_drops[0])(self, cmd, sample, input);
}

static void
video_drop_sink(id self, SEL cmd, id sample, id input)
{
	if (input && video_is_video && ((bool (*)(id, SEL))objc_msgSend)(input, video_is_video))
		video_event(VIDEO_FILE, 0, 0, 0, false, 0, 0);
	((void (*)(id, SEL, id, id))video_drops[1])(self, cmd, sample, input);
}

static void
video_install(void)
{
	const char *enc = "BWVideoCompressorNode", *file = "BWQuickTimeMovieFileSinkNode";
	SEL get = sel_registerName("_compresessionSession"), is_video = sel_registerName("mediaTypeIsVideo");
	if (types_are(class_getInstanceMethod(objc_getClass(enc), get), "^{}@:") &&
	    replace(enc, "_releaseCompressionSession", "v@:", (IMP)video_session_end, &video_release))
		video_getter = get;
	if (types_are(class_getInstanceMethod(objc_getClass("BWNodeInput"), is_video), "B@:"))
		video_is_video = is_video;
	bool a = replace(enc, "renderSampleBuffer:forInput:", "v@:^{}@", (IMP)video_compress, &video_renders[0]);
	bool b = replace(file, "renderSampleBuffer:forInput:", "v@:^{}@", (IMP)video_sink, &video_renders[1]);
	bool c = replace(enc, "handleDroppedSample:forInput:", "v@:@@", (IMP)video_drop_encoder, &video_drops[0]);
	bool d = video_is_video && replace(file, "handleDroppedSample:forInput:", "v@:@@", (IMP)video_drop_sink, &video_drops[1]);
	say("hakios: video armed compressor=%d sink=%d drops=%d/%d session=%d\n", a, b, c, d, !!video_getter);
}
#endif
