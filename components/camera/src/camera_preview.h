/*
 * The preview's road to the screen. Included by inject_capture.c, after replace().
 *
 * Camera.app's viewfinder on iOS 27 is an AVSpatialOverCaptureVideoPreviewLayer, as Magnifier's on 16.5. For that
 * layer AVFoundation may request a primary capture rect. The source can
 * independently ask for spatial over-capture. A queue fence is a third
 * decision. Observe it without ever acknowledging a fence on the app's behalf.
 *
 * Only where the one-camera board is (hakios_camera_single_live()). Boot argument cam_noprimary=0: the flag as asked.
 *
 * And what the preview's last node does with its frames is said, a few lines a session: the surface, how light the
 * picture is (64 of its luma samples, read in place), and the node's own counters.
 */
#ifndef HAKIOS_CAMERA_PREVIEW_H
#define HAKIOS_CAMERA_PREVIEW_H

#include <CoreVideo/CoreVideo.h>
#include <IOSurface/IOSurfaceRef.h>
#include <stdlib.h>
#include <sys/sysctl.h>
#include "camera_live.h"

#define PRIMARY_RECT "primaryCaptureRectModificationEnabled"

typedef BOOL (*preview_flag_fn)(id, SEL);
typedef void (*preview_render_fn)(id, SEL, void *, id);

static struct {
	Class cls;
	preview_flag_fn was;
} primary_rects[8];
static unsigned primary_rect_count;
static bool preview_trace;
static preview_render_fn was_sink_render;

/* a word of the kernel's boot arguments, whole: "cam_noprimary=0" is not in "xcam_noprimary=0" nor "cam_noprimary=01" */
static bool
preview_boot_word(const char *args, const char *word)
{
	size_t length = strlen(word);

	for (const char *at = args; (at = strstr(at, word)) != NULL; at += length) {
		if ((at == args || at[-1] == ' ') && (at[length] == '\0' || at[length] == ' ')) {
			return true;
		}
	}
	return false;
}

static BOOL
no_primary_rect(id self, SEL selector)
{
	static bool told;
	preview_flag_fn was = NULL;

	for (Class c = object_getClass(self); c != Nil && was == NULL; c = class_getSuperclass(c)) {
		for (unsigned i = 0; i < primary_rect_count; i++) {
			if (primary_rects[i].cls == c) {
				was = primary_rects[i].was;
				break;
			}
		}
	}
	BOOL asked = was != NULL ? was(self, selector) : NO;

	static unsigned calls;
	bool live = hakios_camera_single_live();
	if (preview_trace && __atomic_fetch_add(&calls, 1, __ATOMIC_RELAXED) < 16)
		say("hakios: cameracaptured: IMX582 preview primary asked=%d live=%d\n", !!asked, live);
	if (!asked || !live) {
		return asked;
	}
	if (!__atomic_exchange_n(&told, true, __ATOMIC_RELAXED)) {
		say("hakios: cameracaptured: IMX582 preview asked for a primary capture rect (%s): answered NO, a plain preview\n",
		    object_getClassName(self));
	}
	return NO;
}

