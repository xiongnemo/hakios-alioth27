/*
 * First look at the K40's QCA6390 through the QUP6 UART. Included in bt_uart.c.
 * The controller's four votes are looked up together, even though only three
 * rails also appear in the WLAN list. The WLAN enable is never BT_EN.
 */
#include "qcom_vreg.h"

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

static void
bt6390_thread(__unused void *arg, __unused wait_result_t result)
{
	const struct hakios_board *b = hakios_board();
	se = ml_io_map(W->serial_engine, 0x4000);
	gcc = ml_io_map(b->clocks.gcc, 0x60000);
	tlmm = ml_io_map(b->pins.tlmm, TLMM_SIZE);
	db = ml_io_map_wcomb(b->rpmh.cmd_db, b->rpmh.cmd_db_size);
	bool ok = se && gcc && tlmm && db && bt6390_survey();
	hakios_say("bt6390: step 1 %s\n", ok ? "done" : "stopped");
	thread_terminate(current_thread());
}

static void
bt6390_init(void)
{
	const struct hakios_board *b = hakios_board();
	unsigned step = 0;
	thread_t thread;
	/* Boot-arg bt_step=1 inspects alioth's QCA6390 pins, supplies and clocks without writing, reading the UART only if clocked. */
	if (!PE_parse_boot_argn("bt_step", &step, sizeof(step)) || step != 1) {
		return;
	}
	if (!b || !b->name || strcmp(b->name, "alioth") || !b->soc || strcmp(b->soc, "sm8250") ||
	    b->wifi.radio_model != 2 || !b->clocks.gcc || !b->pins.tlmm || !b->rpmh.cmd_db || !b->rpmh.cmd_db_size ||
	    !W->serial_engine || W->supply_count != 4 || W->enable_gpio == b->wifi.enable) {
		hakios_say("bt6390: unexpected wiring\n");
		return;
	}
	if (kernel_thread_start(bt6390_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
