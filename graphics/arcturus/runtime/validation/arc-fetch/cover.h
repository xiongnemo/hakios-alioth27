// SPDX-License-Identifier: MIT
// Four six-vertex rectangles. Only the last draw of CoverOpaque can
// replace the loaded image and every previous draw.
static NSString *const coverSource =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "vertex float4 cover_v(constant float4 *v [[buffer(0)]], uint i [[vertex_id]]) { return v[i]; }\n"
    "fragment float4 cover_f(constant float4 &c [[buffer(0)]]) { return c; }\n"
    "fragment float4 cover_cut(constant float4 &c [[buffer(0)]], float4 p [[position]]) {\n"
    "    if ((uint(p.x) ^ uint(p.y)) & 1u) discard_fragment();\n"
    "    return c;\n"
    "}\n";

enum { CoverW = 256, CoverH = 128 };
enum { CoverOpaque, CoverEdge, CoverBlend, CoverKill, CoverMask, CoverLate, CoverBuffer, CoverGrown,
       CoverIndexed, CoverIndexGrown, CoverIndexPart };
static const char *const coverNames[] = { "opaque", "edge", "blend", "discard", "mask", "late", "buffer", "grown",
                                          "indexed", "index-grown", "index-part" };
// (late, buffer, grown: the last rectangle comes from a buffer and is, at the commit, a part, the whole, the whole. indexed,
// index-grown, index-part: every draw has an index buffer, and the last one's indices are written after it is encoded:
// at the commit they name the whole rectangle, the whole, a part)

static void coverRect(float v[6][4], unsigned x0, unsigned x1)
{
    const float l = 2.f * x0 / CoverW - 1.f, r = 2.f * x1 / CoverW - 1.f;
    const float quad[6][4] = {
        { l, -1, .5f, 1 }, { r, -1, .5f, 1 }, { l, 1, .5f, 1 },
        { l,  1, .5f, 1 }, { r, -1, .5f, 1 }, { r, 1, .5f, 1 },
    };
    memcpy(v, quad, sizeof(quad));
}

static id<MTLRenderPipelineState> coverPipelineFormat(id<MTLDevice> d, id<MTLLibrary> lib, unsigned kind,
                                                      MTLPixelFormat format)
{
    MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
    p.vertexFunction = [lib newFunctionWithName:@"cover_v"];
    p.fragmentFunction = [lib newFunctionWithName:kind == CoverKill ? @"cover_cut" : @"cover_f"];
    if (!p.vertexFunction || !p.fragmentFunction) return nil;
    MTLRenderPipelineColorAttachmentDescriptor *c = p.colorAttachments[0];
    c.pixelFormat = format;
    if (kind == CoverBlend) {
        c.blendingEnabled = YES;
        c.sourceRGBBlendFactor = c.destinationRGBBlendFactor = MTLBlendFactorOne;
        c.sourceAlphaBlendFactor = c.destinationAlphaBlendFactor = MTLBlendFactorOne;
    }
    if (kind == CoverMask) c.writeMask = MTLColorWriteMaskRed | MTLColorWriteMaskBlue | MTLColorWriteMaskAlpha;
    NSError *err = nil;
    id<MTLRenderPipelineState> ps = [d newRenderPipelineStateWithDescriptor:p error:&err];
    if (!ps) report("FAIL cover pipeline=%ld", (long)err.code);
    return ps;
}

static id<MTLRenderPipelineState> coverPipeline(id<MTLDevice> d, id<MTLLibrary> lib, unsigned kind)
{
    return coverPipelineFormat(d, lib, kind, MTLPixelFormatBGRA8Unorm);
}

