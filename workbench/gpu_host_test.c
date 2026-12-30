/* The actual range and access checks used by the GPU user client. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../drivers/iokit/GPUDisjoint.h"
#include "../drivers/iokit/GPUHost.h"
#include "../drivers/iokit/MiniIOShot.h"

struct page_segment {
	uint64_t phys, bytes;
};

static uint64_t ticks;

static uint64_t test_clock(void)
{
	return ticks++;
}

/* A missing segment simulates an incomplete wire. */
static uint64_t test_segment(void *source, uint64_t offset, uint64_t *bytes)
{
	const struct page_segment *s = source;
	while (s->bytes && offset >= s->bytes) {
		offset -= s->bytes;
		++s;
	}
	if (!s->bytes) return 0;
	assert(!offset);
	*bytes = s->bytes;
	return s->phys;
}

static void page_contract(void)
{
	assert(!gpu_pair_handle(0, 8192) && !gpu_pair_handle(8193, 8192));
	assert(!gpu_pair_handle((1ull << 32) | 1, 8192) && !gpu_pair_handle(UINT64_MAX, 8192));
	assert(gpu_pair_handle(1, 8192) == 1 && gpu_pair_handle(8192, 8192) == 8192);
	static struct gpu_page_set set;
	const uint64_t page = 16384, max = GPU_PAIR_PAGES * page;
	struct page_segment a[] = {{page + 42, page}, {7 * page, page}, {7 * page, page}, {0, 0}};
	struct page_segment b[] = {{10 * page, 2 * page}, {3 * page, page}, {0, 0}};
#define COMPARE(n, m) gpu_compare_pages(&set, a, n, b, m, page, test_segment, test_clock, 10000)
	assert(COMPARE(3 * page, 3 * page) == GPU_PAGES_SEPARATE);
	/* A physically distinct 4 KiB subpage still belongs to the same Darwin page. */
	b[1] = (struct page_segment){2 * page + 8192, 4096};
	assert(COMPARE(3 * page, 2 * page + 4096) == GPU_PAGES_SHARED);
	assert(gpu_compare_pages(&set, b, 2 * page + 4096, a, 3 * page,
	    4096, test_segment, test_clock, 10000) == GPU_PAGES_SEPARATE);
	b[1] = (struct page_segment){6 * page, page + 1};
	assert(COMPARE(3 * page, 3 * page + 1) == GPU_PAGES_SHARED);
	/* A hit must not hide an invalid tail on either side. */
	assert(COMPARE(3 * page, 3 * page + 2) == GPU_PAGES_UNKNOWN);
	assert(COMPARE(3 * page + 1, 3 * page + 1) == GPU_PAGES_UNKNOWN);
	assert(COMPARE(3 * page, 3 * page) == GPU_PAGES_UNKNOWN);
	b[1] = (struct page_segment){0, page};
	assert(COMPARE(3 * page, 3 * page) == GPU_PAGES_UNKNOWN);
	b[1].phys = UINT64_MAX - 1;
	assert(COMPARE(3 * page, 3 * page) == GPU_PAGES_UNKNOWN);
	a[0] = (struct page_segment){page, max};
	b[0] = (struct page_segment){page + max, max};
	assert(COMPARE(max, max) == GPU_PAGES_SEPARATE);
	assert(COMPARE(max, max + 1) == GPU_PAGES_UNKNOWN);
	assert(COMPARE(0, max) == GPU_PAGES_UNKNOWN);
	assert(gpu_compare_pages(&set, a, max, b, max, page, test_segment,
	    test_clock, 2) == GPU_PAGES_TIMEOUT);
	/* Unaligned first page makes one extra page even within the byte budget. */
	++a[0].phys;
	assert(COMPARE(max, max) == GPU_PAGES_UNKNOWN);
	/* Equal folded hash inputs still require full physical key matches.
	 * Exhausting a probe chain cannot establish separation. */
	struct page_segment collisions[66] = {0};
	for (unsigned i = 1; i <= 65; ++i) {
		uint64_t key = ((uint64_t)i << 32) | i;
		collisions[i - 1] = (struct page_segment){(key - 1) * page, page};
	}
	assert(gpu_compare_pages(&set, collisions, 63 * page, &collisions[63], page, page,
	    test_segment, test_clock, 10000) == GPU_PAGES_SEPARATE);
	assert(gpu_compare_pages(&set, collisions, 64 * page, &collisions[63], page, page,
	    test_segment, test_clock, 10000) == GPU_PAGES_SHARED);
	assert(gpu_compare_pages(&set, collisions, 64 * page, &collisions[64], page, page,
	    test_segment, test_clock, 10000) == GPU_PAGES_UNKNOWN);
#undef COMPARE
}

