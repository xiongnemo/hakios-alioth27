// SPDX-License-Identifier: MIT
// An absolute pixel tag catches bad tile origins. Alpha checks fractional
// position before the resolve, so opposite sample errors cannot cancel.
static NSString *const xySource =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct XYV { float4 p [[position]]; float2 pixel [[center_no_perspective]]; };\n"
    "inline float4 xy_clip(float2 q) { return float4(q*2.f-1.f,.5f,1.f)*(1.f+q.x); }\n"
    "vertex float4 xy_v(uint i [[vertex_id]]) { return xy_clip(float2(i&1u,i>>1u)); }\n"
    "vertex XYV xy_w(uint i [[vertex_id]]) {\n"
    "  float2 q = float2(i&1u, i>>1u);\n"
    "  return {xy_clip(q), float2(q.x,1.f-q.y)*float2(1024.f,384.f)};\n"
    "}\n"
    "inline bool xy_near(float2 a, float2 b) { return all(abs(a-b) < float2(.03125f)); }\n"
    "inline float4 xy_tag(float2 p, bool ok) {\n"
    "  uint2 xy = uint2(p);\n"
    "  uint hi = 128u + (xy.x>>8u) + ((xy.y>>8u)<<2u);\n"
    "  return float4(float(xy.x&255u),float(xy.y&255u),float(hi),ok?255.f:0.f)/255.f;\n"
    "}\n"
    "fragment float4 xy_center(float4 p [[position]]) {\n"
    "  return xy_tag(p.xy, xy_near(fract(p.xy),float2(.5f)));\n"
    "}\n"
    "fragment float4 xy_linear(XYV v [[stage_in]]) {\n"
    "  return xy_tag(v.p.xy, xy_near(v.pixel,v.p.xy) && xy_near(fract(v.p.xy),float2(.5f)));\n"
    "}\n"
    "fragment float4 xy_sample(float4 p [[position]], uint sid [[sample_id]]) {\n"
    "  return xy_tag(p.xy, xy_near(fract(p.xy),get_sample_position(sid)));\n"
    "}\n"
    "fragment float4 xy_z(float4 p [[position]], uint sid [[sample_id]]) {\n"
    "  return xy_tag(p.xy, abs(p.z-.5f)<.03125f && xy_near(fract(p.xy),get_sample_position(sid)));\n"
    "}\n";

static BOOL xyCheck(id<MTLDevice> d, id<MTLCommandQueue> q, id<MTLLibrary> lib, unsigned n, const char *fs)
{
    enum { W = 1024, H = 384 };
    const MTLPixelFormat fmt = MTLPixelFormatRGBA8Unorm;
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt width:W height:H mipmapped:NO];
    t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    t.storageMode = MTLStorageModeShared;
    id<MTLTexture> out = [d newTextureWithDescriptor:t];
    if (!out) return NO;
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    MTLRenderPassColorAttachmentDescriptor *color = pass.colorAttachments[0];
    color.loadAction = MTLLoadActionClear;
    color.clearColor = MTLClearColorMake(0,0,0,0);
    color.texture = out;
    color.storeAction = MTLStoreActionStore;
    if (n > 1) {
        t.textureType = MTLTextureType2DMultisample;
        t.storageMode = MTLStorageModePrivate;
        t.sampleCount = n;
        color.texture = [d newTextureWithDescriptor:t];
        if (!color.texture) return NO;
        color.resolveTexture = out;
        color.storeAction = MTLStoreActionMultisampleResolve;
    }
    MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
    p.rasterSampleCount = n;
    p.colorAttachments[0].pixelFormat = fmt;
    p.vertexFunction = [lib newFunctionWithName:strcmp(fs, "xy_linear") == 0 ? @"xy_w" : @"xy_v"];
    p.fragmentFunction = [lib newFunctionWithName:[NSString stringWithUTF8String:fs]];
    if (!p.vertexFunction || !p.fragmentFunction) return NO;
    NSError *err = nil;
    id<MTLRenderPipelineState> pipeline = [d newRenderPipelineStateWithDescriptor:p error:&err];
    if (!pipeline) {
        report("FAIL xy pipeline=%ld", (long)err.code);
        return NO;
    }
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
    if (!enc) return NO;
    [enc setRenderPipelineState:pipeline];
    [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
        report("FAIL xy status=%lu code=%ld", (unsigned long)cb.status, (long)cb.error.code);
        return NO;
    }
    NSMutableData *buf = [NSMutableData dataWithLength:W * H * 4];
    if (!buf) return NO;
    [out getBytes:buf.mutableBytes bytesPerRow:W*4 fromRegion:MTLRegionMake2D(0,0,W,H) mipmapLevel:0];
    const uint8_t *b = buf.bytes;
    unsigned tagBad = 0, fractionBad = 0;
    for (unsigned y = 0; y < H; y++) for (unsigned x = 0; x < W; x++, b += 4) {
        BOOL wrong = b[0] != (x & 255u) || b[1] != (y & 255u) || b[2] != 128u + x/256u + 4u*(y/256u);
        if ((wrong || b[3] != 255) && !tagBad && !fractionBad)
            report("xy first fs=%s samples=%u xy=%u,%u got=%02x%02x%02x%02x", fs, n, x, y, b[0], b[1], b[2], b[3]);
        if (wrong) ++tagBad;
        if (b[3] != 255) ++fractionBad;
    }
    report("xy fs=%s samples=%u pixels=%u tag_bad=%u fraction_bad=%u", fs, n, W*H, tagBad, fractionBad);
    return !tagBad && !fractionBad;
}

static int runXYCheck(id<MTLDevice> d, id<MTLCommandQueue> q)
{
    MTLCompileOptions *opts = [MTLCompileOptions new];
    opts.languageVersion = MTLLanguageVersion2_4;
    NSError *err = nil;
    id<MTLLibrary> lib = [d newLibraryWithSource:xySource options:opts error:&err];
    if (!lib || !q) {
        report("FAIL xy setup=%ld", (long)err.code);
        return 1;
    }
    static const char *const cases[] = {"xy_center", "xy_linear", "xy_sample", "xy_z"};
    unsigned passed = 0;
    for (unsigned n = 1; n <= 4; n *= 2) for (unsigned k = 0; k < (n == 1 ? 2u : 4u); ++k) {
        @autoreleasepool {
            if (xyCheck(d, q, lib, n, cases[k])) ++passed;
            else report("FAIL xy fs=%s samples=%u", cases[k], n);
        }
    }
    report("%s xy cases=%u/10", passed == 10 ? "PASS" : "FAIL", passed);
    return passed == 10 ? 0 : 1;
}
