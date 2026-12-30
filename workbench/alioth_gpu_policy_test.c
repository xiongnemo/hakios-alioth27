/* The alioth GPU policy with the generated board table, no GMU or device. */
#include <stdio.h>
#include <string.h>
#include "board/alioth_gpu_policy.h"
#include "board_table.h"

static unsigned checks, failures;
#define CHECK(expr) do { checks++; if (!(expr)) { failures++; fprintf(stderr, "FAIL %d: %s\n", __LINE__, #expr); } } while (0)

static const struct alioth_gpu_load busy = { .busy_pct = 80, .submitted = true };
static const struct alioth_gpu_load idle = { 0 };

static struct alioth_gpu_policy
start(const struct hakios_board *b, unsigned mode, unsigned limit)
{
	struct alioth_gpu_policy p = { 0 };
	CHECK(alioth_gpu_policy_init(&p, b, mode, limit));
	CHECK(p.mode == mode && p.target == 1 && p.max_level == limit && !p.locked);
	return p;
}

/* A successful synchronous vote is confirmed by the next tick. */
static unsigned
tick(struct alioth_gpu_policy *p, int32_t temperature, const struct alioth_gpu_load *load)
{
	uint64_t ms = p->last_ms + ALIOTH_GPU_PERIOD_MS;
	struct alioth_gpu_sample s = { ms, { 390, temperature }, 3 };
	return alioth_gpu_policy_step(p, p->target, ms, &s, load);
}

static void
selection(const struct hakios_board *b)
{
	struct alioth_gpu_policy p = { 0 };
	CHECK(alioth_gpu_policy_step(&p, 1, 0, NULL, NULL) == 0);
	CHECK(!alioth_gpu_policy_fail(&p) && !p.locked);
	CHECK(!alioth_gpu_policy_init(&p, b, ALIOTH_GPU_OFF, 1));
	CHECK(!alioth_gpu_policy_init(&p, b, 3, 1));
	CHECK(!alioth_gpu_policy_init(&p, b, ALIOTH_GPU_FIXED, 0));
	CHECK(!alioth_gpu_policy_init(&p, b, ALIOTH_GPU_FIXED, 6));
	CHECK(!alioth_gpu_policy_init(&p, b, ALIOTH_GPU_LOAD, ~0u));
	CHECK(!alioth_gpu_policy_init(&p, NULL, ALIOTH_GPU_FIXED, 1));
	struct hakios_board bad;
#define REFUSE(field, value) do { bad = *b; bad.field = (value); \
	CHECK(!alioth_gpu_policy_init(&p, &bad, ALIOTH_GPU_LOAD, 5)); } while (0)
	REFUSE(name, NULL);
	REFUSE(name, "other");
	REFUSE(soc, NULL);
	REFUSE(soc, "other");
	REFUSE(features, 0);
	REFUSE(gpu.chip_id, 0x06030500);
	REFUSE(gpu.default_speed, 2);
	REFUSE(gpu.speed_count, 4);
	REFUSE(gpu.speed_count, 255);
	REFUSE(gpu.speeds_khz[0], 370000);
	REFUSE(gpu.speeds_khz[4], 671000);
	REFUSE(gpu.speed_levels[3], 255);
#undef REFUSE
	CHECK(p.mode == ALIOTH_GPU_OFF);
	for (unsigned cap = 1; cap <= 5; cap++) {
		p = start(b, ALIOTH_GPU_FIXED, cap);
		CHECK(tick(&p, 420, NULL) == cap);
		CHECK(tick(&p, 420, &idle) == cap && !p.locked);
		CHECK(!alioth_gpu_policy_init(&p, b, ALIOTH_GPU_LOAD, 1));
		p = start(b, ALIOTH_GPU_LOAD, cap);
		for (unsigned i = 1; i <= 8; i++) {
			CHECK(tick(&p, 420, &busy) == (i < cap ? i : cap));
		}
		CHECK(!p.locked);
	}
}

