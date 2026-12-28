// SPDX-License-Identifier: MIT
#include "../runtime/icb.h"
#include "test.hpp"
#include <initializer_list>

TEST(icb_selection_requires_one_exact_process_on_the_matching_chip_per_encoder) {
    constexpr uint32_t chip = 0x06050002u;
    const char* both = "metal_icb_compute=SystemCheck\tmetal_icb_render=SystemCheck";
    for (bool compute : {false, true}) {
        CHECK(hm_icb_enabled(chip, "SystemCheck", both, compute));
        CHECK(!hm_icb_enabled(0x06030500u, "SystemCheck", both, compute));
        CHECK(!hm_icb_enabled(0x06050001u, "SystemCheck", both, compute));
        CHECK(!hm_icb_enabled(chip, "System", both, compute));
        CHECK(!hm_icb_enabled(chip, nullptr, both, compute));
        CHECK(!hm_icb_enabled(chip, "SystemCheck", nullptr, compute));
        CHECK(hm_icb_enabled(chip, "SystemCheck", "", compute));
        const std::string key = compute ? "metal_icb_compute" : "metal_icb_render";
        const std::string on = key + "=SystemCheck";
        CHECK(hm_icb_enabled(chip, "SystemCheck", on.c_str(), compute));
        CHECK(!hm_icb_enabled(chip, "App", on.c_str(), compute));
        CHECK(hm_icb_enabled(chip, "App", on.c_str(), !compute));
        CHECK(hm_icb_enabled(chip, "App", (key + "=1").c_str(), compute));
        for (const auto& bad : {key, key + "=", key + "=0", on + "2",
                                on + ",App", on + " " + on, on + " " + key + "=App"})
            CHECK(!hm_icb_enabled(chip, "SystemCheck", bad.c_str(), compute));
    }
    const char* split = "metal_icb_render=App metal_icb_compute=SystemCheck";
    CHECK(hm_icb_enabled(chip, "App", split, false));
    CHECK(!hm_icb_enabled(chip, "App", split, true));
    CHECK(!hm_icb_enabled(chip, "SystemCheck", split, false));
    CHECK(hm_icb_enabled(chip, "SystemCheck", split, true));
}

TEST(icb_descriptors_require_one_supported_domain_and_bounded_resources) {
    for (bool compute : {false, true}) {
        const uint64_t types = compute ? HM_ICB_COMPUTE : HM_ICB_RENDER;
        hm_icb_layout d{types, 4096, 31, compute ? 0u : 31u, compute, false, false};
        CHECK(hm_icb_layout_ok(&d, compute, !compute));
        CHECK(!hm_icb_layout_ok(&d, !compute, compute));
        CHECK(!hm_icb_layout_ok(&d, false, false));
        for (const uint64_t invalid : {uint64_t(0), uint64_t(4), uint64_t(33), types | (uint64_t(1) << 32), UINT64_MAX}) {
            auto bad = d;
            bad.types = invalid;
            CHECK(!hm_icb_layout_ok(&bad, true, true));
        }
        d.compute = !compute;
        CHECK(!hm_icb_layout_ok(&d, true, true));
        d.compute = compute;
        for (uint64_t n : {uint64_t(0), uint64_t(4097), UINT64_MAX}) {
            auto bad = d;
            bad.count = n;
            CHECK(!hm_icb_layout_ok(&bad, true, true));
        }
        d.count = 1;
        d.fragment++;
        CHECK(!hm_icb_layout_ok(&d, true, true));
        d.fragment = 0;
        d.primary++;
        CHECK(!hm_icb_layout_ok(&d, true, true));
        d.primary = 0;
        CHECK(hm_icb_layout_ok(&d, true, true));
    }
}

namespace {
// System Check records live guards in 0 and 5. The hole at 2 is never filled.
// The host checks the replay plan; shader output is a separate device check.
void checkIcbRange(bool compute) {
    const unsigned op = compute ? HM_ICB_GROUPS : HM_ICB_DRAW;
    const hm_icb_layout d{op, 6, 1, 0, compute, true, false};
    CHECK(hm_icb_layout_ok(&d, compute, !compute));
    hm_icb_slot slots[6]{};
    uint16_t list[6]{};
    for (unsigned s : {0u, 1u, 3u, 4u, 5u}) {
        CHECK(hm_icb_binding(&d, false, 0, s * 256, 6 * 256));
        if (compute) {
            const uint64_t grid[] = {s + 1u, 1, 1}, group[] = {2, 1, 1};
            CHECK(hm_icb_grid_ok(grid, group, false, 2));
        } else {
            CHECK(hm_icb_draw_ok(3, 0, 6, 1, s));
        }
        CHECK(hm_icb_record(&d, &slots[s], op));
    }
    CHECK_EQ(hm_icb_plan(&d, slots, compute, true, 1, 4, list), 3);
    CHECK(list[0] == 1 && list[1] == 3 && list[2] == 4);
    hm_icb_reset(&slots[3]);
    CHECK_EQ(hm_icb_plan(&d, slots, compute, true, 1, 4, list), 2);
    CHECK(list[0] == 1 && list[1] == 4);
    CHECK_EQ(hm_icb_plan(&d, slots, compute, true, 0, 6, list), 4);
    CHECK(list[0] == 0 && list[1] == 1 && list[2] == 4 && list[3] == 5);
    CHECK_EQ(hm_icb_plan(&d, slots, compute, true, 2, 2, list), 0);
}
} // namespace

