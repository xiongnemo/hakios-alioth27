// The compiler inside the driver against the compiler outside it: each tools/kernels/*.ll compiled here must be, field
// for field and word for word, the fixture tools/mesa/ir3-dump.patch had Mesa's ir3_compiler write (tests/fixtures/
// *_air.hpp) -- the texture fields included, which hold the core's walk of the NIR (src/compiler.cpp) to the patch's.
// Without Mesa's libraries in the build (no MESA_BUILD) the compiler is a refusal, and that is checked instead.
#include <atomic>
#include <thread>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <vector>

#include "arcturus-engine/compiler.hpp"
#include "arcturus-engine/archive.hpp"
#include "arcturus-engine/patch.hpp"
#include "arcturus-engine/command.hpp"
#include "arcturus-engine/fake_gpu.hpp"
#include "arcturus-engine/gpu.hpp"
#include "fixtures/argbuf_res_air.hpp"
#include "arcturus-engine/arcturus_engine.h"
#include "fixtures/fill_id_air.hpp"
#include "fixtures/tex_copy_air.hpp"
#include "fixtures/tex_fill_air.hpp"
#include "fixtures/tex_size_h_air.hpp"
#include "fixtures/tg_arg_air.hpp"
#include "fixtures/ptr_phi_air.hpp"
#include "fixtures/tex_sample_gid_air.hpp"
#include "fixtures/tex_fill_h_air.hpp"
#include "fixtures/tri_dbuf_fs_bc.hpp"
#include "fixtures/tri_dwrite_fs_bc.hpp"
#include "fixtures/tri_color_fs_air.hpp"
#include "fixtures/tri_attr_vs_bc.hpp"
#include "fixtures/tri_color_fs_bc.hpp"
#include "fixtures/tri_color_vs_air.hpp"
#include "fixtures/tri_flat_fs_air.hpp"
#include "fixtures/tri_cflat_fs_air.hpp"
#include "fixtures/tri_tex_fs_air.hpp"
#include "fixtures/tri_null_fs_air.hpp"
#include "fixtures/tri_mrt_fs_air.hpp"
#include "fixtures/tri_fb_fs_air.hpp"
#include "fixtures/tri_upos_vs_air.hpp"
#include "fixtures/tri_dpos_vs_air.hpp"
#include "fixtures/tri_flat_vs_air.hpp"
#include "arcturus-engine/a6xx.hpp"
#ifdef ARCTURUS_ENGINE_MESA
#include "air_module.h"
#include "nir.h"
#include "nir_builder.h"
#include "nir_air.h"
#include "util/ralloc.h"
#endif
#include "test.hpp"

using namespace arcturus::engine;

namespace {
// the bitcode llvm-as made of tools/kernels/NAME.ll (tools/kernels.mk: out/host/kernels/NAME.bc), when it is there
std::vector<uint8_t> bitcodeOf(const char* name) {
    std::vector<uint8_t> bytes;
    std::string path = std::string("out/host/kernels/") + name + ".bc";
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) return bytes;
    uint8_t buffer[4096];
    size_t n;
    while ((n = fread(buffer, 1, sizeof buffer, f)) > 0) bytes.insert(bytes.end(), buffer, buffer + n);
    fclose(f);
    return bytes;
}

// every field of a Kernel A compiled here against its fixture B, the words included (NAME for the messages)
void compareKernelFields(const char* name, const Kernel& a, const Kernel& b, bool fragment = false) {
    CHECK_EQ(a.numWords, b.numWords);
    CHECK(memcmp(a.words, b.words, 4 * std::min(a.numWords, b.numWords)) == 0);
    CHECK_EQ(a.instrlen, b.instrlen);
    CHECK_EQ(a.constlen, b.constlen);
    CHECK_EQ(a.maxReg, b.maxReg);
    CHECK_EQ(a.maxHalfReg, b.maxHalfReg);
    // (ir3_compiler builds its variant with the options zeroed, IR3_SINGLE_ONLY; a fragment stage here may take waves of
    // 128, and these few registers fit twice)
    CHECK_EQ(a.doubleThreadsize, fragment ? true : b.doubleThreadsize);
    CHECK_EQ(a.mergedRegs, b.mergedRegs);
    CHECK_EQ(a.earlyPreamble, b.earlyPreamble);
    CHECK_EQ(a.branchstackHw, b.branchstackHw);
    CHECK_EQ(a.sharedSize, b.sharedSize);
    CHECK_EQ(a.pvtmemSize, b.pvtmemSize);
    CHECK_EQ(a.pvtmemPerWave, b.pvtmemPerWave);
    for (int i = 0; i < 3; i++) CHECK_EQ(a.localSize[i], b.localSize[i]);
    CHECK_EQ(a.localSizeVariable, b.localSizeVariable);
    CHECK_EQ(a.localIdRegid, b.localIdRegid);
    CHECK_EQ(a.workGroupIdRegid, b.workGroupIdRegid);
    CHECK_EQ(a.numImmediates, b.numImmediates);
    CHECK(memcmp(a.immediates, b.immediates, 4 * std::min(a.numImmediates, b.numImmediates)) == 0);
    CHECK_EQ(a.immediatesOffsetVec4, b.immediatesOffsetVec4);
    CHECK_EQ(a.driverParamsOffsetVec4, b.driverParamsOffsetVec4);
    CHECK_EQ(a.numUbos, b.numUbos);
    CHECK_EQ(a.numSsbos, b.numSsbos);
    CHECK_EQ(a.numIbos, b.numIbos);
    CHECK_EQ(a.numSamp, b.numSamp);
    CHECK_EQ(a.numUboRanges, b.numUboRanges);
    for (uint32_t i = 0; i < a.numUboRanges && i < b.numUboRanges; i++) {
        CHECK_EQ(a.uboRanges[i].block, b.uboRanges[i].block);
        CHECK_EQ(a.uboRanges[i].offsetVec4, b.uboRanges[i].offsetVec4);
        CHECK_EQ(a.uboRanges[i].startDword, b.uboRanges[i].startDword);
        CHECK_EQ(a.uboRanges[i].sizeDwords, b.uboRanges[i].sizeDwords);
    }
    CHECK_EQ(a.constantDataOffset, b.constantDataOffset);
    CHECK_EQ(a.constantDataSize, b.constantDataSize);
    CHECK_EQ(a.constantDataUbo, b.constantDataUbo);
    // the texture fields: the compiler's walk of the NIR against the fixture writer's, slot by slot
    for (uint32_t i = 0; i < kMaxTextureSlots; i++) {
        const KernelTexture& x = a.textures[i];
        const KernelTexture& y = b.textures[i];
        bool same = x.kind == y.kind && x.dim == y.dim && x.isArray == y.isArray && x.element == y.element && x.bits == y.bits &&
                    x.read == y.read && x.write == y.write && x.isNull == y.isNull;
        CHECK(same);
        if (!same) {
            std::fprintf(stderr, "  %s: texture slot %u compiled {%u, %u, %u, %u, %u, %u, %u, %u}, fixture {%u, %u, %u, %u, %u, %u, %u, %u}\n", name, i,
                         x.kind, x.dim, x.isArray, x.element, x.bits, x.read, x.write, x.isNull, y.kind, y.dim, y.isArray, y.element, y.bits, y.read,
                         y.write, y.isNull);
        }
    }
    CHECK_EQ(a.numTextureSlots, b.numTextureSlots);
    CHECK_EQ(a.samplerMask, b.samplerMask);
}

// NAME.ll compiled here against its fixture B: every field of the Kernel, the words, and what the compiler reported
// about the resources; NEEDLE is an instruction the listing must carry. Returns the compiled kernel for more checks.
std::unique_ptr<CompiledKernel> compareWithFixture(const char* name, const Kernel& b, const char* entry, const char* needle) {
    std::vector<uint8_t> bc = bitcodeOf(name);
    // a build with the compiler and no bitcode is a broken build, not a pass
    CHECK(!bc.empty());
    if (bc.empty()) {
        std::printf("       out/host/kernels/%s.bc is missing (make test MESA=1 assembles it)\n", name);
        return nullptr;
    }
    std::string why;
    auto k = compileAir(bc.data(), bc.size(), &why);
    CHECK(k != nullptr);
    if (k == nullptr) {
        std::printf("       %s: %s\n", name, why.c_str());
        return nullptr;
    }
    const Kernel& a = k->kernel;
    compareKernelFields(name, a, b);
    // the resources the front end reported (what was declared) against what the fixture says the code does with them:
    // a declared texture is the slot's sampled kind, a declared image its image kind, a declared sampler a bit of the mask
    for (const Resource& r : k->resources) {
        if (r.kind == Resource::kTexture || r.kind == Resource::kImage) {
            CHECK(r.index < kMaxTextureSlots);
            if (r.index >= kMaxTextureSlots) continue;
            const KernelTexture& t = b.textures[r.index];
            CHECK_EQ(t.kind, r.kind == Resource::kTexture ? kTexSampled : kTexImage);
            CHECK_EQ(r.textureDim, t.dim);
            CHECK_EQ(r.textureArray, t.isArray);
            CHECK_EQ(r.element, t.element);
            CHECK(!r.nullTexture);
            CHECK(!r.typeName.empty());
        } else if (r.kind == Resource::kSampler) {
            CHECK((b.samplerMask >> r.index) & 1);
            CHECK(!r.inlineSampler);
        }
    }
    CHECK(k->name == entry);
    CHECK(k->listing.find(needle) != std::string::npos);
    return k;
}
}  // namespace

TEST(compiler_without_mesa_refuses_by_name_and_with_it_matches_the_fixture) {
    std::vector<uint8_t> bc = bitcodeOf("fill_id");
    std::string why;
    if (!hasCompiler()) {
        auto k = compileAir(bc.data(), bc.size(), &why);
        CHECK(k == nullptr);
        CHECK(why.find("MESA_BUILD") != std::string::npos);
        std::printf("       (no compiler in this build: the fixture comparison did not run)\n");
        return;
    }
    compareWithFixture("fill_id", kernels::fill_id_air, "fill_id", "stib");
    // and a module that is not a kernel is refused by name, not compiled into something else
    uint8_t garbage[16] = {'B', 'C', 0xc0, 0xde, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(compileAir(garbage, sizeof garbage, &why) == nullptr);
    CHECK(why.find("refused") != std::string::npos);
}

// A size query is a tex too (txs), its result an integer whatever the texture holds: the texture's class comes from the
// sample, not from the query that follows it in tex_size_h -- else a half texture is called int and the kernel refused
// for a disagreement with its own declaration (mediaserverd's splitFg_rgba, which samples a texture and asks its size)
TEST(a_size_query_after_a_sample_leaves_the_texture_its_class) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: the query typing did not run)\n");
        return;
    }
    auto k = compareWithFixture("tex_size_h", kernels::tex_size_h_air, "tex_size_h", "getsize");
    if (k) {
        CHECK_EQ(k->kernel.textures[0].element, uint8_t(kElemFloat));
        CHECK_EQ(k->kernel.textures[0].kind, uint8_t(kTexSampled));
    }
}

// A [[threadgroup(0)]] argument starts past the kernel's static threadgroup arrays: tg_arg's s[64] is 256 bytes from 0,
// so the argument is at 256 and the dispatch is given 256 + the encoder's length. At 0 (as it was) the two alias.
TEST(a_threadgroup_argument_starts_past_the_static_arrays) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: the threadgroup layout did not run)\n");
        return;
    }
    auto k = compareWithFixture("tg_arg", kernels::tg_arg_air, "tg_arg", "l[r1.z+256]");
    if (k) {
        CHECK(k->hasThreadgroupArg);
        CHECK_EQ(k->threadgroupArgBase, 256u);
        CHECK_EQ(k->kernel.sharedSize, 256u);
    }
    // the twin: a kernel with no threadgroup argument says so, and keeps its base at 0
    auto fill = compareWithFixture("tex_fill", kernels::tex_fill_air, "tex_fill", "stib");
    if (fill) CHECK(!fill->hasThreadgroupArg);
}

TEST(read_only_pulling_uses_the_ir3_buffer_slot_only_on_request) {
    if (!hasCompiler() || ARCTURUS_ENGINE_CHIP != 650) return;
    const auto bc = bitcodeOf("tri_dpos_vs");
    std::string why;
    const bool save = compilerSetIsamSsbo(false);
    const uint32_t normal = stageCacheGen();
    const auto a = compileStage(bc.data(), bc.size(), &why);
    CHECK(a && a->listing.find("ldib") != std::string::npos);
    compilerSetIsamSsbo(true);
    CHECK(stageCacheGen() != normal);
    const auto b = compileStage(bc.data(), bc.size(), &why);
    CHECK(b && b->listing.find("isam") != std::string::npos && b->listing.find("ldib") == std::string::npos);
    if (b) {
        CHECK_EQ(b->stage.k.isamBuffer[0], 1u);
        CHECK_EQ(b->stage.k.numTextureSlots, 1u);
        CHECK_EQ(b->stage.k.numSsbos, 1u);
    } else std::printf("ISAM: %s\n", why.c_str());
    const auto rw = bitcodeOf("ptr_phi");
    auto k = compileAir(rw.data(), rw.size(), &why);
    CHECK(k && k->listing.find("ldib") != std::string::npos && !k->kernel.numTextureSlots);
    compilerSetIsamSsbo(save);
}

// Pointer phis into one buffer at run-time offsets (a branch's two GEPs, a pointer stepped round a loop) translate:
// the front end carries the offset in a register; it refused both before (tools/air/chosencheck.sh holds the twins
// that are still refused: two buffers, and a loop whose back edge swaps the buffer)
TEST(a_pointer_phi_into_one_buffer_compiles) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: the pointer phis did not run)\n");
        return;
    }
    auto k = compareWithFixture("ptr_phi", kernels::ptr_phi_air, "ptr_phi", "ldib");
    if (k) CHECK_EQ(k->kernel.numSsbos, 2u);
}

#ifdef ARCTURUS_ENGINE_MESA
// ptr_phi's back edge comes from the header itself. A separate latch is not yet known
// live at the header. Check the actual load offset and the recurrence after register
// lowering, before ir3 can unroll the loop. A frozen pointer was still compilable.
TEST(a_pointer_phi_advances_over_a_separate_loop_latch) {
    const auto bc = bitcodeOf("ptr_latch");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    auto k = compileAir(bc.data(), bc.size(), &why);
    CHECK(k != nullptr);
    if (!k) {
        std::printf("       %s\n", why.c_str());
        return;
    }
    nir_shader_compiler_options compiler{};
    air_to_nir_options options{};
    air_shader_info info{};
    const char* error = nullptr;
    glsl_type_singleton_init_or_ref();
    void* mem = ralloc_context(nullptr);
    nir_shader* shader = air_to_nir(mem, bc.data(), bc.size(), nullptr, &options, &compiler, &info, &error);
    CHECK(shader != nullptr);
    unsigned loads = 0, initial = 0, steps = 0;
    if (shader) {
        nir_lower_reg_intrinsics_to_ssa(shader);
        nir_opt_constant_folding(shader);
        nir_foreach_block(block, nir_shader_get_entrypoint(shader)) {
            nir_foreach_instr(instr, block) {
                if (instr->type != nir_instr_type_intrinsic) continue;
                const auto* in = nir_instr_as_intrinsic(instr);
                if (in->intrinsic != nir_intrinsic_load_ssbo) continue;
                ++loads;
                nir_def* offset = in->src[1].ssa;
                if (offset->parent_instr->type != nir_instr_type_phi) continue;
                nir_foreach_phi_src(src, nir_instr_as_phi(offset->parent_instr)) {
                    if (nir_src_is_const(src->src) && nir_src_as_uint(src->src) == 0) ++initial;
                    if (src->src.ssa->parent_instr->type != nir_instr_type_alu) continue;
                    const auto* add = nir_instr_as_alu(src->src.ssa->parent_instr);
                    if (add->op == nir_op_iadd && add->src[0].src.ssa == offset &&
                        nir_src_is_const(add->src[1].src) && nir_src_as_uint(add->src[1].src) == 32) ++steps;
                }
            }
        }
    }
    ralloc_free(mem);
    glsl_type_singleton_decref();
    CHECK_EQ(loads, 1u);
    CHECK_EQ(initial, 1u);
    CHECK_EQ(steps, 1u);
}
#endif

// The three texture kernels: the fixture writer's walk of the NIR (tools/mesa/ir3-dump.patch) and the core's
// (src/compiler.cpp) must name the same slots, dimensions, element classes, widths and samplers, or the dispatch
// would bind a kernel compiled on the phone otherwise than the one the fixture describes
TEST(compiler_matches_the_texture_fixtures) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: the texture fixture comparison did not run)\n");
        return;
    }
    auto fill = compareWithFixture("tex_fill", kernels::tex_fill_air, "tex_fill", "stib.b.typed.2d.u32.4");
    if (fill) {
        // the image is the one resource with a texture kind; c is a constant buffer
        unsigned images = 0, textures = 0, samplers = 0;
        for (const Resource& r : fill->resources) {
            images += r.kind == Resource::kImage;
            textures += r.kind == Resource::kTexture;
            samplers += r.kind == Resource::kSampler;
        }
        CHECK_EQ(images, 1u);
        CHECK_EQ(textures, 0u);
        CHECK_EQ(samplers, 0u);
    }
    auto copy = compareWithFixture("tex_copy", kernels::tex_copy_air, "tex_copy", "isaml");
    if (copy) {
        bool inAt1 = false, outAt0 = false;
        for (const Resource& r : copy->resources) {
            inAt1 = inAt1 || (r.kind == Resource::kTexture && r.index == 1 && r.read && !r.write);
            outAt0 = outAt0 || (r.kind == Resource::kImage && r.index == 0 && r.write);
        }
        CHECK(inAt1);
        CHECK(outAt0);
        CHECK(copy->listing.find("t#1") != std::string::npos);
    }
    auto sample = compareWithFixture("tex_sample_gid", kernels::tex_sample_gid_air, "tex_sample_gid", "saml");
    if (sample) {
        bool samplerAt0 = false;
        for (const Resource& r : sample->resources) samplerAt0 = samplerAt0 || (r.kind == Resource::kSampler && r.index == 0);
        CHECK(samplerAt0);
        CHECK(sample->listing.find("s#0, t#0") != std::string::npos);
    }
    // the half image: the store typed by its VALUE (f16), the slot's class float as declared, 16-bit values
    auto half = compareWithFixture("tex_fill_h", kernels::tex_fill_h_air, "tex_fill_h", "stib.b.typed.2d.f16.4");
    if (half) {
        CHECK_EQ(half->kernel.textures[0].element, uint8_t(kElemFloat));
        CHECK_EQ(half->kernel.textures[0].bits, 16u);
        bool declared = false;
        for (const Resource& r : half->resources) declared = declared || (r.kind == Resource::kImage && r.typeName == "texture2d<half, write>");
        CHECK(declared);
    }
}

// What Apple declared and what the instructions do must name the same class: until 29 October the front end typed
// every texture write by the call's void return type, so a texture2d<half, write> stored u16 and the dispatch refused
// RGBA16Float for it. The compiler refuses such a kernel now, naming both; here the disagreement is made on purpose by
// rewriting the declaration in the module's own bytes (the type name is a plain string in the bitcode's string table).
TEST(compiler_refuses_a_declaration_that_disagrees_with_the_instructions) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> bc = bitcodeOf("tex_fill_h");
    CHECK(!bc.empty());
    const std::string from = "texture2d<half, write>", to = "texture2d<uint, write>";
    auto it = std::search(bc.begin(), bc.end(), from.begin(), from.end());
    CHECK(it != bc.end());   // the declaration must be there as bytes, or this test checks nothing
    if (it == bc.end()) return;
    std::copy(to.begin(), to.end(), it);
    std::string why;
    auto k = compileAir(bc.data(), bc.size(), &why);
    CHECK(k == nullptr);
    CHECK(why.find("declares texture 0 as texture2d<uint, write> but its instructions move float values") != std::string::npos);
    if (k != nullptr || why.find("declares texture 0") == std::string::npos) std::printf("       %s\n", why.c_str());
}

// --- the texture kernels a second way: the NIR walk's numbers as the listings predict them, with no fixture in between ---
namespace {
std::unique_ptr<CompiledKernel> compiled(const char* name) {
    std::vector<uint8_t> bc = bitcodeOf(name);
    CHECK(!bc.empty());
    std::string why;
    auto k = compileAir(bc.data(), bc.size(), &why);
    if (k == nullptr) std::printf("       %s: %s\n", name, why.c_str());
    return k;
}

const Resource* resourceAt(const CompiledKernel& k, Resource::Kind kind, uint32_t index) {
    for (const Resource& r : k.resources) {
        if (r.kind == kind && r.index == index) return &r;
    }
    return nullptr;
}
}  // namespace

TEST(compiler_reads_and_writes_cube_faces_as_images) {
    if (!hasCompiler()) return;
    auto k = compiled("tex_cube_copy");
    CHECK(k != nullptr);
    if (!k) return;
    CHECK_EQ(k->kernel.numTextureSlots, 0u);
    CHECK(resourceAt(*k, Resource::kImage, 0));
    CHECK(resourceAt(*k, Resource::kImage, 1));
    for (unsigned i = 0; i < 2; i++) {
        const auto& t = k->kernel.textures[i];
        CHECK(t.kind == kTexImage && t.dim == kTexDimCube && !t.isArray);
        CHECK(t.element == kElemFloat && t.bits == 32);
        CHECK(t.write == (i == 0) && t.read == (i == 1));
    }
}

TEST(compiler_keeps_an_unsigned_texture_for_a_floating_lod_query) {
    if (!hasCompiler()) return;
    auto bc = bitcodeOf("uint_lod_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    auto fs = compileStage(bc.data(), bc.size(), &why);
    CHECK(fs != nullptr);
    if (!fs) {
        std::printf("       uint_lod_fs: %s\n", why.c_str());
        return;
    }
    CHECK_EQ(fs->stage.k.numTextureSlots, 1u);
    CHECK_EQ(fs->stage.k.textures[0].element, uint8_t(kElemUint));
}

// A path renderer can read three attachments after four ordinary texture bindings.
// Deliberately declare them 0, 2, 1, so assigning the saved colours by slot order would swap
// a half4 and a float2. The render packet tests cover the translation from slots to pitches.
TEST(compiler_mixed_fetch_preserves_input_slots_and_output_precision) {
    if (!hasCompiler()) return;
    auto bc = bitcodeOf("arc_fetch_probe");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    auto fs = compileStage(bc.data(), bc.size(), &why);
    CHECK(fs != nullptr);
    if (!fs) {
        std::printf("       arc_fetch_probe: %s\n", why.c_str());
        return;
    }
    const Stage& stage = fs->stage;
    CHECK(stage.fbRead);
    CHECK_EQ(stage.numColorOutputs, 3u);
    CHECK_EQ(stage.k.numTextureSlots, 7u);
    const uint8_t targets[] = {0, 0, 0, 0, 1, 3, 2};  // 0 marks an ordinary texture
    for (unsigned i = 0; i < 7; ++i) {
        const auto& t = stage.k.textures[i];
        CHECK(t.kind == kTexSampled && t.dim == kTexDim2D && !t.isArray);
        CHECK_EQ(t.fbTarget, targets[i]);
    }
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(stage.colorRegid[i] != a6xx::kRegidNone);
        CHECK_EQ(stage.colorHalf[i], i != 1);
    }
}

TEST(compiler_reads_the_image_only_kernel_off_the_nir) {
    if (!hasCompiler()) return;
    auto k = compiled("tex_fill");
    CHECK(k != nullptr);
    if (k == nullptr) return;
    const Kernel& a = k->kernel;
    CHECK(k->name == "tex_fill");
    CHECK_EQ(a.textures[0].kind, uint8_t(kTexImage));
    CHECK_EQ(a.textures[0].dim, uint8_t(kTexDim2D));
    CHECK_EQ(a.textures[0].isArray, 0u);
    CHECK_EQ(a.textures[0].element, uint8_t(kElemUint));
    CHECK_EQ(a.textures[0].bits, 32u);
    CHECK_EQ(a.textures[0].read, 0u);
    CHECK_EQ(a.textures[0].write, 1u);
    for (uint32_t i = 1; i < kMaxTextureSlots; i++) CHECK_EQ(a.textures[i].kind, uint8_t(kTexNone));
    CHECK_EQ(a.numTextureSlots, 0u);   // no sampled texture: no texture state at all, as Gallium builds none
    CHECK_EQ(a.samplerMask, 0u);
    CHECK_EQ(a.numSsbos, 0u);
    CHECK_EQ(a.numIbos, 1u);           // the image at IBO slot numSsbos + 0 = 0
    CHECK_EQ(a.numSamp, 1u);           // 0 textures + 1 image
    CHECK_EQ(a.numUbos, 0u);           // c is pushed
    CHECK_EQ(a.numUboRanges, 1u);
    CHECK(k->listing.find("stib.b.typed.2d.u32.4") != std::string::npos);
    // the resources carry the same shape, and Apple's declaration beside it
    const Resource* img = resourceAt(*k, Resource::kImage, 0);
    CHECK(img != nullptr);
    if (img != nullptr) {
        CHECK_EQ(img->textureDim, uint8_t(kTexDim2D));
        CHECK_EQ(img->textureArray, 0u);
        CHECK_EQ(img->element, uint8_t(kElemUint));
        CHECK(img->write && !img->read);
        CHECK(!img->nullTexture && !img->inlineSampler);
        CHECK(img->typeName == "texture2d<uint, write>");
    }
    CHECK(resourceAt(*k, Resource::kConstantBuffer, 0) != nullptr);
    CHECK_EQ(k->resources.size(), size_t(2));
}

TEST(compiler_reads_the_copy_kernel_off_the_nir) {
    if (!hasCompiler()) return;
    auto k = compiled("tex_copy");
    CHECK(k != nullptr);
    if (k == nullptr) return;
    const Kernel& a = k->kernel;
    // in [[texture(1)]] is sampled (isaml through the texture table), out [[texture(0)]] is an image (stib through IBO 0)
    CHECK_EQ(a.textures[1].kind, uint8_t(kTexSampled));
    CHECK_EQ(a.textures[1].dim, uint8_t(kTexDim2D));
    CHECK_EQ(a.textures[1].element, uint8_t(kElemUint));
    CHECK_EQ(a.textures[1].bits, 0u);
    CHECK_EQ(a.textures[1].read, 1u);
    CHECK_EQ(a.textures[1].write, 0u);
    CHECK_EQ(a.textures[0].kind, uint8_t(kTexImage));
    CHECK_EQ(a.textures[0].element, uint8_t(kElemUint));
    CHECK_EQ(a.textures[0].bits, 32u);
    CHECK_EQ(a.textures[0].write, 1u);
    CHECK_EQ(a.textures[0].read, 0u);
    CHECK_EQ(a.numTextureSlots, 2u);   // highest sampled index + 1: slot 0 of the texture table is a zero dummy
    CHECK_EQ(a.samplerMask, 0u);       // a txf names s#0 but reads no sampler: the dispatch still loads one zero TEX_SAMP
    CHECK_EQ(a.numSsbos, 0u);
    CHECK_EQ(a.numIbos, 1u);
    CHECK_EQ(a.numSamp, 3u);           // textures_used's last bit (2) + 1 image
    CHECK_EQ(a.numUbos, 0u);
    CHECK(k->listing.find("isaml") != std::string::npos);
    CHECK(k->listing.find("s#0, t#1") != std::string::npos);
    CHECK(k->listing.find("stib.b.typed.2d.u32.4.imm") != std::string::npos);
    const Resource* in = resourceAt(*k, Resource::kTexture, 1);
    const Resource* out = resourceAt(*k, Resource::kImage, 0);
    CHECK(in != nullptr && out != nullptr);
    if (in != nullptr && out != nullptr) {
        CHECK_EQ(in->textureDim, uint8_t(kTexDim2D));
        CHECK_EQ(in->element, uint8_t(kElemUint));
        CHECK(in->read && !in->write);
        CHECK(in->typeName == "texture2d<uint, read>");
        CHECK_EQ(out->textureDim, uint8_t(kTexDim2D));
        CHECK_EQ(out->element, uint8_t(kElemUint));
        CHECK(out->typeName == "texture2d<uint, write>");
    }
}

TEST(compiler_reads_the_sampling_kernel_off_the_nir) {
    if (!hasCompiler()) return;
    auto k = compiled("tex_sample_gid");
    CHECK(k != nullptr);
    if (k == nullptr) return;
    const Kernel& a = k->kernel;
    CHECK_EQ(a.textures[0].kind, uint8_t(kTexSampled));
    CHECK_EQ(a.textures[0].dim, uint8_t(kTexDim2D));
    CHECK_EQ(a.textures[0].isArray, 0u);
    CHECK_EQ(a.textures[0].element, uint8_t(kElemFloat));
    CHECK_EQ(a.textures[0].read, 1u);
    CHECK_EQ(a.textures[0].write, 0u);
    for (uint32_t i = 1; i < kMaxTextureSlots; i++) CHECK_EQ(a.textures[i].kind, uint8_t(kTexNone));
    CHECK_EQ(a.samplerMask, 1u);       // saml s#0
    CHECK_EQ(a.numTextureSlots, 1u);
    CHECK_EQ(a.numSsbos, 1u);          // out [[buffer(0)]]
    CHECK_EQ(a.numIbos, 1u);
    CHECK_EQ(a.numSamp, 1u);
    CHECK_EQ(a.numUbos, 0u);
    CHECK(k->listing.find("saml") != std::string::npos);
    CHECK(k->listing.find("s#0, t#0") != std::string::npos);
    const Resource* tex = resourceAt(*k, Resource::kTexture, 0);
    const Resource* samp = resourceAt(*k, Resource::kSampler, 0);
    const Resource* buf = resourceAt(*k, Resource::kDeviceBuffer, 0);
    CHECK(tex != nullptr && samp != nullptr && buf != nullptr);
    if (tex != nullptr && samp != nullptr) {
        CHECK_EQ(tex->textureDim, uint8_t(kTexDim2D));
        CHECK_EQ(tex->element, uint8_t(kElemFloat));
        CHECK(tex->typeName == "texture2d<float, sample>");
        CHECK(!samp->inlineSampler);
        CHECK(samp->typeName == "sampler");
        CHECK_EQ(samp->textureDim, uint8_t(kTexDimNone));
    }
    CHECK_EQ(k->resources.size(), size_t(3));
}

