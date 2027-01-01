// SPDX-License-Identifier: MIT
// Device policy is selected before any background cache lookup.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

/* A warning from UIKit is a pulse. VM pressure and background state are independent
 * levels. Resume pooling only when both clear. */
enum hm_trim_event { HM_TRIM_WARNING, HM_TRIM_PRESSURE, HM_TRIM_NORMAL, HM_TRIM_BACKGROUND, HM_TRIM_FOREGROUND };
struct hm_trim_state { bool pressure, background; };

static inline bool
hm_trim_pause(struct hm_trim_state *state, enum hm_trim_event event)
{
	if (event == HM_TRIM_BACKGROUND) state->background = true;
	if (event == HM_TRIM_FOREGROUND) state->background = false;
	if (event == HM_TRIM_PRESSURE) state->pressure = true;
	if (event == HM_TRIM_NORMAL) state->pressure = false;
	return state->pressure || state->background;
}

static inline bool
hm_trim_requested(uint32_t chip, const char *name, const char *args)
{
	const char *value;
	size_t length;
	return chip == 0x06050002u && hm_device_process(name) &&
	       hm_device_option(args, "metal_trim", &value, &length) &&
	       value && strlen(name) == length && !memcmp(value, name, length);
}

/*
 * Whether DIR may hold this process's compiled stages: made 0700 when missing, and taken only when it is a directory
 * (not a link) of this process's user. The stages in it are machine code the GPU runs in the window server and loaded
 * without a second look at where they came from, so no one else may write there. A process shown the device compiles
 * its own stages (hm_shown(): iconservicesagent and the others of metal_procs=, as mobile), so the cache is per user:
 * one that finds the directory another user's goes on to the next. A directory of its own that an older build made open
 * to all (01777) is closed again; a stage someone else left in it is not this user's or root's, and the loader
 * (compiler.cpp: stageCacheLoad) passes over it and compiles the stage again.
 * A read-only client never creates a directory, changes its mode or upgrades it to a trusted seed.
 */
