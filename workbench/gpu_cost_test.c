/* No clocks or device needed to test the phase order and time window. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "../drivers/iokit/GPUCost.h"

int
main(void)
{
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
