/*
 * Alioth only, after the opt-in firmware trial. One owner: the bring-up
 * thread until board_bt_start, then bt_host.c's carrier. At loader return
 * all other processors have stopped. The online check may run under a
 * host lock, so it only reads the latch.
 */
#include "bt_queue.h"

static bool bt6390_running;
static int
bt6390_online(void)
{
	return __atomic_load_n(&bt6390_running, __ATOMIC_ACQUIRE);
}

/* The two directions of Qualcomm in-band sleep are independent. The
 * bytes below are control bytes only at the start of a new H4 packet. */
enum { QCA_WAKE_ACK = 0xfc, QCA_WAKE_IND = 0xfd, QCA_SLEEP_IND = 0xfe };
static struct {
	bool awake, waking, peer_asleep;
	unsigned acks, have, tx_depth, rx_depth;
	uint64_t frame_until, last_tx;
	uint8_t frame[BT_H4_MOST], bytes[32768];
	struct bt_ring packets;
} link6390;

static bool
bt6390_byte(uint8_t byte)
{
	if (!link6390.have) {
		switch (byte) {
		case QCA_WAKE_IND:
			link6390.peer_asleep = false;
			return ++link6390.acks <= 16;
		case QCA_SLEEP_IND:
			link6390.peer_asleep = true;
			return true;
		case QCA_WAKE_ACK:
			if (link6390.waking) {
				link6390.waking = false;
				link6390.awake = true;
			}
			return true; /* a stale ACK never makes a sleeping sender ready */
		case BT_H4_EVENT: case BT_H4_ACL: case BT_H4_SCO: case BT_H4_ISO:
			link6390.peer_asleep = false;
			link6390.frame_until = now_us() + 250000;
			break;
		default:
			return false;
		}
	}
	if (link6390.have >= sizeof(link6390.frame)) return false;
	link6390.frame[link6390.have++] = byte;
	unsigned n = bt_h4_length(link6390.frame, link6390.have);
	if (n > sizeof(link6390.frame)) return false;
	if (n && n == link6390.have) {
		link6390.have = 0;
		return bt_ring_put(&link6390.packets, link6390.frame, n);
	}
	return true;
}

/* Drain between FIFO refills as well as while waiting for a packet. The
 * byte-wide RX selected before the ROM check stays in effect throughout.
 * 115200 8N1 takes 87 us per byte. Allow twice that plus 250 ms for
 * scheduling, with a fixed deadline even if only a header arrives. */
static bool
bt6390_drain(unsigned *received)
{
	if (!bt6390_live()) return false;
	uint32_t irq = rd(SE(0x640));
	if (irq) wr(SE(0x648), irq);
	if (irq & S_ERRORS) {
		if (received) hakios_say("bt6390: RX handoff error irq=%#x\n", irq);
		return false;
	}
	if (link6390.have) {
		unsigned size = bt_h4_length(link6390.frame, link6390.have);
		if (now_us() >= link6390.frame_until + 180u * size) return false;
	}
	/* GENI may expose the final byte in a separate FIFO read. Recheck
	 * for it even for a zero-wait poll, without starving a pending TX. */
	for (unsigned burst = 0; burst < 4; burst++) {
		unsigned words = rd(SE(0x804)) & 0x1ffffff;
		if (words > link6390.rx_depth) return false;
		if (!words) break;
		if (received) *received += words;
		while (words--) {
			if (!bt6390_byte((uint8_t)rd(SE(0x780)))) return false;
		}
	}
	return true;
}

static bool
bt6390_capture(void)
{
	return bt6390_drain(NULL);
}

static bool
bt6390_tx(const uint8_t *packet, unsigned n)
{
	if (!bt6390_live() || (rd(SE(0x40)) & 1) || (rd(SE(0x800)) & 0xfffffff)) return false;
	wr(SE(0x618), ~0u);
	wr(SE(0x270), n);
	wr(SE(0x600), START);
	unsigned sent = 0;
	uint64_t until = now_us() + 100000 + 180u * n;
	while (now_us() < until && bt6390_capture()) {
		uint32_t irq = rd(SE(0x610));
		if (irq & M_ERRORS) return false;
		if (irq & M_DONE) return sent == n;
		unsigned used = rd(SE(0x800)) & 0xfffffff;
		if (used > link6390.tx_depth) return false;
		while (used < link6390.tx_depth && sent < n) {
			wr(SE(0x700), packet[sent++]);
			used++;
			/* Ignore any old ACK captured before placing WAKE_IND in TX. */
			if (n == 1 && packet[0] == QCA_WAKE_IND) link6390.waking = true;
		}
		sleep_us(80);
	}
	return false;
}

