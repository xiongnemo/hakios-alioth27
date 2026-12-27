/*
 * MHI for an SDX55, the modem on the third PCIe port of an SM8250 phone (board/sdx55.c): board/mhi.h's protocol in the shape
 * this device wants it. That one is a radio's: half a megabyte of its firmware through the boot ROM and the rest through a
 * second engine, and one channel. This one's boot ROM takes the whole of its first program (the "SBL"), which asks for all
 * the others over a channel of its own (Sahara, board/sahara.h); the modem's own system (the "AMSS") then has channels for
 * the IPC router and for its file system. So: any channel, a buffer to each element of its ring, and transfers that take
 * several.
 *
 *   modem_mhi_probe()     what the device says of its registers, which must fit its window; reads only
 *   modem_mhi_boot()      the whole first program to the boot ROM
 *   modem_mhi_ready()     the device ready: the tables, three event rings, the state M0
 *   modem_mhi_open()      a channel started, and given buffers if the device sends on it
 *   modem_mhi_send()      bytes to the device; waits, bounded, for room
 *   modem_mhi_poll()      everything the device has said since: what came on a channel goes to its receive()
 *   modem_mhi_images()    the programs the first one asks for, until the modem's system runs
 *
 * Nothing here waits for an interrupt, no wait is without an end, and each ends when the run does (`ending'). One of these
 * calls at a time: the caller sees to it. receive() is called from modem_mhi_poll() and must not call back. 0, or an errno;
 * after EIO or ETIMEDOUT of the device's the link is `poisoned' and every call says EIO: only its reset helps then.
 *
 * What the device writes -- its places in the rings, the elements it names, lengths -- is held to what it was given before
 * it is used.
 *
 * Registers and rings: the MHI specification's as Linux's drivers/bus/mhi/common.h has them; the order, the channels'
 * settings and the waits are the 16.5 port's of the Redmi K40, whose modem runs through that code every day.
 */
#ifndef HAKIOS_MHI_SDX55_H
#define HAKIOS_MHI_SDX55_H

#include <libkern/libkern.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/errno.h>

#include "cache.h"
#include "sahara.h"

#define MODEM_EVENT_RINGS       3u              /* 0 the device's own, 1 the loader's and the file system's, 2 the router's */
#define MODEM_OPEN_MOST         6u              /* channels open at once */
#define MODEM_CONTEXTS          256u            /* the most channels a device can have */
#define MODEM_CONTEXT           11u             /* words of an entry of a table */

enum { MODEM_IN_PBL = 0, MODEM_IN_SBL = 1, MODEM_IN_AMSS = 2 };         /* which program of the device's runs */
enum { MODEM_TO_DEVICE = 1, MODEM_FROM_DEVICE = 2 };

struct modem_dma {
	void *bytes;                            /* our view */
	uint64_t address;                       /* the device's */
	size_t size;
};

struct modem_mhi_io {
	uint32_t bar_size;
	uint64_t window_first, window_last;     /* the device's addresses it may reach: both of them included */
	uint32_t (*read32)(uint32_t offset);
	void (*write32)(uint32_t offset, uint32_t value);
	int (*allocate)(size_t size, struct modem_dma *dma);    /* whole pages, zeroed, neither side's cache between; not given back */
	void (*rest_us)(uint32_t us);
	void (*say)(const char *what, uint64_t a, uint64_t b, uint64_t c);
	const volatile bool *ending;
};

/* bytes that came on a channel; `end' when they end what the device sent, and not only a buffer */
typedef void (*modem_receive_t)(const uint8_t *bytes, uint32_t length, bool end);

struct modem_ring {
	struct modem_dma dma;
	uint32_t elements;
	uint64_t rp, wp;                        /* ours, as the device's addresses */
};

struct modem_channel {
	bool open;
	uint8_t number, direction;
	uint32_t slot;                          /* bytes of each element's buffer */
	struct modem_ring ring;
	struct modem_dma buffers;               /* one slot to an element, at its index */
	modem_receive_t receive;
	uint32_t done, failed;
};

/* what the device is told of a channel before M0 */
struct modem_known {
	uint8_t number, direction, event_ring;
};

struct modem_mhi {
	const struct modem_mhi_io *io;
	uint32_t bhi, channel_bells, event_bells, channels;
	uint32_t state, environment;            /* as the device last said */
	uint32_t environment_event;             /* the last it said of its environment by itself */
	uint32_t states_said;
	bool poisoned, ready;
	uint64_t command_pending;
	int command_code;
	uint32_t events, link_requests, transfers;
	struct modem_dma image, channel_table, event_table, command_table;
	struct modem_ring commands, event[MODEM_EVENT_RINGS];
	struct modem_channel channel[MODEM_OPEN_MOST];
};

/* ---- registers and formats ---------------------------------------------------------------------------- */

