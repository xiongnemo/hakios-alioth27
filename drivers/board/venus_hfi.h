/*
 * How the SM8250's video unit is spoken to: Qualcomm's "host firmware interface" in its first generation, which the
 * firmware of that unit (VIDEO.VPU.1.0) has. Three rings in memory both sides see -- our commands, its messages, its
 * debug text --, behind a table that says where they are, and packets of 32-bit words in them: {bytes, type, ...}.
 *
 * Nothing here touches a register, and nothing here waits. The driver that does is board/venus.c.
 *
 * The other side is a processor with a program of its own. An index, a length or a count it wrote is checked before it is
 * used, a packet is copied out whole before any of it is looked at, and each word in the shared memory is read once.
 *
 * From Linux: drivers/media/platform/qcom/venus (v6.12: hfi_venus.c has the rings, hfi_helper.h the numbers) and
 * drivers/media/platform/qcom/iris (v6.18: iris_hfi_gen1_*), and the same in the phone's own kernel
 * (techpack/video/msm/vidc: hfi_common.c, vidc_hfi_helper.h). Where the three differ it is said.
 */
#ifndef HAKIOS_VENUS_HFI_H
#define HAKIOS_VENUS_HFI_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cache.h"

enum { HFI_COMMANDS, HFI_MESSAGES, HFI_DEBUG, HFI_RINGS };

/* ---- the shared region ---- */

struct hfi_ring {                               /* hfi_venus.c: struct hfi_queue_header. Indices and size count words */
	uint32_t status, address, type, size, packet_size, dropped, read_mark, write_mark;
	uint32_t read_request;                  /* its reader has found it empty, and wants to be told of more */
	uint32_t write_request;                 /* its writer has found it full, and wants to be told of room */
	uint32_t read_irq, write_irq, read, write;
};
struct hfi_table {
	uint32_t version, size, first, ring_size, rings, active;
	struct hfi_ring ring[HFI_RINGS];
};
_Static_assert(sizeof(struct hfi_ring) == 56 && sizeof(struct hfi_table) == 24 + 3 * 56, "as the firmware reads them");

#define HFI_RING_BYTES          (1024u * 50 * 16)       /* IFACEQ_QUEUE_SIZE, and VIDC_IFACEQ_QUEUE_SIZE */
#define HFI_RING_WORDS          (HFI_RING_BYTES / 4)
#define HFI_TABLE_AND_RINGS     ((uint32_t)((sizeof(struct hfi_table) + HFI_RINGS * HFI_RING_BYTES + 4095) & ~4095u))
#define HFI_CRASH_BYTES         4096u           /* "SFR": where a firmware that gives up writes why; its first word is its size */
#define HFI_REGION_BYTES        (HFI_TABLE_AND_RINGS + HFI_CRASH_BYTES)         /* what is memory */
#define HFI_REGION_SAID         ((HFI_REGION_BYTES + 0xfffffu) & ~0xfffffu)     /* what is said: the unit takes megabytes only */
#define HFI_RING_TYPE           0x01010000u     /* IFACEQ_DFLT_QHDR */
#define HFI_MOST_WORDS          (12u * 1024 / 4)        /* IFACEQ_VAR_HUGE_PKT_SIZE: no message is longer */

static inline uint32_t hfi_get(const volatile uint32_t *at) { return *at; }
static inline void hfi_set(volatile uint32_t *at, uint32_t value) { *at = value; }

static inline volatile struct hfi_table *
hfi_table(volatile void *region)
{
	return (volatile struct hfi_table *)region;
}

static inline volatile uint32_t *
hfi_ring_words(volatile void *region, unsigned ring)
{
	return (volatile uint32_t *)((volatile uint8_t *)region + sizeof(struct hfi_table) + ring * HFI_RING_BYTES);
}

