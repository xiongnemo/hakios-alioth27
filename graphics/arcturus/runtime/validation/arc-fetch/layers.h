// SPDX-License-Identifier: MIT
#pragma once
#include "layer_reference.h"

// Three input routes. Force real reads of every attachment. All reads in
// this probe are from initialized targets, including the first draw.
static NSString *const layerShader =
    @"fragment Triple arc_pack(half4 a [[color(0)]], half4 c [[color(2)]], float2 b [[color(1)]],"
    " float4 p [[position]], texture2d<float> tex [[texture(0)]]) {\n"
    " constexpr sampler s(coord::pixel, filter::linear, address::clamp_to_edge);\n"
    " float4 v=tex.sample(s,p.xy);\n"
    " return {half4(v),b.yx+float2(a.b,-c.r),half4(v+float4(c)+float4(0.f,b.x*.5f,0.f,b.y))}; }\n"
    "fragment Triple arc_bgra(half4 a [[color(0)]], half4 c [[color(2)]], float2 b [[color(1)]],"
    " float4 p [[position]], texture2d<float> tex [[texture(0)]]) {\n"
    " constexpr sampler s(coord::pixel, filter::linear, address::clamp_to_edge);\n"
    " float2 uv=float2(uint2(p.xy)&63u)+float2(.75f,1.25f);\n"
    " return {half4(tex.sample(s,uv)),b.yx+float2(a.b,-c.r),half4(float4(c)+float4(0.f,b.x*.5f,0.f,b.y))}; }\n"
    "fragment Triple arc_layers(half4 a [[color(0)]], half4 c [[color(2)]], float2 b [[color(1)]],"
    " float4 p [[position]], texture2d<float> mask [[texture(0)]],"
    " texture2d<float,access::read> packedTex [[texture(1)]], texture2d<float,access::read> relay [[texture(2)]],"
    " texture2d<float> tint [[texture(3)]]) {\n"
    " constexpr sampler s(coord::pixel, filter::linear, address::clamp_to_edge);\n"
    " uint2 i=uint2(p.xy)&63u; float2 delta=float2(.75f,1.25f);\n"
    " float4 m=mask.sample(s,float2(i)+delta);\n"
    " float4 t=round(tint.sample(s,float2(i&15u)+delta)*255.f);\n"
    " float alpha=round(m.a*255.f)/256.f;\n"
    " float4 src=float4((t.rgb/64.f-1.f)*alpha,alpha);\n"
    " float2 tags=round(float2(packedTex.read(i).a*3.f,relay.read(i).a*255.f));\n"
    " float4 extra=float4(alpha,b.r+tags.x/16.f,t.a/256.f,b.g+tags.y/256.f)+float4(m.rgb,0.f);\n"
    " return {half4(src+(1.f-alpha)*float4(a)),b+float2(alpha,-alpha),half4(float4(c)+extra)}; }\n";

static id<MTLTexture> layerTexture(id<MTLDevice> device, MTLPixelFormat format, unsigned n, BOOL render)
{
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:n height:n mipmapped:NO];
    d.storageMode = MTLStorageModeShared;
    d.usage = MTLTextureUsageShaderRead | (render ? MTLTextureUsageRenderTarget : 0);
    return [device newTextureWithDescriptor:d];
}

static BOOL layerInputs(id<MTLDevice> device)
{
    input[0] = layerTexture(device, MTLPixelFormatRGBA16Float, 130, NO);
    input[1] = layerTexture(device, MTLPixelFormatA8Unorm, 128, NO);
    input[3] = layerTexture(device, MTLPixelFormatBGRA8Unorm, 32, NO);
    if (!input[0] || !input[1] || !input[3]) return NO;
    static __fp16 hdr[130][130][4];
    static uint8_t mask[128][128], tint[32][32][4];
    for (unsigned y = 0; y < 130; ++y)
        for (unsigned x = 0; x < 130; ++x)
            for (unsigned c = 0; c < 4; ++c) hdr[y][x][c] = source16(x, y, c);
    for (unsigned y = 0; y < 128; ++y)
        for (unsigned x = 0; x < 128; ++x) mask[y][x] = mask8(x);
    for (unsigned y = 0; y < 32; ++y)
        for (unsigned x = 0; x < 32; ++x)
            for (unsigned c = 0; c < 4; ++c) tint[y][x][c] = tint8(x, y, c == 0 || c == 2 ? 2 - c : c);
    [input[0] replaceRegion:MTLRegionMake2D(0, 0, 130, 130) mipmapLevel:0 withBytes:hdr bytesPerRow:sizeof(hdr[0])];
    [input[1] replaceRegion:MTLRegionMake2D(0, 0, 128, 128) mipmapLevel:0 withBytes:mask bytesPerRow:sizeof(mask[0])];
    [input[3] replaceRegion:MTLRegionMake2D(0, 0, 32, 32) mipmapLevel:0 withBytes:tint bytesPerRow:sizeof(tint[0])];
    return YES;
}

