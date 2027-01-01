// Metal's command model on the GPU: a queue, the command buffers committed to it in order, and the blit work the
// command processor can do on its own. It is what MTLCommandQueue, MTLCommandBuffer and MTLBlitCommandEncoder are
// in the plug-in (objc/), and it is testable without them.
//
//   CommandQueue        a submission queue of the driver's own; its command buffers complete in commit order, and
//                       a thread of its own waits for their fences and runs their completed handlers in that order
//   CommandBuffer       Metal's states (not enqueued, enqueued, committed, scheduled, completed, error); its
//                       packets go into a buffer of the queue's (returned to the queue once the GPU is done with it)
//   BlitEncoder         copy and fill of buffers, by the command processor: CP_MEMCPY and CP_MEM_WRITE (pm4.hpp).
//                       Offsets and lengths are in bytes. The command processor moves words: what is not a whole
//                       word goes through the 2D engine, byte for byte. A blit outside a buffer is refused with the
//                       reason, and the command buffer ends in the error state, as Metal's does on a bad blit.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <algorithm>
#include <unordered_map>
#include <vector>

#include "arcturus-engine/compute.hpp"
#include "arcturus-engine/render.hpp"
#include "arcturus-engine/gpu.hpp"
#include "arcturus-engine/pm4.hpp"

namespace arcturus::engine {

class CommandQueue;
namespace samemap { struct Job; struct Window; struct Cache; }
class Texture;
namespace input_probe { struct Sample; }

// GPU-written ICBs retain one real index stream for their lifetime.
// Only CPU state can name or replace an allocation used by CP_DRAW.
struct IcbSlotSource {
    std::shared_ptr<Buffer> buffer;
    uint64_t offset;
    unsigned index;
    bool fragment;
    bool sameKey(const IcbSlotSource& b) const { return index == b.index && fragment == b.fragment; }
    bool sameValue(const IcbSlotSource& b) const { return buffer == b.buffer && offset == b.offset; }
};

struct IcbIndexSource {
    std::shared_ptr<Buffer> buffer;
    uint64_t offset = 0;
    unsigned width = 0;
};

// a buffer a program sees: a GEM object with its length (MTLBuffer's -length may be less than the object's size)
class Buffer {
public:
    Buffer(std::unique_ptr<Bo> bo, uint64_t length) : bo_(std::move(bo)), length_(length) {}
    // (host memory) RELEASED once the last user has let go and the kernel has the pages no more: a command buffer the GPU
    // has not finished is a user, so the memory's owner is told no earlier than it may use it again
    ~Buffer() {
        bo_.reset();
        if (released_) released_();
    }
    // Set before the argument encoder exposes the ICB. Rebinding a
    // different stream requires another ICB, even after a slot reset.
    bool prepareSlotCommands(unsigned primary, unsigned fragment);
    bool bindSlots(const std::vector<IcbBindingSpec>& specs, const std::vector<Binding>& sets);
    bool slotBindings(unsigned slot, std::vector<IcbSlotSource>& out) const;
    void resetSlots(unsigned first, unsigned count);
    bool prepareIndexedCommands();
    bool bindIndexStream(const Binding& binding, unsigned width);
    IcbIndexSource indexStream() const;
    // Published once on the first potential write. Reads may already be
    // encoded but not committed. Their old handle keeps both allocations alive.
    bool publishUpload(const std::shared_ptr<Buffer>& copy);
    std::shared_ptr<Buffer> uploadCopy() const { return std::atomic_load(&uploadCopy_); }
    void setReleased(std::function<void()> released) { released_ = std::move(released); }
    uint64_t length() const { return length_; }
    void* contents() const { return bo_->cpu(); }
    uint64_t gpuAddress() const { return bo_->gpuAddress(); }
    const Bo& bo() const { return *bo_; }
    Bo& bo() { return *bo_; }
    // GPU-only memory (Metal's private or memoryless storage: no processor reads or writes it, setGpuOnly) whose last
    // writer left its contents undefined -- a pass in tiles that did not store it (DontCare, or a multisample attachment
    // only resolved) -- so that a Load from it can load nothing: Metal leaves such contents undefined, and Maps' 4x
    // target, resolved and not stored every frame, was loaded again by the next frame's pass, 23 MB of samples for
    // nothing (CommandBuffer::closePass). Any write recorded after (CommandBuffer::use) makes it defined again.
    void markArena() { arena_ = true; }   // before the first binding, for diagnostics only
    bool arena() const { return arena_; }
    void setGpuOnly(bool on) { gpuOnly_.store(on, std::memory_order_relaxed); }
    bool gpuOnly() const { return gpuOnly_.load(std::memory_order_relaxed); }
    void setDiscarded(bool on) const { discarded_.store(on && gpuOnly(), std::memory_order_relaxed); }
    bool discarded() const { return discarded_.load(std::memory_order_relaxed); }

private:
    bool arena_ = false;
    struct IndexLock {
        std::mutex lock;
        IcbIndexSource stream;
    };
    std::unique_ptr<IndexLock> indices_;
    struct SlotTable {
        std::mutex lock;
        unsigned primary, fragment;
        bool compute;
        std::vector<std::vector<IcbSlotSource>> items;
    };
    std::unique_ptr<SlotTable> slots_;
    std::unique_ptr<Bo> bo_;
    uint64_t length_;
    std::function<void()> released_;
    std::shared_ptr<Buffer> uploadCopy_;
    std::atomic<bool> gpuOnly_{false};
    mutable std::atomic<bool> discarded_{false};
};

std::shared_ptr<Buffer> newBuffer(Gpu& gpu, uint64_t length, std::string* why, bool zero = true);
// LENGTH bytes of the program's own memory from MEMORY (the start of a page) as a Buffer, nothing copied (Gpu::hostBo)
std::shared_ptr<Buffer> hostBuffer(Gpu& gpu, void* memory, uint64_t length, std::string* why, bool allowUpload = false);
// the live Buffer whose memory holds GPU address ADDRESS, and *OFFSET its offset in it; nullptr when none does. An
// argument buffer names a buffer member by the address it was encoded with (setBuffer:offset:atIndex:, or the
// gpuAddress an application writes itself), and this is how the draw finds the Buffer to bind and keep.
std::shared_ptr<Buffer> bufferAt(uint64_t address, uint64_t* offset);
// IOSurface SURFACE_ID's memory as a Buffer, *INFO what the kernel says of the surface. One Buffer per surface while it
// lives: a second ask for the same surface gets the same Buffer (the kernel's handle for it is one), so that the
// handle is closed once, by the last owner. The last four wrapped are kept past their last user, a surface wrapped
// again then answered without the kernel (the window server wraps its display's page anew every frame). nullptr with *why.
std::shared_ptr<Buffer> surfaceBuffer(Gpu& gpu, uint32_t surfaceId, SurfaceInfo* info, std::string* why);
// B, which surfaceBuffer gave for a texture that was then refused, not kept for the next wrap
void forgetSurfaceBuffer(const Gpu* gpu, const std::shared_ptr<Buffer>& b);

class CommandBuffer : public std::enable_shared_from_this<CommandBuffer> {
public:
    enum Status { kNotEnqueued, kEnqueued, kCommitted, kScheduled, kCompleted, kError };

    Status status() const { return status_.load(); }
    const std::string& error() const { return error_; }
    // finish publishes the wait result with the terminal status before calling handlers.
    bool fenceTimedOut() const { return status() == kError && fenceTimedOut_; }

    // run after completion (or error), on the queue's thread, in the order of commit; only before commit
    void addCompletedHandler(std::function<void(CommandBuffer&)> handler);
    void enqueue();
    void commit();
    void waitUntilCompleted();
    // Existing profiler interval from command preparation to the host fence wait returning.
    int64_t gpuNanoseconds() const { return status() == kCompleted ? completedAt_ - committedAt_ : 0; }
    // Absolute host uptime observations for Metal. Publish all three together via finish's atomic status,
    // so polling before completion cannot observe unfinished measurements or race the waiter.
    struct HostTimes { uint64_t submit, accepted, fence; };
    struct DeviceTimes { uint64_t start, end; bool sampled; };
    DeviceTimes deviceTimes() const { return status() == kCompleted ? deviceTimes_ : DeviceTimes{}; }
    HostTimes hostTimes() const { return status() == kCompleted ? hostTimes_ : HostTimes{}; }