#define MHIREGLEN               0x00
#define MHIVER                  0x08
#define MHICFG                  0x10            /* [31:24] hardware event rings, [23:16] event rings, [7:0] channels */
#define CHDBOFF                 0x18
#define ERDBOFF                 0x20
#define BHIOFF                  0x28
#define MHICTRL                 0x38
#define MHISTATUS               0x48
#define CCABAP                  0x58
#define ECABAP                  0x60
#define CRCBAP                  0x68
#define CRDB                    0x70
#define MHICTRLBASE             0x80
#define MHICTRLLIMIT            0x88
#define MHIDATABASE             0x98
#define MHIDATALIMIT            0xa0

#define SBHI_VERSION            0x04
#define SBHI_IMGADDR            0x08
#define SBHI_IMGSIZE            0x10
#define SBHI_IMGTXDB            0x18
#define SBHI_INTVEC             0x20
#define SBHI_EXECENV            0x28
#define SBHI_STATUS             0x2c            /* [31:30] 2 done, 3 failed */
#define SBHI_ERRCODE            0x30            /* ... and three words more after it */

#define MHIST_READY             (1u << 0)
#define MHIST_SYSERR            (1u << 2)
#define MHIST_STATE(r)          (((r) >> 8) & 0xff)
#define MHICTRL_RESET           (1u << 1)
#define MHIS_READY              1u
#define MHIS_M0                 2u

#define EV_STATE                0x20
#define EV_COMMAND_DONE         0x21
#define EV_TRANSFER_DONE        0x22
#define EV_ENVIRONMENT          0x40
#define EV_BANDWIDTH            0x50
#define CMD_START_CHANNEL       0x12
#define TYPE_TRANSFER           0x02
#define CODE_SUCCESS            1
#define CODE_EOT                2
#define CODE_OVERFLOW           3
#define CODE_EOB                4
#define CODE_OOB                5
#define CODE_DB_MODE            6
#define TRE_CHAIN               (1u << 0)       /* the transfer goes on in the next element */
#define TRE_IEOT                (1u << 9)       /* it ends here: say so */

#define COMMAND_ELEMENTS        128u
#define COMMAND_MS              5000u
#define CHANNEL_ENABLED         1u
#define CHANNEL_NO_BURST        (2u << 8)
#define DOORBELL_WAKE           127u            /* the channel doorbell that keeps the device awake */

static const uint32_t modem_event_elements[MODEM_EVENT_RINGS] = { 32, 256, 256 };
static const uint32_t modem_event_vectors[MODEM_EVENT_RINGS] = { 1, 2, 3 };    /* (raised, and taken by nobody) */

/* ---- small things -------------------------------------------------------------------------------------- */

static uint32_t
mm_rd(struct modem_mhi *m, uint32_t offset)
{
	return m->io->read32(offset);
}

static void
mm_wr(struct modem_mhi *m, uint32_t offset, uint32_t value)
{
	m->io->write32(offset, value);
}

/* the high half first: the low one is what a doorbell acts on */
static void
mm_wr64(struct modem_mhi *m, uint32_t offset, uint64_t value)
{
	mm_wr(m, offset + 4, (uint32_t)(value >> 32));
	mm_wr(m, offset, (uint32_t)value);
}

static void
mm_say(struct modem_mhi *m, const char *what, uint64_t a, uint64_t b, uint64_t c)
{
	m->io->say(what, a, b, c);
}

static bool
mm_cut_short(const struct modem_mhi *m)
{
	return m->io->ending != NULL && *m->io->ending;
}

static bool
mm_in_bar(const struct modem_mhi *m, uint32_t from, uint32_t length)
{
	return !(from & 3) && from <= m->io->bar_size && length <= m->io->bar_size - from;
}

static uint64_t
mm_get64(const volatile uint32_t *words, unsigned at)
{
	return words[at] | (uint64_t)words[at + 1] << 32;
}

static void
mm_set64(volatile uint32_t *words, unsigned at, uint64_t value)
{
	words[at] = (uint32_t)value;
	words[at + 1] = (uint32_t)(value >> 32);
}

static volatile uint32_t *
mm_entry(struct modem_dma *table, unsigned index)
{
	return (volatile uint32_t *)table->bytes + index * MODEM_CONTEXT;
}

static uint64_t
mm_length(const struct modem_ring *r)
{
	return (uint64_t)r->elements * 16;
}

static bool
mm_in_ring(const struct modem_ring *r, uint64_t pointer)
{
	return pointer >= r->dma.address && pointer < r->dma.address + mm_length(r) && !((pointer - r->dma.address) & 15);
}

static uint64_t
mm_next(const struct modem_ring *r, uint64_t pointer)
{
	pointer += 16;
	return pointer == r->dma.address + mm_length(r) ? r->dma.address : pointer;
}

static uint32_t
mm_index(const struct modem_ring *r, uint64_t pointer)
{
	return (uint32_t)((pointer - r->dma.address) / 16);
}

static volatile uint32_t *
mm_element(const struct modem_ring *r, uint64_t pointer)
{
	return (volatile uint32_t *)(void *)((uint8_t *)r->dma.bytes + (size_t)(pointer - r->dma.address));
}

/* elements that can still be written: one always stays empty, so that full and empty differ */
static uint32_t
mm_room(const struct modem_ring *r)
{
	uint64_t length = mm_length(r);

	return (uint32_t)(((r->rp + length - r->wp - 16) % length) / 16);
}

