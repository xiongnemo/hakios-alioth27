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
#pragma GCC diagnostic ignored "-Wformat"
#define __offsetof offsetof
#define HAKIOS_MMIO_TEST 1
#include "board/board.c"
#include "board/soc.c"
bool hakios_alioth_dark(void) { return true; }
#include "board/slpi.c"
#undef printf

static unsigned maps, unmaps, probes;
static uint32_t managed, fail_at;
static uint8_t *smem_page, *db_page;
static const char args[] = "slpi=1 sensors=1 slpi_step=1";
static const char success[] = "slpi: step 1 ok (read only, DSP not started)";

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #test); exit(1); } } while (0)

/* What steps 4 and up use (workbench/slpi_start_test.c): the read-only steps reach none of it. */
uint32_t hakios_test_rd(vm_offset_t at __unused) { CHECK(!"a register read"); return 0; }
void hakios_test_wr(vm_offset_t at __unused, uint32_t value __unused) { CHECK(!"a register written"); }
vm_offset_t ml_io_map(vm_offset_t phys __unused, vm_size_t size __unused) { CHECK(!"registers mapped"); return 0; }
uint64_t kvtophys(vm_offset_t va __unused) { CHECK(!"a physical address"); return 0; }
void hakios_rpmh_lock(void) { CHECK(!"a request to RPMh"); }
void hakios_rpmh_unlock(void) { }
int hakios_ssc_slpi_open(const struct hakios_qrtr_ops *t __unused, uint32_t hz __unused, enum hakios_ssc_slpi_use use __unused) { CHECK(false); return 0; }
int hakios_ssc_slpi_tick(void) { CHECK(false); return 0; }
void hakios_ssc_slpi_close(void) { CHECK(false); }
void hakios_ssc_slpi_read(struct hakios_motion *m __unused) { CHECK(false); }
void hakios_ssc_slpi_say(const char *when __unused) { CHECK(false); }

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
	{
		uint32_t at = 0;
		char name[8];

		CHECK(slpi_catalog_list(&table, "sys/devices/soc0", &at, name, sizeof(name)) && !strcmp(name, "test"));
		CHECK(!slpi_catalog_list(&table, "sys/devices/soc0", &at, name, sizeof(name)));
		at = 0;
		CHECK(slpi_catalog_list(&table, "vendor", &at, name, sizeof(name)) && !strcmp(name, "etc"));
		CHECK(!slpi_catalog_list(&table, "vendor", &at, name, sizeof(name)));
		at = 0;
		CHECK(!slpi_catalog_list(&table, "vendor/et", &at, name, sizeof(name)) && at == 0);
		CHECK(!slpi_catalog_list(&table, REG_KEY, &at, name, sizeof(name)));
		CHECK(!slpi_catalog_list(&table, "vendor/etc/sensors", &at, name, 4) && at == 0);
		at = ~0u;
		CHECK(!slpi_catalog_list(&table, "vendor", &at, name, sizeof(name)));
	}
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
		CHECK(logged(!strcmp(name, "cold") ? "cold link plan 430=+48 479=+408 space=16760" : "no cold link plan"));
		CHECK(logged("lcx.lvl level=384 index=2") && logged("lmx.lvl level=384 index=2"));
		CHECK(logged(strcmp(name, "cold") == 0 ? "481=0" : "481=64 424=0 478=0 479=64"));
	}
	munmap(smem_page, 0x200000);
	munmap(db_page, 0x20000);
}

/* Six disjoint loads leave five holes, a leading guard and a trailing guard.
 * Exercise partial words, an unaligned destination, a file with no BSS,
 * BSS with no file and a table whose entries are out of address order.
 */
