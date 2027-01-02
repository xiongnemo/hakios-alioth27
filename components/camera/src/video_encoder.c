/* SPDX-License-Identifier: MIT
 * libhakios-video.dylib: the phone's video unit as an encoder of VideoToolbox's (boot-arg venus=2), H.264 and HEVC in
 * hardware through /dev/hakios-video0 and 1 (src/video_unit.h), and Apple's own HEVC encoder in software beside it.
 *
 * Every program that encodes gets it, and none of them is changed for that. As its list of encoders is made, VideoToolbox opens a
 * fixed list of files and calls one function of each (vtLoadVideoEncodersGuts). One of them is H264H7.videoencoder, the
 * encoder of an iPhone of 2013. iOS 27 does not have the file any more and asks for it all the same: init puts this library there
 * (init/init.c, video_encoders). Two processes need it for one movie. The program asks its own list whether there is an encoder
 * at all (AVFoundation: -[AVAVVideoSettingsVideoOutputSettings encoderIsAvailableOnCurrentSystemReturningError:]), and videocodecd
 * encodes, for every program but cameracaptured.
 *
 * The plug-in's shape is Apple's own VCPHEVC.videocodec's: a CMBaseObject of VTVideoEncoder's class with four functions of its
 * own, as the software H.264 encoder of this port for iOS 16.5 has it.
 *
 * A picture is encoded from the surface it came in. Where the unit cannot read that -- lines that are no multiple of 128 bytes, a
 * plane that does not begin a page -- it is copied once into a surface it can, and the log says so and why: nothing is copied
 * unseen. What the unit writes is copied out of its memory once by the kernel, and made ready in that place.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <IOSurface/IOSurfaceRef.h>
#include <VideoToolbox/VideoToolbox.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/param.h>
#include <time.h>
#include <unistd.h>

#include "video_unit.h"

#define PLACES          4u              /* as many as the unit has: HAKIOS_VIDEO_BEGIN says it too */
#define TAKE_MS         2000u           /* a picture that takes longer never comes */

typedef struct OpaqueCMBaseObject *CMBaseObjectRef;
typedef const void *CMBaseClassID;
typedef struct session *VTVideoEncoderSession;  /* VideoToolbox's */
typedef struct frame *VTVideoEncoderFrame;

struct base_class {                     /* as src/camera_device.c has it */
	uint64_t        version;
	uint64_t        storage_size;
	Boolean         (*equal)(CMBaseObjectRef, CMBaseObjectRef);
	OSStatus        (*invalidate)(CMBaseObjectRef);
	void            (*finalize)(CMBaseObjectRef);
	CFStringRef     (*copy_debug_description)(CMBaseObjectRef);
	OSStatus        (*copy_property)(CMBaseObjectRef, CFStringRef, CFAllocatorRef, void *);
	OSStatus        (*set_property)(CMBaseObjectRef, CFStringRef, CFTypeRef);
	OSStatus        (*notification_barrier)(CMBaseObjectRef);
	const void *    protocols;
	const void *    reserved;
};
struct encoder_class {
	uint64_t        version;                /* 3 */
	OSStatus        (*start_session)(CMBaseObjectRef, VTVideoEncoderSession, CMVideoDimensions, CFDictionaryRef);
	OSStatus        (*encode_frame)(CMBaseObjectRef, VTVideoEncoderFrame, CVPixelBufferRef, CMTime, CMTime, CFDictionaryRef, uint32_t *);
	OSStatus        (*complete_frames)(CMBaseObjectRef, CMTime);
	OSStatus        (*copy_supported)(CMBaseObjectRef, CFDictionaryRef *);
	const void *    others[20];             /* tiles, passes, several pictures at once: none of it */
};
struct vtable {
	const void *    reserved;
	const struct base_class *base;
	const struct encoder_class *derived;
	const void *    more;
};

static OSStatus (*derived_create)(CFAllocatorRef, const struct vtable *, CMBaseClassID, CMBaseObjectRef *);
static void *(*derived_storage)(CMBaseObjectRef);
static CMBaseClassID (*class_id)(void);
static OSStatus (*set_attributes)(VTVideoEncoderSession, CFDictionaryRef);
static OSStatus (*create_description)(VTVideoEncoderSession, CMVideoCodecType, int32_t, int32_t, CFDictionaryRef, CMVideoFormatDescriptionRef *);
static OSStatus (*emit)(VTVideoEncoderSession, VTVideoEncoderFrame, OSStatus, uint32_t, CMSampleBufferRef);

struct encoder {
	VTVideoEncoderSession session;
	CMVideoCodecType codec;
	CMVideoDimensions size;
	dispatch_queue_t taking;                /* what the unit has written, one picture after another */
	dispatch_semaphore_t places;
	pthread_mutex_t lock;                   /* the properties */
	CFMutableDictionaryRef properties;
	bool            rate_changed;
	struct video_unit unit;
	bool            open, broken, full_range;
	struct hakios_video_take early;         /* a picture taken that belongs to a later frame (bytes: there is one) */
	IOSurfaceRef    copy[PLACES];           /* made when the first picture has to be copied */
	unsigned        copies;
	CMVideoFormatDescriptionRef description;
	uint64_t        pictures, keys, dropped, failed, copied, bytes, busy_us, longest_us;
};

