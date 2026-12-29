#ifndef HAKIOS_RATE_POLICY_H
#define HAKIOS_RATE_POLICY_H
#include <stdint.h>
#include "native_layout.h"

/* The bundle stays immutable. Only the first, still unpublished decisions of
 * the exact UIKitCore and QuartzCore from 24B119 are eligible. */
struct rate_answer {
	dispatch_once_t *token;
	uint8_t *byte;
};

static inline int
rate_read(struct rate_answer a)
{
	return a.token && a.byte && __atomic_load_n(a.token, __ATOMIC_ACQUIRE) == -1L ? (*a.byte & 1) : -1;
}

struct rate_init { uint8_t *byte; uint8_t value; int ran; };

static inline void
rate_publish(void *context)
{
	struct rate_init *init = context;
	*init->byte = init->value;
	init->ran = 1;
}

static inline int
rate_prime(struct rate_answer a, int mode, uint8_t value)
{
	if (mode != 1 || !a.token || !a.byte || __atomic_load_n(a.token, __ATOMIC_ACQUIRE) != 0) return 0;
	/* Another thread may win. The once primitive serializes the two
	 * initializers. Never replace a decision it already published. */
	struct rate_init init = { a.byte, value, 0 };
	dispatch_once_f(a.token, &init, rate_publish);
	return init.ran;
}

static inline int
rate_contains(uintptr_t start, size_t size, uintptr_t addr, size_t width)
{
	return start && width && width <= size && addr >= start && addr - start <= size - width;
}

static inline int
rate_ui_path(const char *path)
{
	const char *end = path ? strrchr(path, '/') : NULL;
	return end && end[1] && ((end - path >= 4 && !memcmp(end - 4, ".app", 4)) ||
	    (end - path >= 6 && !memcmp(end - 6, ".appex", 6)));
}

static inline int
rate_app_mode(const char *args, const char *path, int apple)
{
	return !apple && rate_ui_path(path) ? statusbar_option(args, "app_120=") : 0;
}

static inline int
rate_scroll_mode(const char *args, const char *path, int springboard)
{
	/* Leave the original Preferences-only SR1/SR2 comparison independent. */
	if (statusbar_option(args, "scroll_rate=")) return 0;
	return springboard || rate_ui_path(path) ? statusbar_option(args, "scroll_fixed=") : 0;
}

static inline int
rate_apt(int odd, int phone, int apt)
{
	if (odd == 0) return 0;
	return odd == 1 && phone == 1 ? apt : -1;
}

#define RATE_QC_BASE 0x1842d4000UL
#define RATE_UI_BASE 0x184752000UL
static inline int
rate_build(uintptr_t base, const uint8_t *uuid)
{
	static const uint8_t qc[16] = {0x1f,0xba,0xcb,0x38,0xcb,0xcd,0x39,0xcd,0x8d,0x9a,0xd0,0x64,0x39,0x26,0x54,0xf7};
	static const uint8_t ui[16] = {0x58,0x94,0x23,0x58,0xb4,0x2d,0x38,0x3b,0x90,0x32,0x48,0x51,0x60,0x12,0xfb,0x92};
	return uuid && ((base == RATE_QC_BASE && !memcmp(qc, uuid, 16)) ||
	    (base == RATE_UI_BASE && !memcmp(ui, uuid, 16)));
}
#endif
