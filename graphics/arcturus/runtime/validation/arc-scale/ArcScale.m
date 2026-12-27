// SPDX-License-Identifier: MIT
// Measure the same MPS calls on two devices with different advertised FP32 filtering.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalPerformanceShaders/MetalPerformanceShaders.h>
#include <stdio.h>
#include <unistd.h>
#include "reference.h"

static id<MTLDevice> device;
static id<MTLCommandQueue> queue;

#if SCALE_QUERY
#import <objc/message.h>
#import <objc/runtime.h>
#if SCALE_MIPS
#define ROLE "mips"
#else
#define ROLE "query"
#endif
#elif SCALE_PROBE
#define ROLE "probe"
#else
#define ROLE "base"
#endif

static unsigned cases, failures;

static void report(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void
report(const char *format, ...)
{
	char message[196], line[224];
	va_list ap;
	va_start(ap, format);
	int size = vsnprintf(message, sizeof(message), format, ap);
	va_end(ap);
	int n = snprintf(line, sizeof(line), "ArcScale[%d] " ROLE " %s\n", getpid(),
	    size < 0 || (size_t)size >= sizeof(message) ? "FAIL diagnostic overflow" : message);
	if (n > 0 && (size_t)n < sizeof(line)) write(STDERR_FILENO, line, (size_t)n);
}

static void
result(const char *name, unsigned total, unsigned bad)
{
	++cases;
	failures += bad != 0;
	report("%s %s count=%u bad=%u", bad ? "FAIL" : "PASS", name, total, bad);
}

static void
finish(id<MTLCommandBuffer> cb, const char *name)
{
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	[cb addCompletedHandler:^(__unused id<MTLCommandBuffer> completed) {
		dispatch_semaphore_signal(done);
	}];
	[cb commit];
	if (!cb || dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC)) ||
	    cb.status != MTLCommandBufferStatusCompleted || cb.error) {
		report("FAIL command %s status=%lu code=%ld", name, (unsigned long)cb.status, (long)cb.error.code);
		_exit(2);
	}
}

static id<MTLTexture>
texture(MTLPixelFormat format, unsigned w, unsigned h, const void *bytes, unsigned pitch)
{
	MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:w height:h mipmapped:NO];
	desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
	desc.storageMode = MTLStorageModeShared;
	id<MTLTexture> t = [device newTextureWithDescriptor:desc];
	if (!t) {
		report("FAIL texture %u x %u format=%lu", w, h, (unsigned long)format);
		_exit(2);
	}
	if (bytes) [t replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:bytes bytesPerRow:pitch];
	return t;
}

