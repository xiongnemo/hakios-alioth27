// SPDX-License-Identifier: MIT
#include "../runtime/fp32_probe.h"
#include "test.hpp"
#include <initializer_list>
#include <string>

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
