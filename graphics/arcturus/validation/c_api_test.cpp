// The C interface the plug-in uses, on the fake GPU.
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "arcturus-engine/arcturus_engine.h"
#include "arcturus-engine/fake_gpu.hpp"
#include "submit_capture.hpp"
#include "test.hpp"

namespace {
void counted(arcturus_engine_cb* cb, void* context) {
    if (arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED) {
        static_cast<std::atomic<int>*>(context)->fetch_add(1);
    }
}
}  // namespace

TEST(chip_names_do_not_select_or_enable_a_driver) {
    CHECK(strcmp(arcturus_engine_chip_name(0x06050002), "Adreno 650") == 0);
    CHECK(strcmp(arcturus_engine_chip_name(0x06030500), "Adreno 642L") == 0);
    CHECK(strcmp(arcturus_engine_chip_name(0), "Adreno") == 0);
    CHECK(strcmp(arcturus_engine_chip_name(0x06060000), "Adreno") == 0);
    CHECK(!arcturus_engine_chip_known(ARCTURUS_ENGINE_CHIP == 635 ? 0x06050002 : 0x06030500));
}

TEST(astc_tight_keeps_every_block_of_all_four_fullscreen_imports_in_place) {
    auto* d = arcturus_engine_open_fake();
    constexpr unsigned bytes = 4320 * 600, ordinary = 2605056, guarded = 3080192;
    auto* data = static_cast<uint8_t*>(aligned_alloc(16384, guarded));
    CHECK(data);
    memset(data, 0x5a, guarded);
    int released = 0;
    auto attempt = [&](void* p, unsigned len, int guard, unsigned fmt = 204, unsigned usage = 1) {
        return arcturus_engine_texture_new_host_astc_tight(d, p, len, fmt, 1080, 2400, usage,
            [](void* c) { ++*static_cast<int*>(c); }, &released, guard);
    };
    CHECK(!attempt(data, bytes, 0));
    CHECK(!attempt(data, ordinary - 1, 0));
    CHECK(!attempt(data + 4096, ordinary, 0));
    CHECK(!attempt(data, ordinary, 0, 186));
    CHECK(!attempt(data, ordinary, 0, 204, 3));
    CHECK(!attempt(data, ordinary, 1));
    CHECK(!attempt(data, guarded, 0));
    CHECK_EQ(released, 0);
    if (ARCTURUS_ENGINE_CHIP == 650) {
        auto* copy = arcturus_engine_texture_new(d, 2, 204, 1080, 2400, 1);
        CHECK(copy);
        CHECK_EQ(arcturus_engine_texture_bytes_per_row(copy), 5120u);
        std::vector<uint8_t> a(bytes), b(bytes);
        for (int i = 0; i < 5; ++i) {
            auto* t = attempt(data, i ? ordinary : guarded, !i);
            CHECK(t && arcturus_engine_texture_is_host(t));
            if (!t) break;
            CHECK_EQ(arcturus_engine_texture_bytes_per_row(t), 4320u);
            auto* v = arcturus_engine_texture_new_view(t, 204, 2, 0, 1, 0, 1);
            CHECK(v && arcturus_engine_texture_contents(v) == data);
            arcturus_engine_texture_free(t);
            CHECK_EQ(released, i);
            for (unsigned j = 0; j < bytes; ++j) data[j] = uint8_t(71*j + j/4320 + 13*i);
            CHECK_EQ(arcturus_engine_texture_replace(copy, 0, 0, 1080, 2400, data, 4320), 0);
            CHECK_EQ(arcturus_engine_texture_read(copy, 0, 0, 1080, 2400, a.data(), 4320), 0);
            CHECK_EQ(arcturus_engine_texture_read(v, 0, 0, 1080, 2400, b.data(), 4320), 0);
            CHECK(a == b && !memcmp(data, b.data(), bytes));
            arcturus_engine_texture_free(v);
            CHECK_EQ(released, i + 1);
        }
        arcturus_engine_texture_free(copy);
        for (unsigned i = bytes; i < guarded; ++i) CHECK_EQ(data[i], 0x5a);
    } else {
        CHECK(!attempt(data, ordinary, 0));
    }
    free(data);
    arcturus_engine_close(d);
}

TEST(astc_host_rows_match_a_copied_texture_and_a_view_pins_the_caller) {
    auto* d = arcturus_engine_open_fake();
    alignas(16384) uint8_t data[32768]{};
    int released = 0;
    auto import = [&](void* p, uint64_t size, unsigned fmt, unsigned w, unsigned h, unsigned usage = 1) {
        return arcturus_engine_texture_new_host_astc(d, p, size, fmt, w, h, usage, [](void* p) { ++*static_cast<int*>(p); }, &released);
    };
    // 270 blocks per row and 600 rows, padded only once at the end. No
    // bytes may be borrowed from the following row, even with spare pages.
    auto* padded = aligned_alloc(16384, 2605056);
    CHECK(padded);
    CHECK(!import(padded, 2605056, 204, 1080, 2400));
    CHECK(strstr(arcturus_engine_error(), "4320") != nullptr);
    free(padded);
    CHECK(!import(data, 16384, 204, 128, 64)); // a 512-byte row is 64-aligned but not native
    CHECK(!import(data, 16384, 204, 256, 65));
    CHECK(!import(data, 16383, 204, 256, 64));
    CHECK(!import(data, 32768, 204, 256, 64));
    CHECK(!import(data + 4096, 16384, 204, 256, 64));
    CHECK(!import(data, 16384, 204, 256, 64, 3));
    CHECK(!import(data, 16384, 204, 256, 64, 5));
    CHECK(!import(data, 16384, 222, 256, 64));
    CHECK(!import(data, 16384, 80, 256, 64));
    CHECK(!import(data, 16384, 204, UINT32_MAX, 1));
    CHECK_EQ(released, 0);
    for (unsigned fmt : {204, 186}) {
        const int before = released;
        auto* a = import(data, 16384, fmt, 256, 64);
        auto* b = arcturus_engine_texture_new(d, 2, fmt, 256, 64, 1);
        CHECK(a && b && arcturus_engine_texture_is_host(a));
        CHECK(arcturus_engine_texture_contents(a) == data);
        CHECK_EQ(arcturus_engine_texture_bytes_per_row(a), 1024u);
        CHECK_EQ(arcturus_engine_texture_bytes_per_row(a), arcturus_engine_texture_bytes_per_row(b));
        auto* v = arcturus_engine_texture_new_view(a, fmt, 2, 0, 1, 0, 1);
        CHECK(v && arcturus_engine_texture_is_host(v));
        arcturus_engine_texture_free(a);
        CHECK_EQ(released, before);
        for (unsigned i = 0; i < 16384; i++) data[i] = uint8_t(i * 37 + i / 1024 + fmt);
        CHECK_EQ(arcturus_engine_texture_replace(b, 0, 0, 256, 64, data, 1024), 0);
        uint8_t out[16384]{};
        CHECK_EQ(arcturus_engine_texture_read(v, 0, 0, 256, 64, out, 1024), 0);
        CHECK(!memcmp(out, arcturus_engine_texture_contents(b), sizeof(out)));
        arcturus_engine_texture_free(v);
        CHECK_EQ(released, before + 1);
        arcturus_engine_texture_free(b);
    }
    arcturus_engine_close(d);
}

TEST(host_texture_shares_tight_rows_until_the_last_view_and_blit_are_done) {
    auto* d = arcturus_engine_open_fake();
    auto* q = arcturus_engine_queue_new(d);
    alignas(16384) uint8_t memory[16384]{};
    std::atomic<int> freed{0};
    const auto release = [](void* p) { static_cast<std::atomic<int>*>(p)->fetch_add(1); };
    auto* t = arcturus_engine_texture_new_host(d, memory, sizeof(memory), 80, 64, 64, 7, release, &freed);
    CHECK(t && arcturus_engine_texture_is_host(t));
    CHECK(arcturus_engine_texture_contents(t) == memory);
    CHECK_EQ(arcturus_engine_texture_bytes_per_row(t), 256u);
    auto* view = arcturus_engine_texture_new_view(t, 80, 2, 0, 1, 0, 1);
    CHECK(view && arcturus_engine_texture_is_host(view));
    arcturus_engine_texture_free(t);
    CHECK_EQ(freed.load(), 0);
    auto* other = arcturus_engine_texture_new(d, 2, 80, 64, 64, 7);
    CHECK(other && !arcturus_engine_texture_is_host(other));
    // CPU edits after import must be seen by a GPU read.
    for (size_t i = 0; i < sizeof(memory); i++) memory[i] = uint8_t(i + i / 256);
    auto* cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_blit(cb, view, 0, 0, 0, 64, 64, other, 0, 0, 0, 64, 64, 0), 0);
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
    uint8_t image[sizeof(memory)]{};
    CHECK_EQ(arcturus_engine_texture_read(other, 0, 0, 64, 64, image, 256), 0);
    CHECK(!memcmp(memory, image, sizeof(memory)));
    arcturus_engine_cb_free(cb);
    memset(memory, 0x55, sizeof(memory));
    cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_blit(cb, other, 0, 0, 0, 64, 64, view, 0, 0, 0, 64, 64, 0), 0);
    arcturus_engine_texture_free(other);
    arcturus_engine_texture_free(view);
    CHECK_EQ(freed.load(), 0);
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
    CHECK(!memcmp(memory, image, sizeof(memory)));
    arcturus_engine_cb_free(cb);
    arcturus_engine_queue_free(q);
    CHECK_EQ(freed.load(), 1);
    arcturus_engine_close(d);
}

TEST(imx582_raw_pitch_is_four_lines_and_the_view_retains_the_read_only_lease) {
    constexpr size_t n = 5008 * 3000;
    void* memory = aligned_alloc(16384, (n + 16383) & ~size_t(16383));
    CHECK(memory);
    auto* d = arcturus_engine_open_fake();
    int ro = 0, released = 0;
    auto* b = arcturus_engine_buffer_new_upload(d, memory, n, [](void* p) { ++*static_cast<int*>(p); }, &released, &ro);
    CHECK(b && ro);
    CHECK(!arcturus_engine_texture_new_buffer(b, 2, 53, 1252, 3000, 1, 0, 5008));
    CHECK(!arcturus_engine_texture_new_buffer(b, 2, 53, 5008, 751, 1, 0, 20032));
    auto* raw = arcturus_engine_texture_new_buffer(b, 2, 53, 5008, 750, 1, 0, 20032);
    CHECK(raw);
    arcturus_engine_buffer_free(b);
    CHECK_EQ(released, 0);
    arcturus_engine_texture_free(raw);
    CHECK_EQ(released, 1);
    arcturus_engine_close(d);
    free(memory);
}

TEST(upload_reader_recorded_first_but_submitted_last_uses_the_promoted_storage) {
    alignas(16384) uint8_t pages[65536];
    memset(pages, 0x11, sizeof(pages));
    constexpr size_t n = 36000;
    int ro = 0;
    std::atomic<int> released{0};
    const auto done = [](void* p) { ++*static_cast<std::atomic<int>*>(p); };
    auto* d = arcturus_engine_open_fake();
    auto* q = arcturus_engine_queue_new(d);
    auto* src = arcturus_engine_buffer_new_upload(d, pages + 8192, n, done, &released, &ro);
    auto* dst = arcturus_engine_buffer_new(d, n);
    CHECK(src && dst && ro);
    auto* rows = arcturus_engine_texture_new_buffer(src, 2, 80, 64, 64, 1, 256, 256);
    auto* img = arcturus_engine_texture_new(d, 2, 80, 64, 64, 7);
    CHECK(rows && img);
    auto* read = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_copy(read, src, 4, dst, 0, 256), 0);
    CHECK_EQ(arcturus_engine_cb_copy(read, src, 513, dst, 257, 34001), 0);
    if (rows && img)
        CHECK_EQ(arcturus_engine_cb_blit(read, rows, 0, 0, 0, 64, 64, img, 0, 0, 0, 64, 64, 0), 0);
    auto* own = arcturus_engine_buffer_upload_copy(d, src);
    auto* again = arcturus_engine_buffer_upload_copy(d, src);
    CHECK(own && again && arcturus_engine_buffer_contents(own) == arcturus_engine_buffer_contents(again));
    auto* write = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_fill(write, own, 0, n, 0x22), 0);
    arcturus_engine_cb_commit(write, nullptr, nullptr);
    arcturus_engine_cb_wait(write);
    CHECK_EQ(arcturus_engine_cb_status(write), ARCTURUS_ENGINE_COMPLETED);
    arcturus_engine_cb_free(write);
    auto* cpu = static_cast<uint8_t*>(arcturus_engine_buffer_contents(again));
    cpu[4] = 0x45;
    cpu[513] = 0x52;
    cpu[256] = 0x91;
    arcturus_engine_buffer_free(own);
    arcturus_engine_buffer_free(again);
    arcturus_engine_texture_free(rows);
    arcturus_engine_buffer_free(src);
    CHECK_EQ(released.load(), 0);
    arcturus_engine_cb_commit(read, nullptr, nullptr);
    arcturus_engine_cb_wait(read);
    CHECK_EQ(arcturus_engine_cb_status(read), ARCTURUS_ENGINE_COMPLETED);
    auto* got = static_cast<uint8_t*>(arcturus_engine_buffer_contents(dst));
    CHECK_EQ(got[0], 0x45);
    CHECK_EQ(got[255], 0x22);
    CHECK_EQ(got[256], 0);
    CHECK_EQ(got[257], 0x52);
    CHECK_EQ(got[34257], 0x22);
    uint8_t image[16384]{};
    CHECK_EQ(arcturus_engine_texture_read(img, 0, 0, 64, 64, image, 256), 0);
    CHECK_EQ(image[0], 0x91);
    CHECK_EQ(image[16383], 0x22);
    CHECK_EQ(pages[8192], 0x11);
    CHECK_EQ(pages[8192 + n], 0x11);
    arcturus_engine_cb_free(read);
    arcturus_engine_buffer_free(dst);
    arcturus_engine_texture_free(img);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
    CHECK_EQ(released.load(), 1);
}

TEST(subpage_blit_reads_original_bytes_and_writable_fallback_owns_only_the_requested_range) {
    alignas(16384) uint8_t pages[32768];
    memset(pages, 0xaa, sizeof(pages));
    uint8_t* ptr = pages + 8192;
    constexpr size_t n = 10752;
    int ro = 0;
    std::atomic<int> released{0};
    const auto done = [](void* p) { ++*static_cast<std::atomic<int>*>(p); };
    auto* d = arcturus_engine_open_fake();
    auto* q = arcturus_engine_queue_new(d);
    CHECK(!arcturus_engine_buffer_new_host(d, ptr, n, done, &released));
    auto* src = arcturus_engine_buffer_new_upload(d, ptr, n, done, &released, &ro);
    CHECK(src && ro && arcturus_engine_buffer_contents(src) == ptr);
    auto* dst = arcturus_engine_buffer_new(d, n);
    auto* cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_copy(cb, src, 0, dst, 0, n), 0);
    memset(ptr, 0x3b, n);
    auto* own = arcturus_engine_buffer_upload_copy(d, src);
    CHECK(own && arcturus_engine_buffer_contents(own) != ptr);
    CHECK_EQ(arcturus_engine_buffer_length(own), n);
    CHECK(!memcmp(arcturus_engine_buffer_contents(own), ptr, n));
    CHECK(!arcturus_engine_buffer_upload_copy(d, own));
    CHECK_EQ(arcturus_engine_cb_fill(cb, own, 0, n, 0xf1), 0);
    arcturus_engine_buffer_free(src);
    CHECK_EQ(released.load(), 0);
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
    CHECK(!memcmp(arcturus_engine_buffer_contents(dst), ptr, n));
    CHECK_EQ(static_cast<uint8_t*>(arcturus_engine_buffer_contents(own))[n - 1], 0xf1);
    CHECK_EQ(ptr[-1], 0xaa);
    CHECK_EQ(ptr[0], 0x3b);
    CHECK_EQ(ptr[n - 1], 0x3b);
    CHECK_EQ(ptr[n], 0xaa);
    arcturus_engine_cb_free(cb);
    arcturus_engine_buffer_free(dst);
    CHECK_EQ(released.load(), 0);
    arcturus_engine_buffer_free(own);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
    CHECK_EQ(released.load(), 1);
}

TEST(host_texture_rejects_layouts_without_taking_the_callers_bytes) {
    auto* d = arcturus_engine_open_fake();
    alignas(16384) uint8_t memory[32768]{};
    int freed = 0;
    auto go = [&](void* bytes, uint64_t n, unsigned fmt, unsigned w, unsigned h, unsigned usage = 1) {
        return arcturus_engine_texture_new_host(d, bytes, n, fmt, w, h, usage, [](void* p) { ++*static_cast<int*>(p); }, &freed);
    };
    for (unsigned fmt : {160, 166, 186, 253, 260, 550, 555, 0, 9999})
        CHECK(!go(memory, 16384, fmt, 64, 64));
    CHECK(!go(memory + 4096, 16384, 80, 64, 64));
    CHECK(!go(nullptr, 16384, 80, 64, 64));
    CHECK(!go(memory, 16383, 80, 64, 64));
    // Both shapes have the same tight byte count, neither has 64-byte aligned rows.
    void* padded = aligned_alloc(16384, 2605056);
    CHECK(padded);
    CHECK(!go(padded, 2605056, 10, 1080, 2400));
    CHECK(!go(padded, 2605056, 204, 1080, 2400));
    free(padded);
    CHECK(!go(memory, 32768, 80, 64, 64));
    CHECK(!go(memory, 63 * 64 * 4, 80, 63, 64));
    CHECK(!go(memory, 16384, 80, 64, 64, 8));
    CHECK(!go(memory, 0, 80, 0, 64));
    CHECK(!go(memory, UINT64_MAX, 80, UINT32_MAX, UINT32_MAX));
    CHECK_EQ(freed, 0);
    for (unsigned fmt : {10, 30, 70, 71, 80, 81, 25, 65, 115}) {
        unsigned bw, bh, cpp;
        CHECK(arcturus_engine_format_block(fmt, &bw, &bh, &cpp));
        auto* t = go(memory, 64 * 64 * cpp, fmt, 64, 64);
        CHECK(t && arcturus_engine_texture_contents(t) == memory);
        arcturus_engine_texture_free(t);
    }
    CHECK_EQ(freed, 9);
    arcturus_engine_close(d);
}

