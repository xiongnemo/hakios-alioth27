/*
 * Where the loader puts a download over USB, and how much it lets come (arch/arm64/boot/src/download.c), compiled
 * as it is into a host program. The host says the size; the loader writes it into its own memory as it
 * arrives. So every combination of the commands before it has to come out inside the place it names --
 * above all after "oem ramdisk patch", whose image may have gone in the meantime.
 *
 *   loader_download_test SCENARIO
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "src/conventions.h"
#include "src/download.c"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

#define AREA            (RESIDENT_RD_OFFSET + RESIDENT_RD_RESERVE)
#define WINDOW          (AREA + 0x40000000ull)          /* a window with 1 GiB for the resident image */

/* the payload's area: its own size, whatever the window */
static void
payload(void)
{
	uint64_t before = 9, room = 0;

	CHECK(download_room(0, 0, 0, 0, 0, &before, &room) == NULL && before == 0 && room == PAYLOAD_MAX_SIZE - 0x100000, "%llx",
	    (unsigned long long)room);
	CHECK(download_room(0, 1, 5, 7, WINDOW, &before, &room) == NULL && before == 0 && room == PAYLOAD_MAX_SIZE - 0x100000,
	    "an append or a patch asked for does not change it");
}

/* the resident image: from the start of its area, or after what it holds */
static void
resident(void)
{
	uint64_t before = 9, room = 0;

	CHECK(download_room(1, 0, 0, 0x1000, WINDOW, &before, &room) == NULL && before == 0 && room == 0x40000000ull, "a new image: the whole area");
	CHECK(download_room(1, 1, 0, 0x1000, WINDOW, &before, &room) == NULL && before == 0x1000 && room == 0x40000000ull - 0x1000,
	    "appended: after the 0x1000 there, the rest of the area");
	CHECK(download_room(1, 1, 0, 0x40000000ull, WINDOW, &before, &room) != NULL, "appended to an image that fills the area: no room");
	CHECK(download_room(1, 1, 0, ~0ull, WINDOW, &before, &room) != NULL, "appended to an image larger than the area: no room");
	CHECK(download_room(1, 0, 0, 0, AREA, &before, &room) != NULL && room == 0, "a window no larger than what the kernel keeps: none");
	CHECK(download_room(1, 0, 0, 0, 0x1000, &before, &room) != NULL && room == 0, "a window smaller than that: none, not a wrapped size");
}

/* a patch: inside the image there is, from where it was asked for */
static void
patch(void)
{
	uint64_t before = 9, room = 0;

	CHECK(download_room(2, 0, 0x100, 0x1000, WINDOW, &before, &room) == NULL && before == 0x100 && room == 0xf00, "the rest of the image");
	CHECK(download_room(2, 0, 0xfff, 0x1000, WINDOW, &before, &room) == NULL && room == 1, "its last byte");
	CHECK(download_room(2, 0, 0x1000, 0x1000, WINDOW, &before, &room) != NULL && room == 0, "at its end: nothing");
	/* "oem ramdisk patch 100", then "oem ramdisk none": the image is gone, the patch must not wrap to everything */
	CHECK(download_room(2, 0, 0x100, 0, WINDOW, &before, &room) != NULL && room == 0, "with no image: refused, no room");
	/* ... or a smaller image read since ("oem dsu") */
	CHECK(download_room(2, 0, 0x2000, 0x1000, WINDOW, &before, &room) != NULL && room == 0, "past a smaller image: refused");
	CHECK(download_room(2, 0, ~0ull, 0x1000, WINDOW, &before, &room) != NULL, "an offset near 2^64: refused");
}

/* how a download goes, said: a line each 256 MB of the way and none at its end (which has its own), the rate */
static void
progress(void)
{
	const uint64_t mb = 1ull << 20, freq = 19200000;       /* (the phone's counter: 19.2 MHz) */
	uint64_t total = 3993 * mb, said = 0;
	unsigned lines = 0;

	for (uint64_t got = mb; got <= total; got += mb) {
		lines += download_step(got, total, &said);
	}
	CHECK(lines == 15 && said == 3840 * mb, "3993 MB a MB at a time: at 256, 512, ... 3840 MB, 15, not %u", lines);
	said = 0, lines = 0;
	for (uint64_t got = 0; got < total;) {
		got = got + 3 * mb + 12345 > total ? total : got + 3 * mb + 12345;
		lines += download_step(got, total, &said);
	}
	CHECK(lines == 15, "in pieces that are no divisor of 256 MB: still one line a step, not %u", lines);
	said = 0;
	CHECK(download_step(DOWNLOAD_STEP - 1, total, &said) == 0 && said == 0, "nothing before the first step");
	CHECK(download_step(DOWNLOAD_STEP + 4096, total, &said) == 1 && said == DOWNLOAD_STEP, "said: the step passed");
	CHECK(download_step(2 * DOWNLOAD_STEP - 1, total, &said) == 0, "the next one not before the next step");
	said = 0;
	CHECK(download_step(DOWNLOAD_STEP, DOWNLOAD_STEP, &said) == 0, "not at the end: that has a line of its own");
	CHECK(download_step(DOWNLOAD_SHOWN, DOWNLOAD_SHOWN, &said) == 0, "a small download: no step at all");
	CHECK(download_rate(1024 * mb, 40 * freq, freq) == 25, "1 GB in 40 s: 25 MB/s, not %llu",
	    (unsigned long long)download_rate(1024 * mb, 40 * freq, freq));
	CHECK(download_rate(3993 * mb, 160 * freq, freq) == 24, "3993 MB in 160 s: 24 MB/s");
	CHECK(download_rate(mb, 0, freq) == 0, "no time gone yet: 0, not a division by it");
	CHECK(download_rate(mb, 100, 0) == 0 && download_ms(100, 999) == 0, "a counter with no frequency: 0");
	CHECK(download_ms(freq * 3 / 2, freq) == 1500, "1.5 s");
	CHECK(download_ms(600 * freq, freq) == 600000, "ten minutes, without an overflow");
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "payload", payload }, { "resident", resident }, { "patch", patch }, { "progress", progress },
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
			fprintf(stderr, "%-12s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}
