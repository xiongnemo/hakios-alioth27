// SPDX-License-Identifier: MIT
// One submission per measurement. No added waits between passes.
#include "fixed_reference.h"
#include "../../gmem_heavy.h"

@protocol FixedClearCount
- (NSUInteger)arcturusSmallClears;
@end

@protocol FixedTileCount
- (NSUInteger)arcturusSmallTiles;
- (NSUInteger)arcturusSmallBlocks;
@end

// One isolated command buffer. Only an actual Metal timeout delivered
// to the handler qualifies. Complete, internal error and silence all fail.
static BOOL fixedRecovery, fixedTimeout;

static BOOL fixedRecoverySubmit(id<MTLCommandBuffer> cb)
{
    if (![cb respondsToSelector:@selector(arcturusMergeForcedGMEM)] ||
        ![(id<MergeCount>)cb arcturusMergeForcedGMEM]) {
        report("FAIL recovery forced GMEM unavailable");
        return NO;
    }
    dispatch_semaphore_t completed = dispatch_semaphore_create(0);
    __block BOOL timeout = NO;
    [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
        NSError *error = done.error;
        const BOOL metal = [error.domain isEqualToString:MTLCommandBufferErrorDomain];
        timeout = done.status == MTLCommandBufferStatusError && metal && error.code == MTLCommandBufferErrorTimeout;
        report("recovery callback status=%lu metal=%d code=%ld timeout=%d", (unsigned long)done.status,
               metal, (long)error.code, timeout);
        dispatch_semaphore_signal(completed);
    }];
    report("recovery submit size=64x64 draw=1 n=1 tag=2");
    [cb commit];
    if (dispatch_semaphore_wait(completed, dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_SEC))) {
        report("FAIL recovery missing completion callback");
        return NO;
    }
    [cb waitUntilCompleted];
    if (!timeout || cb.status != MTLCommandBufferStatusError ||
        ![cb.error.domain isEqualToString:MTLCommandBufferErrorDomain] || cb.error.code != MTLCommandBufferErrorTimeout) {
        report("FAIL recovery expected Metal timeout");
        return NO;
    }
    report("recovery observed timeout only");
    fixedTimeout = YES;
    return YES;
}

// One configuration per process. Leave the original inherited runs alone.
static struct {
    BOOL enabled, check, gmem;
    unsigned batches, hits;
} fixedSmall;

static struct {
    BOOL check, enabled, sysmem, extended;
    unsigned batches, hits, blocks, cap;
} fixedTile;

// The per-process probe exposes the layout. Only arcturusSplitTrial:
// changes routing, and this benchmark never calls that selector.
static BOOL fixedArgs(char *args, size_t cap, const char *variant)
{
    const char *fb, *clear, *tile, *capArg;
    size_t f, c, t, m;
    if (!hm_device_option(args, "metal_fb", &fb, &f) ||
        !hm_device_option(args, "metal_small_clear", &clear, &c) ||
        !hm_device_option(args, "metal_small_tile", &tile, &t) ||
        !hm_device_option(args, "metal_small_tile_max", &capArg, &m)) return NO;
    if (capArg && (!tile || m != 1 || *capArg < '1' || *capArg > '3')) return NO;
    const BOOL sysmem = f == strlen("sysmem:ArcFetch") && !memcmp(fb, "sysmem:ArcFetch", f);
    fixedSmall.gmem = f == strlen("gmem:ArcFetch") && !memcmp(fb, "gmem:ArcFetch", f);
    fixedSmall.enabled = (c == 1 && *clear == '1') || (c == strlen("ArcFetch") && !memcmp(clear, "ArcFetch", c));
    fixedSmall.check = (sysmem || fixedSmall.gmem) && (fixedSmall.enabled || (c == 1 && *clear == '0'));
    if (tile) {
        fixedTile.enabled = (t == 1 && *tile == '1') || (t == strlen("ArcFetch") && !memcmp(tile, "ArcFetch", t));
        if (!fixedTile.enabled && !(t == 1 && *tile == '0')) return NO;
        fixedTile.check = YES;
        fixedTile.sysmem = sysmem;
        fixedTile.extended = capArg != NULL;
        fixedTile.cap = capArg ? (unsigned)(*capArg - '0') : 1;
        if (fixedTile.extended) report("fixed requested_small_tile_max=%u", fixedTile.cap);
        report("fixed requested_small_tile=%.*s", (int)t, tile);
    }
    if (!hm_split_probe_tiles(0x06050002u, "ArcFetch", args)) {
        if (strlcat(args, " metal_gmem_split=ArcFetch", cap) >= cap ||
            !hm_split_probe_tiles(0x06050002u, "ArcFetch", args)) return NO;
    }
    report("fixed config v=%s requested_fb=%.*s requested_small_clear=%.*s", variant,
           fb ? (int)f : 7, fb ? fb : "inherit", clear ? (int)c : 7, clear ? clear : "inherit");
    return YES;
}

