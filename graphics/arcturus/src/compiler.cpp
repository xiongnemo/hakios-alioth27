#include "arcturus-engine/compiler.hpp"
#include "arcturus-engine/archive.hpp"
#include <fcntl.h>
#include <cerrno>
#if defined(ARCTURUS_ENGINE_MESA) && defined(__APPLE__)
#include <CommonCrypto/CommonHMAC.h>
#elif defined(ARCTURUS_ENGINE_MESA) && defined(ARCTURUS_ARCHIVE_OPENSSL)
#include <openssl/hmac.h>
#include <openssl/rand.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <dirent.h>
#include <unistd.h>
#include <condition_variable>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <sys/stat.h>
#include <unistd.h>

#ifdef ARCTURUS_ENGINE_MESA
// Mesa's headers carry their own C++ guards (and templates behind them: no extern "C" around these) and are not clean
// under -Wextra, so the Makefile hands them in as system headers (tools/compiler.mk)
#include "nir.h"
#include "nir_air.h"
#include "ir3/ir3_compiler.h"
#include "ir3/ir3_nir.h"
#include "ir3/ir3_shader.h"
#include "common/freedreno_dev_info.h"
#include "util/ralloc.h"
#include "arcturus-engine/fetch_blend.hpp"
#include "arcturus-engine/cover_nir.hpp"
#include "arcturus-engine/a6xx.hpp"
#endif

namespace arcturus::engine {

namespace {
thread_local std::vector<LinkedFunction> tLinked;   // LinkedScope's
}

void (*stageLookedUp)() = nullptr;
static std::atomic<bool> cacheReadOnly{false};
void compilerCacheReadOnly(bool enabled) { cacheReadOnly.store(enabled); }
static std::atomic<bool> sameProbe{false};
void setSameProbe(bool enabled) { sameProbe.store(enabled); }
static std::atomic<bool> apple3Trial{false};
bool compilerSetApple3(bool enabled) { return apple3Trial.exchange(enabled); }
bool compilerApple3Enabled() { return apple3Trial.load(); }
static std::atomic<bool> isamSsboTrial{false};
bool compilerSetIsamSsbo(bool enabled) { return isamSsboTrial.exchange(enabled && ARCTURUS_ENGINE_CHIP == 650); }
bool compilerIsamSsboEnabled() { return isamSsboTrial.load(); }
static std::atomic<bool> gpuIcbTrial{false};
bool compilerSetGpuIcb(bool enabled) { return gpuIcbTrial.exchange(enabled); }
bool compilerGpuIcbEnabled() { return gpuIcbTrial.load(); }

static std::atomic<PhaseLog> phaseLog{nullptr};
void setPhaseLog(PhaseLog sink) { phaseLog.store(sink); }

bool LinkedScope::active() { return !tLinked.empty(); }
LinkedScope::LinkedScope(std::vector<LinkedFunction> functions) : saved_(std::move(tLinked)) { tLinked = std::move(functions); }
LinkedScope::~LinkedScope() { tLinked = std::move(saved_); }
thread_local const KernelStageInput* tStageIn = nullptr;   // StageInScope's

#ifdef ARCTURUS_ENGINE_MESA
bool guessStageInput(const void* bitcode, size_t size, uint32_t firstBuffer, KernelStageInput* out) {
    static const struct { const char* name; uint32_t format, bytes; } kTypes[] = {
        {"float", 28, 4}, {"float2", 29, 8}, {"float3", 30, 12}, {"float4", 31, 16}, {"half", 53, 2}, {"half2", 25, 4},
        {"half3", 26, 6}, {"half4", 27, 8}, {"int", 32, 4}, {"int2", 33, 8}, {"int3", 34, 12}, {"int4", 35, 16},
        {"uint", 36, 4}, {"uint2", 37, 8}, {"uint3", 38, 12}, {"uint4", 39, 16}, {"uchar4", 3, 4}, {"char4", 6, 4},
        {"ushort2", 13, 4}, {"ushort4", 15, 8}, {"short2", 16, 4}, {"short4", 18, 8}, {"uchar", 45, 1}, {"ushort", 49, 2},
    };
    void* mem = ralloc_context(nullptr);
    unsigned locations[31];
    const char* types[31];
    const int n = air_module_stage_in(mem, bitcode, size, locations, types, 31);
    out->attributes.clear();
    out->layouts.clear();
    for (int i = 0; i < n && i < 31; i++) {
        const char* t = types[i];
        if (std::strncmp(t, "packed_", 7) == 0) t += 7;
        uint32_t format = 31, bytes = 16;
        for (const auto& k : kTypes)
            if (std::strcmp(k.name, t) == 0) format = k.format, bytes = k.bytes;
        const uint32_t buffer = firstBuffer - uint32_t(i);
        out->attributes.push_back(KernelStageInput::Attribute{locations[i], format, 0, buffer});
        out->layouts.push_back(KernelStageInput::Layout{buffer, bytes, 5, 1});
    }
    ralloc_free(mem);
    return n > 0;
}
#else
bool guessStageInput(const void*, size_t, uint32_t, KernelStageInput*) { return false; }
#endif
StageInScope::StageInScope(const KernelStageInput* input) : saved_(tStageIn) { tStageIn = input; }
StageInScope::~StageInScope() { tStageIn = saved_; }

#ifndef ARCTURUS_ENGINE_MESA

std::unique_ptr<CompiledPatchVertex> compilePatchVertex(bool, bool, unsigned, unsigned, unsigned, std::string* why, const PatchInputs*) {
    if (why) *why = "no patch vertex compiler in this build";
    return nullptr;
}

std::unique_ptr<CompiledHull> compilePatchHull(bool, bool, bool, unsigned, unsigned, std::string* why) {
    if (why) *why = "no tessellation compiler in this build";
    return nullptr;
}

std::unique_ptr<CompiledDomain> compilePatchDomain(const void*, size_t, const CompiledHull&, std::string* why, const FunctionConstants&, uint32_t) {
    if (why) *why = "no patch domain compiler in this build";
    return nullptr;
}

std::unique_ptr<CompiledStage> compileXrFragment(const void*, size_t, const FunctionConstants&, uint32_t,
                                                const XrWrites&, std::string* why) {
    if (why) *why = "no XR fragment compiler in this build";
    return nullptr;
}
std::unique_ptr<CompiledKernel> compileXrKernel(const void*, size_t, const FunctionConstants&, const XrWrites&, std::string* why) {
    if (why) *why = "no XR image compiler in this build";
    return nullptr;
}

bool hasCompiler() { return false; }
const Program* smallClearProgram(PixelFormat) { return nullptr; }
const Program* xrResolveProgram(uint32_t, PixelFormat, std::string* why) {
    if (why) *why = "an XR resolve needs the Mesa compiler";
    return nullptr;
}
const Program* depthReductionProgram(uint32_t, bool, std::string* why) {
    *why = "a Min/Max depth resolve needs the Mesa compiler";
    return nullptr;
}
bool compilerProbe(unsigned, unsigned*) { return false; }

std::unique_ptr<CompiledKernel> compileAir(const void*, size_t, std::string* why, const FunctionConstants&, bool) {
    *why = "no compiler in this build: it is linked in with MESA_BUILD= (tools/compiler.mk), and was not";
    return nullptr;
}

std::unique_ptr<CompiledStage> compileStage(const void*, size_t, std::string* why, const FunctionConstants&, uint32_t, const KnownBuffer*, uint32_t, uint32_t) {
    *why = "no compiler in this build: it is linked in with MESA_BUILD= (tools/compiler.mk), and was not";
    return nullptr;
}

std::unique_ptr<CompiledStage> compileStageCached(const void*, size_t, const FunctionConstants&, uint32_t, const KnownBuffer*, uint32_t, uint32_t) { return nullptr; }

const char* compilerBuild() { return "none"; }
uint32_t stageCacheGen() { return 0; }

std::unique_ptr<CompiledProgram> linkProgram(std::shared_ptr<CompiledStage>, std::shared_ptr<CompiledStage>, PixelFormat, std::string* why) {
    *why = "no compiler in this build: it is linked in with MESA_BUILD= (tools/compiler.mk), and was not";
    return nullptr;
}

bool functionReflection(const void*, size_t, std::string*, std::string* why) {
    *why = "no compiler in this build: it is linked in with MESA_BUILD= (tools/compiler.mk), and was not";
    return false;
}
bool argumentBufferLayout(const void*, size_t, uint32_t, std::vector<std::pair<uint32_t, uint32_t>>*, std::string* why) {
    *why = "no compiler in this build: it is linked in with MESA_BUILD= (tools/compiler.mk), and was not";
    return false;
}

bool knownBufferControlBytes(const void*, size_t, const FunctionConstants&, uint32_t, size_t, std::vector<uint8_t>*, std::string* why) {
    *why = "no compiler in this build: it is linked in with MESA_BUILD= (tools/compiler.mk), and was not";
    return false;
}

std::string stageCacheFileName(const void*, size_t, const FunctionConstants&, uint32_t, const KnownBuffer*, uint32_t, uint32_t) { return {}; }

void trimCompilerCaches(unsigned& stages, unsigned& kernels) { stages = kernels = 0; }
unsigned stageCachePrune() { return 0; }   // (no compiler, no stages of its own: nothing to take away)

#else

namespace {

// the refusal when Mesa's table has no row for a6xx.hpp's chip
constexpr const char* kNoCompiler = ARCTURUS_ENGINE_CHIP == 635 ? "ir3 has no compiler for chip 0x06030500" : "ir3 has no compiler for chip 0x06050002";

// A compiler for the chip, as the kernel names it (Mesa's table resolves 0x06030500 to the Adreno 7c+ Gen 3 row, and
// the A650's 0x06050002 to its GPUId(650) row, a6xx_gen3: the ir3 features of that generation follow), one for
// each thread that compiles: ir3 keeps state in the compiler object (compileStage turns its preamble off and on again),
// and with one for the process and a lock around every compilation the window server's thread waited for whatever the
// specialising thread had begun -- 1 to 2.5 s an uber shader variant on the phone, 140 of them behind Settings, and a
// buffer took up to 5 s from made to committed (logs/064041-run.log). The front end keeps nothing between calls. What
// one thread compiles is what the same compilation alone makes: sweep -j compares them word for word.
struct ThreadCompiler {
    ir3_compiler* compiler = nullptr;
    ThreadCompiler() {
        fd_dev_id id{};
        id.gpu_id = 0;
        id.chip_id = a6xx::kChipId;
        // A framebuffer fetch (nir_texop_txf_ms_fb) through the FS's own texture table, at the slot after its last
        // texture, as turnip has it (tu_device.cc: -1): the zero default would make it a bindless read of descriptor
        // set 0, which this driver never binds
        ir3_compiler_options options{};
        options.bindless_fb_read_descriptor = -1;
        options.disable_cache = true;
        // the GLSL type cache, which ir3 uses for the driver UBOs' types (get_driver_ubo_type: a module's constant table
        // is read through one); a reference for each compiler, given back with it
        glsl_type_singleton_init_or_ref();
        compiler = ir3_compiler_create(nullptr, &id, fd_dev_info_raw(&id), &options);
    }
    ~ThreadCompiler() {
        if (compiler != nullptr) ir3_compiler_destroy(compiler);
        glsl_type_singleton_decref();
    }
};

ir3_compiler* theCompiler() {
    thread_local ThreadCompiler mine;   // (made at a thread's first compilation, gone with the thread)
    return mine.compiler;
}

// ir3 reads IR3_SHADER_DEBUG once per process. Configure it before the first
// compiler on the device thread. The flag names are fixed, never user input.
// Record the bits ir3 actually accepted, even when the requested run must be
// rejected (for example, if another client initialized Mesa first).
struct Probe {
    unsigned mask = 0, flags = 0;
    bool ready = false;
};

const Probe& probe(unsigned requested = 0) {
    static const Probe mode = [requested] {
        Probe out;
        if (!requested || a6xx::kChipId != 0x06050002u || requested > 255 || getenv("IR3_SHADER_DEBUG")) return out;
        static constexpr struct { unsigned bit, flag; const char* name; } settings[] = {
            {0x01, IR3_DBG_NOEARLYPREAMBLE, "noearlypreamble"},
            {0x02, IR3_DBG_NOPREAMBLE,      "nopreamble"},
            {0x04, IR3_DBG_NOFP16,          "nofp16"},
            {0x08, IR3_DBG_NOUBOOPT,        "nouboopt"},
            {0x10, IR3_DBG_FULLSYNC,        "fullsync"},
            {0x40, IR3_DBG_FORCES2EN,       "forces2en"},
            {0x80, IR3_DBG_EXPANDRPT,       "expandrpt"},
        };
        std::string names;
        unsigned expected = 0;
        for (auto s : settings) {
            if (!(s.bit & requested)) continue;
            if (!names.empty()) names += ',';
            names += s.name;
            expected |= s.flag;
        }
        if (!names.empty() && setenv("IR3_SHADER_DEBUG", names.c_str(), 0)) return out;
        auto* compiler = theCompiler();
        if (!names.empty()) unsetenv("IR3_SHADER_DEBUG");
        if (!compiler) return out;
        out.flags = unsigned(ir3_shader_debug);
        out.mask = requested & 0x20u;  // front-end scratch policy
        for (auto s : settings)
            if (out.flags & s.flag) out.mask |= s.bit;
        out.ready = out.flags == expected;
        return out;
    }();
    return mode;
}

bool refuse(std::string* why, const std::string& text) {
    *why = text;
    return false;
}

// KernelTextureDim from the NIR's sampler dimension; false, with the dimension's name, for the ones no Texture can be
// made of yet (a buffer texture, a rectangle, a multisampled or subpass image): the dispatch would otherwise bind a 2D
// texture to a txf_ms and read numbers neither right nor obviously wrong
bool textureDim(glsl_sampler_dim dim, uint8_t* out, const char** name) {
    switch (dim) {
    case GLSL_SAMPLER_DIM_1D: *out = kTexDim1D; return true;
    case GLSL_SAMPLER_DIM_2D: *out = kTexDim2D; return true;
    case GLSL_SAMPLER_DIM_3D: *out = kTexDim3D; return true;
    case GLSL_SAMPLER_DIM_CUBE: *out = kTexDimCube; return true;
    case GLSL_SAMPLER_DIM_RECT: *name = "a rectangle"; return false;
    case GLSL_SAMPLER_DIM_BUF: *name = "a texture buffer"; return false;
    case GLSL_SAMPLER_DIM_MS: *out = kTexDimMS; return true;   // texture2d_ms.read(coord, sample): a txf_ms, the sample in its own source
    default: *name = "of a dimension no texture here has"; return false;
    }
}

// The element class Apple DECLARED for a texture argument, read off air.arg_type_name ("texture2d<half, write>",
// "texture2d<uint, read>", "texture2d_array<ushort, sample>" ...): the scalar type between the first '<' and the next ','
// or '>'. False when the name has no such type (a sampler, a buffer, an unknown spelling).
bool declaredElement(const std::string& typeName, uint8_t* element) {
    size_t lt = typeName.find('<');
    if (lt == std::string::npos) return false;
    size_t b = lt + 1;
    while (b < typeName.size() && typeName[b] == ' ') b++;
    size_t e = b;
    while (e < typeName.size() && typeName[e] != ',' && typeName[e] != '>' && typeName[e] != ' ') e++;
    std::string t = typeName.substr(b, e - b);
    if (t == "half" || t == "float" || t == "bfloat") *element = kElemFloat;
    else if (t == "uint" || t == "ushort" || t == "uchar") *element = kElemUint;
    else if (t == "int" || t == "short" || t == "char") *element = kElemInt;
    else return false;
    return true;
}

uint8_t elementOf(nir_alu_type t) {
    switch (nir_alu_type_get_base_type(t)) {
    case nir_type_uint: return kElemUint;
    case nir_type_int: return kElemInt;
    default: return kElemFloat;
    }
}

// What the kernel's instructions do with each Metal texture and sampler index, read off the NIR the front end produced,
// before ir3 lowers and consumes it (ir3 clones it: ir3_context.c:68). This is the source of Kernel::textures,
// numTextureSlots and samplerMask (kernel.hpp says why ir3's own num_samp cannot be): a nir_tex_instr addresses
// texture_index through the texture table (Metal's [[texture(n)]], air_intrinsics.c:2536) and, for the ops that
// sample, sampler_index through the sampler table ([[sampler(m)]], :2537; a txf names 0 and reads no sampler:
// nir_tex_instr_need_sampler); an image intrinsic addresses src[0], a constant the front end wrote from the binding
// (air_intrinsics.c:2306-2347), through IBO slot numSsbos + index (ir3_image.c:50-52). The front end emits no deref,
// no handle and no texture_offset, so a non-constant index is refused by name rather than guessed at.
bool walkTextures(nir_shader* nir, Kernel& k, uint32_t* highestSampler, std::string* why, const air_shader_info& info) {
    const std::string name = nir->info.name ? nir->info.name : "the kernel";
    *highestSampler = 0;
    bool anySampler = false;
    auto slot = [&](uint32_t index, const char* what, KernelTexture** out) -> bool {
        if (index >= kMaxTextureSlots) {
            return refuse(why, name + " addresses " + what + " " + std::to_string(index) + ": the tables hold " + std::to_string(kMaxTextureSlots) +
                                   " (0 to " + std::to_string(kMaxTextureSlots - 1) + ")");
        }
        *out = &k.textures[index];
        return true;
    };
    nir_foreach_function_impl(impl, nir) {
        nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
                if (instr->type == nir_instr_type_tex) {
                    nir_tex_instr* tex = nir_instr_as_tex(instr);
                    if (nir_tex_instr_src_index(tex, nir_tex_src_texture_offset) >= 0 || nir_tex_instr_src_index(tex, nir_tex_src_sampler_offset) >= 0 ||
                        nir_tex_instr_src_index(tex, nir_tex_src_texture_handle) >= 0 || nir_tex_instr_src_index(tex, nir_tex_src_sampler_handle) >= 0 ||
                        nir_tex_instr_src_index(tex, nir_tex_src_texture_deref) >= 0 || nir_tex_instr_src_index(tex, nir_tex_src_sampler_deref) >= 0) {
                        return refuse(why, name + " samples a texture or sampler chosen at run time: only Metal's own [[texture(n)]] and [[sampler(m)]] indices are served");
                    }
                    KernelTexture* t = nullptr;
                    if (!slot(tex->texture_index, "texture", &t)) return false;
                    const char* dimName = nullptr;
                    uint8_t dim = 0;
                    if (!textureDim(tex->sampler_dim, &dim, &dimName)) {
                        return refuse(why, name + ": texture " + std::to_string(tex->texture_index) + " is " + dimName + ": not served yet");
                    }
                    if (t->kind == kTexImage) {
                        // the front end makes an index a TEXTURE or an IMAGE resource, never both (air_to_nir.c:2205-2223)
                        return refuse(why, name + " both samples and stores through texture " + std::to_string(tex->texture_index));
                    }
                    t->kind = kTexSampled;
                    t->dim = dim;
                    t->isArray = tex->is_array ? 1 : 0;
                    // Size and LOD queries say nothing about the texel class. If we only have
                    // queries, use the declaration. An actual texel read still takes precedence
                    // and is checked against that declaration below.
                    if (!nir_tex_instr_is_query(tex)) {
                        t->element = elementOf(tex->dest_type);
                    } else if (!t->read) {
                        for (unsigned i = 0; i < info.num_resources; i++) {
                            const air_resource& r = info.resources[i];
                            if (r.kind == AIR_RESOURCE_TEXTURE && r.index == tex->texture_index && r.type_name) {
                                declaredElement(r.type_name, &t->element);
                                break;
                            }
                        }
                    }
                    t->bits = 0;
                    t->read = 1;
                    if (nir_tex_instr_need_sampler(tex)) {
                        if (tex->sampler_index >= kMaxTextureSlots) {
                            return refuse(why, name + " addresses sampler " + std::to_string(tex->sampler_index) + ": the tables hold " +
                                                   std::to_string(kMaxTextureSlots) + " (0 to " + std::to_string(kMaxTextureSlots - 1) + ")");
                        }
                        k.samplerMask |= 1u << tex->sampler_index;
                        if (!anySampler || tex->sampler_index > *highestSampler) *highestSampler = tex->sampler_index;
                        anySampler = true;
                    }
                } else if (instr->type == nir_instr_type_intrinsic) {
                    nir_intrinsic_instr* in = nir_instr_as_intrinsic(instr);
                    bool load = in->intrinsic == nir_intrinsic_image_load, store = in->intrinsic == nir_intrinsic_image_store;
                    bool size = in->intrinsic == nir_intrinsic_image_size || in->intrinsic == nir_intrinsic_image_levels || in->intrinsic == nir_intrinsic_image_samples;
                    if (in->intrinsic == nir_intrinsic_image_atomic || in->intrinsic == nir_intrinsic_image_atomic_swap) {
                        return refuse(why, name + " uses an image atomic: not served yet");
                    }
                    if (!load && !store && !size) continue;
                    if (!nir_src_is_const(in->src[0])) {
                        // an image at a mip level known only at run time (the front end's level slots): every slot of every
                        // such binding takes this access's shape, each naming its level of the binding (KernelTexture)
                        bool levels = false;
                        for (unsigned r = 0; nir->info.stage == MESA_SHADER_COMPUTE && r < info.num_resources; r++) {
                            const air_resource& res = info.resources[r];
                            if (res.level_of_plus1 == 0) continue;
                            KernelTexture* t = nullptr;
                            if (!slot(res.index, "image", &t)) return false;
                            uint8_t dim = 0;
                            const char* dimName = nullptr;
                            if (!textureDim(nir_intrinsic_image_dim(in), &dim, &dimName)) {
                                return refuse(why, name + ": an image at a run-time level is " + dimName + ": not served yet");
                            }
                            t->kind = kTexImage;
                            t->dim = dim;
                            t->isArray = nir_intrinsic_image_array(in) ? 1 : 0;
                            t->levelOf = uint8_t(res.level_of_plus1);
                            t->level = res.level == ~0u ? 0xff : uint8_t(res.level);
                            if (store) {
                                t->element = elementOf(nir_intrinsic_src_type(in));
                                t->bits = uint8_t(nir_src_bit_size(in->src[3]));
                                t->write = 1;
                            } else if (load) {
                                t->element = elementOf(nir_intrinsic_dest_type(in));
                                t->bits = uint8_t(in->def.bit_size);
                                t->read = 1;
                            }
                            levels = true;
                        }
                        if (levels) continue;
                        return refuse(why, name + " stores or loads through an image chosen at run time: only Metal's own [[texture(n)]] indices are served");
                    }
                    uint32_t index = uint32_t(nir_src_as_uint(in->src[0]));
                    KernelTexture* t = nullptr;
                    if (!slot(index, "image", &t)) return false;
                    const char* dimName = nullptr;
                    uint8_t dim = 0;
                    if (!textureDim(nir_intrinsic_image_dim(in), &dim, &dimName)) {
                        return refuse(why, name + ": image " + std::to_string(index) + " is " + dimName + ": not served yet");
                    }
                    if (t->kind == kTexSampled) {
                        return refuse(why, name + " both samples and stores through texture " + std::to_string(index));
                    }
                    t->kind = kTexImage;
                    t->dim = dim;
                    t->isArray = nir_intrinsic_image_array(in) ? 1 : 0;
                    // the width is the value's own (the front end's src_type/dest_type carry the class without a size:
                    // "src_type=uint" in the listings); a half image stores a 16-bit value
                    if (store) {
                        t->element = elementOf(nir_intrinsic_src_type(in));
                        t->bits = uint8_t(nir_src_bit_size(in->src[3]));
                        t->write = 1;
                    } else if (load) {
                        t->element = elementOf(nir_intrinsic_dest_type(in));
                        t->bits = uint8_t(in->def.bit_size);
                        t->read = 1;
                    }
                }
            }
        }
    }
    k.numTextureSlots = 0;
    for (uint32_t i = 0; i < kMaxTextureSlots; i++) {
        if (k.textures[i].kind == kTexSampled) k.numTextureSlots = i + 1;
    }
    return true;
}

// --- the road from bitcode to an assembled variant, shared by compileAir and compileStage --------------------------------
// One record per request. Time outside Mesa (including cache lookup, waiting for another compile and saving
// the result) stays separate. Retry passes without a preamble accrue to the same record. No clock reads when off.
struct Phases {
    enum Part { Other, Air, Copy, Fold, Lower, Finalize, Post, Ir3, Assemble, KeptLock, KeptWait, Count };
    using Clock = std::chrono::steady_clock;
    PhaseLog sink;
    Clock::time_point start, last;
    Part part = Other;
    double ms[Count]{};
    unsigned attempts = 0, copies = 0;

    Phases() : sink(phaseLog.load()) {
        if (!sink) {
            static const bool enabled = [] {
                const char* value = getenv("ARCTURUS_ENGINE_PHASES");
                return value && strcmp(value, "1") == 0;
            }();
            if (enabled) sink = [](const char* line) { std::fprintf(stderr, "%s\n", line); };
        }
        if (sink) start = last = Clock::now();
    }

    void begin(Part next) {
        if (!sink) return;
        auto now = Clock::now();
        ms[part] += std::chrono::duration<double, std::milli>(now - last).count();
        last = now;
        part = next;
    }

    template<typename T>
    std::unique_ptr<T> result(std::unique_ptr<T> value, bool hit) {
        if (sink) {
            begin(Other);
            char line[640];
            std::snprintf(line, sizeof(line),
                          "compile phases: chip=%#x name=%.96s status=%s attempts=%u total_ms=%.3f air_ms=%.3f copy_ms=%.3f fold_ms=%.3f "
                          "lower_ms=%.3f finalize_ms=%.3f post_ms=%.3f ir3_ms=%.3f asm_ms=%.3f other_ms=%.3f "
                          "kept_lock_ms=%.3f kept_wait_ms=%.3f copies=%u",
                          a6xx::kChipId, value ? value->name.c_str() : "-", !value ? "refused" : hit ? "hit" : "compiled", attempts,
                          std::chrono::duration<double, std::milli>(last - start).count(), ms[Air], ms[Copy], ms[Fold],
                          ms[Lower], ms[Finalize], ms[Post], ms[Ir3], ms[Assemble], ms[Other], ms[KeptLock], ms[KeptWait], copies);
            sink(line);
        }
        return value;
    }
};

// The front end's output and everything ir3 built on it, freed together when the compile is over (the Kernel and the
// Stage copy what they keep: the words, the immediates, the tables).
struct Translation {
    bool sampleBuffers = compilerIsamSsboEnabled();
    CoverPosition cover{};
    std::vector<InputLane> inputLanes;
    void* mem = nullptr;                  // ralloc context: the function constants, the NIR, the front end's info
    nir_shader* nir = nullptr;
    air_shader_info info{};
    ir3_shader* shader = nullptr;         // the hand-built shader; its variant hangs off it
    ir3_shader_variant* v = nullptr;
    uint32_t* bin = nullptr;              // the assembled binary (ralloc'd under the variant)
    uint8_t fbTargets[kMaxTextureSlots] = {};   // lowerFbRead's slots: n + 1 where colour attachment n is read
    uint32_t fetchFormat = 0, fetchRewrite = 0;
    uint32_t fbSamples = 1;               // the samples of the targets those slots read (compileStage's FB_SAMPLES)
    Phases* timing;
    explicit Translation(Phases* phases = nullptr) : timing(phases) {}
    void begin(Phases::Part part) { if (timing) timing->begin(part); }
    Translation(const Translation&) = delete;
    Translation& operator=(const Translation&) = delete;
    ~Translation() {
        if (shader != nullptr) ralloc_free(shader);
        if (mem != nullptr) ralloc_free(mem);
    }
    const char* name() const { return nir != nullptr && nir->info.name ? nir->info.name : "the function"; }
};

// AIR to NIR: the front end, with the module's function constants as the pipeline supplied them (the rest not
// supplied: the front end tells the module so, and reads them as zero)
// a load of the known buffer at a constant offset inside its bytes: those bytes, as the load's components
bool foldKnownLoad(nir_builder* b, nir_intrinsic_instr* intr, void* data) {
    const KnownBuffer* known = static_cast<const KnownBuffer*>(data);
    if (intr->intrinsic != nir_intrinsic_load_ubo || !nir_src_is_const(intr->src[0]) || !nir_src_is_const(intr->src[1])) return false;
    if (nir_src_as_uint(intr->src[0]) != known->binding) return false;
    const unsigned bits = intr->def.bit_size, comps = intr->def.num_components;
    const uint64_t at = nir_src_as_uint(intr->src[1]);
    if (bits % 8 != 0 || at + uint64_t(comps) * (bits / 8) > known->bytes.size()) return false;
    if (!known->fold.empty()) {
        // (a read of bytes not all known stays a read: the draw's buffer has them)
        if (at + uint64_t(comps) * (bits / 8) > known->fold.size()) return false;
        for (uint64_t i = at; i < at + uint64_t(comps) * (bits / 8); i++) {
            if (known->fold[i] == 0) return false;
        }
    }
    nir_const_value values[NIR_MAX_VEC_COMPONENTS];
    for (unsigned c = 0; c < comps; c++) {
        uint64_t v = 0;
        memcpy(&v, known->bytes.data() + at + c * (bits / 8), bits / 8);   // (little-endian, as the GPU reads it)
        values[c] = nir_const_value_for_raw_uint(v, bits);
    }
    b->cursor = nir_before_instr(&intr->instr);
    nir_def_replace(&intr->def, nir_build_imm(b, comps, bits, values));
    return true;
}

// The front end's NIR of the modules specialised (translate with a known buffer), each translated once into a ralloc
// context of its own that is never freed: the front end's info points into it, and each specialisation gets a clone of
// the NIR with that info. Several threads specialise at once (each with its compiler): the list is under a lock, and a
// clone reads a kept NIR, which nothing writes once kept. Never more than kKeptTranslations and none given up (an info
// handed out must stay good): CoreAnimation's iOS 27 has two uber shaders.
struct KeptTranslation {
    uint64_t key;
    const nir_shader* nir;
    air_shader_info info;
};
// (never destroyed, as the contexts are not: the list is what holds them, and destroyed at exit it left them reachable
// from nothing -- LeakSanitizer's 448 KB "leaked" in 168 blocks -- while a queue's thread still compiling as the process
// ends would have taken a destroyed lock)
std::mutex& gKeptLock = *new std::mutex;
std::condition_variable& gKeptChanged = *new std::condition_variable;
std::vector<KeptTranslation>& gKept = *new std::vector<KeptTranslation>;
std::vector<uint64_t>& gTranslating = *new std::vector<uint64_t>;   // (under gKeptLock) the keys a thread is translating now: the others wait for it
constexpr size_t kKeptTranslations = 6;

