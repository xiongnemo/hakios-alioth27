/* Actual DSU map parser and resident I/O. All media here are synthetic. */
#include <stdio.h>
#include <string.h>
#include "efi.h"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "src/block_page.h"
#include "src/dsu_extents.c"
#define BLOCK_BUFFER_SIZE (1u << 20)
static uint8_t ufs_buffer[BLOCK_BUFFER_SIZE], block_buffer[BLOCK_BUFFER_SIZE];
static uint8_t metadata[2 << 20], sector[4096];
static struct loader_block block_shared;
static int block_write_part = -1;
static efi_block_io *block_bios[BLOCK_MAX_PARTS], host, meta;
static uint64_t block_writes, block_write_bytes;
static unsigned failed, checked, writes, flushes, physical;
static int fail_flush, corrupt;
#define CHECK(x) do { checked++; if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); failed++; } } while (0)
#define print(...) ((void)0)
#define flush_dcache(a,b) ((void)(a),(void)(b))
#define clean_dcache(a,b) flush_dcache(a,b)
static int hc_list_is_uefis(void) { return 1; }
static void block_keep_last(void) {}
static uint32_t
ufs_crc32(const uint8_t *p, uint64_t n)
{
	uint32_t c = 0xffffffffu;

	for (uint64_t i = 0; i < n; i++) {
		c ^= p[i];
		for (int k = 0; k < 8; k++) {
			c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
		}
	}
	return ~c;
}
static int starts_with(const char *s, const char *prefix) { return !strncmp(s, prefix, strlen(prefix)); }
static efi_block_io *partition_named(const char *name) { return !strcmp(name, "metadata") ? &meta : &host; }
#include "src/dsu_data.c"

static efi_status
read_blocks(efi_block_io *io, uint32_t id, uint64_t lba, uint64_t n, void *out)
{
	if (io == &meta) {
		if (lba >= sizeof(metadata) / 4096 || n > sizeof(metadata) - lba * 4096) return EFI_ERROR_BIT;
		memcpy(out, metadata + lba * 4096, n);
	} else {
		CHECK(n == 4096 && lba == physical);
		memcpy(out, sector, sizeof(sector));
		if (corrupt) ((uint8_t *)out)[1] ^= 1;
	}
	return 0;
}

static efi_status
write_blocks(efi_block_io *io, uint32_t id, uint64_t lba, uint64_t n, void *in)
{
	CHECK(io == &host && id == 7 && n == 4096 && (lba == 500 || lba == 501 || lba == 1000 || lba == 66533));
	physical = (unsigned)lba;
	writes++;
	memcpy(sector, in, sizeof(sector));
	return 0;
}
static efi_status flush(efi_block_io *io) { flushes++; return fail_flush ? EFI_ERROR_BIT : 0; }
static void u32(uint8_t *p, uint32_t x) { memcpy(p, &x, 4); }
static void u64(uint8_t *p, uint64_t x) { memcpy(p, &x, 8); }

static void
seal(uint8_t *h)
{
	sha256(h + 128, d27_u32(h + 44), h + 48);
	memset(h + 12, 0, 32);
	sha256(h, 128, h + 12);
}

static uint8_t *
table(uint8_t *p, int modern)
{
	uint8_t *h = p + 4096, *t = h + 128;
	memset(p, 0, 8192);
	u32(p, LP_GEOMETRY_MAGIC); u32(p + 4, 52); u32(p + 40, 262144); u32(p + 44, 1); u32(p + 48, 4096);
	sha256(p, 52, p + 8);
	u32(h, LP_HEADER_MAGIC); u32(h + 4, 10); u32(h + 8, 128); u32(h + 44, 288);
	unsigned desc[] = { 0, 2, 52, 104, 3, 24, 176, 1, 48, 224, 1, 64 };
	memcpy(h + 80, desc, sizeof(desc));
	strcpy((char *)t, modern ? "darwin27_gsi" : "system_gsi");
	u32(t + 36, 1); u32(t + 44, 1);
	strcpy((char *)t + 52, modern ? D27_DATA_NAME : "userdata_gsi");
	u32(t + 92, 1); u32(t + 96, 2);
	for (unsigned j = 0; j < 3; j++) {
		uint8_t *ex = t + 104 + 24 * j;
		u64(ex, j == 2 && modern ? 65534 * 8 : 16);
		u64(ex + 12, (modern ? (j ? (j == 1 ? 500 : 1000) : 400) : 200 + 10 * j) * 8);
	}
	u64(t + 224, 1152); u64(t + 240, 100000ull * 4096); strcpy((char *)t + 248, "userdata");
	seal(h);
	return h;
}

