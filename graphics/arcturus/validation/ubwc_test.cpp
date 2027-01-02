// Compressed render targets (TextureDesc::compressed with render-target usage: UBWC, Mesa's fdl6 layout) against the
// fake GPU, which keeps a UBWC image's pixels masked by their place and holds every register naming the image to the
// flag buffer its first writer named (fake_gpu.hpp says how). What is shown here: the 2D engine's copies in and out,
// a GMEM pass's loads and stores, a Clear in sysmem and in the tiles, draws into one and samples and framebuffer
// fetches of one, the flag buffer the driver clears at creation, and what such a texture refuses. Each against its
// linear twin's pixels, or a sentence. Without Mesa a compressed texture is refused at creation, and these say so.
//
// SPDX-License-Identifier: MIT
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "arcturus-engine/a6xx.hpp"
#include "arcturus-engine/command.hpp"
#include "arcturus-engine/fake_gpu.hpp"
#include "arcturus-engine/render.hpp"
#include "arcturus-engine/texture.hpp"
#include "fixtures/tri_color_vs_air.hpp"
#include "fixtures/tri_fb_fs_air.hpp"
#include "fixtures/tri_flat_fs_air.hpp"
#include "fixtures/tri_flat_vs_air.hpp"
#include "fixtures/tri_mrt_fs_air.hpp"
#include "fixtures/tri_tex_fs_air.hpp"

#include "submit_capture.hpp"
#include "test.hpp"

using namespace arcturus::engine;
namespace kernels = arcturus::engine::kernels;

namespace {
struct Rig {
    Rig() {
        auto f = std::make_unique<FakeGpu>();
        fake = f.get();
        gpu = std::make_unique<Gpu>(std::move(f));
        std::string why;
        queue = CommandQueue::make(*gpu, &why);
    }
    FakeGpu* fake;
    std::unique_ptr<Gpu> gpu;
    std::shared_ptr<CommandQueue> queue;
};

bool noMesa(const std::string& why) { return why.find("this build has none") != std::string::npos; }

// a compressed render target, or nullptr in a build without Mesa (said once per test)
std::shared_ptr<Texture> compressed(Rig& r, uint32_t w, uint32_t h, PixelFormat f, std::string* why) {
    TextureDesc d;
    d.format = f;
    d.width = w;
    d.height = h;
    d.usage = kTextureUsageRenderTarget | kTextureUsageRead;
    d.compressed = true;
    return Texture::make(*r.gpu, d, why);
}

std::shared_ptr<Texture> linear(Rig& r, uint32_t w, uint32_t h, PixelFormat f, uint32_t usage = kTextureUsageRenderTarget | kTextureUsageRead) {
    TextureDesc d;
    d.format = f;
    d.width = w;
    d.height = h;
    d.usage = usage;
    std::string why;
    auto t = Texture::make(*r.gpu, d, &why);
    CHECK(t != nullptr);
    return t;
}

// every pixel its own word: (y << 16 | x) ^ SALT, so that a pixel moved, swapped or masked shows
void fillCoords(Texture& t, uint32_t salt = 0) {
    std::vector<uint32_t> rows(uint64_t(t.width()) * t.height());
    for (uint32_t y = 0; y < t.height(); y++) {
        for (uint32_t x = 0; x < t.width(); x++) rows[uint64_t(y) * t.width() + x] = (y << 16 | x) ^ salt;
    }
    std::string why;
    CHECK(t.replace(0, 0, t.width(), t.height(), rows.data(), uint64_t(t.width()) * 4, &why));
}
uint32_t coordsWrong(const Texture& t, uint32_t salt = 0) {
    std::vector<uint32_t> rows(uint64_t(t.width()) * t.height());
    std::string why;
    if (!t.read(0, 0, t.width(), t.height(), rows.data(), uint64_t(t.width()) * 4, &why)) return ~0u;
    uint32_t wrong = 0;
    for (uint32_t y = 0; y < t.height(); y++) {
        for (uint32_t x = 0; x < t.width(); x++) wrong += rows[uint64_t(y) * t.width() + x] != ((y << 16 | x) ^ salt);
    }
    return wrong;
}

bool run(CommandBuffer& cb) {
    cb.commit();
    cb.waitUntilCompleted();
    return cb.status() == CommandBuffer::kCompleted;
}

render::BlitRect whole(const Texture& t) { return render::BlitRect{0, 0, t.width(), t.height()}; }

Program flatProgram() { return Program{kernels::tri_flat_vs_air, kernels::tri_flat_fs_air, Linkage{}, "tri_flat"}; }
Program texProgram() { return Program{kernels::tri_color_vs_air, kernels::tri_tex_fs_air, Linkage{}, "tri_tex"}; }
Program fbProgram() { return Program{kernels::tri_flat_vs_air, kernels::tri_fb_fs_air, Linkage{}, "tri_fb"}; }

Draw wholeDraw(uint32_t vertexCount, uint32_t w, uint32_t h) {
    Draw d;
    d.vertexCount = vertexCount;
    d.viewport = Viewport{0, 0, double(w), double(h), 0, 1};
    return d;
}

void lastFault(Rig& r) {
    if (r.fake->stats().faults != 0) std::printf("       fault: %s\n", r.fake->stats().lastFault.c_str());
}
}  // namespace

