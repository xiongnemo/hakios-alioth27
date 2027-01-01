/* K40 live preview. No image staging. The worker drops the stream
 * lock before waiting. It is the sole user of the parameter buffer. */
#import <Foundation/Foundation.h>
#import <CoreVideo/CoreVideo.h>
#import <IOSurface/IOSurfaceRef.h>
#import <Metal/Metal.h>
#include <unistd.h>
#include <time.h>
#include <stdio.h>
#include "camera_gpu_kernel.h"
#include "camera_gpu_live.h"

@protocol IMX582Reader <MTLDevice>
- (id<MTLTexture>)newHakiosRAW10Texture:(const void *)raw length:(NSUInteger)bytes;
@end

@protocol IMX582Submission <MTLCommandBuffer>
- (BOOL)hakiosCameraDispatchReady;
- (void)hakiosCameraBeginTiming;
- (BOOL)hakiosCameraDispatchMS:(double *)ms fence:(uint32_t *)fence;
@end

static id<IMX582Reader> gpu;
static id<MTLCommandQueue> queue;
struct preview_set {
	id<MTLComputePipelineState> pipelines[CAM_PIPELINES];
	id<MTLTexture> columns, rows, lut;
	unsigned width, height;
};
static struct preview_set photo, movie;
static id<MTLBuffer> tables;
static int ready, video_ready; /* 0 building, -1 unavailable, 1 ready */

static bool
prepare_pipe(struct preview_set *set, unsigned k, const char *source, NSString *name, unsigned threads)
{
	NSError *err = nil;
	id<MTLLibrary> lib = [[gpu newLibraryWithSource:[NSString stringWithUTF8String:source]
	    options:nil error:&err] autorelease];
	id<MTLFunction> fn = [[lib newFunctionWithName:name] autorelease];
	if (fn) set->pipelines[k] = [gpu newComputePipelineStateWithFunction:fn error:&err];
	bool ok = set->pipelines[k] && set->pipelines[k].maxTotalThreadsPerThreadgroup >= threads;
	fprintf(stderr, "hakios: camera: cam-gpu pipeline=%s ok=%d group=%u wave=%u\n",
		    name.UTF8String, ok, threads, (unsigned)set->pipelines[k].threadExecutionWidth);
	return ok;
}

static id<MTLTexture>
view(id<MTLBuffer> buffer, MTLPixelFormat format, unsigned w, unsigned h, unsigned offset, unsigned pitch)
{
	/* Aligned buffer views must not use a snapshot of yesterday's tables. */
	if ((offset | pitch) & 63) return nil;
	MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:w height:h mipmapped:NO];
	d.usage = MTLTextureUsageShaderRead;
	d.storageMode = MTLStorageModeShared;
	return [buffer newTextureWithDescriptor:d offset:offset bytesPerRow:pitch];
}

static bool
prepare_preview(struct preview_set *set, bool video)
{
	/* Both zoom settings share these three views. Only one format is
	 * dispatched at a time, so the two sets can share the same buffer. */
	set->width = video ? CAM_VIDEO_W : CAM_W;
	set->height = video ? CAM_VIDEO_H : CAM_H;
	set->columns = view(tables, MTLPixelFormatRGBA32Uint, set->width, 1, CAM_X*4, set->width*16);
	set->rows = view(tables, MTLPixelFormatRGBA32Uint, 18, set->height,
	    (video ? CAM_VIDEO_Y : CAM_Y)*4, CAM_ROW_INTS*4);
	set->lut = view(tables, MTLPixelFormatR8Uint, 64, 64, (video ? CAM_VIDEO_LUT : CAM_LUT)*4, 64);
	return set->columns && set->rows && set->lut &&
	    prepare_pipe(set, CAM_C, video ? cam_vc_source : cam_c_source, video ? @"cam_vc" : @"cam_c", 128) &&
	    prepare_pipe(set, CAM_E, video ? cam_ve_source : cam_e_source, video ? @"cam_ve" : @"cam_e", 128);
}