    // --- the blit encoder's work, recorded into this command buffer ---
    bool copy(const Buffer& from, uint64_t fromOffset, const Buffer& to, uint64_t toOffset, uint64_t length);
    bool fill(const Buffer& buffer, uint64_t offset, uint64_t length, uint8_t value);
    // --- the compute encoder's work (compute.hpp): KERNEL over GROUPS work groups of LOCAL threads each (nullptr:
    // the kernel's own size), BUFFERS bound by index, IMMEDIATES in place of the kernel's constants (nullptr: its own).
    // The program and the descriptors go into buffers of their own that live until this completes.
    bool dispatch(const Kernel& kernel, const uint32_t groups[3], const uint32_t* local, const std::vector<Binding>& buffers,
                  const uint32_t* immediates = nullptr, const compute::Options& options = compute::Options{});
    // the same with textures and samplers (compute.hpp: Bindings); the textures' memory is used and kept as buffers are
    bool dispatch(const Kernel& kernel, const uint32_t groups[3], const uint32_t* local, const Bindings& bindings,
                  const uint32_t* immediates = nullptr, const compute::Options& options = compute::Options{});
    // Metal dispatchThreads. The kernel must have been compiled with splitGrid so that every
    // physical launch observes global positions and counts for the original grid.
    bool dispatchThreads(const Kernel& kernel, const uint32_t threads[3], const uint32_t nominal[3], const Bindings& bindings);
    // the group counts three 32-bit words in ARGS at OFFSET (a multiple of 4), read when the GPU runs it
    bool dispatchIndirect(const Kernel& kernel, const Buffer& args, uint64_t offset, const uint32_t* local, const Bindings& bindings,
                          const uint32_t* immediates = nullptr, const compute::Options& options = compute::Options{});
    // --- the render encoder's work (render.hpp): one draw of PROGRAM into PASS's colour target, one complete pass per
    // call (begin, state, draw, end). The two programs' words and the pass's table go into buffers of their own that live
    // until this completes; the target's memory is used for write and kept. False with the reason recorded (render::encode's).
    // Metal stage bits: 1 vertex, 2 fragment. No implicit dependence between draws.
    void renderBufferBarrier(unsigned after, unsigned before);
    void endRenderEncoder();
    bool draw(const Program& program, const RenderPass& pass, const Draw& draw, const Bindings& vsBindings, const Bindings& fsBindings,
              const render::Options& options = render::Options{});
    // a pass with no draw whose load action is Clear (render::encodeClear): the target filled with the clear colour, a
    // complete pass of its own. What an encoder that recorded no draw needs at its end; anything else is refused.
    bool clear(const RenderPass& pass, const render::Options& options = render::Options{});
    // -copyFromTexture:...toTexture:... and the scaled copies under it: rectangle S of SRC's mip level SL into rectangle D
    // of DST's level DL by the 2D engine, a pass of its own (render::encodeBlit says what it takes)
    bool blit(const Texture& src, uint32_t srcLevel, render::BlitRect s, const Texture& dst, uint32_t dstLevel, render::BlitRect d, bool linear,
              const render::Options& options = render::Options{});
    // Resolve the whole 2x/4x D32F plane to sample zero in a 1x target of the same format. Leave S8 alone.
    bool resolveDepthSample0(const Texture& src, const Texture& dst, uint32_t level = 0);
    // One GPU draw over a backed D32F target, taking the minimum or maximum of the samples.
    bool resolveDepthExtrema(const Texture& src, const Texture& dst, bool maximum, uint32_t level = 0);
    // A buffer holds only one D32S8 plane, in caller-strided rows. A short or unaligned pitch may require staging.
    bool copyPlane(const Texture& texture, render::BlitRect region, const std::shared_ptr<Buffer>& rows,
                   uint64_t offset, uint64_t stride, render::BlitPlane plane, bool upload);
    // the compressed textures among B's sampled ones made current (Texture::staging); a draw and a dispatch do it first
    bool freshen(const Bindings& b, const render::Options& options = {});
private:
    bool blitInto(const Texture& src, uint32_t srcLevel, render::BlitRect s, const Texture& dst, uint32_t dstLevel, render::BlitRect d, bool linear,
                  const render::Options& options, render::BlitPlane plane = render::BlitPlane::kAll);
public:
    // -generateMipmapsForTexture:: every level past 0 made from the one above it, halved with linear filtering, in order
    bool generateMipmaps(const Texture& texture, const render::Options& options = render::Options{});
    bool generateVolumeLevels(const Texture& t, const render::Options& options);   // generateMipmaps of a 3D texture
    // a blit the caller could not record (a buffer not in the GPU's memory, say): the buffer ends in the error state
    void refuse(const std::string& why) { fail(why); }
    // a buffer it uses, kept alive until it completes (the owner may let go of it before that)
    void keep(const std::shared_ptr<const Buffer>& b) {
        const Buffer* p = b.get();
        if (p == nullptr) return;
        for (size_t i = 0; i < kKeepCache; i++) {
            if (keptBufCache_[i] == p) return;
        }
        keptBufCache_[keptBufNext_++ & (kKeepCache - 1)] = p;
        kept_.push_back(b);
    }
    // anything else it uses (a compiled kernel's words), the same way
    void keepAlive(const std::shared_ptr<const void>& p) {
        const void* raw = p.get();
        if (raw == nullptr) return;
        for (size_t i = 0; i < kKeepCache; i++) {
            if (keptAnyCache_[i] == raw) return;
        }
        keptAnyCache_[keptAnyNext_++ & (kKeepCache - 1)] = raw;
        keptAny_.push_back(p);
    }
    // OTHER's recorded work after this one's, as if it had been recorded here: its packets, what it names and what it
    // keeps alive -- a parallel render encoder's sub-encoders each record into a command buffer of their own, from any
    // thread in any order, and are appended in the order they were made. OTHER is left empty and is not committed; an
    // error it ended in is this one's. False after commit (of either).
    bool append(CommandBuffer& other);
    // What becomes of a draw, dispatch, copy or clear the encoder refuses (a binding it cannot serve, a shape it does not
    // take): by default the command buffer ends in error with the reason, as every test here expects; with skipRefused
    // that one piece of work is left out, counted and its reason kept, and the rest of the buffer still runs. Apple's
    // driver validates nothing and runs a frame whatever is wrong in it; a game whose every frame has one dispatch this
    // does not serve otherwise shows nothing at all (Resident Evil 4). Running out of memory, or work after commit,
    // still fails the buffer either way.
    void setSkipRefused(bool on) { skipRefused_ = on; }
    uint32_t skipped() const { return skipped_; }
    const std::string& lastSkipped() const { return lastSkipped_; }
    // the encoder's refusal of one piece of work, by the rule above: false either way
    bool refuseWork(const std::string& why);
    // What the buffer holds, counted as it is recorded: passes opened (each a pass start, its flushes and the wait for
    // idle at its tail, which is a fixed cost whatever is drawn), the draws in them, and dispatches, copies and clears
    // (each a pass of its own). What a frame's GPU time goes to is read off these beside the time (metal_fps).
    struct Counts { uint32_t passes = 0, draws = 0, dispatches = 0, copies = 0, clears = 0, gmemPasses = 0, tiles = 0, binnedPasses = 0, mergedPasses = 0, smallClears = 0, smallHeads = 0, smallTiles = 0, smallBlocks = 0;
                    // Last tiled pass, for the single-pass device pixel check.
                    uint32_t splitProposed = 0, splitLast = 0, splitAt = 0, splitFirst = 0, splitRest = 0;
                    uint32_t coverAsked = 0, coverKnown = 0, coverFull = 0, coverDropped = 0, coverLoads = 0, coverPlates = 0, coverHidden = 0; };   // rectangles examined, known, full, draws and load events omitted
   // (gmemPasses of the passes drawn in tiles, binnedPasses of those binned)
    const Counts& counts() const { return counts_; }
    // Per command buffer. Route and hazard counts can overlap (a dual
    // pass can also have a source that the next producer would overwrite).
    enum MergePin : uint8_t { kPinFree, kPinShader, kPinQuery, kPinIndirect, kPinPatch, kPinImage, kPinMissing, kPinBinding, kPinOther };
    // Value snapshots only: a binding can be gone when park() charges
    // its rejection, and retaining a resource would change rename eligibility.
    struct MergeEndpoint {
        const char* kind = "none";
        uint64_t gpu = 0, size = 0;
        bool protectedScanout = false;
    };
    struct MergeDetail {
        const char *site = "recording", *end = "other", *slot = "none", *why = "unknown";
        uint32_t index = 0, color = 0, draw = 0;
        MergeEndpoint input, target;
    };
    struct MergeStats {
        struct PagePair { uint64_t low, high; const char* reason; };
        std::vector<PagePair> pairs;
        std::vector<uint16_t> pageIndex;  // indices plus one, at most half full
        std::vector<MergeDetail> details;
        uint32_t proved = 0, unproved = 0, aliases = 0, pageHits = 0, pageCalls = 0, budget = 0;
        uint64_t pageNs = 0, proofNs = 0;
        uint32_t stamped = 0;
        uint32_t auxIdle = 0, multi = 0;
        std::unordered_map<std::string, uint32_t> maskReasons;
        static constexpr size_t kDetails = 24;
        const char* collision(const Buffer& a, uint32_t as, const Buffer& b, uint32_t bs);
        uint32_t boundaries = 0, sys = 0, dual = 0, promoted = 0, joined = 0;
        uint32_t war = 0, raw = 0, waw = 0, side = 0, action = 0, blocked = 0;
        uint32_t aux1 = 0, aux2 = 0, other = 0, ssbo = 0;
        uint32_t renamed = 0, ineligible = 0, untracked = 0, external = 0, declined = 0, pool = 0;
        uint32_t shader = 0, query = 0, indirect = 0, patch = 0, image = 0, missing = 0, binding = 0, unknown = 0;
        uint32_t reached = 0, words = 0, isolated = 0;
        void reject(MergePin reason, const MergeDetail* detail = nullptr) {
            if (!reason) return;
            ++side;
            switch (reason) {
            case kPinShader: ++shader; break;
            case kPinQuery: ++query; break;
            case kPinIndirect: ++indirect; break;
            case kPinPatch: ++patch; break;
            case kPinImage: ++image; break;
            case kPinMissing: ++missing; break;
            case kPinBinding:
                ++binding;
                if (detail && details.size() < kDetails) details.push_back(*detail);
                break;
            default: ++unknown; break;
            }
        }
    };
    void setMergeRename(bool on) { mergeRename_ = on; }
    const MergeStats& mergeStats() const { return merge_; }
    // With profiling on, the command processor writes its always-on counter (CP_ALWAYS_ON_COUNTER, 19.2 MHz) at the start
    // of each pass and after its tail -- whose wait for idle makes the end the end -- for the first kMaxProfiled passes:
    // what each costs, beside what it was (a draw pass with its target's size and its draws, a copy, a clear, a
    // dispatch). Read once the buffer has completed. metal_fps names a frame's slowest passes with it.
    enum PassKind : uint32_t { kPassDraw = 0, kPassCopy = 1, kPassClear = 2, kPassDispatch = 3 };
    struct PassTime { PassKind kind; uint32_t width, height, draws; double us; uint32_t tiles = 0; uint64_t tuneKey = 0; uint8_t attached = 0, touched = 0; uint32_t fetches = 0, barriers = 0; std::string sysmemWhy; uint32_t converted = 0, over = 0; };   // ATTACHED / TOUCHED: the colour attachments set, and those its draws wrote or read (a GMEM pass's)   // tiles 0: in sysmem; tuneKey: CommandQueue::preferGmem's
    static constexpr uint32_t kMaxProfiled = 64;
    void setProfile(bool on);
    // The chip's own performance counters (RBBM_PERFCTR_*, the selects and countables of Mesa's fd6_perfcntr.c) round the
    // whole buffer: which units worked and which waited for which, what a time alone does not tell. Asked for before
    // anything is recorded, after setProfile. The selects are the GPU's, not the process's: for a test program that has
    // the GPU to itself (metal_perfctr=NAME), never on by default.
    struct PerfCounter { const char* name; uint16_t select, value; uint8_t countable; };
    static const PerfCounter kPerfCounters[];
    static const uint32_t kNumPerfCounters;
    void setPerfCounters();
    std::vector<uint64_t> perfCounters() const;   // each one's count over the buffer; empty before completion or if off
    double perfMicroseconds() const;              // the buffer's own time by the always-on counter, 0 without a pair
    // gpu_cost_at. Keep the synchronous submit path free of logging and new
    // synchronization. Fence publication transfers these samples to completion.
    struct Span { uint32_t first = 0, last = 0, count = 0; };   // a pass's draws of one kind: the first, the last, how many
    struct SubmitCost {
        enum Point { Start, Prepare, EndPass, SplitIB, GetBo, Copy, QueueLock, Faults, Pack, Call, Publish, Count };
        int64_t at[Count] = {};
        // Also cover slow swipes with fewer than sixty draws or a different
        // surface. Keep this separate from the four route-specific slots.
        unsigned window = 0; // 0: original sampling, 1 or 2: chosen at creation, never at completion
        static unsigned frameGroup(unsigned routes, uint64_t elapsedTicks, unsigned window = 0) {
            unsigned mask = routes ? routes : elapsedTicks > 19200000u / 120u ? 16u : 0u;
            if (!window) return mask;
            if (window > 2) return 0;
            // The first tiled pass may be cheap. Reserve a sample for each
            // slower band in each window, even for an already-seen route.
            constexpr uint64_t ms = 19200;
            if (elapsedTicks >= 15 * ms) mask |= 256u;
            else if (elapsedTicks >= 25 * ms / 2) mask |= 128u;
            else if (elapsedTicks > 19200000u / 120u) mask |= 64u;
            else if (elapsedTicks >= 15 * ms / 2) mask |= 32u;
            return mask << (window == 2 ? 9 : 0);
        }
        // A diagnostic of texture flow, not a liveness proof. Preserve no
        // texture pointers. Only pass indices and bitsets leave this buffer.
        struct Pass {
            uint64_t sampled = 0;
            uint32_t dead = 0, hidden = 0, coverLoad = 0, known = 0, full = 0, veto = 0;
            Span spans[2][2];               // OpenPass::spans, and the area of those draws
            uint32_t wide[4] = {~0u, ~0u, 0, 0};
            uint32_t handle = 0, previous = 0, extra = 0, tail = 0;
            uint32_t largestFS = 0, load = 0, store = 0;
            const char* smallReason = nullptr;
            uint8_t smallAttached = 0, smallCleared = 0, smallNeeded = 0;
            uint32_t blur = 0, downsample = 0, glass = 0;
            uint32_t format = 0, samples = 0, tileLoad = 0, tileStore = 0, region = 0;
            uint32_t input = 0, inputW = 0, inputH = 0;
            // Draw masks for the first sixteen draws of a short native pass.
            uint16_t fetch = 0, blend = 0, sampledFS = 0, ubwcFS = 0, surfaceFS = 0, fullClip = 0;
            uint16_t nativeFS = 0, firstDraws = 0, otherDraws = 0;
            // Internal identity, never logged. A suballocation or differently
            // shaped view of the same backing store is a different source.
            uint64_t firstOffset = 0;
            uint32_t firstBuffer = 0, firstW = 0, firstH = 0, firstFormat = 0;
            bool sameSource(const Pass& b) const {
                return firstBuffer == b.firstBuffer && firstOffset == b.firstOffset && firstW == b.firstW &&
                       firstH == b.firstH && firstFormat == b.firstFormat;
            }
            bool conditional = false, changed = false, singleChanged = false, dualRecorded = false;
            const char* splitReason = nullptr;
            uint32_t splitLast = 0, splitAt = 0, splitFirst = 0, splitRest = 0;
            uint32_t prefixDraws = 0;
            // Observed at encoding. Masks describe only colour zero and draws,
            // never an address or a hash of application data.
            bool rtCompressed = false, rtSurface = false, rtHost = false;
            uint16_t singleOK = 0, halfOutput = 0;
        } passes[kMaxProfiled];
        bool overflow = false;
        // What the first sixteen draws of a screen-size pass cover, for the log (noteShape; with metal_cover alone).
        // BOX is the first two triangles', of QUADS pairs of them; CODE why it could not be read (cover::why).
        struct Shape {
            uint16_t pass = 0, draw = 0, quads = 0, code = 0;
            char flags[8] = {}, name[24] = {};
            float box[4] = {};
            bool known = false;
            CoverGeometry from;
        };
        std::vector<Shape> shapes;
        // First occurrence as the first sampled fragment input, pass index + 1.
        unsigned firstSample(unsigned p) const {
            if (p >= kMaxProfiled || !passes[p].firstDraws) return 0;
            for (unsigned i = 0; i < p; ++i)
                if (passes[i].firstDraws && passes[i].sameSource(passes[p])) return i + 1;
            return p + 1;
        }
        uint32_t producer(size_t before, uint32_t handle) const {
            for (size_t i = before; i; --i)
                if (passes[i - 1].handle == handle) return uint32_t(i);
            return 0;
        }
        bool valid() const {
            if (!at[Start]) return false;
            for (unsigned i = 1; i < Count; ++i) if (at[i] < at[i - 1]) return false;
            return true;
        }
        unsigned us(unsigned i) const {
            return unsigned((at[i] - at[Start]) / 1000 - (at[i-1] - at[Start]) / 1000);
        }
    };
    void enableSubmitCost(unsigned window = 0);
    void beginSubmitCost();
    void logSubmitCost(void (*emit)(const char*)) const;
    // Log one sample via the completion thread, if all passes fit.
    bool logSubmitPasses(void (*emit)(const char*)) const;
    bool logFrameMap(void (*emit)(const char*), std::atomic<unsigned>& seen) const;
    const SubmitCost* submitCost() const { return cost_.get(); }
    // ...and each draw of a sysmem pass on its own, the first kMaxProfiledDraws: a wait for idle before it and after it,
    // the counter at both (so the draws no longer overlap: what each costs alone), with its program's name. Which
    // draws of a heavy frame are heavy is read off these (metal_fps=draws).
    // PASS: its pass among passTimes'; AREA render::drawArea's; SLOT its stamps' (-1: a draw in tiles, listed and not timed)
    struct DrawTime { std::string name; double us; uint32_t pass = 0, area[4] = {}; int32_t slot = -1; };
    static constexpr uint32_t kMaxProfiledDraws = 512;
    void setProfileDraws(bool on) { profileDraws_ = on; }
    // Reuse pass profiles. Detail adds clocks only at phase boundaries.
    void setPassClock(unsigned nth, unsigned window, bool detail);
    void logPassClock(void (*emit)(const char*)) const;
    // One isolated-draw sample in each armed four-second window. Record
    // offsets, instrument only at submit, after routing and late culling.
    // A zero threshold is used only by host tests with short streams.
    void setSameMap(unsigned nth, unsigned window, unsigned threshold = 28000);
    void logSameMap(void (*emit)(const char*)) const;
    void setSameSkip(unsigned mode, uint64_t budgetNs = 100000);
    unsigned sameHits() const;
    bool sameStats(uint64_t out[15]) const;
    void logSameSkip(void (*emit)(const char*)) const;
    void setGlass(uint32_t nth, uint32_t window, bool inputs = false);
    void logGlass(void (*emit)(const char*)) const;
    // The pass log lists programs without adding per-draw idle waits.
    // Start before recording, read after successful completion.
    void enableColourLog(uint32_t width, uint32_t height) { enablePassLog(width, height); logColour_ = true; }
    void enablePassLog(uint32_t width, uint32_t height, bool summary = false, bool cost = false);
    void logPasses(uint32_t minUs, uint32_t draws, int (*emit)(const char*, void*), void* context) const;
    std::vector<DrawTime> drawTimes() const;
    // render::Options::gmem for this buffer's draws besides each draw's own (both must allow it): the C API's switch
    void setGmem(bool on) { gmem_ = on; }
    struct ClearAroundStats {
        uint64_t passes = 0, asked = 0, cleared = 0, accepted = 0, empty = 0;
        uint64_t route = 0, state = 0, shader = 0, alias = 0, source = 0, busy = 0, shape = 0, cost = 0, moved = 0;
    };
    void setClearAround(bool on) { clearAround_ = on; }
    const ClearAroundStats& clearAroundStats() const { return aroundStats_; }
    void setSmallTile(bool on) { smallTile_ = on; }
    void setSmallTileLimits(unsigned tiles, unsigned draws) {
        smallTileMax_ = tiles >= 1 && tiles <= 3 ? tiles : 1;
        smallDrawMax_ = draws >= 1 && draws <= 4 ? draws : 1;
    }
    // GMEM's refinements off, for a bisect on the phone: kGmemWholeArea tiles the whole window whatever the draws touch,
    // kGmemEveryAttachment loads and stores every attachment, kGmemFetchBarrier orders a fetch by the barrier;
    // kGmemFetchNoBarrier leaves a tile's fetch to the rasterizer's ordering alone, kGmemOrderAll puts every draw of a
    // GMEM pass in that ordering and leaves the barrier out (both measurements: their pictures may be wrong)
    // kGmemFetchWeight: a pass's fetching draws count once, as any other draw, against setGmemMinDraws (gmemWeight)
    // kGmemHeavyBarrier: a tile's fetch barrier with a wait for idle before its CACHE_INVALIDATE as well
    // kGmemLoadUndefined: a Load of GPU-only memory a pass in tiles left undefined loads it all the same (Buffer::discarded)
    // (render::Options::fbReadBarrierLight off)
    // kGmemSysmemUnordered: a fetching draw in sysmem with the barrier alone, its own primitives unordered
    // (render::Options::fbReadOrderedSysmem off: a wrong picture wherever one draw's primitives overlap)
    // kGmemAlwaysDual: a pass whose like cleared the bar last time recorded both ways all the same, as before
    // kGmemNoLikely: GMEM shared among all of a pass's attachments as it opens, not those its like touched, as before
    // (render::gmemPlan's LIKELY)
    // kGmemUncondLoadStore: every tile of a binned pass loads and stores, primitives in it or not, as before
    // (render::Options::gmemCondLoadStore off)
    // kGmemByDrawsAlone: GMEM or sysmem by setGmemMinDraws' bar alone, not also by what the pass's like cost
    // (CommandQueue::likeVerdict), as before
    // kGmemInlineState: a pass in tiles with each draw's state inline in its draws' words, deduplicated, as before -- not in
    // draw-state groups (CommandBuffer::appendGrouped)
    enum : uint32_t { kGmemWholeArea = 1, kGmemEveryAttachment = 2, kGmemFetchBarrier = 4, kGmemFetchNoBarrier = 64, kGmemOrderAll = 128,
                      kGmemFetchWeight = 512, kGmemHeavyBarrier = 1024, kGmemNoShare = 8192, kGmemSysmemUnordered = 16384,
                      kGmemAlwaysDual = 32768, kGmemNoLikely = 65536, kGmemLoadUndefined = 262144, kGmemUncondLoadStore = 524288,
                      kGmemByDrawsAlone = 131072, kGmemInlineState = 1048576,
                      // (a bisect of the draw-state groups on the phone: the program in the resources' group, every group
                      // DIRTY, no SP_FS_CTRL_REG0 0 at a tile's start)
                      kGmemGroupsOneProgram = 1u << 21, kGmemGroupsAllDirty = 1u << 22, kGmemGroupsNoCtrlReset = 1u << 23,
                      // (render::Options::gmemCondDraws off: a tile no primitive reaches runs its draws' words, as before)
                      kGmemUncondDraws = 1u << 24,
                      // (bins about as tall as wide rather than strips of the screen's width: GmemPlan::square)
                      kGmemSquareBins = 1u << 25,
                      // (a draw's static state in the groups by register, encoded for every draw, as before: no group of
                      // its own -- CommandBuffer::OpenPass::statics)
                      kGmemNoStatics = 1u << 26,
                      // (a diagnostic: a draw whose static group was found by its key has its static words made anyway
                      // and compared with the group's -- drawstats::staticMismatch; the groups keep a copy of their words)
                      kGmemVerifyStatics = 1u << 27,
                      // (the static groups' bisect, 01.12: set again before every draw; every other group set again
                      // after one; a new copy of the words at every switch instead of the address the pass had)
                      kGmemStaticsEveryDraw = 1u << 28, kGmemStaticsAllAfter = 1u << 29, kGmemStaticsNewCopy = 1u << 30,
                      // Reserved for old argument lines. Every write now keeps its bin.
                      kGmemKeepDead = 1u << 31 };
    void setGmemOff(uint32_t bits) { gmemOff_ = bits; }
    void setStaticsExclude(uint32_t blocks) { staticsExclude_ = blocks; }   // (render::kStatics*: the bisect's)
    // GMEM or sysmem for each pass by CommandQueue::preferGmem (each pass stamped for it) rather than GMEM whenever a
    // pass can have it: what the plug-in asks; off by default, so that a test gets the mode it asks for
    void setGmemTuned(bool on) { tuning_ = on; }
    // GMEM for a pass of at least DRAWS draws, sysmem for one of fewer; 0: not by the draws. The draws are counted as
    // they come, so the pass is recorded both ways until it closes. SpringBoard's passes of 63 to 161 draws took 13 to
    // 22 ms in GMEM against 17 to 31 in sysmem, its passes of 45 to 49 draws 8 to 10 against 6 to 8, its light ones 5
    // against 0.13.
    void setFetchLog(bool on) { fetchLog_ = on; }
    void setGmemMinDraws(uint32_t draws) { gmemMinDraws_ = draws; }
    // Opt in to deciding the first heavy, fetching screen pass after light frames at close.
    void setGmemHeavy(bool on) { gmemHeavy_ = on; }
    void setGmemNative(bool on) { gmemNative_ = on; }
    void setGmemGrid(bool on) { gmemGrid_ = on; }
    void setGmemScroll(bool on) { gmemScroll_ = on; }
    void setCover(bool on) { cover_ = on; }
    // (with setCover) a draw goes too when one later draw of its pass covers it, wherever on the screen: hidePlates
    void setCoverPart(bool on) { coverPart_ = on; }
    // The draws under a later one that covers the whole pass, left out as the buffer is submitted (CommandQueue::submit):
    // CoreAnimation's vertices are in buffers it may write until its commit, so that is the first moment they can be read.
    // A draw's packet becomes a NOP of its length; its state, events and waits stay.
    void dropCovered();
    // Keep raster ordering from the first colour fetch through the end of a pass.
    void setGmemPrefix(bool on) { gmemPrefix_ = on; }
    void setGmemSingle(bool on) { gmemSingle_ = on; }
    void setGmemSplit(bool on, bool split30 = false) {
        gmemSplit_ = on;
        gmemSplit30_ = on && split30;
    }
    // A pass in tiles stays open while passes that do not meet it are recorded, and takes the draws of the next pass into
    // the same attachments: one load and one store of the target where there were two. They run before it then, so none of
    // them may read or draw what it draws into, nor draw into what it read (CommandBuffer::meets); a copy, a dispatch, a
    // clear, a device buffer's write or the commit ends it first, as before. CoreAnimation draws the screen in some five
    // passes a frame, small blurs between them, and an uncompressed 1080 x 2400 surface loads and stores in about 1 ms on
    // the A650. Off by default.
    void setPassMerge(bool on) { passMerge_ = on; }
    struct ScrollStats {
        unsigned changed = 0, rejected = 0;
        uint64_t strips = 0, compact = 0;
    };
    ScrollStats scrollStats() const { return status() == kCompleted ? scrollStats_ : ScrollStats{}; }
    unsigned gridChanges() const { return status() == kCompleted ? gridChanges_ : 0; }
    void logGmemHeavy(void (*emit)(unsigned, unsigned, unsigned, unsigned)) const {
        if (!emit || status() != kCompleted) return;
        for (const auto& p : heavyChanges_) emit(p.peak, p.draws, p.fetches, p.tiles);
    }
    void setGmemMaxTiles(uint32_t tiles) { gmemMaxTiles_ = tiles; }
    // what a pass weighs against that bar: its draws, and kFetchWeight more for each that reads its attachments -- in
    // sysmem each such draw waits for the colour cache's flush and reads the target from memory (render::encodeInPass's
    // barrier), in GMEM it reads the tile. CoreAnimation's paths, path_blit cut to its mask (ca_paths.h), left 47 draws
    // and 12 fetches in the home screen's main pass: 19 ms in sysmem while the page moved (logs/080158-run.log). And a
    // pass with any fetch weighs the bar at least: the rasterized wallpaper drawn again into its 896x1856 texture as an
    // app opened, its stripes by the path renderer -- 9 draws, 2 of them fetches, weighing 25 -- took 293 ms in sysmem,
    // a frame of a third of a second (logs/113822-run.log).
    static constexpr uint32_t kFetchWeight = 8;
    // Tiles for a pass that covers a large target this many times over, however few its draws, where a tile's draws do not
    // wait for idle (render::tileWaits off: the A650). A 1080 x 2400 layer costs 165 us in tiles there and 444 to 868 in
    // sysmem, a pass's load and store 250 to 1000: five plain layers took 1226 us in tiles and 2554 in sysmem (2026-12-30).
    static constexpr uint32_t kTileLayers = 2;
    uint32_t gmemWeight(uint32_t draws, uint32_t fetches) const {
        if ((gmemOff_ & kGmemFetchWeight) || fetches == 0) return draws;
        return std::max(draws + kFetchWeight * fetches, gmemMinDraws_);
    }
    // render::Options::gmemBinning for this buffer's draws besides each draw's own (either asks for it)
    void setGmemBinning(bool on) { gmemBinning_ = on; }
    // A wait for idle before each draw whose programs are not the ones the draw before it in the pass had, and before a
    // pass's first draw (render.cpp: draw). hakios 16.5's Mesa does the same on the A650 (fd6-syncprog.patch, boot-arg
    // metal_fd_sync_prog), where two draws of different programs in flight hung the GPU. On by default for the A650
    // alone (kSyncProgDefault); the plug-in's boot-arg metal_sync_prog= (arcturus_sync_prog=) sets it either way
#if !defined(ARCTURUS_ENGINE_CHIP) || ARCTURUS_ENGINE_CHIP == 650
    static constexpr bool kSyncProgDefault = true;
#else
    static constexpr bool kSyncProgDefault = false;
#endif
    void setSyncProg(bool on) { syncProg_ = on; syncProgWords_ = 0; }
    // ...only where one of the two draws has a program of more than WORDS words. In tiles the wait is replayed in every
    // tile, and CoreAnimation changes its (short) programs at nearly every draw: some thousands of waits a frame. The
    // programs that hung the GPU on 16.5 were long ones.
    void setSyncProgLong(uint32_t words) { syncProg_ = true; syncProgWords_ = words; }
    // every fragment texture the null texture (1x1, always in the texture cache): wrong pictures, but a draw's time then
    // says what its shader costs without its texture reads -- a measurement switch, as setGmemOff is a bisect's
    void setNullFsTextures(bool on) { nullFsTextures_ = on; }
    // why the last pass that could not be drawn in GMEM was not (gmemPlan's or gmemDrawOk's reason), empty when none was refused
    const std::string& gmemRefusal() const { return gmemWhy_; }
    // the words recorded so far (what the command processor will read)
    size_t streamWords() const { return stream_.words().size(); }
    size_t streamCapacity() const { return stream_.capacity(); }   // (words it holds room for: the queue's memory, takePass)
    std::vector<PassTime> passTimes() const;
    // why profiled pass I of a draw was drawn in sysmem ("" for a GMEM pass, or one not profiled); valid while the buffer lives
    const char* passSysmemWhy(size_t i) const { return i < profiled_.size() ? profiled_[i].sysmemWhy.c_str() : ""; }

private:
    friend class CommandQueue;
    explicit CommandBuffer(std::shared_ptr<CommandQueue> queue) : owner_(std::move(queue)), queue_(*owner_) {}
public:
    ~CommandBuffer();   // (its stamp buffers back to the queue: read until the last reader lets go, which is now)
private:
    bool fail(const std::string& why);
    bool skipRefused_ = false;
    Counts counts_;
    bool profile_ = false;
    std::unique_ptr<SubmitCost> cost_;
    bool counterPair_ = false;   // two additional slots bracket the entire stream, including unprofiled work
    std::shared_ptr<Buffer> perfStamps_;   // (setPerfCounters: each counter before, then each after)
    void perfStamp(bool end);
    bool tuning_ = false;     // setGmemTuned's (cleared by a failed stamp buffer too)
    struct PassDraw {
        uint32_t pass, index, fsWords, vertices, width, height;
        uint64_t selection;
        char name[49];
    };
    bool passLog_ = false, passLogOverflow_ = false, jobSummary_ = false;
    void logJob(uint32_t minUs, int (*emit)(const char*, void*), void* context) const;
    bool fetchLog_ = false;
    uint32_t logWidth_ = 0, logHeight_ = 0;
    std::vector<PassDraw> logDraws_;
    // Only the explicit cost trace allocates these. No retained texture or program pointers.
    struct PassCost {
        static constexpr unsigned kTop = 3;
        struct Ranked {
            PassDraw draw;
            uint64_t estimate;
            unsigned inputs, ubwc, surfaces;
        } top[kTop]{};
        uint64_t pixels = 0, estimate = 0, inputs = 0, ubwc = 0, surfaces = 0;
        unsigned kept = 0, attached = 0, compressed = 0, external = 0;
        unsigned load = 0, store = 0, clear = 0, resolve = 0;
        bool binned = false, conditional = false, continued = false;
    };
    bool logColour_ = false;
    struct ColourView {
        uint64_t id = 0;
        uint32_t alias = 0, format = 0, width = 0, height = 0, slot = 0;
        uint8_t tag = 0;
        bool surface = false;
    };
    struct ColourDraw { ColourView out, in; unsigned sampled = 0; };
    std::vector<ColourDraw> colours_;    // same order as logDraws_ when enabled
    std::vector<std::pair<bool, uint64_t>> backings_;
    bool logCost_ = false;
    std::vector<PassCost> logCosts_;
    void recordPassDraw(const Program&, const RenderPass&, const Draw&, const Bindings&, const Bindings&);
    struct Glass {
        struct Draw {
            std::string key;
            size_t at = 0, alt = 0;
            uint32_t pass = 0, index = 0, tiles = 0, slot = 0;
            std::shared_ptr<input_probe::Sample> sample;
            bool maySkip = false;
            uint64_t clip = 0;
        };
        struct Replay {
            size_t first, count, begin, end;
            uint64_t gpu;
            const uint32_t* body;
            size_t words;
            bool bin;
        };
        std::vector<Draw> draws;
        std::vector<Replay> replays;
        std::shared_ptr<Buffer> stamps;
        uint32_t nth = 0, window = 0, words = 0, slots = 0;
        bool inputs = false;
        unsigned samples = 0;
        uint64_t captureNs = 0, submitNs = 0;
        const char* reject = nullptr;
    };
    std::shared_ptr<samemap::Job> same_;
    void sameWrite(const Bo* bo);
    void sameAppend(CommandBuffer& other);
    void sameDraw(const Program&, const RenderPass&, const Draw&, const Bindings&, const Bindings&,
                  bool first, bool direct, bool safe);
    void sameSubmit(size_t words);
    void skipSubmit(std::vector<std::pair<uint32_t,uint32_t>>& runs);
    std::unique_ptr<Glass> glass_;
    void glassSys();
    void instrumentGlass();
    struct PassClock {
        enum Part : unsigned { Setup, Bin, Load, Draw, Store, Idle, Cache, Parts };
        struct Edge { size_t at; Part before; };
        struct Row {
            size_t begin = 0, end = 0;
            unsigned wfi = 0, clean = 0, invalidate = 0, wait = 0, ib = 0, conditional = 0;
            Part last = Setup;
            std::vector<Edge> edges;
        };
        unsigned nth, window;
        bool detail;
        size_t words = 0, slots = 0;
        const char* reject = "incomplete";
        std::vector<Row> rows;
        std::shared_ptr<Buffer> stamps;
    };

