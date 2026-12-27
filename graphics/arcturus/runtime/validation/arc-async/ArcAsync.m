// SPDX-License-Identifier: MIT
// Exercise the completion-handler APIs through the system device, with no engine symbols linked in.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <CoreFoundation/CoreFoundation.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

enum stage { Library, ComputeDesc, ComputeFn, Render, Reject, Count };
static const char *const names[] = { "library", "compute-desc", "compute-fn", "render", "reject" };
static mach_timebase_info_data_t scale;
static unsigned calls[Count];
static BOOL failed;
static id<MTLLibrary> library;
static id<MTLComputePipelineState> computeState;
static id<MTLRenderPipelineState> renderState;

static double
elapsed(uint64_t start)
{
	return (mach_absolute_time() - start) * (double)scale.numer / scale.denom / 1e6;
}

static void report(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void
report(const char *fmt, ...)
{
	char message[218], line[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(message, sizeof(message), fmt, ap);
	va_end(ap);
	int n = snprintf(line, sizeof(line), "ArcAsync[%d] %s\n", getpid(), message);
	if (n > 0 && (size_t)n < sizeof(line)) write(STDERR_FILENO, line, (size_t)n);
}

// Record the calling thread before hopping back. All counters and strong result references live on main.
// An off-thread completion can race the API return. Such a completion is valid, including on a cache hit.
static void
answer(enum stage stage, uint64_t start, id result, NSError *error)
{
	int onMain = pthread_main_np();
	double ms = elapsed(start);
	dispatch_async(dispatch_get_main_queue(), ^{
		unsigned count = ++calls[stage];
		BOOL gotError = [error isKindOfClass:[NSError class]];
		BOOL matched = stage == Reject ? (!result && gotError) : (result && !error);
		BOOL ok = count == 1 && !onMain && matched;
		report("%s callback %s count=%u main=%d result=%d error=%d code=%ld elapsed_ms=%.2f",
		    ok ? "PASS" : "FAIL", names[stage], count, onMain, result != nil, gotError, gotError ? (long)error.code : 0L, ms);
		if (!ok) failed = YES;
		if (ok && stage == Library) library = result;
		if (ok && stage == ComputeDesc) computeState = result;
		if (ok && stage == Render) renderState = result;
	});
}

static void
submit(id<MTLDevice> device, enum stage stage)
{
	report("BEGIN %s", names[stage]);
	uint64_t start;
	double ms;
	if (stage == Library) {
		NSMutableString *source = [@"#include <metal_stdlib>\nusing namespace metal;\n"
		    @"#if ARC_ASYNC_VALUE != 7\n#error changed options\n#endif\n"
		    @"kernel void stamp(device uint *out [[buffer(0)]], uint i [[thread_position_in_grid]])"
		    @"{ out[i] = i + ARC_ASYNC_VALUE; }\n"
		    @"kernel void stamp_changed(device uint *out [[buffer(0)]], uint i [[thread_position_in_grid]])"
		    @"{ out[i] = i + 91u; }\n"
		    @"vertex float4 arc_vertex(uint i [[vertex_id]], constant float4 *v [[buffer(0)]]) { return v[i]; }\n"
		    @"fragment float4 arc_fragment() { return float4(1, 0, 0, 1); }\n"
		    @"fragment float4 arc_changed() { return float4(0, 1, 0, 1); }\n" mutableCopy];
		MTLCompileOptions *options = [MTLCompileOptions new];
		options.preprocessorMacros = @{ @"ARC_ASYNC_VALUE": @7 };
		start = mach_absolute_time();
		[device newLibraryWithSource:source options:options completionHandler:^(id<MTLLibrary> lib, NSError *err) {
			answer(stage, start, lib, err);
		}];
		ms = elapsed(start);
		[source setString:@"#error changed source\n"];
		options.preprocessorMacros = @{ @"ARC_ASYNC_VALUE": @8 };
	} else if (stage == ComputeDesc || stage == ComputeFn) {
		id<MTLFunction> fn = [library newFunctionWithName:@"stamp"];
		if (!fn) {
			report("FAIL missing stamp");
			failed = YES;
			return;
		}
		if (stage == ComputeDesc) {
			id<MTLFunction> alternate = [library newFunctionWithName:@"stamp_changed"];
			if (!alternate) {
				report("FAIL missing stamp_changed");
				failed = YES;
				return;
			}
			MTLComputePipelineDescriptor *desc = [MTLComputePipelineDescriptor new];
			desc.computeFunction = fn;
			start = mach_absolute_time();
			[device newComputePipelineStateWithDescriptor:desc options:MTLPipelineOptionNone
			    completionHandler:^(id<MTLComputePipelineState> state, MTLComputePipelineReflection *unused, NSError *err) {
				(void)unused;
				answer(stage, start, state, err);
			}];
			ms = elapsed(start);
			desc.computeFunction = alternate;
			if (![desc.computeFunction.name isEqualToString:@"stamp_changed"]) {
				report("FAIL mutate compute-desc");
				failed = YES;
			}
		} else {
			start = mach_absolute_time();
			[device newComputePipelineStateWithFunction:fn completionHandler:^(id<MTLComputePipelineState> state, NSError *err) {
				answer(stage, start, state, err);
			}];
			ms = elapsed(start);
		}
	} else {
		id<MTLFunction> vertex = [library newFunctionWithName:@"arc_vertex"];
		id<MTLFunction> alternate = [library newFunctionWithName:@"arc_changed"];
		id<MTLFunction> fragment = [library newFunctionWithName:@"arc_fragment"];
		if (!vertex || !alternate || !fragment) {
			report("FAIL missing render function");
			failed = YES;
			return;
		}
		MTLRenderPipelineDescriptor *desc = [MTLRenderPipelineDescriptor new];
		desc.fragmentFunction = fragment;
		desc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
		// Reject starts without a vertex. Never clear a function after setting it.
		if (stage == Render) desc.vertexFunction = vertex;
		start = mach_absolute_time();
		[device newRenderPipelineStateWithDescriptor:desc completionHandler:^(id<MTLRenderPipelineState> state, NSError *err) {
			answer(stage, start, state, err);
		}];
		ms = elapsed(start);
		if (stage == Render) desc.fragmentFunction = alternate;
		else desc.vertexFunction = vertex;
		if (![desc.vertexFunction.name isEqualToString:@"arc_vertex"] ||
		    ![desc.fragmentFunction.name isEqualToString:stage == Render ? @"arc_changed" : @"arc_fragment"]) {
			report("FAIL mutate %s", names[stage]);
			failed = YES;
		}
	}
	if (ms > 2000) failed = YES;
	report("%s return %s ms=%.2f", ms <= 2000 ? "PASS" : "FAIL", names[stage], ms);
}

// Run the two states returned by the descriptor callbacks. A changed kernel
// adds 91 instead of 7. A changed fragment writes green over the blue clear.
static BOOL
finish(id<MTLCommandBuffer> cb, const char *name)
{
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	[cb addCompletedHandler:^(__unused id<MTLCommandBuffer> result) {
		dispatch_semaphore_signal(done);
	}];
	[cb commit];
	if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC)) ||
	    cb.status != MTLCommandBufferStatusCompleted || cb.error) {
		report("FAIL snapshot %s status=%lu code=%ld", name, (unsigned long)cb.status, (long)cb.error.code);
		return NO;
	}
	return YES;
}