static BOOL fixedCheckClears(id<MTLCommandBuffer> cb, unsigned pixels, struct fixedTrial trial, const char *label)
{
    if (!fixedSmall.check && !fixedSmall.enabled) return YES;
    if (![cb respondsToSelector:@selector(arcturusSmallClears)]) {
        report("FAIL fixed missing arcturusSmallClears");
        return NO;
    }
    if (!fixedSmall.check) return YES;
    if (![cb respondsToSelector:@selector(arcturusMergeForcedGMEM)] ||
        [(id<MergeCount>)cb arcturusMergeForcedGMEM] != fixedSmall.gmem) {
        report("FAIL fixed route %s wanted_gmem=%d tag=%u", label, fixedSmall.gmem, trial.tag);
        return NO;
    }
    const unsigned want = fixedExpectedClears(fixedSmall.enabled, fixedSmall.gmem, pixels, trial);
    const NSUInteger got = [(id<FixedClearCount>)cb arcturusSmallClears];
    if (got != want) {
        report("FAIL fixed clears %s draw=%u tag=%u got=%lu want=%u", label, trial.draw, trial.tag, (unsigned long)got, want);
        return NO;
    }
    ++fixedSmall.batches;
    fixedSmall.hits += (unsigned)got;
    return YES;
}

// The option requests a policy. Only the completed command buffer can
// tell us whether any of these passes actually used the small-tile path.
static BOOL fixedRoute(id<MTLCommandBuffer> cb, const char *label, unsigned want, unsigned blocks,
                       unsigned *hits, unsigned *actual)
{
    if (!blocks || ![cb respondsToSelector:@selector(arcturusSmallTiles)] ||
        (fixedTile.extended && ![cb respondsToSelector:@selector(arcturusSmallBlocks)])) {
        report("FAIL fixed missing plan or small-tile counters %s", label);
        return NO;
    }
    const NSUInteger got = [(id<FixedTileCount>)cb arcturusSmallTiles];
    const NSUInteger count = fixedTile.extended ? [(id<FixedTileCount>)cb arcturusSmallBlocks] : 0;
    if (got != want || (fixedTile.extended && count != want*blocks)) {
        report("FAIL fixed tiles %s passes=%lu want=%u blocks=%lu want_blocks=%u", label, (unsigned long)got, want,
               (unsigned long)count, want*blocks);
        return NO;
    }
    *hits = (unsigned)got;
    *actual = (unsigned)count;
    return YES;
}

// One untimed submission for all private outputs. The per-image offsets
// and row pitches are multiples of 256 bytes for every shape in this test.
static BOOL fixedCopy(id<MTLCommandQueue> q, id<MTLTexture> const *targets, id<MTLBuffer> staging,
                      unsigned n, unsigned w, unsigned h, unsigned pitch)
{
    const unsigned bytes = pitch*h;
    memset(staging.contents, 0xa5, n*bytes);
    id<MTLCommandBuffer> copy = [q commandBuffer];
    id<MTLBlitCommandEncoder> blit = [copy blitCommandEncoder];
    if (!blit) return NO;
    for (unsigned i = 0; i < n; ++i)
        [blit copyFromTexture:targets[i] sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
                   sourceSize:MTLSizeMake(w,h,1) toBuffer:staging destinationOffset:i*bytes
          destinationBytesPerRow:pitch destinationBytesPerImage:bytes];
    [blit endEncoding];
    [copy commit];
    [copy waitUntilCompleted];
    return copy.status == MTLCommandBufferStatusCompleted && !copy.error;
}

