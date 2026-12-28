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

// One thread per live CPU command. The first two input words name the
// original slot (holes count) and the capacity. Invalid GPU ranges must
// leave every count zero. Never use an untrusted range as an address.
static inline bool
hm_icb_gpu_on(uint32_t chip, const char *name, const char *args)
{
	return hm_metal_option(chip, name, args, "metal_icb_gpu");
}

static inline bool
hm_icb_range_buffer(uint64_t bytes, uint64_t offset)
{
	return !(offset & 3) && offset <= bytes && bytes - offset >= 8;
}

// Shared verbatim by the MSL kernel and the host tests. Input and output
// are trusted, separate allocations. Only the two range words are dynamic.
// (No bool in it: <stdbool.h> makes that _Bool on the way into the text, which the MSL compiler does not know.)
#define HM_ICB_GATE \
	unsigned slot = cmd[0], cap = cmd[1]; \
	unsigned take = first <= cap && count <= cap-first && slot >= first && slot-first < count; \
	for (unsigned j=0; j<5; ++j) dst[j] = take ? cmd[2+j] : 0u;
#define HM_ICB_TEXT_(...) #__VA_ARGS__
#define HM_ICB_TEXT(...) HM_ICB_TEXT_(__VA_ARGS__)
#define HM_ICB_MSL "#include <metal_stdlib>\nusing namespace metal;\n" \
	"kernel void hm_filter_icb(device const uint *range [[buffer(0)]]," \
	" device const uint *commands [[buffer(1)]], device uint *args [[buffer(2)]]," \
	" uint i [[thread_position_in_grid]]) {" \
	" uint first=range[0],count=range[1]; device const uint *cmd=commands+i*8u;" \
	" device uint *dst=args+i*8u;" HM_ICB_TEXT(HM_ICB_GATE) "}"

// Encoder ABI: header uint4 = {capacity, opcode, indexLimit, indexBytes}. Every slot
// occupies 16 words. The device never receives addresses of PM4 packets.
enum { HM_ICB_HEADER_BYTES = 16, HM_ICB_RECORD_BYTES = 64 };
static inline bool
hm_icb_gpu_layout(const struct hm_icb_layout *d)
{
	return hm_icb_layout_ok(d, true, true) && (d->inherit_buffers || d->primary || d->fragment) &&
           d->inherit_pipeline &&
	       (d->compute ? d->types == HM_ICB_GROUPS : (d->types == HM_ICB_DRAW || d->types == HM_ICB_INDEXED));
}

// A range compute filter closes a previous pass. Resume only a colour
// attachment whose samples are already saved and can be loaded again.
static inline bool
hm_icb_can_split(bool parallel, bool complex, unsigned samples, bool memoryless,
                 unsigned load, unsigned store)
{
    return !parallel && !complex && samples == 1 && !memoryless && load == 1 && store == 1;
}

static inline bool
hm_icb_reset_span(uint64_t capacity, uint64_t first, uint64_t count, uint64_t *offset, uint64_t *length)
{
    if (!capacity || capacity > HM_ICB_SLOTS || !hm_binding_range(first,count,capacity)) return false;
    *offset = HM_ICB_HEADER_BYTES + first * HM_ICB_RECORD_BYTES;
    *length = count * HM_ICB_RECORD_BYTES;
    return true;
}

#define HM_ICB_READ_SLOT \
	unsigned slot = i, cap = commands[0], op = commands[1]; \
	unsigned at = 4 + 16*i; \
	unsigned ok = commands[at]==op && ((op==1 && commands[at+1]==3) || \
	    (op==2 && commands[at+1]==3 && (commands[3]==2 || commands[3]==4) && \
	     commands[at+4] < commands[2] && commands[at+2] && commands[at+2] <= commands[2]-commands[at+4] && \
	     commands[at+3] && commands[at+3]-1u <= ~commands[at+6]) || \
	    (op==32 && commands[at+7]==1 && commands[at+8]==1 && commands[at+9]==1)); \
	unsigned take = ok && first <= cap && count <= cap-first && slot >= first && slot-first < count; \
	for (unsigned j=0; j<5; ++j) dst[j] = take ? commands[at+2+j] : 0u;
#define HM_ICB_ENCODE_MSL "#include <metal_stdlib>\nusing namespace metal;\n" \
	"kernel void hm_filter_icb(device const uint *range [[buffer(0)]]," \
	" device const uint *commands [[buffer(1)]], device uint *args [[buffer(2)]]," \
	" uint i [[thread_position_in_grid]]) {" \
	" uint first=range[0],count=range[1]; device uint *dst=args+i*8u;" HM_ICB_TEXT(HM_ICB_READ_SLOT) "}"
