/* IOSurfaceAddress clients can reuse their pages as soon as the surface is
 * handed off. Preserve the creation image until a completed write changes it.
 * Call the refresh helper under the surface's snapshot lock. */
#pragma once

enum snapshot_reason {
	SNAP_HANDOFF, SNAP_FIRST_COPY, SNAP_FIRST_REUSE, SNAP_IMPORT, SNAP_SUBMIT,
	SNAP_NO_STORAGE, SNAP_WRITER, SNAP_UNCHANGED, SNAP_REASON_COUNT
};

static inline bool
snapshot_traced(unsigned mode)
{
	return mode == 1 || mode == 2;
}

/* The state page is still private during creation. The change to the
 * published seed is NOT a write to the pixels. Keep the earlier seed in
 * both the default mode and the instrumented baseline. */
static inline uint32_t
snapshot_published_seed(unsigned mode, uint32_t captured, uint32_t published)
{
	return mode == 2 ? published : captured;
}

static inline enum snapshot_reason
snapshot_refresh(uint32_t *saved, bool *first, uint32_t seed, uint32_t writers,
    bool importing, void *snapshot, const void *client, unsigned long bytes)
{
	if (writers) return SNAP_WRITER;
	bool initial = *first && seed == 1;
	*first = false;
	if (seed == *saved) return initial ? SNAP_FIRST_REUSE : SNAP_UNCHANGED;
	memcpy(snapshot, client, bytes);
	*saved = seed;
	return initial ? SNAP_FIRST_COPY : (importing ? SNAP_IMPORT : SNAP_SUBMIT);
}

static inline bool
snapshot_copied(enum snapshot_reason reason)
{
	return reason == SNAP_FIRST_COPY || reason == SNAP_IMPORT || reason == SNAP_SUBMIT;
}
