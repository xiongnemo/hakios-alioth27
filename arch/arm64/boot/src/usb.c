/* Part of the loader (included by loader.c, not compiled alone): the USB command channel: a small server of the fastboot protocol. */
/* ------------------------------------------------------------------------ */
/* USB command channel: a small fastboot-protocol server.                    */
/*                                                                          */
/* Host side (stock `fastboot` tool):                                        */
/*   fastboot stage payload.bin    download a new "XNUP" payload            */
/*   fastboot oem run [N]          run its kernel (optionally stop at N)    */
/*   fastboot getvar result        blocks until the kernel is back          */
/*   fastboot get_staged log.txt   fetch loader + kernel log                */
/*   fastboot oem hang             stop petting the watchdog (test)         */
/*   fastboot reboot               cold reset                               */

#define USB_EP_OUT   0x01
#define USB_EP_IN    0x81
#define USB_CHUNK    (1024 * 1024)

static usb_device_protocol *USB;
static int download_to_ramdisk;     /* set by "oem ramdisk" for the one download that follows */
static int download_ramdisk_append; /* ... "oem ramdisk append": after what is there (an image over 4 GB, in pieces) */
static uint8_t *usb_rx_buf, *usb_tx_buf;
static int usb_connected;
static usb_device_descriptor_set usb_set;       /* (kept: usb_again() gives it to the firmware once more) */

static const uint8_t usb_dev_desc[18] = { 18, 1, 0x10, 0x02, 0, 0, 0, 64, 0xd1, 0x18, 0x0d, 0xd0, 0x00, 0x01, 1, 2, 3, 1 };
static const uint8_t usb_ss_dev_desc[18] = { 18, 1, 0x00, 0x03, 0, 0, 0, 9, 0xd1, 0x18, 0x0d, 0xd0, 0x00, 0x01, 1, 2, 3, 1 };
static const uint8_t usb_cfg_desc[32] = {
	9, 2, 32, 0, 1, 1, 0, 0x80, 0x50,
	9, 4, 0, 0, 2, 0xff, 0x42, 0x03, 4,   /* fastboot interface */
	7, 5, USB_EP_IN, 2, 0x00, 0x02, 0,
	7, 5, USB_EP_OUT, 2, 0x00, 0x02, 0,
};
static const uint8_t usb_ss_cfg_desc[44] = {
	9, 2, 44, 0, 1, 1, 0, 0x80, 0x10,
	9, 4, 0, 0, 2, 0xff, 0x42, 0x03, 4,
	7, 5, USB_EP_IN, 2, 0x00, 0x04, 0,   6, 0x30, 4, 0, 0, 0,
	7, 5, USB_EP_OUT, 2, 0x00, 0x04, 0,  6, 0x30, 4, 0, 0, 0,
};
static const uint8_t usb_qualifier[10] = { 10, 6, 0x00, 0x02, 0xff, 0xff, 0xff, 64, 1, 0 };
static const uint8_t usb_bos[42] = {
	5, 0x0f, 42, 0, 3,
	7, 0x10, 0x02, 0x06, 0, 0, 0,
	10, 0x10, 0x03, 0x00, 0x0e, 0x00, 0x01, 0x07, 0x65, 0x00,
	20, 0x10, 0x0a, 0x00, 0x01, 0, 0, 0, 0x00, 0x11, 0, 0, 0x30, 0x40, 0x0a, 0x00, 0xb0, 0x40, 0x0a, 0x00,
};
static const uint8_t usb_str0[4] = { 4, 3, 0x09, 0x04 };
static const uint8_t usb_str_mfr[8] = { 8, 3, 'X', 0, 'N', 0, 'U', 0 };
static const uint8_t usb_str_prod[20] = { 20, 3, 'x', 0, 'n', 0, 'u', 0, 'l', 0, 'o', 0, 'a', 0, 'd', 0, 'e', 0, 'r', 0 };
static const uint8_t usb_str_serial[20] = { 20, 3, 'x', 0, 'n', 0, 'u', 0, 'l', 0, 'o', 0, 'a', 0, 'd', 0, 'e', 0, 'r', 0 };
static const uint8_t usb_str_iface[18] = { 18, 3, 'f', 0, 'a', 0, 's', 0, 't', 0, 'b', 0, 'o', 0, 'o', 0, 't', 0 };

