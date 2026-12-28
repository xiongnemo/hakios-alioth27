// Exercise the plug-in's sample-count policy without Mesa or a Metal framework.
#include "arcturus-engine/arcturus_engine.h"
#include "arcturus-engine/msaa_policy.h"
#include "arcturus-engine/compiler.hpp"
#include "arcturus-engine/stencil_copy.h"
#include "test.hpp"

#include <cstdint>
#include <cstring>
#include "arcturus-engine/a6xx.hpp"
#include <initializer_list>

TEST(msaa_caps_do_not_convert_unsupported_counts_to_two) {
    CHECK_EQ(hm_msaa_limit(0, nullptr, nullptr), 2u);
    CHECK_EQ(hm_msaa_limit(0, "", ""), 2u);
    CHECK_EQ(hm_msaa_limit(0, "2", "4\n"), 4u);
    CHECK_EQ(hm_msaa_limit(0, "4", "2\r\n"), 2u);
    CHECK_EQ(hm_msaa_limit(0, "2", "4x"), 2u);
    CHECK_EQ(hm_msaa_limit(0, "4", "22"), 4u);
    CHECK_EQ(hm_msaa_limit(0, "40", "0"), 2u);
    CHECK_EQ(hm_msaa_limit(0, "4", ""), 4u);
    for (unsigned limit : {2u, 4u}) {
        for (unsigned asked : {1u, 2u}) {
            CHECK(hm_supports_samples(limit, asked));
            CHECK_EQ(hm_target_samples(limit, asked), asked);
        }
        CHECK_EQ(hm_supports_samples(limit, 4), limit == 4);
        CHECK_EQ(hm_target_samples(limit, 4), limit);
        for (uint64_t asked : {0ull, 3ull, 8ull, 0x100000004ull}) {
            CHECK(!hm_supports_samples(limit, asked));
            CHECK_EQ(hm_target_samples(limit, asked), 0u);
        }
    }
}

TEST(msaa_alioth_reports_and_allocates_the_same_default) {
    constexpr uint32_t id = 0x06050002u;
    for (uint32_t chip : {0u, 0x06030500u, 0x06050001u, id, 0x06050003u}) {
        const unsigned expected = chip == id ? 4u : 2u;
        CHECK_EQ(hm_msaa_limit(chip, nullptr, nullptr), expected);
        CHECK_EQ(hm_msaa_limit(chip, "", ""), expected);
        CHECK_EQ(hm_msaa_limit(chip, "40", "8"), expected);
        CHECK_EQ(hm_msaa_limit(chip, "2", nullptr), 2u);
        CHECK_EQ(hm_msaa_limit(chip, "4", nullptr), 4u);
        CHECK_EQ(hm_msaa_limit(chip, "2", "4\n"), 4u);
        CHECK_EQ(hm_msaa_limit(chip, "4", "2\r\n"), 2u);
    }
}

// The diagonal in the 64x64 BGRA8 resolve test passes through both 2x sample
// locations. Claiming 4x while allocating 2x loses all the intermediate pixels.
// Check the plan and GPU allocation here. The on-device probe 9ms checks coverage.
TEST(msaa_sample_limit_reaches_the_heap_plan_and_gpu_allocation) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    CHECK(d != nullptr);
    if (d == nullptr) return;
    const unsigned usage = ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET;
    for (const char* cap : {"", "2", "4"}) {
        const uint32_t chip = uint32_t(arcturus_engine_gpu_id(d));
        const unsigned limit = hm_msaa_limit(chip, cap, nullptr);
        const unsigned expected = *cap ? unsigned(*cap - '0') : (chip == 0x06050002u ? 4u : 2u);
        CHECK_EQ(hm_supports_samples(limit, 4), expected == 4);
        const unsigned samples = hm_target_samples(limit, 4);
        uint64_t planned = 0;
        CHECK_EQ(arcturus_engine_texture_plan_bytes(4, 80, 64, 64, 1, 1, samples, usage, &planned), 0);
        CHECK_EQ(planned, 64u * 64 * 4 * expected);
        arcturus_engine_texture* ms = arcturus_engine_texture_new_multisample(d, 80, 64, 64, samples, usage);
        CHECK(ms != nullptr);
        if (ms == nullptr) continue;
        CHECK_EQ(arcturus_engine_texture_samples(ms), expected);
        CHECK_EQ(arcturus_engine_texture_allocated_bytes(ms), planned);
        arcturus_engine_texture_free(ms);
    }
    arcturus_engine_close(d);
}

