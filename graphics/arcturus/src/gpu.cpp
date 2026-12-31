#include "arcturus-engine/gpu.hpp"
#include "arcturus-engine/pm4.hpp"

#include <cerrno>
#include <time.h>
#include <cstring>

namespace arcturus::engine {

int64_t Transport::threadNs() {
#if defined(CLOCK_THREAD_CPUTIME_ID)
    // A nominal thread clock with a scheduler-tick resolution (e.g.
    // 15.625 ms under WSL1) regularly charges zero for the whole job.
    static const bool precise = [] {
        struct timespec res{};
        return clock_getres(CLOCK_THREAD_CPUTIME_ID, &res) == 0 &&
               res.tv_sec == 0 && res.tv_nsec > 0 && res.tv_nsec <= 1000;
    }();
    if (!precise) return -1;
    struct timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0)
        return int64_t(ts.tv_sec) * 1000000000ll + ts.tv_nsec;
#endif
    return -1;
}

namespace {
constexpr uint64_t kPage = 0x4000;  // Darwin's page; the driver rounds to its own (4 KB) inside it

MsmTimespec deadline(Transport& t, int64_t ns) {
    // the driver takes a deadline, not a length: a time of the clock that goes on while the machine sleeps
    // (mach_continuous_time, which is Darwin's CLOCK_MONOTONIC), as Linux's msm takes one of CLOCK_MONOTONIC
    if (ns < 0) {
        ns = 0;
    }
    int64_t at = t.nowNs() + ns;
    return MsmTimespec{at / 1000000000, at % 1000000000};
}
}  // namespace

Gpu::Gpu(std::unique_ptr<Transport> transport, bool shotWorker)
    : shotWorker_(shotWorker), t_(std::move(transport)) {
#if ARCTURUS_ENGINE_CHIP == 650
    uint64_t version = 0;
    fenceRecovery_ = chipId() == 0x06050002u && param(kParamFenceRecovery, &version) == 0 && version == 1;
#endif
}

int Gpu::param(uint32_t which, uint64_t* value) {
    MsmParam p{};
    p.pipe = kPipe3D;
    p.param = which;
    int e = t_->call(kGetParam, &p, sizeof(p));
    if (e == 0) {
        *value = p.value;
    }
    return e;
}

int64_t Bo::proofTime() const { return gpu_.transport().nowNs(); }

void Bo::acceptStamp(const MsmGemInfo& info) {
    // Old kernels echo the request with len=0. Bad versions, incomplete
    // results and exhausted cookies merely select the exact comparison.
    const auto serial = info.len & kStampMask;
    const uint32_t prior = info.pad & ~kStampValid;
    if (prior && (!(prior & 0x7fffu) || !(prior >> 15))) return;
    if (gpu_.pageStamps_ && info.handle == handle_ && info.info == kInfoGetIova &&
        (info.len & ~kStampMask) == kStampVersion && serial && (info.pad & kStampValid))
        stamp_ = {serial, prior};
}

// Null means proven disjoint. An older kernel or a partial reply is
// inconclusive, even if the second handle happens to equal the reply tag.
const char* Bo::checkPages(const Bo& peer, bool allowQuery, bool& cached, uint64_t& queryNs) const {
    if (this == &peer || !sameDevice(peer) || !handle_ || !peer.handle_ || peer.handle_ == kDisjointReply) return "unknown";
    // The driver's wired pages (including snapshots) are fixed until
    // close. Writes change the bytes, never the page set. No lock across
    // IOKit: simultaneous first users may both do the comparison.
    {
        std::lock_guard<std::mutex> g(gpu_.pageLock_);
        auto row = gpu_.pages_.find(instance_);
        if (row != gpu_.pages_.end()) {
            auto it = row->second.find(peer.instance_);
            if (it != row->second.end()) {
                cached = true;
                return it->second ? nullptr : "page-alias";
            }
        }
    }
    if (!allowQuery) return "budget";
    MsmGemInfo i{handle_, kInfoDisjoint, peer.handle_, 0, 0};
    auto& transport = gpu_.transport();
    const auto begin = transport.nowNs();
    const int status = transport.call(kGemInfo, &i, sizeof(i));
    const auto end = transport.nowNs();
    if (end > begin) queryNs += uint64_t(end - begin);
    if (status) return "unproved";
    if (i.value != kDisjointReply && i.value != 0) return "unknown";
    const bool apart = i.value == kDisjointReply;
    {
        std::lock_guard<std::mutex> g(gpu_.pageLock_);
        // Bound metadata without evicting live proofs. At capacity the
        // current comparison is still valid in the recording that asked.
        if (gpu_.pagePairs_ < 16384 && gpu_.pages_[instance_].emplace(peer.instance_, apart).second) {
            gpu_.pages_[peer.instance_].emplace(instance_, apart);
            ++gpu_.pagePairs_;
            linked_.store(true, std::memory_order_relaxed);
            peer.linked_.store(true, std::memory_order_relaxed);
        }
    }
    return apart ? nullptr : "page-alias";
}