// Mesa 25.0.7's whole-shader clone uses a private remap table, including the pending phi sources (nir_clone.c).
// Only the destination's use lists and ralloc tree change. Each request has its own t.mem, so independent variants
// can copy even the same immutable shader at once. Include the publishing thread's copy in the same measurement.
void cloneKept(Translation& t, const nir_shader* source) {
    if (t.timing) ++t.timing->copies;
    t.begin(Phases::Copy);
    t.nir = nir_shader_clone(t.mem, source);
    t.begin(Phases::Other);
    t.nir->options = ir3_get_compiler_options(theCompiler());
}

// Get a clone of KEY's kept NIR, or mark KEY as this thread's to translate (doneTranslating after).
// A thread that asks while another translates KEY waits for that one: the first specialisations of a module came three
// at a time, one to each queue of the plug-in, and each translated the whole uber shader (3.6 to 9.6 s on the phone).
void translatedAgain(uint64_t key, Translation& t) {
    t.begin(Phases::KeptLock);
    std::unique_lock<std::mutex> g(gKeptLock);
    t.begin(Phases::Other);
    for (;;) {
        for (const KeptTranslation& k : gKept) {
            if (k.key != key) continue;
            // The vector can grow once unlocked. Only its values, never a reference to the entry, may escape.
            const nir_shader* source = k.nir;
            t.info = k.info;
            g.unlock();
            cloneKept(t, source);
            return;
        }
        if (std::find(gTranslating.begin(), gTranslating.end(), key) == gTranslating.end()) break;
        t.begin(Phases::KeptWait);
        gKeptChanged.wait(g);
        t.begin(Phases::Other);
    }
    gTranslating.push_back(key);
}

// Publish the translation before making even the first copy. Wake waiters on every outcome, including a refusal or
// a full cache: in those cases leave the caller responsible for freeing the original context.
bool doneTranslating(uint64_t key, Translation& t) {
    t.begin(Phases::KeptLock);
    std::unique_lock<std::mutex> g(gKeptLock);
    t.begin(Phases::Other);
    gTranslating.erase(std::remove(gTranslating.begin(), gTranslating.end(), key), gTranslating.end());
    const bool keep = t.nir != nullptr && gKept.size() < kKeptTranslations;
    if (keep) {
        // The source may outlive every ThreadCompiler. Its options originally point into one, and its types into
        // Mesa's shared GLSL table. Retain both for the lifetime of the kept shaders (one chip per build).
        static const nir_shader_compiler_options options = *t.nir->options;
        t.nir->options = &options;
        if (gKept.empty()) glsl_type_singleton_init_or_ref();
        gKept.push_back(KeptTranslation{key, t.nir, t.info});
    }
    g.unlock();
    gKeptChanged.notify_all();
    if (keep) cloneKept(t, t.nir);
    return keep;
}

// store_scratch with no load_scratch anywhere: written and never read, taken away with the scratch size
bool dropUnreadScratch(nir_shader* nir) {
    bool reads = false;
    nir_foreach_function_impl(impl, nir) {
        nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
                if (instr->type == nir_instr_type_intrinsic && nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_load_scratch) reads = true;
            }
        }
    }
    if (reads || nir->scratch_size == 0) return false;
    nir_foreach_function_impl(impl, nir) {
        nir_foreach_block(block, impl) {
            nir_foreach_instr_safe(instr, block) {
                if (instr->type == nir_instr_type_intrinsic && nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_store_scratch) {
                    nir_instr_remove(instr);
                }
            }
        }
        nir_metadata_preserve(impl, nir_metadata_control_flow);
    }
    nir->scratch_size = 0;
    nir_opt_dce(nir);
    return true;
}

// A small scratch (the front end's allocas: load_scratch and store_scratch at offsets it computed, the whole shader's
// SCRATCH_SIZE) as a local array of dwords instead, which ir3 keeps in registers up to 256 bytes (ir3_nir.c's
// nir_lower_vars_to_scratch threshold, 16 * 16) and reads at an index computed at run time by relative addressing --
// where scratch is private memory, a round trip to RAM each read. RenderBox's filter_blur_fragment copies its kernel's
// offsets and weights into scratch and reads three of them back each turn of its loop, the texture coordinates waiting
// on them: 3.1-5.3 ms for 77x184 to 184x125 pixels on the phone, iconservicesagent's icons blocking the window server's
// frames behind them on the GPU. Every access must be one dwords can serve: 32-bit components at a 4-byte alignment,
// 64-bit ones as two dwords, an 8- or 16-bit scalar inside one dword (a store read, merged and written back); else the
// scratch is left as it is. ARCTURUS_ENGINE_KEEP_SCRATCH=1: never (a bisect).
bool scratchToLocal(nir_shader* nir) {
    if (nir->scratch_size == 0 || nir->scratch_size > 256 || (probe().mask & 0x20u) || getenv("ARCTURUS_ENGINE_KEEP_SCRATCH") != nullptr) return false;
    nir_function_impl* entry = nir_shader_get_entrypoint(nir);
    if (entry == nullptr) return false;
    std::vector<nir_intrinsic_instr*> uses;
    bool ok = true;
    nir_foreach_function_impl(impl, nir) {
        nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
                if (instr->type != nir_instr_type_intrinsic) continue;
                nir_intrinsic_instr* in = nir_instr_as_intrinsic(instr);
                const bool load = in->intrinsic == nir_intrinsic_load_scratch, store = in->intrinsic == nir_intrinsic_store_scratch;
                if (!load && !store) continue;
                if (impl != entry) ok = false;
                const unsigned bits = load ? in->def.bit_size : in->src[0].ssa->bit_size;
                const unsigned comps = load ? in->def.num_components : in->src[0].ssa->num_components;
                const unsigned align = nir_intrinsic_align(in);
                if (bits == 32 || bits == 64) ok = ok && align >= 4;
                else if (bits == 16) ok = ok && comps == 1 && align >= 2;
                else if (bits == 8) ok = ok && comps == 1;
                else ok = false;
                uses.push_back(in);
            }
        }
    }
    if (!ok || uses.empty()) return false;
    const unsigned words = (nir->scratch_size + 3) / 4;
    nir_variable* var = nir_local_variable_create(entry, glsl_array_type(glsl_uint_type(), words, 0), "hakios_scratch");
    nir_builder b = nir_builder_create(entry);
    for (nir_intrinsic_instr* in : uses) {
        b.cursor = nir_before_instr(&in->instr);
        const bool load = in->intrinsic == nir_intrinsic_load_scratch;
        nir_def* off = in->src[load ? 0 : 1].ssa;
        if (off->bit_size != 32) off = nir_u2u32(&b, off);
        nir_def* word = nir_ushr_imm(&b, off, 2);
        auto at = [&](nir_def* index) { return nir_build_deref_array(&b, nir_build_deref_var(&b, var), index); };
        const unsigned bits = load ? in->def.bit_size : in->src[0].ssa->bit_size;
        const unsigned comps = load ? in->def.num_components : in->src[0].ssa->num_components;
        if (load) {
            nir_def* got[NIR_MAX_VEC_COMPONENTS];
            for (unsigned c = 0; c < comps; c++) {
                if (bits == 32) {
                    got[c] = nir_load_deref(&b, at(nir_iadd_imm(&b, word, c)));
                } else if (bits == 64) {
                    nir_def* lo = nir_load_deref(&b, at(nir_iadd_imm(&b, word, 2 * c)));
                    nir_def* hi = nir_load_deref(&b, at(nir_iadd_imm(&b, word, 2 * c + 1)));
                    got[c] = nir_pack_64_2x32_split(&b, lo, hi);
                } else {
                    nir_def* w = nir_load_deref(&b, at(word));
                    nir_def* shift = nir_imul_imm(&b, nir_iand_imm(&b, off, 3), 8);
                    got[c] = nir_u2uN(&b, nir_ushr(&b, w, shift), bits);
                }
            }
            nir_def_rewrite_uses(&in->def, nir_vec(&b, got, comps));
        } else {
            nir_def* value = in->src[0].ssa;
            const unsigned mask = nir_intrinsic_write_mask(in);
            for (unsigned c = 0; c < comps; c++) {
                if (!((mask >> c) & 1)) continue;
                nir_def* v = nir_channel(&b, value, c);
                if (bits == 32) {
                    nir_store_deref(&b, at(nir_iadd_imm(&b, word, c)), v, 1);
                } else if (bits == 64) {
                    nir_store_deref(&b, at(nir_iadd_imm(&b, word, 2 * c)), nir_unpack_64_2x32_split_x(&b, v), 1);
                    nir_store_deref(&b, at(nir_iadd_imm(&b, word, 2 * c + 1)), nir_unpack_64_2x32_split_y(&b, v), 1);
                } else {
                    nir_deref_instr* d = at(word);
                    nir_def* shift = nir_imul_imm(&b, nir_iand_imm(&b, off, 3), 8);
                    nir_def* keep = nir_inot(&b, nir_ishl(&b, nir_imm_int(&b, int((1u << bits) - 1)), shift));
                    nir_def* w = nir_iand(&b, nir_load_deref(&b, d), keep);
                    nir_store_deref(&b, d, nir_ior(&b, w, nir_ishl(&b, nir_u2u32(&b, v), shift)), 1);
                }
            }
        }
        nir_instr_remove(&in->instr);
    }
    nir_metadata_preserve(entry, nir_metadata_control_flow);
    nir->scratch_size = 0;
    return true;
}

// For a workgroup barrier, ir3 must fit all waves of the largest
// allowed workgroup concurrently (ir3_ra.c: calc_limit_pressure_for_cs_with_barrier).
// An indirect register array is pinned as a whole. Once it exceeds the
// per-thread budget no spill can make room for it. Keep one vec4 for the
// spill base and scalar operands, and use ir3's normal private-memory path
// for oversized indirect locals, including those made by splitLocals.
static void lowerBarrierArrays(nir_shader* nir, const ir3_compiler* compiler) {
    if (nir->info.stage != MESA_SHADER_COMPUTE || !nir->info.workgroup_size_variable ||
        !compiler->has_pvtmem) return;
    nir_foreach_block(block, nir_shader_get_entrypoint(nir)) {
        nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic) continue;
            const auto* in = nir_instr_as_intrinsic(instr);
            if (in->intrinsic != nir_intrinsic_barrier || nir_intrinsic_execution_scope(in) < SCOPE_WORKGROUP) continue;
            const unsigned lanes = compiler->threadsize_base * compiler->wave_granularity;
            if (!lanes || !compiler->max_variable_workgroup_size) return;
            const unsigned groups = DIV_ROUND_UP(compiler->max_variable_workgroup_size, lanes);
            const unsigned vec4s = compiler->reg_size_vec4 / groups;
            // The two supported chips use a whole number of double-sized wave pairs.
            const unsigned bytes = vec4s > 1 ? (vec4s - 1) * 16 : 0;
            if (bytes < 256)
                nir_lower_vars_to_scratch(nir, nir_var_function_temp, bytes,
                                          glsl_get_natural_size_align_bytes, glsl_get_natural_size_align_bytes);
            return;
        }
    }
}

// Keep this opt-in per process. The ordinary variant keeps its existing
// keys, including seeds prepared for the system compositor.
constexpr uint32_t kSplitLocalsTag = 0x53504c36u;
constexpr uint32_t kApple3Tag = 0x41503430u;
constexpr uint32_t kGpuIcbTag = 0x49434236u;
constexpr uint32_t kIsamTag = 0x80000000u;  // separate from all other flags and the low probe bits
bool apple3() { return apple3Trial.load(); }

bool splitLocals() {
    const char* flag = getenv("ARCTURUS_ENGINE_SPLIT_LOCALS");
    return flag && strcmp(flag, "1") == 0 && !(probe().mask & 0x20u) && getenv("ARCTURUS_ENGINE_KEEP_SCRATCH") == nullptr;
}

// Include the link slot and all value words in both the kept translation and
// the on-disk stage identity. Do not perturb an unscoped client's cache keys.
template <class Mix>
void mixLinkAssignments(Mix mix) {
    for (size_t slot = 0; slot < tLinked.size(); ++slot) {
        const LinkedFunction& l = tLinked[slot];
        if (!l.scoped) continue;
        const uint64_t scope[] = {0x53434f5045464301ull, slot, l.name.size(), l.bitcode.size(), l.constants.size()};
        mix(scope, sizeof scope);
        for (const FunctionConstant& c : l.constants) {
            mix(&c.index, sizeof c.index);
            mix(&c.bits, sizeof c.bits);
            mix(c.more, sizeof c.more);
        }
    }
}

void assignConstants(air_constant_value* values, unsigned count, const FunctionConstants& supplied) {
    for (const FunctionConstant& f : supplied) {
        for (unsigned i = 0; i < count; ++i) {
            if (values[i].index != f.index) continue;
            values[i].bits = f.bits;
            for (unsigned j = 0; j < 3; ++j) values[i].more[j] = f.more[j];
            values[i].supplied = true;
        }
    }
}

bool translate(const void* bitcode, size_t size, Translation& t, std::string* why, const FunctionConstants& supplied, const KnownBuffer* known = nullptr, bool splitGrid = false) {
    if (t.timing) ++t.timing->attempts;
    t.mem = ralloc_context(nullptr);
    // A specialisation (KNOWN given) of a module and constants translated before starts from a copy of that NIR: an
    // uber shader's specialisations differ in the buffer alone, and the front end's 190 ms (this machine) of each was
    // the same work again
    uint64_t key = 0;
    if (known != nullptr) {
        key = 0xcbf29ce484222325ull;
        for (size_t i = 0; i < size; i++) key = (key ^ static_cast<const uint8_t*>(bitcode)[i]) * 0x100000001b3ull;
        for (const FunctionConstant& f : supplied) {
            key = (key ^ (uint64_t(f.index) * 0x9e3779b97f4a7c15ull ^ f.bits)) * 0x100000001b3ull;
            for (uint64_t m : f.more) key = (key ^ m) * 0x100000001b3ull;
        }
        for (const LinkedFunction& l : tLinked) {
            for (uint8_t b : l.bitcode) key = (key ^ b) * 0x100000001b3ull;
            for (char ch : l.name) key = (key ^ uint8_t(ch)) * 0x100000001b3ull;
        }
        mixLinkAssignments([&key](const void* data, size_t length) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < length; ++i) key = (key ^ bytes[i]) * 0x100000001b3ull;
        });
        key ^= size;
        if (splitLocals()) key ^= kSplitLocalsTag;
        if (apple3()) key ^= kApple3Tag;
        if (compilerGpuIcbEnabled()) key ^= kGpuIcbTag;
        if (t.sampleBuffers) key ^= kIsamTag;
        key ^= probe().mask << 1;
        translatedAgain(key, t);
    }
    if (t.nir == nullptr) {
        // (a first specialisation of its module translates into a context of its own, to be kept: keepTranslation)
        void* mem = known != nullptr ? ralloc_context(nullptr) : t.mem;
        air_constant_value* constants = nullptr;
        unsigned numConstants = air_module_function_constants(mem, bitcode, size, &constants);
        // and the constants the linked functions' modules declare that this one does not: a pipeline's constants are
        // its functions' (VFX's vfx::curves::spline::filled_* read kCurveFunctionConstantSpline_FillRule, which the
        // fragment function that links them never declares)
        std::vector<air_constant_scope> scopes;
        for (size_t slot = 0; slot < tLinked.size(); ++slot) {
            const auto& l = tLinked[slot];
            air_constant_value* more = nullptr;
            const unsigned numMore = air_module_function_constants(mem, l.bitcode.data(), l.bitcode.size(), &more);
            if (l.scoped) {
                if (scopes.empty()) scopes.resize(tLinked.size());
                assignConstants(more, numMore, l.constants);
                scopes[slot] = {more, numMore};
                continue;
            }
            for (unsigned j = 0; j < numMore; j++) {
                bool have = false;
                for (unsigned i = 0; i < numConstants && !have; i++) have = constants[i].index == more[j].index;
                if (have) continue;
                constants = reralloc(mem, constants, air_constant_value, numConstants + 1);
                constants[numConstants++] = more[j];
            }
        }
        assignConstants(constants, numConstants, supplied);
        // Assign legacy links only after reralloc has finished moving the
        // common table. An explicitly empty scope stays empty.
        for (size_t i = 0; i < scopes.size(); ++i) {
            if (!tLinked[i].scoped) scopes[i] = {constants, numConstants};
        }
        air_to_nir_options options{};
        options.gpu_icb = compilerGpuIcbEnabled();
        options.split_grid = splitGrid;
        options.split_locals = splitLocals();
        options.apple3 = apple3();
        options.isam_ssbo = t.sampleBuffers;
        options.constants = constants;
        options.num_constants = numConstants;
        air_stage_in stageIn{};
        if (tStageIn != nullptr) {
            for (const KernelStageInput::Attribute& a : tStageIn->attributes) {
                if (stageIn.num_attributes == 31) break;
                stageIn.attributes[stageIn.num_attributes++] = air_stage_in_attribute{a.location, a.format, a.offset, a.bufferIndex};
            }
            for (const KernelStageInput::Layout& l : tStageIn->layouts) {
                if (stageIn.num_layouts == 31) break;
                stageIn.layouts[stageIn.num_layouts++] = air_stage_in_layout{l.bufferIndex, l.stride, l.stepFunction, l.stepRate};
            }
            stageIn.index_type = tStageIn->indexType;
            stageIn.index_buffer_index = tStageIn->indexBufferIndex;
            options.stage_in = &stageIn;
        }
        std::vector<air_stitch_function> linked;
        for (const LinkedFunction& l : tLinked) linked.push_back(air_stitch_function{l.name.c_str(), l.bitcode.data(), l.bitcode.size()});
        options.linked = linked.empty() ? nullptr : linked.data();
        options.num_linked = unsigned(linked.size());
        options.linked_constants = scopes.empty() ? nullptr : scopes.data();
        const char* error = nullptr;
        t.begin(Phases::Air);
        t.nir = air_to_nir(mem, bitcode, size, nullptr, &options, ir3_get_compiler_options(theCompiler()), &t.info, &error);
        t.begin(Phases::Other);
        if (mem != t.mem && !doneTranslating(key, t)) {
            // The original stays with T, even on a refusal: the front end's error belongs to this context too.
            ralloc_steal(t.mem, mem);
        }
        if (t.nir == nullptr) {
            return refuse(why, std::string("the front end refused it: ") + (error ? error : "no reason given"));
        }
    }
    // the known buffer's reads folded, its offsets folded first (a field's offset is the front end's arithmetic on the
    // pointer), until nothing more folds: a value read may decide the offset of another read
    // (called directly, not under NIR_PASS: a debug build validates the whole shader after each, and an uber shader
    // takes rounds of this. nir_copy_prop's own answer does not count: on CoreAnimation's uber shader it says it made
    // progress every time, 21 000 rounds and on)
    if (known) t.begin(Phases::Fold);
    for (bool progress = known != nullptr; progress;) {
        nir_copy_prop(t.nir);
        progress = nir_opt_constant_folding(t.nir);
        progress = nir_shader_intrinsics_pass(t.nir, foldKnownLoad, nir_metadata_control_flow, const_cast<KnownBuffer*>(known)) || progress;
    }
    // ...and the branches the folded values decide taken away at once, with what only they used: ir3's own passes
    // would do the same, but only after running over the whole uber shader first (ir3_finalize_nir, 494 of a
    // specialisation's 700 ms on this machine)
    if (known != nullptr && getenv("ARCTURUS_ENGINE_NO_EARLY_DCE") == nullptr) {
        for (bool progress = true; progress;) {
            progress = nir_opt_dead_cf(t.nir);
            progress = nir_opt_dce(t.nir) || progress;
            progress = nir_copy_prop(t.nir) || progress;
            progress = nir_opt_constant_folding(t.nir) || progress;
        }
        // (the local arrays of the branches gone: the front end makes an alloca load_scratch and store_scratch, and a
        // store has an effect DCE keeps. With no load left the stores are dead, and so is the private memory the
        // module asked for -- left, ir3 gave a stage of 64 words 512 bytes a fiber, and compileStage compiled it a
        // second time without its preamble for that)
        dropUnreadScratch(t.nir);
    }
    t.begin(Phases::Other);
    return true;
}

// IEEE half bits to float, for the lod clamps air_sampler_state keeps as halves
float floatOfHalf(uint16_t h) {
    const uint32_t sign = uint32_t(h & 0x8000u) << 16, exp = (h >> 10) & 0x1f, mant = h & 0x3ffu;
    uint32_t bits;
    if (exp == 0) {
        float v = float(mant) / 16777216.0f;   // subnormal: mant * 2^-24
        return (h & 0x8000u) ? -v : v;
    }
    bits = exp == 31 ? sign | 0x7f800000u | (mant << 13) : sign | ((exp + 112) << 23) | (mant << 13);
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

// Each constexpr sampler the function declares, as Metal's descriptor (air_sampler_state's fields onto MTLSampler.h's
// numbering: AIR's clamp_to_zero 0 / clamp_to_edge 1 / repeat 2 / mirrored_repeat 3 / clamp_to_border 4 are Metal's
// 4 / 0 / 2 / 3 / 5; the filters, the mip filter and the border colour share Metal's numbers; coord::pixel is the
// descriptor's normalizedCoordinates false) and made into its TEX_SAMP words as the API's samplers are (makeSampler).
// Refused by name: what makeSampler does not serve.
bool inlineSamplersOf(const Translation& t, std::vector<std::pair<uint32_t, Sampler>>* out, std::string* why) {
    static const uint32_t kAddress[5] = {4, 0, 2, 3, 5};
    for (unsigned i = 0; i < t.info.num_resources; i++) {
        const air_resource& r = t.info.resources[i];
        if (r.kind != AIR_RESOURCE_SAMPLER || !r.inline_sampler) continue;
        const air_sampler_state& st = r.sampler;
        const std::string what = std::string(t.name()) + "'s constexpr sampler at index " + std::to_string(r.index);
        SamplerDesc d;
        for (int a = 0; a < 3; a++) {
            if (unsigned(st.address[a]) > 4) return refuse(why, what + " has address mode " + std::to_string(unsigned(st.address[a])) + ", which AIR does not have");
        }
        d.sAddress = kAddress[st.address[0]];
        d.tAddress = kAddress[st.address[1]];
        d.rAddress = kAddress[st.address[2]];
        // (bicubic: the TP's cubic filter, makeSampler's 2)
        d.minFilter = st.min_filter == AIR_SAMPLER_BICUBIC ? 2 : st.min_filter == AIR_SAMPLER_LINEAR ? 1 : 0;
        d.magFilter = st.mag_filter == AIR_SAMPLER_BICUBIC ? 2 : st.mag_filter == AIR_SAMPLER_LINEAR ? 1 : 0;
        d.mipFilter = unsigned(st.mip_filter);
        d.normalizedCoordinates = !st.pixel_coord;
        // AIR keeps MSL's compare_func numbering (none 0, less 1, less_equal 2, greater 3, greater_equal 4, equal 5,
        // not_equal 6, always 7, never 8 -- CoreAnimation's constexpr samplers all carry 8): none and never are a sampler
        // that does not compare, which is what an ordinary sample() reads it as; the rest are MTLCompareFunction's (Less 1,
        // Equal 2, LessEqual 3, Greater 4, NotEqual 5, GreaterEqual 6, Always 7), which makeSampler serves for the API's
        // samplers -- VFX's particle_quad_vert samples its shadow map through one
        static const uint32_t kCompare[9] = {0, 1, 3, 4, 6, 2, 5, 7, 0};
        if (unsigned(st.compare_func) > 8) {
            return refuse(why, what + " compares with compare_func " + std::to_string(st.compare_func) + ", which MSL does not have");
        }
        d.compareFunction = kCompare[st.compare_func];
        d.maxAnisotropy = st.max_anisotropy == 0 ? 1 : st.max_anisotropy;
        d.lodMinClamp = floatOfHalf(st.lod_min);
        d.lodMaxClamp = floatOfHalf(st.lod_max);
        d.borderColor = st.border_color;
        Sampler s;
        std::string swhy;
        if (!makeSampler(d, &s, &swhy)) {
            return refuse(why, what + ": " + swhy);
        }
        // Bound by the index alone. The number makeSampler gave it is this process's own, and in a cache file it made
        // two processes' copies of one stage differ.
        s.id = 0;
        out->push_back({r.index, s});
    }
    return true;
}

// The slot the front end reserves for air.get_null_texture_*, which the runtime owes a 1x1 texture of its own
// (nir_air.h). A draw and a dispatch bind one (CommandQueue::nullTexture): the slot is marked in the kernel's table for
// them to find.
void nullTextures(const Translation& t, Kernel& k) {
    for (unsigned i = 0; i < t.info.num_resources; i++) {
        const air_resource& r = t.info.resources[i];
        if (r.kind != AIR_RESOURCE_TEXTURE || !r.null_texture) continue;
        // (a slot no instruction samples stays kTexNone: nothing is bound there, as for any declared and unread texture)
        if (r.index < kMaxTextureSlots && k.textures[r.index].kind == kTexSampled) k.textures[r.index].isNull = 1;
    }
}

// Which order the lowering runs in, because the two consumers Mesa has for this NIR disagree and the fixtures follow
// one each (tools/mesa/ir3-dump.patch runs the same two orders, so a fixture and an in-process compile agree):
//   kCompute   what ir3_cmdline.c's AIR path does and this file always did for a kernel: nir_lower_io BEFORE
//              ir3_nir_lower_io_to_temporaries. A kernel has no IO variables, so the order is moot for it, and the
//              fill_id/tex_* fixtures were written by it; it stays so that they do not move.
//   kGraphics  turnip's (tu_shader.cc:2527, then ir3_nir_post_finalize's nir_lower_io, ir3_nir.c:755-757):
//              ir3_nir_lower_io_to_temporaries on the IO VARIABLES, nir_lower_io inside ir3_nir_post_finalize with
//              nir_lower_io_lower_64bit_to_32 added. Run the other way round, io_to_temporaries finds no variables to
//              copy and leaves orphan `out@position-temp` temporaries whose undef stores only nir_opt_undef removes
//              later (air-vs-fs.md, the logged tri_vary_vs NIR) -- the right output by luck, and a second store_output
//              to one slot would win in ir3's setup_output (ir3_compiler_nir.c:5239-5242).
enum class PassOrder { kCompute, kGraphics, kPatchTriangles, kPatchQuads };

// NIR to an assembled ir3 variant: the lowering the consumer owes, the hand-built shader and variant as Mesa's own
// command-line compiler builds them (ir3_cmdline.c:491-507) with what alloc_variant would have set (ir3_shader.c:
// 279-355), ir3_compile_shader_nir, one ir3_shader_assemble (it frees the constant data it appends to the binary, so
// there is no second call)
// A framebuffer fetch lowered here, before ir3_nir_post_finalize would do it, so that the layer it reads can be what it
// always is on this road: 0. nir_lower_fb_read builds txf_ms_fb's coordinate from load_layer_id (which ir3 then makes a
// flat varying of VARYING_SLOT_LAYER, which no vertex stage here writes: layered targets are refused) and its sample
// from load_sample_id. A single-sample target's one sample is 0 too; a multisample target's is the sample the stage runs
// for (lowerFbRead). Only reads the lowering itself added are zeroed: one the shader made of its own is left for the
// draw to refuse by name.
// tools/mesa/ir3-dump.patch runs the same, so that a fixture and a compile here agree.
namespace {
struct FbReadCounts {
    unsigned layer = 0, sample = 0;
    bool keepSample = false;   // a multisample target's fetch: the sample id the lowering added is the stage's own
};
bool countLayerSample(nir_builder*, nir_intrinsic_instr* in, void* data) {
    auto* c = static_cast<FbReadCounts*>(data);
    c->layer += in->intrinsic == nir_intrinsic_load_layer_id;
    c->sample += in->intrinsic == nir_intrinsic_load_sample_id;
    return false;
}
bool zeroLayerSample(nir_builder* b, nir_intrinsic_instr* in, void* data) {
    const auto* own = static_cast<const FbReadCounts*>(data);
    if (!((in->intrinsic == nir_intrinsic_load_layer_id && own->layer == 0) ||
          (in->intrinsic == nir_intrinsic_load_sample_id && own->sample == 0 && !own->keepSample))) {
        return false;
    }
    b->cursor = nir_before_instr(&in->instr);
    nir_def_rewrite_uses(&in->def, nir_imm_intN_t(b, 0, in->def.bit_size));
    nir_instr_remove(&in->instr);
    return true;
}
}  // namespace

// Varyings cross the VPC at 32 bits. ir3 keeps a 16-bit vertex output in a half register, and SP_VS_OUT_REG's 8-bit
// regid has no room for ir3's HALF_REG_ID, so the VPC read the full register of that number -- another register in the
// merged file: probe 9d2's half4 colour came out 255 0 0 where tri_color's was due. turnip never meets this (its vertex
// outputs are 32-bit); CoreAnimation's fixed_vert writes its colour and texcoords as half. So after nir_lower_io a
// 16-bit store_output is widened, and a fragment stage's 16-bit input is read at 32 bits and narrowed, the VPC holding
// 32 bits on both sides. The fixture writer (tools/mesa/ir3-dump.patch: widen_half_varyings) runs the same pass.
bool widenHalfVarying(nir_builder* b, nir_intrinsic_instr* intr, void*) {
    const bool store = intr->intrinsic == nir_intrinsic_store_output && b->shader->info.stage == MESA_SHADER_VERTEX;
    const bool load = (intr->intrinsic == nir_intrinsic_load_interpolated_input || intr->intrinsic == nir_intrinsic_load_input) &&
                      b->shader->info.stage == MESA_SHADER_FRAGMENT;
    if (store) {
        if (nir_src_bit_size(intr->src[0]) != 16) return false;
        const nir_alu_type t = nir_intrinsic_src_type(intr);
        const nir_alu_type base = nir_alu_type_get_base_type(t);
        b->cursor = nir_before_instr(&intr->instr);
        nir_def* w = base == nir_type_float ? nir_f2f32(b, intr->src[0].ssa) : base == nir_type_int ? nir_i2i32(b, intr->src[0].ssa) : nir_u2u32(b, intr->src[0].ssa);
        nir_src_rewrite(&intr->src[0], w);
        nir_intrinsic_set_src_type(intr, nir_alu_type(base | 32));
        return true;
    }
    if (load) {
        if (intr->def.bit_size != 16) return false;
        const nir_alu_type base = nir_alu_type_get_base_type(nir_intrinsic_dest_type(intr));
        nir_intrinsic_instr* wide = nir_instr_as_intrinsic(nir_instr_clone(b->shader, &intr->instr));
        wide->def.bit_size = 32;
        nir_intrinsic_set_dest_type(wide, nir_alu_type(base | 32));
        b->cursor = nir_before_instr(&intr->instr);
        nir_builder_instr_insert(b, &wide->instr);
        nir_def* n = base == nir_type_float ? nir_f2f16(b, &wide->def) : nir_u2u16(b, &wide->def);
        nir_def_rewrite_uses(&intr->def, n);
        nir_instr_remove(&intr->instr);
        return true;
    }
    return false;
}

// A sampler prefetch's sampler is the one the function samples its texture with. ir3 writes the texture's index there
// instead (get_tex_samp_tex_src, non-bindless: info.samp_idx = tex->texture_index), which in GL, where the two are
// always one index, is the same number; Metal binds textures and samplers apart, and QuartzCore's home_affordance_base
// samples [[texture(3)]] through the constexpr sampler at 0 -- its prefetch named sampler 3, which nothing was bound
// at. The pairs are read off the NIR before ir3's variant lowering (it works on a clone); a texture sampled through two
// different samplers cannot be told apart here and is refused. The fixture writer runs the same correction.
bool fixPrefetchSamplers(nir_shader* nir, ir3_shader_variant* v, std::string* name, std::string* why) {
    uint8_t samplerOf[32];
    memset(samplerOf, 0xfe, sizeof samplerOf);   // 0xfe: not sampled; 0xff: through more than one sampler
    nir_foreach_function_impl(impl, nir) {
        nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
                if (instr->type != nir_instr_type_tex) continue;
                nir_tex_instr* tex = nir_instr_as_tex(instr);
                if (!nir_tex_instr_need_sampler(tex) || tex->texture_index >= 32) continue;
                uint8_t& s = samplerOf[tex->texture_index];
                s = s == 0xfe ? uint8_t(tex->sampler_index) : s == tex->sampler_index ? s : 0xff;
            }
        }
    }
    for (unsigned i = 0; i < v->num_sampler_prefetch; i++) {
        ir3_sampler_prefetch& p = v->sampler_prefetch[i];
        if (p.bindless || p.tex_id >= 32 || samplerOf[p.tex_id] == 0xfe) continue;
        if (samplerOf[p.tex_id] == 0xff) {
            return refuse(why, *name + " prefetches texture " + std::to_string(p.tex_id) + ", which it samples through more than one sampler");
        }
        p.samp_id = samplerOf[p.tex_id];
    }
    return true;
}

