// SPDX-License-Identifier: MIT
// A screen-size target drawn in two parts with a small pass between them (CommandBuffer::setPassMerge, metal_merge). The
// parts must give the same pixels joined or not, and the small pass its own, in the three orders that matter:
//   feeds: the second part samples what the small pass drew in this frame;
//   reads: the small pass samples what the first part drew;
//   keeps: the first part samples the small target as the frame before left it, then the small pass draws it anew.
// Six frames, each with its own numbers: only automatic GMEM needs the first frame to learn. Every pixel compared.
static NSString *const mgSource =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "vertex float4 mg_full(uint i [[vertex_id]]) { return float4(float2(i&1u,i>>1u)*2.f-1.f,0.f,1.f); }\n"
    "vertex float4 mg_half(uint i [[vertex_id]]) { return float4(float2(i&1u,i>>1u)-.5f,0.f,1.f); }\n"
    "fragment half4 mg_tag(float4 p [[position]], constant uint &n [[buffer(0)]]) {\n"
    "  return half4(half3(float3(uint(p.x)&255u,uint(p.y)&255u,n&255u)/255.f),1.h); }\n"
    "fragment half4 mg_tint(half4 d [[color(0)]], texture2d<half> t [[texture(0)]], float4 p [[position]]) {\n"
    "  return half4(d.rg,t.read(uint2(p.xy)&31u).b,1.h); }\n"
    "fragment half4 mg_flat(constant uint &n [[buffer(0)]]) { return half4(0.h,0.h,half(float(n&255u)/255.f),1.h); }\n"
    "struct MgPair { half4 screen [[color(0)]]; half4 aux [[color(1)]]; };\n"
    "fragment MgPair mg_stamp(float4 p [[position]], constant uint &n [[buffer(0)]]) {\n"
    "  half g = half(uint(p.y)&1u);\n"
    "  return {half4(half(float(uint(p.x)&255u)/255.f),0.h,0.h,1.h), half4(g,half(n&1u),0.h,1.h)}; }\n"
    "fragment half4 mg_button(half4 d [[color(0)]], half4 a [[color(1)]], texture2d<half> t [[texture(0)]], float4 p [[position]]) {\n"
    "  return half4(d.r,a.r,t.read(uint2(p.xy)&255u).b,a.g); }\n"
    "fragment half4 mg_read(texture2d<half> t [[texture(0)]], float4 p [[position]]) { return t.read(uint2(p.xy)); }\n"
    "fragment half4 mg_copy(texture2d<half> t [[texture(0)]], float4 p [[position]]) { return t.read(uint2(p.xy)+uint2(8,4)); }\n";

@protocol MergeCount
- (NSUInteger)arcturusMergedPasses;
- (BOOL)arcturusMergeForcedGMEM;
@end

// Alternate a 320x320 half-float producer with one of twenty button composites.
// Each button has five disjoint bands, each a write then a fetch of colour zero.
// Separate textures permit all 19 joins. Updating alternating halves with Load
// requires the previous contents. Clearing the whole private texture instead
// allows renaming, but each composite must still see its own version.
enum { MgW = 1080, MgH = 2400, MgS = 320, MgButtons = 20, MgBands = 5 };

enum MgButtonMode { MgDistinct, MgLoad, MgRename, MgModeCount };

// The device exposes its unified backing as Shared. Check the storage bits
// requested by the application, which are also used for GPU-only allocation.
@protocol MgTextureOptions
- (MTLResourceOptions)unfilteredResourceOptions;
@end

// Sample the original object again in a later command buffer. The last clear
// and draw must survive both merging and release of the intermediate versions.
static id<MTLTexture> mgReadLast(id<MTLDevice> d, id<MTLCommandQueue> q, id<MTLLibrary> lib, id<MTLTexture> source)
{
    NSError *err = nil;
    MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
    p.vertexFunction = [lib newFunctionWithName:@"mg_full"];
    p.fragmentFunction = [lib newFunctionWithName:@"mg_read"];
    p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
    id<MTLRenderPipelineState> ps = [d newRenderPipelineStateWithDescriptor:p error:&err];
    if (!ps) {
        report("FAIL merge buttons-rename read pipeline=%ld", (long)err.code);
        return nil;
    }
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
        width:MgS height:MgS mipmapped:NO];
    t.storageMode = MTLStorageModeShared;
    t.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> copy = [d newTextureWithDescriptor:t];
    if (!copy) return nil;
    MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor renderPassDescriptor];
    r.colorAttachments[0].texture = copy;
    r.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    r.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:r];
    if (!e) return nil;
    [e setRenderPipelineState:ps];
    [e setFragmentTexture:source atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [e endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
        report("FAIL merge buttons-rename read status=%lu code=%ld", (unsigned long)cb.status, (long)cb.error.code);
        return nil;
    }
    return copy;
}

