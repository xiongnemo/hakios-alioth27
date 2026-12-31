// The GPU as the kernel's driver (HakiosGPU, drivers/gpu/hakios.gpu.cpp in hakios) offers it: Linux's msm DRM requests
// (include/uapi/drm/msm_drm.h), each one a call of the driver's IOKit user client whose selector is the request's
// number and whose structure goes in and comes back as it is. freedreno reaches the same driver the same way, through
// hakios's stand-in for libdrm (tools/mesa/hakios-drm); this is the Metal driver's own way there, without Mesa.
//
// What it does: buffers (GEM objects) with their GPU address and a CPU mapping, submissions of command streams, and
// waits on the fences the driver hands back. The Transport under it is the only part that knows IOKit, so that the
// rest is tested on any machine against a fake GPU (fake_gpu.hpp).
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace arcturus::engine {

// --- the requests, as the kernel's driver numbers and lays them out ---------------------------------------------------

enum Request : uint32_t {
    kGemClose = 0x09,
    kGetParam = 0x40,
    kGemNew = 0x42,
    kGemInfo = 0x43,
    kGemCpuPrep = 0x44,
    kGemCpuFini = 0x45,
    kGemSubmit = 0x46,
    kWaitFence = 0x47,
    kSubmitQueueNew = 0x4a,
    kSubmitQueueClose = 0x4b,
    kHakiosScanout = 0x78,  // pre-allocation hello on backboardd's own connection
    kHakiosShot = 0x79,      // on-demand, one request at a time, on a dedicated backboardd connection
    kHakiosHost = 0x7c,      // hakios's own (BoardGPU.cpp hostBuffer): pages of the caller's own memory as a buffer
    kHakiosSurface = 0x7e,   // hakios's own (hakios.gpu.cpp surfaceBuffer): an IOSurface's memory as a buffer, by the surface's ID
};

struct MsmTimespec { int64_t seconds, nanoseconds; };
struct MsmParam { uint32_t pipe, param; uint64_t value; uint32_t len, pad; };
struct MsmGemNew { uint64_t size; uint32_t flags, handle; };
struct MsmGemInfo { uint32_t handle, info; uint64_t value; uint32_t len, pad; };
struct MsmGemCpuPrep { uint32_t handle, op; MsmTimespec timeout; };
struct MsmGemCpuFini { uint32_t handle; };
struct MsmSubmitCmd { uint32_t type, submit_idx, submit_offset, size, pad, nr_relocs; uint64_t relocs; };
struct MsmSubmitBo { uint32_t flags, handle; uint64_t presumed; };
struct MsmGemSubmit {
    uint32_t flags, fence, nr_bos, nr_cmds;
    uint64_t bos, cmds;
    int32_t fence_fd;
    uint32_t queueid;
    uint64_t in_syncobjs, out_syncobjs;
    uint32_t nr_in_syncobjs, nr_out_syncobjs, syncobj_stride, pad;
};
struct MsmWaitFence { uint32_t fence, flags; MsmTimespec timeout; uint32_t queueid; };
struct MsmSubmitQueue { uint32_t flags, prio, id; };
struct DrmGemClose { uint32_t handle, pad; };
// struct hakios_surface (hakios.gpu.cpp): SURFACE the IOSurface's ID in; HANDLE kHakiosDescribe for a description alone,
// else back the buffer (the same handle again while this client holds the surface's buffer); SIZE the buffer's bytes
// (whole pages), OFFSET where the pixels start in it, ROW_BYTES, and the surface's WIDTH, HEIGHT, PIXEL_FORMAT (a
// FourCC, 'BGRA' and so on) and PLANES
struct HakiosSurface { uint32_t surface, handle; uint64_t size; uint32_t offset, rowBytes, width, height, pixelFormat, planes; };
constexpr uint32_t kHakiosDescribe = 0xffffffffu;
// BoardGPU accepts this input HANDLE only as a capability. The output
// PLANES tag is the kernel's decision for this particular allocation.
// Untagged imports remain linear even with the experiment enabled.
constexpr uint32_t kHakiosCanScanoutUbwc = 0x55425731u;
constexpr uint32_t kHakiosScanoutUbwc = 0x80000000u;
struct HakiosShot { uint64_t ticket; uint32_t op, sid, handle, fence; };
static_assert(sizeof(HakiosShot) == 24, "BoardGPU screenshot ABI");
// struct hakios_host (BoardGPU.cpp): BYTES of the caller's memory from ADDRESS (on a 4 KB page) in, the buffer's HANDLE back.
// The kernel wires the pages for as long as the buffer is there and pushes them out of the cache at every submission
// that names it. FLAGS: kBoGpuReadOnly or 0.
struct HakiosHost { uint64_t address, bytes; uint32_t handle, flags; };

static_assert(sizeof(MsmParam) == 24 && sizeof(MsmGemNew) == 16 && sizeof(MsmGemInfo) == 24, "msm_drm.h layout");
static_assert(sizeof(MsmSubmitCmd) == 32 && sizeof(MsmSubmitBo) == 16 && sizeof(MsmGemSubmit) == 72, "msm_drm.h layout");
static_assert(sizeof(MsmWaitFence) == 32, "msm_drm.h layout");
static_assert(sizeof(HakiosSurface) == 40 && sizeof(HakiosHost) == 24, "hakios.gpu.cpp layout");

// what the kernel says of an IOSurface whose memory became a buffer
struct SurfaceInfo {
    uint64_t size = 0;
    uint32_t offset = 0, rowBytes = 0, width = 0, height = 0, pixelFormat = 0, planes = 0;
};

// GET_PARAM's numbers (msm_drm.h's MSM_PARAM_*), the ones the kernel answers. GPU_ID is 0 there: the chip id says
// what the GPU is, 0x06030500 (dt qcom,chipid, an A635-family part, "Adreno 7c+ Gen 3" to Mesa) with the phone's
// speed bin in the word above it. FAULTS counts resets globally. Only legacy kernels require a conservative
// cross-check of that count to detect fences retired by a reset.
enum : uint32_t {
    kPipe3D = 1,
    kParamGpuId = 1,
    kParamGmemSize = 2,
    kParamChipId = 3,
    kParamMaxFreq = 4,
    kParamTimestamp = 5,
    kParamGmemBase = 6,
    kParamPriorities = 7,
    kParamPpPgtable = 8,
    kParamFaults = 9,
    kParamFenceRecovery = 0x48524631u,   // optional K40 extension, version 1 gives per-fence wait outcomes
    kParamSuspends = 10,
    kParamHighestBankBit = 0x10,
    kParamRaytracing = 0x11,
    kParamUbwcSwizzle = 0x12,
    kParamMacrotileMode = 0x13,
    kInfoGetOffset = 0,
    kInfoGetIova = 1,
    kInfoDisjoint = 0x484d4401u,    // two live handles on this connection, no physical addresses
    kDisjointReply = 0x4449534au,
    kStampRequest = 0x484d5301u,   // optional GET_IOVA extension, GPUDisjoint.h
    kStampVersion = 0xa0000000u,
    kStampValid = 0x80000000u,
    kStampMask = 0x0fffffffu,
    kInfoScanout = 0x484d4402u,
    kBoGpuReadOnly = 0x2,
    kBoWriteCombined = 0x00020000,
    kSubmitBoRead = 0x1,
    kSubmitBoWrite = 0x2,
    kSubmitCmdBuf = 1,
};

// --- under it: the one part that talks to the kernel --------------------------------------------------------------------

class Transport {
public:
    virtual ~Transport() = default;
    // the request with its structure in and out; 0, or an errno (ENOMEM, EINVAL, ETIMEDOUT, ...)
    virtual int call(uint32_t request, void* data, size_t size) = 0;
    // the buffer's memory in this process (the driver's client memory of the type that is the handle); nullptr if not
    virtual void* map(uint32_t handle, uint64_t size) = 0;
    // IOSurface GPU padding can extend beyond the CPU mapping. Transports
    // that map only the backing descriptor report its actual extent here.
    virtual void* mapWithLength(uint32_t handle, uint64_t size, uint64_t* mapped) {
        void* address = map(handle, size);
        *mapped = address ? size : 0;
        return address;
    }
    virtual void unmap(uint32_t handle, void* address) = 0;
    // A transport that cannot confirm removal must leave the mapping alone.
    virtual bool unmapChecked(uint32_t, void*) { return false; }
    // now, in nanoseconds of the clock the driver's deadlines are in (mach_continuous_time on the phone)
    virtual int64_t nowNs() = 0;
    // Only for CPU work accounting. Never use for timers or fence deadlines.
    virtual int64_t threadNs();
    // the processor's cached copies of this process's ordinary memory given up: the GPU, which writes past the cache, has
    // written it (host memory only; the buffers the driver makes are write-combined and never cached)
    virtual void forget(void* address, uint64_t size) { (void)address; (void)size; }
};

// HakiosGPU's user client (Darwin only: src/iokit_transport.cpp). nullptr when there is no such service: no gpu=1,
// no firmware, QEMU, or not the phone.
std::unique_ptr<Transport> openKernelGpu(std::string* why);

// --- the GPU --------------------------------------------------------------------------------------------------------

class Gpu;

// One GEM object. It is the GPU's for as long as it lives; the destructor gives it back.
class Bo {
public:
    ~Bo();
    Bo(const Bo&) = delete;
    Bo& operator=(const Bo&) = delete;

    uint32_t handle() const { return handle_; }
    uint64_t size() const { return size_; }
    uint64_t gpuAddress() const { return iova_; }
    // A writable pointer can be retained and used again without notifying
    // the engine. Offset/range checks must use cpuAddress() instead.
    void* cpu() const {
        void* p = cpu_.load(std::memory_order_acquire);
        if (p) excludeSame();
        return p;
    }
    uintptr_t cpuAddress() const { return uintptr_t(cpu_.load(std::memory_order_acquire)); }
    uint64_t sameEpoch() const { return sameEpoch_.load(std::memory_order_acquire); }
    bool sameUnsafe() const { return same_.load(std::memory_order_acquire) == Same::Unsafe; }
    uint64_t cpuSize() const { return cpuSize_; }  // only meaningful with a live cpu() mapping
    bool sameDevice(const Bo& other) const { return &gpu_ == &other.gpu_; }
    bool readOnlyHost() const { return host_ && (flags_ & kBoGpuReadOnly); }
    uint32_t surfaceId() const { return surfaceId_; }
    uint64_t instance() const { return instance_; }
    // Stamps are only comparable within one connection. They describe the
    // whole wired backing (including all arena slices), never a CPU address.
    bool stampedApart(const Bo& peer) const {
        if (!sameDevice(peer) || !handle_ || !peer.handle_ || handle_ == peer.handle_ ||
            !stamp_.serial || !peer.stamp_.serial || stamp_.serial == peer.stamp_.serial) return false;
        const bool earlier = stamp_.serial < peer.stamp_.serial;
        const auto& a = earlier ? stamp_ : peer.stamp_;
        const auto& b = earlier ? peer.stamp_ : stamp_;
        // GPUDisjoint.h gpu_stamp_bits. A single overlapping page would
        // have contributed both bits. A hit proves nothing either way.
        const uint32_t bits = (1u << (a.serial % 15)) | (1u << (15 + (a.serial % 16)));
        return (bits & b.prior) != bits;
    }
    int64_t proofTime() const;
    const char* checkPages(const Bo& peer, bool allowQuery, bool& cached, uint64_t& queryNs) const;
    const char* surfaceKind() const;
    bool protectedScanout() const { return protectedScanout_; }
    bool host() const { return host_; }     // the caller's own, ordinary memory (Gpu::hostBo)
    // How many command buffers that write it are recorded and not finished (CommandBuffer::use, finish). None: whatever the
    // GPU was ever told to write here has landed, and the processor's view is what the next submission will read.
    void addWriter() const { writers_.fetch_add(1, std::memory_order_relaxed); }
    void dropWriter() const { writers_.fetch_sub(1, std::memory_order_release); }
    uint32_t writers() const { return writers_.load(std::memory_order_acquire); }

private:
    friend class Gpu;
    friend class Texture;
    // All texture views share this state. Exclusion survives the last view.
    enum class Rename : uint8_t { Fresh, Preparing, Ready, Excluded };
    std::atomic<Rename> rename_{Rename::Fresh};
    bool unmapForRename();
    // same_probe observes the backing shared by all descriptors. Reusing
    // a pooled GEM handle constructs a new Bo with a new instance().
    enum class Same : uint8_t { Off, Fresh, Private, Unsafe };
    mutable std::atomic<Same> same_{Same::Off};
    mutable std::atomic<uint64_t> sameEpoch_{0};
    void excludeSame() const {
        const auto state = same_.load(std::memory_order_acquire);
        if (state == Same::Fresh || state == Same::Private)
            same_.store(Same::Unsafe, std::memory_order_release);
    }
    void noteSameWrite() const {
        if (same_.load(std::memory_order_acquire) == Same::Private &&
            sameEpoch_.fetch_add(1, std::memory_order_acq_rel) == UINT64_MAX) excludeSame();
    }
    Bo(Gpu& gpu, uint32_t handle, uint64_t size, uint64_t iova, void* cpu, uint32_t flags = 0)
        : gpu_(gpu), handle_(handle), size_(size), iova_(iova), cpu_(cpu), flags_(flags) {}
    Gpu& gpu_;
    uint32_t handle_;
    uint64_t size_;
    uint64_t iova_;
    std::atomic<void*> cpu_;
    uint64_t cpuSize_ = size_;
    struct PageStamp { uint32_t serial = 0, prior = 0; } stamp_;
    void acceptStamp(const MsmGemInfo& info);
    uint32_t flags_ = 0;
    // Handles, pool slots and object addresses can be recycled. A proof expires
    // with either wrapper, including on a new import at the same GPU address.
    inline static std::atomic<uint64_t> nextInstance_{1};
    const uint64_t instance_ = nextInstance_.fetch_add(1, std::memory_order_relaxed);
    mutable std::atomic<bool> linked_{false};
    uint32_t surfaceId_ = 0;
    bool protectedScanout_ = false;
    bool owned_ = true;   // false: another Bo owns the handle (Gpu::disown / pooled)
    bool counted_ = false;   // in Gpu::allocatedBytes: memory this driver asked for (not an IOSurface's)
    bool host_ = false;      // the program's memory: never unmapped here
    bool poolable_ = false;  // true for Bo allocated via newBo (eligible for Gpu pool reuse)
    mutable std::atomic<uint32_t> writers_{0};
};

struct BoUse {
    const Bo* bo;
    bool write;
    bool repeated = false;  // more than one write in this use-hash entry
};

// the surface buffers command.cpp's surfaceBuffer keeps past their last user for GPU, let go (before GPU itself goes)
void forgetSurfaceBuffers(const class Gpu* gpu);

// Poll once. False closes just this dedicated connection. No Metal queue,
// shared resource cache or worker in the window server participates.
bool serviceScanoutShot(Gpu& gpu, uint32_t queue, uint64_t& lastTicket, void (*report)(const char*));

class Gpu {
public:
    explicit Gpu(std::unique_ptr<Transport> transport, bool shotWorker = false);
    bool fenceRecovery() const { return fenceRecovery_; }
    bool shotWorker() const { return shotWorker_; }
    // (after every CommandQueue over it is gone: QueueHold)
    ~Gpu();

    // A CommandQueue's hold on its Gpu, its first member and so the last of it let go: the destructor waits for every
    // one. A queue lives as long as its last command buffer, and the last one may go on a thread of the driver's own
    // (the queue's waiter, a deferred commit's recorder) while the owner is closing the device: that queue's pools and
    // command memory are still going back to this Gpu then, and a Gpu freed under them corrupted the heap.
    class QueueHold {
    public:
        explicit QueueHold(Gpu& gpu);
        ~QueueHold();
        QueueHold(const QueueHold&) = delete;
        QueueHold& operator=(const QueueHold&) = delete;

    private:
        Gpu& gpu_;
    };

    // what the driver says about the GPU (kParam...): 0 and *value, or an errno
    int param(uint32_t which, uint64_t* value);
    // the chip id without the speed bin above it: 0x06030500 on the phone, 0 if the driver does not say
    uint32_t chipId();
    // how many times the kernel has reset a hung GPU in this run (0 when it cannot say)
    uint64_t faults();
    // All queues of a connection share one invalidation serial. Poll once
    // before consulting old keys, even on kernels with exact fence status:
    // the wait thread may not have observed a recovery yet.
    uint64_t sameGeneration() const { return sameGeneration_.load(std::memory_order_acquire); }
    void sameFault() { sameGeneration_.fetch_add(1, std::memory_order_acq_rel); }
    bool samePoll();
    void checkReadback() { checking_.store(true); }

    // Once, before the first import. No other client may reinterpret a tagged slot as rows.
    void setScanoutUbwc(bool on) { scanoutUbwc_ = on; }
    bool scanoutUbwc() const { return scanoutUbwc_; }
    bool registerScanout() {
        uint32_t abi = kHakiosCanScanoutUbwc;
        // Registration is for producers only. Another connection of the
        // same process must still be able to decode tagged surfaces.
        return scanoutUbwc_ && !shotWorker_ && !t_->call(kHakiosScanout, &abi, sizeof(abi)) && abi == kHakiosScanoutUbwc;
    }
    void setPageStamps(bool on) { pageStamps_ = on; }  // at device setup
    void setPoolEnabled(bool on) { poolEnabled_ = on; }
    bool poolEnabled() const { return poolEnabled_; }
    // Suspend reuse and detach idle buffers. Buffers held by commands and queues stay live.
    uint64_t pausePool(bool paused);

    // a buffer of SIZE bytes (rounded up to a page), its GPU address and its mapping; nullptr with *error set
    std::unique_ptr<Bo> newBo(uint64_t size, uint32_t flags, int* error, bool zero = true, bool* reused = nullptr);
    // the bytes of every Bo newBo made and that is still the GPU's: MTLDevice's currentAllocatedSize, which a game
    // sizes what it keeps resident by (Resident Evil 4 asks)
    uint64_t allocatedBytes() const { return allocated_.load(std::memory_order_relaxed); }
    // the memory of IOSurface SURFACE_ID as a buffer (the kernel holds the surface while the buffer lives), *INFO what
    // the kernel says of it; the mapping is the driver's view of the same pages, nullptr when it gives none. The kernel
    // answers a surface this client holds already with the same handle: the caller must keep one Bo per handle
    // (command.cpp: surfaceBuffer). nullptr with *error: ENOENT no such surface, ENOTSUP a surface around a program's
    // own memory, ENOMEM.
    std::unique_ptr<Bo> surfaceBo(uint32_t surfaceId, SurfaceInfo* info, int* error);
    // SIZE bytes of this process's own memory from ADDRESS (the start of a page) as a buffer: no copy, the GPU reads and
    // writes the same pages. The caller keeps the memory until the Bo is gone. nullptr with *error: EINVAL, ENOMEM, or
    // what the kernel said of pages it cannot wire.
    std::unique_ptr<Bo> hostBo(void* address, uint64_t size, int* error, bool allowUpload = false);
    // after a submission that wrote BO, host memory: what the processor still holds of it is old
    void written(const Bo& bo) { if (bo.host_) t_->forget(bo.cpu(), bo.size_); }
    // a Bo whose handle another Bo already owns (surfaceBo's second answer for a surface): its mapping undone, the
    // handle left open for the owner to close
    void disown(std::unique_ptr<Bo> bo);
    // the same, for a Bo a live object still holds (a surface handle taken over from a Buffer being destroyed): its
    // mapping undone and ownership dropped in place, so its ~Bo closes nothing
    void disown(Bo& bo);

    // a submission queue of its own (the driver keeps an order per queue); 0 is the default one
    int newQueue(uint32_t priority, uint32_t* id);
    void closeQueue(uint32_t id);

    // the words [offset, offset + words) of COMMANDS run by the GPU, with the buffers it reads and writes;
    // 0 and the fence, or an errno
    int submit(uint32_t queue, const Bo& commands, uint32_t offsetBytes, uint32_t words, const std::vector<BoUse>& uses,
               uint32_t* fence);
    // ...and as several runs of COMMANDS, (offset in bytes, words) each, one after another in one submission: one
    // CP_INDIRECT_BUFFER a run in the kernel's ring, so each at most pm4::kMaxIbWords, and kMaxSubmitCmds of them
    int submit(uint32_t queue, const Bo& commands, const std::vector<std::pair<uint32_t, uint32_t>>& runs, const std::vector<BoUse>& uses,
               uint32_t* fence, int64_t* callAt = nullptr);
    static constexpr size_t kMaxSubmitCmds = 128;   // the kernel's GPU_SUBMIT_CMDS (drivers/iokit/BoardGPU.cpp)

    // With fenceRecovery(): 0 for completion, ETIME for the timed-out fence discarded by
    // recovery, ECANCELED for another discarded fence, ETIMEDOUT if still unresolved.
    int wait(uint32_t queue, uint32_t fence, int64_t timeoutNs);

    // until the GPU is done with the buffer (as Metal's -waitUntilCompleted needs for a buffer the CPU reads next)
    int cpuPrep(const Bo& bo, uint32_t op, int64_t timeoutNs);
    void cpuFini(const Bo& bo);

    Transport& transport() { return *t_; }

private:
    friend class Bo;
    friend class Texture;
    // Diagnostic only. Serialize the checker's read against publication
    // of the next write epoch. Never wait on a GPU fence under this lock.
    std::atomic<bool> checking_{false};
    std::mutex checkRead_;
    struct PooledBo {
        uint32_t handle;
        uint32_t flags;
        uint64_t size;
        uint64_t iova;
        void* cpu;
        Bo::PageStamp stamp;
    };
    // Per connection. Both halves disappear before either GEM can be
    // recycled. Neither handles, mappings nor IOSurface IDs are generations.
    std::mutex pageLock_;
    std::unordered_map<uint64_t, std::unordered_map<uint64_t, bool>> pages_;
    size_t pagePairs_ = 0;
    std::mutex queuesLock_;
    std::condition_variable queuesGone_;
    uint32_t queues_ = 0;   // (under queuesLock_) QueueHolds alive
    std::atomic<uint64_t> sameGeneration_{1}, sameFaults_{0};
    std::atomic<uint64_t> allocated_{0};
    std::mutex poolLock_;
    std::vector<PooledBo> pool_;
    uint64_t poolBytes_ = 0;
    bool poolEnabled_ = false;
    std::atomic<bool> pageStamps_{false};
    bool scanoutUbwc_ = false;
    bool paused_ = false;  // under poolLock_, independent of closing_
    bool closing_ = false;
    void release(Bo& bo);
    bool fenceRecovery_ = false;
    const bool shotWorker_;
    std::unique_ptr<Transport> t_;
};

}  // namespace arcturus::engine
