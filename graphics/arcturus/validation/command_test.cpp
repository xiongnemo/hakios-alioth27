// The Metal model against the fake GPU, which runs the packets: what a blit leaves in memory, the order of
// completion, the states, and the refusals.
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <future>
#include <random>
#include <thread>

#include "arcturus-engine/command.hpp"
#include "arcturus-engine/commit_order.h"
#include "arcturus-engine/fake_gpu.hpp"
#include "test.hpp"

using namespace arcturus::engine;

namespace {
struct Rig {
    explicit Rig(bool async = false, uint32_t delayUs = 0, bool recovers = true) {
        auto f = std::make_unique<FakeGpu>(async, delayUs, recovers);
        fake = f.get();
        gpu = std::make_unique<Gpu>(std::move(f));
        std::string why;
        queue = CommandQueue::make(*gpu, &why);
    }
    ~Rig() {
        queue.reset();
    }
    FakeGpu* fake;
    std::unique_ptr<Gpu> gpu;
    std::shared_ptr<CommandQueue> queue;
};

std::shared_ptr<Buffer> buffer(Rig& r, uint64_t n) {
    std::string why;
    auto b = newBuffer(*r.gpu, n, &why);
    CHECK(b != nullptr);
    return b;
}
}  // namespace

TEST(gpu_params) {
    // what the kernel answers (hakios: bsd/dev/hakios.adreno.c, hakios_gpu_parameter), written here from that source by
    // hand, so that the fake and this test are two readings of it and not one
    Rig r;
    uint64_t v = 0;
    CHECK_EQ(r.gpu->param(kParamGpuId, &v), 0);
    CHECK_EQ(v, 0ull);                                      // "GPU_ID: none, the chip ID says it"
    CHECK_EQ(r.gpu->param(kParamChipId, &v), 0);
    CHECK_EQ(uint32_t(v), ARCTURUS_ENGINE_CHIP == 635 ? 0x06030500u : 0x06050002u);   // GPU_CHIP_ID (dt qcom,chipid) ...
    CHECK_EQ(v >> 32, FakeGpu::kSpeedBin);                  // ... "with the speed bin above it"
    CHECK_EQ(r.gpu->chipId(), ARCTURUS_ENGINE_CHIP == 635 ? 0x06030500u : 0x06050002u);
    CHECK_EQ(r.gpu->param(kParamGmemSize, &v), 0);
    CHECK_EQ(v, ARCTURUS_ENGINE_CHIP == 635 ? 512ull * 1024 : 1179648ull);   // (the A650: SZ_1M + SZ_128K)
    CHECK_EQ(r.gpu->param(kParamMaxFreq, &v), 0);
    CHECK_EQ(v, 550000000ull);                              // core_khz * 1000, the default clock
    CHECK_EQ(r.gpu->param(kParamFaults, &v), 0);
    CHECK_EQ(v, 0ull);
    CHECK_EQ(r.gpu->param(kParamPriorities, &v), 0);
    CHECK_EQ(v, 1ull);
    CHECK_EQ(r.gpu->param(kParamHighestBankBit, &v), 0);
    CHECK_EQ(v, 14ull);
    CHECK_EQ(r.gpu->param(kParamUbwcSwizzle, &v), 0);
    CHECK_EQ(v, 6ull);
    CHECK_EQ(r.gpu->param(kParamMacrotileMode, &v), 0);
    CHECK_EQ(v, 1ull);
    CHECK_EQ(r.gpu->param(0x0e, &v), EINVAL);               // VA_START: "addresses are ours to give"
    CHECK_EQ(r.gpu->param(0x0f, &v), EINVAL);               // VA_SIZE
    CHECK_EQ(r.gpu->param(0x99, &v), EINVAL);
}

