/* K40, RAM menu only. These routines never receive a write service. */
#include "dsu_checked.h"

static struct d27_map menu_map;

static efi_block_io *
pick_disk(void)
{
	efi_block_io *data = partition_named("userdata");
	if (!d27_scan_lp(&menu_map, partition_named("metadata"), data, 1) ||
	    !d27_layout(&menu_map, (1u << D27_SYS) | (1u << D27_BOOT))) {
		return NULL;
	}
	return data;
}

/* Reassemble in file order, even across a split in the first 8 KiB.
 * The XNUP reservation can be Device memory. Only give the firmware a
 * normal, aligned transfer buffer there. System RAM takes direct DMA. */
static int
pick_read(efi_block_io *data, const struct d27_volume *v, uint32_t first,
    uint32_t n, uint8_t *out, int bounce)
{
	if (!n || first >= v->blocks || n > v->blocks - first) {
		return 0;
	}
	for (unsigned i = 0; i < v->n && n; i++) {
		const struct d27_span *s = &v->span[i];
		if (first >= s->blocks) {
			first -= s->blocks;
			continue;
		}
		while (first < s->blocks && n) {
			uint32_t take = bounce ? sizeof(ufs_buffer) / 4096 : 2048;
			if (take > n) take = n;
			if (take > s->blocks - first) take = s->blocks - first;
			uint32_t bytes = take * 4096;
			if (EFI_ERROR(data->read_blocks(data, data->media->media_id,
			    (uint64_t)s->start + first, bytes, bounce ? ufs_buffer : out))) {
				return 0;
			}
			if (bounce) memcpy(out, ufs_buffer, bytes);
			out += bytes;
			first += take;
			n -= take;
		}
		first = 0;
	}
	return n == 0;
}

static inline uint32_t
pick_nx_blocks(const uint8_t *p, uint64_t capacity, uint64_t bytes_free)
{
	uint64_t count = dsu_u64(p + 40);
	if (memcmp(p + 32, "NXSB", 4) || d27_u32(p + 36) != 4096 || count < 2 ||
	    count > UINT32_MAX || count > capacity || count > bytes_free / 4096) {
		return 0;
	}
	return (uint32_t)count;
}
