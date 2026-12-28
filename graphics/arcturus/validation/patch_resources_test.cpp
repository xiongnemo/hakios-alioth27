// SPDX-License-Identifier: MIT
#include "arcturus-engine/a6xx.hpp"
#include "arcturus-engine/arcturus_engine.h"
#include "arcturus-engine/compiler.hpp"
#include "arcturus-engine/fake_gpu.hpp"
#include "test.hpp"

#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

using namespace arcturus::engine;

namespace {
std::vector<uint8_t> patchBitcode(const char* name) {
    std::ifstream f(std::string("out/host/kernels/") + name + ".bc", std::ios::binary);
    CHECK(f.good());
    return {std::istreambuf_iterator<char>(f), {}};
}
}

TEST(apple3_patch_resources_and_msaa) {
    if (!hasCompiler() || a6xx::kChipId != 0x06050002u) return;
    const bool saved = compilerSetApple3(false);
    const auto bc = patchBitcode("apple3_patch_resources");
    const auto fs = patchBitcode("apple3_patch_fs");
    FakeGpu* model = nullptr;
    auto* dev = openFakeDevice(model);
    arcturus_engine_device_set_apple3(dev, 1);
    auto* q = arcturus_engine_queue_new(dev);
    arcturus_engine_patch_pipeline l{};
    l.patch_type = 2;
    l.points = 4;
    l.attributes = 2;
    l.inputs[0] = {3, 16, 0, 0, 0, 0};
    l.inputs[1] = {4, 32, 8, 0, 0, 0};
    l.maximum = 4;
    l.partition = 1;
    l.index_bytes = 2;
    auto make = [&](unsigned samples) {
        return arcturus_engine_program_new_patches(bc.data(), bc.size(), nullptr, 0, fs.data(), fs.size(), nullptr, 0, &l, 70, samples);
    };
    CHECK(!make(1));
    compilerSetApple3(true);
    CHECK(!make(8));
    std::string why;
    auto hull = compilePatchHull(true, false, false, 4, 2, &why);
    CHECK(hull);
    if (hull) {
        auto plain = compilePatchDomain(bc.data(), bc.size(), *hull, &why, {}, 5);
        auto remap = compilePatchDomain(bc.data(), bc.size(), *hull, &why, {}, 6);
        CHECK(plain && remap);
        if (plain && remap) {
            CHECK_EQ(plain->stage->stage.k.numSsbos, 7u);
            CHECK_EQ(remap->stage->stage.k.numSsbos, 8u);
            CHECK(plain->stage->words != remap->stage->words);
        }
        CHECK(!compilePatchDomain(bc.data(), bc.size(), *hull, &why, {}, 30));
    }
    l.inputs[1].offset = 20;
    CHECK(!make(1));
    l.inputs[1].offset = 8;
    l.inputs[1].buffer = 3;
    CHECK(!make(1));
    l.inputs[1].buffer = 4;
    for (unsigned samples : {1, 2, 4}) {
        auto* p = make(samples);
        CHECK(p);
        if (!p) { std::printf("patch resources: %s\n", arcturus_engine_error()); continue; }
        CHECK_EQ(arcturus_engine_program_resource_count(p, 0), 5u);
        CHECK_EQ(arcturus_engine_program_resource_count(p, 1), 2u);
        CHECK_EQ(arcturus_engine_program_set_samples(p, samples), 0);
        CHECK_EQ(arcturus_engine_program_set_samples(p, samples == 1 ? 2 : 1), -1);
        arcturus_engine_render_pass pass{};
        pass.color0 = samples == 1 ? arcturus_engine_texture_new(dev, 2, 70, 64, 64, 5) :
            arcturus_engine_texture_new_multisample(dev, 70, 64, 64, samples, 4);
        if (samples > 1) pass.resolve[0] = arcturus_engine_texture_new(dev, 2, 70, 64, 64, 5);
        pass.load_action = 2;
        pass.store_action = 1;
        arcturus_engine_patch_draw batch{};
        batch.points = 4;
        batch.count = batch.instances = 1;
        batch.factors = arcturus_engine_buffer_new(dev, 12);
        batch.control_indices = arcturus_engine_buffer_new(dev, 10);
        batch.control_offset = 2;
        arcturus_engine_buffer* v[5];
        for (auto& b : v) b = arcturus_engine_buffer_new(dev, 256);
        uint64_t offsets[] = {16, 32, 48, 16, 32};
        arcturus_engine_buffer* fragment[] = {nullptr, arcturus_engine_buffer_new(dev, 16)};
        arcturus_engine_texture* paint[] = {nullptr, arcturus_engine_texture_new(dev, 2, 70, 4, 4, 1)};
        const uint32_t marker = 0x13579bdf;
        std::memcpy(static_cast<uint8_t*>(arcturus_engine_buffer_contents(v[0])) + offsets[0], &marker, sizeof marker);
        auto address = [&](unsigned i) { return arcturus_engine_buffer_gpu_address(v[i]) + offsets[i]; };
        const uint64_t cp0 = address(3), cp1 = address(4), value = address(1), palette = address(2);
        const uint64_t fragmentAddress = arcturus_engine_buffer_gpu_address(fragment[1]);
        arcturus_engine_sampler_desc sd{};
        sd.normalized_coordinates = 1;
        sd.max_anisotropy = 1;
        arcturus_engine_texture* tex[] = {nullptr, arcturus_engine_texture_new(dev, 2, 70, 2, 2, 1)};
        arcturus_engine_sampler* sam[] = {nullptr, arcturus_engine_sampler_new(dev, &sd)};
        CHECK(tex[1] && sam[1]);
        auto draw = [&](arcturus_engine_cb* cb) {
            arcturus_engine_cb_set_vertex_textures(cb, tex, 2, sam, 2);
            return arcturus_engine_cb_draw_patches(cb, p, &pass, nullptr, nullptr, &batch, v, offsets, 5, fragment, nullptr, 2,
                                                    paint, 2, nullptr, 0);
        };
        auto* bad = arcturus_engine_cb_new(q);
        offsets[1] = 4;
        CHECK_EQ(draw(bad), -1);
        offsets[1] = 32;
        offsets[4] = 236;   // 20 bytes remain but the attribute ends at 24
        CHECK_EQ(draw(bad), -1);
        offsets[4] = 32;
        auto* savedPalette = v[2];
        v[2] = nullptr;
        CHECK_EQ(draw(bad), -1);
        v[2] = savedPalette;
        unsigned draws = 0;
        arcturus_engine_cb_counts(bad, nullptr, &draws, nullptr, nullptr, nullptr);
        CHECK_EQ(draws, 0u);
        arcturus_engine_cb_free(bad);
        // The target's count is fixed for both variants of a patch PSO.
        if (samples > 1) {
            auto* mismatch = arcturus_engine_cb_new(q);
            auto* ms = pass.color0;
            pass.color0 = pass.resolve[0];
            pass.resolve[0] = nullptr;
            CHECK_EQ(draw(mismatch), -1);
            CHECK(std::strstr(arcturus_engine_error(), "sample count"));
            pass.resolve[0] = pass.color0;
            pass.color0 = ms;
            arcturus_engine_cb_free(mismatch);
        }
        const auto before = model->stats();
        arcturus_engine_queue_set_deferred(q, 1);
        auto* cb = arcturus_engine_cb_new(q);
        arcturus_engine_cb_set_gmem(cb, 1);
        arcturus_engine_cb_set_gmem_min_draws(cb, 0);
        arcturus_engine_cb_set_gmem_binning(cb, 1);
        CHECK_EQ(draw(cb), 0);
        pass.load_action = 1;
        batch.patch_indices = arcturus_engine_buffer_new(dev, 4);
        CHECK_EQ(draw(cb), 0);
        arcturus_engine_program_free(p);
        for (auto b : v) arcturus_engine_buffer_free(b);
        arcturus_engine_buffer_free(fragment[1]);
        arcturus_engine_texture_free(paint[1]);
        arcturus_engine_buffer_free(batch.control_indices);
        arcturus_engine_buffer_free(batch.patch_indices);
        arcturus_engine_buffer_free(batch.factors);
        arcturus_engine_texture_free(tex[1]);
        arcturus_engine_sampler_free(sam[1]);
        arcturus_engine_texture_free(pass.color0);
        arcturus_engine_texture_free(pass.resolve[0]);
        arcturus_engine_cb_counts(cb, nullptr, &draws, nullptr, nullptr, nullptr);
        CHECK_EQ(draws, 2u);
        CHECK(std::strstr(arcturus_engine_cb_gmem_refusal(cb), "tessellation"));
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_wait(cb);
        CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
        if (*arcturus_engine_cb_error(cb)) std::printf("patch packet: %s\n", arcturus_engine_cb_error(cb));
        const auto after = model->stats();
        CHECK_EQ(after.draws - before.draws, 2u);
        CHECK_EQ(after.tiles, before.tiles);
        CHECK_EQ(after.binningPasses, before.binningPasses);
        CHECK_EQ(after.copies - before.copies, unsigned(samples > 1));
        const auto& d = after.lastDraw;
        CHECK_EQ(d.samples, samples);
        CHECK_EQ(d.vsTextureCount, 0u);
        CHECK_EQ(d.dsTextureCount, 2u);
        CHECK_EQ(d.fsTextureCount, 2u);
        CHECK(d.dsTexConst != d.fsTexConst);
        CHECK_EQ(d.dsSamplerCount, 2u);
        CHECK_EQ(d.vsUbos, 0u);
        CHECK_EQ(d.dsUboBases.size(), 3u);
        if (d.dsUboBases.size() == 3) CHECK_EQ(d.dsUboBases[2], palette);
        bool foundMarker = false;
        for (const auto& c : d.dsConsts) if (!c.words.empty() && c.words[0] == marker) foundMarker = true;
        CHECK(foundMarker);
        // [factor, params, remap, cp0, cp1, indices, hole, DS 1, hole, FS 1].
        const auto& bases = d.patchIboBases;
        CHECK_EQ(bases.size(), 10u);
        if (bases.size() == 10) {
            CHECK_EQ(bases[3], cp0);
            CHECK_EQ(bases[4], cp1);
            CHECK_EQ(bases[7], value);
            CHECK_EQ(bases[9], fragmentAddress);
        }
        arcturus_engine_cb_free(cb);
        arcturus_engine_queue_set_deferred(q, 0);
    }
    arcturus_engine_queue_free(q);
    arcturus_engine_close(dev);
    compilerSetApple3(saved);
}

