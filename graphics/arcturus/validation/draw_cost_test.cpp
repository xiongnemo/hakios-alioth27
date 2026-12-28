// Synthetic draw lists shaped like two window-server workloads. No system binaries or shader captures.
// SPDX-License-Identifier: MIT
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <vector>
#include "arcturus-engine/command.hpp"
#include "arcturus-engine/fake_gpu.hpp"
#include "arcturus-engine/texture.hpp"
#include "fixtures/tri_color_vs_air.hpp"
#include "fixtures/tri_fb_fs_air.hpp"
#include "fixtures/tri_flat_fs_air.hpp"
#include "fixtures/tri_tex_fs_air.hpp"
#include "fixtures/tri_upos_vs_air.hpp"
#include "test.hpp"

using namespace arcturus::engine;
extern "C" void hakios_bench_mark(int encoding) __attribute__((weak));

namespace {
// Save the *inputs* of the first submission of each shape, before the fake writes even one byte.
// The main IB alone would miss the draws replayed in tiles, draw groups and descriptor tables.
// The fake allocates deterministic handles and addresses. No process addresses are saved.
class Capture : public FakeGpu {
public:
    explicit Capture(FILE* file) : file_(file) {}
    int call(uint32_t request, void* data, size_t size) override {
        if (request == kGemSubmit && file_ != nullptr) {
            const auto* s = static_cast<const MsmGemSubmit*>(data);
            const auto* bos = reinterpret_cast<const MsmSubmitBo*>(uintptr_t(s->bos));
            const auto* cmds = reinterpret_cast<const MsmSubmitCmd*>(uintptr_t(s->cmds));
            auto write = [&](const void* p, size_t count) { CHECK_EQ(std::fwrite(p, 1, count, file_), count); };
            write(&s->nr_cmds, sizeof s->nr_cmds);
            write(cmds, sizeof(*cmds) * s->nr_cmds);
            write(&s->nr_bos, sizeof s->nr_bos);
            write(bos, sizeof(*bos) * s->nr_bos);
            for (unsigned i = 0; i < s->nr_bos; i++) {
                const uint64_t bytes = sizes_.at(bos[i].handle);
                const auto all = memory(bos[i].presumed, bytes);
                CHECK_EQ(all.size(), bytes);
                write(&bytes, sizeof bytes);
                write(all.data(), all.size());
            }
            file_ = nullptr;
        }
        const int e = FakeGpu::call(request, data, size);
        if (e == 0 && request == kGemNew && file_ != nullptr) {
            const auto* b = static_cast<const MsmGemNew*>(data);
            sizes_[b->handle] = b->size;
        }
        return e;
    }
private:
    FILE* file_;
    std::map<uint32_t, uint64_t> sizes_;
};

void encodeList(bool editor, bool tiled, int rounds, FILE* file) {
    auto capture = std::make_unique<Capture>(file);
    auto* fake = capture.get();
    Gpu gpu(std::move(capture));
    std::string why;
    auto queue = CommandQueue::make(gpu, &why);
    auto make = [&](unsigned w, unsigned h) {
        TextureDesc d;
        d.width = w;
        d.height = h;
        d.usage = kTextureUsageRead | kTextureUsageRenderTarget;
        return Texture::make(gpu, d, &why);
    };
    auto full = make(editor ? 1080 : 828, editor ? 2400 : 1792);
    auto small = make(224, 224), other = make(128, 128);
    auto src = make(96, 96), alt = make(128, 96);
    auto data = newBuffer(gpu, 4096, &why);
    Sampler smp;
    if (!queue || !data || !full || !small || !other || !src || !alt || !makeSampler(SamplerDesc{}, &smp, &why)) {
        CHECK(false);
        return;
    }
    const Program tex{kernels::tri_color_vs_air, kernels::tri_tex_fs_air, Linkage{}, "image"};
    const Program fetch{kernels::tri_upos_vs_air, kernels::tri_fb_fs_air, Linkage{}, "fetch"};
    const Program flat{kernels::tri_upos_vs_air, kernels::tri_flat_fs_air, Linkage{}, "solid"};
    Bindings vs, fs, empty;
    vs.buffers.resize(1);
    fs.samplers = {&smp};
    fs.textures.resize(1);
    std::vector<double> times;
    for (int sample = 0; sample < rounds; ++sample) {
        auto cb = queue->commandBuffer();
        unsigned draws = 0, fetches = 0, shortPasses = 0;
        if (hakios_bench_mark) hakios_bench_mark(1);
        const auto t0 = std::chrono::steady_clock::now();
        for (unsigned n = 0; n < (editor ? 57u : 1u); ++n) {
            // Editor: three measured large passes. Approximate the remaining 144 draws by 36 triples
            // and 18 pairs on alternating small surfaces. Calculator: one long mostly fetching pass.
            const bool large = !editor || n == 0 || n == 2 || n == 6;
            unsigned count = 107, reads = 105;
            if (editor) {
                count = n == 0 ? 3 : n == 2 ? 12 : n == 6 ? 10 : ++shortPasses <= 36 ? 3 : 2;
                reads = n == 2 ? 2 : n == 6 ? 4 : 0;
            }
            RenderPass pass;
            pass.color0 = large ? full.get() : n % 2 ? small.get() : other.get();
            Draw d;
            d.vertexCount = 6;
            d.viewport = Viewport{0, 0, double(pass.color0->width()), double(pass.color0->height()), 0, 1};
            render::Options o;
            o.gmem = o.gmemBinning = tiled && large;
            for (unsigned i = 0; i < count; ++i) {
                const Program& pipeline = i >= count - reads ? fetch : i && i % 3 == 1 ? flat : tex;
                vs.buffers[0] = Binding{data.get(), (draws % 16) * 128};
                fs.textures[0] = (draws & 1) ? src.get() : alt.get();
                if (!cb->draw(pipeline, pass, d, &pipeline == &tex ? empty : vs, &pipeline == &tex ? fs : empty, o)) {
                    std::fprintf(stderr, "draw %u: %s\n", draws, cb->error().c_str());
                    CHECK(false);
                    return;
                }
                ++draws;
                fetches += pipeline.fs.fbRead != 0;
            }
        }
        const auto t1 = std::chrono::steady_clock::now();
        if (hakios_bench_mark) hakios_bench_mark(0);
        CHECK_EQ(draws, editor ? 169u : 107u);
        CHECK_EQ(fetches, editor ? 6u : 105u);
        times.push_back(std::chrono::duration<double, std::nano>(t1 - t0).count() / draws);
        cb->commit();
        cb->waitUntilCompleted();
        if (cb->status() != CommandBuffer::kCompleted) {
            std::fprintf(stderr, "%s %s\n", cb->error().c_str(), fake->stats().lastFault.c_str());
            CHECK(false);
            return;
        }
    }
    const auto stats = fake->stats();
    CHECK_EQ(stats.submits, unsigned(rounds));
    CHECK_EQ(stats.faults, 0u);
    CHECK_EQ(stats.binningPasses, tiled ? unsigned(rounds) * (editor ? 3 : 1) : 0u);
    std::sort(times.begin(), times.end());
    std::printf("       %s %s rounds=%d host ns/draw p50=%.1f p90=%.1f\n", editor ? "editor" : "calculator",
                tiled ? "tiles" : "sysmem", rounds, times[times.size() / 2], times[times.size() * 9 / 10]);
}
} // namespace

