// SPDX-License-Identifier: MIT
// One submission per measurement. No added waits between passes.
#include "fixed_reference.h"

static BOOL fixedSize(id<MTLDevice> device, id<MTLCommandQueue> q, id<MTLRenderPipelineState> pipe,
                      unsigned side)
{
    id<MTLTexture> targets[FixedMax] = {nil};
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
        width:side height:side mipmapped:NO];
    t.storageMode = MTLStorageModeShared;
    t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    const MTLRegion region = MTLRegionMake2D(0, 0, side, side);
    NSMutableData *image = [NSMutableData dataWithLength:side*side*4];
    if (!image) return NO;
    for (unsigned i = 0; i < FixedMax; ++i) {
        targets[i] = [device newTextureWithDescriptor:t];
        if (!targets[i]) {
            report("FAIL fixed texture side=%u i=%u", side, i);
            return NO;
        }
    }
    double slopes[2][FixedRounds];
    for (unsigned round = 0; round <= FixedRounds; ++round) {
        double us[2][FixedCounts], mhz[2][FixedCounts];
        for (unsigned step = 0; step < 2*FixedCounts; ++step) @autoreleasepool {
            struct fixedTrial trial = fixedTrialAt(round, step);
            unsigned n = fixedCounts[trial.index];
            id<MTLCommandBuffer> cb = [q commandBuffer];
            for (unsigned i = 0; i < n; ++i) {
                float c[4];
                fixedColour(i, trial.tag, 0, c);
                MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
                MTLRenderPassColorAttachmentDescriptor *a = pass.colorAttachments[0];
                a.texture = targets[i];
                a.loadAction = MTLLoadActionClear;
                a.clearColor = MTLClearColorMake(c[0], c[1], c[2], c[3]);
                a.storeAction = MTLStoreActionStore;
                id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
                if (!enc) {
                    report("FAIL fixed encoder side=%u n=%u tag=%u target=%u", side, n, trial.tag, i);
                    return NO;
                }
                if (trial.draw) {
                    const float rect[4] = {-.5f, -.5f, 1.f, 1.f};
                    fixedColour(i, trial.tag, 1, c);
                    [enc setRenderPipelineState:pipe];
                    [enc setVertexBytes:rect length:sizeof(rect) atIndex:1];
                    [enc setFragmentBytes:c length:sizeof(c) atIndex:0];
                    [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                }
                [enc endEncoding];
            }
            [cb commit];
            [cb waitUntilCompleted];
            if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
                report("FAIL fixed execution side=%u n=%u tag=%u code=%ld", side, n, trial.tag, (long)cb.error.code);
                return NO;
            }
            NSString *perf = [(id)cb respondsToSelector:@selector(arcturusPerf)] ? [(id<FillPerf>)cb arcturusPerf] : nil;
            struct glassTime sample;
            if (!glassReadTime(perf.UTF8String, &sample)) {
                report("FAIL fixed counters n=%u tag=%u %.90s", n, trial.tag,
                       perf ? perf.UTF8String : "need metal_perfctr=ArcFetch");
                return NO;
            }
            us[trial.draw][trial.index] = sample.us;
            mhz[trial.draw][trial.index] = sample.cycles/sample.us;
            for (unsigned i = 0; i < n; ++i) {
                memset(image.mutableBytes, 0xa5, image.length);
                [targets[i] getBytes:image.mutableBytes bytesPerRow:side*4 fromRegion:region mipmapLevel:0];
                unsigned bad = fixedBad(image.bytes, side, i, trial);
                if (bad) {
                    report("FAIL fixed side=%u n=%u tag=%u target=%u bad=%u", side, n, trial.tag, i, bad);
                    return NO;
                }
            }
        }
        if (!round) continue;
        for (unsigned d = 0; d < 2; ++d) {
            const double *a = us[d], *b = mhz[d];
            struct fixedFit fit = fixedFitTime(a);
            slopes[d][round-1] = fit.slope;
            report("fixed side=%u draw=%u round=%u us=%.2f,%.2f,%.2f,%.2f slope=%.3f base=%.3f MHz=%.0f,%.0f,%.0f,%.0f",
                   side, d, round, a[0], a[1], a[2], a[3], fit.slope, fit.base, b[0], b[1], b[2], b[3]);
        }
    }
    for (unsigned d = 0; d < 2; ++d)
        report("fixed total side=%u draw=%u median_us=%.3f bad=0", side, d, fixedMedian(slopes[d]));
    return YES;
}

static int runFixed(id<MTLDevice> device, id<MTLCommandQueue> q)
{
    NSError *error = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:fillSource options:nil error:&error];
    id<MTLRenderPipelineState> pipe = lib ? fillPipe(device, lib, "fl_half", false) : nil;
    if (!q || !pipe) {
        report("FAIL fixed setup code=%ld %.120s", (long)error.code, error ? error.localizedDescription.UTF8String : "-");
        return 1;
    }
    report("fixed n=1,8,22,44 rounds=%u", FixedRounds);
    for (unsigned j = 0; j < FixedSizes; ++j) @autoreleasepool {
        if (!fixedSize(device, q, pipe, fixedSides[j])) {
            report("FAIL done fill v=fixed side=%u", fixedSides[j]);
            return 1;
        }
    }
    report("PASS done fill v=fixed");
    return 0;
}