static void EFIAPI
usb_dummy_notify(void *event, void *ctx)
{
}

static int
usb_start(void)
{
	static const efi_guid usb_guid = HAKIOS_USB_DEVICE_GUID;
	static const efi_guid qcom_usb_guid = QCOM_USB_DEVICE_GUID;
	static const efi_guid init_guid = QCOM_USB_INIT_EVENT_GUID;
	static const void *cfg = usb_cfg_desc, *ss_cfg = usb_ss_cfg_desc;
	static const void *strings[5] = { usb_str0, usb_str_mfr, usb_str_prod, usb_str_serial, usb_str_iface };
	void *event;

	if (EFI_ERROR(BS->locate_protocol(&usb_guid, NULL, (void **)&USB))) {
		/* Stock Qualcomm UEFI uses its private protocol and event to enable device mode. */
		if (!EFI_ERROR(BS->create_event_ex(0x200 /* EVT_NOTIFY_SIGNAL */, 8 /* TPL_CALLBACK */, usb_dummy_notify, NULL,
		    &init_guid, &event))) {
			BS->signal_event(event);
			BS->close_event(event);
		}
		if (EFI_ERROR(BS->locate_protocol(&qcom_usb_guid, NULL, (void **)&USB))) {
			print("usb: HakiOS and vendor device protocols not found\n");
			return 0;
		}
	}
	usb_set.device_descriptor = usb_dev_desc;
	usb_set.descriptors = &cfg;
	usb_set.ss_device_descriptor = usb_ss_dev_desc;
	usb_set.ss_descriptors = &ss_cfg;
	usb_set.device_qualifier = usb_qualifier;
	usb_set.bos = usb_bos;
	usb_set.string_count = 5;
	usb_set.strings = strings;
	efi_status s = USB->start_ex(&usb_set);
	if (EFI_ERROR(s)) {
		print("usb: start failed %x\n", s);
		return 0;
	}
	if (EFI_ERROR(USB->allocate_transfer_buffer(USB_CHUNK, (void **)&usb_rx_buf)) ||
	    EFI_ERROR(USB->allocate_transfer_buffer(USB_CHUNK, (void **)&usb_tx_buf))) {
		print("usb: no transfer buffers\n");
		return 0;
	}
	print("usb: started\n");
	return 1;
}

/*
 * With a kernel running: a transfer of ours the host never took is taken back, or the controller holds it for good and
 * refuses every one after it on that endpoint. Its own notice (cancelled) is waited for, a moment only, so that it is
 * not read as the end of the next transfer.
 */
static void
usb_take_back(uint8_t endpoint)
{
	uint64_t freq = READ_SYSREG(CNTFRQ_EL0), began;

	if (EFI_ERROR(USB->abort_xfer(endpoint))) {
		return;
	}
	began = READ_SYSREG(CNTVCT_EL0);
	while (READ_SYSREG(CNTVCT_EL0) - began < freq / 50) {
		uint32_t msg = UsbDeviceEventNoEvent;
		uint64_t size = 0;
		usb_device_event_data data;

		USB->handle_event(&msg, &size, &data);
		if (msg == UsbDeviceEventDeviceStateChange) {
			usb_connected = (data.device_state == UsbDeviceStateConnected);
			return;
		}
		if (msg == UsbDeviceEventTransferNotification && data.transfer.endpoint_index == endpoint) {
			return;
		}
	}
}

/*
 * Pump controller events until a transfer on `endpoint` finishes.
 * Returns the byte count, or -1 if the transfer was cancelled or the cable
 * state changed. Keeps the watchdog fed while idle.
 */
