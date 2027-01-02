/*
 * The frames' deadlines as iOS tells them (drivers/board/frames.c), compiled as it is: the clock, the thread and its core
 * are the test's, the message a program sends is a buffer here, and what the driver says goes to a string.
 *
 *   frames_test SCENARIO            one scenario a process: the driver keeps its state in statics
 */
#include <stdarg.h>
#include <stddef.h>

#include "fakekernel.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

/* mach_absolute_time() counts 24 MHz, as iOS is given; the thread's own running time too */
#define US              24ull
/* (names the driver has no variables of: its own would be read in their place) */
static uint64_t t_now = 50000000 * US, t_run = 1000 * US, t_tid = 77;
static int t_core = 4;
#define mach_absolute_time()                    (t_now)
#define absolutetime_to_nanoseconds(abs, ns)    (*(ns) = (uint64_t)(abs) * 125 / 3)
#define nanoseconds_to_absolutetime(ns, abs)    (*(abs) = (uint64_t)(ns) * 3 / 125)
#define thread_get_runtime_self                 test_runtime
#define thread_tid(thread)                      (t_tid)
#undef cpu_number
#define cpu_number()                            (t_core)
static uint64_t test_runtime(void) { return t_run; }

static unsigned marked;
void sched_thread_makes_frames(void);
void sched_thread_makes_frames(void) { marked++; }

static char said[8192];
void hakios_tl(const char *format, ...) __printflike(1, 2);
void
hakios_tl(const char *format, ...)
{
	size_t at = strlen(said);
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(said + at, sizeof(said) - at, format, arguments);
	va_end(arguments);
}

#pragma GCC diagnostic ignored "-Wformat"
#define KERNEL 1
#include "board/frames.c"

/* what a program has: the message with the bytes behind it that 27's library adds, which nobody may touch */
struct program { struct frame_message m; uint8_t behind[40]; };
#define CALL(op, p, size)       hakios_frame_call((op), (user_addr_t)(uintptr_t)&(p), (size))

static struct program
frame(uint32_t kind, uint64_t starts, uint64_t allowed)
{
	struct program p;

	memset(&p, 0xa5, sizeof(p));
	p.m = (struct frame_message){ .interval = 9, .start = starts, .deadline = starts + allowed, .flags = kind << 28 | 0x85 };
	return p;
}

/* ten seconds on, and one frame more, whose end has the line said */
static void
ten_seconds(void)
{
	struct program p = frame(5, t_now, 1000 * US);

	t_now += 11000000 * US;
	p.m.start = t_now, p.m.deadline = t_now + 1000 * US;
	CALL(6, p, 96);
	CALL(8, p, 96);
}

/* a frame that is in time: an id at its start, counted at its end, nothing said of it alone */
static void
in_time(void)
{
	boot_args = "frames=2";
	ten_seconds();                                  /* (the first line's clock) */
	said[0] = 0;
	struct program p = frame(2, t_now, 8333 * US);

	CHECK(CALL(6, p, 96) == 0 && p.m.id != 0, "answered, with an id: %llu", (unsigned long long)p.m.id);
	CHECK(fake_copied_out == 8 && p.m.start == t_now && p.m.interval == 9 && p.behind[0] == 0xa5, "nothing else written: %zu", fake_copied_out);
	t_now += 5000 * US, t_run += 3000 * US;
	CHECK(CALL(8, p, 96) == 0 && said[0] == 0, "done, in time: %s", said);
	ten_seconds();
	CHECK(strstr(said, "tl: F kind 2: 1 done in 11 s, 0 late (at most 0 us), each took 5000 us and ran 3000 of them, allowed 8333\n") != NULL, "said: %s", said);
	said[0] = 0;
	ten_seconds();
	CHECK(strstr(said, "kind 2") == NULL && strstr(said, "kind 5: 1 done") != NULL, "counted from 0 again: %s", said);
}

/* one that is late: whose, by how much, and how much of it was waiting */
static void
late(void)
{
	boot_args = "frames=2";
	struct program p = frame(3, t_now, 8333 * US);

	t_now += 2000 * US;                               /* begun 2 ms after it should have */
	CALL(6, p, 56);
	t_now += 20000 * US, t_run += 4000 * US, t_core = 0;
	p.m.deadline = p.m.start + 16667 * US;          /* (the program's word at the end counts) */
	CALL(8, p, 56);
	CHECK(strstr(said, "tl: L 3 wifid ") != NULL && strstr(said, "began 2000 us after, took 20000 ran 4000 allowed 16667 late 5333 us, core 4 to 0") != NULL, "said: %s", said);
	struct program q = frame(3, t_now, 1000 * US);    /* the worst of the two is the one said */
	CALL(6, q, 56);
	t_now += 1100 * US;
	CALL(8, q, 56);
	ten_seconds();
	said[0] = 0;
	ten_seconds();
	CHECK(strstr(said, "kind 3") == NULL, "said before: %s", said);
}

static void
worst(void)
{
	boot_args = "frames=1";
	ten_seconds();
	said[0] = 0;
	for (int i = 1; i <= 3; i++) {
		struct program p = frame(3, t_now, 1000 * US);

		CALL(6, p, 56);
		t_now += 1000 * US + (i == 2 ? 900 : 100 * i) * US;
		CALL(8, p, 56);
	}
	CHECK(said[0] == 0, "frames=1 says nothing of a single one: %s", said);
	ten_seconds();
	CHECK(strstr(said, "kind 3: 3 done in 11 s, 3 late (at most 900 us)") != NULL, "said: %s", said);
	said[0] = 0;
	struct program p = frame(3, t_now, 1000 * US), none = frame(4, t_now, 0);

	none.m.deadline = 0;                            /* (one that has none is never late) */
	CALL(6, p, 56);
	CALL(6, none, 56);
	t_now += 1050 * US;
	CALL(8, p, 56);
	CALL(8, none, 56);
	ten_seconds();
	CHECK(strstr(said, "kind 3: 1 done in 11 s, 1 late (at most 50 us)") != NULL, "the worst since the last line: %s", said);
	CHECK(strstr(said, "kind 4: 1 done in 11 s, 0 late (at most 0 us)") != NULL, "no deadline: %s", said);
}