TEST(pass_cost_distinguishes_a_compressed_sample_from_a_framebuffer_fetch) {
    Rig r;
    std::string why;
    auto c = compressed(r, 128, 96, PixelFormat::kRGBA8Unorm, &why);
    if (!c && noMesa(why)) {
        std::printf("       (no Mesa in this build: %s; not run)\n", why.c_str());
        return;
    }
    CHECK(c);
    if (!c) return;
    auto t = linear(r, 128, 96, PixelFormat::kRGBA8Unorm);
    RenderPass a, b;
    a.color0 = c.get();
    a.load = LoadAction::kClear;
    b.color0 = t.get();
    Sampler smp;
    CHECK(makeSampler(SamplerDesc{}, &smp, &why));
    Bindings fs;
    fs.textures = {c.get()};
    fs.samplers = {&smp};
    auto cb = r.queue->commandBuffer();
    cb->enablePassLog(0, 0, false, true);
    CHECK(cb->draw(flatProgram(), a, wholeDraw(3, 128, 96), {}, {}));
    a.load = LoadAction::kLoad;
    CHECK(cb->draw(fbProgram(), a, wholeDraw(6, 128, 96), {}, {}));
    CHECK(cb->draw(texProgram(), b, wholeDraw(6, 128, 96), {}, fs));
    CHECK(run(*cb));
    std::vector<std::string> lines;
    cb->logPasses(0, 0, [](const char* s, void* ctx) {
        static_cast<std::vector<std::string>*>(ctx)->emplace_back(s);
        return 1;
    }, &lines);
    CHECK_EQ(lines.size(), 2u);
    if (lines.size() != 2) return;
    CHECK(lines[0].find("draws=2 fetch=1 ") != std::string::npos);
    CHECK(lines[0].find(" in=0/0/0 out=1/1/0 lscr=0/1/1/0") != std::string::npos);
    CHECK(lines[1].find(" in=1/1/0 out=1/0/0") != std::string::npos);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// The 2D engine's copy into a compressed target and back out of it gives the rows back, RGBA8 and BGRA8 (whose linear
// rows are WXYZ and whose tiles are WZYX: the engine reorders both ways), at sizes that are and are not whole UBWC
// blocks; and what the compressed texture's memory holds is not those rows (the model masks it, as compression would
// change it) -- so the rows surviving is the two copies' doing
TEST(a_compressed_target_gives_back_through_copies_what_was_copied_in) {
    for (const PixelFormat f : {PixelFormat::kRGBA8Unorm, PixelFormat::kBGRA8Unorm}) {
        for (const auto& [w, h] : {std::pair<uint32_t, uint32_t>{64, 64}, {301, 70}}) {
            Rig r;
            std::string why;
            auto c = compressed(r, w, h, f, &why);
            if (c == nullptr && noMesa(why)) {
                std::printf("       (no Mesa in this build: %s; not run)\n", why.c_str());
                return;
            }
            CHECK(c != nullptr);
            if (c == nullptr) return;
            CHECK(c->compressed() && c->contents() == nullptr && c->staging() == nullptr);
            auto a = linear(r, w, h, f), b = linear(r, w, h, f);
            fillCoords(*a);
            auto cb = r.queue->commandBuffer();
            CHECK(cb->blit(*a, 0, whole(*a), *c, 0, whole(*c), false));
            CHECK(cb->blit(*c, 0, whole(*c), *b, 0, whole(*b), false));
            CHECK(run(*cb));
            CHECK_EQ(r.fake->stats().faults, 0u);
            lastFault(r);
            CHECK_EQ(coordsWrong(*b), 0u);
            CHECK(r.fake->stats().ubwcCopies == 1 && r.fake->stats().ubwcReads == 1);
            // (the first row of the compressed texture's memory is not the first row of what went in)
            const std::vector<uint8_t> raw = r.fake->memory(c->gpuAddress(), uint64_t(w) * 4);
            std::vector<uint32_t> first(w);
            std::string rwhy;
            CHECK(a->read(0, 0, w, 1, first.data(), uint64_t(w) * 4, &rwhy));
            CHECK(raw.size() == uint64_t(w) * 4 && std::memcmp(raw.data(), first.data(), raw.size()) != 0);
        }
    }
}

// A GMEM pass over a compressed attachment loads each tile from the UBWC image and stores it back (the event blit told
// the layout and the flag buffer): what was copied in comes out after two draws the fake does not rasterize -- binned
// too (the binning pass first, each tile given its streams), as the phone runs CoreAnimation's passes. Its twin, the
// same pass without its loads (gmemLoad off), stores what GMEM held instead, and every pixel is wrong
TEST(a_gmem_pass_loads_and_stores_a_compressed_attachment) {
    for (const PixelFormat f : {PixelFormat::kRGBA8Unorm, PixelFormat::kBGRA8Unorm}) {
        for (const auto& [w, h, binned] : {std::tuple<uint32_t, uint32_t, bool>{301, 70, false}, {832, 1792, false}, {832, 1792, true}}) {
            for (int loads = 1; loads >= 0; loads--) {
                Rig r;
                std::string why;
                auto c = compressed(r, w, h, f, &why);
                if (c == nullptr && noMesa(why)) {
                    std::printf("       (no Mesa in this build: %s; not run)\n", why.c_str());
                    return;
                }
                CHECK(c != nullptr);
                if (c == nullptr) return;
                auto a = linear(r, w, h, f), b = linear(r, w, h, f);
                fillCoords(*a);
                RenderPass pass;
                pass.color0 = c.get();
                render::GmemPlan plan;
                CHECK(render::gmemPlan(pass, &plan, &why));
                render::Options o;
                o.gmemLoad = loads != 0;
                o.gmemBinning = binned;
                auto cb = r.queue->commandBuffer();
                CHECK(cb->blit(*a, 0, whole(*a), *c, 0, whole(*c), false));
                CHECK(cb->draw(flatProgram(), pass, wholeDraw(3, w, h), Bindings{}, Bindings{}, o));
                CHECK(cb->draw(flatProgram(), pass, wholeDraw(3, w, h), Bindings{}, Bindings{}, o));
                CHECK(cb->blit(*c, 0, whole(*c), *b, 0, whole(*b), false));
                CHECK(run(*cb));
                const auto s = r.fake->stats();
                CHECK_EQ(s.faults, 0u);
                lastFault(r);
                CHECK_EQ(cb->counts().gmemPasses, 1u);
                CHECK_EQ(cb->counts().binnedPasses, binned ? 1u : 0u);
                CHECK_EQ(s.ubwcLoads, loads ? plan.tiles() : 0u);
                CHECK_EQ(s.ubwcStores, plan.tiles());
                CHECK_EQ(s.ubwcDraws, 2 * plan.tiles());
                CHECK_EQ(coordsWrong(*b), loads ? 0u : w * h);
            }
        }
    }
}

// A Clear of a compressed target: in sysmem the 2D engine's fill through the flag buffer, in the tiles the event blit's
// clear and the store; either way the pixels copied out are the linear twin's, byte for byte, the draw over a corner
// notwithstanding
TEST(a_clear_of_a_compressed_target_comes_out_as_a_linear_ones) {
    for (const PixelFormat f : {PixelFormat::kRGBA8Unorm, PixelFormat::kBGRA8Unorm}) {
        for (int gm = 0; gm < 2; gm++) {
            std::vector<uint32_t> got[2];
            for (int comp = 0; comp < 2; comp++) {
                Rig r;
                std::string why;
                std::shared_ptr<Texture> t = comp ? compressed(r, 100, 37, f, &why) : linear(r, 100, 37, f);
                if (t == nullptr && noMesa(why)) {
                    std::printf("       (no Mesa in this build: %s; not run)\n", why.c_str());
                    return;
                }
                CHECK(t != nullptr);
                if (t == nullptr) return;
                auto b = linear(r, 100, 37, f);
                fillCoords(*b, 0x5a5a5a5a);
                RenderPass pass;
                pass.color0 = t.get();
                pass.load = LoadAction::kClear;
                const double colour[4] = {0.25, 0.5, 0.75, 0.6};
                for (int k = 0; k < 4; k++) pass.clearColor[k] = colour[k];
                render::Options o;
                o.gmem = gm != 0;
                Draw d = wholeDraw(3, 100, 37);
                d.viewport = Viewport{40, 10, 30, 12, 0, 1};
                auto cb = r.queue->commandBuffer();
                CHECK(cb->draw(flatProgram(), pass, d, Bindings{}, Bindings{}, o));
                CHECK(cb->blit(*t, 0, whole(*t), *b, 0, whole(*b), false));
                CHECK(run(*cb));
                CHECK_EQ(r.fake->stats().faults, 0u);
                lastFault(r);
                if (comp) {
                    CHECK_EQ(r.fake->stats().ubwcFills, gm ? 0u : 1u);
                    CHECK(gm ? r.fake->stats().tileClears != 0 && r.fake->stats().ubwcStores != 0 : r.fake->stats().tiles == 0);
                }
                got[comp].resize(100 * 37);
                CHECK(b->read(0, 0, 100, 37, got[comp].data(), 400, &why));
            }
            CHECK(got[0] == got[1]);
            CHECK(got[0][0] != ((0u << 16 | 0u) ^ 0x5a5a5a5au));   // (cleared, not what the copy's destination held)
        }
    }
}

// Draws into a compressed target in sysmem and in the tiles (RB_MRT TILE6_3 and WZYX whatever the format's own swap,
// its flag buffer on in FLAG_MRTS), a draw that samples it after, and a draw that reads it through framebuffer fetch
// in sysmem (the attachment's UBWC view: linear rows over it would read noise, and the fake faults on them) and in the
// tiles (its bin in GMEM, as for any attachment)
TEST(a_compressed_target_is_drawn_into_sampled_and_fetched) {
    using namespace a6xx;
    for (const PixelFormat f : {PixelFormat::kRGBA8Unorm, PixelFormat::kBGRA8Unorm}) {
        for (int gm = 0; gm < 2; gm++) {
            Rig r;
            std::string why;
            auto c = compressed(r, 128, 96, f, &why);
            if (c == nullptr && noMesa(why)) {
                std::printf("       (no Mesa in this build: %s; not run)\n", why.c_str());
                return;
            }
            CHECK(c != nullptr);
            if (c == nullptr) return;
            auto out = linear(r, 128, 96, PixelFormat::kRGBA8Unorm);
            render::Options o;
            o.gmem = gm != 0;
            RenderPass pass;
            pass.color0 = c.get();
            pass.load = LoadAction::kClear;
            {
                // (a Clear and a draw, then a draw that loads, which joins the pass: a second draw asking for a Clear
                // would open a pass of its own)
                RenderPass loads = pass;
                loads.load = LoadAction::kLoad;
                auto cb = r.queue->commandBuffer();
                CHECK(cb->draw(flatProgram(), pass, wholeDraw(3, 128, 96), Bindings{}, Bindings{}, o));
                CHECK(cb->draw(flatProgram(), loads, wholeDraw(3, 128, 96), Bindings{}, Bindings{}, o));
                CHECK(run(*cb));
                CHECK_EQ(cb->counts().gmemPasses, gm ? 1u : 0u);
            }
            const auto drawn = r.fake->stats().lastDraw;
            CHECK_EQ(drawn.mrtTileMode, uint32_t(TILE6_3));
            CHECK_EQ(drawn.mrtSwap, uint32_t(WZYX));
            CHECK(r.fake->stats().ubwcDraws != 0);
            {
                Sampler smp;
                CHECK(makeSampler(SamplerDesc{}, &smp, &why));
                Bindings fsb;
                fsb.textures = {c.get()};
                fsb.samplers = {&smp};
                RenderPass into;
                into.color0 = out.get();
                render::Options sys;
                sys.gmem = false;   // (one draw, one sample of it read: a tile would read it once a tile)
                auto cb = r.queue->commandBuffer();
                CHECK(cb->draw(texProgram(), into, wholeDraw(6, 128, 96), Bindings{}, fsb, sys));
                CHECK(run(*cb));
                CHECK_EQ(r.fake->stats().ubwcSamples, 1u);
            }
            {
                RenderPass again;
                again.color0 = c.get();
                const uint32_t samples = r.fake->stats().ubwcSamples;
                auto cb = r.queue->commandBuffer();
                CHECK(cb->draw(fbProgram(), again, wholeDraw(6, 128, 96), Bindings{}, Bindings{}, o));
                CHECK(cb->draw(fbProgram(), again, wholeDraw(6, 128, 96), Bindings{}, Bindings{}, o));
                CHECK(run(*cb));
                CHECK_EQ(cb->counts().gmemPasses, gm ? 1u : 0u);
                // (in sysmem each fetch reads the UBWC view; in a tile the bin, which is no texture of memory)
                CHECK_EQ(r.fake->stats().ubwcSamples - samples, gm ? 0u : 2u);
            }
            CHECK_EQ(r.fake->stats().faults, 0u);
            lastFault(r);
        }
    }
}

// A pass of a linear attachment and a compressed one (the screen beside an offscreen target), the FS writing both: each
// slot's own words -- FLAG_MRTS for the compressed one's bit alone, the linear one's load and store linear -- in the
// tiles and in sysmem; what both held comes back where the draws (which the fake does not rasterize) leave it
TEST(a_pass_draws_into_a_linear_and_a_compressed_attachment_together) {
    using namespace a6xx;
    const Program mrt{kernels::tri_flat_vs_air, kernels::tri_mrt_fs_air, Linkage{}, "tri_mrt"};
    for (int gm = 0; gm < 2; gm++) {
        for (int first = 0; first < 2; first++) {
            Rig r;
            std::string why;
            auto c = compressed(r, 320, 200, PixelFormat::kBGRA8Unorm, &why);
            if (c == nullptr && noMesa(why)) {
                std::printf("       (no Mesa in this build: %s; not run)\n", why.c_str());
                return;
            }
            CHECK(c != nullptr);
            if (c == nullptr) return;
            auto l = linear(r, 320, 200, PixelFormat::kBGRA8Unorm), a = linear(r, 320, 200, PixelFormat::kBGRA8Unorm),
                 b = linear(r, 320, 200, PixelFormat::kBGRA8Unorm);
            fillCoords(*l, 0x80000000u);
            fillCoords(*a);
            RenderPass pass;
            pass.color0 = first ? c.get() : l.get();
            pass.more[0].texture = first ? l.get() : c.get();
            pass.more[0].load = LoadAction::kLoad;
            render::Options o;
            o.gmem = gm != 0;
            auto cb = r.queue->commandBuffer();
            CHECK(cb->blit(*a, 0, whole(*a), *c, 0, whole(*c), false));
            CHECK(cb->draw(mrt, pass, wholeDraw(3, 320, 200), Bindings{}, Bindings{}, o));
            CHECK(cb->draw(mrt, pass, wholeDraw(3, 320, 200), Bindings{}, Bindings{}, o));
            CHECK(cb->blit(*c, 0, whole(*c), *b, 0, whole(*b), false));
            CHECK(run(*cb));
            CHECK_EQ(r.fake->stats().faults, 0u);
            lastFault(r);
            CHECK_EQ(cb->counts().gmemPasses, gm ? 1u : 0u);
            const auto d = r.fake->stats().lastDraw;
            CHECK(d.mrtCount == 2 && d.mrtBases[first ? 0 : 1] == c->gpuAddress() && d.mrtBases[first ? 1 : 0] == l->gpuAddress());
            CHECK_EQ(coordsWrong(*b), 0u);
            CHECK_EQ(coordsWrong(*l, 0x80000000u), 0u);
        }
    }
}

// A multisample attachment resolved into a compressed texture (the 2D engine's average, written through the flag
// buffer) comes out as its resolve into linear rows does: a Clear of every sample, then four different samples in one
// pixel, whose mean only the resolve makes
TEST(a_multisample_attachment_resolves_into_a_compressed_texture) {
    Rig r;
    std::string why;
    auto c = compressed(r, 64, 64, PixelFormat::kRGBA8Unorm, &why);
    if (c == nullptr && noMesa(why)) {
        std::printf("       (no Mesa in this build: %s; not run)\n", why.c_str());
        return;
    }
    CHECK(c != nullptr);
    if (c == nullptr) return;
    TextureDesc md;
    md.type = TextureType::k2DMultisample;
    md.samples = 4;
    md.width = md.height = 64;
    md.usage = kTextureUsageRenderTarget;
    auto ms = Texture::make(*r.gpu, md, &why);
    CHECK(ms != nullptr);
    if (ms == nullptr) return;
    auto direct = linear(r, 64, 64, PixelFormat::kRGBA8Unorm), out = linear(r, 64, 64, PixelFormat::kRGBA8Unorm);
    RenderPass pass;
    pass.color0 = ms.get();
    pass.load = LoadAction::kClear;
    const double colour[4] = {0.25, 0.5, 0.75, 1.0};
    for (int i = 0; i < 4; i++) pass.clearColor[i] = colour[i];
    {
        auto cb = r.queue->commandBuffer();
        CHECK(cb->clear(pass));
        CHECK(run(*cb));
    }
    auto* raw = static_cast<uint8_t*>(ms->buffer()->contents()) + 5 * ms->bytesPerRow() + 3 * 16;
    const uint8_t samples[4][4] = {{0, 0, 0, 0}, {100, 0, 0, 255}, {200, 4, 0, 255}, {101, 0, 3, 255}};
    memcpy(raw, samples, 16);
    auto cb = r.queue->commandBuffer();
    CHECK(cb->blit(*ms, 0, whole(*ms), *direct, 0, whole(*direct), false));
    CHECK(cb->blit(*ms, 0, whole(*ms), *c, 0, whole(*c), false));
    CHECK(cb->blit(*c, 0, whole(*c), *out, 0, whole(*out), false));
    CHECK(run(*cb));
    CHECK_EQ(r.fake->stats().faults, 0u);
    lastFault(r);
    std::vector<uint32_t> a(64 * 64), b(64 * 64);
    CHECK(direct->read(0, 0, 64, 64, a.data(), 256, &why) && out->read(0, 0, 64, 64, b.data(), 256, &why));
    CHECK(a == b);
    const uint8_t want[4] = {100, 1, 1, 191};   // (as render_test's resolve: the mean of the four, rounded)
    CHECK(std::memcmp(&b[5 * 64 + 3], want, 4) == 0);
    CHECK(r.fake->stats().ubwcCopies == 1 && r.fake->stats().ubwcReads == 1);
}

// The flag buffer is cleared when the texture is made: over memory that held something else (the fake's next buffer
// dirtied, as a kernel's recycled one may be), the flags read zero and the data does not, and the first copy into it
// finds the flag buffer as freedreno leaves one (the fake faults on any other)
TEST(a_compressed_target_is_made_with_its_flag_buffer_cleared) {
    Rig r;
    r.fake->dirtyNextBuffers(1);
    std::string why;
    auto c = compressed(r, 301, 70, PixelFormat::kBGRA8Unorm, &why);
    if (c == nullptr && noMesa(why)) {
        std::printf("       (no Mesa in this build: %s; not run)\n", why.c_str());
        return;
    }
    CHECK(c != nullptr);
    if (c == nullptr) return;
    const uint64_t start = c->buffer()->gpuAddress(), data = c->gpuAddress();
    CHECK(c->flagAddress() == start && data > start);
    const std::vector<uint8_t> flags = r.fake->memory(start, data - start), rows = r.fake->memory(data, 64);
    bool zero = !flags.empty(), dirty = !rows.empty();
    for (uint8_t b : flags) zero = zero && b == 0;
    for (uint8_t b : rows) dirty = dirty && b == 0xcd;
    CHECK(zero && dirty);
    auto a = linear(r, 301, 70, PixelFormat::kBGRA8Unorm), b = linear(r, 301, 70, PixelFormat::kBGRA8Unorm);
    fillCoords(*a);
    auto cb = r.queue->commandBuffer();
    CHECK(cb->blit(*a, 0, whole(*a), *c, 0, whole(*c), false));
    CHECK(cb->blit(*c, 0, whole(*c), *b, 0, whole(*b), false));
    CHECK(run(*cb));
    CHECK_EQ(r.fake->stats().faults, 0u);
    lastFault(r);
    CHECK_EQ(coordsWrong(*b), 0u);
}

// What a compressed render target is not: rows for this processor (replace, read and contents refuse, by name), a
// view in another format or of part of it, a texture a kernel stores into, the source or the destination of a scaled,
// filtered or offset-level copy. Its whole self as a view, and a swizzled view, stay compressed
TEST(a_compressed_target_refuses_what_its_layout_cannot_serve) {
    Rig r;
    std::string why;
    auto c = compressed(r, 128, 64, PixelFormat::kRGBA8Unorm, &why);
    if (c == nullptr && noMesa(why)) {
        std::printf("       (no Mesa in this build: %s; not run)\n", why.c_str());
        return;
    }
    CHECK(c != nullptr);
    if (c == nullptr) return;
    std::vector<uint32_t> rows(128 * 64);
    CHECK(!c->replace(0, 0, 128, 64, rows.data(), 512, &why) && why.find("a compressed render target") != std::string::npos);
    why.clear();
    CHECK(!c->read(0, 0, 128, 64, rows.data(), 512, &why) && why.find("a compressed render target") != std::string::npos);
    CHECK(c->contents() == nullptr);
    auto same = Texture::view(c, PixelFormat::kRGBA8Unorm, TextureType::k2D, 0, 1, 0, 1, &why);
    CHECK(same != nullptr && same->compressed() && same->flagAddress() == c->flagAddress() && same->gpuAddress() == c->gpuAddress());
    why.clear();
    CHECK(Texture::view(c, PixelFormat::kBGRA8Unorm, TextureType::k2D, 0, 1, 0, 1, &why) == nullptr && why.find("compressed") != std::string::npos);
    // (its sRGB pair: the same tiles and flags, read with the sRGB conversion; and direct compressed sRGB RT creation)
    auto srgb = Texture::view(c, PixelFormat::kRGBA8UnormSrgb, TextureType::k2D, 0, 1, 0, 1, &why);
    CHECK(srgb != nullptr && srgb->compressed() && srgb->info().srgb);
    auto srgbRt = compressed(r, 128, 64, PixelFormat::kBGRA8UnormSrgb, &why);
    CHECK(srgbRt != nullptr && srgbRt->compressed() && srgbRt->info().srgb);
    if (srgbRt != nullptr) {
        auto linearView = Texture::view(srgbRt, PixelFormat::kBGRA8Unorm, TextureType::k2D, 0, 1, 0, 1, &why);
        CHECK(linearView != nullptr && linearView->compressed() && !linearView->info().srgb);
    }
    auto f16Rt = compressed(r, 128, 64, PixelFormat::kRGBA16Float, &why);
    CHECK(f16Rt != nullptr && f16Rt->compressed() && f16Rt->flagAddress() != 0);
    {
        TextureDesc d;
        d.format = PixelFormat::kRGBA16Float;
        d.width = 128;
        d.height = 64;
        d.usage = kTextureUsageRead;
        d.compressed = true;
        why.clear();
        CHECK(Texture::make(*r.gpu, d, &why) == nullptr && why.find("compressed") != std::string::npos);
    }
    if (srgb != nullptr) {
        const a6xx::TexConst d = srgb->sampledDescriptor(), e = c->sampledDescriptor();
        CHECK(d.dword[0] == (e.dword[0] | a6xx::A6XX_TEX_CONST_0_SRGB) && d.dword[3] == e.dword[3] && d.dword[7] == e.dword[7] && d.dword[10] == e.dword[10]);
    }
    const uint8_t swz[4] = {4, 3, 2, 5};
    auto swizzled = Texture::swizzled(c, swz, &why);
    CHECK(swizzled != nullptr && swizzled->compressed());
    if (swizzled != nullptr) {
        // (the descriptor of a swizzled view reads the same UBWC image: tile mode, flag bit and flag buffer)
        const a6xx::TexConst d = swizzled->sampledDescriptor(), e = c->sampledDescriptor();
        CHECK(d.dword[3] == e.dword[3] && d.dword[7] == e.dword[7] && d.dword[10] == e.dword[10] && d.dword[0] != e.dword[0]);
    }
    {
        TextureDesc d;
        d.format = PixelFormat::kRGBA8Unorm;
        d.width = 128;
        d.height = 64;
        d.usage = kTextureUsageRenderTarget | kTextureUsageRead | kTextureUsageWrite;
        d.compressed = true;
        why.clear();
        CHECK(Texture::make(*r.gpu, d, &why) == nullptr && why.find("shader-write") != std::string::npos);
    }
    auto l = linear(r, 128, 64, PixelFormat::kRGBA8Unorm);
    auto half = linear(r, 64, 32, PixelFormat::kRGBA8Unorm);
    for (const auto& [from, to, linearFilter] :
         {std::tuple<const Texture*, const Texture*, bool>{c.get(), half.get(), false}, {half.get(), c.get(), false}, {c.get(), l.get(), true}}) {
        auto cb = r.queue->commandBuffer();
        const render::BlitRect s{0, 0, from->width(), from->height()}, d{0, 0, to->width(), to->height()};
        CHECK(!cb->blit(*from, 0, s, *to, 0, d, linearFilter));
        CHECK(cb->error().find("compressed texture") != std::string::npos);
    }
    CHECK_EQ(r.fake->stats().faults, 0u);
}

TEST(single_fetch_keeps_native_ubwc_clear_flags_and_linear_readback) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    constexpr unsigned W = 1080, H = 2400;
    std::vector<uint32_t> reference;
    for (bool on : {false, true}) {
        Rig r;
        std::string why;
        const auto fmt = PixelFormat::kBGRA8Unorm;
        auto t = compressed(r,W,H,fmt,&why);
        if (!t && noMesa(why)) return;
        CHECK(t);
        if (!t) return;
        const uint64_t base = t->buffer()->gpuAddress(), data = t->gpuAddress();
        CHECK(t->flagAddress() == base && data > base);
        if (data <= base) return;
        auto flags = r.fake->memory(base,data-base);
        CHECK(!flags.empty());
        for (auto b : flags) if (b) { CHECK(b == 0); break; }
        auto out = linear(r,W,H,fmt);
        RenderPass pass;
        pass.color0 = t.get();
        pass.load = LoadAction::kClear;
        pass.store = StoreAction::kStore;
        pass.clearColor[0] = 1;
        pass.clearColor[3] = 1;
        auto first = r.queue->commandBuffer();
        first->setGmem(false);
        first->setGmemSingle(on);
        CHECK(first->draw(flatProgram(),pass,wholeDraw(3,W,H),{},{}));
        CHECK(run(*first));
        CHECK_EQ(r.fake->stats().ubwcFills,1u);
        pass.load = LoadAction::kLoad;
        r.queue->noteDraws(render::tuneKeyOf(pass),0,90);
        auto cb = r.queue->commandBuffer();
        cb->setGmemMinDraws(32);
        cb->setGmemOff(0x04000280u);
        cb->setGmemSingle(on);
        cb->enableSubmitCost(2);
        cb->setProfile(true);
        const auto flat = flatProgram(), fb = fbProgram();
        for (unsigned i=0; i<11; ++i)
            CHECK(cb->draw(i == 4 ? fb : flat,pass,wholeDraw(6,W,H),{},{}));
        CHECK(cb->blit(*t,0,whole(*t),*out,0,whole(*out),false));
        CHECK(run(*cb));
        CHECK_EQ(cb->counts().tiles,on ? 0u : 10u);
        if (on) CHECK(cb->submitCost()->passes[0].rtCompressed);
        const auto stats = r.fake->stats();
        CHECK_EQ(stats.faults,0u);
        CHECK_EQ(stats.ubwcLoads,on ? 0u : 10u);
        CHECK_EQ(stats.ubwcStores,on ? 0u : 10u);
        std::vector<uint32_t> pixels(W*H);
        CHECK(out->read(0,0,W,H,pixels.data(),W*4,&why));
        CHECK_EQ(pixels[0],0xffff0000u);
        if (on) CHECK(pixels == reference);
        else reference = std::move(pixels);
    }
}

