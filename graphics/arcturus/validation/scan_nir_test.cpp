#ifdef ARCTURUS_ENGINE_MESA
#include "test.hpp"

#include "nir.h"
#include "nir_builder.h"

// Two independent adds can both become the same inclusive scan. Their
// consumers are stores, which must never be visited as additional adds.
TEST(scan_conversion_rewrites_only_the_original_users) {
    glsl_type_singleton_init_or_ref();
    nir_shader_compiler_options options{};
    enum Shape { Uint, Int, Float, Exact, OtherInput };
    for (auto shape : {Uint, Int, Float, Exact, OtherInput}) {
        auto b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, &options, "scans");
        bool fp = shape == Float || shape == Exact;
        auto* type = fp ? glsl_float_type() : shape == Int ? glsl_int_type() : glsl_uint_type();
        auto* input = nir_variable_create(b.shader, nir_var_shader_in, type, "x");
        input->data.location = VARYING_SLOT_VAR0;
        input->data.interpolation = INTERP_MODE_FLAT;
        auto* x = nir_load_var(&b, input);
        _nir_exclusive_scan_indices op{};
        op.reduction_op = fp ? nir_op_fadd : nir_op_iadd;
        auto* scan = _nir_build_exclusive_scan(&b, x, op);
        b.exact = shape == Exact;
        for (unsigned i = 0; i < 2; ++i) {
            auto* output = nir_variable_create(b.shader, nir_var_shader_out, type, "out");
            output->data.location = FRAG_RESULT_DATA0 + i;
            auto* operand = shape == OtherInput && i ? nir_imm_int(&b, 1) : x;
            auto* sum = fp ? nir_fadd(&b, scan, operand) : nir_iadd(&b, scan, operand);
            nir_store_var(&b, output, sum, 1);
        }
        const bool convert = shape != Exact && shape != OtherInput;
        CHECK_EQ(nir_opt_intrinsics(b.shader), convert);
        nir_opt_dce(b.shader);
        CHECK_EQ(nir_instr_as_intrinsic(scan->parent_instr)->intrinsic,
                 convert ? nir_intrinsic_inclusive_scan : nir_intrinsic_exclusive_scan);
        unsigned stores = 0;
        nir_foreach_block(block, nir_shader_get_entrypoint(b.shader)) {
            nir_foreach_instr(instr, block) {
                if (instr->type != nir_instr_type_intrinsic) continue;
                auto* in = nir_instr_as_intrinsic(instr);
                if (in->intrinsic != nir_intrinsic_store_deref) continue;
                CHECK_EQ(in->src[1].ssa == scan, convert);
                ++stores;
            }
        }
        CHECK_EQ(stores, 2u);
        ralloc_free(b.shader);
    }
    glsl_type_singleton_decref();
}
#endif
