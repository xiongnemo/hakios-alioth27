/*
 * The rings and packets of the SM8250's video unit (drivers/board/venus_hfi.h) against a reader and a writer written here
 * from Linux's hfi_venus.c: the region as the firmware expects it, a packet that wraps at every word, a ring that is never
 * filled whole, and everything the firmware could write there that is not true -- indices past the ring, packets longer than
 * what is there, shorter than a packet, not of whole words -- refused without a word read past the end.
 *
 *   venus_hfi_test SCENARIO
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board/venus_hfi.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

static uint32_t *region;                        /* exactly as long as it is: the sanitizers see a word past it */
static uint32_t *message;                       /* ... and so is this */
#define TABLE ((struct hfi_table *)region)
#define RING(q) (&TABLE->ring[q])
#define WORDS(q) ((uint32_t *)((uint8_t *)region + sizeof(struct hfi_table)) + (q) * HFI_RING_WORDS)
#define AT 0x25800000u

static void
fresh(void)
{
	free(region);
	region = calloc(1, HFI_REGION_BYTES);
	if (message == NULL) {
		message = malloc(HFI_MOST_WORDS * 4);
	}
	hfi_region_make(region, AT);
}

/* The firmware's side, as Linux describes it: a packet written word by word, its index moved after it. */
static void
firmware_says(unsigned q, const uint32_t *packet, uint32_t words)
{
	uint32_t at = RING(q)->write;

	for (uint32_t i = 0; i < words; i++) {
		WORDS(q)[at] = packet[i];
		at = (at + 1) % HFI_RING_WORDS;
	}
	RING(q)->write = at;
}

static uint32_t
firmware_reads(uint32_t *packet)
{
	uint32_t at = RING(HFI_COMMANDS)->read, words;

	if (at == RING(HFI_COMMANDS)->write) {
		return 0;
	}
	words = WORDS(HFI_COMMANDS)[at] / 4;
	for (uint32_t i = 0; i < words && i < 64; i++) {
		packet[i] = WORDS(HFI_COMMANDS)[at];
		at = (at + 1) % HFI_RING_WORDS;
	}
	RING(HFI_COMMANDS)->read = at;
	return words;
}

/* hfi_venus.c: venus_interface_queues_init(), venus_set_qhdr_defaults(); the region whole megabytes to the unit */
static void
layout(void)
{
	fresh();
	CHECK(HFI_RING_BYTES == 819200 && HFI_TABLE_AND_RINGS == 2461696 && HFI_REGION_BYTES == 2465792 && HFI_REGION_SAID == 3u << 20,
	    "%u %u %u %#x", HFI_RING_BYTES, HFI_TABLE_AND_RINGS, HFI_REGION_BYTES, HFI_REGION_SAID);
	CHECK(region[0] == 0 && region[1] == 192 && region[2] == 24 && region[3] == 56 && region[4] == 3 && region[5] == 3, "the table");
	for (unsigned q = 0; q < 3; q++) {
		const uint32_t *h = region + 6 + 14 * q;
		const uint32_t want[14] = { 1, AT + 192 + q * 819200, 0x01010000 | q, 204800, 0, 0, 1, 1, q != 2, 0, 0, 0, 0, 0 };

		for (unsigned w = 0; w < 14; w++) {
			CHECK(h[w] == want[w], "ring %u, word %u: %#x and not %#x", q, w, h[w], want[w]);
		}
	}
	CHECK(region[2461696 / 4] == 4096, "the crash page's size");
}

