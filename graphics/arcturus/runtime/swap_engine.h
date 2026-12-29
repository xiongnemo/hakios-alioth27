// SPDX-License-Identifier: MIT
// backboardd-only observation. All times on the wire except the epoch are
// positive microseconds from the window start plus one. Zero is unknown.
#pragma once
#include "fp32_probe.h"

enum { HM_SG_WINDOW = 4, HM_SG_GRACE = 2, HM_SG_CBS = 768, HM_SG_CALLS = 3072 };

static inline uint64_t
hm_trace_epoch(uint32_t chip, const char *name, const char *args, const char *key)
{
	const char *at;
	size_t n;
	if (chip != 0x06050002u || !name || strcmp(name, "backboardd") ||
	    !hm_device_option(args, key, &at, &n) || !n || n > 5 || *at == '0') return 0;
	unsigned sec = 0;
	for (size_t i = 0; i < n; i++) {
		if (at[i] < '0' || at[i] > '9') return 0;
		sec = 10 * sec + (at[i] - '0');
	}
	return sec <= 86400 ? (uint64_t)sec * 1000000 : 0;
}

static inline uint64_t
hm_sg_epoch(uint32_t chip, const char *name, const char *args)
{
	const char *guard, *pairs;
	size_t g, p;
	if (!args ||
	    !hm_device_option(args, "fb_swap_guard", &guard, &g) || g != 1 || (*guard != '1' && *guard != '2') ||
	    !hm_device_option(args, "fb_swap_pairs", &pairs, &p) || p != 1 || *pairs != '1') return 0;
	return hm_trace_epoch(chip, name, args, "metal_sg_at");
}

static inline uint32_t
hm_sg_delta(uint64_t epoch, uint64_t us)
{
	return epoch && us >= epoch && us - epoch < UINT32_MAX ? (uint32_t)(us - epoch + 1) : 0;
}

static inline bool
hm_sg_inside(uint64_t epoch, uint64_t us)
{
	return epoch && us >= epoch && us - epoch < HM_SG_WINDOW * 1000000;
}

/* Zero when the second window is absent, too early, or overlaps. */
static inline uint64_t
hm_cost_second(uint64_t first, uint64_t second)
{
	return first && second > first && second - first >= HM_SG_WINDOW * 1000000 ? second : 0;
}

static inline unsigned
hm_cost_window(uint64_t first, uint64_t second, uint64_t now)
{
	return hm_sg_inside(first, now) ? 1u : hm_sg_inside(hm_cost_second(first, second), now) ? 2u : 0u;
}

// A submitted buffer may have more than one IOSurface output. In this
// case only the kernel's fence stamp can identify the affected layer.
static inline uint32_t
hm_sg_target(uint32_t seen, uint32_t sid)
{
	return !sid ? seen : !seen || seen == sid ? sid : UINT32_MAX;
}

// All numbers in records are hex. One IOLog line can lose everything
// above 191 bytes. Include hm_print's process header when checking this.
#define HM_SG_CB "sgE: c %x %x %x %llx %x %x %x %x %x %x %x %c %x %x %x %x!\n"
#define HM_SG_CALL "sgE: h %x %x %c %llx %x %x %x %x %x %x!\n"
