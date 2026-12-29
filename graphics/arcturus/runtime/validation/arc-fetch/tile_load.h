// SPDX-License-Identifier: MIT
// Exercise a real reload and a clear in the same pass. The scissor never
// shrinks. The sparse quad has no primitives in many of the hardware bins,
// but every pixel of both (possibly different) resolve surfaces must be set.
static NSString *const tlSource =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "vertex float4 tl_full(uint i [[vertex_id]]) {\n"
    "  return float4(float2(i&1u,i>>1u)*2.f-1.f,0.f,1.f);\n"
    "}\n"
    "vertex float4 tl_small(uint i [[vertex_id]]) {\n"
    "  return float4(float2(i&1u,i>>1u)*.25f-.125f,0.f,1.f);\n"
    "}\n"
    "fragment half4 tl_seed(float4 p [[position]]) {\n"
    "  return half4(half((uint(p.x)/13u)&1u),half((uint(p.y)/11u)&1u),0.h,1.h);\n"
    "}\n"
    "struct TLOut { half4 a [[color(0)]]; half4 b [[color(1)]]; };\n"
    "fragment TLOut tl_load(float4 p [[position]],half4 a [[color(0)]],half4 b [[color(1)]]) {\n"
    "  if (((uint(p.x)^uint(p.y))&1u)==0u) discard_fragment();\n"
    "  return {half4(a.rg,b.b,1.h),half4(a.rg,0.h,1.h)};\n"
    "}\n";

static BOOL tlCase(id<MTLDevice> d, id<MTLCommandQueue> q, id<MTLLibrary> lib, unsigned n, BOOL sparse)
{
    enum { W = 512 };
    const MTLPixelFormat fmt = MTLPixelFormatRGBA8Unorm;
    id<MTLTexture> dst[2], src[2];
    for (unsigned i = 0; i < 2; ++i) {
        MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt width:W height:W mipmapped:NO];
        t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        t.storageMode = MTLStorageModeShared;
        dst[i] = [d newTextureWithDescriptor:t];
        src[i] = dst[i];
        if (n > 1) {
            t.storageMode = MTLStorageModePrivate;
            t.textureType = MTLTextureType2DMultisample;
            t.sampleCount = n;
            src[i] = [d newTextureWithDescriptor:t];
        }
        if (!src[i] || !dst[i]) return NO;
    }
    for (unsigned step = 0; step < 2; ++step) {
        MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
        p.vertexFunction = [lib newFunctionWithName:step && sparse ? @"tl_small" : @"tl_full"];
        p.fragmentFunction = [lib newFunctionWithName:step ? @"tl_load" : @"tl_seed"];
        p.rasterSampleCount = n;
        MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor renderPassDescriptor];
        for (unsigned i = 0; i <= step; ++i) {
            p.colorAttachments[i].pixelFormat = fmt;
            MTLRenderPassColorAttachmentDescriptor *c = r.colorAttachments[i];
            c.texture = src[i];
            c.loadAction = step && !i ? MTLLoadActionLoad : MTLLoadActionClear;
            c.clearColor = MTLClearColorMake(0, 0, 1, 1);
            c.storeAction = MTLStoreActionStore;
            if (step && n > 1) {
                c.resolveTexture = dst[i];
                c.storeAction = MTLStoreActionMultisampleResolve;
            }
        }
        NSError *e = nil;
        id<MTLRenderPipelineState> ps = [d newRenderPipelineStateWithDescriptor:p error:&e];
        if (!ps) {
            report("FAIL tile-load step=%u pipeline=%ld", step, (long)e.code);
            return NO;
        }
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:r];
        if (!enc) return NO;
        [enc setRenderPipelineState:ps];
        [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
            report("FAIL tile-load step=%u status=%lu code=%ld", step, (unsigned long)cb.status, (long)cb.error.code);
            return NO;
        }
    }
    NSMutableData *image = [NSMutableData dataWithLength:W * W * 4];
    if (!image) return NO;
    unsigned bad = 0;
    for (unsigned i = 0; i < 2; ++i) {
        memset(image.mutableBytes, 0x5a, image.length);
        [dst[i] getBytes:image.mutableBytes bytesPerRow:W*4 fromRegion:MTLRegionMake2D(0,0,W,W) mipmapLevel:0];
        const unsigned char *b = image.bytes;
        unsigned outside = 0, killed = 0, shaded = 0;
        for (unsigned y = 0; y < W; ++y) for (unsigned x = 0; x < W; ++x, b += 4) {
            BOOL in = !sparse || (x >= 224 && x < 288 && y >= 224 && y < 288);
            BOOL write = in && ((x ^ y) & 1u);
            unsigned r = (!i || write) && ((x / 13) & 1u) ? 255 : 0;
            unsigned g = (!i || write) && ((y / 11) & 1u) ? 255 : 0;
            unsigned blue = (i == 0 ? write : !write) ? 255 : 0;
            if (b[0] == r && b[1] == g && b[2] == blue && b[3] == 255) continue;
            if (!in) ++outside;
            else if (!write) ++killed;
            else ++shaded;
        }
        bad += outside + killed + shaded;
        report("tile-load samples=%u sparse=%d target=%u outside_bad=%u killed_bad=%u shaded_bad=%u",
               n, (int)sparse, i, outside, killed, shaded);
    }
    return bad == 0;
}

static int runTileLoad(void)
{
    report("begin tile-load");
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 120 * NSEC_PER_SEC),
        dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
            report("FAIL tile-load timeout");
            _exit(2);
        });
    id<MTLDevice> d = MTLCreateSystemDefaultDevice();
    if (![d.name hasPrefix:@"Adreno 650 ("] || ![d.name containsString:@"Arcturus"]) {
        report("FAIL tile-load device");
        return 1;
    }
    id<MTLCommandQueue> q = [d newCommandQueue];
    MTLCompileOptions *opts = [MTLCompileOptions new];
    opts.languageVersion = MTLLanguageVersion2_4;
    NSError *err = nil;
    id<MTLLibrary> lib = [d newLibraryWithSource:tlSource options:opts error:&err];
    if (!lib || !q) {
        report("FAIL tile-load setup code=%ld", (long)err.code);
        return 1;
    }
    unsigned passed = 0;
    for (unsigned n = 1; n <= 4; n *= 2) for (int sparse = 0; sparse < 2; ++sparse) {
        @autoreleasepool {
            if (tlCase(d, q, lib, n, sparse)) ++passed;
            else report("FAIL tile-load samples=%u sparse=%d", n, sparse);
        }
    }
    report("%s tile-load cases=%u/6", passed == 6 ? "PASS" : "FAIL", passed);
    return passed == 6 ? 0 : 1;
}
