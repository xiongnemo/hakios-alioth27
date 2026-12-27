/*
 * The NFC chip's driver itself (drivers/board/nfc.c), run as a host program against the model of the SoC's pins with a
 * chip on them that speaks NCI over I2C as an NXP SN100 does (Android's nq-nci driver and the NCI 2.0 specification): it
 * answers only while its enable pin is driven high, says with its interrupt pin that it has a packet, and gives a packet
 * in as many reads as it is asked in. This driver switches a radio on; what is tested here is that it does so only when
 * asked, that the pin that would open the chip's firmware is never raised, that the chip is off when the run ends, and
 * that nothing of a card is written into the log.
 *
 *   nfc_driver_test SCENARIO      one scenario a process: the driver keeps its state in statics
 */
#include <unistd.h>

#include "fakekernel.h"
#include "tlmm_model.h"

extern char log_text[];

uint32_t hakios_test_rd(vm_offset_t address);
void hakios_test_wr(vm_offset_t address, uint32_t value);

#define KERNEL 1
#define HAKIOS_MMIO_TEST 1
#include "board/board.c"
#include "board/nfc.c"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)
#define WAIT_FOR(cond, ms) do { for (int waited = 0; !(cond) && waited < (ms); waited += 5) usleep(5000); } while (0)

/* ---- the pins: a phone's pin controller may be in blocks, the model's is one ---------------------------------- */

/* the model has a pin's registers at base + 0x1000 n; the driver's are where the board's tiles put them */
static vm_offset_t
pin_address(vm_offset_t address)
{
	for (unsigned pin = 0; pin < PINS; pin++) {
		vm_offset_t at = tlmm + tlmm_pin_offset(pin);

		if (address == at || address == at + 4) {
			return model.base + 0x1000 * pin + (address - at);
		}
	}
	return 0;
}

uint32_t hakios_test_rd(vm_offset_t address) { return tlmm_model_rd(pin_address(address)); }
void hakios_test_wr(vm_offset_t address, uint32_t value) { tlmm_model_wr(pin_address(address), value); }
vm_offset_t ml_io_map(vm_offset_t phys, vm_size_t size __unused) { return phys; }

/* ---- the chip ------------------------------------------------------------------------------------------------- */

#define AS_FOUND        (1u << 2 | 3u)          /* the bus's pins: the serial engine's function, pulled up */

static struct {
	bool absent;                    /* nobody at the address */
	bool held;                      /* somebody else holds the data line low */
	bool on;
	unsigned switched_on, firm_raised, driven_high;
	/* the bus */
	bool active, addressed, reading, sda_low, was_sda, was_scl, master_ack;
	unsigned bit;                   /* clocks of the nine a byte takes */
	uint8_t shift, out;
	uint8_t in[300];
	unsigned in_n;
	/* what it has for the host */
	uint8_t queue[16][300];
	unsigned length[16], head, tail, at;
	/* the field and the card in it */
	bool polling, card, card_active;
	unsigned fields;                /* times the field went on */
	unsigned commands_to_card;
	uint8_t last_command[300];
	unsigned last_length;
	bool mapped;
	unsigned bad;                   /* a command this chip should never see */
} chip;

/* the number of the card in the field: what the log must not have */
static const uint8_t card_id[4] = { 0xd3, 0xc1, 0xb7, 0xe5 };

static void
say_to_host(const uint8_t *packet, unsigned length)
{
	memcpy(chip.queue[chip.tail % 16], packet, length);
	chip.length[chip.tail++ % 16] = length;
}
#define SAY(...) do { const uint8_t p_[] = { __VA_ARGS__ }; say_to_host(p_, sizeof(p_)); } while (0)