// --- the vertex and fragment stages ----------------------------------------------------------------------------------------
namespace {
// NAME.ll compiled here as a Stage against its fixture B (tools/mesa/ir3-dump.patch's emit_stage_fields): the Kernel part
// field for field as above, then every field of render.hpp's Stage. Returns the compiled stage, shared, for the link tests.
std::shared_ptr<CompiledStage> compareStageWithFixture(const char* name, const Stage& b, const char* entry, const char* needle) {
    std::vector<uint8_t> bc = bitcodeOf(name);
    CHECK(!bc.empty());
    if (bc.empty()) {
        std::printf("       out/host/kernels/%s.bc is missing (make test MESA=1 assembles it)\n", name);
        return nullptr;
    }
    std::string why;
    std::shared_ptr<CompiledStage> s = compileStage(bc.data(), bc.size(), &why);
    CHECK(s != nullptr);
    if (s == nullptr) {
        std::printf("       %s: %s\n", name, why.c_str());
        return nullptr;
    }
    const Stage& a = s->stage;
    compareKernelFields(name, a.k, b.k, b.kind == kStageFragment);
    CHECK_EQ(a.kind, b.kind);
    CHECK_EQ(a.numInputs, b.numInputs);
    for (uint32_t i = 0; i < kMaxStageInputs; i++) {
        const StageInput& x = a.inputs[i];
        const StageInput& y = b.inputs[i];
        bool same = x.slot == y.slot && x.regid == y.regid && x.compmask == y.compmask && x.inloc == y.inloc && x.sysval == y.sysval && x.bary == y.bary &&
                    x.flat == y.flat && x.half == y.half;
        CHECK(same);
        if (!same) {
            std::fprintf(stderr, "  %s: input %u compiled {%u, 0x%02x, 0x%x, %u, %u, %u, %u, %u}, fixture {%u, 0x%02x, 0x%x, %u, %u, %u, %u, %u}\n", name, i,
                         x.slot, x.regid, x.compmask, x.inloc, x.sysval, x.bary, x.flat, x.half, y.slot, y.regid, y.compmask, y.inloc, y.sysval, y.bary,
                         y.flat, y.half);
        }
    }
    CHECK_EQ(a.numOutputs, b.numOutputs);
    for (uint32_t i = 0; i < kMaxStageOutputs; i++) {
        const StageOutput& x = a.outputs[i];
        const StageOutput& y = b.outputs[i];
        bool same = x.slot == y.slot && x.regid == y.regid && x.half == y.half && x.pad == y.pad;
        CHECK(same);
        if (!same) {
            std::fprintf(stderr, "  %s: output %u compiled {%u, 0x%02x, %u, %u}, fixture {%u, 0x%02x, %u, %u}\n", name, i, x.slot, x.regid, x.half, x.pad,
                         y.slot, y.regid, y.half, y.pad);
        }
    }
    CHECK_EQ(a.numAttributes, b.numAttributes);
    CHECK_EQ(a.vertexIdRegid, b.vertexIdRegid);
    CHECK_EQ(a.instanceIdRegid, b.instanceIdRegid);
    CHECK_EQ(a.positionRegid, b.positionRegid);
    CHECK_EQ(a.pointSizeRegid, b.pointSizeRegid);
    CHECK_EQ(a.clipMask, b.clipMask);
    CHECK_EQ(a.cullMask, b.cullMask);
    CHECK_EQ(a.writesLayer, b.writesLayer);
    CHECK_EQ(a.writesViewport, b.writesViewport);
    CHECK_EQ(a.totalIn, b.totalIn);
    CHECK_EQ(a.fragCoordRegid, b.fragCoordRegid);
    CHECK_EQ(a.fragcoordCompmask, b.fragcoordCompmask);
    for (uint32_t i = 0; i < kIjCount; i++) CHECK_EQ(a.ijRegid[i], b.ijRegid[i]);
    CHECK_EQ(a.faceRegid, b.faceRegid);
    CHECK_EQ(a.sampleIdRegid, b.sampleIdRegid);
    CHECK_EQ(a.sampleMaskInRegid, b.sampleMaskInRegid);
    for (uint32_t i = 0; i < kMaxColorOutputs; i++) {
        CHECK_EQ(a.colorRegid[i], b.colorRegid[i]);
        CHECK_EQ(a.colorHalf[i], b.colorHalf[i]);
    }
    CHECK_EQ(a.numColorOutputs, b.numColorOutputs);
    CHECK_EQ(a.depthRegid, b.depthRegid);
    CHECK_EQ(a.sampleMaskRegid, b.sampleMaskRegid);
    CHECK_EQ(a.stencilRefRegid, b.stencilRefRegid);
    CHECK_EQ(a.writesPos, b.writesPos);
    CHECK_EQ(a.writesSmask, b.writesSmask);
    CHECK_EQ(a.writesStencilref, b.writesStencilref);
    CHECK_EQ(a.dualSrcBlend, b.dualSrcBlend);
    CHECK_EQ(a.hasKill, b.hasKill);
    CHECK_EQ(a.perSamp, b.perSamp);
    CHECK_EQ(a.readsPrimid, b.readsPrimid);
    CHECK_EQ(a.fbRead, b.fbRead);
    CHECK_EQ(a.needPixlod, b.needPixlod);
    CHECK_EQ(a.needFullQuad, b.needFullQuad);
    CHECK_EQ(a.numSamplerPrefetch, b.numSamplerPrefetch);
    for (uint32_t i = 0; i < kMaxSamplerPrefetch; i++) {
        const SamplerPrefetch& x = a.prefetch[i];
        const SamplerPrefetch& y = b.prefetch[i];
        bool same = x.src == y.src && x.sampId == y.sampId && x.texId == y.texId && x.dst == y.dst && x.wrmask == y.wrmask && x.half == y.half &&
                    x.cmd == y.cmd && x.bindless == y.bindless;
        CHECK(same);
        if (!same) {
            std::fprintf(stderr, "  %s: prefetch %u compiled {0x%02x, %u, %u, 0x%02x, 0x%x, %u, %u, %u}, fixture {0x%02x, %u, %u, 0x%02x, 0x%x, %u, %u, %u}\n", name, i,
                         x.src, x.sampId, x.texId, x.dst, x.wrmask, x.half, x.cmd, x.bindless, y.src, y.sampId, y.texId, y.dst, y.wrmask, y.half, y.cmd, y.bindless);
        }
    }
    CHECK_EQ(a.prefetchEndOfQuad, b.prefetchEndOfQuad);
    // the pads a fixture writes as zeros
    for (uint32_t i = 0; i < 3; i++) CHECK_EQ(a.pad0[i], 0u);
    for (uint32_t i = 0; i < 3; i++) CHECK_EQ(a.pad1[i], 0u);
    for (uint32_t i = 0; i < 2; i++) CHECK_EQ(a.pad2[i], 0u);
    for (uint32_t i = 0; i < 3; i++) CHECK_EQ(a.pad3[i], 0u);
    CHECK(s->name == entry);
    CHECK(s->listing.find(needle) != std::string::npos);
    if (s->listing.find(needle) == std::string::npos) std::printf("       %s: no \"%s\" in the listing\n", name, needle);
    return s;
}

// a copy of a compiled stage to mutate, its Kernel's pointers re-aimed at the copy's own vectors
std::shared_ptr<CompiledStage> copyOf(const std::shared_ptr<CompiledStage>& s) {
    auto c = std::make_shared<CompiledStage>(*s);
    c->stage.k.words = c->words.data();
    c->stage.k.immediates = c->immediates.empty() ? nullptr : c->immediates.data();
    c->stage.k.name = c->name.c_str();
    return c;
}

void expectRefusal(const std::string& got, const char* want) {
    CHECK(got == want);
    if (got != want) std::fprintf(stderr, "  got      \"%s\"\n  expected \"%s\"\n", got.c_str(), want);
}

// the four stages compiled once for the tests below (each test re-checks it has them)
std::shared_ptr<CompiledStage>& stage(const char* name) {
    static std::shared_ptr<CompiledStage> flatVs, flatFs, colorVs, colorFs;
    if (!std::strcmp(name, "tri_flat_vs")) return flatVs;
    if (!std::strcmp(name, "tri_flat_fs")) return flatFs;
    if (!std::strcmp(name, "tri_color_vs")) return colorVs;
    return colorFs;
}

bool stagesCompiled() {
    bool all = true;
    for (const char* name : {"tri_flat_vs", "tri_flat_fs", "tri_color_vs", "tri_color_fs"}) {
        if (stage(name) == nullptr) {
            std::vector<uint8_t> bc = bitcodeOf(name);
            std::string why;
            if (!bc.empty()) stage(name) = compileStage(bc.data(), bc.size(), &why);
            if (stage(name) == nullptr) std::printf("       %s: %s\n", name, bc.empty() ? "no bitcode" : why.c_str());
        }
        all = all && stage(name) != nullptr;
    }
    CHECK(all);
    return all;
}
}  // namespace

// One raw depth read and all sixteen compare/filter pairs survive AIR -> NIR
// -> ir3. The Never sampler has the same state for both uses. In that case
// the difference between the raw depth and false is the shadow instruction.
TEST(compiler_depth_compare_instructions_and_constexpr_samplers) {
    if (!hasCompiler()) return;
    const auto bc = bitcodeOf("tri_cshadow_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    const bool saved = compilerSetApple3(false);
    for (const bool trial : {false, true}) {
        compilerSetApple3(trial);
        std::string why;
        auto s = compileStage(bc.data(), bc.size(), &why);
        CHECK(s != nullptr);
        if (!s) {
            std::printf("       tri_cshadow_fs: %s\n", why.c_str());
            continue;
        }
        CHECK_EQ(s->inlineSamplers.size(), size_t(16));
        CHECK_EQ(s->stage.k.samplerMask, 0xffffu);
        for (const auto& entry : s->inlineSamplers) {
            const auto slot = entry.first;
            CHECK(slot < 16);
            SamplerDesc d;
            d.compareFunction = slot % 8;
            d.minFilter = d.magFilter = slot / 8;
            d.lodMaxClamp = 65504.0f;
            Sampler want;
            CHECK(makeSampler(d, &want, &why));
            CHECK(memcmp(entry.second.words, want.words, 16) == 0);
        }
        unsigned shadow = 0, raw = 0;
        for (size_t start = 0, end; start < s->listing.size(); start = end + 1) {
            end = s->listing.find('\n', start);
            const auto line = s->listing.substr(start, end - start);
            if (line.find("sam.s ") != std::string::npos) ++shadow;
            if (line.find("sam ") != std::string::npos && line.find("s#0, t#0") != std::string::npos) ++raw;
            if (end == std::string::npos) break;
        }
        CHECK_EQ(shadow, 16u);
        CHECK_EQ(raw, 1u);
        if (shadow != 16 || raw != 1) std::printf("%s\n", s->listing.c_str());
    }
    compilerSetApple3(saved);
}

TEST(compiler_depth_gather_compare_returns_four_lanes) {
    if (!hasCompiler()) return;
    const auto bc = bitcodeOf("tri_gather_shadow_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    const bool saved = compilerSetApple3(false);
    std::string why;
    CHECK(!compileStage(bc.data(), bc.size(), &why));
    CHECK(why.find("gather_compare") != std::string::npos);
    compilerSetApple3(true);
    auto s = compileStage(bc.data(), bc.size(), &why);
    CHECK(s != nullptr);
    if (!s) {
        std::printf("       tri_gather_shadow_fs: %s\n", why.c_str());
    } else {
        CHECK_EQ(s->stage.k.samplerMask, 1u);
        // Ordinary 2D, 2D array with an offset, cube, cube array. All four
        // compare results must reach the target even for a one-channel depth map.
        const char* ops[] = {"gather4r.s ", "gather4r.a.o.s ", "gather4r.3d.s ", "gather4r.3d.a.s "};
        for (unsigned i = 0; i < 4; ++i) {
            const size_t at = s->listing.find(std::string(ops[i]) + "(f32)(xyzw)");
            CHECK(at != std::string::npos);
            if (at == std::string::npos) continue;
            const auto op = s->listing.substr(at, s->listing.find('\n', at) - at);
            CHECK(op.find("s#0, t#" + std::to_string(i)) != std::string::npos);
        }
    }
    compilerSetApple3(saved);
}

// The four render stages compiled in-process against the fixtures the patched ir3_compiler wrote: the same words, the
// same tables, the same regids -- the fixture writer and compileStage run the same passes in the same order (turnip's)
TEST(compiler_matches_the_stage_fixtures) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: the stage fixture comparison did not run)\n");
        return;
    }
    auto flatVs = compareStageWithFixture("tri_flat_vs", kernels::tri_flat_vs_air, "tri_flat_vs", "sel.b32");
    auto flatFs = compareStageWithFixture("tri_flat_fs", kernels::tri_flat_fs_air, "tri_flat_fs", "mov.u32u32 r0.x, 0x3e008081");
    auto colorVs = compareStageWithFixture("tri_color_vs", kernels::tri_color_vs_air, "tri_color_vs", "sel.b32");
    auto colorFs = compareStageWithFixture("tri_color_fs", kernels::tri_color_fs_air, "tri_color_fs", "bary.f");
    // the constant-buffer fragment stage: its pushed range compiled here as the fixture writer wrote it (block 0, 16 dwords at c0)
    auto cflatFs = compareStageWithFixture("tri_cflat_fs", kernels::tri_cflat_fs_air, "tri_cflat_fs", "mov.u32u32 r0.x, c0.x");
    if (cflatFs) {
        CHECK_EQ(cflatFs->stage.k.numUboRanges, 1u);
        CHECK_EQ(cflatFs->stage.k.uboRanges[0].block, 0u);
        CHECK_EQ(cflatFs->stage.k.uboRanges[0].sizeDwords, 16u);
        CHECK_EQ(cflatFs->stage.k.numUbos, 0u);
    }
    // the sampling fragment stage: one texture, one sampler, and the sample made a prefetch (into r0.z, all four
    // components, TEX_PREFETCH_SAM) -- the shape tri_tex_fs.ll was written to produce
    // a constexpr sampler: compiled into the stage's own sampler at the index the front end gave it (0, past the API's
    // none), its words those makeSampler gives Metal's repeat/repeat/clamp-to-edge, nearest, lod [0, 65504]
    {
        std::vector<uint8_t> bc = bitcodeOf("tri_ctex_fs");
        std::string why;
        auto s = bc.empty() ? nullptr : compileStage(bc.data(), bc.size(), &why);
        CHECK(s != nullptr);
        if (s == nullptr) std::printf("       tri_ctex_fs: %s\n", why.c_str());
        if (s != nullptr) {
            CHECK_EQ(s->inlineSamplers.size(), size_t(1));
            SamplerDesc d;
            d.sAddress = 2;
            d.tAddress = 2;
            d.rAddress = 0;
            d.lodMaxClamp = 65504.0f;
            Sampler want;
            CHECK(makeSampler(d, &want, &why));
            if (!s->inlineSamplers.empty()) {
                CHECK_EQ(s->inlineSamplers[0].first, 0u);
                CHECK(memcmp(s->inlineSamplers[0].second.words, want.words, 16) == 0);
            }
            CHECK_EQ(s->stage.k.samplerMask, 1u);
            CHECK_EQ(s->stage.numSamplerPrefetch, 0u);   // a computed coordinate: an ordinary sam
        }
    }
    // vertex pulling from a device buffer: an ldib through IBO 0 of the 3D table
    auto dposVs = compareStageWithFixture("tri_dpos_vs", kernels::tri_dpos_vs_air, "tri_dpos_vs", "ldib");
    if (dposVs) {
        CHECK_EQ(dposVs->stage.k.numSsbos, 1u);
        CHECK_EQ(dposVs->stage.k.numIbos, 1u);
    }
    // vertex pulling from a constant buffer: an ldc through UBO 0, nothing pushed
    auto uposVs = compareStageWithFixture("tri_upos_vs", kernels::tri_upos_vs_air, "tri_upos_vs", "ldc");
    if (uposVs) {
        CHECK_EQ(uposVs->stage.k.numUbos, 1u);
        CHECK_EQ(uposVs->stage.k.numUboRanges, 0u);
    }
    auto texFs = compareStageWithFixture("tri_tex_fs", kernels::tri_tex_fs_air, "tri_tex_fs", "bary.f");
    if (texFs) {
        CHECK_EQ(texFs->stage.k.numTextureSlots, 1u);
        CHECK_EQ(texFs->stage.k.samplerMask, 1u);
        CHECK_EQ(texFs->stage.numSamplerPrefetch, 1u);
        CHECK_EQ(texFs->stage.prefetch[0].dst, 0x02u);
        CHECK_EQ(texFs->stage.prefetch[0].wrmask, 0xfu);
        CHECK_EQ(texFs->stage.prefetch[0].cmd, 1u);
        CHECK_EQ(texFs->stage.colorRegid[0], 0x02u);   // the colour output IS the prefetch's destination
    }
    // the null texture's slot: the 2D sample a prefetch, the 3D one a sam.3d, both through slot 0, which is marked
    auto nullFs = compareStageWithFixture("tri_null_fs", kernels::tri_null_fs_air, "tri_null_fs", "sam.3d");
    if (nullFs) {
        CHECK_EQ(nullFs->stage.k.numTextureSlots, 1u);
        CHECK_EQ(uint32_t(nullFs->stage.k.textures[0].isNull), 1u);
        CHECK_EQ(nullFs->stage.numSamplerPrefetch, 1u);
    }
    // two colour targets: [[color(0)]] in r0, [[color(1)]] in r1, and the pipeline links (MRT is the draw's to serve now)
    auto mrtFs = compareStageWithFixture("tri_mrt_fs", kernels::tri_mrt_fs_air, "tri_mrt_fs", "mov.u32u32 r1.w, 0x3f400000");
    if (mrtFs) {
        CHECK_EQ(mrtFs->stage.numColorOutputs, 2u);
        CHECK_EQ(mrtFs->stage.colorRegid[1], 0x04u);
        if (flatVs) {
            std::string why;
            auto linked = linkProgram(flatVs, mrtFs, PixelFormat::kRGBA8Unorm, &why);
            CHECK(linked != nullptr);
            if (linked == nullptr) std::printf("       %s\n", why.c_str());
            if (linked) CHECK_EQ(linked->program.link.mrtComponents, 0xffu);
        }
    }
    // a framebuffer fetch: lowerFbRead's texel fetch (isaml) of slot 0, marked as colour attachment 0's, the layer and
    // the sample folded to 0, so no VARYING_SLOT_LAYER input and no sample id are left for the draw to refuse
    auto fbFs = compareStageWithFixture("tri_fb_fs", kernels::tri_fb_fs_air, "tri_fb_fs", "isaml (f32)(xyz)");
    if (fbFs) {
        CHECK_EQ(uint32_t(fbFs->stage.fbRead), 1u);
        CHECK_EQ(uint32_t(fbFs->stage.k.textures[0].fbTarget), 1u);
        CHECK_EQ(fbFs->stage.k.numSamp, 1u);
        CHECK_EQ(fbFs->stage.sampleIdRegid, uint32_t(a6xx::kRegidNone));
        bool layer = false;
        for (uint32_t i = 0; i < fbFs->stage.numInputs; i++) layer |= fbFs->stage.inputs[i].slot == 22;   // VARYING_SLOT_LAYER
        CHECK(!layer);
    }
    // the same fetch compiled for a 4x target: txf_ms (isamm) of the sample the stage runs for, from a 2D multisample slot,
    // the stage run once a sample -- not a 2D texel fetch at the pixel, which reads the samples side by side as pixels
    {
        std::vector<uint8_t> bc = bitcodeOf("tri_fb_fs");
        std::string why;
        std::shared_ptr<CompiledStage> s = bc.empty() ? nullptr : compileStage(bc.data(), bc.size(), &why, {}, 0, nullptr, 4);
        CHECK(s != nullptr);
        if (s == nullptr) std::printf("       tri_fb_fs for 4 samples: %s\n", why.c_str());
        if (s) {
            CHECK_EQ(uint32_t(s->stage.k.textures[0].fbTarget), 1u);
            CHECK_EQ(uint32_t(s->stage.k.textures[0].dim), uint32_t(kTexDimMS));
            CHECK_EQ(uint32_t(s->stage.perSamp), 1u);
            CHECK(s->stage.sampleIdRegid != uint32_t(a6xx::kRegidNone));
            CHECK(s->listing.find("isamm") != std::string::npos);
            if (s->listing.find("isamm") == std::string::npos) std::printf("%s\n", s->listing.c_str());
        }
        std::shared_ptr<CompiledStage> one = bc.empty() ? nullptr : compileStage(bc.data(), bc.size(), &why, {}, 0, nullptr, 1);
        if (one) {
            CHECK_EQ(uint32_t(one->stage.k.textures[0].dim), uint32_t(kTexDim2D));
            CHECK_EQ(uint32_t(one->stage.perSamp), 0u);
        }
    }
    // a framebuffer fetch beside the front end's null texture (CoreAnimation's fixed_frag_lph_cpf): the null slot sits
    // high in the table, and the fetch takes the lowest free slot, not one past the highest -- which ran past 16
    {
        std::vector<uint8_t> bc = bitcodeOf("tri_nullfb_fs");
        std::string why;
        std::shared_ptr<CompiledStage> s = bc.empty() ? nullptr : compileStage(bc.data(), bc.size(), &why);
        CHECK(s != nullptr);
        if (s == nullptr) std::printf("       tri_nullfb_fs: %s\n", why.c_str());
        if (s) {
            int nullSlot = -1, fbSlot = -1;
            for (uint32_t i = 0; i < kMaxTextureSlots; i++) {
                if (s->stage.k.textures[i].kind != kTexSampled) continue;
                if (s->stage.k.textures[i].isNull) nullSlot = int(i);
                if (s->stage.k.textures[i].fbTarget == 1) fbSlot = int(i);
            }
            CHECK(nullSlot >= 0 && fbSlot >= 0 && nullSlot != fbSlot);
            if (!(nullSlot >= 0 && fbSlot >= 0 && nullSlot != fbSlot)) std::printf("       null slot %d, framebuffer slot %d\n", nullSlot, fbSlot);
            CHECK(s->stage.k.numTextureSlots <= kMaxTextureSlots);
        }
    }
    // [[point_coord]]: lowered to a VARYING_SLOT_PNTC input (ir3 has no case for the system value and stops the process),
    // which the link feeds from the point sprite -- PS_REPL S at its first location, T at its second -- with no VS register
    {
        std::vector<uint8_t> bc = bitcodeOf("tri_pntc_fs");
        std::string why;
        std::shared_ptr<CompiledStage> s = bc.empty() ? nullptr : compileStage(bc.data(), bc.size(), &why);
        CHECK(s != nullptr);
        if (s == nullptr) std::printf("       tri_pntc_fs: %s\n", why.c_str());
        if (s && flatVs) {
            int pntc = -1;
            for (uint32_t i = 0; i < s->stage.numInputs; i++) {
                if (s->stage.inputs[i].slot == 25 && s->stage.inputs[i].bary) pntc = int(i);
            }
            CHECK(pntc >= 0);
            auto linked = linkProgram(flatVs, s, PixelFormat::kRGBA8Unorm, &why);
            CHECK(linked != nullptr);
            if (linked == nullptr) std::printf("       %s\n", why.c_str());
            if (linked && pntc >= 0) {
                const uint32_t loc = s->stage.inputs[pntc].inloc;
                const uint32_t mode = linked->program.link.psReplMode[loc / 16] >> ((loc % 16) * 2);
                CHECK_EQ(mode & 0xfu, uint32_t(a6xx::PS_REPL_S | a6xx::PS_REPL_T << 2));
            }
        }
    }
    // a fragment stage's device buffers moved past the vertex stage's (compileStage's iboBase): compiled with base 1,
    // tri_dbuf_fs counts 2 SSBO slots and addresses the second; with base 0 one, and the first
    {
        std::vector<uint8_t> bc = bitcodeOf("tri_dbuf_fs");
        std::string why;
        auto plain = bc.empty() ? nullptr : compileStage(bc.data(), bc.size(), &why);
        auto based = bc.empty() ? nullptr : compileStage(bc.data(), bc.size(), &why, {}, 1);
        CHECK(plain != nullptr && based != nullptr);
        if (plain == nullptr || based == nullptr) std::printf("       tri_dbuf_fs: %s\n", why.c_str());
        if (plain && based) {
            CHECK_EQ(plain->stage.k.numSsbos, 1u);
            CHECK_EQ(plain->iboBase, 0u);
            CHECK_EQ(based->stage.k.numSsbos, 2u);
            CHECK_EQ(based->iboBase, 1u);
            CHECK(plain->listing != based->listing);   // the IBO index in the load is not the same
        }
    }
    // a vertex stage that writes [[point_size]] links with it after the position, and linkProgram's check against
    // ir3_link_shaders (plus turnip's point size) agrees: CoreAnimation's fixed_vert_lph_gen + fixed_frag_lph_cpf was refused
    // by that check once the size was linked
    {
        std::vector<uint8_t> bc = bitcodeOf("tri_pt_vs");
        std::string why;
        std::shared_ptr<CompiledStage> pt = bc.empty() ? nullptr : compileStage(bc.data(), bc.size(), &why);
        CHECK(pt != nullptr);
        if (pt != nullptr && flatFs != nullptr) {
            auto linked = linkProgram(pt, flatFs, PixelFormat::kRGBA8Unorm, &why);
            CHECK(linked != nullptr);
            if (linked == nullptr) std::printf("       %s\n", why.c_str());
            if (linked) CHECK(linked->program.link.psizeLoc != 0xffu);
        }
    }
    // AIR 2.3 writes no air.address_space on a buffer (MapKit's Clear::clear_vertex was refused at "a buffer in address
    // space 0"): the pointer's own address space says which kind it is. The constant one first, then its device twin,
    // which differs from it in the pointer alone -- a front end defaulting to either kind gets one of them wrong.
    for (const auto& [name, kind] : {std::pair<const char*, Resource::Kind>{"tri_oldcb_vs", Resource::kConstantBuffer}, {"tri_olddb_vs", Resource::kDeviceBuffer}}) {
        std::vector<uint8_t> bc = bitcodeOf(name);
        std::string why;
        std::shared_ptr<CompiledStage> old = bc.empty() ? nullptr : compileStage(bc.data(), bc.size(), &why);
        CHECK(old != nullptr);
        if (old == nullptr) {
            std::printf("       %s: %s\n", name, why.c_str());
            continue;
        }
        CHECK_EQ(old->resources.size(), size_t(1));
        if (!old->resources.empty()) {
            CHECK_EQ(uint32_t(old->resources[0].kind), uint32_t(kind));
            CHECK_EQ(old->resources[0].index, 1u);
        }
        CHECK_EQ(old->stage.k.numSsbos != 0, kind == Resource::kDeviceBuffer);
    }
    stage("tri_flat_vs") = flatVs;
    stage("tri_flat_fs") = flatFs;
    stage("tri_color_vs") = colorVs;
    stage("tri_color_fs") = colorFs;
    // no buffer, texture or sampler in any of them: the first draw's shape
    for (const auto& s : {flatVs, flatFs, colorVs, colorFs}) {
        if (s == nullptr) continue;
        CHECK(s->resources.empty());
        CHECK_EQ(s->stage.k.numUboRanges, 0u);
        CHECK_EQ(s->stage.k.numSsbos, 0u);
        CHECK_EQ(s->stage.k.numUbos, 0u);
        CHECK_EQ(s->stage.k.numTextureSlots, 0u);
    }
    // AIR's generated name is the same on both sides, independent of the local member name.
    for (const auto& shader : {colorVs, colorFs}) {
        if (!shader) continue;
        CHECK_EQ(shader->varyingNames.size(), size_t(1));
        if (!shader->varyingNames.empty()) CHECK(shader->varyingNames[0] == "generated(5colorDv4_f)");
    }
    if (flatVs != nullptr) CHECK(flatVs->varyingNames.empty());
    if (flatFs != nullptr) CHECK(flatFs->varyingNames.empty());
}

TEST(compiler_lowers_sample_position_for_the_requested_sample) {
    if (!hasCompiler()) return;
    auto bc = bitcodeOf("sample_position_fs");
    CHECK(!bc.empty());
    std::string why;
    auto s = bc.empty() ? nullptr : compileStage(bc.data(), bc.size(), &why, {}, 0, nullptr, 4);
    if (!s) std::printf("       sample_position_fs: %s\\n", why.c_str());
    CHECK(s != nullptr);
    if (!s) return;
    CHECK_EQ(uint32_t(s->stage.perSamp), 1u);
    CHECK(s->stage.sampleIdRegid != uint32_t(a6xx::kRegidNone));
    CHECK(s->listing.find("rgetpos") != std::string::npos);
}

