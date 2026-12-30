// SPDX-License-Identifier: MIT
// A fresh queue for each arm keeps the initial grid in both.
// Compare every BGRA byte against the control and an independent pattern.
#include "../../../include/arcturus-engine/arcturus_engine.h"

static NSString *const splitSource =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "vertex float4 sp_v(uint i [[vertex_id]]) { return float4(float2(i&1u,i>>1u)*2.f-1.f,0.f,1.f); }\n"
    "fragment half4 sp_blue() { return half4(0.h,0.h,1.h,1.h); }\n"
    "struct SpPair { half4 a [[color(0)]]; half4 b [[color(1)]]; };\n"
    "fragment SpPair sp_write(float4 p [[position]], constant uint &key [[buffer(0)]]) {\n"
    "    half r = half((uint(p.x) ^ (uint(p.y)>>2u) ^ key) & 1u);\n"
    "    return {half4(0.h,0.h,0.h,1.h),half4(r,1.h-r,0.h,1.h)}; }\n"
    "fragment half4 sp_read(half4 b [[color(1)]]) { return b; }\n"
    "fragment half4 sp_swap(half4 a [[color(0)]]) { return a.grba; }\n";

@protocol SplitCheck
- (BOOL)arcturusSplitTrial:(BOOL)enable;
- (BOOL)arcturusSplitResult:(struct arcturus_split_result *)out;
- (BOOL)arcturusSplitCompressed;
@end

enum { SpW = 1080, SpH = 2400, SpDraws = 114 };
enum { SpExact, SpLateRead, SpLateWrite, SpClip, SpBlend, SpCases };
enum { SpSeed, SpBlue, SpWrite, SpRead, SpSwap, SpAdd, SpPipes };
static const MTLPixelFormat spFormats[3] = {MTLPixelFormatBGRA8Unorm, MTLPixelFormatRGBA16Float, MTLPixelFormatR32Float};

static BOOL spDone(id<MTLCommandBuffer> cb)
{
    [cb commit];
    [cb waitUntilCompleted];
    if (cb.status == MTLCommandBufferStatusCompleted && !cb.error) return YES;
    report("FAIL split status=%lu code=%ld", (unsigned long)cb.status, (long)cb.error.code);
    return NO;
}

static BOOL spArm(id<MTLDevice> device, id<MTLRenderPipelineState> const *ps, unsigned mode, BOOL compressed,
                  BOOL two, BOOL enabled, uint8_t *out, struct arcturus_split_result *info)
{
    id<MTLCommandQueue> q = [device newCommandQueue];
    if (!q) return NO;
    id<MTLTexture> t[4] = {};
    for (unsigned i = 0; i < 4; ++i) {
        if (two && i == 2) continue;
        const BOOL aux = i == 1 || i == 2;
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:spFormats[aux ? i : 0]
            width:SpW height:SpH mipmapped:NO];
        d.usage = aux ? MTLTextureUsageRenderTarget : MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        d.storageMode = aux ? MTLStorageModeMemoryless : !i && compressed ? MTLStorageModePrivate : MTLStorageModeShared;
        if (!(t[i] = [device newTextureWithDescriptor:d])) return NO;
    }
    if (![t[0] respondsToSelector:@selector(arcturusSplitCompressed)] ||
        [(id<SplitCheck>)t[0] arcturusSplitCompressed] != compressed || [(id<SplitCheck>)t[3] arcturusSplitCompressed]) {
        report("FAIL split layout wanted-ubwc=%d", (int)compressed);
        return NO;
    }
    // Seed the outside of the clipped prefix in a separate one-colour pass.
    MTLRenderPassDescriptor *seed = [MTLRenderPassDescriptor renderPassDescriptor];
    seed.colorAttachments[0].texture = t[0];
    seed.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    seed.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> init = [q commandBuffer];
    id<MTLRenderCommandEncoder> e = [init renderCommandEncoderWithDescriptor:seed];
    if (!e) return NO;
    [e setRenderPipelineState:ps[SpSeed]];
    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [e endEncoding];
    if (!spDone(init)) return NO;

    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    for (unsigned i = 0; i < (two ? 2u : 3u); ++i) {
        pass.colorAttachments[i].texture = t[i];
        pass.colorAttachments[i].loadAction = i ? MTLLoadActionDontCare : MTLLoadActionLoad;
        pass.colorAttachments[i].storeAction = i ? MTLStoreActionDontCare : MTLStoreActionStore;
    }
    id<MTLCommandBuffer> cb = [q commandBuffer];
    if (![cb respondsToSelector:@selector(arcturusSplitTrial:)] || ![cb respondsToSelector:@selector(arcturusSplitResult:)] ||
        ![(id<SplitCheck>)cb arcturusSplitTrial:enabled]) return NO;
    e = [cb renderCommandEncoderWithDescriptor:pass];
    if (!e) return NO;
    for (unsigned i = 0; i < SpDraws; ++i) {
        const BOOL late = mode == SpLateRead || mode == SpLateWrite;
        // Twenty ordinary additive draws between runs of fetches. The
        // first sets blue, the others leave saturated blue unchanged.
        const BOOL add = (mode == SpBlend && i == SpDraws-1) || (two && i >= 10 && i <= 105 && i%5 == 0);
        const unsigned op = i < 5 ? SpBlue : i < 8 || (mode == SpLateWrite && i == 56) ? SpWrite :
            i == 8 || (late && i == 57) ? SpRead : add ? SpAdd : SpSwap;
        [e setRenderPipelineState:ps[op]];
        if (op == SpWrite) {
            const uint32_t key = i == 56 ? 1u : 0u;
            [e setFragmentBytes:&key length:sizeof(key) atIndex:0];
        }
        if (i == 0 && mode == SpClip) [e setScissorRect:(MTLScissorRect){163,721,327,108}];
        if (i == 9 && mode == SpClip) [e setScissorRect:(MTLScissorRect){0,0,SpW,SpH}];
        [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    }
    [e endEncoding];
    if (!spDone(cb) || ![(id<SplitCheck>)cb arcturusSplitResult:info]) return NO;

    // Explicit device readback from both layouts, never read private bytes.
    id<MTLCommandBuffer> copy = [q commandBuffer];
    id<MTLBlitCommandEncoder> blit = [copy blitCommandEncoder];
    if (!blit) return NO;
    [blit copyFromTexture:t[0] sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(SpW,SpH,1)
                toTexture:t[3] destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0,0,0)];
    [blit endEncoding];
    if (!spDone(copy)) return NO;
    memset(out, enabled ? 0xa5 : 0x5a, SpW*SpH*4);
    [t[3] getBytes:out bytesPerRow:SpW*4 fromRegion:MTLRegionMake2D(0,0,SpW,SpH) mipmapLevel:0];
    return YES;
}

