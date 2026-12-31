// SPDX-License-Identifier: MIT
// ArcFetch --fill same. Command buffers complete before their inputs or
// targets can go out of scope. The only readbacks are in separate blits.
#include "same_reference.h"
#define SAME_FILL_ARGS "metal_same_skip=ArcFetch metal_fb=sysmem:ArcFetch metal_perfctr=ArcFetch"

@protocol SameCount
- (BOOL)arcturusSameEnabled:(BOOL)enabled;
- (unsigned)arcturusSameHits;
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
           [cb respondsToSelector:@selector(arcturusSameEnabled:)] &&
           [cb respondsToSelector:@selector(arcturusMergeForcedGMEM)] &&
           ![(id<MergeCount>)cb arcturusMergeForcedGMEM] &&
           [(id<SameCount>)cb arcturusSameEnabled:enabled];
}

// One clear-only 16-square pass is common to both arms, even a single hit.
// This keeps GPU counters available when no shape draw reaches the GPU.
static BOOL sameBatch(id<MTLCommandQueue> q, id<MTLRenderPipelineState> p, id<MTLTexture> const *targets,
                      unsigned n, id<MTLTexture> clockTarget, id<MTLBuffer> staging, unsigned test,
                      BOOL enabled, unsigned expected, unsigned *actual, struct glassTime *time)
{
    @autoreleasepool {
        id<MTLCommandBuffer> cb = [q commandBuffer];
        if (!p || !sameReady(cb, enabled)) return NO;
        for (unsigned i = 0; i < n; ++i)
            if (!samePass(cb, targets[i], p, test, i)) return NO;
        if (!samePass(cb, clockTarget, nil, 0, 0) || !keyDone(cb)) return NO;
        unsigned hits = [(id<SameCount>)cb arcturusSameHits];
        if (actual) *actual = hits;
        if (time && (![cb respondsToSelector:@selector(arcturusPerf)] ||
            !glassReadTime([(id<FillPerf>)cb arcturusPerf].UTF8String, time))) {
            report("FAIL samefill clock enabled=%d", enabled);
            return NO;
        }
        unsigned bad;
        if (!sameRead(q, targets, n, staging, test, NO, &bad)) return NO;
        if (!sameAccept(hits, expected, bad)) {
            report("FAIL samefill case=%s targets=%u enabled=%d expected=%u hits=%u bad=%u",
                   sameLabels[test], n, enabled, expected, hits, bad);
            return NO;
        }
        return YES;
    }
}

// A real write to the destination is checked before it can be hidden by a
// redraw. CPU writes use a shared allocation, never a private UBWC target.
static BOOL sameOverwrite(id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLTexture> t,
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
    if (test != SameCPU) {
        id<MTLCommandBuffer> cb = [q commandBuffer];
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
        if (!keyDone(cb) || [(id<SameCount>)cb arcturusSameHits]) return NO;
    }
    unsigned bad;
    id<MTLTexture> targets[] = {t};
    return sameRead(q, targets, 1, staging, test, YES, &bad) && !bad;
}

static BOOL sameCase(id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLRenderPipelineState> const *pipes,
                     id<MTLTexture> clockTarget, id<MTLBuffer> staging, unsigned test)
{
    BOOL priv = test != SameCPU;
    __attribute__((objc_precise_lifetime)) id<MTLTexture> original = sameTexture(dev, priv);
    id<MTLTexture> targets[] = {original};
    if (!original || !sameBatch(q, pipes[0], targets, 1, clockTarget, staging, SameRepeat, YES, 0, NULL, NULL))
        return NO;
    // Establish eligibility before mutating one input. Shared textures
    // must miss even on identical draws before the CPU overwrite.
    if (test != SameRepeat &&
        !sameBatch(q, pipes[0], targets, 1, clockTarget, staging, SameRepeat, YES, priv ? 1 : 0, NULL, NULL))
        return NO;
    if (test == SamePass || test == SameBlit || test == SameCPU) {
        if (!sameOverwrite(dev, q, original, staging, test)) return NO;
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
        if (!sameBatch(q, pipes[test == SameSpecial], targets, 1, clockTarget, staging, test,
                       YES, sameWant(test), &hits, NULL)) return NO;
        total += hits;
    }
    report("samefill case=%s trials=%u expected=%u hits=%u bad=0", sameLabels[test], n, n*sameWant(test), total);
    return YES;
}

static BOOL sameTiming(id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLRenderPipelineState> pipe,
                       id<MTLTexture> clockTarget, id<MTLBuffer> staging)
{
    id<MTLTexture> targets[SameTargets];
    for (unsigned i = 0; i < SameTargets; ++i) if (!(targets[i] = sameTexture(dev, YES))) return NO;
    // Warm the write and skip paths, then alternate the two timed arms.
    // A disabled write invalidates the old version. Re-prime, outside
    // both timers, before the next enabled arm.
    if (!sameBatch(q, pipe, targets, SameTargets, clockTarget, staging, SameRepeat, YES, 0, NULL, NULL) ||
        !sameBatch(q, pipe, targets, SameTargets, clockTarget, staging, SameRepeat, YES, SameTargets, NULL, NULL))
        return NO;
    double off[SamePairs], on[SamePairs], delta[SamePairs];
    for (unsigned r = 1; r <= SamePairs; ++r) @autoreleasepool {
        struct glassTime sample[2];
        unsigned first = (r & 1) ? 0 : 1, hits = 0;
        for (unsigned j = 0; j < 2; ++j) {
            unsigned k = first ^ j;
            if (!sameBatch(q, pipe, targets, SameTargets, clockTarget, staging, SameRepeat, k != 0,
                           k ? SameTargets : 0, k ? &hits : NULL, &sample[k])) return NO;
            if (!k && !sameBatch(q, pipe, targets, SameTargets, clockTarget, staging, SameRepeat,
                                 YES, 0, NULL, NULL)) return NO;
        }
        off[r-1] = sample[0].us;
        on[r-1] = sample[1].us;
        delta[r-1] = off[r-1] - on[r-1];
        report("samefill pair r=%u first=%s off_us=%.2f on_us=%.2f d_us=%.2f off_cyc=%llu on_cyc=%llu hits=%u bad=0",
               r, first ? "on" : "off", off[r-1], on[r-1], delta[r-1],
               (unsigned long long)sample[0].cycles, (unsigned long long)sample[1].cycles, hits);
    }
    report("samefill total pairs=%u px=%u off_us=%.2f on_us=%.2f d_us=%.2f", SamePairs,
           SameTargets*SameW*SameH, keyMedian6(off), keyMedian6(on), keyMedian6(delta));
    return YES;
}

static int runSameFill(id<MTLDevice> dev, id<MTLCommandQueue> q)
{
    const char *args = getenv("ARC_ARGS");
    if (!args || strcmp(args, SAME_FILL_ARGS)) { report("FAIL samefill arguments"); return 1; }
    report("samefill begin size=%ux%u targets=%u pairs=%u repeats=%u", SameW, SameH, SameTargets, SamePairs, SameRepeats);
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
    for (unsigned i = 0; i < SameTests; ++i) @autoreleasepool {
        if (!sameCase(dev, q, pipes, clockTarget, staging, i)) {
            report("FAIL samefill case=%s", sameLabels[i]);
            return 1;
        }
    }
    if (!sameTiming(dev, q, pipes[0], clockTarget, staging)) {
        report("FAIL samefill timing");
        return 1;
    }
    report("PASS samefill cases=%u pairs=%u", SameTests, SamePairs);
    return 0;
}
