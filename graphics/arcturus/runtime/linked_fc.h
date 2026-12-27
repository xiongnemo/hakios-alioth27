// SPDX-License-Identifier: MIT
// Metadata diagnostics and selection of per-function binding.
#pragma once

#include "arcturus-engine/arcturus_engine.h"
#include "fp32_probe.h"

enum { HM_LINKFC_LIMIT = 64, HM_LINKFC_CONSTANTS = 64, HM_LINKFC_SLOTS = 16 };

static inline bool
hm_linkfc_requested(const char *name, const char *args)
{
	const char *value, *alias;
	size_t n, k;
	if (!hm_device_process(name) ||
	    !hm_device_option(args, "metal_linkfc", &value, &n) ||
	    !hm_device_option(args, "arcturus_linkfc", &alias, &k) ||
	    (!!value == !!alias)) return false;
	return value ? n == strlen(name) && !memcmp(value, name, n)
	             : k == strlen(name) && !memcmp(alias, name, k);
}

/* Explicit comparison only. No global selector or process-list prefix. */
static inline bool
hm_linkscope_requested(uint32_t chip, const char *name, const char *args)
{
	const char *value;
	size_t n;
	return chip == 0x06050002u && hm_device_process(name) &&
	    hm_device_option(args, "metal_linkscope", &value, &n) && value &&
	    n == strlen(name) && !memcmp(value, name, n);
}

struct hm_linkfc_counts {
	unsigned same, conflict, missing;
};

/* Count each supplied linked value against the entry's last assignment
 * to that index. Compare all four zero-padded words, excluding struct
 * padding. Identical bits say nothing about the declared Metal types. */
static inline struct hm_linkfc_counts
hm_linkfc_compare(const arcturus_engine_constant *entry, unsigned n,
                  const arcturus_engine_constant *linked, unsigned m)
{
	struct hm_linkfc_counts result = { 0, 0, 0 };
	for (unsigned i = 0; i < m; ++i) {
		unsigned j = n;
		while (j && entry[j - 1].index != linked[i].index) --j;
		if (!j) {
			++result.missing;
		} else if (entry[j - 1].bits == linked[i].bits &&
		           !memcmp(entry[j - 1].more, linked[i].more, sizeof(linked[i].more))) {
			++result.same;
		} else {
			++result.conflict;
		}
	}
	return result;
}

/* One budget across the device's synchronous and asynchronous pipelines. */
static inline bool
hm_linkfc_reserve(unsigned *used)
{
	unsigned n = __atomic_load_n(used, __ATOMIC_RELAXED);
	while (n < HM_LINKFC_LIMIT) {
		if (__atomic_compare_exchange_n(used, &n, n + 1, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
			return true;
	}
	return false;
}