TEST(copy_moves_the_bytes) {
    Rig r;
    auto a = buffer(r, 1 << 20), b = buffer(r, 1 << 20);
    std::mt19937 rng(7);
    auto* pa = static_cast<uint32_t*>(a->contents());
    for (size_t i = 0; i < (1 << 18); i++) pa[i] = rng();
    memset(b->contents(), 0, 1 << 20);
    auto cb = r.queue->commandBuffer();
    CHECK(cb->copy(*a, 4096, *b, 8192, 500000));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    CHECK(memcmp(static_cast<uint8_t*>(b->contents()) + 8192, static_cast<uint8_t*>(a->contents()) + 4096, 500000) == 0);
    // nothing before or after the copied range was touched
    auto* pb = static_cast<uint8_t*>(b->contents());
    bool clean = true;
    for (size_t i = 0; i < 8192; i++) clean = clean && pb[i] == 0;
    for (size_t i = 8192 + 500000; i < (1 << 20); i++) clean = clean && pb[i] == 0;
    CHECK(clean);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// The program's own memory as a buffer (Metal's no-copy buffer): the GPU sees what the program writes after the buffer was
// made, the program what the GPU wrote, and the memory's owner is told only once nothing uses it.
TEST(host_upload_retries_only_protection_failures_and_rejects_writers) {
    struct Probe : FakeGpu {
        int rw = EACCES, ro = 0;
        std::vector<uint32_t> flags;
        int call(uint32_t request, void* data, size_t bytes) override {
            if (request == kHakiosHost) {
                const auto flag = static_cast<HakiosHost*>(data)->flags;
                flags.push_back(flag);
                if (int err = flag ? ro : rw) return err;
            }
            return FakeGpu::call(request, data, bytes);
        }
    };
    alignas(16384) uint8_t bytes[65536]{};
    auto transport = std::make_unique<Probe>();
    auto& p = *transport;
    Gpu g(std::move(transport));
    int e = 0;
    CHECK(!g.hostBo(bytes, sizeof(bytes), &e));
    CHECK_EQ(e, EACCES);
    CHECK(p.flags == std::vector<uint32_t>{0});
    p.flags.clear();
    auto b = g.hostBo(bytes, sizeof(bytes), &e, true);
    CHECK(b && b->readOnlyHost());
    CHECK((p.flags == std::vector<uint32_t>{0, kBoGpuReadOnly}));
    auto cmd = g.newBo(4096, 0, &e);
    CHECK(cmd);
    if (cmd && b) {
        uint32_t f = 0;
        CHECK_EQ(g.submit(0, *cmd, 0, 1, {{b.get(), false}, {b.get(), true}}, &f), EACCES);
    }
    p.flags.clear();
    p.ro = EACCES;
    CHECK(!g.hostBo(bytes, sizeof(bytes), &e, true));
    CHECK_EQ(e, EACCES);
    CHECK_EQ(p.flags.size(), 2u);
    p.ro = 0;
    for (int err : {EIO, ENOMEM, EINVAL, EBUSY}) {
        p.rw = err;
        p.flags.clear();
        CHECK(!g.hostBo(bytes, sizeof(bytes), &e, true));
        CHECK_EQ(e, err);
        CHECK(p.flags == std::vector<uint32_t>{0});
    }
    p.rw = 0;
    auto ordinary = g.hostBo(bytes, 16384, &e, true);
    auto tail = g.hostBo(bytes, 10752, &e, true);
    CHECK(tail && tail->readOnlyHost());
    CHECK(ordinary && !ordinary->readOnlyHost());
    p.flags.clear();
    CHECK(!g.hostBo(bytes + 1, 10752, &e, true));
    CHECK(!g.hostBo(bytes + 8192, 0, &e, true));
    CHECK(!g.hostBo(bytes, UINT64_MAX, &e, true));
    CHECK(!g.hostBo(bytes + 8192, 10752, &e));
    CHECK(p.flags.empty());
    auto sub = g.hostBo(bytes + 8192, 10752, &e, true);
    CHECK(sub && sub->readOnlyHost());
    CHECK(p.flags == std::vector<uint32_t>{kBoGpuReadOnly});
}

TEST(host_memory_is_shared_and_let_go_last) {
    constexpr size_t kBytes = 0x8000;
    Rig r;
    uint8_t* mine = static_cast<uint8_t*>(aligned_alloc(0x4000, kBytes));
    memset(mine, 0x11, kBytes);
    std::string why;
    CHECK(hostBuffer(*r.gpu, mine + 64, 0x4000, &why) == nullptr);   // not the start of a page
    CHECK(!why.empty());
    auto host = hostBuffer(*r.gpu, mine, kBytes, &why);
    CHECK(host != nullptr);
    if (host == nullptr) return;
    CHECK(host->contents() == mine);
    CHECK_EQ(host->length(), uint64_t(kBytes));
    std::atomic<int> released{0};
    host->setReleased([&released] { released++; });
    auto other = buffer(r, kBytes);

    memset(mine, 0x22, kBytes);                      // after the buffer was made, before the GPU reads it
    auto cb = r.queue->commandBuffer();
    CHECK(cb->copy(*host, 0, *other, 0, kBytes));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK_EQ(static_cast<uint8_t*>(other->contents())[kBytes - 1], 0x22);

    memset(other->contents(), 0x33, kBytes);         // and back: the GPU writes the program's pages
    cb = r.queue->commandBuffer();
    CHECK(cb->copy(*other, 0, *host, 0, kBytes));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK_EQ(mine[0], 0x33);
    CHECK_EQ(mine[kBytes - 1], 0x33);

    cb = r.queue->commandBuffer();                   // let go of while a command buffer still uses it
    cb->keep(host);
    CHECK(cb->copy(*host, 0, *other, 0, kBytes));
    host.reset();
    CHECK_EQ(released.load(), 0);
    cb->commit();
    cb->waitUntilCompleted();
    cb.reset();
    CHECK_EQ(released.load(), 1);
    free(mine);
}

TEST(fill_any_length) {
    Rig r;
    auto b = buffer(r, 1 << 20);
    for (uint64_t len : {4ull, 64ull, 256ull, 260ull, 4096ull, 65540ull, 999996ull}) {
        memset(b->contents(), 0x11, 1 << 20);
        auto cb = r.queue->commandBuffer();
        CHECK(cb->fill(*b, 16, len, 0xa5));
        cb->commit();
        cb->waitUntilCompleted();
        auto* p = static_cast<uint8_t*>(b->contents());
        bool ok = p[15] == 0x11 && p[16 + len] == 0x11;
        for (uint64_t i = 16; i < 16 + len; i++) ok = ok && p[i] == 0xa5;
        CHECK(ok);
    }
    CHECK_EQ(r.fake->stats().faults, 0u);
}

// A command buffer of more words than one CP_INDIRECT_BUFFER counts (IB_SIZE: 20 bits, 0xfffff words): 180 000 fills
// of a word each, six words of stream apiece, some 1.08 million words. Handed over as one IB, the command processor ran
// its size modulo 2^20 (the fake faults such an IB, as the GPU would cut it); as IBs cut between packets every fill
// lands. The control: the words before the first fill's and after the last one's are left as they were.
TEST(a_command_buffer_longer_than_one_indirect_buffer_runs_whole) {
    Rig r;
    constexpr uint32_t kFills = 180000;
    auto b = buffer(r, 4ull * (kFills + 2));
    memset(b->contents(), 0x11, 4ull * (kFills + 2));
    auto cb = r.queue->commandBuffer();
    bool recorded = true;
    for (uint32_t i = 0; i < kFills; i++) recorded = cb->fill(*b, 4ull * (i + 1), 4, uint8_t(i % 251 + 1)) && recorded;
    CHECK(recorded);
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    if (cb->status() != CommandBuffer::kCompleted) std::printf("       %s | %s\n", cb->error().c_str(), r.fake->stats().lastFault.c_str());
    const auto* p = static_cast<const uint8_t*>(b->contents());
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < kFills; i++) wrong += p[4ull * (i + 1)] != uint8_t(i % 251 + 1) || p[4ull * (i + 1) + 3] != uint8_t(i % 251 + 1);
    CHECK_EQ(wrong, 0u);
    CHECK(p[0] == 0x11 && p[3] == 0x11 && p[4ull * (kFills + 1)] == 0x11);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

TEST(copy_then_fill_in_one_buffer_keeps_order) {
    Rig r;
    auto a = buffer(r, 4096), b = buffer(r, 4096);
    memset(a->contents(), 0x5a, 4096);
    auto cb = r.queue->commandBuffer();
    CHECK(cb->fill(*b, 0, 4096, 0x00));
    CHECK(cb->copy(*a, 0, *b, 1024, 1024));
    CHECK(cb->fill(*b, 1536, 256, 0xff));
    cb->commit();
    cb->waitUntilCompleted();
    auto* p = static_cast<uint8_t*>(b->contents());
    CHECK_EQ(p[1023], 0x00);
    CHECK_EQ(p[1024], 0x5a);
    CHECK_EQ(p[1535], 0x5a);
    CHECK_EQ(p[1536], 0xff);
    CHECK_EQ(p[1791], 0xff);
    CHECK_EQ(p[1792], 0x5a);
    CHECK_EQ(p[2048], 0x00);
}

TEST(unaligned_copies_go_through_the_2d_engine_byte_for_byte) {
    Rig r;
    auto a = buffer(r, 65536), b = buffer(r, 65536);
    auto* pa = static_cast<uint8_t*>(a->contents());
    auto* pb = static_cast<uint8_t*>(b->contents());
    // every byte of the source its own (a period of 251, prime, so no shift of a few bytes lands on the same values)
    for (uint32_t i = 0; i < 65536; i++) pa[i] = uint8_t(i % 251 + 1);
    memset(pb, 0xee, 65536);
    auto cb = r.queue->commandBuffer();
    CHECK(cb->copy(*a, 1, *b, 70, 37));          // across a 64-byte line, source and destination at different offsets in it
    CHECK(cb->copy(*a, 3, *b, 1029, 20000));     // longer than one row of the engine (0x4000 texels)
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    CHECK_EQ(r.fake->stats().faults, 0u);
    CHECK(memcmp(pb + 70, pa + 1, 37) == 0);
    CHECK(memcmp(pb + 1029, pa + 3, 20000) == 0);
    // the bytes on either side of each range are what they were
    CHECK_EQ(pb[69], 0xee);
    CHECK_EQ(pb[107], 0xee);
    CHECK_EQ(pb[1028], 0xee);
    CHECK_EQ(pb[21029], 0xee);
}

TEST(copies_and_fills_outside_a_buffer_are_refused) {
    Rig r;
    auto a = buffer(r, 4096), b = buffer(r, 4096);
    auto cb = r.queue->commandBuffer();
    CHECK(!cb->copy(*a, 0, *b, 4000, 200));  // past the end
    std::atomic<int> handled{0};
    cb->addCompletedHandler([&](CommandBuffer& c) { handled += c.status() == CommandBuffer::kError ? 1 : 100; });
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kError);
    CHECK(!cb->error().empty());
    CHECK_EQ(handled.load(), 1);
    CHECK_EQ(r.fake->stats().submits, 0u);    // nothing of it reached the GPU
    auto cb2 = r.queue->commandBuffer();
    CHECK(!cb2->fill(*b, 4093, 4, 0));
    CHECK(!cb2->fill(*b, 4097, 1, 0));
}

