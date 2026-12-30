/* Part of the loader (included by loader.c, not compiled alone): the bounded K40 Data disk. */
/* Only the resident loader turns logical DSU data requests into physical
 * Block I/O on userdata. A private map survives the handoff, independent of
 * the kernel's copy and the oem dsu read/patch cursor. */
#include "../shared/dsu_checked.h"
static int starts_with(const char *s, const char *prefix);
static struct d27_map d27_private;
static int d27_requested, d27_part = -1;
static uint32_t d27_media_id;
static efi_block_io *d27_disk;

static int
d27_select(const char *args)
{
	int requested = 0, conflict = 0, ufs = 0, cpu = 0;
	for (const char *p = args; *p; p++) {
		if (p != args && p[-1] != ' ') {
			continue;
		}
		if (starts_with(p, "ufs=")) {
			ufs++;
		}
		if (starts_with(p, "bootcpu=")) {
			cpu++;
		}
		if (starts_with(p, "dsu_data=")) {
			p += 9;
			if (requested || !starts_with(p, D27_DATA_NAME) ||
			    (p[sizeof(D27_DATA_NAME) - 1] && p[sizeof(D27_DATA_NAME) - 1] != ' ')) {
				return -1;
			}
			requested = 1;
		}
		if (starts_with(p, "ufs_write=") || starts_with(p, "ufs_native=") ||
		    starts_with(p, "var_store=") || starts_with(p, "var_apfs=") || starts_with(p, "root_apfs=")) {
			conflict = 1;
		}
	}
	return requested && (conflict || ufs > 1 || cpu > 1) ? -1 : requested;
}

static int
d27_offer(void)
{
	efi_block_io *host = partition_named("userdata");
	if (block_shared.parts >= BLOCK_MAX_PARTS || block_write_part >= 0 || !host || !host->media ||
	    !host->media->present || !host->media->logical || host->media->read_only ||
	    !host->write_blocks || !host->flush_blocks || !hc_list_is_uefis() ||
	    !d27_scan(&d27_private, partition_named("metadata"), host) || !d27_valid(&d27_private)) {
		print("dsu-data: missing, overlapping, inconsistent or unsafe map, writes refused\n");
		return 0;
	}
	struct loader_block_part *bp = &block_shared.part[block_shared.parts];
	memset(bp, 0, sizeof(*bp));
	memcpy(bp->name, D27_DATA_NAME, sizeof(D27_DATA_NAME));
	bp->flags = D27_PART_FLAG;
	bp->unit = 0xffff;
	bp->lun = 0xff;
	bp->block_size = 4096;
	bp->blocks = d27_private.vol[D27_VAR].blocks;
	bp->reserved = ufs_crc32((const uint8_t *)&d27_private, sizeof(d27_private));
	d27_media_id = host->media->media_id;
	d27_disk = host;
	d27_part = (int)block_shared.parts;
	block_bios[block_shared.parts++] = host;
	block_keep_last();
	print("dsu-data: protected=3 blocks=%d extents=%d map=%x verified, loader only\n",
	    bp->blocks, (uint64_t)d27_private.vol[D27_VAR].n, (uint64_t)bp->reserved);
	return 1;
}

static efi_status
d27_service(uint32_t op, uint64_t lba, uint64_t count)
{
	efi_block_io *host = d27_disk;
	efi_status denied = EFI_ERROR_BIT | 15;
	uint32_t at;
	uint64_t lo = (uint64_t)(uintptr_t)block_buffer;
	if (d27_part < 0 || !host || host->media->media_id != d27_media_id || !host->media->present ||
	    host->media->block_size != 4096 || host->media->last_block != d27_private.limit - 1u ||
	    !hc_list_is_uefis() || !count || count > BLOCK_BUFFER_SIZE / 4096) {
		return denied;
	}
	uint64_t bytes = count * 4096;
	if (op == D27_GET_MAP && !lba && bytes == D27_TRANSFER) {
		memcpy(block_buffer, &d27_private, sizeof(d27_private));
		memset(block_buffer + sizeof(d27_private), 0, bytes - sizeof(d27_private));
		clean_dcache(lo, lo + bytes);
		return 0;
	}
	if (d27_piece(&d27_private, lba, count, &at) != count) {
		return denied;
	}
	efi_status s;
	uint32_t crc = 0;
	if (op == BLOCK_OP_WRITE && !host->media->read_only) {
		flush_dcache(lo, lo + bytes);
		crc = ufs_crc32(block_buffer, bytes);
		s = host->write_blocks(host, d27_media_id, at, bytes, block_buffer);
		if (EFI_ERROR(s) || EFI_ERROR(s = host->flush_blocks(host))) {
			return s;
		}
	} else if (op != BLOCK_OP_READ) {
		return denied;
	}
	s = host->read_blocks(host, d27_media_id, at, bytes, block_buffer);
	flush_dcache(lo, lo + bytes);
	if (op == BLOCK_OP_WRITE && !EFI_ERROR(s)) {
		if (ufs_crc32(block_buffer, bytes) != crc) {
			return EFI_ERROR_BIT | 10;
		}
		block_writes++;
		block_write_bytes += bytes;
	}
	return s;
}
