#include "arcturus-engine/command.hpp"
#include "arcturus-engine/input_probe.hpp"
#include "arcturus-engine/same_map.hpp"
#include "arcturus-engine/a6xx.hpp"
#include "arcturus-engine/texture.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <map>
#include <mutex>
#include <cstdio>
#include <cstring>
#if defined(__APPLE__)
#include <pthread.h>
#include <time.h>
#endif

namespace arcturus::engine {

namespace {
constexpr size_t kCommandBo = 64 * 1024;           // one command buffer's packets, at most (grown when needed)
constexpr size_t kSpareStreams = 4;                 // command buffers' stream memory a queue keeps for the next ones
constexpr int64_t kPatienceNs = 5000000000;        // a fence not passed in 5 s: the GPU is hung, the buffer is an error
constexpr uint32_t kFillHead = 64;                 // words written by CP_MEM_WRITE before the copies double them
// The most one CP_MEMCPY moves. On the phone (27 October) 125 000 words in one packet took 4.2 ms, and 4 Mi words (16 MB)
// in one packet hung the GPU ("no answer" from the kernel's driver, and the system after it). Cut into packets of this
// size, each waited for before the next, the same copy is a row of small ones.
constexpr uint32_t kMemcpyMax = 64 * 1024;
}  // namespace

// The front slot is pinned by BoardGPU for this ticket. Never map it on
// the CPU, even as a fallback. No other submission uses this user client.
bool serviceScanoutShot(Gpu& gpu, uint32_t queue, uint64_t& lastTicket, void (*report)(const char*)) {
    if (!gpu.shotWorker() || !gpu.scanoutUbwc() || gpu.poolEnabled() || !queue) return false;
    auto& io = gpu.transport();
    HakiosShot task{};
    int error = io.call(kHakiosShot, &task, sizeof(task));
    if (error || !task.ticket) {
        if (!error && !task.op && !task.sid && !task.handle && !task.fence) return true; // idle
        if (report) {
            char line[96];
            snprintf(line, sizeof(line), "fb-ubwc: shot worker stopped poll=%d", error);
            report(line);
        }
        return false;
    }
    const auto start = io.nowNs();
    uint32_t fence = 0;
    // Synchronous: keep both objects, the packet buffer and the table live
    // until the kernel has consumed the rows or taken over a pending fence.
    auto finish = [&](const char* reason, uint32_t handle = 0, bool stop = false) {
        HakiosShot reply{task.ticket, handle ? 1u : 2u, task.sid, handle, fence};
        const int sent = io.call(kHakiosShot, &reply, sizeof(reply));
        if (report) {
            char line[224];
            snprintf(line, sizeof(line),
                     "fb-ubwc: shot ticket=%llu path=gpu-decode reason=%s fence=%u error=%d reply=%d us=%lld stop=%u",
                     static_cast<unsigned long long>(task.ticket), reason, fence, error, sent,
                     static_cast<long long>((io.nowNs() - start) / 1000), unsigned(stop));
            report(line);
        }
        return !stop;
    };
    if (task.ticket <= lastTicket) return finish("stale-ticket");
    lastTicket = task.ticket;
    if (!task.sid || task.op || task.handle || task.fence) return finish("bad-ticket");
    std::string why;
    TextureDesc d;
    d.format = PixelFormat::kBGRA8Unorm;
    d.width = 1080;
    d.height = 2400;
    auto src = Texture::wrapSurface(gpu, task.sid, d, &why);
    if (!src || !src->compressed() || !src->buffer()->bo().protectedScanout()) return finish("source-layout");

    d.usage = kTextureUsageRenderTarget;
    auto dst = Texture::make(gpu, d, &why);
    constexpr uint32_t pitch = 4352, allocation = 10452992;
    if (!dst || dst->compressed() || dst->bytesPerRow() != pitch || !dst->contents() ||
        dst->gpuAddress() != dst->buffer()->gpuAddress() || dst->buffer()->bo().size() != allocation ||
        !dst->buffer()->bo().handle()) return finish("destination");
    // The blit overwrites all pixels. Do not leak row or page padding to
    // the kernel, even if a fresh WC allocation came back dirty.
    auto* rows = static_cast<uint8_t*>(dst->contents());
    for (unsigned y = 0; y < d.height; ++y) memset(rows + y * pitch + 4 * d.width, 0, pitch - 4 * d.width);
    memset(rows + d.height * pitch, 0, allocation - d.height * pitch);

    auto table = gpu.newBo(render::kTableBytes, kBoWriteCombined, &error);
    if (!table) return finish("table");
    pm4::Stream packets;
    const render::BlitRect whole{0, 0, d.width, d.height};
    auto* stamps = static_cast<uint8_t*>(table->cpu());
    if (!render::encodeBlit(packets, *src, 0, whole, *dst, 0, whole, false, table->gpuAddress(), stamps, &why))
        return finish("encode");
    // A fence can retire after a GPU reset. Require both flushes and a
    // ticket-specific GPU write *after* the blit's last wait for memory.
    const uint32_t tag[] = {uint32_t(task.ticket), uint32_t(task.ticket >> 32)};
    memset(stamps + render::kTableHoleAt, 0, sizeof(tag));
    packets.waitForIdle();
    packets.memWrite(table->gpuAddress() + render::kTableHoleAt, tag, 2);
    packets.waitForIdle();
    const auto& words = packets.words();
    auto ib = gpu.newBo(words.size() * 4, kBoGpuReadOnly | kBoWriteCombined, &error);
    if (!ib) return finish("command-buffer");
    memcpy(ib->cpu(), words.data(), words.size() * 4);
    uint64_t before = 0, after = 0;
    if ((error = gpu.param(kParamFaults, &before))) return finish("fault-counter");
    if (io.nowNs() - start > 800000000) return finish("setup-deadline");
    error = gpu.submit(queue, *ib, 0, uint32_t(words.size()),
                       {{&src->buffer()->bo(), false}, {&dst->buffer()->bo(), true}, {table.get(), true}}, &fence);
    if (error || !fence) return finish("submit", 0, !error || error == ETIMEDOUT);
    // (as long as the loader waits, less what is left to do: another program's work may stand before this. Past that the
    // fence is pending yet and both objects with it, so the worker ends)
    if ((error = gpu.wait(queue, fence, 1900000000))) return finish("wait", 0, true);
    if ((error = gpu.param(kParamFaults, &after)) || before != after) return finish("gpu-reset", 0, true);
    const auto* check = reinterpret_cast<const volatile uint32_t*>(stamps);
    if (check[render::kTableClearFlushAt / 4] != render::kClearFlushValue ||
        check[render::kTableTimestampsAt / 4 + 1] != 2 ||
        check[render::kTableHoleAt / 4] != tag[0] || check[render::kTableHoleAt / 4 + 1] != tag[1])
        return finish("missing-marker", 0, true);
    if (io.nowNs() - start > 2750000000) return finish("expired");
    return finish("oem-screenshot", dst->buffer()->bo().handle());
}

void appendStream(pm4::Stream& to, const pm4::Stream& from);   // render.cpp's: a pass of its own onto the buffer's stream

namespace {
std::mutex gAddressLock;
std::map<uint64_t, std::weak_ptr<Buffer>> gByAddress;   // by gpuAddress, every Buffer newBuffer made and still alive

std::shared_ptr<Buffer> addressed(Buffer* raw) {
    const uint64_t at = raw->gpuAddress();
    std::shared_ptr<Buffer> b(raw, [at](Buffer* x) {
        {
            std::lock_guard<std::mutex> g(gAddressLock);
            auto it = gByAddress.find(at);
            if (it != gByAddress.end() && it->second.expired()) gByAddress.erase(it);
        }
        delete x;
    });
    std::lock_guard<std::mutex> g(gAddressLock);
    gByAddress[at] = b;
    return b;
}
}  // namespace

std::shared_ptr<Buffer> bufferAt(uint64_t address, uint64_t* offset) {
    std::lock_guard<std::mutex> g(gAddressLock);
    auto it = gByAddress.upper_bound(address);
    if (it == gByAddress.begin()) return nullptr;
    --it;
    std::shared_ptr<Buffer> b = it->second.lock();
    if (b == nullptr || address - it->first >= b->length()) return nullptr;
    *offset = address - it->first;
    return b;
}

bool Buffer::publishUpload(const std::shared_ptr<Buffer>& copy) {
    if (!bo().readOnlyHost() || !copy || copy->bo().host() || !bo().sameDevice(copy->bo()) || copy->length() != length()) return false;
    std::lock_guard<std::mutex> g(gAddressLock);
    if (uploadCopy()) return false;
    // The original keeps the copy alive. The callback therefore runs
    // after both sets of fence references and the host mapping are gone.
    copy->released_ = std::move(released_);
    released_ = {};
    std::atomic_store(&uploadCopy_, copy);
    return true;
}

// Attach one strong reference per slot and destination. A GPU record
// cannot supply a pointer. Read the plan only, never data the producer
// will write later. Refuse a changed mapping until the CPU resets its
// slot: another producer may have written only some of the records.
bool Buffer::prepareSlotCommands(unsigned primary, unsigned fragment) {
    if (slots_ || !contents() || length() < 80 || (!primary && !fragment) || primary > 31 || fragment > 31)
        return false;
    uint32_t h[2];
    memcpy(h, contents(), sizeof(h));
    if (!h[0] || h[0] > 4096 || 16u + h[0]*64u != length() ||
        (h[1] != 1 && h[1] != 2 && h[1] != 32) || (h[1] == 32 && fragment)) return false;
    slots_ = std::make_unique<SlotTable>();
    slots_->items.resize(h[0]);
    slots_->compute = h[1] == 32;
    slots_->primary = primary;
    slots_->fragment = fragment;
    return true;
}

bool Buffer::bindSlots(const std::vector<IcbBindingSpec>& specs, const std::vector<Binding>& sets) {
    if (!slots_ || specs.empty() || specs.size() > 256) return false;
    auto& table = *slots_;
    const unsigned n = unsigned(table.items.size());
    // Validate a producer entirely before publishing any part of it.
    std::vector<std::vector<IcbSlotSource>> next(n);
    for (auto& s : specs) {
        const bool fragment = s.stage == 2;
        if (s.stage < 1 || s.stage > 3 || ((s.stage == 3) != table.compute) ||
            s.dst >= (fragment ? table.fragment : table.primary) || s.src >= sets.size() ||
            s.src >= 31 || (s.slot != ~0u && s.slot >= n)) return false;
        auto src = sets[s.src];
        if (!src.buffer || src.buffer->indices_ || src.buffer->slots_ ||
            !bo().sameDevice(src.buffer->bo()) || src.offset >= src.buffer->length()) return false;
        uint64_t alias = 0;
        auto b = bufferAt(src.buffer->gpuAddress(), &alias);
        if (b.get() != src.buffer || alias) return false;
        unsigned begin = s.slot == ~0u ? 0 : s.slot, end = s.slot == ~0u ? n : s.slot+1;
        for (unsigned i = begin; i < end; ++i) {
            uint64_t offset = uint64_t(i)*s.stride + s.base;
            if (offset > UINT32_MAX || offset >= b->length()-src.offset ||
                (table.compute && ((offset+src.offset) & 3))) return false;
            IcbSlotSource v{b, offset+src.offset, s.dst, fragment};
            auto& row = next[i];
            auto prev = std::find_if(row.begin(), row.end(), [&](auto& x){ return x.sameKey(v); });
            if (prev == row.end()) row.push_back(v);
            else if (!prev->sameValue(v)) return false;
        }
    }
    std::lock_guard<std::mutex> guard(table.lock);
    for (unsigned i = 0; i < n; ++i) {
        if (next[i].empty() || table.items[i].empty()) continue;
        const auto& old = table.items[i];
        if (old.size() != next[i].size()) return false;
        for (auto& v : next[i]) {
            if (std::none_of(old.begin(), old.end(), [&](auto& x){ return x.sameKey(v) && x.sameValue(v); }))
                return false;
        }
    }
    for (unsigned i = 0; i < n; ++i) if (!next[i].empty()) table.items[i].swap(next[i]);
    return true;
}

bool Buffer::slotBindings(unsigned slot, std::vector<IcbSlotSource>& out) const {
    if (!slots_ || slot >= slots_->items.size()) return false;
    std::vector<IcbSlotSource> copy;
    {
        std::lock_guard<std::mutex> guard(slots_->lock);
        copy = slots_->items[slot];
    }
    out.swap(copy);
    return true;
}

void Buffer::resetSlots(unsigned first, unsigned count) {
    if (!slots_ || first >= slots_->items.size() || !count || count > slots_->items.size()-first) return;
    // A no-copy resource can invoke client code on destruction.
    std::vector<std::vector<IcbSlotSource>> retired(count);
    std::lock_guard<std::mutex> guard(slots_->lock);
    for (unsigned i = 0; i < count; ++i) slots_->items[i+first].swap(retired[i]);
}

bool Buffer::prepareIndexedCommands() {
    if (indices_ || !contents() || length() < 80) return false;
    uint32_t header[2];
    memcpy(header, contents(), sizeof(header));
    if (header[1] != 2 || !header[0] || header[0] > 4096 || 16u + 64u*header[0] != length()) return false;
    indices_ = std::make_unique<IndexLock>();
    return true;
}

bool Buffer::bindIndexStream(const Binding& binding, unsigned width) {
    if (!indices_ || !binding.buffer || binding.buffer->indices_ || binding.buffer->slots_ || (width != 2 && width != 4) ||
        !bo().sameDevice(binding.buffer->bo()) || binding.offset % 4 || binding.offset >= binding.buffer->length()) return false;
    const uint64_t available = binding.buffer->length() - binding.offset;
    if (available < width || available > UINT32_MAX) return false;
    uint64_t offset = 0;
    auto source = bufferAt(binding.buffer->gpuAddress(), &offset);
    if (source.get() != binding.buffer || offset) return false;

    std::lock_guard<std::mutex> g(indices_->lock);
    auto& previous = indices_->stream;
    if (previous.buffer)
        return previous.buffer == source && previous.offset == binding.offset && previous.width == width;
    previous = {std::move(source), binding.offset, width};
    const uint32_t extent[] = {uint32_t(available / width), width};
    memcpy(static_cast<uint8_t*>(contents()) + 8, extent, sizeof(extent));
    return true;
}

IcbIndexSource Buffer::indexStream() const {
    if (!indices_) return {};
    std::lock_guard<std::mutex> g(indices_->lock);
    return indices_->stream;
}

std::atomic<uint32_t> gBuffersMade{0}, gBuffersReused{0};
std::atomic<uint64_t> gBytesMade{0};

std::shared_ptr<Buffer> newBuffer(Gpu& gpu, uint64_t length, std::string* why, bool zero) {
    int error = 0;
    bool reused = false;
    std::unique_ptr<Bo> bo = gpu.newBo(length, kBoWriteCombined, &error, zero, &reused);
    if (bo == nullptr) {
        *why = "the driver gave no buffer of " + std::to_string(length) + " bytes: " + strerror(error);
        return nullptr;
    }
    if (gpu.shotWorker()) return std::make_shared<Buffer>(std::move(bo), length);
    if (!zero && reused && bo->cpu() != nullptr && length < bo->size()) {
        // Ensure padded trailing words past length (used by vec4 UBO fetches) are zeroed even on unzeroed pooled buffers.
        const uint64_t tail = std::min<uint64_t>(64, bo->size() - length);
        memset(static_cast<uint8_t*>(bo->cpu()) + length, 0, size_t(tail));
    }
    if (reused) {
        gBuffersReused++;
    } else {
        gBuffersMade++;
        gBytesMade += length;
    }
    return addressed(new Buffer(std::move(bo), length));
}

std::shared_ptr<Buffer> hostBuffer(Gpu& gpu, void* memory, uint64_t length, std::string* why, bool allowUpload) {
    int error = 0;
    std::unique_ptr<Bo> bo = gpu.hostBo(memory, length, &error, allowUpload);
    if (bo == nullptr) {
        *why = "the driver did not take " + std::to_string(length) + " bytes of the program's own memory: " + strerror(error);
        return nullptr;
    }
    return addressed(new Buffer(std::move(bo), length));
}

namespace {
// One slab is 32 draw tables. Pieces are cut at 256 bytes, which is more than anything in them wants (128 for a
// program's preload and the border colour, 64 for a texture descriptor), and a piece of a page or more starts on a
// page, so that a table lies in memory as it did in a buffer of its own.
constexpr uint64_t kSlabBytes = 256 * 1024;
constexpr uint64_t kPieceAlign = 256;
constexpr uint64_t kPageAlign = 4096;
}  // namespace

bool CommandBuffer::piece(uint64_t bytes, Piece* out, std::string* why, bool zero) {
    bytes = (std::max<uint64_t>(bytes, 1) + kPieceAlign - 1) & ~(kPieceAlign - 1);
    const uint64_t align = bytes >= kPageAlign ? kPageAlign : kPieceAlign;
    if (slab_ != nullptr) {
        slabUsed_ = std::min(kSlabBytes, (slabUsed_ + align - 1) & ~(align - 1));
    }
    if (bytes > kSlabBytes / 4) {
        // (a piece this large in a slab would leave most of the slab unused when the next one did not fit)
        out->buffer = queue_.takeBuffer(bytes, why, zero);
        out->offset = 0;
        if (out->buffer != nullptr) slabs_.push_back(out->buffer);
    } else {
        if (slab_ == nullptr || kSlabBytes - slabUsed_ < bytes) {
            slab_ = queue_.takeSlab(kSlabBytes, why, false);
            slabUsed_ = 0;
            if (slab_ != nullptr) slabs_.push_back(slab_);
        }
        out->buffer = slab_;
        out->offset = slabUsed_;
        if (slab_ != nullptr) {
            if (zero) std::memset(out->contents(), 0, bytes);
            slabUsed_ += bytes;
        }
    }
    if (out->buffer == nullptr) {
        return false;
    }
    if (out->offset == 0) {
        use(*out->buffer, true);
        keep(out->buffer);
    }
    return true;
}

bool CommandBuffer::groupPiece(uint64_t bytes, Piece* out, std::string* why) {
    bytes = (std::max<uint64_t>(bytes, 1) + kPieceAlign - 1) & ~(kPieceAlign - 1);
    if (bytes > kSlabBytes / 4) return piece(bytes, out, why);
    if (groupSlab_ == nullptr || kSlabBytes - groupSlabUsed_ < bytes) {
        groupSlab_ = queue_.takeSlab(kSlabBytes, why, false);
        groupSlabUsed_ = 0;
        if (groupSlab_ == nullptr) return false;
        slabs_.push_back(groupSlab_);
        use(*groupSlab_, false);
        keep(groupSlab_);
    }
    out->buffer = groupSlab_;
    out->offset = groupSlabUsed_;
    std::memset(out->contents(), 0, bytes);
    groupSlabUsed_ += bytes;
    return true;
}

uint64_t CommandBuffer::programAddress(const Kernel& k, std::string* why) {
    const uint32_t n = std::max<uint32_t>(k.numWords, 1);
    auto same = [&](const Uploaded& u) {
        if (u.words.size() != k.numWords) return false;
        for (uint32_t i = 0; i < k.numWords; i += 64) {
            if (u.words[i] != k.words[i]) return false;
        }
        return k.numWords == 0 || u.words.back() == k.words[k.numWords - 1];
    };
    const auto [first, last] = uploaded_.equal_range(k.words);
    for (auto it = first; it != last; ++it) {
        if (same(it->second)) return it->second.gpuAddress;
    }
    (void)n;
    std::shared_ptr<Buffer> b = queue_.programBuffer(k, why);
    if (b == nullptr) return 0;
    use(*b, false);
    keep(b);
    uploaded_.emplace(k.words, Uploaded{std::vector<uint32_t>(k.words, k.words + k.numWords), b->gpuAddress()});
    return b->gpuAddress();
}

namespace {
uint64_t sizeClass(uint64_t bytes) {
    uint64_t c = 4096;
    while (c < bytes) c <<= 1;
    return c;
}
}  // namespace

std::shared_ptr<Buffer> CommandQueue::takeBuffer(uint64_t bytes, std::string* why, bool zero) {
    const uint64_t size = sizeClass(bytes);
    std::shared_ptr<Buffer> b;
    {
        std::lock_guard<std::mutex> g(poolLock_);
        auto it = freeBuffers_.find(size);
        if (it != freeBuffers_.end() && !it->second.empty()) {
            b = std::move(it->second.back());
            it->second.pop_back();
            freeBytes_ -= size;
        }
    }
    if (b == nullptr) return newBuffer(gpu_, size, why, zero);
    gBuffersReused++;
    if (zero) memset(b->contents(), 0, size);   // (as a new one comes from the kernel)
    return b;
}

void CommandQueue::giveBuffer(std::shared_ptr<Buffer> b) {
    // (only one no one else holds, of a size takeBuffer makes: a piece's buffer kept elsewhere is still someone's)
    if (b == nullptr || b.use_count() != 1 || b->contents() == nullptr || b->length() != sizeClass(b->length())) return;
    std::lock_guard<std::mutex> g(poolLock_);
    if (freeBytes_ + b->length() > (128ull << 20)) return;
    freeBytes_ += b->length();
    freeBuffers_[b->length()].push_back(std::move(b));
}

std::shared_ptr<Buffer> CommandQueue::takeSlab(uint64_t bytes, std::string* why, bool zero) { return takeBuffer(bytes, why, zero); }

size_t CommandQueue::quarantinedCount() {
    std::lock_guard<std::mutex> g(lock_);
    return quarantined_.size();
}

void CommandQueue::giveSlabs(std::vector<std::shared_ptr<Buffer>>* slabs) {
    for (auto& b : *slabs) giveBuffer(std::move(b));
    slabs->clear();
}

std::shared_ptr<Buffer> CommandQueue::programBuffer(const Kernel& k, std::string* why) {
    std::lock_guard<std::mutex> g(lock_);
    const auto [first, last] = resident_.equal_range(k.words);
    for (auto it = first; it != last;) {
        const Resident& r = it->second;
        if (r.words.size() == k.numWords && std::memcmp(r.words.data(), k.words, 4ull * k.numWords) == 0) return r.buffer;
        residentBytes_ -= 4ull * r.words.size();
        it = resident_.erase(it);   // (the pointer's words have changed: a freed program's)
    }
    // (past 64 MB of programs, the ones kept are let go: a command buffer in flight keeps its own)
    if (residentBytes_ > (64ull << 20)) {
        resident_.clear();
        residentBytes_ = 0;
    }
    std::shared_ptr<Buffer> b = newBuffer(gpu_, 4ull * std::max<uint32_t>(k.numWords, 1), why);
    if (b == nullptr || b->contents() == nullptr) return nullptr;
    memcpy(b->contents(), k.words, 4ull * k.numWords);
    resident_.emplace(k.words, Resident{std::vector<uint32_t>(k.words, k.words + k.numWords), b});
    residentBytes_ += 4ull * k.numWords;
    return b;
}

namespace {
// the live surface buffers, by (GPU, kernel handle): the kernel gives this client one handle per surface, so two
// Buffers over it would close it twice. The deleter takes the lock too, so that a handle the kernel hands out again
// cannot be met by a Buffer still being destroyed.
std::mutex gSurfaceLock;
// the weak reference, and a raw pointer good only while that Buffer still exists: when the weak one is expired but the
// entry is still here (under gSurfaceLock), the Buffer's deleter is blocked on this lock and has not run yet, so raw
// still points to it and its Bo still owns the handle -- enough to take the handle over before it closes it
struct SurfaceWeak {
    std::weak_ptr<Buffer> weak;
    Buffer* raw = nullptr;
};
std::map<std::pair<const Gpu*, uint32_t>, SurfaceWeak> gSurfaceBuffers;
// ... and by (GPU, surface ID), with what the kernel said of the surface: a surface wrapped again while its buffer lives
// is answered from here, no call to the kernel. The window server wraps its display's page in a texture anew for every
// frame and lets go of it after: each frame opened the surface's buffer in the kernel and closed it again, the close
// waiting for the GPU's lock beside the threads that wait for the GPU, and the next frame's wrap waiting on this lock
// for the close (waitstack=1 on the phone: 1051 samples of the render thread here, logs/072837-run.log). So the last
// kRecentSurfaces buffers wrapped are kept past their last user. A kept buffer holds its surface in the kernel, whose
// ID is not given to another surface meanwhile (MiniIOSurface: the slot frees with the surface's last holder).
struct SurfaceEntry {
    std::weak_ptr<Buffer> buffer;
    SurfaceInfo info;
};
std::map<std::pair<const Gpu*, uint32_t>, SurfaceEntry> gSurfaceIds;
constexpr size_t kRecentSurfaces = 16;
std::vector<std::pair<const Gpu*, std::shared_ptr<Buffer>>> gRecentSurfaces;   // (the last one wrapped at the back)

// with the lock held: B wrapped just now; what falls out of the recent ones goes to *DROPPED, let go by the caller after
// the lock (its deleter takes the lock)
void keepRecent(const Gpu* gpu, const std::shared_ptr<Buffer>& b, std::vector<std::shared_ptr<Buffer>>* dropped) {
    for (auto it = gRecentSurfaces.begin(); it != gRecentSurfaces.end(); ++it) {
        if (it->second == b) {
            gRecentSurfaces.erase(it);
            break;
        }
    }
    gRecentSurfaces.emplace_back(gpu, b);
    while (gRecentSurfaces.size() > kRecentSurfaces) {
        dropped->push_back(std::move(gRecentSurfaces.front().second));
        gRecentSurfaces.erase(gRecentSurfaces.begin());
    }
}
}  // namespace

void forgetSurfaceBuffers(const Gpu* gpu) {
    std::vector<std::shared_ptr<Buffer>> dropped;
    {
        std::lock_guard<std::mutex> g(gSurfaceLock);
        for (auto it = gRecentSurfaces.begin(); it != gRecentSurfaces.end();) {
            if (it->first == gpu) {
                dropped.push_back(std::move(it->second));
                it = gRecentSurfaces.erase(it);
            } else {
                ++it;
            }
        }
    }
    dropped.clear();   // (the deleters, each under the lock, after it)
    std::lock_guard<std::mutex> g(gSurfaceLock);
    for (auto it = gSurfaceIds.begin(); it != gSurfaceIds.end();) it = it->first.first == gpu ? gSurfaceIds.erase(it) : std::next(it);
}

void forgetSurfaceBuffer(const Gpu* gpu, const std::shared_ptr<Buffer>& b) {
    if (gpu->shotWorker()) return;
    std::shared_ptr<Buffer> dropped;   // (let go after the lock)
    std::lock_guard<std::mutex> g(gSurfaceLock);
    for (auto it = gRecentSurfaces.begin(); it != gRecentSurfaces.end(); ++it) {
        if (it->first == gpu && it->second == b) {
            dropped = std::move(it->second);
            gRecentSurfaces.erase(it);
            break;
        }
    }
}

std::shared_ptr<Buffer> surfaceBuffer(Gpu& gpu, uint32_t surfaceId, SurfaceInfo* info, std::string* why) {
    // One import per ticket on a separate user client. A cached handle
    // could survive the pin on the displayed frame and name a later one.
    if (gpu.shotWorker()) {
        int error = 0;
        auto bo = gpu.surfaceBo(surfaceId, info, &error);
        if (!bo || !bo->protectedScanout()) {
            *why = "fb-ubwc: missing protected scanout";
            return nullptr;
        }
        return std::make_shared<Buffer>(std::move(bo), info->size);
    }
    std::vector<std::shared_ptr<Buffer>> dropped;   // (let go after the lock: declared before it)
    std::lock_guard<std::mutex> g(gSurfaceLock);
    const auto id = std::make_pair(static_cast<const Gpu*>(&gpu), surfaceId);
    auto known = gSurfaceIds.find(id);
    if (known != gSurfaceIds.end()) {
        if (std::shared_ptr<Buffer> b = known->second.buffer.lock()) {
            *info = known->second.info;
            keepRecent(&gpu, b, &dropped);
            return b;
        }
        gSurfaceIds.erase(known);
    }
    int error = 0;
    std::unique_ptr<Bo> bo = gpu.surfaceBo(surfaceId, info, &error);
    if (bo == nullptr) {
        *why = "IOSurface " + std::to_string(surfaceId) + ": the driver gave no buffer for it: " +
               (error == ENOENT ? std::string("no such surface") : error == ENOTSUP ? std::string("a surface around a program's own memory is not one the GPU takes") : strerror(error));
        return nullptr;
    }
    const auto key = std::make_pair(static_cast<const Gpu*>(&gpu), bo->handle());
    auto live = gSurfaceBuffers.find(key);
    if (live != gSurfaceBuffers.end()) {
        if (std::shared_ptr<Buffer> b = live->second.weak.lock()) {
            gpu.disown(std::move(bo));   // the same handle as the live Buffer's Bo: closed once, by that Bo
            gSurfaceIds[id] = SurfaceEntry{b, *info};
            keepRecent(&gpu, b, &dropped);
            return b;
        }
        // the entry is here but its Buffer is being destroyed (its deleter waits on this lock, its Bo still owns the
        // kernel handle the driver just gave us again). Neuter that Bo so its ~Bo closes nothing: our new Bo takes the
        // handle over as its one owner, instead of a second Bo being built over it and the handle closed twice.
        if (live->second.raw != nullptr) {
            gpu.disown(live->second.raw->bo());
        }
    }
    const uint64_t length = bo->size();
    std::shared_ptr<Buffer> b(new Buffer(std::move(bo), length), [key, id](Buffer* x) {
        std::lock_guard<std::mutex> g(gSurfaceLock);
        auto it = gSurfaceBuffers.find(key);
        if (it != gSurfaceBuffers.end() && it->second.weak.expired()) gSurfaceBuffers.erase(it);
        auto known = gSurfaceIds.find(id);
        if (known != gSurfaceIds.end() && known->second.buffer.expired()) gSurfaceIds.erase(known);
        delete x;
    });
    gSurfaceBuffers[key] = SurfaceWeak{b, b.get()};
    gSurfaceIds[id] = SurfaceEntry{b, *info};
    keepRecent(&gpu, b, &dropped);
    return b;
}

// --- CommandBuffer ----------------------------------------------------------------------------------------------

bool CommandBuffer::fail(const std::string& why) {
    if (error_.empty()) {
        error_ = why;
    }
    return false;
}

void CommandBuffer::setProfile(bool on) {
    profile_ = on;
    // Start only before recording any work. A late profiling request can still time passes.
    if (on && !counterPair_ && stream_.words().empty()) {
        stamp(2 * kMaxProfiled);
        counterPair_ = profileStamps_ != nullptr;
    }
}

void CommandBuffer::stamp(uint32_t slot) {
    if (profileStamps_ == nullptr) {
        std::string why;
        profileStamps_ = queue_.takeBuffer(16 * (kMaxProfiled + 1), &why);
        if (profileStamps_ == nullptr) {
            profile_ = tuning_ = false;
            return;
        }
        memset(profileStamps_->contents(), 0, 16 * (kMaxProfiled + 1));
        keep(profileStamps_);
    }
    const uint64_t at = profileStamps_->gpuAddress() + 8ull * slot;
    const uint32_t w[3] = {a6xx::CP_REG_TO_MEM_0_REG(0x0980) | a6xx::CP_REG_TO_MEM_0_CNT(2) | a6xx::CP_REG_TO_MEM_0_64B, uint32_t(at),
                           uint32_t(at >> 32)};
    stream_.packet(a6xx::CP_REG_TO_MEM, w, 3);
    use(*profileStamps_, true);
}

// name, select register, value register (a pair), countable: registers/adreno/a6xx.xml, perfcntrs/fd6_perfcntr.c. CP's
// first select stays the kernel's (PERF_CP_ALWAYS_COUNT), as there.
const CommandBuffer::PerfCounter CommandBuffer::kPerfCounters[] = {
    {"cyc", 0x08d1, 0x0402, 0},          // PERF_CP_ALWAYS_COUNT
    {"sp", 0xae10, 0x04a6, 0},           // PERF_SP_BUSY_CYCLES
    {"spalu", 0xae11, 0x04a8, 1},        // PERF_SP_ALU_WORKING_CYCLES
    {"sp<tp", 0xae12, 0x04aa, 4},        // PERF_SP_STALL_CYCLES_TP
    {"sp<rb", 0xae13, 0x04ac, 6},        // PERF_SP_STALL_CYCLES_RB
    {"spidle", 0xae14, 0x04ae, 7},       // PERF_SP_NON_EXECUTION_CYCLES
    {"fsw", 0xae15, 0x04b0, 10},         // PERF_SP_FS_STAGE_WAVE_CYCLES
    {"fsws", 0xae16, 0x04b2, 11},        // PERF_SP_FS_STAGE_WAVE_SAMPLES
    {"full", 0xae17, 0x04b4, 40},        // PERF_SP_FS_STAGE_FULL_ALU_INSTRUCTIONS
    {"half", 0xae18, 0x04b6, 41},        // PERF_SP_FS_STAGE_HALF_ALU_INSTRUCTIONS
    {"tp", 0xb610, 0x048e, 0},           // PERF_TP_BUSY_CYCLES
    {"rb", 0x8e10, 0x04d6, 0},           // PERF_RB_BUSY_CYCLES
    {"rb<sp", 0x8e11, 0x04d8, 5},        // PERF_RB_STARVE_CYCLES_SP
    {"rb<ccu", 0x8e12, 0x04da, 44},      // PERF_RB_STALL_CYCLES_CCU
    {"blend", 0x8e13, 0x04dc, 20},       // PERF_RB_BLENDED_FXP_COMPONENTS
    {"ccu", 0x8e18, 0x045c, 0},          // PERF_CCU_BUSY_CYCLES
    {"ccu<rb", 0x8e19, 0x045e, 2},       // PERF_CCU_STALL_CYCLES_RB_COLOR_RETURN
    {"gmrd", 0x8e1a, 0x0460, 9},         // PERF_CCU_GMEM_READ
    {"gmwr", 0x8e1b, 0x0462, 10},        // PERF_CCU_GMEM_WRITE
    {"ras", 0x8614, 0x046e, 0},          // PERF_RAS_BUSY_CYCLES
    {"8x4", 0x8615, 0x0470, 5},          // PERF_RAS_8X4_TILES
    {"hlsq", 0xbe10, 0x0444, 0},         // PERF_HLSQ_BUSY_CYCLES
    {"hlsq<fs", 0xbe11, 0x0446, 3},      // PERF_HLSQ_STALL_CYCLES_SP_FS_STAGE
    {"rdtp", 0x0e1c, 0x0476, 4},         // PERF_UCHE_VBIF_READ_BEATS_TP
    {"rd0", 0x0e1d, 0x0478, 27},         // PERF_UCHE_VBIF_READ_BEATS_CH0
    {"rd1", 0x0e1e, 0x047a, 28},         // PERF_UCHE_VBIF_READ_BEATS_CH1
};
const uint32_t CommandBuffer::kNumPerfCounters = sizeof(kPerfCounters) / sizeof(kPerfCounters[0]);

void CommandBuffer::perfStamp(bool end) {
    stream_.waitForIdle();
    for (uint32_t i = 0; i < kNumPerfCounters; i++) {
        const uint64_t at = perfStamps_->gpuAddress() + 8ull * (i + (end ? kNumPerfCounters : 0));
        const uint32_t w[3] = {a6xx::CP_REG_TO_MEM_0_REG(kPerfCounters[i].value) | a6xx::CP_REG_TO_MEM_0_CNT(2) | a6xx::CP_REG_TO_MEM_0_64B,
                               uint32_t(at), uint32_t(at >> 32)};
        stream_.packet(a6xx::CP_REG_TO_MEM, w, 3);
    }
    use(*perfStamps_, true);
}

namespace {
// A650 only. CP_ALWAYS_ON (19.2 MHz), CP cycles, RB 3D pixels, HLSQ
// pixels, FS full ALU, half ALU and texture instructions. These selectors
// are already used by the queue's diagnostic perf counters. Leave CP's
// always-count assignment alone. No other profiler may own them here.
constexpr uint32_t glassRegs[] = {0x0980, 0x0402, 0x04dc, 0x0446, 0x04b4, 0x04b6, 0x04aa};
constexpr size_t glassN = sizeof(glassRegs) / sizeof(glassRegs[0]);
constexpr size_t glassBytes = 2 * glassN * sizeof(uint64_t);
constexpr size_t glassExtra = 2 * (1 + 4 * glassN);   // two WFI + counter pairs
void glassStamp(pm4::Stream& s, uint64_t addr, bool after) {
    s.waitForIdle();
    for (size_t j = 0; j < glassN; ++j) {
        // Time innermost, so the tick pair excludes the other reads.
        size_t i = after ? j : glassN - 1 - j;
        uint64_t out = addr + (i + after * glassN) * 8;
        const uint32_t w[3] = {a6xx::CP_REG_TO_MEM_0_REG(glassRegs[i]) |
            a6xx::CP_REG_TO_MEM_0_CNT(2) | a6xx::CP_REG_TO_MEM_0_64B, uint32_t(out), uint32_t(out >> 32)};
        s.packet(a6xx::CP_REG_TO_MEM, w, 3);
    }
}
} // namespace

// Read IB1 only after choosing the final route and applying cover. In particular
// the other half of a dual recording has no PM4 execution time. Nothing here
// edits an IB2, creates a wait, or touches the command processor's predicates.
void CommandBuffer::setPassClock(unsigned nth, unsigned window, bool detail) {
    if (!nth || !window || window > 2 || passClock_ || (!stream_.words().empty() && !counterPair_) ||
        counts_.draws || a6xx::kChipId != 0x06050002u) return;
    passClock_ = std::make_unique<PassClock>();
    passClock_->nth = nth;
    passClock_->window = window;
    passClock_->detail = detail;
    if (!counterPair_) setProfile(true);
}

void CommandBuffer::instrumentPassClock() {
    using namespace a6xx;
    using C = PassClock;
    static std::atomic<unsigned> seen[2]{};
    auto& c = *passClock_;
    const auto& w = stream_.words();
    if (w.size() < 28000 || seen[c.window-1].fetch_add(1) + 1 != c.nth) {
        passClock_.reset();
        return;
    }
    c.words = w.size();
    c.reject = "profile";
    if (!counterPair_ || !profileStamps_ || profiled_.empty() || (cost_ && cost_->overflow) ||
        glass_ || profileDraws_ || perfStamps_ || w.size() > pm4::kMaxIbWords) return;
    const uint64_t base = profileStamps_->gpuAddress();
    c.rows.resize(profiled_.size());
    // A parked pass may re-stamp its start, and a saturated profile may
    // alias its final pair. Reject either rather than sum nested intervals.
    c.reject = "order";
    size_t next = 0;
    for (size_t i = 0; i < w.size();) {
        const auto h = pm4::decode(w[i]);
        if (h.kind == pm4::Header::kBad || h.count >= w.size()-i) return;
        if (h.opcode == CP_REG_TO_MEM && h.count == 3) {
            const uint64_t offset = (w[i+2] | (uint64_t(w[i+3]) << 32)) - base;
            if (offset < 16 * kMaxProfiled) {
                if (offset != next * 8 || next / 2 >= c.rows.size()) return;
                auto& r = c.rows[next / 2];
                if (next & 1) r.end = i;
                else r.begin = i + 4;
                ++next;
            }
        }
        i += 1 + h.count;
    }
    if (next != c.rows.size()*2) return;
    c.reject = "packet";
    for (auto& r : c.rows) {
        // Group *all* sysmem draws (including inter-draw barriers) into
        // a single interval. Even in detail mode never bracket each draw.
        size_t first = r.end, last = 0;
        for (size_t i = r.begin; i < r.end;) {
            const auto h = pm4::decode(w[i]);
            if (h.opcode == CP_DRAW_INDX_OFFSET || h.opcode == CP_DRAW_INDIRECT_MULTI) {
                first = std::min(first, i);
                last = i + h.count + 1;
            }
            i += 1 + h.count;
        }
        auto change = [&](size_t i, C::Part part) {
            if (r.last == part) return;
            if (i != r.begin && c.detail) {
                r.edges.push_back({i, r.last});
                ++c.slots;
            }
            r.last = part;
        };
        C::Part region = C::Setup;
        for (size_t i = r.begin; i < r.end;) {
            const auto h = pm4::decode(w[i]);
            size_t end = i + 1 + h.count;
            // PRED_TEST and its counted body are indivisible. Read the
            // entire body to classify it, put both clocks outside it.
            if (h.opcode == CP_COND_REG_EXEC) {
                if (h.count != 2 || w[i+1] != kCondRegExecPredTest || w[i+2] > r.end-end) return;
                end += w[i+2];
                ++r.conditional;
            }
            bool idle = false, cache = false, body = false, load = false;
            for (size_t j = i; j < end;) {
                const auto a = pm4::decode(w[j]);
                if (a.kind == pm4::Header::kBad || a.count >= end-j) return;
                if (a.kind == pm4::Header::kRegisters && a.reg == REG_A6XX_RB_BLIT_DST_INFO) load = true;
                if (a.opcode == CP_SET_MARKER && a.count) {
                    switch (w[j+1] & A6XX_CP_SET_MARKER_0_MODE__MASK) {
                        case RM6_BIN_VISIBILITY: region = C::Bin; break;
                        case RM6_BIN_RENDER_START: region = C::Setup; break;
                        case RM6_BIN_END_OF_DRAWS:
                        case RM6_BIN_RESOLVE: region = C::Store; break;
                        case RM6_BIN_RENDER_END: region = C::Setup; break;
                    }
                }
                if (a.opcode == pm4::kIndirectBuffer) { ++r.ib; body = true; }
                if (a.opcode == pm4::kWaitForIdle) { ++r.wfi; idle = true; }
                if (a.opcode == CP_WAIT_REG_MEM || a.opcode == CP_WAIT_MEM_GTE) { ++r.wait; cache = true; }
                if (a.opcode == CP_EVENT_WRITE && a.count) {
                    switch (w[j+1] & 0xff) {
                        case PC_CCU_FLUSH_COLOR_TS: case PC_CCU_FLUSH_DEPTH_TS:
                        case PC_CCU_RESOLVE_TS: case CACHE_FLUSH_TS: case RB_DONE_TS:
                        case CACHE_FLUSH: case LRZ_FLUSH: ++r.clean; cache = true; break;
                        case CACHE_INVALIDATE: case PC_CCU_INVALIDATE_COLOR:
                        case PC_CCU_INVALIDATE_DEPTH: ++r.invalidate; cache = true; break;
                    }
                }
                j += a.count + 1;
            }
            if (region != C::Bin && region != C::Store) {
                if (load) region = C::Load;
                if (body) region = C::Draw;
            }
            // A timing bucket includes queued work that drains at this
            // boundary. It isn't a hardware utilization counter.
            C::Part part = region;
            if (i >= first && i < last) part = C::Draw;
            else if (region != C::Bin && !body) {
                if (idle) part = C::Idle;
                else if (cache) part = C::Cache;
            }
            // RB_CCU_CNTL is not pipelined. Preserve its adjacent WFI
            // as an indivisible unit even when timing mode changes.
            if (r.last == C::Idle && h.kind == pm4::Header::kRegisters &&
                h.reg == REG_A6XX_RB_CCU_CNTL) part = C::Idle;
            change(i, part);
            i = end;
        }
    }
    if (!c.slots) { c.reject = nullptr; return; }
    c.reject = "budget";
    if (c.slots > 4096 || w.size()+4*c.slots > pm4::kMaxIbWords || uses_.size() >= 8190) return;
    std::string why;
    auto buf = queue_.takeBuffer(8*c.slots, &why);
    if (!buf) return;
    memset(buf->contents(), 0, 8*c.slots);
    pm4::Stream out;
    out.reserve(w.size() + 4*c.slots);
    std::vector<size_t> shifted;
    shifted.reserve(c.slots);
    size_t start = 0;
    for (const auto& r : c.rows) for (const auto& edge : r.edges) {
        out.appendWords(w.data()+start, edge.at-start);
        const uint64_t at = buf->gpuAddress() + 8*shifted.size();
        const uint32_t words[] = {CP_REG_TO_MEM_0_REG(0x0980) | CP_REG_TO_MEM_0_CNT(2) | CP_REG_TO_MEM_0_64B,
                                  uint32_t(at), uint32_t(at >> 32)};
        out.packet(CP_REG_TO_MEM, words, 3);
        shifted.push_back(edge.at);
        start = edge.at;
    }
    out.appendWords(w.data()+start, w.size()-start);
    // Late uploads patch the final IB1 by word index, not by address.
    for (auto& up : uploads_) for (auto& pos : up.words)
        pos += 4 * (std::upper_bound(shifted.begin(), shifted.end(), pos) - shifted.begin());
    stream_ = std::move(out);
    keep(buf);
    use(*buf, true);
    c.stamps = std::move(buf);
    c.reject = nullptr;
}

static void logSmallPass(void (*emit)(const char*), uint32_t fence, size_t p, const CommandBuffer::SubmitCost::Pass& x) {
    if (!x.smallReason) return;
    char line[192];
    snprintf(line, sizeof(line), "frP: small q=%u p=%zu why=%s att=%x clear=%x need=%x fmt=%u!",
             fence, p, x.smallReason, unsigned(x.smallAttached), unsigned(x.smallCleared),
             unsigned(x.smallNeeded), x.format);
    emit(line);
}

void CommandBuffer::logPassClock(void (*emit)(const char*)) const {
    if (!emit || !passClock_ || status() != kCompleted || !fence_) return;
    const auto& c = *passClock_;
    char line[192];
    auto skip = [&](const char* why) {
        snprintf(line, sizeof(line), "pT: q=%u skip=%s!", fence_, why);
        emit(line);
    };
    if (c.reject) return skip(c.reject);
    const auto* ticks = static_cast<const uint64_t*>(profileStamps_->contents());
    const auto* extra = c.stamps ? static_cast<const uint64_t*>(c.stamps->contents()) : nullptr;
    const auto begin = ticks[2*kMaxProfiled], end = ticks[2*kMaxProfiled+1];
    size_t slot = 0;
    uint64_t prev = begin;
    if (!begin || end <= begin || end-begin > UINT32_MAX) return skip("clock");
    for (size_t p = 0; p < c.rows.size(); ++p) {
        if (ticks[2*p] < prev || ticks[2*p+1] < ticks[2*p] || ticks[2*p+1] > end) return skip("clock");
        prev = ticks[2*p];
        for (size_t j = 0; j < c.rows[p].edges.size(); ++j) {
            if (extra[slot] < prev || extra[slot] > ticks[2*p+1]) return skip("edge");
            prev = extra[slot++];
        }
        prev = ticks[2*p+1];
    }
    snprintf(line, sizeof(line), "pT: q=%u begin=%zu words=%zu parts=%u cuts=%zu ticks=%llu!", fence_,
             c.rows.size(), c.words, unsigned(c.detail), c.slots, (unsigned long long)(end-begin));
    emit(line);
    slot = 0;
    for (size_t p = 0; p < c.rows.size(); ++p) {
        const auto& r = c.rows[p];
        const auto& m = profiled_[p];
        snprintf(line, sizeof(line), "pT: q=%u p=%zu %ux%u k=%u d=%u f=%u t=%u a=%u z=%u w=%zu idle=%u clean=%u inv=%u wait=%u ib=%u cond=%u!",
                 fence_, p, m.width, m.height, unsigned(m.kind), m.draws, m.fetches, m.tiles, unsigned(ticks[2*p]-begin),
                 unsigned(ticks[2*p+1]-begin), r.end-r.begin, r.wfi, r.clean, r.invalidate, r.wait, r.ib, r.conditional);
        emit(line);
        if (cost_) {
            const auto& x = cost_->passes[p];
            snprintf(line, sizeof(line), "pT: q=%u pass=%zu dual=%u ubwc=%u tail=%x load=%x store=%x x=%x!",
                     fence_, p, unsigned(x.dualRecorded), unsigned(x.rtCompressed), x.tail, x.tileLoad, x.tileStore, x.extra);
            emit(line);
            // Export the existing local colour-zero links alongside the
            // sampled clocks. A missing link cannot prove independence.
            if (c.detail && c.rows.size() > 1) {
                snprintf(line, sizeof(line), "frP: dep q=%u p=%zu prev=%u src=%llx ls=%u%u!",
                         fence_, p, x.previous, (unsigned long long)x.sampled, x.load, x.store);
                emit(line);
            }
            logSmallPass(emit, fence_, p, x);
            if (gmemSplit30_ && x.splitReason) {
                snprintf(line, sizeof(line), "frP: split30 q=%u p=%zu why=%s last=%d cut=%u tiles=%u+%u!",
                         fence_, p, x.splitReason, int(x.splitLast)-1, x.splitAt, x.splitFirst, x.splitRest);
                emit(line);
            }
        }
        if (!c.detail) continue;
        uint64_t sums[PassClock::Parts]{};
        uint64_t a = ticks[2*p];
        for (const auto& e : r.edges) {
            sums[e.before] += extra[slot]-a;
            a = extra[slot++];
        }
        sums[r.last] += ticks[2*p+1]-a;
        snprintf(line, sizeof(line), "pT: q=%u part=%zu setup=%u bin=%u load=%u draw=%u store=%u idle=%u cache=%u!",
                 fence_, p, unsigned(sums[0]), unsigned(sums[1]), unsigned(sums[2]), unsigned(sums[3]),
                 unsigned(sums[4]), unsigned(sums[5]), unsigned(sums[6]));
        emit(line);
    }
    snprintf(line, sizeof(line), "pT: q=%u end=%zu!", fence_, c.rows.size());
    emit(line);
}


void CommandBuffer::setSameSkip(unsigned mode, uint64_t budgetNs) {
    // Enrolling halfway through a command buffer loses its earlier
    // writers. Profile and perf stamps may already be present.
    if (counts_.draws || counts_.clears || counts_.dispatches || counts_.copies || counts_.passes ||
        status() != kNotEnqueued || mode > 2 || a6xx::kChipId != 0x06050002u) return;
    if (!mode) {
        if (same_ && same_->mode) same_.reset();
        return;
    }
    if (same_) return;
    same_ = std::make_shared<samemap::Job>();
    same_->mode = mode;
    if (mode == 2) queue_.gpu().checkReadback();
    same_->budget = budgetNs;
}
unsigned CommandBuffer::sameHits() const {
    return same_ && same_->mode ? same_->stats.hit : 0;
}

bool CommandBuffer::sameStats(uint64_t out[15]) const {
    if (!out || !same_ || !same_->mode) return false;
    const auto& s = same_->stats;
    for (unsigned i=0; i<6; ++i) out[i] = s.invalid[i];
    out[6] = s.budgetOnly;
    out[7] = s.ns;
    out[8] = s.wall;
    out[9] = s.busy;
    out[10] = s.record;
    out[11] = s.pack;
    out[12] = s.lookup;
    out[13] = !s.fallback;
    out[14] = s.seen;
    return true;
}

// IB entries name runs in the *original* packed stream. Never move a
// relocation or drop a profile stamp, submission fence or shared head.
// A cut may cross the kernel's size split, but never a PM4 packet.
void CommandBuffer::skipSubmit(std::vector<std::pair<uint32_t,uint32_t>>& runs) {
    using namespace samemap;
    auto& j = *same_;
    auto& s = j.stats;
    if (j.candidates.empty()) return;
    auto& gpu = queue_.gpu();
    auto& clock = gpu.transport();
    Meter meter{clock,s};
    const bool check = j.mode == 2;
    auto over = [&](uint64_t n) { return !check && s.ns + n >= j.budget; };
    auto& pool = queue_.sameCache_;
    // Reuse the already deduplicated writer list. A hash eviction may
    // leave several entries for a BO, so count those as well as repeated
    // writes in a single entry. Never time each render/blit writer.
    if (uses_.size() > 2048) j.overflow = true;
    else for (const auto& use : uses_) {
        if (!use.write) continue;
        j.write(use.bo);
        if (use.repeated) j.write(use.bo);
        if (j.overflow) break;
    }
    const bool allowed = !glass_ && !passClock_ && !j.append && !j.overflow &&
        runs.size()+j.candidates.size() <= Gpu::kMaxSubmitCmds;
    const bool expired = over(0);
    if (allowed && !expired && !pool) {
        // At most 4 * 64 * 2048 bytes of cached packed keys per process.
        if (Cache::active.fetch_add(1) < 4) pool = std::make_shared<Cache>();
        else --Cache::active;
    }
    const bool feasible = allowed && !expired && pool && gpu.samePoll();
    if (feasible) j.done = std::make_shared<std::atomic<int>>(0);
    const auto generation = gpu.sameGeneration();
    size_t previous = 0;
    Mappings maps;
    s.plans = unsigned(j.plans.size());
    // Collect only indices during the decision. Rotate over actual hits,
    // independent of cold misses and pass order in the rest of the frame.
    struct Sample { Candidate* c; uint64_t epoch; } samples[32];
    bool exhausted = expired && allowed;
    uint64_t begin = meter.used();
    for (auto& c : j.candidates) {
        if (!feasible || exhausted) { s.refuse(exhausted); continue; }
        if (over(begin)) { s.refuse(true); exhausted = true; continue; }
        if (c.why || c.begin < previous || c.end <= c.begin || c.end > stream_.size()) {
            ++s.invalid[0]; begin=meter.used(); continue;
        }
        previous = c.end;
        if (c.headEnd) {
            const auto& w = stream_.words();
            size_t at=c.begin;
            const auto limit=std::min(c.headEnd,c.begin+1024);
            c.begin=c.end;
            while (at<limit) {
                const auto h=pm4::decode(w[at]);
                if (h.kind==pm4::Header::kBad || at+1+h.count>c.headEnd) break;
                if (h.kind==pm4::Header::kRegisters && h.reg==a6xx::REG_A6XX_GRAS_SC_WINDOW_SCISSOR_TL) {
                    c.begin=at;
                    break;
                }
                at+=1+h.count;
            }
            if (c.begin>=c.end) { ++s.invalid[0]; begin=meter.used(); continue; }
        }
        auto t = c.target.lock();
        if (!t || !t->samePrivate()) { ++s.invalid[2]; begin=meter.used(); continue; }
        auto& bo = t->buffer()->bo();
        // One target, one write. Includes unsubmitted writers on any
        // queue. Device epochs also advance on blits, compute, CPU writes
        // and jobs that never enrolled in this optimisation.
        if (j.writerCount(&bo)!=1) { ++s.invalid[3]; begin=meter.used(); continue; }
        const uint64_t epoch = bo.sameEpoch(), id = bo.instance();
        Saved* row = nullptr;
        for (auto& r : pool->rows) if (r.id == id) { row = &r; break; }
        // Count only a *matching* producer already submitted on this
        // queue. A held but unsubmitted writer has no such epoch. Neither
        // can authorize an omission until its completion was successful.
        const unsigned writers = bo.writers();
        const bool live = row && row->epoch==epoch && row->generation==generation && row->target.lock()==t;
        const int done = live && row->done ? row->done->load() : -1;
        const bool pending = done==0;
        if (writers != 1 && !(writers == 2 && pending)) { ++s.invalid[3]; begin=meter.used(); continue; }
        const auto packStart = meter.used();
        bool equal=false;
        if (!c.pack(maps,live ? &row->key : nullptr,equal)) { ++s.invalid[1]; begin=meter.used(); continue; }
        const auto packed = meter.used();
        s.pack += packed-packStart;
        if (!row) {
            row = &pool->rows[pool->next++ % 64];
            ++s.invalid[4];
        } else if (!live) {
            ++s.invalid[2];
        } else if (done != 1 || bo.writers()!=1 || !t->samePrivate()) {
            if (pending && equal) ++s.busy;
            ++s.invalid[3];
        } else if (!equal) {
            ++s.invalid[4];
        } else {
            ++s.hit;
            s.pixels += c.area;
            c.omit = !check;
            if (check) samples[s.hit-1] = {&c,epoch};
        }
        // Even a hit counts as a declared producer for hazard tracking.
        // It is reusable only after successful completion, never just on
        // command recording. Failed submissions poison the device epoch.
        *row = {id,epoch+1,generation,c.target,j.done,std::move(c.state)};
        const auto end = meter.used();
        s.lookup += (packStart-begin)+(end-packed);
        exhausted = over(end);
        begin = end;
    }
    s.maps = maps.used;
    if (check && s.hit) {
        static constexpr unsigned quota = 6;
        j.checks.reserve(quota);
        const unsigned first = pool->cursor % s.hit;
        for (unsigned i=0; i<s.hit; ++i) {
            if (j.checks.size() == quota) {
                s.gate[Texture::Limit] += s.hit-i;
                break;
            }
            const auto& v = samples[(first+i)%s.hit];
            auto t = v.c->target.lock();
            if (!t) { ++s.gate[Texture::Epoch]; continue; }
            Check sample{t,v.epoch+1,generation,{}};
            auto reason = t->sameSnapshot(sample.raw,v.epoch,generation,false);
            if (reason == Texture::Matchable) j.checks.push_back(std::move(sample));
            else ++s.gate[reason];
        }
        pool->cursor = (first + quota) % s.hit;
    }
    if (!check && s.hit) {
        std::vector<std::pair<uint32_t,uint32_t>> kept;
        kept.reserve(runs.size()+s.hit);
        for (auto [bytes,len] : runs) {
            size_t pos = bytes/4, end = pos+len;
            for (const auto& c : j.candidates) {
                if (!c.omit || c.end <= pos || c.begin >= end) continue;
                if (pos < c.begin) kept.emplace_back(4*pos,c.begin-pos);
                pos = c.end;
            }
            if (pos < end) kept.emplace_back(4*pos,end-pos);
        }
        // Budget limits new proofs. Finish splicing the bounded prefix
        // even if the last successful proof exhausted the budget. Only a
        // safety veto can take away an already proven omission.
        if (kept.empty() || generation != gpu.sameGeneration()) {
            s.invalid[5] += s.hit;
            s.hit = 0;
            s.pixels = 0;
        } else {
            runs.swap(kept);
            for (auto& c : j.candidates)
                if (c.omit && c.profile < profiled_.size()) profiled_[c.profile].tuneKey = 0;
        }
    }
    meter.end();
}

void CommandBuffer::logSameSkip(void (*emit)(const char*)) const {
    if (!same_ || !same_->mode || !same_->stats.seen || !emit) return;
    struct Interval {
        samemap::Stats total;
        unsigned count = 0, seq = 0, wall = 0;
        uint64_t last = 0, peak = 0;
    };
    static Interval stats[2];
    static std::mutex lock;
    char line[512], suffix[112]{}, gates[112]{};
    {
        std::lock_guard<std::mutex> g(lock);
        auto& i = stats[same_->mode-1];
        auto& s = same_->stats;
        auto& a = i.total;
        ++i.count;
        a.seen+=s.seen; a.hit+=s.hit; a.pixels+=s.pixels; a.ns+=s.ns;
        i.peak=std::max(i.peak,s.ns);
        for (unsigned k=0;k<6;++k) a.invalid[k]+=s.invalid[k];
        a.busy+=s.busy; a.equal+=s.equal; a.differ+=s.differ;
        i.wall+=s.fallback;
        a.budgetOnly+=s.budgetOnly;
        a.record+=s.record; a.pack+=s.pack; a.lookup+=s.lookup;
        a.maps+=s.maps; a.plans+=s.plans;
        for (unsigned k=0;k<Texture::Matchable;++k) a.gate[k]+=s.gate[k];
        uint64_t now = queue_.gpu().transport().nowNs();
        if (i.last && now-i.last<1000000000ull) return;
        if (same_->mode==2)
            std::snprintf(suffix,sizeof suffix," check equal=%u differ=%u skipped=%u",a.equal,a.differ,a.hit-a.equal-a.differ);
        if (same_->mode==2)
            std::snprintf(gates,sizeof gates," gate=%u/%u/%u/%u/%u/%u/%u/%u",
                a.gate[0],a.gate[1],a.gate[2],a.gate[3],a.gate[4],a.gate[5],a.gate[6],a.gate[7]);
        std::snprintf(line,sizeof line,"same-skip: seen=%u hit=%u px=%llu invalid=%u/%u/%u/%u/%u/%u cpu_us=%llu max=%llu cb=%u seq=%u invalid busy=%u%s budget=%u clock=%u%s record_us=%llu read_us=%llu cmp_us=%llu maps=%u plans=%u!",
            a.seen,a.hit,(unsigned long long)a.pixels,a.invalid[0],a.invalid[1],a.invalid[2],a.invalid[3],a.invalid[4],a.invalid[5],
            (unsigned long long)((a.ns+999)/1000),(unsigned long long)((i.peak+999)/1000),i.count,++i.seq,a.busy,suffix,a.budgetOnly,i.wall,gates,
            (unsigned long long)((a.record+999)/1000),(unsigned long long)((a.pack+999)/1000),
            (unsigned long long)((a.lookup+999)/1000),a.maps,a.plans);
        i.last=now; i.peak=i.count=i.wall=0; a={};
    }
    emit(line);
}

void CommandBuffer::setSameMap(unsigned nth, unsigned window, unsigned threshold) {
    if (!nth || !window || window > 2 || same_ || counts_.draws || a6xx::kChipId != 0x06050002u) return;
    same_ = std::make_shared<samemap::Job>();
    same_->nth = nth;
    same_->win = window;
    same_->threshold = threshold;
}

void CommandBuffer::sameWrite(const Bo* bo) {
    auto& j = *same_;
    if (!j.mode) ++j.writes[bo]; // same_probe only, skip uses the submit list
}

void CommandBuffer::sameAppend(CommandBuffer& other) {
    if (same_) same_->append = true;
    other.same_.reset();
}

void CommandBuffer::sameDraw(const Program& p, const RenderPass& a, const Draw& d, const Bindings& vs,
                                    const Bindings& fs, bool first, bool ordered, bool safe) {
    auto& j = *same_;
    if (j.mode) {
        auto& s = j.stats;
        if (!first) {
            j.rejectLast(open_->sameIdx);
            open_->sameIdx = ~size_t(0);
            return;
        }
        ++s.seen;
        if (!safe || !ordered || (open_->gmem && !open_->dual) || open_->smallTile ||
            profileDraws_ || glass_ || passClock_ || !samemap::Candidate::eligible(p,a,d)) {
            ++s.invalid[0];
            return;
        }
        if (j.candidates.size() >= 32) { s.refuse(false); return; }
        if (j.mode == 1 && s.ns >= j.budget) { s.refuse(true); return; }
        const uint64_t start=s.ns, wall=s.wall;
        samemap::Meter timer{queue_.gpu().transport(), s};
        if (j.candidates.empty() && !j.candidates.capacity()) j.candidates.reserve(32);
        open_->sameIdx = j.candidates.size();
        auto& c = j.candidates.emplace_back();
        c.area = uint64_t(a.color0->width()) * a.color0->height();
        c.why = c.describe(p,a,d,vs,fs,&j.plans);
        timer.end(true);
        c.recordNs=s.ns-start;
        c.recordWall=s.wall-wall;
        if (c.why) {
            j.rejectLast(open_->sameIdx);
            open_->sameIdx = ~size_t(0);
        }
        return;
    }
    if (!first) {
        if (!j.candidates.empty()) j.candidates.back().why = "multi";
        return;
    }
    if (j.candidates.size() >= samemap::Passes) { j.overflow = true; return; }
    auto& c = j.candidates.emplace_back();
    c.ordinal = unsigned(j.candidates.size()-1);
    c.area = uint64_t(a.color0->level(a.level).width) * a.color0->level(a.level).height;
    c.why = !ordered ? "order" : !safe ? "state" : c.describe(p,a,d,vs,fs);
}

// Called under the submitting queue lock, after encoding and upload
// relocation, before GPU::submit advances the target's write serial.
void CommandBuffer::sameSubmit(size_t words) {
    using namespace samemap;
    auto& j = *same_;
    auto& slot = queue_.sameWindows_[j.win-1];
    if (!slot) slot = std::make_shared<Window>();
    auto& w = *slot;
    const auto serial = ++queue_.sameSerial_;
    if (w.frames >= Frames) return;
    if (!w.frames) {
        if (words < j.threshold || ++w.heavy != j.nth) return;
        // Only the selected queue owns this window in the process.
        static std::atomic<bool> taken[2]{};
        if (j.threshold && taken[j.win-1].exchange(true)) { w.frames = Frames; return; }
    } else if (serial != w.expected) ++w.bad;
    w.expected = serial+1;
    const auto begin = queue_.gpu().transport().nowNs();
    if (j.overflow || j.append || !error_.empty()) ++w.bad;
    j.done = std::make_shared<std::atomic<int>>(0);
    Tally tally[2];
    uint64_t area = 0;
    for (auto& c : j.candidates) {
        area += c.area;
        Entry now;
        now.frame = w.frames;
        now.done = j.done;
        if (const char* why = j.append ? "append" : c.read(now,j.writes)) {
            for (auto& t : tally) t.note(4,c.area,why);
            continue;
        }
        for (unsigned k = 0; k < 2; ++k) classify(w,c,now,k,tally[k],j);
        w.past.push_back(std::move(now));
    }
    const auto end = queue_.gpu().transport().nowNs();
    for (unsigned k = 0; k < 2; ++k) {
        const auto& t = tally[k];
        char buf[196];
        for (auto& [reason,n] : t.why) {
            std::snprintf(buf,sizeof buf,"same: unknown win=%u f=%u k=%c why=%s n=%u!",
                          j.win,w.frames,"wn"[k],reason.c_str(),n);
            j.lines.emplace_back(buf);
        }
        std::snprintf(buf,sizeof buf,"same: frame win=%u f=%u q=@ k=%c n=%zu px=%llu",
                      j.win,w.frames,"wn"[k],j.candidates.size(),(unsigned long long)area);
        std::string row = buf;
        for (unsigned i = 0; i < 5; ++i) {
            w.totals[k][i] += t.n[i];
            row += " " + std::string(1,"ABCDU"[i])+"="+std::to_string(t.n[i])+"/"+std::to_string(t.px[i]);
        }
        j.lines.push_back(row+" us="+std::to_string((end-begin)/1000)+"!");
    }
    j.candidates.clear();
    if (++w.frames == Frames) {
        j.lines.emplace_back("same: end win="+std::to_string(j.win)+" frames="+std::to_string(Frames)+
            " w="+totals(w.totals[0])+" n="+totals(w.totals[1])+" bad="+std::to_string(w.bad)+"!");
        w.past.clear();
    }
}

void CommandBuffer::logSameMap(void (*emit)(const char*)) const {
    if (!same_ || !emit || status() != kCompleted) return;
    for (auto line : same_->lines) {
        auto pos = line.find("q=@");
        if (pos != std::string::npos) line.replace(pos+2,1,std::to_string(fence_));
        emit(line.c_str());
    }
}

void CommandBuffer::setGlass(uint32_t nth, uint32_t window, bool inputs) {
    if (!nth || !window || window > 2 || glass_ || counts_.draws || a6xx::kChipId != 0x06050002u) return;
    glass_ = std::make_unique<Glass>();
    glass_->inputs = inputs;
    glass_->nth = nth;
    glass_->window = window;
}

void CommandBuffer::instrumentGlass() {
    // Eligibility depends on the final, uninstrumented IB1 length, just
    // like tl: Q. Sample the Nth heavy job once per window per process.
    static std::atomic<unsigned> seen[2][2]{};
    auto& g = *glass_;
    if (stream_.size() < 28000 || seen[g.inputs][g.window - 1].fetch_add(1) + 1 != g.nth) {
        glass_.reset();
        return;
    }
    if (g.reject) return;
    g.reject = "conflict";
    if (perfStamps_ || profileDraws_ || g.draws.empty() || g.draws.size() != counts_.draws || uses_.size() > 8192 - 3 ||
        stream_.size() > pm4::kMaxIbWords - 128) return;
    g.words = uint32_t(stream_.size());
    g.reject = "budget";
    size_t capacity = 0;
    for (auto& d : g.draws) {
        d.slot = g.slots;
        if (g.slots >= 8192 || d.tiles > 8192 - g.slots) return;
        g.slots += std::max(d.tiles, 1u);
        if (!d.tiles) capacity += glassExtra + 8;
    }
    for (const auto& r : g.replays) {
        if (!r.count || r.first >= g.draws.size() || r.count > g.draws.size() - r.first) return;
        size_t n = r.words + r.count * glassExtra;
        if (n > pm4::kMaxIbWords) return;
        capacity += n * g.draws[r.first].tiles;
    }
    if (capacity > (12u << 18)) return;   // 12 MiB of PM4, no image copies
    g.reject = "storage";
    std::string why;
    auto stamps = queue_.takeBuffer(glassBytes * g.slots, &why);
    if (!stamps) return;
    auto code = queue_.takeBuffer(4 * capacity, &why, false);
    if (!code) return;
    memset(stamps->contents(), 0, glassBytes * g.slots);

    // Work on a copy until *every* patch has checked out. The render
    // bodies live in CPU-owned, retained command memory. The binning
    // pass keeps the original body. Never grow a conditional region in
    // IB1 and never insert or move a draw inside a state group.
    g.reject = "packet";
    auto top = stream_.words();
    size_t used = 0;
    auto install = [&](size_t at, const pm4::Stream& body) {
        if (body.size() > capacity - used || body.size() > pm4::kMaxIbWords || at + 4 > top.size()) return false;
        memcpy(static_cast<uint32_t*>(code->contents()) + used, body.words().data(), body.size() * 4);
        const uint64_t gpu = code->gpuAddress() + 4 * used;
        top[at] = pm4::type7(pm4::kIndirectBuffer, 3);
        top[at+1] = uint32_t(gpu);
        top[at+2] = uint32_t(gpu >> 32);
        top[at+3] = uint32_t(body.size());
        used += body.size();
        return true;
    };
    auto draw = [&](pm4::Stream& out, const uint32_t* data, size_t size, size_t& pos,
                    Glass::Draw& d, unsigned tile) {
        if (d.at < pos || d.at >= size) return false;
        const auto h = pm4::decode(data[d.at]);
        if (h.kind != pm4::Header::kCommand || (h.count != 3 && h.count != 7) ||
            h.count >= size - d.at || (h.opcode != a6xx::CP_DRAW_INDX_OFFSET && h.opcode != pm4::kNop)) return false;
        if (h.opcode == pm4::kNop) d.maySkip = true;
        if (d.at > pos) out.appendWords(data + pos, d.at - pos);
        const uint64_t dst = stamps->gpuAddress() + glassBytes * (d.slot + tile);
        if (h.opcode != pm4::kNop) glassStamp(out, dst, false);
        out.appendWords(data + d.at, 1 + h.count);
        if (h.opcode != pm4::kNop) glassStamp(out, dst, true);
        pos = d.at + 1 + h.count;
        return true;
    };
    for (const auto& r : g.replays) {
        unsigned tile = 0;
        bool bin = r.bin;
        if (r.end > top.size()) return;
        for (size_t at = r.begin; at < r.end;) {
            const auto h = pm4::decode(top[at]);
            if (h.kind == pm4::Header::kBad || h.count >= r.end - at) return;
            if (h.kind == pm4::Header::kCommand && h.opcode == pm4::kIndirectBuffer &&
                h.count == 3 && (top[at+1] | (uint64_t(top[at+2]) << 32)) == r.gpu && top[at+3] == r.words) {
                if (bin) bin = false;
                else {
                    if (tile >= g.draws[r.first].tiles) return;
                    pm4::Stream out;
                    size_t pos = 0;
                    for (size_t i = r.first; i < r.first + r.count; i++)
                        if (!draw(out, r.body, r.words, pos, g.draws[i], tile)) return;
                    if (pos < r.words) out.appendWords(r.body + pos, r.words - pos);
                    if (!install(at, out)) return;
                    ++tile;
                }
            }
            at += h.count + 1;
        }
        if (tile != g.draws[r.first].tiles) return;
    }
    for (auto& d : g.draws) {
        if (d.tiles) continue;
        pm4::Stream out;
        size_t pos = d.at;
        if (!draw(out, top.data(), top.size(), pos, d, 0)) return;
        if (pm4::decode(top[d.at]).opcode == pm4::kNop) continue;
        if (!install(d.at, out)) return;
        if (pos - d.at == 8) top[d.at + 4] = pm4::type7(pm4::kNop, 3);
    }
    pm4::Stream replacement;
    replacement.waitForIdle();
    for (const auto& c : kPerfCounters) {
        uint32_t v;
        switch (c.value) {
            case 0x04dc: v = 29; break;
            case 0x0446: v = 19; break;
            case 0x04aa: v = 37; break;
            case 0x0402: case 0x04b4: case 0x04b6: v = c.countable; break;
            default: continue;
        }
        replacement.registers(c.select, &v, 1);
    }
    const size_t prefix = replacement.size();
    replacement.appendWords(top);
    for (const auto& c : kPerfCounters) {
        if (c.value == 0x04dc || c.value == 0x0446 || c.value == 0x04aa) {
            const uint32_t v = c.countable;
            replacement.registers(c.select, &v, 1);
        }
    }
    if (replacement.size() > pm4::kMaxIbWords) return;
    for (auto& up : uploads_) for (auto& at : up.words) at += prefix;
    stream_ = std::move(replacement);
    keep(code);
    use(*code, false);
    keep(stamps);
    use(*stamps, true);
    g.stamps = std::move(stamps);
    g.reject = nullptr;
    if (g.inputs) {
        auto& timer = queue_.gpu().transport();
        auto start = timer.nowNs();
        for (auto& d : g.draws) if (d.sample) {
            input_probe::inspect(*d.sample);
            d.sample->channels.clear();
            d.sample->position = {};
        }
        g.submitNs = std::max<int64_t>(0, timer.nowNs() - start);
    }
}

void CommandBuffer::logGlass(void (*emit)(const char*)) const {
    if (!glass_ || !emit || status() != kCompleted) return;
    const auto& g = *glass_;
    const char* tag = g.inputs ? "inp" : "glD";
    char s[640];
    // Keep even long variant names within the IOLog limit after the
    // process header. The reader requires consecutive parts and a trailer.
    auto record = [&](const char* payload) {
        char line[160];
        for (unsigned i = 0;; ++i) {
            size_t left = strlen(payload);
            snprintf(line, sizeof line, "%s: q=%u +%u%c%.120s!", tag, fence_, i, left > 120 ? '+' : '=', payload);
            emit(line);
            if (left <= 120) break;
            payload += 120;
        }
    };
    if (g.reject || !g.stamps) {
        snprintf(s, sizeof s, "%s: q=%u skip=%s", tag, fence_, g.reject ? g.reject : "missing");
        emit(s);
        return;
    }
    if (g.inputs) snprintf(s, sizeof s, "begin words=%u draws=%u", g.words, g.samples);
    else snprintf(s, sizeof s, "begin words=%u draws=%u tiles=%u", g.words, unsigned(g.draws.size()), g.slots);
    record(s);
    const auto* data = static_cast<const uint64_t*>(g.stamps->contents());
    std::map<std::string, unsigned> ids;
    unsigned bad = 0, index = 0, executed = 0;
    for (const auto& d : g.draws) {
        if (g.inputs && !d.sample) { ++index; continue; }
        auto it = ids.emplace(d.key, unsigned(ids.size()));
        const unsigned id = it.first->second;
        if (it.second) {
            snprintf(s, sizeof s, "id=%u %s", id, d.key.c_str());
            record(s);
        }
        unsigned hit = 0;
        unsigned long long sum[glassN] = {};
        for (unsigned t = 0; t < std::max(d.tiles, 1u); ++t) {
            const uint64_t* a = data + 2 * glassN * (d.slot + t);
            const uint64_t* b = a + glassN;
            // A skipped IB2 or a late-cull NOP leaves its whole slot zero.
            if (std::all_of(a, b + glassN, [](uint64_t v) { return v == 0; })) {
                if (!d.maySkip) ++bad;
                continue;
            }
            if (!a[0] || b[0] <= a[0] || b[1] <= a[1]) { ++bad; continue; }
            ++hit;
            for (size_t i = 0; i < glassN; ++i) {
                if (b[i] < a[i]) ++bad;
                else sum[i] += b[i] - a[i];
            }
        }
        if (d.sample) {
            auto& sample = *d.sample;
            snprintf(s, sizeof s, "d=%u p=%u i=%u id=%u r=%llu hit=%u group=%c n=%u why=%s",
                     index++, d.pass, d.index, id, sum[2], hit, sample.group, unsigned(sample.fields.size()), sample.why);
            record(s);
            for (auto& f : sample.fields) {
                auto& e = f.error;
                snprintf(s, sizeof s, "v=%u mask=%x kind=%c h=%.8g f=%.8g dh=%.8g df=%.8g",
                         f.slot, f.mask, f.kind, e.corner16, e.corner32, e.diagonal16, e.diagonal32);
                record(s);
            }
            continue;
        }
        snprintf(s, sizeof s, "d=%u p=%u i=%u id=%u G=%u hit=%u clip=%llu t=%llu c=%llu r=%llu h=%llu f=%llu a=%llu x=%llu",
                 index++, d.pass, d.index, id, d.tiles, hit, (unsigned long long)d.clip,
                 sum[0], sum[1], sum[2], sum[3], sum[4], sum[5], sum[6]);
        executed += hit;
        record(s);
    }
    if (g.inputs)
        snprintf(s, sizeof s, "end bad=%u capture_ns=%llu submit_ns=%llu", bad,
                 (unsigned long long)g.captureNs, (unsigned long long)g.submitNs);
    else snprintf(s, sizeof s, "end bad=%u", bad + unsigned(!executed));
    record(s);
}

void CommandBuffer::setPerfCounters() {
    if (perfStamps_ != nullptr || counts_.passes != 0) return;
    if (!counterPair_) setProfile(true);
    std::string why;
    perfStamps_ = queue_.takeBuffer(16 * kNumPerfCounters, &why);
    if (perfStamps_ == nullptr) return;
    memset(perfStamps_->contents(), 0, 16 * kNumPerfCounters);
    keep(perfStamps_);
    stream_.waitForIdle();
    for (uint32_t i = 0; i < kNumPerfCounters; i++) {
        const uint32_t v = kPerfCounters[i].countable;
        stream_.registers(kPerfCounters[i].select, &v, 1);
    }
    perfStamp(false);
}

std::vector<uint64_t> CommandBuffer::perfCounters() const {
    std::vector<uint64_t> out;
    if (status() != kCompleted || perfStamps_ == nullptr) return out;
    const auto* t = static_cast<const uint64_t*>(perfStamps_->contents());
    for (uint32_t i = 0; i < kNumPerfCounters; i++) out.push_back(t[i + kNumPerfCounters] - t[i]);
    return out;
}

double CommandBuffer::perfMicroseconds() const {
    if (status() != kCompleted || !counterPair_ || profileStamps_ == nullptr) return 0;
    const auto* t = static_cast<const uint64_t*>(profileStamps_->contents()) + 2 * kMaxProfiled;
    return double(t[1] - t[0]) / 19.2;
}

std::shared_ptr<Buffer> CommandQueue::vscBuffer(std::string* why) {
    std::lock_guard<std::mutex> g(lock_);
    if (vsc_ == nullptr) vsc_ = newBuffer(gpu_, render::vscBytes(), why);
    return vsc_;
}

void CommandQueue::checkVsc() {
    std::lock_guard<std::mutex> g(lock_);
    if (vsc_ == nullptr || vsc_->contents() == nullptr) return;
    const uint32_t word = *reinterpret_cast<const volatile uint32_t*>(static_cast<const uint8_t*>(vsc_->contents()) + 32ull * render::kVscDrawPitch + render::kVscOverflowAt);
    if (word != 0) vscOverflowed_ = true;
}

bool CommandQueue::preferGmem(uint64_t key) {
    std::lock_guard<std::mutex> g(lock_);
    Tune& t = tune_[key];
    t.passes++;
    // (sysmem first: a kind of pass seen once may not come again, and an untried GMEM pass is the dearer gamble -- 5 ms
    // against 0.13 for a light one)
    if (t.runs[0] == 0) return false;
    if (t.runs[1] == 0) return true;
    const bool better = t.us[1] < t.us[0];
    // (the other mode again now and then, what a pass costs drifting: every 16th pass, or every 64th when the one is
    // dearer by half -- a light pass of CoreAnimation took 5 ms in GMEM against 0.13 in sysmem)
    const double ratio = better ? t.us[0] / t.us[1] : t.us[1] / t.us[0];
    return t.passes % (ratio > 1.5 ? 64 : 16) == 0 ? !better : better;
}

int CommandQueue::likeVerdict(uint64_t key, uint32_t layers) {
    std::lock_guard<std::mutex> g(lock_);
    Tune& t = tune_[key];
    if (layers >= CommandBuffer::kTileLayers && t.runs[0] < 2) return ++t.passes % 16 == 0 ? 0 : 1;
    // (two sysmem times first; count probe passes only once those two exist so async completion never skips the first probe)
    if (t.runs[0] < 2) return 0;
    t.passes++;
    if (t.runs[1] == 0) return t.us[0] >= kHeavySysmemUs && t.passes % 8 == 1 ? 1 : 0;
    const bool heavy = t.us[0] >= kHeavySysmemUs;
    const bool tiles = t.us[1] < (heavy ? 0.95 : 0.85) * t.us[0];
    if (t.passes % kLikeRetry == 0) return tiles ? 0 : (heavy ? 1 : 0);
    return tiles ? 1 : 0;
}

namespace {
uint64_t kindKey(uint64_t kind, uint32_t ordinal) { return kind * 0x100000001b3ull ^ ordinal; }
}  // namespace

uint32_t CommandQueue::splitHints(uint64_t kind, uint32_t ordinal) {
    std::lock_guard<std::mutex> g(lock_);
    auto it = splits_.find(kindKey(kind, ordinal));
    if (it == splits_.end()) return 0;
    uint32_t mask = 0;
    for (const auto& t : it->second.tier)
        if (t.last && t.last <= 16) mask |= 1u << t.last;
    return mask;
}

bool CommandQueue::acceptSplit(uint64_t kind, uint32_t ordinal, uint32_t draws, uint32_t last) {
    if (draws < 96 || ordinal >= CommandBuffer::kMaxProfiled || !kind) return false;
    std::lock_guard<std::mutex> g(lock_);
    auto& h = splits_[kindKey(kind, ordinal)];
    auto& t = h.tier[unsigned(draws >= 128)];
    // Cold attempts are verified at close too. After a change require
    // three matching passes in a row. An alternating cut never oscillates.
    if (!t.repeats) t.repeats = 3;
    else if (t.last != last) t.repeats = 1;
    else if (t.repeats < 3) ++t.repeats;
    t.last = last;
    return t.repeats == 3;
}

uint32_t CommandQueue::lastDraws(uint64_t kind, uint32_t ordinal) {
    std::lock_guard<std::mutex> g(lock_);
    auto it = lastDraws_.find(kindKey(kind, ordinal));
    return it == lastDraws_.end() ? 0 : it->second;
}

uint32_t CommandQueue::lastLayers(uint64_t kind, uint32_t ordinal) {
    std::lock_guard<std::mutex> g(lock_);
    auto it = lastLayers_.find(kindKey(kind, ordinal));
    return it == lastLayers_.end() ? 0 : it->second;
}

void CommandQueue::noteLayers(uint64_t kind, uint32_t ordinal, uint32_t layers) {
    std::lock_guard<std::mutex> g(lock_);
    lastLayers_[kindKey(kind, ordinal)] = layers;
}

void CommandQueue::noteDraws(uint64_t kind, uint32_t ordinal, uint32_t draws) {
    std::lock_guard<std::mutex> g(lock_);
    lastDraws_[kindKey(kind, ordinal)] = draws;
    Peak& p = peakDraws_[kindKey(kind, ordinal)];
    // Hold peak through brief idle pauses (e.g. between Control Center / folder / app transitions) before decaying.
    if (draws >= p.draws || ++p.below >= 24) p.draws = draws, p.below = 0;
}

uint32_t CommandQueue::likelyTouched(uint64_t kind, uint32_t ordinal) {
    std::lock_guard<std::mutex> g(lock_);
    auto it = touched_.find(kindKey(kind, ordinal));
    if (it == touched_.end() || it->second.times == 0) return ~0u;
    uint32_t mask = 0;
    for (uint32_t i = 0; i < kMaxColorOutputs; i++) {
        if (it->second.at[i] != 0 && it->second.times - it->second.at[i] < kLikelyTimes) mask |= 1u << i;
    }
    return mask;
}

void CommandQueue::noteTouched(uint64_t kind, uint32_t ordinal, uint32_t touched) {
    std::lock_guard<std::mutex> g(lock_);
    Touched& t = touched_[kindKey(kind, ordinal)];
    t.times++;
    for (uint32_t i = 0; i < kMaxColorOutputs; i++) {
        if ((touched >> i) & 1) t.at[i] = t.times;
    }
}

uint32_t CommandQueue::peakDraws(uint64_t kind, uint32_t ordinal) {
    std::lock_guard<std::mutex> g(lock_);
    auto it = peakDraws_.find(kindKey(kind, ordinal));
    return it == peakDraws_.end() ? 0 : it->second.draws;
}

void CommandQueue::tuned(uint64_t key, bool gmem, double us) {
    if (!(us > 0)) return;
    std::lock_guard<std::mutex> g(lock_);
    Tune& t = tune_[key];
    double& avg = t.us[gmem ? 1 : 0];
    // (a time under half the average takes its place: what a pass costs has a floor and its odd times lie above it --
    // the wallpaper's 11 draws into 832x1856 took 173 ms their one time in tiles, against 10.5 in sysmem, and a quarter's
    // weight on the next times would have kept them in sysmem for good, every app opened, logs/153645-run.log)
    const bool first = t.runs[gmem ? 1 : 0]++ == 0;
    avg = first || us < 0.5 * avg ? us : 0.75 * avg + 0.25 * us;
}

void CommandBuffer::stampStart(PassKind kind, uint32_t width, uint32_t height) {
    // Past the stamp limit later tails can reuse the last pair. Never
    // attribute that slot to a particular pass in the interval log.
    if (passLog_ && profiled_.size() == kMaxProfiled) passLogOverflow_ = true;
    if (cost_ && profiled_.size() == kMaxProfiled) cost_->overflow = true;
    if (!(profile_ || tuning_) || profiled_.size() >= kMaxProfiled) return;
    { PassTime t{}; t.kind = kind, t.width = width, t.height = height; profiled_.push_back(std::move(t)); }
    stamp(uint32_t(2 * (profiled_.size() - 1)));
}

void CommandBuffer::stampEnd(size_t pass) {
    if (!(profile_ || tuning_) || profiled_.empty()) return;
    stamp(uint32_t(2 * (pass < profiled_.size() ? pass : profiled_.size() - 1) + 1));
}

void CommandBuffer::enablePassLog(uint32_t width, uint32_t height, bool summary, bool cost) {
    jobSummary_ = summary;
    logCost_ = cost && !summary;
    if (!counterPair_) setProfile(true);
    passLog_ = counterPair_;
    logWidth_ = width;
    logHeight_ = height;
}

// One line per completed command buffer. Keep the counter arithmetic in ticks.
static char passRoute(const CommandBuffer::PassTime& p) {
    if (p.kind == CommandBuffer::kPassClear) return 'C';
    if (p.kind == CommandBuffer::kPassCopy) return 'B';
    if (p.kind == CommandBuffer::kPassDispatch) return 'K';
    if (p.tiles) return 'G';
    return p.sysmemWhy.find("its like weighed ") == 0 ? 'H' : 'S';
}

// Pass timings can leave gaps at either end and between passes. A truncated
// or overlapping profile has no valid decomposition and must say so.
void CommandBuffer::logJob(uint32_t minUs, int (*emit)(const char*, void*), void* context) const {
    const auto* ticks = static_cast<const uint64_t*>(profileStamps_->contents());
    const uint64_t start = ticks[2 * kMaxProfiled], end = ticks[2 * kMaxProfiled + 1];
    if (!start || end <= start || end - start < (uint64_t(minUs) * 96 + 4) / 5) return;
    const size_t n = profiled_.size();
    size_t top[3] = {n, n, n};
    uint64_t sum = 0, prev = start;
    const char* bad = passLogOverflow_ ? "overflow" : n == 0 ? "empty" : nullptr;
    auto duration = [&](size_t i) { return ticks[2*i + 1] - ticks[2*i]; };
    for (size_t i = 0; !bad && i < n; ++i) {
        const uint64_t a = ticks[2*i], b = ticks[2*i+1];
        if (a < prev || b <= a || b > end) {
            bad = "timestamps";
            break;
        }
        sum += b - a;
        prev = b;
        // Keep earlier passes first for equal durations.
        for (size_t j = 0; j < 3; ++j) {
            if (top[j] != n && duration(top[j]) >= b - a) continue;
            for (size_t k = 2; k > j; --k) top[k] = top[k-1];
            top[j] = i;
            break;
        }
    }
    char line[456];
    int used = snprintf(line, sizeof(line), "joblog: f=%u cb=%llu-%llu n=%zu",
                        fence_, (unsigned long long)start, (unsigned long long)end, n);
    if (used < 0 || size_t(used) >= sizeof(line)) return;
    if (bad) {
        snprintf(line + used, sizeof(line) - used, " incomplete=%s", bad);
        emit(line, context);
        return;
    }
    int len = snprintf(line + used, sizeof(line) - used, " sum=%llu gaps=%llu",
                       (unsigned long long)sum, (unsigned long long)(end - start - sum));
    if (len < 0 || size_t(len) >= sizeof(line) - used) return;
    used += len;
    for (size_t i : top) {
        if (i == n) break;
        const PassTime& p = profiled_[i];
        len = snprintf(line + used, sizeof(line) - used, " p=%zu@%llu+%llu/%c/%ux%u/%u/%u/%u",
                       i, (unsigned long long)(ticks[2*i] - start), (unsigned long long)duration(i),
                       passRoute(p), p.width, p.height, p.draws, p.fetches, p.tiles);
        if (len < 0 || size_t(len) >= sizeof(line) - used) return;
        used += len;
    }
    for (const auto& d : logDraws_) {
        if (d.pass == top[0] && d.index == 0) {
            len = snprintf(line + used, sizeof(line) - used, " first=%s/%uw", d.name, d.fsWords);
            if (len < 0 || size_t(len) >= sizeof(line) - used) line[used] = 0;
            break;
        }
    }
    emit(line, context);
}

void CommandBuffer::logPasses(uint32_t minUs, uint32_t draws, int (*emit)(const char*, void*), void* context) const {
    if (status() != kCompleted || !passLog_ || !emit || !profileStamps_ || !fence_) return;
    if (jobSummary_) return logJob(minUs, emit, context);
    const auto* ticks = static_cast<const uint64_t*>(profileStamps_->contents());
    const uint64_t start = ticks[2 * kMaxProfiled], end = ticks[2 * kMaxProfiled + 1];
    if (!start || end <= start) return;
    const size_t count = profiled_.size() - (passLogOverflow_ ? 1 : 0);
    // CP_ALWAYS_ON_COUNTER advances 96 ticks every five microseconds.
    const uint64_t threshold = (uint64_t(minUs) * 96 + 4) / 5;
    for (size_t i = 0; i < count; i++) {
        const PassTime& p = profiled_[i];
        if ((logWidth_ && p.width != logWidth_) || (logHeight_ && p.height != logHeight_) || (draws && p.draws != draws)) continue;
        const uint64_t a = ticks[2 * i], b = ticks[2 * i + 1];
        if (a < start || b <= a || b > end || b - a < threshold) continue;
        // One write, including the draw list. Leave room for hm_print's process prefix and any omitted count.
        char line[880];
        const char* kind = p.kind == kPassDraw ? "draw" : p.kind == kPassCopy ? "copy" : p.kind == kPassClear ? "clear" : "dispatch";
        const int n = snprintf(line, sizeof(line),
            "passlog: f=%u cb=%llu-%llu host_us=%llu-%llu p=%zu/%zu pt=%llu-%llu us=%.2f %s %ux%u %s tiles=%u draws=%u fetch=%u",
            fence_, (unsigned long long)start, (unsigned long long)end,
            (unsigned long long)(hostTimes_.submit / 1000), (unsigned long long)(hostTimes_.fence / 1000),
            i, count, (unsigned long long)a, (unsigned long long)b, double(b - a) / 19.2,
            kind, p.width, p.height, p.tiles ? "gmem" : p.kind == kPassDraw ? "sysmem" : "-", p.tiles, p.draws, p.fetches);
        if (n < 0 || size_t(n) >= sizeof(line)) continue;
        size_t used = size_t(n);
        if (fetchLog_) {
            int extra = snprintf(line + used, sizeof(line) - used, " converted=%u over=%u", p.converted, p.over);
            if (extra < 0 || size_t(extra) >= sizeof(line) - used) continue;
            used += size_t(extra);
        }
        uint32_t listed = 0;
        const PassCost* cost = logCost_ && p.kind == kPassDraw && i < logCosts_.size() ? &logCosts_[i] : nullptr;
        if (cost) {
            const int summary = snprintf(line + used, sizeof(line) - used,
                " clip_px=%llu est_wp=%llu in=%llu/%llu/%llu out=%x/%x/%x",
                (unsigned long long)cost->pixels, (unsigned long long)cost->estimate, (unsigned long long)cost->inputs,
                (unsigned long long)cost->ubwc, (unsigned long long)cost->surfaces, cost->attached, cost->compressed, cost->external);
            if (summary < 0 || size_t(summary) >= sizeof(line) - used) continue;
            used += size_t(summary);
            if (p.tiles) {
                const int masks = snprintf(line + used, sizeof(line) - used, " lscr=%x/%x/%x/%x bin=%u cond=%u cont=%u",
                    cost->load, cost->store, cost->clear, cost->resolve, unsigned(cost->binned), unsigned(cost->conditional),
                    unsigned(cost->continued));
                if (masks < 0 || size_t(masks) >= sizeof(line) - used) continue;
                used += size_t(masks);
            }
        }
        for (size_t j = 0; j < (cost ? cost->kept : logDraws_.size()); ++j) {
            const PassDraw& d = cost ? cost->top[j].draw : logDraws_[j];
            if (d.pass != i) continue;
            char label[192];
            int len = snprintf(label, sizeof(label), " %u:%s/%uw/%uv/%ux%u", d.index, d.name, d.fsWords, d.vertices, d.width, d.height);
            if (logColour_ && j < colours_.size() && len >= 0 && size_t(len) < sizeof(label)) {
                const auto& cs = colours_[j];
                const auto& o = cs.out;
                const auto& t = cs.in;
                const int more = snprintf(label + len, sizeof(label) - size_t(len),
                    "[L%u=#%llu%c%u:%u:%u n%u t%u=#%llu%c%u:%u:%u:%ux%u]",
                    o.slot, (unsigned long long)o.id, o.surface ? 'S' : 'B', o.alias, o.format, unsigned(o.tag),
                    cs.sampled, t.slot, (unsigned long long)t.id, t.surface ? 'S' : 'B', t.alias, t.format, unsigned(t.tag),
                    t.width, t.height);
                if (more < 0 || size_t(more) >= sizeof(label) - size_t(len)) break;
                len += more;
            }
            if (d.selection && len >= 0 && size_t(len) < sizeof(label)) {
                const int nTag = snprintf(label + len, sizeof(label) - size_t(len), "@%u.%u%c",
                                          uint32_t(d.selection >> 24), unsigned((d.selection >> 8) & 0xffff), int(d.selection & 0xff));
                if (nTag < 0) break;
                len += nTag;
            }
            if (cost && len >= 0 && size_t(len) < sizeof(label)) {
                const auto& rank = cost->top[j];
                const int tag = snprintf(label + len, sizeof(label) - size_t(len), ":wp=%llu,in=%u/%u/%u",
                                         (unsigned long long)rank.estimate, rank.inputs, rank.ubwc, rank.surfaces);
                if (tag < 0) break;
                len += tag;
            }
            if (len < 0 || size_t(len) >= sizeof(label) || used + size_t(len) + 24 > sizeof(line)) break;
            memcpy(line + used, label, size_t(len) + 1);
            used += size_t(len);
            listed++;
        }
        if (listed < p.draws) snprintf(line + used, sizeof(line) - used, " omitted=%u", p.draws - listed);
        if (!emit(line, context)) break;
    }
}

void CommandBuffer::drawStamp(uint32_t slot) {
    if (drawStamps_ == nullptr) {
        std::string why;
        drawStamps_ = queue_.takeBuffer(16 * kMaxProfiledDraws, &why);
        if (drawStamps_ == nullptr) {
            profileDraws_ = false;
            return;
        }
        memset(drawStamps_->contents(), 0, 16 * kMaxProfiledDraws);
        keep(drawStamps_);
    }
    const uint64_t at = drawStamps_->gpuAddress() + 8ull * slot;
    stream_.waitForIdle();
    const uint32_t w[3] = {a6xx::CP_REG_TO_MEM_0_REG(0x0980) | a6xx::CP_REG_TO_MEM_0_CNT(2) | a6xx::CP_REG_TO_MEM_0_64B, uint32_t(at),
                           uint32_t(at >> 32)};
    stream_.packet(a6xx::CP_REG_TO_MEM, w, 3);
    use(*drawStamps_, true);
}

std::vector<CommandBuffer::DrawTime> CommandBuffer::drawTimes() const {
    std::vector<DrawTime> out = drawsProfiled_;
    if (drawStamps_ == nullptr) return out;   // (none timed: every one drawn in tiles, its time 0)
    const auto* t = static_cast<const uint64_t*>(drawStamps_->contents());
    for (size_t i = 0; i < out.size(); i++) {
        const int32_t s = out[i].slot;
        out[i].us = s >= 0 && t[2 * s + 1] > t[2 * s] ? double(t[2 * s + 1] - t[2 * s]) / 19.2 : 0.0;
    }
    return out;
}

std::vector<CommandBuffer::PassTime> CommandBuffer::passTimes() const {
    std::vector<PassTime> out = profiled_;
    if (profileStamps_ == nullptr) return {};
    const auto* t = static_cast<const uint64_t*>(profileStamps_->contents());
    for (size_t i = 0; i < out.size(); i++) {
        out[i].us = t[2 * i + 1] > t[2 * i] ? double(t[2 * i + 1] - t[2 * i]) / 19.2 : 0.0;
    }
    return out;
}

bool CommandBuffer::refuseWork(const std::string& why) {
    if (!skipRefused_) {
        return fail(why);
    }
    skipped_++;
    lastSkipped_ = why;
    return false;
}

void CommandBuffer::addCompletedHandler(std::function<void(CommandBuffer&)> handler) {
    if (status_ <= kEnqueued) {
        handlers_.push_back(std::move(handler));
    }
}

void CommandBuffer::enqueue() {
    Status expected = kNotEnqueued;
    status_.compare_exchange_strong(expected, kEnqueued);
}

void CommandBuffer::enableSubmitCost(unsigned window) {
    cost_ = std::make_unique<SubmitCost>();
    cost_->window = window;
}

void CommandBuffer::beginSubmitCost() {
    if (cost_) cost_->at[SubmitCost::Start] = queue_.gpu().transport().nowNs();
}

bool CommandBuffer::logSubmitPasses(void (*emit)(const char*)) const {
    if (!cost_ || !emit || !fence_ || status() != kCompleted || cost_->overflow || !profileStamps_ || profiled_.empty())
        return false;
    const auto* t = static_cast<const uint64_t*>(profileStamps_->contents());
    for (size_t i = 0; i < profiled_.size(); ++i) {
        const auto& p = profiled_[i];
        const auto& m = cost_->passes[i];
        // Read only stamps already emitted by the profiler. Index i is
        // zero-based. In src the bit i names the writer of a bound input.
        const uint64_t a = t[2*i], b = t[2*i+1];
        char line[192];
        snprintf(line, sizeof(line), "edP: q=%u p=%zu/%zu k=%u %ux%u d=%u f=%u t=%u us=%u fs=%u prev=%u src=%llx ls=%u%u x=%x end=%x!",
                 fence_, i, profiled_.size(), unsigned(p.kind), p.width, p.height, p.draws, p.fetches, p.tiles,
                 a && b > a ? unsigned((b-a) / 19.2 + 0.5) : 0, m.largestFS, m.previous,
                 (unsigned long long)m.sampled, m.load, m.store, m.extra, m.tail);
        emit(line);
    }
    return true;
}

// Select by actual native pass and final route at completion. In particular,
// don't let a small intervening pass or the 32-pass editor cutoff hide the
// first compositor pass. No extra GPU packets, raw addresses or surface data.
bool CommandBuffer::logFrameMap(void (*emit)(const char*), std::atomic<unsigned>& seen) const {
    if (!cost_ || !emit || !fence_ || status() != kCompleted || cost_->overflow || !profileStamps_ ||
        profiled_.empty() || profiled_.size() > kMaxProfiled) return false;
    const auto* t = static_cast<const uint64_t*>(profileStamps_->contents());
    // The early scroll prefix also has a large tiled pass, but later
    // in the frame. Reserve one sample specifically for the first pass.
    const auto& head = profiled_.front();
    const auto& primary = cost_->passes[0];
    const bool hasScroll = head.kind == kPassDraw && head.width == 1080 && head.height == 2400 &&
        head.tiles == 30 && head.draws >= 60 && head.fetches && 2 * head.fetches < head.draws &&
        primary.samples == 1 && primary.format == uint32_t(PixelFormat::kBGRA8Unorm) &&
        primary.load == unsigned(LoadAction::kLoad) && primary.store == unsigned(StoreAction::kStore);
    unsigned mask = 0, nativeShapes = 0;
    bool split = false, vetoed = false;
    for (size_t i = 0; i < profiled_.size(); ++i) {
        if (!t[2*i] || t[2*i+1] <= t[2*i] || (i && t[2*i] < t[2*i-1])) return false;
        const auto& p = profiled_[i];
        if (p.kind != kPassDraw) continue;
        // A sysmem pass and a later tiled one can share the same frame
        // duration and large-pass route. Sample the short pass by its
        // own final route, including a ten-tile plan redirected to sysmem.
        const auto& m = cost_->passes[i];
        split |= m.splitAt != 0;
        vetoed |= m.splitReason && !m.splitAt;
        if (p.width == 1080 && p.height == 2400 && (p.tiles == 10 || m.singleChanged) && m.samples == 1 &&
            m.format == uint32_t(PixelFormat::kBGRA8Unorm) &&
            m.load == unsigned(LoadAction::kLoad) && m.store == unsigned(StoreAction::kStore)) {
            if (p.draws == 5 && !p.fetches) nativeShapes |= 1;
            if (p.draws == 8 && p.fetches == 1) nativeShapes |= 2;
            if (p.draws == 11 && p.fetches == 1) nativeShapes |= 4;
        }
        if (p.width == 1088 && p.height == 2432 && p.draws >= 10) mask |= 8;
        if (p.width == 1080 && p.height == 2400 && p.draws >= 60)
            mask |= cost_->passes[i].changed ? 4u : p.tiles ? 2u : 1u;
    }
    mask = SubmitCost::frameGroup(mask, t[2 * profiled_.size() - 1] - t[0], cost_->window);
    // One split and one veto per window, even if the duration and
    // original tile route have already been sampled.
    if (split && cost_->window <= 2) mask |= 1u << (cost_->window == 2 ? 19 : 18);
    if (vetoed && cost_->window <= 2) mask |= 1u << (cost_->window == 2 ? 21 : 20);
    if (hasScroll && cost_->window <= 2) mask |= 1u << (cost_->window == 2 ? 31 : 30);
    // A single-window capture uses 0 instead of 1. The dual-window
    // capture uses 1 then 2, leaving bits 30 and 31 available.
    if (cost_->window <= 2) mask |= nativeShapes << (cost_->window == 2 ? 27 : 24);
    if (!mask || !(mask & ~seen.fetch_or(mask))) return false;
    for (size_t i = 0; i < profiled_.size(); ++i) {
        const auto& p = profiled_[i];
        const auto& m = cost_->passes[i];
        char line[384], detail[96] = {};
        if (cover_) snprintf(detail, sizeof(detail), " dead=%u hidden=%u load=%u known=%u full=%u veto=%x!",
                             m.dead, m.hidden, m.coverLoad, m.known, m.full, m.veto);
        snprintf(line, sizeof(line), "frP: q=%u p=%zu/%zu k=%u %ux%u fmt=%u s=%u d=%u f=%u t=%u us=%u fs=%u prev=%u src=%llx"
                 " in=%ux%u/%u ls=%u%u gm=%x/%x px=%u cond=%u changed=%u fx=%u/%u/%u route=%c x=%x end=%x!%s",
                 fence_, i, profiled_.size(), unsigned(p.kind), p.width, p.height, m.format, m.samples,
                 p.draws, p.fetches, p.tiles, unsigned((t[2*i+1] - t[2*i])/19.2 + 0.5), m.largestFS, m.previous,
                 (unsigned long long)m.sampled, m.inputW, m.inputH, m.input, m.load, m.store, m.tileLoad,
                 m.tileStore, m.region, unsigned(m.conditional), unsigned(m.changed),
                 m.blur, m.downsample, m.glass, passRoute(p), m.extra, m.tail, detail);
        emit(line);
        if (!passClock_ || passClock_->reject) logSmallPass(emit, fence_, i, m);
        if (m.splitReason) {
            snprintf(line, sizeof(line), "frP: split q=%u p=%zu draws=%u why=%s last=%d cut=%u tiles=%u+%u gm=%x/%x%s!",
                     fence_, i, p.draws, m.splitReason, int(m.splitLast) - 1, m.splitAt, m.splitFirst, m.splitRest, m.tileLoad,
                     m.tileStore, m.splitAt ? "+1/1" : "");
            emit(line);
        }
        if (p.width >= 512 && p.height >= 512 && (m.spans[0][0].count | m.spans[0][1].count | m.spans[1][0].count | m.spans[1][1].count)) {
            const auto& c = m.spans;
            snprintf(line, sizeof(line), "frP: att q=%u p=%zu d=%u t=%u c1w=%u-%u/%u c1r=%u-%u/%u c2w=%u-%u/%u c2r=%u-%u/%u at=%u,%u-%u,%u!", fence_, i, p.draws, p.tiles,
                     c[0][0].first, c[0][0].last, c[0][0].count, c[0][1].first, c[0][1].last, c[0][1].count,
                     c[1][0].first, c[1][0].last, c[1][0].count, c[1][1].first, c[1][1].last, c[1][1].count, m.wide[0], m.wide[1], m.wide[2], m.wide[3]);
            emit(line);
        }
        if (gmemSingle_ && p.kind == kPassDraw && p.width == 1080 && p.height == 2400 &&
            ((p.draws >= 8 && p.draws <= 11 && p.fetches == 1) || p.draws >= 60)) {
            snprintf(line, sizeof(line), "frP: rt q=%u p=%zu ubwc=%u surf=%u host=%u half_out=%u prefix=%x!",
                     fence_, i, unsigned(m.rtCompressed), unsigned(m.rtSurface), unsigned(m.rtHost),
                     unsigned(m.halfOutput), unsigned(m.singleOK));
            emit(line);
        }
        if (m.prefixDraws && p.tiles) {
            snprintf(line, sizeof(line), "frP: order q=%u p=%zu prefix=%u ordered=%u bridge=%u!",
                     fence_, i, m.prefixDraws, p.draws - m.prefixDraws, unsigned(p.fetches != 0));
            emit(line);
        }
        if (m.singleChanged) {
            snprintf(line, sizeof(line), "frP: single q=%u p=%zu from=10 changed=1!", fence_, i);
            emit(line);
        }
        if (p.kind == kPassDraw && p.width == 1080 && p.height == 2400 && m.format == uint32_t(PixelFormat::kBGRA8Unorm) &&
            p.draws <= 16 && p.fetches <= 1) {
            // Keep the historical input-mask record parseable. All draws
            // retain the regular framebuffer ordering policy.
            snprintf(line, sizeof(line), "frP: plain q=%u p=%zu n=%u normal=0 fetch=%x blend=%x tex=%x ubwc=%x surf=%x native=%x clip=%x"
                     " first=%u/%ux%u/%u/%x/%x!",
                     fence_, i, p.draws, unsigned(m.fetch), unsigned(m.blend), unsigned(m.sampledFS),
                     unsigned(m.ubwcFS), unsigned(m.surfaceFS), unsigned(m.nativeFS), unsigned(m.fullClip),
                     cost_->firstSample(unsigned(i)), m.firstW, m.firstH, m.firstFormat,
                     unsigned(m.firstDraws), unsigned(m.otherDraws));
            emit(line);
        }
        if (t[2*i+1] - t[2*i] < 19200u / 2) continue;   // (half a millisecond)
        size_t used = 0;
        unsigned held = 0;
        const auto flush = [&] {
            if (held != 0) emit(line);
            held = 0;
            used = 0;
        };
        for (const SubmitCost::Shape& s : cost_->shapes) {
            if (s.pass != i) continue;
            if (held == 0) used = size_t(snprintf(line, sizeof(line), "frP: rects q=%u p=%zu", fence_, i));
            char what[40];
            if (s.known) snprintf(what, sizeof(what), "%.0f,%.0f-%.0f,%.0f", s.box[0], s.box[1], s.box[2], s.box[3]);
            else snprintf(what, sizeof(what), "why%u", unsigned(s.code));
            used += size_t(snprintf(line + used, sizeof(line) - used, " %u:%s*%u/%s/%s", unsigned(s.draw), what, unsigned(s.quads), s.flags, s.name));
            if (++held == 4) flush();
        }
        flush();
    }
    return true;
}

void CommandBuffer::logSubmitCost(void (*emit)(const char*)) const {
    if (!cost_ || !emit || !fence_ || status() != kCompleted || !cost_->valid()) return;
    using C = SubmitCost;
    char line[192];
    const auto& s = *cost_;
    snprintf(line, sizeof(line), "edU: q=%u total=%u prep=%u end=%u ib=%u bo=%u copy=%u lock=%u sync=%u pack=%u call=%u tail=%u!",
        fence_, unsigned((s.at[C::Publish] - s.at[C::Start]) / 1000), s.us(C::Prepare), s.us(C::EndPass), s.us(C::SplitIB),
        s.us(C::GetBo), s.us(C::Copy), s.us(C::QueueLock), s.us(C::Faults), s.us(C::Pack), s.us(C::Call), s.us(C::Publish));
    emit(line);
}

void CommandBuffer::commit() {
    if (status_ > kEnqueued) {
        return;  // Metal asserts here; committing twice does nothing at all in this driver
    }
    queue_.submit(shared_from_this());
}

void CommandBuffer::waitUntilCompleted() {
    std::unique_lock<std::mutex> g(lock_);
    // (a buffer never committed is not waited for: Metal would wait forever, which helps nobody)
    done_.wait(g, [this] { return finished_ || status_ <= kEnqueued; });
}

namespace {
/*
 * The lists of buffers command buffers used (CommandBuffer::use), their memory kept for the next: a list grew from nothing
 * every frame -- CoreAnimation's some 245 draws a frame, several buffers each --, every doubling a copy and every large
 * free a madvise, the madvise 2 to 9 % of backboardd's draw calls while Control Center opened (metal_fps=sample, smp4,
 * 28.11). Any thread's, a few at most.
 */
struct SpareUses {
    std::mutex lock;
    std::vector<std::vector<BoUse>> kept;
};
SpareUses& spareUses() {
    static SpareUses* s = new SpareUses;   // (never destroyed: a buffer may be destroyed as the process exits)
    return *s;
}
constexpr size_t kSpareUses = 4;
}  // namespace

namespace sparepass {
void* take();
void give(void* p, void (*destroy)(void*));
}  // namespace sparepass

CommandBuffer::~CommandBuffer() {
    // (a buffer never completed may be destroyed with the GPU still on it -- an error -- and its stamps are then not
    // given back; one that completed has had its readers. Nor are a quarantined one's, which has let go of its queue:
    // the GPU may still write them, and the queue may be gone)
    if (finished_ && owner_ != nullptr) {
        queue_.giveBuffer(std::move(profileStamps_));
        queue_.giveBuffer(std::move(drawStamps_));
        if (passClock_) queue_.giveBuffer(std::move(passClock_->stamps));
        if (glass_) queue_.giveBuffer(std::move(glass_->stamps));
    }
    // the record of its last pass, with its streams' memory, for the next command buffer's first pass (render.cpp)
    if (sparePass_ != nullptr) sparepass::give(sparePass_.release(), [](void* p) { delete static_cast<OpenPass*>(p); });
    dropWriters();   // (one recorded and never committed: its buffers are kept until after this)
    // ...and its list of the buffers it used, for the next one's (CommandQueue::commandBuffer)
    if (uses_.capacity() != 0) {
        SpareUses& u = spareUses();
        std::lock_guard<std::mutex> g(u.lock);
        if (u.kept.size() < kSpareUses) {
            uses_.clear();
            u.kept.push_back(std::move(uses_));
        }
    }
}

void CommandBuffer::finish(Status s, bool recycle) {
    // (the queue kept alive to the end of this, whatever the handlers let go of: on the waiter's thread the waiter
    // holds it too, but a refused commit finishes on the committing thread, a deferred one on the Deferrer's)
    const std::shared_ptr<CommandQueue> queue = owner_;
    // (before anybody is told it is done: whoever waits reads the memory next)
    for (const BoUse& u : uses_) {
        if (u.write && u.bo->host()) queue_.gpu().written(*u.bo);
    }
    if (s != kCompleted) queue_.gpu().sameFault();
    if (same_ && same_->mode == 2 && s == kCompleted) {
        auto& g = queue_.gpu();
        samemap::Meter timer{g.transport(), same_->stats};
        samemap::BytesOf now;
        for (auto& v : same_->checks) {
            auto reason = v.texture->sameSnapshot(now,v.epoch,v.generation,true);
            if (reason != Texture::Matchable) ++same_->stats.gate[reason];
            else if (v.raw == now) ++same_->stats.equal;
            else { ++same_->stats.differ; g.sameFault(); }
        }
        same_->checks.clear();
        timer.end();
    }
    if (same_ && same_->mode == 2 && s != kCompleted) {
        same_->stats.gate[Texture::Finish] += unsigned(same_->checks.size());
        same_->checks.clear();
    }
    if (same_ && same_->done) same_->done->store(s == kCompleted ? 1 : -1);
    if (recycle) dropWriters();
    writersHeld_ = false;   // (not recycled: the GPU may write yet, and they stay counted for good)
    status_ = s;
    if (s == kCompleted && counts_.binnedPasses != 0) queue_.checkVsc();
    if (s == kCompleted && tuning_ && !(passClock_ && passClock_->stamps) && !(glass_ && glass_->stamps)) {
        for (const PassTime& t : passTimes()) {
            if (t.tuneKey != 0) queue_.tuned(t.tuneKey, t.tiles != 0, t.us);
        }
    }
    if (recycle) {
        // the GPU has finished with this buffer, or never had it: its slabs and the memory it kept go back, before the
        // handlers, which touch nothing of them (the stamps they may read are held apart) and may let go of the queue
        clearCaches();
        uploads_.clear();
        kept_.clear();
        slab_.reset();
        groupSlab_.reset();
        queue_.giveSlabs(&slabs_);
        keptAny_.clear();
    }
    hwInited_ = false;
    ccuSysmem_ = false;
    nullTex_.reset();
    // (when !recycle -- a wait that timed out with no reset -- kept_, slab_, slabs_ and keptAny_ stay referenced so none
    // of their memory is freed or pooled while the GPU may still be reading it; the queue quarantines the whole buffer)
    for (auto& h : handlers_) {
        h(*this);
    }
    handlers_.clear();
    {
        std::lock_guard<std::mutex> g(lock_);
        finished_ = true;
    }
    done_.notify_all();
}

bool CommandBuffer::recordUpload(const Buffer& b, size_t word) {
    for (auto& entry : uploads_) {
        if (entry.source.get() != &b) continue;
        entry.words.push_back(word);
        return true;
    }
    uint64_t offset = 0;
    auto source = bufferAt(b.gpuAddress(), &offset);
    if (source.get() != &b || offset) return fail("missing upload source");
    uploads_.push_back({std::move(source), {word}});
    return true;
}

// Only the addresses recorded by the packet writers may change. Validate
// them against the original stream, never scan command data for an address.
// A prior write in another command buffer may have committed first.
bool CommandBuffer::resolveUploads(uint32_t* dst, const std::vector<uint32_t>& words) {
    for (auto& entry : uploads_) {
        const auto& src = *entry.source;
        auto copy = src.uploadCopy();
        for (size_t at : entry.words) {
            if (at >= words.size() || words.size() - at < 2) return false;
            const uint64_t off = (words[at] | (uint64_t(words[at + 1]) << 32)) - src.gpuAddress();
            if (off >= src.length()) return false;
            if (copy) {
                uint64_t address = copy->gpuAddress() + off;
                dst[at] = uint32_t(address);
                dst[at + 1] = uint32_t(address >> 32);
            }
        }
        if (copy) {
            for (auto& u : uses_) if (u.bo == &src.bo()) {
                if (u.write) return false;
                u.bo = &copy->bo();
            }
        }
    }
    return true;
}

bool CommandBuffer::copy(const Buffer& from, uint64_t fromOffset, const Buffer& to, uint64_t toOffset, uint64_t length) {
    if (from.bo().protectedScanout() || to.bo().protectedScanout()) return fail("fb-ubwc: no raw copy of protected scanout");
    closePass(true);
    if (status_ > kEnqueued) {
        return fail("copy after commit");
    }
    if (fromOffset > from.length() || length > from.length() - fromOffset || toOffset > to.length() ||
        length > to.length() - toOffset) {
        return fail("copy outside a buffer");
    }
    if (length == 0) {
        return true;
    }
    if (fromOffset % 4 || toOffset % 4 || length % 4) {
        // the command processor moves words; a copy of bytes goes through the 2D engine instead (a pass of its own).
        // MapKit's snapshot service copies rows of 2 bytes into its textures.
        std::string why;
        Piece table;
        if (!piece(render::kTableBytes, &table, &why)) {
            return fail(std::string("no memory for the copy's table: ") + why);
        }
        pm4::Stream added;
        std::vector<size_t> sources;
        const bool upload = from.bo().readOnlyHost();
        render::encodeBytes(added, from.gpuAddress() + fromOffset, to.gpuAddress() + toOffset, length, table.gpuAddress(), table.contents(),
                            {}, upload ? &sources : nullptr);
        appendStream(stream_, added);
        if (upload && sources.empty()) return fail("untracked byte upload");
        for (size_t at : sources) if (!recordUpload(from, streamWords() - added.words().size() + at)) return false;
        use(from, false);
        use(to, true);
        return true;
    }
    uint64_t words = length / 4, done = 0;
    while (done < words) {
        uint32_t n = uint32_t(std::min<uint64_t>(words - done, kMemcpyMax));
        stream_.memcpy(to.gpuAddress() + toOffset + 4 * done, from.gpuAddress() + fromOffset + 4 * done, n);
        // CP_MEMCPY ends with two address pairs, source first.
        if (from.bo().readOnlyHost() && !recordUpload(from, streamWords() - 4)) return false;
        // what comes after may read what this wrote: the copy lands before the next packet is taken
        stream_.waitMemWrites();
        stream_.waitForMe();
        done += n;
    }
    use(from, false);
    use(to, true);
    return true;
}

bool CommandBuffer::fill(const Buffer& b, uint64_t offset, uint64_t length, uint8_t value) {
    if (b.bo().protectedScanout()) return fail("fb-ubwc: no raw fill of protected scanout");
    closePass(true);
    if (status_ > kEnqueued) {
        return fail("fill after commit");
    }
    if (offset > b.length() || length > b.length() - offset) {
        return fail("fill outside the buffer");
    }
    if (length == 0) {
        return true;
    }
    if (offset % 4 || length % 4) {
        // The command processor writes words. Metal asks for multiples of 4 on macOS alone, so the bytes before the first
        // whole word and after the last go through the 2D engine from a few bytes of the value, as an odd copy does.
        const uint64_t end = offset + length, first = (offset + 3) & ~uint64_t(3), last = end & ~uint64_t(3);
        std::string why;
        Piece source;
        if (!piece(64, &source, &why)) return fail("no memory for a fill's bytes: " + why);
        memset(source.contents(), value, 64);
        auto edge = [&](uint64_t at, uint64_t bytes) {
            Piece table;
            if (!piece(render::kTableBytes, &table, &why)) return fail("no memory for a fill's table: " + why);
            pm4::Stream added;
            render::encodeBytes(added, source.gpuAddress(), b.gpuAddress() + at, bytes, table.gpuAddress(), table.contents());
            appendStream(stream_, added);
            return true;
        };
        use(b, true);
        if (first >= last) return edge(offset, length);   // six bytes at most, and no whole word among them
        if (first != offset && !edge(offset, first - offset)) return false;
        if (last != end && !edge(last, end - last)) return false;
        offset = first;
        length = last - first;
    }
    uint32_t word = uint32_t(value) * 0x01010101u;
    uint64_t words = length / 4, base = b.gpuAddress() + offset;
    // the first words written as they are, ...
    uint32_t head = uint32_t(std::min<uint64_t>(words, kFillHead));
    std::vector<uint32_t> pattern(head, word);
    stream_.memWrite(base, pattern.data(), head);
    stream_.waitMemWrites();
    stream_.waitForMe();
    // ... and the rest copied from what is already filled, twice as much each time
    uint64_t have = head;
    while (have < words) {
        uint32_t n = uint32_t(std::min<uint64_t>(std::min<uint64_t>(have, words - have), kMemcpyMax));
        stream_.memcpy(base + 4 * have, base, n);
        stream_.waitMemWrites();
        stream_.waitForMe();
        have += n;
    }
    use(b, true);
    return true;
}

// --- CommandQueue -----------------------------------------------------------------------------------------------

std::shared_ptr<CommandQueue> CommandQueue::make(Gpu& gpu, std::string* why) {
    uint32_t id = 0;
    int e = gpu.newQueue(0, &id);
    if (e != 0) {
        *why = std::string("the driver gave no submission queue: ") + strerror(e);
        return nullptr;
    }
    std::shared_ptr<CommandQueue> q(new CommandQueue(gpu, id));
    q->thread_ = std::thread([p = q.get(), orphaned = q->orphaned_] { p->waiter(orphaned); });
    return q;
}

CommandQueue::~CommandQueue() {
    {
        std::lock_guard<std::mutex> g(lock_);
        quit_ = true;
    }
    changed_.notify_all();
    if (thread_.get_id() == std::this_thread::get_id()) {
        // the last reference went on the waiter's own thread, after a completed handler let go of the caller's: the
        // thread cannot join itself (std::terminate). Nothing is in flight (each one in flight holds the queue), and the
        // waiter returns as soon as this does, touching nothing of the queue.
        *orphaned_ = true;
        thread_.detach();
    } else if (thread_.joinable()) {
        thread_.join();
    }
    idle_.clear();
    gpu_.closeQueue(id_);
}

std::shared_ptr<CommandBuffer> CommandQueue::commandBuffer() {
    std::shared_ptr<CommandBuffer> cb(new CommandBuffer(shared_from_this()));
    cb->gmem_ = gmemDefault_.load(std::memory_order_relaxed);   // (setGmemDefault: true unless a caller turned it off)
    cb->syncProg_ = syncProgDefault_.load(std::memory_order_relaxed);   // (setSyncProgDefault)
    {
        SpareUses& u = spareUses();
        std::lock_guard<std::mutex> g(u.lock);
        if (!u.kept.empty()) {
            cb->uses_ = std::move(u.kept.back());
            u.kept.pop_back();
            cb->uses_.clear();
        }
    }
    std::lock_guard<std::mutex> g(lock_);
    if (!spareStreams_.empty()) {
        cb->stream_.adopt(std::move(spareStreams_.back()));
        spareStreams_.pop_back();
    }
    return cb;
}

std::shared_ptr<Texture> CommandQueue::nullTexture(std::string* why) {
    std::lock_guard<std::mutex> g(lock_);
    if (null_ == nullptr) {
        TextureDesc d;
        d.format = PixelFormat::kRGBA8Unorm;
        std::shared_ptr<Texture> t = Texture::make(gpu_, d, why);
        // (written, not taken as the kernel's fresh zeros: the zero is the claim, so it is put there in so many words)
        const uint32_t zero = 0;
        if (t == nullptr || !t->replace(0, 0, 1, 1, &zero, 4, why)) return nullptr;
        null_ = std::move(t);
    }
    return null_;
}

namespace {
// the chip's SP cores and fibers an SP (freedreno_devices.py: the 7c+ Gen 3 entry num_ccu 2, the A650's 3; fibers_per_sp
// 128 * 2 * 16 in both -- a6xx.hpp, which the private memory is sized from: per SP, times the SPs, as fd6 and turnip do)
constexpr uint32_t kSpCores = a6xx::kNumSpCores;
constexpr uint32_t kFibersPerSp = a6xx::kFibersPerSp;
}  // namespace

std::shared_ptr<Buffer> CommandQueue::privateMemory(uint32_t bytes, bool perWave, PrivateMemory* out, std::string* why) {
    std::lock_guard<std::mutex> g(lock_);
    const int l = perWave ? 1 : 0;
    if (privatePerFiber_[l] < bytes) {
        uint32_t perFiber = 512;
        while (perFiber < bytes) perFiber *= 2;
        const uint64_t perSp = (uint64_t(perFiber) * kFibersPerSp + 4095) & ~uint64_t(4095);
        std::shared_ptr<Buffer> b = newBuffer(gpu_, perSp * kSpCores, why);
        if (b == nullptr) return nullptr;
        private_[l].push_back(std::move(b));
        privatePerFiber_[l] = perFiber;
    }
    const uint32_t perFiber = privatePerFiber_[l];
    out->address = private_[l].back()->gpuAddress();
    out->perFiber = perFiber;
    out->perSp = uint32_t((uint64_t(perFiber) * kFibersPerSp + 4095) & ~uint64_t(4095));
    out->perWave = perWave;
    return private_[l].back();
}

size_t CommandQueue::idleCommandBuffers() {
    std::lock_guard<std::mutex> g(lock_);
    return idle_.size();
}

std::unique_ptr<Bo> CommandQueue::takeCommandBo(size_t bytes, int* error) {
    {
        std::lock_guard<std::mutex> g(lock_);
        for (auto it = idle_.begin(); it != idle_.end(); ++it) {
            if ((*it)->size() >= bytes) {
                std::unique_ptr<Bo> bo = std::move(*it);
                idle_.erase(it);
                return bo;
            }
        }
    }
    return gpu_.newBo(std::max(bytes, kCommandBo), kBoGpuReadOnly | kBoWriteCombined, error);
}

void dumpStream(const std::vector<BoUse>& uses, uint64_t at, const uint32_t* w, uint64_t n, unsigned depth, unsigned tag) {
    static thread_local std::vector<uint64_t> seen;
    if (depth == 0) seen.clear();
    if (depth > 4 || w == nullptr || std::find(seen.begin(), seen.end(), at) != seen.end()) return;
    seen.push_back(at);
    char line[320];
    for (uint64_t i = 0; i < n; i += 24) {
        int k = snprintf(line, sizeof(line), "aib %u %u %llx %llu %llu", tag, depth, (unsigned long long)at, (unsigned long long)n, (unsigned long long)i);
        for (uint64_t j = i; j < n && j < i + 24; j++) k += snprintf(line + k, sizeof(line) - size_t(k), " %x", w[j]);
        streamDump(line);
    }
    const auto host = [&](uint64_t a, uint64_t words) -> const uint32_t* {
        for (const BoUse& u : uses) {
            const uint64_t base = u.bo->gpuAddress();
            if (a >= base && a + 4 * words <= base + u.bo->size() && u.bo->cpuAddress()) return reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(u.bo->cpu()) + (a - base));
        }
        return nullptr;
    };
    for (uint64_t i = 0; i < n;) {
        const pm4::Header h = pm4::decode(w[i]);
        if (h.kind == pm4::Header::kCommand && h.opcode == pm4::kIndirectBuffer && h.count >= 3) {
            const uint64_t a = w[i + 1] | uint64_t(w[i + 2]) << 32, c = w[i + 3] & 0xfffff;
            dumpStream(uses, a, host(a, c), c, depth + 1, tag);
        }
        if (h.kind == pm4::Header::kCommand && h.opcode == a6xx::CP_SET_DRAW_STATE) {
            for (uint32_t k = 1; k + 2 <= h.count; k += 3) {
                const uint64_t c = w[i + k] & 0xffff, a = w[i + k + 1] | uint64_t(w[i + k + 2]) << 32;
                if (c != 0) dumpStream(uses, a, host(a, c), c, depth + 1, tag);
            }
        }
        i += 1 + h.count;
    }
}

