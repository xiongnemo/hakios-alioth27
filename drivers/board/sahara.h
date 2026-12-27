/*
 * Sahara, the protocol a Qualcomm chip's boot loader asks its host for images with: an SDX55's does over MHI's channels 2
 * and 3 once its boot ROM has run what it was given (board/sdx55.c). The host's side only, and nothing of the way the
 * packets go: one the chip sent comes in at sahara_input(), ours go out through `send', and the images, by the chip's
 * numbers for them, come from `image'.
 *
 *   the chip says                     and is answered
 *   HELLO (1)                         HELLO_RESP (2): version 2, the mode it named
 *   READ_DATA (3), READ_DATA64 (0x12) the bytes asked for, in packets of SAHARA_PACKET_MOST at most; RESET (7) when there is no
 *                                     such image, or the read goes past its end
 *   END_OF_IMAGE (4)                  DONE (5) if it went well; the image is let go either way
 *   DONE_RESP (6)                     nothing: mode 1 (all of them transferred) ends the session, 0 means that more follow
 *   RESET_RESP (8)                    nothing
 *   CMD_READY (0x0b)                  SWITCH_MODE (0x0c) to the transfer of images: a HELLO in command mode is answered, and no
 *                                     command is sent
 *   MEM_DEBUG (9, 0x10)               RESET: the chip has crashed and offers its memory, which is not taken
 *
 * Every number the chip sends is held to the image it names before it is used, and a packet that is not one of these in
 * its right length is answered with RESET. RESETS_MOST of those and the session is given up.
 *
 * The packets are Linux's (drivers/accel/qaic/sahara.c); what is said when, and the size of a packet, are the 16.5 port's
 * for the Redmi K40, whose SDX55 is booted this way every day.
 */
#ifndef HAKIOS_SAHARA_H
#define HAKIOS_SAHARA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
	SAHARA_HELLO = 0x01, SAHARA_HELLO_RESP = 0x02, SAHARA_READ_DATA = 0x03, SAHARA_END_OF_IMAGE = 0x04, SAHARA_DONE = 0x05,
	SAHARA_DONE_RESP = 0x06, SAHARA_RESET = 0x07, SAHARA_RESET_RESP = 0x08, SAHARA_MEM_DEBUG = 0x09, SAHARA_CMD_READY = 0x0b,
	SAHARA_SWITCH_MODE = 0x0c, SAHARA_MEM_DEBUG64 = 0x10, SAHARA_READ_DATA64 = 0x12,
};

#define SAHARA_VERSION          2
#define SAHARA_HELLO_LENGTH     0x30            /* (the longest packet either side sends that is not an image's bytes) */
#define SAHARA_MODE_PENDING     0               /* images to transfer */
#define SAHARA_MODE_COMPLETE    1               /* all transferred */
#define SAHARA_MODE_COMMAND     3               /* the chip wants commands first: switched back to the transfer */
/*
 * What one packet of an image's bytes carries, each a transfer of its own that fills one element of the SDX55's channel:
 * given packets of 0xffff bytes that went on from one element to the next, its loader took ten images and then stopped in
 * the middle of the modem's own, 84 MB asked for in one read.
 */
#define SAHARA_PACKET_MOST      0x8000u
#define SAHARA_READ_MOST        (256u << 20)    /* the most one read may ask for (the size of the image bounds it as well) */
#define SAHARA_PROGRESS         (16u << 20)     /* of a long read, a line every so many bytes */
#define SAHARA_RESETS_MOST      8
#define SAHARA_NO_IMAGE         UINT64_MAX

enum sahara_state { SAHARA_WAITING, SAHARA_TRANSFERRING, SAHARA_FINISHED, SAHARA_FAILED };

struct sahara {
	/* one packet out, whole; 0 when it went, else an errno, which ends the session */
	int (*send)(const void *bytes, uint32_t length);
	/* the image of that number: its bytes and size; NULL: there is none */
	const uint8_t *(*image)(uint64_t id, uint64_t *size);
	void (*say)(const char *what, uint64_t a, uint64_t b, uint64_t c);

