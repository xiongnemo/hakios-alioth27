// SPDX-License-Identifier: MIT
// Optional UIKit entry point in ArcCheck.m, using the same console and clear pass.
#include "cadence.h"

static uint64_t
micros(CFTimeInterval seconds)
{
	return seconds > 0 ? (uint64_t)(seconds * 1e6 + 0.5) : 0;
}

static uint64_t
clock_us(void)
{
	return micros(CACurrentMediaTime());
}

static void
distribution(unsigned request, const char *name, Series *series)
{
	sort_samples(series);
	report("FPS request=%u %s n=%u p50=%u p95=%u p99=%u max=%u", request, name, series->count,
	    quantile(series, 50), quantile(series, 95), quantile(series, 99), quantile(series, 100));
}

@interface ArcDelegate : UIResponder <UIApplicationDelegate>
@property(nonatomic, strong) UIWindow *window;
@end

@implementation ArcDelegate {
	CAMetalLayer *_layer;
	UILabel *_status;
	CADisplayLink *_link;
	id<MTLCommandQueue> _queue;
	dispatch_queue_t _worker;
	dispatch_group_t _pending;
	dispatch_semaphore_t _capacity;
	BOOL _started, _finished;
	unsigned _request, _count;
	uint64_t _start;
	Tick _ticks[MaxTicks];
}

- (BOOL)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)options
{
	self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
	self.window.rootViewController = [UIViewController new];
	UIView *view = self.window.rootViewController.view;
	view.backgroundColor = UIColor.blackColor;
	_layer = [CAMetalLayer layer];
	_layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
	[view.layer addSublayer:_layer];
	_status = [UILabel new];
	_status.textColor = UIColor.whiteColor;
	_status.backgroundColor = [UIColor colorWithWhite:0 alpha:0.72];
	_status.textAlignment = NSTextAlignmentCenter;
	_status.numberOfLines = 2;
	[view addSubview:_status];
	[self.window makeKeyAndVisible];
	return YES;
}

- (void)finish:(BOOL)ok
{
	_finished = YES;
	[_link invalidate];
	_link = nil;
	report("END fps %s", ok ? "PASS" : "FAIL");
	_status.text = ok ? @"ArcCheck  Sample complete\nSee the timing log" : @"ArcCheck  Sample failed";
}

// Called off the display link's thread. Every queue item has a distinct slot.
// Release the slot limit only after the GPU completion callback or an error.
- (void)encode:(unsigned)i
{
	Tick *t = &_ticks[i];
	id<CAMetalDrawable> drawable = [_layer nextDrawable];
	id<MTLCommandBuffer> cb = drawable ? [_queue commandBuffer] : nil;
	double shade = 0.15 + (i % 90) / 135.0;
	if (!cb || !clear(cb, drawable.texture, MTLClearColorMake(shade, 0.25, 1 - shade, 1))) {
		t->result = drawable ? Failed : NoDrawable;
		dispatch_semaphore_signal(_capacity);
		dispatch_group_leave(_pending);
		return;
	}
	[cb presentDrawable:drawable];
	[cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
		t->complete = clock_us();
		t->result = done.status == MTLCommandBufferStatusCompleted && !done.error ? Completed : Failed;
		dispatch_semaphore_signal(self->_capacity);
		dispatch_group_leave(self->_pending);
	}];
	t->submit = clock_us();
	[cb commit];
}

- (void)tick:(CADisplayLink *)link
{
	uint64_t now = clock_us();
	if (link != _link || now >= _start + SampleSeconds * 1000000ull) return;
	if (_count == MaxTicks) {
		[self finish:fail("fps-sample-limit", nil)];
		return;
	}
	unsigned i = _count++;
	Tick *t = &_ticks[i];
	*t = (Tick){.arrival = now, .stamp = micros(link.timestamp), .target = micros(link.targetTimestamp),
	    .duration = micros(link.duration)};
	if (dispatch_semaphore_wait(_capacity, DISPATCH_TIME_NOW)) {
		t->result = Busy;
		return;
	}
	dispatch_group_enter(_pending);
	dispatch_async(_worker, ^{
		@autoreleasepool {
			[self encode:i];
		}
	});
}

