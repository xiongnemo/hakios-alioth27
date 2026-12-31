// SPDX-License-Identifier: MIT
// K40 mixed-precision framebuffer fetch through the system Metal device.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/sysctl.h>
#include "recovery.h"
#include "reference.h"

static const MTLPixelFormat formats[Targets] = {MTLPixelFormatRGBA16Float, MTLPixelFormatRG32Float, MTLPixelFormatRGBA16Float};
static const unsigned start[Targets] = {0, 4, 6};
static const char *const names[StepCount] = {"arc_seed", "arc_green", "arc_fetch", "arc_light", "arc_fixed", "arc_manual",
    "arc_cov_rg", "arc_cov_cut", "arc_cov_mrt"};
static id<MTLTexture> target[Targets], input[4];
static id<MTLRenderPipelineState> programs[StepCount];

static void report(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void report(const char *fmt, ...)
{
    char message[216], line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof(message), fmt, ap);
    va_end(ap);
    int n = snprintf(line, sizeof(line), "ArcFetch[%d] %s\n", getpid(), message);
    if (n > 0 && (size_t)n < sizeof(line)) write(STDERR_FILENO, line, (size_t)n);
}

static NSString *const shader =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "vertex float4 arc_vertex(uint id [[vertex_id]]) {\n"
    "  return float4(float2((id << 1) & 2u, id & 2u) * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n"
    "struct Triple { half4 a [[color(0)]]; float2 b [[color(1)]]; half4 c [[color(2)]]; };\n"
    "struct Mask { float2 b [[color(1)]]; };\n"
    "fragment Triple arc_seed() {\n"
    "  return {half4(.125h,.25h,.375h,.75h),float2(.8125f,.375f),half4(.5h,.625h,.25h,.5h)};\n"
    "}\n"
    "fragment Mask arc_green() { return {float2(.5f,-.0625f)}; }\n"
    "fragment half4 arc_light() { return half4(.25h,.125h,.0625h,.25h); }\n"
    "fragment Triple arc_fetch(half4 a0 [[color(0)]], half4 c0 [[color(2)]], float2 b [[color(1)]],\n"
    "    texture2d<float,access::read> t0 [[texture(0)]], texture2d<float,access::read> t1 [[texture(1)]],\n"
    "    texture2d<float,access::read> t2 [[texture(2)]], texture2d<float,access::read> t3 [[texture(3)]]) {\n"
    "  float4 a = float4(a0), c = float4(c0);\n"
    "  float4 v = float4(t0.read(uint2(0)).x,t1.read(uint2(0)).x,t2.read(uint2(0)).x,t3.read(uint2(0)).x);\n"
    "  float4 outA = a * .5f + float4(c.r + b.r, b.g + v.y, c.b + v.z, 2.f*c.a) * .25f;\n"
    "  float2 outB = b * .5f + float2(v.x + a.r, v.w + c.r) * .25f;\n"
    "  float4 outC = float4(c.g, a.b, (c.a + b.r) * .5f, (c.b + a.g) * .5f);\n"
    "  return {half4(outA), outB, half4(outC)};\n"
    "}\n";

// Target 1 is fetched without being exported. The fixed-function path
// emits a premultiplied source. The shader path fetches the destination
// as well and performs source-over with a different source colour.
static NSString *const switchShader =
    @"fragment half4 arc_fixed(float2 b [[color(1)]]) {\n"
    "  return half4(b.r * .5f, b.g * .5f, .125f, .5f);\n"
    "}\n"
    "fragment half4 arc_manual(float2 b [[color(1)]], half4 a [[color(0)]]) {\n"
    "  float4 src = float4(b.g * .5f, .25f, b.r * .5f, .5f);\n"
    "  return half4(src + float4(a) * (1.f - src.a));\n"
    "}\n";

