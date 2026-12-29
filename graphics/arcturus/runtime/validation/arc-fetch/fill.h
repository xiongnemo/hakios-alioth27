// SPDX-License-Identifier: MIT
// How fast the GPU covers the phone's whole screen: N layers of one kind over a 1080 x 2400 target, loaded and stored as
// CoreAnimation's passes are. The time of 16 layers less that of 4, over 12, is a layer's; what is left is the pass's own
// (tiles, load, store). Two targets: "p" private (compressed) and "s" shared (linear, as the scan-out surface is).
// "sw" draws the same as "bl" with two programs in turn: the difference is what a change of program costs.
// Nothing here is a check of the picture: FAIL only means a buffer did not run.
enum { FillW = 1080, FillH = 2400, FillTries = 4 };

static NSString *const fillSource =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct V { float4 p [[position]]; float2 uv; };\n"
    "vertex V fl_vert(uint i [[vertex_id]], constant float4 &r [[buffer(1)]]) {\n"
    " float2 c = float2(i & 1u, i >> 1); V o; o.p = float4(r.xy + c*r.zw, 0.f, 1.f); o.uv = float2(c.x, 1.f - c.y); return o; }\n"
    "fragment half4 fl_half(constant float4 &s [[buffer(0)]]) { return half4(s); }\n"
    "fragment half4 fl_half2(constant float4 &s [[buffer(0)]]) { return half4(s.bgra); }\n"
    "fragment float4 fl_float(constant float4 &s [[buffer(0)]]) { return s; }\n"
    "fragment half4 fl_tex(V in [[stage_in]], texture2d<half> t [[texture(0)]]) {\n"
    " constexpr sampler n(filter::nearest); return t.sample(n, in.uv)*0.25h; }\n"
    "fragment half4 fl_fetch(constant float4 &s [[buffer(0)]], half4 d [[color(0)]]) { half4 h = half4(s); return h + d*(1.h - h.a); }\n"
    "fragment half4 fl_aluh(V in [[stage_in]], constant float4 &s [[buffer(0)]]) {\n"
    " half4 x = half4(in.uv.xyxy), a = half4(s) + 0.5h, b = half4(s.wzyx);\n"
    " for (int i = 0; i < 32; ++i) x = x*a + b; return x*0.01h; }\n"
    "fragment float4 fl_aluf(V in [[stage_in]], constant float4 &s [[buffer(0)]]) {\n"
    " float4 x = in.uv.xyxy, a = s + 0.5f, b = s.wzyx;\n"
    " for (int i = 0; i < 32; ++i) x = x*a + b; return x*0.01f; }\n";

struct fillCase { const char *name, *fs, *other; bool blend; unsigned layers; bool small; };
static const struct fillCase fillCases[] = {
    {"op", "fl_half", NULL, false, 4, false},   {"op", "fl_half", NULL, false, 16, false},
    {"opf", "fl_float", NULL, false, 4, false}, {"opf", "fl_float", NULL, false, 16, false},
    {"bl", "fl_half", NULL, true, 1, false},    {"bl", "fl_half", NULL, true, 4, false},   {"bl", "fl_half", NULL, true, 16, false},
    {"tx", "fl_tex", NULL, true, 4, false},     {"tx", "fl_tex", NULL, true, 16, false},
    {"fe", "fl_fetch", NULL, false, 4, false},  {"fe", "fl_fetch", NULL, false, 16, false},
    {"sw", "fl_half", "fl_half2", true, 4, false}, {"sw", "fl_half", "fl_half2", true, 16, false},
    {"aluh", "fl_aluh", NULL, false, 1, false}, {"aluh", "fl_aluh", NULL, false, 4, false},
    {"aluf", "fl_aluf", NULL, false, 1, false}, {"aluf", "fl_aluf", NULL, false, 4, false},
    // 100 pieces of a hundredth of the screen each, one layer in all: the window server's many small draws
    {"sm", "fl_half", NULL, true, 100, true},   {"smsw", "fl_half", "fl_half2", true, 100, true},
};

static id<MTLRenderPipelineState> fillPipe(id<MTLDevice> device, id<MTLLibrary> lib, const char *fs, bool blend)
{
    static NSMutableDictionary *made;
    NSString *key = [NSString stringWithFormat:@"%s/%d", fs, blend];
    if (!made) made = [NSMutableDictionary new];
    if (made[key]) return made[key];
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:@"fl_vert"];
    d.fragmentFunction = [lib newFunctionWithName:@(fs)];
    MTLRenderPipelineColorAttachmentDescriptor *a = d.colorAttachments[0];
    a.pixelFormat = MTLPixelFormatBGRA8Unorm;
    a.blendingEnabled = blend;
    if (blend) {
        a.sourceRGBBlendFactor = a.sourceAlphaBlendFactor = MTLBlendFactorOne;
        a.destinationRGBBlendFactor = a.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    }
    NSError *error = nil;
    id<MTLRenderPipelineState> p = d.vertexFunction && d.fragmentFunction ? [device newRenderPipelineStateWithDescriptor:d error:&error] : nil;
    if (!p) report("FAIL fill pipeline %s code=%ld", fs, (long)error.code);
    else made[key] = p;
    return p;
}

