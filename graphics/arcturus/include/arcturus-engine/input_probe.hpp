// SPDX-License-Identifier: MIT
#pragma once
#include "arcturus-engine/cover.hpp"
#include "arcturus-engine/input_error.hpp"

// The probe observes a CPU model of *one* indexed or sequential quad.
// It never changes a packet, supplies a constant or authorises a rewrite.
namespace arcturus::engine::input_probe {

struct Field {
    uint8_t slot, mask;
    char kind = 'U';     // constant, affine, neither, unknown
    Error error{};
};

struct Span {
    const Buffer* buffer = nullptr;
    uint64_t offset = 0;
    unsigned stride = 0;
    bool half = false;

    const uint8_t* at(uint64_t index, unsigned bytes) const {
        if (!buffer || buffer->gpuOnly() || !buffer->contents() || buffer->bo().writers()) return nullptr;
        uint64_t n = std::min(buffer->length(), buffer->bo().cpuSize());
        if (offset > n || bytes > n - offset || (stride && index > (n - offset - bytes) / stride)) return nullptr;
        return static_cast<const uint8_t*>(buffer->contents()) + offset + index*stride;
    }
};

struct Channel { Span attr, scale; };
struct Sample {
    CoverGeometry position{};
    std::vector<Channel> channels;
    std::vector<Field> fields;
    const char* why = "ok";
    char group = 'U';
};

inline Span attribute(const VertexDescriptor& desc, const Draw& d, const Bindings& vs, const InputLane& l) {
    if (l.attribute >= kMaxVertexAttributes) return {};
    auto& a = desc.attributes[l.attribute];
    if (a.bufferIndex >= kMaxVertexBuffers || a.bufferIndex >= vs.buffers.size()) return {};
    auto& b = vs.buffers[a.bufferIndex];
    auto& layout = desc.layouts[a.bufferIndex];
    if (!b.buffer || b.offset > b.buffer->length() || layout.step != VertexStep::kPerVertex || layout.stepRate != 1) return {};
    unsigned stride = layout.stride == kDynamicVertexStride ? d.vertexStrides[a.bufferIndex] : layout.stride;
    bool half = a.format == VertexFormat::kHalf || (a.format >= VertexFormat::kHalf2 && a.format <= VertexFormat::kHalf4);
    if (!half && (a.format < VertexFormat::kFloat || a.format > VertexFormat::kFloat4)) return {};
    unsigned n = a.format == VertexFormat::kHalf ? 1 : half ? unsigned(a.format)-23 : unsigned(a.format)-27;
    unsigned size = half ? 2 : 4;
    if (l.channel >= n || !stride || stride > 4095 || a.offset > stride || stride-a.offset < n*size) return {};
    uint64_t add = a.offset + size*l.channel + (d.indexBuffer ? 0 : uint64_t(d.vertexStart)*stride);
    if (add > b.buffer->length()-b.offset) return {};
    return {b.buffer, b.offset + add, stride, half};
}

// Snapshot descriptors and offsets here, never the bytes. Bindings may be
// temporary. Buffers have the normal command-buffer lifetime.
inline void capture(Sample& s, const Program& p, const RenderPass& pass, const Draw& d, const Bindings& vs,
                    const std::vector<BoUse>& uses) {
    for (unsigned j = 0; j < p.fs.numInputs; ++j) {
        const StageInput& in = p.fs.inputs[j];
        if (!in.bary || !in.compmask || in.inloc >= p.fs.totalIn || in.sysval || in.flat) continue;
        s.fields.push_back({in.slot, in.compmask});
    }
    if (s.fields.empty()) { s.group = 'Z'; return; }
    if (!p.inputLanes) { s.why = "vs"; return; }
    if (p.samples != 1 || p.fs.perSamp || p.fs.numSamplerPrefetch ||
        !a6xx::validReg(p.fs.ijRegid[a6xx::IJ_LINEAR_PIXEL])) { s.why = "mode"; return; }
    for (unsigned i = 0; i < kIjCount; ++i)
        if (i != a6xx::IJ_LINEAR_PIXEL && a6xx::validReg(p.fs.ijRegid[i])) { s.why = "mode"; return; }
    bool old = cover::probing;
    unsigned prior = cover::last;
    cover::probing = true;
    bool ok = d.vertexCount == 6 && cover::describe(p, pass, d, vs, uses, true, &s.position);
    cover::probing = old;
    cover::last = prior;
    if (!ok) { s.why = "quad"; return; }
    for (const Field& f : s.fields) {
        for (unsigned c = 0; c < 4; ++c) if (f.mask & (1u << c)) {
            Channel ch{};
            for (const InputLane& l : *p.inputLanes) {
                if (l.slot != f.slot || l.lane != c) continue;
                ch.attr = attribute(p.vertexDescriptor, d, vs, l);
                if (l.scaled) {
                    if (l.ubo >= vs.buffers.size()) { ch = {}; break; }
                    const Binding& b = vs.buffers[l.ubo];
                    if (!b.buffer || b.offset > b.buffer->length() || l.offset > b.buffer->length()-b.offset) {
                        ch = {}; break;
                    }
                    ch.scale = {b.buffer, b.offset + l.offset};
                }
                break;
            }
            s.channels.push_back(ch);
        }
    }
}

inline const char* positions(const CoverGeometry& g, float xy[6][2], uint64_t index[6]) {
    float m[16]{};
    if (g.matrix) {
        auto* matrix = Span{g.matrix,g.matrixAt}.at(0, sizeof m);
        if (!matrix) return "matrix";
        std::memcpy(m, matrix, sizeof m);
    }
    if (g.indices) {
        auto* base = Span{g.indices,g.indicesAt}.at(0, 6*g.indexSize);
        if (!base) return "indices";
        for (unsigned i = 0; i < 6; ++i) {
            uint32_t n = 0;
            std::memcpy(&n, base + i*g.indexSize, g.indexSize);
            if (n == (g.indexSize == 2 ? 0xffffu : 0xffffffffu) || int64_t(n)+g.baseVertex < 0) return "index";
            index[i] = int64_t(n) + g.baseVertex;
        }
    }
    for (unsigned i = 0; i < 6; ++i) {
        float v[4], clip[4];
        auto* at = Span{g.vertices,g.verticesAt,g.stride}.at(index[i], sizeof v);
        if (!at) return "vertex";
        std::memcpy(v, at, sizeof v);
        // A650 compiler's observed MUL followed by three MADs. No claim
        // about GPU subpixel quantisation, FTZ or barycentric rounding.
        for (unsigned j = 0; j < 4; ++j) {
            float x = v[j];
            if (g.matrix) {
                x = m[j]*v[0];
                for (unsigned k = 1; k < 4; ++k) x = std::fma(m[4*k+j], v[k], x);
            }
            if (!std::isfinite(x)) return "position";
            clip[j] = x;
        }
        if (!(clip[3] > 0)) return "w";
        xy[i][0] = (1 + clip[0]/clip[3]) * float(g.width*.5);
        xy[i][1] = (1 - clip[1]/clip[3]) * float(g.height*.5);
    }
    return nullptr;
}

inline Error observe(const Channel& ch, const float xy[6][2], const uint64_t index[6]) {
    float values[6], mul = 0, add = 0;
    if (ch.scale.buffer) {
        const auto* at = ch.scale.at(0, 12);
        if (!at) return {};
        std::memcpy(&mul, at, 4);
        std::memcpy(&add, at+8, 4);
    }
    for (unsigned i = 0; i < 6; ++i) {
        auto src = ch.attr.at(index[i], ch.attr.half ? 2 : 4);
        if (!src) return {};
        if (ch.attr.half) {
            _Float16 h;
            std::memcpy(&h, src, 2);
            values[i] = float(h);
        } else std::memcpy(values+i, src, 4);
        if (ch.scale.buffer) values[i] = std::fma(mul, values[i], add);
    }
    return measure(xy, values);
}

inline void inspect(Sample& s) {
    if (s.channels.empty()) return;
    float xy[6][2];
    uint64_t index[6] = {0,1,2,3,4,5};
    if (const char* why = positions(s.position, xy, index)) { s.why = why; return; }
    unsigned j = 0;
    s.group = 'C';
    for (auto& field : s.fields) {
        Error& out = field.error;
        out.valid = out.constant = out.affine = true;
        for (unsigned c = 0; c < 4; ++c) if (field.mask & (1u << c)) {
            const Error e = observe(s.channels[j++], xy, index);
            out.valid &= e.valid;
            out.constant &= e.constant;
            out.affine &= e.affine;
            out.corner16 = std::max(out.corner16, e.corner16);
            out.corner32 = std::max(out.corner32, e.corner32);
            out.diagonal16 = std::max(out.diagonal16, e.diagonal16);
            out.diagonal32 = std::max(out.diagonal32, e.diagonal32);
        }
        field.kind = !out.valid ? 'U' : out.constant ? 'C' : out.affine ? 'A' : 'N';
        if (!out.valid) s.why = "lane";
        // U beats N beats A beats C. Only C removes all interpolation.
        if (field.kind == 'U' || (field.kind == 'N' && s.group != 'U') || s.group == 'C') s.group = field.kind;
    }
}

} // namespace arcturus::engine::input_probe