static void
card_found(void)
{
	/* RF_INTF_ACTIVATED_NTF: ISO-DEP over the ISO-DEP interface, NFC-A, 255 bytes a packet, one credit; SENS_RES, the
	 * card's number, SEL_RES 0x20; the ATS */
	SAY(0x61, 0x05, 0x19, 0x01, 0x02, 0x04, 0x00, 0xff, 0x01, 0x09, 0x04, 0x00, 0x04, card_id[0], card_id[1], card_id[2],
	    card_id[3], 0x01, 0x20, 0x00, 0x00, 0x00, 0x05, 0x04, 0x78, 0x77, 0x71, 0x02);
	chip.card_active = true;
	chip.polling = false;
}

/* a packet from the host, whole */
static void
chip_command(const uint8_t *p, unsigned n)
{
	if (n < 3 || n != 3u + p[2]) {
		chip.bad++;
		return;
	}
	if (p[0] == 0x20 && p[1] == 0x00) {
		SAY(0x40, 0x00, 0x01, 0x00);
		SAY(0x60, 0x00, 0x09, 0x02, 0x00, 0x20, 0x04, 0x04, 0xa4, 0x01, 0x10, 0x36);
	} else if (p[0] == 0x20 && p[1] == 0x01) {
		SAY(0x40, 0x01, 0x14, 0x00, 0x1a, 0x7e, 0x06, 0x00, 0x04, 0xff, 0x01, 0xff, 0x00, 0x08, 0x00, 0x00, 0x03, 0x01, 0x00,
		    0x02, 0x00, 0x03, 0x00);
	} else if (p[0] == 0x21 && p[1] == 0x00) {
		chip.mapped = true;
		SAY(0x41, 0x00, 0x01, 0x00);
	} else if (p[0] == 0x21 && p[1] == 0x03) {
		SAY(0x41, 0x03, 0x01, 0x00);
		chip.polling = true;
		chip.fields++;
		if (chip.card) {
			card_found();
		}
	} else if (p[0] == 0x21 && p[1] == 0x06) {
		SAY(0x41, 0x06, 0x01, 0x00);
		SAY(0x61, 0x06, 0x02, p[3], 0x00);
		chip.polling = chip.card_active = false;
	} else if (p[0] == 0x00 && chip.card_active) {
		uint8_t answer[] = { 0x00, 0x00, 0x04, 0xca, 0xfe, 0x90, 0x00 };

		chip.commands_to_card++;
		memcpy(chip.last_command, p + 3, p[2]);
		chip.last_length = p[2];
		SAY(0x60, 0x06, 0x03, 0x01, 0x00, 0x01);        /* the credit back */
		say_to_host(answer, sizeof(answer));
	} else {
		chip.bad++;
	}
}

static bool
soc_low(unsigned pin)
{
	return (model.cfg[pin] & 1u << 9) && !(model.io[pin] & 2);
}

static bool
soc_high(unsigned pin)
{
	return (model.cfg[pin] & 1u << 9) && (model.io[pin] & 2);
}

static void
lines(void)
{
	model.input[WIRES.sda] = !(soc_low(WIRES.sda) || chip.sda_low || chip.held);
	model.input[WIRES.scl] = !soc_low(WIRES.scl);
	model.input[WIRES.interrupt] = chip.on && chip.head != chip.tail;
	model.input[WIRES.enable] = soc_high(WIRES.enable);
}

static uint8_t
next_byte(void)
{
	uint8_t byte;

	if (chip.head == chip.tail) {
		return 0xff;
	}
	byte = chip.queue[chip.head % 16][chip.at++];
	if (chip.at == chip.length[chip.head % 16]) {
		chip.head++;
		chip.at = 0;
	}
	return byte;
}

