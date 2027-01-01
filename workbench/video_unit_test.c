/* What the video unit writes turned into what a movie file wants (components/camera/src/video_unit.h): start codes of three and
 * four bytes, parameters apart, delimiters left out, lengths; and that nothing outside what was given is read or written. */
#include <assert.h>
#include <stdio.h>

#include "../components/camera/src/video_unit.h"

static unsigned failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

static void
key_picture(void)
{
	static const uint8_t h264[] = { 0, 0, 0, 1, 0x09, 0x10, 0, 0, 0, 1, 0x67, 0x64, 0, 0x28, 0xac, 0, 0, 1, 0x68, 0xee, 0x3c, 0x80, 0, 0, 0, 1, 0x65, 0x88,
		0, 0, 3, 1, 0x84, 0, 0, 0 };
	static const uint8_t with_lengths[] = { 0, 0, 0, 7, 0x65, 0x88, 0, 0, 3, 1, 0x84 };
	static const uint8_t hevc[] = { 0, 0, 0, 1, 0x40, 1, 0x0c, 0, 0, 0, 1, 0x42, 1, 1, 1, 0, 0, 0, 1, 0x44, 1, 0xc1, 0, 0, 1, 0x4e, 1, 5, 0x80, 0, 0, 1, 0x26, 1, 0xaf };
	static const uint8_t hevc_lengths[] = { 0, 0, 0, 4, 0x4e, 1, 5, 0x80, 0, 0, 0, 3, 0x26, 1, 0xaf };
	uint8_t to[64];
	struct video_parts p;

	CHECK(video_to_lengths(false, h264, sizeof(h264), to, sizeof(to), &p), "H.264");
	CHECK(p.bytes == sizeof(with_lengths) && !memcmp(to, with_lengths, p.bytes) && p.pictures == 1, "%u bytes", p.bytes);
	CHECK(p.parameter[0].bytes == 0 && p.parameter[1].bytes == 5 && p.parameter[1].at == h264 + 10 && p.parameter[2].bytes == 4 && p.parameter[2].at[0] == 0x68,
	    "its parameters: %u, %u", p.parameter[1].bytes, p.parameter[2].bytes);
	CHECK(!video_to_lengths(false, h264, sizeof(h264), to, sizeof(with_lengths) - 1, &p) && video_to_lengths(false, h264, sizeof(h264), to, sizeof(with_lengths), &p),
	    "just enough room, and one byte less");
	CHECK(!video_to_lengths(false, h264, 22, to, sizeof(to), &p) && p.parameter[2].bytes == 4, "parameters alone are no picture");

	CHECK(video_to_lengths(true, hevc, sizeof(hevc), to, sizeof(to), &p), "HEVC");
	CHECK(p.bytes == sizeof(hevc_lengths) && !memcmp(to, hevc_lengths, p.bytes) && p.pictures == 1, "%u bytes", p.bytes);
	CHECK(p.parameter[0].bytes == 3 && p.parameter[1].bytes == 4 && p.parameter[2].bytes == 3, "its three: %u, %u, %u", p.parameter[0].bytes, p.parameter[1].bytes,
	    p.parameter[2].bytes);
}

static void
nothing(void)
{
	static const uint8_t ends[] = { 0, 0, 1 }, zeroes[16] = { 0 }, two[] = { 0, 0, 1, 0, 0, 1, 0x61, 7 };
	uint8_t to[32];
	struct video_parts p;

	CHECK(!video_to_lengths(false, ends, 0, to, 32, &p) && !video_to_lengths(false, ends, 2, to, 32, &p) && !video_to_lengths(false, ends, 3, to, 32, &p) &&
	    !video_to_lengths(true, zeroes, 16, to, 32, &p), "no unit");
	CHECK(video_to_lengths(false, two, sizeof(two), to, 32, &p) && p.bytes == 6, "an empty one before one that is not: %u", p.bytes);
}

/* Units made up and put behind start codes come out as they went in, whatever is in them; and noise reads nothing outside. */
static void
made_up(void)
{
	uint32_t seed = 1;
#define NEXT() (seed = seed * 1103515245u + 12345u, seed >> 16 & 0x7fff)

	for (unsigned round = 0; round < 20000; round++) {
		const bool hevc = round & 1;
		uint8_t want[700], *from = malloc(600), *to;
		uint32_t n = 0, w = 0, pictures = 0, room;
		struct video_parts p;

		for (unsigned units = 1 + NEXT() % 4; units != 0; units--) {
			const uint32_t bytes = 2 + NEXT() % 100;
			const unsigned kind = hevc ? NEXT() % 22 : 1 + NEXT() % 5;
			uint32_t zeroes = 0;

			if (NEXT() & 1) {
				from[n++] = 0;
			}
			from[n++] = 0;
			from[n++] = 0;
			from[n++] = 1;
			want[w++] = 0;
			want[w++] = 0;
			want[w++] = 0;
			want[w++] = (uint8_t)bytes;
			for (uint32_t i = 0; i < bytes; i++) {
				uint8_t b = i == 0 ? (uint8_t)(hevc ? kind << 1 : kind | 0x60) : (uint8_t)(NEXT() % 3 ? NEXT() : 0);

				/* (as a coder writes them: never two zeroes before 0 to 2, and no zero at the end) */
				b = (zeroes >= 2 && b < 3) || (i == bytes - 1 && b == 0) ? 3 : b;
				zeroes = b == 0 ? zeroes + 1 : 0;
				from[n++] = b;
				want[w++] = b;
			}
			pictures++;
		}
		from = realloc(from, n);                /* (the sanitizer sees a look past its end) */
		room = n + 64;
		to = malloc(room);
		CHECK(video_to_lengths(hevc, from, n, to, room, &p) && p.bytes == w && !memcmp(to, want, w) && p.pictures == pictures, "round %u: %u bytes and not %u", round,
		    p.bytes, w);
		for (uint32_t i = 0; i < n; i++) {
			from[i] = (uint8_t)(NEXT() % 4);
		}
		(void)video_to_lengths(hevc, from, n, to, room, &p);
		CHECK(p.bytes <= room, "noise: %u bytes", p.bytes);
		free(from);
		free(to);
	}
}

int
main(void)
{
	key_picture();
	nothing();
	made_up();
	printf("video_unit: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}