// SPDX-License-Identifier: MIT
#pragma once
#include "arcturus-engine/a6xx.hpp"
#include "arcturus-engine/command.hpp"
#include "arcturus-engine/texture.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace arcturus::engine::cover {

struct Rect {
    uint64_t pixels = 0;
    bool known = false, full = false;
    float box[4] = {};   // left, top, right, bottom in the target's pixels, not cut by the scissor
};

// Why a draw did not qualify, counted over the process ("frP: cover why"): 1-31 it has an effect that must stay or stands
// where the proof does not reach (unsafe), 32-40 it does not replace what is under it (opaque), 48-61 its rectangle
// cannot be read (describe). What was read and did not do (measure): 41 a matrix with an element out of range, 42 a
// restart index, 43 an index past the buffer, 44 a position out of range, 45 a w that is not one and the same, 46 before
// the near plane, 47 past the far one, 62 far outside or ill-conditioned, 63 no upright rectangle of two triangles; and 0
// a rectangle, but not one over the whole pass; 64 the GPU may still write what it is read from.
inline std::atomic<uint32_t> why[65];
// The first six positions and the matrix of the first draw that failed for each of measure's reasons: for the log.
struct Sample {
    std::atomic<uint32_t> state{0};   // 1 being written, 2 whole
    float raw[6][4] = {}, matrix[16] = {};
    uint32_t clip[4] = {};
};
inline Sample samples[64];
// (PROBING: a draw looked at for the log alone, CommandBuffer::noteShape, counts nowhere and leaves its reason in LAST)
inline thread_local bool probing = false;
inline thread_local unsigned last = 0;
inline bool no(unsigned code) {
    last = code;
    if (!probing) why[code].fetch_add(1, std::memory_order_relaxed);
    return false;
}

// A side effect other than colour zero survives even a full overwrite.
// Only a single written target is eligible, including the entire prefix.
inline bool harmless(const Program& p, const RenderPass& pass, const Draw& d, const render::Options& opt, bool firstClear = false) {
    if (!pass.color0) return no(1);
    if (pass.color0->samples() != 1 || p.samples != 1) return no(2);
    if (pass.color0->xrRounded()) return no(3);
    if (pass.level || pass.slice) return no(4);
    if (pass.depth || pass.stencil) return no(5);
    if (pass.resolve) return no(6);
    if (!firstClear && pass.load == LoadAction::kClear) return no(7);
    if (d.visibilityMode || d.visibility) return no(8);
    if (d.indirect) return no(9);
    if (d.patchInputs || p.patch) return no(11);
    if (p.vs.writesLayer || p.vs.writesViewport) return no(12);
    if (d.depth.write) return no(13);
    if (d.stencil.enabled) return no(14);
    if (!opt.rast || !opt.viewportScissor || !opt.mrt || !opt.blendZsa || !opt.fsOutputs || !opt.vfd ||
        !opt.programConfig || !opt.programVs || !opt.programFs || opt.deadMrt) return no(15);
    // An attached but unwritten colour target need not block the proof.
    // Leave all its loads/stores alone. Never accept an alias or resolve.
    if (render::drawnAttachments(p, pass) & ~1u) return no(16);
    for (const auto& c : pass.more) {
        if (c.resolve) return no(17);
        if (!c.texture) continue;
        if (c.load == LoadAction::kClear) return no(18);
        if (c.texture->samples() != 1) return no(19);
        if (c.texture->buffer()->bo().handle() == pass.color0->buffer()->bo().handle() ||
            (c.texture->surface() && c.texture->surface() == pass.color0->surface())) return no(20);
    }
    for (const auto* k : {&p.vs.k, &p.fs.k}) {
        if (k->numSsbos) return no(k == &p.vs.k ? 21 : 22);
        if (k->numTextureSlots > kMaxTextureSlots) return no(23);
        for (unsigned i = 0; i < k->numTextureSlots; ++i) if (k->textures[i].kind == kTexImage) return no(24);
    }
    return true;
}

