// Independently calculated sizes: three or four control points and a single
// float4 slot per point. The two halves of the ring use *different* units.
#include "arcturus-engine/patch.hpp"
#include "test.hpp"

using namespace arcturus::engine;

TEST(patch_factor_stream_steps_by_draw_id_even_for_remapped_control_points) {
    for (bool quad : {false, true}) for (unsigned step = 0; step < 4; ++step) {
        PatchBatch b{};
        b.quad = quad;
        b.points = quad ? 4 : 3;
        b.first = 5; b.count = 2;
        b.baseInstance = 7; b.instances = 3;
        b.factors = {4, 2000};
        b.factorStep = step;
        b.instanceStride = 128;
        b.scale = 0.25f;
        b.scaleEnabled = (step & 1) != 0;
        b.maximum = 16;
        b.remap = true;
        b.patchIndices = {8, 36};
        b.attributes = 2;
        b.vertexStride = 48;
        b.vertices = {8, 8 + 9 * 48 + 32};
        for (uint32_t width : {2u, 4u}) {
            b.indexBytes = width;
            b.controlIndices = {4, 4 + width * 7 * b.points};
            PatchStreams s{};
            CHECK(patchStreams(b, 2, 16, s));
            CHECK_EQ(s.instance, 9u);
            CHECK_EQ(s.config[0], 5u);
            CHECK_EQ(s.config[1], (step & 1) ? (quad ? 12u : 8u) : 0u);
            CHECK_EQ(s.config[2], (step & 1) ? 0x3e800000u : 0x3f800000u);
            CHECK_EQ(s.config[3], 0x41800000u);
            CHECK_EQ(s.config[4], 7u);
            CHECK_EQ(s.config[5], 10u);
            CHECK_EQ(s.config[6], 48u);
            CHECK_EQ(s.factorBytes, (quad ? 12u : 8u) * (1 + (step & 1)));
            CHECK_EQ(s.factors, 4u + ((step & 1) ? (quad ? 60u : 40u) : 0u) + ((step & 2) ? 1152u : 0u));
            CHECK_EQ(s.patchIndices, 28u);
            CHECK_EQ(s.patchIndexBytes, 8u);
            CHECK_EQ(s.vertexCount, 2u * b.points);
            CHECK(!patchStreams(b, 3, 16, s));
            b.factors.length = s.factors + s.factorBytes - 1;
            CHECK(!patchStreams(b, 0, 16, s)); // the final instance is short
            b.factors.length++;
            CHECK(patchStreams(b, 0, 16, s));
            --b.patchIndices.length;
            CHECK(!patchStreams(b, 0, 16, s));
            ++b.patchIndices.length;
        }
    }
}

TEST(patch_stream_bounds_are_checked_before_narrowing) {
    PatchBatch b{};
    b.points = 3; b.maximum = 64;
    b.count = 1; b.instances = 1;
    b.factors = {0, 8};
    PatchStreams s{};
    CHECK(!patchStreams(b, 0, 16, s));
    CHECK(patchStreams(b, 0, 64, s));
    b.maximum = 16;
    b.indexBytes = 2; b.controlIndices = {2, 8};
    CHECK(patchStreams(b, 0, 16, s));
    b.controlIndices.length--;
    CHECK(!patchStreams(b, 0, 16, s));
    b.controlIndices.length++;
    b.instanceStride = UINT64_MAX - 3; b.factorStep = 3; b.instances = 2;
    b.factors.length = UINT64_MAX;
    CHECK(!patchStreams(b, 0, 16, s));
    b.instances = 1; b.factors.offset = UINT64_MAX - 3;
    CHECK(!patchStreams(b, 0, 16, s));
    b.factors = {0,8};
    b.first = uint64_t(UINT32_MAX) + 1;
    CHECK(!patchStreams(b, 0, 16, s));
    b.first = 0; b.instances = 2; b.baseInstance = UINT32_MAX; b.instanceStride = 0;
    CHECK(!patchStreams(b, 0, 16, s));
    b.baseInstance = 0; b.scaleEnabled = true;
    b.scale = NAN; CHECK(!patchStreams(b, 0, 16, s));
    b.scale = 1; b.count = UINT32_MAX;
    CHECK(!patchStreams(b, 0, 16, s));
    b.count = 1; b.attributes = 1; b.vertexStride = 16; b.vertices = {0, 16};
    CHECK(patchStreams(b, 0, 16, s));
    b.vertices.length = 15; CHECK(!patchStreams(b, 0, 16, s));
}

