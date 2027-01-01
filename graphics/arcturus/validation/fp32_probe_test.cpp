// SPDX-License-Identifier: MIT
#include "../runtime/swap_engine.h"
#include "../runtime/seed_stats.h"
#include <cstdio>
#include "../runtime/fp32_probe.h"
#include "../runtime/icb.h"
#include "../runtime/gmem_heavy.h"
#include "test.hpp"
#include <cstdlib>
#include <initializer_list>
#include <string>

TEST(luma_only_the_named_window_server_may_enable_the_checked_trial) {
    const auto mode = [](const char* args) { return hm_luma_requested(0x06050002u,"backboardd",args); };
    CHECK_EQ(mode("x=1 metal_luma_boost=probe"), HM_LUMA_OBSERVE);
    CHECK_EQ(mode("metal_luma_boost=backboardd"), HM_LUMA_CHECKED);
    CHECK_EQ(mode("metal_luma_boost=1"), HM_LUMA_ALL);
    for (auto v : {"", "metal_luma_boost=0", "metal_luma_boost=10", "xmetal_luma_boost=1", "metal_luma_boost",
                   "metal_luma_boost=", "metal_luma_boost=backboard", "metal_luma_boost=backboardd metal_luma_boost=1"})
        CHECK_EQ(mode(v), HM_LUMA_OFF);
    CHECK_EQ(hm_luma_requested(0x06050002u, "SpringBoard", "metal_luma_boost=backboardd"), HM_LUMA_OFF);
    CHECK_EQ(hm_luma_requested(0x06050002u, nullptr, "metal_luma_boost=probe"), HM_LUMA_OFF);
    CHECK_EQ(hm_luma_requested(0x06030500u, "backboardd", "metal_luma_boost=backboardd"), HM_LUMA_OFF);
}

TEST(luma_probe_keeps_the_baseline_and_checked_draw_requires_the_real_lut_and_coefficients) {
    const char* name = "std_vert1_lph+luma_boost_lph";
    const hm_luma_bindings good = {80,1,1,1,true,2,1,true,70,64};
    CHECK_EQ(hm_luma_check_draw(name,&good), HM_LUMA_OK);
    CHECK(!hm_luma_draw(HM_LUMA_OFF,HM_LUMA_OK));
    CHECK(!hm_luma_draw(HM_LUMA_OBSERVE,HM_LUMA_OK));
    CHECK(hm_luma_draw(HM_LUMA_CHECKED,HM_LUMA_OK));
    CHECK(hm_luma_draw(HM_LUMA_ALL,HM_LUMA_BUFFER));
    CHECK_EQ(hm_luma_check_draw(name,nullptr), HM_LUMA_TARGET);
    for (auto bad : {"std_vert1_lph+inplace_copy_lph","std_vert1_lpf+luma_boost_lpf","other+luma_boost_lph",
                     "std_vert1_lph+luma_boost_lph2"}) CHECK_EQ(hm_luma_check_draw(bad,&good), HM_LUMA_PROGRAM);
    for (int i = 0; i < 11; i++) {
        auto b = good;
        switch (i) {
        case 0: b.format = 115; break;
        case 1: b.samples = 4; break;
        case 2: b.reads = 0; break;
        case 3: b.writes = 3; break;
        case 4: b.single_target = false; break;
        case 5: b.lut_type = 3; break;
        case 6: b.lut_samples = 0; break;
        case 7: b.separate = false; break;
        case 8: b.coeff_size = 69; break;
        case 9: b.coeff_offset = UINT64_MAX; break;
        case 10: b.coeff_size = b.coeff_offset = 0; break;
        }
        CHECK(!hm_luma_draw(HM_LUMA_CHECKED,hm_luma_check_draw(name,&b)));
    }
}

TEST(seed_counts_timing_only_accepts_the_explicit_profile_and_counts_only_cold_time) {
    const auto on = [](const char* args) { return hm_seed_counts_requested(0x06050002u, args); };
    CHECK(on("x=1 metal_phases=counts"));
    CHECK(!hm_seed_counts_requested(0x06030500u, "metal_phases=counts"));
    for (auto v : {"","metal_phases=1","metal_phases=counts2","xmetal_phases=counts",
                   "metal_phases=counts metal_phases=counts","metal_phases=0 metal_phases=counts"}) CHECK(!on(v));
    hm_seed_counts totals{};
    hm_seed_add(&totals, "x status=hit attempts=0 total_ms=0.100 air_ms=0");
    hm_seed_add(&totals, "x status=refused attempts=2 total_ms=7.100 air_ms=2");
    hm_seed_add(&totals, "x status=hit status=compiled attempts=2 total_ms=17.125 air_ms=2");
    hm_seed_add(&totals, "x status=compiled attempts=1 total_ms=1.002 air_ms=0");
    hm_seed_add(&totals, "x status=compiled attempts=1 total_ms=1.1");
    hm_seed_add(&totals, "x status=compiled attempts=1 total_ms=nan air_ms=0");
    hm_seed_add(&totals, "x status=other attempts=1 total_ms=3.123 air_ms=0");
    CHECK_EQ(totals.hits,1u);
    CHECK_EQ(totals.refused,1u);
    CHECK_EQ(totals.invalid,3u);
    CHECK_EQ(totals.cold,2u);
    CHECK_EQ(totals.cold_us,18127u);
}

TEST(tight_astc_is_never_global_and_respects_both_import_opt_outs) {
    const auto on = [](const char* args) { return hm_astc_tight_requested(0x06050002, "backboardd", args); };
    CHECK(!on(""));
    CHECK(!on("metal_host_astc=backboardd"));
    CHECK(!on("metal_astc_tight=1"));
    CHECK(!on("metal_astc_tight=other"));
    CHECK(!on("metal_astc_tight=backboardd metal_astc_tight=backboardd"));
    CHECK(!on("metal_astc_tight=backboardd metal_host_astc=0"));
    CHECK(!on("metal_astc_tight=backboardd metal_nocopy_tex=0"));
    CHECK(!hm_astc_tight_requested(0x06030500, "backboardd", "metal_astc_tight=backboardd"));
    CHECK(!on("metal_astc_tight=backboardd"));
    CHECK(!on("metal_host_astc=backboardd metal_astc_tight=backboardd"));
    CHECK(hm_astc_tight_requested(0x06050002, "astc_probe", "metal_astc_tight=astc_probe"));
}

TEST(host_astc_requires_a650_and_texture_import_and_a_unique_opt_in) {
    const auto on = [](const char* args) { return hm_host_astc_requested(0x06050002, "backboardd", args); };
    CHECK(!on(""));
    CHECK(!on("metal_host_astc=0"));
    CHECK(!on("metal_host_astc=1 metal_host_astc=1"));
    CHECK(!on("metal_host_astc=backboard"));
    CHECK(!on("metal_host_astc=1 metal_nocopy_tex=0"));
    CHECK(!on("metal_host_astc=1 metal_nocopy_tex=other"));
    CHECK(on("metal_host_astc=1"));
    CHECK(on("metal_host_astc=backboardd"));
    CHECK(!hm_host_astc_requested(0x06030500, "backboardd", "metal_host_astc=1"));
}

TEST(fp32_probe_requires_one_exact_process_chip_and_opt_in_token) {
    constexpr uint32_t id = 0x06050002u;
    const char* args = "gpu=1\tmetal_fp32_filter=ArcMPS metal=1";
    CHECK(hm_fp32_probe_requested(id, "ArcMPS", args));
    CHECK(hm_fp32_probe_requested(id, "ArcMPS", "metal_fp32_filter=ArcMPS"));
    for (const char* value : {"", "metal_fp32_filter=1", "metal_fp32_filter=0", "metal_fp32_filter=ArcMPS2",
                              "metal_fp32_filter=ArcMP", "other_metal_fp32_filter=ArcMPS", "metal_fp32_filter=ArcMPS,Foo",
                              "metal_fp32_filter metal_fp32_filter=ArcMPS", "metal_fp32_filter=ArcMPS metal_fp32_filter=0",
                              "metal_fp32_filter=ArcMPS metal_fp32_filter=ArcMPS"})
        CHECK(!hm_fp32_probe_requested(id, "ArcMPS", value));
    CHECK(!hm_fp32_probe_requested(id, "backboardd", args));
    CHECK(!hm_fp32_probe_requested(id, "ArcMPSExtra", args));
    CHECK(!hm_fp32_probe_requested(id, nullptr, args));
    CHECK(!hm_fp32_probe_requested(id, "ArcMPS", nullptr));
    CHECK(!hm_fp32_probe_requested(0x06030500, "ArcMPS", args));
}

