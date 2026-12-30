/*
 * A pure, per-boot GMU level policy. The caller serialises it with GPU
 * startup, voting, recovery and stop. No register, timer or HFI access.
 * Use one zero-initialised state, including across a failed recovery.
 */
#ifndef HAKIOS_ALIOTH_GPU_POLICY_H
#define HAKIOS_ALIOTH_GPU_POLICY_H

#include "alioth_gpu_guard.h"
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <string.h>
#endif

enum {
	ALIOTH_GPU_OFF = 0,
	ALIOTH_GPU_FIXED = 1,
	ALIOTH_GPU_LOAD = 2,
	ALIOTH_GPU_PERIOD_MS = 50,
	ALIOTH_GPU_TIMEOUT_MS = 4 * ALIOTH_GPU_PERIOD_MS,
	ALIOTH_GPU_REARM_SAMPLES = 40,
	ALIOTH_GPU_STOP_COOL_MS = 10000,
	ALIOTH_GPU_REARM_LIMIT = 8,
	ALIOTH_GPU_IDLE_MS = 100,
	ALIOTH_GPU_LOW_MS = 150,
	ALIOTH_GPU_COOL_MS = 500,
	ALIOTH_GPU_FRAME_HOLD_MS = 300,
	ALIOTH_GPU_TOUCH_MS = 500,
	ALIOTH_GPU_POLICY_CLEAR = 550,
	ALIOTH_GPU_POLICY_TRIP = 600,
	ALIOTH_GPU_POLICY_STOP = 700,
	ALIOTH_GPU_HOT = 70             /* degrees: the trip a phone runs with unless adreno_hot= says another (below) */
};

struct alioth_gpu_load {
	unsigned busy_pct;      /* 0..100 over the last interval */
	bool submitted;         /* submission fence advanced */
	bool pending;           /* some work remains outstanding */
	bool pending_full;      /* work outstanding since before this interval */
	bool touch;             /* fresh physical input, explicitly requested */
	bool frame;             /* new compositor work at least 60% of a refresh */
	bool frame_top;         /* optional 120 Hz response, never a demand on its own */
};

struct alioth_gpu_policy {
	unsigned mode, max_level, ceiling, target;
	int32_t warmer;         /* tenths of a degree on top of the three limits (adreno_hot=); 0: the trial's */
	bool sampled, locked;
	bool rearm, cooling, stopped, need_progress;
	unsigned recoveries, good;
	uint64_t locked_ms, good_since;
	const char *reason;
	uint64_t last_ms, sample_ms;
	uint64_t frame_ms;      /* last slow compositor submission, 0 before the first */
	unsigned idle_ms, low_ms, cool_ms;
};

static inline int32_t
alioth_gpu_policy_limit(const struct alioth_gpu_policy *p, int32_t limit)
{
	return limit + p->warmer;
}

/* The trip in whole degrees, 60 to 80, and the clear and the stop with it. Before the first step only. */
static inline bool
alioth_gpu_policy_warmer(struct alioth_gpu_policy *p, uint32_t trip)
{
	if (!p || p->mode == ALIOTH_GPU_OFF || p->sampled || p->locked || trip < ALIOTH_GPU_POLICY_TRIP / 10 || trip > 80) {
		return false;
	}
	p->warmer = (int32_t)trip * 10 - ALIOTH_GPU_POLICY_TRIP;
	return true;
}

/* The exact speed bin and ordered voltage levels used by this board. A
 * missing switch, incompatible table or invalid cap never starts voting. */
static inline bool
alioth_gpu_policy_init(struct alioth_gpu_policy *p, const struct hakios_board *b, unsigned mode, unsigned max_level)
{
	static const uint32_t khz[] = { ALIOTH_GPU_FLOOR_KHZ, 400000, 490000, 587000, 670000 };
	const unsigned count = sizeof(khz) / sizeof(khz[0]);

	if (!p || p->locked || p->mode != ALIOTH_GPU_OFF ||
	    (mode != ALIOTH_GPU_FIXED && mode != ALIOTH_GPU_LOAD) || !max_level || max_level > count ||
	    !b || !b->name || strcmp(b->name, "alioth") || !b->soc || strcmp(b->soc, "sm8250") ||
	    !(b->features & HAKIOS_HAS_GPU_A660) || b->gpu.chip_id != 0x06050002 ||
	    b->gpu.speed_count != count || b->gpu.default_speed != 1) {
		return false;
	}
	for (unsigned i = 0; i < count; i++) {
		if (b->gpu.speeds_khz[i] != khz[i] || b->gpu.speed_levels[i] != 64u * (i + 1)) {
			return false;
		}
	}
	p->mode = mode;
	p->rearm = true;
	p->max_level = p->ceiling = max_level;
	p->target = 1;
	return true;
}

/* A single buffer can leave little time for composition and scanout
 * even with low utilisation over three refreshes. Reserve 40 percent
 * for the rest of the frame. Use the clock of the verified panel. */
static inline bool
alioth_gpu_frame_slow(unsigned us, unsigned hz)
{
	return (hz == 60 || hz == 120) && us >= 600000u / hz;
}

