/*
 * MHI, the way a Qualcomm radio or modem on PCIe is started and spoken to ("modem host interface"): registers behind the
 * device's window, and rings in memory that both sides read and write. What a QCA6390 needs of it, and no more:
 *
 *   the start      the device's boot ROM (the "PBL") takes the first 512K of the firmware from memory; that piece (the
 *                  "SBL") is asked into its state M0 over MHI and then takes the whole file, in pieces a table lists;
 *                  the firmware proper (the "AMSS") then runs, which the device says as its execution environment
 *   one channel    a pair of rings, numbers 20 (from us) and 21 (to us), "IPCR": the messages of Qualcomm's IPC router,
 *                  which the radio's driver speaks QMI over
 *   the stop       MHI's reset, which the device answers when it uses no memory of ours any more
 *
 * mhi_begin() lays the memory out, mhi_load() runs the start, mhi_open() the channel; mhi_look() takes what the device
 * has said and mhi_send() gives it a message. Nothing here waits for an interrupt: who uses this looks. Not two of these
 * calls at a time: the caller has a lock, and lets go of it between tries where a ring is full.
 *
 * Everything the device writes -- its pointers, the events, the lengths -- is held to the rings and buffers it was given
 * before it is used, and one that does not fit ends the link (`broken' says why) rather than being followed.
 *
 * Registers and ring formats: Linux drivers/bus/mhi/common.h and host/internal.h. The order, the values (the event
 * rings, the channels' settings) and what was learnt on a phone are the iOS 16.5 port of the Redmi K40's, whose file for
 * this began as that of JopangJovan's Mi 10 port (umi_mhi.c).
 *
 * The file that includes this one has rd() and wr() (board/mmio.h).
 */
#ifndef HAKIOS_MHI_H
#define HAKIOS_MHI_H

#include <libkern/libkern.h>
#include <stdbool.h>
#include <stdint.h>

#include "cache.h"
#include "time.h"

#define MHI_REG_LENGTH          0x00
#define MHI_REG_VERSION         0x08
#define MHI_REG_CONFIG          0x10            /* [31:24] hardware event rings, [23:16] event rings, [15:0] channels */
#define MHI_REG_CHANNEL_BELLS   0x18            /* where the channels' doorbells are; ... */
#define MHI_REG_EVENT_BELLS     0x20            /* ... the event rings'; ... */
#define MHI_REG_BHI             0x28            /* ... the registers the boot ROM is spoken to through ... */
#define MHI_REG_BHIE            0x2c            /* ... and those for the whole firmware */
#define MHI_REG_CONTROL         0x38            /* bit 1 reset, [15:8] the state asked for */
#define MHI_REG_STATUS          0x48            /* bit 0 ready, bit 2 an error of the device's, [15:8] its state */
#define MHI_REG_CHANNELS        0x58            /* the tables' addresses: channels, event rings, commands */
#define MHI_REG_EVENTS          0x60
#define MHI_REG_COMMANDS        0x68
#define MHI_REG_COMMAND_BELL    0x70
#define MHI_REG_CONTROL_LOW     0x80            /* where in memory the device may reach: for the tables ... */
#define MHI_REG_CONTROL_HIGH    0x88
#define MHI_REG_DATA_LOW        0x98            /* ... and for the data */
#define MHI_REG_DATA_HIGH       0xa0

#define MHI_CONTROL_RESET       (1u << 1)
#define MHI_CONTROL_STATE(s)    ((uint32_t)(s) << 8)
#define MHI_STATUS_READY        (1u << 0)
#define MHI_STATUS_ERROR        (1u << 2)
#define MHI_STATUS_STATE(v)     (((v) >> 8) & 0xff)
#define MHI_STATE_READY         1
#define MHI_STATE_M0            2
#define MHI_STATE_ERROR         0xff

#define BHI_VERSION             0x04            /* [31:0] its major version */
#define BHI_ADDRESS             0x08
#define BHI_SIZE                0x10
#define BHI_BELL                0x18
#define BHI_VECTOR              0x20
#define BHI_ENVIRONMENT         0x28            /* which program of the device's runs */
#define BHI_STATUS              0x2c            /* [31:30] 2 done, 3 failed; [29:0] of which transfer */
#define BHI_ERROR               0x30            /* ... and three words more after it */
#define BHIE_ADDRESS            0x2c            /* (the table of the pieces) */
#define BHIE_SIZE               0x34
#define BHIE_BELL               0x3c
#define BHIE_STATUS             0x44

enum { MHI_IN_PBL = 0, MHI_IN_SBL = 1, MHI_IN_AMSS = 2, MHI_IN_WLAN = 4 };