// The descriptor plan, texture and command buffer must agree about the hidden D32
// prefix and keep the S8 plane alive even after the client releases the texture.
TEST(stencil8_allocations_and_clear_cover_one_two_and_four_samples) {
    auto* gpu = arcturus_engine_open_fake();
    auto* queue = arcturus_engine_queue_new(gpu);
    for (const unsigned samples : {1u, 2u, 4u}) {
        const unsigned usage = samples == 1 ? 5u : 4u;
        uint64_t bytes = 0;
        CHECK_EQ(arcturus_engine_texture_plan_bytes(samples == 1 ? 2 : 4, 253, 64, 64, 1, 1, samples, usage, &bytes), 0);
        auto* s = samples == 1 ? arcturus_engine_texture_new(gpu, 2, 253, 64, 64, usage)
                               : arcturus_engine_texture_new_multisample(gpu, 253, 64, 64, samples, usage);
        CHECK(s != nullptr);
        if (s == nullptr) continue;
        CHECK_EQ(arcturus_engine_texture_format(s), 253u);
        CHECK_EQ(arcturus_engine_texture_samples(s), samples);
        CHECK_EQ(arcturus_engine_texture_allocated_bytes(s), bytes);
        CHECK_EQ(arcturus_engine_texture_bytes_per_pixel(s), 1u);
        arcturus_engine_render_pass pass{};
        pass.stencil = s;
        pass.stencil_load_action = 2;
        pass.stencil_store_action = 1;
        pass.clear_stencil = 0x5a;
        auto* cb = arcturus_engine_cb_new(queue);
        CHECK_EQ(arcturus_engine_cb_clear(cb, &pass), 0);
        arcturus_engine_texture_free(s);
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_wait(cb);
        CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
        arcturus_engine_cb_free(cb);
    }
    CHECK(arcturus_engine_texture_new_levels(gpu, 2, 253, 64, 64, 2, 4) == nullptr);
    CHECK(arcturus_engine_texture_new_multisample(gpu, 253, 64, 64, 4, 5) == nullptr);
    CHECK(arcturus_engine_texture_new(gpu, 2, 253, 64, 64, 6) == nullptr);
    arcturus_engine_queue_free(queue);
    arcturus_engine_close(gpu);
}

// Check the original client's stride and span, including the 32-byte rows that
// the Metal blit encoder stages through 64-byte rows.
TEST(stencil8_readback_rejects_short_rows_before_alignment) {
    CHECK(hm_stencil_rows_fit(32, 32, 32, 0, 1024));
    CHECK(hm_stencil_rows_fit(32, 32, 64, 7, 7 + 31 * 64 + 32));
    CHECK(!hm_stencil_rows_fit(32, 32, 31, 0, 1024));
    CHECK(!hm_stencil_rows_fit(32, 32, 32, 0, 1023));
    CHECK(!hm_stencil_rows_fit(32, 32, 32, 1, 1024));
    CHECK(!hm_stencil_rows_fit(32, 32, 0, 0, 1024));
    CHECK(!hm_stencil_rows_fit(32, 32, UINT64_MAX, 0, UINT64_MAX));
    CHECK(!hm_stencil_rows_fit(32, 32, 64, UINT64_MAX - 1, UINT64_MAX));
    CHECK(!hm_stencil_rows_fit(32, UINT64_MAX, 64, 0, UINT64_MAX));
}

