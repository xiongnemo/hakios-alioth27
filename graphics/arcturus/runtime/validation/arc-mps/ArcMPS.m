// SPDX-License-Identifier: MIT
// Exercise public MPS APIs through the system Metal implementation. The Metal
// controls below do not use any MPS library or the driver's private interface.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalPerformanceShaders/MetalPerformanceShaders.h>
#include <stdio.h>
#include <unistd.h>
#include "models.h"

static id<MTLDevice> device;
static id<MTLCommandQueue> queue;
static id<MTLLibrary> controls;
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
	int n = snprintf(line, sizeof(line), "ArcMPS[%d] %s\n", getpid(),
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

static id<MTLBuffer>
buffer(unsigned length)
{
	id<MTLBuffer> b = [device newBufferWithLength:length options:MTLResourceStorageModeShared];
	if (!b.contents) {
		report("FAIL buffer length=%u", length);
		_exit(2);
	}
	memset(b.contents, 0xff, length);
	return b;
}

static id<MTLComputeCommandEncoder>
control(id<MTLCommandBuffer> cb, const char *name)
{
	NSError *err = nil;
	id<MTLFunction> fn = [controls newFunctionWithName:[NSString stringWithUTF8String:name]];
	id<MTLComputePipelineState> p = fn ? [device newComputePipelineStateWithFunction:fn error:&err] : nil;
	id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
	if (!e || !p) {
		report("FAIL pipeline %s code=%ld", name, (long)err.code);
		_exit(2);
	}
	[e setComputePipelineState:p];
	return e;
}

static void
dispatch_grid(id<MTLComputeCommandEncoder> e, unsigned width, unsigned height)
{
	[e dispatchThreadgroups:MTLSizeMake(width / 8, height / 8, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
	[e endEncoding];
}

// A sweep at a nonzero histogramOffset, then distinct channel distributions in
// BGRA and RGBA at offset zero. The latter two isolate channel order from address
// calculation. All three use an independent CPU histogram in logical RGB order.
static void
histogram(const char *name, BOOL tagged, BOOL rgba, BOOL raw)
{
	report("BEGIN %s", name);
	uint8_t r[HSide * HSide], color[4 * HSide * HSide];
	uint32_t want[4 * Bins];
	make_hist(tagged, r, color, want);
	if (rgba) {
		for (unsigned p = 0; p < HSide * HSide; ++p) {
			uint8_t x = color[p * 4];
			color[p * 4] = color[p * 4 + 2];
			color[p * 4 + 2] = x;
		}
	}
	id<MTLTexture> t = texture(rgba ? MTLPixelFormatRGBA8Unorm : MTLPixelFormatBGRA8Unorm,
	    HSide, HSide, color, HSide * 4);
	const unsigned start = tagged ? Bins : 0, count = 4 * Bins - start;
	id<MTLBuffer> dst = buffer(count * 4);
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	if (raw) {
		memset(dst.contents, 0, dst.length);
		id<MTLComputeCommandEncoder> e = control(cb, "bins");
		[e setTexture:t atIndex:0];
		[e setBuffer:dst offset:0 atIndex:0];
		dispatch_grid(e, HSide, HSide);
	} else {
		MPSImageHistogramInfo info = {
		    .numberOfHistogramEntries = Bins, .histogramForAlpha = NO,
		    .minPixelValue = {0, 0, 0, 0}, .maxPixelValue = {1, 1, 1, 1}
		};
		MPSImageHistogram *h = [[MPSImageHistogram alloc] initWithDevice:device histogramInfo:&info];
		if (!h || [h histogramSizeForSourceFormat:t.pixelFormat] != 12 * Bins ||
		    [h histogramSizeForSourceFormat:MTLPixelFormatR8Unorm] != 4 * Bins) {
			report("FAIL histogram sizes %s", name);
			_exit(2);
		}
		h.zeroHistogram = YES;
		if (!tagged) {
			id<MTLTexture> red = texture(MTLPixelFormatR8Unorm, HSide, HSide, r, HSide);
			[h encodeToCommandBuffer:cb sourceTexture:red histogram:dst histogramOffset:0];
		}
		[h encodeToCommandBuffer:cb sourceTexture:t histogram:dst histogramOffset:tagged ? 0 : 4 * Bins];
	}
	finish(cb, name);
	const uint32_t *v = dst.contents;
	unsigned bad = 0;
	for (unsigned i = 0; i < count; i++) bad += v[i] != want[start + i];
	for (unsigned ch = 0; ch < count / Bins; ++ch) {
		const uint32_t *p = v + ch * Bins;
		uint64_t sum = 0;
		unsigned nonzero = 0;
		for (unsigned i = 0; i < Bins; i++) {
			sum += p[i];
			nonzero += p[i] != 0;
		}
		report("INFO %s %c total=%llu nonzero=%u bins0,1,128,255=%u,%u,%u,%u",
		    name, "YRGB"[ch + start / Bins], (unsigned long long)sum, nonzero, p[0], p[1], p[128], p[255]);
	}
	result(name, count, bad);
}

static void
scale_result(const char *name, const float *data, unsigned stride)
{
	const unsigned count = Width * Height / 4;
	unsigned bad = 0, twice = 0, nan = 0;
	for (unsigned i = 0; i < count; ++i) {
		const float v = data[i * stride];
		bad += !equalf(v, scale_model(i % (Width / 2), i / (Width / 2), 0));
		twice += equalf(v, scale_model(i % (Width / 2), i / (Width / 2), 1));
		nan += !isfinite(v);
	}
	report("INFO %s twice=%u nonfinite=%u first,right,down,mid,last=%.6g,%.6g,%.6g,%.6g,%.6g",
	    name, twice, nan, data[0], data[stride], data[16 * stride], data[72 * stride], data[127 * stride]);
	result(name, count, bad);
}

static void
scale_test(BOOL raw)
{
	report("BEGIN %s", raw ? "sample" : "bilinear");
	float input[Height * Width];
	for (unsigned i = 0; i < Width * Height; i++) input[i] = ramp(i % Width, i / Width);
	id<MTLTexture> src = texture(MTLPixelFormatR32Float, Width, Height, input, 4 * Width);
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	if (!raw) {
		float got[Width * Height / 4];
		memset(got, 0xff, sizeof(got));
		id<MTLTexture> dst = texture(MTLPixelFormatR32Float, Width / 2, Height / 2, got, 2 * Width);
		MPSImageBilinearScale *k = [[MPSImageBilinearScale alloc] initWithDevice:device];
		if (!k) {
			report("FAIL bilinear init");
			_exit(2);
		}
		[k encodeToCommandBuffer:cb sourceTexture:src destinationTexture:dst];
		finish(cb, "bilinear");
		[dst getBytes:got bytesPerRow:2 * Width fromRegion:MTLRegionMake2D(0, 0, Width / 2, Height / 2) mipmapLevel:0];
		scale_result("bilinear", got, 1);
	} else {
		MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
		d.normalizedCoordinates = NO;
		d.minFilter = d.magFilter = MTLSamplerMinMagFilterNearest;
		d.sAddressMode = d.tAddressMode = MTLSamplerAddressModeClampToZero;
		id<MTLSamplerState> nearest = [device newSamplerStateWithDescriptor:d];
		if (!nearest) {
			report("FAIL nearest init");
			_exit(2);
		}
		id<MTLBuffer> dst = buffer(Width * Height / 4 * 2 * sizeof(float));
		id<MTLComputeCommandEncoder> e = control(cb, "taps");
		[e setTexture:src atIndex:0];
		[e setBuffer:dst offset:0 atIndex:0];
		[e setSamplerState:nearest atIndex:0];
		dispatch_grid(e, Width / 2, Height / 2);
		finish(cb, "sample");
		const float *p = dst.contents;
		scale_result("integer", p, 2);
		scale_result("centred", p + 1, 2);
	}
}

static void
matrix_result(const char *name, unsigned n, unsigned k, unsigned stride, const float *a, const float *b, const float *c)
{
	unsigned bad = 0, first = 0, zero = 0, nan = 0;
	for (unsigned i = 0; i < n; ++i) {
		for (unsigned j = 0; j < n; ++j) {
			const float v = c[i * stride + j];
			bad += !equalf(v, element(a, b, stride, k, i, j));
			first += equalf(v, element(a, b, stride, 1, i, j));
			zero += v == 0;
			nan += !isfinite(v);
		}
	}
	report("INFO %s k1=%u zeros=%u nonfinite=%u C00,01,03,10,11,last=%.6g,%.6g,%.6g,%.6g,%.6g,%.6g",
	    name, first, zero, nan, c[0], c[1], c[3], c[stride], c[stride + 1], c[(n - 1) * stride + n - 1]);
	if (bad && n == MatSize) {
		for (unsigned row = 0; row < MatSize; row += 8) {
			const float *p = c + row * stride;
			report("INFO %s row%u cols=0,1,2,3,4,5,7,8,12,15 %.5g %.5g %.5g %.5g %.5g %.5g %.5g %.5g %.5g %.5g",
			    name, row, p[0], p[1], p[2], p[3], p[4], p[5], p[7], p[8], p[12], p[15]);
		}
	}
	result(name, n * n, bad);
}

static MPSMatrix *
matrix(id<MTLBuffer> data, unsigned m, unsigned n, unsigned stride)
{
	MPSMatrixDescriptor *d = [MPSMatrixDescriptor matrixDescriptorWithRows:m columns:n rowBytes:stride * sizeof(float)
	    dataType:MPSDataTypeFloat32];
	return d ? [[MPSMatrix alloc] initWithBuffer:data descriptor:d] : nil;
}

static void
multiply(const char *name, unsigned n, unsigned k, unsigned stride, BOOL identity, BOOL raw)
{
	report("BEGIN %s", name);
	unsigned bytes = n * stride * sizeof(float);
	id<MTLBuffer> a = buffer(bytes), b = buffer(bytes), c = buffer(bytes);
	make_matrix(n, k, stride, identity, a.contents, b.contents);
	memset(c.contents, 0, bytes);
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	if (raw) {
		id<MTLBuffer> vec = buffer(bytes);
		id<MTLComputeCommandEncoder> e = control(cb, "products");
		[e setBuffer:a offset:0 atIndex:0];
		[e setBuffer:b offset:0 atIndex:1];
		[e setBuffer:c offset:0 atIndex:2];
		[e setBuffer:vec offset:0 atIndex:3];
		dispatch_grid(e, n, n);
		finish(cb, name);
		matrix_result("scalar", n, k, stride, a.contents, b.contents, c.contents);
		matrix_result("vector", n, k, stride, a.contents, b.contents, vec.contents);
	} else {
		MPSMatrix *left = matrix(a, n, k, stride), *right = matrix(b, k, n, stride), *dest = matrix(c, n, n, stride);
		MPSMatrixMultiplication *op = [[MPSMatrixMultiplication alloc] initWithDevice:device
		    transposeLeft:NO transposeRight:NO resultRows:n resultColumns:n interiorColumns:k alpha:1 beta:0];
		if (!op || !left || !right || !dest) {
			report("FAIL matrix init %s", name);
			_exit(2);
		}
		[op encodeToCommandBuffer:cb leftMatrix:left rightMatrix:right resultMatrix:dest];
		finish(cb, name);
		matrix_result(name, n, k, stride, a.contents, b.contents, c.contents);
	}
}

// One source build for three independent Metal controls. Sample with an
// explicit nearest sampler so R32Float filtering support is not required.
static NSString *const source =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "kernel void bins(texture2d<float,access::read> src [[texture(0)]], device atomic_uint *out [[buffer(0)]],"
     " uint2 p [[thread_position_in_grid]]) {"
     " uint3 v=uint3(round(src.read(p).xyz*255.0f));"
     " atomic_fetch_add_explicit(out+v.x,1u,memory_order_relaxed);"
     " atomic_fetch_add_explicit(out+256+v.y,1u,memory_order_relaxed);"
     " atomic_fetch_add_explicit(out+512+v.z,1u,memory_order_relaxed); }\n"
     "kernel void taps(texture2d<float> src [[texture(0)]], sampler s [[sampler(0)]],"
     " device float2 *dst [[buffer(0)]], uint2 p [[thread_position_in_grid]]) {"
     " float2 sum=0;"
     " for (uint i=0;i<4;i++){ float2 uv=float2(2u*p+uint2(i&1u,i>>1));"
     " sum+=float2(src.sample(s,uv).x,src.sample(s,uv+0.5f).x); }"
     " dst[16*p.y+p.x]=sum*0.25f; }\n"
     "kernel void products(device const float *a [[buffer(0)]], device const float *b [[buffer(1)]],"
     " device float *c [[buffer(2)]], device float4 *v [[buffer(3)]], uint2 p [[thread_position_in_grid]]) {"
     " float s=0; for(uint i=0;i<16;i++) s+=a[16*p.y+i]*b[16*i+p.x];"
     " c[16*p.y+p.x]=s;"
     " if (p.x<4) { float4 t=0; device const float4 *rows=(device const float4 *)b;"
     " for(uint i=0;i<16;i++) t+=a[16*p.y+i]*rows[4*i+p.x];"
     " v[4*p.y+p.x]=t; } }\n";

#ifdef ARC_MPS_FP32
#include "filter_controls.h"
#endif

int
main(void)
{
	@autoreleasepool {
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 150 * NSEC_PER_SEC),
		    dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
			report("FAIL timeout 150s");
			_exit(2);
		});
		@try {
			device = MTLCreateSystemDefaultDevice();
			queue = [device newCommandQueue];
			if (![device.name hasPrefix:@"Adreno 650 ("] || ![device.name containsString:@"Arcturus"] || !queue) {
				report("FAIL device");
				return 2;
			}
			report("PASS device Adreno 650 Arcturus");
			int filter = [device respondsToSelector:@selector(supports32BitFloatFiltering)]
			    ? (int)device.supports32BitFloatFiltering : -1;
			report("INFO mps=%d float32_filter=%d", MPSSupportsMTLDevice(device), filter);
			histogram("sweep", NO, NO, NO);
			histogram("bgra", YES, NO, NO);
			histogram("rgba", YES, YES, NO);
			scale_test(NO);
			multiply("product", MatSize, MatSize, MatSize, NO, NO);
			multiply("small", 4, 4, 4, NO, NO);
			multiply("outer", MatSize, 1, MatSize, NO, NO);
			multiply("identity", MatSize, MatSize, MatSize, YES, NO);
			multiply("padded", MatSize, MatSize, MatSize + 4, NO, NO);
			report("BEGIN controls");
			NSError *error = nil;
			NSString *program = source;
#ifdef ARC_MPS_FP32
			if (filter != 1) {
				report("FAIL fp32-filter unsupported");
				return 2;
			}
			report("PASS fp32-filter enabled");
			program = [program stringByAppendingString:filter_source];
#endif
			controls = [device newLibraryWithSource:program options:nil error:&error];
			if (!controls) {
				report("FAIL library code=%ld %.96s", (long)error.code, error.localizedDescription.UTF8String ?: "");
				return 2;
			}
			histogram("atomic", YES, NO, YES);
			scale_test(YES);
			multiply("multiply", MatSize, MatSize, MatSize, NO, YES);
#ifdef ARC_MPS_FP32
			linear_test("r32", MTLPixelFormatR32Float, 1);
			linear_test("rg32", MTLPixelFormatRG32Float, 2);
			linear_test("rgba32", MTLPixelFormatRGBA32Float, 4);
#endif
			report("%s done cases=%u failures=%u", failures ? "FAIL" : "PASS", cases, failures);
			return failures ? 1 : 0;
		} @catch (NSException *exception) {
			report("FAIL exception %.48s %.80s", exception.name.UTF8String, exception.reason.UTF8String ?: "");
			return 2;
		}
	}
}