// Metal asks for multiples of 4 on macOS alone. Every offset in a word with every short length, and long ones at odd
// places: the bytes asked for, and none beside them. (System Check's blits: 25 bytes at 23901 ended the command buffer.)
TEST(a_fill_of_any_offset_and_length_writes_those_bytes_alone) {
    Rig r;
    constexpr uint32_t kBytes = 1 << 16;
    auto b = buffer(r, kBytes);
    auto* p = static_cast<uint8_t*>(b->contents());
    auto check = [&](uint64_t at, uint64_t length) {
        memset(p, 0x11, kBytes);
        auto cb = r.queue->commandBuffer();
        CHECK(cb->fill(*b, at, length, 0xa5));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->status() == CommandBuffer::kCompleted);
        bool ok = true;
        for (uint64_t i = 0; i < kBytes; i++) ok = ok && p[i] == (i >= at && i < at + length ? 0xa5 : 0x11);
        CHECK(ok);
        if (!ok) std::printf("       %llu bytes at %llu\n", (unsigned long long)length, (unsigned long long)at);
    };
    for (uint64_t at = 60; at < 68; at++) {
        for (uint64_t length = 1; length <= 12; length++) check(at, length);
    }
    check(23901, 25);
    check(1, kBytes - 2);
    check(kBytes - 3, 3);
    check(4099, 40000);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

