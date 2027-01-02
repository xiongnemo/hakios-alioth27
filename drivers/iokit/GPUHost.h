/* Host uploads can cover a part of the first and last wired CPU pages.
 * The SMMU and the GPU use 4 KiB pages. Tests include this file verbatim. */
#ifndef HAKIOS_GPU_HOST_H
#define HAKIOS_GPU_HOST_H
#define MSM_BO_GPU_READONLY     0x00000002
#define GPU_BUFFER_HOST         0x40000000u     /* in gpu_buffer.flags: a kHakiosHost buffer (never kept for another) */
#define MSM_SUBMIT_BO_READ      0x0001          /* a submission's buffer flags: read by it ... */
#define MSM_SUBMIT_BO_WRITE     0x0002          /* ... written by it */
#define GPU_BUFFER_MAX          (4ull << 30)    /* allow large game heaps (was 256 MiB) */

struct gpu_host_span {
	uint64_t start, length, from, size;
	bool readOnly;
};

static inline bool
gpu_host_range(uint64_t address, uint64_t bytes, uint32_t flags, uint64_t page, struct gpu_host_span *s)
{
	if (!address || !bytes || bytes > GPU_BUFFER_MAX || (address & 4095) ||
	    page < 4096 || (page & (page - 1)) || address + bytes <= address)
		return false;
	s->start = address & ~(page - 1);
	uint64_t end = (address + bytes + page - 1) & ~(page - 1);
	if (end <= s->start)
		return false;
	s->length = end - s->start;
	s->from = address - s->start;
	s->size = (bytes + 4095) & ~4095ull;
	s->readOnly = (flags & MSM_BO_GPU_READONLY) != 0;
	return s->size <= s->length - s->from;
}

static inline bool
gpu_host_read_only(uint32_t flags)
{
	const uint32_t mask = GPU_BUFFER_HOST | MSM_BO_GPU_READONLY;
	return (flags & mask) == mask;
}

/* Neither half of an overlay has a timeout-based release. */
static inline bool
gpu_pair_permits(uint32_t readers, uint32_t access)
{
	return !readers || (access & (MSM_SUBMIT_BO_READ | MSM_SUBMIT_BO_WRITE)) == MSM_SUBMIT_BO_READ;
}

/*
 * A submission that draws into the page the panel shows waits for the panel to leave it, this many milliseconds at most.
 * With another picture queued the panel does leave a compressed page, and only then is it drawn into: that takes as long as the
 * queued picture's own GPU work, which may stand behind another program's. (It was 100 ms at first, and then the submission
 * was thrown away: beside a program that kept the GPU busy the window server lost 300 to 430 of them in a run, and its
 * screen kept wrong tiles and stray triangles until each part was drawn anew, 2027-01-03.)
 */
#define GPU_SHOWN_WAIT_MS       100
#define GPU_SHOWN_QUEUED_MS     2000
static inline uint32_t
gpu_shown_wait(bool compressed, uint32_t queued)
{
	return compressed && queued != 0 ? GPU_SHOWN_QUEUED_MS : GPU_SHOWN_WAIT_MS;
}

/* ... and is refused after it only where nobody may ever draw: another program's import of a compressed page, and half of a
 * live pair. The maker's own work goes on, as into a plain page: seen for a moment, where thrown away it is missing for good. */
static inline bool
gpu_shown_refused(uint32_t readers, uint32_t access, bool readOnly, bool compressed)
{
	return !gpu_pair_permits(compressed && readOnly ? 1u : readers, access) && !(compressed && !readOnly);
}

static inline bool
gpu_pair_ready(uint32_t first, uint32_t second, uint32_t current_first, uint32_t current_second,
    bool first_done, bool second_done)
{
	return first && second && first == current_first && second == current_second && first_done && second_done;
}

static inline bool
gpu_host_permits(uint32_t flags, uint32_t access)
{
	/* No access bits is a possible write. */
	return !gpu_host_read_only(flags) || (access & (MSM_SUBMIT_BO_READ | MSM_SUBMIT_BO_WRITE)) == MSM_SUBMIT_BO_READ;
}
#endif