void
cam_gpu_warm(bool video)
{
	static dispatch_once_t once;
	dispatch_once(&once, ^{
		dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
			@autoreleasepool {
				const char *why = "device";
				@try {
					gpu = (id<IMX582Reader>)MTLCreateSystemDefaultDevice();
					if ([gpu respondsToSelector:@selector(newHakiosRAW10Texture:length:)]) {
						why = "pipeline";
						tables = [gpu newBufferWithLength:CAM_TEXTURE_WORDS*sizeof(int) options:MTLResourceStorageModeShared];
						if (tables.contents && prepare_preview(&photo, false)) {
							why = "queue";
							queue = [gpu newCommandQueue];
							if (queue) why = NULL;
						}
					}
				} @catch (id exception) { why = "exception"; }
				fprintf(stderr, "hakios: camera: cam-gpu prepare=%s\n", why ? why : "ready");
				__atomic_store_n(&ready, why ? -1 : 1, __ATOMIC_RELEASE);
				/* A failed movie warmup must not take down the photo preview. */
				if (video && !why) {
					bool ok = false;
					@try { ok = prepare_preview(&movie, true); }
					@catch (id exception) { ok = false; }
					fprintf(stderr, "hakios: camera: cam-gpu 1920x1080 420v prepare=%s\n", ok ? "ready" : "CPU");
					__atomic_store_n(&video_ready, ok ? 1 : -1, __ATOMIC_RELEASE);
				}
			}
		});
	});
}

static bool
reader(int device, const struct hakios_camera_lease *loan, uint32_t sid)
{
	struct hakios_camera_command c = { .command = HAKIOS_CAMERA_GPU, .a = (uint32_t)loan->token,
	    .b = (uint32_t)(loan->token >> 32), .c = loan->slot, .d = sid };
	return write(device, &c, sizeof(c)) == (ssize_t)sizeof(c);
}

static id<MTLTexture>
plane(const struct preview_set *set, IOSurfaceRef s, unsigned i)
{
	unsigned w = set->width >> i, h = set->height >> i;
	if (IOSurfaceGetWidthOfPlane(s,i) != w || IOSurfaceGetHeightOfPlane(s,i) != h ||
	    IOSurfaceGetBytesPerElementOfPlane(s,i) != (1u<<i) || IOSurfaceGetBytesPerRowOfPlane(s,i) < set->width) return nil;
	MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:
	    i ? MTLPixelFormatRG8Uint : MTLPixelFormatR8Uint width:w height:h mipmapped:NO];
	d.usage = MTLTextureUsageShaderWrite;
	d.storageMode = MTLStorageModeShared;
	return [[gpu newTextureWithDescriptor:d iosurface:s plane:i] autorelease];
}

static double
uptime_seconds(void)
{
	return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
}

static bool
run_pass(const struct preview_set *set, unsigned k, id<MTLTexture> raw, id<MTLTexture> y, id<MTLTexture> uv,
    bool *pending, const char **why, struct cam_gpu_time *t)
{
	*why = "encoder";
	id<IMX582Submission> cmd = (id<IMX582Submission>)[queue commandBuffer];
	/* An older engine can still render. Probe only this buffer, before
	 * recording the dispatch, without enabling process-wide profiling. */
	@try {
		if ([cmd respondsToSelector:@selector(hakiosCameraBeginTiming)]) [cmd hakiosCameraBeginTiming];
	} @catch (id exception) {}
	id<MTLComputeCommandEncoder> e = [cmd computeCommandEncoder];
	if (!e) return false;
	[e setComputePipelineState:set->pipelines[k]];
	/* Only the matrix and three scalar controls go through the
	 * 48-byte immediate binding. No image bytes go through it. */
	[e setBytes:tables.contents length:12*sizeof(int) atIndex:0];
	[e setTexture:raw atIndex:0];
	[e setTexture:y atIndex:1];
	[e setTexture:uv atIndex:2];
	[e setTexture:set->columns atIndex:3];
	[e setTexture:set->rows atIndex:4];
	[e setTexture:set->lut atIndex:5];
	/* The last group row has four spare rows. */
	[e dispatchThreadgroups:MTLSizeMake(set->width/32,(set->height+15)/16,1) threadsPerThreadgroup:MTLSizeMake(16,8,1)];
	[e endEncoding];
	*why = "dispatch";
	if (![cmd respondsToSelector:@selector(hakiosCameraDispatchReady)] || ![cmd hakiosCameraDispatchReady])
		return false;

	*why = "fence";
	*pending = true;
	t->commit = uptime_seconds();
	[cmd commit];
	[cmd waitUntilCompleted];
	t->told = uptime_seconds();
	*pending = cmd.status != MTLCommandBufferStatusCompleted;
	if (*pending) return false;
	/* Losing telemetry must never change disposition of a completed frame. */
	@try {
		if ([cmd respondsToSelector:@selector(hakiosCameraDispatchMS:fence:)]) {
			t->submit = cmd.kernelStartTime;
			t->accepted = cmd.kernelEndTime;
			t->start = cmd.GPUStartTime;
			t->end = cmd.GPUEndTime;
			t->sampled = [cmd hakiosCameraDispatchMS:&t->dispatch_ms fence:&t->fence];
		}
	} @catch (id exception) { t->sampled = false; }
	return true;
}