/* whether that element was given to the device and has not come back yet: [rp, wp) */
static bool
mm_given(const struct modem_ring *r, uint64_t pointer)
{
	uint64_t length = mm_length(r);

	return mm_in_ring(r, pointer) && (pointer + length - r->rp) % length < (r->wp + length - r->rp) % length;
}

static int
mm_allocate(struct modem_mhi *m, size_t size, struct modem_dma *dma)
{
	int error = m->io->allocate(size, dma);

	if (error != 0) {
		return error;
	}
	if (dma->bytes == NULL || ((uintptr_t)dma->bytes & 7) || dma->size < size || (dma->address & 4095) || dma->address < m->io->window_first ||
	    dma->address > m->io->window_last || size - 1 > m->io->window_last - dma->address) {
		mm_say(m, "MHI: memory where the device cannot reach it: address, size", dma->address, size, 0);
		return EINVAL;
	}
	return 0;
}

static int
mm_ring(struct modem_mhi *m, struct modem_ring *r, uint32_t elements)
{
	int error = mm_allocate(m, (size_t)elements * 16, &r->dma);

	if (error == 0) {
		r->elements = elements;
		r->rp = r->wp = r->dma.address;
	}
	return error;
}

/* ---- the start ----------------------------------------------------------------------------------------- */

static int
modem_mhi_probe(struct modem_mhi *m, const struct modem_mhi_io *io)
{
	uint32_t length, config;

	bzero(m, sizeof(*m));
	m->io = io;
	length = mm_rd(m, MHIREGLEN);
	config = mm_rd(m, MHICFG);
	m->bhi = mm_rd(m, BHIOFF);
	m->channel_bells = mm_rd(m, CHDBOFF);
	m->event_bells = mm_rd(m, ERDBOFF);
	m->channels = config & 0xff;
	mm_say(m, "MHI: register length, version, configuration", length, mm_rd(m, MHIVER), config);
	mm_say(m, "MHI: where the boot ROM's registers, the channels' doorbells and the event rings' are", m->bhi, m->channel_bells, m->event_bells);
	if (length == UINT32_MAX || length < 0xa8 || length > io->bar_size || !mm_in_bar(m, m->bhi, 0x40) || m->channels <= 21 ||
	    m->channels > DOORBELL_WAKE + 1 || !mm_in_bar(m, m->channel_bells, (DOORBELL_WAKE + 1) * 8) ||
	    !mm_in_bar(m, m->event_bells, MODEM_EVENT_RINGS * 8) || mm_rd(m, m->bhi + SBHI_VERSION) == UINT32_MAX) {
		mm_say(m, "MHI: THESE ARE NOT AN SDX55'S REGISTERS: channels", m->channels, 0, 0);
		return ENODEV;
	}
	m->command_pending = UINT64_MAX;
	m->environment = mm_rd(m, m->bhi + SBHI_EXECENV);
	m->environment_event = UINT32_MAX;
	m->state = MHIST_STATE(mm_rd(m, MHISTATUS));
	mm_say(m, "MHI: what runs (0 the boot ROM), state, the boot ROM's version", m->environment, m->state, mm_rd(m, m->bhi + SBHI_VERSION));
	return 0;
}

/* The device's first program, whole, to its boot ROM. */
static int
modem_mhi_boot(struct modem_mhi *m, const void *image, size_t size, unsigned timeout_ms)
{
	uint32_t status = 0;
	int error;

	if (m->poisoned || size == 0 || size > (64u << 20)) {
		return m->poisoned ? EIO : EINVAL;
	}
	m->environment = mm_rd(m, m->bhi + SBHI_EXECENV);
	if (m->environment != MODEM_IN_PBL) {
		mm_say(m, "MHI: its boot ROM is not what runs: environment", m->environment, 0, 0);
		return EBUSY;
	}
	if ((error = mm_allocate(m, size, &m->image)) != 0) {
		return error;
	}
	memcpy(m->image.bytes, image, size);
	hakios_barrier();
	mm_wr(m, m->bhi + SBHI_STATUS, 0);
	mm_wr(m, m->bhi + SBHI_INTVEC, 0);
	mm_wr64(m, m->bhi + SBHI_IMGADDR, m->image.address);
	mm_wr(m, m->bhi + SBHI_IMGSIZE, (uint32_t)size);
	hakios_barrier();
	mm_wr(m, m->bhi + SBHI_IMGTXDB, (0x1d00 + m->transfers++) & 0x3fffffff);        /* (anything but 0) */
	for (unsigned ms = 0; ms < timeout_ms && !mm_cut_short(m); ms++) {
		/* (all ones is no answer, and not always the link's end: the ROM's status has read so while MHI's read 0) */
		status = mm_rd(m, m->bhi + SBHI_STATUS);
		if (status >> 30 == 2) {
			mm_say(m, "MHI: THE BOOT ROM TOOK THE FIRST PROGRAM: bytes, status, ms", size, status, ms);
			return 0;
		}
		if (status >> 30 == 3 && status != UINT32_MAX) {
			break;
		}
		m->io->rest_us(1000);
	}
	m->poisoned = true;
	mm_say(m, "MHI: THE BOOT ROM DID NOT TAKE THE FIRST PROGRAM: status, error, what runs", status, mm_rd(m, m->bhi + SBHI_ERRCODE),
	    mm_rd(m, m->bhi + SBHI_EXECENV));
	mm_say(m, "MHI: its three words on that", mm_rd(m, m->bhi + SBHI_ERRCODE + 4), mm_rd(m, m->bhi + SBHI_ERRCODE + 8),
	    mm_rd(m, m->bhi + SBHI_ERRCODE + 12));
	return mm_cut_short(m) ? ECANCELED : status >> 30 == 3 && status != UINT32_MAX ? EIO : ETIMEDOUT;
}

