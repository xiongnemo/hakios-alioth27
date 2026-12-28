/*
 * First look at the K40's QCA6390 through the QUP6 UART. Included in bt_uart.c.
 * The controller's four votes are looked up together, even though only three
 * rails also appear in the WLAN list. The WLAN enable is never BT_EN.
 */
#include "qca6390_power.h"

static bool
bt6390_survey(void)
{
	const struct hakios_board *b = hakios_board();
	const struct cmd_db_header *header = (const struct cmd_db_header *)db;
	uint32_t a = rd(gcc + W->clocks[0]), s = rd(gcc + W->clocks[1]), u = rd(gcc + W->clocks[2]);

	hakios_say("bt6390: GCC votes %#x clocks %#x/%#x/%#x RCG %#x cfg %#x\n", rd(VOTE), a, s, u, rd(RCG(0)), rd(RCG(4)));
	for (unsigned i = 0; i < 6; i++) {
		unsigned pin = i < 4 ? W->uart_pins[i] : i == 4 ? W->enable_gpio : W->sw_ctrl;
		hakios_say("bt6390: pin %u cfg %#x io %#x\n", pin, rd(GPIO_CFG(pin)), rd(GPIO_IO(pin)));
	}
	if ((a | s | u) & (1u << 31) || !engine_clocked()) {
		hakios_say("bt6390: clocks halted, UART skipped\n");
	} else {
		hakios_say("bt6390: UART protocol %u status %#x fifo %#x/%#x\n",
		    rd(SE(0x68)) >> 8 & 255, rd(SE(0x40)), rd(SE(0x800)), rd(SE(0x804)));
	}
	if (!hakios_cmd_db_valid(header)) {
		return false;
	}
	unsigned found = 0;
	for (unsigned i = 0; i < W->supply_count; i++) {
		struct hakios_vreg v = { 0 };
		bool ok = hakios_vreg_find(&v, header, b->rpmh.cmd_db_size, W->supplies[i], CMD_DB_VRM);
		hakios_say("bt6390: %s %u mV VRM %s\n", W->supplies[i], W->supply_mv[i], ok ? "present" : "missing");
		found += ok;
	}
	hakios_say("bt6390: read only, %u of %u supplies\n", found, W->supply_count);
	return found == W->supply_count;
}

/* QUP0 (touch) and PCIe0 (WLAN) also update this GCC word. All of them do it
 * under its lock now, and the wrapper's two bus votes are counted
 * (gcc_votes.h). A probe still wants both drivers disabled. The hand-over
 * may run beside them with bt_shared=1. */
static bool bt6390_shared;
static uint32_t bt6390_initial;
static uint32_t bt6390_mask(void)
{
	return (1u << W->votes[0]) | (1u << W->votes[1]) | (1u << W->votes[2]);
}

static bool
bt6390_live(void)
{
	return (rd(VOTE) & bt6390_mask()) == bt6390_mask() &&
	    !(rd(gcc + W->clocks[1]) & 2) && engine_clocked();
}
static unsigned bt6390_step;
static bool bt6390_handoff;        /* stays false for all numbered probes */
static uint8_t bt6390_expected[6]; /* loader address, HCI byte order, cleared before publication */
static bool bt6390_active, bt6390_hwcg, bt6390_configured;
static const uint16_t bt6390_regs[] = {
	0x48, 0x4c, 0x22c, 0x258, 0x25c, 0x260, 0x264, 0x268, 0x26c, 0x270,
	0x280, 0x284, 0x288, 0x28c, 0x294, 0x2a4, 0x2a8, 0x80c, 0x810, 0x814
};
#define BT6390_COUNT (sizeof(bt6390_regs) / sizeof(bt6390_regs[0]))
static uint32_t bt6390_saved[BT6390_COUNT];

