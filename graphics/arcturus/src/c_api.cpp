#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
// arcturus_engine.h over the C++ core.
#include <string>

#ifdef __APPLE__
#include <TargetConditionals.h>
#include <pthread.h>
#include <sched.h>
#endif

#include <dirent.h>
#include <stdlib.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <functional>
#include <optional>
#include <vector>

#include "arcturus-engine/command.hpp"
#include "arcturus-engine/cover.hpp"
#include "arcturus-engine/compiler.hpp"
#include "arcturus-engine/patch.hpp"
#include "arcturus-engine/fetch_policy.hpp"
#include "arcturus-engine/fake_gpu.hpp"
#include "arcturus-engine/arcturus_engine.h"
#include "arcturus-engine/archive.h"
#include "arcturus-engine/archive.hpp"
#include "arcturus-engine/a6xx.hpp"
#include "arcturus-engine/metallib.hpp"
#include "../validation/fixtures/null_fs_bc.hpp"
#include "arcturus-engine/texture.hpp"

namespace arcturus::engine::drawstats {
extern std::atomic<uint64_t> draws, wordsIn, regPackets, regPacketsKept, regsHeld, hintMisses, groupsSeen, groupsSameSeg, groupsSameContent,
    groupsBuilt, wordsToGpu, joined, contentWords;
extern std::atomic<uint64_t> builtBy[8], wordsBy[8], segWordsBy[8];
extern uint32_t changed[0x10000], loads[256];
extern std::atomic<uint64_t> staticOverlap;
extern std::atomic<uint64_t> staticChecked, staticMismatch;
extern std::mutex staticMismatchLock;
extern std::string staticMismatchFirst;
}  // namespace arcturus::engine::drawstats

using namespace arcturus::engine;

namespace {
thread_local std::string lastError;

const char* failed(const std::string& why) {
    lastError = why;
    return nullptr;
}
}  // namespace

namespace {
// Deferred recording (arcturus_engine_queue_set_deferred): what a command buffer is told to record is done by one thread
// of the queue's own, in the order it was told, while the caller goes on -- CoreAnimation's render thread then spends
// on a draw only the copy of its arguments, and the encoding (some 40 us a draw on the phone, 2 November) runs on
// another core beside its next work. One thread for all of a queue's command buffers, so that commits stay in order. What
// the caller asks back waits for that buffer's work first.
//
// HANDS_IN (set_deferred's 2, the window server's way): a commit comes back once the kernel has the submission, as it
// does without a recorder. The window server hands its surface to the display right after -commit, and work of another
// queue must not reach the one ring before it. The draws were encoded meanwhile, so little is left to wait for. And a
// buffer stays on its caller's thread until it is a long one (arcturus_engine_cb::later): the many of one or two draws
// would pay a wake of the recorder for less work than that.
struct DrawCopy;   // a draw's arguments, copied (with the draws below)
class Deferrer {
public:
    // How long a commit waits for its recorder. The caller's own submission waits for the kernel as long as it takes, and
    // so must this: a commit that came back without it had the window server show a surface nobody had drawn into yet.
    // (It was a tenth of a second at first: a GPU kept busy by another program held the recorder up for longer, 372 commits
    // of 10080, and the lock screen flickered with pieces of old pictures, run 0103-040524.) Only a recorder that never
    // comes back -- a handler that wants a lock of the caller's -- must not hold it for ever: longer than the kernel
    // takes to find a hung GPU and start it again.
    static constexpr int kHandInMs = 5000, kSlowMs = 100;
    explicit Deferrer(bool handsIn = false) : handsIn_(handsIn), thread_([this] { run(); }) {}
    ~Deferrer();
    bool handsIn() const { return handsIn_; }
    // (HANDS_IN) whether the last buffer of the queue was a long one: the next is taken for one from its first draw on
    static constexpr uint32_t kDrawsHere = 12, kLong = 32;
    bool longOnes() const { return lastDraws_.load(std::memory_order_relaxed) >= kLong; }
    void noteDraws(uint32_t n) { lastDraws_.store(n, std::memory_order_relaxed); }
    void post(std::shared_ptr<std::atomic<int>> pending, std::function<void()> f) {
        put(Job{std::move(pending), std::move(f), nullptr, nullptr});
    }
    // an empty copy for a draw, and the draw: its copy goes back to the pool once it is encoded (CoreAnimation makes some
    // 250 draws a frame, and fourteen allocations for each were half of what a posted draw cost its thread)
    std::unique_ptr<DrawCopy> takeCopy();
    void post(arcturus_engine_cb* cb, std::shared_ptr<std::atomic<int>> pending, std::unique_ptr<DrawCopy> draw);
    // until the jobs posted for one command buffer are done, its commit the last of them; false: given up after handInMs_
    bool handIn(const std::shared_ptr<std::atomic<int>>& pending) {
        const auto from = std::chrono::steady_clock::now();
        const int left = pending->load() - 1;
        for (unsigned i = 0; i < kLooks && pending->load(std::memory_order_acquire) != 0; i++) rest();
        bool done = pending->load(std::memory_order_acquire) == 0;
        if (!done) {
            std::unique_lock<std::mutex> g(m_);
            done = done_.wait_for(g, std::chrono::milliseconds(handInMs_.load()), [&] { return pending->load() == 0; });
        }
        const auto us = uint32_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - from).count());
        std::lock_guard<std::mutex> g(m_);
        account_.commits++;
        account_.waitUs += us;
        account_.longestUs = std::max(account_.longestUs, us);
        account_.behind += uint32_t(std::max(left, 0));
        account_.late += done ? 0 : 1;
        account_.slow += us >= kSlowMs * 1000u;
        return done;
    }
    void setHandInMs(int ms) { handInMs_.store(ms); }   // (for a test that holds the recorder up for good)
    // what the recorder did since the last time it was asked, at most every five seconds (arcturus_engine_queue_recorder_line)
    bool line(char* out, size_t size);
    // until the jobs posted for one command buffer are done
    void drain(std::atomic<int>* pending) {
        if (pending->load() == 0 || inWorker()) return;
        reapRetired();
        std::unique_lock<std::mutex> g(m_);
        done_.wait(g, [&] { return pending->load() == 0; });
    }
    // until every job is done (before the caller records something itself)
    void drainAll() {
        if (inWorker()) return;
        reapRetired();
        std::unique_lock<std::mutex> g(m_);
        done_.wait(g, [&] { return q_.empty() && !busy_; });
    }
    static bool inWorker() { return worker_; }
    // hand a Deferrer reference that would otherwise be dropped on its own worker thread to a graveyard, let go later
    // from a non-worker thread (reapRetired); joining a thread to itself would terminate the process
    static void retire(std::shared_ptr<Deferrer> d) {
        std::lock_guard<std::mutex> g(retireLock());
        retired().push_back(std::move(d));
    }
private:
    static std::mutex& retireLock() { static std::mutex m; return m; }
    static std::vector<std::shared_ptr<Deferrer>>& retired() { static std::vector<std::shared_ptr<Deferrer>> v; return v; }
    static void reapRetired() {
        std::vector<std::shared_ptr<Deferrer>> dead;
        { std::lock_guard<std::mutex> g(retireLock()); dead.swap(retired()); }
        // (cleared here, off any worker thread: each Deferrer's own thread is joined by this one, never by itself)
    }
    struct Job {
        std::shared_ptr<std::atomic<int>> pending;
        std::function<void()> f;
        arcturus_engine_cb* cb;            // the draw's, with its copy: F is empty then
        std::unique_ptr<DrawCopy> draw;
        // (out of line: DrawCopy is not known here)
        Job(std::shared_ptr<std::atomic<int>> p, std::function<void()> g, arcturus_engine_cb* c, std::unique_ptr<DrawCopy> d);
        Job(Job&&);
        Job& operator=(Job&&) = delete;
        ~Job();
    };
    void put(Job j) {
        reapRetired();
        j.pending->fetch_add(1);
        bool wake;
        {
            std::lock_guard<std::mutex> g(m_);
#ifdef __APPLE__
            if (handsIn_ && !pthread_equal(pthread_self(), caller_)) {
                caller_ = pthread_self();
                standing_ = pthread_getschedparam(caller_, &policy_, &param_) == 0;
            }
#endif
            account_.draws += j.draw != nullptr;
            q_.push_back(std::move(j));
            queued_.store(true, std::memory_order_release);
            wake = asleep_;
            account_.woken += wake;
        }
        if (wake) more_.notify_one();
    }
    void work(Job& j);
    // A short rest between two looks at a word another core is about to write. CoreAnimation's own work between two draws
    // is some 20 to 60 us: a sleep and a wake for each would cost both threads more than the looking does. About a
    // tenth of a millisecond, then the thread sleeps. Counted, not timed: reading the clock is a trap on this phone.
    static constexpr unsigned kLooks = 4000;
    static void rest() {
#if defined(__aarch64__)
        __asm__ volatile("isb" ::: "memory");
#elif defined(__x86_64__)
        __builtin_ia32_pause();
#endif
    }
    void run();
    std::mutex m_;
    std::condition_variable more_, done_;
    std::deque<Job> q_;
    std::vector<std::unique_ptr<DrawCopy>> spare_;
    static constexpr size_t kSpare = 512;
    bool busy_ = false, quit_ = false, asleep_ = false;
    std::atomic<uint32_t> lastDraws_{0};
    std::atomic<int> handInMs_{kHandInMs};
    std::atomic<bool> queued_{false};   // Q_ is not empty, or QUIT_: for the looking, without the lock
    const bool handsIn_;
#ifdef __APPLE__
    // The caller's place in the scheduler, which a recorder it waits for must have too. CoreAnimation puts the window
    // server's threads at SCHED_FIFO 54 and 55 (CA::Render::Server::set_thread_priority, 24B119), above every thread of
    // a quality-of-service class: a recorder in the highest of those (47) would stand behind the application that opens.
    pthread_t caller_{};
    int policy_ = 0;
    sched_param param_{};
    bool standing_ = false;   // POLICY_ and PARAM_ are new: the recorder takes them before its next job
    void stand();
#endif
    struct Account {
        uint32_t commits = 0, draws = 0, woken = 0, late = 0, slow = 0, longestUs = 0, behind = 0, on[8] = {};
        uint64_t waitUs = 0;
    } account_;
    int sched_[2] = {-1, -1};   // the recorder's own policy and priority, for the line (-1: not asked)
    std::chrono::steady_clock::time_point told_{};   // (so the first hand-in is told at once: the log shows that it works)
    static thread_local bool worker_;
    std::thread thread_;   // last: started once the members above exist
};
thread_local bool Deferrer::worker_ = false;
}  // namespace

struct arcturus_engine_device {
    std::unique_ptr<Gpu> gpu;
    bool apple3 = false;
    bool xrConvert = false;
    bool msStencilLinear = false;
    // A private queue never waits behind an uncommitted client encoder.
    // Release it and any quarantined buffers before the GPU.
    std::mutex astcLock;
    std::shared_ptr<Buffer> astcStoppedSrc, astcStoppedDst;
    std::shared_ptr<CommandQueue> astcQueue;
};

void arcturus_engine_device_set_xr(arcturus_engine_device* d, int enabled) {
    if (d) d->xrConvert = enabled != 0 && d->gpu->chipId() == 0x06050002u;
}

void arcturus_engine_device_set_ms_stencil(arcturus_engine_device* d, int enabled) {
    if (d != nullptr) d->msStencilLinear = enabled != 0;
}

void arcturus_engine_device_set_page_stamps(arcturus_engine_device* d, int enabled) {
    if (d && d->gpu) d->gpu->setPageStamps(enabled && a6xx::kChipId == 0x06050002u);
}

void arcturus_engine_device_set_scanout_ubwc(arcturus_engine_device* d, int enabled) {
    if (d && d->gpu) d->gpu->setScanoutUbwc(enabled && a6xx::kChipId == 0x06050002u);
}

bool arcturus_engine_device_auto_scanout(arcturus_engine_device* d, bool producer) {
    if (!d || !d->gpu || !Texture::scanoutLayoutV1() || d->gpu->chipId() != 0x06050002u) return false;
    // The kernel may grant the first slot as soon as it receives the hello.
    // Untagged imports remain linear on a refusal or on an older kernel.
    d->gpu->setScanoutUbwc(true);
    return producer && d->gpu->registerScanout();
}

void arcturus_engine_device_set_apple3(arcturus_engine_device* d, int enabled) {
    if (d != nullptr) d->apple3 = enabled != 0;
}

int arcturus_engine_device_apple3(const arcturus_engine_device* d) { return d != nullptr && d->apple3; }
struct arcturus_engine_buffer {
    std::shared_ptr<Buffer> buffer;
};
struct arcturus_engine_library {
    std::vector<uint8_t> bytes;   // the library's own copy: MetalLibrary points into it
    MetalLibrary lib;
};
// The format is a runtime property of an image binding. Keep at most the
// last variant per pipeline, only in the process that opted in. In-flight
// buffers retain older variants through keepAlive. Do not give an XR
// variant to a normal binding or store it under the normal disk key.
static std::atomic<bool> xrPerWrite{false};

void arcturus_engine_enable_xr_round(int enable) {
    xrPerWrite.store(enable != 0);
}

template <class T>
struct XrVariant {
    std::mutex mu;
    std::vector<uint8_t> bytes;
    FunctionConstants constants;
    XrWrites key{};
    std::shared_ptr<T> target;
    XrVariant(const void* src, size_t size, FunctionConstants fc)
        : bytes(static_cast<const uint8_t*>(src), static_cast<const uint8_t*>(src) + size), constants(std::move(fc)) {}
    bool matches(const XrWrites& x) const {
        if (!target || key.mask != x.mask || key.gamma != x.gamma || key.alpha != x.alpha || key.samples != x.samples ||
            std::memcmp(key.constant, x.constant, sizeof(x.constant))) return false;
        for (unsigned slot = 0; slot < kMaxColorOutputs; ++slot) {
            const ColorBlend& a = key.at(slot);
            const ColorBlend& b = x.at(slot);
            if (a.enabled != b.enabled || a.writeMask != b.writeMask || a.rgbOp != b.rgbOp || a.alphaOp != b.alphaOp ||
                a.srcRgb != b.srcRgb || a.dstRgb != b.dstRgb || a.srcAlpha != b.srcAlpha || a.dstAlpha != b.dstAlpha) return false;
        }
        return true;
    }
};

struct arcturus_engine_kernel {
    std::shared_ptr<CompiledKernel> kernel;   // shared with every command buffer that dispatched it and has not completed
    std::shared_ptr<XrVariant<CompiledKernel>> xr{};
};
struct arcturus_engine_queue {
    bool depthExtrema = false;
    bool orderBufferWrites = false;
    std::shared_ptr<CommandQueue> queue;   // (its command buffers hold it too: freed with the last of them)
    std::shared_ptr<Deferrer> deferrer;   // arcturus_engine_queue_set_deferred's; destroyed first (its thread drains)
    ~arcturus_engine_queue() { deferrer.reset(); }
};
struct arcturus_engine_cb {
    bool cover = false, coverProbe = false;   // set on the recorder before the first draw
    uint32_t coverDraws = 0, coverTagged = 0, coverSlot0 = 0, coverPeak = 0;
    // Each recording, including a parallel encoder's, owns a pair of
    // tessellator rings. Pack immutable VS/HS parameters in a page at a
    // time, with a fresh range for each API call until the GPU is done.
    struct PatchMemory {
        std::shared_ptr<Buffer> scratch;
        arcturus_engine_buffer parameters;
        uint64_t next = 0;
    };
    Gpu* patchGpu = nullptr;   // owned by the command queue, held by cb
    bool depthExtrema = false;
    render::Options drawOptions;
    std::shared_ptr<CommandBuffer> cb;
    std::unique_ptr<PatchMemory> patchMemory;
    // arcturus_engine_cb_set_vertex_textures's tables, sticky as an encoder's state is: the texture objects held so that
    // what a later draw names is alive, the samplers copied (their four words are all a draw takes)
    std::vector<std::shared_ptr<Texture>> vsTextures;
    std::vector<std::optional<Sampler>> vsSamplers;
    uint32_t threadgroupLength = 0;   // arcturus_engine_cb_set_threadgroup_length's, for the dispatches that follow
    uint32_t threadgroupLengths[8] = {};   // by [[threadgroup(n)]]: arcturus_engine_cb_set_threadgroup_length_at's (0 is the above)
    std::shared_ptr<Buffer> indirect;  // arcturus_engine_cb_set_indirect's, for the next draw alone
    std::vector<CommandBuffer::DrawTime> drawTimes;   // arcturus_engine_cb_draw_time's, read at its first call (I 0)
    uint64_t indirectOffset = 0;
    uint64_t nextSelection = 0;         // optional pass-log annotation, consumed even on a refused draw
    std::shared_ptr<Deferrer> deferrer;   // the queue's, when it records deferred
    // ...the same for a queue that hands in, until the buffer has shown itself to be a long one (longer): all before that
    // is recorded by the caller
    std::shared_ptr<Deferrer> later;
    uint32_t draws = 0;   // told on the caller's thread
    // jobs posted for this buffer and not yet done; shared so a job counting itself done keeps the counter alive even
    // if the command buffer was freed inside that job (a completion handler releasing the last reference)
    std::shared_ptr<std::atomic<int>> pending = std::make_shared<std::atomic<int>>(0);
};
struct arcturus_engine_texture {
    std::shared_ptr<Texture> texture;   // its Buffer is kept by every command buffer that dispatched over it
    std::shared_ptr<Texture> stencilBacking{};  // Stencil8 only. The RB uses its S8 plane, a shader reads the plane view above.
};
struct arcturus_engine_sampler {
    Sampler sampler;                    // four words, copied into each dispatch's table: nothing of it stays on the GPU
};
struct arcturus_engine_program {
    std::shared_ptr<XrVariant<CompiledProgram>> xr{};
    struct Patches {
        arcturus_engine_patch_pipeline layout{};
        PatchInputs inputs{};
        std::shared_ptr<CompiledProgram> remapped;   // the same descriptor with a patch index stream
    };
    std::shared_ptr<Patches> patches;
    std::shared_ptr<CompiledProgram> fetchAlt{};
    bool fetchPolicy = false;
    void invalidateTrial() { fetchPolicy = false; fetchAlt.reset(); }
    std::shared_ptr<CompiledProgram> program;   // shared with every command buffer that drew with it and has not completed
    unsigned color = 0;                         // the colour format it was linked for (arcturus_engine_program_specialize links again)
};

namespace {
// deferred recording: whether this call is to be posted rather than done here, and copies of what it names that outlive
// the caller's (the handles are a shared_ptr each: a copy keeps the object alive whatever the caller frees meanwhile)
bool deferring(arcturus_engine_cb* cb) { return cb->deferrer != nullptr && !Deferrer::inWorker(); }
// one more draw told: whether this buffer goes to the recorder from here on
void longer(arcturus_engine_cb* cb) {
    if (Deferrer::inWorker()) return;
    cb->draws++;
    if (cb->later != nullptr && (cb->draws > Deferrer::kDrawsHere || cb->later->longOnes())) cb->deferrer = std::move(cb->later);
}
void syncAll(arcturus_engine_cb* cb) { if (cb->deferrer != nullptr) cb->deferrer->drainAll(); }
void syncOne(arcturus_engine_cb* cb) { if (cb->deferrer != nullptr) cb->deferrer->drain(cb->pending.get()); }
template <class H>
struct Handles {
    std::vector<H> copies;
    std::vector<H*> ptrs;
    bool given = false;
    void take(H* const* a, unsigned n) {
        given = a != nullptr;
        copies.resize(n);
        ptrs.assign(n, nullptr);
        for (unsigned i = 0; a != nullptr && i < n; i++) {
            if (a[i] != nullptr) {
                copies[i] = *a[i];
                ptrs[i] = &copies[i];
            }
        }
    }
    H* const* get() const { return given ? ptrs.data() : nullptr; }
    void clear() { copies.clear(), ptrs.clear(), given = false; }
};
template <class T>
void copyInto(std::vector<T>& to, const T* a, unsigned n) { if (a != nullptr) to.assign(a, a + n); else to.clear(); }
template <class T>
const T* ptrOf(const std::vector<T>& v, const T* original) { return original != nullptr ? v.data() : nullptr; }
// a render pass and the textures and buffer it names (made in place: it points into itself)
struct PassCopy {
    arcturus_engine_render_pass pass;
    arcturus_engine_texture color0, depth, stencil, more[7], resolve[8];
    arcturus_engine_buffer visibility;
    bool given = false;
    void take(const arcturus_engine_render_pass* p) {
        clear();
        if (p == nullptr) return;
        given = true;
        pass = *p;
        if (p->color0 != nullptr) { color0 = *p->color0; pass.color0 = &color0; }
        if (p->depth != nullptr) { depth = *p->depth; pass.depth = &depth; }
        if (p->stencil != nullptr) { stencil = *p->stencil; pass.stencil = &stencil; }
        for (int i = 0; i < 7; i++) {
            if (p->more[i].texture != nullptr) { more[i] = *p->more[i].texture; pass.more[i].texture = &more[i]; }
        }
        if (p->visibility != nullptr) { visibility = *p->visibility; pass.visibility = &visibility; }
        for (int i = 0; i < 8; i++) {
            if (p->resolve[i] != nullptr) { resolve[i] = *p->resolve[i]; pass.resolve[i] = &resolve[i]; }
        }
    }
    const arcturus_engine_render_pass* get() const { return given ? &pass : nullptr; }
    void clear() {
        if (!given) return;
        given = false;
        for (arcturus_engine_texture* t : {&color0, &depth, &stencil}) *t = {};
        for (auto& t : more) t = {};
        for (auto& t : resolve) t = {};
        visibility = {};
    }
};
// a draw done on the queue's thread is refused there: what the caller would have done with a refusal, done there
// Deferred recording has already consumed the load action on the caller's
// thread. A skipped first draw cannot leave an old depth image for a resolve.
static bool requiredDepthClear(const arcturus_engine_render_pass* pass) {
    return pass && pass->depth_resolve && pass->depth_load_action == 2;
}
void refusedThere(arcturus_engine_cb* cb, const arcturus_engine_render_pass* pass, int r) {
    if (r == 0) return;
    std::fprintf(stderr, "ArcturusEngine: refused (deferred): %s\n", lastError.c_str());
    if (requiredDepthClear(pass)) cb->cb->refuse(lastError);
    else cb->cb->refuseWork(lastError);
}
}  // namespace

