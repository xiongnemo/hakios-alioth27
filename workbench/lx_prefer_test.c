/* Synthetic station choices only. Never read or print network details. */
#include <stdio.h>
#include "../kernel/lx/src/lx_prefer.h"

static unsigned checks, failures;
#define CHECK(test) do { checks++; if (!(test)) { failures++; fprintf(stderr, "FAIL line %u\n", (unsigned)__LINE__); } } while (0)

struct candidate {
	uint8_t key[6], name[3];
	unsigned length, frequency;
	int signal;
};

/* The same synthetic byte names include an embedded zero. */
static const struct candidate heard[] = {
	{ { 1 }, { 3, 0, 5 }, 3, 2412, -25 },
	{ { 2 }, { 3, 0, 5 }, 3, 5180, -38 },
	{ { 3 }, { 3, 0, 6 }, 3, 5200, -10 },
	{ { 4 }, { 3, 0, 5 }, 1, 5200, -10 },
	{ { 5 }, { 3, 0, 5 }, 3, 5240, -54 },
	{ { 6 }, { 3, 0, 5 }, 3, 2462, -42 },
	{ { 7 }, { 3, 0, 5 }, 3, 2437, -67 }
};
static const uint8_t any[6];

static int
choose(const struct lx_preference *p, const uint8_t *pin, unsigned count)
{
	int best = -1;
	for (unsigned i = 0; i < count; ++i) {
		const struct candidate *c = &heard[i];
		if (!lx_prefer_match(p, heard[0].name, heard[0].length, pin, c->name, c->length, c->key)) continue;
		if (best < 0 || lx_prefer_score(p, c->frequency, c->signal) >
		    lx_prefer_score(p, heard[best].frequency, heard[best].signal)) {
			best = (int)i;
		}
	}
	return best;
}

static void
selection(void)
{
	enum { COUNT = sizeof(heard) / sizeof(heard[0]) };
	struct lx_preference p = { 0 };
	CHECK(!lx_prefer_enabled(false, 1, any));
	CHECK(!lx_prefer_enabled(true, 0, any));
	CHECK(!lx_prefer_enabled(true, 2, any));
	CHECK(!lx_prefer_enabled(true, 1, heard[0].key));
	CHECK(choose(&p, any, COUNT) == 0);
	CHECK(!lx_prefer_skip(&p, ANSWER_ASSOC_REFUSED, heard[0].key));
	p.enabled = lx_prefer_enabled(true, 1, any);
	CHECK(p.enabled && choose(&p, any, COUNT) == 1);
	CHECK(choose(&p, heard[0].key, COUNT) == 0);
	CHECK(choose(&p, heard[2].key, COUNT) == -1);
	CHECK(choose(&p, heard[3].key, COUNT) == -1);
	CHECK(choose(&p, heard[6].key, COUNT) == 6);
	CHECK(!lx_prefer_match(&p, any, 0, any, any, 0, any));
	CHECK(lx_prefer_score(&p, 4899, -60) == -60);
	CHECK(lx_prefer_score(&p, 4900, -60) == -45);
	CHECK(lx_prefer_score(&p, 5825, -60) == -45);
	CHECK(lx_prefer_score(&p, 5955, -60) == -60);
	for (int weak = -110; weak <= -20; weak++) {
		int base = lx_prefer_score(&p, 2437, weak);
		CHECK(base == weak);
		CHECK(lx_prefer_score(&p, 5180, weak - 14) > base);
		CHECK(lx_prefer_score(&p, 5180, weak - 15) == base);
		CHECK(lx_prefer_score(&p, 5180, weak - 16) < base);
	}
}

static void
fallback(void)
{
	enum { COUNT = sizeof(heard) / sizeof(heard[0]) };
	struct lx_preference p = { .enabled = true };
	/* Only an explicit association response may exclude an access point.
	 * Other join failures supply no association refusal. */
	const int terminal[] = { ANSWER_NONE, ANSWER_REFUSED, ANSWER_AUTHENTICATED, ANSWER_ASSOCIATED, ANSWER_GONE };
	for (unsigned i = 0; i < sizeof(terminal) / sizeof(terminal[0]); ++i) {
		CHECK(!lx_prefer_skip(&p, terminal[i], heard[1].key));
		CHECK(!p.skipped && choose(&p, any, COUNT) == 1);
	}
	const int order[] = { 1, 0, 4, 5 };
	for (unsigned n = 0; n < 3; ++n) {
		CHECK(choose(&p, any, COUNT) == order[n]);
		CHECK(lx_prefer_skip(&p, ANSWER_ASSOC_REFUSED, heard[order[n]].key));
		CHECK(!lx_prefer_skip(&p, ANSWER_ASSOC_REFUSED, heard[order[n]].key));
		CHECK(p.skipped == n + 1);
		CHECK(choose(&p, any, COUNT) == order[n + 1]);
		if (n == 1) CHECK(choose(&p, any, 4) == -1);  /* only other names left */
	}
	CHECK(!lx_prefer_skip(&p, ANSWER_ASSOC_REFUSED, heard[order[3]].key));
	CHECK(p.skipped == 3);
	p = (struct lx_preference){ .enabled = true };
	CHECK(choose(&p, any, COUNT) == 1);
}

int
main(void)
{
	selection();
	fallback();
	printf("lx_prefer_test: %u checks, %u failed\n", checks, failures);
	return failures != 0;
}
