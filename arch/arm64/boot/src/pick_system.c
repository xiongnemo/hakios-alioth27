/* Part of the loader (included by loader.c, not compiled alone): the K40 menu child. */
/* The resident container goes into the same reservation as oem dsu load.
 * run.c publishes the resident system as md0 and the small disk as md1. */

#if LOG_PARTITION_WRITE
#error "The RAM menu requires a memory-only log"
#endif

static int
pick_system(struct payload_info *pi)
{
	const struct d27_volume *v = &menu_map.vol[D27_SYS];
	efi_block_io *data = partition_named("userdata");
	efi_block_io *meta = partition_named("metadata");
	if (!pi->cmdline || !(pick_mode = pick_line((const uint8_t *)pi->cmdline, str_len(pi->cmdline) + 1))) {
		print_shown("Bad iOS 27 boot policy\n");
		return 0;
	}
	if (pick_mode == PICK_DATA) {
		const char *error = pick_data_check(meta, data, NULL);
		if (error) {
			print_shown("iOS 27: %s\n", error);
			return 0;
		}
		pick_device = data;
		pick_media = data->media->media_id;
	} else if (!d27_scan_lp(&menu_map, meta, data, 1) ||
	    !d27_layout(&menu_map, 1u << D27_SYS)) {
		print_shown("iOS 27: invalid system LP\n");
		return 0;
	}
	uint64_t reserved = RESIDENT_RD_OFFSET + RESIDENT_RD_RESERVE;
	if (!data || pi->resident_rd || pi->resident || !pi->ramdisk_size ||
	    !choose_window(pi) || win_size <= reserved || !pick_window_free(win_base, win_size) ||
	    !pick_read(data, v, 0, 1, ufs_buffer, 0)) {
		print_shown("iOS 27: no system partition or RAM window\n");
		return 0;
	}
	uint32_t n = pick_nx_blocks(ufs_buffer, v->blocks, win_size - reserved);
	uint8_t *dest = (uint8_t *)(win_base + RESIDENT_RD_OFFSET);
	if (!n || !pick_read(data, v, 0, n, dest, 0) ||
	    pick_nx_blocks(dest, v->blocks, win_size - reserved) != n) {
		print_shown("iOS 27: bad APFS extent or system read failed\n");
		return 0;
	}
	resident_rd_size = (uint64_t)n << 12;
	print("iOS 27: darwin27_gsi %d bytes in RAM\n", resident_rd_size);
	return 1;
}
