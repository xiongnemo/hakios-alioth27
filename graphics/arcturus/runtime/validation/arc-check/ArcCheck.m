// SPDX-License-Identifier: MIT
// Two clients of the system Metal framework. No private driver API or engine linked into either.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#ifdef ARC_UI
#import <UIKit/UIKit.h>
#endif
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

static void
report(const char *format, ...) __attribute__((format(printf, 1, 2)));

static void
report(const char *format, ...)
{
	char msg[384], line[448];
	va_list args;

	va_start(args, format);
	vsnprintf(msg, sizeof(msg), format, args);
	va_end(args);
	int n = snprintf(line, sizeof(line), "ArcCheck[%d] %s\n", getpid(), msg);
	if (n <= 0 || (size_t)n >= sizeof(line)) return;
#ifdef ARC_UI
	// SpringBoard can start apps with stderr redirected to /dev/null.
	static int fd;
	static dispatch_once_t once;
	dispatch_once(&once, ^{ fd = open("/dev/console", O_WRONLY | O_NOCTTY); });
	if (fd >= 0 && write(fd, line, n) == n) return;
	NSLog(@"%s", line);
#else
	write(STDERR_FILENO, line, n);
#endif
}

static BOOL
fail(const char *stage, NSError *error)
{
	report("FAIL %s %s", stage, error ? error.localizedDescription.UTF8String : "");
	return NO;
}

#ifndef ARC_UI_FPS
static BOOL
submit(id<MTLCommandBuffer> cb, const char *stage)
{
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	[cb addCompletedHandler:^(__unused id<MTLCommandBuffer> completed) {
		dispatch_semaphore_signal(done);
	}];
	[cb commit];
	if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC))) {
		report("FAIL %s timeout status=%lu", stage, (unsigned long)cb.status);
		return NO;
	}
	if (cb.status != MTLCommandBufferStatusCompleted || cb.error) return fail(stage, cb.error);
	report("PASS %s completed", stage);
	return YES;
}

#endif

static BOOL
clear(id<MTLCommandBuffer> cb, id<MTLTexture> texture, MTLClearColor color)
{
	MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
	pass.colorAttachments[0].texture = texture;
	pass.colorAttachments[0].loadAction = MTLLoadActionClear;
	pass.colorAttachments[0].storeAction = MTLStoreActionStore;
	pass.colorAttachments[0].clearColor = color;
	id<MTLRenderCommandEncoder> encoder = [cb renderCommandEncoderWithDescriptor:pass];
	if (!encoder) return fail("render-encoder", cb.error);
	[encoder endEncoding];
	return YES;
}

#ifdef ARC_UI_FPS
#include "frame_probe.h"
#else
static BOOL
pixels(id<MTLCommandQueue> queue)
{
	// Odd dimensions and four bytes of padding per row. Change red and blue on the same resource.
	enum { width = 63, height = 33, pitch = 256 };
	MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
	    width:width height:height mipmapped:NO];
	desc.usage = MTLTextureUsageRenderTarget;
	desc.storageMode = MTLStorageModePrivate;
	id<MTLTexture> texture = [queue.device newTextureWithDescriptor:desc];
	id<MTLBuffer> dst = [queue.device newBufferWithLength:pitch * height options:MTLResourceStorageModeShared];
	if (!texture || !dst.contents) return fail("pixel-storage", nil);
	for (unsigned i = 0; i < 2; ++i) {
		memset(dst.contents, 0x5a, dst.length);
		id<MTLCommandBuffer> cb = [queue commandBuffer];
		if (!cb) return fail("clear-buffer", nil);
		if (!clear(cb, texture, MTLClearColorMake(!i, 1, i, 1))) return NO;
		id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
		if (!blit) return fail("blit-encoder", cb.error);
		[blit copyFromTexture:texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
		    sourceSize:MTLSizeMake(width, height, 1) toBuffer:dst destinationOffset:0
		    destinationBytesPerRow:pitch destinationBytesPerImage:pitch * height];
		[blit endEncoding];
		if (!submit(cb, "clear-blit")) return NO;
		const uint32_t expected = i ? 0xff00ffffu : 0xffffff00u;
		const uint32_t *words = dst.contents;
		for (unsigned y = 0; y < height; y++) {
			for (unsigned x = 0; x < width; x++) {
				uint32_t got = words[y * (pitch / 4) + x];
				if (got != expected) {
					report("FAIL pixels pass=%u x=%u y=%u got=%08x expected=%08x", i, x, y, got, expected);
					return NO;
				}
			}
		}
		report("PASS pixels pass=%u count=%u bgra=%08x", i, width * height, expected);
	}
	return YES;
}