TEST(apple3_patch_sparse_domain_maps_to_the_dense_hull) {
    if (!hasCompiler() || a6xx::kChipId != 0x06050002u) return;
    const bool saved = compilerSetApple3(true);
    const auto bc = patchBitcode("apple3_patch_layout");
    KernelStageInput input;
    input.attributes = {{2, 29, 0, 0}, {7, 29, 0, 3}, {29, 30, 0, 4}};
    input.layouts = {{0, 8, 4, 1}, {3, 8, 3, 1}, {4, 12, 4, 1}};
    StageInScope stage(&input);
    std::string why;
    auto h = compilePatchHull(true, true, false, 32, 3, &why);
    CHECK(h);
    if (h) {
        auto compile = [&] { return compilePatchDomain(bc.data(), bc.size(), *h, &why, {}, 6); };
        auto d = compile();
        CHECK(d);
        if (!d) std::printf("patch layout: %s\n", why.c_str());
        if (d) {
            CHECK_EQ(d->controlPoints, 32u);
            CHECK_EQ(d->inputMapWords, 16u);
            CHECK_EQ(d->inputMap[13], 0u);
            CHECK_EQ(d->inputMap[14], 128u);
            CHECK_EQ(d->inputMap[15], 256u);
            input.attributes[2].format = 29;
            CHECK(!compile());
            input.attributes[2].format = 30;
            input.layouts[1].stepFunction = 4;
            CHECK(!compile());
            input.layouts[1].stepFunction = 3;
            input.attributes[2].location = 28;
            CHECK(!compile());
        }
    }
    compilerSetApple3(saved);
}

