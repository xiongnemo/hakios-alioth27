/*
 * Which mmap(2) calls the AMFI stand-in refuses (kernel/overlay/bsd/kern/amfi_jit.h), run as a host program: kern_minimac.c's
 * map_anon hook is asked about every mapping of anonymous memory, refuses a region for a JIT unless boot-arg amfi_jit=1, and
 * says the first refusal to each process.
 *
 *   amfi_jit_test SCENARIO      one scenario a process
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kern/amfi_jit.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

/* <sys/mman.h> of Darwin */
#define MAP_SHARED      0x0001
#define MAP_PRIVATE     0x0002
#define MAP_FIXED       0x0010
#define MAP_ANON        0x1000
#define MAP_JIT         0x0800

/* JavaScriptCore's pool (OSAllocator: private, anonymous, for a JIT), with and without a fixed address: refused */
static void
jit_refused(void)
{
	static const int flags[] = {
		MAP_PRIVATE | MAP_ANON | MAP_JIT, MAP_PRIVATE | MAP_ANON | MAP_JIT | MAP_FIXED, MAP_JIT, -1,
	};

	CHECK(AMFI_JIT_MAP_JIT == MAP_JIT, "the header's MAP_JIT is %#x", AMFI_JIT_MAP_JIT);
	for (unsigned i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
		CHECK(amfi_jit_refused(flags[i], 0) == 1, "flags %#x", flags[i]);
	}
}

/* every other mapping of anonymous memory is left alone: malloc's, a stack, shared memory, every flag but MAP_JIT */
static void
others_allowed(void)
{
	static const int flags[] = {
		0, MAP_PRIVATE | MAP_ANON, MAP_SHARED | MAP_ANON, MAP_PRIVATE | MAP_ANON | MAP_FIXED, ~MAP_JIT,
	};

	for (unsigned i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
		CHECK(amfi_jit_refused(flags[i], 0) == 0, "flags %#x", flags[i]);
	}
}

/* amfi_jit=1 (any value but 0): the JIT is allowed, as before */
static void
allowed_by_bootarg(void)
{
	CHECK(amfi_jit_refused(MAP_PRIVATE | MAP_ANON | MAP_JIT, 1) == 0, "amfi_jit=1");
	CHECK(amfi_jit_refused(MAP_PRIVATE | MAP_ANON | MAP_JIT, 7) == 0, "amfi_jit=7");
	CHECK(amfi_jit_refused(MAP_PRIVATE | MAP_ANON, 1) == 0, "amfi_jit=1, no MAP_JIT");
}

/* the first refusal to each process is said, a second to the same one is not */
static void
said_once(void)
{
	struct amfi_jit_said said;

	memset(&said, 0, sizeof(said));
	CHECK(amfi_jit_say(&said, 412) == 1, "WebContent's first");
	CHECK(amfi_jit_say(&said, 412) == 0, "WebContent's second");
	CHECK(amfi_jit_say(&said, 98) == 1, "another process's first");
	CHECK(amfi_jit_say(&said, 412) == 0, "WebContent's third");
	CHECK(said.count == 2, "%u processes told", said.count);
}

/* after AMFI_JIT_SAID processes nothing more is said, to a new process or an old one, and nothing is written past the table */
static void
said_bounded(void)
{
	struct {
		struct amfi_jit_said said;
		int after;
	} t;

	memset(&t, 0, sizeof(t));
	t.after = 0x5a5a5a5a;
	for (int pid = 100; pid < 100 + AMFI_JIT_SAID; pid++) {
		CHECK(amfi_jit_say(&t.said, pid) == 1, "pid %d", pid);
	}
	CHECK(amfi_jit_say(&t.said, 100 + AMFI_JIT_SAID) == 0, "one process more");
	CHECK(amfi_jit_say(&t.said, 100) == 0, "the first again");
	CHECK(t.said.count == AMFI_JIT_SAID, "%u told", t.said.count);
	CHECK(t.after == 0x5a5a5a5a, "written past the table");
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "jit_refused", jit_refused }, { "others_allowed", others_allowed }, { "allowed_by_bootarg", allowed_by_bootarg },
		{ "said_once", said_once }, { "said_bounded", said_bounded },
	};

	if (argc < 2) {
		for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
			printf("%s\n", scenarios[i].name);
		}
		return 0;
	}
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (strcmp(argv[1], scenarios[i].name) == 0) {
			scenarios[i].run();
			fprintf(stderr, "%-30s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}