TEST(scanout_ubwc_auto_checks_layout_and_requires_a_kernel_reply) {
#ifdef ARCTURUS_ENGINE_MESA
    CHECK_EQ(Texture::scanoutLayoutV1(), a6xx::kChipId == 0x06050002u);
#else
    CHECK(!Texture::scanoutLayoutV1());
#endif
    struct Hello : FakeGpu {
        uint32_t reply = 0, calls = 0;
        int error = 0;
        int call(uint32_t req, void* data, size_t size) override {
            if (req != kHakiosScanout) return FakeGpu::call(req, data, size);
            ++calls;
            CHECK_EQ(size, sizeof(uint32_t));
            CHECK_EQ(*static_cast<uint32_t*>(data), 0x55425731u);
            *static_cast<uint32_t*>(data) = reply;
            return error;
        }
    };
    auto io = std::make_unique<Hello>();
    auto* driver = io.get();
    Gpu gpu(std::move(io));
    CHECK(!gpu.registerScanout());
    CHECK_EQ(driver->calls, 0u);
    gpu.setScanoutUbwc(true);
    CHECK(!gpu.registerScanout());
    driver->reply = kHakiosCanScanoutUbwc;
    CHECK(!gpu.registerScanout());
    driver->reply = kHakiosScanoutUbwc;
    driver->error = 1;
    CHECK(!gpu.registerScanout());
    driver->error = 0;
    CHECK(gpu.registerScanout());
    CHECK_EQ(driver->calls, 4u);
}

