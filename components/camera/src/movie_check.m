/*
 * movie_check CODEC WIDTH HEIGHT PICTURES [export] [fresh]: what an application does with a movie, checked on the phone. It asks
 * VideoToolbox which encoders there are, as AVFoundation does first, writes a movie with AVAssetWriter, reads it back with
 * AVAssetReader and compares every picture with the one that was drawn (PSNR of the light, in dB) and its time with the one it was
 * given. With "export" the movie then goes through AVAssetExportSession to 1280x720 and is counted again. Nothing here knows of
 * this port: who encodes is the system's choice, and the kernel's lines say whether the video unit did.
 * A picture that is not the one written is looked for among its neighbours, and the movie is read a second time: the same ones
 * wrong, and it was written so. "fresh": a new buffer for every picture, in place of the writer's pool, which uses one again as
 * soon as nobody is said to use it.
 * CODEC: h264 or hevc. Ends with "movie_check: PASS" or "FAIL" and why.
 */
#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>
#include <math.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define LEAST_DB        30.0            /* a picture less like the drawn one than this is a wrong one */

static uint32_t width, height;

static double
now_ms(void)
{
	return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;
}

/* The light of picture n: a slope, bars that wander to the right, and a square that wanders down (as video_check has it). */
static inline uint8_t
light(uint32_t n, uint32_t x, uint32_t y)
{
	const uint32_t across = x + n * 4, top = (n * 8) % (height - 160);

	if (y >= top && y < top + 160 && x >= 200 && x < 360) return (uint8_t)(60 + ((x ^ y) & 31) * 4);
	return (uint8_t)(40 + (y * 120 / height) + ((across >> 6 & 1) ? 50 : 0));
}

static void
draw(CVPixelBufferRef picture, uint32_t n)
{
	CVPixelBufferLockBaseAddress(picture, 0);
	for (unsigned plane = 0; plane < 2; plane++) {
		uint8_t *to = CVPixelBufferGetBaseAddressOfPlane(picture, plane);
		const size_t row = CVPixelBufferGetBytesPerRowOfPlane(picture, plane);

		for (uint32_t y = 0; y < height >> plane; y++) {
			for (uint32_t x = 0; x < width; x++) to[y * row + x] = plane ? (uint8_t)(x & 1 ? 110 + y * 40 / (height / 2) : 120) : light(n, x, y);
		}
	}
	CVPixelBufferUnlockBaseAddress(picture, 0);
}

static double
likeness(CVPixelBufferRef picture, uint32_t n)
{
	double square = 0;
	const uint8_t *from;
	size_t row;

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
	return square == 0 ? 99 : 10 * log10(255.0 * 255.0 / square);
}

/* A wrong picture: which one it is. */
static void
name_it(CVPixelBufferRef picture, uint32_t n, double db)
{
	double best = db;
	int is = (int)n;

	for (int m = (int)n - 12; m <= (int)n + 12; m++) {
		const double other = m < 0 ? 0 : likeness(picture, (uint32_t)m);

		if (other > best) {
			best = other;
			is = m;
		}
	}
	printf("movie_check: picture %u: %.1f dB; it is most like picture %d (%.1f dB)\n", n, db, is, best);
}

static int
fail(const char *what, NSError *error)
{
	NSError *under = error.userInfo[NSUnderlyingErrorKey];

	printf("movie_check: FAIL: %s: %s %ld (%s), under it %s %ld\n", what, error.domain.UTF8String ?: "-", (long)error.code,
	    error.localizedDescription.UTF8String ?: "-", under.domain.UTF8String ?: "-", (long)under.code);
	return 1;
}