const char* Bo::surfaceKind() const {
    if (protectedScanout_) return "scanout";
    MsmGemInfo i{handle_, kInfoScanout, 0, 0, 0};
    if (gpu_.transport().call(kGemInfo, &i, sizeof(i)) != 0) return "surface-unknown";
    return i.value ? "scanout" : "iosurface";
}

uint32_t Gpu::chipId() {
    uint64_t v = 0;
    return param(kParamChipId, &v) == 0 ? uint32_t(v) : 0;
}

uint64_t Gpu::faults() {
    uint64_t v = 0;
    return param(kParamFaults, &v) == 0 ? v : 0;
}

bool Gpu::samePoll() {
    uint64_t faults = 0;
    if (param(kParamFaults, &faults)) {
        sameFault();
        return false;
    }
    if (sameFaults_.load(std::memory_order_acquire) != faults) {
        // Publish the invalidation before another queue can observe the
        // new counter. Concurrent polls may redundantly invalidate.
        sameFault();
        sameFaults_.store(faults, std::memory_order_release);
    }
    return true;
}

std::unique_ptr<Bo> Gpu::newBo(uint64_t size, uint32_t flags, int* error, bool zero, bool* reused) {
    *error = 0;
    if (reused != nullptr) *reused = false;
    if (size == 0) {
        *error = EINVAL;
        return nullptr;
    }
    const uint64_t want = (size + kPage - 1) & ~(kPage - 1);
    if (poolEnabled_) {
        PooledBo found{};
        bool hit = false;
        {
            std::lock_guard<std::mutex> g(poolLock_);
            size_t bestIdx = pool_.size();
            const uint64_t maxAccept = want >= 65536 ? want + (want >> 2) : want;
            for (size_t i = pool_.size(); i > 0; --i) {
                const PooledBo& p = pool_[i - 1];
                if (p.flags != flags || p.size < want || p.size > maxAccept) continue;
                if (p.size == want) {
                    bestIdx = i - 1;
                    break;
                }
                if (bestIdx == pool_.size() || p.size < pool_[bestIdx].size) {
                    bestIdx = i - 1;
                }
            }
            if (bestIdx != pool_.size()) {
                found = pool_[bestIdx];
                pool_.erase(pool_.begin() + ptrdiff_t(bestIdx));
                poolBytes_ -= found.size;
                hit = true;
            }
        }
        if (hit) {
            if (zero && found.cpu != nullptr) {
                memset(found.cpu, 0, found.size);
            }
            std::unique_ptr<Bo> bo(new Bo(*this, found.handle, found.size, found.iova, found.cpu, flags));
            // Pooled handles have never closed. Their kernel mapping
            // did not change, even though wrapper identity must change.
            bo->stamp_ = found.stamp;
            bo->counted_ = true;
            bo->poolable_ = true;
            allocated_ += found.size;
            if (reused != nullptr) *reused = true;
            return bo;
        }
    }
    MsmGemNew n{};
    n.size = want;
    n.flags = flags;
    if ((*error = t_->call(kGemNew, &n, sizeof(n))) != 0) {
        return nullptr;
    }
    MsmGemInfo info{};
    info.handle = n.handle;
    info.info = kInfoGetIova;
    if (pageStamps_) info.pad = kStampRequest;
    if ((*error = t_->call(kGemInfo, &info, sizeof(info))) != 0) {
        DrmGemClose c{n.handle, 0};
        t_->call(kGemClose, &c, sizeof(c));
        return nullptr;
    }
    void* cpu = t_->map(n.handle, n.size);
    if (cpu == nullptr) {
        DrmGemClose c{n.handle, 0};
        t_->call(kGemClose, &c, sizeof(c));
        *error = ENOMEM;
        return nullptr;
    }
    std::unique_ptr<Bo> bo(new Bo(*this, n.handle, n.size, info.value, cpu, flags));
    bo->counted_ = true;
    bo->poolable_ = true;
    bo->acceptStamp(info);
    allocated_ += n.size;
    return bo;
}

