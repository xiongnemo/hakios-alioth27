// SPDX-License-Identifier: MIT
#include "../runtime/poster_idle.h"
#include "test.hpp"

TEST(poster_trace_is_limited_to_two_named_processes_on_the_a650) {
    const char* on = "gpu=1 metal_poster_trace=1 metal=1";
    constexpr unsigned id = 0x06050002u;
    CHECK_EQ(hm_poster_role_for(id, "MercuryPosterExtension", on), HM_POSTER_PRODUCER);
    CHECK_EQ(hm_poster_role_for(id, "backboardd", on), HM_POSTER_COMPOSITOR);
    for (const char* other : {"MercuryPoster", "MercuryPosterExtension2", "backboardd2", "SpringBoard", ""})
        CHECK_EQ(hm_poster_role_for(id, other, on), HM_POSTER_OFF);
    CHECK_EQ(hm_poster_role_for(0x06030500, "backboardd", on), HM_POSTER_OFF);
    CHECK_EQ(hm_poster_role_for(id, nullptr, on), HM_POSTER_OFF);
    CHECK_EQ(hm_poster_role_for(id, "backboardd", nullptr), HM_POSTER_OFF);
    for (const char* bad : {"", "metal_poster_trace=0", "metal_poster_trace=11", "metal_poster_trace",
                            "other_metal_poster_trace=1", "metal_poster_trace=1 metal_poster_trace=1",
                            "metal_poster_trace=1 metal_poster_trace=0"})
        CHECK_EQ(hm_poster_role_for(id, "backboardd", bad), HM_POSTER_OFF);
}

TEST(poster_trace_never_merges_colliding_surface_ids) {
    hm_poster_bins b{};
    hm_poster_note(&b, 0);
    CHECK_EQ(b.slot[0], 0ull);
    for (unsigned i = 0; i < 9; ++i) hm_poster_note(&b, 63 + i * HM_POSTER_BINS);
    hm_poster_note(&b, 63);
    CHECK_EQ(b.slot[63], (63ull << 32) | 2ull);
    CHECK_EQ(b.slot[0], (127ull << 32) | 1ull);
    CHECK_EQ(b.missed, 1u);
    b.slot[63] = UINT64_MAX;
    hm_poster_note(&b, UINT32_MAX);
    CHECK_EQ(b.missed, 2u);
    CHECK_EQ(b.slot[63], UINT64_MAX);
}

TEST(poster_trace_windows_do_not_poll_an_idle_process) {
    uint64_t last = 413;
    CHECK_EQ(hm_poster_window(&last, 5412), 0ull);
    CHECK_EQ(hm_poster_window(&last, 5413), 5000ull);
    CHECK_EQ(hm_poster_window(&last, 5413), 0ull);
    CHECK_EQ(hm_poster_window(&last, 60000), 54587ull);
    CHECK_EQ(hm_poster_window(&last, 59999), 0ull);
}

TEST(poster_trace_uses_only_the_local_views_two_valid_flags) {
    CHECK(hm_poster_offsets(32, 128, 64, 72));
    CHECK(!hm_poster_offsets(32, 128, 64, 64));
    CHECK(!hm_poster_offsets(32, 128, 64, 128));
    CHECK(!hm_poster_offsets(32, 128, 31, 72));
    CHECK(!hm_poster_offsets(32, 128, 64, (size_t)-1));
    CHECK_EQ(hm_poster_tick_kind(1, 1), HM_INDEFINITE);
    CHECK_EQ(hm_poster_tick_kind(0, 1), HM_NO_TOKEN);
    CHECK_EQ(hm_poster_tick_kind(1, 0), HM_LINK_IDLE);
    CHECK_EQ(hm_poster_tick_kind(3, 1), HM_UNKNOWN);
    CHECK_EQ(hm_poster_tick_kind(0, 2), HM_UNKNOWN);
}
