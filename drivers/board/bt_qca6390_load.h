/*
 * QCA6390 (Hastings) ROM download on the K40. Included by bt_qca6390.h.
 * The probe owns QUP6 until rollback or a successful handoff.
 * No vendor files or device addresses are built into the driver.
 */
#define BT6390_PATCH "qca6390-bt/htbtfw20.tlv"
#define BT6390_NVM   "qca6390-bt/htnv20.bin"

/* The rates above the ROM's 115200: the controller's own number for each
 * (Linux hci_qca.c, enum qca_baudrate) and the M/N of GPLL0's 300 MHz that
 * gives sixteen samples a bit. 921600 is what the 16.5 port runs this chip
 * at every day, with sound over it checked there. 3 Mbaud is untried. */
static const struct bt6390_line {
	uint32_t baud;
	uint8_t code;
	uint16_t m, n;
} bt6390_lines_fast[] = { { 921600, 10, 768, 15625 }, { 3000000, 14, 4, 25 } };

static const struct bt6390_line *
bt6390_line_for(uint32_t baud)
{
	for (unsigned i = 0; i < sizeof(bt6390_lines_fast) / sizeof(bt6390_lines_fast[0]); i++) {
		if (bt6390_lines_fast[i].baud == baud) return &bt6390_lines_fast[i];
	}
	return NULL;
}

/* The firmware file in the image may be mapped in place. Patch only this
 * private copy, and only after checking all lengths and both tag locations.
 * A single probe owns QUP6. Never put this much storage on the kernel stack. */
static bool bt6390_fast_trial;
static uint32_t bt6390_manual_rfr;
static uint16_t bt6390_patched;
static uint8_t bt6390_config[8192];

static bool
bt6390_tags(const uint8_t *file, uint32_t size, uint8_t code)
{
	unsigned hci = 0, sleep = 0, address = 0;
	for (unsigned pos = 4; pos < size;) {
		if (size - pos < 12) return false;
		unsigned id = file[pos] | (unsigned)file[pos+1] << 8;
		unsigned n = file[pos+2] | (unsigned)file[pos+3] << 8;
		pos += 12;
		if (n > size - pos || (id == 2 && n != 6)) return false;
		if (id == 2 && bt6390_handoff) {
			if (address) return false;
			address = pos;
		} else if (id == 17) {
			if (n < 3 || hci) return false;
			hci = pos;
		} else if (id == 27) {
			if (!n || sleep) return false;
			sleep = pos;
		}
		pos += n;
	}
	if (!hci || !sleep || (bt6390_handoff && !address)) return false;
	memcpy(bt6390_config, file, size);
	/* Match BoardBluetooth only for a real handoff. Never modify the image or publish this value in a log. */
	if (address) memcpy(bt6390_config + address, bt6390_expected, 6);
	/* As in Linux drivers/bluetooth/btqca.c, tags 17 and 27. Hastings
	 * keeps the UART rate in byte one, beside the IBS enable flag. */
	bt6390_config[hci] |= 0x80;
	bt6390_config[hci+1] = code;
	bt6390_config[sleep] |= 1;
	return true;
}

/* This UART packs just one byte per TX word even with packed RX. Refill
 * only the space reported free. A stalled CTS or clock loss aborts the
 * entire probe, never retry a partially transmitted command. */
static bool
bt6390_write(const uint8_t *bytes, unsigned length)
{
	if (!bt6390_live() || !length || length > BT_QCA_COMMAND_MOST ||
	    !wait_clear(SE(0x40), 1, 500) || (rd(SE(0x800)) & 0xfffffff)) return false;
	unsigned depth = (rd(SE(0xe24)) >> 16) & 63;
	if (!depth) return false;
	wr(SE(0x618), ~0u);
	wr(SE(0x270), length);
	wr(SE(0x600), START);
	uint64_t until = now_us() + 100000;
	unsigned sent = 0;
	while (bt6390_live() && now_us() < until) {
		uint32_t irq = rd(SE(0x610));
		if (irq & M_ERRORS) return false;
		if (irq & M_DONE) return sent == length;
		unsigned used = rd(SE(0x800)) & 0xfffffff;
		if (used > depth) return false;
		for (; used < depth && sent < length; used++) wr(SE(0x700), bytes[sent++]);
		/* With the slow ROM UART a full FIFO takes over a millisecond
		 * to empty. Yield during the long download. Keep the response
		 * edge short for byte-wide RX, especially at 3 Mbaud. */
		if (used == depth && sent < length && !bt6390_fast_trial) {
			sleep_us(250);
		} else {
			spin_us(5);
		}
	}
	return false;
}

