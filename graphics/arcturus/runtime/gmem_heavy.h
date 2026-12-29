// SPDX-License-Identifier: MIT
#pragma once

#include "fp32_probe.h"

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
hm_gmem_layout_requested(uint32_t chip, const char *name, const char *args, bool scroll)
{
	const char *v;
	size_t n;
	if (chip != 0x06050002u || !name || strcmp(name, "backboardd") ||
	    !hm_device_option(args, scroll ? "metal_gmem_grid" : "metal_gmem_scroll", &v, &n) || v ||
	    !hm_device_option(args, scroll ? "metal_gmem_scroll" : "metal_gmem_grid", &v, &n) ||
	    !v || n != strlen(name) || memcmp(v, name, n))
		return false;
	if (!hm_device_option(args, "metal_gmem_native", &v, &n)) return false;
	if (v) return hm_gmem_screen_requested(chip, name, args, true);
	return hm_device_option(args, "metal_gmem_off", &v, &n) && !v &&
	       hm_device_option(args, "metal_gmem_draws", &v, &n) && !v &&
	       hm_device_option(args, "metal_gmem_cycle", &v, &n) && !v &&
	       hm_device_option(args, "metal_gmem_heavy", &v, &n) && !v;
}

static inline bool
hm_gmem_grid_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_gmem_layout_requested(chip, name, args, false);
}

static inline bool
hm_gmem_scroll_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_gmem_layout_requested(chip, name, args, true);
}

static inline bool
hm_gmem_heavy_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_gmem_screen_requested(chip, name, args, false);
}