static BOOL
compute(id<MTLCommandQueue> queue)
{
	// Include the compiler service in this test. The clear/blit result is independent of it.
	NSString *source = @"#include <metal_stdlib>\nusing namespace metal;\n"
	    @"kernel void stamp(device uint *out [[buffer(0)]], uint i [[thread_position_in_grid]])"
	    @"{ out[i] = 3u * i + 17u; }";
	NSError *error = nil;
	report("BEGIN compute source");
	id<MTLLibrary> lib = [queue.device newLibraryWithSource:source options:nil error:&error];
	if (!lib) return fail("compute-library", error);
	id<MTLFunction> fn = [lib newFunctionWithName:@"stamp"];
	if (!fn) return fail("compute-function", nil);
	report("BEGIN compute pipeline");
	id<MTLComputePipelineState> state = [queue.device newComputePipelineStateWithFunction:fn error:&error];
	if (!state) return fail("compute-pipeline", error);
	enum { groups = 64, threads = 16, count = groups * threads };
	id<MTLBuffer> buf = [queue.device newBufferWithLength:count * sizeof(uint32_t) options:MTLResourceStorageModeShared];
	if (!buf.contents || state.maxTotalThreadsPerThreadgroup < threads) return fail("compute-storage", nil);
	memset(buf.contents, 0x5a, buf.length);
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
	if (!enc) return fail("compute-encoder", cb.error);
	[enc setComputePipelineState:state];
	[enc setBuffer:buf offset:0 atIndex:0];
	[enc dispatchThreadgroups:MTLSizeMake(groups, 1, 1) threadsPerThreadgroup:MTLSizeMake(threads, 1, 1)];
	[enc endEncoding];
	if (!submit(cb, "dispatch")) return NO;
	const uint32_t *out = buf.contents;
	for (unsigned i = 0; i < count; i++) {
		if (out[i] != 3 * i + 17) {
			report("FAIL compute index=%u got=%u expected=%u", i, out[i], 3 * i + 17);
			return NO;
		}
	}
	report("PASS compute groups=%u count=%u", groups, count);
	return YES;
}

#ifndef ARC_UI
#include "draw.h"

