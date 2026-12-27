// SPDX-License-Identifier: MIT
// Scope each experiment to one exact process on the measured alioth chip.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static inline bool
hm_fp32_option(uint32_t chip, const char *name, const char *args, bool native)
{
	if (chip != 0x06050002u || !name || !*name || !args) return false;
	if (strpbrk(name, ",= \t\r\n") || !strcmp(name, "1") || !strcmp(name, "0")) return false;
	if (!native && strcmp(name, "ArcMPS")) return false;
	const char *space = " \t\r\n";
	const char *key = native ? "metal_fp32_native" : "metal_fp32_filter";
	const char *other = native ? "metal_fp32_filter" : "metal_fp32_native";
	const size_t k = strlen(key), alt = strlen(other), length = strlen(name);
	bool found = false;
	for (const char *p = args; *p;) {
		p += strspn(p, space);
		const size_t n = strcspn(p, space);
		if (n >= alt && !memcmp(p, other, alt) && (n == alt || p[alt] == '=')) return false;
		if (n >= k && !memcmp(p, key, k) && (n == k || p[k] == '=')) {
			if (found || n - k != length + 1 || memcmp(p + k + 1, name, length)) return false;
			found = true;
		}
		p += n;
	}
	return found;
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
