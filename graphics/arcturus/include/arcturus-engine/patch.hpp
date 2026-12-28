// Metal supplies a dense factor stream even when the vertex data is indexed.
// This is the contract of compilePatchVertex and compilePatchHull. The spans
// are byte offsets within retained buffers. Never interpret a GPU-produced
// index on the host. No empty draw reaches this planner.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace arcturus::engine {

struct PatchRange {
    uint64_t offset = 0;
    uint64_t length = 0;  // entire buffer, not bytes after offset
};

struct PatchBatch {
    bool quad = false, remap = false, scaleEnabled = false;
    uint32_t points = 0, attributes = 0, indexBytes = 0, vertexStride = 0;
    uint32_t vertexSpan = 0; // last attribute end in the shortest stream, 0 for dense float4s
    // Limit independently by the shortest per-patch stream. Its records
    // are addressed before following any control-point index.
    uint32_t patchLimit = 0;
    bool patchOnly = false;
    uint32_t factorStep = 0;  // Metal: bit 0 per patch, bit 1 per instance
    uint32_t maximum = 0;
    float scale = 1;
    uint64_t first = 0, count = 0, baseInstance = 0, instances = 0, instanceStride = 0;
    PatchRange factors, patchIndices, vertices, controlIndices;
};

struct PatchStreams {
    uint64_t factors = 0, patchIndices = 0;
    uint32_t factorBytes = 0, patchIndexBytes = 0, vertexBytes = 0, controlBytes = 0;
    uint32_t vertexCount = 0, instance = 0, config[8] = {};
};

// Check the *last* instance even for the first call. A short buffer cannot
// turn into a partially encoded draw. Limits are checked before adding
// instance and patch offsets, including the possible uint64_t product.
inline bool patchStreams(const PatchBatch& b, uint64_t instance, uint32_t familyLimit, PatchStreams& streams) {
    if ((familyLimit != 16 && familyLimit != 64) || !b.maximum || b.maximum > familyLimit ||
        !b.points || b.points > 32 || b.attributes > 31 || b.factorStep > 3 || !b.count ||
        b.count > UINT32_MAX / b.points || b.first > UINT32_MAX - (b.count - 1) ||
        !b.instances || b.instances > UINT32_MAX || b.baseInstance > UINT32_MAX - (b.instances - 1) ||
        instance >= b.instances || (b.scaleEnabled && (!std::isfinite(b.scale) || b.scale < 0)) ||
        (b.factors.offset & 3) || (b.instanceStride & 3) || b.factors.offset > b.factors.length ||
        (b.indexBytes != 0 && b.indexBytes != 2 && b.indexBytes != 4)) return false;
    const uint32_t record = b.quad ? 12 : 8;
    const uint32_t stride = (b.factorStep & 1) ? record : 0;
    const uint64_t step = (b.factorStep & 2) ? b.instanceStride : 0;
    const uint64_t needed = (b.count - 1) * stride + record;
    const uint64_t last = b.first * stride + needed;
    const uint64_t room = b.factors.length - b.factors.offset;
    if (needed > UINT32_MAX || last > room || (step && b.baseInstance + b.instances - 1 > (room - last) / step))
        return false;

    PatchStreams out{};
    out.instance = uint32_t(b.baseInstance + instance);
    out.vertexCount = uint32_t(b.count * b.points);
    out.factors = b.factors.offset + b.first * stride + out.instance * step;
    out.factorBytes = uint32_t(needed);
    if (b.remap) {
        if ((b.patchIndices.offset & 3) || b.patchIndices.offset > b.patchIndices.length ||
            b.count > UINT32_MAX / 4 || b.first + b.count > (b.patchIndices.length - b.patchIndices.offset) / 4)
            return false;
        out.patchIndices = b.patchIndices.offset + b.first * 4;
        out.patchIndexBytes = uint32_t(b.count * 4);
    } else if (b.patchIndices.length || b.patchIndices.offset) return false;

    const float effective = b.scaleEnabled ? b.scale : 1.0f, maximum = float(b.maximum);
    out.config[0] = uint32_t(b.first);
    out.config[1] = stride;
    std::memcpy(&out.config[2], &effective, sizeof(float));
    std::memcpy(&out.config[3], &maximum, sizeof(float));
    if (b.indexBytes) {
        if ((b.controlIndices.offset % b.indexBytes) || b.controlIndices.offset >= b.controlIndices.length ||
            b.controlIndices.length - b.controlIndices.offset > UINT32_MAX) return false;
        out.controlBytes = uint32_t(b.controlIndices.length - b.controlIndices.offset);
        out.config[4] = out.controlBytes / b.indexBytes / b.points;
    } else if (b.controlIndices.length || b.controlIndices.offset) return false;

    if (b.patchOnly && (!b.attributes || !b.patchLimit || b.indexBytes)) return false;
    if (b.attributes && !b.patchOnly) {
        const unsigned bytes = b.vertexSpan ? b.vertexSpan : b.attributes * 16;
        if (b.vertexStride < bytes || (b.vertexStride & 3) || (b.vertices.offset & 3) ||
            b.vertices.offset >= b.vertices.length || b.vertices.length - b.vertices.offset > UINT32_MAX)
            return false;
        out.vertexBytes = uint32_t(b.vertices.length - b.vertices.offset);
        if (out.vertexBytes < bytes) return false;
        out.config[5] = 1 + (out.vertexBytes - bytes) / b.vertexStride;
        out.config[6] = b.vertexStride;
        if (!b.indexBytes) out.config[4] = out.config[5] / b.points;
    }
    if (b.patchLimit)
        out.config[4] = b.patchOnly ? b.patchLimit : std::min(out.config[4], b.patchLimit);
    if ((b.attributes || b.indexBytes) && (!out.config[4] || (!b.remap && b.first + b.count > out.config[4])))
        return false;
    streams = out;
    return true;
}