static void
scratch_canaries(void)
{
	const uint8_t bytes[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
	struct slpi_image_plan plan = {
		.count = 6, .span = 95,
		.piece = {
			{ bytes + 2, 5, 35, 5, 7 },
			{ bytes + 3, 8, 0, 8, 12 },
			{ NULL, 0, 77, 0, 18 },
			{ bytes + 5, 4, 46, 4, 7 },
			{ bytes + 1, 5, 16, 5, 10 },
			{ bytes + 4, 9, 59, 9, 9 },
		},
	};
	uint8_t dst[128], expected[128];

	for (unsigned guard = 8; guard < 16; guard++) {
		memset(dst, 0xa5, sizeof(dst));
		memcpy(expected, dst, sizeof(dst));
		/* Independent byte-by-byte oracle. Bytes not covered stay 0xa5. */
		for (unsigned i = 0; i < plan.count; i++) {
			const struct slpi_image_piece *s = &plan.piece[i];

			for (unsigned j = 0; j < s->memory_size; j++) {
				expected[guard + s->offset + j] = j < s->file_size ? s->data[j] : 0;
			}
		}
		CHECK(slpi_copy_to_scratch(&plan, dst + guard, plan.span));
		CHECK(!memcmp(expected, dst, sizeof(dst)));
	}
}

/* A bad last piece must leave the first one unwritten too. */
static void
scratch_refusals(void)
{
	const uint8_t src[] = { 5, 6, 7 };
	const struct slpi_image_plan good = {
		.count = 2, .span = 21,
		.piece = { { src, 3, 0, 3, 8 }, { src, 3, 16, 3, 5 } },
	};
	uint8_t dst[32], original[32];
	struct slpi_image_plan p;

	memset(dst, 0x37, sizeof(dst));
	memcpy(original, dst, sizeof(dst));
	CHECK(!slpi_copy_to_scratch(&good, dst, good.span - 1));
	CHECK(!slpi_copy_to_scratch(&good, NULL, sizeof(dst)));
	CHECK(!slpi_copy_to_scratch(NULL, dst, sizeof(dst)));
	CHECK(!memcmp(dst, original, sizeof(dst)));
#define REFUSE(change) do { \
	p = good; change; \
	CHECK(!slpi_copy_to_scratch(&p, dst, sizeof(dst))); \
	CHECK(!memcmp(dst, original, sizeof(dst))); \
} while (0)
	REFUSE(p.count = 0);
	REFUSE(p.count = SLPI_MAX_SEGMENTS + 1);
	REFUSE(p.span++);
	REFUSE(p.piece[1].data = NULL);
	REFUSE(p.piece[1].length--);
	REFUSE(p.piece[1].length++);
	REFUSE(p.piece[1].memory_size = 2);
	REFUSE(p.piece[1].memory_size = ~0u);
	REFUSE(p.piece[1].offset = ~0u);
	REFUSE(p.piece[1].offset = 7);
	REFUSE(p.piece[1].data = dst + 1);
#undef REFUSE
	p = good;
	CHECK(!slpi_copy_to_scratch(&p, (uint8_t *)&p, sizeof(p)));
	CHECK(p.count == good.count && p.span == good.span);
}

/* The planning path used by step 2, including a relocation base that is
 * found after the first load, then a failed replan with a missing last file.
 */
static void
scratch_from_mdt(void)
{
	struct slpi_image_plan plan;
	struct elf_segment entries[5];
	uint8_t dst[64];

	board = "alioth";
	CHECK(firmware("fw_ok"));
	memset(part_bytes, 0x6b, sizeof(part_bytes));
	memcpy(entries, mdt + MDT_ELF_HEADER, sizeof(entries));
	entries[2].paddr = 0x2000 + 29;
	entries[2].memory_size = 14;
	entries[3].paddr = 0x2000;
	entries[3].memory_size = 15;
	entries[4].paddr = 0x2000 + 46;
	entries[4].memory_size = 3;
	memcpy(mdt + MDT_ELF_HEADER, entries, sizeof(entries));
	CHECK(slpi_firmware(hakios_board(), &plan));
	CHECK(plan.count == 3 && plan.span == 49 && pieces == 2);
	CHECK(plan.piece[0].offset == 29 && plan.piece[1].offset == 0 && plan.piece[2].offset == 46);
	memset(dst, 0xa5, sizeof(dst));
	CHECK(slpi_copy_to_scratch(&plan, dst, sizeof(dst)));
	for (unsigned i = 0; i < sizeof(dst); i++) {
		bool file = i < 12 || (i >= 29 && i < 41);
		bool zero = (i >= 12 && i < 15) || (i >= 41 && i < 43) || (i >= 46 && i < 49);

		CHECK(dst[i] == (file ? 0x6b : zero ? 0 : 0xa5));
	}

	firmware_case = "fw_missing";
	pieces = 0;
	CHECK(!slpi_firmware(hakios_board(), &plan));
	CHECK(pieces == 2 && !plan.count);
	memset(dst, 0x37, sizeof(dst));
	CHECK(!slpi_copy_to_scratch(&plan, dst, sizeof(dst)));
	for (unsigned i = 0; i < sizeof(dst); i++) {
		CHECK(dst[i] == 0x37);
	}
}

