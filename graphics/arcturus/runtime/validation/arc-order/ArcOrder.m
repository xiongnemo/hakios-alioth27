// SPDX-License-Identifier: MIT
// Four small, isolated trials of the ordering visible to a Metal client.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

enum trial { Head, Event, Reserved, Reenter, Trials };
enum { Bytes = 256 };
static const char *const names[] = {"head", "event", "reserved", "reenter"};

static void report(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void report(const char *format, ...)
{
    char message[192], line[240];
    va_list ap;
    va_start(ap, format);
    vsnprintf(message, sizeof(message), format, ap);
    va_end(ap);
    int n = snprintf(line, sizeof(line), "ArcOrder[%d] %s\n", getpid(), message);
    if (n > 0 && (size_t)n < sizeof(line)) write(STDERR_FILENO, line, (size_t)n);
}

static void require(BOOL ok, const char *name, const char *step)
{
    if (!ok) {
        report("FAIL %s %s", name, step);
        _exit(2);
    }
}

static dispatch_time_t afterMs(unsigned ms)
{
    return dispatch_time(DISPATCH_TIME_NOW, (int64_t)ms * NSEC_PER_MSEC);
}

static void run(id<MTLDevice> device, enum trial which)
{
    const char *name = names[which];
    const unsigned n = which == Head ? 1 : which == Reserved ? 3 : 2;
    const uint8_t value = 0x51 + which;
    report("BEGIN %s", name);
    id<MTLCommandQueue> q = [device newCommandQueue];
    id<MTLSharedEvent> event = which == Event ? [device newSharedEvent] : nil;
    require(q && (which != Event || (event && event.signaledValue == 0)), name, "objects");
    id<MTLCommandBuffer> cb[3] = {nil};
    id<MTLBuffer> buf[3] = {nil};
    NSMutableString *scheduled = [NSMutableString string], *completed = [NSMutableString string];
    dispatch_group_t callbacks = dispatch_group_create();
    dispatch_semaphore_t entered = dispatch_semaphore_create(0);
    dispatch_semaphore_t returned = dispatch_semaphore_create(0);
    dispatch_queue_t worker = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
    for (unsigned i = 0; i < n; ++i) {
        buf[i] = [device newBufferWithLength:Bytes options:MTLResourceStorageModeShared];
        cb[i] = [q commandBuffer];
        require(buf[i].contents && cb[i], name, "allocation");
        memset(buf[i].contents, 0, Bytes);
        if (i == 0) {
            [cb[i] enqueue];
            require(cb[i].status == MTLCommandBufferStatusEnqueued, name, "enqueue status");
            if (event) [cb[i] encodeWaitForEvent:event value:1];
        }
        id<MTLBlitCommandEncoder> enc = [cb[i] blitCommandEncoder];
        require(enc != nil, name, "encoder");
        if (!i) [enc fillBuffer:buf[i] range:NSMakeRange(0, Bytes) value:value];
        else [enc copyFromBuffer:buf[i-1] sourceOffset:0 toBuffer:buf[i] destinationOffset:0 size:Bytes];
        [enc endEncoding];
    }
    for (unsigned i = 0; i < n; ++i) {
        const char tag = 'A' + i;
        id<MTLCommandBuffer> nested = which == Reenter && !i ? cb[1] : nil;
        dispatch_group_enter(callbacks);
        dispatch_group_enter(callbacks);
        [cb[i] addScheduledHandler:^(__unused id<MTLCommandBuffer> b) {
            @synchronized (scheduled) { [scheduled appendFormat:@"%c", tag]; }
            if (nested) {
                // The queue's scheduled delivery thread must not wait for
                // another handler on that same serial delivery thread.
                [nested enqueue];
                [nested commit];
                [nested waitUntilScheduled];
                require(nested.status >= MTLCommandBufferStatusScheduled, name, "nested early return");
                dispatch_semaphore_signal(returned);
            }
            dispatch_group_leave(callbacks);
        }];
        [cb[i] addCompletedHandler:^(__unused id<MTLCommandBuffer> b) {
            @synchronized (scheduled) { [completed appendFormat:@"%c", tag]; }
            dispatch_group_leave(callbacks);
        }];
    }

    if (event) {
        // Even a broken commit that waits on the caller must have an
        // independent way to release the event. The test rejects that path.
        dispatch_after(afterMs(2000), worker, ^{
            if (!event.signaledValue) event.signaledValue = 1;
        });
        [cb[0] commit];
        // A now lives on the serial worker and may no longer be in the
        // ticket list. B at the list head must still wait for A.
        [cb[1] enqueue];
    }
    if (which == Event || which == Reserved) {
        [cb[1] commit]; // implicit reservation behind A in the Reserved trial
        if (which == Reserved) {
            [cb[2] enqueue];
            [cb[2] commit];
        }
        id<MTLCommandBuffer> follower = cb[n-1];
        dispatch_async(worker, ^{
            dispatch_semaphore_signal(entered);
            [follower waitUntilScheduled];
            dispatch_semaphore_signal(returned);
        });
        BOOL held = dispatch_semaphore_wait(entered, afterMs(1000)) == 0 &&
                    dispatch_semaphore_wait(returned, afterMs(80)) != 0;
        @synchronized (scheduled) { held = held && !scheduled.length && !completed.length; }
        for (unsigned i = event ? 0 : 1; i < n; ++i) held = held && cb[i].status == MTLCommandBufferStatusCommitted;
        if (event) {
            held = held && event.signaledValue == 0;
            event.signaledValue = 1;
        } else {
            held = held && cb[0].status == MTLCommandBufferStatusEnqueued;
            [cb[0] commit];
        }
        require(held, name, "early scheduling or blocked commit");
    } else {
        [cb[0] commit];
    }
    if (which != Head) require(!dispatch_semaphore_wait(returned, afterMs(3000)), name, "wait stalled");
    for (unsigned i = 0; i < n; ++i) {
        [cb[i] waitUntilScheduled];
        [cb[i] waitUntilCompleted];
        require(cb[i].status == MTLCommandBufferStatusCompleted && !cb[i].error, name, "completion status");
        const uint8_t *p = buf[i].contents;
        for (unsigned j = 0; j < Bytes; ++j) require(p[j] == value, name, "GPU data");
    }
    require(!dispatch_group_wait(callbacks, afterMs(3000)), name, "handler timeout");
    @synchronized (scheduled) {
        NSString *expected = [@"ABC" substringToIndex:n];
        if (![scheduled isEqual:expected] || ![completed isEqual:expected]) {
            report("FAIL %s handlers scheduled=%s completed=%s", name, scheduled.UTF8String, completed.UTF8String);
            _exit(2);
        }
        report("PASS %s scheduled=%s completed=%s bytes=%u", name, scheduled.UTF8String, completed.UTF8String, n * Bytes);
    }
}

int main(void)
{
    @autoreleasepool {
        dispatch_after(afterMs(15000), dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
            report("FAIL timeout 15s");
            _exit(2);
        });
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        require([device.name hasPrefix:@"Adreno 650 ("] && [device.name containsString:@"Arcturus"], "device", "expected A650");
        report("BEGIN Adreno 650 Arcturus");
        for (enum trial t = Head; t < Trials; ++t) @autoreleasepool { run(device, t); }
        report("PASS done cases=4/4");
        // Do not let outstanding timer blocks keep the command alive.
        _exit(0);
    }
}
