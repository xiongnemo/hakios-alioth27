/* Shared by the Metal plug-in and its host tests. Counts from Metal are NSUInteger.
 * Check them before narrowing to the engine's unsigned int. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static inline unsigned hm_msaa_option(const char *word, unsigned fallback)
{
	if (word == NULL) return fallback;
	size_t n = strlen(word);
	while (n && strchr(" \t\r\n", word[n - 1])) n--;
	if (n == 1 && (*word == '2' || *word == '4')) return (unsigned)(*word - '0');
	return fallback;
}

/* The measured A650 can store and resolve four samples. On other chips
 * retain the previous two-sample limit. A valid local override wins. */
static inline unsigned hm_msaa_limit(uint32_t chip, const char *boot, const char *file)
{
	return hm_msaa_option(file, hm_msaa_option(boot, chip == 0x06050002u ? 4u : 2u));
}

/* Maps asks for four even with the two-sample limit. Keep its compatibility path,
 * but never turn an invalid count (3, 8, ...) into a legal two-sample texture. */
static inline unsigned hm_target_samples(unsigned limit, uint64_t asked)
{
	if (asked == 1 || asked == 2) return (unsigned)asked;
	if (asked == 4) return limit == 4 ? 4u : 2u;
	return 0;
}

static inline bool hm_supports_samples(unsigned limit, uint64_t asked)
{
	return asked != 0 && hm_target_samples(limit, asked) == asked;
}

/* The reduction shader reads the D32 plane only. Keep the combined format
 * on the 2D engine's existing Sample0 path. Check before narrowing NSUInteger. */
static inline bool hm_depth_resolve_filter(uint64_t format, uint64_t filter)
{
	return (format == 252 && filter <= 2) || (format == 260 && filter == 0);
}

/* The source has a private scratch allocation until the resolve is
 * encoded. It cannot be loaded from, or stored for a later pass. */
static inline bool hm_depth_transient_action(bool transient, uint64_t load, uint64_t store)
{
	return !transient || ((load == 0 || load == 2) && (store == 0 || store == 2 || store == 4));
}

static inline bool hm_depth_target_level(uint64_t width, uint64_t height, uint64_t targetWidth,
                                         uint64_t targetHeight, uint64_t levels, uint64_t level)
{
	if (!width || !height || !targetWidth || !targetHeight || level >= levels || level >= 32) return false;
	const uint64_t w = targetWidth >> level, h = targetHeight >> level;
	return width == (w ? w : 1) && height == (h ? h : 1);
}