static BOOL
check_compute(id<MTLCommandQueue> queue)
{
	enum { count = 16 };
	id<MTLBuffer> dst = [queue.device newBufferWithLength:count * sizeof(uint32_t) options:MTLResourceStorageModeShared];
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
	if (!dst.contents || !enc || !computeState || computeState.maxTotalThreadsPerThreadgroup < count) {
		report("FAIL snapshot compute-desc setup");
		return NO;
	}
	memset(dst.contents, 0x5a, dst.length);
	[enc setComputePipelineState:computeState];
	[enc setBuffer:dst offset:0 atIndex:0];
	[enc dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(count, 1, 1)];
	[enc endEncoding];
	if (!finish(cb, "compute-desc")) return NO;
	const uint32_t *words = dst.contents;
	for (unsigned i = 0; i < count; i++) {
		if (words[i] != i + 7) {
			report("FAIL snapshot compute-desc index=%u got=%u expected=%u", i, words[i], i + 7);
			return NO;
		}
	}
	report("PASS snapshot compute-desc words=%u add=7", count);
	return YES;
}

static BOOL
check_render(id<MTLCommandQueue> queue)
{
	enum { width = 64, height = 16, pitch = 4 * width };
	const float positions[][4] = {{-1, -1, 0, 1}, {3, -1, 0, 1}, {-1, 3, 0, 1}};
	MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
	    width:width height:height mipmapped:NO];
	desc.usage = MTLTextureUsageRenderTarget;
	desc.storageMode = MTLStorageModePrivate;
	id<MTLTexture> target = [queue.device newTextureWithDescriptor:desc];
	id<MTLBuffer> dst = [queue.device newBufferWithLength:pitch * height options:MTLResourceStorageModeShared];
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	if (!target || !dst.contents || !cb || !renderState) {
		report("FAIL snapshot render setup");
		return NO;
	}
	memset(dst.contents, 0x5a, dst.length);
	MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
	pass.colorAttachments[0].texture = target;
	pass.colorAttachments[0].loadAction = MTLLoadActionClear;
	pass.colorAttachments[0].storeAction = MTLStoreActionStore;
	pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 1, 1);
	id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
	if (!enc) {
		report("FAIL snapshot render encoder");
		return NO;
	}
	[enc setRenderPipelineState:renderState];
	[enc setVertexBytes:positions length:sizeof(positions) atIndex:0];
	[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	[enc endEncoding];
	id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
	if (!blit) {
		report("FAIL snapshot render blit");
		return NO;
	}
	[blit copyFromTexture:target sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
	    sourceSize:MTLSizeMake(width, height, 1) toBuffer:dst destinationOffset:0
	    destinationBytesPerRow:pitch destinationBytesPerImage:pitch * height];
	[blit endEncoding];
	if (!finish(cb, "render")) return NO;
	const uint32_t *words = dst.contents;
	for (unsigned i = 0; i < width * height; ++i) {
		if (words[i] != 0xffff0000u) {
			report("FAIL snapshot render index=%u got=%08x expected=ffff0000", i, words[i]);
			return NO;
		}
	}
	report("PASS snapshot render pixels=%u bgra=ffff0000", width * height);
	return YES;
}