static void
say(const char *format, ...)
{
	char line[256];
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 1) n = sizeof(line) - 1;
	write(2, line, (size_t)n);
}

static uint64_t now_us(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000; }

static struct encoder *
of(CMBaseObjectRef o)
{
	return derived_storage(o);
}

/* ---- the properties -------------------------------------------------------------------------------- */

enum kind { NUMBER, TRUTH, TEXT, LIST };
struct property {
	const CFStringRef *name;
	enum kind kind;
	bool    fixed;                          /* read only */
};
/* The rate, the distance of the key pictures and the colours are used; the others are taken and kept, because a writer that is
 * refused one of them gives the whole file up. Pictures are never reordered. */
static const struct property properties[] = {
	{ &kVTCompressionPropertyKey_AverageBitRate, NUMBER, false },
	{ &kVTCompressionPropertyKey_ExpectedFrameRate, NUMBER, false },
	{ &kVTCompressionPropertyKey_MaxKeyFrameInterval, NUMBER, false },
	{ &kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, NUMBER, false },
	{ &kVTCompressionPropertyKey_ProfileLevel, TEXT, false },
	{ &kVTCompressionPropertyKey_H264EntropyMode, TEXT, false },
	{ &kVTCompressionPropertyKey_RealTime, TRUTH, false },
	{ &kVTCompressionPropertyKey_AllowFrameReordering, TRUTH, false },
	{ &kVTCompressionPropertyKey_AllowTemporalCompression, TRUTH, false },
	{ &kVTCompressionPropertyKey_AllowOpenGOP, TRUTH, false },
	{ &kVTCompressionPropertyKey_DataRateLimits, LIST, false },
	{ &kVTCompressionPropertyKey_Quality, NUMBER, false },
	{ &kVTCompressionPropertyKey_MaxFrameDelayCount, NUMBER, false },
	{ &kVTCompressionPropertyKey_ExpectedDuration, NUMBER, false },
	{ &kVTCompressionPropertyKey_SourceFrameCount, NUMBER, false },
	{ &kVTCompressionPropertyKey_ColorPrimaries, TEXT, false },
	{ &kVTCompressionPropertyKey_TransferFunction, TEXT, false },
	{ &kVTCompressionPropertyKey_YCbCrMatrix, TEXT, false },
	{ &kVTCompressionPropertyKey_NumberOfPendingFrames, NUMBER, true },
};

static const struct property *
property_of(CFStringRef name)
{
	for (size_t i = 0; name != NULL && i < sizeof(properties) / sizeof(properties[0]); i++) {
		if (CFEqual(*properties[i].name, name)) return &properties[i];
	}
	return NULL;
}

/* A name that is not among them: said, the first thirty times. */
static OSStatus
unknown(const char *what, CFStringRef name, OSStatus status)
{
	static unsigned said;
	char text[96] = "-";

	if (__atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 30) {
		if (name != NULL && CFGetTypeID(name) == CFStringGetTypeID()) CFStringGetCString(name, text, sizeof(text), kCFStringEncodingUTF8);
		say("hakios: video unit: %s %s: %d\n", what, text, (int)status);
	}
	return status;
}

static bool
fits(enum kind kind, CFTypeRef value)
{
	const CFTypeID is = CFGetTypeID(value);

	return kind == LIST ? is == CFArrayGetTypeID() : kind == TEXT ? is == CFStringGetTypeID() :
	    kind == TRUTH ? is == CFBooleanGetTypeID() : is == CFNumberGetTypeID();
}

static OSStatus
set_property(CMBaseObjectRef o, CFStringRef name, CFTypeRef value)
{
	struct encoder *e = of(o);
	const struct property *p = property_of(name);
	OSStatus status = noErr;

	if (p == NULL) return unknown("no property to set:", name, kVTPropertyNotSupportedErr);
	if (p->fixed) return unknown("read only:", name, kVTPropertyReadOnlyErr);
	if (value != NULL && !fits(p->kind, value)) return unknown("another kind of value for", name, kVTParameterErr);
	pthread_mutex_lock(&e->lock);
	if (e->properties == NULL) {
		status = kVTInvalidSessionErr;
	} else if (value != NULL) {
		CFDictionarySetValue(e->properties, name, value);
	} else {
		CFDictionaryRemoveValue(e->properties, name);
	}
	if (p->name == &kVTCompressionPropertyKey_AverageBitRate) e->rate_changed = true;
	pthread_mutex_unlock(&e->lock);
	return status;
}