TEST(depth_sample_zero_clear_lifetime_and_rejections) {
    auto* gpu = arcturus_engine_open_fake();
    auto* queue = arcturus_engine_queue_new(gpu);
    auto* src = arcturus_engine_texture_new_multisample(gpu, 252, 73, 37, 4, 4);
    auto* dst = arcturus_engine_texture_new(gpu, 2, 252, 73, 37, 5);
    CHECK(src && dst);
    if (src && dst) {
        auto reject = [&](arcturus_engine_texture* from, arcturus_engine_texture* to) {
            CHECK(from && to);
            if (!from || !to) return;
            auto* bad = arcturus_engine_cb_new(queue);
            arcturus_engine_cb_skip_refused(bad, 1);
            CHECK_EQ(arcturus_engine_cb_resolve_depth_sample0(bad, from, to), -1);
            CHECK_EQ(arcturus_engine_cb_skipped(bad, nullptr), 0u);
            CHECK(arcturus_engine_cb_error(bad)[0]);
            arcturus_engine_cb_free(bad);
        };
        reject(src, src);
        reject(dst, src);
        auto* small = arcturus_engine_texture_new(gpu, 2, 252, 72, 37, 5);
        reject(src, small);
        arcturus_engine_texture_free(small);
        auto* single = arcturus_engine_texture_new(gpu, 2, 252, 73, 37, 5);
        reject(single, dst);
        arcturus_engine_texture_free(single);
        auto* combined = arcturus_engine_texture_new(gpu, 2, 260, 73, 37, 5);
        reject(src, combined);
        arcturus_engine_texture_free(combined);
        for (unsigned format : {260u, 80u}) {
            auto* in = arcturus_engine_texture_new_multisample(gpu, format, 73, 37, 4, 4);
            reject(in, dst);
            arcturus_engine_texture_free(in);
        }
        auto* cb = arcturus_engine_cb_new(queue);
        arcturus_engine_render_pass pass{};
        pass.depth = src;
        pass.depth_load_action = 2;
        pass.depth_store_action = 1;
        pass.clear_depth = 0.375;
        CHECK_EQ(arcturus_engine_cb_clear(cb, &pass), 0);
        CHECK_EQ(arcturus_engine_cb_resolve_depth_sample0(cb, src, dst), 0);
        arcturus_engine_texture_free(src);
        arcturus_engine_texture_free(dst);
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_wait(cb);
        CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
        arcturus_engine_cb_free(cb);
    } else {
        arcturus_engine_texture_free(src);
        arcturus_engine_texture_free(dst);
    }
    arcturus_engine_queue_free(queue);
    arcturus_engine_close(gpu);
}

TEST(depth_extrema_reject_other_formats_and_out_of_range_filters) {
    for (uint64_t format : {252ull, 260ull, 253ull, 80ull, 0x1000000fcull}) {
        for (uint64_t f : {0ull, 1ull, 2ull, 3ull, 0x100000001ull}) {
            CHECK_EQ(hm_depth_resolve_filter(format, f), (format == 252 && f < 3) || (format == 260 && f == 0));
        }
    }
    auto* device = arcturus_engine_open_fake();
    auto* off = arcturus_engine_queue_new(device);
    arcturus_engine_device_set_apple3(device, 1);
    auto* on = arcturus_engine_queue_new(device);
    auto* src = arcturus_engine_texture_new_multisample(device, 252, 73, 37, 4, 4);
    auto* dst = arcturus_engine_texture_new(device, 2, 252, 73, 37, 4);
    auto* small = arcturus_engine_texture_new(device, 2, 252, 72, 37, 4);
    auto* ds = arcturus_engine_texture_new_multisample(device, 260, 73, 37, 4, 4);
    auto* single = arcturus_engine_texture_new(device, 2, 260, 73, 37, 4);
    CHECK(src && dst && small && ds && single);
    auto reject = [&](auto* queue, auto* from, auto* to, unsigned filter) {
        auto* cb = arcturus_engine_cb_new(queue);
        arcturus_engine_cb_skip_refused(cb, 1);
        CHECK_EQ(arcturus_engine_cb_resolve_depth_extrema(cb, from, to, filter), -1);
        CHECK(arcturus_engine_cb_error(cb)[0]);
        CHECK_EQ(arcturus_engine_cb_skipped(cb, nullptr), 0u);
        arcturus_engine_cb_free(cb);
    };
    reject(off, src, dst, 1);
    reject(on, src, dst, 0);
    reject(on, src, dst, 3);
    reject(on, src, small, 1);
    reject(on, src, src, 2);
    reject(on, ds, single, 2);
    reject(on, dst, small, 1);
    for (auto* t : {src, dst, small, ds, single}) arcturus_engine_texture_free(t);
    arcturus_engine_queue_free(off);
    arcturus_engine_queue_free(on);
    arcturus_engine_close(device);
}