/* A packet of ours, at every place where its end wraps: whole, and nothing beside it touched. */
static void
wraps(void)
{
	struct hfi_packet p;
	uint32_t got[64];

	for (uint32_t back = 1; back <= 8; back++) {
		fresh();
		RING(HFI_COMMANDS)->read = RING(HFI_COMMANDS)->write = HFI_RING_WORDS - back;
		memset(WORDS(HFI_COMMANDS), 0xee, 64);
		WORDS(HFI_COMMANDS)[HFI_RING_WORDS - back - 1] = 0xeeeeeeee;
		hfi_sys_debug(&p, 0x18);
		CHECK(hfi_send(region, &p) == HFI_SENT, "sent");
		CHECK(firmware_reads(got) == 6 && got[0] == 24 && got[1] == 0x10005 && got[2] == 1 && got[3] == 1 && got[4] == 0x18 && got[5] == 1,
		    "%u words before the end: %#x %#x", back, got[0], got[1]);
		CHECK(WORDS(HFI_COMMANDS)[HFI_RING_WORDS - back - 1] == 0xeeeeeeee, "the word before it");
		CHECK(WORDS(HFI_COMMANDS)[back >= 6 ? 0 : 6 - back] == 0xeeeeeeee, "the word after it");
		CHECK(WORDS(HFI_MESSAGES)[0] == 0, "the next ring");
	}
	/* and its messages, the same */
	for (uint32_t back = 1; back <= 8; back++) {
		const uint32_t said[5] = { 20, 0x20001, 0, 7, 0x1234 };
		bool room;

		fresh();
		RING(HFI_MESSAGES)->read = RING(HFI_MESSAGES)->write = HFI_RING_WORDS - back;
		firmware_says(HFI_MESSAGES, said, 5);
		CHECK(hfi_take(region, HFI_MESSAGES, message, &room) == 5 && memcmp(message, said, 20) == 0 && !room, "%u before the end", back);
		CHECK(RING(HFI_MESSAGES)->read == RING(HFI_MESSAGES)->write, "read to its end");
		CHECK(hfi_take(region, HFI_MESSAGES, message, &room) == 0, "no more");
	}
}

/* Linux's venus and the phone's kernel never fill a ring to the last word: full would look empty. */
static void
full(void)
{
	struct hfi_packet p;
	unsigned sent = 0;
	uint32_t got[64];

	fresh();
	RING(HFI_COMMANDS)->read = RING(HFI_COMMANDS)->write = 5;
	hfi_sys_init(&p);
	while (sent < HFI_RING_WORDS && hfi_send(region, &p) == HFI_SENT) {
		sent++;
		hfi_sys_init(&p);
	}
	CHECK(sent == (HFI_RING_WORDS - 1) / 3, "%u packets of three words", sent);
	CHECK(RING(HFI_COMMANDS)->write != RING(HFI_COMMANDS)->read, "full, and not empty");
	CHECK(RING(HFI_COMMANDS)->write_request == 1, "we wait for room");
	CHECK(firmware_reads(got) == 3, "one is read");
	CHECK(hfi_send(region, &p) == HFI_SENT && RING(HFI_COMMANDS)->write_request == 0, "and one goes");
	while (firmware_reads(got) == 3 && got[0] == 12 && got[1] == 0x10001 && got[2] == 1) {
		sent--;
	}
	CHECK(sent == 0, "every one of them whole: %u are not", sent);
}

