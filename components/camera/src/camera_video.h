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

/* 24B119: BWFileCoordinatorNode gives the compressor pictures only while
 * it records, and sends a marker behind the last of them: a sample buffer
 * without a picture, its attachment FileWriterAction saying what the file's
 * writer is to do. It goes through the compressor, in order, to the file.
 * 1: the recording is over there. -1: it goes on or begins. 0: neither. */
static int
video_marker(const char *action)
{
	if (!strcmp(action, "Stop") || !strcmp(action, "Terminate")) return 1;
	return !strcmp(action, "Start") || !strcmp(action, "Resume") ? -1 : 0;
}

/* Only while BWGraph is stopping, and never a picture of the recording:
 * those come before its marker, however long they have waited here, and
 * the graph may be stopped long after the recording (ended: that marker's
 * time, 0 until it has come by). Keep the final 100 ms relative
 * to stop, not relative to the time a slow encoder reaches a frame.
 * The K40 timestamps come from CMClockMakeHostTimeFromSystemUnits.
 * Unknown timestamps, timebases and non-movie formats pass through. */
static bool
video_backlog(uint64_t stop, uint64_t ended, uint64_t pts, int width, int height, uint32_t format, int64_t count)
{
	return ended && pts > ended && count == 1 && format == 0x34323076 /* 420v */ &&
	    ((width == 1920 && height == 1080) || (width == 1280 && height == 720)) &&
	    pts && stop > pts && stop - pts > UINT64_C(100000000) && stop - pts < UINT64_C(120000000000);
}

#ifdef __APPLE__
#include <dlfcn.h>

static pthread_mutex_t video_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct video_window video_stats;
static IMP video_renders[2], video_drops[2], video_release;
static bool video_trace, video_drain;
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
	/* What the graph was built with: the codec asked for, whatever encoder answered. */
	Ivar field = class_getInstanceVariable(object_getClass(self), "_compressionSettings");
	CFTypeRef settings = field ? (CFTypeRef)object_getIvar(self, field) : NULL;
	CFTypeRef codec = settings && CFGetTypeID(settings) == CFDictionaryGetTypeID() ?
	    CFDictionaryGetValue((CFDictionaryRef)settings, CFSTR("AVVideoCodecKey")) : NULL;
	char asked[16] = "";
	if (codec && CFGetTypeID(codec) == CFStringGetTypeID())
		(void)CFStringGetCString(codec, asked, sizeof(asked), kCFStringEncodingASCII);
	say("hakios: video session asked=%s encoder=%s hardware=%d\n", asked[0] ? asked : "-",
	    text[0] ? text : "unknown", active);
	if (hardware) CFRelease(hardware);
	if (name) CFRelease(name);
	CFRelease(session);
}

/* BWGraph's stop: waits on a group containing the file sink. A
 * backlog at the video compressor can consume that entire deadline.
 * Do not extend the deadline, change a writer or suppress the timeout.
 * Arm only after a real compressed video sample reached the standard
 * QuickTime sink in Camera's own graph. Associations die with the graph.
 * No pointer to a sample, writer or graph is held by the service here. */
static char video_has_movie, video_stopping, video_ended;
static IMP video_stop_original;
static Class video_drop_class;
static SEL video_drop_make, video_drop_handle;

static bool
video_plain_movie(id sink, CMSampleBufferRef sample)
{
	if (!sample || !CMSampleBufferDataIsReady(sample) || !hakios_camera_single_live()) return false;
	CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(sample);
	if (!fmt || CMFormatDescriptionGetMediaType(fmt) != kCMMediaType_Video) return false;
	uint32_t codec = CMFormatDescriptionGetMediaSubType(fmt);
	if (codec != 'avc1' && codec != 'hvc1') return false;
	CMVideoDimensions d = CMVideoFormatDescriptionGetDimensions(fmt);
	if (!(d.width == 1920 && d.height == 1080) && !(d.width == 1280 && d.height == 720)) return false;
	for (unsigned i = 0; i < 4; ++i) {
		static const char *const flags[] = { "irisSampleReferenceMoviesEnabled", "cinematicVideoEnabled",
		    "stereoVideoCaptureEnabled", "frontRearSimultaneousVideoRecording" };
		SEL sel = sel_registerName(flags[i]);
		if (!types_are(class_getInstanceMethod(object_getClass(sink), sel), "B@:") ||
		    ((bool (*)(id, SEL))objc_msgSend)(sink, sel)) return false;
	}
	id client = graph_object(sink, "clientApplicationID");
	if (!client) client = graph_object(graph_object(sink, "graph"), "clientApplicationID");
	return client && CFEqual((CFTypeRef)client, CFSTR("com.apple.camera"));
}

