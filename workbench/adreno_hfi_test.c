/* Host snapshots only. Do not include the driver or map a hardware ring. */
#include <stdio.h>
#include "board/adreno_hfi.h"

static unsigned checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "line %d: %s\n", __LINE__, #c); } } while (0)

#define N HFI_RING_WORDS
static const struct hfi_cursor empty = { .words = N };
static const struct hfi_cursor one = { .words = N, .write = 4 };
static const struct hfi_cursor two = { .words = N, .write = 8 };
/* Arbitrary outer ID and sequence. Only type, length, echoed request and verdict matter. */
static const uint32_t answer = 0xabc10355;

static void
capacity(void)
{
	static const uint32_t sizes[] = { 0, 1, 4, 5, 16, 128, 255, 256, UINT32_MAX };
	for (uint32_t r = 0; r < N; r += 4) {
		for (uint32_t w = 0; w < N; w += 4) {
			struct hfi_cursor q = { .words = N, .read = r, .write = w };
			/* Count available four-word units up to but excluding the reader's. */
			uint32_t free = (r > w ? r - w : N - w + r) / 4 - 1;
			for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
				uint32_t len = sizes[i];
				CHECK(hfi_ring_fits(q, len) == (len > 0 && len <= 255 && (len + 3) / 4 <= free));
			}
			CHECK(hfi_ring_fits(q, 4) == ((w + 4) % N != r)); /* startup hfi_vote_fits */
		}
	}
	struct hfi_cursor bad[] = {
		{ .words = 0 }, { .words = N + 4 }, { .words = N, .read = 2 }, { .words = N, .write = 7 },
		{ .words = N, .read = N }, { .words = N, .write = UINT32_MAX }, { .words = N, .lost = true },
	};
	for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		CHECK(!hfi_ring_fits(bad[i], 1));
	}
}

static void
wrap(void)
{
	struct hfi_transaction t = { .issued = 3 };
	struct hfi_cursor q = { .words = N, .read = 4, .write = N - 4 };
	uint32_t ring[N] = { 0 };
	CHECK(!hfi_tx_begin(&t, true, q, 30, 5, 1, 100) && t.issued == 3);
	q.read = 8;
	CHECK(hfi_tx_begin(&t, true, q, 30, 5, 1, 100) && t.request == 0x40051e && t.next_write == 4);
	CHECK(!hfi_tx_begin(&t, true, empty, 1, 1, 2, 100) && t.issued == 4);
	/* A complete five-word response straddles the tail. Its two trailing
	 * words and the padding contain an apparent second answer. */
	q.read = N - 4;
	q.write = 4;
	ring[N - 4] = 0x00010500;
	ring[N - 3] = t.request;
	ring[N - 1] = ring[0] = ring[1] = answer;
	ring[2] = t.request;
	CHECK(hfi_tx_poll(&t, true, 2, q, ring, N) == HFI_TX_ACK);
	CHECK(hfi_tx_poll(&t, true, 3, q, ring, N) == HFI_TX_IDLE);
	CHECK(hfi_tx_begin(&t, true, empty, 30, 5, 4, 100));
	CHECK(hfi_tx_poll(&t, true, 5, q, ring, N) == HFI_TX_WAIT); /* delayed prior reply */
	ring[0] = answer;
	ring[1] = t.request;
	ring[2] = 0;
	CHECK(hfi_tx_poll(&t, true, 6, one, ring, N) == HFI_TX_ACK);
}

static enum hfi_tx_state
check_reply(struct hfi_cursor q, const uint32_t *data, uint32_t storage)
{
	struct hfi_transaction t = { .issued = 3 };
	CHECK(hfi_tx_begin(&t, true, empty, 30, 4, 0, 100));
	return hfi_tx_poll(&t, true, 1, q, data, storage);
}