namespace arcturus::engine { extern std::atomic<uint32_t> gBuffersMade, gBuffersReused; extern std::atomic<uint64_t> gBytesMade; }
extern "C" {
void arcturus_engine_buffer_counts(unsigned* made, unsigned* reused, unsigned long long* bytes) {
    *made = arcturus::engine::gBuffersMade.exchange(0);
    *reused = arcturus::engine::gBuffersReused.exchange(0);
    *bytes = arcturus::engine::gBytesMade.exchange(0);
}


const char* arcturus_engine_error(void) { return lastError.c_str(); }

void arcturus_engine_draw_stats(uint64_t out[13]) {
    namespace d = arcturus::engine::drawstats;
    std::atomic<uint64_t>* c[13] = {&d::draws, &d::wordsIn, &d::regPackets, &d::regPacketsKept, &d::regsHeld, &d::hintMisses, &d::groupsSeen,
                                    &d::groupsSameSeg, &d::groupsSameContent, &d::groupsBuilt, &d::wordsToGpu, &d::joined, &d::contentWords};
    for (int i = 0; i < 13; i++) out[i] = c[i]->exchange(0, std::memory_order_relaxed);
}

void arcturus_engine_draw_group_stats(uint64_t built[8], uint64_t words[8], uint64_t own[8]) {
    namespace d = arcturus::engine::drawstats;
    for (int g = 0; g < 8; g++) {
        built[g] = d::builtBy[g].exchange(0, std::memory_order_relaxed);
        words[g] = d::wordsBy[g].exchange(0, std::memory_order_relaxed);
        own[g] = d::segWordsBy[g].exchange(0, std::memory_order_relaxed);
    }
}

// Tiles, GMEM offsets and the shader compiler are built for one chip (a6xx.hpp). A kernel that does not say (0) is taken at its
// word that it is that one: only a chip it names as another is refused, so that the window server stays on OpenGL ES there.
const char* arcturus_engine_chip_name(uint32_t chip) {
    switch (chip) {
        case 0x06050002: return "Adreno 650";
        case 0x06030500: return "Adreno 642L";  // the upstream phone, Mesa's A635 tables
        default: return "Adreno";
    }
}

bool arcturus_engine_chip_known(uint32_t chip) { return chip == 0 || chip == a6xx::kChipId; }
[[maybe_unused]] static bool chipKnown(uint32_t chip) { return arcturus_engine_chip_known(chip); }

static arcturus_engine_device* deviceOn(std::unique_ptr<Transport> t) {
    auto* d = new arcturus_engine_device;
    d->gpu = std::make_unique<Gpu>(std::move(t));
    return d;
}

#ifdef __APPLE__
#if TARGET_OS_IPHONE || defined(ARCTURUS_ENGINE_IOKIT)
// The boot screen's bar (the kernel's hakios_boot_progress, HakiosGPU's request 0x7a): the window server's stages, found
// in the cache or compiled, of as many as its cache holds -- what the last boots asked for -- or of 200 when it is empty
// (the first start: CoreAnimation's warm-up is 200 and more). The kernel draws it only while the boot logo is up.
namespace {
constexpr uint32_t kBootProgress = 0x7a;
Transport* gBootTransport;
std::atomic<uint32_t> gBootDone;
uint32_t gBootExpected = 200;

uint32_t stagesCached() {
    const char* dir = getenv("ARCTURUS_ENGINE_CACHE");
    DIR* d = dir != nullptr ? opendir(dir) : nullptr;
    if (d == nullptr) return 0;
    uint32_t n = 0;
    while (struct dirent* e = readdir(d)) {
        const size_t len = strlen(e->d_name);
        n += len > 6 && strcmp(e->d_name + len - 6, ".stage") == 0;
    }
    closedir(d);
    return n;
}

void bootTick() {
    Transport* t = gBootTransport;
    const uint32_t done = ++gBootDone;
    if (t == nullptr) return;
    if (done > 2 * gBootExpected) {
        gBootTransport = nullptr;       // (long past the first frame: the kernel no longer draws it)
        return;
    }
    struct {
        uint32_t done, expected;
    } progress = {done, gBootExpected};
    if (t->call(kBootProgress, &progress, sizeof(progress)) == ENOSYS) gBootTransport = nullptr;   // (an older kernel)
}

void bootProgressFrom(Transport& t) {
    const char* name = getprogname();
    if (name == nullptr || strcmp(name, "backboardd") != 0 || gBootTransport != nullptr) return;
    const uint32_t cached = stagesCached();
    gBootExpected = cached == 0 ? 200 : cached < 40 ? 40 : cached > 400 ? 400 : cached;
    gBootTransport = &t;
    stageLookedUp = bootTick;
}
}  // namespace
#endif
#endif

void arcturus_engine_scanout_shots(void (*report)(const char*)) {
#if defined(__APPLE__) && (TARGET_OS_IPHONE || defined(ARCTURUS_ENGINE_IOKIT))
    if (!report) return;
    std::string why;
    auto transport = openKernelGpu(&why);
    if (!transport) {
        report("fb-ubwc: shot worker stopped at open");
        return;
    }
    Gpu gpu(std::move(transport), true);
    uint32_t queue = 0;
    const uint32_t chip = gpu.chipId();
    if (chip != 0x06050002u || !chipKnown(chip) || gpu.newQueue(0, &queue) || !queue) {
        report("fb-ubwc: shot worker stopped at setup");
        return;
    }
    gpu.setScanoutUbwc(true);
    uint64_t last = 0;
    report("fb-ubwc: shot worker ready");
    while (serviceScanoutShot(gpu, queue, last, report)) {}
    gpu.closeQueue(queue);
#else
    (void)report;
#endif
}

arcturus_engine_device* arcturus_engine_open(void) {
#ifdef __APPLE__
#if TARGET_OS_IPHONE || defined(ARCTURUS_ENGINE_IOKIT)
    std::string why;
    std::unique_ptr<Transport> t = openKernelGpu(&why);
    if (t == nullptr) {
        failed(why);
        return nullptr;
    }
    arcturus_engine_device* d = deviceOn(std::move(t));
    if (!chipKnown(d->gpu->chipId())) {
        char text[160];
        snprintf(text, sizeof(text), "the GPU's chip ID is %#x: the tables of this driver are the Adreno's of chip ID %#x (a6xx.hpp), another's would hang it",
                 d->gpu->chipId(), a6xx::kChipId);
        failed(text);
        delete d;
        return nullptr;
    }
    bootProgressFrom(d->gpu->transport());
    d->gpu->setPoolEnabled(true);
    return d;
#endif
#endif
    failed("no kernel GPU on this system (the driver talks to hakios's HakiosGPU, on the phone)");
    return nullptr;
}

arcturus_engine_device* arcturus_engine_open_fake(void) {
    FakeGpu* inspector;
    return openFakeDevice(inspector);
}

void arcturus_engine_close(arcturus_engine_device* d) { delete d; }

uint64_t arcturus_engine_gpu_id(arcturus_engine_device* d) { return d->gpu->chipId(); }

int arcturus_engine_has_compiler(void) { return hasCompiler() ? 1 : 0; }
void arcturus_engine_set_phase_log(void (*sink)(const char*)) { setPhaseLog(sink); }

arcturus_engine_library* arcturus_engine_library_open(const void* data, size_t size) {
    auto* l = new arcturus_engine_library;
    l->bytes.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
    if (!l->lib.parse(l->bytes.data(), l->bytes.size())) {
        failed(l->lib.why());
        delete l;
        return nullptr;
    }
    return l;
}

void arcturus_engine_library_free(arcturus_engine_library* l) { delete l; }
unsigned arcturus_engine_library_count(arcturus_engine_library* l) { return unsigned(l->lib.functions().size()); }

const char* arcturus_engine_library_name(arcturus_engine_library* l, unsigned i) {
    return i < l->lib.functions().size() ? l->lib.functions()[i].name.c_str() : nullptr;
}

int arcturus_engine_library_type(arcturus_engine_library* l, unsigned i) {
    return i < l->lib.functions().size() ? int(l->lib.functions()[i].type) : -1;
}

static FunctionConstants constantsOf(const arcturus_engine_constant* c, unsigned count) {
    FunctionConstants out;
    for (unsigned i = 0; c != nullptr && i < count; i++) out.push_back(FunctionConstant{c[i].index, c[i].bits, {c[i].more[0], c[i].more[1], c[i].more[2]}});
    return out;
}

arcturus_engine_kernel* arcturus_engine_kernel_compile_bitcode(const void* bitcode, size_t size) {
    return arcturus_engine_kernel_compile_bitcode_constants(bitcode, size, nullptr, 0);
}

static KernelStageInput stageInputOf(const arcturus_engine_stage_in* stageIn) {
    KernelStageInput input;
    if (stageIn != nullptr) {
        for (unsigned i = 0; i < stageIn->num_attributes && i < 31; i++) {
            const auto& a = stageIn->attributes[i];
            input.attributes.push_back(KernelStageInput::Attribute{a.location, a.format, a.offset, a.buffer_index});
        }
        for (unsigned i = 0; i < stageIn->num_layouts && i < 31; i++) {
            const auto& l = stageIn->layouts[i];
            input.layouts.push_back(KernelStageInput::Layout{l.buffer_index, l.stride, l.step_function, l.step_rate});
        }
        input.indexType = stageIn->index_type;
        input.indexBufferIndex = stageIn->index_buffer_index;
    }
    return input;
}

arcturus_engine_kernel* arcturus_engine_kernel_compile_bitcode_stage_in(const void* bitcode, size_t size, const arcturus_engine_constant* constants, unsigned count,
                                                                 const arcturus_engine_stage_in* stageIn) {
    KernelStageInput input = stageInputOf(stageIn);
    StageInScope scope(stageIn != nullptr ? &input : nullptr);
    auto* result = arcturus_engine_kernel_compile_bitcode_constants(bitcode, size, constants, count);
    if (result && stageIn) result->xr.reset();
    return result;
}

arcturus_engine_kernel* arcturus_engine_kernel_compile_bitcode_constants(const void* bitcode, size_t size, const arcturus_engine_constant* constants, unsigned count) {
    std::string why;
    std::unique_ptr<CompiledKernel> k = compileAir(bitcode, size, &why, constantsOf(constants, count), true);
    if (k == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_kernel;
    r->kernel = std::move(k);
    if (xrPerWrite.load()) {
        for (auto& t : r->kernel->kernel.textures) if (t.write && t.element == kElemFloat) {
            r->xr = std::make_shared<XrVariant<CompiledKernel>>(bitcode, size, constantsOf(constants, count));
            break;
        }
    }
    return r;
}

struct arcturus_engine_archive : BinaryArchive {};

arcturus_engine_archive* arcturus_engine_archive_open(const char* path) {
#ifdef ARCTURUS_ENGINE_MESA
    auto a = std::make_unique<arcturus_engine_archive>();
    if (!path || a->read(path)) return a.release();
    failed("invalid or incompatible Arcturus binary archive");
#else
    (void)path;
    failed("binary archives need the compiler");
#endif
    return nullptr;
}

int arcturus_engine_archive_save(arcturus_engine_archive* a, const char* path) {
#ifdef ARCTURUS_ENGINE_MESA
    if (a && a->write(path)) return 1;
#else
    (void)a;
    (void)path;
#endif
    failed("could not write the Arcturus binary archive");
    return 0;
}

void arcturus_engine_archive_free(arcturus_engine_archive* a) { delete a; }

#ifdef ARCTURUS_ENGINE_MESA
static bool archiveFunctionValid(arcturus_engine_binary_function f) {
    return f.bytes && f.size && f.size <= PTRDIFF_MAX && f.count <= 64 && (!f.count || f.constants);
}
#endif

arcturus_engine_kernel* arcturus_engine_archive_kernel(arcturus_engine_archive* a, arcturus_engine_archive_mode mode,
        arcturus_engine_binary_function f, const arcturus_engine_stage_in* stageIn) {
#ifdef ARCTURUS_ENGINE_MESA
    if (!a || !archiveFunctionValid(f) || (stageIn && (stageIn->num_attributes > 31 || stageIn->num_layouts > 31))) {
        failed("invalid archived compute descriptor");
        return nullptr;
    }
    KernelStageInput input = stageInputOf(stageIn);
    StageInScope scope(stageIn ? &input : nullptr);
    auto key = BinaryArchive::kernelKey(f.bytes, f.size, constantsOf(f.constants, f.count));
    if (auto k = a->kernel(key)) return new arcturus_engine_kernel{std::move(k)};
    if (mode == ARCTURUS_ARCHIVE_ADD) {
        auto* k = arcturus_engine_kernel_compile_bitcode_constants(f.bytes, f.size, f.constants, f.count);
        if (!k || a->add(key, k->kernel.get(), nullptr)) return k;
        arcturus_engine_kernel_free(k);
        failed("could not add compute function to archive");
        return nullptr;
    }
#else
    (void)a; (void)mode; (void)f; (void)stageIn;
#endif
    failed("compute binary archive miss");
    return nullptr;
}

arcturus_engine_kernel* arcturus_engine_kernel_compile(arcturus_engine_library* l, const char* function) {
    const MetalFunction* f = l->lib.find(function != nullptr ? function : "");
    const uint8_t* bytes = nullptr;
    uint64_t length = 0;
    if (f == nullptr || !l->lib.bitcode(*f, &bytes, &length)) {
        failed(std::string("no function ") + (function ? function : "(null)") + " in the library's " + std::to_string(l->lib.functions().size()));
        return nullptr;
    }
    if (f->type != MetalFunction::kKernel) {
        failed(std::string(function) + " is not a kernel (TYPE " + std::to_string(f->type) + "); only those run here yet");
        return nullptr;
    }
    return arcturus_engine_kernel_compile_bitcode(bytes, size_t(length));
}

void arcturus_engine_kernel_free(arcturus_engine_kernel* k) { delete k; }
const char* arcturus_engine_kernel_name(arcturus_engine_kernel* k) { return k->kernel->name.c_str(); }
unsigned arcturus_engine_kernel_resource_count(arcturus_engine_kernel* k) { return unsigned(k->kernel->resources.size()); }

uint64_t arcturus_engine_device_allocated_bytes(arcturus_engine_device* d) { return d != nullptr && d->gpu ? d->gpu->allocatedBytes() : 0; }

struct arcturus_engine_trim arcturus_engine_device_trim(arcturus_engine_device* d, int pause) {
    arcturus_engine_trim report{};
    if (d && d->gpu) {
        report.pool_bytes = d->gpu->pausePool(pause != 0);
        if (pause) trimCompilerCaches(report.stages, report.kernels);
    }
    return report;
}

int arcturus_engine_argument_buffer_layout(const void* bitcode, size_t size, unsigned set, unsigned* ids, unsigned* offsets, unsigned max) {
    std::vector<std::pair<uint32_t, uint32_t>> members;
    std::string why;
    if (!argumentBufferLayout(bitcode, size, set, &members, &why)) {
        failed(why);
        return -1;
    }
    for (unsigned i = 0; i < members.size() && i < max; i++) {
        if (ids) ids[i] = members[i].first;
        if (offsets) offsets[i] = members[i].second;
    }
    return int(members.size());
}

int arcturus_engine_function_reflection(const void* bitcode, size_t size, char* out, size_t outSize) {
    std::string text, why;
    if (!functionReflection(bitcode, size, &text, &why)) {
        failed(why);
        return -1;
    }
    if (out != nullptr && outSize != 0) {
        const size_t n = std::min(text.size(), outSize - 1);
        memcpy(out, text.data(), n);
        out[n] = 0;
    }
    return int(text.size());
}

int arcturus_engine_kernel_resource(arcturus_engine_kernel* k, unsigned i, unsigned* kind, unsigned* index, unsigned* sizeBytes) {
    if (i >= k->kernel->resources.size()) return -1;
    const Resource& r = k->kernel->resources[i];
    if (kind) *kind = unsigned(r.kind);   // Resource::Kind is numbered as arcturus_engine_resource_kind is
    if (index) *index = r.index;
    if (sizeBytes) *sizeBytes = r.sizeBytes;
    return 0;
}

void arcturus_engine_kernel_threadgroup_size(arcturus_engine_kernel* k, unsigned size[3]) {
    for (int i = 0; i < 3; i++) size[i] = k->kernel->kernel.localSizeVariable ? 0 : k->kernel->kernel.localSize[i];
}

unsigned arcturus_engine_kernel_max_threads(arcturus_engine_kernel*) { return compute::kMaxLocalThreads; }
unsigned arcturus_engine_kernel_execution_width(arcturus_engine_kernel* k) {
    if (k->kernel->matrix32) return 32;
    return k->kernel->kernel.doubleThreadsize ? 128 : 64;
}
unsigned arcturus_engine_kernel_threadgroup_memory(arcturus_engine_kernel* k) { return k->kernel->threadgroupBytes; }

static arcturus_engine_buffer* bufferNewImpl(arcturus_engine_device* d, uint64_t length, bool zero) {
    std::string why;
    auto b = newBuffer(*d->gpu, length ? length : 1, &why, zero);
    if (b == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_buffer;
    r->buffer = std::move(b);
    return r;
}

arcturus_engine_buffer* arcturus_engine_buffer_new(arcturus_engine_device* d, uint64_t length) {
    return bufferNewImpl(d, length, true);
}

arcturus_engine_buffer* arcturus_engine_buffer_new_unzeroed(arcturus_engine_device* d, uint64_t length) {
    return bufferNewImpl(d, length, false);
}

arcturus_engine_buffer* arcturus_engine_buffer_new_host(arcturus_engine_device* d, void* memory, uint64_t length, void (*released)(void*), void* context) {
    return arcturus_engine_buffer_new_upload(d, memory, length, released, context, nullptr);
}

arcturus_engine_buffer* arcturus_engine_buffer_new_upload(arcturus_engine_device* d, void* memory, uint64_t length,
        void (*released)(void*), void* context, int* readOnly) {
    if (readOnly) *readOnly = 0;
    std::string why;
    auto b = hostBuffer(*d->gpu, memory, length, &why, readOnly != nullptr);
    if (b == nullptr) {
        failed(why);
        return nullptr;
    }
    if (readOnly) *readOnly = b->bo().readOnlyHost();
    if (released != nullptr) b->setReleased([released, context] { released(context); });
    auto* r = new arcturus_engine_buffer;
    r->buffer = std::move(b);
    return r;
}

arcturus_engine_buffer* arcturus_engine_buffer_upload_copy(arcturus_engine_device* d, arcturus_engine_buffer* b) {
    if (!d || !b || !b->buffer->bo().readOnlyHost()) return nullptr;
    const uint64_t n = b->buffer->length();
    if (auto current = b->buffer->uploadCopy()) return new arcturus_engine_buffer{current};
    auto* copy = bufferNewImpl(d, n, false);
    if (!copy) return nullptr;
    memcpy(copy->buffer->contents(), b->buffer->contents(), n);
    if (!b->buffer->publishUpload(copy->buffer)) {
        delete copy;
        return nullptr;
    }
    return copy;
}

void arcturus_engine_buffer_free(arcturus_engine_buffer* b) { delete b; }
void* arcturus_engine_buffer_contents(arcturus_engine_buffer* b) { return b->buffer->contents(); }
uint64_t arcturus_engine_buffer_length(arcturus_engine_buffer* b) { return b->buffer->length(); }
void arcturus_engine_buffer_mark_arena(arcturus_engine_buffer* b) {
    if (b && b->buffer) b->buffer->markArena();
}
int arcturus_engine_buffer_scratch_alone(const arcturus_engine_buffer* b) {
    return b && b->buffer && b->buffer.use_count() == 1 && !b->buffer->bo().host();
}
int arcturus_engine_buffer_prepare_icb_slots(arcturus_engine_buffer* b, unsigned primary, unsigned fragment) {
    return b && b->buffer && compilerGpuIcbEnabled() && b->buffer->prepareSlotCommands(primary, fragment);
}
int arcturus_engine_buffer_icb_slot(arcturus_engine_buffer* b, unsigned slot, arcturus_engine_icb_source* out,
                                  unsigned capacity) {
    std::vector<IcbSlotSource> sources;
    if (!b || !b->buffer || !out || !b->buffer->slotBindings(slot,sources) || sources.size() > capacity) return -1;
    unsigned n = 0;
    for (auto& src : sources)
        out[n++] = {new arcturus_engine_buffer{std::move(src.buffer)},src.offset,src.index,src.fragment};
    return int(n);
}
void arcturus_engine_buffer_reset_icb_slots(arcturus_engine_buffer* b, unsigned first, unsigned count) {
    if (b && b->buffer) b->buffer->resetSlots(first,count);
}
int arcturus_engine_buffer_prepare_indexed_icb(arcturus_engine_buffer* b) {
    return b && b->buffer && compilerGpuIcbEnabled() && b->buffer->prepareIndexedCommands();
}
arcturus_engine_buffer* arcturus_engine_buffer_icb_indices(arcturus_engine_buffer* b, uint64_t* offset, unsigned* width) {
    if (!b || !b->buffer || !offset || !width) return nullptr;
    auto src = b->buffer->indexStream();
    if (!src.buffer) return nullptr;
    *offset = src.offset;
    *width = src.width;
    return new arcturus_engine_buffer{std::move(src.buffer)};
}
uint64_t arcturus_engine_buffer_gpu_address(arcturus_engine_buffer* b) { return b->buffer->gpuAddress(); }

// --- textures and samplers ---------------------------------------------------------------------------------------------

arcturus_engine_texture* arcturus_engine_texture_new(arcturus_engine_device* d, unsigned type, unsigned pixelFormat, unsigned width, unsigned height,
                                               unsigned usage) {
    return arcturus_engine_texture_new_levels(d, type, pixelFormat, width, height, 1, usage);
}

unsigned arcturus_engine_texture_levels(arcturus_engine_texture* t) { return t->texture->levels(); }

arcturus_engine_texture* arcturus_engine_texture_new_3d(arcturus_engine_device* d, unsigned pixelFormat, unsigned width, unsigned height, unsigned depth,
                                                  unsigned usage) {
    return arcturus_engine_texture_new_layered(d, unsigned(TextureType::k3D), pixelFormat, width, height, depth, 1, usage);
}

arcturus_engine_texture* arcturus_engine_texture_new_array(arcturus_engine_device* d, unsigned pixelFormat, unsigned width, unsigned height, unsigned layers,
                                                     unsigned usage) {
    TextureDesc desc;
    desc.type = TextureType::k2DArray;
    desc.format = PixelFormat(pixelFormat);
    desc.width = width;
    desc.height = height;
    desc.depth = layers;
    desc.usage = usage;
    std::string why;
    std::shared_ptr<Texture> t = Texture::make(*d->gpu, desc, &why);
    if (t == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_texture;
    r->texture = std::move(t);
    return r;
}

arcturus_engine_texture* arcturus_engine_texture_new_layers(arcturus_engine_device* d, unsigned type, unsigned pixelFormat, unsigned width, unsigned height,
                                                      unsigned layers, unsigned usage) {
    return arcturus_engine_texture_new_layered(d, type, pixelFormat, width, height, layers, 1, usage);
}

arcturus_engine_texture* arcturus_engine_texture_new_layered(arcturus_engine_device* d, unsigned type, unsigned pixelFormat, unsigned width, unsigned height,
                                                       unsigned layers, unsigned levels, unsigned usage) {
    TextureDesc desc;
    desc.type = TextureType(type);
    desc.format = PixelFormat(pixelFormat);
    desc.width = width;
    desc.height = height;
    desc.depth = layers;
    desc.allowBlock3D = arcturus_engine_device_apple3(d);
    desc.mipLevels = levels;
    desc.usage = usage;
    std::string why;
    std::shared_ptr<Texture> t = Texture::make(*d->gpu, desc, &why);
    if (t == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_texture;
    r->texture = std::move(t);
    return r;
}

arcturus_engine_texture* arcturus_engine_texture_new_cube(arcturus_engine_device* d, unsigned pixelFormat, unsigned size, unsigned usage) {
    TextureDesc desc;
    desc.type = TextureType::kCube;
    desc.format = PixelFormat(pixelFormat);
    desc.width = desc.height = size;
    desc.depth = 6;
    desc.usage = usage;
    std::string why;
    std::shared_ptr<Texture> t = Texture::make(*d->gpu, desc, &why);
    if (t == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_texture;
    r->texture = std::move(t);
    return r;
}

// Standalone Stencil8 (Metal format 253). The driver's tested layout has the S8 plane after
// a D32 plane. Keep the latter private and disabled, and use the same S8 view as X32_Stencil8
// for shader reads. The memory estimate includes both planes. MSAA is render-only.
static constexpr unsigned kMetalStencil8 = 253;
static bool planStencil8(TextureDesc& desc) {
    if ((desc.type != TextureType::k2D && desc.type != TextureType::k2DMultisample) || desc.mipLevels != 1 ||
        desc.depth != 1 || (desc.usage != kTextureUsageRenderTarget &&
                            !(desc.samples == 1 && desc.usage == (kTextureUsageRenderTarget | kTextureUsageRead)))) {
        failed("Stencil8 needs a single 2D render-target level, optionally shader-readable at one sample");
        return false;
    }
    desc.format = PixelFormat::kDepth32FloatStencil8;
    return true;
}

static arcturus_engine_texture* newStencil8(arcturus_engine_device* d, TextureDesc desc) {
    if (!planStencil8(desc)) return nullptr;
    std::string why;
    auto backing = Texture::make(*d->gpu, desc, &why);
    if (backing == nullptr) {
        failed(why);
        return nullptr;
    }
    auto plane = desc.samples == 1 ? Texture::view(backing, PixelFormat::kX32Stencil8, TextureType::k2D, 0, 1, 0, 1, &why) : backing;
    if (plane == nullptr) {
        failed(why);
        return nullptr;
    }
    return new arcturus_engine_texture{std::move(plane), std::move(backing)};
}

arcturus_engine_texture* arcturus_engine_texture_new_multisample(arcturus_engine_device* d, unsigned pixelFormat, unsigned width, unsigned height, unsigned samples,
                                                          unsigned usage) {
    TextureDesc desc;
    desc.type = TextureType::k2DMultisample;
    desc.format = PixelFormat(pixelFormat);
    desc.width = width;
    desc.height = height;
    desc.samples = samples;
    desc.usage = usage;
    desc.msStencilLinear = d && d->msStencilLinear;
#ifdef ARCTURUS_ENGINE_MESA
    desc.xrConvert = desc.xrRound = d && d->xrConvert && xrPerWrite.load() && pixelFormat >= 552 && pixelFormat <= 555;
#endif
    if (pixelFormat == kMetalStencil8) return newStencil8(d, desc);
    desc.msDepthPitch = arcturus_engine_device_apple3(d);
    std::string why;
    std::shared_ptr<Texture> t = Texture::make(*d->gpu, desc, &why);
    if (t == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_texture;
    r->texture = std::move(t);
    return r;
}

unsigned arcturus_engine_texture_samples(arcturus_engine_texture* t) { return t->texture->samples(); }
unsigned arcturus_engine_texture_depth(arcturus_engine_texture* t) { return t->texture->depth(); }

int arcturus_engine_texture_replace_3d(arcturus_engine_texture* t, unsigned level, unsigned x, unsigned y, unsigned z, unsigned w, unsigned h, unsigned d, const void* bytes,
                                    uint64_t bytesPerRow, uint64_t bytesPerImage) {
    std::string why;
    if (!t->texture->replaceSlices(level, x, y, z, w, h, d, bytes, bytesPerRow, bytesPerImage, &why)) {
        failed(why);
        return -1;
    }
    return 0;
}

int arcturus_engine_texture_read_3d(arcturus_engine_texture* t, unsigned level, unsigned x, unsigned y, unsigned z, unsigned w, unsigned h, unsigned d, void* bytes,
                                 uint64_t bytesPerRow, uint64_t bytesPerImage) {
    std::string why;
    if (!t->texture->readSlices(level, x, y, z, w, h, d, bytes, bytesPerRow, bytesPerImage, &why)) {
        failed(why);
        return -1;
    }
    return 0;
}

arcturus_engine_texture* arcturus_engine_texture_new_levels(arcturus_engine_device* d, unsigned type, unsigned pixelFormat, unsigned width, unsigned height,
                                                      unsigned levels, unsigned usage) {
    TextureDesc desc;
    desc.xrConvert = d && d->xrConvert && type == unsigned(TextureType::k2D) && levels == 1 && pixelFormat >= 552 && pixelFormat <= 555;
#ifdef ARCTURUS_ENGINE_MESA
    desc.xrRound = desc.xrConvert && xrPerWrite.load();
#endif
    desc.mipLevels = levels;
    desc.allowBlock3D = arcturus_engine_device_apple3(d);
    desc.type = TextureType(type);           // Metal's own numbers, as the header says: an unknown one is refused by name
    desc.format = PixelFormat(pixelFormat);
    desc.width = width;
    desc.height = height;
    desc.usage = usage;
    if (pixelFormat == kMetalStencil8) return newStencil8(d, desc);
    std::string why;
    std::shared_ptr<Texture> t = Texture::make(*d->gpu, desc, &why);
    if (t == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_texture;
    r->texture = std::move(t);
    return r;
}

bool arcturus_engine_texture_scanout_ubwc(arcturus_engine_texture* t) {
    return t && t->texture && t->texture->buffer()->bo().protectedScanout();
}

unsigned arcturus_engine_texture_origin(arcturus_engine_texture* t) {
    const Texture& x = *t->texture;
    return x.compressed() ? 3 : x.overBufferRows() ? 2 : x.surface() != 0 ? 1 : 0;
}

arcturus_engine_texture* arcturus_engine_texture_new_compressed(arcturus_engine_device* d, unsigned pixelFormat, unsigned width, unsigned height, unsigned usage) {
    TextureDesc desc;
    desc.format = PixelFormat(pixelFormat);
    desc.width = width;
    desc.height = height;
    desc.usage = usage;
    desc.compressed = true;
    std::string why;
    std::shared_ptr<Texture> t = Texture::make(*d->gpu, desc, &why);
    if (t == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_texture;
    r->texture = std::move(t);
    return r;
}

namespace {
arcturus_engine_texture* textureOverSurface(arcturus_engine_device* d, unsigned surfaceId, unsigned plane, unsigned pixelFormat, unsigned width, unsigned height,
                                         unsigned usage, const Texture::SurfacePlane* chroma) {
    if (plane != 0) {
        failed("plane " + std::to_string(plane) + " of IOSurface " + std::to_string(surfaceId) + ": a single-plane surface (plane 0) is what is served");
        return nullptr;
    }
    TextureDesc desc;
    desc.format = PixelFormat(pixelFormat);
    desc.width = width;
    desc.height = height;
    desc.usage = usage;
    std::string why;
    std::shared_ptr<Texture> t = Texture::wrapSurface(*d->gpu, surfaceId, desc, &why, chroma);
    if (t == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_texture;
    r->texture = std::move(t);
    return r;
}
}  // namespace

arcturus_engine_texture* arcturus_engine_texture_new_iosurface(arcturus_engine_device* d, unsigned surfaceId, unsigned plane, unsigned pixelFormat, unsigned width,
                                                         unsigned height, unsigned usage) {
    return textureOverSurface(d, surfaceId, plane, pixelFormat, width, height, usage, nullptr);
}

arcturus_engine_texture* arcturus_engine_texture_new_iosurface2(arcturus_engine_device* d, unsigned surfaceId, unsigned plane, unsigned pixelFormat, unsigned width,
                                                          unsigned height, unsigned usage, uint64_t chromaOffset, unsigned chromaRowBytes) {
    const Texture::SurfacePlane chroma{chromaOffset, chromaRowBytes};
    return textureOverSurface(d, surfaceId, plane, pixelFormat, width, height, usage, &chroma);
}

arcturus_engine_texture* arcturus_engine_texture_new_iosurface_plane(arcturus_engine_device* d, unsigned surfaceId, unsigned pixelFormat, unsigned width,
                                                               unsigned height, unsigned usage, uint64_t planeOffset, unsigned planeRowBytes,
                                                               unsigned planeWidth, unsigned planeHeight, unsigned elementBytes) {
    TextureDesc desc;
    desc.format = PixelFormat(pixelFormat);
    desc.width = width;
    desc.height = height;
    desc.usage = usage;
    std::string why;
    const Texture::PlaneView plane{planeOffset, planeRowBytes, planeWidth, planeHeight, elementBytes};
    std::shared_ptr<Texture> t = Texture::wrapSurfacePlane(*d->gpu, surfaceId, desc, plane, &why);
    if (t == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_texture;
    r->texture = std::move(t);
    return r;
}

arcturus_engine_texture* arcturus_engine_texture_new_upload_view(arcturus_engine_buffer* b, unsigned format,
        unsigned width, unsigned height, unsigned usage, uint64_t offset, uint64_t pitch) {
    if (!b || !b->buffer->bo().readOnlyHost() || b->buffer->uploadCopy() ||
        (usage && usage != kTextureUsageRead)) return nullptr;
    switch (PixelFormat(format)) {
    case PixelFormat::kRGBA8Unorm:
    case PixelFormat::kRGBA8UnormSrgb:
    case PixelFormat::kBGRA8Unorm:
    case PixelFormat::kBGRA8UnormSrgb:
        // Even Unknown stays source-only on this handle. overBuffer checks
        // row size, pitch and offset alignment, overflow and logical length.
        return arcturus_engine_texture_new_buffer(b, unsigned(TextureType::k2D), format, width, height,
                                                  kTextureUsageRead, offset, pitch);
    default: return nullptr;
    }
}

arcturus_engine_texture* arcturus_engine_texture_new_buffer(arcturus_engine_buffer* b, unsigned type, unsigned pixelFormat, unsigned width, unsigned height, unsigned usage,
                                                      uint64_t offset, uint64_t bytesPerRow) {
    TextureDesc desc;
    desc.type = TextureType(type);
    desc.format = PixelFormat(pixelFormat);
    desc.width = width;
    desc.height = height;
    desc.usage = usage;
    std::string why;
    std::shared_ptr<Texture> t = Texture::overBuffer(b->buffer, offset, bytesPerRow, desc, &why);
    if (t == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_texture;
    r->texture = std::move(t);
    return r;
}

// This SPI has no row pitch. Only import unambiguous layouts. In particular
// do not infer a longer pitch from page padding or a decoded PVRTC/XR format.
arcturus_engine_texture* arcturus_engine_texture_new_host(arcturus_engine_device* d, void* memory, uint64_t length,
        unsigned pixelFormat, unsigned width, unsigned height, unsigned usage, void (*released)(void*), void* context) {
    const auto format = PixelFormat(pixelFormat);
    switch (format) {
    case PixelFormat::kR8Unorm:
    case PixelFormat::kRG8Unorm:
    case PixelFormat::kRGBA8Unorm:
    case PixelFormat::kRGBA8UnormSrgb:
    case PixelFormat::kBGRA8Unorm:
    case PixelFormat::kBGRA8UnormSrgb:
    case PixelFormat::kR16Float:
    case PixelFormat::kRG16Float:
    case PixelFormat::kRGBA16Float:
        break;
    default:
        failed("host texture: expected a linear colour format with native storage");
        return nullptr;
    }
    const uint64_t row = uint64_t(width) * formatInfo(format)->bytesPerPixel;
    if (!memory || width == 0 || height == 0 || width > 32767 || height > 32767 || (row & 63) ||
        row * height != length || uintptr_t(memory) > UINTPTR_MAX - length || !usage ||
        (usage & ~(kTextureUsageRead | kTextureUsageWrite | kTextureUsageRenderTarget))) {
        failed("host texture: expected exactly one plane of tight 64-byte-aligned rows");
        return nullptr;
    }
    // A failed view must leave memory with its caller for the copy path.
    auto* b = arcturus_engine_buffer_new_host(d, memory, length, nullptr, nullptr);
    if (!b) return nullptr;
    auto* t = arcturus_engine_texture_new_buffer(b, unsigned(TextureType::k2D), pixelFormat, width, height, usage, 0, row);
    if (t && released) b->buffer->setReleased([released, context] { released(context); });
    arcturus_engine_buffer_free(b);
    return t;
}

static arcturus_engine_texture* newHostAstc(arcturus_engine_device* d, void* memory, uint64_t length,
        unsigned pixelFormat, unsigned width, unsigned height, unsigned usage, void (*released)(void*), void* context, Texture::AstcRows rows) {
    TextureDesc desc;
    desc.format = PixelFormat(pixelFormat);
    desc.width = width;
    desc.height = height;
    desc.usage = usage;
    std::string why;
    auto t = Texture::hostAstc(*d->gpu, memory, length, desc, &why, rows);
    if (!t) {
        failed(why);
        return nullptr;
    }
    auto* result = new arcturus_engine_texture;
    result->texture = std::move(t);
    if (released) result->texture->buffer()->setReleased([released, context] { released(context); });
    return result;
}

// A 4320-byte row cannot be sampled directly. Copy pairs of alternate
// block rows into the native BO. Treat four bytes as one raw RGBA texel.
// Every base and stride is a multiple of 64, even for the odd rows whose
// first texel is 32 bytes into the source view.
int arcturus_engine_texture_repack_astc(arcturus_engine_device* d, arcturus_engine_texture* t,
                                        void* memory, uint64_t length) {
    auto fallback = [](const char* reason) { failed(reason); return 0; };
    constexpr unsigned tight = 4320, pitch = 5120, rows = 600;
    if (a6xx::kChipId != 0x06050002u || !d || !t || !t->texture || !memory ||
        length != 2605056 || (uintptr_t(memory) & 16383) || uintptr_t(memory) > UINTPTR_MAX - length)
        return fallback("source-layout");
    const auto& dst = *t->texture;
    if (dst.type() != TextureType::k2D || dst.format() != PixelFormat::kASTC_4x4_LDR ||
        dst.width() != 1080 || dst.height() != 2400 || dst.samples() != 1 || dst.levels() != 1 ||
        dst.usage() != kTextureUsageRead || dst.compressed() || dst.staging() || dst.surface() ||
        dst.overBufferRows() || dst.buffer()->bo().host() || dst.level(0).pitch != pitch ||
        dst.levelAddress(0) != dst.buffer()->gpuAddress() || dst.buffer()->length() < pitch*rows)
        return fallback("target-layout");

    std::lock_guard<std::mutex> lock(d->astcLock);
    if (d->astcStoppedSrc) { failed("queue-stopped"); return -1; }
    std::string why;
    // The payload ends mid-page. Request GPU read-only pinning, never
    // import the allocator's tail as writable storage.
    auto src = hostBuffer(*d->gpu, memory, tight*rows, &why, true);
    if (!src || !src->bo().readOnlyHost()) return fallback("readonly-pin");
    if (!src->bo().sameDevice(dst.buffer()->bo())) return fallback("device");
    if (!d->astcQueue) d->astcQueue = CommandQueue::make(*d->gpu, &why);
    if (!d->astcQueue) return fallback("queue");
    auto cb = d->astcQueue->commandBuffer();
    if (!cb) return fallback("command-buffer");
    for (unsigned parity = 0; parity < 2; ++parity) {
        const unsigned x = parity * 8;
        TextureDesc v;
        v.format = PixelFormat::kRGBA8Unorm;
        v.height = rows/2;
        v.width = tight/4 + x;
        auto in = Texture::overBuffer(src, parity * (tight - 32), tight*2, v, &why);
        v.width = tight/4;
        v.usage = kTextureUsageWrite;
        auto out = Texture::overBuffer(dst.buffer(), parity * pitch, pitch*2, v, &why);
        if (!in || !out) return fallback("row-view");
        if (!cb->blit(*in, 0, {x, 0, v.width, v.height}, *out, 0, {0, 0, v.width, v.height}, false))
            return fallback("encode");
    }
    if (cb->counts().copies != 2 || cb->skipped()) return fallback("incomplete");
    cb->commit();
    cb->waitUntilCompleted();
    if (cb->status() == CommandBuffer::kCompleted) return 1;
    if (!cb->fenceNumber()) return fallback("submit");
    // A failed wait can still have a writer. Never fall through to CPU
    // replaceRegion on that BO, recycle it, or publish a partial texture.
    d->astcStoppedSrc = std::move(src);
    d->astcStoppedDst = dst.buffer();
    failed("gpu-wait");
    return -1;
}

arcturus_engine_texture* arcturus_engine_texture_new_host_astc(arcturus_engine_device* d, void* memory, uint64_t length,
        unsigned pixelFormat, unsigned width, unsigned height, unsigned usage, void (*released)(void*), void* context) {
    return newHostAstc(d, memory, length, pixelFormat, width, height, usage, released, context, Texture::AstcRows::Native);
}

arcturus_engine_texture* arcturus_engine_texture_new_host_astc_tight(arcturus_engine_device* d, void* memory, uint64_t length,
        unsigned pixelFormat, unsigned width, unsigned height, unsigned usage, void (*released)(void*), void* context, int guarded) {
    return newHostAstc(d, memory, length, pixelFormat, width, height, usage, released, context,
                       guarded ? Texture::AstcRows::GuardedProbe : Texture::AstcRows::Tight);
}

int arcturus_engine_texture_is_host(arcturus_engine_texture* t) {
    return t && t->texture->buffer()->bo().host();
}

arcturus_engine_texture* arcturus_engine_texture_new_view(arcturus_engine_texture* t, unsigned pixelFormat, unsigned type, unsigned baseLevel, unsigned levels,
                                                    unsigned baseSlice, unsigned slices) {
    std::string why;
    std::shared_ptr<Texture> v = Texture::view(t->texture, PixelFormat(pixelFormat), TextureType(type), baseLevel, levels, baseSlice, slices, &why);
    if (v == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_texture;
    r->texture = std::move(v);
    return r;
}

arcturus_engine_texture* arcturus_engine_texture_new_swizzled(arcturus_engine_texture* t, unsigned red, unsigned green, unsigned blue, unsigned alpha) {
    std::string why;
    const uint8_t s[4] = {uint8_t(red > 255 ? 255 : red), uint8_t(green > 255 ? 255 : green), uint8_t(blue > 255 ? 255 : blue),
                          uint8_t(alpha > 255 ? 255 : alpha)};
    std::shared_ptr<Texture> v = Texture::swizzled(t->texture, s, &why);
    if (v == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_texture;
    r->texture = std::move(v);
    return r;
}

int arcturus_engine_texture_plan_bytes(unsigned type, unsigned pixelFormat, unsigned width, unsigned height, unsigned depth, unsigned levels, unsigned samples,
                                    unsigned usage, uint64_t* bytes) {
    return arcturus_engine_device_texture_plan_bytes(nullptr, type, pixelFormat, width, height, depth, levels, samples, usage, bytes);
}

int arcturus_engine_device_texture_plan_bytes(const arcturus_engine_device* device, unsigned type, unsigned pixelFormat, unsigned width, unsigned height,
                                               unsigned depth, unsigned levels, unsigned samples, unsigned usage, uint64_t* bytes) {
    TextureDesc d;
    d.type = TextureType(type);
    d.format = PixelFormat(pixelFormat);
    d.width = width;
    d.height = height;
    d.depth = depth;
    d.allowBlock3D = arcturus_engine_device_apple3(device);
    d.xrConvert = device && device->xrConvert && type == unsigned(TextureType::k2D) && levels == 1 &&
                  samples == 1 && pixelFormat >= 552 && pixelFormat <= 555;
#ifdef ARCTURUS_ENGINE_MESA
    if (device && device->xrConvert && xrPerWrite.load() && pixelFormat >= 552 && pixelFormat <= 555 &&
        type == unsigned(TextureType::k2DMultisample)) d.xrConvert = d.xrRound = true;
#endif
    d.mipLevels = levels;
    d.samples = samples;
    d.usage = usage;
    if (pixelFormat == kMetalStencil8 && !planStencil8(d)) return -1;
    const FormatInfo* info = nullptr;
    uint64_t pitch = 0;
    std::string why;
    if (!Texture::plan(d, &info, &pitch, bytes, &why)) {
        failed(why);
        return -1;
    }
    return 0;
}

uint64_t arcturus_engine_texture_allocated_bytes(arcturus_engine_texture* t) { return t->texture->buffer()->length(); }

unsigned arcturus_engine_texture_iosurface(arcturus_engine_texture* t) { return t->texture->surface(); }
void arcturus_engine_texture_colour_tag(arcturus_engine_texture* t, unsigned tag) {
    if (t && t->texture) t->texture->logColourTag(uint8_t(tag));
}

void arcturus_engine_cb_enable_colour_log(arcturus_engine_cb* cb, unsigned width, unsigned height) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, width, height] { cb->cb->enableColourLog(width, height); });
    cb->cb->enableColourLog(width, height);
}

uint64_t arcturus_engine_texture_resource_id(arcturus_engine_texture* t) { return t->texture->resourceId(); }
uint64_t arcturus_engine_sampler_resource_id(arcturus_engine_sampler* s) { return s->sampler.id; }

void arcturus_engine_texture_free(arcturus_engine_texture* t) { delete t; }
void arcturus_engine_texture_same_private(arcturus_engine_texture* t) {
    if (t && t->texture) t->texture->setSamePrivate();
}
void arcturus_engine_texture_same_exclude(arcturus_engine_texture* t) {
    if (t && t->texture) t->texture->excludeSame();
}
bool arcturus_engine_texture_prepare_rename(arcturus_engine_texture* t) {
    return t && t->texture && t->texture->prepareRename();
}

void arcturus_engine_texture_mask_origin(arcturus_engine_texture* t, bool heap, bool priv, bool remapped, bool usage) {
    if (t && t->texture) t->texture->maskOrigin(heap ? "heap" : !priv ? "nonprivate" :
        remapped ? "swizzle" : !usage ? "usage" : nullptr);
}

void arcturus_engine_texture_exclude_rename(arcturus_engine_texture* t) {
    if (t && t->texture) t->texture->excludeRename();
}

void arcturus_engine_texture_set_gpu_only(arcturus_engine_texture* t, int on) {
    if (!on) t->texture->excludeSame();
    t->texture->buffer()->setGpuOnly(on != 0);
}
void* arcturus_engine_texture_contents(arcturus_engine_texture* t) { return t->texture->contents(); }
uint64_t arcturus_engine_texture_bytes_per_row(arcturus_engine_texture* t) { return t->texture->bytesPerRow(); }
uint64_t arcturus_engine_texture_gpu_address(arcturus_engine_texture* t) { return t->texture->gpuAddress(); }
unsigned arcturus_engine_texture_width(arcturus_engine_texture* t) { return t->texture->width(); }
unsigned arcturus_engine_texture_height(arcturus_engine_texture* t) { return t->texture->height(); }
unsigned arcturus_engine_texture_format(arcturus_engine_texture* t) {
    return t->stencilBacking ? kMetalStencil8 : unsigned(t->texture->format());
}
unsigned arcturus_engine_texture_type(arcturus_engine_texture* t) { return unsigned(t->texture->type()); }
unsigned arcturus_engine_texture_usage(arcturus_engine_texture* t) { return t->texture->usage(); }
unsigned arcturus_engine_texture_bytes_per_pixel(arcturus_engine_texture* t) {
    return t->stencilBacking ? 1u : t->texture->callerPixelBytes();
}
int arcturus_engine_format_block(unsigned pixelFormat, unsigned* blockW, unsigned* blockH, unsigned* bytes) {
    const FormatInfo* f = formatInfo(PixelFormat(pixelFormat));
    if (f == nullptr) {
        failed("pixel format " + std::to_string(pixelFormat) + ": not one of the formats served");
        return 0;
    }
    *blockW = f->blockW;
    *blockH = f->blockH;
    *bytes = f->bytesPerPixel;
    return 1;
}

int arcturus_engine_texture_replace(arcturus_engine_texture* t, unsigned x, unsigned y, unsigned w, unsigned h, const void* bytes, uint64_t bytesPerRow) {
    return arcturus_engine_texture_replace_level(t, 0, x, y, w, h, bytes, bytesPerRow);
}

int arcturus_engine_texture_replace_level(arcturus_engine_texture* t, unsigned level, unsigned x, unsigned y, unsigned w, unsigned h, const void* bytes,
                                       uint64_t bytesPerRow) {
    std::string why;
    if (!t->texture->replace(level, x, y, w, h, bytes, bytesPerRow, &why)) {
        failed(why);
        return -1;
    }
    return 0;
}

int arcturus_engine_buffer_holds_region(arcturus_engine_buffer* b, uint64_t offset, arcturus_engine_texture* t, unsigned w, unsigned h, unsigned d,
                                     uint64_t bytesPerRow, uint64_t bytesPerImage) {
    const uint64_t length = b->buffer->length();
    uint64_t bytes = 0;
    if (!t->texture->sourceBytes(w, h, d, bytesPerRow, bytesPerImage, &bytes) || offset > length || bytes > length - offset) {
        failed("a copy of " + std::to_string(w) + " x " + std::to_string(h) + " x " + std::to_string(std::max(d, 1u)) + " " + t->texture->info().name +
               " from offset " + std::to_string(offset) + " of a " + std::to_string(length) + "-byte buffer, rows " + std::to_string(bytesPerRow) +
               " and images " + std::to_string(bytesPerImage) + " bytes apart: it reads past the buffer");
        return -1;
    }
    return 0;
}

int arcturus_engine_texture_read(arcturus_engine_texture* t, unsigned x, unsigned y, unsigned w, unsigned h, void* bytes, uint64_t bytesPerRow) {
    return arcturus_engine_texture_read_level(t, 0, x, y, w, h, bytes, bytesPerRow);
}

int arcturus_engine_texture_read_level(arcturus_engine_texture* t, unsigned level, unsigned x, unsigned y, unsigned w, unsigned h, void* bytes,
                                    uint64_t bytesPerRow) {
    std::string why;
    if (!t->texture->read(level, x, y, w, h, bytes, bytesPerRow, &why)) {
        failed(why);
        return -1;
    }
    return 0;
}

arcturus_engine_sampler* arcturus_engine_sampler_new(arcturus_engine_device*, const struct arcturus_engine_sampler_desc* c) {
    SamplerDesc d;
    d.minFilter = c->min_filter;
    d.magFilter = c->mag_filter;
    d.mipFilter = c->mip_filter;
    d.sAddress = c->s_address;
    d.tAddress = c->t_address;
    d.rAddress = c->r_address;
    d.normalizedCoordinates = c->normalized_coordinates != 0;
    d.lodMinClamp = c->lod_min_clamp;
    d.lodMaxClamp = c->lod_max_clamp;
    d.maxAnisotropy = c->max_anisotropy;
    d.compareFunction = c->compare_function;
    d.borderColor = c->border_color;
    auto* r = new arcturus_engine_sampler;
    std::string why;
    if (!makeSampler(d, &r->sampler, &why)) {
        delete r;
        failed(why);
        return nullptr;
    }
    return r;
}

arcturus_engine_sampler* arcturus_engine_sampler_with_lod(const arcturus_engine_sampler* source, float minimum, float maximum) {
    if (!source) {
        failed("no sampler for an LOD binding");
        return nullptr;
    }
    Sampler bound;
    std::string why;
    if (!samplerWithLod(source->sampler, minimum, maximum, &bound, &why)) {
        failed(why);
        return nullptr;
    }
    return new arcturus_engine_sampler{bound};
}

void arcturus_engine_sampler_free(arcturus_engine_sampler* s) { delete s; }
const uint32_t* arcturus_engine_sampler_words(arcturus_engine_sampler* s) { return s->sampler.words; }

int arcturus_engine_kernel_resource_texture(arcturus_engine_kernel* k, unsigned i, unsigned* textureType, unsigned* element, unsigned* access) {
    if (i >= k->kernel->resources.size()) return -1;
    const Resource& r = k->kernel->resources[i];
    if (r.kind != Resource::kTexture && r.kind != Resource::kImage && r.kind != Resource::kSampler) return -1;
    // MTLTextureType's numbers (MTLTexture.h) from the dimension the instructions address: 1D 0 / 1DArray 1, 2D 2 /
    // 2DArray 3, Cube 5 / CubeArray 6, 3D 7; ~0u for a sampler or a declared texture no instruction touches
    unsigned type = ~0u;
    switch (r.textureDim) {
    case kTexDim1D: type = r.textureArray ? 1 : 0; break;
    case kTexDim2D: type = r.textureArray ? 3 : 2; break;
    case kTexDimCube: type = r.textureArray ? 6 : 5; break;
    case kTexDim3D: type = 7; break;
    default: break;
    }
    // the access the instructions make, when they address the index (Kernel::textures); the declaration's otherwise
    unsigned bits = (r.read ? 1u : 0u) | (r.write ? 2u : 0u);
    if (r.kind != Resource::kSampler && r.index < kMaxTextureSlots) {
        const KernelTexture& t = k->kernel->kernel.textures[r.index];
        if (t.kind != kTexNone) bits = (t.read ? 1u : 0u) | (t.write ? 2u : 0u);
    }
    if (textureType) *textureType = type;
    if (element) *element = r.element;
    if (access) *access = bits;
    return 0;
}

arcturus_engine_queue* arcturus_engine_queue_new(arcturus_engine_device* d) {
    std::string why;
    auto q = CommandQueue::make(*d->gpu, &why);
    if (q == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_queue;
    r->queue = std::move(q);
    r->depthExtrema = arcturus_engine_device_apple3(d);
    r->orderBufferWrites = arcturus_engine_device_apple3(d);
    return r;
}

void arcturus_engine_queue_free(arcturus_engine_queue* q) {
    // (freed inside a deferred job's completion handler: the deferrer's reference to the graveyard, as arcturus_engine_cb_free
    // does, should it be the last; the CommandQueue itself goes with its last command buffer, wherever that is)
    if (Deferrer::inWorker() && q->deferrer != nullptr) Deferrer::retire(std::move(q->deferrer));
    delete q;
}

void arcturus_engine_queue_set_deferred(arcturus_engine_queue* q, int on) {
    if (on && q->deferrer != nullptr && q->deferrer->handsIn() != (on == 2)) q->deferrer.reset();
    if (on && q->deferrer == nullptr) q->deferrer = std::make_shared<Deferrer>(on == 2);
    if (!on) q->deferrer.reset();
}

void arcturus_engine_queue_set_recorder_limit(arcturus_engine_queue* q, int ms) {
    if (q != nullptr && q->deferrer != nullptr) q->deferrer->setHandInMs(ms);
}

void arcturus_engine_cb_keep_here(arcturus_engine_cb* cb) { cb->later.reset(); }

int arcturus_engine_queue_recorder_line(arcturus_engine_queue* q, char* out, size_t size) {
    return q != nullptr && q->deferrer != nullptr && q->deferrer->handsIn() && q->deferrer->line(out, size) ? 1 : 0;
}

arcturus_engine_cb* arcturus_engine_cb_new(arcturus_engine_queue* q) {
    auto* r = new arcturus_engine_cb;
    r->cb = q->queue->commandBuffer();
    if (q->orderBufferWrites) r->patchGpu = &q->queue->gpu();
    r->depthExtrema = q->depthExtrema;
    r->drawOptions.orderBufferWrites = q->orderBufferWrites || compilerIsamSsboEnabled();
    (q->deferrer != nullptr && q->deferrer->handsIn() ? r->later : r->deferrer) = q->deferrer;
    return r;
}

void arcturus_engine_cb_free(arcturus_engine_cb* cb) {
    syncOne(cb);
    // one in flight is waited for first: its callback is handed this very pointer. One already completed is not, and
    // must not be: the last reference may go inside its own callback (an Objective-C object released there), and
    // waiting there for the end of what is running would wait forever.
    CommandBuffer::Status s = cb->cb->status();
    if (s == CommandBuffer::kCommitted || s == CommandBuffer::kScheduled) {
        cb->cb->waitUntilCompleted();
    }
    for (auto* d : {&cb->deferrer, &cb->later}) {
        // freed from inside a deferred job, on the deferrer's own thread: hand its reference to the graveyard so that
        // delete cb below cannot drop the last one here and join the worker thread to itself
        if (Deferrer::inWorker() && *d != nullptr) Deferrer::retire(std::move(*d));
    }
    delete cb;
}

int arcturus_engine_cb_copy(arcturus_engine_cb* cb, arcturus_engine_buffer* from, uint64_t fromOffset, arcturus_engine_buffer* to,
                         uint64_t toOffset, uint64_t length) {
    syncAll(cb);
    if (!cb->cb->copy(*from->buffer, fromOffset, *to->buffer, toOffset, length)) {
        failed(cb->cb->error().empty() ? cb->cb->lastSkipped() : cb->cb->error());
        return -1;
    }
    // the buffers live until the GPU is done with them, whatever the caller frees meanwhile
    cb->cb->keep(from->buffer);
    cb->cb->keep(to->buffer);
    return 0;
}

int arcturus_engine_cb_fill(arcturus_engine_cb* cb, arcturus_engine_buffer* b, uint64_t offset, uint64_t length, uint8_t value) {
    syncAll(cb);
    if (!cb->cb->fill(*b->buffer, offset, length, value)) {
        failed(cb->cb->error().empty() ? cb->cb->lastSkipped() : cb->cb->error());
        return -1;
    }
    cb->cb->keep(b->buffer);
    return 0;
}

int arcturus_engine_cb_blit(arcturus_engine_cb* cb, arcturus_engine_texture* from, unsigned fromLevel, unsigned sx, unsigned sy, unsigned sw, unsigned sh,
                         arcturus_engine_texture* to, unsigned toLevel, unsigned dx, unsigned dy, unsigned dw, unsigned dh, int linear) {
    syncAll(cb);
    if (!cb->cb->blit(*from->texture, fromLevel, render::BlitRect{sx, sy, sw, sh}, *to->texture, toLevel, render::BlitRect{dx, dy, dw, dh}, linear != 0)) {
        failed(cb->cb->error().empty() ? cb->cb->lastSkipped() : cb->cb->error());
        return -1;
    }
    cb->cb->keepAlive(from->texture);
    cb->cb->keepAlive(to->texture);
    return 0;
}

int arcturus_engine_cb_resolve_depth_level(arcturus_engine_cb* cb, arcturus_engine_texture* from,
                                           arcturus_engine_texture* to, unsigned filter, unsigned level) {
    syncAll(cb);
    if (!from || !to || filter > 2 || ((filter || level || to->texture->levels() > 1) && !cb->depthExtrema)) {
        cb->cb->refuse("depth resolve disabled or invalid");
        failed(cb->cb->error());
        return -1;
    }
    if (!(filter ? cb->cb->resolveDepthExtrema(*from->texture, *to->texture, filter == 2, level)
                 : cb->cb->resolveDepthSample0(*from->texture, *to->texture, level))) {
        failed(cb->cb->error().empty() ? cb->cb->lastSkipped() : cb->cb->error());
        return -1;
    }
    cb->cb->keepAlive(from->texture);
    cb->cb->keepAlive(to->texture);
    return 0;
}

int arcturus_engine_cb_resolve_depth_sample0(arcturus_engine_cb* cb, arcturus_engine_texture* from, arcturus_engine_texture* to) {
    return arcturus_engine_cb_resolve_depth_level(cb, from, to, 0, 0);
}

int arcturus_engine_cb_resolve_depth_extrema(arcturus_engine_cb* cb, arcturus_engine_texture* from,
                                             arcturus_engine_texture* to, unsigned filter) {
    return arcturus_engine_cb_resolve_depth_level(cb, from, to, filter ? filter : 3, 0);
}

int arcturus_engine_cb_copy_plane(arcturus_engine_cb* cb, arcturus_engine_texture* texture, unsigned x, unsigned y,
                                  unsigned width, unsigned height, arcturus_engine_buffer* buffer, uint64_t offset,
                                  uint64_t stride, unsigned aspect, int upload) {
    syncAll(cb);
    const auto plane = aspect == 1 ? render::BlitPlane::kDepth : aspect == 2 ? render::BlitPlane::kStencil : render::BlitPlane::kAll;
    if (!cb->cb->copyPlane(*texture->texture, {x, y, width, height}, buffer->buffer, offset, stride, plane, upload != 0)) {
        failed(cb->cb->error().empty() ? cb->cb->lastSkipped() : cb->cb->error());
        return -1;
    }
    return 0;
}

int arcturus_engine_cb_blit_rotated(arcturus_engine_cb* cb, arcturus_engine_texture* from, arcturus_engine_texture* to, unsigned rotation) {
    syncAll(cb);
    render::Options o;
    o.rotate2d = uint8_t(rotation > 5 ? 6 : rotation);   // (a value past 5 still refused by encodeBlit, not wrapped into range)
    const Texture &f = *from->texture, &t = *to->texture;
    if (!cb->cb->blit(f, 0, render::BlitRect{0, 0, f.width(), f.height()}, t, 0, render::BlitRect{0, 0, t.width(), t.height()}, false, o)) {
        failed(cb->cb->error().empty() ? cb->cb->lastSkipped() : cb->cb->error());
        return -1;
    }
    cb->cb->keepAlive(from->texture);
    cb->cb->keepAlive(to->texture);
    return 0;
}

void arcturus_engine_cb_skip_refused(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setSkipRefused(on != 0); });
    cb->cb->setSkipRefused(on != 0);
}

void arcturus_engine_cb_enable_submit_cost(arcturus_engine_cb* cb) {
    // Called before recording. The deferred recorder's execution time is
    // not the caller's wall time. Never turn on synchronous encoding to sample it.
    if (!cb->deferrer) cb->cb->enableSubmitCost();
}

void arcturus_engine_cb_enable_window_cost(arcturus_engine_cb* cb, unsigned window) {
    if (!cb->deferrer && (window == 1 || window == 2)) cb->cb->enableSubmitCost(window);
}

void arcturus_engine_cb_log_submit_cost(arcturus_engine_cb* cb, void (*emit)(const char*)) {
    cb->cb->logSubmitCost(emit);
    // Bound the pass listing to one multi-pass frame per process. A
    // shorter or overflowing frame does not spend this allowance.
    static std::atomic<bool> taken{false};
    if (cb->cb->submitCost() && cb->cb->counts().passes >= 32 && !taken.exchange(true)) {
        if (!cb->cb->logSubmitPasses(emit)) taken.store(false);
    }
}

void arcturus_engine_cb_log_frame_map(arcturus_engine_cb* cb, void (*emit)(const char*)) {
    static std::atomic<unsigned> seen{0};
    cb->cb->logSubmitCost(emit);
    cb->cb->logFrameMap(emit, seen);
}

void arcturus_engine_cb_set_profile(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setProfile(on != 0); });
    cb->cb->setProfile(on != 0);
}

void arcturus_engine_cb_set_perf_counters(arcturus_engine_cb* cb) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb] { cb->cb->setPerfCounters(); });
    cb->cb->setPerfCounters();
}

void arcturus_engine_set_stream_dump(void (*emit)(const char*)) { streamDump = emit; }
void arcturus_engine_set_frag_coord(int on) { render::fragCoordAlone = on != 0; }
void arcturus_engine_set_mrt_count(int on) { render::mrtWritten = on != 0; }
void arcturus_engine_set_tile_quiet(int on) { render::tileQuiet = on != 0; }
void arcturus_engine_cb_small_clear(arcturus_engine_cb* cb, unsigned* alone, unsigned* heads) {
    syncOne(cb);
    const auto& c = cb->cb->counts();
    *alone = c.smallClears;
    *heads = c.smallHeads;
}
void arcturus_engine_set_small_clear(int on) { render::smallClear3D = on != 0; }
void arcturus_engine_set_clear_2d(unsigned how) {
    render::clear2dWord = how & 1 ? a6xx::A6XX_RB_2D_BLIT_CNTL_UNK17_2 : 0;
    render::clear2dMarker = (how & 2) != 0;
}
void arcturus_engine_set_pass_trim(int on) { render::trimPassZ = on != 0; }
void arcturus_engine_set_fs_waves(unsigned which) { render::narrowWaves = which; }
void arcturus_engine_set_tile_waits(int on) { render::tileWaits = on != 0; }

unsigned arcturus_engine_override_registers(const char* text) {
    pm4::overrideCount = 0;
    while (text != nullptr && *text && pm4::overrideCount < pm4::kMaxOverrides) {
        char* end = nullptr;
        const unsigned long r = strtoul(text, &end, 16);
        if (end == text || *end != ':' || r > 0x3ffff) break;
        const char* v = end + 1;
        const unsigned long value = strtoul(v, &end, 16);
        if (end == v) break;
        unsigned long mask = ~0u;
        if (*end == '/') {
            const char* m = end + 1;
            mask = strtoul(m, &end, 16);
            if (end == m || (value & ~mask) != 0) break;
        }
        pm4::overrides[pm4::overrideCount++] = {uint32_t(r), uint32_t(value), uint32_t(mask)};
        text = *end == ',' ? end + 1 : nullptr;
    }
    return pm4::overrideCount;
}

int arcturus_engine_cb_perf_counters(arcturus_engine_cb* cb, char* out, unsigned cap) {
    syncOne(cb);
    const std::vector<uint64_t> v = cb->cb->perfCounters();
    if (v.empty() || out == nullptr || cap == 0) return 0;
    int n = snprintf(out, cap, "us=%.2f", cb->cb->perfMicroseconds());
    for (size_t i = 0; i < v.size() && n > 0 && unsigned(n) < cap; i++) {
        n += snprintf(out + n, cap - unsigned(n), " %s=%llu", CommandBuffer::kPerfCounters[i].name, (unsigned long long)v[i]);
    }
    return n > 0 && unsigned(n) < cap ? n : 0;
}

int arcturus_engine_cb_pass_time(arcturus_engine_cb* cb, unsigned i, unsigned* kind, unsigned* width, unsigned* height, unsigned* draws, double* us) {
    syncOne(cb);
    const std::vector<CommandBuffer::PassTime> t = cb->cb->passTimes();
    if (i >= t.size()) return i == 0 ? 0 : -1;
    if (kind) *kind = t[i].kind;
    if (width) *width = t[i].width;
    if (height) *height = t[i].height;
    if (draws) *draws = t[i].draws;
    if (us) *us = t[i].us;
    return int(t.size());
}

void arcturus_engine_cb_counts(arcturus_engine_cb* cb, unsigned* passes, unsigned* draws, unsigned* dispatches, unsigned* copies, unsigned* clears) {
    syncOne(cb);
    const CommandBuffer::Counts& c = cb->cb->counts();
    if (passes) *passes = c.passes;
    if (draws) *draws = c.draws;
    if (dispatches) *dispatches = c.dispatches;
    if (copies) *copies = c.copies;
    if (clears) *clears = c.clears;
}

void arcturus_engine_cb_set_gmem(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setGmem(on != 0); });
    cb->cb->setGmem(on != 0);
}

void arcturus_engine_cb_set_clear_around(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setClearAround(on != 0); });
    cb->cb->setClearAround(on != 0);
}
arcturus_clear_around arcturus_engine_cb_clear_around(arcturus_engine_cb* cb) {
    syncOne(cb);
    const auto& s = cb->cb->clearAroundStats();
    return {s.passes, s.asked, s.cleared, s.accepted, s.empty,
            s.route, s.state, s.shader, s.alias, s.source, s.busy, s.shape, s.cost, s.moved};
}
void arcturus_engine_cb_set_small_tile(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setSmallTile(on != 0); });
    cb->cb->setSmallTile(on != 0);
}
void arcturus_engine_cb_set_small_tile_limits(arcturus_engine_cb* cb, unsigned tiles, unsigned draws) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, tiles, draws] { cb->cb->setSmallTileLimits(tiles, draws); });
    cb->cb->setSmallTileLimits(tiles, draws);
}
unsigned arcturus_engine_cb_small_blocks(arcturus_engine_cb* cb) {
    syncOne(cb);
    return cb->cb->counts().smallBlocks;
}
unsigned arcturus_engine_cb_small_tiles(arcturus_engine_cb* cb) {
    syncOne(cb);
    return cb->cb->counts().smallTiles;
}