static bool
video_stop(id graph, SEL cmd, id *error)
{
	typedef bool (*stop_fn)(id, SEL, id *);
	if (!objc_getAssociatedObject(graph, &video_has_movie))
		return ((stop_fn)video_stop_original)(graph, cmd, error);
	uint64_t stamp = photo_key(CMClockGetTime(CMClockGetHostTimeClock()));
	CFNumberRef marker = stamp ? CFNumberCreate(NULL, kCFNumberSInt64Type, &stamp) : NULL;
	if (marker) {
		objc_setAssociatedObject(graph, &video_stopping, (id)marker, OBJC_ASSOCIATION_RETAIN);
		CFRelease(marker);
	}
	say("hakios: video drain stop armed=%d\n", !!objc_getAssociatedObject(graph, &video_stopping));
	bool ok;
#ifdef __OBJC__
	@try {
#endif
		ok = ((stop_fn)video_stop_original)(graph, cmd, error);
#ifdef __OBJC__
	} @finally {
#endif
		objc_setAssociatedObject(graph, &video_stopping, nil, OBJC_ASSOCIATION_ASSIGN);
		objc_setAssociatedObject(graph, &video_has_movie, nil, OBJC_ASSOCIATION_ASSIGN);
#ifdef __OBJC__
	}
#endif
	say("hakios: video drain stop returned ok=%d\n", ok);
	return ok;
}

/* The end of the recording as the compressor is told it, kept with the node. */
static void
video_follow(id self, CMSampleBufferRef sample)
{
	CFTypeRef action = sample ? CMGetAttachment(sample, CFSTR("FileWriterAction"), NULL) : NULL;
	char text[24];
	if (!action || CFGetTypeID(action) != CFStringGetTypeID() ||
	    !CFStringGetCString(action, text, sizeof(text), kCFStringEncodingASCII)) return;
	int what = video_marker(text);
	if (!what) return;
	uint64_t at = what > 0 ? photo_key(CMSampleBufferGetPresentationTimeStamp(sample)) : 0;
	CFNumberRef end = at ? CFNumberCreate(NULL, kCFNumberSInt64Type, &at) : NULL;
	objc_setAssociatedObject(self, &video_ended, (id)end, OBJC_ASSOCIATION_RETAIN);
	if (end) CFRelease(end);
}

static bool
video_drain_late(id self, CMSampleBufferRef sample, id input)
{
	id graph = graph_object(self, "graph");
	id marker = graph ? objc_getAssociatedObject(graph, &video_stopping) : nil;
	id end = objc_getAssociatedObject(self, &video_ended);
	uint64_t stop = 0, ended = 0;
	if (!marker || !end || !CFNumberGetValue((CFNumberRef)end, kCFNumberSInt64Type, &ended) || !sample || !input || !CFNumberGetValue((CFNumberRef)marker, kCFNumberSInt64Type, &stop) ||
	    !CMSampleBufferDataIsReady(sample) || !CMSampleBufferGetImageBuffer(sample)) return false;
	CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(sample);
	if (!fmt || CMFormatDescriptionGetMediaType(fmt) != kCMMediaType_Video) return false;
	CMTime pts = CMSampleBufferGetPresentationTimeStamp(sample);
	CMVideoDimensions d = CMVideoFormatDescriptionGetDimensions(fmt);
	if (!video_backlog(stop, ended, photo_key(pts), d.width, d.height, CMFormatDescriptionGetMediaSubType(fmt),
	    CMSampleBufferGetNumSamples(sample))) return false;
	/* 24B119 BWDroppedSampleReasonLateFrame = @"LateFrame". Native
	 * handleDroppedSample:forInput: forwards the event to the sink.
	 * Preserve the timestamp and the original EOS/configuration messages. */
	id dropped = ((id (*)(id, SEL, id, CMTime))objc_msgSend)((id)video_drop_class,
	    video_drop_make, (id)CFSTR("LateFrame"), pts);
	if (!dropped) return false;
	((void (*)(id, SEL, id, id))objc_msgSend)(self, video_drop_handle, dropped, input);
	((void (*)(id, SEL))objc_msgSend)(dropped, sel_registerName("release"));
	static unsigned seen;
	unsigned n = __atomic_add_fetch(&seen, 1u, __ATOMIC_RELAXED);
	if (n == 1 || !(n % 30))
		say("hakios: video drain late=%u age_ms=%llu\n", n,
		    (unsigned long long)((stop - photo_key(pts)) / 1000000));
	return true;
}

