/*
 * The SM8250's video unit offered to programs (drivers/board/venus_service.h in venus.c, unchanged), on the model of
 * venus_driver_test.c -- its clocks, TrustZone, SMMU, caches and firmware -- with a firmware that encodes for two sessions at
 * once and pictures that lie in IOSurfaces of several layouts.
 *
 * What a session "encodes" says which picture the unit has seen: the checksum of its lines and columns as they are in memory
 * beneath the caches, reached through the SMMU's tables. So a picture that is not pushed out of the caches, is shown at the
 * wrong place or is somebody else's gives another stream, and a page the unit was not shown, or one that is given back while it
 * is still shown, fails the test.
 *
 *   venus_service_test SCENARIO      one scenario a process
 */
#define VENUS_FOR_PROGRAMS 1
#define SERVICE_REST_S 1u
#define ARENA (400u << 20)
#define main steps_main
#include "venus_driver_test.c"
#undef main

#pragma GCC diagnostic ignored "-Wunused-function"

/* ---- the unit's sight of our memory ------------------------------------------------------------------------- */

/* whether any of the unit's addresses leads to a page of this memory */
static bool
unit_has(vm_offset_t address, vm_size_t size)
{
	const uint8_t *from = beneath + (address - (vm_offset_t)arena);
	static uint32_t was[0x40000];
	bool has = false;

	memcpy(was, smmu_words, sizeof(was));           /* (a look of the test's is no refusal) */
	for (uint32_t at = 0x25800000; at < 0x25800000 + space.bytes && space.on && !has; at += 4096) {
		const uint8_t *page = unit_sees(at);

		has = page != NULL && page >= from && page < from + size;
	}
	memcpy(smmu_words, was, sizeof(was));
	return has;
}

/* ---- surfaces ----------------------------------------------------------------------------------------------- */

static struct surface {
	vm_offset_t memory;
	vm_size_t size;
	struct hakios_video_shape shape;
	int holds;
	bool refused;
} surface[8];

void *
hakios_video_hold(uint32_t sid, struct hakios_video_shape *to)
{
	if (sid == 0 || sid > 8 || surface[sid - 1].memory == 0 || surface[sid - 1].refused) {
		return NULL;
	}
	surface[sid - 1].holds++;
	*to = surface[sid - 1].shape;
	return &surface[sid - 1];
}

void
hakios_video_drop(void *held)
{
	struct surface *s = held;

	CHECK(s >= surface && s < surface + 8 && s->holds > 0, "a surface that is held");
	CHECK(!firmware_can_write() || s->holds > 1 || !unit_has(s->memory, s->size), "a surface let go while the unit still sees it");
	s->holds--;
}

/* Its planes at `light' and `colour' into its memory. */
static uint32_t
make_surface(uint32_t width, uint32_t height, uint32_t stride, uint32_t light, uint32_t colour)
{
	unsigned i = 0;

	while (surface[i].memory != 0) {
		i++;
	}
	surface[i].size = round_page(MAX(colour + stride * height / 2, light + stride * height) + PAGE_SIZE);
	CHECK(test_contig(NULL, &surface[i].memory, surface[i].size, 0, 0, 0, 0, 0) == KERN_SUCCESS, "a surface's memory");
	surface[i].shape = (struct hakios_video_shape){ width, height, { { surface[i].memory + light, stride, height }, { surface[i].memory + colour, stride, height / 2 } } };
	return i + 1;
}

static void
surfaces_back(void)
{
	for (unsigned i = 0; i < 8; i++) {
		CHECK(surface[i].holds == 0, "surface %u is held %d times", i + 1, surface[i].holds);
		if (surface[i].memory != 0) {
			kmem_free(NULL, surface[i].memory, surface[i].size);
			surface[i].memory = 0;
		}
	}
}

/* A picture drawn into it, by the processor; its checksum as the unit should see it. */
static uint32_t
draw(uint32_t sid, uint32_t seed)
{
	const struct hakios_video_shape *p = &surface[sid - 1].shape;
	uint32_t crc = 0;

	for (unsigned i = 0; i < 2; i++) {
		for (uint32_t y = 0; y < p->plane[i].lines; y++) {
			uint8_t *line = (uint8_t *)p->plane[i].at + y * p->plane[i].stride;

			for (uint32_t x = 0; x < p->width; x++) {
				line[x] = (uint8_t)((seed = seed * 1103515245 + 12345) >> 16);
			}
			crc = crc32(crc, line, p->width);
		}
	}
	return crc;
}

/* ---- the firmware's two sessions ------------------------------------------------------------------------------ */