std::unique_ptr<Bo> Gpu::surfaceBo(uint32_t surfaceId, SurfaceInfo* out, int* error) {
    HakiosSurface s{};
    s.surface = surfaceId;
    if (scanoutUbwc_) s.handle = kHakiosCanScanoutUbwc;
    if ((*error = t_->call(kHakiosSurface, &s, sizeof(s))) != 0) {
        return nullptr;
    }
    MsmGemInfo info{};
    info.handle = s.handle;
    info.info = kInfoGetIova;
    if (pageStamps_) info.pad = kStampRequest;
    if ((*error = t_->call(kGemInfo, &info, sizeof(info))) != 0) {
        DrmGemClose c{s.handle, 0};
        t_->call(kGemClose, &c, sizeof(c));
        return nullptr;
    }
    *out = SurfaceInfo{s.size, s.offset, s.rowBytes, s.width, s.height, s.pixelFormat, s.planes};
    // A protected surface consists of UBWC flags followed by tiled data.
    // Never request a CPU mapping, even for a layout tag we cannot use.
    uint64_t mapped = 0;
    void* cpu = (shotWorker_ || (s.planes & kHakiosScanoutUbwc)) ? nullptr : t_->mapWithLength(s.handle, s.size, &mapped);
    std::unique_ptr<Bo> bo(new Bo(*this, s.handle, s.size, info.value, cpu));
    bo->acceptStamp(info);
    bo->cpuSize_ = mapped;
    bo->surfaceId_ = surfaceId;
    bo->protectedScanout_ = (s.planes & kHakiosScanoutUbwc) != 0;
    return bo;
}

std::unique_ptr<Bo> Gpu::hostBo(void* address, uint64_t size, int* error, bool allowUpload) {
    *error = 0;
    // The GPU maps 4 KiB inside a wired Darwin page. Only the opt-in
    // upload path may admit subpages. Never expose the tail to writes.
    const uintptr_t start = uintptr_t(address);
    if (!start || !size || size > UINTPTR_MAX - start || (start & (allowUpload ? 4095 : kPage - 1))) {
        *error = EINVAL;
        return nullptr;
    }
    HakiosHost h{};
    h.address = uint64_t(uintptr_t(address));
    h.bytes = size;
    const bool subpage = allowUpload && ((start & (kPage - 1)) || (size & 4095));
    if (subpage) h.flags = kBoGpuReadOnly;
    *error = t_->call(kHakiosHost, &h, sizeof(h));
    if (allowUpload && !subpage && *error == EACCES) {
        // Retry only a protection failure, never an exhausted GPU or bad address.
        h = HakiosHost{start, size, 0, kBoGpuReadOnly};
        *error = t_->call(kHakiosHost, &h, sizeof(h));
    }
    if (*error) return nullptr;
    MsmGemInfo info{};
    info.handle = h.handle;
    info.info = kInfoGetIova;
    if (pageStamps_) info.pad = kStampRequest;
    if ((*error = t_->call(kGemInfo, &info, sizeof(info))) != 0) {
        DrmGemClose c{h.handle, 0};
        t_->call(kGemClose, &c, sizeof(c));
        return nullptr;
    }
    std::unique_ptr<Bo> bo(new Bo(*this, h.handle, size, info.value, address, h.flags));
    bo->acceptStamp(info);
    bo->host_ = true;
    return bo;
}

bool Bo::unmapForRename() {
    // Revoking the mapping does not hand out a writable pointer.
    void* const address = cpu_.load(std::memory_order_acquire);
    if (!address || !owned_ || !counted_ || !poolable_ || host_ || protectedScanout_ ||
        gpu_.shotWorker() || writers() || size_ > (2u << 20)) return false;
    // A renamed allocation retains its GEM handle and IOVA until release.
    // Even an uncertain unmap must never feed the mapped allocation pool.
    poolable_ = false;
    if (!gpu_.transport().unmapChecked(handle_, address)) return false;
    cpu_.store(nullptr, std::memory_order_release);
    return true;
}

void Gpu::disown(Bo& bo) {
    bo.excludeSame();
    if (void* address = bo.cpu()) {
        if (!bo.host_) t_->unmap(bo.handle_, address);
        bo.cpu_ = nullptr;
    }
    bo.owned_ = false;
    if (bo.counted_) {
        allocated_ -= bo.size_;
        bo.counted_ = false;
    }
}

void Gpu::disown(std::unique_ptr<Bo> bo) {
    if (bo != nullptr) disown(*bo);
}

Bo::~Bo() { gpu_.release(*this); }

