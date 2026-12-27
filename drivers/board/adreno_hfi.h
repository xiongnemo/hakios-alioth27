/*
 * Pure admission and reply checks for the A6xx GMU queues. The driver can
 * preview a header in a private copy. The optional alioth governor polls
 * a snapshot using the same transaction checks as the workbench. No hardware access, clock, retry, vote or lock lives here.
 * A caller must hold the service lock across admission and publication, supply
 * a stable receive snapshot and stop this session before teardown. A reply
 * confirms a message only. It does not measure a clock.
 */
#ifndef HAKIOS_ADRENO_HFI_H
#define HAKIOS_ADRENO_HFI_H

#include <stdbool.h>
#include <stdint.h>

/* Matches the 4 KiB queues created by step_gmu_start(). Indices are in words. */
#define HFI_RING_WORDS 1024u
#define HFI_TX_ANSWER  1u         /* HFI_ANSWER in bits 19:16 */
#define HFI_TX_POLLS   10000u     /* the existing send path polls at most this often */

struct hfi_cursor {
	uint32_t words, read, write;
	bool lost;              /* caller detected loss or overwrite, not a firmware bit */
};

/* Never fold a corrupt producer index back into the queue. Return an
 * impossible occupancy on malformed input. An empty queue has read == write. */
static inline uint32_t
hfi_ring_used(struct hfi_cursor q)
{
	if (q.lost || q.words != HFI_RING_WORDS || q.read >= q.words || q.write >= q.words || ((q.read | q.write) & 3)) {
		return HFI_RING_WORDS;
	}
	return (q.write + q.words - q.read) % q.words;
}

/* The size field is eight bits. Reserve an entire padding unit so a full
 * queue cannot look empty. A refused send leaves both indices untouched. */
static inline bool
hfi_ring_fits(struct hfi_cursor q, uint32_t words)
{
	return words && words <= 255 && hfi_ring_used(q) + ((words + 3) & ~3u) <= HFI_RING_WORDS - 4;
}

/* The startup observer's strict echo predicate. Its caller has already
 * identified an answer by type and selected the echoed sequence. */
struct hfi_observation {
	uint32_t request, matching, header, echo, verdict;
	bool room, incomplete;   /* invalid or truncated receive span */
};

static inline bool
hfi_observed_echo(const struct hfi_observation *o)
{
	return !o->incomplete && o->matching == 1 && o->echo == o->request &&
	    ((o->header >> 8) & 0xff) >= 3 && o->verdict == 0;
}

enum hfi_tx_state {
	HFI_TX_IDLE, HFI_TX_WAIT, HFI_TX_ACK, HFI_TX_REFUSED, HFI_TX_INVALID, HFI_TX_EXPIRED, HFI_TX_STOPPED,
};

struct hfi_transaction {
	enum hfi_tx_state state;
	uint32_t issued, request, next_write, polls;
	uint64_t last_us, deadline_us;
	uint32_t answer_start, answer_end; /* bounds of the committed ACK span */
	bool unrelated;                  /* foreign traffic in this transaction */
};

/* Seed issued with the unmasked number of requests already sent in this
 * epoch. This API never wraps. Only hfi_vote_rollover() can explicitly
 * recycle a clean vote epoch. A timeout requires freshly initialised queues.
 * A pre-publication lack of space consumes no sequence number. */
static inline bool
hfi_tx_begin(struct hfi_transaction *t, bool running, struct hfi_cursor q, uint32_t id,
    uint32_t words, uint64_t now_us, uint32_t timeout_us)
{
	if (!running) {
		t->state = HFI_TX_STOPPED;
	}
	if (t->state != HFI_TX_IDLE && t->state != HFI_TX_ACK) {
		return false;
	}
	if (hfi_ring_used(q) == HFI_RING_WORDS) {
		t->state = HFI_TX_INVALID;
		return false;
	}
	if (t->issued >= 0xfff || id > 255 || !hfi_ring_fits(q, words) || !timeout_us || timeout_us > 1000000 ||
	    now_us < t->last_us || now_us > UINT64_MAX - timeout_us) {
		return false;
	}
	t->request = (++t->issued << 20) | (words << 8) | id;
	t->next_write = (q.write + ((words + 3) & ~3u)) % q.words;
	t->polls = 0;
	t->answer_start = t->answer_end = HFI_RING_WORDS;
	t->unrelated = q.read != q.write;
	t->last_us = now_us;
	t->deadline_us = now_us + timeout_us;
	t->state = HFI_TX_WAIT;
	return true;
}

/* One bounded, immutable snapshot of the response ring, taken after the
 * producer barrier. Mark any known loss in q.lost. Modulo indices alone
 * cannot detect an unreported producer lap.
 * Examine the entire committed span before accepting even one matching ACK.
 * Do not infer a command ID or a sequence from the answer's own header. */