TEST(enqueued_commands_hold_later_commits_and_withdraw_abandoned_reservations) {
    Rig r(true, 1000);
    auto data = buffer(r, 256);
    auto a = r.queue->commandBuffer();
    auto b = r.queue->commandBuffer();
    CHECK(a->fill(*data, 0, 256, 0x5a));
    CHECK(b->fill(*data, 0, 128, 0xba));
    arc_order order{};
    arc_ticket first{}, abandoned{}, second{};
    arc_reserve(&order, &first);
    arc_reserve(&order, &abandoned);
    arc_reserve(&order, &second);
    second.job = b.get();
    CHECK(arc_next_ready(&order) == nullptr);
    arc_withdraw(&order, &abandoned);
    CHECK(arc_next_ready(&order) == nullptr);
    first.job = a.get();
    CHECK(arc_next_ready(&order) == a.get());
    a->commit();
    CHECK(arc_next_ready(&order) == b.get());
    b->commit();
    CHECK(!order.head && !order.tail && !first.job && !second.job);
    b->waitUntilCompleted();
    CHECK_EQ(a->status(), CommandBuffer::kCompleted);
    CHECK_EQ(b->status(), CommandBuffer::kCompleted);
    CHECK(a->fenceNumber() < b->fenceNumber());
    const auto* bytes = static_cast<const uint8_t*>(data->contents());
    CHECK_EQ(bytes[0], 0xba);
    CHECK_EQ(bytes[255], 0x5a);

    // Abandoning the first reservation makes the committed prefix ready, but an uncommitted
    // final reservation must not delay it. The queue must also remain reusable afterwards.
    arc_reserve(&order, &first);
    arc_reserve(&order, &second);
    arc_reserve(&order, &abandoned);
    second.job = b.get();
    arc_withdraw(&order, &first);
    CHECK(arc_next_ready(&order) == b.get());
    CHECK(arc_next_ready(&order) == nullptr);
    arc_withdraw(&order, &abandoned);
    CHECK(!order.head && !order.tail);
}

TEST(sole_ticket_blocks_a_later_commit_until_the_caller_submits) {
    arc_order q{};
    arc_ticket a{}, b{}, c{};
    int job = 1;
    CHECK(!arc_can_submit_here(&q, &a, 0, 0));
    arc_reserve(&q, &a);
    CHECK(arc_can_submit_here(&q, &a, 1, 0));
    CHECK(!arc_can_submit_here(&q, &a, 1, 1));
    CHECK(!arc_can_submit_here(&q, &b, 1, 0));

    // While the caller is submitting A, B is reserved and committed. Neither
    // its readiness nor destruction of another ticket can let it pass A.
    arc_reserve(&q, &b);
    arc_reserve(&q, &c);
    CHECK(!arc_can_submit_here(&q, &b, 3, 0));
    CHECK(!arc_can_submit_here(&q, &a, 3, 0));
    b.job = &job;
    CHECK(arc_next_ready(&q) == nullptr);
    arc_withdraw(&q, &c);
    CHECK(arc_next_ready(&q) == nullptr);
    arc_withdraw(&q, &a);
    CHECK(!arc_can_submit_here(&q, &b, 1, 0));
    CHECK(arc_next_ready(&q) == &job);

    // B has left the list but is still waiting on the serial worker.
    arc_reserve(&q, &c);
    CHECK(!arc_can_submit_here(&q, &c, 2, 0));
    CHECK(arc_can_submit_here(&q, &c, 1, 0));
    arc_withdraw(&q, &c);
    CHECK(!q.head && !q.tail);
}

TEST(only_one_path_publishes_a_caller_submission) {
    unsigned pending = 0;
    CHECK(!arc_claim_submission(&pending));
    // In particular an immediate failure can finish inside commit().
    pending = 1;
    CHECK(arc_claim_submission(&pending));
    CHECK(!arc_claim_submission(&pending));
    for (unsigned i = 0; i < 16; ++i) {
        pending = 1;
        int completion = 0;
        std::thread waiter([&] { completion = arc_claim_submission(&pending); });
        const int caller = arc_claim_submission(&pending);
        waiter.join();
        CHECK_EQ(caller + completion, 1);
        CHECK(!arc_claim_submission(&pending));
    }
}

TEST(device_times_use_counter_deltas_even_if_host_fences_arrive_together) {
    QueueClock clock;
    // 1 ms at 19.2 MHz, then a 250 us buffer with 100 us of idle time in between.
    const uint64_t base = uint64_t(1) << 58;   // converting this absolute count would overflow
    const auto a = clock.observe({10, 20, 1010000}, base, base + 19200);
    CHECK(a.sampled && a.start == 10000 && a.end == 1010000);
    const auto b = clock.observe({100, 200, 1800000}, base + 21120, base + 25920);
    CHECK(b.sampled && b.start == 1110000 && b.end == 1360000);
    // Tighter host observation supersedes the old offset. Start cannot precede acceptance.
    auto c = clock.observe({1400000, 1410000, 1550000}, base + 27840, base + 30720);
    CHECK(c.sampled && c.start == 1410000 && c.end == 1550000);
    // A restarted clock acquires a new host anchor.
    auto d = clock.observe({1450000, 1500000, 1650000}, 100, 2020);
    CHECK(d.sampled && d.start == 1550000 && d.end == 1650000);
    auto e = clock.observe({1450000, 1500000, 1651000}, 0, 0);
    CHECK(!e.sampled && e.start == d.end && e.end == 1651000);
    auto f = clock.observe({1550000, 1600000, 1652000}, 300, 1);
    CHECK(!f.sampled && f.start == e.end && f.end == 1652000);
    auto g = clock.observe({1652000, 1652100, 1652200}, 70, UINT64_MAX);
    CHECK(!g.sampled && g.start == 1652100 && g.end == 1652200);
}

