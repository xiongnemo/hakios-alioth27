/* An offline layout for the application processor's two items at a cold
 * start of the K40 sensor hub. Input is a bounded, read-only SMEM view.
 * This describes the first publication only. A later live allocator would
 * have to lock SMEM, reread all ownership and bounds, publish the item
 * before its version, then ring the doorbell. No allocation here. */
#ifndef HAKIOS_SLPI_LINK_H
#define HAKIOS_SLPI_LINK_H

#include "smem.h"
#include "smp2p.h"

#define SLPI_HOST               3u
#define SLPI_SMP2P_AP           430u
#define SLPI_QUEUE_AP           479u
#define SLPI_TX_BYTES           0x4000u

struct slpi_link_plan {
	uint32_t partition, initial, smp_data, queue_data, end;
	struct smem_entry smp, tx;
};

_Static_assert(sizeof(struct smp2p) == 340, "SMP2P item size");
_Static_assert(sizeof(struct smem_entry) == 16, "private SMEM entry size");

/* The partition may be listed in either direction. A zero item count
 * alone cannot distinguish an empty partition from a truncated chain. */
static inline bool
slpi_first_link(const struct hakios_smem *area, struct slpi_link_plan *out)
{
	struct smem_table toc;
	struct smem_partition h;
	uint32_t line, size;
	struct slpi_link_plan p = { 0 };

	if (!out) return false;
	*out = p;
	if (!area || !area->at || area->size < SMEM_TABLE_SIZE) return false;
	uint32_t limit = area->size - SMEM_TABLE_SIZE;
	uint32_t start = hakios_smem_partition(area, 0, SLPI_HOST, &line, &size);
	if (!start || start % 8 || size % 8 || (uint64_t)start + size > limit ||
	    line != 32 || !hakios_smem_peek(area, start, &h, sizeof(h)) ||
	    memcmp(h.magic, "$PRT", 4) || h.size != size ||
	    !((h.host0 == 0 && h.host1 == SLPI_HOST) || (h.host1 == 0 && h.host0 == SLPI_HOST)) ||
	    h.free_uncached != sizeof(h) || h.free_cached != size ||
	    !hakios_smem_peek(area, limit, &toc, sizeof(toc)) ||
	    memcmp(toc.magic, "$TOC", 4) || toc.version != 1 || toc.count > SMEM_MOST_PARTITIONS) {
		return false;
	}

	unsigned matches = 0;
	for (unsigned i = 0; i < toc.count; i++) {
		struct smem_table_entry e;
		if (!hakios_smem_peek(area, limit + sizeof(toc) + i * sizeof(e), &e, sizeof(e))) return false;
		if (!e.size) continue;
		uint64_t end = (uint64_t)e.offset + e.size;
		if ((e.host0 == 0 && e.host1 == SLPI_HOST) || (e.host1 == 0 && e.host0 == SLPI_HOST)) {
			if (e.offset != start || e.size != size || e.cacheline != line) return false;
			matches++;
		} else if (e.offset < start + size && end > start) {
			return false;
		}
	}
	if (matches != 1) return false;

	/* All item offsets below are relative to the beginning of this
	 * partition. The four bytes of SMP2P padding belong to its entry. */
	p.partition = start;
	p.initial = h.free_uncached;
	p.smp = (struct smem_entry){ .canary = SMEM_CANARY, .item = SLPI_SMP2P_AP,
		.size = (sizeof(struct smp2p) + 7u) & ~7u };
	p.smp.padding_data = p.smp.size - sizeof(struct smp2p);
	p.tx = (struct smem_entry){ .canary = SMEM_CANARY, .item = SLPI_QUEUE_AP, .size = SLPI_TX_BYTES };
	p.smp_data = p.initial + sizeof(p.smp);
	p.queue_data = p.smp_data + p.smp.size + sizeof(p.tx);
	p.end = p.queue_data + p.tx.size;
	if (p.end > h.free_cached) return false;
	*out = p;
	return true;
}

/* Produce the local value only. The version returned separately must
 * become visible last. A client announcing the AP asleep can receive a
 * first light measurement but no subsequent updates. */
static inline uint32_t
slpi_ap_state(struct smp2p *s)
{
	*s = (struct smp2p){
		.magic = SMP2P_MAGIC, .local = 0, .remote = SLPI_HOST, .total = 16, .valid = 2,
		.entry = { { .name = "master-kernel" }, { .name = "sleepstate", .value = 1 } }
	};
	return (SMP2P_RESTART_ACKS << 8) | SMP2P_VERSION;
}
#endif