int
main(int argc, char **argv)
{
	if (argc == 1) { puts("map"); return 0; }
	static efi_block_media media = {.media_id = 7, .present = 1, .logical = 1, .block_size = 4096, .last_block = 99999};
	static efi_block_media mm = {.block_size = 4096, .last_block = sizeof(metadata) / 4096 - 1};
	host = (efi_block_io){ .media = &media, .read_blocks = read_blocks, .write_blocks = write_blocks, .flush_blocks = flush };
	meta = (efi_block_io){ .media = &mm, .read_blocks = read_blocks };
	/* Optional offline preflight with both active Android metadata files.
	 * No device access. Only accept exactly the represented bytes. */
	if (argc == 4 && !strcmp(argv[1], "pair")) {
		for (int i = 0; i < 2; i++) {
			uint8_t *p = metadata + i * (1 << 20);
			FILE *f = fopen(argv[i + 2], "rb");
			if (!f) return 2;
			size_t n = fread(p, 1, 1 << 20, f);
			if (ferror(f) || !feof(f) || n < 4096 + 128 + 64 ||
			    n != 4096ull + d27_u32(p + 4104) + d27_u32(p + 4140)) return 2;
			fclose(f);
			uint64_t bytes = dsu_u64(p + n - 48);
			if (!i) media.last_block = bytes / 4096 - 1;
		}
		if (!d27_offer()) return 1;
		printf("dsu-data: active pair validated, Data blocks=%u extents=%u map=%x\n",
		    d27_private.vol[D27_VAR].blocks, d27_private.vol[D27_VAR].n, block_shared.part[0].reserved);
		return 0;
	}
	CHECK(d27_select("foo=1 xdsu_data=a") == 0 && d27_select("dsu_data=darwin27data_gsi") == 1);
	CHECK(d27_select("dsu_data=userdata_gsi") < 0 && d27_select("dsu_data=darwin27data_gsi2") < 0);
	CHECK(d27_select("ufs_write=1 dsu_data=darwin27data_gsi") < 0);
	CHECK(d27_select("dsu_data=darwin27data_gsi dsu_data=darwin27data_gsi") < 0);
	uint8_t hash[32];
	sha256("abc", 3, hash);
	CHECK(hash[0] == 0xba && hash[1] == 0x78 && hash[30] == 0x15 && hash[31] == 0xad);
	CHECK(!d27_offer());
	table(metadata, 0);
	CHECK(!d27_offer());
	/* A bad raw copy is not another candidate to skip. */
	uint8_t *page = metadata + (1 << 20) - 4096;
	uint8_t *copy = metadata + sizeof(metadata) - 8192;
	table(page, 1);
	for (unsigned i = 0; i < 12; i++) {
		uint8_t *h = table(copy, 1), *t = h + 128, *e = t + 128;
		switch (i) {
		case 0: u64(e + 12, 502 * 8); break; /* distinct valid copy */
		case 1: u32(t + 96, 0); break;
		case 2: u64(e + 12, UINT64_MAX - 7); break;
		case 3: u64(e, UINT64_MAX - 7); break;
		case 4: u64(e + 12, 4001); break;
		case 5: u32(e + 20, 1); break;
		case 6: u32(e + 8, 1); break;
		case 7: u32(t + 88, 1); break;
		case 8: u32(t + 92, UINT32_MAX); break;
		case 9: u64(e, 0); break;
		case 10: u64(t + 240, 0); break;
		case 11: u32(h + 80, 10); break;
		}
		seal(h);
		CHECK(!d27_offer() && !writes);
	}
	uint8_t *changed = table(copy, 1);
	changed[128 + 176] = 'x'; /* a different valid snapshot, identical ranges */
	seal(changed);
	CHECK(!d27_offer());
	table(copy, 1);
	copy[4096 + 70] ^= 1;
	CHECK(!d27_offer());
	memset(copy, 0, 8192);
	for (unsigned i = 0; i < 4; i++) {
		uint8_t *h = table(page, 1);
		unsigned occupied[] = { 200, 210, 400, 1000 };
		u64(h + 128 + 128 + 12, occupied[i] * 8);
		seal(h);
		CHECK(!d27_offer() && !writes);
	}
	table(page, 1); table(copy, 1);
	CHECK(d27_offer() && d27_part == 0 && block_shared.parts == 1 && !writes);
	CHECK(!d27_service(D27_GET_MAP, 0, D27_TRANSFER / 4096));
	CHECK(!memcmp(block_buffer, &d27_private, sizeof(d27_private)));
	CHECK(d27_service(BLOCK_OP_WRITE, 1, 2) && d27_service(BLOCK_OP_WRITE, 65535, 2));
	CHECK(d27_service(BLOCK_OP_WRITE, 65536, 1) && d27_service(BLOCK_OP_WRITE, 0, 0));
	CHECK(d27_service(BLOCK_OP_WRITE, UINT64_MAX, 2) && !writes);
	media.media_id++;
	CHECK(d27_service(BLOCK_OP_WRITE, 1, 1) && !writes);
	media.media_id--;
	block_shared.part[0].start_lba = 200;
	memset(block_buffer, 0x65, 4096);
	CHECK(!d27_service(BLOCK_OP_WRITE, 1, 1) && physical == 501);
	CHECK(!d27_service(BLOCK_OP_WRITE, 2, 1) && physical == 1000);
	CHECK(!d27_service(BLOCK_OP_WRITE, 65535, 1) && physical == 66533);
	fail_flush = 1;
	CHECK(d27_service(BLOCK_OP_WRITE, 0, 1));
	fail_flush = 0; corrupt = 1;
	CHECK(d27_service(BLOCK_OP_WRITE, 0, 1));
	CHECK(flushes == 5 && writes == 5 && block_writes == 3);
	fprintf(stderr, "loader_data: %u checks, %u failed\n", checked, failed);
	return failed != 0;
}