static BOOL coverCase(id<MTLDevice> d, id<MTLCommandQueue> q, id<MTLLibrary> lib, unsigned kind)
{
    const char *name = coverNames[kind];
    id<MTLRenderPipelineState> first = coverPipeline(d, lib, CoverOpaque);
    id<MTLRenderPipelineState> last = kind == CoverBlend || kind == CoverMask || kind == CoverKill
        ? coverPipeline(d, lib, kind) : first;
    if (!first || !last) return NO;
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                             width:CoverW height:CoverH mipmapped:NO];
    t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    t.storageMode = MTLStorageModeShared;
    id<MTLTexture> dst = [d newTextureWithDescriptor:t];
    NSMutableData *image = [NSMutableData dataWithLength:CoverW * CoverH * 4];
    float v[6][4];
    id<MTLBuffer> late = nil;
    const BOOL indexed = kind >= CoverIndexed;
    id<MTLBuffer> index = nil;
    if (kind >= CoverLate) {
        late = [d newBufferWithLength:2 * sizeof(v) options:MTLResourceStorageModeShared];
        if (!late.contents) return NO;
        coverRect(v, 0, 32);
        memcpy((char *)late.contents + sizeof(v), v, sizeof(v));   // (the part, vertices 6 to 11)
    }
    if (indexed) {
        index = [d newBufferWithLength:64 options:MTLResourceStorageModeShared];
        if (!index.contents) return NO;
        for (unsigned i = 0; i < 12; ++i)   // (0 to 5 for the first three draws; the last one's own six after them)
            ((uint16_t *)index.contents)[i] = i < 6 || kind != CoverIndexGrown ? i % 6 : 6 + i % 6;
    }
    if (!dst || !image) return NO;
    uint8_t *b = image.mutableBytes;
    // Cyan in memory before Load. Leave columns 128..159 untouched by
    // the blue, green and white layers, so dropping only Load is visible.
    for (unsigned i = 0; i < CoverW * CoverH; ++i) {
        b[4*i] = b[4*i + 1] = b[4*i + 3] = 255;
        b[4*i + 2] = 0;
    }
    MTLRegion region = MTLRegionMake2D(0, 0, CoverW, CoverH);
    [dst replaceRegion:region mipmapLevel:0 withBytes:b bytesPerRow:4*CoverW];
    MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor];
    p.colorAttachments[0].texture = dst;
    p.colorAttachments[0].loadAction = MTLLoadActionLoad;
    p.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:p];
    if (!e) return NO;
    static const float c[][4] = { {0,0,1,1}, {0,1,0,1}, {1,1,1,1}, {1,0,0,1} };
    const unsigned lo[] = {0, 64, 160, 0}, hi[] = {96, 128, CoverW, CoverW - (kind == CoverEdge)};
    for (unsigned i = 0; i < 4; ++i) {
        coverRect(v, lo[i], hi[i]);
        [e setRenderPipelineState:i == 3 ? last : first];
        if (late && i == 3) {
            if (kind == CoverGrown) coverRect(v, 0, 32);
            memcpy(late.contents, v, sizeof(v));
            [e setVertexBuffer:late offset:0 atIndex:0];
        } else {
            [e setVertexBytes:v length:sizeof(v) atIndex:0];
        }
        [e setFragmentBytes:c[i] length:sizeof(c[i]) atIndex:0];
        if (indexed) [e drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:6 indexType:MTLIndexTypeUInt16
                                  indexBuffer:index indexBufferOffset:i == 3 ? 12 : 0];
        else [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
    }
    [e endEncoding];
    if (late) {
        coverRect(v, 0, kind == CoverLate ? 32 : CoverW);
        memcpy(late.contents, v, sizeof(v));
        for (unsigned i = 0; indexed && i < 6; ++i)
            ((uint16_t *)index.contents)[6 + i] = kind == CoverIndexPart ? 6 + i : i;
    }
    [cb commit];
    [cb waitUntilCompleted];
    if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
        report("FAIL cover case=%s status=%lu code=%ld", name, (unsigned long)cb.status, (long)cb.error.code);
        return NO;
    }

    memset(b, 0xa5, image.length);
    [dst getBytes:b bytesPerRow:4*CoverW fromRegion:region mipmapLevel:0];
    unsigned bad = 0, kept = 0;
    for (unsigned y = 0; y < CoverH; ++y) for (unsigned x = 0; x < CoverW; ++x, b += 4) {
        BOOL prior = (kind == CoverEdge && x == CoverW - 1) ||
                     (kind == CoverKill && ((x ^ y) & 1)) ||
                     ((kind == CoverLate || kind == CoverIndexPart) && x >= 32);
        if (prior) ++kept;
        // BGRA, only exact 0 or 1 components even in the additive case.
        uint8_t want[4] = {
            (prior || kind == CoverBlend) && (x < 64 || x >= 128) ? 255 : 0,
            (prior || kind == CoverBlend || kind == CoverMask) && x >= 64 ? 255 : 0,
            !prior || x >= 160 ? 255 : 0, 255
        };
        if (memcmp(b, want, 4)) {
            if (!bad) report("cover first case=%s xy=%u,%u got=%02x%02x%02x%02x want=%02x%02x%02x%02x", name, x, y,
                             b[0], b[1], b[2], b[3], want[0], want[1], want[2], want[3]);
            ++bad;
        }
    }
    report("cover case=%s pixels=%u unshaded=%u bad=%u", name, CoverW * CoverH, kept, bad);
    return !bad;
}

// Plates that are not the whole screen (metal_cover_part): twelve passes of twenty rectangles on a target of the phone's size,
// many of them exactly on or inside one another, at edges between the pixels. Each pass is drawn twice from the same vertices:
// once as it is, and once with six more vertices of no area behind every rectangle, which nothing may take away. Every byte
// of the two pictures has to be the same.
static BOOL coverPlates(id<MTLDevice> d, id<MTLCommandQueue> q, id<MTLLibrary> lib)
{
    enum { W = 1080, H = 2400, Draws = 20, Passes = 12 };
    id<MTLRenderPipelineState> plain = coverPipeline(d, lib, CoverOpaque), blend = coverPipeline(d, lib, CoverBlend);
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:W height:H mipmapped:NO];
    t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    t.storageMode = MTLStorageModeShared;
    id<MTLTexture> out[2] = { [d newTextureWithDescriptor:t], [d newTextureWithDescriptor:t] };
    id<MTLBuffer> vertices = [d newBufferWithLength:Draws * 12 * 16 options:MTLResourceStorageModeShared];
    NSMutableData *image[2] = { [NSMutableData dataWithLength:W * H * 4], [NSMutableData dataWithLength:W * H * 4] };
    if (!plain || !blend || !out[0] || !out[1] || !vertices.contents || !image[0] || !image[1]) return NO;
    uint32_t seed = 650;
    unsigned bad = 0;
