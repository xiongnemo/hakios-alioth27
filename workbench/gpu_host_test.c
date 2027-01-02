/* The actual range and access checks used by the GPU user client. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../drivers/iokit/GPUDisjoint.h"
#include "../drivers/iokit/GPUHost.h"
#include "../drivers/iokit/GPURecovery.h"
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

/* Run the actual stamp book against the independent pair walk, including
 * physical aliases, noncontiguous extents and reuse in a different order. */
static struct gpu_stamp_bank pools[4];
static unsigned given;
static struct gpu_stamp_bank *bank(void)
{
	if (given == 4) return NULL;
	return &pools[given++];
}

static bool stamped(const struct gpu_stamp *a, const struct gpu_stamp *b)
{
	if (a->serial > b->serial) return stamped(b, a);
	const uint32_t mask = gpu_stamp_bits(a->serial);
	return a->serial && a->serial != b->serial && (b->prior & mask) != mask;
}

static void stamp_contract(void)
{
	static gpu_stamp_bank_ptr banks[GPU_STAMP_BANKS];
	static struct gpu_stamp_book book = {0, banks};
	static struct gpu_page_set exact;
	const uint64_t p = 16384, wrap = GPU_STAMP_BANKS * GPU_STAMP_ROWS * p;
	struct page_segment base[] = {{2 * p, p}, {7 * p, p}, {7 * p, p}, {0, 0}};
	struct page_segment tail[] = {{p + 1, p}, {0, 0}};
	struct page_segment distant[] = {{6 * p, p}, {0, 0}};
	struct page_segment collision[] = {{wrap + 2 * p, p}, {0, 0}};
	struct gpu_stamp a = {0}, b = {0}, c = {0}, d = {0}, missing = {0};
#define STAMP(out, obj, bytes, budget, fn) \
	gpu_stamp_walk(&book, out, obj, bytes, p, test_segment, test_clock, budget, fn)
	assert(STAMP(&a, base, 3*p, 1000, bank));
	assert(!STAMP(&a, base, 3*p, 1000, bank));
	/* Different segment boundaries must not subtract another handle's
	 * reference. Two owners, first released in two half-page segments. */
	struct page_segment one[] = {{16*p, p}, {0, 0}};
	struct page_segment split[] = {{16*p, p/2}, {16*p+p/2, p/2}, {0, 0}};
	struct gpu_stamp whole = {0}, survivor = {0}, later = {0};
	assert(STAMP(&whole, one, p, 1000, bank));
	assert(STAMP(&survivor, one, p, 1000, bank));
	assert(STAMP(&whole, split, p, 1000, NULL));
	assert(STAMP(&later, split, p, 1000, bank));
	assert(!stamped(&survivor, &later));
	assert(STAMP(&later, one, p, 1000, NULL));
	assert(STAMP(&survivor, one, p, 1000, NULL));
	assert(!book.banks[0]->rows[16].refs && !book.banks[0]->rows[16].bits);
	assert(STAMP(&b, distant, p, 1000, bank));
	assert(stamped(&a, &b) && stamped(&b, &a) && !stamped(&a, &a));
	assert(STAMP(&c, tail, p, 1000, bank));
	assert(!stamped(&a, &c) && stamped(&b, &c));
	assert(STAMP(&d, collision, p, 1000, bank));
	assert(!stamped(&d, &a)); /* folding never grants a proof */
	assert(gpu_compare_pages(&exact, base, 3*p, collision, p, p, test_segment, test_clock, 1000)
	    == GPU_PAGES_SEPARATE);
	assert(STAMP(&d, collision, p, 1000, NULL));
	assert(STAMP(&c, tail, p, 1000, NULL));
	assert(STAMP(&d, tail, p, 1000, bank));
	assert(!stamped(&a, &d)); /* first owner outlived two aliases */
	assert(STAMP(&d, tail, p, 1000, NULL));
	assert(STAMP(&a, base, 3*p, 1000, NULL));
	assert(STAMP(&a, base, 3*p, 1000, bank));
	assert(a.prior == gpu_stamp_bits(a.serial)); /* only its own repeated page */
	assert(gpu_stamp_bits(4) == (16u | (1u << 19)));
	assert(gpu_stamp_bits(4) == gpu_stamp_bits(244));
	assert(!STAMP(&missing, base, 3*p + 1, 1000, bank));
	assert(!STAMP(&missing, tail, p, 0, bank));
	assert(!STAMP(&missing, tail, p, 1, bank));
	assert(!STAMP(&missing, tail, (GPU_PAIR_PAGES + 1)*p, 1000, bank));
	assert(!STAMP(&missing, tail, p, 1000, NULL));
	assert(!missing.serial && !stamped(&a, &missing));
	assert(STAMP(&c, tail, p, 1000, bank));
	assert(!stamped(&c, &a)); /* partial failed walks never remove a live owner */
	struct gpu_stamp dropping = {0};
	struct page_segment long_run[] = {{1000*p, 32*p}, {0, 0}};
	assert(STAMP(&dropping, long_run, 32*p, 1000, bank));
	assert(!STAMP(&dropping, long_run, 32*p, 2, NULL));
	assert(!dropping.serial && !STAMP(&dropping, long_run, 32*p, 1000, NULL));
	const unsigned used = given;
	given = 4;
	struct page_segment full[] = {{2*GPU_STAMP_ROWS*p, p}, {0, 0}};
	assert(!STAMP(&missing, full, p, 1000, bank));
	assert(!missing.serial);
	given = used;
	/* Check every granted comparison against all live peers over churn. */
	unsigned seed = 123;
	struct page_segment chunk[30][4] = {0};
	struct gpu_stamp tag[30] = {0};
	unsigned fast = 0, aliases = 0;
	for (unsigned i = 0; i < 600; ++i) {
		const unsigned slot = (i * 17) % 30;
		if (tag[slot].serial) assert(STAMP(&tag[slot], chunk[slot], 3*p, 1000, NULL));
		for (unsigned j = 0; j < 3; ++j) {
			seed = seed * 1664525u + 1013904223u;
			chunk[slot][j] = (struct page_segment){(20 + (seed >> 24)) * p + (seed & 8191), p};
		}
		assert(STAMP(&tag[slot], chunk[slot], 3*p, 1000, bank));
		for (unsigned j = 0; j < 30; ++j) {
			if (j == slot || !tag[j].serial) continue;
			enum gpu_page_result result = gpu_compare_pages(&exact, chunk[slot], 3*p,
			    chunk[j], 3*p, p, test_segment, test_clock, 1000);
			if (result == GPU_PAGES_SHARED) ++aliases;
			if (stamped(&tag[slot], &tag[j])) {
				assert(result == GPU_PAGES_SEPARATE);
				++fast;
			}
		}
	}
	assert(fast > 10000 && aliases > 500);
	book.next = GPU_STAMP_MAX - 1;
	assert(STAMP(&d, distant, p, 1000, bank));
	assert(!STAMP(&missing, base, 3*p, 1000, bank) && !missing.serial);
#undef STAMP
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


static void recovery_waits(void)
{
	struct gpu_history h = {0};
	gpu_history_sent(&h, 44);
	assert(!gpu_history_drop(&h, 44, 21, 1));
	assert(gpu_history_drop(&h, 41, 21, 100) == 1);
	assert(gpu_history_result(&h, 41) == GPU_WAIT_OK);
	assert(gpu_history_result(&h, 42) == GPU_WAIT_TIMEOUT);
	assert(gpu_history_result(&h, 43) == GPU_WAIT_CANCEL);
	assert(gpu_history_result(&h, 44) == GPU_WAIT_CANCEL);
	assert(!gpu_history_blocked(&h, 21));
	gpu_history_sent(&h, 45);
	assert(gpu_history_result(&h, 45) == GPU_WAIT_OK);
	gpu_history_sent(&h, 46);
	assert(gpu_history_drop(&h, 45, 77, 200) == 1);
	gpu_history_sent(&h, 1110);
	assert(gpu_history_drop(&h, 1108, 21, 60000099) == 2);
	assert(gpu_history_blocked(&h, 21) && !gpu_history_blocked(&h, 77));
	assert(gpu_history_result(&h, 42) == GPU_WAIT_TIMEOUT);
	assert(gpu_history_result(&h, 45) == GPU_WAIT_OK);
	assert(gpu_history_result(&h, 46) == GPU_WAIT_TIMEOUT);
	assert(gpu_history_result(&h, 1108) == GPU_WAIT_OK);
	assert(gpu_history_result(&h, 1109) == GPU_WAIT_TIMEOUT);
	assert(gpu_history_result(&h, 1110) == GPU_WAIT_CANCEL);
	gpu_history_sent(&h, 1111);
	assert(gpu_history_drop(&h, 1110, 77, 60000200) == 1);
	assert(!gpu_history_blocked(&h, 77));
	gpu_history_sent(&h, UINT32_MAX);
	gpu_history_sent(&h, 2);
	assert(gpu_history_drop(&h, UINT32_MAX - 1, 17, 60000300) == 1);
	assert(gpu_history_result(&h, UINT32_MAX) == GPU_WAIT_TIMEOUT);
	assert(gpu_history_result(&h, 0) == GPU_WAIT_OK);
	assert(gpu_history_result(&h, 1) == GPU_WAIT_CANCEL);
	assert(gpu_history_result(&h, 2) == GPU_WAIT_CANCEL);
	gpu_history_sent(&h, 42);
	assert(gpu_history_result(&h, 42) == GPU_WAIT_OK);
	assert(gpu_history_drop(&h, 41, 99, 60000400) == 1);
	assert(gpu_history_result(&h, 42) == GPU_WAIT_TIMEOUT);
	assert(gpu_next_fence(UINT32_MAX) == 1);
}

int main(void)
{
	recovery_waits();
	page_contract();
	stamp_contract();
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
		/* drawing into a page on the panel: the window server's own compressed page is drawn into once it was waited for in
		 * vain, half of a live pair is not, and another program's import of a compressed page never */
		for (unsigned access = 0; access < 4; access++) {
			const bool reads = access == MSM_SUBMIT_BO_READ;
			assert(!gpu_shown_refused(readers, access, false, true));
			assert(gpu_shown_refused(readers, access, true, true) == !reads);
			assert(gpu_shown_refused(readers, access, false, false) == (readers && !reads));
			assert(gpu_shown_refused(readers, access, true, false) == (readers && !reads));
		}
	}
	/* a compressed page is left by the panel when another picture is queued, however late: longer than that one's own work */
	assert(gpu_shown_wait(false, 0) == 100 && gpu_shown_wait(false, 3) == 100 && gpu_shown_wait(true, 0) == 100);
	assert(gpu_shown_wait(true, 1) >= 1000 && gpu_shown_wait(true, 3) == gpu_shown_wait(true, 1));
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
	puts("gpu_host_test: page stamps, physical pages, ranges and read-only submissions passed");
}