static BOOL
draw(id<MTLDevice> device)
{
	if (!device) return fail("no-device", nil);
	BOOL nameOK = [device.name hasPrefix:@"Adreno 650 ("] && [device.name containsString:@"Arcturus"];
	report("%s device name=%s", nameOK ? "PASS" : "FAIL", device.name.UTF8String ?: "(null)");
	id<MTLCommandQueue> queue = [device newCommandQueue];
	if (!queue) return fail("no-queue", nil);

	NSError *error = nil;
	NSString *source = @"#include <metal_stdlib>\nusing namespace metal;\n"
	    @"struct Point { float4 position [[position]]; };\n"
	    @"vertex Point arc_vertex(uint i [[vertex_id]], constant float4 *v [[buffer(0)]])"
	    @"{ Point p; p.position = v[i]; return p; }\n"
	    @"fragment float4 arc_fragment(constant float4 &c [[buffer(0)]]) { return c; }\n";
	report("BEGIN draw source");
	id<MTLLibrary> lib = [device newLibraryWithSource:source options:nil error:&error];
	if (!lib) return fail("draw-library", error);
	MTLRenderPipelineDescriptor *pipeline = [MTLRenderPipelineDescriptor new];
	pipeline.vertexFunction = [lib newFunctionWithName:@"arc_vertex"];
	pipeline.fragmentFunction = [lib newFunctionWithName:@"arc_fragment"];
	if (!pipeline.vertexFunction || !pipeline.fragmentFunction) return fail("draw-functions", nil);
	MTLRenderPipelineColorAttachmentDescriptor *color = pipeline.colorAttachments[0];
	color.pixelFormat = MTLPixelFormatBGRA8Unorm;
	color.blendingEnabled = YES;
	color.sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
	color.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
	color.sourceAlphaBlendFactor = MTLBlendFactorOne;
	color.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
	pipeline.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
	report("BEGIN draw pipeline");
	id<MTLRenderPipelineState> state = [device newRenderPipelineStateWithDescriptor:pipeline error:&error];
	if (!state) return fail("draw-pipeline", error);
	MTLDepthStencilDescriptor *depth = [MTLDepthStencilDescriptor new];
	depth.depthCompareFunction = MTLCompareFunctionLess;
	depth.depthWriteEnabled = YES;
	id<MTLDepthStencilState> less = [device newDepthStencilStateWithDescriptor:depth];
	if (!less) return fail("draw-depth", nil);

	MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:color.pixelFormat
	    width:DrawWidth height:DrawHeight mipmapped:NO];
	desc.usage = MTLTextureUsageRenderTarget;
	desc.storageMode = MTLStorageModePrivate;
	id<MTLTexture> target = [device newTextureWithDescriptor:desc];
	desc.pixelFormat = pipeline.depthAttachmentPixelFormat;
	id<MTLTexture> z = [device newTextureWithDescriptor:desc];
	id<MTLBuffer> dst = [device newBufferWithLength:DrawPitch * DrawHeight options:MTLResourceStorageModeShared];
	if (!target || !z || !dst.contents) return fail("draw-storage", nil);

	for (unsigned draws = DrawCells - 1; draws <= DrawCells + 1; ++draws) {
		report("BEGIN triangles draws=%u", draws);
		memset(dst.contents, 0x5a, dst.length);
		MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
		pass.colorAttachments[0].texture = target;
		pass.colorAttachments[0].loadAction = MTLLoadActionClear;
		pass.colorAttachments[0].storeAction = MTLStoreActionStore;
		pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 1, 1);
		pass.depthAttachment.texture = z;
		pass.depthAttachment.loadAction = MTLLoadActionClear;
		pass.depthAttachment.storeAction = MTLStoreActionDontCare;
		pass.depthAttachment.clearDepth = 1;
		id<MTLCommandBuffer> cb = [queue commandBuffer];
		id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
		if (!enc) return fail("draw-encoder", cb.error);
		[enc setRenderPipelineState:state];
		[enc setDepthStencilState:less];
		[enc setViewport:(MTLViewport){DrawX, DrawY, DrawViewW, DrawViewH, 0, 1}];
		for (unsigned i = 0; i < draws; ++i) {
			Triangle t = triangle(i, draws);
			[enc setVertexBytes:t.positions length:sizeof(t.positions) atIndex:0];
			[enc setFragmentBytes:t.color length:sizeof(t.color) atIndex:0];
			[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
		}
		[enc endEncoding];
		id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
		if (!blit) return fail("draw-blit-encoder", cb.error);
		[blit copyFromTexture:target sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
		    sourceSize:MTLSizeMake(DrawWidth, DrawHeight, 1) toBuffer:dst destinationOffset:0
		    destinationBytesPerRow:DrawPitch destinationBytesPerImage:DrawPitch * DrawHeight];
		[blit endEncoding];
		if (!submit(cb, "draw-blit")) return NO;

		DrawStats stats;
		if (!check_draw(dst.contents, draws, &stats)) {
			report("FAIL triangles draws=%u x=%u y=%u got=%08x expected=%08x",
			    draws, stats.x, stats.y, stats.actual, stats.expected);
			return NO;
		}
		report("PASS triangles draws=%u size=%ux%u checked=%u outside=%u blend=%u depth-rejected=%u far=%u",
		    draws, DrawWidth, DrawHeight, stats.checked, stats.outside, stats.blended, stats.rejected, stats.far);
	}
	return nameOK;
}
#endif

