// SPDX-License-Identifier: MIT
// ArcFetch --fill xy. Appended to keySource for the original seed, corner
// order and clip transform. b is an independent UV consumed by both colour
// channels in the second pair. All four programs take one LOD-zero sample.
#include "xy_fill_reference.h"

#define XF_ARGS "constant XFData &k [[buffer(0)]], float4 dst [[color(0)]], texture2d<float> tex [[texture(0)]]"
#define XF_VERTEX "uint i [[vertex_id]], constant XFData &k [[buffer(1)]]"
static NSString *const xfSource =
    @"\nstruct XFData { float4 r,a,b,c; };\n"
    "struct XF1 { float4 p [[position]]; float2 a [[center_no_perspective]]; };\n"
    "struct XF2 { float4 p [[position]]; float2 a [[center_no_perspective]]; float2 b [[center_no_perspective]]; };\n"
    "inline float2 xf_uv(float2 p, float4 t) { return fma(p,t.xy,t.zw); }\n"
    "inline float2 xf_corner(uint i, float4 r) { return r.xy+corner(i)*r.zw; }\n"
    "vertex XF1 xf_vi1(" XF_VERTEX ") { float2 p=xf_corner(i,k.r); return {kp_clip(p),xf_uv(p,k.a)}; }\n"
    "vertex XF2 xf_vi2(" XF_VERTEX ") { float2 p=xf_corner(i,k.r); return {kp_clip(p),xf_uv(p,k.a),xf_uv(p,k.b)}; }\n"
    "vertex float4 xf_vx(" XF_VERTEX ") { return kp_clip(xf_corner(i,k.r)); }\n"
    "inline float4 xf_shade(float2 p, float2 a, float2 b, constant XFData &k, float4 dst, texture2d<float> tex) {\n"
    " constexpr sampler s(filter::linear);\n"
    " float2 h=step(0.5f*k.r.zw,p-k.r.xy);\n"
    " float4 src=k.c;\n"
    " src.rg += 31.f*tex.sample(s,a,level(0.f)).rg + 20.f*(b*b);\n"
    " src.b += 8.f*h.x+12.f*h.y;\n"
    " return src*(1.f/255.f)+dst*(2.f/3.f);\n"
    "}\n"
    "fragment float4 xf_i1(XF1 v [[stage_in]], " XF_ARGS ") { return xf_shade(v.p.xy,v.a,float2(0.f),k,dst,tex); }\n"
    "fragment float4 xf_x1(float4 p [[position]], " XF_ARGS ") { return xf_shade(p.xy,xf_uv(p.xy,k.a),float2(0.f),k,dst,tex); }\n"
    "fragment float4 xf_i2(XF2 v [[stage_in]], " XF_ARGS ") { return xf_shade(v.p.xy,v.a,v.b,k,dst,tex); }\n"
    "fragment float4 xf_x2(float4 p [[position]], " XF_ARGS ") { return xf_shade(p.xy,xf_uv(p.xy,k.a),xf_uv(p.xy,k.b),k,dst,tex); }\n";
#undef XF_VERTEX
#undef XF_ARGS

