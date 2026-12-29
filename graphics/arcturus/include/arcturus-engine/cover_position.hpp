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
}