void Gpu::release(Bo& bo) {
    if (bo.linked_.load(std::memory_order_relaxed)) {
        std::lock_guard<std::mutex> g(pageLock_);
        auto row = pages_.find(bo.instance_);
        if (row != pages_.end()) {
            for (const auto& entry : row->second) {
                auto peer = pages_.find(entry.first);
                peer->second.erase(bo.instance_);
                if (peer->second.empty()) pages_.erase(peer);
                --pagePairs_;
            }
            pages_.erase(row);
        }
    }
    if (!bo.owned_) {
        return;
    }
    if (bo.counted_) {
        allocated_ -= bo.size_;
        bo.counted_ = false;
    }
    constexpr uint64_t kMaxPoolBytes = 128ull << 20;
    constexpr uint64_t kMaxPoolEntry = 16ull << 20;
    constexpr size_t kMaxPoolCount = 256;
    if (poolEnabled_ && bo.poolable_ && bo.cpu() && bo.size_ <= kMaxPoolEntry) {
        std::vector<PooledBo> evict;
        {
            std::lock_guard<std::mutex> g(poolLock_);
            if (!closing_ && !paused_) {
                pool_.push_back(PooledBo{bo.handle_, bo.flags_, bo.size_, bo.iova_, bo.cpu(), bo.stamp_});
                poolBytes_ += bo.size_;
                bo.owned_ = false;
                while ((poolBytes_ > kMaxPoolBytes || pool_.size() > kMaxPoolCount) && !pool_.empty()) {
                    evict.push_back(pool_.front());
                    poolBytes_ -= pool_.front().size;
                    pool_.erase(pool_.begin());
                }
            }
        }
        for (const PooledBo& e : evict) {
            if (e.cpu != nullptr) t_->unmap(e.handle, e.cpu);
            DrmGemClose c{e.handle, 0};
            t_->call(kGemClose, &c, sizeof(c));
        }
        if (!bo.owned_) return;
    }
    if (void* address = bo.cpu(); address && !bo.host_) t_->unmap(bo.handle_, address);
    DrmGemClose c{bo.handle_, 0};
    t_->call(kGemClose, &c, sizeof(c));
}

uint64_t Gpu::pausePool(bool paused) {
    std::vector<PooledBo> drain;
    uint64_t bytes = 0;
    {
        std::lock_guard<std::mutex> g(poolLock_);
        paused_ = paused;
        if (paused) {
            drain.swap(pool_);
            bytes = poolBytes_;
            poolBytes_ = 0;
        }
    }
    // Never enter the kernel under poolLock_. A racer either took its buffer before
    // the swap or finds an empty pool, and any further releases bypass the pool.
    for (const auto& e : drain) {
        if (e.cpu != nullptr) t_->unmap(e.handle, e.cpu);
        DrmGemClose c{e.handle, 0};
        t_->call(kGemClose, &c, sizeof(c));
    }
    return bytes;
}

Gpu::~Gpu() {
    {
        std::unique_lock<std::mutex> g(queuesLock_);
        queuesGone_.wait(g, [this] { return queues_ == 0; });
    }
    if (!shotWorker_) forgetSurfaceBuffers(this);
    std::vector<PooledBo> drain;
    {
        std::lock_guard<std::mutex> g(poolLock_);
        closing_ = true;
        drain.swap(pool_);
        poolBytes_ = 0;
    }
    for (const PooledBo& e : drain) {
        if (e.cpu != nullptr) t_->unmap(e.handle, e.cpu);
        DrmGemClose c{e.handle, 0};
        t_->call(kGemClose, &c, sizeof(c));
    }
}

Gpu::QueueHold::QueueHold(Gpu& gpu) : gpu_(gpu) {
    std::lock_guard<std::mutex> g(gpu_.queuesLock_);
    gpu_.queues_++;
}

Gpu::QueueHold::~QueueHold() {
    // (told under the lock: once it is let go the Gpu may be destroyed, and nothing of it is touched after)
    std::lock_guard<std::mutex> g(gpu_.queuesLock_);
    if (--gpu_.queues_ == 0) gpu_.queuesGone_.notify_all();
}

int Gpu::newQueue(uint32_t priority, uint32_t* id) {
    MsmSubmitQueue q{0, priority, 0};
    int e = t_->call(kSubmitQueueNew, &q, sizeof(q));
    if (e == 0) {
        *id = q.id;
    }
    return e;
}

void Gpu::closeQueue(uint32_t id) {
    if (id != 0) {
        uint32_t q = id;
        t_->call(kSubmitQueueClose, &q, sizeof(q));
    }
}