void arcturus_engine_cb_set_gmem_off(arcturus_engine_cb* cb, unsigned bits) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, bits] { cb->cb->setGmemOff(bits); });
    cb->cb->setGmemOff(bits);
}
void arcturus_engine_cb_set_statics_exclude(arcturus_engine_cb* cb, uint32_t blocks) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, blocks] { cb->cb->setStaticsExclude(blocks); });
    cb->cb->setStaticsExclude(blocks);
}

void arcturus_engine_cb_set_gmem_tuned(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setGmemTuned(on != 0); });
    cb->cb->setGmemTuned(on != 0);
}

void arcturus_engine_cb_set_fetch_log(arcturus_engine_cb* cb) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb] { cb->cb->setFetchLog(true); });
    cb->cb->setFetchLog(true);
}

void arcturus_engine_cb_set_gmem_min_draws(arcturus_engine_cb* cb, unsigned draws) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, draws] { cb->cb->setGmemMinDraws(draws); });
    cb->cb->setGmemMinDraws(draws);
}

void arcturus_engine_cb_set_gmem_heavy(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setGmemHeavy(on != 0); });
    cb->cb->setGmemHeavy(on != 0);
}

void arcturus_engine_cb_set_gmem_grid(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setGmemGrid(on != 0); });
    cb->cb->setGmemGrid(on != 0);
}