static int64_t
usb_wait(uint8_t endpoint)
{
	/* static: a long transfer is many short waits, and the watchdog must be fed across them */
	static uint64_t last_pet;
	uint64_t freq = READ_SYSREG(CNTFRQ_EL0), began = READ_SYSREG(CNTVCT_EL0);

	for (;;) {
		uint32_t msg = UsbDeviceEventNoEvent;
		uint64_t size = 0;
		usb_device_event_data data;

		if (running_live != NULL) {
			watch_stage(WATCH_USB_WAIT, endpoint);
		}
		USB->handle_event(&msg, &size, &data);
		if (msg == UsbDeviceEventDeviceStateChange) {
			usb_connected = (data.device_state == UsbDeviceStateConnected);
			return -1;
		}
		/* with a kernel running, a host that went away must not keep this core from watching it */
		if (running_live != NULL && READ_SYSREG(CNTVCT_EL0) - began > 3 * freq) {
			usb_take_back(endpoint);
			return -1;
		}
		if (msg == UsbDeviceEventTransferNotification && data.transfer.endpoint_index == endpoint) {
			return data.transfer.status == UsbDeviceTransferStatusCompleteOK ? (int64_t)data.transfer.bytes_completed : -1;
		}
		if (READ_SYSREG(CNTVCT_EL0) - last_pet > freq) {
			last_pet = READ_SYSREG(CNTVCT_EL0);
			if (running_live != NULL) {
				watch_stage(WATCH_USB_WDT, 0);
			}
			wdt_pet();
		}
	}
}

static int usb_rx_queued;       /* usb_poll_command() has left the receive for the next command with the controller */

static int64_t
usb_rx(uint8_t *buf, uint64_t len)
{
	if (usb_rx_queued) {
		usb_rx_queued = 0;      /* (every command is received the same way, into the same buffer) */
	} else if (EFI_ERROR(USB->send(USB_EP_OUT, len, buf))) {
		return -1;
	}
	return usb_wait(USB_EP_OUT);
}

static int64_t
usb_tx(const uint8_t *data, uint64_t len)
{
	if (data != usb_tx_buf) {
		memcpy(usb_tx_buf, data, len);
	}
	if (EFI_ERROR(USB->send(USB_EP_IN, len, usb_tx_buf))) {
		return -1;
	}
	return usb_wait(USB_EP_IN);
}

static void
fb_reply(const char *code, const char *text)
{
	uint32_t n = 0;
	for (; *code; code++) {
		usb_tx_buf[n++] = (uint8_t)*code;
	}
	for (; *text && n < 63; text++) {
		usb_tx_buf[n++] = (uint8_t)*text;
	}
	usb_tx(usb_tx_buf, n);
}

static void
fb_reply_data(uint64_t len)
{
	char msg[13] = "DATA00000000";
	for (int i = 0; i < 8; i++) {
		msg[4 + i] = "0123456789abcdef"[(len >> (28 - 4 * i)) & 0xf];
	}
	usb_tx((const uint8_t *)msg, 12);
}

static int
starts_with(const char *s, const char *prefix)
{
	while (*prefix) {
		if (*s++ != *prefix++) {
			return 0;
		}
	}
	return 1;
}

static void fb_command(char *cmd);              /* (commands.c) */

#define USB_RX_STALE    30      /* seconds a receive may wait with nothing from the host before it is given again */
#define USB_AGAIN_MOST  5       /* the firmware's USB started again so many times in a run, 2, 4, 8 ... minutes apart */

/*
 * The firmware's USB device stopped and started: the host sees the phone go and come back. For a link nothing else has woken:
 * with a kernel running, the host is what ends a run, and a phone nobody can talk to has to be switched off by hand.
 */
static void
usb_again(void)
{
	efi_status s;

	watch_stage(WATCH_USB_RX, 2);
	USB->stop();
	s = USB->start_ex(&usb_set);
	usb_connected = 0;
	print("usb: nothing from the host: started again (%x)\n", s);
}

