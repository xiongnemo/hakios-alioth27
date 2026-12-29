// SPDX-License-Identifier: MIT
// A screen-size target drawn in two parts with a small pass between them (CommandBuffer::setPassMerge, metal_merge). The
// parts must give the same pixels joined or not, and the small pass its own, in the three orders that matter:
//   feeds: the second part samples what the small pass drew in this frame;
//   reads: the small pass samples what the first part drew;
//   keeps: the first part samples the small target as the frame before left it, then the small pass draws it anew.
// Six frames, each with its own numbers: the first is recorded both ways and never joins. Every pixel compared.
static NSString *const mgSource =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "vertex float4 mg_full(uint i [[vertex_id]]) { return float4(float2(i&1u,i>>1u)*2.f-1.f,0.f,1.f); }\n"
    "vertex float4 mg_half(uint i [[vertex_id]]) { return float4(float2(i&1u,i>>1u)-.5f,0.f,1.f); }\n"
    "fragment half4 mg_tag(float4 p [[position]], constant uint &n [[buffer(0)]]) {\n"
    "  return half4(half3(float3(uint(p.x)&255u,uint(p.y)&255u,n&255u)/255.f),1.h); }\n"
    "fragment half4 mg_tint(half4 d [[color(0)]], texture2d<half> t [[texture(0)]], float4 p [[position]]) {\n"
    "  return half4(d.rg,t.read(uint2(p.xy)&31u).b,1.h); }\n"
    "fragment half4 mg_flat(constant uint &n [[buffer(0)]]) { return half4(0.h,0.h,half(float(n&255u)/255.f),1.h); }\n"
    "fragment half4 mg_copy(texture2d<half> t [[texture(0)]], float4 p [[position]]) { return t.read(uint2(p.xy)+uint2(8,4)); }\n";

@protocol MergeCount
- (NSUInteger)arcturusMergedPasses;
@end