TEST(icb_compute_range_skips_the_hole_and_only_resets_slot_three) { checkIcbRange(true); }
TEST(icb_render_range_skips_the_hole_and_only_resets_slot_three) { checkIcbRange(false); }

TEST(icb_pipeline_and_buffer_inheritance_are_independent) {
    for (bool compute : {false, true}) for (bool pipeline : {false, true}) for (bool buffers : {false, true}) {
        const unsigned op = compute ? HM_ICB_THREADS : HM_ICB_INDEXED;
        const hm_icb_layout d{op, 1, 2, compute ? 0u : 1u, compute, pipeline, buffers};
        CHECK(hm_icb_layout_ok(&d, true, true));
        CHECK_EQ(hm_icb_binding(&d, false, 1, 60, 64), !buffers);
        CHECK_EQ(hm_icb_binding(&d, false, 1, 63, 64), !compute && !buffers);
        CHECK_EQ(hm_icb_binding(&d, true, 0, 0, 64), !compute && !buffers);
        hm_icb_slot s{0, false, !pipeline, false};
        uint16_t list[1]{};
        CHECK(hm_icb_record(&d, &s, op));
        CHECK_EQ(hm_icb_plan(&d, &s, compute, true, 0, 1, list), 1);
        const int parentMissing = hm_icb_plan(&d, &s, compute, false, 0, 1, list);
        CHECK(pipeline ? parentMissing < 0 : parentMissing == 1);
        CHECK(hm_icb_plan(&d, &s, !compute, true, 0, 1, list) < 0);
        s.pipeline = pipeline;
        CHECK(hm_icb_plan(&d, &s, compute, true, 0, 1, list) < 0);
        s.op = 0;
        CHECK(!hm_icb_record(&d, &s, op));
        CHECK(s.invalid);
    }
}

TEST(icb_an_invalid_slot_rejects_the_range_until_reset_even_after_valid_commands) {
    const hm_icb_layout d{HM_ICB_RENDER, 3, 31, 1, false, false, false};
    hm_icb_slot slots[] = {{HM_ICB_DRAW, false, true, false}, {}, {HM_ICB_INDEXED, false, true, false}};
    uint16_t list[3]{};
    for (unsigned bad : {0u, unsigned(HM_ICB_GROUPS), unsigned(HM_ICB_RENDER), 0x80000000u}) {
        slots[1].pipeline = true;
        CHECK(!hm_icb_record(&d, &slots[1], bad));
        CHECK(!hm_icb_record(&d, &slots[1], HM_ICB_DRAW));
        CHECK(hm_icb_plan(&d, slots, false, true, 0, 3, list) < 0);
        CHECK_EQ(hm_icb_plan(&d, slots, false, true, 2, 1, list), 1);
        CHECK_EQ(list[0], 2u);
        hm_icb_reset(&slots[1]);
        CHECK(!slots[1].op && !slots[1].pipeline && !slots[1].invalid);
        CHECK_EQ(hm_icb_plan(&d, slots, false, false, 0, 3, list), 2);
    }
    slots[1].pipeline = true;
    CHECK(hm_icb_record(&d, &slots[1], HM_ICB_INDEXED));
    CHECK(!hm_icb_record(&d, &slots[1], HM_ICB_DRAW));
    CHECK(hm_icb_plan(&d, slots, false, true, 0, 3, list) < 0);
    for (unsigned bad : {unsigned(HM_ICB_THREADS), unsigned(HM_ICB_RENDER)}) {
        slots[1] = {bad, false, true, false};
        CHECK(hm_icb_plan(&d, slots, false, true, 0, 3, list) < 0);
    }
}