static void
replies(void)
{
	const uint32_t request = 0x40041e;
	uint32_t ring[N] = { answer, request, 0, 0, answer, request, 0 };
	CHECK(check_reply(one, ring, N) == HFI_TX_ACK);
	CHECK(check_reply(empty, ring, N) == HFI_TX_WAIT); /* stale data past write */
	CHECK(check_reply(two, ring, N) == HFI_TX_INVALID); /* two successes */
	ring[2] = 1;
	CHECK(check_reply(one, ring, N) == HFI_TX_REFUSED);
	CHECK(check_reply(two, ring, N) == HFI_TX_INVALID); /* later yes cannot mask no */
	ring[2] = 0;
	for (unsigned bit = 0; bit < 32; bit++) {
		ring[1] = request ^ (1u << bit);
		CHECK(check_reply(one, ring, N) == (bit < 20 ? HFI_TX_INVALID : HFI_TX_WAIT));
	}
	CHECK(check_reply(two, ring, N) == HFI_TX_ACK); /* unrelated sequence followed by ours */
	ring[1] = request;
	CHECK(check_reply(one, NULL, N) == HFI_TX_INVALID);
	CHECK(check_reply(one, ring, N - 1) == HFI_TX_INVALID);
	CHECK(check_reply(one, ring, UINT32_MAX) == HFI_TX_INVALID);
	struct hfi_cursor q = one;
	q.lost = true;
	CHECK(check_reply(q, ring, N) == HFI_TX_INVALID);
	q = one;
	q.write += N;
	CHECK(check_reply(q, ring, N) == HFI_TX_INVALID);
	q = one;
	q.read = UINT32_MAX;
	CHECK(check_reply(q, ring, N) == HFI_TX_INVALID);
	/* Invalid trailing data disqualifies the whole snapshot, including the first ACK. */
	uint32_t broken[] = { 0, 0x10000, 0x10100, 0x10200, 0x10500, 0x1ff00, 0x300, 0x20300 };
	for (unsigned i = 0; i < sizeof(broken) / sizeof(broken[0]); i++) {
		ring[4] = broken[i];
		CHECK(check_reply(two, ring, N) == HFI_TX_INVALID);
		ring[0] = broken[i];
		CHECK(check_reply(one, ring, N) == HFI_TX_INVALID);
		ring[0] = answer;
	}
}

static void
lifetime(void)
{
	struct hfi_transaction t = { 0 };
	uint32_t ring[N] = { answer, 0x10041e, 0 };
	CHECK(!hfi_tx_begin(&t, true, empty, 256, 4, 1, 99) && t.issued == 0);
	CHECK(!hfi_tx_begin(&t, true, empty, 30, 4, UINT64_MAX - 1, 2));
	CHECK(!hfi_tx_begin(&t, true, empty, 30, 4, 0, 0));
	CHECK(!hfi_tx_begin(&t, true, empty, 30, 4, 0, 1000001));
	CHECK(hfi_tx_begin(&t, true, empty, 30, 4, 1, 99));
	CHECK(hfi_tx_poll(&t, true, 100, one, ring, N) == HFI_TX_EXPIRED);
	CHECK(hfi_tx_poll(&t, true, 101, one, ring, N) != HFI_TX_ACK);
	CHECK(!hfi_tx_begin(&t, true, empty, 30, 4, 102, 99));
	t = (struct hfi_transaction){ 0 };
	CHECK(!hfi_tx_begin(&t, false, empty, 30, 4, 1, 99));
	CHECK(!hfi_tx_begin(&t, true, empty, 30, 4, 1, 99));
	t = (struct hfi_transaction){ 0 };
	CHECK(hfi_tx_begin(&t, true, empty, 30, 4, 1, 99));
	CHECK(hfi_tx_poll(&t, false, 2, one, ring, N) == HFI_TX_STOPPED);
	CHECK(!hfi_tx_begin(&t, true, empty, 30, 4, 3, 99));
	t = (struct hfi_transaction){ 0 };
	CHECK(hfi_tx_begin(&t, true, empty, 30, 4, 2, 99));
	CHECK(hfi_tx_poll(&t, true, 1, one, ring, N) == HFI_TX_EXPIRED);
	t = (struct hfi_transaction){ 0 };
	CHECK(hfi_tx_begin(&t, true, empty, 30, 4, 2, 99));
	for (unsigned i = 1; i < HFI_TX_POLLS; i++) {
		CHECK(hfi_tx_poll(&t, true, 3, empty, ring, N) == HFI_TX_WAIT);
	}
	struct hfi_transaction last = t;
	CHECK(hfi_tx_poll(&last, true, 3, one, ring, N) == HFI_TX_ACK);
	CHECK(hfi_tx_poll(&t, true, 3, empty, ring, N) == HFI_TX_EXPIRED);
	CHECK(hfi_tx_poll(&t, true, 3, one, ring, N) != HFI_TX_ACK);
	t = (struct hfi_transaction){ 0 };
	struct hfi_cursor lost = empty;
	lost.lost = true;
	CHECK(!hfi_tx_begin(&t, true, lost, 30, 4, 2, 99) && t.state == HFI_TX_INVALID);
	CHECK(!hfi_tx_begin(&t, true, empty, 30, 4, 2, 99));
	t = (struct hfi_transaction){ .issued = 0xffe };
	CHECK(hfi_tx_begin(&t, true, empty, 30, 4, 2, 99));
	ring[1] = 0xfff0041e;
	CHECK(hfi_tx_poll(&t, true, 3, one, ring, N) == HFI_TX_ACK);
	CHECK(!hfi_tx_begin(&t, true, empty, 30, 4, 4, 99) && t.issued == 0xfff);
}

