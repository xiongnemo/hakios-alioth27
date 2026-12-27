// SPDX-License-Identifier: MIT
#include "prim_reference.h"

static NSString *const orderShader =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct V { float4 pos [[position]]; float digit [[flat]]; };\n"
    "vertex V arc_order_v(uint vi [[vertex_id]], uint ii [[instance_id]], device const float4 *data [[buffer(0)]]) {\n"
    "  float4 v = data[ii * 6u + vi]; return {float4(v.xy,0.f,1.f),v.z};\n"
    "}\n"
    "float2 advance_order(float2 x, float d) { return x * float2(5,1) + float2(d,1); }\n"
    "half4 advance_h(half4 x, float d) {\n"
    "  return half4(half2(advance_order(float2(x.xy),d)), half2(advance_order(float2(x.zw),5.f-d)));\n"
    "}\n"
    "fragment float2 arc_order_rg(V in [[stage_in]], float2 b [[color(0)]]) {\n"
    "  return advance_order(b,in.digit);\n"
    "}\n"
    "fragment half4 arc_order_h(V in [[stage_in]], half4 a [[color(0)]]) {\n"
    "  return advance_h(a,in.digit);\n"
    "}\n"
    "struct T { half4 a [[color(0)]]; float2 b [[color(1)]]; half4 c [[color(2)]]; };\n"
    "fragment T arc_order_mrt(V in [[stage_in]], half4 a [[color(0)]], half4 c [[color(2)]], float2 b [[color(1)]]) {\n"
    "  return {advance_h(a,in.digit),advance_order(b,in.digit),advance_h(c,5.f-in.digit)};\n"
    "}\n";

static unsigned orderCheck(id<MTLTexture> t, unsigned slot, const char *label, BOOL instanced)
{
    static unsigned char data[OrderSide * OrderSide * 8];
    memset(data, 0xee, sizeof(data));
    [t getBytes:data bytesPerRow:OrderSide * 8 fromRegion:MTLRegionMake2D(0, 0, OrderSide, OrderSide) mipmapLevel:0];
    unsigned bad = 0, shortCount = 0, orderOnly = 0, other = 0;
    for (unsigned y = 0; y < OrderSide; ++y) {
        for (unsigned x = 0; x < OrderSide; ++x) {
            const unsigned char *raw = data + 8 * (OrderSide * y + x);
            struct order_result want = orderExpected(x,y);
            unsigned reverse = 0;
            for (unsigned i = 0; i < want.count; ++i) reverse = reverse * 5 + OrderLayers - i;
            float first = slot == 2 ? reverse : want.key;
            float second = slot == 2 ? want.key : reverse;
            float v[4] = {0};
            if (slot == 1) {
                memcpy(v, raw, 8);
            } else {
                __fp16 half[4];
                memcpy(half, raw, 8);
                for (unsigned c = 0; c < 4; c++) v[c] = half[c];
            }
            BOOL countOK = v[1] == want.count && (slot == 1 || v[3] == want.count);
            if (countOK && v[0] == first && (slot == 1 || v[2] == second)) continue;
            if (bad++ == 0)
                report("mismatch %s inst=%d slot=%u xy=%u,%u got=%.7g,%.7g,%.7g,%.7g expect=%.0f,%u,%.0f",
                    label, instanced, slot, x, y, v[0], v[1], v[2], v[3], first, want.count, second);
            if (countOK) orderOnly++;
            else if (v[1] < want.count || (slot != 1 && v[3] < want.count)) shortCount++;
            else other++;
        }
    }
    if (bad) report("mismatch %s inst=%d slot=%u short=%u wrong-key=%u other=%u", label, instanced,
                    slot, shortCount, orderOnly, other);
    return bad;
}

static int runOrder(id<MTLDevice> device, id<MTLCommandQueue> queue)
{
    struct order_vertex vertices[6 * OrderLayers];
    orderVertices(vertices);
    id<MTLBuffer> v = [device newBufferWithBytes:vertices length:sizeof(vertices) options:MTLResourceStorageModeShared];
    MTLCompileOptions *opts = [MTLCompileOptions new];
    opts.languageVersion = MTLLanguageVersion2_4;
    NSError *error = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:orderShader options:opts error:&error];
    if (!queue || !v || !lib) {
        report("FAIL order setup code=%ld", (long)error.code);
        return 1;
    }
    report("PASS setup Adreno 650 Arcturus");
    unsigned good = 0;
    for (unsigned layout = 0; layout < 3; ++layout) {
        const char *label = (const char *[]){"rg","h","mrt"}[layout];
        unsigned count = layout == 2 ? 3 : 1;
        unsigned offset = layout == 0 ? 1 : 0;
        MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
        p.vertexFunction = [lib newFunctionWithName:@"arc_order_v"];
        p.fragmentFunction = [lib newFunctionWithName:[NSString stringWithFormat:@"arc_order_%s",label]];
        if (!p.vertexFunction || !p.fragmentFunction) { report("FAIL order entries %s",label); return 1; }
        for (unsigned i = 0; i < count; ++i) {
            unsigned slot = i + offset;
            p.colorAttachments[i].pixelFormat = formats[slot];
            p.colorAttachments[i].writeMask = slot == 1 ? MTLColorWriteMaskRed | MTLColorWriteMaskGreen : MTLColorWriteMaskAll;
            MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:formats[slot]
                width:OrderSide height:OrderSide mipmapped:NO];
            d.storageMode = MTLStorageModeShared;
            d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
            target[i] = [device newTextureWithDescriptor:d];
            if (!target[i]) { report("FAIL order target %s %u",label,i); return 1; }
        }
        error = nil;
        id<MTLRenderPipelineState> ps = [device newRenderPipelineStateWithDescriptor:p error:&error];
        if (!ps) { report("FAIL order pipeline %s code=%ld",label,(long)error.code); continue; }
        for (unsigned inst = 0; inst < 2; ++inst) {
            @autoreleasepool {
                MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
                for (unsigned i = 0; i < count; ++i) {
                    MTLRenderPassColorAttachmentDescriptor *a = pass.colorAttachments[i];
                    a.texture = target[i];
                    a.loadAction = MTLLoadActionClear;
                    a.clearColor = MTLClearColorMake(0,0,0,0);
                    a.storeAction = MTLStoreActionStore;
                }
                id<MTLCommandBuffer> cb = [queue commandBuffer];
                id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
                if (!cb || !enc) { report("FAIL order encoder %s", label); return 1; }
                [enc setRenderPipelineState:ps];
                [enc setVertexBuffer:v offset:0 atIndex:0];
                if (inst) [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6 instanceCount:OrderLayers];
                else [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6 * OrderLayers];
                [enc endEncoding];
                [cb commit];
                [cb waitUntilCompleted];
                if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
                    report("FAIL order status %s inst=%u",label,inst); continue;
                }
                unsigned bad[3] = {0};
                for (unsigned i = 0; i < count; ++i)
                    bad[i] = orderCheck(target[i], i + offset, label, inst != 0);
                BOOL ok = !bad[0] && !bad[1] && !bad[2];
                report("%s case=order-%s inst=%u layers=%u targets=%u bad=%u,%u,%u pixels=%u",
                       ok ? "PASS" : "FAIL", label, inst, OrderLayers, count, bad[0],bad[1],bad[2],OrderSide * OrderSide);
                if (ok) ++good;
            }
        }
    }
    report("%s done cases=%u/6",good == 6 ? "PASS" : "FAIL",good);
    return good == 6 ? 0 : 1;
}
