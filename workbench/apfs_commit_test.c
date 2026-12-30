/* The kernel's Data writer on a temporary regular file. A power cut leaves
 * a prefix of the device writes. Reopen independently after each block,
 * including inside a combined request. Never open a destination by name. */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "apfs_format.h"
#include "apfs_lib.h"
#include "apfs_node.h"
#include "apfs_w.h"
#include "apfs_fsw.h"

#define BS 4096u
#define ROOT APFS_ROOT_DIR_INO_NUM
#define CAPACITY (48ull << 30)
#define OK(expr) do { int status_ = (expr); if (status_) { \
	fprintf(stderr, "%s failed at %d: %d\n", #expr, __LINE__, status_); abort(); } } while (0)

struct tally { unsigned file, metadata, blocks, flush, cuts; };
static struct tally t;
static struct apfs_dev dev;
static int fd;
static bool cutting, commit, sorted;
static uint64_t visible;
static unsigned files, repeats = 1, fail_flush;

static int
read_at(void *ctx, uint64_t off, void *p, size_t n)
{
	assert(off <= CAPACITY && n <= CAPACITY - off);
	return pread(fd, p, n, (off_t)off) == (ssize_t)n ? 0 : EIO;
}

static void
check_cut(void)
{
	struct apfs_w w;
	struct apfs_wvol v;
	uint64_t id, got;
	uint8_t type, data[BS];

	OK(apfs_w_open(&w, &dev));
	assert(w.durable == visible);
	OK(apfs_wvol_open(&w, 0, &v));
	assert(apfs_fs_lookup(&v, ROOT, "temp", 4, &id, &type) == ENOENT);
	for (unsigned k = 0; k < files; ++k) {
		char name[16];
		snprintf(name, sizeof(name), "v%u", k);
		int error = apfs_fs_lookup(&v, ROOT, name, strlen(name), &id, &type);
		if (visible == 1) {
			assert(error == ENOENT);
			continue;
		}
		assert(!error);
		OK(apfs_fs_read(&v, id, 0, data, BS, &got));
		assert(got == BS);
		for (unsigned j = 0; j < BS; ++j) assert(data[j] == (uint8_t)(visible + k));
	}
	apfs_wvol_close(&v);
	apfs_w_close(&w);
	++t.cuts;
}

static int
write_at(void *ctx, uint64_t off, const void *p, size_t n)
{
	/* Catch a high allocation before growing a non-sparse file. */
	assert(off < (256u << 20) && n && !(off % BS) && !(n % BS) && t.flush <= 1);
	if (commit) ++t.metadata;
	else ++t.file;
	t.blocks += n / BS;
	if (!cutting) return pwrite(fd, p, n, (off_t)off) == (ssize_t)n ? 0 : EIO;
	for (size_t i = 0; i < n; i += BS) {
		const uint8_t *block = (const uint8_t *)p + i;
		if (t.flush == 1) {
			assert(n == BS && !memcmp(block + 32, "NXSB", 4));
			if (off) ++visible;
		}
		assert(pwrite(fd, block, BS, (off_t)(off + i)) == BS);
		check_cut();
	}
	return 0;
}

static int
flush(void *ctx)
{
	assert(commit && t.flush < 2);
	++t.flush;
	if (fail_flush == t.flush) return EIO;
	return fsync(fd) ? EIO : 0;
}

static void
seed(const char *path)
{
	uint64_t h[5], runs[16][2];
	uint8_t block[BS];
	FILE *f = fopen(path, "rb");
	assert(f && fread(h, sizeof h, 1, f) == 1);
	assert(!memcmp(h, "HKVAPFS1", 8) && h[2] == CAPACITY / BS && h[3] && h[3] <= 16);
	assert(fread(runs, 16, h[3], f) == h[3]);
	for (uint64_t i = 0; i < h[3]; ++i) {
		for (uint64_t j = 0; j < runs[i][1]; ++j) {
			assert(fread(block, BS, 1, f) == 1);
			OK(write_at(NULL, (runs[i][0] + j) * BS, block, BS));
		}
	}
	assert(fgetc(f) == EOF);
	fclose(f);
}

static const char *
kind(const struct apfs_wio *io, const struct apfs_wvol *v)
{
	const struct apfs_obj_phys *o = (const void *)io->data;
	if (!apfs_checksum_ok(io->data, BS)) return "bitmap";
	switch (o->o_type & APFS_OBJECT_TYPE_MASK) {
	case APFS_OBJECT_TYPE_NX_SUPERBLOCK: return io->addr ? "nx" : "block0";
	case APFS_OBJECT_TYPE_FS: return "vol";
	case APFS_OBJECT_TYPE_OMAP: return io->addr == v->omap_addr ? "vom" : "com";
	case APFS_OBJECT_TYPE_SPACEMAN_CIB: return "cib";
	case APFS_OBJECT_TYPE_CHECKPOINT_MAP: return "map";
	case APFS_OBJECT_TYPE_NX_REAPER: return "reaper";
	case APFS_OBJECT_TYPE_SPACEMAN: return "sm";
	case APFS_OBJECT_TYPE_BTREE:
	case APFS_OBJECT_TYPE_BTREE_NODE:
		switch (o->o_subtype) {
		case APFS_OBJECT_TYPE_OMAP: return io->addr == v->nx_omap.root ? "comtree" : "vomtree";
		case APFS_OBJECT_TYPE_FSTREE: return "catalog";
		case APFS_OBJECT_TYPE_BLOCKREFTREE: return "extref";
		case APFS_OBJECT_TYPE_SPACEMAN_FREE_QUEUE: return "fq";
		}
	}
	return "other";
}

static void
transaction(struct apfs_w *w, unsigned start, unsigned count, unsigned bytes, bool replace, bool trace)
{
	struct apfs_wvol v;
	uint64_t id, orphan;
	uint8_t data[BS], type;
	t = (struct tally){0};
	OK(apfs_wvol_open(w, 0, &v));
	v.now = 1700000000000000000ull + w->xid;
	files = count;
	for (unsigned i = start; i < start + count; ++i) {
		char name[16];
		snprintf(name, sizeof(name), "v%u", i);
		memset(data, (uint8_t)(w->xid + i), BS);
		if (replace) OK(apfs_fs_create(&v, ROOT, "temp", 0644, &id));
		else OK(apfs_fs_lookup(&v, ROOT, name, strlen(name), &id, &type));
		for (unsigned j = 0; j < repeats; ++j) {
			data[0] = (uint8_t)(w->xid + i + j);
			OK(apfs_fs_write(&v, id, 0, data, bytes));
		}
		if (replace) OK(apfs_fs_rename(&v, ROOT, "temp", 4, ROOT, name, strlen(name), 0, false, &orphan));
	}
	OK(apfs_wvol_flush(&v));
	OK(apfs_w_commit(w));
	struct apfs_wiolist *l = apfs_w_take_io(w);
	assert(l && l->super_from + 2 == l->n && l->v[l->super_from].addr && !l->v[l->n - 1].addr);
	/* These tiny transactions fit even the two queue trees in one block
	 * each. Check the map's data run before any device-side combining. */
	if (cutting && count == 1) {
		assert(l->super_from >= 5);
		unsigned first = l->super_from - 5;
		assert(!strcmp(kind(&l->v[first+4], &v), "map"));
		const char *names[] = { "fq", "fq", "reaper", "sm" };
		for (unsigned j = 0; j < 4; ++j) {
			const struct apfs_wio *io = &l->v[first+j];
			const struct apfs_obj_phys *obj = (const void *)io->data;
			assert(!strcmp(kind(io, &v), names[j]));
			assert(io->addr == l->v[first].addr + j && obj->o_xid == l->xid);
			assert((obj->o_type & APFS_OBJ_STORAGETYPE_MASK) == APFS_OBJ_EPHEMERAL);
		}
	}
	if (trace) {
		printf("xid=%llu files=%u each=%u %s:", (unsigned long long)l->xid, count, bytes,
		    replace ? "publish" : "overwrite");
		for (unsigned i = 0; i < l->n; ++i) printf(" %s@%llu", kind(&l->v[i], &v), (unsigned long long)l->v[i].addr);
		puts("");
	}
	apfs_wvol_close(&v);
	commit = true;
	l->coalesce = sorted;
	int status = apfs_w_io_write(&dev, BS, l);
	if (fail_flush) {
		uint64_t durable = w->durable;
		assert(status == EIO && t.flush == fail_flush);
		/* No publication before a successful first flush. A failed last
		 * flush may expose the complete new root but never acknowledges it. */
		assert(visible == durable + (fail_flush == 2));
		assert(t.blocks == l->n + t.file - (fail_flush == 1 ? 2u : 0u));
		apfs_w_io_done(w, l, status);
		assert(w->durable == durable);
		commit = false;
		return;
	}
	OK(status);
	for (unsigned k = 0; k < l->n; ++k) {
		OK(read_at(NULL, l->v[k].addr * BS, data, BS));
		assert(!memcmp(data, l->v[k].data, BS));
	}
	assert(t.flush == 2 && t.blocks == l->n + t.file);
	apfs_w_io_done(w, l, 0);
	commit = false;
	if (trace) printf("  metadata=%u file=%u KiB=%u flush=%u cuts=%u\n", t.metadata, t.file, t.blocks * 4, t.flush, t.cuts);
}

static void
workload(const char *path, unsigned batch)
{
	printf("coalesce=%d\n", sorted);
	FILE *f = tmpfile();
	assert(f);
	fd = fileno(f);
	dev = (struct apfs_dev){.read = read_at, .read_data = read_at, .write = write_at, .flush = flush, .size = CAPACITY};
	t = (struct tally){0};
	seed(path);
	struct apfs_w w;
	OK(apfs_w_open(&w, &dev));
	visible = w.durable;
	assert(visible == 1);
	apfs_w_set_deferred(&w, true);
	cutting = true;
	if (fail_flush) {
		transaction(&w, 0, batch, BS, true, false);
		check_cut();
		cutting = false;
		apfs_w_close(&w);
		fclose(f);
		return;
	}
	if (batch > 1) {
		for (unsigned i = 0; i < 2; ++i) {
			transaction(&w, 0, batch, BS, true, true);
			assert(t.cuts == t.blocks && t.file == batch);
		}
		cutting = false;
		apfs_w_close(&w);
		fclose(f);
		return;
	}
	transaction(&w, 0, 1, BS, true, true);
	assert(t.cuts == 18 && t.blocks == 18 && t.metadata == (sorted ? 8u : 12u));
	transaction(&w, 0, 1, BS, true, true);
	assert(t.cuts == 18 && t.blocks == 18 && t.metadata == (sorted ? 8u : 12u));
	cutting = false;
	transaction(&w, 0, 1, BS, false, true);
	assert(t.blocks == 17 && t.metadata == (sorted ? 7u : 12u));
	transaction(&w, 0, 1, 1, false, true);
	assert(t.blocks == 17 && t.metadata == (sorted ? 7u : 12u));
	transaction(&w, 0, 8, BS, true, false);
	for (unsigned group = 1; group <= 8; group *= 8) {
		struct tally total = {0};
		for (unsigned i = 0; i < 8; i += group) {
			transaction(&w, i, group, BS, false, false);
			total.file += t.file;
			total.metadata += t.metadata;
			total.blocks += t.blocks;
			total.flush += t.flush;
		}
		printf("8 files, group=%u: writes=%u KiB=%u flush=%u\n",
		    group, total.file + total.metadata, total.blocks * 4, total.flush);
		assert(total.file == 8 && total.flush == 16 / group);
	}
	/* One update per second for ten seconds, with no explicit sync.
	 * Use real file writes for each timer interval, not a byte estimate. */
	const unsigned windows[] = {1, 5, 10};
	for (unsigned j = 0; j < 3; ++j) {
		repeats = windows[j];
		struct tally total = {0};
		for (unsigned elapsed = 0; elapsed < 10; elapsed += repeats) {
			transaction(&w, 0, 1, BS, false, false);
			total.file += t.file;
			total.metadata += t.metadata;
			total.blocks += t.blocks;
			total.flush += t.flush;
		}
		printf("timer=%us 10 updates: writes=%u KiB=%u flush=%u\n",
		    repeats, total.file + total.metadata, total.blocks * 4, total.flush);
		assert(total.file == 10 && total.flush == 20 / repeats);
	}
	repeats = 1;
	/* Trees large enough to have separate leaves. */
	transaction(&w, 0, 1024, BS, true, false);
	transaction(&w, 501, 1, BS, false, true);
	apfs_w_close(&w);
	fclose(f);
}

int
main(int argc, char **argv)
{
	assert(argc == 2);
	workload(argv[1], 1);
	workload(argv[1], 8);
	for (fail_flush = 1; fail_flush <= 2; ++fail_flush) workload(argv[1], 8);
	fail_flush = 0;
	sorted = true;
	workload(argv[1], 1);
	workload(argv[1], 8);
	for (fail_flush = 1; fail_flush <= 2; ++fail_flush) workload(argv[1], 8);
	fail_flush = 0;
	return 0;
}