TEST(c_api_copy_and_callbacks) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    CHECK(d != nullptr);
    CHECK_EQ(arcturus_engine_gpu_id(d), ARCTURUS_ENGINE_CHIP == 635 ? 0x06030500ull : 0x06050002ull);
    arcturus_engine_buffer* a = arcturus_engine_buffer_new(d, 4096);
    arcturus_engine_buffer* b = arcturus_engine_buffer_new(d, 4096);
    CHECK_EQ(arcturus_engine_buffer_length(a), 4096ull);
    CHECK(arcturus_engine_buffer_gpu_address(a) != arcturus_engine_buffer_gpu_address(b));
    memset(arcturus_engine_buffer_contents(a), 0x3c, 4096);
    arcturus_engine_queue* q = arcturus_engine_queue_new(d);
    std::atomic<int> done{0};
    arcturus_engine_cb* cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_copy(cb, a, 0, b, 0, 4096), 0);
    // the caller lets go of the source before the GPU has run: the command buffer keeps it
    arcturus_engine_buffer_free(a);
    uint32_t observed = 99;
    CHECK(arcturus_engine_cb_observe(cb, &observed) == ARCTURUS_ENGINE_NOT_ENQUEUED);
    CHECK_EQ(observed, 0u);
    arcturus_engine_cb_commit(cb, counted, &done);
    auto afterSubmit = arcturus_engine_cb_observe(cb, &observed);
    CHECK(afterSubmit == ARCTURUS_ENGINE_SCHEDULED || afterSubmit == ARCTURUS_ENGINE_COMPLETED);
    CHECK(observed != 0);
    CHECK_EQ(observed, arcturus_engine_cb_fence(cb));
    arcturus_engine_cb_wait(cb);
    CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
    CHECK_EQ(done.load(), 1);
    CHECK(arcturus_engine_cb_observe(cb, &observed) == ARCTURUS_ENGINE_COMPLETED);
    CHECK_EQ(arcturus_engine_cb_completed_draws(cb), 0u); // copy only
    CHECK_EQ(observed, arcturus_engine_cb_fence(cb));
    CHECK_EQ(static_cast<uint8_t*>(arcturus_engine_buffer_contents(b))[4095], 0x3c);
    arcturus_engine_cb_free(cb);

    arcturus_engine_cb* bad = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_fill(bad, b, 4095, 4, 0), -1);
    CHECK(strstr(arcturus_engine_error(), "outside the buffer") != nullptr);
    arcturus_engine_cb_commit(bad, nullptr, nullptr);
    arcturus_engine_cb_wait(bad);
    CHECK(arcturus_engine_cb_status(bad) == ARCTURUS_ENGINE_ERROR);
    CHECK(arcturus_engine_cb_observe(bad, &observed) == ARCTURUS_ENGINE_ERROR);
    CHECK_EQ(arcturus_engine_cb_completed_draws(bad), 0u);
    CHECK_EQ(observed, 0u);
    arcturus_engine_cb_free(bad);

    // freed while in flight: waited for, not left dangling
    for (int i = 0; i < 20; i++) {
        arcturus_engine_cb* c = arcturus_engine_cb_new(q);
        arcturus_engine_cb_fill(c, b, 0, 4096, uint8_t(i));
        arcturus_engine_cb_commit(c, counted, &done);
        arcturus_engine_cb_free(c);
    }
    CHECK_EQ(done.load(), 21);
    arcturus_engine_buffer_free(b);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
    CHECK(arcturus_engine_open() == nullptr);      // no kernel GPU on this machine
    CHECK(arcturus_engine_chip_known(ARCTURUS_ENGINE_CHIP == 635 ? 0x06030500 : 0x06050002));  // this phone's
    CHECK(!arcturus_engine_chip_known(ARCTURUS_ENGINE_CHIP == 635 ? 0x06050002 : 0x06030500)); // the other chip's: not this build's tables
    CHECK(arcturus_engine_chip_known(0));           // a kernel that does not say
    CHECK(!arcturus_engine_chip_known(0x06060000)); // another Adreno: the tables here would hang it
    CHECK(strlen(arcturus_engine_error()) > 0);
}

namespace {
void freeItself(arcturus_engine_cb* cb, void* context) {
    arcturus_engine_cb_free(cb);   // the last reference, let go inside its own callback
    static_cast<std::atomic<int>*>(context)->fetch_add(1);
}
}  // namespace

TEST(c_api_free_inside_its_callback) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    arcturus_engine_buffer* b = arcturus_engine_buffer_new(d, 4096);
    arcturus_engine_queue* q = arcturus_engine_queue_new(d);
    std::atomic<int> done{0};
    for (int i = 0; i < 50; i++) {
        arcturus_engine_cb* c = arcturus_engine_cb_new(q);
        arcturus_engine_cb_fill(c, b, 0, 64, uint8_t(i));
        arcturus_engine_cb_commit(c, freeItself, &done);   // not freed here: the callback does it
    }
    arcturus_engine_cb* last = arcturus_engine_cb_new(q);
    arcturus_engine_cb_commit(last, nullptr, nullptr);
    arcturus_engine_cb_wait(last);   // in commit order: every one before it is done, with its callback
    arcturus_engine_cb_free(last);
    CHECK_EQ(done.load(), 50);
    arcturus_engine_queue_free(q);
    arcturus_engine_buffer_free(b);
    arcturus_engine_close(d);
}

TEST(c_api_a_deferred_buffer_freed_in_its_callback_is_safe) {
    // With deferred recording the commit runs on the Deferrer's worker thread. A refused buffer finishes in error there
    // and its completion handler frees the command buffer, on that same worker. The job counter must outlive the freed
    // buffer (it is shared), and freeing the buffer must not join the worker thread to itself. Run under ASAN this
    // catches the use-after-free; without the fix the worker read the freed buffer's counter.
    arcturus_engine_device* d = arcturus_engine_open_fake();
    arcturus_engine_queue* q = arcturus_engine_queue_new(d);
    arcturus_engine_queue_set_deferred(q, 1);
    std::atomic<int> done{0};
    for (int i = 0; i < 20; i++) {
        arcturus_engine_cb* c = arcturus_engine_cb_new(q);
        arcturus_engine_cb_fail(c, "a buffer not in the GPU's memory");   // finishes in error when the commit runs
        arcturus_engine_cb_commit(c, freeItself, &done);                  // deferred: the callback frees c on the worker
    }
    arcturus_engine_cb* last = arcturus_engine_cb_new(q);
    arcturus_engine_cb_commit(last, nullptr, nullptr);
    arcturus_engine_cb_wait(last);
    arcturus_engine_cb_free(last);
    CHECK_EQ(done.load(), 20);
    arcturus_engine_queue_set_deferred(q, 0);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
}

namespace {
// what the plug-in's command buffer does in its completion: it releases itself, and with it the last reference to
// its queue (the MTLCommandQueue an application dropped while the buffer was in flight)
struct LastHolder {
    arcturus_engine_queue* q;
    std::atomic<int> done{0};
};
void freeItselfAndItsQueue(arcturus_engine_cb* cb, void* context) {
    auto* h = static_cast<LastHolder*>(context);
    arcturus_engine_cb_free(cb);
    arcturus_engine_queue_free(h->q);
    h->done.store(1);
}
// until the queue's memory is all given back, which its destructor does on a thread of the driver's (closing the
// device waits for that destructor to be through: Gpu::QueueHold)
bool settles(arcturus_engine_device* d, uint64_t before) {
    for (int i = 0; i < 5000; i++) {
        if (arcturus_engine_device_allocated_bytes(d) == before) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}
}  // namespace

TEST(c_api_the_last_reference_to_a_queue_may_go_in_a_completion) {
    // The completion runs on the queue's own waiting thread; the queue destroyed there joined that thread to itself
    // (std::terminate). The queue now lives as long as its command buffers, and one let go of on its own thread is
    // left to end there.
    arcturus_engine_device* d = arcturus_engine_open_fake();
    arcturus_engine_buffer* b = arcturus_engine_buffer_new(d, 4096);
    const uint64_t before = arcturus_engine_device_allocated_bytes(d);
    LastHolder h;
    h.q = arcturus_engine_queue_new(d);
    arcturus_engine_cb* c = arcturus_engine_cb_new(h.q);
    CHECK_EQ(arcturus_engine_cb_fill(c, b, 0, 4096, 0x5a), 0);
    arcturus_engine_cb_commit(c, freeItselfAndItsQueue, &h);
    for (int i = 0; i < 5000 && h.done.load() == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK_EQ(h.done.load(), 1);
    CHECK(settles(d, before));
    CHECK_EQ(static_cast<uint8_t*>(arcturus_engine_buffer_contents(b))[4095], 0x5a);
    arcturus_engine_buffer_free(b);
    arcturus_engine_close(d);
}

TEST(c_api_the_last_reference_to_a_queue_may_go_in_a_deferred_refusal) {
    // With deferred recording a refused commit finishes on the Deferrer's worker, and its handler there frees the
    // command buffer and the queue; finish() then gave the buffer's slabs back to the freed queue (a use after free
    // under make asan). The unaligned copy is what takes a slab: a pass of the 2D engine with a table of its own.
    arcturus_engine_device* d = arcturus_engine_open_fake();
    arcturus_engine_buffer* b = arcturus_engine_buffer_new(d, 4096);
    const uint64_t before = arcturus_engine_device_allocated_bytes(d);
    LastHolder h;
    h.q = arcturus_engine_queue_new(d);
    arcturus_engine_queue_set_deferred(h.q, 1);
    arcturus_engine_cb* c = arcturus_engine_cb_new(h.q);
    CHECK_EQ(arcturus_engine_cb_copy(c, b, 0, b, 2048, 6), 0);
    arcturus_engine_cb_fail(c, "a buffer not in the GPU's memory");
    arcturus_engine_cb_commit(c, freeItselfAndItsQueue, &h);
    for (int i = 0; i < 5000 && h.done.load() == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK_EQ(h.done.load(), 1);
    CHECK(settles(d, before));
    arcturus_engine_buffer_free(b);
    arcturus_engine_close(d);
}

// A texture over a buffer at the caller's offset and pitch, both 64-bit: the end of its last row wrapped round past 2^64
// to a small number inside the buffer, and the texture was made over memory that is not the buffer's. Twins: the same
// texture at an offset and a pitch that fit is made, and one at the largest pitch the descriptor holds is refused only
// for the rows past the buffer, not for the pitch.
TEST(c_api_a_texture_over_a_buffer_refuses_rows_that_wrap_round) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    arcturus_engine_buffer* b = arcturus_engine_buffer_new(d, 4096);
    CHECK(arcturus_engine_texture_new_buffer(b, 2, 70, 16, 1, 1, UINT64_MAX - 63, 64) == nullptr);
    CHECK(arcturus_engine_texture_new_buffer(b, 2, 70, 16, 3, 1, 0, 1ull << 63) == nullptr);
    CHECK(arcturus_engine_texture_new_buffer(b, 2, 70, 16, 1, 1, 1ull << 32, 64) == nullptr);   // (past it without wrapping)
    arcturus_engine_texture* fits = arcturus_engine_texture_new_buffer(b, 2, 70, 16, 3, 1, 1024, 64);
    CHECK(fits != nullptr);
    if (fits != nullptr) arcturus_engine_texture_free(fits);
    arcturus_engine_buffer* big = arcturus_engine_buffer_new(d, 16u << 20);
    // a pitch of 4 MiB is past the descriptor's 22 bits (it read as 0); 4 MiB less 64 is the largest it holds
    CHECK(arcturus_engine_texture_new_buffer(big, 2, 70, 16, 2, 1, 0, 4u << 20) == nullptr);
    CHECK(strstr(arcturus_engine_error(), "at most") != nullptr);
    arcturus_engine_texture* widest = arcturus_engine_texture_new_buffer(big, 2, 70, 16, 2, 1, 0, (4u << 20) - 64);
    CHECK(widest != nullptr);
    if (widest != nullptr) arcturus_engine_texture_free(widest);
    arcturus_engine_buffer_free(big);
    arcturus_engine_buffer_free(b);
    arcturus_engine_close(d);
}

// What a copy out of a buffer's memory by the processor reads, against the buffer (the plug-in's buffer-to-texture
// copies take the offset and the strides from their caller): exactly the bytes the write reads fit at the end of the
// buffer, one more does not, and sums that pass 2^64 are refused, not wrapped round.
TEST(c_api_a_buffer_holds_the_region_a_copy_reads_or_says_not) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    arcturus_engine_buffer* b = arcturus_engine_buffer_new(d, 4096);
    arcturus_engine_texture* t = arcturus_engine_texture_new_levels(d, 2, 70, 16, 16, 1, 1);
    CHECK(t != nullptr);
    if (t != nullptr) {
        // 16 rows of 64 bytes, 128 apart: 15 * 128 + 64 = 1984 bytes
        CHECK_EQ(arcturus_engine_buffer_holds_region(b, 0, t, 16, 16, 0, 128, 0), 0);
        CHECK_EQ(arcturus_engine_buffer_holds_region(b, 4096 - 1984, t, 16, 16, 0, 128, 0), 0);
        CHECK_EQ(arcturus_engine_buffer_holds_region(b, 4096 - 1984 + 1, t, 16, 16, 0, 128, 0), -1);
        CHECK(strstr(arcturus_engine_error(), "reads past the buffer") != nullptr);
        CHECK_EQ(arcturus_engine_buffer_holds_region(b, UINT64_MAX - 63, t, 16, 1, 0, 64, 0), -1);
        CHECK_EQ(arcturus_engine_buffer_holds_region(b, 0, t, 16, 3, 0, 1ull << 63, 0), -1);
        CHECK_EQ(arcturus_engine_buffer_holds_region(b, 4096, t, 0, 0, 0, 64, 0), 0);   // (nothing read: nothing past it)
        arcturus_engine_texture_free(t);
    }
    // D images: 4 of 16 rows of 64 bytes, 1024 apart, fill the buffer exactly
    arcturus_engine_texture* v = arcturus_engine_texture_new_3d(d, 70, 16, 16, 4, 1);
    CHECK(v != nullptr);
    if (v != nullptr) {
        CHECK_EQ(arcturus_engine_buffer_holds_region(b, 0, v, 16, 16, 4, 64, 1024), 0);
        CHECK_EQ(arcturus_engine_buffer_holds_region(b, 64, v, 16, 16, 4, 64, 1024), -1);
        CHECK_EQ(arcturus_engine_buffer_holds_region(b, 0, v, 16, 16, 2, 64, UINT64_MAX), -1);
        arcturus_engine_texture_free(v);
    }
    // a block format reads rows of blocks (ETC2: 4 rows of 4 blocks of 8 bytes), PVRTC its whole level's blocks
    arcturus_engine_texture* e = arcturus_engine_texture_new_levels(d, 2, 180, 16, 16, 1, 1);
    CHECK(e != nullptr);
    if (e != nullptr) {
        CHECK_EQ(arcturus_engine_buffer_holds_region(b, 4096 - 128, e, 16, 16, 0, 32, 0), 0);
        CHECK_EQ(arcturus_engine_buffer_holds_region(b, 4096 - 127, e, 16, 16, 0, 32, 0), -1);
        arcturus_engine_texture_free(e);
    }
    arcturus_engine_texture* p = arcturus_engine_texture_new_levels(d, 2, 166, 64, 64, 1, 1);
    CHECK(p != nullptr);
    if (p != nullptr) {
        CHECK_EQ(arcturus_engine_buffer_holds_region(b, 2048, p, 64, 64, 0, 0, 0), 0);      // 16 x 16 blocks of 8 bytes
        CHECK_EQ(arcturus_engine_buffer_holds_region(b, 2049, p, 64, 64, 0, 0, 0), -1);
        arcturus_engine_texture_free(p);
    }
    arcturus_engine_buffer_free(b);
    arcturus_engine_close(d);
}

// Upload two different D32S8 images in a single encoder, move a 5x2 rectangle on both planes,
// read them back and check every padding byte. Exercise tight, unaligned and direct GPU rows.
TEST(c_api_d32s8_copies_both_planes_and_preserves_row_padding) {
    auto* gpu = arcturus_engine_open_fake();
    auto* queue = arcturus_engine_queue_new(gpu);
    constexpr unsigned n = 4 * 320;
    for (unsigned mode : {0u, 1u, 2u}) {
        auto* cb = arcturus_engine_cb_new(queue);
        auto* in = arcturus_engine_buffer_new(gpu, n);
        auto* out = arcturus_engine_buffer_new(gpu, n);
        auto* data = static_cast<uint8_t*>(arcturus_engine_buffer_contents(in));
        auto* result = static_cast<uint8_t*>(arcturus_engine_buffer_contents(out));
        std::vector<uint8_t> expected(n, 0xee);
        memset(data, 0x61, n);
        memset(result, 0xee, n);
        arcturus_engine_texture* tex[2];
        auto base = [=](unsigned k, unsigned p) { return (2 * k + p) * 320 + (mode == 1 ? 5 : 0); };
        auto pitch = [=](unsigned p) { return mode == 2 ? 64 : (p ? 8 : 32) + (mode == 1 ? 7 : 0); };
        for (int k = 1; k >= 0; k--) {
            tex[k] = arcturus_engine_texture_new(gpu, 2, 260, 8, 4, 5);
            CHECK(tex[k] != nullptr);
            for (unsigned p = 0; p < 2; ++p) {
                for (unsigned i = 0; i < 32; ++i) {
                    auto* pixel = data + base(k, p) + (i / 8) * pitch(p) + (i % 8) * (p ? 1 : 4);
                    const float z = k ? 0.5f + i / 128.0f : (i + 1) / 64.0f;
                    if (p) *pixel = uint8_t(k ? (0xc0 ^ i) : 37 * i + 11);
                    else memcpy(pixel, &z, 4);
                }
                CHECK_EQ(arcturus_engine_cb_copy_plane(cb, tex[k], 0, 0, 8, 4, in, base(k, p), pitch(p), p + 1, 1), 0);
            }
        }
        CHECK_EQ(arcturus_engine_cb_blit(cb, tex[0], 0, 1, 1, 5, 2, tex[1], 0, 2, 2, 5, 2, 0), 0);
        for (int k = 1; k >= 0; k--) {
            for (unsigned p = 0; p < 2; ++p) {
                const unsigned bytes = p ? 1 : 4;
                for (unsigned y = 0; y < 4; ++y) {
                    auto* row = expected.data() + base(k, p) + y * pitch(p);
                    memcpy(row, data + base(k, p) + y * pitch(p), 8 * bytes);
                    if (k && y >= 2) memcpy(row + 2 * bytes, data + base(0, p) + (y - 1) * pitch(p) + bytes, 5 * bytes);
                }
                CHECK_EQ(arcturus_engine_cb_copy_plane(cb, tex[k], 0, 0, 8, 4, out, base(k, p), pitch(p), p + 1, 0), 0);
            }
            arcturus_engine_texture_free(tex[k]);
        }
        arcturus_engine_buffer_free(in);
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_wait(cb);
        if (arcturus_engine_cb_status(cb) != ARCTURUS_ENGINE_COMPLETED) printf("D32S8: %s\n", arcturus_engine_cb_error(cb));
        CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
        CHECK_EQ(arcturus_engine_cb_skipped(cb, nullptr), 0u);
        CHECK_EQ(memcmp(result, expected.data(), n), 0);
        arcturus_engine_buffer_free(out);
        arcturus_engine_cb_free(cb);
    }
    arcturus_engine_queue_free(queue);
    arcturus_engine_close(gpu);
}

TEST(c_api_d32s8_rejects_wrong_aspects_and_short_rows_before_staging) {
    auto* gpu = arcturus_engine_open_fake();
    auto* q = arcturus_engine_queue_new(gpu);
    auto* cb = arcturus_engine_cb_new(q);
    auto* ds = arcturus_engine_texture_new(gpu, 2, 260, 8, 4, 5);
    auto* colour = arcturus_engine_texture_new(gpu, 2, 70, 8, 4, 5);
    auto* ms = arcturus_engine_texture_new_multisample(gpu, 260, 8, 4, 2, 4);
    auto* b = arcturus_engine_buffer_new(gpu, 128);
    arcturus_engine_cb_skip_refused(cb, 1);
    for (int upload : {0, 1}) {
        CHECK_EQ(arcturus_engine_cb_copy_plane(cb, ds, 0, 0, 8, 4, b, 0, 32, 3, upload), -1);
        CHECK_EQ(arcturus_engine_cb_copy_plane(cb, ds, 0, 0, 8, 4, b, 1, 32, 1, upload), -1);
        CHECK_EQ(arcturus_engine_cb_copy_plane(cb, ds, 0, 0, 8, 4, b, 0, 31, 1, upload), -1);
        CHECK_EQ(arcturus_engine_cb_copy_plane(cb, ds, 0, 0, 8, 4, b, 0, 7, 2, upload), -1);
        CHECK_EQ(arcturus_engine_cb_copy_plane(cb, ds, 0, 0, 8, 4, b, UINT64_MAX, 8, 2, upload), -1);
        CHECK_EQ(arcturus_engine_cb_copy_plane(cb, ds, 0, 0, 8, 4, b, 0, UINT64_MAX, 2, upload), -1);
        CHECK_EQ(arcturus_engine_cb_copy_plane(cb, ds, UINT32_MAX, 0, 8, 4, b, 0, 8, 2, upload), -1);
        CHECK_EQ(arcturus_engine_cb_copy_plane(cb, colour, 0, 0, 8, 4, b, 0, 8, 2, upload), -1);
        CHECK_EQ(arcturus_engine_cb_copy_plane(cb, ms, 0, 0, 8, 4, b, 0, 8, 2, upload), -1);
    }
    CHECK_EQ(arcturus_engine_cb_skipped(cb, nullptr), 18u);
    arcturus_engine_cb_free(cb);
    arcturus_engine_buffer_free(b);
    arcturus_engine_texture_free(ds);
    arcturus_engine_texture_free(ms);
    arcturus_engine_texture_free(colour);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(gpu);
}

// With deferred recording an indexed draw with no index buffer and a clear with no pass were refused on the caller's
// thread, into the command buffer the recording thread was recording the jobs before them into (a race under make
// tsan), and ahead of those jobs: the buffer's error was the later refusal's. Posted, they come in their order.
TEST(c_api_deferred_refusals_of_a_missing_argument_keep_their_order) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    arcturus_engine_queue* q = arcturus_engine_queue_new(d);
    arcturus_engine_queue_set_deferred(q, 1);
    arcturus_engine_texture* rt = arcturus_engine_texture_new(d, 2, 70, 64, 64, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET | 1);
    struct arcturus_engine_render_pass green = {rt, 2, 1, {0.0, 1.0, 0.0, 0.0}, {0, 0, 0, 0}, nullptr, 0, 0, 1.0, 0, 7, 0, {}, 0, nullptr, 0, 0, 0, 0, {}, {}, 0, 0, nullptr, 0, 0, 0, 0, 0, 0, 0, 0, {}, {}, 0, {}, 0};
    for (int round = 0; round < 4; round++) {
        arcturus_engine_cb* cb = arcturus_engine_cb_new(q);
        for (int i = 0; i < 16; i++) CHECK_EQ(arcturus_engine_cb_clear(cb, &green), 0);
        arcturus_engine_cb_fail(cb, "the refusal before them");
        CHECK_EQ(arcturus_engine_cb_draw_indexed(cb, nullptr, &green, nullptr, nullptr, 3, 3, 0, nullptr, 0, 1, 0, 0, nullptr, nullptr, 0, nullptr,
                                              nullptr, 0, nullptr, 0, nullptr, 0),
                 -1);
        CHECK(strstr(arcturus_engine_error(), "no index buffer") != nullptr);
        arcturus_engine_cb_clear(cb, nullptr);
        for (int i = 0; i < 4; i++) CHECK_EQ(arcturus_engine_cb_clear(cb, &green), 0);
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_wait(cb);
        CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_ERROR);
        CHECK(strcmp(arcturus_engine_cb_error(cb), "the refusal before them") == 0);
        arcturus_engine_cb_free(cb);
    }
    arcturus_engine_queue_set_deferred(q, 0);
    arcturus_engine_texture_free(rt);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
}