/* Every picture of a movie. Returns how many there are, or -1; `worst` only where the size is the drawn one. */
static long
read_back(NSURL *at, double *worst, unsigned *late, NSError **error)
{
	AVURLAsset *asset = [AVURLAsset URLAssetWithURL:at options:nil];        /* (a track does not keep its asset) */
	AVAssetTrack *track = [asset tracksWithMediaType:AVMediaTypeVideo].firstObject;
	NSDictionary *as = @{ (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) };
	AVAssetReader *reader = track != nil ? [AVAssetReader assetReaderWithAsset:asset error:error] : nil;
	AVAssetReaderTrackOutput *output;
	CMSampleBufferRef sample;
	unsigned said = 0;
	long n = 0;

	if (reader == nil) return -1;
	output = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:as];
	[reader addOutput:output];
	if (![reader startReading]) {
		*error = reader.error;
		return -1;
	}
	while ((sample = [output copyNextSampleBuffer]) != NULL) {
		CVPixelBufferRef picture = CMSampleBufferGetImageBuffer(sample);

		if (picture != NULL) {
			if (fabs(CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sample)) - n / 30.0) > 0.002) (*late)++;
			if (worst != NULL && CVPixelBufferGetWidth(picture) == width && CVPixelBufferGetHeight(picture) == height) {
				const double db = likeness(picture, (uint32_t)n);

				if (db < LEAST_DB && said++ < 10) name_it(picture, (uint32_t)n, db);
				*worst = db < *worst ? db : *worst;
			}
			n++;
		}
		CFRelease(sample);
	}
	if (reader.status != AVAssetReaderStatusCompleted) {
		*error = reader.error;
		return -1;
	}
	return n;
}

static void
encoders(CMVideoCodecType codec)
{
	CFArrayRef list = NULL;
	const OSStatus status = VTCopyVideoEncoderList(NULL, &list);

	printf("movie_check: encoders this program is told of (%d):", (int)status);
	for (NSDictionary *e in (__bridge NSArray *)list) {
		if ([e[(id)kVTVideoEncoderList_CodecType] unsignedIntValue] == codec) {
			printf(" %s%s", [e[(id)kVTVideoEncoderList_EncoderID] UTF8String], [e[(id)kVTVideoEncoderList_IsHardwareAccelerated] boolValue] ? " (hardware)" : "");
		}
	}
	printf("\n");
	if (list != NULL) CFRelease(list);
}

static NSURL *
file(const char *what)
{
	return [NSURL fileURLWithPath:[NSString stringWithFormat:@"/private/var/tmp/movie_check-%d%s.mp4", getpid(), what]];
}

static int
export(NSURL *from, uint32_t pictures)
{
	NSURL *to = file("-export");
	AVAssetExportSession *session = [AVAssetExportSession exportSessionWithAsset:[AVURLAsset URLAssetWithURL:from options:nil]
	    presetName:AVAssetExportPreset1280x720];
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	const double began = now_ms();
	NSError *error = nil;
	unsigned late = 0;
	long n;

	[NSFileManager.defaultManager removeItemAtURL:to error:nil];
	session.outputURL = to;
	session.outputFileType = AVFileTypeMPEG4;
	[session exportAsynchronouslyWithCompletionHandler:^{ dispatch_semaphore_signal(done); }];
	if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_SEC)) != 0) return fail("the export does not end", nil);
	if (session.status != AVAssetExportSessionStatusCompleted) return fail("the export", session.error);
	n = read_back(to, NULL, &late, &error);
	printf("movie_check: exported to 1280 x 720 in %.0f ms: %ld pictures, %llu bytes\n", now_ms() - began, n,
	    [NSFileManager.defaultManager attributesOfItemAtPath:to.path error:nil].fileSize);
	[NSFileManager.defaultManager removeItemAtURL:to error:nil];
	return n == pictures ? 0 : fail("the exported movie read back", error);
}

