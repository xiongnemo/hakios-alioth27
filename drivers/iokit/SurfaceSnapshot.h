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

/* Route counts are denominators, never copies. A surface whose pixels
 * belong to the kernel also has a GPU import and a seed, but never a
 * client snapshot. A host-buffer import is not an IOSurface at all. */
enum snapshot_path {
	SNAP_MADE_NORMAL, SNAP_MADE_SCAN, SNAP_MADE_CLIENT, SNAP_MADE_BARE,
	SNAP_DESCRIBE_NORMAL, SNAP_DESCRIBE_CLIENT, SNAP_RETAIN_NORMAL, SNAP_RETAIN_CLIENT,
	SNAP_MAP_NORMAL, SNAP_MAP_SCAN, SNAP_MAP_SNAPSHOT, SNAP_MAP_COPY, SNAP_MAP_CLIENT,
	SNAP_MAP_USER, SNAP_MAP_HOST, SNAP_BAD_ADDRESS, SNAP_RANGES,
	SNAP_UNSUPPORTED_IMAGE, SNAP_UNSUPPORTED_MEMORY, SNAP_FAIL_CREATE, SNAP_FAIL_CLIENT,
	SNAP_FAIL_MAP, SNAP_PATH_COUNT
};

enum snapshot_action { SNAP_PUBLISH, SNAP_DESCRIBE, SNAP_RETAIN, SNAP_MAP };

static inline enum snapshot_path
snapshot_path_for(enum snapshot_action action, bool client, bool scan, bool saved, bool copy)
{
	if (action == SNAP_PUBLISH) {
		if (client) return saved ? SNAP_MADE_CLIENT : SNAP_MADE_BARE;
		return scan ? SNAP_MADE_SCAN : SNAP_MADE_NORMAL;
	}
	if (action == SNAP_DESCRIBE) return client ? SNAP_DESCRIBE_CLIENT : SNAP_DESCRIBE_NORMAL;
	if (action == SNAP_RETAIN) return client ? SNAP_RETAIN_CLIENT : SNAP_RETAIN_NORMAL;
	if (!client) return scan ? SNAP_MAP_SCAN : SNAP_MAP_NORMAL;
	if (!copy) return SNAP_MAP_CLIENT;
	return saved ? SNAP_MAP_SNAPSHOT : SNAP_MAP_COPY;
}

struct snapshot_count {
	uint64_t count, bytes;
};

static inline void
snapshot_path_add(unsigned mode, struct snapshot_count *counts, unsigned path, uint64_t bytes)
{
	if (!snapshot_traced(mode) || path >= SNAP_PATH_COUNT) return;
	__atomic_fetch_add(&counts[path].bytes, bytes, __ATOMIC_RELAXED);
	__atomic_fetch_add(&counts[path].count, 1, __ATOMIC_RELAXED);
}
