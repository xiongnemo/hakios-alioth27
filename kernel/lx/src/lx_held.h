/* The handshake's message that comes before the driver has been told of the association, kept until it has. */
#ifndef HAKIOS_LX_HELD_H
#define HAKIOS_LX_HELD_H

#include <stdbool.h>
#include <stdint.h>
#ifdef _KERNEL
#include <linux/string.h>
#else
#include <string.h>
#endif

/*
 * An access point sends message 1 right behind its association response, while the driver is still being told of the
 * association. Answered there and then, our answers go out as the firmware takes the access point for an associated one:
 * often message 2 was lost (message 1 comes again 100 ms later, and all is well), and at times message 4, which cannot be
 * made good -- by the time message 3 comes again our key is in, the answer goes out ciphered, the access point has no key
 * to read it with and shows us the door after 3 s (reason 15; a K40 on 2026-12-28: both of the two joins whose keys came
 * within 35 ms, none of the twelve later than 120). So nothing is answered before the driver knows, as wpa_supplicant
 * keeps such a frame until the association is reported to it.
 *
 * One message is kept, the last: there is only message 1, sent again, until we have answered. The caller holds the lock.
 */
struct lx_held {
	bool holding;
	unsigned length;	/* 0: none */
	uint8_t frame[256];	/* (message 1 is 113 bytes with its Ethernet header, 135 with a key's name in it) */
};

static inline void
lx_held_start(struct lx_held *h, bool on)
{
	h->holding = on;
	h->length = 0;
}

/* true: not to be answered now */
static inline bool
lx_held_keep(struct lx_held *h, const uint8_t *frame, unsigned length)
{
	if (!h->holding) {
		return (false);
	}
	if (length <= sizeof(h->frame)) {
		memcpy(h->frame, frame, length);
		h->length = length;
	}
	return (true);
}

/*
 * The message kept, into FRAME (as big as h->frame), and its length; 0 once there is none, and from then on messages are
 * answered as they come. Called until it says 0: one that comes while the one taken is being answered is kept for the
 * next call, so that only one thread at a time works on the handshake.
 */
static inline unsigned
lx_held_take(struct lx_held *h, uint8_t *frame)
{
	const unsigned length = h->length;

	if (length == 0) {
		h->holding = false;
	} else {
		memcpy(frame, h->frame, length);
		h->length = 0;
	}
	return (length);
}

#endif