#define MHI_PIECE               (512u * 1024u)
#define MHI_IMAGE_MOST          (16u * 1024u * 1024u)
#define MHI_CHANNELS            128u
#define MHI_OUT                 20u
#define MHI_IN                  21u
#define MHI_EVENT_RINGS         3u
#define MHI_CHANNEL_EVENTS      1u              /* the event ring the channels' transfers are told in; 0 the device's own */
#define MHI_COMMAND_SLOTS       128u
#define MHI_SLOTS               32u             /* of a channel's ring; one stays empty */
#define MHI_MESSAGE_MOST        8192u
#define MHI_CONTEXT             11u             /* words of an entry of a table */

/* what an event says, [23:16] of its last word; the code is [31:24] of the third */
#define MHI_EVENT_STATE         0x20            /* the device's state has changed: the code is the new one */
#define MHI_EVENT_COMMAND       0x21
#define MHI_EVENT_TRANSFER      0x22
#define MHI_EVENT_ENVIRONMENT   0x40
#define MHI_CODE_SUCCESS        1               /* of a command */
#define MHI_CODE_WHOLE          2               /* of a transfer: a whole message */
#define MHI_COMMAND_NOTHING     1
#define MHI_COMMAND_START       18
#define MHI_TRANSFER            (2u << 16 | 1u << 9)    /* a transfer's last word: tell when the message has gone */

/* the event rings: how many entries, and the interrupt vector each raises (the phone's own set-up) */
static const struct {
	uint16_t entries;
	uint8_t vector;
	uint32_t moderation;
} mhi_event_rings[MHI_EVENT_RINGS] = { { 32, 1, 0 }, { 256, 2, 0 }, { 32, 0, 1u << 16 } };

struct hakios_mhi {
	bool (*linked)(void);           /* root port only, including between halves of a doorbell */
	bool sync_start;
	uint32_t ee_event, cmd, channel;
	uint64_t pending;
	vm_offset_t bar;                /* the device's window */
	uint8_t *memory;                /* what both sides see, laid out by mhi_begin() ... */
	uint64_t address;               /* ... and the device's address of it */
	uint64_t low, high;             /* the device's addresses it may reach: from, and up to but not with */
	const volatile bool *ending;    /* the run ends: no wait goes on */
	bool spin;                      /* on the way back to the loader: nothing sleeps */

	/* where in the memory each thing is */
	uint32_t image_size, pieces, channels, events, commands, command_ring, event_ring[MHI_EVENT_RINGS], out_ring, in_ring,
	    out_buffers, in_buffers, size;

	/* the device's registers, by what it says */
	uint32_t bhi, bhie, channel_bells, event_bells;

	uint32_t transfers;             /* of firmware, counted: the number each is told apart by */
	uint32_t command_slot;
	uint32_t event_read[MHI_EVENT_RINGS];
	uint32_t events_taken;          /* all MHI event entries consumed, including state and command events */
	uint32_t out_write, out_done;   /* messages given and gone, counted from the start */
	uint32_t in_write;              /* the slot the next buffer is given in */
	uint8_t in_buffer[MHI_SLOTS];   /* which buffer is in which slot */
	bool ready, open;
	const char *broken;             /* why the link is not used any more; NULL: it is */
	uint32_t status;                /* the last word of the device's that a wait gave up on */
	uint32_t environment;
	uint32_t code;                  /* a command's answer; 0: none yet */
	uint32_t state;                 /* the last the device told of itself */
	uint32_t sent, received;

	void (*message)(void *context, const uint8_t *data, uint32_t length);   /* one has come: to be copied */
	void *context;
};

/* ---- memory ------------------------------------------------------------------------------------------- */

#define MHI_PAGE(x)             (((x) + 4095u) & ~4095u)

/* How much memory the device is to be shown for firmware of that size; 0: a size that cannot be. */
static uint32_t
mhi_memory_size(uint64_t image)
{
	uint32_t pages = 0;

	if (image < MHI_PIECE || image > MHI_IMAGE_MOST) {
		return 0;
	}
	for (unsigned i = 0; i < MHI_EVENT_RINGS; i++) {
		pages += MHI_PAGE(mhi_event_rings[i].entries * 16u);
	}
	return MHI_PAGE((uint32_t)image) + MHI_PAGE(MHI_IMAGE_MOST / MHI_PIECE * 16u) + MHI_PAGE(MHI_CHANNELS * MHI_CONTEXT * 4) +
	       MHI_PAGE(MHI_EVENT_RINGS * MHI_CONTEXT * 4) + MHI_PAGE(MHI_CONTEXT * 4) + MHI_PAGE(MHI_COMMAND_SLOTS * 16) + pages +
	       2 * MHI_PAGE(MHI_SLOTS * 16) + 2 * MHI_SLOTS * MHI_MESSAGE_MOST;
}

