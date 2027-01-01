/*
 * video_check CODEC WIDTH HEIGHT PICTURES [BITS A SECOND]: the video unit's encoder (venus=2) checked on the phone. Pictures
 * with something moving in them are drawn into three IOSurfaces, encoded from there, decoded again by Apple's own decoder, and
 * every one compared with what was drawn: how far it is from it (PSNR of the light, in dB), how long it took, how large it is.
 * CODEC: h264 or hevc. Ends with "video_check: PASS" or "FAIL" and why.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <IOSurface/IOSurfaceRef.h>
#include <VideoToolbox/VideoToolbox.h>
#include <math.h>
#include <time.h>
#include "video_unit.h"

#define SURFACES        3
#define LEAST_DB        30.0            /* a picture less like the drawn one than this is a wrong one */

static uint32_t width, height, stride;
static unsigned wrong, decoded;
static double worst = 1000, sum;

static uint64_t
now_us(void)
{
	return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000;
}

/* The light of picture n: a slope, bars that wander to the right, and a square that wanders down. */
static inline uint8_t
light(uint32_t n, uint32_t x, uint32_t y)
{
	const uint32_t across = x + n * 4, top = (n * 8) % (height - 160);

	if (y >= top && y < top + 160 && x >= 200 && x < 360) {
		return (uint8_t)(60 + ((x ^ y) & 31) * 4);
	}
	return (uint8_t)(40 + (y * 120 / height) + ((across >> 6 & 1) ? 50 : 0));
}

static inline uint8_t
colour(uint32_t n, uint32_t x, uint32_t y)
{
	return (uint8_t)(x & 1 ? 110 + y * 40 / (height / 2) : 120 + ((x / 2 + n * 2) >> 7 & 1) * 20);
}

static IOSurfaceRef
surface_make(void)
{
	const uint32_t lines = (height + 31) & ~31u, colour_lines = (height / 2 + 15) & ~15u, at[2] = { 0, (stride * lines + 16383) & ~16383u };
	const int32_t total = (int32_t)(at[1] + stride * colour_lines), format = '420v', w = (int32_t)width, h = (int32_t)height;
	CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFMutableArrayRef planes = CFArrayCreateMutable(NULL, 2, &kCFTypeArrayCallBacks);
	IOSurfaceRef s;

	for (unsigned i = 0; i < 2; i++) {
		const struct { CFStringRef key; int32_t value; } of[] = {
			{ kIOSurfacePlaneWidth, w >> i }, { kIOSurfacePlaneHeight, h >> i }, { kIOSurfacePlaneBytesPerRow, (int32_t)stride },
			{ kIOSurfacePlaneOffset, (int32_t)at[i] }, { kIOSurfacePlaneSize, (int32_t)(stride * (i ? colour_lines : lines)) },
			{ kIOSurfacePlaneBytesPerElement, 1 + (int32_t)i },
		};
		CFMutableDictionaryRef p = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

		for (unsigned k = 0; k < sizeof(of) / sizeof(of[0]); k++) {
			CFNumberRef v = CFNumberCreate(NULL, kCFNumberSInt32Type, &of[k].value);

			CFDictionarySetValue(p, of[k].key, v);
			CFRelease(v);
		}
		CFArrayAppendValue(planes, p);
		CFRelease(p);
	}
	const struct { CFStringRef key; int32_t value; } of[] = {
		{ kIOSurfaceWidth, w }, { kIOSurfaceHeight, h }, { kIOSurfacePixelFormat, format }, { kIOSurfaceAllocSize, total },
	};
	for (unsigned k = 0; k < sizeof(of) / sizeof(of[0]); k++) {
		CFNumberRef v = CFNumberCreate(NULL, kCFNumberSInt32Type, &of[k].value);

		CFDictionarySetValue(d, of[k].key, v);
		CFRelease(v);
	}
	CFDictionarySetValue(d, kIOSurfacePlaneInfo, planes);
	s = IOSurfaceCreate(d);
	CFRelease(planes);
	CFRelease(d);
	return s;
}

static void
surface_draw(IOSurfaceRef s, uint32_t n)
{
	IOSurfaceLock(s, 0, NULL);
	for (unsigned i = 0; i < 2; i++) {
		uint8_t *to = IOSurfaceGetBaseAddressOfPlane(s, i);
		const size_t row = IOSurfaceGetBytesPerRowOfPlane(s, i);

		for (uint32_t y = 0; y < height >> i; y++) {
			for (uint32_t x = 0; x < width; x++) {
				to[y * row + x] = i ? colour(n, x, y) : light(n, x, y);
			}
		}
	}
	IOSurfaceUnlock(s, 0, NULL);
}

