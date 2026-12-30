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

static id<MTLRenderPipelineState> coverPipeline(id<MTLDevice> d, id<MTLLibrary> lib, unsigned kind)
{
    MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
    p.vertexFunction = [lib newFunctionWithName:@"cover_v"];
    p.fragmentFunction = [lib newFunctionWithName:kind == CoverKill ? @"cover_cut" : @"cover_f"];
    if (!p.vertexFunction || !p.fragmentFunction) return nil;
    MTLRenderPipelineColorAttachmentDescriptor *c = p.colorAttachments[0];
    c.pixelFormat = MTLPixelFormatBGRA8Unorm;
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
    const unsigned count = sizeof(coverNames) / sizeof(coverNames[0]);
    unsigned passed = 0;
    for (unsigned kind = 0; kind < count; ++kind) {
        @autoreleasepool {
            if (coverCase(d, q, lib, kind)) ++passed;
            else report("FAIL cover case=%s", coverNames[kind]);
        }
    }
    report("%s cover cases=%u/%u", passed == count ? "PASS" : "FAIL", passed, count);
    return passed == count ? 0 : 1;
}