TEST(fp32_native_matches_one_process_and_refuses_mixed_experiments) {
    constexpr uint32_t id = 0x06050002u;
    const char* args = "gpu=1 metal_fp32_native=Viewer metal=1";
    CHECK(hm_fp32_native_requested(id, "Viewer", args));
    CHECK(hm_fp32_native_requested(id, "Tool", "metal_fp32_native=Tool"));
    CHECK(!hm_fp32_native_requested(id, "View", args));
    CHECK(!hm_fp32_native_requested(id, nullptr, args));
    CHECK(!hm_fp32_native_requested(id, "Viewer", nullptr));
    CHECK(!hm_fp32_native_requested(0x06030500, "Viewer", args));
    CHECK(!hm_fp32_native_requested(id, "1", "metal_fp32_native=1"));
    for (const char* bad : {"metal_fp32_native=0", "metal_fp32_native", "metal_fp32_native=", "metal_fp32_native=Viewer2",
                            "metal_fp32_native=Viewer,Other", "metal_fp32_native=Viewer metal_fp32_native=Viewer",
                            "metal_fp32_native=Viewer metal_fp32_native=Other",
                            "metal_fp32_native=Viewer metal_fp32_filter=ArcMPS"}) {
        CHECK(!hm_fp32_native_requested(id, "Viewer", bad));
    }
    CHECK(!hm_fp32_probe_requested(id, "ArcMPS", "metal_fp32_filter=ArcMPS metal_fp32_native=Viewer"));
}

TEST(a650_defaults_preserve_explicit_device_experiments_and_opt_outs) {
    constexpr uint32_t id = 0x06050002u;
    for (const char* args : {"", " ", "gpu=1 metal=1", "other_metal_fp32_native=0 other_metal_split_locals=0",
                             "metal_split_locals=1\tmetal_fp32_native=1\r\n"}) {
        CHECK(hm_fp32_native_requested(id, "Window", args));
        CHECK(hm_split_locals_requested(id, "Window", args));
        for (uint32_t other : {0u, 0x06030500u, 0x06050001u, 0x06050003u}) {
            CHECK(!hm_fp32_native_requested(other, "Window", args));
            CHECK(!hm_split_locals_requested(other, "Window", args));
        }
    }
    CHECK(!hm_fp32_native_requested(id, "Window", "metal_fp32_filter=ArcMPS"));
    CHECK(!hm_fp32_native_requested(id, "ArcMPS", "metal_fp32_filter=ArcMPS"));
    CHECK(!hm_fp32_native_requested(id, "Window", "metal_fp32_native=0"));
    CHECK(hm_split_locals_requested(id, "Window", "metal_fp32_native=0"));
    CHECK(hm_fp32_native_requested(id, "Window", "metal_split_locals=0"));
    CHECK(!hm_split_locals_requested(id, "Window", "metal_split_locals=0"));
}

TEST(split_locals_only_accepts_complete_explicit_lists) {
    constexpr uint32_t id = 0x06050002u;
    const char* list = "metal=1 metal_split_locals=A,Viewer,App gpu=1";
    for (const char* name : {"A", "Viewer", "App"}) {
        CHECK(hm_split_locals_requested(id, name, list));
        CHECK(hm_split_locals_requested(0x06030500u, name, list));
    }
    CHECK(!hm_split_locals_requested(id, "View", list));
    CHECK(!hm_split_locals_requested(id, "Viewer", nullptr));
    CHECK(!hm_split_locals_requested(id, nullptr, list));
    for (const char* bad : {"metal_split_locals", "metal_split_locals=", "metal_split_locals=A,Viewer,",
                            "metal_split_locals=Viewer,,A", "metal_split_locals=Viewer,A=x",
                            "metal_split_locals=Viewer metal_split_locals=0", "metal_split_locals=1,Viewer",
                            "metal_split_locals=0,Viewer", "metal_split_locals=,Viewer"})
        CHECK(!hm_split_locals_requested(id, "Viewer", bad));
}

TEST(only_the_a650_compositor_uses_the_caller_by_default) {
    constexpr uint32_t id = 0x06050002u;
    for (auto key : {"", "gpu=1 metal=1", "metal_inline_on=0", "my_metal_inline=0"}) {
        CHECK(hm_queue_option(id, "backboardd", key, false));
        CHECK(!hm_queue_option(id, "backboardd", key, true));
        for (auto client : {"Backboardd", "backboard", "backboarddX", "SystemCheck", "SpringBoard", "ArcOrder"})
            CHECK(!hm_queue_option(id, client, key, false));
    }
    for (auto key : {"metal_inline=0", "metal_inline=1", "metal_inline", "metal_inline=", "metal_inline=App",
                     "metal_inline=backboardd,App,", "metal_inline=backboardd,,App", "metal_inline=backboardd,0",
                     "metal_inline=backboardd,App=0", "metal_inline=backboardd metal_inline=backboardd",
                     "metal_inline=backboardd metal_inline=0", "metal_inline=0 metal_inline=backboardd"})
        CHECK(!hm_queue_option(id, "backboardd", key, false));
    CHECK(!hm_queue_option(id, "backboardd", nullptr, false));
    CHECK(!hm_queue_option(id, nullptr, "", false));
    CHECK(!hm_queue_option(id, "1", "metal_inline=1", false));
    CHECK(!hm_queue_option(0x06030500u, "backboardd", "metal_inline=backboardd", false));
    const char* args = "metal_inline=ArcOrder metal_queue_qos=SystemCheck";
    CHECK(!hm_queue_option(id, "backboardd", args, false));
    CHECK(hm_queue_option(id, "ArcOrder", args, false));
    CHECK(!hm_queue_option(id, "ArcOrder", args, true));
    CHECK(hm_queue_option(id, "SystemCheck", args, true));
    CHECK(!hm_queue_option(id, "SystemCheck", args, false));
}

TEST(comparing_a_client_preserves_the_compositor_only_when_named) {
    constexpr uint32_t id = 0x06050002u;
    const char* args = "metal_inline=backboardd,ArcCheck metal_queue_qos=ArcCheck";
    CHECK(hm_queue_option(id, "backboardd", args, false));
    CHECK(hm_queue_option(id, "ArcCheck", args, false));
    CHECK(!hm_queue_option(id, "ArcCheck2", args, false));
    CHECK(!hm_queue_option(id, "backboard", args, false));
    CHECK(!hm_queue_option(id, "backboardd", args, true));
    CHECK(hm_queue_option(id, "ArcCheck", args, true));
    CHECK(!hm_queue_option(id, "ArcCheck", "metal_inline=backboardd,ArcCheck,", false));
    CHECK(!hm_queue_option(id, "ArcCheck", ("metal_inline=ArcCheck," + std::string(246, 'x')).c_str(), false));
}

TEST(compat_is_a_single_exact_icon_process_and_one_hex_byte) {
    constexpr uint32_t id = 0x06050002u;
    constexpr const char* name = "iconservicesagent";
    const char* args = "metal=1 metal_compat=iconservicesagent:0x";
    for (int n = 0; n < 256; ++n) {
        const char* hex = "0123456789aBcDeF";
        std::string word = std::string(args) + hex[n >> 4] + hex[n & 15] + " gpu=1";
        CHECK(hm_compat_mask(id, name, word.c_str()) == n);
    }
    CHECK(hm_compat_mask(id, name, "metal_compat=iconservicesagent:0xA") == 10);
    CHECK(hm_compat_mask(id, name, nullptr) == -1);
    for (auto tail : {"", "0x1", "1 metal_compat", "f+", "xyz", "100", "fff", "g", "10,abc", "1 metal_compat=iconservicesagent:0x2"})
        CHECK(hm_compat_mask(id, name, (std::string(args) + tail).c_str()) == -1);
    const char* key = "metal_compat=iconservicesagent:0xff";
    for (auto proc : {"iconservicesagent2", "backboardd", "", "SpringBoard"})
        CHECK(hm_compat_mask(id, proc, key) == -1);
    CHECK(hm_compat_mask(0x06030500u, name, key) == -1);
    CHECK(hm_compat_mask(id, nullptr, key) == -1);
    for (auto bad : {"", "metal_compat=1", "metal_compat=iconservicesagent:255", "metal_compat=foo:0xff",
                     "metal_compat=iconservicesagent,SpringBoard:0xf", "nometal_compat=iconservicesagent:0xff"})
        CHECK(hm_compat_mask(id, name, bad) == -1);
}

TEST(apple3_options_default_to_every_valid_client_on_alioth) {
    auto on = [](const char *args) {
        return hm_apple3_requested(0x06050002u, "SystemCheck", args);
    };
    CHECK(on("a=0\tmetal_apple3=SystemCheck b=1"));
    CHECK(on("metal_apple3=1"));     // every client
    CHECK(!hm_apple3_requested(0x06030500u, "SystemCheck", "metal_apple3=SystemCheck"));
    CHECK(!hm_apple3_requested(0x06050002u, nullptr, "metal_apple3=SystemCheck"));
    CHECK(!hm_apple3_requested(0x06050002u, "1", "metal_apple3=1"));
    CHECK(hm_isam_requested(0x06050002u, "SystemCheck", "") && hm_isam_requested(0x06050002u, "backboardd", "metal_isam_ssbo=1"));
    CHECK(!hm_isam_requested(0x06050002u, "SystemCheck", "metal_isam_ssbo=0") && !hm_isam_requested(0x06030500u, "SystemCheck", ""));
    CHECK(hm_isam_requested(0x06050002u, "SystemCheck", "metal_isam_ssbo=SystemCheck") && !hm_isam_requested(0x06050002u, "ArcFetch", "metal_isam_ssbo=SystemCheck"));
    CHECK(!on(nullptr));
    CHECK(on(""));
    CHECK(on("other_metal_apple3=SystemCheck"));
    for (auto args : {"metal_apple3=0", "metal_apple3", "metal_apple3=",
                      "metal_apple3=System", "metal_apple3=SystemCheck2", "metal_apple3=systemcheck",
                      "metal_apple3=SystemCheck,SpringBoard",
                      "metal_apple3=SystemCheck metal_apple3=0", "metal_apple3=SystemCheck metal_apple3=SystemCheck"})
        CHECK(!on(args));
}

