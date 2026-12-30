/* Pair queries for the GPU client. Only the result crosses the ABI. */
#ifndef HAKIOS_GPU_DISJOINT_H
#define HAKIOS_GPU_DISJOINT_H

#define GPU_INFO_DISJOINT       0x484d4401u
#define GPU_INFO_SCANOUT        0x484d4402u
#define GPU_DISJOINT            0x4449534au

/* At 16 KiB per page this admits two 32 MiB backings. Bound the work
 * even with fragmented descriptors, hash collisions or a stopped clock. */
#define GPU_PAIR_PAGES          2048u
struct gpu_page_set {
	uint64_t slots[2 * GPU_PAIR_PAGES];
};

enum gpu_page_result {
	GPU_PAGES_UNKNOWN,
	GPU_PAGES_TIMEOUT,
	GPU_PAGES_SHARED,
	GPU_PAGES_SEPARATE
};

static inline uint32_t
gpu_pair_handle(uint64_t value, uint32_t limit)
{
	return value && value <= limit ? (uint32_t)value : 0;
}

typedef uint64_t (*gpu_page_segment)(void *, uint64_t, uint64_t *);
typedef uint64_t (*gpu_page_clock)(void);

/* The first descriptor builds a set of physical page numbers. Walk all
 * segments of the second, even on a hit, so a partial walk always fails.
 * Both ends of an unaligned segment own the entire enclosing CPU page. */
static inline enum gpu_page_result
gpu_compare_pages(struct gpu_page_set *set, void *a, uint64_t a_len, void *b, uint64_t b_len,
    uint64_t page, gpu_page_segment segment, gpu_page_clock now, uint64_t budget)
{
	if (!a || !b || !a_len || !b_len || (page != 4096 && page != 16384) ||
	    a_len > GPU_PAIR_PAGES * page || b_len > GPU_PAIR_PAGES * page)
		return GPU_PAGES_UNKNOWN;
	const uint64_t start = now();
	bool shared = false;
	memset(set, 0, sizeof(*set));
	for (unsigned side = 0; side < 2; ++side) {
		uint64_t at = 0, length = side ? b_len : a_len;
		unsigned pages = 0;
		while (at < length) {
			uint64_t count = 0;
			uint64_t phys = segment(side ? b : a, at, &count);
			if (!phys || !count || count > length - at || count > ~0ull - phys)
				return GPU_PAGES_UNKNOWN;
			at += count;
			while (count) {
				if (pages == GPU_PAIR_PAGES) return GPU_PAGES_UNKNOWN;
				if (!(pages++ & 15u) && now() - start >= budget) return GPU_PAGES_TIMEOUT;
				/* Reserve zero for an empty slot. Compare full keys on every probe. */
				const uint64_t key = phys / page + 1;
				const unsigned mask = 2 * GPU_PAIR_PAGES - 1;
				/* Spread contiguous pages across the 4096 slots. */
				const uint64_t folded = (uint32_t)(key ^ (key >> 32));
				unsigned slot = (unsigned)((folded * 2654435769u) >> 20) & mask;
				for (unsigned probe = 0; set->slots[slot] && set->slots[slot] != key; ++probe) {
					if (probe == 63) return GPU_PAGES_UNKNOWN;
					slot = (slot + 1) & mask;
				}
				if (!side) set->slots[slot] = key;
				else if (set->slots[slot]) shared = true;
				uint64_t take = page - (phys & (page - 1));
				if (take > count) take = count;
				phys += take;
				count -= take;
			}
		}
	}
	if (now() - start >= budget) return GPU_PAGES_TIMEOUT;
	return shared ? GPU_PAGES_SHARED : GPU_PAGES_SEPARATE;
}
#endif
