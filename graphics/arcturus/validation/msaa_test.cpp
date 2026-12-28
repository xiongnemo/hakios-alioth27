// Exercise the plug-in's sample-count policy without Mesa or a Metal framework.
#include "arcturus-engine/arcturus_engine.h"
#include "arcturus-engine/msaa_policy.h"
#include "arcturus-engine/stencil_copy.h"
#include "test.hpp"

#include <cstdint>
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
