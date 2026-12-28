// SPDX-License-Identifier: MIT
#pragma once
#include "nir_builder.h"

// On the single-sample graphics path, immediately before lowerFbRead.
// The caller must also check format, write mask and existing blend state.
// A return of 2 requires One, OneMinusSrcAlpha, Add for both RGB and A.
namespace fetch_blend_detail {

static inline bool op(nir_scalar x, nir_op code) {
    if (x.def->bit_size != 32 || !nir_scalar_is_alu(x) || nir_scalar_alu_op(x) != code) return false;
    auto* alu = nir_instr_as_alu(x.def->parent_instr);
    return !alu->exact && !nir_alu_instr_is_signed_zero_inf_nan_preserve(alu);
}

static inline nir_scalar arg(nir_scalar x, unsigned i) {
    return nir_scalar_chase_movs(nir_scalar_chase_alu_src(x, i));
}

static inline bool one(nir_scalar x) {
    return x.def->bit_size == 32 && nir_scalar_is_const(x) && nir_scalar_as_uint(x) == 0x3f800000u;
}

// Recover the two SSA scalars S[i] and A in S[i] + D[i] * (1 - A).
// A has to be precisely S[3], including swizzles. No rounding or clamps.
static inline bool lane(nir_scalar sum, nir_def* dst, unsigned i, nir_scalar& src, nir_scalar& alpha) {
    if (!op(sum, nir_op_fadd)) return false;
    for (unsigned j = 0; j < 2; j++) {
        nir_scalar mul = arg(sum, j);
        if (!op(mul, nir_op_fmul)) continue;
        nir_scalar d = nir_get_scalar(dst, i);
        unsigned k = nir_scalar_equal(arg(mul, 0), d) ? 0 : 1;
        if (!nir_scalar_equal(arg(mul, k), d)) continue;
        nir_scalar scale = arg(mul, 1 - k);
        if (op(scale, nir_op_fsub) && one(arg(scale, 0))) {
            alpha = arg(scale, 1);
        } else if (op(scale, nir_op_fadd)) {
            unsigned p = one(arg(scale, 0)) ? 0 : 1;
            nir_scalar neg = arg(scale, 1 - p);
            if (!one(arg(scale, p)) || !op(neg, nir_op_fneg)) continue;
            alpha = arg(neg, 0);
        } else {
            continue;
        }
        src = arg(sum, 1 - j);
        return src.def->bit_size == 32 && alpha.def->bit_size == 32;
    }
    return false;
}

// A store whose source itself used D (including through another channel,
// a texture coordinate or a condition) cannot be moved to fixed blending.
// Bound the walk by the small tail we expect, rejecting bigger graphs.
static inline bool independent(nir_def* dst, nir_intrinsic_instr* store, const nir_scalar src[4]) {
    nir_def* work[32] = {dst};
    unsigned count = 1;
    for (unsigned k = 0; k < count; k++) {
        for (unsigned i = 0; i < 4; i++)
            if (src[i].def == work[k]) return false;
        nir_foreach_use(use, work[k]) {
            if (nir_src_is_if(use)) return false;
            nir_instr* instr = nir_src_parent_instr(use);
            if (instr == &store->instr) continue;
            if (instr->type != nir_instr_type_alu) return false;
            nir_def* out = &nir_instr_as_alu(instr)->def;
            unsigned j = 0;
            while (j < count && work[j] != out) j++;
            if (j != count) continue;
            if (count == 32) return false;
            work[count++] = out;
        }
    }
    return true;
}

}  // namespace fetch_blend_detail

