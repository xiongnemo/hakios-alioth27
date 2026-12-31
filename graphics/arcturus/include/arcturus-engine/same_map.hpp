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
// No textures and no IBOs, so drawTable uses its compact layout.
constexpr unsigned CopyRoom = 1536;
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
    size_t begin = 0, end = 0, profile = ~size_t(0);
    bool omit = false;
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

    const char* describe(const Program& p, const RenderPass& a, const Draw& d, const Bindings& vs, const Bindings& fs, bool fast = false) {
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

        if (fast) {
            if (!p.samePipeline || p.ssboWrites || d.vertexCount > 16 || p.vs.numInputs > 16 ||
                p.sameVs->narrow.size() + p.sameFs->narrow.size() > 32) return "limit";
            state.reserve(2048);
            attrs.reserve(p.vs.numInputs);
            constants[1].reserve(p.sameVs->narrow.size()+p.sameFs->narrow.size());
            field(p.samePipeline);
        }
        field(t.width()); field(t.height()); field(t.format()); field(t.compressed());
        field(a.load); field(a.store); field(a.clearColor);
        for (auto& aux : a.more) {
            if (aux.resolve) return "aux";
            field(bool(aux.texture));
            if (!aux.texture) continue;
            if (aux.load == LoadAction::kClear || aux.level || aux.slice || aux.texture->samples() != 1 ||
                aux.texture->buffer()->bo().handle() == t.buffer()->bo().handle() ||
                aux.texture->surface() || aux.texture->buffer()->bo().host()) return "aux";
            if (fast) { field(aux.texture->width()); field(aux.texture->height()); }
            field(aux.load); field(aux.store); field(aux.texture->format()); field(aux.texture->compressed());
        }
        field(d.primitive); field(d.cullMode); field(d.winding); field(d.depthClipMode);
        field(d.vertexCount); field(d.viewport); field(d.scissor); field(d.blendColor);
        field(p.blend.enabled); field(p.blend.rgbOp); field(p.blend.alphaOp);
        field(p.blend.srcRgb); field(p.blend.dstRgb); field(p.blend.srcAlpha); field(p.blend.dstAlpha);
        field(p.blend.writeMask); if (!fast) field(p.link); field(p.vertexDescriptor.floatInputs);
        count = d.vertexCount;
        if (d.indexBuffer) {
            if (d.indexType > 1) return "index";
            indexBytes = d.indexType ? 4 : 2;
            indices = {d.indexBuffer, d.indexOffset};
            base = d.baseVertex;
        } else start = d.vertexStart;
        field(indexBytes); field(base); field(start);
        uint64_t copies = 0;
        for (unsigned stage = 0; stage != 2; ++stage) {
            const auto& k = stage ? p.fs.k : p.vs.k;
            const auto& plan = *(stage ? p.sameFs : p.sameVs);
            const auto& b = stage ? fs : vs;
            if (k.numSsbos || k.numIbos || k.numSamp || k.numTextureSlots) return "resource";
            // A stale binding that neither stage references has no effect.
            // Reject every stage with an actual texture, IBO or sampler.
            if (!fast) for (auto& x : b.buffers) if (x.buffer) bound.push_back(x.buffer);
            if (plan.key.size() > 512) return "plan";
            field(uint32_t(plan.key.size()));
            state.insert(state.end(), plan.key.begin(), plan.key.end());
            for (unsigned narrow = fast ? 1 : 0; narrow != 2; ++narrow) {
                for (auto& r : narrow ? plan.narrow : plan.wide) {
                    if (r.binding >= b.buffers.size() || !r.size || r.size > Bytes) return "constant";
                    constants[narrow].push_back({b.buffers[r.binding], fast ? "" : (stage ? "fs" : "vs")+std::to_string(r.binding),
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
                // placeCopies shares the GPU copy area across VS and FS.
                // An unaligned push that cannot fit is snapped by the CPU
                // during draw(), so final submit bytes cannot authorize it.
                if ((x.buffer->gpuAddress()+x.offset+4ull*r.startDword) & 15) {
                    copies += 4ull*r.sizeDwords;
                    if (copies > CopyRoom) return "early-copy";
                }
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
            attrs.push_back({vs.buffers[slot],fast ? "" : "vb"+std::to_string(slot),attr.offset,size,stride,f>=28 && f<=31});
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

    // Within a single immutable link, the attribute and narrow constant
    // lengths and their order are fixed. Index type/count and actual stride
    // are part of the state. No pointer, arena offset or hash as a proxy.
    bool pack() {
        auto add = [&](Binding b, uint64_t off, unsigned size) {
            if (!size || size > 2048 || state.size() > 2048-size) return false;
            auto p = at(b,off,size);
            if (!p) return false;
            state.insert(state.end(),p,p+size);
            return true;
        };
        if (attrs.size() > 16 || count > 16) return false;
        // Validate each consumed attribute's mapping once, not per vertex.
        // The binding and the mapping live through submission. Keep the
        // bounds check for every referenced vertex (including indices).
        struct Span { const uint8_t* data; uint64_t bytes; };
        Span spans[16];
        unsigned k = 0;
        for (auto& attr : attrs) {
            auto b = attr.binding;
            auto p = at(b,0,0);
            if (!p) return false;
            spans[k++] = {p, std::min(b.buffer->length(),b.buffer->bo().cpuSize()) - b.offset};
        }
        const auto idx = state.size();
        if (indexBytes && !add(indices,0,count*indexBytes)) return false;
        for (unsigned i = 0; i < count; ++i) {
            int64_t v = int64_t(start)+i;
            if (indexBytes) {
                uint32_t raw = 0;
                std::memcpy(&raw,state.data()+idx+i*indexBytes,indexBytes);
                if (raw == (indexBytes == 2 ? 65535u : UINT32_MAX)) return false;
                v = int64_t(raw)+base;
            }
            if (v < 0 || v > UINT32_MAX) return false;
            k = 0;
            for (auto& a : attrs) {
                const uint64_t off = uint64_t(v)*a.stride+a.offset;
                const auto& span = spans[k++];
                if (!a.size || off > UINT32_MAX || off+a.size > span.bytes ||
                    state.size()+a.size > 2048) return false;
                state.insert(state.end(),span.data+off,span.data+off+a.size);
            }
        }
        for (auto& r : constants[1]) if (!add(r.binding,r.offset,r.size)) return false;
        return state.size() <= 2048;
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

// Only a completed producer on this queue can establish reusable contents.
// Weak targets never pin the surface or extend a pool lease.
struct Saved {
    uint64_t id = 0, epoch = 0, generation = 0;
    std::weak_ptr<const Texture> target;
    std::shared_ptr<std::atomic<int>> done;
    BytesOf key;
};
struct Cache {
    Saved rows[64];
    unsigned next = 0, cursor = 0;
    static inline std::atomic<unsigned> active{0};
    ~Cache() { --active; }
};
struct Check {
    std::shared_ptr<const Texture> texture;
    uint64_t epoch, generation;
    BytesOf raw;
};
struct Stats {
    unsigned seen = 0, hit = 0, invalid[6]{}, busy = 0, equal = 0, differ = 0;
    uint64_t pixels = 0, ns = 0, wall = 0, record = 0, pack = 0, lookup = 0;
    unsigned budgetOnly = 0, gate[Texture::Matchable]{};
    bool fallback = false;
    void refuse(bool budget) {
        ++invalid[5];
        budgetOnly += budget;
    }
};

// Each interval starts and ends on one thread. Recording, submitting and
// completing may run on three different threads. Never subtract clocks
// belonging to different threads, nor charge sleep between intervals.
struct Meter {
    Transport& clock;
    Stats& s;
    int64_t wall = clock.nowNs(), cpu = clock.threadNs();
    mutable uint64_t last = 0;
    uint64_t used() const {
        const int64_t now = clock.threadNs();
        if (cpu >= 0 && now >= cpu && uint64_t(now-cpu) >= last)
            return last = uint64_t(now-cpu);
        s.fallback = true;
        return last = std::max(last,uint64_t(std::max<int64_t>(0,clock.nowNs()-wall)));
    }
    void end(bool recording = false) const {
        const auto n = used();
        s.ns += n;
        s.wall += uint64_t(std::max<int64_t>(0,clock.nowNs()-wall));
        if (recording) s.record += n;
    }
};
struct Job {
    unsigned mode = 0;
    uint64_t budget = 0;
    Stats stats{};
    std::vector<Check> checks;
    // Skip needs only multiplicity, never allocates a hash node per writer.
    struct Writer { const Bo* bo; unsigned count; };
    Writer producers[128];
    unsigned producersUsed = 0;
    unsigned writerCount(const Bo* bo) const {
        for (unsigned i=0; i<producersUsed; ++i)
            if (producers[i].bo == bo) return producers[i].count;
        return 0;
    }
    void write(const Bo* bo) {
        for (unsigned i=0; i<producersUsed; ++i)
            if (producers[i].bo == bo) { ++producers[i].count; return; }
        if (producersUsed == 128) overflow = true;
        else producers[producersUsed++] = {bo,1};
    }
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
