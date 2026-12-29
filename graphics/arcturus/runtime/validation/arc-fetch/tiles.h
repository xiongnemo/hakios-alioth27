// SPDX-License-Identifier: MIT
// What a tile costs before anything is drawn in it (--fill m...): the same draws into the screen-size target alone, and with
// the two memoryless attachments CoreAnimation's main pass has besides (RGBA16Float and R32Float), which the first draw
// writes, so that all three take a bin and the pass is cut into about four times the tiles. "1" one full layer, "16" sixteen,
// "s" a hundred pieces of a hundredth of the screen, "w" those with two programs in turn. The difference between the
// two targets' times is the tiles' own, and how it grows with the draws says what each draw costs in a tile it misses.
static NSString *const tcSource =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct O { half4 a [[color(0)]]; half4 b [[color(1)]]; float c [[color(2)]]; };\n"
    "vertex float4 tc_v(uint i [[vertex_id]], constant float4 &r [[buffer(1)]]) { return float4(r.xy + float2(i&1u,i>>1u)*r.zw, 0.f, 1.f); }\n"
    "fragment half4 tc_a(constant float4 &s [[buffer(0)]]) { return half4(s); }\n"
    "fragment half4 tc_b(constant float4 &s [[buffer(0)]]) { return half4(s.bgra); }\n"
    "fragment O tc_all(constant float4 &s [[buffer(0)]]) { return {half4(s), half4(s), s.x}; }\n";

static int runTiles(id<MTLDevice> device, id<MTLCommandQueue> q, const char *variant)
{
    NSError *error = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:tcSource options:nil error:&error];
    const MTLPixelFormat formats[3] = {MTLPixelFormatBGRA8Unorm, MTLPixelFormatRGBA16Float, MTLPixelFormatR32Float};
    id<MTLTexture> targets[3] = {nil, nil, nil};
    for (unsigned i = 0; i < 3; ++i) {
        MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:formats[i] width:FillW height:FillH mipmapped:NO];
        t.storageMode = i ? MTLStorageModeMemoryless : MTLStorageModeShared;
        t.usage = MTLTextureUsageRenderTarget;
        if (!(targets[i] = [device newTextureWithDescriptor:t])) {
            report("FAIL tiles target %u", i);
            return 1;
        }
    }
    // [attachments 1 or 3][program: a, b, all] ("o": the stage that declares three outputs, all blended layers of it)
    id<MTLRenderPipelineState> pipes[2][3] = {};
    static const char *const names[3] = {"tc_a", "tc_b", "tc_all"};
    for (unsigned m = 0; m < 2; ++m) for (unsigned k = 0; k < 3; ++k) {
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [lib newFunctionWithName:@"tc_v"];
        d.fragmentFunction = [lib newFunctionWithName:@(names[k])];
        for (unsigned i = 0; i < (m ? 3u : 1u); ++i) {
            d.colorAttachments[i].pixelFormat = formats[i];
            if (i && k < 2) d.colorAttachments[i].writeMask = MTLColorWriteMaskNone;
        }
        if (k < 2 || m == 0) {
            MTLRenderPipelineColorAttachmentDescriptor *a = d.colorAttachments[0];
            a.blendingEnabled = YES;
            a.sourceRGBBlendFactor = a.sourceAlphaBlendFactor = MTLBlendFactorOne;
            a.destinationRGBBlendFactor = a.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        }
        if (!(pipes[m][k] = [device newRenderPipelineStateWithDescriptor:d error:&error])) {
            report("FAIL tiles pipeline %u/%s code=%ld", m, names[k], (long)error.code);
            return 1;
        }
    }
    static const struct { const char *name; unsigned draws; bool small, turns; } cases[] = {
        {"1", 1, false, false}, {"4", 4, false, false}, {"16", 16, false, false}, {"s", 25, true, false}, {"s", 100, true, false},
        {"w", 25, true, true}, {"w", 100, true, true}, {"o", 4, false, false}, {"o", 16, false, false}};
    unsigned good = 0;
    const unsigned count = 2*sizeof(cases)/sizeof(cases[0]);
    for (unsigned m = 0; m < 2; ++m) for (unsigned j = 0; j < count/2; ++j) @autoreleasepool {
        double best = 1e9;
        NSString *perf = nil;
        bool ran = true;
        for (unsigned k = 0; k < 6 && ran; ++k) {
            MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
            for (unsigned i = 0; i < (m ? 3u : 1u); ++i) {
                pass.colorAttachments[i].texture = targets[i];
                pass.colorAttachments[i].loadAction = i ? MTLLoadActionDontCare : MTLLoadActionLoad;
                pass.colorAttachments[i].storeAction = i ? MTLStoreActionDontCare : MTLStoreActionStore;
            }
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:pass];
            const float s[4] = {0.10f, 0.20f, 0.15f, 0.25f};
            [e setFragmentBytes:s length:sizeof(s) atIndex:0];
            for (unsigned i = 0; i < cases[j].draws; ++i) {
                const float x = (float)(i % 10), y = (float)(i / 10);
                const float r[4] = {cases[j].small ? x*0.2f - 1.f : -1.f, cases[j].small ? y*0.2f - 1.f : -1.f, cases[j].small ? 0.2f : 2.f, cases[j].small ? 0.2f : 2.f};
                const unsigned want = (m && i == 0) || cases[j].name[0] == 'o' ? 2 : cases[j].turns ? i & 1 : 0;
                if (i < 2 || cases[j].turns) [e setRenderPipelineState:pipes[m][want]];
                [e setVertexBytes:r length:sizeof(r) atIndex:1];
                [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            }
            [e endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            ran = cb.status == MTLCommandBufferStatusCompleted && !cb.error;
            const double us = (cb.GPUEndTime - cb.GPUStartTime)*1e6;
            if (ran && us > 0 && us < best) {
                best = us;
                perf = [(id)cb respondsToSelector:@selector(arcturusPerf)] ? [(id<FillPerf>)cb arcturusPerf] : nil;
            }
        }
        if (ran) good++;
        report("%s v=%s at=%u case=%s/%u gpu=%.1f %s", ran ? "tiles" : "FAIL tiles", variant, m ? 3 : 1, cases[j].name, cases[j].draws, best, perf ? perf.UTF8String : "-");
    }
    report("%s done tiles v=%s cases=%u/%u", good == count ? "PASS" : "FAIL", variant, good, count);
    return good == count ? 0 : 1;
}