/*
 * The video unit for programs (boot-arg venus=2): /dev/hakios-video0 and 1, a session of the encoder each (sys/board/video.h
 * says what they take). Included once by board/venus.c, behind everything that powers the unit and talks to it.
 *
 * The unit is switched on by the first open() (board/venus.c's steps 1 to 3, without their pauses) and off again
 * SERVICE_REST_S after the last one is closed, by a thread of its own. Everything is done under one lock; whoever waits for
 * the unit looks at its messages every millisecond and lets the lock go in between. Its interrupt is not used.
 *
 * A picture is encoded from the IOSurface it lies in: its pages are shown to the unit for as long as it is being encoded, and
 * the surface is held for that time. What a program sees of the unit's memory is the encoded pictures, copied out.
 *
 * How much memory the unit works in is the larger of what Linux's iris driver (v6.18: iris_vpu_buffer.c) and the phone's own
 * kernel (msm_vidc_buffer_calculations.c) ask for, both run over each size below. A size that is not there is refused, and its
 * program encodes as it did before.
 *
 * A session that fails is ended and its memory kept until the unit is switched off; a unit that fails is switched off once its
 * sessions are closed, and not on again after SERVICE_FAULTS of those.
 */
#ifndef HAKIOS_VENUS_SERVICE_H
#define HAKIOS_VENUS_SERVICE_H

#include <miscfs/devfs/devfs.h>
#include <sys/conf.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include <sys/board/video.h>

#ifndef SERVICE_REST_S
#define SERVICE_REST_S          10u             /* the unit stays on for so long after the last session */
#endif
#define SERVICE_FAULTS          3u
#define SERVICE_BEGIN_US        200000u         /* a firmware that has not begun by then does not (11 to 14 ms on the phone) */
#define SERVICE_TRIES           4u              /* ... and is started again: of four starts on the phone one came to nothing and the
	                                         * next, at once, was good (2027-01-02); why is not known */
#define SERVICE_ANSWER_MS       2000u           /* a command of a session's is answered within that time */
#define SERVICE_ROOMS           4u              /* encoded pictures a session has room for */
#define SERVICE_PLACES          4u              /* pictures of a session's on their way */
#define SERVICE_WINDOW          0x08000000u     /* of the unit's addresses, a session's */
#define SERVICE_OWNER           501             /* mobile, as the camera's device (board/alioth_camera_map.h) */

#define HFI_CMD_SYS_SESSION_ABORT       0x210001u
#define HFI_MSG_SYS_SESSION_ABORTED     0x220004u       /* (Linux's venus: hfi_msgs.h) */
#define HFI_FLAG_KEY                    0x20u   /* HFI_BUFFERFLAG_SYNCFRAME */
#define HFI_PICTURE_KEYS                (HFI_PICTURE_I | HFI_PICTURE_IDR)

/* An IOSurface as the unit would read it (iokit/BoardVideo.cpp): held until it is dropped. */
struct hakios_video_shape {
	uint32_t width, height;
	struct { vm_offset_t at; uint32_t stride, lines; } plane[2];    /* in the kernel's addresses */
};
void *hakios_video_hold(uint32_t sid, struct hakios_video_shape *to);
void hakios_video_drop(void *held);

/* The sizes, by codec: what the encoder works in (in bytes: bins, lines, references), and the longest picture of its. */
static const struct service_size {
	uint32_t codec, width, height, bins, lines, references, room;
} service_sizes[] = {
	{ HAKIOS_VIDEO_H264, 1920, 1080, 21479936, 19661952, 12636160, 1568768 },
	{ HAKIOS_VIDEO_HEVC, 1920, 1080, 21648896, 6402064, 12636160, 1568768 },
	{ HAKIOS_VIDEO_H264, 1080, 1920, 21479936, 19734912, 13406208, 1568768 },
	{ HAKIOS_VIDEO_HEVC, 1080, 1920, 21648896, 6456336, 13406208, 1568768 },
	{ HAKIOS_VIDEO_H264, 1280, 720, 9563648, 9186720, 5804032, 708608 },
	{ HAKIOS_VIDEO_HEVC, 1280, 720, 9772544, 3371728, 5804032, 708608 },
	{ HAKIOS_VIDEO_H264, 720, 1280, 9563648, 9227680, 6000640, 708608 },
	{ HAKIOS_VIDEO_HEVC, 720, 1280, 9772544, 3407056, 6000640, 708608 },
	{ HAKIOS_VIDEO_H264, 1080, 2400, 26852864, 6855248, 16830464, 1961984 },
	{ HAKIOS_VIDEO_HEVC, 1080, 2400, 27018752, 3467024, 16830464, 1961984 },
};
#define SERVICE_KEPT_BYTES      204800u         /* HFI_BUFFER_INTERNAL_PERSIST, every size's */

enum { WORK_KEPT, WORK_BINS, WORK_LINES, WORK_REFERENCES, WORK_ROOM, WORKS = WORK_ROOM + SERVICE_ROOMS };
static const uint32_t work_kind[WORK_ROOM] = { 4, 6, 7, 8 };    /* HFI_BUFFER_INTERNAL_PERSIST, _SCRATCH, _SCRATCH_1, _SCRATCH_2 */

