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

int
main(void)
{
	capacity();
	wrap();
	replies();
	lifetime();
	printf("adreno_hfi_test: %u checks, %u failed\n", checks, failures);
	return failures != 0;
}