static uint32_t *
mhi_words(const struct hakios_mhi *m, uint32_t at)
{
	return (uint32_t *)(void *)(m->memory + at);
}

/* (64-bit numbers of the tables are on multiples of 4 only: two words, the low one first) */
static void
mhi_put_address(uint32_t *words, uint64_t value)
{
	((volatile uint32_t *)words)[0] = (uint32_t)value;
	((volatile uint32_t *)words)[1] = (uint32_t)(value >> 32);
}

static uint64_t
mhi_get_address(const uint32_t *words)
{
	const volatile uint32_t *w = words;

	return w[0] | (uint64_t)w[1] << 32;
}

static void
mhi_pause(const struct hakios_mhi *m, uint32_t us)
{
	if (m->spin) {
		spin_us(us);
	} else {
		sleep_us(us);
	}
}

/* ---- registers ---------------------------------------------------------------------------------------- */

static const char *mhi_break(struct hakios_mhi *, const char *);

static bool
mhi_access(struct hakios_mhi *m)
{
	if (m->linked()) return true;
	(void)mhi_break(m, "PCIe link lost");
	return false;
}

static uint32_t
mhi_reg(struct hakios_mhi *m, uint32_t at)
{
	if (!mhi_access(m)) return 0xffffffffu;
	return rd(m->bar + at);
}

static void
mhi_set(struct hakios_mhi *m, uint32_t at, uint32_t value)
{
	if (mhi_access(m)) wr(m->bar + at, value);
}

/* an address: the high half first, as the low one is what rings a doorbell; what it leads to is in memory before it */
static void
mhi_set_address(struct hakios_mhi *m, uint32_t at, uint64_t value)
{
	hakios_barrier();
	mhi_set(m, at + 4, (uint32_t)(value >> 32));
	mhi_set(m, at, (uint32_t)value);
}

/* What went wrong for good: the first reason stays. */
static const char *
mhi_break(struct hakios_mhi *m, const char *why)
{
	if (m->broken == NULL) {
		m->broken = why;
	}
	m->open = false;
	return m->broken;
}

/*
 * Fresh, over memory of mhi_memory_size() bytes at `address' of the device's, and the device asked what it is: its
 * boot ROM must be what runs, and its registers where they fit into a page. Only reads the device. NULL, or what is wrong.
 */
static const char *
mhi_begin(struct hakios_mhi *m, vm_offset_t bar, uint8_t *memory, uint64_t address, uint64_t image, uint64_t low, uint64_t high,
    bool (*linked)(void), bool sync_start)
{
	uint32_t at = MHI_PAGE((uint32_t)image), length, version;

	bzero(m, sizeof(*m));
	m->linked = linked;
	m->sync_start = sync_start;
	m->bar = bar;
	m->memory = memory;
	m->address = address;
	m->low = low;
	m->high = high;
	m->image_size = (uint32_t)image;
	m->size = mhi_memory_size(image);
	m->pieces = at;
	at += MHI_PAGE(MHI_IMAGE_MOST / MHI_PIECE * 16u);
	m->channels = at;
	at += MHI_PAGE(MHI_CHANNELS * MHI_CONTEXT * 4);
	m->events = at;
	at += MHI_PAGE(MHI_EVENT_RINGS * MHI_CONTEXT * 4);
	m->commands = at;
	at += MHI_PAGE(MHI_CONTEXT * 4);
	m->command_ring = at;
	at += MHI_PAGE(MHI_COMMAND_SLOTS * 16);
	for (unsigned i = 0; i < MHI_EVENT_RINGS; i++) {
		m->event_ring[i] = at;
		at += MHI_PAGE(mhi_event_rings[i].entries * 16u);
	}
	m->out_ring = at;
	m->in_ring = at + MHI_PAGE(MHI_SLOTS * 16);
	at += 2 * MHI_PAGE(MHI_SLOTS * 16);
	m->out_buffers = at;
	m->in_buffers = at + MHI_SLOTS * MHI_MESSAGE_MOST;
	if (memory == NULL || m->size == 0 || (address & 4095) || address < low || address + m->size > high) {
		return "no memory for it that the device can reach";
	}

	length = mhi_reg(m, MHI_REG_LENGTH);
	version = mhi_reg(m, MHI_REG_VERSION);
	m->bhi = mhi_reg(m, MHI_REG_BHI);
	m->bhie = mhi_reg(m, MHI_REG_BHIE);
	m->channel_bells = mhi_reg(m, MHI_REG_CHANNEL_BELLS);
	m->event_bells = mhi_reg(m, MHI_REG_EVENT_BELLS);
	m->status = version;
	if (length < 0xa8 || length > 0x1000 || m->bhi < length || m->bhie < length || m->channel_bells < length || m->event_bells < length ||
	    ((m->bhi | m->bhie | m->channel_bells | m->event_bells) & 3) || m->bhi > 0x1000 - 0x40 || m->bhie > 0x1000 - 0x7c ||
	    m->channel_bells > 0x1000 - MHI_CHANNELS * 8 || m->event_bells > 0x1000 - MHI_EVENT_RINGS * 8) {
		return "its registers are not laid out as MHI's";
	}
	/* (the boot ROM leaves the version at the word for "nothing here"; what it does say is whole) */
	if ((version != 0x01000000 && version != 0xdeadbeef) || mhi_reg(m, m->bhi + BHI_VERSION) != 1) {
		return "it is of a version of MHI this does not know";
	}
	m->environment = mhi_reg(m, m->bhi + BHI_ENVIRONMENT);
	if (m->environment != MHI_IN_PBL) {
		return "it is not in its boot ROM: its reset did not take";
	}
	return NULL;
}

