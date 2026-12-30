/* Run the RAM picker's own decoder on synthetic media, or on the two
 * private build outputs and the original 16.5 boot image, read-only. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "efi.h"
#include "src/conventions.h"
#include "shared/lp_numbers.h"
#define print(...) ((void)0)
#define CHECK(x) do { ++count; if (!(x)) { ++failed; fprintf(stderr, "line %u: %s\n", __LINE__, #x); } } while (0)
static unsigned count, failed, reads, fail_read;
static uint8_t ufs_buffer[1 << 20], disk[16 * 4096], window[4 * 4096];
static efi_block_io raw;
static efi_block_io *partition_named(const char *name) { (void)name; return NULL; }
#include "shared/pick_disk.h"
#include "shared/pick.h"

static efi_status
read_test(efi_block_io *io, uint32_t id, uint64_t lba, uint64_t bytes, void *out)
{
	if (io != &raw || id != 7 || lba >= 16 || bytes > (16 - lba) * 4096 ||
	    bytes % 4096 || ++reads == fail_read) return EFI_ERROR_BIT;
	memcpy(out, disk + lba * 4096, bytes);
	return 0;
}

static void put(uint8_t *p, uint32_t x) { memcpy(p, &x, 4); }

/* Real LP structure with a historical System-only record, then Boot.
 * Only the RAM reader may tolerate the former. No real sector data. */
static uint8_t meta[16384];
static efi_status
read_lp(efi_block_io *io, uint32_t id, uint64_t lba, uint64_t bytes, void *out)
{
	if (!io || id || lba || bytes != sizeof(meta)) return EFI_ERROR_BIT;
	memcpy(out, meta, bytes);
	return 0;
}

static void
make_lp(uint8_t *p, unsigned n, uint32_t sys)
{
	uint8_t *h = p + 4096, *t = h + 128;
	memset(p, 0, 8192);
	put(p, LP_GEOMETRY_MAGIC); put(p + 4, 52); put(p + 40, 262144);
	put(p + 44, 1); put(p + 48, 4096); sha256(p, 52, p + 8);
	put(h, LP_HEADER_MAGIC); put(h + 4, 10); put(h + 8, 128);
	unsigned len = n * 76 + 112;
	put(h + 44, len);
	unsigned desc[] = { 0,n,52, n*52,n,24, n*76,1,48, n*76+48,1,64 };
	memcpy(h + 80, desc, sizeof(desc));
	for (unsigned i = 0; i < n; i++) {
		uint8_t *e = t + i * 52, *ex = t + n * 52 + 24 * i;
		strcpy((char *)e, i ? "darwin27boot_gsi" : "darwin27_gsi");
		put(e + 36, 1); put(e + 40, i); put(e + 44, 1);
		put(ex, 16); put(ex + 12, (i ? 400 : sys) * 8);
	}
	put(t + len - 64, 1152); put(t + len - 48, 1000 * 4096);
	strcpy((char *)t + len - 40, "userdata");
	sha256(t, len, h + 48);
	sha256(h, 128, h + 12);
}

static void
maps(void)
{
	efi_block_media m = { .block_size = 4096, .last_block = 3 };
	efi_block_io table = { .media = &m, .read_blocks = read_lp };
	efi_block_media b = { .block_size = 4096, .last_block = 999 };
	efi_block_io data = { .media = &b, .read_blocks = read_test };
	unsigned req = (1u << D27_BOOT) | (1u << D27_SYS);
	make_lp(meta, 1, 200);
	make_lp(meta + 8192, 2, 200);
	CHECK(!d27_scan(&menu_map, &table, &data));
	CHECK(d27_scan_lp(&menu_map, &table, &data, 1) && d27_layout(&menu_map, req));
	CHECK(!d27_valid(&menu_map));
	make_lp(meta, 2, 201);
	CHECK(!d27_scan_lp(&menu_map, &table, &data, 1));
	make_lp(meta, 2, 200);
	CHECK(d27_scan(&menu_map, &table, &data));
	meta[4096 + 48] ^= 1;
	CHECK(!d27_scan_lp(&menu_map, &table, &data, 1));
	make_lp(meta, 2, 400);
	make_lp(meta + 8192, 2, 400);
	CHECK(d27_scan_lp(&menu_map, &table, &data, 1) && !d27_layout(&menu_map, req));
	memset(&menu_map, 0, sizeof(menu_map));
}

static unsigned
entry(uint8_t *p, const char *key, unsigned n)
{
	memcpy(p, key, strlen(key));
	put(p + 16, n);
	return 24 + ((n + 15) & ~15u);
}