// A 16-bit screen-space derivative is taken at 32 bits. ir3 emits dsx and dsy at the source's own size, and on the
// phone dsx.f16 returned the y derivative: probe 9u2's fwidth of y / 64, whose x derivative is 0, came out 1/32 in half
// and 1/64 in float. CoreAnimation's rounded-rect coverage is fwidth of a half texcoord, and with the wrong one its
// edges were noise. The value is widened, its derivative taken, and narrowed again; the same pass is in the fixture
// writer (tools/mesa/ir3-dump.patch: lower_half_derivatives), so the fixtures are what compileStage makes.
// an SSBO access's buffer index plus *DATA (compileStage's iboBase): the index source of load_ssbo, store_ssbo and the
// two atomics, the forms the AIR front end emits (air_to_nir.c)
bool shiftSsbo(nir_builder* b, nir_intrinsic_instr* intr, void* data) {
    int src;
    switch (intr->intrinsic) {
    case nir_intrinsic_load_ssbo:
    case nir_intrinsic_ssbo_atomic:
    case nir_intrinsic_ssbo_atomic_swap:
    case nir_intrinsic_get_ssbo_size: src = 0; break;
    case nir_intrinsic_store_ssbo: src = 1; break;
    default: return false;
    }
    b->cursor = nir_before_instr(&intr->instr);
    nir_src_rewrite(&intr->src[src], nir_iadd_imm(b, intr->src[src].ssa, *static_cast<const uint32_t*>(data)));
    return true;
}

// load_point_coord as a load of a vec2 shader input at VARYING_SLOT_PNTC, one variable for every read of it
bool lowerPointCoord(nir_builder* b, nir_intrinsic_instr* intr, void*) {
    if (intr->intrinsic != nir_intrinsic_load_point_coord) return false;
    nir_variable* pc = nir_find_variable_with_location(b->shader, nir_var_shader_in, VARYING_SLOT_PNTC);
    if (pc == nullptr) {
        pc = nir_create_variable_with_location(b->shader, nir_var_shader_in, VARYING_SLOT_PNTC, glsl_vec_type(2));
    }
    b->cursor = nir_before_instr(&intr->instr);
    nir_def_rewrite_uses(&intr->def, nir_load_var(b, pc));
    nir_instr_remove(&intr->instr);
    return true;
}

// uclz (count leading zeros) has no ir3 translation: ir3 reports "Unhandled ALU op: uclz" and ends the process --
// Resident Evil 4's CubemapFilterCS, from AIR's air.clz. As 31 - ufind_msb(x), which ir3 has: ufind_msb of 0 is -1, so
// zero gives 32 with no select. A narrower operand is counted in 32 bits and the difference taken off; a 64-bit one
// is its high half's count, or 32 and the low half's when the high half is 0.
bool lowerUclz(nir_builder* b, nir_instr* instr, void*) {
    if (instr->type != nir_instr_type_alu) return false;
    nir_alu_instr* alu = nir_instr_as_alu(instr);
    if (alu->op != nir_op_uclz) return false;
    b->cursor = nir_before_instr(instr);
    nir_def* x = nir_ssa_for_alu_src(b, alu, 0);
    auto clz32 = [&](nir_def* v) { return nir_isub(b, nir_imm_int(b, 31), nir_ufind_msb(b, v)); };
    nir_def* r;
    if (x->bit_size == 64) {
        nir_def* hi = nir_unpack_64_2x32_split_y(b, x);
        nir_def* lo = nir_unpack_64_2x32_split_x(b, x);
        r = nir_bcsel(b, nir_ieq_imm(b, hi, 0), nir_iadd_imm(b, clz32(lo), 32), clz32(hi));
    } else if (x->bit_size < 32) {
        r = nir_iadd_imm(b, clz32(nir_u2u32(b, x)), -int64_t(32 - x->bit_size));
    } else {
        r = clz32(x);
    }
    nir_def_replace(&alu->def, r);
    return true;
}

bool lowerHalfDerivative(nir_builder* b, nir_intrinsic_instr* intr, void*) {
    switch (intr->intrinsic) {
    case nir_intrinsic_ddx: case nir_intrinsic_ddx_fine: case nir_intrinsic_ddx_coarse:
    case nir_intrinsic_ddy: case nir_intrinsic_ddy_fine: case nir_intrinsic_ddy_coarse:
        break;
    default:
        return false;
    }
    if (intr->def.bit_size != 16) return false;
    b->cursor = nir_before_instr(&intr->instr);
    nir_def* wide = nir_f2f32(b, intr->src[0].ssa);
    nir_intrinsic_instr* d = nir_intrinsic_instr_create(b->shader, intr->intrinsic);
    d->num_components = intr->num_components;
    d->src[0] = nir_src_for_ssa(wide);
    nir_def_init(&d->instr, &d->def, intr->num_components, 32);
    nir_builder_instr_insert(b, &d->instr);
    nir_def_rewrite_uses(&intr->def, nir_f2f16(b, &d->def));
    nir_instr_remove(&intr->instr);
    return true;
}

// Each fetch then becomes an ordinary texel fetch (txf, lod 0) of a texture slot of its target's own: the lowest slot
// the function does not sample, taken in the order the targets are first read. (Not one past the highest sampled slot:
// the front end's null texture sits high in the table, and CoreAnimation's fixed_frag_lph_cpf, which samples it and
// reads its target, would then need a 17th.) ir3's own non-bindless fetch gives every fetch
// INSTRUCTION a slot of its own (num_samp, then num_samp++), so two reads of one target took two slots and a read of
// [[color(1)]] could not be told from one of [[color(0)]]; here two reads of a target share a slot and each target has
// one, which the draw fills with that attachment's view (KernelTexture::fbTarget). FB_TARGETS: n + 1 at each such slot.
// SAMPLES above 1: the targets are multisample (the pipeline's rasterSampleCount), each pixel's samples side by side in
// their tiles, which a 2D texel fetch at the pixel does not address -- it read another place of the picture, and Maps'
// roads, shores and hillshade, which blend with what is under them by fetching it, came out in blocks of the wrong
// colour. There the fetch is txf_ms (isamm) of the stage's own sample from the target as the 2D multisample texture it
// is, and the stage runs once a sample (uses_sample_shading: ir3's per_samp, the draw's PER_SAMP_MODE), as Metal runs
// a fragment function that reads a multisample colour attachment and as turnip runs one that reads a multisample input
// attachment. False with *WHY when the slots would run past the table.
bool lowerFbRead(nir_shader* nir, uint8_t fbTargets[kMaxTextureSlots], uint32_t samples, std::string* why) {
    if (nir->info.stage != MESA_SHADER_FRAGMENT) return true;
    const bool multisample = samples > 1;
    if (!nir->info.fs.uses_fbfetch_output && !multisample) return true;
    FbReadCounts own;
    nir_shader_intrinsics_pass(nir, countLayerSample, nir_metadata_all, &own);
    // A fragment that reads [[sample_id]] needs per-sample invocations even without
    // framebuffer fetch. A lookup at a constant index alone does not request them.
    if (own.sample && multisample) nir->info.fs.uses_sample_shading = true;
    if (!nir->info.fs.uses_fbfetch_output) return true;
    own.keepSample = multisample;
    nir_lower_fb_read(nir);
    nir_shader_intrinsics_pass(nir, zeroLayerSample, nir_metadata_control_flow, &own);
    int slotOf[kMaxTextureSlots];   // a target's slot, -1 before its first read
    for (int& x : slotOf) x = -1;
    unsigned nextFree = 0;
    bool ok = true;
    nir_foreach_function_impl(impl, nir) {
        nir_builder b = nir_builder_create(impl);
        nir_foreach_block(block, impl) {
            nir_foreach_instr_safe(instr, block) {
                if (instr->type != nir_instr_type_tex) continue;
                nir_tex_instr* fb = nir_instr_as_tex(instr);
                if (fb->op != nir_texop_txf_ms_fb) continue;
                const int h = nir_tex_instr_src_index(fb, nir_tex_src_texture_handle), c = nir_tex_instr_src_index(fb, nir_tex_src_coord);
                const unsigned target = h >= 0 && nir_src_is_const(fb->src[h].src) ? unsigned(nir_src_as_uint(fb->src[h].src)) : 0;
                if (target >= kMaxTextureSlots || c < 0) {
                    ok = false;
                    continue;
                }
                if (slotOf[target] < 0) {
                    while (nextFree < kMaxTextureSlots && BITSET_TEST(nir->info.textures_used, nextFree)) nextFree++;
                    if (nextFree >= kMaxTextureSlots) {
                        ok = false;
                        continue;
                    }
                    slotOf[target] = int(nextFree++);
                }
                const unsigned slot = unsigned(slotOf[target]);
                const int ms = nir_tex_instr_src_index(fb, nir_tex_src_ms_index);
                if (multisample && ms < 0) {
                    ok = false;
                    continue;
                }
                b.cursor = nir_before_instr(instr);
                nir_def* coord = fb->src[c].src.ssa;
                nir_tex_instr* tx = nir_tex_instr_create(nir, 2);
                tx->op = multisample ? nir_texop_txf_ms : nir_texop_txf;
                tx->sampler_dim = multisample ? GLSL_SAMPLER_DIM_MS : GLSL_SAMPLER_DIM_2D;
                tx->coord_components = 2;
                tx->dest_type = nir_type_float32;
                tx->texture_index = slot;
                tx->sampler_index = 0;
                tx->src[0] = nir_tex_src_for_ssa(nir_tex_src_coord, nir_trim_vector(&b, coord, 2));
                tx->src[1] = multisample ? nir_tex_src_for_ssa(nir_tex_src_ms_index, fb->src[ms].src.ssa)
                                         : nir_tex_src_for_ssa(nir_tex_src_lod, nir_imm_int(&b, 0));
                nir_def_init(&tx->instr, &tx->def, 4, 32);
                nir_builder_instr_insert(&b, &tx->instr);
                nir_def_rewrite_uses(&fb->def, &tx->def);
                nir_instr_remove(instr);
                BITSET_SET(nir->info.textures_used, slot);
                fbTargets[slot] = uint8_t(target + 1);
            }
        }
        nir_metadata_preserve(impl, nir_metadata_control_flow);
    }
    if (!ok) {
        return refuse(why, std::string(nir->info.name ? nir->info.name : "the function") +
                               " reads its render targets without a free texture slot or a sample to read");
    }
    // (once a sample: ir3 reads it as per_samp, which compileStage gives the draw as Stage::perSamp)
    if (multisample) nir->info.fs.uses_sample_shading = true;
    return true;
}

// Whether a fragment stage needs its 2x2 quads whole -- helper lanes for the pixels its primitive does not cover --
// as nir_shader_gather_info would say (gather_tex_info, gather_intrinsic_info): a sample with an implicit level, or a
// derivative. ir3 sets need_pixlod and need_full_quad from it (SP_FS_CTRL_REG0's PIXLODENABLE, LODPIXMASK); the AIR front
// end does not run gather_info, and without the flag a quad straddling two triangles of one mesh worked its level from
// lanes that were never shaded: sokol's mipmap sample drew a line of the smallest levels along every quad's diagonal,
// probe 9lod 128 pixels of levels 2 to 6 on its quad's diagonal where all are level 0.
bool needsQuadHelpers(nir_shader* nir) {
    nir_foreach_function_impl(impl, nir) {
        nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
                if (instr->type == nir_instr_type_tex && nir_tex_instr_has_implicit_derivative(nir_instr_as_tex(instr))) return true;
                if (instr->type != nir_instr_type_intrinsic) continue;
                switch (nir_instr_as_intrinsic(instr)->intrinsic) {
                case nir_intrinsic_ddx: case nir_intrinsic_ddx_fine: case nir_intrinsic_ddx_coarse:
                case nir_intrinsic_ddy: case nir_intrinsic_ddy_fine: case nir_intrinsic_ddy_coarse:
                    return true;
                default:
                    break;
                }
            }
        }
    }
    return false;
}

// Whether a stage works across its subgroup (a SIMD-group to Metal): asks its size or its lane, or reads, votes, reduces
// or shuffles over it. Quad operations are not among them: a quad is four lanes at any wave size.
bool usesSubgroup(nir_shader* nir) {
    nir_foreach_function_impl(impl, nir) {
        nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
                if (instr->type != nir_instr_type_intrinsic) continue;
                const char* name = nir_intrinsic_infos[nir_instr_as_intrinsic(instr)->intrinsic].name;
                if (strncmp(name, "quad_", 5) == 0) continue;
                for (const char* word : {"subgroup", "ballot", "vote", "shuffle", "reduce", "scan", "read_invocation", "read_first_invocation", "elect", "rotate"}) {
                    if (strstr(name, word) != nullptr) return true;
                }
            }
        }
    }
    return false;
}

// The A650 stores these converted targets as linear RGBA16F. Encode and
// decode each store, not just the last readback: a later sample, even in
// another invocation of this pass, must see a representable XR value.
static nir_def* xrTransfer(nir_builder* b, nir_def* v, bool encode) {
    nir_def* a = nir_fabs(b, v);
    nir_def* x = encode ? a : nir_fmul_imm(b, nir_fadd_imm(b, a, .055f), 1.f / 1.055f);
    nir_def* y = nir_fpow(b, x, nir_imm_float(b, encode ? 1.f / 2.4f : 2.4f));
    if (encode) y = nir_fadd_imm(b, nir_fmul_imm(b, y, 1.055f), -.055f);
    nir_def* lo = nir_fmul_imm(b, a, encode ? 12.92f : 1.f / 12.92f);
    y = nir_bcsel(b, nir_fge(b, nir_imm_float(b, encode ? .0031308f : .04045f), a), lo, y);
    return nir_bcsel(b, nir_flt(b, v, nir_imm_float(b, 0)), nir_fneg(b, y), y);
}

static nir_def* xrCode(nir_builder* b, nir_def* v, bool gamma, bool alpha) {
    v = nir_bcsel(b, nir_feq(b, v, v), v, nir_imm_float(b, 0));
    if (alpha) v = nir_fsat(b, v);
    if (gamma) v = xrTransfer(b, v, true);
    nir_def* code = nir_fadd_imm(b, nir_fmul_imm(b, v, 510.f), 384.f);
    code = nir_fmin(b, nir_imm_float(b, 1023), nir_fmax(b, nir_imm_float(b, 0), code));
    v = nir_fmul_imm(b, nir_fadd_imm(b, nir_fround_even(b, code), -384.f), 1.f / 510.f);
    return gamma ? xrTransfer(b, v, false) : v;
}

// RB blend would run *after* the rounding. Replace it with the same
// operation in the fragment stage using the coherent [[color(i)]] path.
// The existing draw code still owns the write mask and overlap ordering.
static nir_def* xrBlend(nir_builder* b, const ColorBlend& m, const float constant[4], unsigned lane,
                        nir_def* src, nir_def* dst, nir_def* sa, nir_def* da) {
    const unsigned op = lane == 3 ? m.alphaOp : m.rgbOp;
    if (op == 3) return nir_fmin(b, src, dst);
    if (op == 4) return nir_fmax(b, src, dst);
    auto factor = [&](unsigned f) {
        if (f < 2) return nir_imm_float(b, float(f));
        if (f == 10) return lane == 3 ? nir_imm_float(b, 1) : nir_fmin(b, sa, nir_fsub(b, nir_imm_float(b, 1), da));
        if (f >= 11) {
            nir_def* term = nir_imm_float(b, constant[f >= 13 ? 3 : lane]);
            return (f & 1) ? term : nir_fsub(b, nir_imm_float(b, 1), term);
        }
        nir_def* a[] = {src, sa, dst, da};
        nir_def* term = a[(f >> 1) - 1];
        return (f & 1) ? nir_fsub(b, nir_imm_float(b, 1), term) : term;
    };
    nir_def* s = nir_fmul(b, src, factor(lane == 3 ? m.srcAlpha : m.srcRgb));
    nir_def* d = nir_fmul(b, dst, factor(lane == 3 ? m.dstAlpha : m.dstRgb));
    if (op == 1) return nir_fsub(b, s, d);
    if (op == 2) return nir_fsub(b, d, s);
    return nir_fadd(b, s, d);
}

struct XrLower {
    const XrWrites& writes;
    uint32_t changed = 0;
    bool unsupported = false;
};

static bool xrStore(nir_builder* b, nir_intrinsic_instr* in, void* data) {
    auto& lower = *static_cast<XrLower*>(data);
    const XrWrites& writes = lower.writes;
    nir_src* value;
    uint32_t bit, slot = 0;
    auto reject = [&]() { lower.unsupported = true; return false; };
    if (b->shader->info.stage == MESA_SHADER_COMPUTE && in->intrinsic == nir_intrinsic_image_store) {
        if (!nir_src_is_const(in->src[0])) return reject();
        const unsigned slot = nir_src_as_uint(in->src[0]);
        if (slot >= 32) return false;
        bit = 1u << slot;
        if (!(writes.mask & bit)) return false;
        if (nir_alu_type_get_base_type(nir_intrinsic_src_type(in)) != nir_type_float) return reject();
        value = &in->src[3];
    } else if (b->shader->info.stage == MESA_SHADER_FRAGMENT && in->intrinsic == nir_intrinsic_store_deref) {
        auto* d = nir_src_as_deref(in->src[0]);
        if (d->deref_type != nir_deref_type_var || d->var->data.mode != nir_var_shader_out ||
            d->var->data.location < FRAG_RESULT_DATA0) return false;
        slot = d->var->data.location - FRAG_RESULT_DATA0;
        if (slot >= kMaxColorOutputs || !(writes.mask & (1u << slot))) return false;
        if (d->var->data.index != 0 || d->var->data.location_frac || nir_intrinsic_write_mask(in) != 15 ||
            !glsl_type_is_float_16_32_64(d->var->type)) return reject();
        bit = 1u << slot;
        value = &in->src[1];
    } else return false;
    nir_def* v = value->ssa;
    if (v->num_components != 4 || (v->bit_size != 16 && v->bit_size != 32)) return reject();
    b->cursor = nir_before_instr(&in->instr);
    nir_def* src = v->bit_size == 16 ? nir_f2f32(b, v) : v;
    nir_def* dst = nullptr;
    const auto& blend = writes.at(slot);
    if (blend.enabled) {
        _nir_load_output_indices opts{};
        opts.dest_type = nir_type_float32;
        opts.io_semantics.location = FRAG_RESULT_DATA0 + slot;
        opts.io_semantics.num_slots = 1;
        opts.io_semantics.fb_fetch_output = true;
        opts.io_semantics.fb_fetch_output_coherent = true;
        dst = _nir_build_load_output(b, 4, 32, nir_imm_int(b, 0), opts);
        b->shader->info.outputs_read |= BITFIELD64_BIT(FRAG_RESULT_DATA0 + slot);
        b->shader->info.fs.uses_fbfetch_output = true;
        b->shader->info.fs.fbfetch_coherent = true;
    }
    nir_def* pixel[4];
    const bool alpha = (writes.alpha & bit) != 0;
    for (unsigned c = 0; c < 4; ++c) {
        nir_def* x = nir_channel(b, src, c);
        if (dst) {
            nir_def* da = alpha ? nir_channel(b, dst, 3) : nir_imm_float(b, 1);
            x = xrBlend(b, blend, writes.constant, c, x, nir_channel(b, dst, c), nir_channel(b, src, 3), da);
        }
        pixel[c] = c == 3 && !alpha ? nir_imm_float(b, 1) : xrCode(b, x, c != 3 && (writes.gamma & bit), c == 3);
    }
    // The XR plane is RGBA16F. The CPU decoder and clears use nearest
    // even. A float output left to the A650 colour path instead lost one
    // binary16 step at sRGB code 921 (1.1240234375 instead of 1.125). Round
    // only after blending, quantising the code and decoding back to linear.
    // Preserve the store type, with no rounding left to do at export.
    nir_def* half = nir_f2f16_rtne(b, nir_vec(b, pixel, 4));
    nir_src_rewrite(value, v->bit_size == 16 ? half : nir_f2f32(b, half));
    lower.changed |= bit;
    return true;
}

static bool lowerXr(nir_shader* nir, const XrWrites& writes, std::string* why) {
    for (unsigned slot = 0; slot < kMaxColorOutputs; ++slot) {
        const ColorBlend& m = writes.at(slot);
        if (m.enabled && nir->info.stage != MESA_SHADER_FRAGMENT) return refuse(why, "XR blend outside fragment stage");
        if (m.enabled && ((writes.mask >> slot) & 1u) && (m.rgbOp > 4 || m.alphaOp > 4 ||
            m.srcRgb > 14 || m.dstRgb > 14 || m.srcAlpha > 14 || m.dstAlpha > 14))
            return refuse(why, "XR writes: unsupported blend operation or factor");
    }
    XrLower lower{writes};
    nir_shader_intrinsics_pass(nir, xrStore, nir_metadata_control_flow, &lower);
    if (lower.unsupported || !writes.mask || lower.changed != writes.mask)
        return refuse(why, "XR writes require direct float4 or half4 output stores");
    return true;
}

// Stop at the same optimized NIR for an offline read-set query on a cache
// hit. This part neither generates instructions nor publishes a shader.
bool prepareVariant(Translation& t, PassOrder order, std::string* why, const XrWrites* xr) {
    ir3_compiler* compiler = theCompiler();
    nir_shader* nir = t.nir;
    // what the consumer owes before ir3: the front end emits NIR's own system values, as the SPIR-V one does
    t.begin(Phases::Lower);
    nir_lower_system_values(nir);
    nir_lower_compute_system_values(nir, nullptr);   // a no-op outside compute, run for every stage as ir3_cmdline.c runs it
    // [[point_coord]] is a varying the hardware fills for a point sprite (VPC_VARYING_PS_REPL_MODE), not a system value
    // ir3 knows: left as load_point_coord, ir3 reports "Unhandled intrinsic" and then reaches unreachable(), which a
    // release build turns into a trap in the application -- backboardd, for CoreAnimation's fixed_frag_lph_cpf. turnip
    // has it as a VARYING_SLOT_PNTC input (nir_lower_sysvals_to_varyings, which takes the system-value variable; the
    // front end emits the intrinsic itself, hence lowerPointCoord); the link gives that input its replacement.
    if (nir->info.stage == MESA_SHADER_FRAGMENT) {
        nir_shader_intrinsics_pass(nir, lowerPointCoord, nir_metadata_control_flow, nullptr);
    }
    if (order == PassOrder::kCompute) {
        nir_lower_io(nir, nir_variable_mode(nir_var_shader_in | nir_var_shader_out), ir3_glsl_type_size,
                     nir_lower_io_use_interpolated_input_intrinsics);
    }
    ir3_shader_nir_options nirOptions{};
    nir_shader_intrinsics_pass(nir, lowerHalfDerivative, nir_metadata_control_flow, nullptr);
    nir_shader_instructions_pass(nir, lowerUclz, nir_metadata_control_flow, nullptr);
    ir3_nir_lower_io_to_temporaries(nir);
    if (xr && !lowerXr(nir, *xr, why)) return false;
    scratchToLocal(nir);
    t.begin(Phases::Finalize);
    ir3_finalize_nir(compiler, &nirOptions, nir);
    lowerBarrierArrays(nir, compiler);
    t.begin(Phases::Post);
    // Inspect only the final, specialised fragment. No changes to any NIR retained by translate().
    if (t.fetchFormat && t.fbSamples == 1 && nir->info.stage == MESA_SHADER_FRAGMENT)
        t.fetchRewrite = tryFetchBlend(nir);
    if (!lowerFbRead(nir, t.fbTargets, t.fbSamples, why)) return false;

    t.shader = static_cast<ir3_shader*>(rzalloc_size(nullptr, sizeof(ir3_shader)));
    t.shader->compiler = compiler;
    t.shader->type = nir->info.stage;
    t.shader->nir = nir;
    ir3_nir_post_finalize(t.shader);
    t.cover = cover_nir::inspect(nir);
    t.begin(Phases::Lower);
    // (and what the widening left -- f2f16 of an f2f32 -- folded as ir3's own passes leave nothing to fold: its variant
    // lowering asserts that the loop has no more to do)
    if (nir_shader_intrinsics_pass(nir, widenHalfVarying, nir_metadata_control_flow, nullptr)) {
        ir3_optimize_loop(compiler, &t.shader->options.nir_options, nir);
    }
    if (nir->info.stage == MESA_SHADER_VERTEX)
        t.inputLanes = cover_nir::inputLanes(nir);
    // Only the surviving per-control-point loads need HS map entries.
    // air.patch_control_point_input declares arrays, not direct VS inputs.
    // Without gathering, ir3 computes a zero-word map for live DS inputs.
    if (apple3() && nir->info.stage == MESA_SHADER_TESS_EVAL)
        nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
    return true;
}

bool compileVariant(Translation& t, PassOrder order, std::string* why, const XrWrites* xr = nullptr) {
    if (!prepareVariant(t, order, why, xr)) return false;
    ir3_compiler* compiler = t.shader->compiler;
    nir_shader* nir = t.nir;
    ir3_shader_variant* v = static_cast<ir3_shader_variant*>(rzalloc_size(t.shader, sizeof(ir3_shader_variant)));
    t.v = v;
    v->type = t.shader->type;   // the key stays zero: no ucp, msaa, sample shading or rasterflat (ir3_cmdline.c:336, 504)
    // ... but a post-tessellation stage's: the patch's kind, which ir3_nir_lower_tess_eval reads its inputs by
    if (order == PassOrder::kPatchTriangles || order == PassOrder::kPatchQuads) {
        v->key.tessellation = order == PassOrder::kPatchQuads ? IR3_TESS_QUADS : IR3_TESS_TRIANGLES;
    } else if (v->type == MESA_SHADER_TESS_EVAL || v->type == MESA_SHADER_TESS_CTRL) {
        v->key.tessellation = nir->info.tess._primitive_mode == TESS_PRIMITIVE_QUADS ? IR3_TESS_QUADS : IR3_TESS_TRIANGLES;
    }
    // ir3_shader.c alloc_variant normally copies the patch interface.
    if (apple3() && (v->type == MESA_SHADER_TESS_EVAL || v->type == MESA_SHADER_TESS_CTRL)) {
        v->tess.primitive_mode = nir->info.tess._primitive_mode;
        v->tess.tcs_vertices_out = nir->info.tess.tcs_vertices_out;
        v->tess.spacing = gl_tess_spacing(nir->info.tess.spacing);
        v->tess.ccw = nir->info.tess.ccw;
        v->tess.point_mode = nir->info.tess.point_mode;
    }
    v->compiler = compiler;
    v->const_state = static_cast<struct ir3_const_state*>(rzalloc_size(v, sizeof(struct ir3_const_state)));
    // the driver UBOs unassigned, as alloc_variant leaves them (ir3_shader.c:347-350): ir3_get_driver_ubo takes the next
    // free UBO index for one only when it reads -1 -- zeroed, the constant data's (a module constant table) asserted
    v->const_state->consts_ubo.idx = -1;
    v->const_state->driver_params_ubo.idx = -1;
    v->const_state->primitive_map_ubo.idx = -1;
    v->const_state->primitive_param_ubo.idx = -1;
    // what ir3_shader.c's alloc_variant sets and a hand-built variant must too: the merged register file every gen-6
    // driver compiles for (SP_xS_CTRL_REG0.MERGEDREGS says what the code was allocated for), the IBO counts the
    // dispatch programs into SP_xS_CONFIG, the name, and for a fragment stage the four fs fields it copies from
    // nir->info.fs (ir3_shader.c:322-326): early tests, dual-source colour, framebuffer fetch and its coherence
    v->mergedregs = compiler->gen >= 6;
    v->num_ssbos = nir->info.num_ssbos;
    v->num_ibos = nir->info.num_ssbos + nir->info.num_images;
    v->name = ralloc_strdup(v, nir->info.name);
    if (v->type == MESA_SHADER_FRAGMENT) {
        v->fs.early_fragment_tests = nir->info.fs.early_fragment_tests;
        v->fs.color_is_dual_source = nir->info.fs.color_is_dual_source;
        v->fs.uses_fbfetch_output = nir->info.fs.uses_fbfetch_output;
        v->fs.fbfetch_coherent = nir->info.fs.fbfetch_coherent;
    }
    // A fragment stage in waves of 128 where its registers fit twice (ir3_should_double_threadsize), as turnip lets one
    // (tu_shader.cc's SINGLE_OR_DOUBLE): a variant built by hand has its options zeroed, and zero is IR3_SINGLE_ONLY,
    // which held every fragment stage here to 64. A stage that works across its subgroup keeps 64, the size it was
    // given before
    if (v->type == MESA_SHADER_FRAGMENT && !usesSubgroup(nir)) {
        v->shader_options.api_wavesize = v->shader_options.real_wavesize = IR3_SINGLE_OR_DOUBLE;
    }
    t.shader->variants = v;
    t.shader->variant_count = 1;
    if (nir->info.stage == MESA_SHADER_FRAGMENT && needsQuadHelpers(nir)) nir->info.fs.needs_quad_helper_invocations = true;
    t.begin(Phases::Ir3);
    if (ir3_compile_shader_nir(compiler, t.shader, v) != 0) return refuse(why, std::string("ir3 refused ") + t.name());
    t.begin(Phases::Other);
    {
        std::string name = t.name();
        if (!fixPrefetchSamplers(nir, v, &name, why)) return false;
    }
    t.begin(Phases::Assemble);
    t.bin = static_cast<uint32_t*>(ir3_shader_assemble(v));
    t.begin(Phases::Other);
    if (t.bin == nullptr) return refuse(why, std::string("ir3 compiled ") + t.name() + " and could not assemble it");
    return true;
}