// setVertexBytes copies into an encoder-owned, never-rewritten extent: read at once. LATE: any buffer the CPU can read, its
// bytes looked at as the command buffer is submitted -- after the application's commit, which ends its right to change
// them -- and not while the GPU may still write there (unsettled). CoreAnimation's vertices lie in a buffer that a compute
// pass writes now and then: that it was once written says nothing against it.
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
                     const std::vector<BoUse>& uses, bool late, CoverGeometry* g, bool allowStrip = false) {
    const auto& v = d.viewport;
    auto c = p.vs.cover;
    if (late && !c.kind) return no(48);
    const bool strip = allowStrip && late && d.primitive == Primitive::kTriangleStrip && d.vertexCount == 4;
    if (late && !strip && d.primitive != Primitive::kTriangle) return no(49);
    if (late && !strip && d.vertexCount < 6) return no(57);
    if (late && d.cullMode) return no(50);
    if (late && d.instanceCount != 1) return no(51);
    // (late, only whether it is over the whole pass is asked: more triangles after the first two take nothing away from that)
    if (!c.kind || !pass.color0 || pass.level || pass.slice || p.patch || (!strip && d.primitive != Primitive::kTriangle) ||
        (!strip && (late ? d.vertexCount < 6 : d.vertexCount != 6)) || d.instanceCount != 1 ||
        d.vertexStart > 0xffff || d.baseInstance || d.cullMode || d.depthClipMode || d.indirect || (d.indexBuffer && !late) ||
        p.vs.clipMask || p.vs.cullMask || p.vs.writesLayer || p.vs.writesViewport || p.vs.k.numSsbos ||
        c.input >= kMaxVertexAttributes || v.x != 0 || v.y != 0 || v.znear != 0 || v.zfar != 1 ||
        v.width != pass.color0->width() || v.height != pass.color0->height() || !v.width || !v.height) return late ? no(52) : false;
    uint32_t clip[4];
    if (!render::drawArea(pass, d, clip)) return late ? no(53) : false;
    uint32_t slot = c.input, offset = 0, stride = 16;
    if (c.kind != CoverPosition::VertexId) {
        if (c.kind != CoverPosition::Attribute && c.kind != CoverPosition::Matrix) return late ? no(54) : false;
        auto& a = p.vertexDescriptor.attributes[c.input];
        if (a.bufferIndex >= kMaxVertexBuffers || a.format != VertexFormat::kFloat4) return late ? no(55) : false;
        slot = a.bufferIndex;
        offset = a.offset;
        auto& l = p.vertexDescriptor.layouts[slot];
        stride = l.stride == kDynamicVertexStride ? d.vertexStrides[slot] : l.stride;
        if (l.step != VertexStep::kPerVertex || !stride || stride > 4095 || (stride & 3) ||
            offset > stride || stride - offset < 16) return late ? no(56) : false;
    }
    if (c.kind == CoverPosition::Matrix && !source(d, vs, uses, c.matrix, c.offset, 64, late, &g->matrix, &g->matrixAt)) return late ? no(60) : false;
    if (d.indexBuffer) {
        const Buffer* ib = d.indexBuffer;
        const unsigned size = d.indexType == 0 ? 2 : 4;
        if (d.indexType > 1 || ib->gpuOnly() || !ib->contents() || d.indexOffset % size || d.indexOffset > ib->length() ||
            (strip ? 4 : 6) * size > ib->length() - d.indexOffset) return no(58);
        g->indices = ib;
        g->indicesAt = d.indexOffset;
        g->indexSize = size;
        g->baseVertex = d.baseVertex;
        // (which vertices: measure's to check against the buffer's length)
        if (!source(d, vs, uses, slot, offset, 16, late, &g->vertices, &g->verticesAt)) return no(61);
    } else if (!source(d, vs, uses, slot, uint64_t(d.vertexStart) * stride + offset, (strip ? 3 : 5) * stride + 16, late, &g->vertices, &g->verticesAt)) return late ? no(61) : false;
    g->strip = strip;
    g->stride = stride;
    g->width = v.width;
    g->height = v.height;
    std::memcpy(g->clip, clip, sizeof clip);
    return true;
}

