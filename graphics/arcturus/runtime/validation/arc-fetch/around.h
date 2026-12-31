// SPDX-License-Identifier: MIT
// One draw per command buffer. The subsequent UBWC readback is a separate submission.
@protocol AroundCount
- (unsigned long long)arcturusClearAroundPasses;
- (unsigned long long)arcturusClearAroundPixels;
@end

static BOOL aroundEnabled;

static BOOL aroundArgs(char *args, size_t cap)
{
    const char *v;
    size_t n;
    if (!hm_device_option(args, "metal_fb", &v, &n) || n != strlen("sysmem:ArcFetch") ||
        memcmp(v, "sysmem:ArcFetch", n)) return NO;
    if (!hm_device_option(args, "metal_clear_around", &v, &n) || !v) return NO;
    aroundEnabled = (n == 1 && *v == '1') || (n == strlen("ArcFetch") && !memcmp(v, "ArcFetch", n));
    if (!aroundEnabled && !(n == 1 && *v == '0')) return NO;
    // Arm only the texture layout query, as in fixed16. Never call arcturusSplitTrial:.
    if (!hm_split_probe_tiles(0x06050002u, "ArcFetch", args) &&
        strlcat(args, " metal_gmem_split=ArcFetch", cap) >= cap) return NO;
    return hm_split_probe_tiles(0x06050002u, "ArcFetch", args) != 0;
}

enum { AroundOpaque, AroundBlend, AroundKill, AroundHalf, AroundWhole, AroundCountCases };
static const char *const aroundNames[] = { "opaque", "blend", "kill", "half", "whole" };

// (31,31) through (417,416), right and bottom exclusive. The half-pixel
// translation exercises centres on all four edges. Metal includes the
// top and left edges, so the covered pixel indices stay the same.
static void aroundQuad(unsigned kind, float v[6][4])
{
    const float shift = kind == AroundHalf ? .5f : 0.f;
    const BOOL whole = kind == AroundWhole;
    const float l = whole ? -1.f : 2.f * (31 + shift) / 448 - 1.f;
    const float r = whole ?  1.f : 2.f * (417 + shift) / 448 - 1.f;
    const float t = whole ?  1.f : 1.f - 2.f * (31 + shift) / 448;
    const float b = whole ? -1.f : 1.f - 2.f * (416 + shift) / 448;
    const float quad[6][4] = {
        {l,b,.5f,1}, {r,b,.5f,1}, {l,t,.5f,1},
        {l,t,.5f,1}, {r,b,.5f,1}, {r,t,.5f,1},
    };
    memcpy(v, quad, sizeof(quad));
}

// Integer colours in units of 1/255 (BGRA8) or 1/256 (RGBA16F). Additive
// blending stays in range and every half component is exactly representable.
static unsigned aroundBad(const uint8_t *image, unsigned w, unsigned h, BOOL fp16, unsigned kind,
                          const unsigned clear[4], const unsigned draw[4])
{
    uint8_t ref[2][8] = {};
    const unsigned stride = fp16 ? 8 : 4;
    for (unsigned c = 0; c < 4; ++c) {
        const unsigned result = draw[c] + (kind == AroundBlend ? clear[c] : 0);
        if (fp16) {
            const _Float16 a = clear[c] / 256.f, b = result / 256.f;
            memcpy(ref[0] + 2*c, &a, 2);
            memcpy(ref[1] + 2*c, &b, 2);
        } else {
            const unsigned lane = c < 3 ? 2 - c : c;
            ref[0][lane] = (uint8_t)clear[c];
            ref[1][lane] = (uint8_t)result;
        }
    }
    unsigned bad = 0;
    for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) {
        BOOL shaded = kind == AroundWhole || (x >= 31 && x < 31+386 && y >= 31 && y < 31+385);
        if (kind == AroundKill && ((x ^ y) & 1)) shaded = NO;
        const uint8_t *p = image + stride * (y*w + x);
        if (memcmp(p, ref[shaded], stride)) {
            if (!bad) {
                unsigned lane = 0;
                while (lane < stride && p[lane] == ref[shaded][lane]) ++lane;
                if (lane < stride) report("around first case=%s xy=%u,%u shaded=%d byte=%u got=%02x want=%02x",
                    aroundNames[kind], x, y, shaded, lane, p[lane], ref[shaded][lane]);
            }
            ++bad;
        }
    }
    return bad;
}

static BOOL aroundCounts(unsigned kind, unsigned area, unsigned long long hits, unsigned long long pixels)
{
    if (!aroundEnabled) return !hits && !pixels;
    if (kind == AroundWhole) return hits == 1 && !pixels;
    if (kind == AroundBlend || kind == AroundKill || (kind == AroundHalf && !hits))
        return !hits && pixels == area;
    // A conservative inset may clear a little of the quad too.
    return hits == 1 && pixels >= area - 386*385 && pixels < area;
}

