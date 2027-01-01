// What a review of the sampled read-only buffers and of the narrow buffers' offsets found (1 January 2027), each with the shader that
// showed it: a fetch of the render target takes a texture slot too, words go through byte pointers, a program leaves its bindings
// to the next one, two stages can have more buffers than one table, and a buffer may be bound at its very end.
#include <cstdio>
#include <cstring>
#include <vector>
#include "arcturus-engine/arcturus_engine.h"
#include "arcturus-engine/command.hpp"
#include "arcturus-engine/compiler.hpp"
#include "arcturus-engine/fake_gpu.hpp"
#include "arcturus-engine/render.hpp"
#include "arcturus-engine/texture.hpp"
#include "test.hpp"

#ifdef ARCTURUS_ENGINE_MESA
using namespace arcturus::engine;
namespace {
std::vector<uint8_t> bitcode(const char* name) {
    std::vector<uint8_t> bytes;
    FILE* f = fopen((std::string("out/host/kernels/") + name + ".bc").c_str(), "rb");
    CHECK(f != nullptr);
    if (!f) return bytes;
    uint8_t b[4096];
    size_t n;
    while ((n = fread(b, 1, sizeof b, f)) > 0) bytes.insert(bytes.end(), b, b + n);
    fclose(f);
    return bytes;
}

unsigned count(const std::string& s, const char* word) {
    unsigned n = 0;
    for (size_t at = 0; (at = s.find(word, at)) != std::string::npos; at += strlen(word)) n++;
    return n;
}

std::unique_ptr<CompiledKernel> kernel(const char* name) {
    const auto b = bitcode(name);
    std::string why;
    auto k = compileAir(b.data(), b.size(), &why);
    CHECK(k != nullptr);
    if (!k) std::fprintf(stderr, "       %s: %s\n", name, why.c_str());
    return k;
}

struct Sampling {   // metal_isam_ssbo for the length of a test
    explicit Sampling(bool on) : was(compilerSetIsamSsbo(on)) {}
    ~Sampling() { compilerSetIsamSsbo(was); }
    bool was;
};

struct Rig {
    Rig() {
        auto f = std::make_unique<FakeGpu>();
        gpu = std::make_unique<Gpu>(std::move(f));
    }
    std::unique_ptr<Gpu> gpu;
    std::shared_ptr<Buffer> buffer(uint64_t n) { std::string why; return newBuffer(*gpu, n, &why); }
    std::string dispatch(const Kernel& k, const Bindings& b) {
        std::string why;
        auto program = buffer(4ull * k.numWords), table = buffer(compute::kTableBytes);
        memcpy(program->contents(), k.words, 4ull * k.numWords);
        pm4::Stream s;
        const uint32_t groups[3] = {1, 1, 1}, local[3] = {8, 1, 1};
        return compute::encode(s, k, groups, local, b, nullptr, program->gpuAddress(), table->gpuAddress(),
                               static_cast<uint8_t*>(table->contents()), &why) ? "ok" : why;
    }
};

// one draw through the C interface, as the plug-in makes it: "" when the command buffer took it
struct Drawer {
    Drawer() : device(arcturus_engine_open_fake()), queue(arcturus_engine_queue_new(device)), buf(arcturus_engine_buffer_new(device, 8192)) {}
    ~Drawer() { arcturus_engine_buffer_free(buf); arcturus_engine_queue_free(queue); arcturus_engine_close(device); }
    std::string draw(const char* vs, const char* fs, unsigned format, bool blend, unsigned index, uint64_t offset, unsigned also = ~0u) {
        const auto v = bitcode(vs), f = bitcode(fs);
        auto* p = arcturus_engine_program_new_bitcode(v.data(), v.size(), f.data(), f.size(), format);
        if (!p) return std::string("no pipeline: ") + arcturus_engine_error();
        auto* t = arcturus_engine_texture_new(device, 2, format, 512, 512, 7);
        if (!t) { arcturus_engine_program_free(p); return std::string("no target: ") + arcturus_engine_error(); }
        arcturus_engine_program_set_blend(p, blend, 0, 0, 1, 5, 1, 5, 15);
        auto* cb = arcturus_engine_cb_new(queue);
        arcturus_engine_render_pass rp{};
        rp.color0 = t;
        rp.store_action = 1;
        rp.load_action = 2;
        arcturus_engine_buffer* b[21] = {};
        uint64_t off[21] = {};
        b[index] = buf;
        off[index] = offset;
        if (also < 21) b[also] = buf;
        const unsigned n = 21;
        std::string said = arcturus_engine_cb_draw(cb, p, &rp, nullptr, nullptr, 3, 0, 3, 1, b, off, n, b, off, n) ? arcturus_engine_error() : "";
        if (said.empty()) {
            arcturus_engine_cb_commit(cb, nullptr, nullptr);
            arcturus_engine_cb_wait(cb);
            said = arcturus_engine_cb_error(cb);
        }
        arcturus_engine_cb_free(cb);
        arcturus_engine_texture_free(t);
        arcturus_engine_program_free(p);
        return said;
    }
    arcturus_engine_device* device;
    arcturus_engine_queue* queue;
    arcturus_engine_buffer* buf;
};
}  // namespace