    std::unique_ptr<PassClock> passClock_;
    void instrumentPassClock();
    bool profileDraws_ = false;
    std::vector<DrawTime> drawsProfiled_;
    uint32_t timedDraws_ = 0;   // (drawsProfiled_ with stamps: the next one's slot)
    std::shared_ptr<Buffer> drawStamps_;
    void drawStamp(uint32_t slot);
    bool gmem_ = true;
    uint32_t gmemOff_ = 0;
    uint32_t staticsExclude_ = 0;
    uint32_t gmemMinDraws_ = 0;
    uint32_t gmemMaxTiles_ = 0;
    bool cover_ = false, coverPart_ = false;
    // (setCoverPart) a draw whose rectangle is to be read at the submit: SOLID it replaces all under it, ONE it is that
    // rectangle and nothing else, so it may go when a later solid one covers it. The first kMaxPlates of a large pass.
    struct Plate {
        uint32_t draw;
        bool solid, one;
        CoverGeometry from;
    };
    static constexpr size_t kMaxPlates = 48;
    std::vector<pm4::Packet> hidePlates(const std::vector<Plate>& plates, uint32_t gone, const std::vector<pm4::Packet>& packets) const;
    // a closed pass with such draws: its words (IB, or none: STREAM_), where each draw's packet is, and the draws
    struct LateCover {
        uint32_t* ib;
        std::vector<pm4::Packet> packets;
        std::vector<std::pair<uint32_t, CoverGeometry>> covers;
        std::vector<Plate> plates;
        size_t pass;
        // The draw packets may be in an IB. Loads are ALWAYS in stream_,
        // at word offsets which survive appending another pass or buffer.
        std::vector<pm4::Packet> loads;
    };
    std::vector<LateCover> late_;
    void noteShape(const Program& program, const RenderPass& pass, const Draw& d, const Bindings& vs);
    LateCover* noteCovers(const pm4::Stream& words, size_t at, uint32_t* ib, size_t base);
    bool gmemPrefix_ = false;
    bool gmemSplit_ = false, gmemSplit30_ = false;
    bool gmemHeavy_ = false, gmemNative_ = false, gmemGrid_ = false, gmemScroll_ = false, gmemSingle_ = false;
    ScrollStats scrollStats_;
    unsigned gridChanges_ = 0;
    struct HeavyChange { uint32_t peak, draws, fetches, tiles; };
    std::vector<HeavyChange> heavyChanges_;   // independent of profiling and its stamp limit
    bool gmemBinning_ = false;
    struct FrameClear {
        CoverGeometry from;
        size_t at = 0;
        bool direct = false;
        unsigned block = 0;
        pm4::Stream original;
    };
    bool clearAround_ = false;
    ClearAroundStats aroundStats_;
    std::vector<FrameClear> frames_;
    void clearAroundFirstDraw();
    bool smallTile_ = false;
    unsigned smallTileMax_ = 1, smallDrawMax_ = 1;
    // A small colour job left the CCU in GMEM mode. Its table
    // remains live for an explicit dependency on the resolve event.
    uint64_t smallResolve_ = 0;
    std::shared_ptr<Buffer> smallTarget_;
    bool syncProg_ = kSyncProgDefault;   // (setSyncProg)
    uint32_t syncProgWords_ = 0;         // (setSyncProgLong; 0: whatever the length)
    bool nullFsTextures_ = false;
    uint32_t gmemClears_ = 0, gmemClearWords_[kMaxColorOutputs][4] = {};   // (draw's, for the pass it opens)
    std::string gmemWhy_;
    std::unordered_map<uint64_t, uint32_t> ordinals_;   // passes opened so far into each kind of target
    std::vector<PassTime> profiled_;   // as recorded; us filled in by passTimes from the stamps
    std::shared_ptr<Buffer> profileStamps_;
    // the counter into stamp slot SLOT (two a pass: start, end), when profiling and there is room
    void stamp(uint32_t slot);
    void stampStart(PassKind kind, uint32_t width, uint32_t height);
    void stampEnd(size_t pass = ~size_t(0));   // (PASS: that one of the profiled, not the last)
    uint32_t skipped_ = 0;
    std::string lastSkipped_;
    // dispatch and dispatchIndirect: GROUPS, or (GROUPS null) the counts at OFFSET of ARGS
    bool dispatchAny(const Kernel& kernel, const uint32_t* groups, const Buffer* args, uint64_t offset, const uint32_t* local, const Bindings& bindings,
                     const uint32_t* immediates, const compute::Options& options);
    // the end of it, however it ends: the status, the handlers (which see that status), and only then the waiters
    void finish(Status s, bool recycle = true);
    // (each entry of uses_ that writes counts once in its Bo's writers, from here to the finish: finish, append, ~CommandBuffer)
    static void setWrites(BoUse& u) {
        if (!u.write) u.bo->addWriter();
        else u.repeated = true;
        u.write = true;
    }
    bool writersHeld_ = true;
    void dropWriters() {
        if (!writersHeld_) return;
        for (const BoUse& u : uses_) if (u.write) u.bo->dropWriter();
        writersHeld_ = false;
    }
    void use(const Buffer& b, bool write) {
        const Bo* bo = &b.bo();
        if (write && same_) sameWrite(bo);
        const size_t h = ((reinterpret_cast<uintptr_t>(bo) >> 5) & (kUseHash - 1)) & ~size_t(1);
        UseSlot& s0 = useHash_[h];
        if (s0.bo == bo && s0.idx < uses_.size() && uses_[s0.idx].bo == bo) {
            if (write) setWrites(uses_[s0.idx]);
        } else {
            UseSlot& s1 = useHash_[h + 1];
            if (s1.bo == bo && s1.idx < uses_.size() && uses_[s1.idx].bo == bo) {
                if (write) setWrites(uses_[s1.idx]);
            } else {
                const uint32_t idx = static_cast<uint32_t>(uses_.size());
                uses_.push_back(BoUse{bo, false});
                if (write) setWrites(uses_.back());
                UseSlot& dst = useHash_[h + ((useEvict_++) & 1)];
                dst.bo = bo;
                dst.idx = idx;
            }
        }
        if (write && b.discarded()) b.setDiscarded(false);   // (written: its contents defined again)
    }
    void clearCaches() {
        for (auto& p : keptBufCache_) p = nullptr;
        for (auto& p : keptAnyCache_) p = nullptr;
        for (auto& s : useHash_) s = UseSlot{};
        keptBufNext_ = 0;
        keptAnyNext_ = 0;
        useEvict_ = 0;
        hwInited_ = false;
        ccuSysmem_ = false;
        smallResolve_ = 0;
        smallTarget_.reset();
        dirtyCcu_.clear();
        needEndCcuFlush_ = false;
        nullTex_.reset();
        late_.clear();
    }
public:
    // What each register written in a pass holds, for appendDeduped: a draw writes some 500 of them and almost all
    // hold their value already, so each is looked up once, in an open-addressed table of its own (std::unordered_map's
    // find and insert, two lookups and a node a register, were most of a draw's 20 us of deduplication on the phone)
    class RegShadow {
    public:
        // whether REG held VALUE; it holds VALUE from now on
        bool hold(uint32_t reg, uint32_t value) {
            if (table_.empty() || 2 * (used_ + 1) > table_.size()) grow();
            const size_t mask = table_.size() - 1;
            // Include the bank in the index even with 1024 buckets. With only
            // the low bits, xx00 in every fourth bank starts at the same slot.
            for (size_t i = ((reg ^ (reg >> 7)) * 2654435761u) & mask;; i = (i + 1) & mask) {
                Entry& e = table_[i];
                if (e.key == reg) {
                    const bool same = e.value == value;
                    e.value = value;
                    return same;
                }
                if (e.key == kEmpty) {
                    e.key = reg;
                    e.value = value;
                    used_++;
                    return false;
                }
            }
        }
        void clear() {
            // A vacant entry's value is never consulted. Clear in one contiguous fill.
            if (used_) std::fill(table_.begin(), table_.end(), Entry{kEmpty, kEmpty});
            used_ = 0;
            program.clear();
        }
        // the last draw's program part (render.cpp: programPart) -- HLSQ_INVALIDATE_CMD, the stages' configuration and
        // program registers, the code's preloads --, its words: a draw of the same program leaves it out
        std::vector<uint32_t> program;
    private:
        static constexpr uint32_t kEmpty = ~0u;
        struct Entry { uint32_t key, value; };
        void grow() {
            std::vector<Entry> old = std::move(table_);
            table_.assign(std::max<size_t>(1024, old.size() * 2), Entry{kEmpty, 0});
            used_ = 0;
            for (const Entry& e : old) {
                if (e.key != kEmpty) hold(e.key, e.value);
            }
        }
        std::vector<Entry> table_;
        size_t used_ = 0;
    };

private:
    // the pass draws are joining (render.cpp: draw), closed by its tail before anything else is recorded or it is submitted
    struct OpenPass {
        size_t clearFrame = ~size_t(0);
        RenderPass pass;
        render::Options options;
        uint64_t table;   // the GPU address of the pass's table: a piece (below), kept by the command buffer
        RegShadow regs;   // what each register written in the pass holds (render.cpp: appendDeduped)
        std::vector<uint8_t> staticKey;   // what decided the last draw's program-and-pass state (render.cpp: draw)
        // A pass drawn in GMEM (gmemPlan and every draw gmemDrawOk) is recorded rather than streamed: its draws gather
        // in BODIES, deduplicated among themselves from nothing (BODY_REGS) since each tile replays them after the
        // tile's own register writes, and closePass puts them in the tiles.
        bool gmem = false;
        // Offsets point just past the pass head, never into the preceding pass.
        size_t coverBegin = 0, coverSys = 0;
        uint32_t dead = 0, known = 0, full = 0, veto = 0;
        // the draws that write [i][0] and read [i][1] attachment i + 1, the ones whose bins cut a pass into more tiles, and
        // their area together (frP: att)
        Span spans[2][2];
        uint32_t wide[4] = {~0u, ~0u, 0, 0};
        bool solidHead = false;  // direct 3D clear, still in the CCU
        size_t sameStart = 0, sameIdx = ~size_t(0);
        bool sameFull = false;
        bool smallTile = false, sameCcu = false, smallReplay = true;
        uint64_t precedingResolve = 0;
        bool coverUnsafe = false, overwrite = false;
        std::vector<std::pair<uint32_t, CoverGeometry>> covers;   // opaque draws whose rectangle is to be read at the submit
        std::vector<Plate> plates;
        bool wantsLate() const { return !covers.empty() || plates.size() > 1; }
        render::GmemPlan plan;
        // Only for the native grid trial. Draw tables are private, unsubmitted
        // pieces owned by this command buffer until after its fence.
        struct Pitch { uint8_t* word; uint32_t bpp; };
        std::vector<Pitch> pitches;
        // The optional sysmem copy may be abandoned as soon as a second fetch arrives.
        bool single = false, singleExtra = false;
        // A proposed IB boundary, not a commitment to spill. The complete
        // sequence can still run as one IB if any later draw needs aux.
        struct Split {
            bool watch = false;
            const char* veto = nullptr;
            uint32_t last = 0, cut = 0, hints = 0, written = 0, read = 0;
            size_t words = 0;
            uint32_t first[4] = {}, rest[4] = {~0u, ~0u, 0, 0};
        } split;
        bool canRefit = false;
        uint64_t strips = 0, compact = 0;   // sum of clipped draw rectangles in each 30-bin grid
        pm4::Stream bodies;
        RegShadow bodyRegs;
        // what the draws touch: the render area (X0 Y0 X1 Y1, the union of render::drawArea's) and the attachments they
        // write and read (a framebuffer fetch), as masks -- what closePass tiles, loads and stores
        uint32_t area[4] = {~0u, ~0u, 0, 0};
        uint64_t covered = 0;      // ...and the sum of theirs, in pixels (kTileLayers)
        // (setPassMerge) left open once while other passes were recorded, and how many; the memory its draws read; its
        // attachments, held until it is written out: its encoder may be gone by then
        bool parked = false;
        size_t producerStart = 0;
        bool maskCandidate = false;
        bool button = false;       // eligible native MRT target, independent of its eventual route
        MergeDetail pinDetail;
        MergePin pinned = kPinFree;      // first reason this pass cannot move
        uint32_t passed = 0;
        std::vector<std::pair<const Buffer*, uint32_t>> reads;
        std::vector<std::shared_ptr<const Texture>> held;
        uint32_t written = 0, read = 0;
        // closed for a draw the tiles cannot replay, and the same pass going on in sysmem after it: what the tiles wrote
        // is stored whatever the store action, as the rest of the pass draws on over it (a DontCare or memoryless
        // attachment is undefined after the pass, not in the middle of it: CoreAnimation's path mask)
        bool goesOn = false;
        // Both ways at once (setGmemMinDraws): the draws gathered for tiles in BODIES and, beside them, as a sysmem pass in
        // SYS_STREAM (its head included, deduplicated through REGS), the GMEM head held in HEAD_GMEM; closePass takes the
        // one the pass's draws call for, now that they are known
        bool dual = false;
        uint32_t heavyPeak = 0;    // nonzero when history alone would have selected sysmem
        pm4::Stream sysStream, headGmem;
        uint32_t clears = 0;        // the attachments a GMEM pass clears in its tiles (render::gmemClearWords), and their words
        uint32_t clearWords[kMaxColorOutputs][4] = {};
        uint64_t kind = 0;          // render::tuneKeyOf the pass and its ordinal in the buffer among passes of that kind
        uint32_t ordinal = 0, draws = 0;
        size_t tuneIdx = ~size_t(0); // index in profiled_ so closePass updates tuneKey to the actual closed tier
        bool promoted = false;      // GMEM by what its like cost (CommandQueue::likeVerdict), its draws under the bar or not
        uint32_t prefixDraws = 0;   // consecutive leading GMEM draws recorded without raster ordering
        uint32_t fetches = 0;       // its draws that read their attachments (a framebuffer fetch): gmemWeight
        uint32_t barriers = 0;      // ...those that had the fetch barrier (render.cpp:1709): in tiles a run's first, in sysmem each
        uint32_t missed = 0;        // attachments a draw needed that the plan had no bin for (GmemPlan::unplanned): it ended here
        uint32_t undefined = 0;     // attachments whose memory was undefined as the pass opened (Buffer::discarded): not loaded
        // A pass in tiles: each draw's state in draw-state groups (render.cpp: appendGrouped) rather than inline -- the
        // command processor runs a group only for a draw it draws, so a tile reads a draw that misses it as a
        // CP_SET_DRAW_STATE of a few words and the draw, not as its hundred-odd words of registers and loads. For each
        // group: what each of its registers holds in the pass (sorted by register), and the words it was last set to.
        struct DrawGroup {
            std::vector<uint32_t> regs, values;
            std::vector<uint32_t> last;
            // the words the draw before wrote into this group (appendGrouped): the same again, the group's contents are
            // the same as when last set, and it is neither built nor compared again
            std::vector<uint32_t> lastSeg;
            // where the register after the last one held is (appendGrouped's hold): draws write theirs in the same order
            // each time, so the next register is most often there, without a search
            size_t hint = 0;
        };
        static constexpr uint32_t kDrawGroups = 7;
        DrawGroup groups[kDrawGroups];
        // (appendGrouped) the encoding thread's copy of the groups' registers this pass's entries in it are marked with:
        // a register packet whose values all stand there already is left out of the draw's words
        const void* groupMirror = nullptr;
        uint64_t groupGen = 0;
        bool grouped = false;       // its draws went into groups (closePass: the groups put away after the tiles)
        // (grouped) the state the draws' programs and the pass alone decide, each kind a draw-state group of its own, built
        // once a pass (render::encodeInPass's STATICS): by its draws' static key (CommandBuffer::draw) and a hash of it,
        // where its words are and how many; and the one set last (its address; 0 for none, or after a packet that made
        // the groups be set again)
        struct StaticGroup {
            uint64_t hash;
            std::vector<uint8_t> key;
            uint64_t gpu;
            uint32_t words;
            std::vector<uint32_t> copy;   // (kGmemVerifyStatics alone: the words, for the comparison)
            uintptr_t cpu = 0;            // (where the words are, write-combined: kGmemStaticsNewCopy's bisect reads them)
            uint64_t lastCopy = 0;        // (kGmemStaticsNewCopy: the copy set last)
        };
        std::vector<StaticGroup> statics;
        int lastStaticIdx = -1;
        uint64_t staticSet = 0;
        bool nonStatic = false;     // a draw of the pass went into the groups by register: no static group after it (render.cpp)
        uint64_t barrierWord = 0;
        unsigned bufferStages = 0;   // accesses since the last full cache barrier
        bool bufferStores = false;
        bool lastFetched = false;   // the last draw read its attachments (render::encodeInPass's AFTER_FETCH for the next)
        bool wroteSsbo = false;     // a shader wrote via UCHE/stib (needs CACHE_FLUSH_TS on close even before commit)
        uint64_t lastVsProgram = 0, lastFsProgram = 0;   // the last draw's programs, by address (setSyncProg)
        uint32_t lastProgramWords = 0;                   // the longer of them (setSyncProgLong)
    };
    void markSplit(const Program&, const Draw&, uint32_t needs, const Bindings&, const Bindings&);
    void closePass(bool flushCache = false);
    // a draw's words onto a pass in tiles with its state in draw-state groups (render.cpp; OpenPass::DrawGroup)
    // (a draw's static state for appendGrouped: the place of its group in the pass's statics, or -1 and its words to make
    // one of, with its key and the key's hash)
    struct StaticUse {
        int found;
        const pm4::Stream* words;
        const std::vector<uint8_t>* key;
        uint64_t hash;
    };
    bool appendGrouped(pm4::Stream& to, const pm4::Stream& from, const StaticUse* statics = nullptr);
    // A pass's record, the one closed last kept with its streams' and shadows' memory for the next pass of this buffer:
    // made anew for every pass, its streams grew from nothing to a pass's size each time, and the frees of the large ones
    // went back to the system -- madvise was 8-13% of the window server's time inside draw calls (metal_fps=sample,
    // logs/204443-run.log)
    std::unique_ptr<OpenPass> takePass();
    void retirePass();
    std::unique_ptr<OpenPass> sparePass_;
    // (setPassMerge) the pass left open while others are recorded, and whether a pass meets one: shares memory with it so
    // that their order matters. PARK: OPEN_ becomes it, unless it cannot wait.
    static constexpr uint32_t kMostPassed = 6;
    bool passMerge_ = false;
    MergeStats merge_;
    bool mergeRename_ = false;
    struct MaskVersion {
        std::shared_ptr<const Texture> source;
        size_t begin, end;
        std::vector<uint8_t*> slots;
    };
    struct MaskMove {
        std::shared_ptr<Texture> temp;
        size_t version;
        size_t pos[4];
    };
    std::vector<MaskVersion> versions_;
    void maskReads(const Program&, const Draw&, const Bindings&, const Bindings&, uint8_t*);
    bool planMove(const Texture&, MaskMove&);
    void moveMask(OpenPass&, MaskMove&);
    std::unique_ptr<OpenPass> parked_;
    bool meets(const OpenPass& p, const RenderPass& pass, const Program& program, const Draw& d, const Bindings& vs, const Bindings& fs, bool* maskWar = nullptr);
    bool park(const RenderPass& pass, const Program& program, const Draw& d, const Bindings& vs, const Bindings& fs, MaskMove& move);
    void useAttachments(const RenderPass& pass);
    std::unique_ptr<OpenPass> open_;
    // A piece of a larger buffer, for a draw's or a dispatch's table and a program's words. A buffer of its own for each
    // was three requests to the kernel for every draw, which on the phone cost about 200 us a draw (probe 9r) while the
    // GPU spent 3 us on it. A piece is the command buffer's: written once, used for writing, kept until completion.
    struct Piece {
        std::shared_ptr<Buffer> buffer;
        uint64_t offset = 0;
        uint64_t gpuAddress() const { return buffer->gpuAddress() + offset; }
        uint8_t* contents() const { return static_cast<uint8_t*>(buffer->contents()) + offset; }
    };
    bool smallClearHead(pm4::Stream&, const RenderPass&, const Piece&, const render::Options&, bool trimZ);
    bool piece(uint64_t bytes, Piece* out, std::string* why, bool zero = true);
    std::shared_ptr<Buffer> slab_;
    // ...and the draw-state groups' own (appendGrouped): small and many, kept apart from the tables and uploads so that
    // where those lie does not depend on whether a pass's state went into groups
    std::shared_ptr<Buffer> groupSlab_;
    uint64_t groupSlabUsed_ = 0;
    bool hwInited_ = false;
    bool ccuSysmem_ = false;
    bool needEndCcuFlush_ = false;
    std::vector<const Buffer*> dirtyCcu_;
    std::shared_ptr<Texture> nullTex_;
    bool groupPiece(uint64_t bytes, Piece* out, std::string* why);
    uint64_t slabUsed_ = 0;
    std::vector<std::shared_ptr<Buffer>> slabs_;   // every slab this buffer took, given back to the queue when it is done
    // A program's words where they are already in this command buffer, so that every draw with the program does not
    // upload them again. Found by the caller's pointer, but taken only when the words still look the same: the pointer
    // is the caller's to free and reuse. They are compared at every 64th word and the last, not all: the whole compare,
    // once a draw, was 7-10 us of a draw's 50 on the phone, and CoreAnimation's uber shader is 31 000 words. (The copy
    // compared is a CPU one: reading the piece back is uncached memory.)
    struct Uploaded {
        std::vector<uint32_t> words;
        uint64_t gpuAddress;
    };
    // the GPU address of K's words in this buffer, uploading them when they are not there; 0 with *WHY when out of memory
    uint64_t programAddress(const Kernel& k, std::string* why);
    std::unordered_multimap<const uint32_t*, Uploaded> uploaded_;