#if ARCTURUS_ENGINE_CHIP == 650 && defined(ARCTURUS_ENGINE_MESA)
// The default import sends the original unversioned request and uses a
// linear MRT. Compare against the same test on the pre-experiment engine.
TEST(scanout_default_unversioned_surface_is_linear_in_both_paths) {
    struct Plain : Capture {
        using Capture::Capture;
        int call(uint32_t req, void* data, size_t size) override {
            if (req == kHakiosSurface) CHECK_EQ(static_cast<HakiosSurface*>(data)->handle, 0u);
            return Capture::call(req, data, size);
        }
    };
    const char* path = std::getenv("ARCTURUS_SCANOUT_CAPTURE");
    std::unique_ptr<FILE, int (*)(FILE*)> log(path && *path ? std::fopen(path, "wb") : nullptr, std::fclose);
    if (path && *path) CHECK(log);
    for (unsigned gm = 0; gm <= 1; ++gm) {
        auto driver = std::make_unique<Plain>(log.get());
        auto* fake = driver.get();
        Gpu gpu(std::move(driver));
        std::string why;
        auto queue = CommandQueue::make(gpu, &why);
        TextureDesc d;
        d.width = 1080;
        d.height = 2400;
        d.format = PixelFormat::kBGRA8Unorm;
        d.usage = kTextureUsageRead | kTextureUsageRenderTarget;
        fake->addSurface(74, d.width, d.height, 4352, 0x42475241u);
        auto slot = Texture::wrapSurface(gpu, 74, d, &why);
        CHECK(slot && slot->contents() && !slot->compressed());
        if (!slot) return;
        RenderPass pass;
        pass.color0 = slot.get();
        pass.load = LoadAction::kLoad;
        render::Options opt;
        opt.gmem = gm;
        opt.gmemLoad = true;
        auto cb = queue->commandBuffer();
        CHECK(cb->draw(flatProgram(), pass, wholeDraw(3, d.width, d.height), {}, {}, opt));
        CHECK(cb->draw(fbProgram(), pass, wholeDraw(6, d.width, d.height), {}, {}, opt));
        CHECK(run(*cb));
        CHECK_EQ(cb->counts().gmemPasses, gm);
        CHECK_EQ(fake->stats().faults, 0u);
        CHECK_EQ(fake->stats().ubwcDraws, 0u);
    }
}
namespace {
TextureDesc scanoutShape() {
    TextureDesc d;
    d.width = 1080;
    d.height = 2400;
    d.usage = kTextureUsageRead | kTextureUsageRenderTarget;
    d.format = PixelFormat::kBGRA8Unorm;
    return d;
}
}  // namespace

