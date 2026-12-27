/* The real SLPI survey with read-only pages standing in for SMEM and the
 * command database. Mapping the DSP's reservation or an MMIO register fails.
 */
#include <sys/mman.h>
#include <unistd.h>
#include "fakekernel.h"

#define KERNEL 1
#define PAGE_SHIFT 14
typedef unsigned int ppnum_t;
_Static_assert((1u << PAGE_SHIFT) == PAGE_SIZE, "fake page size");
#include "board/board.c"
#include "board/slpi.c"

static unsigned maps, unmaps, probes;
static uint32_t managed, fail_at;
static uint8_t *smem_page, *db_page;
static const char args[] = "slpi=1 sensors=1 slpi_step=1";
static const char success[] = "slpi: step 1 ok (read only, DSP not started)";

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #test); exit(1); } } while (0)

boolean_t
pmap_valid_page(ppnum_t pn)
{
	probes++;
	return (pn << PAGE_SHIFT) == managed;
}

vm_offset_t
ml_io_map_unmappable(vm_offset_t phys, vm_size_t size, unsigned flags)
{
	uint8_t *data = NULL;

	CHECK(flags == VM_WIMG_WCOMB);
	if (phys == 0x80900000 && size == 0x200000) {
		data = smem_page;
	} else if (phys == 0x80860000 && size == 0x20000) {
		data = db_page;
	}
	CHECK(data != NULL);
	if (phys == fail_at) {
		return 0;
	}
	CHECK(mprotect(data, size, PROT_READ) == 0);
	maps++;
	return (vm_offset_t)data;
}

void
ml_io_unmap(vm_offset_t at, vm_size_t size)
{
	CHECK((at == (vm_offset_t)smem_page && size == 0x200000) || (at == (vm_offset_t)db_page && size == 0x20000));
	unmaps++;
}

/* A synthetic split ELF with two files and a trailing zero-filled segment. */
enum { TABLE_BYTES = MDT_ELF_HEADER + 5 * MDT_SEGMENT };
static uint8_t mdt[TABLE_BYTES + 40];
static uint8_t part_bytes[12];
static const char *firmware_case;
static unsigned pieces;

#define REG_KEY "vendor/etc/sensors/test"
#define EMPTY_KEY "sys/devices/soc0/test"
static const uint8_t catalog[] = "SLPIFW01\002\0\0\0"
    "\026\0\0\0\0" EMPTY_KEY "\0"
    "\030\003\0\0\0" REG_KEY "\0" "abc";

static void
catalog_test(void)
{
	struct slpi_catalog table;
	uint32_t n = 12;
	uint8_t altered[sizeof(catalog)];
	CHECK(sizeof(EMPTY_KEY) == 22 && sizeof(REG_KEY) == 24);
	for (unsigned i = 0; i < sizeof(catalog) - 1; i++) {
		CHECK(!slpi_catalog_open(&table, catalog, i));
		CHECK(!slpi_catalog_lookup(&table, EMPTY_KEY, &n));
	}
	CHECK(!slpi_catalog_open(&table, catalog, sizeof(catalog)));
	CHECK(slpi_catalog_open(&table, catalog, sizeof(catalog) - 1));
	CHECK(table.count == 2);
	CHECK(slpi_catalog_lookup(&table, EMPTY_KEY, &n) && n == 0);
	const uint8_t *bytes = slpi_catalog_lookup(&table, REG_KEY, &n);
	CHECK(bytes && n == 3 && !memcmp(bytes, "abc", 3));
	CHECK(!slpi_catalog_lookup(&table, REG_KEY "x", &n));
	CHECK(!slpi_catalog_lookup(&table, "/" REG_KEY, &n));
	CHECK(!slpi_catalog_lookup(&table, "sys/devices/soc0/Test", &n));
	CHECK(!slpi_catalog_lookup(&table, "sys/devices/soc0/../test", &n));
	const unsigned change[] = { 0, 8, 12, 14, 17, 38, 39, 40, 44, 67 };
	for (unsigned i = 0; i < sizeof(change) / sizeof(*change); i++) {
		memcpy(altered, catalog, sizeof(catalog));
		altered[change[i]] = 0xff;
		CHECK(!slpi_catalog_open(&table, altered, sizeof(catalog) - 1));
	}
	/* Reject a second entry with the first one's exact name. */
	memcpy(altered, catalog, 39);
	memcpy(altered + 39, catalog + 12, 27);
	CHECK(!slpi_catalog_open(&table, altered, 66));
}


dev_t
mdevlookup(int disk)
{
	CHECK(firmware_case && disk == 1);
	return strcmp(firmware_case, "fw_md0") == 0 ? (dev_t)-1 : (dev_t)1;
}