static bool
bt6390_clock(void)
{
	bt6390_initial = rd(VOTE);
	if ((bt6390_initial & (1u << W->votes[2])) || (rd(RCG(0)) & 1)) {
		hakios_say("bt6390: UART owned or clock update pending\n");
		return false;
	}
	bt6390_active = true;
	vm_offset_t slave = gcc + W->clocks[1];
	if (rd(slave) & 2) {
		bt6390_hwcg = true;
		wr(slave, rd(slave) & ~2u);
		if (rd(slave) & 2) {
			return false;
		}
	}
	gcc_cc.base = gcc;
	if (!hakios_cc_votes_on(&gcc_votes, &gcc_cc, W->vote_register, bt6390_mask(), "QUP6") ||
	    (rd(VOTE) & bt6390_mask()) != bt6390_mask()) {
		return false;
	}
	for (unsigned i = 0; i < 1000 && !bt6390_live(); i++) {
		bt_wait_us(10);
	}
	if (!bt6390_live()) {
		hakios_say("bt6390: UART still halted\n");
		return false;
	}
	uint32_t protocol = rd(SE(0x68)) >> 8 & 255;
	uint32_t status = rd(SE(0x40)), tx = rd(SE(0x800)), rx = rd(SE(0x804));
	hakios_say("bt6390: clocked protocol %u status %#x TX %#x RX %#x\n", protocol, status, tx, rx);
	return protocol == 2 && !(status & 0x1001) && !(rd(SE(0x64)) & 1) &&
	    !(tx & 0x0fffffff) && !(rx & 0x01ffffff);
}

/* Keep the firmware clock source and pins for the internal loopback. */
static bool
bt6390_loopback(void)
{
	static const uint8_t probe[] = { 0x55, 0xa5, 0x0f, 0xf0, 0x3c };
	uint8_t got[sizeof(probe)];
	if (!bt6390_live() || (rd(SE(0x40)) & 0x1001) ||
	    ((rd(SE(0xe24)) >> 16) & 0x3f) < sizeof(probe) || ((rd(SE(0xe28)) >> 16) & 0x3f) < 8 ||
	    (rd(RCG(0)) & 1)) {
		return false;
	}
	for (unsigned i = 0; i < BT6390_COUNT; i++) {
		bt6390_saved[i] = rd(SE(bt6390_regs[i]));
	}
	bt6390_configured = true;
	wr(SE(0x48), 0x41);
	wr(SE(0x4c), 0x41);
	wr(SE(0x22c), 1);
	wr(SE(0x258), 0);
	wr(SE(0x25c), 2);
	wr(SE(0x280), 0);
	wr(SE(0x260), 0xf);
	wr(SE(0x264), 0);
	wr(SE(0x284), 0x4380e);
	wr(SE(0x288), 0xc3e0e);
	wr(SE(0x268), 8);
	wr(SE(0x28c), 8);
	wr(SE(0x26c), 0);
	wr(SE(0x294), 160);
	wr(SE(0x2a4), 0);
	wr(SE(0x2a8), 0);
	wr(SE(0x80c), 1);
	wr(SE(0x810), 0);
	wr(SE(0x814), 6);
	wr(SE(0x618), ~0u);
	wr(SE(0x648), ~0u);
	wr(SE(0x630), START | 0x80);
	wr(SE(0x270), sizeof(probe));
	wr(SE(0x600), START);
	for (unsigned i = 0; i < sizeof(probe); i++) {
		wr(SE(0x700), probe[i]);
	}
	uint64_t deadline = now_us() + 100000;
	for (unsigned i = 0; i < sizeof(probe); i++) {
		if (!receive_byte(&got[i], deadline)) {
			return false;
		}
	}
	bool ok = !memcmp(got, probe, sizeof(got)) && (rd(SE(0x610)) & (M_DONE | M_ERRORS)) == M_DONE;
	hakios_say("bt6390: loopback %s\n", ok ? "5/5" : "mismatch");
	return ok;
}

/* The H4 Reset and version commands fit in the FIFO in one go. */
static bool bt6390_pins, bt6390_source;

/* GPLL0 even at 300 MHz times 384 / 15625 gives 7.3728 MHz. Do not
 * overwrite a pending update, including on the error path. */
static bool
bt6390_rate(const uint32_t regs[5])
{
	if (!wait_clear(RCG(0), 1, 500)) {
		return false;
	}
	for (unsigned i = 4; i; i--) {
		wr(RCG(i * 4), regs[i]);
	}
	wr(RCG(0), (regs[0] & 2u) | 1u);
	if (!wait_clear(RCG(0), 1, 500)) {
		return false;
	}
	for (unsigned i = 1; i < 5; i++) {
		if ((rd(RCG(i * 4)) ^ regs[i]) & (i == 1 ? 0x371f : 0xffff)) {
			return false;
		}
	}
	return true;
}