/* one line of the node's numbers whose names say something about its queue, its frames or its fence */
static void
preview_numbers(id node, unsigned long frame)
{
	char line[230];
	size_t at = 0;
	unsigned count = 0;
	Ivar *ivars = class_copyIvarList(object_getClass(node), &count);

	for (unsigned i = 0; i < count; i++) {
		static const char *const words[] = { "ueue", "Frame", "frame", "ence", "Display", "display", "otation", "imensions" };
		const char *name = ivar_getName(ivars[i]), *type = ivar_getTypeEncoding(ivars[i]);
		const char *p = (const char *)node + ivar_getOffset(ivars[i]);
		char value[40] = "";
		bool wanted = false;

		for (unsigned w = 0; name != NULL && w < sizeof(words) / sizeof(words[0]); w++) {
			wanted = wanted || strstr(name, words[w]) != NULL;
		}
		if (!wanted || type == NULL) {
			continue;
		}
		switch (type[0]) {
		case 'B': case 'c': case 'C': snprintf(value, sizeof(value), "%d", *(const signed char *)p); break;
		case 'i': snprintf(value, sizeof(value), "%d", *(const int *)p); break;
		case 'I': snprintf(value, sizeof(value), "%u", *(const unsigned *)p); break;
		case 'q': case 'l': snprintf(value, sizeof(value), "%lld", *(const long long *)p); break;
		case 'Q': case 'L': snprintf(value, sizeof(value), "%llu", *(const unsigned long long *)p); break;
		case 'd': snprintf(value, sizeof(value), "%.3f", *(const double *)p); break;
		case 'f': snprintf(value, sizeof(value), "%.3f", (double)*(const float *)p); break;
		default: continue;
		}
		size_t need = strlen(name) + strlen(value) + 2;

		if (at > 0 && at + need >= 170) {
			say("hakios: cameracaptured: preview %lu:%s\n", frame, line);
			at = 0;
		}
		if (need < sizeof(line) - at) {
			at += (size_t)snprintf(line + at, sizeof(line) - at, " %s=%s", name, value);
		}
	}
	if (at > 0) {
		say("hakios: cameracaptured: preview %lu:%s\n", frame, line);
	}
	free(ivars);
}

static void
preview_picture(void *sample_buffer, unsigned long frame)
{
	CVImageBufferRef image = CMSampleBufferGetImageBuffer((CMSampleBufferRef)sample_buffer);

	if (image == NULL || CFGetTypeID(image) != CVPixelBufferGetTypeID()) {
		say("hakios: cameracaptured: preview %lu: a sample without a picture\n", frame);
		return;
	}
	IOSurfaceRef surface = CVPixelBufferGetIOSurface(image);
	uint32_t f = CVPixelBufferGetPixelFormatType(image);
	size_t width = CVPixelBufferGetWidth(image), height = CVPixelBufferGetHeight(image);
	unsigned low = 255, high = 0, sum = 0, n = 0;

	/* (luma of 8-bit two-plane pictures only; the lock is for reading, nothing is copied) */
	if ((f == '420f' || f == '420v') && CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess) {
		const uint8_t *luma = CVPixelBufferGetBaseAddressOfPlane(image, 0);
		size_t stride = CVPixelBufferGetBytesPerRowOfPlane(image, 0);

		for (unsigned i = 0; luma != NULL && i < 64; i++) {
			unsigned v = luma[(i / 8 * 2 + 1) * height / 16 * stride + (i % 8 * 2 + 1) * width / 16];

			low = v < low ? v : low, high = v > high ? v : high, sum += v, n++;
		}
		CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
	}
	say("hakios: cameracaptured: preview %lu: surface %u %zux%zu %c%c%c%c, luma %u to %u, mean %u (%u samples)\n", frame,
	    surface != NULL ? IOSurfaceGetID(surface) : 0, width, height, (int)(f >> 24 & 255), (int)(f >> 16 & 255),
	    (int)(f >> 8 & 255), (int)(f & 255), n ? low : 0, high, n ? sum / n : 0, n);
}

static void
preview_sink_render(id self, SEL selector, void *sample_buffer, id input)
{
	static unsigned long frames;
	static unsigned said;
	unsigned long frame = __atomic_add_fetch(&frames, 1, __ATOMIC_RELAXED);
	bool tell = (frame <= 2 || frame % 100 == 0) && hakios_camera_single_live() &&
	    __atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 24;

	if (tell && sample_buffer != NULL) {
		preview_picture(sample_buffer, frame);
	}
	if (graph_observe && hakios_camera_single_live()) {
		live_render(self, selector, sample_buffer, input, was_sink_render);
	} else {
		was_sink_render(self, selector, sample_buffer, input);
	}
	if (tell) {
		preview_numbers(self, frame);
	}
}