    // The queue, kept alive by every command buffer of it: the last reference to a queue may go inside a completed
    // handler (the plug-in's command buffer releasing its queue there), and the buffer still gives its memory back to
    // the queue after that. Let go (by the waiter, under the queue's lock) when the buffer is quarantined: the queue
    // holds those for its life, and the two holding each other would outlive everyone.
    std::shared_ptr<CommandQueue> owner_;
    CommandQueue& queue_;
    std::atomic<Status> status_{kNotEnqueued};
    bool fenceTimedOut_ = false;
    std::string error_;
    pm4::Stream stream_;
    // a draw's own words before they join the pass (render.cpp: draw), kept from one draw to the next: made anew for
    // every draw, each grew from nothing a word at a time -- nine allocations for a draw's 350 words, and the phone's
    // allocator hands large frees back to the system (madvise), which the samples of a draw call showed beside them
    pm4::Stream drawBody_, drawBodySys_;
    static constexpr size_t kKeepCache = 16;
    static constexpr size_t kUseHash = 128;
    const Buffer* keptBufCache_[kKeepCache]{};
    const void* keptAnyCache_[kKeepCache]{};
    size_t keptBufNext_ = 0, keptAnyNext_ = 0;
    uint32_t useEvict_ = 0;
    struct UseSlot { const Bo* bo = nullptr; uint32_t idx = 0; };
    UseSlot useHash_[kUseHash]{};
    std::vector<BoUse> uses_;
    struct UploadReads {
        std::shared_ptr<Buffer> source;
        std::vector<size_t> words;
    };
    std::vector<UploadReads> uploads_;
    bool recordUpload(const Buffer& b, size_t word);
    bool resolveUploads(uint32_t* dst, const std::vector<uint32_t>& words);
    std::vector<std::shared_ptr<const Buffer>> kept_;   // the buffers it uses stay alive until it completes
    std::vector<std::shared_ptr<const void>> keptAny_;
    std::vector<std::function<void(CommandBuffer&)>> handlers_;
    std::mutex lock_;
    std::condition_variable done_;
    bool finished_ = false;                             // (under lock_) the handlers have run: waitUntilCompleted returns
    uint32_t fence_ = 0;
public:
    uint32_t fenceNumber() const { return fence_; }   // its submission's, once committed (0 before; metal_canary)
private:
    uint64_t faultsAtCommit_ = 0;                       // legacy drivers only, for conservative reset detection
    std::unique_ptr<Bo> commands_;
    int64_t committedAt_ = 0, completedAt_ = 0;
    HostTimes hostTimes_{};
    DeviceTimes deviceTimes_{};
};

// Pair the 19.2 MHz counter with uptime observations on one queue's serial waiter.
// Independent queues can execute concurrently. Never use one queue to order another.
class QueueClock {
public:
    CommandBuffer::DeviceTimes observe(CommandBuffer::HostTimes host, uint64_t start, uint64_t end);
private:
    uint64_t tick_ = 0, uptime_ = 0, previous_ = 0;
};

// A measuring program's record of what it sends (metal_dump, ArcFetch alone): each command buffer's words, the buffers
// they call and their draw-state groups, one line of hexadecimal at a time. Off: a null pointer looked at once a commit.
inline void (*streamDump)(const char* line) = nullptr;
void dumpStream(const std::vector<BoUse>& uses, uint64_t at, const uint32_t* words, uint64_t count, unsigned depth, unsigned tag);

class CommandQueue : public std::enable_shared_from_this<CommandQueue> {
public:
    // a queue of its own with the driver; nullptr with *why when the driver has none to give. Shared: each of its
    // command buffers holds it too, so it lives until the caller and its last command buffer have let go of it.
    static std::shared_ptr<CommandQueue> make(Gpu& gpu, std::string* why);
    ~CommandQueue();

