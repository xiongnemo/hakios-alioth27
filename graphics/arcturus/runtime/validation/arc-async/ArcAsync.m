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

// Record the calling thread before hopping back. All counters and the strong library reference live on main.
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
		if (stage == Library && count == 1) library = result;
	});
}

static void
submit(id<MTLDevice> device, enum stage stage)
{
	report("BEGIN %s", names[stage]);
	uint64_t start;
	if (stage == Library) {
		NSMutableString *source = [@"#include <metal_stdlib>\nusing namespace metal;\n"
		    @"#if ARC_ASYNC_VALUE != 7\n#error changed options\n#endif\n"
		    @"kernel void stamp(device uint *out [[buffer(0)]], uint i [[thread_position_in_grid]])"
		    @"{ out[i] = i + ARC_ASYNC_VALUE; }\n"
		    @"vertex float4 arc_vertex(uint i [[vertex_id]]) { return float4(float(i), 0, 0, 1); }\n"
		    @"fragment float4 arc_fragment() { return float4(1.0f); }\n" mutableCopy];
		MTLCompileOptions *options = [MTLCompileOptions new];
		options.preprocessorMacros = @{ @"ARC_ASYNC_VALUE": @7 };
		start = mach_absolute_time();
		[device newLibraryWithSource:source options:options completionHandler:^(id<MTLLibrary> lib, NSError *err) {
			answer(stage, start, lib, err);
		}];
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
			MTLComputePipelineDescriptor *desc = [MTLComputePipelineDescriptor new];
			desc.computeFunction = fn;
			start = mach_absolute_time();
			[device newComputePipelineStateWithDescriptor:desc options:MTLPipelineOptionNone
			    completionHandler:^(id<MTLComputePipelineState> state, MTLComputePipelineReflection *unused, NSError *err) {
				(void)unused;
				answer(stage, start, state, err);
			}];
			desc.computeFunction = nil;
		} else {
			start = mach_absolute_time();
			[device newComputePipelineStateWithFunction:fn completionHandler:^(id<MTLComputePipelineState> state, NSError *err) {
				answer(stage, start, state, err);
			}];
		}
	} else {
		id<MTLFunction> vertex = [library newFunctionWithName:@"arc_vertex"];
		MTLRenderPipelineDescriptor *desc = [MTLRenderPipelineDescriptor new];
		desc.fragmentFunction = [library newFunctionWithName:@"arc_fragment"];
		if (!vertex || !desc.fragmentFunction) {
			report("FAIL missing render function");
			failed = YES;
			return;
		}
		desc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
		desc.vertexFunction = stage == Render ? vertex : nil;
		start = mach_absolute_time();
		[device newRenderPipelineStateWithDescriptor:desc completionHandler:^(id<MTLRenderPipelineState> state, NSError *err) {
			answer(stage, start, state, err);
		}];
		// Invert the descriptor so the error case also checks snapshotting.
		desc.vertexFunction = stage == Render ? nil : vertex;
	}
	double ms = elapsed(start);
	if (ms > 2000) failed = YES;
	report("%s return %s ms=%.2f", ms <= 2000 ? "PASS" : "FAIL", names[stage], ms);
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
		// Drain any second callbacks already in flight before reporting final counts.
		uint64_t last = mach_absolute_time();
		while (elapsed(last) < 1000) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, true);
		for (unsigned i = 0; i < Count; ++i) if (calls[i] != 1) failed = YES;
		report("%s done calls=%u,%u,%u,%u,%u", failed ? "FAIL" : "PASS", calls[Library], calls[ComputeDesc],
		    calls[ComputeFn], calls[Render], calls[Reject]);
		return failed ? 1 : 0;
	}
}