static OSStatus
copy_property(CMBaseObjectRef o, CFStringRef name, CFAllocatorRef allocator, void *out)
{
	struct encoder *e = of(o);
	CFTypeRef value = NULL;

	if (out == NULL) return kVTParameterErr;
	*(CFTypeRef *)out = NULL;
	if (property_of(name) == NULL) return unknown("no property to read:", name, kVTPropertyNotSupportedErr);
	if (CFEqual(name, kVTCompressionPropertyKey_NumberOfPendingFrames)) {
		const int none = 0;

		value = CFNumberCreate(allocator, kCFNumberIntType, &none);
	} else {
		pthread_mutex_lock(&e->lock);
		if (e->properties != NULL) value = CFDictionaryGetValue(e->properties, name);
		if (value != NULL) CFRetain(value);
		pthread_mutex_unlock(&e->lock);
	}
	*(CFTypeRef *)out = value;
	return noErr;
}

static CFDictionaryRef supported;

static void
supported_make(void *none)
{
	CFMutableDictionaryRef all = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

	(void)none;
	for (size_t i = 0; i < sizeof(properties) / sizeof(properties[0]); i++) {
		const struct property *p = &properties[i];
		CFMutableDictionaryRef one = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

		if (p->kind == TRUTH || p->kind == NUMBER) {
			CFDictionarySetValue(one, kVTPropertyTypeKey, p->kind == TRUTH ? kVTPropertyType_Boolean : kVTPropertyType_Number);
		}
		CFDictionarySetValue(one, kVTPropertyReadWriteStatusKey, p->fixed ? kVTPropertyReadWriteStatus_ReadOnly : kVTPropertyReadWriteStatus_ReadWrite);
		if (!p->fixed) CFDictionarySetValue(one, kVTPropertyShouldBeSerializedKey, kCFBooleanTrue);
		CFDictionarySetValue(all, *p->name, one);
		CFRelease(one);
	}
	supported = all;
}

static OSStatus
copy_supported(CMBaseObjectRef o, CFDictionaryRef *out)
{
	static dispatch_once_t once;

	(void)o;
	dispatch_once_f(&once, NULL, supported_make);
	if (out != NULL) *out = CFRetain(supported);
	return noErr;
}

/* (with the lock held) */
static double
number(const struct encoder *e, CFStringRef name)
{
	CFTypeRef v = e->properties != NULL ? CFDictionaryGetValue(e->properties, name) : NULL;
	double d = 0;

	return v != NULL && CFNumberGetValue(v, kCFNumberDoubleType, &d) && d > 0 ? d : 0;
}

static CFTypeRef
text_or(const struct encoder *e, CFStringRef name, CFTypeRef other)
{
	CFTypeRef v = e->properties != NULL ? CFDictionaryGetValue(e->properties, name) : NULL;

	return v != NULL ? v : other;
}

/* ---- a picture given ---------------------------------------------------------------------------------- */

struct job {
	struct encoder *e;
	VTVideoEncoderFrame frame;
	CVPixelBufferRef picture;               /* held until it is encoded: the unit reads it where it is */
	CMTime  at, duration;
	uint64_t time, given;
};

static uint32_t aligned(uint32_t n, uint32_t to) { return (n + to - 1) & ~(to - 1); }

static OSStatus
unit_open(struct encoder *e, uint32_t stride, OSType format)
{
	double fps, rate, keys, seconds;
	int error;

	pthread_mutex_lock(&e->lock);
	fps = number(e, kVTCompressionPropertyKey_ExpectedFrameRate);
	rate = number(e, kVTCompressionPropertyKey_AverageBitRate);
	keys = number(e, kVTCompressionPropertyKey_MaxKeyFrameInterval);
	seconds = number(e, kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration);
	e->rate_changed = false;
	pthread_mutex_unlock(&e->lock);
	fps = fps < 1 || fps > 120 ? 30 : fps;
	if (rate < 50000) rate = (double)e->size.width * e->size.height * fps * (e->codec == kCMVideoCodecType_HEVC ? 0.1 : 0.15);
	if (seconds > 0 && (keys == 0 || seconds * fps < keys)) keys = seconds * fps;
	if (keys < 1 || keys > 1000) keys = fps;
	e->full_range = format == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
	error = video_unit_begin(&e->unit, e->codec == kCMVideoCodecType_HEVC ? HAKIOS_VIDEO_HEVC : HAKIOS_VIDEO_H264, (uint32_t)e->size.width,
	    (uint32_t)e->size.height, stride, (uint32_t)(fps * 1000), (uint32_t)MIN(rate, 100000000), (uint32_t)keys);
	say("hakios: video unit: a session of %dx%d, %s, %.0f bits a second, %.3g pictures, a key picture every %.0f: %s\n", e->size.width, e->size.height,
	    e->codec == kCMVideoCodecType_HEVC ? "HEVC" : "H.264", rate, fps, keys, error != 0 ? strerror(error) : "begun");
	e->open = error == 0;
	return error == 0 ? noErr : kVTVideoEncoderNotAvailableNowErr;
}