const uint8_t *
hakios_image_plain_file(int disk, const char *dir, const char *name, uint64_t *size)
{
	CHECK(firmware_case && !strcmp(dir, "fw"));
	CHECK(disk == (strcmp(firmware_case, "fw_md0") != 0));
	CHECK(strcmp(firmware_case, "fw_blocked") != 0);
	if (strcmp(name, "slpi.registry") == 0) {
		CHECK(!strncmp(firmware_case, "fw_catalog", 10));
		*size = sizeof(catalog) - (!strcmp(firmware_case, "fw_catalog") ? 1 : 2);
		return catalog;
	}
	if (strcmp(name, "slpi.mdt") == 0) {
		*size = sizeof(mdt);
		return mdt;
	}
	CHECK(strcmp(name, "slpi.b02") == 0 || strcmp(name, "slpi.b03") == 0);
	pieces++;
	if (strcmp(firmware_case, "fw_missing") == 0 && pieces == 2) {
		return NULL;
	}
	*size = strcmp(firmware_case, "fw_short") == 0 ? 5 : sizeof(part_bytes);
	return part_bytes;
}

static bool
firmware(const char *name)
{
	int fixed = strcmp(name, "fw_fixed") == 0;
	uint32_t base = fixed ? 0x88c00000 : 0x2000;
	struct elf_segment elf[5] = {
		{ 0 },
		{ .type = MDT_LOAD, .flags = 2u << 24, .offset = fixed ? TABLE_BYTES : 4096, .file_size = 40 },
		{ .type = MDT_LOAD, .flags = fixed ? 0 : SLPI_MDT_RELOCATABLE, .paddr = base, .file_size = 12, .memory_size = 4096 },
		{ .type = MDT_LOAD, .paddr = base + 4096, .file_size = 12, .memory_size = 4096 },
		{ .type = MDT_LOAD, .paddr = base + 8192, .memory_size = 8192 },
	};

	boot_args = "slpi=1 sensors=1 slpi_step=2";
	firmware_case = name;
	memcpy(mdt, "\177ELF\1\1", 6);
	mdt[28] = MDT_ELF_HEADER;
	mdt[42] = MDT_SEGMENT;
	mdt[44] = 5;
	bool ok = false;
	if (!strncmp(name, "fw_catalog", 10)) {
		boot_args = "slpi=1 sensors=1 slpi_step=3";
		ok = true;
	} else if (fixed || !strcmp(name, "fw_ok") || !strcmp(name, "fw_md0")) {
		ok = true;
	} else if (!strcmp(name, "fw_overlap")) {
		elf[4].paddr--;
	} else if (!strcmp(name, "fw_wrap")) {
		elf[4].paddr = 0xfffff000;
	} else if (!strcmp(name, "fw_over")) {
		elf[4].memory_size = 0x2f00000;
	} else if (!strcmp(name, "fw_bad_hash")) {
		elf[1].offset = TABLE_BYTES + 1;
	} else if (!strcmp(name, "fw_two_hashes")) {
		elf[0] = elf[1];
	} else if (!strcmp(name, "fw_bad_load")) {
		elf[3].file_size = elf[3].memory_size + 1;
	} else if (!strcmp(name, "fw_no_header")) {
		mdt[0] = 0;
	} else if (!strcmp(name, "fw_blocked")) {
		fail_at = 0x80860000;
	} else {
		CHECK(!strcmp(name, "fw_missing") || !strcmp(name, "fw_short"));
	}
	memcpy(mdt + MDT_ELF_HEADER, elf, sizeof(elf));
	return ok;
}