static bool
render(const struct preview_set *set, enum cam_program k, IOSurfaceRef s, const struct hakios_camera_lease *loan, bool *pending, const char **why,
    struct cam_gpu_time *t)
{
	double begin = uptime_seconds();
	*why = "planes";
	id<MTLTexture> y = plane(set,s,0), uv = plane(set,s,1);
	if (!y || !uv) return false;
	*why = "import";
	id<MTLTexture> raw = [[gpu newHakiosRAW10Texture:(void *)(uintptr_t)loan->address length:loan->bytes] autorelease];
	if (!raw) return false;
	t->import_ms = (uptime_seconds() - begin) * 1000;
	return run_pass(set, k, raw, y, uv, pending, why, t);
}

enum cam_result
cam_gpu_run(int device, const struct hakios_camera_lease *loan, const struct isp *isp, CVPixelBufferRef pb, int card,
    const char **why, struct cam_gpu_time *t)
{
	*t = (struct cam_gpu_time){0};
	int state = __atomic_load_n(&ready, __ATOMIC_ACQUIRE);
	if (state == 0) return CAM_PREPARING;
	*why = "unavailable";
	if (state != 1) return CAM_FALLBACK;
	*why = "shape";
	uint32_t pf = CVPixelBufferGetPixelFormatType(pb);
	if (!hakios_camera_lease_valid(loan) ||
	    !cam_gpu_shape(CVPixelBufferGetWidth(pb), CVPixelBufferGetHeight(pb), pf, true)) return CAM_FALLBACK;
	bool video = pf == '420v';
	if (video) {
		int status = __atomic_load_n(&video_ready, __ATOMIC_ACQUIRE);
		if (status != 1) return status ? CAM_INTERMEDIATE : CAM_PREPARING;
	}
	enum cam_program k = cam_program_for(isp->zoom);
	if (k == CAM_PIPELINES) return CAM_INTERMEDIATE;
	bool armed = false, pending = false, finished = false;
	@try {
		@autoreleasepool {
			*why = "parameters";
			int *p = tables.contents;
			if (!isp_gpu_tables(p, isp, &loan->frame, video)) return CAM_FALLBACK;
			p[11] = card;
			*why = "planes";
			IOSurfaceRef s = CVPixelBufferGetIOSurface(pb);
			if (!s || IOSurfaceGetPlaneCount(s) != 2) return CAM_FALLBACK;
			*why = "lease-or-indirect-output";
			uint32_t sid = IOSurfaceGetID(s);
			if (!sid || !(armed = reader(device, loan, sid))) return CAM_FALLBACK;
			finished = render(video ? &movie : &photo, k, s, loan, &pending, why, t);
		}
	} @catch (id exception) { *why = "exception"; }

	/* Never return the slot to the IFE or the output to its pool on
	 * ambiguous completion. The kernel also handles process death. */
	if (pending || (armed && !reader(device, loan, 0))) {
		CVPixelBufferRetain(pb);
		__atomic_store_n(&ready,-1,__ATOMIC_RELEASE);
		return CAM_UNCONFIRMED;
	}
	return finished ? CAM_RENDERED : CAM_FALLBACK;
}
