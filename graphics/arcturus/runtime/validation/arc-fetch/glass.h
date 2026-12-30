// SPDX-License-Identifier: MIT
// Only --fill glass. Two independent button-sized workloads, each changing
// one thing. Keep the mask, derivative inputs and sample coordinates in float.
#include "glass_reference.h"

static NSString *const glassSource =
    @"template<typename C> static float4 gl_edge(float2 p) {\n"
    " float2 u = p - 160.f, q = max(abs(u) - 32.f, float2(0.f));\n"
    " float d = dot(q,q) - 12544.f;\n"
    " float i = d + 1200.f + 6.f*u.x, j = d + 2200.f - 8.f*u.y, k = d + 3200.f - 9.f*u.x + 4.f*u.y;\n"
    " float4 w = max(float4(fwidth(d),fwidth(i),fwidth(j),fwidth(k)), float4(1.f));\n"
    " float a = saturate(.5f - d/w.x);\n"
    " float3 bands = saturate(1.f - abs(float3(i,j,k)/w.yzw)*float3(.5f,.25f,.125f));\n"
    " if (a == 0.f) discard_fragment();\n"
    " C light = C(bands)*C(float3(.25f,.125f,.0625f));\n"
    " C tint = C(float3(.125f,.25f,.375f)) + (light.x + light.y + light.z);\n"
    " return float4(float3(tint)*a, a); }\n"
    "fragment float4 gl_edge_ref(V in [[stage_in]]) { return gl_edge<float3>(in.p.xy); }\n"
    "fragment float4 gl_edge_half(V in [[stage_in]]) { return gl_edge<half3>(in.p.xy); }\n"
    "static float4 gl_lens(float2 p, texture2d<float> t, bool cut) {\n"
    " constexpr sampler s(filter::linear, address::clamp_to_edge);\n"
    " float4 m = t.sample(s, (p+.25f)/320.f, level(0.f));\n"
    " if (cut && m.a == 0.f) return float4(0.f);\n"
    " float2 u = p/160.f - 1.f; float r2 = dot(u,u);\n"
    " float3 l = t.sample(s, (p-u*(2.5f+8.f*r2))/320.f, level(0.f)).rgb;\n"
    " float glow = saturate(1.f - abs(r2-.72f)*8.f)*(.15f-.06f*(u.x+u.y));\n"
    " return float4((.25f*m.rgb + .5f*l + glow)*m.a, m.a); }\n"
    "fragment float4 gl_lens_ref(V in [[stage_in]], texture2d<float> t [[texture(0)]]) { return gl_lens(in.p.xy,t,false); }\n"
    "fragment float4 gl_lens_cut(V in [[stage_in]], texture2d<float> t [[texture(0)]]) { return gl_lens(in.p.xy,t,true); }\n";

static BOOL glassCheck(const char *name, const char *reference, const uint8_t *got, const uint8_t *expected, unsigned *worst)
{
    const struct glassDiff diff = glassCompare(got, expected);
    if (diff.worst > *worst) *worst = diff.worst;
    if (!diff.bad) return YES;
    const unsigned i = diff.first;
    report("FAIL glass case=%s ref=%s bad=%u max=%u first=%u,%u,%c got=%u want=%u",
           name, reference, diff.bad, diff.worst, i/4%GlassSide, i/4/GlassSide, "BGRA"[i%4], got[i], expected[i]);
    return NO;
}

