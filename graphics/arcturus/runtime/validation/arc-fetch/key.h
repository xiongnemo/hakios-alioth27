// SPDX-License-Identifier: MIT
// Synthetic key stack. Keep the shader inputs explicit so e.g. the untextured,
// non-interpolating path has neither a varying nor a user of position.
#include "key_reference.h"

#define KEY_V "constant KeyData &k [[buffer(1)]]"
#define KEY_C "constant KeyData &k [[buffer(0)]]"
#define KEY_XY "float4 p [[position]], "
#define KEY_FB ", float4 dst [[color(0)]]"
#define KEY_T0 ", texture2d<float> t0 [[texture(0)]]"
#define KEY_T3 KEY_T0 ", texture2d<float> t1 [[texture(1)]], texture2d<float> t2 [[texture(2)]]"
#define KEY_OUT "return src*(1.f/255.f) + dst*(2.f/3.f); }\n"
#define KEY_PAIR(NAME, PARAMS, XY) \
    "fragment float4 kf_" NAME "(" PARAMS KEY_C KEY_FB ") { float4 src = shade(k, " XY "); " KEY_OUT \
    "fragment float4 kf_" NAME "fix(" PARAMS KEY_C ") { return shade(k, " XY ")*(1.f/255.f); }\n"
#define KEY_PS "KP v [[stage_in]], "
#define KEY_LS "KL v [[stage_in]], "
#define KEY_COMBO "float2(v.uv.x, v.pos.y-k.r.y)"
#define KEY_F "float4 src = shade(k, p.xy-k.r.xy); "
#define KEY_UV "constexpr sampler smp(filter::linear); float2 sz = float2(1080.f,2400.f); "
static NSString *const keySource =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct KeyData { float4 r, c, knobs; };\n"
    "struct KP { float4 pos [[position]]; float2 uv; };\n"
    "struct KL { float4 pos [[position]]; float2 uv [[center_no_perspective]]; };\n"
    "inline float2 corner(uint i) { return float2(i & 1u, i >> 1u); }\n"
    "inline float4 kp_clip(float2 q) { return float4(q*float2(2.f/1080.f,-2.f/2400.f)+float2(-1.f,1.f),0.5f,1.f); }\n"
    "vertex float4 kv(uint i [[vertex_id]], " KEY_V ") { return kp_clip(k.r.xy+corner(i)*k.r.zw); }\n"
    "vertex KP kvp(uint i [[vertex_id]], " KEY_V ") { float2 u=corner(i)*k.r.zw; return {kp_clip(k.r.xy+u),u}; }\n"
    "vertex KL kvl(uint i [[vertex_id]], " KEY_V ") { float2 u=corner(i)*k.r.zw; return {kp_clip(k.r.xy+u),u}; }\n"
    "fragment float4 kf_seed(float4 p [[position]]) { return float4(float2((uint2(p.xy)>>4u)&1u),0.f,1.f); }\n"
    "inline float4 shade(" "constant KeyData &k, float2 u) {"
    " float2 h=step(0.5f*k.r.zw,u); return k.c + float4(8.f*h.x,12.f*h.y,0.f,0.f); }\n"
    "fragment float4 kf_fixed(" KEY_C ") { return shade(k,k.knobs.xy)*(1.f/255.f); }\n"
    "fragment float4 kf_fetch(" KEY_C KEY_FB ") { float4 src=shade(k,k.knobs.xy); " KEY_OUT
    KEY_PAIR("per",   KEY_PS, "v.uv")
    KEY_PAIR("lin",   KEY_LS, "v.uv")
    KEY_PAIR("xy",    KEY_XY, "p.xy-k.r.xy")
    KEY_PAIR("perxy", KEY_PS, KEY_COMBO)
    KEY_PAIR("linxy", KEY_LS, KEY_COMBO)
    "fragment float4 kf_one(" KEY_XY KEY_C KEY_FB KEY_T0 ") { " KEY_F KEY_UV
    " src.b += 3.f*t0.sample(smp,p.xy/sz).r; " KEY_OUT
    "fragment float4 kf_three(" KEY_XY KEY_C KEY_FB KEY_T3 ") { " KEY_F KEY_UV
    " src.b += 3.f*t0.sample(smp,p.xy/sz).r + 5.f*t1.sample(smp,(p.xy+float2(0,7))/sz).g"
    " + 7.f*t2.sample(smp,(p.xy+float2(11,0))/sz).r; " KEY_OUT
    // One binary, three loop counts. Unknown multiplier and addend keep the
    // dependent FMAs live. Count requested arithmetic separately from loop control.
    "fragment float4 kf_alu(" KEY_XY KEY_C KEY_FB ") { " KEY_F
    " float a = step(0.5f*k.r.z, p.x-k.r.x);"
    " for (uint i=0; i<uint(k.knobs.x); ++i) {"
    " a=fma(a,k.knobs.y,k.knobs.z); a=fma(a,k.knobs.y,k.knobs.z);"
    " a=fma(a,k.knobs.y,k.knobs.z); a=fma(a,k.knobs.y,k.knobs.z); a=fma(a,k.knobs.y,k.knobs.z); }"
    " src.b += 4.f*(a-k.knobs.w); " KEY_OUT
    "fragment float4 kf_deriv(" KEY_XY KEY_C KEY_FB ") { " KEY_F "src.b += 4.f*dfdx(p.x); " KEY_OUT
    "fragment float4 kf_kill(" KEY_XY KEY_C KEY_FB ") { " KEY_F
    " if (p.x-k.r.x < k.knobs.x) discard_fragment(); " KEY_OUT;