TEST(icb_bindings_and_ranges_keep_native_width_and_accept_the_last_legal_entry) {
    hm_icb_layout d{HM_ICB_DRAW, HM_ICB_SLOTS, 31, 1, false, true, false};
    CHECK(hm_icb_binding(&d, false, 30, UINT64_MAX - 1, UINT64_MAX));
    CHECK(!hm_icb_binding(&d, false, 31, 0, 1));
    CHECK(!hm_icb_binding(&d, false, uint64_t(1) << 32, 0, 1));
    CHECK(!hm_icb_binding(&d, true, 1, 0, 1));
    CHECK(!hm_icb_binding(&d, true, 0, 0, 0));
    CHECK(!hm_icb_binding(&d, true, 0, 64, 64));
    CHECK(!hm_icb_binding(&d, true, 0, UINT64_MAX, 1));
    hm_icb_slot slots[HM_ICB_SLOTS]{};
    uint16_t list[HM_ICB_SLOTS]{};
    for (auto& slot : slots) CHECK(hm_icb_record(&d, &slot, HM_ICB_DRAW));
    CHECK_EQ(hm_icb_plan(&d, slots, false, true, 0, d.count, list), HM_ICB_SLOTS);
    for (unsigned i = 0; i < HM_ICB_SLOTS; ++i) CHECK_EQ(list[i], i);
    CHECK_EQ(hm_icb_plan(&d, slots, false, true, d.count, 0, list), 0);
    CHECK(hm_icb_plan(&d, slots, false, true, d.count + 1, 0, list) < 0);
    CHECK(hm_icb_plan(&d, slots, false, true, d.count - 1, 2, list) < 0);
    CHECK(hm_icb_plan(&d, slots, false, true, UINT64_MAX, 2, list) < 0);
    CHECK(hm_icb_plan(&d, slots, false, true, 2, UINT64_MAX, list) < 0);
    ++d.count;
    CHECK(hm_icb_plan(&d, slots, false, true, 0, 1, list) < 0);
}

TEST(icb_a_command_that_draws_nothing_is_passed_over_and_does_not_reject_the_range) {
    for (bool compute : {false, true}) {
        const uint64_t types = compute ? HM_ICB_COMPUTE : HM_ICB_RENDER;
        const unsigned op = compute ? HM_ICB_GROUPS : HM_ICB_DRAW;
        hm_icb_layout d{types, 3, 0, 0, compute, true, true};
        hm_icb_slot slots[3] = {};
        uint16_t list[3] = {};
        CHECK(hm_icb_record(&d, &slots[0], op));
        CHECK(hm_icb_record_empty(&d, &slots[1], op));
        CHECK(hm_icb_record(&d, &slots[2], op));
        CHECK_EQ(hm_icb_plan(&d, slots, compute, true, 0, 3, list), 2);
        CHECK(list[0] == 0 && list[1] == 2);
        // It is a command all the same: a second one in its slot is an error, and a reset clears both.
        CHECK(!hm_icb_record(&d, &slots[1], op));
        CHECK(hm_icb_plan(&d, slots, compute, true, 0, 3, list) < 0);
        hm_icb_reset(&slots[1]);
        CHECK(hm_icb_record(&d, &slots[1], op));
        CHECK_EQ(hm_icb_plan(&d, slots, compute, true, 0, 3, list), 3);
        hm_icb_slot wrong = {};
        CHECK(!hm_icb_record_empty(&d, &wrong, compute ? HM_ICB_DRAW : HM_ICB_GROUPS));
        CHECK(wrong.invalid);
    }
}

TEST(icb_draws_require_representable_last_vertex_and_instance) {
    const uint64_t top = UINT32_MAX;
    for (unsigned primitive = 0; primitive <= 4; ++primitive)
        CHECK(hm_icb_draw_ok(primitive, top, 1, 1, top));
    CHECK(hm_icb_draw_ok(4, 1, top, top, 1));
    CHECK(!hm_icb_draw_ok(5, 0, 1, 1, 0));
    CHECK(!hm_icb_draw_ok(top + 1, 0, 1, 1, 0));
    CHECK(!hm_icb_draw_ok(0, top, 2, 1, 0));
    CHECK(!hm_icb_draw_ok(0, 0, 1, 2, top));
    for (uint64_t bad : {uint64_t(0), top + 1, UINT64_MAX}) {
        CHECK(!hm_icb_draw_ok(3, 0, bad, 1, 0));
        CHECK(!hm_icb_draw_ok(3, 0, 1, bad, 0));
    }
}