// The vertex exports TEXCOORD0, 5, 1. Removing the middle field or
// swapping the last two must preserve both the FS locations and the
// original VS export registers. Re-link as the draw does, too.
TEST(compiler_links_varying_names_across_gaps_and_reordering) {
    if (!hasCompiler()) return;
    std::string why;
    auto compile = [&](const char* entry) -> std::shared_ptr<CompiledStage> {
        auto bc = bitcodeOf(entry);
        CHECK(!bc.empty());
        return bc.empty() ? nullptr : compileStage(bc.data(), bc.size(), &why);
    };
    auto vs = compile("vary_names_vs");
    auto gap = compile("vary_gap_fs");
    auto order = compile("vary_order_fs");
    auto unnamed = compile("vary_unnamed_fs");
    CHECK(vs && gap && order && unnamed);
    if (!vs || !gap || !order || !unnamed) return;
    const std::vector<std::string> expect{"user(TEXCOORD0)", "user(TEXCOORD1)", "user(TEXCOORD5)"};
    CHECK(order->varyingNames == expect);
    auto check = [&](const std::shared_ptr<CompiledStage>& fs, const std::vector<uint8_t>& slots) {
        auto p = linkProgram(vs, fs, PixelFormat::kRGBA32Float, &why);
        CHECK(p != nullptr);
        if (!p) { std::printf("       %s\n", why.c_str()); return; }
        Linkage again{};
        CHECK(render::link(p->program.vs, p->program.fs, &again, &why));
        for (const Linkage* l : {&p->program.link, &again}) {
            CHECK_EQ(l->cnt, slots.size() + 1);
            for (uint32_t j = 0; j < slots.size(); j++) {
                CHECK_EQ(l->var[j].loc, 4u * j);
                CHECK_EQ(l->var[j].slot, slots[j]);
                uint32_t k = 0;
                while (k < vs->stage.numOutputs && vs->stage.outputs[k].slot != slots[j]) ++k;
                CHECK(k < vs->stage.numOutputs);
                if (k < vs->stage.numOutputs) CHECK_EQ(l->var[j].regid, vs->stage.outputs[k].regid);
            }
        }
    };
    check(gap, {32, 34});
    check(order, {32, 34, 33});
    check(unnamed, {32});
    check(order, {32, 34, 33});  // did not mutate the shared FS
    if (vs->varyingNames.size() != 3 || order->varyingNames.size() != 3) { CHECK(false); return; }
    order->varyingNames[1] = "user(MISSING)";
    CHECK(!linkProgram(vs, order, PixelFormat::kRGBA32Float, &why));
    CHECK(why.find("user(MISSING)") != std::string::npos);
    order->varyingNames = expect;
    vs->varyingNames[1] = vs->varyingNames[2];
    CHECK(!linkProgram(vs, order, PixelFormat::kRGBA32Float, &why));
    CHECK(why.find("ambiguous vertex varying") != std::string::npos);
    vs->varyingNames.clear();
    check(order, {32, 33, 34});  // legacy stage with no linkage names
}

// a kernel through compileStage and a stage through compileAir: each refused by name, not compiled into the other shape
TEST(compiler_refuses_a_kernel_as_a_stage_and_a_stage_as_a_kernel) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> kernel = bitcodeOf("fill_id"), vertex = bitcodeOf("tri_flat_vs"), fragment = bitcodeOf("tri_color_fs");
    CHECK(!kernel.empty() && !vertex.empty() && !fragment.empty());
    if (kernel.empty() || vertex.empty() || fragment.empty()) return;
    std::string why;
    CHECK(compileStage(kernel.data(), kernel.size(), &why) == nullptr);
    expectRefusal(why, "fill_id is a kernel: use compileAir");
    CHECK(compileAir(vertex.data(), vertex.size(), &why) == nullptr);
    expectRefusal(why, "tri_flat_vs is not a compute kernel; a vertex or fragment function goes through compileStage");
    CHECK(compileAir(fragment.data(), fragment.size(), &why) == nullptr);
    expectRefusal(why, "tri_color_fs is not a compute kernel; a vertex or fragment function goes through compileStage");
    // and a module that is not AIR at all
    uint8_t garbage[16] = {'B', 'C', 0xc0, 0xde, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(compileStage(garbage, sizeof garbage, &why) == nullptr);
    CHECK(why.find("the front end refused it") != std::string::npos);
}

// AIR [1 x float] and [2 x float] returns must survive lowering and reach the hardware link even with
// no fragment inputs. linkProgram compares the table with Mesa's ir3_link_add on the compiled registers.
TEST(compiler_links_vertex_clip_distances_after_position) {
    if (!hasCompiler()) return;
    std::string why;
    auto compile = [&](const char* name) -> std::shared_ptr<CompiledStage> {
        auto bc = bitcodeOf(name);
        CHECK(!bc.empty());
        if (bc.empty()) return nullptr;
        return compileStage(bc.data(), bc.size(), &why);
    };
    auto fs = compile("tri_flat_fs");
    CHECK(fs);
    if (!fs) return;
    for (unsigned n : {1u, 2u}) {
        auto vs = compile(n == 1 ? "tri_clip1_vs" : "tri_clip2_vs");
        CHECK(vs);
        if (!vs) continue;
        const unsigned mask = (1u << n) - 1;
        CHECK_EQ(vs->stage.clipMask, mask);
        CHECK_EQ(vs->stage.cullMask, 0u);
        auto p = linkProgram(vs, fs, PixelFormat::kRGBA8Unorm, &why);
        CHECK(p);
        if (!p) continue;
        const auto& link = p->program.link;
        CHECK_EQ(link.cnt, 2u);
        CHECK_EQ(link.var[1].slot, 17u);
        CHECK_EQ(link.var[1].compmask, mask);
        CHECK_EQ(link.var[1].loc, 4u);
        CHECK_EQ(link.clipLoc[0], 4u);
        CHECK_EQ(link.clipLoc[1], 0xffu);
        CHECK_EQ(link.maxLoc, 4 + n);
        CHECK_EQ(link.varmask[0], 0u);
    }
}

// linkProgram over the four: the Linkage air-vs-fs.md worked by hand, held to Mesa's ir3_link_shaders inside
TEST(compiler_links_the_two_programs) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: the link did not run)\n");
        return;
    }
    if (!stagesCompiled()) return;
    std::string why;
    auto flat = linkProgram(stage("tri_flat_vs"), stage("tri_flat_fs"), PixelFormat::kRGBA8Unorm, &why);
    CHECK(flat != nullptr);
    if (flat == nullptr) {
        std::printf("       tri_flat: %s\n", why.c_str());
    } else {
        const Linkage& l = flat->program.link;
        CHECK(flat->name == "tri_flat_vs+tri_flat_fs");
        CHECK(std::strcmp(flat->program.name, "tri_flat_vs+tri_flat_fs") == 0);
        CHECK_EQ(flat->program.vs.kind, uint8_t(kStageVertex));
        CHECK_EQ(flat->program.fs.kind, uint8_t(kStageFragment));
        CHECK_EQ(l.cnt, 1u);
        CHECK_EQ(l.maxLoc, 4u);
        CHECK_EQ(l.positionLoc, 0u);
        CHECK_EQ(l.var[0].slot, 0u);
        CHECK_EQ(l.var[0].regid, flat->program.vs.positionRegid);
        CHECK_EQ(l.var[0].compmask, 0xfu);
        CHECK_EQ(l.var[0].loc, 0u);
        for (uint32_t i = 0; i < 4; i++) CHECK_EQ(l.varmask[i], 0u);
        CHECK_EQ(l.mrtComponents, 0xfu);
        // the program's stages are the compiled ones, words and all
        CHECK(flat->program.vs.k.words == stage("tri_flat_vs")->words.data());
        CHECK(flat->vs == stage("tri_flat_vs") && flat->fs == stage("tri_flat_fs"));
    }
    auto color = linkProgram(stage("tri_color_vs"), stage("tri_color_fs"), PixelFormat::kRGBA8Unorm, &why);
    CHECK(color != nullptr);
    if (color == nullptr) {
        std::printf("       tri_color: %s\n", why.c_str());
    } else {
        const Linkage& l = color->program.link;
        CHECK_EQ(l.cnt, 2u);
        CHECK_EQ(l.maxLoc, 8u);
        CHECK_EQ(l.positionLoc, 4u);
        CHECK_EQ(l.var[0].slot, 32u);   // VAR0 at the FS's inloc 0, from the VS's colour register
        CHECK_EQ(l.var[0].regid, color->program.vs.outputs[1].regid);
        CHECK_EQ(l.var[0].compmask, 0xfu);
        CHECK_EQ(l.var[0].loc, 0u);
        CHECK_EQ(l.var[1].slot, 0u);    // the position after it
        CHECK_EQ(l.var[1].regid, color->program.vs.positionRegid);
        CHECK_EQ(l.var[1].compmask, 0xfu);
        CHECK_EQ(l.var[1].loc, 4u);
        CHECK_EQ(l.varmask[0], 0xfu);
        CHECK_EQ(l.varmask[1], 0u);
        for (uint32_t i = 0; i < 8; i++) CHECK_EQ(l.interpMode[i], 0u);
        for (uint32_t i = 0; i < 8; i++) CHECK_EQ(l.psReplMode[i], 0u);
        CHECK_EQ(l.mrtComponents, 0xfu);
    }
    // an unused varying is fine; a varying the VS does not write is not
    auto unused = linkProgram(stage("tri_color_vs"), stage("tri_flat_fs"), PixelFormat::kRGBA8Unorm, &why);
    CHECK(unused != nullptr);
    if (unused != nullptr) CHECK_EQ(unused->program.link.cnt, 1u);
    CHECK(linkProgram(stage("tri_flat_vs"), stage("tri_color_fs"), PixelFormat::kRGBA8Unorm, &why) == nullptr);
    expectRefusal(why, "the fragment stage reads varying slot 32 (VAR0), which the vertex stage does not write");
    // the formats: a float4 into the float formats, not into the integer ones
    CHECK(linkProgram(stage("tri_flat_vs"), stage("tri_flat_fs"), PixelFormat::kRGBA16Float, &why) != nullptr);
    CHECK(linkProgram(stage("tri_flat_vs"), stage("tri_flat_fs"), PixelFormat::kRGBA32Float, &why) != nullptr);
    CHECK(linkProgram(stage("tri_flat_vs"), stage("tri_flat_fs"), PixelFormat::kR32Uint, &why) == nullptr);
    expectRefusal(why, "the fragment stage tri_flat_fs returns floats into R32Uint, which holds integers");
    CHECK(linkProgram(stage("tri_flat_vs"), stage("tri_flat_fs"), PixelFormat::kRGBA32Uint, &why) == nullptr);
    expectRefusal(why, "the fragment stage tri_flat_fs returns floats into RGBA32Uint, which holds integers");
    CHECK(linkProgram(stage("tri_flat_vs"), stage("tri_flat_fs"), PixelFormat(999), &why) == nullptr);
    expectRefusal(why, "pixel format 999 is not served");
    // the stages the wrong way round
    CHECK(linkProgram(stage("tri_flat_fs"), stage("tri_flat_fs"), PixelFormat::kRGBA8Unorm, &why) == nullptr);
    expectRefusal(why, "tri_flat_fs is not a vertex stage");
    CHECK(linkProgram(stage("tri_flat_vs"), stage("tri_flat_vs"), PixelFormat::kRGBA8Unorm, &why) == nullptr);
    expectRefusal(why, "tri_flat_vs is not a fragment stage");
    CHECK(linkProgram(nullptr, stage("tri_flat_fs"), PixelFormat::kRGBA8Unorm, &why) == nullptr);
    expectRefusal(why, "linkProgram needs a vertex and a fragment stage; one is missing");
}

// Each thing the first draw does not serve, made from a compiled stage by one change, and the sentence linkProgram
// refuses it with -- so that every refusal render.hpp names is known to be looked at
TEST(compiler_link_refuses_what_the_first_draw_does_not_serve) {
    if (!hasCompiler()) return;
    if (!stagesCompiled()) return;
    std::string why;
    const auto& vs = stage("tri_flat_vs");
    const auto& fs = stage("tri_flat_fs");
    auto link = [&](const std::shared_ptr<CompiledStage>& v, const std::shared_ptr<CompiledStage>& f, PixelFormat format = PixelFormat::kRGBA8Unorm) {
        return linkProgram(v, f, format, &why);
    };
    // the unchanged pair links: every refusal below is the one change
    CHECK(link(vs, fs) != nullptr);
    auto m = copyOf(vs);
    m->stage.numAttributes = 1;   // attributes link: the vertex descriptor is the draw's to judge
    CHECK(link(m, fs) != nullptr);
    m = copyOf(vs);
    m->stage.k.numSsbos = 1;   // a device buffer links: the draw loads the 3D IBO table (and refuses it unbound)
    CHECK(link(m, fs) != nullptr);
    m = copyOf(fs);
    m->stage.k.numUboRanges = 1;   // a pushed range links: the draw serves it (and refuses it there if nothing is bound)
    CHECK(link(vs, m) != nullptr);
    m = copyOf(fs);
    m->stage.k.numUbos = 1;   // an indexed constant buffer links: the draw loads its UBO descriptor (and refuses it unbound)
    CHECK(link(vs, m) != nullptr);
    m = copyOf(fs);
    m->stage.k.textures[3].kind = kTexSampled;   // a sampled texture links in a fragment stage: the draw binds it
    m->stage.k.numTextureSlots = 4;
    CHECK(link(vs, m) != nullptr);
    m = copyOf(fs);
    m->stage.k.textures[1].kind = kTexImage;
    CHECK(link(vs, m) == nullptr);
    expectRefusal(why, "the fragment stage tri_flat_fs stores through texture 1 as an image: images in a draw (the 3D IBO table) are not served");
    m = copyOf(vs);
    m->stage.k.textures[0].kind = kTexSampled;   // and in a vertex stage (SB6_VS_TEX); an image there is refused as in the FS
    m->stage.k.numTextureSlots = 1;
    m->stage.k.samplerMask = 1;
    CHECK(link(m, fs) != nullptr);
    m->stage.k.textures[0].kind = kTexImage;
    CHECK(link(m, fs) == nullptr);
    expectRefusal(why, "the vertex stage tri_flat_vs stores through texture 0 as an image: images in a draw (the 3D IBO table) are not served");
    m = copyOf(fs);
    m->stage.numColorOutputs = 2;   // [[color(1)]] counted and not written: a gap, which links (the draw serves gaps)
    CHECK(link(vs, m) != nullptr);
    m = copyOf(fs);
    m->stage.numColorOutputs = 9;
    CHECK(link(vs, m) == nullptr);
    expectRefusal(why, "the fragment stage tri_flat_fs writes 9 colour output(s): 8 at most are served (the draw's rule)");
    m = copyOf(fs);
    m->stage.depthRegid = 0;   // a stage writing depth links: the draw gives its register to the depth test
    CHECK(link(vs, m) != nullptr);
    m = copyOf(fs);
    m->stage.stencilRefRegid = 4;
    CHECK(link(vs, m) == nullptr);
    expectRefusal(why, "the fragment stage tri_flat_fs writes a stencil reference: no stencil attachment is served");
    m = copyOf(fs);
    m->stage.sampleMaskRegid = 4;
    CHECK(link(vs, m) == nullptr);
    expectRefusal(why, "the fragment stage tri_flat_fs writes a sample mask: no multisampling is served");
    m = copyOf(fs);
    m->stage.fbRead = 1;   // a framebuffer fetch is the draw's to serve now (its slot is checked there): the pipeline links
    CHECK(link(vs, m) != nullptr);
    m = copyOf(fs);
    m->stage.perSamp = 1;   // a stage that runs once a sample (one reading a multisample target): the draw sets PER_SAMP_MODE
    CHECK(link(vs, m) != nullptr);
    m = copyOf(fs);
    m->stage.dualSrcBlend = 1;   // links: the draw takes the second colour as the blend's second source
    CHECK(link(vs, m) != nullptr);
    m = copyOf(fs);
    m->stage.readsPrimid = 1;
    CHECK(link(vs, m) == nullptr);
    expectRefusal(why, "the fragment stage tri_flat_fs reads the primitive id: not served");
    m = copyOf(fs);
    m->stage.numSamplerPrefetch = 1;   // a prefetch links: the draw writes its command (and judges its slots there)
    CHECK(link(vs, m) != nullptr);
    // the colour class the other way: an integer output (what a uint4 return reads as) into the float format, and into R32Uint
    m = copyOf(fs);
    m->stage.outputs[0].pad = kElemUint;
    CHECK(link(vs, m) == nullptr);
    expectRefusal(why, "the fragment stage tri_flat_fs returns integers into RGBA8Unorm, which holds floats");
    CHECK(link(vs, m, PixelFormat::kR32Uint) != nullptr);
    // the constant budget: 512 vec4 for the two stages together (ir3_compiler.c:185), the sum at the edge passes
    m = copyOf(vs);
    m->stage.k.constlen = 512 - fs->stage.k.constlen;
    CHECK(link(m, fs) != nullptr);
    m->stage.k.constlen = 512 - fs->stage.k.constlen + 4;
    CHECK(link(m, fs) == nullptr);
    expectRefusal(why, ("the two stages need 516 vec4 of constants together (" + std::to_string(512 - fs->stage.k.constlen + 4) + " + " +
                        std::to_string(fs->stage.k.constlen) + "): the pipeline has 512 (ir3_compiler.c max_const_pipeline)")
                           .c_str());
    // and what render::link refuses comes through with its own sentence
    m = copyOf(vs);
    m->stage.positionRegid = a6xx::kRegidNone;
    CHECK(link(m, fs) == nullptr);
    expectRefusal(why, "tri_flat_vs writes no position: nothing to rasterize");
}

// The pipeline's function constants reach the module: tri_fc_fs's colour is four literals once they are folded, and
// each set of constants gives its own (the .ll's table). "Supplied as zero" and "not supplied" must differ -- the
// guarded constant's is_function_constant_defined says which -- and a constant the module does not declare is ignored.
TEST(compiler_specialises_a_stage_by_the_pipelines_function_constants) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> bc = bitcodeOf("tri_fc_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    // the four mov immediates into r0.x..w, in the listing's own words
    auto colour = [&](const FunctionConstants& c, std::string* error) -> std::vector<std::string> {
        std::string why;
        auto s = compileStage(bc.data(), bc.size(), &why, c);
        if (s == nullptr) {
            *error = why;
            return {};
        }
        std::vector<std::string> out;
        for (const char* r : {"r0.x, ", "r0.y, ", "r0.z, ", "r0.w, "}) {
            size_t at = s->listing.find(std::string("mov.u32u32 ") + r);
            out.push_back(at == std::string::npos ? "?" : s->listing.substr(at + 11 + strlen(r), s->listing.find('\n', at) - at - 11 - strlen(r)));
        }
        return out;
    };
    struct Case {
        FunctionConstants constants;
        std::vector<std::string> want;
        const char* what;
    };
    const Case cases[] = {
        {{}, {"0", "0", "0x3e800000", "0x3e800000"}, "nothing supplied"},
        // (7 / 255 folded as 7 * (1 / 255), which is one ulp above the quotient, 0x3ce0e0e1: the store still makes it 7)
        {{{0, 7}, {1, 1}}, {"0x3ce0e0e2", "0x3f800000", "0x3e800000", "0x3f800000"}, "0 = 7, 1 = true"},
        {{{0, 0}}, {"0", "0x3f800000", "0x3e800000", "0x3e800000"}, "0 = 0"},
        {{{1, 1}, {9, 123}}, {"0", "0", "0x3e800000", "0x3f800000"}, "1 = true, and 9, which the module does not declare"},
    };
    for (const Case& c : cases) {
        std::string error;
        std::vector<std::string> got = colour(c.constants, &error);
        CHECK(error.empty());
        CHECK(got == c.want);
        if (got != c.want) {
            std::printf("       %s: %s", c.what, error.c_str());
            for (const auto& g : got) std::printf(" [%s]", g.c_str());
            std::printf("\n");
        }
    }
}

// A part of the interface this device has not got (tile memory), behind a function constant: absent while the constant is
// false, as Maps' polygonFill_fragment has it, and refused by its own name once it is true.
TEST(compiler_leaves_out_what_a_false_function_constant_gates) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> bc = bitcodeOf("tri_gated_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    for (const FunctionConstants& c : {FunctionConstants{{0, 0}}, FunctionConstants{}}) {
        std::string why;
        auto s = compileStage(bc.data(), bc.size(), &why, c);
        CHECK(s != nullptr);
        if (s == nullptr) {
            std::printf("       %s\n", why.c_str());
            continue;
        }
        // (0.25, 0.5 and 0.75: the colour alone, with nothing of the tile memory's branch)
        for (const char* word : {"0x3e800000", "0x3f000000", "0x3f400000"}) CHECK(s->listing.find(word) != std::string::npos);
    }
    std::string why;
    CHECK(compileStage(bc.data(), bc.size(), &why, {{0, 1}}) == nullptr);
    CHECK(why.find("air.imageblock_data, which the pipeline's function constants ask for") != std::string::npos);
    if (why.find("air.imageblock_data") == std::string::npos) std::printf("       %s\n", why.c_str());
}

// Colour targets numbered by a function constant, written and fetched: each goes where the constants say, and one that a
// false constant leaves out has no output and no fetch, whatever number it comes to.
TEST(compiler_numbers_colour_targets_by_function_constants) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> bc = bitcodeOf("tri_ctarget_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    struct Case {
        FunctionConstants constants;
        uint32_t outputs, fetches;   // masks of the targets written and read
    };
    const Case cases[] = {{{{0, 2}, {1, 1}}, 0x2c, 0x0c}, {{{0, 1}, {1, 0}}, 0x22, 0x02}};
    for (const Case& c : cases) {
        std::string why;
        auto s = compileStage(bc.data(), bc.size(), &why, c.constants);
        CHECK(s != nullptr);
        if (s == nullptr) {
            std::printf("       %s\n", why.c_str());
            continue;
        }
        uint32_t outputs = 0, fetches = 0;
        for (unsigned i = 0; i < 8; i++) outputs |= s->stage.colorRegid[i] != a6xx::kRegidNone ? 1u << i : 0;
        for (const auto& t : s->stage.k.textures) fetches |= t.fbTarget ? 1u << (t.fbTarget - 1) : 0;
        CHECK_EQ(outputs, c.outputs);
        CHECK_EQ(fetches, c.fetches);
        CHECK_EQ(uint32_t(s->stage.depthRegid), uint32_t(a6xx::kRegidNone));
    }
    std::string why;
    CHECK(compileStage(bc.data(), bc.size(), &why, {{0, 9}, {1, 0}}) == nullptr);
    CHECK(why.find("whose target comes to 9") != std::string::npos);
}

// clz: the front end's uclz, which ir3 cannot translate -- it reported "Unhandled ALU op: uclz" and ended the process,
// this test binary with it. Compiled now through 31 - ufind_msb, and the words carry no uclz left for ir3 to meet.
TEST(a_kernel_counting_leading_zeros_compiles) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: clz did not run)\n");
        return;
    }
    std::vector<uint8_t> bc = bitcodeOf("clz_id");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    auto k = compileAir(bc.data(), bc.size(), &why, {});
    CHECK(k != nullptr);
    if (k == nullptr) std::printf("       %s\n", why.c_str());
}

// Compile the whole path to ir3. Some malformed NIR only aborts there.
static std::unique_ptr<CompiledKernel> checkAirKernel(const char* entry) {
    auto bc = bitcodeOf(entry);
    CHECK(!bc.empty());
    if (bc.empty()) return nullptr;
    std::string why;
    auto k = compileAir(bc.data(), bc.size(), &why);
    CHECK(k && !k->words.empty());
    if (!k) std::printf("       %s: %s\n", entry, why.c_str());
    return k;
}

#ifdef ARCTURUS_ENGINE_MESA
// Fold the producer itself, including the control flow guarding its SSBO
// stores. Every untouched word retains the poison value, including the
// entire header, all holes and the sentinel record beyond the capacity.
static void checkIcbRecord(const std::vector<uint8_t>& bc, bool draw, uint32_t count, uint32_t mask, uint32_t gid,
                           unsigned width = 0, unsigned binding = 0, unsigned available = 0, unsigned claimed = 0) {
    void* mem = ralloc_context(nullptr);
    nir_shader_compiler_options compiler{};
    air_to_nir_options options{};
    options.gpu_icb = true;
    air_shader_info info{};
    const char* error = nullptr;
    auto* shader = air_to_nir(mem, bc.data(), bc.size(), nullptr, &options, &compiler, &info, &error);
    CHECK(shader);
    if (!shader) {
        ralloc_free(mem);
        return;
    }
    nir_lower_reg_intrinsics_to_ssa(shader);
    auto* impl = nir_shader_get_entrypoint(shader);
    nir_foreach_block(block, impl) {
        nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic) continue;
            auto* op = nir_instr_as_intrinsic(instr);
            auto b = nir_builder_at(nir_before_instr(instr));
            if (op->intrinsic == nir_intrinsic_load_global_invocation_id)
                nir_def_rewrite_uses(&op->def, nir_imm_ivec3(&b, gid, 0, 0));
            if (op->intrinsic == nir_intrinsic_load_ssbo) {
                CHECK(nir_src_is_const(op->src[0]) && nir_src_as_uint(op->src[0]) == binding);
                CHECK(nir_src_is_const(op->src[1]) && !nir_src_as_uint(op->src[1]));
                if (width && op->def.num_components == 4) {
                    nir_def_rewrite_uses(&op->def, nir_imm_ivec4(&b, count, mask, available, claimed));
                } else {
                    CHECK_EQ(op->def.num_components, 2u);
                    nir_def_rewrite_uses(&op->def, nir_imm_ivec2(&b, count, mask));
                }
            }
        }
    }
    while (nir_opt_constant_folding(shader) || nir_copy_prop(shader) || nir_opt_dead_cf(shader) || nir_opt_dce(shader)) {}
    std::vector<uint32_t> got(4 + 16*6, 0xfeedcafe), want = got;
    nir_foreach_block(block, impl) {
        nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic) continue;
            auto* op = nir_instr_as_intrinsic(instr);
            if (op->intrinsic != nir_intrinsic_store_ssbo) continue;
            CHECK(nir_src_is_const(op->src[1]) && nir_src_as_uint(op->src[1]) == binding);
            CHECK(nir_src_is_const(op->src[0]) && nir_src_is_const(op->src[2]));
            if (!nir_src_is_const(op->src[0]) || !nir_src_is_const(op->src[2])) continue;
            const uint32_t offset = nir_src_as_uint(op->src[2]);
            CHECK_EQ(offset & 3, 0u);
            for (unsigned i = 0; i < op->src[0].ssa->num_components; ++i) {
                if (!(nir_intrinsic_write_mask(op) & (1u << i))) continue;
                const unsigned pos = offset / 4 + i;
                CHECK(pos < got.size());
                if (pos < got.size()) got[pos] = nir_src_comp_as_uint(op->src[0], i);
            }
        }
    }
    if (width && count && count <= 4096 && (mask == 1 || mask == 2)) {
        std::fill_n(want.begin() + 4, 16, 0u);
        if (mask == 2 && gid < count && gid < 6) {
            auto dst = want.begin() + 4 + 16 * gid;
            std::fill_n(dst, 16, 0u);
            if (claimed == width && (gid + 1) * 3 <= available) {
                const unsigned args[] = {2, 3, 3, 2, gid * 3, ~0u, 5};
                std::copy_n(args, 7, dst);
            }
        }
    } else if (!width && mask == (draw ? 1u : 32u) && count && count <= 4096) {
        std::fill_n(want.begin() + 4, 16, 0u);  // explicit reset
        const uint32_t slot = draw ? gid : gid + 2;
        if (slot < count && slot < 6) {
            auto start = want.begin() + 4 + 16 * slot;
            std::fill_n(start, 16, 0u);
            if (draw && gid == 3) {
                const unsigned triangle[] = {1, 3, 5, 6, 4, 7};
                std::copy_n(triangle, 6, start);
            } else if (!draw && gid == 1) {
                const unsigned groups[] = {32, 0, 9, 5, 2, 0, 0, 1, 1, 1};
                std::copy_n(groups, 10, start);
            }
        }
    }
    CHECK(got == want);
    if (got != want) std::printf("       ICB %s capacity=%u mask=%u lane=%u\n", draw ? "draw" : "groups", count, mask, gid);
    ralloc_free(mem);
}

TEST(compiler_gpu_icb_saved_colour_survives_an_intervening_argument_dispatch) {
    if (!hasCompiler() || a6xx::kChipId != 0x06050002u) return;
    auto* device = arcturus_engine_open_fake();
    auto* q = arcturus_engine_queue_new(device);
    const auto cs = bitcodeOf("fill_id"), vs = bitcodeOf("tri_color_vs"), fs = bitcodeOf("tri_color_fs");
    auto* k = arcturus_engine_kernel_compile_bitcode(cs.data(), cs.size());
    auto* program = arcturus_engine_program_new_bitcode(vs.data(),vs.size(),fs.data(),fs.size(),70);
    auto* color = arcturus_engine_texture_new(device,2,70,512,512,7);
    auto* args = arcturus_engine_buffer_new(device,32);
    auto* range = arcturus_engine_buffer_new(device,16);
    CHECK(k && program && color && args && range);
    if (k && program && color && args && range) {
        const uint32_t words[] = {3,1,0,0,0,0,0,0};
        memcpy(arcturus_engine_buffer_contents(args),words,sizeof(words));
        memcpy(arcturus_engine_buffer_contents(range),words,16);
        for (bool tiled : {true,false}) {
            auto* cb = arcturus_engine_cb_new(q);
            arcturus_engine_cb_set_gmem(cb,tiled);
            arcturus_engine_cb_set_gmem_min_draws(cb,0);
            arcturus_engine_cb_set_profile(cb,1);
            arcturus_engine_render_pass pass{};
            pass.color0 = color;
            pass.load_action = 2;
            pass.store_action = 1;
            auto draw = [&]() {
                return arcturus_engine_cb_draw(cb,program,&pass,nullptr,nullptr,3,0,3,1,nullptr,nullptr,0,nullptr,nullptr,0);
            };
            CHECK_EQ(draw(),0);
            // Model the range filter by a dispatch writing the count word.
            // FakeGpu checks packet order. SC84 checks the actual pixels.
            arcturus_engine_buffer* buffers[] = {args,range};
            const unsigned one[] = {1,1,1};
            CHECK_EQ(arcturus_engine_cb_dispatch2(cb,k,one,one,buffers,nullptr,2,nullptr,0,nullptr,0),0);
            pass.load_action = 1;
            arcturus_engine_cb_set_indirect(cb,args,0);
            CHECK_EQ(draw(),0);
            arcturus_engine_cb_commit(cb,nullptr,nullptr);
            arcturus_engine_cb_wait(cb);
            CHECK(arcturus_engine_cb_status(cb)==ARCTURUS_ENGINE_COMPLETED);
            for (unsigned i=0; i<3; ++i) {
                unsigned kind = 99;
                CHECK_EQ(arcturus_engine_cb_pass_time(cb,i,&kind,nullptr,nullptr,nullptr,nullptr),3);
                CHECK_EQ(kind,i==1 ? 3u : 0u);
            }
            arcturus_engine_cb_free(cb);
        }
    }
    arcturus_engine_texture_free(color);
    arcturus_engine_buffer_free(args);
    arcturus_engine_buffer_free(range);
    arcturus_engine_program_free(program);
    arcturus_engine_kernel_free(k);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(device);
}

