// SPDX-License-Identifier: MIT
#pragma once

#include "fp32_probe.h"

/* On A650, an explicit NAME or 1 replaces the default. Only ArcFetch
 * gets its own arguments ahead of the boot line. */
static inline bool
hm_a650_way(uint32_t chip, const char *name, const char *args, const char *own, const char *key, bool default_on)
{
	const char *v;
	size_t n;
	if (chip != 0x06050002u || !name) return false;
	if (own && strcmp(name, "ArcFetch")) own = NULL;
	if (own && !hm_device_option(own, key, &v, &n)) return false;
	if ((!own || !v) && !hm_device_option(args, key, &v, &n)) return false;
	if (!v) return default_on;
	return (n == 1 && *v == '1') || (n == strlen(name) && !memcmp(v, name, n));
}

/* Only ArcFetch supplies own. Malformed, repeated or out-of-range
 * values must never increase the amount of work replayed. */
static inline unsigned
hm_small_cap(const char *args, const char *own, const char *key, unsigned limit)
{
	const char *v = NULL;
	size_t n = 0;
	if (own && !hm_device_option(own, key, &v, &n)) return 1;
	if (!v && !hm_device_option(args, key, &v, &n)) return 1;
	return v && n == 1 && *v >= '1' && *v <= '0' + (int)limit ? (unsigned)(*v - '0') : 1;
}

static inline bool
hm_compositor_way(uint32_t chip, const char *name, const char *args, const char *own, const char *key)
{
	return hm_device_process(name) && hm_a650_way(chip, name, args, own, key, !strcmp(name, "backboardd"));
}

static inline bool
hm_cover_requested(uint32_t chip, const char *name, const char *args, const char *probe)
{
	return hm_compositor_way(chip, name, args, probe, "metal_cover");
}

/* With metal_cover: a draw goes when any one later draw covers it, not only one over the whole pass. metal_cover_part=0 leaves it out. */
static inline bool
hm_cover_part_requested(const char *name, const char *args, const char *probe, bool cover)
{
	const char *v;
	size_t n;
	if (!cover || !name) return false;
	if (!strcmp(name, "ArcFetch") && probe) {
		if (!hm_device_option(probe, "metal_cover_part", &v, &n)) return false;
		if (v) return !(n == 1 && *v == '0');
	}
	return hm_device_option(args, "metal_cover_part", &v, &n) && !(v && n == 1 && *v == '0');
}

/* Only ArcFetch itself can arm the per-command-buffer comparison.
 * Reading this from ARC_ARGS keeps the pair independent of boot defaults. */
static inline unsigned
hm_split_probe_tiles(uint32_t chip, const char *name, const char *own)
{
	const char *a, *b;
	size_t n, m;
	if (chip != 0x06050002u || !name || strcmp(name, "ArcFetch") || !own ||
	    !hm_device_option(own, "metal_gmem_split", &a, &n) ||
	    !hm_device_option(own, "metal_gmem_split30", &b, &m) || (a && b)) return 0;
	if (a && n == strlen(name) && !memcmp(a, name, n)) return 44;
	if (b && m == strlen(name) && !memcmp(b, name, m)) return 30;
	return 0;
}

/* Match the profiling overhead on ArcFetch's explicit control run too.
 * Never arm a counter just because the system booted with metal_cover=0. */
static inline bool
hm_cover_probe_requested(uint32_t chip, const char *name, const char *probe, bool enabled)
{
	const char *v;
	size_t n;
	if (chip != 0x06050002u || !name || strcmp(name, "ArcFetch")) return false;
	return enabled || (hm_device_option(probe, "metal_cover", &v, &n) && v && n == 1 && *v == '0');
}

/* Require the compositor or the pixel test by name. Both need metal_gmem_off=640 besides: every draw in raster order. */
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

/* The standard policy counts fetching draws once: no evidence of a command-line override. The compositor had every draw
 * in raster order as well (128) while a fetch's barrier waited for idle; without that wait only the fetching draws are
 * ordered, and a plain layer of 1080 x 2400 costs 163 us, not 537. */
static inline unsigned
hm_gmem_default_off(const char *name)
{
	(void)name;
	return 512u;
}