/* Replay the empty AP/SLPI partition observed on alioth. Only the host's
 * private scratch array receives the proposed entries. Read the result
 * through the same SMEM helpers used for the unmodified survey. */
static void
link_layout(const char *name)
{
	const uint32_t bytes = 0x200000, offset = 0x17f000;
	uint8_t *buf = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(buf != MAP_FAILED);
	struct smem_table *toc = (struct smem_table *)(buf + bytes - SMEM_TABLE_SIZE);
	*toc = (struct smem_table){ .magic = "$TOC", .version = 1, .count = 2 };
	struct smem_table_entry *e = (struct smem_table_entry *)(toc + 1);
	e[0] = (struct smem_table_entry){ .offset = offset, .size = 0x30000, .host0 = 3, .host1 = 0, .cacheline = 32 };
	e[1] = (struct smem_table_entry){ .offset = offset-0x1000, .size = 0x1000, .host0 = 0, .host1 = 2, .cacheline = 32 };
	struct smem_partition *h = (struct smem_partition *)(buf + offset);
	*h = (struct smem_partition){ .magic = "$PRT", .host0 = 0, .host1 = 3, .size = e->size,
		.free_uncached = sizeof(*h), .free_cached = e->size };
	bool allowed = false;
	if (!strcmp(name, "link_cold")) {
		allowed = true;
	} else if (!strcmp(name, "link_malformed")) {
		/* Invalid canary. The item walker sees zero items. The partition is still occupied. */
		h->free_uncached += sizeof(struct smem_entry);
	} else if (!strcmp(name, "link_cached")) {
		h->free_cached -= 64;
	} else if (!strcmp(name, "link_short")) {
		h->size = h->free_cached = e->size = 0x4190;
	} else if (!strcmp(name, "link_exact")) {
		h->size = h->free_cached = e->size = 0x4198;
		allowed = true;
	} else if (!strcmp(name, "link_alias")) {
		e[1].size++;
	} else if (!strcmp(name, "link_duplicate")) {
		e[1] = e[0];
	} else if (!strcmp(name, "link_foreign")) {
		h->host1 = 2;
	} else if (!strcmp(name, "link_line")) {
		e->cacheline = 64;
	} else {
		CHECK(false);
	}
	CHECK(mprotect(buf, bytes, PROT_READ) == 0);
	struct hakios_smem view = { buf, bytes };
	struct slpi_link_plan p;
	memset(&p, 0xee, sizeof(p));
	CHECK(slpi_first_link(&view, &p) == allowed);
	if (!allowed) {
		CHECK(!p.partition && !p.end && !p.smp_data && !p.queue_data);
	} else {
		CHECK(p.partition == offset && p.initial == 32 && p.smp_data == 48 && p.queue_data == 408 && p.end == 16792);
		CHECK(p.smp.padding_data == 4 && p.tx.padding_data == 0 && p.end <= h->free_cached);
		uint8_t *copy = malloc(bytes);
		CHECK(copy != NULL);
		memcpy(copy, buf, bytes);
		struct hakios_smem staged = { copy, bytes };
		uint8_t *base = copy + offset;
		struct smp2p state;
		uint32_t version = slpi_ap_state(&state);
		CHECK(!state.version && version == 0x101 && state.local == 0 && state.remote == 3 && state.valid == 2);
		CHECK(state.total == 16 && !state.flags && state.magic == SMP2P_MAGIC);
		CHECK(smp2p_entry(&state, "master-kernel") == 0 && !state.entry[0].value);
		CHECK(smp2p_entry(&state, "sleepstate") == 1 && state.entry[1].value == 1);
		memcpy(base + p.initial, &p.smp, sizeof(p.smp));
		memcpy(base + p.smp_data, &state, sizeof(state));
		memcpy(base + p.queue_data - sizeof(p.tx), &p.tx, sizeof(p.tx));
		((struct smem_partition *)base)->free_uncached = p.end;
		memcpy(base + p.smp_data + SMP2P_AT_VERSION, &version, sizeof(version));
		struct smem_item item;
		CHECK(hakios_smem_items_of(&staged, offset, 32, &item, 1, 430) == 1);
		CHECK(item.size == 340 && item.offset == offset + 48);
		CHECK(hakios_smem_peek(&staged, item.offset, &state, sizeof(state)) && state.version == 0x101);
		CHECK(hakios_smem_items_of(&staged, offset, 32, &item, 1, 479) == 1);
		CHECK(item.size == 16384 && item.offset == offset + 408);
		CHECK(hakios_smem_items_of(&staged, offset, 32, &item, 1, SMEM_ANY_ITEM) == 2);
		CHECK(!memcmp(copy + offset + p.end, buf + offset + p.end, bytes - offset - p.end));
		CHECK(!slpi_first_link(&staged, &p));
		free(copy);
	}
	CHECK(munmap(buf, bytes) == 0);
}