/* ---- the start ---------------------------------------------------------------------------------------- */

#define MHI_LONG_MS             20000u          /* the longest any step of the start is waited for */

static bool
mhi_cut_short(const struct hakios_mhi *m)
{
	return m->ending != NULL && *m->ending;
}

/* A transfer of firmware: until the device says it has it all. */
static const char *
mhi_wait_transfer(struct hakios_mhi *m, uint32_t at, uint32_t number, bool numbered)
{
	for (uint32_t ms = 0; ms < MHI_LONG_MS && !mhi_cut_short(m); ms++) {
		m->status = mhi_reg(m, at);
		if (m->status == 0xffffffffu || (m->status >> 30 == 3 &&
		    (!m->sync_start || !numbered || (m->status & 0x3fffffff) == number))) {
			return mhi_break(m, "the device does not take the firmware");
		}
		if (m->status >> 30 == 2 && (!numbered || (m->status & 0x3fffffff) == number)) {
			return NULL;
		}
		mhi_pause(m, 1000);
	}
	return mhi_break(m, mhi_cut_short(m) ? "the run ends" : "the device does not finish taking the firmware");
}

/* The entry of a table for a ring: where it is, how long, read and written up to where. */
static void
mhi_context(struct hakios_mhi *m, uint32_t *context, uint32_t kind, uint32_t type, uint32_t which, uint32_t ring, uint32_t bytes,
    uint32_t written)
{
	((volatile uint32_t *)context)[1] = type;
	((volatile uint32_t *)context)[2] = which;
	mhi_put_address(context + 3, m->address + ring);
	mhi_put_address(context + 5, bytes);
	mhi_put_address(context + 7, m->address + ring);
	mhi_put_address(context + 9, m->address + ring + written);
	((volatile uint32_t *)context)[0] = kind;
}

/* The first piece of the firmware, to the boot ROM. */
static const char *
mhi_load_first(struct hakios_mhi *m, const uint8_t *image)
{
	uint32_t number = ++m->transfers;

	memcpy(m->memory, image, m->image_size);
	mhi_set(m, m->bhi + BHI_VECTOR, 0);
	mhi_set(m, m->bhi + BHI_STATUS, 0);             /* (the word of a transfer before this one gone) */
	mhi_set_address(m, m->bhi + BHI_ADDRESS, m->address);
	mhi_set(m, m->bhi + BHI_SIZE, MHI_PIECE);
	hakios_barrier();
	mhi_set(m, m->bhi + BHI_BELL, number);
	return mhi_wait_transfer(m, m->bhi + BHI_STATUS, number, false);
}