static uint32_t bt6390_cfg[4], bt6390_enable;

/* Input and output latch in bits 0 and 1. Never drive the shared sideband. */
static void
bt6390_lines(const char *when)
{
	hakios_say("bt6390: %s enable_io=%#x sw_ctrl_io=%#x\n", when,
	    rd(GPIO_IO(W->enable_gpio)) & 3, rd(GPIO_IO(W->sw_ctrl)) & 3);
}

static int
bt6390_command(uint16_t opcode, bool version, uint8_t event[258])
{
	const uint8_t command[] = { 1, (uint8_t)opcode, (uint8_t)(opcode >> 8), version, 0x19 };
	unsigned n = version ? 5 : 4;
	if (!bt6390_live() || !wait_clear(SE(0x40), 1, 500) || (rd(SE(0x800)) & 0xfffffff)) {
		hakios_say("bt6390: HCI op=%#x not sent (clock or TX busy)\n", opcode);
		return 0;
	}
	wr(SE(0x618), ~0u);
	wr(SE(0x270), n);
	wr(SE(0x600), START);
	for (unsigned i = 0; i < n; i++) {
		wr(SE(0x700), command[i]);
	}
	uint64_t began = now_us();
	int size = receive_event(event, began + 500000, false);
	unsigned elapsed = (unsigned)(now_us() - began);
	if (!bt6390_live()) {
		hakios_say("bt6390: HCI op=%#x clock lost\n", opcode);
		return 0;
	}
	uint32_t irq = rd(SE(0x610));
	hakios_say("bt6390: HCI op=%#x bytes=%d m_irq=%#x buffered=%u rx_us=%u\n", opcode, size, irq, rx_left, elapsed);
	/* Only decode known complete fields. A vendor event has a different layout. */
	if (size >= 7 && event[1] == 0x0e) {
		hakios_say("bt6390: complete echo=%#x status=%#x credit=%u\n",
		    event[4] | (unsigned)event[5] << 8, event[6], event[3]);
	} else if (size >= 3) {
		hakios_say("bt6390: unexpected event code=%#x\n", event[1]);
	}
	if (size < 7 || event[1] != 0x0e || !event[3] || event[4] != command[1] ||
	    event[5] != command[2] || event[6] != 0 || (irq & (M_DONE | M_ERRORS)) != M_DONE) {
		return 0;
	}
	if (opcode == 0x1001 && size == 15) {
		hakios_say("bt6390: manufacturer=%u\n", event[11] | (unsigned)event[12] << 8);
	} else if (version && size == 21) {
		hakios_say("bt6390: EDL reply=%#x\n", event[7]);
	}
	return size;
}

#include "bt_qca6390_load.h"