static int runMergeCheck(id<MTLDevice> d, id<MTLCommandQueue> q)
{
    enum { W = 1080, H = 2400, S = 32, Frames = 6 };
    MTLCompileOptions *opts = [MTLCompileOptions new];
    opts.languageVersion = MTLLanguageVersion2_4;
    NSError *err = nil;
    id<MTLLibrary> lib = [d newLibraryWithSource:mgSource options:opts error:&err];
    id<MTLTexture> big[2], small = nil;
    id<MTLRenderPipelineState> pipes[5];
    static const char *const stages[5][2] = {{"mg_full", "mg_tag"}, {"mg_half", "mg_tint"}, {"mg_full", "mg_flat"}, {"mg_full", "mg_copy"}, {"mg_full", "mg_tint"}};
    if (!lib || !q) {
        report("FAIL merge setup=%ld", (long)err.code);
        return 1;
    }
    for (unsigned i = 0; i < 5; ++i) {
        MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
        p.vertexFunction = [lib newFunctionWithName:@(stages[i][0])];
        p.fragmentFunction = [lib newFunctionWithName:@(stages[i][1])];
        p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        if (!(pipes[i] = [d newRenderPipelineStateWithDescriptor:p error:&err])) {
            report("FAIL merge pipeline %u=%ld", i, (long)err.code);
            return 1;
        }
    }
    for (unsigned i = 0; i < 3; ++i) {
        MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:i < 2 ? W : S height:i < 2 ? H : S mipmapped:NO];
        t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        t.storageMode = MTLStorageModeShared;
        id<MTLTexture> made = [d newTextureWithDescriptor:t];
        if (!made) return 1;
        if (i < 2) big[i] = made;
        else small = made;
    }
    (void)big[1];
    static const char *const names[] = {"feeds", "reads", "keeps"};
    // (with metal_merge given to this process the first order joins from its second frame on, or this says nothing)
    const char *own = getenv("ARC_ARGS");
    const bool asked = own && (strstr(own, "metal_merge=ArcFetch") || strstr(own, "metal_merge=1"));
    NSMutableData *buf = [NSMutableData dataWithLength:W * H * 4];
    unsigned passed = 0;
    for (unsigned mode = 0; mode < 3; ++mode) @autoreleasepool {
        unsigned bad = 0, smallBad = 0, before = 0, joined = 0;
        for (unsigned f = 0; f < Frames; ++f) {
            const uint32_t tag = 17u + 40u*f + mode, mark = 200u - 23u*f;
            id<MTLCommandBuffer> cb = [q commandBuffer];
            for (unsigned part = 0; part < 3; ++part) {
                MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor renderPassDescriptor];
                r.colorAttachments[0].texture = part == 1 ? small : big[0];
                r.colorAttachments[0].loadAction = part == 1 ? MTLLoadActionDontCare : MTLLoadActionLoad;
                r.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:r];
                if (part == 0) {
                    [e setRenderPipelineState:pipes[0]];
                    [e setFragmentBytes:&tag length:sizeof(tag) atIndex:0];
                    for (unsigned i = 0; i < 3; ++i) [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                    if (mode == 2) {
                        [e setRenderPipelineState:pipes[4]];
                        [e setFragmentTexture:small atIndex:0];
                        [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                    }
                } else if (part == 1) {
                    [e setRenderPipelineState:pipes[mode == 1 ? 3 : 2]];
                    [e setFragmentBytes:&mark length:sizeof(mark) atIndex:0];
                    if (mode == 1) [e setFragmentTexture:big[0] atIndex:0];
                    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                } else {
                    [e setRenderPipelineState:pipes[mode == 2 ? 0 : 1]];
                    [e setFragmentBytes:&tag length:sizeof(tag) atIndex:0];
                    if (mode != 2) {
                        [e setFragmentTexture:small atIndex:0];
                    } else {
                        // (the corner alone, so that the first part's picture stays to be looked at)
                        [e setScissorRect:(MTLScissorRect){0, 0, 16, 16}];
                    }
                    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                }
                [e endEncoding];
            }
            [cb commit];
            [cb waitUntilCompleted];
            if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
                report("FAIL merge %s frame=%u status=%lu", names[mode], f, (unsigned long)cb.status);
                return 1;
            }
            if ([(id)cb respondsToSelector:@selector(arcturusMergedPasses)]) joined += (unsigned)[(id<MergeCount>)cb arcturusMergedPasses];
            [big[0] getBytes:buf.mutableBytes bytesPerRow:W*4 fromRegion:MTLRegionMake2D(0,0,W,H) mipmapLevel:0];
            const uint8_t *b = buf.bytes;
            for (unsigned y = 0; y < H; ++y) for (unsigned x = 0; x < W; ++x, b += 4) {
                unsigned blue = tag & 255u;
                const bool middle = x >= W/4 && x < W*3/4 && y >= H/4 && y < H*3/4;
                if (mode == 0 && middle) blue = mark & 255u;
                if (mode == 1 && middle) blue = tag & 255u;                      // (the small one copied it from here)
                if (mode == 2 && (x >= 16 || y >= 16)) blue = before & 255u;
                if (mode == 2 && f == 0 && (x >= 16 || y >= 16)) continue;     // (what the small target held at first)
                if (b[0] == (x & 255u) && b[1] == (y & 255u) && b[2] == blue && b[3] == 255) continue;
                if (!bad++) report("merge first %s frame=%u xy=%u,%u got=%02x%02x%02x%02x blue=%u", names[mode], f, x, y, b[0], b[1], b[2], b[3], blue);
            }
            uint8_t s[S*S*4];
            [small getBytes:s bytesPerRow:S*4 fromRegion:MTLRegionMake2D(0,0,S,S) mipmapLevel:0];
            for (unsigned y = 0; y < S; ++y) for (unsigned x = 0; x < S; ++x) {
                const uint8_t *v = s + 4*(y*S + x);
                if (mode == 1 ? v[0] != x + 8 || v[1] != y + 4 || v[2] != (tag & 255u) : v[2] != (mark & 255u)) ++smallBad;
            }
            before = mark;
        }
        const unsigned least = asked && mode == 0 ? Frames - 1 : 0;
        report("merge %s frames=%u bad=%u small_bad=%u joined=%u want=%u", names[mode], (unsigned)Frames, bad, smallBad, joined, least);
        if (!bad && !smallBad && joined == least) ++passed;
    }
    report("%s merge cases=%u/3", passed == 3 ? "PASS" : "FAIL", passed);
    return passed == 3 ? 0 : 1;
}