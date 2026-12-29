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
#include "arcturus-engine/cover_nir.hpp"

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

// Build lowered IO directly. Use nonzero locations and an unrelated varying
// so a match cannot depend on names, descriptor order or a fixed slot.
TEST(cover_nir_proves_the_position_and_full_color_store) {
    using arcturus::engine::CoverPosition;
    glsl_type_singleton_init_or_ref();
    const nir_shader_compiler_options options{};
    enum Shape { Attr, Matrix, MixedSlot, BadOffset, Transposed, RepeatLane, ById, ShortStride,
                 OtherId, Branch, DoubleStore, Color, ColorPartial, ColorTwice };
    for (Shape shape : {Attr, Matrix, MixedSlot, BadOffset, Transposed, RepeatLane, ById, ShortStride,
                        OtherId, Branch, DoubleStore, Color, ColorPartial, ColorTwice}) {
        const bool fs = shape == Color || shape == ColorPartial || shape == ColorTwice;
        auto b = nir_builder_init_simple_shader(fs ? MESA_SHADER_FRAGMENT : MESA_SHADER_VERTEX, &options, "probe");
        auto* zero = nir_imm_int(&b, 0);
        auto ubo = [&](unsigned slot, nir_def* offset) {
            _nir_load_ubo_indices u{};
            u.align_mul = 16;
            u.range = ~0u;
            return _nir_build_load_ubo(&b, 4, 32, nir_imm_int(&b, slot), offset, u);
        };
        _nir_store_output_indices out{};
        out.src_type = nir_type_float32;
        out.write_mask = shape == ColorPartial ? 7 : 15;
        nir_def* value;
        if (fs) {
            out.io_semantics.location = FRAG_RESULT_DATA0;
            value = ubo(1, zero);
        } else {
            _nir_load_input_indices in{};
            in.dest_type = nir_type_float32;
            in.io_semantics.location = VERT_ATTRIB_GENERIC0 + 4;
            auto* a = _nir_build_load_input(&b, 4, 32, zero, in);
            value = a;
            out.io_semantics.location = VARYING_SLOT_VAR0;
            _nir_build_store_output(&b, a, zero, out);
            out.io_semantics.location = VARYING_SLOT_POS;
            if (shape == ById || shape == ShortStride || shape == OtherId) {
                auto* id = shape == OtherId ? nir_load_instance_id(&b) : nir_load_vertex_id(&b);
                value = ubo(6, nir_ishl_imm(&b, id, shape == ShortStride ? 3 : 4));
            } else if (shape == Matrix || shape == MixedSlot || shape == BadOffset ||
                       shape == Transposed || shape == RepeatLane) {
                nir_def* cols[4];
                for (unsigned col = 0; col < 4; ++col) {
                    unsigned slot = shape == MixedSlot && col == 3 ? 1 : 7;
                    unsigned off = 96 + col * 16 + (shape == BadOffset && col == 2 ? 16 : 0);
                    cols[col] = ubo(slot, nir_imm_int(&b, off));
                }
                nir_def* rows[4]{};
                for (unsigned r = 0; r < 4; ++r) {
                    for (unsigned c = 0; c < 4; ++c) {
                        auto* x = nir_channel(&b, a, shape == RepeatLane && c == 2 ? 1 : c);
                        auto* y = shape == Transposed ? nir_channel(&b, cols[r], c) : nir_channel(&b, cols[c], r);
                        auto* term = c & 1 ? nir_fmul(&b, y, x) : nir_fmul(&b, x, y);
                        rows[r] = c ? nir_fadd(&b, rows[r], term) : term;
                    }
                }
                value = nir_vec4(&b, rows[0], rows[1], rows[2], rows[3]);
            }
        }
        nir_if* cond = nullptr;
        if (shape == Branch) cond = nir_push_if(&b, nir_ine(&b, nir_load_vertex_id(&b), zero));
        _nir_build_store_output(&b, value, zero, out);
        if (cond) nir_pop_if(&b, cond);
        if (shape == DoubleStore || shape == ColorTwice) _nir_build_store_output(&b, value, zero, out);

        auto* before = nir_shader_as_str(b.shader, b.shader);
        const auto result = arcturus::engine::cover_nir::inspect(b.shader);
        CHECK_EQ(result.kind, shape == Matrix ? CoverPosition::Matrix : shape == Attr ? CoverPosition::Attribute :
                              shape == ById ? CoverPosition::VertexId : CoverPosition::Unknown);
        CHECK_EQ(result.input, shape == Matrix || shape == Attr ? 4 : shape == ById ? 6 : 0);
        CHECK_EQ(result.matrix, shape == Matrix ? 7 : 0);
        CHECK_EQ(result.offset, shape == Matrix ? 96u : 0u);
        CHECK_EQ(result.rgba, shape == Color ? 1 : 0);
        CHECK_EQ(std::strcmp(before, nir_shader_as_str(b.shader, b.shader)), 0);
        ralloc_free(b.shader);
    }
    glsl_type_singleton_decref();
}
#endif