static void
video_compress(id self, SEL cmd, CMSampleBufferRef sample, id input)
{
	if (video_drain) {
		video_follow(self, sample);
		if (video_drain_late(self, sample, input)) return;
	}
	if (video_trace) video_sample(VIDEO_ENCODE, sample);
	((void (*)(id, SEL, CMSampleBufferRef, id))video_renders[0])(self, cmd, sample, input);
	video_session(self);
}

static void
video_sink(id self, SEL cmd, CMSampleBufferRef sample, id input)
{
	if (video_drain) {
		id graph = graph_object(self, "graph");
		if (graph && !objc_getAssociatedObject(graph, &video_has_movie) && video_plain_movie(self, sample)) {
			objc_setAssociatedObject(graph, &video_has_movie, (id)kCFBooleanTrue, OBJC_ASSOCIATION_RETAIN);
			say("hakios: video drain confirmed movie\n");
		}
	}
	if (video_trace) video_sample(VIDEO_FILE, sample);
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
video_install(bool trace, bool drain)
{
	const char *enc = "BWVideoCompressorNode", *file = "BWQuickTimeMovieFileSinkNode";
	SEL get = sel_registerName("_compresessionSession"), is_video = sel_registerName("mediaTypeIsVideo");
	video_trace = trace;
	if (trace && types_are(class_getInstanceMethod(objc_getClass(enc), get), "^{}@:") &&
	    replace(enc, "_releaseCompressionSession", "v@:", (IMP)video_session_end, &video_release))
		video_getter = get;
	if (types_are(class_getInstanceMethod(objc_getClass("BWNodeInput"), is_video), "B@:"))
		video_is_video = is_video;
	bool a = replace(enc, "renderSampleBuffer:forInput:", "v@:^{}@", (IMP)video_compress, &video_renders[0]);
	bool b = replace(file, "renderSampleBuffer:forInput:", "v@:^{}@", (IMP)video_sink, &video_renders[1]);
	if (drain && a && b) {
		video_drop_class = objc_getClass("BWDroppedSample");
		video_drop_make = sel_registerName("newDroppedSampleWithReason:pts:");
		video_drop_handle = sel_registerName("handleDroppedSample:forInput:");
		Method make = video_drop_class ? class_getClassMethod(video_drop_class, video_drop_make) : NULL;
		const char *abi = make ? method_getTypeEncoding(make) : NULL;
		video_drain = abi && !strcmp(abi, "@48@0:8@16{?=qiIq}24") &&
		    types_are(class_getInstanceMethod(objc_getClass(enc), video_drop_handle), "v@:@@") &&
		    replace("BWGraph", "stop:", "B@:^@", (IMP)video_stop, &video_stop_original);
	}
	if (drain) say("hakios: video drain enabled=%d\n", video_drain);
	if (!trace) return;
	bool c = replace(enc, "handleDroppedSample:forInput:", "v@:@@", (IMP)video_drop_encoder, &video_drops[0]);
	bool d = video_is_video && replace(file, "handleDroppedSample:forInput:", "v@:@@", (IMP)video_drop_sink, &video_drops[1]);
	say("hakios: video armed compressor=%d sink=%d drops=%d/%d session=%d\n", a, b, c, d, !!video_getter);
}
#endif