// Metal reports system uptime. Transport::nowNs on the phone includes sleep for kernel deadlines,
// so it is a different clock. Per-pass GPU counter stamps keep their independent origin and units.
static uint64_t hostUptimeNs(Gpu& gpu) {
#if defined(__APPLE__)
    (void)gpu;
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#else
    return uint64_t(gpu.transport().nowNs());
#endif
}

CommandBuffer::DeviceTimes QueueClock::observe(CommandBuffer::HostTimes host, uint64_t start, uint64_t end) {
    // The GPU and the host do not share an epoch. Start with the first observed fence as
    // an upper bound, then tighten it when the waiter wakes with less delay. Only convert
    // deltas, and re-anchor if the counter resets or the host clock stopped during sleep.
    // One tick is 625/12 ns. Discard missing, reversed or implausibly long intervals.
    const uint64_t floor = std::max(previous_, host.accepted);
    CommandBuffer::DeviceTimes t{floor, host.fence, false};
    if (start && end > start && end - start <= UINT64_MAX / 625) {
        const uint64_t duration = (end - start) * 625 / 12;
        if (duration <= host.fence - host.submit) {
            uint64_t projected = host.fence;
            if (tick_ && start >= tick_ && end - tick_ <= UINT64_MAX / 625) {
                const uint64_t delta = (end - tick_) * 625 / 12;
                if (delta <= host.fence - uptime_ && uptime_ + delta >= host.submit)
                    projected = uptime_ + delta;
            }
            tick_ = end;
            uptime_ = projected;
            t.end = std::max(floor, projected);
            t.start = std::max(floor, t.end - std::min(t.end, duration));
            t.sampled = true;
        }
    }
    // No counter pair (profiling off or no stamp storage): retain host bounds in queue order.
    // Leave the kernel timestamps and the actual fence observation untouched.
    previous_ = t.end;
    return t;
}