static bool
bt6390_rom(void)
{
	const struct hakios_board *b = hakios_board();
	uint8_t event[258];
	const unsigned enable = W->enable_gpio;

	/* The sideband (124) and the WLAN enable (20) belong to neither this
	 * experiment nor its cleanup. Do not reset a controller already high. */
	bt6390_enable = rd(GPIO_CFG(enable));
	if ((bt6390_enable & 0x3c) || (rd(GPIO_IO(enable)) & 3) || !b->rpmh.rsc ||
	    !bt6390_live() || (rd(SE(0x804)) & 0x01ffffff) || rx_left) {
		return false;
	}
	for (unsigned i = 0; i < 4; i++) {
		bt6390_cfg[i] = rd(GPIO_CFG(W->uart_pins[i]));
		unsigned fn = (bt6390_cfg[i] >> 2) & 15;
		if (fn != 0 && fn != W->uart_function) {
			return false;
		}
	}
	/* End the loopback before changing the pin mux. */
	wr(SE(0x634), 4);
	if (!wait_clear(SE(0x40), 0x1001, 500)) {
		return false;
	}
	wr(SE(0x22c), 0);
	for (unsigned i = 0; i < 5; i++) {
		saved_rcg[i] = rd(RCG(i * 4));
	}
	const uint32_t rate[] = { saved_rcg[0], 0x2601, 384, ~(15625u - 384) & 0xffff, ~15625u & 0xffff };
	bt6390_source = true;
	if (!bt6390_rate(rate) || !bt6390_live()) {
		return false;
	}
	wr(SE(0x48), 0x41);
	wr(SE(0x4c), 0x41);
	rsc_base = ml_io_map(b->rpmh.rsc, 0x10000);
	hakios_say("bt6390: 115200, four RPMh votes held to reset, sideband untouched\n");
	/* Boot-arg bt_rx_byte=1 takes one byte per receive word on alioth's external UART in probes 4 and 5 (default off there; the handoff of bt=2 always does). */
	int32_t byte_rx = bt6390_handoff;
	PE_parse_boot_argn("bt_rx_byte", &byte_rx, sizeof(byte_rx));
	if (byte_rx == 1) {
		/* The ROM's 7/15/21 byte replies all end in a partial packed
		 * word. Isolate the stale timeout by ending the RX packing
		 * vector after one 8-bit lane (geni_se.h). RX is stopped,
		 * the internal loopback used normal packing, and TX is unchanged. */
		wr(SE(0x284), 0xf);
		wr(SE(0x288), 0);
		if (rd(SE(0x284)) != 0xf || rd(SE(0x288)) != 0) {
			hakios_say("bt6390: RX packing did not latch\n");
			return false;
		}
		bt6390_byte_rx = true;
		hakios_say("bt6390: ROM RX one byte per word\n");
	}
	if (!qca6390_power((const struct cmd_db_header *)db, rsc_base, true, bt6390_step) ||
	    (rd(GPIO_IO(enable)) & 3) || rd(GPIO_CFG(enable)) != bt6390_enable) {
		return false;
	}
	bt6390_pins = true;
	gpio_output(enable, false, PULL_DOWN, 2);
	if ((rd(GPIO_CFG(enable)) & 0x3ff) != (PULL_DOWN | CFG_OUTPUT) || (rd(GPIO_IO(enable)) & 2)) {
		return false;
	}
	sleep_ms(56);
	bt6390_lines("reset-low");
	gpio_set(enable, true);
	sleep_ms(56);
	bt6390_lines("reset-high");
	if (!(rd(GPIO_IO(enable)) & 2) || !bt6390_live()) {
		return false;
	}
	for (unsigned i = 0; i < 4; i++) {
		unsigned pull = i == 1 ? PULL_DOWN : i == 2 ? PULL_UP : PULL_NONE;
		gpio_configure(W->uart_pins[i], W->uart_function, pull, 2, false);
		if ((rd(GPIO_CFG(W->uart_pins[i])) & 0x3ff) != (CFG_FUNCTION(W->uart_function) | pull)) {
			return false;
		}
	}
	wr(SE(0x648), ~0u);
	wr(SE(0x630), START | 0x80);
	bool local = bt6390_command(0x0c03, false, event) == 7 &&
	    bt6390_command(0x1001, false, event) == 15 && event[11] == 29 && !event[12];
	uint16_t subversion = local ? (uint16_t)(event[13] | (unsigned)event[14] << 8) : 0;
	if (!local || bt6390_command(0xfc00, true, event) != 21 || event[7] != 0x19 ||
	    rx_left || (rd(SE(0x804)) & 0x1ffffff)) {
		bt6390_lines("command-end");
		if (bt6390_live()) {
			uart_state("ROM stopped");
		}
		hakios_say("bt6390: no complete ROM version\n");
		return false;
	}
	uint32_t product = little32(event + 9), rom = event[15] | (uint32_t)event[16] << 8, soc = little32(event + 17);
	hakios_say("bt6390: product %#x ROM %#x SoC %#x\n", product, rom, soc);
	if (product != 0x10 || rom != 0x200 || soc != 0x400a0200) return false;
	return bt6390_step == 4 || bt6390_firmware(subversion);
}

/* Also called at loader return with interrupts off. Never use the UART if
 * clocks have gone away. Never touch a vote the wrapper already held. */