int
main(int argc, char **argv)
{
	@autoreleasepool {
		const bool hevc = argc > 1 && strcmp(argv[1], "hevc") == 0;
		const uint32_t pictures = argc > 4 ? (uint32_t)atoi(argv[4]) : 0;
		NSURL *at = file("");
		NSError *error = nil;
		double worst = 1000, began;
		unsigned late = 0;
		bool exported = false, fresh = false;
		long n;

		for (int i = 5; i < argc; i++) {
			exported |= strcmp(argv[i], "export") == 0;
			fresh |= strcmp(argv[i], "fresh") == 0;
		}
		setvbuf(stdout, NULL, _IOLBF, 0);
		if (argc < 5 || pictures == 0 || (!hevc && strcmp(argv[1], "h264") != 0)) {
			fprintf(stderr, "usage: movie_check h264|hevc WIDTH HEIGHT PICTURES [export] [fresh]\n");
			return 2;
		}
		width = (uint32_t)atoi(argv[2]);
		height = (uint32_t)atoi(argv[3]);
		encoders(hevc ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264);
		[NSFileManager.defaultManager removeItemAtURL:at error:nil];
		AVAssetWriter *writer = [AVAssetWriter assetWriterWithURL:at fileType:AVFileTypeMPEG4 error:&error];
		if (writer == nil) return fail("the writer", error);
		NSDictionary *settings = @{ AVVideoCodecKey: hevc ? AVVideoCodecTypeHEVC : AVVideoCodecTypeH264, AVVideoWidthKey: @(width),
			AVVideoHeightKey: @(height), AVVideoCompressionPropertiesKey: @{ AVVideoAverageBitRateKey: @(12000000) } };
		AVAssetWriterInput *input;
		@try {
			input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:settings];
		} @catch (NSException *e) {
			printf("movie_check: FAIL: the settings are refused: %s\n", e.reason.UTF8String);
			return 1;
		}
		AVAssetWriterInputPixelBufferAdaptor *adaptor = [AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:input
		    sourcePixelBufferAttributes:@{ (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
			(id)kCVPixelBufferWidthKey: @(width), (id)kCVPixelBufferHeightKey: @(height), (id)kCVPixelBufferIOSurfacePropertiesKey: @{} }];
		[writer addInput:input];
		if (![writer startWriting]) return fail("the start", writer.error);
		[writer startSessionAtSourceTime:kCMTimeZero];
		began = now_ms();
		for (uint32_t i = 0; i < pictures; i++) @autoreleasepool {
			CVPixelBufferRef picture = NULL;

			for (unsigned waited = 0; !input.readyForMoreMediaData; waited++) {
				if (writer.status == AVAssetWriterStatusFailed || waited == 5000) return fail("a picture is not wanted", writer.error);
				usleep(1000);
			}
			if ((fresh ? CVPixelBufferCreate(NULL, width, height, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
			    (__bridge CFDictionaryRef)@{ (id)kCVPixelBufferIOSurfacePropertiesKey: @{} }, &picture) :
			    CVPixelBufferPoolCreatePixelBuffer(NULL, adaptor.pixelBufferPool, &picture)) != kCVReturnSuccess) return fail("no buffer", writer.error);
			draw(picture, i);
			const bool taken = [adaptor appendPixelBuffer:picture withPresentationTime:CMTimeMake(i, 30)];
			CVPixelBufferRelease(picture);
			if (!taken) return fail("a picture", writer.error);
		}
		[input markAsFinished];
		dispatch_semaphore_t done = dispatch_semaphore_create(0);
		[writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(done); }];
		if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC)) != 0) return fail("the end does not come", writer.error);
		if (writer.status != AVAssetWriterStatusCompleted) return fail("the end", writer.error);
		began = now_ms() - began;
		n = read_back(at, &worst, &late, &error);
		printf("movie_check: %s %u x %u: %u pictures written in %.0f ms, %ld read back, %u at a wrong time, the worst %.1f dB, %llu bytes\n", argv[1],
		    width, height, pictures, began, n, late, worst, [NSFileManager.defaultManager attributesOfItemAtPath:at.path error:nil].fileSize);
		if (n != pictures) return fail("the movie read back", error);
		if (late != 0 || worst < LEAST_DB) {
			printf("movie_check: read once more:\n");
			worst = 1000;
			(void)read_back(at, &worst, &late, &error);
			printf("movie_check: FAIL: pictures that are not the ones written; the worst at the second reading %.1f dB\n", worst);
			return 1;
		}
		if (exported && export(at, pictures) != 0) return 1;
		[NSFileManager.defaultManager removeItemAtURL:at error:nil];
		printf("movie_check: PASS\n");
	}
	return 0;
}