TEST(draw_cost_two_compositor_shapes_with_and_without_binning) {
    const char* n = std::getenv("ARCTURUS_DRAW_ROUNDS");
    const int rounds = n ? std::atoi(n) : 1;
    const char* name = std::getenv("ARCTURUS_DRAW_CAPTURE");
    FILE* file = name ? std::fopen(name, "wb") : nullptr;
    if (rounds > 0 && rounds <= 1000 && (!name || file)) {
        for (bool editor : {true, false})
            for (bool tiled : {false, true}) encodeList(editor, tiled, rounds, file);
    } else {
        CHECK(false);
    }
    if (file) CHECK_EQ(std::fclose(file), 0);
}

namespace arcturus::engine {
bool appendDeduped(pm4::Stream& to, const pm4::Stream& from, CommandBuffer::RegShadow& regs);
}

// Every pattern of kept and omitted words within a packet, with kept commands on both sides,
// back-to-back omissions, a reset of the register shadow and a packet that grows the vector.
TEST(draw_cost_packet_spans_are_byte_exact) {
    pm4::Stream a, b;
    for (uint32_t r = 0; r < 1025; r++) {
        uint32_t value = r * 7;
        a.singleRegister(0x9000 + r, value);
        b.registers(0x9000 + r, &value, 1);
    }
    CHECK(a.words() == b.words());
    CommandBuffer::RegShadow regs;
    constexpr uint32_t base = 0x9000;
    for (uint32_t mask = 0; mask < 256; ++mask) {
        regs.clear();
        uint32_t values[8];
        for (unsigned i = 0; i < 8; ++i) {
            values[i] = i + 1;
            CHECK(!regs.hold(base + i, values[i] + ((mask >> i) & 1)));
        }
        pm4::Stream from, out, expected;
        from.waitForIdle();
        from.registers(base, values, 8);
        from.registers(base, values, 8);
        from.waitForMe();
        expected.nop();
        expected.waitForIdle();
        for (unsigned i = 0; i < 8;) {
            if (!(mask & (1u << i))) {
                ++i;
                continue;
            }
            const unsigned first = i;
            while (mask & (1u << i)) ++i;
            expected.registers(base + first, values + first, i - first);
        }
        expected.waitForMe();
        CHECK(!appendDeduped(out, from, regs));
        CHECK(out.words() == expected.words());
    }
}