TEST(apple3_limit_shared_memory_follows_the_client_selection) {
    auto bytes = [](uint32_t chip, const char* name, const char* args) {
        return hm_apple3_shared_bytes(hm_apple3_requested(chip, name, args));
    };
    constexpr uint32_t chip = 0x06050002u;
    const char* args = "metal_apple3=SystemCheck";
    CHECK_EQ(bytes(chip, "SystemCheck", args), 16384u);
    CHECK_EQ(bytes(chip, "SystemCheck", ""), 16384u);
    CHECK_EQ(bytes(chip, "SystemCheck", "metal_apple3=1"), 16384u);  // every program
    CHECK_EQ(bytes(chip, "SystemCheck", "metal_apple3=SystemCheck metal_apple3=0"), 0u);
    CHECK_EQ(bytes(chip, "SystemCheck", "metal_apple3=0"), 0u);
    CHECK_EQ(bytes(chip, "SpringBoard", args), 0u);
    CHECK_EQ(bytes(0x06030500u, "SystemCheck", args), 0u);
}

TEST(a650_six_defaults_match_the_all_client_run_and_can_be_overridden_independently) {
    constexpr uint32_t chip = 0x06050002u;
    const struct {
        const char* key;
        bool (*on)(uint32_t, const char*, const char*);
    } policy[] = {
        {"metal_apple3", hm_apple3_requested}, {"metal_archive", hm_archive_requested},
        {"metal_icb_gpu", hm_icb_gpu_on}, {"metal_xr_round", hm_xr_round_requested},
        {"metal_nocopy", hm_nocopy_requested}, {"metal_nocopy_tex", hm_nocopy_tex_requested},
    };
    std::string all;
    for (auto& p : policy) all += std::string(" ") + p.key + "=1";
    for (auto& p : policy) {
        const std::string key(p.key);
        for (auto name : {"SystemCheck", "backboardd"}) {
            CHECK(p.on(chip, name, ""));
            CHECK(p.on(chip, name, all.c_str()));
            CHECK(!p.on(chip, name, (key + "=").c_str()));
            CHECK(!p.on(chip, name, (all + " " + key + "=1").c_str()));
            CHECK(!p.on(0x06030500u, name, ""));
            for (auto& q : policy)
                CHECK(q.on(chip, name, (key + "=0").c_str()) == (&p != &q));
        }
        CHECK(p.on(chip, "SystemCheck", (key + "=SystemCheck").c_str()));
        CHECK(!p.on(chip, "backboardd", (key + "=SystemCheck").c_str()));
    }
}

TEST(upload_requires_both_host_import_and_the_explicit_trial) {
    const auto on = [](const char* args) { return hm_upload_ro_requested(0x06050002, "backboardd", args); };
    CHECK(!on(""));
    CHECK(!on("metal_nocopy=1"));
    CHECK(!on("metal_upload_ro=0"));
    CHECK(!on("metal_upload_ro=1 metal_upload_ro=1"));
    CHECK(!on("metal_upload_ro=1 metal_nocopy=0"));
    CHECK(!on("metal_upload_ro=1 metal_nocopy=SpringBoard"));
    CHECK(!on("metal_upload_ro=backboard"));
    CHECK(on("metal_upload_ro=backboardd"));
    CHECK(on("metal_upload_ro=1"));
    CHECK(!hm_upload_ro_requested(0x06030500, "backboardd", "metal_upload_ro=1"));
}

TEST(raw_air_requires_a_private_harvest_and_exact_clients) {
    const auto choose = [](std::string suffix) {
        return hm_recipe_air_requested(0x06050002, "backboardd",
            ("metal_recipe=1 out_mb=64 metal_recipe_air=" + suffix).c_str());
    };
    for (auto v : {"", "0", "1", "*", "backboard", "backboardd2", "Other,backboardd", ",backboardd",
                   "backboardd,", "backboardd,,SpringBoard", "backboardd,backboardd",
                   "backboardd metal_recipe_air=SpringBoard", "backboardd metal_recipe=1",
                   "backboardd var_store=1", "backboardd var_apfs", "backboardd ufs_write=1",
                   "backboardd out_mb=64", "SpringBoard"}) CHECK(!choose(v));
    CHECK(choose("backboardd"));
    CHECK(choose("SpringBoard,backboardd,PosterBoard"));
    CHECK(!hm_recipe_air_requested(0x06050002, "backboardd", "out_mb=64 metal_recipe_air=backboardd"));
    CHECK(!hm_recipe_air_requested(0x06050002, "backboardd", "metal_recipe=1 metal_recipe_air=backboardd"));
    CHECK(!hm_recipe_air_requested(0x06030500, "backboardd", "metal_recipe=1 out_mb=64 metal_recipe_air=backboardd"));
    CHECK(!hm_recipe_air_requested(0x06050002, "Other", "metal_recipe=1 out_mb=64 metal_recipe_air=Other"));
}

TEST(an_unproven_metal_option_is_off_unless_asked_for) {
    auto on = [](const char* args) { return hm_metal_opt_in(0x06050002u, "SystemCheck", args, "metal_recipe"); };
    CHECK(!on(""));
    CHECK(!on("gpu=1 metal=1"));
    CHECK(!on("metal_recipe"));                       // bare
    CHECK(!on("metal_recipe=0"));
    CHECK(!on("metal_recipe=Safari"));
    CHECK(!on("xmetal_recipe=1"));
    CHECK(on("gpu=1 metal_recipe=1 metal=1"));
    CHECK(on("metal_recipe=SystemCheck"));
    CHECK(!hm_metal_opt_in(0x06030500u, "SystemCheck", "metal_recipe=1", "metal_recipe"));   // the A650 alone, so far
}

TEST(signed_base_has_a_per_client_gate_and_never_truncates_ns_integer) {
    const auto on = [](const char* args) {
        return hm_metal_option(0x06050002u, "SystemCheck", args, "metal_signed_base");
    };
    CHECK(on("a=1 metal_signed_base=SystemCheck b=2"));
    CHECK(!hm_metal_option(0x06030500u, "SystemCheck", "metal_signed_base=SystemCheck", "metal_signed_base"));
    CHECK(on("") && on("metal_signed_base=1") && on("metal_vertex_stride=0"));
    CHECK(!on(nullptr) && !on("metal_signed_base=0") && !on("metal_signed_base=01"));
    CHECK(on("other_metal_signed_base=SystemCheck") && on("metal_signed_base2=0"));
    for (auto args : {"metal_signed_base", "metal_signed_base=SystemCheck,Test", "metal_signed_base=System",
                      "metal_signed_base=SystemCheck metal_signed_base=SystemCheck", "metal_signed_base=SystemCheck2",
                      "metal_signed_base= metal_signed_base=SystemCheck", "metal_signed_base=0 metal_signed_base=1"})
        CHECK(!on(args));
    CHECK(hm_base_fits(INT32_MIN) && hm_base_fits(-1) && hm_base_fits(INT32_MAX));
    CHECK(!hm_base_fits(int64_t(INT32_MIN) - 1) && !hm_base_fits(int64_t(INT32_MAX) + 1));
}

TEST(dynamic_stride_gate_and_ns_width_values_are_independent_of_signed_base) {
    auto on = [](const char* args) {
        return hm_metal_option(0x06050002u, "SystemCheck", args, "metal_vertex_stride");
    };
    CHECK(on("metal_signed_base=0") && !on("metal_vertex_stride=0") && !on("metal_vertex_stride=App"));
    CHECK(!on("metal_vertex_stride=SystemCheck metal_vertex_stride=0"));
    CHECK(on("metal_vertex_stride=SystemCheck metal_signed_base=0"));
    CHECK_EQ(hm_layout_stride(UINT64_MAX, UINT64_MAX), UINT32_MAX);
    CHECK_EQ(hm_layout_stride(UINT32_MAX, 0), 4096u);
    CHECK_EQ(hm_layout_stride((uint64_t(1) << 32) + 12, UINT64_MAX), 4096u);
    CHECK_EQ(hm_layout_stride(12, UINT64_MAX), 12u);
    CHECK_EQ(hm_layout_stride(0, 0), 0u);
    CHECK(hm_binding_stride(12) && hm_binding_stride(4095));
    CHECK(!hm_binding_stride(0) && !hm_binding_stride(4096) && !hm_binding_stride(65536 + 12));
    CHECK(hm_binding_range(30, 1, 31) && hm_binding_range(31, 0, 31));
    CHECK(!hm_binding_range(31, 1, 31) && !hm_binding_range(2, UINT64_MAX, 31) && !hm_binding_range(UINT64_MAX, 2, 31));
}