// A650 uses the small factor and parameter rings described in
// tu_device.h:339-341 and tu_pipeline.cc:1073-1254. VS input strides are in
// bytes, HS->DS uses dwords, and CP_SET_SUBDRAW_SIZE counts vertices.
struct PatchGeometry {
    static constexpr uint32_t factorCapacity = 8192;
    static constexpr uint32_t parameterCapacity = 131072;
    static constexpr uint32_t bytes = factorCapacity + parameterCapacity;
    uint32_t vs[4] = {}, hs[8] = {}, ds[8] = {};
    uint32_t vertices = 0, inputSize = 0, waveInput = 0, subdraw = 0;
};

inline bool patchGeometry(const PatchBatch& b, uint32_t vsWords, uint32_t hsWords, uint32_t factorWords,
                          uint32_t dsWords, uint64_t scratch, uint64_t scratchBytes, PatchGeometry& result) {
    if (!b.points || b.points > 32 || b.attributes > 31 || vsWords != 4 * std::max(1u, b.attributes) ||
        hsWords != vsWords * b.points || factorWords != (b.quad ? 7u : 5u) || dsWords > UINT32_MAX / 4 ||
        !scratch || (scratch & 4095) || scratchBytes < PatchGeometry::bytes ||
        scratch > UINT64_MAX - PatchGeometry::bytes) return false;
    const uint32_t input = b.points * vsWords / 4;
    const uint32_t patches = std::min(16384 / (input * 16), 64 / b.points);
    const uint32_t chunk = std::min(PatchGeometry::factorCapacity / (factorWords * 4),
                                    PatchGeometry::parameterCapacity / (hsWords * 4));
    if (!patches || !chunk) return false;
    const uint64_t parameters = scratch + PatchGeometry::factorCapacity;
    PatchGeometry o{};
    o.vertices = b.points;
    o.inputSize = input;
    o.waveInput = (patches * input * 16 + 255) / 256;
    o.subdraw = chunk * b.points;
    o.vs[0] = o.hs[0] = 4 * vsWords * b.points;
    o.vs[1] = o.hs[1] = 4 * vsWords;
    o.ds[1] = 4 * dsWords;
    o.hs[2] = o.ds[2] = hsWords;
    o.hs[3] = o.ds[3] = b.points;
    o.hs[4] = o.ds[4] = uint32_t(parameters);
    o.hs[5] = o.ds[5] = uint32_t(parameters >> 32);
    o.hs[6] = o.ds[6] = uint32_t(scratch);
    o.hs[7] = o.ds[7] = uint32_t(scratch >> 32);
    result = o;
    return true;
}

} // namespace arcturus::engine