static struct fw_session {
	uint32_t id, state, codec, width, height, stride, lines, buffers, freed, bitrate, keys;
	struct { uint32_t at, bytes, tag; } room[8];
	struct { uint32_t at, bytes, tag, high, low; bool key; } picture[8];
	unsigned rooms, pictures, encoded;
	bool key_next, end_next, ended;
} fw_session[4];
static unsigned fw_sessions;
static struct { bool holds, breaks, silent, crashes, aborts_not, drops, refuses, foreign_room; unsigned after; } programs_fw;  /* ... and what goes wrong with them */

static struct fw_session *
fw_session_of(uint32_t id)
{
	for (unsigned i = 0; i < 4; i++) {
		if (fw_session[i].id == id && id != 0) {
			return &fw_session[i];
		}
	}
	return NULL;
}

/* One picture of those that wait, encoded, if there is a room. */
static void
fw_encode_one(struct fw_session *s)
{
	uint8_t out[1200];
	uint32_t crc = 0, bytes;
	const bool key = s->encoded == 0 || s->picture[0].key || (s->keys != 0 && s->encoded % s->keys == 0);

	for (uint32_t y = 0; y < s->height + s->height / 2; y++) {
		const uint32_t from = s->picture[0].at + (y < s->height ? y : s->lines + y - s->height) * s->stride;

		for (uint32_t x = 0; x < s->width; ) {
			const uint32_t n = s->width - x < 4096 - ((from + x) & 4095) ? s->width - x : 4096 - ((from + x) & 4095);
			const uint8_t *page = unit_sees(from + x);

			CHECK(page != NULL, "the picture's line %u is not there", y);
			if (page == NULL) {
				return;
			}
			crc = crc32(crc, page, n);
			x += n;
		}
	}
	bytes = 64 + s->encoded * 37 % 1000;
	memset(out, 0x5a, sizeof(out));
	memcpy(out, "\0\0\0\1", 4);
	out[4] = s->codec == 2 ? (key ? 0x67 : 0x61) : key ? 0x40 : 0x02;
	memcpy(out + 8, &crc, 4);
	memcpy(out + 12, &s->picture[0].low, 4);
	const uint32_t back[10] = { 40, 0x221007, s->id, 0, 0, 0, s->picture[0].tag, s->picture[0].at };
	fw_says(1, back, 10);
	const bool dropped = programs_fw.drops && s->encoded == 1;
	const uint32_t m[19] = { 76, 0x221008, s->id, s->picture[0].high, s->picture[0].low, 0, dropped ? 0x20000000 : key ? 0x30 : 0x10, 0, 0, 0, 0, s->room[0].bytes,
		dropped ? 0 : bytes, 2, programs_fw.foreign_room ? 77 : s->room[0].tag, key ? 8 : 2, s->room[0].at };
	for (uint32_t i = 0; i < bytes && !dropped; i++) {
		uint8_t *to = unit_sees(s->room[0].at + i);

		if (to != NULL) {
			*to = out[i];
		}
	}
	fw_says(1, m, 19);
	s->encoded++;
	memmove(s->room, s->room + 1, sizeof(s->room) - sizeof(s->room[0]));
	memmove(s->picture, s->picture + 1, sizeof(s->picture) - sizeof(s->picture[0]));
	s->rooms--;
	s->pictures--;
}

static void
fw_encode(struct fw_session *s)
{
	while (!programs_fw.holds && s->pictures != 0 && s->rooms != 0) {
		fw_encode_one(s);
	}
	if (s->end_next && s->pictures == 0 && s->rooms != 0 && !s->ended) {
		const uint32_t m[19] = { 76, 0x221008, s->id, 0, 0, 0, 1, 0, 0, 0, 0, s->room[0].bytes, 0, 0, s->room[0].tag, 0x7f002000, s->room[0].at };

		s->ended = true;
		s->rooms--;
		memmove(s->room, s->room + 1, sizeof(s->room) - sizeof(s->room[0]));
		fw_says(1, m, 19);
	}
}