TEST(readonly_cache_requires_an_exact_process_and_never_creates_or_repairs_a_directory) {
    const char* args = "metal=1 metal_cache_readonly=ArcCheck gpu=1";
    CHECK(hm_readonly_requested("ArcCheck", args));
    CHECK(!hm_readonly_requested("ArcOrder", args));
    for (const char* arg : {"", "metal_cache_readonly", "metal_cache_readonly=", "metal_cache_readonly=0", "metal_cache_readonly=1",
                            "metal_cache_readonly=ArcCheck,ArcOrder", "metal_cache_readonly=ArcCheck metal_cache_readonly=ArcCheck"})
        CHECK(!hm_readonly_requested("ArcCheck", arg));
    char base[] = "/tmp/arcturus-dir-XXXXXX";
    if (!mkdtemp(base)) { CHECK(false); return; }
    const std::string leaf = std::string(base) + "/cache";
    const char* dir = leaf.c_str();
    CHECK(!hm_own_cache_dir(dir, true));
    CHECK(access(dir, F_OK) != 0);
    CHECK(hm_own_cache_dir(dir, false));
    CHECK(hm_own_cache_dir(dir, true));
    CHECK(chmod(dir, 0777) == 0);
    CHECK(!hm_own_cache_dir(dir, true));
    struct stat st{};
    CHECK(lstat(dir, &st) == 0 && (st.st_mode & 0777) == 0777);
    CHECK(hm_own_cache_dir(dir, false));
    CHECK(lstat(dir, &st) == 0 && (st.st_mode & 0777) == 0700);
    CHECK(rmdir(dir) == 0);
    CHECK(symlink(base, dir) == 0);
    CHECK(!hm_own_cache_dir(dir, true));
    CHECK(unlink(dir) == 0);
    CHECK(rmdir(base) == 0);
}

TEST(trim_needs_a_single_opted_in_process_and_chip) {
    constexpr uint32_t chip = 0x06050002u;
    CHECK(hm_trim_requested(chip, "backboardd", "metal=1 metal_trim=backboardd gpu=1"));
    for (const char* value : {"", "metal_trim", "metal_trim=", "metal_trim=0", "metal_trim=1", "metal_trim=backboardd,ArcCheck",
                              "xmetal_trim=backboardd", "metal_trim=backboardd metal_trim=backboardd", "metal_trim=backboardd2"})
        CHECK(!hm_trim_requested(chip, "backboardd", value));
    CHECK(!hm_trim_requested(0x06030500u, "backboardd", "metal_trim=backboardd"));
    CHECK(!hm_trim_requested(chip, "ArcCheck", "metal_trim=backboardd"));
}

TEST(trim_waits_for_normal_pressure_and_foreground_before_reuse) {
    hm_trim_state state{};
    CHECK(!hm_trim_pause(&state, HM_TRIM_WARNING));
    CHECK(hm_trim_pause(&state, HM_TRIM_BACKGROUND));
    CHECK(hm_trim_pause(&state, HM_TRIM_PRESSURE));
    CHECK(hm_trim_pause(&state, HM_TRIM_NORMAL));
    CHECK(!hm_trim_pause(&state, HM_TRIM_FOREGROUND));
    CHECK(hm_trim_pause(&state, HM_TRIM_PRESSURE));
    CHECK(hm_trim_pause(&state, HM_TRIM_BACKGROUND));
    CHECK(hm_trim_pause(&state, HM_TRIM_FOREGROUND));
    CHECK(hm_trim_pause(&state, HM_TRIM_WARNING));
    CHECK(!hm_trim_pause(&state, HM_TRIM_NORMAL));
}

TEST(gmem_heavy_requires_one_explicit_a650_client) {
    constexpr uint32_t id = 0x06050002u;
    const char* args = "gpu=1 metal_gmem_heavy=backboardd metal=1";
    CHECK(hm_gmem_heavy_requested(id, "backboardd", args));
    CHECK(!hm_gmem_heavy_requested(id, "Window", "metal_gmem_heavy=Window"));
    CHECK(!hm_gmem_heavy_requested(0x06030500u, "backboardd", args));
    CHECK(!hm_gmem_heavy_requested(id, "Other", args));
    CHECK(!hm_gmem_heavy_requested(id, nullptr, args));
    CHECK(!hm_gmem_heavy_requested(id, "backboardd", nullptr));
    for (const auto* bad : {"", "metal_gmem_heavy", "metal_gmem_heavy=", "metal_gmem_heavy=0", "metal_gmem_heavy=1",
                            "metal_gmem_heavy=Win", "metal_gmem_heavy=backboardd1", "metal_gmem_heavy=backboardd,Other",
                            "metal_gmem_heavy=backboardd metal_gmem_heavy=backboardd", "metal_gmem_heavy=backboardd metal_gmem_draws=0",
                            "metal_gmem_heavy=backboardd metal_gmem_off=512", "metal_gmem_heavy=backboardd metal_gmem_off=0",
                            "metal_gmem_heavy=backboardd metal_gmem_cycle=0,8", "other_metal_gmem_heavy=backboardd"})
        CHECK(!hm_gmem_heavy_requested(id, "backboardd", bad));
}

TEST(gmem_heavy_distinguishes_the_compositors_normal_bits_from_an_override) {
    CHECK_EQ(hm_gmem_default_off("backboardd"), 512u);
    CHECK_EQ(hm_gmem_default_off("Window"), 512u);
    CHECK(hm_gmem_heavy_requested(0x06050002u, "backboardd", "metal_fps metal_gmem_heavy=backboardd"));
    CHECK(!hm_gmem_heavy_requested(0x06050002u, "backboardd", "metal_gmem_heavy=backboardd metal_gmem_off=640"));
    CHECK(hm_gmem_heavy_armed("backboardd", true, true, 0x04000200u));
    CHECK(hm_gmem_heavy_armed("backboardd", true, true, 512u));
    CHECK(!hm_gmem_heavy_armed("Window", true, true, 512u));
    CHECK(!hm_gmem_heavy_armed("backboardd", true, true, 640u));
    CHECK(!hm_gmem_heavy_armed("backboardd", false, true, 512u));
    CHECK(!hm_gmem_heavy_armed("backboardd", true, false, 512u));
    CHECK(!hm_gmem_heavy_armed("backboardd", true, true, 0x0c000200u));  // canary
    CHECK(!hm_gmem_heavy_armed("Window", true, true, 640u));
}

TEST(the_vendors_ways_are_on_for_the_a650_unless_taken_back) {
    const uint32_t id = 0x06050002u;
    const char* key = "metal_tile_nowait";
    for (auto s : {"", "gpu=1 metal=1", "metal_tile_nowait=1", "gpu=1\tmetal_tile_nowait=backboardd cpus=7", "other_metal_tile_nowait=0"})
        CHECK(hm_vendor_way(id, "backboardd", s, nullptr, key));
    for (auto s : {"metal_tile_nowait=0", "metal_tile_nowait=Window", "metal_tile_nowait=backboard", "metal_tile_nowait=11",
                   "metal_tile_nowait", "metal_tile_nowait=", "metal_tile_nowait=1 metal_tile_nowait=1"})
        CHECK(!hm_vendor_way(id, "backboardd", s, nullptr, key));
    CHECK(hm_vendor_way(id, "Window", "", nullptr, key));
    CHECK(!hm_vendor_way(0x06030500u, "backboardd", "metal_tile_nowait=1", nullptr, key));
    CHECK(!hm_vendor_way(id, nullptr, "", nullptr, key));
    CHECK(!hm_vendor_way(id, "backboardd", nullptr, nullptr, key));
    // the pixel test's own arguments go before the boot's
    CHECK(!hm_vendor_way(id, "ArcFetch", "metal_tile_nowait=1", "metal_tile_nowait=0", key));
    CHECK(hm_vendor_way(id, "ArcFetch", "metal_tile_nowait=0", "metal_tile_nowait=1", key));
    CHECK(!hm_vendor_way(id, "ArcFetch", "metal_tile_nowait=0", "metal_gmem=1", key));
}

TEST(the_compositor_waits_next_to_long_programs_alone) {
    CHECK_EQ(hm_sync_prog_default(true, "backboardd"), 1024);
    CHECK_EQ(hm_sync_prog_default(true, "SystemCheck"), -1);
    CHECK_EQ(hm_sync_prog_default(false, "backboardd"), -1);
    CHECK_EQ(hm_sync_prog_default(true, nullptr), -1);
}

