/* Part of the loader (included by loader.c, not compiled alone): the K40 RAM menu child. */
/* The resident container goes into the same reservation as oem dsu load.
 * run.c publishes the resident system as md0 and the small disk as md1. */
#include "../shared/pick_disk.h"
#if LOG_PARTITION_WRITE
#error "The RAM menu requires a memory-only log"
#endif

static int
pick_system(struct payload_info *pi)
{
	const struct d27_volume *v = &menu_map.vol[D27_SYS];
	efi_block_io *data = pick_disk();
	uint64_t reserved = RESIDENT_RD_OFFSET + RESIDENT_RD_RESERVE;
	if (!data || pi->resident_rd || pi->resident || !pi->ramdisk_size ||
	    !choose_window(pi) || win_size <= reserved || !pick_read(data, v, 0, 1, ufs_buffer, 0)) {
		print("iOS 27: no system partition or RAM window\n");
		return 0;
	}
	uint32_t n = pick_nx_blocks(ufs_buffer, v->blocks, win_size - reserved);
	uint8_t *dest = (uint8_t *)(win_base + RESIDENT_RD_OFFSET);
	if (!n || !pick_read(data, v, 0, n, dest, 0) ||
	    pick_nx_blocks(dest, v->blocks, win_size - reserved) != n) {
		print("iOS 27: bad APFS extent or system read failed\n");
		return 0;
	}
	resident_rd_size = (uint64_t)n << 12;
	print("iOS 27: darwin27_gsi %d bytes in RAM\n", resident_rd_size);
	return 1;
}