    std::shared_ptr<CommandBuffer> commandBuffer();
    // CommandBuffer::setGmem for every command buffer made from now on (on by default, as each buffer's own is): the
    // probe's --no-gmem, so that a session on a new chip draws in sysmem alone until it asks for tiles
    void setGmemDefault(bool on) { gmemDefault_.store(on, std::memory_order_relaxed); }
    // CommandBuffer::setSyncProg for every command buffer made from now on (CommandBuffer::kSyncProgDefault until it is
    // set): the probe's --sync-prog=0 and =1, the same session with the waits and without
    void setSyncProgDefault(bool on) { syncProgDefault_.store(on, std::memory_order_relaxed); }
    // the number of command buffers held in quarantine: ones whose wait timed out with the GPU neither finishing nor
    // reset, their memory never reused (for tests and diagnostics)
    size_t quarantinedCount();
    Gpu& gpu() { return gpu_; }
    // whether the GPU has passed submission FENCE of this queue, now, without waiting (metal_canary)
    bool fencePassed(uint32_t fence) { return fence != 0 && gpu_.wait(id_, fence, 0) == 0; }
    // the buffers kept for command streams, idle (to see that they are given back and used again)
    size_t idleCommandBuffers();
    // What a draw binds at the slot the front end reserves for Metal's null texture (Kernel: KernelTexture::isNull): a
    // 1x1 RGBA8Unorm texture of zeros, made at the first ask, the same for every draw of the queue. Zero is an
    // assumption, not a reading -- nothing reachable says what Apple's null texture samples as (nir_air.h) -- and this
    // is the one place it lives; a probe may write the texel to see which instructions read it. nullptr with *why.
    std::shared_ptr<Texture> nullTexture(std::string* why);
    // Private memory for a stage that wants BYTES a fiber in the PERWAVE layout: one buffer for every program of the
    // queue, as turnip keeps one a device (tu_setup_pvtmem, tu_shader.cc:2132-2190) -- a buffer a pipeline is 4 MiB for
    // 512 bytes a fiber on this GPU -- grown to the next power of two when a program wants more. A grown-out buffer is
    // kept as long as the queue: a draw recorded against it may still be in flight. The buffer and *OUT its layout;
    // nullptr with *why.
    std::shared_ptr<Buffer> privateMemory(uint32_t bytes, bool perWave, PrivateMemory* out, std::string* why);
    // GMEM or sysmem for a pass into the target at KEY (its memory's address), by what the GPU spent on such passes:
    // each mode's time kept as a running average from the passes' own counter stamps (tuned), the cheaper one taken,
    // the other tried again now and then, sysmem tried first and GMEM next -- turnip's autotune, by time instead of samples.
    // GMEM is no gain for a pass that touches a corner of the screen (its tiles load and store the whole target: 23
    // draws of CoreAnimation took 5 ms so, 0.1 ms in sysmem), nor for one of framebuffer fetches (the texture unit
    // reads GMEM at a quarter of the rate it reads memory: probe "full-screen cost").
    // the visibility streams' memory binned GMEM passes share (render::vscBytes): one is enough, the GPU running one
    // submission at a time and each pass's binning before its tiles; nullptr with *why
    std::shared_ptr<Buffer> vscBuffer(std::string* why);
    // K's words in a buffer of their own, made the first time a command buffer of this queue draws with them and kept
    // for the next: copying them into each command buffer was most of a draw's first cost (CoreAnimation's uber shader is
    // 124 KB, into write-combined memory). Found by the words' pointer and taken only when every word is the same -- a
    // freed program's pointer may come back with other words, and then its entry goes. nullptr with *why.
    std::shared_ptr<Buffer> programBuffer(const Kernel& k, std::string* why);
    // A slab for draw tables (CommandBuffer::piece): one a completed command buffer gave back, zeroed as a new one comes,
    // or a new one. The kernel's making of a 256 KB buffer, once every 32 draws, was most of a draw's CPU time on the
    // phone (40 us a draw on a fast core, where the same encoding on the host takes 5).
    std::shared_ptr<Buffer> takeSlab(uint64_t bytes, std::string* why, bool zero = true);
    void giveSlabs(std::vector<std::shared_ptr<Buffer>>* slabs);
    // ...and any other buffer a command buffer makes for itself (a large piece, its counter stamps): BYTES rounded up to
    // a power of two from 4 KB, zeroed unless zero=false; given back the same way, 64 MB of them kept at most
    std::shared_ptr<Buffer> takeBuffer(uint64_t bytes, std::string* why, bool zero = true);
    void giveBuffer(std::shared_ptr<Buffer> b);
    // whether GMEM passes may still be binned: no pass's visibility streams have overrun their pitch (render::kVscOverflowAt,
    // read by checkVsc once a buffer with a binned pass has completed)
    bool binningOk() const { return !vscOverflowed_.load(); }
    void checkVsc();
    bool preferGmem(uint64_t key);
    void tuned(uint64_t key, bool gmem, double us);
    // What the GPU's times of a pass's like say beyond its draws (setGmemMinDraws' bar): +1 GMEM -- its like measured
    // cheaper in tiles, or heavy in sysmem (kHeavySysmemUs on average) and never tried in tiles, which this time does;
    // 0 nothing: the draws decide. The bar counts draws, not what they cover: backboardd's passes over Maps, a handful of
    // full-screen layers each, took 7 to 9 ms in sysmem (every layer read and written through memory) and stayed there.
    // The dearer mode is tried again every kLikeRetry-th time, what a pass costs drifting.
    // LAYERS (lastLayers): two or more, and tiles are tried first, sysmem on every 16th time until it has its two times.
    int likeVerdict(uint64_t key, uint32_t layers = 0);
    static constexpr double kHeavySysmemUs = 2000;
    static constexpr uint32_t kLikeRetry = 32;
    // What tells passes into one kind of target apart: the draws the pass at that place in a command buffer (the Nth into
    // this kind of target) had the last time, which preferGmem's key takes in as a class (a frame of CoreAnimation is
    // the same passes in the same order as the one before it, light or heavy). 0 when not seen yet.
    uint32_t lastDraws(uint64_t kind, uint32_t ordinal);
    // ...and the most it had in the times since its peak, the peak let go after 16 times below it: a pass that is heavy
    // only now and then (CoreAnimation's: light frames between the heavy ones of an animation) counts as heavy
    uint32_t peakDraws(uint64_t kind, uint32_t ordinal);
    void noteDraws(uint64_t kind, uint32_t ordinal, uint32_t draws);
    // ...and how many times over its draws' scissors covered its render area (CommandBuffer::kTileLayers)
    uint32_t lastLayers(uint64_t kind, uint32_t ordinal);
    void noteLayers(uint64_t kind, uint32_t ordinal, uint32_t layers);
    // ...and the attachments it touched (a mask) in any of its last kLikelyTimes times drawn for tiles: those its GMEM is
    // shared among as it opens (render::gmemPlan's LIKELY). ~0u when not seen yet: all of them. An attachment touched
    // now and then keeps its bin, and one touched for the first time ends its pass there once (GmemPlan::unplanned).
    static constexpr uint32_t kLikelyTimes = 8;
    // Each bit is a predicted cut. Consider both draw tiers at open,
    // then check the actual tier and last auxiliary use at close.
    uint32_t splitHints(uint64_t kind, uint32_t ordinal);
    bool acceptSplit(uint64_t kind, uint32_t ordinal, uint32_t draws, uint32_t last);
    uint32_t likelyTouched(uint64_t kind, uint32_t ordinal);
    void noteTouched(uint64_t kind, uint32_t ordinal, uint32_t touched);


private:
    friend class CommandBuffer;
    CommandQueue(Gpu& gpu, uint32_t id) : hold_(gpu), gpu_(gpu), id_(id) {}
    void submit(std::shared_ptr<CommandBuffer> cb);
    void waiter(const std::shared_ptr<bool>& orphaned);
    std::unique_ptr<Bo> takeCommandBo(size_t bytes, int* error);

