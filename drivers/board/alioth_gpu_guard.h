/*
 * A down-only GPU ceiling for alioth, exercised by workbench/alioth_gpu_guard_test.c.
 * No hardware access, timers or HFI messages. The minute log is too sparse to drive
 * this calculation. Its caller would supply fresh pairs and the last confirmed GMU
 * level. An outstanding or refused request does not count as a frequency change.
 */
#ifndef HAKIOS_ALIOTH_GPU_GUARD_H
#define HAKIOS_ALIOTH_GPU_GUARD_H

#include "board.h"
#include "thermal_core.h"

/* Model the 27 thermal policy's trip and critical points. Tenths of a degree C.
 * The critical point also matches the K40 gpuss-max-step trip. Experimental.
 */
#define ALIOTH_GPU_TRIP          700
#define ALIOTH_GPU_CRITICAL      950
#define ALIOTH_GPU_MAX_AGE_MS    1000u
#define ALIOTH_GPU_FLOOR_KHZ     305000u

struct alioth_gpu_sample {
	uint64_t time_ms;               /* monotonic time when the pair was read */
	int32_t tenths[2];
	unsigned valid;                 /* from hakios_alioth_gpu_tenths() */
};

struct alioth_gpu_guard {
	uint64_t last_ms;
	unsigned ceiling;               /* 1-based GMU level, 0 until the first active level */
	bool sampled;
};

/*
 * Zero-initialise one guard per GPU session. True means the ceiling is strictly
 * below the confirmed active level. False never requests a clock change, even if
 * the GPU is off or the level is unknown. Cooling leaves a reduction in place.
 */
static inline bool
alioth_gpu_guard_step(struct alioth_gpu_guard *g, const struct hakios_board *b, unsigned confirmed,
    uint64_t now_ms, const struct alioth_gpu_sample *sample)
{
	if (!b || b->gpu.chip_id != 0x06050002 || !confirmed || confirmed > b->gpu.speed_count ||
	    b->gpu.speed_count > sizeof(b->gpu.speeds_khz) / sizeof(b->gpu.speeds_khz[0]) ||
	    b->gpu.speeds_khz[0] != ALIOTH_GPU_FLOOR_KHZ) {
		return false;
	}
	for (unsigned i = 1; i < b->gpu.speed_count; i++) {
		if (b->gpu.speeds_khz[i] <= b->gpu.speeds_khz[i - 1]) {
			return false;
		}
	}
	if (!g->ceiling || confirmed < g->ceiling) {
		g->ceiling = confirmed;
	}

	/* Either channel may be the hotter one. Missing, implausible or stale data
	 * takes the same path as a critical sample, including on the first look. */
	if (!sample || sample->valid != 3 || sample->time_ms > now_ms ||
	    now_ms - sample->time_ms > ALIOTH_GPU_MAX_AGE_MS ||
	    (g->sampled && (sample->time_ms < g->last_ms || sample->time_ms - g->last_ms > ALIOTH_GPU_MAX_AGE_MS)) ||
	    sample->tenths[0] < TH_PLAUSIBLE_LOW || sample->tenths[0] > TH_PLAUSIBLE_HIGH ||
	    sample->tenths[1] < TH_PLAUSIBLE_LOW || sample->tenths[1] > TH_PLAUSIBLE_HIGH) {
		g->ceiling = 1;
	} else {
		int32_t hottest = th_hottest(sample->tenths, 2);

		if (hottest >= ALIOTH_GPU_CRITICAL) {
			g->ceiling = 1;
		} else if (hottest >= ALIOTH_GPU_TRIP && (!g->sampled || sample->time_ms > g->last_ms) &&
		    g->ceiling == confirmed && confirmed > 1) {
			g->ceiling--;
		}
		g->last_ms = sample->time_ms;
		g->sampled = true;
	}
	return g->ceiling < confirmed;
}

#endif /* HAKIOS_ALIOTH_GPU_GUARD_H */