/* IBS bytes belong only between H4 frames. Acknowledge a wake before
 * consuming the response. Log no received data, even for a malformed
 * Read_BD_ADDR response. All skipped indications share one deadline. */
static int
bt6390_event(uint8_t *event, uint64_t until)
{
	for (unsigned tries = 0; tries < 16 && now_us() < until; tries++) {
		if (!receive_byte(event, until)) return 0;
		if (event[0] == 0xfd) {
			const uint8_t wake_ack = 0xfc;
			if (!bt6390_write(&wake_ack, 1)) return 0;
			continue;
		}
		if (event[0] == 0xfe || event[0] == 0xfc) continue;
		if (event[0] != 4 || !receive_byte(event+1, until) || !receive_byte(event+2, until)) return 0;
		unsigned n = 3u + event[2];
		for (unsigned i = 3; i < n; i++) {
			if (!receive_byte(event+i, until)) return 0;
		}
		return (int)n;
	}
	return 0;
}

static bool
bt6390_complete(const uint8_t *e, unsigned n, unsigned opcode)
{
	return n >= 7 && e[1] == 0x0e && e[3] && (e[4] | (unsigned)e[5] << 8) == opcode && !e[6];
}

static bool
bt6390_send_file(const uint8_t *file, uint32_t size, uint8_t mode)
{
	uint8_t cmd[BT_QCA_COMMAND_MOST], e[258];
	uint32_t count = bt_qca_segments(size);
	for (uint32_t i = 0; i < count; i++) {
		unsigned bytes = bt_qca_segment(cmd, sizeof(cmd), file, size, i);
		bool ack = bt_qca_answered(mode, size, i);
		bool ok = bt6390_write(cmd, bytes);
		if (ok && ack) {
			int n = bt6390_event(e, now_us() + 2000000);
			/* Hastings echoes the subcommand in Command Complete.
			 * Older vendor events use response type 4. */
			ok = (n == 8 && bt6390_complete(e, n, BT_QCA_OPCODE) && e[7] == BT_QCA_TLV_REQUEST) ||
			    (n == 6 && e[1] == 0xff && !e[3] && e[4] == 4 && !e[5]);
		}
		if (!ok) {
			hakios_say("bt6390: TLV %u stopped at segment %u/%u ack=%u\n", file[0], i+1, count, ack);
			return false;
		}
	}
	hakios_say("bt6390: TLV %u sent %u bytes in %u segments mode=%u\n", file[0], size, count, mode);
	return true;
}

/* Stop the running read between two packets: a cancel, and an
 * abort when the sequencer does not take it, as qcom_geni_serial.c stops a
 * read. On the K40 the cancel was not taken in 5 ms (2026-12-28, status
 * 0x41000), while cleanup's abort always was. The FIFO is left to the
 * caller. Clear only these two commands' own status bits: an error beside
 * them stays for the caller to see. */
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
		if (!wait_clear(SE(0x40), 0x1001, 500)) return false;
		/* its status bit may follow the idle state */
		for (unsigned i = 0; i < 100 && !(rd(SE(0x640)) & S_ABORTED); i++) bt_wait_us(10);
		wr(SE(0x20), 1);
	}
	wr(SE(0x648), rd(SE(0x640)) & (S_CANCELLED | S_ABORTED));
	return true;
}

static bool
bt6390_fast_failed(const char *at)
{
	hakios_say("bt6390: new rate: stopped at \"%s\": s_irq=%#x m_irq=%#x status=%#x rx=%#x rfr=%#x\n", at, rd(SE(0x640)),
	    rd(SE(0x610)), rd(SE(0x40)), rd(SE(0x804)), rd(SE(0x2ac)));
	return false;
}

/* Switch only after the ROM is identified at 115200. Hold RFR not-ready
 * across the change and restart RX with hardware flow control. Recheck the
 * same ROM at the new rate before giving it a single byte of the patch. */