namespace {
// the last owner of the queue let go inside a command buffer's completion, as the plug-in does when an application
// released its MTLCommandQueue with a buffer still in flight (-[ArcturusCommandBuffer dealloc] releasing the queue
// in hm_completed, on the queue's own waiting thread): MercuryPosterExtension's std::terminate, the queue's destructor
// joining the thread it ran on, in a tree without the queue's lifetime tied to its buffers
struct LastOwner {
    arcturus_engine_queue* q;
    std::atomic<int> done{0};
};
void freeQueueToo(arcturus_engine_cb* cb, void* context) {
    auto* o = static_cast<LastOwner*>(context);
    arcturus_engine_cb_free(cb);
    arcturus_engine_queue_free(o->q);
    o->done.fetch_add(1);
}
}  // namespace

TEST(c_api_a_queue_freed_inside_its_last_buffers_callback) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    arcturus_engine_buffer* b = arcturus_engine_buffer_new(d, 4096);
    for (int round = 0; round < 20; round++) {
        LastOwner o;
        o.q = arcturus_engine_queue_new(d);
        arcturus_engine_cb* c = arcturus_engine_cb_new(o.q);
        arcturus_engine_cb_fill(c, b, 0, 64, uint8_t(round));
        arcturus_engine_cb_commit(c, freeQueueToo, &o);
        for (int spin = 0; spin < 2000 && o.done.load() == 0; spin++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK_EQ(o.done.load(), 1);
    }
    // (the queues are let go on threads of their own: give them the time to finish before the device closes)
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    arcturus_engine_buffer_free(b);
    arcturus_engine_close(d);
}

TEST(c_api_fail_ends_in_error) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    arcturus_engine_queue* q = arcturus_engine_queue_new(d);
    arcturus_engine_cb* c = arcturus_engine_cb_new(q);
    arcturus_engine_cb_fail(c, "a buffer not in the GPU's memory");
    arcturus_engine_cb_commit(c, nullptr, nullptr);
    arcturus_engine_cb_wait(c);
    CHECK(arcturus_engine_cb_status(c) == ARCTURUS_ENGINE_ERROR);
    CHECK(strstr(arcturus_engine_cb_error(c), "not in the GPU") != nullptr);
    arcturus_engine_cb_free(c);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
}

// --- libraries, compiled kernels and dispatch through the C interface -------------------------------------------

namespace {
std::vector<uint8_t> readFile(const char* path) {
    std::vector<uint8_t> bytes;
    FILE* f = fopen(path, "rb");
    if (f == nullptr) return bytes;
    uint8_t buffer[4096];
    size_t n;
    while ((n = fread(buffer, 1, sizeof buffer, f)) > 0) bytes.insert(bytes.end(), buffer, buffer + n);
    fclose(f);
    return bytes;
}
}  // namespace

TEST(reflection_separates_device_and_threadgroup_slot_zero) {
    if (!arcturus_engine_has_compiler()) return;
    auto bc = readFile("out/host/kernels/tg_arg.bc");
    CHECK(!bc.empty());
    const char expected[] = "B\t0\t1\t1\t1\t4\t4\t1\tout\tuint\nG\t0\t4\t4\tt\t1\t1\n";
    char text[sizeof expected] = {};
    CHECK_EQ(arcturus_engine_function_reflection(bc.data(), bc.size(), nullptr, 0), int(sizeof expected - 1));
    CHECK_EQ(arcturus_engine_function_reflection(bc.data(), bc.size(), text, sizeof text), int(sizeof expected - 1));
    CHECK(std::memcmp(text, expected, sizeof text) == 0);
}

TEST(apple3_limit_threadgroup_totals_include_static_and_dynamic_bytes) {
    if (!arcturus_engine_has_compiler()) return;
    auto bc = readFile("out/host/kernels/tg_arg.bc");
    CHECK(!bc.empty());
    auto* k = arcturus_engine_kernel_compile_bitcode(bc.data(), bc.size());
    CHECK(k != nullptr);
    if (!k) return;
    CHECK_EQ(arcturus_engine_kernel_threadgroup_memory(k), 256u);
    auto* d = arcturus_engine_open_fake();
    auto* q = arcturus_engine_queue_new(d);
    arcturus_engine_buffer* out[] = {arcturus_engine_buffer_new(d, 4096)};
    const unsigned groups[] = {1, 1, 1}, threads[] = {64, 1, 1};
    // The trial promises 16 KiB. The dispatch engine can encode 32 KiB.
    // A further 16 bytes fit in neither the latter budget nor its packets.
    for (unsigned extra : {16128u, 32512u, 32528u}) {
        auto* cb = arcturus_engine_cb_new(q);
        arcturus_engine_cb_set_threadgroup_length(cb, extra);
        const int result = arcturus_engine_cb_dispatch(cb, k, groups, threads, out, nullptr, 1);
        if (extra == 32528u) {
            CHECK_EQ(result, -1);
            CHECK(std::strstr(arcturus_engine_error(), "32784 bytes of threadgroup memory") != nullptr);
        } else {
            CHECK_EQ(result, 0);
            arcturus_engine_cb_commit(cb, nullptr, nullptr);
            arcturus_engine_cb_wait(cb);
            CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
        }
        arcturus_engine_cb_free(cb);
    }
    arcturus_engine_buffer_free(out[0]);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
    arcturus_engine_kernel_free(k);
}

TEST(c_api_library_and_kernel) {
    // a library that does not hold together is refused with the reason
    uint8_t garbage[64] = {'M', 'T', 'L', 'B', 1, 0, 2, 0};
    CHECK(arcturus_engine_library_open(garbage, sizeof garbage) == nullptr);
    CHECK(arcturus_engine_error()[0] != '\0');
    // a kernel from bitcode: a refusal by name without the compiler, fill_id with it
    std::vector<uint8_t> bc = readFile("out/host/kernels/fill_id.bc");
    if (!arcturus_engine_has_compiler()) {
        CHECK(arcturus_engine_kernel_compile_bitcode(garbage, sizeof garbage) == nullptr);
        CHECK(strstr(arcturus_engine_error(), "MESA_BUILD") != nullptr);
        std::printf("       (no compiler in this build: the C interface's compile and dispatch did not run)\n");
        return;
    }
    CHECK(!bc.empty());
    arcturus_engine_kernel* k = arcturus_engine_kernel_compile_bitcode(bc.data(), bc.size());
    CHECK(k != nullptr);
    if (k == nullptr) {
        std::printf("       %s\n", arcturus_engine_error());
        return;
    }
    CHECK(strcmp(arcturus_engine_kernel_name(k), "fill_id") == 0);
    CHECK_EQ(arcturus_engine_kernel_resource_count(k), 2u);
    unsigned kind = 99, index = 99, size = 99;
    CHECK_EQ(arcturus_engine_kernel_resource(k, 0, &kind, &index, &size), 0);
    CHECK_EQ(kind, unsigned(ARCTURUS_ENGINE_RESOURCE_DEVICE_BUFFER));
    CHECK_EQ(index, 0u);
    CHECK_EQ(arcturus_engine_kernel_resource(k, 1, &kind, &index, &size), 0);
    CHECK_EQ(kind, unsigned(ARCTURUS_ENGINE_RESOURCE_CONSTANT_BUFFER));
    CHECK_EQ(index, 1u);
    CHECK_EQ(size, 4u);
    CHECK_EQ(arcturus_engine_kernel_resource(k, 2, nullptr, nullptr, nullptr), -1);
    unsigned tg[3] = {7, 7, 7};
    arcturus_engine_kernel_threadgroup_size(k, tg);
    CHECK_EQ(tg[0], 0u);   // the dispatch's to choose
    CHECK_EQ(arcturus_engine_kernel_execution_width(k), 64u);
    CHECK_EQ(arcturus_engine_kernel_max_threads(k), 1024u);
    // dispatched on the fake GPU: well formed, and the kernel outlives the handle while in flight
    arcturus_engine_device* d = arcturus_engine_open_fake();
    arcturus_engine_buffer* out = arcturus_engine_buffer_new(d, 4096);
    arcturus_engine_buffer* c = arcturus_engine_buffer_new(d, 64);
    arcturus_engine_queue* q = arcturus_engine_queue_new(d);
    arcturus_engine_cb* cb = arcturus_engine_cb_new(q);
    const unsigned groups[3] = {16, 1, 1}, threads[3] = {64, 1, 1};
    arcturus_engine_buffer* one[1] = {out};
    CHECK_EQ(arcturus_engine_cb_dispatch(cb, k, groups, threads, one, nullptr, 1), -1);   // the constant buffer at 1 is missing
    CHECK(strstr(arcturus_engine_error(), "no buffer bound at index 1") != nullptr);
    arcturus_engine_cb_free(cb);
    cb = arcturus_engine_cb_new(q);
    arcturus_engine_buffer* both[2] = {out, c};
    uint64_t offsets[2] = {0, 0};
    const unsigned partial[3] = {1000, 1, 1}, empty[3] = {1, 0, 1};
    CHECK_EQ(arcturus_engine_cb_dispatch_threads(cb, k, empty, threads, nullptr, nullptr, 0, nullptr, 0, nullptr, 0), 0);
    CHECK_EQ(arcturus_engine_cb_dispatch_threads(cb, k, partial, threads, both, offsets, 2, nullptr, 0, nullptr, 0), 0);
    CHECK_EQ(arcturus_engine_cb_dispatch(cb, k, groups, threads, both, offsets, 2), 0);
    arcturus_engine_kernel_free(k);   // the command buffer keeps what the dispatch needs
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
    CHECK(arcturus_engine_cb_error(cb)[0] == 0);
    arcturus_engine_cb_free(cb);
    arcturus_engine_queue_free(q);
    arcturus_engine_buffer_free(out);
    arcturus_engine_buffer_free(c);
    arcturus_engine_close(d);
}

// --- textures and samplers through C -------------------------------------------------------------------------------------

TEST(c_api_color_trace_describes_the_bound_view_without_readback) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    arcturus_engine_texture* mask = arcturus_engine_texture_new(d, 2, 10, 16, 8, 1);
    arcturus_engine_texture* rgb = arcturus_engine_texture_new(d, 2, 71, 3, 5, 1);
    arcturus_engine_texture* half = arcturus_engine_texture_new(d, 2, 115, 64, 64, 4);
    char text[96];
    CHECK(mask && rgb && half);
    if (mask && rgb && half) {
        arcturus_engine_texture_color_info(mask, text, sizeof(text));
        CHECK(std::strcmp(text, "16x8/10:R8Unorm/rgb1") == 0);   // no alpha: sample one
        arcturus_engine_texture_color_info(rgb, text, sizeof(text));
        CHECK(std::strcmp(text, "3x5/71:RGBA8Unorm_sRGB/rgba+srgb") == 0);
        arcturus_engine_texture_color_info(half, text, sizeof(text));
        CHECK(std::strcmp(text, "64x64/115:RGBA16Float/rgba") == 0);
        arcturus_engine_texture* view = arcturus_engine_texture_new_swizzled(rgb, 4, 3, 2, 0);
        CHECK(view != nullptr);
        if (view) {
            arcturus_engine_texture_color_info(view, text, sizeof(text));
            CHECK(std::strcmp(text, "3x5/71:RGBA8Unorm_sRGB/bgr0+srgb") == 0);
            arcturus_engine_texture_free(view);
        }
        char shortText[] = "....";
        arcturus_engine_texture_color_info(rgb, shortText, 3);
        CHECK(shortText[2] == 0 && shortText[3] == '.');
    }
    arcturus_engine_texture_free(mask);
    arcturus_engine_texture_free(rgb);
    arcturus_engine_texture_free(half);
    arcturus_engine_close(d);
}