TEST(patch_geometry_counts_input_vertices_and_keeps_both_address_words) {
    PatchGeometry g{};
    const uint64_t address = 0x1fffff000ULL;
    for (bool quad : {false, true}) {
        PatchBatch b{};
        b.quad = quad;
        b.points = quad ? 4 : 3;
        const unsigned h = quad ? 16 : 12, f = quad ? 7 : 5;
        CHECK(patchGeometry(b, 4, h, f, 8, address, 139264, g));
        CHECK_EQ(g.subdraw, quad ? 1168u : 1227u);
        CHECK_EQ(g.inputSize, b.points);
        CHECK_EQ(g.waveInput, 4u);
        CHECK_EQ(g.vs[0], 16u * b.points);
        CHECK_EQ(g.hs[1], 16u);
        CHECK_EQ(g.hs[2], h);
        CHECK_EQ(g.ds[1], 32u);
        CHECK_EQ(g.ds[2], h);
        CHECK_EQ(g.ds[3], b.points);
        CHECK_EQ(g.hs[4], 0x1000u);
        CHECK_EQ(g.hs[5], 2u);
        CHECK_EQ(g.ds[6], 0xfffff000u);
        CHECK_EQ(g.ds[7], 1u);
        CHECK(!patchGeometry(b, 4, h, f, 8, address, 139263, g));
        CHECK(!patchGeometry(b, 4, h, f, 8, address + 4, 139264, g));
        CHECK(!patchGeometry(b, 4, h, f, 8, UINT64_MAX - 4095, 139264, g));
        CHECK(!patchGeometry(b, 4, h, 12 - f, 8, address, 139264, g));
        CHECK(!patchGeometry(b, 4, h * b.points, f, 8, address, 139264, g));
        CHECK(!patchGeometry(b, 0, 0, f, 8, address, 139264, g));
    }
}

TEST(patch_records_limit_before_remap_and_control_indices) {
    PatchBatch b{};
    b.quad = true;
    b.count = b.instances = 1;
    b.points = 32;
    b.attributes = 3;
    b.maximum = 16;
    b.factors = {0, 12};
    b.vertices = {0, 64 * 12};
    b.vertexSpan = b.vertexStride = 12;
    b.patchLimit = 1;
    PatchStreams streams{};
    CHECK(patchStreams(b, 0, 16, streams));
    CHECK_EQ(streams.config[4], 1u);
    CHECK_EQ(streams.config[5], 64u);
    b.count = 2;
    CHECK(!patchStreams(b, 0, 16, streams));
    b.indexBytes = 2;
    b.controlIndices = {0, 128};
    CHECK(!patchStreams(b, 0, 16, streams));
    b.remap = true;
    b.patchIndices = {0, 8};
    CHECK(patchStreams(b, 0, 16, streams));
    CHECK_EQ(streams.config[4], 1u);
    b.patchLimit = 7;
    CHECK(patchStreams(b, 0, 16, streams));
    CHECK_EQ(streams.config[4], 2u);
    b.patchOnly = true;
    CHECK(!patchStreams(b, 0, 16, streams));
    b.indexBytes = 0;
    b.controlIndices = {};
    b.vertices = {};
    CHECK(patchStreams(b, 0, 16, streams));
    CHECK_EQ(streams.config[4], 7u);
    CHECK_EQ(streams.config[5], 0u);
    CHECK_EQ(streams.config[3], 0x41800000u);
}