static bool
bt6390_cleanup(void)
{
	bool ok = true;
	if (bt6390_pins) {
		gpio_set(W->enable_gpio, false);
		ok &= !(rd(GPIO_IO(W->enable_gpio)) & 2);
	}
	if (bt6390_configured) {
		if (bt6390_live()) {
			wr(SE(0x604), 4);
			wr(SE(0x634), 4);
			if (!wait_clear(SE(0x40), 0x1001, 300)) {
				wr(SE(0x604), 2);
				wr(SE(0x634), 2);
			}
			if (wait_clear(SE(0x40), 0x1001, 300)) {
				uint32_t words = rd(SE(0x804)) & 0x1ffffff;
				if (words > ((rd(SE(0xe28)) >> 16) & 0x3f)) {
					ok = false;
				} else {
					while (words--) {
						(void)rd(SE(0x780));
					}
				}
				rx_left = 0;
				ok &= !(rd(SE(0x804)) & 0x1ffffff) && !(rd(SE(0x800)) & 0xfffffff);
				for (unsigned i = 0; i < BT6390_COUNT; i++) {
					wr(SE(bt6390_regs[i]), bt6390_saved[i]);
				}
				if (bt6390_fast_trial) {
					wr(SE(0x2ac), bt6390_manual_rfr);
					ok &= rd(SE(0x2ac)) == bt6390_manual_rfr;
				}
				wr(SE(0x618), ~0u);
				wr(SE(0x648), ~0u);
			} else {
				ok = false;
			}
		} else {
			ok = false;
		}
		bt6390_fast_trial = false;
		bt6390_byte_rx = false;
		bt6390_configured = false;
	}
	if (bt6390_pins) {
		for (unsigned i = 0; i < 4; i++) {
			wr(GPIO_CFG(W->uart_pins[i]), bt6390_cfg[i]);
			ok &= rd(GPIO_CFG(W->uart_pins[i])) == bt6390_cfg[i];
		}
		wr(GPIO_CFG(W->enable_gpio), bt6390_enable);
		ok &= rd(GPIO_CFG(W->enable_gpio)) == bt6390_enable &&
		    !(rd(GPIO_IO(W->enable_gpio)) & 2);
		bt6390_pins = false;
	}
	if (bt6390_source) {
		if (!bt6390_rate(saved_rcg)) {
			hakios_say("bt6390: UART source restore unconfirmed\n");
			ok = false;
		}
		bt6390_source = false;
	}
	ok &= hakios_cc_undo(&gcc_votes) == 0;
	if (bt6390_hwcg) {
		vm_offset_t slave = gcc + W->clocks[1];
		wr(slave, rd(slave) | 2);
		ok &= !!(rd(slave) & 2);
		bt6390_hwcg = false;
	}
	/* The wrapper's two may have another holder by now. The UART's own has none. */
	const uint32_t mine = bt6390_shared ? 1u << W->votes[2] : bt6390_mask();
	ok &= (rd(VOTE) & mine) == (bt6390_initial & mine);
	bt6390_active = false;
	return ok;
}

#include "bt_qca6390_host.h"

static void
bt6390_thread(__unused void *arg, __unused wait_result_t result)
{
	const struct hakios_board *b = hakios_board();
	se = ml_io_map(W->serial_engine, 0x4000);
	gcc = ml_io_map(b->clocks.gcc, 0x60000);
	tlmm = ml_io_map(b->pins.tlmm, TLMM_SIZE);
	db = ml_io_map_wcomb(b->rpmh.cmd_db, b->rpmh.cmd_db_size);
	bool ok = se && gcc && tlmm && db && bt6390_survey();
	if (ok && bt6390_step >= 2) {
		ok = bt6390_clock();
	}
	if (ok && bt6390_step >= 3) {
		ok = bt6390_loopback();
	}
	if (ok && bt6390_step >= 4) {
		ok = bt6390_rom();
	}
	if (bt6390_handoff) {
		memset(bt6390_expected, 0, sizeof(bt6390_expected));
		memset(bt6390_config, 0, sizeof(bt6390_config));
		if (ok && bt6390_publish()) {
			thread_terminate(current_thread());
			return;
		}
		__atomic_store_n(&board_bt_state, -1, __ATOMIC_RELEASE);
	}
	if (bt6390_active) {
		bool clean = bt6390_cleanup();
		hakios_say("bt6390: restore %s\n", clean ? "done" : "failed");
		ok &= clean;
	}
	if (bt6390_handoff) {
		hakios_say("bt6390: H4BC unavailable, state=-1\n");
	} else {
		hakios_say("bt6390: step %u %s\n", bt6390_step, ok ? "done" : "stopped");
	}
	thread_terminate(current_thread());
}