static int modem_mhi_poll(struct modem_mhi *m);

/* The device ready after that: the tables given to it, its event rings, and the state M0 asked for. */
static int
modem_mhi_ready(struct modem_mhi *m, const struct modem_known *known, unsigned count, unsigned timeout_ms)
{
	uint32_t status = 0, control = 0;
	unsigned ms;
	int error;

	if (m->poisoned || m->ready) {
		return m->poisoned ? EIO : EALREADY;
	}
	for (ms = 0;; ms++) {
		status = mm_rd(m, MHISTATUS);
		control = mm_rd(m, MHICTRL);
		if (status == UINT32_MAX || control == UINT32_MAX || (status & MHIST_SYSERR)) {
			mm_say(m, "MHI: AN ERROR of the device's (or its link is down) before it is ready: status, control", status, control, 0);
			m->poisoned = true;
			return EIO;
		}
		if ((status & MHIST_READY) && !(control & MHICTRL_RESET) && MHIST_STATE(status) == MHIS_READY) {
			break;
		}
		if (ms == timeout_ms || mm_cut_short(m)) {
			mm_say(m, "MHI: the device does not get ready: status, control, what runs", status, control, mm_rd(m, m->bhi + SBHI_EXECENV));
			return mm_cut_short(m) ? ECANCELED : ETIMEDOUT;
		}
		m->io->rest_us(1000);
	}
	mm_say(m, "MHI: ready after ms; what runs", ms, mm_rd(m, m->bhi + SBHI_EXECENV), 0);
	if ((error = mm_allocate(m, MODEM_CONTEXTS * MODEM_CONTEXT * 4, &m->channel_table)) != 0 ||
	    (error = mm_allocate(m, MODEM_EVENT_RINGS * MODEM_CONTEXT * 4, &m->event_table)) != 0 ||
	    (error = mm_allocate(m, MODEM_CONTEXT * 4, &m->command_table)) != 0 || (error = mm_ring(m, &m->commands, COMMAND_ELEMENTS)) != 0) {
		return error;
	}
	for (unsigned i = 0; i < count; i++) {
		volatile uint32_t *c = mm_entry(&m->channel_table, known[i].number);

		c[0] = CHANNEL_NO_BURST;                /* off */
		c[1] = known[i].direction;
		c[2] = known[i].event_ring;
	}
	for (unsigned i = 0; i < MODEM_EVENT_RINGS; i++) {
		struct modem_ring *r = &m->event[i];
		volatile uint32_t *c = mm_entry(&m->event_table, i);

		if ((error = mm_ring(m, r, modem_event_elements[i])) != 0) {
			return error;
		}
		r->wp = r->dma.address + mm_length(r) - 16;
		c[0] = 0;                               /* every event told at once */
		c[1] = 1;                               /* a ring of events */
		c[2] = modem_event_vectors[i];
		mm_set64(c, 3, r->dma.address);
		mm_set64(c, 5, mm_length(r));
		mm_set64(c, 7, r->dma.address);
		mm_set64(c, 9, r->wp);
	}
	{
		volatile uint32_t *c = mm_entry(&m->command_table, 0);

		mm_set64(c, 3, m->commands.dma.address);
		mm_set64(c, 5, mm_length(&m->commands));
		mm_set64(c, 7, m->commands.dma.address);
		mm_set64(c, 9, m->commands.dma.address);
	}
	hakios_barrier();
	mm_wr(m, MHICFG, (mm_rd(m, MHICFG) & 0xffff) | MODEM_EVENT_RINGS << 16);
	mm_wr64(m, CCABAP, m->channel_table.address);
	mm_wr64(m, ECABAP, m->event_table.address);
	mm_wr64(m, CRCBAP, m->command_table.address);
	mm_wr64(m, MHICTRLBASE, m->io->window_first);
	mm_wr64(m, MHICTRLLIMIT, m->io->window_last);
	mm_wr64(m, MHIDATABASE, m->io->window_first);
	mm_wr64(m, MHIDATALIMIT, m->io->window_last);
	hakios_barrier();
	for (unsigned i = 0; i < MODEM_EVENT_RINGS; i++) {
		mm_wr64(m, m->event_bells + i * 8, m->event[i].wp);
	}
	m->ready = true;
	mm_wr(m, MHICTRL, (control & ~0xff00u) | MHIS_M0 << 8);
	for (ms = 0; ms < timeout_ms && !mm_cut_short(m); ms++) {
		status = mm_rd(m, MHISTATUS);
		if (status == UINT32_MAX || (status & MHIST_SYSERR)) {
			break;
		}
		if (MHIST_STATE(status) == MHIS_M0) {
			mm_say(m, "MHI: M0 after ms", ms, 0, 0);
			return modem_mhi_poll(m);
		}
		m->io->rest_us(1000);
	}
	mm_say(m, "MHI: THE DEVICE DOES NOT REACH M0: status", status, 0, 0);
	m->poisoned = true;
	return mm_cut_short(m) ? ECANCELED : status == UINT32_MAX || (status & MHIST_SYSERR) ? EIO : ETIMEDOUT;
}