TEST(c_api_texture_replace_and_read_convert_the_stride) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    // a 100 x 7 RGBA8Unorm (70), read and write: the GPU's rows are 512 bytes
    arcturus_engine_texture* t = arcturus_engine_texture_new(d, 2, 70, 100, 7, 3);
    CHECK(t != nullptr);
    if (t == nullptr) {
        std::printf("       %s\n", arcturus_engine_error());
        arcturus_engine_close(d);
        return;
    }
    CHECK_EQ(arcturus_engine_texture_width(t), 100u);
    CHECK_EQ(arcturus_engine_texture_height(t), 7u);
    CHECK_EQ(arcturus_engine_texture_format(t), 70u);
    CHECK_EQ(arcturus_engine_texture_type(t), 2u);
    CHECK_EQ(arcturus_engine_texture_usage(t), 3u);
    CHECK_EQ(arcturus_engine_texture_bytes_per_row(t), 512ull);
    CHECK_EQ(arcturus_engine_texture_bytes_per_pixel(t), 4u);   // not the pitch over the width: 512 / 100 is 5
    unsigned bw = 0, bh = 0, bb = 0;
    CHECK_EQ(arcturus_engine_format_block(212, &bw, &bh, &bb), 1);   // ASTC_8x8_LDR: 8 x 8 texels in 16 bytes
    CHECK(bw == 8 && bh == 8 && bb == 16);
    CHECK_EQ(arcturus_engine_format_block(70, &bw, &bh, &bb), 1);    // RGBA8Unorm: one texel in 4
    CHECK(bw == 1 && bh == 1 && bb == 4);
    CHECK_EQ(arcturus_engine_format_block(3, &bw, &bh, &bb), 0);
    arcturus_engine_texture* r8 = arcturus_engine_texture_new(d, 2, 10, 3, 2, 1);   // R8Unorm, 3 wide: a 64-byte row
    CHECK(r8 != nullptr);
    if (r8 != nullptr) {
        CHECK_EQ(arcturus_engine_texture_bytes_per_pixel(r8), 1u);
        arcturus_engine_texture_free(r8);
    }
    CHECK(arcturus_engine_texture_gpu_address(t) != 0);
    CHECK_EQ(arcturus_engine_texture_gpu_address(t) % 64, 0ull);
    CHECK(arcturus_engine_texture_contents(t) != nullptr);
    // rows 480 bytes apart in, 416 apart out, 400 bytes of pixels each: what went in comes out
    std::vector<uint8_t> in(480 * 7), out(416 * 7, 0);
    for (size_t i = 0; i < in.size(); i++) in[i] = uint8_t(i * 7 + 3);
    CHECK_EQ(arcturus_engine_texture_replace(t, 0, 0, 100, 7, in.data(), 480), 0);
    CHECK_EQ(static_cast<const uint8_t*>(arcturus_engine_texture_contents(t))[512 * 4 + 17], in[480 * 4 + 17]);
    CHECK_EQ(arcturus_engine_texture_read(t, 0, 0, 100, 7, out.data(), 416), 0);
    bool same = true;
    for (int y = 0; y < 7; y++) same = same && memcmp(&out[416 * y], &in[480 * y], 400) == 0;
    CHECK(same);
    // the refusals, with their reasons
    CHECK_EQ(arcturus_engine_texture_replace(t, 96, 0, 5, 1, in.data(), 480), -1);
    CHECK(strstr(arcturus_engine_error(), "region 5 x 1 at (96, 0) lies outside the 100 x 7 texture") != nullptr);
    CHECK_EQ(arcturus_engine_texture_read(t, 0, 0, 100, 7, out.data(), 399), -1);
    CHECK(strstr(arcturus_engine_error(), "bytesPerRow 399 is shorter than a row of 100 pixels (400 bytes)") != nullptr);
    arcturus_engine_texture_free(t);
    CHECK(arcturus_engine_texture_new(d, 6, 70, 4, 4, 1) == nullptr);   // a cube array of one face
    CHECK(strstr(arcturus_engine_error(), "a cube array of 4 x 4 with 1 faces: square faces, 6 a cube") != nullptr);
    CHECK(arcturus_engine_texture_new(d, 8, 70, 4, 4, 1) == nullptr);   // past MTLTextureType
    CHECK(strstr(arcturus_engine_error(), "MTLTextureType is 0 to 7") != nullptr);
    auto* packed = arcturus_engine_texture_new(d, 2, 93, 4, 4, 1);   // RGB9E5Float
    CHECK(packed != nullptr);
    arcturus_engine_texture_free(packed);
    CHECK(arcturus_engine_texture_new(d, 2, 65535, 4, 4, 1) == nullptr);
    CHECK(strstr(arcturus_engine_error(), "pixel format 65535: not one of the formats served") != nullptr);
    CHECK(arcturus_engine_texture_new(d, 2, 70, 0, 4, 1) == nullptr);
    CHECK(strstr(arcturus_engine_error(), "each side is 1 to 32767") != nullptr);
    // the sampler: Metal's defaults encode to Gallium's words; a mode not served is NULL with the reason
    struct arcturus_engine_sampler_desc sd = {};
    sd.normalized_coordinates = 1;
    sd.lod_max_clamp = 3.4028235e38f;
    sd.max_anisotropy = 1;
    arcturus_engine_sampler* s = arcturus_engine_sampler_new(d, &sd);
    CHECK(s != nullptr);
    if (s != nullptr) {
        const uint32_t* w = arcturus_engine_sampler_words(s);
        CHECK_EQ(w[0], 0x920u);
        CHECK_EQ(w[1], 0x000fff40u);
        CHECK_EQ(w[2], 0u);
        CHECK_EQ(w[3], 0u);
        arcturus_engine_sampler_free(s);
    }
    sd.min_filter = sd.mag_filter = 1;
    sd.normalized_coordinates = 0;
    s = arcturus_engine_sampler_new(d, &sd);
    CHECK(s != nullptr);
    if (s != nullptr) {
        CHECK_EQ(arcturus_engine_sampler_words(s)[0], 0x92au);
        CHECK_EQ(arcturus_engine_sampler_words(s)[1], 0x000fff60u);
        CHECK_EQ(arcturus_engine_sampler_words(s)[2], 0x20u);
        arcturus_engine_sampler_free(s);
    }
    sd.max_anisotropy = 17;
    CHECK(arcturus_engine_sampler_new(d, &sd) == nullptr);
    CHECK(strstr(arcturus_engine_error(), "sampler anisotropy 17: MTLSamplerDescriptor.maxAnisotropy is 1 to 16") != nullptr);
    sd.max_anisotropy = 1;
    sd.compare_function = 9;
    CHECK(arcturus_engine_sampler_new(d, &sd) == nullptr);
    CHECK(strstr(arcturus_engine_error(), "sampler compare function 9: MTLCompareFunction is 0 to 7") != nullptr);
    arcturus_engine_close(d);
}

TEST(c_api_lod_ranges_are_per_binding_and_preserve_the_sampler_and_resource_id) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    arcturus_engine_sampler_desc sd = {};
    sd.min_filter = sd.mag_filter = sd.mip_filter = 1;
    sd.normalized_coordinates = 1;
    sd.max_anisotropy = 1;
    sd.lod_min_clamp = 2.0f;
    sd.lod_max_clamp = 3.0f;
    sd.compare_function = 3;
    sd.s_address = 5;
    sd.border_color = 2;
    auto* s = arcturus_engine_sampler_new(d, &sd);
    CHECK(s);
    if (s) {
        const uint64_t id = arcturus_engine_sampler_resource_id(s);
        uint32_t before[4];
        memcpy(before, arcturus_engine_sampler_words(s), sizeof(before));
        CHECK(id != 0);
        CHECK_EQ(before[1] & 0xffffff00u, 0x20030000u);
        auto* near = arcturus_engine_sampler_with_lod(s, 0, 1);
        auto* far = arcturus_engine_sampler_with_lod(s, 1.5f, 3.4028235e38f);
        CHECK(near && far);
        CHECK(arcturus_engine_sampler_with_lod(s, 2, 1) == nullptr);
        CHECK(arcturus_engine_sampler_with_lod(s, -1, 2) == nullptr);
        CHECK(arcturus_engine_sampler_with_lod(s, 0, NAN) == nullptr);
        CHECK(arcturus_engine_sampler_with_lod(nullptr, 0, 1) == nullptr);
        CHECK_EQ(arcturus_engine_sampler_resource_id(s), id);
        CHECK(memcmp(before, arcturus_engine_sampler_words(s), sizeof(before)) == 0);
        arcturus_engine_sampler_free(s);
        if (near && far) {
            for (auto* b : {near, far}) {
                CHECK_EQ(arcturus_engine_sampler_resource_id(b), 0u);
                const uint32_t* w = arcturus_engine_sampler_words(b);
                CHECK_EQ(w[0], before[0]);
                CHECK_EQ(w[1] & 0xffu, before[1] & 0xffu);
                CHECK_EQ(w[1] & 0xffffff00u, b == near ? 0x00010000u : 0x180fff00u);
                CHECK_EQ(w[2], before[2]);
                CHECK_EQ(w[3], before[3]);
            }
        }
        arcturus_engine_sampler_free(near);
        arcturus_engine_sampler_free(far);
    }
    arcturus_engine_close(d);
}

TEST(c_api_texture_dispatch) {
    std::vector<uint8_t> bc = readFile("out/host/kernels/tex_copy.bc");
    if (!arcturus_engine_has_compiler()) {
        std::printf("       (no compiler in this build: the C interface's texture dispatch did not run)\n");
        return;
    }
    CHECK(!bc.empty());
    arcturus_engine_kernel* k = arcturus_engine_kernel_compile_bitcode(bc.data(), bc.size());
    CHECK(k != nullptr);
    if (k == nullptr) {
        std::printf("       %s\n", arcturus_engine_error());
        return;
    }
    // tex_copy's resources: in, a texture at 1 read as uint; out, an image at 0 written as uint; both 2D
    CHECK_EQ(arcturus_engine_kernel_resource_count(k), 2u);
    unsigned kind = 99, index = 99, type = 99, element = 99, access = 99;
    CHECK_EQ(arcturus_engine_kernel_resource(k, 0, &kind, &index, nullptr), 0);
    CHECK_EQ(kind, unsigned(ARCTURUS_ENGINE_RESOURCE_TEXTURE));
    CHECK_EQ(index, 1u);
    CHECK_EQ(arcturus_engine_kernel_resource_texture(k, 0, &type, &element, &access), 0);
    CHECK_EQ(type, 2u);
    CHECK_EQ(element, 1u);
    CHECK_EQ(access, 1u);
    CHECK_EQ(arcturus_engine_kernel_resource(k, 1, &kind, &index, nullptr), 0);
    CHECK_EQ(kind, unsigned(ARCTURUS_ENGINE_RESOURCE_IMAGE));
    CHECK_EQ(index, 0u);
    CHECK_EQ(arcturus_engine_kernel_resource_texture(k, 1, &type, &element, &access), 0);
    CHECK_EQ(type, 2u);
    CHECK_EQ(element, 1u);
    CHECK_EQ(access, 2u);
    CHECK_EQ(arcturus_engine_kernel_resource_texture(k, 2, &type, &element, &access), -1);
    // ... and -1 for a buffer: fill_id's two resources
    std::vector<uint8_t> fill = readFile("out/host/kernels/fill_id.bc");
    arcturus_engine_kernel* fk = arcturus_engine_kernel_compile_bitcode(fill.data(), fill.size());
    CHECK(fk != nullptr);
    if (fk != nullptr) {
        CHECK_EQ(arcturus_engine_kernel_resource_texture(fk, 0, &type, &element, &access), -1);
        CHECK_EQ(arcturus_engine_kernel_resource_texture(fk, 1, &type, &element, &access), -1);
        arcturus_engine_kernel_free(fk);
    }
    // the dispatch: two 64 x 32 R32Uint (53) textures, out at index 0 (write), in at index 1 (read)
    arcturus_engine_device* d = arcturus_engine_open_fake();
    arcturus_engine_texture* out = arcturus_engine_texture_new(d, 2, 53, 64, 32, 2);
    arcturus_engine_texture* in = arcturus_engine_texture_new(d, 2, 53, 64, 32, 1);
    CHECK(out != nullptr && in != nullptr);
    arcturus_engine_queue* q = arcturus_engine_queue_new(d);
    const unsigned groups[3] = {8, 4, 1}, threads[3] = {8, 8, 1};
    arcturus_engine_cb* cb = arcturus_engine_cb_new(q);
    arcturus_engine_texture* one[1] = {out};
    // (nothing at index 1, which is only sampled: the queue's null texture is read there)
    CHECK_EQ(arcturus_engine_cb_dispatch2(cb, k, groups, threads, nullptr, nullptr, 0, one, 1, nullptr, 0), 0);
    arcturus_engine_cb_free(cb);
    cb = arcturus_engine_cb_new(q);
    arcturus_engine_texture* two[2] = {out, nullptr};
    CHECK_EQ(arcturus_engine_cb_dispatch2(cb, k, groups, threads, nullptr, nullptr, 0, two, 2, nullptr, 0), 0);
    arcturus_engine_cb_free(cb);
    cb = arcturus_engine_cb_new(q);
    arcturus_engine_texture* swapped[2] = {in, out};   // in has no write usage, and the kernel writes index 0
    CHECK_EQ(arcturus_engine_cb_dispatch2(cb, k, groups, threads, nullptr, nullptr, 0, swapped, 2, nullptr, 0), -1);
    CHECK(strstr(arcturus_engine_error(), "texture 0 was made without shader-write usage; tex_copy writes it") != nullptr);
    arcturus_engine_cb_free(cb);
    cb = arcturus_engine_cb_new(q);
    arcturus_engine_texture* both[2] = {out, in};
    CHECK_EQ(arcturus_engine_cb_dispatch2(cb, k, groups, threads, nullptr, nullptr, 0, both, 2, nullptr, 0), 0);
    arcturus_engine_texture_free(in);    // the command buffer keeps the textures' memory
    arcturus_engine_kernel_free(k);
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
    CHECK(arcturus_engine_cb_error(cb)[0] == 0);
    arcturus_engine_cb_free(cb);
    arcturus_engine_texture_free(out);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
}

// --- programs and draws through C ------------------------------------------------------------------------------------------

TEST(c_api_device_vector_refusal_preserves_the_clear_and_later_draw) {
    if (!arcturus_engine_has_compiler()) return;
    auto vs = readFile("out/host/kernels/tri_flat_vs.bc");
    auto fs = readFile("out/host/kernels/tri_dbuf_fs.bc");   // device const float4*
    auto* p = arcturus_engine_program_new_bitcode(vs.data(), vs.size(), fs.data(), fs.size(), 70);
    CHECK(p != nullptr);
    if (!p) return;
    auto* d = arcturus_engine_open_fake();
    auto* q = arcturus_engine_queue_new(d);
    auto* b = arcturus_engine_buffer_new(d, 256);
    auto* rt = arcturus_engine_texture_new(d, 2, 70, 16, 16, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET);
    CHECK(q && b && rt);
    uint64_t aligned = 16, odd = 4;
    CHECK_EQ(arcturus_engine_program_check_offsets(p, 1, &b, &aligned, 1), 0);
    CHECK_EQ(arcturus_engine_program_check_offsets(p, 0, &b, &odd, 1), 0);
    for (bool skip : {false, true}) {
        auto* cb = arcturus_engine_cb_new(q);
        arcturus_engine_cb_skip_refused(cb, skip);
        CHECK_EQ(arcturus_engine_program_check_offsets(p, 1, &b, &odd, 1), -1);
        CHECK(std::strstr(arcturus_engine_error(), "device float4 buffer 0 offset 4 requires 16-byte alignment"));
        arcturus_engine_cb_refuse(cb, arcturus_engine_error());
        if (skip) {
            CHECK_EQ(arcturus_engine_cb_skipped(cb, nullptr), 1u);
            CHECK_EQ(arcturus_engine_cb_error(cb)[0], 0);
            arcturus_engine_render_pass pass{};
            pass.color0 = rt;
            pass.load_action = 2;
            pass.store_action = 1;
            pass.clear_color[0] = pass.clear_color[3] = 1;
            CHECK_EQ(arcturus_engine_cb_clear(cb, &pass), 0);
            pass.load_action = 1;
            CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, nullptr, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, &b, &aligned, 1), 0);
        }
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_wait(cb);
        CHECK_EQ(arcturus_engine_cb_status(cb), skip ? ARCTURUS_ENGINE_COMPLETED : ARCTURUS_ENGINE_ERROR);
        if (skip) {
            // The fake executes the clear and checks draw packets. Pixel shading is tested on the device.
            const auto* px = static_cast<const uint8_t*>(arcturus_engine_texture_contents(rt)) + 8 * 4;
            CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0 && px[3] == 255);
        }
        arcturus_engine_cb_free(cb);
    }
    arcturus_engine_texture_free(rt);
    arcturus_engine_buffer_free(b);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
    arcturus_engine_program_free(p);
}

