/*
 * One made-up picture through the video unit's H.264 encoder: the fifth of its steps, included once by board/venus.c behind
 * everything that powers the unit and talks to it.
 *
 * The session is the one Linux's iris driver makes on this SoC (v6.18: iris_hfi_gen1_command.c, iris_venc.c,
 * iris_platform_sm8250.c), property for property, in its order. The packets are the same in the phone's own kernel
 * (techpack/video/msm/vidc: vidc_hfi.h). How large the memory must be that the unit works in comes from both, each run over
 * this picture's size (iris_vpu_buffer.c, msm_vidc_buffer_calculations.c): the larger is taken where they differ.
 *
 * The picture is 640 x 480, which is whole in everything the unit wants -- 128 across, 32 down, macroblocks of 16 -- so that
 * nothing is cut or padded, and has bars of even colour, so that a decoder's result says at once whether a line, a plane or
 * a colour went astray, and the stream is short enough for the log. tools/venus-stream.py takes it out of there again, and
 * knows what the picture was.
 */
#ifndef HAKIOS_VENUS_ENCODE_H
#define HAKIOS_VENUS_ENCODE_H

#include <libkern/crc.h>

#define ENCODE_WIDTH            640u
#define ENCODE_HEIGHT           480u
#define ENCODE_SESSION          0x6b343031u     /* any number that is not 0 */
#define ENCODE_TO_LOG           (8u << 10)      /* this much of the stream */

#define HFI_CMD_SESSION_INIT            0x10007u
#define HFI_CMD_SESSION_END             0x10008u
#define HFI_CMD_SESSION_SET_PROPERTY    0x11001u
#define HFI_CMD_SESSION_SET_BUFFERS     0x11002u
#define HFI_CMD_SESSION_LOAD            0x211001u
#define HFI_CMD_SESSION_START           0x211002u
#define HFI_CMD_SESSION_STOP            0x211003u
#define HFI_CMD_SESSION_PICTURE         0x211004u       /* EMPTY_BUFFER: a picture to be encoded */
#define HFI_CMD_SESSION_ROOM            0x211005u       /* FILL_BUFFER: room for what comes of it */
#define HFI_CMD_SESSION_FREE_BUFFERS    0x21100bu
#define HFI_CMD_SESSION_UNLOAD          0x21100cu
#define HFI_MSG_SESSION_INIT_DONE       0x20006u
#define HFI_MSG_SESSION_END_DONE        0x20007u
#define HFI_MSG_SESSION_LOAD_DONE       0x221001u
#define HFI_MSG_SESSION_START_DONE      0x221002u
#define HFI_MSG_SESSION_STOP_DONE       0x221003u
#define HFI_MSG_SESSION_PICTURE_DONE    0x221007u
#define HFI_MSG_SESSION_ROOM_DONE       0x221008u
#define HFI_MSG_SESSION_UNLOAD_DONE     0x22100au
#define HFI_MSG_SESSION_FREED           0x22100cu
#define HFI_SYS_CODEC_POWER             5u              /* HFI_PROPERTY_SYS_CODEC_POWER_PLANE_CTRL */
#define HFI_INPUT                       1u
#define HFI_OUTPUT                      2u
#define HFI_NV12                        2u
#define HFI_FLAG_END                    0x1u
#define HFI_FLAG_CORRUPT                0x8u
#define HFI_FLAG_DROPPED                0x20000000u
#define HFI_PICTURE_I                   0x1u
#define HFI_PICTURE_IDR                 0x8u
#define HFI_NO_PICTURE                  0xdeadb000u     /* iris_hfi_gen1_session_drain(): no picture any more, "encode what you have" */