static BOOL xfBatch(id<MTLCommandQueue> queue, id<MTLRenderPipelineState> state, id<MTLTexture> targetTexture,
                    id<MTLTexture> source, struct glassTime *out)
{
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    if (![(id)cb respondsToSelector:@selector(arcturusMergeForcedGMEM)] ||
        ![(id)cb respondsToSelector:@selector(arcturusMergedPasses)] ||
        ![(id<MergeCount>)cb arcturusMergeForcedGMEM]) return NO;
    id<MTLRenderCommandEncoder> enc = keyBegin(cb, targetTexture, NO);
    if (!enc) return NO;
    [enc setRenderPipelineState:state];
    [enc setFragmentTexture:source atIndex:0];
    for (unsigned j = 0; j < keyDraws(&keyCases[0]); ++j) {
        const struct xfData data = xfInputs(j);
        [enc setVertexBytes:&data length:sizeof(data) atIndex:1];
        [enc setFragmentBytes:&data length:sizeof(data) atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    }
    [enc endEncoding];
    if (!keyDone(cb) || [(id<MergeCount>)cb arcturusMergedPasses]) return NO;
    if (!out) return YES;
    if (![(id)cb respondsToSelector:@selector(arcturusPerf)]) return NO;
    return glassReadTime([(id<FillPerf>)cb arcturusPerf].UTF8String, out);
}

static BOOL xfPixels(unsigned uv, unsigned r, const uint8_t *base, const uint8_t *xy)
{
    struct xfDiff d = xfCompare(base, xy);
    report("xyfill pixels uv=%u r=%u diff=%u max=%u/%u/%u/%u bad=%u outside=%u seam=%u near=%u rest=%u",
           uv, r, d.different, d.worst[0], d.worst[1], d.worst[2], d.worst[3], d.bad, d.outside,
           d.seam, d.nearEdge, d.rest);
    report("xyfill dist uv=%u r=%u rows=%u/%u/%u/%u/%u cols=%u/%u/%u/%u rgba=%u/%u/%u/%u",
           uv, r, d.rows[0], d.rows[1], d.rows[2], d.rows[3], d.rows[4],
           d.cols[0], d.cols[1], d.cols[2], d.cols[3],
           d.channels[0], d.channels[1], d.channels[2], d.channels[3]);
    if (d.guard) report("FAIL xyfill baseline uv=%u r=%u guard=%u", uv, r, d.guard);
    return !d.guard && !d.bad && !d.outside;
}

static int runXYFill(id<MTLDevice> dev, id<MTLCommandQueue> queue)
{
    const char *args = getenv("ARC_ARGS");
    if (!args || strcmp(args, "metal_fb=gmem:ArcFetch metal_perfctr=ArcFetch metal_sync_prog=0 "
                              "metal_gmem_off=512 metal_fs_wave=256 metal_gmem_split=ArcFetch")) {
        report("FAIL xyfill arguments");
        return 1;
    }
    report("xyfill begin size=%ux%u px=%u warm=1 groups=2 pairs=%u", KeyW, KeyH, KeyPixels, KeyRounds);
    NSError *error = nil;
    NSString *src = [keySource stringByAppendingString:xfSource];
    id<MTLLibrary> lib = [dev newLibraryWithSource:src options:nil error:&error];
    if (!lib || !queue) {
        report("FAIL xyfill library code=%ld", (long)error.code);
        return 1;
    }
    id<MTLRenderPipelineState> seed = keyPipe(dev, lib, NULL);
    id<MTLTexture> textures[3];
    for (unsigned i = 0; i < 3; ++i) {
        textures[i] = fillTarget(dev, MTLStorageModePrivate);
        if (![textures[i] respondsToSelector:@selector(arcturusSplitCompressed)] ||
            ![(id<SplitCheck>)textures[i] arcturusSplitCompressed]) {
            report("FAIL xyfill UBWC target=%u", i);
            return 1;
        }
    }
    id<MTLTexture> readback = fillTarget(dev, MTLStorageModeShared);
    NSMutableData *image[] = { [NSMutableData dataWithLength:KeyBytes], [NSMutableData dataWithLength:KeyBytes] };
    if (!seed || !readback || [(id<SplitCheck>)readback arcturusSplitCompressed] ||
        !image[0] || !image[1] || !keyReset(queue, seed, textures+2, 1)) {
        report("FAIL xyfill setup");
        return 1;
    }
    static const struct keyCase cases[2][2] = {
        {{"i1","i1","xf_vi1","xf_i1",KeyGrid,KTex,1,0}, {"x1","i1","xf_vx","xf_x1",KeyGrid,KTex,1,0}},
        {{"i2","i2","xf_vi2","xf_i2",KeyGrid,KTex,1,0}, {"x2","i2","xf_vx","xf_x2",KeyGrid,KTex,1,0}}
    };
    BOOL ok = YES;
    for (unsigned uv = 1; uv <= 2; ++uv) @autoreleasepool {
        id<MTLRenderPipelineState> pipes[] = { keyPipe(dev, lib, &cases[uv-1][0]), keyPipe(dev, lib, &cases[uv-1][1]) };
        if (!pipes[0] || !pipes[1]) { report("FAIL xyfill pipeline uv=%u", uv); return 1; }
        double ti[KeyRounds], tx[KeyRounds], dt[KeyRounds];
        for (unsigned r = 0; r <= KeyRounds; ++r) @autoreleasepool {
            // The two targets start from identical stripes. Swap the variant
            // assigned to each target on every pair. No reset or readback
            // occurs between the two timed submissions.
            if (!keyReset(queue, seed, textures, 2)) { report("FAIL xyfill reset"); return 1; }
            struct glassTime timing[2];
            unsigned first = (r & 1) ? 0 : 1;
            for (unsigned j = 0; j < 2; ++j) {
                unsigned k = first ^ j;
                if (!xfBatch(queue, pipes[k], textures[j], textures[2], r ? &timing[k] : NULL)) {
                    report("FAIL xyfill submission uv=%u r=%u variant=%u", uv, r, k);
                    return 1;
                }
            }
            if (!r) continue;
            ti[r-1] = timing[0].us;
            tx[r-1] = timing[1].us;
            dt[r-1] = ti[r-1] - tx[r-1];
            report("xyfill pair uv=%u r=%u first=%c i_us=%.2f x_us=%.2f d_us=%.2f i_cyc=%llu x_cyc=%llu",
                   uv, r, first ? 'x' : 'i', ti[r-1], tx[r-1], dt[r-1],
                   (unsigned long long)timing[0].cycles, (unsigned long long)timing[1].cycles);
            for (unsigned j = 0; j < 2; ++j) {
                unsigned k = first ^ j;
                if (!keyBlit(queue, textures[j], readback)) { report("FAIL xyfill readback"); return 1; }
                memset(image[k].mutableBytes, k ? 0x5a : 0xa5, KeyBytes);
                [readback getBytes:image[k].mutableBytes bytesPerRow:KeyW*4
                        fromRegion:MTLRegionMake2D(0,0,KeyW,KeyH) mipmapLevel:0];
            }
            if (!xfPixels(uv, r, image[0].bytes, image[1].bytes)) ok = NO;
        }
        report("xyfill total uv=%u pairs=%u px=%u i_us=%.2f x_us=%.2f d_us=%.2f",
               uv, KeyRounds, KeyPixels, keyMedian6(ti), keyMedian6(tx), keyMedian6(dt));
    }
    report("%s xyfill groups=2 pairs=%u", ok ? "PASS" : "FAIL", 2u*KeyRounds);
    return ok ? 0 : 1;
}