static inline bool
hm_own_cache_dir(const char *dir, bool read_only)
{
	struct stat st;
	if (!read_only) mkdir(dir, 0700);
	if (lstat(dir, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid()) return false;
	if ((st.st_mode & 07077) != 0 && (read_only || chmod(dir, 0700) != 0)) return false;
	return access(dir, (read_only ? R_OK : W_OK) | X_OK) == 0;
}

static inline bool
hm_readonly_requested(const char *name, const char *args)
{
	const char *value;
	size_t length;
	return hm_device_process(name) && hm_device_option(args, "metal_cache_readonly", &value, &length) &&
	       value && strlen(name) == length && !memcmp(value, name, length);
}

static inline bool
hm_camera_live(const char *args)
{
	const char *value;
	size_t length;
	/* 24B119 constructs the preview pipeline only after Metal has
	 * returned a device and queue. The first lookup is cached, before
	 * any camera session exists. Limit the implicit request to the
	 * explicit K40 live-camera boot, excluding diagnostics and fakes. */
	return hm_device_option(args, "alioth_cam", &value, &length) && length == 1 && value[0] == '1' &&
	       hm_device_option(args, "cam", &value, &length) && length == 1 && value[0] == '5' &&
	       hm_device_option(args, "alioth_cam_nom", &value, &length) && length == 1 && value[0] == '1' &&
	       hm_device_option(args, "cam_fake", &value, &length) && (!value || (length == 1 && value[0] == '0')) &&
	       hm_device_option(args, "cam_step", &value, &length) && !value;
}

/* Shown at device enumeration, before a kernel GPU client exists. The
 * general exclusion lists in hm_shown still take precedence. */
static inline bool
hm_camera_requested(bool a650, const char *name, const char *args)
{
	const char *value;
	size_t length;
	if (!a650 || !name || strcmp(name, "cameracaptured") ||
	    !hm_device_option(args, "metal_camera", &value, &length)) return false;
	if (value) return length == 1 && value[0] == '1';

	return hm_camera_live(args);
}

/* A process visible to Metal by some other policy does not thereby
 * qualify for a live RAW lease. CPU-only mode still needs the graph. */
static inline bool
hm_camera_raw_requested(uint32_t chip, const char *name, const char *args)
{
	const char *value;
	size_t length;
	if (chip != 0x06050002u || !name || strcmp(name, "cameracaptured") || !hm_camera_live(args)) return false;
	return hm_device_option(args, "cam_lens", &value, &length) && (!value || (length == 1 && *value == '0')) &&
	       hm_device_option(args, "cam_bars", &value, &length) && (!value || (length == 1 && *value == '0')) &&
	       hm_device_option(args, "alioth_cam_plan", &value, &length) && !value &&
	       hm_device_option(args, "alioth_cam_bus", &value, &length) && !value &&
	       hm_device_option(args, "alioth_cam_gcc", &value, &length) && !value &&
	       hm_device_option(args, "cam_gpu", &value, &length) && (!value || (length == 1 && *value == '1'));
}

/* Value 1 is the original unrestricted experiment. Only the exact K40
 * window server may opt in to the checked draw or its observe-only twin. */
enum hm_luma_mode { HM_LUMA_OFF, HM_LUMA_ALL, HM_LUMA_OBSERVE, HM_LUMA_CHECKED };
static inline enum hm_luma_mode
hm_luma_requested(uint32_t chip, const char *name, const char *args)
{
	const char *v;
	size_t n;
	if (!hm_device_option(args, "metal_luma_boost", &v, &n) || !v) return HM_LUMA_OFF;
	if (n == 1 && v[0] == '1') return HM_LUMA_ALL;
	if (chip != 0x06050002u || !name || strcmp(name, "backboardd")) return HM_LUMA_OFF;
	if (n == 5 && !memcmp(v, "probe", n)) return HM_LUMA_OBSERVE;
	return n == strlen(name) && !memcmp(v, name, n) ? HM_LUMA_CHECKED : HM_LUMA_OFF;
}

struct hm_luma_bindings {
	unsigned format, samples, reads, writes;
	bool single_target;
	unsigned lut_type, lut_samples;
	bool separate;
	uint64_t coeff_size, coeff_offset;
};

/* The observed 24B119 SDR draw reads the existing colour at 0, a 2D
 * lookup at texture 3 and three half values at fragment buffer 1. No substitute
 * shader, HDR format, coordinate transform or guessed coefficients. */
enum hm_luma_check { HM_LUMA_OK, HM_LUMA_PROGRAM, HM_LUMA_TARGET, HM_LUMA_LUT, HM_LUMA_BUFFER };
static inline enum hm_luma_check
hm_luma_check_draw(const char *program, const struct hm_luma_bindings *b)
{
	if (!program || strcmp(program, "std_vert1_lph+luma_boost_lph")) return HM_LUMA_PROGRAM;
	if (!b || b->format != 80 || b->samples != 1 || !b->single_target || b->reads != 1 || b->writes != 1)
		return HM_LUMA_TARGET;
	if (b->lut_type != 2 || b->lut_samples != 1 || !b->separate) return HM_LUMA_LUT;
	if (b->coeff_offset > b->coeff_size || b->coeff_size - b->coeff_offset < 6) return HM_LUMA_BUFFER;
	return HM_LUMA_OK;
}

static inline bool
hm_luma_draw(enum hm_luma_mode mode, enum hm_luma_check check)
{
	return mode == HM_LUMA_ALL || (mode == HM_LUMA_CHECKED && check == HM_LUMA_OK);
}

/* Match MiniIOSurface's row selector, in decimal bytes. A zero row
 * would match an absent option so the caller always checks it first. */
static inline uint32_t
hm_surface_row(const char *args)
{
	const char *value;
	size_t length;
	uint32_t row = 0;
	if (!hm_device_option(args, "surf_row", &value, &length) || !value || *value == '0') return 0;
	for (size_t i = 0; i < length; i++) {
		if (value[i] < '0' || value[i] > '9') return 0;
		row = row * 10 + (unsigned)(value[i] - '0');
		if (row > 16384u * 16) return 0;
	}
	return row;
}

/* The K40 trial only skips imports that wrapSurface would reject for
 * pitch alone. Keep all the usual shadow and write-back requirements. */
static inline bool
hm_skip_import_requested(uint32_t chip, const char *name, const char *args)
{
	const char *value;
	size_t length;
	return chip == 0x06050002u && name && !strcmp(name, "backboardd") &&
	       hm_device_option(args, "metal_skip_import", &value, &length) && value &&
	       length == strlen(name) && !memcmp(name, value, length);
}

static inline bool
hm_skip_import_992(size_t row, size_t planes, size_t plane, size_t width, size_t height, size_t format, size_t usage)
{
	return row == 992 && planes <= 1 && !plane && width && height && format != 500 && format != 540 &&
	       !(usage & ~(size_t)(1 | 2 | 4 | 16)); /* read, write, render target or pixel format view */
}

/* Zero means do not install the selector, even if the inherited device
 * has no implementation. This is the total per group, including static
 * arrays and all encoder-sized arguments, not a limit on each binding. */
static inline uint32_t
hm_apple3_shared_bytes(bool enabled)
{
	return enabled ? 16u * 1024u : 0u;
}

/* Additions to what an Apple2 device promises, checked on the A650 by System Check: on for every client. KEY=0 turns
 * one off, KEY=NAME leaves it to that client alone. A bare, empty or repeated key is a mistake and turns it off. */
static inline bool
hm_metal_option(uint32_t chip, const char *name, const char *args, const char *key)
{
	const char *value;
	size_t length;
	if (chip != 0x06050002u || !hm_device_process(name) || !hm_device_option(args, key, &value, &length)) return false;
	if (!value) return true;
	if (length == 1 && (*value == '0' || *value == '1')) return *value == '1';
	return length == strlen(name) && !memcmp(value, name, length);
}

/* The other way round, for what has not been seen on the phone yet: off, unless KEY=1 (every client) or KEY=NAME (that one). */
static inline bool
hm_metal_opt_in(uint32_t chip, const char *name, const char *args, const char *key)
{
	const char *value;
	size_t length;
	if (chip != 0x06050002u || !hm_device_process(name) || !hm_device_option(args, key, &value, &length) || !value) return false;
	return (length == 1 && *value == '1') || (length == strlen(name) && !memcmp(value, name, length));
}

/* One measured client or its isolated pixel test, never the all-client option. */
static inline bool
hm_rename_requested(uint32_t chip, const char *name, const char *args)
{
	const char *v;
	size_t n;
	if (chip != 0x06050002u || !name || (strcmp(name, "backboardd") && strcmp(name, "ArcFetch"))) return false;
	return hm_device_option(args, "metal_merge", &v, &n) && v && n == strlen(name) && !memcmp(v, name, n) &&
	       hm_device_option(args, "metal_merge_rename", &v, &n) && v && n == strlen(name) && !memcmp(v, name, n);
}

/* Raw compiler inputs are a separate, explicit, local RAM experiment. Only
 * these system renderers and the validation app. Never enable every client. */
static inline bool
hm_recipe_air_requested(uint32_t chip, const char *name, const char *args)
{
	static const char *const clients[] = {"backboardd", "SpringBoard", "PosterBoard", "MercuryPosterExtension",
	    "WidgetRenderer_Default", "iconservicesagent", "SystemCheck"};
	const char *v;
	size_t n;
	if (chip != 0x06050002u || !hm_device_process(name) ||
	    !hm_device_option(args, "metal_recipe", &v, &n) || n != 1 || *v != '1' ||
	    !hm_device_option(args, "out_mb", &v, &n) || n != 2 || memcmp(v, "64", 2) ||
	    !hm_device_option(args, "var_store", &v, &n) || v ||
	    !hm_device_option(args, "var_apfs", &v, &n) || v ||
	    !hm_device_option(args, "ufs_write", &v, &n) || v ||
	    !hm_device_option(args, "metal_recipe_air", &v, &n) || !v || n > 127 || v[n-1] == ',') return false;
	unsigned seen = 0;
	bool picked = false;
	while (n) {
		const char *sep = (const char *)memchr(v, ',', n);
		size_t len = sep ? (size_t)(sep - v) : n;
		unsigned bit = 0;
		for (size_t i = 0; i < sizeof(clients)/sizeof(clients[0]); ++i)
			if (len == strlen(clients[i]) && !memcmp(v, clients[i], len)) bit = 1u << i;
		if (!bit || (bit & seen)) return false;
		seen |= bit;
		if (len == strlen(name) && !memcmp(v, name, len)) picked = true;
		if (!sep) break;
		v = sep + 1;
		n -= len + 1;
	}
	return picked;
}

/* metal_archive: the Arcturus binary archive. */
static inline bool
hm_archive_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_metal_option(chip, name, args, "metal_archive");
}

