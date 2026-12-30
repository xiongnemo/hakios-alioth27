#ifndef HAKIOS_CHECKED_LP_H
#define HAKIOS_CHECKED_LP_H
/* Strict liblp reader for the K40's data handoff. Keep oem dsu's legacy
 * read-only discovery separate. Reject a bad second copy even if the first
 * copy would have sufficed. The only media callbacks used here are reads. */
#if __has_include("board/dsu_map.h")
#include "board/dsu_map.h"
#else
/* In-tree single-file builds with only the generated board include. */
#include "../../../../drivers/board/dsu_map.h"
#endif
#include "dsu_sha256.h"

static uint32_t
d27_u32(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int
d27_checksum(const uint8_t *p, unsigned bytes, unsigned off)
{
	uint8_t copy[256], hash[32];
	if (bytes > sizeof(copy) || bytes < off + 32) {
		return 0;
	}
	memcpy(copy, p, bytes);
	memset(copy + off, 0, 32);
	sha256(copy, bytes, hash);
	return memcmp(hash, p + off, 32) == 0;
}

static int
d27_table(struct d27_map *m, const uint8_t *p, uint64_t room, uint8_t digest[2][32], unsigned *have)
{
	static const char names[][36] = {
		"system_gsi", "userdata_gsi", "darwin27_gsi", D27_DATA_NAME, "darwin27boot_gsi", "darwin27pick_gsi"
	};
	static const uint32_t stride[] = { 52, 24, 48, 64 };
	const uint8_t *h = p + 4096;
	uint32_t entries[4], seen = 0;
	uint8_t hash[32];
	if (room < 4096 + 128 || d27_u32(p) != LP_GEOMETRY_MAGIC || d27_u32(p + 4) != 52 ||
	    !d27_checksum(p, 52, 8) || d27_u32(p + 44) != 1 || d27_u32(p + 48) != 4096 ||
	    d27_u32(h) != LP_HEADER_MAGIC || (d27_u32(h + 4) & 65535) != 10 || (d27_u32(h + 4) >> 16) > 2) {
		return 0;
	}
	uint32_t hs = d27_u32(h + 8), ts = d27_u32(h + 44);
	if ((hs != 128 && hs != 256) || hs + (uint64_t)ts > room - 4096 ||
	    hs + (uint64_t)ts > d27_u32(p + 40) || !d27_checksum(h, hs, 12)) {
		return 0;
	}
	const uint8_t *t = h + hs;
	sha256(t, ts, hash);
	if (memcmp(hash, h + 48, 32)) {
		return 0;
	}
	uint64_t cursor = 0;
	for (unsigned i = 0; i < 4; i++) {
		const uint8_t *desc = h + 80 + 12 * i;
		entries[i] = d27_u32(desc + 4);
		if (!entries[i] || d27_u32(desc) != cursor || d27_u32(desc + 8) != stride[i]) {
			return 0;
		}
		cursor += (uint64_t)stride[i] * entries[i];
	}
	if (cursor != ts || entries[0] > D27_PARTS || entries[3] != 1) {
		return 0;
	}
	const uint8_t *dev = t + ts - 64;
	uint64_t first = dsu_u64(dev);
	if (first < 1152 || first % 8 || dsu_u64(dev + 16) != (uint64_t)m->limit * 4096 ||
	    memcmp(dev + 24, "userdata", 9) || d27_u32(dev + 60)) {
		return 0;
	}
	const uint8_t *ext = t + entries[0] * 52;
	uint32_t used = 0;
	for (unsigned part = 0; part < entries[0]; part++) {
		const uint8_t *e = t + part * 52;
		unsigned id = 0;
		while (id < D27_PARTS && memcmp(e, names[id], 36)) {
			id++;
		}
		uint32_t index = d27_u32(e + 40), n = d27_u32(e + 44);
		if (id == D27_PARTS || (seen & (1u << id)) || d27_u32(e + 48) >= entries[2] ||
		    !n || n > D27_MAX || index != used || index > entries[1] || n > entries[1] - index ||
		    d27_u32(e + 36) != (uint32_t)(id == D27_SYS16 || id == D27_SYS || id == D27_BOOT)) {
			return 0;
		}
		seen |= 1u << id;
		used += n;
		struct d27_volume *v = &m->vol[id];
		if (v->n && n != v->n) {
			return 0;
		}
		uint32_t blocks = 0;
		for (unsigned j = 0; j < n; j++) {
			const uint8_t *r = ext + (index + j) * 24;
			uint64_t len = dsu_u64(r), sector = dsu_u64(r + 12);
			if (!len || len % 8 || sector % 8 || sector < first || d27_u32(r + 8) || d27_u32(r + 20) ||
			    sector / 8 >= m->limit || len / 8 > m->limit - sector / 8 || len / 8 > m->limit - blocks) {
				return 0;
			}
			if (v->n && (v->span[j].start != sector / 8 || v->span[j].blocks != len / 8)) {
				return 0;
			}
			v->span[j].start = (uint32_t)(sector / 8);
			v->span[j].blocks = (uint32_t)(len / 8);
			blocks += (uint32_t)(len / 8);
		}
		v->n = n;
		v->blocks = blocks;
	}
	/* Never combine snapshots of the same slot. A stale copy without
	 * Data is indistinguishable from a later removal of the file. */
	unsigned slot = seen == 3 ? 0 : 1;
	if (used != entries[1] || (slot && ((seen & 3) || !(seen & (1u << D27_SYS))))) {
		return 0;
	}
	sha256(p, 4096 + hs + ts, hash);
	if ((*have & (1u << slot)) && memcmp(hash, digest[slot], 32)) {
		return 0;
	}
	memcpy(digest[slot], hash, 32);
	*have |= 1u << slot;
	return 1;
}

static int d27_scan_lp(struct d27_map *, efi_block_io *, efi_block_io *, int);

static inline int
d27_scan(struct d27_map *m, efi_block_io *meta, efi_block_io *data)
{
	return d27_scan_lp(m, meta, data, 0);
}

static int
d27_scan_lp(struct d27_map *m, efi_block_io *meta, efi_block_io *data, int boot_read_only)
{
	uint8_t digest[2][32];
	unsigned have = 0;
	const uint64_t window = sizeof(ufs_buffer), guard = 4096 + 524288;
	if (!data || !meta || !data->media || !meta->media || !meta->read_blocks || !data->read_blocks ||
	    data->media->block_size != 4096 || meta->media->block_size != 4096 ||
	    data->media->last_block >= UINT32_MAX || meta->media->last_block >= UINT32_MAX || window <= guard) {
		return 0;
	}
	memset(m, 0, sizeof(*m));
	m->limit = (uint32_t)data->media->last_block + 1;
	uint64_t size = (meta->media->last_block + 1) * 4096;
	for (uint64_t at = 0; at < size;) {
		uint64_t n = size - at > window ? window : size - at;
		if (EFI_ERROR(meta->read_blocks(meta, meta->media->media_id, at / 4096, n, ufs_buffer))) {
			return 0;
		}
		uint64_t step = at + n == size ? n : window - guard;
		for (uint64_t b = 0; b < step; b += 4096) {
			/* Only the read-only menu may see an earlier snapshot without
			 * the boot partition. d27_table still requires every occurrence
			 * of every named file to have identical extents. Data handoff
			 * always compares the entire snapshot, including absent files. */
			if (boot_read_only) {
				have = 0;
			}
			if (d27_u32(ufs_buffer + b) == LP_GEOMETRY_MAGIC && !d27_table(m, ufs_buffer + b, n - b, digest, &have)) {
				print("dsu-data: inconsistent or invalid lp_metadata, refused\n");
				return 0;
			}
		}
		at += step;
	}
	m->magic = D27_MAGIC;
	return 1;
}
#endif