int Gpu::submit(uint32_t queue, const Bo& commands, uint32_t offsetBytes, uint32_t words, const std::vector<BoUse>& uses,
                uint32_t* fence) {
    return submit(queue, commands, std::vector<std::pair<uint32_t, uint32_t>>{{offsetBytes, words}}, uses, fence);
}

int Gpu::submit(uint32_t queue, const Bo& commands, const std::vector<std::pair<uint32_t, uint32_t>>& runs, const std::vector<BoUse>& uses,
                uint32_t* fence, int64_t* callAt) {
    // (each run is a CP_INDIRECT_BUFFER of its own in the kernel's ring, whose IB_SIZE holds 20 bits: a longer one would
    // run cut short, so it is refused here, as is a count the kernel would refuse)
    auto failed = [this](int e) { sameFault(); return e; };
    if (runs.empty() || runs.size() > kMaxSubmitCmds) {
        return failed(EINVAL);
    }
    for (const auto& [offsetBytes, words] : runs) {
        if (words == 0 || words > pm4::kMaxIbWords || offsetBytes % 4 != 0 || offsetBytes + 4ull * words > commands.size()) {
            return failed(EINVAL);
        }
    }
    // the command buffer is the first of the buffers; the others follow it once each, read or written
    std::vector<MsmSubmitBo> bos;
    bos.reserve(uses.size() + 1);
    bos.push_back(MsmSubmitBo{kSubmitBoRead, commands.handle(), commands.gpuAddress()});
    for (const BoUse& u : uses) {
        if (u.write && u.bo->readOnlyHost()) return failed(EACCES);
        if (u.bo == &commands) {
            continue;
        }
        bool seen = false;
        bool firstWrite = u.write;
        for (MsmSubmitBo& b : bos) {
            if (b.handle == u.bo->handle()) {
                firstWrite = u.write && !(b.flags & kSubmitBoWrite);
                b.flags |= u.write ? kSubmitBoWrite : kSubmitBoRead;
                seen = true;
                break;
            }
        }
        // Once per written backing across all queues, even on unsampled
        // submissions. A subsequently rejected submit invalidates conservatively.
        if (firstWrite) {
            if (checking_.load() && u.bo->same_.load() == Bo::Same::Private) {
                std::lock_guard<std::mutex> lock(checkRead_);
                u.bo->noteSameWrite();
            } else {
                u.bo->noteSameWrite();
            }
        }
        if (!seen) {
            bos.push_back(MsmSubmitBo{u.write ? kSubmitBoWrite : kSubmitBoRead, u.bo->handle(), u.bo->gpuAddress()});
        }
    }
    std::vector<MsmSubmitCmd> cmds(runs.size());
    for (size_t i = 0; i < runs.size(); i++) {
        cmds[i].type = kSubmitCmdBuf;
        cmds[i].submit_idx = 0;
        cmds[i].submit_offset = runs[i].first;
        cmds[i].size = runs[i].second * 4;
    }
    MsmGemSubmit s{};
    s.flags = kPipe3D;
    s.nr_bos = uint32_t(bos.size());
    s.nr_cmds = uint32_t(cmds.size());
    s.bos = uint64_t(uintptr_t(bos.data()));
    s.cmds = uint64_t(uintptr_t(cmds.data()));
    s.fence_fd = -1;
    s.queueid = queue;
    if (callAt) *callAt = t_->nowNs();
    int e = t_->call(kGemSubmit, &s, sizeof(s));
    if (e) return failed(e);
    *fence = s.fence;
    return 0;
}

int Gpu::wait(uint32_t queue, uint32_t fence, int64_t timeoutNs) {
    MsmWaitFence w{};
    w.fence = fence;
    w.timeout = deadline(*t_, timeoutNs);
    w.queueid = queue;
    const int e = t_->call(kWaitFence, &w, sizeof(w));
    if (e) sameFault();
    return e;
}

int Gpu::cpuPrep(const Bo& bo, uint32_t op, int64_t timeoutNs) {
    if (op & 0x02) bo.excludeSame(); // MSM_PREP_WRITE
    MsmGemCpuPrep p{bo.handle(), op, deadline(*t_, timeoutNs)};
    return t_->call(kGemCpuPrep, &p, sizeof(p));
}

void Gpu::cpuFini(const Bo& bo) {
    MsmGemCpuFini f{bo.handle()};
    t_->call(kGemCpuFini, &f, sizeof(f));
}

}  // namespace arcturus::engine