TEST(camera_visibility_is_an_exact_opt_in_at_enumeration) {
    const char* who = "cameracaptured";
    const char* on = "metal_procs=SystemCheck\tmetal_camera=1 gpu=1";
    CHECK(hm_camera_requested(true, who, on));
    CHECK(!hm_camera_requested(false, who, on));
    CHECK(!hm_camera_requested(true, nullptr, on));
    CHECK(!hm_camera_requested(true, who, nullptr));
    for (const char* other : {"", "Camera", "cameracaptured2", "cameracapture", "mediaserverd", "backboardd"})
        CHECK(!hm_camera_requested(true, other, on));
    for (const char* bad : {"", "metal_camera", "metal_camera=", "metal_camera=0", "metal_camera=10", "metal_camera=1x",
                            "xmetal_camera=1", "key=metal_camera=1", "metal_camera=1 metal_camera=1", "metal_camera=1 metal_camera=0"})
        CHECK(!hm_camera_requested(true, who, bad));
}

TEST(camera_real_rear_preview_needs_metal_before_the_first_graph) {
    const char* args = "alioth_cam=1 cam=5 alioth_cam_nom=1";
    auto visible = [](const std::string& line) {
        return hm_camera_requested(true, "cameracaptured", line.c_str());
    };
    CHECK(visible(args));
    CHECK(visible("cam=5\talioth_cam_nom=1 cam_fake=0 cam_graph_trace=1 alioth_cam=1"));
    CHECK(!hm_camera_requested(false, "cameracaptured", args));
    CHECK(!hm_camera_requested(true, "Camera", args));
    for (const char* extra : {"cam=5", "alioth_cam=1", "alioth_cam_nom=1", "cam_fake=1", "cam_fake", "cam_step=1",
                              "metal_camera=0", "metal_camera=", "metal_camera=2", "metal_camera=1 metal_camera=0"})
        CHECK(!visible(std::string(args) + " " + extra));
    for (const char* bad : {"alioth_cam=1 cam=4 alioth_cam_nom=1", "cam=5 alioth_cam_nom=1", "cam=5 alioth_cam=1",
                            "alioth_cam=1 xcam=5 alioth_cam_nom=1", "alioth_cam=1 cam=50 alioth_cam_nom=1"})
        CHECK(!visible(bad));
}

TEST(camera_raw_import_defaults_only_to_the_live_main_module) {
    constexpr uint32_t chip = 0x06050002u;
    const char* who = "cameracaptured";
    const std::string live = "alioth_cam=1 cam=5 alioth_cam_nom=1 ";
    auto raw = [&](const std::string& args) { return hm_camera_raw_requested(chip, who, args.c_str()); };
    CHECK(raw(live));
    CHECK(raw(live + "cam_lens=0 cam_fake=0 cam_bars=0 cam_gpu=1"));
    CHECK(!hm_camera_raw_requested(chip, "Camera", live.c_str()));
    CHECK(!hm_camera_raw_requested(0x06030500u, who, live.c_str()));
    CHECK(!raw("metal_camera=1 cam_gpu=1"));
    CHECK(!raw("cam=4 alioth_cam=1 alioth_cam_nom=1"));
    CHECK(!raw("cam=5 alioth_cam=1 cam_fake=1"));
    for (auto s : {"cam_gpu=0", "cam_gpu=2"}) {
        CHECK(!raw(live + s));
        CHECK(hm_camera_requested(true, who, (live + s).c_str()));
    }
    for (auto s : {"cam_lens=1", "cam_lens=2 cam_gpu=1 metal_camera=1", "cam_lens=0 cam_lens=0",
                   "cam_gpu=1 cam_gpu=1", "cam_gpu=", "cam_gpu=01", "cam_gpu", "cam_bars=1", "cam_fake=1",
                   "cam_step=1", "alioth_cam_plan=1", "alioth_cam_gcc=0", "alioth_cam_bus=1"})
        CHECK(!raw(live + s));
}

TEST(surface_row_selector_requires_a_unique_bounded_decimal_pitch) {
    CHECK_EQ(hm_surface_row("surf_row=992"), 992u);
    CHECK_EQ(hm_surface_row("gpu=1 surf_row=262144\tmetal=1"), 262144u);
    CHECK_EQ(hm_surface_row(nullptr), 0u);
    for (const char* bad : {"", "surf_row", "surf_row=", "surf_row=0", "surf_row=0992", "surf_row=262145",
                            "xsurf_row=992", "surf_row=992m", "surf_row=992 surf_row=992", "surf_row=4294968288"})
        CHECK_EQ(hm_surface_row(bad), 0u);
}

TEST(upload_views_require_a_named_client_and_both_host_import_permissions) {
    const char* arg = "metal_upload_ro=1 metal_upload_view=backboardd";
    const uint32_t chip = 0x06050002u;
    CHECK(hm_upload_view_requested(chip, "backboardd", arg));
    CHECK(!hm_upload_view_requested(0x06030500u, "backboardd", arg));
    CHECK(!hm_upload_view_requested(chip, nullptr, arg));
    CHECK(!hm_upload_view_requested(chip, "SpringBoard", arg));
    for (const char* opt : {"", "metal_upload_ro=1", "metal_upload_ro=1 metal_upload_view=1",
            "metal_upload_ro=1 metal_upload_view=0", "metal_upload_view=backboardd",
            "metal_upload_ro=1 metal_upload_view=backboardd metal_upload_view=backboardd",
            "metal_upload_ro=1 metal_upload_view=backboardd metal_nocopy=0",
            "metal_upload_ro=icons metal_upload_view=backboardd"})
        CHECK(!hm_upload_view_requested(chip, "backboardd", opt));
}

TEST(skip_failed_import_leaves_eligible_pitches_and_planes_alone) {
    constexpr uint32_t chip = 0x06050002u;
    const char* who = "backboardd";
    const char* on = "gpu=1 metal_skip_import=backboardd surf_row=992";
    CHECK(hm_skip_import_requested(chip, who, on));
    CHECK(!hm_skip_import_requested(0x06030500u, who, on));
    CHECK(!hm_skip_import_requested(chip, nullptr, on));
    CHECK(!hm_skip_import_requested(chip, "SpringBoard", on));
    for (const char* bad : {"", "metal_skip_import=1", "metal_skip_import", "metal_skip_import=backboardd,Other",
                            "metal_skip_import=backboardd metal_skip_import=0", "metal_skip_import=backboardd2"})
        CHECK(!hm_skip_import_requested(chip, who, bad));
    for (unsigned u : {0u, 1u, 2u, 4u, 16u, 23u}) {
        CHECK(hm_skip_import_992(992, 0, 0, 248, 64, 80, u));
        CHECK(hm_skip_import_992(992, 1, 0, 992, 64, 10, u));
        for (unsigned pitch : {0u, 64u, 960u, 1024u, 4512u})
            CHECK(!hm_skip_import_992(pitch, 0, 0, 248, 64, 80, u));
    }
    CHECK(!hm_skip_import_992(992, 2, 0, 248, 64, 80, 1));
    CHECK(!hm_skip_import_992(992, 1, 1, 248, 64, 80, 1));
    CHECK(!hm_skip_import_992(992, 0, 0, 0, 64, 80, 1));
    CHECK(!hm_skip_import_992(992, 0, 0, 248, 64, 80, 8));
    CHECK(!hm_skip_import_992(992, 0, 0, 248, 64, 500, 1));
    CHECK(!hm_skip_import_992(992, 0, 0, 248, 64, 540, 1));
}

TEST(swap_engine_only_observes_window_server_callbacks_in_the_chosen_window) {
    const uint32_t chip = 0x06050002u;
    const char* bb = "backboardd";
    const char* args = "fb_swap_pairs=1 fb_swap_guard=2 metal_sg_at=315";
    const auto epoch = hm_sg_epoch(chip, bb, args);
    CHECK_EQ(epoch, 315000000u);
    CHECK(hm_sg_epoch(chip, bb, "fb_swap_pairs=1 fb_swap_guard=1 metal_sg_at=315") == epoch);
    CHECK(!hm_sg_epoch(0x06030500u, bb, args));
    CHECK(!hm_sg_epoch(chip, "SpringBoard", args));
    CHECK(!hm_sg_epoch(chip, bb, "metal_sg_at=315"));
    CHECK(!hm_sg_epoch(chip, bb, "fb_swap_pairs=1 fb_swap_guard=0 metal_sg_at=315"));
    CHECK(!hm_sg_epoch(chip, bb, "fb_swap_pairs=1 fb_swap_guard=2"));
    for (const char* bad : {"0", "01", "-1", "1a", "5 metal_sg_at=7", "320 fb_swap_pairs=1", "86401", ""}) {
        std::string s = std::string("fb_swap_pairs=1 fb_swap_guard=2 metal_sg_at=") + bad;
        CHECK(!hm_sg_epoch(chip, bb, s.c_str()));
    }
    CHECK(!hm_sg_inside(0, 1));
    CHECK(!hm_sg_inside(epoch, epoch - 1));
    CHECK(hm_sg_inside(epoch, epoch));
    CHECK(hm_sg_inside(epoch, epoch + 3999999));
    CHECK(!hm_sg_inside(epoch, epoch + 4000000));
    CHECK_EQ(hm_sg_delta(epoch, 0), 0u);
    CHECK_EQ(hm_sg_delta(epoch, epoch), 1u);
    CHECK_EQ(hm_sg_target(0, 12), 12u);
    CHECK_EQ(hm_sg_target(12, 0), 12u);
    CHECK_EQ(hm_sg_target(12, 12), 12u);
    CHECK_EQ(hm_sg_target(12, 13), UINT32_MAX);
    CHECK_EQ(hm_sg_target(UINT32_MAX, 13), UINT32_MAX);
    const unsigned m = UINT32_MAX;
    const int prefix = sizeof("ArcturusEngine[backboardd 2147483647]: ") - 1;
    CHECK(prefix + snprintf(nullptr, 0, HM_SG_CB, unsigned(HM_SG_CBS), m, m, ~0ull,
        m, m, m, m, m, m, m, 'w', m, m, m, 5u) <= 191);
    CHECK(prefix + snprintf(nullptr, 0, HM_SG_CALL, unsigned(HM_SG_CALLS), unsigned(HM_SG_CBS),
        's', ~0ull, m, m, m, m, 5u, m) <= 191);
}

