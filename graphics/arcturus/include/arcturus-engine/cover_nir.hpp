// SPDX-License-Identifier: MIT
#pragma once
#include "arcturus-engine/cover_position.hpp"
#include "nir_builder.h"

// Read only the specialised program after IO lowering. Match SSA operands,
// never function names. A branch, a second writer or an unknown lane fails
// the whole proof. In particular ignore UV and colour transforms.
namespace arcturus::engine::cover_nir {
inline bool op(nir_scalar v, nir_op code) {
    return v.def->bit_size == 32 && nir_scalar_is_alu(v) && nir_scalar_alu_op(v) == code;
}
inline nir_scalar child(nir_scalar v, unsigned i) {
    return nir_scalar_chase_movs(nir_scalar_chase_alu_src(v, i));
}
inline nir_intrinsic_instr* intrinsic(nir_scalar v, nir_intrinsic_op code) {
    if (v.def->bit_size != 32 || v.def->parent_instr->type != nir_instr_type_intrinsic) return nullptr;
    auto* i = nir_instr_as_intrinsic(v.def->parent_instr);
    return i->intrinsic == code ? i : nullptr;
}
inline int attribute(nir_scalar v) {
    auto* i = intrinsic(v, nir_intrinsic_load_input);
    if (!i || i->def.num_components != 4 || nir_intrinsic_component(i) || !nir_src_is_const(i->src[0]) ||
        nir_src_as_uint(i->src[0]) || nir_intrinsic_dest_type(i) != nir_type_float32) return -1;
    unsigned a = nir_intrinsic_io_semantics(i).location - VERT_ATTRIB_GENERIC0;
    return a < 31 ? int(a) : -1;
}
inline int slot(nir_intrinsic_instr* i) {
    if (!i || i->def.num_components != 4 || !nir_src_is_const(i->src[0])) return -1;
    unsigned n = nir_src_as_uint(i->src[0]);
    return n < 31 ? int(n) : -1;
}
inline bool column(nir_scalar v, unsigned row, CoverPosition& p, unsigned& used) {
    if (!op(v, nir_op_fmul)) return false;
    auto x = child(v, 0), m = child(v, 1);
    if (attribute(x) < 0) { auto tmp = m; m = x; x = tmp; }
    int a = attribute(x);
    auto* u = intrinsic(m, nir_intrinsic_load_ubo);
    int b = slot(u);
    if (a < 0 || b < 0 || m.comp != row || (used & (1u << x.comp)) || !nir_src_is_const(u->src[1])) return false;
    uint32_t off = nir_src_as_uint(u->src[1]);
    if (off > 65520 || (off & 15) || off < 16u * x.comp) return false;
    off -= 16u * x.comp;
    if (p.kind == CoverPosition::Unknown) p = {CoverPosition::Matrix, uint8_t(a), uint8_t(b), 0, off};
    if (p.input != a || p.matrix != b || p.offset != off) return false;
    used |= 1u << x.comp;
    return true;
}
inline bool dot(nir_scalar v, unsigned row, CoverPosition& p, unsigned& used, unsigned depth = 0) {
    if (depth < 3 && op(v, nir_op_fadd))
        return dot(child(v, 0), row, p, used, depth+1) && dot(child(v, 1), row, p, used, depth+1);
    return column(v, row, p, used);
}
inline CoverPosition inspect(nir_shader* nir) {
    bool vs = nir->info.stage == MESA_SHADER_VERTEX;
    if (!vs && nir->info.stage != MESA_SHADER_FRAGMENT) return {};
    nir_def* source = nullptr;
    auto* entry = nir_shader_get_entrypoint(nir);
    if (!entry || exec_list_length(&entry->body) != 1) return {};
    nir_foreach_block(block, entry) {
        nir_foreach_instr(ins, block) {
            if (ins->type != nir_instr_type_intrinsic) continue;
            auto* i = nir_instr_as_intrinsic(ins);
            if (i->intrinsic != nir_intrinsic_store_output) continue;
            unsigned loc = nir_intrinsic_io_semantics(i).location;
            if (vs ? loc != VARYING_SLOT_POS : (loc != FRAG_RESULT_DATA0 && loc != FRAG_RESULT_COLOR)) continue;
            if (source || nir_intrinsic_component(i) || nir_intrinsic_write_mask(i) != 15 ||
                !nir_src_is_const(i->src[1]) || nir_src_as_uint(i->src[1])) return {};
            source = i->src[0].ssa;
        }
    }
    if (!source || source->num_components != 4) return {};
    if (!vs) return {0, 0, 0, 1, 0};
    if (source->bit_size != 32) return {};
    auto vec = nir_get_scalar(source, 0);
    int a = attribute(vec);
    if (a >= 0) return {CoverPosition::Attribute, uint8_t(a), 0, 0, 0};
    if (auto* u = intrinsic(vec, nir_intrinsic_load_ubo)) {
        int b = slot(u);
        auto index = nir_get_scalar(u->src[1].ssa, 0);
        if (b >= 0 && op(index, nir_op_ishl) && intrinsic(child(index, 0), nir_intrinsic_load_vertex_id) &&
            nir_scalar_is_const(child(index, 1)) && nir_scalar_as_uint(child(index, 1)) == 4)
            return {CoverPosition::VertexId, uint8_t(b), 0, 0, 0};
        return {};
    }
    CoverPosition p{};
    for (unsigned row = 0; row < 4; ++row) {
        unsigned used = 0;
        if (!dot(nir_scalar_chase_movs(nir_get_scalar(source, row)), row, p, used) || used != 15) return {};
    }
    return p;
}
}