TEST(compiler_gpu_icb_slots_accept_bound_resources_only_with_the_experiment) {
    if (!hasCompiler()) return;
    const bool saved = compilerSetGpuIcb(false);
    for (const char* name : {"gpu_icb_slots", "gpu_icb_stride"}) {
        auto bc = bitcodeOf(name);
        CHECK(!bc.empty());
        if (bc.empty()) continue;
        std::string why;
        compilerSetGpuIcb(false);
        CHECK(!compileAir(bc.data(),bc.size(),&why));
        compilerSetGpuIcb(true);
        auto k = checkAirKernel(name);
        CHECK(k);
        if (!k) continue;
        const bool compute = !strcmp(name, "gpu_icb_stride");
        const unsigned n = compute ? 4 : 2;
        const auto key = BinaryArchive::kernelKey(bc.data(),bc.size(),{});
        BinaryArchive archive;
        CHECK(archive.add(key,k.get(),nullptr));
        auto hit = archive.kernel(key);
        CHECK(hit);
        if (!hit) continue;
        auto it = std::find_if(hit->resources.begin(), hit->resources.end(),
            [](const Resource& r){ return r.typeName == "command_buffer"; });
        CHECK(it != hit->resources.end());
        if (it == hit->resources.end()) continue;
        const auto& plan = it->icbBindings;
        CHECK_EQ(plan.size(), compute ? 2u : 4u);
        if (plan.empty()) continue;
        Gpu gpu(std::make_unique<FakeGpu>());
        auto set = newBuffer(gpu,8,&why);
        auto icb = newBuffer(gpu,16+64*n,&why);
        auto left = newBuffer(gpu,64,&why);
        auto right = newBuffer(gpu,64,&why);
        CHECK(set && icb && left && right);
        if (!set || !icb || !left || !right) continue;
        auto words = static_cast<uint32_t*>(icb->contents());
        words[0] = n;
        words[1] = compute ? 32 : 1;
        *static_cast<uint64_t*>(set->contents()) = icb->gpuAddress();
        auto bind = [&](Buffer* src, uint64_t offset) {
            Bindings b;
            b.buffers.resize(4);
            b.buffers[3] = Binding{set.get(),0};
            b.buffers[1] = Binding{src,offset};
            b.buffers[2] = Binding{right.get(),8};
            std::vector<std::shared_ptr<const void>> kept;
            return bindArgumentBuffers(hit->resources,&b,&kept,&why);
        };
        CHECK(!bind(left.get(),4));  // an unprepared ICB is not a slot table
        CHECK(!icb->prepareSlotCommands(0,0));
        CHECK(icb->prepareSlotCommands(2,compute ? 0 : 3));
        CHECK(!icb->prepareSlotCommands(2,0));
        CHECK(!bind(nullptr,4));
        CHECK(!bind(icb.get(),4));
        CHECK(!bind(left.get(),compute ? 60 : 64));
        if (compute) CHECK(!bind(left.get(),2));
        {
            Gpu other(std::make_unique<FakeGpu>());
            auto foreign = newBuffer(other,64,&why);
            CHECK(foreign && !bind(foreign.get(),4));
        }
        std::vector<IcbSlotSource> row;
        CHECK(icb->slotBindings(n-1,row) && row.empty());
        CHECK(bind(left.get(),4));
        CHECK(bind(left.get(),4));
        CHECK(!bind(left.get(),12));
        CHECK(!icb->slotBindings(n,row));
        for (unsigned i = 0; i < n; ++i) {
            CHECK(icb->slotBindings(i,row));
            CHECK_EQ(row.size(),2u);
            if (row.size()!=2) continue;
            CHECK(row[0].index==(compute ? 0u : 1u) && !row[0].fragment);
            CHECK(row[1].index==(compute ? 1u : 2u) && row[1].fragment==!compute);
            if (compute) {
                CHECK(row[0].buffer==left && row[0].offset==4+4*i);
                CHECK(row[1].buffer==right && row[1].offset==8+4*i);
            } else {
                CHECK(row[0].buffer==(i ? right : left) && row[0].offset==(i ? 8u : 4u));
                CHECK(row[1].buffer==(i ? left : right) && row[1].offset==(i ? 4u : 8u));
            }
        }
        // A partial reset cannot replace the other slots' source. An
        // incompatible second slot may not publish the first one either.
        icb->resetSlots(0,1);
        CHECK(!bind(left.get(),12));
        CHECK(icb->slotBindings(0,row) && row.empty());
        CHECK(icb->slotBindings(n-1,row) && row.size()==2);
        auto old = row;
        icb->resetSlots(0,n);
        CHECK(bind(left.get(),12));
        CHECK(icb->slotBindings(0,row) && row.size()==2);
        if (!row.empty()) CHECK_EQ(row[0].offset,12u);
        std::weak_ptr<Buffer> lifetime = left;
        left.reset();
        row.clear();
        CHECK(!lifetime.expired());
        icb->resetSlots(0,n);
        CHECK(!lifetime.expired());
        old.clear();
        CHECK(lifetime.expired());
    }
    compilerSetGpuIcb(saved);
}

TEST(compiler_gpu_icb_indexed_commands) {
    if (!hasCompiler()) return;
    const bool saved = compilerSetGpuIcb(true);
    glsl_type_singleton_init_or_ref();
    for (unsigned width : {2u, 4u}) {
        const char* name = width == 2 ? "gpu_icb_index16" : "gpu_icb_index32";
        auto bc = bitcodeOf(name);
        CHECK(!bc.empty());
        if (bc.empty()) continue;
        std::string why;
        compilerSetGpuIcb(false);
        CHECK(!compileAir(bc.data(), bc.size(), &why));
        compilerSetGpuIcb(true);
        auto k = checkAirKernel(name);
        if (!k) continue;
        auto it = std::find_if(k->resources.begin(), k->resources.end(),
            [](const Resource& r) { return r.typeName == "command_buffer"; });
        CHECK(it != k->resources.end());
        if (it == k->resources.end()) continue;
        CHECK(it->argbufSet == 3 && it->icbIndexBinding == 1 && it->icbIndexWidth == width);
        checkIcbRecord(bc,true,4,2,3,width,it->index,12,width);
        checkIcbRecord(bc,true,4,2,1,width,it->index,12,width);
        checkIcbRecord(bc,true,4,2,3,width,it->index,11,width);
        checkIcbRecord(bc,true,4,2,3,width,it->index,12,6-width);
        checkIcbRecord(bc,true,4,2,4,width,it->index,16,width);
        checkIcbRecord(bc,true,4,1,3,width,it->index,12,width);
        checkIcbRecord(bc,true,4097,2,3,width,it->index,12,width);

        Gpu gpu(std::make_unique<FakeGpu>());
        auto set = newBuffer(gpu, 8, &why);
        auto dst = newBuffer(gpu, 16 + 4*64, &why);
        auto indices = newBuffer(gpu, 4 + 12*width, &why);
        CHECK(set && dst && indices);
        if (!set || !dst || !indices) continue;
        auto header = static_cast<uint32_t*>(dst->contents());
        header[0] = 4;
        header[1] = 2;
        *static_cast<uint64_t*>(set->contents()) = dst->gpuAddress();
        auto bind = [&](Buffer* index, uint64_t offset) {
            Bindings b;
            b.buffers.resize(4);
            b.buffers[3] = Binding{set.get(), 0};
            b.buffers[1] = Binding{index, offset};
            std::vector<std::shared_ptr<const void>> kept;
            return bindArgumentBuffers(k->resources, &b, &kept, &why);
        };
        CHECK(!bind(indices.get(), 4)); // ordinary buffer with forged header
        header[0] = 5;
        CHECK(!dst->prepareIndexedCommands());
        header[0] = 4;
        CHECK(dst->prepareIndexedCommands());
        {
            Gpu foreign(std::make_unique<FakeGpu>());
            auto other = newBuffer(foreign, 32, &why);
            CHECK(other && !dst->bindIndexStream(Binding{other.get(),0},width));
        }
        CHECK(!bind(nullptr, 0));
        CHECK(!bind(dst.get(), 0));
        CHECK(!bind(indices.get(), 2));
        CHECK(!bind(indices.get(), indices->length()));
        CHECK(!dst->indexStream().buffer);
        CHECK(bind(indices.get(), 4));
        CHECK(header[2] == 12 && header[3] == width);
        CHECK(!bind(set.get(), 0));
        CHECK(!bind(indices.get(), 0));
        CHECK(!dst->bindIndexStream(Binding{indices.get(),4}, 6-width));
        CHECK(bind(indices.get(), 4));
        std::weak_ptr<Buffer> lifetime = indices;
        indices.reset();
        CHECK(!lifetime.expired());
        auto held = dst->indexStream();
        dst.reset();
        CHECK(!lifetime.expired() && lifetime.lock() == held.buffer && held.width == width && held.offset == 4);
        held = {};
        CHECK(lifetime.expired());
    }
    glsl_type_singleton_decref();
    compilerSetGpuIcb(saved);
}

TEST(compiler_gpu_icb_index_stream_survives_kernel_cache_roundtrip) {
    if (!hasCompiler()) return;
    char dir[] = "/tmp/arcturus-engine-icb-XXXXXX";
    if (!mkdtemp(dir)) { CHECK(false); return; }
    const char* env = "ARCTURUS_ENGINE_CACHE";
    const bool saved = compilerSetGpuIcb(true);
    const bool had = getenv(env) != nullptr;
    const std::string old = had ? getenv(env) : "";
    setenv(env, dir, 1);
    std::string why;
    unsigned stages = 0, kernels = 0;
    for (unsigned width : {2u,4u}) {
        auto bc = bitcodeOf(width == 2 ? "gpu_icb_index16" : "gpu_icb_index32");
        CHECK(!bc.empty());
        if (bc.empty()) continue;
        const auto key = BinaryArchive::kernelKey(bc.data(),bc.size(),{});
        trimCompilerCaches(stages,kernels);
        CHECK(compileAir(bc.data(),bc.size(),&why,{},true));
        trimCompilerCaches(stages,kernels);
        // This has to be a disk hit even after BinaryArchive stopped consulting
        // the shared cache. Also round-trip the same resource through its own payload.
        static unsigned hits;
        hits = 0;
        setPhaseLog([](const char* s) { if (strstr(s, "status=hit")) ++hits; });
        auto disk = compileAir(bc.data(),bc.size(),&why,{},true);
        setPhaseLog(nullptr);
        CHECK_EQ(hits,1u);
        BinaryArchive archive;
        CHECK(disk && archive.add(key,disk.get(),nullptr));
        disk.reset();
        auto hit = archive.kernel(key);
        CHECK(hit);
        if (hit) {
            unsigned linked = 0;
            for (auto& r : hit->resources) if (r.typeName == "command_buffer") {
                CHECK(r.argbufSet==3 && r.icbIndexWidth==width && r.icbIndexBinding==1);
                ++linked;
            }
            CHECK_EQ(linked,1u);
        }
        CHECK_EQ(remove((std::string(dir)+key).c_str()),0);
    }
    CHECK_EQ(rmdir(dir),0);
    if (had) setenv(env,old.c_str(),1);
    else unsetenv(env);
    compilerSetGpuIcb(saved);
}

TEST(compiler_gpu_icb_inherited_commands) {
    const bool saved = compilerSetGpuIcb(false);
    glsl_type_singleton_init_or_ref();
    for (bool draw : {true, false}) {
        const char* name = draw ? "gpu_icb_draw" : "gpu_icb_groups";
        auto bc = bitcodeOf(name);
        CHECK(!bc.empty());
        if (bc.empty()) continue;
        std::string why;
        std::vector<std::pair<uint32_t, uint32_t>> layout;
        compilerSetGpuIcb(false);
        CHECK(!argumentBufferLayout(bc.data(), bc.size(), 3, &layout, &why));
        CHECK(!compileAir(bc.data(), bc.size(), &why));
        CHECK(why.find("air.command_buffer") != std::string::npos);
        compilerSetGpuIcb(true);
        CHECK(argumentBufferLayout(bc.data(), bc.size(), 3, &layout, &why));
        CHECK(layout.size() == 1 && layout[0].first == 7 && layout[0].second == 0);
        auto k = checkAirKernel(name);
        if (!k) continue;
        CHECK_EQ(k->kernel.numSsbos, 1u);
        CHECK_EQ(k->resources.size(), 1u);
        if (k->resources.empty()) continue;
        const Resource& res = k->resources.front();
        CHECK(res.kind == Resource::kDeviceBuffer && res.read && res.write && res.irWrite);
        CHECK(res.typeName == "command_buffer" && res.argbufSet == 3 && res.argbufOffset == 0);
        unsigned mask = draw ? 1 : 32, lane = draw ? 3 : 1;
        checkIcbRecord(bc, draw, 4, mask, lane);
        checkIcbRecord(bc, draw, 3, mask, lane);     // exactly one past
        checkIcbRecord(bc, draw, 5, mask, 2);        // wrong topology or local width
        checkIcbRecord(bc, draw, 4, mask, 0x80000003u);
        checkIcbRecord(bc, draw, 4, mask ^ 33, lane);
        checkIcbRecord(bc, draw, 4, 33, lane);
        checkIcbRecord(bc, draw, 0, mask, lane);
        checkIcbRecord(bc, draw, 4097, mask, lane);

        Gpu gpu(std::make_unique<FakeGpu>());
        auto set = newBuffer(gpu, 8, &why);
        auto dst = newBuffer(gpu, 16 + 64 * 4, &why);
        CHECK(set && dst);
        if (!set || !dst) continue;
        auto header = static_cast<uint32_t*>(dst->contents());
        auto bind = [&](uint64_t address, unsigned count, unsigned opcode) {
            *static_cast<uint64_t*>(set->contents()) = address;
            header[0] = count;
            header[1] = opcode;
            Bindings b;
            b.buffers.resize(4);
            b.buffers[3] = Binding{set.get(), 0};
            std::vector<std::shared_ptr<const void>> kept;
            if (!bindArgumentBuffers(k->resources, &b, &kept, &why)) return false;
            CHECK(b.buffers[0].buffer == dst.get() && b.buffers[0].offset == 0);
            return true;
        };
        CHECK(bind(dst->gpuAddress(), 4, mask));
        CHECK(!bind(dst->gpuAddress(), 5, mask));
        CHECK(!bind(dst->gpuAddress(), 0, mask));
        CHECK(!bind(dst->gpuAddress(), 4, 33));
        CHECK(!bind(dst->gpuAddress() + 1, 4, mask));
        CHECK(!bind(0, 4, mask));

        const std::string cmd = draw ? "reset_render_command" : "reset_compute_command";
        auto it = std::search(bc.begin(), bc.end(), cmd.begin(), cmd.end());
        CHECK(it != bc.end());
        if (it != bc.end()) {
            *it = 'X';
            CHECK(!compileAir(bc.data(), bc.size(), &why));
            CHECK(why.find("unsupported indirect command") != std::string::npos);
        }
    }
    glsl_type_singleton_decref();
    compilerSetGpuIcb(saved);
}
#endif

TEST(compiler_workgroup_barrier_keeps_room_for_an_indexed_local) {
    if (!hasCompiler()) return;
    auto k = checkAirKernel("barrier_array");
    if (!k) return;
    CHECK(k->kernel.localSizeVariable);
    if (ARCTURUS_ENGINE_CHIP == 650) CHECK(k->kernel.pvtmemSize >= 32 * 4);
}

// The eight per-process combinations share the cache directory. A process
// must neither use a peer's kernel nor unlink it at its next prune.
TEST(compiler_apple3_isolates_cache_generations_including_split_locals) {
    if (!hasCompiler()) return;
    char dir[] = "/tmp/arcturus-engine-apple3-XXXXXX";
    if (!mkdtemp(dir)) {
        CHECK(false);
        return;
    }
    const char* keys[] = {"ARCTURUS_ENGINE_SPLIT_LOCALS", "ARCTURUS_ENGINE_CACHE"};
    std::string saved[2];
    bool had[2] = {};
    for (unsigned i = 0; i < 2; ++i) {
        if (auto* value = getenv(keys[i])) {
            saved[i] = value;
            had[i] = true;
        }
    }
    const bool savedMode = compilerSetApple3(false);
    const bool savedIcb = compilerSetGpuIcb(false);
    setenv(keys[1], dir, 1);
    const bool savedIsam = compilerSetIsamSsbo(false);
    const unsigned combinations = ARCTURUS_ENGINE_CHIP == 650 ? 16u : 8u;
    std::vector<std::string> names(combinations);
    uint32_t generations[16] = {};
    for (unsigned i = 0; i < combinations; ++i) {
        compilerSetIsamSsbo(i & 8);
        compilerSetGpuIcb(i & 4);
        compilerSetApple3(i & 1);
        setenv(keys[0], i & 2 ? "1" : "0", 1);
        generations[i] = stageCacheGen();
        for (unsigned j = 0; j < i; ++j) CHECK(generations[i] != generations[j]);
        char basename[40];
        snprintf(basename, sizeof(basename), "/%08x-peertest.kernel", generations[i]);
        names[i] = std::string(dir) + basename;
        FILE* file = fopen(names[i].c_str(), "wb");
        CHECK(file);
        if (file) fclose(file);
    }
    CHECK_EQ(stageCachePrune(), 0u);
    for (const auto& path : names) CHECK_EQ(remove(path.c_str()), 0);
    CHECK_EQ(rmdir(dir), 0);
    for (unsigned i = 0; i < 2; ++i) {
        if (had[i]) setenv(keys[i], saved[i].c_str(), 1);
        else unsetenv(keys[i]);
    }
    compilerSetIsamSsbo(savedIsam);
    compilerSetApple3(savedMode);
    compilerSetGpuIcb(savedIcb);
}

#ifdef ARCTURUS_ENGINE_MESA
// Use the real AIR translation twice. ir3 must accept the dynamic kernel.
// Then substitute the input words in NIR and check every 64-bit store
// against host arithmetic, including operations spanning the dword seam.
TEST(compiler_apple3_integer_fields_cross_dwords_and_return_both_words) {
    if (!hasCompiler()) return;
    auto bc = bitcodeOf("apple3_int64");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    const bool saved = compilerSetApple3(true);
    auto k = checkAirKernel("apple3_int64");
    if (k) {
        CHECK_EQ(k->kernel.numSsbos, 1u);
        CHECK(k->listing.find("bfrev.b") != std::string::npos);
        CHECK(k->listing.find("stib.b.untyped") != std::string::npos);
    }
    compilerSetApple3(false);
    std::string why;
    CHECK(!compileAir(bc.data(), bc.size(), &why));
    CHECK(why.find("air.reverse_bits on 64-bit values requires the Apple3 option") != std::string::npos);
    compilerSetApple3(saved);

    constexpr uint64_t top = 1ull << 63;
    auto reverse = [](uint64_t x) {
        uint64_t r = 0;
        for (int i = 0; i < 64; ++i, x >>= 1) r = (r << 1) | (x & 1);
        return r;
    };
    glsl_type_singleton_init_or_ref();
    struct Case { uint64_t x, y; unsigned shift, off, bits; };
    for (Case c : {Case{top, top - 1, 0, 0, 64}, Case{~0ull, 0, 1, 64, 0},
                   Case{0x0123456789abcdefull, 0xfedcba9876543210ull, 31, 28, 12},
                   Case{0x9800ffff80000000ull, 0x0000000100000003ull, 32, 31, 33},
                   Case{0x8181818181818181ull, 0x9999999999999999ull, 33, 32, 32},
                   Case{top + 1, top + 3, 63, 63, 1}, Case{0xffffffffu, 1, 48, 0, 64},
                   Case{0x100000000ull, 1, 62, 16, 36}, Case{top + 3, 7, 51, 3, 60},
                   Case{top - 7, uint64_t(-13), 37, 0, 0}, Case{~0ull, top + 5, 45, 5, 47}}) {
        const auto [x, y, n, off, bits] = c;
        const uint64_t inputs[] = {x, y, n, off, bits};
        uint64_t mask = bits ? ~0ull >> (64 - bits) : 0;
        uint64_t u = bits ? (x >> off) & mask : 0;
        uint64_t s = bits && (u >> (bits - 1)) ? u | ~mask : u;
        uint64_t ins = bits ? (x & ~(mask << off)) | ((y & mask) << off) : x;
        uint64_t distance = (x ^ top) < (y ^ top) ? y - x : x - y;
        uint64_t arithmetic = x & top ? ~(~x >> n) : x >> n;
        const int64_t sx = int64_t(x), sy = int64_t(y);
        const uint64_t den = y ? y : 1;
        const int64_t sd = int64_t(den);
        const uint64_t hi = uint64_t((__uint128_t(x) * y) >> 64);
        const uint64_t shi = uint64_t(__uint128_t(__int128_t(sx) * sy) >> 64);
        const uint64_t expected[] = {reverse(x), u, s, ins, distance, x * y, x << n, x >> n, arithmetic,
                                     reverse(y), n ? (x << n) | (y >> (64 - n)) : x,
                                     n ? (x << (64 - n)) | (y >> n) : y,
                                     n ? (x << n) | (x >> (64 - n)) : x, y ? uint64_t(__builtin_clzll(y)) : 64u,
                                     x + y, x - y, shi, hi, uint64_t(sx / sd), uint64_t(sx % sd), x / den, x % den};
        void* mem = ralloc_context(nullptr);
        nir_shader_compiler_options compiler{};
        air_to_nir_options options{};
        options.apple3 = true;
        air_shader_info info{};
        const char* error = nullptr;
        auto* shader = air_to_nir(mem, bc.data(), bc.size(), nullptr, &options, &compiler, &info, &error);
        CHECK(shader);
        if (shader) {
            nir_lower_reg_intrinsics_to_ssa(shader);
            nir_opt_constant_folding(shader);
            nir_foreach_block(block, nir_shader_get_entrypoint(shader)) {
                nir_foreach_instr_safe(instr, block) {
                    if (instr->type != nir_instr_type_intrinsic) continue;
                    auto* in = nir_instr_as_intrinsic(instr);
                    if (in->intrinsic != nir_intrinsic_load_ssbo) continue;
                    CHECK_EQ(in->def.bit_size, 64u);
                    CHECK(nir_src_is_const(in->src[1]));
                    if (!nir_src_is_const(in->src[1])) continue;
                    auto off = nir_src_as_uint(in->src[1]);
                    CHECK(off % 8 == 0 && off < sizeof(inputs));
                    if (off >= sizeof(inputs)) continue;
                    auto b = nir_builder_at(nir_before_instr(instr));
                    nir_def_replace(&in->def, nir_imm_int64(&b, inputs[off / 8]));
                }
            }
            while (nir_opt_constant_folding(shader)) {}
            unsigned writes = 0;
            nir_foreach_block(block, nir_shader_get_entrypoint(shader)) {
                nir_foreach_instr(instr, block) {
                    if (instr->type != nir_instr_type_intrinsic) continue;
                    auto* in = nir_instr_as_intrinsic(instr);
                    if (in->intrinsic != nir_intrinsic_store_ssbo) continue;
                    CHECK_EQ(in->src[0].ssa->bit_size, 64u);
                    CHECK(nir_src_is_const(in->src[0]) && nir_src_is_const(in->src[2]));
                    if (!nir_src_is_const(in->src[0]) || !nir_src_is_const(in->src[2])) continue;
                    uint64_t offset = nir_src_as_uint(in->src[2]) - sizeof(inputs);
                    CHECK(offset % 8 == 0 && offset < sizeof(expected));
                    if (offset >= sizeof(expected)) continue;
                    CHECK_EQ(nir_src_as_uint(in->src[0]), expected[offset / 8]);
                    writes |= 1u << (offset / 8);
                }
            }
            CHECK_EQ(writes, (1u << (sizeof(expected) / 8)) - 1);
        }
        ralloc_free(mem);
    }
    glsl_type_singleton_decref();
}

// Run the same accesses through direct arguments and through a set with
// sparse Metal ids. Distinguish the selected descriptor from the face,
// direction, volume coordinate and depth aspect passed to that descriptor.
static void checkApple3TextureArrays(bool indirect) {
    const char* name = indirect ? "apple3_array_set" : "apple3_array_direct";
    auto bc = bitcodeOf(name);
    CHECK(!bc.empty());
    if (bc.empty()) return;
    const bool saved = compilerSetApple3(false);
    std::string why;
    CHECK(!compileAir(bc.data(), bc.size(), &why));
    compilerSetApple3(true);
    if (indirect) {
        std::vector<std::pair<uint32_t, uint32_t>> layout;
        const std::vector<std::pair<uint32_t, uint32_t>> expected = {
            {2,0}, {3,8}, {6,16}, {7,24}, {10,32}, {11,40}, {15,48}, {16,56}, {20,64}, {21,72}, {25,80}, {26,88}};
        CHECK(argumentBufferLayout(bc.data(), bc.size(), 4, &layout, &why));
        CHECK(layout == expected);
    }
    auto k = checkAirKernel(name);
    compilerSetApple3(saved);
    if (!k) return;
    CHECK_EQ(k->kernel.samplerMask, 3u);
    CHECK_EQ(k->kernel.numTextureSlots, 8u);
    constexpr uint8_t dims[] = {kTexDimCube, kTexDim3D, kTexDim2D, kTexDimCube, kTexDimCube};
    for (unsigned i = 0; i < 10; i++) {
        const auto& tx = k->kernel.textures[i];
        CHECK_EQ(tx.dim, dims[i / 2]);
        CHECK_EQ(tx.kind, i < 8 ? kTexSampled : kTexImage);
        CHECK(tx.read && !tx.write && !tx.isArray);
    }
    unsigned seen = 0;
    for (const auto& r : k->resources) {
        if (r.kind != Resource::kSampler && r.kind != Resource::kTexture && r.kind != Resource::kImage) continue;
        const unsigned pos = r.kind == Resource::kSampler ? r.index : 2 + r.index;
        CHECK(pos < 12);
        if (pos >= 12) continue;
        seen |= 1u << pos;
        CHECK_EQ(r.argbufSet, indirect ? 4u : ~0u);
        if (indirect) CHECK_EQ(r.argbufOffset, 8u * pos);
        CHECK(r.typeName.find("array<") == std::string::npos);
    }
    CHECK_EQ(seen, 4095u);

    if (indirect) {
        // Bind a nonzero offset into a set using real resource ids. The
        // image at the end must use its own word even after the samplers.
        Gpu gpu(std::make_unique<FakeGpu>());
        auto set = newBuffer(gpu, 112, &why);
        CHECK(set && set->contents());
        if (!set || !set->contents()) return;
        auto* words = static_cast<uint64_t*>(set->contents()) + 2;
        Sampler sm[2];
        SamplerDesc desc;
        for (unsigned i = 0; i < 2; ++i) {
            desc.sAddress = 2 * i;
            CHECK(makeSampler(desc, &sm[i], &why));
            words[i] = sm[i].id;
        }
        std::shared_ptr<Texture> textures[10];
        for (unsigned i = 0; i < 10; ++i) {
            TextureDesc td;
            td.type = dims[i / 2] == kTexDimCube ? TextureType::kCube :
                      dims[i / 2] == kTexDim3D ? TextureType::k3D : TextureType::k2D;
            td.depth = td.type == TextureType::kCube ? 6 : td.type == TextureType::k3D ? 2 : 1;
            textures[i] = Texture::make(gpu, td, &why);
            CHECK(textures[i]);
            if (!textures[i]) return;
            words[2 + i] = textures[i]->resourceId();
        }
        Bindings b;
        b.buffers.resize(5);
        b.buffers[4] = Binding{set.get(), 16};
        std::vector<std::shared_ptr<const void>> kept;
        CHECK(bindArgumentBuffers(k->resources, &b, &kept, &why));
        for (unsigned i = 0; i < 2; ++i)
            CHECK(b.samplers.size() > i && b.samplers[i] && b.samplers[i]->id == sm[i].id);
        for (unsigned i = 0; i < 10; ++i)
            CHECK(b.textures.size() > i && b.textures[i] == textures[i].get());
        b.buffers[4].offset += 8;
        CHECK(!bindArgumentBuffers(k->resources, &b, &kept, &why));
        CHECK(why.find("member at byte 88") != std::string::npos);
    }

    // Give each NIR instruction a distinct result and fold all the selects
    // for the four independent (texture, sampler) combinations.
    glsl_type_singleton_init_or_ref();
    for (int lane = 0; lane < 4; ++lane) {
        void* mem = ralloc_context(nullptr);
        nir_shader_compiler_options compiler{};
        air_to_nir_options options{};
        options.apple3 = true;
        air_shader_info info{};
        const char* error = nullptr;
        auto* shader = air_to_nir(mem, bc.data(), bc.size(), nullptr, &options, &compiler, &info, &error);
        CHECK(shader);
        if (shader) {
            nir_lower_reg_intrinsics_to_ssa(shader);
            unsigned samples = 0, reads = 0;
            std::vector<nir_intrinsic_instr*> stores;
            nir_foreach_block(block, nir_shader_get_entrypoint(shader)) {
                nir_foreach_instr_safe(instr, block) {
                    nir_builder b = nir_builder_at(nir_before_instr(instr));
                    if (instr->type == nir_instr_type_tex) {
                        auto* tx = nir_instr_as_tex(instr);
                        CHECK(!tx->is_array && nir_tex_instr_need_sampler(tx));
                        const float code = tx->texture_index + 16 * tx->sampler_index;
                        nir_def_rewrite_uses(&tx->def, nir_imm_vec4(&b, code, 0, 0, 0));
                        ++samples;
                    } else if (instr->type == nir_instr_type_intrinsic) {
                        auto* in = nir_instr_as_intrinsic(instr);
                        if (in->intrinsic == nir_intrinsic_load_global_invocation_id)
                            nir_def_rewrite_uses(&in->def, nir_imm_ivec3(&b, lane, 0, 0));
                        if (in->intrinsic == nir_intrinsic_store_ssbo) stores.push_back(in);
                        if (in->intrinsic == nir_intrinsic_image_load) {
                            CHECK(nir_src_is_const(in->src[0]));
                            if (!nir_src_is_const(in->src[0])) continue;
                            nir_def_rewrite_uses(&in->def, nir_imm_vec4(&b, nir_src_as_uint(in->src[0]), 0, 0, 0));
                            ++reads;
                        }
                    }
                }
            }
            CHECK_EQ(samples, 16u);
            CHECK_EQ(reads, 2u);
            while (nir_opt_constant_folding(shader)) {}
            const int i = lane & 1, j = 1 - i, s = (lane >> 1) * 16;
            const float want[] = {float(i+s), float(2+j+s), float(4+j+s), float(6+i+s), float(8+j)};
            CHECK_EQ(stores.size(), 5u);
            for (unsigned n = 0; n < stores.size() && n < 5; ++n) {
                CHECK(nir_src_is_const(stores[n]->src[0]));
                if (nir_src_is_const(stores[n]->src[0])) CHECK_EQ(nir_src_as_float(stores[n]->src[0]), want[n]);
            }
        }
        ralloc_free(mem);
    }
    glsl_type_singleton_decref();
}