/* What the firmware writes is not believed. */
static void
lies(void)
{
	static const struct { uint32_t read, write, bytes; const char *what; } lie[] = {
		{ 0, 4, 0, "no length" }, { 0, 4, 4, "a length and no type" }, { 0, 4, 20, "longer than what is there" }, { 0, 4, 14, "no whole words" },
		{ 0, 4, 0xfffffff0, "four gigabytes" }, { 0, HFI_RING_WORDS, 16, "an index at the end" }, { HFI_RING_WORDS, 4, 16, "a read past the end" },
		{ 0, 0xffffffff, 16, "an index that is none" }, { 10, 5000, 12 * 1024 + 4, "longer than any" }, { HFI_RING_WORDS - 2, 1, 16, "longer, around the end" },
	};
	struct hfi_packet p;
	bool room;

	for (unsigned i = 0; i < sizeof(lie) / sizeof(lie[0]); i++) {
		fresh();
		RING(HFI_MESSAGES)->read = lie[i].read;
		RING(HFI_MESSAGES)->write = lie[i].write;
		if (lie[i].read < HFI_RING_WORDS) {
			WORDS(HFI_MESSAGES)[lie[i].read] = lie[i].bytes;
		}
		CHECK(hfi_take(region, HFI_MESSAGES, message, &room) == -1, "%s", lie[i].what);
	}
	for (unsigned i = 0; i < 2; i++) {
		fresh();
		*(i ? &RING(HFI_COMMANDS)->read : &RING(HFI_COMMANDS)->write) = HFI_RING_WORDS + i;
		hfi_sys_init(&p);
		CHECK(hfi_send(region, &p) == HFI_BROKEN, "its own index");
	}
	/* the longest there may be, and it wants room */
	fresh();
	uint32_t *longest = calloc(HFI_MOST_WORDS, 4);
	longest[0] = HFI_MOST_WORDS * 4;
	longest[1] = 0x20001;
	longest[HFI_MOST_WORDS - 1] = 0xabcd;
	firmware_says(HFI_MESSAGES, longest, HFI_MOST_WORDS);
	RING(HFI_MESSAGES)->write_request = 1;
	CHECK(hfi_take(region, HFI_MESSAGES, message, &room) == (int)HFI_MOST_WORDS && message[HFI_MOST_WORDS - 1] == 0xabcd && room, "the longest");
	free(longest);
	/* a packet of ours that does not fit in one is not sent cut short */
	hfi_begin(&p, 0x11001);
	for (unsigned i = 0; i < 100; i++) {
		hfi_add(&p, i);
	}
	CHECK(hfi_send(region, &p) == HFI_BROKEN, "too long for a packet");
}

/* Two messages: the first is taken alone, and we ask to be told of more only when the ring is empty. */
static void
requests(void)
{
	const uint32_t said[3] = { 12, 0x20001, 0 };
	bool room;

	fresh();
	firmware_says(HFI_MESSAGES, said, 3);
	firmware_says(HFI_MESSAGES, said, 3);
	CHECK(hfi_take(region, HFI_MESSAGES, message, &room) == 3 && RING(HFI_MESSAGES)->read_request == 0, "one more is there");
	CHECK(hfi_take(region, HFI_MESSAGES, message, &room) == 3 && RING(HFI_MESSAGES)->read_request == 1, "none is");
	firmware_says(HFI_DEBUG, said, 3);
	CHECK(hfi_take(region, HFI_DEBUG, message, &room) == 3 && RING(HFI_DEBUG)->read_request == 0, "its text is never asked for");
	CHECK(hfi_take(region, HFI_DEBUG, message, &room) == 0 && RING(HFI_DEBUG)->read_request == 0, "nor when empty");
}

/* hfi_cmds.c: pkt_sys_init(), pkt_sys_image_version(), pkt_sys_debug_config() */
static void
packets(void)
{
	struct hfi_packet p;
	uint32_t got[64];

	fresh();
	hfi_sys_init(&p);
	CHECK(hfi_send(region, &p) == HFI_SENT && firmware_reads(got) == 3 && got[0] == 12 && got[1] == 0x10001 && got[2] == 1, "SYS_INIT");
	hfi_sys_version(&p);
	CHECK(hfi_send(region, &p) == HFI_SENT && firmware_reads(got) == 4 && got[0] == 16 && got[1] == 0x10006 && got[2] == 1 && got[3] == 6, "version");
	hfi_sys_debug(&p, 0x18);
	CHECK(hfi_send(region, &p) == HFI_SENT && firmware_reads(got) == 6 && got[0] == 24 && got[1] == 0x10005 && got[3] == 1 && got[4] == 0x18 &&
	    got[5] == 1, "debug");
}

