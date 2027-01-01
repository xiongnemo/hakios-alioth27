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
static id<MTLComputePipelineState> pipelines[CAM_PIPELINES];
static id<MTLBuffer> tables, scratch;
static id<MTLTexture> columns, rows, lut, scratch_y, scratch_uv;
static bool trials_ready;
static int ready; /* 0 building, -1 unavailable, 1 ready */

static bool
prepare_pipe(unsigned k, const char *source, NSString *name, unsigned threads)
{
	NSError *err = nil;
	id<MTLLibrary> lib = [[gpu newLibraryWithSource:[NSString stringWithUTF8String:source]
	    options:nil error:&err] autorelease];
	id<MTLFunction> fn = [[lib newFunctionWithName:name] autorelease];
	if (fn) pipelines[k] = [gpu newComputePipelineStateWithFunction:fn error:&err];
	bool ok = pipelines[k] && pipelines[k].maxTotalThreadsPerThreadgroup >= threads;
	if (k != CAM_A || !ok)
		fprintf(stderr, "hakios: camera: cam-gpu pipeline=%s ok=%d group=%u wave=%u\n",
		    name.UTF8String, ok, threads, (unsigned)pipelines[k].threadExecutionWidth);
	return ok;
}

static id<MTLTexture>
view(id<MTLBuffer> buffer, MTLPixelFormat format, unsigned w, unsigned h, unsigned offset, unsigned pitch, bool writeOnly)
{
	/* Aligned buffer views must not use a snapshot of yesterday's tables. */
	if ((offset | pitch) & 63) return nil;
	MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:w height:h mipmapped:NO];
	d.usage = writeOnly ? MTLTextureUsageShaderWrite : MTLTextureUsageShaderRead;
	d.storageMode = MTLStorageModeShared;
	return [buffer newTextureWithDescriptor:d offset:offset bytesPerRow:pitch];
}

static bool
prepare_trials(void)
{
	/* Allocate once for the capture service. Never bind either scratch
	 * plane as a live output. All three tables are views, not uploads. */
	enum { pitch = 1536, yn = CAM_H*pitch };
	tables = [gpu newBufferWithLength:CAM_TEXTURE_WORDS*sizeof(int) options:MTLResourceStorageModeShared];
	scratch = [gpu newBufferWithLength:yn+yn/2 options:MTLResourceStorageModeShared];
	if (!tables.contents || !scratch) return false;
	columns = view(tables, MTLPixelFormatRGBA32Uint, CAM_W, 1, CAM_X*4, CAM_W*16, false);
	rows = view(tables, MTLPixelFormatRGBA32Uint, 18, CAM_H, CAM_Y*4, CAM_ROW_INTS*4, false);
	lut = view(tables, MTLPixelFormatR8Uint, 64, 64, CAM_LUT*4, 64, false);
	scratch_y = view(scratch, MTLPixelFormatR8Uint, CAM_W, CAM_H, 0, pitch, true);
	scratch_uv = view(scratch, MTLPixelFormatRG8Uint, CAM_W/2, CAM_H/2, yn, pitch, true);
	if (!columns || !rows || !lut || !scratch_y || !scratch_uv) return false;
	return prepare_pipe(CAM_B, cam_b_source, @"cam_b", 128) &&
	    prepare_pipe(CAM_C, cam_c_source, @"cam_c", 128) &&
	    prepare_pipe(CAM_D, cam_d_source, @"cam_d", 128) &&
	    prepare_pipe(CAM_E, cam_e_source, @"cam_e", 128) &&
	    prepare_pipe(CAM_READ, cam_read_source, @"cam_read", 32) &&
	    prepare_pipe(CAM_WRITE, cam_write_source, @"cam_write", 32);
}

void
cam_gpu_warm(bool trial)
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
						if (prepare_pipe(CAM_A, cam_gpu_source, @"cam_raw", 32)) {
							why = "resources";
							queue = [gpu newCommandQueue];
							params = [gpu newBufferWithLength:CAM_WORDS*sizeof(int) options:MTLResourceStorageModeShared];
							if (queue && params.contents) why = NULL;
						}
					}
				} @catch (id exception) { why = "exception"; }
				if (!why && trial) {
					@try { trials_ready = prepare_trials(); }
					@catch (id exception) { trials_ready = false; }
					fprintf(stderr, "hakios: camera: cam-gpu try=%s A_wave=%u constants=48B views=shared\n",
					    trials_ready ? "armed" : "unavailable, baseline only", (unsigned)pipelines[CAM_A].threadExecutionWidth);
				}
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
run_pass(unsigned k, id<MTLTexture> raw, id<MTLTexture> y, id<MTLTexture> uv,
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
	[e setComputePipelineState:pipelines[k]];
	if (k == CAM_C || k == CAM_E) {
		/* Only the matrix and three scalar controls go through the
		 * 48-byte immediate binding. No image bytes go through it. */
		[e setBytes:tables.contents length:12*sizeof(int) atIndex:0];
		[e setTexture:columns atIndex:3];
		[e setTexture:rows atIndex:4];
		[e setTexture:lut atIndex:5];
	} else if (k != CAM_WRITE) {
		[e setBuffer:params offset:0 atIndex:0];
	}
	if (k == CAM_READ) {
		int never = 65536;
		[e setBytes:&never length:sizeof(never) atIndex:1];
	}
	if (k != CAM_WRITE) [e setTexture:raw atIndex:0];
	[e setTexture:y atIndex:1];
	if (k != CAM_READ) [e setTexture:uv atIndex:2];
	if (k >= CAM_B && k <= CAM_E) {
		/* One dispatch. The last group row has four spare rows. */
		[e dispatchThreadgroups:MTLSizeMake(CAM_W/32,(CAM_H+15)/16,1) threadsPerThreadgroup:MTLSizeMake(16,8,1)];
	} else {
		[e dispatchThreadgroups:MTLSizeMake(CAM_W/16,CAM_H/8,1) threadsPerThreadgroup:MTLSizeMake(8,4,1)];
	}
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
	if (!run_pass(cam_trial_live(t->trial), raw, y, uv, pending, why, t)) return false;

	/* The live A picture is complete. F gets a separate command buffer
	 * and timing range. Keep the same RAW lease until both fences are
	 * certain. A refused probe cannot discard a completed picture. */
	unsigned probe = cam_trial_probe(t->trial);
	if (probe) {
		struct cam_gpu_time f = {0};
		@try {
			if (run_pass(probe, raw, scratch_y, scratch_uv, pending, why, &f) &&
			    f.sampled && f.dispatch_ms > 0 && f.dispatch_ms <= (f.told - f.commit)*1000) {
				t->probe_ok = true;
				t->probe_ms = f.dispatch_ms;
			}
		} @catch (id exception) { *why = "scratch-exception"; }
		if (*pending) return false;
	}
	return true;
}

enum cam_result
cam_gpu_run(int device, const struct hakios_camera_lease *loan, const struct isp *isp, CVPixelBufferRef pb, int card,
    unsigned step, const char **why, struct cam_gpu_time *t)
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
	t->trial = trials_ready && step <= CAM_TRIAL ? step : 0;
	bool armed = false, pending = false, finished = false;
	@try {
		@autoreleasepool {
			*why = "parameters";
			bool tex = cam_trial_tables(t->trial);
			int *p = tex ? tables.contents : params.contents;
			if (!(tex ? isp_gpu_tables(p, isp, &loan->frame) : isp_gpu_params(p, isp, &loan->frame)))
				return CAM_FALLBACK;
			p[11] = card;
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
