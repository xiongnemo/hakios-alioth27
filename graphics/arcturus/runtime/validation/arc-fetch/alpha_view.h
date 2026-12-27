// SPDX-License-Identifier: MIT
#pragma once
#include "alpha_reference.h"

// One pass writes an odd-width R8 target. The next pass reads an A8 view
// of it before the CPU touches those bytes. Repeat with independent A8
// storage and with the original R8 descriptor as controls.
static NSString *const maskShader =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "vertex float4 av_vertex(uint i [[vertex_id]]) {\n"
    "  return float4(float2((i << 1) & 2u, i & 2u) * 2.f - 1.f, 0.f, 1.f); }\n"
    "fragment float4 av_write(float4 p [[position]]) {\n"
    "  uint v = (37u*uint(p.x) + 73u*uint(p.y) + 11u) & 255u;\n"
    "  return float4(float(v)/255.f, 0.f, 0.f, 1.f); }\n"
    "struct Results { float4 raw [[color(0)]]; float4 filtered [[color(1)]]; float4 src [[color(2)]]; };\n"
    "fragment Results av_read(float4 p [[position]], texture2d<float,access::read> raw [[texture(0)]],\n"
    "    texture2d<float> filtered [[texture(1)]]) {\n"
    "  constexpr sampler s(coord::pixel, filter::linear, address::clamp_to_edge);\n"
    "  float4 v = filtered.sample(s,p.xy);\n"
    "  return {raw.read(uint2(p.xy)),v,float4(v.a,0.f,v.a,v.a)}; }\n";

static id<MTLTexture> maskOutputs[MaskPlanes];

static id<MTLTexture> maskTexture(id<MTLDevice> device, MTLPixelFormat format, MTLTextureUsage usage)
{
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
        width:MaskWidth height:MaskHeight mipmapped:NO];
    d.storageMode = MTLStorageModeShared;
    d.usage = usage;
    return [device newTextureWithDescriptor:d];
}

static id<MTLRenderPipelineState> maskPipeline(id<MTLDevice> device, id<MTLLibrary> lib, BOOL write)
{
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:@"av_vertex"];
    d.fragmentFunction = [lib newFunctionWithName:write ? @"av_write" : @"av_read"];
    if (!d.vertexFunction || !d.fragmentFunction) return nil;
    if (write) {
        d.colorAttachments[0].pixelFormat = MTLPixelFormatR8Unorm;
        d.colorAttachments[0].writeMask = MTLColorWriteMaskRed;
    } else {
        for (unsigned i = 0; i < MaskPlanes; ++i) d.colorAttachments[i].pixelFormat = MTLPixelFormatRGBA8Unorm;
        MTLRenderPipelineColorAttachmentDescriptor *over = d.colorAttachments[MaskOverGreen];
        over.blendingEnabled = YES;
        over.rgbBlendOperation = over.alphaBlendOperation = MTLBlendOperationAdd;
        over.sourceRGBBlendFactor = over.sourceAlphaBlendFactor = MTLBlendFactorOne;
        over.destinationRGBBlendFactor = over.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    }
    NSError *error = nil;
    id<MTLRenderPipelineState> pipeline = [device newRenderPipelineStateWithDescriptor:d error:&error];
    if (!pipeline) report("FAIL pipeline=%s code=%ld %.96s", write ? "av_write" : "av_read",
                          (long)error.code, error.localizedDescription.UTF8String ?: "");
    return pipeline;
}

static BOOL maskDraw(id<MTLCommandBuffer> cb, id<MTLRenderPipelineState> pipeline,
                     id<MTLTexture> writeTarget, id<MTLTexture> source)
{
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    for (unsigned i = 0; i < (writeTarget ? 1u : MaskPlanes); ++i) {
        MTLRenderPassColorAttachmentDescriptor *a = pass.colorAttachments[i];
        a.texture = writeTarget ?: maskOutputs[i];
        a.storeAction = MTLStoreActionStore;
        a.loadAction = MTLLoadActionClear;
        a.clearColor = MTLClearColorMake(0, 1, 0, 1);
    }
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
    if (!enc) return NO;
    [enc setRenderPipelineState:pipeline];
    if (source) {
        [enc setFragmentTexture:source atIndex:0];
        [enc setFragmentTexture:source atIndex:1];
    }
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    return YES;
}