TEST(device_counter_pair_brackets_an_entire_buffer_and_publishes_only_after_success) {
    Rig r(true, 500);
    auto b = buffer(r, 256);
    uint64_t previous = 0;
    for (int i = 0; i < 4; i++) {
        auto cb = r.queue->commandBuffer();
        cb->setProfile(i != 2);
        CHECK_EQ(cb->deviceTimes().start, 0u);
        CHECK(cb->fill(*b, 0, 256, 0x77));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK_EQ(cb->status(), CommandBuffer::kCompleted);
        const auto h = cb->hostTimes();
        const auto t = cb->deviceTimes();
        CHECK(t.start >= previous && t.start >= h.accepted && t.end >= t.start && t.end <= h.fence);
        CHECK(t.sampled == (i != 2));
        CHECK_EQ(static_cast<uint8_t*>(b->contents())[0], 0x77);
        previous = t.end;
    }
    auto bad = r.queue->commandBuffer();
    bad->setProfile(true);
    bad->refuse("no work submitted");
    bad->commit();
    bad->waitUntilCompleted();
    const auto t = bad->deviceTimes();
    CHECK(!t.sampled && !t.start && !t.end);
}

TEST(submission_and_fence_times_publish_only_on_success) {
    Rig r(true, 2000);
    auto b = buffer(r, 256);
    auto cb = r.queue->commandBuffer();
    CHECK_EQ(cb->hostTimes().submit, 0u);
    CHECK(cb->fill(*b, 0, 256, 0x5a));
    const auto before = uint64_t(r.fake->nowNs());
    cb->commit();
    cb->waitUntilCompleted();
    const auto after = uint64_t(r.fake->nowNs());
    CHECK_EQ(cb->status(), CommandBuffer::kCompleted);
    const auto t = cb->hostTimes();
    CHECK(before <= t.submit && t.submit <= t.accepted && t.accepted <= t.fence && t.fence <= after);
    CHECK_EQ(static_cast<uint8_t*>(b->contents())[255], 0x5a);
    auto bad = r.queue->commandBuffer();
    bad->refuse("no work submitted");
    bad->commit();
    bad->waitUntilCompleted();
    CHECK_EQ(bad->status(), CommandBuffer::kError);
    const auto missing = bad->hostTimes();
    CHECK(!missing.submit && !missing.accepted && !missing.fence);
}

TEST(handlers_run_in_commit_order_while_the_gpu_is_behind) {
    Rig r(true, 200);
    auto b = buffer(r, 65536);
    std::vector<int> order;
    std::mutex m;
    std::vector<std::shared_ptr<CommandBuffer>> all;
    r.fake->pause();
    for (int i = 0; i < 40; i++) {
        auto cb = r.queue->commandBuffer();
        cb->fill(*b, 4 * i, 4, uint8_t(i));
        cb->addCompletedHandler([&, i](CommandBuffer&) {
            std::lock_guard<std::mutex> g(m);
            order.push_back(i);
        });
        cb->commit();
        CHECK(cb->status() == CommandBuffer::kScheduled);   // committed and handed over, the GPU not done
        all.push_back(cb);
    }
    r.fake->resume();
    all.back()->waitUntilCompleted();
    // the last one done means every one before it is done, with its handler run
    for (auto& cb : all) cb->waitUntilCompleted();
    CHECK_EQ(order.size(), size_t(40));
    bool inOrder = true;
    for (int i = 0; i < int(order.size()); i++) inOrder = inOrder && order[i] == i;
    CHECK(inOrder);
    auto* p = static_cast<uint8_t*>(b->contents());
    CHECK_EQ(p[4 * 39], 39);
}