#include "fixed_seam.h"

static BOOL fixedSize(id<MTLDevice> device, id<MTLCommandQueue> q, id<MTLRenderPipelineState> pipe,
                      unsigned w, unsigned h, BOOL priv, MTLPixelFormat format)
{
    const BOOL fp16 = format == MTLPixelFormatRGBA16Float;
    const float scale = fp16 ? 256.f : 255.f;
    const unsigned limit = fixedTile.check ? fixedCounts[1] : FixedMax;
    id<MTLTexture> targets[FixedMax] = {nil};
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
        width:w height:h mipmapped:NO];
    t.storageMode = priv ? MTLStorageModePrivate : MTLStorageModeShared;
    t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    const char *storage = priv ? "private" : "shared";
    const MTLRegion region = MTLRegionMake2D(0, 0, w, h);
    const unsigned pitch = w*(fp16 ? 8 : 4), bytes = pitch*h;
    NSMutableData *image = [NSMutableData dataWithLength:bytes];
    id<MTLBuffer> staging = priv ? [device newBufferWithLength:limit*bytes options:MTLResourceStorageModeShared] : nil;
    if (!image || (priv && !staging.contents)) {
        report("FAIL fixed readback allocation size=%ux%u request=%s", w, h, storage);
        return NO;
    }
    unsigned compressed = 0;
    for (unsigned i = 0; i < limit; ++i) {
        targets[i] = [device newTextureWithDescriptor:t];
        // storageMode describes the mapped memory, even for a private
        // request. Check the original descriptor and the GPU layout separately.
        if (![targets[i] respondsToSelector:@selector(arcturusSplitCompressed)] ||
            ![targets[i] respondsToSelector:@selector(unfilteredResourceOptions)] ||
            ([(id<MgTextureOptions>)targets[i] unfilteredResourceOptions] & MTLResourceStorageModeMask) !=
            (t.resourceOptions & MTLResourceStorageModeMask)) {
            report("FAIL fixed texture size=%ux%u request=%s i=%u", w, h, storage, i);
            return NO;
        }
        compressed += [(id<SplitCheck>)targets[i] arcturusSplitCompressed] != NO;
    }
    char label[80];
    snprintf(label, sizeof(label), "size=%ux%u fmt=%s request=%s actual=%s", w, h, fp16 ? "rgba16f" : "bgra8", storage,
             !compressed ? "linear" : compressed == limit ? "compressed" : "mixed");
    report("fixed layout %s ubwc=%u/%u", label, compressed, limit);
    // The device keeps small private RTs linear. Reject a silent fallback
    // on eligible sizes, where a disabled layout probe also returns NO.
    if (compressed != (priv && w*h >= 65536 ? limit : 0)) {
        report("FAIL fixed layout %s", label);
        return NO;
    }
    const unsigned blocks = fixedBlocks(w, h, fp16);
    const unsigned eligible = fixedExpectedPasses(fixedTile.enabled, fixedTile.sysmem, fixedTile.cap, blocks, 1);
    if (fixedTile.extended)
        report("fixed plan %s max=%u blocks=%u expected_draw_hit=%u", label, fixedTile.cap, blocks, eligible);
    // Keep the existing square shared data rows byte-for-byte compatible.
    if (!fixedTile.check && !priv && w == h) snprintf(label, sizeof(label), "side=%u", w);
    double slopes[2][FixedRounds], times[2][2][FixedRounds];
    for (unsigned round = 0; round <= FixedRounds; ++round) {
        double us[2][FixedCounts], mhz[2][FixedCounts];
        unsigned hits[2][2], actual[2][2];
        for (unsigned step = 0; step < 2*FixedCounts; ++step) @autoreleasepool {
            struct fixedTrial trial = fixedTrialAt(round, step);
            unsigned n = fixedCounts[trial.index];
            if (n > limit) continue; // Retain the same ordering, tags and colours for N=1,8.
            if (fixedRecovery && !recoveryTrial(round, trial)) continue;
            id<MTLCommandBuffer> cb = [q commandBuffer];
            for (unsigned i = 0; i < n; ++i) {
                float c[4];
                fixedColourScale(i, trial.tag, 0, scale, c);
                MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
                MTLRenderPassColorAttachmentDescriptor *a = pass.colorAttachments[0];
                a.texture = targets[i];
                a.loadAction = MTLLoadActionClear;
                a.clearColor = MTLClearColorMake(c[0], c[1], c[2], c[3]);
                a.storeAction = MTLStoreActionStore;
                id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
                if (!enc) {
                    report("FAIL fixed encoder %s n=%u tag=%u target=%u", label, n, trial.tag, i);
                    return NO;
                }
                if (trial.draw) {
                    const float rect[4] = {-.5f, -.5f, 1.f, 1.f};
                    fixedColourScale(i, trial.tag, 1, scale, c);
                    [enc setRenderPipelineState:pipe];
                    [enc setVertexBytes:rect length:sizeof(rect) atIndex:1];
                    [enc setFragmentBytes:c length:sizeof(c) atIndex:0];
                    [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                }
                [enc endEncoding];
            }
            if (fixedRecovery) return fixedRecoverySubmit(cb);
            [cb commit];
            [cb waitUntilCompleted];
            if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
                report("FAIL fixed execution %s n=%u tag=%u code=%ld", label, n, trial.tag, (long)cb.error.code);
                return NO;
            }
            if (![cb respondsToSelector:@selector(arcturusMergedPasses)] || [(id<MergeCount>)cb arcturusMergedPasses]) {
                report("FAIL fixed pass count %s n=%u tag=%u", label, n, trial.tag);
                return NO;
            }
            if (!fixedCheckClears(cb, w*h, trial, label)) return NO;
            if (fixedTile.check) {
                const unsigned d = trial.draw, k = trial.index;
                if (!fixedRoute(cb, label, eligible && d ? n : 0, blocks, &hits[d][k], &actual[d][k])) {
                    report("FAIL fixed route n=%u draw=%u tag=%u", n, d, trial.tag);
                    return NO;
                }
                ++fixedTile.batches;
                fixedTile.hits += hits[d][k];
                fixedTile.blocks += actual[d][k];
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
            if (priv && !fixedCopy(q, targets, staging, n, w, h, pitch)) {
                report("FAIL fixed copy %s n=%u tag=%u", label, n, trial.tag);
                return NO;
            }
            for (unsigned i = 0; i < n; ++i) {
                if (priv) {
                    // Read the write-combined mapping sequentially, then
                    // check channels on a cacheable CPU copy.
                    memcpy(image.mutableBytes, (const unsigned char *)staging.contents + i*bytes, bytes);
                } else {
                    memset(image.mutableBytes, 0xa5, bytes);
                    [targets[i] getBytes:image.mutableBytes bytesPerRow:pitch fromRegion:region mipmapLevel:0];
                }
                unsigned bad = fp16 ? fixedBad16(image.bytes, w, h, i, trial) : fixedBadRect(image.bytes, w, h, i, trial);
                if (bad) {
                    report("FAIL fixed %s n=%u tag=%u target=%u bad=%u", label, n, trial.tag, i, bad);
                    return NO;
                }
            }
        }
        if (fixedRecovery) {
            report("FAIL recovery missing trial");
            return NO;
        }
        if (!round) continue;
        for (unsigned d = 0; d < 2; ++d) {
            const double *a = us[d], *b = mhz[d];
            if (fixedTile.check) {
                for (unsigned i = 0; i < 2; ++i) times[d][i][round-1] = a[i];
                slopes[d][round-1] = (a[1] - a[0]) / (fixedCounts[1] - fixedCounts[0]);
                char extra[40] = "";
                if (fixedTile.extended) snprintf(extra, sizeof(extra), " blocks=%u,%u", actual[d][0], actual[d][1]);
                report("fixed %s draw=%u round=%u us=%.2f,%.2f MHz=%.0f,%.0f small_tiles=%u,%u%s",
                       label, d, round, a[0], a[1], b[0], b[1], hits[d][0], hits[d][1], extra);
                continue;
            }
            struct fixedFit fit = fixedFitTime(a);
            slopes[d][round-1] = fit.slope;
            report("fixed %s draw=%u round=%u us=%.2f,%.2f,%.2f,%.2f slope=%.3f base=%.3f MHz=%.0f,%.0f,%.0f,%.0f",
                   label, d, round, a[0], a[1], a[2], a[3], fit.slope, fit.base, b[0], b[1], b[2], b[3]);
        }
    }
    for (unsigned d = 0; d < 2; ++d) {
        if (fixedTile.check)
            report("fixed total %s draw=%u median_us=%.3f,%.3f slope_us=%.3f bad=0", label, d,
                   fixedMedian(times[d][0]), fixedMedian(times[d][1]), fixedMedian(slopes[d]));
        else
            report("fixed total %s draw=%u median_us=%.3f bad=0", label, d, fixedMedian(slopes[d]));
    }
    if (fixedTile.extended && fp16 && blocks > 1 && !fixedSeam(q, targets, staging, image, w, h, label)) {
        report("FAIL fixed seam %s", label);
        return NO;
    }
    return YES;
}