/* The memory the encoder is given: the picture, two rooms for what comes of it, and what it works in. */
enum { PART_PICTURE, PART_ROOM, PART_ROOM_2, PART_KEPT, PART_BINS, PART_LINES, PART_REFERENCES, PARTS };
static struct {
	const uint32_t kind, bytes;             /* kind: HFI_BUFFER_INTERNAL_PERSIST, _SCRATCH, _SCRATCH_1, _SCRATCH_2 */
	uint32_t at;                            /* where the unit sees it */
	vm_offset_t memory;
} part[PARTS] = {
	[PART_PICTURE] = { HFI_INPUT, 462848 },         /* iris_yuv_buffer_size_nv12(): both planes, on a page */
	[PART_ROOM] = { HFI_OUTPUT, 921600 }, [PART_ROOM_2] = { HFI_OUTPUT, 921600 },
	[PART_KEPT] = { 4, 204800 },                    /* iris 204800, the phone's kernel 102400 */
	[PART_BINS] = { 6, 23787008 },                  /* iris 23787008, the phone's kernel 19065344 */
	[PART_LINES] = { 7, 3624032 },                  /* both */
	[PART_REFERENCES] = { 8, 1921024 },             /* both */
};
#define PART_PAGES(bytes)       (((bytes) + 4095u) & ~4095u)
/* all of the unit's addresses a run of this step uses, from REGION_AT: the shared region's whole megabytes, then the parts */
#define ENCODE_SPACE            (HFI_REGION_SAID + 2 * 921600u + PART_PAGES(462848u) + PART_PAGES(204800u) + PART_PAGES(23787008u) + \
	                         PART_PAGES(3624032u) + PART_PAGES(1921024u))

/* ---- the picture ---- */

/* A point of it: plane 0 the light, 1 and 2 the two colours, each at half the lines and columns. */
static inline uint8_t
made_up(unsigned plane, uint32_t x, uint32_t y)
{
	const uint32_t bar = x * (plane == 0 ? 1 : 2) / (ENCODE_WIDTH / 8), line = y * (plane == 0 ? 1 : 2);

	if (plane == 1) {
		return bar & 1 ? 168 : 88;
	}
	if (plane == 2) {
		return bar & 2 ? 158 : 98;
	}
	return line < 16 ? 235 : line >= ENCODE_HEIGHT - 16 ? 16 : (uint8_t)(line < ENCODE_HEIGHT / 2 ? 40 + 24 * bar : 232 - 24 * bar);
}

static void
picture_make(uint8_t *to)
{
	uint8_t *colour = to + ENCODE_WIDTH * ENCODE_HEIGHT;

	for (uint32_t y = 0; y < ENCODE_HEIGHT; y++) {
		for (uint32_t x = 0; x < ENCODE_WIDTH; x++) {
			to[y * ENCODE_WIDTH + x] = made_up(0, x, y);
		}
	}
	for (uint32_t y = 0; y < ENCODE_HEIGHT / 2; y++) {
		for (uint32_t x = 0; x < ENCODE_WIDTH / 2; x++) {
			colour[y * ENCODE_WIDTH + 2 * x] = made_up(1, x, y);
			colour[y * ENCODE_WIDTH + 2 * x + 1] = made_up(2, x, y);
		}
	}
}

/* Which kinds of H.264 units are in the stream, a bit each: 7 the sequence's parameters, 8 a picture's, 5 a picture that needs
 * no other. */
static uint32_t
stream_kinds(const uint8_t *from, uint32_t bytes)
{
	uint32_t kinds = 0;

	for (uint32_t i = 0; i + 3 < bytes; i++) {
		if (from[i] == 0 && from[i + 1] == 0 && from[i + 2] == 1) {
			kinds |= 1u << (from[i + 3] & 0x1f);
		}
	}
	return kinds;
}

/* ---- the session ---- */