// The kernel keeps an application's submission until its last one is done (gpu_fair_ms). Meanwhile what is done already
// has to be told, and the next buffer can be begun.
TEST(a_submission_kept_by_the_kernel_keeps_nobody_else) {
    struct Keeps : FakeGpu {
        Keeps() : FakeGpu(true) {}
        std::mutex m;
        std::condition_variable c;
        unsigned seen = 0;
        bool kept = false, go = false;
        int call(uint32_t request, void* data, size_t bytes) override {
            if (request == kGemSubmit) {
                std::unique_lock<std::mutex> g(m);
                if (++seen == 3) {
                    kept = true;
                    c.notify_all();
                    c.wait(g, [this] { return go; });
                }
            }
            return FakeGpu::call(request, data, bytes);
        }
    };
    auto transport = std::make_unique<Keeps>();
    auto& k = *transport;
    Gpu gpu(std::move(transport));
    std::string why;
    auto queue = CommandQueue::make(gpu, &why);
    auto b = newBuffer(gpu, 4096, &why);
    std::mutex m;
    std::vector<int> told;
    std::shared_ptr<CommandBuffer> cb[4];
    auto make = [&](int i) {
        cb[i] = queue->commandBuffer();
        cb[i]->fill(*b, 4 * i, 4, uint8_t(i + 1));
        cb[i]->addCompletedHandler([&, i](CommandBuffer&) {
            std::lock_guard<std::mutex> g(m);
            told.push_back(i);
        });
    };
    k.pause();
    for (int i = 0; i < 4; i++) make(i);
    cb[0]->commit();
    cb[1]->commit();
    std::thread third([&] { cb[2]->commit(); });
    {
        std::unique_lock<std::mutex> g(k.m);
        k.c.wait(g, [&] { return k.kept; });
    }
    std::thread fourth([&] { cb[3]->commit(); });   // behind the third, whatever the kernel does
    k.resume();
    auto within = [](auto what) {
        for (int i = 0; i < 3000 && !what(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return what();
    };
    CHECK(within([&] { return cb[1]->status() == CommandBuffer::kCompleted; }));
    CHECK(within([&] { std::lock_guard<std::mutex> g(m); return told == (std::vector<int>{0, 1}); }));
    auto begun = std::async(std::launch::async, [&] { return queue->commandBuffer(); });
    CHECK(begun.wait_for(std::chrono::seconds(3)) == std::future_status::ready);
    CHECK(cb[2]->status() < CommandBuffer::kScheduled && cb[3]->status() < CommandBuffer::kScheduled);
    {
        std::lock_guard<std::mutex> g(k.m);
        k.go = true;
    }
    k.c.notify_all();
    third.join();
    fourth.join();
    begun.get();
    for (auto& c : cb) c->waitUntilCompleted();
    CHECK((told == std::vector<int>{0, 1, 2, 3}));
    for (int i = 0; i < 4; i++) CHECK_EQ(static_cast<uint8_t*>(b->contents())[4 * i], i + 1);
    for (auto& c : cb) c.reset();
    queue.reset();
}

TEST(command_memory_is_used_again) {
    Rig r(true);
    auto b = buffer(r, 4096);
    for (int i = 0; i < 100; i++) {
        auto cb = r.queue->commandBuffer();
        cb->fill(*b, 0, 4096, uint8_t(i));
        cb->commit();
        cb->waitUntilCompleted();
    }
    // one command stream's buffer, taken back after every completion: not a hundred of them
    CHECK(r.queue->idleCommandBuffers() <= 2);
    CHECK(r.fake->liveBuffers() <= 4);
}

TEST(buffers_are_given_back) {
    Rig r;
    {
        auto a = buffer(r, 1 << 16);
        auto b = buffer(r, 1 << 16);
        CHECK(r.fake->liveBuffers() >= 2);
    }
    CHECK_EQ(r.fake->liveBuffers(), 0u);
}

TEST(gpu_bo_pool_reuses_zeros_and_cleans_up) {
    struct SharedFakeTransport : Transport {
        std::shared_ptr<FakeGpu> inner = std::make_shared<FakeGpu>();
        int call(uint32_t r, void* d, size_t s) override { return inner->call(r, d, s); }
        void* map(uint32_t h, uint64_t s) override { return inner->map(h, s); }
        void unmap(uint32_t h, void* a) override { inner->unmap(h, a); }
        int64_t nowNs() override { return inner->nowNs(); }
    };
    auto t = std::make_unique<SharedFakeTransport>();
    std::shared_ptr<FakeGpu> fake = t->inner;
    {
        Gpu gpu(std::move(t));
        gpu.setPoolEnabled(true);
        std::string why;
        uint32_t handle1 = 0;
        {
            auto b1 = newBuffer(gpu, 32768, &why, true);
            CHECK(b1 != nullptr);
            handle1 = b1->bo().handle();
            std::memset(b1->contents(), 0xab, 32768);
        }
        // Bo is held in pool (1 live buffer on fake) and allocatedBytes dropped to 0
        CHECK_EQ(gpu.allocatedBytes(), 0ull);
        CHECK_EQ(fake->liveBuffers(), 1u);
        {
            bool reused = false;
            int err = 0;
            auto bo2 = gpu.newBo(32768, kBoWriteCombined, &err, true, &reused);
            CHECK(bo2 != nullptr && reused);
            CHECK_EQ(bo2->handle(), handle1);
            const auto* p = static_cast<const uint8_t*>(bo2->cpu());
            CHECK_EQ(p[0], 0);
            CHECK_EQ(p[32767], 0);
        }
        {
            // Unzeroed buffer preserves tail padding zeroing when requested via newBuffer(..., false)
            auto b3 = newBuffer(gpu, 32000, &why, false);
            CHECK(b3 != nullptr);
            CHECK_EQ(b3->bo().handle(), handle1);
            const auto* p = static_cast<const uint8_t*>(b3->contents());
            CHECK_EQ(p[32000], 0);
            CHECK_EQ(p[32063], 0);
        }
    }
    // Destruction of Gpu drains the pool and frees all kernel buffers
    CHECK_EQ(fake->liveBuffers(), 0u);
}

TEST(a_bad_stream_is_a_hang_the_kernel_resets_the_gpu_for) {
    // a packet the real GPU hangs on, with the kernel's gpu_recover=1: the hung submission's own wait fails, FAULTS
    // counts the reset, and the GPU takes work again
    Rig r;
    int e = 0;
    auto bo = r.gpu->newBo(4096, 0, &e);
    auto* w = static_cast<uint32_t*>(bo->cpu());
    w[0] = pm4::type7(0x7f, 0) ^ (1u << 15);   // parity broken
    uint32_t fence = 0;
    CHECK_EQ(r.gpu->submit(0, *bo, 0, 1, {}, &fence), 0);
    CHECK_EQ(r.gpu->wait(0, fence, 1000000000), ETIMEDOUT);
    CHECK_EQ(r.fake->stats().faults, 1u);
    CHECK_EQ(r.gpu->faults(), 1ull);
    w[0] = pm4::type7(pm4::kNop, 0);
    CHECK_EQ(r.gpu->submit(0, *bo, 0, 1, {}, &fence), 0);
    CHECK_EQ(r.gpu->wait(0, fence, 1000000000), 0);
    CHECK_EQ(r.gpu->faults(), 1ull);
}

TEST(a_command_buffer_behind_a_hang_is_given_up_not_run) {
    // The reset gives up everything the GPU had been given: the fence word is set to the last submission's number, so
    // a command buffer behind the hung one completes without having run. It must say so, not claim completion over
    // memory it never touched (two zero buffers were once counted as a match that way).
    Rig r(true);
    auto b = buffer(r, 4096);
    memset(b->contents(), 0, 4096);
    r.fake->pause();
    int e = 0;
    auto bad = r.gpu->newBo(4096, 0, &e);
    static_cast<uint32_t*>(bad->cpu())[0] = pm4::type7(0x7f, 0) ^ (1u << 15);
    uint32_t fence = 0;
    CHECK_EQ(r.gpu->submit(0, *bad, 0, 1, {}, &fence), 0);   // first in the ring: hangs
    auto cb = r.queue->commandBuffer();                        // behind it
    CHECK(cb->fill(*b, 0, 4096, 0xee));
    cb->commit();
    r.fake->resume();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kError);
    CHECK(cb->error().find("given up") != std::string::npos);
    CHECK(!cb->fenceTimedOut());
    CHECK_EQ(static_cast<uint8_t*>(b->contents())[0], 0);     // and indeed nothing of it ran
    CHECK_EQ(r.gpu->faults(), 1ull);
    // committed after the reset: runs
    auto cb2 = r.queue->commandBuffer();
    CHECK(cb2->fill(*b, 0, 4096, 0xee));
    cb2->commit();
    cb2->waitUntilCompleted();
    CHECK(cb2->status() == CommandBuffer::kCompleted);
    CHECK_EQ(static_cast<uint8_t*>(b->contents())[4095], 0xee);
}

TEST(without_recovery_the_first_hang_ends_every_later_wait) {
    // the kernel without gpu_recover=1: gGPUReported is set by the first wait that times out and never cleared
    Rig r(false, 0, false);
    int e = 0;
    auto bo = r.gpu->newBo(4096, 0, &e);
    auto* w = static_cast<uint32_t*>(bo->cpu());
    w[0] = pm4::type7(0x7f, 0) ^ (1u << 15);
    uint32_t fence = 0;
    CHECK_EQ(r.gpu->submit(0, *bo, 0, 1, {}, &fence), 0);
    CHECK_EQ(r.gpu->wait(0, fence, 1000000000), ETIMEDOUT);
    CHECK_EQ(r.gpu->faults(), 0ull);                           // no reset to count
    w[0] = pm4::type7(pm4::kNop, 0);
    CHECK_EQ(r.gpu->submit(0, *bo, 0, 1, {}, &fence), 0);     // still taken, as the ring takes them ...
    CHECK_EQ(r.gpu->wait(0, fence, 1000000000), ETIMEDOUT);    // ... and never run
    auto b = buffer(r, 4096);
    auto cb = r.queue->commandBuffer();
    CHECK(cb->fill(*b, 0, 4096, 0x11));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kError);
    CHECK(cb->error().find("without gpu_recover=1") != std::string::npos);
}

