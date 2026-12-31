// SPDX-License-Identifier: MIT
// ArcFetch --fill same. Command buffers complete before their inputs or
// targets can go out of scope. The only readbacks are in separate blits.
#include "same_reference.h"
#define SAME_FILL_ARGS "metal_same_skip=ArcFetch metal_fb=sysmem:ArcFetch metal_perfctr=ArcFetch"

@protocol SameCount
- (BOOL)arcturusSameEnabled:(BOOL)enabled;
- (unsigned)arcturusSameHits;
- (BOOL)arcturusSameStats:(uint64_t *)out;
@end

static NSString *const sameSource =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct ShapeVertex { float2 pos [[attribute(0)]]; };\n"
    "struct ShapeColour { float4 tint, reserved1, reserved2, opacity; };\n"
    "constant bool shape_alt [[function_constant(0)]];\n"
    "vertex float4 shape_v(ShapeVertex v [[stage_in]]) { return float4(v.pos,0.5f,1.f); }\n"
    "fragment float4 shape_f(constant ShapeColour &c [[buffer(1)]]) {\n"
    "  return float4(c.tint.rgb,shape_alt ? .875f : c.opacity.w);\n"
    "}\n";

static id<MTLRenderPipelineState> samePipe(id<MTLDevice> dev, id<MTLLibrary> lib, bool alt)
{
    NSError *err = nil;
    MTLFunctionConstantValues *constants = [MTLFunctionConstantValues new];
    [constants setConstantValue:&alt type:MTLDataTypeBool atIndex:0];
    MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
    p.vertexFunction = [lib newFunctionWithName:@"shape_v"];
    p.fragmentFunction = [lib newFunctionWithName:@"shape_f" constantValues:constants error:&err];
    p.vertexDescriptor = [MTLVertexDescriptor vertexDescriptor];
    p.vertexDescriptor.attributes[0].format = MTLVertexFormatFloat2;
    p.vertexDescriptor.attributes[0].bufferIndex = 0;
    p.vertexDescriptor.layouts[0].stride = 2*sizeof(float);
    p.vertexDescriptor.layouts[0].stepFunction = MTLVertexStepFunctionPerVertex;
    p.vertexDescriptor.layouts[0].stepRate = 1;
    p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
    id<MTLRenderPipelineState> state = p.vertexFunction && p.fragmentFunction ?
        [dev newRenderPipelineStateWithDescriptor:p error:&err] : nil;
    if (!state) report("FAIL samefill pipeline alt=%u code=%ld", (unsigned)alt, (long)err.code);
    return state;
}

static id<MTLTexture> sameTexture(id<MTLDevice> dev, BOOL priv)
{
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
        width:SameW height:SameH mipmapped:NO];
    d.storageMode = priv ? MTLStorageModePrivate : MTLStorageModeShared;
    d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    id<MTLTexture> t = [dev newTextureWithDescriptor:d];
    if (![t respondsToSelector:@selector(arcturusSplitCompressed)] ||
        [(id<SplitCheck>)t arcturusSplitCompressed] != priv ||
        ![t respondsToSelector:@selector(unfilteredResourceOptions)] ||
        ([(id<MgTextureOptions>)t unfilteredResourceOptions] & MTLResourceStorageModeMask) !=
        (d.resourceOptions & MTLResourceStorageModeMask)) return nil;
    return t;
}

static BOOL samePass(id<MTLCommandBuffer> cb, id<MTLTexture> t, id<MTLRenderPipelineState> p,
                     unsigned test, unsigned index)
{
    struct sameInputs data = sameData(test, index);
    MTLRenderPassDescriptor *desc = [MTLRenderPassDescriptor renderPassDescriptor];
    MTLRenderPassColorAttachmentDescriptor *c = desc.colorAttachments[0];
    c.texture = t;
    c.loadAction = MTLLoadActionClear;
    c.storeAction = MTLStoreActionStore;
    c.clearColor = p ? MTLClearColorMake(data.clear[0],data.clear[1],data.clear[2],data.clear[3])
                     : MTLClearColorMake(0,0,0,0);
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:desc];
    if (!enc) return NO;
    if (p) {
        [enc setRenderPipelineState:p];
        [enc setVertexBytes:data.vertices length:sizeof(data.vertices) atIndex:0];
        [enc setFragmentBytes:data.rgba length:sizeof(data.rgba) atIndex:1];
        [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    }
    [enc endEncoding];
    return YES;
}