/* ---- the rings ----------------------------------------------------------------------------------------- */

static struct modem_channel *
mm_channel(struct modem_mhi *m, unsigned number)
{
	for (unsigned i = 0; i < MODEM_OPEN_MOST; i++) {
		if (m->channel[i].open && m->channel[i].number == number) {
			return &m->channel[i];
		}
	}
	return NULL;
}

static void
mm_ring_bell(struct modem_mhi *m, struct modem_channel *c)
{
	mm_set64(mm_entry(&m->channel_table, c->number), 9, c->ring.wp);
	hakios_barrier();
	mm_wr64(m, m->channel_bells + c->number * 8u, c->ring.wp);
}

/* an empty buffer for the device, at the ring's next place: the slot of that index */
static void
mm_post(struct modem_channel *c)
{
	uint32_t index = mm_index(&c->ring, c->ring.wp);
	volatile uint32_t *element = mm_element(&c->ring, c->ring.wp);

	mm_set64(element, 0, c->buffers.address + (uint64_t)index * c->slot);
	element[2] = c->slot;
	element[3] = TYPE_TRANSFER << 16 | TRE_IEOT;
	c->ring.wp = mm_next(&c->ring, c->ring.wp);
}

static int
mm_transferred(struct modem_mhi *m, unsigned number, uint64_t pointer, unsigned code, uint32_t length)
{
	struct modem_channel *c = mm_channel(m, number);
	bool good = code == CODE_EOT || code == CODE_EOB || code == CODE_OVERFLOW;

	if (c == NULL) {
		mm_say(m, "MHI: a transfer told of on a channel that is not open: channel, code", number, code, 0);
		return 0;
	}
	if (code == CODE_OOB || code == CODE_DB_MODE) {
		/* the device waits for doorbells again: rung if there is something for it */
		if (c->ring.wp != c->ring.rp) {
			mm_ring_bell(m, c);
		}
		return 0;
	}
	if (!mm_given(&c->ring, pointer)) {
		mm_say(m, "MHI: A TRANSFER TOLD OF THAT WAS NOT GIVEN TO THE DEVICE: channel, pointer, code", number, pointer, code);
		return EIO;
	}
	if (!good) {
		c->failed++;
		mm_say(m, "MHI: a transfer failed: channel, code, length", number, code, length);
	}
	if (c->direction == MODEM_TO_DEVICE) {
		c->ring.rp = mm_next(&c->ring, pointer);        /* (all up to that one have gone) */
		c->done++;
		return good ? 0 : EIO;
	}
	for (;;) {
		uint64_t at = c->ring.rp;
		bool last = at == pointer;
		uint32_t index = mm_index(&c->ring, at), n = !last || length > c->slot ? c->slot : length;

		if (good && c->receive != NULL) {
			c->receive((const uint8_t *)c->buffers.bytes + (size_t)index * c->slot, n, last && code == CODE_EOT);
		}
		c->ring.rp = mm_next(&c->ring, at);
		mm_post(c);
		c->done++;
		if (last) {
			break;
		}
	}
	mm_ring_bell(m, c);
	return good ? 0 : EIO;
}

static int
mm_event(struct modem_mhi *m, uint64_t pointer, uint32_t word, uint32_t type)
{
	switch (type >> 16 & 0xff) {
	case EV_STATE:
		m->state = word >> 24;
		if (m->states_said++ < 32) {
			mm_say(m, "MHI: the device is in state", m->state, 0, 0);
		}
		return 0;
	case EV_ENVIRONMENT:
		m->environment = m->environment_event = word >> 24;
		if (m->states_said++ < 32) {
			mm_say(m, "MHI: the device says what runs in it", m->environment, 0, 0);
		}
		return 0;
	case EV_COMMAND_DONE:
		if (pointer == m->command_pending) {
			m->command_code = (int)(word >> 24);
		} else {
			mm_say(m, "MHI: an answer to no command: pointer, code", pointer, word >> 24, 0);
		}
		return 0;
	case EV_TRANSFER_DONE:
		return mm_transferred(m, type >> 24, pointer, word >> 24, word & 0xffff);
	case EV_BANDWIDTH:
		m->link_requests++;                     /* (it asks for another speed of the link, which stays as it is) */
		return 0;
	default:
		mm_say(m, "MHI: an event nothing here uses: its words", type, word, 0);
		return 0;
	}
}