static void
survey(const char *name)
{
	board = "alioth";
	boot_args = args;
	if (strcmp(name, "off") == 0) {
		const char *absent[] = {
			"", "sensors=1", "slpi=1 sensors=1", "slpi_step=1 sensors=1", "slpi=1 slpi_step=1",
			"slpi=2 sensors=1 slpi_step=1", "slpi=1 sensors=2 slpi_step=1", "slpi=1 sensors=1 slpi_step=0",
			"slpi=1 sensors=1 slpi_step=-1", "slpi=1 sensors=1 slpi_step=99", "adsp=1 sensors=1",
		};
		for (unsigned i = 0; i < sizeof(absent) / sizeof(absent[0]); i++) {
			boot_args = absent[i];
			hakios_slpi_init();
		}
		CHECK(!maps && !probes && !logged("slpi:"));
		return;
	}
	if (strcmp(name, "wrong_board") == 0) {
		board = "phone-video";
		hakios_slpi_init();
		CHECK(!maps && !probes && logged("unsupported board"));
		return;
	}
	if (strcmp(name, "managed") == 0) {
		managed = 0x8bb00000 - PAGE_SIZE;  /* final page of the PIL reservation */
		hakios_slpi_init();
		CHECK(!maps && probes == 0x2f00000 / PAGE_SIZE && logged("XNU manages a page"));
		return;
	}

	smem_page = mmap(NULL, 0x200000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	db_page = mmap(NULL, 0x20000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(smem_page != MAP_FAILED && db_page != MAP_FAILED);
	struct smem_table *toc = (struct smem_table *)(smem_page + 0x1ff000);
	*toc = (struct smem_table){ .magic = "$TOC", .version = 1, .count = 1 };
	struct smem_table_entry *entry = (struct smem_table_entry *)(toc + 1);
	*entry = (struct smem_table_entry){ .offset = 0x10000, .size = 0x30000, .host0 = 3, .host1 = 0, .cacheline = 32 };
	struct smem_partition *part = (struct smem_partition *)(smem_page + entry->offset);
	*part = (struct smem_partition){ .magic = "$PRT", .host0 = 0, .host1 = 3, .size = entry->size,
		.free_uncached = sizeof(*part), .free_cached = entry->size };
	struct cmd_db_header *db = (struct cmd_db_header *)db_page;
	*db = (struct cmd_db_header){ .magic = { 0xdb, 0x30, 3, 0x0c } };
	db->slave[0] = (struct cmd_db_slave){ .id = CMD_DB_ARC, .count = 2, .data_offset = 512 };
	struct cmd_db_entry *rail = (struct cmd_db_entry *)db->data;
	rail[0] = (struct cmd_db_entry){ .id = "lcx.lvl", .address = 1, .length = 6 };
	rail[1] = (struct cmd_db_entry){ .id = "lmx.lvl", .address = 2, .length = 6, .offset = 8 };
	memcpy(db->data + 512, (uint16_t[]){ 0, 16, 384, 0, 0, 32, 384 }, 14);

	bool ok = false;
	if (strncmp(name, "fw_", 3) == 0) {
		ok = firmware(name);
	} else if (strcmp(name, "cold") == 0) {
		ok = true;
	} else if (strcmp(name, "private") == 0 || strcmp(name, "duplicate") == 0) {
		ok = strcmp(name, "private") == 0;
		for (int i = 0; i < 2; i++) {
			struct smem_entry *item = (struct smem_entry *)((uint8_t *)part + part->free_uncached);
			*item = (struct smem_entry){ .canary = SMEM_CANARY, .item = (i && ok) ? 479 : 481, .size = 64 };
			part->free_uncached += sizeof(*item) + item->size;
		}
	} else if (strcmp(name, "adsp") == 0) {
		entry->host0 = 2;
	} else if (strcmp(name, "bad_partition") == 0) {
		part->free_uncached = entry->size + 1;
	} else if (strcmp(name, "bad_level") == 0) {
		rail[1].length = 4;
	} else if (strcmp(name, "bad_mapping") == 0) {
		fail_at = 0x80860000;
	} else {
		CHECK(false);
	}
	hakios_slpi_init();
	CHECK(maps == unmaps && maps == (fail_at ? 1u : 2u));
	if (firmware_case) {
		CHECK(logged(success) == !fail_at);
		CHECK(logged("slpi: step 3 ok") == !strcmp(name, "fw_catalog"));
		CHECK(logged("slpi: step 3 failed") == !strcmp(name, "fw_catalog_short"));
		CHECK(!logged(REG_KEY) && !logged(EMPTY_KEY));
		CHECK(logged("slpi: step 2 ok (layout only, DSP not started)") == ok);
		CHECK(logged("slpi: step 2 failed") == (!ok && !fail_at));
		if (ok) {
			CHECK(pieces == 2 && logged("entries=5 loads=3 files=2 bytes=24 span=0x4000"));
			CHECK(logged(!strcmp(name, "fw_fixed") ? " fixed" : " relocatable"));
		} else if (strcmp(name, "fw_short") && strcmp(name, "fw_missing")) {
			CHECK(!pieces);
		}
	} else {
		CHECK(logged(success) == ok && logged("slpi: step 1 failed") != ok);
		CHECK(!logged("slpi: step 2"));
	}
	if (ok && !firmware_case) {
		CHECK(logged("lcx.lvl level=384 index=2") && logged("lmx.lvl level=384 index=2"));
		CHECK(logged(strcmp(name, "cold") == 0 ? "481=0" : "481=64 424=0 478=0 479=64"));
	}
	munmap(smem_page, 0x200000);
	munmap(db_page, 0x20000);
}

int
main(int argc, char **argv)
{
	if (argc < 2) {
		puts("off wrong_board managed cold private duplicate adsp bad_partition bad_level bad_mapping");
		puts("fw_ok fw_fixed fw_md0 fw_missing fw_short fw_overlap fw_wrap fw_over fw_bad_hash fw_two_hashes");
		puts("fw_bad_load fw_no_header fw_blocked fw_catalog fw_catalog_short catalog");
	} else if (!strcmp(argv[1], "catalog")) {
		catalog_test();
	} else {
		survey(argv[1]);
	}
	return 0;
}