#define NEXT(n) ((seed = seed * 1664525u + 1013904223u) >> 8) % (n)
    for (unsigned pass = 0; pass < Passes; ++pass) {
        float (*v)[4] = vertices.contents;
        float box[4] = { 0, 0, W, H };
        uint32_t blended = 0;
        for (unsigned i = 0; i < Draws; ++i) {
            const unsigned how = NEXT(4);   // (0, 1: the last one again; 2: some of its edges moved; 3: a new one)
            if (how == 2) for (unsigned k = 0; k < 4; ++k) { if (NEXT(2)) box[k] += ((float)(NEXT(400)) - 200) / 100; }
            if (how == 3) {
                box[0] = NEXT(50000) / 100.f, box[1] = NEXT(100000) / 100.f;
                box[2] = box[0] + 50 + NEXT(50000) / 100.f, box[3] = box[1] + 50 + NEXT(120000) / 100.f;
            }
            if (NEXT(4) == 0) blended |= 1u << i;
            const float l = 2 * box[0] / W - 1, r = 2 * box[2] / W - 1, a = 1 - 2 * box[1] / H, b = 1 - 2 * box[3] / H;
            const float quad[6][4] = { { l, b, .5f, 1 }, { r, b, .5f, 1 }, { l, a, .5f, 1 }, { l, a, .5f, 1 }, { r, b, .5f, 1 }, { r, a, .5f, 1 } };
            memcpy(v[12 * i], quad, sizeof(quad));
            for (unsigned k = 6; k < 12; ++k) memcpy(v[12 * i + k], quad[0], 16);
        }
        for (unsigned whole = 0; whole < 2; ++whole) {
            memset(image[whole].mutableBytes, 0x40, W * H * 4);
            [out[whole] replaceRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0 withBytes:image[whole].bytes bytesPerRow:4 * W];
            MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor];
            p.colorAttachments[0].texture = out[whole];
            p.colorAttachments[0].loadAction = MTLLoadActionLoad;
            p.colorAttachments[0].storeAction = MTLStoreActionStore;
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:p];
            if (!e) return NO;
            for (unsigned i = 0; i < Draws; ++i) {
                const float c[4] = { (i * 37 % 256) / 255.f, (i * 91 % 256) / 255.f, (pass * 53 + i) % 256 / 255.f, 1 };
                [e setRenderPipelineState:blended >> i & 1 ? blend : plain];
                [e setVertexBuffer:vertices offset:192 * i atIndex:0];
                [e setFragmentBytes:c length:sizeof(c) atIndex:0];
                [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:whole ? 12 : 6];
            }
            [e endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
                report("FAIL cover case=plates status=%lu code=%ld", (unsigned long)cb.status, (long)cb.error.code);
                return NO;
            }
            [out[whole] getBytes:image[whole].mutableBytes bytesPerRow:4 * W fromRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0];
        }
        const uint32_t *x = image[0].bytes, *y = image[1].bytes;
        for (unsigned i = 0; i < W * H; ++i) {
            if (x[i] == y[i]) continue;
            if (!bad++) report("cover first case=plates pass=%u xy=%u,%u got=%08x want=%08x", pass, i % W, i / W, x[i], y[i]);
        }
    }
#undef NEXT
    report("cover case=plates pixels=%u bad=%u", W * H * Passes, bad);
    return !bad;
}

static int runCover(id<MTLDevice> d, id<MTLCommandQueue> q)
{
    MTLCompileOptions *opts = [MTLCompileOptions new];
    opts.languageVersion = MTLLanguageVersion2_4;
    NSError *err = nil;
    id<MTLLibrary> lib = [d newLibraryWithSource:coverSource options:opts error:&err];
    if (!lib || !q) {
        report("FAIL cover setup=%ld", (long)err.code);
        return 1;
    }
    const unsigned named = sizeof(coverNames) / sizeof(coverNames[0]), count = named + 1;
    unsigned passed = 0;
    for (unsigned kind = 0; kind < named; ++kind) {
        @autoreleasepool {
            if (coverCase(d, q, lib, kind)) ++passed;
            else report("FAIL cover case=%s", coverNames[kind]);
        }
    }
    @autoreleasepool {
        if (coverPlates(d, q, lib)) ++passed;
        else report("FAIL cover case=plates");
    }
    report("%s cover cases=%u/%u", passed == count ? "PASS" : "FAIL", passed, count);
    return passed == count ? 0 : 1;
}