static inline bool
alioth_gpu_frame_held(const struct alioth_gpu_policy *p, uint64_t ms)
{
	return p->frame_ms && ms >= p->frame_ms && ms - p->frame_ms < ALIOTH_GPU_FRAME_HOLD_MS;
}

/* Report any transport, ACK, timeout or clock verification failure
 * immediately. Returning the floor is a request, never evidence it was
 * reached. A transport with an outstanding or ambiguous vote must be made
 * safe by the caller before it attempts a fallback. No automatic re-arm. */
static inline unsigned
alioth_gpu_policy_fail(struct alioth_gpu_policy *p)
{
	if (!p || p->mode == ALIOTH_GPU_OFF) {
		return 0;
	}
	p->locked = true;
	p->cooling = false;
	p->ceiling = p->target = 1;
	return 1;
}

/* A hot reading on either valid sensor takes precedence even when the
 * other channel failed or a timer ran late. Keep the longer cooldown
 * if the next reading is missing. */
static inline bool
alioth_gpu_at_stop(const struct alioth_gpu_policy *p, const struct alioth_gpu_sample *s)
{
	if (s) {
		for (unsigned i = 0; i < 2; ++i) {
			if ((s->valid & (1u << i)) && s->tenths[i] <= TH_PLAUSIBLE_HIGH &&
			    s->tenths[i] >= alioth_gpu_policy_limit(p, ALIOTH_GPU_POLICY_STOP)) return true;
		}
	}
	return false;
}

static inline const char *
alioth_gpu_bad_sample(const struct alioth_gpu_policy *p, uint64_t ms, const struct alioth_gpu_sample *s)
{
	if (!s) return "missing";
	if (s->valid != 3) return "channels";
	if (s->time_ms > ms) return "future";
	if (ms - s->time_ms > ALIOTH_GPU_PERIOD_MS) return "stale";
	if (p->sampled) {
		if (ms < p->last_ms || s->time_ms < p->sample_ms) return "backward";
		if (ms - p->last_ms > ALIOTH_GPU_TIMEOUT_MS) return "timer-gap";
		if (s->time_ms - p->sample_ms > ALIOTH_GPU_TIMEOUT_MS) return "sample-gap";
	}
	if (s->tenths[0] < TH_PLAUSIBLE_LOW || s->tenths[0] > TH_PLAUSIBLE_HIGH ||
	    s->tenths[1] < TH_PLAUSIBLE_LOW || s->tenths[1] > TH_PLAUSIBLE_HIGH) return "range";
	return NULL;
}

/* Only sensor faults have a way back. Each fresh poll must see an
 * already confirmed floor. One bad or warm pair restarts the streak,
 * never the per-boot budget. A STOP needs ten full seconds starting
 * at the first cool pair. No time before that pair counts. */
static inline unsigned
alioth_gpu_cooldown(struct alioth_gpu_policy *p, uint64_t ms, const struct alioth_gpu_sample *s,
    const char *why, bool stop)
{
	uint64_t previous = p->last_ms;
	if (!p->locked) {
		p->reason = why;
		p->locked_ms = ms;
		p->stopped = false;
		alioth_gpu_policy_fail(p);
		p->cooling = p->rearm && p->recoveries < ALIOTH_GPU_REARM_LIMIT;
		p->idle_ms = p->low_ms = p->cool_ms = 0;
		p->frame_ms = 0;
	}
	p->sampled = true;
	p->last_ms = ms;
	p->sample_ms = s && s->time_ms <= ms ? s->time_ms : ms;
	p->stopped |= stop;
	if (why || ms <= previous || th_hottest(s->tenths, 2) > alioth_gpu_policy_limit(p, ALIOTH_GPU_POLICY_CLEAR)) {
		p->good = 0;
		return 1;
	}
	if (!p->good) p->good_since = p->stopped ? ms : previous;
	p->good++;
	if (p->good < ALIOTH_GPU_REARM_SAMPLES || ms - p->good_since <
	    (p->stopped ? ALIOTH_GPU_STOP_COOL_MS : ALIOTH_GPU_REARM_SAMPLES * ALIOTH_GPU_PERIOD_MS)) return 1;
	p->recoveries++;
	p->cooling = p->locked = false;
	p->ceiling = p->max_level > 1 ? 2 : 1;
	p->need_progress = true;
	return 1;
}

/*
 * Return 0 if disabled, otherwise the target GMU level (1..max_level).
 * Start only at the verified 305 MHz row. Subsequent calls supply the
 * previous synchronous vote's ACKed and measured row. A fresh pair is
 * required even for fixed mode. LOAD starts with a baseline tick.
 */
