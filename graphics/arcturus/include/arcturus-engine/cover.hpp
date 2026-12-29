// SPDX-License-Identifier: MIT
#pragma once
#include "arcturus-engine/a6xx.hpp"
#include "arcturus-engine/command.hpp"
#include "arcturus-engine/texture.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace arcturus::engine::cover {

struct Rect {
    uint64_t pixels = 0;
    bool known = false, full = false;
};

// A side effect other than colour zero survives even a full overwrite.
// Only a single written target is eligible, including the entire prefix.
inline bool harmless(const Program& p, const RenderPass& pass, const Draw& d, const render::Options& opt) {
    if (!pass.color0 || pass.color0->samples() != 1 || pass.color0->xrRounded() || p.samples != 1 ||
        pass.level || pass.slice || pass.depth || pass.stencil || pass.resolve || pass.load == LoadAction::kClear ||
        d.visibilityMode || d.visibility || d.indirect || d.indexBuffer || d.patchInputs || p.patch ||
        p.vs.writesLayer || p.vs.writesViewport || d.depth.write || d.stencil.enabled ||
        !opt.rast || !opt.viewportScissor || !opt.mrt || !opt.blendZsa || !opt.fsOutputs || !opt.vfd ||
        !opt.programConfig || !opt.programVs || !opt.programFs || opt.deadMrt) return false;
    // An attached but unwritten colour target need not block the proof.
    // Leave all its loads/stores alone. Never accept an alias or resolve.
    if (render::drawnAttachments(p, pass) & ~1u) return false;
    for (const auto& c : pass.more) {
        if (c.resolve || (c.texture && (c.load == LoadAction::kClear || c.texture->samples() != 1 ||
            c.texture->buffer()->bo().handle() == pass.color0->buffer()->bo().handle() ||
            (c.texture->surface() && c.texture->surface() == pass.color0->surface())))) return false;
    }
    for (const auto* k : {&p.vs.k, &p.fs.k}) {
        if (k->numSsbos || k->numTextureSlots > kMaxTextureSlots) return false;
        for (unsigned i = 0; i < k->numTextureSlots; ++i) if (k->textures[i].kind == kTexImage) return false;
    }
    return true;
}

// setVertexBytes copies into an encoder-owned, never-rewritten extent: read at once. LATE: any buffer the CPU can read, its
// bytes looked at as the command buffer is submitted -- after the application's commit, which ends its right to change
// them -- and not where the GPU has ever written (Buffer::gpuWritten).
inline bool source(const Draw& d, const Bindings& b, const std::vector<BoUse>& uses, unsigned slot, uint64_t off, unsigned size,
                   bool late, const Buffer** from, uint64_t* at) {
    if (slot >= kMaxVertexBuffers || slot >= b.buffers.size()) return false;
    const auto& x = b.buffers[slot];
    const Buffer* buf = x.buffer;
    if (!buf || buf->gpuOnly() || !buf->contents() || x.offset > buf->length() || off > buf->length() - x.offset ||
        size > buf->length() - x.offset - off || ((x.offset + off) & 3)) return false;
    if (!late) {
        if (off > d.vertexBytes[slot] || size > d.vertexBytes[slot] - off || buf->bo().host() ||
            d.vertexBytes[slot] > buf->length() - x.offset) return false;
        for (const auto& u : uses) if (u.write && u.bo->handle() == buf->bo().handle()) return false;
    }
    *from = buf;
    *at = x.offset + off;
    return true;
}

// Keep a conservative bound for fused vs split products and reassociation.
// Reject denormals, overflow and ill-conditioned cancellation. At most 7
// binary32 roundings for a four-term dot. The subpixel allowance below
// also keeps our edges well away from pixel centres.
inline bool small(float x) {
    return std::isfinite(x) && std::abs(x) <= 16777216.0f && (x == 0 || std::abs(x) >= 1e-12f);
}

