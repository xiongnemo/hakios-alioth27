/*
 * Diagnostic RAM image only. The init child checks the inventory before
 * any overlay. rc.jobs observes the process after cache import. Do not make the lookup until we have actually seen the same daemon
 * for a minute: on-demand launch would spoil a test of its RunAtLoad entry.
 * A Mach send right is NOT a reply from CoreTelephony. Never send a message.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef CC_WATCH_TEST
#include <sys/stat.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#endif
#include "../../../init/cc_trial.h"

/* Only the checked QMUX snapshot has these four fields. An empty
 * dictionary, a plain device-tree node or a SET reply proves nothing. */
static int
empty_snapshot(int services, unsigned valid, int64_t mode, int64_t revision, int64_t slots, int64_t present)
{
	return services == 1 && valid == 15 && mode == 1 && revision == 1 &&
	    (slots == 1 || slots == 2) && present == 0;
}

/* One look at the registry. 1: the snapshot is there and is the one we want.
 * 0: nothing matches yet, look again. -1: an answer that waiting cannot make right.
 * While no service matches, XNU answers success and gives no iterator at all
 * (IOUserIterator::withIterator(NULL)): that is not an error. BoardBaseband
 * sets the four properties before it registers the node, so a node without
 * them is not ours. */
static int
look(int asked, int iterator, int valid, int services, int verified)
{
	if (!asked || (iterator && !valid)) return -1;
	if (!iterator || !services) return 0;
	return verified ? 1 : -1;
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
#define ARGS "cc_probe=1 mdm=7 mdm_probe=1 mdm_probe_serial=1 dt_baseband=1 mdm_match=1 mdm_qmux=1"
	assert(cc_trial_args(ARGS));
	assert(cc_trial_args("rd=md0 " ARGS));
	assert(cc_trial_args(" debug=1     " ARGS "\trd=md0  "));
	const char *off[] = {"", "cc_probe=1", "rd=md0", "rd=md0 cc_probe=1", "rd=md0 cc_probe=11",
	    ARGS " cc_probe=1", ARGS " root_apfs=x", ARGS " var_store=0", ARGS " dsu_data=x",
	    ARGS " var_apfs=x", ARGS " rd=x", ARGS " mdm_qmux=0", ARGS " rd=md0 rd=md0"};
	for (unsigned i = 0; i < sizeof(off) / sizeof(off[0]); i++) assert(!cc_trial_args(off[i]));
	for (unsigned fields = 0; fields < 16; fields++)
		assert(empty_snapshot(1, fields, 1, 1, 2, 0) == (fields == 15));
	assert(empty_snapshot(1, 15, 1, 1, 1, 0));
	assert(!empty_snapshot(0, 15, 1, 1, 2, 0));
	assert(!empty_snapshot(2, 15, 1, 1, 2, 0));
	assert(!empty_snapshot(1, 15, 0, 1, 2, 0));
	assert(!empty_snapshot(1, 15, 5, 1, 2, 0));
	assert(!empty_snapshot(1, 15, 1, 0, 2, 0));
	assert(!empty_snapshot(1, 15, 1, 1, 0, 0));
	assert(!empty_snapshot(1, 15, 1, 1, 3, 0));
	assert(!empty_snapshot(1, 15, 1, 1, 2, 1));
	assert(!empty_snapshot(1, 15, 1, 1, 2, (int64_t)1 << 32));
	assert(look(1, 0, 0, 0, 0) == 0); /* no service matches yet */
	assert(look(1, 1, 1, 0, 0) == 0);
	assert(look(1, 1, 1, 1, 1) == 1);
	assert(look(1, 1, 1, 1, 0) == -1 && look(1, 1, 1, 2, 0) == -1);
	assert(look(0, 0, 0, 0, 0) == -1 && look(0, 1, 1, 1, 1) == -1);
	assert(look(1, 1, 0, 0, 0) == -1 && look(1, 1, 0, 1, 1) == -1);
	assert(observe(&w, 0, 0) == WAITING && observe(&w, 0, 120) == MISSING);
	assert(observe(&w, 21, 7) == FIRST);
	assert(observe(&w, 21, 66) == WAITING);
	assert(observe(&w, 0, 67) == LOST && observe(&w, 22, 67) == REPLACED);
	assert(observe(&w, -1, 67) == AMBIGUOUS);
	assert(observe(&w, 21, 67) == STABLE);
	puts("cc_watch: 16 boot lines, 26 snapshots, 9 looks, 4 paths and 8 observations OK");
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

/* No IOServiceOpen or modem transport. Read the four public boot counts
 * from one service. Do not enumerate or print other device properties. */
static int
snapshot(void)
{
	io_iterator_t it = 0;
	CFMutableDictionaryRef match = IOServiceMatching("AppleBaseband");
	int asked = match && IOServiceGetMatchingServices(0, match, &it) == KERN_SUCCESS;
	if (!asked || !it) return look(asked, 0, 0, 0, 0);
	io_service_t service = IOIteratorNext(it);
	io_service_t second = service ? IOIteratorNext(it) : 0;
	int valid = IOIteratorIsValid(it);
	IOObjectRelease(it);
	if (second) IOObjectRelease(second);
	if (!service) return look(1, 1, valid, 0, 0);
	int64_t values[4] = {0};
	unsigned fields = 0;
	const CFStringRef keys[] = {CFSTR("x55-probe-mode"), CFSTR("x55-probe-revision-present"),
	    CFSTR("x55-probe-slot-count"), CFSTR("x55-probe-present-count")};
	for (unsigned i = 0; i < 4; i++) {
		CFTypeRef v = IORegistryEntryCreateCFProperty(service, keys[i], NULL, 0);
		if (!v) continue;
		if (CFGetTypeID(v) == CFNumberGetTypeID() && !CFNumberIsFloatType((CFNumberRef)v) &&
		    CFNumberGetValue((CFNumberRef)v, kCFNumberSInt64Type, &values[i])) fields |= 1u << i;
		CFRelease(v);
	}
	IOObjectRelease(service);
	int services = second ? 2 : 1;
	return look(1, 1, valid, services,
	    empty_snapshot(services, fields, values[0], values[1], values[2], values[3]));
}

int main(int argc, char **argv)
{
	char line[2048] = {0};
	size_t n = sizeof(line) - 1;
	if (sysctlbyname("kern.bootargs", line, &n, NULL, 0) || n >= sizeof(line) - 1 ||
	    !cc_trial_args(line) || !cc_trial_ram()) {
		puts("cc-watch: refused RAM or trial arguments");
		return 1;
	}
	if (argc == 2 && !strcmp(argv[1], "--inventory")) {
		for (unsigned tick = 0; tick < 200; tick++) {
			int result = snapshot();
			if (result > 0) {
				printf("cc-watch: verified mode=1 revision=1 slots=valid present=0, look %u\n", tick + 1);
				return CC_INVENTORY_OK;
			}
			if (result < 0) {
				puts("cc-watch: inventory missing fields, invalid or ambiguous");
				return 1;
			}
			usleep(100000);
		}
		puts("cc-watch: inventory timeout");
		return 1;
	}
	if (argc != 1 || snapshot() != 1) {
		puts("cc-watch: no verified service after launch");
		return 1;
	}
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
