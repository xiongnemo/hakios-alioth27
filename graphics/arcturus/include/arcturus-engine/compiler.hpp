// The shader compiler inside the driver: AIR (the bitcode of one Metal function) to NIR by hakios's front end, NIR to
// ir3 by Mesa's compiler, for this chip, in this process. It is what turns a function of a .metallib into a Kernel the
// dispatch can run, on the host for the tests and on the phone for the image's own libraries, so that nothing of
// Apple's has to leave the phone to be compiled.
//
// It is the same road tools/mesa/ir3-dump.patch gives Mesa's ir3_compiler, step for step (load_air, the three lowering
// passes the consumer owes, ir3_finalize_nir, the hand-built variant, ir3_compile_shader_nir, ir3_shader_assemble, the
// fields as the fixture writes them), so that a kernel compiled here is the fixture compiled there, byte for byte: the
// test says so for fill_id.ll against tests/fixtures/fill_id_air.hpp.
//
// A build without Mesa's libraries (make test with no MESA_BUILD) has this as a refusal by name, nothing else.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "arcturus-engine/kernel.hpp"
#include "arcturus-engine/render.hpp"
#include "arcturus-engine/texture.hpp"

namespace arcturus::engine {

// what a kernel binds, as the front end read it off the function's metadata: the runtime's half of the match
struct Resource {
    enum Kind { kConstantBuffer, kDeviceBuffer, kThreadgroupBuffer, kTexture, kImage, kSampler } kind;
    uint32_t index;         // Metal's [[buffer(n)]], [[texture(n)]], [[sampler(n)]]
    uint32_t sizeBytes;     // air.buffer_size when the metadata gives one (a `constant T&`), else 0
    bool read, write;       // Apple's declaration (air.read, air.write, air.read_write)
    bool irWrite;           // whether the translated code stores through it, which is a different fact
    // textures, images and samplers (the other kinds leave these at their zeros): the shape the kernel's instructions
    // address the index with, as Kernel::textures[index] carries it, and what Apple declared it as (air.arg_type_name,
    // e.g. "texture2d<half, write>": the declaration is the one to judge a bound format by, the instructions' type is
    // the transport -- a half image is stored with a 16-bit stib into whatever format is bound)
    uint8_t textureDim;     // KernelTextureDim
    uint8_t textureArray;   // 1 for the array forms
    uint8_t element;        // KernelElement
    bool nullTexture;       // the front end's reserved slot for air.get_null_texture_*: the draw or the dispatch binds the queue's
    bool inlineSampler;     // a constexpr sampler (air_resource.inline_sampler): its state below, bound by the runtime at INDEX
    std::string typeName;   // air.arg_type_name as declared
    // a member of an argument buffer (air_resource.argbuf_*): the set's own Metal [[buffer(n)]] and the member's byte
    // offset in it; INDEX is then the binding the front end allocated it, not a Metal index. ~0u: not a member
    uint8_t icbIndexWidth = 0, icbIndexBinding = 0; // command_buffer member with a direct device stream
    std::vector<IcbBindingSpec> icbBindings = {};
    uint32_t argbufSet = ~0u;
    uint32_t argbufOffset = 0;   // kArgbufWhole: the set ITSELF, bound from its first byte (air_resource.argbuf_whole)
};
// the set's own bytes as a constant buffer, for the numbers constantDataAtIndex: writes into it beside the descriptors
// (an offset no member has: a set is a few hundred bytes, never 4 GiB)
constexpr uint32_t kArgbufWhole = ~0u;

// Argument buffers: every member among RESOURCES bound into B from what its set holds -- the eight bytes at the
// member's offset in the buffer bound at the set's Metal index, which MTLArgumentEncoder (or the application itself)
// wrote: a buffer's GPU address (bufferAt), a texture's or a sampler's resource id. Each lands at the member's own
// index; KEPT gets what must live until the GPU is done. The words are read now, on the processor: a set the GPU
// writes before this work runs is not seen. A zero word, or one naming nothing alive, leaves the slot empty -- the
// draw or dispatch then refuses it if the shader reads it. False with *why: a set not bound, or shorter than a member.
bool bindArgumentBuffers(const std::vector<Resource>& resources, Bindings* b, std::vector<std::shared_ptr<const void>>* kept, std::string* why);

// What MTLFunction's -newArgumentEncoderWithBufferIndex: lays out for the argument buffer at Metal [[buffer(SET)]] of
// the function in BITCODE: every member the set declares, used by the function or not, as (its [[id(n)]], its byte
// offset in the set), in id order. Metal's own answer comes from the reflection Apple's compiler writes, which no
// function here has; the front end reads the same members off the metadata (one air_resource each, whatever reads
// them), and only the front end runs. False with *why: the front end refused the function, or it has no set there.
bool argumentBufferLayout(const void* bitcode, size_t size, uint32_t set, std::vector<std::pair<uint32_t, uint32_t>>* members, std::string* why);
// the function's arguments as Metal's pipeline reflection lists them (air_module_reflection's lines)
bool functionReflection(const void* bitcode, size_t size, std::string* text, std::string* why);

// a kernel compiled here, owning what its Kernel points into
struct CompiledKernel {
    Kernel kernel{};
    std::vector<uint32_t> words;
    std::vector<uint32_t> immediates;
    std::vector<Resource> resources;
    // the constexpr samplers the function declares itself, made from the front end's decoded state at compile time:
    // the dispatch or draw puts each at its index (after the API's own samplers, where the front end placed it)
    std::vector<std::pair<uint32_t, Sampler>> inlineSamplers;
    std::string name;       // the entry point's
    std::string listing;    // ir3's disassembly, for the record and for the eye
    uint32_t threadgroupBytes = 0;   // static threadgroup memory the kernel declares
    // a [[threadgroup(0)]] argument the encoder sizes: it starts threadgroupArgBase bytes in, past the static arrays
    bool hasThreadgroupArg = false;
    bool matrix32 = false;   // a matrix kernel maps each 32 lanes of the wave to one logical group
    uint32_t threadgroupArgBase = 0;
    // [[threadgroup(n)]] for n below numThreadgroupArgs, end to end from threadgroupArgBase in index order, each
    // 16-aligned; the second and later read their bases from constant buffer threadgroupBasesUbo - 1 (0: none), which
    // the dispatch fills (Bindings::threadgroupBases): nir_air.h, threadgroup_bases_ubo
    uint32_t numThreadgroupArgs = 0;
    uint32_t threadgroupBasesUbo = 0;
    // the buffers whose bound addresses the kernel compares (two [[buffer]] arguments asked whether they are one): words
    // 8 + 2k, 9 + 2k of the same constant buffer, the address plus offset bound at runtimeAddressBindings[k]
    std::vector<uint32_t> runtimeAddressBindings;
};

// Metal locations map to dense, private VS descriptors, one per distinct
// buffer. The DS still sees application resources at their Metal indices.
struct PatchInputs {
    struct Stream { uint32_t buffer, stride, bytes; bool perPatch; } streams[kMaxVertexBuffers]{};
    struct Attribute { uint32_t stream, offset, components; } attributes[kMaxVertexAttributes]{};
    uint32_t count = 0;
};

struct CompiledPatchVertex {
    uint32_t indexBytes = 0;
    uint32_t outputWords = 0, paramsVec4 = 0, vertexRegid = 0, primitiveRegid = 0;
    std::vector<uint32_t> outputMap;
    Kernel kernel{};
    std::vector<uint32_t> words, immediates;
    std::vector<Resource> resources;
    std::string name, listing;
};
std::unique_ptr<CompiledPatchVertex> compilePatchVertex(bool quad, bool remap, unsigned indexBytes, unsigned points,
                                                        unsigned attributes, std::string* why, const PatchInputs* inputs = nullptr);

// The driver's per-patch factor reader. Its parameter block is two vec4s
// including the two scratch addresses. It is never a cached vertex or FS.
struct CompiledHull {
    // Input attributes are dense vec4s on this interface. ir3 supplies
    // the actual locations for the following stage's primitive map.
    uint32_t outputWords = 0, controlPoints = 0, inputMapVec4 = 0;
    std::vector<uint32_t> outputMap;
    Kernel kernel{};
    std::vector<uint32_t> words, immediates;
    std::vector<Resource> resources;
    std::string name, listing;
    uint32_t paramsVec4 = 0, primitiveRegid = 0, factorWords = 0;
    uint32_t relativePatchRegid = 0, headerRegid = 0, inputMapWords = 0;
};
std::unique_ptr<CompiledHull> compilePatchHull(bool quad, bool remap, bool pow2, unsigned points, unsigned attributes,
                                                std::string* why);

// a vertex or fragment function compiled here (render.hpp's Stage), owning what its Stage points into
struct CompiledStage {
    // Companion for the optional single-target experiment. 1 = dead fetch, 2 = premultiplied over.
    uint32_t fetchFormat = 0, fetchRewrite = 0;
    Stage stage{};
    std::vector<InputLane> inputLanes;
    const SameStage* same = nullptr;  // optional metadata, never serialized
    uint32_t floatVertexAttributes = 0;        // AIR float or half inputs, by [[attribute(n)]]; absent from ir3's input table
    std::vector<uint32_t> words;
    std::vector<uint32_t> immediates;
    std::vector<Resource> resources;
    struct VaryingSpan { uint8_t slot, lane, width; };
    std::vector<VaryingSpan> varyingSpans;   // wide interfaces only: physical VAR, component and width per AIR name
    std::vector<std::string> varyingNames;   // the front end's names of the varyings, VS outputs or FS inputs, in slot order (VAR0 first)
    std::vector<std::pair<uint32_t, Sampler>> inlineSamplers;   // as CompiledKernel's
    uint32_t iboBase = 0;                    // compileStage's IBO_BASE, as it took effect (0 for a stage with no device buffers)
    bool writesMemory = true;                // the NIR stores to or does atomics on a device buffer (or global memory); false only when it was looked at and does not
    std::string name;
    std::string listing;
};

// a VS and an FS linked for one colour format (render.hpp's Program), owning both stages
struct CompiledProgram {
    std::shared_ptr<PatchProgram> patch{};
    Program program{};
    std::shared_ptr<CompiledStage> vs, fs;
    std::string name;   // "vs+fs"
};

// whether a compiler is in this build
bool hasCompiler();

// One internal, immutable full-screen program for each D32F resolve by sample count and reduction.
const Program* depthReductionProgram(uint32_t samples, bool maximum, std::string* why);
// Set once at device creation, before the first compilation or cache lookup.
bool compilerProbe(unsigned mask, unsigned* ir3Flags);

// Select once, before any compile, cache warmup or prune. Return the old mode for host tests.
bool compilerSetApple3(bool enabled);
bool compilerSetIsamSsbo(bool enabled);
bool compilerIsamSsboEnabled();
bool compilerApple3Enabled();
bool compilerSetGpuIcb(bool enabled);
bool compilerGpuIcbEnabled();
void compilerCacheReadOnly(bool enabled);

// A function constant's value as the pipeline supplies it (MTLFunctionConstantValues): INDEX is the module's
// [[function_constant(n)]], BITS the value as the bits of its type -- a bool 0 or 1, an integer or a float its own bits
// in the low end, a vector's component i at bit i * its width (nir_air.h: air_constant_value). A constant not supplied
// is told to the module as not defined (air.is_function_constant_defined) and reads as zero. An index the module does
// not declare is no error: Metal specialises a function with a pipeline's whole set, and the set may name others'.
struct FunctionConstant {
    uint32_t index;
    uint64_t bits;
    uint64_t more[3] = {0, 0, 0};   // bits 64 to 255 of a vector wider than 64 bits
};
using FunctionConstants = std::vector<FunctionConstant>;

// Bit n follows [[texture(n)]] for compute or [[color(n)]] for render.
// Never cache these variants under the AIR-only key.
struct XrWrites {
    uint32_t mask = 0, gamma = 0, alpha = 0;
    ColorBlend blend{}, more[kMaxColorOutputs - 1]{};
    uint32_t samples = 1;
    float constant[4] = {};