static bool
parts_on(void)
{
	uint32_t at = HFI_REGION_SAID;

	for (unsigned i = 0; i < PARTS; i++) {
		const uint32_t bytes = PART_PAGES(part[i].bytes);

		if (kmem_alloc(kernel_map, &part[i].memory, round_page(bytes), KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
			part[i].memory = 0;
			return no("no memory for the encoder");
		}
		if (i == PART_PICTURE) {
			picture_make((uint8_t *)part[i].memory);
		}
		hakios_cache_flush(part[i].memory, part[i].memory + round_page(bytes)); /* (the unit reads and writes memory, not our caches) */
		if (!space_show(at, part[i].memory, bytes)) {
			return false;
		}
		part[i].at = REGION_AT + at;
		at += bytes;
	}
	return true;
}

/* With the region's: once the SMMU is as it was. */
static void
parts_off(void)
{
	for (unsigned i = 0; i < PARTS; i++) {
		if (part[i].memory != 0) {
			kmem_free(kernel_map, part[i].memory, round_page(PART_PAGES(part[i].bytes)));
			part[i].memory = 0;
		}
	}
}

/* A command of the session's, and its answer: {bytes, type, session, error, ...}. */
static bool
session_ask(struct hfi_packet *p, uint32_t answer, const char *what)
{
	int words;

	if (!tell(p) || (words = wait_for(answer, 2000)) <= 0) {
		say("venus: %u: the session's %s is not answered\n", step, what);
		return false;
	}
	if (words < 4 || message[2] != ENCODE_SESSION || message[3] != 0) {
		say("venus: %u: the session's %s: %d words for session %#x, error %#x\n", step, what, words, message[2], words < 4 ? 0 : message[3]);
		return no("the firmware does not take a command of the session");
	}
	return true;
}

static void
session_begin(struct hfi_packet *p, uint32_t command)
{
	hfi_begin(p, command);
	hfi_add(p, ENCODE_SESSION);
}

static bool
session_simple(uint32_t command, uint32_t answer, const char *what)
{
	struct hfi_packet p;

	session_begin(&p, command);
	return session_ask(&p, answer, what);
}

/* iris_hfi_gen1_session_set_config_params() and then the properties of inst_fw_cap_sm8250_enc, as iris_set_properties() goes
 * through them. None is answered; one that is not taken comes back as an error of the session's. */
static bool
session_properties(void)
{
	static const struct { uint32_t id, words, value[16]; } properties[] = {
		{ 0x1002, 6, { HFI_INPUT, 2, ENCODE_WIDTH, ENCODE_HEIGHT, ENCODE_WIDTH, ENCODE_HEIGHT / 2 } },  /* each plane's stride and lines */
		{ 0x1001, 3, { HFI_INPUT, ENCODE_WIDTH, ENCODE_HEIGHT } }, { 0x1001, 3, { HFI_OUTPUT, ENCODE_WIDTH, ENCODE_HEIGHT } },
		{ 0x1003, 2, { HFI_INPUT, HFI_NV12 } },
		{ 0x201001, 3, { HFI_INPUT, 32, 32 } }, { 0x201001, 3, { HFI_OUTPUT, 32, 32 } },                /* buffers there may be */
		{ 0x2001, 2, { HFI_OUTPUT, 30u << 16 } },                               /* pictures a second */
		{ 0x1005, 2, { 0x4, 0x800 } },                                          /* HFI_H264_PROFILE_HIGH, HFI_H264_LEVEL_4 */
		{ 0x1015, 1, { 2 } },                                                   /* work mode: in two stages */
		{ 0x2006008, 1, { 1 } },                                                /* the parameters before every such picture */
		{ 0x2006001, 2, { 2000000, 0 } },                                       /* bits a second */
		{ 0x2005004, 1, { 0x1000003 } },                                        /* HFI_RATE_CONTROL_VBR_CFR */
		{ 0x2005002, 2, { 1, 0 } },                                             /* HFI_H264_ENTROPY_CAVLC */
		{ 0x2005009, 16, { 0x010101, 0xff, 7, 0, 0, 0, 0x333333, 0xff, 7, 0, 0, 0, 0, 0, 0, 0 } },      /* quantizers 1 to 51 */
	};

	for (unsigned i = 0; i < sizeof(properties) / sizeof(properties[0]); i++) {
		struct hfi_packet p;

		session_begin(&p, HFI_CMD_SESSION_SET_PROPERTY);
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

/* A buffer the encoder works in, given to it (not answered) or taken back (answered). */
static bool
session_buffer(unsigned i, bool give)
{
	struct hfi_packet p;

	session_begin(&p, give ? HFI_CMD_SESSION_SET_BUFFERS : HFI_CMD_SESSION_FREE_BUFFERS);
	hfi_add(&p, part[i].kind);
	hfi_add(&p, part[i].bytes);
	hfi_add(&p, 0);                         /* no data beside it */
	hfi_add(&p, give ? part[i].bytes : 1);  /* its least size, or: answer this */
	hfi_add(&p, 1);
	hfi_add(&p, part[i].at);
	return give ? tell(&p) : session_ask(&p, HFI_MSG_SESSION_FREED, "buffer, taken back");
}

static bool
session_room(unsigned i)
{
	struct hfi_packet p;

	session_begin(&p, HFI_CMD_SESSION_ROOM);
	hfi_add(&p, 0);                         /* stream */
	hfi_add(&p, 0);                         /* offset */
	hfi_add(&p, part[i].bytes);
	hfi_add(&p, 0);                         /* filled */
	hfi_add(&p, i);                         /* its name in the answer */
	hfi_add(&p, part[i].at);
	hfi_add(&p, 0);
	hfi_add(&p, 0);
	return tell(&p);
}

static bool
session_picture(bool last)
{
	struct hfi_packet p;

	session_begin(&p, HFI_CMD_SESSION_PICTURE);
	hfi_add(&p, 0);                         /* view */
	hfi_add(&p, 0);                         /* its time, upper half and lower */
	hfi_add(&p, 0);
	hfi_add(&p, last ? HFI_FLAG_END : 0);
	hfi_add(&p, 0);
	hfi_add(&p, 0);
	hfi_add(&p, last ? 0 : part[PART_PICTURE].bytes);
	hfi_add(&p, last ? 0 : part[PART_PICTURE].bytes);
	hfi_add(&p, 0);                         /* offset */
	hfi_add(&p, PART_PICTURE);
	hfi_add(&p, last ? HFI_NO_PICTURE : part[PART_PICTURE].at);
	hfi_add(&p, 0);
	hfi_add(&p, 0);
	return tell(&p);
}

/* ---- what comes back ---- */

/* The stream into the log, 64 bytes a line, for tools/venus-stream.py. */
static void
stream_say(const uint8_t *from, uint32_t bytes)
{
	static const char digit[] = "0123456789abcdef";

	for (uint32_t at = 0; at < bytes && at < ENCODE_TO_LOG && !ending; at += 64) {
		char line[129];
		uint32_t n = 0;

		for (uint32_t i = at; i < at + 64 && i < bytes; i++) {
			line[n++] = digit[from[i] >> 4];
			line[n++] = digit[from[i] & 15];
		}
		line[n] = 0;
		say("venus: h264 %04x %s\n", at, line);
	}
}

/*
 * The encoder's answers until the picture is there: its parameters may come in a room of their own before it. Returns the
 * room it is in, or PARTS.
 */
static unsigned
stream_wait(uint32_t *bytes)
{
	const uint64_t began = now_us();
	bool hurried = false;

	for (;;) {
		const int words = next_message(1000);
		unsigned i;

		if (words < 0) {
			return PARTS;
		}
		if (words == 0) {
			if (ending || hurried) {
				(void)no(ending ? "the run ends" : "the encoder gives nothing back");
				return PARTS;
			}
			hurried = true;         /* (as Linux ends a stream: what is held back comes then) */
			say("venus: %u: nothing in a second: the encoder is told that this was the last\n", step);
			if (!session_picture(true)) {
				return PARTS;
			}
			continue;
		}
		if (message[1] == HFI_MSG_SESSION_PICTURE_DONE && words >= 8 && message[2] == ENCODE_SESSION) {
			if (message[7] == HFI_NO_PICTURE) {
				continue;
			}
			say("venus: %u: the picture is given back after %llu us, error %#x\n", step, (unsigned long long)(now_us() - began), message[3]);
			if (message[3] != 0) {
				(void)no("the encoder does not take the picture");
				return PARTS;
			}
			continue;
		}
		if (message[1] != HFI_MSG_SESSION_ROOM_DONE || words < 18 || message[2] != ENCODE_SESSION) {
			say("venus: %u: it also says %#x in %d words\n", step, message[1], words);
			continue;
		}
		i = message[14];
		say("venus: %u: room %u back after %llu us: error %#x, flags %#x, %u bytes at %u, kind %#x\n", step, i, (unsigned long long)(now_us() - began),
		    message[5], message[6], message[12], message[10], message[15]);
		if ((i != PART_ROOM && i != PART_ROOM_2) || message[16] != part[i].at || message[10] != 0 || message[12] > part[i].bytes) {
			(void)no("the encoder gives back what it was not given");
			return PARTS;
		}
		if (message[5] != 0 || (message[6] & (HFI_FLAG_CORRUPT | HFI_FLAG_DROPPED)) != 0) {
			(void)no("the encoder has not encoded the picture");
			return PARTS;
		}
		if (message[12] == 0) {
			if (message[6] & HFI_FLAG_END) {
				(void)no("the encoder has come to its end without a picture");
				return PARTS;
			}
			continue;
		}
		hakios_cache_invalidate(part[i].memory, part[i].memory + message[12]);  /* (what the unit wrote, not what our caches kept) */
		if (message[15] & (HFI_PICTURE_I | HFI_PICTURE_IDR)) {
			*bytes = message[12];
			return i;
		}
		stream_say((const uint8_t *)part[i].memory, message[12]);       /* (its parameters alone) */
	}
}

static bool
step_encode(void)
{
	struct hfi_packet p;
	const uint8_t *stream;
	uint32_t bytes = 0, kinds;
	unsigned room;

	announce("give the unit the encoder's memory, and encode one made-up picture of 640 x 480 as H.264");
	if (!parts_on()) {
		return false;
	}
	/* the codec's domain stays on while this runs, and the firmware is told not to switch it (Linux: pkt_sys_power_control()) */
	hfi_begin(&p, HFI_CMD_SYS_SET_PROPERTY);
	hfi_add(&p, 1);
	hfi_add(&p, HFI_SYS_CODEC_POWER);
	hfi_add(&p, 0);
	if (!tell(&p)) {
		return false;
	}
	session_begin(&p, HFI_CMD_SESSION_INIT);
	hfi_add(&p, HFI_ENCODER);
	hfi_add(&p, HFI_CODEC_H264);
	if (!session_ask(&p, HFI_MSG_SESSION_INIT_DONE, "beginning") || !session_properties()) {
		return false;
	}
	for (unsigned i = PART_KEPT; i < PARTS; i++) {
		if (!session_buffer(i, true)) {
			return false;
		}
	}
	if (!session_simple(HFI_CMD_SESSION_LOAD, HFI_MSG_SESSION_LOAD_DONE, "loading") ||
	    !session_simple(HFI_CMD_SESSION_START, HFI_MSG_SESSION_START_DONE, "start") || !session_room(PART_ROOM) || !session_room(PART_ROOM_2) ||
	    !session_picture(false)) {
		return false;
	}
	room = stream_wait(&bytes);
	if (room == PARTS) {
		where_it_stands();
		return false;
	}
	stream = (const uint8_t *)part[room].memory;
	kinds = stream_kinds(stream, bytes);
	stream_say(stream, bytes);
	say("venus: step=5 the picture is %u bytes of H.264, crc %08x, its parts' kinds %#x%s\n", bytes, crc32(0, stream, bytes), kinds,
	    bytes > ENCODE_TO_LOG ? "; NOT ALL OF IT IS IN THE LOG" : "");
	if ((kinds & 1u << 5) == 0) {
		return no("what the encoder gave is no H.264 picture");
	}
	if (!session_simple(HFI_CMD_SESSION_STOP, HFI_MSG_SESSION_STOP_DONE, "stop") ||
	    !session_simple(HFI_CMD_SESSION_UNLOAD, HFI_MSG_SESSION_UNLOAD_DONE, "unloading")) {
		return false;
	}
	for (unsigned i = PART_KEPT; i < PARTS; i++) {
		if (!session_buffer(i, false)) {
			return false;
		}
	}
	return session_simple(HFI_CMD_SESSION_END, HFI_MSG_SESSION_END_DONE, "end") && (space_clean() || no("the SMMU has refused the unit something"));
}

#endif /* HAKIOS_VENUS_ENCODE_H */
