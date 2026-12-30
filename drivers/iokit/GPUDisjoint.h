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

/*
 * Optional extension of GET_IOVA. A regular reply still has len == 0.
 * A stamp certifies a whole prepared descriptor for its handle lifetime.
 * For a.serial < b.serial, one shared page implies b.prior includes
 * BOTH bits of a. The bucket cannot go empty while a lives. Bits only
 * accumulate until the last reference leaves. No physical keys leave IOKit.
 * Folded keys, tag collisions, partial failed walks and stale bits can
 * only lose a fast proof. Keep the exact comparison for those cases.
 */
#define GPU_STAMP_REQUEST 0x484d5301u
#define GPU_STAMP_VERSION 0xa0000000u
#define GPU_STAMP_MAX     0x0fffffffu
#define GPU_STAMP_BANKS   4096u
#define GPU_STAMP_ROWS    256u

/* Valid bit on the wire distinguishes the empty set from a short reply.
 * One bit from each half of a 31-bit mask. Even a collision of both
 * residues (serials 240 apart) can only force the exact path. */
#define GPU_STAMP_VALID   0x80000000u

static inline uint32_t
gpu_stamp_bits(uint32_t serial)
{
	return (1u << (serial % 15)) | (1u << (15 + (serial % 16)));
}

struct gpu_stamp {
	uint32_t serial, prior;
};

struct gpu_page_history {
	uint32_t bits, refs;
};
struct gpu_stamp_bank {
	struct gpu_page_history rows[GPU_STAMP_ROWS];
};
typedef struct gpu_stamp_bank *gpu_stamp_bank_ptr;
struct gpu_stamp_book {
	uint32_t next;
	gpu_stamp_bank_ptr *banks;
};

typedef struct gpu_stamp_bank *(*gpu_stamp_allocate)(void);

/* Serialized per connection. Pass allocate == NULL only at the last
 * release of a successfully stamped descriptor, before unpreparing it.
 * Count occurrences in the physical byte stream, independent of the
 * segment boundaries returned by two walks of the same wired mapping.
 * Never recycle serials, even after a timeout or allocation failure. */
static inline bool
gpu_stamp_walk(struct gpu_stamp_book *book, struct gpu_stamp *out, void *object, uint64_t length,
    uint64_t page, gpu_page_segment segment, gpu_page_clock now, uint64_t budget, gpu_stamp_allocate allocate)
{
	if (!book || !book->banks || !out || !object || !length || (page != 4096 && page != 16384) || length > GPU_PAIR_PAGES * page)
		return false;
	if (!allocate && !out->serial) return false;
	if (allocate && (out->serial || book->next >= GPU_STAMP_MAX)) return false;

	const uint32_t serial = allocate ? ++book->next : out->serial;
	/* A timed-out release can leave stale bits. It must never be
	 * restarted over a prefix whose references it already removed. */
	if (!allocate) out->serial = out->prior = 0;
	const uint32_t bits = gpu_stamp_bits(serial);
	const uint64_t start = now();
	uint32_t prior = 0;
	uint64_t previous_end = 0;
	unsigned pages = 0;
	for (uint64_t at = 0; at < length;) {
		uint64_t bytes = 0;
		uint64_t phys = segment(object, at, &bytes);
		if (!phys || !bytes || bytes > length - at || bytes > ~0ull - phys) return false;
		at += bytes;
		while (bytes) {
			if (pages == GPU_PAIR_PAGES || (!(pages++ & 15u) && now() - start >= budget)) return false;
			const uint64_t p = phys / page;
			/* Splitting a run in the middle of a page cannot consume
			 * a second reference. A repeated full page still counts. */
			const bool continuation = phys == previous_end && (phys & (page - 1));
			uint64_t take = page - (phys & (page - 1));
			if (take > bytes) take = bytes;
			phys += take;
			bytes -= take;
			previous_end = phys;
			if (continuation) continue;
			const unsigned bank = (p / GPU_STAMP_ROWS) % GPU_STAMP_BANKS;
			if (!book->banks[bank]) {
				if (!allocate || !(book->banks[bank] = allocate())) return false;
			}
			struct gpu_page_history *r = &book->banks[bank]->rows[p % GPU_STAMP_ROWS];
			if (allocate) {
				prior |= r->bits;
				r->bits |= bits;
				if (r->refs != 0xffffffffu) ++r->refs;
			} else {
				/* A saturated cell stays occupied. */
				if (!r->refs || (r->bits & bits) != bits) return false;
				if (r->refs != 0xffffffffu && !--r->refs) r->bits = 0;
			}
		}
	}
	if (allocate) {
		if (now() - start >= budget) return false;
		out->serial = serial;
		out->prior = prior;
	}
	return true;
}
#endif