/* One normal vote against an empty command queue. Vary ACK lengths and
 * make the first answer straddle the ring boundary. */
static struct hfi_transaction
vote(struct hfi_vote_epoch e, uint32_t no, uint32_t words)
{
	uint32_t ring[N] = { 0 };
	uint32_t command = e.acknowledged ? e.command_end : N - 4;
	uint32_t start = e.acknowledged ? e.answer_end : N - 4;
	struct hfi_cursor out = { .words = N, .read = command, .write = command };
	struct hfi_cursor in = { .words = N, .read = start, .write = (start + ((words + 3) & ~3u)) % N };
	struct hfi_transaction t = { .issued = no - 1 };
	CHECK(hfi_tx_begin(&t, true, out, 30, 4, e.last_us + 1, 3000));
	CHECK(t.request == ((no << 20) | 0x41e));
	ring[start] = 0x10000 | (words << 8);
	ring[start + 1] = t.request;
	CHECK(hfi_tx_poll(&t, true, e.last_us + 2, in, ring, N) == HFI_TX_ACK);
	CHECK(t.answer_start == start && t.answer_end == in.write);
	return t;
}

static void
rollover_failures(struct hfi_vote_epoch clean, const struct hfi_cursor heads[3])
{
	struct hfi_cursor copy[3] = { heads[0], heads[1], heads[2] };
	/* A real mismatch and each corrupt cursor must poison the session.
	 * Returning the cursors to their original positions cannot rescue it. */
	for (unsigned i = 0; i < 3; i++) {
		struct hfi_cursor q = heads[i], busy = q, lost = q, moved = q;
		busy.write = (busy.write + 4) % N;
		lost.lost = true;
		moved.read = moved.write = (q.read + 4) % N;
		struct hfi_cursor bad[] = { busy, lost, moved, { .words = 0 },
		    { .words = N, .read = 1, .write = 1 }, { .words = N, .read = N, .write = N } };
		for (unsigned j = 0; j < sizeof(bad) / sizeof(bad[0]); j++) {
			struct hfi_vote_epoch e = clean;
			uint32_t no = HFI_VOTE_LAST;
			copy[i] = bad[j];
			CHECK(!hfi_vote_rollover(&e, &no, true, heads, copy));
			CHECK(e.failed && no == HFI_VOTE_LAST);
			e = clean;
			CHECK(!hfi_vote_rollover(&e, &no, true, copy, heads));
			copy[i] = q;
			CHECK(!hfi_vote_rollover(&e, &no, true, copy, heads));
		}
	}
	/* A still-empty but wrong consumer position is insufficient. */
	for (unsigned i = 0; i < 2; i++) {
		struct hfi_vote_epoch e = clean;
		uint32_t no = HFI_VOTE_LAST;
		struct hfi_cursor second[3] = { heads[0], heads[1], heads[2] };
		second[i].read = second[i].write = (heads[i].read + 4) % N;
		copy[i] = second[i];
		CHECK(!hfi_vote_rollover(&e, &no, true, copy, second) && no == HFI_VOTE_LAST);
		copy[i] = heads[i];
	}
	uint32_t ids[] = { 0, 5, 0xffc, 0xffe, 0xfff, 0x1000, UINT32_MAX };
	for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
		struct hfi_vote_epoch e = clean;
		uint32_t no = ids[i];
		CHECK(!hfi_vote_rollover(&e, &no, true, copy, heads) && no == ids[i]);
	}
	uint32_t no = HFI_VOTE_LAST;
	struct hfi_vote_epoch e = clean;
	CHECK(!hfi_vote_rollover(&e, &no, false, copy, heads));
	e = clean;
	CHECK(!hfi_vote_rollover(&e, &no, true, heads, heads));
	e = clean;
	e.acknowledged--;   /* issued but not yet acknowledged */
	CHECK(!hfi_vote_rollover(&e, &no, true, copy, heads));
	e = (struct hfi_vote_epoch){ 0 };
	CHECK(!hfi_vote_rollover(&e, &no, true, copy, heads) && no == HFI_VOTE_LAST);
}