static void
load_steps(const struct hakios_board *b)
{
	struct alioth_gpu_policy p = start(b, ALIOTH_GPU_LOAD, 5);
	const struct alioth_gpu_load waiting = { .pending = true };
	const struct alioth_gpu_load pending = { .pending = true, .pending_full = true };
	struct alioth_gpu_load low = { .busy_pct = 29, .submitted = true };

	CHECK(tick(&p, 399, &busy) == 1);  /* one full interval before promoting */
	CHECK(tick(&p, 399, &busy) == 2);
	for (unsigned i = 0; i < 10; i++) {
		CHECK(tick(&p, 399, &waiting) == 2);
	}
	CHECK(tick(&p, 399, &pending) == 3);
	CHECK(tick(&p, 399, &pending) == 4);
	for (unsigned i = 0; i < 2; i++) {
		CHECK(tick(&p, 399, &low) == 4);
	}
	low.busy_pct = 30;
	CHECK(tick(&p, 399, &low) == 4);
	low.busy_pct = 29;
	CHECK(tick(&p, 399, &low) == 4);
	CHECK(tick(&p, 399, &low) == 4);
	CHECK(tick(&p, 399, &low) == 3);
	low.busy_pct = 79;
	CHECK(tick(&p, 399, &low) == 3);
	CHECK(tick(&p, 399, &idle) == 3);
	CHECK(tick(&p, 399, &waiting) == 3);
	CHECK(tick(&p, 399, &idle) == 3);
	CHECK(tick(&p, 399, &idle) == 1);
	for (unsigned i = 0; i < 1000; i++) {
		CHECK(tick(&p, 399, &idle) == 1 && !p.locked);
	}
	low.busy_pct = 1;
	for (unsigned i = 0; i < 100; i++) {
		CHECK(tick(&p, 399, i & 1 ? &idle : &low) == 1 && !p.locked);
	}
	CHECK(tick(&p, 399, &busy) == 2);
}

static void
interaction(const struct hakios_board *b)
{
	struct alioth_gpu_load finger = { .touch = true, .pending = true };
	for (unsigned cap = 1; cap <= 5; ++cap) {
		struct alioth_gpu_policy p = start(b, ALIOTH_GPU_LOAD, cap);
		CHECK(tick(&p, 420, &idle) == 1);
		struct alioth_gpu_sample s = { .time_ms = p.last_ms + 1, .valid = 3, .tenths = {420, 420} };
		CHECK(alioth_gpu_policy_step(&p, 1, s.time_ms, &s, &finger) == cap);
		CHECK(tick(&p, 600, &finger) == (cap > 1 ? cap - 1 : 1));
		CHECK(tick(&p, 590, &finger) == (cap > 1 ? cap - 1 : 1));
		CHECK(tick(&p, 700, &finger) == 1 && p.locked);
		CHECK(tick(&p, 420, &finger) == 1);
	}
}

static void
frames(const struct hakios_board *b)
{
	struct alioth_gpu_policy p = start(b, ALIOTH_GPU_LOAD, 5);
	struct alioth_gpu_load update = { .busy_pct = 24, .submitted = true, .frame = true };
	CHECK(!alioth_gpu_frame_slow(9999, 60) && alioth_gpu_frame_slow(10000, 60));
	CHECK(!alioth_gpu_frame_slow(4999, 120) && alioth_gpu_frame_slow(5000, 120));
	CHECK(!alioth_gpu_frame_slow(20000, 0) && !alioth_gpu_frame_slow(20000, 90));
	CHECK(!alioth_gpu_frame_held(&p, 1) && tick(&p, 410, &idle) == 1);
	struct alioth_gpu_sample early = { .time_ms = 67, .valid = 3, .tenths = { 400, 400 } };
	CHECK(alioth_gpu_policy_step(&p, 1, 67, &early, &update) == 2);
	CHECK(alioth_gpu_frame_held(&p, 366) && !alioth_gpu_frame_held(&p, 367));
	CHECK(alioth_gpu_policy_step(&p, 2, 67, &early, &update) == 2);
	for (unsigned i = 0; i < 5; i++) CHECK(tick(&p, 410, &idle) == 2);
	CHECK(tick(&p, 410, &idle) == 2 && !alioth_gpu_frame_held(&p, p.last_ms));
	CHECK(tick(&p, 410, &idle) == 1 && !p.locked);
	CHECK(tick(&p, 550, &update) == 2 && tick(&p, 550, &update) == 3);
	CHECK(tick(&p, 551, &update) == 3);
	CHECK(tick(&p, 600, &update) == 2);
	CHECK(tick(&p, 600, &idle) == 1 && !p.locked);
	CHECK(tick(&p, 700, &update) == 1 && p.locked);
}