static int
mm_service(struct modem_mhi *m, unsigned n)
{
	struct modem_ring *r = &m->event[n];
	volatile uint32_t *c = mm_entry(&m->event_table, n);
	uint64_t producer = mm_get64(c, 7);
	unsigned handled = 0;

	if (!mm_in_ring(r, producer)) {
		mm_say(m, "MHI: THE DEVICE'S PLACE IN AN EVENT RING IS NOT IN IT: ring, pointer", n, producer, 0);
		return EIO;
	}
	hakios_barrier();                               /* (the events after the place that says they are there) */
	while (r->rp != producer && handled < r->elements) {
		volatile uint32_t *e = mm_element(r, r->rp);
		uint64_t pointer = mm_get64(e, 0);
		uint32_t word = e[2], type = e[3];
		int error;

		r->rp = mm_next(r, r->rp);
		r->wp = mm_next(r, r->wp);
		handled++;
		if ((error = mm_event(m, pointer, word, type)) != 0) {
			return error;
		}
	}
	if (handled != 0) {
		m->events += handled;
		mm_set64(c, 9, r->wp);
		hakios_barrier();
		mm_wr64(m, m->event_bells + n * 8, r->wp);
	}
	return 0;
}

static int
modem_mhi_poll(struct modem_mhi *m)
{
	uint32_t status;

	if (m->poisoned || !m->ready) {
		return m->poisoned ? EIO : EBUSY;
	}
	status = mm_rd(m, MHISTATUS);
	if (status == UINT32_MAX || (status & MHIST_SYSERR)) {
		mm_say(m, "MHI: AN ERROR of the device's, or its link is down: status, what runs", status, mm_rd(m, m->bhi + SBHI_EXECENV), 0);
		m->poisoned = true;
		return EIO;
	}
	for (unsigned n = 0; n < MODEM_EVENT_RINGS; n++) {
		if (mm_service(m, n) != 0) {
			m->poisoned = true;
			return EIO;
		}
	}
	return 0;
}

static int
mm_command(struct modem_mhi *m, unsigned type, unsigned number)
{
	uint64_t at = m->commands.wp, after = mm_next(&m->commands, at);
	volatile uint32_t *element = mm_element(&m->commands, at);

	element[0] = element[1] = element[2] = 0;
	element[3] = number << 24 | type << 16;
	m->commands.wp = after;
	m->command_pending = at;
	m->command_code = -1;
	mm_set64(mm_entry(&m->command_table, 0), 9, after);
	hakios_barrier();
	mm_wr64(m, CRDB, after);
	for (unsigned ms = 0; ms < COMMAND_MS && !mm_cut_short(m); ms++) {
		int error = modem_mhi_poll(m);

		if (error != 0) {
			return error;
		}
		if (m->command_code >= 0) {
			m->commands.rp = after;
			m->command_pending = UINT64_MAX;
			if (m->command_code != CODE_SUCCESS) {
				mm_say(m, "MHI: A COMMAND WAS REFUSED: type, channel, code", type, number, (uint64_t)m->command_code);
				return EIO;
			}
			return 0;
		}
		/* (the same place again: a device whose MHI came up after the first ring, as the modem's system does, sees it then) */
		if (ms % 100 == 99) {
			mm_wr64(m, CRDB, after);
		}
		m->io->rest_us(1000);
	}
	mm_say(m, "MHI: A COMMAND WAS NOT ANSWERED: type, channel, status", type, number, mm_rd(m, MHISTATUS));
	m->poisoned = true;
	return mm_cut_short(m) ? ECANCELED : ETIMEDOUT;
}

/* A channel started: `elements' of `slot' bytes each. What the device sends on it goes to `receive'. */
static int
modem_mhi_open(struct modem_mhi *m, unsigned number, unsigned direction, unsigned event_ring, unsigned elements, uint32_t slot,
    modem_receive_t receive)
{
	struct modem_channel *c = NULL;
	volatile uint32_t *entry;
	int error;

	if (number >= m->channels || event_ring >= MODEM_EVENT_RINGS || elements < 2 || elements > 1024 || slot == 0 || slot > 0xffff) {
		return EINVAL;
	}
	if (m->poisoned || !m->ready || mm_channel(m, number) != NULL) {
		return m->poisoned ? EIO : m->ready ? EALREADY : EBUSY;
	}
	for (unsigned i = 0; i < MODEM_OPEN_MOST && c == NULL; i++) {
		c = m->channel[i].open ? NULL : &m->channel[i];
	}
	if (c == NULL) {
		return ENOSPC;
	}
	bzero(c, sizeof(*c));
	if ((error = mm_ring(m, &c->ring, elements)) != 0 || (error = mm_allocate(m, (size_t)elements * slot, &c->buffers)) != 0) {
		return error;
	}
	c->number = (uint8_t)number;
	c->direction = (uint8_t)direction;
	c->slot = slot;
	c->receive = receive;
	entry = mm_entry(&m->channel_table, number);
	entry[1] = direction;
	entry[2] = event_ring;
	mm_set64(entry, 3, c->ring.dma.address);
	mm_set64(entry, 5, mm_length(&c->ring));
	mm_set64(entry, 7, c->ring.dma.address);
	mm_set64(entry, 9, c->ring.dma.address);
	entry[0] = CHANNEL_ENABLED | CHANNEL_NO_BURST;
	c->open = true;
	/* (started empty, as Linux does; the buffers for what the device has to say are given after) */
	if ((error = mm_command(m, CMD_START_CHANNEL, number)) != 0) {
		c->open = false;
		return error;
	}
	if (direction == MODEM_FROM_DEVICE) {
		while (mm_room(&c->ring) > 0) {
			mm_post(c);
		}
		mm_ring_bell(m, c);
	}
	return 0;
}