TEST(compiler_apple3_texture_arrays_direct) { checkApple3TextureArrays(false); }
TEST(compiler_apple3_texture_arrays_in_argument_buffer) { checkApple3TextureArrays(true); }

// Corrupt only a metadata string. The LLVM type, its size and the
// location span remain those of a pair and must not admit three handles.
TEST(compiler_apple3_texture_arrays_refuse_malformed_descriptors) {
    const bool saved = compilerSetApple3(true);
    for (const char* name : {"apple3_array_direct", "apple3_array_set"}) {
        auto reject = [&](const std::string& from, const std::string& to, const char* reason) {
            auto bc = bitcodeOf(name);
            auto it = std::search(bc.begin(), bc.end(), from.begin(), from.end());
            CHECK(it != bc.end() && from.size() == to.size());
            if (it == bc.end() || from.size() != to.size()) return;
            std::copy(to.begin(), to.end(), it);
            std::string why;
            CHECK(!compileAir(bc.data(), bc.size(), &why));
            CHECK(why.find(reason) != std::string::npos);
        };
        const bool set = !strcmp(name, "apple3_array_set");
        reject("array<depthcube<float, sample>, 2>", "array<depthcube<float, sample>, 3>",
               set ? "invalid wrapped descriptor array" : "invalid type or binding count");
        reject("texture3d<float, sample>", "texture9d<float, sample>",
               set ? "descriptor chosen at run time" : "invalid type or binding count");
    }
    compilerSetApple3(saved);
}

// The two handles occupy the last two Metal image slots. Check declarations
// and the stores ir3 sees separately. A duplicated first handle would leave
// the second slot declared but unwritten.
TEST(compiler_apple3_direct_write_array_has_two_half_images) {
    const bool saved = compilerSetApple3(true);
    auto k = checkAirKernel("apple3_array_write");
    if (k) {
        CHECK_EQ(k->kernel.numTextureSlots, 0u);
        CHECK_EQ(k->kernel.numIbos, 32u);
        CHECK_EQ(k->resources.size(), 2u);
        for (unsigned i = 0; i < 2; ++i) {
            const auto& tx = k->kernel.textures[30 + i];
            CHECK_EQ(tx.kind, kTexImage);
            CHECK_EQ(tx.dim, kTexDim2D);
            CHECK_EQ(tx.element, kElemFloat);
            CHECK_EQ(tx.bits, 16u);
            CHECK(tx.write && !tx.read && !tx.isArray);
            if (i >= k->resources.size()) continue;
            const auto& r = k->resources[i];
            CHECK_EQ(r.index, 30 + i);
            CHECK(r.kind == Resource::kImage && r.write && !r.read);
            CHECK(r.typeName == "texture2d<half, write>");
        }

        // The dispatch must supply both image descriptors in Metal order.
        Gpu gpu(std::make_unique<FakeGpu>());
        TextureDesc td;
        td.format = PixelFormat::kRGBA16Float;
        td.usage = kTextureUsageWrite;
        std::string why;
        auto first = Texture::make(gpu, td, &why);
        auto second = Texture::make(gpu, td, &why);
        CHECK(first && second);
        if (first && second) {
            Bindings bindings;
            bindings.textures.resize(32);
            bindings.textures[30] = first.get();
            const uint32_t one[] = {1, 1, 1};
            alignas(64) uint8_t table[compute::kTableBytes] = {};
            auto encode = [&]() {
                pm4::Stream stream;
                return compute::encode(stream, k->kernel, one, one, bindings, nullptr, 0x10000, 0x20000, table, &why);
            };
            CHECK(!encode());
            CHECK(why.find("no texture bound at index 31") != std::string::npos);
            bindings.textures[31] = second.get();
            CHECK(encode());
            for (unsigned i : {30u, 31u}) {
                auto expected = bindings.textures[i]->storageDescriptor();
                CHECK(!memcmp(table + compute::kTableIbosAt + 64 * i, expected.dword, sizeof(expected.dword)));
            }
        }
    }

    compilerSetApple3(saved);
}

TEST(compiler_apple3_direct_write_array_refuses_unsafe_access) {
    const bool saved = compilerSetApple3(true);
    auto dynamic = bitcodeOf("apple3_array_write_dynamic");
    CHECK(!dynamic.empty());
    std::string why;
    CHECK(!compileAir(dynamic.data(), dynamic.size(), &why));
    CHECK(why.find("write texture array indexed at run time") != std::string::npos);
    for (const char* wrong : {"array<texture2d<half, write>, 3>", "array<texture2d<half, read >, 2>",
                              "array<texture2d<bool, write>, 2>"}) {
        auto bc = bitcodeOf("apple3_array_write");
        const std::string from = "array<texture2d<half, write>, 2>";
        auto it = std::search(bc.begin(), bc.end(), from.begin(), from.end());
        CHECK(it != bc.end() && from.size() == strlen(wrong));
        if (it == bc.end() || from.size() != strlen(wrong)) continue;
        std::copy_n(wrong, from.size(), it);
        why.clear();
        CHECK(!compileAir(bc.data(), bc.size(), &why));
        CHECK(why.find("direct array") != std::string::npos);
    }
    compilerSetApple3(saved);
}

// Evaluate the actual AIR lowering for all four pairs, not just its masks.
// Substitute a distinct constant for each (texture, sampler) instruction and
// lane id, then fold through the shader's selects to the stored float.
TEST(compiler_apple3_direct_arrays_choose_the_texel_and_sampler_independently) {
    auto bc = bitcodeOf("apple3_arrays");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    const bool saved = compilerSetApple3(true);
    auto k = checkAirKernel("apple3_arrays");
    compilerSetApple3(saved);
    if (k) {
        CHECK_EQ(k->kernel.samplerMask, (1u << 5) | (1u << 6));
        CHECK_EQ(k->kernel.numTextureSlots, 5u);
        for (unsigned t : {3u, 4u}) {
            CHECK_EQ(k->kernel.textures[t].kind, kTexSampled);
            CHECK_EQ(k->kernel.textures[t].isArray, 0u);
        }
    }

    glsl_type_singleton_init_or_ref();
    void* mem = ralloc_context(nullptr);
    for (int lane = -1; lane < 4; lane++) {
        nir_shader_compiler_options compiler{};
        air_to_nir_options options{};
        options.apple3 = lane >= 0;
        air_shader_info info{};
        const char* error = nullptr;
        nir_shader* shader = air_to_nir(mem, bc.data(), bc.size(), nullptr, &options, &compiler, &info, &error);
        if (lane < 0) {
            CHECK(!shader);
            continue;
        }
        CHECK(shader != nullptr);
        if (!shader) {
            std::printf("       arrays: %s\\n", error ? error : "no shader");
            continue;
        }
        nir_lower_reg_intrinsics_to_ssa(shader);
        unsigned samples = 0, reads = 0;
        nir_intrinsic_instr* store = nullptr;
        nir_foreach_block(block, nir_shader_get_entrypoint(shader)) {
            nir_foreach_instr_safe(instr, block) {
                nir_builder b = nir_builder_at(nir_before_instr(instr));
                if (instr->type == nir_instr_type_intrinsic) {
                    auto* in = nir_instr_as_intrinsic(instr);
                    if (in->intrinsic == nir_intrinsic_load_global_invocation_id)
                        nir_def_rewrite_uses(&in->def, nir_imm_ivec3(&b, lane, 0, 0));
                    if (in->intrinsic == nir_intrinsic_store_ssbo) store = in;
                } else if (instr->type == nir_instr_type_tex) {
                    auto* tx = nir_instr_as_tex(instr);
                    const bool sample = nir_tex_instr_need_sampler(tx);
                    if (sample) ++samples;
                    else ++reads;
                    const float code = tx->texture_index + (sample ? 8 * tx->sampler_index : 0);
                    nir_def_rewrite_uses(&tx->def, nir_imm_vec4(&b, code, 0, 0, 0));
                }
            }
        }
        CHECK_EQ(samples, 4u);
        CHECK_EQ(reads, 2u);
        while (nir_opt_constant_folding(shader)) {}
        CHECK(store && nir_src_is_const(store->src[0]));
        if (store && nir_src_is_const(store->src[0])) {
            const int want = (3 + (lane & 1) + 8 * (5 + (lane >> 1))) * 64 + 4 - (lane & 1);
            CHECK_EQ(nir_src_as_float(store->src[0]), float(want));
        }
    }
    ralloc_free(mem);
    glsl_type_singleton_decref();
}
#endif

TEST(compiler_narrow_count_id) {
    if (hasCompiler()) checkAirKernel("narrow_count_id");
}

TEST(compiler_bswap_id) {
    if (hasCompiler()) checkAirKernel("bswap_id");
}

TEST(compiler_simd_reduce_id) {
    if (hasCompiler()) checkAirKernel("simd_reduce_id");
}

TEST(compiler_quad_lane_id) {
    if (hasCompiler()) checkAirKernel("quad_lane_id");
}

// a struct of a texture and numbers handed by reference to a function called twice: the second call reads what the first
// one wrote (its numbers were kept as values once, the 1 it adds lost; then as variables, a value of the first call's
// function used in the second's)
TEST(compiler_slot_copy_id) {
    if (hasCompiler()) checkAirKernel("slot_copy_id");
}

TEST(compiler_more_functions_id) {
    if (hasCompiler()) checkAirKernel("more_functions_id");
}

TEST(compiler_simd_window_id) {
    if (hasCompiler()) checkAirKernel("simd_window_id");
}

TEST(compiler_simd_vote_id) {
    if (!hasCompiler()) return;
    auto k = checkAirKernel("simd_vote_id");
    if (!k) return;
    CHECK(!k->kernel.doubleThreadsize);
    CHECK(k->listing.find("movmsk.w64") != std::string::npos);
}

TEST(compiler_quad_broadcast_id) {
    if (!hasCompiler()) return;
    auto k = checkAirKernel("quad_broadcast_id");
    if (k) CHECK(k->listing.find("quad_shuffle.brcst") == std::string::npos);
}

// Two 192 B tables do not fit as one scratch frame. The independent
// version can keep each in registers. A select between them must still
// use one address space. Reuse the module under both settings to exercise
// the kept translation and the compiled-stage cache, including pruning.
TEST(compiler_split_local_arrays_isolates_its_cache_and_preserves_pointer_merges) {
    if (!hasCompiler()) return;
    const auto arrays = bitcodeOf("tri_local_arrays_fs"), alias = bitcodeOf("tri_local_alias_fs");
    CHECK(!arrays.empty() && !alias.empty());
    if (arrays.empty() || alias.empty()) return;
    char base[] = "/tmp/arcturus-engine-local-arrays-XXXXXX";
    if (!mkdtemp(base)) {
        CHECK(false);
        return;
    }

    const char* flag = "ARCTURUS_ENGINE_SPLIT_LOCALS";
    const char* env = getenv(flag);
    const std::string saved = env ? env : "";
    setenv("ARCTURUS_ENGINE_CACHE", base, 1);
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    unsetenv(flag);
    std::string why;
    KnownBuffer known;
    known.bytes = {1, 2, 3, 4};
    auto table = [&] { return compileStage(arrays.data(), arrays.size(), &why, {}, 0, &known); };
    auto merged = [&] { return compileStage(alias.data(), alias.size(), &why); };
    auto lookup = [&] { return compileStageCached(arrays.data(), arrays.size(), {}, 0, &known); };
    uint32_t generation = stageCacheGen();
    auto old = table(), oldAlias = merged();
    CHECK(old && old->stage.k.pvtmemSize && oldAlias && oldAlias->stage.k.pvtmemSize);
    setenv(flag, "1", 1);
    CHECK(stageCacheGen() != generation);
    CHECK(!lookup());
    auto split = table(), splitAlias = merged();
    CHECK(split && split->stage.k.pvtmemSize == 0);
    CHECK(splitAlias && oldAlias && splitAlias->words == oldAlias->words);
    CHECK_EQ(stageCachePrune(), 0u);
    auto warm = lookup();
    CHECK(warm && split && warm->words == split->words);
    unsetenv(flag);
    auto back = lookup();
    CHECK(back && old && back->words == old->words);
    if (env) setenv(flag, saved.c_str(), 1);
    unsetenv("ARCTURUS_ENGINE_CACHE");
    if (DIR* dir = opendir(base)) {
        while (dirent* e = readdir(dir)) {
            if (e->d_name[0] != '.') remove((std::string(base) + "/" + e->d_name).c_str());
        }
        closedir(dir);
    }
    rmdir(base);
}

// A wrapped index and a bit-scaled index should produce the same
// instructions as their reduced forms. Sparse masks and larger factors
// admit counterexamples, so those pairs must remain distinct.
TEST(compiler_split_local_indices_preserve_carries_and_multi_bit_products) {
    if (!hasCompiler()) return;
    const auto bc = bitcodeOf("tri_local_indices_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    const char* flag = "ARCTURUS_ENGINE_SPLIT_LOCALS";
    const char* env = getenv(flag);
    const std::string saved = env ? env : "";
    setenv(flag, "1", 1);
    auto code = [&](uint32_t offset, uint32_t mask, uint32_t bits, uint32_t reference) {
        std::string why;
        auto s = compileStage(bc.data(), bc.size(), &why, {{0, offset}, {1, mask}, {2, bits}, {3, reference}});
        CHECK(s && !s->stage.k.pvtmemSize);
        if (!s) std::printf("       local indices: %s\n", why.c_str());
        return s ? s->words : std::vector<uint32_t>{};
    };
    auto reduced = code(1, 3, 1, 1);
    CHECK(!reduced.empty());
    CHECK(code(5, 3, 1, 1) == reduced);
    CHECK(code(1, 3, 1, 0) == reduced);
    CHECK(code(0xfffffffdu, 3, 1, 0) == reduced);
    CHECK(code(2, 5, 1, 0) != code(0, 5, 1, 0));  // x=2 gives 4 and 0
    CHECK(code(1, 3, 3, 0) != code(1, 3, 3, 1));  // y=2 gives 12 and 6
    if (env) setenv(flag, saved.c_str(), 1);
    else unsetenv(flag);
}

// Circular indices with a known initial range and a bounded dynamic
// step only need one subtraction. Check that the proof rejects a larger
// step, a different seed range and a non-equivalent second subtraction.
TEST(compiler_split_local_wrap_requires_a_bounded_recurrence) {
    if (!hasCompiler()) return;
    const auto bc = bitcodeOf("tri_local_wrap_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    const char* flag = "ARCTURUS_ENGINE_SPLIT_LOCALS";
    const char* env = getenv(flag);
    const std::string saved = env ? env : "";
    setenv(flag, "1", 1);
    auto code = [&](uint32_t step, uint32_t seed, uint32_t threshold, uint32_t once) {
        std::string why;
        auto s = compileStage(bc.data(), bc.size(), &why, {{0, step}, {1, seed}, {2, threshold}, {3, once ? 0u : 0u - 9u}});
        CHECK(s && !s->stage.k.pvtmemSize);
        if (!s) std::printf("       local wrap: %s\n", why.c_str());
        return s ? s->words : std::vector<uint32_t>{};
    };
    auto once = code(7, 9, 8, 1);
    CHECK(!once.empty());
    CHECK(code(7, 9, 8, 0) == once);  // start < 9, max step 7 + 2
    CHECK(code(8, 9, 8, 0) != code(8, 9, 8, 1));    // 8 + 10 = 18
    CHECK(code(7, 10, 8, 0) != code(7, 10, 8, 1));  // 9 + 9 = 18
    CHECK(code(7, 9, 7, 0) != once);  // a result of 8 must change
    if (env) setenv(flag, saved.c_str(), 1);
    else unsetenv(flag);
}

// Run the 8x8 float, half, origin, transpose and initializer paths through
// ir3. The pipeline must expose the same 32 lanes that its AIR reads.
TEST(compiler_simd_matrix_id) {
    if (!hasCompiler()) return;
    auto k = checkAirKernel("simd_matrix_id");
    if (k) {
        CHECK(k->matrix32);
        CHECK_EQ(k->resources.size(), size_t(8));
    }
    auto checkWidth = [](const char* entry, unsigned width) {
        auto bc = bitcodeOf(entry);
        CHECK(!bc.empty());
        if (bc.empty()) return;
        auto* obj = arcturus_engine_kernel_compile_bitcode(bc.data(), bc.size());
        CHECK(obj != nullptr);
        if (!obj) return;
        CHECK_EQ(arcturus_engine_kernel_execution_width(obj), width);
        arcturus_engine_kernel_free(obj);
    };
    checkWidth("simd_matrix_id", 32);
    checkWidth("fill_id", 64);
}

// Both AIR layouts address the same elements for a padded subregion,
// transposed loads and stores, and normal half and float matrices.
TEST(compiler_simd_matrix_element_strides) {
    if (!hasCompiler()) return;
    auto old = checkAirKernel("simd_matrix_id");
    auto steps = checkAirKernel("simd_matrix_steps");
    CHECK(steps && steps->matrix32);
    CHECK(old && steps && old->words == steps->words);
}

// Report the actual dimensions before asking NIR for an origin channel.
TEST(compiler_simd_matrix_rejects_scalar_origin) {
    if (!hasCompiler()) return;
    auto bc = bitcodeOf("simd_matrix_bad_origin");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    CHECK(!compileAir(bc.data(), bc.size(), &why));
    CHECK(why.find("invalid SIMD-group matrix load arguments") != std::string::npos);
    CHECK(why.find("origin=1x64") != std::string::npos);
}

// A native full-wave reduction must not silently combine two 8x8 tiles.
TEST(compiler_simd_matrix_refuses_mixed_width) {
    if (!hasCompiler()) return;
    auto bc = bitcodeOf("simd_matrix_mixed");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    CHECK(!compileAir(bc.data(), bc.size(), &why));
    CHECK(why.find("together with a 32-lane SIMD-group matrix") != std::string::npos);
}

// A word taken apart into its bytes and put back (bitcast 1 x 32 bits <-> 4 x 8), as mediaserverd's image kernels do:
// the front end refused it and MPS aborted mediaserverd on the refusal, in a loop. It compiles now, through ir3 too.
// simd_is_uniform (air.is_uniform, mediaserverd's CNN kernels): the front end refused it and MPS aborted the
// process. It compiles through ir3 as a vote now; the probe runs it on the GPU.
TEST(a_kernel_asking_whether_a_value_is_uniform_compiles) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> bc = bitcodeOf("uniform_id");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    auto k = compileAir(bc.data(), bc.size(), &why, {});
    CHECK(k != nullptr);
    if (k == nullptr) std::printf("       %s\n", why.c_str());
}

// pack_float_to_unorm4x8 over a half4 (air.pack.unorm4x8.v4f16, VideoToolbox's scaler that the live wallpaper runs):
// refused by the front end until now, and ir3 lowers the pack itself; the probe runs it on the GPU.
TEST(a_kernel_packing_halves_into_bytes_compiles) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> bc = bitcodeOf("pack_id");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    auto k = compileAir(bc.data(), bc.size(), &why, {});
    CHECK(k != nullptr);
    if (k == nullptr) std::printf("       %s\n", why.c_str());
}

// a pointer split into a phi per path, each undef over the other's edge (MPS's cnnConvArray_*, which took mediaserverd
// down): the undef is no resource of its own, so the phi is its one defined operand; the probe runs it on the GPU.
TEST(a_kernel_whose_pointer_phis_are_undef_over_an_edge_compiles) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> bc = bitcodeOf("undef_phi_id");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    auto k = compileAir(bc.data(), bc.size(), &why, {});
    CHECK(k != nullptr);
    if (k == nullptr) std::printf("       %s\n", why.c_str());
}

// an output declared and never written, ahead of the position (hole_vs, as Resident Evil 4's VSGUI): a hole in ir3's
// output table, slot 0 and no register, which is not the position and not an output to link
TEST(an_unwritten_output_is_not_the_position) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> bc = bitcodeOf("hole_vs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    auto s = compileStage(bc.data(), bc.size(), &why);
    CHECK(s != nullptr);
    if (s == nullptr) {
        std::printf("       %s\n", why.c_str());
        return;
    }
    CHECK(s->stage.positionRegid != a6xx::kRegidNone);
    CHECK_EQ(s->stage.numOutputs, 2u);
    for (uint32_t i = 0; i < s->stage.numOutputs; i++) CHECK(s->stage.outputs[i].regid != a6xx::kRegidNone);
}

// ten constant buffers read at known offsets: ten pushed ranges, past the eight a Kernel held (Resident Evil 4's
// tonemap pushes 11); every one of them kept, with the buffer it comes from
TEST(a_kernel_pushing_ten_constant_ranges_compiles) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> bc = bitcodeOf("many_ubo_id");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    auto k = compileAir(bc.data(), bc.size(), &why, {});
    CHECK(k != nullptr);
    if (k == nullptr) {
        std::printf("       %s\n", why.c_str());
        return;
    }
    CHECK_EQ(k->kernel.numUboRanges, 10u);
    uint32_t seen = 0;
    for (uint32_t i = 0; i < k->kernel.numUboRanges; i++) seen |= 1u << k->kernel.uboRanges[i].block;
    CHECK_EQ(seen, 0x7feu);   // buffers 1 to 10
}

// a SIMD-group ballot (Resident Evil 4's culling passes elect a lane with one): refused by the front end until the
// group's width was the driver's to promise; the probe checks the mask on the GPU
TEST(a_kernel_taking_a_ballot_compiles) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> bc = bitcodeOf("ballot_id");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    auto k = compileAir(bc.data(), bc.size(), &why, {});
    CHECK(k != nullptr);
    if (k == nullptr) std::printf("       %s\n", why.c_str());
}

// [[thread_execution_width]] as a kernel input (Resident Evil 4's mainCS): the SIMD-group's width; the probe checks 64
TEST(a_kernel_taking_its_execution_width_compiles) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> bc = bitcodeOf("width_id");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    auto k = compileAir(bc.data(), bc.size(), &why, {});
    CHECK(k != nullptr);
    if (k == nullptr) std::printf("       %s\n", why.c_str());
}

// a fragment stage writing [[depth(any)]] (Resident Evil 4's CopyDepthPS): its depth has a register of its own, and the
// stage links with a vertex stage, where it was refused as a depth this did not serve
TEST(a_fragment_stage_writing_depth_compiles_and_links) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> f = bitcodeOf("depth_fs"), v = bitcodeOf("tri_pos_vs");
    CHECK(!f.empty() && !v.empty());
    if (f.empty() || v.empty()) return;
    std::string why;
    std::shared_ptr<CompiledStage> fs = compileStage(f.data(), f.size(), &why), vs = compileStage(v.data(), v.size(), &why);
    CHECK(fs != nullptr && vs != nullptr);
    if (fs == nullptr || vs == nullptr) {
        std::printf("       %s\n", why.c_str());
        return;
    }
    CHECK(fs->stage.depthRegid != a6xx::kRegidNone);
    CHECK(linkProgram(vs, fs, PixelFormat::kRGBA8Unorm, &why) != nullptr);
}

// a second source colour, [[color(0), index(1)]] (Resident Evil 4's dual-source blends): ir3 takes it as DATA1 and
// marks the stage dual-source, the second colour has a register, and the stage links
TEST(a_dual_source_fragment_stage_compiles_and_links) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> f = bitcodeOf("dual_fs"), v = bitcodeOf("tri_color_vs");
    CHECK(!f.empty() && !v.empty());
    if (f.empty() || v.empty()) return;
    std::string why;
    std::shared_ptr<CompiledStage> fs = compileStage(f.data(), f.size(), &why), vs = compileStage(v.data(), v.size(), &why);
    CHECK(fs != nullptr && vs != nullptr);
    if (fs == nullptr || vs == nullptr) {
        std::printf("       %s\n", why.c_str());
        return;
    }
    CHECK(fs->stage.dualSrcBlend != 0);
    CHECK(fs->stage.colorRegid[0] != a6xx::kRegidNone && fs->stage.colorRegid[1] != a6xx::kRegidNone);
    CHECK(linkProgram(vs, fs, PixelFormat::kRGBA8Unorm, &why) != nullptr);
}

TEST(a_kernel_taking_a_word_into_bytes_compiles) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: bytes_id did not run)\n");
        return;
    }
    std::vector<uint8_t> bc = bitcodeOf("bytes_id");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    auto k = compileAir(bc.data(), bc.size(), &why, {});
    CHECK(k != nullptr);
    if (k == nullptr) std::printf("       %s\n", why.c_str());
}

// What MTLFunction's -newArgumentEncoderWithBufferIndex: is answered with: argbuf_res's set at [[buffer(0)]] has
// four members, ids 0 to 3, eight bytes apart from 0 (the module's air.struct_type_info). There is no set at
// [[buffer(1)]] -- the function's other buffers are the set's own members, not sets -- and that is refused by name,
// as an index Metal would answer with its assertion. Before this, every such call aborted Resident Evil 4.
// The same layout asked from eight threads at once while kernels compile on them too, as Resident Evil 4 does: every
// answer the single-threaded one. The front end and ir3's compiler object are not reentrant; the layout once ran
// outside the compilers' lock and came back with members missing and set numbers made of garbage.
TEST(argument_buffer_layouts_and_compiles_on_many_threads_agree) {
    if (!hasCompiler()) return;
    std::vector<uint8_t> bc = bitcodeOf("argbuf_res"), k = bitcodeOf("fill_id");
    CHECK(!bc.empty() && !k.empty());
    if (bc.empty() || k.empty()) return;
    const std::vector<std::pair<uint32_t, uint32_t>> want = {{0, 0}, {1, 8}, {2, 16}, {3, 24}};
    std::atomic<unsigned> wrong{0}, compiled{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; i++) {
        threads.emplace_back([&, i] {
            for (int j = 0; j < 12; j++) {
                if ((i + j) % 3 == 0) {
                    std::string why;
                    if (compileAir(k.data(), k.size(), &why, {}) != nullptr) compiled++;
                    continue;
                }
                std::vector<std::pair<uint32_t, uint32_t>> members;
                std::string why;
                if (!argumentBufferLayout(bc.data(), bc.size(), 0, &members, &why) || members != want) wrong++;
            }
        });
    }
    for (auto& t : threads) t.join();
    CHECK_EQ(wrong.load(), 0u);
    CHECK_EQ(compiled.load(), 32u);
}

TEST(the_layout_of_an_argument_buffer_comes_from_the_metadata) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: argument buffer layouts did not run)\n");
        return;
    }
    std::vector<uint8_t> bc = bitcodeOf("argbuf_res");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::vector<std::pair<uint32_t, uint32_t>> members;
    std::string why;
    CHECK(argumentBufferLayout(bc.data(), bc.size(), 0, &members, &why));
    const std::vector<std::pair<uint32_t, uint32_t>> want = {{0, 0}, {1, 8}, {2, 16}, {3, 24}};
    CHECK(members == want);
    CHECK(!argumentBufferLayout(bc.data(), bc.size(), 1, &members, &why));
    expectRefusal(why, "argbuf_res has no argument buffer at buffer index 1 (its sets: [0]; 4 resources read)");
    // the C API, with arrays shorter than the set: the count says so
    unsigned ids[2] = {9, 9}, offsets[2] = {9, 9};
    CHECK_EQ(arcturus_engine_argument_buffer_layout(bc.data(), bc.size(), 0, ids, offsets, 2), 4);
    CHECK(ids[0] == 0 && ids[1] == 1 && offsets[0] == 0 && offsets[1] == 8);
    CHECK_EQ(arcturus_engine_argument_buffer_layout(bc.data(), bc.size(), 1, ids, offsets, 2), -1);
}

// Argument buffers: argbuf_res takes its output buffer, a sampler and two textures as the members of one set at
// [[buffer(0)]]. The set holds the output's GPU address and the sampler's and textures' resource ids, eight bytes a
// member; bindArgumentBuffers puts each at the index the front end allocated -- the output at buffer 0, which is also
// the set's own Metal index, so the set has to be read from the bindings as given. Twins: the two texture words
// swapped bind the textures swapped; a zero word leaves its slot empty (not the set); a set not bound is refused.
TEST(argument_buffer_members_are_bound_from_the_words_in_their_set) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: argument buffers did not run)\n");
        return;
    }
    auto k = compareWithFixture("argbuf_res", kernels::argbuf_res_air, "argbuf_res", "isam");
    if (!k) return;
    Gpu gpu(std::make_unique<FakeGpu>());
    std::string why;
    auto set = newBuffer(gpu, 64, &why);
    auto out = newBuffer(gpu, 4096, &why);
    TextureDesc td;
    td.format = PixelFormat::kR32Float;
    td.width = td.height = 4;
    auto t0 = Texture::make(gpu, td, &why), t1 = Texture::make(gpu, td, &why);
    Sampler s;
    CHECK(makeSampler(SamplerDesc{}, &s, &why));
    CHECK(set != nullptr && out != nullptr && t0 != nullptr && t1 != nullptr);
    if (set == nullptr || out == nullptr || t0 == nullptr || t1 == nullptr) return;
    uint64_t* w = static_cast<uint64_t*>(set->contents());
    auto encode = [&](uint64_t a, uint64_t b, uint64_t c, uint64_t d) { w[0] = a; w[1] = b; w[2] = c; w[3] = d; };
    auto resolve = [&](Bindings* b, std::string* err) {
        b->buffers = {Binding{set.get(), 0}};
        std::vector<std::shared_ptr<const void>> kept;
        return bindArgumentBuffers(k->resources, b, &kept, err);
    };
    encode(out->gpuAddress() + 64, s.id, t0->resourceId(), t1->resourceId());
    Bindings b;
    CHECK(resolve(&b, &why));
    CHECK(b.buffers.size() >= 1 && b.buffers[0].buffer == out.get() && b.buffers[0].offset == 64);
    CHECK(b.textures.size() >= 2 && b.textures[0] == t0.get() && b.textures[1] == t1.get());
    CHECK(b.samplers.size() >= 1 && b.samplers[0] != nullptr && memcmp(b.samplers[0]->words, s.words, 16) == 0);
    encode(out->gpuAddress(), s.id, t1->resourceId(), t0->resourceId());
    Bindings swapped;
    CHECK(resolve(&swapped, &why));
    CHECK(swapped.textures.size() >= 2 && swapped.textures[0] == t1.get() && swapped.textures[1] == t0.get());
    encode(0, s.id, t0->resourceId(), t1->resourceId());
    Bindings none;
    CHECK(resolve(&none, &why));
    CHECK(none.buffers[0].buffer == nullptr);   // emptied: not the set bound at the same index
    Bindings unbound;
    std::vector<std::shared_ptr<const void>> kept;
    CHECK(!bindArgumentBuffers(k->resources, &unbound, &kept, &why));
    CHECK(why.find("argument buffer 0") != std::string::npos);
}