static BOOL layerCheck(enum layer stage)
{
    static uint8_t bytes[130 * 130 * 8];
    unsigned bad[Targets] = {0};
    const unsigned n = side[stage];
    for (unsigned i = 0; i < Targets; ++i) {
        const MTLPixelFormat fmt = target[i].pixelFormat;
        const unsigned stride = fmt == MTLPixelFormatRGBA16Float || fmt == MTLPixelFormatRG32Float ? 8 : 4;
        memset(bytes, 0xee, sizeof(bytes));
        [target[i] getBytes:bytes bytesPerRow:n * stride fromRegion:MTLRegionMake2D(0, 0, n, n) mipmapLevel:0];
        for (unsigned y = 0; y < n; ++y) for (unsigned x = 0; x < n; ++x) {
            const struct pixel want = layerReference(stage, x, y);
            const uint8_t *p = bytes + (y * n + x) * stride;
            for (unsigned c = 0; c < (i == 1 ? 2u : 4u); ++c) {
                float got;
                if (fmt == MTLPixelFormatRGB10A2Unorm) {
                    uint32_t word;
                    memcpy(&word, p, 4);
                    got = (word >> (10 * c)) & (c == 3 ? 3u : 1023u);
                } else if (fmt == MTLPixelFormatBGRA8Unorm) {
                    got = p[c == 0 || c == 2 ? 2 - c : c];
                } else if (fmt == MTLPixelFormatRG32Float) {
                    memcpy(&got, p + 4 * c, 4);
                } else {
                    __fp16 h;
                    memcpy(&h, p + 2 * c, 2);
                    got = h;
                }
                const float expected = want.v[start[i] + c];
                if (isfinite(got) && got == expected) continue;
                if (bad[i]++ == 0) report("mismatch case=%s rt=%u xy=%u,%u ch=%u got=%.8g want=%.8g",
                                           layerNames[stage], i, x, y, c, got, expected);
                break;
            }
        }
    }
    BOOL ok = !bad[0] && !bad[1] && !bad[2];
    report("%s case=%s bad=%u,%u,%u pixels=%u", ok ? "PASS" : "FAIL", layerNames[stage], bad[0], bad[1], bad[2], n*n);
    return ok;
}

static int runLayers(id<MTLDevice> device, id<MTLCommandQueue> q)
{
    NSError *error = nil;
    MTLCompileOptions *opts = [MTLCompileOptions new];
    opts.languageVersion = MTLLanguageVersion2_4;
    id<MTLLibrary> lib = [device newLibraryWithSource:[shader stringByAppendingString:layerShader] options:opts error:&error];
    if (!q || !lib || !layerInputs(device)) {
        report("FAIL layers setup code=%ld %.96s", (long)error.code, error.localizedDescription.UTF8String ?: "");
        return 2;
    }
    report("PASS setup Adreno 650 Arcturus");
    unsigned good = 0;
    id<MTLTexture> packed = nil, previous = nil;
    id<MTLRenderPipelineState> pipeline = nil;
    for (enum layer stage = Pack10; stage < LayerTests; ++stage) {
        const BOOL over = stage >= MaskOver, bgra = stage == To8 || stage == Relay8;
        const unsigned n = side[stage];
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [lib newFunctionWithName:@"arc_vertex"];
        d.fragmentFunction = [lib newFunctionWithName:over ? @"arc_layers" : bgra ? @"arc_bgra" : @"arc_pack"];
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        for (unsigned i = 0; i < Targets; ++i) {
            MTLPixelFormat fmt = formats[i];
            if (stage == Pack10 && i == 0) fmt = MTLPixelFormatRGB10A2Unorm;
            if (bgra && i != 1) fmt = MTLPixelFormatBGRA8Unorm;
            target[i] = layerTexture(device, fmt, n, YES);
            if (!target[i]) {
                report("FAIL texture case=%s rt=%u", layerNames[stage], i);
                return 2;
            }
            d.colorAttachments[i].pixelFormat = fmt;
            d.colorAttachments[i].writeMask = i == 1 ? MTLColorWriteMaskRed | MTLColorWriteMaskGreen : MTLColorWriteMaskAll;
            MTLRenderPassColorAttachmentDescriptor *a = pass.colorAttachments[i];
            a.texture = target[i];
            a.storeAction = MTLStoreActionStore;
            a.loadAction = MTLLoadActionClear;
            const float *v = (over ? overClear.v : packedClear.v) + start[i];
            a.clearColor = MTLClearColorMake(v[0], v[1], i == 1 ? 0 : v[2], i == 1 ? 1 : v[3]);
        }
        if (stage != Relay8 && stage != TwiceOver)
            pipeline = d.vertexFunction && d.fragmentFunction ? [device newRenderPipelineStateWithDescriptor:d error:&error] : nil;
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
        if (!pipeline || !enc) {
            report("FAIL encoder case=%s code=%ld %.96s", layerNames[stage], (long)error.code, error.localizedDescription.UTF8String ?: "");
            return 2;
        }
        [enc setRenderPipelineState:pipeline];
        [enc setFragmentTexture:over ? input[1] : stage == Pack10 ? input[0] : previous atIndex:0];
        if (over) {
            [enc setFragmentTexture:packed atIndex:1];
            [enc setFragmentTexture:previous atIndex:2];
            [enc setFragmentTexture:input[3] atIndex:3];
        }
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        if (stage == TwiceOver) {
            [enc setScissorRect:(MTLScissorRect){second.x, second.y, second.w, second.h}];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        }
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
            report("FAIL case=%s status=%lu code=%ld", layerNames[stage], (unsigned long)cb.status, (long)cb.error.code);
            return 2;
        }
        if (layerCheck(stage)) ++good;
        if (stage == Pack10) packed = target[0];
        if (!over) previous = target[0];
    }
    report("%s done cases=%u/%u", good == LayerTests ? "PASS" : "FAIL", good, LayerTests);
    return good == LayerTests ? 0 : 1;
}
