// The render path against the fake GPU: render::encode's refusals, each on its sentence with nothing reaching the GPU;
// the words it writes for the first draw's case (a 64x64 RGBA8Unorm target, tri_flat and tri_color), each held to the
// literal worked out by hand in a6xx-draw.md and tests/a6xx_test.cpp; the Options switches, each shown to remove or
// change exactly its registers; then draws that complete on the fake, whose checks are read back through lastDraw, and
// for every one of the fake's checks a mutation twin it refuses, by its sentence (compute_test's Encoded/Raw shape).
// The fake rasterizes nothing: coverage, the edge rule, the y orientation and the bytes are the phone's
// (arcturus-engine-probe stage 9).
//
// SPDX-License-Identifier: MIT
#include <atomic>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

#include "arcturus-engine/arcturus_engine.h"
#include "arcturus-engine/a6xx.hpp"
#include "arcturus-engine/command.hpp"
#include "arcturus-engine/compiler.hpp"
#include "arcturus-engine/fake_gpu.hpp"
#include "arcturus-engine/render.hpp"
#include "arcturus-engine/cover.hpp"
#include "arcturus-engine/input_probe.hpp"
#include "arcturus-engine/texture.hpp"
#include "arcturus-engine/fetch_policy.hpp"
#include "fixtures/end_only.hpp"
#include "fixtures/fill_id_air.hpp"
#include "fixtures/tri_attr_vs_air.hpp"
#include "fixtures/tri_cflat_fs_air.hpp"
#include "fixtures/tri_tex_fs_air.hpp"
#include "fixtures/tri_null_fs_air.hpp"
#include "fixtures/tri_mrt_fs_air.hpp"
#include "fixtures/tri_fb_fs_air.hpp"
#include "fixtures/tri_mrt1_fs_air.hpp"
#include "fixtures/tri_upos_vs_air.hpp"
#include "fixtures/tri_dpos_vs_air.hpp"
#include "fixtures/tri_color_fs_air.hpp"
#include "fixtures/tri_color_vs_air.hpp"
#include "fixtures/tri_vtex_vs_air.hpp"
#include "fixtures/tri_shadow_fs_air.hpp"
#include "fixtures/tri_arr_vs_air.hpp"
#include "fixtures/tri_flat_fs_air.hpp"
#include "fixtures/tri_flat_vs_air.hpp"
#include <chrono>

#include "submit_capture.hpp"
#include "test.hpp"

using namespace arcturus::engine;
namespace kernels = arcturus::engine::kernels;

namespace arcturus::engine::drawstats {
extern std::atomic<uint64_t> builtBy[8], staticOverlap;   // (render.cpp: the static groups set, and registers both in one and elsewhere)
}  // namespace arcturus::engine::drawstats

namespace {
struct Rig {
    explicit Rig(FILE* capture = nullptr, std::unique_ptr<FakeGpu> f = nullptr) {
        if (!f) f = capture ? std::make_unique<Capture>(capture) : std::make_unique<FakeGpu>();
        fake = f.get();
        gpu = std::make_unique<Gpu>(std::move(f));
        std::string why;
        queue = CommandQueue::make(*gpu, &why);
    }
    FakeGpu* fake;
    std::unique_ptr<Gpu> gpu;
    std::shared_ptr<CommandQueue> queue;
};

std::shared_ptr<Texture> target(Rig& r, uint32_t w = 64, uint32_t h = 64, uint32_t usage = kTextureUsageRenderTarget | kTextureUsageRead,
                                PixelFormat format = PixelFormat::kRGBA8Unorm) {
    TextureDesc d;
    d.format = format;
    d.width = w;
    d.height = h;
    d.usage = usage;
    std::string why;
    auto t = Texture::make(*r.gpu, d, &why);
    CHECK(t != nullptr);
    return t;
}

constexpr uint32_t regid(uint32_t n, uint32_t c) { return n * 4 + c; }
constexpr uint8_t kSlotPos = 0, kSlotVar0 = 32, kSlotVertexId = 9, kSlotBaryPerspPixel = 56, kFragData0 = 4;

// A stage with no register read: every regid field kRegidNone, nothing else set. A zero-initialized Stage would name
// r0.x everywhere (regid 0 is a real register), which is why the fixture writer and this helper spell 0xfc out.
Stage emptyStage(uint8_t kind, const Kernel& k) {
    Stage s{};
    s.k = k;
    s.kind = kind;
    s.vertexIdRegid = s.instanceIdRegid = s.positionRegid = s.pointSizeRegid = a6xx::kRegidNone;
    s.fragCoordRegid = s.faceRegid = s.sampleIdRegid = s.sampleMaskInRegid = a6xx::kRegidNone;
    for (uint32_t& ij : s.ijRegid) ij = a6xx::kRegidNone;
    for (uint32_t& c : s.colorRegid) c = a6xx::kRegidNone;
    s.depthRegid = s.sampleMaskRegid = s.stencilRefRegid = a6xx::kRegidNone;
    return s;
}

// The first draw's pair, built by hand from the ir3 listings in air-vs-fs.md (the shape, not the fixtures' words: the
// program is end_only's 32 dwords, which the fake does not run): a VS reading [[vertex_id]] in r0.x and writing its
// position in r0.y (constlen 8, ir3's floor for a VS), an FS writing [[color(0)]] from r0.x with no varying (constlen 0,
// an unused perspective-pixel barycentric entry at r63.x as ir3 leaves it).
Stage handVs() {
    Kernel k = kernels::end_only;
    k.name = "hand_vs";
    k.constlen = 8;
    k.maxReg = 1;
    k.pvtmemPerWave = false;
    k.localSize[0] = k.localSize[1] = k.localSize[2] = 0;
    Stage s = emptyStage(kStageVertex, k);
    s.inputs[0] = StageInput{kSlotVertexId, uint8_t(regid(0, 0)), 0x1, 0, 1, 0, 0, 0};
    s.numInputs = 1;
    s.outputs[0] = StageOutput{kSlotPos, uint8_t(regid(0, 1)), 0, 0};
    s.numOutputs = 1;
    s.vertexIdRegid = regid(0, 0);
    s.positionRegid = regid(0, 1);
    s.writesPos = 1;
    return s;
}
Stage handFs() {
    Kernel k = kernels::end_only;
    k.name = "hand_fs";
    k.maxReg = 0;
    k.pvtmemPerWave = false;
    k.localSize[0] = k.localSize[1] = k.localSize[2] = 0;
    Stage s = emptyStage(kStageFragment, k);
    s.inputs[0] = StageInput{kSlotBaryPerspPixel, a6xx::kRegidNone, 0x3, 0, 1, 0, 0, 0};
    s.numInputs = 1;
    s.outputs[0] = StageOutput{kFragData0, uint8_t(regid(0, 0)), 0, kElemFloat};
    s.numOutputs = 1;
    s.colorRegid[0] = regid(0, 0);
    s.numColorOutputs = 1;
    return s;
}
Program handProgram() { return Program{handVs(), handFs(), Linkage{}, "hand_vs+hand_fs"}; }
Program flatProgram() { return Program{kernels::tri_flat_vs_air, kernels::tri_flat_fs_air, Linkage{}, "tri_flat"}; }
Program colorProgram() { return Program{kernels::tri_color_vs_air, kernels::tri_color_fs_air, Linkage{}, "tri_color"}; }

Draw wholeDraw(uint32_t vertexCount = 3, uint32_t w = 64, uint32_t h = 64) {
    Draw d;
    d.vertexCount = vertexCount;
    d.viewport = Viewport{0, 0, double(w), double(h), 0, 1};
    return d;
}

// a stream built by hand or mutated, run through the raw path: what the fake says about it
struct Raw {
    explicit Raw(Rig& r) : rig(r) {
        int e = 0;
        bo = r.gpu->newBo(65536, 0, &e);
        CHECK(bo != nullptr);
    }
    int submit(const std::vector<uint32_t>& words) {
        CHECK(4 * words.size() <= bo->size());
        memcpy(bo->cpu(), words.data(), 4 * words.size());
        uint32_t fence = 0;
        int e = rig.gpu->submit(0, *bo, 0, uint32_t(words.size()), {}, &fence);
        if (e != 0) return e;
        return rig.gpu->wait(0, fence, 1000000000);
    }
    Rig& rig;
    std::unique_ptr<Bo> bo;
};

// the draw's own words, as render::encode writes them over buffers of this rig, for a test to read or mutate
struct Encoded {
    // (GMEM: the draw as a tile's, encodeInPass with that plan, the pass's own words left out)
    Encoded(Rig& r, const Program& p, const RenderPass& pass, const Draw& d, const render::Options& o = render::Options{}, const Bindings& vsb = Bindings{},
            const Bindings& fsb = Bindings{}, const render::GmemPlan* gmem = nullptr) {
        std::string why;
        vsProgram = newBuffer(*r.gpu, 4ull * p.vs.k.numWords, &why);
        fsProgram = newBuffer(*r.gpu, 4ull * p.fs.k.numWords, &why);
        table = newBuffer(*r.gpu, render::kTableBytes, &why);
        CHECK(vsProgram != nullptr && fsProgram != nullptr && table != nullptr);
        memcpy(vsProgram->contents(), p.vs.k.words, 4ull * p.vs.k.numWords);
        memcpy(fsProgram->contents(), p.fs.k.words, 4ull * p.fs.k.numWords);
        memset(table->contents(), 0xee, render::kTableBytes);   // the encoder must zero what the GPU reads of it
        ok = gmem != nullptr ? render::encodeInPass(stream, p, pass, d, vsb, fsb, vsProgram->gpuAddress(), fsProgram->gpuAddress(), table->gpuAddress(),
                                                    static_cast<uint8_t*>(table->contents()), &why, o, gmem, false)
                             : render::encode(stream, p, pass, d, vsb, fsb, vsProgram->gpuAddress(), fsProgram->gpuAddress(), table->gpuAddress(),
                                              static_cast<uint8_t*>(table->contents()), &why, o);
        error = why;
    }
    // the index of the first type-7 header of OPCODE, or -1
    size_t find(uint32_t opcode, size_t from = 0) const {
        const auto& w = stream.words();
        for (size_t i = from; i < w.size();) {
            pm4::Header h = pm4::decode(w[i]);
            if (h.kind == pm4::Header::kCommand && h.opcode == opcode) return i;
            i += 1 + h.count;
        }
        return size_t(-1);
    }
    // the index of the VALUE word of the LAST type-4 write that covers register REG, or -1 (the one the GPU keeps: the
    // batch start zeroes the 32 fetch sizes before the draw writes the ones it uses)
    size_t findLastReg(uint32_t reg) const {
        const auto& w = stream.words();
        size_t found = size_t(-1);
        for (size_t i = 0; i < w.size();) {
            pm4::Header h = pm4::decode(w[i]);
            if (h.kind == pm4::Header::kRegisters && reg >= h.reg && reg < h.reg + h.count) found = i + 1 + (reg - h.reg);
            i += 1 + h.count;
        }
        return found;
    }
    // the index of the VALUE word of the first type-4 write that covers register REG, or -1
    size_t findReg(uint32_t reg) const {
        const auto& w = stream.words();
        for (size_t i = 0; i < w.size();) {
            pm4::Header h = pm4::decode(w[i]);
            if (h.kind == pm4::Header::kRegisters && reg >= h.reg && reg < h.reg + h.count) return i + 1 + (reg - h.reg);
            i += 1 + h.count;
        }
        return size_t(-1);
    }
    // the last value written to REG (the registers hold the last write), or NONE when it is never written
    static constexpr uint32_t kNone = 0xdeadbeef;
    uint32_t reg(uint32_t r) const {
        const auto& w = stream.words();
        uint32_t v = kNone;
        for (size_t i = 0; i < w.size();) {
            pm4::Header h = pm4::decode(w[i]);
            if (h.kind == pm4::Header::kRegisters && r >= h.reg && r < h.reg + h.count) v = w[i + 1 + (r - h.reg)];
            i += 1 + h.count;
        }
        return v;
    }
    // how many type-4 writes cover REG
    uint32_t writes(uint32_t r) const {
        const auto& w = stream.words();
        uint32_t count = 0;
        for (size_t i = 0; i < w.size();) {
            pm4::Header h = pm4::decode(w[i]);
            if (h.kind == pm4::Header::kRegisters && r >= h.reg && r < h.reg + h.count) count++;
            i += 1 + h.count;
        }
        return count;
    }
    // the first CP_EVENT_WRITE of EVENT: its header index, or -1
    size_t findEvent(uint32_t event) const {
        const auto& w = stream.words();
        for (size_t i = 0; i < w.size();) {
            pm4::Header h = pm4::decode(w[i]);
            if (h.kind == pm4::Header::kCommand && h.opcode == a6xx::CP_EVENT_WRITE && h.count >= 1 &&
                (w[i + 1] & a6xx::CP_EVENT_WRITE_0_EVENT__MASK) == event) {
                return i;
            }
            i += 1 + h.count;
        }
        return size_t(-1);
    }
    // the first CP_LOAD_STATE6* header of OPCODE whose word 0 names TYPE into BLOCK, or -1
    size_t findLoad(uint32_t opcode, a6xx::a6xx_state_type type, a6xx::a6xx_state_block block) const {
        const auto& w = stream.words();
        for (size_t i = 0; i < w.size();) {
            pm4::Header h = pm4::decode(w[i]);
            if (h.kind == pm4::Header::kCommand && h.opcode == opcode && h.count >= 1) {
                uint32_t w0 = w[i + 1];
                if (((w0 & a6xx::CP_LOAD_STATE6_0_STATE_TYPE__MASK) >> a6xx::CP_LOAD_STATE6_0_STATE_TYPE__SHIFT) == type &&
                    ((w0 & a6xx::CP_LOAD_STATE6_0_STATE_BLOCK__MASK) >> a6xx::CP_LOAD_STATE6_0_STATE_BLOCK__SHIFT) == block) {
                    return i;
                }
            }
            i += 1 + h.count;
        }
        return size_t(-1);
    }
    uint32_t* tableWords() const { return static_cast<uint32_t*>(table->contents()); }
    std::shared_ptr<Buffer> vsProgram, fsProgram, table;
    pm4::Stream stream;
    bool ok = false;
    std::string error;
};

void expectRefusal(const std::string& got, const char* want) {
    CHECK(got == want);
    if (got != want) std::fprintf(stderr, "  got      \"%s\"\n  expected \"%s\"\n", got.c_str(), want);
}

// encode refuses with exactly WANT, adds nothing to the stream, and a command buffer carrying the same draw ends with
// that error and nothing submitted
void refused(Rig& r, const Program& p, const RenderPass& pass, const Draw& d, const char* want, const render::Options& o = render::Options{}) {
    Encoded e(r, p, pass, d, o);
    CHECK(!e.ok);
    expectRefusal(e.error, want);
    CHECK_EQ(e.stream.size(), size_t(0));
    auto cb = r.queue->commandBuffer();
    CHECK(!cb->draw(p, pass, d, Bindings{}, Bindings{}, o));
    expectRefusal(cb->error(), want);
    CHECK_EQ(r.fake->stats().submits, 0u);
}
}  // namespace

// --- the refusals, each by its sentence, nothing reaching the GPU -------------------------------------------------------

TEST(render_refuses_what_the_first_draw_does_not_serve_by_name) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    Draw d = wholeDraw();
    // the stages' kinds
    {
        Program p = handProgram();
        p.vs = handFs();
        refused(r, p, pass, d, "hand_fs is not a vertex stage");
        p = handProgram();
        p.fs = handVs();
        refused(r, p, pass, d, "hand_vs is not a fragment stage");
    }
    // what a stage shares with a compute kernel: compute.cpp's refusals, the stage's name in them
    {
        Program p = handProgram();
        p.vs.k.instrlen = 2;   // 32 words hold one unit
        refused(r, p, pass, d, "hand_vs: 32 words do not hold its instrlen of 2 units");
        p = handProgram();
        static const std::vector<uint32_t> longWords(128 * 32, 0);   // 128 units of nothing: long enough to hold the instrlen
        p.fs.k.words = longWords.data();
        p.fs.k.numWords = uint32_t(longWords.size());
        p.fs.k.instrlen = 128;
        // longer than the instruction cache: drawn, SP_FS_INSTRLEN the whole program, the preload capped at 127 units
        // (the fake faults on a preload of 128, which hangs this GPU, and on one longer than INSTRLEN); the rest is
        // fetched from SP_FS_OBJ_START as the shader runs, which is what turnip and Gallium leave to the hardware too
        {
            Encoded e(r, p, pass, d);
            CHECK(e.ok);
            if (!e.ok) std::printf("       %s\n", e.error.c_str());
            CHECK_EQ(e.reg(a6xx::REG_A6XX_SP_FS_INSTRLEN), 128u);
        }
        p = handProgram();
        p.fs.k.numSamp = 32;
        refused(r, p, pass, d, "hand_fs: numSamp 32 does not fit SP_xS_CONFIG.NSAMP's 5 bits (31 at most)");
        p = handProgram();
        p.vs.k.numSsbos = 1;   // a device buffer left unbound: the 3D IBO table's null descriptor there, drawn (as a
        p.vs.k.numIbos = 1;    // read the draw never makes is left unbound on an Apple GPU: VFX's prev_next)
        {
            Encoded e(r, p, pass, d);
            CHECK(e.ok);
            if (!e.ok) std::printf("       %s\n", e.error.c_str());
            const uint32_t zeros[16] = {};
            CHECK(memcmp(e.tableWords() + render::kTableVsAt / 4, zeros, sizeof zeros) == 0);
        }
        p.vs.k.numIbos = 2;    // an image beside it
        refused(r, p, pass, d, "hand_vs has 2 IBO slots for 1 device buffer(s): images in a draw are not served");
        p = handProgram();
        p.fs.k.numUbos = 1;   // an indexed constant buffer: served through a UBO descriptor, refused here for want of the buffer
        refused(r, p, pass, d, "hand_fs: no buffer bound at index 0 (a constant buffer it indexes)");
        p = handProgram();
        p.fs.k.numUboRanges = 1;   // a pushed range, served -- but nothing is bound at its block
        refused(r, p, pass, d, "hand_fs: no buffer bound at index 0 (its constant buffer)");
        p = handProgram();
        p.fs.k.textures[0].kind = kTexSampled;   // ...and numTextureSlots left at 0
        refused(r, p, pass, d, "hand_fs samples texture 0 past its numTextureSlots of 0: the stage's tables disagree");
        p.fs.k.numTextureSlots = 1;
        // nothing bound at a declared slot: the encoder alone refuses it, and a command buffer binds the queue's null
        // texture there (an uber shader declares slots a draw never reaches) and draws
        {
            Encoded e(r, p, pass, d);
            CHECK(!e.ok);
            expectRefusal(e.error, "hand_fs: no texture bound at index 0");
            auto cb = r.queue->commandBuffer();
            CHECK(cb->draw(p, pass, d, Bindings{}, Bindings{}));
            if (!cb->error().empty()) std::printf("       %s\n", cb->error().c_str());
        }
        p = handProgram();
        p.vs.k.textures[0].kind = kTexSampled;
        p.vs.k.numTextureSlots = 1;
        // the VS's textures are served as the FS's (SB6_VS_TEX): the same refusal of an empty slot by the encoder, and the
        // same null texture from a command buffer, which then loads one descriptor into the vertex block
        {
            Encoded e(r, p, pass, d);
            CHECK(!e.ok);
            expectRefusal(e.error, "hand_vs: no texture bound at index 0");
            Rig r2;   // a rig of its own: this one submits, and the refusals around it count on none
            auto t2 = target(r2);
            RenderPass pass2 = pass;
            pass2.color0 = t2.get();
            auto drawOnce = [&](const Program& q) {
                auto cb = r2.queue->commandBuffer();
                CHECK(cb->draw(q, pass2, d, Bindings{}, Bindings{}));
                cb->commit();
                cb->waitUntilCompleted();
            };
            // the twin first: the hand stage's SP_VS_CONFIG says no texture (numSamp 0) while one is loaded, which the
            // fake must call out -- else its VS rule judges nothing
            drawOnce(p);
            CHECK_EQ(r2.fake->stats().faults, 1u);
            expectRefusal(r2.fake->stats().lastFault, "SP_VS_CONFIG names 0 textures and 0 samplers; SP_VS_TEX_COUNT says 1 (NTEX must cover it and equal NSAMP)");
            p.vs.k.numSamp = 1;
            p.vs.k.samplerMask = 1;
            drawOnce(p);
            const auto& st = r2.fake->stats();
            if (st.faults != 1) std::printf("       fake: %s\n", st.lastFault.c_str());
            CHECK_EQ(st.faults, 1u);
            CHECK_EQ(st.submits, 2u);
            CHECK_EQ(st.lastDraw.vsTextureCount, 1u);
            CHECK_EQ(st.lastDraw.vsSamplerCount, 1u);
            CHECK_EQ(st.lastDraw.fsTextureCount, 0u);
        }
        p = handProgram();
        p.fs.k.textures[2].kind = kTexImage;
        refused(r, p, pass, d, "hand_fs stores through texture 2 as an image: images in a draw (the 3D IBO table) are not served");
        p = handProgram();
        p.fs.k.samplerMask = 1u << 16;
        refused(r, p, pass, d, "hand_fs names texture or sampler indices past 15: the tables hold 16");
        p = handProgram();
        p.fs.k.driverParamsOffsetVec4 = 0;
        refused(r, p, pass, d, "hand_fs reads driver params at vec4 0: only a vertex stage's are served");
        p = handProgram();
        p.vs.k.driverParamsOffsetVec4 = 8;
        refused(r, p, pass, d, "hand_vs: its driver params at vec4 8 run past its constlen of 8");
        p = handProgram();
        p.fs.k.constantDataSize = 16;   // with no UBO of ir3's to read it through (constantDataUbo 0): nothing could read it
        refused(r, p, pass, d, "hand_fs carries 16 bytes of constant data that no UBO of ir3's reads, or outside its words");
        p = handProgram();
        static const uint32_t imm[4] = {1, 2, 3, 4};
        p.fs.k.immediates = imm;
        p.fs.k.numImmediates = 4;   // one vec4 at 0 of a constlen of 0
        refused(r, p, pass, d, "hand_fs: 1 vec4 of constants at 0 run past its constlen of 0");
        p = handProgram();
        p.vs.k.constlen = 400;
        p.fs.k.constlen = 116;
        refused(r, p, pass, d, "the two stages need 516 vec4 of constants together (400 + 116): the pipeline has 512 (ir3_compiler.c max_const_pipeline)");
    }
    // the vertex stage's shape
    {
        Program p = handProgram();
        p.vs.inputs[p.vs.numInputs++] = StageInput{15, regid(2, 0), 0x3, 0, 0, 0, 0, 0};   // VERT_ATTRIB_GENERIC0: [[attribute(0)]]
        p.vs.numAttributes = 1;
        refused(r, p, pass, d, "hand_vs reads [[attribute(0)]], which the vertex descriptor does not describe");
        p = handProgram();
        p.vs.pointSizeRegid = regid(1, 0);
        // a point size: linked after the position (VPC_VS_PACK.PSIZELOC, PC_VS_OUT_CNTL.PSIZE) whatever is drawn, and a
        // point draw is a point list of that size (CoreAnimation's fixed_vert_lph_gen writes one into its triangles too)
        {
            using namespace a6xx;
            p.link = Linkage{};
            std::string lwhy;
            CHECK(render::link(p.vs, p.fs, &p.link, &lwhy));
            CHECK(p.link.psizeLoc != 0xffu);
            Draw points = d;
            points.primitive = Primitive::kPoint;
            Encoded e(r, p, pass, points);
            CHECK(e.ok);
            if (!e.ok) std::printf("       %s\n", e.error.c_str());
            CHECK_EQ((e.reg(REG_A6XX_VPC_VS_PACK) & A6XX_VPC_VS_PACK_PSIZELOC__MASK) >> A6XX_VPC_VS_PACK_PSIZELOC__SHIFT, p.link.psizeLoc);
            CHECK(e.reg(REG_A6XX_PC_VS_OUT_CNTL) & A6XX_PC_VS_OUT_CNTL_PSIZE);
            const size_t at = e.find(CP_DRAW_INDX_OFFSET);
            CHECK(at != size_t(-1));
            if (at != size_t(-1)) CHECK_EQ(e.stream.words()[at + 1] & 0x3fu, uint32_t(DI_PT_POINTLIST));
        }
        p = handProgram();
        p.vs.clipMask = 1;
        refused(r, p, pass, d, "the vertex clip mask has no matching full-precision output");
        p.vs.outputs[p.vs.numOutputs++] = StageOutput{17, 4, 1, 0};
        refused(r, p, pass, d, "the vertex clip mask has no matching full-precision output");
        p = handProgram();
        p.vs.cullMask = 1;
        refused(r, p, pass, d, "hand_vs writes cull distances: not served");
        p = handProgram();
        p.vs.writesLayer = 1;
        refused(r, p, pass, d, "hand_vs writes a layer or viewport index: not served");
        p = handProgram();
        p.vs.positionRegid = a6xx::kRegidNone;
        refused(r, p, pass, d, "hand_vs writes no position: nothing to rasterize");   // render::link's sentence
    }
    // the fragment stage's shape
    {
        Program p = handProgram();
        p.fs.numColorOutputs = 2;
        p.fs.colorRegid[1] = regid(1, 0);
        // [[color(1)]] with no attachment 1, and [[color(2)]] with nothing at 1 or 2: drawn, the output written nowhere
        // (Metal discards an output whose pipeline slot has no format); a_colour_output_with_no_attachment_is_written_nowhere
        // has the registers
        {
            Encoded e(r, p, pass, d);
            CHECK(e.ok);
        }
        p.fs.numColorOutputs = 3;
        p.fs.colorRegid[1] = a6xx::kRegidNone;
        p.fs.colorRegid[2] = regid(1, 0);
        {
            Encoded e(r, p, pass, d);
            CHECK(e.ok);
        }
        p = handProgram();
        p.fs.numColorOutputs = 9;
        refused(r, p, pass, d, "hand_fs writes 9 colour output(s): 8 at most are served");
        // a stage writing depth is drawn: into a pass with no depth attachment its depth goes nowhere (no DEPTH_REGID,
        // no FRAG_WRITES_Z), and with one it is the depth the attachment takes, after the stage (LATE_Z)
        p = handProgram();
        p.fs.depthRegid = regid(1, 0);
        {
            using namespace a6xx;
            Encoded e(r, p, pass, d);
            CHECK(e.ok);
            CHECK_EQ((e.reg(REG_A6XX_SP_FS_OUTPUT_CNTL0) & A6XX_SP_FS_OUTPUT_CNTL0_DEPTH_REGID__MASK) >> A6XX_SP_FS_OUTPUT_CNTL0_DEPTH_REGID__SHIFT,
                     uint32_t(kRegidNone));
            CHECK_EQ(e.reg(REG_A6XX_RB_FS_OUTPUT_CNTL0) & A6XX_RB_FS_OUTPUT_CNTL0_FRAG_WRITES_Z, 0u);
            TextureDesc zd;
            zd.format = PixelFormat::kDepth32Float;
            zd.width = 64;
            zd.height = 64;
            zd.usage = kTextureUsageRenderTarget;
            std::string zwhy;
            auto z = Texture::make(*r.gpu, zd, &zwhy);
            CHECK(z != nullptr);
            if (z != nullptr) {
                RenderPass zp = pass;
                zp.depth = z.get();
                Encoded ez(r, p, zp, d);
                CHECK(ez.ok);
                CHECK_EQ((ez.reg(REG_A6XX_SP_FS_OUTPUT_CNTL0) & A6XX_SP_FS_OUTPUT_CNTL0_DEPTH_REGID__MASK) >> A6XX_SP_FS_OUTPUT_CNTL0_DEPTH_REGID__SHIFT,
                         uint32_t(regid(1, 0)));
                CHECK(ez.reg(REG_A6XX_RB_FS_OUTPUT_CNTL0) & A6XX_RB_FS_OUTPUT_CNTL0_FRAG_WRITES_Z);
                CHECK_EQ(ez.reg(REG_A6XX_GRAS_SU_DEPTH_PLANE_CNTL), A6XX_GRAS_SU_DEPTH_PLANE_CNTL_Z_MODE(A6XX_LATE_Z));
            }
        }
        p = handProgram();
        p.fs.writesStencilref = 1;
        refused(r, p, pass, d, "hand_fs writes a stencil reference: no stencil attachment is served");
        p = handProgram();
        p.fs.sampleMaskRegid = regid(1, 0);
        refused(r, p, pass, d, "hand_fs writes a sample mask: no multisampling is served");
        p = handProgram();
        p.fs.sampleMaskInRegid = regid(1, 0);
        refused(r, p, pass, d, "hand_fs reads the sample mask: not served");
        p = handProgram();
        p.fs.sampleIdRegid = regid(1, 0);   // served: which sample a stage run once a sample runs for
        {
            using namespace a6xx;
            Encoded sid(r, p, pass, d);
            CHECK(sid.ok);
            CHECK_EQ(sid.reg(REG_A6XX_HLSQ_CONTROL_2_REG) & A6XX_HLSQ_CONTROL_2_REG_SAMPLEID__MASK,
                     A6XX_HLSQ_CONTROL_2_REG_SAMPLEID(regid(1, 0)));
            CHECK(sid.reg(REG_A6XX_RB_RENDER_CONTROL1) & A6XX_RB_RENDER_CONTROL1_SAMPLEID);
            CHECK(sid.reg(REG_A6XX_GRAS_LRZ_PS_INPUT_CNTL) & A6XX_GRAS_LRZ_PS_INPUT_CNTL_SAMPLEID);
        }
        p = handProgram();
        p.fs.ijRegid[a6xx::IJ_PERSP_SAMPLE] = regid(1, 0);
        refused(r, p, pass, d, "hand_fs reads per-sample barycentrics: not served");
        p = handProgram();
        p.fs.perSamp = 1;   // served: PER_SAMP_MODE in both sample registers, the fragment coordinate at the sample
        {
            using namespace a6xx;
            Encoded ps(r, p, pass, d);
            CHECK(ps.ok);
            CHECK_EQ(ps.reg(REG_A6XX_RB_SAMPLE_CNTL), A6XX_RB_SAMPLE_CNTL_PER_SAMP_MODE);
            CHECK_EQ(ps.reg(REG_A6XX_GRAS_SAMPLE_CNTL), A6XX_GRAS_SAMPLE_CNTL_PER_SAMP_MODE);
            CHECK_EQ(ps.reg(REG_A6XX_GRAS_LRZ_PS_INPUT_CNTL), A6XX_GRAS_LRZ_PS_INPUT_CNTL_FRAGCOORDSAMPLEMODE(FRAGCOORD_SAMPLE));
            CHECK_EQ(ps.reg(REG_A6XX_RB_RENDER_CONTROL1) & A6XX_RB_RENDER_CONTROL1_FRAGCOORDSAMPLEMODE__MASK,
                     A6XX_RB_RENDER_CONTROL1_FRAGCOORDSAMPLEMODE(FRAGCOORD_SAMPLE));
            Encoded once(r, handProgram(), pass, d);   // and none of it for a stage run once a pixel
            CHECK_EQ(once.reg(REG_A6XX_RB_SAMPLE_CNTL), 0u);
            CHECK_EQ(once.reg(REG_A6XX_GRAS_SAMPLE_CNTL), 0u);
            CHECK_EQ(once.reg(REG_A6XX_GRAS_LRZ_PS_INPUT_CNTL), 0u);
        }
        p = handProgram();
        p.fs.fbRead = 1;   // a stage that reads its target with no fetch slot of its own: it gets the barrier, nothing to refuse
        {
            Encoded fb(r, p, pass, d);
            CHECK(fb.ok);
        }
        p = handProgram();
        p.fs.dualSrcBlend = 1;   // served: its second colour (DATA1, register r1.x here) is the blend's second source
        p.fs.numColorOutputs = 2;
        p.fs.colorRegid[1] = regid(1, 0);
        {
            using namespace a6xx;
            Encoded e(r, p, pass, d);
            CHECK(e.ok);
            CHECK(e.reg(REG_A6XX_SP_FS_OUTPUT_CNTL0) & A6XX_SP_FS_OUTPUT_CNTL0_DUAL_COLOR_IN_ENABLE);
            CHECK(e.reg(REG_A6XX_RB_FS_OUTPUT_CNTL0) & A6XX_RB_FS_OUTPUT_CNTL0_DUAL_COLOR_IN_ENABLE);
            CHECK(e.reg(REG_A6XX_SP_BLEND_CNTL) & A6XX_SP_BLEND_CNTL_DUAL_COLOR_IN_ENABLE);
            CHECK(e.reg(REG_A6XX_RB_BLEND_CNTL) & A6XX_RB_BLEND_CNTL_DUAL_COLOR_IN_ENABLE);
            CHECK_EQ(e.reg(REG_A6XX_SP_FS_OUTPUT_CNTL1), A6XX_SP_FS_OUTPUT_CNTL1_MRT(1));      // one attachment
            CHECK_EQ(e.reg(regSpFsOutputReg(1)) & 0xff, uint32_t(regid(1, 0)));      // and the second source's register
        }
        p = handProgram();
        p.fs.readsPrimid = 1;
        refused(r, p, pass, d, "hand_fs reads the primitive id: not served");
        p = handProgram();
        p.fs.numSamplerPrefetch = 1;
        refused(r, p, pass, d, "hand_fs prefetches a texture and loads none: ir3's tables disagree");
        // a varying the vertex stage does not write: render::link's sentence
        p = handProgram();
        p.fs.inputs[1] = StageInput{kSlotVar0, uint8_t(regid(0, 2)), 0xf, 0, 0, 1, 0, 0};
        p.fs.numInputs = 2;
        p.fs.totalIn = 4;
        refused(r, p, pass, d, "the fragment stage reads varying slot 32 (VAR0), which the vertex stage does not write");
    }
    // the target
    {
        Program p = handProgram();
        RenderPass none;
        refused(r, p, none, d, "a render pass with no attachment at all: nothing to draw into");
        auto plain = target(r, 64, 64, kTextureUsageRead | kTextureUsageWrite);
        RenderPass notRt;
        notRt.color0 = plain.get();
        refused(r, p, notRt, d, "the 64 x 64 RGBA8Unorm texture was made without render-target usage (MTLTextureUsageRenderTarget, 4); a draw needs it");
        auto uint32 = target(r, 64, 64, kTextureUsageRenderTarget, PixelFormat::kR32Uint);
        RenderPass ints;
        ints.color0 = uint32.get();
        refused(r, p, ints, d, "hand_fs returns floats into R32Uint, which holds integers");
        Program ip = handProgram();
        ip.fs.outputs[0].pad = kElemUint;
        refused(r, ip, pass, d, "hand_fs returns integers into RGBA8Unorm, which holds floats");
        RenderPass nan = pass;
        nan.load = LoadAction::kClear;
        nan.clearColor[1] = std::nan("");
        refused(r, p, nan, d, "a clear colour with a non-finite channel (channel 1) into RGBA8Unorm");
        RenderPass odd = pass;
        odd.load = LoadAction(7);
        refused(r, p, odd, d, "load action 7: MTLLoadAction is DontCare (0), Load (1) or Clear (2)");
        RenderPass dontStore = pass;   // DontCare is served (stored anyway, in sysmem); another number is not
        dontStore.store = StoreAction::kDontCare;
        Encoded dc(r, p, dontStore, d);
        CHECK(dc.ok);
        dontStore.store = StoreAction(5);
        refused(r, p, dontStore, d, "store action 5: Store (1) and DontCare (0) are served");
    }
    // the draw
    {
        Program p = handProgram();
        Draw x = d;
        x.primitive = Primitive(7);
        refused(r, p, pass, x, "primitive 7: MTLPrimitiveType is Point (0), Line (1), LineStrip (2), Triangle (3) or TriangleStrip (4)");
        x = d;
        x.vertexCount = 0;
        refused(r, p, pass, x, "a draw of 0 vertices");
        x = d;
        x.instanceCount = 0;
        refused(r, p, pass, x, "a draw of 0 instances");
        x = d;
        x.viewport.width = NAN;
        refused(r, p, pass, x, "a viewport with a non-finite value");
        x = d;
        x.viewport.width = 0;
        refused(r, p, pass, x, "a viewport of 0 x 64 pixels: both sides must be positive");
        x = d;
        x.viewport.x = 64;   // past the window altogether (one that only reaches past it is drawn, clipped: below)
        refused(r, p, pass, x, "viewport (64.000000, 0.000000, 64.000000, 64.000000) covers no pixel of the 64 x 64 target");
        x = d;
        x.viewport.y = -64;
        refused(r, p, pass, x, "viewport (0.000000, -64.000000, 64.000000, 64.000000) covers no pixel of the 64 x 64 target");
        {
            using namespace a6xx;
            x = d;
            x.viewport.x = -8;
            x.viewport.y = 4;
            x.viewport.width = 100;   // (the window 64 x 64: the viewport scissor clamped to (0, 4)-(63, 63))
            Encoded e(r, p, pass, x);
            CHECK(e.ok);
            CHECK_EQ(e.reg(regGrasScViewportScissor(REG_A6XX_GRAS_SC_VIEWPORT_SCISSOR_TL, 0)), scissorXY(0, 4));
            CHECK_EQ(e.reg(regGrasScViewportScissor(REG_A6XX_GRAS_SC_VIEWPORT_SCISSOR_TL, 0) + 1), scissorXY(63, 63));
        }
        x = d;
        x.scissor = Scissor{32, 0, 33, 64};
        refused(r, p, pass, x, "scissor (32, 0, 33, 64) lies outside the 64 x 64 target");
        x = d;
        x.scissor = Scissor{0, 0, 5, 0};
        refused(r, p, pass, x, "a scissor of 5 x 0 pixels: an empty scissor draws nothing (width 0 means the whole target)");
    }
    CHECK_EQ(r.fake->stats().submits, 0u);
}

// --- the words, against the literals worked out by hand (a6xx-draw.md; tests/a6xx_test.cpp) ---------------------------------

TEST(render_encodes_the_first_triangles_registers) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    Encoded e(r, flatProgram(), pass, wholeDraw());
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    using namespace a6xx;
    // the table: the timestamps zeroed, the border colour entry zeroed, the hole zeroed; the rest untouched
    const uint32_t* tw = e.tableWords();
    for (uint32_t i = 0; i < render::kTableZeroedBytes / 4; i++) CHECK_EQ(tw[render::kTableTimestampsAt / 4 + i], 0u);   // the tail's, the depth ones, the Clears'
    for (uint32_t i = 0; i < 32; i++) CHECK_EQ(tw[render::kTableBorderColorAt / 4 + i], 0u);
    CHECK_EQ(tw[render::kTableZeroedBytes / 4], 0xeeeeeeeeu);
    // the batch start: CP_SET_MODE first, the three invalidates, HLSQ_INVALIDATE_CMD all, a WFI, the static table...
    const auto& w = e.stream.words();
    CHECK_EQ(e.find(CP_SET_MODE), size_t(0));
    CHECK_EQ(w[1], 0u);
    CHECK_EQ(e.findEvent(PC_CCU_INVALIDATE_COLOR), size_t(2));
    CHECK_EQ(e.findEvent(PC_CCU_INVALIDATE_DEPTH), size_t(4));
    CHECK_EQ(e.findEvent(CACHE_INVALIDATE), size_t(6));
    CHECK_EQ(e.reg(REG_A6XX_SP_FLOAT_CNTL), uint32_t(A6XX_SP_FLOAT_CNTL_F16_NO_INF));   // fd6's value (turnip's is 0): a bisect item
    CHECK_EQ(e.reg(REG_A6XX_GRAS_UNKNOWN_8110), 2u);
    CHECK_EQ(e.reg(REG_A6XX_VFD_ADD_OFFSET), uint32_t(A6XX_VFD_ADD_OFFSET_VERTEX));
    CHECK_EQ(e.reg(REG_A6XX_VPC_SO_DISABLE), 1u);   // turnip's static 1 (fd6 writes 0 in its sysmem prep): not switchable yet
    CHECK_EQ(e.reg(REG_A6XX_RB_ALPHA_CONTROL), 0u);
    CHECK_EQ(e.writes(REG_A6XX_RB_ALPHA_CONTROL), 2u);   // the static tail's and blendZsa's
    for (uint32_t i = 0; i < kVfdFetchCount; i++) CHECK_EQ(e.reg(vfdFetchSize(i)), 0u);
    {
        size_t ds = e.find(CP_SET_DRAW_STATE);
        CHECK(ds != size_t(-1));
        CHECK_EQ(w[ds + 1], uint32_t(CP_SET_DRAW_STATE__0_DISABLE_ALL_GROUPS));
        CHECK_EQ(w[ds + 2], 0u);
        CHECK_EQ(w[ds + 3], 0u);
    }
    uint64_t border = e.table->gpuAddress() + render::kTableBorderColorAt;
    CHECK_EQ(e.reg(REG_A6XX_SP_TP_BORDER_COLOR_BASE_ADDR), uint32_t(border));
    CHECK_EQ(e.reg(REG_A6XX_SP_TP_BORDER_COLOR_BASE_ADDR + 1), uint32_t(border >> 32));
    CHECK_EQ(e.reg(REG_A6XX_SP_PS_TP_BORDER_COLOR_BASE_ADDR), uint32_t(border));
    // RB_CCU_CNTL 0x10000000 right after a WFI (the A650's three CCUs: 0x18000000)
    {
        size_t ccu = e.findReg(REG_A6XX_RB_CCU_CNTL);
        CHECK(ccu != size_t(-1));
        CHECK_EQ(w[ccu], ARCTURUS_ENGINE_CHIP == 635 ? 0x10000000u : 0x18000000u);
        pm4::Header before = pm4::decode(w[ccu - 2]);
        CHECK(before.kind == pm4::Header::kCommand && before.opcode == pm4::kWaitForIdle && before.count == 0);
    }
    // the pass begin
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SC_WINDOW_SCISSOR_TL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SC_WINDOW_SCISSOR_BR), 0x003f003fu);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_2D_RESOLVE_CNTL_2), 0x003f003fu);
    CHECK_EQ(e.reg(REG_A6XX_RB_WINDOW_OFFSET), 0u);
    CHECK_EQ(e.reg(REG_A6XX_SP_TP_WINDOW_OFFSET), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_BIN_CONTROL), 0x00c00000u);
    CHECK_EQ(e.reg(REG_A6XX_RB_BIN_CONTROL), 0x00c00000u);
    CHECK_EQ(e.reg(REG_A6XX_RB_BIN_CONTROL2), 0u);
    {
        size_t marker = e.find(CP_SET_MARKER);
        CHECK(marker != size_t(-1));
        CHECK_EQ(w[marker + 1], 1u);   // RM6_DIRECT_RENDER
        CHECK(e.find(CP_SKIP_IB2_ENABLE_GLOBAL) > marker);
        CHECK_EQ(w[e.find(CP_SKIP_IB2_ENABLE_GLOBAL) + 1], 0u);
        CHECK_EQ(w[e.find(CP_SET_VISIBILITY_OVERRIDE) + 1], 1u);
        CHECK(e.find(CP_SET_MODE, marker) != size_t(-1));
    }
    // the begin LRZ_FLUSH (fd6's), the depth-less zs, the target, no MSAA, RB_RENDER_CNTL, LRZ off
    CHECK(e.findEvent(LRZ_FLUSH) != size_t(-1));
    CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_BUFFER_INFO), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_BUFFER_INFO + 5), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_DEPTH_BUFFER_INFO), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_STENCIL_INFO), 0u);
    {
        size_t mrt = e.findReg(regRbMrt(REG_A6XX_RB_MRT_BUF_INFO, 0));
        CHECK(mrt != size_t(-1));
        CHECK_EQ(pm4::decode(w[mrt - 1]).count, 6u);   // six registers, not seven (a seventh is RB_MRT_CONTROL[1])
        CHECK_EQ(w[mrt], 0x30u);
        CHECK_EQ(w[mrt + 1], 4u);
        CHECK_EQ(w[mrt + 2], 0x100u);
        CHECK_EQ(w[mrt + 3], uint32_t(t->gpuAddress()));
        CHECK_EQ(w[mrt + 4], uint32_t(t->gpuAddress() >> 32));
        CHECK_EQ(w[mrt + 5], 0u);
    }
    CHECK_EQ(e.reg(regSpFsMrtReg(0)), 0x30u);
    CHECK_EQ(e.reg(regRbMrtFlagBuffer(REG_A6XX_RB_MRT_FLAG_BUFFER_ADDR, 0)), 0u);
    CHECK_EQ(e.reg(regRbMrtFlagBuffer(REG_A6XX_RB_MRT_FLAG_BUFFER_PITCH, 0)), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_LRZ_MRT_BUF_INFO_0), 0x30u);
    CHECK_EQ(e.reg(REG_A6XX_RB_DITHER_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_SRGB_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_SP_SRGB_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_MAX_LAYER_INDEX), 0u);
    CHECK_EQ(e.reg(REG_A6XX_SP_TP_RAS_MSAA_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_SP_TP_DEST_MSAA_CNTL), 4u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_DEST_MSAA_CNTL), 4u);
    CHECK_EQ(e.reg(REG_A6XX_RB_DEST_MSAA_CNTL), 4u);
    CHECK_EQ(e.reg(REG_A6XX_RB_BLIT_GMEM_MSAA_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_RENDER_CNTL), 0x10u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_LRZ_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_LRZ_CNTL), 0u);
    CHECK_EQ(e.writes(REG_A6XX_GRAS_LRZ_CNTL), 3u);   // the static table's two and lrzOff's
    CHECK_EQ(e.reg(REG_A6XX_GRAS_LRZ_BUFFER_PITCH), 0u);
    // the program config: VS and FS enabled, HS/DS/GS off, the constlens in units of 4 vec4
    CHECK_EQ(e.reg(REG_A6XX_SP_VS_CONFIG), 0x100u);
    CHECK_EQ(e.reg(REG_A6XX_HLSQ_VS_CNTL), 0x102u);
    CHECK_EQ(e.reg(REG_A6XX_SP_HS_CONFIG), 0u);
    CHECK_EQ(e.reg(REG_A6XX_HLSQ_GS_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_CONFIG), 0x100u);
    CHECK_EQ(e.reg(REG_A6XX_HLSQ_FS_CNTL), 0x100u);
    CHECK_EQ(e.reg(REG_A6XX_SP_IBO_COUNT), 0u);
    // the two programs: tri_flat_vs has maxReg 2 (3 full registers), tri_flat_fs maxReg 0 (1)
    CHECK_EQ(e.reg(REG_A6XX_SP_VS_CTRL_REG0), 0x00100180u);   // FULLREGFOOTPRINT 3 << 7 | MERGEDREGS bit 20
    CHECK_EQ(e.reg(REG_A6XX_SP_VS_INSTRLEN), 1u);
    CHECK_EQ(e.reg(REG_A6XX_SP_VS_OBJ_START), uint32_t(e.vsProgram->gpuAddress()));
    CHECK_EQ(e.reg(REG_A6XX_SP_VS_OBJ_START + 1), uint32_t(e.vsProgram->gpuAddress() >> 32));
    CHECK_EQ(e.reg(REG_A6XX_SP_VS_PVT_MEM_PARAM), 0u);
    CHECK_EQ(e.reg(REG_A6XX_SP_VS_PVT_MEM_HW_STACK_OFFSET), 0u);
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_CTRL_REG0), 0x81000080u);   // FULLREGFOOTPRINT 1 << 7 | THREAD64 | UNK24 | MERGEDREGS bit 31
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_INSTRLEN), 1u);
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_OBJ_START), uint32_t(e.fsProgram->gpuAddress()));
    {
        size_t vsLoad = e.findLoad(CP_LOAD_STATE6_GEOM, ST6_SHADER, SB6_VS_SHADER);
        size_t fsLoad = e.findLoad(CP_LOAD_STATE6_FRAG, ST6_SHADER, SB6_FS_SHADER);
        CHECK(vsLoad != size_t(-1) && fsLoad != size_t(-1));
        CHECK_EQ(w[vsLoad + 1], loadState6_0(0, ST6_SHADER, SS6_INDIRECT, SB6_VS_SHADER, 1));
        CHECK_EQ(w[vsLoad + 2], uint32_t(e.vsProgram->gpuAddress()));
        CHECK_EQ(w[fsLoad + 2], uint32_t(e.fsProgram->gpuAddress()));
        CHECK_EQ(e.findLoad(CP_LOAD_STATE6_FRAG, ST6_SHADER, SB6_VS_SHADER), size_t(-1));   // never the FS opcode for the VS
        // tri_flat_vs's two immediates at vec4 1 (c0 is PRIMITIVE_PARAM), padded to one vec4, direct, by the VS opcode
        size_t imm = e.findLoad(CP_LOAD_STATE6_GEOM, ST6_CONSTANTS, SB6_VS_SHADER);
        CHECK(imm != size_t(-1));
        CHECK_EQ(w[imm + 1], loadState6_0(1, ST6_CONSTANTS, SS6_DIRECT, SB6_VS_SHADER, 1));
        CHECK_EQ(pm4::decode(w[imm]).count, 7u);
        CHECK_EQ(w[imm + 4], 0x3f800000u);
        CHECK_EQ(w[imm + 5], 0xbf800000u);
        CHECK_EQ(w[imm + 7], 0u);
        CHECK_EQ(e.findLoad(CP_LOAD_STATE6_FRAG, ST6_CONSTANTS, SB6_FS_SHADER), size_t(-1));   // the FS has none
    }
    // the vertex fetch: no attributes, vertex id in r0.x, the tess/GS registers none, index offset 0
    CHECK_EQ(e.reg(REG_A6XX_PC_MULTIVIEW_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_VFD_CONTROL_0), 0u);
    CHECK_EQ(e.reg(REG_A6XX_VFD_CONTROL_1), 0xfcfcfc00u);
    CHECK_EQ(e.reg(REG_A6XX_VFD_CONTROL_2), 0xfcfcu);
    CHECK_EQ(e.reg(REG_A6XX_VFD_CONTROL_3), 0xfcfcfcfcu);
    CHECK_EQ(e.reg(REG_A6XX_VFD_CONTROL_4), 0xfcu);
    CHECK_EQ(e.reg(REG_A6XX_VFD_CONTROL_5), 0xfcfcu);
    CHECK_EQ(e.reg(REG_A6XX_VFD_CONTROL_6), 0u);
    CHECK_EQ(e.reg(REG_A6XX_VFD_INDEX_OFFSET), 0u);
    CHECK_EQ(e.reg(REG_A6XX_VFD_INSTANCE_START_OFFSET), 0u);
    CHECK_EQ(e.reg(REG_A6XX_PC_RESTART_INDEX), 0xffffffffu);
    // the link, position only: r1.z (regid 6) at location 0, stride 4
    CHECK_EQ(e.reg(regSpVsOutReg(0)), 0x00000f06u);
    CHECK_EQ(e.reg(regSpVsVpcDstReg(0)), 0u);
    CHECK_EQ(e.reg(REG_A6XX_VPC_VS_PACK), 0x00ff0004u);
    CHECK_EQ(e.reg(REG_A6XX_VPC_VS_CLIP_CNTL), 0x00ffff00u);
    CHECK_EQ(e.reg(REG_A6XX_VPC_VS_CLIP_CNTL_V2), 0x00ffff00u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_VS_CL_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_PC_VS_OUT_CNTL), 4u);
    CHECK_EQ(e.reg(REG_A6XX_SP_VS_PRIMITIVE_CNTL), 1u);
    CHECK_EQ(e.reg(REG_A6XX_VPC_VS_LAYER_CNTL), 0x00ffffffu);
    CHECK_EQ(e.reg(REG_A6XX_VPC_VS_LAYER_CNTL_V2), 0x00ffffffu);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_VS_LAYER_CNTL), 0u);
    for (uint32_t i = 0; i < 8; i++) {
        CHECK_EQ(e.reg(regVpcVaryingInterpMode(i)), 0u);
        CHECK_EQ(e.reg(regVpcVaryingPsReplMode(i)), 0u);
    }
    CHECK_EQ(e.reg(REG_A6XX_PC_PS_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_VPC_SO_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_PC_SO_STREAM_CNTL), 0u);
    // the FS's inputs: nothing read, so IJ_WRITE_DISABLE, every regid none, no varying anywhere
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_PREFETCH_CNTL), 0x8u);
    CHECK_EQ(e.reg(REG_A6XX_HLSQ_CONTROL_1_REG), 7u);
    CHECK_EQ(e.reg(REG_A6XX_HLSQ_CONTROL_2_REG), 0xfcfcfcfcu);
    CHECK_EQ(e.reg(REG_A6XX_HLSQ_CONTROL_3_REG), 0xfcfcfcfcu);
    CHECK_EQ(e.reg(REG_A6XX_HLSQ_CONTROL_4_REG), 0xfcfcfcfcu);
    CHECK_EQ(e.reg(REG_A6XX_HLSQ_CONTROL_5_REG), 0xfcfcu);
    CHECK_EQ(e.reg(REG_A6XX_HLSQ_FS_CNTL_0), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_RENDER_CONTROL0), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_RENDER_CONTROL1), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_SAMPLE_CNTL), 0u);
    for (uint32_t i = 0; i < 4; i++) CHECK_EQ(e.reg(regVpcVarDisable(i)), 0xffffffffu);
    CHECK_EQ(e.reg(REG_A6XX_VPC_CNTL_0), 0xff00ff00u);
    // the FS's outputs: colour in r0.x, one target, all four components
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_OUTPUT_CNTL0), 0xfcfcfc00u);
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_OUTPUT_CNTL1), 1u);
    CHECK_EQ(e.reg(regSpFsOutputReg(0)), 0u);
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_RENDER_COMPONENTS), 0xfu);
    CHECK_EQ(e.reg(REG_A6XX_RB_FS_OUTPUT_CNTL0), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_FS_OUTPUT_CNTL1), 1u);
    CHECK_EQ(e.reg(REG_A6XX_RB_RENDER_COMPONENTS), 0xfu);
    // the rasterizer
    CHECK_EQ(e.reg(REG_A6XX_GRAS_CL_CNTL), 0xc0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_CNTL), 0x2014u);   // half-pixel lines, and FRONT_CW: Metal's default Clockwise front (probe 9cu)
    CHECK_EQ(e.reg(REG_A6XX_VPC_POLYGON_MODE), 3u);
    CHECK_EQ(e.reg(REG_A6XX_PC_POLYGON_MODE), 3u);
    CHECK_EQ(e.reg(REG_A6XX_PC_RASTER_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_POINT_MINMAX), 0xffc00001u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_POINT_SIZE), 0x10u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_POLY_OFFSET_OFFSET_CLAMP), 0u);
    // (only on a chip with has_legacy_pipeline_shading_rate: the A650 has not got it, and nothing writes them)
    CHECK_EQ(e.reg(REG_A6XX_RB_UNKNOWN_8A30), a6xx::kHasLegacyPipelineShadingRate ? 0u : Encoded::kNone);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SC_CNTL), 2u);
    CHECK_EQ(e.reg(REG_A6XX_PC_PRIMITIVE_CNTL_0), 0u);
    // the viewport: offsets 32, x scale 32, y scale MINUS 32 (Metal's orientation: the probe's orientation line decides),
    // depth 0..1; the two scissors the whole target; the guardband at its maximum
    {
        size_t vp = e.findReg(REG_A6XX_GRAS_CL_VPORT_XOFFSET);
        CHECK(vp != size_t(-1));
        CHECK_EQ(pm4::decode(w[vp - 1]).count, 6u);
        CHECK_EQ(w[vp], 0x42000000u);
        CHECK_EQ(w[vp + 1], 0x42000000u);
        CHECK_EQ(w[vp + 2], 0x42000000u);
        CHECK_EQ(w[vp + 3], 0xc2000000u);
        CHECK_EQ(w[vp + 4], 0u);
        CHECK_EQ(w[vp + 5], 0x3f800000u);
    }
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SC_VIEWPORT_SCISSOR_TL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SC_VIEWPORT_SCISSOR_TL + 1), 0x003f003fu);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_CL_Z_CLAMP_MIN), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_CL_Z_CLAMP_MIN + 1), 0x3f800000u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_CL_GUARDBAND_CLIP_ADJ), 0x0007fdffu);
    CHECK_EQ(e.reg(REG_A6XX_RB_Z_CLAMP_MIN), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_Z_CLAMP_MAX), 0x3f800000u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SC_SCREEN_SCISSOR_TL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SC_SCREEN_SCISSOR_TL + 1), 0x003f003fu);
    // blending, depth and stencil off
    CHECK_EQ(e.reg(REG_A6XX_SP_BLEND_CNTL), 0x100u);
    CHECK_EQ(e.reg(REG_A6XX_RB_BLEND_CNTL), 0xffff0100u);
    CHECK_EQ(e.reg(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 0)), 0x780u);
    CHECK_EQ(e.reg(regRbMrt(REG_A6XX_RB_MRT_BLEND_CONTROL, 0)), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_BLEND_RED_F32), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_BLEND_ALPHA_F32), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_PLANE_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_DEPTH_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_DEPTH_PLANE_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_STENCIL_CONTROL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_STENCIL_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_STENCILREF), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_STENCILWRMASK), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_Z_BOUNDS_MIN), 0u);
    CHECK_EQ(e.reg(REG_A6XX_RB_Z_BOUNDS_MAX), 0x3f800000u);
    // the draw: TRILIST, AUTO_INDEX, IGNORE_VISIBILITY, one instance, three vertices
    {
        size_t dr = e.find(CP_DRAW_INDX_OFFSET);
        CHECK(dr != size_t(-1));
        CHECK_EQ(pm4::decode(w[dr]).count, 3u);
        CHECK_EQ(w[dr + 1], 0x84u);
        CHECK_EQ(w[dr + 2], 1u);
        CHECK_EQ(w[dr + 3], 3u);
        // the tail after it: a WFI, the CCU colour flush writing 1 to the table (no TIMESTAMP bit) and its wait, LRZ_FLUSH,
        // the cache flush writing 2 and its wait; no RB_DONE_TS
        CHECK(pm4::decode(w[dr + 4]).opcode == pm4::kWaitForIdle);
        size_t ccu = e.findEvent(PC_CCU_FLUSH_COLOR_TS);
        CHECK(ccu > dr);
        CHECK_EQ(pm4::decode(w[ccu]).count, 4u);
        CHECK_EQ(w[ccu + 1], uint32_t(PC_CCU_FLUSH_COLOR_TS));
        CHECK_EQ(w[ccu + 2], uint32_t(e.table->gpuAddress() + render::kTableTimestampsAt));
        CHECK_EQ(w[ccu + 4], 1u);
        size_t wait = e.find(CP_WAIT_REG_MEM, ccu);
        CHECK_EQ(wait, ccu + 5);
        CHECK_EQ(w[wait + 4], 1u);
        size_t lrz = e.findEvent(LRZ_FLUSH);
        while (lrz != size_t(-1) && lrz < dr) {
            size_t next = size_t(-1);
            for (size_t i = lrz + 1 + pm4::decode(w[lrz]).count; i < w.size() && next == size_t(-1);) {
                pm4::Header h = pm4::decode(w[i]);
                if (h.kind == pm4::Header::kCommand && h.opcode == CP_EVENT_WRITE && (w[i + 1] & CP_EVENT_WRITE_0_EVENT__MASK) == LRZ_FLUSH) next = i;
                i += 1 + h.count;
            }
            lrz = next;
        }
        CHECK(lrz != size_t(-1) && lrz > wait);   // the tail's LRZ_FLUSH, beside the begin's
        size_t cache = e.findEvent(CACHE_FLUSH_TS);
        CHECK(cache > lrz);
        CHECK_EQ(w[cache + 2], uint32_t(e.table->gpuAddress() + render::kTableTimestampsAt + 4));
        CHECK_EQ(w[cache + 4], 2u);
        CHECK_EQ(e.find(CP_WAIT_MEM_GTE, cache), cache + 5);
        CHECK_EQ(e.findEvent(RB_DONE_TS), size_t(-1));
        CHECK_EQ(e.find(CP_WAIT_MEM_GTE, cache) + 5, w.size());   // and nothing after the last wait
    }
}

// One or two distances occupy the low vector. Six use both vectors. All three units must agree on the mask
// and the next regular draw must clear it (covered by the position-only register checks above).
TEST(render_encodes_clip_distances_in_vpc_gras_and_pc) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    for (unsigned count : {1u, 2u, 6u, 8u}) {
        auto p = handProgram();
        const uint32_t mask = (1u << count) - 1;
        p.vs.clipMask = uint8_t(mask);
        p.vs.k.maxReg = 3;
        p.vs.outputs[p.vs.numOutputs++] = StageOutput{17, 8, 0, 0};
        if (count > 4) p.vs.outputs[p.vs.numOutputs++] = StageOutput{18, 12, 0, 0};
        Encoded e(r, p, pass, wholeDraw(3));
        CHECK(e.ok);
        const uint32_t clip = mask | (4u << 8) | ((count > 4 ? 8u : 0xffu) << 16);
        CHECK_EQ(e.reg(REG_A6XX_VPC_VS_CLIP_CNTL), clip);
        CHECK_EQ(e.reg(REG_A6XX_VPC_VS_CLIP_CNTL_V2), clip);
        CHECK_EQ(e.reg(REG_A6XX_GRAS_VS_CL_CNTL), mask);
        CHECK_EQ(e.reg(REG_A6XX_PC_VS_OUT_CNTL), (mask << 16) | (4u + count));
        CHECK_EQ(e.reg(regSpVsVpcDstReg(0)), count > 4 ? 0x00080400u : 0x00000400u);
        CHECK_EQ(e.reg(regSpVsOutReg(0)), 0x00080f01u | ((mask & 0xf) << 24));
        if (count > 4) CHECK_EQ(e.reg(regSpVsOutReg(1)), 0x0cu | ((mask >> 4) << 8));
    }
}

TEST(render_encodes_the_varying_link_of_tri_color) {
    // pair 2's numbers from air-vs-fs.md worked by hand over the fixtures' tables: the FS's VAR0 at inloc 0 takes the VS's
    // r4.y (0x11), the position r3.y (0x0d) is appended at location 4, stride 8; the FS reads the perspective pixel
    // barycentrics in r0.x and writes r0.z
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    Encoded e(r, colorProgram(), pass, wholeDraw(6));
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    using namespace a6xx;
    CHECK_EQ(e.reg(regSpVsOutReg(0)), 0x0f0d0f11u);
    CHECK_EQ(e.reg(regSpVsVpcDstReg(0)), 0x00000400u);
    CHECK_EQ(e.reg(REG_A6XX_VPC_VS_PACK), 0x00ff0408u);
    CHECK_EQ(e.reg(REG_A6XX_PC_VS_OUT_CNTL), 8u);
    CHECK_EQ(e.reg(REG_A6XX_SP_VS_PRIMITIVE_CNTL), 2u);
    CHECK_EQ(e.reg(regVpcVarDisable(0)), 0xfffffff0u);
    CHECK_EQ(e.reg(regVpcVarDisable(1)), 0xffffffffu);
    CHECK_EQ(e.reg(REG_A6XX_VPC_CNTL_0), 0xff01ff04u);
    CHECK_EQ(e.reg(regVpcVaryingInterpMode(0)), 0u);   // smooth
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_PREFETCH_CNTL), 0u);   // ij_pixel is read: no IJ_WRITE_DISABLE
    CHECK_EQ(e.reg(REG_A6XX_HLSQ_CONTROL_3_REG), 0xfcfcfc00u);
    CHECK_EQ(e.reg(REG_A6XX_HLSQ_FS_CNTL_0), 2u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_CNTL), 1u);
    CHECK_EQ(e.reg(REG_A6XX_RB_RENDER_CONTROL0), 0x401u);
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_CTRL_REG0), 0x81400100u);   // FULLREGFOOTPRINT 2 | VARYING | UNK24 | MERGEDREGS
    CHECK_EQ(e.reg(regSpFsOutputReg(0)), 2u);
    CHECK_EQ(e.reg(REG_A6XX_SP_VS_CTRL_REG0), 0x00100300u);   // maxReg 5: 6 full registers
    CHECK_EQ(e.reg(REG_A6XX_SP_VS_INSTRLEN), 2u);
    CHECK_EQ(e.stream.words()[e.find(CP_DRAW_INDX_OFFSET) + 3], 6u);
    CHECK_EQ(e.stream.words()[e.findLoad(CP_LOAD_STATE6_GEOM, ST6_SHADER, SB6_VS_SHADER) + 1], loadState6_0(0, ST6_SHADER, SS6_INDIRECT, SB6_VS_SHADER, 2));
    // and the hand-built pair encodes the same shape as tri_flat (position r0.y, vertex id r0.x, colour r0.x)
    Encoded h(r, handProgram(), pass, wholeDraw());
    CHECK(h.ok);
    CHECK_EQ(h.reg(regSpVsOutReg(0)), 0x00000f01u);
    CHECK_EQ(h.reg(REG_A6XX_VPC_VS_PACK), 0x00ff0004u);
    CHECK_EQ(h.reg(REG_A6XX_VFD_CONTROL_1), 0xfcfcfc00u);
    CHECK_EQ(h.reg(REG_A6XX_SP_VS_CTRL_REG0), 0x00100100u);
    CHECK_EQ(h.reg(REG_A6XX_HLSQ_VS_CNTL), 0x102u);
    CHECK_EQ(h.reg(regSpFsOutputReg(0)), 0u);
}

TEST(render_options_switch_each_group_and_each_alternative) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    Draw d = wholeDraw();
    Program p = flatProgram();
    using namespace a6xx;
    const Encoded whole(r, p, pass, d);
    CHECK(whole.ok);
    auto with = [&](void (*change)(render::Options&)) {
        render::Options o;
        change(o);
        return Encoded(r, p, pass, d, o);
    };
    // each group off removes its registers and packets, and only its
    {
        Encoded e = with([](render::Options& o) { o.batchStart = false; });
        CHECK(e.ok);
        CHECK_EQ(e.reg(REG_A6XX_SP_FLOAT_CNTL), Encoded::kNone);
        CHECK_EQ(e.find(CP_SET_DRAW_STATE), size_t(-1));
        CHECK_EQ(e.reg(REG_A6XX_SP_TP_BORDER_COLOR_BASE_ADDR), Encoded::kNone);
        CHECK_EQ(e.writes(REG_A6XX_RB_ALPHA_CONTROL), 1u);   // blendZsa's alone
        CHECK_EQ(e.reg(REG_A6XX_RB_CCU_CNTL), ARCTURUS_ENGINE_CHIP == 635 ? 0x10000000u : 0x18000000u);   // ccuCntl is its own group
        CHECK(e.stream.size() < whole.stream.size());
    }
    {
        Encoded e = with([](render::Options& o) { o.ccuCntl = false; });
        CHECK(e.ok);
        CHECK_EQ(e.reg(REG_A6XX_RB_CCU_CNTL), Encoded::kNone);
    }
    {
        Encoded e = with([](render::Options& o) { o.ccuConcurrentResolve = true; });
        CHECK_EQ(e.reg(REG_A6XX_RB_CCU_CNTL), ARCTURUS_ENGINE_CHIP == 635 ? 0x10000004u : 0x18000004u);
    }
    {
        Encoded e = with([](render::Options& o) { o.passBegin = false; });
        CHECK(e.ok);
        CHECK_EQ(e.reg(REG_A6XX_GRAS_SC_WINDOW_SCISSOR_BR), Encoded::kNone);
        CHECK_EQ(e.reg(REG_A6XX_GRAS_BIN_CONTROL), Encoded::kNone);
        CHECK_EQ(e.find(CP_SET_VISIBILITY_OVERRIDE), size_t(-1));
        CHECK_EQ(e.find(CP_SKIP_IB2_ENABLE_GLOBAL), size_t(-1));
        CHECK(e.find(CP_SET_MARKER) != size_t(-1));   // the marker is its own switch
    }
    {
        Encoded e = with([](render::Options& o) { o.binControlLrzFeedback = true; });
        CHECK_EQ(e.reg(REG_A6XX_GRAS_BIN_CONTROL), 0x03c00000u);
        CHECK_EQ(e.reg(REG_A6XX_RB_BIN_CONTROL), 0x03c00000u);
    }
    {
        Encoded e = with([](render::Options& o) { o.marker = false; });
        CHECK_EQ(e.find(CP_SET_MARKER), size_t(-1));
        CHECK(e.find(CP_SET_VISIBILITY_OVERRIDE) != size_t(-1));
    }
    {
        Encoded e = with([](render::Options& o) { o.zsNone = false; });
        CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_BUFFER_INFO), Encoded::kNone);
        CHECK_EQ(e.reg(REG_A6XX_RB_STENCIL_INFO), Encoded::kNone);
    }
    {
        Encoded e = with([](render::Options& o) { o.mrt = false; });
        CHECK_EQ(e.reg(regRbMrt(REG_A6XX_RB_MRT_BUF_INFO, 0)), Encoded::kNone);
        CHECK_EQ(e.reg(regSpFsMrtReg(0)), Encoded::kNone);
        CHECK_EQ(e.reg(REG_A6XX_GRAS_LRZ_MRT_BUF_INFO_0), Encoded::kNone);
        CHECK_EQ(e.reg(REG_A6XX_RB_SRGB_CNTL), Encoded::kNone);
    }
    {
        Encoded e = with([](render::Options& o) { o.msaaOff = false; });
        CHECK_EQ(e.reg(REG_A6XX_RB_DEST_MSAA_CNTL), Encoded::kNone);
        CHECK_EQ(e.reg(REG_A6XX_RB_BLIT_GMEM_MSAA_CNTL), Encoded::kNone);
    }
    {
        Encoded e = with([](render::Options& o) { o.renderCntl = false; });
        CHECK_EQ(e.reg(REG_A6XX_RB_RENDER_CNTL), Encoded::kNone);
        Encoded z = with([](render::Options& o) { o.renderCntlZero = true; });
        CHECK_EQ(z.reg(REG_A6XX_RB_RENDER_CNTL), 0u);
    }
    {
        Encoded e = with([](render::Options& o) { o.lrzOff = false; });
        CHECK_EQ(e.writes(REG_A6XX_GRAS_LRZ_CNTL), 2u);   // the static table's two remain
        CHECK_EQ(e.reg(REG_A6XX_GRAS_LRZ_BUFFER_PITCH), Encoded::kNone);
        size_t lrz = e.findEvent(LRZ_FLUSH);
        CHECK(lrz > e.find(CP_DRAW_INDX_OFFSET));   // only the tail's LRZ_FLUSH is left
    }
    {
        Encoded e = with([](render::Options& o) { o.programConfig = false; });
        CHECK_EQ(e.reg(REG_A6XX_HLSQ_VS_CNTL), Encoded::kNone);
        CHECK_EQ(e.reg(REG_A6XX_SP_FS_CONFIG), Encoded::kNone);
        CHECK_EQ(e.writes(REG_A6XX_HLSQ_INVALIDATE_CMD), 1u);   // the batch start's alone
    }
    {
        Encoded e = with([](render::Options& o) { o.programVs = false; });
        CHECK_EQ(e.reg(REG_A6XX_SP_VS_CTRL_REG0), Encoded::kNone);
        CHECK_EQ(e.findLoad(CP_LOAD_STATE6_GEOM, ST6_SHADER, SB6_VS_SHADER), size_t(-1));
        CHECK(e.findLoad(CP_LOAD_STATE6_FRAG, ST6_SHADER, SB6_FS_SHADER) != size_t(-1));
        Encoded f = with([](render::Options& o) { o.programFs = false; });
        // (a chip with the early preamble, the A650, has the batch start write it 0: fd6_emit.cc:1079-1081)
        CHECK_EQ(f.reg(REG_A6XX_SP_FS_CTRL_REG0), a6xx::kHasEarlyPreamble ? 0u : Encoded::kNone);
        CHECK_EQ(f.findLoad(CP_LOAD_STATE6_FRAG, ST6_SHADER, SB6_FS_SHADER), size_t(-1));
    }
    {
        Encoded e = with([](render::Options& o) { o.vfd = false; });
        CHECK_EQ(e.reg(REG_A6XX_VFD_CONTROL_1), Encoded::kNone);
        CHECK_EQ(e.reg(REG_A6XX_PC_RESTART_INDEX), Encoded::kNone);
        CHECK_EQ(e.writes(REG_A6XX_PC_MULTIVIEW_CNTL), 1u);   // the static table's
    }
    {
        Encoded e = with([](render::Options& o) { o.vpc = false; });
        CHECK_EQ(e.reg(REG_A6XX_VPC_VS_PACK), Encoded::kNone);
        CHECK_EQ(e.reg(regSpVsOutReg(0)), Encoded::kNone);
        CHECK_EQ(e.reg(regVpcVaryingInterpMode(7)), Encoded::kNone);
    }
    {
        Encoded e = with([](render::Options& o) { o.fsInputs = false; });
        CHECK_EQ(e.reg(REG_A6XX_HLSQ_CONTROL_3_REG), Encoded::kNone);
        CHECK_EQ(e.reg(REG_A6XX_VPC_CNTL_0), Encoded::kNone);
        CHECK_EQ(e.reg(regVpcVarDisable(3)), Encoded::kNone);
        CHECK_EQ(e.writes(REG_A6XX_HLSQ_CONTROL_5_REG), 1u);   // the static table's
    }
    {
        Encoded e = with([](render::Options& o) { o.fsOutputs = false; });
        CHECK_EQ(e.reg(regSpFsOutputReg(0)), Encoded::kNone);
        CHECK_EQ(e.reg(REG_A6XX_RB_RENDER_COMPONENTS), Encoded::kNone);
    }
    {
        Encoded e = with([](render::Options& o) { o.rast = false; });
        CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_CNTL), Encoded::kNone);
        CHECK_EQ(e.reg(REG_A6XX_GRAS_CL_CNTL), Encoded::kNone);
        CHECK_EQ(e.writes(REG_A6XX_GRAS_SC_CNTL), 1u);   // the static table's
    }
    {
        Encoded e = with([](render::Options& o) { o.viewportScissor = false; });
        CHECK_EQ(e.reg(REG_A6XX_GRAS_CL_VPORT_XOFFSET), Encoded::kNone);
        CHECK_EQ(e.reg(REG_A6XX_GRAS_CL_GUARDBAND_CLIP_ADJ), Encoded::kNone);
        CHECK_EQ(e.reg(REG_A6XX_GRAS_SC_SCREEN_SCISSOR_TL), Encoded::kNone);
    }
    {
        Encoded e = with([](render::Options& o) { o.blendZsa = false; });
        CHECK_EQ(e.reg(REG_A6XX_RB_BLEND_CNTL), Encoded::kNone);
        CHECK_EQ(e.reg(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 0)), Encoded::kNone);
        CHECK_EQ(e.reg(REG_A6XX_RB_Z_BOUNDS_MAX), Encoded::kNone);
    }
    {
        Encoded e = with([](render::Options& o) { o.visCullUse = true; });
        CHECK_EQ(e.stream.words()[e.find(CP_DRAW_INDX_OFFSET) + 1], 0x184u);
    }
    {
        Encoded e = with([](render::Options& o) { o.tailCcuFlush = false; });
        CHECK_EQ(e.findEvent(PC_CCU_FLUSH_COLOR_TS), size_t(-1));
        CHECK_EQ(e.find(CP_WAIT_REG_MEM), size_t(-1));
        CHECK(e.findEvent(CACHE_FLUSH_TS) != size_t(-1));
    }
    {
        Encoded e = with([](render::Options& o) { o.tailLrzFlush = false; });
        CHECK(e.findEvent(LRZ_FLUSH) < e.find(CP_DRAW_INDX_OFFSET));   // the begin's stays, the tail's goes
        size_t dr = e.find(CP_DRAW_INDX_OFFSET);
        bool after = false;
        for (size_t i = dr; i < e.stream.size();) {
            pm4::Header h = pm4::decode(e.stream.words()[i]);
            after = after || (h.kind == pm4::Header::kCommand && h.opcode == CP_EVENT_WRITE && (e.stream.words()[i + 1] & CP_EVENT_WRITE_0_EVENT__MASK) == LRZ_FLUSH);
            i += 1 + h.count;
        }
        CHECK(!after);
    }
    {
        Encoded e = with([](render::Options& o) { o.tailCacheFlush = false; });
        CHECK_EQ(e.findEvent(CACHE_FLUSH_TS), size_t(-1));
        CHECK_EQ(e.find(CP_WAIT_MEM_GTE), size_t(-1));
    }
    {
        Encoded e = with([](render::Options& o) { o.tailRbDone = true; });
        size_t rb = e.findEvent(RB_DONE_TS);
        CHECK(rb != size_t(-1));
        CHECK_EQ(e.stream.words()[rb + 2], uint32_t(e.table->gpuAddress() + render::kTableTimestampsAt + 8));
        CHECK_EQ(e.stream.words()[rb + 4], 3u);
        CHECK(e.findEvent(PC_CCU_FLUSH_COLOR_TS) < rb && rb < e.findEvent(CACHE_FLUSH_TS));
    }
    {
        Encoded e = with([](render::Options& o) { o.tailTimestampBit = true; });
        size_t ccu = e.findEvent(PC_CCU_FLUSH_COLOR_TS);
        CHECK((e.stream.words()[ccu + 1] & CP_EVENT_WRITE_0_TIMESTAMP) != 0);
        CHECK((whole.stream.words()[whole.findEvent(PC_CCU_FLUSH_COLOR_TS) + 1] & CP_EVENT_WRITE_0_TIMESTAMP) == 0);
    }
    // the draw's own knobs: a half viewport, a scissor, a vertex start, a strip, a 48x20 target
    {
        Draw half = d;
        half.viewport = Viewport{0, 0, 32, 64, 0, 1};
        Encoded e(r, p, pass, half);
        CHECK(e.ok);
        size_t vp = e.findReg(REG_A6XX_GRAS_CL_VPORT_XOFFSET);
        CHECK_EQ(e.stream.words()[vp], 0x41800000u);       // x offset 16
        CHECK_EQ(e.stream.words()[vp + 1], 0x41800000u);   // x scale 16
        CHECK_EQ(e.stream.words()[vp + 2], 0x42000000u);   // y offset 32
        CHECK_EQ(e.stream.words()[vp + 3], 0xc2000000u);   // y scale -32
        CHECK_EQ(e.reg(REG_A6XX_GRAS_SC_VIEWPORT_SCISSOR_TL + 1), 0x003f001fu);
        CHECK_EQ(e.reg(REG_A6XX_GRAS_SC_SCREEN_SCISSOR_TL + 1), 0x003f003fu);   // the scissor stays the whole target
        CHECK_EQ(e.reg(REG_A6XX_GRAS_CL_GUARDBAND_CLIP_ADJ), 0x0007fdffu);       // 16/16: still MAX_GB (exponent 11)
        Draw sc = d;
        sc.scissor = Scissor{8, 4, 16, 32};
        Encoded s(r, p, pass, sc);
        CHECK(s.ok);
        CHECK_EQ(s.reg(REG_A6XX_GRAS_SC_SCREEN_SCISSOR_TL), 0x00040008u);
        CHECK_EQ(s.reg(REG_A6XX_GRAS_SC_SCREEN_SCISSOR_TL + 1), 0x00230017u);
        Draw from3 = d;
        from3.vertexStart = 3;
        Encoded f(r, p, pass, from3);
        CHECK_EQ(f.reg(REG_A6XX_VFD_INDEX_OFFSET), 3u);
        Draw strip = d;
        strip.primitive = Primitive::kTriangleStrip;
        strip.vertexCount = 4;
        Encoded st(r, p, pass, strip);
        CHECK_EQ(st.stream.words()[st.find(CP_DRAW_INDX_OFFSET) + 1], 0x86u);   // DI_PT_TRISTRIP 6
        CHECK_EQ(st.stream.words()[st.find(CP_DRAW_INDX_OFFSET) + 3], 4u);
        auto small = target(r, 48, 20);
        RenderPass sp;
        sp.color0 = small.get();
        Encoded o(r, p, sp, wholeDraw(3, 48, 20));
        CHECK(o.ok);
        CHECK_EQ(o.reg(REG_A6XX_GRAS_SC_WINDOW_SCISSOR_BR), 0x0013002fu);
        CHECK_EQ(o.reg(regRbMrt(REG_A6XX_RB_MRT_PITCH, 0)), 4u);
        CHECK_EQ(o.reg(regRbMrt(REG_A6XX_RB_MRT_ARRAY_PITCH, 0)), 0x80u);
        size_t ovp = o.findReg(REG_A6XX_GRAS_CL_VPORT_XOFFSET);
        CHECK_EQ(o.stream.words()[ovp], 0x41c00000u);       // 24
        CHECK_EQ(o.stream.words()[ovp + 2], 0x41200000u);   // 10
        CHECK_EQ(o.stream.words()[ovp + 3], 0xc1200000u);   // -10
        // an sRGB target sets both sRGB bits; a BGRA one the swap
        auto srgb = target(r, 64, 64, kTextureUsageRenderTarget, PixelFormat::kBGRA8UnormSrgb);
        RenderPass sg;
        sg.color0 = srgb.get();
        Encoded g(r, p, sg, d);
        CHECK(g.ok);
        CHECK_EQ(g.reg(REG_A6XX_RB_SRGB_CNTL), 1u);
        CHECK_EQ(g.reg(REG_A6XX_SP_SRGB_CNTL), 1u);
        CHECK_EQ(g.reg(regRbMrt(REG_A6XX_RB_MRT_BUF_INFO, 0)), 0x2030u);
    }
}

// --- draws that complete on the fake, read back through lastDraw --------------------------------------------------------

namespace {
// one draw through CommandBuffer::draw, committed and waited for; the command buffer is returned for its status and error
std::shared_ptr<CommandBuffer> drawOnce(Rig& r, const Program& p, const RenderPass& pass, const Draw& d, const render::Options& o = render::Options{},
                                        const Bindings& vsb = Bindings{}, const Bindings& fsb = Bindings{}) {
    auto cb = r.queue->commandBuffer();
    if (cb->draw(p, pass, d, vsb, fsb, o)) {
        cb->commit();
        cb->waitUntilCompleted();
    }
    return cb;
}

bool allWords(const Texture& t, uint32_t value) {
    auto* w = static_cast<const uint32_t*>(t.contents());
    for (uint64_t i = 0; i < t.buffer()->length() / 4; i++) {
        if (w[i] != value) return false;
    }
    return true;
}

void fillWords(const Texture& t, uint32_t value) {
    auto* w = static_cast<uint32_t*>(t.contents());
    for (uint64_t i = 0; i < t.buffer()->length() / 4; i++) w[i] = value;
}
}  // namespace

TEST(a_draw_of_tri_flat_holds_together_and_the_fake_does_not_rasterize_it) {
    Rig r;
    auto t = target(r);
    fillWords(*t, 0xa5a5a5a5u);
    RenderPass pass;
    pass.color0 = t.get();
    auto cb = drawOnce(r, flatProgram(), pass, wholeDraw());
    CHECK(cb->error().empty());
    if (!cb->error().empty()) std::printf("       %s\n", cb->error().c_str());
    CHECK(cb->status() == CommandBuffer::kCompleted);
    FakeGpu::Stats s = r.fake->stats();
    CHECK_EQ(s.faults, 0u);
    CHECK_EQ(s.submits, 1u);
    CHECK_EQ(s.draws, 1u);
    CHECK_EQ(s.dispatches, 0u);
    const FakeGpu::Draw& d = s.lastDraw;
    CHECK_EQ(d.primType, 4u);        // DI_PT_TRILIST
    CHECK_EQ(d.sourceSelect, 2u);    // DI_SRC_SEL_AUTO_INDEX
    CHECK_EQ(d.visCull, 0u);         // IGNORE_VISIBILITY
    CHECK_EQ(d.numInstances, 1u);
    CHECK_EQ(d.numIndices, 3u);
    CHECK_EQ(d.vsProgram % 128, 0u);
    CHECK_EQ(d.fsProgram % 128, 0u);
    CHECK(d.vsProgram != d.fsProgram);
    CHECK_EQ(d.vsInstrlen, 1u);
    CHECK_EQ(d.fsInstrlen, 1u);
    CHECK_EQ(d.vsConstlen, 8u);
    CHECK_EQ(d.fsConstlen, 0u);
    CHECK_EQ(d.vsConsts.size(), size_t(1));   // tri_flat_vs's immediates: one vec4 at 1, direct
    CHECK_EQ(d.vsConsts[0].dstOffVec4, 1u);
    CHECK_EQ(d.vsConsts[0].units, 1u);
    CHECK(d.vsConsts[0].direct);
    CHECK_EQ(d.fsConsts.size(), size_t(0));
    // the target as the registers name it, against the Texture
    CHECK_EQ(d.mrtFormat, 48u);
    CHECK_EQ(d.mrtSwap, 0u);
    CHECK_EQ(d.mrtTileMode, 0u);
    CHECK_EQ(d.mrtPitch, uint32_t(t->bytesPerRow()));
    CHECK_EQ(d.mrtPitch, 256u);
    CHECK_EQ(d.mrtArrayPitch, uint32_t(t->buffer()->length()));
    CHECK_EQ(d.mrtBase, t->gpuAddress());
    CHECK_EQ(d.spFsMrtReg, 0x30u);
    CHECK_EQ(d.renderComponents, 0xfu);
    CHECK_EQ(d.fsRenderComponents, 0xfu);
    CHECK_EQ(d.mrtCount, 1u);
    for (int i = 0; i < 2; i++) {
        CHECK_EQ(d.windowScissor[i], 0u);
        CHECK_EQ(d.screenScissor[i], 0u);
        CHECK_EQ(d.viewportScissor[i], 0u);
        // (the window of a tile is its whole bin: 64 wide on the A635, 96 on the A650, past the target's edge as
        // turnip's are; what is drawn stops at the screen scissor)
        CHECK_EQ(d.windowScissor[2 + i], ARCTURUS_ENGINE_CHIP == 635 || i == 1 ? 63u : 95u);
        CHECK_EQ(d.screenScissor[2 + i], 63u);
        CHECK_EQ(d.viewportScissor[2 + i], 63u);
    }
    // the viewport's six floats, the y scale NEGATIVE
    CHECK(d.viewport[0] == 32.0f && d.viewport[1] == 32.0f && d.viewport[2] == 32.0f);
    CHECK(d.viewport[3] == -32.0f);
    CHECK(d.viewport[4] == 0.0f && d.viewport[5] == 1.0f);
    CHECK_EQ(d.vertexIdRegid, 0u);   // r0.x
    CHECK_EQ(d.vfdFetchCount, 0u);
    CHECK_EQ(d.vfdDecodeCount, 0u);
    CHECK_EQ(d.vertexIndexOffset, 0u);
    CHECK_EQ(d.positionLoc, 0u);
    CHECK_EQ(d.strideInVpc, 4u);
    CHECK_EQ(d.vsOutCount, 1u);
    CHECK_EQ(d.numNonPosVar, 0u);
    CHECK_EQ(d.spFsOutputReg0, 0u);   // r0.x
    CHECK(d.ccuFlushed && d.cacheFlushed);
    // the fake has no rasterizer: it says so here, so that nobody reads "completed" as "drawn"
    CHECK(allWords(*t, 0xa5a5a5a5u));
}

TEST(a_draw_of_tri_color_and_of_the_hand_built_pair_hold_together) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    auto cb = drawOnce(r, colorProgram(), pass, wholeDraw(6));
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (!cb->error().empty()) std::printf("       %s\n", cb->error().c_str());
    FakeGpu::Stats s = r.fake->stats();
    CHECK_EQ(s.faults, 0u);
    CHECK_EQ(s.draws, 1u);
    CHECK_EQ(s.lastDraw.numIndices, 6u);
    CHECK_EQ(s.lastDraw.vsInstrlen, 2u);
    CHECK_EQ(s.lastDraw.positionLoc, 4u);
    CHECK_EQ(s.lastDraw.strideInVpc, 8u);
    CHECK_EQ(s.lastDraw.vsOutCount, 2u);
    CHECK_EQ(s.lastDraw.numNonPosVar, 4u);
    CHECK_EQ(s.lastDraw.spFsOutputReg0, 2u);   // r0.z
    CHECK_EQ(s.lastDraw.vsConsts.size(), size_t(1));
    // the hand-built pair, then a half viewport, a scissor, a vertex start and a strip, each its own command buffer
    auto h = drawOnce(r, handProgram(), pass, wholeDraw());
    CHECK(h->status() == CommandBuffer::kCompleted);
    CHECK_EQ(r.fake->stats().lastDraw.spFsOutputReg0, 0u);
    CHECK_EQ(r.fake->stats().lastDraw.vsConsts.size(), size_t(0));
    Draw half = wholeDraw();
    half.viewport = Viewport{0, 0, 32, 64, 0, 1};
    half.vertexStart = 3;
    half.scissor = Scissor{8, 4, 16, 32};
    half.primitive = Primitive::kTriangleStrip;
    half.vertexCount = 4;
    auto hv = drawOnce(r, flatProgram(), pass, half);
    CHECK(hv->status() == CommandBuffer::kCompleted);
    s = r.fake->stats();
    CHECK_EQ(s.faults, 0u);
    CHECK_EQ(s.draws, 3u);
    CHECK_EQ(s.lastDraw.primType, 6u);   // DI_PT_TRISTRIP
    CHECK_EQ(s.lastDraw.numIndices, 4u);
    CHECK_EQ(s.lastDraw.vertexIndexOffset, 3u);
    CHECK(s.lastDraw.viewport[0] == 16.0f && s.lastDraw.viewport[1] == 16.0f && s.lastDraw.viewport[2] == 32.0f && s.lastDraw.viewport[3] == -32.0f);
    CHECK_EQ(s.lastDraw.viewportScissor[2], 31u);
    CHECK_EQ(s.lastDraw.viewportScissor[3], 63u);
    CHECK_EQ(s.lastDraw.screenScissor[0], 8u);
    CHECK_EQ(s.lastDraw.screenScissor[1], 4u);
    CHECK_EQ(s.lastDraw.screenScissor[2], 23u);
    CHECK_EQ(s.lastDraw.screenScissor[3], 35u);
    // two passes in one command buffer: two draws, each flushed by its own tail
    auto two = r.queue->commandBuffer();
    CHECK(two->draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{}));
    CHECK(two->draw(flatProgram(), pass, wholeDraw(6), Bindings{}, Bindings{}));
    two->commit();
    two->waitUntilCompleted();
    CHECK(two->status() == CommandBuffer::kCompleted);
    CHECK_EQ(r.fake->stats().draws, 5u);
    CHECK_EQ(r.fake->stats().faults, 0u);
    // a 48x20 target: 192-byte rows at a pitch of 256, 20 rows counted to 24 inside the 8192-byte buffer
    auto small = target(r, 48, 20);
    RenderPass sp;
    sp.color0 = small.get();
    render::Options sysmem;
    sysmem.gmem = false;   // (the window checked is a sysmem pass's: a tile's is its bin)
    auto sm = drawOnce(r, flatProgram(), sp, wholeDraw(3, 48, 20), sysmem);
    CHECK(sm->status() == CommandBuffer::kCompleted);
    CHECK_EQ(r.fake->stats().lastDraw.windowScissor[2], 47u);
    CHECK_EQ(r.fake->stats().lastDraw.windowScissor[3], 19u);
    CHECK_EQ(r.fake->stats().lastDraw.mrtArrayPitch, 8192u);
    // the alternatives the bisect runs all hold together on the fake (what the hardware wants of them is the phone's)
    for (auto change : {+[](render::Options& o) { o.visCullUse = true; }, +[](render::Options& o) { o.binControlLrzFeedback = true; },
                        +[](render::Options& o) { o.ccuConcurrentResolve = true; }, +[](render::Options& o) { o.renderCntlZero = true; },
                        +[](render::Options& o) { o.tailRbDone = true; }, +[](render::Options& o) { o.batchStart = false; },
                        +[](render::Options& o) { o.tailLrzFlush = false; }, +[](render::Options& o) { o.lrzOff = false; },
                        +[](render::Options& o) { o.zsNone = false; }, +[](render::Options& o) { o.renderCntl = false; },
                        +[](render::Options& o) { o.rast = false; }, +[](render::Options& o) { o.vfd = false; },
                        +[](render::Options& o) { o.fsInputs = false; }}) {
        render::Options o;
        change(o);
        auto c = drawOnce(r, flatProgram(), pass, wholeDraw(), o);
        CHECK(c->status() == CommandBuffer::kCompleted);
        if (c->status() != CommandBuffer::kCompleted) std::printf("       %s\n", r.fake->stats().lastFault.c_str());
    }
    CHECK_EQ(r.fake->stats().faults, 0u);
    CHECK_EQ(r.fake->stats().lastDraw.visCull, 0u);
    auto v = drawOnce(r, flatProgram(), pass, wholeDraw(), [] { render::Options o; o.visCullUse = true; return o; }());
    CHECK(v->status() == CommandBuffer::kCompleted);
    CHECK_EQ(r.fake->stats().lastDraw.visCull, 1u);
}

// --- the fake can fail: one class of fault at a time, a mutation twin per check -----------------------------------------------

namespace {
bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

// WORDS run raw: the fault the fake stopped on (and a check that it did stop)
std::string faultOf(Rig& r, const std::vector<uint32_t>& words) {
    uint32_t faultsBefore = r.fake->stats().faults;
    Raw raw(r);
    int e = raw.submit(words);
    CHECK_EQ(e, ETIMEDOUT);
    CHECK_EQ(r.fake->stats().faults, faultsBefore + 1);
    return r.fake->stats().lastFault;
}

// the flat draw encoded over a fresh rig, with its words as a vector to mutate
struct Twin {
    explicit Twin(const render::Options& o = render::Options{}) : t(target(r)), pass(), e(r, flatProgram(), (pass.color0 = t.get(), pass), wholeDraw(), o) {
        CHECK(e.ok);
        words = e.stream.words();
    }
    // the value word of register REG in the stream, asserting it is there
    uint32_t& at(uint32_t reg) {
        size_t i = e.findReg(reg);
        CHECK(i != size_t(-1));
        return words[i == size_t(-1) ? 0 : i];
    }
    std::string fault() { return faultOf(r, words); }
    Rig r;
    std::shared_ptr<Texture> t;
    RenderPass pass;
    Encoded e;
    std::vector<uint32_t> words;
};
}  // namespace

TEST(the_fake_accepts_the_unmutated_flat_draw_raw) {
    // the twins below start from this stream: it must pass as it is, or every refusal below would pass for the wrong reason
    Twin w;
    Raw raw(w.r);
    CHECK_EQ(raw.submit(w.words), 0);
    CHECK_EQ(w.r.fake->stats().faults, 0u);
    CHECK_EQ(w.r.fake->stats().draws, 1u);
    // the pass's table was written by the tail's two events (the values their waits read): 1 by the CCU flush, 2 by the cache flush
    CHECK_EQ(w.e.tableWords()[0], 1u);
    CHECK_EQ(w.e.tableWords()[1], 2u);
    CHECK_EQ(w.e.tableWords()[2], 0u);   // RB_DONE_TS's word, off by default
}

TEST(the_fake_refuses_a_draw_packet_that_is_not_the_three_word_triangle_form) {
    using namespace a6xx;
    {
        // the 7-word form pointing at no index buffer: outside every buffer
        Twin w;
        size_t dr = w.e.find(CP_DRAW_INDX_OFFSET);
        std::vector<uint32_t> seven = {drawIndxOffset0(DI_PT_TRILIST, DI_SRC_SEL_DMA, IGNORE_VISIBILITY) | CP_DRAW_INDX_OFFSET_0_INDEX_SIZE(INDEX4_SIZE_16_BIT),
                                       1, 3, 0, 0, 0, 3};
        w.words.erase(w.words.begin() + dr, w.words.begin() + dr + 4);
        w.words.insert(w.words.begin() + dr, pm4::type7(CP_DRAW_INDX_OFFSET, 7));
        w.words.insert(w.words.begin() + dr + 1, seven.begin(), seven.end());
        CHECK(has(w.fault(), "an indexed draw of 3 indices from 0, MAX_INDICES 3, FIRST_INDX 0: outside every buffer, misaligned, or more than the buffer holds"));
    }
    {
        Twin w;
        size_t dr = w.e.find(CP_DRAW_INDX_OFFSET);
        w.words.erase(w.words.begin() + dr, w.words.begin() + dr + 4);
        std::vector<uint32_t> five = {pm4::type7(CP_DRAW_INDX_OFFSET, 5), drawIndxOffset0(DI_PT_TRILIST, DI_SRC_SEL_DMA, IGNORE_VISIBILITY), 1, 3, 0, 0};
        w.words.insert(w.words.begin() + dr, five.begin(), five.end());
        CHECK(has(w.fault(), "CP_DRAW_INDX_OFFSET of 5 words"));
    }
    {
        Twin w;
        w.words[w.e.find(CP_DRAW_INDX_OFFSET) + 1] = drawIndxOffset0(DI_PT_POINTLIST, DI_SRC_SEL_AUTO_INDEX, IGNORE_VISIBILITY);
        CHECK(has(w.fault(), "a draw of primitive type 9: triangle lists (4) and strips (6) and line lists (2) and strips (3) are what this GPU model runs"));
    }
    {
        Twin w;
        w.words[w.e.find(CP_DRAW_INDX_OFFSET) + 1] = drawIndxOffset0(DI_PT_TRILIST, DI_SRC_SEL_DMA, IGNORE_VISIBILITY);
        CHECK(has(w.fault(), "a draw whose indices come from source 0 in a 3-word packet: AUTO_INDEX (2) takes 3 words, DMA (0) 7"));
    }
    {
        Twin w;
        w.words[w.e.find(CP_DRAW_INDX_OFFSET) + 2] = 0;
        CHECK(has(w.fault(), "a draw of 0 instances"));
    }
    {
        Twin w;
        w.words[w.e.find(CP_DRAW_INDX_OFFSET) + 3] = 0;
        CHECK(has(w.fault(), "a draw of 0 vertices"));
    }
}

TEST(the_fake_refuses_a_draw_outside_a_begun_sysmem_pass) {
    using namespace a6xx;
    {
        render::Options o;
        o.marker = false;
        Twin w(o);
        CHECK(has(w.fault(), "a draw before CP_SET_MARKER RM6_DIRECT_RENDER: the sysmem pass was not begun in this submission"));
    }
    {
        Twin w;
        w.at(REG_A6XX_GRAS_BIN_CONTROL) = binControl(RENDERING_PASS, BUFFERS_IN_GMEM, LRZ_FEEDBACK_NONE, 64, 64);
        CHECK(has(w.fault(), "GRAS_BIN_CONTROL 0x402: a draw outside a sysmem pass (BUFFERS_IN_SYSMEM, no bins, RENDERING_PASS): GMEM rendering is not what this GPU model runs"));
    }
    {
        Twin w;
        w.at(REG_A6XX_RB_BIN_CONTROL) = binControl(BINNING_PASS, BUFFERS_IN_SYSMEM, LRZ_FEEDBACK_NONE);
        CHECK(has(w.fault(), "RB_BIN_CONTROL 0xc40000: a draw outside a sysmem pass"));
    }
    {
        render::Options o;
        o.passBegin = false;   // the marker alone, no BIN_CONTROL: the registers' power-up zeros say GMEM
        Twin w(o);
        CHECK(has(w.fault(), "GRAS_BIN_CONTROL 0: a draw outside a sysmem pass"));
    }
}

TEST(the_fake_refuses_a_draw_whose_stages_do_not_hold_together) {
    using namespace a6xx;
    {
        Twin w;
        w.at(REG_A6XX_HLSQ_VS_CNTL) = 0;
        CHECK(has(w.fault(), "a draw with the vertex stage not enabled in both HLSQ_xS_CNTL and SP_xS_CONFIG"));
    }
    {
        Twin w;
        w.at(REG_A6XX_SP_FS_CONFIG) = 0;
        CHECK(has(w.fault(), "a draw with the fragment stage not enabled in both HLSQ_xS_CNTL and SP_xS_CONFIG"));
    }
    {
        Twin w;
        w.at(REG_A6XX_SP_HS_CONFIG) = 0x100;
        CHECK(has(w.fault(), "a geometry or tessellation stage enabled (HLSQ_HS/DS/GS_CNTL or SP_HS/DS/GS_CONFIG not 0): not served"));
    }
    {
        render::Options o;
        o.programConfig = false;
        Twin w(o);
        CHECK(has(w.fault(), "a draw with the vertex stage not enabled"));
    }
    {
        Twin w;
        w.at(REG_A6XX_SP_VS_INSTRLEN) = 0;
        CHECK(has(w.fault(), "a draw with the vertex stage's SP_xS_INSTRLEN 0"));
    }
    {
        Twin w;
        w.at(REG_A6XX_SP_FS_OBJ_START) += 32;   // 32-aligned, as the XML allows, is not the 128 the preload unit wants
        CHECK(has(w.fault(), "the fragment program at SP_xS_OBJ_START"));
        CHECK(has(w.r.fake->stats().lastFault, "outside every buffer or not 128-byte aligned"));
    }
    {
        Twin w;
        w.at(REG_A6XX_SP_VS_OBJ_START + 1) = 0x7;   // a high word that no buffer has
        CHECK(has(w.fault(), "the vertex program at SP_xS_OBJ_START 0x7"));
    }
    {
        Twin w;
        size_t load = w.e.findLoad(CP_LOAD_STATE6_GEOM, ST6_SHADER, SB6_VS_SHADER);
        w.words[load + 2] += 128;   // preloaded from 128 bytes further into the same page
        CHECK(has(w.fault(), "a draw without the vertex program preloaded from where SP_xS_OBJ_START points (ST6_SHADER into its own block, by its own opcode)"));
    }
    {
        Twin w;
        size_t load = w.e.findLoad(CP_LOAD_STATE6_FRAG, ST6_SHADER, SB6_FS_SHADER);
        w.words[load + 1] = loadState6_0(0, ST6_SHADER, SS6_INDIRECT, SB6_FS_SHADER, 2);
        CHECK(has(w.fault(), "a preload of 2 units for a fragment program of 1"));
    }
    {
        Twin w;
        size_t load = w.e.findLoad(CP_LOAD_STATE6_GEOM, ST6_SHADER, SB6_VS_SHADER);
        w.words[load] = pm4::type7(CP_LOAD_STATE6_FRAG, 3);   // the VS's program by the FS's opcode
        CHECK(has(w.fault(), "CP_LOAD_STATE6_FRAG for state block 8: the vertex stage's loads go by CP_LOAD_STATE6_GEOM (tu6_stage2opcode)"));
    }
    {
        Twin w;
        size_t load = w.e.findLoad(CP_LOAD_STATE6_FRAG, ST6_SHADER, SB6_FS_SHADER);
        w.words[load] = pm4::type7(CP_LOAD_STATE6_GEOM, 3);
        CHECK(has(w.fault(), "CP_LOAD_STATE6_GEOM for state block 12: the fragment stage's loads go by CP_LOAD_STATE6_FRAG (tu6_stage2opcode)"));
    }
    {
        Twin w;
        size_t imm = w.e.findLoad(CP_LOAD_STATE6_GEOM, ST6_CONSTANTS, SB6_VS_SHADER);
        w.words[imm + 1] = loadState6_0(8, ST6_CONSTANTS, SS6_DIRECT, SB6_VS_SHADER, 1);   // at vec4 8 of a constlen of 8
        CHECK(has(w.fault(), "vertex constants at vec4 8, 1 of them: past the stage's constlen of 8"));
    }
    {
        Twin w;
        w.at(REG_A6XX_HLSQ_FS_CNTL_0) = hlsqFsCntl0(THREAD128, false);
        CHECK(has(w.fault(), "SP_FS_CTRL_REG0 and HLSQ_FS_CNTL_0 disagree about the fragment thread size"));
    }
    {
        render::Options o;
        o.programVs = false;
        Twin w(o);
        CHECK(has(w.fault(), "a draw with the vertex stage's SP_xS_INSTRLEN 0"));
    }
}

TEST(the_fake_refuses_a_draw_whose_target_does_not_hold_together) {
    using namespace a6xx;
    {
        Twin w;
        w.at(regRbMrt(REG_A6XX_RB_MRT_BUF_INFO, 0)) = 0x7f;
        CHECK(has(w.fault(), "RB_MRT_BUF_INFO[0]: COLOR_FORMAT 127 is not one this GPU model knows"));
    }
    {
        Twin w;
        // TILE6_3 without its flag buffer turned on: the RB would write tiles a UBWC reader takes for compressed ones
        w.at(regRbMrt(REG_A6XX_RB_MRT_BUF_INFO, 0)) = rbMrtBufInfo(FMT6_8_8_8_8_UNORM, TILE6_3, WZYX);
        CHECK(has(w.fault(), "RB_MRT_BUF_INFO[0]: tile mode 3, format 48, swap 0: a linear target without FLAG_MRTS, or an RGBA8 UBWC one"));
    }
    {
        // ...and a linear target with it: the RB would write flags wherever RB_MRT_FLAG_BUFFER[0] points
        Twin w;
        w.at(REG_A6XX_RB_RENDER_CNTL) |= A6XX_RB_RENDER_CNTL_FLAG_MRTS(1);
        CHECK(has(w.fault(), "RB_MRT_BUF_INFO[0]: tile mode 0, format 48, swap 0, FLAG_MRTS set: a linear target without FLAG_MRTS"));
    }
    {
        Twin w;
        w.at(regRbMrt(REG_A6XX_RB_MRT_PITCH, 0)) = 2;   // 128 bytes
        CHECK(has(w.fault(), "RB_MRT_PITCH[0] 128 bytes for rows of 64 pixels of 4 bytes and 1 sample(s): shorter than a row"));
    }
    {
        Twin w;
        w.at(regRbMrt(REG_A6XX_RB_MRT_BASE, 0)) += 32;
        CHECK(has(w.fault(), "RB_MRT[0]: 64 rows (64 counted) of 256 bytes at"));
        CHECK(has(w.r.fake->stats().lastFault, "outside every buffer or not 64-byte aligned"));
    }
    {
        Twin w;
        w.at(regRbMrt(REG_A6XX_RB_MRT_BASE, 0)) += 64 * 4;   // 64 rows from 256 bytes in run past the 16384-byte buffer
        CHECK(has(w.fault(), "outside every buffer or not 64-byte aligned"));
    }
    {
        Twin w;
        w.at(regRbMrt(REG_A6XX_RB_MRT_BASE, 0) + 1) = 0x7;
        CHECK(has(w.fault(), "RB_MRT[0]: 64 rows (64 counted) of 256 bytes at 0x7"));
    }
    {
        Twin w;
        w.at(regSpFsMrtReg(0)) = spFsMrtReg(FMT6_32_FLOAT, false, false);
        CHECK(has(w.fault(), "SP_FS_MRT_REG[0] names format 74, RB_MRT_BUF_INFO 48"));
    }
    {
        Twin w;
        w.at(REG_A6XX_GRAS_LRZ_MRT_BUF_INFO_0) = 74;
        CHECK(has(w.fault(), "GRAS_LRZ_MRT_BUF_INFO_0 names format 74, RB_MRT_BUF_INFO[0] 48"));
    }
    {
        Twin w;
        w.at(regRbMrt(REG_A6XX_RB_MRT_BASE_GMEM, 0)) = 0x1000;
        CHECK(has(w.fault(), "RB_MRT_BASE_GMEM[0] is 0x1000: a sysmem draw has no GMEM base"));
    }
    {
        render::Options o;
        o.mrt = false;
        Twin w(o);
        CHECK(has(w.fault(), "RB_MRT_BUF_INFO[0]: COLOR_FORMAT 0 is not one this GPU model knows"));
    }
    // a draw into a 48x20 target whose window scissor says 128 rows: 32768 bytes of rows run past the texture's one
    // 16 KiB page (8192 bytes of layout, rounded to the phone's page by Gpu::newBo)
    {
        Rig r;
        auto small = target(r, 48, 20);
        RenderPass sp;
        sp.color0 = small.get();
        Encoded e(r, flatProgram(), sp, wholeDraw(3, 48, 20));
        CHECK(e.ok);
        std::vector<uint32_t> words = e.stream.words();
        words[e.findReg(REG_A6XX_GRAS_SC_WINDOW_SCISSOR_BR)] = regXY(47, 127);
        CHECK(has(faultOf(r, words), "RB_MRT[0]: 128 rows (128 counted) of 256 bytes at"));
    }
}

TEST(the_fake_refuses_a_draw_whose_fragment_output_path_is_broken) {
    using namespace a6xx;
    {
        Twin w;
        w.at(REG_A6XX_SP_FS_OUTPUT_CNTL1) = 2;
        CHECK(has(w.fault(), "SP_FS_OUTPUT_CNTL1.MRT 2 and RB_FS_OUTPUT_CNTL1.MRT 1: 1 to 8 targets, the same in both"));
    }
    {
        Twin w;
        // no register and still four components: the RB would write what an unset register holds
        w.at(regSpFsOutputReg(0)) = spFsOutputReg(kRegidNone, false);
        CHECK(has(w.fault(), "RENDER_COMPONENTS 0xf (SP) and 0xf (RB): RT0 is written by no register and must name no component"));
    }
    {
        Twin w;
        w.at(REG_A6XX_RB_RENDER_COMPONENTS) = 0x7;
        CHECK(has(w.fault(), "RENDER_COMPONENTS 0xf (SP) and 0x7 (RB): RT0 needs all four components in both"));
    }
    {
        // a write mask of none is Metal's to ask for (MTLColorWriteMaskNone): the draw writes nothing, and is no fault
        Twin w;
        w.at(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 0)) = 0;
        Raw raw(w.r);
        CHECK_EQ(raw.submit(w.words), 0);
        CHECK_EQ(w.r.fake->stats().lastDraw.mrtControl, 0u);
    }
    {
        Twin w;
        w.at(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 0)) |= A6XX_RB_MRT_CONTROL_BLEND;   // BLEND without BLEND2, and the two ENABLE_BLENDs off
        CHECK(has(w.fault(), "the blend of target 0 is on in some of RB_MRT_CONTROL (0x781: BLEND and BLEND2)"));
    }
    {
        Twin w;
        w.at(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 0)) |= A6XX_RB_MRT_CONTROL_BLEND | A6XX_RB_MRT_CONTROL_BLEND2;
        w.at(REG_A6XX_SP_BLEND_CNTL) |= 1;
        w.at(REG_A6XX_RB_BLEND_CNTL) |= 1;
        w.at(regRbMrt(REG_A6XX_RB_MRT_BLEND_CONTROL, 0)) = A6XX_RB_MRT_BLEND_CONTROL_RGB_SRC_FACTOR(adreno_rb_blend_factor(2));
        CHECK(has(w.fault(), "names blend factor 2, which adreno_rb_blend_factor does not have"));
    }
    {
        Twin w;
        w.at(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 0)) |= A6XX_RB_MRT_CONTROL_BLEND | A6XX_RB_MRT_CONTROL_BLEND2;
        w.at(REG_A6XX_SP_BLEND_CNTL) |= 1;
        w.at(REG_A6XX_RB_BLEND_CNTL) |= 1;
        w.at(regRbMrt(REG_A6XX_RB_MRT_BLEND_CONTROL, 0)) = A6XX_RB_MRT_BLEND_CONTROL_ALPHA_BLEND_OPCODE(a3xx_rb_blend_opcode(5)) |
                                                          A6XX_RB_MRT_BLEND_CONTROL_RGB_SRC_FACTOR(FACTOR_ONE) | A6XX_RB_MRT_BLEND_CONTROL_ALPHA_SRC_FACTOR(FACTOR_ONE);
        CHECK(has(w.fault(), "names a blend opcode past BLEND_MAX_DST_SRC (4)"));
    }
    {
        render::Options o;
        o.fsOutputs = false;
        Twin w(o);
        CHECK(has(w.fault(), "SP_FS_OUTPUT_CNTL1.MRT 0 and RB_FS_OUTPUT_CNTL1.MRT 0: 1 to 8 targets, the same in both"));
    }
    {
        render::Options o;
        o.blendZsa = false;
        Twin w(o);
        CHECK(has(w.fault(), "blend register 0x8820 not written in this submission: the draw's write mask and blend would be the last owner's"));
    }
    {
        Twin w;
        w.at(REG_A6XX_RB_DEPTH_CNTL) = A6XX_RB_DEPTH_CNTL_Z_TEST_ENABLE;
        CHECK(has(w.fault(), "a depth test or write with no depth buffer (RB_DEPTH_BUFFER_INFO DEPTH6_NONE)"));
    }
    {
        Twin w;
        w.at(REG_A6XX_RB_STENCIL_CONTROL) = A6XX_RB_STENCIL_CONTROL_STENCIL_ENABLE;   // the enable in one copy only
        CHECK(has(w.fault(), "the stencil enable must agree"));
    }
    {
        Twin w;
        w.at(REG_A6XX_RB_STENCIL_CONTROL) = A6XX_RB_STENCIL_CONTROL_STENCIL_ENABLE;
        w.at(REG_A6XX_GRAS_SU_STENCIL_CNTL) = A6XX_GRAS_SU_STENCIL_CNTL_STENCIL_ENABLE;   // both, and no stencil buffer
        CHECK(has(w.fault(), "stencil state with no separate stencil buffer beside a depth buffer"));
    }
    {
        // a depth format with nothing behind it: GRAS_SU's copy still says none
        Twin w;
        w.at(REG_A6XX_RB_DEPTH_BUFFER_INFO) = A6XX_RB_DEPTH_BUFFER_INFO_DEPTH_FORMAT(DEPTH6_32);
        CHECK(has(w.fault(), "depth format 4 in RB_DEPTH_BUFFER_INFO and 0 in GRAS_SU_DEPTH_BUFFER_INFO"));
    }
}

TEST(the_fake_refuses_a_draw_whose_viewport_scissors_or_fetch_are_off) {
    using namespace a6xx;
    {
        Twin w;
        w.at(REG_A6XX_GRAS_SC_SCREEN_SCISSOR_TL + 1) = scissorXY(64, 63);
        CHECK(has(w.fault(), "GRAS_SC_SCREEN_SCISSOR[0] (0, 0)-(64, 63) is not inside the window scissor (63, 63)"));
    }
    {
        Twin w;
        w.at(REG_A6XX_GRAS_SC_VIEWPORT_SCISSOR_TL) = scissorXY(5, 70);
        CHECK(has(w.fault(), "GRAS_SC_VIEWPORT_SCISSOR[0] (5, 70)-(63, 63) is not inside the window scissor (63, 63)"));
    }
    {
        Twin w;
        w.at(REG_A6XX_GRAS_CL_VPORT_XOFFSET + 3) = 0;   // y scale 0
        CHECK(has(w.fault(), "GRAS_CL_VPORT[0]: a scale of 0 or a non-finite offset or scale"));
    }
    {
        Twin w;
        w.at(REG_A6XX_GRAS_CL_VPORT_XOFFSET) = 0x7fc00000;   // a NaN x offset
        CHECK(has(w.fault(), "GRAS_CL_VPORT[0]: a scale of 0 or a non-finite offset or scale"));
    }
    {
        Twin w;
        size_t gb = w.e.findReg(REG_A6XX_GRAS_CL_GUARDBAND_CLIP_ADJ);
        w.words[gb - 1] = pm4::type7(pm4::kNop, 1);   // the write becomes a NOP over its word
        CHECK(has(w.fault(), "GRAS_CL_GUARDBAND_CLIP_ADJ was never written"));
    }
    {
        render::Options o;
        o.viewportScissor = false;
        Twin w(o);
        CHECK(has(w.fault(), "GRAS_CL_VPORT[0]: a scale of 0"));
    }
    {
        Twin w;
        w.at(REG_A6XX_VFD_CONTROL_0) = A6XX_VFD_CONTROL_0_FETCH_CNT(1);
        CHECK(has(w.fault(), "VFD_CONTROL_0 counts 1 fetches and 0 decodes"));
    }
    {
        Twin w;
        w.at(REG_A6XX_VFD_CONTROL_0) = A6XX_VFD_CONTROL_0_FETCH_CNT(1) | A6XX_VFD_CONTROL_0_DECODE_CNT(1);
        CHECK(has(w.fault(), "vertex attribute 0 has a destination register and no VFD_DECODE_INSTR"));
    }
}

TEST(the_fake_refuses_a_draw_whose_link_or_fs_inputs_disagree) {
    using namespace a6xx;
    {
        Twin w;
        w.at(REG_A6XX_VPC_VS_PACK) = vpcVsPack(4, kLocNone);
        CHECK(has(w.fault(), "VPC_VS_PACK names no position location"));
    }
    {
        Twin w;
        w.at(REG_A6XX_PC_VS_OUT_CNTL) = pcVsOutCntl(8);
        CHECK(has(w.fault(), "VPC_VS_PACK and PC_VS_OUT_CNTL disagree about the VPC stride"));
    }
    {
        Twin w;
        w.at(REG_A6XX_SP_VS_PRIMITIVE_CNTL) = spVsPrimitiveCntl(2);
        CHECK(has(w.fault(), "SP_VS_PRIMITIVE_CNTL.OUT 2, but 1 outputs are named in SP_VS_OUT_REG"));
    }
    {
        render::Options o;
        o.vpc = false;
        Twin w(o);
        CHECK(has(w.fault(), "SP_VS_PRIMITIVE_CNTL.OUT 0, but 0 outputs are named in SP_VS_OUT_REG"));
    }
    {
        Twin w;
        w.at(REG_A6XX_HLSQ_FS_CNTL_0) = hlsqFsCntl0(THREAD64, true);
        CHECK(has(w.fault(), "the VARYING flags disagree across VPC_CNTL_0 (NUMNONPOSVAR, VARYING), SP_FS_CTRL_REG0, HLSQ_FS_CNTL_0 and RB_RENDER_CONTROL0"));
    }
    {
        Twin w;
        w.at(REG_A6XX_VPC_CNTL_0) = vpcCntl0(4, kLocNone, true, kLocNone);
        CHECK(has(w.fault(), "the VARYING flags disagree"));
    }
    {
        Twin w;
        w.at(REG_A6XX_GRAS_CNTL) = A6XX_GRAS_CNTL_IJ_PERSP_PIXEL;
        CHECK(has(w.fault(), "the barycentric and coordinate registers disagree across HLSQ_CONTROL_3/4_REG, GRAS_CNTL and RB_RENDER_CONTROL0"));
    }
    {
        Twin w;
        w.at(REG_A6XX_HLSQ_CONTROL_3_REG) = hlsqControl3Reg(0, kRegidNone, kRegidNone, kRegidNone);   // an ij regid the bits do not announce
        CHECK(has(w.fault(), "the barycentric and coordinate registers disagree"));
    }
    {
        Twin w;
        w.at(REG_A6XX_RB_RENDER_CONTROL0) = A6XX_RB_RENDER_CONTROL0_COORD_MASK(0xf);
        CHECK(has(w.fault(), "the barycentric and coordinate registers disagree"));
    }
    // tri_color, whose FS reads the barycentrics: its GRAS_CNTL bit removed is the same disagreement
    {
        Rig r;
        auto t = target(r);
        RenderPass pass;
        pass.color0 = t.get();
        Encoded e(r, colorProgram(), pass, wholeDraw(6));
        CHECK(e.ok);
        std::vector<uint32_t> words = e.stream.words();
        words[e.findReg(REG_A6XX_GRAS_CNTL)] = 0;
        CHECK(has(faultOf(r, words), "the barycentric and coordinate registers disagree"));
    }
}

TEST(the_fake_refuses_a_draw_with_msaa_without_the_ccu_cntl_or_without_its_flushes) {
    using namespace a6xx;
    {
        Twin w;   // one block's DEST without MSAA_DISABLE at one sample: the blocks disagree
        w.at(REG_A6XX_RB_DEST_MSAA_CNTL) = 0;
        CHECK(has(w.fault(), "the MSAA registers disagree (0 against GRAS_DEST_MSAA_CNTL's count 0)"));
    }
    {
        Twin w;   // GRAS alone at four samples: the others still say one
        w.at(REG_A6XX_GRAS_DEST_MSAA_CNTL) = A6XX_GRAS_DEST_MSAA_CNTL_MSAA_DISABLE | A6XX_GRAS_DEST_MSAA_CNTL_SAMPLES(MSAA_FOUR);
        CHECK(has(w.fault(), "the MSAA registers disagree"));
    }
    {
        render::Options o;
        o.msaaOff = false;   // none of them written: zeros, MSAA_DISABLE missing at one sample
        Twin w(o);
        CHECK(has(w.fault(), "the MSAA registers disagree (0 against GRAS_DEST_MSAA_CNTL's count 0)"));
    }
    {
        render::Options o;
        o.ccuCntl = false;
        Twin w(o);
        CHECK(has(w.fault(), "RB_CCU_CNTL (0) was not written in this submission right after a CP_WAIT_FOR_IDLE with the sysmem shape"));
    }
    {
        Twin w;
        size_t ccu = w.e.findReg(REG_A6XX_RB_CCU_CNTL);
        w.words[ccu - 2] = pm4::type7(pm4::kNop, 0);   // the WFI before it, gone
        CHECK(has(w.fault(), ARCTURUS_ENGINE_CHIP == 635 ? "RB_CCU_CNTL (0x10000000) was not written in this submission right after a CP_WAIT_FOR_IDLE"
                                              : "RB_CCU_CNTL (0x18000000) was not written in this submission right after a CP_WAIT_FOR_IDLE"));
    }
    {
        Twin w;
        w.at(REG_A6XX_RB_CCU_CNTL) = A6XX_RB_CCU_CNTL_DEPTH_OFFSET(0x20000);   // the GMEM shape: depth cache not at 0, no colour offset
        CHECK(has(w.fault(), "RB_CCU_CNTL (0x20000) was not written in this submission right after a CP_WAIT_FOR_IDLE with the sysmem shape"));
    }
    {
        render::Options o;
        o.tailCcuFlush = false;
        Twin w(o);
        CHECK(has(w.fault(), "the colour stays in the CCU: no PC_CCU_FLUSH_COLOR_TS (4-word) after the draw"));
        CHECK(!w.r.fake->stats().lastDraw.ccuFlushed);
    }
    {
        render::Options o;
        o.tailCacheFlush = false;
        Twin w(o);
        CHECK(has(w.fault(), "the colour may stay in the cache: no CACHE_FLUSH_TS (4-word) after the draw"));
        CHECK(w.r.fake->stats().lastDraw.ccuFlushed && !w.r.fake->stats().lastDraw.cacheFlushed);
    }
    {
        // a 1-word PC_CCU_FLUSH_COLOR_TS (no address) is not the flush a draw needs
        Twin w;
        size_t ccu = w.e.findEvent(PC_CCU_FLUSH_COLOR_TS);
        w.words[ccu] = pm4::type7(CP_EVENT_WRITE, 1);
        w.words.erase(w.words.begin() + ccu + 2, w.words.begin() + ccu + 5);
        CHECK(has(w.fault(), "would wait forever"));   // the wait that followed reads a word nothing wrote
    }
    {
        render::Options o;
        o.tailTimestampBit = true;   // the 28 October form: a timestamp where the wait expects 1
        Twin w(o);
        CHECK(has(w.fault(), "CP_WAIT_REG_MEM would wait forever"));
    }
    // and through the command buffer: the error is the fake's
    {
        Rig r;
        auto t = target(r);
        RenderPass pass;
        pass.color0 = t.get();
        render::Options o;
        o.tailCcuFlush = false;
        auto cb = drawOnce(r, flatProgram(), pass, wholeDraw(), o);
        CHECK(cb->status() == CommandBuffer::kError);
        CHECK_EQ(r.fake->stats().faults, 1u);
        CHECK_EQ(r.fake->stats().draws, 1u);   // the draw itself held together; the submission's end did not
    }
}

TEST(the_fake_refuses_the_packets_a_draw_stream_may_not_carry) {
    using namespace a6xx;
    {
        // a group of 4 dwords at an address that holds no packets (the draw's table): run at the draw, refused there
        Twin w;
        size_t ds = w.e.find(CP_SET_DRAW_STATE);
        w.words[ds + 1] = setDrawState0(4, CP_SET_DRAW_STATE__0_SYSMEM | CP_SET_DRAW_STATE__0_GMEM, 1);
        w.words[ds + 2] = uint32_t(w.e.table->gpuAddress());
        w.words[ds + 3] = uint32_t(w.e.table->gpuAddress() >> 32);
        CHECK(has(w.fault(), "a draw-state group with more than register writes and loads in it"));
    }
    {
        // ...and one whose words lie outside every buffer: refused as it is set
        Twin w;
        size_t ds = w.e.find(CP_SET_DRAW_STATE);
        w.words[ds + 1] = setDrawState0(4, CP_SET_DRAW_STATE__0_SYSMEM, 1);
        w.words[ds + 2] = 0x1000;
        w.words[ds + 3] = 0;
        CHECK(has(w.fault(), "outside every buffer"));
    }
    {
        Twin w;
        size_t m = w.e.find(CP_SET_MODE);
        w.words[m] = pm4::type7(CP_SET_MODE, 2);   // two words: the second eats the next packet's header
        w.words.insert(w.words.begin() + m + 2, 0u);
        CHECK(has(w.fault(), "opcode 0x63 of 2 words, not 1"));
    }
    {
        Twin w;
        size_t load = w.e.findLoad(CP_LOAD_STATE6_GEOM, ST6_SHADER, SB6_VS_SHADER);
        w.words[load] = pm4::type7(CP_LOAD_STATE6, 3);
        w.words[load + 1] = loadState6_0(0, ST6_IBO, SS6_INDIRECT, SB6_IBO, 1);
        // ST6_IBO into SB6_IBO: the 3D table takes ST6_SHADER, as both witnesses load it
        CHECK(has(w.fault(), "CP_LOAD_STATE6 into SB6_IBO of type 3, source 2: the plain CP_LOAD_STATE6 of ST6_SHADER from memory is what this GPU model runs"));
    }
    {
        Twin w;
        size_t load = w.e.findLoad(CP_LOAD_STATE6_GEOM, ST6_SHADER, SB6_VS_SHADER);
        w.words[load + 1] = loadState6_0(0, ST6_SHADER, SS6_INDIRECT, SB6_CS_SHADER, 1);   // the compute block by the VS's opcode
        CHECK(has(w.fault(), "CP_LOAD_STATE6_GEOM for state block 13: the compute stage's loads go by CP_LOAD_STATE6_FRAG"));
    }
    {
        Twin w;
        size_t load = w.e.findLoad(CP_LOAD_STATE6_GEOM, ST6_SHADER, SB6_VS_SHADER);
        w.words[load + 1] = loadState6_0(0, ST6_IBO, SS6_INDIRECT, SB6_VS_SHADER, 1);
        CHECK(has(w.fault(), "an IBO load into the vertex shader block: the 3D pipeline's IBOs go through SB6_IBO, which this GPU model does not run"));
    }
    {
        Twin w;
        size_t load = w.e.findLoad(CP_LOAD_STATE6_FRAG, ST6_SHADER, SB6_FS_SHADER);
        w.words[load + 1] = loadState6_0(0, ST6_SHADER, SS6_INDIRECT, SB6_HS_SHADER, 1);
        CHECK(has(w.fault(), "CP_LOAD_STATE6_FRAG for state block 9: hull and domain programs require a geometry load"));
    }
    {
        Twin w;
        size_t load = w.e.findLoad(CP_LOAD_STATE6_FRAG, ST6_SHADER, SB6_FS_SHADER);
        w.words[load + 1] = loadState6_0(0, ST6_IBO, SS6_INDIRECT, SB6_FS_TEX, 1);
        CHECK(has(w.fault(), "a load of type 3 into the fragment texture block (SB6_FS_TEX): not samplers (ST6_SHADER) or textures (ST6_CONSTANTS)"));
    }
}

// --- the first buffer in a draw: a fragment stage's `constant float4&`, pushed into its constant file ----------------------

TEST(a_draw_pushes_a_fragment_constant_range_out_of_the_bound_buffer) {
    // tri_cflat_fs reads its colour from [[buffer(0)]]: ir3 pushes block 0, 16 dwords (a 16-byte float4 padded to 4 vec4)
    // into c0, constlen 4 -- loaded with CP_LOAD_STATE6_FRAG ST6_CONSTANTS SS6_INDIRECT into SB6_FS_SHADER at DST_OFF 0
    // straight out of the bound buffer, as compute pushes fill_id_air's c
    Rig r;
    auto t = target(r);
    fillWords(*t, 0xa5a5a5a5u);
    RenderPass pass;
    pass.color0 = t.get();
    const Program p{kernels::tri_flat_vs_air, kernels::tri_cflat_fs_air, Linkage{}, "tri_cflat"};
    CHECK_EQ(p.fs.k.numUboRanges, 1u);
    CHECK_EQ(p.fs.k.uboRanges[0].sizeDwords, 16u);
    std::string why;
    auto colour = newBuffer(*r.gpu, 16, &why);
    CHECK(colour != nullptr);
    Bindings fsb;
    fsb.buffers = {Binding{colour.get(), 0}};
    Encoded e(r, p, pass, wholeDraw(), render::Options{}, Bindings{}, fsb);
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    size_t at = e.findLoad(a6xx::CP_LOAD_STATE6_FRAG, a6xx::ST6_CONSTANTS, a6xx::SB6_FS_SHADER);
    CHECK(at != size_t(-1));
    if (at != size_t(-1)) {
        const auto& w = e.stream.words();
        uint32_t w0 = w[at + 1];
        CHECK_EQ((w0 & a6xx::CP_LOAD_STATE6_0_STATE_SRC__MASK) >> a6xx::CP_LOAD_STATE6_0_STATE_SRC__SHIFT, uint32_t(a6xx::SS6_INDIRECT));
        CHECK_EQ((w0 & a6xx::CP_LOAD_STATE6_0_NUM_UNIT__MASK) >> a6xx::CP_LOAD_STATE6_0_NUM_UNIT__SHIFT, 4u);
        CHECK_EQ((w0 & a6xx::CP_LOAD_STATE6_0_DST_OFF__MASK) >> a6xx::CP_LOAD_STATE6_0_DST_OFF__SHIFT, 0u);
        CHECK_EQ(uint64_t(w[at + 2]) | uint64_t(w[at + 3]) << 32, colour->gpuAddress());
    }
    // the vertex stage's table is empty and its stage pushes nothing indirect
    CHECK(e.findLoad(a6xx::CP_LOAD_STATE6_GEOM, a6xx::ST6_CONSTANTS, a6xx::SB6_VS_SHADER) != size_t(-1));   // (its immediates, direct)
    // the whole draw on the fake: the load is inside the bound buffer and within the decoded CONSTLEN
    auto cb = drawOnce(r, p, pass, wholeDraw(), render::Options{}, Bindings{}, fsb);
    CHECK(cb->error().empty());
    if (!cb->error().empty()) std::printf("       %s\n", cb->error().c_str());
    CHECK(cb->status() == CommandBuffer::kCompleted);
    FakeGpu::Stats s = r.fake->stats();
    CHECK_EQ(s.faults, 0u);
    CHECK_EQ(s.draws, 1u);
    CHECK_EQ(s.lastDraw.fsConstlen, 4u);
    CHECK_EQ(s.lastDraw.fsConsts.size(), size_t(1));
    if (!s.lastDraw.fsConsts.empty()) {
        CHECK_EQ(s.lastDraw.fsConsts[0].units, 4u);
        CHECK(!s.lastDraw.fsConsts[0].direct);
    }
}

// A pushed range whose source is not a multiple of 16 is copied by the command processor into the draw's table and
// loaded from there: the CP rounds an indirect source down to 16 (probe 9o4), and the fake faults on one, so the draw
// completing is the copy having been taken, and the words loaded are the buffer's from byte 8 at the draw's execution
// (written after encoding: the copy is the GPU's, not a snapshot). The same range at 16 is loaded straight from the buffer.
TEST(a_pushed_range_off_16_bytes_is_copied_by_the_gpu) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    const Program p{kernels::tri_flat_vs_air, kernels::tri_cflat_fs_air, Linkage{}, "tri_cflat"};
    std::string why;
    auto b = newBuffer(*r.gpu, 4096, &why);
    float* f = static_cast<float*>(b->contents());
    for (int i = 0; i < 64; i++) f[i] = float(i);
    for (uint32_t off : {8u, 16u}) {
        Bindings fsb;
        fsb.buffers = {Binding{b.get(), off}};
        Encoded e(r, p, pass, wholeDraw(3), render::Options{}, Bindings{}, fsb);
        CHECK(e.ok);
        size_t at = e.findLoad(CP_LOAD_STATE6_FRAG, ST6_CONSTANTS, SB6_FS_SHADER);
        CHECK(at != size_t(-1));
        if (at != size_t(-1)) {
            const auto& w = e.stream.words();
            const bool direct = ((w[at + 1] & CP_LOAD_STATE6_0_STATE_SRC__MASK) >> CP_LOAD_STATE6_0_STATE_SRC__SHIFT) == SS6_DIRECT;
            CHECK(!direct);
        }
        auto cb = r.queue->commandBuffer();
        CHECK(cb->draw(p, pass, wholeDraw(3), Bindings{}, fsb));
        f[2] = 42.0f;   // (after the draw's encoding, before its execution: the copy reads it then)
        cb->commit();
        cb->waitUntilCompleted();
        f[2] = 2.0f;
        CHECK(cb->status() == CommandBuffer::kCompleted);
        if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
        const auto s = r.fake->stats();
        CHECK(!s.lastDraw.fsConsts.empty() && !s.lastDraw.fsConsts[0].words.empty());
        if (!s.lastDraw.fsConsts.empty() && !s.lastDraw.fsConsts[0].words.empty()) {
            float first;
            memcpy(&first, &s.lastDraw.fsConsts[0].words[0], 4);
            CHECK_EQ(first, off == 8 ? 42.0f : 4.0f);   // the float at byte OFF
        }
    }
}

TEST(a_draw_refuses_a_constant_range_it_cannot_serve_by_name) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    const Program p{kernels::tri_flat_vs_air, kernels::tri_cflat_fs_air, Linkage{}, "tri_cflat"};
    std::string why;
    auto colour = newBuffer(*r.gpu, 16, &why);
    auto refusedWith = [&](const Program& q, const Bindings& fsb, const char* want) {
        Encoded e(r, q, pass, wholeDraw(), render::Options{}, Bindings{}, fsb);
        CHECK(!e.ok);
        expectRefusal(e.error, want);
        CHECK_EQ(e.stream.size(), size_t(0));
    };
    // nothing bound at the range's block
    refusedWith(p, Bindings{}, "tri_cflat_fs_air: no buffer bound at index 0 (its constant buffer)");
    // a binding at an offset that is not a word
    Bindings odd;
    odd.buffers = {Binding{colour.get(), 2}};
    refusedWith(p, odd, "tri_cflat_fs_air: buffer 0: offset 2 is not a multiple of 4 inside it");
    // the padded 64-byte range running off the object's pages: a buffer as long as its pages, bound 16 bytes before the end.
    // Not a refusal: the CP is not let read past the pages, and the encoder loads the range itself, the 16 bound bytes and
    // zeros for the padding (iOS 27's window server binds 48 bytes at a page's end for a range of 64)
    auto page = newBuffer(*r.gpu, colour->bo().size(), &why);
    const uint32_t mark[4] = {0x3f800000u, 0x3e800000u, 0x3f000000u, 0x3f400000u};
    memcpy(static_cast<uint8_t*>(page->contents()) + page->bo().size() - 16, mark, sizeof(mark));
    Bindings tail;
    tail.buffers = {Binding{page.get(), page->bo().size() - 16}};
    {
        Encoded e(r, p, pass, wholeDraw(), render::Options{}, Bindings{}, tail);
        CHECK(e.ok);
        std::vector<uint32_t> loaded(mark, mark + 4);
        loaded.resize(16, 0u);
        const auto& w = e.stream.words();
        CHECK(std::search(w.begin(), w.end(), loaded.begin(), loaded.end()) != w.end());
    }
    // a range past the stage's constlen (the twin of the constlen the fixture carries)
    Program short_ = p;
    short_.fs.k.constlen = 0;
    Bindings ok;
    ok.buffers = {Binding{colour.get(), 0}};
    refusedWith(short_, ok, "tri_cflat_fs_air: constant buffer 0's range at vec4 0 runs past its constlen of 0");
    CHECK_EQ(r.fake->stats().submits, 0u);
}

// --- the first vertex fetch: tri_attr_vs's two [[stage_in]] attributes through a vertex descriptor ------------------------

namespace {
// one interleaved buffer of 12-byte vertices: Float2 position at 0, UChar4Normalized colour at 8 ([[buffer(0)]])
Program attrProgram() {
    Program p{kernels::tri_attr_vs_air, kernels::tri_color_fs_air, Linkage{}, "tri_attr"};
    p.vertexDescriptor.attributes[0] = VertexAttribute{VertexFormat::kFloat2, 0, 0};
    p.vertexDescriptor.attributes[1] = VertexAttribute{VertexFormat::kUChar4Normalized, 8, 0};
    p.vertexDescriptor.layouts[0] = VertexLayout{12, VertexStep::kPerVertex, 1};
    return p;
}
}  // namespace

// A VS that reads driver params ([[base_vertex]], or [[instance_id]], which the front end makes the hardware's id plus
// base_instance) gets turnip's one vec4 every draw: draw id 0, the vertex offset VFD_INDEX_OFFSET also adds, the first
// instance VFD_INSTANCE_START_OFFSET also holds, 0. The values are made distinct so a swapped pair or a vertex offset
// taken from the wrong kind of draw shows.
// An FS that writes no colour (CoreAnimation's path_edges_fragment, drawn for its stencil) and one that counts a slot it
// never writes are both drawn as one slot with nothing to write: RB_MRT_CONTROL[0] 0, so attachment 0 keeps its bytes.
TEST(a_fragment_stage_that_writes_no_colour_is_drawn_with_nothing_written) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    for (uint32_t outputs : {0u, 1u}) {
        Program p = handProgram();
        p.fs.numColorOutputs = outputs;
        p.fs.colorRegid[0] = a6xx::kRegidNone;
        Encoded e(r, p, pass, wholeDraw(3));
        CHECK(e.ok);
        if (!e.ok) std::printf("       %s\n", e.error.c_str());
        CHECK_EQ(e.reg(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 0)), 0u);
        CHECK_EQ(e.reg(REG_A6XX_RB_FS_OUTPUT_CNTL1), A6XX_RB_FS_OUTPUT_CNTL1_MRT(1));
        auto cb = drawOnce(r, p, pass, wholeDraw(3));
        CHECK(cb->status() == CommandBuffer::kCompleted);
        if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    }
}

// Private memory: encoded alone, a stage that wants some and is given none is refused by name, and one given too little
// or the other layout too; through a command buffer the queue's buffer is bound, its address, MEMSIZEPERITEM (512 >> 9),
// TOTALPVTMEMSIZE (512 x 4096 fibers = 2 MiB >> 12) and the HW stack past it in the stage's registers, the other stage
// all zeros, and the same buffer again for the next program that fits in it.
TEST(a_stage_that_wants_private_memory_gets_the_queues) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    Program p = handProgram();
    p.fs.k.pvtmemSize = 64;
    {
        Encoded e(r, p, pass, wholeDraw(3));
        CHECK(!e.ok);
        expectRefusal(e.error, "hand_fs wants 64 bytes of private memory a fiber and none is bound");
        Bindings small;
        small.privateMemory = PrivateMemory{0x100000, 32, 4096, false};
        Encoded f(r, p, pass, wholeDraw(3), render::Options{}, Bindings{}, small);
        CHECK(!f.ok);
        expectRefusal(f.error, "hand_fs wants 64 bytes a fiber: the private memory bound has 32 at 1048576");
    }
    PrivateMemory pm;
    std::string why;
    auto scratch = r.queue->privateMemory(64, false, &pm, &why);
    CHECK(scratch != nullptr);
    CHECK_EQ(pm.perFiber, 512u);
    CHECK_EQ(pm.perSp, 512u * 4096u);
    CHECK_EQ(scratch->length(), (ARCTURUS_ENGINE_CHIP == 635 ? 2ull : 3ull) * 512u * 4096u);   // (per SP, times its SPs: 2, the A650's 3)
    Bindings fsb;
    fsb.privateMemory = pm;
    Encoded e(r, p, pass, wholeDraw(3), render::Options{}, Bindings{}, fsb);
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_OBJ_FIRST_EXEC_OFFSET + 3), A6XX_SP_CS_PVT_MEM_PARAM_MEMSIZEPERITEM(512));
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_OBJ_FIRST_EXEC_OFFSET + 4), uint32_t(scratch->gpuAddress()));
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_OBJ_FIRST_EXEC_OFFSET + 6), (512u * 4096u) >> 12);
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_PVT_MEM_HW_STACK_OFFSET), (512u * 4096u) >> 11);
    CHECK_EQ(e.reg(REG_A6XX_SP_VS_OBJ_FIRST_EXEC_OFFSET + 4), 0u);
    CHECK_EQ(e.reg(REG_A6XX_SP_VS_PVT_MEM_HW_STACK_OFFSET), 0u);
    auto cb = drawOnce(r, p, pass, wholeDraw(3));
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    PrivateMemory again;
    CHECK(r.queue->privateMemory(300, false, &again, &why) == scratch);   // 300 fits in the 512 already there
    CHECK(r.queue->privateMemory(600, false, &again, &why) != scratch);   // 600 grows it to 1024
    CHECK_EQ(again.perFiber, 1024u);
}

// Lines: Metal's Line and LineStrip are the hardware's line list and strip, one pixel wide (LINEHALFWIDTH 2 quarters)
TEST(lines_are_drawn_as_the_hardwares_line_list_and_strip) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    for (auto [prim, want] : {std::pair<Primitive, uint32_t>{Primitive::kLine, DI_PT_LINELIST}, {Primitive::kLineStrip, DI_PT_LINESTRIP}}) {
        Draw d = wholeDraw(2);
        d.primitive = prim;
        Encoded e(r, flatProgram(), pass, d);
        CHECK(e.ok);
        size_t at = e.find(CP_DRAW_INDX_OFFSET);
        CHECK(at != size_t(-1));
        if (at != size_t(-1)) {
            CHECK_EQ((e.stream.words()[at + 1] & CP_DRAW_INDX_OFFSET_0_PRIM_TYPE__MASK) >> CP_DRAW_INDX_OFFSET_0_PRIM_TYPE__SHIFT, want);
        }
        CHECK_EQ((e.reg(REG_A6XX_GRAS_SU_CNTL) & A6XX_GRAS_SU_CNTL_LINEHALFWIDTH__MASK) >> A6XX_GRAS_SU_CNTL_LINEHALFWIDTH__SHIFT, 2u);
        auto cb = drawOnce(r, flatProgram(), pass, d);
        CHECK(cb->status() == CommandBuffer::kCompleted);
    }
}

TEST(a_vertex_stage_gets_its_driver_params_every_draw) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    Program p = handProgram();
    p.vs.k.driverParamsOffsetVec4 = 5;
    Draw d = wholeDraw(3);
    d.vertexStart = 3;
    d.baseInstance = 7;
    Encoded e(r, p, pass, d);
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    using namespace a6xx;
    const auto& w = e.stream.words();
    size_t at = e.findLoad(CP_LOAD_STATE6_GEOM, ST6_CONSTANTS, SB6_VS_SHADER);
    CHECK(at != size_t(-1));
    if (at != size_t(-1)) {
        CHECK_EQ(w[at + 1], loadState6_0(5, ST6_CONSTANTS, SS6_DIRECT, SB6_VS_SHADER, 1));
        CHECK_EQ(w[at + 4], 0u);
        CHECK_EQ(w[at + 5], 3u);
        CHECK_EQ(w[at + 6], 7u);
        CHECK_EQ(w[at + 7], 0u);
    }
    CHECK_EQ(e.reg(REG_A6XX_VFD_INDEX_OFFSET), 3u);
    CHECK_EQ(e.reg(REG_A6XX_VFD_INSTANCE_START_OFFSET), 7u);
    // a VS without driver params gets no constant load of its own
    Program q = handProgram();
    Encoded f(r, q, pass, d);
    CHECK(f.ok);
    CHECK_EQ(f.findLoad(CP_LOAD_STATE6_GEOM, ST6_CONSTANTS, SB6_VS_SHADER), size_t(-1));
}

TEST(dynamic_stride_uses_the_binding_snapshot_for_bounds_and_vfd) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    Program p = attrProgram();
    p.vertexDescriptor.layouts[0].stride = kDynamicVertexStride;
    std::string why;
    auto vb = newBuffer(*r.gpu, 96, &why);
    CHECK(vb != nullptr);
    Bindings vsb;
    vsb.buffers = {Binding{vb.get(), 0}};
    Draw d = wholeDraw(6);
    auto refused = [&](const char* reason) {
        Encoded e(r, p, pass, d, render::Options{}, vsb);
        CHECK(!e.ok);
        CHECK(has(e.error, reason));
    };
    refused("missing dynamic stride at vertex buffer 0");
    d.vertexStrides[0] = 4096;
    refused("stride of 4096");
    d.vertexStrides[0] = 20;
    refused("vertex 5 ends at byte 108");
    d.vertexStrides[0] = 12;
    const Draw first = d;
    d.vertexStrides[0] = 16;
    for (const Draw& snapshot : {first, d, first}) {
        Encoded e(r, p, pass, snapshot, render::Options{}, vsb);
        CHECK(e.ok);
        if (e.ok) CHECK_EQ(e.reg(a6xx::regVfdFetchStride(0)), snapshot.vertexStrides[0]);
        CHECK(drawOnce(r, p, pass, snapshot, render::Options{}, vsb)->status() == CommandBuffer::kCompleted);
        CHECK_EQ(p.vertexDescriptor.layouts[0].stride, kDynamicVertexStride);
    }
    Encoded fixed(r, attrProgram(), pass, d, render::Options{}, vsb);
    CHECK(fixed.ok);
    if (fixed.ok) CHECK_EQ(fixed.reg(a6xx::regVfdFetchStride(0)), 12u);
}

TEST(dynamic_stride_at_the_last_binding_respects_instance_divisors) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    Program p = attrProgram();
    const unsigned slot = kMaxVertexBuffers - 1;
    p.vertexDescriptor.layouts[slot] = VertexLayout{kDynamicVertexStride, VertexStep::kPerInstance, 2};
    p.vertexDescriptor.attributes[1].bufferIndex = slot;
    std::string why;
    auto vb = newBuffer(*r.gpu, 36, &why);
    auto inst = newBuffer(*r.gpu, 48, &why);
    CHECK(vb && inst);
    Bindings vsb;
    vsb.buffers.resize(kMaxVertexBuffers);
    vsb.buffers[0] = Binding{vb.get(), 0};
    vsb.buffers[slot] = Binding{inst.get(), 4};
    Draw d = wholeDraw(3);
    d.instanceCount = 4;
    d.baseInstance = 1;
    d.vertexStrides[slot] = 16;
    Encoded ok(r, p, pass, d, render::Options{}, vsb);
    CHECK(ok.ok);
    if (ok.ok) CHECK_EQ(ok.reg(a6xx::regVfdFetchStride(slot)), 16u);
    d.instanceCount++;
    Encoded bad(r, p, pass, d, render::Options{}, vsb);
    CHECK(!bad.ok);
    CHECK(has(bad.error, "instance step 3 ends at byte 60 of buffer 30"));
}

TEST(a_draw_fetches_two_attributes_through_the_vertex_descriptor) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    const Program p = attrProgram();
    CHECK_EQ(p.vs.numAttributes, 2u);
    std::string why;
    auto vb = newBuffer(*r.gpu, 6 * 12, &why);
    CHECK(vb != nullptr);
    Bindings vsb;
    vsb.buffers = {Binding{vb.get(), 0}};
    Encoded e(r, p, pass, wholeDraw(6), render::Options{}, vsb, Bindings{});
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    using namespace a6xx;
    const auto& w = e.stream.words();
    auto value = [&](uint32_t reg) { size_t i = e.findLastReg(reg); CHECK(i != size_t(-1)); return i == size_t(-1) ? 0u : w[i]; };
    // two attributes: both counts 2 (turnip's attr_count, tu_shader.cc:1592-1595)
    CHECK_EQ(value(REG_A6XX_VFD_CONTROL_0), A6XX_VFD_CONTROL_0_FETCH_CNT(2) | A6XX_VFD_CONTROL_0_DECODE_CNT(2));
    // decode 0: buffer 0, offset 0, FMT6_32_32_FLOAT 103, WZYX, UNK30, FLOAT = 0xc6700000 (a6xx_test's literal)
    CHECK_EQ(value(regVfdDecodeInstr(0)), 0xc6700000u);
    // decode 1: buffer 0, offset 8, FMT6_8_8_8_8_UNORM 48, FLOAT: 0xc3000100
    CHECK_EQ(value(regVfdDecodeInstr(1)), 0xc3000100u);
    // destinations: r0.x xy (0x3 | 0 << 4) and r1.x xyzw (0xf | 4 << 4), from the fixture's inputs
    CHECK_EQ(value(regVfdDestCntlInstr(0)), vfdDestCntlInstr(0x3, regid(0, 0)));
    CHECK_EQ(value(regVfdDestCntlInstr(1)), vfdDestCntlInstr(0xf, regid(1, 0)));
    // fetch 0 = the buffer: base, its 72 bytes, stride 12
    CHECK_EQ(uint64_t(value(regVfdFetchBase(0))) | uint64_t(w[e.findLastReg(regVfdFetchBase(0)) + 1]) << 32, vb->gpuAddress());
    CHECK_EQ(value(vfdFetchSize(0)), 72u);
    CHECK_EQ(value(regVfdFetchStride(0)), 12u);
    // the whole draw on the fake
    auto cb = drawOnce(r, p, pass, wholeDraw(6), render::Options{}, vsb, Bindings{});
    CHECK(cb->error().empty());
    if (!cb->error().empty()) std::printf("       %s\n", cb->error().c_str());
    CHECK(cb->status() == CommandBuffer::kCompleted);
    CHECK_EQ(r.fake->stats().faults, 0u);
    CHECK_EQ(r.fake->stats().lastDraw.vfdDecodeCount, 2u);
    // the twin: the fetch's size cut below the sixth vertex's colour (5 * 12 + 8 + 4 = 72 bytes): the fake refuses it
    std::vector<uint32_t> cut = w;
    cut[e.findLastReg(vfdFetchSize(0))] = 71;
    CHECK(has(faultOf(r, cut), "vertex attribute 1: vertex 5's element ends at byte 72 of fetch 0, whose size is 71"));
    // and a decode naming a format the model does not know
    std::vector<uint32_t> fmt = w;
    fmt[e.findLastReg(regVfdDecodeInstr(0))] = vfdDecodeInstr(0, 0, false, FMT6_5_6_5_UNORM, WZYX, true);   // a texture format only
    CHECK(has(faultOf(r, fmt), "vertex attribute 0: VFD_DECODE_INSTR.FORMAT is not a vertex format this model knows"));
}

// The colour attribute in each family of formats: the decode word's FORMAT, SWAP and FLOAT bit as MTLVertexDescriptor.h
// and fd6_format_table.c name them, written out here rather than read from render.cpp's table. A format whose element
// does not fit is refused by the driver's own size: an 8-byte element at offset 8 of a 12-byte vertex runs the sixth
// vertex past the 72 bytes bound, a 4-byte one does not.
TEST(each_vertex_format_family_decodes_as_metal_names_it) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    std::string why;
    auto vb = newBuffer(*r.gpu, 6 * 12, &why);
    Bindings vsb;
    vsb.buffers = {Binding{vb.get(), 0}};
    struct Case {
        uint32_t mtl;
        a6xx_format fmt;
        a3xx_color_swap swap;
        bool isFloat;
        bool fits;
    };
    const Case cases[] = {
        {7, FMT6_8_8_UNORM, WZYX, true, true},             // UChar2Normalized
        {12, FMT6_8_8_8_8_SNORM, WZYX, true, true},        // Char4Normalized
        {3, FMT6_8_8_8_8_UINT, WZYX, false, true},         // UChar4
        {42, FMT6_8_8_8_8_UNORM, WXYZ, true, true},        // UChar4Normalized_BGRA: R and B swapped on the way in
        {19, FMT6_16_16_UNORM, WZYX, true, true},          // UShort2Normalized (sokol-debugtext's texture coordinate)
        {22, FMT6_16_16_SNORM, WZYX, true, true},          // Short2Normalized
        {16, FMT6_16_16_SINT, WZYX, false, true},          // Short2
        {53, FMT6_16_FLOAT, WZYX, true, true},             // Half
        {36, FMT6_32_UINT, WZYX, false, true},             // UInt
        {32, FMT6_32_SINT, WZYX, false, true},             // Int
        {21, FMT6_16_16_16_16_UNORM, WZYX, true, false},   // UShort4Normalized: 8 bytes
        {33, FMT6_32_32_SINT, WZYX, false, false},         // Int2: 8 bytes
    };
    for (const Case& c : cases) {
        Program p = attrProgram();
        p.vertexDescriptor.attributes[1].format = VertexFormat(c.mtl);
        Encoded e(r, p, pass, wholeDraw(6), render::Options{}, vsb, Bindings{});
        CHECK_EQ(e.ok, c.fits);
        if (e.ok != c.fits) std::printf("       MTLVertexFormat %u: %s\n", c.mtl, e.ok ? "accepted" : e.error.c_str());
        if (!c.fits) {
            CHECK(has(e.error, "[[attribute(1)]]"));
            continue;
        }
        CHECK_EQ(e.reg(regVfdDecodeInstr(1)), vfdDecodeInstr(0, 8, false, c.fmt, c.swap, c.isFloat));
        auto cb = drawOnce(r, p, pass, wholeDraw(6), render::Options{}, vsb, Bindings{});
        CHECK(cb->status() == CommandBuffer::kCompleted);
        if (cb->status() != CommandBuffer::kCompleted) std::printf("       MTLVertexFormat %u: %s\n", c.mtl, r.fake->stats().lastFault.c_str());
    }
}

TEST(vertex_integer_widening_depends_on_each_shader_input_and_not_the_storage_format_alone) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    std::string why;
    const uint16_t indices[] = {0, 1, 2};
    auto ib = newBuffer(*r.gpu, sizeof indices, &why);
    CHECK(ib != nullptr);
    if (ib) memcpy(ib->contents(), indices, sizeof indices);
    auto vb = newBuffer(*r.gpu, 3 * 16, &why);
    Bindings vsb;
    vsb.buffers = {Binding{vb.get(), 0}};
    struct Case {
        VertexFormat format;
        a6xx_format fmt;
    };
    const Case cases[] = {
        {VertexFormat::kUChar2, FMT6_8_8_UINT}, {VertexFormat::kChar2, FMT6_8_8_SINT},
        {VertexFormat::kUShort2, FMT6_16_16_UINT}, {VertexFormat::kShort2, FMT6_16_16_SINT},
        {VertexFormat::kUChar4, FMT6_8_8_8_8_UINT}, {VertexFormat::kChar4, FMT6_8_8_8_8_SINT},
        {VertexFormat::kUShort4, FMT6_16_16_16_16_UINT}, {VertexFormat::kShort4, FMT6_16_16_16_16_SINT},
        {VertexFormat::kUChar, FMT6_8_UINT}, {VertexFormat::kShort3, FMT6_16_16_16_SINT},
    };
    Program p = attrProgram();
    auto& vd = p.vertexDescriptor;
    vd.layouts[0].stride = 16;
    for (const Case& c : cases) {
        vd.attributes[0].format = vd.attributes[1].format = c.format;
        for (uint32_t mask : {0u, 1u, 2u, 3u}) {
            vd.floatInputs = mask;
            for (bool indexed : {false, true}) {
                Draw dr = wholeDraw(3);
                if (indexed) dr.indexBuffer = ib.get();
                Encoded e(r, p, pass, dr, render::Options{}, vsb);
                CHECK(e.ok);
                for (uint32_t i = 0; i < 2; ++i) {
                    const uint32_t want = vfdDecodeInstr(0, i * 8, false, c.fmt, WZYX, false) |
                                          (mask & (1u << i) ? A6XX_VFD_DECODE_INSTR_FLOAT : 0u);
                    CHECK_EQ(e.reg(regVfdDecodeInstr(i)), want);
                }
            }
        }
    }
    vd.attributes[1].format = VertexFormat::kUChar4Normalized;
    Encoded normalized(r, p, pass, wholeDraw(3), render::Options{}, vsb);
    CHECK(normalized.ok);
    CHECK_EQ(normalized.reg(regVfdDecodeInstr(1)), vfdDecodeInstr(0, 8, false, FMT6_8_8_8_8_UNORM, WZYX, true));
    for (VertexFormat f : {VertexFormat::kInt, VertexFormat::kUInt2}) {
        vd.attributes[1].format = f;
        Encoded bad(r, p, pass, wholeDraw(3), render::Options{}, vsb);
        CHECK(!bad.ok);
        CHECK(has(bad.error, "32-bit integer format"));
    }
}

TEST(a_draw_refuses_a_vertex_fetch_it_cannot_serve_by_name) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    std::string why;
    auto vb = newBuffer(*r.gpu, 6 * 12, &why);
    Bindings vsb;
    vsb.buffers = {Binding{vb.get(), 0}};
    auto refusedWith = [&](const Program& q, const Bindings& b, uint32_t vertexCount, const char* want) {
        Encoded e(r, q, pass, wholeDraw(vertexCount), render::Options{}, b, Bindings{});
        CHECK(!e.ok);
        expectRefusal(e.error, want);
        CHECK_EQ(e.stream.size(), size_t(0));
    };
    Program p = attrProgram();
    p.vertexDescriptor.attributes[1] = VertexAttribute{};
    refusedWith(p, vsb, 6, "tri_attr_vs_air reads [[attribute(1)]], which the vertex descriptor does not describe");
    p = attrProgram();
    p.vertexDescriptor.attributes[1].format = VertexFormat(41);   // UInt1010102Normalized
    refusedWith(p, vsb, 6, "tri_attr_vs_air: [[attribute(1)]] is MTLVertexFormat 41: the 1010102, RG11B10 and RGB9E5 formats are not served");
    p = attrProgram();
    p.vertexDescriptor.layouts[0].step = VertexStep::kConstant;
    refusedWith(p, vsb, 6, "tri_attr_vs_air: buffer 0 steps constantly: per-vertex and per-instance fetch are served");
    p = attrProgram();
    p.vertexDescriptor.layouts[0].step = VertexStep::kPerInstance;
    p.vertexDescriptor.layouts[0].stepRate = 0;
    refusedWith(p, vsb, 6, "tri_attr_vs_air: buffer 0 steps per instance at a rate of 0: Metal's step rate is 1 or more");
    p = attrProgram();
    p.vertexDescriptor.layouts[0].stride = 0;
    refusedWith(p, vsb, 6, "tri_attr_vs_air: buffer 0's stride of 0: 1 to 4095 bytes (VFD_FETCH_STRIDE holds 12 bits)");
    p = attrProgram();
    p.vertexDescriptor.attributes[0].offset = 4096;
    refusedWith(p, vsb, 6, "tri_attr_vs_air: [[attribute(0)]] at offset 4096: VFD_DECODE_INSTR.OFFSET holds 12 bits");
    refusedWith(attrProgram(), Bindings{}, 6, "tri_attr_vs_air: no buffer bound at index 0 (the vertex buffer of [[attribute(0)]])");
    // seven vertices over six vertices' bytes: the seventh's position ends at byte 6 * 12 + 8 = 80 of 72
    refusedWith(attrProgram(), vsb, 7, "tri_attr_vs_air: [[attribute(0)]] of vertex 6 ends at byte 80 of buffer 0; 72 are bound");
    CHECK_EQ(r.fake->stats().submits, 0u);
}


// --- a Clear: the 2D engine's solid fill, as turnip clears a single-sampled sysmem attachment ----------------------------

namespace {
// every pixel of T is the BPP bytes of WANT
bool allPixels(const Texture& t, const uint8_t* want, uint32_t bpp) {
    auto* b = static_cast<const uint8_t*>(t.contents());
    for (uint32_t y = 0; y < t.height(); y++) {
        for (uint32_t x = 0; x < t.width(); x++) {
            if (memcmp(b + y * t.bytesPerRow() + x * bpp, want, bpp) != 0) return false;
        }
    }
    return true;
}

void seed(const Texture& t) { memset(const_cast<void*>(static_cast<const void*>(t.contents())), 0xa5, t.buffer()->length()); }

// a pass with no draw through CommandBuffer::clear, committed and waited for
std::shared_ptr<CommandBuffer> clearOnce(Rig& r, const RenderPass& pass) {
    auto cb = r.queue->commandBuffer();
    if (cb->clear(pass)) {
        cb->commit();
        cb->waitUntilCompleted();
    }
    return cb;
}

RenderPass clearPass(const Texture* t, double r, double g, double b, double a) {
    RenderPass p;
    p.color0 = t;
    p.load = LoadAction::kClear;
    p.clearColor[0] = r;
    p.clearColor[1] = g;
    p.clearColor[2] = b;
    p.clearColor[3] = a;
    return p;
}
}  // namespace

static uint32_t lastBlitReg(const pm4::Stream& st, uint32_t reg) {
    uint32_t v = 0xdeadbeef;
    const auto& w = st.words();
    for (size_t i = 0; i < w.size();) {
        pm4::Header h = pm4::decode(w[i]);
        if (h.kind == pm4::Header::kRegisters && reg >= h.reg && reg < h.reg + h.count) v = w[i + 1 + (reg - h.reg)];
        i += 1 + h.count;
    }
    return v;
}

// a copy turned by a quarter: RB_2D_BLIT_CNTL and GRAS_2D_BLIT_CNTL carry the a6xx_rotation in bits 0..2, the
// destination is the source's sides swapped, and a destination of the source's own size (a scale, turned) is refused
TEST(a_turned_copy_sets_the_2d_rotation_and_takes_the_sides_swapped) {
    using namespace a6xx;
    Rig r;
    std::string why;
    TextureDesc a, b;
    a.format = b.format = PixelFormat::kBGRA8Unorm;
    a.width = 64;
    a.height = 32;
    b.width = 32;
    b.height = 64;
    a.usage = b.usage = kTextureUsageRead | kTextureUsageRenderTarget;
    std::shared_ptr<Texture> src = Texture::make(*r.gpu, a, &why);
    std::shared_ptr<Texture> dst = Texture::make(*r.gpu, b, &why);
    std::shared_ptr<Texture> same = Texture::make(*r.gpu, a, &why);
    CHECK(src != nullptr && dst != nullptr && same != nullptr);
    if (src == nullptr || dst == nullptr || same == nullptr) return;
    auto table = newBuffer(*r.gpu, render::kTableBytes, &why);
    for (uint32_t rot : {1u, 3u}) {
        render::Options o;
        o.rotate2d = rot;
        pm4::Stream st;
        CHECK(render::encodeBlit(st, *src, 0, render::BlitRect{0, 0, 64, 32}, *dst, 0, render::BlitRect{0, 0, 32, 64}, false, table->gpuAddress(),
                                 static_cast<uint8_t*>(table->contents()), &why, o));
        CHECK_EQ(lastBlitReg(st, REG_A6XX_RB_2D_BLIT_CNTL) & 7u, rot);
        CHECK_EQ(lastBlitReg(st, REG_A6XX_GRAS_2D_BLIT_CNTL) & 7u, rot);
        CHECK_EQ(lastBlitReg(st, REG_A6XX_GRAS_2D_DST_BR), (63u << 16) | 31u);
        pm4::Stream bad;
        CHECK(!render::encodeBlit(bad, *src, 0, render::BlitRect{0, 0, 64, 32}, *same, 0, render::BlitRect{0, 0, 64, 32}, false, table->gpuAddress(),
                                  static_cast<uint8_t*>(table->contents()), &why, o));
    }
    pm4::Stream plain;
    CHECK(render::encodeBlit(plain, *src, 0, render::BlitRect{0, 0, 64, 32}, *same, 0, render::BlitRect{0, 0, 64, 32}, false, table->gpuAddress(),
                             static_cast<uint8_t*>(table->contents()), &why, render::Options{}));
    CHECK_EQ(lastBlitReg(plain, REG_A6XX_RB_2D_BLIT_CNTL) & 7u, 0u);
}

// The fake does not implement depth/stencil tiling. Check the packet stream,
// in particular that an S8 plane is read at its actual address and pitch.
TEST(only_a_stencil_plane_to_uint_buffer_rows_uses_the_tiled_2d_readback) {
    using namespace a6xx;
    Rig r;
    std::string why;
    TextureDesc ds;
    ds.width = ds.height = 32;
    ds.format = PixelFormat::kDepth32FloatStencil8;
    ds.usage = kTextureUsageRenderTarget;
    auto backing = Texture::make(*r.gpu, ds, &why);
    CHECK(backing != nullptr);
    if (!backing) return;
    auto src = Texture::view(backing, PixelFormat::kX32Stencil8, TextureType::k2D, 0, 1, 0, 1, &why);
    auto bytes = newBuffer(*r.gpu, 4096, &why);
    auto table = newBuffer(*r.gpu, render::kTableBytes, &why);
    TextureDesc row = ds;
    row.format = PixelFormat::kR8Uint;
    auto rows = Texture::overBuffer(bytes, 64, 64, row, &why);
    CHECK(!Texture::overBuffer(bytes, 64, 32, row, &why));
    auto ordinary = Texture::make(*r.gpu, row, &why);
    row.format = PixelFormat::kR8Unorm;
    auto wrong = Texture::overBuffer(bytes, 64, 64, row, &why);
    CHECK(src && rows && ordinary && wrong && table);
    if (!src || !rows || !ordinary || !wrong || !table) return;
    const render::BlitRect all{0, 0, 32, 32};
    pm4::Stream stream;
    auto encode = [&](const Texture& from, const Texture& to, bool linear = false, uint32_t width = 32) {
        stream.clear();
        return render::encodeBlit(stream, from, 0, all, to, 0, render::BlitRect{0, 0, width, 32}, linear,
                                  table->gpuAddress(), static_cast<uint8_t*>(table->contents()), &why, render::Options{});
    };
    CHECK(encode(*src, *rows));
    const uint32_t info = lastBlitReg(stream, REG_A6XX_SP_PS_2D_SRC_INFO);
    CHECK_EQ((info & A6XX_SP_PS_2D_SRC_INFO_TILE_MODE__MASK) >> A6XX_SP_PS_2D_SRC_INFO_TILE_MODE__SHIFT, TILE6_3);
    CHECK_EQ(info & A6XX_SP_PS_2D_SRC_INFO_COLOR_FORMAT__MASK, FMT6_8_UINT);
    CHECK_EQ(info & A6XX_SP_PS_2D_SRC_INFO_FLAGS, 0u);
    CHECK_EQ(lastBlitReg(stream, REG_A6XX_SP_PS_2D_SRC_PITCH), sp2dSrcPitch(128));
    CHECK_EQ(uint64_t(lastBlitReg(stream, REG_A6XX_SP_PS_2D_SRC)) | (uint64_t(lastBlitReg(stream, REG_A6XX_SP_PS_2D_SRC + 1)) << 32),
             backing->gpuAddress() + backing->stencilOffset());
    CHECK_EQ(lastBlitReg(stream, REG_A6XX_RB_2D_DST_INFO), rb2dDstInfo(FMT6_8_UINT, TILE6_LINEAR, WZYX, false));
    CHECK_EQ(lastBlitReg(stream, REG_A6XX_RB_2D_DST_PITCH), A6XX_RB_2D_DST_PITCH(64));
    CHECK_EQ(lastBlitReg(stream, REG_A6XX_RB_2D_BLIT_CNTL), rb2dBlitCntlCopy(FMT6_8_UINT, R2D_INT8));
    CHECK(!encode(*backing, *rows));
    CHECK(!encode(*src, *wrong));
    CHECK(!encode(*src, *ordinary));
    CHECK(!encode(*src, *rows, true));
    CHECK(!encode(*src, *rows, false, 31));
    CHECK(!encode(*rows, *src));
    // An ordinary R8Uint texture retains its linear byte-copy encoding.
    CHECK(encode(*ordinary, *rows));
    CHECK_EQ(lastBlitReg(stream, REG_A6XX_SP_PS_2D_SRC_INFO), sp2dSrcInfo(FMT6_8_UNORM, WZYX, false, false));
}

// FakeGpu models logical texels in rows. Check both the physical R2D state and
// the selected values, including odd dimensions and padding on both planes.
static void checkDepthSampleZero(unsigned samples, bool stencil = false) {
    using namespace a6xx;
    Rig r;
    TextureDesc desc;
    desc.width = 73;
    desc.height = 37;
    desc.format = stencil ? PixelFormat::kDepth32FloatStencil8 : PixelFormat::kDepth32Float;
    desc.type = TextureType::k2DMultisample;
    desc.samples = samples;
    desc.usage = kTextureUsageRenderTarget;
    std::string why;
    auto src = Texture::make(*r.gpu, desc, &why);
    auto dst = target(r, 73, 37, 5, desc.format);
    auto table = newBuffer(*r.gpu, render::kTableBytes, &why);
    CHECK(src && dst && table);
    if (!src || !dst || !table) return;
    pm4::Stream stream;
    const render::BlitRect all{0, 0, 73, 37};
    auto encode = [&](render::BlitPlane plane, bool linear, render::BlitRect d) {
        return render::encodeBlit(stream, *src, 0, all, *dst, 0, d, linear, table->gpuAddress(),
                                  static_cast<uint8_t*>(table->contents()), &why, {}, plane);
    };
    const auto sample0 = render::BlitPlane::kDepthSample0;
    CHECK(!encode(render::BlitPlane::kAll, false, all));
    CHECK(!encode(sample0, true, all));
    CHECK(!encode(sample0, false, {0, 0, 72, 37}));
    CHECK(stream.words().empty());
    CHECK(encode(sample0, false, all));
    const auto info = lastBlitReg(stream, REG_A6XX_SP_PS_2D_SRC_INFO);
    CHECK_EQ((info & A6XX_SP_PS_2D_SRC_INFO_TILE_MODE__MASK) >> A6XX_SP_PS_2D_SRC_INFO_TILE_MODE__SHIFT, TILE6_3);
    CHECK_EQ(info & A6XX_SP_PS_2D_SRC_INFO_COLOR_FORMAT__MASK, FMT6_32_FLOAT);
    CHECK_EQ(info & A6XX_SP_PS_2D_SRC_INFO_SAMPLES__MASK, A6XX_SP_PS_2D_SRC_INFO_SAMPLES(samples == 4 ? MSAA_FOUR : MSAA_TWO));
    CHECK_EQ(info & (A6XX_SP_PS_2D_SRC_INFO_SAMPLES_AVERAGE | A6XX_SP_PS_2D_SRC_INFO_FILTER | A6XX_SP_PS_2D_SRC_INFO_FLAGS), 0u);
    CHECK_EQ(lastBlitReg(stream, REG_A6XX_RB_2D_DST_INFO), rb2dDstInfo(FMT6_32_FLOAT, TILE6_3, WZYX, false));
    CHECK_EQ(lastBlitReg(stream, REG_A6XX_SP_PS_2D_SRC_PITCH), sp2dSrcPitch(512 * samples));
    CHECK_EQ(lastBlitReg(stream, REG_A6XX_RB_2D_DST_PITCH), A6XX_RB_2D_DST_PITCH(512));
    TextureDesc chain = desc;
    chain.width = 147;
    chain.height = 75;
    chain.type = TextureType::k2D;
    chain.samples = 1;
    chain.mipLevels = 3;
    auto mip = Texture::make(*r.gpu, chain, &why);
    CHECK(mip);
    if (!mip) return;
    pm4::Stream sub;
    auto resolve = [&](unsigned level) {
        return render::encodeBlit(sub, *src, 0, all, *mip, level, all, false, table->gpuAddress(),
                                  static_cast<uint8_t*>(table->contents()), &why, {}, sample0);
    };
    CHECK(!resolve(0));
    CHECK(!resolve(2));
    CHECK(!resolve(3));
    CHECK(!resolve(~0u));
    CHECK(sub.words().empty());
    CHECK(resolve(1));
    CHECK_EQ(lastBlitReg(sub, REG_A6XX_RB_2D_DST_INFO + 1), uint32_t(mip->levelAddress(1)));
    CHECK_EQ(lastBlitReg(sub, REG_A6XX_RB_2D_DST_INFO + 2), uint32_t(mip->levelAddress(1) >> 32));
    CHECK_EQ(lastBlitReg(sub, REG_A6XX_RB_2D_DST_PITCH), A6XX_RB_2D_DST_PITCH(512));
    auto levelCb = r.queue->commandBuffer();
    auto* ptr = static_cast<uint8_t*>(mip->buffer()->contents());
    std::memset(ptr, 0x5a, mip->buffer()->length());
    CHECK(levelCb->resolveDepthSample0(*src, *mip, 1));
    levelCb->commit();
    levelCb->waitUntilCompleted();
    CHECK(levelCb->status() == CommandBuffer::kCompleted);
    const auto intact = [](uint8_t b) { return b == 0x5a; };
    CHECK(std::all_of(ptr, ptr + mip->level(1).offset, intact));
    CHECK(std::all_of(ptr + mip->level(2).offset, ptr + mip->buffer()->length(), intact));
    unsigned copies = 0;
    for (size_t i = 0; i < stream.words().size();) {
        const auto h = pm4::decode(stream.words()[i]);
        copies += h.kind == pm4::Header::kCommand && h.opcode == CP_BLIT;
        i += 1 + h.count;
    }
    CHECK_EQ(copies, 1u);
    auto pixel = [](const Texture& t, unsigned x, unsigned y) {
        return reinterpret_cast<float*>(static_cast<uint8_t*>(t.buffer()->contents()) + y * t.bytesPerRow()) + x * t.samples();
    };
    for (unsigned y = 0; y < 37; ++y) for (unsigned x = 0; x < 73; ++x) {
        float* f = pixel(*src, x, y);
        f[0] = 0.25f + float(y * 73 + x) / 8192.0f;
        f[1] = ((x + y) & 1) ? 1.0f : 0.0f;
        if (samples == 4) {
            f[2] = 1 - f[1];
            f[3] = 0.875f;
        }
    }
    // Check the entire stencil allocation, including tile padding and the
    // last row. Distinct non-uniform patterns catch a copy, a clear or overlap.
    auto guard = [](const Texture& t, uint8_t seed, bool write) {
        auto* base = static_cast<uint8_t*>(t.buffer()->contents()) + t.stencilOffset();
        size_t changed = 0;
        for (size_t i = 0; i < t.stencilPlaneBytes(); ++i) {
            const auto pattern = uint8_t(seed ^ i ^ (i >> 8));
            if (write) base[i] = pattern;
            else changed += base[i] != pattern;
        }
        return changed;
    };
    if (stencil) {
        guard(*src, 0x35, true);
        guard(*dst, 0xca, true);
    }
    auto cb = r.queue->commandBuffer();
    CHECK(cb->resolveDepthSample0(*src, *dst));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    unsigned bad = 0;
    for (unsigned y = 0; y < 37; ++y) for (unsigned x = 0; x < 73; ++x)
        bad += *pixel(*dst, x, y) != 0.25f + float(y * 73 + x) / 8192.0f;
    CHECK_EQ(bad, 0u);
    if (stencil) {
        CHECK_EQ(guard(*src, 0x35, false), 0u);
        CHECK_EQ(guard(*dst, 0xca, false), 0u);
    }
}

TEST(d32s8_sample_zero_preserves_both_stencil_planes) {
    checkDepthSampleZero(2, true);
    checkDepthSampleZero(4, true);
}
TEST(depth_sample_zero_uses_one_tiled_four_to_one_blit_without_averaging) { checkDepthSampleZero(4); }
TEST(depth_sample_zero_uses_one_tiled_two_to_one_blit_without_averaging) { checkDepthSampleZero(2); }

// A logical round trip cannot detect a pair of wrong but matching tilings. Inspect both R2D
// commands independently, with dimensions chosen to give the two textures different pitches.
TEST(d32s8_region_copy_uses_both_tiled_addresses_and_pitches) {
    using namespace a6xx;
    Rig r;
    auto from = target(r, 8, 4, 5, PixelFormat::kDepth32FloatStencil8);
    auto to = target(r, 170, 65, 5, PixelFormat::kDepth32FloatStencil8);
    std::string why;
    auto table = newBuffer(*r.gpu, render::kTableBytes, &why);
    CHECK(from && to && table);
    if (!from || !to || !table) return;
    pm4::Stream stream, state;
    auto encode = [&](render::BlitRect dest, bool linear = false) {
        stream.clear();
        return render::encodeBlit(stream, *from, 0, {1, 1, 5, 2}, *to, 0, dest, linear, table->gpuAddress(),
                                  static_cast<uint8_t*>(table->contents()), &why);
    };
    CHECK(!encode({2, 2, 5, 2}, true));
    CHECK(!encode({2, 2, 4, 2}));
    CHECK(!encode({166, 2, 5, 2}));
    CHECK(encode({2, 2, 5, 2}));
    const auto& words = stream.words();
    unsigned count = 0;
    auto address = [&](uint32_t reg) { return lastBlitReg(state, reg) | (uint64_t(lastBlitReg(state, reg + 1)) << 32); };
    for (size_t i = 0; i < words.size();) {
        const auto h = pm4::decode(words[i]);
        if (h.kind == pm4::Header::kRegisters) state.registers(h.reg, &words[i + 1], h.count);
        if (h.kind == pm4::Header::kCommand && h.opcode == CP_BLIT) {
            const bool s8 = count++ == 1;
            const auto fmt = s8 ? FMT6_8_UINT : FMT6_32_FLOAT;
            const auto info = lastBlitReg(state, REG_A6XX_SP_PS_2D_SRC_INFO);
            CHECK_EQ((info & A6XX_SP_PS_2D_SRC_INFO_TILE_MODE__MASK) >> A6XX_SP_PS_2D_SRC_INFO_TILE_MODE__SHIFT, TILE6_3);
            CHECK_EQ(info & A6XX_SP_PS_2D_SRC_INFO_COLOR_FORMAT__MASK, fmt);
            CHECK_EQ(info & A6XX_SP_PS_2D_SRC_INFO_FLAGS, 0u);
            CHECK_EQ(lastBlitReg(state, REG_A6XX_RB_2D_DST_INFO), rb2dDstInfo(fmt, TILE6_3, WZYX, false));
            CHECK_EQ(lastBlitReg(state, REG_A6XX_RB_2D_BLIT_CNTL), rb2dBlitCntlCopy(fmt, s8 ? R2D_INT8 : R2D_FLOAT32));
            CHECK_EQ(address(REG_A6XX_SP_PS_2D_SRC), from->gpuAddress() + (s8 ? from->stencilOffset() : 0));
            CHECK_EQ(address(REG_A6XX_RB_2D_DST), to->gpuAddress() + (s8 ? to->stencilOffset() : 0));
            CHECK_EQ(lastBlitReg(state, REG_A6XX_SP_PS_2D_SRC_PITCH), sp2dSrcPitch(s8 ? 128 : 256));
            CHECK_EQ(lastBlitReg(state, REG_A6XX_RB_2D_DST_PITCH), A6XX_RB_2D_DST_PITCH(s8 ? 256 : 768));
            state.clear();
        }
        i += 1 + h.count;
    }
    CHECK_EQ(count, 2u);
}

#if ARCTURUS_ENGINE_CHIP == 650
TEST(small_tile_fp16_capacity_and_idle_auxiliaries) {
    for (unsigned cap : {1u, 2u, 3u}) for (bool compressed : {false, true})
    for (unsigned w : {384u, 448u}) for (unsigned h : {448u, 640u}) for (unsigned aux : {0u, 1u, 2u, 3u}) {
        Rig r;
        auto cb = r.queue->commandBuffer();
        cb->setSmallTile(true);
        cb->setSmallTileLimits(cap, 1);
        cb->setGmemBinning(true);
        cb->setGmemMinDraws(32);
        TextureDesc t;
        t.width = w;
        t.height = h;
        t.format = PixelFormat::kRGBA16Float;
        t.compressed = compressed;
        t.usage = kTextureUsageRenderTarget | kTextureUsageRead;
        std::string why;
        auto image = Texture::make(*r.gpu, t, &why);
        auto second = Texture::make(*r.gpu, t, &why);
        CHECK(image && second);
        auto p = clearPass(image.get(), 0, 1, 0, 1);
        if (aux) {
            p.more[0].texture = aux == 3 ? image.get() : second.get();
            p.more[0].load = aux == 2 ? LoadAction::kClear : LoadAction::kLoad;
            p.more[0].store = StoreAction::kStore;
        }
        CHECK(cb->draw(flatProgram(), p, wholeDraw(6,w,h), {}, {}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto s = r.fake->stats();
        const unsigned n = h == 640 && w == 448 ? 3 : 2;
        const bool fast = cap >= n && (h == 448 || cap == 3) && aux < 2;
        CHECK_EQ(cb->counts().smallTiles, unsigned(fast));
        CHECK_EQ(cb->counts().smallBlocks, fast ? n : 0u);
        CHECK_EQ(s.tileClears, fast ? n : 0u);
        CHECK_EQ(s.tileStores, fast ? n : 0u);
        CHECK_EQ(s.ubwcStores, fast && compressed ? n : 0u);
        CHECK_EQ(s.tileLoads, 0u);
        CHECK_EQ(s.draws, fast ? n : 1u);
        CHECK_EQ(s.binData, 0u);
        CHECK_EQ(s.binningPasses, 0u);
        CHECK_EQ(s.faults, 0u);
    }
}

TEST(small_tile_uses_one_unconditional_clear_draw_store_per_target) {
    for (bool compressed : {false, true}) for (bool half : {false, true}) for (bool square : {false, true}) {
        Rig r;
        auto cb = r.queue->commandBuffer();
        cb->setGmemBinning(true);
        cb->setGmemMinDraws(32);
        cb->setSyncProgLong(1024);
        cb->setSmallTile(true);
        TextureDesc t;
        t.width = square ? 448 : 256;
        t.height = square ? 448 : 320;
        t.usage = kTextureUsageRenderTarget | kTextureUsageRead;
        t.compressed = compressed;
        t.format = half ? PixelFormat::kRGBA16Float : PixelFormat::kBGRA8Unorm;
        std::vector<std::shared_ptr<Texture>> targets;
        std::string why;
        for (unsigned i = 0; i < 8; ++i) {
            auto image = Texture::make(*r.gpu, t, &why);
            CHECK(image && image->compressed() == compressed);
            targets.push_back(image);
            const auto p = clearPass(image.get(), (i + 1) / 255., 84 / 255., (i + 1) / 255., 1.);
            auto d = wholeDraw(6, t.width, t.height);
            d.viewport = {t.width / 4., t.height / 4., t.width / 2., t.height / 2., 0, 1};
            CHECK(cb->draw(flatProgram(), p, d, {}, {}));
        }
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto s = r.fake->stats();
        CHECK_EQ(s.faults, 0u);
        CHECK_EQ(s.draws, 8u);
        CHECK_EQ(s.binningPasses, 0u);
        CHECK_EQ(s.binData, 0u);
        CHECK_EQ(s.tileLoads, 0u);
        const unsigned n = half && square ? 0 : 8;
        CHECK_EQ(s.tileClears, n);
        CHECK_EQ(s.tileStores, n);
        CHECK_EQ(s.ubwcStores, compressed ? n : 0u);
        CHECK_EQ(cb->counts().smallTiles, n);
    }
}
#endif

#if defined(ARCTURUS_ENGINE_MESA) && ARCTURUS_ENGINE_CHIP == 650
TEST(small_clear_draws_a_full_triangle_only_on_direct_single_colour_heads) {
    for (bool withDraw : {false, true}) {
        for (bool on : {false, true}) {
            Rig r;
            auto t = target(r, 256, 320);
            auto p = clearPass(t.get(), .25, .5, .75, 1.);
            render::Options o;
            o.gmem = false;
            auto cb = r.queue->commandBuffer();
            arcturus_engine_set_small_clear(on);
            const bool ok = withDraw ? cb->draw(flatProgram(), p, wholeDraw(6, 256, 320), {}, {}, o) : cb->clear(p, o);
            arcturus_engine_set_small_clear(0);
            CHECK(ok);
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            const auto& s = r.fake->stats();
            CHECK_EQ(s.faults, 0u);
            CHECK_EQ(s.fills, unsigned(!on));
            CHECK_EQ(s.draws, unsigned(withDraw) + unsigned(on));
            CHECK_EQ(cb->counts().draws, unsigned(withDraw));
            CHECK_EQ(cb->counts().smallHeads, unsigned(on && withDraw));
            CHECK_EQ(cb->counts().smallClears, unsigned(on && !withDraw));
            if (on && !withDraw) {
                CHECK_EQ(s.lastDraw.numIndices, 3u);
                const float exact[] = {64.f / 255, 128.f / 255, 191.f / 255, 1.f};
                bool found = false;
                for (const auto& l : s.lastDraw.fsConsts)
                    found |= l.words.size() >= 4 && !memcmp(l.words.data(), exact, 16);
                CHECK(found);
            }
            if (withDraw) CHECK_EQ(s.lastDraw.numIndices, 6u);
        }
    }
}
TEST(small_clear_writes_quantized_rgba16_into_the_ubwc_draw_and_falls_back_for_denormals) {
    for (bool subnormal : {false, true}) {
        Rig r;
        TextureDesc t;
        t.width = t.height = 448;
        t.usage = kTextureUsageRenderTarget | kTextureUsageRead;
        t.compressed = true;
        t.format = PixelFormat::kRGBA16Float;
        std::string why;
        auto image = Texture::make(*r.gpu, t, &why);
        CHECK(image && image->compressed());
        if (!image) continue;
        auto p = clearPass(image.get(), subnormal ? 0x1p-21 : -0.25, 0.50001, 1.501953125, 0.);
        auto cb = r.queue->commandBuffer();
        arcturus_engine_set_small_clear(1);
        bool ok = cb->clear(p);
        arcturus_engine_set_small_clear(0);
        CHECK(ok);
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto& s = r.fake->stats();
        CHECK_EQ(s.faults, 0u);
        CHECK_EQ(s.ubwcDraws, unsigned(!subnormal));
        CHECK_EQ(s.fills, unsigned(subnormal));
        if (subnormal) continue;
        CHECK_EQ(s.lastDraw.mrtBase, image->gpuAddress());
        CHECK_EQ(s.lastDraw.mrtCount, 1u);
        CHECK_EQ(s.lastDraw.renderComponents, 15u);
        bool found = false;
        const float exact[] = {-.25f, .5f, 1.501953125f, 0.f};
        for (const auto& l : s.lastDraw.fsConsts)
            found |= l.words.size() >= 4 && !memcmp(l.words.data(), exact, 16);
        CHECK(found);
    }
}

TEST(small_clear_keeps_2d_for_other_layouts_and_unprofitable_sizes) {
    enum Case { tiny, large, mrt, gamma, merge, profiling, mip };
    for (Case c : {tiny, large, mrt, gamma, merge, profiling, mip}) {
        Rig r;
        TextureDesc desc;
        desc.width = c == tiny ? 192 : c == large ? 449 : 448;
        desc.height = c == tiny ? 192 : 448;
        desc.format = c == gamma ? PixelFormat::kBGRA8UnormSrgb : PixelFormat::kBGRA8Unorm;
        desc.mipLevels = c == mip ? 2 : 1;
        desc.usage = kTextureUsageRenderTarget;
        std::string why;
        auto image = Texture::make(*r.gpu, desc, &why);
        auto aux = target(r, 448, 448);
        auto p = clearPass(image.get(), .25, .5, .75, 1.);
        if (c == mrt) p.more[0].texture = aux.get();
        if (c == mip) p.level = 1;
        auto cb = r.queue->commandBuffer();
        cb->setPassMerge(c == merge);
        cb->setProfileDraws(c == profiling);
        arcturus_engine_set_small_clear(1);
        bool ok = cb->clear(p);
        arcturus_engine_set_small_clear(0);
        CHECK(ok);
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().fills, 1u);
        CHECK_EQ(r.fake->stats().draws, 0u);
    }
}
#endif

TEST(a_clear_fills_the_target_through_the_2d_engine_before_the_draw) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    seed(*t);
    RenderPass pass = clearPass(t.get(), 0.25, 0.5, 0.75, 1.0);
    Encoded e(r, flatProgram(), pass, wholeDraw());
    CHECK(e.ok);
    // in the pass, before the first draw state: after the RM6_DIRECT_RENDER marker, before the draw and before RB_MRT
    size_t marker = e.find(CP_SET_MARKER), blit = e.find(CP_BLIT), draw = e.find(CP_DRAW_INDX_OFFSET);
    CHECK(marker != size_t(-1) && blit != size_t(-1) && draw != size_t(-1));
    CHECK(marker < blit && blit < draw);
    CHECK(blit < e.findReg(regRbMrt(REG_A6XX_RB_MRT_BUF_INFO, 0)));
    CHECK_EQ(e.find(CP_BLIT, blit + 1), size_t(-1));   // one fill
    // the words, as literals: SOLID_COLOR 0x80, FMT6_8_8_8_8_UNORM (48) << 8, MASK 0xf << 20, R2D_UNORM8 (16) << 24
    CHECK_EQ(e.reg(REG_A6XX_RB_2D_BLIT_CNTL), 0x10f03080u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_2D_BLIT_CNTL), 0x10f03080u);
    CHECK_EQ(e.reg(REG_A6XX_SP_2D_DST_FORMAT), 0xf000u | (48u << 3));
    CHECK_EQ(e.reg(REG_A6XX_RB_2D_DST_INFO), 48u);                    // linear, WZYX, no sRGB
    CHECK_EQ(e.reg(REG_A6XX_RB_2D_DST_PITCH), 4u);                    // 256 bytes in units of 64
    CHECK_EQ(e.reg(REG_A6XX_GRAS_2D_DST_TL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_2D_DST_BR), (63u << 16) | 63u);
    // 0.25 * 255 = 63.75 -> 64, 0.5 * 255 = 127.5 -> 128 (even), 0.75 * 255 = 191.25 -> 191, 1 -> 255
    CHECK_EQ(e.reg(REG_A6XX_RB_2D_SRC_SOLID_C0), 64u);
    CHECK_EQ(e.reg(REG_A6XX_RB_2D_SRC_SOLID_C0 + 1), 128u);
    CHECK_EQ(e.reg(REG_A6XX_RB_2D_SRC_SOLID_C0 + 2), 191u);
    CHECK_EQ(e.reg(REG_A6XX_RB_2D_SRC_SOLID_C0 + 3), 255u);
    CHECK_EQ(uint64_t(e.reg(REG_A6XX_RB_2D_DST)) | uint64_t(e.reg(REG_A6XX_RB_2D_DST + 1)) << 32, t->gpuAddress());
    // through the command buffer in sysmem: the fake carries the fill out (and rasterizes nothing), so every pixel is
    // the colour (a GMEM pass clears in its tiles instead: a_clear_in_gmem_comes_out_as_the_fill_does)
    render::Options sysmem;
    sysmem.gmem = false;
    auto cb = drawOnce(r, flatProgram(), pass, wholeDraw(), sysmem);
    CHECK(cb->status() == CommandBuffer::kCompleted);
    const uint8_t want[4] = {64, 128, 191, 255};
    CHECK(allPixels(*t, want, 4));
    CHECK_EQ(r.fake->stats().fills, 1u);
    CHECK_EQ(r.fake->stats().draws, 1u);
    CHECK_EQ(r.fake->stats().faults, 0u);
    // the twin: a Load pass draws without a fill, so the canary stays
    seed(*t);
    RenderPass load = pass;
    load.load = LoadAction::kLoad;
    Encoded l(r, flatProgram(), load, wholeDraw());
    CHECK(l.ok);
    CHECK_EQ(l.find(CP_BLIT), size_t(-1));
    auto lc = drawOnce(r, flatProgram(), load, wholeDraw(), sysmem);
    CHECK(lc->status() == CommandBuffer::kCompleted);
    const uint8_t canary[4] = {0xa5, 0xa5, 0xa5, 0xa5};
    CHECK(allPixels(*t, canary, 4));
    CHECK_EQ(r.fake->stats().fills, 1u);
}

TEST(integer_varying_draw_accepts_a_half_clear_on_rgba32) {
    for (auto format : {PixelFormat::kRGBA32Sint, PixelFormat::kRGBA32Uint}) {
        Rig r;
        auto t = target(r, 64, 64, kTextureUsageRenderTarget | kTextureUsageRead, format);
        if (!t) { CHECK(false); continue; }
        seed(*t);
        Program p = handProgram();
        p.fs.outputs[0].pad = kElemUint;  // AIR classifies integer FS outputs together
        render::Options sysmem;
        sysmem.gmem = false;
        auto cb = drawOnce(r, p, clearPass(t.get(), 0.5, 0.5, 0.5, 0.5), wholeDraw(), sysmem);
        CHECK(cb->status() == CommandBuffer::kCompleted);
        // The model executes the clear and validates the draw packets.
        const uint8_t zero[16] = {};
        CHECK(allPixels(*t, zero, 16));
        CHECK_EQ(r.fake->stats().fills, 1u);
        CHECK_EQ(r.fake->stats().draws, 1u);
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

TEST(a_clear_packs_the_colour_as_each_format_holds_it) {
    struct Case {
        PixelFormat format;
        double c[4];
        uint32_t bpp;
        uint8_t want[16];
    };
    // the halves: 0.25 = 0x3400, -2 = 0xc000, 65504 = 0x7bff (the largest), 1e-7 = 2 units of 2^-24 (a subnormal, rounded)
    // the words: 1.5f = 0x3fc00000, -0.0f = 0x80000000
    const Case cases[] = {
        {PixelFormat::kRGBA8Unorm, {0.25, 0.5, 0.75, 1.0}, 4, {64, 128, 191, 255}},
        {PixelFormat::kBGRA8Unorm, {0.25, 0.5, 0.75, 1.0}, 4, {191, 128, 64, 255}},
        {PixelFormat::kRGBA8Unorm, {-1.0, 2.0, 0.5 / 255.0, 1.5 / 255.0}, 4, {0, 255, 0, 2}},   // clamped; 0.5 and 1.5 to even
        // linear 0.5 is sRGB 0.7354 -> 187.5 -> 188; alpha stays linear: 0.5 -> 128
        {PixelFormat::kRGBA8UnormSrgb, {0.5, 0.5, 0.5, 0.5}, 4, {188, 188, 188, 128}},
        {PixelFormat::kBGRA8UnormSrgb, {1.0, 0.0, 0.002, 1.0}, 4, {7, 0, 255, 255}},   // 0.002 * 12.92 * 255 = 6.6 -> 7, then swapped
        {PixelFormat::kR8Unorm, {1.0, 0.5, 0.5, 0.5}, 1, {255}},
        {PixelFormat::kRG8Unorm, {0.0, 1.0, 0.5, 0.5}, 2, {0, 255}},
        {PixelFormat::kRGBA16Float, {0.25, -2.0, 65504.0, 1e-7}, 8, {0x00, 0x34, 0x00, 0xc0, 0xff, 0x7b, 0x02, 0x00}},
        {PixelFormat::kR32Float, {1.5, 9.0, 9.0, 9.0}, 4, {0x00, 0x00, 0xc0, 0x3f}},
        {PixelFormat::kRGBA32Float, {1.5, -0.0, 0.0, 1.0}, 16, {0, 0, 0xc0, 0x3f, 0, 0, 0, 0x80, 0, 0, 0, 0, 0, 0, 0x80, 0x3f}},
        {PixelFormat::kR32Uint, {7.0, 0.0, 0.0, 0.0}, 4, {7, 0, 0, 0}},
        {PixelFormat::kRGBA32Uint, {1.0, 2.0, 4294967295.0, 0.0}, 16, {1, 0, 0, 0, 2, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0}},
        {PixelFormat::kRGBA32Uint, {0.5, 1.75, -4.0, 4294967296.0}, 16, {0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff}},
        {PixelFormat::kRGBA32Sint, {-3.75, 0.5, -2147483649.0, 2147483648.0}, 16,
         {0xfd, 0xff, 0xff, 0xff, 0, 0, 0, 0, 0, 0, 0, 0x80, 0xff, 0xff, 0xff, 0x7f}},
    };
    for (const Case& c : cases) {
        Rig r;
        auto t = target(r, 64, 64, kTextureUsageRenderTarget | kTextureUsageRead, c.format);
        seed(*t);
        auto cb = clearOnce(r, clearPass(t.get(), c.c[0], c.c[1], c.c[2], c.c[3]));
        CHECK(cb->status() == CommandBuffer::kCompleted);
        bool ok = allPixels(*t, c.want, c.bpp);
        CHECK(ok);
        if (!ok) {
            const uint8_t* b = static_cast<const uint8_t*>(t->contents());
            std::fprintf(stderr, "  %s: pixel 0 is", t->info().name);
            for (uint32_t i = 0; i < c.bpp; i++) std::fprintf(stderr, " %02x", b[i]);
            std::fprintf(stderr, "\n");
        }
        CHECK_EQ(r.fake->stats().fills, 1u);
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

TEST(a_clear_without_a_draw_is_a_pass_of_its_own) {
    using namespace a6xx;
    Rig r;
    auto t = target(r, 48, 20);
    seed(*t);
    RenderPass pass = clearPass(t.get(), 0.0, 0.0, 1.0, 1.0);
    pm4::Stream s;
    std::string why;
    auto table = newBuffer(*r.gpu, render::kTableBytes, &why);
    CHECK(render::encodeClear(s, pass, table->gpuAddress(), static_cast<uint8_t*>(table->contents()), &why));
    bool sawBlit = false, sawDraw = false, sawMarker = false;
    for (size_t i = 0; i < s.words().size();) {
        pm4::Header h = pm4::decode(s.words()[i]);
        if (h.kind == pm4::Header::kCommand) {
            sawBlit |= h.opcode == CP_BLIT;
            sawDraw |= h.opcode == CP_DRAW_INDX_OFFSET;
            sawMarker |= h.opcode == CP_SET_MARKER;
        }
        i += 1 + h.count;
    }
    CHECK(sawBlit && sawMarker && !sawDraw);
    auto cb = clearOnce(r, pass);
    CHECK(cb->status() == CommandBuffer::kCompleted);
    const uint8_t blue[4] = {0, 0, 255, 255};
    CHECK(allPixels(*t, blue, 4));   // 48 x 20: the rectangle is the target's, not a fixed 64 x 64
    // the rows past the target's height (the layout pads to 4 rows) and the bytes past its width keep the canary
    const uint8_t* b = static_cast<const uint8_t*>(t->contents());
    CHECK_EQ(b[48 * 4], 0xa5u);
    CHECK_EQ(b[20 * t->bytesPerRow()], 0xa5u);
    CHECK_EQ(r.fake->stats().fills, 1u);
    CHECK_EQ(r.fake->stats().draws, 0u);
    // refused: nothing to write without a Clear, and the target rules a draw has
    for (LoadAction a : {LoadAction::kLoad, LoadAction::kDontCare}) {
        RenderPass p = pass;
        p.load = a;
        auto c = r.queue->commandBuffer();
        CHECK(!c->clear(p));
        expectRefusal(c->error(), a == LoadAction::kLoad ? "a pass without a draw and with load action 1: only a Clear writes anything then"
                                                          : "a pass without a draw and with load action 0: only a Clear writes anything then");
    }
    auto plain = target(r, 64, 64, kTextureUsageRead);
    auto c = r.queue->commandBuffer();
    CHECK(!c->clear(clearPass(plain.get(), 0, 0, 0, 0)));
    expectRefusal(c->error(), "the 64 x 64 RGBA8Unorm texture was made without render-target usage (MTLTextureUsageRenderTarget, 4); a draw needs it");
    CHECK_EQ(r.fake->stats().submits, 1u);
}

// arcturus_engine_set_clear_2d: 0 leaves the stream as it was; 1 is one bit in both copies of the blit word and nothing else;
// 2 is the marker before the fill and the pass's own after it. The pixels are the same.
TEST(the_vendors_way_to_clear_changes_one_bit_and_one_marker) {
    using namespace a6xx;
    std::vector<uint32_t> words[4];
    for (unsigned how = 0; how < 4; how++) {
        Rig r;
        auto t = target(r, 48, 20);
        seed(*t);
        RenderPass pass = clearPass(t.get(), 0.0, 0.0, 1.0, 1.0);
        arcturus_engine_set_clear_2d(how);
        auto cb = clearOnce(r, pass);
        pm4::Stream s;
        std::string why;
        auto table = newBuffer(*r.gpu, render::kTableBytes, &why);
        CHECK(render::encodeClear(s, pass, 0x100000, static_cast<uint8_t*>(table->contents()), &why));
        arcturus_engine_set_clear_2d(0);
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().fills, 1u);
        CHECK_EQ(r.fake->stats().faults, 0u);
        const uint8_t blue[4] = {0, 0, 255, 255};
        CHECK(allPixels(*t, blue, 4));
        unsigned rb = 0, gras = 0;
        std::vector<uint32_t> markers;
        for (size_t i = 0; i < s.words().size();) {
            const uint32_t w = s.words()[i];
            const pm4::Header h = pm4::decode(w);
            uint32_t v = h.count ? s.words()[i + 1] : 0;
            if (h.kind == pm4::Header::kRegisters && h.reg == REG_A6XX_RB_2D_BLIT_CNTL) rb = v;
            if (h.kind == pm4::Header::kRegisters && h.reg == REG_A6XX_GRAS_2D_BLIT_CNTL) gras = v;
            if (h.kind == pm4::Header::kCommand && h.opcode == CP_SET_MARKER) markers.push_back(v & 15);
            if (h.kind == pm4::Header::kCommand && h.opcode == CP_BLIT) markers.push_back(100);
            i += 1 + h.count;
        }
        CHECK_EQ(rb, gras);
        CHECK_EQ(rb >> 17 & 3, how & 1 ? 2u : 0u);
        const std::vector<uint32_t> want = how & 2 ? std::vector<uint32_t>{RM6_DIRECT_RENDER, RM6_BLIT2DSCALE, 100, RM6_DIRECT_RENDER}
                                                   : std::vector<uint32_t>{RM6_DIRECT_RENDER, 100};
        CHECK(markers == want);
        words[how] = s.words();
    }
    CHECK_EQ(words[1].size(), words[0].size());
    size_t differ = 0;
    for (size_t i = 0; i < words[0].size() && i < words[1].size(); i++) differ += words[0][i] != words[1][i];
    CHECK_EQ(differ, size_t(2));
    CHECK_EQ(words[2].size(), words[0].size() + 4);
}

TEST(a_clear_refuses_a_colour_it_cannot_pack) {
    Rig r;
    auto t = target(r);
    auto u = target(r, 64, 64, kTextureUsageRenderTarget, PixelFormat::kR32Uint);
    struct Case {
        const Texture* t;
        double c[4];
        const char* want;
    };
    const Case cases[] = {
        {t.get(), {0, 0, 0, INFINITY}, "a clear colour with a non-finite channel (channel 3) into RGBA8Unorm"},
        {u.get(), {2.5, 0, 0, 0}, "a clear colour of 2.500000 in channel 0 of R32Uint: an integer target takes whole numbers 0 to 4294967295"},
        {u.get(), {-1, 0, 0, 0}, "a clear colour of -1.000000 in channel 0 of R32Uint: an integer target takes whole numbers 0 to 4294967295"},
        {u.get(), {4294967296.0, 0, 0, 0}, "a clear colour of 4294967296.000000 in channel 0 of R32Uint: an integer target takes whole numbers 0 to 4294967295"},
    };
    for (const Case& c : cases) {
        auto cb = r.queue->commandBuffer();
        CHECK(!cb->clear(clearPass(c.t, c.c[0], c.c[1], c.c[2], c.c[3])));
        expectRefusal(cb->error(), c.want);
    }
    CHECK_EQ(r.fake->stats().submits, 0u);
}

namespace {
// a clear-only pass over a fresh rig, its words to mutate
struct ClearTwin {
    ClearTwin() : t(target(r)) {
        seed(*t);
        pass = clearPass(t.get(), 0.25, 0.5, 0.75, 1.0);
        std::string why;
        table = newBuffer(*r.gpu, render::kTableBytes, &why);
        CHECK(render::encodeClear(s, pass, table->gpuAddress(), static_cast<uint8_t*>(table->contents()), &why));
        words = s.words();
    }
    uint32_t& at(uint32_t reg) {
        for (size_t i = 0; i < words.size();) {
            pm4::Header h = pm4::decode(words[i]);
            if (h.kind == pm4::Header::kRegisters && reg >= h.reg && reg < h.reg + h.count) return words[i + 1 + (reg - h.reg)];
            i += 1 + h.count;
        }
        CHECK(false);
        return words[0];
    }
    std::string fault() { return faultOf(r, words); }
    Rig r;
    std::shared_ptr<Texture> t;
    RenderPass pass;
    std::shared_ptr<Buffer> table;
    pm4::Stream s;
    std::vector<uint32_t> words;
};
}  // namespace

TEST(the_fake_refuses_a_fill_whose_registers_do_not_hold_together) {
    using namespace a6xx;
    {
        // unmutated it passes and fills: the twins below fail for their own reason
        ClearTwin w;
        Raw raw(w.r);
        CHECK_EQ(raw.submit(w.words), 0);
        const uint8_t want[4] = {64, 128, 191, 255};
        CHECK(allPixels(*w.t, want, 4));
        CHECK_EQ(w.r.fake->stats().fills, 1u);
        const uint32_t* tw = static_cast<const uint32_t*>(w.table->contents());
        CHECK_EQ(tw[render::kTableClearFlushAt / 4], render::kClearFlushValue);   // the clear's own CCU flush landed
        CHECK_EQ(tw[0], 1u);
    }
    {
        ClearTwin w;
        w.at(REG_A6XX_GRAS_2D_BLIT_CNTL) ^= 0x10u << 24 ^ 0x3u << 24;
        CHECK(has(w.fault(), "RB_2D_BLIT_CNTL 0x10f03080 and GRAS_2D_BLIT_CNTL 0x3f03080 differ"));
    }
    {
        ClearTwin w;
        w.at(REG_A6XX_GRAS_2D_BLIT_CNTL) &= ~A6XX_RB_2D_BLIT_CNTL_SOLID_COLOR;
        w.at(REG_A6XX_RB_2D_BLIT_CNTL) &= ~A6XX_RB_2D_BLIT_CNTL_SOLID_COLOR;
        // (a copy now, with no source set up: refused for that)
        CHECK(has(w.fault(), "a copy from format 0 into 48"));
    }
    {
        ClearTwin w;
        w.at(REG_A6XX_SP_2D_DST_FORMAT) &= ~A6XX_SP_2D_DST_FORMAT_MASK__MASK;
        CHECK(has(w.fault(), "component mask is not 0xf"));
    }
    {
        ClearTwin w;
        w.at(REG_A6XX_SP_2D_DST_FORMAT) = sp2dDstFormat(FMT6_32_FLOAT, false, false, false);
        CHECK(has(w.fault(), "the fill's format differs between RB_2D_BLIT_CNTL (48), RB_2D_DST_INFO (48) and SP_2D_DST_FORMAT (74)"));
    }
    {
        ClearTwin w;
        w.at(REG_A6XX_RB_2D_BLIT_CNTL) = w.at(REG_A6XX_GRAS_2D_BLIT_CNTL) = rb2dBlitCntlClear(FMT6_8_8_8_8_UNORM, R2D_FLOAT16);
        CHECK(has(w.fault(), "a fill of format 48 through intermediate format 3: format_to_ifmt picks 16"));
    }
    {
        ClearTwin w;
        w.at(REG_A6XX_RB_2D_DST_INFO) |= A6XX_RB_2D_DST_INFO_SRGB;
        CHECK(has(w.fault(), "the sRGB bits"));
    }
    {
        ClearTwin w;
        w.at(REG_A6XX_RB_2D_DST_PITCH) = A6XX_RB_2D_DST_PITCH(192);
        CHECK(has(w.fault(), "rows wider than the pitch"));
    }
    {
        ClearTwin w;
        w.at(REG_A6XX_RB_2D_DST + 1) = 0x7;
        CHECK(has(w.fault(), "outside every buffer"));
    }
    {
        // the rectangle's last row exactly at the end of the GPU's buffer passes; one row more is outside it
        ClearTwin w;
        const uint32_t rows = uint32_t(w.t->buffer()->bo().size() / w.t->bytesPerRow());
        w.at(REG_A6XX_GRAS_2D_DST_BR) = regXY(63, rows - 1);
        Raw raw(w.r);
        CHECK_EQ(raw.submit(w.words), 0);
        w.at(REG_A6XX_GRAS_2D_DST_BR) = regXY(63, rows);
        CHECK(has(w.fault(), "rows of 256 bytes: outside every buffer"));
    }
}

// --- blending: colour attachment 0's blend state into RB_MRT_CONTROL / RB_MRT_BLEND_CONTROL, the constants as floats ---

TEST(a_draw_blends_as_the_pipeline_says) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    // off (Metal's default): the write mask alone, all four components, no blend anywhere
    {
        Encoded e(r, flatProgram(), pass, wholeDraw());
        CHECK(e.ok);
        CHECK_EQ(e.reg(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 0)), 0x780u);
        CHECK_EQ(e.reg(regRbMrt(REG_A6XX_RB_MRT_BLEND_CONTROL, 0)), 0u);
        CHECK_EQ(e.reg(REG_A6XX_SP_BLEND_CNTL), 0x100u);
        CHECK_EQ(e.reg(REG_A6XX_RB_BLEND_CNTL), 0xffff0100u);
    }
    // source-over, straight alpha: rgb SourceAlpha / OneMinusSourceAlpha, alpha One / OneMinusSourceAlpha, both Add.
    // As literals: FACTOR_SRC_ALPHA 6, FACTOR_ONE_MINUS_SRC_ALPHA 7 << 8, FACTOR_ONE 1 << 16, 7 << 24
    Program p = flatProgram();
    p.blend = ColorBlend{true, 0, 0, 4, 5, 1, 5, 0xf};
    Draw d = wholeDraw();
    d.blendColor[0] = 0.5f;
    d.blendColor[3] = -1.0f;
    {
        Encoded e(r, p, pass, d);
        CHECK(e.ok);
        CHECK_EQ(e.reg(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 0)), 0x783u);   // BLEND, BLEND2, the four components
        CHECK_EQ(e.reg(regRbMrt(REG_A6XX_RB_MRT_BLEND_CONTROL, 0)), 0x07010706u);
        CHECK_EQ(e.reg(REG_A6XX_SP_BLEND_CNTL), 0x101u);
        CHECK_EQ(e.reg(REG_A6XX_RB_BLEND_CNTL), 0xffff0101u);
        CHECK_EQ(e.reg(REG_A6XX_RB_BLEND_RED_F32), 0x3f000000u);
        CHECK_EQ(e.reg(REG_A6XX_RB_BLEND_GREEN_F32), 0u);
        CHECK_EQ(e.reg(REG_A6XX_RB_BLEND_ALPHA_F32), 0xbf800000u);
        auto cb = drawOnce(r, p, pass, d);
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().lastDraw.mrtBlendControl, 0x07010706u);
    }
    // every Metal factor onto its adreno number (MTLBlendFactor 0..14 -> adreno_rb_blend_factor), as source RGB, and the
    // five operations as the RGB opcode
    const uint32_t adreno[15] = {0, 1, 4, 5, 6, 7, 8, 9, 10, 11, 16, 12, 13, 14, 15};
    for (uint32_t f = 0; f < 15; f++) {
        Program q = flatProgram();
        q.blend = ColorBlend{true, f % 5, 0, f, 0, 1, 0, 0xf};
        Encoded e(r, q, pass, wholeDraw());
        CHECK(e.ok);
        CHECK_EQ(e.reg(regRbMrt(REG_A6XX_RB_MRT_BLEND_CONTROL, 0)), adreno[f] | (f % 5) << 5 | 1u << 16);
    }
    // the write mask: MTLColorWriteMask Red 8 | Alpha 1 is the component enable's R 1 | A 8; Green 4 alone is G 2
    {
        Program q = flatProgram();
        q.blend.writeMask = 8 | 1;
        Encoded e(r, q, pass, wholeDraw());
        CHECK_EQ(e.reg(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 0)), 0x9u << 7);
        q.blend.writeMask = 4;
        Encoded g(r, q, pass, wholeDraw());
        CHECK_EQ(g.reg(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 0)), 0x2u << 7);
        q.blend.writeMask = 0;   // None: legal, writes nothing
        Encoded z(r, q, pass, wholeDraw());
        CHECK(z.ok);
        CHECK_EQ(z.reg(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 0)), 0u);
        auto cb = drawOnce(r, q, pass, wholeDraw());
        CHECK(cb->status() == CommandBuffer::kCompleted);
    }
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// What a buffer holds, counted as it is recorded (metal_fps reads these beside the GPU time): two draws into one pass
// share it, a draw into another target opens a second, a copy is a pass of its own and is counted as a copy
TEST(a_command_buffer_counts_its_passes_and_draws) {
    Rig r;
    auto t = target(r), u = target(r);
    RenderPass a, b;
    a.color0 = t.get();
    b.color0 = u.get();
    auto cb = r.queue->commandBuffer();
    CHECK(cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}));
    CHECK(cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}));
    CHECK(cb->draw(flatProgram(), b, wholeDraw(), Bindings{}, Bindings{}));
    CHECK(cb->blit(*t, 0, render::BlitRect{0, 0, 16, 16}, *u, 0, render::BlitRect{0, 0, 16, 16}, false));
    const CommandBuffer::Counts& c = cb->counts();
    CHECK_EQ(c.passes, 2u);
    CHECK_EQ(c.draws, 3u);
    CHECK_EQ(c.copies, 1u);
    CHECK_EQ(c.dispatches, 0u);
}

// The fake increments CP_ALWAYS_ON_COUNTER once per stamp. Equal times
// exercise stable ranking. Overflow reuses a pair and cannot be attributed.
TEST(job_log_counts_all_passes_and_separates_the_unstamped_ticks) {
    Rig r;
    auto t = target(r), u = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    auto collect = [](const char* line, void* ptr) {
        static_cast<std::vector<std::string>*>(ptr)->emplace_back(line);
        return 1;
    };
    size_t baseline = 0;
    for (unsigned mode : {0u, 1u, 2u}) {
        auto cb = r.queue->commandBuffer();
        cb->setProfile(true);
        cb->setGmem(false);
        if (mode) cb->enablePassLog(0, 0, true);
        CHECK(cb->draw(flatProgram(), pass, wholeDraw(6), Bindings{}, Bindings{}));
        CHECK(cb->draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{}));
        unsigned copies = mode == 2 ? CommandBuffer::kMaxProfiled : 3;
        for (unsigned i = 0; i < copies; ++i)
            CHECK(cb->blit(*t, 0, render::BlitRect{0, 0, 16, 16}, *u, 0, render::BlitRect{0, 0, 16, 16}, false));
        std::vector<std::string> lines;
        cb->logPasses(0, 0, collect, &lines);
        CHECK(lines.empty());
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        if (!mode) baseline = cb->streamWords();
        if (mode == 1) CHECK_EQ(cb->streamWords(), baseline);
        cb->logPasses(10, 0, collect, &lines);
        CHECK(lines.empty());
        cb->logPasses(0, 0, collect, &lines);
        CHECK_EQ(lines.size(), mode ? size_t(1) : size_t(0));
        if (lines.empty()) continue;
        const auto& line = lines.front();
        CHECK(line.size() < 456 && line.find('\n') == std::string::npos);
        if (mode == 2) {
            CHECK(line.find("incomplete=overflow") != std::string::npos);
            CHECK(line.find(" sum=") == std::string::npos);
            continue;
        }
        unsigned f = 0;
        unsigned long long s = 0, e = 0;
        CHECK_EQ(sscanf(line.c_str(), "joblog: f=%u cb=%llu-%llu", &f, &s, &e), 3);
        CHECK_EQ(f, cb->fenceNumber());
        CHECK(s && e == s + 9);
        CHECK(line.find(" n=4 sum=4 gaps=5 p=0@1+1/S/64x64/2/0/0") != std::string::npos);
        CHECK(line.find(" p=1@3+1/B/16x16/0/0/0 p=2@5+1/B/16x16/0/0/0") != std::string::npos);
        CHECK(line.find(" p=3@") == std::string::npos);
        CHECK(line.find(" first=tri_flat/") != std::string::npos);
        CHECK(cb->drawTimes().empty());
    }
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// Logging a sysmem or tiled draw must leave a normally profiled stream
// unchanged. A fake CP advances one tick per counter store.
TEST(pass_log_reports_a_fence_and_complete_intervals_without_draw_waits) {
    for (bool gmem : {false, true}) {
        Rig r;
        auto t = target(r), u = target(r);
        RenderPass pass;
        pass.color0 = t.get();
        std::vector<std::string> lines;
        auto collect = [](const char* line, void* p) {
            static_cast<std::vector<std::string>*>(p)->emplace_back(line);
            return 1;
        };
        size_t words = 0;
        for (unsigned run = 0; run < 3; run++) {
            auto cb = r.queue->commandBuffer();
            cb->setProfile(true);
            cb->setGmem(gmem);
            if (run) cb->enablePassLog(run == 1 ? 64 : 80, 64);
            CHECK(cb->draw(flatProgram(), pass, wholeDraw(6), Bindings{}, Bindings{}));
            CHECK(cb->draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{}));
            CHECK(cb->blit(*t, 0, render::BlitRect{0, 0, 16, 16}, *u, 0, render::BlitRect{0, 0, 16, 16}, false));
            cb->logPasses(0, 0, collect, &lines);
            CHECK(lines.empty());
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            CHECK_EQ(cb->counts().gmemPasses, gmem ? 1u : 0u);
            CHECK(cb->drawTimes().empty());
            if (run == 0) words = cb->streamWords();
            CHECK_EQ(cb->streamWords(), words);
            cb->logPasses(1, 0, collect, &lines);
            cb->logPasses(0, 3, collect, &lines);
            CHECK(lines.empty());
            cb->logPasses(0, 0, collect, &lines);
            CHECK_EQ(lines.size(), run == 1 ? size_t(1) : size_t(0));
            if (lines.empty()) continue;
            const std::string& log = lines[0];
            CHECK(log.find(gmem ? " gmem tiles=1" : " sysmem tiles=0") != std::string::npos);
            CHECK(log.find("draw 64x64") != std::string::npos);
            CHECK(log.find("0:tri_flat/") != std::string::npos);
            CHECK(log.find("1:tri_flat/") != std::string::npos);
            CHECK(log.find("/6v/64x64") != std::string::npos);
            unsigned f = 0;
            unsigned long long s = 0, e = 0, start = 0, end = 0;
            CHECK_EQ(sscanf(log.c_str(), "passlog: f=%u cb=%llu-%llu", &f, &s, &e), 3);
            CHECK_EQ(f, cb->fenceNumber());
            const char* at = strstr(log.c_str(), " p=0/2 pt=");
            CHECK(at && sscanf(at, " p=0/2 pt=%llu-%llu", &start, &end) == 2);
            CHECK(s && start == s + 1 && end == start + 1 && e == end + 3);
            lines.clear();
        }
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

TEST(pass_log_bounds_labels_and_stops_when_the_sink_is_full) {
    Rig r;
    auto t = target(r), u = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    auto cb = r.queue->commandBuffer();
    cb->enablePassLog(0, 0);
    Program p = flatProgram();
    std::string longName = "test\n/" + std::string(200, 'x');
    p.name = longName.c_str();
    for (unsigned i = 0; i < 32; i++) CHECK(cb->draw(p, pass, wholeDraw(6), Bindings{}, Bindings{}));
    CHECK(cb->blit(*t, 0, render::BlitRect{0, 0, 16, 16}, *u, 0, render::BlitRect{0, 0, 16, 16}, false));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    unsigned n = 0;
    cb->logPasses(0, 0, [](const char* s, void* ptr) {
        CHECK(strlen(s) < 880 && !strchr(s, '\n') && strstr(s, "0:test__"));
        CHECK(strstr(s, "~/") && strstr(s, "omitted="));
        ++*static_cast<unsigned*>(ptr);
        return 0;
    }, &n);
    CHECK_EQ(n, 1u);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

TEST(pass_log_discards_the_shared_tail_after_profile_overflow) {
    Rig r;
    auto t = target(r), u = target(r);
    auto cb = r.queue->commandBuffer();
    cb->enablePassLog(0, 0);
    for (unsigned i = 0; i < CommandBuffer::kMaxProfiled + 2; ++i)
        CHECK(cb->blit(*t, 0, render::BlitRect{0, 0, 16, 16}, *u, 0, render::BlitRect{0, 0, 16, 16}, false));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    unsigned n = 0;
    cb->logPasses(0, 0, [](const char* s, void* ptr) {
        CHECK(strstr(s, " copy 16x16 - tiles=0 draws=0"));
        ++*static_cast<unsigned*>(ptr);
        return 1;
    }, &n);
    CHECK_EQ(n, CommandBuffer::kMaxProfiled - 1u);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// Profiling: a stamp at each pass's start and after its tail. The buffer still completes on the fake, and the passes
// are described as they were recorded -- a draw pass of 64 x 64 with two draws, then a 16 x 16 copy
TEST(a_profiled_command_buffer_lists_its_passes) {
    Rig r;
    auto t = target(r), u = target(r);
    RenderPass a;
    a.color0 = t.get();
    auto cb = r.queue->commandBuffer();
    cb->setProfile(true);
    CHECK(cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}));
    CHECK(cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}));
    CHECK(cb->blit(*t, 0, render::BlitRect{0, 0, 16, 16}, *u, 0, render::BlitRect{0, 0, 16, 16}, false));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    const auto p = cb->passTimes();
    CHECK_EQ(p.size(), size_t(2));
    if (p.size() == 2) {
        CHECK(p[0].kind == CommandBuffer::kPassDraw && p[0].width == 64 && p[0].height == 64 && p[0].draws == 2);
        CHECK(p[1].kind == CommandBuffer::kPassCopy && p[1].width == 16 && p[1].draws == 0);
        // (the fake's counter steps once a stamp: each pass's end one after its start, the copy's after the draw's)
        CHECK(p[0].us > 0 && p[1].us > 0);
    }
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// (a measurement, not a rule: how many words a draw adds to its pass, and of which packets -- the per-draw cost on the
// phone is the command processor reading these)
// A second draw of the same state into the same pass writes only what changed: far fewer words than the first, which
// carries the pass's whole state; with dedupRegs off it writes as many. Both buffers complete on the fake, whose checks
// hold each draw's state together, so the registers left out were the ones already holding their values.
TEST(a_draw_in_an_open_pass_leaves_out_registers_already_holding_their_values) {
    Rig r;
    auto t = target(r);
    RenderPass a;
    a.color0 = t.get();
    size_t grew[2][2] = {};
    for (int dedup = 0; dedup < 2; dedup++) {
        render::Options o;
        o.dedupRegs = dedup != 0;
        o.gmem = false;   // (a GMEM pass's draws are gathered off the stream until its end)
        auto cb = r.queue->commandBuffer();
        const size_t at0 = cb->streamWords();
        CHECK(cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}, o));
        const size_t at1 = cb->streamWords();
        CHECK(cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}, o));
        const size_t at2 = cb->streamWords();
        grew[dedup][0] = at1 - at0;
        grew[dedup][1] = at2 - at1;
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
    }
    std::printf("       a draw then the same draw: %zu and %zu words written in full, %zu and %zu deduplicated\n", grew[0][0], grew[0][1],
                grew[1][0], grew[1][1]);
    CHECK(grew[1][1] * 3 < grew[0][1]);   // the second draw, deduplicated: under a third of its full size
    CHECK(grew[0][1] + 64 > grew[0][0] - 64 || grew[0][1] > 300);   // (in full, the second draw is a draw's full size)
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// A command buffer's passes take turns at one record (CommandBuffer::takePass): the pass closed last is kept with its
// streams' memory for the next, so it must start as a new one would -- above all its register shadow empty, or the next
// pass's head would leave out registers as "already holding" what the pass before wrote, with another target. So what
// deduplication saves in a's pass is the same whether a comes first in its buffer (a new record) or after b's pass (b's
// record, recycled), measured as the words with dedupRegs on against off. And the stream's memory goes back to the queue
// at submit: the next command buffer starts empty with room for what the last one wrote.
TEST(a_pass_on_a_recycled_record_starts_as_a_new_one) {
    Rig r;
    auto t = target(r), u = target(r);
    RenderPass a, b;
    a.color0 = t.get();
    b.color0 = u.get();
    size_t fresh[2] = {}, after[2] = {}, last = 0;
    for (int dedup = 0; dedup < 2; dedup++) {
        render::Options o;
        o.dedupRegs = dedup != 0;
        o.gmem = false;
        {
            auto cb = r.queue->commandBuffer();
            const size_t at0 = cb->streamWords();
            CHECK(cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}, o));
            fresh[dedup] = cb->streamWords() - at0;
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
        }
        {
            auto cb = r.queue->commandBuffer();
            CHECK_EQ(cb->streamWords(), 0u);
            CHECK(cb->draw(flatProgram(), b, wholeDraw(), Bindings{}, Bindings{}, o));
            const size_t at1 = cb->streamWords();
            CHECK(cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}, o));   // b's tail, then a's pass
            after[dedup] = cb->streamWords() - at1;
            last = cb->streamWords();
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
        }
    }
    std::printf("       a's pass alone: %zu words in full, %zu deduplicated; after b's: %zu and %zu (b's tail with it)\n", fresh[0],
                fresh[1], after[0], after[1]);
    CHECK(fresh[1] < fresh[0]);   // (deduplication saves something within a pass, or the comparison says nothing)
    CHECK_EQ(after[0] - after[1], fresh[0] - fresh[1]);
    auto next = r.queue->commandBuffer();
    CHECK_EQ(next->streamWords(), 0u);
    CHECK(next->streamCapacity() >= last);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

TEST(the_words_of_a_draw_counted) {
    Rig r;
    auto t = target(r);
    RenderPass a;
    a.color0 = t.get();
    Encoded e(r, flatProgram(), a, wholeDraw());
    CHECK(e.ok);
    std::map<std::string, uint32_t> words;
    const auto& w = e.stream.words();
    uint32_t regs = 0, total = 0;
    for (size_t i = 0; i < w.size();) {
        pm4::Header h = pm4::decode(w[i]);
        if (h.kind == pm4::Header::kRegisters) regs += 1 + h.count;
        else words["opcode " + std::to_string(h.opcode)] += 1 + h.count;
        total += 1 + h.count;
        i += 1 + h.count;
    }
    std::printf("       a draw with its pass start and end: %u words, %u of them register writes", total, regs);
    for (const auto& [k, v] : words) std::printf("; %s %u", k.c_str(), v);
    std::printf("\n");
}

TEST(a_draw_refuses_a_blend_it_cannot_serve) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    auto blendOf = [](uint32_t rgbOp, uint32_t srcRgb, uint32_t dstRgb, uint32_t writeMask = 0xf) {
        Program p = flatProgram();
        p.blend = ColorBlend{true, rgbOp, 0, srcRgb, dstRgb, 1, 0, writeMask};
        return p;
    };
    refused(r, blendOf(0, 15, 0), pass, wholeDraw(), "the source RGB blend factor 15 reads a second source colour, and tri_flat_fs_air writes none ([[color(0), index(1)]])");
    refused(r, blendOf(0, 1, 18), pass, wholeDraw(), "the destination RGB blend factor 18 reads a second source colour, and tri_flat_fs_air writes none ([[color(0), index(1)]])");
    refused(r, blendOf(0, 19, 0), pass, wholeDraw(), "the source RGB blend factor 19: MTLBlendFactor runs 0 to 18");
    refused(r, blendOf(5, 1, 0), pass, wholeDraw(), "blend operation 5: MTLBlendOperation runs Add 0 to Max 4");
    Program mask = flatProgram();
    mask.blend.writeMask = 0x10;
    refused(r, mask, pass, wholeDraw(), "a colour write mask of 16: MTLColorWriteMask has the four bits Red 8, Green 4, Blue 2, Alpha 1");
    Draw d = wholeDraw();
    d.blendColor[2] = std::nanf("");
    refused(r, blendOf(0, 11, 0), pass, d, "a blend colour with a non-finite channel (channel 2)");
    // an integer target does not blend (the FS writes integers: the hand program's integer twin)
    auto u = target(r, 64, 64, kTextureUsageRenderTarget, PixelFormat::kR32Uint);
    RenderPass ints;
    ints.color0 = u.get();
    Program ip = handProgram();
    ip.fs.outputs[0].pad = kElemUint;
    ip.blend = ColorBlend{true, 0, 0, 1, 1, 1, 1, 0xf};
    refused(r, ip, ints, wholeDraw(), "blending into R32Uint: an integer format has no blend (Metal refuses the pipeline too)");
    // ...while the same program with the blend off draws there
    ip.blend.enabled = false;
    Encoded e(r, ip, ints, wholeDraw());
    CHECK(e.ok);
}

// --- textures in the fragment stage: the FS_TEX tables and the prefetch ---------------------------------------------------

namespace {
Program texProgram() { return Program{kernels::tri_color_vs_air, kernels::tri_tex_fs_air, Linkage{}, "tri_tex"}; }

Sampler nearestClamp() {
    Sampler s;
    std::string why;
    CHECK(makeSampler(SamplerDesc{}, &s, &why));
    return s;
}
}  // namespace


#if ARCTURUS_ENGINE_CHIP == 650
namespace {
struct TileTape : FakeGpu {
    std::vector<uint32_t> w;
    int call(uint32_t req, void* data, size_t bytes) override {
        if (req == kGemSubmit) {
            auto& s = *static_cast<MsmGemSubmit*>(data);
            auto bos = reinterpret_cast<const MsmSubmitBo*>(uintptr_t(s.bos));
            auto cmds = reinterpret_cast<const MsmSubmitCmd*>(uintptr_t(s.cmds));
            for (unsigned i = 0; i < s.nr_cmds; ++i) {
                auto c = cmds[i];
                auto ib = memory(bos[c.submit_idx].presumed + c.submit_offset, c.size);
                size_t n = w.size();
                w.resize(n + ib.size() / 4);
                memcpy(&w[n], ib.data(), ib.size());
            }
        }
        return FakeGpu::call(req, data, bytes);
    }
};

// The fake completes events synchronously. Check the producer, address,
// value and location of each wait as if the writes were still pending.
bool tileFences(const std::vector<uint32_t>& w, bool dependent, unsigned blocks = 1) {
    unsigned block = 0;
    using namespace a6xx;
    unsigned tile = 0, mode = 0;
    enum { Start, Clear, Draw, Drain, Store, Reuse, Resolve, Clean, Flush, Wait, Read, Invalidate, Done } state = Start;
    size_t prev = 0, resolve = 0, flush = 0;
    for (size_t i = 0; i < w.size();) {
        auto h = pm4::decode(w[i]);
        if (h.kind == pm4::Header::kBad || i + h.count >= w.size()) return false;
        auto addr = [&](size_t j) { return uint64_t(w[j + 2]) | uint64_t(w[j + 3]) << 32; };
        if (h.kind == pm4::Header::kRegisters && h.reg == REG_A6XX_RB_CCU_CNTL) {
            if (!i || w[prev] != pm4::type7(pm4::kWaitForIdle, 0) || h.count != 1) return false;
            if (mode++ == 0) {
                if (state != Start || w[i + 1] != 0x8a400000) return false;
                state = Clear;
            } else if (state != Done || w[i + 1] != rbCcuCntlSysmem()) return false;
        } else if (h.kind == pm4::Header::kCommand) {
            if (h.opcode == CP_WAIT_REG_MEM) return false;
            if (h.opcode == pm4::kIndirectBuffer) {
                if (state != Draw) return false;
                state = Drain;
            }
            if (h.opcode == pm4::kWaitForIdle && state == Drain) state = Store;
            if (h.opcode == pm4::kWaitForIdle && state == Reuse) state = Clear;
            if (h.opcode == CP_EVENT_WRITE && h.count) {
                const auto e = w[i + 1] & CP_EVENT_WRITE_0_EVENT__MASK;
                if (e == CACHE_INVALIDATE && state == Invalidate) state = Clear;
                if (e == BLIT) {
                    if (state != Clear && state != Store) return false;
                    if (state == Clear) state = Draw;
                    else if (++block < blocks) state = Reuse;
                    else { state = Resolve; block = 0; }
                } else if (e == PC_CCU_RESOLVE_TS) {
                    if (state != Resolve || h.count != 4 || w[i+4] != render::kBlitFlushValue ||
                        (resolve && addr(i) == addr(resolve))) return false;
                    resolve = i;
                    state = Clean;
                } else if (e == PC_CCU_FLUSH_COLOR_TS && state == Clean) {
                    if (h.count != 4 || addr(i) + render::kTableBlitFlushAt != addr(resolve) || w[i+4] != 1) return false;
                    state = Flush;
                } else if (e == CACHE_FLUSH_TS) {
                    if (state != Flush || h.count != 4 || addr(i) + render::kTableBlitFlushAt != addr(resolve) + 4 ||
                        w[i+4] != 2) return false;
                    flush = i;
                    state = Wait;
                }
            } else if (h.opcode == CP_WAIT_MEM_GTE) {
                if (h.count != 4 || (state != Wait && state != Read)) return false;
                size_t source = state == Read ? resolve : flush;
                if (addr(i) != addr(source) || w[i+4] != w[source+4]) return false;
                if (state == Read) state = Invalidate;
                else state = ++tile == 2 ? Done : dependent ? Read : Invalidate;
            }
        }
        prev = i;
        i += 1 + h.count;
    }
    return tile == 2 && mode == 2 && state == Done;
}
} // namespace

TEST(small_tile_does_not_force_unsupported_passes) {
    for (unsigned i = 0; i < 11; ++i) {
        Rig r;
        auto t = target(r, i == 5 ? 449 : 64), other = target(r);
        auto cb = r.queue->commandBuffer();
        cb->setSmallTile(i != 0);
        cb->setGmem(i != 1);
        cb->setGmemMinDraws(32);
        auto p = clearPass(t.get(), 0, 1, 0, 1);
        if (i >= 9) {
            cb->setSmallTileLimits(3, 4);
            p.load = i == 9 ? LoadAction::kLoad : LoadAction::kDontCare;
        }
        if (i == 2) p.load = LoadAction::kLoad;
        if (i == 3) p.store = StoreAction::kDontCare;
        if (i == 4) p.more[0].texture = other.get();
        render::Options opt;
        if (i == 6) cb->setPassMerge(true);
        if (i == 7) opt.gmem = false;
        CHECK(cb->draw(flatProgram(), p, wholeDraw(), {}, {}, opt));
        if (i == 8) {
            p.load = LoadAction::kLoad;
            CHECK(cb->draw(flatProgram(), p, wholeDraw(), {}, {}, opt));
        }
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().smallTiles, 0u);
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

TEST(small_tile_multiblock_drains_each_store_before_reuse_and_polls_before_sampling) {
    for (unsigned n : {2u, 3u}) for (bool late : {false, true}) {
        auto f = std::make_unique<TileTape>();
        auto* tap = f.get();
        Gpu gpu(std::move(f));
        std::string why;
        auto queue = CommandQueue::make(gpu, &why);
        auto cb = queue->commandBuffer();
        cb->setSmallTile(true);
        cb->setSmallTileLimits(n, late ? 2 : 1);
        cb->setGmemBinning(true);
        cb->setGmemMinDraws(32);
        TextureDesc t;
        t.width = 448;
        t.height = n == 2 ? 448 : 640;
        t.format = PixelFormat::kRGBA16Float;
        t.compressed = true;
        t.usage = kTextureUsageRenderTarget | kTextureUsageRead;
        auto first = Texture::make(gpu, t, &why), second = Texture::make(gpu, t, &why);
        Sampler sampler = nearestClamp();
        Bindings fs;
        fs.textures = {first.get()};
        fs.samplers = {&sampler};
        auto d = wholeDraw(6, t.width, t.height);
        CHECK(cb->draw(flatProgram(), clearPass(first.get(), 1, 0, 0, 1), d, {}, {}));
        auto p = clearPass(second.get(), 0, 1, 0, 1);
        if (late) {
            CHECK(cb->draw(flatProgram(), p, d, {}, {}));
            p.load = LoadAction::kLoad;
        }
        CHECK(cb->draw(texProgram(), p, d, {}, fs));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().smallBlocks, n*2);
        CHECK_EQ(cb->counts().smallTiles, 2u);
        CHECK_EQ(tap->stats().faults, 0u);
        const auto& w = tap->w;
        CHECK(tileFences(w, true, n));
        unsigned drains = 0, reuse = 0;
        size_t prev = 0;
        for (size_t i = 0; i < w.size();) {
            auto h = pm4::decode(w[i]);
            auto last = pm4::decode(w[prev]);
            if (w[i] == pm4::type7(pm4::kWaitForIdle, 0) && last.kind == pm4::Header::kCommand &&
                (last.opcode == pm4::kIndirectBuffer || last.opcode == a6xx::CP_EVENT_WRITE)) {
                if (last.opcode == pm4::kIndirectBuffer) ++drains;
                else ++reuse;
                auto bad = w;
                bad[i] = pm4::type7(pm4::kNop, 0);
                CHECK(!tileFences(bad, true, n));
            }
            prev = i;
            i += 1 + h.count;
        }
        CHECK_EQ(drains, 2*n);
        CHECK_EQ(reuse, 2*(n-1));
    }
}

TEST(small_tile_rechecks_late_draws_and_keeps_the_second_attachment) {
    const Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "late_mrt"};
    Program read{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "late_read"};
    read.fs.k.textures[0].fbTarget = 2;
    for (unsigned k = 0; k != 7; ++k) {
        Rig r;
        auto cb = r.queue->commandBuffer();
        cb->setSmallTile(true);
        cb->setSmallTileLimits(2, k == 1 ? 1 : 4);
        cb->setGmemMinDraws(32);
        cb->setGmemBinning(true);
        if (k == 6) cb->setGmemOff(CommandBuffer::kGmemNoShare);
        auto a = target(r, 448, 448, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        auto b = target(r, 448, 448, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kRGBA16Float);
        auto p = clearPass(a.get(), 0, 0, 0, 0);
        p.more[0].texture = b.get();
        p.more[0].load = LoadAction::kLoad;
        p.more[0].store = StoreAction::kStore;
        const auto d = wholeDraw(6,448,448);
        CHECK(cb->draw(flatProgram(), p, d, {}, {}));
        p.load = LoadAction::kLoad;
        CHECK(cb->draw(k == 3 ? mrt : k == 4 ? read : flatProgram(), p, d, {}, {}));
        if (k == 5) {
            Sampler sampler = nearestClamp();
            Bindings fs;
            fs.textures = {b.get()};
            fs.samplers = {&sampler};
            CHECK(cb->draw(texProgram(), p, d, {}, fs));
        }
        if (k == 2) for (unsigned i=0; i<3; ++i) CHECK(cb->draw(flatProgram(), p, d, {}, {}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().smallTiles, unsigned(k == 0));
        CHECK_EQ(r.fake->stats().faults, 0u);
        if (k == 3) CHECK_EQ(r.fake->stats().lastDraw.mrtCount, 2u);
    }
}

TEST(small_tile_late_auxiliary_keeps_full_bins_even_without_direct_fallback) {
    for (bool write : {false, true}) {
        Rig r;
        auto cb = r.queue->commandBuffer();
        cb->setSmallTile(true);
        cb->setSmallTileLimits(2, 4);
        cb->setGmemMinDraws(0);
        cb->setGmemBinning(true);
        auto a = target(r, 448, 448, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kRGBA16Float);
        auto b = target(r, 448, 448, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kRGBA16Float);
        auto p = clearPass(a.get(), 0, 0, 0, 0);
        p.more[0].texture = b.get();
        p.more[0].load = LoadAction::kLoad;
        p.more[0].store = StoreAction::kStore;
        auto d = wholeDraw(6, 448, 448);
        CHECK(cb->draw(flatProgram(), p, d, {}, {}));
        p.load = LoadAction::kLoad;
        Program read{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "late_read"};
        read.fs.k.textures[0].fbTarget = 2;
        const Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "late_mrt"};
        if (write) CHECK(cb->draw(mrt, p, d, {}, {}));
        CHECK(cb->draw(read, p, d, {}, {}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().smallTiles, 0u);
        CHECK_EQ(cb->counts().smallBlocks, 0u);
        CHECK_EQ(cb->counts().gmemPasses, 1u);
        const auto tiles = cb->counts().tiles;
        CHECK(tiles > 2);
        const auto s = r.fake->stats();
        CHECK_EQ(s.tileLoads, tiles);
        CHECK_EQ(s.tileStores, tiles*(1+write));
        CHECK_EQ(s.binData, 0u);
        CHECK_EQ(s.faults, 0u);
    }
}

TEST(small_tile_nineteen_half_targets_keep_auxiliary_contents_and_report_actual_blocks) {
    for (bool enabled : {false, true}) {
        Rig r;
        auto cb = r.queue->commandBuffer();
        cb->setSmallTile(enabled);
        cb->setSmallTileLimits(2, 1);
        cb->setSyncProgLong(1024);
        cb->setGmemOff(CommandBuffer::kGmemNoStatics | CommandBuffer::kGmemFetchWeight);
        cb->setGmemMinDraws(32);
        cb->setGmemBinning(true);
        cb->setGmemTuned(true);
        cb->setProfile(true);
        cb->enableSubmitCost(1);
        std::vector<std::shared_ptr<Texture>> images;
        for (unsigned i=0; i<19; ++i) {
            TextureDesc t;
            t.width = (i & 1) ? 384 : 448;
            t.height = 448;
            t.compressed = true;
            t.format = PixelFormat::kRGBA16Float;
            t.usage = kTextureUsageRenderTarget | kTextureUsageRead;
            std::string why;
            auto a = Texture::make(*r.gpu, t, &why);
            CHECK(a && a->compressed());
            images.push_back(a);
            auto p = clearPass(a.get(), i/32., 0, 0, 1);
            for (unsigned j=0; j<2; ++j) {
                t.format = j ? PixelFormat::kR32Float : PixelFormat::kRGBA16Float;
                t.compressed = false;
                auto aux = Texture::make(*r.gpu, t, &why);
                CHECK(aux && aux->contents());
                std::memset(aux->contents(), 0x5e, aux->bytesPerRow()*t.height);
                p.more[j].texture = aux.get();
                p.more[j].load = LoadAction::kLoad;
                p.more[j].store = StoreAction::kStore;
                images.push_back(aux);
            }
            CHECK(cb->draw(flatProgram(), p, wholeDraw(6,t.width,t.height), {}, {}));
        }
        cb->commit();
        cb->waitUntilCompleted();
        const auto s = r.fake->stats();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(s.faults, 0u);
        CHECK_EQ(cb->counts().smallTiles, enabled ? 19u : 0u);
        CHECK_EQ(cb->counts().smallBlocks, enabled ? 38u : 0u);
        CHECK_EQ(s.draws, enabled ? 38u : 19u);
        CHECK_EQ(s.tileClears, enabled ? 38u : 0u);
        CHECK_EQ(s.tileStores, enabled ? 38u : 0u);
        CHECK_EQ(s.tileLoads, 0u);
        CHECK_EQ(s.binData, 0u);
        for (unsigned i=0; i<19; ++i) {
            const auto& m = cb->submitCost()->passes[i];
            if (!enabled) CHECK(!m.smallReason);
            else {
                CHECK(m.smallReason && !std::strcmp(m.smallReason, "taken"));
                CHECK_EQ(m.smallAttached, 7);
                CHECK_EQ(m.smallCleared, 1);
                CHECK_EQ(m.smallNeeded, 1);
            }
            for (unsigned j=1; j<=2; ++j) {
                const auto& aux = images[3*i+j];
                auto first = static_cast<uint8_t*>(aux->contents());
                CHECK(std::all_of(first, first + aux->bytesPerRow()*448, [](uint8_t b) { return b == 0x5e; }));
            }
        }
    }
}

TEST(small_tile_four_draws_preserve_clear_and_scissor_across_seams) {
    for (unsigned h : {448u, 640u}) {
        Rig r;
        constexpr unsigned w = 448;
        auto a = target(r, w, h, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kRGBA16Float);
        r.fake->setTestShadeRow([](uint8_t* row, uint32_t count, bool) {
            for (; count; --count, row += 8) row[2] += 3;
        }, true, false, true);
        auto cb = r.queue->commandBuffer();
        cb->setSmallTile(true);
        cb->setSmallTileLimits(3, 4);
        cb->setGmemMinDraws(32);
        cb->setGmemBinning(true);
        std::vector<uint8_t> expected(h * a->bytesPerRow(), 0);
        auto p = clearPass(a.get(), 0, 0, 0, 0);
        for (unsigned i = 0; i < 4; ++i) {
            auto d = wholeDraw(6,w,h);
            const Scissor clip{2+i*7, 3+i, w-40, h-32-i*11};
            d.scissor = clip;
            CHECK(cb->draw(flatProgram(), p, d, {}, {}));
            p.load = LoadAction::kLoad;
            for (unsigned y=clip.y; y<clip.y+clip.height; ++y)
                for (unsigned x=clip.x; x<clip.x+clip.width; ++x)
                    expected[y*a->bytesPerRow()+8*x+2] += 3;
        }
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().smallBlocks, h == 448 ? 2u : 3u);
        CHECK_EQ(r.fake->stats().faults, 0u);
        CHECK_EQ(std::memcmp(expected.data(), a->contents(), expected.size()), 0);
    }
}

TEST(small_tile_waits_guard_their_own_resolve_and_the_next_sampler) {
    for (bool read : {false, true}) {
        auto f = std::make_unique<TileTape>();
        auto* tap = f.get();
        Gpu gpu(std::move(f));
        std::string why;
        auto queue = CommandQueue::make(gpu, &why);
        auto cb = queue->commandBuffer();
        cb->setSmallTile(true);
        cb->setGmemBinning(true);
        cb->setGmemTuned(true);
        cb->setGmemMinDraws(32);
        TextureDesc t;
        t.width = t.height = 256;
        t.format = PixelFormat::kBGRA8Unorm;
        t.compressed = true;
        t.usage = kTextureUsageRenderTarget | kTextureUsageRead;
        auto first = Texture::make(gpu, t, &why), second = Texture::make(gpu, t, &why);
        Sampler sampler = nearestClamp();
        Bindings fs;
        if (read) {
            fs.textures = {first.get()};
            fs.samplers = {&sampler};
        }
        auto d = wholeDraw(6, 256, 256);
        CHECK(cb->draw(flatProgram(), clearPass(first.get(), 1, 0, 0, 1), d, {}, {}));
        CHECK(cb->draw(read ? texProgram() : flatProgram(), clearPass(second.get(), 0, 1, 0, 1), d, {}, fs));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().smallTiles, 2u);
        CHECK_EQ(tap->stats().faults, 0u);
        const auto& w = tap->w;
        CHECK(tileFences(w, read));
        for (size_t i = 0; i < w.size();) {
            auto h = pm4::decode(w[i]);
            if (h.kind == pm4::Header::kCommand && h.opcode == a6xx::CP_WAIT_MEM_GTE) {
                auto bad = w;
                bad[i+2] ^= 4; // same number of waits but polling the wrong word
                CHECK(!tileFences(bad, read));
                bad = w;
                bad[i+4] = 0;
                CHECK(!tileFences(bad, read));
                bad = w;
                bad[i] = pm4::type7(pm4::kNop, h.count);
                CHECK(!tileFences(bad, read));
            }
            if (w[i] == pm4::type7(pm4::kWaitForIdle, 0) && i+1 < w.size() &&
                (pm4::decode(w[i+1]).reg == a6xx::REG_A6XX_RB_CCU_CNTL ||
                 pm4::decode(w[i+1]).opcode == a6xx::CP_SKIP_IB2_ENABLE_GLOBAL)) {
                auto bad = w;
                bad[i] = pm4::type7(pm4::kNop, 0);
                CHECK(!tileFences(bad, read));
            }
            i += 1 + h.count;
        }
    }
}
#endif
TEST(colour_trace_pairs_two_passes_without_logging_addresses_or_changing_commands) {
    Rig r;
    auto t = target(r), u = target(r), s = target(r, 8, 8, kTextureUsageRead);
    Sampler sampler = nearestClamp();
    Bindings fs;
    fs.textures = {s.get()};
    fs.samplers = {&sampler};
    s->logColourTag(4);
    size_t words = 0;
    for (int run = 0; run < 2; ++run) {
        auto cb = r.queue->commandBuffer();
        if (run) cb->enableColourLog(64, 64);
        else cb->enablePassLog(64, 64);
        for (auto target : {t.get(), u.get()}) {
            RenderPass p;
            p.color0 = target;
            CHECK(cb->draw(texProgram(), p, wholeDraw(6), Bindings{}, fs));
        }
        cb->commit();
        cb->waitUntilCompleted();
        if (!run) words = cb->streamWords();
        CHECK_EQ(words, cb->streamWords());
        std::vector<std::string> lines;
        cb->logPasses(0, 0, [](const char* text, void* out) {
            static_cast<std::vector<std::string>*>(out)->emplace_back(text);
            return 1;
        }, &lines);
        CHECK_EQ(lines.size(), size_t(2));
        for (size_t i = 0; i < lines.size(); ++i) {
            const std::string tag = " n1 t0=#" + std::to_string(s->resourceId()) + "B2:" +
                                    std::to_string(uint32_t(s->format())) + ":4:8x8]";
            CHECK_EQ(lines[i].find(tag) != std::string::npos, run != 0);
            if (run) CHECK(lines[i].find(i == 0 ? "B1:" : "B3:") != std::string::npos);
        }
    }
}

// The cost trace counts even draws beyond the ordinary log's 16/128 limits.
// Only the three heaviest rectangles are listed. Ties stay in submission order.
TEST(pass_cost_ranks_late_draws_without_changing_streams_or_waits) {
    Rig r;
    auto t = target(r), u = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    Program p = flatProgram();
    const uint64_t words = p.fs.k.numWords;
    for (bool gmem : {false, true}) {
        size_t recorded = 0;
        for (unsigned mode : {0u, 1u, 2u}) {
            auto cb = r.queue->commandBuffer();
            cb->setGmem(gmem);
            cb->enablePassLog(0, 0, false, mode != 0);
            for (unsigned i = 0; i < 134; ++i) {
                Draw d = wholeDraw();
                if (i < 130) d.scissor = Scissor{8, 4, 2, 2};
                if (i == 130) d.scissor = Scissor{0, 0, 32, 32};
                if (i == 131) d.scissor = Scissor{0, 0, 16, 32};
                if (i == 132) d.passSelection = (uint64_t(137) << 24) | (4u << 8) | 'Q';
                CHECK(cb->draw(p, pass, d, Bindings{}, Bindings{}));
            }
            RenderPass other;
            other.color0 = u.get();
            other.load = LoadAction::kClear;
            other.store = StoreAction::kDontCare;
            CHECK(cb->draw(p, other, wholeDraw(), Bindings{}, Bindings{}));
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            if (!mode) recorded = cb->streamWords();
            CHECK_EQ(cb->streamWords(), recorded);
            CHECK(cb->drawTimes().empty());
            std::vector<std::string> lines;
            cb->logPasses(0, mode == 2 ? 134 : 0, [](const char* s, void* ctx) {
                static_cast<std::vector<std::string>*>(ctx)->emplace_back(s);
                return 1;
            }, &lines);
            CHECK_EQ(lines.size(), mode == 2 ? 1u : 2u);
            if (lines.empty()) continue;
            const std::string& line = lines[0];
            CHECK(line.size() < 880 && has(line, "draws=134"));
            if (!mode) {
                CHECK(!has(line, "est_wp=") && has(line, " 0:tri_flat/") && !has(line, " 132:tri_flat/"));
                continue;
            }
            const unsigned pixels = 130 * 4 + 1024 + 512 + 2 * 4096;
            CHECK(line.find("clip_px=" + std::to_string(pixels) + " est_wp=" + std::to_string(words * pixels) +
                            " in=0/0/0 out=1/0/0") != std::string::npos);
            CHECK(line.find(" 132:tri_flat/") < line.find(" 133:tri_flat/"));
            CHECK(line.find(" 133:tri_flat/") < line.find(" 130:tri_flat/"));
            CHECK(has(line, " 130:tri_flat/") && has(line, " omitted=131"));
            CHECK(line.find("64x64@137.4Q:wp=" + std::to_string(words * 4096) + ",in=0/0/0") != std::string::npos);
            CHECK(gmem ? has(line, " lscr=1/1/0/0") : !has(line, " lscr="));
            if (lines.size() == 2) {
                CHECK(has(lines[1], "draws=1 ") && has(lines[1], " clip_px=4096 "));
                CHECK(gmem ? has(lines[1], " lscr=0/0/1/0") : !has(lines[1], " lscr="));
            }
        }
    }
    CHECK_EQ(r.fake->stats().faults, 0u);
}

TEST(submit_trace_tags_colour_reuse_sampler_dependencies_and_real_tails_without_extra_gpu_work) {
    Rig r;
    auto a = target(r), b = target(r);
    Sampler sampler = nearestClamp();
    Bindings fs;
    fs.textures = {a.get()};
    fs.samplers = {&sampler};
    static std::vector<std::string> lines;
    auto emit = [](const char* text) { lines.emplace_back(text); };
    size_t baseline = 0;
    for (unsigned mode : {0u, 1u, 2u}) {
        lines.clear();
        auto cb = r.queue->commandBuffer();
        cb->setProfile(true);
        cb->setGmem(false);
        if (mode) cb->enableSubmitCost();
        RenderPass pass;
        pass.color0 = a.get();
        CHECK(cb->draw(flatProgram(), pass, wholeDraw(), {}, {}));
        pass.color0 = b.get();
        CHECK(cb->draw(texProgram(), pass, wholeDraw(6), {}, fs));
        pass.color0 = a.get();
        pass.load = LoadAction::kClear;
        CHECK(cb->draw(flatProgram(), pass, wholeDraw(), {}, {}));
        if (mode == 2) {
            for (unsigned i = 0; i < CommandBuffer::kMaxProfiled; ++i)
                CHECK(cb->blit(*a, 0, render::BlitRect{0,0,16,16}, *b, 0, render::BlitRect{0,0,16,16}, false));
        }
        CHECK(!cb->logSubmitPasses(emit));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        if (mode == 0) baseline = cb->streamWords();
        if (mode != 1) {
            CHECK(!cb->logSubmitPasses(emit));
            CHECK(lines.empty());
            continue;
        }
        CHECK_EQ(cb->streamWords(), baseline);
        CHECK(cb->logSubmitPasses(emit));
        CHECK_EQ(lines.size(), 3u);
        if (lines.size() != 3) continue;
        CHECK(lines[0].find(" p=0/3 k=0 64x64 d=1") != std::string::npos);
        CHECK(lines[0].find(" prev=0 src=0 ls=11 x=0 end=3!") != std::string::npos);
        CHECK(lines[1].find(" prev=0 src=1 ls=11 x=0 end=3!") != std::string::npos);
        CHECK(lines[2].find(" prev=1 src=0 ls=21 x=0 end=7!") != std::string::npos);
        CHECK(cb->drawTimes().empty());
    }
    CHECK_EQ(r.fake->stats().faults, 0u);
}

TEST(pass_cost_counts_sampled_slots_and_only_final_tile_operations) {
    Rig r;
    r.fake->addSurface(7, 64, 64, 256, 0x42475241u);
    TextureDesc d;
    d.format = PixelFormat::kBGRA8Unorm;
    d.width = d.height = 64;
    d.usage = kTextureUsageRenderTarget | kTextureUsageRead;
    std::string why;
    auto surface = Texture::wrapSurface(*r.gpu, 7, d, &why);
    CHECK(surface);
    if (!surface) return;
    auto t = target(r);
    Sampler sampler = nearestClamp();
    Bindings fs;
    fs.textures = {surface.get(), surface.get()}; // only slot zero is sampled
    fs.samplers = {&sampler};
    // Ask for dual recording. The single draw chooses sysmem despite a GMEM plan.
    for (unsigned minDraws : {32u, 0u}) {
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(minDraws);
        cb->enablePassLog(64, 64, false, true);
        RenderPass pass;
        pass.color0 = t.get();
        CHECK(cb->draw(texProgram(), pass, wholeDraw(6), {}, fs));
        pass.color0 = surface.get();
        CHECK(cb->draw(flatProgram(), pass, wholeDraw(), {}, {}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        std::vector<std::string> lines;
        cb->logPasses(0, 0, [](const char* s, void* ctx) {
            static_cast<std::vector<std::string>*>(ctx)->emplace_back(s);
            return 1;
        }, &lines);
        CHECK_EQ(lines.size(), 2u);
        if (lines.size() != 2) continue;
        CHECK(has(lines[0], " in=1/0/1 out=1/0/0") && has(lines[0], ",in=1/0/1"));
        CHECK(has(lines[1], " in=0/0/0 out=1/0/1") && !has(lines[1], "omitted="));
        CHECK(minDraws ? has(lines[0], "sysmem") && !has(lines[0], " lscr=") : has(lines[0], " lscr=1/1/0/0"));
    }
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// (a measurement, not a rule: what a draw costs this machine's processor, the encoding the window server pays for every
// draw on the phone -- some 30 us there on a big core (metal_fps=1's "draw calls by processor"); ARCTURUS_ENGINE_BENCH=N
// runs N rounds. Three shapes: one program over and over; a textured one; and two programs taking turns, so that every
// draw carries its program's whole state, as CoreAnimation's draws mostly do)
// A pass in tiles keeps each draw's state in draw-state groups (CommandBuffer::appendGrouped), which the command processor
// runs only for a draw it does not skip -- a tile its visibility stream says the draw misses. So a group must hold all of
// its registers, not what changed since the draw before: the draw before may not have been drawn. The fake leaves out
// draws of each tile as the hardware would (setSkipInTiles) and hashes what every draw it draws finds -- every register,
// both stages' loads. Each drawn draw must find what the same draw finds in the same tile when the state is inline in the
// draws' words (kGmemInlineState) and nothing is skipped: two programs taking turns, one textured, viewports that differ,
// and draws joined to the one before with the same static state, which write fewer registers.
TEST(draws_in_tiles_left_out_leave_the_next_one_drawn_its_whole_state) {
    using namespace a6xx;
    std::vector<FakeGpu::DrawSeen> seen[2];
    uint32_t groupsSet[2] = {}, skipped[2] = {};
    uint64_t staticGroupsSet = 0, staticOverlaps = 0;
    for (int mode = 0; mode < 2; mode++) {   // 0: inline, nothing skipped; 1: grouped, draws 1, 2 and 4 of each tile skipped
        Rig r;
        auto t = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        auto tex = target(r, 64, 64, kTextureUsageRead);
        Sampler smp = nearestClamp();
        RenderPass a;
        a.color0 = t.get();
        Bindings fsb;
        fsb.textures = {tex.get()};
        fsb.samplers = {&smp};
        render::Options o;
        o.gmemBinning = true;
        r.fake->setVscVisible(~0u);
        if (mode == 1) r.fake->setSkipInTiles(0x16u);
        auto cb = r.queue->commandBuffer();
        if (mode == 0) cb->setGmemOff(CommandBuffer::kGmemInlineState);
        const Program fp = flatProgram(), tp = texProgram();
        for (int i = 0; i < 9; i++) {
            const bool textured = (i % 3) == 1;
            Draw d = wholeDraw(6, 1125, 2436);
            if (i == 4) d.viewport = Viewport{0, 0, 500, 300, 0, 1};
            CHECK(cb->draw(textured ? tp : fp, a, d, Bindings{}, textured ? fsb : Bindings{}, o));
        }
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto st = r.fake->stats();
        CHECK_EQ(st.faults, 0u);
        if (st.faults) std::printf("       %s\n", st.lastFault.c_str());
        CHECK_EQ(cb->counts().gmemPasses, 1u);
        seen[mode] = r.fake->drawsSeen();
        groupsSet[mode] = st.groupsSet;
        skipped[mode] = st.skippedDraws;
        if (mode == 1) {
            staticGroupsSet = drawstats::builtBy[7].exchange(0);
            staticOverlaps = drawstats::staticOverlap.exchange(0);
        } else {
            drawstats::builtBy[7].exchange(0);
            drawstats::staticOverlap.exchange(0);
        }
    }
    CHECK_EQ(groupsSet[0], 0u);
    CHECK(groupsSet[1] > 0);
    // (the grouped run's static state in groups of its own -- set at least once for each program -- and never a register of
    // them among the draws' other words)
    CHECK(staticGroupsSet >= 2);
    CHECK_EQ(staticOverlaps, uint64_t(0));
    CHECK_EQ(skipped[0], 0u);
    CHECK(skipped[1] > 0);
    CHECK(!seen[0].empty() && !seen[1].empty());
    CHECK_EQ(seen[0].size(), seen[1].size() + skipped[1]);
    size_t matched = 0, differ = 0;
    for (const FakeGpu::DrawSeen& b : seen[1]) {
        for (const FakeGpu::DrawSeen& x : seen[0]) {
            if (x.tile != b.tile || x.draw != b.draw) continue;
            matched++;
            if (x.state != b.state) {
                if (differ++ == 0) {
                    // (the first that differs, said register by register)
                    std::printf("       tile %u draw %u differs:", b.tile, b.draw);
                    for (const auto& [reg, v] : x.regs) {
                        if ((reg >= 0x0c00 && reg < 0x0d00) || reg == 0xa81c || reg == 0xa81d || reg == 0xa983 || reg == 0xa984) continue;
                        auto it = b.regs.find(reg);
                        if (it == b.regs.end()) std::printf(" %#x=%#x(not set)", reg, v);
                        else if (it->second != v) std::printf(" %#x=%#x(%#x)", reg, v, it->second);
                    }
                    for (const auto& [reg, v] : b.regs) {
                        if (x.regs.find(reg) == x.regs.end()) std::printf(" %#x(only grouped)=%#x", reg, v);
                    }
                    std::printf("\n");
                }
            }
        }
    }
    CHECK_EQ(matched, seen[1].size());
    CHECK_EQ(differ, size_t(0));
}

// The same, as CoreAnimation draws: several programs and blendings taking turns at random -- each its own static group
// (CommandBuffer::OpenPass::statics), set again and again by its address -- and draws left out at random, many seeds of
// it; against the same words with nothing left out, so that every address is the same in both. An untextured draw's
// texture registers are whatever the last textured draw run in the tile left: not compared.
TEST(draws_of_many_static_states_left_out_at_random_leave_each_drawn_one_its_whole_state) {
    using namespace a6xx;
    const Program fp = flatProgram(), tp = texProgram();
    Program fpb = fp, tpb = tp;
    fpb.blend.enabled = tpb.blend.enabled = true;
    fpb.blend.srcRgb = tpb.blend.srcRgb = 1;
    fpb.blend.dstRgb = tpb.blend.dstRgb = 7;   // (OneMinusSourceAlpha)
    fpb.blend.srcAlpha = tpb.blend.srcAlpha = 1;
    fpb.blend.dstAlpha = tpb.blend.dstAlpha = 7;
    const Program* programs[4] = {&fp, &tp, &fpb, &tpb};
    size_t failing = 0;
    for (uint32_t seed = 1; seed <= 40 && failing == 0; seed++) {
        std::vector<FakeGpu::DrawSeen> seen[2];
        uint32_t skipped = 0;
        uint32_t mask = 0;
        bool texturedDraw[40] = {};
        for (int mode = 0; mode < 2; mode++) {
            uint32_t rng = seed * 2654435761u;
            auto next = [&]() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; };
            mask = next() | 1u;
            Rig r;
            auto t = target(r, 828, 1792, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
            auto tex = target(r, 64, 64, kTextureUsageRead);
            Sampler smp = nearestClamp();
            RenderPass a;
            a.color0 = t.get();
            Bindings fsb;
            fsb.textures = {tex.get()};
            fsb.samplers = {&smp};
            render::Options o;
            o.gmemBinning = true;
            r.fake->setVscVisible(~0u);
            if (mode == 1) r.fake->setSkipInTiles(mask);
            // (both grouped, the same words: only what the tiles leave out differs, so every address is the same in both)
            auto cb = r.queue->commandBuffer();
            for (int i = 0; i < 40; i++) {
                const Program& pr = *programs[next() % 4];
                const bool textured = &pr == &tp || &pr == &tpb;
                texturedDraw[i] = textured;
                Draw d = wholeDraw(6, 828, 1792);
                if (next() % 5 == 0) d.viewport = Viewport{0, double(next() % 900), 828, 400, 0, 1};
                CHECK(cb->draw(pr, a, d, Bindings{}, textured ? fsb : Bindings{}, o));
            }
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            const auto st = r.fake->stats();
            CHECK_EQ(st.faults, 0u);
            if (st.faults) std::printf("       %s\n", st.lastFault.c_str());
            seen[mode] = r.fake->drawsSeen();
            if (mode == 1) skipped = st.skippedDraws;
        }
        CHECK_EQ(seen[0].size(), seen[1].size() + skipped);
        auto ignored = [&](uint32_t reg, uint32_t draw) {
            return (reg >= 0x0c00 && reg < 0x0d00) || reg == 0xa81c || reg == 0xa81d || reg == 0xa983 || reg == 0xa984 ||
                   (draw < 40 && !texturedDraw[draw] && reg >= REG_A6XX_SP_FS_TEX_SAMP && reg < REG_A6XX_SP_FS_TEX_CONST + 2);
        };
        auto same = [&](const FakeGpu::DrawSeen& x, const FakeGpu::DrawSeen& b) {
            if (x.state == b.state) return true;
            for (const auto& [reg, v] : x.regs) {
                if (ignored(reg, x.draw)) continue;
                auto it = b.regs.find(reg);
                if (it == b.regs.end() || it->second != v) return false;
            }
            for (const auto& [reg, v] : b.regs) {
                if (!ignored(reg, b.draw) && x.regs.find(reg) == x.regs.end()) return false;
            }
            return true;
        };
        for (const FakeGpu::DrawSeen& b : seen[1]) {
            for (const FakeGpu::DrawSeen& x : seen[0]) {
                if (x.tile != b.tile || x.draw != b.draw || same(x, b)) continue;
                if (failing++ == 0) {
                    std::printf("       seed %u mask %#x: tile %u draw %u differs:", seed, mask, b.tile, b.draw);
                    for (const auto& [reg, v] : x.regs) {
                        if ((reg >= 0x0c00 && reg < 0x0d00) || reg == 0xa81c || reg == 0xa81d || reg == 0xa983 || reg == 0xa984) continue;
                        auto it = b.regs.find(reg);
                        if (it == b.regs.end()) std::printf(" %#x=%#x(not set)", reg, v);
                        else if (it->second != v) std::printf(" %#x=%#x(%#x)", reg, v, it->second);
                    }
                    for (const auto& [reg, v] : b.regs) {
                        if (x.regs.find(reg) == x.regs.end()) std::printf(" %#x(only grouped)=%#x", reg, v);
                    }
                    std::printf("\n");
                }
            }
        }
    }
    CHECK_EQ(failing, size_t(0));
}

// Static groups against none (kGmemNoStatics): the same CoreAnimation-like draws -- programs, blendings and a vertex
// descriptor's fetch taking turns at random, viewports moved, in a binned pass of many tiles -- leave every drawn draw
// of every tile the same registers either way, but for those holding addresses (tables, groups, uploads: each mode
// allocates its own) and an untextured draw's texture registers.
TEST(static_groups_leave_each_draw_the_registers_it_has_without_them) {
    using namespace a6xx;
    const Program fp = flatProgram(), tp = texProgram(), ap = attrProgram();
    Program fpb = fp, tpb = tp, apb = ap;
    fpb.blend.enabled = tpb.blend.enabled = apb.blend.enabled = true;
    fpb.blend.srcRgb = tpb.blend.srcRgb = apb.blend.srcRgb = 1;
    fpb.blend.dstRgb = tpb.blend.dstRgb = apb.blend.dstRgb = 7;
    fpb.blend.srcAlpha = tpb.blend.srcAlpha = apb.blend.srcAlpha = 1;
    fpb.blend.dstAlpha = tpb.blend.dstAlpha = apb.blend.dstAlpha = 7;
    const Program* programs[6] = {&fp, &tp, &fpb, &tpb, &ap, &apb};
    size_t failing = 0;
    std::map<uint32_t, uint32_t> differ;   // register -> draws it differed in
    for (uint32_t seed = 1; seed <= 20; seed++) {
        std::vector<FakeGpu::DrawSeen> seen[2];
        bool texturedDraw[60] = {};
        for (int mode = 0; mode < 2; mode++) {
            uint32_t rng = seed * 2654435761u;
            auto next = [&]() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; };
            Rig r;
            auto t = target(r, 828, 1792, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
            auto tex = target(r, 64, 64, kTextureUsageRead);
            Sampler smp = nearestClamp();
            std::string why;
            auto vb = newBuffer(*r.gpu, 64 * 12, &why);
            RenderPass a;
            a.color0 = t.get();
            Bindings fsb;
            fsb.textures = {tex.get()};
            fsb.samplers = {&smp};
            Bindings vsb;
            vsb.buffers = {Binding{vb.get(), 0}};
            render::Options o;
            o.gmemBinning = true;
            r.fake->setVscVisible(~0u);
            auto cb = r.queue->commandBuffer();
            cb->setGmemOff(mode == 0 ? 0u : uint32_t(CommandBuffer::kGmemNoStatics));
            for (int i = 0; i < 60; i++) {
                const Program& pr = *programs[next() % 6];
                const bool textured = &pr == &tp || &pr == &tpb;
                const bool attr = &pr == &ap || &pr == &apb;
                texturedDraw[i] = textured;
                Draw d = wholeDraw(6, 828, 1792);
                if (next() % 5 == 0) d.viewport = Viewport{0, double(next() % 900), 828, 400, 0, 1};
                CHECK(cb->draw(pr, a, d, attr ? vsb : Bindings{}, textured ? fsb : Bindings{}, o));
            }
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            if (cb->status() != CommandBuffer::kCompleted) std::printf("       mode %d: %s | %s\n", mode, cb->error().c_str(), r.fake->stats().lastFault.c_str());
            CHECK_EQ(r.fake->stats().faults, 0u);
            seen[mode] = r.fake->drawsSeen();
        }
        CHECK_EQ(seen[0].size(), seen[1].size());
        for (size_t k = 0; k < seen[0].size() && k < seen[1].size(); k++) {
            const FakeGpu::DrawSeen &x = seen[0][k], &b = seen[1][k];
            if (x.tile != b.tile || x.draw != b.draw) { failing++; continue; }
            auto ignoredTex = [&](uint32_t reg) { return x.draw < 60 && !texturedDraw[x.draw] && reg >= REG_A6XX_SP_FS_TEX_SAMP && reg < REG_A6XX_SP_FS_TEX_CONST + 2; };
            for (const auto& [reg, v] : x.regs) {
                if (ignoredTex(reg)) continue;
                auto it = b.regs.find(reg);
                if (it == b.regs.end() || it->second != v) differ[reg]++;
            }
            for (const auto& [reg, v] : b.regs) {
                if (!ignoredTex(reg) && x.regs.find(reg) == x.regs.end()) differ[reg | 0x80000000u]++;
            }
        }
    }
    std::printf("       registers that differed (count of drawn draws; 0x8... only without statics):");
    for (const auto& [reg, n] : differ) std::printf(" %#x:%u", reg, n);
    std::printf("\n");
    CHECK_EQ(failing, size_t(0));
}

// (a profiler preloaded into the test samples only between these: the encoding, not the fake GPU's run of it)
extern "C" void hakios_bench_mark(int encoding) __attribute__((weak));
TEST(the_cost_of_a_draw_on_this_machine) {
    Rig r;
    auto t = target(r, 828, 1792);
    auto tex = target(r, 256, 256, kTextureUsageRead);
    Sampler smp = nearestClamp();
    RenderPass a;
    a.color0 = t.get();
    Bindings fsb;
    fsb.textures = {tex.get()};
    fsb.samplers = {&smp};
    const char* env = getenv("ARCTURUS_ENGINE_BENCH");
    const int rounds = env != nullptr ? atoi(env) : 3;
    const int draws = 100;
    const Program fp = flatProgram(), tp = texProgram();
    // in memory, and in tiles (binned: the draws' state in draw-state groups, CommandBuffer::appendGrouped)
    for (int shape = 0; shape < 6; shape++) {
        render::Options o;
        o.gmem = shape >= 3;
        o.gmemBinning = shape >= 3;
        double best = 1e30;
        for (int round = 0; round < rounds; round++) {
            auto cb = r.queue->commandBuffer();
            const auto t0 = std::chrono::steady_clock::now();
            if (hakios_bench_mark != nullptr) hakios_bench_mark(1);
            for (int i = 0; i < draws; i++) {
                const bool textured = shape % 3 == 1 || (shape % 3 == 2 && (i & 1));
                CHECK(cb->draw(textured ? tp : fp, a, wholeDraw(6, 828, 1792), Bindings{}, textured ? fsb : Bindings{}, o));
            }
            if (hakios_bench_mark != nullptr) hakios_bench_mark(0);
            const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / draws;
            best = std::min(best, us);
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
        }
        std::printf("       %s, %s: %.2f us a draw at best (%d draws a buffer, %d rounds)\n",
                    (const char*[]){"one program", "a textured one", "two taking turns"}[shape % 3], shape >= 3 ? "in tiles" : "in memory", best,
                    draws, rounds);
    }
}

// A draw whose program and pass are the last draw's leaves their state out (CommandBuffer::draw's staticKey), and one
// whose program is not takes it all again: in one pass tri_flat, tri_tex, tri_tex end with the GPU holding tri_tex's
// prefetch and outputs, as a pass of tri_tex alone does (left out by the pass alone, the second would keep tri_flat's)
TEST(a_draw_like_the_last_leaves_out_its_program_and_pass_state) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    auto tex = target(r, 4, 4, kTextureUsageRead);
    Sampler smp = nearestClamp();
    RenderPass pass;
    pass.color0 = t.get();
    Bindings fsb;
    fsb.textures = {tex.get()};
    fsb.samplers = {&smp};
    const Program tp = texProgram(), fp = flatProgram();
    auto run = [&](std::initializer_list<const Program*> list) {
        auto cb = r.queue->commandBuffer();
        for (const Program* p : list) CHECK(cb->draw(*p, pass, wholeDraw(6), Bindings{}, p == &tp ? fsb : Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        return r.fake->stats().lastDraw;
    };
    const auto mixed = run({&fp, &tp, &tp});
    const auto alone = run({&tp});
    CHECK_EQ(mixed.prefetchCount, alone.prefetchCount);
    CHECK_EQ(mixed.prefetchCmd[0], alone.prefetchCmd[0]);
    CHECK_EQ(mixed.renderComponents, alone.renderComponents);
    CHECK_EQ(mixed.fsRenderComponents, alone.fsRenderComponents);
    CHECK_EQ(mixed.spFsMrtReg, alone.spFsMrtReg);
    CHECK_EQ(mixed.mrtFormat, alone.mrtFormat);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// A compressed texture (TextureDesc::compressed, UBWC): its rows are what replace and read see, and the first draw that
// samples it after they changed copies them in by the 2D engine (the fake faults on a UBWC texture sampled before a
// copy wrote it); a second draw copies nothing, and after another replace the next draw copies again (the twin)
TEST(a_compressed_texture_is_copied_in_before_a_draw_samples_it_after_its_rows_changed) {
    Rig r;
    auto t = target(r);
    TextureDesc cd;
    cd.format = PixelFormat::kBGRA8Unorm;
    cd.width = 256;
    cd.height = 64;
    cd.usage = kTextureUsageRead;
    cd.compressed = true;
    std::string why;
    auto ct = Texture::make(*r.gpu, cd, &why);
    if (ct == nullptr && why.find("this build has none") != std::string::npos) {
        std::printf("       (no Mesa in this build: %s; the compressed copy-in did not run)\n", why.c_str());
        return;
    }
    CHECK(ct != nullptr);
    if (ct == nullptr) { std::printf("       %s\n", why.c_str()); return; }
    CHECK(ct->compressed() && ct->contents() == nullptr && ct->staging() != nullptr);
    std::vector<uint8_t> rows(256 * 64 * 4), back(rows.size());
    for (size_t i = 0; i < rows.size(); i++) rows[i] = uint8_t(i * 7);
    CHECK(ct->replace(0, 0, 256, 64, rows.data(), 256 * 4, &why));
    CHECK(ct->read(0, 0, 256, 64, back.data(), 256 * 4, &why) && back == rows);
    Sampler smp = nearestClamp();
    RenderPass pass;
    pass.color0 = t.get();
    Bindings fsb;
    fsb.textures = {ct.get()};
    fsb.samplers = {&smp};
    auto copiesFor = [&](int draws) {
        const uint32_t before = r.fake->stats().ubwcCopies;
        auto cb = r.queue->commandBuffer();
        for (int i = 0; i < draws; i++) CHECK(cb->draw(texProgram(), pass, wholeDraw(6), Bindings{}, fsb));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        return r.fake->stats().ubwcCopies - before;
    };
    CHECK_EQ(copiesFor(2), 1u);
    CHECK_EQ(copiesFor(1), 0u);
    CHECK(ct->replace(0, 0, 16, 16, rows.data(), 256 * 4, &why));
    CHECK_EQ(copiesFor(1), 1u);
    CHECK_EQ(r.fake->stats().faults, 0u);
    if (r.fake->stats().faults) std::printf("       %s\n", r.fake->stats().lastFault.c_str());
}

TEST(apple3_high_texture_slots_keep_samplers_and_buffers_separate) {
    using namespace a6xx;
    if (kChipId != 0x06050002u) return;
    Rig r;
    auto t = target(r), a = target(r, 4, 4, kTextureUsageRead), b = target(r, 8, 8, kTextureUsageRead);
    Sampler smp = nearestClamp();
    RenderPass pass;
    pass.color0 = t.get();
    const Draw d = wholeDraw(6);
    const bool saved = compilerSetApple3(false);
    for (const auto& [v, f] : {std::pair{16u, 0u}, {0u, 30u}, {30u, 30u}}) {
        Program p = texProgram();
        p.vs = kernels::tri_vtex_vs_air;
        // This test checks the packet's descriptor ranges, not shader execution.
        p.vs.k.numIbos = p.vs.k.numSsbos = 31;
        auto bind = [&](Stage& s, const Texture* tex, unsigned slot, Bindings& bound) {
            if (slot) {
                s.k.textures[slot] = s.k.textures[0];
                s.k.textures[0] = {};
            }
            s.k.numTextureSlots = slot + 1;
            s.k.numSamp = std::max(slot + 1, 16u);
            s.k.samplerMask = 1u << 15;
            bound.textures.resize(slot + 1);
            bound.textures[slot] = tex;
            bound.samplers.resize(16);
            bound.samplers[15] = &smp;
        };
        Bindings vb, fb;
        std::string why;
        const auto scratch = newBuffer(*r.gpu, 256, &why);
        CHECK(scratch);
        if (!scratch) continue;
        vb.buffers.assign(31, Binding{scratch.get(), 0});
        bind(p.vs, a.get(), v, vb);
        bind(p.fs, b.get(), f, fb);
        p.fs.prefetch[0].texId = f;
        p.fs.prefetch[0].sampId = 15;
        compilerSetApple3(false);
        CHECK(!Encoded(r, p, pass, d, {}, vb, fb).ok);
        compilerSetApple3(true);
        Encoded e(r, p, pass, d, {}, vb, fb);
        if (!e.ok) std::printf("wide: %s\n", e.error.c_str());
        CHECK(e.ok);
        if (!e.ok) continue;
        auto baseOf = [&](uint32_t reg) {
            return (uint64_t(e.reg(reg)) | (uint64_t(e.reg(reg + 1)) << 32)) - e.table->gpuAddress();
        };
        const uint64_t ft = baseOf(REG_A6XX_SP_FS_TEX_CONST), fs = baseOf(REG_A6XX_SP_FS_TEX_SAMP);
        const uint64_t vt = baseOf(REG_A6XX_SP_VS_TEX_CONST), vs = baseOf(REG_A6XX_SP_VS_TEX_SAMP);
        CHECK(ft >= render::kTableVsAt + 31*64 && ft + (f+1)*64 <= fs && fs+16*16 <= vt);
        CHECK(vt + (v+1)*64 <= vs && vs+16*16 <= render::kTableBytes);
        CHECK_EQ(e.reg(REG_A6XX_SP_FS_TEX_COUNT), f+1);
        CHECK_EQ(e.reg(REG_A6XX_SP_VS_TEX_COUNT), v+1);
        if (ft > render::kTableBytes - (f+1)*64 || vt > render::kTableBytes - (v+1)*64 ||
            vs > render::kTableBytes-16*16 || fs > render::kTableBytes-16*16) continue;
        CHECK(memcmp(e.tableWords() + ft/4 + 16*f, b->sampledDescriptor().dword, 64) == 0);
        CHECK(memcmp(e.tableWords() + vt/4 + 16*v, a->sampledDescriptor().dword, 64) == 0);
        CHECK(memcmp(e.tableWords() + fs/4 + 4*15, smp.words, 16) == 0);
        CHECK(memcmp(e.tableWords() + vs/4 + 4*15, smp.words, 16) == 0);
        const uint32_t zero[16] = {};
        if (f) CHECK(memcmp(e.tableWords() + ft/4, zero, 64) == 0);
        if (v) CHECK(memcmp(e.tableWords() + vt/4, zero, 64) == 0);
        const TexConst last = bufferIbo(scratch->gpuAddress(), uint32_t(scratch->length()/4));
        CHECK(memcmp(e.tableWords() + render::kTableVsAt/4 + 30*16, last.dword, 64) == 0);
        CHECK_EQ(Raw(r).submit(e.stream.words()), 0);
        CHECK_EQ(r.fake->stats().faults, 0u);
        if (r.fake->stats().faults) std::printf("wide: %s\n", r.fake->stats().lastFault.c_str());
        auto invalid = p;
        invalid.fs.k.numTextureSlots = 32;
        CHECK(!Encoded(r, invalid, pass, d, {}, vb, fb).ok);
        invalid = p;
        invalid.vs.k.samplerMask = 1u << 16;
        CHECK(!Encoded(r, invalid, pass, d, {}, vb, fb).ok);
    }
    compilerSetApple3(saved);
}

TEST(a_draw_samples_a_texture_through_the_fs_prefetch) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    auto tex = target(r, 4, 4, kTextureUsageRead);
    Sampler smp = nearestClamp();
    RenderPass pass;
    pass.color0 = t.get();
    Bindings fsb;
    fsb.textures = {tex.get()};
    fsb.samplers = {&smp};
    Encoded e(r, texProgram(), pass, wholeDraw(6), render::Options{}, Bindings{}, fsb);
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    // the prefetch, as literals: COUNT 1 (the FS reads its perspective barycentric, so no IJ_WRITE_DISABLE) and ENDOFQUAD
    // (0x10: an implicit-level sample needs its quads whole, compiler.cpp: needsQuadHelpers), then the command: src 0,
    // sampler 0, texture 0, dst r0.z (2) << 16, wrmask 0xf << 22, TEX_PREFETCH_SAM (1) << 29
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_PREFETCH_CNTL), 0x11u);
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_PREFETCH_CMD), 0x23c20000u);
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_PREFETCH_CNTL + 1), 0x23c20000u);   // ...in the same pkt4 as the CNTL
    // the tables in the pass's FS part, the counts in the registers
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_TEX_COUNT), 1u);
    const uint64_t texAt = uint64_t(e.reg(REG_A6XX_SP_FS_TEX_CONST)) | uint64_t(e.reg(REG_A6XX_SP_FS_TEX_CONST + 1)) << 32;
    const uint64_t sampAt = uint64_t(e.reg(REG_A6XX_SP_FS_TEX_SAMP)) | uint64_t(e.reg(REG_A6XX_SP_FS_TEX_SAMP + 1)) << 32;
    CHECK_EQ(texAt, e.table->gpuAddress() + render::kTableFsAt);
    CHECK_EQ(sampAt, e.table->gpuAddress() + render::kTableFsAt + 16 * 64);
    TexConst want = tex->sampledDescriptor();
    CHECK(memcmp(e.tableWords() + render::kTableFsAt / 4, want.dword, sizeof want.dword) == 0);
    CHECK(memcmp(e.tableWords() + (render::kTableFsAt + 16 * 64) / 4, smp.words, 16) == 0);
    CHECK_EQ((e.reg(REG_A6XX_SP_FS_CONFIG) & A6XX_SP_FS_CONFIG_NTEX__MASK) >> A6XX_SP_FS_CONFIG_NTEX__SHIFT, 1u);
    CHECK_EQ((e.reg(REG_A6XX_SP_FS_CONFIG) & A6XX_SP_FS_CONFIG_NSAMP__MASK) >> A6XX_SP_FS_CONFIG_NSAMP__SHIFT, 1u);
    // the two SB6_FS_TEX loads by CP_LOAD_STATE6_FRAG: samplers (ST6_SHADER, 1 unit) and textures (ST6_CONSTANTS, 1 unit)
    bool sampLoad = false, texLoad = false;
    for (size_t i = e.find(CP_LOAD_STATE6_FRAG); i != size_t(-1); i = e.find(CP_LOAD_STATE6_FRAG, i + 1)) {
        uint32_t w0 = e.stream.words()[i + 1];
        if (((w0 & CP_LOAD_STATE6_0_STATE_BLOCK__MASK) >> CP_LOAD_STATE6_0_STATE_BLOCK__SHIFT) != SB6_FS_TEX) continue;
        uint32_t type = (w0 & CP_LOAD_STATE6_0_STATE_TYPE__MASK) >> CP_LOAD_STATE6_0_STATE_TYPE__SHIFT;
        uint32_t units = (w0 & CP_LOAD_STATE6_0_NUM_UNIT__MASK) >> CP_LOAD_STATE6_0_NUM_UNIT__SHIFT;
        sampLoad |= type == ST6_SHADER && units == 1 && e.stream.words()[i + 2] == uint32_t(sampAt);
        texLoad |= type == ST6_CONSTANTS && units == 1 && e.stream.words()[i + 2] == uint32_t(texAt);
    }
    CHECK(sampLoad && texLoad);
    // through the command buffer, the fake judging the tables and the prefetch
    auto cb = drawOnce(r, texProgram(), pass, wholeDraw(6), render::Options{}, Bindings{}, fsb);
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().lastDraw.fsTextureCount, 1u);
    CHECK_EQ(r.fake->stats().lastDraw.fsSamplerCount, 1u);
    CHECK_EQ(r.fake->stats().lastDraw.prefetchCount, 1u);
    CHECK_EQ(r.fake->stats().lastDraw.prefetchCmd[0], 0x23c20000u);
    // a draw without textures writes the count 0 (and no prefetch)
    Encoded f(r, flatProgram(), pass, wholeDraw());
    CHECK_EQ(f.reg(REG_A6XX_SP_FS_TEX_COUNT), 0u);
    CHECK_EQ(f.reg(REG_A6XX_SP_FS_PREFETCH_CNTL) & A6XX_SP_FS_PREFETCH_CNTL_COUNT__MASK, 0u);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// --- textures in the vertex stage: the VS_TEX tables ----------------------------------------------------------------------

TEST(a_draw_samples_a_texture_in_the_vertex_stage) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    auto tex = target(r, 4, 1, kTextureUsageRead);
    auto other = target(r, 4, 1, kTextureUsageRead);
    Sampler smp = nearestClamp();
    RenderPass pass;
    pass.color0 = t.get();
    const Program p{kernels::tri_vtex_vs_air, kernels::tri_color_fs_air, Linkage{}, "tri_vtex"};
    const Draw d = wholeDraw(6);   // as triangles: the fake runs no points (the phone's probe 9vt draws them)
    Bindings vsb;
    vsb.textures = {tex.get()};
    vsb.samplers = {&smp};
    Encoded e(r, p, pass, d, render::Options{}, vsb, Bindings{});
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    // the VS's tables past the FS's in the pass's FS part, the count in its register, the FS's count 0
    CHECK_EQ(e.reg(REG_A6XX_SP_VS_TEX_COUNT), 1u);
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_TEX_COUNT), 0u);
    const uint64_t texAt = uint64_t(e.reg(REG_A6XX_SP_VS_TEX_CONST)) | uint64_t(e.reg(REG_A6XX_SP_VS_TEX_CONST + 1)) << 32;
    const uint64_t sampAt = uint64_t(e.reg(REG_A6XX_SP_VS_TEX_SAMP)) | uint64_t(e.reg(REG_A6XX_SP_VS_TEX_SAMP + 1)) << 32;
    CHECK_EQ(texAt, e.table->gpuAddress() + render::kTableFsAt + 16 * 64 + 16 * 16);
    CHECK_EQ(sampAt, texAt + 16 * 64);
    // the descriptor is the bound texture's and not its twin's (same size and format, another address)
    TexConst want = tex->sampledDescriptor(), twin = other->sampledDescriptor();
    CHECK(memcmp(want.dword, twin.dword, sizeof want.dword) != 0);
    CHECK(memcmp(e.tableWords() + (texAt - e.table->gpuAddress()) / 4, want.dword, sizeof want.dword) == 0);
    CHECK(memcmp(e.tableWords() + (sampAt - e.table->gpuAddress()) / 4, smp.words, 16) == 0);
    CHECK_EQ((e.reg(REG_A6XX_SP_VS_CONFIG) & A6XX_SP_VS_CONFIG_NTEX__MASK) >> A6XX_SP_VS_CONFIG_NTEX__SHIFT, 1u);
    // the two SB6_VS_TEX loads go by CP_LOAD_STATE6_GEOM, none by _FRAG
    bool sampLoad = false, texLoad = false;
    for (size_t i = e.find(CP_LOAD_STATE6_GEOM); i != size_t(-1); i = e.find(CP_LOAD_STATE6_GEOM, i + 1)) {
        uint32_t w0 = e.stream.words()[i + 1];
        if (((w0 & CP_LOAD_STATE6_0_STATE_BLOCK__MASK) >> CP_LOAD_STATE6_0_STATE_BLOCK__SHIFT) != SB6_VS_TEX) continue;
        uint32_t type = (w0 & CP_LOAD_STATE6_0_STATE_TYPE__MASK) >> CP_LOAD_STATE6_0_STATE_TYPE__SHIFT;
        uint32_t units = (w0 & CP_LOAD_STATE6_0_NUM_UNIT__MASK) >> CP_LOAD_STATE6_0_NUM_UNIT__SHIFT;
        sampLoad |= type == ST6_SHADER && units == 1 && e.stream.words()[i + 2] == uint32_t(sampAt);
        texLoad |= type == ST6_CONSTANTS && units == 1 && e.stream.words()[i + 2] == uint32_t(texAt);
    }
    CHECK(sampLoad && texLoad);
    // with the VS group switched off the fake must refuse the draw (no SP_VS_TEX_COUNT): its rule is not vacuous
    render::Options off;
    off.vsTextures = false;
    auto bad = drawOnce(r, p, pass, d, off, vsb, Bindings{});
    CHECK(bad->status() != CommandBuffer::kCompleted || r.fake->stats().faults != 0);
    expectRefusal(r.fake->stats().lastFault, "SP_VS_TEX_COUNT not written in this submission: the draw would sample the last owner's texture table");
    // through a command buffer on a rig of its own, the fake judging the VS tables
    Rig r2;
    auto t2 = target(r2);
    auto tex2 = target(r2, 4, 1, kTextureUsageRead);
    RenderPass pass2;
    pass2.color0 = t2.get();
    Bindings vsb2;
    vsb2.textures = {tex2.get()};
    vsb2.samplers = {&smp};
    auto cb = drawOnce(r2, p, pass2, d, render::Options{}, vsb2, Bindings{});
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r2.fake->stats().lastFault.c_str());
    CHECK_EQ(r2.fake->stats().faults, 0u);
    CHECK_EQ(r2.fake->stats().lastDraw.vsTextureCount, 1u);
    CHECK_EQ(r2.fake->stats().lastDraw.vsSamplerCount, 1u);
    CHECK_EQ(r2.fake->stats().lastDraw.fsTextureCount, 0u);
}

TEST(a_draw_refuses_a_texture_the_fs_cannot_sample) {
    Rig r;
    auto t = target(r);
    auto tex = target(r, 4, 4, kTextureUsageRead);
    auto ints = target(r, 4, 4, kTextureUsageRead, PixelFormat::kR32Uint);
    auto writeOnly = target(r, 4, 4, kTextureUsageWrite);
    Sampler smp = nearestClamp();
    RenderPass pass;
    pass.color0 = t.get();
    auto refusedWith = [&](const Program& p, const Bindings& fsb, const char* want) {
        Encoded e(r, p, pass, wholeDraw(6), render::Options{}, Bindings{}, fsb);
        CHECK(!e.ok);
        expectRefusal(e.error, want);
        auto cb = r.queue->commandBuffer();
        CHECK(!cb->draw(p, pass, wholeDraw(6), Bindings{}, fsb));
        expectRefusal(cb->error(), want);
    };
    // nothing bound at all: the encoder alone refuses the texture slot; a command buffer puts the queue's null texture
    // there (uncommitted, so nothing is submitted); an unbound sampler is the all-zero sampler, in the encoder too
    Bindings none;
    {
        Encoded e(r, texProgram(), pass, wholeDraw(6), render::Options{}, Bindings{}, none);
        CHECK(!e.ok);
        expectRefusal(e.error, "tri_tex_fs_air: no texture bound at index 0");
        auto cb = r.queue->commandBuffer();
        CHECK(cb->draw(texProgram(), pass, wholeDraw(6), Bindings{}, none));
    }
    Bindings noSampler;
    noSampler.textures = {tex.get()};
    {
        Encoded e(r, texProgram(), pass, wholeDraw(6), render::Options{}, Bindings{}, noSampler);
        CHECK(e.ok);
        if (!e.ok) std::printf("       %s\n", e.error.c_str());
    }
    Bindings wrongClass;
    wrongClass.textures = {ints.get()};
    wrongClass.samplers = {&smp};
    refusedWith(texProgram(), wrongClass, "texture 0 is R32Uint (uint); tri_tex_fs_air reads it as texture2d<float>");
    // a texture made without shader-read usage is sampled all the same, as Apple's driver samples it (PosterBoard's
    // downsample_4_frag_lph samples a target it made as a render target only)
    Bindings unreadable;
    unreadable.textures = {writeOnly.get()};
    unreadable.samplers = {&smp};
    {
        Encoded e(r, texProgram(), pass, wholeDraw(6), render::Options{}, Bindings{}, unreadable);
        CHECK(e.ok);
        if (!e.ok) std::printf("       %s\n", e.error.c_str());
    }
    // the prefetch's own slots: a texture index the FS does not declare, a bindless or unknown command
    Bindings ok;
    ok.textures = {tex.get()};
    ok.samplers = {&smp};
    Program p = texProgram();
    p.fs.prefetch[0].texId = 3;
    refusedWith(p, ok, "tri_tex_fs_air's prefetch 0 samples texture 3 with sampler 0: not a texture and a sampler the FS declares");
    p = texProgram();
    p.fs.prefetch[0].bindless = 1;
    refusedWith(p, ok, "tri_tex_fs_air's prefetch 0 is bindless: the textures here are SB6_FS_TEX tables");
    p = texProgram();
    p.fs.prefetch[0].cmd = 0;
    refusedWith(p, ok, "tri_tex_fs_air's prefetch 0 is not a plain sample (TEX_PREFETCH_SAM): no other prefetch is written here");
    CHECK_EQ(r.fake->stats().submits, 0u);
}

namespace {
// the textured draw encoded over a fresh rig, its words to mutate
struct TexTwin {
    explicit TexTwin(const render::Options& o = render::Options{}) : t(target(r)), tex(target(r, 4, 4, kTextureUsageRead)) {
        smp = nearestClamp();
        pass.color0 = t.get();
        fsb.textures = {tex.get()};
        fsb.samplers = {&smp};
        e = std::make_unique<Encoded>(r, texProgram(), pass, wholeDraw(6), o, Bindings{}, fsb);
        CHECK(e->ok);
        words = e->stream.words();
    }
    uint32_t& at(uint32_t reg) {
        size_t i = e->findReg(reg);
        CHECK(i != size_t(-1));
        return words[i == size_t(-1) ? 0 : i];
    }
    std::string fault() { return faultOf(r, words); }
    Rig r;
    std::shared_ptr<Texture> t, tex;
    Sampler smp;
    RenderPass pass;
    Bindings fsb;
    std::unique_ptr<Encoded> e;
    std::vector<uint32_t> words;
};
}  // namespace

TEST(the_fake_refuses_fs_textures_or_a_prefetch_that_do_not_hold_together) {
    using namespace a6xx;
    {
        TexTwin w;
        Raw raw(w.r);
        CHECK_EQ(raw.submit(w.words), 0);
        CHECK_EQ(w.r.fake->stats().lastDraw.prefetchCount, 1u);
    }
    {
        render::Options o;
        o.fsTextures = false;
        TexTwin w(o);
        CHECK(has(w.fault(), "SP_FS_TEX_COUNT not written in this submission"));
    }
    {
        TexTwin w;
        w.at(REG_A6XX_SP_FS_TEX_COUNT) = 2;
        CHECK(has(w.fault(), "the FS's texture descriptors were not loaded from where SP_FS_TEX_CONST points, or not as many as SP_FS_TEX_COUNT says"));
    }
    {
        TexTwin w;
        w.at(REG_A6XX_SP_FS_TEX_SAMP) += 16;
        CHECK(has(w.fault(), "the FS's sampler descriptors were not loaded from where SP_FS_TEX_SAMP points"));
    }
    {
        TexTwin w;
        w.at(REG_A6XX_SP_FS_CONFIG) &= ~A6XX_SP_FS_CONFIG_NSAMP__MASK;
        CHECK(has(w.fault(), "SP_FS_CONFIG names 1 textures and 0 samplers; SP_FS_TEX_COUNT says 1"));
    }
    {
        TexTwin w;
        w.at(REG_A6XX_SP_FS_PREFETCH_CNTL + 1) = spFsPrefetchCmd(0, 0, 1, 2, 0xf, false, TEX_PREFETCH_SAM);
        CHECK(has(w.fault(), "SP_FS_PREFETCH_CMD[0] samples texture 1 with sampler 0: past the loaded tables (1 textures, 1 samplers)"));
    }
    {
        TexTwin w;
        w.at(REG_A6XX_SP_FS_PREFETCH_CNTL + 1) |= A6XX_SP_FS_PREFETCH_CMD_BINDLESS;
        CHECK(has(w.fault(), "is not a plain, non-bindless sample (TEX_PREFETCH_SAM)"));
    }
    {
        TexTwin w;
        w.at(REG_A6XX_SP_FS_PREFETCH_CNTL + 1) &= ~A6XX_SP_FS_PREFETCH_CMD_WRMASK__MASK;
        CHECK(has(w.fault(), "SP_FS_PREFETCH_CMD[0] writes components 0 into register 0x2: nothing, or no register"));
    }
    {
        // the texture's descriptor zeroed in the table after encoding: the prefetch samples a slot nothing is bound at
        TexTwin w;
        memset(static_cast<uint8_t*>(w.e->table->contents()) + render::kTableFsAt, 0, 64);
        CHECK(has(w.fault(), "SP_FS_PREFETCH_CMD[0] samples texture 0, whose descriptor is zero"));
    }
}

// --- depth: a Depth32Float attachment, the depth test, its Clear and its flush ----------------------------------------------

namespace {
std::shared_ptr<Texture> depthTarget(Rig& r, uint32_t w = 64, uint32_t h = 64, uint32_t usage = kTextureUsageRenderTarget) {
    return target(r, w, h, usage, PixelFormat::kDepth32Float);
}
}  // namespace

TEST(a_depth32float_texture_is_tiled_and_an_attachment_only) {
    Rig r;
    auto d = depthTarget(r, 48, 20);
    CHECK(d != nullptr);
    CHECK_EQ(d->bytesPerRow(), 256u);               // 48 * 4 rounded to 64 pixels
    CHECK_EQ(d->buffer()->length(), 8192u);         // 20 rows counted to 32 (the tiled height alignment of 16), 4096-aligned
    uint32_t px = 0;
    std::string why;
    CHECK(!d->replace(0, 0, 1, 1, &px, 4, &why));
    CHECK(has(why, "a Depth32Float texture is tiled (TILE6_3): its bytes are not rows the CPU can address"));
    CHECK(!d->read(0, 0, 1, 1, &px, 4, &why));
    TextureDesc td;
    td.format = PixelFormat::kDepth32Float;
    td.width = td.height = 16;
    td.usage = kTextureUsageRenderTarget | kTextureUsageWrite;
    CHECK(Texture::make(*r.gpu, td, &why) == nullptr);
    CHECK(has(why, "a Depth32Float texture with usage 6: a depth texture is tiled (TILE6_3) and is served as a render target (4), sampled too (5), not stored"));
    // sampled too: its view is the tiled layout, TILE6_3 with TILE_ALL, FMT6_32_FLOAT, at the texture's own address
    {
        using namespace a6xx;
        td.usage = kTextureUsageRenderTarget | kTextureUsageRead;
        auto sd = Texture::make(*r.gpu, td, &why);
        CHECK(sd != nullptr);
        if (sd != nullptr) {
            const TexConst c = sd->sampledDescriptor();
            CHECK_EQ((c.dword[0] & A6XX_TEX_CONST_0_TILE_MODE__MASK) >> A6XX_TEX_CONST_0_TILE_MODE__SHIFT, uint32_t(TILE6_3));
            CHECK((c.dword[3] & A6XX_TEX_CONST_3_TILE_ALL) != 0);
            CHECK_EQ((c.dword[0] & A6XX_TEX_CONST_0_FMT__MASK) >> A6XX_TEX_CONST_0_FMT__SHIFT, uint32_t(FMT6_32_FLOAT));
            CHECK_EQ(uint64_t(c.dword[4]), uint64_t(uint32_t(sd->gpuAddress())));
        }
    }
}

TEST(depth_clamp_keeps_both_z_planes_and_resets_to_clip_on_the_next_draw) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    auto d = depthTarget(r);
    RenderPass pass;
    pass.color0 = t.get();
    Draw dr = wholeDraw();
    dr.viewport.znear = 0.75;  // reversed depth, sorted only for the clamp registers
    dr.viewport.zfar = 0.25;
    for (bool attached : {false, true}) {
        pass.depth = attached ? d.get() : nullptr;
        dr.depth = DepthState{7, attached};  // Always, write when attached, as in the far-plane probe
        for (uint32_t mode : {0u, 1u, 0u}) {
            dr.depthClipMode = mode;
            Encoded e(r, flatProgram(), pass, dr);
            CHECK(e.ok);
            CHECK_EQ(e.reg(REG_A6XX_GRAS_CL_CNTL), mode ? 0xe6u : 0xc0u);
            CHECK_EQ(e.reg(REG_A6XX_GRAS_CL_Z_CLAMP_MIN), fui(0.25f));
            CHECK_EQ(e.reg(REG_A6XX_GRAS_CL_Z_CLAMP_MAX), fui(0.75f));
            CHECK_EQ(e.reg(REG_A6XX_RB_Z_CLAMP_MIN), fui(0.25f));
            CHECK_EQ(e.reg(REG_A6XX_RB_Z_CLAMP_MAX), fui(0.75f));
            CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_CNTL), attached ? (mode ? 0x7fu : 0x5fu) : 0u);
            CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_DEPTH_CNTL), attached ? 1u : 0u);
        }
    }
    dr.depthClipMode = 2;
    Encoded bad(r, flatProgram(), pass, dr);
    CHECK(!bad.ok);
    expectRefusal(bad.error, "depth clip mode 2: MTLDepthClipMode is Clip 0 or Clamp 1");
}

TEST(a_draw_tests_and_writes_depth_through_its_attachment) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    auto d = depthTarget(r);
    RenderPass pass;
    pass.color0 = t.get();
    pass.depth = d.get();
    pass.depthLoad = LoadAction::kClear;
    pass.depthStore = StoreAction::kStore;   // (kept: a depth that outlives its pass is drawn in sysmem, these registers' case)
    pass.clearDepth = 1.0;
    Draw dr = wholeDraw();
    dr.depth = DepthState{1, true};   // Less, write
    Encoded e(r, flatProgram(), pass, dr);
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    // the attachment, as literals: DEPTH6_32 (4), pitch 256 >> 6, layer 16384 >> 6, its base, BASE_GMEM 0
    CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_BUFFER_INFO), 4u);
    CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_BUFFER_PITCH), 4u);
    CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_BUFFER_ARRAY_PITCH), 256u);
    CHECK_EQ(uint64_t(e.reg(REG_A6XX_RB_DEPTH_BUFFER_BASE)) | uint64_t(e.reg(REG_A6XX_RB_DEPTH_BUFFER_BASE + 1)) << 32, d->gpuAddress());
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_DEPTH_BUFFER_INFO), 4u);
    // the test: Z_TEST 1 | Z_WRITE 2 | ZFUNC(Less 1) << 2 | Z_READ 0x40; the GRAS copy; EARLY_Z (no kill)
    CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_CNTL), 0x47u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_DEPTH_CNTL), 1u);
    CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_PLANE_CNTL), 0u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_DEPTH_PLANE_CNTL), 0u);
    // the depth Clear: one CP_BLIT into FMT6_32_FLOAT (74) TILE6_3, R2D_FLOAT32 (4), SOLID_C0 the bits of 1.0f
    size_t blit = e.find(CP_BLIT);
    CHECK(blit != size_t(-1) && e.find(CP_BLIT, blit + 1) == size_t(-1));
    CHECK_EQ(e.reg(REG_A6XX_RB_2D_DST_INFO), 74u | 3u << 8);
    CHECK_EQ(e.reg(REG_A6XX_RB_2D_BLIT_CNTL), 0x04f04a80u);
    CHECK_EQ(e.reg(REG_A6XX_RB_2D_SRC_SOLID_C0), 0x3f800000u);
    CHECK_EQ(uint64_t(e.reg(REG_A6XX_RB_2D_DST)) | uint64_t(e.reg(REG_A6XX_RB_2D_DST + 1)) << 32, d->gpuAddress());
    // through the command buffer: the fake judges the attachment and wants the depth flushed at the end
    auto cb = drawOnce(r, flatProgram(), pass, dr);
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().tiledFills, 1u);
    CHECK_EQ(r.fake->stats().lastDraw.depthCntl, 0x47u);
    CHECK_EQ(r.fake->stats().lastDraw.depthBase, d->gpuAddress());
    // Metal's default depth state with the attachment bound: the test off -- ZFUNC Always (7) alone, LATE_Z
    Encoded off(r, flatProgram(), pass, wholeDraw());
    CHECK(off.ok);
    CHECK_EQ(off.reg(REG_A6XX_RB_DEPTH_CNTL), 7u << 2);
    CHECK_EQ(off.reg(REG_A6XX_GRAS_SU_DEPTH_CNTL), 0u);
    CHECK_EQ(off.reg(REG_A6XX_RB_DEPTH_PLANE_CNTL), uint32_t(A6XX_LATE_Z));
    // a pass that only clears the depth (the colour loads): a pass of its own
    RenderPass depthOnly = pass;
    depthOnly.load = LoadAction::kLoad;
    auto c = r.queue->commandBuffer();
    CHECK(c->clear(depthOnly));
    c->commit();
    c->waitUntilCompleted();
    CHECK(c->status() == CommandBuffer::kCompleted);
    CHECK_EQ(r.fake->stats().tiledFills, 2u);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// A pass of depth alone (a shadow map's; SpringBoard's Siri orb has one): no colour attachment, so the window is the
// depth texture's, the FS's [[color(0)]] is written nowhere (RB_MRT_CONTROL 0, no output register), and the MRT
// registers name the depth texture's memory, which nothing lets them write. The control first: the same draw with a colour attachment writes colour.
TEST(a_pass_of_depth_alone_draws_depth) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    auto d = depthTarget(r);
    RenderPass withColour;
    withColour.color0 = t.get();
    withColour.depth = d.get();
    withColour.depthLoad = LoadAction::kClear;
    withColour.clearDepth = 1.0;
    Draw dr = wholeDraw();
    dr.depth = DepthState{1, true};
    Encoded c(r, flatProgram(), withColour, dr);
    CHECK(c.ok);
    CHECK(c.reg(REG_A6XX_RB_MRT_CONTROL) != 0u);
    CHECK_EQ(uint64_t(c.reg(REG_A6XX_RB_MRT_BASE)) | uint64_t(c.reg(REG_A6XX_RB_MRT_BASE + 1)) << 32, t->gpuAddress());
    RenderPass pass = withColour;
    pass.color0 = nullptr;
    Encoded e(r, flatProgram(), pass, dr);
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    CHECK_EQ(e.reg(REG_A6XX_RB_MRT_CONTROL), 0u);
    CHECK_EQ(uint64_t(e.reg(REG_A6XX_RB_MRT_BASE)) | uint64_t(e.reg(REG_A6XX_RB_MRT_BASE + 1)) << 32, d->gpuAddress());   // never written
    CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_CNTL), 0x47u);
    CHECK_EQ(uint64_t(e.reg(REG_A6XX_RB_DEPTH_BUFFER_BASE)) | uint64_t(e.reg(REG_A6XX_RB_DEPTH_BUFFER_BASE + 1)) << 32, d->gpuAddress());
    // the window is the depth texture's 64 x 64: the scissor's bottom right (63, 63)
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SC_WINDOW_SCISSOR_BR), A6XX_GRAS_SC_WINDOW_SCISSOR_BR_X(63) | A6XX_GRAS_SC_WINDOW_SCISSOR_BR_Y(63));
    auto cb = drawOnce(r, flatProgram(), pass, dr);
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().lastDraw.depthBase, d->gpuAddress());
    CHECK_EQ(r.fake->stats().faults, 0u);
    // with no attachment at all there is nothing to draw into
    RenderPass none;
    Encoded n(r, flatProgram(), none, wholeDraw());
    CHECK(!n.ok);
    expectRefusal(n.error, "a render pass with no attachment at all: nothing to draw into");
}

TEST(a_draw_refuses_a_depth_setup_it_cannot_serve) {
    Rig r;
    auto t = target(r);
    auto d = depthTarget(r);
    auto small = depthTarget(r, 32, 32);
    auto colour = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    Draw dr = wholeDraw();
    dr.depth = DepthState{1, true};
    {
        // with no depth attachment the test is not run, as in Metal: drawn, with the depth test and writes off
        using namespace a6xx;
        Encoded e(r, flatProgram(), pass, dr);
        CHECK(e.ok);
        CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_CNTL), 0u);
        CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_DEPTH_CNTL), 0u);
        CHECK_EQ(e.reg(REG_A6XX_GRAS_SU_DEPTH_PLANE_CNTL), A6XX_GRAS_SU_DEPTH_PLANE_CNTL_Z_MODE(A6XX_EARLY_Z));
    }
    pass.depth = colour.get();
    refused(r, flatProgram(), pass, dr, "a RGBA8Unorm texture as the depth attachment: Depth32Float (252) is served");
    pass.depth = small.get();
    refused(r, flatProgram(), pass, dr, "a 32 x 32 depth attachment (level 0) beside a 64 x 64 colour attachment (level 0): a depth attachment smaller than the colour leaves pixels without one");
    pass.depth = d.get();
    Draw bad = dr;
    bad.depth.compare = 8;
    refused(r, flatProgram(), pass, bad, "depth compare function 8: MTLCompareFunction runs Never 0 to Always 7");
    RenderPass far = pass;
    far.depthLoad = LoadAction::kClear;
    far.clearDepth = 2.0;
    refused(r, flatProgram(), far, dr, "a clear depth of 2.000000: Metal's clearDepth is 0 to 1");
    RenderPass swapped;
    swapped.color0 = d.get();
    refused(r, flatProgram(), swapped, wholeDraw(), "a Depth32Float texture as colour attachment 0: a depth format is the depth attachment's");
    // a pass without a draw that clears nothing
    auto cb = r.queue->commandBuffer();
    CHECK(!cb->clear(pass));
    expectRefusal(cb->error(), "a pass without a draw and with load action 1: only a Clear writes anything then");
}

TEST(the_fake_refuses_a_depth_draw_that_does_not_hold_together) {
    using namespace a6xx;
    auto twin = [](const render::Options& o, auto mutate) {
        Rig r;
        auto t = target(r);
        auto d = depthTarget(r);
        RenderPass pass;
        pass.color0 = t.get();
        pass.depth = d.get();
        Draw dr = wholeDraw();
        dr.depth = DepthState{1, true};
        Encoded e(r, flatProgram(), pass, dr, o);
        CHECK(e.ok);
        std::vector<uint32_t> w = e.stream.words();
        mutate(e, w);
        return faultOf(r, w);
    };
    auto none = [](Encoded&, std::vector<uint32_t>&) {};
    {
        render::Options o;
        o.tailDepthFlush = false;
        CHECK(has(twin(o, none), "the depth stays in the CCU: no PC_CCU_FLUSH_DEPTH_TS (4-word) after a draw that writes depth"));
    }
    CHECK(has(twin(render::Options{}, [](Encoded& e, std::vector<uint32_t>& w) { w[e.findReg(REG_A6XX_GRAS_SU_DEPTH_CNTL)] = 0; }),
              "the test enable must agree, and a write needs the test"));
    CHECK(has(twin(render::Options{}, [](Encoded& e, std::vector<uint32_t>& w) { w[e.findReg(REG_A6XX_RB_DEPTH_BUFFER_BASE)] += 64; }),
              "not 4096-aligned, not a multiple of 256 a sample, narrower than the window, or outside every buffer"));
    CHECK(has(twin(render::Options{}, [](Encoded& e, std::vector<uint32_t>& w) { w[e.findReg(REG_A6XX_RB_DEPTH_BUFFER_PITCH)] = 2; }),
              "not 4096-aligned, not a multiple of 256 a sample, narrower than the window, or outside every buffer"));
    CHECK(has(twin(render::Options{}, [](Encoded& e, std::vector<uint32_t>& w) { w[e.findReg(REG_A6XX_GRAS_SU_DEPTH_BUFFER_INFO)] = 0; }),
              "depth format 4 in RB_DEPTH_BUFFER_INFO and 0 in GRAS_SU_DEPTH_BUFFER_INFO"));
    // unmutated, the same stream passes (each refusal above is its mutation's)
    {
        Rig r;
        auto t = target(r);
        auto d = depthTarget(r);
        RenderPass pass;
        pass.color0 = t.get();
        pass.depth = d.get();
        Draw dr = wholeDraw();
        dr.depth = DepthState{1, true};
        Encoded e(r, flatProgram(), pass, dr);
        Raw raw(r);
        CHECK_EQ(raw.submit(e.stream.words()), 0);
        CHECK_EQ(e.tableWords()[render::kTableDepthFlushAt / 4], render::kDepthFlushValue);
    }
}

// --- a texture over an IOSurface: the path to the screen's memory -----------------------------------------------------------

TEST(a_texture_over_an_iosurface_draws_into_the_surfaces_memory) {
    Rig r;
    const uint32_t kBGRA = 0x42475241u, kRGBA = 0x52474241u;
    r.fake->addSurface(7, 64, 64, 256, kBGRA);
    TextureDesc d;
    d.format = PixelFormat::kBGRA8Unorm;
    d.width = d.height = 64;
    d.usage = kTextureUsageRenderTarget | kTextureUsageRead;
    std::string why;
    uint32_t before = r.fake->liveBuffers();
    auto t = Texture::wrapSurface(*r.gpu, 7, d, &why);
    CHECK(t != nullptr);
    if (t == nullptr) {
        std::printf("       %s\n", why.c_str());
        return;
    }
    CHECK_EQ(t->surface(), 7u);
    CHECK_EQ(t->bytesPerRow(), 256u);
    CHECK_EQ(r.fake->liveBuffers(), before + 1);
    // the same surface again: the same buffer, as the kernel hands out the same handle
    auto t2 = Texture::wrapSurface(*r.gpu, 7, d, &why);
    CHECK(t2 != nullptr && t2->buffer() == t->buffer());
    CHECK_EQ(r.fake->liveBuffers(), before + 1);
    // a Clear of it lands in the surface: BGRA in memory, B first
    RenderPass pass;
    pass.color0 = t.get();
    pass.load = LoadAction::kClear;
    pass.clearColor[0] = 0.25;
    pass.clearColor[1] = 0.5;
    pass.clearColor[2] = 0.75;
    pass.clearColor[3] = 1.0;
    auto cb = r.queue->commandBuffer();
    CHECK(cb->clear(pass));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    std::vector<uint8_t> px = r.fake->surfaceBytes(7);
    const uint8_t want[4] = {0xbf, 0x80, 0x40, 0xff};
    bool all = px.size() >= 64 * 256;
    for (uint32_t y = 0; all && y < 64; y++)
        for (uint32_t x = 0; all && x < 64; x++) all = memcmp(px.data() + y * 256 + x * 4, want, 4) == 0;
    CHECK(all);
    // the surface outlives its buffer: both textures and the command buffer that kept it gone, the buffer kept for the
    // next wrap of the surface (the window server wraps its display's page anew every frame) until sixteen others have been
    // wrapped since, then the handle closed once, the pixels kept
    cb.reset();
    const uint32_t withSurface = r.fake->liveBuffers();   // (the queue keeps buffers of its own past a command buffer)
    const Buffer* kept = t->buffer().get();
    t.reset();
    CHECK_EQ(r.fake->liveBuffers(), withSurface);         // the other texture holds the surface's buffer still
    t2.reset();
    CHECK_EQ(r.fake->liveBuffers(), withSurface);         // ... and now the kept ones
    auto t3 = Texture::wrapSurface(*r.gpu, 7, d, &why);
    CHECK(t3 != nullptr && t3->buffer().get() == kept && t3->bytesPerRow() == 256u);   // (from the kept one: no kernel call)
    CHECK_EQ(r.fake->liveBuffers(), withSurface);
    t3.reset();
    for (uint32_t k = 0; k < 16; k++) {
        r.fake->addSurface(20 + k, 64, 64, 256, kBGRA);
        auto o = Texture::wrapSurface(*r.gpu, 20 + k, d, &why);
        CHECK(o != nullptr);
    }
    CHECK_EQ(r.fake->liveBuffers(), withSurface - 1 + 16);   // surface 7's let go, the sixteen others kept
    px = r.fake->surfaceBytes(7);
    CHECK(px.size() >= 4 && memcmp(px.data(), want, 4) == 0);
    // ...and a surface whose rows start at an offset and are 320 bytes apart (64-aligned, not 256-aligned): the Clear
    // lands from the offset on, the bytes before it untouched, the descriptor's PITCHALIGN 0
    r.fake->addSurface(8, 48, 20, 320, kRGBA, 128);
    TextureDesc e;
    e.format = PixelFormat::kRGBA8Unorm;
    e.width = 48;
    e.height = 20;
    e.usage = kTextureUsageRenderTarget | kTextureUsageRead;
    auto o = Texture::wrapSurface(*r.gpu, 8, e, &why);
    CHECK(o != nullptr);
    if (o != nullptr) {
        CHECK_EQ(o->gpuAddress(), o->buffer()->gpuAddress() + 128);
        CHECK_EQ((o->sampledDescriptor().dword[2] & a6xx::A6XX_TEX_CONST_2_PITCHALIGN__MASK) >> a6xx::A6XX_TEX_CONST_2_PITCHALIGN__SHIFT, 0u);
        RenderPass p2;
        p2.color0 = o.get();
        p2.load = LoadAction::kClear;
        p2.clearColor[1] = 1.0;
        p2.clearColor[3] = 1.0;
        auto c2 = r.queue->commandBuffer();
        CHECK(c2->clear(p2));
        c2->commit();
        c2->waitUntilCompleted();
        std::vector<uint8_t> q = r.fake->surfaceBytes(8);
        const uint8_t green[4] = {0, 0xff, 0, 0xff};
        bool rows = true;
        for (uint32_t y = 0; rows && y < 20; y++)
            for (uint32_t x = 0; rows && x < 48; x++) rows = memcmp(q.data() + 128 + y * 320 + x * 4, green, 4) == 0;
        CHECK(rows);
        bool head = true;
        for (uint32_t i = 0; i < 128; i++) head = head && q[i] == 0;
        CHECK(head);
        CHECK_EQ(q[128 + 48 * 4], 0u);   // past the width in the first row: not the texture's
    }
}

// One plane of a '420f' surface as a plain texture (PosterBoard's kernel writes the luma through R8Uint): the plane's rows
// from the offset the caller read off the surface, its own pitch, a format of its element's bytes -- and refused by
// name when the element, the size, the alignment or the memory is wrong.
TEST(a_plane_of_a_two_plane_surface_is_a_texture_of_its_own) {
    using namespace a6xx;
    Rig r;
    const uint32_t k420f = 0x34323066u;
    r.fake->addSurface(13, 64, 64, 128, k420f, 0, 2);
    TextureDesc d;
    d.format = PixelFormat::kR8Uint;
    d.width = d.height = 64;
    d.usage = kTextureUsageWrite;
    std::string why;
    const Texture::PlaneView luma{0, 128, 64, 64, 1}, chroma{128 * 64, 128, 32, 32, 2};
    auto y = Texture::wrapSurfacePlane(*r.gpu, 13, d, luma, &why);
    CHECK(y != nullptr);
    if (y == nullptr) {
        std::fprintf(stderr, "  %s\n", why.c_str());
        return;
    }
    CHECK_EQ(y->gpuAddress(), y->buffer()->gpuAddress());
    CHECK_EQ(y->bytesPerRow(), uint64_t(128));
    TextureDesc c = d;
    c.format = PixelFormat::kRG8Unorm;
    c.width = c.height = 32;
    c.usage = kTextureUsageRead;
    auto uv = Texture::wrapSurfacePlane(*r.gpu, 13, c, chroma, &why);
    CHECK(uv != nullptr);
    if (uv != nullptr) CHECK_EQ(uv->gpuAddress(), uv->buffer()->gpuAddress() + 128 * 64);
    auto refusedWith = [&](const TextureDesc& desc, const Texture::PlaneView& p, const char* want) {
        std::string w;
        CHECK(Texture::wrapSurfacePlane(*r.gpu, 13, desc, p, &w) == nullptr);
        CHECK(has(w, want));
        if (!has(w, want)) std::fprintf(stderr, "  got \"%s\"\n", w.c_str());
    };
    TextureDesc wide = d;
    wide.format = PixelFormat::kRGBA8Unorm;   // (four bytes a pixel over a one-byte plane, the whole width: past the row)
    refusedWith(wide, luma, "a format of the element's bytes, and the plane's size at most");
    TextureDesc big = d;
    big.height = 65;
    refusedWith(big, luma, "the plane's size at most");
    const Texture::PlaneView odd{8, 128, 64, 64, 1}, past{128 * 64 * 2, 128, 64, 64, 1};
    refusedWith(d, odd, "multiples of 64 bytes");
    refusedWith(d, past, "the rows inside the surface");
}

// CoreAnimation's YCbCr8_420_2P (500) over a '420f' surface: one texture of both planes, the luma at the surface's
// offset and the chroma where the caller says, in the descriptor as fdl6_view_init writes NV12 -- FMT
// R8_G8B8_2PLANE_420_UNORM, the chroma pitch in dword 6, its address in 7 and 8 -- and refused when it is not that.
TEST(a_two_plane_surface_is_one_ycbcr_texture) {
    using namespace a6xx;
    Rig r;
    const uint32_t k420f = 0x34323066u, kBGRA = 0x42475241u;
    r.fake->addSurface(11, 64, 64, 128, k420f, 0, 2);
    r.fake->addSurface(12, 64, 64, 128, kBGRA);
    TextureDesc d;
    d.format = PixelFormat::kYCbCr8_420_2P;
    d.width = d.height = 64;
    d.usage = kTextureUsageRead;
    const Texture::SurfacePlane chroma{128 * 64, 128};
    std::string why;
    auto t = Texture::wrapSurface(*r.gpu, 11, d, &why, &chroma);
    CHECK(t != nullptr);
    if (t == nullptr) {
        std::fprintf(stderr, "  %s\n", why.c_str());
        return;
    }
    const TexConst c = t->sampledDescriptor();
    CHECK_EQ((c.dword[0] & A6XX_TEX_CONST_0_FMT__MASK) >> A6XX_TEX_CONST_0_FMT__SHIFT, uint32_t(FMT6_R8_G8B8_2PLANE_420_UNORM));
    CHECK_EQ(c.dword[0] & A6XX_TEX_CONST_0_MIPLVLS__MASK, 0u);
    CHECK_EQ(c.dword[4], uint32_t(t->gpuAddress()));
    CHECK_EQ(c.dword[6], 128u << 8);
    CHECK_EQ(c.dword[7], uint32_t(t->buffer()->gpuAddress() + 128 * 64));
    CHECK_EQ(c.dword[8], uint32_t((t->buffer()->gpuAddress() + 128 * 64) >> 32));
    // refused: no second plane, a one-plane surface, a usage it does not serve, a chroma plane off the end, a texture
    // of its own memory, and a CPU write
    auto refusedWith = [&](uint32_t id, const TextureDesc& desc, const Texture::SurfacePlane* p, const char* want) {
        std::string w;
        CHECK(Texture::wrapSurface(*r.gpu, id, desc, &w, p) == nullptr);
        CHECK(has(w, want));
        if (!has(w, want)) std::fprintf(stderr, "  got \"%s\"\n", w.c_str());
    };
    refusedWith(11, d, nullptr, "with no second plane given");
    refusedWith(12, d, &chroma, "a two-plane '420f' or '420v' surface and its second plane are what it takes");
    TextureDesc rt = d;
    rt.usage = kTextureUsageRead | kTextureUsageRenderTarget;
    refusedWith(11, rt, &chroma, "one level, read by shaders, is what it serves");
    const Texture::SurfacePlane far{128 * 64 * 2, 128};
    refusedWith(11, d, &far, "chroma rows of 128 from 16384");
    CHECK(Texture::make(*r.gpu, d, &why) == nullptr);
    CHECK(has(why, "served over a two-plane IOSurface alone"));
    uint8_t px[4] = {};
    CHECK(!t->replace(0, 0, 0, 1, 1, px, 4, &why));
    CHECK(has(why, "two planes of different sizes"));
}

TEST(a_texture_over_an_iosurface_refuses_what_the_gpu_cannot_take) {
    Rig r;
    const uint32_t kBGRA = 0x42475241u, kRGBA = 0x52474241u;
    r.fake->addSurface(1, 64, 64, 100 * 4 + 12, kBGRA);   // 412-byte rows: not a multiple of 64
    r.fake->addSurface(2, 64, 64, 256, kRGBA);
    r.fake->addSurface(3, 64, 64, 256, kBGRA, 0, 2);
    r.fake->addSurface(4, 64, 64, 256, kBGRA, 0, 1, true);
    r.fake->addSurface(5, 32, 32, 128, kBGRA);
    TextureDesc d;
    d.format = PixelFormat::kBGRA8Unorm;
    d.width = d.height = 64;
    d.usage = kTextureUsageRenderTarget;
    auto refusedWith = [&](uint32_t id, const TextureDesc& desc, const char* want) {
        std::string why;
        CHECK(Texture::wrapSurface(*r.gpu, id, desc, &why) == nullptr);
        CHECK(has(why, want));
        if (!has(why, want)) std::fprintf(stderr, "  got \"%s\"\n", why.c_str());
    };
    refusedWith(99, d, "IOSurface 99: the driver gave no buffer for it: no such surface");
    refusedWith(4, d, "a surface around a program's own memory is not one the GPU takes");
    refusedWith(1, d, "IOSurface 1's rows of 412 bytes from offset 0");
    // a four-byte surface reads in any four-byte colour format, its bytes as they are (an 'RGBA' one as BGRA8Unorm has
    // red and blue the other way round, as on an Apple GPU); a format of another size is refused
    {
        std::string w;
        CHECK(Texture::wrapSurface(*r.gpu, 2, d, &w) != nullptr);
        TextureDesc two = d;
        two.format = PixelFormat::kRG8Unorm;
        refusedWith(2, two, "IOSurface 2's pixel format 1380401729 is not RG8Unorm's");
    }
    refusedWith(3, d, "IOSurface 3 has 2 planes: a single-plane surface is what is served");
    refusedWith(5, d, "a 64 x 64 texture over the 32 x 32 IOSurface 5");
    // a luminance-and-alpha mask surface ('LA08') is RG8Unorm's, and no other format's
    r.fake->addSurface(6, 64, 64, 128, 0x4c413038u);
    TextureDesc la = d;
    la.format = PixelFormat::kRG8Unorm;
    {
        std::string w;
        CHECK(Texture::wrapSurface(*r.gpu, 6, la, &w) != nullptr);
        if (!w.empty()) std::fprintf(stderr, "  %s\n", w.c_str());
    }
    refusedWith(6, d, "IOSurface 6's pixel format 1279340600 is not BGRA8Unorm's");
    TextureDesc z = d;
    z.format = PixelFormat::kDepth32Float;
    refusedWith(5, z, "a depth texture is tiled, a surface's rows are linear");
    // a refused wrap leaves no buffer open (the surface's own was closed again)
    CHECK_EQ(r.fake->liveBuffers(), 0u);
}

// --- indexed and instanced draws ---------------------------------------------------------------------------------------------

namespace {
std::shared_ptr<Buffer> bufferWith(Rig& r, const void* bytes, uint64_t length) {
    std::string why;
    auto b = newBuffer(*r.gpu, length, &why);
    CHECK(b != nullptr);
    if (b != nullptr) memcpy(b->contents(), bytes, length);
    return b;
}
}  // namespace

TEST(an_indexed_draw_is_the_seven_word_form_with_primitive_restart) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    // four 12-byte vertices (tri_attr's layout) and the quad as two triangles through six 16-bit indices
    uint8_t verts[4 * 12] = {};
    auto vb = bufferWith(r, verts, sizeof verts);
    const uint16_t idx16[6] = {0, 1, 2, 2, 1, 3};
    auto ib = bufferWith(r, idx16, sizeof idx16);
    Bindings vsb;
    vsb.buffers = {Binding{vb.get(), 0}};
    Draw d = wholeDraw(6);
    d.indexBuffer = ib.get();
    d.indexType = 0;
    Encoded e(r, attrProgram(), pass, d, render::Options{}, vsb);
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    size_t at = e.find(CP_DRAW_INDX_OFFSET);
    CHECK(at != size_t(-1));
    if (at != size_t(-1)) {
        const auto& w = e.stream.words();
        CHECK_EQ(pm4::decode(w[at]).count, 7u);
        CHECK_EQ(w[at + 1], 0x404u);   // TRILIST 4, DMA 0 << 6, IGNORE_VISIBILITY 0 << 8, INDEX4_SIZE_16_BIT 1 << 10
        CHECK_EQ(w[at + 2], 1u);       // instances
        CHECK_EQ(w[at + 3], 6u);       // indices
        CHECK_EQ(w[at + 4], 0u);       // FIRST_INDX
        CHECK_EQ(uint64_t(w[at + 5]) | uint64_t(w[at + 6]) << 32, ib->gpuAddress());
        CHECK_EQ(w[at + 7], uint32_t(ib->length() / 2));   // MAX_INDICES: what the buffer holds
    }
    CHECK_EQ(e.reg(REG_A6XX_PC_PRIMITIVE_CNTL_0), A6XX_PC_PRIMITIVE_CNTL_0_PRIMITIVE_RESTART);
    CHECK_EQ(e.reg(REG_A6XX_PC_RESTART_INDEX), 0xffffu);
    CHECK_EQ(e.reg(REG_A6XX_VFD_INDEX_OFFSET), 0u);
    auto cb = drawOnce(r, attrProgram(), pass, d, render::Options{}, vsb);
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK(r.fake->stats().lastDraw.indexed);
    // 32-bit indices from an offset, a base vertex: INDEX4_SIZE_32_BIT, the base past the offset, the restart all-ones
    const uint32_t idx32[4] = {9, 0, 1, 2};
    auto ib32 = bufferWith(r, idx32, sizeof idx32);
    Draw d32 = wholeDraw(3);
    d32.indexBuffer = ib32.get();
    d32.indexType = 1;
    d32.indexOffset = 4;
    d32.baseVertex = 1;
    uint8_t five[5 * 12] = {};
    auto vb5 = bufferWith(r, five, sizeof five);
    Bindings vsb5;
    vsb5.buffers = {Binding{vb5.get(), 0}};
    Encoded e32(r, attrProgram(), pass, d32, render::Options{}, vsb5);
    CHECK(e32.ok);
    size_t at32 = e32.find(CP_DRAW_INDX_OFFSET);
    if (at32 != size_t(-1)) {
        const auto& w = e32.stream.words();
        CHECK_EQ(w[at32 + 1], 0x804u);
        CHECK_EQ(uint64_t(w[at32 + 5]) | uint64_t(w[at32 + 6]) << 32, ib32->gpuAddress() + 4);
        CHECK_EQ(w[at32 + 7], 3u);
    }
    CHECK_EQ(e32.reg(REG_A6XX_PC_RESTART_INDEX), 0xffffffffu);
    CHECK_EQ(e32.reg(REG_A6XX_VFD_INDEX_OFFSET), 1u);
    auto cb32 = drawOnce(r, attrProgram(), pass, d32, render::Options{}, vsb5);
    CHECK(cb32->status() == CommandBuffer::kCompleted);
    // an index past what the vertex buffer holds (index 9 + base 1 = vertex 10 of 5) is the fake's to catch: it reads
    // the indices; drawn from offset 0 the 9 is in the draw
    Draw bad = d32;
    bad.indexOffset = 0;
    auto cbBad = drawOnce(r, attrProgram(), pass, bad, render::Options{}, vsb5);
    CHECK(cbBad->status() == CommandBuffer::kError);
    CHECK(has(r.fake->stats().lastFault, "vertex attribute 0: vertex 10's element ends at byte"));
    // a draw without indices leaves restart off
    Encoded plain(r, attrProgram(), pass, wholeDraw(3), render::Options{}, vsb);
    CHECK_EQ(plain.reg(REG_A6XX_PC_PRIMITIVE_CNTL_0), 0u);
}

TEST(signed_base_keeps_the_native_index_buffer_and_checks_non_restart_extrema) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    uint8_t verts[3 * 12] = {};
    auto vb = bufferWith(r, verts, sizeof verts);
    Bindings vsb;
    vsb.buffers = {Binding{vb.get(), 0}};
    // Ignore the prefix, then subtract four from both triangles. A restart marker is never an index.
    const uint16_t idx[] = {0, 4, 6, 5, 0xffff, 5, 4, 6};
    auto ib = bufferWith(r, idx, sizeof idx);
    Draw d = wholeDraw(7);
    d.indexBuffer = ib.get();
    d.indexOffset = 2;
    d.baseVertex = -4;
    d.allowSignedBase = true;
    Encoded e(r, attrProgram(), pass, d, render::Options{}, vsb);
    CHECK(e.ok);
    CHECK_EQ(e.reg(REG_A6XX_VFD_INDEX_OFFSET), 0xfffffffcu);
    size_t at = e.find(CP_DRAW_INDX_OFFSET);
    CHECK(at != size_t(-1));
    if (at != size_t(-1)) {
        const auto& w = e.stream.words();
        CHECK_EQ(uint64_t(w[at + 5]) | uint64_t(w[at + 6]) << 32, ib->gpuAddress() + 2);
        CHECK_EQ(w[at + 4], 0u);
        CHECK_EQ(w[at + 7], uint32_t((ib->length() - 2) / 2));
    }
    CHECK(drawOnce(r, attrProgram(), pass, d, render::Options{}, vsb)->status() == CommandBuffer::kCompleted);
    CHECK(!memcmp(idx, ib->contents(), sizeof idx));
    // A base one higher would fetch vertex 3. A base one lower would wrap vertex 0.
    d.baseVertex = -3;
    CHECK(drawOnce(r, attrProgram(), pass, d, render::Options{}, vsb)->status() == CommandBuffer::kError);
    CHECK(has(r.fake->stats().lastFault, "vertex attribute 0: vertex 3's element ends at byte"));
    d.baseVertex = -5;
    CHECK(drawOnce(r, attrProgram(), pass, d, render::Options{}, vsb)->status() == CommandBuffer::kError);
    CHECK(has(r.fake->stats().lastFault, "vertex index 4 underflows with base vertex -5"));
}

TEST(signed_base_handles_int32_min_and_an_all_restart_draw) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    const uint32_t idx[] = {0x80000002u, 0x80000000u, 0x80000001u, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0x7fffffffu};
    auto ib = bufferWith(r, idx, sizeof idx);
    Draw d = wholeDraw(3);
    d.indexBuffer = ib.get();
    d.indexType = 1;
    d.baseVertex = INT32_MIN;
    d.allowSignedBase = true;
    Program p = handProgram();
    p.vs.k.driverParamsOffsetVec4 = 5;
    Encoded e(r, p, pass, d);
    CHECK(e.ok);
    CHECK_EQ(e.reg(REG_A6XX_VFD_INDEX_OFFSET), 0x80000000u);
    size_t at = e.findLoad(CP_LOAD_STATE6_GEOM, ST6_CONSTANTS, SB6_VS_SHADER);
    CHECK(at != size_t(-1));
    if (at != size_t(-1)) CHECK_EQ(e.stream.words()[at + 5], 0x80000000u);
    CHECK(drawOnce(r, p, pass, d)->status() == CommandBuffer::kCompleted);
    d.indexOffset = 12;
    CHECK(drawOnce(r, p, pass, d)->status() == CommandBuffer::kCompleted);
    d.indexOffset = 16;
    CHECK(drawOnce(r, p, pass, d)->status() == CommandBuffer::kError);
    CHECK(has(r.fake->stats().lastFault, "vertex index 2147483647 underflows with base vertex -2147483648"));
    CHECK(!memcmp(idx, ib->contents(), sizeof idx));
}

TEST(an_indexed_or_instanced_draw_refuses_what_it_cannot_serve) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    uint8_t verts[6 * 12] = {};
    auto vb = bufferWith(r, verts, sizeof verts);
    const uint16_t idx[3] = {0, 1, 2};
    auto ib = bufferWith(r, idx, sizeof idx);
    Bindings vsb;
    vsb.buffers = {Binding{vb.get(), 0}};
    auto refusedWith = [&](const Program& p, const Draw& d, const char* want) {
        Encoded e(r, p, pass, d, render::Options{}, vsb);
        CHECK(!e.ok);
        expectRefusal(e.error, want);
    };
    Draw d = wholeDraw(3);
    d.indexBuffer = ib.get();
    Draw x = d;
    x.indexType = 2;
    refusedWith(attrProgram(), x, "index type 2: MTLIndexType is UInt16 (0) or UInt32 (1)");
    x = d;
    x.indexOffset = 1;
    refusedWith(attrProgram(), x, "an index buffer offset of 1: a multiple of the index size (2) inside the buffer");
    x = d;
    x.vertexCount = ib->length() / 2 + 1;
    refusedWith(attrProgram(), x, ("a draw of " + std::to_string(ib->length() / 2 + 1) + " indices from an index buffer holding " + std::to_string(ib->length() / 2) +
                                   " past its offset").c_str());
    x = d;
    x.baseVertex = -1;
    refusedWith(attrProgram(), x, "a base vertex of -1: a negative one is not served by this draw");
    // per instance: the last instance step past the buffer
    Program inst = attrProgram();
    inst.vertexDescriptor.layouts[0] = VertexLayout{12, VertexStep::kPerInstance, 1};
    Draw many = wholeDraw(3);
    many.instanceCount = 7;
    refusedWith(inst, many, "tri_attr_vs_air: [[attribute(0)]] of instance step 6 ends at byte 80 of buffer 0; 72 are bound");
    // ...while a step rate of 2 over the same 7 instances reads steps 0 to 3: inside
    inst.vertexDescriptor.layouts[0].stepRate = 2;
    Encoded ok(r, inst, pass, many, render::Options{}, vsb);
    CHECK(ok.ok);
    CHECK_EQ(ok.reg(a6xx::REG_A6XX_VFD_DECODE_INSTR) & a6xx::A6XX_VFD_DECODE_INSTR_INSTANCED, a6xx::A6XX_VFD_DECODE_INSTR_INSTANCED);
    CHECK_EQ(ok.reg(a6xx::regVfdDecodeStepRate(0)), 2u);
    size_t at = ok.find(a6xx::CP_DRAW_INDX_OFFSET);
    CHECK(at != size_t(-1) && ok.stream.words()[at + 2] == 7u);
    auto cb = drawOnce(r, inst, pass, many, render::Options{}, vsb);
    CHECK(cb->status() == CommandBuffer::kCompleted);
    CHECK_EQ(r.fake->stats().lastDraw.numInstances, 7u);
}

// --- an indexed constant buffer: an ldc through a UBO descriptor --------------------------------------------------------------

TEST(a_draw_loads_the_ubo_descriptors_an_ldc_reads_through) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    const float xy[6][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, -1}, {1, 1}, {-1, 1}};
    auto pos = bufferWith(r, xy, sizeof xy);
    Program p{kernels::tri_upos_vs_air, kernels::tri_flat_fs_air, Linkage{}, "tri_upos"};
    CHECK_EQ(p.vs.k.numUbos, 1u);
    Bindings vsb;
    vsb.buffers = {Binding{pos.get(), 0}};
    Encoded e(r, p, pass, wholeDraw(6), render::Options{}, vsb);
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    // the load: CP_LOAD_STATE6_GEOM, ST6_UBO, SS6_DIRECT, SB6_VS_SHADER, one unit, then the descriptor: the buffer's
    // address and, above its high bits, its length in vec4 -- the buffer object's whole page (4096 / 16 = 256) is what
    // bufferWith's length is not: the length asked for is 48 bytes, 3 vec4
    bool found = false;
    for (size_t i = e.find(CP_LOAD_STATE6_GEOM); i != size_t(-1); i = e.find(CP_LOAD_STATE6_GEOM, i + 1)) {
        const auto& w = e.stream.words();
        const uint32_t w0 = w[i + 1];
        if (((w0 & CP_LOAD_STATE6_0_STATE_TYPE__MASK) >> CP_LOAD_STATE6_0_STATE_TYPE__SHIFT) != ST6_UBO) continue;
        found = true;
        CHECK_EQ((w0 & CP_LOAD_STATE6_0_STATE_BLOCK__MASK) >> CP_LOAD_STATE6_0_STATE_BLOCK__SHIFT, uint32_t(SB6_VS_SHADER));
        CHECK_EQ((w0 & CP_LOAD_STATE6_0_STATE_SRC__MASK) >> CP_LOAD_STATE6_0_STATE_SRC__SHIFT, uint32_t(SS6_DIRECT));
        CHECK_EQ((w0 & CP_LOAD_STATE6_0_NUM_UNIT__MASK) >> CP_LOAD_STATE6_0_NUM_UNIT__SHIFT, 1u);
        CHECK_EQ(w[i + 4], uint32_t(pos->gpuAddress()));
        CHECK_EQ(w[i + 5], uint32_t(pos->gpuAddress() >> 32) | 3u << 17);
    }
    CHECK(found);
    auto cb = drawOnce(r, p, pass, wholeDraw(6), render::Options{}, vsb);
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().lastDraw.vsUbos, 1u);
    // refused: nothing bound, an offset off a vec4
    Encoded none(r, p, pass, wholeDraw(6));
    CHECK(!none.ok);
    expectRefusal(none.error, "tri_upos_vs_air: no buffer bound at index 0 (a constant buffer it indexes)");
    Bindings off;
    off.buffers = {Binding{pos.get(), 6}};
    Encoded misaligned(r, p, pass, wholeDraw(6), render::Options{}, off);
    CHECK(!misaligned.ok);
    expectRefusal(misaligned.error, "tri_upos_vs_air: buffer 0: offset 6 is not a multiple of 4 inside it");
    // ...and 8, off a vec4 but a multiple of 4, is drawn (probe 9o2)
    Bindings eight;
    eight.buffers = {Binding{pos.get(), 8}};
    Encoded at8(r, p, pass, wholeDraw(6), render::Options{}, eight);
    CHECK(at8.ok);
    CHECK(drawOnce(r, p, pass, wholeDraw(6), render::Options{}, eight)->status() == CommandBuffer::kCompleted);
    // a gap below the highest UBO, which no ldc reads (path_blit_vert_lph's 0 beside its 1 and 2): a descriptor of size 0
    // there, the bound one after it; and the highest itself unbound is still refused by name
    {
        Program gap = p;
        gap.vs.k.numUbos = 2;
        Bindings g;
        g.buffers = {Binding{nullptr, 0}, Binding{pos.get(), 0}};
        Encoded eg(r, gap, pass, wholeDraw(6), render::Options{}, g);
        CHECK(eg.ok);
        if (!eg.ok) std::printf("       %s\n", eg.error.c_str());
        bool seen = false;
        for (size_t i = eg.find(CP_LOAD_STATE6_GEOM); i != size_t(-1); i = eg.find(CP_LOAD_STATE6_GEOM, i + 1)) {
            const auto& w = eg.stream.words();
            if (((w[i + 1] & CP_LOAD_STATE6_0_STATE_TYPE__MASK) >> CP_LOAD_STATE6_0_STATE_TYPE__SHIFT) != ST6_UBO) continue;
            seen = true;
            CHECK_EQ((w[i + 1] & CP_LOAD_STATE6_0_NUM_UNIT__MASK) >> CP_LOAD_STATE6_0_NUM_UNIT__SHIFT, 2u);
            CHECK_EQ(w[i + 4], 0u);
            CHECK_EQ(w[i + 5], 0u);
            CHECK_EQ(w[i + 6], uint32_t(pos->gpuAddress()));
        }
        CHECK(seen);
        Bindings top;
        top.buffers = {Binding{pos.get(), 0}};
        Encoded et(r, gap, pass, wholeDraw(6), render::Options{}, top);
        CHECK(!et.ok);
        expectRefusal(et.error, "tri_upos_vs_air: no buffer bound at index 1 (a constant buffer it indexes)");
    }
    // the fake's twin: a descriptor whose size runs past every buffer
    std::vector<uint32_t> words = e.stream.words();
    for (size_t i = e.find(CP_LOAD_STATE6_GEOM); i != size_t(-1); i = e.find(CP_LOAD_STATE6_GEOM, i + 1)) {
        if (((words[i + 1] & CP_LOAD_STATE6_0_STATE_TYPE__MASK) >> CP_LOAD_STATE6_0_STATE_TYPE__SHIFT) == ST6_UBO) words[i + 5] |= A6XX_UBO_1_SIZE__MASK;
    }
    CHECK(has(faultOf(r, words), "UBO descriptor 0 of the vertex stage: 32767 vec4 at"));
}

// --- a device buffer in a draw: the 3D pipeline's IBO table ------------------------------------------------------------------

TEST(a_pulling_isam_mirrors_the_vertex_ibo_without_changing_the_offset_or_null_view) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    const uint32_t data[48] = {};
    auto pos = bufferWith(r, data, sizeof data);
    Program p{kernels::tri_dpos_vs_air, kernels::tri_flat_fs_air, Linkage{}, "pull"};
    p.vs.k.numTextureSlots = p.vs.k.numSamp = p.vs.k.isamBuffer[0] = 1;
    for (unsigned offset = 0; offset < 64; offset += 4) {
        Bindings vsb;
        vsb.buffers = {Binding{pos.get(), offset}};
        Encoded e(r, p, pass, wholeDraw(6), render::Options{}, vsb);
        CHECK(e.ok);
        if (!e.ok) return;
        uint64_t tex = uint64_t(e.reg(REG_A6XX_SP_VS_TEX_CONST)) | uint64_t(e.reg(REG_A6XX_SP_VS_TEX_CONST + 1)) << 32;
        const uint64_t at = tex - e.table->gpuAddress();
        CHECK(at < e.table->length() - 63);
        if (at >= e.table->length() - 63) return;
        CHECK(!memcmp(e.tableWords() + at / 4, e.tableWords() + render::kTableVsAt / 4, 64));
        auto cb = drawOnce(r, p, pass, wholeDraw(6), render::Options{}, vsb);
        CHECK(cb->status() == CommandBuffer::kCompleted);
    }
    Encoded none(r, p, pass, wholeDraw(6));
    CHECK(none.ok);
}

TEST(a_draw_takes_a_narrow_device_buffer_at_any_offset_and_counts_its_last_word) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    const uint32_t data[64] = {};
    Program p{kernels::tri_dpos_vs_air, kernels::tri_flat_fs_air, Linkage{}, "narrow"};
    for (unsigned length : {190u, 191u, 192u, 193u}) {
        auto pos = bufferWith(r, data, length);
        for (unsigned offset = 0; offset < 8; ++offset) {
            Bindings vsb;
            vsb.buffers = {Binding{pos.get(), offset}};
            p.vs.k.byteSlots = p.vs.k.byteOffsetsUbo = 0;
            Encoded before(r, p, pass, wholeDraw(6), render::Options{}, vsb);
            CHECK_EQ(before.ok, offset % 4 == 0);
            // as the compiler leaves it: the bits' constant buffer pushed past the stage's own constants
            Program q = p;
            q.vs.k.byteSlots = 1;
            q.vs.k.byteOffsetsUbo = 2;
            q.vs.k.numUbos = std::max(q.vs.k.numUbos, 2u);
            const uint32_t at = q.vs.k.constlen;
            q.vs.k.constlen += 4;
            q.vs.k.uboRanges[q.vs.k.numUboRanges++] = KernelUboRange{1, at, 0, 4};
            Encoded e(r, q, pass, wholeDraw(6), render::Options{}, vsb);
            CHECK(e.ok);
            if (!e.ok) { std::fprintf(stderr, "       %s\n", e.error.c_str()); return; }
            const auto want = bufferIbo(pos->gpuAddress() + (offset & ~3u), (length + 3) / 4 - offset / 4);
            CHECK(!memcmp(e.tableWords() + render::kTableVsAt / 4, want.dword, sizeof want.dword));
            unsigned pushed = 0;
            const auto& w = e.stream.words();
            for (size_t i = 0; i < w.size();) {
                const auto head = pm4::decode(w[i]);
                if (head.kind == pm4::Header::kCommand && head.opcode == CP_LOAD_STATE6_GEOM && head.count == 7 && (w[i + 1] & 0x3fff) == at &&
                    (w[i + 1] >> 14 & 3) == ST6_CONSTANTS && (w[i + 1] >> 16 & 3) == SS6_DIRECT && w[i + 4] == (offset & 3)) pushed++;
                i += head.count + 1;
            }
            CHECK_EQ(pushed, 1u);
        }
    }
}

TEST(a_draw_loads_the_3d_ibo_table_an_ldib_reads_through) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    const float xy[6][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, -1}, {1, 1}, {-1, 1}};
    auto pos = bufferWith(r, xy, sizeof xy);
    Program p{kernels::tri_dpos_vs_air, kernels::tri_flat_fs_air, Linkage{}, "tri_dpos"};
    CHECK_EQ(p.vs.k.numSsbos, 1u);
    Bindings vsb;
    vsb.buffers = {Binding{pos.get(), 0}};
    Encoded e(r, p, pass, wholeDraw(6), render::Options{}, vsb);
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    CHECK_EQ(e.reg(REG_A6XX_SP_IBO_COUNT), 1u);
    CHECK_EQ((e.reg(REG_A6XX_SP_VS_CONFIG) & A6XX_SP_CS_CONFIG_NIBO__MASK) >> A6XX_SP_CS_CONFIG_NIBO__SHIFT, 1u);
    CHECK_EQ((e.reg(REG_A6XX_SP_FS_CONFIG) & A6XX_SP_CS_CONFIG_NIBO__MASK) >> A6XX_SP_CS_CONFIG_NIBO__SHIFT, 0u);
    const uint64_t iboAt = uint64_t(e.reg(REG_A6XX_SP_IBO)) | uint64_t(e.reg(REG_A6XX_SP_IBO + 1)) << 32;
    CHECK_EQ(iboAt, e.table->gpuAddress() + render::kTableVsAt);
    // the load: the plain CP_LOAD_STATE6, ST6_SHADER into SB6_IBO, from the table, one unit
    size_t load = e.find(CP_LOAD_STATE6);
    CHECK(load != size_t(-1));
    if (load != size_t(-1)) CHECK_EQ(e.stream.words()[load + 1], loadState6_0(0, ST6_SHADER, SS6_INDIRECT, SB6_IBO, 1));
    TexConst want = bufferIbo(pos->gpuAddress(), uint32_t(pos->length() / 4));
    CHECK(memcmp(e.tableWords() + render::kTableVsAt / 4, want.dword, sizeof want.dword) == 0);
    auto cb = drawOnce(r, p, pass, wholeDraw(6), render::Options{}, vsb);
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().lastDraw.gfxIbos, 1u);
    // a draw without device buffers: the count 0 and no load
    Encoded flat(r, flatProgram(), pass, wholeDraw());
    CHECK_EQ(flat.reg(REG_A6XX_SP_IBO_COUNT), 0u);
    CHECK_EQ(flat.find(CP_LOAD_STATE6), size_t(-1));
    // nothing bound: turnip's null descriptor in the slot, which a load reads as 0 (an unbound buffer the draw never
    // reads -- VFX's prev_next -- must not cost the draw); refused: the two stages at one index with different buffers
    // (one table for both)
    Encoded none(r, p, pass, wholeDraw(6));
    CHECK(none.ok);
    if (!none.ok) std::printf("       %s\n", none.error.c_str());
    // a slot below the highest left unbound (mask_color_fragment's 1): turnip's null descriptor there, the bound one
    // after it; the highest unbound gets the null descriptor as well
    {
        Program gap = p;
        gap.vs.k.numSsbos = 2;
        gap.vs.k.numIbos = 2;
        Bindings g;
        g.buffers = {Binding{nullptr, 0}, Binding{pos.get(), 0}};
        Encoded eg(r, gap, pass, wholeDraw(6), render::Options{}, g);
        CHECK(eg.ok);
        if (!eg.ok) std::printf("       %s\n", eg.error.c_str());
        CHECK_EQ(eg.reg(REG_A6XX_SP_IBO_COUNT), 2u);
        const uint32_t zeros[16] = {};
        CHECK(memcmp(eg.tableWords() + render::kTableVsAt / 4, zeros, sizeof zeros) == 0);
        CHECK(memcmp(eg.tableWords() + render::kTableVsAt / 4 + 16, want.dword, sizeof want.dword) == 0);
        Bindings first;
        first.buffers = {Binding{pos.get(), 0}};
        Encoded et(r, gap, pass, wholeDraw(6), render::Options{}, first);
        CHECK(et.ok);
        if (!et.ok) std::printf("       %s\n", et.error.c_str());
        CHECK_EQ(et.reg(REG_A6XX_SP_IBO_COUNT), 2u);
        CHECK(memcmp(et.tableWords() + render::kTableVsAt / 4 + 16, zeros, sizeof zeros) == 0);
    }
    auto other = bufferWith(r, xy, sizeof xy);
    Program both = p;
    both.fs.k.numSsbos = 1;
    both.fs.k.numIbos = 1;
    Bindings fsb;
    fsb.buffers = {Binding{other.get(), 0}};
    Encoded clash(r, both, pass, wholeDraw(6), render::Options{}, vsb, fsb);
    CHECK(!clash.ok);
    expectRefusal(clash.error, "the vertex and fragment stages bind different device buffers at table slot 0: the 3D pipeline has one IBO table for both");
    // compiled as compileStage does for a program (Program::fsIboBase: the FS's buffers past the VS's), the same two
    // bindings share the table: slot 0 the VS's buffer, slot 1 the FS's [[buffer(0)]]
    {
        Program based = p;
        based.fs.k.numSsbos = 2;
        based.fs.k.numIbos = 2;
        based.fsIboBase = 1;
        Encoded e(r, based, pass, wholeDraw(6), render::Options{}, vsb, fsb);
        CHECK(e.ok);
        if (!e.ok) std::printf("       %s\n", e.error.c_str());
        CHECK_EQ(e.reg(REG_A6XX_SP_IBO_COUNT), 2u);
        const TexConst vsWant = bufferIbo(pos->gpuAddress(), uint32_t(pos->length() / 4));
        const TexConst fsWant = bufferIbo(other->gpuAddress(), uint32_t(other->length() / 4));
        CHECK(memcmp(e.tableWords() + render::kTableVsAt / 4, vsWant.dword, sizeof vsWant.dword) == 0);
        CHECK(memcmp(e.tableWords() + render::kTableVsAt / 4 + 16, fsWant.dword, sizeof fsWant.dword) == 0);
    }
    fsb.buffers = {Binding{pos.get(), 0}};   // the same binding in both: one table entry serves them
    Encoded shared(r, both, pass, wholeDraw(6), render::Options{}, vsb, fsb);
    CHECK(shared.ok);
    CHECK_EQ(shared.reg(REG_A6XX_SP_IBO_COUNT), 1u);
    // the fake's twins: a count past the load, and the descriptor zeroed
    std::vector<uint32_t> words = e.stream.words();
    words[e.findLastReg(REG_A6XX_SP_IBO_COUNT)] = 2;   // (the batch start's static table writes it 0 first)
    CHECK(has(faultOf(r, words), "the 3D IBO descriptors were not loaded into SB6_IBO from where SP_IBO points, or not as many as SP_IBO_COUNT says"));
    memset(static_cast<uint8_t*>(e.table->contents()) + render::kTableVsAt, 0, 64);
    CHECK(has(faultOf(r, e.stream.words()), "IBO 0 is all zeros"));
}

// --- draws into one pass: the command buffer joins a draw to the open pass into the same attachments -------------------------

TEST(draws_into_the_same_attachments_share_one_pass) {
    Rig r;
    auto t = target(r);
    auto other = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    auto run = [&](const std::function<void(CommandBuffer&)>& record) {
        const uint32_t before = r.fake->stats().passes;
        auto cb = r.queue->commandBuffer();
        record(*cb);
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
        return r.fake->stats().passes - before;
    };
    // three draws, one pass (and the tail at submit: the fake faults a submission whose colour stays in the CCU)
    CHECK_EQ(run([&](CommandBuffer& cb) {
                 for (int i = 0; i < 3; i++) CHECK(cb.draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{}));
             }),
             1u);
    CHECK_EQ(r.fake->stats().draws, 3u);
    // another target between them: a pass each time the attachments change
    RenderPass pass2;
    pass2.color0 = other.get();
    CHECK_EQ(run([&](CommandBuffer& cb) {
                 cb.draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{});
                 cb.draw(flatProgram(), pass2, wholeDraw(), Bindings{}, Bindings{});
                 cb.draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{});
             }),
             3u);
    // a Clear asked for by a later draw begins a pass of its own (its fill must not land over the first draw unseen)
    RenderPass cleared = pass;
    cleared.load = LoadAction::kClear;
    CHECK_EQ(run([&](CommandBuffer& cb) {
                 cb.draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{});
                 cb.draw(flatProgram(), cleared, wholeDraw(), Bindings{}, Bindings{});
             }),
             2u);
    // a blit between two draws closes the pass: the blit sees the first draw's colour in memory
    std::string why;
    auto b = newBuffer(*r.gpu, 64, &why);
    CHECK_EQ(run([&](CommandBuffer& cb) {
                 cb.draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{});
                 cb.fill(*b, 0, 64, 7);
                 cb.draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{});
             }),
             2u);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// A command buffer let go of right after its commit is destroyed by the queue's own thread, the queue holding the last
// reference: its buffers go back to the pool then without the queue's lock (taking that lock there hung the window
// server at boot). Fifty such, then one waited for: they all ran, and the pool gave their slabs to the later ones.
TEST(a_command_buffer_released_in_flight_gives_its_buffers_back) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    for (int i = 0; i < 50; i++) {
        auto cb = r.queue->commandBuffer();
        for (int k = 0; k < 3; k++) CHECK(cb->draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{}));
        cb->commit();
    }
    auto last = r.queue->commandBuffer();
    CHECK(last->draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{}));
    last->commit();
    last->waitUntilCompleted();
    CHECK(last->status() == CommandBuffer::kCompleted);
    CHECK(r.fake->liveBuffers() < 40u);   // (each of the 51 made its own slab and stamps without the pool: over 100)
    CHECK_EQ(r.fake->stats().faults, 0u);
}

TEST(draws_take_their_tables_and_programs_from_a_few_buffers_and_upload_changed_words_again) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    // forty draws recorded: a buffer from the kernel for each table and program was 120 of them (now the tables' slab,
    // the passes' counter stamps, which CommandQueue::preferGmem reads, and the two programs' own buffers)
    auto cb = r.queue->commandBuffer();
    const uint32_t before = r.fake->liveBuffers();
    for (int i = 0; i < 40; i++) CHECK(cb->draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{}));
    const uint32_t asked = r.fake->liveBuffers() - before;
    CHECK(asked >= 1 && asked <= 5);
    if (asked > 5) std::printf("       %u buffers for 40 draws\n", asked);
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    // ...and the next command buffer draws the programs from the queue's buffers: none made for them again
    {
        auto again = r.queue->commandBuffer();
        const uint32_t was = r.fake->liveBuffers();
        for (int i = 0; i < 40; i++) CHECK(again->draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{}));
        const uint32_t more = r.fake->liveBuffers() - was;
        CHECK(more + 2 <= asked);
        again->commit();
        again->waitUntilCompleted();
        CHECK(again->status() == CommandBuffer::kCompleted);
    }
    // ...and its table slab is the one the first gave back when it completed: the next one makes none of its own either
    {
        auto third = r.queue->commandBuffer();
        const uint32_t was = r.fake->liveBuffers();
        for (int i = 0; i < 40; i++) CHECK(third->draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{}));
        const uint32_t more = r.fake->liveBuffers() - was;
        CHECK(more + 3 <= asked);
        if (more + 3 > asked) std::printf("       %u buffers for 40 more draws, %u for the first 40\n", more, asked);
        third->commit();
        third->waitUntilCompleted();
        CHECK(third->status() == CommandBuffer::kCompleted);
    }
    // the same pointer with other words in it: the second draw's VS must be the new words, not the first upload. Both
    // word sets are the same length, so only the contents tell them apart.
    const Program base = flatProgram();
    std::vector<uint32_t> words(base.vs.k.words, base.vs.k.words + base.vs.k.numWords);
    Program p = base;
    p.vs.k.words = words.data();
    auto cb2 = r.queue->commandBuffer();
    CHECK(cb2->draw(p, pass, wholeDraw(), Bindings{}, Bindings{}));
    words.back() ^= 0x5a5a5a5au;   // (past the instructions the fake checks: the constants or the padding)
    CHECK(cb2->draw(p, pass, wholeDraw(), Bindings{}, Bindings{}));
    cb2->commit();
    cb2->waitUntilCompleted();
    CHECK(cb2->status() == CommandBuffer::kCompleted);
    const auto at = r.fake->memory(r.fake->stats().lastDraw.vsProgram, 4ull * words.size());
    CHECK_EQ(at.size(), 4ull * words.size());
    CHECK(at.size() == 4ull * words.size() && std::memcmp(at.data(), words.data(), at.size()) == 0);
    // and the unchanged FS was uploaded once: the same address in both draws is all one submission shows, so this
    // compares the last draw's FS words with the program's
    const auto fs = r.fake->memory(r.fake->stats().lastDraw.fsProgram, 4ull * base.fs.k.numWords);
    CHECK(fs.size() == 4ull * base.fs.k.numWords && std::memcmp(fs.data(), base.fs.k.words, fs.size()) == 0);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

TEST(a_draw_binds_the_queues_null_texture_at_the_reserved_slot_over_anything_bound_there) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    auto other = target(r, 4, 4, kTextureUsageRead);
    Sampler smp = nearestClamp();
    RenderPass pass;
    pass.color0 = t.get();
    const Program nullProg{kernels::tri_color_vs_air, kernels::tri_null_fs_air, Linkage{}, "tri_null"};
    CHECK_EQ(uint32_t(kernels::tri_null_fs_air.k.textures[0].isNull), 1u);
    std::string why;
    auto null = r.queue->nullTexture(&why);
    CHECK(null != nullptr);
    if (null == nullptr) return;
    CHECK(null == r.queue->nullTexture(&why));   // one per queue
    CHECK(null->width() == 1 && null->height() == 1 && null->format() == PixelFormat::kRGBA8Unorm);
    const auto texel = r.fake->memory(null->gpuAddress(), 4);
    CHECK(texel.size() == 4 && texel[0] == 0 && texel[1] == 0 && texel[2] == 0 && texel[3] == 0);
    const TexConst want = null->sampledDescriptor();
    auto slot0 = [&](const Bindings& fsb, std::string* error) -> std::vector<uint8_t> {
        auto cb = drawOnce(r, nullProg, pass, wholeDraw(6), render::Options{}, Bindings{}, fsb);
        *error = cb->status() == CommandBuffer::kCompleted ? "" : cb->error() + " | " + r.fake->stats().lastFault;
        if (!error->empty()) return {};
        CHECK_EQ(r.fake->stats().lastDraw.fsTextureCount, 1u);
        return r.fake->memory(r.fake->stats().lastDraw.fsTexConst, 64);
    };
    // nothing bound at 0: the queue's texture is
    Bindings samplerOnly;
    samplerOnly.samplers = {&smp};
    std::string error;
    auto d = slot0(samplerOnly, &error);
    CHECK(error.empty());
    if (!error.empty()) std::printf("       %s\n", error.c_str());
    CHECK(d.size() == 64 && memcmp(d.data(), want.dword, 64) == 0);
    // the application's texture at 0 is not the shader's null texture: the queue's goes over it
    Bindings bound = samplerOnly;
    bound.textures = {other.get()};
    d = slot0(bound, &error);
    CHECK(error.empty());
    CHECK(d.size() == 64 && memcmp(d.data(), want.dword, 64) == 0);
    const TexConst theirs = other->sampledDescriptor();
    CHECK(memcmp(want.dword, theirs.dword, 64) != 0);   // (else the line above could not tell the two apart)
    // without the mark the slot is an ordinary one with nothing bound, which gets the queue's texture too (an unbound
    // slot is read as the null texture); with something bound there it keeps the application's (bound, above, is the
    // marked slot's case)
    Program unmarked = nullProg;
    unmarked.fs.k.textures[0].isNull = 0;
    auto cb = r.queue->commandBuffer();
    CHECK(cb->draw(unmarked, pass, wholeDraw(6), Bindings{}, samplerOnly));
    if (!cb->error().empty()) std::printf("       %s\n", cb->error().c_str());
    // and the encoder alone binds nothing of its own: the substitution is the command buffer's
    Encoded e(r, nullProg, pass, wholeDraw(6), render::Options{}, Bindings{}, samplerOnly);
    CHECK(!e.ok);
    expectRefusal(e.error, "tri_null_fs_air: no texture bound at index 0");
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// Two colour targets: tri_mrt_fs writes [[color(0)]] and [[color(1)]], each into an attachment of its own -- RB_MRT[i]
// at its texture, SP_FS_OUTPUT_REG[i] its register, MRT 2 and both components' nibbles, each target's blend registers --
// and what the fake judges of each. The refusals by name: an output without an attachment, a second attachment of
// another size; a Clear on each is two fills; and a pass with the second attachment joins only the same second one.
TEST(a_draw_writes_two_colour_targets_each_into_its_own_attachment) {
    using namespace a6xx;
    Rig r;
    auto t0 = target(r), t1 = target(r), other = target(r), small = target(r, 32, 32);
    const Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "tri_mrt"};
    RenderPass pass;
    pass.color0 = t0.get();
    pass.more[0].texture = t1.get();
    Encoded e(r, mrt, pass, wholeDraw(6));
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    CHECK_EQ(e.reg(REG_A6XX_RB_FS_OUTPUT_CNTL1), A6XX_RB_FS_OUTPUT_CNTL1_MRT(2));
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_OUTPUT_CNTL1), A6XX_SP_FS_OUTPUT_CNTL1_MRT(2));
    CHECK_EQ(e.reg(regSpFsOutputReg(0)) & A6XX_SP_FS_OUTPUT_REG_REGID__MASK, 0x00u);   // r0.x
    CHECK_EQ(e.reg(regSpFsOutputReg(1)) & A6XX_SP_FS_OUTPUT_REG_REGID__MASK, 0x04u);   // r1.x
    CHECK_EQ(e.reg(REG_A6XX_RB_RENDER_COMPONENTS), 0xffu);
    CHECK_EQ(uint64_t(e.reg(regRbMrt(REG_A6XX_RB_MRT_BASE, 1))) | uint64_t(e.reg(regRbMrt(REG_A6XX_RB_MRT_BASE, 1) + 1)) << 32, t1->gpuAddress());
    CHECK_EQ(e.reg(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 1)), e.reg(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 0)));   // the full write mask in both
    auto cb = drawOnce(r, mrt, pass, wholeDraw(6));
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().lastDraw.mrtCount, 2u);
    CHECK_EQ(r.fake->stats().lastDraw.mrtBases[0], t0->gpuAddress());
    CHECK_EQ(r.fake->stats().lastDraw.mrtBases[1], t1->gpuAddress());
    // one attachment and a [[color(1)]] written: the output with no attachment is written nowhere -- no register for
    // slot 1, RB_MRT_CONTROL[1] 0, its components out of SP_FS_RENDER_COMPONENTS -- and attachment 0 is drawn as before
    RenderPass one;
    one.color0 = t0.get();
    Encoded noSecond(r, mrt, one, wholeDraw(6));
    CHECK(noSecond.ok);
    if (!noSecond.ok) std::printf("       %s\n", noSecond.error.c_str());
    CHECK_EQ(noSecond.reg(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 1)), 0u);
    CHECK_EQ(noSecond.reg(REG_A6XX_SP_FS_RENDER_COMPONENTS) & 0xf0u, 0u);
    CHECK_EQ(noSecond.reg(REG_A6XX_SP_FS_RENDER_COMPONENTS) & 0xfu, 0xfu);
    {
        auto cb1 = drawOnce(r, mrt, one, wholeDraw(6));
        CHECK(cb1->status() == CommandBuffer::kCompleted);
        if (cb1->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb1->error().c_str(), r.fake->stats().lastFault.c_str());
    }
    RenderPass mixed = pass;
    mixed.more[0].texture = small.get();
    // attachments of different sizes: the window is the smaller (Metal's render target size), a viewport past it clipped
    // to it by the viewport scissor
    Encoded sizes(r, mrt, mixed, wholeDraw(6));
    CHECK(sizes.ok);
    CHECK_EQ(sizes.reg(a6xx::regGrasScViewportScissor(a6xx::REG_A6XX_GRAS_SC_VIEWPORT_SCISSOR_TL, 0) + 1), a6xx::scissorXY(31, 31));
    Encoded fits(r, mrt, mixed, wholeDraw(6, 32, 32));
    CHECK(fits.ok);
    if (!fits.ok) std::printf("       %s\n", fits.error.c_str());
    CHECK_EQ(fits.reg(REG_A6XX_GRAS_SC_WINDOW_SCISSOR_BR), A6XX_GRAS_SC_WINDOW_SCISSOR_BR_X(31) | A6XX_GRAS_SC_WINDOW_SCISSOR_BR_Y(31));
    // a Clear on each: two fills, each waited for on a word of its own (attachment 1's at kTableMoreClearFlushAt)
    RenderPass cleared = pass;
    cleared.load = LoadAction::kClear;
    cleared.more[0].load = LoadAction::kClear;
    const uint32_t fillsBefore = r.fake->stats().fills;
    Encoded c(r, mrt, cleared, wholeDraw(6));
    CHECK(c.ok);
    bool ownWord = false;
    for (size_t i = c.find(CP_WAIT_REG_MEM); i != size_t(-1); i = c.find(CP_WAIT_REG_MEM, i + 1)) {
        ownWord |= c.stream.words()[i + 2] == uint32_t(c.table->gpuAddress() + render::kTableMoreClearFlushAt);
    }
    CHECK(ownWord);
    render::Options sysmem;
    sysmem.gmem = false;
    auto cb2 = drawOnce(r, mrt, cleared, wholeDraw(6), sysmem);
    CHECK(cb2->status() == CommandBuffer::kCompleted);
    CHECK_EQ(r.fake->stats().fills - fillsBefore, 2u);
    // joined passes: the same second attachment joins, another one begins a pass
    auto passesOf = [&](const RenderPass& second) {
        const uint32_t before = r.fake->stats().passes;
        auto b = r.queue->commandBuffer();
        CHECK(b->draw(mrt, pass, wholeDraw(6), Bindings{}, Bindings{}));
        CHECK(b->draw(mrt, second, wholeDraw(6), Bindings{}, Bindings{}));
        b->commit();
        b->waitUntilCompleted();
        CHECK(b->status() == CommandBuffer::kCompleted);
        return r.fake->stats().passes - before;
    };
    CHECK_EQ(passesOf(pass), 1u);
    RenderPass elsewhere = pass;
    elsewhere.more[0].texture = other.get();
    CHECK_EQ(passesOf(elsewhere), 2u);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// Packet-level regression for a three-target path renderer. Use the fetch fixture's code and synthetic
// stage metadata: this checks descriptor routing and precision, without executing any shader instructions.
TEST(mixed_float_framebuffer_fetch_uses_each_targets_slot_mask_and_precision) {
    using namespace a6xx;
    Rig r;
    auto a = target(r, 128, 128, kTextureUsageRenderTarget, PixelFormat::kRGBA16Float);
    auto b = target(r, 128, 128, kTextureUsageRenderTarget, PixelFormat::kRG32Float);
    auto c = target(r, 128, 128, kTextureUsageRenderTarget, PixelFormat::kRGBA16Float);
    RenderPass pass;
    pass.color0 = a.get();
    pass.more[0].texture = b.get();
    pass.more[1].texture = c.get();
    Program p{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "mixed_fetch"};
    p.moreBlend[0].writeMask = 0xc;   // Metal red and green
    Stage& fs = p.fs;
    fs.k.maxHalfReg = 2;
    fs.numColorOutputs = fs.numOutputs = fs.k.numTextureSlots = fs.k.numSamp = 3;
    // Assign fetch slots in a different order from the colour outputs. Each base must follow the
    // attachment index, even for the two attachments with the same format.
    const unsigned order[] = {1, 2, 0};
    const Texture* targets[] = {a.get(), b.get(), c.get()};
    for (unsigned i = 0; i < 3; i++) {
        fs.k.textures[i] = fs.k.textures[0];
        fs.k.textures[i].fbTarget = order[i] + 1;
        fs.colorRegid[i] = regid(i, 0);
        fs.colorHalf[i] = i != 1;
        fs.outputs[i] = StageOutput{uint8_t(kFragData0 + i), uint8_t(fs.colorRegid[i]), fs.colorHalf[i], kElemFloat};
    }
    render::GmemPlan plan;
    CHECK(render::gmemPlan(pass, &plan, nullptr));
    for (bool tiled : {false, true}) {
        Encoded e(r, p, pass, wholeDraw(3, 128, 128), {}, {}, {}, tiled ? &plan : nullptr);
        CHECK(e.ok);
        if (!e.ok) {
            std::printf("       %s\n", e.error.c_str());
            continue;
        }
        // Feedback order is per draw, not part of a cached pipeline group.
        // Check the last write and the part replayed by the binning path.
        const uint32_t wantSc = tiled ? 0x1au : 0x0au;
        CHECK_EQ(e.reg(REG_A6XX_GRAS_SC_CNTL), wantSc);
        CHECK(e.findLastReg(REG_A6XX_GRAS_SC_CNTL) < e.find(CP_DRAW_INDX_OFFSET));
        CHECK_EQ(e.reg(REG_A6XX_GRAS_LRZ_CNTL), 0u);
        CHECK_EQ(e.reg(REG_A6XX_RB_LRZ_CNTL), 0u);
        if (tiled) {
            pm4::Stream group;
            for (bool reuse : {false, true}) {
                pm4::Stream dynamic;
                render::Options opts;
                opts.visCullUse = true;
                std::string why;
                Draw draw = wholeDraw(reuse ? 6 : 24, 128, 128);
                draw.instanceCount = reuse ? 4 : 1;
                CHECK(render::encodeInPass(dynamic, p, pass, draw, Bindings{}, Bindings{}, e.vsProgram->gpuAddress(),
                                           e.fsProgram->gpuAddress(), e.table->gpuAddress(), static_cast<uint8_t*>(e.table->contents()),
                                           &why, opts, &plan, reuse, reuse ? nullptr : &group, reuse));
                unsigned sc = 0, draws = 0;
                for (auto* part : {&group, &dynamic}) {
                    const auto& words = part->words();
                    for (size_t at = 0; at < words.size();) {
                        auto h = pm4::decode(words[at]);
                        if (h.kind == pm4::Header::kRegisters && REG_A6XX_GRAS_SC_CNTL >= h.reg &&
                            REG_A6XX_GRAS_SC_CNTL - h.reg < h.count) {
                            CHECK(part == &dynamic);
                            CHECK_EQ(words[at + 1 + (REG_A6XX_GRAS_SC_CNTL - h.reg)], wantSc);
                            ++sc;
                        }
                        if (h.kind == pm4::Header::kCommand && h.opcode == CP_DRAW_INDX_OFFSET) {
                            CHECK_EQ(sc, 1u);
                            ++draws;
                        }
                        at += 1 + h.count;
                    }
                }
                CHECK_EQ(draws, 1u);
                CHECK_EQ(sc, 1u);
            }
        }
        CHECK_EQ(e.reg(REG_A6XX_SP_FS_TEX_COUNT), 3u);
        for (unsigned i = 0; i < 3; i++) {
            CHECK_EQ(e.reg(regSpFsOutputReg(i)), spFsOutputReg(regid(i, 0), i != 1));
            CHECK_EQ(e.reg(regRbMrt(REG_A6XX_RB_MRT_CONTROL, i)), rbMrtControl(i == 1 ? 3 : 15));
            const uint32_t* desc = e.tableWords() + render::kTableFsAt / 4 + 16 * i;
            const TexConst want = targets[order[i]]->sampledDescriptor();
            if (!tiled) CHECK(std::memcmp(desc, want.dword, sizeof want.dword) == 0);
            else {
                CHECK_EQ(desc[0], want.dword[0] | A6XX_TEX_CONST_0_TILE_MODE(TILE6_2));
                CHECK_EQ(desc[4], plan.base[order[i]]);
            }
        }
    }
}

// A framebuffer fetch: tri_fb_fs reads [[color(0)]] through ir3's isamm at the slot after its textures (it has none:
// slot 0), so colour attachment 0's sampled descriptor goes there. Before the draw in sysmem the colour CCU is flushed on
// the draw table's own word and the texture caches invalidated, so that it reads what the draws before it wrote, and
// the rasterizer keeps the draw's own primitives in raster order (GRAS_SC_CNTL.SINGLE_PRIM_MODE
// FLUSH_PER_OVERLAP_AND_OVERWRITE), which the barrier cannot; fbReadOrderedSysmem off leaves NO_FLUSH. Two such draws
// in one pass: each its own flush, on its own table.
TEST(a_draw_that_reads_its_target_gets_the_target_as_a_texture_and_a_barrier_before_it) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    const Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "tri_fb"};
    CHECK_EQ(uint32_t(kernels::tri_fb_fs_air.fbRead), 1u);
    CHECK_EQ(kernels::tri_fb_fs_air.k.numSamp, 1u);
    RenderPass pass;
    pass.color0 = t.get();
    {
        // In sysmem a fetch is never left to the rasterizer's ordering ALONE: the barrier, and
        // FLUSH_PER_OVERLAP_AND_OVERWRITE for the draw's own primitives over each other (NO_FLUSH with
        // fbReadOrderedSysmem off). In a tile it is: FLUSH_PER_OVERLAP, and the texture caches dropped before the first
        // fetching draw of a run alone (a CACHE_INVALIDATE before the draw; none for the one after it).
        render::Options ord;
        ord.fbReadOrdered = true;
        Encoded o(r, fb, pass, wholeDraw(6), ord);
        CHECK(o.ok);
        CHECK_EQ((o.reg(REG_A6XX_GRAS_SC_CNTL) & A6XX_GRAS_SC_CNTL_SINGLE_PRIM_MODE__MASK) >> A6XX_GRAS_SC_CNTL_SINGLE_PRIM_MODE__SHIFT,
                 uint32_t(FLUSH_PER_OVERLAP_AND_OVERWRITE));
        render::Options unord = ord;
        unord.fbReadOrderedSysmem = false;
        Encoded u(r, fb, pass, wholeDraw(6), unord);
        CHECK(u.ok);
        CHECK_EQ(u.reg(REG_A6XX_GRAS_SC_CNTL) & A6XX_GRAS_SC_CNTL_SINGLE_PRIM_MODE__MASK, 0u);
        auto invalidates = [&](const pm4::Stream& st) {
            uint32_t n = 0;
            for (size_t i = 0; i + 1 < st.words().size();) {
                const pm4::Header h = pm4::decode(st.words()[i]);
                n += h.kind == pm4::Header::kCommand && h.opcode == CP_EVENT_WRITE && (st.words()[i + 1] & CP_EVENT_WRITE_0_EVENT__MASK) == CACHE_INVALIDATE;
                i += 1 + h.count;
            }
            return n;
        };
        render::GmemPlan plan;
        CHECK(render::gmemPlan(pass, &plan, nullptr));
        std::string owhy;
        auto ot = newBuffer(*r.gpu, render::kTableBytes, &owhy);
        pm4::Stream first, next;
        CHECK(ot != nullptr && render::encodeInPass(first, fb, pass, wholeDraw(6), Bindings{}, Bindings{}, o.vsProgram->gpuAddress(), o.fsProgram->gpuAddress(),
                                                    ot->gpuAddress(), static_cast<uint8_t*>(ot->contents()), &owhy, ord, &plan, false));
        CHECK(ot != nullptr && render::encodeInPass(next, fb, pass, wholeDraw(6), Bindings{}, Bindings{}, o.vsProgram->gpuAddress(), o.fsProgram->gpuAddress(),
                                                    ot->gpuAddress(), static_cast<uint8_t*>(ot->contents()), &owhy, ord, &plan, true));
        CHECK(invalidates(first) == 1 && invalidates(next) == 0);
        uint32_t sc = 0;
        for (size_t i = 0; i < next.words().size();) {
            const pm4::Header h = pm4::decode(next.words()[i]);
            if (h.kind == pm4::Header::kRegisters)
                for (uint32_t k = 0; k < h.count; k++) if (h.reg + k == REG_A6XX_GRAS_SC_CNTL) sc = next.words()[i + 1 + k];
            i += 1 + h.count;
        }
        CHECK_EQ((sc & A6XX_GRAS_SC_CNTL_SINGLE_PRIM_MODE__MASK) >> A6XX_GRAS_SC_CNTL_SINGLE_PRIM_MODE__SHIFT, uint32_t(FLUSH_PER_OVERLAP));
        Encoded plain(r, flatProgram(), pass, wholeDraw(6));
        CHECK_EQ(plain.reg(REG_A6XX_GRAS_SC_CNTL) & A6XX_GRAS_SC_CNTL_SINGLE_PRIM_MODE__MASK, 0u);
    }
    render::Options barrier;
    barrier.fbReadOrdered = false;
    Encoded e(r, fb, pass, wholeDraw(6), barrier);
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    const TexConst want = t->sampledDescriptor();
    CHECK(memcmp(e.tableWords() + render::kTableFsAt / 4, want.dword, 64) == 0);
    CHECK_EQ(e.reg(REG_A6XX_SP_FS_TEX_COUNT), 1u);
    // the flush on the draw's word, waited for, and the invalidate, all before the draw packet
    size_t flush = size_t(-1);
    for (size_t i = e.find(CP_EVENT_WRITE); i != size_t(-1); i = e.find(CP_EVENT_WRITE, i + 1)) {
        if ((e.stream.words()[i + 1] & CP_EVENT_WRITE_0_EVENT__MASK) == PC_CCU_FLUSH_COLOR_TS &&
            e.stream.words()[i + 2] == uint32_t(e.table->gpuAddress() + render::kTableFbReadFlushAt)) {
            flush = i;
            break;
        }
    }
    const size_t draw = e.find(CP_DRAW_INDX_OFFSET);
    CHECK(flush != size_t(-1) && flush < draw);
    size_t inval = size_t(-1);
    for (size_t i = e.find(CP_EVENT_WRITE, flush == size_t(-1) ? 0 : flush); i != size_t(-1); i = e.find(CP_EVENT_WRITE, i + 1)) {
        if ((e.stream.words()[i + 1] & CP_EVENT_WRITE_0_EVENT__MASK) == CACHE_INVALIDATE) {
            inval = i;
            break;
        }
    }
    CHECK(inval != size_t(-1) && inval < draw);
    // ...and a draw that does not read its target has neither: the barrier is the fetch's
    Encoded plain(r, flatProgram(), pass, wholeDraw(6));
    bool plainFlush = false;
    for (size_t i = plain.find(CP_EVENT_WRITE); i != size_t(-1); i = plain.find(CP_EVENT_WRITE, i + 1)) {
        plainFlush |= plain.stream.words()[i + 2] == uint32_t(plain.table->gpuAddress() + render::kTableFbReadFlushAt);
    }
    CHECK(!plainFlush);
    // through the command buffer: two in one sysmem pass, the fake judging the descriptor at slot 0
    render::Options sysmem;
    sysmem.gmem = false;
    sysmem.fbReadOrdered = false;
    auto cb = r.queue->commandBuffer();
    CHECK(cb->draw(fb, pass, wholeDraw(6), Bindings{}, Bindings{}, sysmem));
    CHECK(cb->draw(fb, pass, wholeDraw(6), Bindings{}, Bindings{}, sysmem));
    const uint32_t before = r.fake->stats().passes;
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().passes - before, 1u);
    CHECK_EQ(r.fake->stats().lastDraw.fsTextureCount, 1u);
    const auto d = r.fake->memory(r.fake->stats().lastDraw.fsTexConst, 64);
    CHECK(d.size() == 64 && memcmp(d.data(), want.dword, 64) == 0);
    CHECK_EQ(r.fake->stats().faults, 0u);
    // In GMEM the fetch reads the attachment's bin where the draws before it in the tile left it: GMEM's layout
    // (TILE6_2), the bin's rows (64 pixels of 4 bytes), at the bin's place (0), no swap; and with no barrier, which would
    // flush a tile's colour to memory the fetch no longer reads
    auto g = r.queue->commandBuffer();
    CHECK(g->draw(fb, pass, wholeDraw(6), Bindings{}, Bindings{}));
    CHECK(g->draw(fb, pass, wholeDraw(6), Bindings{}, Bindings{}));
    g->commit();
    g->waitUntilCompleted();
    CHECK(g->status() == CommandBuffer::kCompleted);
    if (g->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", g->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(g->counts().gmemPasses, 1u);
    const auto gd = r.fake->memory(r.fake->stats().lastDraw.fsTexConst, 64);
    uint32_t gw[16] = {};
    if (gd.size() == 64) memcpy(gw, gd.data(), 64);
    CHECK_EQ((gw[0] & A6XX_TEX_CONST_0_TILE_MODE__MASK) >> A6XX_TEX_CONST_0_TILE_MODE__SHIFT, uint32_t(TILE6_2));
    CHECK_EQ(gw[0] & A6XX_TEX_CONST_0_SWAP__MASK, 0u);
    // (the fetch's pitch is the bin's rows: 64 wide on the A635, 96 on the A650, whose bins are whole 96s)
    CHECK_EQ((gw[2] & A6XX_TEX_CONST_2_PITCH__MASK) >> A6XX_TEX_CONST_2_PITCH__SHIFT, (ARCTURUS_ENGINE_CHIP == 635 ? 64u : 96u) * 4);
    CHECK(gw[4] == 0 && (gw[5] & A6XX_TEX_CONST_5_BASE_HI__MASK) == 0);
    pm4::Stream gb;
    std::string gwhy;
    auto gt = newBuffer(*r.gpu, render::kTableBytes, &gwhy);
    render::GmemPlan plan;
    CHECK(render::gmemPlan(pass, &plan, nullptr));
    CHECK(gt != nullptr && render::encodeInPass(gb, fb, pass, wholeDraw(6), Bindings{}, Bindings{}, e.vsProgram->gpuAddress(), e.fsProgram->gpuAddress(),
                                                gt->gpuAddress(), static_cast<uint8_t*>(gt->contents()), &gwhy, render::Options{}, &plan));
    bool gmemFlush = false;
    for (size_t i = 0; gt != nullptr && i + 2 < gb.words().size(); i++) gmemFlush |= gb.words()[i + 2] == uint32_t(gt->gpuAddress() + render::kTableFbReadFlushAt);
    CHECK(!gmemFlush);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// Mip levels drawn into and made: tri_flat into level 2 of a 64 x 64 texture of seven (RB_MRT[0] at the level's address,
// the window 16 x 16); a copy of a 16 x 8 rectangle into another texture (the fake carries copies out texel for
// texel); generateMipmaps over a level 0 of 0x20 and 0x60 in a checkerboard: every 2 x 2 block averages to 0x40, so
// every level below is 0x40 in every byte, through six filtered blits.
TEST(mip_levels_are_drawn_into_copied_and_generated) {
    using namespace a6xx;
    Rig r;
    TextureDesc d;
    d.format = PixelFormat::kRGBA8Unorm;
    d.width = d.height = 64;
    d.mipLevels = 7;
    d.usage = kTextureUsageRenderTarget | kTextureUsageRead;
    std::string why;
    auto t = Texture::make(*r.gpu, d, &why);
    CHECK(t != nullptr);
    if (t == nullptr) return;
    RenderPass pass;
    pass.color0 = t.get();
    pass.level = 2;
    render::Options sysmem;
    sysmem.gmem = false;   // (the window checked is a sysmem pass's: a tile's is its bin)
    auto cb = drawOnce(r, flatProgram(), pass, wholeDraw(6, 16, 16), sysmem);
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().lastDraw.mrtBases[0], t->levelAddress(2));
    CHECK_EQ(r.fake->stats().lastDraw.windowScissor[2], 15u);
    RenderPass past = pass;
    past.level = 7;
    Encoded e(r, flatProgram(), past, wholeDraw(6, 16, 16));
    CHECK(!e.ok);
    expectRefusal(e.error, "colour attachment 0 names mip level 7 of a texture of 7");
    // a copy: 16 x 8 of level 0 at (8, 4) into another 64 x 64 texture at (0, 0)
    std::vector<uint32_t> rows(64 * 64);
    for (uint32_t i = 0; i < rows.size(); i++) rows[i] = 0x01000000u * (i & 0xff) + i;
    CHECK(t->replace(0, 0, 0, 64, 64, rows.data(), 256, &why));
    TextureDesc od = d;
    od.mipLevels = 1;
    auto other = Texture::make(*r.gpu, od, &why);
    auto cb2 = r.queue->commandBuffer();
    CHECK(cb2->blit(*t, 0, render::BlitRect{8, 4, 16, 8}, *other, 0, render::BlitRect{0, 0, 16, 8}, false));
    cb2->commit();
    cb2->waitUntilCompleted();
    CHECK(cb2->status() == CommandBuffer::kCompleted);
    std::vector<uint32_t> back(16 * 8);
    CHECK(other->read(0, 0, 16, 8, back.data(), 64, &why));
    bool same = true;
    for (uint32_t y = 0; y < 8; y++)
        for (uint32_t x = 0; x < 16; x++) same = same && back[y * 16 + x] == rows[(y + 4) * 64 + x + 8];
    CHECK(same);
    // generateMipmaps over a checkerboard
    for (uint32_t y = 0; y < 64; y++)
        for (uint32_t x = 0; x < 64; x++) rows[y * 64 + x] = (x + y) % 2 ? 0x60606060u : 0x20202020u;
    CHECK(t->replace(0, 0, 0, 64, 64, rows.data(), 256, &why));
    const uint32_t copiesBefore = r.fake->stats().copies;
    auto cb3 = r.queue->commandBuffer();
    CHECK(cb3->generateMipmaps(*t));
    cb3->commit();
    cb3->waitUntilCompleted();
    CHECK(cb3->status() == CommandBuffer::kCompleted);
    CHECK_EQ(r.fake->stats().copies - copiesBefore, 6u);
    bool all40 = true;
    for (uint32_t l = 1; l < 7; l++) {
        const TextureLevel L = t->level(l);
        std::vector<uint32_t> lv(L.width * L.height);
        CHECK(t->read(l, 0, 0, L.width, L.height, lv.data(), L.width * 4, &why));
        for (uint32_t v : lv) all40 = all40 && v == 0x40404040u;
    }
    CHECK(all40);
    // refusals: another format, an integer format filtered
    TextureDesc fd = od;
    fd.format = PixelFormat::kRGBA16Float;
    auto f16 = Texture::make(*r.gpu, fd, &why);
    auto cb4 = r.queue->commandBuffer();
    CHECK(!cb4->blit(*t, 0, render::BlitRect{0, 0, 8, 8}, *f16, 0, render::BlitRect{0, 0, 8, 8}, false));
    expectRefusal(cb4->error(), "a copy from RGBA8Unorm to RGBA16Float: the two must be one pixel format (an sRGB pair is one)");
    // a level onto itself (VectorKit does both): in place it is nothing, so no copy reaches the engine; shifted by
    // less than its size it reads as a memmove -- through a texture of its own, two copies
    for (uint32_t i = 0; i < rows.size(); i++) rows[i] = 0x01000000u * (i & 0xff) + i;
    CHECK(t->replace(0, 0, 0, 64, 64, rows.data(), 256, &why));
    const uint32_t copiesBeforeSelf = r.fake->stats().copies;
    auto cb5 = r.queue->commandBuffer();
    CHECK(cb5->blit(*t, 0, render::BlitRect{0, 0, 8, 8}, *t, 0, render::BlitRect{0, 0, 8, 8}, false));
    CHECK(cb5->blit(*t, 0, render::BlitRect{0, 0, 8, 8}, *t, 0, render::BlitRect{4, 4, 8, 8}, false));
    cb5->commit();
    cb5->waitUntilCompleted();
    CHECK(cb5->status() == CommandBuffer::kCompleted);
    CHECK_EQ(r.fake->stats().copies - copiesBeforeSelf, 2u);
    std::vector<uint32_t> moved(12 * 12);
    CHECK(t->read(0, 0, 0, 12, 12, moved.data(), 48, &why));
    bool memmove = true;
    for (uint32_t y = 0; y < 12; y++)
        for (uint32_t x = 0; x < 12; x++) {
            // inside the destination: the source as it was before the copy; elsewhere: untouched
            const bool inside = x >= 4 && y >= 4;
            const uint32_t want = inside ? rows[(y - 4) * 64 + x - 4] : rows[y * 64 + x];
            memmove = memmove && moved[y * 12 + x] == want;
        }
    CHECK(memmove);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// [[color(1)]] written alone: slot 0 an RB_MRT entry nothing writes (no register, no components), slot 1 the attachment
TEST(a_draw_that_writes_only_color_1_leaves_attachment_0_unwritten) {
    using namespace a6xx;
    Rig r;
    auto t0 = target(r), t1 = target(r);
    const Program p{kernels::tri_flat_vs_air, kernels::tri_mrt1_fs_air, Linkage{}, "tri_mrt1"};
    RenderPass pass;
    pass.color0 = t0.get();
    pass.more[0].texture = t1.get();
    Encoded e(r, p, pass, wholeDraw(6));
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    CHECK_EQ(e.reg(REG_A6XX_RB_FS_OUTPUT_CNTL1), A6XX_RB_FS_OUTPUT_CNTL1_MRT(2));
    CHECK_EQ(e.reg(regSpFsOutputReg(0)) & A6XX_SP_FS_OUTPUT_REG_REGID__MASK, uint32_t(kRegidNone));
    CHECK_EQ(e.reg(REG_A6XX_RB_RENDER_COMPONENTS), 0xf0u);
    CHECK_EQ(e.reg(regRbMrt(REG_A6XX_RB_MRT_CONTROL, 0)), 0u);
    auto cb = drawOnce(r, p, pass, wholeDraw(6));
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().lastDraw.mrtBases[1], t1->gpuAddress());
    // no attachment 1: the one output it writes is written nowhere, and the pass draws nothing into attachment 0
    RenderPass one;
    one.color0 = t0.get();
    Encoded none(r, p, one, wholeDraw(6));
    CHECK(none.ok);
    CHECK_EQ(none.reg(REG_A6XX_SP_FS_RENDER_COMPONENTS), 0u);
}

// A stencil attachment: the S8 plane of a Depth32Float_Stencil8 texture after its depth plane, in RB_STENCIL_INFO's
// six registers (SEPARATE_STENCIL, the plane's pitch and layer, its base); a stencil Clear is a TILE6_3 fill of the
// plane (FMT6_8_UINT through R2D_INT8); a draw's stencil state in RB_STENCIL_CONTROL and the three mask registers.
TEST(a_stencil_attachment_is_the_s8_plane_and_its_test_the_draws_state) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    TextureDesc dd;
    dd.format = PixelFormat::kDepth32FloatStencil8;
    dd.width = dd.height = 64;
    dd.usage = kTextureUsageRenderTarget;
    std::string why;
    auto ds = Texture::make(*r.gpu, dd, &why);
    CHECK(ds != nullptr);
    if (ds == nullptr) return;
    CHECK_EQ(ds->depthPlaneBytes(), 16384u);   // 64 rows (to 16) of 256 bytes, to 4096
    CHECK_EQ(ds->stencilOffset(), 16384u);
    CHECK_EQ(ds->stencilPitch(), 128u);        // 64 bytes to 128
    CHECK_EQ(ds->stencilPlaneBytes(), 8192u);  // 64 rows (to 32) of 128, to 4096
    RenderPass pass;
    pass.color0 = t.get();
    pass.depth = ds.get();
    pass.stencil = ds.get();
    pass.stencilLoad = LoadAction::kClear;
    pass.stencilStore = StoreAction::kStore;   // (kept: in sysmem, as above)
    pass.clearStencil = 0x5a;
    Draw d = wholeDraw(6);
    d.stencil.enabled = true;
    d.stencil.front = StencilFace{3, 0, 0, 2, 0xff, 0x0f};   // LessEqual, Keep / Keep / Replace, write mask 0x0f
    d.stencil.back = d.stencil.front;
    d.stencil.frontReference = 7;
    d.stencil.backReference = 7;
    Encoded e(r, flatProgram(), pass, d);
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    const uint64_t plane = ds->gpuAddress() + 16384;
    CHECK_EQ(e.reg(REG_A6XX_RB_STENCIL_INFO), A6XX_RB_STENCIL_INFO_SEPARATE_STENCIL);
    CHECK_EQ(e.reg(REG_A6XX_RB_STENCIL_INFO + 1), 128u >> 6);
    CHECK_EQ(e.reg(REG_A6XX_RB_STENCIL_INFO + 2), 8192u >> 6);
    CHECK_EQ(uint64_t(e.reg(REG_A6XX_RB_STENCIL_INFO + 3)) | uint64_t(e.reg(REG_A6XX_RB_STENCIL_INFO + 4)) << 32, plane);
    CHECK_EQ(e.reg(REG_A6XX_RB_STENCILREF), 0x0707u);
    CHECK_EQ(e.reg(REG_A6XX_RB_STENCILREF + 2), 0x0f0fu);   // RB_STENCILWRMASK
    const uint32_t control = e.reg(REG_A6XX_RB_STENCIL_CONTROL);
    CHECK((control & A6XX_RB_STENCIL_CONTROL_STENCIL_ENABLE) != 0);
    CHECK_EQ((control & A6XX_RB_STENCIL_CONTROL_FUNC__MASK) >> A6XX_RB_STENCIL_CONTROL_FUNC__SHIFT, 3u);
    CHECK_EQ((control & A6XX_RB_STENCIL_CONTROL_ZPASS__MASK) >> A6XX_RB_STENCIL_CONTROL_ZPASS__SHIFT, 2u);
    // the Clear: a tiled fill into the plane (the fake judges it and counts it; the tiled order is not modelled)
    const uint32_t tiledBefore = r.fake->stats().tiledFills;
    auto cb = drawOnce(r, flatProgram(), pass, d);
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().tiledFills - tiledBefore, 1u);
    // refusals: a stencil test with no attachment, a stencil attachment of another texture
    RenderPass noStencil = pass;
    noStencil.stencil = nullptr;
    Encoded e2(r, flatProgram(), noStencil, d);
    CHECK(!e2.ok);
    expectRefusal(e2.error, "a stencil test with no stencil attachment");
    TextureDesc d32 = dd;
    d32.format = PixelFormat::kDepth32Float;
    auto plain = Texture::make(*r.gpu, d32, &why);
    RenderPass other = pass;
    other.depth = plain.get();
    Encoded e3(r, flatProgram(), other, d);
    CHECK(!e3.ok);
    expectRefusal(e3.error, "a stencil attachment that is not the depth attachment's own Depth32Float_Stencil8 texture: the S8 plane of that one texture is what is served");
    // A split D32/S8 pass must bind both actual buffers. The same pairing
    // without a standalone S8 attachment was rejected above.
    other.standaloneStencil = true;
    d.stencil.frontReference = 259;
    d.stencil.backReference = 3;
    Encoded split(r, flatProgram(), other, d);
    CHECK(split.ok);
    CHECK_EQ(split.reg(REG_A6XX_RB_STENCILREF), 0x03ffu);
    CHECK_EQ(split.reg(REG_A6XX_RB_STENCILREF + 2), 0x0f0fu);
    CHECK_EQ(uint64_t(split.reg(REG_A6XX_RB_STENCIL_INFO + 3)) | uint64_t(split.reg(REG_A6XX_RB_STENCIL_INFO + 4)) << 32, plane);
    CHECK_EQ(uint64_t(split.reg(REG_A6XX_RB_DEPTH_BUFFER_INFO + 3)) | uint64_t(split.reg(REG_A6XX_RB_DEPTH_BUFFER_INFO + 4)) << 32, plain->gpuAddress());
    d.stencil.frontReference = 0;
    d.stencil.backReference = 0xffffffffu;
    Encoded back(r, flatProgram(), other, d);
    CHECK(back.ok);
    CHECK_EQ(back.reg(REG_A6XX_RB_STENCILREF), 0xff00u);
    d32.width = 128;
    auto larger = Texture::make(*r.gpu, d32, &why);
    other.depth = larger.get();
    CHECK(!Encoded(r, flatProgram(), other, d).ok);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// A program longer than the instruction cache, through the fake: the preload it checks (at most 127 units, never more
// than INSTRLEN) is what a 128-unit FS gets, and the draw completes. The twin preloads all 128 and must fault.
TEST(a_program_longer_than_the_instruction_cache_is_preloaded_in_part) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    Program p = handProgram();
    static const std::vector<uint32_t> longWords(128 * 32, 0);
    p.fs.k.words = longWords.data();
    p.fs.k.numWords = uint32_t(longWords.size());
    p.fs.k.instrlen = 128;
    auto cb = drawOnce(r, p, pass, wholeDraw(3));
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    // the twin: the FS program's preload raised to the whole 128 units, which the fake refuses as this GPU hangs on it
    Encoded e(r, p, pass, wholeDraw(3));
    CHECK(e.ok);
    std::vector<uint32_t> w = e.stream.words();
    bool found = false;
    for (size_t i = e.find(a6xx::CP_LOAD_STATE6_FRAG); i != size_t(-1); i = e.find(a6xx::CP_LOAD_STATE6_FRAG, i + 1)) {
        const uint32_t d0 = w[i + 1];
        const uint32_t type = (d0 & a6xx::CP_LOAD_STATE6_0_STATE_TYPE__MASK) >> a6xx::CP_LOAD_STATE6_0_STATE_TYPE__SHIFT;
        const uint32_t block = (d0 & a6xx::CP_LOAD_STATE6_0_STATE_BLOCK__MASK) >> a6xx::CP_LOAD_STATE6_0_STATE_BLOCK__SHIFT;
        if (type == a6xx::ST6_SHADER && block == a6xx::SB6_FS_SHADER) {
            CHECK_EQ((d0 & a6xx::CP_LOAD_STATE6_0_NUM_UNIT__MASK) >> a6xx::CP_LOAD_STATE6_0_NUM_UNIT__SHIFT, 127u);
            w[i + 1] = (d0 & ~a6xx::CP_LOAD_STATE6_0_NUM_UNIT__MASK) | a6xx::CP_LOAD_STATE6_0_NUM_UNIT(128);
            found = true;
        }
    }
    CHECK(found);
    CHECK(has(faultOf(r, w), "a program preload of 128 units: 128 hangs this GPU"));
}

// Occlusion queries (-setVisibilityResultMode:offset:): around the draw the running sample count is copied out twice
// (RB_SAMPLE_COUNT_ADDR, ZPASS_DONE) and the result word gets end - begin added (CP_MEM_TO_MEM, DOUBLE | NEG_C), after
// a zeroing CP_MEM_WRITE on the encoder's first draw into it. The fake counts one sample per index: 6 from a seeded word
// reset first is 6, 3 more without the reset 9, a reset again 3. A mode past Counting, a mode with no buffer and an
// offset off 8 or past the end are refused by name.
TEST(an_occlusion_query_adds_the_draws_samples_to_its_word) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    std::string why;
    auto vis = newBuffer(*r.gpu, 64, &why);
    CHECK(vis != nullptr);
    if (vis == nullptr) return;
    auto* words = static_cast<uint64_t*>(vis->contents());
    for (int i = 0; i < 8; i++) words[i] = 0xdeadbeefcafef00dull;
    auto counted = [&](uint32_t vertices, bool reset) {
        Draw d = wholeDraw(vertices);
        d.visibility = vis.get();
        d.visibilityMode = 2;
        d.visibilityOffset = 16;
        d.visibilityReset = reset;
        auto cb = drawOnce(r, flatProgram(), pass, d);
        CHECK(cb->status() == CommandBuffer::kCompleted);
        if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
        return words[2];
    };
    CHECK_EQ(counted(6, true), uint64_t(6));
    CHECK_EQ(counted(3, false), uint64_t(9));
    CHECK_EQ(counted(3, true), uint64_t(3));
    CHECK_EQ(words[1], 0xdeadbeefcafef00dull);   // the words beside it are not written
    CHECK_EQ(words[3], 0xdeadbeefcafef00dull);
    // a draw with the mode off writes nothing
    {
        Draw d = wholeDraw(3);
        d.visibility = vis.get();
        auto cb = drawOnce(r, flatProgram(), pass, d);
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(words[2], uint64_t(3));
    }
    auto refusedWith = [&](Draw d, const char* want) {
        auto cb = r.queue->commandBuffer();
        CHECK(!cb->draw(flatProgram(), pass, d, Bindings{}, Bindings{}));
        expectRefusal(cb->error(), want);
    };
    Draw d = wholeDraw(3);
    d.visibilityMode = 3;
    d.visibility = vis.get();
    refusedWith(d, "visibility result mode 3: MTLVisibilityResultMode is Disabled (0), Boolean (1) or Counting (2)");
    d.visibilityMode = 1;
    d.visibility = nullptr;
    refusedWith(d, "a visibility result mode and no visibility result buffer in the pass");
    d.visibility = vis.get();
    d.visibilityOffset = 4;
    refusedWith(d, "a visibility result at offset 4: a multiple of 8 with its 8 bytes inside the 64-byte buffer");
    d.visibilityOffset = 64;
    refusedWith(d, "a visibility result at offset 64: a multiple of 8 with its 8 bytes inside the 64-byte buffer");
    d.visibilityOffset = 0ull - 8;   // a multiple of 8 whose +8 wraps to 0: refused, so the GPU never writes before the buffer
    refusedWith(d, "a visibility result at offset 18446744073709551608: a multiple of 8 with its 8 bytes inside the 64-byte buffer");
}

// Apple3 counting queries. An encoder can set an offset once and draw several times into it. A blit between
// encoders must see all the first encoder's writes before the second starts counting at the same offsets.
// Exercise both pass policies: a query cannot be replayed once per tile, even if the pass began with queries off.
TEST(counting_queries_in_two_encoders_share_the_buffer_but_not_the_totals) {
    for (bool gmem : {false, true}) {
        Rig r;
        auto t = target(r);
        RenderPass pass;
        pass.color0 = t.get();
        constexpr uint64_t size = 65536, last = size / 8 - 1;
        constexpr uint64_t guard = 0xdeadbeefcafef00dull;
        std::string why;
        auto results = newBuffer(*r.gpu, size, &why);
        auto snapshot = newBuffer(*r.gpu, size, &why);
        CHECK(results && snapshot);
        if (!results || !snapshot) return;
        auto* after = static_cast<uint64_t*>(results->contents());
        auto* before = static_cast<uint64_t*>(snapshot->contents());
        for (uint64_t i = 0; i <= last; ++i) after[i] = guard;
        auto cb = r.queue->commandBuffer();
        cb->setGmem(gmem);
        auto query = [&](uint64_t slot, uint32_t instances, bool reset) {
            Draw d = wholeDraw(3);
            d.instanceCount = instances;
            d.visibility = results.get();
            d.visibilityMode = 2;
            d.visibilityOffset = slot * 8;
            d.visibilityReset = reset;
            CHECK(cb->draw(flatProgram(), pass, d, Bindings{}, Bindings{}));
        };
        CHECK(cb->draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{}));  // disabled
        query(0, 2, true);
        query(0, 1, false);
        query(last, 4, true);
        CHECK(cb->copy(*results, 0, *snapshot, 0, size));
        query(0, 1, true);
        query(last, 5, true);
        query(last, 2, false);
        CHECK(cb->draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{}));  // disabled
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(before[0], 9ull);   // the fake counts one sample per index and instance
        CHECK_EQ(before[last], 12ull);
        CHECK_EQ(after[0], 3ull);
        CHECK_EQ(after[last], 21ull);
        CHECK_EQ(before[1], guard);
        CHECK_EQ(after[last - 1], guard);
    }
}

// --- multisampling: a 4x target drawn into under the pass's count, cleared as its memory, resolved by the 2D engine -------

namespace {
std::shared_ptr<Texture> msTarget(Rig& r, uint32_t samples = 4) {
    TextureDesc d;
    d.type = TextureType::k2DMultisample;
    d.samples = samples;
    d.width = d.height = 64;
    d.usage = kTextureUsageRenderTarget;
    std::string why;
    auto t = Texture::make(*r.gpu, d, &why);
    CHECK(t != nullptr);
    return t;
}
}  // namespace

TEST(frag_coord_xy_drops_only_the_redundant_linear_pixel_request) {
    using namespace a6xx;
    Rig r;
    auto one = target(r);
    RenderPass pass;
    pass.color0 = one.get();
    render::GmemPlan plan;
    CHECK(render::gmemPlan(pass, &plan, nullptr));
    const bool saved = render::fragCoordAlone;
    const Program fetch{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "tri_fb"};
    auto compare = [&](const Program& p, uint32_t extra, bool canDrop) {
        for (bool tiled : {false, true}) {
            for (bool on : {false, true}) {
                render::fragCoordAlone = on;
                Encoded e(r, p, pass, wholeDraw(6), {}, {}, {}, tiled ? &plan : nullptr);
                CHECK(e.ok);
                if (!e.ok) continue;
                const uint32_t bits = extra | (canDrop && on ? 0u : A6XX_GRAS_CNTL_IJ_LINEAR_PIXEL);
                CHECK_EQ(e.reg(REG_A6XX_GRAS_CNTL), grasCntl(bits, p.fs.fragcoordCompmask));
                CHECK_EQ(e.reg(REG_A6XX_RB_RENDER_CONTROL0), rbRenderControl0(bits, p.fs.fragcoordCompmask, false));
                CHECK_EQ(e.reg(REG_A6XX_HLSQ_CONTROL_2_REG) >> 24, p.fs.ijRegid[IJ_PERSP_CENTER_RHW]);
            }
        }
    };
    for (uint32_t mask : {1u, 2u, 3u, 4u, 7u, 8u, 15u}) {
        Program p = fetch;
        p.fs.fragcoordCompmask = mask;
        compare(p, 0, mask < 4);
    }
    Program p = fetch;
    p.fs.faceRegid = regid(1, 0);
    compare(p, 0, false);
    p = fetch;
    p.fs.ijRegid[IJ_LINEAR_PIXEL] = regid(1, 0);
    compare(p, 0, false);
    p = fetch;
    p.fs.ijRegid[IJ_PERSP_PIXEL] = regid(1, 0);
    compare(p, A6XX_GRAS_CNTL_IJ_PERSP_PIXEL, true);
    // Smooth interpolation at an offset takes a separate reciprocal W
    // even if the fragment position itself has no z or w.
    p.fs.ijRegid[IJ_PERSP_CENTER_RHW] = regid(2, 0);
    compare(p, A6XX_GRAS_CNTL_IJ_PERSP_PIXEL, false);
    p.fs.perSamp = 1;
    compare(p, A6XX_GRAS_CNTL_IJ_PERSP_PIXEL | A6XX_GRAS_CNTL_IJ_LINEAR_SAMPLE, false);
    render::fragCoordAlone = saved;
}

TEST(centroid_barycentrics_follow_the_single_sample_target) {
    using namespace a6xx;
    Rig r;
    auto one = target(r);
    auto ms = msTarget(r);
    for (const bool linear : {false, true}) {
        Program p = handProgram();
        const uint32_t ij = regid(1, 0);
        p.fs.k.maxReg = 1;
        p.fs.ijRegid[linear ? IJ_LINEAR_CENTROID : IJ_PERSP_CENTROID] = ij;
        RenderPass pass;
        pass.color0 = one.get();
        Encoded e(r, p, pass, wholeDraw());
        CHECK(e.ok);
        if (!e.ok) continue;
        CHECK_EQ(e.reg(REG_A6XX_HLSQ_CONTROL_3_REG),
                 hlsqControl3Reg(kRegidNone, kRegidNone, linear ? kRegidNone : ij, linear ? ij : kRegidNone));
        const uint32_t bit = linear ? A6XX_GRAS_CNTL_IJ_LINEAR_CENTROID : A6XX_GRAS_CNTL_IJ_PERSP_CENTROID;
        CHECK(e.reg(REG_A6XX_GRAS_CNTL) & bit);
        CHECK(e.reg(REG_A6XX_RB_RENDER_CONTROL0) & bit);
        CHECK(drawOnce(r, p, pass, wholeDraw())->status() == CommandBuffer::kCompleted);
        pass.color0 = ms.get();
        Encoded multi(r, p, pass, wholeDraw());
        CHECK(!multi.ok);
        expectRefusal(multi.error, "hand_fs reads centroid barycentrics on a multisample target: not served");
    }
    CHECK_EQ(r.fake->stats().faults, 0u);
}

TEST(a_multisample_pass_draws_under_its_count) {
    using namespace a6xx;
    Rig r;
    auto ms = msTarget(r);
    RenderPass pass;
    pass.color0 = ms.get();
    // a pipeline of one sample into it draws at the attachments' count, as an Apple GPU does without API validation
    // (SiriUICore's orb): the same MSAA state as a pipeline of four
    Encoded oneSample(r, flatProgram(), pass, wholeDraw());
    CHECK(oneSample.ok);
    Program p = flatProgram();
    p.samples = 4;
    Encoded e(r, p, pass, wholeDraw());
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    // MSAA_FOUR (2) in all three blocks, MSAA_DISABLE nowhere; the target's rows hold four samples a pixel
    CHECK_EQ(e.reg(REG_A6XX_GRAS_RAS_MSAA_CNTL), 2u);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_DEST_MSAA_CNTL), 2u);
    CHECK_EQ(e.reg(REG_A6XX_RB_DEST_MSAA_CNTL), 2u);
    CHECK_EQ(e.reg(REG_A6XX_SP_TP_DEST_MSAA_CNTL), 2u);
    for (uint32_t reg : {REG_A6XX_GRAS_RAS_MSAA_CNTL, REG_A6XX_GRAS_DEST_MSAA_CNTL, REG_A6XX_RB_DEST_MSAA_CNTL, REG_A6XX_SP_TP_DEST_MSAA_CNTL}) {
        CHECK_EQ(oneSample.reg(reg), e.reg(reg));   // the one-sample pipeline under the attachments' four
    }
    CHECK_EQ(e.reg(REG_A6XX_RB_MRT_PITCH) << 6, uint32_t(ms->bytesPerRow()));
    CHECK_EQ(ms->bytesPerRow(), 64u * 4 * 4);
    auto cb = drawOnce(r, p, pass, wholeDraw());
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().lastDraw.samples, 4u);
    // a single-sample pass beside it is still one sample
    auto one = target(r);
    RenderPass flat;
    flat.color0 = one.get();
    Encoded f(r, flatProgram(), flat, wholeDraw());
    CHECK_EQ(f.reg(REG_A6XX_GRAS_DEST_MSAA_CNTL), uint32_t(A6XX_GRAS_DEST_MSAA_CNTL_MSAA_DISABLE));
    // attachments of two counts in one pass are refused
    RenderPass mixed;
    mixed.color0 = ms.get();
    mixed.more[0].texture = one.get();
    Encoded m(r, p, mixed, wholeDraw());
    CHECK(!m.ok);
    expectRefusal(m.error, "colour attachment 1 has 1 sample(s) beside another attachment's 4: a pass's attachments share one sample count");
}

// A draw that reads a multisample target (framebuffer fetch: Maps' roads, shores and hillshade blend with what is under
// them so) reads its own sample of it, run once a sample: the stage as lowerFbRead compiles it for 4 samples -- its
// fetch slot a 2D multisample one (isamm), the sample id read, per_samp -- gets the target's own multisample descriptor
// (not a 2D view of its rows, which addresses the samples side by side as pixels: another place of the picture) and
// PER_SAMP_MODE. A stage compiled for the other count is refused by name, in either direction.
TEST(a_draw_that_reads_a_multisample_target_reads_its_own_sample_once_a_sample) {
    using namespace a6xx;
    Rig r;
    auto ms = msTarget(r);
    RenderPass pass;
    pass.color0 = ms.get();
    Program single{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "tri_fb"};
    single.samples = 4;
    {
        Encoded e(r, single, pass, wholeDraw(6));
        CHECK(!e.ok);
        expectRefusal(e.error, "tri_fb_fs_air reads [[color(0)]] through framebuffer fetch compiled for a single-sample target, and the attachment has 4 "
                               "sample(s): the program is made for the pass's count (arcturus_engine_program_new_bitcode_samples)");
    }
    Program fb = single;
    for (uint32_t i = 0; i < kMaxTextureSlots; i++) {
        if (fb.fs.k.textures[i].fbTarget != 0) fb.fs.k.textures[i].dim = kTexDimMS;
    }
    fb.fs.perSamp = 1;
    fb.fs.sampleIdRegid = regid(1, 0);
    Encoded e(r, fb, pass, wholeDraw(6));
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    const TexConst want = ms->sampledDescriptor();
    CHECK(memcmp(e.tableWords() + render::kTableFsAt / 4, want.dword, 64) == 0);
    CHECK_EQ((want.dword[0] & A6XX_TEX_CONST_0_SAMPLES__MASK), A6XX_TEX_CONST_0_SAMPLES(MSAA_FOUR));
    CHECK_EQ(e.reg(REG_A6XX_RB_SAMPLE_CNTL), A6XX_RB_SAMPLE_CNTL_PER_SAMP_MODE);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_SAMPLE_CNTL), A6XX_GRAS_SAMPLE_CNTL_PER_SAMP_MODE);
    CHECK_EQ(e.reg(REG_A6XX_GRAS_LRZ_PS_INPUT_CNTL),
             A6XX_GRAS_LRZ_PS_INPUT_CNTL_SAMPLEID | A6XX_GRAS_LRZ_PS_INPUT_CNTL_FRAGCOORDSAMPLEMODE(FRAGCOORD_SAMPLE));
    CHECK_EQ(e.reg(REG_A6XX_GRAS_RAS_MSAA_CNTL), 2u);
    // the same stage into a single-sample target: refused, as the single-sample one into the 4x target is
    auto one = target(r);
    RenderPass flat;
    flat.color0 = one.get();
    Program fb1 = fb;
    fb1.samples = 1;
    Encoded f(r, fb1, flat, wholeDraw(6));
    CHECK(!f.ok);
    expectRefusal(f.error, "tri_fb_fs_air reads [[color(0)]] through framebuffer fetch compiled for a multisample target, and the attachment has 1 "
                           "sample(s): the program is made for the pass's count (arcturus_engine_program_new_bitcode_samples)");
}

TEST(a_multisample_texture_is_cleared_whole_and_resolved_to_the_mean) {
    Rig r;
    auto ms = msTarget(r);
    auto out = target(r);
    // a Clear fills every sample: resolved, every pixel is the clear colour (0.25, 0.5, 0.75, 1 -> 40 80 bf ff)
    RenderPass pass;
    pass.color0 = ms.get();
    pass.load = LoadAction::kClear;
    const double c[4] = {0.25, 0.5, 0.75, 1.0};
    for (int i = 0; i < 4; i++) pass.clearColor[i] = c[i];
    auto cb = r.queue->commandBuffer();
    CHECK(cb->clear(pass));
    CHECK(cb->blit(*ms, 0, render::BlitRect{0, 0, 64, 64}, *out, 0, render::BlitRect{0, 0, 64, 64}, false));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    auto* px = static_cast<const uint8_t*>(out->buffer()->contents());
    uint32_t cleared = 0;
    for (uint32_t j = 0; j < 64; j++)
        for (uint32_t i = 0; i < 64; i++) cleared += memcmp(px + j * out->bytesPerRow() + i * 4, "\x40\x80\xbf\xff", 4) == 0;
    CHECK_EQ(cleared, 4096u);
    // four different samples in pixel (3, 5): its resolve is their mean, the pixels beside it the clear colour
    auto* raw = static_cast<uint8_t*>(ms->buffer()->contents()) + 5 * ms->bytesPerRow() + 3 * 16;
    const uint8_t samples[4][4] = {{0, 0, 0, 0}, {100, 0, 0, 255}, {200, 4, 0, 255}, {101, 0, 3, 255}};
    memcpy(raw, samples, 16);
    cb = r.queue->commandBuffer();
    CHECK(cb->blit(*ms, 0, render::BlitRect{0, 0, 64, 64}, *out, 0, render::BlitRect{0, 0, 64, 64}, false));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    const uint8_t* got = px + 5 * out->bytesPerRow() + 3 * 4;
    const uint8_t want[4] = {100, 1, 1, 191};   // (0+100+200+101)/4 = 100.25, (0+0+4+0)/4 = 1, (0+0+0+3)/4 = 0.75, (0+255*3)/4 = 191.25
    CHECK(memcmp(got, want, 4) == 0);
    if (memcmp(got, want, 4) != 0) std::printf("       resolved to %02x %02x %02x %02x\n", got[0], got[1], got[2], got[3]);
    CHECK(memcmp(got - 4, "\x40\x80\xbf\xff", 4) == 0);
    // a copy into a multisample texture, and a scaled resolve, are refused
    cb = r.queue->commandBuffer();
    CHECK(!cb->blit(*out, 0, render::BlitRect{0, 0, 64, 64}, *ms, 0, render::BlitRect{0, 0, 64, 64}, false));
    expectRefusal(cb->error(), "a copy into a multisample texture: its samples are drawn, cleared or resolved from, not copied into");
    cb = r.queue->commandBuffer();
    CHECK(!cb->blit(*ms, 0, render::BlitRect{0, 0, 64, 64}, *out, 0, render::BlitRect{0, 0, 32, 32}, true));
    expectRefusal(cb->error(), "a resolve that scales or filters: a multisample source is resolved pixel for pixel");
}

TEST(depth_reductions_read_physical_x_even_on_a_swizzled_view) {
    using namespace a6xx;
    if (!hasCompiler()) return;
    Rig r;
    std::string why;
    TextureDesc d;
    d.width = d.height = 64;
    d.format = PixelFormat::kDepth32Float;
    d.usage = kTextureUsageRenderTarget | kTextureUsageRead;
    auto dst = Texture::make(*r.gpu, d, &why);
    CHECK(dst);
    if (!dst) return;
    RenderPass pass;
    pass.depth = dst.get();
    pass.depthStore = StoreAction::kStore;
    Draw draw = wholeDraw(3);
    draw.depth.write = true;
    d.type = TextureType::k2DMultisample;
    d.msDepthPitch = true;
    for (unsigned n : {2u, 4u}) {
        d.samples = n;
        auto src = Texture::make(*r.gpu, d, &why);
        CHECK(src);
        if (!src) return;
        const auto physical = src->sampledDescriptor();
        for (uint8_t red : {0, 1}) {
            const uint8_t swizzle[4] = {red, 3, 4, 5};
            auto view = Texture::swizzled(src, swizzle, &why);
            CHECK(view);
            if (!view) return;
            Bindings fs;
            fs.textures = {view.get()};
            for (bool maximum : {false, true}) {
                const Program* p = depthReductionProgram(n, maximum, &why);
                CHECK(p);
                if (!p) return;
                Encoded e(r, *p, pass, draw, {}, {}, fs);
                CHECK(e.ok);
                if (!e.ok) return;
                CHECK(std::memcmp(e.tableWords() + render::kTableFsAt / 4, physical.dword, sizeof physical.dword) == 0);
            }
            // A normal sampler reading that very view must still see the requested constant.
            auto normal = texProgram();
            normal.fs.k.textures[0].dim = kTexDimMS;
            auto color = target(r);
            RenderPass cp;
            cp.color0 = color.get();
            Sampler sampler = nearestClamp();
            fs.samplers = {&sampler};
            Encoded e(r, normal, cp, wholeDraw(6), {}, {}, fs);
            CHECK(e.ok);
            if (!e.ok) return;
            CHECK_EQ(e.tableWords()[render::kTableFsAt / 4] & A6XX_TEX_CONST_0_SWIZ_X__MASK,
                     A6XX_TEX_CONST_0_SWIZ_X(red ? A6XX_TEX_ONE : A6XX_TEX_ZERO));
        }
    }
}

// Exercise the real descriptor path with an MS texture slot in the fixture
// metadata. FakeGpu validates the binding and words, not fragment arithmetic.
TEST(a_tiled_depth_read_names_the_opted_in_samples_pitch) {
    using namespace a6xx;
    Rig r;
    auto color = target(r);
    RenderPass pass;
    pass.color0 = color.get();
    auto p = texProgram();
    p.fs.k.textures[0].dim = kTexDimMS;
    Sampler s = nearestClamp();
    for (const auto format : {PixelFormat::kDepth32Float, PixelFormat::kDepth32FloatStencil8, PixelFormat::kRGBA8Unorm}) {
        for (unsigned count : {1u, 2u, 4u}) {
            TextureDesc d;
            d.type = count == 1 ? TextureType::k2D : TextureType::k2DMultisample;
            d.width = 73;
            d.height = 37;
            d.format = format;
            d.usage = kTextureUsageRenderTarget | kTextureUsageRead;
            d.samples = count;
            std::string why;
            auto legacy = Texture::make(*r.gpu, d, &why);
            d.msDepthPitch = true;
            auto actual = Texture::make(*r.gpu, d, &why);
            CHECK(legacy && actual);
            if (!legacy || !actual) return;
            const auto old = legacy->sampledDescriptor();
            const auto now = actual->sampledDescriptor();
            CHECK_EQ(old.dword[2] & A6XX_TEX_CONST_2_PITCHALIGN__MASK, A6XX_TEX_CONST_2_PITCHALIGN(2));
            CHECK_EQ(legacy->bytesPerRow(), actual->bytesPerRow());
            CHECK_EQ(legacy->buffer()->length(), actual->buffer()->length());
            if (count == 1 || format == PixelFormat::kRGBA8Unorm) {
                CHECK_EQ(old.dword[2], now.dword[2]);
                continue;
            }
            CHECK_EQ(now.dword[2], (old.dword[2] & ~A6XX_TEX_CONST_2_PITCHALIGN__MASK) |
                                    A6XX_TEX_CONST_2_PITCHALIGN(count == 2 ? 3 : 4));
            CHECK_EQ(now.dword[0] & A6XX_TEX_CONST_0_SAMPLES__MASK, A6XX_TEX_CONST_0_SAMPLES(count == 2 ? MSAA_TWO : MSAA_FOUR));
            CHECK_EQ(now.dword[0] & A6XX_TEX_CONST_0_TILE_MODE__MASK, A6XX_TEX_CONST_0_TILE_MODE(TILE6_3));
            CHECK(now.dword[3] & A6XX_TEX_CONST_3_TILE_ALL);
            Bindings fs;
            fs.textures = {actual.get()};
            fs.samplers = {&s};
            Encoded e(r, p, pass, wholeDraw(6), {}, {}, fs);
            CHECK(e.ok);
            if (!e.ok) return;
            uint32_t* words = e.tableWords() + render::kTableFsAt / 4;
            CHECK(memcmp(words, now.dword, sizeof now.dword) == 0);
            Raw raw(r);
            CHECK_EQ(raw.submit(e.stream.words()), 0);
            words[2] = (words[2] & ~A6XX_TEX_CONST_2_PITCHALIGN__MASK) | A6XX_TEX_CONST_2_PITCHALIGN(1);
            CHECK_EQ(raw.submit(e.stream.words()), ETIMEDOUT);
            CHECK(has(r.fake->stats().lastFault, "a sampled 32-bit depth layout"));
        }
    }
}

// A depth texture sampled (a shadow map's lookup): tri_shadow_fs compares each pixel's texel of a Depth32Float texture
// with REF through a Less sampler. The FS's table holds the tiled view (TILE6_3, TILE_ALL), which the fake reads as the
// depth layout; the same draw with TILE_ALL taken off that descriptor is refused by the fake (the twin: its rule bites).
TEST(a_draw_samples_a_depth_texture_through_a_compare_sampler) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    auto depth = depthTarget(r, 64, 64, kTextureUsageRenderTarget | kTextureUsageRead);
    std::string why;
    auto refBuf = newBuffer(*r.gpu, 16, &why);
    CHECK(depth != nullptr && refBuf != nullptr);
    if (depth == nullptr || refBuf == nullptr) return;
    *static_cast<float*>(refBuf->contents()) = 0.5f;
    SamplerDesc sdesc;
    sdesc.compareFunction = 1;   // Less
    Sampler smp;
    CHECK(makeSampler(sdesc, &smp, &why));
    const Program p{kernels::tri_flat_vs_air, kernels::tri_shadow_fs_air, Linkage{}, "tri_shadow"};
    RenderPass pass;
    pass.color0 = t.get();
    Bindings fsb;
    fsb.buffers = {Binding{refBuf.get(), 0}};
    fsb.textures = {depth.get()};
    fsb.samplers = {&smp};
    Encoded e(r, p, pass, wholeDraw(6), render::Options{}, Bindings{}, fsb);
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    const uint32_t* texWords = e.tableWords() + render::kTableFsAt / 4;
    CHECK_EQ((texWords[0] & A6XX_TEX_CONST_0_TILE_MODE__MASK) >> A6XX_TEX_CONST_0_TILE_MODE__SHIFT, uint32_t(TILE6_3));
    CHECK((texWords[3] & A6XX_TEX_CONST_3_TILE_ALL) != 0);
    CHECK_EQ((e.tableWords()[(render::kTableFsAt + 16 * 64) / 4 + 1] & A6XX_TEX_SAMP_1_COMPARE_FUNC__MASK) >> A6XX_TEX_SAMP_1_COMPARE_FUNC__SHIFT, 1u);
    auto cb = drawOnce(r, p, pass, wholeDraw(6), render::Options{}, Bindings{}, fsb);
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().faults, 0u);
    // Every Metal compare enum in an actual FS binding. Never encodes as
    // zero too: the shader instruction, tested in compiler_test, requests comparison.
    for (uint32_t filter = 0; filter < 2; ++filter) {
        for (uint32_t fn = 0; fn < 8; ++fn) {
            sdesc.compareFunction = fn;
            sdesc.minFilter = sdesc.magFilter = filter;
            CHECK(makeSampler(sdesc, &smp, &why));
            Encoded draw(r, p, pass, wholeDraw(6), render::Options{}, Bindings{}, fsb);
            CHECK(draw.ok);
            if (!draw.ok) continue;
            const auto* d = draw.tableWords() + (render::kTableFsAt + 16 * 64) / 4;
            CHECK_EQ((d[1] & A6XX_TEX_SAMP_1_COMPARE_FUNC__MASK) >> A6XX_TEX_SAMP_1_COMPARE_FUNC__SHIFT, fn);
            CHECK_EQ((d[0] & A6XX_TEX_SAMP_0_XY_MAG__MASK) >> A6XX_TEX_SAMP_0_XY_MAG__SHIFT, filter);
            CHECK_EQ((d[0] & A6XX_TEX_SAMP_0_XY_MIN__MASK) >> A6XX_TEX_SAMP_0_XY_MIN__SHIFT, filter);
        }
    }
    // the twin: the encoded words run raw, as they are (the control) and then with TILE_ALL taken off the descriptor in
    // their table
    Raw raw(r);
    const uint32_t faultsBefore = r.fake->stats().faults;
    CHECK_EQ(raw.submit(e.stream.words()), 0);
    CHECK_EQ(r.fake->stats().faults, faultsBefore);
    e.tableWords()[render::kTableFsAt / 4 + 3] &= ~A6XX_TEX_CONST_3_TILE_ALL;
    CHECK_EQ(raw.submit(e.stream.words()), ETIMEDOUT);
    CHECK(has(r.fake->stats().lastFault, "tile mode 3 without TILE_ALL"));
}

// Culling: MTLCullMode as CULL_FRONT / CULL_BACK, and FRONT_CW for Metal's Clockwise front -- the phone's answer (probe
// 9cu), the opposite of what the negative y scale suggested; no cull with CounterClockwise is all three bits clear
TEST(a_draw_culls_as_its_cull_mode_and_winding_say) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    auto su = [&](uint32_t cull, uint32_t winding) {
        Draw d = wholeDraw();
        d.cullMode = cull;
        d.winding = winding;
        Encoded e(r, flatProgram(), pass, d);
        CHECK(e.ok);
        return e.reg(REG_A6XX_GRAS_SU_CNTL) & (A6XX_GRAS_SU_CNTL_CULL_FRONT | A6XX_GRAS_SU_CNTL_CULL_BACK | A6XX_GRAS_SU_CNTL_FRONT_CW);
    };
    CHECK_EQ(su(0, 1), 0u);
    CHECK_EQ(su(0, 0), A6XX_GRAS_SU_CNTL_FRONT_CW);
    CHECK_EQ(su(2, 0), A6XX_GRAS_SU_CNTL_CULL_BACK | A6XX_GRAS_SU_CNTL_FRONT_CW);
    CHECK_EQ(su(1, 1), A6XX_GRAS_SU_CNTL_CULL_FRONT);
    CHECK_EQ(su(2, 1), A6XX_GRAS_SU_CNTL_CULL_BACK);
    Draw bad = wholeDraw();
    bad.cullMode = 3;
    Encoded e(r, flatProgram(), pass, bad);
    CHECK(!e.ok);
    expectRefusal(e.error, "cull mode 3, winding 0: MTLCullMode is 0 to 2, MTLWinding 0 or 1");
}

// A slice as a render target (sokol's cubemaprt draws each face of a cube): RB_MRT_BASE the face's memory, slices
// sliceBytes apart; face 0 is the control (the texture's own address), and a face past the six is refused.
TEST(a_draw_into_a_cube_face_aims_at_that_face) {
    using namespace a6xx;
    Rig r;
    TextureDesc d;
    d.type = TextureType::kCube;
    d.width = d.height = 64;
    d.depth = 6;
    d.usage = kTextureUsageRead | kTextureUsageRenderTarget;
    std::string why;
    auto cube = Texture::make(*r.gpu, d, &why);
    CHECK(cube != nullptr);
    if (cube == nullptr) {
        std::printf("       %s\n", why.c_str());
        return;
    }
    auto base = [](const Encoded& e) { return uint64_t(e.reg(REG_A6XX_RB_MRT_BASE)) | uint64_t(e.reg(REG_A6XX_RB_MRT_BASE + 1)) << 32; };
    RenderPass pass;
    pass.color0 = cube.get();
    Encoded e0(r, flatProgram(), pass, wholeDraw());
    CHECK(e0.ok);
    CHECK_EQ(base(e0), cube->gpuAddress());
    pass.slice = 3;
    Encoded e3(r, flatProgram(), pass, wholeDraw());
    CHECK(e3.ok);
    CHECK_EQ(base(e3), cube->gpuAddress() + 3 * cube->sliceBytes());
    auto cb = drawOnce(r, flatProgram(), pass, wholeDraw());
    CHECK(cb->status() == CommandBuffer::kCompleted);
    pass.slice = 6;
    Encoded e6(r, flatProgram(), pass, wholeDraw());
    CHECK(!e6.ok);
    expectRefusal(e6.error, "slice 6 of a texture of 6");
}

// Two passes into one cube, face 0 then face 3, in one command buffer and neither asking for a Clear (each face of a
// cube map drawn by an encoder of its own, its load action Load or DontCare): the second is a pass of its own aimed at
// face 3, not a draw joined to face 0's pass. The same for a depth array's layers (a shadow map's cascades), whose
// depth slice alone differs. The control: two draws into face 0 still share their one pass.
TEST(a_draw_into_another_slice_of_the_same_texture_begins_a_pass_of_its_own) {
    Rig r;
    TextureDesc d;
    d.type = TextureType::kCube;
    d.width = d.height = 64;
    d.depth = 6;
    d.usage = kTextureUsageRead | kTextureUsageRenderTarget;
    TextureDesc zd;
    zd.type = TextureType::k2DArray;
    zd.format = PixelFormat::kDepth32Float;
    zd.width = zd.height = 64;
    zd.depth = 4;
    zd.usage = kTextureUsageRead | kTextureUsageRenderTarget;
    std::string why;
    auto cube = Texture::make(*r.gpu, d, &why);
    auto z = cube != nullptr ? Texture::make(*r.gpu, zd, &why) : nullptr;
    CHECK(z != nullptr);
    if (z == nullptr) {
        std::printf("       %s\n", why.c_str());
        return;
    }
    auto run = [&](const RenderPass& a, const RenderPass& b, const Draw& dr) {
        const uint32_t before = r.fake->stats().passes;
        auto cb = r.queue->commandBuffer();
        CHECK(cb->draw(flatProgram(), a, dr, Bindings{}, Bindings{}));
        CHECK(cb->draw(flatProgram(), b, dr, Bindings{}, Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
        return r.fake->stats().passes - before;
    };
    RenderPass face0;
    face0.color0 = cube.get();
    face0.load = LoadAction::kDontCare;
    RenderPass face3 = face0;
    face3.slice = 3;
    CHECK_EQ(run(face0, face0, wholeDraw()), 1u);
    CHECK_EQ(run(face0, face3, wholeDraw()), 2u);
    CHECK_EQ(r.fake->stats().lastDraw.mrtBase, cube->gpuAddress() + 3 * cube->sliceBytes());
    auto t = target(r);
    RenderPass layer0;
    layer0.color0 = t.get();
    layer0.depth = z.get();
    layer0.depthLoad = LoadAction::kDontCare;
    RenderPass layer2 = layer0;
    layer2.depthSlice = 2;
    Draw dr = wholeDraw();
    dr.depth = DepthState{1, true};
    CHECK_EQ(run(layer0, layer2, dr), 2u);
    CHECK_EQ(r.fake->stats().lastDraw.depthBase, z->gpuAddress() + 2 * z->sliceBytes());
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// A depth texture of mip levels (sokol's miprender draws every level with depth): each level its own tiled layout, the
// RB told the level's base and pitch. Level 0 is the control: the texture's own address and pitch.
TEST(a_draw_into_a_depth_mip_level_aims_at_that_level) {
    using namespace a6xx;
    Rig r;
    TextureDesc dd;
    dd.format = PixelFormat::kDepth32Float;
    dd.width = dd.height = 256;
    dd.mipLevels = 9;
    dd.usage = kTextureUsageRenderTarget;
    TextureDesc cd;
    cd.width = cd.height = 256;
    cd.mipLevels = 9;
    cd.usage = kTextureUsageRenderTarget | kTextureUsageRead;
    std::string why;
    auto depth = Texture::make(*r.gpu, dd, &why);
    auto colour = depth ? Texture::make(*r.gpu, cd, &why) : nullptr;
    CHECK(colour != nullptr);
    if (colour == nullptr) {
        std::printf("       %s\n", why.c_str());
        return;
    }
    const TextureLevel L2 = depth->level(2);
    CHECK_EQ(L2.width, 64u);
    CHECK_EQ(L2.pitch, 256u);
    CHECK_EQ(L2.offset % 4096, 0u);
    CHECK_EQ(depth->level(1).offset, 256u * 1024);   // level 0: 256 rows of 1024 bytes
    auto base = [](const Encoded& e) { return uint64_t(e.reg(REG_A6XX_RB_DEPTH_BUFFER_BASE)) | uint64_t(e.reg(REG_A6XX_RB_DEPTH_BUFFER_BASE + 1)) << 32; };
    for (uint32_t level : {0u, 2u}) {
        RenderPass pass;
        pass.color0 = colour.get();
        pass.level = level;
        pass.depth = depth.get();
        pass.depthLevel = level;
        pass.depthLoad = LoadAction::kClear;
        pass.clearDepth = 1.0;
        Draw d = wholeDraw(3, 256 >> level, 256 >> level);
        d.depth = DepthState{1, true};
        Encoded e(r, flatProgram(), pass, d);
        CHECK(e.ok);
        if (!e.ok) std::printf("       %s\n", e.error.c_str());
        CHECK_EQ(base(e), depth->levelAddress(level));
        CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_BUFFER_PITCH) << 6, uint32_t(depth->level(level).pitch));
        auto cb = drawOnce(r, flatProgram(), pass, d);
        CHECK(cb->status() == CommandBuffer::kCompleted);
        if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    }
}

// A vertex stage whose corners are a module constant table (tri_arr_vs, sokol's bufferless triangle): ir3 pushes the
// table from its constant-data UBO, and the draw loads those words direct from the program's own. The pushed words
// must be the table: (-1, -1, 0, 1) first, (1, -1, 0, 1) after it, which an unwritten range (zeros) is not.
TEST(a_vertex_stage_reads_its_constant_table) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    const Program p{kernels::tri_arr_vs_air, kernels::tri_flat_fs_air, Linkage{}, "tri_arr"};
    CHECK(p.vs.k.constantDataUbo != 0);
    CHECK(p.vs.k.constantDataSize >= 96u);   // the table, padded by ir3 to its vec4 rows
    Encoded e(r, p, pass, wholeDraw(6));
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    // the direct CP_LOAD_STATE6_GEOM of the vertex constants carries the table's words
    bool found = false;
    const float first[8] = {-1, -1, 0, 1, 1, -1, 0, 1};
    for (size_t i = e.find(CP_LOAD_STATE6_GEOM); i != size_t(-1) && !found; i = e.find(CP_LOAD_STATE6_GEOM, i + 1)) {
        const uint32_t w0 = e.stream.words()[i + 1];
        if (((w0 & CP_LOAD_STATE6_0_STATE_TYPE__MASK) >> CP_LOAD_STATE6_0_STATE_TYPE__SHIFT) != ST6_CONSTANTS ||
            ((w0 & CP_LOAD_STATE6_0_STATE_SRC__MASK) >> CP_LOAD_STATE6_0_STATE_SRC__SHIFT) != SS6_DIRECT) continue;
        found = memcmp(&e.stream.words()[i + 4], first, sizeof first) == 0;
    }
    CHECK(found);
    auto cb = drawOnce(r, p, pass, wholeDraw(6));
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
}

// An indirect draw (-drawPrimitives:indirectBuffer:...) reads its counts and starts as the GPU runs it. The twin that
// shows it: the words change after the draw is recorded and before the commit, and the draw runs the new ones -- the
// count, the instances, and the first vertex the CP puts in VFD_INDEX_OFFSET. An offset off 4 is refused.
TEST(an_indirect_draw_reads_its_arguments_when_it_runs) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    Program p = handProgram();
    std::string why;
    auto args = newBuffer(*r.gpu, 64, &why);
    CHECK(args != nullptr);
    if (args == nullptr) return;
    uint32_t* w = static_cast<uint32_t*>(args->contents());
    w[1] = 3;   // vertexCount, instanceCount, vertexStart, baseInstance at offset 4
    w[2] = 1;
    w[3] = 0;
    w[4] = 0;
    Draw d = wholeDraw(3);
    d.indirect = args.get();
    d.indirectOffset = 4;
    auto cb = r.queue->commandBuffer();
    CHECK(cb->draw(p, pass, d, Bindings{}, Bindings{}));
    if (!cb->error().empty()) std::printf("       %s\n", cb->error().c_str());
    w[1] = 6;
    w[2] = 2;
    w[3] = 9;
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    FakeGpu::Stats s = r.fake->stats();
    CHECK_EQ(s.faults, 0u);
    if (s.faults != 0) std::printf("       %s\n", s.lastFault.c_str());
    CHECK_EQ(s.lastDraw.numIndices, 6u);
    CHECK_EQ(s.lastDraw.numInstances, 2u);
    CHECK_EQ(s.lastDraw.vertexIndexOffset, 9u);
    d.indirectOffset = 2;
    auto bad = drawOnce(r, p, pass, d);
    CHECK(bad->status() != CommandBuffer::kCompleted);
    CHECK(bad->error().find("at a multiple of 4") != std::string::npos);
}

// A parallel render encoder's sub-encoders record into command buffers of their own and are appended in the order they
// were made: append(other) takes OTHER's packets, uses and kept objects as if recorded here. The twin is the order: A
// (3 vertices) then B (6) leaves B's draw last, B then A leaves A's. An error OTHER ended in is the parent's.
TEST(append_runs_another_command_buffers_work_after_this_ones) {
    Rig r;
    auto t = target(r);
    RenderPass pass;
    pass.color0 = t.get();
    Program p = handProgram();
    for (const bool aFirst : {true, false}) {
        auto parent = r.queue->commandBuffer();
        auto a = r.queue->commandBuffer();
        auto b = r.queue->commandBuffer();
        CHECK(a->draw(p, pass, wholeDraw(3), Bindings{}, Bindings{}));
        CHECK(b->draw(p, pass, wholeDraw(6), Bindings{}, Bindings{}));
        CHECK(parent->append(aFirst ? *a : *b));
        CHECK(parent->append(aFirst ? *b : *a));
        const uint64_t before = r.fake->stats().draws;
        parent->commit();
        parent->waitUntilCompleted();
        CHECK(parent->status() == CommandBuffer::kCompleted);
        FakeGpu::Stats s = r.fake->stats();
        CHECK_EQ(s.faults, 0u);
        CHECK_EQ(s.draws - before, 2u);
        CHECK_EQ(s.lastDraw.numIndices, aFirst ? 6u : 3u);
    }
    auto parent = r.queue->commandBuffer();
    auto bad = r.queue->commandBuffer();
    Draw zero = wholeDraw(3);
    zero.vertexCount = 0;
    CHECK(!bad->draw(p, pass, zero, Bindings{}, Bindings{}));
    CHECK(!parent->append(*bad));
    CHECK(parent->error().find("a draw of 0 vertices") != std::string::npos);
}

// generateMipmaps of a cube: every face's levels from its own level 0 (a blit addresses slice 0 alone, so each
// (level, slice) goes through its one-level 2D view). Face 3 holds a checkerboard of 0x60 and 0x20, which averages to
// 0x40 at level 1; face 0 holds zeros and keeps them -- the twin that says the faces were not mixed.
TEST(generate_mipmaps_of_a_cube_makes_each_faces_own_levels) {
    Rig r;
    std::string why;
    TextureDesc d;
    d.type = TextureType::kCube;
    d.format = PixelFormat::kRGBA8Unorm;
    d.width = d.height = 16;
    d.depth = 6;
    d.mipLevels = 3;
    d.usage = kTextureUsageRead | kTextureUsageRenderTarget;
    auto cube = Texture::make(*r.gpu, d, &why);
    CHECK(cube != nullptr);
    if (cube == nullptr) return;
    std::vector<uint32_t> face(16 * 16);
    for (uint32_t y = 0; y < 16; y++)
        for (uint32_t x = 0; x < 16; x++) face[y * 16 + x] = (x + y) % 2 ? 0x60606060u : 0x20202020u;
    CHECK(cube->replaceSlices(0, 0, 0, 3, 16, 16, 1, face.data(), 64, 1024, &why));
    auto cb = r.queue->commandBuffer();
    CHECK(cb->generateMipmaps(*cube));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    std::vector<uint32_t> l1(8 * 8, 0), z1(8 * 8, 1);
    CHECK(cube->readSlices(1, 0, 0, 3, 8, 8, 1, l1.data(), 32, 256, &why));
    CHECK(cube->readSlices(1, 0, 0, 0, 8, 8, 1, z1.data(), 32, 256, &why));
    bool all40 = true, zeros = true;
    for (uint32_t v : l1) all40 = all40 && v == 0x40404040u;
    for (uint32_t v : z1) zeros = zeros && v == 0;
    CHECK(all40);
    CHECK(zeros);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// generateMipmaps of a volume: each plane of a level the average of the two above it, and of four pixels in each. Planes
// of 0x20, 0x60, 0x40 and 0x80 give 0x40 and 0x60, and those 0x50.
TEST(generate_mipmaps_of_a_volume_averages_its_planes) {
    Rig r;
    std::string why;
    TextureDesc d;
    d.type = TextureType::k3D;
    d.format = PixelFormat::kRGBA8Unorm;
    d.width = d.height = 16;
    d.depth = 4;
    d.mipLevels = 3;
    d.usage = kTextureUsageRead | kTextureUsageRenderTarget;
    auto t = Texture::make(*r.gpu, d, &why);
    CHECK(t != nullptr);
    if (t == nullptr) return;
    const uint32_t value[4] = {0x20202020u, 0x60606060u, 0x40404040u, 0x80808080u};
    for (uint32_t z = 0; z < 4; z++) {
        const std::vector<uint32_t> plane(16 * 16, value[z]);
        CHECK(t->replaceSlices(0, 0, 0, z, 16, 16, 1, plane.data(), 64, 0, &why));
    }
    auto cb = r.queue->commandBuffer();
    CHECK(cb->generateMipmaps(*t));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    auto all = [&](uint32_t l, uint32_t z, uint32_t side, uint32_t want) {
        std::vector<uint32_t> got(side * side, 0);
        CHECK(t->readSlices(l, 0, 0, z, side, side, 1, got.data(), side * 4, 0, &why));
        for (uint32_t v : got) if (v != want) return false;
        return true;
    };
    CHECK(all(1, 0, 8, 0x40404040u));
    CHECK(all(1, 1, 8, 0x60606060u));
    CHECK(all(2, 0, 4, 0x50505050u));
    CHECK(all(0, 3, 16, 0x80808080u));
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// The same of a signed and of a 16-bit format, of a plane past the level's, and of a format the 2D engine does not scale:
// the last is left out, and the rest of the command buffer is done.
TEST(volume_levels_of_norm_formats_and_the_planes_of_a_level) {
    Rig r;
    std::string why;
    TextureDesc d;
    d.type = TextureType::k3D;
    d.width = d.height = 8;
    d.depth = 2;
    d.mipLevels = 2;
    d.usage = kTextureUsageRead | kTextureUsageRenderTarget;
    d.format = PixelFormat::kR8Snorm;
    auto s8 = Texture::make(*r.gpu, d, &why);
    d.format = PixelFormat::kR16Unorm;
    auto u16 = Texture::make(*r.gpu, d, &why);
    CHECK(s8 != nullptr && u16 != nullptr);
    if (!s8 || !u16) return;
    for (uint32_t z = 0; z < 2; z++) {
        const std::vector<int8_t> a(64, z ? int8_t(-100) : int8_t(20));
        const std::vector<uint16_t> b(64, z ? 50000 : 10000);
        CHECK(s8->replaceSlices(0, 0, 0, z, 8, 8, 1, a.data(), 8, 0, &why));
        CHECK(u16->replaceSlices(0, 0, 0, z, 8, 8, 1, b.data(), 16, 0, &why));
    }
    auto cb = r.queue->commandBuffer();
    CHECK(cb->generateMipmaps(*s8));
    CHECK(cb->generateMipmaps(*u16));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    std::vector<int8_t> a(16, 0);
    std::vector<uint16_t> b(16, 0);
    CHECK(s8->readSlices(1, 0, 0, 0, 4, 4, 1, a.data(), 4, 0, &why));
    CHECK(u16->readSlices(1, 0, 0, 0, 4, 4, 1, b.data(), 8, 0, &why));
    bool good = true;
    for (int8_t v : a) good = good && v == -40;
    for (uint16_t v : b) good = good && v == 30000;
    CHECK(good);
    CHECK_EQ(r.fake->stats().faults, 0u);

    d.format = PixelFormat::kRGB9E5Float;
    auto shared = Texture::make(*r.gpu, d, &why);
    if (!shared) {
        d.usage = kTextureUsageRead;
        shared = Texture::make(*r.gpu, d, &why);
    }
    CHECK(shared != nullptr);
    if (!shared) return;
    std::shared_ptr<Buffer> data = newBuffer(*r.gpu, 256, &why);
    CHECK(data != nullptr);
    if (!data) return;
    memset(data->contents(), 0, 256);
    auto other = r.queue->commandBuffer();
    other->setSkipRefused(true);
    CHECK(!other->generateMipmaps(*shared));
    CHECK(other->fill(*data, 0, 256, 0x5a));
    other->commit();
    other->waitUntilCompleted();
    CHECK(other->status() == CommandBuffer::kCompleted);
    CHECK_EQ(static_cast<uint8_t*>(data->contents())[255], 0x5a);
}

// RGB10A2Unorm, Resident Evil 4's main colour target: FMT 10_10_10_2_UNORM to the TP and 10_10_10_2_UNORM_DEST to the
// RB (fd6_format_table.c's colour column) -- a draw into it names the second in RB_MRT_BUF_INFO, and a 2D copy reads
// the first and writes the second, giving the words back as they were. The twin: RGBA8, whose two columns are one.
TEST(rgb10a2_is_drawn_through_its_own_colour_format) {
    using namespace a6xx;
    Rig r;
    std::string why;
    TextureDesc d;
    d.format = PixelFormat::kRGB10A2Unorm;
    d.width = d.height = 16;
    d.usage = kTextureUsageRead | kTextureUsageRenderTarget;
    auto t = Texture::make(*r.gpu, d, &why);
    auto u = Texture::make(*r.gpu, d, &why);
    CHECK(t != nullptr && u != nullptr);
    if (t == nullptr || u == nullptr) return;
    RenderPass pass;
    pass.color0 = t.get();
    auto cb = drawOnce(r, flatProgram(), pass, wholeDraw(6, 16, 16));
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().lastDraw.mrtFormats[0], uint32_t(FMT6_10_10_10_2_UNORM_DEST));
    std::vector<uint32_t> words(16 * 16), back(16 * 16, 0);
    for (uint32_t i = 0; i < words.size(); i++) words[i] = 0x9e3779b1u * (i + 1);
    CHECK(t->replace(0, 0, 0, 16, 16, words.data(), 64, &why));
    auto cb2 = r.queue->commandBuffer();
    CHECK(cb2->blit(*t, 0, render::BlitRect{0, 0, 16, 16}, *u, 0, render::BlitRect{0, 0, 16, 16}, false));
    cb2->commit();
    cb2->waitUntilCompleted();
    CHECK(cb2->status() == CommandBuffer::kCompleted);
    if (cb2->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb2->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK(u->read(0, 0, 0, 16, 16, back.data(), 64, &why));
    CHECK(back == words);
    TextureDesc rgba = d;
    rgba.format = PixelFormat::kRGBA8Unorm;
    auto v = Texture::make(*r.gpu, rgba, &why);
    RenderPass p2;
    p2.color0 = v.get();
    auto cb3 = drawOnce(r, flatProgram(), p2, wholeDraw(6, 16, 16));
    CHECK_EQ(r.fake->stats().lastDraw.mrtFormats[0], uint32_t(FMT6_8_8_8_8_UNORM));
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// A depth 2D array, a shadow map's cascades as Resident Evil 4 makes them (Depth32Float, drawn into and sampled): each
// layer a tiled plane (the rows to 16, the plane 4096-aligned), a pass drawing into layer 2 points RB_DEPTH_BUFFER_BASE
// two planes on, and the array's descriptor reads every layer TILE6_3, ARRAY_PITCH one plane, DEPTH the layers. The
// twin: layer 0 is the base itself. A stencil format in an array is still refused.
TEST(a_depth_array_is_drawn_layer_by_layer_and_sampled_whole) {
    using namespace a6xx;
    Rig r;
    std::string why;
    auto t = target(r);
    TextureDesc d;
    d.type = TextureType::k2DArray;
    d.format = PixelFormat::kDepth32Float;
    d.width = d.height = 64;
    d.depth = 4;
    d.usage = kTextureUsageRead | kTextureUsageRenderTarget;
    auto z = Texture::make(*r.gpu, d, &why);
    CHECK(z != nullptr);
    if (z == nullptr) {
        std::printf("       %s\n", why.c_str());
        return;
    }
    const uint64_t plane = z->depthPlaneBytes();
    CHECK_EQ(z->sliceBytes(), plane);
    CHECK(z->buffer()->length() >= plane * 4);
    for (uint32_t layer : {0u, 2u}) {
        RenderPass pass;
        pass.color0 = t.get();
        pass.depth = z.get();
        pass.depthSlice = layer;
        pass.depthLoad = LoadAction::kClear;
        Draw dr = wholeDraw();
        dr.depth = DepthState{1, true};
        auto cb = drawOnce(r, flatProgram(), pass, dr);
        CHECK(cb->status() == CommandBuffer::kCompleted);
        if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
        CHECK_EQ(r.fake->stats().lastDraw.depthBase, z->gpuAddress() + layer * plane);
    }
    const TexConst s = z->sampledDescriptor();
    CHECK_EQ((s.dword[0] & A6XX_TEX_CONST_0_TILE_MODE__MASK) >> A6XX_TEX_CONST_0_TILE_MODE__SHIFT, uint32_t(TILE6_3));
    CHECK_EQ((s.dword[3] & A6XX_TEX_CONST_3_ARRAY_PITCH__MASK) >> A6XX_TEX_CONST_3_ARRAY_PITCH__SHIFT << 12, plane);
    CHECK_EQ((s.dword[5] & A6XX_TEX_CONST_5_DEPTH__MASK) >> A6XX_TEX_CONST_5_DEPTH__SHIFT, 4u);
    TextureDesc ds = d;
    ds.format = PixelFormat::kDepth32FloatStencil8;
    CHECK(Texture::make(*r.gpu, ds, &why) == nullptr);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// ...and a layer past the array's, or a layer of a depth texture that is not an array, is refused by name.
TEST(a_depth_slice_past_the_layers_is_refused) {
    Rig r;
    std::string why;
    auto t = target(r);
    auto flat = depthTarget(r);
    RenderPass pass;
    pass.color0 = t.get();
    pass.depth = flat.get();
    pass.depthSlice = 1;
    Encoded e(r, flatProgram(), pass, wholeDraw());
    CHECK(!e.ok);
    expectRefusal(e.error, "depth slice 1 of a depth texture of 1 layer(s)");
}

// A surface's texture viewed whole in another colour format of as many bytes a pixel (mediaserverd's MPS reads an
// RGBA8 one as R32Uint): the same rows, address and pitch; a format of another size, or a single level of it, refused.
TEST(a_surface_texture_views_in_a_format_of_the_same_size) {
    Rig r;
    r.fake->addSurface(7, 64, 64, 256, 0x52474241u);
    TextureDesc d;
    d.format = PixelFormat::kRGBA8Unorm;
    d.width = d.height = 64;
    d.usage = kTextureUsageRead;
    std::string why;
    auto t = Texture::wrapSurface(*r.gpu, 7, d, &why);
    CHECK(t != nullptr);
    if (t == nullptr) return;
    auto v = Texture::view(t, PixelFormat::kR32Uint, TextureType::k2D, 0, 1, 0, 1, &why);
    CHECK(v != nullptr);
    if (v != nullptr) {
        CHECK_EQ(v->gpuAddress(), t->gpuAddress());
        CHECK_EQ(v->bytesPerRow(), t->bytesPerRow());
        CHECK(v->format() == PixelFormat::kR32Uint);
    }
    CHECK(Texture::view(t, PixelFormat::kRG8Unorm, TextureType::k2D, 0, 1, 0, 1, &why) == nullptr);
}

// A surface reads in the colour formats of the size its FourCC names: 'L00h' (one half) as R16Float, not as RGBA8Unorm;
// a FourCC this list does not know is refused whatever the format.
TEST(a_surface_reads_in_the_formats_of_its_fourccs_size) {
    Rig r;
    r.fake->addSurface(8, 64, 64, 128, 0x4c303068u);   // 'L00h'
    r.fake->addSurface(9, 64, 64, 256, 0x41424344u);   // 'ABCD', not a format
    TextureDesc d;
    d.format = PixelFormat::kR16Float;
    d.width = d.height = 64;
    d.usage = kTextureUsageRead;
    std::string why;
    CHECK(Texture::wrapSurface(*r.gpu, 8, d, &why) != nullptr);
    TextureDesc four = d;
    four.format = PixelFormat::kRGBA8Unorm;
    CHECK(Texture::wrapSurface(*r.gpu, 8, four, &why) == nullptr);
    CHECK(Texture::wrapSurface(*r.gpu, 9, four, &why) == nullptr);
    CHECK(has(why, "IOSurface 9's pixel format 1094861636 is not RGBA8Unorm's"));
}

// A wider format over a surface names its bytes as fewer pixels (the live wallpaper writes a 'BGRA' surface through
// RGBA32Uint, a texel for four pixels): accepted while the texture's row fits the surface's -- 16 RGBA32Uint texels over
// 64 BGRA pixels -- and refused when it does not (17). A narrower format than the surface's is still refused.
TEST(a_wider_format_reads_a_surface_as_fewer_pixels) {
    Rig r;
    r.fake->addSurface(10, 64, 64, 256, 0x42475241u);
    TextureDesc d;
    d.format = PixelFormat::kRGBA32Uint;
    d.width = 16;
    d.height = 64;
    d.usage = kTextureUsageWrite;
    std::string why;
    auto t = Texture::wrapSurface(*r.gpu, 10, d, &why);
    CHECK(t != nullptr);
    if (t == nullptr) std::printf("       %s\n", why.c_str());
    TextureDesc wide = d;
    wide.width = 17;
    CHECK(Texture::wrapSurface(*r.gpu, 10, wide, &why) == nullptr);
    TextureDesc narrow = d;
    narrow.format = PixelFormat::kRG8Unorm;
    narrow.width = 64;
    CHECK(Texture::wrapSurface(*r.gpu, 10, narrow, &why) == nullptr);
}

// GMEM. The fake rasterizes nothing, so a tile holds what its load put there and GMEM starts each tile as 0xcd: a
// target whose every pixel is its own coordinates comes back unchanged only if every tile was loaded from and stored to
// the right rows, at the right place in GMEM, and the tiles cover it -- a store without its load, a tile in the wrong
// place or a gap all show as pixels that differ.
namespace {
void fillCoords(Texture& t, uint32_t salt = 0) {
    auto* p = static_cast<uint8_t*>(t.contents());
    const uint32_t bpp = t.info().bytesPerPixel;
    for (uint32_t y = 0; y < t.height(); y++) {
        for (uint32_t x = 0; x < t.width(); x++) {
            const uint32_t v = (y << 16 | x) ^ salt;
            for (uint32_t b = 0; b < bpp; b += 4) std::memcpy(p + y * t.bytesPerRow() + x * bpp + b, &v, 4);
        }
    }
}
uint32_t coordsWrong(const Texture& t, uint32_t salt = 0) {
    const auto* p = static_cast<const uint8_t*>(t.contents());
    const uint32_t bpp = t.info().bytesPerPixel;
    uint32_t wrong = 0;
    for (uint32_t y = 0; y < t.height(); y++) {
        for (uint32_t x = 0; x < t.width(); x++) {
            const uint32_t v = (y << 16 | x) ^ salt;
            for (uint32_t b = 0; b < bpp; b += 4) wrong += std::memcmp(p + y * t.bytesPerRow() + x * bpp + b, &v, 4) != 0;
        }
    }
    return wrong;
}
}  // namespace

TEST(the_gmem_plan_fits_the_bins_in_gmem_and_covers_the_target) {
    Rig r;
    for (const auto& [w, h, f] : {std::tuple<uint32_t, uint32_t, PixelFormat>{1125, 2436, PixelFormat::kBGRA8Unorm}, {1125, 2436, PixelFormat::kRGBA16Float},
                                  {64, 64, PixelFormat::kRGBA8Unorm}, {2048, 100, PixelFormat::kRGBA8Unorm}, {17, 3, PixelFormat::kRGBA8Unorm}}) {
        auto t = target(r, w, h, kTextureUsageRenderTarget | kTextureUsageRead, f);
        RenderPass a;
        a.color0 = t.get();
        render::GmemPlan p;
        std::string why;
        CHECK(render::gmemPlan(a, &p, &why));
        const uint32_t bpp = t->info().bytesPerPixel;
        CHECK(p.binW % 32 == 0 && p.binH % 16 == 0 && p.binW <= 1024 && p.binH <= 1008);
        CHECK(uint64_t(p.binW) * p.binH * bpp <= a6xx::kGmemCcuColorOffset);
        CHECK(p.cols * p.binW >= w && (p.cols - 1) * p.binW < w && p.rows * p.binH >= h && (p.rows - 1) * p.binH < h);
        std::printf("       %ux%u %s: %u x %u tiles of %u x %u\n", w, h, t->info().name, p.cols, p.rows, p.binW, p.binH);
    }
    // the screen at 4 bytes a pixel: two columns of 576 and twelve rows of 208, 24 tiles (the A635: 491,520 bytes below
    // the colour cache, 491520 / (576 * 4) = 213 rows, 208 in 16s, 2436 in 12 rows of 203 -> 208). The A650: 1,130,496
    // bytes, 1130496 / 2304 = 490 -> 480 rows, 2436 in 6 rows of 406 -> 416: six rows of 416, 12 tiles
    {
        auto t = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        RenderPass a;
        a.color0 = t.get();
        render::GmemPlan p;
        CHECK(render::gmemPlan(a, &p, nullptr));
        CHECK(p.cols == 2 && p.rows == (ARCTURUS_ENGINE_CHIP == 635 ? 12u : 6u) && p.binW == 576 && p.binH == (ARCTURUS_ENGINE_CHIP == 635 ? 208u : 416u));
    }
    // what stays in sysmem: a second colour attachment of another size, an integer target
    {
        auto t = target(r), u = target(r, 32, 32);
        RenderPass a;
        a.color0 = t.get();
        a.more[0].texture = u.get();
        render::GmemPlan p;
        std::string why;
        CHECK(!render::gmemPlan(a, &p, &why) && !why.empty());
        auto i = target(r, 64, 64, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kR32Uint);
        RenderPass b;
        b.color0 = i.get();
        CHECK(!render::gmemPlan(b, &p, &why));
    }
}

TEST(a_pass_in_gmem_loads_and_stores_every_tile_in_place) {
    for (const auto& [w, h] : {std::pair<uint32_t, uint32_t>{64, 64}, {1125, 2436}, {100, 37}}) {
        for (int gmem = 0; gmem < 2; gmem++) {
            Rig r;
            auto t = target(r, w, h, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
            fillCoords(*t);
            RenderPass a;
            a.color0 = t.get();
            render::Options o;
            o.gmem = gmem != 0;
            render::GmemPlan p;
            CHECK(render::gmemPlan(a, &p, nullptr));
            auto cb = r.queue->commandBuffer();
            CHECK(cb->draw(flatProgram(), a, wholeDraw(3, w, h), Bindings{}, Bindings{}, o));
            CHECK(cb->draw(flatProgram(), a, wholeDraw(3, w, h), Bindings{}, Bindings{}, o));
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            const auto s = r.fake->stats();
            CHECK_EQ(s.faults, 0u);
            CHECK_EQ(coordsWrong(*t), 0u);
            if (gmem) {
                CHECK_EQ(cb->counts().gmemPasses, 1u);
                CHECK_EQ(cb->counts().tiles, p.tiles());
                CHECK_EQ(s.tiles, p.tiles());
                CHECK(s.tileLoads == p.tiles() && s.tileStores == p.tiles());
                CHECK_EQ(s.draws, 2 * p.tiles());   // every draw in every tile
                // the stores cover the target once in 16 x 4 granules
                CHECK_EQ(s.storedPixels, uint64_t((w + 15) / 16 * 16) * ((h + 3) / 4 * 4));
            } else {
                CHECK(cb->counts().gmemPasses == 0 && s.tiles == 0 && s.tileStores == 0 && s.draws == 2);
            }
        }
    }
}

// the twin of the test above: the same pass without its loads (gmemLoad off) stores the 0xcd GMEM held, every pixel
// wrong -- so the coordinates surviving above is the loads' doing, not the model leaving memory alone
TEST(a_gmem_store_without_its_load_shows) {
    Rig r;
    auto t = target(r, 100, 37, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
    fillCoords(*t);
    RenderPass a;
    a.color0 = t.get();
    render::Options o;
    o.gmemLoad = false;
    auto cb = r.queue->commandBuffer();
    CHECK(cb->draw(flatProgram(), a, wholeDraw(3, 100, 37), Bindings{}, Bindings{}, o));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    CHECK_EQ(r.fake->stats().tileLoads, 0u);
    CHECK_EQ(coordsWrong(*t), 100u * 37u);
}

// a draw a tile cannot replay ends the GMEM pass: it and the draws after it are a sysmem pass of their own
TEST(a_draw_gmem_cannot_replay_sends_the_pass_to_sysmem) {
    Rig r;
    auto t = target(r);
    fillCoords(*t);
    std::string why;
    auto vis = newBuffer(*r.gpu, 64, &why);
    RenderPass a;
    a.color0 = t.get();
    auto cb = r.queue->commandBuffer();
    CHECK(cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}));
    Draw d = wholeDraw();
    d.visibilityMode = 1;
    d.visibility = vis.get();
    CHECK(cb->draw(flatProgram(), a, d, Bindings{}, Bindings{}));
    CHECK(cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    const auto s = r.fake->stats();
    CHECK_EQ(s.faults, 0u);
    // (the first draw in a tile, then the other two in a sysmem pass that loads what the tile stored)
    CHECK(cb->counts().gmemPasses == 1 && cb->counts().passes == 2 && s.tiles == 1 && s.draws == 3);
    CHECK_EQ(coordsWrong(*t), 0u);
}

// A GMEM pass of so many draws that their words, called once a tile as an IB2, are more than one CP_INDIRECT_BUFFER
// counts (IB_SIZE: 20 bits, 0xfffff words): 48 000 draws of one program, some 23 words each once deduplicated. As one
// IB2 the command processor ran the size modulo 2^20 -- the draws past it never, or a packet cut in two read on (the fake
// faults such an IB); as IB2s of whole packets every draw runs in the tile. The control: the pass is the one tile.
TEST(a_gmem_pass_of_more_draw_words_than_one_ib2_counts_runs_every_draw) {
    Rig r;
    auto t = target(r);
    RenderPass a;
    a.color0 = t.get();
    constexpr uint32_t kDraws = 48000;
    const uint32_t before = r.fake->stats().draws;
    auto cb = r.queue->commandBuffer();
    bool recorded = true;
    for (uint32_t i = 0; i < kDraws; i++) recorded = cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}) && recorded;
    CHECK(recorded);
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    const auto s = r.fake->stats();
    CHECK_EQ(s.faults, 0u);
    CHECK(cb->counts().gmemPasses == 1 && s.tiles == 1);
    CHECK_EQ(s.draws - before, kDraws);
}

// The same split with a store action of DontCare (a memoryless attachment's, CoreAnimation's path mask): the pass goes
// on in sysmem over what the tile wrote, so the tile stores it all the same; a DontCare pass that is not split stores
// nothing (the twin: the store is the split's doing)
TEST(a_gmem_pass_split_by_a_draw_stores_what_dontcare_would_drop) {
    for (int split = 0; split < 2; split++) {
        Rig r;
        auto t = target(r);
        fillCoords(*t);
        std::string why;
        auto vis = newBuffer(*r.gpu, 64, &why);
        RenderPass a;
        a.color0 = t.get();
        a.store = StoreAction::kDontCare;
        auto cb = r.queue->commandBuffer();
        CHECK(cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}));
        Draw d = wholeDraw();
        if (split) {
            d.visibilityMode = 1;
            d.visibility = vis.get();
        }
        CHECK(cb->draw(flatProgram(), a, d, Bindings{}, Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto s = r.fake->stats();
        CHECK_EQ(s.faults, 0u);
        CHECK_EQ(cb->counts().gmemPasses, 1u);
        CHECK_EQ(cb->counts().passes, split ? 2u : 1u);
        CHECK_EQ(s.tileStores, split ? 1u : 0u);
    }
}

// CoreAnimation's main pass: two screen-sized attachments, the second with DontCare as its load. GMEM below the colour
// cache is shared out between them by bytes a pixel, so the tiles are half as tall as one attachment's. tri_mrt writes
// both: each tile loads and stores both, and both come back as they were (the fake draws nothing; a bin overlapping
// the other's would scramble one of them). tri_flat writes the first alone: the second is neither loaded nor stored,
// and has no bin, the first's taking all of GMEM -- bins 208 rows tall, 24 tiles instead of 52 (metal_gmem_off 8192:
// the 52 as before).
TEST(a_pass_of_two_attachments_in_gmem_loads_and_stores_those_drawn) {
    const Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "tri_mrt"};
    for (int both = 0; both < 2; both++) {
        Rig r;
        auto t = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        auto u = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        fillCoords(*t);
        fillCoords(*u, 0x80000000u);
        RenderPass a;
        a.color0 = t.get();
        a.more[0].texture = u.get();
        a.more[0].load = LoadAction::kLoad;
        render::GmemPlan p;
        CHECK(render::gmemPlan(a, &p, nullptr));
        // (two BGRA8 halves: the A635's 0x3c000 each, 245760 / 2304 = 106 -> 96 rows, 26 of 94 -> 96, 52 tiles; the A650's
        // 1130496 / 2 = 0x8a000 each, 46 pages of 12 KiB, 565248 / 2304 = 245 -> 240 rows, 11 of 222 -> 224, 22 tiles)
        const uint32_t half = ARCTURUS_ENGINE_CHIP == 635 ? 0x3c000u : 0x8a000u;
        CHECK(p.binW == 576 && p.binH == (ARCTURUS_ENGINE_CHIP == 635 ? 96u : 224u) && p.base[0] == 0 && p.base[1] == half && p.room[0] == half && p.room[1] == half);
        auto cb = r.queue->commandBuffer();
        CHECK(cb->draw(both ? mrt : flatProgram(), a, wholeDraw(3, 1125, 2436), Bindings{}, Bindings{}));
        CHECK(cb->draw(both ? mrt : flatProgram(), a, wholeDraw(3, 1125, 2436), Bindings{}, Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto s = r.fake->stats();
        CHECK_EQ(s.faults, 0u);
        if (s.faults) std::printf("       %s\n", s.lastFault.c_str());
        CHECK_EQ(cb->counts().gmemPasses, 1u);
        const uint32_t per = both ? 2 : 1;
        // (drawn into the first alone, its share is all of GMEM at the plan's 576: 24 tiles on the A635, 12 on the A650)
        const uint32_t tiles = both ? p.tiles() : (ARCTURUS_ENGINE_CHIP == 635 ? 24u : 12u);
        CHECK_EQ(p.tiles(), ARCTURUS_ENGINE_CHIP == 635 ? 52u : 22u);
        CHECK(s.tiles == tiles && s.tileLoads == per * tiles && s.tileStores == per * tiles);
        CHECK_EQ(coordsWrong(*t), 0u);
        CHECK_EQ(coordsWrong(*u, 0x80000000u), 0u);
    }
}

// the share of GMEM by the attachments touched: the bases stay, an untouched one's share goes to the touched one before
// it, a touched one after an untouched one keeps its own
TEST(gmem_goes_to_the_attachments_the_tiles_touch) {
    render::GmemPlan p;
    // (gmemPlan's shares of CoreAnimation's main pass: BGRA8, RGBA16Float and the R32Float mask, 4 + 8 + 4 bytes)
    const uint32_t top = a6xx::kGmemCcuColorOffset & ~0x3fffu;
    p.bpp[0] = 4, p.bpp[1] = 8, p.bpp[2] = 4;
    p.base[0] = 0, p.base[1] = (top / 4) & ~0x3fffu, p.base[2] = (top / 4 * 3) & ~0x3fffu;
    p.room[0] = p.base[1], p.room[1] = p.base[2] - p.base[1], p.room[2] = top - p.base[2];
    render::GmemPlan q = p;
    CHECK(!render::gmemShare(&q, 7));
    CHECK(q.room[0] == p.room[0] && q.room[1] == p.room[1] && q.room[2] == p.room[2]);
    q = p;
    CHECK(render::gmemShare(&q, 1));
    CHECK(q.room[0] == top && q.bpp[1] == 0 && q.bpp[2] == 0);
    q = p;
    CHECK(render::gmemShare(&q, 3));
    CHECK(q.room[0] == p.base[1] && q.room[1] == top - p.base[1] && q.bpp[2] == 0);
    q = p;
    CHECK(render::gmemShare(&q, 5));
    CHECK(q.room[0] == p.base[2] && q.bpp[1] == 0 && q.room[2] == top - p.base[2]);
    // the bins of a plan given to attachment 0 alone: as tall as its room holds at the plan's width
    q = p;
    // (a width the chip's bins can have: 832 on the A635, 864 -- nine 96s -- on the A650)
    q.binW = ARCTURUS_ENGINE_CHIP == 635 ? 832u : 864u;
    render::gmemShare(&q, 1);
    const uint32_t area[4] = {0, 0, 827, 1791};
    CHECK(render::gmemTiles(&q, area));
    // (144 rows of 832 pixels in 480 KiB; 56 bins when attachment 0 had its quarter. The A650: 1130496 / (864 * 4) = 327 ->
    // 320 rows, 1792 in 6)
    CHECK_EQ(q.rows, ARCTURUS_ENGINE_CHIP == 635 ? 13u : 6u);
    CHECK(q.rows * q.binH >= 1792 && q.binH * q.binW * 4 <= top);
}

// GMEM shared among the attachments a pass's like touched (gmemPlan's LIKELY, CommandQueue::likelyTouched). The bases
// are fixed as a pass opens, so CoreAnimation's main pass -- the screen, an RGBA16Float one and the R32Float path mask,
// drawn into the first two -- had the quarter of GMEM the three-way share gave the first: 56 bins of 32 rows on the
// phone (828 x 1792) where 38 of 48 do. Its like's last frames say which it draws into. A draw into one the like did
// not touch ends the pass there (it has no bin) and the next pass goes on, everything kept: the fake draws nothing,
// so each target comes back as its coordinates only if every tile loaded and stored the right rows in its own bin.
TEST(gmem_is_shared_among_the_attachments_a_passs_like_touched) {
    Rig r;
    const Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "tri_mrt"};
    const Program flat = flatProgram();
    // the phone's main pass, planned: 56 bins among all three, 38 among the two drawn into
    {
        auto t = target(r, 828, 1792, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        auto u = target(r, 828, 1792, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kRGBA16Float);
        auto w = target(r, 828, 1792, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kR32Float);
        RenderPass a;
        a.color0 = t.get();
        a.more[0].texture = u.get();
        a.more[1].texture = w.get();
        const uint32_t whole[4] = {0, 0, 827, 1791};
        render::GmemPlan all, two;
        CHECK(render::gmemPlan(a, &all, nullptr) && render::gmemPlan(a, &two, nullptr, 3));
        CHECK(all.unplanned == 0 && two.unplanned == 4);
        render::gmemShare(&all, 3);
        render::gmemShare(&two, 3);
        CHECK(render::gmemTiles(&all, whole) && render::gmemTiles(&two, whole));
        // (the A650, 828 wide in bins of 864: among all three the screen's room is 1130496 * 4 / 16 = 282624 = 23 pages,
        // 282624 / (864 * 4) = 81 -> 80 rows, 1792 in 23 of 78 -> 80; among the two, 1130496 * 4 / 12 = 376832 -> 30 pages =
        // 368640, / 3456 = 106 -> 96 rows (the second's 761856 / 6912 = 110 -> 96 too), 1792 in 19 of 95 -> 96)
        CHECK(all.tiles() == (ARCTURUS_ENGINE_CHIP == 635 ? 56u : 23u) && all.binH == (ARCTURUS_ENGINE_CHIP == 635 ? 32u : 80u));
        CHECK(two.tiles() == (ARCTURUS_ENGINE_CHIP == 635 ? 38u : 19u) && two.binH == (ARCTURUS_ENGINE_CHIP == 635 ? 48u : 96u));
        CHECK(two.room[0] >= two.binW * two.binH * 4 && two.room[1] >= two.binW * two.binH * 8 && two.base[0] + two.room[0] <= two.base[1]);
    }
    auto t = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
    auto u = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kRGBA16Float);
    auto w = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kR32Float);
    fillCoords(*t);
    fillCoords(*u, 0x80000000u);
    fillCoords(*w, 0x40000000u);
    RenderPass a;
    a.color0 = t.get();
    a.more[0].texture = u.get();
    a.more[0].load = LoadAction::kLoad;
    a.more[1].texture = w.get();
    a.more[1].load = LoadAction::kLoad;
    uint32_t tilesBefore = 0;
    auto frame = [&](std::initializer_list<const Program*> draws, uint32_t gmemOff) {
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(1);   // (as the plug-in's 56: a pass's like known by its kind and place)
        cb->setGmemOff(gmemOff);
        for (const Program* p : draws) CHECK(cb->draw(*p, a, wholeDraw(3, 1125, 2436), Bindings{}, Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto s = r.fake->stats();
        CHECK_EQ(s.faults, 0u);
        if (s.faults) std::printf("       %s\n", s.lastFault.c_str());
        const uint32_t tiles = s.tiles - tilesBefore;
        tilesBefore = s.tiles;
        return std::make_pair(cb->counts(), tiles);
    };
    // the first time, no like: shared among all three (102 bins of 48 rows); then among the two it drew into (78 of 64).
    // The A650, at 1125 x 2436 in bins of 576: all three, 282624 / 2304 = 122 -> 112 rows, 2436 in 22 of 111 -> 112, 44 bins;
    // the two, 368640 / 2304 = 160 rows (761856 / 4608 = 165 -> 160), 2436 in 16 of 153 -> 160, 32 bins
    const uint32_t allThree = ARCTURUS_ENGINE_CHIP == 635 ? 102u : 44u, theTwo = ARCTURUS_ENGINE_CHIP == 635 ? 78u : 32u;
    auto [c1, tiles1] = frame({&mrt, &mrt}, 0);
    auto [c2, tiles2] = frame({&mrt, &mrt}, 0);
    CHECK(c1.gmemPasses == 1 && c2.gmemPasses == 1 && c2.passes == 1);
    CHECK_EQ(tiles1, allThree);
    CHECK_EQ(tiles2, theTwo);
    // ...as before with metal_gmem_off 65536
    auto [c3, tiles3] = frame({&mrt, &mrt}, CommandBuffer::kGmemNoLikely);
    CHECK_EQ(tiles3, allThree);
    // a like that drew into the screen alone for a while (kLikelyTimes), then a draw into the second: the pass ends at it
    for (uint32_t i = 0; i < CommandQueue::kLikelyTimes; i++) frame({&flat, &flat}, 0);
    auto [c4, tiles4] = frame({&flat, &mrt, &mrt}, 0);
    CHECK_EQ(c4.passes, 2u);
    CHECK_EQ(c4.gmemPasses, 2u);
    // ...and its like's next time has a bin for it: one pass
    auto [c5, tiles5] = frame({&flat, &mrt, &mrt}, 0);
    CHECK_EQ(c5.passes, 1u);
    CHECK_EQ(tiles5, theTwo);
    CHECK_EQ(coordsWrong(*t), 0u);
    CHECK_EQ(coordsWrong(*u, 0x80000000u), 0u);
    CHECK_EQ(coordsWrong(*w, 0x40000000u), 0u);
    (void)tiles4;
}

// A later draw may fetch even a colour whose final store is DontCare.
// Its bin must outlive the writes, including across like frames without reads.
TEST(an_auxiliary_write_keeps_its_bin_even_after_frames_without_fetch) {
    Rig r;
    const Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "tri_mrt"};
    auto t = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
    auto u = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kRGBA16Float);
    auto w = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kR32Float);
    fillCoords(*t);
    RenderPass a;
    a.color0 = t.get();
    a.more[0].texture = u.get();
    a.more[0].load = LoadAction::kDontCare;
    a.more[0].store = StoreAction::kDontCare;
    a.more[1].texture = w.get();
    a.more[1].load = LoadAction::kDontCare;
    a.more[1].store = StoreAction::kDontCare;
    uint32_t tilesBefore = 0;
    auto frame = [&](uint32_t gmemOff) {
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(1);
        cb->setGmemOff(gmemOff);
        for (int i = 0; i < 2; i++) CHECK(cb->draw(mrt, a, wholeDraw(3, 1125, 2436), Bindings{}, Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto s = r.fake->stats();
        CHECK_EQ(s.faults, 0u);
        if (s.faults) std::printf("       %s\n", s.lastFault.c_str());
        const uint32_t tiles = s.tiles - tilesBefore;
        tilesBefore = s.tiles;
        return std::make_pair(cb->counts(), tiles);
    };
    auto [c1, tiles1] = frame(CommandBuffer::kGmemKeepDead);
    auto [c2, tiles2] = frame(CommandBuffer::kGmemKeepDead);
    auto [c3, tiles3] = frame(0);
    auto [c4, tiles4] = frame(0);
    // (the plans of gmem_is_shared_among_the_attachments_a_passs_like_touched: 102 and 78 bins on the A635, 44 and 32 on
    // the A650)
    const uint32_t allThree = ARCTURUS_ENGINE_CHIP == 635 ? 102u : 44u, theTwo = ARCTURUS_ENGINE_CHIP == 635 ? 78u : 32u;
    CHECK_EQ(tiles1, allThree);
    CHECK_EQ(tiles2, theTwo);
    CHECK(c3.gmemPasses == 1 && c3.passes == 1 && c4.passes == 1);
    CHECK_EQ(tiles3, theTwo);
    CHECK_EQ(tiles4, tiles3);
    CHECK_EQ(coordsWrong(*t), 0u);
    // (kept as before: the second's bin again)
    auto [c5, tiles5] = frame(CommandBuffer::kGmemKeepDead);
    CHECK_EQ(tiles5, theTwo);
    (void)c1;
    (void)c2;
    (void)c5;
}

// ...but not a pass with a depth: the depth lives in the bins alone, and a draw its narrowed plan has no bin for would end
// the tiles there and lose it -- the pass going on loads the depth from memory that never had it (Settings' icon in
// iconservicesagent, RenderBox's pass with a cleared depth, drawn without its background, 28.11). Its like drew into the
// screen alone for a while; a draw into the second attachment then stays in the same pass.
TEST(a_pass_with_a_depth_has_gmem_for_every_attachment_whatever_its_like_touched) {
    Rig r;
    const Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "tri_mrt"};
    const Program flat = flatProgram();
    auto t = target(r, 192, 160, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kRGBA16Float);
    auto u = target(r, 192, 160, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kRGBA16Float);
    auto d = depthTarget(r, 192, 160);
    RenderPass first;
    first.color0 = t.get();
    first.more[0].texture = u.get();
    first.depth = d.get();
    first.depthLoad = LoadAction::kClear;
    first.depthStore = StoreAction::kDontCare;
    first.clearDepth = 1.0;
    RenderPass rest = first;   // (the plug-in's clears spent after the first draw: hm_spend_clears)
    rest.load = LoadAction::kLoad;
    rest.more[0].load = LoadAction::kLoad;
    rest.depthLoad = LoadAction::kLoad;
    auto frame = [&](std::initializer_list<const Program*> draws) {
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(1);
        bool firstDraw = true;
        for (const Program* p : draws) {
            CHECK(cb->draw(*p, firstDraw ? first : rest, wholeDraw(3, 192, 160), Bindings{}, Bindings{}));
            firstDraw = false;
        }
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().faults, 0u);
        return cb->counts();
    };
    for (uint32_t i = 0; i < CommandQueue::kLikelyTimes; i++) frame({&flat, &flat});
    const auto c = frame({&flat, &mrt, &mrt});
    CHECK_EQ(c.passes, 1u);
    CHECK_EQ(c.gmemPasses, 1u);
}

// A pass whose draws touch a corner is tiled over that corner alone: tri_flat at a 100 x 50 viewport at (300, 1000)
// and another at (350, 1010) -- one tile, its loads and stores over the area's granules, the rest of the target left as
// it was (here the coordinates throughout: the fake draws nothing, so a store anywhere puts back what was loaded).
TEST(a_gmem_pass_is_tiled_over_its_render_area) {
    Rig r;
    auto t = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
    fillCoords(*t);
    RenderPass a;
    a.color0 = t.get();
    auto cb = r.queue->commandBuffer();
    Draw d1 = wholeDraw(3), d2 = wholeDraw(3);
    d1.viewport = Viewport{300, 1000, 100, 50, 0, 1};
    d2.viewport = Viewport{350, 1010, 100, 50, 0, 1};
    CHECK(cb->draw(flatProgram(), a, d1, Bindings{}, Bindings{}));
    CHECK(cb->draw(flatProgram(), a, d2, Bindings{}, Bindings{}));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    const auto s = r.fake->stats();
    CHECK_EQ(s.faults, 0u);
    CHECK(s.tiles == 1 && s.tileLoads == 1 && s.tileStores == 1);
    // the area (300, 1000)-(449, 1059) in 16 x 4 granules: x 288 to 463, y 1000 to 1059
    CHECK_EQ(s.storedPixels, uint64_t(464 - 288) * (1060 - 1000));
    CHECK_EQ(coordsWrong(*t), 0u);
}

// A framebuffer fetch in a pass whose draws touch a corner: the fetch's descriptor was written with the plan's bin
// width before the area was known, so the tiles over the area keep that width (the fake judges the descriptor's pitch
// against the bin the tile uses). With the bins narrowed to the area the fetch read sheared rows: SpringBoard in
// stripes over two tile columns.
TEST(a_fetch_in_a_corner_reads_bins_of_the_width_its_descriptor_has) {
    Rig r;
    auto t = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
    const Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "tri_fb"};
    RenderPass a;
    a.color0 = t.get();
    render::GmemPlan whole;
    CHECK(render::gmemPlan(a, &whole, nullptr));
    auto cb = r.queue->commandBuffer();
    Draw d = wholeDraw(6);
    d.viewport = Viewport{300, 1000, 100, 50, 0, 1};
    CHECK(cb->draw(fb, a, d, Bindings{}, Bindings{}));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    const auto s = r.fake->stats();
    CHECK_EQ(s.faults, 0u);
    if (s.faults) std::printf("       %s\n", s.lastFault.c_str());
    CHECK(cb->counts().gmemPasses == 1 && s.tiles == 1);
    const auto gd = r.fake->memory(s.lastDraw.fsTexConst, 64);
    uint32_t gw[16] = {};
    if (gd.size() == 64) memcpy(gw, gd.data(), 64);
    CHECK_EQ((gw[2] & a6xx::A6XX_TEX_CONST_2_PITCH__MASK) >> a6xx::A6XX_TEX_CONST_2_PITCH__SHIFT, whole.binW * 4);
}

// GMEM or sysmem by what such passes cost: untried sysmem first, then GMEM, then the cheaper, the other again every
// sixteenth pass -- every sixty-fourth when it is dearer by half. And a command buffer's completion feeds its passes'
// times in: after one sysmem pass into a target, the same pass of the next buffer is tried in GMEM.
// What a pass's like cost beyond its draws (CommandQueue::likeVerdict): nothing said until it has been timed in sysmem a
// few times; a heavy one (kHeavySysmemUs) never tried in tiles is tried there, now and then until timed; then tiles while
// they are the cheaper by some margin, the dearer mode again every kLikeRetry-th time; a light one is left to its draws.
TEST(a_pass_heavy_in_sysmem_for_few_draws_is_tried_in_tiles_and_kept_there_if_cheaper) {
    Rig r;
    const uint64_t heavy = 0x1001, light = 0x2001;
    CHECK_EQ(r.queue->likeVerdict(heavy), 0);   // nothing known
    for (int i = 0; i < 4; i++) r.queue->tuned(heavy, false, 8000);
    for (int i = 0; i < 4; i++) r.queue->tuned(light, false, 300);
    uint32_t tries = 0, lightTries = 0;
    for (int i = 0; i < 32; i++) tries += r.queue->likeVerdict(heavy) > 0, lightTries += r.queue->likeVerdict(light) > 0;
    CHECK_EQ(tries, 4u);       // tried in tiles every eighth time until a time comes back
    CHECK_EQ(lightTries, 0u);  // a light pass: its draws decide
    r.queue->tuned(heavy, true, 2500);
    uint32_t tiles = 0;
    for (uint32_t i = 0; i < CommandQueue::kLikeRetry; i++) tiles += r.queue->likeVerdict(heavy) > 0;
    CHECK_EQ(tiles, CommandQueue::kLikeRetry - 1);   // tiles, sysmem again once in kLikeRetry
    for (int i = 0; i < 8; i++) r.queue->tuned(heavy, true, 12000);   // (tiles grew dear: their average follows)
    tiles = 0;
    for (uint32_t i = 0; i < CommandQueue::kLikeRetry; i++) tiles += r.queue->likeVerdict(heavy) > 0;
    CHECK_EQ(tiles, 1u);       // sysmem by the draws, tiles again once in kLikeRetry
}

// ...and an odd time in tiles, far above its like's in sysmem, keeps it out of tiles only until a time of the floor comes
// back: one under half the average takes its place (the wallpaper's pass, 173 ms its one time in tiles against 10.5 in
// sysmem)
TEST(an_odd_dear_time_in_tiles_is_forgotten_at_the_next_cheap_one) {
    Rig r;
    const uint64_t key = 0x3001;
    for (int i = 0; i < 4; i++) r.queue->tuned(key, false, 10500);
    r.queue->tuned(key, true, 173000);
    uint32_t tiles = 0;
    for (uint32_t i = 0; i < CommandQueue::kLikeRetry; i++) tiles += r.queue->likeVerdict(key) > 0;
    CHECK_EQ(tiles, 1u);       // sysmem, tiles again once in kLikeRetry
    r.queue->tuned(key, true, 3000);
    tiles = 0;
    for (uint32_t i = 0; i < CommandQueue::kLikeRetry; i++) tiles += r.queue->likeVerdict(key) > 0;
    CHECK_EQ(tiles, CommandQueue::kLikeRetry - 1);   // tiles from the one cheap time on
}

TEST(the_queue_picks_gmem_or_sysmem_by_what_each_cost_a_target) {
    Rig r;
    CHECK(!r.queue->preferGmem(1));   // nothing known: sysmem tried
    r.queue->tuned(1, false, 100);
    CHECK(r.queue->preferGmem(1));    // sysmem known, GMEM not: GMEM tried
    r.queue->tuned(1, true, 110);
    uint32_t gmem = 0;
    for (int i = 0; i < 64; i++) gmem += r.queue->preferGmem(1);
    CHECK_EQ(gmem, 4u);               // sysmem the cheaper, by a little: GMEM on the sixteenth passes
    r.queue->tuned(2, true, 900);
    r.queue->tuned(2, false, 100);
    gmem = 0;
    for (int i = 0; i < 128; i++) gmem += r.queue->preferGmem(2);
    CHECK_EQ(gmem, 2u);               // by far: on the sixty-fourth
    r.queue->tuned(1, false, 5000);   // (sysmem grew dear: its average follows, GMEM taken)
    r.queue->tuned(1, false, 5000);
    gmem = 0;
    for (int i = 0; i < 64; i++) gmem += r.queue->preferGmem(1);
    CHECK_EQ(gmem, 63u);
    auto t = target(r);
    RenderPass a;
    a.color0 = t.get();
    for (int round = 0; round < 2; round++) {
        auto cb = r.queue->commandBuffer();
        cb->setGmemTuned(true);
        CHECK(cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().gmemPasses, round == 0 ? 0u : 1u);
    }
    CHECK_EQ(r.queue->lastDraws(render::tuneKeyOf(a), 0), 1u);
    // (untuned, the default: GMEM whatever the queue knows -- what a test asking for GMEM gets)
    auto u = r.queue->commandBuffer();
    CHECK(u->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}));
    u->commit();
    u->waitUntilCompleted();
    CHECK_EQ(u->counts().gmemPasses, 1u);
}

// GMEM for a pass of enough draws, decided at its end: the pass is recorded both ways and the words of one go to the
// stream -- 1 draw and 3 draws under a minimum of 2, and 2 fetching draws (whose sysmem side has a table of its own: the
// fetch reads memory there), and 1 fetching draw, which weighs 9 (gmemWeight) unless the weighting is off; and a pass in
// which a draw a tile cannot replay comes (a visibility count) goes on in sysmem whole, its draws not split off into a
// pass of their own
TEST(gmem_for_a_pass_of_enough_draws_decided_at_its_end) {
    Rig r;
    auto t = target(r);
    RenderPass a;
    a.color0 = t.get();
    const Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "tri_fb"};
    for (const auto& [draws, fetch, want, weighted] :
         {std::tuple<int, bool, uint32_t, bool>{1, false, 0, true}, {3, false, 1, true}, {1, false, 0, true}, {2, true, 1, true}, {1, true, 1, true},
          {1, true, 0, false}}) {
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(2);
        cb->setGmemOff(CommandBuffer::kGmemAlwaysDual | (weighted ? 0u : CommandBuffer::kGmemFetchWeight));
        for (int i = 0; i < draws; i++) CHECK(cb->draw(fetch ? fb : flatProgram(), a, wholeDraw(6), Bindings{}, Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().faults, 0u);
        CHECK_EQ(cb->counts().gmemPasses, want);
        CHECK_EQ(cb->counts().passes, 1u);
    }
    std::string why;
    auto vis = newBuffer(*r.gpu, 64, &why);
    auto cb = r.queue->commandBuffer();
    cb->setGmemMinDraws(2);
    cb->setGmemOff(CommandBuffer::kGmemAlwaysDual);   // (both ways, decided at the end: what this is about)
    CHECK(cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}));
    Draw d = wholeDraw();
    d.visibilityMode = 1;
    d.visibility = vis.get();
    CHECK(cb->draw(flatProgram(), a, d, Bindings{}, Bindings{}));
    CHECK(cb->draw(flatProgram(), a, wholeDraw(), Bindings{}, Bindings{}));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    CHECK_EQ(r.fake->stats().faults, 0u);
    CHECK(cb->counts().gmemPasses == 0 && cb->counts().passes == 1);
}

// (tileQuiet) a pass of plain draws and one fetch: one invalidate a tile, the fetch's own barrier, where there were two; both
// stay where every draw is in raster order, as no fetch has a barrier then
TEST(a_quiet_tile_leaves_the_invalidate_to_the_first_fetch) {
    const Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "tri_fb"};
    for (const unsigned off : {0x04000200u, 0x04000280u}) {
        uint64_t events[2] = {};
        uint32_t tiles = 0;
        for (const bool quiet : {false, true}) {
            Rig r;
            auto t = target(r, 1024, 1024);
            RenderPass a;
            a.color0 = t.get();
            render::tileWaits = false;
            render::tileQuiet = quiet;
            auto cb = r.queue->commandBuffer();
            cb->setGmemOff(off);
            for (unsigned i = 0; i < 5; ++i) CHECK(cb->draw(i == 3 ? fb : flatProgram(), a, wholeDraw(6, 1024, 1024), Bindings{}, Bindings{}));
            cb->commit();
            cb->waitUntilCompleted();
            render::tileWaits = true;
            render::tileQuiet = false;
            CHECK(cb->status() == CommandBuffer::kCompleted);
            CHECK_EQ(cb->counts().gmemPasses, 1u);
            CHECK_EQ(r.fake->stats().faults, 0u);
            events[quiet] = r.fake->stats().invalidates;
            tiles = cb->counts().tiles;
        }
        CHECK_EQ(events[0] - events[1], off == 0x04000200u ? tiles : 0u);
    }
}

// (set_mrt_count) a stage of two outputs into a pass of one attachment, or with the second one's writes masked: MRT 1 and
// one target's components in both copies with the switch, 2 without it; 2 with it too where the second is written
TEST(the_output_count_stops_at_the_last_target_written) {
    enum Second { written, masked, absent };
    for (Second second : {written, masked, absent}) for (const bool on : {false, true}) {
        Rig r;
        auto t = target(r), u = target(r);
        RenderPass pass;
        pass.color0 = t.get();
        if (second != absent) pass.more[0].texture = u.get();
        Program p{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "tri_mrt"};
        if (second == masked) p.moreBlend[0].writeMask = 0;
        render::mrtWritten = on;
        auto cb = r.queue->commandBuffer();
        CHECK(cb->draw(p, pass, wholeDraw(), Bindings{}, Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        render::mrtWritten = false;
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().faults, 0u);
        CHECK_EQ(r.fake->stats().lastDraw.mrtCount, on && second != written ? 1u : 2u);
    }
}

// (narrowWaves) a stage whose registers fit twice runs in waves of 128 unless its kind is asked for in 64, (both
// registers that hold the size say the same: the fake checks that); a stage compiled for 64 stays there.
TEST(fragment_stages_run_in_waves_of_64_where_asked) {
    for (uint32_t which : {0u, 1u, 2u, 3u, 31u, 32u}) for (bool fetch : {false, true}) for (bool wide : {false, true}) {
        Rig r;
        auto t = target(r, 64, 64, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        RenderPass a;
        a.color0 = t.get();
        Program p = fetch ? Program{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "waves"} : flatProgram();
        p.fs.k.doubleThreadsize = wide;
        render::narrowWaves = which;
        auto cb = r.queue->commandBuffer();
        cb->setGmem(true);
        CHECK(cb->draw(p, a, wholeDraw(6), Bindings{}, Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        render::narrowWaves = 0;
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().faults, 0u);
        const bool want = wide && (which > 3 ? p.fs.k.numWords > which : (which & (fetch ? 1u : 2u)) == 0);
        CHECK_EQ(r.fake->stats().lastDraw.fsWide, want);
    }
}

// Two layers over the whole of a large target go to tiles where a tile's draws do not wait for idle (kTileLayers): at the
// first time, and by the like's record afterwards. One layer, three draws of small scissors and a small target stay in
// sysmem, and so does everything while the tiles wait (the default outside the A650's plug-in).
TEST(a_pass_of_full_layers_goes_to_tiles_where_they_do_not_wait) {
    struct Case { unsigned draws, side, scissor; bool waits; uint32_t want; };
    const Case cases[] = {{2, 1024, 0, false, 1}, {5, 1024, 0, false, 1}, {1, 1024, 0, false, 0}, {5, 1024, 64, false, 0},
                          {5, 256, 0, false, 0}, {5, 1024, 0, true, 0}};
    for (const auto& c : cases) {
        Rig r;
        auto t = target(r, c.side, c.side);
        RenderPass a;
        a.color0 = t.get();
        render::tileWaits = c.waits;
        for (unsigned frame = 0; frame < 3; ++frame) {
            auto cb = r.queue->commandBuffer();
            cb->setGmemMinDraws(32);
            cb->setGmemTuned(true);
            cb->setGmemOff(0x04000200u);
            for (unsigned i = 0; i < c.draws; ++i) {
                Draw d = wholeDraw(6, c.side, c.side);
                if (c.scissor) d.scissor = {0, 0, c.scissor, c.scissor};
                CHECK(cb->draw(flatProgram(), a, d, Bindings{}, Bindings{}));
            }
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            CHECK_EQ(cb->counts().gmemPasses, c.want);
            CHECK_EQ(cb->counts().passes, 1u);
        }
        CHECK_EQ(r.fake->stats().faults, 0u);
        render::tileWaits = true;
    }
}

// The same at a place in the buffer that had a light pass the last times (metal_gmem_native: recorded both ways then, and
// taken back to sysmem under 60 draws): eight full layers go to tiles, eight small draws do not.
TEST(full_layers_go_to_tiles_after_light_passes_at_their_place) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (bool rounded : {false, true}) for (bool layers : {true, false}) for (bool waits : {false, true}) {
        const uint32_t W = rounded ? 1088 : 1080, H = rounded ? 2432 : 2400;
        Rig r;
        auto t = target(r, W, H, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        RenderPass a;
        a.color0 = t.get();
        a.load = LoadAction::kLoad;
        a.store = StoreAction::kStore;
        render::tileWaits = waits;
        for (unsigned frame = 0; frame < 3; ++frame) {
            const bool last = frame == 2;
            auto cb = r.queue->commandBuffer();
            cb->setGmemMinDraws(32);
            cb->setGmemTuned(true);
            cb->setGmemOff(0x04000200u);
            cb->setGmemNative(true);
            for (unsigned i = 0; i < (last ? 8u : 1u); ++i) {
                Draw d = wholeDraw(6, W, H);
                if (!last || !layers) d.scissor = {0, 0, 64, 64};
                CHECK(cb->draw(flatProgram(), a, d, Bindings{}, Bindings{}));
            }
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            CHECK_EQ(cb->counts().gmemPasses, last && layers && !waits ? 1u : 0u);
            CHECK_EQ(cb->counts().passes, 1u);
        }
        CHECK_EQ(r.fake->stats().faults, 0u);
        render::tileWaits = true;
    }
}

namespace {
void coverQuad(float* v, float x1, float y1);
Program coverProgram();
}
// ...and by what the draws cover, not by their scissors, where metal_cover reads the rectangles: eight bars under a scissor
// of the whole target are no layers.
TEST(small_rectangles_under_a_whole_scissor_are_no_layers) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (bool whole : {true, false}) for (bool cover : {true, false}) {
        Rig r;
        auto t = target(r, 1080, 2400, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        RenderPass a;
        a.color0 = t.get();
        a.load = LoadAction::kLoad;
        a.store = StoreAction::kStore;
        std::string why;
        auto data = newBuffer(*r.gpu, 4096, &why);
        coverQuad(static_cast<float*>(data->contents()), whole ? 1.f : -.9f, whole ? 1.f : -.9f);
        Bindings b;
        b.buffers = {{data.get(), 0}};
        render::tileWaits = false;
        for (unsigned frame = 0; frame < 3; ++frame) {
            auto cb = r.queue->commandBuffer();
            cb->setGmemMinDraws(32);
            cb->setGmemTuned(true);
            cb->setGmemOff(0x04000200u);
            cb->setGmemNative(true);
            cb->setCover(cover);
            Program p = coverProgram();
            p.blend.enabled = true;   // (nothing is left out)
            p.blend.dstRgb = 1;
            for (unsigned i = 0; i < 8; ++i) CHECK(cb->draw(p, a, wholeDraw(6, 1080, 2400), b, {}));
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            CHECK_EQ(cb->counts().gmemPasses, whole || !cover ? 1u : 0u);
        }
        CHECK_EQ(r.fake->stats().faults, 0u);
        render::tileWaits = true;
    }
}

// (setPassMerge) a large pass in tiles, a small one elsewhere, and the first one's attachments again: two passes, not three,
// the small one's words before the tiles', also where the rest of the large one reads what the small one drew. It stays three where the small one reads what the large one draws, draws what the
// large one read, or draws into the same memory, where a copy stands between them, and with merging off.
TEST(a_pass_left_open_takes_the_next_draws_into_its_target) {
    enum Between { apart, feedsIt, readsIt, drawsWhatItRead, sameTarget, copyBetween, off, tooMany };
    for (unsigned threshold : {32u, 0u}) for (Between b : {apart, feedsIt, readsIt, drawsWhatItRead, sameTarget, copyBetween, off, tooMany}) {
        Rig r;
        auto screen = target(r, 1024, 1024), blur = target(r, 256, 256), other = target(r, 1024, 1024), copy = target(r, 256, 256);
        RenderPass large, small;
        large.color0 = screen.get();
        small.color0 = b == sameTarget ? screen.get() : blur.get();
        if (b == sameTarget) small.load = LoadAction::kClear;
        Bindings reads;
        Sampler sampler = nearestClamp();
        reads.textures = {b == readsIt ? screen.get() : b == drawsWhatItRead || b == feedsIt ? blur.get() : other.get()};
        reads.samplers = {&sampler};
        render::tileWaits = false;
        for (unsigned frame = 0; frame < 6; ++frame) {
            auto cb = r.queue->commandBuffer();
            cb->setGmemMinDraws(threshold);
            cb->setGmemTuned(threshold != 0);
            cb->setGmemOff(0x04000200u);
            cb->setPassMerge(b != off);
            const auto drawLarge = [&](unsigned n, bool again = false) {
                for (unsigned i = 0; i < n; ++i) {
                    const bool textured = i == 0 && (again ? b == feedsIt : b == drawsWhatItRead);
                    CHECK(cb->draw(textured ? texProgram() : flatProgram(), large, wholeDraw(6, 1024, 1024), Bindings{}, textured ? reads : Bindings{}));
                }
            };
            drawLarge(3);
            const unsigned between = b == tooMany ? 8 : 1;
            for (unsigned i = 0; i < between; ++i) {
                RenderPass s = small;
                if (b == tooMany && (i & 1)) s.color0 = copy.get();
                CHECK(cb->draw(b == readsIt ? texProgram() : flatProgram(), s, wholeDraw(3, b == sameTarget ? 1024 : 256, b == sameTarget ? 1024 : 256),
                               Bindings{}, b == readsIt ? reads : Bindings{}));
            }
            if (b == copyBetween) CHECK(cb->blit(*blur, 0, render::BlitRect{0, 0, 256, 256}, *copy, 0, render::BlitRect{0, 0, 256, 256}, false));
            drawLarge(2, true);
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            // Forced tiles can park even the first frame.
            const bool merged = (b == apart || b == feedsIt) && (!threshold || frame != 0);
            CHECK_EQ(cb->counts().mergedPasses, merged ? 1u : 0u);
            CHECK_EQ(cb->counts().passes, merged || b == sameTarget ? 2u : 2u + between);   // (the same target: its Clear, and all after it)
            CHECK_EQ(cb->counts().draws, 5u + between);
        }
        CHECK_EQ(r.fake->stats().faults, 0u);
        render::tileWaits = true;
    }
}

TEST(merge_surface_cpu_span) {
    // Give a linear surface one extra GPU page and place a private GEM
    // immediately after its CPU pixels. No commands access the fake mappings.
    struct AdjacentGpu : FakeGpu {
        uint8_t pages[2 * 16384]{};
        uint64_t reported = 16384;
        int call(uint32_t request, void* data, size_t size) override {
            int e = FakeGpu::call(request, data, size);
            if (!e && request == kHakiosSurface) static_cast<HakiosSurface*>(data)->size += 16384;
            return e;
        }
        void* map(uint32_t, uint64_t) override { return pages + 16384; }
        void* mapWithLength(uint32_t, uint64_t, uint64_t* mapped) override {
            *mapped = reported;
            return pages;
        }
        void unmap(uint32_t, void*) override {}
    };
    enum Mode { adjacent, overlap, sharedPage, noProof, zeroLength, oversized };
    for (Mode mode : {adjacent, overlap, sharedPage, noProof, zeroLength, oversized}) {
        auto model = std::make_unique<AdjacentGpu>();
        auto* fake = model.get();
        fake->addSurface(83, 64, 64, 256, 0x42475241u);
        fake->setPageChecks(mode != noProof);
        if (mode == overlap) ++fake->reported;
        if (mode == zeroLength) fake->reported = 0;
        if (mode == oversized) fake->reported = sizeof(fake->pages) + 1;
        Gpu gpu(std::move(model));
        int error = 0;
        SurfaceInfo info{};
        auto surface = gpu.surfaceBo(83, &info, &error);
        auto gem = gpu.newBo(16384, 0, &error);
        CHECK(surface && gem);
        if (!surface || !gem) return;
        CHECK_EQ(surface->size(), 32768u);
        CHECK_EQ(surface->cpuSize(), fake->reported);
        CHECK_EQ(gem->cpuSize(), 16384u);
        if (mode == sharedPage) fake->aliasPages(surface->handle(), gem->handle());
        Buffer output(std::move(surface), info.size), input(std::move(gem), 16384);
        input.setGpuOnly(true);
        CommandBuffer::MergeStats m;
        const char* expected = mode == adjacent ? nullptr : mode == overlap ? "cpu" :
            mode == sharedPage ? "page-alias" : mode == noProof ? "unproved" : "cpu-range";
        for (auto reason : {m.collision(output, 83, input, 0), m.collision(input, 0, output, 83)}) {
            CHECK(expected ? reason && !strcmp(reason, expected) : !reason);
        }
        CHECK_EQ(m.proved, unsigned(mode == adjacent));
        CHECK_EQ(m.aliases, unsigned(mode == sharedPage));
        CHECK_EQ(m.unproved, unsigned(mode == noProof));
    }
}

// Twenty mask producers with a common full-size input and disposable scratch MRTs.
// The trace has the pass graph and counts, but no host binding identities. Exercise
// both placements of a caller's page and a read through another view of the output.
TEST(merge_button_page_and_scanout) {
#ifdef ARCTURUS_ENGINE_MESA
    if (a6xx::kChipId != 0x06050002u) return;
    constexpr unsigned W = 1080, H = 2400, usage = kTextureUsageRenderTarget | kTextureUsageRead;
    enum Case { linear, headPage, maskPage, bothPages, secondView, oldMask,
                clearHost, aliasHost, clearSurface, aliasSurface, noProof, resumeHost };
    for (Case mode : {linear, headPage, maskPage, bothPages, secondView, oldMask, clearHost, aliasHost,
                      clearSurface, aliasSurface, noProof, resumeHost}) {
        const bool ubwc = mode >= headPage && mode <= oldMask;
        const bool intermediate = mode == clearSurface || mode == aliasSurface || mode == noProof;
        alignas(16384) uint8_t bytes[16384]{};
        Rig r;
        const bool stamped = mode == clearHost || mode == clearSurface;
        if (stamped) {
            r.fake->stampReplies(kStampVersion | 1u);
            r.gpu->setPageStamps(true);
        }
        std::string why;
        auto host = hostBuffer(*r.gpu, bytes, sizeof bytes, &why);
        CHECK(host && host->bo().host());
        r.fake->setPageChecks(!stamped && mode != linear && mode != noProof);
        r.gpu->setScanoutUbwc(true);
        r.fake->addSurface(83, W, H, 4352, 0x42475241u, 0, ubwc ? kHakiosScanoutUbwc : 1);
        TextureDesc desc;
        desc.width = W;
        desc.height = H;
        desc.format = PixelFormat::kBGRA8Unorm;
        desc.usage = usage;
        auto screen = Texture::wrapSurface(*r.gpu, 83, desc, &why);
        CHECK(screen && screen->buffer()->bo().protectedScanout() == ubwc);
        if (!screen || !host) return;
        auto first = target(r, W, H, usage, PixelFormat::kRGBA16Float);
        auto second = target(r, W, H, usage, PixelFormat::kR32Float);
        auto common = target(r, W, H, usage, PixelFormat::kBGRA8Unorm);
        if (intermediate) {
            r.fake->addSurface(84, W, H, 4352, 0x42475241u);
            common = Texture::wrapSurface(*r.gpu, 84, desc, &why);
            CHECK(common && common->surface() == 84);
            if (!common) return;
        }
        if (mode == aliasHost || mode == aliasSurface || mode == resumeHost) {
            const auto& peer = mode == aliasSurface ? common->buffer()->bo() : host->bo();
            CHECK(peer.gpuAddress() != screen->buffer()->bo().gpuAddress());
            CHECK(peer.cpu() != screen->buffer()->bo().cpu());
            r.fake->aliasPages(peer.handle(), screen->buffer()->bo().handle());
        }
        auto mask = target(r, 320, 320, usage, PixelFormat::kRGBA16Float);
        CHECK(mask->prepareRename());
        auto cb = r.queue->commandBuffer();
        cb->setMergeRename(true);
        cb->setPassMerge(true);
        cb->setGmemMinDraws(32);
        cb->setGmemTuned(true);
        cb->setGmemOff(0x04000200u);
        cb->setGmemNative(true);
        RenderPass p, s, background;
        background.color0 = common.get();
        CHECK(cb->draw(flatProgram(), background, wholeDraw(3, W, H), {}, {}));
        p.color0 = screen.get();
        p.more[0].texture = first.get();
        p.more[1].texture = second.get();
        for (unsigned i = 0; i < 2; ++i) {
            p.more[i].load = LoadAction::kDontCare;
            p.more[i].store = StoreAction::kDontCare;
        }
        s.color0 = mask.get();
        s.load = mode == oldMask ? LoadAction::kLoad : LoadAction::kClear;
        Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "read"};
        Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "write"};
        auto read = fb;
        read.fs.k.textures[0].fbTarget = 2;
        auto both = fb;
        both.fs.numColorOutputs = 2;
        both.fs.colorRegid[1] = both.fs.colorRegid[0];
        both.fs.colorHalf[1] = both.fs.colorHalf[0];
        Bindings page, maskInput, previous;
        if (!intermediate) page.buffers.push_back({host.get(), 0});
        Sampler sample = nearestClamp();
        auto view = Texture::view(screen, PixelFormat::kBGRA8UnormSrgb, TextureType::k2D, 0, 1, 0, 1, &why);
        if (mode == secondView) CHECK(view && view->surface() == screen->surface());
        previous.textures = {mode == secondView ? view.get() : common.get()};
        maskInput.textures = {mask.get()};
        previous.samplers = maskInput.samplers = {&sample};
        for (unsigned i = 0; i < (mode == aliasHost ? 27u : 20u); ++i) {
            CHECK(cb->draw(flatProgram(), s, wholeDraw(3,320,320), (mode == headPage || mode == resumeHost) ? Bindings{} : page, {}));
            Draw d = wholeDraw(6,W,H);
            d.scissor = {40 + (i%4)*250, 100 + ((i/4)%5)*420, 240, 240};
            const Bindings vs = mode == maskPage || (mode == resumeHost && i == 0) ? Bindings{} : page;
            CHECK(cb->draw(texProgram(), p, d, vs, maskInput));
            for (unsigned j = 1; j <= 8; ++j)
                CHECK(cb->draw(j < 4 ? mrt : j == 4 || j == 8 ? read : both, p, d, vs, {}));
            CHECK(cb->draw(texProgram(), p, d, vs, previous));
        }
        cb->commit();
        cb->waitUntilCompleted();
        const auto& m = cb->mergeStats();
        const unsigned want = mode == linear || mode == oldMask || mode == secondView ||
            mode == aliasHost || mode == aliasSurface || mode == noProof || mode == resumeHost ? 0u : 19u;
        if (cb->status() != CommandBuffer::kCompleted || m.joined != want)
            std::printf("case=%u status=%u n=%u side=%u raw=%u join=%u war=%u rename=%u err=%s\n",
                unsigned(mode), unsigned(cb->status()), m.boundaries,m.side,m.raw,m.joined,m.war,m.renamed,cb->error().c_str());
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().faults,0u);
        CHECK_EQ(m.joined,want);
        // The second producer may already have moved before the
        // conflicting next consumer prevents resuming the first pass.
        CHECK_EQ(m.renamed, mode == resumeHost ? 1u : want);
        CHECK(m.words > 0);
        CHECK_EQ(m.side, m.shader + m.query + m.indirect + m.patch + m.image + m.missing + m.binding + m.unknown);
        CHECK_EQ(m.details.size(), std::min<size_t>(m.binding, 24));
        if (mode == clearHost || mode == clearSurface) {
            CHECK_EQ(m.pageCalls, 0u);
            CHECK_EQ(m.stamped, m.proved);
            CHECK(m.proved > 0);
            CHECK_EQ(m.aliases + m.unproved, 0u);
            CHECK_EQ(m.reached, 19u);
        }
        if (mode == resumeHost || mode == aliasHost || mode == aliasSurface) {
            CHECK_EQ(m.aliases, 1u);  // repeated pairs use the proof for these two live BOs
            CHECK(!m.details.empty());
            if (m.details.empty()) return;
            const auto& detail = m.details[0];
            CHECK(!strcmp(detail.site, mode == resumeHost ? "resume" : "recording"));
            CHECK(!strcmp(detail.end, "screen"));
            CHECK(!strcmp(detail.slot, intermediate ? "ft" : "vb"));
            CHECK(!strcmp(detail.why, "page-alias"));
            CHECK(!strcmp(detail.input.kind, intermediate ? "iosurface" : "host"));
            CHECK_EQ(detail.target.gpu, screen->buffer()->gpuAddress());
            CHECK_EQ(detail.target.size, screen->buffer()->bo().size());
            CHECK_EQ(detail.color, 0u);
            if (mode == aliasHost) CHECK_EQ(m.binding, 26u);
            if (mode == resumeHost) CHECK_EQ(m.binding, 19u);  // resume plus the next 18 park attempts
        }
        if (mode == secondView) {
            CHECK(m.binding && !m.details.empty());
            if (!m.details.empty()) CHECK(!strcmp(m.details[0].why, "handle"));
        }
        if (mode == linear || mode == noProof) {
            CHECK(m.unproved > 0);
            CHECK_EQ(m.binding,19u);
            CHECK_EQ(m.isolated,0u);
            CHECK_EQ(m.reached,0u);
        } else if (want) {
            CHECK_EQ(m.side,0u);
            CHECK_EQ(m.reached,19u);
            if (ubwc && mode != maskPage) CHECK(m.isolated >= 20);
        } else if (mode == oldMask) {
            CHECK_EQ(m.reached,19u);
            CHECK_EQ(m.ineligible,19u);
        }
    }
#endif
}

TEST(merge_import_identity) {
    alignas(16384) uint8_t data[32768]{};
    Rig r, other;
    std::string why;
    auto host = hostBuffer(*r.gpu, data, sizeof(data), &why);
    auto tail = hostBuffer(*r.gpu, data + 16384, 16384, &why);
    auto foreign = hostBuffer(*other.gpu, data, sizeof(data), &why);
    CHECK(host && tail && foreign);
    if (!host || !tail || !foreign) return;
    CommandBuffer::MergeStats m;
    CHECK(!strcmp(m.collision(*host, 0, *tail, 0), "cpu"));
    CHECK(!strcmp(m.collision(*host, 0, *foreign, 0), "device"));
    CHECK_EQ(m.pairs.size(), 0u);
    auto arena = target(r, 32, 32);
    auto& b = *arena->buffer();
    b.markArena();
    CHECK(b.arena());
    CHECK(!strcmp(m.collision(*host, 54, b, 54), "surface"));
    CHECK(!m.collision(*host, 0, b, 0));
    CHECK(!m.collision(b, 0, *host, 0));
    CHECK_EQ(m.proved, 1u);
    r.fake->aliasPages(tail->bo().handle(), b.bo().handle());
    const char* whyAlias = m.collision(b, 0, *tail, 0);
    CHECK(whyAlias && !strcmp(whyAlias, "page-alias"));
    CHECK_EQ(m.aliases, 1u);
}

// A fresh MergeStats for each recording. Cache only definitive results
// for the same generations on this connection, regardless of argument order.
TEST(merge_page_generations) {
    alignas(16384) uint8_t bytes[32768]{};
    Rig r;
    r.gpu->setPoolEnabled(true);
    std::string why;
    auto a = hostBuffer(*r.gpu, bytes, 16384, &why);
    auto b = hostBuffer(*r.gpu, bytes + 16384, 16384, &why);
    CHECK(a && b);
    if (!a || !b) return;
    int error = 0;
    auto fresh = [&](bool* hit) {
        auto bo = r.gpu->newBo(16384, 0, &error, true, hit);
        return std::make_unique<Buffer>(std::move(bo), 16384);
    };
    bool hit = false;
    auto gem = fresh(&hit);
    auto handle = gem->bo().handle();
    auto instance = gem->bo().instance();
    CommandBuffer::MergeStats cold, warm, recycled, afterFailure, afterAlias;
    r.fake->setPageChecks(true);
    CHECK(!cold.collision(*a, 0, *gem, 0));
    CHECK_EQ(cold.pageCalls, 1u);
    r.fake->setPageChecks(false);
    CHECK(!warm.collision(*gem, 0, *a, 0));
    CHECK(!warm.collision(*a, 0, *gem, 0));
    CHECK_EQ(warm.pageHits, 1u);
    CHECK_EQ(warm.pageCalls, 0u);
    CHECK(!strcmp(warm.collision(*a, 81, *gem, 81), "surface"));
    CHECK(!strcmp(warm.collision(*b, 0, *gem, 0), "unproved"));
    r.fake->setPageChecks(true);
    CHECK(!afterFailure.collision(*gem, 0, *b, 0));
    CHECK_EQ(afterFailure.pageCalls, 1u);
    gem.reset();
    gem = fresh(&hit);
    CHECK(hit && gem->bo().handle() == handle && gem->bo().instance() != instance);
    r.fake->aliasPages(handle, a->bo().handle());
    auto alias = recycled.collision(*a, 0, *gem, 0);
    CHECK(alias && !strcmp(alias, "page-alias"));
    CHECK_EQ(recycled.pageCalls, 1u);
    r.fake->setPageChecks(false);
    alias = afterAlias.collision(*gem, 0, *a, 0);
    CHECK(alias && !strcmp(alias, "page-alias"));
    CHECK_EQ(afterAlias.pageHits, 1u);
}

// Three M3B recordings each ran out of the 192-call query budget. Full
// allocation stamps must also cover a rotated arena and the last 240 KiB
// texture, without relying on a prior command buffer warming a pair cache.
TEST(merge_stamp_pressure) {
    Rig r;
    r.gpu->setPoolEnabled(true);
    r.gpu->setPageStamps(true);
    r.fake->stampReplies(kStampVersion | 1u);
    r.fake->setPageChecks(false);
    alignas(16384) uint8_t data[32768]{};
    std::string why;
    auto arena = hostBuffer(*r.gpu, data, sizeof(data), &why);
    CHECK(arena);
    if (!arena) return;
    arena->markArena();
    constexpr unsigned W = 1080, H = 2400;
    r.fake->addSurface(83, W, H, 4352, 0x42475241u);
    TextureDesc d;
    d.width = W;
    d.height = H;
    d.format = PixelFormat::kBGRA8Unorm;
    d.usage = kTextureUsageRenderTarget | kTextureUsageRead;
    auto surface = Texture::wrapSurface(*r.gpu, 83, d, &why);
    CHECK(surface);
    if (!surface) return;
    std::vector<std::shared_ptr<Texture>> images;
    for (unsigned i = 0; i < 193; ++i) images.push_back(target(r, 32, 32));
    images.push_back(target(r, 240, 128, kTextureUsageRead, PixelFormat::kRGBA16Float));
    uint32_t poolHandle = images.back()->buffer()->bo().handle();
    r.fake->stampReplies(0);
    for (int q = 0; q < 3; ++q) {
        CommandBuffer::MergeStats m;
        for (auto& image : images) {
            auto& b = *image->buffer();
            CHECK(!m.collision(*arena, 0, b, 0));
            CHECK(!m.collision(b, 0, *surface->buffer(), 83));
            CHECK(!m.collision(*surface->buffer(), 83, b, 0));
        }
        CHECK_EQ(m.pageCalls + m.budget + m.unproved, 0u);
        CHECK_EQ(m.stamped, 388u);
        CHECK_EQ(m.proved, m.stamped);
        CHECK(!strcmp(m.collision(*arena, 83, *surface->buffer(), 83), "surface"));
        images.pop_back();
        images.push_back(target(r, 240, 128, kTextureUsageRead, PixelFormat::kRGBA16Float));
        CHECK_EQ(poolHandle, images.back()->buffer()->bo().handle());
    }
}

TEST(merge_stamp_only_proves_separation) {
    Rig r;
    r.gpu->setPageStamps(true);
    r.fake->stampReplies(kStampVersion | 4u);
    alignas(16384) uint8_t data[32768]{};
    std::string why;
    auto a = hostBuffer(*r.gpu, data, sizeof(data), &why);
    CHECK(a);
    if (!a) return;
    auto overlap = hostBuffer(*r.gpu, data + 16384, 16384, &why);
    CommandBuffer::MergeStats m;
    CHECK(!strcmp(m.collision(*a, 0, *overlap, 0), "cpu"));
    // Serial 4 sets bits 4 and 19. Ambiguous, equal, malformed, old
    // and exhausted stamps must all require a fresh comparison.
    const uint32_t shared = kStampValid | 16u | (1u << 19);
    for (auto reply : {std::pair<uint32_t, uint32_t>{kStampVersion | 6u, shared},
                       {kStampVersion | 6u, shared | 1u}, {kStampVersion | 6u, 0u},
                       {kStampVersion | 6u, kStampValid | 8u}, {kStampVersion | 4u, kStampValid},
                       {kStampVersion, kStampValid}, {0xb0000006u, kStampValid}, {0u, 0u}}) {
        r.fake->stampReplies(reply.first, reply.second);
        auto b = target(r, 32, 32);
        r.fake->aliasPages(a->bo().handle(), b->buffer()->bo().handle());
        CommandBuffer::MergeStats refused;
        auto result = refused.collision(*a, 0, *b->buffer(), 0);
        CHECK(result && !strcmp(result, "page-alias"));
        CHECK_EQ(refused.pageCalls, 1u);
        CHECK_EQ(refused.stamped, 0u);
    }
    r.fake->stampReplies(kStampVersion | 9u, kStampValid | 16u | (1u << 18));
    auto distinct = target(r, 32, 32);
    CHECK(!m.collision(*distinct->buffer(), 0, *a, 0));
    CHECK_EQ(m.stamped, 1u);
}

TEST(merge_page_budget) {
    alignas(16384) uint8_t bytes[16384]{};
    Rig r;
    std::string why;
    auto host = hostBuffer(*r.gpu, bytes, sizeof(bytes), &why);
    CHECK(host);
    if (!host) return;
    r.fake->setPageChecks(true);
    CommandBuffer::MergeStats previous, next;
    std::vector<std::shared_ptr<Texture>> images;
    for (unsigned k = 0; k < 194; ++k) images.push_back(target(r, 32, 32));
    CHECK(!previous.collision(*host, 0, *images[192]->buffer(), 0));
    for (unsigned i = 0; i < 192; ++i) CHECK(!next.collision(*host, 0, *images[i]->buffer(), 0));
    CHECK(!next.collision(*host, 0, *images[192]->buffer(), 0));
    auto whyNot = next.collision(*host, 0, *images[193]->buffer(), 0);
    CHECK(whyNot && !strcmp(whyNot, "budget"));
    CHECK_EQ(next.pageHits, 1u);
    CHECK_EQ(next.pageCalls, 192u);
    CHECK_EQ(next.budget, 1u);
}

// SWM p15..54. Every little pass had extra colour attachments but wrote
// only c0. The other attachment's format/actions weren't recorded: vary
// them and keep a real write, a clear and multiple draws as controls.
TEST(merge_swm_aux) {
    constexpr unsigned W = 1080, H = 2400;
    constexpr uint32_t usage = kTextureUsageRenderTarget | kTextureUsageRead;
    enum Shape { single, mixed, declared, writes, clears, several };
    for (Shape shape : {single, mixed, declared, writes, clears, several}) {
        Rig r;
        auto screen = target(r, W, H, usage, PixelFormat::kBGRA8Unorm);
        auto c1 = target(r, W, H, usage, PixelFormat::kRGBA16Float);
        auto c2 = target(r, W, H, usage, PixelFormat::kR32Float);
        RenderPass big, small;
        big.color0 = screen.get();
        big.more[0].texture = c1.get();
        big.more[1].texture = c2.get();
        small.load = LoadAction::kClear;
        std::shared_ptr<Texture> masks[2], extra[2];
        for (unsigned k = 0; k < (shape == mixed ? 2u : 1u); k++) {
            const unsigned w = shape == mixed ? 384 + k * 64 : 320, h = shape == mixed ? 448 : 320;
            masks[k] = target(r, w, h, usage, PixelFormat::kRGBA16Float);
            extra[k] = target(r, w, h, usage, PixelFormat::kRGBA16Float);
            CHECK(masks[k]->prepareRename());
        }
        auto cb = r.queue->commandBuffer();
        cb->setMergeRename(true);
        cb->setPassMerge(true);
        cb->setGmemMinDraws(32);
        cb->setGmemTuned(true);
        cb->setGmemOff(0x04000200u);
        cb->setGmemNative(true);
        const Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "button_fetch"};
        const Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "button_write"};
        Program disabled = mrt;
        disabled.moreBlend[0].writeMask = 0;
        auto readAux = fb, writeBoth = fb;
        readAux.fs.k.textures[0].fbTarget = 2;
        writeBoth.fs.numColorOutputs = 2;
        writeBoth.fs.colorRegid[1] = writeBoth.fs.colorRegid[0];
        writeBoth.fs.colorHalf[1] = writeBoth.fs.colorHalf[0];
        auto background = target(r, W, H, usage, PixelFormat::kBGRA8Unorm);
        Sampler sampler = nearestClamp();
        for (unsigned i = 0; i < 20; ++i) {
            const unsigned k = shape == mixed && (i % 4 == 1 || i % 4 == 2);
            small.color0 = masks[k].get();
            auto& aux = small.more[0];
            aux.texture = extra[k].get();
            if (shape == clears) aux.load = LoadAction::kClear;
            if (shape == mixed) { aux.load = LoadAction::kDontCare; aux.store = StoreAction::kDontCare; }
            auto d = wholeDraw(3, masks[k]->width(), masks[k]->height());
            CHECK(cb->draw(shape == writes ? mrt : shape == declared ? disabled : flatProgram(), small, d, {}, {}));
            if (shape == several) {
                auto continuation = small;
                continuation.load = LoadAction::kLoad;
                CHECK(cb->draw(flatProgram(), continuation, d, {}, {}));
            }
            Bindings reads;
            reads.samplers = {&sampler};
            reads.textures = {small.color0};
            d = wholeDraw(6, W, H);
            d.scissor = {40 + i % 4 * 250, 100 + i / 4 * 420, 240, 240};
            // c1 written on draws 2-4 and 6-8, read on 5 and 9.
            CHECK(cb->draw(texProgram(), big, d, {}, reads));
            for (unsigned j = 1; j <= 8; ++j)
                CHECK(cb->draw(j < 4 ? mrt : j == 4 || j == 8 ? readAux : writeBoth, big, d, {}, {}));
            // Both traces have a third c1 read at p20,22,30,46,48.
            // The two-size frame has one further fetch on every button.
            if (i == 2 || i == 3 || i == 7 || i == 15 || i == 16)
                CHECK(cb->draw(readAux, big, d, {}, {}));
            if (shape == mixed) CHECK(cb->draw(fb, big, d, {}, {}));
            reads.textures = {background.get()};
            CHECK(cb->draw(texProgram(), big, d, {}, reads));
        }
        cb->commit();
        cb->waitUntilCompleted();
        const auto& m = cb->mergeStats();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().faults, 0u);
        if (shape <= declared) {
            CHECK_EQ(cb->counts().passes, 21u);
            CHECK_EQ(cb->counts().draws, shape == mixed ? 245u : 225u);
            CHECK_EQ(m.auxIdle, m.renamed);
        } else if (shape == several) {
            CHECK_EQ(m.multi, 20u);
        } else {
            auto it = m.maskReasons.find(shape == writes ? "outputs" : "auxClear");
            CHECK(it != m.maskReasons.end() && it->second == 19);
        }
        CHECK_EQ(m.joined, shape <= declared ? 19u : 0u);
        CHECK_EQ(m.renamed, shape == mixed ? 18u : shape <= declared ? 19u : 0u);
    }
}

// Twenty small producers and a common three-colour target. Rewriting a sampled
// allocation (including a second owner of the very same texture) ends the run.
TEST(merge_twenty_buttons_obeys_the_versions_of_the_mask) {
    constexpr unsigned W = 1080, H = 2400;
    constexpr uint32_t usage = kTextureUsageRenderTarget | kTextureUsageRead;
    enum Mode { separate, reused, pairs, disabled, limited, otherAux, otherAux1, otherAction, readScreen, viaBuffer, viaIndex, renamed, alternating, excluded, loadOnly, held, fullPool, viaAlias, ubwc, captured, viewed };
    for (Mode mode : {separate, reused, pairs, disabled, limited, otherAux, otherAux1, otherAction, readScreen, viaBuffer, viaIndex, renamed, alternating, excluded, loadOnly, held, fullPool, viaAlias, ubwc, captured, viewed}) {
        Rig r;
        auto a = target(r, W, H, usage, PixelFormat::kBGRA8Unorm);
        auto b = target(r, W, H, usage, PixelFormat::kRGBA16Float);
        auto c = target(r, W, H, usage, PixelFormat::kR32Float);
        auto aux = mode == otherAux ? target(r, W, H, usage, PixelFormat::kR32Float) : nullptr;
        auto aux1 = mode == otherAux1 ? target(r, W, H, usage, PixelFormat::kRGBA16Float) : nullptr;
        RenderPass big, small;
        big.color0 = a.get();
        big.more[0].texture = b.get();
        big.more[1].texture = c.get();
        small.load = LoadAction::kClear;
        std::vector<std::shared_ptr<Texture>> masks;
        for (unsigned i = 0; i < (mode == pairs || mode == alternating ? 2u : mode == reused || mode >= renamed ? 1u : 20u); ++i)
            masks.push_back(target(r, 320, 320, usage, PixelFormat::kRGBA16Float));
        if (mode == ubwc) {
            TextureDesc desc = masks.front()->desc();
            desc.compressed = true;
            std::string why;
            auto t = Texture::make(*r.gpu, desc, &why);
            if (!t) continue;  // requires Mesa
            masks[0] = t;
        }
        if (mode >= renamed) for (const auto& mask : masks) {
            CHECK(mask->prepareRename());
            CHECK(mask->renameable());
            CHECK(!mask->buffer()->contents());
        }
        if (mode == viewed) {
            std::string why;
            auto view = Texture::view(masks[0], PixelFormat::kRGBA16Float, TextureType::k2D, 0, 1, 0, 1, &why);
            CHECK(view);
            view.reset();
            CHECK(!masks[0]->renameable());
        }
        if (mode == excluded) masks[0]->excludeRename();
        if (mode == loadOnly) small.load = LoadAction::kLoad;
        const auto original = masks.front()->gpuAddress();
        const auto external = mode == held ? masks.front()->buffer() : nullptr;
        const auto otherRecorder = mode == captured ? masks.front() : nullptr;
        auto cb = r.queue->commandBuffer();
        cb->setMergeRename(mode >= renamed || mode == reused);
        const unsigned n = mode == fullPool ? 34 : 20;
        cb->setGmemMinDraws(32);
        cb->setGmemTuned(true);
        cb->setGmemOff(0x04000200u);
        cb->setGmemNative(true);
        cb->setPassMerge(mode != disabled);
        if (mode == limited) cb->setGmemMaxTiles(12);
        const Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "button_fetch"};
        const Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "button_write"};
        Sampler sampler = nearestClamp();
        for (unsigned i = 0; i < n; ++i) {
            small.color0 = masks[i % masks.size()].get();
            if (mode == renamed) cb->keepAlive(masks.front());  // C API retains the attachment
            Bindings reads;
            reads.textures = {a.get()};
            reads.samplers = {&sampler};
            CHECK(cb->draw(mode == readScreen ? texProgram() : flatProgram(), small, wholeDraw(3, 320, 320), {},
                           mode == readScreen ? reads : Bindings{}));
            reads.textures = {small.color0};
            if (mode == otherAux1) big.more[0].texture = i % 2 ? aux1.get() : b.get();
            if (mode == otherAux) big.more[1].texture = i % 2 ? aux.get() : c.get();
            if (mode == otherAction) big.more[0].store = i % 2 ? StoreAction::kDontCare : StoreAction::kStore;
            Bindings vs;
            if (mode == viaAlias) vs.buffers.push_back({masks[0]->buffer().get(), 0});
            if (mode == viaBuffer) vs.buffers.push_back({masks[(i + 1) % 20]->buffer().get(), 0});
            Draw d = wholeDraw(6, W, H);
            if (mode == viaIndex) d.indexBuffer = masks[(i + 1) % 20]->buffer().get();
            d.scissor = {40 + i % 4 * 250, 100 + (i % 20) / 4 * 420, 240, 240};
            for (unsigned j = 0; j < 10; ++j)
                CHECK(cb->draw(j == 0 ? texProgram() : j < 5 ? mrt : fb, big, d, vs, j == 0 ? reads : Bindings{}));
        }
        cb->commit();
        cb->waitUntilCompleted();
        if (r.fake->stats().faults) std::printf("button %u %s\n", unsigned(mode), r.fake->stats().lastFault.c_str());
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().faults, 0u);
        const unsigned want = mode == fullPool ? 32 :
            mode == separate || mode == renamed || mode == alternating || mode == ubwc ? 19 : mode == pairs ? 10 : 0;
        CHECK_EQ(masks.front()->gpuAddress(), original);
        CHECK_EQ(cb->mergeStats().renamed, mode == alternating ? 18u : mode >= renamed ? want : 0u);
        if (mode == fullPool) CHECK_EQ(cb->mergeStats().pool, 1u);
        if (mode == held || mode == captured) {
            CHECK_EQ(cb->mergeStats().external, 19u);
            CHECK_EQ(cb->mergeStats().maskReasons.count(mode == held ? "bufferOwner" : "textureOwner"), 1u);
        }
        if (mode == viewed) CHECK_EQ(cb->mergeStats().maskReasons.count("view"), 1u);
        if (mode == loadOnly) CHECK_EQ(cb->mergeStats().maskReasons.count("load"), 1u);
        if (mode == excluded || mode == viewed || mode == reused || mode == loadOnly) CHECK_EQ(cb->mergeStats().ineligible, 19u);
        if (mode == viaAlias) CHECK_EQ(cb->mergeStats().untracked, 19u);
        if (cb->counts().mergedPasses != want) {
            auto m = cb->mergeStats();
            std::printf("mode %d joined %u war %u ineligible %u untracked %u external %u declined %u pool %u\n",
                     int(mode), m.joined, m.war, m.ineligible, m.untracked, m.external, m.declined, m.pool);
        }
        CHECK_EQ(cb->counts().mergedPasses, want);
        CHECK_EQ(cb->counts().passes, 2 * n - want);
        CHECK_EQ(cb->counts().draws, 11 * n);
        const auto& stats = cb->mergeStats();
        CHECK_EQ(stats.boundaries, mode == disabled ? 0u : n - 1);
        CHECK_EQ(stats.joined, want);
        if (mode == separate) CHECK_EQ(stats.promoted, 1u);
        if (mode == limited) CHECK_EQ(stats.sys, 19u);
        if (mode == reused || mode == viaBuffer || mode == viaIndex) CHECK_EQ(stats.war, 19u);
        if (mode == pairs) CHECK_EQ(stats.war, 9u);
        if (mode == readScreen) CHECK_EQ(stats.raw, 19u);
        if (mode == otherAux) CHECK_EQ(stats.aux2, 19u);
        if (mode == otherAux1) CHECK_EQ(stats.aux1, 19u);
        if (mode == otherAction) CHECK_EQ(stats.action, 19u);
    }
}

// A pass's fetching draws weigh 9 against the bar (gmemWeight): CoreAnimation's path pass with path_blit cut to its mask,
// 47 draws of which 12 fetch, is GMEM under the phone's bar of 56 -- 35 plain draws are not, and nor are the 47 with the
// weighting off (metal_gmem_off=512)
TEST(a_pass_of_fetching_draws_weighs_more_toward_gmem) {
    Rig r;
    auto t = target(r);
    RenderPass a;
    a.color0 = t.get();
    const Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "tri_fb"};
    // (and one fetch among few draws is enough: the path renderer's passes of a handful of draws, 293 ms in sysmem)
    for (const auto& [plain, fetching, off, want] :
         {std::tuple<int, int, bool, uint32_t>{35, 12, false, 1}, {35, 0, false, 0}, {35, 12, true, 0}, {7, 2, false, 1}, {7, 2, true, 0}, {9, 0, false, 0}}) {
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(56);
        cb->setGmemOff(CommandBuffer::kGmemAlwaysDual | (off ? CommandBuffer::kGmemFetchWeight : 0u));
        // (the plain ones first: the fake keeps tri_fb's constant load for the stage after it, and a plain program's
        // constlen of 0 after it reads as a load past the stage's constants there)
        for (int i = 0; i < plain + fetching; i++) CHECK(cb->draw(i >= plain ? fb : flatProgram(), a, wholeDraw(6), Bindings{}, Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().gmemPasses, want);
    }
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// A pass whose like has had few draws lately (under half the bar) is recorded for sysmem only: a pass of 10 draws after
// one of 1 stays in sysmem though 10 clears a bar of 8, saying why; the next like it, after 10, is GMEM again, and so is
// one after a light one that followed a heavy one (the peak, not the last time, decides)
TEST(a_pass_whose_like_was_light_is_recorded_for_sysmem_alone) {
    Rig r;
    auto t = target(r);
    RenderPass a;
    a.color0 = t.get();
    for (const auto& [draws, want, light] : {std::tuple<int, uint32_t, bool>{1, 0, false}, {10, 0, true}, {10, 1, false}, {1, 0, false}, {10, 1, false}}) {
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(8);
        cb->setGmemOff(CommandBuffer::kGmemAlwaysDual);   // (both ways, decided at the end: what this is about)
        for (int i = 0; i < draws; i++) CHECK(cb->draw(flatProgram(), a, wholeDraw(6), Bindings{}, Bindings{}));
        CHECK_EQ(cb->gmemRefusal().find("at most lately") != std::string::npos, light);
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().gmemPasses, want);
    }
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// The first full-screen animation after a quiet frame can start with a clear or a plain draw.
// A late framebuffer fetch must be represented in both recordings. Submit one whole pass, even
// if the last draw uses visibility and forbids replay.
TEST(gmem_heavy_only_reconsiders_replayable_heavy_fetches_after_light_history) {
    enum Policy { normal, enabled, forceSysmem, capTiles, overridden, ordered, compositor, canary, lateQuery, noProfile };
    struct Case { Policy policy; unsigned history, draws, fetches, width, height; bool tiles; };
    const Case cases[] = {
        {normal, 1, 60, 30, 828, 1792, false}, {enabled, 1, 60, 30, 828, 1792, true},
        {enabled, 1, 60, 29, 828, 1792, false}, {enabled, 8, 107, 105, 828, 1792, true},
        {enabled, 3, 81, 70, 828, 1792, true}, {enabled, 3, 107, 53, 828, 1792, false},
        {enabled, 3, 107, 54, 828, 1792, true}, {enabled, 1, 60, 1, 828, 1792, false},
        {enabled, 5, 81, 61, 828, 1792, true}, {enabled, 1, 59, 59, 828, 1792, false},
        {enabled, 1, 80, 0, 828, 1792, false}, {enabled, 1, 60, 60, 827, 1792, false},
        {enabled, 1, 60, 60, 828, 1788, false}, {forceSysmem, 1, 60, 60, 828, 1792, false},
        {capTiles, 1, 60, 60, 828, 1792, false}, {overridden, 1, 60, 60, 828, 1792, false}, {ordered, 1, 60, 60, 828, 1792, true},
        {normal, 3, 104, 75, 828, 1792, false}, {compositor, 3, 104, 75, 828, 1792, true},
        {compositor, 2, 107, 105, 828, 1792, true}, {compositor, 3, 59, 59, 828, 1792, false},
        {compositor, 3, 104, 0, 828, 1792, false}, {canary, 3, 104, 75, 828, 1792, false},
        {noProfile, 3, 90, 65, 828, 1792, true},
        {lateQuery, 1, 61, 51, 828, 1792, false},
        // Empty history still follows the existing dual/weighted choice, even for one fetch.
        {enabled, 0, 1, 1, 828, 1792, true},
    };
    const Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "tri_fb"};
    for (const auto& c : cases) {
        Rig r;
        auto t = target(r, c.width, c.height);
        RenderPass pass;
        pass.color0 = t.get();
        if (c.history) {
            auto prev = r.queue->commandBuffer();
            prev->setGmemMinDraws(32);
            for (unsigned i = 0; i < c.history; ++i) CHECK(prev->draw(flatProgram(), pass, wholeDraw(6), Bindings{}, Bindings{}));
            prev->commit();
            prev->waitUntilCompleted();
            CHECK(prev->status() == CommandBuffer::kCompleted);
            CHECK_EQ(prev->counts().gmemPasses, 0u);
        }
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(32);
        // Use the numeric values sent by the real plug-in, independently of the engine enums.
        const unsigned mask = c.policy == canary ? 0x0c000280u : c.policy == overridden ? 0x04000240u :
                              c.policy == ordered ? 0x04000280u : !c.history ? 0x04000000u : 0x04000200u;
        cb->setGmemOff(mask);
        const bool compositorMode = c.policy == compositor || c.policy == normal;
        if (compositorMode) {
            cb->setGmemTuned(true);
            cb->setGmemBinning(true);
        }
        if (c.policy != normal) cb->setGmemHeavy(true);
        if (c.policy == forceSysmem) cb->setGmem(false);
        if (c.policy == capTiles) cb->setGmemMaxTiles(1);
        cb->setProfile(c.policy != noProfile);
        std::string why;
        auto vis = newBuffer(*r.gpu, 64, &why);
        for (unsigned i = 0; i < c.draws; ++i) {
            Draw d = wholeDraw(6, c.width, c.height);
            if (c.policy == lateQuery && i + 1 == c.draws) {
                d.visibilityMode = 1;
                d.visibility = vis.get();
            }
            CHECK(cb->draw(i >= c.draws - c.fetches ? fb : flatProgram(), pass, d, Bindings{}, Bindings{}));
        }
        static unsigned reported, peak, draws, fetches, count;
        reported = 0;
        auto capture = [](unsigned p, unsigned d, unsigned f, unsigned tiles) {
            ++reported;
            peak = p;
            draws = d;
            fetches = f;
            count = tiles;
        };
        cb->logGmemHeavy(capture);
        CHECK_EQ(reported, 0u);
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().passes, 1u);
        CHECK_EQ(cb->counts().draws, c.draws);
        const bool tiles = c.tiles && (c.history == 0 || ARCTURUS_ENGINE_CHIP == 650);
        CHECK_EQ(cb->counts().gmemPasses, tiles ? 1u : 0u);
        if (compositorMode) CHECK_EQ(cb->counts().binnedPasses, tiles ? 1u : 0u);
        const auto times = cb->passTimes();
        CHECK_EQ(times.size(), c.policy == noProfile ? 0u : 1u);
        cb->logGmemHeavy(capture);
        CHECK_EQ(reported, tiles && c.history ? 1u : 0u);
        if (reported) {
            CHECK_EQ(peak, c.history);
            CHECK_EQ(draws, c.draws);
            CHECK_EQ(fetches, c.fetches);
            CHECK_EQ(count, cb->counts().tiles);
        }
        if (!times.empty()) {
            CHECK_EQ(times[0].fetches, c.fetches);
            CHECK_EQ(times[0].barriers, tiles && c.fetches ? 1u : c.fetches);
        }
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

// A pass whose like cleared the bar last time is recorded for tiles alone, its head straight onto the stream (a pass
// recorded both ways keeps both off the stream until it closes): with a bar of 8, the second pass of 10 draws is, and so
// is a light one after it (3 draws, drawn in tiles this once); the next one, after that light one, is recorded both ways
// again and closes in sysmem. With metal_gmem_off=32768 every one is recorded both ways, as before.
TEST(a_pass_whose_like_was_heavy_is_recorded_for_tiles_alone) {
    for (const bool off : {false, true}) {
        Rig r;
        auto t = target(r);
        RenderPass a;
        a.color0 = t.get();
        for (const auto& [draws, straight, want] :
             {std::tuple<int, bool, uint32_t>{10, false, 1}, {10, true, 1}, {3, true, 1}, {3, false, 0}}) {
            auto cb = r.queue->commandBuffer();
            cb->setGmemMinDraws(8);
            if (off) cb->setGmemOff(CommandBuffer::kGmemAlwaysDual);
            CHECK(cb->draw(flatProgram(), a, wholeDraw(6), Bindings{}, Bindings{}));
            CHECK_EQ(cb->streamWords() != 0, straight && !off);
            for (int i = 1; i < draws; i++) CHECK(cb->draw(flatProgram(), a, wholeDraw(6), Bindings{}, Bindings{}));
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            CHECK_EQ(cb->counts().gmemPasses, off && draws < 8 ? 0u : want);
        }
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

// A DontCare attachment is not loaded when the granules past its edge stay in its rows: 100 x 36 (the right edge in the
// rows' padding, 36 rows a multiple of 4) -- stored, not loaded; 100 x 37 (a granule row past the last) -- loaded too
TEST(a_dontcare_attachment_is_loaded_only_when_the_granules_pass_its_last_row) {
    for (const auto& [h, loads] : {std::pair<uint32_t, uint32_t>{36, 0}, {37, 1}}) {
        Rig r;
        auto t = target(r, 100, h, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        RenderPass a;
        a.color0 = t.get();
        a.load = LoadAction::kDontCare;
        auto cb = r.queue->commandBuffer();
        CHECK(cb->draw(flatProgram(), a, wholeDraw(3, 100, h), Bindings{}, Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto s = r.fake->stats();
        CHECK(s.tiles == 1 && s.tileLoads == loads && s.tileStores == 1);
    }
}

// A Clear in a GMEM pass is done in each tile by the event blit (RB_BLIT_CLEAR_COLOR, packed RGBA as the base format)
// rather than by the 2D engine into memory and loaded back. What the tiles store must be what the fill writes: the
// same bytes for BGRA8 (whose swap the store puts back), sRGB RGBA8 and RGBA16Float. A format gmemClearWords does not
// pack (R32Float) is filled as before and loaded.
TEST(gmem_clear_and_fetch_disables_fast_clear_only_for_that_pass) {
    using namespace a6xx;
    Rig r;
    auto a = target(r, 256, 256, kTextureUsageRenderTarget, PixelFormat::kRGBA16Float);
    auto b = target(r, 256, 256, kTextureUsageRenderTarget, PixelFormat::kRG32Float);
    auto c = target(r, 256, 256, kTextureUsageRenderTarget, PixelFormat::kRGBA16Float);
    auto rgba = target(r, 256, 256, kTextureUsageRenderTarget, PixelFormat::kRGBA8Unorm);
    RenderPass pass;
    pass.color0 = a.get();
    pass.more[0].texture = b.get();
    pass.more[1].texture = c.get();
    uint32_t words[kMaxColorOutputs][4] = {};
    const double zero[4] = {};
    const double tag[4] = {16, 16, 16, 16};
    CHECK(render::gmemClearWords(a->info(), zero, words[0]));
    CHECK(!render::gmemClearWords(b->info(), zero, words[1]));
    CHECK(render::gmemClearWords(c->info(), zero, words[2]));
    auto check = [&](uint32_t clear, bool fetch, bool affected) {
        render::GmemPlan plan;
        CHECK(render::gmemPlan(pass, &plan, nullptr));
        for (bool binned : {false, true}) {
            pm4::Stream out;
            render::Options opt;
            opt.gmemBinning = binned;
            render::encodeGmem(out, pass, plan, {{0x10000, 64}}, 0x20000, opt, 7u ^ clear, 7, fetch, clear, words, binned ? 0x100000 : 0);
            const auto& w = out.words();
            std::vector<uint32_t> values;
            for (size_t i = 0; i < w.size();) {
                const auto h = pm4::decode(w[i]);
                if (h.kind == pm4::Header::kRegisters && h.reg == REG_A6XX_RB_CCU_CNTL) values.push_back(w.at(i + 1));
                i += h.count + 1;
            }
            CHECK_EQ(values.size(), 2u);
            if (values.size() != 2) continue;
            const uint32_t bit = affected && ARCTURUS_ENGINE_CHIP == 650 ? A6XX_RB_CCU_CNTL_GMEM_FAST_CLEAR_DISABLE : 0u;
            CHECK_EQ(values.front(), rbCcuCntlGmem() | bit);
            CHECK_EQ(values.back(), rbCcuCntlSysmem() | (opt.ccuConcurrentResolve ? A6XX_RB_CCU_CNTL_CONCURRENT_RESOLVE : 0u));
        }
    };
    check(5, true, true);
    check(5, false, false);
    check(0, true, false);
    CHECK(render::gmemClearWords(a->info(), tag, words[0]));
    check(5, true, true);   // only slot 2 is zero
    CHECK(render::gmemClearWords(c->info(), tag, words[2]));
    check(5, true, true);   // nor is the value looked at
    pass.color0 = rgba.get();
    CHECK(render::gmemClearWords(rgba->info(), zero, words[0]));
    check(1, true, true);
    check(1, false, false);
    check(0, true, false);
}

TEST(a_clear_in_gmem_comes_out_as_the_fill_does) {
    for (const PixelFormat f : {PixelFormat::kBGRA8Unorm, PixelFormat::kRGBA8UnormSrgb, PixelFormat::kRGBA16Float, PixelFormat::kR32Float}) {
        std::vector<uint8_t> got[2];
        uint32_t clears = 0, fills = 0;
        for (int gm = 0; gm < 2; gm++) {
            Rig r;
            auto t = target(r, 100, 37, kTextureUsageRenderTarget | kTextureUsageRead, f);
            fillCoords(*t);
            RenderPass a;
            a.color0 = t.get();
            a.load = LoadAction::kClear;
            const double c[4] = {0.25, 0.5, 0.75, 0.6};
            for (int k = 0; k < 4; k++) a.clearColor[k] = c[k];
            render::Options o;
            o.gmem = gm != 0;
            // (a draw over a corner: the Clear covers the whole target all the same)
            Draw d = wholeDraw(3, 100, 37);
            d.viewport = Viewport{40, 10, 30, 12, 0, 1};
            auto cb = drawOnce(r, flatProgram(), a, d, o);
            CHECK(cb->status() == CommandBuffer::kCompleted);
            CHECK_EQ(r.fake->stats().faults, 0u);
            const uint8_t* p = static_cast<const uint8_t*>(t->contents());
            for (uint32_t y = 0; y < 37; y++) got[gm].insert(got[gm].end(), p + y * t->bytesPerRow(), p + y * t->bytesPerRow() + 100 * t->info().bytesPerPixel);
            if (gm) clears = r.fake->stats().tileClears, fills = r.fake->stats().fills;
        }
        CHECK(got[0] == got[1]);
        const bool packed = f != PixelFormat::kR32Float;
        CHECK_EQ(clears, packed ? 1u : 0u);
        CHECK_EQ(fills, packed ? 0u : 1u);
    }
}

// A binned GMEM pass: the binning pass runs every draw once (in BINNING_PASS), then each tile is given its streams
// (CP_SET_BIN_DATA5) and draws USE_VISIBILITY; the target comes back as it was through the tiles' loads and stores
TEST(a_binned_gmem_pass_bins_its_draws_then_tells_each_tile_its_streams) {
    Rig r;
    // (tall enough for three tiles at least, which the twin below needs: 300 rows are 2 x 2 bins of 160 on the A635; the
    // A650's bins hold 480 rows, so 1000 rows, 2 x 3 bins of 336)
    const uint32_t H = ARCTURUS_ENGINE_CHIP == 635 ? 300u : 1000u;
    auto t = target(r, 1125, H, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
    fillCoords(*t);
    RenderPass a;
    a.color0 = t.get();
    render::GmemPlan p;
    CHECK(render::gmemPlan(a, &p, nullptr));
    render::Options o;
    o.gmemBinning = true;
    auto cb = r.queue->commandBuffer();
    for (int i = 0; i < 3; i++) CHECK(cb->draw(flatProgram(), a, wholeDraw(3, 1125, H), Bindings{}, Bindings{}, o));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    const auto s = r.fake->stats();
    CHECK_EQ(s.faults, 0u);
    if (s.faults) std::printf("       %s\n", s.lastFault.c_str());
    CHECK(s.binningPasses == 1 && s.binnedDraws == 3 && s.binData == p.tiles() && s.tiles == p.tiles());
    CHECK_EQ(s.lastDraw.visCull, 1u);   // USE_VISIBILITY
    CHECK_EQ(coordsWrong(*t), 0u);
    CHECK_EQ(cb->counts().binnedPasses, 1u);
    // the twin: the tiles without RM6_BIN_END_OF_DRAWS, which on the phone hang at the third (the fake faults there)
    CHECK(p.tiles() >= 3);
    {
        render::Options twin = o;
        twin.gmemBinningStage = 9;
        auto c2 = r.queue->commandBuffer();
        for (int i = 0; i < 3; i++) CHECK(c2->draw(flatProgram(), a, wholeDraw(3, 1125, H), Bindings{}, Bindings{}, twin));
        c2->commit();
        c2->waitUntilCompleted();
        CHECK(r.fake->stats().faults > s.faults);
    }
}

// RB_RENDER_CNTL in a pass in tiles (a6xx.hpp kHasCpRegWrite): on the A650 BINNING for the binning pass and the tiles'
// value after it, each through CP_REG_WRITE with TRACK_RENDER_CNTL, and the draws in tiles writing none (their words run
// in the binning pass too); on the A635 no CP_REG_WRITE at all, its firmware having none. The fake faults a binning
// draw without BINNING on the A650, any other draw with it, and a CP_REG_WRITE on the A635.
TEST(a_pass_in_tiles_sets_rb_render_cntl_as_the_chip_takes_it) {
    using namespace a6xx;
    Rig r;
    const uint32_t H = ARCTURUS_ENGINE_CHIP == 635 ? 300u : 1000u;
    auto t = target(r, 1125, H, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
    fillCoords(*t);
    RenderPass a;
    a.color0 = t.get();
    render::GmemPlan p;
    CHECK(render::gmemPlan(a, &p, nullptr));
    // the draw as a tile's: no RB_RENDER_CNTL of its own where the pass writes it through the tracker
    {
        Encoded e(r, flatProgram(), a, wholeDraw(3, 1125, H), render::Options{}, Bindings{}, Bindings{}, &p);
        CHECK(e.ok);
        if (kHasCpRegWrite) {
            CHECK_EQ(e.reg(REG_A6XX_RB_RENDER_CNTL), Encoded::kNone);
        } else {
            CHECK_EQ(e.reg(REG_A6XX_RB_RENDER_CNTL), rbRenderCntlSysmem());
        }
    }
    for (int binned = 1; binned >= 0; binned--) {
        render::Options o;
        o.gmemBinning = binned != 0;
        const auto before = r.fake->stats();
        auto cb = r.queue->commandBuffer();
        for (int i = 0; i < 3; i++) CHECK(cb->draw(flatProgram(), a, wholeDraw(3, 1125, H), Bindings{}, Bindings{}, o));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto s = r.fake->stats();
        CHECK_EQ(s.faults, before.faults);
        if (s.faults != before.faults) std::printf("       %s\n", s.lastFault.c_str());
        CHECK_EQ(s.binningPasses - before.binningPasses, binned ? 1u : 0u);
        CHECK_EQ(s.tiles - before.tiles, p.tiles());
        // (binned: the binning pass's and the tiles'; not binned: the tiles' alone)
        CHECK_EQ(s.regWrites - before.regWrites, kHasCpRegWrite ? (binned ? 2u : 1u) : 0u);
        CHECK_EQ(coordsWrong(*t), 0u);
    }
    // a sysmem draw with BINNING set: refused on either chip
    {
        Twin w;
        w.at(REG_A6XX_RB_RENDER_CNTL) |= A6XX_RB_RENDER_CNTL_BINNING;
        CHECK(has(w.fault(), "a draw outside the binning pass with RB_RENDER_CNTL.BINNING set"));
    }
    if (kHasCpRegWrite) {
        // the binning pass without its CP_REG_WRITE (renderCntl off): its draws find BINNING clear
        render::Options o;
        o.gmemBinning = true;
        o.renderCntl = false;
        const uint32_t faults = r.fake->stats().faults;
        auto cb = r.queue->commandBuffer();
        for (int i = 0; i < 3; i++) CHECK(cb->draw(flatProgram(), a, wholeDraw(3, 1125, H), Bindings{}, Bindings{}, o));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK_EQ(r.fake->stats().faults, faults + 1);
        CHECK(has(r.fake->stats().lastFault, "a draw of the binning pass with RB_RENDER_CNTL.BINNING clear"));
    } else {
        // a CP_REG_WRITE where the firmware has none
        pm4::Stream s;
        const uint32_t w[3] = {uint32_t(TRACK_RENDER_CNTL) << CP_REG_WRITE_0_TRACKER__SHIFT, REG_A6XX_RB_RENDER_CNTL, rbRenderCntlSysmem()};
        s.packet(CP_REG_WRITE, w, 3);
        CHECK(has(faultOf(r, s.words()), "CP_REG_WRITE on a chip whose firmware has none"));
    }
}

// setPerfCounters: every select once and each counter read twice, the draws the same; without it not a word more.
TEST(perf_counters_bracket_the_buffer_and_cost_nothing_when_off) {
    size_t words[2] = {};
    for (int k = 0; k < 2; k++) {
        Rig r;
        auto t = target(r);
        RenderPass pass;
        pass.color0 = t.get();
        auto cb = r.queue->commandBuffer();
        cb->setProfile(true);
        if (k == 1) cb->setPerfCounters();
        CHECK(cb->draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{}, render::Options{}));
        words[k] = cb->streamWords();
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().faults, 0u);
        CHECK_EQ(r.fake->stats().draws, 1u);
        CHECK_EQ(cb->perfCounters().size(), k == 1 ? size_t(CommandBuffer::kNumPerfCounters) : size_t(0));
    }
    // two waits of one word, a select of two words and a read of four for each counter, before the first draw
    CHECK_EQ(words[1], words[0] + 2 + 6 * CommandBuffer::kNumPerfCounters);
    for (uint32_t i = 0; i < CommandBuffer::kNumPerfCounters; i++) {
        for (uint32_t j = i + 1; j < CommandBuffer::kNumPerfCounters; j++) {
            CHECK(CommandBuffer::kPerfCounters[i].select != CommandBuffer::kPerfCounters[j].select);
            CHECK(CommandBuffer::kPerfCounters[i].value != CommandBuffer::kPerfCounters[j].value);
        }
    }
}

// arcturus_engine_override_registers: a value given wins wherever the engine writes that register; bad text is not taken
TEST(register_overrides_replace_what_the_engine_writes) {
    CHECK_EQ(arcturus_engine_override_registers("8000:1234,8001:ffffffff"), 2u);
    pm4::Stream s;
    const uint32_t v[3] = {7, 8, 9};
    s.registers(0x8000, v, 3);
    CHECK_EQ(s.words()[1], 0x1234u);
    CHECK_EQ(s.words()[2], 0xffffffffu);
    CHECK_EQ(s.words()[3], 9u);
    CHECK_EQ(arcturus_engine_override_registers("a980:1000000/1100000,b980:0/1"), 2u);   // (some bits alone)
    CHECK_EQ(pm4::overridden(0xa980, 0x80100102u), 0x81000102u);
    CHECK_EQ(pm4::overridden(0xb980, 0x3u), 0x2u);
    CHECK_EQ(pm4::overridden(0xa981, 0x3u), 0x3u);
    CHECK_EQ(arcturus_engine_override_registers("a980:3/1"), 0u);
    CHECK_EQ(arcturus_engine_override_registers("80zz"), 0u);
    CHECK_EQ(arcturus_engine_override_registers(nullptr), 0u);
    pm4::Stream t;
    t.registers(0x8000, v, 3);
    CHECK_EQ(t.words()[1], 7u);
}

// sync_prog (CommandBuffer::setSyncProg): a wait for idle before a pass's first draw and before each draw whose
// programs are not the draw before's -- three draws of two programs, A B B, are two waits, one word each, more than
// without --, on by default on the A650 alone. The fake runs all three either way.
TEST(sync_prog_waits_for_idle_where_the_program_changes) {
    size_t words[3] = {};   // off, on, the default
    for (int k = 0; k < 3; k++) {
        Rig r;
        auto t = target(r);
        RenderPass pass;
        pass.color0 = t.get();
        render::Options o;
        o.gmem = false;
        auto cb = r.queue->commandBuffer();
        if (k < 2) cb->setSyncProg(k == 1);
        CHECK(cb->draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{}, o));
        CHECK(cb->draw(colorProgram(), pass, wholeDraw(6), Bindings{}, Bindings{}, o));
        CHECK(cb->draw(colorProgram(), pass, wholeDraw(6), Bindings{}, Bindings{}, o));
        words[k] = cb->streamWords();
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().faults, 0u);
        CHECK_EQ(r.fake->stats().draws, 3u);
    }
    CHECK_EQ(words[1], words[0] + 2);
    CHECK_EQ(words[2], CommandBuffer::kSyncProgDefault ? words[1] : words[0]);
    // setSyncProgLong: as many waits as always when any program is over the bound, none when all are under it
    for (int k = 0; k < 2; k++) {
        Rig r;
        auto t = target(r);
        RenderPass pass;
        pass.color0 = t.get();
        render::Options o;
        o.gmem = false;
        auto cb = r.queue->commandBuffer();
        cb->setSyncProgLong(k == 0 ? 1u : 1u << 20);
        CHECK(cb->draw(flatProgram(), pass, wholeDraw(), Bindings{}, Bindings{}, o));
        CHECK(cb->draw(colorProgram(), pass, wholeDraw(6), Bindings{}, Bindings{}, o));
        CHECK(cb->draw(colorProgram(), pass, wholeDraw(6), Bindings{}, Bindings{}, o));
        CHECK_EQ(cb->streamWords(), k == 0 ? words[1] : words[0]);
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().draws, 3u);
    }
    CHECK_EQ(CommandBuffer::kSyncProgDefault, ARCTURUS_ENGINE_CHIP == 650);
}

// Turnip's conditional loads and stores: in a binned pass a tile that no primitive reaches (its bit of VSC_STATE clear
// after the binning pass) neither loads nor stores, its memory being what its bin would hold. The fake leaves what it
// is told in VSC_STATE: every bin, as before -- every tile loads and stores; none -- every load and store left out and
// the target as it was. A pass that clears stores its tiles whatever the bins say (a Clear is no primitive), and
// kGmemUncondLoadStore loads and stores them all as before.
TEST(a_binned_pass_leaves_out_the_loads_and_stores_of_tiles_no_primitive_reaches) {
    for (int k = 0; k < 4; k++) {   // 0: every bin reached, 1: none, 2: none but the pass clears, 3: none under kGmemUncondLoadStore
        Rig r;
        auto t = target(r, 1125, 300, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        fillCoords(*t);
        RenderPass a;
        a.color0 = t.get();
        if (k == 2) {
            a.load = LoadAction::kClear;
            for (int c = 0; c < 4; c++) a.clearColor[c] = 0.5;
        }
        render::GmemPlan p;
        CHECK(render::gmemPlan(a, &p, nullptr));
        render::Options o;
        o.gmemBinning = true;
        r.fake->setVscVisible(k == 0 ? ~0u : 0u);
        auto cb = r.queue->commandBuffer();
        if (k == 3) cb->setGmemOff(CommandBuffer::kGmemUncondLoadStore);
        // (one draw where the pass clears: a draw of a pass that clears does not join the one before, which cleared too)
        for (int i = 0; i < (k == 2 ? 1 : 3); i++) CHECK(cb->draw(flatProgram(), a, wholeDraw(3, 1125, 300), Bindings{}, Bindings{}, o));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto s = r.fake->stats();
        CHECK_EQ(s.faults, 0u);
        if (s.faults) std::printf("       %s\n", s.lastFault.c_str());
        CHECK_EQ(cb->counts().binnedPasses, 1u);
        CHECK_EQ(s.tiles, p.tiles());
        if (k == 0 || k == 3) {
            // every tile loaded and stored: the target back as it was through GMEM
            CHECK_EQ(s.tileLoads, p.tiles());
            CHECK_EQ(s.tileStores, p.tiles());
            CHECK_EQ(s.condSkipped, 0u);
            CHECK_EQ(coordsWrong(*t), 0u);
        } else if (k == 1) {
            // none: the memory never touched (the fake's GMEM holds 0xcd, which a store would have put there)
            CHECK_EQ(s.tileLoads, 0u);
            CHECK_EQ(s.tileStores, 0u);
            CHECK_EQ(s.condSkipped, 3 * p.tiles());   // (the load, the draws, the store)
            CHECK_EQ(coordsWrong(*t), 0u);
        } else {
            // cleared in the tiles: nothing loaded, every tile stored all the same (only the draws, which reach none, skipped)
            CHECK_EQ(s.tileLoads, 0u);
            CHECK_EQ(s.tileStores, p.tiles());
            CHECK_EQ(s.condSkipped, p.tiles());
        }
    }
}

// render::Options::gmemCondDraws: a tile no primitive reaches does not run its draws' words either -- behind the same
// VSC_STATE bit as its loads and stores. Every bin reached: every tile draws as with kGmemUncondDraws (the same draws seen,
// the same pixels); none: no tile draws, and each tile's draws are one more skipped CP_COND_REG_EXEC beside its load and
// its store.
TEST(a_binned_pass_leaves_out_the_draws_of_tiles_no_primitive_reaches) {
    std::vector<uint8_t> pixels[2];
    size_t seen[3] = {};
    uint32_t skipped[3] = {}, tiles = 0;
    for (int k = 0; k < 3; k++) {   // 0: every bin reached, kGmemUncondDraws; 1: every bin; 2: none
        Rig r;
        auto t = target(r, 1125, 300, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        fillCoords(*t);
        RenderPass a;
        a.color0 = t.get();
        render::GmemPlan p;
        CHECK(render::gmemPlan(a, &p, nullptr));
        tiles = p.tiles();
        render::Options o;
        o.gmemBinning = true;
        r.fake->setVscVisible(k == 2 ? 0u : ~0u);
        auto cb = r.queue->commandBuffer();
        if (k == 0) cb->setGmemOff(CommandBuffer::kGmemUncondDraws);
        for (int i = 0; i < 3; i++) CHECK(cb->draw(flatProgram(), a, wholeDraw(3, 1125, 300), Bindings{}, Bindings{}, o));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto st = r.fake->stats();
        CHECK_EQ(st.faults, 0u);
        if (st.faults) std::printf("       %s\n", st.lastFault.c_str());
        CHECK_EQ(cb->counts().binnedPasses, 1u);
        seen[k] = r.fake->drawsSeen().size();
        skipped[k] = st.condSkipped;
        if (k < 2) {
            pixels[k].resize(size_t(1125) * 300 * 4);
            CHECK(t->read(0, 0, 1125, 300, pixels[k].data(), 1125 * 4, nullptr));
        } else {
            CHECK_EQ(coordsWrong(*t), 0u);   // (nothing stored: the memory as it was)
        }
    }
    CHECK(seen[0] > 0);
    CHECK_EQ(seen[1], seen[0]);
    CHECK(pixels[0] == pixels[1]);
    CHECK_EQ(skipped[0], 0u);
    CHECK_EQ(skipped[1], 0u);
    CHECK_EQ(seen[2], 0u);
    CHECK_EQ(skipped[2], 3 * tiles);
}

// GmemPlan::square (kGmemSquareBins): bins about as tall as wide -- more columns than the strips, within a quarter more
// bins -- for one attachment and for Maps' 4x colour with its depth and stencil; drawn so, a binned pass's pixels are the
// strips' to the byte, its tiles the square plan's.
TEST(square_bins_draw_what_strips_draw) {
    {
        Rig r;
        auto t = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        RenderPass a;
        a.color0 = t.get();
        render::GmemPlan ps, pq;
        CHECK(render::gmemPlan(a, &ps, nullptr));
        CHECK(render::gmemPlan(a, &pq, nullptr, ~0u, true));
        CHECK_EQ(ps.cols, 2u);
        CHECK(pq.cols > ps.cols);
        CHECK(pq.tiles() <= ps.tiles() * 5 / 4);
        CHECK(pq.binW <= pq.binH + 2 * a6xx::kTileAlignW);
        CHECK(pq.binW % a6xx::kTileAlignW == 0 && pq.binH % a6xx::kTileAlignH == 0);
        CHECK(pq.cols * pq.binW >= 1125u && pq.rows * pq.binH >= 2436u);
    }
    {
        // (Maps' main pass: 828 x 1792, 4x BGRA8 and a memoryless 4x Depth32Float_Stencil8: 112 strips of 832 x 16. The
        // A650: 16 + 16 + 4 bytes a pixel, the colour's room 1130496 * 16 / 36 -> 40 pages = 491520, / (864 * 16) = 35 -> 32
        // rows, the depth's 503808 and the stencil's 135168 holding 32 too: 56 strips of 864 x 32)
        Rig r;
        TextureDesc cd;
        cd.type = TextureType::k2DMultisample;
        cd.samples = 4;
        cd.format = PixelFormat::kBGRA8Unorm;
        cd.width = 828;
        cd.height = 1792;
        cd.usage = kTextureUsageRenderTarget;
        std::string why;
        auto t = Texture::make(*r.gpu, cd, &why);
        TextureDesc dd = cd;
        dd.format = PixelFormat::kDepth32FloatStencil8;
        auto z = Texture::make(*r.gpu, dd, &why);
        auto out = target(r, 828, 1792, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        CHECK(t != nullptr && z != nullptr && out != nullptr);
        if (t == nullptr || z == nullptr || out == nullptr) return;
        RenderPass a;
        a.color0 = t.get();
        a.load = LoadAction::kClear;
        a.store = StoreAction::kDontCare;
        a.resolve = out.get();
        a.depth = z.get();
        a.depthLoad = LoadAction::kClear;
        a.depthStore = StoreAction::kDontCare;
        a.stencil = z.get();
        a.stencilLoad = LoadAction::kClear;
        a.stencilStore = StoreAction::kDontCare;
        render::GmemPlan ps, pq;
        CHECK(render::gmemPlan(a, &ps, nullptr));
        CHECK(render::gmemPlan(a, &pq, nullptr, ~0u, true));
        CHECK_EQ(ps.binH, ARCTURUS_ENGINE_CHIP == 635 ? 16u : 32u);
        CHECK(pq.cols > 1u && pq.binH > ps.binH);
        CHECK(pq.tiles() <= ps.tiles() * 5 / 4);
        std::printf("       Maps' pass: strips %ux%u x %u, square %ux%u x %u\n", ps.binW, ps.binH, ps.tiles(), pq.binW, pq.binH, pq.tiles());
    }
    std::vector<uint8_t> pixels[2];
    for (int k = 0; k < 2; k++) {   // 0: strips, 1: square bins
        Rig r;
        auto t = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        fillCoords(*t);
        RenderPass a;
        a.color0 = t.get();
        render::GmemPlan p;
        CHECK(render::gmemPlan(a, &p, nullptr, ~0u, k == 1));
        render::Options o;
        o.gmemBinning = true;
        r.fake->setVscVisible(~0u);
        auto cb = r.queue->commandBuffer();
        if (k == 1) cb->setGmemOff(CommandBuffer::kGmemSquareBins);
        Draw small = wholeDraw(3, 1125, 2436);
        small.viewport = Viewport{100, 700, 400, 300, 0, 1};
        CHECK(cb->draw(flatProgram(), a, wholeDraw(3, 1125, 2436), Bindings{}, Bindings{}, o));
        CHECK(cb->draw(colorProgram(), a, small, Bindings{}, Bindings{}, o));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto st = r.fake->stats();
        CHECK_EQ(st.faults, 0u);
        if (st.faults) std::printf("       %s\n", st.lastFault.c_str());
        CHECK_EQ(cb->counts().gmemPasses, 1u);
        CHECK_EQ(st.tiles, p.tiles());
        pixels[k].resize(size_t(1125) * 2436 * 4);
        CHECK(t->read(0, 0, 1125, 2436, pixels[k].data(), 1125 * 4, nullptr));
    }
    CHECK(pixels[0] == pixels[1]);
}

// A pass tiled over its render area alone has its grid's corner at the area's (aligned down), but the hardware bins the
// binning pass's primitives on a grid from the window's corner: tile (x, y) would be given the visibility of the bin at
// (x, y) from the window's corner -- another place on the screen -- and miss draws (the phone: a low-battery alert left
// out of most frames while a finger moved on it, 19 one-frame flickers in a recording against none without the binning).
// Such a pass is not binned: its tiles draw every draw (CP_SET_VISIBILITY_OVERRIDE 1), the whole screen's passes still are.
TEST(a_pass_tiled_over_a_corner_is_not_binned) {
    Rig r;
    auto t = target(r, 1125, 2436, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
    fillCoords(*t);
    RenderPass a;
    a.color0 = t.get();
    render::Options o;
    o.gmemBinning = true;
    auto cb = r.queue->commandBuffer();
    Draw d = wholeDraw(3);
    d.viewport = Viewport{300, 1000, 100, 50, 0, 1};
    CHECK(cb->draw(flatProgram(), a, d, Bindings{}, Bindings{}, o));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    const auto s = r.fake->stats();
    CHECK_EQ(s.faults, 0u);
    CHECK(s.tiles == 1 && s.binningPasses == 0 && s.binData == 0);
    CHECK_EQ(cb->counts().binnedPasses, 0u);
    CHECK_EQ(coordsWrong(*t), 0u);
    // the whole screen's pass, after it, binned as before
    auto c2 = r.queue->commandBuffer();
    CHECK(c2->draw(flatProgram(), a, wholeDraw(3, 1125, 2436), Bindings{}, Bindings{}, o));
    c2->commit();
    c2->waitUntilCompleted();
    CHECK_EQ(c2->counts().binnedPasses, 1u);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// A pass whose streams overran their pitch turns the binning off for the queue: the command processor's compare marks
// the word (render::kVscOverflowAt), the queue reads it when the buffer completes, and the next pass draws every draw
TEST(a_visibility_stream_overflow_turns_the_binning_off) {
    Rig r;
    auto t = target(r, 1125, 300, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
    fillCoords(*t);
    RenderPass a;
    a.color0 = t.get();
    render::Options o;
    o.gmemBinning = true;
    auto pass = [&]() {
        auto cb = r.queue->commandBuffer();
        for (int i = 0; i < 3; i++) CHECK(cb->draw(flatProgram(), a, wholeDraw(3, 1125, 300), Bindings{}, Bindings{}, o));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        return cb->counts().binnedPasses;
    };
    CHECK_EQ(pass(), 1u);
    CHECK(r.queue->binningOk());   // (no stream near its limit: the compare wrote nothing)
    std::string why;
    auto v = r.queue->vscBuffer(&why);
    CHECK(v != nullptr);
    if (v == nullptr) return;
    // the word as the compare writes it: the fake's VSC leaves its size registers at 0, so the overrun is put there by hand
    *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(v->contents()) + 32ull * render::kVscDrawPitch + render::kVscOverflowAt) = 2;
    CHECK_EQ(pass(), 1u);   // (binned still: the word is read once this one completes)
    CHECK(!r.queue->binningOk());
    CHECK_EQ(pass(), 0u);
    CHECK_EQ(coordsWrong(*t), 0u);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// Why each profiled pass stayed in sysmem, pass by pass (CommandBuffer::passSysmemWhy): a pass with depth says so while
// the GMEM pass beside it says nothing; a pass of 1 draw under a bar of 2 names the bar; GMEM off names the boot-arg
TEST(each_profiled_pass_says_why_it_was_drawn_in_sysmem) {
    Rig r;
    auto t = target(r);
    RenderPass a;
    a.color0 = t.get();
    {
        auto cb = r.queue->commandBuffer();
        cb->setProfile(true);
        cb->setGmemMinDraws(2);
        CHECK(cb->draw(flatProgram(), a, wholeDraw(6), Bindings{}, Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().gmemPasses, 0u);
        CHECK(std::string(cb->passSysmemWhy(0)).find("fewer than metal_gmem_draws=2") != std::string::npos);
        CHECK(cb->passSysmemWhy(1)[0] == 0);   // (past the passes)
    }
    {
        auto cb = r.queue->commandBuffer();
        cb->setProfile(true);
        CHECK(cb->draw(flatProgram(), a, wholeDraw(6), Bindings{}, Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK_EQ(cb->counts().gmemPasses, 1u);
        CHECK(cb->passSysmemWhy(0)[0] == 0);
    }
    {
        auto cb = r.queue->commandBuffer();
        cb->setProfile(true);
        cb->setGmem(false);
        cb->setGmemMinDraws(32);  // the plug-in default must still allow an explicit sysmem-only run
        cb->setGmemBinning(true);
        CHECK(cb->draw(flatProgram(), a, wholeDraw(6), Bindings{}, Bindings{}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK_EQ(cb->counts().gmemPasses, 0u);
        CHECK(std::string(cb->passSysmemWhy(0)).find("GMEM off") != std::string::npos);
    }
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// --- a multisample pass in tiles: its samples, its depth and its stencil in the bins, resolved by the store -------------

namespace {
std::shared_ptr<Texture> msDepth(Rig& r, uint32_t samples = 4, PixelFormat f = PixelFormat::kDepth32FloatStencil8) {
    TextureDesc d;
    d.type = TextureType::k2DMultisample;
    d.samples = samples;
    d.format = f;
    d.width = d.height = 64;
    d.usage = kTextureUsageRenderTarget;
    std::string why;
    auto t = Texture::make(*r.gpu, d, &why);
    CHECK(t != nullptr);
    if (t == nullptr) std::printf("       %s\n", why.c_str());
    return t;
}
// Maps' main pass as it comes (logs/192915: c0 4x BGRA8 sRGB, MultisampleResolve; a memoryless 4x Depth32Float_Stencil8,
// DontCare both ways): here cleared, to be resolved
RenderPass msPass(const Texture& ms, const Texture& msd, const Texture& out) {
    RenderPass p;
    p.color0 = &ms;
    p.load = LoadAction::kClear;
    p.store = StoreAction::kDontCare;
    const double c[4] = {0.25, 0.5, 0.75, 1.0};
    for (int k = 0; k < 4; k++) p.clearColor[k] = c[k];
    p.resolve = &out;
    p.depth = &msd;
    p.depthLoad = LoadAction::kClear;
    p.depthStore = StoreAction::kDontCare;
    p.clearDepth = 1.0;
    p.stencil = &msd;
    p.stencilLoad = LoadAction::kClear;
    p.stencilStore = StoreAction::kDontCare;
    p.clearStencil = 0x5a;
    return p;
}
uint32_t pixelsNot(const Texture& t, uint32_t word) {
    uint32_t off = 0;
    const uint8_t* p = static_cast<const uint8_t*>(t.contents());
    for (uint32_t y = 0; y < t.height(); y++)
        for (uint32_t x = 0; x < t.width(); x++) off += memcmp(p + y * t.bytesPerRow() + x * 4ull, &word, 4) != 0;
    return off;
}
}  // namespace

// The plan: a pixel's bytes in its bin are all its samples' (16 for 4x BGRA8), the depth's 4 a sample and the S8 plane's
// 1 after the colour, each bin apart and below the colour cache, the bins sized for the widest of the three
TEST(a_multisample_pass_plans_its_samples_depth_and_stencil_in_gmem) {
    Rig r;
    TextureDesc cd;
    cd.type = TextureType::k2DMultisample;
    cd.samples = 4;
    cd.format = PixelFormat::kBGRA8Unorm;
    cd.width = 828;
    cd.height = 1792;
    cd.usage = kTextureUsageRenderTarget;
    std::string why;
    auto ms = Texture::make(*r.gpu, cd, &why);
    TextureDesc dd = cd;
    dd.format = PixelFormat::kDepth32FloatStencil8;
    auto msd = Texture::make(*r.gpu, dd, &why);
    auto out = target(r, 828, 1792, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
    CHECK(ms != nullptr && msd != nullptr && out != nullptr);
    if (ms == nullptr || msd == nullptr || out == nullptr) return;
    const RenderPass a = msPass(*ms, *msd, *out);
    render::GmemPlan p;
    CHECK(render::gmemPlan(a, &p, &why));
    if (!why.empty()) std::printf("       %s\n", why.c_str());
    CHECK_EQ(p.samples, 4u);
    CHECK_EQ(p.bpp[0], 16u);
    CHECK_EQ(p.depthBpp, 16u);
    CHECK_EQ(p.stencilBpp, 4u);
    CHECK(p.base[0] + p.room[0] <= p.depthBase && p.depthBase + p.depthRoom <= p.stencilBase && p.stencilBase + p.stencilRoom <= a6xx::kGmemCcuColorOffset);
    const uint64_t bin = uint64_t(p.binW) * p.binH;
    CHECK(bin * 16 <= p.room[0] && bin * 16 <= p.depthRoom && bin * 4 <= p.stencilRoom);
    CHECK(p.cols * p.binW >= 828 && p.rows * p.binH >= 1792);
    std::printf("       828x1792 4x BGRA8 + 4x D32S8: %u x %u tiles of %u x %u\n", p.cols, p.rows, p.binW, p.binH);
    // what stays in sysmem: a depth loaded or stored, a depth of other samples, a resolve into another format
    for (int k = 0; k < 3; k++) {
        RenderPass b = a;
        if (k == 0) b.depthLoad = LoadAction::kLoad;
        if (k == 1) b.depthStore = StoreAction::kStore;
        if (k == 2) b.stencilStore = StoreAction::kStore;
        std::string w;
        CHECK(!render::gmemPlan(b, &p, &w) && !w.empty());
    }
    auto rgba16 = target(r, 828, 1792, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kRGBA16Float);
    RenderPass c = a;
    c.resolve = rgba16.get();
    std::string w;
    CHECK(!render::gmemPlan(c, &p, &w));
    CHECK(w.find("resolve") != std::string::npos);
}

// Through the command buffer: the pass in tiles (whatever its draws: a multisample pass always is), the colour, the depth
// and the stencil cleared in the bins (no fill of memory), the samples never stored (DontCare), and the store's event
// blit averaging each pixel's four samples into the resolve texture -- the clear colour, 40 80 bf ff, everywhere
TEST(a_multisample_pass_in_tiles_clears_its_bins_and_the_store_resolves) {
    Rig r;
    auto ms = msTarget(r);
    auto msd = msDepth(r);
    auto out = target(r);
    if (ms == nullptr || msd == nullptr || out == nullptr) return;
    std::memset(out->contents(), 0x11, out->bytesPerRow() * 64);
    const RenderPass a = msPass(*ms, *msd, *out);
    Program p = flatProgram();
    p.samples = 4;
    Draw d = wholeDraw(3);
    d.depth = DepthState{1, true};
    auto cb = r.queue->commandBuffer();
    CHECK(cb->draw(p, a, d, Bindings{}, Bindings{}));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    const auto s = r.fake->stats();
    CHECK_EQ(s.faults, 0u);
    CHECK_EQ(cb->counts().gmemPasses, 1u);
    const uint32_t tiles = cb->counts().tiles;
    CHECK(tiles >= 1);
    CHECK_EQ(s.tileClears, 3 * tiles);   // the colour, the depth, the stencil
    CHECK_EQ(s.tileLoads, 0u);
    CHECK_EQ(s.tileStores, tiles);       // the resolve alone
    CHECK_EQ(s.tiledFills, 0u);
    CHECK_EQ(s.fills, 0u);
    CHECK_EQ(s.copies, 0u);              // (no 2D resolve after it)
    CHECK_EQ(pixelsNot(*out, 0xffbf8040u), 0u);
}

// A resolve writes a second image. The VSC bit describes draws only, as
// does the draw scissor. Neither limits which loaded samples are resolved.
// The second target gets no shader outputs and was unused by the last pass.
TEST(loaded_msaa_resolves_cover_empty_bins_and_pixels_outside_the_scissor) {
    for (uint32_t samples : {2u, 4u}) for (bool empty : {true, false}) {
        Rig r;
        auto a = msTarget(r, samples), b = msTarget(r, samples);
        auto ra = target(r), rb = target(r);
        if (!a || !b || !ra || !rb) return;
        for (uint32_t y = 0; y < 64; ++y) {
            auto* row = static_cast<uint8_t*>(a->buffer()->contents()) + y * a->bytesPerRow();
            for (uint32_t x = 0; x < 64 * samples; ++x) std::memset(row + 4 * x, (x & 1) ? 0x60 : 0x20, 4);
        }
        std::memset(b->buffer()->contents(), 0x75, b->bytesPerRow() * 64);
        std::memset(ra->contents(), 0x11, ra->bytesPerRow() * 64);
        std::memset(rb->contents(), 0x22, rb->bytesPerRow() * 64);
        RenderPass pass;
        pass.color0 = a.get();
        pass.resolve = ra.get();
        pass.store = StoreAction::kDontCare;
        pass.more[0].texture = b.get();
        pass.more[0].resolve = rb.get();
        pass.more[0].store = StoreAction::kDontCare;
        r.queue->noteTouched(render::tuneKeyOf(pass), 0, 1u);
        r.fake->setVscVisible(0);
        auto cb = r.queue->commandBuffer();
        cb->setGmemBinning(empty);
        Program p = flatProgram();
        p.samples = samples;
        Draw d = wholeDraw();
        if (!empty) d.scissor = Scissor{0, 0, 16, 8};
        CHECK(cb->draw(p, pass, d, {}, {}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto s = r.fake->stats();
        CHECK_EQ(s.faults, 0u);
        CHECK_EQ(cb->counts().gmemPasses, 1u);
        CHECK_EQ(cb->counts().binnedPasses, empty ? 1u : 0u);
        CHECK_EQ(s.tileLoads, 2 * cb->counts().tiles);
        CHECK_EQ(s.tileStores, 2 * cb->counts().tiles);
        CHECK_EQ(s.condSkipped, empty ? cb->counts().tiles : 0u);
        // The model performs the event blits but has no test shader changing the samples.
        CHECK_EQ(pixelsNot(*ra, 0x40404040u), 0u);
        CHECK_EQ(pixelsNot(*rb, 0x75757575u), 0u);
    }
}

// A fragment stage writing draw arguments is not replayable. A split here would lose
// everything written to the stencil in GMEM. Require a single sysmem pass, including
// the initial clears, the non-replayable draw and an indexed indirect draw at offset 4.
TEST(msaa_stencil_survives_a_nonreplayable_draw_in_the_middle) {
    Rig r;
    auto ms = msTarget(r), ds = msDepth(r), out = target(r);
    RenderPass pass = msPass(*ms, *ds, *out);
    Program p = flatProgram();
    p.samples = 4;
    Draw d = wholeDraw(6);
    d.stencil.enabled = true;
    d.stencil.front = d.stencil.back = StencilFace{7, 0, 0, 2, 0xff, 0xff};
    d.stencil.frontReference = d.stencil.backReference = 0x83;
    auto cb = r.queue->commandBuffer();
    cb->setGmemMinDraws(32);
    CHECK(cb->draw(p, pass, d, Bindings{}, Bindings{}));
    pass.load = pass.depthLoad = pass.stencilLoad = LoadAction::kLoad;
    const uint32_t words[] = {6, 1, 0, 0, 0}, indices[] = {99, 0, 1, 2, 3, 4, 5};
    auto args = bufferWith(r, words, sizeof words);
    auto index = bufferWith(r, indices, sizeof indices);
    Program writer = p;
    writer.fs.k.numSsbos = writer.fs.k.numIbos = 1;
    writer.ssboWrites = 2;
    Bindings fsb;
    fsb.buffers = {Binding{args.get(), 0}};
    d.stencil.front.pass = d.stencil.back.pass = 0;
    CHECK(cb->draw(writer, pass, d, Bindings{}, fsb));
    Draw indirect = d;
    indirect.indexBuffer = index.get();
    indirect.indexType = 1;
    indirect.indexOffset = 4;
    indirect.indirect = args.get();
    CHECK(cb->draw(p, pass, indirect, Bindings{}, Bindings{}));
    CHECK(cb->draw(p, pass, d, Bindings{}, Bindings{}));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK_EQ(cb->status(), CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(cb->counts().gmemPasses, 0u);
    CHECK_EQ(cb->counts().passes, 1u);
    CHECK_EQ(r.fake->stats().draws, 4u);
    CHECK_EQ(r.fake->stats().tiledFills, 2u);
    CHECK_EQ(r.fake->stats().copies, 1u);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// Same-program atomics may overlap until the application actually asks for an ordering point.
TEST(apple3_device_writers_do_not_wait_between_unordered_draws) {
    using namespace a6xx;
    Rig r;
    auto t = target(r);
    auto buf = bufferWith(r, "abcd", 4);
    Bindings b;
    b.buffers = {Binding{buf.get(), 0}};
    RenderPass pass;
    pass.color0 = t.get();
    for (bool vertex : {true, false}) for (bool writer : {true, false}) for (bool trial : {false, true}) {
        auto p = flatProgram();
        auto& stage = vertex ? p.vs : p.fs;
        stage.k.numSsbos = stage.k.numIbos = 1;
        p.ssboWrites = !writer ? 0 : vertex ? 1 : 2;
        render::Options o;
        o.orderBufferWrites = trial;
        Encoded e(r, p, pass, wholeDraw(3), o, b, b);
        CHECK(e.ok);
        e.stream.clear();
        CHECK(render::encodeInPass(e.stream, p, pass, wholeDraw(3), b, b, e.vsProgram->gpuAddress(), e.fsProgram->gpuAddress(),
                                   e.table->gpuAddress(), static_cast<uint8_t*>(e.table->contents()), &e.error, o, nullptr, false));
        CHECK(e.find(CP_DRAW_INDX_OFFSET) != size_t(-1));
        CHECK_EQ(render::gmemDrawOk(p, pass, wholeDraw(3), b, b, nullptr), !writer);
        CHECK_EQ(e.findEvent(CACHE_FLUSH_TS), size_t(-1));
        CHECK_EQ(e.find(CP_WAIT_MEM_GTE), size_t(-1));
    }
}

// Depth-only MSAA can start tiled, then meet a draw with side effects. Spilling colour or
// resolving early would drop the prepass depth. Issue all three once in the sysmem recording.
TEST(apple3_depth_prepass_survives_a_buffer_writer_without_replay) {
    for (bool vertex : {true, false}) {
        Rig r;
        auto ms = msTarget(r), depth = msDepth(r, 4, PixelFormat::kDepth32Float), out = target(r);
        RenderPass pass = msPass(*ms, *depth, *out);
        pass.stencil = nullptr;
        auto p = flatProgram();
        p.samples = 4;
        auto writer = p;
        auto& stage = vertex ? writer.vs : writer.fs;
        stage.k.numSsbos = stage.k.numIbos = 1;
        writer.ssboWrites = vertex ? 1 : 2;
        auto buf = bufferWith(r, "abcd", 4);
        Bindings b;
        b.buffers = {Binding{buf.get(), 0}};
        auto cb = r.queue->commandBuffer();
        cb->setGmemBinning(true);
        cb->setGmemMinDraws(0);
        render::Options o;
        o.orderBufferWrites = true;
        CHECK(cb->draw(p, pass, wholeDraw(3), {}, {}, o));
        pass.load = pass.depthLoad = LoadAction::kLoad;
        CHECK(cb->draw(writer, pass, wholeDraw(3), b, b, o));
        CHECK(cb->draw(p, pass, wholeDraw(3), {}, {}, o));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK_EQ(cb->status(), CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().passes, 1u);
        CHECK_EQ(cb->counts().gmemPasses, 0u);
        CHECK_EQ(r.fake->stats().binnedDraws, 0u);
        CHECK_EQ(r.fake->stats().draws, 3u);
        CHECK_EQ(r.fake->stats().faults, 0u);
        CHECK_EQ(r.fake->stats().copies, 1u);
    }
}

// The same pass keeping its depth (Store) cannot be tiled: in sysmem, the samples written as it draws, and its resolve the
// 2D engine's after it -- the same picture
TEST(a_multisample_pass_in_sysmem_is_resolved_after_it) {
    Rig r;
    auto ms = msTarget(r);
    auto msd = msDepth(r);
    auto out = target(r);
    if (ms == nullptr || msd == nullptr || out == nullptr) return;
    std::memset(out->contents(), 0x11, out->bytesPerRow() * 64);
    RenderPass a = msPass(*ms, *msd, *out);
    a.depthStore = StoreAction::kStore;
    a.stencilStore = StoreAction::kStore;
    Program p = flatProgram();
    p.samples = 4;
    auto cb = r.queue->commandBuffer();
    CHECK(cb->draw(p, a, wholeDraw(3), Bindings{}, Bindings{}));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().faults, 0u);
    CHECK_EQ(cb->counts().gmemPasses, 0u);
    CHECK_EQ(r.fake->stats().copies, 1u);
    CHECK_EQ(pixelsNot(*out, 0xffbf8040u), 0u);
}

// A draw that reads the multisample target in a tile reads its bin: GMEM's layout, the bin's rows of all four samples
// (16 bytes a pixel), the samples' count kept so that its sample is fetched as in memory; the depth's and the stencil's
// bins in RB_DEPTH_BUFFER_BASE_GMEM and RB_STENCIL_BUFFER_BASE_GMEM
TEST(a_draw_in_a_multisample_tile_fetches_its_bin_and_tests_its_depth_there) {
    using namespace a6xx;
    Rig r;
    auto ms = msTarget(r);
    auto msd = msDepth(r);
    auto out = target(r);
    if (ms == nullptr || msd == nullptr || out == nullptr) return;
    RenderPass a = msPass(*ms, *msd, *out);
    a.load = LoadAction::kLoad;   // (the samples as they are: a fetch reads them)
    render::GmemPlan plan;
    std::string why;
    CHECK(render::gmemPlan(a, &plan, &why));
    const uint32_t full[4] = {0, 0, 63, 63};
    CHECK(render::gmemTiles(&plan, full));
    Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "tri_fb"};
    fb.samples = 4;
    for (uint32_t i = 0; i < kMaxTextureSlots; i++) {
        if (fb.fs.k.textures[i].fbTarget != 0) fb.fs.k.textures[i].dim = kTexDimMS;
    }
    fb.fs.perSamp = 1;
    fb.fs.sampleIdRegid = regid(1, 0);
    Draw d = wholeDraw(6);
    d.depth = DepthState{1, true};
    Encoded e(r, fb, a, d, render::Options{}, Bindings{}, Bindings{}, &plan);
    CHECK(e.ok);
    if (!e.ok) std::printf("       %s\n", e.error.c_str());
    const uint32_t* t = e.tableWords() + render::kTableFsAt / 4;
    CHECK_EQ((t[0] & A6XX_TEX_CONST_0_TILE_MODE__MASK) >> A6XX_TEX_CONST_0_TILE_MODE__SHIFT, uint32_t(TILE6_2));
    CHECK_EQ(t[0] & A6XX_TEX_CONST_0_SAMPLES__MASK, A6XX_TEX_CONST_0_SAMPLES(MSAA_FOUR));
    CHECK_EQ(t[2], A6XX_TEX_CONST_2_TYPE(A6XX_TEX_2D) | A6XX_TEX_CONST_2_PITCH(plan.binW * 16));
    CHECK_EQ(t[4], plan.base[0]);
    CHECK_EQ(e.reg(REG_A6XX_RB_DEPTH_BUFFER_INFO + 5), plan.depthBase);
    CHECK_EQ(e.reg(REG_A6XX_RB_STENCIL_INFO + 5), plan.stencilBase);
    // and through the command buffer, on the model: the fetch's descriptor and the bins judged in every tile
    auto cb = r.queue->commandBuffer();
    CHECK(cb->draw(fb, a, d, Bindings{}, Bindings{}));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    CHECK_EQ(r.fake->stats().faults, 0u);
    CHECK_EQ(cb->counts().gmemPasses, 1u);
    CHECK_EQ(r.fake->stats().tileLoads, cb->counts().tiles);
}

// A GPU-only multisample target resolved and not stored by a pass in tiles is undefined after it (Metal's contract):
// the next frame's pass, which loads it (Maps' main pass: Load, then MultisampleResolve), loads nothing -- 23 MB of
// samples a frame. Memory a processor may write (not GPU-only) is loaded as asked; and any write in between (a Clear of
// it in a pass of its own) makes it defined again, loaded again.
TEST(a_load_of_what_a_pass_in_tiles_left_undefined_loads_nothing) {
    for (int gpuOnly = 0; gpuOnly < 2; gpuOnly++) {
        Rig r;
        auto ms = msTarget(r);
        auto msd = msDepth(r);
        auto out = target(r);
        if (ms == nullptr || msd == nullptr || out == nullptr) return;
        ms->buffer()->setGpuOnly(gpuOnly != 0);
        Program p = flatProgram();
        p.samples = 4;
        auto frame = [&](LoadAction load) {
            RenderPass a = msPass(*ms, *msd, *out);
            a.load = load;
            auto cb = r.queue->commandBuffer();
            CHECK(cb->draw(p, a, wholeDraw(3), Bindings{}, Bindings{}));
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            return cb->counts().tiles;
        };
        frame(LoadAction::kClear);
        CHECK_EQ(ms->buffer()->discarded(), gpuOnly != 0);
        uint32_t before = r.fake->stats().tileLoads;
        const uint32_t tiles = frame(LoadAction::kLoad);
        CHECK_EQ(r.fake->stats().tileLoads - before, gpuOnly ? 0u : tiles);
        // a Clear of its own in between: defined, loaded
        RenderPass c;
        c.color0 = ms.get();
        c.load = LoadAction::kClear;
        auto cb = r.queue->commandBuffer();
        CHECK(cb->clear(c));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(!ms->buffer()->discarded());
        before = r.fake->stats().tileLoads;
        frame(LoadAction::kLoad);
        CHECK_EQ(r.fake->stats().tileLoads - before, tiles);
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

TEST(apple3_buffer_barrier_occurs_only_between_requested_stages) {
    for (bool vertex : {true, false}) for (bool trial : {false, true}) {
        Rig r;
        auto t = target(r);
        auto buf = bufferWith(r, "abcd", 4);
        Bindings b, empty;
        b.buffers = {Binding{buf.get(), 0}};
        RenderPass pass;
        pass.color0 = t.get();
        auto p = flatProgram();
        auto& stage = vertex ? p.vs : p.fs;
        stage.k.numSsbos = stage.k.numIbos = 1;
        p.ssboWrites = vertex ? 1 : 2;
        auto cb = r.queue->commandBuffer();
        render::Options o;
        o.orderBufferWrites = trial;
        o.gmem = false;
        auto draw = [&] {
            CHECK(cb->draw(p, pass, wholeDraw(3), vertex ? b : empty, vertex ? empty : b, o));
            pass.load = LoadAction::kLoad;
        };
        cb->renderBufferBarrier(3, 3);
        CHECK_EQ(cb->streamWords(), 0u);
        for (unsigned n = 0; n < 2; ++n) {
            draw();
            draw();
            const size_t end = cb->streamWords();
            cb->renderBufferBarrier(vertex ? 2 : 1, 3);
            cb->renderBufferBarrier(3, 0);
            CHECK_EQ(cb->streamWords(), end);
            cb->renderBufferBarrier(vertex ? 1 : 2, vertex ? 2 : 1);
            const size_t after = end + (trial ? 14 : 0);
            CHECK_EQ(cb->streamWords(), after);
            cb->renderBufferBarrier(3, 3);
            CHECK_EQ(cb->streamWords(), after);
        }
        draw();
        const size_t last = cb->streamWords();
        cb->endRenderEncoder();
        CHECK_EQ(cb->streamWords() > last, trial);
        cb->commit();
        cb->waitUntilCompleted();
        CHECK_EQ(cb->status(), CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().passes, 1u);
        CHECK_EQ(r.fake->stats().draws, 5u);
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

// The large case is the layout in metal.mem.room. Exercise the very same
// 16-row remainder with small allocations, including nonzero poison and clear.
TEST(ms_stencil_whole_clear_respects_the_last_half_tile) {
    TextureDesc d;
    d.format = PixelFormat::kDepth32FloatStencil8;
    d.type = TextureType::k2DMultisample;
    d.samples = 4;
    d.width = 1125;
    d.height = 2436;
    d.usage = kTextureUsageRenderTarget;
    d.msStencilLinear = true;
    std::string why;
    const FormatInfo* info = nullptr;
    uint64_t pitch = 0, bytes = 0;
    CHECK(Texture::plan(d, &info, &pitch, &bytes, &why));
    CHECK_EQ(pitch, 18432u);
    CHECK_EQ(bytes, 2448ull * (18432 + 4608));
    CHECK(2464ull * 4608 > bytes - 2448ull * pitch);
    for (unsigned samples : {2u, 4u}) for (unsigned height : {33u, 64u}) {
        Rig r;
        d.samples = samples;
        d.width = 1024 / samples - 5;
        d.height = height;
        auto t = Texture::make(*r.gpu, d, &why);
        CHECK(t != nullptr);
        if (!t) continue;
        CHECK_EQ(t->stencilPitch(), 1024u);
        CHECK_EQ(t->stencilPlaneBytes(), height == 33 ? 49152u : 65536u);
        auto* data = static_cast<uint8_t*>(t->buffer()->contents());
        auto* plane = data + t->stencilOffset();
        std::memset(data, 0xcc, t->buffer()->length());
        RenderPass p;
        p.depth = p.stencil = t.get();
        p.depthLoad = samples == 4 ? LoadAction::kClear : LoadAction::kLoad;
        p.clearDepth = 0.5;
        p.depthStore = StoreAction::kDontCare;
        p.stencilLoad = LoadAction::kClear;
        p.stencilStore = samples == 4 ? StoreAction::kDontCare : StoreAction::kStore;
        p.clearStencil = samples == 2 ? 0 : 0x5a;
        auto cb = r.queue->commandBuffer();
        CHECK(cb->clear(p));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK_EQ(cb->status(), CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().faults, 0u);
        CHECK_EQ(r.fake->stats().tiledFills, unsigned(height == 64) + unsigned(samples == 4));
        CHECK(std::all_of(data, plane, [](uint8_t v) { return v == 0xcc; }));
        if (height == 33) CHECK(std::all_of(plane, plane + t->stencilPlaneBytes(),
            [&](uint8_t v) { return v == (p.clearStencil & 255); }));
    }
}

TEST(xr_2d_clear_preserves_extended_components_in_public_byte_order) {
    for (unsigned fmt : {552u,553u,554u,555u}) {
        Rig r;
        TextureDesc d;
        d.format = PixelFormat(fmt);
        d.width = 3;
        d.height = 2;
        d.usage = kTextureUsageRenderTarget | kTextureUsageRead;
        d.xrConvert = true;
        std::string why;
        auto t = Texture::make(*r.gpu,d,&why);
        CHECK(t != nullptr);
        if (!t) continue;
        RenderPass p;
        p.color0 = t.get();
        p.load = LoadAction::kClear;
        p.store = StoreAction::kStore;
        p.clearColor[0] = 1.125;
        p.clearColor[1] = 0.5;
        p.clearColor[2] = -0.25;
        p.clearColor[3] = 1.25;
        auto cb = r.queue->commandBuffer();
        CHECK(cb->clear(p));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK_EQ(cb->status(), CommandBuffer::kCompleted);
        const unsigned bpp = fmt < 554 ? 8 : 4;
        uint8_t pixels[2][32] = {};
        CHECK(t->read(0,0,0,3,2,pixels,32,&why));
        const uint64_t b = fmt & 1 ? 110 : 256, g = fmt & 1 ? 759 : 639, red = fmt & 1 ? 921 : 958;
        const uint64_t want = bpp == 8 ? (b<<6 | g<<22 | red<<38 | 894ull<<54) : (b | g<<10 | red<<20);
        for (unsigned y=0;y<2;++y) for (unsigned x=0;x<3;++x) {
            uint64_t v=0;
            std::memcpy(&v,pixels[y]+x*bpp,bpp);
            CHECK_EQ(v,want);
        }
        CHECK_EQ(r.fake->stats().faults,0u);
    }
}

TEST(xr_round_clear_reaches_the_gpu_plane_before_any_cpu_conversion) {
    Rig r;
    for (unsigned fmt : {552u, 553u, 554u, 555u}) {
        for (bool enabled : {false, true}) {
            TextureDesc d;
            d.format = PixelFormat(fmt);
            d.width = 3;
            d.height = 2;
            d.usage = kTextureUsageRenderTarget | kTextureUsageRead;
            d.xrConvert = true;
            d.xrRound = enabled;
            std::string why;
            auto t = Texture::make(*r.gpu, d, &why);
            CHECK(t != nullptr);
            if (!t) continue;
            RenderPass p;
            p.color0 = t.get();
            p.load = LoadAction::kClear;
            p.store = StoreAction::kStore;
            p.clearColor[0] = 0.00002;
            p.clearColor[1] = 2;
            p.clearColor[2] = -2;
            p.clearColor[3] = 1.25;
            auto cb = r.queue->commandBuffer();
            CHECK(cb->clear(p));
            cb->commit();
            cb->waitUntilCompleted();
            CHECK_EQ(cb->status(), CommandBuffer::kCompleted);
            _Float16 pixel[4];
            memcpy(pixel, t->contents(), sizeof(pixel));
            CHECK((float(pixel[0]) == 0) == enabled);
            CHECK((float(pixel[1]) < 2) == enabled);
            CHECK((float(pixel[2]) > -2) == enabled);
            if (enabled) CHECK(float(pixel[3]) == 1);
        }
    }
}

TEST(fetch_blend_counts_only_the_draws_using_a_companion) {
    for (bool gmem : {false, true}) {
        Rig r;
        auto t = target(r);
        RenderPass pass;
        CHECK(!fetch_policy::matches(pass, PixelFormat::kRGBA8Unorm));
        pass.color0 = t.get();
        CHECK(fetch_policy::matches(pass, PixelFormat::kRGBA8Unorm));
        CHECK(!fetch_policy::matches(pass, PixelFormat::kBGRA8Unorm));
        pass.more[6].texture = t.get();
        CHECK(!fetch_policy::matches(pass, PixelFormat::kRGBA8Unorm));
        pass.more[6].texture = nullptr;
        auto cb = r.queue->commandBuffer();
        cb->enablePassLog(0, 0);
        cb->setFetchLog(true);
        cb->setGmem(gmem);
        for (unsigned kind : {0u, 1u, 2u}) {
            Program p = flatProgram();
            p.fetchRewrite = kind;
            p.blend = fetch_policy::blend(kind);
            CHECK(cb->draw(p, pass, wholeDraw(), Bindings{}, Bindings{}));
        }
        cb->commit();
        cb->waitUntilCompleted();
        CHECK_EQ(cb->status(), CommandBuffer::kCompleted);
        std::string log;
        cb->logPasses(0, 0, [](const char* s, void* line) {
            *static_cast<std::string*>(line) += s;
            return 1;
        }, &log);
        CHECK(log.find("draws=3 fetch=0 converted=2 over=1") != std::string::npos);
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

TEST(frame_map_keeps_a_slow_swipe_even_without_a_large_draw_count) {
    using Cost = CommandBuffer::SubmitCost;
    CHECK_EQ(Cost::frameGroup(0, 160000), 0u);
    CHECK_EQ(Cost::frameGroup(0, 160001), 16u);
    CHECK_EQ(Cost::frameGroup(8 | 2, 160001), 10u);
    CHECK_EQ(Cost::frameGroup(4, 1), 4u);
}

TEST(paired_frame_map_preserves_slow_jobs_on_the_same_route) {
    using C = CommandBuffer::SubmitCost;
    CHECK_EQ(C::frameGroup(2, 143999, 1), 2u);
    CHECK_EQ(C::frameGroup(2, 144000, 1), 34u);
    CHECK_EQ(C::frameGroup(2, 160000, 1), 34u);
    CHECK_EQ(C::frameGroup(2, 160001, 1), 66u);
    CHECK_EQ(C::frameGroup(2, 239999, 1), 66u);
    CHECK_EQ(C::frameGroup(2, 240000, 1), 130u);
    CHECK_EQ(C::frameGroup(2, 288000, 1), 258u);
    CHECK_EQ(C::frameGroup(2, 288000, 2), 258u << 9);
    CHECK_EQ(C::frameGroup(2, 288000, 3), 0u);
    const unsigned early = C::frameGroup(2, 999, 1);
    const unsigned steady = C::frameGroup(2, 156000, 1);
    const unsigned late = C::frameGroup(2, 320000, 2);
    CHECK((steady & ~early) && !(late & (early | steady)));
    CHECK_EQ(C::frameGroup(0, 144000, 0), 0u);
}

// Mirror probe 9u's full-screen tri_fb_fs (g,b,r,1) in the host command model.
// This checks the submitted scissors, bin pitches, loads and stores, including
// row padding. It does not execute an A650 shader or infer a real scene's alpha.
TEST(native_compositor_after_two_light_draws_preserves_every_bgra_byte) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    constexpr uint32_t W = 1080, H = 2400;
    const Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "test_downsample_blur"};
    std::vector<uint8_t> reference;
    for (unsigned mode : {0u, 1u, 2u}) {
        Rig r;
        auto t = target(r, W, H, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        RenderPass pass;
        pass.color0 = t.get();
        pass.load = LoadAction::kLoad;
        pass.store = StoreAction::kStore;
        const auto bytes = H * t->bytesPerRow();
        auto* pixels = static_cast<uint8_t*>(t->contents());
        CHECK(pixels && bytes <= t->buffer()->length());
        if (!pixels || bytes > t->buffer()->length()) return;
        auto prev = r.queue->commandBuffer();
        prev->setGmemMinDraws(32);
        for (unsigned i=0; i<2; ++i) CHECK(prev->draw(flatProgram(), pass, wholeDraw(6, W, H), {}, {}));
        prev->commit();
        prev->waitUntilCompleted();
        CHECK(prev->status() == CommandBuffer::kCompleted);
        for (size_t i=0; i<bytes; ++i) pixels[i] = uint8_t(i * 37 + i / 953);
        std::vector<uint8_t> expected(pixels, pixels + bytes);
        r.fake->setTestShadeRow([](uint8_t* row, uint32_t count, bool bgra) {
            for (; count; --count, row += 4) {
                const unsigned r = bgra ? 2 : 0, b = 2 - r;
                const uint8_t red = row[r];
                row[r] = row[1]; row[1] = row[b]; row[b] = red; row[3] = 255;
            }
        });
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(32);
        cb->setGmemTuned(true);
        cb->setGmemOff(0x04000280u);
        cb->enableSubmitCost(mode);
        cb->setProfile(true);
        cb->setGmemNative(mode == 2);
        cb->setGmemHeavy(mode == 1);
        cb->setGmemBinning(true);
        for (unsigned i = 0; i < 113; ++i) {
            Draw d = wholeDraw(6, W, H);
            // One full layer, overlapping icon-sized rectangles and the bottom right pixel.
            auto s = i ? Scissor{(i * 67) % 913, (i * 43) % 2221, 167, 179} : Scissor{0, 0, W, H};
            if (i == 112) s = {W - 1, H - 1, 1, 1};
            d.scissor = s;
            CHECK(cb->draw(fb, pass, d, {}, {}));
            for (unsigned y=s.y; y<s.y+s.height; ++y)
                for (unsigned x=s.x; x<s.x+s.width; ++x) {
                    auto* p = &expected[y * t->bytesPerRow() + x * 4];
                    std::swap(p[0], p[2]); std::swap(p[1], p[2]);
                    p[3] = 255;
                }
        }
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().gmemPasses, mode == 2 ? 1u : 0u);
        CHECK_EQ(cb->counts().binnedPasses, mode == 2 ? 1u : 0u);
        CHECK_EQ(cb->counts().draws, 113u);
        CHECK_EQ(r.fake->stats().faults, 0u);
        if (mode == 2) {
            CHECK(cb->counts().tiles > 1);
            CHECK_EQ(r.fake->stats().tileLoads, cb->counts().tiles);
            CHECK_EQ(r.fake->stats().tileStores, cb->counts().tiles);
        }
        CHECK(std::memcmp(expected.data(), pixels, bytes) == 0);
        static std::vector<std::string> trace;
        trace.clear();
        auto emit = [](const char* l) { trace.emplace_back(l); };
        // A second-window completion must survive the first window's
        // entire allowance having been spent, even on the same route.
        const unsigned prior = mode == 2 ? 0x1ffu : 0;
        std::atomic<unsigned> seen{prior};
        CHECK(cb->logFrameMap(emit, seen));
        CHECK(!cb->logFrameMap(emit, seen));
        CHECK_EQ((seen.load() & ~prior) & (mode == 2 ? 31u << 9 : 31u), mode == 2 ? 4u << 9 : 1u);
        if (!mode) CHECK_EQ(seen.load(), 1u);
        CHECK_EQ(seen.load() & prior, prior);
        CHECK_EQ(trace.size(), 1u);
        if (trace.size() == 1) {
            CHECK(trace[0].find("p=0/1 k=0 1080x2400 fmt=80 s=1 d=113 f=113") != std::string::npos);
            CHECK(trace[0].find(mode == 2 ? "gm=1/1 px=2611200" : "gm=0/0 px=0") != std::string::npos);
            CHECK(trace[0].find(mode == 2 ? "route=G" : "route=H") != std::string::npos);
            CHECK(trace[0].find("fx=113/113/0") != std::string::npos);
            CHECK(trace[0].find(mode == 2 ? "changed=1" : "changed=0") != std::string::npos);
        }
        if (!mode) reference.assign(pixels, pixels + bytes);
        else CHECK(std::memcmp(reference.data(), pixels, bytes) == 0);
    }
}

// Read three targets through shuffled slots. Only the primary has a colour
// output. The model checks all fetch pitches against the actual bin and the
// row effect checks the primary's load, clipping, overlap, store and padding.
TEST(native_grid_rewrites_every_fetch_pitch_after_sharing_and_preserves_pixels) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    constexpr uint32_t W = 1080, H = 2400;
    for (unsigned mode = 0; mode < 6; ++mode) {
        Rig r;
        auto make = [&](PixelFormat f) { return target(r, W, H, kTextureUsageRenderTarget | kTextureUsageRead, f); };
        auto a = make(PixelFormat::kBGRA8Unorm), b = make(PixelFormat::kRGBA16Float), c = make(PixelFormat::kR32Float);
        RenderPass pass;
        pass.color0 = a.get();
        pass.load = LoadAction::kLoad;
        pass.store = StoreAction::kStore;
        pass.more[0].texture = b.get();
        pass.more[1].texture = c.get();
        pass.more[0].load = pass.more[1].load = LoadAction::kDontCare;
        pass.more[0].store = pass.more[1].store = StoreAction::kDontCare;
        Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "grid_fetch"};
        if (mode != 3) {
            const unsigned attachments[] = {2, 3, 1};
            fb.fs.k.numTextureSlots = fb.fs.k.numSamp = 3;
            for (unsigned i = 0; i < 3; ++i) {
                fb.fs.k.textures[i] = fb.fs.k.textures[0];
                fb.fs.k.textures[i].fbTarget = attachments[i];
            }
        }
        const auto bytes = a->bytesPerRow() * H;
        auto* pixels = static_cast<uint8_t*>(a->contents());
        CHECK(pixels && bytes <= a->buffer()->length());
        if (!pixels || bytes > a->buffer()->length()) return;
        for (size_t i=0; i<bytes; ++i) pixels[i] = uint8_t(i * 37 + i / 953);
        std::vector<uint8_t> expected(pixels, pixels + bytes);
        r.fake->setTestShadeRow([](uint8_t* row, uint32_t count, bool bgra) {
            for (; count; --count, row += 4) {
                const unsigned r = bgra ? 2 : 0, b = 2 - r;
                const uint8_t red = row[r];
                row[r] = row[1]; row[1] = row[b]; row[b] = red; row[3] = 255;
            }
        });
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(32);
        cb->setGmemOff(0x04000280u);
        cb->setGmemGrid(mode != 0);
        cb->setGmemBinning(mode != 2);
        const unsigned draws = mode == 4 ? 59 : 113;
        for (unsigned i = 0; i < draws; ++i) {
            Draw d = wholeDraw(6,W,H);
            Scissor s = i ? Scissor{(i * 67) % 913,(i * 43) % 2221,167,179} : Scissor{0,0,W,H};
            if (i == 1) s = {W-1,H-1,1,1};
            if (mode == 5) s = {1,0,W-1,240};
            d.scissor = s;
            CHECK(cb->draw(fb,pass,d,{},{}));
            for (unsigned y=s.y; y<s.y+s.height; ++y)
                for (unsigned x=s.x; x<s.x+s.width; ++x) {
                    auto* p = &expected[y * a->bytesPerRow() + x * 4];
                    std::swap(p[0],p[2]); std::swap(p[1],p[2]); p[3]=255;
                }
        }
        CHECK_EQ(cb->gridChanges(), 0u);
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto stats = r.fake->stats();
        CHECK_EQ(stats.faults, 0u);
        if (stats.faults) std::printf("model %u: %s\n", mode, stats.lastFault.c_str());
        CHECK_EQ(cb->counts().gmemPasses, 1u);
        CHECK_EQ(cb->counts().draws, draws);
        const bool changed = mode == 1 || mode == 2;
        CHECK_EQ(cb->gridChanges(), changed ? 1u : 0u);
        CHECK_EQ(cb->counts().tiles, changed ? 40u : mode == 3 ? 10u : mode == 5 ? 6u : 44u);
        CHECK_EQ(stats.tileLoads, cb->counts().tiles);
        CHECK_EQ(stats.tileStores, cb->counts().tiles);
        CHECK(std::memcmp(expected.data(),pixels,bytes)==0);
    }
}

// A 113/86 mix has both real fetch tables and shared non-fetch tables.
// Crossing below half fetches must leave the strip plan and all tables intact.
TEST(native_grid_requires_a_fetch_majority_and_preserves_the_thirty_tile_route) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (unsigned mode = 0; mode < 3; ++mode) {
        Rig r;
        auto make = [&](PixelFormat f) { return target(r, 1080, 2400, kTextureUsageRenderTarget | kTextureUsageRead, f); };
        auto a = make(PixelFormat::kBGRA8Unorm), b = make(PixelFormat::kRGBA16Float), c = make(PixelFormat::kR32Float);
        RenderPass pass;
        pass.color0 = a.get();
        pass.more[0].texture = b.get();
        if (mode != 2) pass.more[1].texture = c.get();
        const Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "grid_mixed"};
        const Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "grid_pair"};
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(32);
        cb->setGmemGrid(true);
        cb->setGmemOff(0x04000280u);
        cb->setGmemBinning(true);
        for (unsigned i = 0; i < 113; ++i)
            CHECK(cb->draw(i < (mode == 1 ? 56u : 86u) ? fb : mrt, pass, wholeDraw(6,1080,2400), {}, {}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->gridChanges(), mode == 0 ? 1u : 0u);
        CHECK_EQ(cb->counts().tiles, mode == 0 ? 40u : mode == 1 ? 44u : 30u);
        CHECK_EQ(cb->counts().binnedPasses, 1u);
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

// Optional binary capture across all matching cases, for comparing revisions.
static FILE* nativeCapture() {
    const char* path = std::getenv("ARCTURUS_NATIVE_CAPTURE");
    if (!path || !*path) return nullptr;
    static std::unique_ptr<FILE, int (*)(FILE*)> file(std::fopen(path, "wb"), std::fclose);
    CHECK(file != nullptr);
    return file.get();
}

// Keep the ordering and the scissor of all visible draws, even when
// the visibility stream skips the first fetch following an image.
TEST(order_default_scroll_uses_one_raster_mode_for_every_visible_draw) {
    using namespace a6xx;
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    constexpr uint32_t W = 1080, H = 2400;
    for (unsigned mode = 0; mode < 3; ++mode) {
        Rig r(nativeCapture());
        auto make = [&](PixelFormat f) { return target(r,W,H,kTextureUsageRenderTarget | kTextureUsageRead,f); };
        auto a = make(PixelFormat::kBGRA8Unorm), b = make(PixelFormat::kRGBA16Float);
        RenderPass pass;
        pass.color0 = a.get();
        pass.load = LoadAction::kLoad;
        pass.store = StoreAction::kStore;
        pass.more[0].texture = b.get();
        pass.more[0].load = LoadAction::kDontCare;
        pass.more[0].store = StoreAction::kDontCare;
        Program fb{kernels::tri_flat_vs_air,kernels::tri_fb_fs_air,Linkage{},"scroll_fetch"};
        fb.fs.k.numTextureSlots = fb.fs.k.numSamp = 2;
        fb.fs.k.textures[1] = fb.fs.k.textures[0];
        fb.fs.k.textures[0].fbTarget = 2;
        fb.fs.k.textures[1].fbTarget = 1;
        const auto plain = texProgram();
        auto source = target(r,416,61,kTextureUsageRead,PixelFormat::kBGRA8Unorm);
        Sampler sampler = nearestClamp();
        Bindings fs;
        fs.textures = {source.get()};
        fs.samplers = {&sampler};
        const auto bytes = a->bytesPerRow() * H;
        auto* pixels = static_cast<uint8_t*>(a->contents());
        CHECK(pixels && bytes <= a->buffer()->length());
        if (!pixels || bytes > a->buffer()->length()) return;
        for (size_t i=0; i<bytes; ++i) pixels[i] = uint8_t(i*13 + i/91);
        std::vector<uint8_t> expected(pixels, pixels + bytes);
        r.fake->setTestShadeRow([](uint8_t* row, uint32_t count, bool) {
            for (; count; --count, row+=4) row[1] += 7;
        }, true, true);
        r.fake->setVscVisible(~0u);
        if (mode == 2) r.fake->setSkipInTiles((1u << 4) | (1u << 24));
        auto cb = r.queue->commandBuffer();
        cb->setGmemOff(0x04000280u);
        cb->setGmemMinDraws(32);
        cb->setGmemBinning(mode != 0);
        cb->enableSubmitCost(1);
        cb->setProfile(true);
        for (unsigned i=0; i<88; ++i) {
            Draw d = wholeDraw(6,W,H);
        const auto clip = i ? Scissor{i < 8 ? 1u : i < 17 ? 440u : 88u, 153, 433, 126} : Scissor{0, 0, W, H};
        if (i) d.scissor = clip;
            const bool read = i < 4 || (i >= 24 && (i-24)%7 == 0);
            CHECK(cb->draw(read ? fb : plain,pass,d,{},read ? Bindings{} : fs));
        if (mode == 2 && (i % 32 == 4 || i % 32 == 24)) continue;
        for (unsigned y = clip.y; y < clip.y + clip.height; ++y)
            for (unsigned x = clip.x; x < clip.x + clip.width; ++x)
                expected[y * a->bytesPerRow() + x * 4 + 1] += 7;
        }
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().tiles,30u);
        CHECK_EQ(cb->counts().draws,88u);
        CHECK_EQ(cb->counts().binnedPasses,mode ? 1u : 0u);
        CHECK_EQ(r.fake->stats().faults,0u);
        const auto& m = cb->submitCost()->passes[0];
        CHECK_EQ(m.tileLoad,1u);
        CHECK_EQ(m.tileStore,1u);
        CHECK(std::memcmp(expected.data(), pixels, bytes) == 0);
        // The first scroll pass has its own frame-map sample.
        std::atomic<unsigned> window{(1u << 30) - 1};
        CHECK(cb->logFrameMap([](const char*) {}, window));
        CHECK(!cb->logFrameMap([](const char*) {}, window));
        auto seen = r.fake->drawsSeen();
        // Mask repeats per 32 draws. Skip 4,24,36,56,68.
        CHECK_EQ(seen.size(),30u*(mode == 2 ? 83u : 88u));
        const auto order = A6XX_GRAS_SC_CNTL_CCUSINGLECACHELINESIZE(2) |
            A6XX_GRAS_SC_CNTL_SINGLE_PRIM_MODE(FLUSH_PER_OVERLAP);
        for (const auto& draw : seen)
            CHECK_EQ(draw.regs.at(REG_A6XX_GRAS_SC_CNTL), order);
    }
}

// A native single-sample screen with 4- and 8-byte attachments. The tile
// count alone cannot verify this layout: both alternatives have 30 bins.
TEST(scroll_bins_update_both_pitches_and_preserve_all_rows) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    constexpr uint32_t W = 1080, H = 2400;
    for (unsigned mode = 0; mode < 6; ++mode) {
        Rig r;
        auto make = [&](PixelFormat f) { return target(r, W, H, kTextureUsageRenderTarget | kTextureUsageRead, f); };
        auto a = make(PixelFormat::kBGRA8Unorm), b = make(PixelFormat::kRGBA16Float);
        RenderPass pass;
        pass.color0 = a.get();
        pass.load = LoadAction::kLoad;
        pass.store = StoreAction::kStore;
        pass.more[0].texture = b.get();
        pass.more[0].load = LoadAction::kDontCare;
        pass.more[0].store = StoreAction::kDontCare;
        Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "scroll_fetch"};
        fb.fs.k.numTextureSlots = fb.fs.k.numSamp = 2;
        fb.fs.k.textures[1] = fb.fs.k.textures[0];
        fb.fs.k.textures[0].fbTarget = 2;
        fb.fs.k.textures[1].fbTarget = 1;
        const auto bytes = a->bytesPerRow() * H;
        auto* pixels = static_cast<uint8_t*>(a->contents());
        CHECK(pixels && bytes <= a->buffer()->length());
        if (!pixels || bytes > a->buffer()->length()) return;
        for (size_t i=0; i<bytes; ++i) pixels[i] = uint8_t(i * 47 + i / 799);
        std::vector<uint8_t> expected(pixels,pixels+bytes);
        // GMEM is RGBA. The reference below works directly on the stored BGRA bytes.
        r.fake->setTestShadeRow([](uint8_t* row, uint32_t count, bool bgra) {
            for (; count; --count, row += 4) {
                ++row[bgra ? 0 : 2]; row[1] ^= 91; row[bgra ? 2 : 0] += 7; row[3] = 255;
            }
        });
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(32);
        cb->setGmemOff(0x04000280u);
        cb->setGmemScroll(mode != 0);
        cb->setGmemBinning(mode != 2);
        const unsigned draws = mode == 4 ? 59 : 90;
        for (unsigned i = 0; i < draws; ++i) {
            Draw d = wholeDraw(6,W,H);
            Scissor s{(i * 71)%340,0,17,H};
            if (!i) s = {0,0,W,H};
            if (i == 1) s = {W-1,H-1,1,1};
            if (i == 2) s = {380,158,402,100};
            if (mode == 3 && i) s = {0,0,W,11};
            if (mode == 5) s = {0,0,170,180};
            d.scissor = s;
            CHECK(cb->draw(fb,pass,d,{},{}));
            for (unsigned y=s.y; y<s.y+s.height; ++y)
                for (unsigned x=s.x; x<s.x+s.width; ++x) {
                    auto* p = &expected[y * a->bytesPerRow() + x * 4];
                    ++p[0]; p[1] ^= 91; p[2] += 7; p[3]=255;
                }
        }
        CHECK_EQ(cb->scrollStats().changed, 0u);
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto stats = r.fake->stats();
        CHECK_EQ(stats.faults, 0u);
        CHECK_EQ(cb->counts().gmemPasses, 1u);
        CHECK_EQ(cb->counts().tiles, mode == 5 ? 2u : 30u);
        CHECK_EQ(cb->counts().draws, draws);
        CHECK_EQ(cb->gridChanges(), 0u);
        const auto shape = cb->scrollStats();
        const bool changed = mode == 1 || mode == 2;
        CHECK_EQ(shape.changed, changed ? 1u : 0u);
        CHECK_EQ(shape.rejected, mode == 3 ? 1u : 0u);
        CHECK_EQ(shape.strips, changed ? 30u+1+4+87*15 : 0u);
        CHECK_EQ(shape.compact, changed ? 30u+1+6+87*10 : 0u);
        CHECK_EQ(stats.tileLoads, cb->counts().tiles);
        CHECK_EQ(stats.tileStores, cb->counts().tiles);
        CHECK(std::memcmp(expected.data(),pixels,bytes)==0);
    }
}

TEST(scroll_bins_keep_the_original_count_on_ties_and_do_not_rewrite_other_plans) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (unsigned mode = 0; mode < 5; ++mode) {
        Rig r;
        auto make = [&](PixelFormat f) { return target(r,1080,2400,kTextureUsageRenderTarget | kTextureUsageRead,f); };
        auto a = make(PixelFormat::kBGRA8Unorm), b = make(PixelFormat::kRGBA16Float), c = make(PixelFormat::kR32Float);
        RenderPass pass;
        pass.color0 = a.get();
        pass.more[0].texture = b.get();
        if (mode == 2) pass.more[1].texture = c.get();
        const Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "scroll"};
        const Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "scroll_pair"};
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(32);
        cb->setGmemOff(0x04000280u);
        cb->setGmemBinning(true);
        cb->setGmemScroll(true);
        cb->setGmemGrid(mode == 3);
        for (unsigned i = 0; i < 88; ++i)
            CHECK(cb->draw(i < (mode == 1 ? 0u : mode == 4 ? 88u : 35u) ? fb : mrt,pass,wholeDraw(6,1080,2400),{},{}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->gridChanges(), 0u);
        CHECK_EQ(cb->scrollStats().changed, mode < 2 ? 1u : 0u);
        CHECK_EQ(cb->scrollStats().strips, cb->scrollStats().compact);
        CHECK_EQ(cb->counts().tiles, mode == 2 ? 44u : mode == 4 ? 10u : 30u);
        CHECK_EQ(cb->counts().binnedPasses, 1u);
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

// Observe the actual state of each draw after replay into each tile, including a
// tile where visibility skips the first fetch. No execution of shader code is
// implied by the byte comparison: these draws use the same host row operation.
TEST(order_default_short_pass_keeps_feedback_and_reports_sources) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    using namespace a6xx;
    constexpr uint32_t W = 1080, H = 2400;
    for (unsigned visibility = 0; visibility < 3; ++visibility) {
        Rig r(nativeCapture());
        auto a = target(r,W,H,kTextureUsageRenderTarget | kTextureUsageRead,PixelFormat::kBGRA8Unorm);
        RenderPass pass;
        pass.color0 = a.get();
        pass.load = LoadAction::kLoad;
        pass.store = StoreAction::kStore;
        const Program fb{kernels::tri_flat_vs_air,kernels::tri_fb_fs_air,Linkage{},"short_fetch"};
        const auto plain = texProgram();
        auto source = target(r,32,32,kTextureUsageRead,PixelFormat::kBGRA8Unorm);
        Sampler sampler = nearestClamp();
        Bindings fs;
        fs.textures = {source.get()};
        fs.samplers = {&sampler};
        const auto bytes = a->bytesPerRow() * H;
        auto* pixels = static_cast<uint8_t*>(a->contents());
        CHECK(pixels && bytes <= a->buffer()->length());
        if (!pixels || bytes > a->buffer()->length()) return;
        for (size_t i = 0; i < bytes; ++i) pixels[i] = uint8_t(i * 47 + i / 799);
        r.fake->setTestShadeRow([](uint8_t* row, uint32_t count, bool bgra) {
            for (; count; --count, row += 4) {
                ++row[bgra ? 0 : 2]; row[1] ^= 91; row[bgra ? 2 : 0] += 7; row[3] = 255;
            }
        });
        r.fake->setVscVisible(~0u);
        if (visibility == 2) r.fake->setSkipInTiles(1u << 2);
        auto cb = r.queue->commandBuffer();
        cb->setGmemOff(0x04000280u);
        cb->setGmemBinning(visibility != 0);
        cb->enableSubmitCost(2);
        cb->setProfile(true);
        for (unsigned i = 0; i < 8; ++i) {
            const bool fetch = i == 2 || i == 5;
            CHECK(cb->draw(fetch ? fb : plain, pass, wholeDraw(6,W,H), {}, fetch ? Bindings{} : fs));
        }
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().tiles, 10u);
        CHECK_EQ(cb->counts().binnedPasses, visibility ? 1u : 0u);
        CHECK_EQ(r.fake->stats().faults, 0u);
        const auto& m = cb->submitCost()->passes[0];
        CHECK_EQ(m.fetch, 0x24u);
        CHECK_EQ(m.sampledFS, 0xdbu);
        CHECK_EQ(m.firstDraws, 0xdbu);
        CHECK_EQ(m.otherDraws, 0u);
        CHECK_EQ(m.firstW, 32u);
        CHECK_EQ(m.firstH, 32u);
        auto alias = *cb->submitCost();
        CHECK_EQ(alias.firstSample(1), 0u);
        alias.passes[1] = m;
        CHECK_EQ(alias.firstSample(1), 1u);
        ++alias.passes[1].firstOffset;
        CHECK_EQ(alias.firstSample(1), 2u);
        CHECK_EQ(m.fullClip, 0xffu);
        auto seen = r.fake->drawsSeen();
        CHECK_EQ(seen.size(), visibility == 2 ? 70u : 80u);
        for (size_t j = 0; j < seen.size(); ++j) {
            auto& item = seen[j];
            const auto sc = item.regs[REG_A6XX_GRAS_SC_CNTL];
            CHECK_EQ((sc & A6XX_GRAS_SC_CNTL_SINGLE_PRIM_MODE__MASK) >> A6XX_GRAS_SC_CNTL_SINGLE_PRIM_MODE__SHIFT,
                     uint32_t(FLUSH_PER_OVERLAP));
        }
        const unsigned count = visibility == 2 ? 7 : 8;
        size_t bad = 0;
        for (unsigned y = 0; y < H; ++y) {
            for (unsigned x = 0; x < a->bytesPerRow(); ++x) {
                const auto pos = y * a->bytesPerRow() + x;
                uint8_t want = uint8_t(pos * 47 + pos / 799);
                if (x < W * 4) {
                    if (x % 4 == 0) want += count;
                    if (x % 4 == 1 && count % 2) want ^= 91;
                    if (x % 4 == 2) want += count * 7;
                    if (x % 4 == 3) want = 255;
                }
                bad += pixels[pos] != want;
            }
        }
        CHECK_EQ(bad, size_t(0));
    }
}

// An earlier sysmem occurrence must not consume the only opportunity to
// observe the same short pass in tiles. Use the actual route after a native
// retry and exhaust every ordinary frame/time bucket before sampling.
TEST(frame_map_samples_the_first_tiled_shape_in_each_window) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    constexpr uint32_t W = 1080, H = 2400;
    const Program fetch{kernels::tri_flat_vs_air,kernels::tri_fb_fs_air,Linkage{},"short_fetch"};
    const Program flat = flatProgram();
    std::atomic<unsigned> seen{0xffffffu};
    for (unsigned window : {1u, 2u}) {
        for (unsigned n : {5u, 8u, 11u}) {
            for (bool light : {true, false}) {
                Rig r;
                auto target0 = target(r,W,H,kTextureUsageRenderTarget | kTextureUsageRead,PixelFormat::kBGRA8Unorm);
                RenderPass pass;
                pass.color0 = target0.get();
                pass.load = LoadAction::kLoad;
                pass.store = StoreAction::kStore;
                r.queue->noteDraws(render::tuneKeyOf(pass),0,light ? 1 : 90);
                auto cb = r.queue->commandBuffer();
                cb->setGmemOff(0x04000280u);
                cb->setGmemMinDraws(32);
                cb->setGmemNative(true);
                cb->enableSubmitCost(window);
                cb->setProfile(true);
                const unsigned reads = n == 5 ? 0u : n == 8 ? 0x40u : 0x10u;
                for (unsigned i = 0; i < n; ++i)
                    CHECK(cb->draw((reads >> i) & 1 ? fetch : flat,pass,wholeDraw(6,W,H),{},{}));
                cb->commit();
                cb->waitUntilCompleted();
                CHECK(cb->status() == CommandBuffer::kCompleted);
                CHECK_EQ(r.fake->stats().faults,0u);
                CHECK_EQ(cb->counts().tiles,light ? 0u : 10u);
                const auto& m = cb->submitCost()->passes[0];
                CHECK_EQ(m.fetch,reads);
                static std::vector<std::string> lines;
                lines.clear();
                auto emit = [](const char* s) { lines.emplace_back(s); };
                CHECK_EQ(cb->logFrameMap(emit,seen),!light);
                CHECK(!cb->logFrameMap(emit,seen));
                CHECK_EQ(lines.size(),light ? 0u : 2u);
                if (lines.size() >= 2) {
                    CHECK(has(lines[0],"route=G"));
                    CHECK(has(lines[1],"frP: plain "));
                    CHECK(has(lines[1],"normal=0 "));
                }
            }
        }
    }
}

// A pass with a heavy predecessor should retain all five draws in tiles.
// A light predecessor selects sysmem. Check the entire surface on both paths.
TEST(native_default_load_and_store_follow_history) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    constexpr uint32_t W = 1080, H = 2400;
    for (bool light : {false, true}) {
        Rig r(nativeCapture());
        auto a = target(r,W,H,kTextureUsageRenderTarget | kTextureUsageRead,PixelFormat::kBGRA8Unorm);
        auto aux = target(r,W,H,kTextureUsageRenderTarget | kTextureUsageRead,PixelFormat::kRGBA16Float);
        RenderPass pass;
        pass.color0 = a.get();
        pass.load = LoadAction::kLoad;
        pass.store = StoreAction::kStore;
        pass.more[0].texture = aux.get();
        pass.more[0].load = LoadAction::kDontCare;
        pass.more[0].store = StoreAction::kDontCare;
        const uint64_t key = render::tuneKeyOf(pass);
        r.queue->noteDraws(key,0,light ? 2 : 90);
        r.queue->noteTouched(key,0,1);
        r.fake->setVscVisible(~0u);
        const auto bytes = a->bytesPerRow() * H;
        auto* pixels = static_cast<uint8_t*>(a->contents());
        CHECK(pixels && bytes <= a->buffer()->length());
        if (!pixels || bytes > a->buffer()->length()) return;
        for (size_t i = 0; i < bytes; ++i) pixels[i] = uint8_t(i * 7 + i / 389);
        std::vector<uint8_t> expected(pixels,pixels+bytes);
        // Same deterministic host row operation on GMEM's RGBA and
        // memory's BGRA. This checks rows, padding and load/store routing.
        r.fake->setTestShadeRow([](uint8_t* row, uint32_t n, bool bgra) {
            for (; n; --n,row+=4) {
                row[bgra ? 0 : 2] += 37; row[1] ^= 78; row[bgra ? 2 : 0] += 3; row[3] = 255;
            }
        },true);
        auto cb = r.queue->commandBuffer();
        cb->setGmemOff(0x04000280u);
        cb->setGmemBinning(true);
        cb->setGmemMinDraws(32);
        cb->setGmemTuned(true);
        cb->enableSubmitCost(2);
        cb->setProfile(true);
        Program flat = flatProgram();
        CHECK(flat.fs.k.numWords <= 32);
        for (unsigned i = 0; i < 5; ++i) {
            Draw d = wholeDraw(6,W,H);
            Scissor s = i ? Scissor{17u*i,3u*i,300,213} : Scissor{0,0,W,H};
            if (i == 4) s = {W-1,H-1,1,1};
            d.scissor = s;
            flat.blend.enabled = (i % 2 == 1);
            flat.blend.dstRgb = flat.blend.dstAlpha = 5;
            CHECK(cb->draw(flat,pass,d,{},{}));
            for (unsigned y=s.y; y<s.y+s.height; ++y)
                for (unsigned x=s.x; x<s.x+s.width; ++x) {
                    auto* p = expected.data() + y * a->bytesPerRow() + x * 4;
                    p[0]+=37; p[1]^=78; p[2]+=3; p[3]=255;
                }
        }
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().faults, 0u);
        CHECK_EQ(cb->counts().tiles, light ? 0u : 10u);
        CHECK_EQ(cb->counts().draws, 5u);
        CHECK(!memcmp(expected.data(),pixels,bytes));
        CHECK_EQ(r.queue->lastDraws(key,0),5u);
    }
}

// Even if a secondary output is discarded, the last fragment may read it.
TEST(native_default_feedback_keeps_the_whole_tile_layout) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    constexpr unsigned W = 1080, H = 2400;
    for (bool lateRead : {false, true}) {
        Rig r(nativeCapture());
        auto make = [&](PixelFormat f) { return target(r, W, H, kTextureUsageRenderTarget | kTextureUsageRead, f); };
        auto a = make(PixelFormat::kBGRA8Unorm), b = make(PixelFormat::kRGBA16Float), c = make(PixelFormat::kR32Float);
        RenderPass pass;
        pass.color0 = a.get();
        pass.more[0].texture = b.get();
        pass.more[1].texture = c.get();
        pass.more[0].store = StoreAction::kDontCare;
        pass.more[1].store = StoreAction::kDontCare;
        pass.more[0].load = LoadAction::kDontCare;
        pass.more[1].load = LoadAction::kDontCare;
        Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "aux_primary"};
        Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "aux_pair"};
        const auto bytes = a->bytesPerRow() * H;
        auto* pixels = static_cast<uint8_t*>(a->contents());
        CHECK(pixels && bytes <= a->buffer()->length());
        if (!pixels || bytes > a->buffer()->length()) return;
        for (size_t i = 0; i < bytes; ++i) pixels[i] = uint8_t(i * 47 + i / 799);
        std::vector<uint8_t> expected(pixels, pixels + bytes);
        r.fake->setTestShadeRow([](uint8_t* row, uint32_t count, bool) {
            for (; count; --count, row += 4) row[1] += 13;
        }, true, true);
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(32);
        cb->setGmemOff(0x04000280u);
        cb->setGmemBinning(true);
        cb->enableSubmitCost(2);
        cb->setProfile(true);
        const unsigned n = 114;
        for (unsigned i = 0; i < n; ++i) {
            Draw d = wholeDraw(6, W, H);
            const Scissor s = i ? Scissor{(i*67)%913, (i*43)%2221, 167, 179} : Scissor{0,0,W,H};
            d.scissor = s;
            const bool late = lateRead && i+1 == n;
            if (late) fb.fs.k.textures[0].fbTarget = 2;
            CHECK(cb->draw((i < (n - 28) || late) ? fb : mrt, pass, d, {}, {}));
            for (unsigned y = s.y; y < s.y+s.height; ++y)
                for (unsigned x = s.x; x < s.x+s.width; ++x) expected[y*a->bytesPerRow()+x*4+1] += 13;
        }
        cb->commit();
        cb->waitUntilCompleted();
        const auto stats = r.fake->stats();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(stats.faults, 0u);
        CHECK_EQ(cb->counts().gmemPasses, 1u);
        CHECK_EQ(cb->counts().tiles, 44u);
        if (!lateRead) CHECK_EQ(stats.lastDraw.mrtCount, 2u);
        CHECK(std::memcmp(expected.data(), pixels, bytes) == 0);
    }
}

// Model the native 114/86 pass. A second colour is written three times,
// read by the fourth draw in that run and optionally fetched again later.
// The reference is linear, independent of the tile grid and its offsets.
namespace {
void pairRow(uint8_t* c0, uint8_t* c1, const uint8_t* read, uint32_t n) {
    for (unsigned x = 0; x < n; ++x) {
        const uint8_t prior = read ? read[8*x] : 13;
        if (c1) c1[8*x] = uint8_t(3 * c0[4*x+1] + 7);
        c0[4*x+1] = uint8_t(5 * c0[4*x+1] + prior);
    }
}
struct SplitRun {
    uint32_t tiles, loads, stores;
};
SplitRun splitPicture(Rig& r, bool on, bool late, bool bin, bool partial = false, bool keep = false,
                      unsigned n = 114, unsigned end = 9, bool masked = false, bool alias = false, bool rewrite = false,
                      unsigned layout30 = 0, bool again = false, bool recut = false, bool compressed = false) {
    constexpr unsigned W = 1080, H = 2400;
    auto make = [&](PixelFormat f) { return target(r, W, H, kTextureUsageRenderTarget | kTextureUsageRead, f); };
    auto a = make(PixelFormat::kBGRA8Unorm), b = make(PixelFormat::kRGBA16Float), c = make(PixelFormat::kR32Float);
    RenderPass pass;
    pass.color0 = a.get();
    pass.more[0].texture = b.get();
    pass.more[1].texture = layout30 == 1 ? nullptr : c.get();
    pass.more[0].store = keep ? StoreAction::kStore : StoreAction::kDontCare;
    pass.more[1].store = StoreAction::kDontCare;
    pass.more[0].load = keep ? LoadAction::kLoad : LoadAction::kDontCare;
    pass.more[1].load = LoadAction::kDontCare;
    auto rows = a;
    const auto sz = rows->bytesPerRow()*H;
    auto* pixels = static_cast<uint8_t*>(a->contents());
    std::memset(pixels, 0x32, sz);
    auto transfer = [&](Texture& src, Texture& dst) {
        auto cmd = r.queue->commandBuffer();
        const render::BlitRect box{0, 0, W, H};
        CHECK(cmd->blit(src, 0, box, dst, 0, box, false));
        cmd->commit();
        cmd->waitUntilCompleted();
        CHECK(cmd->status() == CommandBuffer::kCompleted);
    };
    if (compressed) {
        TextureDesc desc = a->desc();
        desc.compressed = true;
        std::string why;
        a = Texture::make(*r.gpu, desc, &why);
        if (!a && why.find("this build has none") != std::string::npos) return {~0u, 0, 0};
        CHECK(a && a->compressed());
        if (!a) return {};
        pass.color0 = a.get();
        transfer(*rows, *a);
    }
    std::memset(b->contents(), 0x28, b->bytesPerRow()*H);
    std::vector<uint8_t> ref(pixels, pixels + sz), mask(b->bytesPerRow()*H, 0x28);
    r.fake->setTestShadePair(pairRow);
    // The TQ transition was promoted out of a light eight-draw history.
    if (layout30 == 2) {
        r.queue->noteTouched(render::tuneKeyOf(pass), 0, 3);
    } else if (bin) r.queue->noteDraws(render::tuneKeyOf(pass), 0, 8);
    const auto before = r.fake->stats();
    auto cb = r.queue->commandBuffer();
    cb->setProfile(true);
    cb->enableSubmitCost(2);
    cb->setGmemSplit(on, layout30 != 0);
    cb->setCover(bin);
    cb->setGmemTuned(bin);
    cb->setGmemNative(true);
    cb->setGmemMinDraws(32);
    cb->setGmemOff(0x04000200u);
    cb->setGmemBinning(bin);
    Program plain = flatProgram();
    Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "pair_read"};
    Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "pair_write"};
    auto read = fb;
    read.fs.k.textures[0].fbTarget = 2;
    if (masked) {
        plain = mrt;
        plain.moreBlend[0].writeMask = 0;
    }
    for (unsigned i = 0; i < n; ++i) {
        // (again: c1 is read twice, a plain draw between the two: the first place to cut is the wrong one)
        const bool write = (recut && (i == 2 || i == 7)) || (i >= end - 4 && i < end - (again ? 3u : 1u)) || (rewrite && i == 56);
        const bool consume = (recut && (i == 3 || i == 10)) || i == end - 1 || (late && i == 57) || (again && i == end - 3);
        Draw d = wholeDraw(6, W, H);
        Scissor s = i < end ? (partial ? Scissor{163, 721, 327, 108} : Scissor{0,0,W,H})
                            : (i == end ? Scissor{0,0,W,H} : Scissor{(i*31)%980,(i*53)%2300,87,85});
        if (rewrite && (i == 56 || i == 57)) s = {163, 721, 327, 108};
        d.scissor = s;
        Bindings vs;
        if (alias && i + 1 == n) vs.buffers.push_back({b->buffer().get(), 0});
        // Twenty runs separated by a plain draw, 85 c0 fetches plus the early c1 read.
        bool fetch = recut ? i > 3 : i >= end && (layout30 ? (i-end >= 100 || (i-end)%5 != 1) : i < end+85);
        CHECK(cb->draw(write ? mrt : consume ? read : fetch ? fb : plain, pass, d, vs, {}));
        for (unsigned y = s.y; y < s.y + s.height; ++y) {
            auto* m = mask.data() + y * b->bytesPerRow() + 8*s.x;
            pairRow(ref.data() + y*rows->bytesPerRow() + 4*s.x, write ? m : nullptr, consume ? m : nullptr, s.width);
        }
    }
    cb->commit();
    cb->waitUntilCompleted();
    const auto& after = r.fake->stats();
    if (after.faults != before.faults) std::printf("       %s\n", after.lastFault.c_str());
    CHECK(cb->status() == CommandBuffer::kCompleted);
    CHECK_EQ(after.faults, before.faults);
    if (compressed) transfer(*a, *rows);
    CHECK(!std::memcmp(ref.data(), pixels, sz));
    if (keep) CHECK(!std::memcmp(mask.data(), b->contents(), mask.size()));
    static std::string lines;
    lines.clear();
    std::atomic<unsigned> seen{0};
    CHECK_EQ(cb->logFrameMap([](const char* line) { lines += line; }, seen), n >= 60);
    if (!on) CHECK(lines.find("frP: split") == std::string::npos);
    if (alias) CHECK(lines.find("why=binding") != std::string::npos);
    if (layout30 && on && n >= 96 && !alias && end <= 16) {
        char cut[64];
        std::snprintf(cut, sizeof(cut), "why=split last=%u cut=%u tiles=30+10", end - 1, end);
        CHECK(lines.find(late ? "why=late last=57 cut=0 tiles=30+0" : cut) != std::string::npos);
    }
    if (!layout30 && on && !late && !partial && !keep && !masked && !alias && n == 114 && end == 9) {
        if (bin) CHECK(lines.find("changed=1") != std::string::npos);
        CHECK(lines.find("last=8 cut=9 tiles=44+10 gm=1/3+1/1!") != std::string::npos);
        CHECK_EQ(cb->counts().passes, 2u);
    }
    if (!layout30 && late) CHECK(lines.find("last=57 cut=0 tiles=44+0 gm=1/1!") != std::string::npos);
    if (on && !alias && !masked && n == 114 && end == 9) {
        const auto& info = cb->counts();
        CHECK_EQ(info.splitProposed, 9u);
        CHECK_EQ(info.splitLast, late ? 58u : 9u);
        CHECK_EQ(info.splitAt, late ? 0u : 9u);
        CHECK_EQ(info.splitFirst, partial ? 1u : layout30 ? 30u : 44u);
        CHECK_EQ(info.splitRest, late ? 0u : 10u);
    }
    return {cb->counts().tiles, after.tileLoads - before.tileLoads, after.tileStores - before.tileStores};
}
}

// Record a c0-only frame, then a frame of the same kind and ordinal
// which writes c1 three times and consumes the last value through fetch.
// Exercise a first-draw write and a late one, with no split feature enabled.
TEST(gmem_auxiliary_fetch_after_c0_history) {
    for (bool late : {false, true}) for (bool dual : {false, true}) {
        Rig r;
        constexpr unsigned W = 384, H = 256;
        auto a = target(r, W, H, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        auto b = target(r, W, H, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kRGBA16Float);
        RenderPass pass;
        pass.color0 = a.get();
        pass.more[0].texture = b.get();
        pass.more[0].load = LoadAction::kDontCare;
        pass.more[0].store = StoreAction::kDontCare;
        const Program plain = flatProgram();
        const Program write{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "aux_write"};
        Program read{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "aux_read"};
        read.fs.k.textures[0].fbTarget = 2;
        r.fake->setTestShadePair(pairRow);
        const size_t bytes = H * a->bytesPerRow();
        std::memset(a->contents(), 0x32, bytes);
        std::vector<uint8_t> ref(bytes, 0x32), aux(H * b->bytesPerRow(), 0);
        for (unsigned frame = 0; frame < 3; ++frame) {
            auto cb = r.queue->commandBuffer();
            cb->setGmemMinDraws(1);
            cb->setGmemOff(dual ? CommandBuffer::kGmemAlwaysDual : 0u);
            cb->setProfile(true);
            cb->enableSubmitCost(2);
            const unsigned first = late ? 5 : 0;
            for (unsigned i = 0; i < 10; ++i) {
                const bool put = frame && i >= first && i < first + 3;
                const bool get = frame && i == first + 3;
                CHECK(cb->draw(put ? write : get ? read : plain, pass, wholeDraw(6, W, H), {}, {}));
                for (unsigned y = 0; y < H; ++y) {
                    auto* m = aux.data() + y * b->bytesPerRow();
                    pairRow(ref.data() + y * a->bytesPerRow(), put ? m : nullptr, get ? m : nullptr, W);
                }
            }
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            CHECK_EQ(r.fake->stats().faults, 0u);
            unsigned writes = 0, reads = 0;
            for (const auto& piece : cb->submitCost()->passes) {
                writes += piece.spans[0][0].count;
                reads += piece.spans[0][1].count;
            }
            CHECK_EQ(writes, frame ? 3u : 0u);
            CHECK_EQ(reads, frame ? 1u : 0u);
            CHECK_EQ(std::memcmp(ref.data(), a->contents(), bytes), 0);
            CHECK_EQ(cb->counts().passes, late && frame == 1 ? 2u : 1u);
        }
    }
}

// A late c2 read breaks the pass between the c1 write and the c1
// read/modify/write. The initial DontCare must not discard the spill.
TEST(gmem_auxiliary_reload_across_another_miss) {
    Rig r;
    constexpr unsigned W = 384, H = 256;
    auto make = [&](PixelFormat f) { return target(r, W, H, kTextureUsageRenderTarget | kTextureUsageRead, f); };
    auto a = make(PixelFormat::kBGRA8Unorm), b = make(PixelFormat::kRGBA16Float), c = make(PixelFormat::kRGBA16Float);
    RenderPass pass;
    pass.color0 = a.get();
    pass.more[0].texture = b.get();
    pass.more[0].load = LoadAction::kDontCare;
    pass.more[0].store = StoreAction::kDontCare;
    pass.more[1].texture = c.get();
    pass.more[1].load = LoadAction::kLoad;
    r.queue->noteTouched(render::tuneKeyOf(pass), 0, 3);
    std::memset(a->contents(), 33, H * a->bytesPerRow());
    std::memset(c->contents(), 41, H * c->bytesPerRow());
    r.fake->setTestShadePair(pairRow);
    const Program write{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "write_c1"};
    Program read{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "read_c2"};
    read.fs.k.textures[0].fbTarget = 3;
    Program both = read;
    both.fs.k.textures[0].fbTarget = 2;
    both.fs.numColorOutputs = 2;
    both.fs.colorRegid[1] = both.fs.colorRegid[0];
    auto cb = r.queue->commandBuffer();
    cb->setGmemMinDraws(1);
    for (const Program* p : std::initializer_list<const Program*>{&write, &read, &both})
        CHECK(cb->draw(*p, pass, wholeDraw(6, W, H), {}, {}));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    CHECK_EQ(cb->counts().gmemPasses, 2u);
    CHECK_EQ(r.fake->stats().faults, 0u);
    const uint8_t expected = uint8_t(5 * (5 * (5 * 33 + 13) + 41) + (3 * 33 + 7));
    unsigned bad = 0;
    for (unsigned y = 0; y < H; ++y)
        for (unsigned x = 0; x < W; ++x)
            bad += static_cast<uint8_t*>(a->contents())[y*a->bytesPerRow()+4*x+1] != expected;
    CHECK_EQ(bad, 0u);
}

// Replay a long screen with c1 last read on draw 8. Test both an absent
// c2 and a bound c2 which the ordinary attachment planner did not allocate.
TEST(gmem_split30_replays_only_the_colour_tail) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (unsigned layout : {1u, 2u}) {
        auto run = [&](bool on, bool late, bool alias, unsigned n = 114) {
            Rig r;
            return splitPicture(r, on, late, true, false, false, n, 9, false, alias, false, layout);
        };
        CHECK_EQ(run(false, false, false).tiles, 30u);
        const auto hit = run(true, false, false);
        CHECK_EQ(hit.tiles, 40u);
        CHECK_EQ(hit.loads, 40u);
        CHECK_EQ(hit.stores, 70u);
        CHECK_EQ(run(true, true, false).tiles, 30u);
        CHECK_EQ(run(true, false, true).tiles, 30u);
        CHECK_EQ(run(true, false, false, 91).tiles, 30u);
    }
}

// A swipe moves the passes about: the same pass of the next picture has its last read of c1 on another draw. Every cut is
// proven on its own pass, so none waits for a second like it, and a read after a cut only moves the cut.
TEST(gmem_split30_follows_a_cut_that_moves) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (unsigned layout : {1u, 2u}) {
        Rig r;
        for (unsigned end : {9u, 7u, 9u, 6u, 7u, 9u})
            CHECK_EQ(splitPicture(r, true, false, true, false, false, 114, end, false, false, false, layout).tiles, 40u);
        CHECK_EQ(splitPicture(r, true, false, true, false, false, 114, 9, false, false, false, layout, true).tiles, 40u);
        // a read far behind still keeps it whole, and spoils nothing for the next
        CHECK_EQ(splitPicture(r, true, true, true, false, false, 114, 9, false, false, false, layout).tiles, 30u);
        CHECK_EQ(splitPicture(r, true, false, true, false, false, 114, 7, false, false, false, layout).tiles, 40u);
    }
}

// c1 read at draw 4, write at 8, read at 11, write again then last read at
// 16 or 17 (one-based). The rest must begin with a valid c0 fetch after
// each reset. Cross the length limit in both directions on one queue.
TEST(gmem_split30_repeated_restarts_at_the_cut_limit) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (bool compressed : {false, true}) for (unsigned layout : {1u, 2u}) {
        Rig r;
        for (unsigned end : {16u, 17u, 16u}) {
            const auto result = splitPicture(r, true, false, true, false, false, 120, end, false, false,
                                             false, layout, false, true, compressed);
            if (compressed && result.tiles == ~0u) break; // Mesa layout helper unavailable
            CHECK_EQ(result.tiles, end == 16 ? 40u : 30u);
        }
    }
}

// Enough reads back but fewer than 96 draws: not worth two passes, and not counted among the long ones either.
TEST(gmem_split30_leaves_a_shorter_pass_whole) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    Rig r;
    const uint32_t seen = render::split30Seen.load(), done = render::split30Done.load();
    CHECK_EQ(splitPicture(r, true, false, true, false, false, 91, 16, false, false, false, 1, false, true).tiles, 30u);
    CHECK_EQ(render::split30Seen.load() - seen, 0u);
    CHECK_EQ(render::split30Done.load() - done, 0u);
    CHECK_EQ(splitPicture(r, true, false, true, false, false, 96, 16, false, false, false, 1, false, true).tiles, 40u);
    CHECK_EQ(render::split30Seen.load() - seen, 1u);
    CHECK_EQ(render::split30Done.load() - done, 1u);
}

TEST(gmem_split_native_full_prefix_and_single_colour_suffix) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (bool bin : {false, true}) for (bool on : {false, true}) {
        Rig r;
        const auto s = splitPicture(r, on, false, bin);
        CHECK_EQ(s.tiles, on ? 44u+10u : 44u);
        CHECK_EQ(s.loads, on ? 44u+10u : 44u);
        CHECK_EQ(s.stores, on ? 2u*44u+10u : 44u);
    }
}

TEST(gmem_split_clip_spill_miss_and_short_tails) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (bool bin : {false, true}) {
        // A 327x108 prefix away from the origin fits in a single tile.
        // Check c1 outside the prefix too. Only the suffix may bin.
        Rig r;
        auto clipped = splitPicture(r, true, false, bin, true, true);
        CHECK_EQ(clipped.tiles, 11u);
        CHECK_EQ(clipped.loads, 12u);
        CHECK_EQ(clipped.stores, 12u);
        // After a predicted ninth draw the 58th fetches the old c1.
        // No intermediate store, even for a DontCare attachment.
        Rig other;
        auto wrong = splitPicture(other, true, true, bin);
        CHECK_EQ(wrong.tiles, 44u);
        CHECK_EQ(wrong.loads, 44u);
        CHECK_EQ(wrong.stores, 44u);
    }
    Rig updated;
    auto twice = splitPicture(updated, true, true, true, false, false, 114, 9, false, false, true);
    CHECK_EQ(twice.tiles, 44u);
    CHECK_EQ(twice.stores, 44u);
    Rig shortRun, longHead, unsafe;
    CHECK_EQ(splitPicture(unsafe, true, false, true, false, false, 114, 9, false, true).tiles, 44u);
    CHECK_EQ(splitPicture(shortRun, true, false, false, false, false, 48).tiles, 44u);
    CHECK_EQ(splitPicture(longHead, true, false, false, false, false, 114, 17).tiles, 44u);
}

TEST(gmem_split_keeps_untrimmed_mrt_out_of_the_suffix) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    const bool save = render::mrtWritten;
    for (bool trim : {false, true}) {
        Rig r;
        render::mrtWritten = trim;
        auto s = splitPicture(r, true, false, true, false, false, 114, 9, true);
        CHECK_EQ(s.tiles, trim ? 54u : 44u);
    }
    render::mrtWritten = save;
}

TEST(gmem_split_retains_one_grid_for_ambiguous_targets) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    Rig r;
    auto make = [&](PixelFormat f) { return target(r, 1080, 2400, kTextureUsageRenderTarget | kTextureUsageRead, f); };
    auto a = make(PixelFormat::kBGRA8Unorm), b = make(PixelFormat::kRGBA16Float), c = make(PixelFormat::kR32Float);
    RenderPass p;
    p.color0 = a.get();
    p.more[0].texture = b.get();
    p.more[1].texture = c.get();
    render::GmemPlan plan;
    CHECK(render::gmemPlan(p, &plan, nullptr));
    CHECK(render::splitTarget(p, plan));
    CHECK(!render::splitTarget(p, plan, true));
    auto two = plan;
    CHECK(render::gmemPlan(p, &two, nullptr, 3));
    CHECK(!render::splitTarget(p, two));
    CHECK(render::splitTarget(p, two, true));
    two.dead = 4;
    CHECK(render::splitTarget(p, two, true));
    two.dead = 2;
    CHECK(!render::splitTarget(p, two, true));
    two.dead = 0;
    auto incompatible = p;
    incompatible.more[1].resolve = c.get();
    CHECK(!render::splitTarget(incompatible, two, true));
    incompatible = p;
    incompatible.more[0].load = LoadAction::kClear;
    CHECK(!render::splitTarget(incompatible, two, true));
    auto bad = [&](auto edit) {
        auto pass = p;
        auto g = plan;
        edit(pass, g);
        CHECK(!render::splitTarget(pass, g));
    };
    bad([&](auto& x, auto&) { x.depth = c.get(); });
    bad([&](auto& x, auto&) { x.stencil = c.get(); });
    bad([&](auto& x, auto&) { x.resolve = c.get(); });
    bad([&](auto& x, auto&) { x.more[1].resolve = c.get(); });
    bad([&](auto& x, auto&) { x.more[1].texture = b.get(); });
    bad([&](auto& x, auto&) { x.load = LoadAction::kClear; });
    bad([&](auto& x, auto&) { x.more[0].load = LoadAction::kClear; });
    bad([](auto&, auto& g) { g.samples = 4; });
    bad([](auto&, auto& g) { g.unplanned = 4; });
    bad([](auto&, auto& g) { g.dead = 4; });
    bad([](auto&, auto& g) { g.rows = 15; });
}

TEST(gmem_split_history_requires_a_stable_new_cut) {
    Rig r;
    auto& q = *r.queue;
    CHECK_EQ(q.splitHints(31, 1), 0u);
    CHECK(q.acceptSplit(31, 1, 114, 9));
    CHECK_EQ(q.splitHints(31, 1), 1u << 9);
    CHECK(!q.acceptSplit(31, 1, 115, 58));
    CHECK_EQ(q.splitHints(31, 1), 0u);
    CHECK_EQ(q.splitHints(31, 0), 0u);
    CHECK_EQ(q.splitHints(32, 1), 0u);
    for (unsigned i = 0; i < 16; ++i) CHECK(!q.acceptSplit(31, 1, 114, (i & 1) ? 58 : 9));
    CHECK(!q.acceptSplit(31, 1, 114, 10));
    CHECK(!q.acceptSplit(31, 1, 113, 10));
    CHECK(q.acceptSplit(31, 1, 134, 8));
    CHECK(q.acceptSplit(31, 1, 115, 10));
    CHECK(!q.acceptSplit(31, 1, 89, 74));
    CHECK_EQ(q.splitHints(31, 1), (1u << 10) | (1u << 8));
}

// A one-draw clipped mask must still clear every pixel outside its scissor.
TEST(native_default_clipped_clear_stays_in_sysmem) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    constexpr uint32_t W = 320, H = 320;
    for (bool warm : {false, true}) for (bool aux : {false, true}) {
        Rig r(nativeCapture());
        auto a = target(r, W, H, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kRGBA16Float);
        auto b = target(r, W, H, kTextureUsageRenderTarget, PixelFormat::kRG32Float);
        RenderPass p;
        p.color0 = a.get();
        p.load = LoadAction::kClear;
        p.clearColor[0] = 0.25;
        p.clearColor[3] = 1.0;
        if (aux) {
            p.more[0].texture = b.get();
            p.more[0].load = LoadAction::kDontCare;
            p.more[0].store = StoreAction::kDontCare;
        }
        if (warm) r.queue->noteDraws(render::tuneKeyOf(p), 0, 1);
        r.fake->setVscVisible(~0u);
        const auto bytes = a->bytesPerRow() * H;
        auto* out = static_cast<uint8_t*>(a->contents());
        CHECK(out && bytes <= a->buffer()->length());
        if (!out || bytes > a->buffer()->length()) return;
        memset(out, 0xad, bytes);
        r.fake->setTestShadeRow([](uint8_t* row, uint32_t n, bool) {
            for (; n; --n, row += 8) { row[1] ^= 1; row[3] = 0x38; }
        }, true, true, true);
        auto cb = r.queue->commandBuffer();
        cb->setGmemOff(0x04000280u);
        cb->setGmemBinning(aux);
        cb->setGmemMinDraws(32);
        cb->setGmemTuned(true);
        cb->setProfile(true);
        cb->enableSubmitCost(2);
        Draw d = wholeDraw(6,W,H);
        d.scissor = Scissor{17,5,297,251};
        CHECK(cb->draw(flatProgram(), p, d, {}, {}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto stats = r.fake->stats();
        CHECK_EQ(stats.faults, 0u);
        const auto& m = cb->submitCost()->passes[0];
        CHECK_EQ(cb->counts().gmemPasses, 0u);
        CHECK_EQ(stats.fills, 1u);
        CHECK_EQ(m.tileLoad, 0u);
        CHECK_EQ(m.tileStore, 0u);
        CHECK_EQ(stats.binningPasses, 0u);
        CHECK_EQ(stats.binnedDraws, 0u);
        CHECK_EQ(stats.draws, 1u);
        CHECK_EQ(stats.tileClears, cb->counts().tiles);
        CHECK_EQ(stats.tileStores, cb->counts().tiles);
        const uint8_t lo[8] = {0,0x34,0,0,0,0,0,0x3c};
        const uint8_t hi[8] = {0,0x35,0,0x38,0,0,0,0x3c};
        size_t bad = 0;
        for (unsigned y = 0; y < H; ++y) for (unsigned x = 0; x < W; ++x) {
            bool inside = x >= 17 && x < 314 && y >= 5 && y < 256;
            bad += std::memcmp(out + y*a->bytesPerRow() + x*8, inside ? hi : lo, 8) != 0;
        }
        CHECK_EQ(bad, size_t(0));
    }
}

// A native Load/Store over a dirty surface, with another colour plane
// attached but unused. Compare complete rows, including untouched padding.
TEST(single_fetch_route_checks_the_closed_pass_and_all_bgra_bytes) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    constexpr unsigned W=1080, H=2400;
    struct Case { unsigned draws, fetches, history, tiles; bool on, changed; unsigned lateAlias = 0; };
    for (Case c : {
        Case{8,1,90,10,false,false}, {8,1,90,0,true,true}, {11,1,90,0,true,true},
        {11,1,0,0,true,true}, {8,1,2,0,true,false}, {7,1,90,10,true,false},
        {12,1,90,10,true,false}, {11,2,90,10,true,false}, {11,0,90,10,true,false},
        {8,1,0,0,true,false}, {114,86,90,10,true,false},
        {8,1,90,10,true,false,1}, {8,1,90,10,true,false,2}
    }) {
        Rig r;
        auto a = target(r,W,H,kTextureUsageRenderTarget | kTextureUsageRead,PixelFormat::kBGRA8Unorm);
        auto aux = target(r,W,H,kTextureUsageRenderTarget | kTextureUsageRead,PixelFormat::kRGBA16Float);
        RenderPass pass;
        pass.color0 = a.get();
        pass.load = LoadAction::kLoad;
        pass.store = StoreAction::kStore;
        pass.more[0].texture = aux.get();
        pass.more[0].load = LoadAction::kDontCare;
        pass.more[0].store = StoreAction::kDontCare;
        const auto key = render::tuneKeyOf(pass);
        if (c.history) r.queue->noteDraws(key,0,c.history);
        r.queue->noteTouched(key,0,1);
        auto* pixels = static_cast<uint8_t*>(a->contents());
        const size_t bytes = H * a->bytesPerRow();
        CHECK(pixels && bytes <= a->buffer()->length());
        if (!pixels || bytes > a->buffer()->length()) return;
        for (size_t i=0; i<bytes; ++i) pixels[i] = uint8_t(i*11+i/251);
        std::vector<uint8_t> expected(pixels,pixels+bytes);
        r.fake->setVscVisible(~0u);
        r.fake->setTestShadeRow([](uint8_t* row, uint32_t n, bool) {
            for (; n; --n,row+=4) row[1] = uint8_t(3*row[1]+1);
        },true,true);
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(32);
        cb->setGmemOff(0x04000280u);
        cb->setGmemBinning(true);
        cb->setGmemTuned(true);
        cb->setGmemSingle(c.on);
        cb->enableSubmitCost(2);
        cb->setProfile(true);
        Program flat = flatProgram();
        Program fb{kernels::tri_flat_vs_air,kernels::tri_fb_fs_air,Linkage{},"single_fetch"};
        for (unsigned i=0; i<c.draws; ++i) {
            Draw d = wholeDraw(6,W,H);
            const Scissor s = i ? Scissor{(i*67)%913,(i*43)%2221,167,179} : Scissor{0,0,W,H};
            d.scissor = s;
            // A late vertex binding that aliases either attachment must veto the alternate route.
            Bindings vs;
            if (i+1 == c.draws && c.lateAlias)
                vs.buffers.push_back({(c.lateAlias == 1 ? a : aux)->buffer().get(), 0});
            CHECK(cb->draw(i >= 4 && i < 4+c.fetches ? fb : flat,pass,d,vs,{}));
            for (unsigned y=s.y; y<s.y+s.height; ++y)
                for (unsigned x=s.x; x<s.x+s.width; ++x) {
                    auto& g = expected[y*a->bytesPerRow()+4*x+1];
                    g = uint8_t(g*3+1);
                }
        }
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status()==CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().faults,0u);
        CHECK_EQ(cb->counts().passes,1u);
        CHECK_EQ(cb->counts().tiles,c.tiles);
        CHECK_EQ(cb->counts().draws,c.draws);
        CHECK_EQ(cb->submitCost()->passes[0].singleChanged,c.changed);
        if (c.changed) {
            std::atomic<unsigned> seen{0};
            static std::string log;
            log.clear();
            CHECK(cb->logFrameMap([](const char* line) { log += line; }, seen));
            CHECK(log.find("frP: single q=") != std::string::npos);
            CHECK(log.find("from=10 changed=1!") != std::string::npos);
            CHECK(log.find("rt q=") != std::string::npos);
            CHECK(log.find("route=S ") != std::string::npos);
            CHECK_EQ(cb->submitCost()->passes[0].singleOK,(1u << c.draws) - 1);
        }
        CHECK_EQ(r.queue->lastDraws(key,0),c.draws);
        CHECK(!memcmp(expected.data(),pixels,bytes));
    }
}

// The first fetch can be invisible in a bin. The next visible non-fetch
// must still pick up the ordered group. Keep the transition outside the
// draw-state groups so its barrier also covers a skipped first reader.
TEST(gmem_prefix_only_relaxes_the_draws_before_the_first_reader) {
    using namespace a6xx;
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    const Program fb{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "prefix_reader"};
    for (unsigned kind = 0; kind < 5; ++kind) {
        const bool grouped = kind == 1 || kind == 2, skip = kind == 2;
        const bool sys = kind == 3, other = kind == 4;
        const unsigned w = grouped ? 1080 : 64, h = grouped ? 2400 : 64;
        for (unsigned mask : {0u, 1u, 0x24u}) {
            FakeGpu::Stats before{};
            for (bool on : {false, true}) {
                Rig r;
                auto a = target(r, w, h, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
                RenderPass pass;
                pass.color0 = a.get();
                pass.load = LoadAction::kLoad;
                if (skip) r.fake->setSkipInTiles(1u << 2);
                auto cb = r.queue->commandBuffer();
                cb->setSyncProg(false);
                cb->setGmemOff(other ? 0x04000200u : 0x04000280u);
                cb->setGmemBinning(grouped);
                if (sys) cb->setGmem(false);
                if (on) cb->setGmemPrefix(true);
                cb->enableSubmitCost(2);
                cb->setProfile(true);
                for (unsigned i = 0; i < 8; ++i)
                    CHECK(cb->draw((mask >> i) & 1 ? fb : flatProgram(), pass, wholeDraw(6, w, h), {}, {}));
                cb->commit();
                cb->waitUntilCompleted();
                CHECK(cb->status() == CommandBuffer::kCompleted);
                const unsigned tiles = cb->counts().tiles;
                CHECK_EQ(cb->counts().gmemPasses, sys ? 0u : 1u);
                CHECK_EQ(cb->counts().binnedPasses, grouped ? 1u : 0u);
                const unsigned leading = on && !sys && !other ? (mask ? __builtin_ctz(mask) : 8u) : 0u;
                CHECK_EQ(cb->submitCost()->passes[0].prefixDraws, leading);
                const auto stats = r.fake->stats();
                CHECK_EQ(stats.faults, 0u);
                if (!on) before = stats;
                const unsigned extra = leading && mask ? tiles + unsigned(grouped) : 0u;
                CHECK_EQ(stats.invalidates, before.invalidates + extra);
                CHECK_EQ(stats.waitsForIdle, before.waitsForIdle + extra);
                auto seen = r.fake->drawsSeen();
                CHECK_EQ(seen.size(), tiles * (skip ? 7u : 8u));
                if (sys) CHECK_EQ(stats.draws, 8u);
                for (unsigned j = 0; j < seen.size(); ++j) {
                    unsigned i = j % (skip ? 7u : 8u);
                    if (skip && i >= 2) ++i;
                    const bool read = (mask >> i) & 1;
                    const auto mode = (other ? read : i >= leading) ? FLUSH_PER_OVERLAP : NO_FLUSH;
                    if (leading && i) {
                        const bool transition = mask && i >= leading && seen[j - 1].draw < leading;
                        CHECK_EQ(seen[j].waits - seen[j - 1].waits, unsigned(transition));
                        CHECK_EQ(seen[j].invalidates - seen[j - 1].invalidates, unsigned(transition));
                    }
                    const auto sc = seen[j].regs.at(REG_A6XX_GRAS_SC_CNTL);
                    CHECK_EQ(sc, A6XX_GRAS_SC_CNTL_CCUSINGLECACHELINESIZE(2) | A6XX_GRAS_SC_CNTL_SINGLE_PRIM_MODE(mode));
                }
            }
        }
    }
}

namespace {
void coverQuad(float* v, float x1 = 1.0f, float y1 = 1.0f) {
    unsigned j = 0;
    for (unsigned i : {0u,1u,2u,2u,1u,3u}) {
        v[j++] = i & 1 ? x1 : -1;
        v[j++] = i & 2 ? y1 : -1;
        v[j++] = .5f;
        v[j++] = 1;
    }
}
Program coverProgram() {
    Program p = handProgram();
    p.vs.cover = {CoverPosition::VertexId, 0, 0, 0, 0};
    p.fs.cover.rgba = 1;
    return p;
}

enum class Veto { None, Edge, Mutable, Mask, Blend, Kill, Channel, Near, Far, Perspective,
                  Scissor, Viewport, Diagonal, Repeat, Unknown, Short };

std::vector<uint8_t> coverTrace(Veto veto, bool on, bool tile, bool dual = false, bool grouped = false) {
    FILE* file = grouped ? nullptr : std::tmpfile();
    CHECK(grouped || file);
    Rig r(file);
    const unsigned w = grouped ? 1080 : 256, h = grouped ? 2400 : 128;
    auto t = target(r, w, h, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
    RenderPass a;
    a.color0 = t.get();
    auto cb = r.queue->commandBuffer();
    cb->setCover(on);
    cb->setGmem(tile);
    if (dual) cb->setGmemMinDraws(32);
    cb->setGmemBinning(grouped);
    cb->setProfile(true);
    cb->enableSubmitCost(1);
    std::string why;
    auto data = newBuffer(*r.gpu, 4096, &why);
    CHECK(data != nullptr);
    Bindings b;
    b.buffers = {{data.get(), 0}};
    auto d = wholeDraw(6, w, h);
    d.vertexBytes[0] = 96;
    float *v = static_cast<float*>(data->contents());
    for (unsigned i = 0; i < 4; ++i) {
        b.buffers[0].offset = 256 * i;
        float* q = v + i*64;
        auto p = coverProgram();
        coverQuad(q, i == 3 || (i == 2 && veto == Veto::Repeat) ? 1 : float(i)/4);
        if (i == 3) {
            switch (veto) {
                case Veto::Edge: coverQuad(q, 1 - 2.0f/w); break;
                case Veto::Mutable: d.vertexBytes[0] = 0; break;
                case Veto::Mask: p.blend.writeMask = 13; break;
                case Veto::Blend: p.blend.enabled = true; p.blend.dstRgb = 1; break;
                case Veto::Kill: p.fs.hasKill = true; break;
                case Veto::Channel: p.fs.cover.rgba = 0; break;
                case Veto::Near: q[2] = -.001f; break;
                case Veto::Far: q[2] = 1; break;
                case Veto::Perspective: q[3] = 2; break;
                case Veto::Scissor: d.scissor = {1,0,w-1,h}; break;
                case Veto::Viewport: d.viewport.width--; break;
                case Veto::Diagonal: q[12] = q[13] = -1; break;
                case Veto::Unknown: p.vs.cover = {}; break;
                case Veto::Short: b.buffers[0].offset = 4004; break;   // (92 bytes left of the 96)
                default: break;
            }
        }
        CHECK(cb->draw(p, a, d, b, {}));
    }
    if (veto == Veto::Mutable) coverQuad(v + 192, -.5f);
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    const auto& m = cb->submitCost()->passes[0];
    const bool skip = on && a6xx::kChipId == 0x06050002u && (veto == Veto::None || veto == Veto::Repeat);
    CHECK_EQ(m.dead, skip ? 3u : 0u);
    if (skip) CHECK_EQ(m.known, 4u);
    if (!grouped) CHECK_EQ(r.fake->stats().draws, skip ? 1u : 4u);
    if (skip) CHECK_EQ(r.fake->stats().tileLoads, 0u);
    if (tile && !dual && !skip) CHECK(r.fake->stats().tileLoads > 0);
    CHECK_EQ(m.coverLoad, unsigned(r.fake->stats().tileLoads != 0));
    std::vector<uint8_t> bytes;
    if (file) {
        const long n = std::ftell(file);
        CHECK(n > 0);
        std::rewind(file);
        bytes.resize(n);
        CHECK_EQ(std::fread(bytes.data(), 1, bytes.size(), file), bytes.size());
        std::fclose(file);
    }
    return bytes;
}
}

TEST(cover_only_drops_prior_draw_packets_on_a_proven_overwrite) {
    for (auto v : {Veto::None, Veto::Repeat}) {
        for (unsigned mode : {0u,1u,2u}) coverTrace(v, true, mode > 0, mode == 2);
        coverTrace(v, true, true, false, true);
    }
}
TEST(cover_rejects_unchanged_including_all_draw_groups_and_tables) {
    for (auto v : {Veto::Edge,Veto::Mask,Veto::Blend,Veto::Kill,Veto::Channel,Veto::Near,Veto::Far,Veto::Perspective,
                   Veto::Scissor,Veto::Viewport,Veto::Diagonal,Veto::Unknown,Veto::Mutable,Veto::Short}) {
        for (bool tile : {false,true}) CHECK(coverTrace(v, false, tile) == coverTrace(v, true, tile));
    }
}

namespace {
std::string sameLog;
void sameLine(const char* s) { sameLog += std::string(s)+"\n"; }

struct ShapeRig {
    Rig r;
    std::string why;
    std::shared_ptr<Buffer> vertices = newBuffer(*r.gpu,4096,&why);
    std::shared_ptr<Buffer> constants = newBuffer(*r.gpu,4096,&why);
    SameStage v{"vs-key", {}, {}, true};
    SameStage f{"fs-key", {{1,0,272}}, {{1,0,48}}, true};
    Program prog = attrProgram();
    uint8_t* vb = static_cast<uint8_t*>(vertices->contents());
    uint8_t* fb = static_cast<uint8_t*>(constants->contents());
    explicit ShapeRig(std::unique_ptr<FakeGpu> gpu = nullptr) : r(nullptr,std::move(gpu)) {
        prog.sameVs = &v;
        prog.sameFs = &f;
        std::memset(vb,0,4096);
        std::memset(fb,0,4096);
    }
    std::shared_ptr<Texture> make(unsigned edge = 64) {
        TextureDesc d;
        d.width = d.height = edge;
        d.format = PixelFormat::kRGBA16Float;
        d.compressed = true;
        d.usage = kTextureUsageRenderTarget | kTextureUsageRead;
        auto t = Texture::make(*r.gpu,d,&why);
        CHECK(t);
        t->buffer()->setGpuOnly(true);
        CHECK(t->setSamePrivate());
        return t;
    }
    std::shared_ptr<CommandBuffer> start() {
        auto job = r.queue->commandBuffer();
        job->setGmem(false);
        job->setSameMap(1,1,0);
        return job;
    }
    void encode(CommandBuffer& cb, Texture& t, double red = .25) {
        Bindings vs,fs;
        vs.buffers = {{vertices.get(),0}};
        fs.buffers.resize(2);
        fs.buffers[1] = {constants.get(),0};
        CHECK(cb.draw(prog,clearPass(&t,red,0,0,1),wholeDraw(6),vs,fs));
    }
    std::string finish(std::shared_ptr<CommandBuffer> job) {
        job->commit();
        job->waitUntilCompleted();
        CHECK(job->status() == CommandBuffer::kCompleted);
        sameLog.clear();
        job->logSameMap(sameLine);
        return sameLog;
    }
    std::string frame(Texture& t, double red = .25) {
        auto job = start();
        encode(*job,t,red);
        return finish(job);
    }
};
} // namespace

namespace {
// The fake runs clears and copies but never rasterizes. Count the actual
// CP draws and fills separately from the declared hit count.
struct SkipRig : ShapeRig {
    explicit SkipRig(std::unique_ptr<FakeGpu> fake = std::make_unique<FakeGpu>()) : ShapeRig(std::move(fake)) {
        prog.samePipeline = 1;
        prog.ssboWrites = 0;
    }
    std::shared_ptr<CommandBuffer> job(unsigned mode = 1, uint64_t ns = 1000000000, CommandQueue* q = nullptr) {
        auto cmd = (q ? q : r.queue.get())->commandBuffer();
        cmd->setGmem(false);
        cmd->setSameSkip(mode, ns);
        return cmd;
    }
    void complete(const std::shared_ptr<CommandBuffer>& cmd, unsigned hits, unsigned draws) {
        auto before = r.fake->stats();
        cmd->commit();
        cmd->waitUntilCompleted();
        auto after = r.fake->stats();
        CHECK(cmd->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cmd->sameHits(), hits);
        CHECK_EQ(after.draws-before.draws, draws);
        CHECK_EQ(after.faults, before.faults);
        if (hits && !draws) CHECK_EQ(after.fills, before.fills);
    }
    void one(Texture& t, unsigned hits, double red = .25) {
        auto cmd = job();
        encode(*cmd,t,red);
        complete(cmd,hits,1-hits);
    }
    void prime(Texture& t) { one(t,0); one(t,1); }
};
} // namespace

TEST(same_skip_omits_whole_passes_keeps_the_consumer_and_rechecks_submit_bytes) {
    if (a6xx::kChipId != 0x06050002u) return;
    SkipRig s;
    auto a = s.make(), dst = s.make();
    s.prime(*a);
    s.one(*a,1);
    auto read = s.job();
    s.encode(*read,*a);
    s.fb[67] ^= 1; // inside the declared block, outside the read range
    render::BlitRect rect{0,0,64,64};
    CHECK(read->blit(*a,0,rect,*dst,0,rect,false));
    const auto copies = s.r.fake->stats().copies;
    s.complete(read,1,0);
    CHECK_EQ(s.r.fake->stats().copies, copies+1);
    s.one(*a,1); // the blit read alone does not change the source
    for (auto* p : {s.fb+47, s.vb+71}) {
        auto cmd = s.job();
        s.encode(*cmd,*a);
        *p ^= 1; // mutation after draw recording
        s.complete(cmd,0,1);
        s.one(*a,1);
    }
    s.one(*a,0,.75);
    s.one(*a,1,.75);
    s.prog.blend.writeMask = 13;
    s.one(*a,0,.75);
    ++s.prog.samePipeline; // same names, different specialization
    s.one(*a,0,.75);
    s.one(*a,1,.75);
    s.one(*dst,0,.75); // equal input, different live target
    auto other = CommandQueue::make(*s.r.gpu,&s.why);
    auto q = s.job(1,1000000000,other.get());
    s.encode(*q,*a,.75);
    s.complete(q,0,1);
    s.one(*a,0,.75); // the other queue changed the epoch
    auto late = s.job(0);
    CHECK(late->clear(clearPass(a.get(),1,0,0,1)));
    late->setSameSkip(1,1000000000);
    s.encode(*late,*a,.75);
    s.complete(late,0,1);
}

TEST(same_skip_tracks_indices_and_only_the_referenced_vertices) {
    if (a6xx::kChipId != 0x06050002u) return;
    SkipRig s;
    auto t = s.make();
    const uint16_t ids[] = {0,1,2,2,1,3};
    auto idx = bufferWith(s.r,ids,sizeof ids);
    auto* indices = static_cast<uint16_t*>(idx->contents());
    const auto trial = [&](unsigned change, unsigned hit) {
        auto cb = s.job();
        Bindings vs,fs;
        vs.buffers = {{s.vertices.get(),0}};
        fs.buffers = {{nullptr,0},{s.constants.get(),0}};
        Draw d = wholeDraw(6);
        d.indexBuffer = idx.get();
        d.indexType = 0;
        CHECK(cb->draw(s.prog,clearPass(t.get(),.25,0,0,1),d,vs,fs));
        if (change == 1) s.vb[4*12] ^= 1;
        if (change == 2) indices[5] = 4;
        if (change == 3) s.vb[4*12] ^= 1;
        if (change == 4) std::swap(indices[0],indices[1]);
        s.complete(cb,hit,1-hit);
    };
    trial(0,0); trial(1,1); trial(2,0); trial(3,0); trial(4,0); trial(0,1);
}

TEST(same_skip_rejects_nonexclusive_targets_and_unreadable_inputs) {
    if (a6xx::kChipId != 0x06050002u) return;
    enum Reason { CPU, View, Alias, NewBacking, InputPrivate, InputWriter, TargetWriter, NoPlan,
                  NoIdentity, SideEffect, TooManyBytes, TooManyRanges, Joined, SecondWrite, End };
    for (int i = 0; i < End; ++i) {
        SkipRig s;
        auto a = s.make();
        s.prime(*a);
        if (i == CPU) {
            auto* p = static_cast<uint8_t*>(a->buffer()->contents());
            CHECK(p);
            if (p) p[0] ^= 1;
        }
        if (i == View) {
            auto v = Texture::view(a,a->format(),TextureType::k2D,0,1,0,1,&s.why);
            CHECK(v);
        }
        if (i == Alias) a->excludeSame(); // volatile, empty and makeAliasable
        if (i == NewBacking) {
            auto id = a->buffer()->bo().instance();
            a.reset();
            a = s.make();
            CHECK(a->buffer()->bo().instance() != id);
        }
        if (i == InputPrivate) s.vertices->setGpuOnly(true);
        if (i == NoPlan) s.prog.sameVs = nullptr;
        if (i == NoIdentity) s.prog.samePipeline = 0;
        if (i == SideEffect) s.prog.ssboWrites = 1;
        if (i == TooManyBytes) s.f.narrow[0].size = 2049;
        if (i == TooManyRanges) s.f.narrow.resize(33,s.f.narrow.front());
        auto cb = s.job();
        s.encode(*cb,*a);
        if (i == InputWriter) s.constants->bo().addWriter();
        std::shared_ptr<CommandBuffer> pending;
        if (i == TargetWriter) {
            pending = s.r.queue->commandBuffer();
            CHECK(pending->clear(clearPass(a.get(),0,1,0,0)));
        }
        if (i == Joined) {
            RenderPass load;
            load.color0 = a.get();
            CHECK(cb->draw(handProgram(),load,wholeDraw(),{},{}));
        }
        if (i == SecondWrite) CHECK(cb->clear(clearPass(a.get(),0,1,0,1)));
        s.complete(cb,0,i == Joined ? 2 : 1);
        if (i == InputWriter) s.constants->bo().dropWriter();
        if (i == CPU || i == View || i == Alias || i == TooManyBytes || i == TooManyRanges)
            s.one(*a,0); // neither the unsafe texture nor a truncated key can be learned
    }
}

TEST(same_skip_invalidates_unobserved_clear_blit_compute_disabled_and_exhausted_writes) {
    if (a6xx::kChipId != 0x06050002u) return;
    enum Writer { Clear, Blit, Compute, Disabled, Exhausted, End };
    for (int i = 0; i < End; ++i) {
        SkipRig s;
        auto a = s.make(), b = s.make();
        s.prime(*a);
        auto write = i == Exhausted ? s.job(1,1) : s.job(0);
        if (i == Clear) CHECK(write->clear(clearPass(a.get(),1,0,0,1)));
        if (i == Blit) {
            render::BlitRect rect{0,0,64,64};
            CHECK(write->clear(clearPass(b.get(),1,0,0,1)));
            CHECK(write->blit(*b,0,rect,*a,0,rect,false));
        }
        if (i == Compute) {
            const uint32_t groups[] = {16,1,1}, local[] = {64,1,1};
            CHECK(write->dispatch(kernels::fill_id_air,groups,local,
                                  {Binding{a->buffer().get(),0},Binding{s.constants.get(),256}}));
        }
        if (i == Disabled || i == Exhausted) s.encode(*write,*a);
        s.complete(write,0,i == Disabled || i == Exhausted ? 1 : 0);
        s.one(*a,0);
        s.one(*a,1);
    }
}

TEST(same_skip_preserves_mixed_batches_and_bounds_candidates_and_history) {
    if (a6xx::kChipId != 0x06050002u) return;
    SkipRig s;
    std::vector<std::shared_ptr<Texture>> targets;
    for (unsigned i = 0; i < 65; ++i) targets.push_back(s.make());
    auto batch = [&](unsigned first, unsigned count, unsigned change, unsigned hits) {
        auto cb = s.job();
        for (unsigned i = first; i < first+count; ++i)
            s.encode(*cb,*targets[i],i == change ? .75 : .25);
        s.complete(cb,hits,count-hits);
    };
    batch(0,20,99,0);
    batch(0,20,99,20);
    batch(0,20,7,19);
    batch(0,20,7,20);
    batch(20,12,99,0);
    batch(0,33,7,32); // pass 33 must execute
    batch(32,32,99,0);
    s.one(*targets[64],0);
    s.one(*targets[0],0); // oldest of the 64 entries was displaced
}

namespace {
struct SameClockGpu : FakeGpu {
    std::atomic<int64_t> ticks{0};
    bool missing = false;
    int64_t threadNs() override { return missing ? -1 : (ticks += 100); }
    int64_t nowNs() override {
        // Every pair of wall reads includes far more than our 100 us
        // budget. Neither sleeping nor queue time consumes CPU work.
        return FakeGpu::nowNs() + ticks*10000;
    }
};
}

TEST(same_skip_rejects_never_exhaust_the_table_or_consume_candidate_time) {
    if (a6xx::kChipId != 0x06050002u) return;
    auto clock = std::make_unique<SameClockGpu>();
    auto* fake = clock.get();
    SkipRig rig(std::move(clock));
    auto other = rig.make();
    std::vector<std::shared_ptr<Texture>> targets;
    for (unsigned i=0;i<20;++i) targets.push_back(rig.make());
    auto plain = [&](unsigned hits) {
        auto cb = rig.job();
        for (auto& t: targets) rig.encode(*cb,*t);
        rig.complete(cb,hits,20-hits);
        uint64_t stats[15]{};
        CHECK(cb->sameStats(stats));
        return stats[7];
    };
    plain(0);
    const auto cost = plain(20);
    sameLog.clear();
    auto before = fake->ticks.load();
    auto empty = rig.job(1,0);
    rig.prog.samePipeline = 0;
    for (unsigned i=0;i<36;++i) rig.encode(*empty,*other);
    rig.complete(empty,0,36);
    uint64_t v[15]{};
    CHECK(empty->sameStats(v));
    CHECK_EQ(v[0],36u);
    CHECK_EQ(v[6],0u);
    CHECK_EQ(v[7],0u);
    CHECK_EQ(fake->ticks.load(),before);
    auto mixed = rig.job(1,cost+100);
    for (unsigned i=0;i<36;++i) rig.encode(*mixed,*other);
    rig.prog.samePipeline = 1;
    for (unsigned i=0;i<35;++i) {
        rig.encode(*mixed,*other);
        RenderPass load;
        load.color0 = other.get();
        CHECK(mixed->draw(handProgram(),load,wholeDraw(),{},{}));
    }
    for (auto& t : targets) rig.encode(*mixed,*t);
    rig.complete(mixed,20,106);
    CHECK(mixed->sameStats(v));
    CHECK_EQ(v[0],71u);
    CHECK_EQ(v[6],0u);
    CHECK_EQ(v[7],cost);
    CHECK_EQ(v[14],91u);
    mixed->logSameSkip(sameLine);
    CHECK(sameLog.find(" maps=2 plans=1!") != std::string::npos);
}

TEST(same_skip_shared_plan_keeps_binding_offsets_and_expired_ranges_drawn) {
    if (a6xx::kChipId != 0x06050002u) return;
    SkipRig s;
    auto a=s.make(), b=s.make();
    auto run=[&](uint64_t offset,unsigned hit) {
        auto cb=s.job();
        s.encode(*cb,*a);
        Bindings vs,fs;
        vs.buffers={{s.vertices.get(),0}};
        fs.buffers={{},{s.constants.get(),offset}};
        CHECK(cb->draw(s.prog,clearPass(b.get(),.25,0,0,1),wholeDraw(6),vs,fs));
        s.complete(cb,hit,2-hit);
    };
    run(0,0);
    run(0,2);
    s.fb[256+47]=1;
    run(256,1);
    run(256,2);
    run(4096-16,1);
    run(256,1);
}

TEST(same_skip_preemption_and_a_budget_exhausted_inside_twenty_proofs) {
    if (a6xx::kChipId != 0x06050002u) return;
    SkipRig rig(std::make_unique<SameClockGpu>());
    std::vector<std::shared_ptr<Texture>> targets;
    for (unsigned i=0; i<20; ++i) targets.push_back(rig.make());
    auto run = [&](uint64_t budget, unsigned hits) {
        auto cb = rig.job(1,budget);
        for (auto& t: targets) rig.encode(*cb,*t);
        rig.complete(cb,hits,20-hits);
        uint64_t detail[15]{};
        CHECK(cb->sameStats(detail));
        CHECK_EQ(detail[14],20u);
        CHECK_EQ(detail[13],1u);
        if (budget) CHECK(detail[8] > 100000);
        else CHECK_EQ(detail[8],0u); // rejected before any recording or submit meter
        CHECK(detail[7] >= detail[10]+detail[11]+detail[12]);
        unsigned refs = hits;
        for (unsigned i=0;i<6;++i) refs += unsigned(detail[i]);
        CHECK_EQ(refs,20u);
        CHECK_EQ(detail[5],detail[6]);
        if (budget == detail[10]+350) CHECK_EQ(detail[6],20-hits);
        return detail[10];
    };
    run(100000,0);
    uint64_t record = run(100000,20);
    // 100 ns per meter read. One complete proof fits. Keep its IB cut
    // even though splicing runs and the final clock read exceed the limit.
    run(record+350,1);
    run(100000,1); // the other 19 were really written and invalidate old keys
    run(100000,20);
    run(0,0);
}

TEST(same_skip_missing_thread_clock_falls_back_and_excludes_non_budget_vetoes) {
    if (a6xx::kChipId != 0x06050002u) return;
    auto clock = std::make_unique<SameClockGpu>();
    clock->missing = true;
    SkipRig rig(std::move(clock));
    auto t = rig.make();
    auto cb = rig.job();
    rig.encode(*cb,*t);
    rig.complete(cb,0,1);
    uint64_t detail[15]{};
    CHECK(cb->sameStats(detail));
    CHECK_EQ(detail[13],0u);
    CHECK_EQ(detail[4],1u);
    CHECK_EQ(detail[6],0u);
    CHECK(detail[7] && detail[8] >= detail[7]);
    CHECK(!cb->sameStats(nullptr));
    auto off = rig.job(0);
    CHECK(!off->sameStats(detail));
}

TEST(same_skip_twenty_private_targets_report_the_whole_submission) {
    if (a6xx::kChipId != 0x06050002u) return;
    SkipRig rig;
    std::vector<std::shared_ptr<Texture>> targets;
    for (unsigned i=0; i<20; ++i) targets.push_back(rig.make(448));
    const bool bench = std::getenv("SAME_TIMING") != nullptr;
    for (unsigned n=0; n<(bench ? 101u : 2u); ++n) {
        auto cb = rig.job();
        for (auto& t : targets) rig.encode(*cb,*t);
        rig.complete(cb,n ? 20 : 0,n ? 0 : 20);
        uint64_t v[15]{};
        CHECK(cb->sameStats(v));
        CHECK_EQ(v[14],20u);
        CHECK_EQ(v[4],n ? 0u : 20u);
        CHECK_EQ(v[6],0u);
        if (bench)
            std::printf("same-cost %u %u %llu %llu %llu %llu %llu\n",n,unsigned(v[13]),
                        (unsigned long long)v[7],(unsigned long long)v[8],(unsigned long long)v[10],
                        (unsigned long long)v[11],(unsigned long long)v[12]);
    }
}

TEST(same_skip_never_learns_an_imported_surface_or_a_shared_texture) {
    if (a6xx::kChipId != 0x06050002u) return;
    SkipRig s;
    s.r.fake->addSurface(7,64,64,256,0x42475241u);
    TextureDesc d;
    d.format = PixelFormat::kBGRA8Unorm;
    d.width = d.height = 64;
    d.usage = kTextureUsageRenderTarget | kTextureUsageRead;
    auto surface = Texture::wrapSurface(*s.r.gpu,7,d,&s.why);
    CHECK(surface);
    if (!surface) return;
    surface->buffer()->setGpuOnly(true);
    CHECK(!surface->setSamePrivate());
    d.compressed = true;
    auto shared = Texture::make(*s.r.gpu,d,&s.why);
    CHECK(shared);
    if (!shared) return;
    CHECK(!shared->setSamePrivate());
    for (auto* t : {surface.get(),shared.get()}) {
        s.one(*t,0);
        s.one(*t,0);
    }
}

TEST(same_skip_refuses_a_constant_push_frozen_during_recording) {
    if (a6xx::kChipId != 0x06050002u) return;
    for (unsigned words : {16u,400u}) {
        SkipRig s;
        auto a = s.make();
        auto& k = s.prog.fs.k;
        k.numUboRanges = 1;
        k.uboRanges[0] = {1,0,0,words};
        k.constlen = words / 4;
        Bindings vs, fs;
        vs.buffers = {{s.vertices.get(),0}};
        fs.buffers.resize(2);
        fs.buffers[1] = {s.constants.get(),4};
        for (unsigned frame : {0u,1u}) {
            auto cb = s.job();
            s.fb[4] = uint8_t(frame);
            CHECK(cb->draw(s.prog,clearPass(a.get(),0,0,0,1),wholeDraw(6),vs,fs));
            // Submit sees the same bytes, but the oversized unaligned
            // range did not fit in the GPU copy area. Its IB holds 1.
            s.fb[4] = 0;
            unsigned hit = frame && words == 16;
            s.complete(cb,hit,1-hit);
        }
    }
}

TEST(same_skip_preserves_the_first_head_and_quick_heads_in_a_trimmed_batch) {
    if (a6xx::kChipId != 0x06050002u) return;
    SkipRig s;
    auto a = s.make(), b = s.make(), c = s.make();
    const auto before = render::trimPassZ;
    render::trimPassZ = true;
    for (unsigned i=0; i<2; ++i) {
        auto cb = s.job();
        cb->setGmem(true);
        cb->setGmemMinDraws(32);
        s.encode(*cb,*a);
        s.encode(*cb,*b);
        s.encode(*cb,*c,i*.25);
        s.complete(cb,i*2,3-i*2);
    }
    render::trimPassZ = before;
}

TEST(same_skip_never_cuts_a_stream_owned_by_a_late_packet_instrumenter) {
    if (a6xx::kChipId != 0x06050002u) return;
    for (unsigned mode : {0u,1u,2u}) {
        SkipRig s;
        auto a = s.make();
        s.prime(*a);
        auto cmd = s.job();
        // The profiler only chooses its sample after closePass(). Even
        // on a short stream the original offsets must not be authorised.
        cmd->setProfile(true);
        if (mode == 0) cmd->setGlass(1,1);
        else cmd->setPassClock(1,1,mode == 2);
        s.encode(*cmd,*a);
        s.complete(cmd,0,1);
        s.one(*a,0); // do not train on a stream handed to an instrumenter
    }
}

TEST(same_skip_waits_for_a_completed_producer) {
    if (a6xx::kChipId != 0x06050002u) return;
    SkipRig s(std::make_unique<FakeGpu>(true));
    auto a = s.make();
    auto first = s.job(), next = s.job();
    s.encode(*first,*a);
    s.r.fake->pause();
    first->commit();
    s.encode(*next,*a);
    next->commit();
    s.r.fake->resume();
    first->waitUntilCompleted();
    next->waitUntilCompleted();
    CHECK(first->status() == CommandBuffer::kCompleted);
    CHECK(next->status() == CommandBuffer::kCompleted);
    CHECK_EQ(first->sameHits(),0u);
    CHECK_EQ(next->sameHits(),0u);
    sameLog.clear();
    next->logSameSkip(sameLine);
    CHECK(has(sameLog,"invalid busy=1 budget=0 clock="));
    CHECK_EQ(s.r.fake->stats().draws,2u);
    s.one(*a,1);
}

TEST(same_skip_submission_failure_cancellation_and_reset_poison_device_history) {
    if (a6xx::kChipId != 0x06050002u) return;
    struct Driver : FakeGpu {
        bool refuse = false;
        std::atomic<int> nextWait{0};
        std::atomic<unsigned> resets{0};
        int call(uint32_t key, void* data, size_t size) override {
            if (key == kGetParam) {
                auto& p = *static_cast<MsmParam*>(data);
                if (p.param == kParamFenceRecovery) { p.value = 1; return 0; }
                if (p.param == kParamFaults) { p.value = resets.load(); return 0; }
            }
            if (key == kGemSubmit && refuse) { refuse = false; return EIO; }
            const int result = FakeGpu::call(key,data,size);
            if (!result && key == kWaitFence) return nextWait.exchange(0);
            return result;
        }
    };
    for (const int fault : {EIO, ETIME, ECANCELED}) {
        auto d = std::make_unique<Driver>();
        auto* driver = d.get();
        SkipRig s(std::move(d));
        auto a = s.make(), b = s.make();
        s.prime(*a);
        auto failed = s.job();
        s.encode(*failed,*b);
        if (fault == EIO) driver->refuse = true;
        else driver->nextWait = fault;
        failed->commit();
        failed->waitUntilCompleted();
        CHECK(failed->status() == CommandBuffer::kError);
        s.one(*b,0);
        s.prime(*a); // a separate target, successfully completed before the failure
        ++driver->resets; // e.g. recovery on a different queue
        s.prime(*a);
    }
}

TEST(same_skip_check_mode_executes_hits_and_poison_interrupts_sampling) {
    if (a6xx::kChipId != 0x06050002u) return;
    struct Corrupt : FakeGpu {
        const Bo* change = nullptr;
        int call(uint32_t key, void* data, size_t size) override {
            const int result = FakeGpu::call(key,data,size);
            if (!result && key == kGemSubmit && change) {
                // Model a different GPU result without exposing a CPU pointer to the engine.
                auto* raw = static_cast<uint8_t*>(map(change->handle(),change->size()));
                CHECK(raw);
                if (raw) {
                    *raw ^= 1;
                    unmap(change->handle(),raw);
                }
                change = nullptr;
            }
            return result;
        }
    };
    auto fake = std::make_unique<Corrupt>();
    auto* driver = fake.get();
    SkipRig s(std::move(fake));
    auto a = s.make(), b = s.make(), c = s.make();
    for (auto* t : {a.get(),b.get(),c.get()}) s.one(*t,0);
    auto check = s.job(2);
    for (auto* t : {a.get(),b.get(),c.get()}) s.encode(*check,*t);
    driver->change = &b->buffer()->bo();
    s.complete(check,3,3);
    sameLog.clear();
    check->logSameSkip(sameLine);
    CHECK(has(sameLog,"check equal=1 differ=1 skipped=1"));
    CHECK(has(sameLog,"gate=0/0/0/0/1/0/0/0"));
    s.one(*c,0); // a difference invalidates even the unchecked producer
}

TEST(same_skip_rotates_across_all_twenty_and_accounts_for_every_missed_snapshot) {
    if (a6xx::kChipId != 0x06050002u) return;
    struct Inspect : FakeGpu {
        std::vector<uint32_t> reads;
        unsigned deny = 0;
        std::atomic<int64_t> tick{0};
        int64_t nowNs() override { return FakeGpu::nowNs()+tick; }
        int call(uint32_t req, void* data, size_t bytes) override {
            if (req == kGemCpuPrep) {
                auto* p = static_cast<MsmGemCpuPrep*>(data);
                CHECK_EQ(p->op,5u);
                reads.push_back(p->handle);
                if (reads.size()==deny) return EBUSY;
            }
            return FakeGpu::call(req,data,bytes);
        }
    };
    auto fake = std::make_unique<Inspect>();
    auto* driver = fake.get();
    SkipRig rig(std::move(fake));
    std::vector<std::shared_ptr<Texture>> targets;
    for (unsigned i=0; i<20; ++i) targets.push_back(rig.make());
    for (auto& t : targets) rig.one(*t,0);
    for (unsigned n=0; n<20; ++n) {
        driver->reads.clear();
        driver->tick += 2000000000;
        driver->deny = n==18 ? 1 : n==19 ? 7 : 0;
        auto cb = rig.job(2);
        for (auto& t : targets) rig.encode(*cb,*t);
        rig.complete(cb,20,20);
        sameLog.clear();
        cb->logSameSkip(sameLine);
        CHECK_EQ(driver->reads.size(),n==18 ? 13u : 12u);
        if (n < 18) {
            CHECK(has(sameLog,"check equal=6 differ=0 skipped=14"));
            CHECK(has(sameLog,"gate=14/0/0/0/0/0/0/0"));
            for (unsigned i=0; i<driver->reads.size(); ++i)
                CHECK_EQ(driver->reads[i],targets[(6*n+i%6)%20]->buffer()->bo().handle());
        } else if (n==18) CHECK(has(sameLog,"gate=13/0/0/1/0/0/0/0"));
        else CHECK(has(sameLog,"check equal=5 differ=0 skipped=15") &&
                   has(sameLog,"gate=14/0/0/0/0/0/1/0"));
    }
}

TEST(same_skip_diagnostic_never_uses_a_late_snapshot_to_admit_a_hit) {
    if (a6xx::kChipId != 0x06050002u) return;
    SkipRig rig;
    auto t = rig.make();
    rig.one(*t,0);
    auto inspect = rig.job(2);
    auto& bo = t->buffer()->bo();
    auto epoch = bo.sameEpoch(), generation = rig.r.gpu->sameGeneration();
    std::vector<uint8_t> bytes;
    auto held = rig.job();
    rig.encode(*held,*t);
    rig.encode(*inspect,*t);
    CHECK_EQ(t->sameSnapshot(bytes,epoch,generation,false),Texture::Writers);
    // Simulate the completed producer before dropWriters with a second
    // writer still recording. An after-image may be compared, never used
    // for deciding to skip a draw.
    CHECK_EQ(t->sameSnapshot(bytes,epoch,generation,true),Texture::Matchable);
    CHECK_EQ(t->sameSnapshot(bytes,epoch+1,generation,true),Texture::Epoch);
    CHECK_EQ(t->sameSnapshot(bytes,epoch,generation+1,true),Texture::Epoch);
    rig.complete(inspect,0,1);
    rig.complete(held,0,1);
    CHECK_EQ(t->sameSnapshot(bytes,epoch,generation,true),Texture::Epoch);
}

TEST(same_maps_observe_twelve_adjacent_submissions_including_the_light_ones) {
    if (a6xx::kChipId != 0x06050002u) return;
    ShapeRig s;
    auto a = s.make(), b = s.make(), c = s.make();
    std::string log;
    for (unsigned i = 0; i < 12; ++i) {
        auto job = s.start();
        if (i != 6) s.encode(*job,i == 2 ? *b : *a);
        if (!i) s.encode(*job,*c);
        if (i == 6) CHECK(job->clear(clearPass(b.get(),0,0,0,0)));
        if (i == 3) s.fb[72] ^= 1; // padding outside the actual reads
        if (i == 4) s.fb[5] ^= 1;  // inside the narrow range
        if (i == 5) s.vb[1] ^= 1;  // after encoding
        const auto row = s.finish(job);
        log += row;
        if (!i) CHECK(has(row,"C=1/4096 D=1/4096"));
        if (i == 1) CHECK(has(row,"A=1/4096"));
        if (i == 2) CHECK(has(row,"B=1/4096"));
        if (i == 3) {
            CHECK(has(row,"k=w n=1 px=4096 A=0/0 B=0/0 C=0/0 D=1/4096"));
            CHECK(has(row,"k=n n=1 px=4096 A=1/4096"));
            CHECK(has(row,"bytes=1 at=fs1+72"));
        }
        if (i == 4) CHECK(has(row,"bytes=1 at=fs1+5:0>"));
        if (i == 5) CHECK(has(row,"bytes=1 at=vb0+1"));
        if (i == 6) CHECK(has(row,"n=0 px=0"));
        if (i == 11) CHECK(has(row,"same: end win=1 frames=12") && has(row,"bad=0!"));
    }
    CHECK(s.frame(*a).empty());
    CHECK_EQ(s.r.fake->stats().draws,13u);
    CHECK_EQ(s.r.fake->stats().faults,0u);
}

TEST(same_maps_keep_geometry_words_when_the_four_offsets_need_more_than_one_line) {
    if (a6xx::kChipId != 0x06050002u) return;
    ShapeRig s;
    auto a = s.make();
    float u = 1.314159f, v = -25371.654f;
    std::memcpy(s.fb,&u,4);
    s.frame(*a);
    std::memcpy(s.fb,&v,4);
    const auto row = s.frame(*a);
    CHECK(has(row,"bytes=4 at=fs1+0,fs1+1,fs1+2,fs1+3!"));
    for (unsigned i = 0; i < 4; ++i)
        CHECK(has(row,("same: values win=1 f=1 k=n p=0 at=fs1+"+std::to_string(i)+":1.314").c_str()));
}

TEST(same_maps_do_not_reuse_a_mip_or_a_slice_or_incomplete_windows) {
    if (a6xx::kChipId != 0x06050002u) return;
    for (bool mip : {true,false}) {
        ShapeRig s;
        TextureDesc desc;
        desc.type = mip ? TextureType::k2D : TextureType::k2DArray;
        desc.width = desc.height = mip ? 128 : 64;
        desc.depth = mip ? 1 : 2;
        desc.mipLevels = mip ? 2 : 1;
        desc.format = PixelFormat::kRGBA16Float;
        desc.usage = kTextureUsageRenderTarget | kTextureUsageRead;
        auto owner = Texture::make(*s.r.gpu,desc,&s.why);
        CHECK(owner);
        auto view = Texture::view(owner,desc.format,TextureType::k2D,mip ? 1 : 0,1,mip ? 0 : 1,1,&s.why);
        CHECK(view);
        if (!view) continue;
        view->buffer()->setGpuOnly(true);
        CHECK(!view->setSamePrivate());
        CHECK(has(s.frame(*view),"U=1/4096"));
        auto gap = s.r.queue->commandBuffer();
        CHECK(gap->clear(clearPass(view.get(),0,0,0,0)));
        gap->commit();
        gap->waitUntilCompleted();
        for (int i = 1; i < 12; ++i) {
            const auto row = s.frame(*view);
            CHECK(has(row,"U=1/4096"));
            if (i == 11) CHECK(has(row,"bad=1!"));
        }
    }
}

TEST(same_maps_reject_changed_inputs_aliases_and_intervening_writers) {
    if (a6xx::kChipId != 0x06050002u) return;
    enum Why { Vertex, Constant, Specialization, Clear, CPU, GPU, View, Alias, Writer, Multi, Joined, Mask, Private, NoPlan, End };
    for (int i = 0; i < End; ++i) {
        ShapeRig s;
        auto a = s.make();
        CHECK(has(s.frame(*a),"D=1/4096"));
        if (i == GPU) {
            auto q = CommandQueue::make(*s.r.gpu,&s.why);
            auto other = q->commandBuffer(); // not sampled
            CHECK(other->clear(clearPass(a.get(),0,0,1,1)));
            other->commit();
            other->waitUntilCompleted();
            CHECK(other->status() == CommandBuffer::kCompleted);
        }
        if (i == CPU) {
            auto* ptr = static_cast<uint8_t*>(a->buffer()->contents());
            CHECK(ptr);
            ptr[0] ^= 1;
        }
        if (i == View) {
            auto v = Texture::view(a,a->format(),TextureType::k2D,0,1,0,1,&s.why);
            CHECK(v);
        }
        if (i == Alias) a->excludeSame();
        if (i == Private) s.vertices->setGpuOnly(true);
        if (i == Specialization) s.f.key += "-different";
        if (i == Mask) s.prog.blend.writeMask = 13;
        if (i == NoPlan) s.prog.sameVs = nullptr;
        auto job = s.start();
        s.encode(*job,*a,i == Clear ? .75 : .25);
        if (i == Joined) {
            RenderPass pass;
            pass.color0 = a.get();
            CHECK(job->draw(handProgram(),pass,wholeDraw(),{},{}));
        }
        if (i == Writer) s.vertices->bo().addWriter();
        if (i == Vertex) s.vb[2] ^= 1;
        if (i == Constant) s.fb[17] ^= 1;
        if (i == Multi) CHECK(job->clear(clearPass(a.get(),0,0,1,1)));
        auto row = s.finish(job);
        if (i == Writer) s.vertices->bo().dropWriter();
        CHECK(has(row,"A=0/0 B=0/0 C=0/0"));
        CHECK(!has(row,"A=1/") && !has(row,"B=1/") && !has(row,"C=1/"));
        if (i <= Clear || i == Mask) CHECK(has(row,"D=1/4096"));
        else CHECK(has(row,"U=1/4096"));
        CHECK_EQ(s.r.fake->stats().faults,0u);
    }
}

// (dropCovered) vertices in a buffer the application may write until its commit: what stands there at the submit counts. The
// load can go only on a complete overwrite. A smaller draw or GPU write keeps it.
// The fake executes every 2D packet but no shader. Compare the original
// bytes inside the hole and a reference full clear everywhere else. This
// catches even a one-pixel gap on any side independently of the counters.
TEST(clear_around_has_no_missing_border_pixels) {
    for (bool comp : {false, true}) for (bool half : {false, true}) {
        Rig r;
        constexpr unsigned w = 448, h = 448;
        TextureDesc desc;
        desc.width = w;
        desc.height = h;
        desc.format = half ? PixelFormat::kRGBA16Float : PixelFormat::kBGRA8Unorm;
        desc.compressed = comp;
        desc.usage = kTextureUsageRenderTarget | kTextureUsageRead;
        std::string why;
        auto dst = Texture::make(*r.gpu, desc, &why);
        auto aux = Texture::make(*r.gpu, desc, &why);
        CHECK(dst && aux);
        const unsigned bpp = half ? 8 : 4;
        const size_t pitch = dst->level(0).pitch;
        const auto bytes = [&] { return r.fake->memory(dst->gpuAddress(), h*pitch); };
        auto vertices = newBuffer(*r.gpu, 4096, &why);
        float* v = static_cast<float*>(vertices->contents());
        Bindings vs;
        vs.buffers = {{vertices.get(), 0}};
        RenderPass pass = clearPass(dst.get(), 1, .5, .25, 1);
        pass.more[0].texture = aux.get();
        pass.more[0].load = LoadAction::kLoad;
        pass.more[0].store = StoreAction::kStore;
        auto trial = [&](bool on, unsigned which) {
            auto cb = r.queue->commandBuffer();
            cb->setCover(true);
            cb->setCoverPart(true);
            cb->setGmem(false);
            cb->setClearAround(on);
            auto d = wholeDraw(6,w,h);
            coverQuad(v);
            if (which == 2) d.scissor = {1,2,420,424};
            if (which == 3) d.scissor = {0,0,w-1,h};
            if (which == 4) d.scissor = {0,0,w-1,h-1};
            if (which == 5) d.scissor = {0,1,w-1,h-2};
            if (which == 6) d.scissor = {0,0,20,20};
            if (which == 7) {
                d.primitive = Primitive::kTriangleStrip;
                d.vertexCount = 4;
                std::memcpy(v+12,v+20,16);
            }
            CHECK(cb->draw(coverProgram(), pass, d, vs, {}));
            if (which == 0 || which == 1 || which == 7) {
                // The encoder saw a full-screen quad. The application
                // shrinks it before commit. Half edges must err inwards.
                float phase = which == 1 ? .5f : 0;
                for (unsigned i = 0; i < d.vertexCount; ++i) {
                    auto* x = v + 4*i;
                    x[0] = ((x[0] > 0 ? 417 : 31) + phase)*2/w-1;
                    x[1] = 1-((x[1] > 0 ? 31 : 416) + phase)*2/h;
                }
            }
            cb->commit();
            cb->waitUntilCompleted();
            CHECK(cb->status() == CommandBuffer::kCompleted);
            return cb->clearAroundStats();
        };
        const auto old = r.fake->stats();
        trial(false,0);
        const auto reference = bytes();
        const auto waits = r.fake->stats().waitsForIdle - old.waitsForIdle;
        const auto idle = r.fake->memory(aux->gpuAddress(), h*pitch);
        CHECK_EQ(reference.size(), h*pitch);
        for (unsigned which = 0; which < 9; ++which) {
            auto seed = r.queue->commandBuffer();
            seed->setGmem(false);
            CHECK(seed->clear(clearPass(dst.get(),0,0,0,0)));
            seed->commit();
            seed->waitUntilCompleted();
            const auto before = bytes();
            const auto prev = r.fake->stats();
            auto a = trial(true,which);
            const auto after = bytes();
            const auto cur = r.fake->stats();
            const bool hit = which != 6 && a6xx::kChipId == 0x06050002u;
            unsigned l = 0, t = 0, b = h, z = w;
            if (which < 2 || which == 7) {
                t = l = which == 1 ? 32 : 31; z = 417; b = 416;
            } else if (which == 2) {
                l=1; t=2; z=421; b=426;
            } else if (which >= 3 && which <= 5) {
                z--; if (which >= 4) b--; if (which == 5) t++;
            }
            if (comp) {
                if (l) l = l > 16 ? 32 : 16;
                if (t) t = t > 16 ? 32 : 16;
                if (z < w) z = z >= 432 ? 432 : 416;
                if (b < h) b = b >= 432 ? 432 : b == 426 ? 424 : 416;
            }
            const unsigned untouched = hit ? (z-l)*(b-t) : 0;
            const unsigned fills = hit ? unsigned(t>0)+(l>0)+(z<w)+(b<h) : 1u;
            CHECK_EQ(a.asked, w*h);
            CHECK_EQ(a.cleared, w*h - untouched);
            CHECK_EQ(a.accepted, unsigned(hit));
            CHECK_EQ(a.empty, unsigned(fills==0));
            CHECK_EQ(cur.fills-prev.fills, fills);
            CHECK_EQ(cur.waitsForIdle-prev.waitsForIdle, waits-unsigned(!fills));
            CHECK_EQ(cur.faults, 0u);
            CHECK(r.fake->memory(aux->gpuAddress(), h*pitch) == idle);
            unsigned bad = 0;
            for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) {
                const bool skip = hit && x >= l && x < z && y >= t && y < b;
                const size_t off = y*pitch + x*bpp;
                bad += std::memcmp(&after[off], &(skip ? before : reference)[off], bpp) != 0;
            }
            CHECK_EQ(bad, 0u);
        }
    }
}

TEST(clear_around_rebases_the_direct_arm_and_leaves_tiles_alone) {
    for (bool tile : {false,true}) for (bool child : {false,true}) {
        Rig r;
        auto dst = target(r);
        auto cb = r.queue->commandBuffer();
        auto enc = child ? r.queue->commandBuffer() : cb;
        cb->setClearAround(true);
        enc->setClearAround(true);
        enc->setGmem(true);
        enc->setGmemMinDraws(tile ? 1 : 32);
        std::string why;
        auto data = newBuffer(*r.gpu,4096,&why);
        auto* v = static_cast<float*>(data->contents());
        coverQuad(v);
        std::memcpy(v+12,v+20,16);
        auto idx = newBuffer(*r.gpu,4096,&why);
        const uint16_t six[] = {0,1,2,2,1,3};
        std::memcpy(idx->contents(),six,sizeof six);
        Bindings vs;
        vs.buffers = {{data.get(),0}};
        auto d = wholeDraw(6);
        d.indexBuffer = idx.get();
        auto pass = clearPass(dst.get(),1,0,1,1);
        CHECK(enc->draw(coverProgram(),pass,d,vs,{}));
        if (child) CHECK(cb->append(*enc));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().faults,0u);
        const bool hit = !tile && a6xx::kChipId == 0x06050002u;
        CHECK_EQ(cb->clearAroundStats().empty,unsigned(hit));
        CHECK_EQ(cb->counts().gmemPasses,unsigned(tile));
        CHECK_EQ(r.fake->stats().fills,unsigned(!tile && !hit));
    }
}

TEST(clear_around_rejects_unsafe_first_draws) {
    enum Reason { Blend, Mask, Kill, NotRGBA, Odd, Pending, Clip, Depth, Tiny, Alias, AuxClear, AuxAlias, Store, Count };
    for (int i = 0; i < Count; ++i) {
        Rig r;
        auto t = target(r), a = target(r);
        auto cb = r.queue->commandBuffer();
        cb->setGmem(false);
        cb->setClearAround(true);
        auto pass = clearPass(t.get(),1,0,0,1);
        Draw d = wholeDraw(6);
        auto p = coverProgram();
        std::string why;
        auto data = newBuffer(*r.gpu, 4096, &why);
        auto* v = static_cast<float*>(data->contents());
        coverQuad(v);
        Bindings vs, fs;
        vs.buffers = {{data.get(),0}};
        switch (i) {
        case Blend: p.blend.enabled = true; p.blend.dstRgb = 1; break;
        case Mask: p.blend.writeMask = 13; break;
        case Kill: p.fs.hasKill = true; break;
        case NotRGBA: p.fs.cover.rgba = 0; break;
        case Odd: v[12] = -.4f; break;
        case Pending: data->bo().addWriter(); break;
        case Clip: v[2] = -.1f; break;
        case Depth: d.depth.compare = 1; break;
        case Tiny: coverQuad(v,-.2f,-.2f); break;
        case Alias: fs.textures = {t.get()}; break;
        case AuxClear: pass.more[0].texture = a.get(); pass.more[0].load = LoadAction::kClear; break;
        case AuxAlias: pass.more[0].texture = t.get(); break;
        case Store: pass.store = StoreAction::kDontCare; break;
        }
        CHECK(cb->draw(p,pass,d,vs,fs));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const auto& s = cb->clearAroundStats();
        CHECK_EQ(s.accepted, 0u);
        CHECK_EQ(s.cleared, 64u*64u);
        CHECK_EQ(r.fake->stats().fills, 1u + (i == AuxClear));
        if (i == Pending) data->bo().dropWriter();
    }
}

TEST(cover_reads_a_buffers_vertices_as_it_is_submitted) {
    enum Case { whole, grown, shrunk, written, off };
    for (Case c : {whole, grown, shrunk, written, off}) for (bool tile : {false, true}) for (bool dual : {false, true}) {
        if (dual && !tile) continue;
        Rig r;
        auto t = target(r, 256, 128, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        RenderPass a;
        a.color0 = t.get();
        auto cb = r.queue->commandBuffer();
        cb->setCover(c != off);
        cb->setGmem(tile);
        if (dual) cb->setGmemMinDraws(32);
        cb->setProfile(true);
        cb->enableSubmitCost(1);
        std::string why;
        auto data = newBuffer(*r.gpu, 4096, &why);
        auto* v = static_cast<float*>(data->contents());
        if (c == written) data->bo().addWriter();   // (another command buffer that writes it is not finished)
        Bindings b;
        b.buffers = {{data.get(), 0}};
        for (unsigned i = 0; i < 4; ++i) {
            b.buffers[0].offset = 256 * i;
            const float size = i < 3 ? float(i)/4 : c == grown ? .5f : 1.f;
            coverQuad(v + i*64, size, size);
            CHECK(cb->draw(coverProgram(), a, wholeDraw(6, 256, 128), b, {}));
        }
        if (c == grown) coverQuad(v + 192);
        if (c == shrunk) coverQuad(v + 192, .5f, .5f);
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const bool drops = (c == whole || c == grown) && a6xx::kChipId == 0x06050002u;
        const bool sampled = tile && !dual;
        CHECK_EQ(cb->submitCost()->passes[0].dead, drops ? 3u : 0u);
        CHECK_EQ(cb->counts().coverDropped, drops ? 3u : 0u);
        if (!sampled) CHECK_EQ(r.fake->stats().draws, drops ? 1u : 4u);
        else CHECK_EQ(r.fake->stats().draws, cb->counts().tiles * (drops ? 1u : 4u));
        const auto loads = sampled && !drops ? cb->counts().tiles : 0u;
        CHECK_EQ(r.fake->stats().tileLoads, loads);
        CHECK_EQ(cb->submitCost()->passes[0].tileLoad, unsigned(loads != 0));
        CHECK_EQ(cb->submitCost()->passes[0].coverLoad, unsigned(loads != 0));
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

// (dropCovered) the same by an index buffer, of 16 or 32 bits, with a base vertex, and with more triangles after the first
// two. Whatever makes the first six indices no whole rectangle, or unknown, keeps every draw.
TEST(cover_reads_an_indexed_draws_first_six_indices) {
    enum Case { whole, wide, based, longer, late, restart, outside, small, written, few };
    for (Case c : {whole, wide, based, longer, late, restart, outside, small, written, few}) for (bool tile : {false, true}) for (bool dual : {false, true}) {
        if (dual && !tile) continue;
        Rig r;
        auto t = target(r, 256, 128, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        RenderPass a;
        a.color0 = t.get();
        auto cb = r.queue->commandBuffer();
        cb->setCover(true);
        cb->setGmem(tile);
        if (dual) cb->setGmemMinDraws(32);
        cb->setProfile(true);
        cb->enableSubmitCost(1);
        std::string why;
        auto data = newBuffer(*r.gpu, 4096, &why), index = newBuffer(*r.gpu, 4096, &why);
        auto* v = static_cast<float*>(data->contents());
        // four corners a draw, 64 bytes each
        for (unsigned i = 0; i < 4; ++i) for (unsigned k = 0; k < 4; ++k) {
            const float size = i < 3 ? float(i + 1) / 8 : c == small ? .5f : 1.f;
            const float p[4] = {k & 1 ? size : -size, k & 2 ? size : -size, .5f, 1};
            std::memcpy(v + 16 * i + 4 * k, p, sizeof p);
        }
        const bool words = c == wide;
        auto* half = static_cast<uint16_t*>(index->contents());
        auto* full = static_cast<uint32_t*>(index->contents());
        const unsigned order[9] = {0, 1, 2, 2, 1, 3, 0, 0, 0};
        const auto fill = [&] {
            for (unsigned k = 0; k < 9; ++k) if (words) full[k + 2] = order[k]; else half[k + 2] = uint16_t(order[k] + (c == based ? 2 : 0));
        };
        if (c != late) fill();
        if (c == restart) half[4] = 0xffff;
        if (c == outside) half[7] = 300;
        if (c == written) index->bo().addWriter();
        Bindings b;
        b.buffers = {{data.get(), 0}};
        for (unsigned i = 0; i < 4; ++i) {
            b.buffers[0].offset = 64 * i;
            Draw d = wholeDraw(c == longer ? 9 : c == few ? 3 : 6, 256, 128);
            d.indexBuffer = index.get();
            d.indexType = words;
            d.indexOffset = words ? 8 : 4;
            d.allowSignedBase = true;
            d.baseVertex = c == based ? -2 : 0;
            CHECK(cb->draw(coverProgram(), a, d, b, {}));
        }
        if (c == late) fill();   // (the application may write them until its commit)
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        const bool drops = c <= late && a6xx::kChipId == 0x06050002u;
        CHECK_EQ(cb->counts().coverDropped, drops ? 3u : 0u);
        CHECK_EQ(cb->submitCost()->passes[0].dead, drops ? 3u : 0u);
        CHECK_EQ(r.fake->stats().draws, (tile && !dual ? cb->counts().tiles : 1u) * (drops ? 1u : 4u));
        CHECK_EQ(r.fake->stats().tileLoads, tile && !dual && !drops ? cb->counts().tiles : 0u);
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
    // (a vertex before the buffer's place, which no GPU may be asked for)
    Rig r;
    std::string why;
    auto data = newBuffer(*r.gpu, 4096, &why), index = newBuffer(*r.gpu, 4096, &why);
    const float corners[16] = {-1, -1, .5f, 1, 1, -1, .5f, 1, -1, 1, .5f, 1, 1, 1, .5f, 1};
    const uint16_t order[6] = {0, 1, 2, 2, 1, 3};
    std::memcpy(data->contents(), corners, sizeof corners);
    std::memcpy(index->contents(), order, sizeof order);
    CoverGeometry g;
    g.vertices = data.get();
    g.indices = index.get();
    g.indexSize = 2;
    g.stride = 16;
    g.width = 256;
    g.height = 128;
    g.clip[2] = 255;
    g.clip[3] = 127;
    CHECK(cover::measure(g).full);
    g.baseVertex = -1;
    CHECK(!cover::measure(g).known);
    g.baseVertex = 0;
    g.verticesAt = 4096 - 48;   // (three vertices left of the four)
    CHECK(!cover::measure(g).known);
    // CoreAnimation's layers lie at z 0, the near plane itself, which is inside. Not a hair before it, and not a z that is
    // 0 only by rounding.
    g.verticesAt = 0;
    auto* v = static_cast<float*>(data->contents());
    for (unsigned i = 0; i < 4; ++i) v[4 * i + 2] = 0;
    CHECK(cover::measure(g).full);
    auto* m = v + 64;
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    std::memcpy(m, identity, sizeof identity);
    g.matrix = data.get();
    g.matrixAt = 256;
    CHECK(cover::measure(g).full);
    m[14] = -.001f;
    CHECK(!cover::measure(g).known);
    m[14] = -.25f;
    m[10] = .5f;
    for (unsigned i = 0; i < 4; ++i) v[4 * i + 2] = .5f;   // (.25 - .25)
    CHECK(!cover::measure(g).known);
}

// The model runs the real load/store, conditionals and IBs, and shades the
// scissored rows. The last rectangle overwrites every byte including alpha.
// Compare a late proof with a complete reference (the earlier load is real).
TEST(cover_load_late_overwrite_keeps_the_whole_picture_and_conditional_tiles) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (bool binned : {false, true}) for (bool one : {false, true}) {
        std::vector<uint8_t> image;
        for (bool enabled : {false, true}) {
            Rig r;
            constexpr unsigned W = 1080, H = 2400;
            auto t = target(r, W, H, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
            auto* dst = static_cast<uint8_t*>(t->contents());
            CHECK(dst);
            if (!dst) return;
            std::memset(dst, 0x38, t->bytesPerRow() * H);
            r.fake->setTestShadeRow([](uint8_t* v, uint32_t pixels, bool) {
                for (; pixels; --pixels, v += 4) {
                    v[0] = 0x31; v[1] = 0xd5; v[2] = 0xc2; v[3] = 0xff;
                }
            }, true);
            RenderPass pass;
            pass.color0 = t.get();
            auto cb = r.queue->commandBuffer();
            cb->setProfile(true);
            cb->enableSubmitCost(1);
            cb->setCover(enabled);
            cb->setGmem(true);
            cb->setGmemBinning(binned);
            std::string why;
            auto data = newBuffer(*r.gpu, 4096, &why);
            auto* v = static_cast<float*>(data->contents());
            for (unsigned i = one ? 3 : 0; i < 4; ++i) {
                coverQuad(v + i * 64, .25f);
                Bindings vs;
                vs.buffers = {{data.get(), 256u * i}};
                auto d = wholeDraw(6, W, H);
                if (i < 3) d.scissor = {0,0,64,64};
                CHECK(cb->draw(coverProgram(), pass, d, vs, {}));
            }
            cb->endRenderEncoder();
            coverQuad(v + 3 * 64); // grow only after the tiles are encoded
            cb->commit();
            cb->waitUntilCompleted();
            const auto& s = r.fake->stats();
            if (s.faults) std::printf("       %s\n", s.lastFault.c_str());
            CHECK(cb->status() == CommandBuffer::kCompleted);
            CHECK_EQ(s.faults, 0u);
            CHECK_EQ(cb->counts().tiles, 10u);
            CHECK_EQ(cb->counts().binnedPasses, unsigned(binned));
            CHECK_EQ(s.tileStores, 10u);
            CHECK_EQ(s.tileLoads, enabled ? 0u : 10u);
            CHECK_EQ(cb->counts().coverLoads, enabled ? 10u : 0u);
            CHECK_EQ(cb->counts().coverDropped, enabled && !one ? 3u : 0u);
            const auto& m = cb->submitCost()->passes[0];
            CHECK_EQ(m.tileLoad, unsigned(!enabled));
            CHECK_EQ(m.coverLoad, unsigned(!enabled));
            CHECK_EQ(m.tileStore, 1u);
            CHECK_EQ(unsigned(m.conditional), unsigned(binned));
            bool exact = true;
            if (!enabled) image.resize(size_t(W)*H*4);
            for (unsigned y = 0; y < H; ++y) {
                auto* actual = dst + y * t->bytesPerRow();
                auto* ref = image.data() + y * W * 4;
                if (!enabled) std::memcpy(ref, actual, W * 4);
                else exact &= !std::memcmp(ref, actual, W * 4);
                for (unsigned x = 0; x < W; ++x, actual += 4)
                    exact &= actual[0] == 0xc2 && actual[1] == 0xd5 && actual[2] == 0x31 && actual[3] == 0xff;
            }
            CHECK(exact);
        }
    }
}

// Proving a load-only candidate at draw zero must not consume the last
// slot for an overwrite later in the pass, even after an early proof.
TEST(cover_load_first_candidate_preserves_late_draw_budget) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (bool early : {false, true}) {
        Rig r;
        auto t = target(r);
        RenderPass pass;
        pass.color0 = t.get();
        auto cb = r.queue->commandBuffer();
        cb->setCover(true);
        cb->setGmem(true);
        std::string why;
        auto b = newBuffer(*r.gpu, 8192, &why);
        for (unsigned i = 0; i <= 16; ++i) {
            Bindings vs;
            vs.buffers = {{b.get(), 256u * i}};
            auto d = wholeDraw(6);
            if (!i && early) d.vertexBytes[0] = 96;
            coverQuad(static_cast<float*>(b->contents()) + i * 64, i == 16 || (!i && early) ? 1.f : .5f);
            CHECK(cb->draw(coverProgram(), pass, d, vs, {}));
        }
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().coverDropped, 16u);
        CHECK_EQ(cb->counts().coverLoads, unsigned(!early));
        CHECK_EQ(r.fake->stats().tileLoads, 0u);
        CHECK_EQ(r.fake->stats().draws, 1u);
    }
}

TEST(cover_load_only_c0_event_headers_change_even_inside_predicates) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    Rig r;
    auto c0 = target(r, 768, 512), c1 = target(r, 768, 512);
    RenderPass pass;
    pass.color0 = c0.get();
    pass.more[0].texture = c1.get();
    render::GmemPlan plan;
    CHECK(render::gmemPlan(pass, &plan, nullptr));
    CHECK(plan.tiles() > 1 && cover::wholeLoad(pass, plan));
    for (bool bin : {false, true}) {
        pm4::Stream s, ref;
        std::vector<pm4::Packet> loads;
        render::Options o;
        o.gmemBinning = bin;
        auto encode = [&](pm4::Stream& out, std::vector<pm4::Packet>* events) {
            render::encodeGmem(out, pass, plan, {{0x200000u, 4u}}, 0x300000u, o, 3, 3, true,
                               0, nullptr, bin ? 0x400000u : 0, 0, events);
        };
        encode(ref, nullptr);
        encode(s, &loads);
        CHECK(s.words() == ref.words());
        CHECK_EQ(loads.size(), plan.tiles());
        if (loads.size() < 2) return;
        auto bad = loads;
        ++bad.back().at; // malformed final entry must leave the first one intact
        CHECK(!cover::omitLoads(s, bad));
        CHECK(s.words() == ref.words());
        auto expected = ref.words();
        for (const auto& p : loads) expected[p.at] = pm4::type7(pm4::kNop, 1);
        CHECK(cover::omitLoads(s, loads));
        CHECK(s.words() == expected);
    }
    auto part = plan;
    --part.area[2];
    CHECK(!cover::wholeLoad(pass, part));
    CHECK(render::gmemPlan(pass, &part, nullptr, 1));
    CHECK_EQ(part.unplanned, 2u);
    CHECK(!cover::wholeLoad(pass, part));
    part = plan;
    part.dead = 2;
    CHECK(!cover::wholeLoad(pass, part));
    pass.more[0].resolve = c1.get();
    CHECK(!cover::wholeLoad(pass, plan));
}

TEST(cover_load_no_partial_proofs_no_spills_and_no_other_attachments) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    enum Trial { Scissor, ShortWindow, LastGranule, Msaa, Resolve, Likely, Dead, Retained, EarlierMrt, LaterMrt };
    for (Trial which : {Scissor, ShortWindow, LastGranule, Msaa, Resolve, Likely, Dead, Retained, EarlierMrt, LaterMrt}) {
        Rig r;
        const bool ms = which == Msaa || which == Resolve;
        const unsigned H = which == LastGranule ? 63 : 64;
        const unsigned W = which == ShortWindow ? 48 : 64;
        auto t = ms ? msTarget(r) : target(r, 64, H);
        auto aux = target(r, W, H);
        RenderPass pass;
        pass.color0 = t.get();
        if (which == Resolve) pass.resolve = aux.get();
        if (which == ShortWindow || which == Likely || which == Dead || which == Retained || which == EarlierMrt || which == LaterMrt)
            pass.more[0].texture = aux.get();
        if (which == Dead || which == Retained) pass.more[0].store = StoreAction::kDontCare;
        auto cb = r.queue->commandBuffer();
        cb->setProfile(true);
        cb->enableSubmitCost(1);
        cb->setGmem(true);
        cb->setCover(true);
        if (which == Likely || which == Dead || which == Retained) {
            cb->setGmemMinDraws(1);
            r.queue->noteTouched(render::tuneKeyOf(pass), 0, which == Retained ? 3 : 1);
        }
        std::string why;
        auto data = newBuffer(*r.gpu, 4096, &why);
        float* v = static_cast<float*>(data->contents());
        coverQuad(v, .5f);
        coverQuad(v + 64);
        Bindings b;
        b.buffers = {{data.get(), 0}};
        const Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "both"};
        auto p = coverProgram();
        if (ms) p.samples = 4;
        auto d = wholeDraw(6, W, H);
        if (which == EarlierMrt) CHECK(cb->draw(mrt, pass, d, {}, {}));
        CHECK(cb->draw(p, pass, d, b, {}));
        if (which == Scissor) d.scissor = {1, 0, W - 1, H};
        b.buffers[0].offset = 256;
        CHECK(cb->draw(p, pass, d, b, {}));
        if (which == LaterMrt) CHECK(cb->draw(mrt, pass, d, {}, {}));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(r.fake->stats().faults, 0u);
        const auto n = cb->counts().tiles;
        if (which == ShortWindow) {
            // A smaller attached image already forces the sysmem path.
            CHECK(has(cb->gmemRefusal(), "not the window's size"));
            CHECK_EQ(n, 0u);
            CHECK_EQ(r.fake->stats().tileLoads, 0u);
            CHECK_EQ(cb->counts().coverLoads, 0u);
            CHECK_EQ(cb->counts().coverDropped, 0u);
            continue;
        }
        CHECK(n > 0);
        // A retained DontCare attachment still has its bin. This case has
        // no auxiliary writes, so the full plan may drop the c0 load.
        if (which == Retained) {
            CHECK_EQ(cb->submitCost()->passes[0].tileLoad, 0u);
            CHECK_EQ(r.fake->stats().tileLoads, 0u);
            CHECK_EQ(cb->counts().coverLoads, n);
            continue;
        }
        const auto mask = which == LaterMrt ? 2u : which == EarlierMrt ? 3u : 1u;
        CHECK_EQ(cb->submitCost()->passes[0].tileLoad, mask);
        CHECK_EQ(r.fake->stats().tileLoads, which == EarlierMrt ? 2*n : n);
        CHECK_EQ(cb->counts().coverLoads, which == LaterMrt ? n : 0u);
    }
}

TEST(cover_load_appended_stream_rebases_only_the_childs_loads) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    Rig r;
    auto a = target(r), b = target(r);
    auto main = r.queue->commandBuffer(), child = r.queue->commandBuffer();
    std::string why;
    auto data = newBuffer(*r.gpu, 4096, &why);
    auto* v = static_cast<float*>(data->contents());
    for (bool second : {false, true}) {
        RenderPass pass;
        pass.color0 = second ? b.get() : a.get();
        auto& cb = second ? child : main;
        cb->setCover(true);
        cb->setGmem(true);
        Bindings vs;
        vs.buffers = {{data.get(), second ? 256u : 0u}};
        coverQuad(v + (second ? 64 : 0), .5f);
        CHECK(cb->draw(coverProgram(), pass, wholeDraw(6), vs, {}));
    }
    CHECK(main->append(*child));
    coverQuad(v + 64);
    main->commit();
    main->waitUntilCompleted();
    CHECK(main->status() == CommandBuffer::kCompleted);
    CHECK_EQ(r.fake->stats().faults, 0u);
    CHECK_EQ(r.fake->stats().tileLoads, 1u);
    CHECK_EQ(r.fake->stats().tileStores, 2u);
    CHECK_EQ(main->counts().coverLoads, 1u);
}

// (Bo::writers) counted from the first recorded write of a command buffer to its end, once each: what the GPU wrote and
// finished is settled, whether it was committed, thrown away or appended to another.
TEST(memory_is_settled_when_its_writers_have_finished) {
    Rig r;
    std::string why;
    auto a = newBuffer(*r.gpu, 4096, &why), b = newBuffer(*r.gpu, 4096, &why);
    CHECK_EQ(b->bo().writers(), 0u);
    {
        auto cb = r.queue->commandBuffer();
        CHECK(cb->copy(*a, 0, *b, 0, 256));
        CHECK(cb->copy(*a, 0, *b, 256, 256));
        CHECK_EQ(b->bo().writers(), 1u);
        CHECK_EQ(a->bo().writers(), 0u);
        cb->commit();
        cb->waitUntilCompleted();
        CHECK_EQ(b->bo().writers(), 0u);
    }
    CHECK_EQ(b->bo().writers(), 0u);
    {
        auto cb = r.queue->commandBuffer();
        CHECK(cb->copy(*a, 0, *b, 0, 256));
        CHECK_EQ(b->bo().writers(), 1u);
    }
    CHECK_EQ(b->bo().writers(), 0u);   // (never committed)
    for (bool both : {false, true}) {
        auto parent = r.queue->commandBuffer(), child = r.queue->commandBuffer();
        if (both) CHECK(parent->copy(*a, 0, *b, 0, 256));
        CHECK(child->copy(*a, 0, *b, 256, 256));
        CHECK_EQ(b->bo().writers(), both ? 2u : 1u);
        CHECK(parent->append(*child));
        CHECK(b->bo().writers() >= 1u);
        child.reset();
        CHECK(b->bo().writers() >= 1u);
        parent->commit();
        parent->waitUntilCompleted();
        CHECK_EQ(b->bo().writers(), 0u);
    }
}

// (setCoverPart) a draw goes when any one later solid draw of its pass covers it, wherever it is. Nested plates of one rectangle
// at fractional edges, a smaller one under a larger, and only those: every case that leaves a pixel of the lower one keeps it.
TEST(cover_hides_a_plate_under_any_later_one_that_covers_it) {
    struct Quad { float x0, y0, x1, y1; };   // (in the target's pixels)
    enum Kind { solid, blend, many, effect };
    struct Case { const char* name; Quad low, high; Kind lowKind, highKind; unsigned between; bool goes; };
    const Case cases[] = {
        {"the same rectangle, edges between the pixels", {101.4f, 203.37f, 700.6f, 900.41f}, {101.4f, 203.37f, 700.6f, 900.41f}, solid, solid, 0, true},
        {"smaller under larger", {120, 220, 600, 800}, {101.4f, 203.37f, 700.6f, 900.41f}, solid, solid, 1, true},
        {"a blended picture under a solid plate", {120, 220, 600, 800}, {100, 200, 700, 900}, blend, solid, 1, true},
        {"larger under smaller", {100, 200, 700, 900}, {120, 220, 600, 800}, solid, solid, 0, false},
        {"one column out", {99, 200, 700, 900}, {100, 200, 700, 900}, solid, solid, 0, false},
        {"one row out", {100, 200, 700, 901}, {100, 200, 700, 900}, solid, solid, 0, false},
        {"an edge that differs by less than a pixel and may take one more column", {100.45f, 200, 700, 900}, {100.55f, 200, 700, 900}, solid, solid, 0, false},
        {"beside it", {10, 20, 60, 90}, {100, 200, 700, 900}, solid, solid, 0, false},
        {"under a blended one", {120, 220, 600, 800}, {100, 200, 700, 900}, solid, blend, 0, false},
        {"two rectangles in one draw", {120, 220, 600, 800}, {100, 200, 700, 900}, many, solid, 0, false},
        {"something with another effect between them", {120, 220, 600, 800}, {100, 200, 700, 900}, solid, solid, 9, false},
    };
    const uint32_t w = 1080, h = 2400;
    const auto put = [&](float* v, const Quad& q) {
        const auto x = [&](float p) { return p / w * 2 - 1; };
        const auto y = [&](float p) { return 1 - p / h * 2; };
        const float at[6][2] = {{x(q.x0), y(q.y0)}, {x(q.x1), y(q.y0)}, {x(q.x0), y(q.y1)}, {x(q.x1), y(q.y0)}, {x(q.x1), y(q.y1)}, {x(q.x0), y(q.y1)}};
        for (const auto& p : at) *v++ = p[0], *v++ = p[1], *v++ = 0, *v++ = 1;
    };
    for (const Case& c : cases) for (unsigned mode : {0u, 1u, 2u}) for (bool part : {false, true}) {
        const bool tile = mode > 0, dual = mode == 2;
        Rig r;
        auto t = target(r, w, h, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
        RenderPass a;
        a.color0 = t.get();
        a.load = LoadAction::kLoad;
        auto cb = r.queue->commandBuffer();
        cb->setCover(true);
        cb->setCoverPart(part);
        cb->setGmem(tile);
        if (dual) cb->setGmemMinDraws(32);
        std::string why;
        auto data = newBuffer(*r.gpu, 8192, &why), effectData = newBuffer(*r.gpu, 4096, &why);
        auto* v = static_cast<float*>(data->contents());
        unsigned n = 0;
        const auto draw = [&](const Quad& q, Kind kind) {
            Program p = coverProgram();
            if (kind == blend) p.blend.enabled = true, p.blend.dstRgb = 1;
            Bindings vs, fs;
            vs.buffers = {{data.get(), 512 * n}};
            put(v + 128 * n, q);
            if (kind == many) put(v + 128 * n + 24, {800, 1000, 900, 1100});
            if (kind == effect) {
                p.fs.k.numSsbos = p.fs.k.numIbos = 1;
                p.ssboWrites = 2;
                fs.buffers = {{effectData.get(), 0}};
            }
            CHECK(cb->draw(p, a, wholeDraw(kind == many ? 12 : 6, w, h), vs, fs));
            n++;
        };
        draw(c.low, c.lowKind);
        if (c.between) draw({110, 210, 500, 600}, c.between == 9 ? effect : blend);
        draw(c.high, c.highKind);
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        // (the blended one between them lies under the upper plate as well)
        const unsigned expected = part && c.goes && a6xx::kChipId == 0x06050002u ? 1 + (c.between == 1) : 0;
        if (cb->counts().coverHidden != expected) std::fprintf(stderr, "       %s, mode %u: %u hidden, %u expected\n", c.name, mode, cb->counts().coverHidden, expected);
        CHECK_EQ(cb->counts().coverHidden, expected);
        CHECK_EQ(cb->counts().coverDropped, 0u);
        if (!tile || dual) CHECK_EQ(r.fake->stats().draws, n - expected);
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

// (metal_cover) a kernel's constants and a stage that only reads its device buffer leave the memory they lie in settled;
// the slot a kernel declares, and a stage with a store, do not. Without metal_cover every one of them counts as written.
TEST(memory_only_read_by_kernels_and_stages_stays_settled) {
    Rig r;
    std::string why;
    auto out = newBuffer(*r.gpu, 4096, &why), shared = newBuffer(*r.gpu, 4096, &why);
    const uint32_t groups[3] = {16, 1, 1}, local[3] = {64, 1, 1};
    for (bool on : {false, true}) {
        auto cb = r.queue->commandBuffer();
        cb->setCover(on);
        CHECK(cb->dispatch(kernels::fill_id_air, groups, local, {Binding{out.get(), 0}, Binding{shared.get(), 256}}));
        CHECK_EQ(out->bo().writers(), 1u);
        CHECK_EQ(shared->bo().writers(), on ? 0u : 1u);
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(out->bo().writers(), 0u);
        CHECK_EQ(shared->bo().writers(), 0u);
    }
    // the declared slot in the shared memory itself, and a kernel that says nothing of its slots
    for (bool named : {true, false}) {
        auto cb = r.queue->commandBuffer();
        cb->setCover(true);
        Kernel k = kernels::fill_id_air;
        if (!named) k.numSsbos = 2, k.numIbos = 2;
        CHECK(cb->dispatch(k, groups, local, {Binding{named ? shared.get() : out.get(), 0}, Binding{named ? out.get() : shared.get(), 0}}));
        CHECK_EQ(shared->bo().writers(), 1u);
    }
    // a fragment stage with a device buffer: read only as the compiler found (ssboWrites), or with a store
    auto t = target(r);
    for (bool on : {false, true}) for (unsigned writes : {0u, 1u, 2u, 3u}) {
        Program p = flatProgram();
        p.fs.k.numSsbos = p.fs.k.numIbos = 1;
        p.ssboWrites = uint8_t(writes);
        RenderPass pass{};
        pass.color0 = t.get();
        pass.load = LoadAction::kLoad;
        Bindings fsb;
        fsb.buffers = {Binding{shared.get(), 0}};
        auto cb = r.queue->commandBuffer();
        cb->setCover(on);
        CHECK(cb->draw(p, pass, wholeDraw(6), Bindings{}, fsb));
        CHECK_EQ(shared->bo().writers(), !on || (writes & 2) ? 1u : 0u);
    }
}

TEST(cover_matrix_bounds_effects_and_aliases) {
    Rig r;
    auto dst = target(r);
    RenderPass a;
    a.color0 = dst.get();
    auto p = coverProgram();
    p.vs.cover = {CoverPosition::Matrix, 0, 2, 0, 16};
    p.vertexDescriptor.attributes[0] = {VertexFormat::kFloat4, 0, 1};
    p.vertexDescriptor.layouts[1].stride = 16;
    auto d = wholeDraw(6);
    std::string why;
    auto vb = newBuffer(*r.gpu, 4096, &why);
    Bindings b;
    b.buffers = {{}, {vb.get(), 256}, {vb.get(), 512}};
    float* q = (float*)vb->contents() + 64;
    auto* mat = (float*)vb->contents() + 132;
    std::memset(mat, 0, 64);
    for (unsigned i = 0; i < 4; i++) mat[5*i] = 1;
    d.vertexBytes[1] = 96;
    d.vertexBytes[2] = 80;
    coverQuad(q);
    CHECK(cover::project(p,a,d,b,{}).full);
    CHECK(cover::harmless(p,a,d,{}));
    CHECK(cover::opaque(p,a,b,{}));
    coverQuad(q,0,0);
    CHECK_EQ(cover::project(p,a,d,b,{}).pixels, 1024u);
    coverQuad(q);
    CHECK(!cover::project(p,a,d,b,{{&vb->bo(),true},{&vb->bo(),false}}).known);
    vb->setGpuOnly(true);
    CHECK(!cover::project(p,a,d,b,{}).known);
    vb->setGpuOnly(false);
    mat[0] = NAN;
    CHECK(!cover::project(p,a,d,b,{}).known);
    mat[0] = 1;
    mat[15] = 0;
    CHECK(!cover::project(p,a,d,b,{}).known);
    mat[15] = 1;
    auto bad = d;
    bad.vertexBytes[2] = 79;
    CHECK(!cover::project(p,a,bad,b,{}).known);
    bad = d; bad.cullMode = 2;
    CHECK(!cover::project(p,a,bad,b,{}).known);
    bad = d; bad.instanceCount = 2;
    CHECK(!cover::project(p,a,bad,b,{}).known);
    auto aux = target(r);
    auto mrt = a;
    mrt.more[0].texture = aux.get();
    CHECK(cover::harmless(p,mrt,d,{}));
    auto writer = p;
    writer.fs.numColorOutputs = 2;
    writer.fs.colorRegid[1] = 4;
    CHECK(!cover::harmless(writer,mrt,d,{}));
    auto altered = p;
    altered.vs.clipMask = 1;
    CHECK(!cover::project(altered,a,d,b,{}).known);
    for (int i = 0; i < 10; ++i) {
        auto x = a; auto y = p; auto z = d;
        switch (i) {
            case 0: x.depth = dst.get(); break;
            case 1: x.stencil = dst.get(); break;
            case 2: x.more[0].texture = dst.get(); break;
            case 3: y.samples = 4; break;
            case 4: y.vs.k.numSsbos = 1; break;
            case 5: y.fs.k.numTextureSlots = 1; y.fs.k.textures[0].kind = kTexImage; break;
            case 6: z.visibilityMode = 1; break;
            case 7: z.indirect = vb.get(); break;
            case 8: z.depth.write = true; break;
            case 9: x.resolve = dst.get(); break;
        }
        CHECK(!cover::harmless(y,x,z,{}));
    }
    for (int i = 0; i < 7; ++i) {
        auto y = p;
        Bindings fs;
        switch (i) {
            case 0: y.fs.fbRead = true; break;
            case 1: y.fs.writesSmask = true; break;
            case 2: y.fs.sampleMaskRegid = 0; break;
            case 3: y.fs.dualSrcBlend = true; break;
            case 4: y.fs.writesPos = true; break;
            case 5: fs.textures.push_back(dst.get()); break;
            case 6: fs.buffers.push_back({dst->buffer().get(),0}); break;
        }
        CHECK(!cover::opaque(y,a,b,fs));
    }
}

// Profiling is a diagnostic, not a different choice of pass or coverage.
// Both IB1 and IB2 are captured. Fake counters advance by one per read.
namespace {
std::vector<std::string> sampleLines;
std::vector<uint8_t> sampleFrame(unsigned nth, unsigned window, bool heavy, bool tiled, bool capture,
                                 unsigned clock = 0, uint32_t* waits = nullptr, unsigned inputs = 0) {
    sampleLines.clear();
    FILE* file = capture ? std::tmpfile() : nullptr;
    CHECK(!capture || file);
    Rig r(file);
    unsigned w = tiled ? 1080 : 256, h = tiled ? 2400 : 128;
    auto tex = target(r, w, h, kTextureUsageRenderTarget | kTextureUsageRead, PixelFormat::kBGRA8Unorm);
    auto* pixels = static_cast<uint8_t*>(tex->contents());
    std::memset(pixels, 0x38, tex->bytesPerRow() * h);
    r.fake->setTestShadeRow([](uint8_t* p, uint32_t n, bool) {
        std::memset(p, 0xa7, n * 4);
    }, true);
    std::string why;
    auto data = newBuffer(*r.gpu, 4096, &why);
    auto padding = newBuffer(*r.gpu, 4096, &why);
    auto cb = r.queue->commandBuffer();
    cb->setProfile(true);
    if (clock) cb->setPassClock(nth, window, clock == 2);
    else if (inputs != 1) cb->setGlass(nth, window, inputs == 2);
    cb->enableSubmitCost(1);
    cb->setCover(true);
    cb->setGmem(true);
    cb->setGmemBinning(tiled);
    if (!tiled) cb->setGmemMinDraws(32); // dual recorder chooses sysmem
    RenderPass pass;
    pass.color0 = tex.get();
    auto* v = static_cast<float*>(data->contents());
    for (unsigned i = 0; i < 3; ++i) {
        coverQuad(v + i*64, .25f);
        Bindings vs;
        vs.buffers = {{data.get(), 256u*i}};
        auto d = wholeDraw(6, w, h);
        if (i != 2) d.scissor = {0,0,64,64};
        auto program = coverProgram();
        if (inputs && i == 2) program.fs.fbRead = 1;
        CHECK(cb->draw(program, pass, d, vs, {}));
    }
    cb->endRenderEncoder();
    coverQuad(v + 128);
    if (heavy) for (unsigned i = 0; i < 410; ++i) CHECK(cb->fill(*padding, 0, 256, 0x41));
    CHECK_EQ(cb->streamWords() >= 28000, heavy);
    cb->commit();
    cb->waitUntilCompleted();
    if (r.fake->stats().faults) std::fprintf(stderr, "%s\n", r.fake->stats().lastFault.c_str());
    CHECK_EQ(cb->status(), CommandBuffer::kCompleted);
    CHECK_EQ(cb->counts().coverDropped, inputs ? 0u : 2u);
    CHECK_EQ(cb->counts().binnedPasses, unsigned(tiled));
    CHECK_EQ(cb->counts().tiles, tiled ? 10u : inputs ? 1u : 0u);
    auto log = [](const char* s) { sampleLines.emplace_back(s); };
    if (waits) *waits = r.fake->stats().waitsForIdle;
    if (clock) cb->logPassClock(log);
    else cb->logGlass(log);
    std::vector<uint8_t> result;
    if (file) {
        std::fflush(file);
        result.resize(std::ftell(file));
        std::rewind(file);
        CHECK_EQ(std::fread(result.data(), 1, result.size(), file), result.size());
        std::fclose(file);
    } else {
        for (unsigned y = 0; y < h; ++y) {
            const uint8_t* row = pixels + y * tex->bytesPerRow();
            result.insert(result.end(), row, row + 4*w);
        }
    }
    return result;
}
} // namespace

TEST(pass_clock_preserves_ib1_at_edges_and_pixels_in_both_detail_routes) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    const auto& lines = sampleLines;
    sampleFrame(1,1,false,false,false,2);
    CHECK(lines.empty());
    for (unsigned tile : {0u, 1u}) {
        auto stream = sampleFrame(0,1+tile,true,tile,true);
        CHECK(stream == sampleFrame(1,1+tile,true,tile,true,1));
        CHECK_EQ(lines.size(), 4u);
        if (lines.size() == 4) {
            CHECK(lines[0].find(" parts=0 cuts=0 ") != std::string::npos);
            CHECK(lines[1].find(tile ? " t=10 " : " t=0 ") != std::string::npos);
            CHECK(lines[1].find(tile ? " ib=11 " : " ib=0 ") != std::string::npos);
        }
        uint32_t before = 0, after = 0;
        auto pixels = sampleFrame(0,1+tile,true,tile,false,0,&before);
        CHECK(pixels == sampleFrame(2,1+tile,true,tile,false,2,&after));
        CHECK(before && before == after);
        CHECK_EQ(lines.size(), 5u);
        if (lines.size() != 5) continue;
        CHECK(lines[0].find(" parts=1 cuts=") != std::string::npos);
        CHECK(lines[1].find(" d=3 ") != std::string::npos);
        CHECK(lines[2].find(" pass=0 dual=") != std::string::npos);
        if (tile) CHECK(lines[1].find(" cond=0!") == std::string::npos);
        CHECK(lines[3].find(tile ? " bin=1 " : " bin=0 ") != std::string::npos);
        CHECK(lines[3].find(tile ? " load=10 " : " load=0 ") != std::string::npos);
        CHECK(lines[3].find(tile ? " draw=10 " : " draw=1 ") != std::string::npos);
        CHECK(lines[3].find(tile ? " store=10 " : " store=0 ") != std::string::npos);
        CHECK(lines[3].find(" cache=0!") == std::string::npos);
        CHECK(lines[4].find(" end=1!") != std::string::npos);
    }
}

TEST(glass_only_samples_heavy_submissions_and_preserves_binning_and_culling) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    const auto& lines = sampleLines;
    auto run = [](unsigned nth, unsigned window, bool heavy, bool tiled, bool capture) {
        return sampleFrame(nth,window,heavy,tiled,capture);
    };
    auto off = run(0,1,true,false,true);
    CHECK(lines.empty());
    run(2,1,false,false,false);
    CHECK(lines.empty());
    CHECK(off == run(2,1,true,false,true));
    CHECK(lines.empty());
    for (bool tile : {false, true}) {
        unsigned nth = tile ? 1 : 2, window = tile ? 2 : 1;
        auto reference = run(0,window,true,tile,false);
        CHECK(reference == run(nth,window,true,tile,false));
        CHECK_EQ(lines.size(), 6u);
        if (lines.size() != 6) {
            for (const auto& s : lines) std::fprintf(stderr, "%s\n", s.c_str());
            continue;
        }
        CHECK(lines[0].find("=begin words=") != std::string::npos);
        CHECK(lines[1].find("=id=0 w=") != std::string::npos);
        for (unsigned i = 2; i < 4; ++i) CHECK(lines[i].find(" hit=0 ") != std::string::npos);
        CHECK(lines[4].find(tile ? " G=10 hit=10 " : " G=0 hit=1 ") != std::string::npos);
        CHECK(lines[4].find(tile ? " t=10 c=30 " : " t=1 c=3 ") != std::string::npos);
        CHECK(lines[5].find("=end bad=0!") != std::string::npos);
    }
    CHECK(off == run(2,1,true,false,true));
    CHECK(lines.empty()); // a third heavy frame does not consume another sample
}

// Full IB comparison, including the colour write/read dependency. No other
// event, wait, or register write can disappear with the two Z events.
#if defined(ARCTURUS_ENGINE_MESA) && ARCTURUS_ENGINE_CHIP == 650
TEST(small_clear_never_exposes_dirty_colour_to_a_sample_through_an_alias) {
    for (bool late : {false, true}) {
        Rig r;
        auto t = target(r, 256, 320);
        auto p = clearPass(t.get(), .25, .5, .75, 1.);
        auto cb = r.queue->commandBuffer();
        cb->setGmem(false);
        Sampler s = nearestClamp();
        Bindings fs;
        fs.textures = {t.get()};
        fs.samplers = {&s};
        arcturus_engine_set_small_clear(1);
        if (late) {
            CHECK(cb->draw(flatProgram(), p, wholeDraw(6, 256, 320), {}, {}));
            p.load = LoadAction::kLoad;
        }
        bool ok = cb->draw(texProgram(), p, wholeDraw(6, 256, 320), {}, fs);
        arcturus_engine_set_small_clear(0);
        CHECK(ok);
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        CHECK_EQ(cb->counts().smallHeads, unsigned(late));
        CHECK_EQ(cb->counts().passes, late ? 2u : 1u);
        CHECK_EQ(r.fake->stats().fills, unsigned(!late));
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

#endif

TEST(pass_trim_leaves_the_sysmem_colour_dependency_intact) {
    using namespace a6xx;
    enum Shape { chain, clear, large, depthFirst, depthNext, mrt, merged, tiled, noLrzTail };
    static std::vector<uint32_t> main;
    for (Shape shape : {chain, clear, large, depthFirst, depthNext, mrt, merged, tiled, noLrzTail}) {
        std::vector<uint32_t> ref;
        std::vector<uint8_t> pixels[2];
        for (int on : {0, 1}) {
            Rig r;
            auto a = target(r), b = target(r, shape == large ? 449 : 64), z = depthTarget(r), aux = target(r);
            RenderPass p, q;
            p.color0 = a.get();
            q.color0 = b.get();
            if (shape == clear) p.load = q.load = LoadAction::kClear;
            if (shape == depthFirst) p.depth = z.get();
            if (shape == depthNext) q.depth = z.get();
            if (shape == mrt) {
                q.more[0].texture = aux.get();
                q.more[0].load = LoadAction::kClear;
            }
            Sampler s = nearestClamp();
            Bindings fs;
            fs.textures = {a.get()};
            fs.samplers = {&s};
            render::Options opt;
            opt.tailLrzFlush = shape != noLrzTail;
            arcturus_engine_set_pass_trim(on);
            auto cb = r.queue->commandBuffer();
            cb->setGmem(shape == tiled);
            cb->setPassMerge(shape == merged);
            CHECK(cb->draw(flatProgram(), p, wholeDraw(), {}, {}, opt));
            CHECK(cb->draw(texProgram(), q, wholeDraw(6, b->width(), b->height()), {}, fs));
            main.clear();
            streamDump = [](const char* row) {
                int start = 0;
                std::sscanf(row, "aib %*u 0 %*x %*u %*u%n", &start);
                if (!start) return;
                unsigned word;
                int consumed;
                for (row += start; std::sscanf(row, " %x%n", &word, &consumed) == 1; row += consumed) main.push_back(word);
            };
            cb->commit();
            cb->waitUntilCompleted();
            streamDump = nullptr;
            arcturus_engine_set_pass_trim(0);
            CHECK(cb->status() == CommandBuffer::kCompleted);
            CHECK_EQ(r.fake->stats().faults, 0u);
            CHECK_EQ(cb->counts().passes, 2u);
            CHECK(!main.empty());
            pixels[on].resize(b->width() * b->height() * 4);
            CHECK(b->read(0, 0, b->width(), b->height(), pixels[on].data(), b->width() * 4, nullptr));
            if (!on) ref = main;
        }
        CHECK(pixels[0] == pixels[1]);
        if (ARCTURUS_ENGINE_CHIP == 650 && (shape == chain || shape == clear || shape == mrt)) {
            unsigned heads = 0, trims = 0;
            std::vector<uint32_t> want;
            for (size_t i = 0; i < ref.size();) {
                const pm4::Header h = pm4::decode(ref[i]);
                const size_t end = i + 1 + h.count;
                if (end > ref.size()) { CHECK(false); return; }
                if (h.kind == pm4::Header::kCommand && h.opcode == CP_EVENT_WRITE && h.count == 1 &&
                    ref[i+1] == eventWrite0(PC_CCU_INVALIDATE_COLOR, false) && i + 8 <= ref.size() &&
                    ref[i+2] == pm4::type7(CP_EVENT_WRITE, 1) && ref[i+3] == eventWrite0(PC_CCU_INVALIDATE_DEPTH, false)) {
                    if (++heads == 2) {
                        CHECK_EQ(ref[i+5], eventWrite0(CACHE_INVALIDATE, false));
                        CHECK_EQ(ref[i+7], eventWrite0(LRZ_FLUSH, false));
                        want.insert(want.end(), ref.begin() + i, ref.begin() + i + 2);
                        want.insert(want.end(), ref.begin() + i + 4, ref.begin() + i + 6);
                        i += 8;
                        ++trims;
                        continue;
                    }
                }
                want.insert(want.end(), ref.begin() + i, ref.begin() + end);
                i = end;
            }
            CHECK_EQ(trims, 1u);
            CHECK(main == want);
        } else CHECK(main == ref);
    }
}

TEST(input_probe_measures_corner_and_diagonal_ulp) {
    using input_probe::measure;
    const float sq[6][2] = {{0,0},{1,0},{1,1},{-0.f,0},{1,1},{0,1}};
    const float zero[6] = {};
    auto e = measure(sq, zero);
    CHECK(e.valid && e.constant && e.affine && !e.corner16 && !e.corner32 && !e.diagonal16 && !e.diagonal32);

    const float signedZero[] = {0,-0.f,0,-0.f,0,0};
    e = measure(sq, signedZero);
    CHECK(e.valid && !e.constant && e.affine && !e.corner32 && !e.diagonal32);

    // AC shared. D perturbed by exactly one float ULP. Test both windings
    // and every cyclic rotation of both triangles, also with ABC second.
    const float one = 1 + 0x1p-23f;
    const float step[] = {1,1,1,1,1,one};
    int order[6] = {0,1,2,3,4,5};
    for (int flip = 0; flip < 2; ++flip) {
        do {
            do {
                float p[6][2], v[6];
                for (int i = 0; i < 6; ++i) {
                    const int j = order[(i + 3 * flip) % 6];
                    p[i][0] = sq[j][0];
                    p[i][1] = sq[j][1];
                    v[i] = step[j];
                }
                e = measure(p, v);
                CHECK(e.valid && !e.affine && !e.constant);
                CHECK(e.corner32 == 1 && e.corner16 == 0x1p-13);
                CHECK(e.diagonal32 == .5 && e.diagonal16 == 0x1p-14);
            } while (std::next_permutation(order + 3, order + 6));
        } while (std::next_permutation(order, order + 3));
    }

    const float mismatch[] = {1,1,1,one,1,1};
    e = measure(sq, mismatch);
    CHECK(e.valid && !e.affine && !e.constant && e.corner32 == 1 && e.diagonal32 == .5);
    const float cancel[] = {1,1,1,one,1 - 0x1p-23f,1};
    e = measure(sq, cancel);
    CHECK(e.valid && !e.affine && e.corner32 == 2 && !e.diagonal32);

    const float trap[6][2] = {{0,0},{1,0},{2,1},{0,0},{2,1},{0,1}};
    float plane[] = {1,3,8,1,8,4};  // 1 + 2x + 3y
    e = measure(trap, plane);
    CHECK(e.valid && !e.constant && e.affine && !e.corner32 && !e.diagonal32);
    plane[5] += 0x1p-21f;
    e = measure(trap, plane);
    CHECK(e.valid && !e.affine && e.corner32 == 1 && e.diagonal32 == 2./3);
    const float skew[6][2] = {{0,0},{3,1},{4,3},{0,0},{4,3},{1,2}};
    const float linear[] = {0,5,5,0,5,0};  // 2x - y
    CHECK(measure(skew, linear).affine);

    const float tiny = std::numeric_limits<float>::denorm_min();
    const float huge = std::numeric_limits<float>::max();
    const float low[] = {0,0,0,0,0,tiny};
    e = measure(sq, low);
    CHECK(!e.affine && e.corner32 == 1 && e.diagonal32 == .5);
    CHECK(e.corner16 == 0x1p-125 && e.diagonal16 == 0x1p-126);
    const float high[] = {huge,huge,huge,huge,huge,std::nextafter(huge, 0.f)};
    e = measure(sq, high);
    CHECK(!e.affine && e.corner32 == 1 && e.diagonal32 == .5);
    CHECK(e.corner16 == 0x1p99 && e.diagonal16 == 0x1p98);
    const float below[] = {2,1,-tiny,2,-tiny,0}; // exact AC midpoint just below 1
    e = measure(sq, below);
    CHECK(e.diagonal32 == 0x1p23 && e.diagonal16 == 0x1p10);
    const float loss[] = {huge,huge,tiny,huge,tiny,0};
    for (float w : {tiny, huge}) {
        const float box[6][2] = {{0,0},{w,0},{w,w},{0,0},{w,w},{0,w}};
        e = measure(box, loss);
        CHECK(e.valid && !e.affine && e.corner32 == 1 && e.diagonal32 > 0);
        const float exact[] = {huge,huge,tiny,huge,tiny,tiny};
        CHECK(measure(box, exact).affine);
    }

    // Area terms cancel after adding very distant vertices. The first
    // triangle is the zero plane, so the corner error is exactly one.
    const float thin[6][2] = {{0,0x1p-24f},{1,0x1p-24f},{0x1p54f,1},
                              {0x1p54f,1},{0,0x1p-24f},{-1,1}};
    const float unit[] = {0,0,0,0,0,1};
    e = measure(thin, unit);
    CHECK(e.valid && !e.affine && e.corner16 == 1024 && e.corner32 == 8388608);

    float bad[6][2] = {{0,0},{1,0},{1,1},{0,0},{1,1},{0,0}};
    CHECK(!measure(bad, zero).valid); // degenerate
    bad[5][0] = 1;
    CHECK(!measure(bad, zero).valid); // duplicate triangle
    bad[5][0] = .5f;
    CHECK(!measure(bad, zero).valid); // same side
    bad[5][1] = .5f;
    CHECK(!measure(bad, zero).valid); // collinear
    bad[5][0] = -1;
    bad[5][1] = -.5f;
    CHECK(!measure(bad, zero).valid); // concave
    bad[5][1] = 1;
    bad[3][0] = .25f;
    CHECK(!measure(bad, zero).valid); // single shared point
    bad[3][0] = std::numeric_limits<float>::infinity();
    CHECK(!measure(bad, zero).valid);
    plane[2] = std::numeric_limits<float>::quiet_NaN();
    CHECK(!measure(sq, plane).valid);
}

TEST(input_probe_checks_the_link_and_reads_indexed_attributes_only_at_submission) {
    Rig r;
    auto dst = target(r,1080,2400,kTextureUsageRenderTarget|kTextureUsageRead,PixelFormat::kBGRA8Unorm);
    auto p = coverProgram();
    p.fs.fbRead = 1;
    p.fs.ijRegid[a6xx::IJ_LINEAR_PIXEL] = 0;
    p.fs.totalIn = 3;
    p.fs.numInputs = 2;
    p.fs.inputs[0] = StageInput{34,0,3,0,0,1,0,0};
    p.fs.inputs[1] = StageInput{32,0,1,2,0,1,0,0};
    std::vector<InputLane> lanes{{32,0,3,1,0,0,0},{34,0,1,0,3,1,0},{34,1,1,1,3,1,4}};
    p.inputLanes = &lanes;
    p.vertexDescriptor.attributes[1] = {VertexFormat::kFloat2,0,1};
    p.vertexDescriptor.attributes[3] = {VertexFormat::kHalf4,0,2};
    p.vertexDescriptor.layouts[1].stride = kDynamicVertexStride;
    p.vertexDescriptor.layouts[2].stride = 8;
    RenderPass pass;
    pass.color0 = dst.get();
    std::string why;
    auto data = newBuffer(*r.gpu,4096,&why);
    auto idx = newBuffer(*r.gpu,32,&why);
    Bindings vs;
    vs.buffers = {{data.get(),0},{data.get(),128},{data.get(),256},{data.get(),384}};
    auto d = wholeDraw(6,1080,2400);
    d.vertexStrides[1] = 8;
    d.indexBuffer = idx.get();
    d.baseVertex = -2;
    const uint16_t indices[] = {2,3,4,4,3,5};
    std::memcpy(idx->contents(),indices,sizeof indices);
    float* v = static_cast<float*>(data->contents());
    for (int i=0;i<4;++i) {
        v[i*4] = i&1 ? 1 : -1;
        v[i*4+1] = i&2 ? 1 : -1;
        v[i*4+3] = 1;
        v[32+2*i] = float(i&1);
        v[33+2*i] = float(i/2);
    }
    auto capture = [&]() {
        input_probe::Sample s;
        input_probe::capture(s,p,pass,d,vs,{});
        return s;
    };
    auto read = [&]() {
        auto s = capture();
        input_probe::inspect(s);
        return s;
    };
    CHECK_EQ(read().group,'C'); // zero scale and uniform colour
    auto pending = capture();
    v[96] = 1;
    v[97] = 2;
    input_probe::inspect(pending);
    CHECK_EQ(pending.group,'A');
    CHECK_EQ(pending.fields.size(),2u);
    CHECK_EQ(pending.fields[0].kind,'A');
    CHECK_EQ(pending.fields[1].kind,'C');
    v[38] = 1 + 0x1p-23f;
    auto bend = read();
    CHECK_EQ(bend.group,'N');
    CHECK_EQ(bend.fields[0].error.corner32,1.);
    CHECK(bend.fields[0].error.diagonal32 == 1.); // shared-edge value .5, half the ULP at 1
    v[38] = 1;
    _Float16 half = 1;
    std::memcpy(reinterpret_cast<char*>(v)+256+3*8+2,&half,2);
    CHECK_EQ(read().fields[1].kind,'N');
    data->bo().addWriter();
    CHECK_EQ(read().group,'U');
    data->bo().dropWriter();
    idx->bo().addWriter();
    CHECK_EQ(read().group,'U');
    idx->bo().dropWriter();
    vs.buffers[2].offset = 4096-24;
    CHECK_EQ(read().group,'U'); // last half beyond the buffer
    vs.buffers[2].offset = 256;
    vs.buffers[3].offset = 4096-12;
    CHECK_EQ(read().group,'U');
    vs.buffers[3].offset = 384;
    d.baseVertex = -3;
    CHECK_EQ(read().group,'U');
    d.baseVertex = -2;
    p.fs.inputs[0].flat = 1;
    CHECK_EQ(read().fields.size(),1u);
    p.inputLanes = nullptr;
    CHECK_EQ(read().group,'U');
    p.fs.inputs[1].flat = 1;
    CHECK_EQ(read().group,'Z');
}

TEST(input_probe_stamps_only_native_fetch_draws_in_the_selected_heavy_job) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    auto run = [](bool heavy, bool tile, bool probe) {
        return sampleFrame(1,1+!tile,heavy,tile,false,0,nullptr,probe ? 2 : 1);
    };
    run(false,true,true);
    CHECK(sampleLines.empty());
    auto plain = run(true,true,false);
    CHECK(sampleLines.empty());
    CHECK(plain == run(true,true,true));
    CHECK_EQ(sampleLines.size(),4u);
    if (sampleLines.size()==4) {
        CHECK(sampleLines[0].find("inp: q=")==0 && sampleLines[0].find(" draws=1!")!=std::string::npos);
        CHECK(sampleLines[2].find(" p=0 i=2 ")!=std::string::npos);
        CHECK(sampleLines[2].find(" hit=10 group=Z ")!=std::string::npos);
        CHECK(sampleLines[3].find("end bad=0 capture_ns=")!=std::string::npos);
    }
    run(true,true,true);
    CHECK(sampleLines.empty()); // already consumed this window
    run(true,false,true);
    CHECK_EQ(sampleLines.size(),2u);
    CHECK(sampleLines[0].find(" draws=0!")!=std::string::npos);
}