static BOOL aroundCase(id<MTLDevice> device, id<MTLCommandQueue> q, id<MTLRenderPipelineState> pipe,
                       BOOL fp16, BOOL priv, unsigned kind, unsigned *accepted)
{
    const unsigned w = kind == AroundWhole ? 256 : 448, h = kind == AroundWhole ? 320 : 448;
    const unsigned pitch = w * (fp16 ? 8 : 4), bytes = pitch*h;
    const MTLPixelFormat fmt = fp16 ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm;
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt width:w height:h mipmapped:NO];
    t.storageMode = priv ? MTLStorageModePrivate : MTLStorageModeShared;
    t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    id<MTLTexture> dst = [device newTextureWithDescriptor:t];
    if (!pipe || ![dst respondsToSelector:@selector(arcturusSplitCompressed)] ||
        [(id<SplitCheck>)dst arcturusSplitCompressed] != priv ||
        ![dst respondsToSelector:@selector(unfilteredResourceOptions)] ||
        ([(id<MgTextureOptions>)dst unfilteredResourceOptions] & MTLResourceStorageModeMask) !=
        (t.resourceOptions & MTLResourceStorageModeMask)) return NO;

    const unsigned tag = 4*kind + 2*fp16 + priv, scale = fp16 ? 256 : 255;
    const unsigned clear[4] = {19+tag, 37+tag, 61+tag, 91+tag};
    const unsigned draw[4] = {139-tag, 79-tag, 29+tag, kind == AroundBlend ? 109 : scale};
    float colour[4], vertices[6][4];
    for (unsigned c = 0; c < 4; ++c) colour[c] = (float)draw[c] / scale;
    aroundQuad(kind, vertices);
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    MTLRenderPassColorAttachmentDescriptor *a = pass.colorAttachments[0];
    a.texture = dst;
    a.loadAction = MTLLoadActionClear;
    a.storeAction = MTLStoreActionStore;
    a.clearColor = MTLClearColorMake((double)clear[0]/scale, (double)clear[1]/scale,
                                    (double)clear[2]/scale, (double)clear[3]/scale);
    id<MTLCommandBuffer> cb = [q commandBuffer];
    if (![cb respondsToSelector:@selector(arcturusClearAroundPasses)] ||
        ![cb respondsToSelector:@selector(arcturusClearAroundPixels)] ||
        ![cb respondsToSelector:@selector(arcturusMergeForcedGMEM)] ||
        [(id<MergeCount>)cb arcturusMergeForcedGMEM]) return NO;
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
    if (!enc) return NO;
    [enc setRenderPipelineState:pipe];
    [enc setVertexBytes:vertices length:sizeof(vertices) atIndex:0];
    [enc setFragmentBytes:colour length:sizeof(colour) atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
        report("FAIL around execution status=%lu code=%ld", (unsigned long)cb.status, (long)cb.error.code);
        return NO;
    }
    const unsigned long long hits = [(id<AroundCount>)cb arcturusClearAroundPasses];
    const unsigned long long pixels = [(id<AroundCount>)cb arcturusClearAroundPixels];
    NSMutableData *image = [NSMutableData dataWithLength:bytes];
    if (!image) return NO;
    if (priv) {
        id<MTLBuffer> staging = [device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
        id<MTLTexture> targets[] = { dst };
        if (!staging.contents || !fixedCopy(q, targets, staging, 1, w, h, pitch)) return NO;
        memcpy(image.mutableBytes, staging.contents, bytes);
    } else {
        memset(image.mutableBytes, 0xa5, bytes);
        [dst getBytes:image.mutableBytes bytesPerRow:pitch fromRegion:MTLRegionMake2D(0,0,w,h) mipmapLevel:0];
    }
    const unsigned bad = aroundBad(image.bytes, w, h, fp16, kind, clear, draw);
    report("around on=%d fmt=%s ubwc=%d case=%s size=%ux%u checked=%u hits=%llu filled=%llu bad=%u",
           aroundEnabled, fp16 ? "rgba16f" : "bgra8", priv, aroundNames[kind], w, h, w*h, hits, pixels, bad);
    if (bad || !aroundCounts(kind, w*h, hits, pixels)) return NO;
    *accepted += (unsigned)hits;
    return YES;
}

static int runAround(id<MTLDevice> device, id<MTLCommandQueue> q)
{
    MTLCompileOptions *opts = [MTLCompileOptions new];
    opts.languageVersion = MTLLanguageVersion2_4;
    NSError *error = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:coverSource options:opts error:&error];
    if (!lib || !q) {
        report("FAIL around setup code=%ld", (long)error.code);
        return 1;
    }
    unsigned accepted = 0;
    for (unsigned fp16 = 0; fp16 < 2; ++fp16) {
        const MTLPixelFormat fmt = fp16 ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm;
        id<MTLRenderPipelineState> opaque = coverPipelineFormat(device, lib, CoverOpaque, fmt);
        id<MTLRenderPipelineState> blend = coverPipelineFormat(device, lib, CoverBlend, fmt);
        id<MTLRenderPipelineState> kill = coverPipelineFormat(device, lib, CoverKill, fmt);
        for (unsigned priv = 0; priv < 2; ++priv) for (unsigned kind = 0; kind < AroundCountCases; ++kind) @autoreleasepool {
            id<MTLRenderPipelineState> pipe = kind == AroundKill ? kill : kind == AroundBlend ? blend : opaque;
            if (!aroundCase(device, q, pipe, fp16, priv, kind, &accepted)) {
                report("FAIL around on=%d fp16=%u ubwc=%u case=%s", aroundEnabled, fp16, priv, aroundNames[kind]);
                return 1;
            }
        }
    }
    report("PASS done fill v=around on=%d cases=%u hits=%u", aroundEnabled, 4*AroundCountCases, accepted);
    return 0;
}