static void
epochs(void)
{
	struct hfi_vote_epoch e = { 0 };
	uint32_t no = HFI_VOTE_SEED;
	struct hfi_transaction first = { 0 };
	for (unsigned epoch = 0; epoch < 3; epoch++) {
		struct hfi_transaction t = { 0 };
		while (no < HFI_VOTE_LAST) {
			no++;
			t = vote(e, no, no == 6 ? 5 : no % 17 ? 3 : 255);
			if (no == 6) first = t;
			CHECK(hfi_vote_record(&e, &t, true));
			CHECK(!e.failed && e.acknowledged == no && e.answer_end == t.answer_end);
		}
		struct hfi_cursor a[3] = {
			{ .words = N, .read = t.next_write, .write = t.next_write },
			{ .words = N, .read = t.answer_end, .write = t.answer_end },
			empty,
		};
		struct hfi_cursor b[3] = { a[0], a[1], a[2] };
		if (!epoch) rollover_failures(e, a);
		struct hfi_vote_epoch bad = e;
		struct hfi_transaction reserved = vote(e, 0xffe, 3);
		CHECK(!hfi_vote_record(&bad, &reserved, true));
		CHECK(!hfi_vote_rollover(&bad, &no, true, a, b) && no == 0xffd);
		CHECK(hfi_vote_rollover(&e, &no, true, a, b));
		CHECK(no == 5 && e.acknowledged == no && e.last_us == t.last_us);
		CHECK(e.command_end == t.next_write && e.answer_end == t.answer_end);
		/* The previous first transaction has exactly the next wire request.
		 * Even correct-looking cursors cannot recycle a recorded old ACK. */
		bad = e;
		first.next_write = (e.command_end + 4) % N;
		first.answer_start = e.answer_end;
		first.answer_end = (e.answer_end + 8) % N;
		CHECK(!hfi_vote_record(&bad, &first, true));
	}
}

static void
rejected_histories(void)
{
	struct hfi_vote_epoch e = { 0 };
	struct hfi_transaction first = vote(e, 6, 3);
	CHECK(hfi_vote_record(&e, &first, true));
	struct hfi_transaction next = vote(e, 7, 3);
	for (unsigned i = 0; i < 11; i++) {
		struct hfi_vote_epoch bad = e;
		struct hfi_transaction x = next;
		switch (i) {
		case 0: x.state = HFI_TX_WAIT; break;
		case 1: x.state = HFI_TX_EXPIRED; break;
		case 2: x.state = HFI_TX_REFUSED; break;
		case 3: x.state = HFI_TX_INVALID; break;
		case 4: x.state = HFI_TX_STOPPED; break;
		case 5: x.request ^= 1; break;
		case 6: x.next_write += 4; break;
		case 7: x.answer_start += 8; break;
		case 8: x = first; break;
		case 9: x = vote(e, 8, 3); break;
		default: break; /* caller rejected a successful ACK */
		}
		CHECK(!hfi_vote_record(&bad, &x, i != 10));
		CHECK(bad.failed && !hfi_vote_record(&bad, &next, true));
	}
	/* Generic fallback may drain an old reply. Normal votes must disallow
	 * that history even if the correct ACK follows in a separate poll. */
	for (unsigned later = 0; later < 2; later++) {
		struct hfi_vote_epoch bad = e;
		struct hfi_transaction t = { .issued = 6 };
		uint32_t ring[N] = { answer, first.request, 0, 0, answer, next.request, 0 };
		struct hfi_cursor out = { .words = N, .read = e.command_end, .write = e.command_end };
		struct hfi_cursor in = two;
		CHECK(hfi_tx_begin(&t, true, out, 30, 4, 3, 3000));
		if (later) {
			CHECK(hfi_tx_poll(&t, true, 4, one, ring, N) == HFI_TX_WAIT);
			in.read = 4;
		}
		CHECK(hfi_tx_poll(&t, true, 5, in, ring, N) == HFI_TX_ACK && t.unrelated);
		CHECK(!hfi_vote_record(&bad, &t, true));
	}
}

int
main(void)
{
	capacity();
	wrap();
	replies();
	lifetime();
	epochs();
	rejected_histories();
	printf("adreno_hfi_test: %u checks, %u failed\n", checks, failures);
	return failures != 0;
}