// what a CompiledKernel and a CompiledStage both own around their Kernel
struct KernelHome {
    Kernel& k;
    std::vector<uint32_t>& words;
    std::vector<uint32_t>& immediates;
    std::vector<Resource>& resources;
    std::string& name;
    std::string& listing;
};

// The Kernel, field for field as tools/mesa/ir3-dump.patch writes a fixture (its emit_kernel_fields), the owned
// vectors it points into, the resources as the front end declared them with the instructions' shape beside each, and
// the listing. HIGHEST_SAMPLER is walkTextures' (see numSamp below). The compute-only fields of a vertex or fragment
// stage come out at their zeros / kNoRegid / kNoConstRegid from the same lines, as render.hpp says a Stage's do.
bool fillKernel(Translation& t, const KernelHome& out, uint32_t highestSampler, std::string* why) {
    ir3_shader_variant* v = t.v;
    Kernel& k = out.k;
    const struct ir3_const_state* cs = ir3_const_state(v);
    if (cs->ubo_state.num_enabled > kMaxUboRanges) {
        return refuse(why, std::to_string(cs->ubo_state.num_enabled) + " pushed constant ranges: the Kernel holds " + std::to_string(kMaxUboRanges));
    }
    // ir3's num_samp is BITSET_LAST_BIT(textures_used) + num_images (ir3_compiler_nir.c:5394-5395): the texture count
    // with the images added, never a sampler count. NTEX = NSAMP = num_samp is what Gallium and computerator program,
    // so it is kept; a sampler index at or past it is only reasoned about (ir3_cp.c:586 keeps s# as its own field, so
    // the GPU sees the index whatever NSAMP says) and nothing has measured what NSAMP gates: raise NSAMP to cover the
    // highest sampler named, which costs nothing when, as in every kernel so far, the texture count already covers it.
    uint32_t numSamp = uint32_t(v->num_samp);
    if (k.samplerMask != 0 && highestSampler + 1 > numSamp) numSamp = highestSampler + 1;
    // (a kernel's NTEX is 8 bits and its NSAMP counts the samplers past 31 textures and images: compute.cpp; a draw
    // stage's xS_CONFIG keeps NSAMP = numSamp, and render.cpp refuses one past 31)
    if (numSamp > (v->type == MESA_SHADER_COMPUTE ? 255u : 31u)) {
        return refuse(why, std::string(t.name()) + " counts " + std::to_string(numSamp) + " textures and images: " +
                               (v->type == MESA_SHADER_COMPUTE ? "NTEX holds 255" : "NSAMP holds 31"));
    }
    out.name = t.nir->info.name ? t.nir->info.name : "kernel";
    for (unsigned i = 0; i < t.info.num_resources; i++) {
        const air_resource& r = t.info.resources[i];
        Resource::Kind kind = r.kind == AIR_RESOURCE_CONSTANT_BUFFER   ? Resource::kConstantBuffer
                              : r.kind == AIR_RESOURCE_DEVICE_BUFFER   ? Resource::kDeviceBuffer
                              : r.kind == AIR_RESOURCE_THREADGROUP_BUFFER ? Resource::kThreadgroupBuffer
                              : r.kind == AIR_RESOURCE_TEXTURE         ? Resource::kTexture
                              : r.kind == AIR_RESOURCE_IMAGE           ? Resource::kImage
                                                                       : Resource::kSampler;
        Resource res{};
        res.kind = kind; res.index = r.index; res.sizeBytes = r.size; res.read = r.read; res.write = r.write; res.irWrite = r.ir_write;
        res.typeName = r.type_name ? r.type_name : "";
        res.nullTexture = r.null_texture;
        res.inlineSampler = r.inline_sampler;
        res.icbIndexWidth = r.icb_index_width;
        res.icbIndexBinding = r.icb_index_binding;
        for (unsigned j = 0; j < r.icb_count; ++j) {
            auto& x = r.icb_uses[j];
            res.icbBindings.push_back({x.stage,x.src,x.dst,x.slot,x.base,x.stride});
        }
        if (r.argbuf_set != ~0u) {
            res.argbufSet = r.argbuf_set;
            res.argbufOffset = r.argbuf_whole ? kArgbufWhole : r.argbuf_offset;
        }
        // the shape the instructions address the index with, from the walk; a declared texture no instruction touches
        // keeps its zeros (kTexDimNone), which the dispatch then does not check a binding against
        if ((kind == Resource::kTexture || kind == Resource::kImage) && r.index < kMaxTextureSlots) {
            const KernelTexture& tx = k.textures[r.index];
            if ((kind == Resource::kTexture && tx.kind == kTexSampled) || (kind == Resource::kImage && tx.kind == kTexImage)) {
                res.textureDim = tx.dim;
                res.textureArray = tx.isArray;
                res.element = tx.element;
            }
        }
        // The declaration and the instructions must name the same class. They did not for every half or float image
        // until 29 October: the front end typed a texture write by the call's return type (void, so uint), ir3 emitted
        // stib.b.typed.*.u16/u32 for half and float values, and a typed store converts its source as its type says. The
        // dispatch judges a bound format by the instructions' class, so a disagreement here would refuse the right
        // format or convert the wrong way; it is refused at compile time, naming both.
        uint8_t declared = 0;
        if ((kind == Resource::kTexture || kind == Resource::kImage) && res.textureDim != 0 && declaredElement(res.typeName, &declared) &&
            declared != res.element) {
            static const char* const names[] = {"float", "uint", "int"};
            return refuse(why, out.name + " declares texture " + std::to_string(r.index) + " as " + res.typeName + " but its instructions move " +
                                   names[res.element] + " values through it: the front end's typing of the access is off");
        }
        out.resources.push_back(std::move(res));
    }
    out.words.assign(t.bin, t.bin + v->info.size / 4);
    out.immediates.assign(cs->immediates, cs->immediates + cs->immediates_count);
    // (ARCTURUS_ENGINE_LISTING=0: none -- the disassembly is a fifth of a CoreAnimation stage's compile, and the window
    // server reads no listing)
    static const bool listings = [] { const char* e = getenv("ARCTURUS_ENGINE_LISTING"); return e == nullptr || e[0] != '0'; }();
    if (listings) {
        char* text = nullptr;
        size_t length = 0;
        FILE* f = open_memstream(&text, &length);
        if (f != nullptr) {
            ir3_shader_disasm(v, t.bin, f);
            fclose(f);
            out.listing.assign(text, length);
            free(text);
        }
    }
    k.words = out.words.data();
    k.numWords = uint32_t(out.words.size());
    k.instrlen = v->instrlen;
    k.constlen = v->constlen;
    k.maxReg = v->info.max_reg;
    k.maxHalfReg = v->info.max_half_reg;
    k.doubleThreadsize = v->info.double_threadsize;
    k.mergedRegs = v->mergedregs;
    k.earlyPreamble = v->early_preamble;
    k.branchstackHw = ir3_shader_branchstack_hw(v);
    k.sharedSize = v->shared_size;
    k.pvtmemSize = v->pvtmem_size;
    k.pvtmemPerWave = v->pvtmem_per_wave;
    for (int i = 0; i < 3; i++) k.localSize[i] = v->local_size[i];
    k.localSizeVariable = v->local_size_variable;
    k.localIdRegid = ir3_find_sysval_regid(v, SYSTEM_VALUE_LOCAL_INVOCATION_ID);
    k.workGroupIdRegid = ir3_find_sysval_regid(v, SYSTEM_VALUE_WORKGROUP_ID);
    k.immediates = out.immediates.empty() ? nullptr : out.immediates.data();
    k.numImmediates = uint32_t(out.immediates.size());
    k.immediatesOffsetVec4 = cs->allocs.max_const_offset_vec4;
    k.driverParamsOffsetVec4 = ir3_const_can_upload(&cs->allocs, IR3_CONST_ALLOC_DRIVER_PARAMS, v->constlen)
                                   ? int32_t(cs->allocs.consts[IR3_CONST_ALLOC_DRIVER_PARAMS].offset_vec4)
                                   : -1;
    k.numUbos = cs->num_ubos;
    k.numSsbos = v->num_ssbos;
    k.ssboUndeclared = 0;
    for (uint32_t slot = 0; slot < k.numSsbos && slot < 32; slot++) {
        bool declared = false;
        for (unsigned i = 0; i < t.info.num_resources; i++) {
            declared |= t.info.resources[i].kind == AIR_RESOURCE_DEVICE_BUFFER && t.info.resources[i].index == slot;
        }
        if (!declared) k.ssboUndeclared |= 1u << slot;
    }
    k.numIbos = v->num_ibos;
    k.numSamp = numSamp;
    // ir3_image.c assigns slots on first use, not by argument number. In
    // particular the FS slot already includes any VS prefix in the IBO table.
    const auto& map = v->image_mapping;
    if (map.num_tex > 0 && (!t.sampleBuffers ||
                            map.tex_base + map.num_tex > kMaxDrawSamplerSlots))
        return refuse(why, "ISAM texture or sampler table overflow");
    for (unsigned j = 0; j < map.num_tex; ++j) {
        const uint32_t tex = map.tex_base + j;
        const uint32_t slot = map.tex_to_image[j] & ~IBO_SSBO;
        if (!(map.tex_to_image[j] & IBO_SSBO) || slot >= k.numSsbos || tex < k.numTextureSlots ||
            k.textures[tex].kind == kTexSampled || t.fbTargets[tex] || tex >= k.numSamp)   // (a target's fetch, which textures[] does not name yet)
            return refuse(why, "ir3 ISAM descriptor does not fit the stage");
        k.isamBuffer[tex] = uint8_t(slot + 1);
        k.numTextureSlots = tex + 1;
    }
    for (uint32_t i = 0; i < kMaxUboRanges; i++) {
        if (i < cs->ubo_state.num_enabled) {
            const struct ir3_ubo_range& r = cs->ubo_state.range[i];
            k.uboRanges[i] = KernelUboRange{r.ubo.block, r.offset / 16, r.start / 4, (r.end - r.start) / 4};
        } else {
            k.uboRanges[i] = KernelUboRange{0, 0, 0, 0};
        }
    }
    k.numUboRanges = cs->ubo_state.num_enabled;
    k.numBufs = 0;   // a compiled kernel binds its buffers as SSBOs and UBOs, and reads its grid from the driver params
    for (uint32_t i = 0; i < kMaxBufs; i++) k.bufs[i] = KernelBuf{0, kNoConstRegid};
    k.numwgConstRegid = kNoConstRegid;
    k.constantDataOffset = v->info.constant_data_offset;
    k.constantDataSize = v->constant_data_size;
    k.constantDataUbo = cs->consts_ubo.idx >= 0 ? uint32_t(cs->consts_ubo.idx) + 1 : 0;
    // The device buffers' low bits are served from the constants alone. Where ir3 had no room to push them, every word
    // of that buffer reads zero, and only offsets a descriptor can say are taken.
    k.byteOffsetsUbo = t.info.byte_offsets_ubo;
    k.byteSlots = 0;
    for (uint32_t i = 0; i < k.numUboRanges; i++) {
        const KernelUboRange& r = k.uboRanges[i];
        if (k.byteOffsetsUbo != 0 && r.block == k.byteOffsetsUbo - 1) {
            for (uint32_t w = 0; w < 2; w++)
                if (r.startDword <= w && w < r.startDword + r.sizeDwords) k.byteSlots |= t.info.byte_slots & (0xffffu << (16 * w));
        }
    }
    k.name = out.name.c_str();
    k.source = "";
    return true;
}

// --- the vertex and fragment stage ---------------------------------------------------------------------------------------
// The class of each output's declared type, read off the NIR's shader_out variables BEFORE lowering (nir_lower_io
// turns them into store_output intrinsics and ir3's outputs[] then knows a register and a slot, not whether the bits
// were meant as a float or as an integer -- which is what a colour target's format must agree with). The front end
// types a float or half output as a float vector and EVERY integer output as GLSL_TYPE_INT (air_to_nir.c make_io_var:
// uint4 and int4 are both <4 x i32> in LLVM, and it does not read air.arg_type_name for outputs), so the classes are
// float (kElemFloat) and integer (kElemUint, the class of the Uint formats, the only integer formats served). Indexed
// by location: gl_varying_slot for a VS, gl_frag_result for an FS. The same walk is the fixture writer's
// walk_output_classes, and the class travels in StageOutput::pad until render.hpp names the field.
constexpr uint32_t kOutputLocations = 96;
struct OutputClasses {
    uint8_t cls[kOutputLocations] = {};
    bool known[kOutputLocations] = {};
};

// whether a stage writes memory a draw replayed tile by tile would write again: a store or an atomic on a device buffer
// or on global memory, as the front end emits them (images are refused at the link)
bool writesMemoryOf(nir_shader* nir) {
    nir_foreach_function_impl(impl, nir) {
        nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
                if (instr->type != nir_instr_type_intrinsic) continue;
                switch (nir_instr_as_intrinsic(instr)->intrinsic) {
                case nir_intrinsic_store_ssbo: case nir_intrinsic_ssbo_atomic: case nir_intrinsic_ssbo_atomic_swap: case nir_intrinsic_store_global:
                case nir_intrinsic_global_atomic: case nir_intrinsic_global_atomic_swap: case nir_intrinsic_store_deref: {
                    if (nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_store_deref) {
                        nir_deref_instr* d = nir_src_as_deref(nir_instr_as_intrinsic(instr)->src[0]);
                        if (!nir_deref_mode_may_be(d, nir_var_mem_ssbo | nir_var_mem_global)) break;
                    }
                    return true;
                }
                case nir_intrinsic_deref_atomic: case nir_intrinsic_deref_atomic_swap: {
                    nir_deref_instr* d = nir_src_as_deref(nir_instr_as_intrinsic(instr)->src[0]);
                    if (nir_deref_mode_may_be(d, nir_var_mem_ssbo | nir_var_mem_global)) return true;
                    break;
                }
                default: break;
                }
            }
        }
    }
    return false;
}

bool walkOutputClasses(nir_shader* nir, OutputClasses& oc, std::string* why) {
    nir_foreach_shader_out_variable(var, nir) {
        unsigned loc = var->data.location;
        if (loc >= kOutputLocations) {
            return refuse(why, std::string(nir->info.name ? nir->info.name : "the function") + " writes an output at location " + std::to_string(loc) +
                                   ", past the " + std::to_string(kOutputLocations) + " the Stage indexes");
        }
        oc.cls[loc] = glsl_type_is_float_16_32_64(glsl_without_array(var->type)) ? kElemFloat : kElemUint;
        oc.known[loc] = true;
    }
    return true;
}

// The fields of render.hpp's Stage after its Kernel, from the variant the way turnip and fd6 read them (the field
// comments in render.hpp name the register each feeds), with the semantics of tools/mesa/ir3-dump.patch's
// emit_stage_fields line for line: compiler_test holds the two to each other field for field. The slot namespaces
// differ by stage -- VARYING_SLOT_POS and FRAG_RESULT_DEPTH are both 0, PSIZ and STENCIL both 1 -- so the vertex-only
// fields are read from a VS only and the fragment-only ones from an FS only, the others staying at a6xx::kRegidNone / 0; a
// sysval lookup (ir3_find_sysval_regid filters on the sysval bit, gl_system_value numbering) is the same for both.
// ir3 places an output at its driver_location (setup_output: outputs[base]), and the front end gives every declared
// output one before NIR has seen which are written, so an output the function never writes (Resident Evil 4's VSGUI
// leaves its TexCoord1 undef) is a hole in the table: zeroed, slot 0, no register. Slot 0 is VARYING_SLOT_POS for a
// vertex stage and FRAG_RESULT_DEPTH for a fragment one, and ir3_find_output_regid takes the first match -- the hole --
// so VSGUI was refused as writing no position. A hole is not an output; these lookups pass over it.
int writtenOutput(const ir3_shader_variant* v, unsigned slot) {
    for (unsigned i = 0; i < v->outputs_count; i++) {
        if (v->outputs[i].slot == slot && v->outputs[i].regid != a6xx::kRegidNone) return int(i);
    }
    return -1;
}

uint32_t writtenOutputRegid(const ir3_shader_variant* v, unsigned slot) {
    const int k = writtenOutput(v, slot);
    return k < 0 ? a6xx::kRegidNone : ir3_get_output_regid(&v->outputs[k]);
}

bool fillStage(Translation& t, const OutputClasses& oc, Stage& s, std::string* why) {
    const ir3_shader_variant* v = t.v;
    const bool vs = v->type == MESA_SHADER_VERTEX;
    s.cover = t.cover;
    s.kind = vs ? kStageVertex : v->type == MESA_SHADER_TESS_EVAL ? kStageTessEval : kStageFragment;
    if (v->inputs_count > kMaxStageInputs) {
        return refuse(why, std::string(t.name()) + " has " + std::to_string(v->inputs_count) + " inputs: the Stage holds " + std::to_string(kMaxStageInputs));
    }
    if (v->outputs_count > kMaxStageOutputs) {
        return refuse(why, std::string(t.name()) + " has " + std::to_string(v->outputs_count) + " outputs: the Stage holds " + std::to_string(kMaxStageOutputs));
    }
    for (unsigned i = 0; i < v->inputs_count; i++) {
        const auto& in = v->inputs[i];
        s.inputs[i] = StageInput{in.slot, in.regid, in.compmask, in.inloc, uint8_t(in.sysval), uint8_t(in.bary), uint8_t(in.flat), uint8_t(in.half)};
    }
    s.numInputs = v->inputs_count;
    s.numOutputs = 0;
    for (unsigned i = 0; i < v->outputs_count; i++) {
        const ir3_shader_output& o = v->outputs[i];
        if (o.regid == a6xx::kRegidNone) continue;   // a hole (writtenOutput), not an output to link
        uint8_t cls = o.slot < kOutputLocations && oc.known[o.slot] ? oc.cls[o.slot] : 0;
        s.outputs[s.numOutputs++] = StageOutput{o.slot, o.regid, uint8_t(o.half), cls};
    }
    // --- a vertex stage ---
    s.numAttributes = 0;
    s.positionRegid = a6xx::kRegidNone;
    s.pointSizeRegid = a6xx::kRegidNone;
    s.writesLayer = s.writesViewport = 0;
    // A domain shader consumes control-point inputs, not VFD attributes.
    // Its position and user outputs use the vertex namespace. Slot zero
    // would otherwise alias FRAG_RESULT_DEPTH.
    const bool geometryOutput = vs || (s.kind == kStageTessEval && apple3());
    if (vs) {
        for (unsigned i = 0; i < v->inputs_count; i++) {
            if (!v->inputs[i].sysval && v->inputs[i].regid != a6xx::kRegidNone) s.numAttributes++;
        }
    }
    if (geometryOutput) {
        s.positionRegid = writtenOutputRegid(v, VARYING_SLOT_POS);
        s.pointSizeRegid = writtenOutputRegid(v, VARYING_SLOT_PSIZ);
        s.writesLayer = writtenOutput(v, VARYING_SLOT_LAYER) >= 0;
        s.writesViewport = writtenOutput(v, VARYING_SLOT_VIEWPORT) >= 0;
    }
    s.vertexIdRegid = ir3_find_sysval_regid(v, SYSTEM_VALUE_VERTEX_ID);
    s.instanceIdRegid = ir3_find_sysval_regid(v, SYSTEM_VALUE_INSTANCE_ID);
    s.clipMask = v->clip_mask;
    s.cullMask = v->cull_mask;
    // --- a fragment stage ---
    s.totalIn = v->total_in;
    s.fragCoordRegid = ir3_find_sysval_regid(v, SYSTEM_VALUE_FRAG_COORD);
    s.fragcoordCompmask = v->fragcoord_compmask;
    for (uint32_t i = 0; i < kIjCount; i++) s.ijRegid[i] = ir3_find_sysval_regid(v, SYSTEM_VALUE_BARYCENTRIC_PERSP_PIXEL + i);   // ir3's IJ order
    s.faceRegid = ir3_find_sysval_regid(v, SYSTEM_VALUE_FRONT_FACE);
    s.sampleIdRegid = ir3_find_sysval_regid(v, SYSTEM_VALUE_SAMPLE_ID);
    s.sampleMaskInRegid = ir3_find_sysval_regid(v, SYSTEM_VALUE_SAMPLE_MASK_IN);
    s.numColorOutputs = 0;
    for (uint32_t i = 0; i < kMaxColorOutputs; i++) {
        s.colorRegid[i] = a6xx::kRegidNone;
        s.colorHalf[i] = 0;
        if (!geometryOutput) {
            int k = writtenOutput(v, gl_varying_slot(FRAG_RESULT_DATA0 + i));
            if (k >= 0) {
                // ir3_get_output_regid's HALF_REG_ID, split into the two fields
                s.colorRegid[i] = v->outputs[k].regid;
                s.colorHalf[i] = v->outputs[k].half;
                s.numColorOutputs = i + 1;
            }
        }
    }
    s.depthRegid = s.sampleMaskRegid = s.stencilRefRegid = a6xx::kRegidNone;
    if (!geometryOutput) {
        s.depthRegid = writtenOutputRegid(v, FRAG_RESULT_DEPTH);
        s.sampleMaskRegid = writtenOutputRegid(v, FRAG_RESULT_SAMPLE_MASK);
        s.stencilRefRegid = writtenOutputRegid(v, FRAG_RESULT_STENCIL);
    }
    s.writesPos = v->writes_pos;
    s.writesSmask = v->writes_smask;
    s.writesStencilref = v->writes_stencilref;
    s.dualSrcBlend = v->dual_src_blend;
    s.hasKill = v->has_kill;
    s.perSamp = v->per_samp;
    s.readsPrimid = v->reads_primid;
    s.fbRead = v->fb_read;
    s.needPixlod = v->need_pixlod;
    s.needFullQuad = v->need_full_quad;
    s.numSamplerPrefetch = v->num_sampler_prefetch;
    for (unsigned i = 0; i < v->num_sampler_prefetch && i < kMaxSamplerPrefetch; i++) {
        const ir3_sampler_prefetch& p = v->sampler_prefetch[i];
        s.prefetch[i] = SamplerPrefetch{p.src, p.samp_id, p.tex_id, p.dst, p.wrmask, p.half_precision, uint8_t(p.tex_opc == OPC_SAM ? 1 : 0),
                                        uint8_t(p.bindless ? 1 : 0)};
    }
    s.prefetchEndOfQuad = v->prefetch_end_of_quad;
    return true;
}

std::string stageName(const CompiledStage& s) {
    return std::string(s.stage.kind == kStageVertex      ? "the vertex stage "
                       : s.stage.kind == kStageTessEval ? "the post-tessellation stage "
                                                        : "the fragment stage ") +
           s.name;
}

// the class a format holds its channels as, in the words the refusal uses
const char* className(uint8_t element) { return element == kElemFloat ? "floats" : "integers"; }

}  // namespace

bool hasCompiler() { return theCompiler() != nullptr; }

// The vertex stage of a patch draw is driver-generated. VS and HS see the
// same IBO table. Slot 0 is the factors, 1 two vec4s of draw parameters,
// 2 the optional patch index buffer, followed by control point streams
// and optionally their common indices. No readback of either index list.
// The internal interface is dense float4. The generated VS reads only the
// actual components and repeats patch attributes across the patch's lanes.
// A procedural domain still requires a VS->HS link.
std::unique_ptr<CompiledPatchVertex> compilePatchVertex(bool quad, bool remap, unsigned indexBytes, unsigned points,
                                                        unsigned attributes, std::string* why, const PatchInputs* inputs) {
    if (!apple3() || a6xx::kChipId != 0x06050002u || !hasCompiler() || !points || points > 32 ||
        attributes > kMaxVertexAttributes || (indexBytes && indexBytes != 2 && indexBytes != 4)) {
        refuse(why, "unsupported patch control-point stream");
        return nullptr;
    }
    Translation t;
    t.mem = ralloc_context(nullptr);
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, ir3_get_compiler_options(theCompiler()),
                                                  "patch vertices %u x %u", points, attributes);
    t.nir = b.shader;
    ralloc_steal(t.mem, t.nir);
    auto& info = t.nir->info;
    const unsigned stream = remap ? 3 : 2;
    const unsigned streams = inputs ? inputs->count : unsigned(attributes != 0);
    if (streams > attributes || (attributes && !streams) || stream + streams + bool(indexBytes) > kMaxVertexBuffers) {
        refuse(why, "too many patch input streams");
        return nullptr;
    }
    info.num_ssbos = stream + streams + bool(indexBytes);
    air_resource slots[kMaxVertexBuffers]{};
    t.info.resources = slots;
    t.info.num_resources = info.num_ssbos;
    for (unsigned i = 0; i < info.num_ssbos; ++i) {
        slots[i].kind = AIR_RESOURCE_DEVICE_BUFFER;
        slots[i].index = i;
        slots[i].read = true;
        slots[i].argbuf_set = ~0u;
    }
    auto load = [&](unsigned slot, nir_def* offset, unsigned n, unsigned bits = 32) {
        _nir_load_ssbo_indices fields{};
        fields.align_mul = bits / 8;
        return _nir_build_load_ssbo(&b, n, bits, nir_imm_int(&b, slot), offset, fields);
    };
    // A non-indexed hardware draw emits P consecutive vertices per patch.
    // For a reordered patch, follow the 32-bit patch index before applying
    // any per-control-point index. The HS indexes its factors independently.
    auto* vertex = nir_load_vertex_id(&b);
    nir_def* at = nullptr;
    nir_def* patchAt = nullptr;
    if (attributes) {
        auto* local = nir_udiv(&b, vertex, nir_imm_int(&b, points));
        auto* lane = nir_isub(&b, vertex, nir_imul_imm(&b, local, points));
        auto* patch = remap ? load(2, nir_imul_imm(&b, local, 4), 1)
                            : nir_iadd(&b, local, load(1, nir_imm_int(&b, 0), 1));
        // lanes = {complete source patches, readable point count, stride, byte bias}.
        // Restrict before multiplying, even for an untrusted index supplied
        // by a preceding dispatch. Each stream has at least one full record.
        auto* limits = load(1, nir_imm_int(&b, 16), indexBytes == 2 ? 4 : 3);
        auto* zero = nir_imm_int(&b, 0);
        patch = nir_bcsel(&b, nir_ult(&b, patch, nir_channel(&b, limits, 0)), patch, zero);
        patchAt = patch;
        auto* point = nir_iadd(&b, nir_imul_imm(&b, patch, points), lane);
        if (indexBytes) {
            auto* offset = nir_imul_imm(&b, point, indexBytes);
            if (indexBytes == 2) offset = nir_iadd(&b, offset, nir_channel(&b, limits, 3));
            auto* idx = load(stream + streams, offset, 1, indexBytes * 8);
            point = indexBytes == 2 ? nir_u2u32(&b, idx) : idx;
        }
        point = nir_bcsel(&b, nir_ult(&b, point, nir_channel(&b, limits, 1)), point, zero);
        at = inputs ? point : nir_imul(&b, point, nir_channel(&b, limits, 2));
    }
    for (unsigned i = 0; i < (attributes ? attributes : 1); ++i) {
        _nir_store_output_indices fields{};
        fields.base = i;
        fields.src_type = nir_type_float32;
        fields.write_mask = 15;
        fields.io_semantics.location = VARYING_SLOT_VAR0 + i;
        fields.io_semantics.num_slots = 1;
        nir_def* data;
        if (!attributes) {
            data = nir_vec4(&b, vertex, vertex, vertex, vertex);
        } else if (inputs) {
            const auto& a = inputs->attributes[i];
            if (a.stream >= streams) {
                refuse(why, "missing patch input stream");
                return nullptr;
            }
            const auto& input = inputs->streams[a.stream];
            if (!a.components || a.components > 4 || input.stride < a.components * 4 ||
                a.offset > input.stride - a.components * 4 || ((input.stride | a.offset) & 3)) {
                refuse(why, "invalid patch attribute span");
                return nullptr;
            }
            // A per-patch value follows patch indices, never control-point
            // indices. The last element can end exactly at the BO boundary.
            auto* base = nir_imul_imm(&b, input.perPatch ? patchAt : at, input.stride);
            data = load(stream + a.stream, nir_iadd_imm(&b, base, a.offset), a.components);
            if (a.components < 4) {
                nir_def* values[4];
                for (unsigned j = 0; j < 4; ++j)
                    values[j] = j < a.components ? nir_channel(&b, data, j) : nir_imm_float(&b, j == 3 ? 1.0f : 0.0f);
                data = nir_vec(&b, values, 4);
            }
        } else {
            data = load(stream, nir_iadd_imm(&b, at, i * 16), 4);
        }
        _nir_build_store_output(&b, data, nir_imm_int(&b, 0), fields);
    }
    info.io_lowered = true;
    nir_shader_gather_info(t.nir, nir_shader_get_entrypoint(t.nir));
    if (!compileVariant(t, quad ? PassOrder::kPatchQuads : PassOrder::kPatchTriangles, why)) return nullptr;
    auto out = std::make_unique<CompiledPatchVertex>();
    out->indexBytes = indexBytes;
    KernelHome home{out->kernel, out->words, out->immediates, out->resources, out->name, out->listing};
    if (!fillKernel(t, home, 0, why)) return nullptr;
    const auto& p = ir3_const_state(t.v)->allocs.consts[IR3_CONST_ALLOC_PRIMITIVE_PARAM];
    out->vertexRegid = ir3_find_sysval_regid(t.v, SYSTEM_VALUE_VERTEX_ID);
    out->primitiveRegid = ir3_find_sysval_regid(t.v, SYSTEM_VALUE_PRIMITIVE_ID);
    out->outputWords = t.v->output_size;
    out->paramsVec4 = p.offset_vec4;
    if (!p.size_vec4 || p.offset_vec4 >= t.v->constlen || out->vertexRegid >= a6xx::kRegidNone ||
        out->primitiveRegid >= a6xx::kRegidNone || out->outputWords != (attributes ? attributes : 1) * 4) {
        refuse(why, "incomplete VS to HS patch interface");
        return nullptr;
    }
    out->outputMap.assign(t.v->output_loc, t.v->output_loc + ARRAY_SIZE(t.v->output_loc));
    return out;
}