static BOOL
check(id<MTLDevice> device, BOOL withCompute, id<CAMetalDrawable> drawable, unsigned cycle)
{
	if (!device) return fail("no-device", nil);
	BOOL nameOK = [device.name hasPrefix:@"Adreno 650 ("] && [device.name containsString:@"Arcturus"];
	report("%s device name=%s", nameOK ? "PASS" : "FAIL", device.name.UTF8String ?: "(null)");
	id<MTLCommandQueue> queue = [device newCommandQueue];
	if (!queue) return fail("no-queue", nil);
	if (!pixels(queue)) return NO;
	if (drawable) {
		id<MTLCommandBuffer> cb = [queue commandBuffer];
		if (!cb) return fail("drawable-buffer", nil);
		MTLClearColor color = cycle % 2 ? MTLClearColorMake(0, 0.8, 0.5, 1) : MTLClearColorMake(0, 0.4, 1, 1);
		if (!clear(cb, drawable.texture, color)) return NO;
		[cb presentDrawable:drawable];
		if (!submit(cb, "present-request")) return NO;
	} else {
		report("SKIP present headless");
	}
	if (withCompute) {
		if (!compute(queue)) return NO;
	} else {
		report("SKIP compute disabled");
	}
	return nameOK;
}

#ifdef ARC_UI
#ifdef ARC_UI_PROBE
// Observe the same label on both activations. Never ask UIKit for a snapshot
// or force a redraw here. Either could conceal a missed display invalidation.
@interface ArcLabel : UILabel
@end

@implementation ArcLabel
- (void)drawTextInRect:(CGRect)rect
{
	[super drawTextInRect:rect];
	report("UI draw main=%d text=%s", (int)NSThread.isMainThread, self.text.UTF8String);
}
@end
#endif

@interface ArcDelegate : UIResponder <UIApplicationDelegate>
@property(nonatomic, strong) UIWindow *window;
@end

@implementation ArcDelegate {
	CAMetalLayer *_layer;
	UILabel *_status;
#ifdef ARC_UI_PROBE
	CALayer *_badge;
#endif
	dispatch_queue_t _worker;
	unsigned _cycle;
}

- (BOOL)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)options
{
	_worker = dispatch_queue_create("com.hakios.ArcCheck", DISPATCH_QUEUE_SERIAL);
	self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
	UIViewController *controller = [UIViewController new];
	self.window.rootViewController = controller;
	UIView *view = controller.view;
	view.backgroundColor = UIColor.blackColor;
	_layer = [CAMetalLayer layer];
	_layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
	[view.layer addSublayer:_layer];
#ifdef ARC_UI_PROBE
	_badge = [CALayer layer];
	[view.layer addSublayer:_badge];
	_status = [[ArcLabel alloc] initWithFrame:CGRectZero];
#else
	_status = [[UILabel alloc] initWithFrame:CGRectZero];
#endif
	_status.textColor = UIColor.whiteColor;
	_status.backgroundColor = [UIColor colorWithWhite:0 alpha:0.72];
	_status.font = [UIFont boldSystemFontOfSize:22];
	_status.textAlignment = NSTextAlignmentCenter;
	[view addSubview:_status];
	[self.window makeKeyAndVisible];
	return YES;
}

- (void)applicationDidEnterBackground:(UIApplication *)app
{
	report("BACKGROUND cycle=%u", _cycle);
}

