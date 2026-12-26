// SPDX-License-Identifier: MIT
// Scope the experiment to one test executable on the measured alioth chip.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static inline bool
hm_fp32_probe_requested(uint32_t chip, const char *name, const char *args)
{
	if (chip != 0x06050002u || !name || strcmp(name, "ArcMPS") || !args) return false;
	const char *space = " \t\r\n";
	const char key[] = "metal_fp32_filter";
	const char value[] = "=ArcMPS";
	const size_t k = sizeof(key) - 1;
	bool found = false;
	for (const char *p = args; *p;) {
		p += strspn(p, space);
		const size_t n = strcspn(p, space);
		if (n >= k && !memcmp(p, key, k) && (n == k || p[k] == '=')) {
			if (found || n - k != sizeof(value) - 1 || memcmp(p + k, value, n - k)) return false;
			found = true;
		}
		p += n;
	}
	return found;
}