/* Exercise the point at which the system takes the sensors. Even with
 * none requested, every earlier step retains the normal cadence. */
static void
idle_handoff(const char *name)
{
	struct hakios_motion m = { 0 };

	board = !strcmp(name, "idle_foreign") ? "phone-video" : "alioth";
	boot_args = !strcmp(name, "idle_off") ? "" : !strcmp(name, "idle_invalid") ? "glink_idle=4" : "glink_idle=1";
	if (!strcmp(name, "idle_dark")) boot_args = "glink_dark=1";
	if (!strcmp(name, "idle_both")) boot_args = "glink_dark=1 glink_idle=1";
	ending = !strcmp(name, "idle_stopping");
	CHECK(more_given(&m, 49) && !logged("glink_idle") && !logged("glink_dark"));
	CHECK(more_given(&m, 50));
	CHECK(logged("slpi: glink_idle=1: 4 ms after 10 quiet polls") == (!strcmp(name, "idle_on") || !strcmp(name, "idle_both")));
	CHECK(logged("slpi: glink_dark=1: 4 ms after 10 quiet polls") == !strcmp(name, "idle_dark"));
	CHECK(!maps && !probes);
}

int
main(int argc, char **argv)
{
	if (argc < 2) {
		puts("off wrong_board managed cold private duplicate adsp bad_partition bad_level bad_mapping");
		puts("fw_ok fw_fixed fw_md0 fw_missing fw_short fw_overlap fw_wrap fw_over fw_bad_hash fw_two_hashes");
		puts("fw_bad_load fw_no_header fw_blocked fw_catalog fw_catalog_short catalog");
		puts("scratch_canaries scratch_refusals scratch_from_mdt");
		puts("link_cold link_malformed link_cached link_short link_exact link_alias link_duplicate link_foreign link_line");
		puts("idle_off idle_invalid idle_foreign idle_stopping idle_on idle_dark idle_both");
	} else if (!strncmp(argv[1], "idle_", 5)) {
		idle_handoff(argv[1]);
	} else if (!strncmp(argv[1], "link_", 5)) {
		link_layout(argv[1]);
	} else if (!strcmp(argv[1], "catalog")) {
		catalog_test();
	} else if (!strcmp(argv[1], "scratch_canaries")) {
		scratch_canaries();
	} else if (!strcmp(argv[1], "scratch_refusals")) {
		scratch_refusals();
	} else if (!strcmp(argv[1], "scratch_from_mdt")) {
		scratch_from_mdt();
	} else {
		survey(argv[1]);
	}
	return 0;
}