static void
programs_told(const uint32_t *p, uint32_t words)
{
	struct fw_session *s = fw_session_of(p[2]);
	uint32_t m[16] = { 16, 0, p[2], 0 };

	if (programs_fw.silent) {
		return;
	}
	if (p[1] == 0x10007) {
		CHECK(words == 5 && s == NULL && p[2] != 0 && p[3] == 1 && (p[4] == 2 || p[4] == 0x2000), "a session that encodes");
		for (s = fw_session; s->id != 0 && s->state != S_ENDED; s++) {
		}
		CHECK(s < fw_session + 2, "no more than two at once");
		memset(s, 0, sizeof(*s));
		fw_sessions++;
		s->id = p[2];
		s->codec = p[4];
		s->state = S_OPEN;
		m[0] = 20;
		m[1] = 0x20006;
		m[3] = programs_fw.refuses ? 0x1005 : 0;
		fw_says(1, m, 5);
		return;
	}
	CHECK(s != NULL && s->state != S_ENDED, "a command %#x for no session: %#x", p[1], p[2]);
	if (s == NULL) {
		return;
	}
	switch (p[1]) {
	case 0x210001:
		CHECK(words == 3, "the abort");
		if (!programs_fw.aborts_not) {
			s->state = S_ENDED;
			m[1] = 0x220004;
			fw_says(1, m, 4);
		}
		break;
	case 0x11001:
		CHECK(p[3] == 1 && (s->state == S_OPEN || p[4] == 0x2006004 || p[4] == 0x2006001), "property %#x in state %d", p[4], s->state);
		if (p[4] == 0x1002) {
			CHECK(words == 11 && p[5] == 1 && p[6] == 2 && p[7] == p[9] && !(p[7] & 127) && !(p[8] & 31) && !(p[10] & 15), "the planes");
			s->stride = p[7];
			s->lines = p[8];
		} else if (p[4] == 0x1001) {
			CHECK(words == 8 && (p[5] == 1 || (p[6] == s->width && p[7] == s->height)), "both sizes the same");
			s->width = p[6];
			s->height = p[7];
		} else if (p[4] == 0x1005) {
			CHECK(words == 7 && (s->codec == 2 ? p[5] == 4 && (p[6] == 0x800 || p[6] == 0x8000) : p[5] == 1 && p[6] >> 28 == 1), "the profile: %u, %#x", p[5], p[6]);
		} else if (p[4] == 0x2005002) {
			CHECK(s->codec == 2 && p[5] == 2 && p[6] == 1, "entropy coding is H.264's to choose, and CABAC's first model is 1");
		} else if (p[4] == 0x2006001) {
			s->bitrate = p[5];
		} else if (p[4] == 0x2006003) {
			CHECK(words == 7 && p[6] == 0, "no B pictures");
			s->keys = p[5] == 0x7fffffff ? 0 : p[5] + 1;
		} else if (p[4] == 0x2006004) {
			CHECK(s->state == S_STARTED, "a key picture of a session that runs");
			s->key_next = true;
		}
		break;
	case 0x11002:
		CHECK(words == 9 && s->state == S_OPEN && s->stride != 0 && p[6] == p[4] && fw_shown(p[8], p[4]) && !(p[8] & 0xfff) && !(s->buffers & 1u << p[3]),
		    "buffer %u of %u bytes at %#x", p[3], p[4], p[8]);
		s->buffers |= 1u << p[3];
		break;
	case 0x211001:
		CHECK(s->state == S_OPEN && s->buffers == 0x1d0, "loaded with its buffers: %#x", s->buffers);
		s->state = S_LOADED;
		m[1] = 0x221001;
		fw_says(1, m, 4);
		break;
	case 0x211002:
		CHECK(s->state == S_LOADED, "started once loaded");
		s->state = S_STARTED;
		m[1] = 0x221002;
		fw_says(1, m, 4);
		break;
	case 0x211005:
		CHECK(words == 11 && s->state == S_STARTED && fw_shown(p[8], p[5]) && s->rooms < 8, "room %u", p[7]);
		for (unsigned i = 0; i < s->rooms; i++) {
			CHECK(s->room[i].at != p[8], "a room given twice");
		}
		s->room[s->rooms].at = p[8];
		s->room[s->rooms].bytes = p[5];
		s->room[s->rooms++].tag = p[7];
		fw_encode(s);
		break;
	case 0x211004:
		CHECK(words == 16 && s->state == S_STARTED && !s->end_next, "a picture of a session that runs");
		if (p[13] == 0xdeadb000) {
			CHECK(p[6] == 1 && p[10] == 0, "the end");
			s->end_next = true;
			fw_encode(s);
			break;
		}
		CHECK(p[6] == 0 && p[9] == p[10] && fw_shown(p[13], p[10]) && p[10] >= s->stride * (s->lines + s->height / 2), "a picture of %u bytes", p[10]);
		if (programs_fw.breaks && s->encoded + s->pictures == programs_fw.after) {
			const uint32_t event[6] = { 24, 0x21001, s->id, 2, 0x1004, 0x211004 };

			programs_fw.breaks = false;
			fw_says(1, event, 6);
			break;
		}
		if (programs_fw.crashes && s->encoded + s->pictures == programs_fw.after) {
			const uint32_t event[6] = { 24, 0x21001, 0, 1, 0xdead, 0xbeef };

			fw_says(1, event, 6);
			programs_fw.crashes = false;
			programs_fw.silent = true;
			break;
		}
		s->picture[s->pictures].at = p[13];
		s->picture[s->pictures].bytes = p[10];
		s->picture[s->pictures].tag = p[12];
		s->picture[s->pictures].high = p[4];
		s->picture[s->pictures].low = p[5];
		s->picture[s->pictures++].key = s->key_next;
		s->key_next = false;
		fw_encode(s);
		break;
	case 0x211003:
		CHECK(s->state == S_STARTED, "stopped once started");
		s->state = S_STOPPED;
		for (; s->pictures != 0; s->pictures--) {       /* (what was on its way is given back with it) */
			const uint32_t back[10] = { 40, 0x221007, s->id, 0, 0, 0, s->picture[s->pictures - 1].tag, s->picture[s->pictures - 1].at };

			fw_says(1, back, 10);
		}
		for (; s->rooms != 0; s->rooms--) {             /* (and the rooms, with an error and nothing in them, as the phone's does) */
			const uint32_t room[19] = { 76, 0x221008, s->id, 0, 0, 0x1006, 0, 0, 0, 0, 0, s->room[s->rooms - 1].bytes, 0, 0, s->room[s->rooms - 1].tag, 0x7f002000,
				s->room[s->rooms - 1].at };

			fw_says(1, room, 19);
		}
		m[1] = 0x221003;
		fw_says(1, m, 4);
		break;
	case 0x21100c:
		CHECK(s->state == S_STOPPED, "unloaded once stopped");
		s->state = S_UNLOADED;
		m[1] = 0x22100a;
		fw_says(1, m, 4);
		break;
	case 0x21100b:
		CHECK(words == 9 && s->state == S_UNLOADED && (s->buffers & ~s->freed & 1u << p[3]), "buffer %u back", p[3]);
		s->freed |= 1u << p[3];
		m[0] = 24;
		m[1] = 0x22100c;
		fw_says(1, m, 6);
		break;
	case 0x10008:
		CHECK(s->state == S_UNLOADED && s->freed == s->buffers, "the end, with every buffer back");
		s->state = S_ENDED;
		m[1] = 0x20007;
		fw_says(1, m, 4);
		break;
	default:
		CHECK(false, "a command the encoder does not know: %#x", p[1]);
	}
}