static void
frame_top(const struct hakios_board *b)
{
	const struct alioth_gpu_load slow = { .frame = true, .frame_top = true };
	const struct alioth_gpu_load light = { .submitted = true, .frame_top = true };
	const struct alioth_gpu_load full = { .pending = true, .pending_full = true, .frame_top = true };
	struct alioth_gpu_policy p;
	for (unsigned cap = 1; cap <= 5; cap++) {
		p = start(b, ALIOTH_GPU_LOAD, cap);
		CHECK(tick(&p, 420, &slow) == 1); /* baseline */
		CHECK(tick(&p, 420, &light) == 1);
		struct alioth_gpu_sample early = { .time_ms = 109, .valid = 3, .tenths = { 440, 440 } };
		CHECK(alioth_gpu_policy_step(&p, 1, 109, &early, &slow) == cap);
		CHECK(alioth_gpu_frame_held(&p, 408) == (cap > 1) && !alioth_gpu_frame_held(&p, 409));
		for (unsigned i = 0; i < 6; i++) CHECK(tick(&p, 410, &idle) == cap);
		CHECK(tick(&p, 410, &idle) == 1 && !p.locked);
	}
	p = start(b, ALIOTH_GPU_LOAD, 5);
	CHECK(tick(&p, 420, &idle) == 1 && tick(&p, 420, &full) == 2);
	CHECK(tick(&p, 550, &slow) == 5);
	CHECK(tick(&p, 600, &slow) == 4 && tick(&p, 600, &slow) == 3);
	CHECK(tick(&p, 551, &slow) == 3);
	for (unsigned i = 0; i < 9; i++) CHECK(tick(&p, 550, &slow) == 3);
	CHECK(tick(&p, 550, &slow) == 4);
	CHECK(tick(&p, 700, &slow) == 1 && p.locked);
}

static void
heat(const struct hakios_board *b)
{
	struct alioth_gpu_policy p = start(b, ALIOTH_GPU_FIXED, 5);
	CHECK(tick(&p, 430, NULL) == 5);
	CHECK(tick(&p, 599, NULL) == 5);
	CHECK(tick(&p, 600, NULL) == 4);
	for (unsigned i = 0; i < 9; i++) {
		CHECK(tick(&p, 550, NULL) == 4);
	}
	CHECK(tick(&p, 551, NULL) == 4); /* reset the cool window */
	for (unsigned i = 0; i < 9; i++) {
		CHECK(tick(&p, 550, NULL) == 4);
	}
	CHECK(tick(&p, 550, NULL) == 5);
	for (unsigned i = 4; i > 0; i--) {
		CHECK(tick(&p, 699, NULL) == i && !p.locked);
	}
	CHECK(tick(&p, 600, NULL) == 1 && !p.locked);
	for (unsigned i = 0; i < 10; i++) {
		CHECK(tick(&p, 549, NULL) == (i == 9 ? 2u : 1u));
	}
	CHECK(tick(&p, 700, NULL) == 1 && p.locked);
	CHECK(tick(&p, 400, NULL) == 1);
	p = start(b, ALIOTH_GPU_FIXED, 4);
	CHECK(tick(&p, 551, NULL) == 1 && !p.locked);

	for (unsigned side = 0; side < 2; side++) {
		for (int t = 550; t <= 701; t++) {
			p = start(b, ALIOTH_GPU_LOAD, 3);
			CHECK(tick(&p, 420, &busy) == 1);
			CHECK(tick(&p, 420, &busy) == 2);
			struct alioth_gpu_sample s = { 150, { 350, 350 }, 3 };
			s.tenths[side] = t;
			CHECK(alioth_gpu_policy_step(&p, 2, 150, &s, &busy) == (t >= 600 ? 1u : t > 550 ? 2u : 3u));
			CHECK(p.locked == (t >= 700));
		}
	}
}