unsigned arcturus_engine_cb_grid_changes(arcturus_engine_cb* cb) {
    return cb->cb->gridChanges();
}

void arcturus_engine_cb_set_gmem_prefix(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setGmemPrefix(on != 0); });
    cb->cb->setGmemPrefix(on != 0);
}

void arcturus_engine_cb_set_cover(arcturus_engine_cb* cb, int on, int probe) {
    auto setup = [cb, on, probe] {
        cb->cover = on != 0;
        cb->coverProbe = probe != 0;
        cb->cb->setCover(cb->cover);
        cb->cb->setCoverPart((on & 2) != 0);
        // ArcFetch only wants counters, including on a deferred recorder.
        // No recorder CPU durations are reported as client timings.
        if (probe) cb->cb->enableSubmitCost();
    };
    if (deferring(cb)) return cb->deferrer->post(cb->pending, std::move(setup));
    setup();
}

void arcturus_engine_cb_log_cover(arcturus_engine_cb* cb, void (*emit)(const char*)) {
    if (!emit || cb->cb->status() != CommandBuffer::kCompleted) return;
    if (!cb->coverProbe) {
        if (!cb->coverDraws) return;
        // Count draws with a validated setVertexBytes binding, before
        // geometry and previous writes veto the proof. No application bytes.
        static std::atomic<uint32_t> buffers{0}, draws{0}, tagged{0}, slot0{0}, peak{0};
        const auto order = std::memory_order_relaxed;
        const auto n = buffers.fetch_add(1, order) + 1;
        const auto total = draws.fetch_add(cb->coverDraws, order) + cb->coverDraws;
        const auto yes = tagged.fetch_add(cb->coverTagged, order) + cb->coverTagged;
        const auto zero = slot0.fetch_add(cb->coverSlot0, order) + cb->coverSlot0;
        auto old = peak.load(order);
        while (old < cb->coverPeak && !peak.compare_exchange_weak(old, cb->coverPeak, order)) {}
        if (n == 1 || !(n % 256)) {
            char line[144];
            snprintf(line, sizeof(line), "frP: cover source buffers=%u draws=%u tagged=%u slot0=%u peak=%u limit=%u!",
                     n, total, yes, zero, peak.load(order), ARCTURUS_ENGINE_ARENA_BYTES);
            emit(line);
        }
        // ...and the draws looked at as their buffer was submitted (CommandBuffer::dropCovered)
        static std::atomic<uint32_t> asked{0}, known{0}, full{0}, dropped{0}, loads{0}, plates{0}, hidden{0};
        const auto& c = cb->cb->counts();
        const auto a = asked.fetch_add(c.coverAsked, order) + c.coverAsked, k = known.fetch_add(c.coverKnown, order) + c.coverKnown;
        const auto f = full.fetch_add(c.coverFull, order) + c.coverFull, x = dropped.fetch_add(c.coverDropped, order) + c.coverDropped;
        const auto l = loads.fetch_add(c.coverLoads, order) + c.coverLoads;
        const auto pl = plates.fetch_add(c.coverPlates, order) + c.coverPlates, h = hidden.fetch_add(c.coverHidden, order) + c.coverHidden;
        if (n == 1 || !(n % 256)) {
            char line[192];
            snprintf(line, sizeof(line), "frP: cover late buffers=%u asked=%u known=%u full=%u dropped=%u loads=%u plates=%u hidden=%u!", n, a, k, f, x, l, pl, h);
            emit(line);
            if (const uint32_t seen = render::split30Seen.load(order)) {
                const char* whole = render::split30Why.load(order);
                snprintf(line, sizeof(line), "frP: split30 so far cut=%u of=%u whole=%s!", render::split30Done.load(order), seen, whole ? whole : "none");
                emit(line);
            }
            char reasons[400];
            size_t used = size_t(snprintf(reasons, sizeof(reasons), "frP: cover why"));
            for (unsigned i = 0; i < 65; i++) {
                const uint32_t times = cover::why[i].load(order);
                if (times != 0 && used + 16 < sizeof(reasons)) used += size_t(snprintf(reasons + used, sizeof(reasons) - used, " %u:%u", i, times));
            }
            const auto held = [&](const cover::Held& h) {
                if (h.state.load(std::memory_order_acquire) != 2) return;
                char text[160];
                snprintf(text, sizeof(text), "frP: cover held bo=%u kind=%u off=%llu times=%u %s!", h.bo, h.kind, (unsigned long long)h.offset,
                         h.times.load(order), h.name);
                emit(text);
            };
            if (!(n % 1024)) {
                for (const auto& h : cover::stopped) held(h);
                for (const auto& h : cover::writers) held(h);
            }
            snprintf(reasons + used, sizeof(reasons) - used, "!");
            emit(reasons);
            // (once each: what the first draw of each of measure's reasons looked like)
            for (unsigned i = 0; i < 64; i++) {
                cover::Sample& s = cover::samples[i];
                uint32_t whole = 2;
                if (!s.state.compare_exchange_strong(whole, 3, std::memory_order_acquire)) continue;
                char text[640];
                size_t at = size_t(snprintf(text, sizeof(text), "frP: cover rect why=%u clip=%u,%u-%u,%u v=", i, s.clip[0], s.clip[1], s.clip[2], s.clip[3]));
                for (unsigned k = 0; k < 6; k++) at += size_t(snprintf(text + at, sizeof(text) - at, "%s%g,%g,%g,%g", k ? "/" : "", s.raw[k][0], s.raw[k][1], s.raw[k][2], s.raw[k][3]));
                at += size_t(snprintf(text + at, sizeof(text) - at, " m="));
                for (unsigned k = 0; k < 16; k++) at += size_t(snprintf(text + at, sizeof(text) - at, "%s%g", k ? "," : "", s.matrix[k]));
                snprintf(text + at, sizeof(text) - at, "!");
                emit(text);
            }
        }
        return;
    }
    const auto* cost = cb->cb->submitCost();
    if (!cost || cost->overflow) {
        emit("frP: cover unavailable!");
        return;
    }
    const auto passes = cb->cb->passTimes();
    for (size_t i = 0; i < passes.size() && i < CommandBuffer::kMaxProfiled; ++i) {
        const auto& p = passes[i];
        if (p.kind != CommandBuffer::kPassDraw) continue;
        const auto& m = cost->passes[i];
        char line[160];
        snprintf(line, sizeof(line), "frP: cover q=%u p=%zu %ux%u d=%u t=%u dead=%u hidden=%u load=%u known=%u!",
                 cb->cb->fenceNumber(), i, p.width, p.height, p.draws, p.tiles,
                 unsigned(m.dead), unsigned(m.hidden), unsigned(m.coverLoad), unsigned(m.known));
        emit(line);
    }
}

void arcturus_engine_cb_set_gmem_split(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setGmemSplit(on != 0); });
    cb->cb->setGmemSplit(on != 0);
}
void arcturus_engine_cb_set_gmem_split30(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setGmemSplit(on != 0, true); });
    cb->cb->setGmemSplit(on != 0, true);
}
void arcturus_engine_cb_set_gmem_single(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setGmemSingle(on != 0); });
    cb->cb->setGmemSingle(on != 0);
}
void arcturus_engine_cb_set_merge_rename(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setMergeRename(on != 0); });
    cb->cb->setMergeRename(on != 0);
}

void arcturus_engine_cb_set_pass_merge(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setPassMerge(on != 0); });
    cb->cb->setPassMerge(on != 0);
}

void arcturus_engine_cb_set_gmem_scroll(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setGmemScroll(on != 0); });
    cb->cb->setGmemScroll(on != 0);
}

unsigned arcturus_engine_cb_scroll_stats(arcturus_engine_cb* cb, unsigned* rejected, uint64_t* strips, uint64_t* compact) {
    const auto stats = cb->cb->scrollStats();
    if (rejected) *rejected = stats.rejected;
    if (strips) *strips = stats.strips;
    if (compact) *compact = stats.compact;
    return stats.changed;
}

void arcturus_engine_cb_set_gmem_native(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setGmemNative(on != 0); });
    cb->cb->setGmemNative(on != 0);
}

void arcturus_engine_cb_log_gmem_heavy(arcturus_engine_cb* cb, void (*emit)(unsigned, unsigned, unsigned, unsigned)) {
    // The completion handler must not wait on the deferrer or a fence.
    cb->cb->logGmemHeavy(emit);
}

void arcturus_engine_cb_set_gmem_max_tiles(arcturus_engine_cb* cb, unsigned tiles) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, tiles] { cb->cb->setGmemMaxTiles(tiles); });
    cb->cb->setGmemMaxTiles(tiles);
}

void arcturus_engine_cb_set_gmem_binning(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setGmemBinning(on != 0); });
    cb->cb->setGmemBinning(on != 0);
}

void arcturus_engine_cb_set_sync_prog(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { if (on > 1) cb->cb->setSyncProgLong(uint32_t(on)); else cb->cb->setSyncProg(on != 0); });
    if (on > 1) cb->cb->setSyncProgLong(uint32_t(on));
    else cb->cb->setSyncProg(on != 0);
}

void arcturus_engine_cb_set_null_fs_textures(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setNullFsTextures(on != 0); });
    cb->cb->setNullFsTextures(on != 0);
}

void arcturus_engine_cb_enable_pass_log(arcturus_engine_cb* cb, unsigned width, unsigned height) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, width, height] { cb->cb->enablePassLog(width, height); });
    cb->cb->enablePassLog(width, height);
}

void arcturus_engine_cb_enable_job_log(arcturus_engine_cb* cb) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb] { cb->cb->enablePassLog(0, 0, true); });
    cb->cb->enablePassLog(0, 0, true);
}

void arcturus_engine_cb_enable_pass_cost_log(arcturus_engine_cb* cb, unsigned width, unsigned height) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, width, height] { cb->cb->enablePassLog(width, height, false, true); });
    cb->cb->enablePassLog(width, height, false, true);
}

void arcturus_engine_cb_note_selection(arcturus_engine_cb* cb, unsigned pipeline, unsigned variant, char decision) {
    if (!pipeline || variant > UINT16_MAX || decision < 'A' || decision > 'Z') return;
    uint64_t tag = (uint64_t(pipeline) << 24) | (uint64_t(variant) << 8) | uint8_t(decision);
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, tag] { cb->nextSelection = tag; });
    cb->nextSelection = tag;
}

void arcturus_engine_cb_log_passes(arcturus_engine_cb* cb, unsigned minUs, unsigned draws,
                                   int (*emit)(const char*, void*), void* context) {
    // Completion callback only. Do not wait on the deferrer or fence.
    cb->cb->logPasses(minUs, draws, emit, context);
}

void arcturus_engine_cb_set_pass_clock(arcturus_engine_cb* cb, unsigned nth, unsigned window, int detail) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [=] { cb->cb->setPassClock(nth, window, detail); });
    cb->cb->setPassClock(nth, window, detail);
}

void arcturus_engine_cb_log_pass_clock(arcturus_engine_cb* cb, void (*emit)(const char*)) {
    cb->cb->logPassClock(emit);
}

void arcturus_engine_same_probe(int on) { setSameProbe(on != 0); }
void arcturus_engine_cb_set_same_probe(arcturus_engine_cb* cb, unsigned nth, unsigned window) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [=] { cb->cb->setSameMap(nth, window); });
    cb->cb->setSameMap(nth, window);
}
void arcturus_engine_cb_log_same(arcturus_engine_cb* cb, void (*emit)(const char*)) {
    cb->cb->logSameMap(emit);
}
void arcturus_engine_cb_set_same_skip(arcturus_engine_cb* cb, unsigned mode) {
    arcturus_engine_cb_set_same_limit(cb, mode, 100);
}
void arcturus_engine_cb_set_same_limit(arcturus_engine_cb* cb, unsigned mode, unsigned usec) {
    const uint64_t budget = 1000ull * (usec <= 2000 ? usec : 100);
    if (!cb) return;
    if (mode > 2) mode = 0;
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [=] { cb->cb->setSameSkip(mode, budget); });
    cb->cb->setSameSkip(mode, budget);
}
unsigned arcturus_engine_cb_same_hits(arcturus_engine_cb* cb) {
    // Completion may run on the recorder. Do not drain its own pending jobs.
    return cb && cb->cb->status() == CommandBuffer::kCompleted ? cb->cb->sameHits() : 0;
}
int arcturus_engine_cb_same_stats(arcturus_engine_cb* cb, uint64_t out[15]) {
    return cb && cb->cb->status() == CommandBuffer::kCompleted && cb->cb->sameStats(out);
}
void arcturus_engine_cb_log_same_skip(arcturus_engine_cb* cb, void (*emit)(const char*)) {
    if (cb && emit) cb->cb->logSameSkip(emit);
}
void arcturus_engine_cb_set_input_probe(arcturus_engine_cb* cb, unsigned nth, unsigned window) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [=] { cb->cb->setGlass(nth, window, true); });
    cb->cb->setGlass(nth, window, true);
}

void arcturus_engine_cb_set_glass(arcturus_engine_cb* cb, unsigned nth, unsigned window) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [=] { cb->cb->setGlass(nth, window); });
    cb->cb->setGlass(nth, window);
}

void arcturus_engine_cb_log_glass(arcturus_engine_cb* cb, void (*emit)(const char*)) {
    cb->cb->logGlass(emit);
}

void arcturus_engine_cb_set_profile_draws(arcturus_engine_cb* cb, int on) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, on] { cb->cb->setProfileDraws(on != 0); });
    cb->cb->setProfileDraws(on != 0);
}

int arcturus_engine_cb_draw_place(arcturus_engine_cb* cb, unsigned i, unsigned* pass, unsigned area[4]) {
    syncOne(cb);
    if (cb->drawTimes.empty()) cb->drawTimes = cb->cb->drawTimes();
    if (i >= cb->drawTimes.size()) return -1;
    if (pass) *pass = cb->drawTimes[i].pass;
    for (int k = 0; area != nullptr && k < 4; k++) area[k] = cb->drawTimes[i].area[k];
    return int(cb->drawTimes.size());
}

int arcturus_engine_cb_draw_time(arcturus_engine_cb* cb, unsigned i, const char** name, double* us) {
    syncOne(cb);
    if (cb->drawTimes.empty() || i == 0) cb->drawTimes = cb->cb->drawTimes();
    if (i >= cb->drawTimes.size()) return i == 0 ? 0 : -1;
    if (name) *name = cb->drawTimes[i].name.c_str();
    if (us) *us = cb->drawTimes[i].us;
    return int(cb->drawTimes.size());
}

