// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>

namespace arcturus::engine {
// Part of the on-disk Stage. Vertex layout is a pipeline property, not a
// shader property: resolve the descriptor and any dynamic stride at draw.
struct CoverPosition {
    enum : uint8_t { Unknown, Attribute, Matrix, VertexId };
    uint8_t kind, input, matrix, rgba;
    uint32_t offset;   // byte offset of four float4 columns in the matrix UBO
};
// Where a draw's rectangle is to be read from, all else about it checked (cover::describe): six float4 positions, and the
// matrix they go through, or none. The memory itself is read by cover::measure, at once or as the buffer is submitted.
class Buffer;
struct CoverGeometry {
    const Buffer* vertices = nullptr;
    const Buffer* matrix = nullptr;
    uint64_t verticesAt = 0, matrixAt = 0;
    uint32_t stride = 0;
    double width = 0, height = 0;
    uint32_t clip[4] = {};
};
}