static void
pins_changed(void)
{
	bool sda, scl, on = soc_high(WIRES.enable);

	chip.driven_high += soc_high(WIRES.sda) || soc_high(WIRES.scl);
	chip.firm_raised += soc_high(WIRES.download);
	if (on != chip.on) {
		chip.on = on;
		chip.switched_on += on;
		chip.head = chip.tail = chip.at = 0;
		chip.active = chip.sda_low = chip.polling = chip.card_active = false;
	}
	lines();
	sda = model.input[WIRES.sda], scl = model.input[WIRES.scl];
	if (chip.on && !chip.absent) {
		if (scl && chip.was_scl && !sda && chip.was_sda) {              /* START */
			chip.active = true, chip.addressed = false, chip.reading = false;
			chip.bit = 0, chip.shift = 0, chip.in_n = 0;
		} else if (scl && chip.was_scl && sda && !chip.was_sda) {       /* STOP */
			if (chip.active && chip.addressed && !chip.reading && chip.in_n != 0) {
				chip_command(chip.in, chip.in_n);
			}
			chip.active = false;
		} else if (chip.active && scl && !chip.was_scl) {               /* a bit is read */
			if (chip.bit < 8 && !(chip.addressed && chip.reading)) {
				chip.shift = (uint8_t)(chip.shift << 1 | sda);
			} else if (chip.bit == 8 && chip.addressed && chip.reading) {
				chip.master_ack = !sda;
			}
			chip.bit++;
		} else if (chip.active && !scl && chip.was_scl) {               /* the lines may change */
			if (chip.bit == 8) {
				if (chip.addressed && chip.reading) {
					chip.sda_low = false;                   /* the host acknowledges */
				} else if (!chip.addressed && (chip.shift >> 1) != WIRES.address) {
					chip.active = false;
				} else {
					chip.sda_low = true;
				}
			} else if (chip.bit == 9) {
				chip.sda_low = false;
				chip.bit = 0;
				if (!chip.addressed) {
					chip.addressed = true;
					chip.reading = chip.shift & 1;
					chip.master_ack = true;
				} else if (!chip.reading && chip.in_n < sizeof(chip.in)) {
					chip.in[chip.in_n++] = chip.shift;
				}
				chip.shift = 0;
				if (chip.reading) {
					if (chip.master_ack) {
						chip.out = next_byte();
						chip.sda_low = !(chip.out & 0x80);
					} else {
						chip.active = false;
					}
				}
			} else if (chip.bit != 0 && chip.addressed && chip.reading) {
				chip.sda_low = !(chip.out >> (7 - chip.bit) & 1);
			}
		}
	}
	lines();
	chip.was_sda = model.input[WIRES.sda], chip.was_scl = model.input[WIRES.scl];
}

static void
phone(const char *name)
{
	board = name;
	fake_delay_divisor = 5;
	tlmm_model_at(0x10000000);
	if (hakios_board() == NULL || !hakios_board_has(HAKIOS_HAS_NFC_SN100)) {
		return;
	}
	model.after_write = pins_changed;
	model.cfg[WIRES.sda] = model.cfg[WIRES.scl] = AS_FOUND;
	/* as the K40's boot loader leaves them: the chip on, an output driven high */
	model.cfg[WIRES.enable] = 1u << 9;
	model.io[WIRES.enable] = 2;
	chip.on = true;
	lines();
	chip.was_sda = chip.was_scl = true;
}

/* wait until the driver's thread is through */
static void
start(const char *arguments)
{
	boot_args = arguments;
	hakios_nfc_init();
	WAIT_FOR(logged("nfc: done:"), 20000);
	CHECK(logged("nfc: done:"), "its thread ends: %s", log_text);
}

static bool
off(void)
{
	return soc_low(WIRES.enable) && soc_low(WIRES.download);
}

/* ---- scenarios ------------------------------------------------------------------------------------------------ */

static void
off_by_default(void)
{
	phone("alioth");
	boot_args = "";
	hakios_nfc_init();
	usleep(50000);
	CHECK(model.writes == 0 && model.reads == 0 && model.elsewhere == 0, "nothing touched: %u writes", model.writes);
	hakios_nfc_quiesce();
	CHECK(model.writes == 0, "nor at the run's end");
}

