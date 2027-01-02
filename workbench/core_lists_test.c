/*
 * Which cores a thread takes first and which it leaves (arch/arm64/kernel/core_lists.h), put through what XNU's
 * choose_processor() does with the two lists: among the idle cores one of the first list, else one that is not in the
 * second, else any. Core 0 is the fastest, 4 to 6 are the other big ones, as on the Redmi K40.
 *
 *   core_lists_test SCENARIO
 */
#include <stdio.h>
#include <string.h>

#include "../arch/arm64/kernel/core_lists.h"

#define FAST    0x01ull
#define BIG     0x70ull

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

/* the core a thread is put on, of those IDLE; LAST the one it ran on before (-1: none): kern/sched_prim.c's order */
static int
chosen(uint64_t idle, int last, bool for_frames, bool makes_frames)
{
	uint64_t take, leave;

	core_lists(FAST, BIG, for_frames, makes_frames, &take, &leave);
	if (last >= 0 && (idle >> last & 1) && !((leave >> last & 1) && (idle & ~leave))) {
		return last;
	}
	uint64_t map = idle & take ? idle & take : leave != 0 && (idle & ~leave) ? idle & ~leave : idle;
	return map ? __builtin_ctzll(map) : -1;
}

static void
a_frame_goes_to_the_fastest(void)
{
	CHECK(chosen(0x71, -1, true, true) == 0, "all idle");
	CHECK(chosen(0x71, 5, true, true) == 0, "from a slower one, though that is idle");
	CHECK(chosen(0x71, 0, true, true) == 0, "and stays");
	CHECK(chosen(0x70, -1, true, true) == 4, "the fastest busy: another");
}

static void
others_leave_it(void)
{
	CHECK(chosen(0x71, -1, true, false) == 4, "all idle: not the fastest");
	CHECK(chosen(0x41, 0, true, false) == 6, "was on it: leaves");
	CHECK(chosen(0x71, 5, true, false) == 5, "was on another: stays there");
	CHECK(chosen(0x01, -1, true, false) == 0, "no other idle: takes it");
	CHECK(chosen(0x01, 0, true, false) == 0, "... and stays");
}

static void
for_every_thread(void)
{
	for (int frames = 0; frames < 2; frames++) {
		CHECK(chosen(0x71, 5, false, frames) == 0 && chosen(0x71, -1, false, frames) == 0, "sched_prime=2: all go to it");
	}
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "a_frame_goes_to_the_fastest", a_frame_goes_to_the_fastest }, { "others_leave_it", others_leave_it },
		{ "for_every_thread", for_every_thread },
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
			fprintf(stderr, "%-28s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	return 2;
}
