// SPDX-License-Identifier: MIT
#ifdef ARCTURUS_ENGINE_MESA
#include "test.hpp"

#include <cstring>
#include "nir.h"
#include "nir_builder.h"
#include "ir3/ir3_compiler.h"
#include "ir3/ir3_nir.h"
#include "ir3/ir3_shader.h"
#include "common/freedreno_dev_info.h"

#include "arcturus-engine/fetch_blend.hpp"

TEST(fetch_blend_matches_only_independent_rgba_source_over) {
    glsl_type_singleton_init_or_ref();
    fd_dev_id id{};
    id.chip_id = 0x06050002;  // A650, no device needed
    ir3_compiler_options options{};
    options.bindless_fb_read_descriptor = -1;
    options.disable_cache = true;
    auto* compiler = ir3_compiler_create(nullptr, &id, fd_dev_info_raw(&id), &options);
    CHECK(compiler);
    if (!compiler) {
        glsl_type_singleton_decref();
        return;
    }

    enum Shape { Over, Dead, WrongAlpha, Swizzle, Dependent, Clamped, Discard, Precise };
    for (auto shape : {Over, Dead, WrongAlpha, Swizzle, Dependent, Clamped, Discard, Precise}) {
        auto b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, ir3_get_compiler_options(compiler), "over");
        auto* n = b.shader;
        auto* src = nir_variable_create(n, nir_var_shader_in, glsl_vec4_type(), "src");
        src->data.location = VARYING_SLOT_VAR0;
        src->data.interpolation = INTERP_MODE_FLAT;
        auto* dst = nir_variable_create(n, nir_var_shader_out, glsl_vec4_type(), "dst");
        dst->data.location = FRAG_RESULT_DATA0;
        nir_io_semantics sem{};
        sem.location = FRAG_RESULT_DATA0;
        sem.num_slots = 1;
        sem.fb_fetch_output = sem.fb_fetch_output_coherent = true;
        auto* s = nir_load_var(&b, src);
        _nir_load_output_indices io{};
        io.dest_type = nir_type_float32;
        io.io_semantics = sem;
        auto* d = _nir_build_load_output(&b, 4, 32, nir_imm_int(&b, 0), io);
        if (shape == Dependent) s = nir_fadd(&b, s, d);
        if (shape == Swizzle)
            d = nir_vec4(&b, nir_channel(&b, d, 2), nir_channel(&b, d, 1), nir_channel(&b, d, 0), nir_channel(&b, d, 3));
        b.exact = shape == Precise;
        auto* a = nir_channel(&b, s, shape == WrongAlpha ? 0 : 3);
        auto* sum = nir_fadd(&b, s, nir_fmul(&b, d, nir_fsub(&b, nir_imm_float(&b, 1), a)));
        if (shape == Clamped) sum = nir_fsat(&b, sum);
        if (shape == Discard) nir_discard(&b);
        nir_store_var(&b, dst, shape == Dead ? s : sum, 15);
        n->info.inputs_read = BITFIELD64_BIT(VARYING_SLOT_VAR0);
        n->info.outputs_read = BITFIELD64_BIT(FRAG_RESULT_DATA0);
        n->info.fs.uses_fbfetch_output = n->info.fs.fbfetch_coherent = true;
        ir3_shader_nir_options opts{};
        ir3_nir_lower_io_to_temporaries(n);
        ir3_finalize_nir(compiler, &opts, n);

        auto* before = nir_shader_as_str(n, n);
        unsigned result = tryFetchBlend(n);
        CHECK_EQ(result, shape == Over ? 2u : shape == Dead ? 1u : 0u);
        if (!result) {
            CHECK_EQ(std::strcmp(before, nir_shader_as_str(n, n)), 0);
        } else {
            CHECK(!n->info.outputs_read && !n->info.fs.uses_fbfetch_output && !n->info.fs.fbfetch_coherent);
            nir_def *in = nullptr, *out = nullptr;
            nir_foreach_block(block, nir_shader_get_entrypoint(n)) {
                nir_foreach_instr(instr, block) {
                    if (instr->type != nir_instr_type_intrinsic) continue;
                    auto* op = nir_instr_as_intrinsic(instr);
                    CHECK(op->intrinsic != nir_intrinsic_load_output);
                    if (op->intrinsic == nir_intrinsic_load_deref) in = &op->def;
                    if (op->intrinsic == nir_intrinsic_store_deref) out = op->src[1].ssa;
                }
            }
            CHECK(in && out);
            if (in && out) {
                for (unsigned i = 0; i < 4; ++i)
                    CHECK(nir_scalar_equal(nir_scalar_resolved(out, i), nir_get_scalar(in, i)));
            }
            CHECK_EQ(tryFetchBlend(n), 0u);
        }
        ralloc_free(n);
    }
    ir3_compiler_destroy(compiler);
    glsl_type_singleton_decref();
}
#endif
