/*
 * The loader's USB commands while a kernel runs on another core (usb_poll_command() and usb_wait() of
 * arch/arm64/boot/src/usb.c), compiled as they are into a host program with a controller that can be made to forget: a cable
 * that moved, a receive the controller dropped, an answer the host never took. What must hold: a command is taken again
 * afterwards, and the core that watches the kernel is never held for long.
 *
 *   loader_usb_test SCENARIO
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"

#define CHECK(x) do { if (!(x)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

#include "efi.h"

static uint64_t now_us = 5000000;
#define READ_SYSREG(r) fake_##r
#define fake_CNTFRQ_EL0 19200000ull
#define fake_CNTVCT_EL0 (now_us * 192 / 10)
static void print(const char *format, ...) { (void)format; }
static unsigned pets;
static void wdt_pet(void) { pets++; }
struct kernel_live { uint64_t heartbeat; };
static struct kernel_live kernel;
static const struct kernel_live *running_live = &kernel;
static void usb_poll_command(void);
#define WATCH_USB_WAIT 1
#define WATCH_USB_WDT 2
#define WATCH_USB_RX 3
#define WATCH_USB_EVENT 4
#define WATCH_USB_COMMAND 5
static void watch_stage(unsigned stage, uint32_t what) { (void)stage; (void)what; }
static struct { efi_status (*locate_protocol)(const void *, void *, void **); efi_status (*create_event_ex)(uint32_t, uint64_t, void *, void *, const void *, void **); efi_status (*signal_event)(void *); efi_status (*close_event)(void *); } *BS;

#include "src/usb.c"

/* the controller: one transfer an endpoint, a list of what it has to say */
static bool out_queued, in_queued, link_up = true, host_takes = true;
static bool holds_old;                  /* the controller holds a transfer of before for under way: no new one until it is taken back */
static bool dead;                       /* ... or takes nothing at all until it is started again */
static unsigned sends, aborts, answers, starts;
static uint8_t *out_buffer;
static struct { uint32_t event; usb_device_event_data data; } said[8];
static unsigned said_n;
static uint8_t receive[1024 * 1024], transmit[1024 * 1024];

static void
tell(uint32_t event, uint32_t state, uint32_t status, uint8_t endpoint, uint64_t bytes)
{
	CHECK(said_n < 8);
	memset(&said[said_n], 0, sizeof(said[0]));
	said[said_n].event = event;
	if (event == UsbDeviceEventDeviceStateChange) {
		said[said_n].data.device_state = state;
	} else {
		said[said_n].data.transfer.status = status;
		said[said_n].data.transfer.endpoint_index = endpoint;
		said[said_n].data.transfer.bytes_completed = bytes;
	}
	said_n++;
}

static efi_status
fake_send(uint8_t endpoint, uint64_t size, void *buffer)
{
	bool *queued = endpoint == USB_EP_OUT ? &out_queued : &in_queued;

	now_us += 5;
	sends++;
	if (!link_up || *queued || holds_old || dead) {
		return EFI_ERROR_BIT | 6;       /* not ready */
	}
	*queued = true;
	if (endpoint == USB_EP_OUT) {
		out_buffer = buffer;
	} else if (host_takes) {
		in_queued = false;
		answers++;
		tell(UsbDeviceEventTransferNotification, 0, UsbDeviceTransferStatusCompleteOK, endpoint, size);
	}
	return 0;
}

static efi_status
fake_event(uint32_t *event, uint64_t *size, usb_device_event_data *data)
{
	now_us += 50;
	if (said_n == 0) {
		return 0;
	}
	*event = said[0].event;
	*data = said[0].data;
	memmove(&said[0], &said[1], --said_n * sizeof(said[0]));
	return 0;
}

static efi_status
fake_abort(uint8_t endpoint)
{
	bool *queued = endpoint == USB_EP_OUT ? &out_queued : &in_queued;

	aborts++;
	if (endpoint == USB_EP_OUT) {
		holds_old = false;
	}
	if (*queued) {
		*queued = false;
		tell(UsbDeviceEventTransferNotification, 0, UsbDeviceTransferStatusCompleteOK + 1, endpoint, 0);
	}
	return 0;
}

static efi_status fake_stop(void) { out_queued = in_queued = false; said_n = 0; return 0; }
static efi_status
fake_start(usb_device_descriptor_set *set)
{
	CHECK(set == &usb_set);
	starts++;
	dead = holds_old = false;
	if (link_up) {
		tell(UsbDeviceEventDeviceStateChange, UsbDeviceStateConnected, 0, 0, 0);
	}
	return 0;
}

static usb_device_protocol controller = { .send = fake_send, .handle_event = fake_event, .abort_xfer = fake_abort,
	.stop = fake_stop, .start_ex = fake_start };

static unsigned commands;
static char last[128];

static void
fb_command(char *cmd)
{
	commands++;
	snprintf(last, sizeof(last), "%s", cmd);
	fb_reply("OKAY", "");
}

/* the watching core goes round for this long */
static void
watch(uint64_t us)
{
	for (uint64_t end = now_us + us; now_us < end; now_us += 100) {
		uint64_t before = now_us;

		usb_poll_command();
		CHECK(now_us - before < 3200000);        /* (it has a kernel to look after) */
	}
}