TEST(apple3_patch_mixed_record_sizes_submit_the_32_point_draw) {
    if (!hasCompiler() || a6xx::kChipId != 0x06050002u) return;
    const bool saved = compilerSetApple3(true);
    const auto bc = patchBitcode("apple3_patch_layout");
    const auto fs = patchBitcode("tri_color_fs");
    arcturus_engine_patch_pipeline l{};
    l.patch_type = 2;
    l.points = 32;
    l.attributes = 3;
    l.inputs[0] = {0, 8, 0, 2, 29, 0};
    l.inputs[1] = {3, 8, 0, 7, 29, 1};
    l.inputs[2] = {4, 12, 0, 29, 30, 0};
    l.maximum = 16;
    l.factor_step = 1;
    l.partition = 1;
    auto make = [&] {
        return arcturus_engine_program_new_patches(bc.data(), bc.size(), nullptr, 0,
                                                  fs.data(), fs.size(), nullptr, 0, &l, 70, 1);
    };
    l.maximum = 17;
    CHECK(!make());
    l.maximum = 16;
    l.points = 33;
    CHECK(!make());
    l.points = 32;
    l.inputs[2].location = 7;
    CHECK(!make());
    l.inputs[2].location = 29;
    l.inputs[2].offset = 4;
    CHECK(!make());
    l.inputs[2].offset = 0;
    l.inputs[1].buffer = 0;    // one buffer cannot have both step functions
    CHECK(!make());
    l.inputs[1].buffer = 3;
    auto* p = make();
    CHECK(p);
    if (p) {
        FakeGpu* model = nullptr;
        auto* dev = openFakeDevice(model);
        arcturus_engine_device_set_apple3(dev, 1);
        auto* q = arcturus_engine_queue_new(dev);
        auto* cb = arcturus_engine_cb_new(q);
        arcturus_engine_render_pass pass{};
        pass.color0 = arcturus_engine_texture_new(dev, 2, 70, 64, 32, 5);
        pass.load_action = 2;
        pass.store_action = 1;
        arcturus_engine_patch_draw batch{};
        batch.points = 32;
        batch.count = 2;
        batch.instances = 1;
        batch.factors = arcturus_engine_buffer_new(dev, 24);
        arcturus_engine_buffer* vs[5] = {};
        vs[0] = arcturus_engine_buffer_new(dev, 64 * 8);
        vs[3] = arcturus_engine_buffer_new(dev, 2 * 8);
        vs[4] = arcturus_engine_buffer_new(dev, 64 * 12);
        uint64_t offsets[5] = {};
        auto draw = [&] {
            return arcturus_engine_cb_draw_patches(cb, p, &pass, nullptr, nullptr, &batch, vs, offsets, 5,
                                                    nullptr, nullptr, 0, nullptr, 0, nullptr, 0);
        };
        for (unsigned slot : {0, 3, 4}) {
            offsets[slot] = 4; // one word short of either 2 patches or 64 points
            CHECK_EQ(draw(), -1);
            offsets[slot] = 0;
        }
        CHECK_EQ(draw(), 0);
        batch.patch_indices = arcturus_engine_buffer_new(dev, 8);
        pass.load_action = 1;
        CHECK_EQ(draw(), 0);
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_wait(cb);
        CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
        if (*arcturus_engine_cb_error(cb)) std::printf("patch layout packet: %s\n", arcturus_engine_cb_error(cb));
        const auto after = model->stats();
        CHECK_EQ(after.draws, 2u);
        const auto& bases = after.lastDraw.patchIboBases;
        CHECK_EQ(bases.size(), 6u);
        if (bases.size() == 6) {
            CHECK_EQ(bases[3], arcturus_engine_buffer_gpu_address(vs[0]));
            CHECK_EQ(bases[4], arcturus_engine_buffer_gpu_address(vs[3]));
            CHECK_EQ(bases[5], arcturus_engine_buffer_gpu_address(vs[4]));
        }
        arcturus_engine_cb_free(cb);
        for (auto* b : vs) if (b) arcturus_engine_buffer_free(b);
        arcturus_engine_texture_free(pass.color0);
        arcturus_engine_buffer_free(batch.factors);
        arcturus_engine_buffer_free(batch.patch_indices);
        arcturus_engine_queue_free(q);
        arcturus_engine_close(dev);
        arcturus_engine_program_free(p);
    } else {
        std::printf("layout pipeline: %s\n", arcturus_engine_error());
    }
    compilerSetApple3(saved);
}