static void
pe(uint8_t *p)
{
	memcpy(p, "MZ", 2);
	put(p + 60, 64);
	memcpy(p + 64, "PE\0\0\x64\xaa", 6);
	put(p + 88, 0x20b);
	put(p + 156, 10);
}

static unsigned
bundle(uint8_t *p)
{
	memset(p, 0, 12288);
	uint8_t *at = p + 8;
	pe(at + 24);
	at += entry(at, "loader.efi", 160);
	put(at + 24, 0xfeedfacf);
	at += entry(at, "kernel", 128);
	memcpy(at + 24 + 32, "NXSB", 4);
	put(at + 24 + 36, 4096);
	put(at + 24 + 40, 2);
	at += entry(at, "ramdisk", 8192);
	memcpy(at + 24, "IDNT", 4);
	put(at + 28, 1);
	put(at + 32, 72);
	at += entry(at, "identity", 72);
	static const char line[] = "loader_return_after=180 bootcpu=7";
	memcpy(at + 24, line, sizeof(line));
	at += entry(at, "cmdline", sizeof(line));
	at += 24;
	put(p, PAYLOAD_MAGIC);
	put(p + 4, at - p - 8);
	return at - p;
}

static int
file_check(const char *name, int target)
{
	FILE *f = fopen(name, "rb");
	if (!f) return 0;
	uint8_t header[8192], got[32];
	if (target == 16) {
		int ok = !fseek(f, 64 << 20, SEEK_SET) && fread(header, 1, sizeof(header), f) == sizeof(header) &&
		    pick_16_prefix(header, 128 << 20);
		if (!ok || fseek(f, (64 << 20) + 4096, SEEK_SET)) { fclose(f); return 0; }
		unsigned len = dsu_u64(header + 8);
		uint8_t *buf = malloc(len);
		ok = buf && fread(buf, 1, len, f) == len;
		if (ok) {
			sha256(buf, len, got);
			ok = !memcmp(header + 16, got, 32);
		}
		free(buf);
		fclose(f);
		return ok;
	}
	if (fseek(f, 0, SEEK_END)) { fclose(f); return 0; }
	long file = ftell(f);
	rewind(f);
	if (file < 32 || file > (64 << 20)) { fclose(f); return 0; }
	long len = file;
	if (target == 27) {
		if (file != (64 << 20) || fread(header, 1, 4096, f) != 4096 ||
		    memcmp(header, "HK27RAM1", 8) || d27_u32(header + 8) != 1 || d27_u32(header + 12) != 4096 ||
		    dsu_u64(header + 16) > (uint64_t)(file - 4096)) { fclose(f); return 0; }
		len = dsu_u64(header + 16);
	}
	struct pick_image img;
	uint8_t *buf = malloc(len);
	int ok = buf && fread(buf, 1, len, f) == (size_t)len &&
	    pick_entries(buf, len, target == 27 ? PICK_27 : PICK_16, &img);
	if (ok && target == 27) {
		sha256(buf, len, got);
		ok = !memcmp(header + 24, got, 32);
	}
	free(buf);
	fclose(f);
	return ok;
}

