/* Parse the board's live capture options identically in Camera and the service. */
#ifndef HAKIOS_CAMERA_LIVE_OPTIONS_H
#define HAKIOS_CAMERA_LIVE_OPTIONS_H
#include <stdbool.h>
#include <string.h>

/* A malformed or duplicate word must not grant a RAW import. In
 * particular an absent cam_lens and a single cam_lens=0 are legal.
 * Pass NULL for mode to require the key to be absent. */
static bool
preview_digit(const char *args, const char *key, unsigned limit, unsigned *mode)
{
	bool seen = false;
	const size_t k = strlen(key);
	while (*args) {
		args += strspn(args, " \t");
		size_t n = strcspn(args, " \t");
		if (n >= k && !memcmp(args, key, k) && (n == k || args[k] == '=')) {
			if (!mode || seen || n != k + 2 || args[k] != '=' || args[k + 1] < '0' ||
			    (unsigned)(args[k + 1] - '0') > limit) return false;
			seen = true;
			*mode = (unsigned)(args[k + 1] - '0');
		}
		args += n;
	}
	return true;
}

static unsigned
preview_option_or(const char *args, const char *key, unsigned limit, unsigned absent)
{
	unsigned mode = absent;
	return preview_digit(args, key, limit, &mode) ? mode : 0;
}

/* A word that the K40's live rear camera (alioth_cam=1 cam=5) has on by
 * itself. Its own =1 or =0 decides; twice or another value turns it off. */
static inline bool
preview_live_word(const char *args, const char *key)
{
	unsigned own = 2, live = 0, cam = 0;
	if (!preview_digit(args, key, 1, &own)) return false;
	if (own != 2) return own;
	return preview_digit(args, "alioth_cam", 9, &live) && live == 1 && preview_digit(args, "cam", 9, &cam) && cam == 5;
}

static unsigned
preview_option(const char *args, const char *key, unsigned limit)
{
	return preview_option_or(args, key, limit, 0);
}

static bool
preview_live_main(const char *args)
{
	static const char *const zero[] = { "cam_fake", "cam_lens", "cam_bars" };
	static const char *const excluded[] = { "cam_step", "alioth_cam_plan", "alioth_cam_bus", "alioth_cam_gcc" };
	unsigned value;
	if (!preview_option(args, "alioth_cam", 1) || preview_option(args, "cam", 5) != 5 ||
	    !preview_option(args, "alioth_cam_nom", 1)) return 0;
	for (unsigned i = 0; i < sizeof(zero) / sizeof(*zero); ++i)
		if (!preview_digit(args, zero[i], 0, &value)) return 0;
	for (unsigned i = 0; i < sizeof(excluded) / sizeof(*excluded); ++i)
		if (!preview_digit(args, excluded[i], 0, NULL)) return 0;
	return true;
}

static inline bool
preview_live_front(const char *args)
{
	return preview_live_main(args) && preview_option(args, "cam_front", 1);
}

static inline bool
preview_live_wide(const char *args)
{
	return preview_live_main(args) && preview_option(args, "cam_wide", 1);
}

#endif