    const ColorBlend& at(unsigned slot) const { return slot ? more[slot - 1] : blend; }
};
// The 3D clear's full-viewport triangle, or null when the 2D fill must be kept.
const Program* smallClearProgram(PixelFormat);
// A private post-pass draw reads the stored samples and writes a rounded XR pixel.
const Program* xrResolveProgram(uint32_t samples, PixelFormat, std::string* why);
std::unique_ptr<CompiledStage> compileXrFragment(const void*, size_t, const FunctionConstants&, uint32_t iboBase, const XrWrites&, std::string*);
std::unique_ptr<CompiledKernel> compileXrKernel(const void*, size_t, const FunctionConstants&, const XrWrites&, std::string*);

// A domain variant owns its post-tessellation stage. Old cached stages do
// not contain system register assignments or primitive-map allocations.
struct CompiledDomain {
    std::unique_ptr<CompiledStage> stage;
    uint32_t controlPoints = 0, factorWords = 0, outputWords = 0;
    uint32_t primitiveRegid = 0, relativePatchRegid = 0, tessX = 0, tessY = 0;
    uint32_t paramsVec4 = 0, paramsCount = 0, inputMapVec4 = 0, inputMapWords = 0;
    std::vector<uint32_t> inputMap; // HS offsets in dwords, padded to vec4
};
struct PatchProgram {
    std::unique_ptr<CompiledPatchVertex> vertex;
    std::unique_ptr<CompiledHull> hull;
    std::unique_ptr<CompiledDomain> domain;
    bool quad = false;
    uint32_t points = 0, attributes = 0, partition = 0, winding = 0;
};

std::unique_ptr<CompiledDomain> compilePatchDomain(const void* bitcode, size_t size, const CompiledHull& hull,
                                                   std::string* why, const FunctionConstants& constants = {}, uint32_t iboBase = 0);


// One AIR module holding a vertex or a fragment function, compiled for this chip: the lowering turnip runs
// (nir_lower_system_values, ir3_nir_lower_io_to_temporaries on variables, ir3_finalize_nir, ir3_nir_post_finalize --
// which does the nir_lower_io -- then ir3), the Stage filled from the variant (inputs, outputs, the sysval regids, the
// FS's ij/face/coord regids, colour outputs, flags). nullptr with *why: not a vertex or fragment function (a kernel goes
// through compileAir), the front end's or ir3's refusal by name, or no compiler in this build. The fixture writer
// (tools/mesa/ir3-dump.patch) runs the same passes in the same order, so a Stage compiled here equals its fixture.
// IBO_BASE moves a fragment stage's device buffers that far up the 3D pipeline's one IBO table, past the vertex stage's
// (its [[buffer(n)]] addressed as slot IBO_BASE + n), so that the two stages' buffers at one index do not collide
// What a stage's constant buffer at [[buffer(BINDING)]] holds for the draws a stage is compiled for: its reads of that
// buffer at constant offsets inside BYTES compiled as those values, so that the branches they decide are decided once,
// here, rather than in every fragment. CoreAnimation's uber shader (fixed_frag_lph_cpf) picks its path through 15 000
// instructions by the 52 bytes of its FragmentShaderConfig: compiled for one configuration it is 16 to 48 instructions.
// FOLD, when not empty, says which of BYTES are known (non-zero: that byte): a read that is not all of known bytes stays
// a read of the buffer, as in the function's own stage. The others may change from one draw to the next without a new
// stage: an uber shader's colours, opacities and sizes, which change every frame of an animation, where the bytes that
// choose its path do not (knownBufferControlBytes).
struct KnownBuffer {
    uint32_t binding = 0;
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> fold;
};
// FB_SAMPLES: the samples of the colour attachments a fragment function that reads them (framebuffer fetch) draws into,
// the pipeline's rasterSampleCount -- above 1 it reads its own sample of each and runs once a sample (lowerFbRead)
std::unique_ptr<CompiledStage> compileStage(const void* bitcode, size_t size, std::string* why, const FunctionConstants& constants = {},
                                           uint32_t iboBase = 0, const KnownBuffer* known = nullptr, uint32_t fbSamples = 1, uint32_t fetchFormat = 0);
// ...only as the stage cache holds it (ARCTURUS_ENGINE_CACHE, then ARCTURUS_ENGINE_CACHE_SEED): nullptr when it is not there,
// nothing compiled -- what a draw may wait for, where a compile it may not (an uber shader's translation is 0.15-1 s)
std::unique_ptr<CompiledStage> compileStageCached(const void* bitcode, size_t size, const FunctionConstants& constants = {},
                                                 uint32_t iboBase = 0, const KnownBuffer* known = nullptr, uint32_t fbSamples = 1, uint32_t fetchFormat = 0);
// What the compiler is (the stage cache's key holds it): for whatever else is kept of what it says across boots
const char* compilerBuild();
// the stage cache's generation, the 8 hex digits its files' names begin with (stageCacheGeneration): what else is kept
// beside the stages takes it too, so that bench-out.py's --stages and the image's seed keep it with them
uint32_t stageCacheGen();
// the stages of the writable cache (ARCTURUS_ENGINE_CACHE) of other builds taken away; how many (stageCacheGeneration)
unsigned stageCachePrune();
// Drop only memory-cache references. Keep compilation ownership, waiters and files intact.
void trimCompilerCaches(unsigned& stages, unsigned& kernels);
// Called once for every stage compileStage() is asked for, as it returns (from a cache or compiled): the boot screen's
// bar under the logo moves with them (c_api.cpp, the window server only). nullptr: nobody listens.
extern void (*stageLookedUp)();
using PhaseLog = void (*)(const char*);
void setPhaseLog(PhaseLog sink);
// Which bytes of the constant buffer at [[buffer(BINDING)]] (LENGTH of them) the function's control flow depends on: what
// an if's or a loop's condition is computed from, and what a memory access's address is, followed back through the
// arithmetic to reads of that buffer at constant offsets (*MASK: LENGTH bytes, 1 where so). Reads whose values only go
// into what the function computes are not among them. False with *why when it cannot be said (no compiler, the front
// end's refusal).
bool knownBufferControlBytes(const void* bitcode, size_t size, const FunctionConstants& constants, uint32_t binding, size_t length,
                             std::vector<uint8_t>* mask, std::string* why);
// The name a stage compiled from these is filed under in the cache ("" with no cache configured): for the tests
std::string stageCacheFileName(const void* bitcode, size_t size, const FunctionConstants& constants, uint32_t iboBase, const KnownBuffer* known,
                               uint32_t fbSamples = 1, uint32_t fetchFormat = 0);
// The visible functions a pipeline links (MTLLinkedFunctions), for the compiles on this thread while a LinkedScope
// lives: a call of a function a stage only declares, named NAME by its air.visible_function_references, is a call of
// the linked function called NAME (the front end's air_to_nir_options::linked). Part of a compiled stage's cache name:
// the same stage linked with another function is another stage.
struct LinkedFunction {
    std::string name;
    std::vector<uint8_t> bitcode;
    // A scoped link has its own assignments, including the empty set.
    // Legacy links continue to use the entry's common table.
    FunctionConstants constants{};
    bool scoped = false;
};
class LinkedScope {
public:
    static bool active();
    explicit LinkedScope(std::vector<LinkedFunction> functions);
    ~LinkedScope();
    LinkedScope(const LinkedScope&) = delete;
    LinkedScope& operator=(const LinkedScope&) = delete;

private:
    std::vector<LinkedFunction> saved_;
};
// A compute pipeline's stageInputDescriptor for the kernels compiled while one of these lives (the AIR front end's
// air_stage_in, Metal's numbers): a kernel's [[stage_in]] attributes are fetched by the kernel from the buffers it names
struct KernelStageInput {
    struct Attribute { uint32_t location, format, offset, bufferIndex; };
    struct Layout { uint32_t bufferIndex, stride, stepFunction, stepRate; };
    std::vector<Attribute> attributes;
    std::vector<Layout> layouts;
    uint32_t indexType = 0, indexBufferIndex = 0;
};
// a plausible KernelStageInput for a kernel nothing describes (tools/sweep.cpp): every attribute in a buffer of its own from
// FIRSTBUFFER down, tightly, in the format its type names, stepping by the thread's x; false when it has none
bool guessStageInput(const void* bitcode, size_t size, uint32_t firstBuffer, KernelStageInput* out);
class StageInScope {
public:
    explicit StageInScope(const KernelStageInput* input);
    ~StageInScope();
    StageInScope(const StageInScope&) = delete;
    StageInScope& operator=(const StageInScope&) = delete;

private:
    const KernelStageInput* saved_;
};
// compileStage's choice for a stage that spilled with ir3's preamble (WITH) and was compiled again without it (WITHOUT):
// the one that spills less, then the one with fewer registers; WITH on a tie. (CoreAnimation's fixed_frag_lph_cpf: 48
// registers and 512 bytes of spills with the preamble, 21 and none without; its draws 6.6 ms each so, 2.6 without.)
bool preferWithoutPreamble(const Kernel& with, const Kernel& without);

// VS and FS linked (render::link, and with Mesa present cross-checked against ir3_link_shaders) for a colour target of
// COLOR0's format. nullptr with *why: the refusals render.hpp names for a stage (attributes, several colour outputs,
// depth/stencil/sample-mask writes, framebuffer fetch, buffers/textures/samplers in either stage, a varying the VS does
// not write, a colour output class the format does not take, the pipeline constlen budget).
std::unique_ptr<CompiledProgram> linkProgram(std::shared_ptr<CompiledStage> vs, std::shared_ptr<CompiledStage> fs, PixelFormat color0,
                                             std::string* why);

// One AIR module (the bitcode of one function, as metallib.hpp hands it out, or a .bc) compiled for this chip.
// nullptr with *why: the front end's refusal, named by stage ("intrinsic: air.simd_sum not handled"), or ir3's, or
// "not a compute kernel", or that no compiler is in this build.
// splitGrid enables the driver's partial-workgroup parameters. Plain AIR fixtures use the standard NIR grid.
std::unique_ptr<CompiledKernel> compileAir(const void* bitcode, size_t size, std::string* why, const FunctionConstants& constants = {},
                                           bool splitGrid = false);

}  // namespace arcturus::engine
