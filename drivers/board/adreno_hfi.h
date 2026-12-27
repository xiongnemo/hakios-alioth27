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
};

/* Seed issued with the unmasked number of requests already sent in this
 * queue lifetime. No reuse of a 12-bit number, even after a timeout. A new
 * session needs freshly initialised queues, not just an empty read snapshot.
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
		}
		left -= padded;
		at = (at + padded) % q.words;
	}
	if (o.matching) {
		if (hfi_observed_echo(&o)) {
			t->state = HFI_TX_ACK;
		} else {
			t->state = o.matching == 1 && o.echo == o.request ? HFI_TX_REFUSED : HFI_TX_INVALID;
		}
	} else if (t->polls == HFI_TX_POLLS) {
		t->state = HFI_TX_EXPIRED;
	}
	return t->state;
}

#endif /* HAKIOS_ADRENO_HFI_H */
