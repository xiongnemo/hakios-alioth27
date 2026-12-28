// SPDX-License-Identifier: MIT
#include "test.hpp"
#include "arcturus-engine/compiler.hpp"
#include "../runtime/fetch_option.h"
#include "arcturus-engine/fetch_policy.hpp"

using namespace arcturus::engine;
using namespace arcturus::engine::fetch_policy;

TEST(fetch_policy_accepts_only_a_single_safe_eight_bit_fetch) {
    Program p{};
    p.samples = 1;
    p.blend = {};
    p.ssboWrites = 0;
    p.fs.fbRead = 1;
    p.fs.numColorOutputs = 1;
    p.fs.k.numTextureSlots = 1;
    p.fs.k.textures[0].fbTarget = 1;
    CHECK(eligible(p, PixelFormat::kRGBA8Unorm, 1));
    CHECK(eligible(p, PixelFormat::kBGRA8Unorm, 1));
    PatchProgram patch{};
    p.patch = &patch;
    CHECK(!eligible(p, PixelFormat::kBGRA8Unorm, 1));
    p.patch = nullptr;
    CHECK(!eligible(p, PixelFormat::kRGBA16Float, 1));
    CHECK(!eligible(p, PixelFormat::kRGBA8Unorm, 2));
    CHECK(!eligible(p, PixelFormat::kRGBA8UnormSrgb, 1));
    CHECK(!eligible(p, PixelFormat::kRGB10A2Unorm, 1));
    for (unsigned i = 0; i < 8; i++) {
        Program other = p;
        switch (i) {
        case 0: other.samples = 4; break;
        case 1: other.blend.enabled = true; break;
        case 2: other.blend.writeMask = 7; break;
        case 3: other.fs.numColorOutputs = 2; break;
        case 4: other.ssboWrites = 2; break;
        case 5: other.fs.writesSmask = 1; break;
        case 6: other.fs.dualSrcBlend = 1; break;
        case 7: other.fs.fbRead = 0; break;
        }
        CHECK(!eligible(other, PixelFormat::kRGBA8Unorm, 1));
    }
    p.fs.hasKill = 1;
    CHECK(!eligible(p, PixelFormat::kRGBA8Unorm, 1));
}

TEST(fetch_policy_source_over_uses_premultiplied_metal_factors) {
    const ColorBlend b = blend(2);
    CHECK(b.enabled);
    CHECK_EQ(b.rgbOp, 0u);
    CHECK_EQ(b.alphaOp, 0u);
    CHECK_EQ(b.srcRgb, 1u);
    CHECK_EQ(b.dstRgb, 5u);
    CHECK_EQ(b.srcAlpha, 1u);
    CHECK_EQ(b.dstAlpha, 5u);
    CHECK_EQ(b.writeMask, 15u);
    CHECK(!blend(1).enabled);
}

TEST(fetch_option_is_explicit_and_local_to_one_process) {
    constexpr unsigned id = 0x06050002;
    for (auto bad : {"", "metal_fetch_blend=0", "metal_fetch_blend", "metal_fetch_blend=1 metal_fetch_blend=1",
                     "metal_fetch_blend=1 metal_fetch_blend=0", "metal_fetch_blend=backboardd,ArcFetch",
                     "metal_fetch_blend=ArcFetch", "metal_fetch_blend=backboardd2"})
        CHECK(!hm_fetch_requested(id, "backboardd", bad));
    CHECK(hm_fetch_requested(id, "backboardd", "gpu=1 metal_fetch_blend=1"));
    CHECK(hm_fetch_requested(id, "backboardd", "metal_fetch_blend=backboardd"));
    CHECK(hm_fetch_requested(id, "ArcFetch", "metal_fetch_blend=ArcFetch"));
    CHECK(!hm_fetch_requested(id, "ArcFetch", "metal_fetch_blend=1"));
    CHECK(!hm_fetch_requested(id, "Other", "metal_fetch_blend=Other"));
    CHECK(!hm_fetch_requested(0x06030500, "backboardd", "metal_fetch_blend=1"));
}