/* A channel let go on our side alone: the device is not told, and its memory stays the device's until its reset. */
static void
modem_mhi_forget(struct modem_mhi *m, unsigned number)
{
	struct modem_channel *c = mm_channel(m, number);
	volatile uint32_t *entry;

	if (c == NULL) {
		return;
	}
	entry = mm_entry(&m->channel_table, number);
	entry[0] = CHANNEL_NO_BURST;
	for (unsigned i = 3; i < MODEM_CONTEXT; i++) {
		entry[i] = 0;
	}
	hakios_barrier();
	c->open = false;
}

/* Bytes to the device, as one transfer: over as many elements as they take. Waits at most `timeout_ms' for room in the ring. */
static int
modem_mhi_send(struct modem_mhi *m, unsigned number, const void *bytes, uint32_t length, unsigned timeout_ms)
{
	struct modem_channel *c = mm_channel(m, number);
	const uint8_t *p = bytes;

	if (m->poisoned || c == NULL || c->direction != MODEM_TO_DEVICE || length == 0) {
		return m->poisoned ? EIO : c == NULL ? ENOTCONN : EINVAL;
	}
	while (length > 0) {
		uint32_t n = length < c->slot ? length : c->slot, index;
		volatile uint32_t *element;

		for (unsigned ms = 0; mm_room(&c->ring) == 0; ms++) {
			int error = modem_mhi_poll(m);

			if (error != 0) {
				return error;
			}
			if (mm_room(&c->ring) != 0) {
				break;
			}
			if (ms >= timeout_ms || mm_cut_short(m)) {
				if (mm_cut_short(m)) {
					return ECANCELED;
				}
				mm_say(m, "MHI: THE DEVICE TAKES NOTHING MORE: channel, elements it has taken", number, c->done, 0);
				m->poisoned = true;
				return ETIMEDOUT;
			}
			m->io->rest_us(1000);
		}
		index = mm_index(&c->ring, c->ring.wp);
		memcpy((uint8_t *)c->buffers.bytes + (size_t)index * c->slot, p, n);
		element = mm_element(&c->ring, c->ring.wp);
		mm_set64(element, 0, c->buffers.address + (uint64_t)index * c->slot);
		element[2] = n;
		/* a transfer goes on to its last bytes -- or ends early where the ring is about to be full, as Android's MHI does it: the
		 * device then gives its elements back, and the rest can follow */
		element[3] = TYPE_TRANSFER << 16 | (n == length || mm_room(&c->ring) == 1 ? TRE_IEOT : TRE_CHAIN);
		c->ring.wp = mm_next(&c->ring, c->ring.wp);
		mm_ring_bell(m, c);
		p += n;
		length -= n;
	}
	return 0;
}

/* ---- the programs the first one asks for ---------------------------------------------------------------- */

/* the loader's channels: 2 to the device and 3 from it, on event ring 1, as the phone's own set-up has them */
#define SAHARA_OUT              2u
#define SAHARA_IN               3u
#define SAHARA_OUT_ELEMENTS     128u
#define SAHARA_IN_ELEMENTS      16u
#define SAHARA_IN_SLOT          0x1000u
#define SAHARA_QUEUE            8u
#define SAHARA_LONGEST          256u            /* (the longest it sends is 0x30 bytes) */
#define SAHARA_SEND_MS          2000u
#define SAHARA_WHOLE_US         (300ull * 1000 * 1000)  /* the whole session: 94 MB, which take it well under a minute */
#define MODEM_MISSION_MS        30000u

static struct {
	struct modem_mhi *mhi;
	uint64_t until;                         /* now_us(): the session's end, however it stands */
	unsigned head, tail;                    /* the device's packets, in their order */
	uint32_t partial, dropped;
	bool skipping;
	uint32_t length[SAHARA_QUEUE];
	uint8_t packet[SAHARA_QUEUE][SAHARA_LONGEST];
} sahara_link;