#undef KEY_V
#undef KEY_C
#undef KEY_XY
#undef KEY_FB
#undef KEY_T0
#undef KEY_T3
#undef KEY_OUT
#undef KEY_PAIR
#undef KEY_PS
#undef KEY_LS
#undef KEY_COMBO
#undef KEY_F
#undef KEY_UV

static id<MTLRenderPipelineState> keyPipe(id<MTLDevice> d, id<MTLLibrary> lib, const struct keyCase *c)
{
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [lib newFunctionWithName:c ? @(c->vs) : @"kv"];
    pd.fragmentFunction = [lib newFunctionWithName:c ? @(c->fs) : @"kf_seed"];
    MTLRenderPipelineColorAttachmentDescriptor *a = pd.colorAttachments[0];
    a.pixelFormat = MTLPixelFormatBGRA8Unorm;
    if (c && c->fixed) {
        a.blendingEnabled = YES;
        a.sourceRGBBlendFactor = a.sourceAlphaBlendFactor = MTLBlendFactorOne;
        a.destinationRGBBlendFactor = a.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    }
    NSError *err = nil;
    id<MTLRenderPipelineState> state = pd.vertexFunction && pd.fragmentFunction ?
        [d newRenderPipelineStateWithDescriptor:pd error:&err] : nil;
    if (!state) report("FAIL key pipeline case=%s code=%ld", c ? c->label : "seed", (long)err.code);
    return state;
}

static BOOL keyDone(id<MTLCommandBuffer> cb)
{
    if (!cb) return NO;
    [cb commit];
    [cb waitUntilCompleted];
    if (cb.status == MTLCommandBufferStatusCompleted && !cb.error) return YES;
    report("FAIL key status=%lu code=%ld", (unsigned long)cb.status, (long)cb.error.code);
    return NO;
}

static id<MTLRenderCommandEncoder> keyBegin(id<MTLCommandBuffer> cb, id<MTLTexture> t, BOOL seed)
{
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = t;
    pass.colorAttachments[0].loadAction = seed ? MTLLoadActionDontCare : MTLLoadActionLoad;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    return [cb renderCommandEncoderWithDescriptor:pass];
}

static BOOL keyBlit(id<MTLCommandQueue> q, id<MTLTexture> src, id<MTLTexture> dst)
{
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
    if (!b) return NO;
    [b copyFromTexture:src sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
             sourceSize:MTLSizeMake(KeyW,KeyH,1) toTexture:dst destinationSlice:0 destinationLevel:0
             destinationOrigin:MTLOriginMake(0,0,0)];
    [b endEncoding];
    return keyDone(cb);
}