static int runFixed(id<MTLDevice> device, id<MTLCommandQueue> q, const char *variant)
{
    const BOOL fp16 = !strcmp(variant, "fixed16");
    const MTLPixelFormat format = fp16 ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm;
    NSError *error = nil;
    const BOOL extend = fp16 && fixedTile.extended;
    NSString *source = extend ? [fillSource stringByAppendingString:fixedSeamSource] : fillSource;
    id<MTLLibrary> lib = [device newLibraryWithSource:source options:nil error:&error];
    id<MTLRenderPipelineState> pipe = lib ? fillPipeFormat(device, lib, "fl_half", false, format) : nil;
    if (extend && lib) {
        fixedGrid[0] = fillPipeFormat(device, lib, "fl_grid", false, format);
        fixedGrid[1] = fillPipeFormat(device, lib, "fl_next", false, format);
    }
    if (!q || !pipe || (extend && (!fixedGrid[0] || !fixedGrid[1]))) {
        report("FAIL fixed setup code=%ld %.120s", (long)error.code, error ? error.localizedDescription.UTF8String : "-");
        return 1;
    }
    if (fixedRecovery) {
        BOOL observed = fixedSize(device, q, pipe, 64, 64, NO, format);
        return observed && fixedTimeout ? RecoveryObserved : 1;
    }
    report("fixed n=%s rounds=%u", fixedTile.check ? "1,8" : "1,8,22,44", FixedRounds);
    for (unsigned priv = fp16 && !fixedTile.check ? 1 : 0; priv < 2; ++priv) {
        for (unsigned j = 0; j <= FixedSizes + (extend ? FixedExtra : 0); ++j) @autoreleasepool {
            const struct fixedShape size = j <= FixedSizes ? fixedShapeAt(j) : fixedExtra[j-FixedSizes-1];
            if ((fp16 || fixedTile.check) && size.w*size.h < 65536) continue;
            if (!fixedSize(device, q, pipe, size.w, size.h, priv, format)) {
                report("FAIL done fill v=%s size=%ux%u request=%s", variant, size.w, size.h, priv ? "private" : "shared");
                return 1;
            }
        }
    }
    if (fixedTile.extended) report("small-tiles checked=%u hits=%u blocks=%u", fixedTile.batches, fixedTile.hits, fixedTile.blocks);
    else if (fixedTile.check) report("small-tiles checked=%u hits=%u", fixedTile.batches, fixedTile.hits);
    if (fixedSmall.check) report("small-clears checked=%u hits=%u", fixedSmall.batches, fixedSmall.hits);
    report("PASS done fill v=%s", variant);
    return 0;
}
