// SPDX-License-Identifier: MIT
#pragma once

#include "fp32_probe.h"

/* Require the compositor or the pixel test by name. The latter can request
 * the compositor policy explicitly with metal_gmem_off=640. */
static inline bool
hm_gmem_prefix_requested(uint32_t chip, const char *name, const char *args, const char *probe)
{
	const char *v;
	size_t n;
	if (chip != 0x06050002u || !name || (strcmp(name, "backboardd") && strcmp(name, "ArcFetch"))) return false;
	if (!hm_device_option(args, "metal_gmem_cycle", &v, &n) || v) return false;
	if (!strcmp(name, "ArcFetch") && probe) {
		if (!hm_device_option(probe, "metal_gmem_cycle", &v, &n) || v ||
		    !hm_device_option(probe, "metal_gmem_prefix", &v, &n)) return false;
		if (v) return n == strlen(name) && !memcmp(v, name, n);
	}
	return hm_device_option(args, "metal_gmem_prefix", &v, &n) && v &&
	       n == strlen(name) && !memcmp(v, name, n);
}

/* The standard policy already counts fetching draws once and orders every draw
 * in the compositor. Those bits are not evidence of a command-line override. */
static inline unsigned
hm_gmem_default_off(const char *name)
{
	return name && !strcmp(name, "backboardd") ? (512u | 128u) : 512u;
}

static inline bool
hm_gmem_heavy_armed(const char *name, bool gmem, bool automatic, unsigned bits)
{
	/* Static groups may be disabled. Refuse canary mode and changes to the defaults. */
	return name && !strcmp(name, "backboardd") && gmem && automatic && (bits & ~(1u << 26)) == hm_gmem_default_off(name);
}

/* Only the A650 compositor. Keep experiments with an explicit draw policy separate. */
static inline bool
hm_gmem_screen_requested(uint32_t chip, const char *name, const char *args, bool native)
{
	const char *value;
	size_t n;
	if (chip != 0x06050002u || !name || strcmp(name, "backboardd") ||
	    !hm_device_option(args, native ? "metal_gmem_heavy" : "metal_gmem_native", &value, &n) || value ||
	    !hm_device_option(args, native ? "metal_gmem_native" : "metal_gmem_heavy", &value, &n) ||
	    !value || n != strlen(name) || memcmp(value, name, n)) return false;
	return hm_device_option(args, "metal_gmem_off", &value, &n) && !value &&
	       hm_device_option(args, "metal_gmem_draws", &value, &n) && !value &&
	       hm_device_option(args, "metal_gmem_cycle", &value, &n) && !value;
}

/* Allow the native route in both arms. Do not change its history or thresholds. */
static inline bool
hm_gmem_layout_requested(uint32_t chip, const char *name, const char *args, const char *trial)
{
	const char *v;
	size_t n;
	if (chip != 0x06050002u || !name || strcmp(name, "backboardd")) return false;
	bool selected = false;
	const char *const trials[] = { "metal_gmem_single", "metal_gmem_grid", "metal_gmem_scroll" };
	for (unsigned i = 0; i < sizeof(trials)/sizeof(*trials); ++i) {
		if (!hm_device_option(args, trials[i], &v, &n)) return false;
		if (trial && strcmp(trials[i], trial) == 0) {
			selected = true;
			if (!v || n != strlen(name) || memcmp(v, name, n)) return false;
		} else if (v) return false;
	}
	if (!selected || !hm_device_option(args, "metal_gmem_native", &v, &n)) return false;
	if (v) return hm_gmem_screen_requested(chip, name, args, true);
	return hm_device_option(args, "metal_gmem_off", &v, &n) && !v &&
	       hm_device_option(args, "metal_gmem_draws", &v, &n) && !v &&
	       hm_device_option(args, "metal_gmem_cycle", &v, &n) && !v &&
	       hm_device_option(args, "metal_gmem_heavy", &v, &n) && !v;
}

static inline bool
hm_gmem_grid_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_gmem_layout_requested(chip, name, args, "metal_gmem_grid");
}

static inline bool
hm_gmem_single_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_gmem_layout_requested(chip, name, args, "metal_gmem_single");
}

static inline bool
hm_gmem_scroll_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_gmem_layout_requested(chip, name, args, "metal_gmem_scroll");
}

static inline bool
hm_gmem_heavy_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_gmem_screen_requested(chip, name, args, false);
}