/* A surface as the unit reads it: both planes' lines of `stride' bytes, each plane from a page on. */
static IOSurfaceRef
surface_make(const struct encoder *e, uint32_t stride, OSType format)
{
	const uint32_t w = (uint32_t)e->size.width, h = (uint32_t)e->size.height, lines = aligned(h, 32), colour_lines = aligned(h / 2, 16);
	const uint32_t colour_at = aligned(stride * lines, 16384);
	CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFMutableArrayRef planes = CFArrayCreateMutable(NULL, 2, &kCFTypeArrayCallBacks);
	IOSurfaceRef s;

	for (unsigned i = 0; i < 3; i++) {
		const struct { CFStringRef key; uint32_t value; } plane[] = {
			{ kIOSurfacePlaneWidth, w >> i }, { kIOSurfacePlaneHeight, h >> i }, { kIOSurfacePlaneBytesPerRow, stride },
			{ kIOSurfacePlaneOffset, i ? colour_at : 0 }, { kIOSurfacePlaneSize, stride * (i ? colour_lines : lines) }, { kIOSurfacePlaneBytesPerElement, 1 + i },
		}, whole[] = {
			{ kIOSurfaceWidth, w }, { kIOSurfaceHeight, h }, { kIOSurfacePixelFormat, format }, { kIOSurfaceAllocSize, colour_at + stride * colour_lines },
		};
		CFMutableDictionaryRef to = i < 2 ? CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks) : d;

		for (size_t k = 0; k < (i < 2 ? sizeof(plane) / sizeof(plane[0]) : sizeof(whole) / sizeof(whole[0])); k++) {
			const int32_t value = (int32_t)(i < 2 ? plane[k].value : whole[k].value);
			CFNumberRef v = CFNumberCreate(NULL, kCFNumberSInt32Type, &value);

			CFDictionarySetValue(to, i < 2 ? plane[k].key : whole[k].key, v);
			CFRelease(v);
		}
		if (i < 2) {
			CFArrayAppendValue(planes, to);
			CFRelease(to);
		}
	}
	CFDictionarySetValue(d, kIOSurfacePlaneInfo, planes);
	s = IOSurfaceCreate(d);
	CFRelease(planes);
	CFRelease(d);
	return s;
}