static void
blind(const struct hakios_board *b)
{
	const struct alioth_gpu_sample bad[] = {
		{ 50, { 320, 320 }, 0 }, { 50, { 320, 320 }, 1 }, { 50, { 320, 320 }, 2 }, { 50, { 320, 320 }, 7 },
		{ 50, { TH_NONE, 320 }, 3 }, { 50, { 320, TH_PLAUSIBLE_HIGH + 1 }, 3 },
		{ 49, { 320, 320 }, 3 }, { 101, { 320, 320 }, 3 }
	};
	struct alioth_gpu_policy p;
	for (unsigned mode = ALIOTH_GPU_FIXED; mode <= ALIOTH_GPU_LOAD; mode++) {
		for (unsigned i = 0; i <= sizeof(bad) / sizeof(bad[0]); i++) {
			p = start(b, mode, 5);
			const struct alioth_gpu_sample *s = i < sizeof(bad) / sizeof(bad[0]) ? &bad[i] : NULL;
			CHECK(alioth_gpu_policy_step(&p, 1, 100, s, &busy) == 1 && p.locked);
			CHECK(!alioth_gpu_policy_init(&p, b, mode, 5));
			CHECK(tick(&p, 360, &busy) == 1 && p.locked);
		}
	}
	struct alioth_gpu_sample s = { 100, { 350, 360 }, 3 };
	struct alioth_gpu_load corrupt = { .busy_pct = 101, .submitted = true };
	p = start(b, ALIOTH_GPU_LOAD, 5);
	CHECK(alioth_gpu_policy_step(&p, 1, 100, &s, &corrupt) == 1 && p.locked);
	corrupt = (struct alioth_gpu_load){ .pending_full = true };
	p = start(b, ALIOTH_GPU_LOAD, 5);
	CHECK(alioth_gpu_policy_step(&p, 1, 100, &s, &corrupt) == 1 && p.locked);
	p = start(b, ALIOTH_GPU_LOAD, 5);
	CHECK(alioth_gpu_policy_step(&p, 1, 100, &s, NULL) == 1 && p.locked);
	p = start(b, ALIOTH_GPU_FIXED, 5);
	CHECK(alioth_gpu_policy_step(&p, 2, 100, &s, NULL) == 1 && p.locked); /* unverified start */
	p = start(b, ALIOTH_GPU_LOAD, 5);
	CHECK(tick(&p, 400, &busy) == 1 && tick(&p, 400, &busy) == 2);
	s.time_ms = 150;
	CHECK(alioth_gpu_policy_step(&p, 1, 150, &s, &busy) == 1 && p.locked); /* no ACK */
	p = start(b, ALIOTH_GPU_LOAD, 5);
	CHECK(tick(&p, 400, &busy) == 1 && tick(&p, 400, &busy) == 2);
	s.valid = 1;
	CHECK(alioth_gpu_policy_step(&p, 2, 150, &s, &busy) == 1 && p.locked); /* lost one channel */
	p = start(b, ALIOTH_GPU_FIXED, 5);
	CHECK(tick(&p, 400, NULL) == 5);
	CHECK(alioth_gpu_policy_fail(&p) == 1 && p.locked); /* timeout or measurement error */
	CHECK(alioth_gpu_policy_fail(&p) == 1 && tick(&p, 400, NULL) == 1);
}

static void
timing(const struct hakios_board *b)
{
	struct alioth_gpu_policy p = start(b, ALIOTH_GPU_LOAD, 5);
	struct alioth_gpu_sample s = { 100, { 400, 400 }, 3 };
	CHECK(alioth_gpu_policy_step(&p, 1, 100, &s, &busy) == 1);
	CHECK(alioth_gpu_policy_step(&p, 1, 149, &s, &busy) == 1 && !p.locked);
	s.time_ms = 150;
	CHECK(alioth_gpu_policy_step(&p, 1, 150, &s, &busy) == 2);
	s.time_ms = 350;
	CHECK(alioth_gpu_policy_step(&p, 2, 350, &s, &busy) == 3);
	s.time_ms += 201;
	CHECK(alioth_gpu_policy_step(&p, 3, 551, &s, &busy) == 1 && p.locked);
	p = start(b, ALIOTH_GPU_FIXED, 4);
	CHECK(alioth_gpu_policy_step(&p, 1, 601, &s, NULL) == 4);
	s.time_ms = 752;
	CHECK(alioth_gpu_policy_step(&p, 4, 752, &s, NULL) == 1 && p.locked); /* sensor gap */
	p = start(b, ALIOTH_GPU_FIXED, 4);
	CHECK(alioth_gpu_policy_step(&p, 1, 752, &s, NULL) == 4);
	CHECK(alioth_gpu_policy_step(&p, 4, 802, &s, NULL) == 1 && p.locked); /* duplicate */
	p = start(b, ALIOTH_GPU_FIXED, 4);
	CHECK(alioth_gpu_policy_step(&p, 1, 752, &s, NULL) == 4);
	s.time_ms--;
	CHECK(alioth_gpu_policy_step(&p, 4, 751, &s, NULL) == 1 && p.locked);
	p = start(b, ALIOTH_GPU_FIXED, 4);
	s.time_ms = UINT64_MAX - 10;
	CHECK(alioth_gpu_policy_step(&p, 1, s.time_ms, &s, NULL) == 4);
	s.time_ms = 3;
	CHECK(alioth_gpu_policy_step(&p, 4, 3, &s, NULL) == 1 && p.locked);
	p = start(b, ALIOTH_GPU_FIXED, 4);
	CHECK(tick(&p, 380, NULL) == 4);
	s = (struct alioth_gpu_sample){ 51, { 700, 355 }, 3 };
	CHECK(alioth_gpu_policy_step(&p, 4, 51, &s, NULL) == 1 && p.locked); /* immediate stop */
}