/* The first piece runs and says MHI is ready: it is given the tables, and asked into M0. */
static const char *
mhi_wake(struct hakios_mhi *m)
{
	/* the channels the phone's own driver tells the firmware of before it starts it: number, and 1 from us or 2 to us */
	static const uint8_t channels[][2] = { { 0, 1 }, { 1, 2 }, { 4, 1 }, { 5, 2 }, { MHI_OUT, 1 }, { MHI_IN, 2 } };
	uint32_t control = 0, config;

	for (uint32_t ms = 0;; ms++) {
		m->status = mhi_reg(m, MHI_REG_STATUS);
		control = mhi_reg(m, MHI_REG_CONTROL);
		m->environment = mhi_reg(m, m->bhi + BHI_ENVIRONMENT);
		if (m->status == 0xffffffffu || control == 0xffffffffu || m->environment > 7 || (m->status & MHI_STATUS_ERROR)) {
			return mhi_break(m, "the first piece of the firmware gives up");
		}
		if (m->environment <= MHI_IN_SBL && (m->status & MHI_STATUS_READY) && !(control & MHI_CONTROL_RESET) &&
		    MHI_STATUS_STATE(m->status) == MHI_STATE_READY) {
			break;
		}
		if (ms >= MHI_LONG_MS || mhi_cut_short(m)) {
			return mhi_break(m, mhi_cut_short(m) ? "the run ends" : "the first piece of the firmware does not get ready");
		}
		mhi_pause(m, 1000);
	}
	config = mhi_reg(m, MHI_REG_CONFIG);
	if (config == 0xffffffffu) {
		return mhi_break(m, "the device does not answer any more");
	}
	bzero(m->memory + m->pieces, m->size - m->pieces);
	for (unsigned i = 0; i < sizeof(channels) / sizeof(channels[0]); i++) {
		uint32_t *context = mhi_words(m, m->channels) + channels[i][0] * MHI_CONTEXT;

		context[0] = 2u << 8;                   /* (off, no bursts) */
		context[1] = channels[i][1];
		context[2] = MHI_CHANNEL_EVENTS;
	}
	for (unsigned i = 0; i < MHI_EVENT_RINGS; i++) {
		uint32_t bytes = mhi_event_rings[i].entries * 16u;

		mhi_context(m, mhi_words(m, m->events) + i * MHI_CONTEXT, mhi_event_rings[i].moderation, 1, mhi_event_rings[i].vector,
		    m->event_ring[i], bytes, bytes - 16);
		m->event_read[i] = 0;
	}
	mhi_context(m, mhi_words(m, m->commands), 0, 0, 0, m->command_ring, MHI_COMMAND_SLOTS * 16, 0);
	m->command_slot = 0;
	mhi_set_address(m, MHI_REG_CHANNELS, m->address + m->channels);
	mhi_set_address(m, MHI_REG_EVENTS, m->address + m->events);
	mhi_set_address(m, MHI_REG_COMMANDS, m->address + m->commands);
	mhi_set_address(m, MHI_REG_CONTROL_LOW, m->low);
	mhi_set_address(m, MHI_REG_CONTROL_HIGH, m->high);
	mhi_set_address(m, MHI_REG_DATA_LOW, m->low);
	mhi_set_address(m, MHI_REG_DATA_HIGH, m->high);
	mhi_set(m, MHI_REG_CONFIG, (config & 0xffff) | MHI_EVENT_RINGS << 16);
	for (unsigned i = 0; i < MHI_EVENT_RINGS; i++) {
		mhi_set_address(m, m->event_bells + i * 8, m->address + m->event_ring[i] + mhi_event_rings[i].entries * 16u - 16);
	}
	mhi_set(m, MHI_REG_CONTROL, (control & ~0xff00u) | MHI_CONTROL_STATE(MHI_STATE_M0));
	for (uint32_t ms = 0; ms < MHI_LONG_MS && !mhi_cut_short(m); ms++) {
		m->status = mhi_reg(m, MHI_REG_STATUS);
		if (m->status == 0xffffffffu || (m->status & MHI_STATUS_ERROR)) {
			return mhi_break(m, "the device gives up on its way to M0");
		}
		if (MHI_STATUS_STATE(m->status) == MHI_STATE_M0 &&
		    (!m->sync_start || mhi_reg(m, m->bhi + BHI_ENVIRONMENT) == MHI_IN_SBL)) {
			m->ready = true;
			return NULL;
		}
		mhi_pause(m, 1000);
	}
	return mhi_break(m, mhi_cut_short(m) ? "the run ends" : "the device does not reach M0");
}

/* The whole file, in pieces, to the part of it that runs already; then until the firmware proper does. */
static const char *
mhi_load_rest(struct hakios_mhi *m)
{
	uint32_t count = (m->image_size + MHI_PIECE - 1) / MHI_PIECE, number = ++m->transfers;
	uint32_t *piece = mhi_words(m, m->pieces);
	const char *problem;

	for (uint32_t i = 0; i < count; i++) {
		uint32_t left = m->image_size - i * MHI_PIECE;

		mhi_put_address(piece + 4 * i, m->address + (uint64_t)i * MHI_PIECE);
		mhi_put_address(piece + 4 * i + 2, left < MHI_PIECE ? left : MHI_PIECE);
	}
	/* Reset may leave the last completed BHIE sequence in the register.
	 * Do not let that transfer acknowledge this image. */
	if (m->sync_start && (mhi_reg(m, m->bhie + BHIE_STATUS) & 0x3fffffffu) == number)
		number = ++m->transfers;
	mhi_set_address(m, m->bhie + BHIE_ADDRESS, m->address + m->pieces);
	mhi_set(m, m->bhie + BHIE_SIZE, count * 16);
	hakios_barrier();
	mhi_set(m, m->bhie + BHIE_BELL, number);
	if ((problem = mhi_wait_transfer(m, m->bhie + BHIE_STATUS, number, true)) != NULL) {
		return problem;
	}
	for (uint32_t ms = 0; ms < MHI_LONG_MS && !mhi_cut_short(m); ms++) {
		m->environment = mhi_reg(m, m->bhi + BHI_ENVIRONMENT);
		if (m->environment == MHI_IN_AMSS || m->environment == MHI_IN_WLAN) {
			return NULL;
		}
		if (m->environment != MHI_IN_SBL) {
			return mhi_break(m, "the firmware gives up as it starts");
		}
		mhi_pause(m, 1000);
	}
	return mhi_break(m, mhi_cut_short(m) ? "the run ends" : "the firmware does not start");
}