// compileStage's second compilation without ir3's preamble is taken only when it spills less, or as little with fewer
// registers: CoreAnimation's uber shader's numbers, and the ties and losses that keep the first
// A stage compiled for what its constant buffer holds (KnownBuffer): tri_cflat_fs returns the float4 at [[buffer(0)]];
// compiled for 0.25, 0.5, 0.75, 1 it reads no constant at all and writes those four, while the same function compiled
// without the bytes reads them from c0. Bytes too short for the read leave the read in place.
TEST(a_stage_compiled_for_its_constant_buffer_reads_none_of_it) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: the constant buffer's known reads did not run)\n");
        return;
    }
    std::vector<uint8_t> bc = bitcodeOf("tri_cflat_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    const float c[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    KnownBuffer known;
    known.binding = 0;
    known.bytes.assign(reinterpret_cast<const uint8_t*>(c), reinterpret_cast<const uint8_t*>(c) + 16);
    std::string why;
    auto generic = compileStage(bc.data(), bc.size(), &why);
    auto folded = compileStage(bc.data(), bc.size(), &why, {}, 0, &known);
    CHECK(generic != nullptr && folded != nullptr);
    if (generic == nullptr || folded == nullptr) return;
    CHECK(generic->listing.find("c0.x") != std::string::npos);
    CHECK(folded->listing.find("c0.") == std::string::npos);
    CHECK_EQ(folded->stage.k.constlen, 0u);
    CHECK(folded->listing.find("0x3e800000") != std::string::npos || folded->listing.find("0.250000") != std::string::npos);
    // (the twin: twelve bytes do not hold the float4, so it is read as before)
    known.bytes.resize(12);
    auto partial = compileStage(bc.data(), bc.size(), &why, {}, 0, &known);
    CHECK(partial != nullptr && partial->listing.find("c0.x") != std::string::npos);
    // (another binding's bytes are not this buffer's)
    known.bytes.assign(reinterpret_cast<const uint8_t*>(c), reinterpret_cast<const uint8_t*>(c) + 16);
    known.binding = 1;
    auto other = compileStage(bc.data(), bc.size(), &why, {}, 0, &known);
    CHECK(other != nullptr && other->listing.find("c0.x") != std::string::npos);
}

TEST(same_probe_reads_colour_and_control_bytes_but_never_counts_padding_or_dynamic_loads) {
    if (!hasCompiler()) return;
    const auto loop = bitcodeOf("tri_cloop_fs"), dynamic = bitcodeOf("tri_upos_vs");
    CHECK(!loop.empty() && !dynamic.empty());
    if (loop.empty() || dynamic.empty()) return;
    std::string why;
    setSameProbe(true);
    auto fs = compileStage(loop.data(), loop.size(), &why);
    auto vs = compileStage(dynamic.data(), dynamic.size(), &why);
    // Specialize away only the loop bound. Its colour remains an input.
    KnownBuffer known;
    known.bytes.resize(32);
    known.fold.resize(32);
    known.bytes[0] = 3;
    std::fill_n(known.fold.begin(), 4, 1);
    auto folded = compileStage(loop.data(), loop.size(), &why, {}, 0, &known);
    setSameProbe(false);
    CHECK(vs && vs->same && !vs->same->known);
    const SameStage* s = fs ? fs->same : nullptr;
    CHECK(s && s->known && !s->key.empty() && s->wide.size() == 1 && s->narrow.size() == 2);
    if (s && s->wide.size() == 1 && s->narrow.size() == 2) {
        CHECK(!s->wide[0].binding && !s->wide[0].offset && s->wide[0].size == 32);
        CHECK(!s->narrow[0].binding && !s->narrow[0].offset && s->narrow[0].size == 4);
        CHECK(!s->narrow[1].binding && s->narrow[1].offset == 16 && s->narrow[1].size == 16);
    }
    const SameStage* after = folded ? folded->same : nullptr;
    CHECK(s && after && after->known && after->key != s->key && after->narrow.size() == 1 &&
          after->narrow[0].offset == 16 && after->narrow[0].size == 16);
}

TEST(same_probe_specializations_are_stable_after_link_and_include_function_constants) {
    if (!hasCompiler()) return;
    const auto vertex = bitcodeOf("tri_flat_vs"), fragment = bitcodeOf("tri_fc_fs");
    CHECK(!vertex.empty() && !fragment.empty());
    if (vertex.empty() || fragment.empty()) return;
    std::string why;
    setSameProbe(true);
    auto vs = compileStage(vertex.data(), vertex.size(), &why);
    auto first = compileStage(fragment.data(), fragment.size(), &why, {{0, 7}, {1, 1}});
    auto second = compileStage(fragment.data(), fragment.size(), &why, {{0, 8}, {1, 1}});
    auto again = compileStage(fragment.data(), fragment.size(), &why, {{0, 7}, {1, 1}});
    setSameProbe(false);
    CHECK(first && second && again && first->same && second->same && first->name == second->name &&
          first->same->key != second->same->key && first->same == again->same);
    if (!vs || !first) { CHECK(false); return; }
    auto linked = linkProgram(std::move(vs), std::move(first), PixelFormat::kRGBA8Unorm, &why);
    CHECK(linked && linked->program.sameVs && linked->program.sameFs);
    if (!linked) return;
    const SameStage *v = linked->program.sameVs, *f = linked->program.sameFs;
    linked.reset();
    CHECK(v && f && v->known && f->known && v->key != f->key && !v->key.empty() && !f->key.empty());
    CHECK(v && f && v->wide.empty() && f->narrow.empty());
}

TEST(same_probe_recovers_ranges_from_an_uninstrumented_seed_without_changing_code) {
    if (!hasCompiler()) return;
    const auto bc = bitcodeOf("tri_cflat_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    char dir[] = "/tmp/arcturus-same-cache-XXXXXX";
    if (!mkdtemp(dir)) { CHECK(false); return; }
    std::string why;
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    setenv("ARCTURUS_ENGINE_CACHE", dir, 1);
    auto off = compileStage(bc.data(), bc.size(), &why);
    const auto name = stageCacheFileName(bc.data(), bc.size(), {}, 0, nullptr);
    CHECK(off && !off->same && !name.empty());
    unsetenv("ARCTURUS_ENGINE_CACHE");
    setenv("ARCTURUS_ENGINE_CACHE_SEED", dir, 1);
    unsigned stages, kernels;
    trimCompilerCaches(stages, kernels);
    setSameProbe(true);
    auto seed = compileStageCached(bc.data(), bc.size());
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    auto fresh = compileStage(bc.data(), bc.size(), &why);
    setSameProbe(false);
    CHECK(off && seed && fresh && seed->words == off->words && seed->immediates == off->immediates &&
          fresh->words == off->words && fresh->immediates == off->immediates);
    const SameStage* s = seed ? seed->same : nullptr;
    CHECK(s && s->known && s->narrow.size() == 1 && s->narrow[0].size == 16 && s->key == name);
    CHECK(fresh && fresh->same == s);
    if (!name.empty()) unlink((std::string(dir) + name).c_str());
    rmdir(dir);
}

// What a stage's control flow depends on in its constant buffer, and a specialisation that folds that alone: tri_cloop_fs
// adds the float4 at bytes 16 to 31 as many times as the uint at bytes 0 to 3 says. The loop's bound is a control byte,
// the float4 is not; compiled for n = 3 with only the control bytes known, the stage reads the float4 from the buffer
// (c1) and no longer the bound (c0.x) -- and two buffers that differ in the float4 alone are one stage in the cache.
TEST(a_buffers_control_bytes_are_those_its_control_flow_reads) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: no control bytes said)\n");
        return;
    }
    std::vector<uint8_t> bc = bitcodeOf("tri_cloop_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::vector<uint8_t> mask;
    std::string why;
    CHECK(knownBufferControlBytes(bc.data(), bc.size(), {}, 0, 32, &mask, &why));
    if (mask.size() != 32) {
        std::printf("       %s\n", why.c_str());
        return;
    }
    for (size_t i = 0; i < 32; i++) {
        if (i < 4) CHECK_EQ(mask[i], 1u);
        else CHECK_EQ(mask[i], 0u);
    }
    uint8_t bytes[32] = {};
    const uint32_t n = 3;
    const float a[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    memcpy(bytes, &n, 4);
    memcpy(bytes + 16, a, 16);
    KnownBuffer known;
    known.binding = 0;
    known.bytes.assign(bytes, bytes + 32);
    known.fold = mask;
    auto part = compileStage(bc.data(), bc.size(), &why, {}, 0, &known);
    CHECK(part != nullptr);
    if (part == nullptr) {
        std::printf("       %s\n", why.c_str());
        return;
    }
    CHECK(part->listing.find("c1.") != std::string::npos || part->listing.find("c4") != std::string::npos);   // (the float4, read)
    CHECK(part->listing.find("0x3e800000") == std::string::npos);                                                  // (not folded)
    // every byte known, as before: nothing read at all
    known.fold.clear();
    auto whole = compileStage(bc.data(), bc.size(), &why, {}, 0, &known);
    CHECK(whole != nullptr && whole->stage.k.constlen == 0);
    // the cache's name: the float4 changed, the control bytes not -- one stage; the bound changed -- another
    setenv("ARCTURUS_ENGINE_CACHE_SEED", "/nonexistent", 1);
    known.fold = mask;
    const std::string first = stageCacheFileName(bc.data(), bc.size(), {}, 0, &known);
    known.bytes[16] ^= 0x40;
    CHECK(stageCacheFileName(bc.data(), bc.size(), {}, 0, &known) == first);
    known.bytes[0] = 4;
    CHECK(stageCacheFileName(bc.data(), bc.size(), {}, 0, &known) != first);
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
}

#ifdef ARCTURUS_ENGINE_MESA
// A minimal LLVM bitstream keeps this covered when llvm-as predates GUIDLIST and regenerates the fixtures without it.
// One MODULE block (ID 8, three-bit abbreviation IDs) with one unabbreviated record, one operand 17 and END_BLOCK.
TEST(air_guidlist_does_not_declare_a_value_or_hide_an_unknown_record) {
    void* mem = ralloc_context(nullptr);
    const char* error = nullptr;
    for (unsigned code : {20u, 31u}) {
        const uint32_t words[] = {0xdec04342u, 1u | (8u << 2) | (3u << 10), 1u, 3u | (code << 3) | (1u << 9) | (17u << 15)};
        const air_module* m = air_module_read(mem, words, sizeof(words), &error);
        if (code == 20) {
            CHECK(m && !error && m->num_module_values == 0);
        } else {
            CHECK(!m && error && strstr(error, "unsupported module record 31"));
        }
    }
    ralloc_free(mem);
}

// A failed translation releases the key for the next request. The reason is owned by the temporary AIR context.
TEST(a_refused_specialisation_keeps_its_diagnostic_and_releases_its_key) {
    const uint8_t invalid[16] = {};
    KnownBuffer known{};
    std::string failures[2];
    for (unsigned i = 0; i < 2; ++i) {
        known.bytes = {uint8_t(i)};
        CHECK(!compileStage(invalid, sizeof(invalid), &failures[i], {}, 0, &known));
        CHECK(failures[i].find("the front end refused it: reader: ") == 0);
    }
    CHECK(failures[0] == failures[1]);
}

// The initial worker exits before the other queues need the kept shader. Its loop has two phi nodes: each clone
// must link its own uses. Compare every specialisation with a serial compile, including the first worker's copy.
TEST(kept_loop_clones_outlive_the_translating_thread) {
    const auto bc = bitcodeOf("tri_cloop_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    unsetenv("ARCTURUS_ENGINE_CACHE");
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    const FunctionConstants fresh = {FunctionConstant{98, 0xc10e}};
    auto compile = [&](unsigned n) {
        KnownBuffer known;
        known.binding = 0;
        known.bytes.resize(32);
        known.bytes[0] = uint8_t(n);
        const float colour[4] = {0.25f, 0.375f, 0.5f, 1.f};
        memcpy(known.bytes.data() + 16, colour, sizeof(colour));
        std::string why;
        return compileStage(bc.data(), bc.size(), &why, fresh, 0, &known);
    };

    constexpr unsigned count = 7;
    std::unique_ptr<CompiledStage> stages[count];
    std::string lines[count];
    static thread_local std::string* sample = nullptr;
    arcturus_engine_set_phase_log([](const char* line) {
        if (sample) *sample = line;
    });
    auto run = [&](unsigned i) {
        sample = &lines[i];
        stages[i] = compile(i + 1);
        sample = nullptr;
    };
    std::thread(run, 0).join();
    std::vector<std::thread> workers;
    std::atomic<unsigned> ready{0};
    for (unsigned i = 1; i < count; ++i) {
        workers.emplace_back([&, i] {
            ++ready;
            while (ready.load() != count - 1) std::this_thread::yield();
            run(i);
        });
    }
    for (auto& worker : workers) worker.join();
    arcturus_engine_set_phase_log(nullptr);
    for (unsigned i = 0; i < count; ++i) {
        auto serial = compile(i + 1);
        CHECK(stages[i] && serial && stages[i]->words == serial->words && stages[i]->immediates == serial->immediates);
        CHECK(lines[i].find("status=compiled attempts=1") != std::string::npos);
        CHECK(lines[i].find(" copies=1") != std::string::npos);
        if (i) CHECK(lines[i].find(" air_ms=0.000 ") != std::string::npos);
    }
}
#endif

// Three specialisations of one module at once, as the plug-in's three queues start them: one thread translates the
// module and the two others wait for it and take copies (compiler.cpp: translatedAgain), and each comes out with its own
// buffer's values -- a copy that carried another's folded values, or a thread that took a half-made one, would show
// another's constant or none. (A constant the function does not declare makes the module's key one no test has used.)
TEST(specialisations_of_one_module_at_once_each_fold_their_own_buffer) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: no specialisation ran)\n");
        return;
    }
    std::vector<uint8_t> bc = bitcodeOf("tri_cflat_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    const FunctionConstants fresh = {FunctionConstant{97, 0x5eed}};
    const float values[3] = {0.125f, 0.375f, 0.625f};
    std::string listings[3];
    std::vector<std::thread> threads;
    for (int i = 0; i < 3; i++) {
        threads.emplace_back([&, i] {
            const float c[4] = {values[i], values[i], values[i], 1.0f};
            KnownBuffer known;
            known.binding = 0;
            known.bytes.assign(reinterpret_cast<const uint8_t*>(c), reinterpret_cast<const uint8_t*>(c) + 16);
            std::string why;
            auto st = compileStage(bc.data(), bc.size(), &why, fresh, 0, &known);
            listings[i] = st != nullptr ? st->listing : "REFUSED: " + why;
        });
    }
    for (auto& t : threads) t.join();
    const char* hex[3] = {"0x3e000000", "0x3ec00000", "0x3f200000"};
    const char* dec[3] = {"0.125000", "0.375000", "0.625000"};
    for (int i = 0; i < 3; i++) {
        CHECK(listings[i].find("c0.") == std::string::npos);
        CHECK(listings[i].find(hex[i]) != std::string::npos || listings[i].find(dec[i]) != std::string::npos);
        for (int j = 0; j < 3; j++) {
            if (j != i) CHECK(listings[i].find(hex[j]) == std::string::npos && listings[i].find(dec[j]) == std::string::npos);
        }
    }
}

TEST(a_stage_compiled_without_the_preamble_is_taken_only_when_it_spills_less) {
    Kernel with{}, without{};
    with.pvtmemSize = 512, with.maxReg = 47;
    without.pvtmemSize = 0, without.maxReg = 20;
    CHECK(preferWithoutPreamble(with, without));
    without.pvtmemSize = 512, without.maxReg = 47;
    CHECK(!preferWithoutPreamble(with, without));   // the same: the first
    without.maxReg = 40;
    CHECK(preferWithoutPreamble(with, without));    // as much spilled, fewer registers
    without.pvtmemSize = 1024, without.maxReg = 10;
    CHECK(!preferWithoutPreamble(with, without));   // more spilled, whatever its registers
}

// whether a stage writes its device buffers, which decides whether its draws may be replayed tile by tile in GMEM:
// tri_dbuf_fs only reads one, tri_dwrite_fs (its twin) stores into it too
TEST(a_stage_that_writes_its_device_buffers_is_told_from_one_that_reads_them) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: the device-buffer writes did not run)\n");
        return;
    }
    std::string why;
    auto reads = compileStage(kernels::tri_dbuf_fs_bc, kernels::tri_dbuf_fs_bc_size, &why);
    CHECK(reads != nullptr);
    auto writes = compileStage(kernels::tri_dwrite_fs_bc, kernels::tri_dwrite_fs_bc_size, &why);
    CHECK(writes != nullptr);
    if (writes == nullptr) std::printf("       %s\n", why.c_str());
    CHECK(reads != nullptr && !reads->writesMemory);
    CHECK(writes != nullptr && writes->writesMemory);
}

// The compiled-stage cache (compileStage, ARCTURUS_ENGINE_CACHE and ARCTURUS_ENGINE_CACHE_SEED): a stage compiled once is
// filed in the writable directory and comes back word for word; filed instead in a read-only seed directory (the
// system image's, from an earlier boot) it is found there, after a seed that does not exist, and nothing is compiled
// or written into the writable directory -- the window server's first minute without its 66 to 103 compiles
// A stage that calls a visible function it only declares (linked_fs: `custom_fn.MTL_VISIBLE_FN_REF`, as RenderBox's
// custom effects do) compiles with the function linked by its name, and is refused without it -- by that name, or
// with only a function of another name linked. (components/metal/tools/air/linked_fs.ll runs it on softpipe with air_run.)
TEST(a_stage_that_calls_a_function_it_only_declares_compiles_with_it_linked) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: nothing linked)\n");
        return;
    }
    std::vector<uint8_t> fs = bitcodeOf("linked_fs"), fn = bitcodeOf("linked_fn");
    CHECK(!fs.empty() && !fn.empty());
    if (fs.empty() || fn.empty()) return;
    std::string why;
    CHECK(compileStage(fs.data(), fs.size(), &why) == nullptr);
    CHECK(why.find("links as custom_fn") != std::string::npos);
    {
        LinkedScope scope({LinkedFunction{"custom_fn", fn}});
        why.clear();
        std::shared_ptr<CompiledStage> s = compileStage(fs.data(), fs.size(), &why);
        CHECK(s != nullptr);
        if (s == nullptr) std::printf("       %s\n", why.c_str());
    }
    {
        LinkedScope scope({LinkedFunction{"other_fn", fn}});
        why.clear();
        CHECK(compileStage(fs.data(), fs.size(), &why) == nullptr);
        CHECK(why.find("1 linked") != std::string::npos);
    }
}

TEST(only_referenced_visible_functions_contribute_their_initializers) {
    if (!hasCompiler()) return;
    const auto fs = bitcodeOf("linked_fs"), bridge = bitcodeOf("linked_bridge");
    const auto leaf = bitcodeOf("linked_fn"), external = bitcodeOf("linked_external");
    CHECK(!fs.empty() && !bridge.empty() && !leaf.empty() && !external.empty());
    if (fs.empty() || bridge.empty() || leaf.empty() || external.empty()) return;

    std::string why;
    {
        // The entry calls custom_fn, which calls nested. List the leaf first.
        LinkedScope scope({LinkedFunction{"other", external}, LinkedFunction{"nested", leaf},
                           LinkedFunction{"custom_fn", bridge}});
        auto stage = compileStage(fs.data(), fs.size(), &why);
        if (!stage) std::printf("       %s\n", why.c_str());
        CHECK(stage != nullptr);
    }
    {
        // Put the same bad binding two calls away. It must now be diagnosed.
        LinkedScope scope({LinkedFunction{"nested", external}, LinkedFunction{"custom_fn", bridge}});
        why.clear();
        CHECK(compileStage(fs.data(), fs.size(), &why) == nullptr);
        CHECK(why.find("externally initialized") != std::string::npos);
    }
}

// The fragment entry sets red and the two linked functions set green and blue, each from its own index 0.
// Alpha reports whether green was supplied. All four channels fold to exact binary fractions.
TEST(linked_scope_separates_entry_and_visible_constants_in_both_stage_caches) {
    if (!hasCompiler()) return;
    const auto fs = bitcodeOf("linked_fc_fs"), green = bitcodeOf("linked_fc_green"), blue = bitcodeOf("linked_fc_blue");
    CHECK(!fs.empty() && !green.empty() && !blue.empty());
    if (fs.empty() || green.empty() || blue.empty()) return;
    char base[] = "/tmp/arcturus-linked-scope-XXXXXX";
    if (!mkdtemp(base)) {
        CHECK(false);
        return;
    }
    const char* cache = getenv("ARCTURUS_ENGINE_CACHE");
    const char* seed = getenv("ARCTURUS_ENGINE_CACHE_SEED");
    const std::string oldCache = cache ? cache : "", oldSeed = seed ? seed : "";
    setenv("ARCTURUS_ENGINE_CACHE", base, 1);
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");

    const FunctionConstants entry{{0, 2}};
    auto colour = [](const CompiledStage& stage, const char* g, const char* b, const char* a) {
        const char* values[] = {"0x3e000000", g, b, a};
        for (unsigned i = 0; i < 4; ++i) {
            const auto mov = std::string("mov.u32u32 r0.") + "xyzw"[i] + ", " + values[i] + "\n";
            const bool found = stage.listing.find(mov) != std::string::npos;
            CHECK(found);
            if (!found) std::printf("       missing %s%s\n", mov.c_str(), stage.listing.c_str());
        }
    };
    // A non-null KnownBuffer also exercises the retained translation key. Keep its bytes fixed between variants.
    const KnownBuffer known{0, {1, 2, 3, 4}, {}};
    std::vector<std::string> names;
    std::vector<std::vector<uint32_t>> words;
    auto variant = [&](const FunctionConstants& g, unsigned b, const char* wantG, const char* wantB, const char* wantA, bool scoped = true) {
        LinkedScope scope({LinkedFunction{"custom_fn", green, g, scoped}, LinkedFunction{"other_fn", blue, {{0, b}}, true}});
        const auto key = stageCacheFileName(fs.data(), fs.size(), entry, 0, &known);
        CHECK(!key.empty() && std::find(names.begin(), names.end(), key) == names.end());
        names.push_back(key);
        CHECK(compileStageCached(fs.data(), fs.size(), entry, 0, &known) == nullptr);
        std::string why;
        auto stage = compileStage(fs.data(), fs.size(), &why, entry, 0, &known);
        CHECK(stage != nullptr);
        if (!stage) {
            std::printf("       %s\n", why.c_str());
            return;
        }
        colour(*stage, wantG, wantB, wantA);
        CHECK(std::find(words.begin(), words.end(), stage->words) == words.end());
        words.push_back(stage->words);
        auto hit = compileStageCached(fs.data(), fs.size(), entry, 0, &known);
        CHECK(hit && hit->words == stage->words && hit->immediates == stage->immediates);
    };
    variant({{0, 6}}, 10, "0x3ec00000", "0x3f200000", "0x3f800000");
    variant({{0, 14}}, 10, "0x3f600000", "0x3f200000", "0x3f800000");   // only green changes
    variant({{0, 6}}, 14, "0x3ec00000", "0x3f600000", "0x3f800000");    // only blue changes
    variant({{0, 10}}, 6, "0x3f200000", "0x3ec00000", "0x3f800000");    // same values, different functions
    variant({}, 10, "0", "0x3f200000", "0x3e800000");                   // explicitly empty
    variant({{0, 0}}, 10, "0", "0x3f200000", "0x3f800000");             // explicitly zero
    variant({}, 10, "0x3e000000", "0x3f200000", "0x3f800000", false);   // unscoped green inherits red
    {
        LinkedScope scope({LinkedFunction{"custom_fn", green, {{0, 6}}, true}, LinkedFunction{"other_fn", blue, {{0, 10}}, true}});
        auto hit = compileStageCached(fs.data(), fs.size(), entry, 0, &known);
        CHECK(hit != nullptr);
        if (hit) colour(*hit, "0x3ec00000", "0x3f200000", "0x3f800000");
    }
    CHECK(compileStageCached(fs.data(), fs.size(), entry, 0, &known) == nullptr);

    // Use the C entry point with links on the fragment stage only. Look up the stage it actually compiled
    // by the equivalent C++ scope, without a KnownBuffer. The vertex cache entry must carry no fragment links.
    const auto vs = bitcodeOf("tri_flat_vs");
    CHECK(!vs.empty());
    if (!vs.empty()) {
        const arcturus_engine_constant redValue{0, 2, {}}, greenValue{0, 6, {}}, blueValue{0, 10, {}};
        for (bool supplied : {true, false}) {
            const arcturus_engine_linked_scoped links[] = {
                {{"custom_fn", green.data(), green.size()}, supplied ? &greenValue : nullptr, unsigned(supplied)},
                {{"other_fn", blue.data(), blue.size()}, &blueValue, 1},
            };
            auto* p = arcturus_engine_program_new_bitcode_scoped(vs.data(), vs.size(), nullptr, 0, fs.data(), fs.size(), &redValue, 1,
                                                                 nullptr, 0, links, 2, 70, 1);
            CHECK(p != nullptr);
            if (p) arcturus_engine_program_free(p);
            else if (const char* why = arcturus_engine_error()) std::printf("       %s\n", why);
            CHECK(compileStageCached(vs.data(), vs.size()) != nullptr);
            CHECK(compileStageCached(fs.data(), fs.size(), entry) == nullptr);
            const FunctionConstants g = supplied ? FunctionConstants{{0, 6}} : FunctionConstants{};
            LinkedScope scope({LinkedFunction{"custom_fn", green, g, true}, LinkedFunction{"other_fn", blue, {{0, 10}}, true}});
            auto hit = compileStageCached(fs.data(), fs.size(), entry);
            CHECK(hit != nullptr);
            if (hit) colour(*hit, supplied ? "0x3ec00000" : "0", "0x3f200000", supplied ? "0x3f800000" : "0x3e800000");
        }
    }

    if (cache) setenv("ARCTURUS_ENGINE_CACHE", oldCache.c_str(), 1);
    else unsetenv("ARCTURUS_ENGINE_CACHE");
    if (seed) setenv("ARCTURUS_ENGINE_CACHE_SEED", oldSeed.c_str(), 1);
    else unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    if (DIR* dir = opendir(base)) {
        while (dirent* e = readdir(dir)) {
            if (e->d_name[0] != '.') CHECK(unlink((std::string(base) + "/" + e->d_name).c_str()) == 0);
        }
        closedir(dir);
    }
    CHECK(rmdir(base) == 0);
}

TEST(compute_queries_follow_the_dispatch_grid_in_library_helpers) {
    if (!hasCompiler()) return;
    auto plain = checkAirKernel("grid_calls");
    if (!plain) return;
    auto bc = bitcodeOf("grid_calls");
    std::string why;
    auto split = compileAir(bc.data(), bc.size(), &why, {}, true);
    CHECK(split != nullptr);
    if (!split) return;
    CHECK(plain->words != split->words);
    CHECK(split->kernel.localSizeVariable);
    CHECK(split->kernel.driverParamsOffsetVec4 >= 0);
}

TEST(dispatch_threads_compiles_global_grid_values_and_a_barrier_with_distinct_cache_variants) {
    if (!hasCompiler()) return;
    const auto bc = bitcodeOf("thread_grid");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    auto plain = compileAir(bc.data(), bc.size(), &why);
    auto split = compileAir(bc.data(), bc.size(), &why, {}, true);
    auto cached = compileAir(bc.data(), bc.size(), &why, {}, true);
    CHECK(plain && split && cached);
    if (!plain || !split || !cached) {
        std::printf("       %s\n", why.c_str());
        return;
    }
    CHECK(plain->words != split->words);
    CHECK(cached->words == split->words);
    CHECK(split->kernel.localSizeVariable);
    CHECK(split->kernel.driverParamsOffsetVec4 >= 0);
    CHECK_EQ(split->threadgroupBytes, 256u);
    CHECK_EQ(cached->threadgroupBytes, 256u);

    auto fake = std::make_unique<FakeGpu>();
    auto* hw = fake.get();
    Gpu gpu(std::move(fake));
    auto queue = CommandQueue::make(gpu, &why);
    auto out = newBuffer(gpu, 5 * 1000 * 4, &why);
    CHECK(queue && out);
    if (!queue || !out) return;
    Bindings bindings;
    bindings.buffers = {Binding{out.get(), 0}};
    auto cb = queue->commandBuffer();
    const uint32_t n[] = {1000, 1, 1}, block[] = {64, 1, 1};
    CHECK(cb->dispatchThreads(split->kernel, n, block, bindings));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    const auto stats = hw->stats();
    CHECK_EQ(stats.dispatches, 2u);
    CHECK_EQ(stats.faults, 0u);
    CHECK_EQ(stats.lastDispatch.groups[0], 1u);
    CHECK_EQ(stats.lastDispatch.local[0], 40u);
    bool seen = false;
    for (const auto& load : stats.lastDispatch.consts) {
        if (!load.direct || load.dstOffVec4 != uint32_t(split->kernel.driverParamsOffsetVec4) || load.words.size() != 16) continue;
        seen = true;
        CHECK_EQ(load.words[0], 16u);
        CHECK_EQ(load.words[4], 960u);
        CHECK_EQ(load.words[8], 40u);
    }
    CHECK(seen);
}