/* adreno_hot=: the three limits move together, and nothing else changes */
static void
warmer(const struct hakios_board *b)
{
	static const uint32_t refused[] = { 0, 59, 81, 600, ~0u };
	for (unsigned i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
		struct alioth_gpu_policy p = start(b, ALIOTH_GPU_LOAD, 5);
		CHECK(!alioth_gpu_policy_warmer(&p, refused[i]) && p.warmer == 0);
	}
	/* (the driver sets its default first: a refused adreno_hot= leaves that, a good one takes its place) */
	struct alioth_gpu_policy usual = start(b, ALIOTH_GPU_LOAD, 5);
	CHECK(alioth_gpu_policy_warmer(&usual, ALIOTH_GPU_HOT) && usual.warmer == 100);
	CHECK(!alioth_gpu_policy_warmer(&usual, 90) && usual.warmer == 100);
	CHECK(alioth_gpu_policy_warmer(&usual, 60) && usual.warmer == 0);
	struct alioth_gpu_policy off = { 0 };
	CHECK(!alioth_gpu_policy_warmer(&off, 70) && !alioth_gpu_policy_warmer(NULL, 70));
	for (uint32_t trip = 60; trip <= 80; trip += 5) {
		const int32_t at = (int32_t)trip * 10;
		struct alioth_gpu_policy p = start(b, ALIOTH_GPU_LOAD, 5);
		CHECK(alioth_gpu_policy_warmer(&p, trip));
		CHECK(tick(&p, 400, &busy) == 1);                                      /* (the first look is the baseline) */
		CHECK(tick(&p, at - 50, &busy) == 2 && tick(&p, at - 50, &busy) == 3); /* up to the clear */
		CHECK(tick(&p, at - 49, &busy) == 3 && tick(&p, at - 1, &busy) == 3);  /* held in the band */
		CHECK(!alioth_gpu_policy_warmer(&p, 80) && p.warmer == at - 600);      /* not once it runs */
		CHECK(tick(&p, at, &busy) == 2 && tick(&p, at + 99, &busy) == 1 && !p.locked);
		CHECK(tick(&p, at + 100, &busy) == 1 && p.locked);
	}
}

static void
recovery(const struct hakios_board *b)
{
	/* Check the recovery on the public interface first. */
	for (unsigned cause = 0; cause < 8; cause++) {
		struct alioth_gpu_policy p = start(b, ALIOTH_GPU_LOAD, 5);
		CHECK(tick(&p, 350, &busy) == 1);
		uint64_t ms = 150;
		struct alioth_gpu_sample s = { 150, { 400, 420 }, 3 };
		switch (cause) {
		case 0: s.time_ms = 99; break;
		case 1: ms = s.time_ms = 251; break;
		case 2: s.valid = 1; break;
		case 3: s.valid = 2; break;
		case 4: ms = 100; s.time_ms = 50; break;
		case 5: s.tenths[0] = TH_PLAUSIBLE_LOW - 1; break;
		case 6: s.tenths[1] = TH_PLAUSIBLE_HIGH + 1; break;
		case 7: ms = s.time_ms = 50; s.tenths[0] = 601; break;
		}
		CHECK(alioth_gpu_policy_step(&p, 1, ms, &s, &busy) == 1 && p.locked);
		for (unsigned i = 1; i <= 40; ++i) {
			ms += 50;
			s = (struct alioth_gpu_sample){ ms, { 550, 420 }, 3 };
			CHECK(alioth_gpu_policy_step(&p, 1, ms, &s, &busy) == 1 && p.locked == (i < 40));
		}
		CHECK(!p.locked && p.ceiling == 2 && p.target == 1);
	}
}