TEST(depth_extrema_draw_on_the_parent_after_clear_and_keep_both_targets) {
    using namespace arcturus::engine;
    if (!hasCompiler()) return;
    auto* device = arcturus_engine_open_fake();
    arcturus_engine_device_set_apple3(device, 1);
    auto* queue = arcturus_engine_queue_new(device);
    arcturus_engine_queue_set_deferred(queue, 1);
    for (unsigned n : {2u, 4u}) {
        const Program* lo = nullptr;
        for (unsigned f : {1u, 2u}) {
            std::string why;
            const Program* p = depthReductionProgram(n, f == 2, &why);
            CHECK(p != nullptr);
            if (!p) { std::printf("       %s\n", why.c_str()); continue; }
            CHECK_EQ(p->samples, 1u);
            CHECK_EQ(p->fs.numColorOutputs, 0u);
            CHECK_EQ(p->fs.k.numTextureSlots, 1u);
            CHECK_EQ(p->fs.k.textures[0].dim, kTexDimMS);
            CHECK_EQ(p->fs.k.textures[0].read, 1u);
            CHECK(p->fs.depthRegid != a6xx::kRegidNone);
            CHECK(p->fs.fragCoordRegid != a6xx::kRegidNone);
            if (lo) CHECK(lo->fs.k.numWords != p->fs.k.numWords ||
                          std::memcmp(lo->fs.k.words, p->fs.k.words, p->fs.k.numWords * 4u) != 0);
            lo = p;
            auto* src = arcturus_engine_texture_new_multisample(device, 252, 73, 37, n, 4);
            auto* dst = arcturus_engine_texture_new(device, 2, 252, 73, 37, 4);
            CHECK(src && dst);
            auto* cb = arcturus_engine_cb_new(queue);
            auto* sub = f == 2 ? arcturus_engine_cb_new(queue) : nullptr;
            arcturus_engine_render_pass pass{};
            pass.depth = src;
            pass.depth_load_action = 2;
            pass.depth_store_action = 1;
            pass.clear_depth = 0.375;
            CHECK_EQ(arcturus_engine_cb_clear(sub ? sub : cb, &pass), 0);
            if (sub) {
                CHECK_EQ(arcturus_engine_cb_append(cb, sub), 0);
                arcturus_engine_cb_free(sub);
            }
            CHECK_EQ(arcturus_engine_cb_resolve_depth_extrema(cb, src, dst, f), 0);
            if (arcturus_engine_cb_error(cb)[0]) std::printf("       %s\n", arcturus_engine_cb_error(cb));
            arcturus_engine_texture_free(src);
            arcturus_engine_texture_free(dst);
            arcturus_engine_cb_commit(cb, nullptr, nullptr);
            arcturus_engine_cb_wait(cb);
            CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
            if (arcturus_engine_cb_error(cb)[0]) std::printf("       %s\n", arcturus_engine_cb_error(cb));
            unsigned draws = 0, copies = 0;
            arcturus_engine_cb_counts(cb, nullptr, &draws, nullptr, &copies, nullptr);
            CHECK_EQ(draws, 1u);
            CHECK_EQ(copies, 0u);
            arcturus_engine_cb_free(cb);
        }
    }
    arcturus_engine_queue_free(queue);
    arcturus_engine_close(device);
}