static struct service_session {
	bool open, begun, failed, ended, last_back, stopping;
	uint32_t id, number;                    /* the unit's name for it; the sessions so far */
	struct hakios_video_begin asked;
	uint32_t lines;                         /* of the light, as the unit counts them: the height, whole in 32 */
	uint32_t at, used;                      /* of its addresses: this session's, and how many are given away */
	uint32_t pictures_at, picture_bytes;    /* each place's addresses, one behind the other */
	struct { vm_offset_t memory; uint32_t bytes, at; } work[WORKS];
	struct { void *held; } place[SERVICE_PLACES];
	struct { uint32_t room, bytes, flags; uint64_t time; } ready[SERVICE_ROOMS];   /* encoded and not taken, in order */
	uint32_t ready_count;
	uint32_t awaited, error;                /* the answer a command waits for (0: it came), and the error in it */
	uint64_t given, taken, taken_bytes, began;
} service_session[HAKIOS_VIDEO_DEVICES];

static LCK_GRP_DECLARE(service_group, "hakios-video");
static LCK_MTX_DECLARE(service_lock, &service_group);
static bool service_broken;                     /* the unit is not used any more in this run */
static bool service_sick;                       /* it has to be switched off before anything else */
static uint32_t service_faults;
static uint64_t service_rested;                 /* when the last session was closed */
static vm_offset_t service_spare;               /* a page of zeroes, where a picture has no line any more */

static void
service_fails(const char *reason)
{
	if (!service_sick) {
		say("venus: THE UNIT HAS FAILED: %s\n", reason);
		where_it_stands();
	}
	service_sick = true;
	for (unsigned i = 0; i < HAKIOS_VIDEO_DEVICES; i++) {
		service_session[i].failed = service_session[i].failed || service_session[i].begun;
	}
	wakeup(&service_session);
}

/* ---- what the unit says ---- */

static struct service_session *
session_of(uint32_t id)
{
	for (unsigned i = 0; i < HAKIOS_VIDEO_DEVICES; i++) {
		if (service_session[i].begun && service_session[i].id == id) {
			return &service_session[i];
		}
	}
	return NULL;
}

/* A room of a session's given to the unit: struct hfi_cmd_session_fill_buffer_packet. */
static bool
service_room(struct service_session *s, unsigned i)
{
	struct hfi_packet p;

	hfi_begin(&p, HFI_CMD_SESSION_ROOM);
	hfi_add(&p, s->id);
	hfi_add(&p, 0);
	hfi_add(&p, 0);
	hfi_add(&p, s->work[WORK_ROOM + i].bytes);
	hfi_add(&p, 0);
	hfi_add(&p, i);
	hfi_add(&p, s->work[WORK_ROOM + i].at);
	hfi_add(&p, 0);
	hfi_add(&p, 0);
	return tell(&p);
}

static void
session_room_done(struct service_session *s, int words)
{
	const uint32_t i = message[14], bytes = message[12], flags = message[6];

	if (words < 18 || i >= SERVICE_ROOMS || message[16] != s->work[WORK_ROOM + i].at || message[10] != 0 ||
	    bytes > s->work[WORK_ROOM + i].bytes || s->ready_count >= SERVICE_ROOMS) {
		s->failed = true;
		say("venus: session %u: THE UNIT GIVES BACK A ROOM IT WAS NOT GIVEN: %u, %#x, %u bytes at %u\n", s->number, i, message[16], bytes, message[10]);
		return;
	}
	for (unsigned r = 0; r < s->ready_count; r++) {
		if (s->ready[r].room == i) {
			s->failed = true;
			say("venus: session %u: THE UNIT GIVES ROOM %u BACK TWICE\n", s->number, i);
			return;
		}
	}
	s->last_back = s->last_back || (flags & HFI_FLAG_END) != 0;
	if (s->stopping) {                              /* (the rooms nothing came into are given back with the stop: error 0x1006) */
		return;
	}
	if (message[5] != 0 || (flags & (HFI_FLAG_CORRUPT | HFI_FLAG_DROPPED)) != 0 || bytes == 0) {
		if (message[5] != 0) {
			s->failed = true;
			say("venus: session %u: a picture is not encoded: error %#x, flags %#x\n", s->number, message[5], flags);
		} else if (!s->last_back && !s->failed && !service_room(s, i)) {        /* (left out by the rate's control: the room again) */
			service_fails(why);
		}
		return;
	}
	s->ready[s->ready_count].room = i;
	s->ready[s->ready_count].bytes = bytes;
	s->ready[s->ready_count].flags = (flags & HFI_FLAG_KEY) != 0 || (message[15] & HFI_PICTURE_KEYS) != 0 ? HAKIOS_VIDEO_KEY : 0;
	s->ready[s->ready_count].time = (uint64_t)message[3] << 32 | message[4];
	s->ready_count++;
}