// An Apple factor stream is dense even when patch IDs come from an index buffer.
// Issue one instance at a time. A draw's constant packet is a storage slot, so
// no CPU read of GPU-produced factors or indices is needed. The A6xx layout
// (relative patch ID, outer, inner) is placed by ir3_nir_lower_tess_ctrl.
std::unique_ptr<CompiledHull> compilePatchHull(bool quad, bool remap, bool pow2, unsigned points, unsigned attributes,
                                                std::string* why) {
    if (!apple3() || a6xx::kChipId != 0x06050002u || !hasCompiler()) {
        refuse(why, "post-tessellation hull stage requires the A650 Apple3 trial");
        return nullptr;
    }
    if (!points || points > 32 || !attributes || attributes > 31) {
        refuse(why, "invalid control-point interface");
        return nullptr;
    }
    Translation t;
    t.mem = ralloc_context(nullptr);
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_TESS_CTRL,
        ir3_get_compiler_options(theCompiler()), "patch factors %s", quad ? "quad" : "triangle");
    t.nir = b.shader;
    ralloc_steal(t.mem, t.nir);
    auto& info = t.nir->info;
    info.tess._primitive_mode = quad ? TESS_PRIMITIVE_QUADS : TESS_PRIMITIVE_TRIANGLES;
    info.tess.tcs_vertices_out = points;
    info.num_ssbos = remap ? 3 : 2;
    air_resource slots[3]{};
    t.info.resources = slots;
    t.info.num_resources = info.num_ssbos;
    for (unsigned i = 0; i < info.num_ssbos; ++i) {
        slots[i].kind = AIR_RESOURCE_DEVICE_BUFFER;
        slots[i].index = i;
        slots[i].read = true;
        slots[i].argbuf_set = ~0u;
    }
    auto load = [&](unsigned slot, nir_def* at, unsigned n) {
        _nir_load_ssbo_indices fields{};
        fields.align_mul = 4;
        return _nir_build_load_ssbo(&b, n, 32, nir_imm_int(&b, slot), at, fields);
    };
    auto store = [&](gl_varying_slot loc, unsigned lane, nir_def* x) {
        _nir_store_output_indices fields{};
        fields.component = lane;
        fields.write_mask = 1;
        fields.src_type = loc == VARYING_SLOT_PRIMITIVE_ID ? nir_type_uint32 : nir_type_float32;
        fields.io_semantics.location = loc;
        fields.io_semantics.num_slots = 1;
        _nir_build_store_output(&b, x, nir_imm_int(&b, 0), fields);
    };
    // Every invocation passes its own control point through without
    // conversion. The VS has already fetched it according to the descriptor.
    nir_def* invocation = nir_load_invocation_id(&b);
    for (unsigned i = 0; i < attributes; ++i) {
        _nir_load_per_vertex_input_indices input{};
        input.base = i;
        input.dest_type = nir_type_float32;
        input.io_semantics.location = VARYING_SLOT_VAR0 + i;
        input.io_semantics.num_slots = 1;
        nir_def* point = _nir_build_load_per_vertex_input(&b, 4, 32, invocation, nir_imm_int(&b, 0), input);
        _nir_store_per_vertex_output_indices output{};
        output.base = i;
        output.src_type = nir_type_float32;
        output.write_mask = 15;
        output.io_semantics = input.io_semantics;
        _nir_build_store_per_vertex_output(&b, point, invocation, nir_imm_int(&b, 0), output);
    }
    nir_if* leader = nir_push_if(&b, nir_ieq_imm(&b, invocation, 0));
    nir_def* cfg = load(1, nir_imm_int(&b, 0), 4);
    nir_def* logical = nir_load_primitive_id(&b);
    // The factor buffer descriptor begins at the first factor for this
    // instance. The patch index descriptor begins at patchStart * 4.
    nir_def* id = remap ? load(2, nir_imul_imm(&b, logical, 4), 1)
                        : nir_iadd(&b, logical, nir_channel(&b, cfg, 0));
    nir_def* at = nir_imul(&b, logical, nir_channel(&b, cfg, 1));
    nir_def* scale = nir_channel(&b, cfg, 2);
    nir_def* maximum = nir_channel(&b, cfg, 3);
    nir_def* packed = load(0, at, quad ? 3 : 2);
    nir_def* zero = nir_imm_float(&b, 0);
    nir_def* one = nir_imm_float(&b, 1);
    store(VARYING_SLOT_PRIMITIVE_ID, 0, id);
    const unsigned outer = quad ? 4 : 3;
    for (unsigned i = 0; i < (quad ? 6u : 4u); ++i) {
        nir_def* word = nir_channel(&b, packed, i / 2);
        nir_def* raw = (i & 1) ? nir_unpack_half_2x16_split_y(&b, word) : nir_unpack_half_2x16_split_x(&b, word);
        nir_def* value = nir_fmul(&b, raw, scale);
        // Nonpositive or NaN outer edges discard the patch. An inner zero
        // only asks for the smallest interior. Preserve fractional spacing.
        nir_def* levels = nir_fmin(&b, maximum, nir_fmax(&b, one, value));
        if (pow2) {
            // For positive normal floats, rounding the mantissa up without
            // log2 preserves exact powers, even next to a power of two.
            levels = nir_iand_imm(&b, nir_iadd_imm(&b, levels, 0x7fffff), 0x7f800000);
            levels = nir_fmin(&b, maximum, levels);
        }
        if (i < outer) {
            store(VARYING_SLOT_TESS_LEVEL_OUTER, i, nir_bcsel(&b, nir_flt(&b, zero, raw), levels, zero));
        } else {
            store(VARYING_SLOT_TESS_LEVEL_INNER, i - outer, levels);
        }
    }
    nir_pop_if(&b, leader);
    info.io_lowered = true;
    nir_shader_gather_info(t.nir, nir_shader_get_entrypoint(t.nir));
    // Generic NIR counts the explicit PrimitiveID store as patch varying
    // 21. ir3 writes it in the factor record instead (is_tess_levels).
    // There are no user per-patch outputs here. Do not reserve 22 empty
    // vec4s at the start of every patch's control-point record.
    info.patch_outputs_written = 0;
    if (!compileVariant(t, PassOrder::kGraphics, why)) return nullptr;
    auto out = std::make_unique<CompiledHull>();
    KernelHome home{out->kernel, out->words, out->immediates, out->resources, out->name, out->listing};
    if (!fillKernel(t, home, 0, why)) return nullptr;
    auto* cs = ir3_const_state(t.v);
    auto& params = cs->allocs.consts[IR3_CONST_ALLOC_PRIMITIVE_PARAM];
    if (params.size_vec4 < 2 || params.offset_vec4 + 2 > t.v->constlen) {
        refuse(why, "the patch factor addresses would not fit the HS constants");
        return nullptr;
    }
    out->paramsVec4 = params.offset_vec4;
    out->primitiveRegid = ir3_find_sysval_regid(t.v, SYSTEM_VALUE_PRIMITIVE_ID);
    out->relativePatchRegid = ir3_find_sysval_regid(t.v, SYSTEM_VALUE_REL_PATCH_ID_IR3);
    out->headerRegid = ir3_find_sysval_regid(t.v, SYSTEM_VALUE_TCS_HEADER_IR3);
    out->inputMapWords = t.v->input_size;
    if (out->primitiveRegid >= a6xx::kRegidNone || out->relativePatchRegid >= a6xx::kRegidNone ||
        out->headerRegid >= a6xx::kRegidNone) {
        refuse(why, "a hull system value has no register");
        return nullptr;
    }
    out->factorWords = ir3_tess_factor_stride(t.v->key.tessellation) / 4;
    out->controlPoints = points;
    out->outputWords = t.v->output_size;
    auto& map = cs->allocs.consts[IR3_CONST_ALLOC_PRIMITIVE_MAP];
    if (out->outputWords != 4 * points * attributes || !map.size_vec4 ||
        map.size_vec4 < (t.v->input_size + 3) / 4 ||
        map.offset_vec4 + (t.v->input_size + 3) / 4 > t.v->constlen) {
        refuse(why, "patch control-point map truncated");
        return nullptr;
    }
    out->inputMapVec4 = map.offset_vec4;
    out->outputMap.assign(t.v->output_loc, t.v->output_loc + ARRAY_SIZE(t.v->output_loc));
    return out;
}

bool compilerProbe(unsigned mask, unsigned* ir3Flags) {
    if (!ir3Flags || mask > 255 || a6xx::kChipId != 0x06050002u) return false;
    const Probe& mode = probe(mask);
    *ir3Flags = mode.flags;
    return mode.mask == mask && (mask ? mode.ready : !getenv("IR3_SHADER_DEBUG") && theCompiler() && !ir3_shader_debug);
}

std::unique_ptr<CompiledKernel> compileAirOnce(Phases& timer, const void* bitcode, size_t size, std::string* why, const FunctionConstants& constants, bool splitGrid, const XrWrites* xr = nullptr, bool sampleBuffers = true) {
    if (theCompiler() == nullptr) {
        refuse(why, kNoCompiler);
        return nullptr;
    }
    Translation t(&timer);
    t.sampleBuffers &= sampleBuffers;
    if (!translate(bitcode, size, t, why, constants, nullptr, splitGrid)) return nullptr;
    if (t.nir->info.stage != MESA_SHADER_COMPUTE) {
        refuse(why, std::string(t.info.entry_point ? t.info.entry_point : "the function") +
                        " is not a compute kernel; a vertex or fragment function goes through compileStage");
        return nullptr;
    }
    // the textures, images and samplers as the instructions address them, before any lowering touches them
    auto out = std::make_unique<CompiledKernel>();
    uint32_t highestSampler = 0;
    if (!walkTextures(t.nir, out->kernel, &highestSampler, why, t.info)) return nullptr;
    nullTextures(t, out->kernel);
    if (!inlineSamplersOf(t, &out->inlineSamplers, why)) return nullptr;
    if (!compileVariant(t, PassOrder::kCompute, why, xr)) return nullptr;
    KernelHome home{out->kernel, out->words, out->immediates, out->resources, out->name, out->listing};
    if (!fillKernel(t, home, highestSampler, why)) {
        // The final ir3 layout may use more slots than the AIR estimate.
        // Retry only this translation. Never toggle the process-wide trial.
        if (!t.sampleBuffers || !t.v->image_mapping.num_tex) return nullptr;
        if (why) why->clear();
        return compileAirOnce(timer, bitcode, size, why, constants, splitGrid, xr, false);
    }
    out->threadgroupBytes = t.info.threadgroup_bytes;
    out->matrix32 = t.info.matrix32;
    out->hasThreadgroupArg = t.info.has_threadgroup_arg;
    out->threadgroupArgBase = t.info.threadgroup_arg_base;
    out->numThreadgroupArgs = t.info.num_threadgroup_args;
    out->threadgroupBasesUbo = t.info.threadgroup_bases_ubo;
    out->runtimeAddressBindings.assign(t.info.runtime_address_bindings, t.info.runtime_address_bindings + t.info.num_runtime_addresses);
    return out;
}

namespace {
std::unique_ptr<CompiledStage> compileStageOnce(Phases& timer, const void* bitcode, size_t size, std::string* why, const FunctionConstants& constants, uint32_t iboBase,
                                                const KnownBuffer* known, uint32_t fbSamples, CompiledDomain* domain = nullptr, uint32_t fetchFormat = 0, const XrWrites* xr = nullptr, bool sampleBuffers = true);
}  // namespace

// A stage compiled as turnip compiles it, unless that spills: ir3's preamble pass hoists what is uniform into a
// prologue run once a draw, and the registers the prologue holds count against every fiber of the stage.
// CoreAnimation's uber shader (fixed_frag_lph_cpf: uniform branches over 102 samples) came out so at the 48 full
// registers the ISA addresses and still spilled to private memory -- 512 bytes a fiber, 144 reloads; without the
// preamble the same function needs 21 registers and spills nothing. A stage that spills is compiled again without
// it, and that one is taken when it spills less.
// Stages compiled before, kept on disk (ARCTURUS_ENGINE_CACHE=DIR): a CoreAnimation uber shader variant takes up to a
// second to compile, and the window server draws nothing while one does -- 66 of them in a minute of use on the
// phone, every time the process starts. A stage is filed under a hash of what made it (the bitcode, the constants,
// IBO_BASE, the known buffer) and of this build (the layout of Stage is written as it lies in memory); what comes
// back is the CompiledStage as it was, its Kernel's pointers set to its own vectors again.
namespace {
struct CacheWriter {
    std::string out;
    void raw(const void* p, size_t n) { out.append(static_cast<const char*>(p), n); }
    void u32(uint32_t v) { raw(&v, 4); }
    void str(const std::string& v) { u32(uint32_t(v.size())); raw(v.data(), v.size()); }
};
struct CacheReader {
    const uint8_t* p;
    const uint8_t* end;
    bool ok = true;
    bool raw(void* dst, size_t n) {
        if (!ok || size_t(end - p) < n) return ok = false;
        if (n) memcpy(dst, p, n);   // (an empty vector has no address)
        p += n;
        return true;
    }
    uint32_t u32() { uint32_t v = 0; raw(&v, 4); return v; }
    // a count of things that take at least LEAST bytes each in what follows: 0, and the file refused, when what is left
    // cannot hold that many (a count is believed only after this: the file may be anyone's, and a vector resized to
    // four billion words is the process gone)
    uint32_t count(size_t least) {
        const uint32_t n = u32();
        if (!ok || uint64_t(n) * least > uint64_t(end - p)) {
            ok = false;
            return 0;
        }
        return n;
    }
    std::string str() {
        uint32_t n = u32();
        if (!ok || size_t(end - p) < n) { ok = false; return {}; }
        std::string v(reinterpret_cast<const char*>(p), n);
        p += n;
        return v;
    }
};
constexpr uint32_t kFetchMagic = 0x31424648;   // HFB1
constexpr uint32_t kCacheMagic = 0x53434d48;   // "HMCS"
// Before this marker an FS always had an empty name table. The compiler
// build hash changes the generation, and this rejects stale seed contents
// even if an old file has been placed under a current name.
constexpr uint32_t kVaryingNamesMagic = 0x314e4156;   // "VAN1"
constexpr uint32_t kPackedNamesMagic = 0x324e4156;   // "VAN2", packed name table followed by per-name spans
static_assert(sizeof(CompiledStage::VaryingSpan) == 3, "packed cache uses three bytes per field");

bool validVaryingSpans(const CompiledStage& s) {
    if (s.varyingSpans.empty()) return s.varyingNames.size() <= kMaxStageOutputs;
    if (s.varyingSpans.size() != s.varyingNames.size() || s.varyingNames.size() > 4 * kMaxStageOutputs) return false;
    uint8_t used[kMaxStageOutputs] = {};
    for (const auto& span : s.varyingSpans) {
        if (span.slot >= kMaxStageOutputs || !span.width || span.lane + span.width > 4) return false;
        unsigned mask = ((1u << span.width) - 1) << span.lane;
        if (used[span.slot] & mask) return false;
        used[span.slot] |= mask;
    }
    return true;
}
// What the compiler is, for the cache's key: the Makefile's hash of this file, the driver's headers and the Mesa
// archives linked in (ARCTURUS_ENGINE_CACHE_BUILD), so that a stage compiled before stays good across a rebuild of the
// library that changed nothing of the compiler -- with __DATE__ and __TIME__ every rebuild of the plug-in (any file
// of the core recompiles them all) emptied a cache that var_store had kept across boots, and the window server paid
// its 66 to 103 first compiles again. Without the define, the old key: a build is its own.
#ifdef ARCTURUS_ENGINE_CACHE_BUILD
const char* const kCacheBuild = ARCTURUS_ENGINE_CACHE_BUILD;
#else
const char* const kCacheBuild = __DATE__ " " __TIME__;
#endif

// The compiler sources and Mesa archives can be identical for different Adrenos. Mix the target into the
// generation (also used by the fold cache and seed warmup) and both file keys, and check it again on load.
// This build's generation of the cache is the first part of every stage's
// file name. A stage compiled by another build can never be found again (its name mixes that build in), and with no
// sign of it in the name it was never taken away either: /private/var/db/arcturus-engine-cache came to 6750 stages of 18
// builds, 116 MB of the memory /private/var lives in (26.11), where this build's were some 2000. With the generation
// first, stageCachePrune takes the others away.
static uint32_t stageCacheGeneration() {
    static const uint32_t g = [] {
        uint32_t h = 2166136261u;
        auto mix = [&](const void* p, size_t n) {
            for (size_t i = 0; i < n; i++) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 16777619u;
        };
        const uint32_t layout[] = {a6xx::kChipId, uint32_t(sizeof(Stage)), uint32_t(sizeof(Kernel))};
        mix(kCacheBuild, strlen(kCacheBuild));
        mix(layout, sizeof(layout));
        return h | 1u;
    }();
    // Also isolates kernel, fold and read-only seed lookups.
    // All eight normal generations are odd and distinct even with the 8 probe bits.
    static_assert(((kSplitLocalsTag | kApple3Tag | kGpuIcbTag) & 1u) == 0);
    static_assert(kSplitLocalsTag > (255u << 1) && kApple3Tag > (255u << 1) &&
                  (kSplitLocalsTag ^ kApple3Tag) > (255u << 1));
    static_assert(kGpuIcbTag > (255u << 1) && (kGpuIcbTag ^ kSplitLocalsTag) > (255u << 1) &&
                  (kGpuIcbTag ^ kApple3Tag) > (255u << 1) && (kGpuIcbTag ^ kApple3Tag ^ kSplitLocalsTag) > (255u << 1));
    return g ^ (compilerIsamSsboEnabled() ? kIsamTag : 0u) ^ (compilerGpuIcbEnabled() ? kGpuIcbTag : 0u) ^ (splitLocals() ? kSplitLocalsTag : 0u) ^
           (apple3() ? kApple3Tag : 0u) ^ (probe().mask << 1);
}

// The file name of a stage in the cache (no directory), "" when no cache is configured. Archives and read-only
// clients always use the key to remember their own compiles. The disk search order is the user directory
// ARCTURUS_ENGINE_CACHE, and the read-only ones ARCTURUS_ENGINE_CACHE_SEED (':' between them) -- stages compiled on an
// earlier boot and put into the system image, looked in after the writable one and never written.
std::string stageCacheName(const void* bitcode, size_t size, const FunctionConstants& constants, uint32_t iboBase, const KnownBuffer* known,
                           uint32_t fbSamples, uint32_t fetchFormat = 0, bool archive = false) {
    const char* dir = getenv("ARCTURUS_ENGINE_CACHE");
    const char* seed = getenv("ARCTURUS_ENGINE_CACHE_SEED");
    if ((dir == nullptr || dir[0] == 0) && (seed == nullptr || seed[0] == 0) && !cacheReadOnly.load() && !archive) return {};
    uint64_t h[2] = {0xcbf29ce484222325ull, 0x84222325cbf29ce4ull};
    auto mix = [&](const void* p, size_t n) {
        for (size_t i = 0; i < n; i++) {
            const uint8_t b = static_cast<const uint8_t*>(p)[i];
            h[0] = (h[0] ^ b) * 0x100000001b3ull;
            h[1] = (h[1] ^ b) * 0x1000193ull + (h[1] >> 29);
        }
    };
    const uint32_t layout[] = {a6xx::kChipId, uint32_t(sizeof(Stage)), uint32_t(sizeof(Kernel)), iboBase};
    mix(kCacheBuild, strlen(kCacheBuild));
    mix(layout, sizeof(layout));
    mix(bitcode, size);
    // (a multisample target's fetch is another stage; a single-sample one's name is as it always was)
    if (fetchFormat) {
        static const char tag[] = "rt0-premul-over-v1";
        mix(tag, sizeof(tag));
        mix(&fetchFormat, sizeof(fetchFormat));
    }
    if (fbSamples > 1) {
        static const char tag[] = "fbSamples";
        mix(tag, sizeof(tag));
        mix(&fbSamples, sizeof(fbSamples));
    }
    for (const LinkedFunction& l : tLinked) {
        mix(l.name.data(), l.name.size() + 1);
        mix(l.bitcode.data(), l.bitcode.size());
    }
    mixLinkAssignments(mix);
    for (const FunctionConstant& c : constants) {
        mix(&c.index, sizeof(c.index));
        mix(&c.bits, sizeof(c.bits));
        mix(c.more, sizeof(c.more));
    }
    if (known != nullptr) {
        mix(&known->binding, sizeof(known->binding));
        if (known->fold.empty()) {
            mix(known->bytes.data(), known->bytes.size());
        } else {
            // the known bytes alone, and which they are: stages that differ in the others are one stage
            static const char tag[] = "fold";
            mix(tag, sizeof(tag));
            mix(known->fold.data(), known->fold.size());
            for (size_t i = 0; i < known->bytes.size(); i++) {
                const uint8_t b = i < known->fold.size() && known->fold[i] != 0 ? known->bytes[i] : 0;
                mix(&b, 1);
            }
        }
    }
    char name[80];
    snprintf(name, sizeof(name), "/%08x-%016llx%016llx.stage", stageCacheGeneration(), (unsigned long long)h[0], (unsigned long long)h[1]);
    return name;
}

// The user cache path for NAME. The same path is searched in read-only mode.
std::string stageCacheLocalPath(const std::string& name) {
    const char* dir = getenv("ARCTURUS_ENGINE_CACHE");
    if (dir == nullptr || dir[0] == 0 || name.empty()) return {};
    return std::string(dir) + name;
}

// Vertex stages with attributes carry an extra tagged word. With the same filename, an older record
// (including an all-integer stage) must miss, not turn floating inputs into raw integer bit patterns.
static_assert(kMaxVertexAttributes <= 31);
constexpr uint32_t kVertexInputTypes = 1u << 31;

// Both loaders rebind these pointers to their own buffers. Do this on
// the copy destined for disk to preserve the record layout and live shader.
void clearCachePointers(Kernel& k) {
    k.name = k.source = nullptr;
    k.words = k.immediates = nullptr;
}

void stageCacheEncode(CacheWriter& w, const CompiledStage& s) {
    // The standard records stay byte-compatible. An alternate carries the format and the
    // blend action, with a distinct magic so it can never be loaded as an ordinary shader.
    w.u32(s.fetchFormat ? kFetchMagic : kCacheMagic);
    if (s.fetchFormat) { w.u32(s.fetchFormat); w.u32(s.fetchRewrite); }
    w.u32(a6xx::kChipId);
    Stage disk = s.stage;
    disk.pad3[0] = 1;   // CoverPosition v1. sizeof(Stage) also changes the seed and archive generation.
    disk.pad3[1] = !s.inputLanes.empty();
    clearCachePointers(disk.k);
    w.raw(&disk, sizeof(disk));
    w.u32(uint32_t(s.words.size()));
    w.raw(s.words.data(), s.words.size() * 4);
    w.u32(uint32_t(s.immediates.size()));
    w.raw(s.immediates.data(), s.immediates.size() * 4);
    w.u32(uint32_t(s.resources.size()));
    for (const Resource& r : s.resources) {
        w.u32(uint32_t(r.kind));
        w.u32(r.index);
        w.u32(r.sizeBytes);
        const uint8_t flags[8] = {r.read, r.write, r.irWrite, r.textureDim, r.textureArray, r.element, r.nullTexture, r.inlineSampler};
        w.raw(flags, sizeof(flags));
        w.str(r.typeName);
        w.u32(r.argbufSet);
        w.u32(r.argbufOffset);
    }
    w.u32(s.varyingSpans.empty() ? kVaryingNamesMagic : kPackedNamesMagic);
    w.u32(uint32_t(s.varyingNames.size()));
    for (const std::string& v : s.varyingNames) w.str(v);
    if (!s.varyingSpans.empty()) w.raw(s.varyingSpans.data(), s.varyingSpans.size() * sizeof(CompiledStage::VaryingSpan));
    w.u32(uint32_t(s.inlineSamplers.size()));
    for (const auto& is : s.inlineSamplers) {
        w.u32(is.first);
        w.raw(&is.second, sizeof(is.second));
    }
    w.u32(s.iboBase);
    w.u32(s.writesMemory ? 1 : 0);
    w.str(s.name);
    w.str(s.listing);
    if (!s.inputLanes.empty()) {
        static_assert(sizeof(InputLane) == 8);
        w.u32(uint32_t(s.inputLanes.size()));
        w.raw(s.inputLanes.data(), s.inputLanes.size() * sizeof(InputLane));
    }
    if (s.stage.kind == kStageVertex && s.stage.numAttributes) w.u32(kVertexInputTypes | s.floatVertexAttributes);
}

void stageCacheSave(const std::string& path, const CompiledStage& s) {
    CacheWriter w;
    stageCacheEncode(w, s);
    // (a name of this thread's own: two threads may compile the same stage at once, and each renames whole files)
    const std::string tmp = path + "." + std::to_string(std::hash<std::thread::id>()(std::this_thread::get_id())) + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (f == nullptr) return;
    const bool written = fwrite(w.out.data(), 1, w.out.size(), f) == w.out.size();
    fclose(f);
    if (!written || rename(tmp.c_str(), path.c_str()) != 0) remove(tmp.c_str());
}

static bool samplesBuffers(const Kernel& k) {
    for (uint8_t b : k.isamBuffer) if (b) return true;
    return false;
}

static bool cachedBufferSlots(const Kernel& k) {
    for (unsigned i = 0; i < kMaxTextureSlots; ++i) {
        if (!k.isamBuffer[i]) continue;
        if (!compilerIsamSsboEnabled() || i >= k.numTextureSlots || i >= kMaxDrawSamplerSlots ||
            i >= k.numSamp || k.isamBuffer[i] > k.numSsbos || k.isamBuffer[i] > k.numIbos ||
            k.textures[i].kind == kTexSampled) return false;
    }
    return true;
}

// whether a stage read back holds to what compileStage's own fills refuse past (fillKernel, fillStage) and to what
// the draw then indexes by its counts: a file that does not is compiled again, not believed
bool stageWithinLimits(const CompiledStage& c) {
    const Stage& s = c.stage;
    const Kernel& k = s.k;
    const uint64_t bytes = 4ull * c.words.size();
    const bool domain = apple3() && s.kind == kStageTessEval && s.positionRegid != a6xx::kRegidNone &&
                        s.depthRegid == a6xx::kRegidNone && !s.numColorOutputs && !s.numAttributes;
    return (s.kind <= kStageFragment || domain) && s.numInputs <= kMaxStageInputs && s.numOutputs <= kMaxStageOutputs &&
           s.numColorOutputs <= kMaxColorOutputs && s.numSamplerPrefetch <= kMaxSamplerPrefetch && k.numUboRanges <= kMaxUboRanges &&
           cachedBufferSlots(k) && k.numTextureSlots <= kMaxTextureSlots && k.numBufs <= kMaxBufs && 128ull * k.instrlen <= bytes &&
           k.constantDataOffset % 4 == 0 && uint64_t(k.constantDataOffset) + k.constantDataSize <= bytes;
}

std::unique_ptr<CompiledStage> stageCacheDecode(CacheReader r, uint32_t fetchFormat = 0);

// TRUSTED: a read-only seed of the system image's. A file of the writable cache is taken only when it is this user's or
// root's and no one else may write it: the directory is the process's own, but one made by an older build was open to all.
std::unique_ptr<CompiledStage> stageCacheLoad(const std::string& path, bool trusted, uint32_t fetchFormat = 0) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) return nullptr;
    struct stat st;
    if (!trusted && (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode) || (st.st_uid != geteuid() && st.st_uid != 0) ||
                     (st.st_mode & (S_IWGRP | S_IWOTH)) != 0)) {
        fclose(f);
        return nullptr;
    }
    std::string data;
    char chunk[65536];
    for (size_t n; (n = fread(chunk, 1, sizeof(chunk), f)) > 0;) data.append(chunk, n);
    fclose(f);
    const auto* bytes = reinterpret_cast<const uint8_t*>(data.data());
    return stageCacheDecode({bytes, bytes + data.size()}, fetchFormat);
}