unsigned arcturus_engine_cb_binned_passes(arcturus_engine_cb* cb) {
    syncOne(cb);
    return cb->cb->counts().binnedPasses;
}

bool arcturus_engine_cb_split_result(arcturus_engine_cb* cb, arcturus_split_result* out) {
    if (!cb || !out) return false;
    syncOne(cb);
    const auto& n = cb->cb->counts();
    *out = {n.draws, n.splitProposed, n.splitLast, n.splitAt,
            n.splitAt ? n.splitFirst : n.tiles, n.splitRest};
    return cb->cb->status() == CommandBuffer::kCompleted && !cb->cb->skipped() &&
           n.passes == n.gmemPasses && n.gmemPasses == (n.splitAt ? 2u : 1u) &&
           n.tiles == out->first + out->rest;
}

unsigned arcturus_engine_cb_merged_passes(arcturus_engine_cb* cb) {
    syncOne(cb);
    return cb->cb->counts().mergedPasses;
}

bool arcturus_engine_cb_merge_stats(arcturus_engine_cb* cb, arcturus_merge_stats* out) {
    if (!cb || !out) return false;
    syncOne(cb);
    const auto& m = cb->cb->mergeStats();
    *out = {m.boundaries, m.sys, m.dual, m.promoted, m.joined, m.war, m.raw, m.waw,
            m.side, m.action, m.blocked, m.aux1, m.aux2, m.other, m.ssbo,
            m.renamed, m.ineligible, m.untracked, m.external, m.declined, m.pool,
            m.shader, m.query, m.indirect, m.patch, m.image, m.missing, m.binding, m.unknown,
            m.reached, m.words, m.isolated, m.proved, m.unproved, m.aliases,
            m.pageHits, m.pageCalls, m.budget, m.auxIdle, m.multi, m.pageNs, m.proofNs, m.stamped, {}};
    size_t pos = 0;
    for (const auto& why : m.maskReasons) {
        const auto room = sizeof(out->reasons) - pos;
        int n = std::snprintf(out->reasons + pos, room, " %s=%u", why.first.c_str(), why.second);
        if (n < 0 || size_t(n) >= room) break;
        pos += size_t(n);
    }
    return m.boundaries || m.words >= 28000 || m.side || m.reached || m.multi || pos;
}

bool arcturus_engine_cb_merge_detail(arcturus_engine_cb* cb, unsigned i, char* text, size_t capacity) {
    if (!cb || !text || !capacity) return false;
    syncOne(cb);
    const auto& list = cb->cb->mergeStats().details;
    if (i >= list.size()) return false;
    const auto& d = list[i];
    const auto& x = d.input;
    const auto& y = d.target;
    const int n = std::snprintf(text, capacity,
        "site=%s end=%s draw=%u slot=%s%u why=%s in=%s prot=%u gpu=%llx+%llu vs=c%u:%s prot=%u gpu=%llx+%llu",
        d.site, d.end, d.draw, d.slot, d.index, d.why, x.kind, unsigned(x.protectedScanout),
        (unsigned long long)x.gpu, (unsigned long long)x.size, d.color, y.kind,
        unsigned(y.protectedScanout), (unsigned long long)y.gpu, (unsigned long long)y.size);
    return n > 0 && size_t(n) < capacity;
}

void arcturus_engine_cb_gmem_counts(arcturus_engine_cb* cb, unsigned* passes, unsigned* tiles) {
    syncOne(cb);
    if (passes) *passes = cb->cb->counts().gmemPasses;
    if (tiles) *tiles = cb->cb->counts().tiles;
}

const char* arcturus_engine_cb_gmem_refusal(arcturus_engine_cb* cb) {
    syncOne(cb); return cb->cb->gmemRefusal().c_str(); }

const char* arcturus_engine_cb_pass_sysmem_why(arcturus_engine_cb* cb, unsigned i) {
    syncOne(cb); return cb->cb->passSysmemWhy(i); }

int arcturus_engine_cb_pass_attachments(arcturus_engine_cb* cb, unsigned i, unsigned* attached, unsigned* touched) {
    syncOne(cb);
    const std::vector<CommandBuffer::PassTime> t = cb->cb->passTimes();
    if (i >= t.size()) return -1;
    *attached = t[i].attached;
    *touched = t[i].touched;
    return 0;
}

int arcturus_engine_cb_pass_fetches(arcturus_engine_cb* cb, unsigned i, unsigned* fetches, unsigned* barriers) {
    syncOne(cb);
    const std::vector<CommandBuffer::PassTime> t = cb->cb->passTimes();
    if (i >= t.size()) return -1;
    *fetches = t[i].fetches;
    *barriers = t[i].barriers;
    return 0;
}

int arcturus_engine_cb_pass_tiles(arcturus_engine_cb* cb, unsigned i) {
    syncOne(cb);
    const std::vector<CommandBuffer::PassTime> t = cb->cb->passTimes();
    return i < t.size() ? int(t[i].tiles) : -1;
}

int arcturus_engine_cb_refuse(arcturus_engine_cb* cb, const char* why) {
    if (deferring(cb)) {
        std::string w = why != nullptr ? why : "refused";
        cb->deferrer->post(cb->pending, [cb, w] { cb->cb->refuseWork(w); });
        return -1;
    }
    cb->cb->refuseWork(why != nullptr ? why : "refused");
    return -1;
}

unsigned arcturus_engine_cb_skipped(arcturus_engine_cb* cb, const char** last) {
    syncOne(cb);
    if (last != nullptr) *last = cb->cb->lastSkipped().c_str();
    return cb->cb->skipped();
}

int arcturus_engine_cb_generate_mipmaps(arcturus_engine_cb* cb, arcturus_engine_texture* t) {
    syncAll(cb);
    if (!cb->cb->generateMipmaps(*t->texture)) {
        failed(cb->cb->error().empty() ? cb->cb->lastSkipped() : cb->cb->error());
        return -1;
    }
    cb->cb->keepAlive(t->texture);
    return 0;
}

namespace {
#ifdef ARCTURUS_ENGINE_MESA
static void noteXr(XrWrites& w, unsigned slot, const Texture* t) {
    static_assert(kMaxTextureSlots <= 32, "XR write masks follow texture slots");
    if (!t || !t->xrRounded()) return;
    w.mask |= 1u << slot;
    if (unsigned(t->format()) & 1) w.gamma |= 1u << slot;
    if (t->info().hasAlpha) w.alpha |= 1u << slot;
}
static int refuseXr(arcturus_engine_cb* cb, const std::string& why) {
    failed(why);
    cb->cb->refuse(why);
    return -1;
}
#endif
// the dispatches' shared half: the bindings from the C tables, the dispatch itself (DO), and what has to live until
// the GPU is done with it
int dispatchWith(arcturus_engine_cb* cb, arcturus_engine_kernel* k, arcturus_engine_buffer* const* buffers, const uint64_t* offsets, unsigned count,
                 arcturus_engine_texture* const* textures, unsigned textureCount, arcturus_engine_sampler* const* samplers, unsigned samplerCount,
                 const std::function<bool(const Bindings&, const Kernel&)>& dispatch) {
    Bindings b;
    b.buffers.resize(count);
    for (unsigned i = 0; i < count; i++) {
        if (buffers[i] != nullptr) {
            b.buffers[i] = Binding{buffers[i]->buffer.get(), offsets != nullptr ? offsets[i] : 0};
        }
    }
    b.textures.resize(textureCount, nullptr);
    for (unsigned i = 0; i < textureCount; i++) {
        if (textures[i] != nullptr) b.textures[i] = textures[i]->texture.get();
    }
    b.samplers.resize(samplerCount, nullptr);
    for (unsigned i = 0; i < samplerCount; i++) {
        if (samplers[i] != nullptr) b.samplers[i] = &samplers[i]->sampler;
    }
    // the kernel's own constexpr samplers at the indices the front end gave them (past the API's)
    for (const auto& [index, sampler] : k->kernel->inlineSamplers) {
        if (b.samplers.size() <= index) b.samplers.resize(index + 1, nullptr);
        b.samplers[index] = &sampler;
    }
    // the encoder's threadgroup memory goes past the kernel's static arrays, where the front end put the argument
    if (k->kernel->hasThreadgroupArg) {
        // end to end from the base, in index order, each 16-aligned (Metal's own rule for the lengths)
        uint32_t at = k->kernel->threadgroupArgBase;
        const uint32_t args = std::max(k->kernel->numThreadgroupArgs, 1u);
        for (uint32_t i = 0; i < args && i < 8; i++) {
            if (i != 0) b.threadgroupBases.push_back(at);
            const uint32_t length = i == 0 ? cb->threadgroupLength : cb->threadgroupLengths[i];
            at += (length + 15) / 16 * 16;
        }
        b.sharedBytes = at;
        b.threadgroupBasesUbo = k->kernel->threadgroupBasesUbo;
    }
    // the members of its argument buffers, from what the sets hold, at the indices the front end gave them
    std::vector<std::shared_ptr<const void>> members;
    std::string whyMembers;
    if (!bindArgumentBuffers(k->kernel->resources, &b, &members, &whyMembers)) {
        failed(whyMembers);
        cb->cb->refuse(whyMembers);
        return -1;
    }
    for (auto& m : members) cb->cb->keepAlive(std::move(m));
    // the addresses of the buffers the kernel compares, after the sets' members are bound (one of them may be one)
    if (!k->kernel->runtimeAddressBindings.empty()) {
        b.threadgroupBasesUbo = k->kernel->threadgroupBasesUbo;
        b.threadgroupBases.resize(8 + 2 * k->kernel->runtimeAddressBindings.size(), 0u);
        for (size_t i = 0; i < k->kernel->runtimeAddressBindings.size(); i++) {
            const uint32_t at = k->kernel->runtimeAddressBindings[i];
            const uint64_t address = at < b.buffers.size() && b.buffers[at].buffer != nullptr
                                         ? b.buffers[at].buffer->gpuAddress() + b.buffers[at].offset : 0;
            b.threadgroupBases[8 + 2 * i] = uint32_t(address);
            b.threadgroupBases[9 + 2 * i] = uint32_t(address >> 32);
        }
    }
    const Kernel* selected = &k->kernel->kernel;
#ifdef ARCTURUS_ENGINE_MESA
    if (xrPerWrite.load()) {
        XrWrites writes;
        for (unsigned i = 0; i < b.textures.size() && i < kMaxTextureSlots; ++i)
            if (selected->textures[i].write) noteXr(writes, i, b.textures[i]);
        if (writes.mask) {
            if (!k->xr) return refuseXr(cb, "XR writes require a plain AIR compute pipeline");
            auto& v = *k->xr;
            std::lock_guard<std::mutex> guard(v.mu);
            if (!v.matches(writes)) {
                std::string why;
                auto next = compileXrKernel(v.bytes.data(), v.bytes.size(), v.constants, writes, &why);
                if (!next) return refuseXr(cb, why);
                v.target = std::move(next);
                v.key = writes;
            }
            selected = &v.target->kernel;
            cb->cb->keepAlive(v.target);
        }
    }
#endif
    if (!dispatch(b, *selected)) {
        failed(cb->cb->error().empty() ? cb->cb->lastSkipped() : cb->cb->error());
        return -1;
    }
    for (unsigned i = 0; i < count; i++) {
        if (buffers[i] != nullptr) cb->cb->keep(buffers[i]->buffer);
    }
    // the textures' memory as the buffers': kept until the GPU is done, whatever the caller frees meanwhile (the
    // dispatch keeps the Buffer already; the Texture object itself is kept so that a freed handle leaves nothing dangling)
    for (unsigned i = 0; i < textureCount; i++) {
        if (textures[i] != nullptr) {
            cb->cb->keep(textures[i]->texture->buffer());
            cb->cb->keepAlive(textures[i]->texture);
        }
    }
    cb->cb->keepAlive(k->kernel);   // the words the dispatch names live until the GPU is done with them
    return 0;
}
}  // namespace

int arcturus_engine_cb_dispatch2(arcturus_engine_cb* cb, arcturus_engine_kernel* k, const unsigned groups[3], const unsigned threads[3],
                              arcturus_engine_buffer* const* buffers, const uint64_t* offsets, unsigned count,
                              arcturus_engine_texture* const* textures, unsigned textureCount,
                              arcturus_engine_sampler* const* samplers, unsigned samplerCount) {
    syncAll(cb);
    const uint32_t g[3] = {groups[0], groups[1], groups[2]}, t[3] = {threads[0], threads[1], threads[2]};
    return dispatchWith(cb, k, buffers, offsets, count, textures, textureCount, samplers, samplerCount,
                        [&](const Bindings& b, const Kernel& selected) { return cb->cb->dispatch(selected, g, t, b); });
}

int arcturus_engine_cb_dispatch_threads(arcturus_engine_cb* cb, arcturus_engine_kernel* k, const unsigned grid[3], const unsigned local[3],
                                       arcturus_engine_buffer* const* buffers, const uint64_t* offsets, unsigned count,
                                       arcturus_engine_texture* const* textures, unsigned textureCount,
                                       arcturus_engine_sampler* const* samplers, unsigned samplerCount) {
    syncAll(cb);
    if (!grid[0] || !grid[1] || !grid[2]) return 0;
    return dispatchWith(cb, k, buffers, offsets, count, textures, textureCount, samplers, samplerCount,
                        [&](const Bindings& b, const Kernel& selected) { return cb->cb->dispatchThreads(selected, grid, local, b); });
}

int arcturus_engine_cb_dispatch_indirect(arcturus_engine_cb* cb, arcturus_engine_kernel* k, arcturus_engine_buffer* args, uint64_t argsOffset, const unsigned threads[3],
                                      arcturus_engine_buffer* const* buffers, const uint64_t* offsets, unsigned count,
                                      arcturus_engine_texture* const* textures, unsigned textureCount,
                                      arcturus_engine_sampler* const* samplers, unsigned samplerCount) {
    syncAll(cb);
    const uint32_t t[3] = {threads[0], threads[1], threads[2]};
    const int r = dispatchWith(cb, k, buffers, offsets, count, textures, textureCount, samplers, samplerCount,
                               [&](const Bindings& b, const Kernel& selected) { return cb->cb->dispatchIndirect(selected, *args->buffer, argsOffset, t, b); });
    if (r == 0) cb->cb->keep(args->buffer);   // the GPU reads the counts out of it as it runs
    return r;
}

void arcturus_engine_cb_set_threadgroup_length(arcturus_engine_cb* cb, unsigned length) {
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, length] { cb->threadgroupLength = length; });
    cb->threadgroupLength = length;
}

void arcturus_engine_cb_set_threadgroup_length_at(arcturus_engine_cb* cb, unsigned index, unsigned length) {
    if (index == 0) return arcturus_engine_cb_set_threadgroup_length(cb, length);
    if (index >= 8) return;
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb, index, length] { cb->threadgroupLengths[index] = length; });
    cb->threadgroupLengths[index] = length;
}

int arcturus_engine_cb_append(arcturus_engine_cb* cb, arcturus_engine_cb* other) {
    syncAll(cb);
    if (!cb->cb->append(*other->cb)) {
        failed(cb->cb->error().empty() ? cb->cb->lastSkipped() : cb->cb->error());
        return -1;
    }
    return 0;
}

void arcturus_engine_cb_set_indirect(arcturus_engine_cb* cb, arcturus_engine_buffer* args, uint64_t offset) {
    if (deferring(cb)) {
        std::shared_ptr<Buffer> b = args != nullptr ? args->buffer : nullptr;
        return cb->deferrer->post(cb->pending, [cb, b, offset] { cb->indirect = b; cb->indirectOffset = offset; });
    }
    cb->indirect = args != nullptr ? args->buffer : nullptr;
    cb->indirectOffset = offset;
}

int arcturus_engine_cb_dispatch(arcturus_engine_cb* cb, arcturus_engine_kernel* k, const unsigned groups[3], const unsigned threads[3],
                             arcturus_engine_buffer* const* buffers, const uint64_t* offsets, unsigned count) {
    return arcturus_engine_cb_dispatch2(cb, k, groups, threads, buffers, offsets, count, nullptr, 0, nullptr, 0);
}

// --- the render path: a program of two stages, and one draw of it -------------------------------------------------------

