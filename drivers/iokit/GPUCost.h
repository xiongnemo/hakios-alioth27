/* SPDX-License-Identifier: MIT
 * gpu_cost_at=S. Disjoint intervals, in us from one monotonic clock.
 * The display hold is a subset of SCAN, never add it a second time.
 */
#pragma once

enum gpu_cost_phase {
	GPU_COST_COPY, GPU_COST_LOCK, GPU_COST_SCAN, GPU_COST_FAIR,
	GPU_COST_FLUSH, GPU_COST_CHECK, GPU_COST_RING, GPU_COST_TAIL, GPU_COST_COUNT
};

struct gpu_cost {
	uint64_t at;
	unsigned us[GPU_COST_COUNT];
	unsigned next;
};

static inline bool
gpu_cost_begin(struct gpu_cost *sample, unsigned start, uint64_t now_us)
{
	if (!start || start > 86400 || now_us / 1000000 < start || now_us / 1000000 >= start + 4)
		return false;
	sample->at = now_us;
	sample->next = 0;
	return true;
}

static inline void
gpu_cost_mark(struct gpu_cost *sample, enum gpu_cost_phase phase, uint64_t now_us)
{
	if (sample->next != (unsigned)phase || (unsigned)phase >= GPU_COST_COUNT || now_us - sample->at > 0xffffffffu) {
		sample->next = GPU_COST_COUNT + 1;
		return;
	}
	sample->us[phase] = (unsigned)(now_us - sample->at);
	sample->at = now_us;
	sample->next++;
}
