/* The alioth GPU thermal ceiling on the host, with no device or kernel. */
#include <stdio.h>
#include <string.h>

#include "board/alioth_gpu_guard.h"
#include "board_table.h"

static unsigned checks, failures;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond); } } while (0)

static void
sequence(const struct hakios_board *b)
{
	struct alioth_gpu_guard g = { 0 };
	struct alioth_gpu_sample s = { .time_ms = 1, .tenths = { 389, 397 }, .valid = 3 };

	CHECK(!alioth_gpu_guard_step(&g, b, 5, 1, &s) && g.ceiling == 5);
	s.tenths[0] = 700;
	s.time_ms++;
	CHECK(alioth_gpu_guard_step(&g, b, 5, 2, &s) && g.ceiling == 4);
	s.time_ms++;
	CHECK(alioth_gpu_guard_step(&g, b, 5, 3, &s) && g.ceiling == 4); /* still awaiting confirmation */
	CHECK(!alioth_gpu_guard_step(&g, b, 4, 3, &s) && g.ceiling == 4); /* same sample */
	s.time_ms++;
	CHECK(alioth_gpu_guard_step(&g, b, 4, 4, &s) && g.ceiling == 3);
	s.tenths[0] = 350;
	s.time_ms++;
	CHECK(!alioth_gpu_guard_step(&g, b, 3, 5, &s) && g.ceiling == 3);
	CHECK(alioth_gpu_guard_step(&g, b, 5, 5, &s) && g.ceiling == 3); /* no relaxation */
	s.time_ms++;
	s.tenths[1] = 950;
	CHECK(alioth_gpu_guard_step(&g, b, 5, 6, &s) && g.ceiling == 1); /* even with a vote pending */
	s.tenths[1] = 350;
	s.time_ms++;
	CHECK(!alioth_gpu_guard_step(&g, b, 1, 7, &s) && g.ceiling == 1);
	CHECK(!alioth_gpu_guard_step(&g, b, 0, 7, NULL) && g.ceiling == 1);
}

static void
blind(const struct hakios_board *b)
{
	const struct alioth_gpu_sample bad[] = {
		{ 100, { 330, 330 }, 0 }, { 100, { 330, 330 }, 1 }, { 100, { 330, 330 }, 2 }, { 100, { 330, 330 }, 7 },
		{ 100, { TH_NONE, 330 }, 3 }, { 100, { 330, TH_NONE }, 3 },
		{ 100, { TH_PLAUSIBLE_LOW - 1, 330 }, 3 }, { 100, { 330, TH_PLAUSIBLE_HIGH + 1 }, 3 },
		{ 99, { 330, 330 }, 3 }, { 1101, { 330, 330 }, 3 },
	};
	for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		struct alioth_gpu_guard g = { 0 };

		CHECK(alioth_gpu_guard_step(&g, b, 5, 1100, &bad[i]) && g.ceiling == 1);
		CHECK(!alioth_gpu_guard_step(&g, b, 1, 1100, &bad[i]) && g.ceiling == 1);
	}
	struct alioth_gpu_guard g = { 0 };
	struct alioth_gpu_sample s = { 100, { 330, 330 }, 3 };

	CHECK(!alioth_gpu_guard_step(&g, b, 4, 1100, &s) && g.ceiling == 4); /* exactly 1000 ms */
	s.time_ms = 1100;
	CHECK(!alioth_gpu_guard_step(&g, b, 4, 1100, &s) && g.ceiling == 4);
	s.time_ms = 1099;
	CHECK(alioth_gpu_guard_step(&g, b, 4, 1101, &s) && g.ceiling == 1); /* backwards, even though fresh */
	g = (struct alioth_gpu_guard){ 0 };
	CHECK(alioth_gpu_guard_step(&g, b, 4, 2000, NULL) && g.ceiling == 1);

	/* A stalled sampler can still return a fresh, cool value on its first tick back. */
	g = (struct alioth_gpu_guard){ 0 };
	s.time_ms = 100;
	CHECK(!alioth_gpu_guard_step(&g, b, 2, 100, &s));
	s.time_ms += ALIOTH_GPU_MAX_AGE_MS;
	CHECK(!alioth_gpu_guard_step(&g, b, 2, s.time_ms, &s));
	s.time_ms += ALIOTH_GPU_MAX_AGE_MS + 1;
	CHECK(alioth_gpu_guard_step(&g, b, 2, s.time_ms, &s) && g.ceiling == 1);
	s.time_ms++;
	CHECK(alioth_gpu_guard_step(&g, b, 2, s.time_ms, &s) && g.ceiling == 1);
}

static void
boundaries(const struct hakios_board *b)
{
	struct alioth_gpu_guard g = { 0 };
	struct hakios_board wrong = *b;

	CHECK(!alioth_gpu_guard_step(&g, b, 0, 0, NULL));
	CHECK(!alioth_gpu_guard_step(&g, b, 6, 0, NULL));
	CHECK(!alioth_gpu_guard_step(&g, NULL, 3, 0, NULL));
	wrong.gpu.chip_id++;
	CHECK(!alioth_gpu_guard_step(&g, &wrong, 3, 0, NULL));
	wrong = *b;
	wrong.gpu.speeds_khz[0] = 370000;
	CHECK(!alioth_gpu_guard_step(&g, &wrong, 3, 0, NULL));
	wrong = *b;
	wrong.gpu.speeds_khz[2] = wrong.gpu.speeds_khz[1];
	CHECK(!alioth_gpu_guard_step(&g, &wrong, 3, 0, NULL));
	wrong = *b;
	wrong.gpu.speed_count = 255;
	CHECK(!alioth_gpu_guard_step(&g, &wrong, 3, 0, NULL));
	CHECK(g.ceiling == 0);

	for (unsigned level = 1; level <= b->gpu.speed_count; level++) {
		g = (struct alioth_gpu_guard){ 0 };
		CHECK(alioth_gpu_guard_step(&g, b, level, 0, NULL) == (level > 1) && g.ceiling == 1);
		for (unsigned side = 0; side < 2; side++) {
			for (int t = TH_PLAUSIBLE_LOW; t <= TH_PLAUSIBLE_HIGH; t++) {
				struct alioth_gpu_sample s = { 0, { 250, 250 }, 3 };
				unsigned expected = t >= 950 ? 1 : (t >= 700 && level > 1 ? level - 1 : level);

				g = (struct alioth_gpu_guard){ 0 };
				s.tenths[side] = t;
				CHECK(alioth_gpu_guard_step(&g, b, level, 0, &s) == (expected < level));
				CHECK(g.ceiling == expected && b->gpu.speeds_khz[g.ceiling - 1] <= b->gpu.speeds_khz[level - 1]);
			}
		}
	}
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
	if (!b || b->gpu.speed_count != 5 || b->gpu.speeds_khz[0] != 305000) {
		fprintf(stderr, "missing alioth five-level GPU table with a 305 MHz floor\n");
		return 1;
	}
	sequence(b);
	blind(b);
	boundaries(b);
	printf("alioth_gpu_guard_test: %u checks, %u failed\n", checks, failures);
	return failures != 0;
}