TEST(cost_trace_uses_its_own_bounded_window_on_alioth_only) {
    auto epoch = [](const char* args, const char* proc = "backboardd", unsigned chip = 0x06050002u) {
        return hm_trace_epoch(chip, proc, args, "gpu_cost_at");
    };
    CHECK_EQ(epoch("metal_sg_at=350 gpu_cost_at=608 other=2"), 608000000ull);
    CHECK(!epoch("gpu_cost_at=1", "SpringBoard"));
    CHECK(!epoch("gpu_cost_at=1", "backboardd", 0x06030500u));
    for (const char* s : {"", "gpu_cost_at=0", "gpu_cost_at=-1", "gpu_cost_at=86401", "gpu_cost_at=1x", "mygpu_cost_at=1",
                          "metal_sg_at=52", "gpu_cost_at=00042"}) CHECK(!epoch(s));
    CHECK(!hm_sg_inside(epoch("gpu_cost_at=608"), 607999999));
    CHECK(hm_sg_inside(epoch("gpu_cost_at=608"), 608000000));
    CHECK(!hm_sg_inside(epoch("gpu_cost_at=608"), 612000000));
}

TEST(compositor_cost_windows_have_independent_bounded_starts) {
    const char* args = "gpu_cost_at=412 gpu_cost_next=434";
    auto first = hm_trace_epoch(0x06050002u, "backboardd", args, "gpu_cost_at");
    auto second = hm_trace_epoch(0x06050002u, "backboardd", args, "gpu_cost_next");
    CHECK_EQ(hm_cost_window(first, second, 412000000), 1u);
    CHECK_EQ(hm_cost_window(first, second, 416000000), 0u);
    CHECK_EQ(hm_cost_window(first, second, 433999999), 0u);
    CHECK_EQ(hm_cost_window(first, second, 434000000), 2u);
    CHECK_EQ(hm_cost_window(first, second, 437999999), 2u);
    CHECK_EQ(hm_cost_window(first, second, 438000000), 0u);
    CHECK(!hm_cost_window(first, 415000000, 416000000));
    CHECK(!hm_cost_window(first, 0, second));
    CHECK(!hm_cost_window(0, second, second));
    CHECK(!hm_cost_second(second, first));
    CHECK(!hm_trace_epoch(0x06050002u, "SpringBoard", args, "gpu_cost_next"));
}

TEST(gmem_native_is_separate_and_requires_automatic_a650_compositor_policy) {
    auto native = [](const char* args) { return hm_gmem_screen_requested(0x06050002, "backboardd", args, true); };
    const char* yes = "metal_gmem_native=backboardd";
    CHECK(native(yes));
    CHECK(!hm_gmem_heavy_requested(0x06050002, "backboardd", yes));
    CHECK(!hm_gmem_screen_requested(0x06030500, "backboardd", yes, true));
    CHECK(!hm_gmem_screen_requested(0x06050002, "Other", yes, true));
    for (auto s : {"metal_gmem_native=0", "metal_gmem_native=backboardd,Other",
                   "metal_gmem_native=backboardd metal_gmem_native=backboardd",
                   "metal_gmem_native=backboardd metal_gmem_draws=32", "metal_gmem_native=backboardd metal_gmem_off=0",
                   "metal_gmem_native=backboardd metal_gmem_heavy=backboardd"}) CHECK(!native(s));
    CHECK(!hm_gmem_heavy_requested(0x06050002, "backboardd", "metal_gmem_native=backboardd metal_gmem_heavy=backboardd"));
}

TEST(native_grid_requires_the_named_compositor_and_keeps_the_route_independent) {
    const auto enabled = [](const char* args) { return hm_gmem_grid_requested(0x06050002, "backboardd", args); };
    const char* yes = "metal_gmem_grid=backboardd";
    CHECK(enabled(yes));
    CHECK(enabled("metal_gmem_grid=backboardd metal_gmem_native=backboardd"));
    CHECK(hm_gmem_screen_requested(0x06050002, "backboardd", yes, true));
    CHECK(!hm_gmem_grid_requested(0x06030500, "backboardd", yes));
    CHECK(!hm_gmem_grid_requested(0x06050002, "Other", yes));
    for (auto s : {"", "metal_gmem_grid=0", "metal_gmem_grid=1", "metal_gmem_grid=backboardd,Other",
                   "metal_gmem_grid=backboardd metal_gmem_grid=backboardd",
                   "metal_gmem_grid=backboardd metal_gmem_off=0", "metal_gmem_grid=backboardd metal_gmem_draws=32",
                   "metal_gmem_grid=backboardd metal_gmem_cycle=1", "metal_gmem_grid=backboardd metal_gmem_heavy=backboardd",
                   "metal_gmem_grid=backboardd metal_gmem_native=Other"}) CHECK(!enabled(s));
}

TEST(scroll_bins_require_one_named_native_compositor_trial) {
    const auto enabled = [](const char* args) { return hm_gmem_scroll_requested(0x06050002, "backboardd", args); };
    const char* yes = "metal_gmem_scroll=backboardd";
    CHECK(enabled(yes));
    CHECK(enabled("metal_gmem_native=backboardd metal_gmem_scroll=backboardd"));
    CHECK(!hm_gmem_scroll_requested(0x06030500, "backboardd", yes));
    CHECK(!hm_gmem_scroll_requested(0x06050002, "Other", yes));
    CHECK(!hm_gmem_grid_requested(0x06050002, "backboardd", yes));
    const char* both = "metal_gmem_grid=backboardd metal_gmem_scroll=backboardd";
    CHECK(!hm_gmem_grid_requested(0x06050002, "backboardd", both));
    CHECK(!enabled(both));
    for (auto s : {"", "metal_gmem_scroll=0", "metal_gmem_scroll=1", "metal_gmem_scroll=backboardd,Other",
                   "metal_gmem_scroll=backboardd metal_gmem_scroll=backboardd", "metal_gmem_scroll=backboardd metal_gmem_cycle=1",
                   "metal_gmem_scroll=backboardd metal_gmem_off=0", "metal_gmem_scroll=backboardd metal_gmem_draws=32",
                   "metal_gmem_scroll=backboardd metal_gmem_native=Other", "metal_gmem_scroll=backboardd metal_gmem_heavy=backboardd"})
        CHECK(!enabled(s));
}

TEST(astc_repack_scoped_to_probe_or_compositor) {
    auto on = [](const char* args) { return hm_astc_repack_requested(0x06050002, "backboardd", args); };
    CHECK(!on(""));
    CHECK(!on("metal_astc_repack=1"));
    CHECK(!on("metal_astc_repack=backboardd metal_nocopy_tex=0"));
    CHECK(!on("metal_astc_repack=backboardd gpu_cached=1"));
    CHECK(!on("metal_astc_repack=backboardd metal_host_astc=0"));
    CHECK(!on("metal_astc_repack=backboardd metal_astc_repack=backboardd"));
    CHECK(!on("metal_astc_repack=backboardd metal_astc_tight=backboardd"));
    CHECK(!hm_astc_repack_requested(0x06030500, "backboardd", "metal_astc_repack=backboardd"));
    CHECK(!hm_astc_repack_requested(0x06050002, "other", "metal_astc_repack=other"));
    CHECK(on("metal_astc_repack=backboardd"));
    CHECK(hm_astc_repack_requested(0x06050002, "astc_probe", "metal_astc_repack=astc_probe"));
}