/* the host writes a command: true when the controller took it */
static bool
host(const char *command)
{
	if (!link_up || !out_queued) {
		return false;
	}
	memcpy(out_buffer, command, strlen(command));
	out_queued = false;
	tell(UsbDeviceEventTransferNotification, 0, UsbDeviceTransferStatusCompleteOK, USB_EP_OUT, strlen(command));
	return true;
}

static void
start(void)
{
	USB = &controller;
	usb_rx_buf = receive;
	usb_tx_buf = transmit;
	usb_connected = 1;
	watch(10000);
	CHECK(host("getvar:product"));
	watch(10000);
	CHECK(commands == 1 && answers == 1 && !strcmp(last, "getvar:product"));
}

static void
plain(void)
{
	start();
	for (unsigned i = 0; i < 20; i++) {
		watch(3000000);
		CHECK(host("oem log"));
		watch(10000);
		CHECK(commands == 2 + i && answers == commands);
	}
	CHECK(aborts == 0 && sends == 2 * commands + 1);        /* a receive and an answer each, the next receive waiting */
}

/* "disconnected", the controller's transfers gone, and never a word that it is back */
static void
cable_moved(void)
{
	start();
	watch(1000);
	link_up = false;
	out_queued = false;
	tell(UsbDeviceEventDeviceStateChange, UsbDeviceStateDisconnected, 0, 0, 0);
	watch(5000000);
	CHECK(!host("getvar:product"));
	link_up = true;                         /* the host has set the device up again */
	watch(1500000);
	CHECK(host("getvar:product"));
	watch(10000);
	CHECK(commands == 2 && answers == 2);
	watch(1500000);
	CHECK(host("oem stop"));
	watch(10000);
	CHECK(commands == 3 && !strcmp(last, "oem stop"));
}

/* away for minutes: tried once a second, not at every turn */
static void
away(void)
{
	start();
	watch(1000);
	link_up = out_queued = false;
	tell(UsbDeviceEventDeviceStateChange, UsbDeviceStateDisconnected, 0, 0, 0);
	unsigned before = sends;

	watch(120000000);
	CHECK(sends - before >= 80 && sends - before <= 125);
	CHECK(starts <= 1);
	link_up = true;
	tell(UsbDeviceEventDeviceStateChange, UsbDeviceStateConnected, 0, 0, 0);
	watch(1000);
	CHECK(host("getvar:product"));
}

/* the receive dropped by the controller, and nothing said at all */
static void
receive_forgotten(void)
{
	start();
	watch(1000);
	out_queued = false;
	watch(20000000);
	CHECK(!host("getvar:product"));
	watch(11000000);
	CHECK(host("getvar:product"));
	watch(10000);
	CHECK(commands == 2 && answers == 2);
}

/* a host that asked and went away before the answer: the answer is taken back, the next one goes out */
static void
answer_not_taken(void)
{
	start();
	watch(1000);
	host_takes = false;
	CHECK(host("oem screenshot"));
	watch(4000000);
	CHECK(commands == 2 && answers == 1 && aborts == 1 && !in_queued);
	host_takes = true;
	watch(1000);
	CHECK(host("getvar:product"));
	watch(10000);
	CHECK(commands == 3 && answers == 2);
}

/* the cable moved so shortly that nothing was said, and the controller holds the old receive for under way */
static void
old_receive_held(void)
{
	start();
	watch(1000);
	out_queued = false;
	holds_old = true;
	watch(36000000);                        /* (half a minute until it is given again, then three refusals) */
	CHECK(host("getvar:product"));
	watch(10000);
	CHECK(commands == 2 && answers == 2 && starts == 0);
}

/* ... and the same after a "disconnected": some seconds */
static void
old_receive_held_told(void)
{
	start();
	watch(1000);
	out_queued = false;
	holds_old = true;
	tell(UsbDeviceEventDeviceStateChange, UsbDeviceStateDisconnected, 0, 0, 0);
	watch(5000000);
	CHECK(host("getvar:product"));
	CHECK(starts == 0);
}

/* nothing helps but a new start: within two minutes and a little */
static void
only_a_new_start(void)
{
	start();
	watch(1000);
	out_queued = false;
	dead = true;
	watch(125000000);
	CHECK(starts == 1 && host("getvar:product"));
	watch(10000);
	CHECK(commands == 2 && answers == 2);
}

/* no cable for hours: started again a few times, further and further apart, then left alone */
static void
no_host_for_hours(void)
{
	start();
	watch(1000);
	link_up = out_queued = false;
	tell(UsbDeviceEventDeviceStateChange, UsbDeviceStateDisconnected, 0, 0, 0);
	for (unsigned i = 0; i < 180; i++) {
		watch(1000000);
		now_us += 59000000;
	}
	CHECK(starts == USB_AGAIN_MOST);
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "plain", plain }, { "cable_moved", cable_moved }, { "away", away }, { "receive_forgotten", receive_forgotten },
		{ "answer_not_taken", answer_not_taken }, { "old_receive_held", old_receive_held },
		{ "old_receive_held_told", old_receive_held_told }, { "only_a_new_start", only_a_new_start },
		{ "no_host_for_hours", no_host_for_hours },
	};

	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (argc < 2) {
			printf("%s\n", scenarios[i].name);
		} else if (!strcmp(argv[1], scenarios[i].name)) {
			scenarios[i].run();
			printf("%-28s ok\n", argv[1]);
			return 0;
		}
	}
	return argc < 2 ? 0 : 2;
}