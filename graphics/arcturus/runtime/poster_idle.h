// SPDX-License-Identifier: MIT
#pragma once

#include "fp32_probe.h"

/* This trace is for one pair of processes on the A650. No arbitrary application
 * name, no image bytes or addresses, no intervention in the renderer. */
enum hm_poster_role { HM_POSTER_OFF, HM_POSTER_PRODUCER, HM_POSTER_COMPOSITOR };

static inline enum hm_poster_role
hm_poster_role_for(uint32_t chip, const char *name, const char *args)
{
	const char *v;
	size_t n;
	if (chip != 0x06050002u || !name || !hm_device_option(args, "metal_poster_trace", &v, &n) ||
	    !v || n != 1 || *v != '1') return HM_POSTER_OFF;
	if (!strcmp(name, "MercuryPosterExtension")) return HM_POSTER_PRODUCER;
	if (!strcmp(name, "backboardd")) return HM_POSTER_COMPOSITOR;
	return HM_POSTER_OFF;
}

/* ID and occurrence count move together at a window boundary. A collision
 * that cannot be resolved cheaply is counted, never mistaken for a hit. */
#define HM_POSTER_BINS 64u
struct hm_poster_bins {
	uint64_t slot[HM_POSTER_BINS];
	uint32_t missed;
};

static inline void
hm_poster_note(struct hm_poster_bins *b, uint32_t sid)
{
	if (!sid) return;
	for (unsigned i = 0; i < 8; ++i) {
		uint64_t *slot = &b->slot[(sid + i) % HM_POSTER_BINS];
		uint64_t old = __atomic_load_n(slot, __ATOMIC_RELAXED);
		if (old && (old >> 32) != sid) continue;
		if ((uint32_t)old == UINT32_MAX) break;
		uint64_t next = ((uint64_t)sid << 32) | ((uint32_t)old + 1u);
		if (__atomic_compare_exchange_n(slot, &old, next, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
		break;  /* Contention: report a miss rather than two buckets for one ID. */
	}
	__atomic_fetch_add(&b->missed, 1u, __ATOMIC_RELAXED);
}

/* A single completion claims the report, including after a quiet spell.
 * The clock is uptime, shared by the two processes. No heartbeat timer. */
static inline uint64_t
hm_poster_window(uint64_t *last, uint64_t now)
{
	uint64_t old = __atomic_load_n(last, __ATOMIC_RELAXED);
	if (now <= old || now - old < 5000) return 0;
	return __atomic_compare_exchange_n(last, &old, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED) ? now - old : 0;
}

/* Only the two flag bytes in the view's own instance storage are sampled.
 * The Swift class can move them on a later build. */
static inline bool
hm_poster_offsets(size_t inherited, size_t size, size_t indefinite, size_t active)
{
	return inherited >= sizeof(void *) && indefinite >= inherited && active >= inherited &&
	    indefinite < size && active < size && indefinite != active;
}

enum hm_poster_tick { HM_NO_TOKEN, HM_INDEFINITE, HM_LINK_IDLE, HM_UNKNOWN, HM_TICKS };

static inline enum hm_poster_tick
hm_poster_tick_kind(unsigned indefinite, unsigned active)
{
	if (indefinite > 1 || active > 1) return HM_UNKNOWN;
	if (!active) return HM_LINK_IDLE;
	return indefinite ? HM_INDEFINITE : HM_NO_TOKEN;
}