static int runSplitCheck(id<MTLDevice> device)
{
    const BOOL two = mgOption(getenv("ARC_ARGS"), "metal_gmem_split30") == MgNamed;
    const unsigned base = two ? 30 : 44;
    static const char *const label[] = {"exact","late-read","late-write-read","clip","blend-fetch"};
    static const char *const stage[] = {"sp_blue","sp_blue","sp_write","sp_read","sp_swap","sp_blue"};
    NSError *error = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:splitSource options:nil error:&error];
    id<MTLRenderPipelineState> ps[SpPipes] = {};
    for (unsigned i = 0; i < SpPipes; ++i) {
        MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
        p.vertexFunction = [lib newFunctionWithName:@"sp_v"];
        p.fragmentFunction = [lib newFunctionWithName:@(stage[i])];
        for (unsigned k = 0; k < (i == SpSeed ? 1u : two ? 2u : 3u); ++k) p.colorAttachments[k].pixelFormat = spFormats[k];
        if (i == SpAdd) {
            p.colorAttachments[0].blendingEnabled = YES;
            p.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorOne;
            p.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOne;
        }
        if (!p.vertexFunction || !p.fragmentFunction || !(ps[i] = [device newRenderPipelineStateWithDescriptor:p error:&error])) {
            report("FAIL split pipeline=%u code=%ld", i, (long)error.code);
            return 1;
        }
    }
    NSMutableData *ref = [NSMutableData dataWithLength:SpW*SpH*4], *got = [NSMutableData dataWithLength:SpW*SpH*4];
    if (!ref || !got) return 1;
    unsigned passed = 0;
    for (unsigned z = 0; z < 2; ++z) for (unsigned k = 0; k < SpCases; ++k) {
        struct arcturus_split_result r[2] = {};
        for (unsigned arm = 0; arm < 2; ++arm) @autoreleasepool {
            if (!spArm(device, ps, k, z, two, arm, arm ? got.mutableBytes : ref.mutableBytes, &r[arm])) {
                report("FAIL split %s ubwc=%u arm=%u setup or completion", label[k], z, arm);
                return 1;
            }
        }
        const BOOL late = k == SpLateRead || k == SpLateWrite;
        const BOOL route = r[0].draws == SpDraws && !r[0].cut && !r[0].proposed && r[0].first == base &&
            r[1].draws == SpDraws && r[1].proposed == 9 && r[1].last == (late ? 58u : 9u) &&
            r[1].cut == (late ? 0u : 9u) && r[1].first == (k == SpClip ? 1u : base) && r[1].rest == (late ? 0u : 10u);
        const uint8_t *a = ref.bytes, *b = got.bytes;
        unsigned diff = 0, bad = 0;
        // 105 swaps normally, 56 after the late read, 104 before additive blue.
        // With two targets, 20 swaps become adds (10 after the late read).
        // Red/green parity stays the same and the last add restores blue.
        for (unsigned y = 0; y < SpH; ++y) for (unsigned x = 0; x < SpW; ++x, a += 4, b += 4) {
            const BOOL outside = k == SpClip && (x < 163 || x >= 490 || y < 721 || y >= 829);
            const unsigned red = (x ^ (y >> 2) ^ (k == SpLateWrite) ^ (!late && k != SpBlend)) & 1u;
            const uint8_t pixel[4] = {outside || k == SpBlend || two ? 255 : 0, outside || red ? 0 : 255, !outside && red ? 255 : 0, 255};
            diff += memcmp(a,b,4) != 0;
            bad += memcmp(a,pixel,4) != 0 || memcmp(b,pixel,4) != 0;
        }
        const BOOL ok = route && !bad && !diff;
        report("%s split %s ubwc=%u proposed=%u last=%u splitAt=%u tiles=%u+%u base=%u route=%d diff=%u bad=%u",
               ok ? "PASS" : "FAIL", label[k], z, r[1].proposed, r[1].last, r[1].cut, r[1].first, r[1].rest,
               r[0].first, (int)route, diff, bad);
        passed += ok;
    }
    report("%s split %u/%u", passed == 2*SpCases ? "PASS" : "FAIL", passed, 2*SpCases);
    return passed == 2*SpCases ? 0 : 1;
}