static inline unsigned
alioth_gpu_policy_step(struct alioth_gpu_policy *p, unsigned confirmed, uint64_t now_ms,
    const struct alioth_gpu_sample *s, const struct alioth_gpu_load *load)
{
	if (!p || p->mode == ALIOTH_GPU_OFF) {
		return 0;
	}
	if (p->locked && !p->cooling) return 1;
	if (confirmed != p->target || (p->mode == ALIOTH_GPU_LOAD &&
	    (!load || load->busy_pct > 100 || (load->pending_full && !load->pending)))) {
		p->reason = confirmed != p->target ? "unconfirmed" : "load";
		return alioth_gpu_policy_fail(p);
	}
	bool stop = alioth_gpu_at_stop(p, s);
	const char *bad = stop ? "stop" : alioth_gpu_bad_sample(p, now_ms, s);
	if (!bad && p->cooling && s->time_ms == p->sample_ms) bad = "duplicate";
	if (bad || p->cooling) return alioth_gpu_cooldown(p, now_ms, s, bad, stop);

	/* At the floor both GPU channels read about 35..44 C. The CPU can
	 * already be much hotter under load. Give the GPU its own conservative
	 * 60 C trip, 5 C of hysteresis and a hard 70 C stop independent of
	 * CPU throttling. These are trial limits, not silicon ratings: the
	 * vendor's kernels act from 85 to 95 C. adreno_hot= moves all three;
	 * without it the trip is ALIOTH_GPU_HOT: 70 s of the lock screen's
	 * editor stayed at 67 to 70 C on 587 and 670 MHz, 40 frames a second
	 * where the 60 C trip had left 305 MHz and 25 (2026-12-29). */
	const int32_t hot = th_hottest(s->tenths, 2);
	const unsigned elapsed = p->sampled ? (unsigned)(now_ms - p->last_ms) : 0;
	/* A touch or measured frame at submission may precede the next scheduled tick. Allow an
	 * immediate boost or thermal cut. Never count an interval twice. */
	bool touch = p->mode == ALIOTH_GPU_LOAD && load->touch;
	bool frame = p->mode == ALIOTH_GPU_LOAD && load->frame;
	if (p->sampled && elapsed < ALIOTH_GPU_PERIOD_MS && hot < alioth_gpu_policy_limit(p, ALIOTH_GPU_POLICY_TRIP) &&
	    (!(touch || frame) || !elapsed || confirmed == p->ceiling)) {
		return confirmed;
	}
	if (p->sampled && p->sample_ms == s->time_ms) {
		return alioth_gpu_cooldown(p, now_ms, s, "duplicate", false);
	}
	p->sampled = true;
	p->last_ms = now_ms;
	p->sample_ms = s->time_ms;

	if (hot >= alioth_gpu_policy_limit(p, ALIOTH_GPU_POLICY_TRIP)) {
		p->ceiling = confirmed > 1 ? confirmed - 1 : 1;
		p->cool_ms = 0;
	} else if (hot > alioth_gpu_policy_limit(p, ALIOTH_GPU_POLICY_CLEAR)) {
		/* Never promote into a warm band, including on the first tick. */
		p->ceiling = confirmed;
		p->cool_ms = 0;
	} else if (p->ceiling < p->max_level && (!p->need_progress || p->ceiling == 1)) {
		p->cool_ms += elapsed;
		if (p->cool_ms >= ALIOTH_GPU_COOL_MS) {
			p->ceiling++;
			p->cool_ms = 0;
		}
	}

	unsigned want = p->max_level;
	if (p->mode == ALIOTH_GPU_LOAD) {
		/* The earlier K40 governor's 80/30% band. Missing completion
		 * timestamps cannot make a whole interval of pending work idle.
		 * Sustained light work drops one row, 100 ms idle goes to 1. */
		want = confirmed;
		if (elapsed && frame && hot <= alioth_gpu_policy_limit(p, ALIOTH_GPU_POLICY_CLEAR)) {
			p->frame_ms = now_ms;
		}
		/* Skip intermediate votes only for a fresh, qualifying job.
		 * A hold, a pending queue or a busy sample alone cannot do it. */
		if (touch || (elapsed && frame && load->frame_top)) {
			p->low_ms = p->idle_ms = 0;
			want = p->ceiling;
		} else if (elapsed && (frame || load->pending_full || load->busy_pct >= 80)) {
			p->low_ms = p->idle_ms = 0;
			if (want < p->max_level) {
				want++;
			}
		} else if (alioth_gpu_frame_held(p, now_ms)) {
			/* Hold alone cannot raise a vote. The thermal ceiling is
			 * applied even on the first tick after a frame boost. */
			p->low_ms = p->idle_ms = 0;
		} else if (load->busy_pct < 30 && !load->pending) {
			if (load->submitted || load->busy_pct) {
				p->idle_ms = 0;
			} else if (p->idle_ms < ALIOTH_GPU_IDLE_MS) {
				p->idle_ms += elapsed;
			}
			p->low_ms += elapsed;
			if (p->idle_ms >= ALIOTH_GPU_IDLE_MS) {
				want = 1;
				p->low_ms = 0;
			} else if (p->low_ms >= ALIOTH_GPU_LOW_MS) {
				if (want > 1) {
					want--;
				}
				p->low_ms = 0;
			}
		} else {
			p->idle_ms = p->low_ms = 0;
		}
	}
	p->target = want < p->ceiling ? want : p->ceiling;
	return p->target;
}

#endif /* HAKIOS_ALIOTH_GPU_POLICY_H */