TEST(depth_reduction_never_reads_a_skipped_clear_even_in_a_parallel_child) {
    auto* device = arcturus_engine_open_fake();
    arcturus_engine_device_set_apple3(device, 1);
    auto* src = arcturus_engine_texture_new_multisample(device, 252, 64, 64, 2, 4);
    auto* dst = arcturus_engine_texture_new(device, 2, 252, 64, 64, 4);
    CHECK(src && dst);
    for (int deferred : {0, 1}) {
        auto* queue = arcturus_engine_queue_new(device);
        arcturus_engine_queue_set_deferred(queue, deferred);
        for (int parallel : {0, 1}) for (int resolve : {0, 1}) {
            auto* cb = arcturus_engine_cb_new(queue);
            auto* first = parallel ? arcturus_engine_cb_new(queue) : cb;
            arcturus_engine_cb_skip_refused(cb, 1);
            arcturus_engine_cb_skip_refused(first, 1);
            arcturus_engine_render_pass pass{};
            pass.depth = src;
            pass.depth_load_action = 2;
            pass.depth_store_action = 1;
            pass.depth_resolve = resolve;
            pass.clear_depth = 2.0;
            arcturus_engine_cb_clear(first, &pass);
            if (parallel) {
                CHECK_EQ(arcturus_engine_cb_append(cb, first), resolve ? -1 : 0);
                arcturus_engine_cb_free(first);
            }
            CHECK_EQ(arcturus_engine_cb_error(cb)[0] != 0, resolve != 0);
            if (resolve) {
                CHECK_EQ(arcturus_engine_cb_resolve_depth_sample0(cb, src, dst), -1);
                unsigned copies = 0;
                arcturus_engine_cb_counts(cb, nullptr, nullptr, nullptr, &copies, nullptr);
                CHECK_EQ(copies, 0u);
            }
            arcturus_engine_cb_free(cb);
        }
        arcturus_engine_queue_free(queue);
    }
    arcturus_engine_texture_free(src);
    arcturus_engine_texture_free(dst);
    arcturus_engine_close(device);
}

TEST(depth_resolve_only_retains_transient_samples_inside_the_pass) {
    for (unsigned load = 0; load < 4; ++load) for (unsigned store = 0; store < 6; ++store)
        CHECK_EQ(hm_depth_transient_action(true, load, store),
                 (load == 0 || load == 2) && (store == 0 || store == 2 || store == 4));
    CHECK(hm_depth_transient_action(false, 1, 3));
    CHECK(hm_depth_target_level(73, 37, 147, 75, 2, 1));
    CHECK(hm_depth_target_level(1, 1, 1, 16, 5, 4));
    CHECK(!hm_depth_target_level(73, 37, 147, 75, 1, 1));
    CHECK(!hm_depth_target_level(73, 37, 147, 75, 2, UINT64_C(0x100000001)));
    CHECK(!hm_depth_target_level(73, 37, 147, 76, 2, 1));
}

TEST(depth_resolve_mips_respect_switch_shape_and_lifetime) {
    for (int on : {0, 1}) {
        auto* device = arcturus_engine_open_fake();
        arcturus_engine_device_set_apple3(device, on);
        auto* queue = arcturus_engine_queue_new(device);
        for (unsigned n : {2u, 4u}) for (unsigned f : {0u,1u,2u}) for (unsigned level : {0u,1u,2u,~0u}) {
            if (f && !arcturus::engine::hasCompiler()) continue;
            auto* from = arcturus_engine_texture_new_multisample(device, 252, 73, 37, n, 4);
            auto* to = arcturus_engine_texture_new_levels(device, 2, 252, 147, 75, 2, 4);
            auto* cb = arcturus_engine_cb_new(queue);
            CHECK(from && to);
            const bool valid = on && level == 1;
            CHECK_EQ(arcturus_engine_cb_resolve_depth_level(cb, from, to, f, level), valid ? 0 : -1);
            arcturus_engine_texture_free(from);
            arcturus_engine_texture_free(to);
            if (valid) {
                arcturus_engine_cb_commit(cb, nullptr, nullptr);
                arcturus_engine_cb_wait(cb);
                CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
            } else CHECK(arcturus_engine_cb_error(cb)[0]);
            arcturus_engine_cb_free(cb);
        }
        arcturus_engine_queue_free(queue);
        arcturus_engine_close(device);
    }
}
