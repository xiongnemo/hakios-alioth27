// SPDX-License-Identifier: MIT
#include "winding_reference.h"

// The vertex function takes its numbers as RenderBox's path fill does: a 16-bit vertex id whose low two bits are the
// corner (0 the centre) and the rest the segment, 21 segments an instance, through one 16-bit index buffer.
static NSString *const windingShader =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct Seg { float2 a, b; };\n"
    "struct V { float4 pos [[position, invariant]]; float4 tint [[center_no_perspective]]; };\n"
    "vertex V arc_wind_v(ushort vid [[vertex_id]], uint iid [[instance_id]], constant float4 &g [[buffer(0)]],\n"
    "    device const Seg *s [[buffer(1)]]) {\n"
    "  uint n = iid * 21u + uint(vid >> 2); ushort k = vid & 3; V v;\n"
    "  float2 p = g.xy; bool ok = true;\n"
    "  if (k != 0) { ok = n < uint(g.z); if (ok) p = k == 1 ? s[n].a : s[n].b; }\n"
    "  v.pos = ok ? float4(p.x / 128.f - 1.f, 1.f - p.y / 128.f, 0.f, 1.f) : float4(-2.f,-2.f,0.f,1.f);\n"
    "  v.tint = float4(1.f,2.f,3.f,4.f); return v;\n"
    "}\n"
    "fragment float2 arc_wind_rg(bool front [[front_facing]], float2 b [[color(0)]]) {\n"
    "  return b + float2(front ? 1.f : 0.f, front ? 1.f : -1.f);\n"
    "}\n"
    "struct T { half4 a [[color(0)]]; float2 b [[color(1)]]; half4 c [[color(2)]]; };\n"
    "fragment T arc_wind_mrt(V in [[stage_in]], half4 a [[color(0)]], half4 c [[color(2)]], float2 b [[color(1)]],\n"
    "    bool front [[front_facing]]) {\n"
    "  float d = front ? 1.f : -1.f; T t;\n"
    "  t.a = a + half4(half(front), half(d), half(in.tint.x), half(d)); t.b = b + float2(front ? 1.f : 0.f, d);\n"
    "  t.c = c + half4(half(front), half(d), half(in.tint.x), half(d)); return t;\n"
    "}\n";

// The two outside attachments count in units of 1/255. The float
// attachment remains an independent signed winding reference.
static NSString *const windingBytes =
    @"fragment T arc_wind_u8(V in [[stage_in]], half4 a [[color(0)]], half4 c [[color(2)]], float2 b [[color(1)]],\n"
    "    bool front [[front_facing]]) {\n"
    "  T t; half4 add = half4(half(front), half(!front), half(in.tint.x), half(2.f)) * half(1.f/255.f);\n"
    "  t.a = a + add; t.c = c + add; t.b = b + float2(front ? 1.f : 0.f, front ? 1.f : -1.f); return t;\n"
    "}\n";

// Four ways to initialise a mixed-precision tile, using the original fan and
// shader. The integer tags and the largest possible sums fit half exactly.
#include "winding_init.h"

static bool windingIsByte(id<MTLTexture> texture)
{
    return texture.pixelFormat == MTLPixelFormatRGBA8Unorm || texture.pixelFormat == MTLPixelFormatBGRA8Unorm;
}

static void windingFill(id<MTLTexture> texture, unsigned slot, unsigned tag)
{
    static unsigned char pixels[WindingPixels * 8];
    float pair[2] = {tag, tag};
    __fp16 quad[4] = {tag, tag, tag, tag};
    const void *pixel = slot == 1 ? (const void *)pair : (const void *)quad;
    unsigned stride = windingIsByte(texture) ? 4 : 8;
    if (stride == 4) memset(pixels, tag, 4 * WindingPixels);
    else for (unsigned i = 0; i < WindingPixels; ++i) memcpy(pixels + 8 * i, pixel, 8);
    [texture replaceRegion:MTLRegionMake2D(0, 0, WindingSide, WindingSide) mipmapLevel:0
                withBytes:pixels bytesPerRow:WindingSide * stride];
}