TEST(icb_index_spans_respect_element_width_alignment_and_signed_base_gate) {
    for (uint64_t type : {0u, 1u}) {
        const uint64_t w = type ? 4 : 2;
        CHECK(hm_icb_indices_ok(type, w, 3, 4 * w, INT32_MAX, false));
        CHECK(hm_icb_indices_ok(type, w, 3, 4 * w, INT32_MIN, true));
        CHECK(!hm_icb_indices_ok(type, w, 3, 4 * w, -1, false));
        CHECK(!hm_icb_indices_ok(type, w, 3, 4 * w, int64_t(INT32_MIN) - 1, true));
        CHECK(!hm_icb_indices_ok(type, w, 3, 4 * w, int64_t(INT32_MAX) + 1, true));
        CHECK(!hm_icb_indices_ok(type, w / 2, 1, 4 * w, 0, false));
        CHECK(!hm_icb_indices_ok(type, w, 3, 4 * w - 1, 0, false));
        CHECK(!hm_icb_indices_ok(type, 2 * w, 1, w, 0, false));
        CHECK(!hm_icb_indices_ok(type, 0, UINT64_MAX, UINT64_MAX, 0, false));
        CHECK(!hm_icb_indices_ok(type, UINT64_MAX - (w - 1), 1, UINT64_MAX, 0, false));
    }
    CHECK(!hm_icb_indices_ok(2, 0, 1, 4, 0, true));
}

TEST(icb_thread_grids_and_group_grids_have_different_products) {
    const uint64_t top = UINT32_MAX;
    uint64_t grid[] = {1, 1, 1}, group[] = {8, 4, 2};
    CHECK(hm_icb_grid_ok(grid, group, false, 64));
    CHECK(!hm_icb_grid_ok(grid, group, false, 63));
    CHECK(!hm_icb_grid_ok(grid, group, true, 0));
    for (unsigned i = 0; i < 3; ++i) {
        const uint64_t width = group[i];
        grid[i] = top / width;
        CHECK(hm_icb_grid_ok(grid, group, false, 64));
        ++grid[i];
        CHECK(!hm_icb_grid_ok(grid, group, false, 64));
        grid[i] = top;
        CHECK(hm_icb_grid_ok(grid, group, true, 64));
        for (uint64_t bad : {uint64_t(0), top + 1, UINT64_MAX}) {
            grid[i] = bad;
            CHECK(!hm_icb_grid_ok(grid, group, true, 64));
            grid[i] = 1;
            group[i] = bad;
            CHECK(!hm_icb_grid_ok(grid, group, false, UINT64_MAX));
            group[i] = width;
        }
    }
    const uint64_t huge[] = {top, top, 2};
    CHECK(!hm_icb_grid_ok(grid, huge, true, UINT64_MAX));
}

TEST(icb_gpu_ranges_read_at_execution_and_leave_holes_off) {
    CHECK(hm_icb_gpu_on(0x06050002, "SystemCheck", "metal_icb_gpu=SystemCheck"));
    CHECK(hm_icb_gpu_on(0x06050002, "SystemCheck", ""));
    CHECK(!hm_icb_gpu_on(0x06050002, "SystemCheck", "metal_icb_gpu=0"));
    CHECK(!hm_icb_gpu_on(0x06050002, "SystemCheck", "metal_icb_gpu=System"));
    CHECK(!hm_icb_gpu_on(0x06050001, "SystemCheck", "metal_icb_gpu=1"));
    CHECK(hm_icb_range_buffer(24,16));
    CHECK(!hm_icb_range_buffer(24,20));
    CHECK(!hm_icb_range_buffer(24,3));
    CHECK(!hm_icb_range_buffer(24,UINT64_MAX-3));
    CHECK(strstr(HM_ICB_MSL, "slot-first < count") != nullptr);
    auto encode = [](unsigned first, unsigned count, const unsigned* cmd, unsigned* dst) {
        HM_ICB_GATE
    };
    unsigned input[8]={0,6,33,7,13,0xfffffffbu,21};
    unsigned out[8]={0,0,0,0,0,101};
    for (unsigned slot : {0u,1u,3u,4u,5u}) {
        input[0]=slot;
        for (unsigned first : {0u,1u,2u,5u,6u,7u,UINT32_MAX}) {
            for (unsigned count : {0u,1u,3u,4u,6u,7u,UINT32_MAX}) {
                encode(first,count,input,out);
                bool take = uint64_t(first)+count<=6 && first<=slot && slot<uint64_t(first)+count;
                for (unsigned k=0;k<5;++k) CHECK_EQ(out[k],take?input[k+2]:0u);
                CHECK_EQ(out[5],101u);
            }
        }
    }
}