void CommandQueue::submit(std::shared_ptr<CommandBuffer> cb) {
    cb->committedAt_ = gpu_.transport().nowNs();
    using C = CommandBuffer::SubmitCost;
    C* const cost = cb->cost_.get();
    if (cost) cost->at[C::Prepare] = cb->committedAt_;
    if (!cb->error_.empty()) {
        cb->finish(CommandBuffer::kError);   // a blit that was refused: nothing of it reaches the GPU
        return;
    }
    cb->closePass(true);   // the last pass's tail
    cb->dropCovered();
    if (!cb->frames_.empty()) cb->clearAroundFirstDraw();
    // every command buffer ends with the GPU idle: what Metal's completion promises, that the work is done
    cb->stream_.waitMemWrites();
    cb->stream_.waitForIdle();
    if (cb->counterPair_) {
        cb->stamp(2 * CommandBuffer::kMaxProfiled + 1);
        cb->stream_.waitMemWrites();
    }
    if (cb->perfStamps_) {
        cb->perfStamp(true);
        cb->stream_.waitMemWrites();
    }
    if (cb->passClock_) cb->instrumentPassClock();
    if (cb->glass_) cb->instrumentGlass();
    if (cost) cost->at[C::EndPass] = gpu_.transport().nowNs();
    const std::vector<uint32_t>& w = cb->stream_.words();
    if (cb->passMerge_) cb->merge_.words = uint32_t(w.size()); // stream storage returns to the pool before completion
    // the stream as runs the GPU's IB_SIZE can count, cut between packets: one IB1 a run, run in order (a stream of
    // more than 2^20 words -- some thousands of draws in one command buffer -- was handed over as one, and the command
    // processor ran its size modulo 2^20)
    std::vector<std::pair<uint32_t, uint32_t>> runs = pm4::ibRuns(w);
    if (runs.size() > Gpu::kMaxSubmitCmds) {
        cb->error_ = "a command stream of " + std::to_string(w.size()) + " words: more than the " + std::to_string(Gpu::kMaxSubmitCmds) +
                     " indirect buffers of " + std::to_string(pm4::kMaxIbWords) + " words one submission takes";
        cb->finish(CommandBuffer::kError);
        return;
    }
    for (auto& r : runs) r.first *= 4;   // (in bytes into the command buffer's memory)
    int error = 0;
    if (cost) cost->at[C::SplitIB] = gpu_.transport().nowNs();
    cb->commands_ = takeCommandBo(4 * w.size(), &error);
    if (cb->commands_ == nullptr) {
        cb->error_ = std::string("no memory for the command stream: ") + strerror(error);
        cb->finish(CommandBuffer::kError);
        return;
    }
    // the stream is written in order, as write-combined memory wants it, and read back by nobody
    if (cost) cost->at[C::GetBo] = gpu_.transport().nowNs();
    memcpy(cb->commands_->cpu(), w.data(), 4 * w.size());
    if (!cb->uploads_.empty() && !cb->resolveUploads(static_cast<uint32_t*>(cb->commands_->cpu()), w)) {
        cb->error_ = "invalid upload address";
        cb->finish(CommandBuffer::kError);
        return;
    }
    if (cost) cost->at[C::Copy] = gpu_.transport().nowNs();
    if (__builtin_expect(streamDump != nullptr, 0)) {
        static std::atomic<unsigned> dumped{0};
        dumpStream(cb->uses_, 0, w.data(), w.size(), 0, dumped.fetch_add(1));
    }
    // The fences of one queue are handed out in commit order: one commit at a time from here to the list of those in
    // flight, under a lock that only commits take. The kernel may keep a submission until the program's last one is done
    // (gpu_fair_ms, for every application), and the waiter needs lock_ between two buffers, as anybody does who begins
    // one: with lock_ held over the kernel's call a completed handler ran 0.26 ms late in the middle, 1.9 ms for one in
    // ten and 4 ms at worst (System Check metal.gputime.many, K40).
    const std::shared_ptr<CommandQueue> self = shared_from_this();   // (the waiter may let go of the last buffer, and it of us)
    std::unique_lock<std::mutex> order(order_);
    std::unique_lock<std::mutex> g(lock_);
    if (cost) cost->at[C::QueueLock] = gpu_.transport().nowNs();
    if (cb->same_ && cb->same_->mode) cb->skipSubmit(runs);
    else if (cb->same_) cb->sameSubmit(w.size());
    else if (sameSerial_) ++sameSerial_;
    // (its words are in the GPU's buffer now: the memory goes to the next command buffer, a few kept at most)
    if (spareStreams_.size() < kSpareStreams) spareStreams_.push_back(cb->stream_.release());
    cb->status_ = CommandBuffer::kCommitted;
    if (!gpu_.fenceRecovery()) cb->faultsAtCommit_ = gpu_.faults();
    cb->hostTimes_.submit = hostUptimeNs(gpu_);
    if (cost) cost->at[C::Faults] = gpu_.transport().nowNs();
    g.unlock();
    int e = gpu_.submit(id_, *cb->commands_, runs, cb->uses_, &cb->fence_, cost ? &cost->at[C::Pack] : nullptr);
    if (cost) cost->at[C::Call] = gpu_.transport().nowNs();
    cb->hostTimes_.accepted = hostUptimeNs(gpu_);
    g.lock();
    if (e != 0) {
        cb->error_ = std::string("the driver refused the submission: ") + strerror(e);
        idle_.push_back(std::move(cb->commands_));
        g.unlock();                         // (the handlers may commit more: under neither of the queue's locks)
        order.unlock();
        cb->finish(CommandBuffer::kError);
        return;
    }
    cb->status_ = CommandBuffer::kScheduled;
    inFlight_.push_back(std::move(cb));
    if (cost) cost->at[C::Publish] = gpu_.transport().nowNs();
    changed_.notify_all();
}

