/* SPDX-License-Identifier: MIT
 * Page ownership by creation class. Keep a file in one class across renames,
 * links and unlink-while-open. No names, allocation or printing in pageout.
 * The caller supplies os_atomic_* and the usual types/string routines.
 */
#ifndef HAKIOS_RAMFS_LEDGER_H
#define HAKIOS_RAMFS_LEDGER_H

enum ramfs_class {
	RF_OTHER, RF_TMP, RF_LOG, RF_CACHE, RF_SHADER, RF_APP, RF_DB, RF_WAL, RF_CLASSES
};
static const char *const ramfs_labels[] = { "other", "tmp", "log", "cache", "shader", "container", "db", "wal" };

static inline bool
rf_suffix(const char *p, size_t n, const char *s, size_t len)
{
	return n >= len && memcmp(p + n - len, s, len) == 0;
}

static inline unsigned
rf_class(unsigned parent, const char *p, size_t n, bool dir)
{
#define SAME(s) (n == sizeof(s)-1 && memcmp(p, s, sizeof(s)-1) == 0)
#define ENDS(s) rf_suffix(p, n, s, sizeof(s)-1)
	if (dir) {
		if (SAME("tmp") || SAME("TemporaryItems")) return RF_TMP;
		if (SAME("Caches") || SAME("cache")) return RF_CACHE;
		if (SAME("Logs") || SAME("logs")) return RF_LOG;
		if (SAME("Containers")) return RF_APP;
		if (SAME("arcturus-engine-cache") ||
		    (n > 22 && !memcmp(p, "arcturus-engine-cache-", 22))) return RF_SHADER;
	} else {
		if (ENDS("-wal") || ENDS("-shm") || ENDS("-journal")) return RF_WAL;
		if (ENDS(".sqlite") || ENDS(".sqlite3") || ENDS(".db") || ENDS(".sql")) return RF_DB;
		if (ENDS(".log") || ENDS(".ips")) return RF_LOG;
	}
	return parent;
#undef SAME
#undef ENDS
}

enum rf_op { RF_DIRECT, RF_MAPPED, RF_CLONED, RF_RELEASED, RF_OPS };
struct rf_bucket {
	_Atomic uint64_t events[RF_OPS];
	_Atomic uint64_t live, peak;
};
/* Only new pages of direct writes have a known writer. PIDs above the bound
 * go to a reported overflow count. This measures allocations, not
 * writes to resident pages. A PID may be reused during a long session. */
#define RF_PID_LIMIT 2048
struct rf_ledger {
	struct rf_bucket classes[RF_CLASSES];
	_Atomic uint64_t writes[RF_PID_LIMIT];
	_Atomic uint64_t overflow;
};

static inline void
rf_charge(struct rf_ledger *l, unsigned group, enum rf_op op, int pid)
{
	struct rf_bucket *b = &l->classes[group];
	os_atomic_inc(&b->events[op], relaxed);
	if (op == RF_RELEASED) {
		os_atomic_dec(&b->live, relaxed);
		return;
	}
	uint64_t now = os_atomic_inc(&b->live, relaxed);
	uint64_t old;
	while ((old = os_atomic_load(&b->peak, relaxed)) < now &&
	    !os_atomic_cmpxchg(&b->peak, old, now, relaxed)) {}
	if (op == RF_DIRECT) {
		if ((unsigned)pid < RF_PID_LIMIT) os_atomic_inc(&l->writes[pid], relaxed);
		else os_atomic_inc(&l->overflow, relaxed);
	}
}
#endif