static inline unsigned tryFetchBlend(nir_shader* nir) {
    constexpr uint64_t rt = BITFIELD64_BIT(FRAG_RESULT_DATA0);
    if (!nir || nir->info.stage != MESA_SHADER_FRAGMENT || !nir->info.fs.uses_fbfetch_output ||
        !nir->info.fs.fbfetch_coherent || nir->info.fs.uses_discard || nir->info.fs.color_is_dual_source ||
        nir->info.fs.uses_sample_shading || nir->info.writes_memory || (nir->info.outputs_written & ~rt) ||
        nir->info.outputs_read != rt || nir->num_outputs > 1) return 0;
    // AIR sets outputs_read but does not gather outputs_written before ir3.
    // Prove the sole destination from the declaration and the actual store.

    nir_variable* out = nullptr;
    nir_foreach_shader_out_variable(var, nir) {
        if (out || var->data.location != FRAG_RESULT_DATA0 || var->data.location_frac || var->data.index ||
            var->type != glsl_vec4_type()) return 0;
        out = var;
    }
    if (!out) return 0;
    nir_function_impl* main = nullptr;
    nir_foreach_function_impl(impl, nir) {
        if (main || !impl->function->is_entrypoint) return 0;
        main = impl;
    }
    if (!main) return 0;

    nir_intrinsic_instr *read = nullptr, *store = nullptr;
    unsigned blocks = 0;
    nir_foreach_block(block, main) {
        if (++blocks != 1) return 0;
        nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu || instr->type == nir_instr_type_load_const ||
                instr->type == nir_instr_type_deref) continue;
            if (instr->type == nir_instr_type_tex) {
                if (nir_instr_as_tex(instr)->op == nir_texop_txf_ms_fb) return 0;
                continue;
            }
            if (instr->type != nir_instr_type_intrinsic) return 0;
            auto* in = nir_instr_as_intrinsic(instr);
            if (nir_intrinsic_has_access(in) && (nir_intrinsic_access(in) & ACCESS_VOLATILE)) return 0;
            if (in->intrinsic == nir_intrinsic_store_deref) {
                nir_deref_instr* ptr = nir_src_as_deref(in->src[0]);
                if (store || !ptr || ptr->deref_type != nir_deref_type_var || ptr->var != out ||
                    nir_intrinsic_write_mask(in) != 15 || in->src[1].ssa->num_components != 4 ||
                    in->src[1].ssa->bit_size != 32) return 0;
                store = in;
            } else if (in->intrinsic == nir_intrinsic_load_output) {
                nir_io_semantics io = nir_intrinsic_io_semantics(in);
                if (read || io.location != FRAG_RESULT_DATA0 || io.num_slots != 1 || io.dual_source_blend_index ||
                    !io.fb_fetch_output || !io.fb_fetch_output_coherent || nir_intrinsic_component(in) ||
                    nir_intrinsic_dest_type(in) != nir_type_float32 || in->def.num_components != 4 ||
                    in->def.bit_size != 32 || !nir_src_is_const(in->src[0]) || nir_src_as_uint(in->src[0])) return 0;
                read = in;
            } else if (!(nir_intrinsic_infos[in->intrinsic].flags & NIR_INTRINSIC_CAN_ELIMINATE) ||
                       (nir_intrinsic_has_io_semantics(in) && in->intrinsic != nir_intrinsic_load_input &&
                        in->intrinsic != nir_intrinsic_load_interpolated_input) ||
                       (in->intrinsic == nir_intrinsic_load_deref &&
                        nir_deref_mode_may_be(nir_src_as_deref(in->src[0]), nir_var_shader_out))) {
                return 0;
            }
        }
    }
    if (!store) return 0;

    unsigned result = 1;
    if (read && !nir_def_is_unused(&read->def)) {
        nir_scalar src[4], alpha[4];
        for (unsigned i = 0; i < 4; i++) {
            nir_scalar sum = nir_scalar_resolved(store->src[1].ssa, i);
            if (!fetch_blend_detail::lane(sum, &read->def, i, src[i], alpha[i])) return 0;
        }
        for (nir_scalar a : alpha)
            if (!nir_scalar_equal(a, src[3])) return 0;
        if (!fetch_blend_detail::independent(&read->def, store, src)) return 0;

        nir_builder b = nir_builder_at(nir_before_instr(&store->instr));
        nir_def* channels[4];
        for (unsigned i = 0; i < 4; ++i) channels[i] = nir_channel(&b, src[i].def, src[i].comp);
        nir_src_rewrite(&store->src[1], nir_vec(&b, channels, 4));
        result = 2;
    }
    // Constant folding may already have removed the load. The AIR front end
    // sets these bits eagerly, and lowerFbRead uses them even in this case.
    if (read) {
        nir_metadata_preserve(main, nir_metadata_control_flow);
        nir_opt_dce(nir);
    }
    nir->info.outputs_read &= ~rt;
    nir->info.fs.uses_fbfetch_output = false;
    nir->info.fs.fbfetch_coherent = false;
    return result;
}