/* The properties, by the structures of Linux's hfi_helper.h; one unknown, one too long: where the reading ends is said. */
static void
abilities(void)
{
	uint32_t good[] = {
		0x1009, 0x6012, 0x2002, 0x1010, 16,
		0x100e, 0x2002, 1,
		0x1007, 5, 1, 128, 8192, 1, 2, 128, 8192, 1, 3, 64, 138240, 1, 4, 64, 7833600, 1, 8, 1, 160000000, 1,
		0x1006, 2, 1, 0x8000, 4, 0x8000,
		0x1004, 1, 2, 2, 2, 128, 8192, 32, 256, 128, 8192, 16, 256, 0x8002, 1, 128, 8192, 32, 4096,
		0x20100b, 1, 2, 0x1000001, 0x1000003, 0x1008, 3, 0x1001, 0x1003, 0x2001, 0x100a, 0x11, 0x100d, 512,
		0x100e, 0x2000, 2, 0x1007, 1, 1, 128, 4096, 1,
	};
	const uint32_t n = sizeof(good) / 4;
	struct hfi_abilities a;

	CHECK(hfi_read_abilities(good, n, &a) && a.strange_at == ~0u, "all of it: word %u is %#x", a.strange_at, a.strange);
	CHECK(a.blocks == 12 && a.decoded == 0x6012 && a.encoded == 0x2002 && a.sessions == 16, "%u properties, %#x %#x %u", a.blocks, a.decoded,
	    a.encoded, a.sessions);
	for (unsigned c = 0; c < 2; c++) {
		CHECK(a.most[c][1] == 8192 && a.most[c][2] == 8192 && a.most[c][3] == 138240 && a.most[c][4] == 7833600, "encoder %u: %u (a decoder's "
		    "are not its)", c, a.most[c][1]);
	}
	good[5] = 0x1099;
	CHECK(hfi_read_abilities(good, n, &a) && a.strange_at == 5 && a.strange == 0x1099 && a.blocks == 2 && a.encoded == 0x2002, "one unknown");
	good[5] = 0x100e;
	for (uint32_t cut = 0; cut < n; cut++) {        /* (every end there could be, in memory that ends there) */
		uint32_t *part = malloc(cut * 4 + 1);

		memcpy(part, good, cut * 4);
		(void)hfi_read_abilities(part, cut, &a);
		CHECK(a.strange_at == ~0u || a.strange_at < cut, "cut at %u", cut);
		free(part);
	}
	uint32_t liar[] = { 0x1007, 0x40000000, 1, 2, 3, 4 }, planes[] = { 0x1004, 1, 0xffffffff, 2, 5, 1, 2, 3, 4 };
	CHECK(!hfi_read_abilities(liar, 6, &a) && a.strange_at == 0, "a count that overflows");
	CHECK(!hfi_read_abilities(planes, 9, &a) && a.strange_at == 0, "five planes");
	CHECK(!hfi_read_abilities(liar, 0, &a) && a.strange_at == ~0u, "nothing at all");
}

static void
text(void)
{
	static const char version[] = "14:VIDEO.VPU.1.0-00099-PROD-1\0\0\0:PROD\0\x01\xff\n  end  ";
	char out[64], small[8];

	CHECK(!strcmp(hfi_text(out, sizeof(out), version, sizeof(version)), "14:VIDEO.VPU.1.0-00099-PROD-1 :PROD end"), "\"%s\"", out);
	CHECK(!strcmp(hfi_text(small, sizeof(small), version, sizeof(version)), "14:VIDE"), "\"%s\"", small);
	CHECK(!strcmp(hfi_text(out, sizeof(out), "\0\0\0", 3), ""), "\"%s\"", out);
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "layout", layout }, { "wraps", wraps }, { "full", full }, { "lies", lies }, { "requests", requests }, { "packets", packets },
		{ "abilities", abilities }, { "text", text },
	};

	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (argc < 2) {
			printf("%s\n", scenarios[i].name);
		} else if (!strcmp(argv[1], scenarios[i].name)) {
			scenarios[i].run();
			printf("venus_hfi %s: %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures != 0;
		}
	}
	return argc >= 2;
}