enum { SameChunk = 4 };
static BOOL sameRead(id<MTLCommandQueue> q, id<MTLTexture> const *targets, unsigned n,
                     id<MTLBuffer> staging, unsigned test, BOOL zero, unsigned *bad)
{
    *bad = 0;
    for (unsigned i = 0; i < n; i += SameChunk) {
        unsigned count = n-i < SameChunk ? n-i : SameChunk;
        if (!fixedCopy(q, targets+i, staging, count, SameW, SameH, SamePitch)) return NO;
        for (unsigned j = 0; j < count; ++j) {
            const uint8_t *bytes = (const uint8_t *)staging.contents + j*SameBytes;
            if (zero) {
                const uint64_t clear = 0;
                for (unsigned k = 0; k < SameBytes; k += 8) *bad += memcmp(bytes+k, &clear, 8) != 0;
            } else *bad += sameBad(bytes, test, i+j);
        }
    }
    return YES;
}

static BOOL sameReady(id<MTLCommandBuffer> cb, BOOL enabled)
{
    return [cb respondsToSelector:@selector(arcturusSameHits)] &&
           [cb respondsToSelector:@selector(arcturusSameStats:)] &&
           [cb respondsToSelector:@selector(arcturusSameEnabled:)] &&
           [cb respondsToSelector:@selector(arcturusMergeForcedGMEM)] &&
           ![(id<MergeCount>)cb arcturusMergeForcedGMEM] &&
           [(id<SameCount>)cb arcturusSameEnabled:enabled];
}

// Restart the entire logical case or pair on a pure budget rejection.
// Replaying a single draw would test the image left by the rejected trial.
struct sameTrial {
    const char *name;
    unsigned pair, retry;
    BOOL again;
    uint64_t on[SameStatCount];
};

static void sameCost(const struct sameTrial *t, const char *step, const uint64_t *s, double gpu, BOOL failed)
{
    report("%ssamefill cost r=%u step=%s source=%s cpu_us=%.3f wall_us=%.3f record_us=%.3f pack_us=%.3f lookup_us=%.3f gpu_us=%.2f",
           failed ? "FAIL " : "", t->pair, step, s[SameClock] ? "cpu" : "wall",
           s[SameCPUTime]/1e3, s[SameWallTime]/1e3, s[SameRecord]/1e3, s[SamePack]/1e3, s[SameLookup]/1e3, gpu);
}

static void sameDiagnostic(const struct sameTrial *t, const char *step, const uint64_t *s, unsigned n,
                           unsigned expected, unsigned hits, unsigned bad, double gpu)
{
    report("%s case=%s r=%u step=%s budget_retry=%u targets=%u expected=%u hits=%u bad=%u "
           "invalid=%u/%u/%u/%u/%u/%u budget=%u busy=%u seen=%u",
           t->again ? "samefill retry" : "FAIL samefill", t->name, t->pair, step, t->retry + t->again,
           n, expected, hits, bad, (unsigned)s[0], (unsigned)s[1], (unsigned)s[2], (unsigned)s[3],
           (unsigned)s[4], (unsigned)s[5], (unsigned)s[SameBudget], (unsigned)s[SameBusy], (unsigned)s[SameSeen]);
    sameCost(t, step, s, gpu, !t->again);
}