/* A picture's pages taken out of the unit's sight, and the surface let go. */
static void
service_picture_back(struct service_session *s, unsigned i)
{
	if (s->place[i].held == NULL) {
		return;
	}
	if (space.on && !space_show(s->pictures_at + i * s->picture_bytes - REGION_AT, 0, s->picture_bytes)) {
		service_fails(why);
	}
	hakios_video_drop(s->place[i].held);
	s->place[i].held = NULL;
}

static void
service_message(int words)
{
	struct service_session *s;

	if (message[1] == HFI_MSG_EVENT && words >= 5 && message[3] == HFI_EVENT_SYSTEM_ERROR) {
		say("venus: THE FIRMWARE REPORTS AN ERROR OF ITS OWN: %#x\n", message[4]);
		service_fails("the firmware reports an error");
		return;
	}
	s = words >= 3 ? session_of(message[2]) : NULL;
	if (s == NULL) {
		if (other_lines++ < 20) {
			say("venus: it also says %#x in %d words: %#x\n", message[1], words, words > 2 ? message[2] : 0);
		}
		return;
	}
	if (message[1] == HFI_MSG_EVENT) {
		if (words >= 5 && message[3] == HFI_EVENT_SESSION_ERROR) {
			s->failed = s->failed || !hfi_error_is_mild(message[4]);
			say("venus: session %u: the firmware reports %s: %#x, with %#x\n", s->number, s->failed ? "AN ERROR" : "what it does not take",
			    message[4], words > 5 ? message[5] : 0);
		}
	} else if (message[1] == HFI_MSG_SESSION_PICTURE_DONE && words >= 8) {
		const uint32_t i = message[6];

		if (message[7] == HFI_NO_PICTURE) {
			return;
		}
		if (i >= SERVICE_PLACES || s->place[i].held == NULL || message[7] != s->pictures_at + i * s->picture_bytes) {
			s->failed = true;
			say("venus: session %u: THE UNIT GIVES BACK A PICTURE IT WAS NOT GIVEN: %u, %#x\n", s->number, i, message[7]);
			return;
		}
		service_picture_back(s, i);
		if (message[3] != 0) {
			s->failed = true;
			say("venus: session %u: a picture is not taken: error %#x\n", s->number, message[3]);
		}
	} else if (message[1] == HFI_MSG_SESSION_ROOM_DONE) {
		session_room_done(s, words);
	} else if (message[1] == s->awaited && words >= 4) {
		s->error = message[3];
		s->awaited = 0;
	} else if (other_lines++ < 20) {
		say("venus: session %u: it also says %#x in %d words\n", s->number, message[1], words);
	}
}

/* Every message there is. With the lock held, as everything here. */
static void
service_listen(void)
{
	bool wants_room;
	int words = 0;

	while (service_on && !service_sick && (words = hfi_take((volatile void *)region.at, HFI_MESSAGES, message, &wants_room)) != 0) {
		unit_wr(U_MESSAGE_CLEAR, 1);
		if (words < 0) {
			service_fails("its message ring is not whole");
			return;
		}
		if (wants_room) {
			bell();
		}
		service_message(words);
	}
}

/* A little time without the lock: a millisecond while something is on its way, else until somebody has something to say. */
static int
service_wait(int priority, uint32_t ms)
{
	struct timespec ts = { 0, ms * NSEC_PER_MSEC };
	const int error = msleep(&service_session, &service_lock, priority, "hakios-video", &ts);

	return error == EWOULDBLOCK ? 0 : error;
}

/* A command of the session's, and its answer. */
static bool
service_ask(struct service_session *s, struct hfi_packet *p, uint32_t answer, const char *what)
{
	const uint64_t until = now_us() + SERVICE_ANSWER_MS * 1000ull;

	s->awaited = answer;
	s->error = 0;
	if (!tell(p)) {
		service_fails(why);
		return false;
	}
	for (;;) {
		service_listen();
		if (s->awaited == 0 || service_sick || ending) {
			break;
		}
		if (now_us() >= until) {
			say("venus: session %u: its %s is not answered\n", s->number, what);
			service_fails("the firmware does not answer");
			break;
		}
		(void)service_wait(PZERO, 1);
	}
	if (s->awaited != 0 || s->error != 0) {
		say("venus: session %u: its %s: error %#x\n", s->number, what, s->awaited != 0 ? ~0u : s->error);
		s->awaited = 0;
		return false;
	}
	return true;
}

static bool
service_simple(struct service_session *s, uint32_t command, uint32_t answer, const char *what)
{
	struct hfi_packet p;

	hfi_begin(&p, command);
	hfi_add(&p, s->id);
	return service_ask(s, &p, answer, what);
}

/* ---- the unit on and off ---- */

