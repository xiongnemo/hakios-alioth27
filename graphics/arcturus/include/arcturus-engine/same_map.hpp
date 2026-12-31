// SPDX-License-Identifier: MIT
// CPU evidence only. This observer never chooses a route or changes an IB.
#pragma once
#include "arcturus-engine/command.hpp"
#include "arcturus-engine/texture.hpp"
#include "arcturus-engine/a6xx.hpp"
#include <map>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace arcturus::engine::samemap {
constexpr unsigned Frames = 12, Passes = 64, Vertices = 64, Bytes = 8192;
using BytesOf = std::vector<uint8_t>;

// Compare actual bytes, including field boundaries. Buffer offsets are
// relative to the binding, not the arena address chosen this frame.
struct Field {
    std::string slot;
    uint32_t start;
    bool floats;
    BytesOf data;
};
struct Key {
    std::vector<Field> fields;
    unsigned bytes = 0;
    bool add(const std::string& slot, unsigned start, const void* data, size_t n, bool floats = false) {
        if (!data || !n || n > Bytes - bytes || fields.size() >= 256) return false;
        const auto* p = static_cast<const uint8_t*>(data);
        fields.push_back({slot, start, floats, BytesOf(p,p+n)});
        bytes += unsigned(n);
        return true;
    }
};

struct Input {
    Binding binding;
    std::string slot;
    uint32_t offset, size, stride;
    bool floats;
};
struct Entry {
    Key key[2]; // declared byte ranges and proved reads
    std::weak_ptr<const Texture> target;
    uint64_t id = 0, epoch = 0;
    unsigned frame = 0;
    std::shared_ptr<std::atomic<int>> done;
};
struct Candidate {
    unsigned ordinal = 0;
    uint64_t area = 0;
    const char* why = nullptr;
    std::weak_ptr<const Texture> target;
    BytesOf state;
    std::vector<Input> attrs, constants[2];
    std::vector<const Buffer*> bound;
    unsigned count = 0, start = 0, indexBytes = 0;
    int32_t base = 0;
    Binding indices{};

    template<class T> void field(const T& v) {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        state.insert(state.end(), p, p + sizeof v);
    }