TEST(gmem_split_arcfetch_requires_its_own_switch) {
    const char* on = "metal_gmem_split=ArcFetch";
    CHECK_EQ(hm_split_probe_tiles(0x06050002, "ArcFetch", on), 44u);
    const char* both = "metal_gmem_split30=ArcFetch metal_gmem_split=ArcFetch";
    CHECK_EQ(hm_split_probe_tiles(0x06050002, "ArcFetch", both), 0u);
    const char* two = "metal_gmem_split30=ArcFetch metal_merge=0";
    CHECK_EQ(hm_split_probe_tiles(0x06050002, "ArcFetch", two), 30u);
    CHECK(!hm_split_probe_tiles(0x06050002, "backboardd", two));
    CHECK(!hm_split_probe_tiles(0x06050002, "ArcFetch", "metal_gmem_split30=1"));
    CHECK(!hm_split_probe_tiles(0x06050002, "ArcFetch", "metal_gmem_split30=ArcFetch metal_gmem_split30=0"));
    CHECK(!hm_split_probe_tiles(0x06050002, "backboardd", on));
    CHECK(!hm_split_probe_tiles(0x06030500, "ArcFetch", on));
    CHECK(!hm_split_probe_tiles(0x06050002, "ArcFetch", nullptr));
    CHECK(!hm_split_probe_tiles(0x06050002, "ArcFetch", "metal_gmem_split=1"));
    CHECK(!hm_split_probe_tiles(0x06050002, "ArcFetch", "metal_gmem_split=ArcFetch metal_gmem_split=0"));
}

TEST(gmem_split_named_compositor_only) {
    const char* on = "metal_gmem_split=backboardd";
    CHECK(hm_gmem_split_requested(0x06050002, "backboardd", on));
    CHECK(hm_gmem_split_requested(0x06050002, "backboardd", "metal_gmem_native=backboardd metal_gmem_split=backboardd"));
    CHECK(!hm_gmem_split_requested(0x06050002, "SpringBoard", on));
    CHECK(!hm_gmem_split_requested(0x06050003, "backboardd", on));
    for (auto s : {"", "metal_gmem_split=0", "metal_gmem_split=1", "metal_gmem_split=backboarddX",
                   "metal_gmem_split=backboardd metal_gmem_off=512",
                   "metal_gmem_split=backboardd metal_gmem_split=backboardd",
                   "metal_gmem_split=backboardd metal_gmem_single=backboardd",
                   "metal_gmem_split=backboardd metal_gmem_grid=backboardd",
                   "metal_gmem_split=backboardd metal_gmem_heavy=backboardd"})
        CHECK(!hm_gmem_split_requested(0x06050002, "backboardd", s));
}

TEST(gmem_split30_is_independent_and_needs_native_automatic_routing) {
    const auto selected = [](const char* s) { return hm_gmem_split30_requested(0x06050002, "backboardd", s); };
    const char* on = "metal_gmem_split30=backboardd";
    CHECK(selected(on));
    CHECK(selected("metal_gmem_native=backboardd metal_gmem_split30=backboardd"));
    CHECK(!hm_gmem_split_requested(0x06050002, "backboardd", on));
    CHECK(!hm_gmem_split30_requested(0x06050002, "SpringBoard", on));
    CHECK(!hm_gmem_split30_requested(0x06050003, "backboardd", on));
    for (auto s : {"", "metal_gmem_split30", "metal_gmem_split30=0", "metal_gmem_split30=1",
                   "metal_gmem_split30=backboardd metal_gmem_split30=backboardd",
                   "metal_gmem_split30=backboardd metal_gmem_split=backboardd",
                   "metal_gmem_split30=backboardd metal_gmem_single=backboardd",
                   "metal_gmem_split30=backboardd metal_gmem_off=512",
                   "metal_gmem_split30=backboardd metal_gmem_native=0"}) CHECK(!selected(s));
}

TEST(fragment_wave_default_covers_the_a650_with_an_explicit_opt_out) {
    const uint32_t a650 = 0x06050002u;
    CHECK_EQ(hm_fs_wave(a650, "", nullptr), 256u);
    CHECK_EQ(hm_fs_wave(a650, "metal_cover=0", "metal_gmem_off=512"), 256u);
    CHECK_EQ(hm_fs_wave(a650, "metal_fs_wave=0", "metal_gmem_off=512"), 0u);
    CHECK_EQ(hm_fs_wave(a650, "", "metal_fs_wave=0"), 0u);
    CHECK_EQ(hm_fs_wave(a650, "metal_fs_wave=0", "metal_fs_wave=448"), 448u);
    CHECK_EQ(hm_fs_wave(a650, "metal_fs_wave=3", "metal_fs_wave="), 0u);
    CHECK_EQ(hm_fs_wave(a650, nullptr, nullptr), 0u);
    CHECK_EQ(hm_fs_wave(0x06050003u, "", nullptr), 0u);
    CHECK_EQ(hm_fs_wave(0x06030001u, "", "metal_fs_wave=256"), 0u);
}

TEST(fragment_waves_of_64_are_asked_for_by_a_digit) {
    for (unsigned n = 0; n < 4; ++n) {
        const std::string a = "x metal_fs_wave=" + std::to_string(n) + " y";
        CHECK_EQ(hm_fs_wave(0x06050002, a.c_str(), nullptr), n);
        CHECK_EQ(hm_fs_wave(0x06050002, "", a.c_str()), n);
        CHECK_EQ(hm_fs_wave(0x06050002, "metal_fs_wave=3", a.c_str()), n);   // (its own first)
        CHECK_EQ(hm_fs_wave(0x06030001, a.c_str(), nullptr), 0u);
    }
    for (const char* a : {"metal_fs_wave", "metal_fs_wave=", "metal_fs_wave=0256", "metal_fs_wave=123456", "metal_fs_wave=25x", "metal_fs_wave=-1", "metal_fs_wave=backboardd", "metal_fs_wave=1 metal_fs_wave=2"})
        CHECK_EQ(hm_fs_wave(0x06050002, a, nullptr), 0u);
    CHECK_EQ(hm_fs_wave(0x06050002, "metal_fs_wave=3", "metal_fb=gmem:ArcFetch"), 3u);
    CHECK_EQ(hm_fs_wave(0x06050002, "metal_fs_wave=256", nullptr), 256u);
}

TEST(single_fetch_trial_requires_the_native_compositor_policy) {
    const char *on = "metal_gmem_single=backboardd";
    CHECK(hm_gmem_single_requested(0x06050002, "backboardd", on));
    CHECK(hm_gmem_single_requested(0x06050002, "backboardd", "metal_gmem_single=backboardd metal_gmem_native=backboardd"));
    CHECK(!hm_gmem_single_requested(0x06050002, "SpringBoard", on));
    CHECK(!hm_gmem_single_requested(0x06050003, "backboardd", on));
    for (auto s : {"", "metal_gmem_single=1", "metal_gmem_single=backboarddX",
                   "metal_gmem_single=backboardd metal_gmem_draws=32",
                   "metal_gmem_single=backboardd metal_gmem_scroll=backboardd",
                   "metal_gmem_single=backboardd metal_gmem_grid=backboardd",
                   "metal_gmem_single=backboardd metal_gmem_heavy=backboardd"})
        CHECK(!hm_gmem_single_requested(0x06050002, "backboardd", s));
}

TEST(gmem_prefix_requires_a_named_compositor_or_pixel_check) {
    CHECK(hm_gmem_prefix_requested(0x06050002, "backboardd", "metal_gmem_prefix=backboardd", nullptr));
    CHECK(hm_gmem_prefix_requested(0x06050002, "ArcFetch", "metal_gmem_off=640 metal_gmem_prefix=ArcFetch", nullptr));
    CHECK(!hm_gmem_prefix_requested(0x06030500, "backboardd", "metal_gmem_prefix=backboardd", nullptr));
    CHECK(!hm_gmem_prefix_requested(0x06050002, "SpringBoard", "metal_gmem_prefix=SpringBoard", nullptr));
    for (auto s : {"", "metal_gmem_prefix=1", "metal_gmem_prefix=0", "metal_gmem_prefix=ArcFetch",
                   "metal_gmem_prefix=backboarddX", "metal_gmem_prefix=backboardd metal_gmem_cycle=512,640@20"})
        CHECK(!hm_gmem_prefix_requested(0x06050002, "backboardd", s, nullptr));
    CHECK(hm_gmem_prefix_requested(0x06050002, "ArcFetch", "", "metal_gmem_prefix=ArcFetch"));
    CHECK(!hm_gmem_prefix_requested(0x06050002, "backboardd", "", "metal_gmem_prefix=backboardd"));
    CHECK(!hm_gmem_prefix_requested(0x06050002, "ArcFetch", "metal_gmem_prefix=ArcFetch", "metal_gmem_prefix=0"));
    CHECK(!hm_gmem_prefix_requested(0x06050002, "ArcFetch", "", "metal_gmem_prefix=ArcFetch metal_gmem_prefix=ArcFetch"));
}

