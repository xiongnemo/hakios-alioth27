/* Completion of a fence and retirement of its memory are different after
 * reset. Serialized with the ring. Keep every loss interval of this boot
 * (one per allowed full reset), even after the owner slots turn over. */
#pragma once

#define GPU_RESTART_LIMIT 64
enum gpu_wait_result { GPU_WAIT_OK, GPU_WAIT_TIMEOUT, GPU_WAIT_CANCEL };
struct gpu_loss {
	uint64_t first, last, client, at_us;
	unsigned strikes;
};
struct gpu_history {
	struct gpu_loss lost[GPU_RESTART_LIMIT];
	uint64_t latest;
	unsigned count;
};

static inline void
gpu_history_sent(struct gpu_history *h, uint32_t fence)
{
	if (fence) h->latest += (uint32_t)(fence - (uint32_t)h->latest);
}

static inline uint32_t
gpu_next_fence(uint32_t f)
{
	return f == UINT32_MAX ? 1 : f + 1;
}

static inline enum gpu_wait_result
gpu_history_result(const struct gpu_history *h, uint32_t f)
{
	if (!h->count || !f) return GPU_WAIT_OK;
	uint64_t number = h->latest - (uint32_t)((uint32_t)h->latest - f);
	for (unsigned i = h->count; i; --i) {
		const struct gpu_loss *l = &h->lost[i - 1];
		if (number > l->last) break;
		if (number == l->first) return GPU_WAIT_TIMEOUT;
		if (number > l->first) return GPU_WAIT_CANCEL;
	}
	return GPU_WAIT_OK;
}

static inline bool
gpu_history_blocked(const struct gpu_history *h, uint64_t client)
{
	for (unsigned i = h->count; i; --i)
		if (h->lost[i - 1].client == client) return h->lost[i - 1].strikes >= 2;
	return false;
}

static inline unsigned
gpu_history_drop(struct gpu_history *h, uint32_t done, uint64_t client, uint64_t at)
{
	uint32_t sent = (uint32_t)h->latest;
	if (sent == done || h->count >= GPU_RESTART_LIMIT || (int32_t)(sent - done) <= 0) return 0;
	unsigned strikes = client ? 1 : 0;
	for (unsigned i = h->count; client && i; --i) {
		const struct gpu_loss *old = &h->lost[i - 1];
		if (old->client == client) {
			if (old->strikes >= 2 || (at >= old->at_us && at - old->at_us < 60000000ull)) strikes = 2;
			break;
		}
	}
	struct gpu_loss *l = &h->lost[h->count++];
	l->last = h->latest;
	l->first = l->last - (uint32_t)(sent - gpu_next_fence(done));
	l->client = client;
	l->at_us = at;
	l->strikes = strikes;
	return strikes;
}
