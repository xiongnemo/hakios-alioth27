// SPDX-License-Identifier: MIT
// Additional correctness probes stay out of the fixed timing samples.
// Encode the high coordinate bits too, so a repeated bin cannot pass.
static NSString *const fixedSeamSource =
    @"fragment half4 fl_grid(float4 p [[position]], constant uint &flip [[buffer(0)]]) {\n"
    " uint2 q = uint2(p.xy);\n"
    " uint b = 1u + (q.x >> 8u) + 4u*(q.y >> 8u) + 64u*flip;\n"
    " return half4(float4(float2(q & 255u), float(b), 128.f)/256.f); }\n"
    "fragment half4 fl_next(float4 p [[position]], constant uint &flip [[buffer(0)]], texture2d<half> t [[texture(0)]]) {\n"
    " constexpr sampler s(coord::pixel, filter::nearest, address::clamp_to_edge);\n"
    " float2 d = flip ? float2(-1.f,1.f) : float2(1.f,-1.f);\n"
    " return t.sample(s,p.xy+d).gbra; }\n";
static id<MTLRenderPipelineState> fixedGrid[2];

static BOOL fixedSeam(id<MTLCommandQueue> q, id<MTLTexture> const *targets, id<MTLBuffer> staging,
                      NSMutableData *image, unsigned w, unsigned h, const char *label)
{
    const unsigned pitch = 8*w, blocks = fixedBlocks(w, h, 1);
    const unsigned want = fixedExpectedPasses(fixedTile.enabled, fixedTile.sysmem, fixedTile.cap, blocks, 2);
    for (unsigned flip = 0; flip < 2; ++flip) @autoreleasepool {
        id<MTLCommandBuffer> cb = [q commandBuffer];
        for (unsigned i = 0; i < 2; ++i) {
            MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
            MTLRenderPassColorAttachmentDescriptor *a = pass.colorAttachments[0];
            a.texture = targets[i];
            a.loadAction = MTLLoadActionClear;
            a.clearColor = i ? MTLClearColorMake(1,0,0,0) : MTLClearColorMake(flip,1,!flip,1);
            a.storeAction = MTLStoreActionStore;
            id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:pass];
            if (!e) return NO;
            const float rect[] = {-1.f, -1.f, 2.f, 2.f};
            [e setRenderPipelineState:fixedGrid[i]];
            [e setVertexBytes:rect length:sizeof(rect) atIndex:1];
            [e setFragmentBytes:&flip length:sizeof(flip) atIndex:0];
            if (i) [e setFragmentTexture:targets[0] atIndex:0];
            else [e setScissorRect:(MTLScissorRect){3,5,w-10,h-16}];
            [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            [e endEncoding];
        }
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted || cb.error ||
            ![cb respondsToSelector:@selector(arcturusMergedPasses)] || [(id<MergeCount>)cb arcturusMergedPasses]) return NO;
        unsigned hits, actual;
        if (!fixedRoute(cb, label, want, blocks, &hits, &actual)) return NO;
        if (staging && !fixedCopy(q, targets, staging, 2, w, h, pitch)) return NO;
        for (unsigned i = 0; i < 2; ++i) {
            if (staging) memcpy(image.mutableBytes, (const char *)staging.contents + i*image.length, image.length);
            else {
                memset(image.mutableBytes, 0xa5, image.length);
                [targets[i] getBytes:image.mutableBytes bytesPerRow:pitch fromRegion:MTLRegionMake2D(0,0,w,h) mipmapLevel:0];
            }
            const struct fixedDiff d = fixedSeamDiff(image.bytes, w, h, flip, i);
            if (d.bad) {
                report("FAIL fixed seam %s flip=%u target=%u bad=%u first=%u,%u", label, flip, i, d.bad, d.first%w, d.first/w);
                return NO;
            }
        }
        report("fixed seam %s flip=%u passes=%u blocks=%u pixels=%u bad=0", label, flip, hits, actual, 2*w*h);
    }
    return YES;
}