/* the program moves a frame's times while it is made */
static void
updated(void)
{
	boot_args = "frames=2";
	struct program p = frame(2, t_now, 1000 * US);

	CALL(6, p, 96);
	p.m.deadline = t_now + 9000 * US;
	CHECK(CALL(7, p, 96) == 0, "answered");
	p.m.deadline = 0;                               /* (none at the end: the last one told) */
	t_now += 5000 * US;
	CALL(8, p, 96);
	CHECK(said[0] == 0, "in time by the new deadline: %s", said);
	p.m.deadline = t_now + 1000 * US;
	CALL(6, p, 96);
	p.m.deadline = 0;
	t_now += 1500 * US;
	CALL(8, p, 96);
	CHECK(strstr(said, "late 500 us") != NULL, "late by the last one told: %s", said);
}

/* another thread finishes it: how much was run is not known, and not made up */
static void
by_another_thread(void)
{
	boot_args = "frames=2";
	struct program p = frame(3, t_now, 1000 * US);

	CALL(6, p, 56);
	t_tid = 78, t_run = 5;
	t_now += 3000 * US;
	CALL(8, p, 56);
	CHECK(strstr(said, "took 3000 ran 0 allowed 1000 late 2000 us") != NULL, "said: %s", said);
}

/* ids nobody was given, one done twice, and one whose slot went to another: nothing counted twice, nothing of another's read */
static void
strange_ids(void)
{
	boot_args = "frames=2";
	struct program p = frame(3, t_now, 1000 * US), q = frame(3, t_now, 1000 * US);

	p.m.id = 0;
	CHECK(CALL(8, p, 56) == 0 && CALL(7, p, 56) == 0, "0: taken calmly");
	p.m.id = 0xffffffffffffffffull;
	CHECK(CALL(8, p, 56) == 0, "a number of its own: taken calmly");
	ten_seconds();
	ten_seconds();
	CHECK(strstr(said, "kind 0") == NULL && strstr(said, "kind 3") == NULL, "nothing counted: %s", said);
	said[0] = 0;
	p = frame(3, t_now, 1000 * US);
	CALL(6, p, 56);
	q.m.id = p.m.id + 64, q.m.deadline = t_now + 9000 * US;
	CALL(7, q, 56);                                 /* (the same place, and not its frame: its deadline stays) */
	p.m.deadline = 0;
	t_now += 2000 * US;
	CALL(8, p, 56);
	CALL(8, p, 56);
	CHECK(strstr(said, "tl: L") != NULL && strstr(strstr(said, "tl: L") + 1, "tl: L") == NULL, "said once: %s", said);
	said[0] = 0;
	CALL(6, p, 56);
	for (int i = 0; i < 64; i++) {
		q.m.id = 0;
		CALL(6, q, 56);
	}
	t_now += 2000 * US;
	CALL(8, p, 56);
	CHECK(said[0] == 0, "lost, not another's: %s", said);
	ten_seconds();
	ten_seconds();
	CHECK(strstr(said, "not found again") != NULL, "and said: %s", said);
}

/* the threads that make frames are told to the scheduler, those of other work are not; sched_prime=3 alone has them heard */
static void
told_to_the_scheduler(void)
{
	boot_args = "sched_prime=3";
	struct program p = frame(5, t_now, 1000 * US);

	CHECK(CALL(6, p, 56) == 0 && marked == 0, "media: answered, not marked: %u", marked);
	p = frame(1, t_now, 1000 * US), CALL(6, p, 56);
	CHECK(marked == 0, "audio");
	for (uint32_t kind = 2; kind <= 7; kind += kind == 3 ? 4 : 1) {
		marked = 0, p = frame(kind, t_now, 1000 * US), CALL(6, p, 56);
		CHECK(marked == 1, "kind %u marked", kind);
	}
	CHECK(frame_mode == 1, "a line every ten seconds, none for each: %u", frame_mode);
	frame_mode = UINT32_MAX;
	boot_args = "sched_prime=2";
	CHECK(CALL(6, p, 56) == ENOTSUP, "2: nobody listens");
}

static void
refused(void)
{
	struct program p = frame(2, t_now, 1000 * US);

	boot_args = "";
	CHECK(CALL(6, p, 96) == ENOTSUP && p.m.id == 0, "not asked: refused as before");
	frame_mode = UINT32_MAX;
	boot_args = "frames=0";
	CHECK(CALL(8, p, 96) == ENOTSUP, "0: refused");
	frame_mode = UINT32_MAX;
	boot_args = "frames=9";
	CHECK(CALL(6, p, 55) == EINVAL, "a shorter message: refused");
	CHECK(hakios_frame_call(6, USER_ADDR_NULL, 96) == EINVAL, "none");
	CHECK(frame_mode == 2, "more than there is: the most there is: %u", frame_mode);
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "in_time", in_time }, { "late", late }, { "worst", worst }, { "updated", updated },
		{ "by_another_thread", by_another_thread }, { "strange_ids", strange_ids }, { "refused", refused },
		{ "told_to_the_scheduler", told_to_the_scheduler },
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
			fprintf(stderr, "%-20s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}