static BOOL maskCheck(const char *name, id<MTLTexture> written, BOOL alphaOnly)
{
    static uint8_t bytes[MaskPixels * 4];
    const unsigned n = written ? 1 : MaskPlanes, channels = written ? 1 : 4;
    unsigned bad[MaskPlanes] = {0};
    for (unsigned i = 0; i < n; ++i) {
        id<MTLTexture> out = written ?: maskOutputs[i];
        memset(bytes, 0xee, sizeof(bytes));
        [out getBytes:bytes bytesPerRow:MaskWidth * channels fromRegion:MTLRegionMake2D(0, 0, MaskWidth, MaskHeight) mipmapLevel:0];
        for (unsigned y = 0; y < MaskHeight; ++y) for (unsigned x = 0; x < MaskWidth; ++x) {
            uint8_t want[4];
            maskExpected(maskCode(x, y), alphaOnly, (enum maskPlane)i, want);
            const uint8_t *got = bytes + (y * MaskWidth + x) * channels;
            if (!memcmp(got, want, channels)) continue;
            if (bad[i]++ == 0) {
                unsigned c = 0;
                while (c < channels && got[c] == want[c]) ++c;
                report("mismatch case=%s rt=%u xy=%u,%u ch=%u got=%u want=%u", name, i, x, y, c, got[c], want[c]);
            }
        }
    }
    const BOOL ok = !bad[0] && !bad[1] && !bad[2];
    if (written) report("%s case=%s bad=%u pixels=%u", ok ? "PASS" : "FAIL", name, bad[0], MaskPixels);
    else report("%s case=%s bad=%u,%u,%u pixels=%u", ok ? "PASS" : "FAIL", name, bad[0], bad[1], bad[2], MaskPixels);
    return ok;
}

static int runAlphaView(id<MTLDevice> device, id<MTLCommandQueue> queue)
{
    MTLCompileOptions *opts = [MTLCompileOptions new];
    opts.languageVersion = MTLLanguageVersion2_4;
    NSError *error = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:maskShader options:opts error:&error];
    id<MTLRenderPipelineState> write = maskPipeline(device, lib, YES), read = maskPipeline(device, lib, NO);
    id<MTLTexture> red = maskTexture(device, MTLPixelFormatR8Unorm,
        MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView);
    id<MTLTexture> direct = maskTexture(device, MTLPixelFormatA8Unorm, MTLTextureUsageShaderRead);
    if (!queue || !lib || !write || !read || !red || !direct) {
        report("FAIL alpha-view setup code=%ld %.96s", (long)error.code, error.localizedDescription.UTF8String ?: "");
        return 2;
    }
    for (unsigned i = 0; i < MaskPlanes; ++i) {
        maskOutputs[i] = maskTexture(device, MTLPixelFormatRGBA8Unorm, MTLTextureUsageRenderTarget);
        if (!maskOutputs[i]) { report("FAIL alpha-view output=%u", i); return 2; }
    }
    static uint8_t upload[MaskHeight][MaskWidth];
    for (unsigned y = 0; y < MaskHeight; ++y)
        for (unsigned x = 0; x < MaskWidth; ++x) upload[y][x] = maskCode(x, y);
    [direct replaceRegion:MTLRegionMake2D(0, 0, MaskWidth, MaskHeight) mipmapLevel:0 withBytes:upload bytesPerRow:MaskWidth];

    report("PASS setup Adreno 650 Arcturus");
    unsigned good = 0;
    const char *const tests[] = {"a8-view", "a8-direct", "r8-direct"};
    for (unsigned i = 0; i < 3; ++i) {
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        if (!cb || (!i && !maskDraw(cb, write, red, nil))) {
            report("FAIL alpha-view encode case=%s", tests[i]);
            return 2;
        }
        id<MTLTexture> source = i == 0 ? [red newTextureViewWithPixelFormat:MTLPixelFormatA8Unorm] : i == 1 ? direct : red;
        const BOOL valid = source && source.pixelFormat == (i == 2 ? MTLPixelFormatR8Unorm : MTLPixelFormatA8Unorm) &&
            source.width == MaskWidth && source.height == MaskHeight;
        if (!valid) report("FAIL case=%s source format=%lu", tests[i], (unsigned long)source.pixelFormat);
        else if (!maskDraw(cb, read, nil, source)) {
            report("FAIL alpha-view read case=%s", tests[i]);
            return 2;
        }
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
            report("FAIL case=%s status=%lu code=%ld", tests[i], (unsigned long)cb.status, (long)cb.error.code);
            return 2;
        }
        if (!i && maskCheck("r8-write", red, NO)) ++good;
        if (valid && maskCheck(tests[i], nil, i != 2)) ++good;
    }
    report("%s done cases=%u/4", good == 4 ? "PASS" : "FAIL", good);
    return good == 4 ? 0 : 1;
}