static NSString *const coverageShader =
    @"fragment Mask arc_cov_rg() { return {float2(.75f,.25f)}; }\n"
    "fragment half4 arc_cov_cut(float2 b [[color(1)]]) {\n"
    "  if (b.r < .5f) discard_fragment();\n"
    "  return half4(float4(b.r,b.g,.25f,1.f) * (b.r-b.g));\n"
    "}\n"
    "fragment Triple arc_cov_mrt(half4 a [[color(0)]], half4 c [[color(2)]], float2 b [[color(1)]]) {\n"
    "  if (b.r < .5f) discard_fragment();\n"
    "  return {half4(mix(float4(a),float4(c),b.r-b.g)), b, c};\n"
    "}\n";

static BOOL setup(id<MTLDevice> device, BOOL switches, BOOL cover)
{
    for (unsigned i = 0; i < Targets; ++i) {
        MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:formats[i]
            width:Width height:Height mipmapped:NO];
        desc.storageMode = MTLStorageModeShared;
        desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
        target[i] = [device newTextureWithDescriptor:desc];
        if (!target[i]) return NO;
    }
    for (unsigned i = 0; i < 4; ++i) {
        MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR32Float
            width:1 height:1 mipmapped:NO];
        desc.storageMode = MTLStorageModeShared;
        desc.usage = MTLTextureUsageShaderRead;
        input[i] = [device newTextureWithDescriptor:desc];
        if (!input[i]) return NO;
        [input[i] replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&inputs[i] bytesPerRow:4];
    }
    MTLCompileOptions *opts = [MTLCompileOptions new];
    opts.languageVersion = MTLLanguageVersion2_4;
    NSError *error = nil;
    NSString *source = switches ? [shader stringByAppendingString:switchShader] : shader;
    if (cover) source = [source stringByAppendingString:coverageShader];
    id<MTLLibrary> lib = [device newLibraryWithSource:source options:opts error:&error];
    if (!lib) {
        report("FAIL library code=%ld", (long)error.code);
        return NO;
    }
    for (unsigned op = 0; op < (cover ? StepCount : switches ? CoverRG : FixedOver); ++op) {
        if (cover && op != Green && op < CoverRG) continue;
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [lib newFunctionWithName:@"arc_vertex"];
        d.fragmentFunction = [lib newFunctionWithName:[NSString stringWithUTF8String:names[op]]];
        if (!d.vertexFunction || !d.fragmentFunction) {
            report("FAIL entry=%s", names[op]);
            return NO;
        }
        for (unsigned i = 0; i < Targets; ++i) {
            MTLRenderPipelineColorAttachmentDescriptor *c = d.colorAttachments[i];
            c.pixelFormat = formats[i];
            c.writeMask = i == 1 ? MTLColorWriteMaskRed | MTLColorWriteMaskGreen : MTLColorWriteMaskAll;
            if (((op == Green || op == CoverRG) && i != 1) ||
                ((op == Light || op == FixedOver || op == ShaderOver || op == Cut) && i != 0))
                c.writeMask = MTLColorWriteMaskNone;
            if ((op == Green && i == 1) || ((op == Light || op == FixedOver) && i == 0)) {
                if (op == Green) c.writeMask = MTLColorWriteMaskGreen;
                c.blendingEnabled = YES;
                c.rgbBlendOperation = c.alphaBlendOperation = MTLBlendOperationAdd;
                c.sourceRGBBlendFactor = c.sourceAlphaBlendFactor = MTLBlendFactorOne;
                c.destinationRGBBlendFactor = c.destinationAlphaBlendFactor =
                    op == Green ? MTLBlendFactorOne : MTLBlendFactorOneMinusSourceAlpha;
            }
        }
        error = nil;
        programs[op] = [device newRenderPipelineStateWithDescriptor:d error:&error];
        if (!programs[op]) {
            report("FAIL pipeline=%s code=%ld", names[op], (long)error.code);
            return NO;
        }
    }
    return YES;
}