TEST(apple3_patch_vertex_uses_each_attributes_own_step_and_width) {
    if (!hasCompiler() || a6xx::kChipId != 0x06050002u) return;
    const bool saved = compilerSetApple3(true);
    PatchInputs inputs{};
    inputs.count = 2;
    inputs.attributes[0] = {0, 0, 2};
    inputs.attributes[1] = {1, 0, 3};
    inputs.streams[0] = {0, 8, 8, false};
    inputs.streams[1] = {1, 16, 12, true};
    std::string why;
    for (bool remap : {false, true}) {
        auto compile = [&] { return compilePatchVertex(true, remap, 2, 32, 2, &why, &inputs); };
        auto mixed = compile();
        inputs.streams[1].perPatch = false;
        auto allPoints = compile();
        inputs.streams[1].perPatch = true;
        inputs.attributes[1].components = 4;
        inputs.streams[1].bytes = 16;
        auto wide = compile();
        inputs.attributes[1].components = 3;
        inputs.streams[1].bytes = 12;
        CHECK(mixed && allPoints && wide);
        if (mixed && allPoints && wide) {
            CHECK(mixed->words != allPoints->words);
            CHECK(mixed->words != wide->words);
        }
        inputs.attributes[1].offset = 8;
        CHECK(!compile());
        inputs.attributes[1].offset = 0;
    }
    compilerSetApple3(saved);
}