/* ---- programs --------------------------------------------------------------------------------------------------- */

static void
ready(void)
{
	phone();
	board = "alioth";
	boot_args = "venus=2";
	fake_delay_divisor = 20;
	hakios_venus_init();
	CHECK(steps_run && logged("/dev/hakios-video0 to 1"), "the devices are there");
	untouched();
}

static int device(unsigned n) { return videodev_open(makedev(3, n), 0, 0, NULL); }
static int done(unsigned n) { return videodev_close(makedev(3, n), 0, 0, NULL); }
static int ask(unsigned n, unsigned long command, void *data) { return videodev_ioctl(makedev(3, n), command, data, 0, NULL); }

static int
begin(unsigned n, uint32_t codec, uint32_t width, uint32_t height, uint32_t stride)
{
	struct hakios_video_begin b = { HAKIOS_VIDEO_VERSION, codec, width, height, stride, 30000, 8000000, 30 };
	const int error = ask(n, HAKIOS_VIDEO_BEGIN, &b);

	CHECK(error != 0 || (b.room > 500000 && b.places == 4), "what it says back: %u, %u", b.room, b.places);
	return error;
}

static int
give(unsigned n, uint32_t sid, uint32_t flags, uint64_t time)
{
	struct hakios_video_picture p = { sid, flags, time };

	return ask(n, HAKIOS_VIDEO_PICTURE, &p);
}

static uint8_t got[1600000];
static int
take(unsigned n, struct hakios_video_take *t, uint32_t wait_ms)
{
	memset(t, 0, sizeof(*t));
	t->to = (uint64_t)(uintptr_t)got;
	t->room = sizeof(got);
	t->wait_ms = wait_ms;
	return ask(n, HAKIOS_VIDEO_TAKE, t);
}

static void
comes(unsigned n, uint32_t crc, uint64_t time, bool key)
{
	struct hakios_video_take t;
	uint32_t seen = 0;
	const int error = take(n, &t, 2000);

	memcpy(&seen, got + 8, 4);
	CHECK(error == 0 && !t.last && t.bytes >= 64 && t.time == time && (t.flags & HAKIOS_VIDEO_KEY) == key, "picture at %llu: error %d, %u bytes, time %llu, flags %u",
	    (unsigned long long)time, error, t.bytes, (unsigned long long)t.time, t.flags);
	CHECK(seen == crc, "the unit saw the picture %08x and not %08x", seen, crc);
}