- (BOOL)summarize
{
	Cadence s;
	BOOL ok = cadence(&s, _ticks, _count, _start);
	report("FPS request=%u target-count=%u callbacks=%u busy=%u nil-drawable=%u failed=%u "
	    "submitted=%u completed=%u submit-in-window=%u complete-in-window=%u",
	    _request, _request * SampleSeconds, s.callbacks, s.busy, s.noDrawable, s.failed,
	    s.submitted, s.completed, s.submitInWindow, s.completeInWindow);
	report("FPS request=%u callback-rate=%.2f link-gaps=%u extra-link-slots=%u", _request,
	    s.callbacks / (double)SampleSeconds, s.gaps, s.skippedSlots);
	distribution(_request, "callback-us", &s.interval);
	distribution(_request, "link-stamp-us", &s.linkInterval);
	distribution(_request, "link-target-span-us", &s.targetSpan);
	distribution(_request, "link-duration-us", &s.duration);
	distribution(_request, "extra-link-slots", &s.missed);
	distribution(_request, "callback-to-commit-us", &s.submitLag);
	distribution(_request, "commit-to-handler-us", &s.completionLag);
	report("%s fps request=%u", ok ? "PASS" : "FAIL", _request);
	return ok;
}

- (void)sample:(unsigned)request
{
	_count = 0;
	_request = request;
	_status.text = request ? [NSString stringWithFormat:@"ArcCheck  Request %u/s", request] : @"ArcCheck  Default";
	report("BEGIN fps request=%u", request);
	_link = [CADisplayLink displayLinkWithTarget:self selector:@selector(tick:)];
	if (request) _link.preferredFrameRateRange = CAFrameRateRangeMake(request, request, request);
	CAFrameRateRange range = _link.preferredFrameRateRange;
	report("FPS request=%u configured=%.1f..%.1f preferred=%.1f", request, range.minimum, range.maximum, range.preferred);
	_start = clock_us() + WarmSeconds * 1000000ull;
	[_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (WarmSeconds + SampleSeconds) * NSEC_PER_SEC),
	    dispatch_get_main_queue(), ^{
		if (self->_finished) return;
		[self->_link invalidate];
		self->_link = nil;
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
			if (!self->_finished && self->_request == request) [self finish:fail("fps-drain-timeout", nil)];
		});
		dispatch_group_notify(self->_pending, dispatch_get_main_queue(), ^{
			if (self->_finished) return;
			BOOL ok = [self summarize];
			if (!ok || request == 120) [self finish:ok];
			else [self sample:request ? 120 : 60];
		});
	});
}

- (void)applicationWillResignActive:(UIApplication *)app
{
	if (_started && !_finished) [self finish:fail("fps-interrupted", nil)];
}

- (void)applicationDidBecomeActive:(UIApplication *)app
{
	if (_started) return;
	_started = YES;
	report("BEGIN fps warm=%u seconds=%u", WarmSeconds, SampleSeconds);
	CGRect bounds = self.window.rootViewController.view.bounds;
	_status.frame = CGRectMake(0, CGRectGetMidY(bounds)-35, bounds.size.width, 70);
	id<MTLDevice> device = MTLCreateSystemDefaultDevice();
	if (![device.name hasPrefix:@"Adreno 650 ("] || ![device.name containsString:@"Arcturus"]) {
		report("FAIL device name=%s", device.name.UTF8String ?: "(null)");
		[self finish:NO];
		return;
	}
	report("PASS device name=%s", device.name.UTF8String);
	_layer.device = device;
	_layer.frame = bounds;
	_layer.contentsScale = self.window.screen.scale;
	_layer.drawableSize = CGSizeMake(bounds.size.width * _layer.contentsScale, bounds.size.height * _layer.contentsScale);
	_queue = [device newCommandQueue];
	if (!_queue) {
		[self finish:fail("fps-no-queue", nil)];
		return;
	}
	_worker = dispatch_queue_create("com.hakios.ArcCheck.frames", DISPATCH_QUEUE_SERIAL);
	_capacity = dispatch_semaphore_create(2);
	_pending = dispatch_group_create();
	const char *policy = getenv("CA_FRAME_RATE_POLICY");
	BOOL key = [[NSBundle.mainBundle objectForInfoDictionaryKey:@"CADisableMinimumFrameDurationOnPhone"] boolValue];
	report("FPS screen maximumFramesPerSecond=%ld drawable=%.0fx%.0f low-power=%d min-disabled=%d policy=%d",
	    (long)self.window.screen.maximumFramesPerSecond, _layer.drawableSize.width, _layer.drawableSize.height,
	    (int)NSProcessInfo.processInfo.lowPowerModeEnabled, (int)key, policy ? atoi(policy) : -1);
	[self sample:0];
}
@end