int
main(void)
{
	@autoreleasepool {
		if (!pthread_main_np() || mach_timebase_info(&scale) != KERN_SUCCESS || !scale.denom) return 2;
		// Independent of main, so even an API that never returns has a bounded run.
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_SEC),
		    dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
			report("FAIL timeout 100s");
			_exit(2);
		});
		id<MTLDevice> device = MTLCreateSystemDefaultDevice();
		if (![device.name hasPrefix:@"Adreno 650 ("] || ![device.name containsString:@"Arcturus"]) {
			report("FAIL device");
			return 1;
		}
		report("PASS device Adreno 650 Arcturus");
		for (enum stage s = Library; s < Count && !failed; ++s) {
			@autoreleasepool {
				submit(device, s);
				while (!calls[s] && !failed) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, true);
			}
		}
		if (!failed) {
			id<MTLCommandQueue> queue = [device newCommandQueue];
			if (!check_compute(queue) || !check_render(queue)) failed = YES;
		}
		// Drain any second callbacks already in flight before reporting final counts.
		uint64_t last = mach_absolute_time();
		while (elapsed(last) < 1000) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, true);
		for (unsigned i = 0; i < Count; ++i) if (calls[i] != 1) failed = YES;
		report("%s done calls=%u,%u,%u,%u,%u", failed ? "FAIL" : "PASS", calls[Library], calls[ComputeDesc],
		    calls[ComputeFn], calls[Render], calls[Reject]);
		return failed ? 1 : 0;
	}
}