static inline enum hfi_tx_state
hfi_tx_poll(struct hfi_transaction *t, bool running, uint64_t now_us, struct hfi_cursor q,
    const uint32_t *snapshot, uint32_t storage_words)
{
	if (!running) {
		return t->state = HFI_TX_STOPPED;
	}
	if (t->state != HFI_TX_WAIT) {
		return HFI_TX_IDLE;   /* a completed request cannot yield a second ACK */
	}
	if (now_us < t->last_us || now_us >= t->deadline_us || t->polls >= HFI_TX_POLLS) {
		return t->state = HFI_TX_EXPIRED;
	}
	t->last_us = now_us;
	t->polls++;

	uint32_t left = hfi_ring_used(q), at = q.read;
	struct hfi_observation o = { .request = t->request };
	if (!snapshot || storage_words != HFI_RING_WORDS || left >= HFI_RING_WORDS) {
		return t->state = HFI_TX_INVALID;
	}
	while (left) {
		uint32_t header = snapshot[at], words = (header >> 8) & 0xff;
		uint32_t padded = (words + 3) & ~3u;
		if (((header >> 16) & 15) != HFI_TX_ANSWER || words < 3 || padded > left) {
			return t->state = HFI_TX_INVALID;
		}
		uint32_t echo = snapshot[(at + 1) % q.words];
		if ((echo >> 20) == t->issued) {
			o.matching++;
			o.header = header;
			o.echo = echo;
			o.verdict = snapshot[(at + 2) % q.words];
		} else {
			t->unrelated = true;
		}
		left -= padded;
		at = (at + padded) % q.words;
	}
	if (o.matching) {
		if (hfi_observed_echo(&o)) {
			t->answer_start = q.read;
			t->answer_end = q.write;
			t->state = HFI_TX_ACK;
		} else {
			t->state = o.matching == 1 && o.echo == o.request ? HFI_TX_REFUSED : HFI_TX_INVALID;
		}
	} else if (t->polls == HFI_TX_POLLS) {
		t->state = HFI_TX_EXPIRED;
	}
	return t->state;
}

/* A single owner starts after the five acknowledged startup commands.
 * A normal GX vote uses 6..0xffd. The last two numbers remain available
 * for an emergency floor request and slumber, even if rollover fails.
 * Keep one zero-initialised record for the lifetime of these queues. */
#define HFI_VOTE_SEED 5u
#define HFI_VOTE_LAST 0xffdu

struct hfi_vote_epoch {
	uint64_t last_us;
	uint32_t acknowledged, command_end, answer_end;
	bool failed;
};

/* Call exactly once per normal attempt, including failures, under the
 * submission lock. confirmed includes the caller's transport, consumption
 * and clock checks. Fallback and teardown can never start a new epoch.
 * A timeout, a skipped number or even an unrelated reply in an earlier
 * poll makes this history ineligible, even if the queues are later empty. */
static inline bool
hfi_vote_record(struct hfi_vote_epoch *e, const struct hfi_transaction *t, bool confirmed)
{
	if (!e) {
		return false;
	}
	uint32_t prev = e->acknowledged ? e->acknowledged : HFI_VOTE_SEED;
	if (e->failed || !confirmed || !t || t->state != HFI_TX_ACK || !t->polls || t->unrelated ||
	    prev < HFI_VOTE_SEED || prev >= HFI_VOTE_LAST || t->issued != prev + 1 ||
	    t->request != ((t->issued << 20) | (4u << 8) | 30u) || t->last_us >= t->deadline_us ||
	    t->answer_end >= HFI_RING_WORDS || t->answer_start >= HFI_RING_WORDS ||
	    t->next_write >= HFI_RING_WORDS || ((t->answer_start | t->answer_end | t->next_write) & 3) ||
	    t->answer_start == t->answer_end ||
	    (e->acknowledged && (t->last_us <= e->last_us || t->answer_start != e->answer_end ||
	        t->next_write != (e->command_end + 4) % HFI_RING_WORDS))) {
		e->failed = true;
		return false;
	}
	e->acknowledged = t->issued;
	e->last_us = t->last_us;
	e->command_end = t->next_write;
	e->answer_end = t->answer_end;
	return true;
}

/* After consuming the final answer and before admitting the next command,
 * check two independent, barrier-separated snapshots of command, answer
 * and debug cursors under the same lock. Preserve both cursor positions
 * across rollover. The next begin() will issue 6, never zero.
 *
 * Requires an ordered, single-reply GMU and no hidden producer lap. A
 * second, arbitrarily delayed copy of an already consumed answer with the
 * same 12-bit number and message is indistinguishable on this wire. Do
 * not call this for a transport that cannot uphold those guarantees. */
static inline bool
hfi_vote_rollover(struct hfi_vote_epoch *e, uint32_t *issued, bool running,
    const struct hfi_cursor a[3], const struct hfi_cursor b[3])
{
	if (!e) {
		return false;
	}
	if (!e->failed && e->last_us && running && issued && *issued == HFI_VOTE_LAST && e->acknowledged == *issued &&
	    a && b && a != b && a[0].read == e->command_end && a[1].read == e->answer_end) {
		for (unsigned i = 0; i < 3; i++) {
			if (hfi_ring_used(a[i]) || hfi_ring_used(b[i]) || a[i].read != b[i].read) {
				e->failed = true;
				return false;
			}
		}
		*issued = e->acknowledged = HFI_VOTE_SEED;
		return true;
	}
	e->failed = true;
	return false;
}

#endif /* HAKIOS_ADRENO_HFI_H */
