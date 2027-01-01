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
static id<MTLBuffer> params;
static id<MTLComputePipelineState> pipeline;
static int ready; /* 0 building, -1 unavailable, 1 ready */

void
cam_gpu_warm(void)
{
	static dispatch_once_t once;
	dispatch_once(&once, ^{
		dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
			@autoreleasepool {
				const char *why = "device";
				@try {
					gpu = (id<IMX582Reader>)MTLCreateSystemDefaultDevice();
					if ([gpu respondsToSelector:@selector(newHakiosRAW10Texture:length:)]) {
						why = "library";
						NSError *err = nil;
						id<MTLLibrary> lib = [[gpu newLibraryWithSource:[NSString stringWithUTF8String:cam_gpu_source]
						    options:nil error:&err] autorelease];
						id<MTLFunction> fn = [[lib newFunctionWithName:@"cam_raw"] autorelease];
						if (fn) {
							why = "pipeline";
							pipeline = [gpu newComputePipelineStateWithFunction:fn error:&err];
							if (pipeline && pipeline.maxTotalThreadsPerThreadgroup >= 32) {
								why = "resources";
								queue = [gpu newCommandQueue];
								params = [gpu newBufferWithLength:CAM_WORDS*sizeof(int) options:MTLResourceStorageModeShared];
								if (queue && params.contents) why = NULL;
							}
						}
					}
				} @catch (id exception) { why = "exception"; }
				fprintf(stderr, "hakios: camera: cam-gpu prepare=%s\n", why ? why : "ready");
				__atomic_store_n(&ready, why ? -1 : 1, __ATOMIC_RELEASE);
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
plane(IOSurfaceRef s, unsigned i)
{
	unsigned w = CAM_W >> i, h = CAM_H >> i;
	if (IOSurfaceGetWidthOfPlane(s,i) != w || IOSurfaceGetHeightOfPlane(s,i) != h ||
	    IOSurfaceGetBytesPerElementOfPlane(s,i) != (1u<<i) || IOSurfaceGetBytesPerRowOfPlane(s,i) < CAM_W) return nil;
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
render(IOSurfaceRef s, const struct hakios_camera_lease *loan, bool *pending, const char **why,
    struct cam_gpu_time *t)
{
	double begin = uptime_seconds();
	*why = "planes";
	id<MTLTexture> y = plane(s,0), uv = plane(s,1);
	if (!y || !uv) return false;
	*why = "import";
	id<MTLTexture> raw = [[gpu newHakiosRAW10Texture:(void *)(uintptr_t)loan->address length:loan->bytes] autorelease];
	if (!raw) return false;
	t->import_ms = (uptime_seconds() - begin) * 1000;
	*why = "encoder";
	id<IMX582Submission> cmd = (id<IMX582Submission>)[queue commandBuffer];
	/* An older engine can still render. Probe only this buffer, before
	 * recording the dispatch, without enabling process-wide profiling. */
	@try {
		if ([cmd respondsToSelector:@selector(hakiosCameraBeginTiming)]) [cmd hakiosCameraBeginTiming];
	} @catch (id exception) {}
	id<MTLComputeCommandEncoder> e = [cmd computeCommandEncoder];
	if (!e) return false;
	[e setComputePipelineState:pipeline];
	[e setBuffer:params offset:0 atIndex:0];
	[e setTexture:raw atIndex:0];
	[e setTexture:y atIndex:1];
	[e setTexture:uv atIndex:2];
	[e dispatchThreadgroups:MTLSizeMake(CAM_W/16,CAM_H/8,1) threadsPerThreadgroup:MTLSizeMake(8,4,1)];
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
	if (!hakios_camera_lease_valid(loan) || CVPixelBufferGetWidth(pb) != CAM_W ||
	    CVPixelBufferGetHeight(pb) != CAM_H || CVPixelBufferGetPixelFormatType(pb) != '420f') return CAM_FALLBACK;
	if (isp->zoom != 1 && isp->zoom != 2) return CAM_INTERMEDIATE;
	bool armed = false, pending = false, finished = false;
	@try {
		@autoreleasepool {
			*why = "parameters";
			if (!isp_gpu_params(params.contents, isp, &loan->frame)) return CAM_FALLBACK;
			((int *)params.contents)[11] = card;
			*why = "planes";
			IOSurfaceRef s = CVPixelBufferGetIOSurface(pb);
			if (!s || IOSurfaceGetPlaneCount(s) != 2) return CAM_FALLBACK;
			*why = "lease-or-indirect-output";
			uint32_t sid = IOSurfaceGetID(s);
			if (!sid || !(armed = reader(device, loan, sid))) return CAM_FALLBACK;
			finished = render(s, loan, &pending, why, t);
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