/* Everything of a session's, which the unit has ended, or of any once the unit is off: out of its sight first. */
static void
service_memory_off(struct service_session *s)
{
	if (space.on && s->used != 0) {
		(void)space_show(s->at - REGION_AT, 0, s->used);
	}
	s->used = 0;
	for (unsigned i = 0; i < WORKS; i++) {
		if (s->work[i].memory != 0) {
			kmem_free(kernel_map, s->work[i].memory, round_page(PART_PAGES(s->work[i].bytes)));
			s->work[i].memory = 0;
		}
	}
	for (unsigned i = 0; i < SERVICE_PLACES; i++) {
		service_picture_back(s, i);
	}
	s->begun = false;
}

static void
service_unit_off(void)
{
	if (!service_on) {
		return;
	}
	for (unsigned i = 0; i < HAKIOS_VIDEO_DEVICES; i++) {
		service_session[i].failed = service_session[i].failed || service_session[i].begun;
	}
	if (!put_back()) {
		say("venus: THE UNIT IS NOT OFF AS IT SHOULD BE: not used again in this run\n");
		service_broken = true;
		if (fw_runs || space.on) {
			return;                         /* (it may still reach this memory: kept) */
		}
	}
	say("venus: off%s\n", service_broken ? "" : "; everything is as it was found, but that MMCX and MX stay at the camera's level");
	for (unsigned i = 0; i < HAKIOS_VIDEO_DEVICES; i++) {
		service_memory_off(&service_session[i]);
	}
	service_on = false;
	service_faults += service_sick;
	service_sick = false;
	if (service_faults >= SERVICE_FAULTS && !service_broken) {
		say("venus: %u failures: not used again in this run\n", service_faults);
		service_broken = true;
	}
}

static int
service_unit_on(void)
{
	const uint64_t began = now_us();
	struct hfi_packet p;

	if (service_on && service_sick) {
		for (unsigned i = 0; i < HAKIOS_VIDEO_DEVICES; i++) {
			if (service_session[i].begun && service_session[i].open) {
				return EIO;                     /* (the other program closes its session first) */
			}
		}
		service_unit_off();
	}
	if (service_on) {
		return 0;
	}
	if (service_broken || ending) {
		return ENXIO;
	}
	for (unsigned tries = 1;; tries++) {
		why = "the run ends";
		service_on = true;                      /* (even a start that fails is undone) */
		hfi_begin(&p, HFI_CMD_SYS_SET_PROPERTY);        /* the codec's domain is ours to switch: board/venus_encode.h */
		hfi_add(&p, 1);
		hfi_add(&p, HFI_SYS_CODEC_POWER);
		hfi_add(&p, 0);
		if (step_look() && region_on(hakios_board()) && step_firmware() && step_speak() && tell(&p)) {
			say("venus: on in %llu ms%s\n", (unsigned long long)(now_us() - began) / 1000, tries > 1 ? ", not at the first try" : "");
			return 0;
		}
		say("venus: the unit does not start: %s\n", why);
		service_sick = tries == SERVICE_TRIES || ending;        /* (only then is it a failure that counts) */
		service_unit_off();
		if (service_sick || service_broken || tries == SERVICE_TRIES || ending) {
			return EIO;
		}
	}
}

/* ---- a session ---- */

/* The iris driver's order (board/venus_encode.h), for the codec, size and rate asked for. None is answered. */
static bool
service_properties(const struct service_session *s)
{
	const struct hakios_video_begin *a = &s->asked;
	const bool hevc = a->codec == HAKIOS_VIDEO_HEVC;
	/* Level 4 holds 1920 x 1080 at 30 a second; what is more gets 5.1 */
	const bool more = (uint64_t)a->width * a->height * a->fps_milli > 1920ull * 1088 * 30000;
	const uint32_t keys = a->key_interval != 0 ? a->key_interval - 1 : 0x7fffffffu;
	const struct { uint32_t id, words, value[16]; bool left_out; } properties[] = {
		{ 0x1002, 6, { HFI_INPUT, 2, a->stride, s->lines, a->stride, ((a->height + 1) / 2 + 15) & ~15u } },
		{ 0x1001, 3, { HFI_INPUT, a->width, a->height } }, { 0x1001, 3, { HFI_OUTPUT, a->width, a->height } },
		{ 0x1003, 2, { HFI_INPUT, HFI_NV12 } },
		{ 0x201001, 3, { HFI_INPUT, 32, 32 } }, { 0x201001, 3, { HFI_OUTPUT, 32, 32 } },
		{ 0x2001, 2, { HFI_OUTPUT, (uint32_t)(((uint64_t)a->fps_milli << 16) / 1000) } },
		/* High, or Main of HEVC in its main tier */
		{ 0x1005, 2, { hevc ? 0x1 : 0x4, hevc ? 1u << 28 | (more ? 0x100 : 0x20) : more ? 0x8000 : 0x800 } },
		{ 0x1015, 1, { 2 } },
		{ 0x2006008, 1, { 1 } },
		{ 0x2006001, 2, { a->bitrate, 0 } },
		{ 0x2005004, 1, { 0x1000003 } },                        /* HFI_RATE_CONTROL_VBR_CFR: no picture is left out */
		{ 0x2005002, 2, { 2, 1 }, hevc },                       /* HFI_H264_ENTROPY_CABAC, and its HFI_H264_CABAC_MODEL_0, which is 1: with
		                                                         * 0 the phone wrote pictures that no decoder takes after the first */
		{ 0x2006002, 1, { 1 } },                                /* every I picture needs no other */
		{ 0x2006003, 2, { keys, 0 } },                          /* P pictures between two of those, and no B */
		{ 0x2005009, 16, { 0x010101, 0xff, 7, 0, 0, 0, 0x333333, 0xff, 7, 0, 0, 0, 0, 0, 0, 0 } },
	};

	for (unsigned i = 0; i < sizeof(properties) / sizeof(properties[0]); i++) {
		struct hfi_packet p;

		if (properties[i].left_out) {
			continue;
		}
		hfi_begin(&p, HFI_CMD_SESSION_SET_PROPERTY);
		hfi_add(&p, s->id);
		hfi_add(&p, 1);
		hfi_add(&p, properties[i].id);
		for (uint32_t w = 0; w < properties[i].words; w++) {
			hfi_add(&p, properties[i].value[w]);
		}
		if (!tell(&p)) {
			return false;
		}
	}
	return true;
}