static bool
bt6390_fast(const struct bt6390_line *line)
{
	const uint8_t change[] = { 1, 0x48, 0xfc, 1, line->code };
	const uint8_t version[] = { 1, 0, 0xfc, 1, 0x19 };
	uint8_t e[258];
	if (!bt6390_live()) return bt6390_fast_failed("clocks before");
	bt6390_manual_rfr = rd(SE(0x2ac));
	bt6390_fast_trial = true;
	wr(SE(0x2ac), 0x80000002u);
	/* (of the two bits the K40 gives back the enable alone; the 16.5 port changes the rate without holding the line at all) */
	if (!(rd(SE(0x2ac)) & 0x80000000u)) return bt6390_fast_failed("RFR held");
	if (!bt6390_write(change, sizeof(change))) return bt6390_fast_failed("command");
	sleep_ms(10);
	if (!bt6390_live()) return bt6390_fast_failed("clocks after the command");
	if (!bt6390_stop_read()) return bt6390_fast_failed("read not stopped");
	unsigned words = rd(SE(0x804)) & 0x1ffffff;
	if (words > ((rd(SE(0xe28)) >> 16) & 63)) return bt6390_fast_failed("FIFO count");
	while (words--) (void)rd(SE(0x780));
	rx_left = 0;
	/* SM8250 GPLL0 even at 300 MHz times M/N, 16 samples/bit. */
	const uint32_t rate[] = { saved_rcg[0], 0x2601, line->m, ~((uint32_t)line->n - line->m) & 0xffff, ~(uint32_t)line->n & 0xffff };
	if (!bt6390_rate(rate)) {
		hakios_say("bt6390: RCG cmd=%#x cfg=%#x m=%#x n=%#x d=%#x\n", rd(RCG(0)), rd(RCG(4)), rd(RCG(8)), rd(RCG(12)), rd(RCG(16)));
		return bt6390_fast_failed("clock rate");
	}
	if (!bt6390_live()) return bt6390_fast_failed("clocks at the new rate");
	wr(SE(0x48), 0x11);
	wr(SE(0x4c), 0x11);
	wr(SE(0x25c), 0);     /* CTS unmasked */
	wr(SE(0x648), ~0u);
	wr(SE(0x630), START);
	wr(SE(0x2ac), 0);
	if (rd(SE(0x48)) != 0x11 || rd(SE(0x4c)) != 0x11 || (rd(SE(0x25c)) & 2) || rd(SE(0x2ac))) {
		hakios_say("bt6390: UART registers do not hold the new rate\n");
		return false;
	}
	/* What was sent while the two ends were at different rates is noise (the
	 * 16.5 port has seen an 0x11): dropped, with the errors it left. */
	unsigned noise = 0;
	sleep_ms(5);
	for (unsigned i = 0; i < 16; i++, sleep_us(200)) {
		words = rd(SE(0x804)) & 0x1ffffff;
		if (words > ((rd(SE(0xe28)) >> 16) & 63)) return bt6390_fast_failed("FIFO count at the new rate");
		for (; words; words--, noise++) (void)rd(SE(0x780));
	}
	rx_left = 0;
	wr(SE(0x648), ~0u);
	if (!bt6390_write(version, sizeof(version))) {
		hakios_say("bt6390: nothing sent at the new rate, noise=%u cts=%u\n", noise, rd(GPIO_IO(W->uart_pins[0])) & 1);
		return false;
	}
	uint64_t until = now_us() + 500000;
	int n = bt6390_event(e, until);
	if (bt6390_complete(e, n, 0xfc48)) n = bt6390_event(e, until);
	hakios_say("bt6390: at the new rate: noise=%u, answer of %d bytes, s_irq=%#x\n", noise, n, rd(SE(0x640)));
	return n == 21 && bt6390_complete(e, n, BT_QCA_OPCODE) && e[7] == 0x19 &&
	    little32(e+9) == 0x10 && e[15] == 0 && e[16] == 2 && little32(e+17) == 0x400a0200;
}