std::unique_ptr<CompiledStage> stageCacheDecode(CacheReader r, uint32_t fetchFormat) {
    auto s = std::make_unique<CompiledStage>();
    if (r.u32() != (fetchFormat ? kFetchMagic : kCacheMagic)) return nullptr;
    if (fetchFormat) {
        s->fetchFormat = r.u32();
        s->fetchRewrite = r.u32();
        if (s->fetchFormat != fetchFormat || s->fetchRewrite > 2) return nullptr;
    }
    if (r.u32() != a6xx::kChipId || !r.raw(&s->stage, sizeof(s->stage)) || s->stage.pad3[0] != 1) return nullptr;
    s->stage.pad3[0] = 0;
    s->words.resize(r.count(4));
    r.raw(s->words.data(), s->words.size() * 4);
    s->immediates.resize(r.count(4));
    r.raw(s->immediates.data(), s->immediates.size() * 4);
    s->resources.resize(r.count(4 * 3 + 8 + 4 + 4 * 2));   // (kind, index, size, the flags, the type's name, the set and offset)
    for (Resource& res : s->resources) {
        res.kind = Resource::Kind(r.u32());
        res.index = r.u32();
        res.sizeBytes = r.u32();
        uint8_t flags[8] = {};
        r.raw(flags, sizeof(flags));
        res.read = flags[0], res.write = flags[1], res.irWrite = flags[2], res.textureDim = flags[3];
        res.textureArray = flags[4], res.element = flags[5], res.nullTexture = flags[6], res.inlineSampler = flags[7];
        res.typeName = r.str();
        res.argbufSet = r.u32();
        res.argbufOffset = r.u32();
    }
    const uint32_t magic = r.u32();
    if (magic != kVaryingNamesMagic && magic != kPackedNamesMagic) return nullptr;
    const uint32_t names = r.count(4);
    if (names > (magic == kPackedNamesMagic ? 4u : 1u) * kMaxStageOutputs) return nullptr;
    s->varyingNames.resize(names);
    for (std::string& v : s->varyingNames) v = r.str();
    if (magic == kPackedNamesMagic) {
        if (!names) return nullptr;
        s->varyingSpans.resize(names);
        if (!r.raw(s->varyingSpans.data(), names * sizeof(CompiledStage::VaryingSpan)) || !validVaryingSpans(*s)) return nullptr;
    }
    s->inlineSamplers.resize(r.count(4 + sizeof(Sampler)));
    for (auto& is : s->inlineSamplers) {
        is.first = r.u32();
        r.raw(&is.second, sizeof(is.second));
    }
    s->iboBase = r.u32();
    s->writesMemory = r.u32() != 0;
    s->name = r.str();
    s->listing = r.str();
    if (s->stage.pad3[1]) {
        if (s->stage.pad3[1] != 1 || s->stage.kind != kStageVertex) return nullptr;
        s->stage.pad3[1] = 0;
        const unsigned n = r.count(sizeof(InputLane));
        if (!n || n > 4*kMaxStageOutputs) return nullptr;
        s->inputLanes.resize(n);
        if (!r.raw(s->inputLanes.data(), n*sizeof(InputLane))) return nullptr;
        for (const InputLane& l : s->inputLanes)
            if (l.lane >= 4 || l.attribute >= kMaxVertexAttributes || l.channel >= 4 ||
                l.ubo >= kMaxVertexBuffers || l.scaled > 1 || l.offset % 4) return nullptr;
    }
    if (s->stage.kind == kStageVertex && s->stage.numAttributes) {
        const uint32_t types = r.u32();
        if (!(types & kVertexInputTypes)) return nullptr;
        s->floatVertexAttributes = types & ~kVertexInputTypes;
    }
    if (!r.ok || r.p != r.end) return nullptr;
    s->stage.k.words = s->words.data();
    s->stage.k.numWords = uint32_t(s->words.size());
    s->stage.k.immediates = s->immediates.empty() ? nullptr : s->immediates.data();
    s->stage.k.numImmediates = uint32_t(s->immediates.size());
    s->stage.k.name = s->name.c_str();
    s->stage.k.source = "";
    if (!stageWithinLimits(*s)) return nullptr;
    return s;
}
}  // namespace

std::string stageCacheFileName(const void* bitcode, size_t size, const FunctionConstants& constants, uint32_t iboBase, const KnownBuffer* known,
                               uint32_t fbSamples, uint32_t fetchFormat) {
    return stageCacheName(bitcode, size, constants, iboBase, known, fbSamples, fetchFormat);
}

#include "seed_record.inc"

bool knownBufferControlBytes(const void* bitcode, size_t size, const FunctionConstants& constants, uint32_t binding, size_t length,
                             std::vector<uint8_t>* mask, std::string* why) {
    if (theCompiler() == nullptr) return refuse(why, kNoCompiler);
    // the function's NIR as a specialisation starts from (the kept translation of the module), nothing folded
    KnownBuffer none;
    none.binding = binding;
    none.bytes.assign(length, 0);
    none.fold.assign(length, 0);
    Translation t;
    if (!translate(bitcode, size, t, why, constants, &none)) return false;
    mask->assign(length, 0);
    std::vector<nir_def*> work;
    std::set<nir_def*> seen;
    auto want = [&](nir_src& src) {
        if (seen.insert(src.ssa).second) work.push_back(src.ssa);
    };
    nir_foreach_function_impl(impl, t.nir) {
        nir_foreach_block(block, impl) {
            // what a branch or a loop's exit is decided by
            if (nir_if* branch = nir_block_get_following_if(block)) want(branch->condition);
            // what a memory access's address is computed from (an offset into the buffer itself among them)
            nir_foreach_instr(instr, block) {
                if (instr->type != nir_instr_type_intrinsic) continue;
                nir_intrinsic_instr* in = nir_instr_as_intrinsic(instr);
                switch (in->intrinsic) {
                case nir_intrinsic_load_ubo:
                case nir_intrinsic_load_ssbo:
                    want(in->src[0]);
                    want(in->src[1]);
                    break;
                case nir_intrinsic_store_ssbo:
                    want(in->src[1]);
                    want(in->src[2]);
                    break;
                case nir_intrinsic_load_global:
                case nir_intrinsic_load_scratch:
                    want(in->src[0]);
                    break;
                case nir_intrinsic_store_global:
                case nir_intrinsic_store_scratch:
                    want(in->src[1]);
                    break;
                default:
                    break;
                }
            }
        }
    }
    // back through the arithmetic and the phis to the buffer's reads
    while (!work.empty()) {
        nir_def* def = work.back();
        work.pop_back();
        nir_instr* parent = def->parent_instr;
        if (parent->type == nir_instr_type_alu) {
            nir_alu_instr* alu = nir_instr_as_alu(parent);
            for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; i++) want(alu->src[i].src);
        } else if (parent->type == nir_instr_type_phi) {
            nir_foreach_phi_src(ps, nir_instr_as_phi(parent)) want(ps->src);
        } else if (parent->type == nir_instr_type_intrinsic) {
            nir_intrinsic_instr* in = nir_instr_as_intrinsic(parent);
            if (in->intrinsic != nir_intrinsic_load_ubo || !nir_src_is_const(in->src[0]) || nir_src_as_uint(in->src[0]) != binding) continue;
            if (!nir_src_is_const(in->src[1])) continue;   // (its offset is wanted already: a memory access's address)
            const uint64_t at = nir_src_as_uint(in->src[1]), n = uint64_t(in->def.num_components) * (in->def.bit_size / 8);
            for (uint64_t i = at; i < at + n && i < length; i++) (*mask)[i] = 1;
        }
    }
    seedFold(bitcode, size, constants, binding, length);
    return true;
}

const char* compilerBuild() { return kCacheBuild; }
uint32_t stageCacheGen() { return stageCacheGeneration(); }

// Every stage of the writable cache (ARCTURUS_ENGINE_CACHE) that is not of this build's generation, taken away: those of
// other builds, and those named before the generation was in the name. How many went.
unsigned stageCachePrune() {
    if (probe().mask || cacheReadOnly.load()) return 0;
    const char* dir = getenv("ARCTURUS_ENGINE_CACHE");
    if (dir == nullptr || dir[0] == 0) return 0;
    DIR* d = opendir(dir);
    if (d == nullptr) return 0;
    // Keep all combinations of split-locals, Apple3, GPU ICB and ISAM.
    char keep[16][10];
    const uint32_t generation = stageCacheGeneration();
    for (unsigned i = 0; i < 16; ++i)
        snprintf(keep[i], sizeof(keep[i]), "%08x-", generation ^ (i & 1 ? kSplitLocalsTag : 0u) ^
                 (i & 2 ? kApple3Tag : 0u) ^ (i & 4 ? kGpuIcbTag : 0u) ^ (i & 8 ? kIsamTag : 0u));
    unsigned gone = 0;
    while (struct dirent* e = readdir(d)) {
        const size_t n = strlen(e->d_name);
        const bool isCacheFile = (n >= 6 && strcmp(e->d_name + n - 6, ".stage") == 0) ||
                                 (n >= 7 && strcmp(e->d_name + n - 7, ".kernel") == 0);
        if (!isCacheFile) continue;
        bool current = false;
        for (const auto& prefix : keep) current |= strncmp(e->d_name, prefix, 9) == 0;
        if (current) continue;
        const std::string path = std::string(dir) + "/" + e->d_name;
        if (unlink(path.c_str()) == 0) gone++;
    }
    closedir(d);
    return gone;
}

std::unique_ptr<CompiledStage> cloneStage(const CompiledStage& src) {
    auto s = std::make_unique<CompiledStage>(src);
    s->stage.k.words = s->words.data();
    s->stage.k.numWords = uint32_t(s->words.size());
    s->stage.k.immediates = s->immediates.empty() ? nullptr : s->immediates.data();
    s->stage.k.numImmediates = uint32_t(s->immediates.size());
    s->stage.k.name = s->name.c_str();
    s->stage.k.source = "";
    return s;
}

struct StageMemEntry {
    std::string path;
    off_t size = 0;
    time_t mtimeSec = 0;
    long mtimeNsec = 0;
    std::shared_ptr<const CompiledStage> stage;
};

struct StageMemCache {
    std::mutex mu;
    std::condition_variable cv;
    std::unordered_map<std::string, StageMemEntry> mem;
    std::unordered_set<std::string> inFlight;
};

StageMemCache& stageMemCache() {
    static StageMemCache* c = new StageMemCache();
    return *c;
}

bool statStageFile(const std::string& path, off_t* size, time_t* mtimeSec, long* mtimeNsec) {
    struct stat st;
    if (path.empty() || stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    *size = st.st_size;
    *mtimeSec = st.st_mtime;
#if defined(__APPLE__)
    *mtimeNsec = st.st_mtimespec.tv_nsec;
#else
    *mtimeNsec = st.st_mtim.tv_nsec;
#endif
    return true;
}

std::string stageMemKey(const std::string& dir, const std::string& name) {
    return dir + name;
}

// (TRUSTED as stageCacheLoad's: a file of the writable cache is held to its rule here too -- this user's or root's, no
// one else may write it. The copy kept in memory came from the file when it passed; a chmod since changes neither its
// size nor its time, and stageCacheLoad would refuse it now: compiler_test's
// a_cached_stage_that_does_not_hold_together_is_compiled_again, which the memory copy alone had passing it again)
bool stageFileTrusted(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_uid == geteuid() || st.st_uid == 0) &&
           (st.st_mode & (S_IWGRP | S_IWOTH)) == 0;
}

std::unique_ptr<CompiledStage> lookupStageMem(const std::string& fullPath, bool trusted = true) {
    if (fullPath.empty()) return nullptr;
    off_t sz = 0;
    time_t sec = 0;
    long nsec = 0;
    if (!statStageFile(fullPath, &sz, &sec, &nsec)) return nullptr;
    if (!trusted && !stageFileTrusted(fullPath)) return nullptr;
    std::lock_guard<std::mutex> lk(stageMemCache().mu);
    auto it = stageMemCache().mem.find(fullPath);
    if (it == stageMemCache().mem.end()) return nullptr;
    if (it->second.size == sz && it->second.mtimeSec == sec && it->second.mtimeNsec == nsec && it->second.stage != nullptr) {
        return cloneStage(*it->second.stage);
    }
    stageMemCache().mem.erase(it);
    return nullptr;
}

void storeStageMem(const std::string& fullPath, const std::shared_ptr<const CompiledStage>& stage) {
    if (fullPath.empty() || stage == nullptr) return;
    off_t sz = 0;
    time_t sec = 0;
    long nsec = 0;
    if (!statStageFile(fullPath, &sz, &sec, &nsec)) return;
    StageMemCache& c = stageMemCache();
    std::lock_guard<std::mutex> lk(c.mu);
    if (c.mem.size() >= 1024 && c.mem.find(fullPath) == c.mem.end()) c.mem.clear();
    c.mem[fullPath] = StageMemEntry{fullPath, sz, sec, nsec, stage};
}

// A locally compiled miss has no backing file. Separate those entries from
// path keys with a byte that cannot occur in a filesystem path. A disk hit
// always goes through the existing ownership and file-change checks.
static std::string transientKey(const std::string& name) { return std::string(1, '\0') + name; }

std::unique_ptr<CompiledStage> compileStageCachedInto(const void* bitcode, size_t size, const FunctionConstants& constants, uint32_t iboBase,
                                                      const KnownBuffer* known, uint32_t fbSamples, uint32_t fetchFormat, std::string* hitPath) {
    if (theCompiler() == nullptr) return nullptr;
    const std::string name = stageCacheName(bitcode, size, constants, iboBase, known, fbSamples, fetchFormat);
    if (cacheReadOnly.load() && !name.empty()) {
        StageMemCache& c = stageMemCache();
        std::lock_guard<std::mutex> lk(c.mu);
        auto it = c.mem.find(transientKey(name));
        if (it != c.mem.end()) return cloneStage(*it->second.stage);
    }
    const std::string cached = stageCacheLocalPath(name);
    if (!cached.empty()) {
        if (std::unique_ptr<CompiledStage> s = lookupStageMem(cached, false)) {
            if (hitPath != nullptr) *hitPath = cached;
            return s;
        }
        if (std::unique_ptr<CompiledStage> s = stageCacheLoad(cached, false, fetchFormat)) {
            storeStageMem(cached, std::make_shared<const CompiledStage>(*cloneStage(*s)));
            if (hitPath != nullptr) *hitPath = cached;
            return s;
        }
    }
    if (!name.empty()) {
        const char* seed = getenv("ARCTURUS_ENGINE_CACHE_SEED");
        for (const char* p = seed; p != nullptr && *p != 0;) {
            const char* colon = strchr(p, ':');
            const std::string dir(p, colon != nullptr ? size_t(colon - p) : strlen(p));
            p = colon != nullptr ? colon + 1 : nullptr;
            if (dir.empty()) continue;
            const std::string full = stageMemKey(dir, name);
            if (std::unique_ptr<CompiledStage> s = lookupStageMem(full)) {
                if (hitPath != nullptr) *hitPath = full;
                return s;
            }
            if (std::unique_ptr<CompiledStage> s = stageCacheLoad(full, true, fetchFormat)) {
                storeStageMem(full, std::make_shared<const CompiledStage>(*cloneStage(*s)));
                if (hitPath != nullptr) *hitPath = full;
                return s;
            }
        }
    }
    return nullptr;
}

namespace {
bool packVaryings(Translation& t, CompiledStage& out, std::string* why);

// Include colour and coordinate operands as well as branch conditions.
// knownBufferControlBytes alone would miss loads used only by the result.
// The CP's pushed ranges are padded, sometimes by as much as 48 bytes.
bool sameRanges(const CompiledStage& s, const void* bitcode, size_t size, const FunctionConstants& constants,
                const KnownBuffer* known, SameStage& out) {
    const Kernel& k = s.stage.k;
    uint32_t declared[kMaxVertexBuffers]{}, end[kMaxVertexBuffers]{};
    bool bound[kMaxVertexBuffers]{};
    for (const Resource& r : s.resources) {
        if (r.kind != Resource::kConstantBuffer || r.argbufSet != ~0u || r.index >= kMaxVertexBuffers ||
            r.write || r.irWrite || bound[r.index]) return false;
        bound[r.index] = true;
        declared[r.index] = r.sizeBytes;
    }
    if (s.resources.empty()) return !k.numUbos && !k.numUboRanges;

    Translation t;
    CompiledStage scratch;
    std::string why;
    if (!translate(bitcode, size, t, &why, constants, known) ||
        t.nir->info.stage != (s.stage.kind == kStageVertex ? MESA_SHADER_VERTEX : MESA_SHADER_FRAGMENT) ||
        !packVaryings(t, scratch, &why) || !prepareVariant(t, PassOrder::kGraphics, &why, nullptr)) return false;
    std::vector<SameRange> reads;
    nir_foreach_function_impl(impl, t.nir) {
        nir_foreach_block(block, impl) {
            nir_foreach_instr(ins, block) {
                if (ins->type != nir_instr_type_intrinsic) continue;
                const nir_intrinsic_instr* in = nir_instr_as_intrinsic(ins);
                if (in->intrinsic == nir_intrinsic_load_ubo_vec4 || in->intrinsic == nir_intrinsic_load_global ||
                    in->intrinsic == nir_intrinsic_load_global_constant || in->intrinsic == nir_intrinsic_load_ssbo) return false;
                if (in->intrinsic != nir_intrinsic_load_ubo) continue;
                if (!nir_src_is_const(in->src[0]) || !nir_src_is_const(in->src[1]) || in->def.bit_size % 8) return false;
                const uint64_t b = nir_src_as_uint(in->src[0]), off = nir_src_as_uint(in->src[1]);
                const uint32_t n = in->def.num_components * (in->def.bit_size / 8);
                if (!n || b >= kMaxVertexBuffers || !bound[b] || off > UINT32_MAX - n ||
                    (declared[b] && off + n > declared[b]) || reads.size() >= 1024) return false;
                end[b] = std::max(end[b], uint32_t(off + n));
                reads.push_back({uint32_t(b), uint32_t(off), n});
            }
        }
    }
    // A descriptor or push with no corresponding load means this proof
    // does not account for the executable's accesses.
    if (k.numUbos && reads.empty()) return false;
    for (unsigned i = 0; i < k.numUboRanges; ++i) {
        const unsigned b = k.uboRanges[i].block;
        if (b >= kMaxVertexBuffers || !end[b]) return false;
    }
    for (unsigned b = 0; b < kMaxVertexBuffers; ++b) {
        // constant T* can have no declared length. Never infer one from
        // the arena or CP padding. Use the last statically read byte.
        if (end[b]) out.wide.push_back({b, 0, declared[b] ? declared[b] : end[b]});
    }
    std::sort(reads.begin(), reads.end(), [](const SameRange& a, const SameRange& b) {
        return a.binding != b.binding ? a.binding < b.binding : a.offset < b.offset;
    });
    for (const SameRange& r : reads) {
        if (!out.narrow.empty()) {
            auto& last = out.narrow.back();
            if (last.binding == r.binding && r.offset <= last.offset + last.size) {
                last.size = std::max(last.size, r.offset + r.size - last.offset);
                continue;
            }
        }
        out.narrow.push_back(r);
    }
    return true;
}

// Shared by fresh compiles and all stage-cache hits, including old read-only
// seeds. No disk ABI change. Stable nodes outlive deferred encoders and cache
// trims. Do not hold this lock while entering the compiler.
const SameStage* sameInfo(const CompiledStage& s, const void* bitcode, size_t size, const FunctionConstants& constants,
                          uint32_t iboBase, const KnownBuffer* known, uint32_t fbSamples, uint32_t fetchFormat) {
    const Kernel& k = s.stage.k;
    if (s.stage.kind > kStageFragment || fbSamples != 1 || fetchFormat || s.stage.fbRead || s.writesMemory ||
        k.numSsbos || k.numIbos || k.numSamp || k.numTextureSlots || s.stage.numSamplerPrefetch) return nullptr;
    const std::string key = stageCacheName(bitcode, size, constants, iboBase, known, fbSamples, fetchFormat, true);
    static std::mutex lock;
    static std::unordered_map<std::string, SameStage> entries;
    constexpr size_t limit = 1024;
    {
        std::lock_guard<std::mutex> guard(lock);
        auto it = entries.find(key);
        if (it != entries.end()) return &it->second;
        if (entries.size() >= limit) return nullptr;
    }
    SameStage facts;
    facts.key = key;
    facts.known = sameRanges(s, bitcode, size, constants, known, facts);
    std::lock_guard<std::mutex> guard(lock);
    if (entries.size() >= limit) return nullptr;
    return &entries.emplace(key, std::move(facts)).first->second;
}
}  // namespace

std::unique_ptr<CompiledStage> compileStageCached(const void* bitcode, size_t size, const FunctionConstants& constants, uint32_t iboBase,
                                                 const KnownBuffer* known, uint32_t fbSamples, uint32_t fetchFormat) {
    auto stage = compileStageCachedInto(bitcode, size, constants, iboBase, known, fbSamples, fetchFormat, nullptr);
    if (stage && sameProbe.load(std::memory_order_relaxed))
        stage->same = sameInfo(*stage, bitcode, size, constants, iboBase, known, fbSamples, fetchFormat);
    return stage;
}

std::unique_ptr<CompiledDomain> compilePatchDomain(const void* bitcode, size_t size, const CompiledHull& hull,
                                                   std::string* why, const FunctionConstants& constants, uint32_t iboBase) {
    if (!apple3() || a6xx::kChipId != 0x06050002u || !hasCompiler() || !bitcode || !size) {
        refuse(why, "a patch domain requires AIR and the A650 Apple3 trial");
        return nullptr;
    }
    // Compile uncached. Neither a fragment nor a plain vertex stage carries
    // enough information to bind the HS to DS interface.
    Phases timer;
    auto d = std::make_unique<CompiledDomain>();
    d->stage = compileStageOnce(timer, bitcode, size, why, constants, iboBase, nullptr, 1, d.get());
    if (!d->stage) return nullptr;
    if (d->controlPoints != hull.controlPoints || d->factorWords != hull.factorWords ||
        d->stage->stage.positionRegid == a6xx::kRegidNone || d->inputMapWords > hull.outputMap.size()) {
        refuse(why, "post-tessellation domain does not match the hull");
        return nullptr;
    }
    // Generated HS outputs are dense, with one float4 per control point.
    // VAR0 starts at primitive map index 13. Only send live map words,
    // leaving the fixed-slot holes and trailing vec4 padding at zero.
    const unsigned stride = 4 * d->controlPoints;
    d->inputMap.resize((d->inputMapWords + 3) & ~3u);
    for (unsigned i = 13; i < d->inputMapWords; ++i) {
        const unsigned offset = hull.outputMap[i];
        if (offset != (i - 13) * stride || offset + stride > hull.outputWords) {
            refuse(why, "post-tessellation control point missing from the hull");
            return nullptr;
        }
        d->inputMap[i] = offset;
    }
    return d;
}

std::unique_ptr<CompiledStage> compileStage(const void* bitcode, size_t size, std::string* why, const FunctionConstants& constants, uint32_t iboBase,
                                           const KnownBuffer* known, uint32_t fbSamples, uint32_t fetchFormat) {
    if (theCompiler() == nullptr) {
        refuse(why, kNoCompiler);
        return nullptr;
    }
    // (said as it returns, found or compiled: the boot screen's bar)
    struct LookedUp {
        ~LookedUp() {
            if (stageLookedUp != nullptr) stageLookedUp();
        }
    } lookedUp;
    Phases timer;
    if (std::unique_ptr<CompiledStage> s = compileStageCached(bitcode, size, constants, iboBase, known, fbSamples, fetchFormat)) return timer.result(std::move(s), true);
    const std::string name = stageCacheName(bitcode, size, constants, iboBase, known, fbSamples, fetchFormat);
    const std::string cached = stageCacheLocalPath(name);
    // Deduplicate concurrent compiles of the identical specialization key across pipelines while still respecting
    // disk/seed changes cleanly via cached path validation.
    bool enteredInFlight = false;
    if (!name.empty()) {
        StageMemCache& c = stageMemCache();
        std::unique_lock<std::mutex> lk(c.mu);
        while (c.inFlight.count(name) != 0) {
            c.cv.wait(lk);
            lk.unlock();
            if (std::unique_ptr<CompiledStage> s = compileStageCached(bitcode, size, constants, iboBase, known, fbSamples, fetchFormat)) return timer.result(std::move(s), true);
            lk.lock();
        }
        c.inFlight.insert(name);
        enteredInFlight = true;
    }
    struct InFlightGuard {
        std::string key;
        bool active;
        ~InFlightGuard() {
            if (!active) return;
            StageMemCache& c = stageMemCache();
            {
                std::lock_guard<std::mutex> lk(c.mu);
                c.inFlight.erase(key);
            }
            c.cv.notify_all();
        }
    } guard{name, enteredInFlight};

    auto compiled = [&](bool sampleBuffers, std::string* reason) {
        std::unique_ptr<CompiledStage> with = compileStageOnce(timer, bitcode, size, reason, constants, iboBase, known, fbSamples, nullptr, fetchFormat, nullptr, sampleBuffers);
        if (with == nullptr || with->stage.k.pvtmemSize == 0 || !theCompiler()->has_preamble) return with;
        theCompiler()->has_preamble = false;
        std::string whyNot;
        std::unique_ptr<CompiledStage> without = compileStageOnce(timer, bitcode, size, &whyNot, constants, iboBase, known, fbSamples, nullptr, fetchFormat, nullptr, sampleBuffers);
        theCompiler()->has_preamble = true;
        return without != nullptr && preferWithoutPreamble(with->stage.k, without->stage.k) ? std::move(without) : std::move(with);
    };
    std::unique_ptr<CompiledStage> chosen = compiled(true, why);
    // buffers sampled at the price of private memory are no gain: LDIB, if that spills less
    if (chosen != nullptr && chosen->stage.k.pvtmemSize != 0 && samplesBuffers(chosen->stage.k)) {
        std::string whyNot;
        std::unique_ptr<CompiledStage> plain = compiled(false, &whyNot);
        if (plain != nullptr && plain->stage.k.pvtmemSize < chosen->stage.k.pvtmemSize) chosen = std::move(plain);
    }
    if (chosen && cacheReadOnly.load() && !name.empty()) {
        StageMemCache& c = stageMemCache();
        const std::string key = transientKey(name);
        std::shared_ptr<const CompiledStage> stage = cloneStage(*chosen);
        std::lock_guard<std::mutex> lk(c.mu);
        if (c.mem.size() >= 1024 && c.mem.find(key) == c.mem.end()) c.mem.clear();
        c.mem[key] = StageMemEntry{"", 0, 0, 0, std::move(stage)};
    } else if (chosen && !cached.empty()) {
        stageCacheSave(cached, *chosen);
        if (!fetchFormat) seedRequest(cached, 'S', bitcode, size, constants, iboBase, fbSamples, known, nullptr, false);
        storeStageMem(cached, std::make_shared<const CompiledStage>(*cloneStage(*chosen)));
    }
    if (chosen && sameProbe.load(std::memory_order_relaxed))
        chosen->same = sameInfo(*chosen, bitcode, size, constants, iboBase, known, fbSamples, fetchFormat);
    return timer.result(std::move(chosen), false);
}

namespace {
constexpr uint32_t kKernelCacheMagic = 0x4b434d48;   // "HMCK"
// Keep the common HMCK + chip header. A split-capable kernel carries a per-grid ABI tag
// before the runtime-address count, which was at most eight in older records.
constexpr uint32_t kSplitGridTag = 0x31445247;   // "GRD1"

// Deterministic .kernel cache filename keyed on compiler build, kernel ABI layout, AIR bitcode, constants, and stageIn.
std::string kernelCacheName(const void* bitcode, size_t size, const FunctionConstants& constants, const KernelStageInput* stageIn, bool splitGrid) {
    uint64_t h[2] = {0xcbf29ce484222325ull, 0x84222325cbf29ce4ull};
    auto mix = [&](const void* p, size_t n) {
        for (size_t i = 0; i < n; i++) {
            const uint8_t b = static_cast<const uint8_t*>(p)[i];
            h[0] = (h[0] ^ b) * 0x100000001b3ull;
            h[1] = (h[1] ^ b) * 0x1000193ull + (h[1] >> 29);
        }
    };
    const uint32_t layout[] = {a6xx::kChipId, uint32_t(sizeof(CompiledKernel)), uint32_t(sizeof(Kernel))};
    if (splitGrid) mix(&kSplitGridTag, sizeof(kSplitGridTag));
    mix(kCacheBuild, strlen(kCacheBuild));
    mix(layout, sizeof(layout));
    mix(bitcode, size);
    for (const FunctionConstant& c : constants) {
        mix(&c.index, sizeof(c.index));
        mix(&c.bits, sizeof(c.bits));
        mix(c.more, sizeof(c.more));
    }
    if (stageIn != nullptr) {
        static const char tag[] = "stageIn";
        mix(tag, sizeof(tag));
        mix(&stageIn->indexType, sizeof(stageIn->indexType));
        mix(&stageIn->indexBufferIndex, sizeof(stageIn->indexBufferIndex));
        const uint32_t na = uint32_t(stageIn->attributes.size()), nl = uint32_t(stageIn->layouts.size());
        mix(&na, sizeof(na));
        if (!stageIn->attributes.empty()) mix(stageIn->attributes.data(), stageIn->attributes.size() * sizeof(KernelStageInput::Attribute));
        mix(&nl, sizeof(nl));
        if (!stageIn->layouts.empty()) mix(stageIn->layouts.data(), stageIn->layouts.size() * sizeof(KernelStageInput::Layout));
    }
    char name[80];
    snprintf(name, sizeof(name), "/%08x-%016llx%016llx.kernel", stageCacheGeneration(), (unsigned long long)h[0], (unsigned long long)h[1]);
    return name;
}

// Clone a CompiledKernel and rebind internal Kernel pointers to the clone's vectors.
std::unique_ptr<CompiledKernel> cloneKernel(const CompiledKernel& src) {
    auto k = std::make_unique<CompiledKernel>(src);
    k->kernel.words = k->words.data();
    k->kernel.numWords = uint32_t(k->words.size());
    k->kernel.immediates = k->immediates.empty() ? nullptr : k->immediates.data();
    k->kernel.numImmediates = uint32_t(k->immediates.size());
    k->kernel.name = k->name.c_str();
    k->kernel.source = "";
    return k;
}

// Validate cached kernel bounds before trusting deserialized register/table counts.
bool kernelWithinLimits(const CompiledKernel& c) {
    const Kernel& k = c.kernel;
    const uint64_t bytes = 4ull * c.words.size();
    return k.numUboRanges <= kMaxUboRanges && cachedBufferSlots(k) && k.numTextureSlots <= kMaxTextureSlots && k.numBufs <= kMaxBufs &&
           128ull * k.instrlen <= bytes && k.constantDataOffset % 4 == 0 && uint64_t(k.constantDataOffset) + k.constantDataSize <= bytes;
}

// The kernel record is shared by the standalone file cache and binary archives.
void kernelCacheEncode(CacheWriter& w, const CompiledKernel& k, bool splitGrid) {
    w.u32(kKernelCacheMagic);
    w.u32(a6xx::kChipId);
    Kernel disk = k.kernel;
    clearCachePointers(disk);
    w.raw(&disk, sizeof(disk));
    w.u32(uint32_t(k.words.size()));
    w.raw(k.words.data(), k.words.size() * 4);
    w.u32(uint32_t(k.immediates.size()));
    w.raw(k.immediates.data(), k.immediates.size() * 4);
    w.u32(uint32_t(k.resources.size()));
    for (const Resource& r : k.resources) {
        w.u32(uint32_t(r.kind));
        w.u32(r.index);
        w.u32(r.sizeBytes);
        uint8_t flags[8] = {r.read, r.write, r.irWrite, r.textureDim, r.textureArray, r.element, r.nullTexture, r.inlineSampler};
        // These two bytes on disk are used only by textures. An
        // indexed command handle is always a device-buffer member.
        if (r.icbIndexWidth) {
            flags[3] = r.icbIndexWidth;
            flags[4] = r.icbIndexBinding;
        }
        w.raw(flags, sizeof(flags));
        w.str(r.typeName);
        w.u32(r.argbufSet);
        w.u32(r.argbufOffset);
        if (r.kind == Resource::kDeviceBuffer && r.argbufSet != ~0u && r.typeName == "command_buffer") {
            w.u32(uint32_t(r.icbBindings.size()));
            for (auto& x : r.icbBindings) {
                w.u32(x.stage); w.u32(x.src); w.u32(x.dst);
                w.u32(x.slot); w.u32(x.base); w.u32(x.stride);
            }
        }
    }
    w.u32(uint32_t(k.inlineSamplers.size()));
    for (const auto& is : k.inlineSamplers) {
        w.u32(is.first);
        w.raw(&is.second, sizeof(is.second));
    }
    w.u32(k.threadgroupBytes);
    w.u32(k.hasThreadgroupArg ? 1 : 0);
    w.u32(k.threadgroupArgBase);
    w.u32(k.numThreadgroupArgs);
    w.u32(k.threadgroupBasesUbo);
    if (splitGrid) w.u32(kSplitGridTag);
    w.u32(uint32_t(k.runtimeAddressBindings.size()));
    if (!k.runtimeAddressBindings.empty()) w.raw(k.runtimeAddressBindings.data(), k.runtimeAddressBindings.size() * 4);
    w.str(k.name);
    w.str(k.listing);
    w.u32(k.matrix32 ? 32u : 0u);
}

void kernelCacheSave(const std::string& path, const CompiledKernel& k, bool splitGrid) {
    if (path.empty()) return;
    CacheWriter w;
    kernelCacheEncode(w, k, splitGrid);
    const std::string tmp = path + "." + std::to_string(std::hash<std::thread::id>()(std::this_thread::get_id())) + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (f == nullptr) return;
    const bool written = fwrite(w.out.data(), 1, w.out.size(), f) == w.out.size();
    fclose(f);
    if (!written || rename(tmp.c_str(), path.c_str()) != 0) remove(tmp.c_str());
}

// Deserialize and bounds-check a cached compute kernel from writable cache or read-only seed.
std::unique_ptr<CompiledKernel> kernelCacheDecode(CacheReader r, bool splitGrid);
std::unique_ptr<CompiledKernel> kernelCacheLoad(const std::string& path, bool trusted, bool splitGrid) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) return nullptr;
    struct stat st;
    if (!trusted && (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode) || (st.st_uid != geteuid() && st.st_uid != 0) ||
                     (st.st_mode & (S_IWGRP | S_IWOTH)) != 0)) {
        fclose(f);
        return nullptr;
    }
    std::string data;
    char chunk[65536];
    for (size_t n; (n = fread(chunk, 1, sizeof(chunk), f)) > 0;) data.append(chunk, n);
    fclose(f);
    const auto* bytes = reinterpret_cast<const uint8_t*>(data.data());
    return kernelCacheDecode({bytes, bytes + data.size()}, splitGrid);
}