/* What is made once and kept for the run: given back here, to see that nothing else is out. */
static void
kept_back_too(void)
{
	kmem_free(NULL, service_spare, PAGE_SIZE);
	region.kept = false;
	region_off();
}

static void
at_rest(void)
{
	WAIT_FOR(!service_on, 20000);
	CHECK(!service_on, "the unit is off again");
	surfaces_back();
	hakios_venus_stop();
	CHECK(!steps_run, "its thread has ended");
	kept_back_too();
}

/* ---- the scenarios ------------------------------------------------------------------------------------------------ */

static void
off_until_opened(void)
{
	ready();
	usleep(50000);
	untouched();
	hakios_venus_stop();
	untouched();
	CHECK(!steps_run && device(0) == ENXIO, "nothing after the run's end");
}

/* Opened and closed again without a session; and later, with no memory in one piece left anywhere. */
static void
memory_later(void)
{
	uint32_t sid, crc;

	ready();
	CHECK(device(0) == 0 && service_on && done(0) == 0, "opening it switches it on");
	WAIT_FOR(!service_on, 20000);
	sid = make_surface(1280, 720, 1280, 0, 1280 * 736);
	no_contig = true;
	CHECK(device(0) == 0 && begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0, "the piece it needs is its own");
	crc = draw(sid, 4);
	CHECK(give(0, sid, 0, 0) == 0, "a picture");
	comes(0, crc, 0, true);
	CHECK(done(0) == 0, "closed");
	at_rest();
	as_found();
}

/* A movie in HEVC from surfaces of three layouts, to its end, and another in the same unit. */
static void
movie(void)
{
	struct hakios_video_take t;
	uint32_t sid[3], crc[40];

	ready();
	sid[0] = make_surface(1920, 1080, 1920, 0, 1920 * 1088);
	sid[1] = make_surface(1920, 1080, 1920, 4096, 4096 + 507 * 4096);        /* (the colours on the page behind the last line) */
	sid[2] = make_surface(1920, 1080, 1920, 1024 * 1024 * 3, 8192);          /* (the colours before the light) */
	CHECK(device(0) == 0 && begin(0, HAKIOS_VIDEO_HEVC, 1920, 1080, 1920) == 0, "begun");
	for (unsigned i = 0; i < 40; i++) {
		if (i >= 3) {
			comes(0, crc[i - 3], 1000000 + (i - 3) * 33333, (i - 3) % 30 == 0 || i - 3 == 7);
		}
		crc[i] = draw(sid[i % 3], i + 1);
		CHECK(give(0, sid[i % 3], i == 7 ? HAKIOS_VIDEO_KEY : 0, 1000000 + i * 33333) == 0, "picture %u", i);
	}
	CHECK(ask(0, HAKIOS_VIDEO_END, NULL) == 0 && give(0, sid[0], 0, 0) == EINVAL, "the end, and nothing after it");
	for (unsigned i = 37; i < 40; i++) {
		comes(0, crc[i], 1000000 + i * 33333, false);
	}
	CHECK(take(0, &t, 1000) == 0 && t.last && t.bytes == 0, "the last");
	CHECK(done(0) == 0 && logged("session 1 over: 40 pictures given, 40 taken") && !logged("is not encoded"), "closed, and nothing said of empty rooms");
	CHECK(device(0) == 0 && begin(0, HAKIOS_VIDEO_H264, 1280, 720, 1280) == 0, "another, without a new start");
	CHECK(!strcmp(scm_calls, "?hpsv"), "%s", scm_calls);
	CHECK(done(0) == 0, "closed");
	at_rest();
	CHECK(!strcmp(scm_calls, "?hpsvx"), "%s", scm_calls);
	as_found();
}