/* metal_apple3: what an Apple3 device can do beyond Apple2, without the claim to be one. */
static inline bool
hm_apple3_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_metal_option(chip, name, args, "metal_apple3");
}

/* metal_isam_ssbo: read-only device buffers read through the texture cache (the phone, 1 January 2027: 1.1 times a texture's
 * cost where it was 4.0, every number right). */
static inline bool
hm_isam_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_metal_option(chip, name, args, "metal_isam_ssbo");
}

static inline bool
hm_xr_round_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_metal_option(chip, name, args, "metal_xr_round");
}

static inline bool
hm_nocopy_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_metal_option(chip, name, args, "metal_nocopy");
}

/* A trial for one named process that already allows read-only imports. */
static inline bool
hm_upload_view_requested(uint32_t chip, const char *name, const char *args)
{
	const char *v;
	size_t len;
	return chip == 0x06050002u && hm_device_process(name) && hm_nocopy_requested(chip, name, args) &&
	       hm_metal_opt_in(chip, name, args, "metal_upload_ro") &&
	       hm_device_option(args, "metal_upload_view", &v, &len) && v && len == strlen(name) && !memcmp(v, name, len);
}

static inline bool
hm_upload_ro_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_nocopy_requested(chip, name, args) && hm_metal_opt_in(chip, name, args, "metal_upload_ro");
}