	enum sahara_state state;
	uint64_t active;                        /* the image being read; SAHARA_NO_IMAGE: none */
	const uint8_t *data;
	uint64_t size;
	uint32_t mode;                          /* the chip's, from its last HELLO or DONE_RESP */
	uint32_t images_done, resets;
	uint64_t bytes_sent;
};

static inline uint32_t
sahara_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline uint64_t
sahara_le64(const uint8_t *p)
{
	return (uint64_t)sahara_le32(p) | (uint64_t)sahara_le32(p + 4) << 32;
}

static inline void
sahara_put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static inline void
sahara_begin(struct sahara *s, int (*send)(const void *, uint32_t), const uint8_t *(*image)(uint64_t, uint64_t *),
    void (*say)(const char *, uint64_t, uint64_t, uint64_t))
{
	*s = (struct sahara){ .send = send, .image = image, .say = say, .state = SAHARA_WAITING, .active = SAHARA_NO_IMAGE };
}

/* one of our short packets: its number, its length, and the words after them */
static inline int
sahara_answer(struct sahara *s, uint32_t command, uint32_t length)
{
	uint8_t out[SAHARA_HELLO_LENGTH] = { 0 };
	int error;

	sahara_put32(out, command);
	sahara_put32(out + 4, length);
	if (command == SAHARA_HELLO_RESP) {
		sahara_put32(out + 8, SAHARA_VERSION);
		sahara_put32(out + 12, 1);              /* the oldest version we speak */
		sahara_put32(out + 16, 0);              /* no error */
		sahara_put32(out + 20, s->mode);
	} else if (command == SAHARA_SWITCH_MODE) {
		sahara_put32(out + 8, SAHARA_MODE_PENDING);
	}
	error = s->send(out, length);
	if (error != 0) {
		s->state = SAHARA_FAILED;
	}
	return error;
}

static inline int
sahara_refuse(struct sahara *s, const char *why, uint64_t a, uint64_t b)
{
	s->say(why, a, b, s->active);
	if (++s->resets > SAHARA_RESETS_MOST) {
		s->say("sahara: too many resets: given up", s->resets, 0, 0);
		s->state = SAHARA_FAILED;
		return 0;
	}
	return sahara_answer(s, SAHARA_RESET, 0x08);
}

/* the bytes [offset, offset + length) of an image */
static inline int
sahara_read(struct sahara *s, uint64_t id, uint64_t offset, uint64_t length)
{
	uint64_t sent = 0;

	if (id != s->active) {
		uint64_t size = 0;
		const uint8_t *data;

		if (s->active != SAHARA_NO_IMAGE) {
			return sahara_refuse(s, "sahara: an image asked for while another is being read", id, s->active);
		}
		if (id == SAHARA_NO_IMAGE || (data = s->image(id, &size)) == NULL) {
			return sahara_refuse(s, "sahara: no such image", id, 0);
		}
		s->active = id;
		s->data = data;
		s->size = size;
	}
	/* (without adding the two: a sum of the chip's numbers could wrap) */
	if (length == 0 || length > SAHARA_READ_MOST || offset >= s->size || length > s->size - offset) {
		return sahara_refuse(s, "sahara: A READ PAST THE END OF THE IMAGE, or too long: offset, length", offset, length);
	}
	s->state = SAHARA_TRANSFERRING;
	while (sent < length) {
		uint32_t n = length - sent > SAHARA_PACKET_MOST ? SAHARA_PACKET_MOST : (uint32_t)(length - sent);
		int error = s->send(s->data + offset + sent, n);

		if (error != 0) {
			s->say("sahara: the image could not be sent: image, bytes of this read gone, error", id, sent, (uint64_t)error);
			s->state = SAHARA_FAILED;
			return error;
		}
		s->bytes_sent += n;
		sent += n;
		if (sent < length && sent % SAHARA_PROGRESS < n) {
			s->say("sahara: a long read: image, bytes sent, bytes left", id, sent, length - sent);
		}
	}
	return 0;
}

