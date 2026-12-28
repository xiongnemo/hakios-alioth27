/* The handshake's first message, come before the driver knows of the association (kernel/lx/src/lx_early.h). */
#include <stdio.h>
#include "../kernel/lx/src/lx_early.h"

static unsigned checks, failures;
#define CHECK(test) do { checks++; if (!(test)) { failures++; fprintf(stderr, "FAIL line %u\n", (unsigned)__LINE__); } } while (0)

static struct lx_early early;
static uint8_t frame[sizeof(early.frame) + 1], out[sizeof(early.frame)];

static unsigned
made(uint8_t with, unsigned length)
{
	memset(frame, with, sizeof(frame));
	return length;
}

int
main(void)
{
	/* left alone until the driver knows, whatever came; answered as they come after that */
	lx_early_start(&early, LX_EARLY_LEAVE);
	CHECK(lx_early_message(&early, frame, made(1, 113)));
	CHECK(lx_early_message(&early, frame, made(2, 135)));
	CHECK(early.came == 2);
	CHECK(lx_early_take(&early, out) == 0);
	CHECK(!lx_early_message(&early, frame, made(3, 113)));
	CHECK(early.came == 2);

	/* kept: the last one is the one that counts */
	lx_early_start(&early, LX_EARLY_KEEP);
	CHECK(early.came == 0);
	CHECK(lx_early_message(&early, frame, made(1, 113)));
	CHECK(lx_early_message(&early, frame, made(2, 135)));
	CHECK(lx_early_take(&early, out) == 135 && out[0] == 2 && out[134] == 2);
	/* one that comes while that is being answered waits for the next look */
	CHECK(lx_early_message(&early, frame, made(3, 113)));
	CHECK(lx_early_take(&early, out) == 113 && out[0] == 3);
	CHECK(lx_early_take(&early, out) == 0);
	CHECK(!lx_early_message(&early, frame, made(4, 113)));
	CHECK(lx_early_take(&early, out) == 0 && out[0] == 3);

	/* the access point had not begun yet: nothing is held up */
	lx_early_start(&early, LX_EARLY_KEEP);
	CHECK(lx_early_take(&early, out) == 0);
	CHECK(!lx_early_message(&early, frame, made(5, 113)));

	/* the next join starts afresh, with nothing of the one before in it */
	lx_early_start(&early, LX_EARLY_KEEP);
	CHECK(lx_early_message(&early, frame, made(6, 113)));
	lx_early_start(&early, LX_EARLY_KEEP);
	CHECK(lx_early_take(&early, out) == 0);

	/* one too long to be message 1 is neither answered nor taken for one, and leaves the one kept */
	lx_early_start(&early, LX_EARLY_KEEP);
	CHECK(lx_early_message(&early, frame, made(7, sizeof(early.frame))));
	CHECK(lx_early_message(&early, frame, made(8, sizeof(early.frame) + 1)));
	CHECK(lx_early_take(&early, out) == sizeof(early.frame) && out[0] == 7);

	/* as before, and any number that is none of the three */
	for (unsigned mode = 0; mode < 5; mode += 3) {
		lx_early_start(&early, mode);
		CHECK(!lx_early_message(&early, frame, made(9, 113)));
		CHECK(lx_early_take(&early, out) == 0);
	}

	printf("lx_early_test: %u checks, %u failed\n", checks, failures);
	return failures != 0;
}