TEST(icb_device_commands_reach_only_inherited_pipeline_slots_in_gpu_range) {
    hm_icb_layout d{HM_ICB_DRAW,4,0,0,false,true,true};
    CHECK(hm_icb_gpu_layout(&d));
    d.inherit_pipeline=false;
    CHECK(!hm_icb_gpu_layout(&d));
    d.inherit_pipeline=true;
    d.types=HM_ICB_INDEXED;
    CHECK(hm_icb_gpu_layout(&d));
    d.types|=HM_ICB_DRAW;
    CHECK(!hm_icb_gpu_layout(&d));
    d.compute=true; d.types=HM_ICB_GROUPS;
    CHECK(hm_icb_gpu_layout(&d));
    d.inherit_buffers=false;
    CHECK(!hm_icb_gpu_layout(&d));
    uint32_t data[4+4*16]={4,1}, out[8]={};
    auto select=[](unsigned first, unsigned count, unsigned i, const unsigned* commands, unsigned* dst) {
        HM_ICB_READ_SLOT
    };
    CHECK(strstr(HM_ICB_ENCODE_MSL,"commands[at+9]==1") != nullptr);
    unsigned *s=data+4+16*2;
    s[0]=1; s[1]=3; s[2]=6; s[3]=2; s[4]=3; s[5]=7;
    select(1,2,2,data,out);
    CHECK_EQ(out[0],6u); CHECK_EQ(out[1],2u); CHECK_EQ(out[2],3u); CHECK_EQ(out[3],7u);
    select(0,2,2,data,out); CHECK_EQ(out[0],0u);
    select(1,2,1,data,out); CHECK_EQ(out[0],0u);
    select(2,UINT32_MAX,2,data,out); CHECK_EQ(out[0],0u);
    s[1]=1; select(2,1,2,data,out); CHECK_EQ(out[0],0u);
    data[1]=s[0]=2; data[2]=9; data[3]=2; s[1]=3; s[5]=~0u; s[6]=5;
    select(2,1,2,data,out);
    CHECK(out[0]==6 && out[1]==2 && out[2]==3 && out[3]==~0u && out[4]==5);
    data[3]=4; select(2,1,2,data,out); CHECK_EQ(out[0],6u);
    for (unsigned* field : {&data[3],s+2,s+3,s+4,s+6}) {
        unsigned save=*field;
        *field=UINT32_MAX;
        select(2,1,2,data,out);
        for (unsigned j=0; j<5; ++j) CHECK_EQ(out[j],0u);
        *field=save;
    }
    data[2]=8; select(2,1,2,data,out); CHECK_EQ(out[0],0u);
    data[1]=32; s[0]=32; s[7]=s[8]=s[9]=1;
    select(2,1,2,data,out); CHECK_EQ(out[0],6u);
    s[9]=7; select(2,1,2,data,out); CHECK_EQ(out[0],0u);
    memset(s,0,64); select(2,1,2,data,out); CHECK_EQ(out[0],0u);
}

TEST(icb_device_resource_tables_and_ordered_resets_do_not_touch_the_header) {
    hm_icb_layout layout{HM_ICB_DRAW,4,2,3,false,true,false};
    CHECK(hm_icb_gpu_layout(&layout));
    layout.primary=32;
    CHECK(!hm_icb_gpu_layout(&layout));
    layout.primary=2;
    layout.compute=true;
    layout.types=HM_ICB_GROUPS;
    CHECK(!hm_icb_gpu_layout(&layout));
    layout.fragment=0;
    CHECK(hm_icb_gpu_layout(&layout));
    uint64_t base=0,length=0;
    CHECK(hm_icb_reset_span(4,1,2,&base,&length));
    CHECK_EQ(base,80u);
    CHECK_EQ(length,128u);
    CHECK(!hm_icb_reset_span(4,2,3,&base,&length));
    CHECK(!hm_icb_reset_span(4,UINT64_MAX,3,&base,&length));
    CHECK(!hm_icb_reset_span(4097,0,1,&base,&length));
    CHECK(hm_icb_reset_span(4,0,4,&base,&length));
    CHECK_EQ(base,16u);
    CHECK_EQ(length,256u);
}

TEST(icb_range_filter_can_follow_only_a_persistent_resumable_colour_pass) {
    CHECK(hm_icb_can_split(false,false,1,false,1,1));
    CHECK(!hm_icb_can_split(true,false,1,false,1,1));
    CHECK(!hm_icb_can_split(false,true,1,false,1,1));
    CHECK(!hm_icb_can_split(false,false,4,false,1,1));
    CHECK(!hm_icb_can_split(false,false,1,true,1,1));
    CHECK(!hm_icb_can_split(false,false,1,false,2,1));
    CHECK(!hm_icb_can_split(false,false,1,false,1,0));
}