/* One packet of the chip's. 0, or what `send' said; `state' says whether the session goes on. */
static inline int
sahara_input(struct sahara *s, const uint8_t *p, uint32_t length)
{
	uint32_t command, wanted;

	if (length < 8 || sahara_le32(p + 4) != length) {
		return sahara_refuse(s, "sahara: a packet whose length is not what it says", length, length < 8 ? 0 : sahara_le32(p + 4));
	}
	command = sahara_le32(p);
	wanted = command == SAHARA_HELLO ? SAHARA_HELLO_LENGTH : command == SAHARA_READ_DATA ? 0x14 : command == SAHARA_READ_DATA64 ? 0x20 :
	    command == SAHARA_END_OF_IMAGE ? 0x10 : command == SAHARA_DONE_RESP ? 0x0c : length;
	if (length != wanted) {
		return sahara_refuse(s, "sahara: a packet of the wrong length for what it is: command, length", command, length);
	}
	switch (command) {
	case SAHARA_HELLO:
		s->mode = sahara_le32(p + 20);
		s->say("sahara: HELLO: version, oldest it speaks, mode", sahara_le32(p + 8), sahara_le32(p + 12), s->mode);
		if (sahara_le32(p + 12) > SAHARA_VERSION || (s->mode != SAHARA_MODE_PENDING && s->mode != SAHARA_MODE_COMPLETE &&
		    s->mode != SAHARA_MODE_COMMAND)) {
			return sahara_refuse(s, "sahara: a HELLO that cannot be answered: version, mode", sahara_le32(p + 12), s->mode);
		}
		s->state = SAHARA_TRANSFERRING;
		return sahara_answer(s, SAHARA_HELLO_RESP, SAHARA_HELLO_LENGTH);
	case SAHARA_READ_DATA:
		return sahara_read(s, sahara_le32(p + 8), sahara_le32(p + 12), sahara_le32(p + 16));
	case SAHARA_READ_DATA64:
		return sahara_read(s, sahara_le64(p + 8), sahara_le64(p + 16), sahara_le64(p + 24));
	case SAHARA_END_OF_IMAGE:
		if (s->active != SAHARA_NO_IMAGE && sahara_le32(p + 8) != s->active) {
			return sahara_refuse(s, "sahara: the end of another image than the one being read", sahara_le32(p + 8), 0);
		}
		s->active = SAHARA_NO_IMAGE;
		s->data = NULL;
		s->size = 0;
		if (sahara_le32(p + 12) != 0) {
			s->say("sahara: THE CHIP DOES NOT TAKE AN IMAGE: image, its error", sahara_le32(p + 8), sahara_le32(p + 12), 0);
			return 0;                       /* (it says itself what it does next) */
		}
		s->images_done++;
		return sahara_answer(s, SAHARA_DONE, 0x08);
	case SAHARA_DONE_RESP:
		s->mode = sahara_le32(p + 8);
		if (s->mode == SAHARA_MODE_COMPLETE) {
			s->say("sahara: all images transferred: how many, bytes", s->images_done, s->bytes_sent, 0);
			s->state = SAHARA_FINISHED;
		}
		return 0;
	case SAHARA_RESET_RESP:
		return 0;
	case SAHARA_CMD_READY:
		s->mode = SAHARA_MODE_PENDING;
		return sahara_answer(s, SAHARA_SWITCH_MODE, 0x0c);
	case SAHARA_MEM_DEBUG:
	case SAHARA_MEM_DEBUG64:
		return sahara_refuse(s, "sahara: THE CHIP HAS CRASHED and offers its memory: not taken", command, length);
	default:
		return sahara_refuse(s, "sahara: a command nothing here knows", command, length);
	}
}

#endif /* HAKIOS_SAHARA_H */