static arcturus_engine_program* programOf(std::shared_ptr<CompiledStage> vs, std::shared_ptr<CompiledStage> fs, unsigned colorPixelFormat) {
    std::string why;
    std::unique_ptr<CompiledProgram> p = linkProgram(std::move(vs), std::move(fs), PixelFormat(colorPixelFormat), &why);
    if (p == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* r = new arcturus_engine_program;
    r->program = std::move(p);
    r->color = colorPixelFormat;
    return r;
}

arcturus_engine_program* arcturus_engine_archive_program(arcturus_engine_archive* a, arcturus_engine_archive_mode mode,
        arcturus_engine_binary_function v, arcturus_engine_binary_function f, unsigned format, unsigned samples) {
#ifdef ARCTURUS_ENGINE_MESA
    if (!a || !archiveFunctionValid(v) || ((f.size || f.bytes || f.count) && !archiveFunctionValid(f)) ||
        (samples != 1 && samples != 2 && samples != 4)) {
        failed("invalid archived render descriptor");
        return nullptr;
    }
    if (!f.size) f = {kernels::null_fs_bc, sizeof kernels::null_fs_bc, nullptr, 0};
    const auto key = BinaryArchive::renderKey(v.bytes, v.size, constantsOf(v.constants, v.count),
                                              f.bytes, f.size, constantsOf(f.constants, f.count), format, samples);
    std::unique_ptr<CompiledStage> vs, fs;
    if (a->stages(key, vs, fs)) {
        auto* p = programOf(std::move(vs), std::move(fs), format);
        if (p) p->program->program.samples = samples;
        return p;
    }
    if (mode == ARCTURUS_ARCHIVE_ADD) {
        auto* p = arcturus_engine_program_new_bitcode_samples(v.bytes, v.size, v.constants, v.count,
            f.bytes, f.size, f.constants, f.count, nullptr, 0, format, samples);
        if (!p || a->add(key, nullptr, p->program.get())) return p;
        arcturus_engine_program_free(p);
        failed("could not add both render stages to archive");
        return nullptr;
    }
#else
    (void)a; (void)mode; (void)v; (void)f; (void)format; (void)samples;
#endif
    failed("render binary archive miss");
    return nullptr;
}

arcturus_engine_program* arcturus_engine_program_new_bitcode(const void* vsBitcode, size_t vsSize, const void* fsBitcode, size_t fsSize, unsigned colorPixelFormat) {
    return arcturus_engine_program_new_bitcode_constants(vsBitcode, vsSize, nullptr, 0, fsBitcode, fsSize, nullptr, 0, colorPixelFormat);
}

namespace {
arcturus_engine_program* newProgram(const void* vsBitcode, size_t vsSize, const arcturus_engine_constant* vsConstants, unsigned vsCount,
                                 const void* fsBitcode, size_t fsSize, const arcturus_engine_constant* fsConstants, unsigned fsCount,
                                 unsigned colorPixelFormat, unsigned samples);
}  // namespace

arcturus_engine_program* arcturus_engine_program_new_bitcode_linked(const void* vsBitcode, size_t vsSize, const arcturus_engine_constant* vsConstants, unsigned vsCount,
                                                              const void* fsBitcode, size_t fsSize, const arcturus_engine_constant* fsConstants, unsigned fsCount,
                                                              const arcturus_engine_linked* linked, unsigned count, unsigned colorPixelFormat) {
    std::vector<LinkedFunction> functions;
    for (unsigned i = 0; i < count; i++) {
        if (linked[i].name == nullptr || linked[i].bitcode == nullptr) continue;
        const uint8_t* b = static_cast<const uint8_t*>(linked[i].bitcode);
        functions.push_back(LinkedFunction{linked[i].name, std::vector<uint8_t>(b, b + linked[i].size)});
    }
    LinkedScope scope(std::move(functions));
    return arcturus_engine_program_new_bitcode_samples(vsBitcode, vsSize, vsConstants, vsCount, fsBitcode, fsSize, fsConstants, fsCount, nullptr, 0,
                                                    colorPixelFormat, 1);
}

arcturus_engine_program* arcturus_engine_program_new_bitcode_samples(const void* vsBitcode, size_t vsSize, const arcturus_engine_constant* vsConstants, unsigned vsCount,
                                                               const void* fsBitcode, size_t fsSize, const arcturus_engine_constant* fsConstants, unsigned fsCount,
                                                               const arcturus_engine_linked* linked, unsigned count, unsigned colorPixelFormat,
                                                               unsigned samples) {
    if (samples != 1 && samples != 2 && samples != 4) {
        failed("rasterSampleCount " + std::to_string(samples) + ": 1, 2 or 4 are served");
        return nullptr;
    }
    std::vector<LinkedFunction> functions;
    for (unsigned i = 0; i < count; i++) {
        if (linked == nullptr || linked[i].name == nullptr || linked[i].bitcode == nullptr) continue;
        const uint8_t* b = static_cast<const uint8_t*>(linked[i].bitcode);
        functions.push_back(LinkedFunction{linked[i].name, std::vector<uint8_t>(b, b + linked[i].size)});
    }
    // (an empty scope where there are none: a call of the other entry points inside one keeps that one's)
    std::optional<LinkedScope> scope;
    if (!functions.empty()) scope.emplace(std::move(functions));
    arcturus_engine_program* p = newProgram(vsBitcode, vsSize, vsConstants, vsCount, fsBitcode, fsSize, fsConstants, fsCount, colorPixelFormat, samples);
    if (p != nullptr) p->program->program.samples = samples;
    return p;
}

arcturus_engine_program* arcturus_engine_program_new_bitcode_constants(const void* vsBitcode, size_t vsSize, const arcturus_engine_constant* vsConstants, unsigned vsCount,
                                                                 const void* fsBitcode, size_t fsSize, const arcturus_engine_constant* fsConstants, unsigned fsCount,
                                                                 unsigned colorPixelFormat) {
    return newProgram(vsBitcode, vsSize, vsConstants, vsCount, fsBitcode, fsSize, fsConstants, fsCount, colorPixelFormat, 1);
}

namespace {
// the two stages compiled and linked; SAMPLES the targets' count a fragment function that reads them is compiled for
static arcturus_engine_program* compileProgram(const void* vsBitcode, size_t vsSize, const arcturus_engine_constant* vsConstants, unsigned vsCount,
                                              const void* fsBitcode, size_t fsSize, const arcturus_engine_constant* fsConstants, unsigned fsCount,
                                              unsigned colorPixelFormat, unsigned samples, std::vector<LinkedFunction>* vsLinks,
                                              std::vector<LinkedFunction>* fsLinks) {
    std::string why;
    auto stage = [&](const void* bitcode, size_t size, const arcturus_engine_constant* constants, unsigned count,
                     std::vector<LinkedFunction>* links, unsigned iboBase, unsigned fbSamples) {
        // Legacy calls inherit the caller's LinkedScope. A scoped call installs even an empty list for just this compile.
        std::optional<LinkedScope> scope;
        if (links) scope.emplace(std::move(*links));
        return compileStage(bitcode, size, &why, constantsOf(constants, count), iboBase, nullptr, fbSamples);
    };
    std::unique_ptr<CompiledStage> vs = stage(vsBitcode, vsSize, vsConstants, vsCount, vsLinks, 0, 1);
    if (vs == nullptr) {
        failed(why);
        return nullptr;
    }
    // no fragment bitcode: a pipeline with no fragment function (a depth-only one), which runs null_fs -- a fragment
    // function of our own that writes nothing (tools/kernels/null_fs.ll), compiled as any other so that it links
    if (fsBitcode == nullptr || fsSize == 0) {
        fsBitcode = kernels::null_fs_bc;
        fsSize = sizeof kernels::null_fs_bc;
        fsConstants = nullptr;
        fsCount = 0;
    }
    const bool plainFragment = (!fsLinks || fsLinks->empty()) && !LinkedScope::active();
    // the FS's device buffers past the VS's in the one IBO table the two share
    std::unique_ptr<CompiledStage> fs = stage(fsBitcode, fsSize, fsConstants, fsCount, fsLinks, vs->stage.k.numSsbos, samples);
    if (fs == nullptr) {
        failed(why);
        return nullptr;
    }
    auto* p = programOf(std::move(vs), std::move(fs), colorPixelFormat);
    // Only slot zero's format is known here. A fragment with other
    // outputs may later be bound to an XR target at any of those slots.
    if (p && plainFragment && xrPerWrite.load() &&
        ((colorPixelFormat >= 552 && colorPixelFormat <= 555) || p->program->program.fs.numColorOutputs > 1))
        p->xr = std::make_shared<XrVariant<CompiledProgram>>(fsBitcode, fsSize, constantsOf(fsConstants, fsCount));
    return p;
}

arcturus_engine_program* newProgram(const void* vsBitcode, size_t vsSize, const arcturus_engine_constant* vsConstants, unsigned vsCount,
                                 const void* fsBitcode, size_t fsSize, const arcturus_engine_constant* fsConstants, unsigned fsCount,
                                 unsigned colorPixelFormat, unsigned samples) {
    return compileProgram(vsBitcode, vsSize, vsConstants, vsCount, fsBitcode, fsSize, fsConstants, fsCount, colorPixelFormat, samples, nullptr, nullptr);
}

static bool scopedConstantsValid(const arcturus_engine_constant* constants, unsigned count) {
    return count <= 64 && (count == 0 || constants != nullptr);
}

static bool scopedLinksOf(const char* stage, const arcturus_engine_linked_scoped* links, unsigned count, std::vector<LinkedFunction>& out) {
    if (count && !links) {
        failed(std::string(stage) + " linked functions are missing");
        return false;
    }
    for (unsigned i = 0; i < count; i++) {
        const auto& f = links[i].function;
        if (!f.name || !*f.name || !f.bitcode || !f.size || f.size > PTRDIFF_MAX || !scopedConstantsValid(links[i].constants, links[i].count)) {
            failed(std::string(stage) + " linked function has invalid name, bitcode or constants");
            return false;
        }
        for (const auto& other : out) {
            if (other.name == f.name) {
                failed(std::string(stage) + " duplicate linked function name");
                return false;
            }
        }
        const auto* bytes = static_cast<const uint8_t*>(f.bitcode);
        out.push_back(LinkedFunction{f.name, std::vector<uint8_t>(bytes, bytes + f.size), constantsOf(links[i].constants, links[i].count), true});
    }
    return true;
}
}  // namespace

arcturus_engine_program* arcturus_engine_program_new_bitcode_scoped(const void* vsBitcode, size_t vsSize,
        const arcturus_engine_constant* vsConstants, unsigned vsCount, const void* fsBitcode, size_t fsSize,
        const arcturus_engine_constant* fsConstants, unsigned fsCount, const arcturus_engine_linked_scoped* vsLinks,
        unsigned vsLinkCount, const arcturus_engine_linked_scoped* fsLinks, unsigned fsLinkCount, unsigned colorPixelFormat, unsigned samples) {
    if (samples != 1 && samples != 2 && samples != 4) {
        failed("rasterSampleCount " + std::to_string(samples) + ": 1, 2 or 4 are served");
        return nullptr;
    }
    if (!vsBitcode || !vsSize || vsSize > PTRDIFF_MAX || fsSize > PTRDIFF_MAX || (fsBitcode == nullptr) != (fsSize == 0) ||
        (!fsBitcode && (fsCount || fsLinkCount))) {
        failed("the render pipeline needs vertex bitcode and a fragment function for any fragment inputs");
        return nullptr;
    }
    if (!scopedConstantsValid(vsConstants, vsCount) || !scopedConstantsValid(fsConstants, fsCount)) {
        failed("invalid entry function constants (up to 64 per function)");
        return nullptr;
    }
    if (vsLinkCount > 16 || fsLinkCount > 16 - vsLinkCount) {
        failed("a render pipeline supports up to 16 linked functions across both stages");
        return nullptr;
    }
    std::vector<LinkedFunction> vertex, fragment;
    if (!scopedLinksOf("vertex", vsLinks, vsLinkCount, vertex) || !scopedLinksOf("fragment", fsLinks, fsLinkCount, fragment)) return nullptr;
    arcturus_engine_program* p = compileProgram(vsBitcode, vsSize, vsConstants, vsCount, fsBitcode, fsSize, fsConstants, fsCount,
                                                colorPixelFormat, samples, &vertex, &fragment);
    if (p != nullptr) p->program->program.samples = samples;
    return p;
}

// The VS and HS share the IBO table. A patch index buffer adds a slot to
// both, and changes the base of the fragment buffers. Compile both variants
// when the pipeline is created, never while recording a draw.
arcturus_engine_program* arcturus_engine_program_new_patches(const void* vsBitcode, size_t vsSize,
        const arcturus_engine_constant* vsConstants, unsigned vsCount, const void* fsBitcode, size_t fsSize,
        const arcturus_engine_constant* fsConstants, unsigned fsCount, const arcturus_engine_patch_pipeline* layout,
        unsigned colorPixelFormat, unsigned samples) {
    if (!layout || !vsBitcode || !vsSize || vsSize > PTRDIFF_MAX || fsSize > PTRDIFF_MAX ||
        (fsBitcode == nullptr) != (fsSize == 0) || (!fsBitcode && fsCount) ||
        !scopedConstantsValid(vsConstants, vsCount) || !scopedConstantsValid(fsConstants, fsCount)) {
        failed("missing patch descriptor, invalid domain or fragment bitcode or constants");
        return nullptr;
    }
    const auto& l = *layout;
    if ((samples != 1 && samples != 2 && samples != 4) || (l.patch_type != 1 && l.patch_type != 2) || !l.points || l.points > 32 ||
        l.attributes > kMaxVertexAttributes || l.vertex_buffer >= kMaxVertexBuffers ||
        (!l.attributes && (l.vertex_stride || l.index_bytes)) ||
        (l.index_bytes && l.index_bytes != 2 && l.index_bytes != 4) || l.factor_step > 3 || l.scale_enabled > 1 ||
        !l.maximum || l.maximum > 16 || l.partition > 3 || l.winding > 1) {
        failed("unsupported Apple3 patch layout, tessellation factors or sample count");
        return nullptr;
    }
    if (!fsBitcode) {
        fsBitcode = kernels::null_fs_bc;
        fsSize = sizeof kernels::null_fs_bc;
    }
    auto result = std::make_unique<arcturus_engine_program>();
    result->color = colorPixelFormat;
    result->patches = std::make_shared<arcturus_engine_program::Patches>();
    result->patches->layout = l;
    auto& inputs = result->patches->inputs;
    KernelStageInput domainInputs;
    uint32_t locations = 0;
    bool control = false;
    for (unsigned i = 0; i < l.attributes; ++i) {
        const auto a = l.vertex_stride ? arcturus_engine_patch_attribute{l.vertex_buffer, l.vertex_stride, 16 * i, i, 31, 0} : l.inputs[i];
        const unsigned loc = a.format ? a.location : i;
        const unsigned fmt = a.format ? a.format : 31;
        if (loc >= kMaxVertexAttributes || (locations & (1u << loc)) || fmt < 28 || fmt > 31 || a.per_patch > 1) {
            failed("missing or duplicate patch attribute location, invalid format or step");
            return nullptr;
        }
        locations |= 1u << loc;
        const unsigned components = fmt - 27;
        const unsigned bytes = components * 4;
        if (a.buffer >= kMaxVertexBuffers || a.stride < bytes || a.offset > a.stride - bytes || ((a.offset | a.stride) & 3)) {
            failed("a patch attribute needs aligned floats inside its record");
            return nullptr;
        }
        unsigned slot = 0;
        while (slot < inputs.count && inputs.streams[slot].buffer != a.buffer) ++slot;
        auto& stream = inputs.streams[slot];
        if (slot == inputs.count) {
            stream = {a.buffer, a.stride, 0, bool(a.per_patch)};
            ++inputs.count;
            domainInputs.layouts.push_back({a.buffer, a.stride, a.per_patch ? 3u : 4u, 1});
        } else if (stream.stride != a.stride || stream.perPatch != bool(a.per_patch)) {
            failed("patch attributes in the same buffer need the same stride and step");
            return nullptr;
        }
        control |= !stream.perPatch;
        stream.bytes = std::max(stream.bytes, a.offset + bytes);
        inputs.attributes[i] = {slot, a.offset, components};
        domainInputs.attributes.push_back({loc, fmt, a.offset, a.buffer});
    }
    if (!control && l.index_bytes) {
        failed("control point indices without a control point stream");
        return nullptr;
    }
    std::string why;
    for (bool remap : {false, true}) {
        auto stages = std::make_shared<PatchProgram>();
        stages->quad = l.patch_type == 2;
        stages->points = l.points;
        stages->attributes = l.attributes;
        stages->partition = l.partition;
        stages->winding = l.winding;
        stages->vertex = compilePatchVertex(stages->quad, remap, l.index_bytes, l.points, l.attributes, &why, &inputs);
        if (!stages->vertex) { failed(why); return nullptr; }
        stages->hull = compilePatchHull(stages->quad, remap, l.partition == 0, l.points, std::max(1u, l.attributes), &why);
        if (!stages->hull) { failed(why); return nullptr; }
        const unsigned prefix = 2 + remap + inputs.count + (l.index_bytes != 0);
        {
            // Only the uncached domain stage needs the descriptor to map
            // Metal locations to the generated VS and HS's dense slots.
            StageInScope scope(&domainInputs);
            stages->domain = compilePatchDomain(vsBitcode, vsSize, *stages->hull, &why, constantsOf(vsConstants, vsCount), prefix);
        }
        if (!stages->domain) { failed(why); return nullptr; }
        const CompiledStage& domain = *stages->domain->stage;
        const Kernel& dk = domain.stage.k;
        if ((!l.attributes && stages->domain->inputMapWords) || dk.numIbos > dk.numSsbos || dk.numSsbos > kMaxVertexBuffers ||
            dk.pvtmemSize || dk.driverParamsOffsetVec4 >= 0 || domain.writesMemory) {
            failed("unsupported patch control inputs, domain storage, driver parameters or writes");
            return nullptr;
        }
        for (const auto& r : domain.resources) {
            if (r.argbufSet != ~0u || r.kind == Resource::kImage || r.kind == Resource::kThreadgroupBuffer) {
                failed("a patch domain accepts direct read-only resources");
                return nullptr;
            }
        }

        // The primitive assembly sees the generated VS, but the linker
        // must match the domain's outputs to the FS by their Metal names.
        auto vs = std::make_shared<CompiledStage>();
        vs->name = domain.name;
        vs->resources = domain.resources;
        vs->inlineSamplers = domain.inlineSamplers;
        vs->varyingNames = domain.varyingNames;
        vs->varyingSpans = domain.varyingSpans;
        vs->stage = domain.stage;
        vs->stage.kind = kStageVertex;
        vs->stage.k = stages->vertex->kernel;
        // The HS reads the leading descriptors even for a procedural
        // patch whose VS uses no buffers. Reserve them before relocating
        // the FS and expose them to the draw's common IBO table.
        vs->stage.k.numSsbos = prefix;
        vs->stage.numInputs = vs->stage.numAttributes = 0;
        vs->stage.vertexIdRegid = stages->vertex->vertexRegid;
        vs->stage.instanceIdRegid = a6xx::kRegidNone;
        vs->writesMemory = false;
        auto fs = compileStage(fsBitcode, fsSize, &why, constantsOf(fsConstants, fsCount),
                               std::max(prefix, dk.numSsbos), nullptr, samples);
        if (!fs) { failed(why); return nullptr; }
        if (vs->stage.k.constlen + stages->hull->kernel.constlen + dk.constlen + fs->stage.k.constlen > 512 ||
            fs->stage.k.numSsbos > kMaxVertexBuffers) {
            failed("patch stages exceed the A650 constant or device buffer table limit");
            return nullptr;
        }
        auto linked = linkProgram(std::move(vs), std::move(fs), PixelFormat(colorPixelFormat), &why);
        if (!linked) { failed(why); return nullptr; }
        linked->patch = std::move(stages);
        linked->program.patch = linked->patch.get();
        linked->program.samples = samples;
        (remap ? result->patches->remapped : result->program) = std::move(linked);
    }
    return result.release();
}

arcturus_engine_program* arcturus_engine_program_specialize(arcturus_engine_program* base, const void* fsBitcode, size_t fsSize, const arcturus_engine_constant* fsConstants,
                                                     unsigned fsCount, unsigned binding, const void* bytes, size_t length) {
    return arcturus_engine_program_specialize_part(base, fsBitcode, fsSize, fsConstants, fsCount, binding, bytes, nullptr, length);
}

int arcturus_engine_function_control_bytes(const void* fsBitcode, size_t fsSize, const arcturus_engine_constant* fsConstants, unsigned fsCount,
                                        unsigned binding, size_t length, uint8_t* mask) {
    if (fsBitcode == nullptr || fsSize == 0 || mask == nullptr) {
        failed("the control bytes need the function's bitcode and room for the mask");
        return -1;
    }
    std::string why;
    std::vector<uint8_t> m;
    if (!knownBufferControlBytes(fsBitcode, fsSize, constantsOf(fsConstants, fsCount), binding, length, &m, &why) || m.size() != length) {
        failed(why.empty() ? std::string("no control bytes") : why);
        return -1;
    }
    memcpy(mask, m.data(), length);
    return 0;
}

namespace {
// Keep the original pipeline for reflection and any incompatible pass.
// A cache-only request may defer the pair to the normal background compiler.
bool prepareFetch(arcturus_engine_program* p, const void* bits, size_t size, const arcturus_engine_constant* fc,
                  unsigned count, const KnownBuffer* known, bool cachedOnly) {
    const auto& was = p->program->program;
    if (!fetch_policy::eligible(was, PixelFormat(p->color), arcturus_engine_program_color_reads(p))) return true;
    std::string why;
    auto constants = constantsOf(fc, count);
    auto fs = cachedOnly ? compileStageCached(bits, size, constants, was.fsIboBase, known, 1, p->color)
                         : compileStage(bits, size, &why, constants, was.fsIboBase, known, 1, p->color);
    if (!fs) return !cachedOnly;
    const unsigned kind = fs->fetchRewrite;
    if ((kind != 1 && kind != 2) || fs->fetchFormat != p->color || fs->stage.fbRead || fs->writesMemory ||
        fs->stage.numColorOutputs != 1) return true;
    for (unsigned j = 0; j < fs->stage.k.numTextureSlots; j++)
        if (fs->stage.k.textures[j].fbTarget) return true;
    auto alt = linkProgram(p->program->vs, std::move(fs), PixelFormat(p->color), &why);
    if (alt) {
        alt->program.vertexDescriptor = was.vertexDescriptor;
        alt->program.samples = 1;
        alt->program.blend = fetch_policy::blend(kind);
        alt->program.fetchRewrite = kind;
        p->fetchAlt = std::move(alt);
    }
    return true;
}

arcturus_engine_program* specializeOf(arcturus_engine_program* base, const void* fsBitcode, size_t fsSize, const arcturus_engine_constant* fsConstants,
                                   unsigned fsCount, unsigned binding, const void* bytes, const uint8_t* fold, size_t length, bool cachedOnly) {
    if (base && base->patches) {
        failed("a patch program requires both of its original fragment variants");
        return nullptr;
    }
    if (base == nullptr || fsBitcode == nullptr || fsSize == 0 || bytes == nullptr) {
        failed("a specialisation needs the program, its fragment function's bitcode and the buffer's bytes");
        return nullptr;
    }
    std::string why;
    KnownBuffer known;
    known.binding = binding;
    known.bytes.assign(static_cast<const uint8_t*>(bytes), static_cast<const uint8_t*>(bytes) + length);
    if (fold != nullptr) known.fold.assign(fold, fold + length);
    const Program& was = base->program->program;
    // (for the base's sample count: its fetches read the base's targets)
    std::unique_ptr<CompiledStage> fs = cachedOnly ? compileStageCached(fsBitcode, fsSize, constantsOf(fsConstants, fsCount), was.fsIboBase, &known, was.samples)
                                                   : compileStage(fsBitcode, fsSize, &why, constantsOf(fsConstants, fsCount), was.fsIboBase, &known, was.samples);
    if (fs == nullptr) {
        if (!cachedOnly) failed(why);
        return nullptr;
    }
    std::unique_ptr<CompiledProgram> p = linkProgram(base->program->vs, std::move(fs), PixelFormat(base->color), &why);
    if (p == nullptr) {
        failed(why);
        return nullptr;
    }
    // the pipeline's own state, which the base was given after it was linked
    p->program.vertexDescriptor = was.vertexDescriptor;
    p->program.blend = was.blend;
    for (uint32_t i = 0; i + 1 < kMaxColorOutputs; i++) p->program.moreBlend[i] = was.moreBlend[i];
    p->program.samples = was.samples;
    auto* r = new arcturus_engine_program;
    r->program = std::move(p);
    r->color = base->color;
    r->fetchPolicy = base->fetchPolicy;
    if (r->fetchPolicy && !prepareFetch(r, fsBitcode, fsSize, fsConstants, fsCount, &known, cachedOnly)) {
        delete r;
        return nullptr;
    }
    return r;
}
}  // namespace

void arcturus_engine_program_trial_fetch(arcturus_engine_program* p, const void* bits, size_t size,
                                          const arcturus_engine_constant* fc, unsigned count) {
    if (!p || !bits || !size || (count && !fc) || a6xx::kChipId != 0x06050002u) return;
    p->invalidateTrial();
    p->fetchPolicy = true;
    prepareFetch(p, bits, size, fc, count, nullptr, false);
}

arcturus_engine_program* arcturus_engine_program_specialize_part(arcturus_engine_program* base, const void* fsBitcode, size_t fsSize,
                                                          const arcturus_engine_constant* fsConstants, unsigned fsCount, unsigned binding,
                                                          const void* bytes, const uint8_t* fold, size_t length) {
    return specializeOf(base, fsBitcode, fsSize, fsConstants, fsCount, binding, bytes, fold, length, false);
}

arcturus_engine_program* arcturus_engine_program_specialize_cached(arcturus_engine_program* base, const void* fsBitcode, size_t fsSize,
                                                            const arcturus_engine_constant* fsConstants, unsigned fsCount, unsigned binding,
                                                            const void* bytes, const uint8_t* fold, size_t length) {
    return specializeOf(base, fsBitcode, fsSize, fsConstants, fsCount, binding, bytes, fold, length, true);
}

const char* arcturus_engine_compiler_build(void) { return compilerBuild(); }
unsigned arcturus_engine_cache_prune(void) { return stageCachePrune(); }
void arcturus_engine_cache_readonly(int enabled) { compilerCacheReadOnly(enabled != 0); }
unsigned arcturus_engine_cache_generation(void) { return stageCacheGen(); }

void arcturus_engine_compiler_gpu_icb(int enabled) { compilerSetGpuIcb(enabled != 0); }
void arcturus_engine_compiler_apple3(int enabled) { compilerSetApple3(enabled != 0); }
void arcturus_engine_compiler_isam_ssbo(int enabled) { compilerSetIsamSsbo(enabled != 0); }
int arcturus_engine_compiler_probe(unsigned mask, unsigned* ir3Flags) { return compilerProbe(mask, ir3Flags); }

void arcturus_engine_program_fragment_info(arcturus_engine_program* p, char* out, size_t size) {
    if (!out || !size) return;
    out[0] = 0;
    if (!p) return;
    const auto& fs = p->program->program.fs;
    const auto& k = fs.k;
    std::snprintf(out, size, "words=%u reg=%d half=%d merged=%u pvt=%u wave=%u const=%u early=%u coord=%x sample=%u kill=%u",
                  unsigned(k.numWords), int(k.maxReg), int(k.maxHalfReg), unsigned(k.mergedRegs), unsigned(k.pvtmemSize),
                  unsigned(k.pvtmemPerWave), unsigned(k.constlen), unsigned(k.earlyPreamble), unsigned(fs.fragcoordCompmask),
                  unsigned(fs.perSamp), unsigned(fs.hasKill));
}

unsigned arcturus_engine_program_stage_words(arcturus_engine_program* p, unsigned stage) {
    if (p == nullptr || stage > 1) return 0;
    return (stage == 0 ? p->program->program.vs : p->program->program.fs).k.numWords;
}

// FUNCTION of LIBRARY as WANT (a vertex or a fragment function): its bitcode, or nullptr with the reason left
static bool functionBitcode(arcturus_engine_library* l, const char* function, MetalFunction::Type want, const uint8_t** bytes, uint64_t* length) {
    const MetalFunction* f = l->lib.find(function != nullptr ? function : "");
    if (f == nullptr || !l->lib.bitcode(*f, bytes, length)) {
        failed(std::string("no function ") + (function ? function : "(null)") + " in the library's " + std::to_string(l->lib.functions().size()));
        return false;
    }
    if (f->type != want) {
        failed(std::string(function) + " is not a " + (want == MetalFunction::kVertex ? "vertex" : "fragment") + " function (TYPE " + std::to_string(f->type) + ")");
        return false;
    }
    return true;
}

arcturus_engine_program* arcturus_engine_program_new(arcturus_engine_library* vsLibrary, const char* vs, arcturus_engine_library* fsLibrary, const char* fs,
                                               unsigned colorPixelFormat) {
    const uint8_t* vsBytes = nullptr;
    const uint8_t* fsBytes = nullptr;
    uint64_t vsLength = 0, fsLength = 0;
    if (!functionBitcode(vsLibrary, vs, MetalFunction::kVertex, &vsBytes, &vsLength) || !functionBitcode(fsLibrary, fs, MetalFunction::kFragment, &fsBytes, &fsLength)) {
        return nullptr;
    }
    return arcturus_engine_program_new_bitcode(vsBytes, size_t(vsLength), fsBytes, size_t(fsLength), colorPixelFormat);
}

void arcturus_engine_program_free(arcturus_engine_program* p) { delete p; }
const char* arcturus_engine_program_name(arcturus_engine_program* p) { return p->program->name.c_str(); }

// STAGE 0 is the vertex stage, 1 the fragment stage; another number has no resources
static const CompiledStage* stageOf(arcturus_engine_program* p, unsigned stage) {
    return stage == 0 ? p->program->vs.get() : stage == 1 ? p->program->fs.get() : nullptr;
}

unsigned arcturus_engine_program_resource_count(arcturus_engine_program* p, unsigned stage) {
    const CompiledStage* s = stageOf(p, stage);
    return s != nullptr ? unsigned(s->resources.size()) : 0;
}

// The raw IBO can start at any dword. The shader may require more: Metal's built-in unpacked
// vector types have the alignment of 2 or 4 elements (3 aligns like 4). Only use exact declarations.
// Do not infer an alignment from the element count of an instruction, a struct, or a packed vector.
static unsigned deviceVectorAlignment(const std::string& type) {
    if (type == "float4" || type == "float3" || type == "uint4" || type == "uint3" || type == "int4" || type == "int3") return 16;
    if (type == "float2" || type == "uint2" || type == "int2" || type == "half4" || type == "half3" ||
        type == "ushort4" || type == "ushort3" || type == "short4" || type == "short3") return 8;
    return 1;
}

int arcturus_engine_program_check_offsets(arcturus_engine_program* p, unsigned stage, arcturus_engine_buffer* const* buffers,
                                          const uint64_t* offsets, unsigned count) {
    if (!offsets || !buffers) return 0;
    const CompiledStage* s = stageOf(p, stage);
    if (!s || !s->stage.k.numSsbos) return 0;
    for (const auto& r : s->resources) {
        if (r.kind != Resource::kDeviceBuffer || r.argbufSet != ~0u || r.index >= count || !buffers[r.index]) continue;
        const uint64_t offset = offsets[r.index];
        if ((offset & 15) == 0) continue;
        const unsigned alignment = deviceVectorAlignment(r.typeName);
        if (offset % alignment != 0) {
            failed(s->name + ": device " + r.typeName + " buffer " + std::to_string(r.index) + " offset " +
                   std::to_string(offset) + " requires " + std::to_string(alignment) + "-byte alignment");
            return -1;
        }
    }
    return 0;
}

int arcturus_engine_program_resource(arcturus_engine_program* p, unsigned stage, unsigned i, unsigned* kind, unsigned* index, unsigned* sizeBytes) {
    const CompiledStage* s = stageOf(p, stage);
    if (s == nullptr || i >= s->resources.size()) return -1;
    const Resource& r = s->resources[i];
    if (kind) *kind = unsigned(r.kind);
    if (index) *index = r.index;
    if (sizeBytes) *sizeBytes = r.sizeBytes;
    return 0;
}

int arcturus_engine_program_set_vertex_attribute(arcturus_engine_program* p, unsigned index, unsigned format, unsigned offset, unsigned bufferIndex) {
    if (index >= kMaxVertexAttributes) {
        failed("vertex attribute " + std::to_string(index) + ": MTLVertexDescriptor's attributes are 0 to 30");
        return -1;
    }
    VertexDescriptor& vd = p->program->program.vertexDescriptor;
    if (!vd.canFetch(index, VertexFormat(format))) {
        failed("vertex attribute " + std::to_string(index) + ": a 32-bit integer format cannot feed a floating-point input");
        return -1;
    }
    p->invalidateTrial();
    vd.attributes[index] = VertexAttribute{VertexFormat(format), offset, bufferIndex};
    return 0;
}

int arcturus_engine_program_set_vertex_layout(arcturus_engine_program* p, unsigned bufferIndex, unsigned stride, unsigned stepFunction, unsigned stepRate) {
    if (bufferIndex >= kMaxVertexBuffers) {
        failed("vertex layout " + std::to_string(bufferIndex) + ": MTLVertexDescriptor's layouts are 0 to 30");
        return -1;
    }
    p->invalidateTrial();
    p->program->program.vertexDescriptor.layouts[bufferIndex] = VertexLayout{stride, VertexStep(stepFunction), stepRate};
    return 0;
}

void arcturus_engine_program_set_blend(arcturus_engine_program* p, int enabled, unsigned rgbOp, unsigned alphaOp, unsigned srcRgb, unsigned dstRgb,
                                    unsigned srcAlpha, unsigned dstAlpha, unsigned writeMask) {
    arcturus_engine_program_set_blend_at(p, 0, enabled, rgbOp, alphaOp, srcRgb, dstRgb, srcAlpha, dstAlpha, writeMask);
}

int arcturus_engine_program_set_samples(arcturus_engine_program* p, unsigned samples) {
    if (p->patches && samples != p->program->program.samples) {
        failed("a patch pipeline must keep the sample count both fragment variants were compiled for");
        return -1;
    }
    if (samples != 1 && samples != 2 && samples != 4) {
        failed("rasterSampleCount " + std::to_string(samples) + ": 1, 2 or 4 are served");
        return -1;
    }
    p->invalidateTrial();
    p->program->program.samples = samples;
    return 0;
}

int arcturus_engine_program_set_blend_at(arcturus_engine_program* p, unsigned index, int enabled, unsigned rgbOp, unsigned alphaOp, unsigned srcRgb,
                                      unsigned dstRgb, unsigned srcAlpha, unsigned dstAlpha, unsigned writeMask) {
    if (index >= kMaxColorOutputs) {
        failed("blend of colour attachment " + std::to_string(index) + ": there are 8, 0 to 7");
        return -1;
    }
    const ColorBlend b{enabled != 0, rgbOp, alphaOp, srcRgb, dstRgb, srcAlpha, dstAlpha, writeMask};
    p->invalidateTrial();
    (index == 0 ? p->program->program.blend : p->program->program.moreBlend[index - 1]) = b;
    if (p->patches) {
        Program& other = p->patches->remapped->program;
        (index == 0 ? other.blend : other.moreBlend[index - 1]) = b;
    }
    return 0;
}

unsigned arcturus_engine_program_color_writes(arcturus_engine_program* p) {
    const Program& program = p->program->program;
    unsigned mask = 0;
    for (uint32_t i = 0; i < kMaxColorOutputs && i < program.fs.numColorOutputs; i++) {
        if (i == 1 && program.fs.dualSrcBlend) continue;   // (the blend's second source, not attachment 1)
        const ColorBlend& cb = i == 0 ? program.blend : program.moreBlend[i - 1];
        if (program.fs.colorRegid[i] != a6xx::kRegidNone && (cb.writeMask & 0xf) != 0) mask |= 1u << i;
    }
    return mask;
}

// The fragment stage's fbRead flag does not identify which colour(s) it reads. Match stageTextures:
// fbTarget is one-based in the internal sampling table, independent of the app's texture bindings.
static unsigned fetchSlots(const Stage& fs, unsigned output) {
    unsigned slots = 0;
    for (uint32_t i = 0; i < kMaxDrawTextureSlots && i < fs.k.numTextureSlots; i++) {
        const KernelTexture& t = fs.k.textures[i];
        if (t.kind == kTexSampled && t.fbTarget == output + 1) slots |= 1u << i;
    }
    return slots;
}

unsigned arcturus_engine_program_color_reads(arcturus_engine_program* p) {
    unsigned mask = 0;
    for (uint32_t i = 0; i < kMaxColorOutputs; i++) {
        if (fetchSlots(p->program->program.fs, i)) mask |= 1u << i;
    }
    return mask;
}

void arcturus_engine_texture_color_info(arcturus_engine_texture* t, char* out, size_t size) {
    const Texture& texture = *t->texture;
    const FormatInfo& f = texture.info();
    const uint32_t d = texture.sampledDescriptor().dword[0];
    // The *effective* selectors include constant alpha for an unorm mask, and any swizzle on the view.
    const auto channel = [d](unsigned shift) { return "rgba01??"[(d >> shift) & 7u]; };
    std::snprintf(out, size, "%ux%u/%u:%s/%c%c%c%c%s%s%s", texture.width(), texture.height(), unsigned(texture.format()), f.name,
                  channel(a6xx::A6XX_TEX_CONST_0_SWIZ_X__SHIFT), channel(a6xx::A6XX_TEX_CONST_0_SWIZ_Y__SHIFT),
                  channel(a6xx::A6XX_TEX_CONST_0_SWIZ_Z__SHIFT), channel(a6xx::A6XX_TEX_CONST_0_SWIZ_W__SHIFT),
                  d & a6xx::A6XX_TEX_CONST_0_SRGB ? "+srgb" : "", texture.compressed() ? "+ubwc" : "", texture.surface() ? "+surface" : "");
}

void arcturus_engine_program_color_info(arcturus_engine_program* p, unsigned output, char* out, size_t size) {
    if (output >= kMaxColorOutputs) {
        if (size) out[0] = 0;
        return;
    }
    const Program& program = p->program->program;
    const ColorBlend& blend = output ? program.moreBlend[output - 1] : program.blend;
    std::snprintf(out, size, "half=%u fb=%u mask=%x blend=%u rgb=%u:%u,%u a=%u:%u,%u fetch=%x", unsigned(program.fs.colorHalf[output]),
                  unsigned(program.fs.fbRead), blend.writeMask, unsigned(blend.enabled), blend.rgbOp, blend.srcRgb, blend.dstRgb,
                  blend.alphaOp, blend.srcAlpha, blend.dstAlpha, fetchSlots(program.fs, output));
}

// the C interface's pass as the core's: attachment 0, 1 to 7, the depth attachment and their actions
static RenderPass passOf(const struct arcturus_engine_render_pass* pass) {
    RenderPass rp;
    if (pass == nullptr) return rp;
    rp.color0 = pass->color0 != nullptr ? pass->color0->texture.get() : nullptr;
    rp.level = pass->color0_level;
    rp.slice = pass->color0_slice;
    rp.load = LoadAction(pass->load_action);
    rp.store = StoreAction(pass->store_action);
    for (int i = 0; i < 4; i++) rp.clearColor[i] = pass->clear_color[i];
    for (unsigned i = 0; i < kMaxColorOutputs - 1; i++) {
        const auto& m = pass->more[i];
        rp.more[i].texture = m.texture != nullptr ? m.texture->texture.get() : nullptr;
        rp.more[i].level = m.level;
        rp.more[i].slice = m.slice;
        rp.more[i].load = LoadAction(m.load_action);
        rp.more[i].store = StoreAction(m.store_action);
        for (int c = 0; c < 4; c++) rp.more[i].clearColor[c] = m.clear_color[c];
    }
    rp.depth = pass->depth != nullptr ? pass->depth->texture.get() : nullptr;
    rp.depthLevel = pass->depth_level;
    rp.depthSlice = pass->depth_slice;
    rp.depthLoad = LoadAction(pass->depth_load_action);
    rp.depthStore = StoreAction(pass->depth_store_action);
    rp.clearDepth = pass->clear_depth;
    if (pass->stencil != nullptr) {
        rp.standaloneStencil = pass->stencil->stencilBacking != nullptr;
        rp.stencil = rp.standaloneStencil ? pass->stencil->stencilBacking.get() : pass->stencil->texture.get();
        if (rp.standaloneStencil && rp.depth == nullptr) {
            // Bind the private depth plane only to locate the adjacent stencil plane.
            rp.depth = rp.stencil;
            rp.depthLoad = LoadAction::kDontCare;
            rp.depthStore = StoreAction::kDontCare;
        }
    }
    rp.stencilLoad = LoadAction(pass->stencil_load_action);
    rp.stencilStore = StoreAction(pass->stencil_store_action);
    rp.clearStencil = pass->clear_stencil;
    rp.resolve = pass->resolve[0] != nullptr ? pass->resolve[0]->texture.get() : nullptr;
    rp.resolveLevel = pass->resolve_level[0];
    for (unsigned i = 0; i < kMaxColorOutputs - 1; i++) {
        rp.more[i].resolve = pass->resolve[i + 1] != nullptr ? pass->resolve[i + 1]->texture.get() : nullptr;
        rp.more[i].resolveLevel = pass->resolve_level[i + 1];
    }
    return rp;
}

// the pass's texture objects, alive until the GPU is done with them, whatever the caller frees meanwhile
static void keepPassAlive(arcturus_engine_cb* cb, const struct arcturus_engine_render_pass* pass) {
    if (pass->color0 != nullptr) cb->cb->keepAlive(pass->color0->texture);
    for (const auto& m : pass->more) {
        if (m.texture != nullptr) cb->cb->keepAlive(m.texture->texture);
    }
    if (pass->depth != nullptr) cb->cb->keepAlive(pass->depth->texture);
    if (pass->stencil != nullptr && pass->stencil->stencilBacking) cb->cb->keepAlive(pass->stencil->stencilBacking);
    for (const arcturus_engine_texture* r : pass->resolve) {
        if (r != nullptr) cb->cb->keepAlive(r->texture);   // (the resolveTextures the pass writes as it ends)
    }
    if (pass->visibility != nullptr) cb->cb->keep(pass->visibility->buffer);   // the result words the draws write
}

int arcturus_engine_cb_draw(arcturus_engine_cb* cb, arcturus_engine_program* p, const struct arcturus_engine_render_pass* pass,
                         const struct arcturus_engine_viewport* viewport, const struct arcturus_engine_scissor* scissor, unsigned primitive,
                         unsigned vertexStart, unsigned vertexCount, unsigned instanceCount, arcturus_engine_buffer* const* vsBuffers,
                         const uint64_t* vsOffsets, unsigned vsCount, arcturus_engine_buffer* const* fsBuffers, const uint64_t* fsOffsets, unsigned fsCount) {
    return arcturus_engine_cb_draw2(cb, p, pass, viewport, scissor, primitive, vertexStart, vertexCount, instanceCount, vsBuffers, vsOffsets, vsCount, fsBuffers,
                                 fsOffsets, fsCount, nullptr, 0, nullptr, 0);
}

namespace {
// the draws of the C interface in one: INDEX_BUFFER non-NULL is an indexed draw
int drawCommon(arcturus_engine_cb* cb, arcturus_engine_program* p, const struct arcturus_engine_render_pass* pass, const struct arcturus_engine_viewport* viewport,
               const struct arcturus_engine_scissor* scissor, unsigned primitive, unsigned vertexStart, unsigned vertexCount, unsigned instanceCount,
               arcturus_engine_buffer* indexBuffer, unsigned indexType, uint64_t indexOffset, int baseVertex, unsigned baseInstance,
               arcturus_engine_buffer* const* vsBuffers, const uint64_t* vsOffsets, unsigned vsCount, arcturus_engine_buffer* const* fsBuffers,
               const uint64_t* fsOffsets, unsigned fsCount, arcturus_engine_texture* const* fsTextures, unsigned fsTextureCount,
               arcturus_engine_sampler* const* fsSamplers, unsigned fsSamplerCount, Buffer* patchScratch = nullptr,
               const Bindings* patchInputs = nullptr) {
    const RenderPass rp = passOf(pass);
    const auto& effective = p->fetchAlt && fetch_policy::matches(rp, PixelFormat(p->color)) ? p->fetchAlt : p->program;
    // an indirect draw's words in place of the counts (arcturus_engine_cb_set_indirect): taken first, so that this draw
    // alone has them whether it is drawn or refused
    const uint64_t selection = cb->nextSelection;
    cb->nextSelection = 0;
    std::shared_ptr<Buffer> indirect = std::move(cb->indirect);
    cb->indirect = nullptr;
    if (bool(p->patches) != bool(patchScratch) || (patchScratch && (indirect || indexBuffer))) {
        failed("a patch pipeline needs a direct patch draw");
        cb->cb->refuse(lastError);
        return -1;
    }
    // the two [[buffer(n)]] tables by Metal's index (setVertexBuffer / setFragmentBuffer); render::encode reads what each
    // stage's pushed ranges name and refuses a range with nothing bound by name
    static thread_local Bindings vsb, fsb;
    static thread_local std::vector<std::shared_ptr<const void>> members;
    static thread_local std::string whyMembers;
    auto fillTable = [](Bindings& b, arcturus_engine_buffer* const* buffers, const uint64_t* offsets, unsigned count) {
        b.buffers.resize(count);
        for (unsigned i = 0; i < count; i++) {
            b.buffers[i] = (buffers != nullptr && buffers[i] != nullptr)
                               ? Binding{buffers[i]->buffer.get(), offsets != nullptr ? offsets[i] : 0}
                               : Binding{};
        }
        b.textures.clear();
        b.samplers.clear();
        b.threadgroupBases.clear();
        b.sharedBytes = 0;
        b.threadgroupBasesUbo = 0xffffffffu;
    };
    fillTable(vsb, vsBuffers, vsOffsets, vsCount);
    // the vertex stage's textures and samplers, as arcturus_engine_cb_set_vertex_textures left them, and its own constexpr
    // samplers past them, as the fragment stage's below
    for (const auto& t : cb->vsTextures) vsb.textures.push_back(t.get());
    for (const auto& m : cb->vsSamplers) vsb.samplers.push_back(m ? &*m : nullptr);
    for (const auto& [index, sampler] : effective->vs->inlineSamplers) {
        if (vsb.samplers.size() <= index) vsb.samplers.resize(index + 1, nullptr);
        vsb.samplers[index] = &sampler;
    }
    fillTable(fsb, fsBuffers, fsOffsets, fsCount);
    // the fragment stage's [[texture(n)]] and [[sampler(n)]] by Metal's index (setFragmentTexture / setFragmentSamplerState)
    fsb.textures.resize(fsTextureCount, nullptr);
    for (unsigned i = 0; i < fsTextureCount; i++) {
        if (fsTextures != nullptr && fsTextures[i] != nullptr) fsb.textures[i] = fsTextures[i]->texture.get();
    }
    fsb.samplers.resize(fsSamplerCount, nullptr);
    for (unsigned i = 0; i < fsSamplerCount; i++) {
        if (fsSamplers != nullptr && fsSamplers[i] != nullptr) fsb.samplers[i] = &fsSamplers[i]->sampler;
    }
    // the fragment function's own constexpr samplers at the indices the front end gave them (past the API's)
    for (const auto& [index, sampler] : effective->fs->inlineSamplers) {
        if (fsb.samplers.size() <= index) fsb.samplers.resize(index + 1, nullptr);
        fsb.samplers[index] = &sampler;
    }
    // both stages' argument-buffer members, from what the sets hold, at the indices the front end gave them
    members.clear();
    whyMembers.clear();
    if (!bindArgumentBuffers(effective->vs->resources, &vsb, &members, &whyMembers) ||
        !bindArgumentBuffers(effective->fs->resources, &fsb, &members, &whyMembers)) {
        failed(whyMembers);
        cb->cb->refuse(whyMembers);
        return -1;
    }
    for (auto& m : members) cb->cb->keepAlive(std::move(m));
    // what MTLRenderCommandEncoder's default viewport covers: the first attachment the pass has, colour before depth
    // (a depth-only pass's is the depth texture)
    const Texture* target = rp.color0;
    uint32_t targetLevel = rp.level;
    for (unsigned i = 0; target == nullptr && i < kMaxColorOutputs - 1; i++) {
        target = rp.more[i].texture;
        targetLevel = rp.more[i].level;
    }
    if (target == nullptr) {
        target = rp.depth;
        targetLevel = rp.depthLevel;
    }
    Draw d;
    d.patchScratch = patchScratch;
    d.patchInputs = patchInputs;
    d.passSelection = selection;
    d.primitive = Primitive(primitive);
    d.vertexStart = vertexStart;
    d.vertexCount = vertexCount;
    d.instanceCount = instanceCount;
    d.indexBuffer = indexBuffer != nullptr ? indexBuffer->buffer.get() : nullptr;
    d.indexType = indexType;
    d.indexOffset = indexOffset;
    d.baseVertex = baseVertex;
    d.baseInstance = baseInstance;
    d.indirect = indirect.get();
    d.indirectOffset = cb->indirectOffset;
    // MTLRenderCommandEncoder's defaults: a viewport over the whole attachment with depth 0..1, no scissor (the whole attachment)
    if (viewport != nullptr) {
        d.viewport = Viewport{viewport->x, viewport->y, viewport->width, viewport->height, viewport->znear, viewport->zfar};
    } else {
        // (the level drawn into: a pass into mip level 1 of a 512 x 512 texture covers 256 x 256)
        d.viewport = Viewport{0, 0, target != nullptr ? double(target->level(targetLevel).width) : 1.0,
                              target != nullptr ? double(target->level(targetLevel).height) : 1.0, 0, 1};
    }
    if (scissor != nullptr) {
        d.scissor = Scissor{scissor->x, scissor->y, scissor->width, scissor->height};
    }
    if (pass != nullptr) {
        for (int i = 0; i < 4; i++) d.blendColor[i] = pass->blend_color[i];
        if (pass->depth_state_set && pass->depth != nullptr) d.depth = DepthState{pass->depth_compare, pass->depth_write != 0};
        d.cullMode = pass->cull_mode;
        d.winding = pass->winding;
        d.depthClipMode = pass->depth_clip_mode;
        d.allowSignedBase = pass->vertex.allow_signed_base != 0;
        static_assert(sizeof d.vertexStrides == sizeof pass->vertex.strides);
        std::memcpy(d.vertexStrides, pass->vertex.strides, sizeof d.vertexStrides);
        // PassCopy snapshots each extent together with the binding and offset.
        // Never transfer it to a rebinding performed by argument expansion.
        static_assert(sizeof d.vertexBytes == sizeof pass->vertex.vertexBytes);
        if (cb->cover) ++cb->coverDraws;
        if (cb->cover && !patchScratch && !indexBuffer && !indirect && vsBuffers) {
            // A set may occupy the same index as its own expanded member.
            // Even pointer+offset equality is not proof of a direct binding.
            uint32_t indirectSlots = 0;
            for (const auto& r : effective->vs->resources) {
                if (r.argbufSet == ~0u) continue;
                if (r.argbufSet < 31) indirectSlots |= 1u << r.argbufSet;
                if ((r.kind == Resource::kConstantBuffer || r.kind == Resource::kDeviceBuffer) && r.index < 31)
                    indirectSlots |= 1u << r.index;
            }
            bool tagged = false;
            for (unsigned i = 0; i < vsCount && i < 31 && i < vsb.buffers.size(); ++i) {
                const uint32_t bytes = pass->vertex.vertexBytes[i];
                if (!bytes || bytes > ARCTURUS_ENGINE_ARENA_BYTES || !vsBuffers[i] || (indirectSlots & (1u << i))) continue;
                const auto& b = vsb.buffers[i];
                if (!b.buffer || b.buffer != vsBuffers[i]->buffer.get() || b.offset != (vsOffsets ? vsOffsets[i] : 0) ||
                    b.buffer->gpuOnly() || b.buffer->bo().host() || !b.buffer->contents() ||
                    b.offset > b.buffer->length() || bytes > b.buffer->length() - b.offset) continue;
                d.vertexBytes[i] = bytes;
                cb->coverPeak = std::max(cb->coverPeak, bytes);
                tagged = true;
            }
            cb->coverTagged += tagged;
            cb->coverSlot0 += d.vertexBytes[0] != 0;
        }
        if (pass->stencil_state_set) {
            auto face = [](const arcturus_engine_render_pass::arcturus_engine_stencil_face& f) {
                return StencilFace{f.compare, f.stencil_fail, f.depth_fail, f.pass, f.read_mask, f.write_mask};
            };
            d.stencil.enabled = true;
            d.stencil.front = face(pass->stencil_front);
            d.stencil.back = face(pass->stencil_back);
            d.stencil.frontReference = pass->stencil_front_reference;
            d.stencil.backReference = pass->stencil_back_reference;
        }
        if (pass->visibility_mode != 0) {
            d.visibility = pass->visibility != nullptr ? pass->visibility->buffer.get() : nullptr;
            d.visibilityMode = pass->visibility_mode;
            d.visibilityOffset = pass->visibility_offset;
            d.visibilityReset = pass->visibility_reset != 0;
        }
    }
    const Program* selected = &effective->program;
#ifdef ARCTURUS_ENGINE_MESA
    if (xrPerWrite.load()) {
        // Render stages writing image bindings need a separate lowering.
        // Fail before drawing, not after a nonrepresentable value escapes.
        auto writesImage = [](const Bindings& b, const Kernel& k) {
            for (unsigned i = 0; i < b.textures.size() && i < kMaxTextureSlots; ++i)
                if (b.textures[i] && b.textures[i]->xrRounded() && k.textures[i].write) return true;
            return false;
        };
        if (writesImage(vsb, selected->vs.k) || writesImage(fsb, selected->fs.k))
            return refuseXr(cb, "XR image stores in a render stage");
        XrWrites writes;
        const unsigned outputs = arcturus_engine_program_color_writes(p);
        for (uint32_t i = 0; i < kMaxColorOutputs; ++i) {
            if ((outputs >> i) & 1u) noteXr(writes, i, i ? rp.more[i-1].texture : rp.color0);
        }
        if (writes.mask) {
            if (!p->xr || (rp.color0 && p->color != unsigned(rp.color0->format())) || selected->fs.dualSrcBlend || selected->patch)
                return refuseXr(cb, "XR writes require a matching single-source AIR render pipeline");
            writes.samples = selected->samples;
            writes.blend = selected->blend;
            for (uint32_t i = 1; i < kMaxColorOutputs; ++i) writes.more[i-1] = selected->moreBlend[i-1];
            for (uint32_t i = 0; i < kMaxColorOutputs; ++i) {
                const auto& m = writes.at(i);
                if (((writes.mask >> i) & 1u) && m.enabled &&
                    (m.srcRgb >= 11 || m.dstRgb >= 11 || m.srcAlpha >= 11 || m.dstAlpha >= 11)) {
                    for (unsigned c = 0; c < 4; ++c) writes.constant[c] = d.blendColor[c];
                }
            }
            auto& v = *p->xr;
            std::lock_guard<std::mutex> guard(v.mu);
            if (!v.matches(writes)) {
                std::string why;
                auto fs = compileXrFragment(v.bytes.data(), v.bytes.size(), v.constants, selected->fsIboBase, writes, &why);
                if (!fs) return refuseXr(cb, why);
                auto next = linkProgram(p->program->vs, std::move(fs), PixelFormat(p->color), &why);
                if (!next) return refuseXr(cb, why);
                next->program.samples = selected->samples;
                // Only the XR attachments blend in the shader. Keep the
                // other RB state, and every attachment's write mask.
                for (uint32_t i = 0; i < kMaxColorOutputs; ++i) {
                    ColorBlend& out = i ? next->program.moreBlend[i-1] : next->program.blend;
                    out = writes.at(i);
                    if ((writes.mask >> i) & 1u) out.enabled = false;
                }
                next->program.vertexDescriptor = selected->vertexDescriptor;
                v.target = std::move(next);
                v.key = writes;
            }
            selected = &v.target->program;
            cb->cb->keepAlive(v.target);
        }
    }
#endif
    if (!cb->cb->draw(*selected, rp, d, vsb, fsb, cb->drawOptions)) {
        failed(cb->cb->error().empty() ? cb->cb->lastSkipped() : cb->cb->error());
        return -1;
    }
    // the bound buffers live until the GPU has read them, whatever the caller frees meanwhile
    for (unsigned i = 0; i < vsCount; i++) if (vsBuffers != nullptr && vsBuffers[i] != nullptr) cb->cb->keep(vsBuffers[i]->buffer);
    for (unsigned i = 0; i < fsCount; i++) if (fsBuffers != nullptr && fsBuffers[i] != nullptr) cb->cb->keep(fsBuffers[i]->buffer);
    // the target's memory and object, and the program's words, live until the GPU is done, whatever the caller frees meanwhile
    if (target != nullptr) cb->cb->keep(target->buffer());
    keepPassAlive(cb, pass);
    cb->cb->keepAlive(effective);
    for (unsigned i = 0; i < fsTextureCount; i++) {
        if (fsTextures != nullptr && fsTextures[i] != nullptr) cb->cb->keepAlive(fsTextures[i]->texture);   // the draw keeps the memory already
    }
    for (const auto& t : cb->vsTextures) {
        if (t != nullptr) cb->cb->keepAlive(t);
    }
    if (indirect != nullptr) cb->cb->keep(indirect);   // the CP reads the draw's words out of it as it runs
    return 0;
}
}  // namespace

void arcturus_engine_cb_set_vertex_textures(arcturus_engine_cb* cb, arcturus_engine_texture* const* textures, unsigned textureCount,
                                         arcturus_engine_sampler* const* samplers, unsigned samplerCount) {
    if (!deferring(cb) && textureCount == 0 && samplerCount == 0 && cb->vsTextures.empty() && cb->vsSamplers.empty()) {
        return;
    }
    if (deferring(cb)) {
        auto t = std::make_shared<Handles<arcturus_engine_texture>>();
        auto m = std::make_shared<Handles<arcturus_engine_sampler>>();
        t->take(textures, textureCount);
        m->take(samplers, samplerCount);
        return cb->deferrer->post(cb->pending, [cb, t, m, textureCount, samplerCount] {
            arcturus_engine_cb_set_vertex_textures(cb, t->get(), textureCount, m->get(), samplerCount);
        });
    }
    cb->vsTextures.assign(textureCount, nullptr);
    for (unsigned i = 0; i < textureCount; i++) {
        if (textures != nullptr && textures[i] != nullptr) cb->vsTextures[i] = textures[i]->texture;
    }
    cb->vsSamplers.assign(samplerCount, std::nullopt);
    for (unsigned i = 0; i < samplerCount; i++) {
        if (samplers != nullptr && samplers[i] != nullptr) cb->vsSamplers[i] = samplers[i]->sampler;
    }
}

namespace {
// a draw's arguments as the C interface takes them, copied (deferred recording). A copy is used again by a later draw
// (Deferrer::takeCopy), so TAKE sets every member, whatever the draw before had, and CLEAR lets go of all that one held.
struct DrawCopy {
    // (the numbers of arcturus_engine_cb_draw3, or of arcturus_engine_cb_draw_indexed: INDEXED)
    bool indexed = false;
    unsigned primitive = 0, start = 0, count = 0, instances = 0, baseInstance = 0, indexType = 0;
    uint64_t indexOffset = 0;
    int baseVertex = 0;
    unsigned vsCount = 0, fsCount = 0, textureCount = 0, samplerCount = 0;
    arcturus_engine_program program;
    PassCopy pass;
    std::optional<arcturus_engine_viewport> viewport;
    std::optional<arcturus_engine_scissor> scissor;
    Handles<arcturus_engine_buffer> vs, fs;
    std::vector<uint64_t> vsOffsets, fsOffsets;
    const uint64_t *vsOffsetsGiven = nullptr, *fsOffsetsGiven = nullptr;
    Handles<arcturus_engine_texture> fsTextures;
    Handles<arcturus_engine_sampler> fsSamplers;
    arcturus_engine_buffer index;
    void take(arcturus_engine_program* p, const struct arcturus_engine_render_pass* rp, const struct arcturus_engine_viewport* v,
              const struct arcturus_engine_scissor* sc, arcturus_engine_buffer* const* vsb, const uint64_t* vso, unsigned vsn,
              arcturus_engine_buffer* const* fsb, const uint64_t* fso, unsigned fsn, arcturus_engine_texture* const* fst, unsigned fstn,
              arcturus_engine_sampler* const* fss, unsigned fssn) {
        vsCount = vsn, fsCount = fsn, textureCount = fstn, samplerCount = fssn;
        program = *p;
        pass.take(rp);
        viewport.reset();
        scissor.reset();
        if (v != nullptr) viewport = *v;
        if (sc != nullptr) scissor = *sc;
        vs.take(vsb, vsn);
        fs.take(fsb, fsn);
        copyInto(vsOffsets, vso, vsn);
        copyInto(fsOffsets, fso, fsn);
        vsOffsetsGiven = vso;
        fsOffsetsGiven = fso;
        fsTextures.take(fst, fstn);
        fsSamplers.take(fss, fssn);
    }
    void clear() {
        program = arcturus_engine_program{};
        pass.clear();
        vs.clear();
        fs.clear();
        fsTextures.clear();
        fsSamplers.clear();
        index.buffer.reset();
    }
    void encode(arcturus_engine_cb* cb);
    const arcturus_engine_viewport* vp() const { return viewport ? &*viewport : nullptr; }
    const arcturus_engine_scissor* sc() const { return scissor ? &*scissor : nullptr; }
    const uint64_t* vso() const { return ptrOf(vsOffsets, vsOffsetsGiven); }
    const uint64_t* fso() const { return ptrOf(fsOffsets, fsOffsetsGiven); }
};

void DrawCopy::encode(arcturus_engine_cb* cb) {
    refusedThere(cb, pass.get(),
                 indexed ? arcturus_engine_cb_draw_indexed(cb, &program, pass.get(), vp(), sc(), primitive, count, indexType, &index, indexOffset, instances,
                                                           baseVertex, baseInstance, vs.get(), vso(), vsCount, fs.get(), fso(), fsCount, fsTextures.get(),
                                                           textureCount, fsSamplers.get(), samplerCount)
                         : arcturus_engine_cb_draw3(cb, &program, pass.get(), vp(), sc(), primitive, start, count, instances, baseInstance, vs.get(), vso(),
                                                    vsCount, fs.get(), fso(), fsCount, fsTextures.get(), textureCount, fsSamplers.get(), samplerCount));
}

Deferrer::Job::Job(std::shared_ptr<std::atomic<int>> p, std::function<void()> g, arcturus_engine_cb* c, std::unique_ptr<DrawCopy> d)
    : pending(std::move(p)), f(std::move(g)), cb(c), draw(std::move(d)) {}
Deferrer::Job::Job(Job&&) = default;
Deferrer::Job::~Job() = default;

Deferrer::~Deferrer() {
    {
        std::lock_guard<std::mutex> g(m_);
        quit_ = true;
        queued_.store(true);
    }
    more_.notify_all();
    thread_.join();
}

std::unique_ptr<DrawCopy> Deferrer::takeCopy() {
    {
        std::lock_guard<std::mutex> g(m_);
        if (!spare_.empty()) {
            auto c = std::move(spare_.back());
            spare_.pop_back();
            return c;
        }
    }
    return std::make_unique<DrawCopy>();
}

void Deferrer::post(arcturus_engine_cb* cb, std::shared_ptr<std::atomic<int>> pending, std::unique_ptr<DrawCopy> draw) {
    put(Job{std::move(pending), {}, cb, std::move(draw)});
}

void Deferrer::work(Job& j) {
    if (j.draw == nullptr) return j.f();
    j.draw->encode(j.cb);
    j.draw->clear();   // (what the copy held is let go before the buffer's work counts as done)
}

void Deferrer::run() {
#ifdef __APPLE__
    // Match the compositor's UI QoS so deferred recording and GPU submission stay on performance cores during animation.
    // (one that hands in takes its caller's place instead: stand)
    if (!handsIn_) pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    pthread_setname_np("arcturus recorder");
#endif
    worker_ = true;
    std::unique_lock<std::mutex> g(m_);
    for (;;) {
        if (q_.empty() && !quit_ && handsIn_) {
            g.unlock();
            for (unsigned i = 0; i < kLooks && !queued_.load(std::memory_order_acquire); i++) rest();
            g.lock();
        }
        asleep_ = true;
        more_.wait(g, [this] { return quit_ || !q_.empty(); });
        asleep_ = false;
        if (q_.empty()) return;
#ifdef __APPLE__
        if (standing_) stand();
#endif
        Job j = std::move(q_.front());
        q_.pop_front();
        if (q_.empty() && !quit_) queued_.store(false, std::memory_order_relaxed);
        busy_ = true;
        g.unlock();
        unsigned cpu = 0;
#if defined(__APPLE__) && defined(__aarch64__)
        uint64_t tpidr;
        __asm__ volatile("mrs %0, TPIDR_EL0" : "=r"(tpidr));   // (the processor's number: set_thread_registers, cswitch.s)
        cpu = unsigned(tpidr & 7);
#endif
        work(j);
        g.lock();
        account_.on[cpu]++;
        if (j.draw != nullptr && spare_.size() < kSpare) spare_.push_back(std::move(j.draw));
        j.pending->fetch_sub(1);
        busy_ = false;
        done_.notify_all();
    }
}

#ifdef __APPLE__
// (under M_, on the recorder)
void Deferrer::stand() {
    standing_ = false;
    if (policy_ == SCHED_FIFO || policy_ == SCHED_RR) pthread_setschedparam(pthread_self(), policy_, &param_);
    else pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    sched_param now{};
    if (pthread_getschedparam(pthread_self(), &sched_[0], &now) == 0) sched_[1] = now.sched_priority;
}
#endif

bool Deferrer::line(char* out, size_t size) {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> g(m_);
    if (now - told_ < std::chrono::seconds(5) || account_.commits == 0) return false;
    told_ = now;
    const Account a = account_;
    account_ = Account{};
    snprintf(out, size, "recorder: commits=%u draws=%u behind=%u wait_us=%u/%u late=%u slow=%u woken=%u on=%u,%u,%u,%u,%u,%u,%u,%u sched=%d/%d!", a.commits,
             a.draws, a.behind / a.commits, unsigned(a.waitUs / a.commits), a.longestUs, a.late, a.slow, a.woken, a.on[0], a.on[1], a.on[2], a.on[3], a.on[4],
             a.on[5], a.on[6], a.on[7], sched_[0], sched_[1]);
    return true;
}
}  // namespace

int arcturus_engine_cb_draw_patches(arcturus_engine_cb* cb, arcturus_engine_program* p, const arcturus_engine_render_pass* pass,
                                    const arcturus_engine_viewport* viewport, const arcturus_engine_scissor* scissor,
                                    const arcturus_engine_patch_draw* draw, arcturus_engine_buffer* const* vsBuffers,
                                    const uint64_t* vsOffsets, unsigned vsCount, arcturus_engine_buffer* const* fsBuffers,
                                    const uint64_t* fsOffsets, unsigned fsCount, arcturus_engine_texture* const* fsTextures,
                                    unsigned fsTextureCount, arcturus_engine_sampler* const* fsSamplers, unsigned fsSamplerCount) {
    if (!cb || !cb->patchGpu || !p || !p->patches || !draw || !pass) {
        failed("patch draws require an Apple3 command queue, patch pipeline, draw and render pass");
        return -1;
    }
    if (!draw->count || !draw->instances) return 0;
    if (arcturus_engine_program_check_offsets(p, 0, vsBuffers, vsOffsets, vsCount) ||
        arcturus_engine_program_check_offsets(p, 1, fsBuffers, fsOffsets, fsCount)) return -1;
    for (const auto& r : p->program->vs->resources) {
        if (r.kind != Resource::kDeviceBuffer && r.kind != Resource::kConstantBuffer) continue;
        auto* b = vsBuffers && r.index < vsCount ? vsBuffers[r.index] : nullptr;
        const uint64_t offset = vsOffsets && b ? vsOffsets[r.index] : 0;
        if (!b || !b->buffer || (offset & 3) || offset >= b->buffer->length() || r.sizeBytes > b->buffer->length() - offset) {
            failed("missing, misaligned or short patch domain buffer " + std::to_string(r.index));
            return -1;
        }
    }
    if (deferring(cb)) {
        // The caller's draw and all three handles may be gone before
        // recording. Retain their buffers, never copy the streams.
        struct PatchCopy : DrawCopy {
            arcturus_engine_patch_draw draw;
            arcturus_engine_buffer factors, patches, control;
        };
        auto c = std::make_shared<PatchCopy>();
        c->take(p, pass, viewport, scissor, vsBuffers, vsOffsets, vsCount, fsBuffers, fsOffsets, fsCount, fsTextures,
                fsTextureCount, fsSamplers, fsSamplerCount);
        c->draw = *draw;
        auto retain = [](arcturus_engine_buffer*& src, arcturus_engine_buffer& copy) {
            if (src) { copy = *src; src = &copy; }
        };
        retain(c->draw.factors, c->factors);
        retain(c->draw.patch_indices, c->patches);
        retain(c->draw.control_indices, c->control);
        cb->deferrer->post(cb->pending, [=] {
            if (arcturus_engine_cb_draw_patches(cb, &c->program, c->pass.get(), c->vp(), c->sc(), &c->draw,
                    c->vs.get(), c->vso(), vsCount, c->fs.get(), c->fso(), fsCount, c->fsTextures.get(), fsTextureCount,
                    c->fsSamplers.get(), fsSamplerCount) != 0) cb->cb->refuse(lastError);
        });
        return 0;
    }

    const auto& l = p->patches->layout;
    if (draw->points != l.points || bool(draw->control_indices) != bool(l.index_bytes)) {
        failed("patch control point count or indexing differs from the pipeline");
        return -1;
    }
    auto range = [](const arcturus_engine_buffer* buffer, uint64_t offset) {
        return PatchRange{offset, buffer && buffer->buffer ? buffer->buffer->length() : 0};
    };
    PatchBatch batch{};
    batch.quad = l.patch_type == 2;
    batch.remap = draw->patch_indices != nullptr;
    batch.scaleEnabled = l.scale_enabled != 0;
    batch.points = l.points;
    batch.attributes = l.attributes;
    batch.indexBytes = l.index_bytes;
    batch.factorStep = l.factor_step;
    batch.maximum = l.maximum;
    batch.scale = draw->scale;
    batch.first = draw->first;
    batch.count = draw->count;
    batch.baseInstance = draw->base_instance;
    batch.instances = draw->instances;
    batch.instanceStride = draw->instance_stride;
    batch.factors = range(draw->factors, draw->factor_offset);
    batch.patchIndices = range(draw->patch_indices, draw->patch_offset);
    batch.controlIndices = range(draw->control_indices, draw->control_offset);
    // One control point index selects all attributes. Bound it in the
    // shader by the shortest stream, including the last attribute's end.
    const auto& inputs = p->patches->inputs;
    uint64_t limit = UINT64_MAX;
    for (unsigned i = 0; i < inputs.count; ++i) {
        const auto& input = inputs.streams[i];
        const unsigned slot = input.buffer;
        const auto r = vsBuffers && slot < vsCount ? range(vsBuffers[slot], vsOffsets ? vsOffsets[slot] : 0) : PatchRange{};
        if (pass->vertex.strides[slot] || (r.offset & 3) || r.offset > r.length || r.length - r.offset < input.bytes ||
            r.length - r.offset > UINT32_MAX) {
            failed("short, misaligned or variable-stride control point buffer " + std::to_string(slot));
            return -1;
        }
        const uint64_t points = 1 + (r.length - r.offset - input.bytes) / input.stride;
        if (input.perPatch) {
            if (!batch.patchLimit || points < batch.patchLimit) batch.patchLimit = uint32_t(points);
        } else if (points < limit) {
            limit = points;
            batch.vertices = r;
            batch.vertexStride = input.stride;
            batch.vertexSpan = input.bytes;
        }
    }
    batch.patchOnly = batch.patchLimit && limit == UINT64_MAX;
    PatchStreams streams{};
    if (!patchStreams(batch, 0, 16, streams)) {
        failed("invalid tessellation scale, factors, indices or control point range");
        return -1;
    }

    // An IBO starts and ends on a word. Align down before the first
    // halfword and let the VS add its byte offset. Padding at the end
    // is addressable only inside the backing allocation, never as an index.
    const uint64_t control = batch.controlIndices.offset & ~uint64_t(3);
    if (l.index_bytes == 2) {
        const uint64_t bytes = batch.controlIndices.length - control;
        const uint64_t size = draw->control_indices->buffer->bo().size();
        if (size < control || ((bytes + 3) & ~uint64_t(3)) > size - control) {
            failed("the last 16-bit patch index has no backing word");
            return -1;
        }
        streams.config[7] = uint32_t(batch.controlIndices.offset - control);
    }

    std::string why;
    if (!cb->patchMemory) cb->patchMemory = std::make_unique<arcturus_engine_cb::PatchMemory>();
    auto& memory = *cb->patchMemory;
    if (!memory.scratch) {
        auto scratch = newBuffer(*cb->patchGpu, PatchGeometry::bytes, &why);
        if (!scratch) { failed(why); return -1; }
        if (!scratch->gpuAddress() || (scratch->gpuAddress() & 4095)) {
            failed("tessellator scratch must be page aligned");
            return -1;
        }
        cb->cb->keep(scratch);
        memory.scratch = std::move(scratch);
    }
    if (!memory.parameters.buffer || memory.next + sizeof streams.config > memory.parameters.buffer->length()) {
        memory.parameters.buffer = newBuffer(*cb->patchGpu, 4096, &why);
        if (!memory.parameters.buffer) { failed(why); return -1; }
        memory.next = 0;
    }
    const uint64_t parameters = memory.next;
    std::memcpy(static_cast<uint8_t*>(memory.parameters.buffer->contents()) + parameters, streams.config, sizeof streams.config);
    memory.next += sizeof streams.config;

    // The VS and HS share the leading slots. The remapped variant adds
    // slot 2 and shifts both the control data and the FS table by one.
    arcturus_engine_program variant = *p;
    if (batch.remap) variant.program = p->patches->remapped;
    Bindings generated;
    auto bind = [&](arcturus_engine_buffer* buffer, uint64_t offset) {
        generated.buffers.push_back({buffer->buffer.get(), offset});
        cb->cb->keep(buffer->buffer);
    };
    bind(draw->factors, streams.factors);
    bind(&memory.parameters, parameters);
    if (batch.remap) bind(draw->patch_indices, streams.patchIndices);
    for (unsigned i = 0; i < inputs.count; ++i) {
        const unsigned slot = inputs.streams[i].buffer;
        bind(vsBuffers[slot], vsOffsets ? vsOffsets[slot] : 0);
    }
    if (l.index_bytes) bind(draw->control_indices, control);

    // The factor descriptor is rebased per instance, all other bindings
    // and the parameter block stay the same. Only the first draw spends
    // the encoder's clears and resets an active visibility result.
    auto rp = *pass;
    for (uint64_t i = 0; i < batch.instances; ++i) {
        if (i) {
            if (!patchStreams(batch, i, 16, streams)) {
                failed("invalid tessellation instance range");
                return -1;
            }
            generated.buffers[0].offset = streams.factors;
            rp.load_action = rp.depth_load_action = rp.stencil_load_action = 1;
            for (auto& target : rp.more) target.load_action = 1;
            rp.visibility_reset = 0;
        }
        if (drawCommon(cb, &variant, &rp, viewport, scissor, unsigned(Primitive::kTriangle), 0, streams.vertexCount, 1,
                       nullptr, 0, 0, 0, streams.instance, vsBuffers, vsOffsets, vsCount, fsBuffers, fsOffsets, fsCount,
                       fsTextures, fsTextureCount, fsSamplers, fsSamplerCount, memory.scratch.get(), &generated) != 0) return -1;
    }
    return 0;
}

int arcturus_engine_cb_draw2(arcturus_engine_cb* cb, arcturus_engine_program* p, const struct arcturus_engine_render_pass* pass,
                          const struct arcturus_engine_viewport* viewport, const struct arcturus_engine_scissor* scissor, unsigned primitive,
                          unsigned vertexStart, unsigned vertexCount, unsigned instanceCount, arcturus_engine_buffer* const* vsBuffers,
                          const uint64_t* vsOffsets, unsigned vsCount, arcturus_engine_buffer* const* fsBuffers, const uint64_t* fsOffsets, unsigned fsCount,
                          arcturus_engine_texture* const* fsTextures, unsigned fsTextureCount, arcturus_engine_sampler* const* fsSamplers,
                          unsigned fsSamplerCount) {
    if (deferring(cb) || cb->later != nullptr) {
        return arcturus_engine_cb_draw3(cb, p, pass, viewport, scissor, primitive, vertexStart, vertexCount, instanceCount, 0, vsBuffers, vsOffsets, vsCount,
                                        fsBuffers, fsOffsets, fsCount, fsTextures, fsTextureCount, fsSamplers, fsSamplerCount);
    }
    return drawCommon(cb, p, pass, viewport, scissor, primitive, vertexStart, vertexCount, instanceCount, nullptr, 0, 0, 0, 0, vsBuffers, vsOffsets, vsCount,
                      fsBuffers, fsOffsets, fsCount, fsTextures, fsTextureCount, fsSamplers, fsSamplerCount, nullptr);
}

int arcturus_engine_cb_draw3(arcturus_engine_cb* cb, arcturus_engine_program* p, const struct arcturus_engine_render_pass* pass,
                          const struct arcturus_engine_viewport* viewport, const struct arcturus_engine_scissor* scissor, unsigned primitive,
                          unsigned vertexStart, unsigned vertexCount, unsigned instanceCount, unsigned baseInstance, arcturus_engine_buffer* const* vsBuffers,
                          const uint64_t* vsOffsets, unsigned vsCount, arcturus_engine_buffer* const* fsBuffers, const uint64_t* fsOffsets, unsigned fsCount,
                          arcturus_engine_texture* const* fsTextures, unsigned fsTextureCount, arcturus_engine_sampler* const* fsSamplers,
                          unsigned fsSamplerCount) {
    longer(cb);
    if (deferring(cb)) {
        auto c = cb->deferrer->takeCopy();
        c->take(p, pass, viewport, scissor, vsBuffers, vsOffsets, vsCount, fsBuffers, fsOffsets, fsCount, fsTextures, fsTextureCount, fsSamplers, fsSamplerCount);
        c->indexed = false;
        c->primitive = primitive, c->start = vertexStart, c->count = vertexCount, c->instances = instanceCount, c->baseInstance = baseInstance;
        cb->deferrer->post(cb, cb->pending, std::move(c));
        return 0;
    }
    return drawCommon(cb, p, pass, viewport, scissor, primitive, vertexStart, vertexCount, instanceCount, nullptr, 0, 0, 0, baseInstance, vsBuffers, vsOffsets,
                      vsCount, fsBuffers, fsOffsets, fsCount, fsTextures, fsTextureCount, fsSamplers, fsSamplerCount, nullptr);
}

int arcturus_engine_cb_draw_indexed(arcturus_engine_cb* cb, arcturus_engine_program* p, const struct arcturus_engine_render_pass* pass,
                                 const struct arcturus_engine_viewport* viewport, const struct arcturus_engine_scissor* scissor, unsigned primitive,
                                 unsigned indexCount, unsigned indexType, arcturus_engine_buffer* indexBuffer, uint64_t indexOffset, unsigned instanceCount,
                                 int baseVertex, unsigned baseInstance, arcturus_engine_buffer* const* vsBuffers, const uint64_t* vsOffsets, unsigned vsCount,
                                 arcturus_engine_buffer* const* fsBuffers, const uint64_t* fsOffsets, unsigned fsCount, arcturus_engine_texture* const* fsTextures,
                                 unsigned fsTextureCount, arcturus_engine_sampler* const* fsSamplers, unsigned fsSamplerCount) {
    longer(cb);
    if (deferring(cb) && indexBuffer == nullptr) {
        // (refused on the recording thread, in its place among the jobs: here it would write the command buffer's error
        // while that thread records into the same buffer)
        cb->deferrer->post(cb->pending, [cb] { cb->nextSelection = 0; cb->cb->refuse("an indexed draw with no index buffer"); });
        failed("an indexed draw with no index buffer");
        return -1;
    }
    if (deferring(cb)) {
        auto c = cb->deferrer->takeCopy();
        c->take(p, pass, viewport, scissor, vsBuffers, vsOffsets, vsCount, fsBuffers, fsOffsets, fsCount, fsTextures, fsTextureCount, fsSamplers, fsSamplerCount);
        c->indexed = true;
        c->index = *indexBuffer;
        c->primitive = primitive, c->start = 0, c->count = indexCount, c->instances = instanceCount, c->baseInstance = baseInstance;
        c->indexType = indexType, c->indexOffset = indexOffset, c->baseVertex = baseVertex;
        cb->deferrer->post(cb, cb->pending, std::move(c));
        return 0;
    }
    if (indexBuffer == nullptr) {
        cb->nextSelection = 0;
        failed("an indexed draw with no index buffer");
        cb->cb->refuse("an indexed draw with no index buffer");
        return -1;
    }
    int r = drawCommon(cb, p, pass, viewport, scissor, primitive, 0, indexCount, instanceCount, indexBuffer, indexType, indexOffset, baseVertex, baseInstance,
                       vsBuffers, vsOffsets, vsCount, fsBuffers, fsOffsets, fsCount, fsTextures, fsTextureCount, fsSamplers, fsSamplerCount, nullptr);
    if (r == 0) cb->cb->keep(indexBuffer->buffer);   // the indices live until the GPU has read them, whatever the caller frees
    return r;
}

void arcturus_engine_cb_render_barrier(arcturus_engine_cb* cb, unsigned after, unsigned before) {
    if (!cb || !cb->drawOptions.orderBufferWrites) return;
    if (deferring(cb))
        return cb->deferrer->post(cb->pending, [cb, after, before] { cb->cb->renderBufferBarrier(after, before); });
    cb->cb->renderBufferBarrier(after, before);
}

void arcturus_engine_cb_end_render_encoder(arcturus_engine_cb* cb) {
    if (!cb || !cb->drawOptions.orderBufferWrites) return;
    if (deferring(cb)) return cb->deferrer->post(cb->pending, [cb] { cb->cb->endRenderEncoder(); });
    cb->cb->endRenderEncoder();
}

int arcturus_engine_cb_clear(arcturus_engine_cb* cb, const struct arcturus_engine_render_pass* pass) {
    // (no pass is posted too: a clear refused records into the buffer as one served does, on the recording thread)
    if (deferring(cb)) {
        auto c = std::make_shared<PassCopy>();
        c->take(pass);
        cb->deferrer->post(cb->pending, [cb, c] { refusedThere(cb, c->get(), arcturus_engine_cb_clear(cb, c->get())); });
        return 0;
    }
    if (!cb->cb->clear(passOf(pass))) {
        if (requiredDepthClear(pass) && cb->cb->error().empty()) cb->cb->refuse(cb->cb->lastSkipped());
        failed(cb->cb->error().empty() ? cb->cb->lastSkipped() : cb->cb->error());
        return -1;
    }
    keepPassAlive(cb, pass);
    return 0;
}

void arcturus_engine_cb_fail(arcturus_engine_cb* cb, const char* why) {
    if (deferring(cb)) {
        std::string w = why != nullptr ? why : "refused";
        return cb->deferrer->post(cb->pending, [cb, w] { cb->cb->refuse(w); });
    }
    cb->cb->refuse(why != nullptr ? why : "refused");
}

void arcturus_engine_cb_commit(arcturus_engine_cb* cb, void (*callback)(arcturus_engine_cb*, void*), void* context) {
    if (cb->later != nullptr) cb->later->noteDraws(cb->draws);
    if (deferring(cb)) {
        // (CB may be gone once its commit has run: its completion frees it)
        const auto recorder = cb->deferrer;
        const auto pending = cb->pending;
        recorder->noteDraws(cb->draws);
        recorder->post(pending, [cb, callback, context] { arcturus_engine_cb_commit(cb, callback, context); });
        if (recorder->handsIn()) recorder->handIn(pending);
        return;
    }
    cb->cb->beginSubmitCost();
    // The encoded work retains all tessellation allocations through completion.
    cb->patchMemory.reset();
    if (callback != nullptr) {
        cb->cb->addCompletedHandler([cb, callback, context](CommandBuffer&) { callback(cb, context); });
    }
    cb->cb->commit();
}

void arcturus_engine_cb_wait(arcturus_engine_cb* cb) {
    syncOne(cb);
    cb->cb->waitUntilCompleted();
}

uint32_t arcturus_engine_cb_fence(arcturus_engine_cb* cb) {
    syncOne(cb);
    return cb->cb->fenceNumber();
}

int arcturus_engine_queue_fence_passed(arcturus_engine_queue* q, uint32_t fence) {
    return q != nullptr && q->queue != nullptr && q->queue->fencePassed(fence) ? 1 : 0;
}

void arcturus_engine_cb_wait_scheduled(arcturus_engine_cb* cb) {
    syncOne(cb);   // the posted commit has run: CommandQueue::submit has handed the buffer to the kernel (or it failed)
}

enum arcturus_engine_status arcturus_engine_cb_observe(arcturus_engine_cb* cb, uint32_t* fence) {
    // Do not call syncOne: a handler may run on the recorder. Only read
    // the non-atomic number after submit has published it via status_.
    const auto status = cb->cb->status();
    *fence = status == CommandBuffer::kScheduled || status == CommandBuffer::kCompleted ? cb->cb->fenceNumber() : 0;
    return static_cast<arcturus_engine_status>(status);
}

unsigned arcturus_engine_cb_completed_draws(arcturus_engine_cb* cb) {
    // No syncOne here. A failed completion can run on the recorder.
    return cb->cb->status() == CommandBuffer::kCompleted ? cb->cb->counts().draws : 0;
}

enum arcturus_engine_status arcturus_engine_cb_status(arcturus_engine_cb* cb) {
    syncOne(cb);
    return static_cast<enum arcturus_engine_status>(cb->cb->status());
}

int arcturus_engine_cb_fence_timed_out(arcturus_engine_cb* cb) {
    return cb && cb->cb->fenceTimedOut();
}

const char* arcturus_engine_cb_error(arcturus_engine_cb* cb) {
    syncOne(cb);
    return cb->cb->error().c_str();
}
struct arcturus_engine_device_times arcturus_engine_cb_device_times(arcturus_engine_cb* cb) {
    const auto t = cb->cb->deviceTimes();
    return {t.start, t.end, t.sampled ? 1 : 0};
}

struct arcturus_engine_host_times arcturus_engine_cb_host_times(arcturus_engine_cb* cb) {
    const auto t = cb->cb->hostTimes();   // intentionally nonblocking even with deferred recording
    return {t.submit, t.accepted, t.fence};
}

int64_t arcturus_engine_cb_gpu_nanoseconds(arcturus_engine_cb* cb) {
    syncOne(cb);
    return cb->cb->gpuNanoseconds();
}

}  // extern "C"