static void
asked_who_it_is(void)
{
	phone("alioth");
	start("nfc=1");
	CHECK(logged("NCI 2.0, manufacturer 0x4 (NXP)") && logged("chip type 0xa4 (SN100 B), ROM 0x1, firmware 10.36"), "%s", log_text);
	CHECK(logged("nfc: CORE_INIT OK") && logged("4 logical connections"), "%s", log_text);
	CHECK(logged("nfc: done: the chip answers, and is off again"), "%s", log_text);
	CHECK(chip.switched_on == 1 && off(), "on once, and off at the end");
	CHECK(chip.firm_raised == 0 && chip.driven_high == 0 && chip.fields == 0 && chip.bad == 0, "download %u, bus %u, field %u, bad %u",
	    chip.firm_raised, chip.driven_high, chip.fields, chip.bad);
	CHECK(model.cfg[WIRES.sda] == AS_FOUND && model.cfg[WIRES.scl] == AS_FOUND, "the bus as it was found");
	CHECK(model.elsewhere == 0 && model.drove_wrong == 0, "no other pin");
	CHECK(reader_open(0, 0, 0, NULL) == ENODEV, "no reader");
}

static void
nobody_there(void)
{
	phone("alioth");
	chip.absent = true;
	start("nfc=2");
	CHECK(logged("no answer on I2C at 0x28"), "%s", log_text);
	CHECK(chip.switched_on == 3 && off() && !rd_state.ready, "tried three times, then off: %u", chip.switched_on);
}

/* the pin that opens the firmware reads high whatever is driven: the chip is not switched on */
static void
download_pin_stuck_high(void)
{
	phone("alioth");
	model.input[WIRES.download] = true;
	start("nfc=2");
	CHECK(logged("the chip is NOT switched on"), "%s", log_text);
	CHECK(chip.switched_on == 0 && !rd_state.ready, "never on again");
}

static void
bus_held(void)
{
	phone("alioth");
	chip.held = true;
	lines();
	start("nfc=1");
	CHECK(logged("the I2C bus is not at rest: not touched"), "%s", log_text);
	CHECK(chip.driven_high == 0 && off(), "off");
}

