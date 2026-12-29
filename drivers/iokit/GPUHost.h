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
