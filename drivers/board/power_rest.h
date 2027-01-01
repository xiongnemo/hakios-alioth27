/* Passive accounting on alioth. The fuel gauge starts the window before
 * the graphics service comes up. Its gauge thread is the sole reader.
 * GPU times come from fences already retired, never a request to drain. */
#ifndef HAKIOS_POWER_REST_H
#define HAKIOS_POWER_REST_H

enum { REST_GX_ASLEEP = 6, REST_GX_SWITCH, REST_GPU_STATES };
struct rest_gpu {
	uint32_t version, level;             /* 0 unknown, 1..5 last confirmed OPP, 6..7 GX transition accounting */
	uint64_t change, residence[REST_GPU_STATES];       /* absolute ticks */
	uint64_t ticks, lost;                /* 19.2 MHz work ticks and unmeasured jobs */
};
extern struct rest_gpu hakios_rest_gpu;
extern bool hakios_rest_enabled;

/* Driver loop iterations, not hardware interrupts or time spent running.
 * An unsigned difference covers wrap within a single gauge interval. */
enum rest_counter {
	REST_CPU_LOOK, REST_ADSP_LOOK, REST_SLPI_LOOK, REST_MHI_LOOK,
	REST_WQ_TIMEOUT, REST_WQ_OTHER, REST_COUNTERS
};
extern bool hakios_polls_enabled;
extern uint32_t hakios_polls[REST_COUNTERS];

static inline void
rest_count(enum rest_counter counter)
{
	if (__atomic_load_n(&hakios_polls_enabled, __ATOMIC_ACQUIRE))
		__atomic_fetch_add(&hakios_polls[counter], 1u, __ATOMIC_RELAXED);
}

/* Sole writer: the K40 DCS worker. The upper bits count edges so even
 * a whole off/on between two gauge polls invalidates a steady window. */
extern uint32_t hakios_rest_light;
enum { REST_UNKNOWN, REST_LIT, REST_DARK };

/* An on or dim request cancels a screen-only governor wait even before
 * the new DCS command completes. It never creates an input boost. */
void hakios_cpufreq_relight(void);

static inline bool
rest_enabled(void)
{
	return __atomic_load_n(&hakios_rest_enabled, __ATOMIC_ACQUIRE);
}

/* Single writer: startup before publication, then under the GPU lock.
 * The reader cannot block a submission. It discards a racing snapshot. */
static inline void
rest_state_at(unsigned level, uint64_t now)
{
	struct rest_gpu *g = &hakios_rest_gpu;
	if (level >= REST_GPU_STATES) level = 0;
	unsigned old = __atomic_load_n(&g->level, __ATOMIC_RELAXED);
	uint64_t last = __atomic_load_n(&g->change, __ATOMIC_RELAXED);
	if (level == old || now < last) return;
	__atomic_fetch_add(&g->version, 1, __ATOMIC_ACQ_REL);
	__atomic_fetch_add(&g->residence[old], now - last, __ATOMIC_RELAXED);
	__atomic_store_n(&g->change, now, __ATOMIC_RELAXED);
	__atomic_store_n(&g->level, level, __ATOMIC_RELAXED);
	__atomic_fetch_add(&g->version, 1, __ATOMIC_RELEASE);
}

static inline void
rest_change_at(unsigned level, uint64_t now)
{
	/* Never interpret a bad operating point as a power transition. */
	rest_state_at(level <= 5 ? level : 0, now);
}

static inline void
rest_job(uint64_t ticks, unsigned lost)
{
	if (rest_enabled()) {
		if (lost) __atomic_fetch_add(&hakios_rest_gpu.lost, lost, __ATOMIC_RELAXED);
		else __atomic_fetch_add(&hakios_rest_gpu.ticks, ticks, __ATOMIC_RELAXED);
	}
}

#endif