static bool
bt6390_start(unsigned step, bool handoff)
{
	const struct hakios_board *b = hakios_board();
	thread_t thread;
	if (!b || !b->name || strcmp(b->name, "alioth") || !b->soc || strcmp(b->soc, "sm8250") ||
	    b->wifi.radio_model != 2 || !b->clocks.gcc || !b->pins.tlmm || !b->rpmh.cmd_db || !b->rpmh.cmd_db_size ||
	    !W->serial_engine || W->supply_count != 4 || W->enable_gpio == b->wifi.enable) {
		hakios_say("bt6390: unexpected wiring\n");
		return false;
	}
	/* Boot-arg bt_shared=0 with bt=2 wants touchscreen=0 wifi=0 for alioth's hand-over (by default it runs beside them). */
	int32_t shared = 1;
	PE_parse_boot_argn("bt_shared", &shared, sizeof(shared));
	bt6390_shared = handoff && shared == 1;
	if (step >= 2 && !bt6390_shared) {
		int32_t touch = -1, wlan = -1, probe = 0;
		PE_parse_boot_argn("touchscreen", &touch, sizeof(touch));
		PE_parse_boot_argn("wifi", &wlan, sizeof(wlan));
		PE_parse_boot_argn("wifi_step", &probe, sizeof(probe));
		if (touch || wlan || probe) {
			hakios_say("bt6390: step %u stopped: need touchscreen=0 wifi=0 without wifi_step\n", step);
			return false;
		}
	}
	bt6390_step = step;
	bt6390_handoff = handoff;
	if (kernel_thread_start(bt6390_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
		return true;
	}
	return false;
}

static void
bt6390_init(void)
{
	unsigned step = 0;
	/* Boot-arg bt_step=1 inspects alioth's QCA6390 pins, supplies and clocks without writes, 2 temporarily votes for QUP6, 3 adds internal UART loopback, 4 checks the ROM, 5 loads the private patch and NVM in RAM and checks HCI, then powers down (votes held to reset). For 2 to 5 set touchscreen=0 and wifi=0 without wifi_step. */
	if (!PE_parse_boot_argn("bt_step", &step, sizeof(step)) || step == 0 || step > 5) {
		return;
	}
	if (!bt6390_handoff && !bt6390_step) (void)bt6390_start(step, false);
}

/* A persistent transport is a separate experiment. Reuse the firmware
 * trial's guards and complete handshake, never its temporary ownership. */
static void
bt6390_host_init(void)
{
	int idle = 0, byte = 1, baud = 921600, fw = 1, wifi_step;
	if (bt6390_step || !__atomic_compare_exchange_n(&board_bt_state, &idle, 1, false,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
	PE_parse_boot_argn("bt_rx_byte", &byte, sizeof(byte));
	/* Boot-arg bt_baud=115200 with bt=2 leaves alioth's UART at the ROM's speed for the handoff (default 921600). */
	PE_parse_boot_argn("bt_baud", &baud, sizeof(baud));
	/* Boot-arg bt_fw=0 is rejected on alioth because H4BC requires the RAM patch. */
	PE_parse_boot_argn("bt_fw", &fw, sizeof(fw));
	if (byte != 1 || (baud != 115200 && baud != 921600) || fw != 1 || PE_parse_boot_argn("wifi_step", &wifi_step, sizeof(wifi_step))) {
		hakios_say("bt6390: H4BC needs byte RX, 115200 or 921600 baud and firmware, without a Wi-Fi probe\n");
	} else if (strcmp(bt6390_loader_identity(bt6390_expected), "ok")) {
		hakios_say("bt6390: H4BC loader identity rejected\n");
	} else if (bt6390_start(5, true)) {
		return;
	}
	memset(bt6390_expected, 0, sizeof(bt6390_expected));
	__atomic_store_n(&board_bt_state, -1, __ATOMIC_RELEASE);
	hakios_say("bt6390: H4BC unavailable, state=-1\n");
}