TEST(readonly_cache_reads_seed_and_private_files_and_keeps_new_compiles_in_memory_only) {
    if (!hasCompiler()) return;
    const auto vs = bitcodeOf("tri_flat_vs"), cs = bitcodeOf("tex_fill");
    CHECK(!vs.empty() && !cs.empty());
    if (vs.empty() || cs.empty()) return;
    char base[] = "/tmp/arcturus-readonly-XXXXXX";
    if (!mkdtemp(base)) { CHECK(false); return; }
    const std::string seed = std::string(base) + "/seed";
    const std::string local = std::string(base) + "/local";
    CHECK(mkdir(seed.c_str(), 0700) == 0);
    CHECK(mkdir(local.c_str(), 0700) == 0);
    auto files = [](const std::string& dir) {
        std::vector<std::string> paths;
        if (DIR* d = opendir(dir.c_str())) {
            while (dirent* e = readdir(d))
                if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) paths.push_back(dir + "/" + e->d_name);
            closedir(d);
        }
        return paths;
    };
    unsigned stages = 0, kernels = 0;
    trimCompilerCaches(stages, kernels);
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    setenv("ARCTURUS_ENGINE_CACHE", seed.c_str(), 1);
    std::string why;
    auto compile = [&] {
        CHECK(compileStage(vs.data(), vs.size(), &why) != nullptr);
        CHECK(compileAir(cs.data(), cs.size(), &why) != nullptr);
    };
    compile(); // Default writes both files. Use them as an image seed and then as a private cache.
    CHECK_EQ(files(seed).size(), size_t(2));
    trimCompilerCaches(stages, kernels);
    arcturus_engine_cache_readonly(1);
    setenv("ARCTURUS_ENGINE_CACHE_SEED", seed.c_str(), 1);
    setenv("ARCTURUS_ENGINE_CACHE", local.c_str(), 1);
    static unsigned hits;
    hits = 0;
    setPhaseLog([](const char* s) { if (strstr(s, "status=hit")) ++hits; });
    compile();
    CHECK_EQ(hits, 2u);
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    setenv("ARCTURUS_ENGINE_CACHE", seed.c_str(), 1);
    trimCompilerCaches(stages, kernels);
    compile();
    CHECK_EQ(hits, 4u);
    setenv("ARCTURUS_ENGINE_CACHE", local.c_str(), 1);
    trimCompilerCaches(stages, kernels);
    compile();
    CHECK_EQ(hits, 4u);
    compile();
    CHECK_EQ(hits, 6u);
    CHECK(files(local).empty());
    const std::string stale = local + "/stale.stage";
    if (FILE* f = fopen(stale.c_str(), "wb")) fclose(f);
    CHECK_EQ(arcturus_engine_cache_prune(), 0u);
    CHECK(access(stale.c_str(), F_OK) == 0);
    unsetenv("ARCTURUS_ENGINE_CACHE");
    trimCompilerCaches(stages, kernels);
    CHECK(compileStageCached(vs.data(), vs.size()) == nullptr);
    compile();
    CHECK_EQ(hits, 6u);
    compile();
    CHECK_EQ(hits, 8u);
    setPhaseLog(nullptr);
    arcturus_engine_cache_readonly(0);
    trimCompilerCaches(stages, kernels);
    for (const auto& dir : {seed, local}) {
        for (const auto& file : files(dir)) CHECK(unlink(file.c_str()) == 0);
        CHECK(rmdir(dir.c_str()) == 0);
    }
    CHECK(rmdir(base) == 0);
}

TEST(render_and_compute_cache_files_belong_to_the_build_chip) {
    if (!hasCompiler()) return;
    auto vertex = bitcodeOf("tri_flat_vs"), compute = bitcodeOf("tex_fill");
    CHECK(!vertex.empty() && !compute.empty());
    if (vertex.empty() || compute.empty()) return;
    char base[] = "/tmp/arcturus-chip-cache-XXXXXX";
    if (mkdtemp(base) == nullptr) { CHECK(false); return; }
    setenv("ARCTURUS_ENGINE_CACHE", base, 1);
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    std::string why;
    unsigned render = 0, kernel = 0;
    trimCompilerCaches(render, kernel);
    auto vs = compileStage(vertex.data(), vertex.size(), &why);
    auto cs = compileAir(compute.data(), compute.size(), &why, {{7, 0x12345678u}});
    CHECK(vs && cs);
    trimCompilerCaches(render, kernel);
    CHECK_EQ(render, 1u);
    CHECK_EQ(kernel, 1u);
    trimCompilerCaches(render, kernel);
    CHECK_EQ(render, 0u);
    CHECK_EQ(kernel, 0u);
    auto reload = compileStageCached(vertex.data(), vertex.size());
    CHECK(reload && vs && reload->words == vs->words);
    CHECK(cs && !cs->words.empty() && cs->kernel.words == cs->words.data());
    char prefix[16];
    snprintf(prefix, sizeof(prefix), "%08x-", stageCacheGen());
    const uint32_t chip = ARCTURUS_ENGINE_CHIP == 635 ? 0x06030500u : 0x06050002u;
    unsigned stages = 0, kernels = 0;
    if (DIR* dir = opendir(base)) {
        while (dirent* e = readdir(dir)) {
            if (e->d_name[0] == '.') continue;
            CHECK(strncmp(e->d_name, prefix, strlen(prefix)) == 0);
            const std::string path = std::string(base) + "/" + e->d_name;
            FILE* f = fopen(path.c_str(), "rb");
            CHECK(f != nullptr);
            if (f != nullptr) {
                uint32_t header[2] = {};
                CHECK_EQ(fread(header, sizeof(header[0]), 2, f), size_t(2));
                CHECK_EQ(header[1], chip);
                if (header[0] == 0x53434d48) {
                    stages++;
                    Stage disk{};
                    CHECK_EQ(fread(&disk, sizeof(disk), 1, f), size_t(1));
                    CHECK(!disk.k.words && !disk.k.immediates && !disk.k.name && !disk.k.source);
                    CHECK(disk.k.numWords != 0);
                }
                if (header[0] == 0x4b434d48) {
                    kernels++;
                    Kernel disk{};
                    CHECK_EQ(fread(&disk, sizeof(disk), 1, f), size_t(1));
                    CHECK(!disk.words && !disk.immediates && !disk.name && !disk.source);
                    CHECK(disk.numWords != 0);
                }
                fclose(f);
            }
            std::printf("       chip=%08x file=%s\n", chip, e->d_name);
            remove(path.c_str());
        }
        closedir(dir);
    }
    CHECK_EQ(stages, 1u);
    CHECK_EQ(kernels, 1u);
    unsetenv("ARCTURUS_ENGINE_CACHE");
    rmdir(base);
}

// Two processes must write one stage as the same bytes. The number makeSampler gives a sampler is the process's own,
// and nobody reads it from a constexpr sampler. Each compile here takes new numbers, as another process would.
TEST(compiler_cache_file_has_no_process_numbers) {
    if (!hasCompiler()) return;
    const auto bc = bitcodeOf("tri_ctex_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::vector<uint8_t> files[2];
    std::string names[2];
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    for (int run = 0; run < 2; run++) {
        char base[] = "/tmp/arcturus-same-bytes-XXXXXX";
        if (mkdtemp(base) == nullptr) { CHECK(false); return; }
        setenv("ARCTURUS_ENGINE_CACHE", base, 1);
        std::string why;
        auto s = compileStage(bc.data(), bc.size(), &why);
        CHECK(s != nullptr);
        if (s != nullptr) {
            CHECK_EQ(s->inlineSamplers.size(), size_t(1));
            for (const auto& is : s->inlineSamplers) CHECK_EQ(is.second.id, uint64_t(0));
        }
        if (DIR* dir = opendir(base)) {
            while (dirent* e = readdir(dir)) {
                if (e->d_name[0] == '.') continue;
                const std::string path = std::string(base) + "/" + e->d_name;
                names[run] = e->d_name;
                if (FILE* f = fopen(path.c_str(), "rb")) {
                    for (int c; (c = fgetc(f)) != EOF;) files[run].push_back(uint8_t(c));
                    fclose(f);
                }
                remove(path.c_str());
            }
            closedir(dir);
        }
        rmdir(base);
    }
    unsetenv("ARCTURUS_ENGINE_CACHE");
    CHECK(!files[0].empty());
    CHECK(names[0] == names[1]);
    CHECK(files[0] == files[1]);
}

TEST(compiler_phase_log_distinguishes_work_hits_and_refusals) {
    if (!hasCompiler()) return;
    const auto vs = bitcodeOf("tri_flat_vs"), cs = bitcodeOf("fill_id");
    CHECK(!vs.empty() && !cs.empty());
    if (vs.empty() || cs.empty()) return;
    char base[] = "/tmp/arcturus-engine-phase-test-XXXXXX";
    if (!mkdtemp(base)) {
        CHECK(false);
        return;
    }
    setenv("ARCTURUS_ENGINE_CACHE", base, 1);
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    static std::vector<std::string> lines;
    lines.clear();
    arcturus_engine_set_phase_log([](const char* line) { lines.emplace_back(line); });
    std::string why;
    auto first = compileStage(vs.data(), vs.size(), &why);
    auto cached = compileStage(vs.data(), vs.size(), &why);
    auto compute = compileAir(cs.data(), cs.size(), &why);
    auto warm = compileAir(cs.data(), cs.size(), &why);
    CHECK(compileStage(cs.data(), cs.size(), &why) == nullptr);
    arcturus_engine_set_phase_log(nullptr);
    unsetenv("ARCTURUS_ENGINE_CACHE");
    auto plain = compileStage(vs.data(), vs.size(), &why);
    CHECK(first && cached && plain && first->words == cached->words && first->words == plain->words);
    CHECK(compute && warm && compute->words == warm->words);
    CHECK_EQ(lines.size(), 5u);
    if (lines.size() == 5) {
        CHECK(lines[0].find("status=compiled attempts=1") != std::string::npos);
        CHECK(lines[1].find("status=hit attempts=0") != std::string::npos);
        CHECK(lines[3].find("status=hit attempts=0") != std::string::npos);
        CHECK(lines[4].find("status=refused") != std::string::npos);
        for (auto& line : lines) {
            for (auto key : {"compile phases:", "total_ms=", "air_ms=", "copy_ms=", "finalize_ms=", "post_ms=", "ir3_ms=", "asm_ms=",
                             "kept_lock_ms=0.000", "kept_wait_ms=0.000", "copies=0"}) {
                CHECK(line.find(key) != std::string::npos);
            }
        }
    }
    if (DIR* dir = opendir(base)) {
        while (dirent* e = readdir(dir)) {
            if (e->d_name[0] != '.') unlink((std::string(base) + "/" + e->d_name).c_str());
        }
        closedir(dir);
    }
    CHECK(rmdir(base) == 0);
}

TEST(a_compiled_stage_comes_back_from_the_cache_and_from_a_seed) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: the cache did not run)\n");
        return;
    }
    std::vector<uint8_t> bc = bitcodeOf("vary_order_fs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    char base[] = "/tmp/arcturus-engine-cache-test-XXXXXX";
    CHECK(mkdtemp(base) != nullptr);
    const std::string writable = std::string(base) + "/w", seed = std::string(base) + "/seed", other = std::string(base) + "/o";
    for (const std::string& d : {writable, seed, other}) CHECK(mkdir(d.c_str(), 0755) == 0);
    auto files = [](const std::string& d) {
        std::vector<std::string> out;
        if (DIR* dir = opendir(d.c_str())) {
            while (dirent* e = readdir(dir)) {
                if (e->d_name[0] != '.') out.push_back(e->d_name);
            }
            closedir(dir);
        }
        return out;
    };
    std::string why;
    setenv("ARCTURUS_ENGINE_CACHE", writable.c_str(), 1);
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    // (asked for as the cache holds it alone -- compileStageCached, what a draw may wait for -- before it is there: nothing,
    // and nothing compiled or filed)
    CHECK(compileStageCached(bc.data(), bc.size()) == nullptr);
    CHECK(files(writable).empty());
    auto first = compileStage(bc.data(), bc.size(), &why);
    CHECK(first != nullptr);
    const std::vector<std::string> filed = files(writable);
    CHECK_EQ(filed.size(), size_t(1));
    {
        auto cached = compileStageCached(bc.data(), bc.size());
        CHECK(cached != nullptr && first != nullptr && cached->words == first->words);
    }
    auto again = compileStage(bc.data(), bc.size(), &why);
    CHECK(again != nullptr && first != nullptr && again->words == first->words && again->stage.k.numWords == first->stage.k.numWords);
    if (filed.size() == 1) {
        CHECK(rename((writable + "/" + filed[0]).c_str(), (seed + "/" + filed[0]).c_str()) == 0);
        setenv("ARCTURUS_ENGINE_CACHE", other.c_str(), 1);
        setenv("ARCTURUS_ENGINE_CACHE_SEED", (std::string(base) + "/none:" + seed).c_str(), 1);
        auto seeded = compileStage(bc.data(), bc.size(), &why);
        CHECK(seeded != nullptr && first != nullptr && seeded->words == first->words);
        CHECK(seeded && seeded->varyingNames.size() == 3 && first && seeded->varyingNames == first->varyingNames);
        CHECK(files(other).empty());   // found in the seed: not compiled, so not written
        // a seed only, no writable directory: still read
        unsetenv("ARCTURUS_ENGINE_CACHE");
        auto only = compileStage(bc.data(), bc.size(), &why);
        CHECK(only != nullptr && first != nullptr && only->words == first->words);
        // Recreate the former FS payload: empty names, no marker. A copy
        // of that payload under today's filename must miss in a new seed.
        if (first && first->resources.empty()) {
            FILE* src = fopen((seed + "/" + filed[0]).c_str(), "rb");
            CHECK(src != nullptr);
            if (src) {
                const auto offset = sizeof(Stage) + 4 * (5 + first->words.size() + first->immediates.size());
                size_t skip = 8;  // version and number of names
                for (const auto& name : first->varyingNames) skip += 4 + name.size();
                const std::string old = other + "/" + filed[0];
                FILE* stale = fopen(old.c_str(), "wb");
                CHECK(stale != nullptr);
                if (stale) {
                    std::vector<uint8_t> prefix(offset + 4);
                    CHECK_EQ(fread(prefix.data(), 1, offset, src), offset);
                    CHECK_EQ(fwrite(prefix.data(), 1, prefix.size(), stale), prefix.size());
                    CHECK(fseek(src, long(skip), SEEK_CUR) == 0);
                    for (int c; (c = fgetc(src)) != EOF;) fputc(c, stale);
                    fclose(stale);
                    setenv("ARCTURUS_ENGINE_CACHE_SEED", other.c_str(), 1);
                    CHECK(compileStageCached(bc.data(), bc.size()) == nullptr);
                    setenv("ARCTURUS_ENGINE_CACHE_SEED", seed.c_str(), 1);
                    remove(old.c_str());
                }
                fclose(src);
            }
        }
        // and a damaged stage in the seed is not taken: compiled instead
        FILE* f = fopen((seed + "/" + filed[0]).c_str(), "r+b");
        CHECK(f != nullptr);
        if (f != nullptr) {
            fseek(f, 0, SEEK_END);
            const long n = ftell(f);
            CHECK(ftruncate(fileno(f), n - 3) == 0);
            fclose(f);
        }
        setenv("ARCTURUS_ENGINE_CACHE", other.c_str(), 1);
        auto recompiled = compileStage(bc.data(), bc.size(), &why);
        CHECK(recompiled != nullptr && first != nullptr && recompiled->words == first->words);
        CHECK_EQ(files(other).size(), size_t(1));
    }
    unsetenv("ARCTURUS_ENGINE_CACHE");
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    for (const std::string& d : {writable, seed, other}) {
        for (const std::string& n : files(d)) remove((d + "/" + n).c_str());
        rmdir(d.c_str());
    }
    rmdir(base);
}

TEST(vertex_input_types_reach_the_link_and_survive_a_disk_cache_roundtrip) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: the vertex input cache did not run)\n");
        return;
    }
    char base[] = "/tmp/arcturus-attr-cache-XXXXXX";
    if (!mkdtemp(base)) {
        CHECK(false);
        return;
    }
    setenv("ARCTURUS_ENGINE_CACHE", base, 1);
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    std::string why;
    const auto* bc = kernels::tri_attr_vs_bc;
    const auto len = kernels::tri_attr_vs_bc_size;
    auto first = compileStage(bc, len, &why);
    CHECK(first && first->stage.numAttributes == 2 && first->floatVertexAttributes == 3);
    const std::string file = std::string(base) + stageCacheFileName(bc, len, {}, 0, nullptr);
    struct stat st{};
    CHECK(stat(file.c_str(), &st) == 0);
    // Force a disk read even in a build using the in-memory stage cache.
    const struct utimbuf oldTime = {1000000000, 1000000000};
    CHECK(utime(file.c_str(), &oldTime) == 0);
    auto cached = compileStageCached(bc, len);
    CHECK(cached && cached->floatVertexAttributes == 3);
    CHECK(first && !first->inputLanes.empty());
    CHECK(cached && first && first->inputLanes.size() == cached->inputLanes.size() &&
          !std::memcmp(first->inputLanes.data(), cached->inputLanes.data(), first->inputLanes.size()*sizeof(InputLane)));
    // A stage written before the vertex input word existed must miss under the exact same name.
    CHECK(st.st_size > 4 && truncate(file.c_str(), st.st_size - 4) == 0);
    CHECK(compileStageCached(bc, len) == nullptr);
    unsetenv("ARCTURUS_ENGINE_CACHE");
    unlink(file.c_str());
    rmdir(base);
    auto fs = compileStage(kernels::tri_color_fs_bc, kernels::tri_color_fs_bc_size, &why);
    auto program = linkProgram(std::move(cached), std::move(fs), PixelFormat::kRGBA8Unorm, &why);
    CHECK(program && program->program.vertexDescriptor.floatInputs == 3);
}

// Every attribute a vertex descriptor has: NIR names sixteen generic ones, and the front end refused the others.
TEST(all_thirty_one_vertex_attributes_reach_the_shader) {
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: the attributes did not run)\n");
        return;
    }
    const std::vector<uint8_t> bc = bitcodeOf("attributes_31_vs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    std::string why;
    auto vs = compileStage(bc.data(), bc.size(), &why);
    CHECK(vs != nullptr);
    if (!vs) {
        std::printf("       %s\n", why.c_str());
        return;
    }
    CHECK_EQ(vs->stage.numAttributes, 31u);
    CHECK_EQ(vs->floatVertexAttributes, 0x7fffffffu);
    uint64_t seen = 0;
    for (uint32_t i = 0; i < vs->stage.numInputs; i++) {
        const auto& in = vs->stage.inputs[i];
        if (!in.sysval && in.slot >= 15 && in.slot < 15 + 31) seen |= uint64_t(1) << (in.slot - 15);
    }
    CHECK_EQ(seen, uint64_t(0x7fffffff));
    auto fs = compileStage(kernels::tri_color_fs_bc, kernels::tri_color_fs_bc_size, &why);
    auto program = linkProgram(std::move(vs), std::move(fs), PixelFormat::kRGBA8Unorm, &why);
    CHECK(program != nullptr);
    if (!program) std::printf("       %s\n", why.c_str());
}

TEST(a_cached_stage_that_does_not_hold_together_is_compiled_again) {
    // The cache's files are read back as they lie: a count that its file cannot hold (four billion words) was a vector
    // resized to it before anything was checked, and a Stage past compileStage's limits (1000 inputs, which the draw
    // walks in an array of 34) was handed to the draw. Each is compiled again now, as is a file that someone other than
    // this user or root may write.
    if (!hasCompiler()) {
        std::printf("       (no compiler in this build: the cache did not run)\n");
        return;
    }
    std::vector<uint8_t> bc = bitcodeOf("tri_flat_vs");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    char base[] = "/tmp/arcturus-engine-cache-test-XXXXXX";
    CHECK(mkdtemp(base) != nullptr);
    setenv("ARCTURUS_ENGINE_CACHE", base, 1);
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    std::string why;
    auto first = compileStage(bc.data(), bc.size(), &why);
    CHECK(first != nullptr);
    std::string file;
    if (DIR* dir = opendir(base)) {
        while (dirent* e = readdir(dir)) {
            if (e->d_name[0] != '.') file = std::string(base) + "/" + e->d_name;
        }
        closedir(dir);
    }
    CHECK(!file.empty());
    // On a coarse timestamp filesystem an immediate edit can retain the old mtime and hit the in-memory
    // copy. Give each simulated external write a distinct timestamp so the file loader actually sees it.
    time_t stamp = 1000000000;
    auto patched = [&](long at, const void* bytes, size_t n) {
        FILE* f = fopen(file.c_str(), "r+b");
        CHECK(f != nullptr);
        if (f == nullptr) return;
        CHECK(fseek(f, at, SEEK_SET) == 0);
        CHECK_EQ(fwrite(bytes, 1, n, f), n);
        fclose(f);
        stamp += 2;
        const struct utimbuf times = {stamp, stamp};
        CHECK(utime(file.c_str(), &times) == 0);
    };
    const long words = long(8 + sizeof(Stage));  // magic, chip ID, Stage, word count
    const long inputs = long(8 + offsetof(Stage, numInputs));
    if (first != nullptr && !file.empty()) {
        // Even an otherwise valid file copied to the right name from another chip must miss.
        const uint32_t otherChip = ARCTURUS_ENGINE_CHIP == 635 ? 0x06050002u : 0x06030500u;
        patched(4, &otherChip, sizeof(otherChip));
        CHECK(compileStageCached(bc.data(), bc.size()) == nullptr);
        auto fresh = compileStage(bc.data(), bc.size(), &why);
        CHECK(fresh != nullptr && fresh->words == first->words);
        CHECK(compileStageCached(bc.data(), bc.size()) != nullptr);
        const uint32_t huge = 0xfffffff0u, many = 1000;
        patched(words, &huge, 4);
        auto a = compileStage(bc.data(), bc.size(), &why);
        CHECK(a != nullptr && a->words == first->words);
        patched(inputs, &many, 4);
        auto b = compileStage(bc.data(), bc.size(), &why);
        CHECK(b != nullptr && b->stage.numInputs == first->stage.numInputs && b->words == first->words);
        // a stage with a name of its own, good in every other way, in a file others may write: not taken
        auto c = compileStage(bc.data(), bc.size(), &why);   // (from the file written just now)
        CHECK(c != nullptr && c->name == first->name);
        // (the file ends with the name and the listing, each after its length)
        struct stat st;
        CHECK(stat(file.c_str(), &st) == 0);
        const long at = long(st.st_size) - long(first->listing.size()) - 4 - long(first->name.size());
        CHECK(!first->name.empty());
        if (!first->name.empty()) {
            const char other = first->name[0] == 'x' ? 'y' : 'x';
            patched(at, &other, 1);
            auto mine = compileStage(bc.data(), bc.size(), &why);
            CHECK(mine != nullptr && mine->name != first->name);   // (this user's own file: taken, the name with it)
            CHECK(chmod(file.c_str(), 0666) == 0);
            auto open = compileStage(bc.data(), bc.size(), &why);
            CHECK(open != nullptr && open->name == first->name);
        }
    }
    unsetenv("ARCTURUS_ENGINE_CACHE");
    if (DIR* dir = opendir(base)) {
        while (dirent* e = readdir(dir)) {
            if (e->d_name[0] != '.') remove((std::string(base) + "/" + e->d_name).c_str());
        }
        closedir(dir);
    }
    rmdir(base);
}

TEST(compiler_links_wide_varyings_by_name_and_component) {
    if (!hasCompiler()) return;
    std::string why;
    auto compile = [&](const char* name) -> std::shared_ptr<CompiledStage> {
        auto bc = bitcodeOf(name);
        auto s = bc.empty() ? nullptr : compileStage(bc.data(), bc.size(), &why);
        if (!s) std::printf("       %s: %s\n", name, why.c_str());
        return s;
    };
    auto vs = compile("vary_many_vs");
    auto fs = compile("vary_many_fs");
    auto narrow = compile("vary_gap_fs");
    CHECK(vs && fs && narrow);
    if (!vs || !fs || !narrow) return;
    CHECK_EQ(vs->varyingSpans.size(), 37u);
    CHECK_EQ(fs->varyingSpans.size(), 33u);
    CHECK(narrow->varyingSpans.empty());
    auto p = linkProgram(vs, fs, PixelFormat::kRGBA32Float, &why);
    if (!p) std::printf("       link: %s\n", why.c_str());
    CHECK(p != nullptr);
    if (!p) return;
    if (vs->varyingSpans.size() != 37 || fs->varyingSpans.size() != 33) return;
    CHECK(vs->stage.numOutputs <= 32);
    CHECK(fs->stage.numInputs <= 34);
    Linkage again{};
    CHECK(render::link(p->program.vs, p->program.fs, &again, &why));
    // Each read lane must still come from the register of the corresponding VS name. Work from the
    // ORIGINAL stages and the final VPC table, including non-leading components and gaps in inloc.
    auto regid = [&](unsigned slot) {
        for (unsigned i = 0; i < vs->stage.numOutputs; ++i) {
            const auto& o = vs->stage.outputs[i];
            if (o.slot == 32 + slot) return unsigned(o.regid);
        }
        CHECK(false);
        return 256u;
    };
    auto verify = [&](unsigned field, unsigned n, bool flat) {
        const auto& dst = fs->varyingSpans[field];
        const auto& src = vs->varyingSpans[n + 2];
        CHECK_EQ(dst.width, 1);
        CHECK_EQ(src.width, 1);
        CHECK(fs->varyingNames[field] == vs->varyingNames[n + 2]);
        unsigned loc = 128;
        for (unsigned i = 0; i < fs->stage.numInputs; ++i) {
            const auto& in = fs->stage.inputs[i];
            if (in.bary && in.slot == 32 + dst.slot && (in.compmask & (1u << dst.lane))) loc = in.inloc + dst.lane;
        }
        CHECK(loc < 128);
        if (loc >= 128) return;
        for (const Linkage* l : {&p->program.link, &again}) {
            unsigned hits = 0;
            for (unsigned i = 0; i < l->cnt; ++i) {
                const auto& x = l->var[i];
                if (loc < x.loc || loc - x.loc >= 4 || !(x.compmask & (1u << (loc - x.loc)))) continue;
                CHECK_EQ(x.regid + loc - x.loc, regid(src.slot) + src.lane);
                ++hits;
            }
            CHECK_EQ(hits, 1u);
            CHECK_EQ((l->interpMode[loc / 16] >> (2 * (loc % 16))) & 3, unsigned(flat));
        }
    };
    verify(0, 34, true);
    verify(32, 0, true);
    verify(31, 2, false);
    verify(22, 12, false);
    verify(30, 3, false);
    verify(29, 4, false);
    verify(23, 10, false);
    verify(2, 32, false);
    CHECK(fs->varyingSpans[31].slot != fs->varyingSpans[30].slot);  // linear and perspective
    CHECK(fs->varyingSpans[32].slot != fs->varyingSpans[31].slot);  // flat and linear

    // The very same vertex stage can also feed an ordinary two-vector fragment interface.
    auto q = linkProgram(vs, narrow, PixelFormat::kRGBA32Float, &why);
    CHECK(q && q->program.link.cnt == 3);
    if (q && q->program.link.cnt == 3) {
        for (unsigned i = 0; i < 2; ++i) {
            CHECK_EQ(q->program.link.var[i].regid, regid(vs->varyingSpans[i].slot));
            CHECK_EQ(q->program.link.var[i].compmask, 15u);
        }
    }
    fs->varyingNames[0] = "user(no_such_output)";
    CHECK(!linkProgram(vs, fs, PixelFormat::kRGBA32Float, &why));
    fs->varyingNames[0] = fs->varyingNames[32];
    CHECK(!linkProgram(vs, fs, PixelFormat::kRGBA32Float, &why));
    fs->varyingNames[0] = vs->varyingNames[36];
    fs->varyingSpans[0].lane = 4;
    CHECK(!linkProgram(vs, fs, PixelFormat::kRGBA32Float, &why));
    fs->varyingSpans[0] = fs->varyingSpans[32];
    CHECK(!linkProgram(vs, fs, PixelFormat::kRGBA32Float, &why));
}

TEST(apple3_a_post_tessellation_vertex_exports_position_and_not_fragment_depth) {
    if (!hasCompiler()) return;
    const auto bc = bitcodeOf("apple3_patch");
    CHECK(!bc.empty());
    if (bc.empty()) return;
    const bool saved = compilerSetApple3(true);
    std::string why;
    auto patch = compileStage(bc.data(), bc.size(), &why);
    CHECK(patch);
    if (!patch) std::printf("       patch: %s\n", why.c_str());
    if (patch) {
        const auto& s = patch->stage;
        CHECK_EQ(unsigned(s.kind), unsigned(kStageTessEval));
        CHECK(s.positionRegid != a6xx::kRegidNone);
        CHECK_EQ(s.depthRegid, a6xx::kRegidNone);
        CHECK_EQ(s.numColorOutputs, 0u);
        CHECK_EQ(s.numAttributes, 0u);
        CHECK_EQ(patch->varyingNames.size(), 1u);
        if (!patch->varyingNames.empty()) CHECK(patch->varyingNames[0] == "generated(5colorDv4_f)");
    }
    compilerSetApple3(saved);
}