/* The whole start: `image' is the firmware, of the size given to mhi_begin(). NULL when the firmware proper runs. */
static const char *
mhi_load(struct hakios_mhi *m, const uint8_t *image)
{
	const char *problem = m->broken;

	if (!problem && !(problem = mhi_load_first(m, image))) {
		tell("wifi-start: BHI accepted, setting up rings and M0\n");
		problem = mhi_wake(m);
	}
	if (!problem) {
		tell("wifi-start: M0, giving BHIE table\n");
		problem = mhi_load_rest(m);
	}
	return problem;
}

/* ---- the rings ---------------------------------------------------------------------------------------- */

/* Which entry of a ring of `count' the device's address names; `count': none of them. */
static uint32_t
mhi_slot(const struct hakios_mhi *m, uint32_t ring, uint32_t count, uint64_t address)
{
	uint64_t offset = address - (m->address + ring);

	return offset < (uint64_t)count * 16 && !(offset & 15) ? (uint32_t)(offset / 16) : count;
}

/* A buffer of ours for the device to put a message into, at the ring's next place. */
static void
mhi_give(struct hakios_mhi *m, uint8_t buffer)
{
	uint32_t *entry = mhi_words(m, m->in_ring) + m->in_write * 4;

	mhi_put_address(entry, m->address + m->in_buffers + buffer * MHI_MESSAGE_MOST);
	((volatile uint32_t *)entry)[2] = MHI_MESSAGE_MOST;
	((volatile uint32_t *)entry)[3] = MHI_TRANSFER;
	m->in_buffer[m->in_write] = buffer;
	m->in_write = (m->in_write + 1) % MHI_SLOTS;
	mhi_put_address(mhi_words(m, m->channels) + MHI_IN * MHI_CONTEXT + 9, m->address + m->in_ring + m->in_write * 16);
}

/* One event of the channels' ring: a message of ours gone, or one for us. */
static const char *
mhi_transferred(struct hakios_mhi *m, uint64_t pointer, uint32_t code, uint32_t length, uint32_t channel)
{
	uint32_t slot;

	if (channel == MHI_OUT) {
		slot = mhi_slot(m, m->out_ring, MHI_SLOTS, pointer);
		if (m->out_done == m->out_write || slot != m->out_done % MHI_SLOTS) {
			return mhi_break(m, "the device tells of a message that was not given to it");
		}
		if (code != MHI_CODE_WHOLE) {
			return mhi_break(m, "the device does not take a message");
		}
		m->out_done++;
	} else if (channel == MHI_IN) {
		uint8_t buffer;

		slot = mhi_slot(m, m->in_ring, MHI_SLOTS, pointer);
		if (slot == MHI_SLOTS || slot == m->in_write || length > MHI_MESSAGE_MOST) {
			return mhi_break(m, "the device tells of a message where it was given no buffer");
		}
		buffer = m->in_buffer[slot];
		m->received++;
		if (m->message != NULL && length != 0) {
			m->message(m->context, m->memory + m->in_buffers + buffer * MHI_MESSAGE_MOST, length);
			if (m->broken) return m->broken; /* service withdrawn: do not ring either doorbell */
		}
		mhi_give(m, buffer);
		mhi_set_address(m, m->channel_bells + MHI_IN * 8, m->address + m->in_ring + m->in_write * 16);
	}
	return NULL;
}

