// SPDX-License-Identifier: MIT
#include "../runtime/linked_fc.h"
#include "test.hpp"
#include <atomic>
#include <initializer_list>
#include <thread>

TEST(linked_fc_requires_one_exact_process) {
    CHECK(hm_linkfc_requested("Viewer", "gpu=1 metal_linkfc=Viewer\tmetal=1"));
    CHECK(hm_linkfc_requested("Viewer", "arcturus_linkfc=Viewer"));
    for (const char* args : {"", "metal_linkfc", "metal_linkfc=", "metal_linkfc=1", "metal_linkfc=0",
                             "metal_linkfc=Views", "metal_linkfc=Viewer2", "metal_linkfc=Viewer,Other",
                             "foo_metal_linkfc=Viewer", "metal_linkfc=Viewer metal_linkfc=Viewer",
                             "metal_linkfc=Viewer arcturus_linkfc=Viewer", "arcturus_linkfc=Viewer metal_linkfc"})
        CHECK(!hm_linkfc_requested("Viewer", args));
    CHECK(!hm_linkfc_requested("Other", "metal_linkfc=Viewer"));
    CHECK(!hm_linkfc_requested(nullptr, "metal_linkfc=Viewer"));
    CHECK(!hm_linkfc_requested("Viewer", nullptr));
}

TEST(linked_fc_compares_indices_and_all_value_words) {
    using C = arcturus_engine_constant;
    const C entry[] = {{17, 0, {}}, {1, 9, {5, 6, 7}}, {17, 2, {}}};
    const C supplied[] = {{1, 9, {5, 6, 7}}, {1, 9, {5, 6, 8}}, {17, 2, {}}, {17, 0, {}}, {8, 0, {}}};
    auto result = hm_linkfc_compare(entry, 3, supplied, 5);
    CHECK_EQ(result.same, 2u);
    CHECK_EQ(result.conflict, 2u);
    CHECK_EQ(result.missing, 1u);
    CHECK_EQ(hm_linkfc_compare(nullptr, 0, supplied, 5).missing, 5u);
    auto empty = hm_linkfc_compare(entry, 3, nullptr, 0);
    CHECK_EQ(empty.same + empty.conflict + empty.missing, 0u);
}

TEST(linked_fc_bounds_parallel_pipeline_reports) {
    unsigned used = 0;
    std::atomic<unsigned> accepted{0};
    std::thread workers[4];
    for (auto& worker : workers) worker = std::thread([&] {
        for (unsigned i = 0; i < HM_LINKFC_LIMIT; ++i)
            if (hm_linkfc_reserve(&used)) ++accepted;
    });
    for (auto& worker : workers) worker.join();
    CHECK_EQ(accepted.load(), unsigned(HM_LINKFC_LIMIT));
    CHECK_EQ(used, unsigned(HM_LINKFC_LIMIT));
    CHECK(!hm_linkfc_reserve(&used));
}

TEST(linked_scopes_require_an_explicit_a650_process) {
    CHECK(hm_linkscope_requested(0x06050002, "Viewer", "metal_linkscope=Viewer"));
    CHECK(!hm_linkscope_requested(0x06050001, "Viewer", "metal_linkscope=Viewer"));
    CHECK(!hm_linkscope_requested(0x06050002, nullptr, "metal_linkscope=Viewer"));
    for (const char* args : {"", "metal_linkfc=Viewer", "metal_linkscope=1", "metal_linkscope=0",
                             "metal_linkscope=Viewer2", "metal_linkscope=Viewer,Other",
                             "metal_linkscope=Viewer metal_linkscope=Other"})
        CHECK(!hm_linkscope_requested(0x06050002, "Viewer", args));
}

#include "../runtime/flow_history.h"

TEST(ordered_flow_only_links_exact_serials_from_before_the_trigger) {
    hm_origins h{};
    hm_origin out{};
    hm_origin_note(&h, 1, 11, 2, "first");
    hm_origin_note(&h, 1, 12, 3, "last");
    hm_origin_note(&h, 2, 19, 0, "other");
    hm_origin_note(&h, 2 + HM_ORIGIN_SLOTS, 20, 1, "reuse");
    CHECK(!hm_origin_lookup(&h, 2, &out));
    CHECK(!hm_origin_lookup(&h, 0, &out));
    hm_origin_note(&h, 1, 18, 4, "late");
    CHECK(hm_origin_lookup(&h, 1, &out));
    CHECK(out.id == 1 && out.input == 12 && out.slot == 3 && strcmp(out.writer, "last") == 0);
    CHECK(!hm_origin_lookup(&h, 1, &out));
    CHECK(hm_origin_lookup(&h, 2 + HM_ORIGIN_SLOTS, &out));
    CHECK(h.reports == 2 && out.input == 20);
}

TEST(ordered_flow_history_bounds_its_reports_and_token_length) {
    hm_origins h{};
    hm_origin out{};
    char name[80];
    memset(name, 'q', sizeof(name));
    for (unsigned i = 1; i <= 50; ++i) hm_origin_note(&h, i, 0, 0, name);
    for (unsigned i = 1; i <= 50; ++i) {
        CHECK(hm_origin_lookup(&h, i, &out) == (i <= HM_ORIGIN_LIMIT));
        CHECK(strlen(out.writer) == 64);
    }
    CHECK(h.reports == HM_ORIGIN_LIMIT);
}