// The pass-log selection belongs to exactly one draw. Deferred
// recording must preserve the original order and unnamed draws.
TEST(c_api_pass_log_keeps_selection_with_its_draw) {
    if (!arcturus_engine_has_compiler()) return;
    auto vs = readFile("out/host/kernels/tri_flat_vs.bc"), fs = readFile("out/host/kernels/tri_flat_fs.bc");
    auto* p = arcturus_engine_program_new_bitcode(vs.data(), vs.size(), fs.data(), fs.size(), 70);
    CHECK(p);
    if (!p) return;
    auto* d = arcturus_engine_open_fake();
    arcturus_engine_render_pass pass{};
    pass.color0 = arcturus_engine_texture_new(d, 2, 70, 64, 64, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET);
    pass.load_action = pass.store_action = 1;
    for (int deferred : {0, 1}) {
        auto* q = arcturus_engine_queue_new(d);
        arcturus_engine_queue_set_deferred(q, deferred);
        auto* cb = arcturus_engine_cb_new(q);
        arcturus_engine_cb_enable_pass_log(cb, 64, 64);
        arcturus_engine_cb_set_gmem(cb, deferred);
        auto draw = [&] {
            CHECK_EQ(arcturus_engine_cb_draw3(cb, p, &pass, nullptr, nullptr, 3, 0, 3, 1, 0, nullptr, nullptr, 0,
                                              nullptr, nullptr, 0, nullptr, 0, nullptr, 0), 0);
        };
        arcturus_engine_cb_note_selection(cb, 137, 4, 'Q');
        draw();
        draw();
        arcturus_engine_cb_note_selection(cb, 137, 4, 'H');
        draw();
        arcturus_engine_cb_note_selection(cb, 137, 5, '\n');
        draw();
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_wait(cb);
        CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
        std::string log;
        arcturus_engine_cb_log_passes(cb, 0, 0, [](const char* s, void* ctx) {
            static_cast<std::string*>(ctx)->append(s);
            return 1;
        }, &log);
        const auto queued = log.find("@137.4Q"), hit = log.find("@137.4H");
        CHECK(queued < hit && hit != std::string::npos);
        CHECK(log.find('@', queued + 1) == hit && log.find('@', hit + 1) == std::string::npos);
        CHECK(log.find('\n') == std::string::npos);
        arcturus_engine_cb_free(cb);
        arcturus_engine_queue_free(q);
    }
    arcturus_engine_texture_free(pass.color0);
    arcturus_engine_program_free(p);
    arcturus_engine_close(d);
}

TEST(c_api_program_and_draw) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    // a render target through C: usage bit 4 (ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET) alone and with read; a bit above it refused
    arcturus_engine_texture* rt = arcturus_engine_texture_new(d, 2, 70, 64, 64, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET | 1);
    CHECK(rt != nullptr);
    CHECK_EQ(arcturus_engine_texture_usage(rt), 5u);
    arcturus_engine_texture* rtOnly = arcturus_engine_texture_new(d, 2, 70, 64, 64, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET);
    CHECK(rtOnly != nullptr);
    arcturus_engine_texture_free(rtOnly);
    CHECK(arcturus_engine_texture_new(d, 2, 70, 64, 64, 8) == nullptr);
    CHECK(strstr(arcturus_engine_error(), "texture usage 8 has bits other than shader read (1), shader write (2) and render target (4)") != nullptr);
    std::vector<uint8_t> vsBc = readFile("out/host/kernels/tri_flat_vs.bc"), fsBc = readFile("out/host/kernels/tri_flat_fs.bc");
    uint8_t garbage[64] = {'B', 'C', 0xc0, 0xde};
    if (!arcturus_engine_has_compiler()) {
        // without the compiler, a program is a refusal by name, whatever the bytes
        CHECK(arcturus_engine_program_new_bitcode(garbage, sizeof garbage, garbage, sizeof garbage, 70) == nullptr);
        CHECK(strstr(arcturus_engine_error(), "no compiler in this build") != nullptr);
        std::printf("       (no compiler in this build: the C interface's program and draw did not run)\n");
        arcturus_engine_texture_free(rt);
        arcturus_engine_close(d);
        return;
    }
    CHECK(!vsBc.empty() && !fsBc.empty());
    // the program: tri_flat's two stages linked for RGBA8Unorm (70); its name and its empty resource tables
    arcturus_engine_program* p = arcturus_engine_program_new_bitcode(vsBc.data(), vsBc.size(), fsBc.data(), fsBc.size(), 70);
    CHECK(p != nullptr);
    if (p == nullptr) {
        std::printf("       %s\n", arcturus_engine_error());
        arcturus_engine_texture_free(rt);
        arcturus_engine_close(d);
        return;
    }
    CHECK(strcmp(arcturus_engine_program_name(p), "tri_flat_vs+tri_flat_fs") == 0);
    CHECK_EQ(arcturus_engine_program_resource_count(p, 0), 0u);
    CHECK_EQ(arcturus_engine_program_resource_count(p, 1), 0u);
    CHECK_EQ(arcturus_engine_program_resource_count(p, 2), 0u);
    char state[128];
    arcturus_engine_program_color_info(p, 0, state, sizeof(state));
    CHECK(std::strstr(state, "fb=0 mask=f blend=0 rgb=0:1,0 a=0:1,0 fetch=0") != nullptr);
    CHECK_EQ(arcturus_engine_program_color_reads(p), 0u);
    // A fetch of colour 0 through internal slot 0. The shader's fbRead is shared by all its outputs.
    auto fbBc = readFile("out/host/kernels/tri_fb_fs.bc");
    auto* fb = arcturus_engine_program_new_bitcode(vsBc.data(), vsBc.size(), fbBc.data(), fbBc.size(), 70);
    CHECK(fb != nullptr);
    if (fb != nullptr) {
        CHECK_EQ(arcturus_engine_program_color_reads(fb), 1u);
        arcturus_engine_program_color_info(fb, 0, state, sizeof(state));
        CHECK(std::strstr(state, "fb=1 ") && std::strstr(state, "fetch=1"));
        arcturus_engine_program_color_info(fb, 1, state, sizeof(state));
        CHECK(std::strstr(state, "fb=1 ") && std::strstr(state, "fetch=0"));
        arcturus_engine_program_free(fb);
    }
    CHECK_EQ(arcturus_engine_program_set_blend_at(p, 1, 1, 0, 2, 1, 5, 4, 7, 0x9), 0);
    arcturus_engine_program_color_info(p, 1, state, sizeof(state));
    CHECK(std::strstr(state, "fb=0 mask=9 blend=1 rgb=0:1,5 a=2:4,7") != nullptr);
    CHECK_EQ(arcturus_engine_program_set_blend_at(p, 1, 0, 0, 0, 1, 0, 1, 0, 0xf), 0);
    arcturus_engine_program_color_info(p, 8, state, sizeof(state));
    CHECK(state[0] == 0);
    CHECK_EQ(arcturus_engine_program_resource(p, 0, 0, nullptr, nullptr, nullptr), -1);
    CHECK_EQ(arcturus_engine_program_resource(p, 7, 0, nullptr, nullptr, nullptr), -1);
    // the refusals of a program: the wrong format class, a kernel where a stage is wanted, garbage
    CHECK(arcturus_engine_program_new_bitcode(vsBc.data(), vsBc.size(), fsBc.data(), fsBc.size(), 53) == nullptr);   // R32Uint
    CHECK(strcmp(arcturus_engine_error(), "the fragment stage tri_flat_fs returns floats into R32Uint, which holds integers") == 0);
    std::vector<uint8_t> kernel = readFile("out/host/kernels/fill_id.bc");
    CHECK(arcturus_engine_program_new_bitcode(kernel.data(), kernel.size(), fsBc.data(), fsBc.size(), 70) == nullptr);
    CHECK(strcmp(arcturus_engine_error(), "fill_id is a kernel: use compileAir") == 0);
    CHECK(arcturus_engine_program_new_bitcode(fsBc.data(), fsBc.size(), vsBc.data(), vsBc.size(), 70) == nullptr);   // swapped
    CHECK(strcmp(arcturus_engine_error(), "tri_flat_fs is not a vertex stage") == 0);
    CHECK(arcturus_engine_program_new_bitcode(garbage, sizeof garbage, fsBc.data(), fsBc.size(), 70) == nullptr);
    CHECK(arcturus_engine_error()[0] != '\0');
    // one draw: the whole target (NULL viewport and scissor), triangles (3), vertices 0..3, one instance, no buffers
    arcturus_engine_queue* q = arcturus_engine_queue_new(d);
    struct arcturus_engine_render_pass pass = {rt, 1, 1, {0, 0, 0, 0}, {0, 0, 0, 0}, nullptr, 0, 0, 1.0, 0, 7, 0, {}, 0, nullptr, 0, 0, 0, 0, {}, {}, 0, 0, nullptr, 0, 0, 0, 0, 0, 0, 0, 0, {}, {}, 0, {}, 0};
    arcturus_engine_cb* cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, nullptr, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), 0);
    arcturus_engine_program_free(p);   // the command buffer keeps what the draw needs
    CHECK_EQ(arcturus_engine_cb_completed_draws(cb), 0u);
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK_EQ(arcturus_engine_cb_completed_draws(cb), 1u);
    CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
    CHECK(arcturus_engine_cb_error(cb)[0] == 0);
    arcturus_engine_cb_free(cb);
    // and with a viewport and a scissor given, the second triangle, a strip
    p = arcturus_engine_program_new_bitcode(vsBc.data(), vsBc.size(), fsBc.data(), fsBc.size(), 70);
    CHECK(p != nullptr);
    struct arcturus_engine_viewport vp = {0, 0, 32, 64, 0, 1};
    struct arcturus_engine_scissor sc = {0, 0, 32, 64};
    cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, &vp, &sc, 4, 3, 3, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), 0);
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
    arcturus_engine_cb_free(cb);
    // a Clear through C: with a draw (the pass's first) and without one; the fake carries the fill out, so the bytes are
    // the colour where a canary was. And the refusal of a pass without a draw that does not clear
    {
        uint8_t* bytes = static_cast<uint8_t*>(arcturus_engine_texture_contents(rt));
        const uint64_t pitch = arcturus_engine_texture_bytes_per_row(rt);
        auto everywhere = [&](uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
            for (uint32_t y = 0; y < 64; y++)
                for (uint32_t x = 0; x < 64; x++) {
                    const uint8_t* px = bytes + y * pitch + x * 4;
                    if (px[0] != r || px[1] != g || px[2] != b || px[3] != a) return false;
                }
            return true;
        };
        memset(bytes, 0xa5, pitch * 64);
        struct arcturus_engine_render_pass clear = {rt, 2, 1, {1.0, 0.0, 0.5, 1.0}, {0, 0, 0, 0}, nullptr, 0, 0, 1.0, 0, 7, 0, {}, 0, nullptr, 0, 0, 0, 0, {}, {}, 0, 0, nullptr, 0, 0, 0, 0, 0, 0, 0, 0, {}, {}, 0, {}, 0};
        cb = arcturus_engine_cb_new(q);
        CHECK_EQ(arcturus_engine_cb_draw(cb, p, &clear, nullptr, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), 0);
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_wait(cb);
        CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
        CHECK(everywhere(255, 0, 128, 255));
        arcturus_engine_cb_free(cb);
        memset(bytes, 0xa5, pitch * 64);
        struct arcturus_engine_render_pass green = {rt, 2, 1, {0.0, 1.0, 0.0, 0.0}, {0, 0, 0, 0}, nullptr, 0, 0, 1.0, 0, 7, 0, {}, 0, nullptr, 0, 0, 0, 0, {}, {}, 0, 0, nullptr, 0, 0, 0, 0, 0, 0, 0, 0, {}, {}, 0, {}, 0};
        cb = arcturus_engine_cb_new(q);
        CHECK_EQ(arcturus_engine_cb_clear(cb, &green), 0);
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_wait(cb);
        CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
        CHECK(everywhere(0, 255, 0, 0));
        arcturus_engine_cb_free(cb);
        // blending through C: the program's setter and the pass's blend colour reach the registers; the fake runs the draw
        // (it cannot blend, so the bytes stay the clear's: the phone measures the blend)
        arcturus_engine_program_set_blend(p, 1, 0, 0, 11, 0, 1, 0, 0xf);   // rgb BlendColor * src + 0, alpha One
        struct arcturus_engine_render_pass blended = {rt, 1, 1, {0, 0, 0, 0}, {0.25f, 0.5f, 0.75f, 1.0f}, nullptr, 0, 0, 1.0, 0, 7, 0, {}, 0, nullptr, 0, 0, 0, 0, {}, {}, 0, 0, nullptr, 0, 0, 0, 0, 0, 0, 0, 0, {}, {}, 0, {}, 0};
        cb = arcturus_engine_cb_new(q);
        CHECK_EQ(arcturus_engine_cb_draw(cb, p, &blended, nullptr, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), 0);
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_wait(cb);
        CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
        arcturus_engine_cb_free(cb);
        arcturus_engine_program_set_blend(p, 1, 0, 0, 15, 0, 1, 0, 0xf);   // Source1Color of a stage with no second colour: refused at the draw
        cb = arcturus_engine_cb_new(q);
        CHECK_EQ(arcturus_engine_cb_draw(cb, p, &blended, nullptr, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), -1);
        CHECK(strstr(arcturus_engine_error(), "blend factor 15 reads a second source colour, and") != nullptr);
        arcturus_engine_cb_free(cb);
        arcturus_engine_program_set_blend(p, 0, 0, 0, 1, 0, 1, 0, 0xf);    // back to Metal's default for what follows
        cb = arcturus_engine_cb_new(q);
        CHECK_EQ(arcturus_engine_cb_clear(cb, &pass), -1);
        CHECK(strcmp(arcturus_engine_error(), "a pass without a draw and with load action 1: only a Clear writes anything then") == 0);
        arcturus_engine_cb_free(cb);
    }
    // the refusals of a draw, each on its sentence, each on a fresh command buffer (a command buffer keeps its first error)
    cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, nullptr, nullptr, 3, 0, 0, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), -1);
    CHECK(strcmp(arcturus_engine_error(), "a draw of 0 vertices") == 0);
    arcturus_engine_cb_free(cb);
    cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, nullptr, nullptr, 7, 0, 2, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), -1);   // no such primitive
    CHECK(strcmp(arcturus_engine_error(), "primitive 7: MTLPrimitiveType is Point (0), Line (1), LineStrip (2), Triangle (3) or TriangleStrip (4)") == 0);
    arcturus_engine_cb_free(cb);
    cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, nullptr, nullptr, 3, 0, 3, 0, nullptr, nullptr, 0, nullptr, nullptr, 0), -1);
    CHECK(strcmp(arcturus_engine_error(), "a draw of 0 instances") == 0);
    arcturus_engine_cb_free(cb);
    // a buffer bound at an index neither stage reads is ignored, as Metal ignores it: the draw completes
    arcturus_engine_buffer* b = arcturus_engine_buffer_new(d, 64);
    arcturus_engine_buffer* one[1] = {b};
    cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, nullptr, nullptr, 3, 0, 3, 1, one, nullptr, 1, nullptr, nullptr, 0), 0);
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
    arcturus_engine_cb_free(cb);
    // a fragment stage reading `constant float4& c [[buffer(0)]]` (tri_cflat_fs): refused by name with nothing bound there,
    // drawn with the buffer bound, which the command buffer keeps alive although the caller frees it before the commit
    std::vector<uint8_t> cfsBc = readFile("out/host/kernels/tri_cflat_fs.bc");
    CHECK(!cfsBc.empty());
    arcturus_engine_program* cp = arcturus_engine_program_new_bitcode(vsBc.data(), vsBc.size(), cfsBc.data(), cfsBc.size(), 70);
    CHECK(cp != nullptr);
    if (cp == nullptr) std::printf("       %s\n", arcturus_engine_error());
    if (cp != nullptr) {
        cb = arcturus_engine_cb_new(q);
        CHECK_EQ(arcturus_engine_cb_draw(cb, cp, &pass, nullptr, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), -1);
        CHECK(strstr(arcturus_engine_error(), ": no buffer bound at index 0 (its constant buffer)") != nullptr);
        arcturus_engine_cb_free(cb);
        arcturus_engine_buffer* colour = arcturus_engine_buffer_new(d, 16);
        arcturus_engine_buffer* fsTable[1] = {colour};
        cb = arcturus_engine_cb_new(q);
        CHECK_EQ(arcturus_engine_cb_draw(cb, cp, &pass, nullptr, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, fsTable, nullptr, 1), 0);
        arcturus_engine_buffer_free(colour);
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_wait(cb);
        CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
        CHECK(arcturus_engine_cb_error(cb)[0] == 0);
        arcturus_engine_cb_free(cb);
        arcturus_engine_program_free(cp);
    }
    arcturus_engine_buffer_free(b);
    // a [[stage_in]] program: tri_attr_vs refused while its attributes are undescribed, drawn once the descriptor is set
    std::vector<uint8_t> avsBc = readFile("out/host/kernels/tri_attr_vs.bc"), cfs = readFile("out/host/kernels/tri_color_fs.bc");
    arcturus_engine_program* ap = arcturus_engine_program_new_bitcode(avsBc.data(), avsBc.size(), cfs.data(), cfs.size(), 70);
    CHECK(ap != nullptr);
    if (ap != nullptr) {
        arcturus_engine_buffer* vb = arcturus_engine_buffer_new(d, 72);
        arcturus_engine_buffer* vsTable[1] = {vb};
        cb = arcturus_engine_cb_new(q);
        CHECK_EQ(arcturus_engine_cb_draw(cb, ap, &pass, nullptr, nullptr, 3, 0, 6, 1, vsTable, nullptr, 1, nullptr, nullptr, 0), -1);
        CHECK(strstr(arcturus_engine_error(), "reads [[attribute(0)]], which the vertex descriptor does not describe") != nullptr);
        arcturus_engine_cb_free(cb);
        CHECK_EQ(arcturus_engine_program_set_vertex_attribute(ap, 31, 29, 0, 0), -1);
        CHECK_EQ(arcturus_engine_program_set_vertex_attribute(ap, 0, 29, 0, 0), 0);    // Float2 at 0
        CHECK_EQ(arcturus_engine_program_set_vertex_attribute(ap, 1, 9, 8, 0), 0);     // UChar4Normalized at 8
        CHECK_EQ(arcturus_engine_program_set_vertex_layout(ap, 0, 12, 1, 1), 0);       // stride 12, per vertex
        cb = arcturus_engine_cb_new(q);
        CHECK_EQ(arcturus_engine_cb_draw(cb, ap, &pass, nullptr, nullptr, 3, 0, 6, 1, vsTable, nullptr, 1, nullptr, nullptr, 0), 0);
        CHECK_EQ(arcturus_engine_program_set_vertex_layout(ap, 0, UINT32_MAX, 1, 1), 0);
        pass.vertex.strides[0] = 12;
        CHECK_EQ(arcturus_engine_cb_draw(cb, ap, &pass, nullptr, nullptr, 3, 0, 6, 1, vsTable, nullptr, 1, nullptr, nullptr, 0), 0);
        pass.vertex.strides[0] = 16;
        CHECK_EQ(arcturus_engine_cb_draw(cb, ap, &pass, nullptr, nullptr, 3, 0, 4, 1, vsTable, nullptr, 1, nullptr, nullptr, 0), 0);
        pass.vertex.strides[0] = 0;
        arcturus_engine_buffer_free(vb);   // kept by the command buffer
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_wait(cb);
        CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
        arcturus_engine_cb_free(cb);
        arcturus_engine_program_free(ap);
    }
    arcturus_engine_texture* plain = arcturus_engine_texture_new(d, 2, 70, 64, 64, 3);
    struct arcturus_engine_render_pass notRt = {plain, 1, 1, {0, 0, 0, 0}, {0, 0, 0, 0}, nullptr, 0, 0, 1.0, 0, 7, 0, {}, 0, nullptr, 0, 0, 0, 0, {}, {}, 0, 0, nullptr, 0, 0, 0, 0, 0, 0, 0, 0, {}, {}, 0, {}, 0};
    cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &notRt, nullptr, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), -1);
    CHECK(strcmp(arcturus_engine_error(), "the 64 x 64 RGBA8Unorm texture was made without render-target usage (MTLTextureUsageRenderTarget, 4); a draw needs it") == 0);
    arcturus_engine_cb_free(cb);
    arcturus_engine_texture_free(plain);
    struct arcturus_engine_render_pass nanClear = {rt, 2, 1, {0, 0, NAN, 1}, {0, 0, 0, 0}, nullptr, 0, 0, 1.0, 0, 7, 0, {}, 0, nullptr, 0, 0, 0, 0, {}, {}, 0, 0, nullptr, 0, 0, 0, 0, 0, 0, 0, 0, {}, {}, 0, {}, 0};
    cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &nanClear, nullptr, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), -1);
    CHECK(strcmp(arcturus_engine_error(), "a clear colour with a non-finite channel (channel 2) into RGBA8Unorm") == 0);
    arcturus_engine_cb_free(cb);
    struct arcturus_engine_render_pass none = {nullptr, 1, 1, {0, 0, 0, 0}, {0, 0, 0, 0}, nullptr, 0, 0, 1.0, 0, 7, 0, {}, 0, nullptr, 0, 0, 0, 0, {}, {}, 0, 0, nullptr, 0, 0, 0, 0, 0, 0, 0, 0, {}, {}, 0, {}, 0};
    cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &none, nullptr, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), -1);
    CHECK(strcmp(arcturus_engine_error(), "a render pass with no attachment at all: nothing to draw into") == 0);
    arcturus_engine_cb_free(cb);
    struct arcturus_engine_viewport outside = {64, 0, 64, 64, 0, 1};
    cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, &outside, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), -1);
    CHECK(strcmp(arcturus_engine_error(), "viewport (64.000000, 0.000000, 64.000000, 64.000000) covers no pixel of the 64 x 64 target") == 0);
    arcturus_engine_cb_free(cb);
    // the texture freed while a draw over it is in flight: the command buffer keeps its memory
    cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, nullptr, nullptr, 3, 0, 6, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), 0);
    arcturus_engine_texture_free(rt);
    arcturus_engine_program_free(p);
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
    arcturus_engine_cb_free(cb);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
}