/* Never insert an ACK in a partly transmitted H4 packet. */
static bool
bt6390_service(void)
{
	const uint8_t ack = QCA_WAKE_ACK;
	for (unsigned n = 0; ; n++) {
		if (!bt6390_capture()) return false;
		if (!link6390.acks) return true;
		if (n == 16) return false;
		link6390.acks--;
		if (!bt6390_tx(&ack, 1)) return false;
	}
}

static bool
bt6390_wake(void)
{
	const uint8_t wake = QCA_WAKE_IND;
	if (!bt6390_service()) return false;
	if (link6390.awake) return true;
	if (!bt6390_tx(&wake, 1)) return false;
	uint64_t until = now_us() + 1000000;
	while (now_us() < until && bt6390_service()) {
		if (link6390.awake) return true;
		sleep_us(100);
	}
	return false;
}

/* Non-retryable errors include partial TX, a truncated RX frame and a
 * missing WAKE_ACK. Keep the fault latched until the next boot. */
static void
bt6390_fault(void)
{
	__atomic_store_n(&bt6390_running, false, __ATOMIC_RELEASE);
	__atomic_store_n(&board_bt_state, -1, __ATOMIC_RELEASE);
	bool clean = bt6390_cleanup();
	hakios_say("bt6390: H4 transport stopped, restore %s\n", clean ? "done" : "failed");
}

static int
bt6390_send(const uint8_t *packet, unsigned n)
{
	if (!bt6390_online()) return EIO;
	if (!packet || !n || n > BT_H4_MOST || bt_h4_from_host(packet, n, BT_H4_MOST) != (int)n) return EINVAL;
	if (!bt6390_wake() || !bt6390_tx(packet, n) || !bt6390_service()) {
		bt6390_fault();
		return EIO;
	}
	link6390.last_tx = now_us();
	return 0;
}

static int
bt6390_receive(uint8_t *packet, unsigned room, unsigned wait_ms)
{
	if (!bt6390_online()) return -1;
	uint64_t until = now_us() + (wait_ms > 5 ? 5 : wait_ms) * 1000u;
	const uint8_t sleep = QCA_SLEEP_IND;
	while (bt6390_service()) {
		unsigned n = bt_ring_next(&link6390.packets);
		if (n) {
			if (!packet || n > room) break;
			return (int)bt_ring_take(&link6390.packets, packet);
		}
		/* Let our end sleep after 200 ms without a write. The receiver
		 * stays armed for the controller's independent WAKE_IND. */
		if (link6390.awake && now_us() - link6390.last_tx >= 200000) {
			if (!bt6390_tx(&sleep, 1)) break;
			link6390.awake = false;
			continue;
		}
		if (now_us() >= until) return 0;
		sleep_us(link6390.peer_asleep ? 1000 : 200);
	}
	bt6390_fault();
	return -1;
}

static const struct board_bt_controller bt6390_controller = {
	.name = "QCA6390", .send = bt6390_send, .receive = bt6390_receive, .online = bt6390_online,
};

/* Only status and counts here. Never log the receive data or an address.
 * The failed phase may itself have lost the clock. */
static bool
bt6390_handoff_failure(const char *phase)
{
	if (!bt6390_live()) {
		hakios_say("bt6390: handoff %s clocks off\n", phase);
		return false;
	}
	hakios_say("bt6390: handoff %s status=%#x tx=%u rx=%u rfr=%#x cts_mask=%u byte_rx=%u buffered=%u partial=%u queued=%u\n",
	    phase, rd(SE(0x40)), rd(SE(0x800)) & 0xfffffff, rd(SE(0x804)) & 0x1ffffff,
	    rd(SE(0x2ac)), (rd(SE(0x25c)) >> 1) & 1, bt6390_byte_rx, rx_left, link6390.have, (unsigned)link6390.packets.count);
	return false;
}

/* Read_BD_ADDR ended on a packet boundary. A final byte can surface
 * during RX cancellation too. Accept only inter-packet IBS controls.
 * No TX here: service a peer wake once CTS/RFR are active. In particular
 * an ACK received before our own WAKE_IND cannot satisfy the handshake. */