/* What the device has put into the event rings, taken. NULL, or why the link is not used any more. */
static const char *
mhi_look(struct hakios_mhi *m)
{
	for (unsigned r = 0; r < MHI_EVENT_RINGS && m->ready && m->broken == NULL; r++) {
		uint32_t count = mhi_event_rings[r].entries, taken = 0;
		uint32_t *context = mhi_words(m, m->events) + r * MHI_CONTEXT;
		uint32_t written = mhi_slot(m, m->event_ring[r], count, mhi_get_address(context + 7));

		if (written == count) {
			return mhi_break(m, "the device's place in an event ring is not in it");
		}
		hakios_barrier();                       /* (the events after the place that says they are there) */
		for (; m->event_read[r] != written && m->broken == NULL; taken++) {
			const volatile uint32_t *event = mhi_words(m, m->event_ring[r]) + m->event_read[r] * 4;
			uint64_t pointer = event[0] | (uint64_t)event[1] << 32;
			uint32_t code = event[2] >> 24, length = event[2] & 0xffff, type = event[3] >> 16 & 0xff, channel = event[3] >> 24;

			m->event_read[r] = (m->event_read[r] + 1) % count;
			if (type == MHI_EVENT_TRANSFER && r == MHI_CHANNEL_EVENTS) {
				(void)mhi_transferred(m, pointer, code, length, channel);
			} else if (type == MHI_EVENT_COMMAND) {
				if (!m->sync_start || (r == 0 && m->pending && m->pending == pointer)) {
					m->code = code != 0 ? code : 0xff;
					m->pending = 0;
				}
			} else if (type == MHI_EVENT_STATE) {
				m->state = code;
				if (code == MHI_STATE_ERROR) {
					(void)mhi_break(m, "THE FIRMWARE HAS GIVEN UP");
				}
			} else if (type == MHI_EVENT_ENVIRONMENT) {
				if (r == 0) m->ee_event = code;
				if (!m->sync_start) m->environment = code;
			}
		}
		if (taken != 0 && !m->broken) {
			/* (the entry before the next to be read: free up to there) */
			uint32_t free_to = (m->event_read[r] + count - 1) % count;

			m->events_taken += taken;
			mhi_put_address(context + 9, m->address + m->event_ring[r] + free_to * 16);
			mhi_set_address(m, m->event_bells + r * 8, m->address + m->event_ring[r] + free_to * 16);
		}
	}
	return m->broken;
}

/* A command, and its answer waited for: five seconds at the most. */
static const char *
mhi_command(struct hakios_mhi *m, uint32_t command, uint32_t channel)
{
	uint32_t *entry = mhi_words(m, m->command_ring) + m->command_slot * 4;

	tell("wifi-start: posting cmd=%u ch=%u slot=%u event=%u state=%u\n",
	    command, channel, m->command_slot, m->ee_event, m->state);
	m->cmd = command;
	m->channel = channel;
	m->pending = m->address + m->command_ring + m->command_slot * 16;
	mhi_put_address(entry, 0);
	((volatile uint32_t *)entry)[2] = 0;
	((volatile uint32_t *)entry)[3] = channel << 24 | command << 16;
	m->command_slot = (m->command_slot + 1) % MHI_COMMAND_SLOTS;
	m->code = 0;
	mhi_put_address(mhi_words(m, m->commands) + 9, m->address + m->command_ring + m->command_slot * 16);
	mhi_set_address(m, MHI_REG_COMMAND_BELL, m->address + m->command_ring + m->command_slot * 16);
	for (uint32_t ms = 0; ms < 5000 && !mhi_cut_short(m); ms++) {
		if (mhi_look(m) != NULL) {
			return m->broken;
		}
		if (m->code != 0) {
			return m->code == MHI_CODE_SUCCESS ? NULL : mhi_break(m, "the device refuses a command");
		}
		mhi_pause(m, 1000);
	}
	m->status = mhi_reg(m, MHI_REG_STATUS);
	return mhi_break(m, mhi_cut_short(m) ? "the run ends" : "the device does not answer a command");
}

/* The SBL's M0 and the mission firmware's EE register can both
 * precede the firmware's own announcement on the control ring.
 * Poll with the command ring EMPTY. As in the M0 transition in the
 * phone's driver, advertise the current free places, never the initial
 * ones again: event consumption may already have wrapped the ring. */
static const char *
mhi_mission(struct hakios_mhi *m)
{
	for (unsigned ms = 0; ms < 1000 && !mhi_cut_short(m); ms++) {
		if (mhi_look(m)) return m->broken;
		m->status = mhi_reg(m, MHI_REG_STATUS);
		if (m->status == 0xffffffffu || (m->status & MHI_STATUS_ERROR))
			return mhi_break(m, "status lost before opening channels");
		if ((m->ee_event == MHI_IN_AMSS || m->ee_event == MHI_IN_WLAN) &&
		    MHI_STATUS_STATE(m->status) == MHI_STATE_M0) {
			tell("wifi-start: mission event=%u M0 after %u ms, refresh ER pointers\n", m->ee_event, ms);
			for (unsigned r = 0; r < MHI_EVENT_RINGS; r++) {
				uint32_t *context = mhi_words(m, m->events) + r * MHI_CONTEXT;
				mhi_set_address(m, m->event_bells + r * 8, mhi_get_address(context + 9));
			}
			return m->broken;
		}
		mhi_pause(m, 1000);
	}
	return mhi_break(m, mhi_cut_short(m) ? "the run ends" : "no mission event and M0");
}