/* A decoded picture: how far from the one that was drawn. */
static void
compare(void *refcon, void *frame, OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef picture, CMTime at, CMTime length)
{
	const uint32_t n = (uint32_t)(uintptr_t)frame;
	double square = 0, db;
	const uint8_t *from;
	size_t row;

	(void)refcon, (void)flags, (void)at, (void)length;
	if (status != noErr || picture == NULL || CVPixelBufferGetWidth(picture) != width || CVPixelBufferGetHeight(picture) != height) {
		printf("video_check: picture %u is not decoded: %d, %zu x %zu\n", n, (int)status, picture ? CVPixelBufferGetWidth(picture) : 0,
		    picture ? CVPixelBufferGetHeight(picture) : 0);
		wrong++;
		return;
	}
	CVPixelBufferLockBaseAddress(picture, kCVPixelBufferLock_ReadOnly);
	from = CVPixelBufferGetBaseAddressOfPlane(picture, 0);
	row = CVPixelBufferGetBytesPerRowOfPlane(picture, 0);
	for (uint32_t y = 0; y < height; y++) {
		for (uint32_t x = 0; x < width; x++) {
			const int off = from[y * row + x] - light(n, x, y);

			square += off * off;
		}
	}
	CVPixelBufferUnlockBaseAddress(picture, kCVPixelBufferLock_ReadOnly);
	square /= (double)width * height;
	db = square == 0 ? 99 : 10 * log10(255.0 * 255.0 / square);
	worst = db < worst ? db : worst;
	sum += db;
	decoded++;
	if (db < LEAST_DB && wrong++ < 8) {
		printf("video_check: picture %u is %.1f dB from the one that was drawn\n", n, db);
	}
}

static int
fail(const char *what, int error)
{
	printf("video_check: FAIL: %s: %d (%s)\n", what, error, strerror(error));
	return 1;
}