std::unique_ptr<CompiledKernel> kernelCacheDecode(CacheReader r, bool splitGrid) {
    auto k = std::make_unique<CompiledKernel>();
    if (r.u32() != kKernelCacheMagic || r.u32() != a6xx::kChipId || !r.raw(&k->kernel, sizeof(k->kernel))) return nullptr;
    k->words.resize(r.count(4));
    r.raw(k->words.data(), k->words.size() * 4);
    k->immediates.resize(r.count(4));
    r.raw(k->immediates.data(), k->immediates.size() * 4);
    k->resources.resize(r.count(4 * 3 + 8 + 4 + 4 * 2));
    for (Resource& res : k->resources) {
        res.kind = Resource::Kind(r.u32());
        res.index = r.u32();
        res.sizeBytes = r.u32();
        uint8_t flags[8] = {};
        r.raw(flags, sizeof(flags));
        res.read = flags[0], res.write = flags[1], res.irWrite = flags[2], res.textureDim = flags[3];
        res.textureArray = flags[4], res.element = flags[5], res.nullTexture = flags[6], res.inlineSampler = flags[7];
        res.typeName = r.str();
        res.argbufSet = r.u32();
        res.argbufOffset = r.u32();
        if (res.kind == Resource::kDeviceBuffer && res.argbufSet != ~0u && res.typeName == "command_buffer") {
            if (flags[3] && (flags[3] != 2 && flags[3] != 4)) return nullptr;
            if (flags[4] >= 31 || (!flags[3] && flags[4])) return nullptr;
            res.icbIndexWidth = flags[3];
            res.icbIndexBinding = flags[4];
            res.textureDim = res.textureArray = 0;
            const auto count = r.count(24);
            if (count > 256) return nullptr;
            for (unsigned j = 0; j < count; ++j) {
                IcbBindingSpec x{r.u32(),r.u32(),r.u32(),r.u32(),r.u32(),r.u32()};
                if (x.stage < 1 || x.stage > 3 || x.src >= 31 || x.dst >= 31 ||
                    (x.slot != ~0u && x.slot >= 4096)) return nullptr;
                res.icbBindings.push_back(x);
            }
        }
    }
    k->inlineSamplers.resize(r.count(4 + sizeof(Sampler)));
    for (auto& is : k->inlineSamplers) {
        is.first = r.u32();
        r.raw(&is.second, sizeof(is.second));
    }
    k->threadgroupBytes = r.u32();
    k->hasThreadgroupArg = r.u32() != 0;
    k->threadgroupArgBase = r.u32();
    k->numThreadgroupArgs = r.u32();
    k->threadgroupBasesUbo = r.u32();
    if (splitGrid && r.u32() != kSplitGridTag) return nullptr;
    k->runtimeAddressBindings.resize(r.count(4));
    if (!k->runtimeAddressBindings.empty()) r.raw(k->runtimeAddressBindings.data(), k->runtimeAddressBindings.size() * 4);
    k->name = r.str();
    k->listing = r.str();
    const uint32_t width = r.u32();
    if (width != 0 && width != 32) return nullptr;
    k->matrix32 = width == 32;
    if (!r.ok || r.p != r.end) return nullptr;
    k->kernel.words = k->words.data();
    k->kernel.numWords = uint32_t(k->words.size());
    k->kernel.immediates = k->immediates.empty() ? nullptr : k->immediates.data();
    k->kernel.numImmediates = uint32_t(k->immediates.size());
    k->kernel.name = k->name.c_str();
    k->kernel.source = "";
    if (!kernelWithinLimits(*k)) return nullptr;
    return k;
}

struct KernelMemCache {
    std::mutex mu;
    std::condition_variable cv;
    std::unordered_map<std::string, std::shared_ptr<const CompiledKernel>> mem;
    std::unordered_set<std::string> inFlight;
};

KernelMemCache& kernelMemCache() {
    static KernelMemCache* c = new KernelMemCache();
    return *c;
}

std::unique_ptr<CompiledKernel> lookupKernelCached(const std::string& name, bool splitGrid) {
    if (name.empty()) return nullptr;
    {
        std::lock_guard<std::mutex> lk(kernelMemCache().mu);
        auto it = kernelMemCache().mem.find(name);
        if (it != kernelMemCache().mem.end() && it->second != nullptr) return cloneKernel(*it->second);
    }
    auto store = [&](const std::shared_ptr<const CompiledKernel>& k) {
        KernelMemCache& c = kernelMemCache();
        std::lock_guard<std::mutex> lk(c.mu);
        if (c.mem.size() >= 1024 && c.mem.find(name) == c.mem.end()) c.mem.clear();
        c.mem[name] = k;
    };
    const std::string cached = stageCacheLocalPath(name);
    if (!cached.empty()) {
        if (std::unique_ptr<CompiledKernel> k = kernelCacheLoad(cached, false, splitGrid)) {
            store(std::make_shared<const CompiledKernel>(*cloneKernel(*k)));
            return k;
        }
    }
    const char* seed = getenv("ARCTURUS_ENGINE_CACHE_SEED");
    for (const char* p = seed; p != nullptr && *p != 0;) {
        const char* colon = strchr(p, ':');
        const std::string dir(p, colon != nullptr ? size_t(colon - p) : strlen(p));
        p = colon != nullptr ? colon + 1 : nullptr;
        if (dir.empty()) continue;
        if (std::unique_ptr<CompiledKernel> k = kernelCacheLoad(dir + name, true, splitGrid)) {
            store(std::make_shared<const CompiledKernel>(*cloneKernel(*k)));
            return k;
        }
    }
    return nullptr;
}
}  // namespace

std::string BinaryArchive::kernelKey(const void* bytes, size_t size, const FunctionConstants& constants) {
    return kernelCacheName(bytes, size, constants, tStageIn, true);
}

std::string BinaryArchive::renderKey(const void* v, size_t vn, const FunctionConstants& vc, const void* f, size_t fn,
                                     const FunctionConstants& fc, unsigned format, unsigned samples) {
    // The VS determines the FS buffer base, so a single pair key suffices.
    return stageCacheName(v, vn, vc, 0, nullptr, 1, 0, true) + stageCacheName(f, fn, fc, 0, nullptr, samples, 0, true) +
           "/" + std::to_string(format) + "/" + std::to_string(samples);
}

#include "archive.inc"

void trimCompilerCaches(unsigned& stages, unsigned& kernels) {
    // Free the detached tables after releasing the locks. A worker can still publish
    // the result it is compiling. Its key remains in inFlight until that worker leaves.
    auto& s = stageMemCache();
    auto& k = kernelMemCache();
    decltype(s.mem) oldStages;
    decltype(k.mem) oldKernels;
    {
        std::lock_guard<std::mutex> lock(s.mu);
        oldStages.swap(s.mem);
    }
    {
        std::lock_guard<std::mutex> lock(k.mu);
        oldKernels.swap(k.mem);
    }
    stages = unsigned(oldStages.size());
    kernels = unsigned(oldKernels.size());
}

std::unique_ptr<CompiledKernel> compileAir(const void* bitcode, size_t size, std::string* why, const FunctionConstants& constants, bool splitGrid) {
    if (theCompiler() == nullptr) {
        refuse(why, kNoCompiler);
        return nullptr;
    }
    Phases timer;
    const std::string name = kernelCacheName(bitcode, size, constants, tStageIn, splitGrid);
    if (std::unique_ptr<CompiledKernel> k = lookupKernelCached(name, splitGrid)) return timer.result(std::move(k), true);
    bool enteredInFlight = false;
    {
        KernelMemCache& c = kernelMemCache();
        std::unique_lock<std::mutex> lk(c.mu);
        while (c.inFlight.count(name) != 0) {
            c.cv.wait(lk);
            lk.unlock();
            if (std::unique_ptr<CompiledKernel> k = lookupKernelCached(name, splitGrid)) return timer.result(std::move(k), true);
            lk.lock();
        }
        c.inFlight.insert(name);
        enteredInFlight = true;
    }
    struct InFlightGuard {
        std::string key;
        bool active;
        ~InFlightGuard() {
            if (!active) return;
            KernelMemCache& c = kernelMemCache();
            {
                std::lock_guard<std::mutex> lk(c.mu);
                c.inFlight.erase(key);
            }
            c.cv.notify_all();
        }
    } guard{name, enteredInFlight};

    std::unique_ptr<CompiledKernel> out = compileAirOnce(timer, bitcode, size, why, constants, splitGrid);
    if (out != nullptr && out->kernel.pvtmemSize != 0 && samplesBuffers(out->kernel)) {   // (as a stage's: compileStage)
        std::string whyNot;
        std::unique_ptr<CompiledKernel> plain = compileAirOnce(timer, bitcode, size, &whyNot, constants, splitGrid, nullptr, false);
        if (plain != nullptr && plain->kernel.pvtmemSize < out->kernel.pvtmemSize) out = std::move(plain);
    }
    if (out != nullptr) {
        const std::string cached = stageCacheLocalPath(name);
        if (!cached.empty() && !cacheReadOnly.load()) {
            kernelCacheSave(cached, *out, splitGrid);
            seedRequest(cached, 'K', bitcode, size, constants, 0, 0, nullptr, tStageIn, splitGrid);
        }
        KernelMemCache& c = kernelMemCache();
        std::lock_guard<std::mutex> lk(c.mu);
        if (c.mem.size() >= 1024 && c.mem.find(name) == c.mem.end()) c.mem.clear();
        c.mem[name] = std::make_shared<const CompiledKernel>(*cloneKernel(*out));
    }
    return timer.result(std::move(out), false);
}



namespace {
// AIR gives every generic value a new location, even when it is one scalar. There are only 32 generic
// locations, and position etc. also count against ir3's 32 VS outputs. Compact wide interfaces BEFORE
// lowering IO: location 64 already means a different builtin in ir3. Keep the two stages independent.
bool packVaryings(Translation& t, CompiledStage& out, std::string* why) {
    nir_shader* nir = t.nir;
    const bool vs = nir->info.stage == MESA_SHADER_VERTEX;
    if (!vs && nir->info.stage != MESA_SHADER_FRAGMENT) return true;
    const unsigned n = t.info.num_varyings;
    unsigned& count = vs ? nir->num_outputs : nir->num_inputs;
    if (count <= kMaxStageOutputs && n <= kMaxStageOutputs) return true;
    if (!n || n > 4 * kMaxStageOutputs || count < n)
        return refuse(why, "unsupported varying count");
    const nir_variable_mode mode = vs ? nir_var_shader_out : nir_var_shader_in;
    std::vector<nir_variable*> vars(n);
    unsigned fixed = 0;
    nir_foreach_variable_with_modes(v, nir, mode) {
        if (v->data.location < VARYING_SLOT_VAR0) {
            v->data.driver_location = fixed;
            fixed += v->data.compact ? (glsl_get_length(v->type) + 3) / 4 : 1;
            continue;
        }
        const unsigned i = v->data.location - VARYING_SLOT_VAR0;
        if (i >= n || vars[i] || v->data.location_frac || !glsl_type_is_vector_or_scalar(v->type))
            return refuse(why, "unsupported varying layout");
        vars[i] = v;
    }
    if (fixed + n != count) return refuse(why, "inconsistent varying count");

    // Place vectors first so nearby scalars can fill their tails. Use full linkage names to break ties,
    // independent of the AIR declaration order.
    // Match Mesa's variables_can_merge. The other types keep their own slots.
    std::vector<unsigned> order;
    std::set<std::string> names;
    for (unsigned i = 0; i < n; ++i) {
        const air_varying& a = t.info.varyings[i];
        if (!vars[i] || a.slot != VARYING_SLOT_VAR0 + i || !a.name || !*a.name ||
            !a.components || a.components > 4 || glsl_get_vector_elements(vars[i]->type) != a.components)
            return refuse(why, "a wide varying interface needs named scalars or vectors");
        if (!names.insert(a.name).second) return refuse(why, "duplicate varying in wide interface");
        out.varyingNames.emplace_back(a.name);
        order.push_back(i);
    }
    std::sort(order.begin(), order.end(), [&](unsigned a, unsigned b) {
        const auto& fields = t.info.varyings;
        if (fields[a].components != fields[b].components) return fields[a].components > fields[b].components;
        return out.varyingNames[a] < out.varyingNames[b];
    });
    struct Pack { nir_variable* var; unsigned used; };
    std::vector<Pack> packs;
    out.varyingSpans.resize(n);
    // ir3 appends FS sysvals after the generic inputs (add_sysval_input_compmask). Leave room for
    // the seven IJ choices, frag coord, front face, sample ID/mask, primitive/view ID, shading rate
    // and the point-coordinate input lowerPointCoord can add later.
    constexpr unsigned maxPackedInputs = kMaxStageInputs - kIjCount - 8;
    for (unsigned i : order) {
        nir_variable* v = vars[i];
        const unsigned width = t.info.varyings[i].components;
        unsigned slot = 0;
        for (; slot < packs.size(); ++slot) {
            const Pack& p = packs[slot];
            const auto& d = p.var->data;
            if (p.used + width <= 4 && glsl_get_bit_size(v->type) == 32 &&
                glsl_get_base_type(p.var->type) == glsl_get_base_type(v->type) &&
                d.interpolation == v->data.interpolation && d.centroid == v->data.centroid && d.sample == v->data.sample)
                break;
        }
        if (slot == packs.size()) packs.push_back({v, 0});
        if (fixed + packs.size() > (vs ? kMaxStageOutputs : maxPackedInputs))
            return refuse(why, "varying interface exceeds ir3 slots after packing");
        v->data.location = VARYING_SLOT_VAR0 + slot;
        v->data.driver_location = fixed + slot;
        v->data.location_frac = packs[slot].used;
        out.varyingSpans[i] = {uint8_t(slot), uint8_t(packs[slot].used), uint8_t(width)};
        packs[slot].used += width;
    }
    count = fixed + packs.size();
    nir_lower_io_to_vector(nir, mode);
    // ir3 indexes inputs/outputs by driver location. Never pass overlapping or partial variables on.
    unsigned seen = 0;
    nir_foreach_variable_with_modes(v, nir, mode) {
        if (v->data.location < VARYING_SLOT_VAR0) continue;
        const unsigned slot = v->data.location - VARYING_SLOT_VAR0;
        if (slot >= packs.size() || (seen & (1u << slot)) || v->data.location_frac ||
            v->data.driver_location != fixed + slot || glsl_get_vector_elements(v->type) != packs[slot].used)
            return refuse(why, "could not assemble packed varyings");
        seen |= 1u << slot;
    }
    if (unsigned(__builtin_popcount(seen)) != packs.size()) return refuse(why, "missing packed varying");
    return true;
}

std::unique_ptr<CompiledStage> compileStageOnce(Phases& timer, const void* bitcode, size_t size, std::string* why, const FunctionConstants& constants, uint32_t iboBase,
                                                const KnownBuffer* known, uint32_t fbSamples, CompiledDomain* domain, uint32_t fetchFormat, const XrWrites* xr, bool sampleBuffers) {
    Translation t(&timer);
    t.sampleBuffers &= sampleBuffers;
    if (fetchFormat && (a6xx::kChipId != 0x06050002u || fbSamples != 1 || !tLinked.empty() ||
                        (fetchFormat != uint32_t(PixelFormat::kRGBA8Unorm) && fetchFormat != uint32_t(PixelFormat::kBGRA8Unorm)))) {
        refuse(why, "unsupported framebuffer fetch trial");
        return nullptr;
    }
    t.fetchFormat = fetchFormat;
    t.fbSamples = fbSamples;
    if (!translate(bitcode, size, t, why, constants, known)) return nullptr;
    // the stage is the module's named metadata (air.vertex / air.fragment / air.kernel: air_to_nir.c module_stage)
    const std::string name = t.info.entry_point ? t.info.entry_point : "the function";
    switch (t.nir->info.stage) {
    case MESA_SHADER_VERTEX:
    case MESA_SHADER_FRAGMENT:
    case MESA_SHADER_TESS_EVAL:   // a post-tessellation vertex function (render.hpp: kStageTessEval)
        break;
    case MESA_SHADER_COMPUTE:
    case MESA_SHADER_KERNEL:
        refuse(why, name + " is a kernel: use compileAir");
        return nullptr;
    case MESA_SHADER_NONE:
        refuse(why, name + " is an air.visible function, not a vertex or fragment stage");
        return nullptr;
    default:
        refuse(why, name + " is a " + gl_shader_stage_name(t.nir->info.stage) + " shader: only vertex and fragment stages are compiled here");
        return nullptr;
    }
    auto out = std::make_unique<CompiledStage>();
    if (domain && t.nir->info.stage != MESA_SHADER_TESS_EVAL) {
        refuse(why, "a post-tessellation vertex function is required");
        return nullptr;
    }
    if (!packVaryings(t, *out, why)) return nullptr;
    // read off the NIR before any lowering touches it: the textures the instructions address and the outputs' classes
    uint32_t highestSampler = 0;
    if (!walkTextures(t.nir, out->stage.k, &highestSampler, why, t.info)) return nullptr;
    OutputClasses classes;
    if (!walkOutputClasses(t.nir, classes, why)) return nullptr;
    out->writesMemory = writesMemoryOf(t.nir);
    nullTextures(t, out->stage.k);
    if (!inlineSamplersOf(t, &out->inlineSamplers, why)) return nullptr;
    // a fragment stage's device buffers past the vertex stage's in the one IBO table: every SSBO index the front end
    // emitted plus IBO_BASE, and ir3's count of them (num_ssbos, the table's extent) as far again
    if (iboBase != 0 && (domain || t.nir->info.stage == MESA_SHADER_FRAGMENT) && t.nir->info.num_ssbos != 0) {
        // A patch puts the generated VS and HS first, then the domain,
        // then the FS. Retain the original Metal indices in reflection.
        if (iboBase > kMaxVertexBuffers || t.nir->info.num_ssbos > kMaxVertexBuffers - iboBase) {
            if (domain) {
                refuse(why, "the shared graphics device buffer table exceeds 31 descriptors");
                return nullptr;
            }
            // ir3's map of buffers to texture slots has no room for these either: LDIB for all of them, and a pipeline as before
            if (t.sampleBuffers) return compileStageOnce(timer, bitcode, size, why, constants, iboBase, known, fbSamples, domain, fetchFormat, xr, false);
        }
        nir_shader_intrinsics_pass(t.nir, shiftSsbo, nir_metadata_control_flow, &iboBase);
        t.nir->info.num_ssbos += iboBase;
        out->iboBase = iboBase;
    }
    if (!compileVariant(t, PassOrder::kGraphics, why, xr)) return nullptr;
    out->fetchFormat = t.fetchFormat;
    out->fetchRewrite = t.fetchRewrite;
    KernelHome home{out->stage.k, out->words, out->immediates, out->resources, out->name, out->listing};
    if (!fillKernel(t, home, highestSampler, why)) {
        // The final ir3 layout may use more slots than the AIR estimate.
        // Retry only this translation. Never toggle the process-wide trial.
        if (!t.sampleBuffers || !t.v->image_mapping.num_tex) return nullptr;
        if (why) why->clear();
        return compileStageOnce(timer, bitcode, size, why, constants, iboBase, known, fbSamples, domain, fetchFormat, xr, false);
    }
    if (!fillStage(t, classes, out->stage, why)) return nullptr;
    out->inputLanes = std::move(t.inputLanes);
    // ir3 preserves a slot and register but not the source language type. AIR supplies the destination
    // type of each fetch. Index by Metal location, not by argument order or the dense driver_location.
    if (domain) {
        const auto* v = t.v;
        const auto* cs = ir3_const_state(v);
        const auto& param = cs->allocs.consts[IR3_CONST_ALLOC_PRIMITIVE_PARAM];
        const auto& map = cs->allocs.consts[IR3_CONST_ALLOC_PRIMITIVE_MAP];
        domain->controlPoints = v->tess.tcs_vertices_out;
        domain->factorWords = ir3_tess_factor_stride(v->key.tessellation) / 4;
        domain->outputWords = v->output_size;
        domain->relativePatchRegid = ir3_find_sysval_regid(v, SYSTEM_VALUE_REL_PATCH_ID_IR3);
        domain->primitiveRegid = ir3_find_sysval_regid(v, SYSTEM_VALUE_PRIMITIVE_ID);
        domain->tessX = ir3_find_sysval_regid(v, SYSTEM_VALUE_TESS_COORD);
        domain->tessY = domain->tessX == a6xx::kRegidNone ? a6xx::kRegidNone : domain->tessX + 1;
        domain->inputMapWords = v->input_size;
        const unsigned mapCount = (domain->inputMapWords + 3) / 4;
        // Unused primitive constants can be trimmed from the end of constlen.
        domain->paramsVec4 = param.offset_vec4;
        domain->paramsCount = param.offset_vec4 < v->constlen ?
            std::min(2u, std::min(unsigned(param.size_vec4), unsigned(v->constlen - param.offset_vec4))) : 0;
        if (mapCount) domain->inputMapVec4 = map.offset_vec4;
        if (v->tess.point_mode || v->tess.spacing != TESS_SPACING_EQUAL || !domain->controlPoints ||
            domain->controlPoints > 32 || (domain->tessX != a6xx::kRegidNone && domain->tessY >= a6xx::kRegidNone) ||
            (mapCount && (map.size_vec4 < mapCount || map.offset_vec4 + mapCount > v->constlen ||
                          domain->paramsCount != 2 || domain->relativePatchRegid >= a6xx::kRegidNone))) {
            refuse(why, "invalid domain coordinates or primitive constant allocations");
            return nullptr;
        }
    }
    if (out->stage.kind == kStageVertex && out->stage.numAttributes) {
        for (unsigned i = 0; i < t.info.num_vertex_attributes; ++i) {
            const air_vertex_attribute& a = t.info.vertex_attributes[i];
            if (a.used && a.index < kMaxVertexAttributes && a.base_type == AIR_ATTRIB_FLOAT) {
                out->floatVertexAttributes |= 1u << a.index;
            }
        }
    }
    // the fetch slots lowerFbRead made: sampled 2D floats the draw fills with the targets (2D multisample ones, read a
    // sample at a time, for a multisample target), and a stage that reads its targets (the barrier before its draws keys
    // on fbRead, which ir3 no longer sees: it has no txf_ms_fb left)
    for (uint32_t i = 0; i < kMaxTextureSlots; i++) {
        if (t.fbTargets[i] == 0) continue;
        KernelTexture& kt = out->stage.k.textures[i];
        kt = KernelTexture{};
        kt.kind = kTexSampled;
        kt.dim = t.fbSamples > 1 ? kTexDimMS : kTexDim2D;
        kt.element = kElemFloat;
        kt.read = 1;
        kt.fbTarget = t.fbTargets[i];
        out->stage.k.numTextureSlots = std::max(out->stage.k.numTextureSlots, i + 1);
        out->stage.fbRead = 1;
    }
    // Keep the complete AIR linkage spelling (including generated/user)
    // for each stage's own slots. The two local argument names may differ.
    if (out->varyingSpans.empty() && (out->stage.kind == kStageVertex || out->stage.kind == kStageFragment ||
                                     (out->stage.kind == kStageTessEval && apple3()))) {
        for (unsigned i = 0; i < t.info.num_varyings; i++) {
            const air_varying& var = t.info.varyings[i];
            if (var.slot < VARYING_SLOT_VAR0 || var.slot >= VARYING_SLOT_VAR0 + 32) continue;
            size_t n = var.slot - VARYING_SLOT_VAR0;
            if (out->varyingNames.size() <= n) out->varyingNames.resize(n + 1);
            out->varyingNames[n] = var.name ? var.name : "";
        }
    }
    return out;
}

// A full-screen triangle and an unrolled depth2d_ms.read at each sample. Build the
// two private stages directly so a resolve never needs an app library, a call to
// MTLCompilerService, a CPU mapping or an extra submission. Use the same ir3 path,
// texture table, late-Z export and linker as a client draw.
std::shared_ptr<CompiledStage> depthReductionStage(bool vertex, uint32_t samples, bool maximum, std::string* why,
                                                    const XrWrites* xr = nullptr, bool solid = false) {
    ir3_compiler* compiler = theCompiler();
    if (!compiler) {
        refuse(why, kNoCompiler);
        return nullptr;
    }
    Translation t;
    nir_builder b = nir_builder_init_simple_shader(vertex ? MESA_SHADER_VERTEX : MESA_SHADER_FRAGMENT,
                                                  ir3_get_compiler_options(compiler), "depth_%s_%u",
                                                  vertex ? "triangle" : solid ? "solid" : xr ? "xr_mean" : maximum ? "max" : "min", samples);
    t.mem = t.nir = b.shader;
    nir_variable* result = nir_variable_create(t.nir, nir_var_shader_out, vertex || xr || solid ? glsl_vec4_type() : glsl_float_type(), "result");
    result->data.driver_location = t.nir->num_outputs++;
    if (vertex) {
        // (-1,-1), (3,-1), (-1,3). The interpolated depth is never the answer.
        result->data.location = VARYING_SLOT_POS;
        t.nir->info.outputs_written = VARYING_BIT_POS;
        BITSET_SET(t.nir->info.system_values_read, SYSTEM_VALUE_VERTEX_ID);
        nir_def* id = nir_load_vertex_id(&b);
        nir_def* low = nir_imm_float(&b, -1), *high = nir_imm_float(&b, 3);
        nir_def* x = nir_bcsel(&b, nir_ieq_imm(&b, id, 1), high, low);
        nir_def* y = nir_bcsel(&b, nir_ieq_imm(&b, id, 2), high, low);
        nir_store_var(&b, result, nir_vec4(&b, x, y, nir_imm_float(&b, 0), nir_imm_float(&b, 1)), 0xf);
    } else if (solid) {
        result->data.location = FRAG_RESULT_DATA0;
        t.nir->info.outputs_written = BITFIELD64_BIT(FRAG_RESULT_DATA0);
        t.nir->info.fs.origin_upper_left = true;
        t.nir->info.num_ubos = 1;
        _nir_load_ubo_indices fields{};
        fields.align_mul = 16;
        fields.range = 16;
        nir_def* rgba = _nir_build_load_ubo(&b, 4, 32, nir_imm_int(&b, 0), nir_imm_int(&b, 0), fields);
        nir_store_var(&b, result, rgba, 15);
    } else {
        result->data.location = xr ? FRAG_RESULT_DATA0 : FRAG_RESULT_DEPTH;
        t.nir->info.outputs_written = BITFIELD64_BIT(result->data.location);
        if (!xr) t.nir->info.fs.depth_layout = FRAG_DEPTH_LAYOUT_ANY;
        t.nir->info.fs.origin_upper_left = true;
        BITSET_SET(t.nir->info.system_values_read, SYSTEM_VALUE_FRAG_COORD);
        BITSET_SET(t.nir->info.textures_used, 0);
        nir_def* xy = nir_f2i32(&b, nir_trim_vector(&b, nir_load_frag_coord(&b), 2));
        nir_def* value = nullptr;
        for (unsigned i = 0; i < samples; ++i) {
            nir_tex_instr* tx = nir_tex_instr_create(t.nir, 2);
            tx->op = nir_texop_txf_ms;
            tx->sampler_dim = GLSL_SAMPLER_DIM_MS;
            tx->coord_components = 2;
            tx->dest_type = nir_type_float32;
            tx->src[0] = nir_tex_src_for_ssa(nir_tex_src_coord, xy);
            tx->src[1] = nir_tex_src_for_ssa(nir_tex_src_ms_index, nir_imm_int(&b, i));
            nir_def_init(&tx->instr, &tx->def, 4, 32);
            nir_builder_instr_insert(&b, &tx->instr);
            if (xr) {
                // The MS image contains linear, already rounded samples.
                value = value ? nir_fadd(&b, value, &tx->def) : &tx->def;
            } else {
                nir_def* z = nir_channel(&b, &tx->def, 0);
                value = !value ? z : maximum ? nir_fmax(&b, value, z) : nir_fmin(&b, value, z);
            }
        }
        if (xr) value = nir_fmul_imm(&b, value, 1.f / samples);
        nir_store_var(&b, result, value, xr ? 15 : 1);
    }
    auto out = std::make_shared<CompiledStage>();
    out->writesMemory = false;
    uint32_t highestSampler = 0;
    if (!walkTextures(t.nir, out->stage.k, &highestSampler, why, t.info)) return nullptr;
    if (!compileVariant(t, PassOrder::kGraphics, why, xr)) return nullptr;
    KernelHome home{out->stage.k, out->words, out->immediates, out->resources, out->name, out->listing};
    if (!fillKernel(t, home, highestSampler, why) || !fillStage(t, OutputClasses{}, out->stage, why)) return nullptr;
    return out;
}

// The names still belong to the logical AIR fields. Each VPC entry can copy a run of consecutive VS
// registers to the FS's chosen inloc. Rebuild only the link tables on the program's private copies,
// splitting a run when the FS skipped a name or packed a different set of interpolation modes.
// Do not shift barycentrics or substitute a neighbour for a missing export.
bool linkPackedVaryings(const CompiledStage& vs, const CompiledStage& fs, Stage& v, Stage& f, std::string* why) {
    if (!validVaryingSpans(vs) || !validVaryingSpans(fs)) return refuse(why, "invalid packed varying spans");
    std::set<std::string> inputs;
    for (const auto& name : fs.varyingNames)
        if (!name.empty() && !inputs.insert(name).second) return refuse(why, "duplicate packed fragment varying");
    v.numOutputs = 0;
    for (unsigned i = 0; i < vs.stage.numOutputs; ++i) {
        const StageOutput& o = vs.stage.outputs[i];
        if (o.slot < VARYING_SLOT_VAR0) v.outputs[v.numOutputs++] = o;
    }
    f.numInputs = 0;
    unsigned next = VARYING_SLOT_VAR0;
    for (unsigned i = 0; i < fs.stage.numInputs; ++i) {
        const StageInput& in = fs.stage.inputs[i];
        if (!in.bary || in.slot < VARYING_SLOT_VAR0) {
            if (f.numInputs >= kMaxStageInputs) return refuse(why, "too many packed inputs");
            f.inputs[f.numInputs++] = in;
            continue;
        }
        if (!in.compmask || in.inloc >= f.totalIn) continue;
        if (in.compmask > 15 || (in.compmask & (in.compmask + 1)))
            return refuse(why, "unsupported packed varying mask");
        unsigned last = 0;
        for (unsigned lane = 0; (in.compmask >> lane) != 0; ++lane) {
            const unsigned slot = in.slot - VARYING_SLOT_VAR0;
            unsigned field = slot, component = lane;
            if (!fs.varyingSpans.empty()) {
                for (field = 0; field < fs.varyingSpans.size(); ++field) {
                    const auto& span = fs.varyingSpans[field];
                    if (span.slot != slot || lane < span.lane || lane >= span.lane + span.width) continue;
                    component = lane - span.lane;
                    break;
                }
            }
            if (field >= fs.varyingNames.size() || fs.varyingNames[field].empty())
                return refuse(why, "missing packed fragment varying name");
            const std::string& name = fs.varyingNames[field];
            auto it = std::find(vs.varyingNames.begin(), vs.varyingNames.end(), name);
            if (it == vs.varyingNames.end()) return refuse(why, "the vertex stage does not export fragment varying " + name);
            if (std::find(it + 1, vs.varyingNames.end(), name) != vs.varyingNames.end())
                return refuse(why, "ambiguous vertex varying " + name);
            unsigned source = unsigned(it - vs.varyingNames.begin());
            if (!vs.varyingSpans.empty()) {
                const auto& span = vs.varyingSpans[source];
                if (component >= span.width || (!fs.varyingSpans.empty() && span.width != fs.varyingSpans[field].width))
                    return refuse(why, "fragment and vertex varying widths disagree for " + name);
                source = span.slot;
                component += span.lane;
            }
            const StageOutput* output = nullptr;
            for (unsigned j = 0; j < vs.stage.numOutputs; ++j) {
                const auto& o = vs.stage.outputs[j];
                if (o.slot == VARYING_SLOT_VAR0 + source) output = &o;
            }
            if (!output || output->half || output->regid + component >= a6xx::kRegidNone)
                return refuse(why, "no full-width register for vertex varying " + name);
            if (lane && last + 1 == source * 4 + component && component != 0) {
                auto& run = f.inputs[f.numInputs - 1];
                run.compmask = (run.compmask << 1) | 1;
            } else {
                if (f.numInputs >= kMaxStageInputs || v.numOutputs >= kMaxStageOutputs ||
                    unsigned(in.inloc) + lane >= 128)
                    return refuse(why, "packed varying runs exceed the link tables");
                StageOutput& src = v.outputs[v.numOutputs++];
                StageInput& dst = f.inputs[f.numInputs++];
                src = *output;
                src.regid += component;
                dst = in;
                dst.inloc += lane;
                dst.compmask = 1;
                dst.slot = src.slot = next++;
            }
            last = source * 4 + component;
        }
    }
    return true;
}

// ir3 assigns packed input locations independently of VS export slots.
// Change just the lookup slot in this program's FS copy. The compiled
// stages may be shared by several programs, and render::encode links the
// program tables again when emitting the VPC registers.
bool linkVaryingNames(const CompiledStage& vs, const CompiledStage& fs, Stage& linked, std::string* why) {
    if (vs.varyingNames.empty() || fs.varyingNames.empty()) return true;
    uint8_t owner[kMaxStageOutputs] = {};
    for (uint32_t i = 0; i < linked.numInputs; i++) {
        StageInput& in = linked.inputs[i];
        if (!in.bary || !in.compmask || in.inloc >= linked.totalIn || in.slot < VARYING_SLOT_VAR0) continue;
        const uint32_t index = in.slot - VARYING_SLOT_VAR0;
        if (index >= kMaxStageOutputs) continue;
        uint32_t target = index;
        if (index < fs.varyingNames.size() && !fs.varyingNames[index].empty()) {
            const std::string& name = fs.varyingNames[index];
            bool found = false;
            for (uint32_t j = 0; j < vs.varyingNames.size() && j < kMaxStageOutputs; j++) {
                if (vs.varyingNames[j] != name) continue;
                if (found) return refuse(why, "ambiguous vertex varying " + name);
                target = j;
                found = true;
            }
            // A genuinely unnamed endpoint keeps the legacy slot. Two
            // different names must never silently exchange their data.
            if (!found && index < vs.varyingNames.size() && !vs.varyingNames[index].empty())
                return refuse(why, "the vertex stage does not export fragment varying " + name);
        }
        if (owner[target] && owner[target] != in.slot)
            return refuse(why, "two fragment varyings map to vertex slot " + std::to_string(target));
        owner[target] = in.slot;
        in.slot = uint8_t(VARYING_SLOT_VAR0 + target);
    }
    return true;
}
}  // namespace