/* A buffer the encoder works in, given to it, or taken back. */
static bool
service_buffer(struct service_session *s, unsigned i, bool give)
{
	struct hfi_packet p;

	hfi_begin(&p, give ? HFI_CMD_SESSION_SET_BUFFERS : HFI_CMD_SESSION_FREE_BUFFERS);
	hfi_add(&p, s->id);
	hfi_add(&p, work_kind[i]);
	hfi_add(&p, s->work[i].bytes);
	hfi_add(&p, 0);
	hfi_add(&p, give ? s->work[i].bytes : 1);
	hfi_add(&p, 1);
	hfi_add(&p, s->work[i].at);
	return give ? tell(&p) : service_ask(s, &p, HFI_MSG_SESSION_FREED, "buffer, taken back");
}

/* Its memory: what the encoder works in, the rooms, and the addresses its pictures will have. */
static bool
service_memory_on(struct service_session *s, const struct service_size *z)
{
	const uint32_t bytes[WORK_ROOM] = { SERVICE_KEPT_BYTES, z->bins, z->lines, z->references };

	s->used = 0;
	for (unsigned i = 0; i < WORKS; i++) {
		const uint32_t pages = PART_PAGES(i < WORK_ROOM ? bytes[i] : z->room);

		s->work[i].bytes = i < WORK_ROOM ? bytes[i] : z->room;
		if (pages > SERVICE_WINDOW - s->used) {
			return no("a session's memory is more than its addresses");
		}
		if (kmem_alloc(kernel_map, &s->work[i].memory, round_page(pages), KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
			s->work[i].memory = 0;
			return no("no memory for the encoder");
		}
		hakios_cache_flush(s->work[i].memory, s->work[i].memory + round_page(pages));
		s->work[i].at = s->at + s->used;
		if (!space_show(s->work[i].at - REGION_AT, s->work[i].memory, pages)) {
			return false;
		}
		s->used += pages;
	}
	s->picture_bytes = PART_PAGES(s->asked.stride * (s->lines + (((s->asked.height + 1) / 2 + 15) & ~15u)));
	s->pictures_at = s->at + s->used;
	return s->picture_bytes <= (SERVICE_WINDOW - s->used) / SERVICE_PLACES || no("a session's pictures are more than its addresses");
}

/* However far it came: everything the unit has of it taken back, if the unit still answers. */
static void
service_session_end(struct service_session *s)
{
	bool over = false;

	if (!s->begun) {
		return;
	}
	s->stopping = true;
	if (!service_sick && !ending && !s->failed) {
		over = service_simple(s, HFI_CMD_SESSION_STOP, HFI_MSG_SESSION_STOP_DONE, "stop") &&
		    service_simple(s, HFI_CMD_SESSION_UNLOAD, HFI_MSG_SESSION_UNLOAD_DONE, "unloading");
		for (unsigned i = WORK_KEPT; i < WORK_ROOM && over; i++) {
			over = service_buffer(s, i, false);
		}
		over = over && service_simple(s, HFI_CMD_SESSION_END, HFI_MSG_SESSION_END_DONE, "end");
	}
	if (!over && !service_sick && !ending) {
		over = service_simple(s, HFI_CMD_SYS_SESSION_ABORT, HFI_MSG_SYS_SESSION_ABORTED, "abort");
	}
	say("venus: session %u over%s: %llu pictures given, %llu taken, %llu bytes\n", s->number, over ? "" : ", CUT OFF", (unsigned long long)s->given,
	    (unsigned long long)s->taken, (unsigned long long)s->taken_bytes);
	if (over && space_clean()) {
		service_memory_off(s);
	} else if (!ending) {
		service_fails("a session cannot be ended");     /* (its memory stays the unit's until that is off) */
	}
}

static int
service_begin(struct service_session *s, struct hakios_video_begin *a)
{
	const struct service_size *z = NULL;
	struct hfi_packet p;
	static uint32_t sessions;
	int error;

	if (s->begun || s->failed) {
		return EBUSY;
	}
	if (a->version != HAKIOS_VIDEO_VERSION || a->fps_milli < 1000 || a->fps_milli > 120000 || a->bitrate < 50000 || a->bitrate > 100000000) {
		return EINVAL;
	}
	for (unsigned i = 0; i < sizeof(service_sizes) / sizeof(service_sizes[0]); i++) {
		if (service_sizes[i].codec == a->codec && service_sizes[i].width == a->width && service_sizes[i].height == a->height) {
			z = &service_sizes[i];
		}
	}
	if (z == NULL || (a->stride & 127) != 0 || a->stride < a->width || a->stride > 8192) {
		return EOPNOTSUPP;
	}
	if ((error = service_unit_on()) != 0) {
		return error;
	}
	s->asked = *a;
	s->lines = (a->height + 31) & ~31u;
	s->number = ++sessions;
	s->id = 0x6b350000u + s->number;
	s->at = REGION_AT + HFI_REGION_SAID + (uint32_t)(s - service_session) * SERVICE_WINDOW;
	s->ended = s->last_back = s->stopping = false;
	s->ready_count = 0;
	s->given = s->taken = s->taken_bytes = 0;
	s->began = now_us();
	if (!service_memory_on(s, z)) {
		say("venus: session %u: %s\n", s->number, why);
		service_memory_off(s);          /* (the unit was told of none of it) */
		return ENOMEM;
	}
	s->begun = true;
	hfi_begin(&p, HFI_CMD_SESSION_INIT);
	hfi_add(&p, s->id);
	hfi_add(&p, HFI_ENCODER);
	hfi_add(&p, a->codec == HAKIOS_VIDEO_HEVC ? HFI_CODEC_HEVC : HFI_CODEC_H264);
	if (!service_ask(s, &p, HFI_MSG_SESSION_INIT_DONE, "beginning") || !service_properties(s)) {
		goto fails;
	}
	for (unsigned i = WORK_KEPT; i < WORK_ROOM; i++) {
		if (!service_buffer(s, i, true)) {
			goto fails;
		}
	}
	if (!service_simple(s, HFI_CMD_SESSION_LOAD, HFI_MSG_SESSION_LOAD_DONE, "loading") ||
	    !service_simple(s, HFI_CMD_SESSION_START, HFI_MSG_SESSION_START_DONE, "start")) {
		goto fails;
	}
	for (unsigned i = 0; i < SERVICE_ROOMS; i++) {
		if (!service_room(s, i)) {
			goto fails;
		}
	}
	if (s->failed) {
		goto fails;
	}
	a->room = z->room;
	a->places = SERVICE_PLACES;
	say("venus: session %u: %s, %u x %u, %u lines of %u bytes, %u.%03u a second, %u bits a second: begun in %llu ms\n", s->number,
	    a->codec == HAKIOS_VIDEO_HEVC ? "HEVC" : "H.264", a->width, a->height, s->lines, a->stride, a->fps_milli / 1000, a->fps_milli % 1000, a->bitrate,
	    (unsigned long long)(now_us() - s->began) / 1000);
	return 0;
fails:
	s->failed = true;
	return EIO;
}

/* Some lines of a surface shown to the unit, and the spare page where it will look further than they go. There was nothing
 * there before (service_picture_back()), so the SMMU has nothing to forget. */
static bool
service_show(uint32_t at, vm_offset_t from, uint32_t there, uint32_t bytes)
{
	const uint32_t pages = MIN(PART_PAGES(there), bytes);

	if (!space_enter(at - REGION_AT, from, pages)) {
		return false;
	}
	for (uint32_t more = pages; more < bytes; more += SPACE_PAGE) {
		if (!space_enter(at - REGION_AT + more, service_spare, SPACE_PAGE)) {
			return false;
		}
	}
	return true;
}

static int
service_picture(struct service_session *s, const struct hakios_video_picture *a)
{
	const uint32_t stride = s->asked.stride, colour_lines = ((s->asked.height + 1) / 2 + 15) & ~15u;
	struct hakios_video_shape shape;
	struct hfi_packet p;
	uint32_t at;
	unsigned i;
	void *held;

	for (i = 0; i < SERVICE_PLACES && s->place[i].held != NULL; i++) {
	}
	if (i == SERVICE_PLACES) {
		return EAGAIN;
	}
	if ((held = hakios_video_hold(a->surface, &shape)) == NULL) {
		return EINVAL;
	}
	/* (the unit counts the colours' place from the light's: whole lines behind it. Each plane is shown to it there, from wherever
	 * it is, as long as that is the beginning of a page) */
	if (shape.width != s->asked.width || shape.height != s->asked.height || shape.plane[0].stride != stride || shape.plane[1].stride != stride ||
	    ((shape.plane[0].at | shape.plane[1].at) & (SPACE_PAGE - 1)) != 0 || (stride * s->lines & (SPACE_PAGE - 1)) != 0 ||
	    shape.plane[0].lines < s->asked.height || shape.plane[1].lines < (s->asked.height + 1) / 2) {
		hakios_video_drop(held);
		return EOPNOTSUPP;
	}
	at = s->pictures_at + i * s->picture_bytes;
	hakios_cache_clean(shape.plane[0].at, shape.plane[0].at + stride * shape.plane[0].lines);
	hakios_cache_clean(shape.plane[1].at, shape.plane[1].at + stride * shape.plane[1].lines);
	if (!service_show(at, shape.plane[0].at, stride * shape.plane[0].lines, stride * s->lines) ||
	    !service_show(at + stride * s->lines, shape.plane[1].at, stride * shape.plane[1].lines, PART_PAGES(stride * colour_lines))) {
		service_fails(why);
		hakios_video_drop(held);
		return EIO;
	}
	s->place[i].held = held;
	if (a->flags & HAKIOS_VIDEO_KEY) {
		hfi_begin(&p, HFI_CMD_SESSION_SET_PROPERTY);
		hfi_add(&p, s->id);
		hfi_add(&p, 1);
		hfi_add(&p, 0x2006004);                 /* HFI_PROPERTY_CONFIG_VENC_REQUEST_SYNC_FRAME */
		hfi_add(&p, 1);
		if (!tell(&p)) {
			service_fails(why);
			return EIO;
		}
	}
	hfi_begin(&p, HFI_CMD_SESSION_PICTURE);
	hfi_add(&p, s->id);
	hfi_add(&p, 0);
	hfi_add(&p, (uint32_t)(a->time >> 32));
	hfi_add(&p, (uint32_t)a->time);
	hfi_add(&p, 0);
	hfi_add(&p, 0);
	hfi_add(&p, 0);
	hfi_add(&p, s->picture_bytes);
	hfi_add(&p, s->picture_bytes);
	hfi_add(&p, 0);
	hfi_add(&p, i);
	hfi_add(&p, at);
	hfi_add(&p, 0);
	hfi_add(&p, 0);
	if (!tell(&p)) {
		service_fails(why);
		return EIO;
	}
	s->given++;
	wakeup(&service_session);
	return 0;
}

static int
service_take(struct service_session *s, struct hakios_video_take *a)
{
	const uint64_t until = now_us() + MIN(a->wait_ms, 10000u) * 1000ull;
	uint32_t room;
	int error;

	a->bytes = a->flags = a->last = 0;
	while (s->ready_count == 0) {
		if (s->failed || ending) {
			return EIO;
		}
		if (s->last_back) {
			a->last = 1;
			return 0;
		}
		if (now_us() >= until) {
			return EAGAIN;
		}
		if ((error = service_wait(PZERO | PCATCH, s->given > s->taken || s->ended ? 1 : 20)) != 0) {
			return error;
		}
		service_listen();
	}
	a->bytes = s->ready[0].bytes;
	a->flags = s->ready[0].flags;
	a->time = s->ready[0].time;
	if (a->room < a->bytes) {
		return ENOSPC;
	}
	room = s->ready[0].room;
	hakios_cache_invalidate(s->work[WORK_ROOM + room].memory, s->work[WORK_ROOM + room].memory + a->bytes);
	if ((error = copyout((const void *)s->work[WORK_ROOM + room].memory, (user_addr_t)a->to, a->bytes)) != 0) {
		return error;
	}
	s->ready_count--;
	for (unsigned r = 0; r < s->ready_count; r++) {
		s->ready[r] = s->ready[r + 1];
	}
	s->taken++;
	s->taken_bytes += a->bytes;
	if (!s->last_back && !s->failed && !service_room(s, room)) {
		service_fails(why);
	}
	return 0;
}

static int
service_end(struct service_session *s)
{
	struct hfi_packet p;

	if (s->ended) {
		return 0;
	}
	hfi_begin(&p, HFI_CMD_SESSION_PICTURE);         /* (no picture, and the last: what is held back comes then, and a room with the end) */
	hfi_add(&p, s->id);
	hfi_add(&p, 0);
	hfi_add(&p, 0);
	hfi_add(&p, 0);
	hfi_add(&p, HFI_FLAG_END);
	for (unsigned w = 0; w < 4; w++) {
		hfi_add(&p, 0);
	}
	hfi_add(&p, 0);
	hfi_add(&p, SERVICE_PLACES);
	hfi_add(&p, HFI_NO_PICTURE);
	hfi_add(&p, 0);
	hfi_add(&p, 0);
	s->ended = true;
	if (!tell(&p)) {
		service_fails(why);
		return EIO;
	}
	wakeup(&service_session);
	return 0;
}

static int
service_set(struct service_session *s, const struct hakios_video_set *a)
{
	struct hfi_packet p;

	if (a->bitrate < 50000 || a->bitrate > 100000000) {
		return EINVAL;
	}
	hfi_begin(&p, HFI_CMD_SESSION_SET_PROPERTY);
	hfi_add(&p, s->id);
	hfi_add(&p, 1);
	hfi_add(&p, 0x2006001);
	hfi_add(&p, a->bitrate);
	hfi_add(&p, 0);
	if (!tell(&p)) {
		service_fails(why);
		return EIO;
	}
	return 0;
}

/* ---- the devices ---- */

static int
videodev_open(dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	struct service_session *s;
	int error = 0;

	if (minor(dev) >= HAKIOS_VIDEO_DEVICES) {
		return ENXIO;
	}
	s = &service_session[minor(dev)];
	lck_mtx_lock(&service_lock);
	if (service_broken || ending) {
		error = ENXIO;
	} else if (s->open || s->begun) {               /* (begun and closed: its memory is the unit's until that is off) */
		error = EBUSY;
	} else if ((error = service_unit_on()) == 0) {  /* (here and not at BEGIN: who cannot have it is told before it counts on it) */
		s->open = true;
		s->failed = false;
	}
	lck_mtx_unlock(&service_lock);
	return error;
}

static int
videodev_close(dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	struct service_session *s = &service_session[minor(dev)];

	lck_mtx_lock(&service_lock);
	service_session_end(s);
	s->open = false;
	service_rested = now_us();
	wakeup(&service_session);
	lck_mtx_unlock(&service_lock);
	return 0;
}

static int
videodev_ioctl(dev_t dev, u_long command, caddr_t data, __unused int flags, __unused struct proc *p)
{
	struct service_session *s = &service_session[minor(dev)];
	int error;

	lck_mtx_lock(&service_lock);
	service_listen();
	if (ending) {
		error = ENXIO;
	} else if (command == HAKIOS_VIDEO_BEGIN) {
		error = service_begin(s, (struct hakios_video_begin *)(void *)data);
	} else if (!s->begun) {
		error = s->failed ? EIO : EINVAL;
	} else if (command == HAKIOS_VIDEO_TAKE) {
		error = service_take(s, (struct hakios_video_take *)(void *)data);
	} else if (s->failed) {
		error = EIO;
	} else if (command == HAKIOS_VIDEO_PICTURE) {
		error = s->ended ? EINVAL : service_picture(s, (const struct hakios_video_picture *)(void *)data);
	} else if (command == HAKIOS_VIDEO_END) {
		error = service_end(s);
	} else if (command == HAKIOS_VIDEO_SET) {
		error = service_set(s, (const struct hakios_video_set *)(void *)data);
	} else {
		error = ENOTTY;
	}
	lck_mtx_unlock(&service_lock);
	return error;
}

static const struct cdevsw videodev_cdevsw = {
	.d_open = videodev_open, .d_close = videodev_close, .d_read = eno_rdwrt, .d_write = eno_rdwrt,
	.d_ioctl = videodev_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

/* The unit switched off when it has rested for long enough, and when the run ends. */
static void
service_thread(__unused void *parameter, __unused wait_result_t result)
{
	struct timespec second = { 1, 0 };

	lck_mtx_lock(&service_lock);
	while (!ending) {
		bool wanted = false;

		for (unsigned i = 0; i < HAKIOS_VIDEO_DEVICES; i++) {
			wanted = wanted || service_session[i].open;
		}
		if (service_on && !wanted && (service_sick || now_us() - service_rested >= SERVICE_REST_S * 1000000ull)) {
			service_unit_off();
		}
		(void)msleep((void *)(uintptr_t)&steps_run, &service_lock, PZERO, "hakios-video-rest", &second);
	}
	service_unit_off();
	wakeup(&service_session);
	lck_mtx_unlock(&service_lock);
	steps_run = false;
	thread_terminate(current_thread());
}

static bool
service_init(void)
{
	thread_t thread;
	int major;

	if (kmem_alloc(kernel_map, &service_spare, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return no("no memory");
	}
	hakios_cache_flush(service_spare, service_spare + PAGE_SIZE);
	if (!region_make()) {
		region_off();
		return false;
	}
	region.kept = true;
	pause_ms = 0;
	begin_us = SERVICE_BEGIN_US;
	step = 9;                                       /* (in the lines the steps' own code says) */
	region.space = HFI_REGION_SAID + HAKIOS_VIDEO_DEVICES * SERVICE_WINDOW;
	steps_run = true;
	if (kernel_thread_start(service_thread, NULL, &thread) != KERN_SUCCESS) {
		steps_run = false;
		return no("no thread");
	}
	thread_set_thread_name(thread, "venus: for programs");
	thread_deallocate(thread);
	major = cdevsw_add(-1, &videodev_cdevsw);
	for (int i = 0; i < HAKIOS_VIDEO_DEVICES; i++) {
		if (major < 0 || devfs_make_node(makedev(major, i), DEVFS_CHAR, SERVICE_OWNER, GID_WHEEL, 0600, "hakios-video%d", i) == NULL) {
			return no("no device");
		}
	}
	say("venus: /dev/hakios-video0 to %u: the encoder, for whoever opens them\n", HAKIOS_VIDEO_DEVICES - 1);
	return true;
}

#endif /* HAKIOS_VENUS_SERVICE_H */
