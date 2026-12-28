// SPDX-License-Identifier: MIT
#pragma once
#include "arcturus-engine/render.hpp"
#include "arcturus-engine/texture.hpp"

namespace arcturus::engine::fetch_policy {

inline bool eligible(const Program& p, PixelFormat format, unsigned reads) {
    const Stage& f = p.fs;
    return !p.patch && (format == PixelFormat::kBGRA8Unorm || format == PixelFormat::kRGBA8Unorm) &&
           p.samples == 1 && !p.blend.enabled && p.blend.writeMask == 15 && !(p.ssboWrites & 2) &&
           f.numColorOutputs == 1 && f.fbRead && reads == 1 && !f.perSamp && !f.hasKill &&
           !f.writesPos && !f.writesSmask && !f.writesStencilref && !f.dualSrcBlend;
}

inline bool matches(const RenderPass& pass, PixelFormat format) {
    if (!pass.color0 || pass.color0->format() != format || pass.color0->samples() != 1 || pass.resolve) return false;
    for (const auto& rt : pass.more)
        if (rt.texture || rt.resolve) return false;
    return true;
}

inline ColorBlend blend(unsigned rewrite) {
    // Add, One, OneMinusSourceAlpha for both RGB and alpha. A dead fetch is a plain store.
    return rewrite == 2 ? ColorBlend{true, 0, 0, 1, 5, 1, 5, 15} : ColorBlend{};
}
}  // namespace arcturus::engine::fetch_policy