// For the log: the memory that kernels and stages with device buffers were given, and the memory a proof stopped at because
// it was still being written ("frP: cover held"). One entry a buffer object and kind, the first ones seen.
enum HeldKind : uint32_t { kKernelDevice = 1, kKernelConstant, kDrawWrites, kDrawReads, kStopped };
struct Held {
    std::atomic<uint32_t> state{0};   // 1 being written, 2 whole
    uint32_t bo = 0, kind = 0;
    uint64_t offset = 0;
    char name[32] = {};
    std::atomic<uint32_t> times{0};
};
inline Held writers[16], stopped[4];
template <size_t N> inline void noteHeld(Held (&list)[N], uint32_t bo, uint32_t kind, uint64_t offset, const char* name) {
    for (Held& h : list) {
        uint32_t empty = 0;
        if (h.state.compare_exchange_strong(empty, 1, std::memory_order_relaxed)) {
            h.bo = bo;
            h.kind = kind;
            h.offset = offset;
            if (name) strncpy(h.name, name, sizeof(h.name) - 1);
            h.times.store(1, std::memory_order_relaxed);
            h.state.store(2, std::memory_order_release);
            return;
        }
        if (h.state.load(std::memory_order_acquire) != 2) return;
        if (h.bo == bo && h.kind == kind) {
            h.times.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}

// A command buffer that writes the memory a rectangle is read from is recorded and not finished: this one, or any other.
inline bool unsettled(const CoverGeometry& g) {
    for (const Buffer* b : {g.vertices, g.matrix, g.indices}) {
        if (!b || !b->bo().writers()) continue;
        if (!probing) noteHeld(stopped, b->bo().handle(), kStopped, 0, b == g.vertices ? "vertices" : b == g.matrix ? "matrix" : "indices");
        return true;
    }
    return false;
}

// The rectangle's edges in the target's pixels (left, top, right, bottom), and what the GPU makes them from. EXACT: every
// corner on an edge has the same raw coordinate, z and w, and no axis takes part in the other's, so two rectangles with the
// same matrix and the same raw coordinate have that edge in the same place to the last bit.
struct Footprint {
    double edge[4] = {};
    float raw[4] = {}, depth[2] = {}, matrix[16] = {};
    bool exact = false, transformed = false;
};

inline Rect measure(const CoverGeometry& v, Footprint* out = nullptr) {
    const uint32_t* const clip = v.clip;
    const uint32_t stride = v.stride;
    float matrix[16]{};
    struct Vertex { float raw[4]; double x, y, w; } corners[6] = {};
    const auto fails = [&](unsigned code) {
        no(code);
        if (probing) return Rect{};
        uint32_t free = 0;
        Sample& s = samples[code];
        if (s.state.compare_exchange_strong(free, 1, std::memory_order_relaxed)) {
            for (unsigned i = 0; i < 6; ++i) std::memcpy(s.raw[i], corners[i].raw, 16);
            std::memcpy(s.matrix, matrix, sizeof matrix);
            std::memcpy(s.clip, clip, sizeof s.clip);
            s.state.store(2, std::memory_order_release);
        }
        return Rect{};
    };
    if (v.matrix) {
        std::memcpy(matrix, static_cast<const uint8_t*>(v.matrix->contents()) + v.matrixAt, sizeof matrix);
        for (float k : matrix) if (!small(k)) return fails(41);
    }
    const uint8_t* start = static_cast<const uint8_t*>(v.vertices->contents()) + v.verticesAt;
    double left = v.width, right = 0, top = v.height, bottom = 0;
    uint64_t vertex[6] = {0, 1, 2, 3, 4, 5};
    if (v.indices) {
        const uint8_t* at = static_cast<const uint8_t*>(v.indices->contents()) + v.indicesAt;
        const uint64_t room = v.vertices->length() - v.verticesAt;   // (16 or more: describe)
        for (unsigned j = 0; j < (v.strip ? 4u : 6u); j++) {
            uint16_t half = 0;
            uint32_t index = 0;
            if (v.indexSize == 2) std::memcpy(&half, at + 2 * j, 2), index = half;
            else std::memcpy(&index, at + 4 * j, 4);
            if (index == (v.indexSize == 2 ? 0xffffu : 0xffffffffu)) return fails(42);   // (the primitive begins anew)
            const int64_t which = int64_t(index) + v.baseVertex;
            if (which < 0 || uint64_t(which) > (room - 16) / stride) return fails(43);
            vertex[j] = uint64_t(which);
        }
    }
    if (v.strip) { // 012, 213. Expand only after checking the four indices.
        vertex[5] = vertex[3];
        vertex[4] = vertex[1];
        vertex[3] = vertex[2];
    }
    for (unsigned j = 0; j < 6; j++) std::memcpy(corners[j].raw, start + vertex[j] * stride, 16);
    for (unsigned j = 0; j < 6; j++) {
        auto& pt = corners[j];
        for (float x : pt.raw) if (!small(x)) return fails(44);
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
        if (pt.w <= err[3] || pt.w < 1e-5 || (j && pt.w != corners[0].w)) return fails(45);
        // (a z of nothing but zeros is on the near plane whatever the rounding, and the plane itself is inside: 0 <= z <= w)
        if (pos[2] <= err[2] && !(pos[2] == 0 && err[2] == 0)) return fails(46);
        if (pos[2] + err[2] >= pt.w - err[3]) return fails(47);
        for (unsigned i = 0; i < 2; ++i) {
            if (std::abs(pos[i]) > 2 * pt.w ||
                (err[i] + 2 * err[3]) * (i ? v.height : v.width) > (pt.w - err[3]) / 16) return fails(62);
        }
        pt.x = (1 + pos[0] / pt.w) * (v.width * 0.5);
        pt.y = (1 - pos[1] / pt.w) * (v.height * 0.5);
        if (!j) { left = right = pt.x; top = bottom = pt.y; }
        left = std::min(left, pt.x); right = std::max(right, pt.x);
        top = std::min(top, pt.y); bottom = std::max(bottom, pt.y);
    }
    if (!(left < right && top < bottom)) return fails(63);
    unsigned mask[2]{};
    int first[4] = {-1,-1,-1,-1};
    for (unsigned i = 0; i < 6; ++i) {
        const auto& a = corners[i];
        if ((a.x != left && a.x != right) || (a.y != top && a.y != bottom)) return fails(63);
        unsigned corner = (a.x == right) | ((a.y == bottom) << 1);
        if (mask[i/3] & (1u << corner)) return fails(63);
        mask[i/3] |= 1u << corner;
        // Shared diagonal endpoints must be bit-identical even before the
        // matrix. Equal rounded positions alone do not prove a watertight seam.
        if (first[corner] >= 0 && std::memcmp(a.raw, corners[first[corner]].raw, 16)) return fails(63);
        first[corner] = int(i);
    }
    unsigned diagonal = mask[0] & mask[1];
    if ((mask[0] | mask[1]) != 15 || (diagonal != 6 && diagonal != 9)) return fails(63);
    if (out) {
        const float *a = corners[first[0]].raw, *b = corners[first[3]].raw;   // left and top, right and bottom
        *out = Footprint{{left, top, right, bottom}, {a[0], a[1], b[0], b[1]}, {a[2], a[3]}, {}, true, v.matrix != nullptr};
        std::memcpy(out->matrix, matrix, sizeof matrix);
        for (const auto& c : corners)
            out->exact &= c.raw[0] == (c.x == left ? a[0] : b[0]) && c.raw[1] == (c.y == top ? a[1] : b[1]) && c.raw[2] == a[2] && c.raw[3] == a[3];
        if (v.matrix) out->exact &= matrix[1] == 0 && matrix[4] == 0;
    }
    double w = std::max(0., std::min(right, double(clip[2]+1)) - std::max(left, double(clip[0])));
    double h = std::max(0., std::min(bottom, double(clip[3]+1)) - std::max(top, double(clip[1])));
    bool full = !clip[0] && !clip[1] && clip[2]+1 == v.width && clip[3]+1 == v.height &&
                left < 0.25 && top < 0.25 && right > v.width - 0.25 && bottom > v.height - 0.25;
    if (!full) fails(0);
    return {uint64_t(std::ceil(w) * std::ceil(h)), true, full, {float(left), float(top), float(right), float(bottom)}};
}

// Whether B writes every pixel A may touch, each cut by its scissor (inclusive). A pixel belongs to a rectangle by its centre,
// and measure's edges are the GPU's to within a sixteenth of a pixel (62), so a quarter is room enough on both sides; an edge
// they have in common to the last bit needs none.
inline bool hides(const Footprint& b, const uint32_t bClip[4], const Footprint& a, const uint32_t aClip[4]) {
    const bool same = a.exact && b.exact && a.transformed == b.transformed && !std::memcmp(a.matrix, b.matrix, sizeof a.matrix) &&
                      !std::memcmp(a.depth, b.depth, sizeof a.depth);
    for (unsigned i = 0; i < 2; ++i) {
        const double from = std::max(std::floor(a.edge[i] - 0.75) + 1, double(aClip[i])), to = std::min(std::ceil(a.edge[i + 2] - 0.25) - 1, double(aClip[i + 2]));
        if (from > to) return true;   // (it touches nothing)
        const bool low = std::ceil(b.edge[i] - 0.25) <= from || (same && a.raw[i] == b.raw[i]);
        const bool high = std::floor(b.edge[i + 2] - 0.75) >= to || (same && a.raw[i + 2] == b.raw[i + 2]);
        if (!low || !high || double(bClip[i]) > from || double(bClip[i + 2]) < to) return false;
    }
    return true;
}

inline Rect project(const Program& p, const RenderPass& pass, const Draw& d, const Bindings& vs, const std::vector<BoUse>& uses) {
    CoverGeometry g;
    return describe(p, pass, d, vs, uses, false, &g) ? measure(g) : Rect{};
}

inline bool opaque(const Program& p, const RenderPass& pass, const Bindings& vs, const Bindings& fs) {
    const auto& f = p.fs;
    if (!pass.color0) return no(32);
    if (p.blend.enabled) return no(33);
    if (p.blend.writeMask != 15) return no(34);
    if (!f.cover.rgba) return no(35);
    if (f.numColorOutputs != 1 || f.colorRegid[0] == a6xx::kRegidNone) return no(36);
    if (f.hasKill || f.writesSmask || f.writesPos || f.writesStencilref) return no(37);
    if (f.dualSrcBlend) return no(38);
    if (f.fbRead || p.vs.fbRead) return no(39);
    if (f.perSamp || f.sampleMaskRegid != a6xx::kRegidNone || f.sampleMaskInRegid != a6xx::kRegidNone) return no(40);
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

// Decide on the final tile layout, after shrinking the render window,
// sharing GMEM and choosing between the two recordings. A subset of a
// larger image is not proof for a whole event-blit granule. In particular
// an unaligned last row can share a granule with another layer or mip.
inline bool wholeLoad(const RenderPass& pass, const render::GmemPlan& plan) {
    const auto* t = pass.color0;
    if (!t || pass.load != LoadAction::kLoad || pass.level || pass.slice || pass.resolve ||
        pass.depth || pass.stencil || t->samples() != 1 || plan.samples != 1 ||
        plan.dead || plan.unplanned || !plan.room[0] || !plan.tiles() || plan.x0 || plan.y0 ||
        plan.area[0] || plan.area[1] || plan.area[2] != t->width() - 1 || plan.area[3] != t->height() - 1 ||
        t->height() % a6xx::kGmemAlignH) return false;
    for (const auto& a : pass.more) if (a.resolve) return false;
    return true;
}

// Preflight ALL offsets before editing any. Only the event launches the
// transfer. Preserve the setup registers, predicate, body length and every
// following event (including any fetch invalidate).
inline bool omitLoads(pm4::Stream& stream, const std::vector<pm4::Packet>& loads) {
    using namespace a6xx;
    const auto& w = stream.words();
    size_t next = 4;
    for (const auto& p : loads) {
        if (p.count != 1 || p.at < next || p.at >= w.size() || w.size() - p.at < 2 ||
            w[p.at - 4] != pm4::type4(REG_A6XX_RB_BLIT_BASE_GMEM, 1) || w[p.at - 3] != 0 ||
            w[p.at - 2] != pm4::type4(REG_A6XX_RB_BLIT_INFO, 1) ||
            w[p.at - 1] != rbBlitInfo(BLIT_EVENT_LOAD, false) ||
            w[p.at] != pm4::type7(CP_EVENT_WRITE, 1) || w[p.at + 1] != eventWrite0(BLIT, false)) return false;
        next = p.at + 2;
    }
    stream.omitPackets(loads);
    return !loads.empty();
}

// Only remove draws, never the register writes, draw-state groups, events
// or waits they left for the next draw. Check both candidate streams
// completely before changing either. The unsubmitted stream is CPU-owned.
inline bool gather(const pm4::Stream& s, size_t at, unsigned expected, std::vector<pm4::Packet>& packets) {
    const auto& w = s.words();
    if (at > w.size()) return false;
    while (at < w.size()) {
        auto h = pm4::decode(w[at]);
        if (h.kind == pm4::Header::kBad || h.count >= w.size() - at) return false;
        if (h.kind == pm4::Header::kCommand) {
            if (h.opcode == a6xx::CP_DRAW_INDIRECT_MULTI) return false;
            if (h.opcode == a6xx::CP_DRAW_INDX_OFFSET) {
                if (h.count != 3 && h.count != 7) return false;   // (7: an indexed one)
                packets.push_back({at, uint32_t(h.count)});
            }
        }
        at += 1 + h.count;
    }
    return packets.size() == expected;
}
} // namespace arcturus::engine::cover