TEST(a_sampled_buffer_leaves_the_render_targets_fetch_its_texture_slot) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (bool on : {false, true}) {
        Sampling sampling(on);
        {   // alone it is sampled
            const auto f = bitcode("buf_pick_fs");
            std::string why;
            auto stage = compileStage(f.data(), f.size(), &why);
            CHECK(stage != nullptr);
            if (stage) CHECK_EQ(count(stage->listing, "isam"), on ? 1u : 0u);
        }
        Drawer d;
        arcturus_engine_enable_xr_round(1);
        arcturus_engine_device_set_xr(d.device, 1);
        for (unsigned format : {80u, 552u, 554u}) for (bool blend : {false, true}) {
            const std::string said = d.draw("tri_flat_vs", "buf_pick_fs", format, blend, 0, 0);
            CHECK(said.empty());
            if (!said.empty()) std::fprintf(stderr, "       sampling %d, format %u, blend %d: %s\n", on, format, blend, said.c_str());
        }
        arcturus_engine_enable_xr_round(0);
    }
}

TEST(words_through_byte_pointers_stay_one_load_and_one_store) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (bool on : {false, true}) {
        Sampling sampling(on);
        auto k = kernel("buf_wide_bytes");
        if (!k) return;
        CHECK_EQ(k->kernel.byteSlots, 3u);      // (bytes: they may still begin anywhere)
        CHECK_EQ(count(k->listing, "ldib."), 1u);
        CHECK_EQ(count(k->listing, "stib."), 1u);
        CHECK_EQ(count(k->listing, "atomic."), 0u);
    }
}

TEST(only_loads_of_one_or_two_components_are_sampled) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    Sampling sampling(true);
    auto four = kernel("buf_four");
    if (!four) return;
    CHECK_EQ(count(four->listing, "isam"), 0u);
    CHECK_EQ(count(four->listing, "ldib."), 1u);
    const auto f = bitcode("buf_many_fs");
    std::string why;
    auto sampled = compileStage(f.data(), f.size(), &why);
    compilerSetIsamSsbo(false);
    auto plain = compileStage(f.data(), f.size(), &why);
    compilerSetIsamSsbo(true);
    CHECK(sampled != nullptr && plain != nullptr);
    if (!sampled || !plain) return;
    CHECK_EQ(plain->stage.k.pvtmemSize, 0u);
    CHECK_EQ(sampled->stage.k.pvtmemSize, 0u);
    CHECK_EQ(sampled->stage.k.maxReg, plain->stage.k.maxReg);
}

TEST(what_another_program_left_bound_refuses_nothing) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    Rig r;
    auto k = kernel("buf_gap");
    if (!k) return;
    CHECK_EQ(k->kernel.ssboUndeclared, 2u);
    auto a = r.buffer(64), b = r.buffer(64), c = r.buffer(64);
    for (uint64_t at : {0u, 3u, 4u, 64u, 67u}) {
        const std::string said = r.dispatch(k->kernel, Bindings{{Binding{a.get(), 0}, Binding{b.get(), at}, Binding{c.get(), 0}}, {}, {}, {}});
        CHECK(said == "ok");
        if (said != "ok") std::fprintf(stderr, "       buffer 1 at %u: %s\n", unsigned(at), said.c_str());
    }
    // ...and its own at such an offset still does
    CHECK(r.dispatch(k->kernel, Bindings{{Binding{a.get(), 3}, Binding{}, Binding{c.get(), 0}}, {}, {}, {}}) != "ok");
    Drawer d;
    for (uint64_t at : {0u, 3u, 4u, 8191u}) {
        const std::string said = d.draw("tri_flat_vs", "buf_fs15", 80, false, 3, at, 15);
        CHECK(said.empty());
        if (!said.empty()) std::fprintf(stderr, "       fragment buffer 3 at %u: %s\n", unsigned(at), said.c_str());
    }
}

TEST(two_stages_past_31_buffer_slots_still_make_a_pipeline) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (bool on : {false, true}) {
        Sampling sampling(on);
        const auto v = bitcode("buf_vs20"), f = bitcode("buf_fs15");
        auto* p = arcturus_engine_program_new_bitcode(v.data(), v.size(), f.data(), f.size(), 80);
        CHECK(p != nullptr);
        if (p) arcturus_engine_program_free(p);
    }
}

TEST(a_read_only_buffer_bound_at_its_end_reads_nothing_and_runs) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    for (bool on : {false, true}) {
        Sampling sampling(on);
        Rig r;
        auto k = kernel("isam_read");
        if (!k) return;
        TextureDesc desc;
        desc.format = PixelFormat::kRGBA32Uint;
        desc.width = 64;
        desc.height = 32;
        desc.usage = kTextureUsageWrite;
        std::string why;
        auto out = Texture::make(*r.gpu, desc, &why);
        auto a = r.buffer(64);
        const std::string said = r.dispatch(k->kernel, Bindings{{Binding{a.get(), 64}, Binding{a.get(), 64}, Binding{a.get(), 64}}, {out.get()}, {}, {}});
        CHECK(said == "ok");
        if (said != "ok") std::fprintf(stderr, "       %s\n", said.c_str());
    }
}
#endif