// A full viewport, one constant per pass, no client pipeline state.
const Program* smallClearProgram(PixelFormat format) {
    unsigned i;
    switch (format) {
    case PixelFormat::kRGBA8Unorm: i = 0; break;
    case PixelFormat::kBGRA8Unorm: i = 1; break;
    case PixelFormat::kRGBA16Float: i = 2; break;
    default: return nullptr;
    }
    static std::once_flag once[3];
    static std::unique_ptr<CompiledProgram> solid[3];
    std::call_once(once[i], [&] {
        std::string why;
        auto vs = depthReductionStage(true, 1, false, &why);
        auto fs = depthReductionStage(false, 1, false, &why, nullptr, true);
        if (vs && fs) solid[i] = linkProgram(vs, fs, format, &why);
    });
    return solid[i] ? &solid[i]->program : nullptr;
}

// Reuse the depth reducer's triangle and multisample reads. A colour
// resolve averages all lanes in linear float32, then runs xrStore once.
// Keep private programs out of the application's stage and archive keys.
const Program* xrResolveProgram(uint32_t samples, PixelFormat format, std::string* why) {
    const unsigned fmt = unsigned(format);
    if ((samples != 2 && samples != 4) || fmt < 552 || fmt > 555) {
        refuse(why, "XR resolve needs two or four samples of a public XR format");
        return nullptr;
    }
    struct Builtin {
        std::once_flag once;
        std::unique_ptr<CompiledProgram> program;
        std::string error;
    };
    static Builtin builtins[2][4];
    Builtin& entry = builtins[samples == 4][fmt - 552];
    std::call_once(entry.once, [&] {
        auto vs = depthReductionStage(true, samples, false, &entry.error);
        if (!vs) return;
        XrWrites writes;
        writes.mask = 1;
        writes.gamma = fmt & 1;
        writes.alpha = fmt < 554;
        auto fs = depthReductionStage(false, samples, false, &entry.error, &writes);
        if (fs) entry.program = linkProgram(vs, fs, format, &entry.error);
    });
    if (!entry.program) {
        refuse(why, entry.error);
        return nullptr;
    }
    return &entry.program->program;
}

const Program* depthReductionProgram(uint32_t samples, bool maximum, std::string* why) {
    if (samples != 2 && samples != 4) {
        refuse(why, "a depth reduction needs two or four samples");
        return nullptr;
    }
    struct Builtin {
        std::once_flag once;
        std::unique_ptr<CompiledProgram> program;
        std::string error;
    };
    static Builtin builtins[2][2];
    Builtin& entry = builtins[samples == 4][maximum];
    std::call_once(entry.once, [&] {
        auto vs = depthReductionStage(true, samples, maximum, &entry.error);
        if (!vs) return;
        auto fs = depthReductionStage(false, samples, maximum, &entry.error);
        if (!fs) return;
        entry.program = linkProgram(vs, fs, PixelFormat(0), &entry.error);
        if (entry.program) entry.program->program.reducePhysicalDepth = true;
    });
    if (!entry.program) {
        refuse(why, entry.error);
        return nullptr;
    }
    return &entry.program->program;
}

std::unique_ptr<CompiledProgram> linkProgram(std::shared_ptr<CompiledStage> vs, std::shared_ptr<CompiledStage> fs, PixelFormat color0,
                                             std::string* why) {
    if (vs == nullptr || fs == nullptr) {
        refuse(why, "linkProgram needs a vertex and a fragment stage; one is missing");
        return nullptr;
    }
    const Stage& V = vs->stage;
    const Stage& F = fs->stage;
    if (V.kind != kStageVertex) {
        refuse(why, vs->name + " is not a vertex stage");
        return nullptr;
    }
    if (F.kind != kStageFragment) {
        refuse(why, fs->name + " is not a fragment stage");
        return nullptr;
    }
    // --- what the first draw does not serve, refused by name before any link (render.hpp names the list) ---
    // (a VS's [[stage_in]] attributes link: what they are in memory is the vertex descriptor's, judged by the draw)
    (void)V;
    for (const CompiledStage* s : {vs.get(), fs.get()}) {
        const Kernel& k = s->stage.k;
        // pushed constant ranges are served (render.cpp: pushedRanges, the compute rule); a device buffer (the 3D IBO table)
        // and an indexed constant buffer (a UBO descriptor) are not yet
        // device buffers link: the draw loads the 3D IBO table and refuses there what it cannot (two stages disagreeing
        // about an index, nothing bound); images in a draw are refused below with the textures' rule
        // sampled textures are served in both stages (render.cpp: the VS_TEX and FS_TEX groups, the FS's prefetch); an
        // image in either is not yet -- render::encode says the same at the draw
        for (uint32_t i = 0; i < kMaxTextureSlots; i++) {
            if (k.textures[i].kind == kTexImage) {
                refuse(why, stageName(*s) + " stores through texture " + std::to_string(i) + " as an image: images in a draw (the 3D IBO table) are not served");
                return nullptr;
            }
        }
    }
    // [[color(0)]] and up to seven after it, without a gap: the draw's rule (render.cpp), said here at the pipeline's
    // creation; the class of each output past 0 is held to its attachment's format by the draw, which knows the format
    if (F.numColorOutputs > kMaxColorOutputs) {
        refuse(why, stageName(*fs) + " writes " + std::to_string(F.numColorOutputs) + " colour output(s): 8 at most are served (the draw's rule)");
        return nullptr;
    }
    // (a stage writing depth is served: the draw gives its register to the depth test, render.cpp)
    if (F.stencilRefRegid != a6xx::kRegidNone || F.writesStencilref) {
        refuse(why, stageName(*fs) + " writes a stencil reference: no stencil attachment is served");
        return nullptr;
    }
    if (F.sampleMaskRegid != a6xx::kRegidNone || F.writesSmask) {
        refuse(why, stageName(*fs) + " writes a sample mask: no multisampling is served");
        return nullptr;
    }
    // (a stage that runs once a sample is served: one that reads a multisample target, lowerFbRead, and the draw sets
    // PER_SAMP_MODE for it, render.cpp)
    // (a dual-source stage is served: the draw takes its second colour as the blend's second source, render.cpp)
    if (F.readsPrimid) {
        refuse(why, stageName(*fs) + " reads the primitive id: not served");
        return nullptr;
    }
    // --- the colour output's class against the target's format: a float4 into a Unorm/Float format, an integer vector
    // into a Uint one; the hardware converts the FS's raw register as the format says, so a mismatch is garbage, not an
    // error, on the phone
    // Pixel format 0 (Invalid) is a pipeline with no colour attachment 0 -- a depth-only one, or one whose first
    // target is a later index: [[color(0)]], if written, goes nowhere (render.cpp's fsDrawn), so there is no class to match.
    const FormatInfo* format = formatInfo(color0);
    if (format == nullptr && uint32_t(color0) != 0) {
        refuse(why, "pixel format " + std::to_string(uint32_t(color0)) + " is not served");
        return nullptr;
    }
    uint8_t fsClass = kElemFloat;
    for (uint32_t i = 0; i < F.numOutputs; i++) {
        if (F.outputs[i].slot == FRAG_RESULT_DATA0) fsClass = F.outputs[i].pad;
    }
    const uint8_t formatClass = format == nullptr || format->element == kElemFloat ? kElemFloat : kElemUint;
    if (format != nullptr && fsClass != formatClass) {
        refuse(why, stageName(*fs) + " returns " + (fsClass == kElemFloat ? "floats" : "integers") + " into " + format->name + ", which holds " +
                        className(formatClass));
        return nullptr;
    }
    // --- the pipeline's constant budget: ir3_compiler.c:185 max_const_pipeline = 512 vec4 for gen 6 (ir3_trim_constlen
    // in tu_pipeline.cc:2207 trims when the stages' sum exceeds it; here the sum is refused instead of trimmed)
    constexpr uint32_t kMaxConstPipeline = 512;
    if (V.k.constlen + F.k.constlen > kMaxConstPipeline) {
        refuse(why, "the two stages need " + std::to_string(V.k.constlen + F.k.constlen) + " vec4 of constants together (" + std::to_string(V.k.constlen) +
                        " + " + std::to_string(F.k.constlen) + "): the pipeline has " + std::to_string(kMaxConstPipeline) + " (ir3_compiler.c max_const_pipeline)");
        return nullptr;
    }
    // --- the link, ours, then held to Mesa's own ir3_link_shaders over the same two tables ---
    auto out = std::make_unique<CompiledProgram>();
    out->program.vs = V;
    out->program.fs = F;
    out->program.sameVs = vs->same;
    out->program.sameFs = fs->same;
    if (vs->same && fs->same) {
        static std::atomic<uint64_t> next{1};
        out->program.samePipeline = next.fetch_add(1,std::memory_order_relaxed);
    }
    if (!vs->varyingSpans.empty() || !fs->varyingSpans.empty()) {
        if (!linkPackedVaryings(*vs, *fs, out->program.vs, out->program.fs, why)) return nullptr;
    } else {
        if (!linkVaryingNames(*vs, *fs, out->program.fs, why)) return nullptr;
        // The FS copy now has VS slots. Packed links can split one input
        // across exports and must stay unknown until their lanes are remapped.
        if (!vs->inputLanes.empty()) out->program.inputLanes = &vs->inputLanes;
    }
    if (!render::link(out->program.vs, out->program.fs, &out->program.link, why)) return nullptr;
    {
        // ir3_link_shaders (ir3_shader.h:1311-1361) reads inputs[], inputs_count, outputs[], outputs_count and total_in,
        // which the Stage copied from the real variants verbatim (fillStage; compiler_test holds the copies to the
        // fixture writer's). The variants themselves are not kept past compileStage (CompiledStage has no field for
        // them), so two variants are rebuilt from the Stages for the cross-check, as turnip calls it (tu_pipeline.cc:
        // 889: pack_vs_out true) followed by the position appended at max_loc (:931-942). A disagreement is a bug in
        // src/link.cpp's port and is refused by the field that differs.
        auto fill = [](const Stage& s, ir3_shader_variant& v) {
            v.type = s.kind == kStageVertex ? MESA_SHADER_VERTEX : MESA_SHADER_FRAGMENT;
            v.inputs_count = s.numInputs;
            for (uint32_t i = 0; i < s.numInputs; i++) {
                v.inputs[i].slot = s.inputs[i].slot;
                v.inputs[i].regid = s.inputs[i].regid;
                v.inputs[i].compmask = s.inputs[i].compmask;
                v.inputs[i].inloc = s.inputs[i].inloc;
                v.inputs[i].sysval = s.inputs[i].sysval;
                v.inputs[i].bary = s.inputs[i].bary;
                v.inputs[i].flat = s.inputs[i].flat;
                v.inputs[i].half = s.inputs[i].half;
            }
            v.outputs_count = s.numOutputs;
            for (uint32_t i = 0; i < s.numOutputs; i++) {
                v.outputs[i].slot = s.outputs[i].slot;
                v.outputs[i].regid = s.outputs[i].regid;
                v.outputs[i].half = s.outputs[i].half;
            }
            v.total_in = s.totalIn;
        };
        static_assert(sizeof(ir3_shader_variant) < 65536, "two variants fit on the stack");
        ir3_shader_variant mv{}, mf{};
        fill(out->program.vs, mv);
        fill(out->program.fs, mf);
        ir3_shader_linkage ml{};
        ir3_link_shaders(&ml, &mv, &mf, true);
        // the varmask as fd6 takes it, before the position (fd6_program.cc:654-658; src/link.cpp says why)
        uint32_t varmask[4] = {ml.varmask[0], ml.varmask[1], ml.varmask[2], ml.varmask[3]};
        uint32_t positionLoc = ml.max_loc;
        ir3_link_add(&ml, VARYING_SLOT_POS, uint8_t(V.positionRegid), 0xf, uint8_t(ml.max_loc));
        // and the point size after it, which turnip adds itself (tu6_emit_vpc, tu_pipeline.cc:944-947), not ir3_link_shaders
        if (V.pointSizeRegid != a6xx::kRegidNone) {
            ir3_link_add(&ml, VARYING_SLOT_PSIZ, uint8_t(V.pointSizeRegid), 0x1, uint8_t(ml.max_loc));
        }
        // The rasterizer consumes these even with no matching FS input (tu6_emit_vpc).
        for (unsigned group = 0; group < 2; ++group) {
            const uint8_t mask = (V.clipMask >> (group * 4)) & 0xf;
            if (!mask) continue;
            const auto slot = gl_varying_slot(VARYING_SLOT_CLIP_DIST0 + group);
            ir3_link_add(&ml, slot, ir3_find_output_regid(&mv, slot), mask, ml.max_loc);
        }
        const Linkage& l = out->program.link;
        std::string differs;
        if (ml.cnt != l.cnt) differs = "cnt " + std::to_string(l.cnt) + " vs Mesa's " + std::to_string(ml.cnt);
        else if (ml.max_loc != l.maxLoc) differs = "maxLoc " + std::to_string(l.maxLoc) + " vs Mesa's " + std::to_string(ml.max_loc);
        else if (positionLoc != l.positionLoc) differs = "positionLoc " + std::to_string(l.positionLoc) + " vs Mesa's " + std::to_string(positionLoc);
        for (uint32_t i = 0; differs.empty() && i < 4; i++) {
            if (varmask[i] != l.varmask[i]) differs = "varmask[" + std::to_string(i) + "]";
        }
        for (uint32_t i = 0; differs.empty() && i < l.cnt; i++) {
            if (ml.var[i].slot != l.var[i].slot || ml.var[i].regid != l.var[i].regid || ml.var[i].compmask != l.var[i].compmask ||
                ml.var[i].loc != l.var[i].loc) {
                differs = "var[" + std::to_string(i) + "]";
            }
        }
        if (!differs.empty()) {
            refuse(why, "render::link disagrees with ir3_link_shaders on " + differs + " for " + vs->name + "+" + fs->name);
            return nullptr;
        }
    }
    out->vs = vs;
    out->fs = fs;
    out->name = vs->name + "+" + fs->name;
    out->program.fsIboBase = fs->iboBase;
    out->program.vertexDescriptor.floatInputs = vs->floatVertexAttributes;
    out->program.ssboWrites = uint8_t((vs->writesMemory ? 1 : 0) | (fs->writesMemory ? 2 : 0));
    out->program.name = out->name.c_str();
    return out;
}

bool functionReflection(const void* bitcode, size_t size, std::string* text, std::string* why) {
    void* mem = ralloc_context(nullptr);
    const char* out = nullptr;
    const char* error = nullptr;
    const int n = air_module_reflection(mem, bitcode, size, &out, &error);
    if (n < 0) {
        ralloc_free(mem);
        return refuse(why, std::string("the front end could not read the function's arguments: ") + (error ? error : "no reason given"));
    }
    *text = out ? out : "";
    ralloc_free(mem);
    return true;
}

bool argumentBufferLayout(const void* bitcode, size_t size, uint32_t set, std::vector<std::pair<uint32_t, uint32_t>>* members, std::string* why) {
    // (Resident Evil 4 asks for encoders on one thread while it compiles on others: with one compiler for the process and
    // no lock around this, the same function's layout came back with 23 members, then 12, its set numbers garbage, and
    // the encoders built from it wrote nothing; each thread has its own compiler now)
    // the interface alone: a body the front end cannot translate yet does not keep a set's layout from being known
    Translation t;
    t.mem = ralloc_context(nullptr);
    air_to_nir_options options{};
    options.gpu_icb = compilerGpuIcbEnabled();
    options.interface_only = true;
    options.apple3 = apple3();
    const char* error = nullptr;
    t.nir = air_to_nir(t.mem, bitcode, size, nullptr, &options, ir3_get_compiler_options(theCompiler()), &t.info, &error);
    if (t.nir == nullptr) return refuse(why, std::string("the front end refused its interface: ") + (error ? error : "no reason given"));
    members->clear();
    for (unsigned i = 0; i < t.info.num_resources; i++) {
        const air_resource& r = t.info.resources[i];
        if (r.argbuf_set == set && !r.argbuf_whole) members->emplace_back(r.argbuf_id, r.argbuf_offset);
    }
    if (members->empty()) {
        // which sets it has, to tell an index asked wrong from a set the metadata does not describe
        std::string sets;
        for (unsigned i = 0; i < t.info.num_resources; i++) {
            const unsigned at = t.info.resources[i].argbuf_set;
            if (at != ~0u && sets.find("[" + std::to_string(at) + "]") == std::string::npos) sets += "[" + std::to_string(at) + "]";
        }
        return refuse(why, std::string(t.name()) + " has no argument buffer at buffer index " + std::to_string(set) + " (its sets: " +
                               (sets.empty() ? "none" : sets) + "; " + std::to_string(t.info.num_resources) + " resources read)");
    }
    std::sort(members->begin(), members->end());
    return true;
}

std::unique_ptr<CompiledStage> compileXrFragment(const void* bc, size_t size, const FunctionConstants& constants,
                                                  uint32_t iboBase, const XrWrites& writes, std::string* why) {
    Phases timer;
    if (writes.samples != 1 && writes.samples != 2 && writes.samples != 4) {
        refuse(why, "XR writes require one, two or four samples");
        return nullptr;
    }
    return compileStageOnce(timer, bc, size, why, constants, iboBase, nullptr, writes.samples, nullptr, 0, &writes);
}

std::unique_ptr<CompiledKernel> compileXrKernel(const void* bc, size_t size, const FunctionConstants& constants,
                                                 const XrWrites& writes, std::string* why) {
    Phases timer;
    return compileAirOnce(timer, bc, size, why, constants, true, &writes);
}

#endif

bool bindArgumentBuffers(const std::vector<Resource>& resources, Bindings* b, std::vector<std::shared_ptr<const void>>* kept, std::string* why) {
    bool hasArgbuf = false;
    for (const Resource& r : resources) {
        if (r.argbufSet != ~0u) {
            hasArgbuf = true;
            break;
        }
    }
    if (!hasArgbuf) return true;
    // the sets as the caller bound them: a member's allocated index may be a set's own Metal index (the front end
    // allocates above the direct arguments, and a set is not one), so a member bound there must not change where the
    // next member's set is read from
    const std::vector<Binding> sets = b->buffers;
    for (const Resource& r : resources) {
        if (r.argbufSet == ~0u) continue;
        // a member names nothing until its word does: the slot is emptied first, so that a set bound at the same index
        // is not what a member left unset reads
        switch (r.kind) {
        case Resource::kConstantBuffer:
        case Resource::kDeviceBuffer:
            if (r.index < b->buffers.size()) b->buffers[r.index] = Binding{};
            break;
        case Resource::kTexture:
        case Resource::kImage:
            if (r.index < b->textures.size()) b->textures[r.index] = nullptr;
            break;
        case Resource::kSampler:
            if (r.index < b->samplers.size()) b->samplers[r.index] = nullptr;
            break;
        default:
            break;
        }
        if (r.argbufSet >= sets.size() || sets[r.argbufSet].buffer == nullptr) {
            *why = "argument buffer " + std::to_string(r.argbufSet) + " (" + r.typeName + "'s set) is not bound";
            return false;
        }
        const Binding& set = sets[r.argbufSet];
        // the set itself, for the numbers in it: bound where the set is, the shader reading its members' offsets
        if (r.argbufOffset == kArgbufWhole) {
            if (b->buffers.size() <= r.index) b->buffers.resize(r.index + 1);
            b->buffers[r.index] = set;
            continue;
        }
        // (the subtract form, so neither set.offset -- the app's setBuffer:offset: -- nor the member's own offset can wrap
        // the sum past the buffer and pass; the bytes bound from set.offset on, 0 when set.offset is itself past the end)
        const uint64_t bound = set.offset <= set.buffer->length() ? set.buffer->length() - set.offset : 0;
        if (set.buffer->contents() == nullptr || set.offset > set.buffer->length() || r.argbufOffset > bound || 8 > bound - r.argbufOffset) {
            *why = "argument buffer " + std::to_string(r.argbufSet) + ": its member at byte " + std::to_string(r.argbufOffset) + " lies past the " +
                   std::to_string(bound) + " bytes bound";
            return false;
        }
        uint64_t word = 0;
        memcpy(&word, static_cast<const uint8_t*>(set.buffer->contents()) + set.offset + r.argbufOffset, 8);
        const bool command = compilerGpuIcbEnabled() && r.kind == Resource::kDeviceBuffer && r.typeName == "command_buffer";
        if (word == 0 && !command) continue;
        switch (r.kind) {
        case Resource::kConstantBuffer:
        case Resource::kDeviceBuffer: {
            uint64_t offset = 0;
            std::shared_ptr<Buffer> buffer = bufferAt(word, &offset);
            if (command) {
                if (!buffer || !buffer->contents() || (offset & 3) || offset > buffer->length() || buffer->length() - offset < 16) {
                    *why = "missing or unaligned indirect command header";
                    return false;
                }
                uint32_t header[2];
                memcpy(header, static_cast<const uint8_t*>(buffer->contents()) + offset, sizeof(header));
                if (!header[0] || header[0] > 4096 || (header[1] != 1 && header[1] != 2 && header[1] != 32) ||
                    64u * header[0] > buffer->length() - offset - 16) {
                    *why = "invalid indirect command capacity or type";
                    return false;
                }
                if (!r.icbBindings.empty() && (offset || !buffer->bindSlots(r.icbBindings,sets))) {
                    *why = "GPU ICB needs stable direct per-slot buffers with valid offsets";
                    return false;
                }
                if (r.icbIndexWidth && (header[1] != 2 || offset || r.icbIndexBinding >= sets.size() ||
                    !buffer->bindIndexStream(sets[r.icbIndexBinding], r.icbIndexWidth))) {
                    *why = "indexed ICB needs one direct, aligned and persistent index stream";
                    return false;
                }
            }
            if (buffer == nullptr) continue;
            if (b->buffers.size() <= r.index) b->buffers.resize(r.index + 1);
            b->buffers[r.index] = Binding{buffer.get(), offset};
            kept->push_back(buffer);
            break;
        }
        case Resource::kTexture:
        case Resource::kImage: {
            std::shared_ptr<Texture> t = Texture::byResourceId(word);
            if (t == nullptr) continue;
            if (b->textures.size() <= r.index) b->textures.resize(r.index + 1, nullptr);
            b->textures[r.index] = t.get();
            kept->push_back(t);
            break;
        }
        case Resource::kSampler: {
            const Sampler* s = samplerById(word);
            if (s == nullptr) continue;
            if (b->samplers.size() <= r.index) b->samplers.resize(r.index + 1, nullptr);
            b->samplers[r.index] = s;
            break;
        }
        default:
            break;
        }
    }
    return true;
}

bool preferWithoutPreamble(const Kernel& with, const Kernel& without) {
    return without.pvtmemSize < with.pvtmemSize || (without.pvtmemSize == with.pvtmemSize && without.maxReg < with.maxReg);
}

}  // namespace arcturus::engine