static void shot_contract(void)
{
	struct scan_shot_call r = { 2, 1, 18, 27, 99 };
	assert(sizeof(r) == 24 && SCAN_SHOT_ALLOC == 10452992);
	assert(scan_shot_pending(2, 1) && !scan_shot_pending(0, 1) && !scan_shot_pending(2, 2) &&
	    !scan_shot_pending(2, ~2ull) && !scan_shot_pending(1ull << 63, 0));
	assert(!scan_shot_page(0, 0, ~0ULL) && !scan_shot_page(~0ULL - 16383, 0, ~0ULL));
	assert(!scan_shot_page(16384, 32768, 65536) && !scan_shot_page(16384, 16384, 1));
	assert(scan_shot_page(32768, 16384, 32768));
	for (int wrong = -1; wrong < 12; ++wrong) {
		struct scan_shot_call x = r;
		if (wrong == 0) x.ticket = 1;
		if (wrong == 1) x.op = 2;
		if (wrong == 2) x.sid = 0;
		if (wrong == 3) x.handle = 0;
		if (wrong == 4) x.fence = 0;
		assert(scan_shot_result(&x, 2, wrong == 5 ? 98 : 99, wrong == 6 ? 98 : 99,
		    wrong != 7, wrong != 8, wrong != 9, SCAN_SHOT_ALLOC - (wrong == 10),
		    SCAN_SHOT_WC | (wrong == 11 ? MSM_BO_GPU_READONLY : 0)) == (wrong == -1));
	}
}

int main(void)
{
	page_contract();
	shot_contract();
	/* A submission racing the wait must not acquire a reader on an old generation. */
	assert(gpu_pair_ready(7, 8, 7, 8, true, true));
	assert(!gpu_pair_ready(7, 8, 9, 8, true, true));
	assert(!gpu_pair_ready(7, 8, 7, 9, true, true));
	assert(!gpu_pair_ready(7, 8, 7, 8, true, false));
	assert(!gpu_pair_ready(7, 8, 7, 8, false, true));
	assert(!gpu_pair_ready(0, 8, 0, 8, true, true));
	for (unsigned readers = 0; readers < 3; readers++) {
		assert(gpu_pair_permits(readers, MSM_SUBMIT_BO_READ));
		assert(gpu_pair_permits(readers, 0) == !readers);
		assert(gpu_pair_permits(readers, MSM_SUBMIT_BO_WRITE) == !readers);
		assert(gpu_pair_permits(readers, MSM_SUBMIT_BO_WRITE | MSM_SUBMIT_BO_READ) == !readers);
	}
	struct gpu_host_span s;
	const uint32_t ro = MSM_BO_GPU_READONLY, host = GPU_BUFFER_HOST;
	assert(gpu_host_range(0x12000, 10752, ro, 16384, &s));
	assert(s.start == 0x10000 && s.from == 8192 && s.size == 12288 && s.length == 32768 && s.readOnly);
	assert(gpu_host_range(0x12000, 10752, ro, 4096, &s));
	assert(s.from == 0 && s.start == 0x12000 && s.length == 12288);
	assert(gpu_host_range(0x10000, 65536, 0, 16384, &s));
	assert(!s.readOnly && s.length == 65536 && s.size == s.length);
	assert(gpu_host_range(0x10000, 65536, ro, 16384, &s) && s.readOnly);
	assert(!gpu_host_range(0x12001, 1, ro, 16384, &s));
	assert(!gpu_host_range(0x12000, 0, ro, 16384, &s));
	assert(!gpu_host_range(0x12000, UINT64_MAX, ro, 16384, &s));
	assert(!gpu_host_range(UINT64_MAX - 4095, 4096, ro, 16384, &s));
	assert(!gpu_host_range(UINT64_MAX - 4095, 1, ro, 16384, &s));
	assert(!gpu_host_range(0x12000, GPU_BUFFER_MAX + 1, 0, 16384, &s));
	assert(!gpu_host_range(0x12000, 1, ro, 6144, &s));
	assert(gpu_host_permits(host | ro, MSM_SUBMIT_BO_READ));
	assert(!gpu_host_permits(host | ro, 0));
	assert(!gpu_host_permits(host | ro, MSM_SUBMIT_BO_WRITE));
	assert(!gpu_host_permits(host | ro, MSM_SUBMIT_BO_READ | MSM_SUBMIT_BO_WRITE));
	assert(!gpu_host_permits(host | ro, 0x8000 | MSM_SUBMIT_BO_WRITE));
	assert(gpu_host_permits(host, MSM_SUBMIT_BO_WRITE));
	assert(gpu_host_permits(ro, MSM_SUBMIT_BO_WRITE));
	puts("gpu_host_test: physical pages, ranges and read-only submissions passed");
}
