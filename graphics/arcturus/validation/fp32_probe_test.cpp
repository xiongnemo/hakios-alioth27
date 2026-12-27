// SPDX-License-Identifier: MIT
#include "../runtime/fp32_probe.h"
#include "test.hpp"
#include <initializer_list>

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
    for (const char* bad : {"", "metal_fp32_native", "other_metal_fp32_native=Viewer", "metal_fp32_native=Viewer2",
                            "metal_fp32_native=Viewer,Other", "metal_fp32_native=Viewer metal_fp32_native=Viewer",
                            "metal_fp32_native=Viewer metal_fp32_native=Other",
                            "metal_fp32_native=Viewer metal_fp32_filter=ArcMPS"}) {
        CHECK(!hm_fp32_native_requested(id, "Viewer", bad));
    }
    CHECK(!hm_fp32_probe_requested(id, "ArcMPS", "metal_fp32_filter=ArcMPS metal_fp32_native=Viewer"));
}