static unsigned mgBlue(unsigned i, unsigned x, enum MgButtonMode mode)
{
    const unsigned right = x >= MgS/2;
    if (right == (mode != MgDistinct && (i & 1u))) return 9 + 11*i;
    return mode == MgLoad && i ? 9 + 11*(i-1) : 0;
}

static BOOL mgButtonCheck(id<MTLDevice> d, id<MTLLibrary> lib, enum MgButtonMode mode, BOOL expectMerge, BOOL idleAux)
{
    static const MTLPixelFormat formats[] = {MTLPixelFormatBGRA8Unorm, MTLPixelFormatRGBA16Float, MTLPixelFormatR32Float};
    static const char *const stages[] = {"mg_flat", "mg_stamp", "mg_button"};
    const BOOL reuse = mode != MgDistinct;
    const char *name = idleAux ? "buttons-idle-aux" : mode == MgRename ? "buttons-rename" : reuse ? "buttons-reuse" : "buttons";
    id<MTLCommandQueue> q = [d newCommandQueue];
    id<MTLRenderPipelineState> ps[3] = {};
    id<MTLTexture> big[3] = {}, small[MgButtons] = {};
    const unsigned count = reuse ? 1 : MgButtons;
    NSMutableData *buf = [NSMutableData dataWithLength:MgW*MgH*8];
    if (!q || !buf) return NO;

    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    for (unsigned i = 0; i < 3; ++i) {
        NSError *err = nil;
        MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
        p.vertexFunction = [lib newFunctionWithName:@"mg_full"];
        p.fragmentFunction = [lib newFunctionWithName:@(stages[i])];
        if (!i) {
            p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
            if (idleAux) {
                p.colorAttachments[1].pixelFormat = MTLPixelFormatRGBA16Float;
                p.colorAttachments[1].writeMask = MTLColorWriteMaskNone;
            }
        } else for (unsigned k = 0; k < 3; ++k) {
            p.colorAttachments[k].pixelFormat = formats[k];
            if (k == 2 || (k == 1 && i == 2)) p.colorAttachments[k].writeMask = MTLColorWriteMaskNone;
        }
        if (!p.vertexFunction || !p.fragmentFunction || !(ps[i] = [d newRenderPipelineStateWithDescriptor:p error:&err])) {
            report("FAIL merge %s pipeline=%u code=%ld", name, i, (long)err.code);
            return NO;
        }
        MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:formats[i] width:MgW height:MgH mipmapped:NO];
        t.storageMode = MTLStorageModeShared;
        t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        if (!(big[i] = [d newTextureWithDescriptor:t])) return NO;
        // Distinct byte patterns expose both an unwanted store to an auxiliary
        // attachment and loss of the background around the buttons.
        memset(buf.mutableBytes, 0x3c+i, buf.length);
        const unsigned bytes = i == 1 ? 8 : 4, rows = i == 1 ? MgH/2 : MgH;
        for (unsigned y = 0; y < MgH; y += rows)
            [big[i] replaceRegion:MTLRegionMake2D(0,y,MgW,rows) mipmapLevel:0 withBytes:buf.bytes bytesPerRow:MgW*bytes];
        pass.colorAttachments[i].texture = big[i];
        pass.colorAttachments[i].loadAction = MTLLoadActionLoad;
        pass.colorAttachments[i].storeAction = MTLStoreActionStore;
    }
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float width:MgS height:MgS mipmapped:NO];
    t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    t.storageMode = mode == MgRename ? MTLStorageModePrivate : MTLStorageModeShared;
    for (unsigned i = 0; i < count; ++i) if (!(small[i] = [d newTextureWithDescriptor:t])) return NO;
    if (mode == MgRename) {
        id<MTLTexture> s = small[0];
        const MTLResourceOptions options = [s respondsToSelector:@selector(unfilteredResourceOptions)] ?
            [(id<MgTextureOptions>)s unfilteredResourceOptions] : s.resourceOptions;
        if ((options & MTLResourceStorageModeMask) != MTLResourceStorageModePrivate || s.heap ||
            s.textureType != MTLTextureType2D || s.sampleCount != 1 || s.mipmapLevelCount != 1 ||
            s.pixelFormat != MTLPixelFormatRGBA16Float || s.usage != t.usage || s.width != MgS || s.height != MgS) {
            report("FAIL merge %s texture options=%#lx usage=%#lx", name, (unsigned long)options, (unsigned long)s.usage);
            return NO;
        }
    }
    // As in the two button traces, bind another attachment at the
    // producer. This one must retain every byte through all 20 draws.
    id<MTLTexture> idle = nil;
    if (idleAux) {
        t.storageMode = MTLStorageModeShared;
        if (!(idle = [d newTextureWithDescriptor:t])) return NO;
        memset(buf.mutableBytes, 0x35, MgS*MgS*8);
        [idle replaceRegion:MTLRegionMake2D(0,0,MgS,MgS) mipmapLevel:0 withBytes:buf.bytes bytesPerRow:MgS*8];
    }
    if (mode == MgLoad) {
        memset(buf.mutableBytes, 0, MgS*MgS*8);
        [small[0] replaceRegion:MTLRegionMake2D(0,0,MgS,MgS) mipmapLevel:0 withBytes:buf.bytes bytesPerRow:MgS*8];
    }

    id<MTLCommandBuffer> cb = [q commandBuffer];
    if (![cb respondsToSelector:@selector(arcturusMergedPasses)]) return NO;
    for (unsigned i = 0; i < MgButtons; ++i) {
        id<MTLTexture> source = small[reuse ? 0 : i];
        MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor renderPassDescriptor];
        r.colorAttachments[0].texture = source;
        if (idle) {
            r.colorAttachments[1].texture = idle;
            r.colorAttachments[1].loadAction = MTLLoadActionLoad;
            r.colorAttachments[1].storeAction = MTLStoreActionStore;
        }
        r.colorAttachments[0].loadAction = mode == MgLoad ? MTLLoadActionLoad : MTLLoadActionClear;
        r.colorAttachments[0].clearColor = MTLClearColorMake(0,0,0,0);
        r.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:r];
        if (!e) return NO;
        const uint32_t mark = 9 + 11*i;
        [e setRenderPipelineState:ps[0]];
        [e setFragmentBytes:&mark length:sizeof(mark) atIndex:0];
        [e setScissorRect:(MTLScissorRect){reuse && (i & 1u) ? MgS/2 : 0,0,MgS/2,MgS}];
        [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
        [e endEncoding];

        e = [cb renderCommandEncoderWithDescriptor:pass];
        if (!e) return NO;
        const uint32_t seed = 253;
        [e setFragmentBytes:&seed length:sizeof(seed) atIndex:0];
        [e setFragmentTexture:source atIndex:0];
        for (unsigned j = 0; j < MgBands; ++j) {
            [e setScissorRect:(MTLScissorRect){(i%4)*270+15,(i/4)*480+90+j*60,240,60}];
            [e setRenderPipelineState:ps[1]];
            [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            [e setRenderPipelineState:ps[2]];
            [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
        }
        [e endEncoding];
    }
    [cb commit];
    [cb waitUntilCompleted];
    if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
        report("FAIL merge %s status=%lu code=%ld", name, (unsigned long)cb.status, (long)cb.error.code);
        return NO;
    }
    const unsigned joined = (unsigned)[(id<MergeCount>)cb arcturusMergedPasses];
    const unsigned want = expectMerge ? MgButtons-1 : 0;
    unsigned bad = 0, auxBad = 0, smallBad = 0;
    memset(buf.mutableBytes, 0xa5, buf.length);
    [big[0] getBytes:buf.mutableBytes bytesPerRow:MgW*4 fromRegion:MTLRegionMake2D(0,0,MgW,MgH) mipmapLevel:0];
    const uint8_t *b = buf.bytes;
    for (unsigned y = 0; y < MgH; ++y) for (unsigned x = 0; x < MgW; ++x, b += 4) {
        const bool inside = x%270 >= 15 && x%270 < 255 && y%480 >= 90 && y%480 < 390;
        const unsigned blue = mgBlue((y/480)*4+x/270, x & 255u, mode);
        const uint8_t pixel[] = {inside ? blue : 0x3c, inside ? (y & 1u) * 255u : 0x3c, inside ? x & 255u : 0x3c, inside ? 255 : 0x3c};
        if (memcmp(b,pixel,4) && !bad++)
            report("merge first %s xy=%u,%u got=%02x%02x%02x%02x want=%02x%02x%02x%02x", name, x,y,
                b[0],b[1],b[2],b[3],pixel[0],pixel[1],pixel[2],pixel[3]);
    }
    for (unsigned i = 1; i < 3; ++i) {
        const unsigned bytes = i == 1 ? 8 : 4, rows = i == 1 ? MgH/2 : MgH;
        for (unsigned y = 0; y < MgH; y += rows) {
            memset(buf.mutableBytes, 0xa5, buf.length);
            [big[i] getBytes:buf.mutableBytes bytesPerRow:MgW*bytes fromRegion:MTLRegionMake2D(0,y,MgW,rows) mipmapLevel:0];
            const uint8_t *v = buf.bytes;
            for (unsigned row = y; row < y+rows; ++row) for (unsigned x = 0; x < MgW; ++x, v += bytes) {
                const bool stamp = i == 1 && x%270 >= 15 && x%270 < 255 && row%480 >= 90 && row%480 < 390;
                const __fp16 expected[] = {(__fp16)(row&1u), 1, 0, 1};
                for (unsigned j = 0; j < bytes; ++j)
                    auxBad += v[j] != (stamp ? ((const uint8_t *)expected)[j] : 0x3c+i);
            }
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        id<MTLTexture> check = mode == MgRename ? mgReadLast(d, q, lib, small[0]) : small[i];
        if (!check) return NO;
        memset(buf.mutableBytes, 0xa5, MgS*MgS*8);
        [check getBytes:buf.mutableBytes bytesPerRow:MgS*8 fromRegion:MTLRegionMake2D(0,0,MgS,MgS) mipmapLevel:0];
        const __fp16 *s = buf.bytes;
        for (unsigned y = 0; y < MgS; ++y) for (unsigned x = 0; x < MgS; ++x, s += 4) {
            const unsigned blue = mgBlue(reuse ? MgButtons-1 : i, x, mode);
            if ((s[0] != 0 || s[1] != 0 || s[2] != (__fp16)(blue/255.f) || s[3] != (blue != 0)) && !smallBad++)
                report("merge first %s small=%u xy=%u,%u got=%g,%g,%g,%g blue=%u", name, i, x, y,
                    (double)s[0], (double)s[1], (double)s[2], (double)s[3], blue);
        }
    }
    if (idle) {
        memset(buf.mutableBytes, 0xa5, MgS*MgS*8);
        [idle getBytes:buf.mutableBytes bytesPerRow:MgS*8 fromRegion:MTLRegionMake2D(0,0,MgS,MgS) mipmapLevel:0];
        for (unsigned i = 0; i < MgS*MgS*8; ++i) auxBad += ((const uint8_t *)buf.bytes)[i] != 0x35;
    }
    report("merge %s pairs=%u d=10 f=5 bad=%u aux_bad_bytes=%u small_bad=%u joined=%u want=%u",
           name, (unsigned)MgButtons, bad, auxBad, smallBad, joined, want);
    return !bad && !auxBad && !smallBad && joined == want;
}

// ARC_ARGS is space-delimited after ArcFetch expands '+'. Reject repeated
// keys and partial process names, even if one token alone would enable it.
enum MgOption { MgOff, MgAll, MgNamed };
static enum MgOption mgOption(const char *args, const char *key)
{
    const char *space = " \t\r\n";
    const size_t k = strlen(key);
    enum MgOption result = MgOff;
    for (const char *p = args; p && *p; ) {
        p += strspn(p, space);
        const size_t n = strcspn(p, space);
        if (n >= k && !memcmp(p, key, k) && (n == k || p[k] == '=')) {
            if (result != MgOff) return MgOff;
            if (n == k+2 && p[k+1] == '1') result = MgAll;
            else if (n == k+1+strlen("ArcFetch") && !memcmp(p+k+1, "ArcFetch", strlen("ArcFetch"))) result = MgNamed;
            else return MgOff;
        }
        p += n;
    }
    return result;
}

static int runMergeCheck(id<MTLDevice> d, id<MTLCommandQueue> q)
{
    enum { W = 1080, H = 2400, S = 32, Frames = 6 };
    MTLCompileOptions *opts = [MTLCompileOptions new];
    opts.languageVersion = MTLLanguageVersion2_4;
    NSError *err = nil;
    id<MTLLibrary> lib = [d newLibraryWithSource:mgSource options:opts error:&err];
    id<MTLTexture> big[2], small = nil;
    id<MTLRenderPipelineState> pipes[5];
    static const char *const stages[5][2] = {{"mg_full", "mg_tag"}, {"mg_half", "mg_tint"}, {"mg_full", "mg_flat"}, {"mg_full", "mg_copy"}, {"mg_full", "mg_tint"}};
    if (!lib || !q) {
        report("FAIL merge setup=%ld", (long)err.code);
        return 1;
    }
    for (unsigned i = 0; i < 5; ++i) {
        MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
        p.vertexFunction = [lib newFunctionWithName:@(stages[i][0])];
        p.fragmentFunction = [lib newFunctionWithName:@(stages[i][1])];
        p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        if (!(pipes[i] = [d newRenderPipelineStateWithDescriptor:p error:&err])) {
            report("FAIL merge pipeline %u=%ld", i, (long)err.code);
            return 1;
        }
    }
    for (unsigned i = 0; i < 3; ++i) {
        MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:i < 2 ? W : S height:i < 2 ? H : S mipmapped:NO];
        t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        t.storageMode = MTLStorageModeShared;
        id<MTLTexture> made = [d newTextureWithDescriptor:t];
        if (!made) return 1;
        if (i < 2) big[i] = made;
        else small = made;
    }
    (void)big[1];
    static const char *const names[] = {"feeds", "reads", "keeps"};
    // Only feeds can join. Automatic routing learns on frame zero. Forced GMEM starts tiled.
    const char *own = getenv("ARC_ARGS");
    BOOL requestForced = NO;
    for (const char *p = own; p && *p;) {
        p += strspn(p, " \t\r\n");
        const size_t len = strcspn(p, " \t\r\n");
        const char key[] = "metal_fb=gmem:ArcFetch";
        if (len == sizeof(key)-1 && !memcmp(p,key,len)) requestForced = YES;
        p += len;
    }
    const enum MgOption merge = mgOption(own, "metal_merge");
    const bool asked = merge != MgOff;
    const bool rename = merge == MgNamed && mgOption(own, "metal_merge_rename") == MgNamed;
    NSMutableData *buf = [NSMutableData dataWithLength:W * H * 4];
    unsigned passed = 0;
    for (unsigned mode = 0; mode < 3; ++mode) @autoreleasepool {
        unsigned bad = 0, smallBad = 0, before = 0, joined = 0, want = 0, wrong = 0;
        BOOL forced = NO;
        for (unsigned f = 0; f < Frames; ++f) {
            const uint32_t tag = 17u + 40u*f + mode, mark = 200u - 23u*f;
            id<MTLCommandBuffer> cb = [q commandBuffer];
            for (unsigned part = 0; part < 3; ++part) {
                MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor renderPassDescriptor];
                r.colorAttachments[0].texture = part == 1 ? small : big[0];
                r.colorAttachments[0].loadAction = part == 1 ? MTLLoadActionDontCare : MTLLoadActionLoad;
                r.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:r];
                if (part == 0) {
                    [e setRenderPipelineState:pipes[0]];
                    [e setFragmentBytes:&tag length:sizeof(tag) atIndex:0];
                    for (unsigned i = 0; i < 3; ++i) [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                    if (mode == 2) {
                        [e setRenderPipelineState:pipes[4]];
                        [e setFragmentTexture:small atIndex:0];
                        [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                    }
                } else if (part == 1) {
                    [e setRenderPipelineState:pipes[mode == 1 ? 3 : 2]];
                    [e setFragmentBytes:&mark length:sizeof(mark) atIndex:0];
                    if (mode == 1) [e setFragmentTexture:big[0] atIndex:0];
                    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                } else {
                    [e setRenderPipelineState:pipes[mode == 2 ? 0 : 1]];
                    [e setFragmentBytes:&tag length:sizeof(tag) atIndex:0];
                    if (mode != 2) {
                        [e setFragmentTexture:small atIndex:0];
                    } else {
                        // (the corner alone, so that the first part's picture stays to be looked at)
                        [e setScissorRect:(MTLScissorRect){0, 0, 16, 16}];
                    }
                    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                }
                [e endEncoding];
            }
            [cb commit];
            [cb waitUntilCompleted];
            if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
                report("FAIL merge %s frame=%u status=%lu", names[mode], f, (unsigned long)cb.status);
                return 1;
            }
            if (![cb respondsToSelector:@selector(arcturusMergedPasses)] ||
                ![cb respondsToSelector:@selector(arcturusMergeForcedGMEM)]) {
                report("FAIL merge counter or routing query absent");
                return 1;
            }
            const BOOL route = [(id<MergeCount>)cb arcturusMergeForcedGMEM];
            if ((!route && requestForced) || (f && forced != route)) {
                report("FAIL merge route frame=%u forced=%d requested=%d", f, route, requestForced);
                return 1;
            }
            forced = route;
            const unsigned got = (unsigned)[(id<MergeCount>)cb arcturusMergedPasses];
            const unsigned expected = asked && mode == 0 && (forced || f != 0);
            report("merge frame=%u case=%s forced=%d joined=%u want=%u", f,names[mode],forced,got,expected);
            joined += got;
            want += expected;
            wrong += got != expected;
            [big[0] getBytes:buf.mutableBytes bytesPerRow:W*4 fromRegion:MTLRegionMake2D(0,0,W,H) mipmapLevel:0];
            const uint8_t *b = buf.bytes;
            for (unsigned y = 0; y < H; ++y) for (unsigned x = 0; x < W; ++x, b += 4) {
                unsigned blue = tag & 255u;
                const bool middle = x >= W/4 && x < W*3/4 && y >= H/4 && y < H*3/4;
                if (mode == 0 && middle) blue = mark & 255u;
                if (mode == 1 && middle) blue = tag & 255u;                      // (the small one copied it from here)
                if (mode == 2 && (x >= 16 || y >= 16)) blue = before & 255u;
                if (mode == 2 && f == 0 && (x >= 16 || y >= 16)) continue;     // (what the small target held at first)
                if (b[0] == (x & 255u) && b[1] == (y & 255u) && b[2] == blue && b[3] == 255) continue;
                if (!bad++) report("merge first %s frame=%u xy=%u,%u got=%02x%02x%02x%02x blue=%u", names[mode], f, x, y, b[0], b[1], b[2], b[3], blue);
            }
            uint8_t s[S*S*4];
            [small getBytes:s bytesPerRow:S*4 fromRegion:MTLRegionMake2D(0,0,S,S) mipmapLevel:0];
            for (unsigned y = 0; y < S; ++y) for (unsigned x = 0; x < S; ++x) {
                const uint8_t *v = s + 4*(y*S + x);
                if (mode == 1 ? v[0] != x + 8 || v[1] != y + 4 || v[2] != (tag & 255u) : v[2] != (mark & 255u)) ++smallBad;
            }
            before = mark;
        }
        report("merge %s frames=%u bad=%u small_bad=%u joined=%u want=%u wrong=%u", names[mode], (unsigned)Frames, bad, smallBad, joined, want, wrong);
        if (!bad && !smallBad && !wrong && joined == want) ++passed;
    }
    for (enum MgButtonMode mode = MgDistinct; mode < MgModeCount; ++mode) @autoreleasepool {
        const BOOL expectMerge = mode == MgDistinct ? asked : mode == MgRename && rename;
        BOOL ok = mgButtonCheck(d, lib, mode, expectMerge, NO);
        if (ok && mode == MgRename && rename) @autoreleasepool {
            ok = mgButtonCheck(d, lib, mode, YES, YES);
        }
        if (ok) ++passed;
        else report("FAIL merge buttons mode=%u", (unsigned)mode);
    }
    report("%s merge cases=%u/6", passed == 6 ? "PASS" : "FAIL", passed);
    return passed == 6 ? 0 : 1;
}