TEST(merge_versions_need_two_matching_explicit_clients) {
    constexpr unsigned chip = 0x06050002u;
    const char* on = "metal_merge=backboardd metal_merge_rename=backboardd";
    CHECK(hm_rename_requested(chip, "backboardd", on));
    CHECK(hm_rename_requested(chip, "ArcFetch", "metal_merge_rename=ArcFetch metal_merge=ArcFetch"));
    CHECK(!hm_rename_requested(chip, "SpringBoard", "metal_merge=SpringBoard metal_merge_rename=SpringBoard"));
    CHECK(!hm_rename_requested(0x06030500u, "backboardd", on));
    CHECK(!hm_rename_requested(chip, nullptr, on));
    for (auto v : {"", "metal_merge=backboardd", "metal_merge_rename=backboardd", "metal_merge=1 metal_merge_rename=1",
                   "metal_merge=backboardd metal_merge_rename=0", "metal_merge=backboardd metal_merge_rename=ArcFetch",
                   "metal_merge=backboardd metal_merge_rename=1", "metal_merge=backboardd metal_merge_rename=backboardd metal_merge=1"})
        CHECK(!hm_rename_requested(chip, "backboardd", v));
}

TEST(a650_compositor_default_selection_and_overrides) {
    constexpr uint32_t chip = 0x06050002;
    auto check = [&](const char* name, const char* args, bool cover, bool native, bool split) {
        CHECK_EQ(hm_cover_requested(chip, name, args, nullptr), cover);
        CHECK_EQ(hm_gmem_screen_requested(chip, name, args, true), native);
        CHECK_EQ(hm_gmem_split_requested(chip, name, args), split);
    };
    check("backboardd", "", true, true, false);
    check("backboardd", "metal_cover_part=0", true, true, false);
    check("backboardd", "metal_gmem_split=backboardd", true, true, true);
    check("backboardd", "metal_gmem_split=backboardd metal_gmem_native=0", true, false, true);
    check("backboardd", "metal_gmem_native=0", true, false, false);
    check("backboardd", "metal_cover=0", false, true, false);
    check("backboardd", "metal_cover metal_gmem_native= metal_gmem_split", false, false, false);
    check("backboardd", "metal_cover=1 metal_gmem_native=1 metal_gmem_split=1", true, true, false);
    check("SpringBoard", "", false, false, false);
    check("ArcFetch", "", false, false, false);
    const char *other = "metal_cover=Other metal_gmem_native=Other metal_gmem_split=Other";
    check("backboardd", other, false, false, false);
    check("Other", other, true, true, false);
    check("Other2", other, false, false, false);
    check("Other", "metal_cover=1 metal_gmem_native=1 metal_gmem_split=1", true, true, false);
    const char* rollback = "metal_cover=0 metal_gmem_native=0 metal_fs_wave=0";
    check("backboardd", rollback, false, false, false);
    CHECK_EQ(hm_fs_wave(chip, rollback, nullptr), 0u);
    for (auto arg : {"metal_gmem_cycle=1", "metal_gmem_draws=32", "metal_gmem_off=512", "metal_gmem_heavy=backboardd"})
        check("backboardd", arg, true, false, false);
    CHECK(hm_gmem_heavy_requested(chip, "backboardd", "metal_gmem_native=0 metal_gmem_heavy=backboardd"));
    CHECK(hm_gmem_route_armed("Other", true, true, 0x04000200u));
    CHECK(!hm_gmem_route_armed("Other", true, true, 0x0c000200u));
    CHECK(!hm_gmem_route_armed("Other", true, false, 512u));
    CHECK(!hm_gmem_route_armed("Other", false, true, 512u));
}

TEST(glass_controls_require_an_explicit_compositor_and_the_large_constant_block) {
    const auto request=[](const char *args) { return hm_glass_fold_requested(0x06050002,"backboardd",args); };
    CHECK(request("metal_glass_fold=1"));
    CHECK(request("metal_glass_fold=backboardd"));
    for (auto arg : {"","metal_glass_fold=0","xmetal_glass_fold=1","metal_glass_fold=1 metal_glass_fold=0",
                     "metal_glass_fold=other","metal_glass_fold=10"}) CHECK(!request(arg));
    CHECK(!hm_glass_fold_requested(0x06030001,"backboardd","metal_glass_fold=1"));
    CHECK(!hm_glass_fold_requested(0x06050002,"ArcFetch","metal_glass_fold=1"));
    const char *p="vertex+glass_background_sdf_all_lph";
    CHECK(hm_glass_block(p,5024,1,288));
    CHECK(!hm_glass_block("vertex+glass_background_sdf_all_lph2",5024,1,288));
    CHECK(!hm_glass_block(nullptr,5024,1,288));
    CHECK(!hm_glass_block(p,5024,6,288));
    CHECK(!hm_glass_block(p,5024,1,287));
    CHECK(!hm_glass_block(p,5024,1,289));
    CHECK(!hm_glass_block(p,1280,1,288));
}

TEST(glass_probe_must_be_local_named_and_synthetic) {
    const char *arg = "metal_glass_fold=ArcFetch";
    CHECK(hm_glass_probe_requested(0x06050002, "ArcFetch", arg));
    CHECK(!hm_glass_probe_requested(0x06030001, "ArcFetch", arg));
    CHECK(!hm_glass_probe_requested(0x06050002, "backboardd", arg));
    CHECK(!hm_glass_probe_requested(0x06050002, "ArcFetch", nullptr));
    CHECK(!hm_glass_probe_requested(0x06050002, "ArcFetch", "metal_glass_fold=1"));
    CHECK(!hm_glass_probe_requested(0x06050002, "ArcFetch", "metal_glass_fold=ArcFetch metal_glass_fold=0"));
    CHECK(hm_glass_fixture("vs+arc_fold_sdf"));
    CHECK(!hm_glass_fixture("vs+arc_fold_sdf2"));
    CHECK(!hm_glass_fixture("vs+glass_background_sdf_all_lph"));
    CHECK(!hm_glass_block("vs+arc_fold_sdf", 8192, 1, 288));
}

TEST(glass_learn_only_constant_words_and_recheck_every_key) {
    hm_glass_history h{};
    uint8_t fold[256], data[288]={}, key[256], next[256];
    memset(fold,1,sizeof(fold));
    fold[20]=0;
    data[1]=11; data[255]=86;
    for (unsigned i=1;i<=4;i++) {
        data[7]=i; data[32]=i; data[256]=i;
        CHECK_EQ(hm_glass_key(&h,data,fold,key), i==4);
    }
    CHECK_EQ(h.controls,244u);
    CHECK_EQ(key[1],11);
    CHECK_EQ(key[255],86);
    CHECK_EQ(key[7],0);
    CHECK_EQ(key[32],0);
    data[4]++; data[21]++; data[256]++; data[287]++;
    CHECK(hm_glass_key(&h,data,fold,next));
    CHECK_EQ(memcmp(key,next,256),0);
    data[255]++;
    CHECK(hm_glass_key(&h,data,fold,next));
    CHECK(memcmp(key,next,256)!=0);
    CHECK_EQ(h.samples,4u);
    CHECK_EQ(h.controls,244u);
}

TEST(glass_dynamic_or_untrusted_inputs_keep_original) {
    hm_glass_history h{};
    uint8_t fold[256], data[288]={}, key[256];
    memset(fold,1,sizeof(fold));
    for (unsigned i=0;i<6;i++) {
        memset(data,i,sizeof(data));
        CHECK(!hm_glass_key(&h,data,fold,key));
    }
    CHECK_EQ(h.controls,0u);
    CHECK(hm_glass_bytes(288,512,224));
    CHECK(!hm_glass_bytes(0,512,224));
    CHECK(!hm_glass_bytes(287,512,224));
    CHECK(!hm_glass_bytes(288,511,224));
    CHECK(!hm_glass_bytes(288,512,UINT64_MAX));
    CHECK(!hm_glass_shorter(5024,0));
    CHECK(!hm_glass_shorter(5024,5024));
    CHECK(!hm_glass_shorter(5024,5056));
    CHECK(hm_glass_shorter(5024,2144));
}

TEST(small_tile_caps_default_to_one_and_never_enable_the_route) {
    const char* key = "metal_small_tile_max";
    for (auto s : {"", "metal_small_tile_max", "metal_small_tile_max=-1", "metal_small_tile_max=23",
                   "metal_small_tile_max=2 metal_small_tile_max=3", "metal_small_tile_max=4", "metal_small_tile_max=0"})
        CHECK_EQ(hm_small_cap(s, nullptr, key, 3), 1u);
    CHECK_EQ(hm_small_cap("metal_small_tile_max=2", nullptr, key, 3), 2u);
    CHECK_EQ(hm_small_cap("metal_small_tile_max=2", "metal_small_tile_max=3", key, 3), 3u);
    CHECK_EQ(hm_small_cap("metal_small_tile_max=2", "metal_small_tile_max=", key, 3), 1u);
    CHECK_EQ(hm_small_cap("metal_small_tile_draws=4", nullptr, "metal_small_tile_draws", 4), 4u);
    CHECK(!hm_a650_way(0x06050002, "backboardd", "metal_small_tile_max=2", nullptr, "metal_small_tile", false));
}
