/*
 * Diagnostic RAM image only. Run from rc.jobs, after launchd has imported its
 * cache. Do not make the lookup until we have actually seen the same daemon
 * for a minute: on-demand launch would spoil a test of its RunAtLoad entry.
 * A Mach send right is NOT a reply from CoreTelephony. Never send a message.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int
wanted(const char *line)
{
	int selected = 0, ram = 0;
	for (const char *p = line; *p;) {
		p += strspn(p, " \t");
		size_t n = strcspn(p, " \t");
		if (n >= 9 && !strncmp(p, "cc_probe=", 9)) {
			if (selected || n != 10 || p[9] != '1') return 0;
			selected = 1;
		} else if (n >= 3 && !strncmp(p, "rd=", 3)) {
			if (ram || n != 6 || strncmp(p, "rd=md0", 6)) return 0;
			ram = 1;
		} else if (!strncmp(p, "root_apfs=", 10) || !strncmp(p, "var_apfs=", 9) || !strncmp(p, "var_store=", 10)) {
			return 0;
		}
		p += n;
	}
	return selected && ram;
}

/* bindfs may report the covered path or the backing vnode of the RAM image. */
static int
cc_path(const char *path)
{
	return !strcmp(path, "/System/Library/Frameworks/CoreTelephony.framework/Support/CommCenter") ||
	    !strcmp(path, "/hakios/share/cc27/Support/CommCenter");
}

struct watch {
	int pid;
	unsigned first;
};
enum observed { WAITING, FIRST, STABLE, LOST, REPLACED, MISSING, AMBIGUOUS };

static enum observed
observe(struct watch *w, int pid, unsigned seconds)
{
	if (pid < 0) return AMBIGUOUS;
	if (w->pid && !pid) return LOST;
	if (!pid) return seconds >= 120 ? MISSING : WAITING;
	if (!w->pid) {
		w->pid = pid;
		w->first = seconds;
		return FIRST;
	}
	if (w->pid != pid) return REPLACED;
	return seconds - w->first >= 60 ? STABLE : WAITING;
}

#ifdef CC_WATCH_TEST
#include <assert.h>
int main(void)
{
	struct watch w = {0};
	assert(cc_path("/System/Library/Frameworks/CoreTelephony.framework/Support/CommCenter"));
	assert(cc_path("/hakios/share/cc27/Support/CommCenter"));
	assert(!cc_path("/hakios/share/cc27/Support/CommCenterRootHelper") && !cc_path("/tmp/CommCenter"));
	assert(wanted("rd=md0 cc_probe=1"));
	assert(wanted(" debug=1 cc_probe=1\trd=md0  "));
	const char *off[] = {"", "cc_probe=1", "rd=md0", "rd=md0 xcc_probe=1", "rd=md0 cc_probe=11",
	    "rd=md0 cc_probe=1 cc_probe=1", "rd=md0 cc_probe=1 root_apfs=x", "rd=md0 cc_probe=1 var_store=0",
	    "rd=md0 cc_probe=1 var_apfs=x", "rd=md0 cc_probe=1 rd=x"};
	for (unsigned i = 0; i < sizeof(off) / sizeof(off[0]); i++) assert(!wanted(off[i]));
	assert(observe(&w, 0, 0) == WAITING && observe(&w, 0, 120) == MISSING);
	assert(observe(&w, 21, 7) == FIRST);
	assert(observe(&w, 21, 66) == WAITING);
	assert(observe(&w, 0, 67) == LOST && observe(&w, 22, 67) == REPLACED);
	assert(observe(&w, -1, 67) == AMBIGUOUS);
	assert(observe(&w, 21, 67) == STABLE);
	puts("cc_watch: 12 boot lines, 4 paths and 8 observations OK");
}
#else
#include <mach/mach.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

extern int proc_listallpids(void *, int);
extern int proc_name(int, void *, uint32_t);
extern int proc_pidpath(int, void *, uint32_t);
extern kern_return_t bootstrap_look_up(mach_port_t, const char *, mach_port_t *);

static int
find_cc(void)
{
	static int pids[2048];
	int count = proc_listallpids(pids, sizeof(pids)), found = 0;
	if (count <= 0 || count >= (int)(sizeof(pids) / sizeof(pids[0]))) return -1;
	for (int i = 0; i < count; i++) {
		char name[64] = {0}, path[4096];
		if (proc_name(pids[i], name, sizeof(name)) <= 0 || strcmp(name, "CommCenter")) continue;
		int length = proc_pidpath(pids[i], path, sizeof(path));
		if (found || length <= 0 || length >= (int)sizeof(path)) return -1;
		path[length] = 0;
		if (!cc_path(path)) return -1;
		found = pids[i];
	}
	return found;
}

static int
lookup(void)
{
	mach_port_t bp = MACH_PORT_NULL, port = MACH_PORT_NULL;
	kern_return_t result = task_get_bootstrap_port(mach_task_self(), &bp);
	if (result == KERN_SUCCESS && MACH_PORT_VALID(bp)) {
		result = bootstrap_look_up(bp, "com.apple.commcenter.coretelephony.xpc", &port);
		mach_port_deallocate(mach_task_self(), bp);
	}
	int ok = result == KERN_SUCCESS && MACH_PORT_VALID(port);
	if (MACH_PORT_VALID(port)) mach_port_deallocate(mach_task_self(), port);
	printf("cc-watch: lookup=%d kr=%d no RPC sent\n", ok, result);
	return ok;
}

int main(void)
{
	char line[2048] = {0};
	size_t n = sizeof(line) - 1;
	if (sysctlbyname("kern.bootargs", line, &n, NULL, 0) || n >= sizeof(line) || !wanted(line)) return 0;
	struct watch w = {0};
	const char *const names[] = {"waiting", "first", "stable", "lost", "replaced", "missing", "ambiguous"};
	setvbuf(stdout, NULL, _IONBF, 0);
	puts("cc-watch: watching");
	uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC);
	for (;;) {
		int pid = find_cc();
		unsigned seconds = (unsigned)((clock_gettime_nsec_np(CLOCK_MONOTONIC) - start) / 1000000000ULL);
		enum observed state = observe(&w, pid, seconds);
		if (state != WAITING) {
			printf("cc-watch: %s elapsed=%u pid=%d\n", names[state], seconds, pid);
		}
		if (state == STABLE) {
			if (!lookup()) return 1;
			if (find_cc() != w.pid) {
				puts("cc-watch: lost during lookup");
				return 1;
			}
			return 0;
		}
		if (state != WAITING && state != FIRST) return 1;
		sleep(2);
	}
}
#endif