/* The region made ready, before the firmware is let go: `address' is where the unit sees it. It is all zeroes already. */
static inline void
hfi_region_make(volatile void *region, uint32_t address)
{
	volatile struct hfi_table *table = hfi_table(region);

	hfi_set(&table->version, 0);
	hfi_set(&table->size, sizeof(struct hfi_table));
	hfi_set(&table->first, (uint32_t)__builtin_offsetof(struct hfi_table, ring));
	hfi_set(&table->ring_size, sizeof(struct hfi_ring));
	hfi_set(&table->rings, HFI_RINGS);
	hfi_set(&table->active, HFI_RINGS);
	for (unsigned i = 0; i < HFI_RINGS; i++) {
		volatile struct hfi_ring *ring = &table->ring[i];

		hfi_set(&ring->status, 1);
		hfi_set(&ring->address, address + (uint32_t)sizeof(struct hfi_table) + i * HFI_RING_BYTES);
		hfi_set(&ring->type, HFI_RING_TYPE | i);
		hfi_set(&ring->size, HFI_RING_WORDS);
		hfi_set(&ring->packet_size, 0);         /* (packets of any length) */
		hfi_set(&ring->read_mark, 1);
		hfi_set(&ring->write_mark, 1);
		hfi_set(&ring->read_request, i != HFI_DEBUG);   /* (its debug text is not worth an interrupt) */
		hfi_set(&ring->write_request, 0);
		hfi_set(&ring->read, 0);
		hfi_set(&ring->write, 0);
	}
	hfi_set((volatile uint32_t *)((volatile uint8_t *)region + HFI_TABLE_AND_RINGS), HFI_CRASH_BYTES);
	hakios_barrier();
}

/* ---- a packet, made and sent ---- */

#define HFI_PACKET_WORDS        64u             /* the longest of ours is shorter */

struct hfi_packet {
	uint32_t words;
	bool overflow;                          /* a word did not fit: not sent */
	uint32_t word[HFI_PACKET_WORDS];
};

static inline void
hfi_add(struct hfi_packet *p, uint32_t value)
{
	if (p->words >= HFI_PACKET_WORDS) {
		p->overflow = true;
		return;
	}
	p->word[p->words++] = value;
}

static inline void
hfi_begin(struct hfi_packet *p, uint32_t type)
{
	p->words = 0;
	p->overflow = false;
	hfi_add(p, 0);                          /* (its length: hfi_send()) */
	hfi_add(p, type);
}

enum hfi_sent { HFI_SENT, HFI_NO_ROOM, HFI_BROKEN };

/*
 * The packet into our ring, whole or not at all, and the ring's index moved once it is there. A ring is never filled to
 * the last word (as Linux's venus and the phone's kernel have it; iris fills it, and a full ring then looks empty).
 * HFI_BROKEN: the firmware has written an index that cannot be.
 */
static inline enum hfi_sent
hfi_send(volatile void *region, struct hfi_packet *p)
{
	volatile struct hfi_ring *ring = &hfi_table(region)->ring[HFI_COMMANDS];
	volatile uint32_t *to = hfi_ring_words(region, HFI_COMMANDS);
	const uint32_t read = hfi_get(&ring->read), write = hfi_get(&ring->write);
	uint32_t room, at;

	if (p->overflow || p->words < 2 || read >= HFI_RING_WORDS || write >= HFI_RING_WORDS) {
		return HFI_BROKEN;
	}
	room = write >= read ? HFI_RING_WORDS - (write - read) : read - write;
	if (room <= p->words) {
		hfi_set(&ring->write_request, 1);
		hakios_barrier();
		return HFI_NO_ROOM;
	}
	hfi_set(&ring->write_request, 0);
	p->word[0] = p->words * 4;
	at = write;
	for (uint32_t i = 0; i < p->words; i++) {
		hfi_set(to + at, p->word[i]);
		at = at + 1 == HFI_RING_WORDS ? 0 : at + 1;
	}
	hakios_barrier();                       /* (the packet is there before the index says so) */
	hfi_set(&ring->write, at);
	hakios_barrier();
	return HFI_SENT;
}

/*
 * The next packet of one of its rings, copied into `to' (HFI_MOST_WORDS of them): how many words; 0: the ring is empty;
 * -1: what is there is no packet, or an index cannot be, and nothing more of this ring is to be believed. *wants_room: the
 * firmware has found the ring full and is to be rung.
 */
static inline int
hfi_take(volatile void *region, unsigned which, uint32_t *to, bool *wants_room)
{
	volatile struct hfi_ring *ring = &hfi_table(region)->ring[which];
	const volatile uint32_t *from = hfi_ring_words(region, which);
	uint32_t read = hfi_get(&ring->read);
	const uint32_t write = hfi_get(&ring->write);
	uint32_t there, bytes, words;

	*wants_room = false;
	hakios_barrier();                       /* (the packet is read after the index that says it is there) */
	if (read >= HFI_RING_WORDS || write >= HFI_RING_WORDS) {
		return -1;
	}
	if (read == write) {
		hfi_set(&ring->read_request, which == HFI_MESSAGES);
		hakios_barrier();
		return 0;
	}
	there = write > read ? write - read : HFI_RING_WORDS - read + write;
	bytes = hfi_get(from + read);
	words = bytes / 4;
	if ((bytes & 3) != 0 || words < 2 || words > HFI_MOST_WORDS || words > there) {
		return -1;
	}
	for (uint32_t i = 0; i < words; i++) {
		to[i] = hfi_get(from + read);
		read = read + 1 == HFI_RING_WORDS ? 0 : read + 1;
	}
	to[0] = bytes;                          /* (the length that was checked, whatever is there by now) */
	hakios_barrier();
	hfi_set(&ring->read, read);
	hfi_set(&ring->read_request, which == HFI_MESSAGES && read == write);
	hakios_barrier();
	*wants_room = hfi_get(&ring->write_request) != 0;
	return (int)words;
}