TEST(apple3_hull_reads_gpu_factors_and_uses_separate_patch_indices) {
    const bool saved = compilerSetApple3(false);
    std::string why;
    CHECK(!compilePatchHull(false, false, false, 3, 1, &why));
    compilerSetApple3(true);
    if (hasCompiler() && a6xx::kChipId == 0x06050002u) {
        CHECK(!compilePatchHull(false, false, false, 0, 1, &why));
        CHECK(!compilePatchHull(true, false, true, 33, 1, &why));
        CHECK(!compilePatchHull(true, false, false, 4, 0, &why));
        for (bool quad : {false, true}) for (bool remap : {false, true}) for (bool pow2 : {false, true}) {
            const unsigned points = quad ? 4 : 3, slots = remap ? 2 : 1;
            auto hs = compilePatchHull(quad, remap, pow2, points, slots, &why);
            CHECK(hs);
            if (!hs) { std::printf("HS: %s\n", why.c_str()); continue; }
            CHECK(!hs->words.empty());
            CHECK_EQ(hs->kernel.numSsbos, remap ? 3u : 2u);
            CHECK_EQ(hs->kernel.ssboUndeclared, 0u);
            CHECK_EQ(hs->factorWords, quad ? 7u : 5u);
            CHECK(hs->paramsVec4 + 2 <= hs->kernel.constlen);
            CHECK(hs->primitiveRegid != a6xx::kRegidNone);
            CHECK(hs->relativePatchRegid < a6xx::kRegidNone);
            CHECK(hs->headerRegid < a6xx::kRegidNone);
            CHECK_EQ(hs->inputMapWords, 13 + slots);
            CHECK_EQ(hs->outputWords, 4 * points * slots);
            CHECK_EQ(hs->controlPoints, points);
            CHECK(hs->inputMapVec4 < hs->kernel.constlen);
            // ir3 reserves 13 entries before the first generic varying.
            CHECK(hs->outputMap.size() >= 13 + slots);
            if (hs->outputMap.size() >= 13 + slots) for (unsigned i = 0; i < slots; ++i)
                CHECK_EQ(hs->outputMap[13 + i], i * 4 * points);
        }
    }
    compilerSetApple3(saved);
}

TEST(apple3_patch_vertices_link_to_hull_with_and_without_control_indices) {
    const bool saved = compilerSetApple3(false);
    std::string why;
    CHECK(!compilePatchVertex(false, false, 0, 3, 1, &why));
    compilerSetApple3(true);
    if (hasCompiler() && a6xx::kChipId == 0x06050002u) {
        CHECK(!compilePatchVertex(false, true, 1, 3, 1, &why));
        CHECK(!compilePatchVertex(true, true, 4, 4, 32, &why));
        for (bool quad : {false, true}) for (bool remap : {false, true}) for (unsigned index : {0u, 2u, 4u}) {
            const unsigned points = quad ? 4 : 3, attrs = index ? 2 : (remap ? 1 : 0);
            auto vs = compilePatchVertex(quad, remap, index, points, attrs, &why);
            CHECK(vs);
            if (!vs) { std::printf("patch VS: %s\n", why.c_str()); continue; }
            CHECK(!vs->words.empty());
            CHECK_EQ(vs->kernel.numSsbos, 2u + remap + (attrs != 0) + (index != 0));
            CHECK_EQ(vs->kernel.ssboUndeclared, 0u);
            CHECK(vs->vertexRegid < a6xx::kRegidNone);
            CHECK(vs->primitiveRegid < a6xx::kRegidNone);
            CHECK(vs->paramsVec4 < vs->kernel.constlen);
            auto hs = compilePatchHull(quad, remap, false, points, std::max(attrs, 1u), &why);
            CHECK(hs);
            if (!hs) continue;
            CHECK_EQ(vs->outputWords * points, hs->outputWords);
            PatchBatch layout{};
            layout.points = points;
            layout.attributes = attrs;
            layout.quad = quad;
            PatchGeometry geom{};
            CHECK(patchGeometry(layout, vs->outputWords, hs->outputWords, hs->factorWords, 0,
                                0x100000000ull, PatchGeometry::bytes, geom));
            CHECK_EQ(geom.hs[0], hs->outputWords * 4);
            CHECK_EQ(geom.ds[2], hs->outputWords);
            CHECK_EQ(geom.subdraw % points, 0u);
            CHECK(geom.subdraw >= points);
            CHECK(vs->outputMap.size() >= hs->inputMapWords);
            if (vs->outputMap.size() >= hs->inputMapWords) for (unsigned i = 13; i < hs->inputMapWords; ++i) {
                CHECK_EQ(vs->outputMap[i], (i - 13) * 16); // bytes in local memory
                CHECK_EQ(hs->outputMap[i], (i - 13) * 4 * points); // dwords per patch
            }
        }
    }
    compilerSetApple3(saved);
}

TEST(apple3_domain_carries_real_coordinates_and_the_hull_dword_map) {
    const bool saved = compilerSetApple3(false);
    std::string why;
    CHECK(!compilePatchDomain(nullptr, 0, CompiledHull{}, &why));
    if (hasCompiler() && a6xx::kChipId == 0x06050002u) {
        for (bool quad : {false, true}) {
            const auto bc = bitcodeOf(quad ? "apple3_patch_quad" : "apple3_patch");
            CHECK(!bc.empty());
            if (bc.empty()) continue;
            const unsigned points = quad ? 4 : 3, slots = quad ? 2 : 1;
            compilerSetApple3(true);
            auto h = compilePatchHull(quad, true, false, points, slots, &why);
            CHECK(h);
            if (!h) continue;
            compilerSetApple3(false);
            CHECK(!compilePatchDomain(bc.data(), bc.size(), *h, &why));
            compilerSetApple3(true);
            auto d = compilePatchDomain(bc.data(), bc.size(), *h, &why);
            CHECK(d);
            if (!d) { std::printf("domain: %s\n", why.c_str()); continue; }
            CHECK_EQ(d->controlPoints, points);
            CHECK_EQ(d->factorWords, quad ? 7u : 5u);
            CHECK(d->stage && !d->stage->words.empty());
            CHECK(d->tessX < a6xx::kRegidNone);
            CHECK_EQ(d->tessY, d->tessX + 1);
            CHECK(d->primitiveRegid < a6xx::kRegidNone);
            CHECK_EQ(d->inputMapWords, quad ? 15u : 0u);
            if (quad) {
                CHECK(d->relativePatchRegid < a6xx::kRegidNone);
                CHECK_EQ(d->paramsCount, 2u);
                CHECK_EQ(d->inputMap.size(), 16u);
                for (unsigned i = 0; i < d->inputMap.size(); ++i)
                    CHECK_EQ(d->inputMap[i], i == 14 ? 16u : 0u);
                h->outputMap[14] = 64;
                CHECK(!compilePatchDomain(bc.data(), bc.size(), *h, &why));
                h->outputMap[14] = 16;
            }
            h->factorWords = 12 - h->factorWords;
            CHECK(!compilePatchDomain(bc.data(), bc.size(), *h, &why));
            h->factorWords = d->factorWords;
            ++h->controlPoints;
            CHECK(!compilePatchDomain(bc.data(), bc.size(), *h, &why));
        }
    }
    compilerSetApple3(saved);
}

TEST(apple3_draw_patches_reaches_the_packet_decoder_with_and_without_binning) {
    if (!hasCompiler() || a6xx::kChipId != 0x06050002u) return;
    const bool saved = compilerSetApple3(false);
    const auto fs = bitcodeOf("tri_color_fs");
    auto* device = arcturus_engine_open_fake();
    arcturus_engine_device_set_apple3(device, 1);
    auto* q = arcturus_engine_queue_new(device);
    const auto plain = bitcodeOf("tri_color_vs");
    auto* ordinary = arcturus_engine_program_new_bitcode(plain.data(), plain.size(), fs.data(), fs.size(), 70);
    CHECK(ordinary);
    arcturus_engine_render_pass pass{};
    pass.color0 = arcturus_engine_texture_new(device, 2, 70, 512, 512, 5);
    pass.store_action = 1;
    pass.load_action = 2;
    for (bool quad : {false, true}) {
        const auto bc = bitcodeOf(quad ? "apple3_patch_quad" : "apple3_patch");
        const unsigned points = quad ? 4 : 3;
        arcturus_engine_patch_pipeline layout{quad ? 2u : 1u, points, quad ? 2u : 0u, 0, quad ? 32u : 0u,
                                              quad ? 2u : 0u, 3, 16, 1, quad ? 3u : 1u, 1, {}};
        auto make = [&] { return arcturus_engine_program_new_patches(bc.data(), bc.size(), nullptr, 0, fs.data(),
                                                                    fs.size(), nullptr, 0, &layout, 70, 1); };
        compilerSetApple3(false);
        CHECK(!make());
        compilerSetApple3(true);
        auto* p = make();
        CHECK(p);
        if (!p) { std::printf("patch pipeline: %s\n", arcturus_engine_error()); continue; }
        auto* vertices = arcturus_engine_buffer_new(device, 256);
        arcturus_engine_patch_draw batch{};
        batch.points = points;
        batch.count = 2;
        batch.instances = 2;
        batch.scale = 0.5f;
        batch.instance_stride = 24;
        batch.factors = arcturus_engine_buffer_new(device, 48);
        if (quad) {
            batch.control_indices = arcturus_engine_buffer_new(device, 18);
            batch.control_offset = 2;
            batch.patch_indices = arcturus_engine_buffer_new(device, 8);
        }
        // Reject a short last instance before recording even the first one.
        auto* bad = arcturus_engine_cb_new(q);
        auto shortLast = batch;
        shortLast.instance_stride = 48;
        CHECK_EQ(arcturus_engine_cb_draw_patches(bad, p, &pass, nullptr, nullptr, &shortLast, &vertices, nullptr,
                                                quad ? 1 : 0, nullptr, nullptr, 0, nullptr, 0, nullptr, 0), -1);
        unsigned recorded = 0;
        arcturus_engine_cb_counts(bad, nullptr, &recorded, nullptr, nullptr, nullptr);
        CHECK_EQ(recorded, 0u);
        arcturus_engine_cb_free(bad);
        for (bool tiles : {false, true}) {
            arcturus_engine_queue_set_deferred(q, tiles);
            auto* cb = arcturus_engine_cb_new(q);
            arcturus_engine_cb_set_gmem(cb, tiles);
            arcturus_engine_cb_set_gmem_binning(cb, tiles);
            arcturus_engine_cb_set_gmem_min_draws(cb, 0);
            auto rp = pass;
            auto triangle = [&] {
                return arcturus_engine_cb_draw(cb, ordinary, &rp, nullptr, nullptr, 3, 0, 3, 1,
                                               nullptr, nullptr, 0, nullptr, nullptr, 0);
            };
            CHECK_EQ(triangle(), 0);
            rp.load_action = 1;
            int rc = arcturus_engine_cb_draw_patches(cb, p, &rp, nullptr, nullptr, &batch, &vertices, nullptr,
                                                     quad ? 1 : 0, nullptr, nullptr, 0, nullptr, 0, nullptr, 0);
            CHECK_EQ(rc, 0);
            if (rc) std::printf("patch draw: %s\n", arcturus_engine_error());
            if (tiles) CHECK(std::strstr(arcturus_engine_cb_gmem_refusal(cb), "tessellation") != nullptr);
            CHECK_EQ(triangle(), 0);
            arcturus_engine_cb_counts(cb, nullptr, &recorded, nullptr, nullptr, nullptr);
            CHECK_EQ(recorded, 4u);
            arcturus_engine_cb_commit(cb, nullptr, nullptr);
            arcturus_engine_cb_wait(cb);
            CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
            if (*arcturus_engine_cb_error(cb)) std::printf("patch packet: %s\n", arcturus_engine_cb_error(cb));
            unsigned tiled = 0;
            arcturus_engine_cb_gmem_counts(cb, &tiled, nullptr);
            CHECK_EQ(tiled, tiles ? 1u : 0u);  // the preceding ordinary draw can still use GMEM
            arcturus_engine_cb_free(cb);
        }
        arcturus_engine_queue_set_deferred(q, 0);
        arcturus_engine_buffer_free(vertices);
        arcturus_engine_buffer_free(batch.factors);
        arcturus_engine_buffer_free(batch.control_indices);
        arcturus_engine_buffer_free(batch.patch_indices);
        arcturus_engine_program_free(p);
    }
    arcturus_engine_program_free(ordinary);
    arcturus_engine_texture_free(pass.color0);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(device);
    compilerSetApple3(saved);
}

#ifdef ARCTURUS_ENGINE_MESA
// SC84 gamma red: 1.125 and 287/255 both encode to XR 921. Its decoded
// linear value (1.1246936) is above the midpoint between 0x3c7f and 0x3c80.
// Both halves pack back to the same XR code, so checking packed bytes alone
// misses truncation. Check the value reaching the float colour export.
TEST(xr_round_exports_the_nearest_half_after_transfer) {
    if (a6xx::kChipId != 0x06050002) return;
    const auto frag = bitcodeOf("tri_fc_fs");
    std::string why;
    XrWrites x;
    x.gamma = x.mask = 1;
    auto check = [&](unsigned input, const char* red) {
        auto fs = compileXrFragment(frag.data(), frag.size(), {{0,input}}, 0, x, &why);
        CHECK(fs && fs->stage.numColorOutputs == 1 && !fs->stage.colorHalf[0]);
        if (!fs) return;
        CHECK(fs->listing.find(std::string("mov.u32u32 r0.x, ") + red + "\n") != std::string::npos);
        CHECK(fs->listing.find("mov.u32u32 r0.z, 0x3e802000\n") != std::string::npos); // code 658
    };
    check(287, "0x3f900000"); // 921 -> 1.125
    check(268, "0x3f866000"); // 905 -> 1.0498046875
    check(270, "0x3f878000"); // 907 -> 1.05859375 (round down)
    // A nonconstant store must carry the explicit mode through optimisation.
    auto dynamic = bitcodeOf("tri_cflat_fs");
    auto fs = compileXrFragment(dynamic.data(), dynamic.size(), {}, 0, x, &why);
    CHECK(fs && fs->listing.find("cov.f32f16 (even)") != std::string::npos);
    auto ordinary = compileStage(dynamic.data(), dynamic.size(), &why);
    CHECK(ordinary && ordinary->listing.find("cov.f32f16") == std::string::npos);
}

TEST(xr_round_lowered_before_ir3_for_render_blend_and_compute) {
    const auto frag = bitcodeOf("tri_color_fs");
    const auto kernel = bitcodeOf("tex_fill_h");
    std::string why;
    XrWrites x;
    x.mask = x.alpha = 1;
    auto plain = compileStage(frag.data(), frag.size(), &why);
    auto xr = compileXrFragment(frag.data(), frag.size(), {}, 0, x, &why);
    if (!xr) printf("%s\n", why.c_str());
    CHECK(plain && xr && plain->words != xr->words && !xr->stage.fbRead);
    x.gamma = 1;
    x.blend.enabled = true;
    x.blend.dstRgb = x.blend.dstAlpha = 5;
    auto over = compileXrFragment(frag.data(), frag.size(), {}, 0, x, &why);
    if (!over) printf("%s\n", why.c_str());
    CHECK(over && over->stage.fbRead && over->stage.k.textures[0].fbTarget == 1);
    x.blend.srcRgb = 15;
    CHECK(!compileXrFragment(frag.data(), frag.size(), {}, 0, x, &why));
    x.blend = {};
    auto copy = compileAir(kernel.data(), kernel.size(), &why, {}, true);
    auto write = compileXrKernel(kernel.data(), kernel.size(), {}, x, &why);
    if (!write) printf("%s\n", why.c_str());
    CHECK(copy && write && write->words != copy->words && write->kernel.textures[0].write);
    x.mask = 2;
    CHECK(!compileXrKernel(kernel.data(), kernel.size(), {}, x, &why));
}
#endif

TEST(xr_round_draw_and_dispatch_share_a_cb_in_tiles_and_sysmem) {
    if (!hasCompiler() || a6xx::kChipId != 0x06050002u) return;
    auto* device = arcturus_engine_open_fake();
    arcturus_engine_enable_xr_round(1);
    arcturus_engine_device_set_xr(device, 1);
    auto* queue = arcturus_engine_queue_new(device);
    const auto kernel = bitcodeOf("tex_fill_h");
    auto* k = arcturus_engine_kernel_compile_bitcode(kernel.data(), kernel.size());
    const auto vs = bitcodeOf("tri_color_vs"), fs = bitcodeOf("tri_color_fs");
    const unsigned one[] = {1, 1, 1};
    for (unsigned fmt : {552u, 553u, 554u, 555u, 115u}) {
        auto* program = arcturus_engine_program_new_bitcode(vs.data(), vs.size(), fs.data(), fs.size(), fmt);
        auto* t = arcturus_engine_texture_new(device, 2, fmt, 512, 512, 7);
        CHECK(program && t && k);
        if (program && t && k) for (bool gmem : {false, true}) {
            arcturus_engine_program_set_blend(program, gmem, 0, 0, 1, 1, 1, 1, 15);
            auto* cb = arcturus_engine_cb_new(queue);
            arcturus_engine_cb_set_gmem(cb, gmem);
            arcturus_engine_cb_set_gmem_min_draws(cb, 0);
            int rc = arcturus_engine_cb_dispatch2(cb, k, one, one, nullptr, nullptr, 0, &t, 1, nullptr, 0);
            CHECK_EQ(rc, 0);
            if (rc) std::printf("XR dispatch: %s\n", arcturus_engine_error());
            arcturus_engine_render_pass rp{};
            rp.color0 = t;
            rp.store_action = 1;
            rp.load_action = 2;
            for (int i = 0; i < 2; ++i) {
                rc = arcturus_engine_cb_draw(cb, program, &rp, nullptr, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, nullptr, nullptr, 0);
                CHECK_EQ(rc, 0);
                if (rc) std::printf("XR draw: %s\n", arcturus_engine_error());
                rp.load_action = 1;
            }
            arcturus_engine_cb_commit(cb, nullptr, nullptr);
            arcturus_engine_cb_wait(cb);
            CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
            if (*arcturus_engine_cb_error(cb)) std::printf("XR packet: %s\n", arcturus_engine_cb_error(cb));
            unsigned tiled = 0;
            arcturus_engine_cb_gmem_counts(cb, &tiled, nullptr);
            CHECK_EQ(tiled, gmem ? 1u : 0u);
            arcturus_engine_cb_free(cb);
        }
        arcturus_engine_texture_free(t);
        arcturus_engine_program_free(program);
    }
    arcturus_engine_kernel_free(k);
    arcturus_engine_queue_free(queue);
    arcturus_engine_enable_xr_round(0);
    arcturus_engine_close(device);
}

TEST(fetch_blend_cache_is_separate_even_for_unchanged_programs) {
    if (!hasCompiler() || a6xx::kChipId != 0x06050002) return;
    auto bc = bitcodeOf("tri_fb_fs");   // swizzles the target, no legal rewrite
    CHECK(!bc.empty());
    if (bc.empty()) return;
    char tmp[] = "/tmp/arcturus-fetch-XXXXXX";
    if (!mkdtemp(tmp)) { CHECK(false); return; }
    setenv("ARCTURUS_ENGINE_CACHE", tmp, 1);
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    auto key = [&](unsigned fmt) {
        return std::string(tmp) + stageCacheFileName(bc.data(), bc.size(), {}, 0, nullptr, 1, fmt);
    };
    auto cached = [&](unsigned fmt) {
        return compileStageCached(bc.data(), bc.size(), {}, 0, nullptr, 1, fmt);
    };
    std::string why;
    CHECK(key(0) != key(70) && key(70) != key(80) && key(80) != key(0));
    auto normal = compileStage(bc.data(), bc.size(), &why);
    CHECK(normal && normal->stage.fbRead && !normal->fetchFormat && !normal->fetchRewrite);
    CHECK(!cached(70) && !cached(80));
    auto alt = compileStage(bc.data(), bc.size(), &why, {}, 0, nullptr, 1, 80);
    CHECK(alt && alt->stage.fbRead && alt->fetchFormat == 80 && !alt->fetchRewrite);
    CHECK(alt && normal && alt->words == normal->words);
    struct utimbuf old = {1000000000, 1000000000};
    CHECK(utime(key(80).c_str(), &old) == 0);
    auto disk = cached(80);
    CHECK(disk && disk->stage.fbRead && disk->fetchFormat == 80 && !disk->fetchRewrite);
    CHECK(rename(key(80).c_str(), key(70).c_str()) == 0);
    CHECK(!cached(70));
    CHECK(rename(key(70).c_str(), key(0).c_str()) == 0);
    CHECK(!cached(0));
    for (unsigned fmt : {0u, 70u, 80u}) unlink(key(fmt).c_str());
    unsetenv("ARCTURUS_ENGINE_CACHE");
    CHECK(rmdir(tmp) == 0);
}

TEST(fetch_blend_and_xr_choose_the_right_fragment_in_one_queue) {
    if (!hasCompiler() || a6xx::kChipId != 0x06050002u) return;
    auto* device = arcturus_engine_open_fake();
    arcturus_engine_enable_xr_round(1);
    arcturus_engine_device_set_xr(device, 1);
    auto* queue = arcturus_engine_queue_new(device);
    const auto vs = bitcodeOf("tri_color_vs"), over = bitcodeOf("tri_over83_fs"), flat = bitcodeOf("tri_color_fs");
    CHECK(!over.empty());
    for (bool tiled : {false, true}) {
        // Alternate ordinary, extended-range and ordinary writes with both trials
        // armed. The XR blend has to read the target before per-write rounding.
        for (unsigned format : {80u, 552u, 70u}) {
            bool extended = format == 552;
            const auto& fs = extended ? flat : over;
            auto* p = arcturus_engine_program_new_bitcode(vs.data(),vs.size(),fs.data(),fs.size(),format);
            auto* t = arcturus_engine_texture_new(device,2,format,512,512,7);
            CHECK(p && t);
            if (p && t) {
                if (extended) arcturus_engine_program_set_blend(p,1,0,0,1,5,1,5,15);
                arcturus_engine_program_trial_fetch(p,fs.data(),fs.size(),nullptr,0);
                auto* cb = arcturus_engine_cb_new(queue);
                arcturus_engine_cb_enable_pass_log(cb,0,0);
                arcturus_engine_cb_set_fetch_log(cb);
                arcturus_engine_cb_set_gmem(cb,tiled);
                arcturus_engine_cb_set_gmem_min_draws(cb,0);
                arcturus_engine_render_pass pass{};
                pass.color0 = t;
                pass.load_action = 2;
                pass.store_action = 1;
                CHECK_EQ(arcturus_engine_cb_draw(cb,p,&pass,nullptr,nullptr,3,0,3,1,nullptr,nullptr,0,nullptr,nullptr,0),0);
                arcturus_engine_program_free(p);
                p = nullptr;
                arcturus_engine_cb_commit(cb,nullptr,nullptr);
                arcturus_engine_cb_wait(cb);
                CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
                std::string log;
                arcturus_engine_cb_log_passes(cb,0,0,[](const char* s,void* ctx) {
                    *static_cast<std::string*>(ctx) += s;
                    return 1;
                },&log);
                CHECK(log.find(extended ? "fetch=1 converted=0 over=0" : "fetch=0 converted=1 over=1") != std::string::npos);
                unsigned passes = 0;
                arcturus_engine_cb_gmem_counts(cb,&passes,nullptr);
                CHECK_EQ(passes, tiled ? 1u : 0u);
                arcturus_engine_cb_free(cb);
            }
            if (p) arcturus_engine_program_free(p);
            if (t) arcturus_engine_texture_free(t);
        }
    }
    arcturus_engine_queue_free(queue);
    arcturus_engine_enable_xr_round(0);
    arcturus_engine_close(device);
}

#ifdef ARCTURUS_ENGINE_MESA
TEST(xr_round_distinguishes_mrt_slots_and_uses_the_ms_sample_for_blending) {
    if (a6xx::kChipId != 0x06050002) return;
    auto bc = bitcodeOf("tri_mrt_fs");
    CHECK(!bc.empty());
    std::string why;
    XrWrites x;
    x.mask = x.gamma = x.alpha = 2;
    x.more[0].enabled = true;
    x.more[0].srcRgb = 11;
    x.more[0].srcAlpha = 13;
    x.more[0].dstRgb = x.more[0].dstAlpha = 1;
    x.constant[0] = x.constant[3] = .25f;
    for (unsigned n : {1u, 2u, 4u}) {
        x.samples = n;
        auto fs = compileXrFragment(bc.data(),bc.size(),{},0,x,&why);
        if (!fs) std::printf("XR slots: %s\n",why.c_str());
        CHECK(fs && fs->stage.fbRead && fs->stage.numColorOutputs == 2);
        if (!fs) continue;
        CHECK_EQ(fs->stage.k.textures[0].fbTarget, 2u);
        CHECK((fs->stage.k.textures[0].dim == kTexDimMS) == (n > 1));
        CHECK((fs->stage.sampleIdRegid != a6xx::kRegidNone) == (n > 1));
        XrWrites both = x;
        both.mask |= 1u;
        both.blend.enabled = true;
        both.blend.srcRgb = 10;
        both.blend.dstRgb = both.blend.dstAlpha = 1;
        auto two = compileXrFragment(bc.data(),bc.size(),{},0,both,&why);
        CHECK(two && two->stage.fbRead && two->stage.k.textures[0].fbTarget + two->stage.k.textures[1].fbTarget == 3);
    }
    x.mask = 4;
    CHECK(!compileXrFragment(bc.data(),bc.size(),{},0,x,&why));
    x.mask = 2;
    x.more[0].srcRgb = 15;
    CHECK(!compileXrFragment(bc.data(),bc.size(),{},0,x,&why));
    for (unsigned n : {2u,4u}) for (unsigned fmt = 552; fmt <= 555; ++fmt) {
        auto* p = xrResolveProgram(n,PixelFormat(fmt),&why);
        if (!p) std::printf("XR reduce: %s\n",why.c_str());
        CHECK(p && p->samples==1 && !p->fs.fbRead && p->fs.numColorOutputs==1 && p->fs.k.textures[0].dim==kTexDimMS);
        CHECK(p && p == xrResolveProgram(n,PixelFormat(fmt),&why));
    }
    CHECK(!xrResolveProgram(1,PixelFormat(552),&why));
    CHECK(!xrResolveProgram(4,PixelFormat(70),&why));
}

TEST(xr_round_mrt_msaa_reduces_the_right_attachments_in_both_routes) {
    if (a6xx::kChipId != 0x06050002) return;
    auto* d = arcturus_engine_open_fake();
    arcturus_engine_device_set_xr(d,1);
    auto* q = arcturus_engine_queue_new(d);
    const auto vs = bitcodeOf("tri_flat_vs"), fs = bitcodeOf("tri_mrt_fs");
    CHECK(!vs.empty() && !fs.empty());
    uint64_t oldBytes = 0, newBytes = 0;
    arcturus_engine_enable_xr_round(0);
    CHECK_EQ(arcturus_engine_device_texture_plan_bytes(d,4,555,256,256,1,1,4,4,&oldBytes),0);
    arcturus_engine_enable_xr_round(1);
    CHECK_EQ(arcturus_engine_device_texture_plan_bytes(d,4,555,256,256,1,1,4,4,&newBytes),0);
    CHECK_EQ(newBytes, 2*oldBytes);
    for (unsigned n : {1u,2u,4u}) for (bool tiled : {false,true}) for (unsigned fmt0 : {70u,552u}) {
        auto* p = arcturus_engine_program_new_bitcode(vs.data(),vs.size(),fs.data(),fs.size(),fmt0);
        CHECK(p);
        if (!p) continue;
        arcturus_engine_program_set_samples(p,n);
        arcturus_engine_program_set_blend(p,1,0,0,1,1,1,1,12);
        arcturus_engine_program_set_blend_at(p,1,1,0,0,11,1,14,1,15);
        auto* cb = arcturus_engine_cb_new(q);
        arcturus_engine_cb_set_gmem(cb,tiled);
        arcturus_engine_cb_set_gmem_min_draws(cb,0);
        arcturus_engine_render_pass pass{};
        auto make = [&](unsigned fmt) {
            return n == 1 ? arcturus_engine_texture_new(d,2,fmt,256,256,5) :
                            arcturus_engine_texture_new_multisample(d,fmt,256,256,n,4);
        };
        pass.color0 = make(fmt0);
        pass.more[0].texture = make(555);
        pass.load_action = pass.more[0].load_action = 2;
        pass.store_action = 1;
        pass.more[0].store_action = n == 1;
        CHECK(pass.color0 && pass.more[0].texture);
        if (n > 1) {
            pass.resolve[0] = arcturus_engine_texture_new(d,2,fmt0,256,256,5);
            pass.resolve[1] = arcturus_engine_texture_new(d,2,555,256,256,5);
            CHECK(pass.resolve[0] && pass.resolve[1]);
        }
        for (float factor : {.25f,.5f}) {
            pass.blend_color[0] = pass.blend_color[3] = factor;
            int rc = arcturus_engine_cb_draw(cb,p,&pass,nullptr,nullptr,3,0,3,1,nullptr,nullptr,0,nullptr,nullptr,0);
            CHECK_EQ(rc,0);
            if (rc) std::printf("XR MRT draw: %s\n",arcturus_engine_error());
            pass.load_action = pass.more[0].load_action = 1;
        }
        arcturus_engine_program_free(p);
        arcturus_engine_cb_commit(cb,nullptr,nullptr);
        arcturus_engine_cb_wait(cb);
        CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
        if (*arcturus_engine_cb_error(cb)) std::printf("XR MRT packet %u %s %u: %s\n",n,tiled?"gmem":"sysmem",fmt0,arcturus_engine_cb_error(cb));
        unsigned passes=0, draws=0, dispatches=0, copies=0, clears=0, tiles=0;
        arcturus_engine_cb_counts(cb,&passes,&draws,&dispatches,&copies,&clears);
        CHECK_EQ(draws, 2u + (n == 1 ? 0u : fmt0 == 70 ? 1u : 2u));
        CHECK_EQ(copies, !tiled && n>1 && fmt0 == 70 ? 1u : 0u);
        arcturus_engine_cb_gmem_counts(cb,&tiles,nullptr);
        CHECK_EQ(tiles, tiled ? 1u : 0u);
        arcturus_engine_cb_free(cb);
        for (auto* t : {pass.color0,pass.more[0].texture,pass.resolve[0],pass.resolve[1]})
            if (t) arcturus_engine_texture_free(t);
    }
    arcturus_engine_queue_free(q);
    arcturus_engine_enable_xr_round(0);
    arcturus_engine_close(d);
}
#endif