    Gpu::QueueHold hold_;   // first: let go after every other member, the last of them to touch the Gpu
    Gpu& gpu_;
    std::shared_ptr<Texture> null_;   // (under lock_) nullTexture's
    std::shared_ptr<Buffer> vsc_;     // (under lock_) vscBuffer's
    // (under poolLock_, a lock of its own: a command buffer gives its stamps back as it is destroyed, which can be under
    // lock_ -- the queue letting go of the last one in flight -- and lock_ there was the window server hung at boot)
    std::mutex maskLock_;
    std::vector<std::shared_ptr<Texture>> masks_;
    std::shared_ptr<Texture> takeMask(const Texture& source);
    std::mutex poolLock_;
    std::unordered_map<uint64_t, std::vector<std::shared_ptr<Buffer>>> freeBuffers_;   // by size: giveSlabs', giveBuffer's
    uint64_t freeBytes_ = 0;
    struct Resident { std::vector<uint32_t> words; std::shared_ptr<Buffer> buffer; };
    std::unordered_multimap<const uint32_t*, Resident> resident_;   // (under lock_) programBuffer's
    uint64_t residentBytes_ = 0;
    std::atomic<bool> vscOverflowed_{false};
    std::atomic<bool> gmemDefault_{true};   // (setGmemDefault)
    std::atomic<bool> syncProgDefault_{CommandBuffer::kSyncProgDefault};   // (setSyncProgDefault)
    std::vector<std::shared_ptr<Buffer>> private_[2];   // (under lock_) privateMemory's, by layout, the last the current one
    uint32_t privatePerFiber_[2] = {0, 0};
    uint32_t id_;
    std::mutex order_;   // submit() alone, before lock_ and over the kernel's call: commits one at a time, in order
    std::mutex lock_;    // never held over a call that may sleep for the GPU
    std::shared_ptr<samemap::Window> sameWindows_[2];
    std::shared_ptr<samemap::Cache> sameCache_;
    uint64_t sameSerial_ = 0;
    struct Tune { double us[2] = {0, 0}; uint32_t runs[2] = {0, 0}; uint32_t passes = 0; };
    std::unordered_map<uint64_t, Tune> tune_;   // (under lock_) preferGmem's, by target
    std::unordered_map<uint64_t, uint32_t> lastDraws_;   // (under lock_) noteDraws', by kind and ordinal
    std::unordered_map<uint64_t, uint32_t> lastLayers_;  // (under lock_) noteLayers'
    struct Peak { uint32_t draws = 0, below = 0; };
    std::unordered_map<uint64_t, Peak> peakDraws_;        // (under lock_) noteDraws' too: peakDraws'
    // (under lock_) noteTouched's, by kind and ordinal: how many times noted, and for each attachment the count at the
    // last time it was touched (0: never)
    struct Touched { uint32_t times = 0; uint32_t at[kMaxColorOutputs] = {}; };
    std::unordered_map<uint64_t, Touched> touched_;
    struct SplitHistory {
        struct Tier { uint32_t last = 0, repeats = 0; } tier[2]; // [96,128), [128,+)
    };
    std::unordered_map<uint64_t, SplitHistory> splits_;
    std::condition_variable changed_;
    std::deque<std::shared_ptr<CommandBuffer>> inFlight_;
    QueueClock clock_;   // used by waiter() only
    // (under lock_) command buffers whose wait timed out with the GPU neither finishing nor reset: it may still be
    // reading their memory, so they are held here for the queue's life -- never freed, never returned to a pool
    std::vector<std::shared_ptr<CommandBuffer>> quarantined_;
    std::vector<std::unique_ptr<Bo>> idle_;
    // (under lock_) command buffers' streams' memory, given back at submit for the next command buffer (pm4::Stream::release)
    std::vector<std::vector<uint32_t>> spareStreams_;
    bool quit_ = false;
    // set by the destructor when it runs on the waiter's own thread (the last reference let go there), which it cannot
    // join: the thread is detached and the waiter, which holds this flag and not the queue, returns at once
    std::shared_ptr<bool> orphaned_ = std::make_shared<bool>(false);
    std::thread thread_;
};

}  // namespace arcturus::engine