    const char* describe(const Program& p, const RenderPass& a, const Draw& d, const Bindings& vs, const Bindings& fs) {
        const auto& t = *a.color0;
        target = t.weak_from_this();
        if (a.level || a.slice || a.depth || a.stencil || a.resolve || p.samples != 1 || t.samples() != 1 ||
            t.xrRounded() || d.stencil.enabled || d.depth.write || d.depth.compare != 7) return "attachment";
        if (!t.samePrivate()) return "private";
        if (d.indirect || d.visibility || d.visibilityMode || p.patch || d.patchInputs || d.patchScratch ||
            d.instanceCount != 1 || d.baseInstance || !d.vertexCount || d.vertexCount > Vertices ||
            (d.primitive != Primitive::kTriangle && d.primitive != Primitive::kTriangleStrip)) return "draw";
        if (p.vs.fbRead || p.fs.fbRead || p.fetchRewrite || p.vs.writesLayer || p.vs.writesViewport ||
            p.fs.writesStencilref || p.fs.writesPos || p.fs.writesSmask || p.fs.dualSrcBlend) return "shader";
        if (!p.sameVs || !p.sameFs || !p.sameVs->known || !p.sameFs->known ||
            p.sameVs->key.empty() || p.sameFs->key.empty()) return "plan";

        field(t.width()); field(t.height()); field(t.format()); field(t.compressed());
        field(a.load); field(a.store); field(a.clearColor);
        for (auto& aux : a.more) {
            if (aux.resolve) return "aux";
            field(bool(aux.texture));
            if (!aux.texture) continue;
            if (aux.load == LoadAction::kClear || aux.level || aux.slice || aux.texture->samples() != 1 ||
                aux.texture->buffer()->bo().handle() == t.buffer()->bo().handle() ||
                aux.texture->surface() || aux.texture->buffer()->bo().host()) return "aux";
            field(aux.load); field(aux.store); field(aux.texture->format()); field(aux.texture->compressed());
        }
        field(d.primitive); field(d.cullMode); field(d.winding); field(d.depthClipMode);
        field(d.vertexCount); field(d.viewport); field(d.scissor); field(d.blendColor);
        field(p.blend.enabled); field(p.blend.rgbOp); field(p.blend.alphaOp);
        field(p.blend.srcRgb); field(p.blend.dstRgb); field(p.blend.srcAlpha); field(p.blend.dstAlpha);
        field(p.blend.writeMask); field(p.link); field(p.vertexDescriptor.floatInputs);
        count = d.vertexCount;
        if (d.indexBuffer) {
            if (d.indexType > 1) return "index";
            indexBytes = d.indexType ? 4 : 2;
            indices = {d.indexBuffer, d.indexOffset};
            base = d.baseVertex;
        } else start = d.vertexStart;
        field(indexBytes); field(base); field(start);
        for (unsigned stage = 0; stage != 2; ++stage) {
            const auto& k = stage ? p.fs.k : p.vs.k;
            const auto& plan = *(stage ? p.sameFs : p.sameVs);
            const auto& b = stage ? fs : vs;
            if (k.numSsbos || k.numIbos || k.numSamp || k.numTextureSlots) return "resource";
            // A stale binding that neither stage references has no effect.
            // Reject every stage with an actual texture, IBO or sampler.
            for (auto& x : b.buffers) if (x.buffer) bound.push_back(x.buffer);
            if (plan.key.size() > 512) return "plan";
            field(uint32_t(plan.key.size()));
            state.insert(state.end(), plan.key.begin(), plan.key.end());
            for (unsigned narrow = 0; narrow != 2; ++narrow) {
                for (auto& r : narrow ? plan.narrow : plan.wide) {
                    if (r.binding >= b.buffers.size() || !r.size || r.size > Bytes) return "constant";
                    constants[narrow].push_back({b.buffers[r.binding], (stage ? "fs" : "vs")+std::to_string(r.binding),
                                                 r.offset, r.size, 0, !(r.offset & 3)});
                }
            }
            // A push copied into the draw table at encode time (short
            // final page) cannot safely be reconstructed from a late read.
            for (unsigned i = 0; i < k.numUboRanges; ++i) {
                const auto& r = k.uboRanges[i];
                if (k.constantDataUbo && r.block == k.constantDataUbo-1) continue;
                if (r.block >= b.buffers.size() || !b.buffers[r.block].buffer) return "binding";
                const auto& x = b.buffers[r.block];
                if (x.offset > x.buffer->bo().size() ||
                    (uint64_t(r.startDword)+r.sizeDwords)*4 > x.buffer->bo().size()-x.offset) return "padded";
            }
        }
        for (unsigned i = 0; i < p.vs.numInputs; ++i) {
            const auto& x = p.vs.inputs[i];
            if (x.sysval || x.regid == a6xx::kRegidNone) continue;
            if (x.slot < 15 || unsigned(x.slot-15) >= kMaxVertexAttributes) return "attribute";
            const auto& attr = p.vertexDescriptor.attributes[x.slot-15];
            unsigned slot = attr.bufferIndex;
            if (slot >= kMaxVertexBuffers || slot >= vs.buffers.size()) return "slot";
            const auto& l = p.vertexDescriptor.layouts[slot];
            if (l.step != VertexStep::kPerVertex) return "step";
            unsigned stride = l.stride == kDynamicVertexStride ? d.vertexStrides[slot] : l.stride;
            unsigned f = unsigned(attr.format), size = 0;
            if (f >= 28 && f <= 39) size = ((f-28)%4+1)*4;
            if (f >= 13 && f <= 27) size = ((f-13)%3+2)*2;
            if (f >= 1 && f <= 12) size = ((f-1)%3+2);
            if (f == 42) size = 4;
            if (f >= 45 && f <= 53) size = f < 49 ? 1 : 2;
            if (!size || !stride || stride > 4095 || attr.offset > stride || size > stride-attr.offset) return "format";
            field(x); field(slot); field(f); field(stride); field(attr.offset);
            attrs.push_back({vs.buffers[slot],"vb"+std::to_string(slot),attr.offset,size,stride,f>=28 && f<=31});
        }
        return nullptr;
    }

    static const char* readable(const Buffer* b) {
        if (!b || b->gpuOnly() || !b->bo().cpuAddress()) return "mapping";
        if (b->bo().writers()) return "writer";
        if (b->bo().host() || b->bo().surfaceId()) return "alias";
        if (b->uploadCopy() || b->bo().readOnlyHost()) return "upload";
        return nullptr;
    }