/* On again after it was off. */
static void
twice(void)
{
	ready();
	for (unsigned i = 0; i < 2; i++) {
		const uint32_t sid = make_surface(1280, 720, 1280, 0, 1280 * 736);
		const uint32_t crc = draw(sid, 9 + i);

		CHECK(device(1) == 0 && begin(1, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0 && give(1, sid, 0, 5) == 0, "round %u", i);
		comes(1, crc, 5, true);
		CHECK(done(1) == 0, "closed");
		WAIT_FOR(!service_on, 20000);
		CHECK(!service_on, "off");
	}
	CHECK(!strcmp(scm_calls, "?hpsvx?hpsvx"), "%s", scm_calls);
	at_rest();
	as_found();
}

static void
two_at_once(void)
{
	uint32_t a, b, crc[2][12];

	ready();
	a = make_surface(1280, 720, 1280, 0, 1280 * 736);
	b = make_surface(720, 1280, 768, 0, 768 * 1280);
	CHECK(device(0) == 0 && device(1) == 0 && device(0) == EBUSY, "two devices, each once");
	CHECK(begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0 && begin(1, HAKIOS_VIDEO_H264, 720, 1280, 768) == 0, "both");
	for (unsigned i = 0; i < 12; i++) {
		crc[0][i] = draw(a, 100 + i);
		crc[1][i] = draw(b, 200 + i);
		CHECK(give(0, a, 0, i) == 0 && give(1, b, 0, 1000 + i) == 0, "picture %u", i);
		comes(1, crc[1][i], 1000 + i, i == 0);
		comes(0, crc[0][i], i, i == 0);
	}
	CHECK(done(0) == 0, "one closed");
	crc[1][0] = draw(b, 300);
	CHECK(give(1, b, 0, 2000) == 0, "the other goes on");
	comes(1, crc[1][0], 2000, false);
	CHECK(done(1) == 0, "the other closed");
	at_rest();
	as_found();
}

static void
wrong_uses(void)
{
	struct hakios_video_take t;
	struct hakios_video_set set = { 4000000, 0 };
	uint32_t good, apart, narrow, crc;

	ready();
	good = make_surface(1280, 720, 1280, 0, 1280 * 736);
	apart = make_surface(1280, 720, 1280, 0, 1280 * 720 + 512);
	narrow = make_surface(1280, 720, 1408, 0, 1408 * 736);
	CHECK(videodev_open(makedev(3, 2), 0, 0, NULL) == ENXIO && device(0) == 0, "no third device");
	CHECK(give(0, good, 0, 0) == EINVAL && take(0, &t, 0) == EINVAL, "nothing before it is begun");
	CHECK(begin(0, HAKIOS_VIDEO_HEVC, 640, 480, 640) == EOPNOTSUPP && begin(0, 3, 1280, 720, 1280) == EOPNOTSUPP &&
	    begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1300) == EOPNOTSUPP && fw_sessions == 0, "sizes, codecs and lines there are not");
	CHECK(begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0 && begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == EBUSY, "once");
	CHECK(give(0, 7, 0, 0) == EINVAL && give(0, apart, 0, 0) == EOPNOTSUPP && give(0, narrow, 0, 0) == EOPNOTSUPP, "surfaces it cannot read");
	CHECK(take(0, &t, 5) == EAGAIN && ask(0, 12345, &t) == ENOTTY, "nothing there, no such command");
	CHECK(ask(0, HAKIOS_VIDEO_SET, &set) == 0 && fw_session[0].bitrate == 4000000, "another rate");
	crc = draw(good, 3);
	CHECK(give(0, good, 0, 77) == 0, "a picture");
	memset(&t, 0, sizeof(t));
	t.to = (uint64_t)(uintptr_t)got;
	t.room = 10;
	t.wait_ms = 1000;
	CHECK(ask(0, HAKIOS_VIDEO_TAKE, &t) == ENOSPC && t.bytes == 64, "no room: %u bytes", t.bytes);
	t.to = 0;
	t.room = 1000;
	CHECK(ask(0, HAKIOS_VIDEO_TAKE, &t) == EFAULT, "nowhere to put it");
	comes(0, crc, 77, true);
	programs_fw.holds = true;
	for (unsigned i = 0; i < 4; i++) {
		CHECK(give(0, good, 0, i) == 0, "on its way: %u", i);
	}
	CHECK(give(0, good, 0, 4) == EAGAIN && surface[good - 1].holds == 4, "no more than four on their way");
	CHECK(done(0) == 0 && surface[good - 1].holds == 0, "closed with four on their way");
	at_rest();
	as_found();
}

/* A picture the rate's control leaves out is not waited for, and its room is used again. */
static void
left_out(void)
{
	uint32_t sid, crc = 0;

	ready();
	sid = make_surface(1280, 720, 1280, 0, 1280 * 736);
	programs_fw.drops = true;
	CHECK(device(0) == 0 && begin(0, HAKIOS_VIDEO_H264, 1280, 720, 1280) == 0, "begun");
	for (unsigned i = 0; i < 9; i++) {
		crc = draw(sid, i);
		CHECK(give(0, sid, 0, i) == 0, "picture %u", i);
		if (i != 1) {
			comes(0, crc, i, i == 0);
		}
	}
	CHECK(done(0) == 0 && logged("9 pictures given, 8 taken"), "closed");
	at_rest();
	as_found();
}