// A sampling fragment function through C: tri_color_vs + tri_tex_fs linked, its texture and sampler reported as the
// program's resources, drawn with both bound through arcturus_engine_cb_draw2, refused by name with either missing
TEST(c_api_draw_with_a_fragment_texture) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    std::vector<uint8_t> vsBc = readFile("out/host/kernels/tri_color_vs.bc"), fsBc = readFile("out/host/kernels/tri_tex_fs.bc");
    if (!arcturus_engine_has_compiler()) {
        std::printf("       (no compiler in this build: the C interface's textured draw did not run)\n");
        arcturus_engine_close(d);
        return;
    }
    CHECK(!vsBc.empty() && !fsBc.empty());
    arcturus_engine_program* p = arcturus_engine_program_new_bitcode(vsBc.data(), vsBc.size(), fsBc.data(), fsBc.size(), 70);
    CHECK(p != nullptr);
    if (p == nullptr) {
        std::printf("       %s\n", arcturus_engine_error());
        arcturus_engine_close(d);
        return;
    }
    CHECK_EQ(arcturus_engine_program_resource_count(p, 1), 2u);   // the fragment stage's texture 0 and sampler 0
    arcturus_engine_texture* rt = arcturus_engine_texture_new(d, 2, 70, 64, 64, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET | 1);
    arcturus_engine_texture* tex = arcturus_engine_texture_new(d, 2, 70, 4, 4, 1);
    struct arcturus_engine_sampler_desc sd = {};
    sd.normalized_coordinates = 1;
    sd.lod_max_clamp = 1000.0f;
    sd.max_anisotropy = 1;
    arcturus_engine_sampler* s = arcturus_engine_sampler_new(d, &sd);
    CHECK(rt != nullptr && tex != nullptr && s != nullptr);
    arcturus_engine_queue* q = arcturus_engine_queue_new(d);
    struct arcturus_engine_render_pass pass = {rt, 1, 1, {0, 0, 0, 0}, {0, 0, 0, 0}, nullptr, 0, 0, 1.0, 0, 7, 0, {}, 0, nullptr, 0, 0, 0, 0, {}, {}, 0, 0, nullptr, 0, 0, 0, 0, 0, 0, 0, 0, {}, {}, 0, {}, 0};
    arcturus_engine_cb* cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw2(cb, p, &pass, nullptr, nullptr, 3, 0, 6, 1, nullptr, nullptr, 0, nullptr, nullptr, 0, &tex, 1, &s, 1), 0);
    arcturus_engine_texture_free(tex);   // the command buffer keeps what the draw samples
    tex = nullptr;
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
    arcturus_engine_cb_free(cb);
    cb = arcturus_engine_cb_new(q);
    // nothing bound: drawn with the queue's null texture and the all-zero sampler in their place, and completed
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, nullptr, nullptr, 3, 0, 6, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), 0);
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
    arcturus_engine_cb_free(cb);
    arcturus_engine_sampler_free(s);
    arcturus_engine_texture_free(rt);
    arcturus_engine_program_free(p);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
}

// A sampling vertex function through C: tri_vtex_vs + tri_color_fs, its texture and sampler set by
// arcturus_engine_cb_set_vertex_textures for the draws after it. That they reach the draw is shown by the refusal of an
// integer texture there (the twin: the same call with a float one draws), and that they stay by a second draw.
TEST(c_api_draw_with_a_vertex_texture) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    std::vector<uint8_t> vsBc = readFile("out/host/kernels/tri_vtex_vs.bc"), fsBc = readFile("out/host/kernels/tri_color_fs.bc");
    if (!arcturus_engine_has_compiler()) {
        std::printf("       (no compiler in this build: the C interface's vertex texture did not run)\n");
        arcturus_engine_close(d);
        return;
    }
    CHECK(!vsBc.empty() && !fsBc.empty());
    arcturus_engine_program* p = arcturus_engine_program_new_bitcode(vsBc.data(), vsBc.size(), fsBc.data(), fsBc.size(), 70);
    CHECK(p != nullptr);
    if (p == nullptr) {
        std::printf("       %s\n", arcturus_engine_error());
        arcturus_engine_close(d);
        return;
    }
    CHECK_EQ(arcturus_engine_program_resource_count(p, 0), 2u);   // the vertex stage's texture 0 and sampler 0
    arcturus_engine_texture* rt = arcturus_engine_texture_new(d, 2, 70, 64, 64, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET | 1);
    arcturus_engine_texture* tex = arcturus_engine_texture_new(d, 2, 70, 4, 1, 1);
    arcturus_engine_texture* ints = arcturus_engine_texture_new(d, 2, 53, 4, 1, 1);   // R32Uint
    struct arcturus_engine_sampler_desc sd = {};
    sd.normalized_coordinates = 1;
    sd.lod_max_clamp = 1000.0f;
    sd.max_anisotropy = 1;
    arcturus_engine_sampler* s = arcturus_engine_sampler_new(d, &sd);
    CHECK(rt != nullptr && tex != nullptr && ints != nullptr && s != nullptr);
    arcturus_engine_queue* q = arcturus_engine_queue_new(d);
    struct arcturus_engine_render_pass pass = {rt, 1, 1, {0, 0, 0, 0}, {0, 0, 0, 0}, nullptr, 0, 0, 1.0, 0, 7, 0, {}, 0, nullptr, 0, 0, 0, 0, {}, {}, 0, 0, nullptr, 0, 0, 0, 0, 0, 0, 0, 0, {}, {}, 0, {}, 0};
    arcturus_engine_cb* cb = arcturus_engine_cb_new(q);
    arcturus_engine_cb_set_vertex_textures(cb, &ints, 1, &s, 1);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, nullptr, nullptr, 3, 0, 6, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), -1);
    CHECK(strstr(arcturus_engine_error(), "texture 0 is R32Uint (uint); tri_vtex_vs reads it as texture2d<float>") != nullptr);
    if (strstr(arcturus_engine_error(), "R32Uint") == nullptr) std::printf("       %s\n", arcturus_engine_error());
    arcturus_engine_cb_free(cb);
    cb = arcturus_engine_cb_new(q);
    arcturus_engine_cb_set_vertex_textures(cb, &tex, 1, &s, 1);
    arcturus_engine_texture_free(tex);   // the command buffer keeps what it was given
    tex = nullptr;
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, nullptr, nullptr, 3, 0, 6, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), 0);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, nullptr, nullptr, 3, 0, 6, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), 0);
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
    arcturus_engine_cb_free(cb);
    arcturus_engine_sampler_free(s);
    arcturus_engine_texture_free(ints);
    arcturus_engine_texture_free(rt);
    arcturus_engine_program_free(p);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
}

// A pipeline with no fragment function through C: NULL fragment bitcode is the built-in null_fs, which links with any
// vertex stage and writes nothing, drawn into a pass of depth alone. The control first: tri_flat's own FS is a stage
// that writes [[color(0)]], the built-in one writes none.
TEST(c_api_pipeline_without_a_fragment_function) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    std::vector<uint8_t> vsBc = readFile("out/host/kernels/tri_flat_vs.bc"), fsBc = readFile("out/host/kernels/tri_flat_fs.bc");
    if (!arcturus_engine_has_compiler()) {
        std::printf("       (no compiler in this build: the C interface's depth-only pipeline did not run)\n");
        arcturus_engine_close(d);
        return;
    }
    arcturus_engine_program* withFs = arcturus_engine_program_new_bitcode(vsBc.data(), vsBc.size(), fsBc.data(), fsBc.size(), 0);
    arcturus_engine_program* p = arcturus_engine_program_new_bitcode(vsBc.data(), vsBc.size(), nullptr, 0, 0);
    CHECK(withFs != nullptr && p != nullptr);
    if (p == nullptr || withFs == nullptr) {
        std::printf("       %s\n", arcturus_engine_error());
        arcturus_engine_close(d);
        return;
    }
    CHECK(strstr(arcturus_engine_program_name(withFs), "tri_flat_fs") != nullptr);
    CHECK(strstr(arcturus_engine_program_name(p), "null_fs") != nullptr);
    arcturus_engine_texture* depth = arcturus_engine_texture_new(d, 2, 252, 64, 64, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET);
    CHECK(depth != nullptr);
    arcturus_engine_queue* q = arcturus_engine_queue_new(d);
    struct arcturus_engine_render_pass pass = {};
    pass.depth = depth;
    pass.depth_load_action = 2;
    pass.depth_store_action = 1;
    pass.clear_depth = 1.0;
    pass.depth_state_set = 1;
    pass.depth_compare = 1;
    pass.depth_write = 1;
    arcturus_engine_cb* cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, nullptr, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), 0);
    if (arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_ERROR) std::printf("       %s\n", arcturus_engine_error());
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
    arcturus_engine_cb_free(cb);
    arcturus_engine_texture_free(depth);
    arcturus_engine_program_free(p);
    arcturus_engine_program_free(withFs);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
}

// Multisampling through C: a 4x texture, a program set to 4 samples drawing into it (refused before the count is set,
// the control), and the resolve by arcturus_engine_cb_blit into a texture of one sample; a count of 3 refused by name.
TEST(c_api_multisample_draw_and_resolve) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    std::vector<uint8_t> vsBc = readFile("out/host/kernels/tri_flat_vs.bc"), fsBc = readFile("out/host/kernels/tri_flat_fs.bc");
    if (!arcturus_engine_has_compiler()) {
        std::printf("       (no compiler in this build: the C interface's multisampling did not run)\n");
        arcturus_engine_close(d);
        return;
    }
    arcturus_engine_program* p = arcturus_engine_program_new_bitcode(vsBc.data(), vsBc.size(), fsBc.data(), fsBc.size(), 70);
    arcturus_engine_texture* ms = arcturus_engine_texture_new_multisample(d, 70, 64, 64, 4, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET);
    arcturus_engine_texture* out = arcturus_engine_texture_new(d, 2, 70, 64, 64, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET | 1);
    CHECK(p != nullptr && ms != nullptr && out != nullptr);
    CHECK_EQ(arcturus_engine_texture_samples(ms), 4u);
    CHECK_EQ(arcturus_engine_texture_samples(out), 1u);
    CHECK(arcturus_engine_texture_new_multisample(d, 70, 64, 64, 3, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET) == nullptr);
    CHECK(strstr(arcturus_engine_error(), "with 3 samples") != nullptr);
    CHECK_EQ(arcturus_engine_program_set_samples(p, 3), -1);
    arcturus_engine_queue* q = arcturus_engine_queue_new(d);
    struct arcturus_engine_render_pass pass = {};
    pass.color0 = ms;
    pass.load_action = 2;
    pass.store_action = 1;
    arcturus_engine_cb* cb = arcturus_engine_cb_new(q);
    // a pipeline of one sample draws at the attachments' four (render_test says why)
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, nullptr, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), 0);
    arcturus_engine_cb_free(cb);
    CHECK_EQ(arcturus_engine_program_set_samples(p, 4), 0);
    cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw(cb, p, &pass, nullptr, nullptr, 3, 0, 3, 1, nullptr, nullptr, 0, nullptr, nullptr, 0), 0);
    CHECK_EQ(arcturus_engine_cb_blit(cb, ms, 0, 0, 0, 64, 64, out, 0, 0, 0, 64, 64, 0), 0);
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
    arcturus_engine_cb_free(cb);
    arcturus_engine_texture_free(out);
    arcturus_engine_texture_free(ms);
    arcturus_engine_program_free(p);
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
}

// A texture over an IOSurface through C: the refusals reach the caller by name (the drawing into a surface is
// render_test's, over the fake's surfaces)
TEST(c_api_texture_over_an_iosurface_refuses_by_name) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    CHECK(arcturus_engine_texture_new_iosurface(d, 1234, 0, 80, 64, 64, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET) == nullptr);
    CHECK(strstr(arcturus_engine_error(), "IOSurface 1234: the driver gave no buffer for it: no such surface") != nullptr);
    CHECK(arcturus_engine_texture_new_iosurface(d, 1234, 1, 80, 64, 64, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET) == nullptr);
    CHECK(strstr(arcturus_engine_error(), "plane 1 of IOSurface 1234: a single-plane surface (plane 0) is what is served") != nullptr);
    arcturus_engine_close(d);
}

