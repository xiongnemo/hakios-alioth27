// SPDX-License-Identifier: MIT
// CPU-authored indirect commands. Metal's enum values are checked in the adapter.
#pragma once

#include "fp32_probe.h"

enum {
	HM_ICB_DRAW = 1, HM_ICB_INDEXED = 2, HM_ICB_GROUPS = 32, HM_ICB_THREADS = 64,
	HM_ICB_RENDER = HM_ICB_DRAW | HM_ICB_INDEXED, HM_ICB_COMPUTE = HM_ICB_GROUPS | HM_ICB_THREADS,
	HM_ICB_SLOTS = 4096, HM_ICB_BUFFERS = 31
};

struct hm_icb_layout {
	uint64_t types, count, primary, fragment;
	bool compute, inherit_pipeline, inherit_buffers;
};

struct hm_icb_slot {
	unsigned op;
	bool invalid, pipeline, empty;
};

static inline bool
hm_icb_enabled(uint32_t chip, const char *name, const char *args, bool compute)
{
	return hm_metal_option(chip, name, args, compute ? "metal_icb_compute" : "metal_icb_render");
}

static inline bool
hm_icb_layout_ok(const struct hm_icb_layout *d, bool compute_on, bool render_on)
{
	uint64_t allowed = d->compute ? HM_ICB_COMPUTE : HM_ICB_RENDER;
	return (d->compute ? compute_on : render_on) && d->types && !(d->types & ~allowed) &&
	       d->count && d->count <= HM_ICB_SLOTS && d->primary <= HM_ICB_BUFFERS &&
	       d->fragment <= HM_ICB_BUFFERS && (!d->compute || !d->fragment);
}

static inline bool
hm_icb_binding(const struct hm_icb_layout *d, bool fragment, uint64_t index, uint64_t offset, uint64_t size)
{
	return !d->inherit_buffers && (!d->compute || !(offset & 3)) && index < (fragment ? d->fragment : d->primary) && offset < size;
}

static inline bool
hm_icb_record(const struct hm_icb_layout *d, struct hm_icb_slot *s, unsigned op)
{
	if (s->invalid || s->op || !op || (op & (op - 1)) || !(op & d->types) ||
	    d->inherit_pipeline == s->pipeline) {
		s->invalid = true;
		return false;
	}
	s->op = op;
	return true;
}

static inline void
hm_icb_reset(struct hm_icb_slot *s)
{
	s->op = 0;
	s->invalid = s->pipeline = s->empty = false;
}

/* A command that draws or dispatches nothing is legal Metal, and an application turns one off that way
 * (instanceCount 0). It is recorded and then passed over like a hole. */
static inline bool
hm_icb_record_empty(const struct hm_icb_layout *d, struct hm_icb_slot *s, unsigned op)
{
	if (!hm_icb_record(d, s, op)) return false;
	s->empty = true;
	return true;
}

/* Build the entire index list before emitting anything. An empty slot is a
 * hole, an invalid slot rejects the whole range. count never wraps. */
static inline int
hm_icb_plan(const struct hm_icb_layout *d, const struct hm_icb_slot *slots, bool compute,
            bool parent_pipeline, uint64_t start, uint64_t count, uint16_t *indices)
{
	if (compute != d->compute || d->count > HM_ICB_SLOTS || !hm_binding_range(start, count, d->count)) return -1;
	int n = 0;
	for (uint64_t i = start; i < start + count; ++i) {
		const struct hm_icb_slot *s = slots + i;
		if (s->invalid) return -1;
		if (!s->op || s->empty) continue;
		if (!(s->op & d->types) || (s->op & (s->op - 1)) ||
		    (d->inherit_pipeline ? (!parent_pipeline || s->pipeline) : !s->pipeline)) return -1;
		indices[n++] = (uint16_t)i;
	}
	return n;
}

static inline bool
hm_icb_draw_ok(uint64_t primitive, uint64_t start, uint64_t count, uint64_t instances, uint64_t base)
{
	return primitive <= 4 && count && count <= UINT32_MAX && start <= UINT32_MAX - (count - 1) &&
	       instances && instances <= UINT32_MAX && base <= UINT32_MAX - (instances - 1);
}

static inline bool
hm_icb_indices_ok(uint64_t type, uint64_t offset, uint64_t count, uint64_t bytes, int64_t base, bool negative)
{
	if (type > 1 || !hm_base_fits(base) || (base < 0 && !negative)) return false;
	uint64_t width = type ? 4 : 2;
	return !(offset % width) && offset <= bytes && count <= (bytes - offset) / width;
}

static inline bool
hm_icb_grid_ok(const uint64_t grid[3], const uint64_t group[3], bool threads, uint64_t limit)
{
	for (unsigned i = 0; i < 3; ++i) {
		if (!group[i] || group[i] > limit || group[i] > UINT32_MAX ||
		    !grid[i] || grid[i] > UINT32_MAX / (threads ? 1 : group[i])) return false;
		limit /= group[i];
	}
	return true;
}
