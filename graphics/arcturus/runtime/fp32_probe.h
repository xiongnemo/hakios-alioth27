// SPDX-License-Identifier: MIT
// Device policy is selected before any background cache lookup.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* A missing token has a NULL value. Bare, empty and repeated keys are
 * ambiguous and must never turn a feature on. Scan the whole argument list. */
static inline bool
hm_device_option(const char *args, const char *key, const char **value, size_t *length)
{
	const char *space = " \t\r\n";
	const size_t k = strlen(key);

	*value = NULL;
	*length = 0;
	if (!args) return false;
	for (const char *p = args; *p;) {
		p += strspn(p, space);
		const size_t n = strcspn(p, space);
		if (n >= k && !memcmp(p, key, k) && (n == k || p[k] == '=')) {
			if (*value || n <= k + 1) return false;
			*value = p + k + 1;
			*length = n - k - 1;
		}
		p += n;
	}
	return true;
}

static inline bool
hm_device_process(const char *name)
{
	return name && *name && !strpbrk(name, ",= \t\r\n") && strcmp(name, "1") && strcmp(name, "0");
}

/* The older public-only experiment remains confined to its own client.
 * Its presence suppresses the default pair throughout that comparison. */
static inline bool
hm_fp32_option(uint32_t chip, const char *name, const char *args, bool native)
{
	const char *pair, *probe;
	size_t n, k;
	if (chip != 0x06050002u || !hm_device_process(name) ||
	    !hm_device_option(args, "metal_fp32_native", &pair, &n) ||
	    !hm_device_option(args, "metal_fp32_filter", &probe, &k)) return false;
	if (!native)
		return !pair && probe && !strcmp(name, "ArcMPS") && k == strlen(name) && !memcmp(probe, name, k);
	if (probe) return false;
	if (!pair || (n == 1 && pair[0] == '1')) return true;
	return n == strlen(name) && !memcmp(pair, name, n);
}

static inline bool
hm_fp32_probe_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_fp32_option(chip, name, args, false);
}

static inline bool
hm_fp32_native_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_fp32_option(chip, name, args, true);
}

static inline bool
hm_split_locals_requested(uint32_t chip, const char *name, const char *args)
{
	const char *list;
	size_t n;
	if (!hm_device_process(name) || !hm_device_option(args, "metal_split_locals", &list, &n)) return false;
	if (!list || (n == 1 && list[0] == '1')) return chip == 0x06050002u;
	/* Preserve explicit process lists on the other chips. */
	if (n >= 255 || list[n - 1] == ',') return false;
	const size_t length = strlen(name);
	bool match = false;
	while (n) {
		const char *sep = (const char *)memchr(list, ',', n);
		const size_t part = sep ? (size_t)(sep - list) : n;
		if (!part || memchr(list, '=', part) || (part == 1 && (*list == '0' || *list == '1'))) return false;
		if (part == length && !memcmp(list, name, length)) match = true;
		if (!sep) break;
		list += part + 1;
		n -= part + 1;
	}
	return match;
}

/* Match only the verified part and a single exact process. A caller
 * override replaces the default. Raising worker QoS remains opt-in. */
static inline bool
hm_queue_option(uint32_t chip, const char *name, const char *args, bool worker)
{
	const char *value;
	size_t n;
	if (chip != 0x06050002u || !hm_device_process(name) ||
	    !hm_device_option(args, worker ? "metal_queue_qos" : "metal_inline", &value, &n))
		return false;
	if (!value) return !worker && !strcmp(name, "backboardd");
	return n == strlen(name) && !memcmp(value, name, n);
}
