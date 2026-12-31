// SPDX-License-Identifier: MIT
#include "glass_check_reference.h"

@protocol ArcGlassProbe <MTLRenderPipelineState>
- (BOOL)arcturusGlassTrial:(BOOL)enabled;
- (unsigned)arcturusGlassHits;
@end

// Integer squared distance avoids tolerances and dependence on pow or
// derivatives. The general program also supports a union of rounded boxes.
// The two tested control words both eliminate that loop.
static NSString *const foldMSL =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct FoldParams { uint4 control; uint4 shape[15]; uint4 edge; uint4 tint; };\n"
    "vertex float4 arc_fold_vertex(uint i [[vertex_id]]) {\n"
    "  return float4(float2((i << 1) & 2u, i & 2u) * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n"
    "static inline int arc_box_distance(int2 p, uint4 box) {\n"
    "  int2 q = max(int2(abs(p - int2(box.xy))) - int2(box.zw), int2(0));\n"
    "  return q.x*q.x + q.y*q.y;\n"
    "}\n"
    "fragment float4 arc_fold_sdf(float4 pos [[position]], constant FoldParams &b [[buffer(1)]]) {\n"
    "  int2 p = int2(pos.xy) - int2(b.edge.xy);\n"
    "  uint mode = b.control.x;\n"
    "  int d = arc_box_distance(p, b.shape[mode & 1u]);\n"
    "  if ((mode & 4u) != 0u) {\n"
    "    for (uint i = 2; i < 15; ++i) d = min(d, arc_box_distance(p, b.shape[i]));\n"
    "  }\n"
    "  int r = int(b.edge.z);\n"
    "  bool inside = d <= r*r;\n"
    "  bool ring = !inside && d <= (r+2)*(r+2);\n"
    "  return float4(inside ? 1.f : 0.f, ring ? 1.f : 0.f,\n"
    "                inside && b.tint.w != 0u ? 1.f : 0.f, 1.f);\n"
    "}\n";

enum FoldArm { FoldOff, FoldOn, FoldMutable };

// Each arm gets its own cleared destination. An unwritten pixel in either
// image fails the alpha check, even when both arms make the same mistake.
static BOOL foldDraw(id<MTLCommandQueue> q, id<ArcGlassProbe> pipeline, id<MTLTexture> targetTex,
                     const struct FoldBlock *block, enum FoldArm arm, uint8_t *pixels, unsigned *hits)
{
    @autoreleasepool {
        if (![pipeline arcturusGlassTrial:arm != FoldOff]) return NO;
        const unsigned before = [pipeline arcturusGlassHits];
        id<MTLBuffer> external = nil;
        if (arm == FoldMutable) {
            external = [q.device newBufferWithBytes:block length:sizeof(*block) options:MTLResourceStorageModeShared];
            if (!external) return NO;
        }
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = targetTex;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
        if (!enc) return NO;
        [enc setRenderPipelineState:pipeline];
        if (external) [enc setFragmentBuffer:external offset:0 atIndex:1];
        else [enc setFragmentBytes:block length:sizeof(*block) atIndex:1];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
            report("FAIL glass-check status=%lu code=%ld", (unsigned long)cb.status, (long)cb.error.code);
            return NO;
        }
        *hits = [pipeline arcturusGlassHits] - before;
        memset(pixels, 0x55, FoldBytes);
        [targetTex getBytes:pixels bytesPerRow:4*FoldW fromRegion:MTLRegionMake2D(0,0,FoldW,FoldH) mipmapLevel:0];
        return YES;
    }
}

static int runGlassCheck(id<MTLDevice> device, id<MTLCommandQueue> q)
{
    NSError *error = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:foldMSL options:nil error:&error];
    if (!lib) {
        report("FAIL glass-check library code=%ld", (long)error.code);
        return 1;
    }
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [lib newFunctionWithName:@"arc_fold_vertex"];
    pd.fragmentFunction = [lib newFunctionWithName:@"arc_fold_sdf"];
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    id<ArcGlassProbe> ps = (id)[device newRenderPipelineStateWithDescriptor:pd error:&error];
    if (!ps || ![ps respondsToSelector:@selector(arcturusGlassTrial:)] ||
        ![ps respondsToSelector:@selector(arcturusGlassHits)] || ![ps arcturusGlassTrial:NO]) {
        report("FAIL glass-check unavailable code=%ld", (long)error.code);
        return 1;
    }
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
        width:FoldW height:FoldH mipmapped:NO];
    td.storageMode = MTLStorageModeShared;
    td.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> base = [device newTextureWithDescriptor:td], test = [device newTextureWithDescriptor:td];
    if (!base || !test || !q) {
        report("FAIL glass-check setup");
        return 1;
    }
    static uint8_t off[FoldBytes], on[FoldBytes], ref[FoldBytes];
    unsigned passed = 0;
    for (unsigned i = 0; i <= FoldPairs; ++i) {
        const BOOL mutableCase = i == FoldPairs;
        struct FoldBlock b;
        foldBlock(&b, mutableCase ? 0u : i);
        foldReference(&b, ref);
        unsigned baseline = 0, hits = 0, attempts = 0;
        if (!foldDraw(q, ps, base, &b, FoldOff, off, &baseline)) {
            report("FAIL glass-check reference i=%u", i);
            return 1;
        }
        // Only first encounters may warm up. Never count an ordinary
        // fallback as a sample of the specialised program.
        do {
            if (attempts) usleep(20000);
            ++attempts;
            if (!foldDraw(q, ps, test, &b, mutableCase ? FoldMutable : FoldOn, on, &hits)) {
                report("FAIL glass-check trial i=%u", i);
                return 1;
            }
            const struct FoldDiff d = foldCompare(off, on, ref);
            if (!d.bad && !baseline && i < 2 && !hits && attempts < 500) continue;
            const BOOL ok = !d.diff && !d.bad && !baseline && hits == (mutableCase ? 0u : 1u);
            report("%s glass-check i=%u key=%u mutable=%d attempts=%u base=%u hits=%u diff=%u bad=%u",
                   ok ? "PASS" : "FAIL", i, b.control[0], (int)mutableCase, attempts, baseline, hits, d.diff, d.bad);
            if (!ok) return 1;
            ++passed;
            break;
        } while (1);
    }
    report("PASS glass-check %u/%u", passed, FoldPairs+1);
    return 0;
}