/* The router's channel opened both ways, and the device given buffers for what it has to say. NULL, or what went wrong. */
static const char *
mhi_open(struct hakios_mhi *m)
{
	const char *problem;

	if (m->broken != NULL || !m->ready) {
		return m->broken != NULL ? m->broken : "the firmware was not started";
	}
	if (m->sync_start && (problem = mhi_mission(m))) return problem;
	m->out_write = m->out_done = m->in_write = m->sent = m->received = 0;
	mhi_context(m, mhi_words(m, m->channels) + MHI_OUT * MHI_CONTEXT, 1u | 2u << 8, 1, MHI_CHANNEL_EVENTS, m->out_ring,
	    MHI_SLOTS * 16, 0);
	mhi_context(m, mhi_words(m, m->channels) + MHI_IN * MHI_CONTEXT, 1u | 2u << 8, 2, MHI_CHANNEL_EVENTS, m->in_ring,
	    MHI_SLOTS * 16, 0);
	hakios_barrier();
	/* The old path starts with a NOP. The vendor starts the channels directly. */
	if ((problem = mhi_look(m)) != NULL || (!m->sync_start && (problem = mhi_command(m, MHI_COMMAND_NOTHING, 0))) ||
	    (problem = mhi_command(m, MHI_COMMAND_START, MHI_OUT)) != NULL ||
	    (problem = mhi_command(m, MHI_COMMAND_START, MHI_IN)) != NULL) {
		return problem;
	}
	for (unsigned i = 0; i < MHI_SLOTS - 1; i++) {
		mhi_give(m, (uint8_t)i);
	}
	mhi_set_address(m, m->channel_bells + MHI_IN * 8, m->address + m->in_ring + m->in_write * 16);
	if (m->broken) return m->broken;
	m->open = true;
	return NULL;
}

#define MHI_SAYS_FULL           "no room for another message yet"

/* One message to the device: given, not waited for. MHI_SAYS_FULL: none of its places is free; look, and try again. */
static const char *
mhi_send(struct hakios_mhi *m, const void *data, uint32_t length)
{
	uint32_t slot = m->out_write % MHI_SLOTS, *entry = mhi_words(m, m->out_ring) + slot * 4;

	if (m->broken != NULL || !m->open) {
		return m->broken != NULL ? m->broken : "the channel is not open";
	}
	if (length == 0 || length > MHI_MESSAGE_MOST) {
		return "no message of that length";
	}
	if (m->out_write - m->out_done >= MHI_SLOTS - 1) {
		return MHI_SAYS_FULL;
	}
	memcpy(m->memory + m->out_buffers + slot * MHI_MESSAGE_MOST, data, length);
	mhi_put_address(entry, m->address + m->out_buffers + slot * MHI_MESSAGE_MOST);
	((volatile uint32_t *)entry)[2] = length;
	((volatile uint32_t *)entry)[3] = MHI_TRANSFER;
	m->out_write++;
	m->sent++;
	mhi_put_address(mhi_words(m, m->channels) + MHI_OUT * MHI_CONTEXT + 9, m->address + m->out_ring + m->out_write % MHI_SLOTS * 16);
	mhi_set_address(m, m->channel_bells + MHI_OUT * 8, m->address + m->out_ring + m->out_write % MHI_SLOTS * 16);
	return m->broken;
}

/* ---- the stop ----------------------------------------------------------------------------------------- */

/*
 * The device asked to reset its MHI, and its answer waited for, a quarter of a second at the most: it has let go of our
 * memory then. Whether it answers or not, its reset pin follows (the caller's). Only while the link is up. True: it did.
 */
static bool
mhi_stop(struct hakios_mhi *m)
{
	uint32_t control;

	m->open = m->ready = false;
	if (m->broken == NULL) {
		m->broken = "stopped";
	}
	if (m->bar == 0 || (control = mhi_reg(m, MHI_REG_CONTROL)) == 0xffffffffu) {
		return false;
	}
	mhi_set(m, MHI_REG_CONTROL, control | MHI_CONTROL_RESET);
	for (uint32_t ms = 0; ms < 250; ms++) {
		/* RESET itself, or the wait between polls, can cost the link.
		 * An all-ones check after a read cannot protect a dead BAR. */
		control = mhi_reg(m, MHI_REG_CONTROL);
		if (control == 0xffffffffu) {
			return false;
		}
		if (!(control & MHI_CONTROL_RESET)) {
			return true;
		}
		mhi_pause(m, 1000);
	}
	return false;
}

#endif /* HAKIOS_MHI_H */