TEST(a_hang_with_no_reset_quarantines_the_command_buffers_memory) {
    // Without gpu_recover=1 a wait times out with the GPU neither finishing the work nor reset: it may still be reading
    // the command buffer's command BO, slabs and stamps. They must not go back to a pool for the next buffer to overwrite
    // -- the queue holds the whole command buffer in quarantine instead.
    Rig r(false, 0, false);
    int e = 0;
    auto bo = r.gpu->newBo(4096, 0, &e);
    static_cast<uint32_t*>(bo->cpu())[0] = pm4::type7(0x7f, 0) ^ (1u << 15);   // a packet the GPU hangs on
    uint32_t fence = 0;
    CHECK_EQ(r.gpu->submit(0, *bo, 0, 1, {}, &fence), 0);
    CHECK_EQ(r.gpu->wait(0, fence, 1000000000), ETIMEDOUT);   // wedged, no reset
    CHECK_EQ(r.gpu->faults(), 0ull);
    CHECK_EQ(r.queue->quarantinedCount(), size_t(0));
    auto b = buffer(r, 4096);
    auto cb = r.queue->commandBuffer();
    CHECK(cb->fill(*b, 0, 4096, 0x11));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kError);
    CHECK_EQ(r.queue->quarantinedCount(), size_t(1));   // its memory held, not pooled
    CHECK(cb->fenceTimedOut());
}

TEST(a_fence_never_handed_out_is_a_hang) {
    // the kernel does not know such a fence: it waits the whole patience, and that is a hang like any other
    Rig r;
    CHECK_EQ(r.gpu->wait(0, 7, 1000000), ETIMEDOUT);
    CHECK_EQ(r.gpu->faults(), 1ull);
}

TEST(big_copies_are_cut_into_packets_the_gpu_takes) {
    Rig r;
    auto a = buffer(r, 16 << 20), b = buffer(r, 16 << 20);
    auto* pa = static_cast<uint32_t*>(a->contents());
    for (size_t i = 0; i < (4u << 20); i++) pa[i] = uint32_t(i * 2654435761u);
    auto cb = r.queue->commandBuffer();
    CHECK(cb->copy(*a, 0, *b, 0, 16 << 20));
    CHECK(cb->fill(*a, 0, 16 << 20, 0x77));
    cb->commit();
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    CHECK_EQ(static_cast<uint32_t*>(b->contents())[(4u << 20) - 1], uint32_t(((4u << 20) - 1) * 2654435761u));
    CHECK_EQ(static_cast<uint8_t*>(a->contents())[(16 << 20) - 1], 0x77);
    CHECK_EQ(r.fake->stats().faults, 0u);
}