#ifdef ARC_UI_PROBE
- (void)showResult:(BOOL)pass cycle:(unsigned)cycle
{
	NSString *text = [NSString stringWithFormat:@"ArcCheck %u  %@", cycle, pass ? @"PASS" : @"FAIL"];
	CGRect bounds = self.window.rootViewController.view.bounds;
	CGFloat side = bounds.size.width * 0.10;
	CGPoint point = CGPointMake(bounds.size.width * (cycle % 2 ? 0.25 : 0.75), bounds.size.height * 0.40);
	[CATransaction begin];
	[CATransaction setDisableActions:YES];
	[CATransaction setCompletionBlock:^{
		report("UI completion cycle=%u main=%d", cycle, (int)NSThread.isMainThread);
	}];
	_status.text = text;
	_badge.bounds = CGRectMake(0, 0, side, side);
	_badge.position = point;
	_badge.backgroundColor = (cycle % 2 ? UIColor.redColor : UIColor.yellowColor).CGColor;
	report("UI assigned cycle=%u match=%d dirty=%d badge=%s", cycle, (int)[_status.text isEqualToString:text],
	    (int)_status.layer.needsDisplay, cycle % 2 ? "left-red" : "right-yellow");
	[CATransaction commit];
	report("UI committed cycle=%u", cycle);
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{
		CALayer *front = self->_badge.presentationLayer;
		report("UI later cycle=%u current=%u match=%d dirty=%d badge-position=%s", cycle, self->_cycle,
		    (int)[self->_status.text isEqualToString:text], (int)self->_status.layer.needsDisplay,
		    !front ? "unknown" : CGPointEqualToPoint(front.position, point) ? "current" : "other");
	});
}
#endif

- (void)applicationDidBecomeActive:(UIApplication *)app
{
	unsigned cycle = ++_cycle;
	report("BEGIN ui cycle=%u", cycle);
	CGRect bounds = self.window.rootViewController.view.bounds;
	_status.frame = CGRectMake(0, CGRectGetMidY(bounds)-35, bounds.size.width, 70);
	_status.text = [NSString stringWithFormat:@"ArcCheck %u  Testing", cycle];
#ifdef ARC_UI_PROBE
	report("UI active cycle=%u main=%d dirty=%d", cycle, (int)NSThread.isMainThread, (int)_status.layer.needsDisplay);
#endif
	_layer.frame = bounds;
	_layer.contentsScale = self.window.screen.scale;
	_layer.drawableSize = CGSizeMake(bounds.size.width * _layer.contentsScale, bounds.size.height * _layer.contentsScale);
	id<MTLDevice> device = MTLCreateSystemDefaultDevice();
	if (!device) {
		report("FAIL no-device");
		report("END ui cycle=%u FAIL", cycle);
		_status.text = @"ArcCheck  No Metal device";
		return;
	}
	_layer.device = device;
	CAMetalLayer *layer = _layer;
	dispatch_async(_worker, ^{
		@autoreleasepool {
			id<CAMetalDrawable> drawable = [layer nextDrawable];
			BOOL pass = drawable ? check(device, YES, drawable, cycle) : fail("drawable", nil);
			report("END ui cycle=%u %s", cycle, pass ? "PASS" : "FAIL");
			dispatch_async(dispatch_get_main_queue(), ^{
#ifdef ARC_UI_PROBE
				report("UI callback cycle=%u current=%u main=%d", cycle, self->_cycle, (int)NSThread.isMainThread);
				if (self->_cycle == cycle) [self showResult:pass cycle:cycle];
#else
				if (self->_cycle == cycle) {
					self->_status.text = [NSString stringWithFormat:@"ArcCheck %u  %@", cycle, pass ? @"PASS" : @"FAIL"];
				}
#endif
			});
		}
	});
}
@end
#endif
#endif

int main(int argc, char **argv)
{
	@autoreleasepool {
#ifdef ARC_UI
		return UIApplicationMain(argc, argv, nil, NSStringFromClass(ArcDelegate.class));
#else
		if (argc == 2 && !strcmp(argv[1], "--draw")) {
			report("BEGIN draw");
			BOOL pass = draw(MTLCreateSystemDefaultDevice());
			report("END draw %s", pass ? "PASS" : "FAIL");
			return pass ? 0 : 1;
		}
		BOOL withCompute = argc == 2 && !strcmp(argv[1], "--compute");
		if (argc != 1 && !withCompute) {
			report("usage: ArcCheck [--compute | --draw]");
			return 2;
		}
		report("BEGIN offscreen compute=%d", (int)withCompute);
		BOOL pass = check(MTLCreateSystemDefaultDevice(), withCompute, nil, 0);
		report("END offscreen %s", pass ? "PASS" : "FAIL");
		return pass ? 0 : 1;
#endif
	}
}