static void
scale_case(const char *name, MTLPixelFormat fmt, unsigned w, unsigned h)
{
	report("BEGIN %s", name);
	const BOOL half = fmt == MTLPixelFormatR16Float;
	const unsigned bytes = half ? 2 : 4;
	float src[Width * Height], dst[4 * Width * Height];
	__fp16 halfSrc[Width * Height], halfDst[4 * Width * Height];
	for (unsigned i = 0; i < Width * Height; ++i) {
		src[i] = ramp(i % Width, i / Width);
		halfSrc[i] = src[i];
	}
	memset(dst, 0xff, sizeof(dst));
	memset(halfDst, 0xff, sizeof(halfDst));
	id<MTLTexture> in = texture(fmt, Width, Height, half ? (void *)halfSrc : (void *)src, Width * bytes);
	id<MTLTexture> out = texture(fmt, w, h, half ? (void *)halfDst : (void *)dst, w * bytes);
	MPSImageBilinearScale *op = [[MPSImageBilinearScale alloc] initWithDevice:device];
	if (!op) {
		report("FAIL init %s", name);
		_exit(2);
	}
	op.edgeMode = MPSImageEdgeModeZero;
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	[op encodeToCommandBuffer:cb sourceTexture:in destinationTexture:out];
	finish(cb, name);
	[out getBytes:half ? (void *)halfDst : (void *)dst bytesPerRow:bytes * w
	    fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
	unsigned bad = 0, twice = 0, nan = 0;
	for (unsigned i = 0; i < w * h; ++i) {
		if (half) dst[i] = halfDst[i];
		const float tolerance = half ? 0.0006f : 0.0002f;
		const float ideal = scale_reference(i % w, i / w, w, h, 0);
		const float filtered = scale_reference(i % w, i / w, w, h, 1);
		nan += !isfinite(dst[i]);
		bad += !isfinite(dst[i]) || fabsf(ideal - dst[i]) > tolerance;
		twice += isfinite(dst[i]) && fabsf(filtered - dst[i]) <= tolerance;
	}
	report("INFO %s twice=%u nonfinite=%u first=%.8g mid=%.8g last=%.8g", name, twice, nan,
	    dst[0], dst[w * (h / 2) + w / 2], dst[w * h - 1]);
	result(name, w * h, bad);
}

#if SCALE_PROBE
#if SCALE_MIPS
#include "mip_controls.h"
#endif
// Four samples at integer coordinates, four samples at texel centres, and a
// single call at the destination pixel centre. Swap the two dynamic states
// for the next dispatch without changing the kernel or the constexpr states.
static NSString *const source =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "kernel void compare_taps(texture2d<float> src [[texture(0)]], sampler a [[sampler(0)]],"
     " sampler b [[sampler(3)]], device float4* out [[buffer(0)]], uint2 p [[thread_position_in_grid]]) {"
     " constexpr sampler l(coord::pixel, filter::linear, address::clamp_to_zero);"
     " constexpr sampler n(coord::pixel, filter::nearest, address::clamp_to_zero);"
     " float2 base=float2(p)*2.0f;"
     " uint idx=3u*(16u*p.y+p.x);"
     " for (uint op=0;op<2;op++) { float4 s=0;"
     " for (uint i=0;i<4;i++) { float2 q=base+float2(i&1u,i>>1)+float(op)*0.5f;"
     " s+=float4(src.sample(a,q).x,src.sample(b,q).x,src.sample(l,q).x,src.sample(n,q).x); }"
     " out[idx+op]=s*0.25f; }"
     " float2 q=base+1.0f;"
     " out[idx+2u]=float4(src.sample(a,q).x,src.sample(b,q).x,src.sample(l,q).x,src.sample(n,q).x); }\n";

static void
controls(void)
{
	NSError *error = nil;
	NSString *program = source;
#if SCALE_MIPS
	program = [source stringByAppendingString:mip_source];
#endif
	id<MTLLibrary> lib = [device newLibraryWithSource:program options:nil error:&error];
	id<MTLFunction> fn = [lib newFunctionWithName:@"compare_taps"];
	id<MTLComputePipelineState> pipeline = fn ? [device newComputePipelineStateWithFunction:fn error:&error] : nil;
	if (!pipeline) {
		report("FAIL controls compile code=%ld %.96s", (long)error.code, error.localizedDescription.UTF8String ?: "");
		_exit(2);
	}
	MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
	d.sAddressMode = d.tAddressMode = MTLSamplerAddressModeClampToZero;
	d.normalizedCoordinates = NO;
	d.minFilter = d.magFilter = MTLSamplerMinMagFilterLinear;
	id<MTLSamplerState> linear = [device newSamplerStateWithDescriptor:d];
	d.minFilter = d.magFilter = MTLSamplerMinMagFilterNearest;
	id<MTLSamplerState> point = [device newSamplerStateWithDescriptor:d];
	float input[Width * Height];
	for (unsigned i = 0; i < Width * Height; ++i) input[i] = ramp(i % Width, i / Width);
	id<MTLTexture> in = texture(MTLPixelFormatR32Float, Width, Height, input, Width * 4);
	enum { count = Width * Height / 4, words = 12 * count };
	id<MTLBuffer> out = [device newBufferWithLength:words * 4 options:MTLResourceStorageModeShared];
	if (!linear || !point || !out.contents) {
		report("FAIL controls setup");
		_exit(2);
	}
	for (unsigned swap = 0; swap < 2; ++swap) {
		const char *name = swap ? "swapped" : "direct";
		report("BEGIN %s", name);
		memset(out.contents, 0xff, words * 4);
		id<MTLCommandBuffer> cb = [queue commandBuffer];
		id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
		if (!e) {
			report("FAIL controls encoder");
			_exit(2);
		}
		[e setComputePipelineState:pipeline];
		[e setTexture:in atIndex:0];
		[e setSamplerState:swap ? point : linear atIndex:0];
		[e setSamplerState:swap ? linear : point atIndex:3];
		[e setBuffer:out offset:0 atIndex:0];
		[e dispatchThreadgroups:MTLSizeMake(2, 1, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
		[e endEncoding];
		finish(cb, name);
		const float *got = out.contents;
		unsigned bad[4] = {};
		for (unsigned i = 0; i < count; ++i) {
			for (unsigned op = 0; op < 3; ++op) {
				for (unsigned c = 0; c < 4; ++c) {
					const float ref = scale_control(i % 16, i / 16, op, c, swap);
					bad[c] += !equalf(got[12 * i + 4 * op + c], ref);
				}
			}
		}
		report("INFO %s dynamic_bad=%u,%u static_bad=%u,%u first=%.8g,%.8g,%.8g,%.8g", name,
		    bad[0], bad[1], bad[2], bad[3], got[0], got[1], got[2], got[3]);
		result(name, words, bad[0] + bad[1] + bad[2] + bad[3]);
	}
#if SCALE_MIPS
	mip_checks(lib);
#endif
}
#endif

static unsigned
families(NSInteger first, unsigned count)
{
	unsigned mask = 0;
	for (unsigned i = 0; i < count; ++i) {
		if ([device supportsFamily:(MTLGPUFamily)(first + i)]) mask |= 1u << i;
	}
	return mask;
}

#if SCALE_QUERY
// The device's public feature query and the per-format capability route can
// disagree. Read the driver's existing BOOL getter only if its ABI matches.
// No method installation, replacement, or value injection in this process.
static int
format_filter(void)
{
	SEL sel = sel_registerName("isFloat32FilteringSupported");
	if (![device respondsToSelector:sel]) return -1;
	Method method = class_getInstanceMethod(object_getClass(device), sel);
	if (!method || method_getNumberOfArguments(method) != 2) return -2;
	char type[16] = {};
	method_getReturnType(method, type, sizeof(type));
	if (strcmp(type, @encode(BOOL))) return -2;
	return ((BOOL (*)(id, SEL))objc_msgSend)(device, sel) ? 1 : 0;
}
#endif

int
main(void)
{
	@autoreleasepool {
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 90 * NSEC_PER_SEC),
		    dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
			report("FAIL timeout 90s");
			_exit(2);
		});
		device = MTLCreateSystemDefaultDevice();
		queue = [device newCommandQueue];
		if (![device.name hasPrefix:@"Adreno 650 ("] || ![device.name containsString:@"Arcturus"] || !queue) {
			report("FAIL device");
			return 2;
		}
		const int filter = [device respondsToSelector:@selector(supports32BitFloatFiltering)]
		    ? (int)device.supports32BitFloatFiltering : -1;
		const BOOL mps = MPSSupportsMTLDevice(device);
#if SCALE_QUERY
		int lower = format_filter();
		report("CAP device=650 fp32=%d format_filter=%d mps=%d masks_apple_common_mac_metal3=%x,%x,%x,%x",
		    filter, lower, (int)mps, families(1001, 9), families(3001, 3), families(2001, 2), families(5001, 1));
		if (!mps || filter < 0 || lower < 0 || filter != lower || (SCALE_MIPS && filter != 1)) {
#else
		report("CAP device=650 fp32=%d mps=%d masks_apple_common_mac_metal3=%x,%x,%x,%x", filter, (int)mps,
		    families(1001, 9), families(3001, 3), families(2001, 2), families(5001, 1));
		if (!mps || (SCALE_PROBE && filter != 1)) {
#endif
			report("FAIL capabilities");
			return 2;
		}
		@try {
			scale_case("r32down", MTLPixelFormatR32Float, 16, 8);
			scale_case("r32up", MTLPixelFormatR32Float, 64, 32);
			scale_case("r16down", MTLPixelFormatR16Float, 16, 8);
			scale_case("r16up", MTLPixelFormatR16Float, 64, 32);
#if SCALE_PROBE
			if (filter == 1) controls();
#endif
		} @catch (NSException *exception) {
			report("FAIL exception %.80s", exception.name.UTF8String);
			return 2;
		}
		report("%s done cases=%u failures=%u", failures ? "FAIL" : "PASS", cases, failures);
		return failures ? 1 : 0;
	}
}
