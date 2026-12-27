/* The handshake's message that comes before the driver knows of the association (kernel/lx/src/lx_held.h). */
#include <stdio.h>
#include "../kernel/lx/src/lx_held.h"

static unsigned checks, failures;
#define CHECK(test) do { checks++; if (!(test)) { failures++; fprintf(stderr, "FAIL line %u\n", (unsigned)__LINE__); } } while (0)

static struct lx_held held;
static uint8_t frame[sizeof(held.frame) + 1], out[sizeof(held.frame)];

static unsigned
made(uint8_t with, unsigned length)
{
	memset(frame, with, sizeof(frame));
	return length;
}

int
main(void)
{
	/* early: kept, not answered, and the last one is the one that counts */
	lx_held_start(&held, true);
	CHECK(lx_held_keep(&held, frame, made(1, 113)));
	CHECK(lx_held_keep(&held, frame, made(2, 135)));
	CHECK(lx_held_take(&held, out) == 135 && out[0] == 2 && out[134] == 2);
	/* one that comes while that is being answered waits for the next look */
	CHECK(lx_held_keep(&held, frame, made(3, 113)));
	CHECK(lx_held_take(&held, out) == 113 && out[0] == 3);
	/* none left: from here messages are answered as they come */
	CHECK(lx_held_take(&held, out) == 0);
	CHECK(!lx_held_keep(&held, frame, made(4, 113)));
	CHECK(lx_held_take(&held, out) == 0 && out[0] == 3);

	/* the access point had not begun yet: nothing is held up */
	lx_held_start(&held, true);
	CHECK(lx_held_take(&held, out) == 0);
	CHECK(!lx_held_keep(&held, frame, made(5, 113)));

	/* the next join starts afresh, with nothing of the one before in it */
	lx_held_start(&held, true);
	CHECK(lx_held_keep(&held, frame, made(6, 113)));
	lx_held_start(&held, true);
	CHECK(lx_held_take(&held, out) == 0);

	/* one too long to be message 1 is neither answered nor taken for one, and leaves the one kept */
	lx_held_start(&held, true);
	CHECK(lx_held_keep(&held, frame, made(7, sizeof(held.frame))));
	CHECK(lx_held_keep(&held, frame, made(8, sizeof(held.frame) + 1)));
	CHECK(lx_held_take(&held, out) == sizeof(held.frame) && out[0] == 7);

	/* switched off: as before */
	lx_held_start(&held, false);
	CHECK(!lx_held_keep(&held, frame, made(9, 113)));
	CHECK(lx_held_take(&held, out) == 0);

	printf("lx_held_test: %u checks, %u failed\n", checks, failures);
	return failures != 0;
}