// An indexed draw through C: tri_flat over three 16-bit indices with a base vertex of 3 (vertex_id = index + base, so
// T2), completed on the fake; and the refusals of no index buffer and of a base instance
TEST(c_api_indexed_draw) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    std::vector<uint8_t> vsBc = readFile("out/host/kernels/tri_flat_vs.bc"), fsBc = readFile("out/host/kernels/tri_flat_fs.bc");
    if (!arcturus_engine_has_compiler()) {
        std::printf("       (no compiler in this build: the C interface's indexed draw did not run)\n");
        arcturus_engine_close(d);
        return;
    }
    arcturus_engine_program* p = arcturus_engine_program_new_bitcode(vsBc.data(), vsBc.size(), fsBc.data(), fsBc.size(), 70);
    arcturus_engine_texture* rt = arcturus_engine_texture_new(d, 2, 70, 64, 64, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET);
    arcturus_engine_buffer* ib = arcturus_engine_buffer_new(d, 6);
    CHECK(p != nullptr && rt != nullptr && ib != nullptr);
    const uint16_t idx[3] = {0, 1, 2};
    memcpy(arcturus_engine_buffer_contents(ib), idx, sizeof idx);
    arcturus_engine_queue* q = arcturus_engine_queue_new(d);
    struct arcturus_engine_render_pass pass = {rt, 1, 1, {0, 0, 0, 0}, {0, 0, 0, 0}, nullptr, 0, 0, 1.0, 0, 7, 0, {}, 0, nullptr, 0, 0, 0, 0, {}, {}, 0, 0, nullptr, 0, 0, 0, 0, 0, 0, 0, 0, {}, {}, 0, {}, 0};
    arcturus_engine_cb* cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw_indexed(cb, p, &pass, nullptr, nullptr, 3, 3, 0, ib, 0, 1, 3, 0, nullptr, nullptr, 0, nullptr, nullptr, 0, nullptr, 0,
                                          nullptr, 0), 0);
    const uint16_t shifted[3] = {3, 4, 5};
    arcturus_engine_buffer* ib2 = arcturus_engine_buffer_new(d, sizeof shifted);
    memcpy(arcturus_engine_buffer_contents(ib2), shifted, sizeof shifted);
    pass.vertex.allow_signed_base = 1;
    CHECK_EQ(arcturus_engine_cb_draw_indexed(cb, p, &pass, nullptr, nullptr, 3, 3, 0, ib2, 0, 1, -3, 0, nullptr, nullptr, 0,
                                             nullptr, nullptr, 0, nullptr, 0, nullptr, 0), 0);
    pass.vertex.allow_signed_base = 0;
    arcturus_engine_buffer_free(ib2);
    arcturus_engine_buffer_free(ib);   // the command buffer keeps the indices
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
    arcturus_engine_cb_free(cb);
    cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw_indexed(cb, p, &pass, nullptr, nullptr, 3, 3, 0, nullptr, 0, 1, 0, 0, nullptr, nullptr, 0, nullptr, nullptr, 0, nullptr, 0,
                                          nullptr, 0), -1);
    CHECK(strcmp(arcturus_engine_error(), "an indexed draw with no index buffer") == 0);
    arcturus_engine_cb_free(cb);
    arcturus_engine_queue_free(q);
    arcturus_engine_texture_free(rt);
    arcturus_engine_program_free(p);
    arcturus_engine_close(d);
}

// A fragment function's own constexpr sampler through C: the draw binds a texture and no sampler at all, and the
// program's own sampler fills index 0 (the fake judges the sampler table it is in)
TEST(c_api_draw_with_a_constexpr_sampler) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    std::vector<uint8_t> vsBc = readFile("out/host/kernels/tri_color_vs.bc"), fsBc = readFile("out/host/kernels/tri_ctex_fs.bc");
    if (!arcturus_engine_has_compiler()) {
        std::printf("       (no compiler in this build: the C interface's constexpr sampler draw did not run)\n");
        arcturus_engine_close(d);
        return;
    }
    arcturus_engine_program* p = arcturus_engine_program_new_bitcode(vsBc.data(), vsBc.size(), fsBc.data(), fsBc.size(), 70);
    CHECK(p != nullptr);
    if (p == nullptr) {
        std::printf("       %s\n", arcturus_engine_error());
        arcturus_engine_close(d);
        return;
    }
    arcturus_engine_texture* rt = arcturus_engine_texture_new(d, 2, 70, 64, 64, ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET);
    arcturus_engine_texture* tex = arcturus_engine_texture_new(d, 2, 70, 4, 4, 1);
    arcturus_engine_queue* q = arcturus_engine_queue_new(d);
    struct arcturus_engine_render_pass pass = {rt, 1, 1, {0, 0, 0, 0}, {0, 0, 0, 0}, nullptr, 0, 0, 1.0, 0, 7, 0, {}, 0, nullptr, 0, 0, 0, 0, {}, {}, 0, 0, nullptr, 0, 0, 0, 0, 0, 0, 0, 0, {}, {}, 0, {}, 0};
    arcturus_engine_cb* cb = arcturus_engine_cb_new(q);
    CHECK_EQ(arcturus_engine_cb_draw2(cb, p, &pass, nullptr, nullptr, 3, 0, 6, 1, nullptr, nullptr, 0, nullptr, nullptr, 0, &tex, 1, nullptr, 0), 0);
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    arcturus_engine_cb_wait(cb);
    CHECK(arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_COMPLETED);
    arcturus_engine_cb_free(cb);
    arcturus_engine_queue_free(q);
    arcturus_engine_texture_free(tex);
    arcturus_engine_texture_free(rt);
    arcturus_engine_program_free(p);
    arcturus_engine_close(d);
}

// currentAllocatedSize: what the device has asked the GPU for and not given back -- a buffer's pages counted while it
// lives (5000 bytes are two pages) and not after; the twin is the second buffer, which moves the count by its own size.
TEST(c_api_the_device_counts_what_it_has_allocated) {
    arcturus_engine_device* d = arcturus_engine_open_fake();
    CHECK(d != nullptr);
    if (d == nullptr) return;
    const uint64_t before = arcturus_engine_device_allocated_bytes(d);
    arcturus_engine_buffer* a = arcturus_engine_buffer_new(d, 5000);
    CHECK_EQ(arcturus_engine_device_allocated_bytes(d) - before, 16384ull);
    arcturus_engine_buffer* b = arcturus_engine_buffer_new(d, 20000);
    CHECK_EQ(arcturus_engine_device_allocated_bytes(d) - before, 49152ull);
    arcturus_engine_buffer_free(a);
    CHECK_EQ(arcturus_engine_device_allocated_bytes(d) - before, 32768ull);
    arcturus_engine_buffer_free(b);
    CHECK_EQ(arcturus_engine_device_allocated_bytes(d), before);
    arcturus_engine_close(d);
}

TEST(c_api_volume_sampling_is_opt_in_per_device_and_keeps_the_heap_and_upload_in_sync) {
    arcturus_engine_device *a = arcturus_engine_open_fake(), *b = arcturus_engine_open_fake();
    CHECK_EQ(arcturus_engine_device_apple3(a), 0);
    arcturus_engine_device_set_apple3(a, 1);
    CHECK_EQ(arcturus_engine_device_apple3(a), 1);
    CHECK_EQ(arcturus_engine_device_apple3(b), 0);
    uint64_t bytes = 0;
    CHECK_EQ(arcturus_engine_texture_plan_bytes(7, 204, 8, 8, 3, 1, 1, 1, &bytes), -1);
    CHECK_EQ(arcturus_engine_device_texture_plan_bytes(b, 7, 204, 8, 8, 3, 1, 1, 1, &bytes), -1);
    CHECK_EQ(arcturus_engine_device_texture_plan_bytes(a, 7, 204, 8, 8, 3, 2, 1, 1, &bytes), 0);
    CHECK_EQ(bytes, 4 * 4096u);
    CHECK(arcturus_engine_texture_new_3d(b, 204, 8, 8, 3, 1) == nullptr);
    auto* t = arcturus_engine_texture_new_layered(a, 7, 204, 8, 8, 3, 2, 1);
    CHECK(t != nullptr);
    if (t) {
        CHECK_EQ(arcturus_engine_texture_allocated_bytes(t), bytes);
        CHECK_EQ(arcturus_engine_texture_levels(t), 2u);
        auto* buf = arcturus_engine_buffer_new(a, 4096);
        CHECK_EQ(arcturus_engine_buffer_holds_region(buf, 4096 - 192, t, 8, 8, 3, 32, 64), 0);
        CHECK_EQ(arcturus_engine_buffer_holds_region(buf, 4096 - 191, t, 8, 8, 3, 32, 64), -1);
        uint8_t blocks[192], out[192] = {};
        for (unsigned i = 0; i < sizeof blocks; ++i) blocks[i] = uint8_t(17 + i);
        CHECK_EQ(arcturus_engine_texture_replace_3d(t, 0, 0, 0, 0, 8, 8, 3, blocks, 32, 64), 0);
        CHECK_EQ(arcturus_engine_texture_read_3d(t, 0, 0, 0, 0, 8, 8, 3, out, 32, 64), 0);
        CHECK(memcmp(blocks, out, sizeof out) == 0);
        arcturus_engine_buffer_free(buf);
        arcturus_engine_texture_free(t);
    }
    arcturus_engine_device_set_apple3(a, 0);
    CHECK(!arcturus_engine_texture_new_3d(a, 204, 8, 8, 3, 1));
    arcturus_engine_close(a);
    arcturus_engine_close(b);
}

TEST(only_plain_aligned_colour_rows_can_defer_a_read_only_upload_copy) {
    alignas(16384) uint8_t pages[32768]{};
    auto* d = arcturus_engine_open_fake();
    int ro = 0;
    auto* src = arcturus_engine_buffer_new_upload(d, pages + 8192, 10752, nullptr, nullptr, &ro);
    CHECK(src && ro);
    if (!src) { arcturus_engine_close(d); return; }
    for (auto format : {70u, 71u, 80u, 81u}) {
        // Last row ends exactly at the caller's logical boundary.
        auto* view = arcturus_engine_texture_new_upload_view(src, format, 64, 41, 1, 256, 256);
        CHECK(view && arcturus_engine_texture_contents(view) == pages + 8192 + 256);
        arcturus_engine_texture_free(view);
    }
    for (unsigned usage : {2u, 3u, 4u, 5u, 7u, 16u, ~0u})
        CHECK(!arcturus_engine_texture_new_upload_view(src, 80, 64, 41, usage, 256, 256));
    for (unsigned format : {0u, 10u, 204u, 252u, 500u})
        CHECK(!arcturus_engine_texture_new_upload_view(src, format, 64, 41, 1, 256, 256));
    CHECK(!arcturus_engine_texture_new_upload_view(src, 80, 64, 42, 1, 256, 256));
    CHECK(!arcturus_engine_texture_new_upload_view(src, 80, 64, 41, 1, 32, 256));
    CHECK(!arcturus_engine_texture_new_upload_view(src, 80, 64, 41, 1, UINT64_MAX - 63, 256));
    CHECK(!arcturus_engine_texture_new_upload_view(src, 80, 246, 9, 1, 0, 992));
    auto* own = arcturus_engine_buffer_upload_copy(d, src);
    CHECK(own);
    CHECK(!arcturus_engine_texture_new_upload_view(src, 80, 64, 41, 1, 256, 256));
    CHECK(!arcturus_engine_texture_new_upload_view(own, 80, 64, 41, 1, 256, 256));
    arcturus_engine_buffer_free(own);
    arcturus_engine_buffer_free(src);
    arcturus_engine_close(d);
}

TEST(upload_view_blits_use_live_rows_and_follow_a_later_promotion_before_commit) {
    alignas(16384) uint8_t pages[32768];
    auto* d = arcturus_engine_open_fake();
    auto* q = arcturus_engine_queue_new(d);
    for (bool promote : {false, true}) {
        memset(pages, 0xad, sizeof pages);
        auto* p = pages + 8192;
        int ro = 0;
        std::atomic<int> releases{0};
        auto* src = arcturus_engine_buffer_new_upload(d, p, 10752,
            [](void* ctx){ ++*static_cast<std::atomic<int>*>(ctx); }, &releases, &ro);
        // Metal's usage=Unknown may be a blit source. The original stays
        // read-only even if a CPU or ordinary texture use later promotes it.
        auto* rows = arcturus_engine_texture_new_upload_view(src, 80, 60, 40, 0, 256, 256);
        auto* dst = arcturus_engine_texture_new(d, 2, 80, 60, 40, 7);
        CHECK(src && ro && rows && dst);
        if (!rows || !dst) return;
        CHECK(arcturus_engine_texture_contents(rows) == p + 256);
        auto* cb = arcturus_engine_cb_new(q);
        CHECK_EQ(arcturus_engine_cb_blit(cb, rows, 0, 0, 0, 60, 40, dst, 0, 0, 0, 60, 40, 0), 0);
        uint8_t* data = p;
        auto* owned = promote ? arcturus_engine_buffer_upload_copy(d, src) : nullptr;
        if (promote) {
            CHECK(owned);
            if (!owned) return;
            data = static_cast<uint8_t*>(arcturus_engine_buffer_contents(owned));
            CHECK(data != p);
        }
        uint8_t expected[40][240], actual[40][240]{};
        for (unsigned i = 0; i < 40; ++i) {
            for (unsigned j = 0; j < 240; ++j)
                expected[i][j] = uint8_t(i + j + 1);
            memcpy(data + 256 + i * 256, expected[i], 240);
        }
        arcturus_engine_texture_free(rows);
        arcturus_engine_buffer_free(owned);
        arcturus_engine_buffer_free(src);
        CHECK_EQ(releases.load(), 0);
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_wait(cb);
        CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
        CHECK_EQ(arcturus_engine_texture_read(dst, 0, 0, 60, 40, actual, 240), 0);
        CHECK(!memcmp(expected, actual, sizeof actual));
        CHECK_EQ(p[-1], 0xad);
        CHECK_EQ(p[10752], 0xad);
        CHECK_EQ(p[256], promote ? 0xad : 1);
        arcturus_engine_cb_free(cb);
        arcturus_engine_texture_free(dst);
        CHECK_EQ(releases.load(), 1);
    }
    arcturus_engine_queue_free(q);
    arcturus_engine_close(d);
}

TEST(astc_repack_uses_two_raw_blits_for_all_600_rows) {
    arcturus::engine::FakeGpu* gpu;
    auto* d = arcturus::engine::openFakeDevice(gpu);
    auto* t = arcturus_engine_texture_new(d, 2, 204, 1080, 2400, 1);
    constexpr unsigned bytes = 2605056, pitch = 5120;
    auto* src = static_cast<uint8_t*>(aligned_alloc(16384, bytes));
    CHECK(t && src);
    auto* dst = static_cast<uint8_t*>(arcturus_engine_texture_contents(t));
    CHECK(dst);
    CHECK_EQ(arcturus_engine_texture_bytes_per_row(t), uint64_t(pitch));
    for (unsigned y = 0; y < 600; ++y)
        for (unsigned x = 0; x < 4320; ++x)
            src[y*4320+x] = uint8_t((y*17 + (y >> 8) + x*73) ^ (x >> 7));
    memset(dst, 0xc7, pitch*600);
    const auto start = gpu->stats();
    const auto status = arcturus_engine_texture_repack_astc(d, t, src, bytes);
    if (ARCTURUS_ENGINE_CHIP == 650) {
        if (status != 1) fprintf(stderr, "repack: %s, %s\n", arcturus_engine_error(), gpu->stats().lastFault.c_str());
        CHECK_EQ(status, 1);
        std::vector<uint8_t> raw(bytes);
        CHECK_EQ(arcturus_engine_texture_read(t, 0, 0, 1080, 2400, raw.data(), 4320), 0);
        CHECK(!memcmp(raw.data(), src, 4320 * 600));
        CHECK_EQ(gpu->stats().submits, start.submits + 1);
        CHECK_EQ(gpu->stats().copies, start.copies + 2);
        CHECK_EQ(gpu->stats().faults, start.faults);
        std::vector<uint8_t> padding(pitch - 4320, 0xc7);
        for (unsigned y = 0; y < 600; ++y) {
            CHECK(!memcmp(src+y*4320, dst+y*pitch, 4320));
            CHECK(!memcmp(dst+y*pitch+4320, padding.data(), padding.size()));
        }
        memset(src, 0, bytes);
        CHECK(dst[599*pitch+4319] != 0);
    } else CHECK_EQ(status, 0);
    arcturus_engine_texture_free(t);
    arcturus_engine_close(d);
    free(src);
}

TEST(astc_repack_falls_back_before_submit_on_wrong_layout) {
    arcturus::engine::FakeGpu* gpu;
    auto* d = arcturus::engine::openFakeDevice(gpu);
    auto* t = arcturus_engine_texture_new(d, 2, 204, 1080, 2400, 1);
    auto* other = arcturus_engine_texture_new(d, 2, 80, 1080, 2400, 1);
    auto* src = static_cast<uint8_t*>(aligned_alloc(16384, 2605056));
    CHECK(t && other && src);
    CHECK_EQ(arcturus_engine_texture_repack_astc(d, t, src, 2605055), 0);
    CHECK_EQ(arcturus_engine_texture_repack_astc(d, t, src + 4096, 2605056), 0);
    CHECK_EQ(arcturus_engine_texture_repack_astc(d, other, src, 2605056), 0);
    CHECK_EQ(arcturus_engine_texture_repack_astc(d, t, nullptr, 2605056), 0);
    CHECK_EQ(gpu->stats().submits, 0u);
    arcturus_engine_texture_free(t);
    arcturus_engine_texture_free(other);
    arcturus_engine_close(d);
    free(src);
}

TEST(astc_repack_refuses_pin_queue_and_submit_but_stops_on_missing_completion) {
    using namespace arcturus::engine;
    if (ARCTURUS_ENGINE_CHIP != 650) return;
    struct Failure : FakeGpu {
        uint32_t failAt = 0;
        bool readonly = false;
        int call(uint32_t key, void* data, size_t size) override {
            if (key == kHakiosHost) {
                auto& h = *static_cast<HakiosHost*>(data);
                readonly = h.bytes == 2592000 && h.flags == kBoGpuReadOnly;
            }
            if (key == failAt) return key == kWaitFence ? ETIMEDOUT : EIO;
            return FakeGpu::call(key, data, size);
        }
    };
    for (auto failure : {kHakiosHost, kSubmitQueueNew, kGemSubmit, kWaitFence}) {
        auto model = std::make_unique<Failure>();
        auto* ref = model.get();
        auto* d = openFakeDevice(std::move(model));
        auto* t = arcturus_engine_texture_new(d, 2, 204, 1080, 2400, 1);
        void* p = aligned_alloc(16384, 2605056);
        CHECK(t && p);
        memset(p, 0xa9, 2605056);
        ref->failAt = failure;
        const bool stop = failure == kWaitFence;
        CHECK_EQ(arcturus_engine_texture_repack_astc(d, t, p, 2605056), stop ? -1 : 0);
        CHECK(ref->readonly);
        CHECK_EQ(ref->stats().submits, unsigned(stop));
        ref->failAt = 0;
        if (stop) {
            CHECK_EQ(arcturus_engine_texture_repack_astc(d, t, p, 2605056), -1);
            CHECK_EQ(ref->stats().submits, 1u);
        }
        arcturus_engine_texture_free(t);
        arcturus_engine_close(d);
        free(p);
    }
}