static BOOL keyReset(id<MTLCommandQueue> q, id<MTLRenderPipelineState> seed,
                     id<MTLTexture> const *textures, unsigned n)
{
    id<MTLCommandBuffer> cb = [q commandBuffer];
    const float data[12] = {0,0,KeyW,KeyH};
    for (unsigned i = 0; i < n; ++i) {
        id<MTLRenderCommandEncoder> e = keyBegin(cb, textures[i], YES);
        if (!e) return NO;
        [e setRenderPipelineState:seed];
        [e setVertexBytes:data length:sizeof(data) atIndex:1];
        [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
        [e endEncoding];
    }
    return keyDone(cb);
}

static BOOL keyBatch(id<MTLCommandQueue> q, id<MTLRenderPipelineState> state, const struct keyCase *c,
                     id<MTLTexture> const *targets, id<MTLTexture> const *inputs, struct glassTime *sample,
                     unsigned round)
{
    id<MTLCommandBuffer> cb = [q commandBuffer];
    if (![(id)cb respondsToSelector:@selector(arcturusMergeForcedGMEM)] ||
        ![(id<MergeCount>)cb arcturusMergeForcedGMEM]) return NO;
    for (unsigned t = 0; t < keyPasses(c); ++t) {
        id<MTLRenderCommandEncoder> e = keyBegin(cb, targets[t], NO);
        if (!e) return NO;
        [e setRenderPipelineState:state];
        if (c->op == KTex || c->op == KSnap || c->op == KMulti)
            for (unsigned i = 0; i < c->count; ++i)
                [e setFragmentTexture:inputs[c->op == KSnap ? 3 : c->op == KMulti ? i : 0] atIndex:i];
        for (unsigned j = 0; j < keyDraws(c); ++j) {
            const struct keyBox b = keyBoxAt(c, t, j);
            float data[12] = {b.x,b.y,b.side,b.side,11+5*b.layer,19+4*b.layer,7+3*b.layer,85};
            if (c->op == KAlu) {
                data[8] = c->count/5;
                data[9] = data[10] = 1;
                data[11] = c->count-1;
            } else if (c->op == KKill && c->count) data[8] = b.side/2;
            [e setVertexBytes:data length:sizeof(data) atIndex:1];
            [e setFragmentBytes:data length:sizeof(data) atIndex:0];
            [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
        }
        [e endEncoding];
    }
    if (!keyDone(cb) || [(id<MergeCount>)cb arcturusMergedPasses]) return NO;
    if (!sample) return YES;
    NSString *perf = [(id)cb respondsToSelector:@selector(arcturusPerf)] ? [(id<FillPerf>)cb arcturusPerf] : nil;
    if (!glassReadTime(perf.UTF8String, sample)) {
        report("FAIL key counters case=%s r=%u", c->label, round);
        return NO;
    }
    report("key case=%s r=%u us=%.2f cyc=%llu", c->label, round, sample->us, (unsigned long long)sample->cycles);
    if (round == 3) report("key perf case=%s %.177s", c->label, perf.UTF8String);
    return YES;
}

static int runKey(id<MTLDevice> dev, id<MTLCommandQueue> q, BOOL unordered)
{
    const char *args = getenv("ARC_ARGS");
    if (!args || !strstr(args,"metal_perfctr=ArcFetch") || !strstr(args,"metal_gmem_split=ArcFetch") ||
        !strstr(args,"metal_gmem_off=512") || !strstr(args,"metal_fs_wave=256") || !strstr(args,"metal_sync_prog=0") ||
        (unordered ? !strstr(args,"metal_regs=80a0:0/18") : strstr(args,"metal_regs=") != NULL)) {
        report("FAIL key arguments");
        return 1;
    }
    report("key begin %s 1080x2400 warm=1 rounds=6 ordered-pixels=full unordered-pixels=UNSAFE",
           unordered ? "unordered" : "ordered");
    NSError *error = nil;
    id<MTLLibrary> lib = [dev newLibraryWithSource:keySource options:nil error:&error];
    if (!lib || !q) {
        report("FAIL key library code=%ld", (long)error.code);
        return 1;
    }
    id<MTLRenderPipelineState> seed = keyPipe(dev, lib, NULL);
    if (!seed) return 1;
    id<MTLTexture> targets[KeyTargets] = {}, inputs[4] = {};
    id<MTLTexture> readback = unordered ? nil : fillTarget(dev, MTLStorageModeShared);
    for (unsigned i = 0; i < (unordered ? 1u : KeyTargets+4u); ++i) {
        id<MTLTexture> t = fillTarget(dev, MTLStorageModePrivate);
        if (![t respondsToSelector:@selector(arcturusSplitCompressed)] ||
            ![(id<SplitCheck>)t arcturusSplitCompressed]) {
            report("FAIL key UBWC target=%u", i);
            return 1;
        }
        if (i < KeyTargets) targets[i] = t;
        else inputs[i-KeyTargets] = t;
    }
    // Never bind a texture for filtered sampling while rendering into it.
    // One explicit immutable pre-pass snapshot. The live destination is read
    // only through [[color(0)]]. No copy or readback enters the timed CB.
    if (!unordered && (!readback || [(id<SplitCheck>)readback arcturusSplitCompressed] ||
        !keyReset(q, seed, inputs, 3) || !keyReset(q, seed, targets, 1) ||
        !keyBlit(q, targets[0], inputs[3]))) {
        report("FAIL key snapshot setup");
        return 1;
    }
    if (!unordered) report("key UBWC=1 copies=outside reason=immutable-prepass-and-pixel-check bytes-each=%u", KeyBytes);
    NSMutableData *got = [NSMutableData dataWithLength:KeyBytes], *ref = [NSMutableData dataWithLength:KeyBytes];
    if (!got || !ref) return 1;
    unsigned failed = 0;
    const unsigned count = unordered ? 1 : KeyOrdered;
    for (unsigned k = 0; k < count; ++k) @autoreleasepool {
        const struct keyCase *c = &keyCases[unordered ? KeyOrdered : k];
        id<MTLRenderPipelineState> state = keyPipe(dev, lib, c);
        if (!state) { ++failed; continue; }
        double times[KeyRounds], cycles[KeyRounds];
        BOOL valid = YES;
        for (unsigned r = 0; r <= KeyRounds; ++r) @autoreleasepool {
            struct glassTime sample;
            if (!keyReset(q, seed, targets, keyPasses(c)) ||
                !keyBatch(q, state, c, targets, inputs, r ? &sample : NULL, r)) {
                report("FAIL key execution case=%s r=%u", c->label, r);
                valid = NO;
                break;
            }
            if (r) {
                times[r-1] = sample.us;
                cycles[r-1] = (double)sample.cycles;
            }
        }
        if (!valid) { ++failed; continue; }
        unsigned bad = 0, worst = 0;
        if (!unordered) for (unsigned t = 0; t < keyPasses(c); ++t) {
            if (!keyBlit(q, targets[t], readback)) {
                report("FAIL key readback case=%s t=%u", c->label, t);
                return 1;
            }
            memset(got.mutableBytes, 0xcd, KeyBytes);
            [readback getBytes:got.mutableBytes bytesPerRow:KeyW*4 fromRegion:MTLRegionMake2D(0,0,KeyW,KeyH) mipmapLevel:0];
            keyExpected(ref.mutableBytes, c, t);
            bad += keyCompare(got.bytes, ref.bytes, &worst);
        }
        double med = keyMedian6(cycles);
        report("key total case=%s ref=%s px=%u us=%.2f cyc=%.1f ppc=%.3f bad=%d max=%d",
               c->label, c->ref, KeyPixels, keyMedian6(times), med, KeyPixels/med,
               unordered ? -1 : (int)bad, unordered ? -1 : (int)worst);
        if (bad) ++failed;
    }
    report("%s key %s cases=%u", failed ? "FAIL" : "PASS", unordered ? "unordered" : "ordered", count);
    return failed != 0;
}