TEST(trim_drains_idle_buffers_and_does_not_refill_them_while_paused) {
    Rig r;
    r.gpu->setPoolEnabled(true);
    const unsigned base = r.fake->liveBuffers();
    auto held = buffer(r, 4096);
    buffer(r, 32768).reset();
    CHECK_EQ(r.fake->liveBuffers(), base + 2);
    const auto live = r.gpu->allocatedBytes();
    CHECK_EQ(r.gpu->pausePool(true), 32768ull);
    CHECK_EQ(r.gpu->allocatedBytes(), live);
    CHECK_EQ(r.fake->liveBuffers(), base + 1);
    held.reset();
    CHECK_EQ(r.fake->liveBuffers(), base);
    CHECK_EQ(r.gpu->pausePool(true), 0ull);
    CHECK_EQ(r.gpu->pausePool(false), 0ull);
    buffer(r, 4096).reset();
    CHECK_EQ(r.fake->liveBuffers(), base + 1);
    CHECK_EQ(r.gpu->pausePool(true), 16384ull);
    CHECK_EQ(r.fake->liveBuffers(), base);
}

TEST(trim_during_submission_preserves_the_inflight_buffer_and_its_fence) {
    Rig r(true, 5000);
    r.gpu->setPoolEnabled(true);
    auto b = buffer(r, 4096);
    auto cb = r.queue->commandBuffer();
    CHECK(cb->fill(*b, 0, 4096, 0xa7));
    cb->commit();
    buffer(r, 32768).reset();
    CHECK(r.gpu->pausePool(true) >= 32768ull);
    cb->waitUntilCompleted();
    CHECK(cb->status() == CommandBuffer::kCompleted);
    const auto* p = static_cast<const uint8_t*>(b->contents());
    CHECK_EQ(p[0], 0xa7);
    CHECK_EQ(p[4095], 0xa7);
    CHECK_EQ(r.gpu->faults(), 0ull);
}

TEST(submit_cost_keeps_submission_phases_distinct_and_opt_in) {
    using C = CommandBuffer::SubmitCost;
    C artificial{};
    CHECK(!artificial.valid());
    artificial.at[0] = 1234567;
    for (unsigned i = 1; i < C::Count; ++i) {
        artificial.at[i] = artificial.at[i - 1] + 1000 * i;
        CHECK_EQ(artificial.us(i), i);
    }
    CHECK(artificial.valid());
    artificial.at[C::GetBo] = 0;
    CHECK(!artificial.valid());

    Rig r;
    auto src = buffer(r, 4096), dst = buffer(r, 4096);
    static std::string line;
    auto emit = [](const char* chars) { line = chars; };
    for (bool on : {false, true}) {
        line.clear();
        auto cb = r.queue->commandBuffer();
        if (on) cb->enableSubmitCost();
        CHECK(cb->copy(*src, 0, *dst, 0, 4096));
        cb->beginSubmitCost();
        cb->logSubmitCost(emit);
        CHECK(line.empty());
        cb->commit();
        cb->waitUntilCompleted();
        cb->logSubmitCost(emit);
        CHECK(cb->status() == CommandBuffer::kCompleted);
        if (!on) {
            CHECK(!cb->submitCost() && line.empty());
            continue;
        }
        const auto* s = cb->submitCost();
        CHECK(s && s->valid());
        if (!s || !s->valid()) continue;
        unsigned fence = 0, total = 0, v[C::Count] = {};
        CHECK_EQ(sscanf(line.c_str(), "edU: q=%u total=%u prep=%u end=%u ib=%u bo=%u copy=%u lock=%u sync=%u pack=%u call=%u tail=%u!",
            &fence, &total, v+1, v+2, v+3, v+4, v+5, v+6, v+7, v+8, v+9, v+10), 12);
        CHECK_EQ(fence, cb->fenceNumber());
        unsigned sum = 0;
        for (unsigned i = 1; i < C::Count; ++i) {
            CHECK_EQ(v[i], s->us(i));
            sum += v[i];
        }
        CHECK_EQ(sum, total);
    }
}

TEST(fence_recovery_never_recycles_an_unresolved_timeout) {
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    struct Recovering : FakeGpu {
        std::atomic<unsigned> resets{0};
        int call(uint32_t key, void* data, size_t size) override {
            if (key == kGetParam) {
                auto& p = *static_cast<MsmParam*>(data);
                if (p.param == kParamFenceRecovery) { p.value = 1; return 0; }
                if (p.param == kParamFaults) { p.value = resets.load(); return 0; }
            }
            const int result = FakeGpu::call(key, data, size);
            if (!result && key == kWaitFence) return (++resets == 1) ? ETIME : ETIMEDOUT;
            return result;
        }
    };
    Gpu gpu(std::make_unique<Recovering>());
    std::string why;
    auto q = CommandQueue::make(gpu, &why);
    auto dst = newBuffer(gpu, 4096, &why);
    for (size_t i = 0; i < 2; ++i) {
        auto cb = q->commandBuffer();
        CHECK(cb->fill(*dst, 0, 4096, 0x4d));
        cb->commit();
        cb->waitUntilCompleted();
        CHECK(cb->fenceTimedOut());
        CHECK_EQ(q->quarantinedCount(), i); // second wait unresolved despite a rising global count
    }
}