static BOOL encode(id<MTLCommandBuffer> cb, const struct plan *test, unsigned first, unsigned end)
{
    const struct pixel clear = initial(test);
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    for (unsigned i = 0; i < Targets; ++i) {
        MTLRenderPassColorAttachmentDescriptor *a = pass.colorAttachments[i];
        a.texture = target[i];
        a.storeAction = test == &coverage[CovDrop] && i ? MTLStoreActionDontCare : MTLStoreActionStore;
        a.loadAction = first ? MTLLoadActionLoad : MTLLoadActionClear;
        const float *v = clear.v + start[i];
        a.clearColor = MTLClearColorMake(v[0], v[1], i == 1 ? 0 : v[2], i == 1 ? 1 : v[3]);
    }
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
    if (!enc) return NO;
    for (unsigned i = first; i < end; ++i) {
        const struct draw d = test->draws[i];
        const struct box r = boxes[d.box];
        [enc setRenderPipelineState:programs[d.op]];
        [enc setScissorRect:(MTLScissorRect){r.x, r.y, r.w, r.h}];
        if (d.op == Fetch) for (unsigned n = 0; n < 4; ++n) [enc setFragmentTexture:input[n] atIndex:n];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }
    [enc endEncoding];
    return YES;
}

static BOOL verify(const struct plan *test)
{
    // Shared, one-level, uncompressed textures. Read them directly after completion, without an R2D conversion.
    static unsigned char bytes[Width * Height * 8];
    unsigned bad[Targets] = {0};
    for (unsigned i = 0; i < Targets; ++i) {
        if (test == &coverage[CovDrop] && i) continue; // never read back a discarded store
        memset(bytes, 0xee, sizeof(bytes));
        [target[i] getBytes:bytes bytesPerRow:Width * 8 fromRegion:MTLRegionMake2D(0, 0, Width, Height) mipmapLevel:0];
        for (unsigned y = 0; y < Height; ++y) {
            for (unsigned x = 0; x < Width; ++x) {
                const struct pixel want = reference(test, x, y);
                const unsigned char *p = bytes + (y * Width + x) * 8;
                for (unsigned c = 0; c < (i == 1 ? 2u : 4u); ++c) {
                    float got;
                    if (i == 1) {
                        memcpy(&got, p + 4 * c, 4);
                    } else {
                        __fp16 half;
                        memcpy(&half, p + 2 * c, 2);
                        got = half;
                    }
                    const float expected = want.v[start[i] + c];
                    if (isfinite(got) && got == expected) continue;
                    if (bad[i]++ == 0) {
                        report("mismatch case=%s rt=%u xy=%u,%u ch=%u got=%.8g want=%.8g", test->name, i, x, y, c, got, expected);
                    }
                    break;
                }
            }
        }
    }
    if (test == &coverage[CovDrop]) {
        report("%s case=%s bad=%u stored=1 pixels=%u", bad[0] ? "FAIL" : "PASS", test->name, bad[0], Width * Height);
        return !bad[0];
    }
    BOOL ok = !bad[0] && !bad[1] && !bad[2];
    report("%s case=%s bad=%u,%u,%u pixels=%u", ok ? "PASS" : "FAIL", test->name, bad[0], bad[1], bad[2], Width * Height);
    return ok;
}

#include "layers.h"
#include "tile_load.h"
#include "xy_check.h"
#include "merge_check.h"
#include "split_check.h"
#include "cover.h"
#include "alpha_view.h"
#include "prim_order.h"
#include "winding.h"
#include "fill.h"
#include "glass.h"
#include "glass_check.h"
#include "fixed.h"
#include "around.h"
#include "tiles.h"
#include "key.h"
#include "xy_fill.h"
#include "same_fill.h"