TEST(c_api_fence_timeout_survives_recovery_and_the_next_submission) {
    using namespace arcturus::engine;
    // Script the kernel's wait replies. A recovered timeout and a dropped
    // fence both see a changed reset count, but only one timed out.
    struct Replies : FakeGpu {
        bool exact = false;
        unsigned probes = 0;
        std::atomic<unsigned> resets{0};
        std::atomic<int> waitError{0};
        std::atomic<bool> resetOnWait{false}, refuseSubmit{false};
        int call(uint32_t key, void* data, size_t size) override {
            if (key == kGetParam && static_cast<MsmParam*>(data)->param == kParamFenceRecovery) {
                ++probes;
                if (!exact) return EINVAL;
                static_cast<MsmParam*>(data)->value = 1;
                return 0;
            }
            if (key == kGemSubmit && refuseSubmit.exchange(false)) return ETIMEDOUT;
            const int result = FakeGpu::call(key, data, size);
            if (result) return result;
            if (key == kGetParam) {
                auto& p = *static_cast<MsmParam*>(data);
                if (p.param == kParamFaults) p.value += resets.load();
            } else if (key == kWaitFence) {
                if (resetOnWait.exchange(false)) ++resets;
                return waitError.exchange(0);
            }
            return 0;
        }
    };
    for (int deferred : {0, 1}) for (bool exact : {false, true}) {
        if (exact && ARCTURUS_ENGINE_CHIP != 650) continue;
        auto model = std::make_unique<Replies>();
        model->exact = exact;
        auto* replies = model.get();
        auto* device = openFakeDevice(std::move(model));
        auto* queue = arcturus_engine_queue_new(device);
        arcturus_engine_queue_set_deferred(queue, deferred);
        auto* dst = arcturus_engine_buffer_new(device, 4096);
        auto run = [&](int wait, bool reset, bool submitFailure, unsigned char pattern) {
            auto* cb = arcturus_engine_cb_new(queue);
            CHECK_EQ(arcturus_engine_cb_fence_timed_out(cb), 0);
            replies->waitError = wait;
            replies->resetOnWait = reset;
            replies->refuseSubmit = submitFailure;
            CHECK_EQ(arcturus_engine_cb_fill(cb, dst, 0, 4096, pattern), 0);
            std::atomic<int> seen{-1};
            arcturus_engine_cb_commit(cb, [](arcturus_engine_cb* done, void* context) {
                *static_cast<std::atomic<int>*>(context) = arcturus_engine_cb_fence_timed_out(done);
            }, &seen);
            arcturus_engine_cb_wait(cb);
            const bool failed = wait != 0 || (!exact && reset) || submitFailure;
            const bool expired = wait == ETIMEDOUT || (exact && wait == ETIME);
            CHECK_EQ(arcturus_engine_cb_status(cb), failed ? ARCTURUS_ENGINE_ERROR : ARCTURUS_ENGINE_COMPLETED);
            CHECK_EQ(seen.load(), int(expired));
            CHECK_EQ(arcturus_engine_cb_fence_timed_out(cb), int(expired));
            if (!failed) CHECK_EQ(static_cast<unsigned char*>(arcturus_engine_buffer_contents(dst))[4095], pattern);
            if (expired) {
                CHECK(strstr(arcturus_engine_cb_error(cb), "timed out") != nullptr);
                CHECK_EQ(arcturus_engine_cb_host_times(cb).fence, 0ull);
            }
            return cb;
        };
        auto* expired = run(exact ? ETIME : ETIMEDOUT, true, false, 1);
        arcturus_engine_cb_free(run(0, false, false, 2));   // same queue, after reset
        CHECK_EQ(arcturus_engine_cb_fence_timed_out(expired), 1);
        arcturus_engine_cb_free(expired);
        arcturus_engine_cb_free(run(exact ? ECANCELED : EIO, true, false, 3));  // dropped
        arcturus_engine_cb_free(run(0, true, false, 4));    // reset elsewhere, good fence on new driver
        CHECK_EQ(replies->probes, unsigned(ARCTURUS_ENGINE_CHIP == 650));
        arcturus_engine_cb_free(run(0, false, true, 5));    // submit refused, no fence
        arcturus_engine_cb_free(run(0, false, false, 6));
        auto* bad = arcturus_engine_cb_new(queue);
        arcturus_engine_cb_fail(bad, "a request timed out before encoding");
        arcturus_engine_cb_commit(bad, nullptr, nullptr);
        arcturus_engine_cb_wait(bad);
        CHECK_EQ(arcturus_engine_cb_status(bad), ARCTURUS_ENGINE_ERROR);
        CHECK_EQ(arcturus_engine_cb_fence_timed_out(bad), 0);
        arcturus_engine_cb_free(bad);
        arcturus_engine_buffer_free(dst);
        arcturus_engine_queue_free(queue);
        arcturus_engine_close(device);
    }
}

// --- metal_recorder: arcturus_engine_queue_set_deferred's 2 --------------------------------------------------------------

namespace {
// a model whose submissions wait: each for DELAY, and all until they are let go
struct SlowSubmit : arcturus::engine::FakeGpu {
    std::atomic<int> delayMs{0};
    std::atomic<bool> held{false};
    int call(uint32_t request, void* data, size_t size) override {
        if (request == arcturus::engine::kGemSubmit) {
            std::this_thread::sleep_for(std::chrono::milliseconds(delayMs.load()));
            while (held.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return FakeGpu::call(request, data, size);
    }
};

// What the window server's buffers are made of: draws of a few programs by turns, indexed and not, with and without a
// viewport, a scissor, textures and blending, in passes into two targets.
struct RecorderRig {
    arcturus_engine_device* d;
    arcturus_engine_queue* q;
    arcturus_engine_texture *a, *b, *image;
    arcturus_engine_buffer* data;
    arcturus_engine_sampler* smp;
    arcturus_engine_program *flat, *tex;
    RecorderRig(std::unique_ptr<arcturus::engine::FakeGpu> model, int mode) {
        d = arcturus::engine::openFakeDevice(std::move(model));
        q = arcturus_engine_queue_new(d);
        arcturus_engine_queue_set_deferred(q, mode);
        const unsigned use = ARCTURUS_ENGINE_TEXTURE_USAGE_RENDER_TARGET | 1;
        a = arcturus_engine_texture_new(d, 2, 70, 64, 64, use);
        b = arcturus_engine_texture_new(d, 2, 70, 96, 32, use);
        image = arcturus_engine_texture_new(d, 2, 70, 16, 16, 1);
        data = arcturus_engine_buffer_new(d, 65536);
        memset(arcturus_engine_buffer_contents(data), 0, 65536);
        arcturus_engine_sampler_desc s{};
        s.normalized_coordinates = 1;
        s.lod_max_clamp = 16;
        s.max_anisotropy = 1;
        smp = arcturus_engine_sampler_new(d, &s);
        const auto made = [](const char* vs, const char* fs) {
            const auto v = readFile(vs), f = readFile(fs);
            return arcturus_engine_program_new_bitcode(v.data(), v.size(), f.data(), f.size(), 70);
        };
        flat = made("out/host/kernels/tri_upos_vs.bc", "out/host/kernels/tri_flat_fs.bc");
        tex = made("out/host/kernels/tri_color_vs.bc", "out/host/kernels/tri_tex_fs.bc");
        CHECK(a && b && image && data && smp && flat && tex);
        if (tex) arcturus_engine_program_set_blend(tex, 1, 0, 0, 1, 5, 1, 5, 15);
    }
    arcturus_engine_cb* record(unsigned draws, bool here = false) {
        auto* cb = arcturus_engine_cb_new(q);
        if (here) arcturus_engine_cb_keep_here(cb);
        arcturus_engine_render_pass pass{};
        for (unsigned i = 0; i < draws; i++) {
            if (i % 9 == 0) {
                pass = arcturus_engine_render_pass{};
                pass.color0 = i % 2 ? a : b;
                pass.load_action = 2;
                pass.store_action = 1;
                pass.clear_color[i % 3] = 1;
            }
            const arcturus_engine_viewport vp{0, 0, 32.0 + i % 7, 32, 0, 1};
            const arcturus_engine_scissor sc{i % 5, i % 3, 8 + i % 11, 9};
            arcturus_engine_buffer* buffers[2] = {data, i % 4 ? data : nullptr};
            const uint64_t offsets[2] = {256ull * i, 512ull * i};
            auto* p = i % 3 ? flat : tex;
            const unsigned images = i % 3 ? 0 : 1;
            const auto* v = i % 2 ? &vp : nullptr;
            const auto* s = i % 4 == 2 ? &sc : nullptr;
            const int r = i % 5 == 4
                ? arcturus_engine_cb_draw_indexed(cb, p, &pass, v, s, 3, 6, i & 1, data, 64 * i, 1 + i % 2, int(i), i, buffers, offsets, 1 + i % 2, nullptr,
                                                  nullptr, 0, &image, images, &smp, images)
                : arcturus_engine_cb_draw3(cb, p, &pass, v, s, 3, i, 3, 1, i % 3, buffers, offsets, 1 + i % 2, i % 2 ? buffers : nullptr, i % 2 ? offsets : nullptr,
                                           i % 2, &image, images, &smp, images);
            CHECK_EQ(r, 0);
            pass.load_action = 1;
        }
        return cb;
    }
    ~RecorderRig() {
        for (auto* t : {a, b, image}) arcturus_engine_texture_free(t);
        arcturus_engine_sampler_free(smp);
        arcturus_engine_buffer_free(data);
        arcturus_engine_program_free(flat);
        arcturus_engine_program_free(tex);
        arcturus_engine_queue_free(q);
        arcturus_engine_close(d);
    }
};
}  // namespace

// The recorder makes the very submission the caller's thread would have made, every byte of it: the draws' copies are used
// again and again, and whatever a draw leaves unset must not be what an earlier one had there.
TEST(c_api_a_recorded_buffer_is_the_callers_own_to_the_byte) {
    if (!arcturus_engine_has_compiler()) return;
    std::vector<uint8_t> was;
    for (int mode : {0, 1, 2}) {
        FILE* file = std::tmpfile();
        CHECK(file != nullptr);
        if (file == nullptr) return;
        {
            RecorderRig r(std::make_unique<Capture>(file), mode);
            arcturus_engine_cb_free(r.record(75));   // (told and never committed: their copies are the next draws', last first)
            auto* cb = r.record(90);
            arcturus_engine_cb_commit(cb, nullptr, nullptr);
            arcturus_engine_cb_wait(cb);
            CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
            CHECK_EQ(arcturus_engine_cb_skipped(cb, nullptr), 0u);
            unsigned passes = 0, draws = 0;
            arcturus_engine_cb_counts(cb, &passes, &draws, nullptr, nullptr, nullptr);
            CHECK_EQ(draws, 90u);
            CHECK_EQ(passes, 10u);
            arcturus_engine_cb_free(cb);
        }
        std::vector<uint8_t> now(size_t(std::ftell(file)));
        std::rewind(file);
        CHECK_EQ(std::fread(now.data(), 1, now.size(), file), now.size());
        std::fclose(file);
        CHECK(now.size() > 100000);
        if (mode == 0) was = now;
        CHECK(now == was);
    }
}

// A swap follows a commit at once, and there is one ring for all queues: when a commit returns the kernel has the work.
// The posted way (1) is the contrast: there it has not.
TEST(c_api_a_recorded_commit_returns_with_the_work_in_the_kernel) {
    if (!arcturus_engine_has_compiler()) return;
    for (int mode : {1, 2}) {
        auto model = std::make_unique<SlowSubmit>();
        model->delayMs = 30;
        RecorderRig r(std::move(model), mode);
        for (unsigned n : {40u, 3u, 40u}) {
            auto* cb = r.record(n);
            arcturus_engine_cb_commit(cb, nullptr, nullptr);
            uint32_t fence = 0;
            const auto status = arcturus_engine_cb_observe(cb, &fence);
            CHECK_EQ(fence != 0, mode == 2);
            CHECK_EQ(status == ARCTURUS_ENGINE_SCHEDULED || status == ARCTURUS_ENGINE_COMPLETED, mode == 2);
            arcturus_engine_cb_wait(cb);
            CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
            arcturus_engine_cb_free(cb);
        }
    }
}

// Short buffers never leave their caller. A long one goes over after its first draws, and the one after it at its first.
TEST(c_api_only_long_buffers_go_to_the_recorder) {
    if (!arcturus_engine_has_compiler()) return;
    char line[256];
    const auto run = [](RecorderRig& r, unsigned n) {
        auto* cb = r.record(n);
        arcturus_engine_cb_commit(cb, nullptr, nullptr);
        arcturus_engine_cb_free(cb);
    };
    {
        RecorderRig r(std::make_unique<arcturus::engine::FakeGpu>(), 2);
        for (unsigned n : {1u, 3u, 12u, 2u}) run(r, n);
        CHECK_EQ(arcturus_engine_queue_recorder_line(r.q, line, sizeof line), 0);
        run(r, 40);   // 28 of them
        run(r, 40);   // all
        run(r, 2);    // (the one before was long: both)
        run(r, 2);    // (and that one was not)
        CHECK_EQ(arcturus_engine_queue_recorder_line(r.q, line, sizeof line), 1);
        CHECK(strstr(line, "recorder: commits=3 draws=70 ") == line);
        CHECK(strstr(line, " late=0 ") != nullptr && line[strlen(line) - 1] == '!');
        run(r, 40);
        CHECK_EQ(arcturus_engine_queue_recorder_line(r.q, line, sizeof line), 0);   // (one in five seconds)
    }
    {
        RecorderRig r(std::make_unique<arcturus::engine::FakeGpu>(), 2);
        for (int i = 0; i < 3; i++) {
            auto* cb = r.record(60, true);   // (told to stay)
            arcturus_engine_cb_commit(cb, nullptr, nullptr);
            arcturus_engine_cb_free(cb);
        }
        CHECK_EQ(arcturus_engine_queue_recorder_line(r.q, line, sizeof line), 0);
    }
    RecorderRig r(std::make_unique<arcturus::engine::FakeGpu>(), 1);
    run(r, 40);
    CHECK_EQ(arcturus_engine_queue_recorder_line(r.q, line, sizeof line), 0);
}

// The kernel takes longer for a submission than any frame has, as it does while another program keeps the GPU busy: the
// commit waits for it, as the caller's own submission would. (It went after a tenth of a second once, and the window
// server showed surfaces nobody had drawn into.)
TEST(c_api_a_recorded_commit_waits_for_a_slow_kernel) {
    if (!arcturus_engine_has_compiler()) return;
    auto model = std::make_unique<SlowSubmit>();
    model->delayMs = 350;
    RecorderRig r(std::move(model), 2);
    auto* cb = r.record(40);
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    uint32_t fence = 0;
    const auto status = arcturus_engine_cb_observe(cb, &fence);
    CHECK(fence != 0);
    CHECK(status == ARCTURUS_ENGINE_SCHEDULED || status == ARCTURUS_ENGINE_COMPLETED);
    char line[256];
    CHECK_EQ(arcturus_engine_queue_recorder_line(r.q, line, sizeof line), 1);
    CHECK(strstr(line, " late=0 slow=1 ") != nullptr);
    arcturus_engine_cb_wait(cb);
    arcturus_engine_cb_free(cb);
}

// A recorder that never comes back holds its caller up to the limit and no longer, and says so.
TEST(c_api_a_held_recorder_lets_its_caller_go) {
    if (!arcturus_engine_has_compiler()) return;
    auto model = std::make_unique<SlowSubmit>();
    auto* gpu = model.get();
    RecorderRig r(std::move(model), 2);
    arcturus_engine_queue_set_recorder_limit(r.q, 100);
    gpu->held = true;
    auto* cb = r.record(40);
    const auto from = std::chrono::steady_clock::now();
    arcturus_engine_cb_commit(cb, nullptr, nullptr);
    const auto took = std::chrono::steady_clock::now() - from;
    CHECK(took >= std::chrono::milliseconds(90) && took < std::chrono::seconds(20));
    uint32_t fence = 1;
    arcturus_engine_cb_observe(cb, &fence);
    CHECK_EQ(fence, 0u);
    char line[256];
    CHECK_EQ(arcturus_engine_queue_recorder_line(r.q, line, sizeof line), 1);
    CHECK(strstr(line, " late=1 ") != nullptr);
    gpu->held = false;
    arcturus_engine_cb_wait(cb);
    CHECK_EQ(arcturus_engine_cb_status(cb), ARCTURUS_ENGINE_COMPLETED);
    arcturus_engine_cb_free(cb);
}

// A buffer that is freed by its own completion, one that is never committed, and two buffers of a queue told draw by draw
// from two threads, as Metal lets them be.
TEST(c_api_recorded_buffers_come_and_go_like_any) {
    if (!arcturus_engine_has_compiler()) return;
    RecorderRig r(std::make_unique<arcturus::engine::FakeGpu>(), 2);
    std::atomic<int> done{0};
    for (int i = 0; i < 20; i++) {
        arcturus_engine_cb_commit(r.record(i % 2 ? 40 : 5), freeItself, &done);
        arcturus_engine_cb_free(r.record(i % 3 ? 30 : 4));
        auto* bad = r.record(20);
        arcturus_engine_cb_fail(bad, "refused on the way");
        arcturus_engine_cb_commit(bad, freeItself, &done);   // (finishes in error, on the recorder)
    }
    std::thread other([&] {
        for (int i = 0; i < 20; i++) arcturus_engine_cb_commit(r.record(33), freeItself, &done);
    });
    for (int i = 0; i < 20; i++) arcturus_engine_cb_commit(r.record(i % 2 ? 50 : 14), freeItself, &done);
    other.join();
    for (int i = 0; i < 10000 && done.load() != 80; i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK_EQ(done.load(), 80);
}