/* (from the poll: only kept here) */
static void
sahara_received(const uint8_t *bytes, uint32_t length, bool end)
{
	unsigned slot = sahara_link.tail % SAHARA_QUEUE;

	if (sahara_link.partial == 0 && !sahara_link.skipping && sahara_link.tail - sahara_link.head == SAHARA_QUEUE) {
		sahara_link.skipping = true;
	}
	if (!sahara_link.skipping) {
		if (sahara_link.partial <= SAHARA_LONGEST && length <= SAHARA_LONGEST - sahara_link.partial) {
			memcpy(sahara_link.packet[slot] + sahara_link.partial, bytes, length);
			sahara_link.partial += length;
		} else {
			sahara_link.partial = SAHARA_LONGEST + 1;       /* too long: handed on empty, which Sahara answers with RESET */
		}
	}
	if (!end) {
		return;
	}
	if (sahara_link.skipping) {
		sahara_link.dropped++;
		sahara_link.skipping = false;
		return;
	}
	sahara_link.length[slot] = sahara_link.partial <= SAHARA_LONGEST ? sahara_link.partial : 0;
	sahara_link.partial = 0;
	sahara_link.tail++;
}

static int
sahara_out(const void *bytes, uint32_t length)
{
	if (now_us() > sahara_link.until) {
		return ETIMEDOUT;
	}
	return modem_mhi_send(sahara_link.mhi, SAHARA_OUT, bytes, length, SAHARA_SEND_MS);
}

/*
 * The programs the device's first one asks for, by number, from `image', until it says it has them all and the modem's own
 * system runs, says so itself and has MHI in M0. `quiet_ms': the longest it may say nothing.
 */
static int
modem_mhi_images(struct modem_mhi *m, const uint8_t *(*image)(uint64_t id, uint64_t *size), unsigned quiet_ms)
{
	struct sahara session;
	unsigned quiet = 0, ms;
	int error;

	bzero(&sahara_link, sizeof(sahara_link));
	sahara_link.mhi = m;
	sahara_link.until = now_us() + SAHARA_WHOLE_US;
	sahara_begin(&session, sahara_out, image, m->io->say);
	if ((error = modem_mhi_open(m, SAHARA_OUT, MODEM_TO_DEVICE, 1, SAHARA_OUT_ELEMENTS, SAHARA_PACKET_MOST, NULL)) != 0 ||
	    (error = modem_mhi_open(m, SAHARA_IN, MODEM_FROM_DEVICE, 1, SAHARA_IN_ELEMENTS, SAHARA_IN_SLOT, sahara_received)) != 0) {
		return error;
	}
	while (session.state != SAHARA_FINISHED) {
		unsigned slot;

		if ((error = modem_mhi_poll(m)) != 0) {
			break;
		}
		if (sahara_link.head == sahara_link.tail) {
			if (quiet++ >= quiet_ms || mm_cut_short(m) || now_us() > sahara_link.until) {
				mm_say(m, "sahara: the device has said nothing for ms; images done", quiet - 1, session.images_done, 0);
				error = mm_cut_short(m) ? ECANCELED : ETIMEDOUT;
				break;
			}
			m->io->rest_us(1000);
			continue;
		}
		quiet = 0;
		slot = sahara_link.head % SAHARA_QUEUE;
		error = sahara_input(&session, sahara_link.packet[slot], sahara_link.length[slot]);
		sahara_link.head++;
		if (error != 0 || session.state == SAHARA_FAILED) {
			error = error != 0 ? error : EIO;
			break;
		}
	}
	mm_say(m, "sahara: images done, bytes sent, resets", session.images_done, session.bytes_sent, session.resets);
	if (error != 0) {
		return error;
	}
	for (ms = 0; m->environment != MODEM_IN_AMSS && mm_rd(m, m->bhi + SBHI_EXECENV) != MODEM_IN_AMSS; ms++) {
		if ((error = modem_mhi_poll(m)) != 0) {
			return error;
		}
		if (ms == MODEM_MISSION_MS || mm_cut_short(m)) {
			mm_say(m, "MHI: the modem's own system does not start: what runs", m->environment, 0, 0);
			return mm_cut_short(m) ? ECANCELED : ETIMEDOUT;
		}
		m->io->rest_us(1000);
	}
	/*
	 * The register says so before the modem's own word for it comes, and its MHI answers nothing until it has sent that: a
	 * channel started in between was never answered. So that is waited for, a second at the most, and then M0.
	 */
	for (ms = 0; ms < 1000 && m->environment_event != MODEM_IN_AMSS && !mm_cut_short(m); ms++) {
		if ((error = modem_mhi_poll(m)) != 0) {
			return error;
		}
		m->io->rest_us(1000);
	}
	mm_say(m, "MHI: the modem's own word that its system runs, ms waited", m->environment_event, ms, 0);
	for (ms = 0; ms < 1000 && MHIST_STATE(mm_rd(m, MHISTATUS)) != MHIS_M0 && !mm_cut_short(m); ms++) {
		if ((error = modem_mhi_poll(m)) != 0) {
			return error;
		}
		m->io->rest_us(1000);
	}
	m->environment = MODEM_IN_AMSS;
	/* the device kept awake: idle, it goes to a state where it takes no doorbell but this one */
	hakios_barrier();
	mm_wr64(m, m->channel_bells + DOORBELL_WAKE * 8, 1);
	/* (the loader's channels let go on this side only: the modem's system never answers a reset of theirs) */
	modem_mhi_forget(m, SAHARA_OUT);
	modem_mhi_forget(m, SAHARA_IN);
	return 0;
}

#endif /* HAKIOS_MHI_SDX55_H */