/* ---- what is said ---- */

#define HFI_CMD_SYS_INIT                0x10001u
#define HFI_CMD_SYS_SET_PROPERTY        0x10005u
#define HFI_CMD_SYS_GET_PROPERTY        0x10006u

#define HFI_MSG_SYS_INIT_DONE           0x20001u
#define HFI_MSG_SYS_DEBUG               0x20004u        /* (its text comes in the debug ring) */
#define HFI_MSG_SYS_PROPERTY            0x2000au
#define HFI_MSG_EVENT                   0x21001u
#define HFI_EVENT_SYSTEM_ERROR          1u
#define HFI_EVENT_SESSION_ERROR         2u

/* Errors of a session's that Linux lets pass, the session going on (iris_hfi_gen1_event_session_error()): a setting, a kind of
 * buffer, a scale or an enlargement that this firmware does not have. */
static inline bool
hfi_error_is_mild(uint32_t error)
{
	return error == 0x1008 || error == 0x1010 || error == 0x1012 || error == 0x1013;
}

#define HFI_SYS_DEBUG                   1u
#define HFI_SYS_IMAGE_VERSION           6u
#define HFI_DEBUG_ERRORS                (0x08u | 0x10u) /* what Linux asks for: errors, and fatal ones */
#define HFI_DEBUG_TO_RING               1u

static inline void
hfi_sys_init(struct hfi_packet *p)
{
	hfi_begin(p, HFI_CMD_SYS_INIT);
	hfi_add(p, 1);                          /* HFI_VIDEO_ARCH_OX */
}

static inline void
hfi_sys_version(struct hfi_packet *p)
{
	hfi_begin(p, HFI_CMD_SYS_GET_PROPERTY);
	hfi_add(p, 1);
	hfi_add(p, HFI_SYS_IMAGE_VERSION);
}

static inline void
hfi_sys_debug(struct hfi_packet *p, uint32_t level)
{
	hfi_begin(p, HFI_CMD_SYS_SET_PROPERTY);
	hfi_add(p, 1);
	hfi_add(p, HFI_SYS_DEBUG);
	hfi_add(p, level);
	hfi_add(p, HFI_DEBUG_TO_RING);
}

/* ---- what it can do: the properties behind its answer to SYS_INIT ---- */

#define HFI_PARAM_FORMATS               0x1004u         /* {buffer, n, n of {format, planes, planes of 4 words}} */
#define HFI_PARAM_PROFILES              0x1006u         /* {n, n of {profile, level}} */
#define HFI_PARAM_CAPABILITIES          0x1007u         /* {n, n of {which, least, most, step}} */
#define HFI_PARAM_PROPERTIES            0x1008u         /* {n, n of them} */
#define HFI_PARAM_CODECS                0x1009u         /* {decoded, encoded} */
#define HFI_PARAM_NAL_FORMATS           0x100au         /* {which} */
#define HFI_PARAM_HEADER_SIZE           0x100du         /* {bytes} */
#define HFI_PARAM_CODEC_MASK            0x100eu         /* {codecs, 1 encoder 2 decoder}: what follows is theirs */
#define HFI_PARAM_MAX_SESSIONS          0x1010u         /* {sessions} */
#define HFI_PARAM_TME_VERSION           0x1016u         /* {version}: of the codec 0x8000, which finds motion and no more; neither is used */
#define HFI_PARAM_ALLOCATION            0x20100bu       /* {buffer, n, n of them} */

#define HFI_ENCODER                     1u
#define HFI_DECODER                     2u
#define HFI_CODEC_H264                  0x00000002u
#define HFI_CODEC_HEVC                  0x00002000u

#define HFI_CAP_WIDTH                   1u
#define HFI_CAP_HEIGHT                  2u
#define HFI_CAP_MACROBLOCKS             3u              /* in a picture */
#define HFI_CAP_MACROBLOCK_RATE         4u              /* a second */
#define HFI_CAP_KEPT                    5u