static inline bool
hm_nocopy_tex_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_metal_option(chip, name, args, "metal_nocopy_tex");
}

static inline bool
hm_host_astc_requested(uint32_t chip, const char *name, const char *args)
{
	return hm_nocopy_tex_requested(chip, name, args) && hm_metal_opt_in(chip, name, args, "metal_host_astc");
}

/* The hardware rejected the packed TP pitch. Keep that path in the
 * guarded diagnostic only. Never select both layouts or accept a global 1. */
static inline bool
hm_astc_repack_requested(uint32_t chip, const char *name, const char *args)
{
	const char *value;
	size_t length;
	return name && (!strcmp(name, "astc_probe") || !strcmp(name, "backboardd")) &&
	       hm_nocopy_tex_requested(chip, name, args) &&
	       hm_device_option(args, "metal_host_astc", &value, &length) &&
	       (!value || hm_host_astc_requested(chip, name, args)) &&
	       hm_device_option(args, "gpu_cached", &value, &length) && (!value || (length == 1 && *value == '0')) &&
	       hm_device_option(args, "metal_astc_tight", &value, &length) && !value &&
	       hm_device_option(args, "metal_astc_repack", &value, &length) && value &&
	       length == strlen(name) && !memcmp(value, name, length);
}

static inline bool
hm_astc_tight_requested(uint32_t chip, const char *name, const char *args)
{
	const char *value;
	size_t length;
	return name && !strcmp(name, "astc_probe") && hm_nocopy_tex_requested(chip, name, args) &&
	       hm_device_option(args, "metal_astc_repack", &value, &length) && !value &&
	       hm_device_option(args, "metal_host_astc", &value, &length) &&
	       (!value || hm_host_astc_requested(chip, name, args)) &&
	       hm_device_option(args, "metal_astc_tight", &value, &length) && value &&
	       length == strlen(name) && !memcmp(value, name, length);
}

static inline bool
hm_base_fits(int64_t base)
{
	return base >= INT32_MIN && base <= INT32_MAX;
}

/* Keep the Metal constant at native width. Only an enabled layout can
 * produce the marker. Invalid large fixed strides must not wrap to a valid one. */
static inline uint32_t
hm_layout_stride(uint64_t stride, uint64_t dynamic)
{
	if (dynamic && stride == dynamic) return UINT32_MAX;
	return stride > 0xfff ? 0x1000 : (uint32_t)stride;
}

static inline bool
hm_binding_range(uint64_t start, uint64_t count, uint64_t limit)
{
	return start <= limit && count <= limit - start;
}

static inline bool
hm_binding_stride(uint64_t stride)
{
	return stride && stride <= 0xfff;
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

/* Callers have validated the process and rejected duplicate or empty keys.
 * Validate every component, even if the first one is already a match. */
static inline bool
hm_named_process(const char *name, const char *list, size_t n)
{
	if (!list || !n || n >= 255 || list[n - 1] == ',') return false;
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

static inline bool
hm_split_locals_requested(uint32_t chip, const char *name, const char *args)
{
	const char *list;
	size_t n;
	if (!hm_device_process(name) || !hm_device_option(args, "metal_split_locals", &list, &n)) return false;
	if (!list || (n == 1 && list[0] == '1')) return chip == 0x06050002u;
	/* Preserve explicit process lists on the other chips. */
	return hm_named_process(name, list, n);
}

/* Match only the verified part and exact process names. A caller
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
	return worker ? (n == strlen(name) && !memcmp(value, name, n)) : hm_named_process(name, value, n);
}

/* Decimal strings, partial matches and lists are deliberately rejected.
 * Zero is a stats-only control, distinct from no diagnostic (-1). */
static inline int
hm_compat_mask(uint32_t chip, const char *name, const char *args)
{
	const char *value;
	/* the icon service, the window server and the measuring program, each named in full */
	static const char *const programs[] = {"iconservicesagent", "backboardd", "ArcFetch"};
	size_t n, at = 0;
	for (size_t i = 0; name && i < sizeof(programs) / sizeof(programs[0]); ++i) {
		if (!strcmp(name, programs[i])) at = strlen(name);
	}
	if (chip != 0x06050002u || !at ||
	    !hm_device_option(args, "metal_compat", &value, &n) || !value ||
	    n < at + 4 || n > at + 5 || memcmp(value, name, at) || memcmp(value + at, ":0x", 3)) return -1;
	int mask = 0;
	for (size_t i = at + 3; i < n; ++i) {
		char c = value[i];
		int digit;
		if (c >= '0' && c <= '9') digit = c - '0';
		else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
		else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
		else return -1;
		mask = mask * 16 + digit;
	}
	return mask;
}