// One producer slot imported by two clients. Even the first import in
// another client must preserve a currently displayed producer's flag bytes.
TEST(scanout_ubwc_import_preserves_producer_flags_and_rejects_cpu_and_linear_aliases) {
    const auto d = scanoutShape();
    const uint32_t tag = 0x80000000u, fourcc = 0x42475241u;
    const uint8_t marker = 0x5a;
    for (unsigned i = 0; i < 2; ++i) {
        Rig r;
        std::string why;
        r.fake->addSurface(79, d.width, d.height, 4352, fourcc, 0, tag);
        r.fake->writeSurface(79, 77823, &marker, 1);
        CHECK(!Texture::wrapSurface(*r.gpu, 79, d, &why));    // no negotiation
        r.gpu->setScanoutUbwc(true);
        auto request = d;
        if (i) request.usage = kTextureUsageRead;
        auto slot = Texture::wrapSurface(*r.gpu, 79, request, &why);
        CHECK(slot);
        if (!slot) { std::printf("scanout import: %s\n", why.c_str()); return; }
        CHECK(slot->compressed() && !slot->staging() && !slot->contents() && !slot->buffer()->contents());
        CHECK_EQ(slot->surface(), 79u);
        CHECK_EQ(slot->flagAddress(), slot->buffer()->gpuAddress());
        CHECK_EQ(slot->flagPitch(), 128u);
        CHECK_EQ(slot->flagLayerSize(), 77824u);
        CHECK_EQ(slot->gpuAddress(), slot->flagAddress() + 77824);
        CHECK_EQ(slot->bytesPerRow(), 4352u);
        CHECK_EQ(slot->buffer()->length(), 10534912u);
        auto asSrgb = Texture::view(slot, PixelFormat::kBGRA8UnormSrgb, TextureType::k2D, 0, 1, 0, 1, &why);
        CHECK(asSrgb && asSrgb->compressed() && asSrgb->surface() == slot->surface() && asSrgb->flagAddress() == slot->flagAddress());
        const uint8_t swizzle[4] = {4, 3, 2, 5};
        auto reversed = Texture::swizzled(slot, swizzle, &why);
        CHECK(reversed && reversed->compressed() && reversed->surface() == slot->surface() && reversed->gpuAddress() == slot->gpuAddress());
        uint32_t sample = 0xabcd4321u;
        CHECK(!slot->read(0, 0, 1, 1, &sample, 4, &why) && why.find("fb-ubwc") != std::string::npos);
        CHECK_EQ(sample, 0xabcd4321u);
        CHECK(!slot->replace(0, 0, 1, 1, &sample, 4, &why) && why.find("fb-ubwc") != std::string::npos);
        CHECK(!Texture::view(slot, PixelFormat::kRGBA8Unorm, TextureType::k2D, 0, 1, 0, 1, &why));
        CHECK(!Texture::wrapSurfacePlane(*r.gpu, 79, d, {0, 4352, 1080, 2400, 4}, &why));
        CHECK(!Texture::overBuffer(slot->buffer(), 0, 4352, d, &why));
        CHECK(!r.queue->commandBuffer()->fill(*slot->buffer(), 0, 4, 1));
        auto raw = newBuffer(*r.gpu, 4, &why);
        CHECK(raw && !r.queue->commandBuffer()->copy(*slot->buffer(), 0, *raw, 0, 4));
        CHECK(raw && !r.queue->commandBuffer()->copy(*raw, 0, *slot->buffer(), 0, 4));
        for (int mode = 0; mode < 5; ++mode) {
            auto bad = d;
            if (mode == 0) bad.width--;
            if (mode == 1) bad.usage |= kTextureUsageWrite;
            if (mode == 2) bad.format = PixelFormat::kRGBA8Unorm;
            if (mode == 3) bad.mipLevels++;
            if (mode == 4) bad.samples++;
            CHECK(!Texture::wrapSurface(*r.gpu, 79, bad, &why));
        }
        CHECK_EQ(r.fake->memory(slot->flagAddress() + 77823, 1).at(0), marker);
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

// Format and row width alone do not convey layout. Neither a client
// enabling the option nor the panel geometry may tile an ordinary surface.
TEST(scanout_ubwc_requires_kernel_layout_and_exact_geometry) {
    auto d = scanoutShape();
    // A response one Darwin page short cannot contain the tail of the image.
    struct Short : FakeGpu {
        int call(uint32_t req, void* data, size_t size) override {
            int err = FakeGpu::call(req, data, size);
            if (!err && req == kHakiosSurface) static_cast<HakiosSurface*>(data)->size -= 16384;
            return err;
        }
    };
    {
        auto kernel = std::make_unique<Short>();
        kernel->addSurface(82, 1080, 2400, 4352, 0x42475241u, 0, 0x80000000u);
        Gpu gpu(std::move(kernel));
        gpu.setScanoutUbwc(true);
        std::string why;
        CHECK(!Texture::wrapSurface(gpu, 82, d, &why) && why.find("fb-ubwc") != std::string::npos);
    }
    for (int mode = 0; mode < 7; ++mode) {
        Rig r;
        std::string why;
        r.gpu->setScanoutUbwc(mode != 0);
        const unsigned tag = mode < 2 ? 1u : mode == 2 ? 0x80000001u : 0x80000000u;
        r.fake->addSurface(81, mode == 3 ? 1081 : 1080, 2400, mode == 4 ? 4416 : 4352,
                           mode == 5 ? 0x52474241u : 0x42475241u, mode == 6 ? 64 : 0, tag);
        auto t = Texture::wrapSurface(*r.gpu, 81, d, &why);
        if (mode >= 2) {
            CHECK(!t && why.find("fb-ubwc") != std::string::npos);
        } else {
            CHECK(t && !t->compressed() && t->contents() && t->gpuAddress() == t->buffer()->gpuAddress());
        }
    }
}

// Model image bytes are masked, not real compressed blocks. These checks
// exercise the actual packets' flag pointers, pitches and BGRA/WZYX swap.
TEST(scanout_ubwc_gmem_and_sysmem_draw_fetch_sample_and_explicit_decode) {
    using namespace a6xx;
    const auto d = scanoutShape();
    for (unsigned gm = 0; gm <= 1; ++gm) {
        Rig r;
        std::string why;
        r.gpu->setScanoutUbwc(true);
        r.fake->addSurface(80, d.width, d.height, 4352, 0x42475241u, 0, 0x80000000u);
        auto slot = Texture::wrapSurface(*r.gpu, 80, d, &why);
        CHECK(slot);
        if (!slot) return;
        auto rows = linear(r, d.width, d.height, d.format);
        auto out = linear(r, d.width, d.height, d.format);
        fillCoords(*rows, 0xff987654u);
        RenderPass pass;
        pass.color0 = slot.get();
        pass.load = LoadAction::kLoad;
        render::Options opt;
        opt.gmem = gm;
        opt.gmemLoad = true;
        auto cb = r.queue->commandBuffer();
        CHECK(cb->blit(*rows, 0, whole(*rows), *slot, 0, whole(*slot), false));
        CHECK(cb->draw(flatProgram(), pass, wholeDraw(3, d.width, d.height), {}, {}, opt));
        CHECK(cb->draw(fbProgram(), pass, wholeDraw(6, d.width, d.height), {}, {}, opt));
        CHECK(cb->blit(*slot, 0, whole(*slot), *out, 0, whole(*out), false));
        CHECK(run(*cb));
        const auto s = r.fake->stats();
        lastFault(r);
        CHECK_EQ(s.faults, 0u);
        CHECK_EQ(s.lastDraw.mrtTileMode, uint32_t(TILE6_3));
        CHECK_EQ(s.lastDraw.mrtSwap, uint32_t(WZYX));
        CHECK_EQ(s.ubwcReads, 1u);
        CHECK_EQ(s.ubwcCopies, 1u);
        CHECK_EQ(cb->counts().gmemPasses, gm);
        CHECK(gm ? (s.ubwcLoads && s.ubwcLoads == s.ubwcStores) : (s.ubwcSamples == 1));
        CHECK_EQ(coordsWrong(*out, 0xff987654u), 0u);
        auto sampled = d;
        sampled.usage = kTextureUsageRead;
        auto reader = Texture::wrapSurface(*r.gpu, 80, sampled, &why);
        CHECK(reader && reader->compressed() && reader->buffer() == slot->buffer());
        if (!reader) return;
        Sampler smp;
        CHECK(makeSampler(SamplerDesc{}, &smp, &why));
        Bindings fs;
        fs.textures = {reader.get()};
        fs.samplers = {&smp};
        RenderPass into;
        into.color0 = out.get();
        opt.gmem = false;
        auto sample = r.queue->commandBuffer();
        CHECK(sample->draw(texProgram(), into, wholeDraw(6, d.width, d.height), {}, fs, opt));
        CHECK(run(*sample));
        CHECK_EQ(r.fake->stats().ubwcSamples, s.ubwcSamples + 1);
        // An asymmetric colour reveals swapped channels. Check both corners
        // of the decoded image, including the last row of the protected BO.
        auto clear = r.queue->commandBuffer();
        opt.gmem = gm;
        pass.load = LoadAction::kClear;
        pass.clearColor[0] = 1;
        pass.clearColor[3] = 1;
        CHECK(clear->draw(flatProgram(), pass, wholeDraw(3, d.width, d.height), {}, {}, opt));
        CHECK(clear->blit(*slot, 0, whole(*slot), *out, 0, whole(*out), false));
        CHECK(run(*clear));
        uint32_t pixel = 0;
        CHECK(out->read(0, 0, 1, 1, &pixel, 4, &why));
        CHECK_EQ(pixel, 0xffff0000u);
        CHECK(out->read(1079, 2399, 1, 1, &pixel, 4, &why));
        CHECK_EQ(pixel, 0xffff0000u);
        CHECK_EQ(r.fake->stats().faults, 0u);
    }
}

namespace {
struct ShotDriver : FakeGpu {
    enum Fault { Good, RejectSubmit, NoWait, LostTail, Reset, Expired, RefusePoll, LateCompletion } fault = Good;
    HakiosShot next{}, reply{};
    unsigned polls = 0, replies = 0, submissions = 0, waits = 0, badWords = 0;
    uint32_t out = 0, table = 0, source = 0, submitted = 0, salt = 0;
    int64_t clock = 1000000;

    int64_t nowNs() override { return clock; }

    void* map(uint32_t handle, uint64_t n) override {
        CHECK(handle != source);
        return FakeGpu::map(handle, n);
    }

    int call(uint32_t r, void* data, size_t size) override {
        if (r == kHakiosShot) {
            CHECK_EQ(size, 24u);
            auto& a = *static_cast<HakiosShot*>(data);
            if (!a.op) {
                CHECK(!a.ticket && !a.sid && !a.handle && !a.fence);
                polls++;
                if (fault == RefusePoll) return EIO;
                a = next;
                return 0;
            }
            CHECK(a.ticket == next.ticket && a.sid == next.sid);
            replies++;
            reply = a;
            if (a.op == 1) {
                CHECK(out && a.handle == out && a.fence == submitted && a.fence && waits);
                const auto* p = static_cast<uint32_t*>(FakeGpu::map(a.handle, 10452992));
                CHECK(p);
                if (p) {
                    for (unsigned i = 0; i < 10452992 / 4; ++i) {
                        unsigned y = i / 1088, x = i % 1088;
                        badWords += p[i] != (salt && x < 1080 && y < 2400 ? ((y << 16 | x) ^ salt) : 0u);
                    }
                }
            } else {
                CHECK(a.op == 2 && !a.handle);
            }
            return fault == LateCompletion ? ETIMEDOUT : 0;
        }
        if (r == kGemSubmit && polls) {
            auto& s = *static_cast<MsmGemSubmit*>(data);
            auto* b = reinterpret_cast<const MsmSubmitBo*>(uintptr_t(s.bos));
            CHECK(s.queueid && s.nr_bos == 4 && s.nr_cmds == 1);
            if (s.nr_bos != 4) return EINVAL;
            CHECK(b[1].handle == source && b[1].flags == kSubmitBoRead);
            CHECK(b[2].handle == out && b[2].flags == kSubmitBoWrite);
            table = b[3].handle;
            if (fault == RejectSubmit) return ENOMEM;
            submissions++;
            int e = FakeGpu::call(r, data, size);
            submitted = s.fence;
            return e;
        }
        if (r == kWaitFence && polls) {
            const auto& w = *static_cast<MsmWaitFence*>(data);
            CHECK(w.queueid && w.fence == submitted);
            CHECK(int64_t(w.timeout.seconds) * 1000000000 + int64_t(w.timeout.nanoseconds) <= clock + 2000000000);   // (the loader waits 3 s)
            waits++;
            if (fault == NoWait) return ETIMEDOUT;
            int e = FakeGpu::call(r, data, size);
            if (fault == LostTail) {
                auto* p = static_cast<uint8_t*>(FakeGpu::map(table, render::kTableBytes));
                if (p) memset(p + render::kTableHoleAt, 0, 8);
            }
            if (fault == Expired) clock += 2800000000;
            return e;
        }
        int e = FakeGpu::call(r, data, size);
        if (r == kGetParam && waits && fault == Reset) static_cast<MsmParam*>(data)->value++;
        if (r == kHakiosSurface && !e) source = static_cast<HakiosSurface*>(data)->handle;
        if (r == kGemNew && !e && polls) {
            auto& a = *static_cast<MsmGemNew*>(data);
            if (a.size == 10452992) {
                CHECK_EQ(a.flags, uint32_t(kBoWriteCombined));
                out = a.handle;
            }
        }
        return e;
    }
};
} // namespace

TEST(scanout_ubwc_shot_decodes_once_on_request_without_staging_or_reuse) {
    auto driver = std::make_unique<ShotDriver>();
    auto* k = driver.get();
    Gpu gpu(std::move(driver), true);
    gpu.setScanoutUbwc(true);
    uint32_t q = 0;
    CHECK(gpu.newQueue(0, &q) == 0 && q);
    uint64_t last = 0;
    gpu.setPoolEnabled(true);
    CHECK(!serviceScanoutShot(gpu, q, last, nullptr) && !k->polls);
    gpu.setPoolEnabled(false);
    k->addSurface(51, 1080, 2400, 4352, 0x42475241u, 0, kHakiosScanoutUbwc);
    k->salt = 0xc5742318;
    {
        // Seed a displayed image with every pixel different via the real
        // 2D encoder. Preserve the fake's handle and UBWC flag ownership
        // for the one upcoming import, as if another client held it.
        std::string why;
        auto slot = Texture::wrapSurface(gpu, 51, scanoutShape(), &why);
        auto rows = Texture::make(gpu, scanoutShape(), &why);
        auto setup = CommandQueue::make(gpu, &why);
        CHECK(setup && slot && rows);
        if (!setup || !slot || !rows) return;
        fillCoords(*rows, k->salt);
        auto cb = setup->commandBuffer();
        CHECK(cb->blit(*rows, 0, whole(*rows), *slot, 0, whole(*slot), false));
        CHECK(run(*cb));
        gpu.disown(slot->buffer()->bo());
    }
    CHECK(serviceScanoutShot(gpu, q, last, nullptr));
    CHECK(!k->submissions && !k->replies && !last);
    k->next = {0x123456789ull, 0, 51, 0, 0};
    k->dirtyNextBuffers(3);
    k->fault = ShotDriver::LateCompletion;
    CHECK(serviceScanoutShot(gpu, q, last, nullptr));
    CHECK(k->reply.op == 1 && k->submissions == 1 && k->waits == 1 && k->badWords == 0);
    CHECK_EQ(k->stats().ubwcReads, 1u);
    CHECK_EQ(k->liveBuffers(), 0u);
    const auto old = k->out;
    CHECK(serviceScanoutShot(gpu, q, last, nullptr)); // stale ticket
    CHECK(k->reply.op == 2 && !k->reply.fence && k->submissions == 1);
    k->fault = ShotDriver::Good;
    k->next.ticket++;
    // New, blank protected slot. No bytes of the previous job may escape.
    k->next.sid++;
    k->addSurface(52, 1080, 2400, 4352, 0x42475241u, 0, kHakiosScanoutUbwc);
    k->salt = 0;
    k->dirtyNextBuffers(3);
    CHECK(serviceScanoutShot(gpu, q, last, nullptr));
    CHECK(k->reply.op == 1 && k->out != old && k->submissions == 2 && k->waits == 2);
    CHECK_EQ(k->badWords, 0u);
    CHECK_EQ(k->liveBuffers(), 0u);
    CHECK_EQ(k->stats().faults, 0u);
    gpu.closeQueue(q);
}

TEST(scanout_ubwc_shot_requires_this_submission_and_completed_gpu_tail) {
    for (auto fault : {ShotDriver::RejectSubmit, ShotDriver::NoWait, ShotDriver::LostTail, ShotDriver::Reset,
                       ShotDriver::Expired, ShotDriver::RefusePoll, ShotDriver::Good}) {
        auto driver = std::make_unique<ShotDriver>();
        auto* k = driver.get();
        k->fault = fault;
        k->next = {5, 0, 53, 0, 0};
        k->addSurface(53, 1080, 2400, 4352, 0x42475241u, 0, fault == ShotDriver::Good ? 1 : kHakiosScanoutUbwc);
        Gpu gpu(std::move(driver), true);
        gpu.setScanoutUbwc(true);
        uint32_t q = 0;
        uint64_t last = 0;
        CHECK_EQ(gpu.newQueue(0, &q), 0);
        const bool again = serviceScanoutShot(gpu, q, last, nullptr);
        CHECK(again == (fault == ShotDriver::RejectSubmit || fault == ShotDriver::Expired || fault == ShotDriver::Good));
        if (fault == ShotDriver::RefusePoll) CHECK(!k->replies);
        else CHECK(k->replies == 1 && k->reply.op == 2 && !k->reply.handle && k->reply.fence == k->submitted);
        CHECK_EQ(k->submissions, unsigned(fault != ShotDriver::RefusePoll && fault != ShotDriver::Good && fault != ShotDriver::RejectSubmit));
        CHECK_EQ(k->liveBuffers(), 0u);
        gpu.closeQueue(q);
    }
}
#endif