static unsigned windingCheck(id<MTLTexture> t, unsigned slot, const char *label, const struct winding_segment *s, BOOL cw, unsigned *closeOut, int trial)
{
    static unsigned char data[WindingSide * WindingSide * 8];
    const bool bytes = windingIsByte(t);
    const unsigned stride = bytes ? 4 : 8;
    memset(data, 0xee, sizeof(data));
    [t getBytes:data bytesPerRow:WindingSide * stride fromRegion:MTLRegionMake2D(0, 0, WindingSide, WindingSide) mipmapLevel:0];
    static float previous[3][WindingPixels][4];
    unsigned bad = 0, faces = 0, count = 0, close = 0, old = 0, nonfinite = 0;
    const unsigned tag = trial < 0 ? 0u : windingTag(trial, slot) / (bytes ? 16 : 1);
    for (unsigned y = 0; y < WindingSide; ++y) {
        for (unsigned x = 0; x < WindingSide; ++x) {
            const struct winding_result want = windingExpected(s, WindingSegments, x, y, cw);
            const unsigned char *raw = data + stride * (WindingSide * y + x);
            float v[4] = {0};
            if (want.close) { ++close; continue; }
            if (slot == 1) {
                memcpy(v, raw, 8);
            } else if (bytes) {
                windingReadBytes(v, raw, t.pixelFormat == MTLPixelFormatBGRA8Unorm);
            } else {
                __fp16 half[4];
                memcpy(half, raw, 8);
                for (unsigned c = 0; c < 4; ++c) v[c] = half[c];
            }
            const int total = 2 * want.fronts - want.winding;   /* triangles over the pixel */
            if (trial >= 0) {
                float *prior = previous[slot][WindingSide * y + x];
                enum winding_match match = bytes ? windingMatchFormat(v, prior, slot, tag, want, trial != 0, true)
                                                 : windingMatch(v, prior, slot, tag, want, trial != 0);
                memcpy(prior, v, sizeof(v));
                if (match == WindingGood) continue;
                if (match == WindingPrior) ++old;
                if (match == WindingNonfinite) ++nonfinite;
                if (!bad++) {
                    uint16_t bits[4] = {0};
                    if (bytes) {
                        for (unsigned j = 0; j < 4; ++j) bits[j] = (uint16_t)v[j];
                    } else memcpy(bits, raw, 8);
                    report("wind-sample i=%d slot=%u xy=%u,%u bits=%04x.%04x.%04x.%04x tag=%u f=%d w=%d n=%d",
                           trial, slot, x, y, bits[0], bits[1], bits[2], bits[3], tag, want.fronts, want.winding, total);
                }
                continue;
            }
            if (v[0] == want.fronts && v[1] == want.winding && (slot == 1 || (v[2] == total && v[3] == want.winding))) continue;
            if (bad++ == 0)
                report("mismatch %s slot=%u xy=%u,%u got=%.7g,%.7g,%.7g,%.7g expect fronts=%d winding=%d of %d", label, slot, x, y,
                       v[0], v[1], v[2], v[3], want.fronts, want.winding, total);
            if (2 * v[0] - v[1] == total) ++faces;
            else ++count;
        }
    }
    if (trial >= 0 && bad)
        report("wind-error i=%d slot=%u bad=%u prior=%u nonfinite=%u other=%u", trial, slot, bad, old, nonfinite, bad - old - nonfinite);
    else if (bad) report("mismatch %s slot=%u bad=%u wrong-face=%u wrong-count=%u", label, slot, bad, faces, count);
    *closeOut = close;
    return bad;
}