int main(int argc, char **argv)
{
    @autoreleasepool {
        enum recoveryRequest request = recoveryRequested(argc, argv, getenv("ARC_ARGS"));
        if (request == RecoverySkip) {
            report("SKIP recovery requires explicit one-shot arguments and no inherited ARC_ARGS");
            return RecoverySkipped;
        }
        if (request == RecoveryOnce) {
            char boot[4096];
            size_t n = sizeof(boot);
            if (sysctlbyname("kern.bootargs", boot, &n, NULL, 0) || n > sizeof(boot) || !recoveryBoot(boot, n)) {
                report("SKIP recovery missing unique adreno_recover=1 in kern.bootargs");
                return RecoverySkipped;
            }
            fixedRecovery = YES;
            --argc;
            report("recovery boot adreno_recover=1");
        }
        // ... --args ARGS after any mode: the settings of this process, '+' for a space, before Metal is first asked for
        if (argc > 2 && strcmp(argv[argc - 2], "--args") == 0) {
            char own[256];
            if (strlcpy(own, argv[argc - 1], sizeof(own)) >= sizeof(own)) return 2;
            for (char *p = own; *p; ++p) if (*p == '+') *p = ' ';
            if (setenv("ARC_ARGS", own, 1)) return 2;
            argc -= 2;
        }
        BOOL switches = argc == 2 && strcmp(argv[1], "--switch") == 0;
        BOOL layers = argc == 2 && strcmp(argv[1], "--layers") == 0;
        BOOL alphaView = argc == 2 && strcmp(argv[1], "--alpha-view") == 0;
        BOOL covered = argc == 2 && strcmp(argv[1], "--cover") == 0;
        BOOL xy = argc == 2 && strcmp(argv[1], "--xy-check") == 0;
        BOOL glassCheckMode = argc == 2 && strcmp(argv[1], "--glass-check") == 0;
        if (glassCheckMode && !getenv("ARC_ARGS")) setenv("ARC_ARGS", "metal_glass_fold=ArcFetch", 1);
        BOOL split = argc == 2 && strcmp(argv[1], "--split-check") == 0;
        if (split && !getenv("ARC_ARGS")) setenv("ARC_ARGS", "metal_gmem_split=ArcFetch metal_merge=0", 1);
        if (split && mgOption(getenv("ARC_ARGS"), "metal_merge") != MgOff) {
            report("FAIL split and merge are exclusive, repeat --split-check with metal_merge=0");
            return 2;
        }
        BOOL merge = argc == 2 && strcmp(argv[1], "--merge-check") == 0;
        BOOL cover = argc == 2 && strcmp(argv[1], "--coverage") == 0;
        if (argc == 2 && strcmp(argv[1], "--tile-load") == 0) return runTileLoad();
        BOOL order = argc == 2 && strcmp(argv[1], "--prim-order") == 0;
        BOOL winding = argc == 2 && strcmp(argv[1], "--winding") == 0;
        BOOL unorm = argc == 2 && strcmp(argv[1], "--winding-u8") == 0;
        BOOL init = unorm || (argc == 2 && strcmp(argv[1], "--winding-init") == 0);
        // --fill VARIANT ARGS: the settings of this process, '+' for a space, before Metal is first asked for
        BOOL key = (argc == 3 || argc == 4) && !strcmp(argv[1], "--fill") &&
            (!strcmp(argv[2], "key") || !strcmp(argv[2], "key-unordered"));
        BOOL unordered = key && !strcmp(argv[2], "key-unordered");
        BOOL fixed = (argc == 3 || argc == 4) && !strcmp(argv[1], "--fill") &&
            (!strcmp(argv[2], "fixed") || !strcmp(argv[2], "fixed16"));
        BOOL around = (argc == 3 || argc == 4) && !strcmp(argv[1], "--fill") && !strcmp(argv[2], "around");
        BOOL xyFill = (argc == 3 || argc == 4) && !strcmp(argv[1], "--fill") && !strcmp(argv[2], "xy");
        BOOL sameFill = (argc == 3 || argc == 4) && !strcmp(argv[1], "--fill") && !strcmp(argv[2], "same");
        BOOL fill = sameFill || xyFill || key || fixed || around || (argc == 4 && strcmp(argv[1], "--fill") == 0);
        if (fill) {
            char own[256];
            if (sameFill && argc == 3) {
                strlcpy(own, SAME_FILL_ARGS, sizeof(own));
            } else if ((key || xyFill) && argc == 3) {
                strlcpy(own, "metal_fb=gmem:ArcFetch+metal_perfctr=ArcFetch+metal_sync_prog=0+metal_gmem_off=512+metal_fs_wave=256+metal_gmem_split=ArcFetch", sizeof(own));
                if (unordered) strlcat(own, "+metal_regs=80a0:0/18", sizeof(own));
            } else {
                const char *args = argc == 4 ? argv[3] : getenv("ARC_ARGS");
                if (!args || strlcpy(own, args, sizeof(own)) >= sizeof(own)) return 2;
            }
            for (char *p = own; *p; ++p) if (*p == '+') *p = ' ';
            if (around && !aroundArgs(own, sizeof(own))) {
                report("FAIL around requires sysmem, explicit clear_around and isolated layout probe");
                return 2;
            }
            if (fixed && !fixedArgs(own, sizeof(own), argv[2])) {
                report("FAIL fixed arguments or layout probe");
                return 2;
            }
            if (setenv("ARC_ARGS", own, 1)) return 2;
        }
        if (argc != 1 && !covered && !xy && !merge && !split && !glassCheckMode && !fill && !init && !switches && !layers && !alphaView && !cover && !order && !winding) {
            report("FAIL usage ArcFetch [--cover|--xy-check|--merge-check|--split-check|--glass-check|--tile-load|--switch|--layers|--alpha-view|--coverage|--prim-order|--winding|--winding-init|--winding-u8|--fill VARIANT ARGS]");
            return 2;
        }
        const unsigned count = cover ? CoverageCount : switches ? Trials : FixedOnly;
        report("%s", glassCheckMode ? "begin glass-check" : covered ? "begin cover" : xy ? "begin xy" : merge ? "begin merge" : split ? "begin split" : fill ? "begin fill" : unorm ? "begin winding-u8" : init ? "begin winding-init" : winding ? "begin winding" : order ? "begin prim-order" : cover ? "begin coverage" : alphaView ? "begin alpha-view" : layers ? "begin layers" : switches ? "begin switch" : "begin");
        const unsigned timeout = key ? (unordered ? 20 : 100) : 120;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, timeout * NSEC_PER_SEC),
            dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
                report("FAIL timeout %us", timeout);
                _exit(2);
            });
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (![device.name hasPrefix:@"Adreno 650 ("] || ![device.name containsString:@"Arcturus"]) {
            report("FAIL device");
            return 1;
        }
        id<MTLCommandQueue> q = [device newCommandQueue];
        if (covered) return runCover(device, q);
        if (xy) return runXYCheck(device, q);
        if (merge) return runMergeCheck(device, q);
        if (split) return runSplitCheck(device);
        if (glassCheckMode) return runGlassCheck(device, q);
        if (sameFill) return runSameFill(device, q);
        if (xyFill) return runXYFill(device, q);
        if (key) return runKey(device, q, unordered);
        if (fill && argv[2][0] == 'm') return runTiles(device, q, argv[2]);
        if (fill && argv[2][0] == 'n') return runMixed(device, q, argv[2]);
        if (fill && !strcmp(argv[2], "glass")) return runGlass(device, q);
        if (fixed) return runFixed(device, q, argv[2]);
        if (around) return runAround(device, q);
        if (fill) return runFill(device, q, argv[2]);
        if (order) return runOrder(device, q);
        if (winding || init) return runWinding(device, q, init, unorm);
        if (alphaView) return runAlphaView(device, q);
        if (layers) return runLayers(device, q);
        if (!q || !setup(device, switches, cover)) {
            report("FAIL setup");
            return 1;
        }
        report("PASS setup Adreno 650 Arcturus");
        unsigned good = 0;
        for (unsigned j = 0; j < count; ++j) {
            @autoreleasepool {
                const struct plan *test = cover ? &coverage[j] : &plans[j];
                id<MTLCommandBuffer> cb = [q commandBuffer];
                if (!cb || !encode(cb, test, 0, test->reload ? test->reload : test->count) ||
                    (test->reload && !encode(cb, test, test->reload, test->count))) {
                    report("FAIL case=%s encode", test->name);
                    continue;
                }
                [cb commit];
                [cb waitUntilCompleted];
                if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
                    report("FAIL case=%s status=%lu code=%ld", test->name, (unsigned long)cb.status, (long)cb.error.code);
                    continue;
                }
                if (verify(test)) ++good;
            }
        }
        report("%s done cases=%u/%u", good == count ? "PASS" : "FAIL", good, count);
        return good == count ? 0 : 1;
    }
}