    static const uint8_t* at(Binding x, uint64_t extra, uint32_t n) {
        if (readable(x.buffer)) return nullptr;
        const uint64_t limit = std::min(x.buffer->length(), x.buffer->bo().cpuSize());
        if (x.offset > limit || extra > limit - x.offset || n > limit - x.offset - extra) return nullptr;
        return static_cast<const uint8_t*>(x.buffer->contents()) + x.offset + extra;
    }

    const char* read(Entry& e, const std::unordered_map<const Bo*,unsigned>& writes) const {
        if (why) return why;
        auto t = target.lock();
        if (!t || !t->samePrivate()) return "lifetime";
        const auto& bo = t->buffer()->bo();
        auto it = writes.find(&bo);
        if (it == writes.end() || it->second != 1 || bo.writers() != 1) return "target-write";
        for (auto* b : bound) if (const char* err = readable(b)) return err;
        e.target = target;
        e.id = bo.instance();
        e.epoch = bo.sameEpoch()+1; // this submit's unique write, including failed submits
        if (!e.key[0].add("meta",0,state.data(),state.size())) return "limit";
        const uint8_t* idx = nullptr;
        if (indexBytes) {
            idx = at(indices,0,count*indexBytes);
            if (!idx || !e.key[0].add("idx",0,idx,count*indexBytes)) return "index";
        }
        for (unsigned i = 0; i < count; ++i) {
            int64_t vertex = int64_t(start) + i;
            if (idx) {
                uint32_t raw = 0;
                std::memcpy(&raw,idx+i*indexBytes,indexBytes);
                if (raw == (indexBytes == 2 ? 65535u : UINT32_MAX)) return "restart";
                vertex = int64_t(raw) + base;
            }
            if (vertex < 0 || vertex > UINT32_MAX) return "vertex";
            // The raw index sequence above keeps order and multiplicity.
            // A shared corner contributes its vertex bytes only once.
            if (idx) {
                bool repeat = false;
                for (unsigned j = 0; j < i; ++j)
                    if (!std::memcmp(idx+j*indexBytes,idx+i*indexBytes,indexBytes)) { repeat = true; break; }
                if (repeat) continue;
            }
            for (const auto& a : attrs) {
                uint64_t offset = uint64_t(vertex)*a.stride+a.offset;
                auto p = at(a.binding,offset,a.size);
                if (offset > UINT32_MAX || !p || !e.key[0].add(a.slot,unsigned(offset),p,a.size,a.floats)) return "vertex";
            }
        }
        e.key[1] = e.key[0];
        for (unsigned k = 0; k < 2; ++k) {
            for (auto& r : constants[k]) {
                auto p = at(r.binding,r.offset,r.size);
                if (!p || !e.key[k].add(r.slot,r.offset,p,r.size,r.floats)) return "constant";
            }
        }
        return nullptr;
    }
};

struct Job {
    unsigned nth = 0, win = 0, threshold = 0;
    bool append = false, overflow = false;
    std::vector<Candidate> candidates;
    std::unordered_map<const Bo*,unsigned> writes;
    std::shared_ptr<std::atomic<int>> done;
    std::vector<std::string> lines;
};
struct Window {
    unsigned heavy = 0, frames = 0, bad = 0, totals[2][5]{};
    uint64_t expected = 0;
    std::vector<Entry> past;
};

struct Changes {
    int count = 0;
    std::string offsets, values;
    void difference(const Field& a, const Field& b, unsigned i) {
        if (count++ >= 4) return;
        const std::string tag = (offsets.empty() ? "" : ",") + b.slot + "+" + std::to_string(b.start+i);
        offsets += tag;
        values += tag;
        const unsigned word = i & ~3u;
        if (!a.floats || !b.floats || word+4 > a.data.size() || word+4 > b.data.size()) return;
        float from, to;
        std::memcpy(&from,&a.data[word],4);
        std::memcpy(&to,&b.data[word],4);
        if (!std::isfinite(from) || !std::isfinite(to) || std::abs(from)>1e6f || std::abs(to)>1e6f) return;
        char buf[48];
        std::snprintf(buf,sizeof buf,":%.9g>%.9g",double(from),double(to));
        values += buf;
    }
};

