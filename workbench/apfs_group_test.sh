#!/bin/bash
# Run the actual fsync gate, including the election and completion paths.
set -euo pipefail
cd "$(dirname "$0")/.."
src=${1:-fs/apfs/apfs_rw.c}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
{
cat <<'C'
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <time.h>
#define PRIBIO 0
#define IO_SYNC 1
#define os_atomic_inc(p,o) os_atomic_add(p,1,o)
#define os_atomic_load(p,o) __atomic_load_n(p,__ATOMIC_RELAXED)
#define os_atomic_add(p,n,o) __atomic_fetch_add(p,n,__ATOMIC_RELAXED)
#define lck_mtx_lock pthread_mutex_lock
#define lck_mtx_unlock pthread_mutex_unlock
typedef int vnode_t;
#define vnode_isreg(v) (v)
static int cluster_push(int v, int flags) { assert(v && flags); return 5; }
static int cluster_push_err(int v, int flags, void *a, void *b, int *e)
{
	assert(!a && !b && flags);
	*e = v == 2 ? EIO : 0;
	return 7;
}
C
echo '#define NSEC_PER_MSEC 1000000u'
sed -n '/^#define APFS_RW_COMMIT_AGE_MS/p; /^rw_age_limit(/,/^}/p; /^rw_time_left(/,/^}/p' "$src" |
	sed '/^rw_age_limit(/i static uint32_t
	     /^rw_time_left(/i static uint64_t'
sed -n '/^struct rw_group {/,/^};/p; /^struct rw_walk {/,/^};/p' "$src"
cat <<'C'
struct apfs_rwmount {
	struct rw_group rm_group;
	pthread_mutex_t rm_wake;
	uint64_t rm_fsyncs;
	bool rm_explicit_flush, rm_sample, rm_push_log;
	uint64_t rm_down_bytes, rm_down_writes, rm_pageout_busy;
	struct rw_walk rm_walk;
	int rm_mp, rm_lock, rm_v;
	bool rm_broken;
	uint64_t rm_meta_bytes, rm_file_bytes, rm_file_writes;
	uint64_t rm_t_dwrite, rm_n_dwrite, rm_t_strategy, rm_n_strategy;
	int rm_devvp;
};
static struct apfs_rwmount m = { .rm_wake = PTHREAD_MUTEX_INITIALIZER };
static pthread_cond_t event = PTHREAD_COND_INITIALIZER;
static unsigned io, release, returned, fail_at, timers;
static bool controlled;
static uint64_t now;
static uint64_t mach_absolute_time(void)
{
	if (controlled) return now;
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}
static uint64_t rw_us(uint64_t start) { return mach_absolute_time() - start; }
static void wakeup(void *channel)
{
	assert(channel == &m.rm_group);
	pthread_cond_broadcast(&event);
}
static int msleep(void *channel, pthread_mutex_t *mu, int flags, const char *name, struct timespec *ts)
{
	assert(mu == &m.rm_wake && !flags && name);
	pthread_cond_broadcast(&event);
	if (!ts) {
		assert(channel == &m.rm_group);
		return pthread_cond_wait(&event, mu);
	}
	assert(channel == &m.rm_group.first && !ts->tv_sec && ts->tv_nsec > 0 && ts->tv_nsec <= 2000000);
	++timers;
	if (controlled) {
		assert(!io);
		while (m.rm_group.entered < 8) pthread_cond_wait(&event, mu);
		now += ts->tv_nsec / 1000;
	} else {
		pthread_mutex_unlock(mu);
		nanosleep(ts, NULL);
		pthread_mutex_lock(mu);
	}
	return EWOULDBLOCK;
}
static int rw_commit(struct apfs_rwmount *rm, bool push)
{
	assert(!push && rm == &m);
	pthread_mutex_lock(&m.rm_wake);
	unsigned seq = ++io;
	if (controlled) {
		assert(m.rm_group.sealed == 8 * seq);
		pthread_cond_broadcast(&event);
		while (release < seq) pthread_cond_wait(&event, &m.rm_wake);
	}
	pthread_mutex_unlock(&m.rm_wake);
	return seq == fail_at ? EIO : 0;
}
C
sed -n '/^rw_sync_ticket(/,/^}/p; /^rw_sync_pages(/,/^}/p' "$src" |
	sed '/^rw_sync_.*(/i static int'
cat <<'C'
enum { F_FULLFSYNC = 51, F_BARRIERFSYNC = 85 };
static int sync_ioctl(int cmd, int vp)
{
	struct { int a_vp; } args = { vp }, *ap = &args;
	struct apfs_rwmount *rm = &m;
	int error;
	switch (cmd) {
C
sed -n '/^	case F_FULLFSYNC:/,/return rw_sync_ticket(rm);/p' "$src"
cat <<'C'
	default: return EINVAL;
	}
}
static int flush_error;
static unsigned flushes;
static int rw_dev_flush(void *ctx) { assert(ctx == &m); ++flushes; return flush_error; }
C
sed -n '/^rw_clean_sync(/,/^}/p' "$src" | sed '/^rw_clean_sync(/i static int'
grep -q 'error = rw_clean_sync(rm, error);' "$src"
cat <<'C'
#define B_READ 1
#define NODE(v) (&nodes[(v)])
#define buf_vnode(bp) (target)
#define buf_flags(bp) ((bp)->flags)
#define buf_count(bp) ((bp)->len)
#define __DECONST(t, p) ((t)(p))
static int target = 1;
static struct apfs_rwnode { struct apfs_rwmount *n_mount; uint64_t n_down_bytes, n_id; }
	nodes[4] = { [1] = { .n_mount = &m }, [2] = { .n_mount = &m } };
struct buffer { unsigned flags, len; };
struct vnop_strategy_args { struct buffer *a_bp; };
static int buf_strategy(int dev, struct vnop_strategy_args *ap)
{
	assert(dev == 0);
	ap->a_bp = NULL;
	return 0;
}
static int rw_dev_io(void *ctx, bool write, uint64_t off, void *data, size_t n)
{
	assert(ctx == &m && write && !off && data && n);
	return 0;
}
C
sed -n '/^apfs_rw_strategy(/,/^}/p; /^rw_dev_write(/,/^}/p' "$src" |
	sed '/^apfs_rw_strategy(\|^rw_dev_write(/i static int'
cat <<'C'
/* Run both passes through the real vnode callback and strategy. During
 * the push of clean file 1, file 2 submits a write. The mount counter
 * moves but the only second push must be for file 2. */
enum { UBC_PUSHDIRTY = 1, UBC_SYNC = 2, VNODE_RETURNED = 3 };
static unsigned probes[4], notes;
static bool redirty;
static int pid;
static int proc_selfpid(void) { return pid; }
static int size = 16384;
static int ubc_getsize(int vp) { return vp == 3 ? 0 : size; }
#define absolutetime_to_nanoseconds(t,p) (*(p) = (t) * 1000)
C
sed -n '/^rw_tick_us(/,/^}/p; /^rw_walk_say(/,/^}/p' "$src" |
	sed '/^rw_tick_us(/i static uint64_t
	     /^rw_walk_say(/i static void'
cat <<'C'
static void rw_push_note(struct apfs_rwmount *rm, int vp, uint64_t first, uint64_t again)
{
	assert(rm == &m && vp == 2 && first == 16384 && again == (redirty ? 4096 : 0));
	notes++;
}
static int ubc_msync(int vp, int start, int end, void *resid, int flags)
{
	assert(vp && vp < 3 && !start && end == 16384 && !resid && flags == (UBC_PUSHDIRTY | UBC_SYNC));
	now += 3;
	unsigned n = ++probes[vp];
	if (vp == 1 || n == 1 || redirty) {
		struct buffer b = {0, vp == 1 ? 8192 : n == 1 ? 16384 : 4096};
		struct vnop_strategy_args ap = {&b};
		target = 2;
		assert(!apfs_rw_strategy(&ap));
	}
	return vp == 1 && redirty ? EAGAIN : 0;
}
static int vnode_iterate(int mp, int flags, int (*cb)(int, void *), void *arg)
{
	assert(!mp && !flags);
	probes[1] = probes[2] = 0;
	for (int vp = 0; vp < 4; vp++) {
		now++;
		assert(cb(vp, arg) == VNODE_RETURNED);
	}
	return 0;
}
C
sed -n '/^rw_push_cb(/,/^}/p; /^rw_push_all(/,/^}/p' "$src" |
	sed '/^rw_push_cb(/i static int
	     /^rw_push_all(/i static void'
cat <<'C'
static void check_walk(void)
{
	controlled = true;
	m.rm_sample = false;
	rw_push_all(&m);
	assert(!m.rm_walk.scans && !m.rm_down_writes && !notes);
	assert(probes[1] == 1 && probes[2] == 1);
	m.rm_push_log = true;
	pid = 1;
	rw_push_all(&m);
	struct rw_walk *w = &m.rm_walk;
	assert(w->scans == 1 && w->visits == 4 && w->files == 2 && w->active == 1);
	assert(probes[1] == 1 && probes[2] == 2 && notes == 1);
	assert(!w->errors && w->pid1 == 1 && w->pid1_bytes == 16384);
	assert(w->ticks == 13 && w->sync_ticks == 9 && w->quiet_ticks == 3);
	assert(!w->again && w->first == 16384 && m.rm_down_writes == 2 && m.rm_down_bytes == 24576);
	assert(!nodes[1].n_down_bytes && nodes[2].n_down_bytes == 24576);
	redirty = true;
	pid = 0;
	rw_push_all(&m);
	assert(w->scans == 2 && w->active == 2 && w->errors == 1 && notes == 2);
	assert(w->first == 32768 && w->again == 4096 && w->pid1 == 1 && w->pid1_bytes == 16384);
	assert(!nodes[1].n_down_bytes && nodes[2].n_down_bytes == 53248);
	for (unsigned i = 2; i < 16; ++i) rw_push_all(&m);
	assert(w->scans == 16);
	controlled = false;
}
/* Exercise the real VM-pressure branch independently of the fsync gate.
 * Only the owner of the UPL can abort it. A failed try-lock must never
 * fall through to the cluster layer or count as a device write. */
enum { UPL_NOCOMMIT = 1, UPL_ABORT_FREE_ON_EMPTY = 2, LCK_RW_TYPE_EXCLUSIVE = 3 };
typedef unsigned upl_size_t;
struct vnop_pageout_args {
	vnode_t a_vp;
	void *a_pl;
	int a_flags, a_pl_offset, a_f_offset, a_size;
};
static unsigned aborts, blocks, submitted;
static bool privileged, blocked;
static int map_error;
#define MIN(a,b) ((a)<(b)?(a):(b))
#define hakios_vm_privileged() privileged
#define lck_rw_try_lock(lock,type) (!blocked)
#define rw_hold_begin(m,s) ((void)0)
#define rw_begin(m) ((void)0)
#define rw_unlock(m) ((void)0)
#define rw_changed(m,e,s) (e)
#define map_put(m,n,b,p,len) (blocks += (len))
static int apfs_fs_map(int *v, uint64_t id, uint64_t first, uint64_t want, bool alloc, uint64_t *p, uint64_t *run)
{
	assert(v == &m.rm_v && !id && !first && alloc && want);
	*p = 123;
	*run = want;
	return map_error;
}
static void ubc_upl_abort_range(void *pl, int off, unsigned n, int flags)
{
	assert(pl == &m && !off && n == 16384 && flags == UPL_ABORT_FREE_ON_EMPTY);
	aborts++;
}
static int cluster_pageout(int vp, void *pl, int off, int pos, int n, off_t eof, int flags)
{
	assert(vp == 1 && pl == &m && !off && !pos && n == 16384 && eof == size && !flags);
	submitted++;
	return 0;
}
C
sed -n '/^apfs_rw_pageout(/,/^}/p' "$src" | sed '/^apfs_rw_pageout(/i static int'
cat <<'C'
static void check_pageout(void)
{
	struct vnop_pageout_args ap = {1, &m, 0, 0, 0, 16384};
	assert(m.rm_push_log);
	privileged = blocked = true;
	assert(apfs_rw_pageout(&ap) == EAGAIN && aborts == 1 && !submitted && !blocks);
	ap.a_flags = UPL_NOCOMMIT;
	assert(apfs_rw_pageout(&ap) == EAGAIN && aborts == 1 && !submitted && m.rm_pageout_busy == 2);
	ap.a_flags = 0;
	blocked = false;
	map_error = ENOSPC;
	assert(apfs_rw_pageout(&ap) == ENOSPC && aborts == 2 && !blocks && !submitted);
	map_error = 0;
	assert(!apfs_rw_pageout(&ap) && blocks == 4 && submitted == 1);
	size = 4097;
	assert(!apfs_rw_pageout(&ap) && blocks == 6 && submitted == 2);
	privileged = false;
	blocked = true;
	assert(!apfs_rw_pageout(&ap) && blocks == 6 && submitted == 3 && m.rm_pageout_busy == 2);
}
static void *caller(void *arg)
{
	unsigned n = (unsigned)(uintptr_t)arg;
	int e = rw_sync_ticket(&m);
	pthread_mutex_lock(&m.rm_wake);
	assert(release >= n / 8 + 1);
	assert(e == ((n / 8 + 1 == fail_at) ? EIO : 0));
	++returned;
	pthread_mutex_unlock(&m.rm_wake);
	return NULL;
}
static void waves(unsigned fail)
{
	pthread_t th[16];
	m.rm_group = (struct rw_group){.window_us = 1000};
	now = 100;
	fail_at = fail;
	timers = returned = release = io = 0;
	controlled = true;
	for (unsigned i = 0; i < 16; ++i) {
		if (i == 8) {
			pthread_mutex_lock(&m.rm_wake);
			while (!io) pthread_cond_wait(&event, &m.rm_wake);
			assert(!m.rm_group.done);
			pthread_mutex_unlock(&m.rm_wake);
		}
		assert(!pthread_create(&th[i], NULL, caller, (void *)(uintptr_t)i));
	}
	pthread_mutex_lock(&m.rm_wake);
	while (m.rm_group.entered < 16) pthread_cond_wait(&event, &m.rm_wake);
	assert(!returned && io == 1);
	now += 10000;
	release = 1;
	pthread_cond_broadcast(&event);
	while (io < 2) pthread_cond_wait(&event, &m.rm_wake);
	assert(m.rm_group.done == 8 && timers == 1);
	release = 2;
	pthread_cond_broadcast(&event);
	pthread_mutex_unlock(&m.rm_wake);
	for (unsigned i = 0; i < 16; ++i) assert(!pthread_join(th[i], NULL));
	assert(io == 2 && returned == 16 && m.rm_group.done == (fail ? 8 : 16));
	if (fail) assert(rw_sync_ticket(&m) == EIO && io == 2);
}
int main(void)
{
	alarm(15);
	struct buffer b = {0, 4096};
	struct vnop_strategy_args ap = {&b};
	assert(!apfs_rw_strategy(&ap) && !m.rm_file_writes);
	m.rm_sample = true;
	ap.a_bp = &b;
	assert(!apfs_rw_strategy(&ap) && m.rm_file_writes == 1 && m.rm_file_bytes == 4096);
	b.flags = B_READ;
	ap.a_bp = &b;
	assert(!apfs_rw_strategy(&ap) && m.rm_n_strategy == 3 && m.rm_file_writes == 1 && m.rm_file_bytes == 4096);
	assert(!rw_dev_write(&m, 0, &m, 8192) && m.rm_n_dwrite == 1 && m.rm_meta_bytes == 8192);
	assert(!rw_clean_sync(&m, 0) && flushes == 0);
	m.rm_explicit_flush = true;
	assert(!rw_clean_sync(&m, 0) && flushes == 1);
	assert(rw_clean_sync(&m, EIO) == EIO && flushes == 1);
	flush_error = EIO;
	assert(rw_clean_sync(&m, 0) == EIO && flushes == 2);
	assert(rw_sync_pages(&m, 2) == EIO);
	m.rm_explicit_flush = false;
	assert(rw_age_limit(0) == 1000 && rw_age_limit(-1) == 1000 && rw_age_limit(999) == 1000);
	assert(rw_age_limit(5000) == 5000 && rw_age_limit(10000) == 10000 && rw_age_limit(10001) == 1000);
	for (unsigned i = 1000; i <= 10000; i += 1000) {
		uint64_t limit = (uint64_t)i * 1000000;
		assert(rw_time_left(i, 0, false) == limit && !rw_time_left(i, 0, true));
		assert(rw_time_left(i, limit - 1, false) == 1);
		assert(!rw_time_left(i, limit, false) && !rw_time_left(i, limit + 1, false));
	}
	assert(rw_sync_ticket(&m) == 0 && !timers && io == 1);
	assert(!rw_sync_pages(&m, 1));
	m.rm_group.window_us = 1000;
	assert(!rw_sync_pages(&m, 1) && rw_sync_pages(&m, 2) == EIO);
	for (int i = 0; i < 32; ++i) assert(!rw_sync_ticket(&m));
	printf("single: mean collection %llu us, requested 1000 us\n",
	    (unsigned long long)m.rm_group.held_us / 32);
	assert(timers == 32 && io == 33);
	m.rm_group.window_us = 0;
	assert(!sync_ioctl(F_FULLFSYNC, 1) && io == 34);
	fail_at = 35;
	assert(sync_ioctl(F_BARRIERFSYNC, 1) == EIO && io == 35);
	m.rm_group.window_us = 1000;
	assert(sync_ioctl(F_BARRIERFSYNC, 2) == EIO && io == 35);
	check_walk();
	check_pageout();
	waves(0);
	waves(2);
	puts("apfs_group_test: ok");
	return 0;
}
C
} > "$tmp/main.c"
"${CC:-cc}" -std=gnu11 -O1 -Wall -Wextra -Werror -pthread "$tmp/main.c" -o "$tmp/test"
"$tmp/test" | tee "$tmp/log"
# The Data trial checker treats a nonzero decimal followed by " errors" as a fault.
test "$(grep -c '^apfs-rw: walk ' "$tmp/log")" = 2
grep -q 'pid1=1 pid1_KiB=16 0 errors busy=0$' "$tmp/log"
grep -q 'pid1=1 pid1_KiB=16 15 errors busy=0$' "$tmp/log"