static BOOL glassPair(id<MTLDevice> device, id<MTLCommandQueue> q, id<MTLLibrary> lib, enum glassKind kind)
{
    const char *names[2] = {kind == GlassEdge ? "gl_edge_ref" : "gl_lens_ref",
                            kind == GlassEdge ? "gl_edge_half" : "gl_lens_cut"};
    id<MTLRenderPipelineState> pipes[2] = {fillPipe(device, lib, names[0], false), fillPipe(device, lib, names[1], false)};
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
        width:GlassSide height:GlassSide mipmapped:NO];
    t.storageMode = MTLStorageModeShared;
    t.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> dst = [device newTextureWithDescriptor:t];
    t.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> src = kind == GlassLens ? [device newTextureWithDescriptor:t] : nil;
    NSMutableData *image = [NSMutableData dataWithLength:GlassBytes];
    NSMutableData *expected = [NSMutableData dataWithLength:GlassBytes];
    NSMutableData *base = [NSMutableData dataWithLength:GlassBytes];
    if (!pipes[0] || !pipes[1] || !dst || (!src && kind == GlassLens) || !image || !expected || !base) {
        report("FAIL glass setup case=%s", names[0]);
        return NO;
    }
    const MTLRegion region = MTLRegionMake2D(0, 0, GlassSide, GlassSide);
    if (src) {
        glassBackdrop(image.mutableBytes);
        [src replaceRegion:region mipmapLevel:0 withBytes:image.bytes bytesPerRow:GlassSide*4];
    }
    unsigned zero = 0, partial = 0;
    uint8_t *pixels = expected.mutableBytes;
    const uint8_t *backdrop = image.bytes;
    for (unsigned y = 0; y < GlassSide; ++y) for (unsigned x = 0; x < GlassSide; ++x) {
        uint8_t *p = pixels + 4*(y*GlassSide + x);
        const double a = src ? glassLensPixel(backdrop, x, y, p) : glassEdgePixel(x, y, p);
        zero += a == 0.;
        partial += a > 0. && a < 1.;
    }
    report("glass reference case=%s pixels=%u zero=%u partial=%u", names[0], GlassPixels, zero, partial);
    if (!zero || !partial || zero+partial >= GlassPixels) {
        report("FAIL glass coverage");
        return NO;
    }

    // Warm each pipeline and save this GPU's float result. Alternate AB/BA.
    // One full quad per command. Readback and checking are outside its counters.
    enum { Rounds = 6 };
    struct glassTime sum[2] = {};
    unsigned cpuMax[2] = {}, gpuMax[2] = {};
    bool valid = true;
    for (unsigned round = 0; round <= Rounds; ++round) for (unsigned order = 0; order < 2; ++order) @autoreleasepool {
        const unsigned i = order ^ (round & 1u);
        // Poison both the target and the readback. A skipped command or
        // stale copy must not compare equal to the preceding float result.
        memset(image.mutableBytes, 0xa5, GlassBytes);
        [dst replaceRegion:region mipmapLevel:0 withBytes:image.bytes bytesPerRow:GlassSide*4];
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = dst;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        pass.colorAttachments[0].clearColor = MTLClearColorMake(1, 0, 1, 1);
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
        const float rect[4] = {-1.f, -1.f, 2.f, 2.f};
        [enc setRenderPipelineState:pipes[i]];
        [enc setVertexBytes:rect length:sizeof(rect) atIndex:1];
        if (src) [enc setFragmentTexture:src atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (!enc || cb.status != MTLCommandBufferStatusCompleted || cb.error) {
            report("FAIL glass execution case=%s round=%u code=%ld", names[i], round, (long)cb.error.code);
            return NO;
        }
        [dst getBytes:image.mutableBytes bytesPerRow:GlassSide*4 fromRegion:region mipmapLevel:0];
        if (!glassCheck(names[i], "cpu", image.bytes, expected.bytes, &cpuMax[i])) return NO;
        if (!round && !i) memcpy(base.mutableBytes, image.bytes, GlassBytes);
        else if (!glassCheck(names[i], "gpu", image.bytes, base.bytes, &gpuMax[i])) return NO;
        if (!round) continue;
        NSString *perf = [(id)cb respondsToSelector:@selector(arcturusPerf)] ? [(id<FillPerf>)cb arcturusPerf] : nil;
        struct glassTime sample;
        if (!glassReadTime(perf.UTF8String, &sample)) {
            report("FAIL glass counters case=%s round=%u %.90s", names[i], round, perf ? perf.UTF8String : "need metal_perfctr=ArcFetch");
            valid = false;
            continue;
        }
        sum[i].us += sample.us;
        sum[i].cycles += sample.cycles;
        report("glass case=%s round=%u us=%.2f cyc=%llu", names[i], round, sample.us, (unsigned long long)sample.cycles);
    }
    for (unsigned i = 0; i < 2; ++i) {
        report("glass pixels case=%s cpu_max=%u gpu_max=%u bad=0", names[i], cpuMax[i], gpuMax[i]);
        if (valid) report("glass total case=%s rounds=%u pixels=%u us=%.2f cyc=%llu cyc_px=%.6f",
            names[i], Rounds, Rounds*GlassPixels, sum[i].us, (unsigned long long)sum[i].cycles,
            (double)sum[i].cycles/(Rounds*GlassPixels));
    }
    return valid;
}

static int runGlass(id<MTLDevice> device, id<MTLCommandQueue> q)
{
    NSError *error = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:[fillSource stringByAppendingString:glassSource] options:nil error:&error];
    if (!q || !lib) {
        report("FAIL glass library code=%ld %.140s", (long)error.code, error ? error.localizedDescription.UTF8String : "-");
        return 1;
    }
    BOOL edge = glassPair(device, q, lib, GlassEdge);
    BOOL lens = glassPair(device, q, lib, GlassLens);
    report("%s done fill v=glass pairs=%u/2", edge && lens ? "PASS" : "FAIL", (unsigned)(edge + lens));
    return edge && lens ? 0 : 1;
}
