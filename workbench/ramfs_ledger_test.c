/* SPDX-License-Identifier: MIT */
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdatomic.h>
#include <stdio.h>
#include <assert.h>
static inline uint64_t inc(_Atomic uint64_t *p) { return atomic_fetch_add(p, 1) + 1; }
#define os_atomic_inc(p, o) inc(p)
#define os_atomic_dec(p, o) atomic_fetch_sub(p, 1)
#define os_atomic_load(p, o) atomic_load(p)
#define os_atomic_cmpxchg(p, old, next, o) atomic_compare_exchange_strong(p, &(old), next)
#include "../fs/ramfs/ramfs_ledger.h"

static struct rf_ledger ledger;

int main(void)
{
	assert(sizeof(ramfs_labels)/sizeof(ramfs_labels[0]) == RF_CLASSES);
	unsigned app = rf_class(RF_OTHER, "Containers", 10, true);
	unsigned cache = rf_class(app, "Caches/other", 6, true);
	assert(app == RF_APP && cache == RF_CACHE);
	assert(rf_class(cache, "arcturus-engine-cache-501", 25, true) == RF_SHADER);
	assert(rf_class(cache, "sub", 3, true) == RF_CACHE);
	assert(rf_class(cache, "tmp", 3, true) == RF_TMP);
	assert(rf_class(cache, "f.log", 5, false) == RF_LOG);
	assert(rf_class(cache, "f.sql", 5, false) == RF_DB);
	assert(rf_class(cache, "f.sql-wal", 9, false) == RF_WAL);
	assert(rf_class(cache, "f.sql-wal", 9, true) == RF_CACHE);
	assert(rf_class(cache, "", 0, false) == RF_CACHE);
	rf_charge(&ledger, cache, RF_DIRECT, 44);
	rf_charge(&ledger, cache, RF_MAPPED, 44);
	rf_charge(&ledger, cache, RF_CLONED, 44);
	rf_charge(&ledger, cache, RF_RELEASED, 44);
	rf_charge(&ledger, app, RF_DIRECT, RF_PID_LIMIT);
	struct rf_bucket *b = &ledger.classes[cache];
	assert(b->live == 2 && b->peak == 3 && ledger.writes[44] == 1);
	for (unsigned i = 0; i < RF_OPS; i++) assert(b->events[i] == 1);
	assert(ledger.classes[app].live == 1 && ledger.overflow == 1);
	rf_charge(&ledger, cache, RF_RELEASED, -1);
	rf_charge(&ledger, cache, RF_RELEASED, -1);
	assert(!b->live && b->peak == 3 && ledger.overflow == 1);
	puts("ramfs usage: classes, pageout, direct, clone, release and overflow passed");
	return 0;
}
