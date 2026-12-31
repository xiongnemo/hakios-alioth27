/* K40, picker. These routines never receive a write service. */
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
#ifdef PICK_PROGRESS
			PICK_PROGRESS();
#endif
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

#include "pick_policy.h"

/* Same block-zero guard as init's dsu_nx. No repair and no formatting.
 * The kernel will still validate the live checkpoint at mount time. */
static int
pick_data_nx(const uint8_t *p, uint32_t blocks)
{
	const uint64_t mod = 0xffffffffULL;
	uint32_t descriptors = d27_u32(p + 104);
	uint64_t a = 0, b = 0;
	if (pick_nx_blocks(p, blocks, (uint64_t)blocks << 12) != blocks ||
	    !descriptors || descriptors > blocks || !dsu_u64(p + 112) ||
	    dsu_u64(p + 112) > blocks - descriptors) return 0;
	for (unsigned i = 8; i < 4096; i += 4) {
		a = (a + d27_u32(p + i)) % mod;
		b = (b + a) % mod;
	}
	uint64_t check = mod - (a + b) % mod;
	return d27_u32(p) == check && d27_u32(p + 4) == mod - (a + check) % mod;
}

static const char *
pick_data_check(efi_block_io *meta, efi_block_io *data, const uint8_t *expected)
{
	uint8_t actual[32];
	if (!data || !data->media || !data->media->present || !data->media->logical ||
	    data->media->read_only || !data->write_blocks || !data->flush_blocks)
		return "Data media unavailable or read-only";
	if (!d27_scan(&menu_map, meta, data))
		return "LP copies differ or failed validation";
	if (!d27_valid(&menu_map) || menu_map.vol[D27_BOOT].blocks != 16384 ||
	    menu_map.vol[D27_VAR].blocks != 12582912)
		return "Need 3 protected files, 64 MiB Boot and 48 GiB Data, no overlap";
	if (expected) {
		sha256((const uint8_t *)&menu_map, sizeof(menu_map), actual);
		if (memcmp(actual, expected, sizeof(actual))) return "LP mapping changed while reading Boot";
	}
	if (!pick_read(data, &menu_map.vol[D27_VAR], 0, 1, ufs_buffer, 0) ||
	    !pick_data_nx(ufs_buffer, menu_map.vol[D27_VAR].blocks))
		return "Invalid Data APFS header. No format";
	return NULL;
}

static int
pick_offer_matches(const struct d27_map *checked, const struct d27_map *offered,
    uint32_t reserved, uint32_t expected_crc)
{
	return reserved == expected_crc && !memcmp(checked, offered, sizeof(*checked));
}