inline bool describe(const Program& p, const RenderPass& pass, const Draw& d, const Bindings& vs,
                     const std::vector<BoUse>& uses, bool late, CoverGeometry* g) {
    const auto& v = d.viewport;
    auto c = p.vs.cover;
    if (!c.kind || !pass.color0 || pass.level || pass.slice || p.patch || d.primitive != Primitive::kTriangle || d.vertexCount != 6 || d.instanceCount != 1 ||
        d.vertexStart > 0xffff || d.baseInstance || d.cullMode || d.depthClipMode || d.indirect || d.indexBuffer ||
        p.vs.clipMask || p.vs.cullMask || p.vs.writesLayer || p.vs.writesViewport || p.vs.k.numSsbos ||
        c.input >= kMaxVertexAttributes || v.x != 0 || v.y != 0 || v.znear != 0 || v.zfar != 1 ||
        v.width != pass.color0->width() || v.height != pass.color0->height() || !v.width || !v.height) return false;
    uint32_t clip[4];
    if (!render::drawArea(pass, d, clip)) return false;
    uint32_t slot = c.input, offset = 0, stride = 16;
    if (c.kind != CoverPosition::VertexId) {
        if (c.kind != CoverPosition::Attribute && c.kind != CoverPosition::Matrix) return false;
        auto& a = p.vertexDescriptor.attributes[c.input];
        if (a.bufferIndex >= kMaxVertexBuffers || a.format != VertexFormat::kFloat4) return false;
        slot = a.bufferIndex;
        offset = a.offset;
        auto& l = p.vertexDescriptor.layouts[slot];
        stride = l.stride == kDynamicVertexStride ? d.vertexStrides[slot] : l.stride;
        if (l.step != VertexStep::kPerVertex || !stride || stride > 4095 || (stride & 3) ||
            offset > stride || stride - offset < 16) return false;
    }
    if (c.kind == CoverPosition::Matrix && !source(d, vs, uses, c.matrix, c.offset, 64, late, &g->matrix, &g->matrixAt)) return false;
    if (!source(d, vs, uses, slot, uint64_t(d.vertexStart) * stride + offset, 5 * stride + 16, late, &g->vertices, &g->verticesAt)) return false;
    g->stride = stride;
    g->width = v.width;
    g->height = v.height;
    std::memcpy(g->clip, clip, sizeof clip);
    return true;
}

inline Rect measure(const CoverGeometry& v) {
    const uint32_t* const clip = v.clip;
    const uint32_t stride = v.stride;
    float matrix[16]{};
    if (v.matrix) {
        std::memcpy(matrix, static_cast<const uint8_t*>(v.matrix->contents()) + v.matrixAt, sizeof matrix);
        for (float k : matrix) if (!small(k)) return {};
    }
    const uint8_t* start = static_cast<const uint8_t*>(v.vertices->contents()) + v.verticesAt;
    struct Vertex { float raw[4]; double x, y, w; } corners[6];
    double left = v.width, right = 0, top = v.height, bottom = 0;
    for (unsigned j = 0; j < 6; j++) {
        auto& pt = corners[j];
        std::memcpy(pt.raw, start + j * stride, 16);
        for (float x : pt.raw) if (!small(x)) return {};
        double pos[4]{}, err[4]{};
        for (unsigned i = 0; i < 4; i++) {
            if (!v.matrix) { pos[i] = pt.raw[i]; continue; }
            for (unsigned k = 0; k < 4; k++) {
                double term = double(matrix[4*k+i]) * pt.raw[k];
                pos[i] += term;
                err[i] += std::abs(term) * 1e-6;
            }
        }
        pt.w = pos[3];
        if (pt.w <= err[3] || pt.w < 1e-5 || (j && pt.w != corners[0].w) ||
            pos[2] <= err[2] || pos[2] + err[2] >= pt.w - err[3]) return {};
        for (unsigned i = 0; i < 2; ++i) {
            if (std::abs(pos[i]) > 2 * pt.w ||
                (err[i] + 2 * err[3]) * (i ? v.height : v.width) > (pt.w - err[3]) / 16) return {};
        }
        pt.x = (1 + pos[0] / pt.w) * (v.width * 0.5);
        pt.y = (1 - pos[1] / pt.w) * (v.height * 0.5);
        if (!j) { left = right = pt.x; top = bottom = pt.y; }
        left = std::min(left, pt.x); right = std::max(right, pt.x);
        top = std::min(top, pt.y); bottom = std::max(bottom, pt.y);
    }
    if (!(left < right && top < bottom)) return {};
    unsigned mask[2]{};
    int first[4] = {-1,-1,-1,-1};
    for (unsigned i = 0; i < 6; ++i) {
        const auto& a = corners[i];
        if ((a.x != left && a.x != right) || (a.y != top && a.y != bottom)) return {};
        unsigned corner = (a.x == right) | ((a.y == bottom) << 1);
        if (mask[i/3] & (1u << corner)) return {};
        mask[i/3] |= 1u << corner;
        // Shared diagonal endpoints must be bit-identical even before the
        // matrix. Equal rounded positions alone do not prove a watertight seam.
        if (first[corner] >= 0 && std::memcmp(a.raw, corners[first[corner]].raw, 16)) return {};
        first[corner] = int(i);
    }
    unsigned diagonal = mask[0] & mask[1];
    if ((mask[0] | mask[1]) != 15 || (diagonal != 6 && diagonal != 9)) return {};
    double w = std::max(0., std::min(right, double(clip[2]+1)) - std::max(left, double(clip[0])));
    double h = std::max(0., std::min(bottom, double(clip[3]+1)) - std::max(top, double(clip[1])));
    bool full = !clip[0] && !clip[1] && clip[2]+1 == v.width && clip[3]+1 == v.height &&
                left < 0.25 && top < 0.25 && right > v.width - 0.25 && bottom > v.height - 0.25;
    return {uint64_t(std::ceil(w) * std::ceil(h)), true, full};
}