/*
 * A kernel is running on another core and this one watches it: see whether the host has said
 * something meanwhile, without waiting for it to. This is how a run can be asked to end, and
 * the screen and the log be had while it lasts.
 *
 * A cable that moved (12-28, three times with the phone in the hand, never on the table): the interface was there, the host's
 * writes were refused for ever, and the run could not be ended. The firmware may hold what it had before as still under way
 * and refuse every receive after it, or have said "disconnected" and nothing since. So its word is not believed for ever:
 * while no receive is with the controller one is tried once a second, after three refusals what is left on both endpoints is
 * taken back, and one that has waited half a minute with nothing at all from the host is taken back and given again. Two
 * minutes with none of it any use: the firmware's USB is started again.
 */
static void
usb_poll_command(void)
{
	static uint64_t usb_rx_since;   /* the receive for the next command was given to the controller, or tried */
	static uint64_t heard;          /* the last command (or the first look) */
	static uint32_t refused, again;
	uint32_t msg = UsbDeviceEventNoEvent;
	uint64_t size = 0, n, now, freq;
	usb_device_event_data data;
	char cmd[128];

	if (USB == NULL) {
		return;         /* this run was not started over USB */
	}
	now = READ_SYSREG(CNTVCT_EL0);
	freq = READ_SYSREG(CNTFRQ_EL0);
	if (heard == 0) {
		heard = now;
	}
	if (again < USB_AGAIN_MOST && now - heard > (120ull << again) * freq) {
		again++;
		heard = now;
		usb_rx_queued = 0;
		refused = 0;
		usb_again();
	}
	if (usb_rx_queued && now - usb_rx_since > USB_RX_STALE * freq) {
		watch_stage(WATCH_USB_RX, 1);
		usb_take_back(USB_EP_OUT);
		usb_rx_queued = 0;
	}
	watch_stage(WATCH_USB_RX, 0);
	if (!usb_rx_queued && ((usb_connected && refused == 0) || now - usb_rx_since > freq)) {
		usb_rx_since = now;
		usb_rx_queued = !EFI_ERROR(USB->send(USB_EP_OUT, 511, usb_rx_buf));
		refused = usb_rx_queued ? 0 : refused + 1;
		if (refused != 0 && refused % 3 == 0) {
			usb_take_back(USB_EP_OUT);
			usb_take_back(USB_EP_IN);
		}
	}
	watch_stage(WATCH_USB_EVENT, 0);
	USB->handle_event(&msg, &size, &data);
	if (msg == UsbDeviceEventDeviceStateChange) {
		usb_connected = (data.device_state == UsbDeviceStateConnected);
		usb_rx_queued = 0;
		refused = 0;            /* (whatever was refused before says nothing of the link there is now) */
		return;
	}
	if (msg != UsbDeviceEventTransferNotification || data.transfer.endpoint_index != USB_EP_OUT) {
		return;
	}
	usb_rx_queued = 0;
	if (data.transfer.status != UsbDeviceTransferStatusCompleteOK || data.transfer.bytes_completed == 0) {
		return;
	}
	heard = now;
	again = 0;
	n = data.transfer.bytes_completed < sizeof(cmd) - 1 ? data.transfer.bytes_completed : sizeof(cmd) - 1;
	memcpy(cmd, usb_rx_buf, (size_t)n);
	cmd[n] = 0;
	watch_stage(WATCH_USB_COMMAND, (uint32_t)(uint8_t)cmd[0] | (uint32_t)(uint8_t)cmd[1] << 8 | (uint32_t)(uint8_t)cmd[2] << 16 |
	    (uint32_t)(uint8_t)cmd[3] << 24);
	fb_command(cmd);
}

/*
 * One command from the host. While a kernel runs on another core (running_live) only what does
 * not disturb it: questions, the screen, the log so far, and "oem stop".
 */
