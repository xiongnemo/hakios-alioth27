/* The K40 loader's linear picture belongs to the kernel only until
 * kPEReleaseScreen. Never paint into a scanout slot (possibly UBWC).
 * Inputs are already mapped. No allocation, MMIO, sleep or console lock. */
#ifndef HAKIOS_BOOT_PICTURE_H
#define HAKIOS_BOOT_PICTURE_H

struct boot_picture {
	uint32_t state;
	uint32_t stage;
	/* Only the once-a-second stop poll updates these two fields. */
	uint32_t observed;
	uint64_t since;
};

enum { PICTURE_OWNED = 1, PICTURE_DRAWING = 2, PICTURE_WARNED = 4, PICTURE_PANIC = 8 };

/* The loader watches on another CPU. An early panic must not be demoted
 * by the timer starting on a different CPU. */
static inline void
boot_picture_publish(volatile uint64_t *word, bool fatal)
{
	uint64_t old = 0;
	if (fatal) __atomic_store_n(word, 2, __ATOMIC_RELEASE);
	else (void)__atomic_compare_exchange_n(word, &old, 1, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

static inline bool
boot_picture_reserved(uint64_t base, uint64_t bytes)
{
	const uint64_t start = 0x9c000000, end = start + 4320 * 2400;
	return bytes && bytes <= UINT64_MAX - base && (base >= end || base + bytes <= start);
}

static inline bool
boot_picture_native(uint64_t pa, unsigned width, unsigned height, unsigned stride, unsigned depth,
    unsigned rotation)
{
	return pa == 0x9c000000 && width == 1080 && height == 2400 && stride == 4320 &&
	    depth == 32 && !rotation;
}

static inline bool
boot_picture_arm(struct boot_picture *p, uint32_t requested, bool graphics, bool mapped, bool native)
{
	if (requested != 1 || !graphics || !mapped || !native) return false;
	__atomic_store_n(&p->state, PICTURE_OWNED, __ATOMIC_RELEASE);
	return true;
}

static inline bool
boot_picture_owned(struct boot_picture *p)
{
	return (__atomic_load_n(&p->state, __ATOMIC_ACQUIRE) & PICTURE_OWNED) != 0;
}

/* No heartbeat from the watchdog, chatty drivers or a restarting daemon.
 * Only forward progress (including new shader stages, not a repeated one). */
static inline void
boot_picture_stage(struct boot_picture *p, uint32_t stage)
{
	uint32_t last = __atomic_load_n(&p->stage, __ATOMIC_RELAXED);
	while (stage > last && !__atomic_compare_exchange_n(&p->stage, &last, stage, false,
	    __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

static inline bool
boot_picture_due(struct boot_picture *p, uint64_t now, uint64_t interval)
{
	if (__atomic_load_n(&p->state, __ATOMIC_ACQUIRE) != PICTURE_OWNED) return false;
	uint32_t stage = __atomic_load_n(&p->stage, __ATOMIC_RELAXED);
	if (!p->since || stage != p->observed) {
		p->since = now;
		p->observed = stage;
	}
	return now - p->since >= interval;
}

/* Close the gate even if one writer has entered. It must finish before the
 * original mapping is changed or the first drawable can take its place. */
static inline void
boot_picture_close(struct boot_picture *p)
{
	(void)__atomic_fetch_and(&p->state, ~(uint32_t)PICTURE_OWNED, __ATOMIC_ACQ_REL);
}

static inline bool
boot_picture_busy(struct boot_picture *p)
{
	return (__atomic_load_n(&p->state, __ATOMIC_ACQUIRE) & PICTURE_DRAWING) != 0;
}

static inline bool
boot_picture_claim(struct boot_picture *p, bool fatal)
{
	uint32_t state = __atomic_load_n(&p->state, __ATOMIC_ACQUIRE);
	if (state != PICTURE_OWNED && !(fatal && state == (PICTURE_OWNED | PICTURE_WARNED))) return false;
	uint32_t next = PICTURE_OWNED | PICTURE_DRAWING | (fatal ? PICTURE_PANIC : PICTURE_WARNED);
	return __atomic_compare_exchange_n(&p->state, &state, next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static inline void
boot_picture_done(struct boot_picture *p)
{
	(void)__atomic_fetch_and(&p->state, ~(uint32_t)PICTURE_DRAWING, __ATOMIC_RELEASE);
}

/* The built-in console font is 8x16, bit 0 at the left. Black padding
 * covers the previous message if a panic follows a delay. */
static inline void
boot_picture_line(volatile uint32_t *frame, const unsigned char *font, bool fatal)
{
	const char *text = fatal ? "Kernel panic during startup" : "No boot progress for 10 seconds";
	for (unsigned i = 0; i < 36; ++i) {
		unsigned ch = *text ? (unsigned char)*text++ : ' ';
		for (unsigned y = 0; y < 48; ++y) {
			unsigned bits = font[ch * 16 + y / 3];
			volatile uint32_t *at = frame + (1600 + y) * 1080 + 108 + i * 24;
			for (unsigned x = 0; x < 24; ++x)
				at[x] = (bits & (1u << (x / 3))) ? 0x00b0b0b0 : 0;
		}
	}
}
#endif