static void
rearm_limits(const struct hakios_board *b)
{
	struct alioth_gpu_policy p = start(b, ALIOTH_GPU_LOAD, 5);
	for (unsigned n = 1; n <= 9; n++) {
		CHECK(alioth_gpu_policy_step(&p, 1, p.last_ms + 50, NULL, &busy) == 1 && p.locked);
		for (unsigned i = 0; i < 40; i++) CHECK(tick(&p, 400, &busy) == 1);
		CHECK(p.recoveries == (n < 9 ? n : 8) && p.locked == (n == 9));
	}
	for (unsigned i = 0; i < 250; i++) CHECK(tick(&p, 400, &busy) == 1 && p.locked && !p.cooling);
	p = start(b, ALIOTH_GPU_LOAD, 5);
	CHECK(tick(&p, 700, &busy) == 1 && p.locked && p.stopped);
	for (unsigned i = 0; i < 200; i++) CHECK(tick(&p, 550, &busy) == 1 && p.locked);
	CHECK(tick(&p, 551, &busy) == 1 && p.good == 0);
	for (unsigned i = 0; i < 200; i++) CHECK(tick(&p, 550, &busy) == 1 && p.locked);
	CHECK(tick(&p, 550, &busy) == 1 && !p.locked && p.ceiling == 2);
	CHECK(tick(&p, 550, &busy) == 2);
	p.need_progress = false; /* successful runtime ACK */
	for (unsigned i = 1; i <= 30; ++i) CHECK(tick(&p, 400, &busy) == 2 + i / 10);

	p = start(b, ALIOTH_GPU_LOAD, 5);
	CHECK(alioth_gpu_policy_step(&p, 1, 50, NULL, &busy) == 1 && p.cooling);
	for (unsigned i = 0; i < 39; ++i) CHECK(tick(&p, 400, &busy) == 1 && p.locked);
	struct alioth_gpu_sample s = { p.last_ms + 50, { 700, TH_NONE }, 1 };
	CHECK(alioth_gpu_policy_step(&p, 1, s.time_ms, &s, &busy) == 1 && p.good == 0 && p.stopped);
	CHECK(tick(&p, 400, &busy) == 1 && p.good == 1);
	s = (struct alioth_gpu_sample){ p.last_ms, { 400, 400 }, 3 };
	CHECK(alioth_gpu_policy_step(&p, 1, s.time_ms, &s, &busy) == 1 && p.good == 0);
	CHECK(tick(&p, 400, &busy) == 1 && p.stopped);
	s.time_ms = p.last_ms + 201;
	CHECK(alioth_gpu_policy_step(&p, 1, s.time_ms, &s, &busy) == 1 && p.good == 0 && p.stopped);
	s.time_ms += 50;
	CHECK(alioth_gpu_policy_step(&p, 2, s.time_ms, &s, &busy) == 1 && p.locked && !p.cooling);
	for (unsigned i = 0; i < 250; ++i) CHECK(tick(&p, 400, &busy) == 1 && p.locked);
}

int
main(void)
{
	const struct hakios_board *b = NULL;
	for (unsigned i = 0; i < hakios_board_count; i++) {
		if (strcmp(hakios_boards[i].name, "alioth") == 0) {
			b = &hakios_boards[i];
			break;
		}
	}
	if (!b) {
		return 1;
	}
	selection(b);
	warmer(b);
	interaction(b);
	load_steps(b);
	frames(b);
	frame_top(b);
	heat(b);
	blind(b);
	timing(b);
	recovery(b);
	rearm_limits(b);
	printf("alioth_gpu_policy_test: %u checks, %u failed\n", checks, failures);
	return failures != 0;
}