static id<MTLTexture> fillTarget(id<MTLDevice> device, MTLStorageMode mode)
{
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:FillW height:FillH mipmapped:NO];
    t.storageMode = mode;
    t.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
    return [device newTextureWithDescriptor:t];
}

@protocol FillPerf
- (NSString *)arcturusPerf;
@end

static int runFill(id<MTLDevice> device, id<MTLCommandQueue> q, const char *variant)
{
    NSError *error = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:fillSource options:nil error:&error];
    if (!lib || !q) {
        report("FAIL fill library code=%ld", (long)error.code);
        return 1;
    }
    id<MTLTexture> rts[2] = {fillTarget(device, MTLStorageModePrivate), fillTarget(device, MTLStorageModeShared)};
    id<MTLTexture> source = fillTarget(device, MTLStorageModePrivate);
    if (!rts[0] || !rts[1] || !source) {
        report("FAIL fill targets");
        return 1;
    }
    unsigned good = 0, count = 0;
    // (the source drawn once, and both targets given a first content)
    for (unsigned t = 0; t < 3; ++t) @autoreleasepool {
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = t < 2 ? rts[t] : source;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        pass.colorAttachments[0].clearColor = MTLClearColorMake(0.1, 0.2, 0.3, 1);
        id<MTLCommandBuffer> cb = [q commandBuffer];
        [[cb renderCommandEncoderWithDescriptor:pass] endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
    }
    for (unsigned t = 0; t < 2; ++t) {
        for (unsigned j = 0; j < sizeof(fillCases) / sizeof(fillCases[0]); ++j) @autoreleasepool {
            const struct fillCase *c = &fillCases[j];
            // (one that begins with e: the fetch and two plain kinds, private target)
            if (variant[0] == 'e' && (t != 0 || (strcmp(c->name, "fe") && strcmp(c->name, "bl") && strcmp(c->name, "op")))) continue;
            // (one that begins with d: four layers of five kinds, once each, for metal_dump)
            if (variant[0] == 'd' && (t != 0 || c->layers != 4 || !strncmp(c->name, "alu", 3) || !strcmp(c->name, "opf"))) continue;
            // (one that begins with r: SP_FS_PREFETCH_CNTL forced, so nothing that prefetches a texture)
            if (variant[0] == 'r' && !strcmp(c->name, "tx")) continue;
            // (a variant whose name begins with q: a register tried, "bl" and "aluh" on the private target alone)
            if (variant[0] == 'q' && (t != 0 || (strcmp(c->name, "bl") && strcmp(c->name, "aluh")))) continue;
            id<MTLRenderPipelineState> a = fillPipe(device, lib, c->fs, c->blend), b = c->other ? fillPipe(device, lib, c->other, c->blend) : a;
            count++;
            if (!a || !b) continue;
            double best = 1e9;
            NSString *perf = nil;
            bool ran = true;
            for (unsigned k = 0; k < (variant[0] == 'd' ? 1u : FillTries) && ran; ++k) {
                MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
                pass.colorAttachments[0].texture = rts[t];
                pass.colorAttachments[0].loadAction = MTLLoadActionLoad;
                pass.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLCommandBuffer> cb = [q commandBuffer];
                id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
                const float s[4] = {0.10f, 0.20f, 0.15f, 0.25f};
                [enc setFragmentBytes:s length:sizeof(s) atIndex:0];
                [enc setFragmentTexture:source atIndex:0];
                for (unsigned i = 0; i < c->layers; ++i) {
                    const float x = (float)(i % 10), y = (float)(i / 10);
                    const float r[4] = {c->small ? x*0.2f - 1.f : -1.f, c->small ? y*0.2f - 1.f : -1.f, c->small ? 0.2f : 2.f, c->small ? 0.2f : 2.f};
                    if (i == 0 || a != b) [enc setRenderPipelineState:i & 1 ? b : a];
                    if (i == 0 || c->small) [enc setVertexBytes:r length:sizeof(r) atIndex:1];
                    [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                }
                [enc endEncoding];
                [cb commit];
                [cb waitUntilCompleted];
                ran = cb.status == MTLCommandBufferStatusCompleted && !cb.error;
                const double us = (cb.GPUEndTime - cb.GPUStartTime)*1e6;
                if (ran && us < best) {
                    best = us;
                    perf = [(id)cb respondsToSelector:@selector(arcturusPerf)] ? [(id<FillPerf>)cb arcturusPerf] : nil;
                }
            }
            if (!ran) {
                report("FAIL fill v=%s rt=%s case=%s/%u", variant, t ? "s" : "p", c->name, c->layers);
                continue;
            }
            good++;
            report("fill v=%s rt=%s case=%s/%u gpu=%.1f %s", variant, t ? "s" : "p", c->name, c->layers, best, perf ? perf.UTF8String : "-");
        }
    }
    report("%s done fill v=%s cases=%u/%u", good == count ? "PASS" : "FAIL", variant, good, count);
    return good == count ? 0 : 1;
}