static bool
bt6390_probe_command(uint16_t op, uint8_t e[258], unsigned length)
{
	const uint8_t h4[] = { 1, (uint8_t)op, (uint8_t)(op >> 8), 0 };
	return bt6390_write(h4, sizeof(h4)) && bt6390_event(e, now_us() + 2000000) == (int)length &&
	    bt6390_complete(e, length, op);
}

static bool
bt6390_firmware(uint16_t cold_subversion)
{
	uint8_t e[258];
	uint64_t plen = 0, nlen = 0;
	int pd = -1, nd = -1;
	unsigned baud = bt6390_handoff ? 921600 : 115200;
	/* Boot-arg bt_baud=921600 with bt_step=5 runs alioth's Bluetooth UART at that rate, with flow control, from the firmware download on (115200 by default there; 3000000 is untried). */
	PE_parse_boot_argn("bt_baud", &baud, sizeof(baud));
	const struct bt6390_line *line = bt6390_line_for(baud);
	if (baud != 115200 && !line) {
		hakios_say("bt6390: unsupported baud\n");
		return false;
	}
	const uint8_t *patch = hakios_image_file("fw", BT6390_PATCH, &plen, &pd);
	const uint8_t *nvm = hakios_image_file("fw", BT6390_NVM, &nlen, &nd);
	if (!patch || !nvm) {
		if (!patch) hakios_say("bt6390: missing fw/" BT6390_PATCH "\n");
		if (!nvm) hakios_say("bt6390: missing fw/" BT6390_NVM "\n");
		return false;
	}
	if (pd < 0 || nd != pd || plen < 28 || plen > 512 * 1024 || nlen < 4 || nlen > sizeof(bt6390_config) ||
	    (little32(patch) >> 8) != plen - 4 || (little32(nvm) >> 8) != nlen - 4) {
		hakios_say("bt6390: invalid file pair\n");
		return false;
	}
	struct bt_qca_file p = bt_qca_identify(patch, (uint32_t)plen);
	if (p.kind != BT_QCA_PATCH || p.product != 0x10 || p.rom_build != 0x200 ||
	    (patch[14] != 0 && patch[14] != 3) || bt_qca_identify(nvm, (uint32_t)nlen).kind != BT_QCA_NVM ||
	    !bt6390_tags(nvm, (uint32_t)nlen, line ? line->code : 0)) {
		hakios_say("bt6390: incompatible patch or NVM\n");
		return false;
	}
	if (line && !bt6390_fast(line)) {
		hakios_say("bt6390: new rate unconfirmed\n");
		return false;
	}
	hakios_say("bt6390: firmware UART=%u flow=%u\n", baud, line != NULL);
	if (!bt6390_send_file(patch, (uint32_t)plen, p.mode)) return false;
	sleep_ms(10);
	if (!bt6390_send_file(bt6390_config, (uint32_t)nlen, BT_QCA_ANSWERS_ALL)) return false;
	if (bt6390_handoff) {
		/* As in the K40's 16.5 sequence, stop controller diagnostic traffic before reset. */
		const uint8_t logging[] = { 1, 0x17, 0xfc, 2, 0x14, 0 };
		if (!bt6390_write(logging, sizeof(logging)) ||
		    !bt6390_complete(e, bt6390_event(e, now_us() + 2000000), 0xfc17)) {
			hakios_say("bt6390: controller logging not disabled\n");
			return false;
		}
	}
	if (!bt6390_probe_command(0x0c03, e, 7) || !bt6390_probe_command(0x1001, e, 15) ||
	    e[11] != 29 || e[12] != 0 || (e[13] | (unsigned)e[14] << 8) == cold_subversion) {
		hakios_say("bt6390: patched version not confirmed\n");
		return false;
	}
	if (bt6390_handoff) bt6390_patched = e[13] | (uint16_t)e[14] << 8;
	hakios_say("bt6390: reset complete, firmware running at %u\n", baud);
	if (!bt6390_probe_command(0x1009, e, 13)) {
		hakios_say("bt6390: address reply missing or malformed\n");
		return false;
	}
	if (bt6390_handoff && memcmp(e + 7, bt6390_expected, 6) != 0) {
		hakios_say("bt6390: controller identity mismatch\n");
		return false;
	}
	hakios_say("bt6390: address present, 6 bytes\n");
	return true;
}