static bool
bt6390_boundary(const char *phase, unsigned *received)
{
	if (!bt6390_drain(received) || link6390.have || link6390.packets.count ||
	    (rd(SE(0x804)) & 0x1ffffff) || (rd(SE(0x640)) & S_ERRORS)) {
		return bt6390_handoff_failure(phase);
	}
	return true;
}

/* Stop the ROM's open-ended read between two packets: a cancel, and an
 * abort when the sequencer does not take it, as qcom_geni_serial.c stops a
 * read. On the K40 the cancel was not taken in 5 ms (2026-12-28, status
 * 0x41000), while cleanup's abort always was. The FIFO is left for
 * bt6390_boundary(). Clear only these two commands' own status bits: any
 * error beside them is still refused there. */
#define S_CANCELLED     (1u << 4)
#define S_ABORTED       (1u << 5)
static bool
bt6390_stop_read(void)
{
	wr(SE(0x634), 4);
	if (!wait_clear(SE(0x40), 0x1001, 500)) {
		hakios_say("bt6390: cancel not taken, status=%#x s_irq=%#x lines rx=%u cts=%u, abort\n", rd(SE(0x40)), rd(SE(0x640)),
		    rd(GPIO_IO(W->uart_pins[3])) & 1, rd(GPIO_IO(W->uart_pins[0])) & 1);
		wr(SE(0x634), 2);
		if (!wait_clear(SE(0x40), 0x1001, 500)) return bt6390_handoff_failure("abort");
		/* its status bit may follow the idle state */
		for (unsigned i = 0; i < 100 && !(rd(SE(0x640)) & S_ABORTED); i++) bt_wait_us(10);
		wr(SE(0x20), 1);
	}
	wr(SE(0x648), rd(SE(0x640)) & (S_CANCELLED | S_ABORTED));
	return true;
}

/* Change from the ROM's open RFR to hardware CTS/RFR while idle. Demand
 * a two-way IBS exchange and a fresh HCI response with flow control on
 * before opening the host transport. Discard no pending data. */
static bool
bt6390_publish(void)
{
	uint8_t e[258];
	if (!bt6390_live() || !bt6390_byte_rx || rx_left || rd(SE(0x2ac)) || (rd(SE(0x800)) & 0xfffffff))
		return bt6390_handoff_failure("preflight");
	link6390.packets.bytes = link6390.bytes;
	link6390.packets.size = sizeof(link6390.bytes);
	link6390.tx_depth = (rd(SE(0xe24)) >> 16) & 63;
	link6390.rx_depth = (rd(SE(0xe28)) >> 16) & 63;
	if (!link6390.tx_depth || !link6390.rx_depth) return bt6390_handoff_failure("fifo");
	unsigned before = 0, after = 0;
	if (!bt6390_boundary("before-cancel", &before)) return false;
	if (!bt6390_stop_read()) return false;
	if (!bt6390_boundary("after-cancel", &after)) return false;
	wr(SE(0x25c), 0);
	wr(SE(0x630), START);
	if (rd(SE(0x25c)) & 2) return bt6390_handoff_failure("cts");
	hakios_say("bt6390: handoff IBS before=%u after=%u sleep=%u wakes=%u\n",
	    before, after, link6390.peer_asleep, link6390.acks);
	if (!bt6390_wake()) return bt6390_handoff_failure("wake");
	if (link6390.have || link6390.packets.count) return bt6390_handoff_failure("pending");
	if (!bt6390_probe_command(0x1001, e, 15) || e[11] != 29 || e[12] ||
	    (e[13] | (unsigned)e[14] << 8) != bt6390_patched)
		return bt6390_handoff_failure("version");
	link6390.last_tx = now_us();
	__atomic_store_n(&bt6390_running, true, __ATOMIC_RELEASE);
	int error = board_bt_start(&bt6390_controller);
	if (error) {
		__atomic_store_n(&bt6390_running, false, __ATOMIC_RELEASE);
		hakios_say("bt6390: H4BC registration failed (%d)\n", error);
		return false;
	}
	/* The carrier may have already faulted. Never overwrite its -1. It
	 * now owns cleanup even if it ran before board_bt_start returned. */
	int starting = 1;
	if (__atomic_compare_exchange_n(&board_bt_state, &starting, 2, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
		hakios_say("bt6390: H4BC registered, CTS/RFR and IBS confirmed, state=2\n");
	}
	return true;
}