/* metal_sync_prog when it is not given, on the A650: the compositor waits only next to a program of more than
 * HM_SYNC_LONG words. CoreAnimation's folded programs have 64 to 128 and change at nearly every draw, in every tile; its
 * unfolded one has 56,896. Any other process keeps the wait at every change (-1), which cured a game's GPU hang. */
#define HM_SYNC_LONG 1024
static inline int
hm_sync_prog_default(bool a650, const char *name)
{
	return a650 && name && !strcmp(name, "backboardd") ? HM_SYNC_LONG : -1;
}

/* A650 process-wide policy, in 32-bit words. Larger programs keep the compiler's wave size. */
#define HM_FS_WAVE_DEFAULT 256u

/* metal_fs_wave=N on the A650: which fragment stages run in waves of 64 (render::narrowWaves: 1 those with a framebuffer
 * fetch, 2 the others, 3 all, a larger N those of at most N instruction words), 0 as compiled. OWN: arguments that go before the boot's (the pixel test's). */
static inline unsigned
hm_fs_wave(uint32_t chip, const char *args, const char *own)
{
	const char *v;
	size_t n;
	if (chip != 0x06050002u) return 0;
	if (own && (!hm_device_option(own, "metal_fs_wave", &v, &n))) return 0;
	if ((!own || !v) && !hm_device_option(args, "metal_fs_wave", &v, &n)) return 0;
	if (!v) return HM_FS_WAVE_DEFAULT;
	if (n == 0 || n > 5 || (n > 1 && *v == '0')) return 0;
	unsigned which = 0;
	for (size_t i = 0; i < n; ++i) {
		if (v[i] < '0' || v[i] > '9') return 0;
		which = which * 10 + (unsigned)(v[i] - '0');
	}
	return which;
}

/* The vendor options default to all clients. */
static inline bool
hm_vendor_way(uint32_t chip, const char *name, const char *args, const char *own, const char *key)
{
	return hm_a650_way(chip, name, args, own, key, true);
}

static inline bool
hm_gmem_route_armed(const char *name, bool gmem, bool automatic, unsigned bits)
{
	return hm_device_process(name) && gmem && automatic && (bits & ~(1u << 26)) == hm_gmem_default_off(name);
}

static inline bool
hm_gmem_heavy_armed(const char *name, bool gmem, bool automatic, unsigned bits)
{
	return hm_gmem_route_armed(name, gmem, automatic, bits) && !strcmp(name, "backboardd");
}

/* An explicit policy always wins, even when it spells the default. */
static inline bool
hm_gmem_automatic(const char *args)
{
	const char *v;
	size_t n;
	return hm_device_option(args, "metal_gmem_off", &v, &n) && !v &&
	       hm_device_option(args, "metal_gmem_draws", &v, &n) && !v &&
	       hm_device_option(args, "metal_gmem_cycle", &v, &n) && !v;
}

static inline bool
hm_gmem_unselected(const char *args, const char *key)
{
	const char *v;
	size_t n;
	return hm_device_option(args, key, &v, &n) && (!v || (n == 1 && *v == '0'));
}

static inline bool
hm_gmem_screen_requested(uint32_t chip, const char *name, const char *args, bool native)
{
	const char *v;
	size_t n;
	if (chip != 0x06050002u || !name || !hm_gmem_automatic(args)) return false;
	if (native)
		return hm_gmem_unselected(args, "metal_gmem_heavy") &&
		       hm_compositor_way(chip, name, args, NULL, "metal_gmem_native");
	return !strcmp(name, "backboardd") && hm_gmem_unselected(args, "metal_gmem_native") &&
	       hm_device_option(args, "metal_gmem_heavy", &v, &n) && v &&
	       n == strlen(name) && !memcmp(v, name, n);
}