// One clear-only 16-square pass is common to both arms, even a single hit.
// This keeps GPU counters available when no shape draw reaches the GPU.
static BOOL sameBatch(struct sameTrial *t, const char *step, id<MTLCommandQueue> q, id<MTLRenderPipelineState> p,
                      id<MTLTexture> const *targets, unsigned n, id<MTLTexture> clockTarget,
                      id<MTLBuffer> staging, unsigned test, BOOL enabled, unsigned expected,
                      unsigned *actual, struct glassTime *time)
{
    @autoreleasepool {
        id<MTLCommandBuffer> cb = [q commandBuffer];
        if (!p || !sameReady(cb, enabled)) return NO;
        for (unsigned i = 0; i < n; ++i)
            if (!samePass(cb, targets[i], p, test, i)) return NO;
        if (!samePass(cb, clockTarget, nil, 0, 0)) return NO;
        BOOL done = keyDone(cb);
        unsigned hits = [(id<SameCount>)cb arcturusSameHits];
        uint64_t s[SameStatCount] = {0};
        BOOL stats = !enabled || [(id<SameCount>)cb arcturusSameStats:s];
        struct glassTime stamp = {0};
        BOOL timed = done && [cb respondsToSelector:@selector(arcturusPerf)] &&
                     glassReadTime([(id<FillPerf>)cb arcturusPerf].UTF8String, &stamp);
        unsigned bad = 0;
        BOOL pixels = done && sameRead(q, targets, n, staging, test, NO, &bad);
        enum sameDecision decision = SameReject;
        if (stats && pixels && (!time || timed))
            decision = enabled ? sameDecide(s,n,hits,expected,bad,t->retry)
                               : (sameAccept(hits,expected,bad) ? SameAccept : SameReject);
        if (decision != SameAccept) {
            t->again = decision == SameRetry;
            sameDiagnostic(t,step,s,n,expected,hits,bad,timed ? stamp.us : 0);
            if (!done || !stats || !pixels || (time && !timed))
                report("FAIL samefill submit=%d stats=%d read=%d clock=%d", done, stats, pixels, timed);
            return NO;
        }
        if (time) {
            *time = stamp;
            if (enabled) memcpy(t->on, s, sizeof t->on);
        }
        if (actual) *actual = hits;
        return YES;
    }
}

// A real write to the destination is checked before it can be hidden by a
// redraw. CPU writes use a shared allocation, never a private UBWC target.
static BOOL sameOverwrite(const struct sameTrial *trial, id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLTexture> t,
                          id<MTLBuffer> staging, unsigned test)
{
    id<MTLTexture> source = nil;
    if (test == SameCPU || test == SameBlit) {
        source = test == SameCPU ? t : sameTexture(dev, NO);
        if (!source) return NO;
        memset(staging.contents, 0, SameBytes);
        [source replaceRegion:MTLRegionMake2D(0,0,SameW,SameH) mipmapLevel:0
                    withBytes:staging.contents bytesPerRow:SamePitch];
    }
    id<MTLCommandBuffer> cb = nil;
    if (test != SameCPU) {
        cb = [q commandBuffer];
        if (!sameReady(cb, YES)) return NO;
        if (test == SamePass) {
            if (!samePass(cb, t, nil, 0, 0)) return NO;
        } else {
            id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
            if (!e) return NO;
            [e copyFromTexture:source sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
                    sourceSize:MTLSizeMake(SameW,SameH,1) toTexture:t destinationSlice:0 destinationLevel:0
                    destinationOrigin:MTLOriginMake(0,0,0)];
            [e endEncoding];
        }
    }
    BOOL done = !cb || keyDone(cb);
    unsigned hits = [(id<SameCount>)cb arcturusSameHits], bad = 0;
    id<MTLTexture> targets[] = {t};
    BOOL pixels = done && sameRead(q, targets, 1, staging, test, YES, &bad);
    if (pixels && !hits && !bad) return YES;
    if (cb) {
        uint64_t s[SameStatCount] = {0};
        BOOL stats = [(id<SameCount>)cb arcturusSameStats:s];
        sameDiagnostic(trial,"overwrite",s,1,0,hits,bad,0);
        if (!done || !stats || !pixels)
            report("FAIL samefill submit=%d stats=%d read=%d", done, stats, pixels);
    } else report("FAIL samefill cpu overwrite read=%d bad=%u", pixels, bad);
    return NO;
}

