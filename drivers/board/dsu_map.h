/* K40 DSU data disk. Shared by the resident EFI block server and ufs.c.
 * All ranges are in 4 KiB blocks relative to the userdata partition, never
 * absolute LBAs. The first four slots must all be proved before any write. */
#ifndef HAKIOS_DSU_MAP_H
#define HAKIOS_DSU_MAP_H
#define D27_PART_FLAG   8u
#define D27_GET_MAP     2u
/* This offer requires a kernel that sends explicit flushes. A kernel
 * that knows only D27_PART_FLAG rejects the extra flag before mounting. */
#define D27_BARRIER_FLAG   16u
#define D27_GET_MAP_BARRIER 3u
#define D27_FLUSH           4u   /* no payload, lba and count both zero */
#define D27_DATA_NAME   "darwin27data_gsi"
#define D27_MAGIC       0x314d3744u /* D7M1 */
#define D27_MAX         16384
enum { D27_SYS16, D27_VAR16, D27_SYS, D27_VAR, D27_BOOT, D27_PICK, D27_PARTS };
struct d27_span {
	uint32_t start, blocks;
};
struct d27_volume {
	uint32_t n, blocks;
	struct d27_span span[D27_MAX];
};
struct d27_map {
	uint32_t magic, limit;
	struct d27_volume vol[D27_PARTS];
};
#define D27_TRANSFER ((sizeof(struct d27_map) + 4095u) & ~4095u)

/* Check every member, including overlaps within a fragmented file. Bound
 * arithmetic by subtraction before adding. Never sort the file's extents. */
static int
d27_layout(const struct d27_map *m, unsigned required)
{
	if (m->magic != D27_MAGIC || !m->limit) {
		return 0;
	}
	for (unsigned i = 0; i < D27_PARTS; i++) {
		const struct d27_volume *v = m->vol + i;
		uint32_t total = 0;
		if ((!v->n && (required & (1u << i))) || v->n > D27_MAX) {
			return 0;
		}
		for (unsigned j = 0; j < v->n; j++) {
			struct d27_span a = v->span[j];
			if (!a.start || !a.blocks || a.start >= m->limit ||
			    a.blocks > m->limit - a.start || a.blocks > m->limit - total) {
				return 0;
			}
			for (unsigned k = 0; k <= i; k++) {
				const struct d27_volume *other = m->vol + k;
				for (unsigned s = 0; s < (i == k ? j : other->n); s++) {
					struct d27_span b = other->span[s];
					if (b.start < a.start + a.blocks && a.start < b.start + b.blocks) {
						return 0;
					}
				}
			}
			total += a.blocks;
		}
		if (v->blocks != total) {
			return 0;
		}
	}
	return 1;
}

static inline int
d27_valid(const struct d27_map *m)
{
	return (m->vol[D27_VAR].blocks == 256u * 256 || m->vol[D27_VAR].blocks == 49152u * 256) &&
	    d27_layout(m, (1u << (D27_VAR + 1)) - 1);
}

/* The kernel cuts each request at the next boundary. The loader repeats
 * this check on its own immutable map and refuses a crossing request. */
static inline uint32_t
d27_piece(const struct d27_map *m, uint64_t lba, uint64_t count, uint32_t *physical)
{
	const struct d27_volume *v = &m->vol[D27_VAR];
	if (!count || lba >= v->blocks || count > v->blocks - lba || v->n > D27_MAX) {
		return 0;
	}
	for (unsigned i = 0; i < v->n; i++) {
		const struct d27_span *s = v->span + i;
		if (lba < s->blocks) {
			if (s->start >= m->limit || s->blocks > m->limit - s->start) {
				return 0;
			}
			*physical = s->start + (uint32_t)lba;
			return count < s->blocks - lba ? (uint32_t)count : s->blocks - (uint32_t)lba;
		}
		lba -= s->blocks;
	}
	return 0;
}
#endif