/* the reader: no card, then a card, a command to it, and let go */
static void
reads_a_card(void)
{
	struct hakios_nfc_wait w = { .timeout_ms = 300 };
	struct hakios_nfc_xfer x = { .command_length = 5, .command = { 0x00, 0xa4, 0x5a, 0x6b, 0x7c } };
	struct hakios_nfc_info info;
	int error;

	phone("alioth");
	start("nfc=2");
	CHECK(logged("nfc: done: the reader is up") && rd_state.ready && chip.mapped, "%s", log_text);
	CHECK(chip.on && chip.fields == 0, "the chip on, no field yet");
	CHECK(reader_open(0, 0, 0, NULL) == 0 && reader_open(0, 0, 0, NULL) == EBUSY, "one opener at a time");
	error = reader_ioctl(0, HAKIOS_NFC_WAIT, (caddr_t)&w, 0, NULL);
	CHECK(error == ETIMEDOUT && chip.fields == 1 && !chip.polling, "no card: %d, the field off again", error);
	CHECK(reader_ioctl(0, HAKIOS_NFC_XFER, (caddr_t)&x, 0, NULL) == ENXIO, "nothing to talk to");
	chip.card = true;
	error = reader_ioctl(0, HAKIOS_NFC_WAIT, (caddr_t)&w, 0, NULL);
	CHECK(error == 0 && w.card.tech == HAKIOS_NFC_ISO_DEP_A && w.card.id_length == 4 && memcmp(w.card.id, card_id, 4) == 0 &&
	    w.card.sel_res == 0x20 && w.card.sens_res == 0x0004 && w.card.params_length == 4 && w.card.params[0] == 0x78, "a card: %d, kind %u, %u bytes", error, w.card.tech, w.card.id_length);
	error = reader_ioctl(0, HAKIOS_NFC_XFER, (caddr_t)&x, 0, NULL);
	CHECK(error == 0 && x.answer_length == 4 && x.answer[0] == 0xca && x.answer[3] == 0x00, "its answer: %d, %u bytes", error, x.answer_length);
	CHECK(chip.commands_to_card == 1 && chip.last_length == 5 && chip.last_command[4] == 0x7c, "the command as given");
	error = reader_ioctl(0, HAKIOS_NFC_XFER, (caddr_t)&x, 0, NULL);
	CHECK(error == 0 && chip.commands_to_card == 2, "and another, with the credit given back: %d", error);
	x.command_length = HAKIOS_NFC_MAX;
	CHECK(reader_ioctl(0, HAKIOS_NFC_XFER, (caddr_t)&x, 0, NULL) == EINVAL, "one that is too long is refused");
	CHECK(reader_ioctl(0, HAKIOS_NFC_INFO, (caddr_t)&info, 0, NULL) == 0 && info.ready == 1 && info.chip_type == 0xa4 &&
	    info.cards_activated == 1, "what the chip said");
	CHECK(reader_ioctl(0, _IO('N', 99), (caddr_t)&info, 0, NULL) == ENOTTY, "nothing else");
	CHECK(reader_close(0, 0, 0, NULL) == 0 && !chip.card_active && !chip.polling, "let go: the field off");
	/* the card's number, what was said to it and what it said are nobody's but the program's */
	CHECK(!logged("d3 c1 b7 e5") && !logged("d3c1b7e5") && !logged("5a 6b 7c") && !logged("ca fe"), "not in the log: %s", log_text);
	CHECK(chip.bad == 0 && chip.firm_raised == 0 && chip.driven_high == 0, "%u, %u, %u", chip.bad, chip.firm_raised, chip.driven_high);
	hakios_nfc_quiesce();
	CHECK(off() && logged("at the run's end: the chip switched off"), "off at the end");
}

/* several cards at once: the notification with their numbers is not logged either */
static void
several_cards(void)
{
	const uint8_t one[] = { 0x61, 0x03, 0x0d, 0x01, 0x04, 0x00, 0x09, 0x04, 0x00, 0x04, card_id[0], card_id[1], card_id[2], card_id[3], 0x01, 0x02 };

	phone("alioth");
	start("nfc=2");
	handle_ntf(one, sizeof(one));
	CHECK(logged("one of several cards in the field (16 bytes, not logged)") && !logged("d3 c1 b7 e5"), "%s", log_text);
	CHECK(rd_state.select_id == 1 && rd_state.select_protocol == 4, "and one is picked");
}

static void
not_listed(void)
{
	phone("qemu-virt");
	boot_args = "nfc=2";
	hakios_nfc_init();
	usleep(50000);
	CHECK(logged("nfc: disabled: this board's board.dts lists no \"nfc-sn100\""), "said: %s", log_text);
	CHECK(model.writes == 0 && model.elsewhere == 0, "nothing touched");
	hakios_nfc_quiesce();
	CHECK(model.writes == 0, "nor at the run's end");
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "off_by_default", off_by_default }, { "asked_who_it_is", asked_who_it_is }, { "nobody_there", nobody_there },
		{ "download_pin_stuck_high", download_pin_stuck_high }, { "bus_held", bus_held }, { "reads_a_card", reads_a_card },
		{ "several_cards", several_cards }, { "not_listed", not_listed },
	};

	if (argc < 2) {
		for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
			printf("%s\n", scenarios[i].name);
		}
		return 0;
	}
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (strcmp(argv[1], scenarios[i].name) == 0) {
			if (freopen("/dev/null", "w", stdout) == NULL) {
				return 2;
			}
			scenarios[i].run();
			fprintf(stderr, "%-24s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}