/* Allow the native route in both arms. Do not change its history or thresholds. */
static inline bool
hm_gmem_layout_requested(uint32_t chip, const char *name, const char *args, const char *trial)
{
	const char *v;
	size_t n;
	if (chip != 0x06050002u || !name || strcmp(name, "backboardd")) return false;
	bool selected = false;
	const char *const trials[] = { "metal_gmem_single", "metal_gmem_grid", "metal_gmem_scroll", "metal_gmem_split", "metal_gmem_split30" };
	for (unsigned i = 0; i < sizeof(trials)/sizeof(*trials); ++i) {
		if (!hm_device_option(args, trials[i], &v, &n)) return false;
		if (trial && strcmp(trials[i], trial) == 0) {
			selected = true;
			if (!v || n != strlen(name) || memcmp(v, name, n)) return false;
		} else if (v) return false;
	}
	if (!selected || !hm_gmem_automatic(args) || !hm_gmem_unselected(args, "metal_gmem_heavy")) return false;
	return hm_gmem_unselected(args, "metal_gmem_native") ||
	       hm_compositor_way(chip, name, args, NULL, "metal_gmem_native");
}

static inline bool
hm_gmem_grid_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_gmem_layout_requested(chip, name, args, "metal_gmem_grid");
}

static inline bool
hm_gmem_split_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_gmem_layout_requested(chip, name, args, "metal_gmem_split");
}

static inline bool
hm_gmem_split30_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_gmem_screen_requested(chip, name, args, true) &&
	       hm_gmem_layout_requested(chip, name, args, "metal_gmem_split30");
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

/* Use the existing stage/recipe key size. Binding 1 remains a 288-byte buffer.
 * Loads that cross the prefix or fall outside it stay in the shader (foldKnownLoad). */
enum { HM_GLASS_PREFIX = 256, HM_GLASS_BLOCK = 288, HM_GLASS_LIMIT = 4 };

static inline bool
hm_glass_fold_requested(uint32_t chip, const char *name, const char *args)
{
	return name && !strcmp(name, "backboardd") && hm_a650_way(chip, name, args, NULL, "metal_glass_fold", false);
}

static inline bool
hm_glass_block(const char *program, unsigned words, unsigned index, unsigned size)
{
	const char *fs = program ? strrchr(program, '+') : NULL;
	return fs && !strcmp(fs + 1, "glass_background_sdf_all_lph") && words >= 4096 && index == 1 && size == HM_GLASS_BLOCK;
}

/* The small synthetic fixture is never eligible in a client. An explicit
 * process-local request, not even a global "=1", arms this test. */
static inline bool
hm_glass_probe_requested(uint32_t chip, const char *name, const char *own)
{
	return chip == 0x06050002u && name && !strcmp(name, "ArcFetch") &&
	       own && !strcmp(own, "metal_glass_fold=ArcFetch");
}

static inline bool
hm_glass_fixture(const char *program)
{
	const char *fs = program ? strrchr(program, '+') : NULL;
	return fs && !strcmp(fs + 1, "arc_fold_sdf");
}

static inline bool
hm_glass_bytes(uint64_t copied, uint64_t length, uint64_t at)
{
	return copied >= HM_GLASS_BLOCK && at <= length && length - at >= HM_GLASS_BLOCK;
}

static inline bool
hm_glass_shorter(unsigned base, unsigned candidate)
{
	return candidate != 0 && candidate < base;
}

struct hm_glass_history {
	unsigned samples, controls, skipped, uses;
	uint8_t reference[HM_GLASS_PREFIX], mask[HM_GLASS_PREFIX];
};

/* Under the pipeline lock. History selects which loads to fold, never their
 * values. Once a key can leave, its mask must stay immutable for all workers.
 * Every draw contributes its actual bytes to an exact dictionary lookup. */
static inline bool
hm_glass_key(struct hm_glass_history *h, const uint8_t *bytes, const uint8_t *control, uint8_t *key)
{
	if (h->samples < 4) {
		if (!h->samples) {
			memcpy(h->reference, bytes, sizeof(h->reference));
			memcpy(h->mask, control, sizeof(h->mask));
		}
		for (unsigned i = 0; i < HM_GLASS_PREFIX; i += 4)
			if (memcmp(h->reference + i, bytes + i, 4) || memchr(h->mask + i, 0, 4))
				memset(h->mask + i, 0, 4);
		if (++h->samples != 4) return false;
		memset(h->reference, 0, sizeof(h->reference));
		for (unsigned i = 0; i < HM_GLASS_PREFIX; ++i) h->controls += h->mask[i] != 0;
	}
	if (!h->controls) return false;
	for (unsigned i = 0; i < HM_GLASS_PREFIX; ++i) key[i] = h->mask[i] ? bytes[i] : 0;
	return true;
}