inline Rect project(const Program& p, const RenderPass& pass, const Draw& d, const Bindings& vs, const std::vector<BoUse>& uses) {
    CoverGeometry g;
    return describe(p, pass, d, vs, uses, false, &g) ? measure(g) : Rect{};
}

inline bool opaque(const Program& p, const RenderPass& pass, const Bindings& vs, const Bindings& fs) {
    const auto& f = p.fs;
    if (!pass.color0 || p.blend.enabled || p.blend.writeMask != 15 || !f.cover.rgba ||
        f.numColorOutputs != 1 || f.colorRegid[0] == a6xx::kRegidNone || f.hasKill || f.writesSmask ||
        f.writesPos || f.writesStencilref || f.dualSrcBlend || f.fbRead || f.perSamp || p.vs.fbRead ||
        f.sampleMaskRegid != a6xx::kRegidNone || f.sampleMaskInRegid != a6xx::kRegidNone) return false;
    const auto& rt = *pass.color0;
    for (const auto* k : {&p.vs.k, &f.k})
        for (unsigned i = 0; i < k->numTextureSlots; ++i) if (k->textures[i].fbTarget) return false;
    for (const auto* b : {&vs, &fs}) {
        for (auto* t : b->textures) if (t && (t->buffer()->bo().handle() == rt.buffer()->bo().handle() ||
            (t->surface() && t->surface() == rt.surface()))) return false;
        for (auto& x : b->buffers) if (x.buffer && x.buffer->bo().handle() == rt.buffer()->bo().handle()) return false;
    }
    return true;
}

// Only remove draws, never the register writes, draw-state groups, events
// or waits they left for the next draw. Check both candidate streams
// completely before changing either. The unsubmitted stream is CPU-owned.
inline bool gather(const pm4::Stream& s, size_t at, unsigned expected, std::vector<size_t>& packets) {
    const auto& w = s.words();
    if (at > w.size()) return false;
    while (at < w.size()) {
        auto h = pm4::decode(w[at]);
        if (h.kind == pm4::Header::kBad || h.count >= w.size() - at) return false;
        if (h.kind == pm4::Header::kCommand) {
            if (h.opcode == a6xx::CP_DRAW_INDIRECT_MULTI) return false;
            if (h.opcode == a6xx::CP_DRAW_INDX_OFFSET) {
                if (h.count != 3) return false;
                packets.push_back(at);
            }
        }
        at += 1 + h.count;
    }
    return packets.size() == expected;
}
} // namespace arcturus::engine::cover
