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
	if (strcmp(name, "cold") == 0) {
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
	CHECK(logged(success) == ok && logged("slpi: step 1 failed") != ok);
	CHECK(maps == unmaps && maps == (fail_at ? 1u : 2u));
	if (ok) {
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
	} else {
		survey(argv[1]);
	}
	return 0;
}