// All bytes are compared even when equal. The best D candidate is
// selected by Hamming distance in bytes, never by a hash collision.
inline int distance(const Key& a, const Key& b, int best, Changes* out = nullptr) {
    int n = 0;
    for (size_t i = 0; i < std::max(a.fields.size(),b.fields.size()); ++i) {
        const Field absent{"meta",0,false,{}};
        const auto& x = i < a.fields.size() ? a.fields[i] : absent;
        const auto& y = i < b.fields.size() ? b.fields[i] : absent;
        const auto length = std::max(x.data.size(),y.data.size());
        const bool paired = x.slot == y.slot && x.start == y.start && x.floats == y.floats;
        if (paired && x.data == y.data) continue;
        for (unsigned j = 0; j < length; ++j) {
            if (paired && j < x.data.size() && j < y.data.size() && x.data[j] == y.data[j]) continue;
            if (out) out->difference(x,y.data.empty() ? x : y,j);
            if (++n > best) return n;
        }
    }
    return n;
}

struct Tally {
    unsigned n[5]{};
    uint64_t px[5]{};
    std::map<std::string,unsigned> why;
    void note(unsigned k, uint64_t area, const char* reason = nullptr) {
        ++n[k];
        px[k] += area;
        if (reason) ++why[reason];
    }
};

inline const char* intact(const Entry& e, const Entry& now) {
    auto t = e.target.lock();
    if (!t || !t->samePrivate() || t->buffer()->bo().instance() != e.id) return "expired";
    const auto& bo = t->buffer()->bo();
    if (e.frame == now.frame) {
        // Earlier producer in this command buffer. Both were proved sole
        // writers of different allocations and execute in encoding order.
        if (e.id == now.id || bo.writers() != 1 || bo.sameEpoch()+1 != e.epoch) return "changed";
    } else {
        if (e.done->load() != 1) return "pending";
        if (bo.sameEpoch() != e.epoch || bo.writers() != unsigned(e.id == now.id)) return "changed";
    }
    return nullptr;
}

inline void classify(const Window& w, const Candidate& c, const Entry& now, unsigned k, Tally& s, Job& job) {
    const Entry* near = nullptr;
    int best = INT32_MAX;
    bool cross = false, local = false;
    const char* stale = nullptr;
    for (auto i = w.past.rbegin(); i != w.past.rend(); ++i) {
        int d = distance(i->key[k],now.key[k],best);
        if (d < best) { best = d; near = &*i; }
        if (d) continue;
        if (auto why = intact(*i,now)) { stale = why; continue; }
        if (i->id == now.id) return s.note(0,c.area);
        if (i->frame == now.frame) local = true;
        else cross = true;
    }
    // Same target, then within this submission, then another intact
    // target. Do not count the same area twice.
    if (local) return s.note(2,c.area);
    if (cross) return s.note(1,c.area);
    if (stale) return s.note(4,c.area,stale);
    s.note(3,c.area);
    Changes delta;
    if (near) distance(near->key[k],now.key[k],best,&delta);
    char prefix[104];
    std::snprintf(prefix,sizeof prefix,"same: diff win=%u f=%u k=%c p=%u bytes=%d at=",
                  job.win,now.frame,"wn"[k],c.ordinal,near ? best : -1);
    std::string where = near ? delta.values : "none";
    if (std::strlen(prefix)+where.size() <= 142) {
        job.lines.emplace_back(prefix+where+"!");
        return;
    }
    job.lines.emplace_back(prefix+delta.offsets+"!");
    // Keep each line short enough for the retained console. Never lose
    // the old/new words because the four offsets span several vertices.
    std::snprintf(prefix,sizeof prefix,"same: values win=%u f=%u k=%c p=%u at=",
                  job.win,now.frame,"wn"[k],c.ordinal);
    for (size_t i = 0; i < where.size();) {
        const auto sep = where.find(',',i);
        auto item = where.substr(i,sep-i);
        if (item.find(':') != std::string::npos) job.lines.emplace_back(prefix+item+"!");
        if (sep == std::string::npos) break;
        i = sep+1;
    }
}

inline std::string totals(const unsigned* a) {
    std::string s;
    for (unsigned i = 0; i < 5; ++i) s += (i ? "/" : "")+std::to_string(a[i]);
    return s;
}

} // namespace arcturus::engine::samemap
