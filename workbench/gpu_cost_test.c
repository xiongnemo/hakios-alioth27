/* No clocks or device needed to test the phase order and time window. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "../drivers/iokit/GPUCost.h"

int
main(void)
{
	struct gpu_cost record;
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