/* A session's error is its own: the other goes on. */
static void
one_breaks(void)
{
	struct hakios_video_take t;
	uint32_t sid, crc;

	ready();
	sid = make_surface(1280, 720, 1280, 0, 1280 * 736);
	programs_fw.breaks = true;
	programs_fw.after = 2;
	CHECK(device(0) == 0 && device(1) == 0 && begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0 && begin(1, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0, "both");
	for (unsigned i = 0; i < 2; i++) {
		crc = draw(sid, i);
		CHECK(give(0, sid, 0, i) == 0, "picture %u", i);
		comes(0, crc, i, i == 0);
	}
	CHECK(give(0, sid, 0, 2) == 0 && take(0, &t, 1000) == EIO && give(0, sid, 0, 3) == EIO, "it has failed");
	crc = draw(sid, 50);
	CHECK(give(1, sid, 0, 9) == 0, "the other");
	comes(1, crc, 9, true);
	CHECK(done(0) == 0 && logged("CUT OFF") == false && surface[sid - 1].holds == 0, "aborted in order");
	CHECK(device(0) == 0 && begin(0, HAKIOS_VIDEO_H264, 1280, 720, 1280) == 0, "the device is there again");
	crc = draw(sid, 51);
	CHECK(give(0, sid, 0, 1) == 0, "and works");
	comes(0, crc, 1, true);
	CHECK(done(0) == 0 && done(1) == 0, "closed");
	at_rest();
	as_found();
}

/* The firmware breaks down: both sessions end, the unit goes off, and the next one starts it anew; three times, then no more. */
static void
breaks_down(void)
{
	struct hakios_video_take t;
	uint32_t sid;

	ready();
	sid = make_surface(1280, 720, 1280, 0, 1280 * 736);
	for (unsigned i = 0; i < 3; i++) {
		programs_fw.crashes = true;
		programs_fw.silent = false;
		programs_fw.after = 1;
		memset(fw_session, 0, sizeof(fw_session));
		CHECK(device(0) == 0 && device(1) == 0 && begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0 && begin(1, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0, "start %u", i);
		draw(sid, i);
		CHECK(give(0, sid, 0, 0) == 0 && give(0, sid, 0, 1) == 0, "pictures");
		CHECK(take(0, &t, 1000) == EIO || t.bytes != 0, "what was there, or the error");
		CHECK(take(0, &t, 1000) == EIO && take(1, &t, 1000) == EIO && give(1, sid, 0, 1) == EIO, "both have failed");
		CHECK(done(0) == 0 && done(1) == 0, "closed");
		WAIT_FOR(!service_on, 20000);
		CHECK(!service_on && surface[sid - 1].holds == 0, "off, and nothing held");
	}
	CHECK(device(0) == ENXIO && logged("3 failures: not used again in this run"), "no fourth time");
	at_rest();
	as_found();
}

/* It says nothing any more: whoever waits is told in time, closing it ends in the unit switched off. */
static void
falls_silent(void)
{
	struct hakios_video_take t;
	uint32_t sid;

	ready();
	sid = make_surface(1280, 720, 1280, 0, 1280 * 736);
	CHECK(device(0) == 0 && begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0, "begun");
	programs_fw.silent = true;
	CHECK(give(0, sid, 0, 0) == 0 && take(0, &t, 50) == EAGAIN, "nothing comes");
	CHECK(done(0) == 0 && logged("its stop is not answered") && logged("CUT OFF"), "said");
	WAIT_FOR(!service_on, 20000);
	CHECK(!service_on && surface[sid - 1].holds == 0, "off, and nothing held");
	at_rest();
	as_found();
}

static void
not_started(void)
{
	ready();
	programs_fw.refuses = true;
	CHECK(device(0) == 0 && begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == EIO && done(0) == 0, "refused by the firmware");
	programs_fw.refuses = false;
	CHECK(device(0) == 0 && begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0 && done(0) == 0, "and the next is not");
	at_rest();
	as_found();
}

static void
no_image(void)
{
	as.refuses_image = true;
	ready();
	CHECK(device(0) == EIO && !service_on && device(0) == EIO, "TrustZone does not start it, and whoever opens it is told");
	CHECK(strlen(scm_calls) == 2 * 4 * strlen("?hps") && service_faults == 2, "four tries each time, one failure each: %s", scm_calls);
	at_rest();
	as_found();
}

/* A start that comes to nothing, as one of four did on the phone: the next try is good, and it is no failure that counts. */
static void
second_try(void)
{
	uint32_t sid, crc;

	ready();
	sid = make_surface(1280, 720, 1280, 0, 1280 * 736);
	begins_not = 3;
	CHECK(device(0) == 0 && begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0, "the fourth is good");
	CHECK(!strcmp(scm_calls, "?hpsvx?hpsvx?hpsvx?hpsv") && service_faults == 0 && logged("not at the first try"), "%s, %u", scm_calls, service_faults);
	crc = draw(sid, 8);
	CHECK(give(0, sid, 0, 0) == 0, "a picture");
	comes(0, crc, 0, true);
	CHECK(done(0) == 0, "closed");
	at_rest();
	as_found();
}

static void
foreign_room(void)
{
	struct hakios_video_take t;
	uint32_t sid;

	ready();
	sid = make_surface(1280, 720, 1280, 0, 1280 * 736);
	programs_fw.foreign_room = true;
	CHECK(device(0) == 0 && begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0 && give(0, sid, 0, 0) == 0 && take(0, &t, 1000) == EIO, "not believed");
	CHECK(done(0) == 0 && logged("GIVES BACK A ROOM IT WAS NOT GIVEN: 77"), "said");
	at_rest();
	as_found();
}

/* TrustZone keeps the firmware: everything the unit can reach stays, for the rest of the run. */
static void
kept(void)
{
	as.keeps_it = true;
	ready();
	CHECK(device(0) == 0 && begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0 && done(0) == 0, "a session");
	WAIT_FOR(service_broken, 20000);
	CHECK(service_broken && logged("NOT OFF AS IT SHOULD BE") && device(0) == ENXIO, "not used again");
	CHECK(unit_reachable() && memory_out() == 3, "its clocks, tables and region stay (and the spare page): %u pieces", memory_out());
}

static pthread_t taker;
static int taken_error;
static void *
waits(void *none __unused)
{
	struct hakios_video_take t;

	taken_error = take(0, &t, 10000);
	return NULL;
}

/* The run ends with a session under way and somebody waiting. */
static void
run_ends(void)
{
	uint32_t sid;

	ready();
	sid = make_surface(1280, 720, 1280, 0, 1280 * 736);
	programs_fw.holds = true;
	CHECK(device(0) == 0 && begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0 && give(0, sid, 0, 0) == 0, "under way");
	pthread_create(&taker, NULL, waits, NULL);
	usleep(20000);
	hakios_venus_stop();
	pthread_join(taker, NULL);
	CHECK(!steps_run && taken_error == EIO && !service_on, "told, and off: %d", taken_error);
	CHECK(done(0) == 0 && device(0) == ENXIO, "closed");
	surfaces_back();
	kept_back_too();
	as_found();
}

static void
panic_in_use(void)
{
	uint32_t sid;

	ready();
	sid = make_surface(1280, 720, 1280, 0, 1280 * 736);
	programs_fw.holds = true;
	CHECK(device(0) == 0 && begin(0, HAKIOS_VIDEO_HEVC, 1280, 720, 1280) == 0 && give(0, sid, 0, 0) == 0, "under way");
	quiescer = pthread_self();
	in_quiesce = true;
	hakios_venus_quiesce();
	CHECK(quiesce_locks == 0 && logged("cut off: put back"), "%u locks taken", quiesce_locks);
	as_found();
}

static void
panic_at_rest(void)
{
	ready();
	quiescer = pthread_self();
	in_quiesce = true;
	hakios_venus_quiesce();
	CHECK(quiesce_locks == 0, "%u locks taken", quiesce_locks);
	untouched();
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "off_until_opened", off_until_opened }, { "memory_later", memory_later }, { "movie", movie }, { "twice", twice }, { "two_at_once", two_at_once }, { "wrong_uses", wrong_uses },
		{ "left_out", left_out }, { "one_breaks", one_breaks }, { "breaks_down", breaks_down }, { "falls_silent", falls_silent }, { "not_started", not_started },
		{ "no_image", no_image }, { "second_try", second_try }, { "foreign_room", foreign_room }, { "kept", kept }, { "run_ends", run_ends }, { "panic_in_use", panic_in_use },
		{ "panic_at_rest", panic_at_rest },
	};

	setvbuf(stdout, NULL, _IONBF, 0);
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (argc < 2) {
			printf("%s\n", scenarios[i].name);
		} else if (!strcmp(argv[1], scenarios[i].name)) {
			scenarios[i].run();
			if (failures || getenv("SHOW")) {
				fprintf(stderr, "%s", log_text);
			}
			printf("venus_service %s: %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures != 0;
		}
	}
	return argc >= 2;
}