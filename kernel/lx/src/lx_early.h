/* The handshake's first message when it comes before the driver has been told of the association. */
#ifndef HAKIOS_LX_EARLY_H
#define HAKIOS_LX_EARLY_H

#include <stdbool.h>
#include <stdint.h>
#ifdef _KERNEL
#include <linux/string.h>
#else
#include <string.h>
#endif

/*
 * An access point sends message 1 right behind its association response, while the driver is still being told of the
 * association. It used to be answered there and then (wifi_early=0). Mostly that answer was lost, message 1 came again 100 ms
 * later and all was well. At times the whole handshake went through early, and then the access point dropped the phone 3 s
 * after the join with reason 15, its handshake timed out, although it had acknowledged message 4 on the air. On a Redmi K40,
 * the 16.5 port's logs from November on: 56 of the 77 joins whose keys came within 60 ms ended so, none of the other 1202;
 * this port's of 2026-12-28 the same, 3 of 3 and none of 13.
 *
 *   wifi_early=1   it is left alone; the access point sends it again, and the answer goes out once the driver knows. What the
 *                  1202 had by chance
 *   wifi_early=2   the last one is kept and answered as soon as the driver knows, as wpa_supplicant does: 100 ms sooner
 *
 * There is only message 1, sent again, until we have answered. The caller holds the lock.
 */
enum { LX_EARLY_ANSWER, LX_EARLY_LEAVE, LX_EARLY_KEEP };

struct lx_early {
	unsigned mode;
	bool waiting;           /* the driver does not know yet */
	unsigned came;          /* messages not answered so far */
	unsigned length;        /* of the one kept; 0: none */
	uint8_t frame[256];     /* (message 1 is 113 bytes with its Ethernet header, 135 with a key's name in it) */
};

static inline void
lx_early_start(struct lx_early *e, unsigned mode)
{
	e->mode = mode;
	e->waiting = mode == LX_EARLY_LEAVE || mode == LX_EARLY_KEEP;
	e->came = e->length = 0;
}

/* true: not to be answered now */
static inline bool
lx_early_message(struct lx_early *e, const uint8_t *frame, unsigned length)
{
	if (!e->waiting) {
		return (false);
	}
	e->came++;
	if (e->mode == LX_EARLY_KEEP && length <= sizeof(e->frame)) {
		memcpy(e->frame, frame, length);
		e->length = length;
	}
	return (true);
}

/*
 * The driver knows. The message kept, into FRAME (as big as e->frame), and its length; 0 once there is none, and from then on
 * messages are answered as they come. Called until it says 0: one that comes while the one taken is being answered is kept
 * for the next call, so that only one thread at a time works on the handshake.
 */
static inline unsigned
lx_early_take(struct lx_early *e, uint8_t *frame)
{
	const unsigned length = e->length;

	if (length == 0) {
		e->waiting = false;
	} else {
		memcpy(frame, e->frame, length);
		e->length = 0;
	}
	return (length);
}

#endif