static int runWinding(id<MTLDevice> device, id<MTLCommandQueue> queue, BOOL init, BOOL unorm)
{
    MTLCompileOptions *opts = [MTLCompileOptions new];
    opts.languageVersion = MTLLanguageVersion2_4;
    NSError *error = nil;
    NSString *source = unorm ? [windingShader stringByAppendingString:windingBytes] : windingShader;
    id<MTLLibrary> lib = [device newLibraryWithSource:source options:opts error:&error];
    uint16_t index[3 * WindingPerInstance];
    for (unsigned i = 0; i < 3 * WindingPerInstance; ++i) index[i] = (uint16_t)(4 * (i / 3) + i % 3);
    id<MTLBuffer> indices = [device newBufferWithBytes:index length:sizeof(index) options:MTLResourceStorageModeShared];
    const float globals[4] = {windingCentre[0], windingCentre[1], WindingSegments, 0};
    if (!queue || !lib || !indices) {
        report("FAIL winding setup code=%ld", (long)error.code);
        return 1;
    }
    report("PASS setup Adreno 650 Arcturus");
    unsigned good = 0;
    for (unsigned layout = init ? 1 : 0; layout < 2; ++layout) {
        const unsigned count = layout ? 3 : 1, offset = layout ? 0 : 1;
        MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
        p.vertexFunction = [lib newFunctionWithName:@"arc_wind_v"];
        p.fragmentFunction = [lib newFunctionWithName:unorm ? @"arc_wind_u8" : layout ? @"arc_wind_mrt" : @"arc_wind_rg"];
        if (!p.vertexFunction || !p.fragmentFunction) { report("FAIL winding entries"); return 1; }
        for (unsigned i = 0; i < count; ++i) {
            const unsigned slot = i + offset;
            MTLPixelFormat fmt = formats[slot];
            if (unorm && slot == 0) fmt = MTLPixelFormatRGBA8Unorm;
            if (unorm && slot == 2) fmt = MTLPixelFormatBGRA8Unorm;
            p.colorAttachments[i].pixelFormat = fmt;
            p.colorAttachments[i].writeMask = slot == 1 ? MTLColorWriteMaskRed | MTLColorWriteMaskGreen : MTLColorWriteMaskAll;
            MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt
                width:WindingSide height:WindingSide mipmapped:NO];
            d.storageMode = MTLStorageModeShared;
            d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
            target[i] = [device newTextureWithDescriptor:d];
            if (!target[i]) { report("FAIL winding target %u", i); return 1; }
        }
        error = nil;
        id<MTLRenderPipelineState> ps = [device newRenderPipelineStateWithDescriptor:p error:&error];
        if (!ps) { report("FAIL winding pipeline %u code=%ld", layout, (long)error.code); continue; }
        for (unsigned step = 0; step < (init ? WindingTrials : 4); ++step) {
            @autoreleasepool {
                const unsigned way = step % 4;
                const BOOL load = init && windingLoad(step);
                const BOOL reverse = (way & 1) != 0, cw = (way & 2) == 0;
                char label[64];
                snprintf(label, sizeof(label), "winding-%s-%s-%s", layout ? "mrt" : "rg", reverse ? "turned" : "plain", cw ? "cw" : "ccw");
                if (init) snprintf(label, sizeof(label), "init-%02u-%s-%s", step, load ? "load" : "clear",
                                   windingTag(step, 0) ? "tag" : "zero");
                struct winding_segment s[WindingSegments];
                windingShape(s, reverse);
                id<MTLBuffer> segments = [device newBufferWithBytes:s length:sizeof(s) options:MTLResourceStorageModeShared];
                MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
                for (unsigned i = 0; i < count; ++i) {
                    MTLRenderPassColorAttachmentDescriptor *a = pass.colorAttachments[i];
                    a.texture = target[i];
                    unsigned tag = init ? windingTag(step, i) : 0;
                    if (unorm && i != 1) tag /= 16;
                    const double value = unorm && i != 1 ? tag / 255.0 : tag;
                    if (load) windingFill(target[i], i, tag);
                    a.loadAction = load ? MTLLoadActionLoad : MTLLoadActionClear;
                    a.clearColor = MTLClearColorMake(value, value, value, value);
                    a.storeAction = MTLStoreActionStore;
                }
                id<MTLCommandBuffer> cb = [queue commandBuffer];
                id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
                if (!segments || !cb || !enc) { report("FAIL %s encoder", label); return 1; }
                [enc setRenderPipelineState:ps];
                if (!cw) [enc setFrontFacingWinding:MTLWindingCounterClockwise];   /* (clockwise is the encoder's own default) */
                [enc setVertexBytes:globals length:sizeof(globals) atIndex:0];
                [enc setVertexBuffer:segments offset:0 atIndex:1];
                [enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:3 * WindingPerInstance indexType:MTLIndexTypeUInt16
                    indexBuffer:indices indexBufferOffset:0
                    instanceCount:(WindingSegments + WindingPerInstance - 1) / WindingPerInstance];
                [enc endEncoding];
                [cb commit];
                [cb waitUntilCompleted];
                if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
                    report("FAIL case=%s status=%lu code=%ld", label, (unsigned long)cb.status, (long)cb.error.code);
                    continue;
                }
                unsigned bad[3] = {0}, close = 0;
                for (unsigned i = 0; i < count; ++i) bad[i] = windingCheck(target[i], i + offset, label, s, cw, &close, init ? (int)step : -1);
                const BOOL ok = !bad[0] && !bad[1] && !bad[2];
                report("%s case=%s bad=%u,%u,%u pixels=%u", ok ? "PASS" : "FAIL", label, bad[0], bad[1], bad[2],
                       WindingSide * WindingSide - close);
                good += ok;
            }
        }
    }
    const unsigned cases = init ? WindingTrials : 8;
    report("%s done cases=%u/%u", good == cases ? "PASS" : "FAIL", good, cases);
    return good == cases ? 0 : 1;
}
