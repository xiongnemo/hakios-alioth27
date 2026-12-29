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

/* Use the same clock sample for both intervals. The optional interval
 * cannot arm sampling by itself or extend an overlapping window. */
static inline bool
gpu_cost_begin_pair(struct gpu_cost *sample, unsigned start, unsigned next, uint64_t now_us)
{
	return gpu_cost_begin(sample, start, now_us) ||
	    (start && start <= 86400 && next >= start + 4 && gpu_cost_begin(sample, next, now_us));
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

/* Byte ranges counted by the driver. scan/seen/expired are subsets, not
 * extra ranges. They do not prove that all aliases are uncached. */
struct gpu_cost_ranges {
	uint64_t surface, scan, seen, expired, snapshot, client, other;
	unsigned firstRead, firstWrite;
};

static inline void
gpu_cost_page(struct gpu_cost_ranges *r, unsigned sid, bool writes)
{
	unsigned *first = writes ? &r->firstWrite : &r->firstRead;
	if (!*first) *first = sid;
}

static inline void
gpu_cost_surface(struct gpu_cost_ranges *r, uint64_t bytes, bool scan, bool snapshot, bool seen, bool unchanged)
{
	if (snapshot) {
		r->snapshot += bytes;
		return;
	}
	r->surface += bytes;
	if (unchanged) {
		if (seen) r->seen += bytes;
		else r->expired += bytes;
	}
	if (scan) r->scan += bytes;
}

/* KiB, rounded down individually. Keep the whole line in hakios_tl's 192 bytes. */
#define GPU_COST_RANGES_LINE "edR: q=%u hold=%u r=%u w=%u surf=%u scan=%u seen=%u age=%u snap=%u cli=%u bo=%u!\n"