static BOOL sameCase(struct sameTrial *t, id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLRenderPipelineState> const *pipes,
                     id<MTLTexture> clockTarget, id<MTLBuffer> staging, unsigned test)
{
    BOOL priv = test != SameCPU;
    __attribute__((objc_precise_lifetime)) id<MTLTexture> original = sameTexture(dev, priv);
    id<MTLTexture> targets[] = {original};
    if (!original || !sameBatch(t,"cold",q,pipes[0],targets,1,clockTarget,staging,SameRepeat,YES,0,NULL,NULL))
        return NO;
    // Establish eligibility before mutating one input. Shared textures
    // must miss even on identical draws before the CPU overwrite.
    if (test != SameRepeat &&
        !sameBatch(t,"proof",q,pipes[0],targets,1,clockTarget,staging,SameRepeat,YES,priv ? 1 : 0,NULL,NULL))
        return NO;
    if (test == SamePass || test == SameBlit || test == SameCPU) {
        if (!sameOverwrite(t, dev, q, original, staging, test)) return NO;
    } else if (test == SameTarget) {
        targets[0] = sameTexture(dev, YES);
        if (!targets[0] || targets[0] == original) return NO;
    } else if (test == SameVolatile || test == SameEmpty) {
        [original setPurgeableState:test == SameVolatile ? MTLPurgeableStateVolatile : MTLPurgeableStateEmpty];
        [original setPurgeableState:MTLPurgeableStateNonVolatile];
    } else if (test == SameQueue) {
        id<MTLCommandQueue> other = [dev newCommandQueue];
        if (!other || other == q) return NO;
        q = other;
    }
    unsigned n = test == SameRepeat ? SameRepeats : 1, total = 0;
    for (unsigned j = 0; j < n; ++j) {
        unsigned hits;
        if (!sameBatch(t, "trial", q, pipes[test == SameSpecial], targets, 1, clockTarget, staging, test,
                       YES, sameWant(test), &hits, NULL)) return NO;
        total += hits;
    }
    report("samefill case=%s trials=%u expected=%u hits=%u bad=0 budget_retry=%u",
           sameLabels[test], n, n*sameWant(test), total, t->retry);
    return YES;
}

static BOOL samePair(struct sameTrial *t, id<MTLCommandQueue> q, id<MTLRenderPipelineState> pipe,
                     id<MTLTexture> const *targets, id<MTLTexture> clockTarget, id<MTLBuffer> staging,
                     double *off, double *on, double *delta)
{
    unsigned r = t->pair;
    // An interrupted batch may have populated only part of the cache.
    // Reset every epoch with an off draw before testing another cold miss.
    if (t->retry && !sameBatch(t,"reset",q,pipe,targets,SameTargets,clockTarget,staging,SameRepeat,
                               NO,0,NULL,NULL)) return NO;
    if (!r || t->retry) {
        if (!sameBatch(t,"cold",q,pipe,targets,SameTargets,clockTarget,staging,SameRepeat,YES,0,NULL,NULL) ||
            !sameBatch(t,"warm",q,pipe,targets,SameTargets,clockTarget,staging,SameRepeat,YES,SameTargets,NULL,NULL))
            return NO;
        if (!r) {
            report("samefill warm targets=%u hits=%u bad=0 budget_retry=%u", SameTargets, SameTargets, t->retry);
            return YES;
        }
    }
    struct glassTime sample[2];
    unsigned first = (r & 1) ? 0 : 1, hits = 0;
    for (unsigned j = 0; j < 2; ++j) {
        unsigned k = first ^ j;
        if (!sameBatch(t, k ? "on" : "off", q, pipe, targets, SameTargets, clockTarget, staging, SameRepeat,
                       k != 0, k ? SameTargets : 0, k ? &hits : NULL, &sample[k])) return NO;
        // A disabled draw invalidates earlier versions. Re-prime outside
        // the measured intervals before the next enabled arm.
        if (!k && !sameBatch(t,"prime",q,pipe,targets,SameTargets,clockTarget,staging,SameRepeat,
                             YES,0,NULL,NULL)) return NO;
    }
    off[r-1] = sample[0].us;
    on[r-1] = sample[1].us;
    delta[r-1] = off[r-1] - on[r-1];
    sameCost(t,"on",t->on,sample[1].us,NO);
    report("samefill pair r=%u first=%s off_us=%.2f on_us=%.2f d_us=%.2f off_cyc=%llu on_cyc=%llu hits=%u bad=0 budget_retry=%u",
           r, first ? "on" : "off", off[r-1], on[r-1], delta[r-1],
           (unsigned long long)sample[0].cycles, (unsigned long long)sample[1].cycles, hits, t->retry);
    return YES;
}

