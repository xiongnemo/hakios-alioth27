// SPDX-License-Identifier: MIT
#pragma once
#include "fp32_probe.h"
#include <stdio.h>

static inline bool
hm_seed_counts_requested(uint32_t chip, const char *args)
{
	const char *v;
	size_t n;
	return chip == 0x06050002 && hm_device_option(args, "metal_phases", &v, &n) &&
	    v && n == 6 && !memcmp(v, "counts", 6);
}

struct hm_seed_counts {
	unsigned hits, cold, refused, invalid;
	uint64_t cold_us;
};

/* The compiler's phase sink also receives a bounded shader name. Never
 * print it. Only accept the final status field and numeric timing suffix. */
static inline void
hm_seed_add(struct hm_seed_counts *counts, const char *line)
{
	const char *last = NULL;
	for (const char *p = line; (p = strstr(p, " status=")) != NULL; p += 8)
		last = p + 8;
	char state[10];
	double ms;
	unsigned attempts;
	int matched = 0;
	if (!last || sscanf(last, "%9s attempts=%u total_ms=%lf air_ms=%n",
	    state, &attempts, &ms, &matched) != 3 || !matched || !(ms >= 0 && ms < 86400000.0)) {
		++counts->invalid;
	} else if (!strcmp(state, "compiled")) {
		++counts->cold;
		counts->cold_us += (uint64_t)(ms * 1000.0 + 0.5);
	} else if (!strcmp(state, "hit")) {
		++counts->hits;
	} else if (!strcmp(state, "refused")) {
		++counts->refused;
	} else {
		++counts->invalid;
	}
}