struct hfi_abilities {
	uint32_t decoded, encoded, sessions;    /* codecs as masks; 0: not said */
	uint32_t most[2][HFI_CAP_KEPT];         /* the encoder's most, H.264's and HEVC's, by HFI_CAP_...; 0: not said */
	uint32_t blocks;                        /* properties understood */
	uint32_t strange;                       /* the first word where a property was expected that is none known here ... */
	uint32_t strange_at;                    /* ... and its place, from 0; ~0: there was none */
};

/* How many words the property at `p' takes with its name; 0: none of those known, or one that goes past the end. */
static inline uint32_t
hfi_property_words(const uint32_t *p, uint32_t left)
{
	uint64_t n;

	if (left < 2) {
		return 0;
	}
	switch (p[0]) {
	case HFI_PARAM_NAL_FORMATS:
	case HFI_PARAM_HEADER_SIZE:
	case HFI_PARAM_MAX_SESSIONS:
	case HFI_PARAM_TME_VERSION:
		n = 2;
		break;
	case HFI_PARAM_CODECS:
	case HFI_PARAM_CODEC_MASK:
		n = 3;
		break;
	case HFI_PARAM_PROPERTIES:
		n = 2 + (uint64_t)p[1];
		break;
	case HFI_PARAM_PROFILES:
		n = 2 + 2 * (uint64_t)p[1];
		break;
	case HFI_PARAM_CAPABILITIES:
		n = 2 + 4 * (uint64_t)p[1];
		break;
	case HFI_PARAM_ALLOCATION:
		n = left < 3 ? 0 : 3 + (uint64_t)p[2];
		break;
	case HFI_PARAM_FORMATS:
		if (left < 3) {
			return 0;
		}
		n = 3;
		for (uint32_t i = 0; i < p[2]; i++) {
			if (n + 2 > left || p[n + 1] > 4) {
				return 0;
			}
			n += 2 + 4 * (uint64_t)p[n + 1];
		}
		break;
	default:
		return 0;
	}
	return n > left ? 0 : (uint32_t)n;
}

/*
 * The properties of `words' words, one after another. Linux's parser looks at every word in turn and takes what looks like
 * a property; here the first that is none ends the reading, and is told. False if nothing at all was understood.
 */
static inline bool
hfi_read_abilities(const uint32_t *p, uint32_t words, struct hfi_abilities *a)
{
	uint32_t codecs = 0, domains = 0;

	memset(a, 0, sizeof(*a));
	a->strange_at = ~0u;
	for (uint32_t at = 0, n; at < words; at += n) {
		const uint32_t *q = p + at;

		n = hfi_property_words(q, words - at);
		if (n == 0) {
			a->strange = q[0];
			a->strange_at = at;
			break;
		}
		a->blocks++;
		if (q[0] == HFI_PARAM_CODECS) {
			a->decoded = q[1];
			a->encoded = q[2];
		} else if (q[0] == HFI_PARAM_MAX_SESSIONS) {
			a->sessions = q[1];
		} else if (q[0] == HFI_PARAM_CODEC_MASK) {
			codecs = q[1];
			domains = q[2];
		} else if (q[0] == HFI_PARAM_CAPABILITIES && (domains & HFI_ENCODER)) {
			for (uint32_t i = 0; i < q[1]; i++) {
				const uint32_t which = q[2 + 4 * i], most = q[2 + 4 * i + 2];

				if (which != 0 && which < HFI_CAP_KEPT) {
					a->most[0][which] = codecs & HFI_CODEC_H264 ? most : a->most[0][which];
					a->most[1][which] = codecs & HFI_CODEC_HEVC ? most : a->most[1][which];
				}
			}
		}
	}
	return a->blocks != 0;
}

/* ---- text of the firmware's, made fit for a line of the log ---- */

/* Up to `length' bytes: a zero, a line's end and whatever is not printable ASCII become a space, and runs of them one. */
static inline char *
hfi_text(char *to, uint32_t room, const void *from, uint32_t length)
{
	const uint8_t *in = from;
	uint32_t n = 0;

	for (uint32_t i = 0; i < length && n + 1 < room; i++) {
		const bool fit = in[i] > 0x20 && in[i] <= 0x7e;

		if (fit || (n != 0 && to[n - 1] != ' ')) {
			to[n++] = fit ? (char)in[i] : ' ';
		}
	}
	while (n != 0 && to[n - 1] == ' ') {
		n--;
	}
	to[n] = 0;
	return to;
}

#endif /* HAKIOS_VENUS_HFI_H */