static BOOL sameTiming(id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLRenderPipelineState> pipe,
                       id<MTLTexture> clockTarget, id<MTLBuffer> staging, unsigned *retries)
{
    id<MTLTexture> targets[SameTargets];
    for (unsigned i = 0; i < SameTargets; ++i) if (!(targets[i] = sameTexture(dev, YES))) return NO;
    double off[SamePairs], on[SamePairs], delta[SamePairs];
    for (unsigned r = 0; r <= SamePairs; ++r) {
        for (unsigned attempt = 0;; ++attempt) @autoreleasepool {
            struct sameTrial t = {.name = "timing", .pair = r, .retry = attempt};
            if (samePair(&t,q,pipe,targets,clockTarget,staging,off,on,delta)) break;
            if (!t.again) return NO;
            ++*retries;
        }
    }
    report("samefill total pairs=%u px=%u off_us=%.2f on_us=%.2f d_us=%.2f budget_retry=%u", SamePairs,
           SameTargets*SameW*SameH, keyMedian6(off), keyMedian6(on), keyMedian6(delta), *retries);
    return YES;
}

static int runSameFill(id<MTLDevice> dev, id<MTLCommandQueue> q)
{
    const char *args = getenv("ARC_ARGS");
    if (!args || strcmp(args, SAME_FILL_ARGS)) { report("FAIL samefill arguments"); return 1; }
    report("samefill begin size=%ux%u targets=%u pairs=%u repeats=%u stats=1", SameW, SameH, SameTargets, SamePairs, SameRepeats);
    MTLCompileOptions *opts = [MTLCompileOptions new];
    opts.languageVersion = MTLLanguageVersion2_4;
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithSource:sameSource options:opts error:&err];
    if (!lib || !q) { report("FAIL samefill setup code=%ld", (long)err.code); return 1; }
    id<MTLRenderPipelineState> pipes[] = { samePipe(dev, lib, false), samePipe(dev, lib, true) };
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
        width:16 height:16 mipmapped:NO];
    d.storageMode = MTLStorageModePrivate;
    d.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> clockTarget = [dev newTextureWithDescriptor:d];
    id<MTLBuffer> staging = [dev newBufferWithLength:SameChunk*SameBytes options:MTLResourceStorageModeShared];
    if (!pipes[0] || !pipes[1] || !staging.contents || !clockTarget) {
        report("FAIL samefill resources");
        return 1;
    }
    unsigned retries = 0;
    for (unsigned i = 0; i < SameTests; ++i) {
        for (unsigned attempt = 0;; ++attempt) @autoreleasepool {
            struct sameTrial t = {.name = sameLabels[i], .retry = attempt};
            if (sameCase(&t,dev,q,pipes,clockTarget,staging,i)) break;
            if (!t.again) {
                report("FAIL samefill case=%s budget_retry=%u", t.name, t.retry);
                return 1;
            }
            ++retries;
        }
    }
    if (!sameTiming(dev, q, pipes[0], clockTarget, staging, &retries)) {
        report("FAIL samefill timing budget_retry=%u", retries);
        return 1;
    }
    report("PASS samefill cases=%u pairs=%u", SameTests, SamePairs);
    return 0;
}