int
main(int argc, char **argv)
{
	const bool hevc = argc > 1 && strcmp(argv[1], "hevc") == 0;
	const uint32_t pictures = argc > 4 ? (uint32_t)atoi(argv[4]) : 0, bitrate = argc > 5 ? (uint32_t)atoi(argv[5]) : 12000000;
	struct video_unit u;
	struct hakios_video_take t;
	IOSurfaceRef surface[SURFACES];
	CMVideoFormatDescriptionRef description = NULL;
	VTDecompressionSessionRef decoder = NULL;
	uint64_t given[8] = { 0 }, total = 0, busy = 0, longest = 0, began;
	uint32_t taken = 0, keys = 0, largest = 0, said_units = 0;
	uint8_t *with_lengths;
	int error;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc < 5 || pictures == 0 || (!hevc && strcmp(argv[1], "h264") != 0)) {
		fprintf(stderr, "usage: video_check h264|hevc WIDTH HEIGHT PICTURES [BITS A SECOND]\n");
		return 2;
	}
	width = (uint32_t)atoi(argv[2]);
	height = (uint32_t)atoi(argv[3]);
	stride = (width + 127) & ~127u;
	began = now_us();
	if ((error = video_unit_have(&u)) != 0 || (error = video_unit_begin(&u, hevc ? HAKIOS_VIDEO_HEVC : HAKIOS_VIDEO_H264, width, height, stride, 30000, bitrate, 30)) != 0) {
		return fail("the session", error);
	}
	printf("video_check: %s %u x %u: begun in %.1f ms, rooms of %u bytes, %u places\n", argv[1], width, height, (now_us() - began) / 1000.0,
	    u.asked.room, u.asked.places);
	with_lengths = malloc(u.asked.room + 64);
	for (unsigned i = 0; i < SURFACES; i++) {
		if ((surface[i] = surface_make()) == NULL) {
			return fail("a surface", ENOMEM);
		}
	}
	/* one after another, so that each picture's time is its own */
	for (uint32_t n = 0; n < pictures; n++) {
		struct video_parts p;
		CMBlockBufferRef block = NULL;
		CMSampleBufferRef sample = NULL;
		size_t bytes;
		uint64_t took;

		surface_draw(surface[n % SURFACES], n);
		given[n & 7] = now_us();
		if ((error = video_unit_give(&u, IOSurfaceGetID(surface[n % SURFACES]), false, 1000000 + n * 33333ull)) != 0) {
			return fail("a picture given", error);
		}
		if ((error = video_unit_take(&u, 2000, &t)) != 0 || t.last) {
			return fail("a picture taken", error);
		}
		took = now_us() - given[n & 7];
		busy += took;
		longest = took > longest ? took : longest;
		total += t.bytes;
		largest = t.bytes > largest ? t.bytes : largest;
		keys += t.flags & HAKIOS_VIDEO_KEY;
		taken++;
		if (t.time != 1000000 + n * 33333ull || !video_to_lengths(hevc, u.room, t.bytes, with_lengths, u.asked.room + 64, &p)) {
			printf("video_check: picture %u: %u bytes, time %llu, %02x %02x %02x %02x %02x\n", n, t.bytes, (unsigned long long)t.time, u.room[0], u.room[1],
			    u.room[2], u.room[3], u.room[4]);
			return fail("what it wrote", EBADMSG);
		}
		if (description == NULL) {
			const unsigned first = hevc ? 0 : 1, count = 3 - first;
			const uint8_t *at[3];
			size_t size[3];
			VTDecompressionOutputCallbackRecord callback = { compare, NULL };
			OSStatus status;

			for (unsigned i = 0; i < count; i++) {
				at[i] = p.parameter[first + i].at;
				size[i] = p.parameter[first + i].bytes;
			}
			status = hevc ? CMVideoFormatDescriptionCreateFromHEVCParameterSets(NULL, count, at, size, 4, NULL, &description) :
			    CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, count, at, size, 4, &description);
			if (status == noErr) {
				status = VTDecompressionSessionCreate(NULL, description, NULL, NULL, &callback, &decoder);
			}
			if (status != noErr) {
				printf("video_check: parameters of %zu, %zu, %zu bytes\n", size[0], size[1], count > 2 ? size[2] : 0);
				return fail("the parameters, or a decoder for them", (int)status);
			}
		}
		bytes = p.bytes;
		if (CMBlockBufferCreateWithMemoryBlock(NULL, with_lengths, bytes, kCFAllocatorNull, NULL, 0, bytes, 0, &block) != noErr ||
		    CMSampleBufferCreateReady(NULL, block, description, 1, 0, NULL, 1, &bytes, &sample) != noErr) {
			return fail("a sample", ENOMEM);
		}
		const unsigned before = wrong;

		error = (int)VTDecompressionSessionDecodeFrame(decoder, sample, 0, (void *)(uintptr_t)n, NULL);
		if (error != 0) {
			printf("video_check: picture %u: the decoder says %d\n", n, error);
			wrong++;
		}
		VTDecompressionSessionWaitForAsynchronousFrames(decoder);
		if (wrong != before && said_units++ < 3) {
			struct video_nal unit;
			uint32_t at = 0;

			printf("video_check: picture %u, its units:", n);
			while (video_next_nal(u.room, t.bytes, &at, &unit)) {
				printf(" %u (%u: %02x %02x %02x %02x)", hevc ? unit.at[0] >> 1 & 0x3f : unit.at[0] & 0x1f, unit.bytes, unit.at[0], unit.at[1],
				    unit.bytes > 2 ? unit.at[2] : 0, unit.bytes > 3 ? unit.at[3] : 0);
			}
			printf("\n");
		}
		CFRelease(sample);
		CFRelease(block);
	}
	error = video_unit_end(&u);
	while (error == 0 && (error = video_unit_take(&u, 2000, &t)) == 0 && !t.last) {
		taken++;
	}
	video_unit_close(&u);
	printf("video_check: %s %u x %u: %u pictures in, %u out, %u of them keys, %u decoded; %.2f ms each, the longest %.2f; %llu bytes, the largest %u; "
	    "%.1f dB, the worst %.1f\n", argv[1], width, height, pictures, taken, keys, decoded, busy / 1000.0 / pictures, longest / 1000.0,
	    (unsigned long long)total, largest, decoded ? sum / decoded : 0, worst);
	if (error != 0) {
		return fail("the end", error);
	}
	if (taken != pictures || decoded != pictures || wrong != 0) {
		printf("video_check: FAIL: %u wrong\n", wrong);
		return 1;
	}
	printf("video_check: PASS\n");
	return 0;
}