arcturus_engine_device* arcturus::engine::openFakeDevice(std::unique_ptr<FakeGpu> model) {
    return deviceOn(std::move(model));
}

arcturus_engine_device* arcturus::engine::openFakeDevice(FakeGpu*& inspector) {
    auto gpu = std::make_unique<FakeGpu>(true);
    inspector = gpu.get();
    return deviceOn(std::move(gpu));
}

int arcturus_engine_draw_changed(uint32_t* regs, uint32_t* counts, int n) {
    namespace d = arcturus::engine::drawstats;
    int got = 0;
    for (int k = 0; k < n; k++) {
        uint32_t best = 0, at = 0;
        for (uint32_t r = 0; r < 0x10000; r++) {
            if (d::changed[r] > best) best = d::changed[r], at = r;
        }
        if (best == 0) break;
        regs[got] = at, counts[got] = best, got++;
        d::changed[at] = 0;
    }
    for (uint32_t r = 0; r < 0x10000; r++) d::changed[r] = 0;
    return got;
}

void arcturus_engine_draw_loads(uint32_t out[256]) {
    namespace d = arcturus::engine::drawstats;
    for (int i = 0; i < 256; i++) out[i] = d::loads[i], d::loads[i] = 0;
}

uint64_t arcturus_engine_draw_static_overlap(void) { return arcturus::engine::drawstats::staticOverlap.exchange(0, std::memory_order_relaxed); }
uint64_t arcturus_engine_draw_static_mismatch(uint64_t* checked, char* first, size_t size) {
    namespace ds = arcturus::engine::drawstats;
    if (checked != nullptr) *checked = ds::staticChecked.exchange(0, std::memory_order_relaxed);
    std::lock_guard<std::mutex> l(ds::staticMismatchLock);
    if (first != nullptr && size != 0) {
        snprintf(first, size, "%s", ds::staticMismatchFirst.c_str());
    }
    ds::staticMismatchFirst.clear();
    return ds::staticMismatch.exchange(0, std::memory_order_relaxed);
}