int
main(int argc, char **argv)
{
	if (argc == 1) { puts("menu"); return 0; }
	if (argc == 5 && !strcmp(argv[1], "files")) {
		CHECK(file_check(argv[2], 0));
		CHECK(file_check(argv[3], 16));
		CHECK(file_check(argv[4], 27));
		printf("outer, bootpart and 27 file checks %u, failed %u\n", count, failed);
		return !!failed;
	}
	if (argc != 2 || strcmp(argv[1], "menu")) return 2;
	struct pick_menu m = { PICK_ANDROID, PICK_TICKS };
	CHECK(pick_step(&m, 1, 1, 0) == -1 && m.selected == PICK_27);
	CHECK(pick_step(&m, 1, 0, 13) == PICK_27);
	CHECK(pick_step(&m, 1, 1, 0) == -1 && m.selected == PICK_16);
	CHECK(pick_step(&m, 1, 0, 0) == PICK_16);
	CHECK(pick_step(&m, 1, 1, 0) == -1 && m.selected == PICK_ANDROID);
	CHECK(pick_step(&m, 1, 2, 0) == -1 && m.selected == PICK_16);
	int early = 0;
	for (unsigned i = 1; i < PICK_TICKS; i++) early |= pick_step(&m, 0, 0, 0) != -1;
	CHECK(!early && pick_step(&m, 0, 0, 0) == PICK_ANDROID && PICK_ERROR_SECONDS == 10);
	CHECK(pick_disk() == NULL);
	maps();
#define LINE(str) pick_line((const uint8_t *)(str), sizeof(str))
	CHECK(LINE("bootcpu=7 loader_return_after=180"));
	CHECK(!LINE("bootcpu=7 loader_return_after=0"));
	CHECK(!LINE("bootcpu=7 loader_return_after=180 bootcpu=0"));
	CHECK(!LINE("bootcpu=7 loader_return_after=180 ufs=2"));
	CHECK(!LINE("bootcpu=7 loader_return_after=180 dsu_data=darwin27data_gsi"));
	CHECK(!LINE("bootcpu=7 loader_return_after=180 -ufs_write=1"));
	CHECK(!LINE("bootcpu=7 loader_return_after=180 var_apfs=1"));
	CHECK(!LINE("bootcpu=7 loader_return_after=180 rd=disk1"));
	CHECK(!LINE("bootcpu=7 loader_return_after=180\0 ufs=2"));
	CHECK(!LINE("bootcpu=7"));
	static efi_block_media media = { .block_size = 4096, .media_id = 7, .last_block = 15 };
	raw = (efi_block_io){ .media = &media, .read_blocks = read_test };
	struct d27_volume *v = menu_map.vol + D27_BOOT;
	menu_map.magic = D27_MAGIC;
	menu_map.limit = 16;
	*v = (struct d27_volume){ .n = 3, .blocks = 4, .span = { {4,1}, {12,1}, {8,2} } };
	unsigned req = 1u << D27_BOOT;
	CHECK(d27_layout(&menu_map, req) && !d27_valid(&menu_map));
	CHECK(!d27_layout(&menu_map, req | (1u << D27_SYS)));
	v->span[1].start = 9;
	CHECK(!d27_layout(&menu_map, req));
	v->span[1].start = 12;
	CHECK(!pick_read(&raw, v, 4, 1, window, 0));
	CHECK(!pick_read(&raw, v, 3, 2, window, 0));
	CHECK(!pick_read(&raw, v, 0, 0, window, 0));
	struct pick_image img;
	uint8_t *h = disk + 4 * 4096;
	memcpy(h, "HK27RAM1", 8);
	put(h + 8, 1);
	put(h + 12, 4096);
	unsigned n = bundle(window);
	put(h + 16, n);
	sha256(window, n, h + 24);
	memcpy(disk + 12 * 4096, window, 4096);
	memcpy(disk + 8 * 4096, window + 4096, 8192);
	memset(window, 0xff, sizeof(window));
	CHECK(!pick_27(&raw, v, window, &img) && img.n == 160 && reads == 3);
	CHECK(pick_27(NULL, v, window, &img) != NULL);
	for (unsigned i = 1; i <= 3; i++) {
		reads = 0;
		fail_read = i;
		CHECK(pick_27(&raw, v, window, &img) != NULL);
	}
	fail_read = 0;
	h[24] ^= 1;
	CHECK(pick_27(&raw, v, window, &img) != NULL);
	h[24] ^= 1;
	disk[8 * 4096 + 1] ^= 1;
	CHECK(pick_27(&raw, v, window, &img) != NULL);
	disk[8 * 4096 + 1] ^= 1;
	for (unsigned i = 0; i <= 20; i += 4) {
		h[i] ^= 0x80;
		CHECK(pick_27(&raw, v, window, &img) != NULL);
		h[i] ^= 0x80;
	}
	put(h + 16, 3 * 4096 + 1);
	CHECK(pick_27(&raw, v, window, &img) != NULL);
	n = bundle(window);
	CHECK(!pick_entries(window, n - 1, PICK_27, &img));
	CHECK(!pick_entries(window, n, PICK_16, &img));
	memset(window + 192, 0, 16);
	memcpy(window + 192, "loader.efi", 10);
	CHECK(!pick_entries(window, n, PICK_27, &img));
	bundle(window);
	put(window + 24, UINT32_MAX);
	CHECK(!pick_entries(window, n, PICK_27, &img));
	bundle(window);
	window[32] = 0;
	CHECK(!pick_entries(window, n, PICK_27, &img));
	memset(window, 0, sizeof(window));
	memcpy(window + 32, "NXSB", 4);
	put(window + 36, 4096);
	put(window + 40, 1038765);
	CHECK(pick_nx_blocks(window, 1572864, 4254781440ULL) == 1038765);
	CHECK(!pick_nx_blocks(window, 1038764, 4254781440ULL));
	CHECK(!pick_nx_blocks(window, 1572864, 4254781439ULL));
	put(window + 44, UINT32_MAX);
	CHECK(!pick_nx_blocks(window, 1572864, UINT64_MAX));
	CHECK(!pick_16_prefix(h, 0x4000000));
	printf("RAM menu and disks: %u checks, failed %u\n", count, failed);
	return !!failed;
}
