/* No clocks or device needed to test the phase order and time window. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../drivers/iokit/SurfaceSnapshot.h"
#include "../drivers/iokit/GPUCost.h"

static void
snapshots(void)
{
	for (unsigned mode = 0; mode < 4; ++mode) {
		unsigned char saved[] = {0xa5, 1, 2, 3, 4, 0x5a};
		unsigned char client[] = {5, 6, 7, 8};
		uint32_t seed = snapshot_published_seed(mode, 0, 1);
		bool first = true;
		assert(snapshot_traced(mode) == (mode == 1 || mode == 2));
		assert(seed == (mode == 2 ? 1u : 0u));
		/* The client has already reused the handoff bytes. Waiting for a
		 * writer must not consume the first check or expose partial data. */
		assert(snapshot_refresh(&seed, &first, 1, 2, true, saved+1, client, 4) == SNAP_WRITER);
		assert(first && saved[1] == 1);
		enum snapshot_reason firstRead = snapshot_refresh(&seed, &first, 1, 0, true, saved+1, client, 4);
		assert(firstRead == (mode == 2 ? SNAP_FIRST_REUSE : SNAP_FIRST_COPY));
		assert(snapshot_copied(firstRead) == (mode != 2));
		assert(!first && seed == 1);
		assert(!memcmp(saved+1, mode == 2 ? "\1\2\3\4" : "\5\6\7\10", 4));
		memset(client, 0x9c, 4);
		assert(snapshot_refresh(&seed, &first, 1, 0, false, saved+1, client, 4) == SNAP_UNCHANGED);
		assert(saved[1] != client[0]);
		assert(snapshot_refresh(&seed, &first, 2, 1, false, saved+1, client, 4) == SNAP_WRITER);
		assert(seed == 1 && saved[1] != client[0]);
		assert(snapshot_refresh(&seed, &first, 3, 0, false, saved+1, client, 4) == SNAP_SUBMIT);
		assert(snapshot_copied(SNAP_SUBMIT) && seed == 3 && !memcmp(saved+1, client, 4));
		assert(snapshot_refresh(&seed, &first, 3, 0, true, saved+1, client, 4) == SNAP_UNCHANGED);
		/* A real write before the first import must replace the handoff. */
		first = true;
		seed = snapshot_published_seed(mode, 0, 1);
		client[3] = 42;
		assert(snapshot_refresh(&seed, &first, 3, 0, true, saved+1, client, 4) == SNAP_IMPORT);
		assert(snapshot_copied(SNAP_IMPORT) && seed == 3 && saved[4] == 42);
		seed = UINT32_MAX;
		assert(snapshot_refresh(&seed, &first, 0, 0, false, saved+1, client, 4) == SNAP_SUBMIT);
		assert(seed == 0 && saved[0] == 0xa5 && saved[5] == 0x5a);
	}
	assert(!snapshot_copied(SNAP_WRITER) && !snapshot_copied(SNAP_UNCHANGED));
	assert(snapshot_published_seed(2, 3, 9) == 9);
}

int
main(void)
{
	snapshots();
	struct gpu_cost_ranges r = {0};
	gpu_cost_page(&r, 8, true);
	gpu_cost_page(&r, 9, false);
	gpu_cost_page(&r, 12, true);
	gpu_cost_page(&r, 13, false);
	assert(r.firstRead == 9 && r.firstWrite == 8 && r.scan == 0);
	gpu_cost_surface(&r, 10444800, true, false, true, true);
	assert(r.seen == 10444800 && r.expired == 0);
	gpu_cost_surface(&r, 10444800, true, false, false, true);
	gpu_cost_surface(&r, 4096, true, true, true, true);
	assert((r.surface >> 10) == 20400 && r.scan == r.surface);
	assert(r.seen == 10444800 && r.expired == 10444800 && r.snapshot == 4096);
	gpu_cost_surface(&r, 1024, false, false, true, false);
	gpu_cost_surface(&r, 1024, true, false, false, false);
	assert(r.firstRead == 9 && r.firstWrite == 8 && (r.scan >> 10) == 20401);
	assert(r.surface == r.scan + 1024 && r.expired + r.seen == r.surface - 2048);
	char line[192];
	const unsigned u = ~0u;
	int n = snprintf(line, sizeof(line), GPU_COST_RANGES_LINE, u,u,u,u,u,u,u,u,u,u,u);
	assert(n > 0 && n < (int)sizeof(line) && line[n-2] == '!');
	struct gpu_cost record;
	assert(!gpu_cost_begin_pair(&record, 0, 434, 434000000));
	assert(!gpu_cost_begin_pair(&record, ~0u, 434, 434000000));
	assert(!gpu_cost_begin_pair(&record, 412, 0, 434000000));
	assert(!gpu_cost_begin_pair(&record, 412, 415, 416000000));
	assert(!gpu_cost_begin_pair(&record, 412, 86401, 86401000000ull));
	assert(gpu_cost_begin_pair(&record, 412, 434, 412000000));
	assert(!gpu_cost_begin_pair(&record, 412, 434, 416000000));
	assert(!gpu_cost_begin_pair(&record, 412, 434, 433999999));
	assert(gpu_cost_begin_pair(&record, 412, 434, 434000000));
	assert(record.at == 434000000 && !record.next);
	assert(gpu_cost_begin_pair(&record, 412, 434, 437999999));
	assert(!gpu_cost_begin_pair(&record, 412, 434, 438000000));
	const uint64_t start = 608000000;
	assert(!gpu_cost_begin(&record, 0, 0));
	assert(!gpu_cost_begin(&record, 86401, 86401000000ull));
	assert(!gpu_cost_begin(&record, 608, start - 1));
	assert(!gpu_cost_begin(&record, 608, start + 4000000));
	assert(gpu_cost_begin(&record, 608, start + 3999999));
	assert(gpu_cost_begin(&record, 608, start));
	const enum gpu_cost_phase order[] = {
		GPU_COST_COPY, GPU_COST_LOCK, GPU_COST_SCAN, GPU_COST_FAIR,
		GPU_COST_FLUSH, GPU_COST_CHECK, GPU_COST_RING, GPU_COST_TAIL
	};
	uint64_t now = start;
	for (unsigned i = 0; i < sizeof(order) / sizeof(*order); i++) {
		now += i * 1000u;
		gpu_cost_mark(&record, order[i], now);
		assert(record.us[order[i]] == i * 1000u);
	}
	assert(record.next == GPU_COST_COUNT);
	assert(gpu_cost_begin(&record, 608, start));
	gpu_cost_mark(&record, GPU_COST_LOCK, start);
	assert(record.next > GPU_COST_COUNT);
	assert(gpu_cost_begin(&record, 608, start));
	gpu_cost_mark(&record, GPU_COST_COPY, start - 1);
	assert(record.next > GPU_COST_COUNT);
	puts("Submission cost phases and window OK");
	return 0;
}