void CommandQueue::waiter(const std::shared_ptr<bool>& orphaned) {
#if defined(__APPLE__)
    // At the class Metal's own completion thread has. Made by std::thread it had the default one, and in the Control
    // Center's closing, every core busy with the animation, it went without a core for some 350 ms: the window
    // server's buffers had run in 11-18 ms each, and their completions all came at once at the end of that.
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    std::unique_lock<std::mutex> g(lock_);
    for (;;) {
        changed_.wait(g, [this] { return quit_ || !inFlight_.empty(); });
        if (inFlight_.empty()) {
            return;  // quitting, and nothing left in flight
        }
        std::shared_ptr<CommandBuffer> cb = inFlight_.front();
        // (the queue held while this one is finished and put away: its handlers may let go of every other reference)
        std::shared_ptr<CommandQueue> self = cb->owner_;
        g.unlock();
        int e = gpu_.wait(id_, cb->fence_, kPatienceNs);
        cb->hostTimes_.fence = hostUptimeNs(gpu_);
        cb->completedAt_ = gpu_.transport().nowNs();
        // Legacy drivers can advance the fence word over a whole discarded batch.
        // With per-fence results a reset on another queue says nothing about this
        // wait. In particular it cannot release memory after an unresolved timeout.
        const bool exact = gpu_.fenceRecovery();
        const bool legacyReset = !exact && gpu_.faults() > cb->faultsAtCommit_;
        const bool recoveredTimeout = exact && e == ETIME;
        const bool poisoned = e == ETIMEDOUT && !legacyReset;
        if (e == 0 && legacyReset) {
            cb->error_ = "given up by a reset of the GPU (it hung on this submission or on one before it): not run";
            e = EIO;
        } else if (e == ETIMEDOUT || recoveredTimeout) {
            cb->fenceTimedOut_ = true;
            cb->error_ = poisoned ? "the GPU fence wait timed out with no reset confirmed (for example without gpu_recover=1)"
                                  : "the GPU fence wait timed out and the kernel reset the GPU";
        } else if (exact && e == ECANCELED) {
            cb->error_ = "discarded during GPU recovery after a different fence timed out";
        } else if (e != 0) {
            cb->error_ = std::string("waiting for it failed: ") + strerror(e);
        }
        if (poisoned) {
            // held for the queue's life; its commands_ and buffers are never touched again. Put there before its
            // handlers run and its waiters wake, so that what they ask of the queue then says so (quarantinedCount
            // read after waitUntilCompleted found it not there yet, now and then)
            g.lock();
            quarantined_.push_back(cb);
            g.unlock();
        }
        if (e == 0) {
            // Do not touch the stamp buffer of a reset, failed or still-running submission.
            const uint64_t* pair = cb->counterPair_ ?
                static_cast<const uint64_t*>(cb->profileStamps_->contents()) + 2 * CommandBuffer::kMaxProfiled : nullptr;
            cb->deviceTimes_ = clock_.observe(cb->hostTimes_, pair ? pair[0] : 0, pair ? pair[1] : 0);
        } else {
            clock_ = QueueClock{};
        }
        cb->finish(e == 0 ? CommandBuffer::kCompleted : CommandBuffer::kError, !poisoned);
        g.lock();
        inFlight_.pop_front();
        if (poisoned) {
            cb->owner_.reset();           // (self holds the queue to the end of this turn)
        } else if (cb->commands_ != nullptr) {
            idle_.push_back(std::move(cb->commands_));
        }
        g.unlock();
        // The buffer let go of first (its stamps go back to the queue's pool, which SELF keeps), then the queue: SELF
        // may be the last reference, and the queue's destructor then runs here, on this thread, and says so through
        // ORPHANED -- after which nothing of the queue may be touched.
        cb.reset();
        self.reset();
        if (*orphaned) return;
        g.lock();
    }
}

}  // namespace arcturus::engine
