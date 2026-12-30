#!/bin/bash
# Host test of apfs_rw_sync_all() (fs/apfs/apfs_rw.c), the function cut out unchanged: what the end of a run commits while
# the system goes on and changes every volume again the moment its commit is out. One commit a volume, a broken one left
# alone, a clean one too, one whose commit fails no reason to leave the others.   apfs_sync_test.sh [apfs_rw.c]
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=${1:-$HERE/../fs/apfs/apfs_rw.c}
WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT
{
cat <<'C'
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
struct apfs_rwmount {
	struct apfs_rwmount *rm_next;
	bool rm_dirty, rm_broken;
	int commits, fails;
	struct { unsigned long long xid; } rm_w;
	unsigned long long rm_commits, rm_commit_us, rm_commit_us_max, rm_fsyncs, rm_ops, rm_n_dwrite, rm_t_dwrite, rm_n_flush, rm_t_flush,
	    rm_n_strategy;
};
static struct apfs_rwmount *apfs_rw_mounts;
static int apfs_rw_list_lock, held, commits;
#define lck_mtx_lock(l)   ((void)(l), held++)
#define lck_mtx_unlock(l) ((void)(l), held--)
static int
rw_commit(struct apfs_rwmount *rm, bool push)
{
	if (held != 0 || !push) { puts("FAIL: a commit under the list's lock, or without the files' pages"); exit(1); }
	if (++commits > 100) { puts("FAIL: it goes on committing while the system changes the volume"); exit(1); }
	rm->commits++;
	return rm->fails;               /* (rm_dirty stays true: iOS changed something meanwhile) */
}
__attribute__((unused)) static void rw_push_say(struct apfs_rwmount *rm) { (void)rm; }
C
sed -n '/^#define APFS_RW_SYNC_MOUNTS/p' "$SRC"
sed -n '/^void$/{N;/\napfs_rw_sync_all(void)$/!d;:a;N;/\n}$/!ba;p}' "$SRC"
cat <<'C'
int
main(void)
{
	static struct apfs_rwmount m[12];
	int failed = 0;
	apfs_rw_sync_all();
	failed += commits != 0;
	for (int i = 0; i < 4; i++) { m[i].rm_next = i < 3 ? &m[i + 1] : NULL; m[i].rm_dirty = i != 1; }
	m[2].rm_broken = true;
	m[0].fails = 5;
	apfs_rw_mounts = &m[0];
	apfs_rw_sync_all();
	for (int i = 0; i < 4; i++) {
		int want = i == 0 || i == 3;
		if (m[i].commits != want) { printf("FAIL: volume %d: %d commits, not %d\n", i, m[i].commits, want); failed++; }
	}
	commits = 0;
	for (int i = 0; i < 12; i++) { m[i] = (struct apfs_rwmount){ .rm_next = i < 11 ? &m[i + 1] : NULL, .rm_dirty = true }; }
	apfs_rw_sync_all();
	for (int i = 0; i < 12; i++) if (m[i].commits > 1) { printf("FAIL: volume %d twice\n", i); failed++; }
	if (commits < 8 || held != 0) { printf("FAIL: %d commits of 12 volumes, held %d\n", commits, held); failed++; }
	printf("apfs_sync_test: %s\n", failed ? "FAILED" : "ok");
	return failed != 0;
}
C
} > "$WORK/t.c"
${CC:-gcc} -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined "$WORK/t.c" -o "$WORK/t"
"$WORK/t"