/* Trace graph construction separately from sample delivery. A setter call
 * is evidence of a request, not of a frame reaching the display. */
static IMP was_fence, was_first;
static void
preview_flag_trace(id node, SEL cmd, BOOL requested, IMP saved, const char *what)
{
	static unsigned lines;
	if (hakios_camera_single_live() && __atomic_fetch_add(&lines, 1, __ATOMIC_RELAXED) < 16)
		say("hakios: cameracaptured: IMX582 preview %s=%d\n", what, !!requested);
	((void (*)(id, SEL, BOOL))saved)(node, cmd, requested);
}

static void
preview_fence(id node, SEL cmd, BOOL requested)
{
	preview_flag_trace(node, cmd, requested, was_fence, "queueFence");
}

static void
preview_first(id node, SEL cmd, BOOL requested)
{
	preview_flag_trace(node, cmd, requested, was_first, "stitcherWait");
}

/* every class of the capture stack that answers the flag itself: the name of the one that is asked may move */
static void
preview_hooks(void)
{
	char args[2048] = "";
	size_t size = sizeof(args) - 1;
	Class sink = objc_getClass("BWImageQueueSinkNode");
	const char *image = sink != Nil ? class_getImageName(sink) : NULL;
	bool have_args = sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0;
	bool off = have_args && preview_boot_word(args, "cam_noprimary=0");
	bool pair = have_args && preview_boot_word(args, "cam_noover=1");
	bool sink_disabled = false;
	unsigned count = 0;
	const char **names = image != NULL && !off ? objc_copyClassNamesForImage(image, &count) : NULL;
	SEL flag = sel_registerName(PRIMARY_RECT);
	IMP was;

	preview_trace = have_args && preview_boot_word(args, "cam_preview_trace=1");
	for (unsigned i = 0; i < count && primary_rect_count < sizeof(primary_rects) / sizeof(primary_rects[0]); i++) {
		Class cls = objc_getClass(names[i]);
		Method m = cls != Nil ? class_getInstanceMethod(cls, flag) : NULL;

		/* (its own method, not its superclass's) */
		if (m == NULL || m == class_getInstanceMethod(class_getSuperclass(cls), flag) || !types_are(m, "B@:")) {
			continue;
		}
		primary_rects[primary_rect_count].cls = cls;
		primary_rects[primary_rect_count].was = (preview_flag_fn)method_getImplementation(m);
		primary_rect_count++;
		if (!strcmp(names[i], "FigCaptureVideoPreviewSinkConfiguration")) sink_disabled = true;
		method_setImplementation(m, (IMP)no_primary_rect);
		say("hakios: cameracaptured: the preview's primary capture rect is %s's to answer\n", names[i]);
	}
	free(names);
	if (primary_rect_count == 0) {
		say("hakios: cameracaptured: the preview's primary capture rect left as asked%s\n", off ? " (cam_noprimary=0)" : ": nobody answers it");
	}
	if (pair) {
		bool active = install_plain_source(true, sink_disabled);
		say("hakios: cameracaptured: preview pair=%d primary=%d\n", active, sink_disabled);
	}
	if (preview_trace) {
		replace("BWImageQueueSinkNode", "setFenceSupportEnabled:", "v@:B", (IMP)preview_fence, &was_fence);
		replace("BWPreviewStitcherNode", "setWaitsForFencedUpdateBeforeFirstEmit:", "v@:B", (IMP)preview_first, &was_first);
	}
	if (replace("BWImageQueueSinkNode", "renderSampleBuffer:forInput:", "v@:^{}@", (IMP)preview_sink_render, &was)) {
		was_sink_render = (preview_render_fn)was;
	}
#ifdef __OBJC__
	if (have_args && preview_boot_word(args, "cam_graph_trace=1"))
		live_install(was_sink_render != NULL);
#endif
}
#endif