/* The one copy there may be. The places go round: whoever had this one is encoded, or there would be no place. */
static IOSurfaceRef
picture_copy(struct encoder *e, CVPixelBufferRef picture, const char *why)
{
	const unsigned i = e->copies++ % PLACES;
	const uint32_t stride = e->unit.asked.stride;

	if (e->copied++ == 0) {
		say("hakios: video unit: pictures of %zu and %zu bytes a line are copied, %u bytes each: %s\n", CVPixelBufferGetBytesPerRowOfPlane(picture, 0),
		    CVPixelBufferGetBytesPerRowOfPlane(picture, 1), (uint32_t)(e->size.width * e->size.height * 3 / 2), why);
	}
	if (e->copy[i] == NULL && (e->copy[i] = surface_make(e, stride, CVPixelBufferGetPixelFormatType(picture))) == NULL) return NULL;
	if (CVPixelBufferLockBaseAddress(picture, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return NULL;
	IOSurfaceLock(e->copy[i], 0, NULL);
	for (unsigned p = 0; p < 2; p++) {
		const uint8_t *from = CVPixelBufferGetBaseAddressOfPlane(picture, p);
		uint8_t *to = IOSurfaceGetBaseAddressOfPlane(e->copy[i], p);
		const size_t row = CVPixelBufferGetBytesPerRowOfPlane(picture, p);

		for (int32_t y = 0; y < e->size.height >> p; y++) memcpy(to + (size_t)y * stride, from + (size_t)y * row, (size_t)e->size.width);
	}
	IOSurfaceUnlock(e->copy[i], 0, NULL);
	CVPixelBufferUnlockBaseAddress(picture, kCVPixelBufferLock_ReadOnly);
	return e->copy[i];
}

static int
unit_give(struct encoder *e, const struct job *j, bool key)
{
	IOSurfaceRef s = CVPixelBufferGetIOSurface(j->picture);
	const uint32_t stride = e->unit.asked.stride;
	const char *why = s == NULL ? "they are in no surface" : IOSurfaceGetBytesPerRowOfPlane(s, 0) != stride || IOSurfaceGetBytesPerRowOfPlane(s, 1) != stride ?
	    "the lines are not the unit's" : NULL;
	int error = EOPNOTSUPP;

	for (unsigned tries = 0; why == NULL && tries < 200; tries++) {
		error = video_unit_give(&e->unit, IOSurfaceGetID(s), key, j->time);
		if (error != EAGAIN) break;
		usleep(1000);                   /* (its message that a place is free is a moment behind) */
	}
	if (why == NULL && error != EOPNOTSUPP && error != EINVAL) return error;
	s = picture_copy(e, j->picture, why != NULL ? why : "the unit cannot read them where they are");
	if (s == NULL) return ENOMEM;
	for (unsigned tries = 0; tries < 200; tries++) {
		error = video_unit_give(&e->unit, IOSurfaceGetID(s), key, j->time);
		if (error != EAGAIN) break;
		usleep(1000);
	}
	return error;
}

/* ---- a picture taken --------------------------------------------------------------------------------- */

/* The track's description: the parameters the first key picture brought, the colours, and what the session adds of its own. */
static OSStatus
describe(struct encoder *e, const struct video_parts *p)
{
	const bool hevc = e->codec == kCMVideoCodecType_HEVC;
	const unsigned first = hevc ? 0 : 1, count = VIDEO_PARAMETERS - first;
	const uint8_t *at[VIDEO_PARAMETERS];
	size_t size[VIDEO_PARAMETERS];
	CMVideoFormatDescriptionRef plain = NULL;
	OSStatus status;

	for (unsigned i = 0; i < count; i++) {
		at[i] = p->parameter[first + i].at;
		size[i] = p->parameter[first + i].bytes;
		if (size[i] == 0) return kVTVideoEncoderMalfunctionErr;
	}
	status = hevc ? CMVideoFormatDescriptionCreateFromHEVCParameterSets(NULL, count, at, size, 4, NULL, &plain) :
	    CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, count, at, size, 4, &plain);
	if (status != noErr) return status;
	CFTypeRef atoms = CMFormatDescriptionGetExtension(plain, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);

	pthread_mutex_lock(&e->lock);
	const void *names[] = { kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms, kCMFormatDescriptionExtension_ColorPrimaries,
		kCMFormatDescriptionExtension_TransferFunction, kCMFormatDescriptionExtension_YCbCrMatrix, kCMFormatDescriptionExtension_FullRangeVideo };
	const void *values[] = { atoms, text_or(e, kVTCompressionPropertyKey_ColorPrimaries, kCMFormatDescriptionColorPrimaries_ITU_R_709_2),
		text_or(e, kVTCompressionPropertyKey_TransferFunction, kCMFormatDescriptionTransferFunction_ITU_R_709_2),
		text_or(e, kVTCompressionPropertyKey_YCbCrMatrix, kCMFormatDescriptionYCbCrMatrix_ITU_R_709_2), e->full_range ? kCFBooleanTrue : kCFBooleanFalse };
	CFDictionaryRef extensions = atoms == NULL ? NULL : CFDictionaryCreate(NULL, names, values, sizeof(names) / sizeof(names[0]),
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	pthread_mutex_unlock(&e->lock);
	status = extensions == NULL ? kVTVideoEncoderMalfunctionErr :
	    create_description(e->session, e->codec, e->size.width, e->size.height, extensions, &e->description);
	if (extensions != NULL) CFRelease(extensions);
	CFRelease(plain);
	return status;
}

static OSStatus
wrap(struct encoder *e, const struct job *j, const struct hakios_video_take *t, CMSampleBufferRef *out)
{
	const CMSampleTimingInfo timing = { .duration = j->duration, .presentationTimeStamp = j->at, .decodeTimeStamp = kCMTimeInvalid };
	const bool key = (t->flags & HAKIOS_VIDEO_KEY) != 0;
	uint8_t *ready = malloc(t->bytes + 64);
	struct video_parts p;
	CMBlockBufferRef block = NULL;
	OSStatus status;
	size_t size;

	if (ready == NULL || !video_to_lengths(e->codec == kCMVideoCodecType_HEVC, e->unit.room, t->bytes, ready, t->bytes + 64, &p) ||
	    (e->description == NULL && describe(e, &p) != noErr)) {
		free(ready);
		return kVTVideoEncoderMalfunctionErr;
	}
	size = p.bytes;
	/* (the block has the memory from here on, and frees it) */
	status = CMBlockBufferCreateWithMemoryBlock(NULL, ready, t->bytes + 64, kCFAllocatorMalloc, NULL, 0, size, 0, &block);
	if (status != noErr) {
		free(ready);
		return status;
	}
	status = CMSampleBufferCreateReady(NULL, block, e->description, 1, 1, &timing, 1, &size, out);
	CFRelease(block);
	if (status != noErr) return status;
	CFArrayRef each = CMSampleBufferGetSampleAttachmentsArray(*out, true);
	if (each != NULL && CFArrayGetCount(each) == 1) {
		CFMutableDictionaryRef a = (CFMutableDictionaryRef)(uintptr_t)CFArrayGetValueAtIndex(each, 0);

		if (!key) CFDictionarySetValue(a, kCMSampleAttachmentKey_NotSync, kCFBooleanTrue);
		CFDictionarySetValue(a, kCMSampleAttachmentKey_DependsOnOthers, key ? kCFBooleanFalse : kCFBooleanTrue);
	}
	return noErr;
}

static void
take(void *job)
{
	struct job *j = job;
	struct encoder *e = j->e;
	struct hakios_video_take t = e->early;
	CMSampleBufferRef sample = NULL;
	OSStatus status = noErr;
	bool left_out = false;
	int error = 0;

	e->early.bytes = 0;
	if (e->broken) {
		error = EIO;
	} else if (t.bytes == 0) {
		error = video_unit_take(&e->unit, TAKE_MS, &t);
	}
	if (error != 0) {
		if (!e->broken) say("hakios: video unit: picture %llu does not come: %s\n", (unsigned long long)e->pictures, strerror(error));
		e->broken = true;               /* (what was given is lost with it: no picture is taken for another) */
		e->failed++;
		status = kVTVideoEncoderMalfunctionErr;
	} else if (t.time != j->time) {
		left_out = true;                /* (the unit's rate control has left this one out: what came is a later one's) */
		e->early = t;
		e->dropped++;
	} else {
		const uint64_t took = now_us() - j->given;

		status = wrap(e, j, &t, &sample);
		e->failed += status != noErr;
		e->keys += (t.flags & HAKIOS_VIDEO_KEY) != 0;
		e->bytes += t.bytes;
		e->busy_us += took;
		e->longest_us = MAX(e->longest_us, took);
	}
	const OSStatus given = emit(e->session, j->frame, status, left_out ? kVTEncodeInfo_FrameDropped : 0, sample);

	if (e->pictures++ == 0) say("hakios: video unit: the first picture: %d, %u bytes, given on: %d\n", (int)status, t.bytes, (int)given);
	if (sample != NULL) CFRelease(sample);
	CVPixelBufferRelease(j->picture);
	dispatch_semaphore_signal(e->places);
	free(j);
}

static OSStatus
encode_frame(CMBaseObjectRef o, VTVideoEncoderFrame frame, CVPixelBufferRef picture, CMTime at, CMTime duration, CFDictionaryRef options, uint32_t *flags)
{
	struct encoder *e = of(o);
	const OSType format = picture != NULL ? CVPixelBufferGetPixelFormatType(picture) : 0;
	CFTypeRef key = options != NULL ? CFDictionaryGetValue(options, kVTEncodeFrameOptionKey_ForceKeyFrame) : NULL;
	struct job *j;
	int error;

	if (e->session == NULL || e->taking == NULL) return kVTInvalidSessionErr;
	if ((format != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange && format != kCVPixelFormatType_420YpCbCr8BiPlanarFullRange) ||
	    CVPixelBufferGetWidth(picture) != (size_t)e->size.width || CVPixelBufferGetHeight(picture) != (size_t)e->size.height) {
		return kVTParameterErr;
	}
	if (!e->open) {
		const size_t row = CVPixelBufferGetBytesPerRowOfPlane(picture, 0);
		const bool good = (row & 127) == 0 && row >= (size_t)e->size.width && row <= 8192 && CVPixelBufferGetBytesPerRowOfPlane(picture, 1) == row;
		const OSStatus status = e->broken ? kVTVideoEncoderMalfunctionErr : unit_open(e, good ? (uint32_t)row : aligned((uint32_t)e->size.width, 128), format);

		if (status != noErr) {
			e->broken = true;
			return status;
		}
	}
	if ((j = calloc(1, sizeof(*j))) == NULL) return kVTAllocationFailedErr;
	*j = (struct job) { .e = e, .frame = frame, .picture = CVPixelBufferRetain(picture), .at = at, .duration = duration };
	j->time = (uint64_t)CMTimeConvertScale(at, 1000000, kCMTimeRoundingMethod_RoundTowardZero).value;
	dispatch_semaphore_wait(e->places, DISPATCH_TIME_FOREVER);
	pthread_mutex_lock(&e->lock);
	const double rate = e->rate_changed ? number(e, kVTCompressionPropertyKey_AverageBitRate) : 0;
	e->rate_changed = false;
	pthread_mutex_unlock(&e->lock);
	if (rate >= 50000) (void)video_unit_rate(&e->unit, (uint32_t)MIN(rate, 100000000));
	j->given = now_us();
	error = e->broken ? EIO : unit_give(e, j, key != NULL && CFEqual(key, kCFBooleanTrue));
	if (error != 0) {
		if (e->failed++ == 0) say("hakios: video unit: a picture is not taken: %s\n", strerror(error));
		dispatch_semaphore_signal(e->places);
		CVPixelBufferRelease(j->picture);
		free(j);
		return kVTVideoEncoderMalfunctionErr;
	}
	dispatch_async_f(e->taking, j, take);
	if (flags != NULL) *flags |= kVTEncodeInfo_Asynchronous;
	return noErr;
}

static void
nothing(void *none)
{
	(void)none;
}

/* Pictures come out in their order, so whichever time is asked for, all that are in are finished. */
static OSStatus
complete_frames(CMBaseObjectRef o, CMTime until)
{
	struct encoder *e = of(o);

	(void)until;
	if (e->taking != NULL) dispatch_sync_f(e->taking, NULL, nothing);
	return noErr;
}

static OSStatus
start_session(CMBaseObjectRef o, VTVideoEncoderSession session, CMVideoDimensions size, CFDictionaryRef source)
{
	struct encoder *e = of(o);
	const int32_t formats[] = { kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, kCVPixelFormatType_420YpCbCr8BiPlanarFullRange }, row = 128, plane = 16384;
	OSStatus status;

	(void)source;
	e->session = session;
	e->size = size;
	CFNumberRef one[] = { CFNumberCreate(NULL, kCFNumberSInt32Type, &formats[0]), CFNumberCreate(NULL, kCFNumberSInt32Type, &formats[1]) };
	CFNumberRef w = CFNumberCreate(NULL, kCFNumberSInt32Type, &size.width), h = CFNumberCreate(NULL, kCFNumberSInt32Type, &size.height),
	    r = CFNumberCreate(NULL, kCFNumberSInt32Type, &row), p = CFNumberCreate(NULL, kCFNumberSInt32Type, &plane);
	CFArrayRef list = CFArrayCreate(NULL, (const void **)one, 2, &kCFTypeArrayCallBacks);
	CFDictionaryRef empty = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	const void *names[] = { kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey, kCVPixelBufferHeightKey, kCVPixelBufferBytesPerRowAlignmentKey,
		kCVPixelBufferPlaneAlignmentKey, kCVPixelBufferIOSurfacePropertiesKey };
	const void *values[] = { list, w, h, r, p, empty };
	CFDictionaryRef wanted = CFDictionaryCreate(NULL, names, values, 6, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

	status = set_attributes(session, wanted);
	CFRelease(wanted), CFRelease(empty), CFRelease(list), CFRelease(p), CFRelease(r), CFRelease(h), CFRelease(w), CFRelease(one[1]), CFRelease(one[0]);
	say("hakios: video unit: %dx%d of %s asked for: %d\n", size.width, size.height, e->codec == kCMVideoCodecType_HEVC ? "HEVC" : "H.264", (int)status);
	return status;
}

/* ---- the object ------------------------------------------------------------------------------------ */

static OSStatus
invalidate(CMBaseObjectRef o)
{
	struct encoder *e = of(o);

	if (e->taking != NULL) dispatch_sync_f(e->taking, NULL, nothing);
	if (e->open) {
		const uint64_t good = MAX(1, e->pictures - MIN(e->pictures, e->dropped + e->failed));

		say("hakios: video unit: %llu pictures of %dx%d (%llu keys, %llu left out, %llu failed, %llu copied), %llu bytes, %.1f ms each, the longest %.1f\n",
		    (unsigned long long)e->pictures, e->size.width, e->size.height, (unsigned long long)e->keys, (unsigned long long)e->dropped,
		    (unsigned long long)e->failed, (unsigned long long)e->copied, (unsigned long long)e->bytes, e->busy_us / 1000.0 / good, e->longest_us / 1000.0);
		e->open = false;
	}
	video_unit_close(&e->unit);
	e->session = NULL;
	for (unsigned i = 0; i < PLACES; i++) {
		if (e->copy[i] != NULL) CFRelease(e->copy[i]);
		e->copy[i] = NULL;
	}
	if (e->description != NULL) CFRelease(e->description);
	e->description = NULL;
	return noErr;
}

static void
finalize(CMBaseObjectRef o)
{
	struct encoder *e = of(o);

	invalidate(o);
	if (e->taking != NULL) dispatch_release(e->taking);
	if (e->places != NULL) dispatch_release(e->places);
	if (e->properties != NULL) CFRelease(e->properties);
	e->properties = NULL;
	pthread_mutex_destroy(&e->lock);
}

static CFStringRef
describe_object(CMBaseObjectRef o)
{
	return CFStringCreateWithFormat(NULL, NULL, CFSTR("<HakiosVideoUnit %p>"), (void *)o);
}

static const struct base_class base = {
	.version = 1, .storage_size = sizeof(struct encoder), .invalidate = invalidate, .finalize = finalize, .copy_debug_description = describe_object,
	.copy_property = copy_property, .set_property = set_property,
};
static const struct encoder_class derived = {
	.version = 3, .start_session = start_session, .encode_frame = encode_frame, .complete_frames = complete_frames, .copy_supported = copy_supported,
};
static const struct vtable table = { .base = &base, .derived = &derived };

static OSStatus
create_instance(CMVideoCodecType codec, CFAllocatorRef allocator, CMBaseObjectRef *out)
{
	CMBaseObjectRef o = NULL;
	struct encoder *e;
	OSStatus status;

	struct video_unit unit;
	int error;

	if (out == NULL) return kVTParameterErr;
	/* (the unit is had here, or it is not: VideoToolbox then takes the next encoder on its list, the one in software) */
	if ((error = video_unit_have(&unit)) != 0) {
		say("hakios: video unit: not to be had: %s\n", strerror(error));
		return kVTVideoEncoderNotAvailableNowErr;
	}
	if ((status = derived_create(allocator, &table, class_id(), &o)) != noErr) {
		video_unit_close(&unit);
		return status;
	}
	e = of(o);
	e->codec = codec;
	e->unit = unit;
	pthread_mutex_init(&e->lock, NULL);
	e->properties = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	e->taking = dispatch_queue_create("com.hakios.video-unit", DISPATCH_QUEUE_SERIAL);
	e->places = dispatch_semaphore_create(PLACES);
	*out = o;
	return noErr;
}

static OSStatus (*register_encoder)(CMVideoCodecType, CFDictionaryRef, void *);

/* For 'avc1' and 'hvc1', where the kernel offers the unit: preferred to what the system has in software. Who may open it is asked
 * when one is made: a program's own list needs the encoder there, and videocodecd is the one that opens it. */
static const char *
unit_register(void)
{
	static const CMVideoCodecType codecs[] = { kCMVideoCodecType_H264, kCMVideoCodecType_HEVC };
	/* What an encoder is ranked by: a higher rating first, then hardware, then the name. (The public keys, kVTVideoEncoderList_...,
	 * are for the list a program is given, and count for nothing here.) */
	const CFStringRef *rating_key = dlsym(RTLD_DEFAULT, "kVTVideoEncoder_Rating");
	const CFStringRef *hardware_key = dlsym(RTLD_DEFAULT, "kVTVideoEncoder_IsHardwareAccelerated");
	char path[32];
	const int first = 10000;

	snprintf(path, sizeof(path), HAKIOS_VIDEO_DEVICE, 0);
	if (access(path, F_OK) != 0) return "there is no video unit, or venus=2 is not asked for";
	derived_create = dlsym(RTLD_DEFAULT, "CMDerivedObjectCreate");
	derived_storage = dlsym(RTLD_DEFAULT, "CMBaseObjectGetDerivedStorage");
	class_id = dlsym(RTLD_DEFAULT, "VTVideoEncoderGetClassID");
	set_attributes = dlsym(RTLD_DEFAULT, "VTEncoderSessionSetPixelBufferAttributes");
	create_description = dlsym(RTLD_DEFAULT, "VTEncoderSessionCreateVideoFormatDescription");
	emit = dlsym(RTLD_DEFAULT, "VTEncoderSessionEmitEncodedFrame");
	if (derived_create == NULL || derived_storage == NULL || class_id == NULL || set_attributes == NULL || create_description == NULL ||
	    emit == NULL || rating_key == NULL || hardware_key == NULL) {
		return "not the video unit: VideoToolbox has not what it needs";
	}
	for (unsigned i = 0; i < 2; i++) {
		const bool hevc = codecs[i] == kCMVideoCodecType_HEVC;
		CFNumberRef rating = CFNumberCreate(NULL, kCFNumberSInt32Type, &first);
		const void *names[] = { kVTVideoEncoderList_EncoderID, kVTVideoEncoderList_EncoderName, kVTVideoEncoderList_IsHardwareAccelerated,
			*hardware_key, *rating_key };
		const void *values[] = { hevc ? CFSTR("com.hakios.videoencoder.venus.hevc") : CFSTR("com.hakios.videoencoder.venus.avc"),
			hevc ? CFSTR("HEVC (the phone's video unit)") : CFSTR("H.264 (the phone's video unit)"), kCFBooleanTrue, kCFBooleanTrue, rating };
		CFDictionaryRef info = CFDictionaryCreate(NULL, names, values, 5, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		const OSStatus status = register_encoder(codecs[i], info, (void *)create_instance);

		CFRelease(info);
		CFRelease(rating);
		if (status != noErr) return "not the video unit: VideoToolbox does not take it";
	}
	return "H.264 and HEVC by the video unit";
}

/* HEIC is HEVC, and VCPHEVC.videocodec has an encoder that its own VCPHEVCRegisterEncoder, an empty function, leaves out. */
static OSStatus
software_create(CMVideoCodecType codec, CFAllocatorRef allocator, CMBaseObjectRef *out)
{
	static OSStatus (*create)(CMVideoCodecType, CFAllocatorRef, CMBaseObjectRef *);
	static dispatch_once_t once;

	dispatch_once(&once, ^{
		void *software = dlopen("/System/Library/VideoCodecs/VCPHEVC.videocodec", RTLD_NOW | RTLD_LOCAL);

		create = software != NULL ? dlsym(software, "HEVCVideoEncoder_CreateInstance") : NULL;
		if (create == NULL) say("hakios: %s: no HEVC encoder in software\n", getprogname());
	});
	return create != NULL ? create(codec, allocator, out) : kVTCouldNotFindVideoEncoderErr;
}

static OSStatus
software_register(void)
{
	const void *names[] = { kVTVideoEncoderList_EncoderID, kVTVideoEncoderList_EncoderName, kVTVideoEncoderList_IsHardwareAccelerated };
	const void *values[] = { CFSTR("com.apple.videotoolbox.videoencoder.hevc.vcp"), CFSTR("HEVC (VCPHEVC, software)"), kCFBooleanFalse };
	CFDictionaryRef info = CFDictionaryCreate(NULL, names, values, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	const OSStatus status = register_encoder(kCMVideoCodecType_HEVC, info, (void *)software_create);

	CFRelease(info);
	return status;
}

__attribute__((visibility("default"))) void H264H7EncoderRegister(void);

/* What VideoToolbox calls, under the name it calls it by. */
void
H264H7EncoderRegister(void)
{
	OSStatus software;
	const char *unit;

	register_encoder = dlsym(RTLD_DEFAULT, "VTRegisterVideoEncoderWithInfo");
	if (register_encoder == NULL) {
		say("hakios: %s: no encoder registered: VideoToolbox without VTRegisterVideoEncoderWithInfo\n", getprogname());
		return;
	}
	software = software_register();
	unit = unit_register();
	say("hakios: %s: encoders: %s; HEVC in software (%d)\n", getprogname(), unit, (int)software);
}
