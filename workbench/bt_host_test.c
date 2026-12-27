/*
 * Darwin's side of Bluetooth (drivers/board/bt_host.c), run as a host program: its kernel control
 * com.apple.uart.sk.bluetooth, called as XNU's sockets call it, in front of a controller that keeps what it is sent.
 * Skywalk is a stand-in with no slots (fakekernel/skywalk). The link-loss cases call its callbacks directly.
 * Only bytes written to the socket reach the controller. What is tested: one socket at a time -- a second is refused while one is connected, and the
 * first one's half-written packet is not touched by it; what comes from a socket that is not the connected one is
 * refused, and changes nothing. Also the H4BC socket options and the read-only alioth loader check.
 *
 *   bt_host_test SCENARIO      one scenario a process: the file keeps its state in statics
 */
#include <unistd.h>

#include "fakekernel.h"
#include <sys/kern_control.h>
#include <sys/board/bt.h>
#include <skywalk/os_skywalk_private.h>

extern char log_text[];
static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)
#define WAIT_FOR(cond, ms) do { for (int waited = 0; !(cond) && waited < (ms); waited += 5) usleep(5000); } while (0)

/* an mbuf: the bytes of one write, in one piece */
struct fake_mbuf {
	const uint8_t   *data;
	size_t          length;
};
mbuf_t mbuf_next(mbuf_t m __unused) { return NULL; }
size_t mbuf_len(mbuf_t m) { return m->length; }
void *mbuf_data(mbuf_t m) { return __DECONST(void *, m->data); }
void mbuf_freem(mbuf_t m __unused) { }

void read_random(void *buffer, u_int size) { memset(buffer, 0x5a, size); }

/* The service bluetoothd finds the controller by (iokit/Kernel/BoardBluetooth.cpp). */
static unsigned publications, withdrawals, deregistrations;
static bool fail_publish, fail_control, fail_thread, fail_attr, busy_control, carrier_done;
int board_bt_publish(void) { if (fail_publish) return ENXIO; publications++; return 0; }
void board_bt_unpublish(void) { withdrawals++; }

static kern_return_t
start_carrier(thread_continue_t fn, void *arg, thread_t *thread)
{
	return fail_thread ? KERN_FAILURE : kernel_thread_start(fn, arg, thread);
}

static kern_return_t
end_carrier(thread_t thread)
{
	__atomic_store_n(&carrier_done, true, __ATOMIC_RELEASE);
	return thread_terminate(thread);
}

static errno_t
set_attr(nexus_attr_t a, nexus_attr_type_t t, uint64_t v)
{
	return fail_attr && t == NEXUS_ATTR_RX_RINGS ? EINVAL : kern_nexus_attr_set(a, t, v);
}

/* ---- the kernel control, kept as registered, and a socket's calls into it as XNU makes them -------------------- */

static struct kern_ctl_reg registered;

errno_t
ctl_register(struct kern_ctl_reg *reg, kern_ctl_ref *ref)
{
	if (fail_control) {
		return ENOMEM;
	}
	registered = *reg;
	*ref = &registered;
	return 0;
}

errno_t ctl_deregister(kern_ctl_ref ref __unused) { deregistrations++; return busy_control ? EBUSY : 0; }

/* a socket of UNIT connects: 0 or the control's errno -- and, refused, its disconnect called all the same, with its own
 * unit (XNU's ctl_connect does so) */
static errno_t
connect_unit(u_int32_t unit)
{
	struct sockaddr_ctl address = { .sc_len = sizeof(address), .sc_unit = unit };
	void *context = NULL;
	errno_t error = registered.ctl_connect(&registered, &address, &context);

	if (error != 0) {
		(void)registered.ctl_disconnect(&registered, unit, context);
	}
	return error;
}

static errno_t disconnect_unit(u_int32_t unit) { return registered.ctl_disconnect(&registered, unit, NULL); }

static errno_t
write_unit(u_int32_t unit, const uint8_t *bytes, size_t length)
{
	struct fake_mbuf m = { bytes, length };

	return registered.ctl_send(&registered, unit, NULL, &m, 0);
}

/* ---- the controller: what it is sent, kept; it says nothing ------------------------------------------------- */

static pthread_mutex_t sent_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t sent_bytes[1024];
static volatile unsigned sent_length, sent_packets;

static int
controller_send(const uint8_t *h4, unsigned length)
{
	pthread_mutex_lock(&sent_lock);
	if (length <= sizeof(sent_bytes) - sent_length) {
		memcpy(sent_bytes + sent_length, h4, length);
		sent_length += length;
	}
	sent_packets++;
	pthread_mutex_unlock(&sent_lock);
	return 0;
}

static int
controller_receive(uint8_t *h4 __unused, unsigned room __unused, unsigned wait_ms)
{
	usleep(wait_ms * 1000);
	return 0;
}

static const struct board_bt_controller controller_model = { "the model", controller_send, controller_receive, NULL, NULL };

static int radio_up, lose_tx, lose_rx;
static int radio_online(void) { return __atomic_load_n(&radio_up, __ATOMIC_ACQUIRE); }

static int
radio_send(const uint8_t *bytes, unsigned length)
{
	if (__atomic_exchange_n(&lose_tx, 0, __ATOMIC_ACQ_REL)) {
		__atomic_store_n(&radio_up, 0, __ATOMIC_RELEASE);
		return ENXIO;
	}
	return controller_send(bytes, length);
}

static int
radio_receive(uint8_t *data, unsigned room, unsigned ms)
{
	if (__atomic_exchange_n(&lose_rx, 0, __ATOMIC_ACQ_REL)) {
		__atomic_store_n(&radio_up, 0, __ATOMIC_RELEASE);
		return -1;
	}
	return controller_receive(data, room, ms);
}

static const struct board_bt_controller monitored = { "monitored", radio_send, radio_receive, NULL, radio_online };

/* (statics of the file under test are the test's to read) */
#define kernel_thread_start start_carrier
#define thread_terminate end_carrier
#define kern_nexus_attr_set set_attr
#include "board/bt_host.c"
#undef kern_nexus_attr_set
#undef thread_terminate
#undef kernel_thread_start

/* Only the loader properties used by the probe. No controller or radio registers. */
static const uint8_t identity[] = { 2, 1, 2, 3, 4, 5 }, other[] = { 2, 1, 2, 3, 4, 6 };
static const uint8_t *bt_value = identity, *wifi_value = other;
static unsigned bt_size = sizeof(identity), reads, steps;

static int
probe_property(const DTEntry entry, const char *name, const void **value, unsigned *size)
{
	reads++;
	if (entry != (DTEntry)&board) {
		return kError;
	}
	if (!strcmp(name, "mac-address-bluetooth0") && bt_value) {
		*value = bt_value;
		*size = bt_size;
	} else if (!strcmp(name, "mac-address-wifi0") && wifi_value) {
		*value = wifi_value;
		*size = sizeof(other);
	} else {
		return kError;
	}
	return kSuccess;
}

#define SecureDTGetProperty probe_property
#include "board/bt_host_probe.h"
#undef SecureDTGetProperty

static void step_init(void) { steps++; }
static unsigned hosts;
static void host_init(void) { hosts++; }

/* what the controller was sent: exactly these bytes? */
static bool
sent_exactly(const uint8_t *bytes, unsigned length)
{
	bool same;

	pthread_mutex_lock(&sent_lock);
	same = sent_length == length && memcmp(sent_bytes, bytes, length) == 0;
	pthread_mutex_unlock(&sent_lock);
	return same;
}

/* an ACL packet of 5 data bytes (never answered here: it goes to the controller as it is) */
static const uint8_t acl[] = { BT_H4_ACL, 0x01, 0x20, 5, 0, 0x10, 0x11, 0x22, 0x33, 0x44 };

static void
started(void)
{
	CHECK(board_bt_start(&controller_model) == 0 && registered.ctl_connect != NULL, "started: %s", log_text);
}

/* ---- scenarios ---------------------------------------------------------------------------------- */

static void
alioth_probe(void)
{
	static const uint8_t empty[6], group[6] = { 3, 0, 0, 0, 0, 1 };

	boot_args = "bt=1";
	bt6390_host_or_step(step_init, host_init);
	CHECK(reads == 2 && logged("identity=ok (read only, no controller handoff)"), "two loader addresses checked");
	bt_value = NULL;
	bt6390_host_or_step(step_init, host_init);
	CHECK(logged("identity=missing"), "no property");
	bt_value = empty;
	CHECK(!strcmp(bt6390_loader_identity(NULL), "invalid"), "empty address");
	bt_value = group;
	CHECK(!strcmp(bt6390_loader_identity(NULL), "invalid"), "group address");
	bt_value = identity;
	bt_size = 5;
	CHECK(!strcmp(bt6390_loader_identity(NULL), "invalid"), "short property");
	bt_size = sizeof(identity);
	wifi_value = NULL;
	CHECK(!strcmp(bt6390_loader_identity(NULL), "wifi-unverified"), "missing peer");
	wifi_value = identity;
	CHECK(!strcmp(bt6390_loader_identity(NULL), "duplicate"), "duplicate loader addresses");
	CHECK(!steps && !hosts && !publications && !pipe_ready && !controller && !registered.ctl_connect,
	    "no UART diagnostic, service, Skywalk pipe, controller or socket");
}

static void
alioth_precedence(void)
{
	static const char *const quiet[] = { "", "bt=0", "bt=-1", "bt=3" };
	static const char *const overrides[] = { "bt_step=0 bt=1", "bt=1 bt_step=1", "bt_step=4 bt=2 bt_handoff=1", "bt=1 bt_step=5" };

	for (unsigned i = 0; i < sizeof(quiet) / sizeof(quiet[0]); i++) {
		boot_args = quiet[i];
		bt6390_host_or_step(step_init, host_init);
	}
	CHECK(!steps && !reads && !log_text[0], "no implicit probe");
	for (unsigned i = 0; i < sizeof(overrides) / sizeof(overrides[0]); i++) {
		boot_args = overrides[i];
		bt6390_host_or_step(step_init, host_init);
		CHECK(steps == i + 1 && !reads && !log_text[0], "step owns %s", boot_args);
	}
	boot_args = "bt=2 bt_handoff=0";
	bt6390_host_or_step(step_init, host_init);
	CHECK(!hosts && logged("bt_handoff=0, no controller handoff") && !reads && !publications && !pipe_ready && !controller && !registered.ctl_connect,
	    "the host is not given an uninitialised controller");
	boot_args = "bt=2";
	bt6390_host_or_step(step_init, host_init);
	CHECK(hosts == 1 && !reads, "bt=2 alone reaches the separate hardware gate");
	boot_args = "bt=2 bt_handoff=1";
	bt6390_host_or_step(step_init, host_init);
	CHECK(hosts == 2 && !reads, "and as it was asked for before");
}

/* As bluetoothd would open H4BC. Use the arm64 option values, independent of the driver's defines. */
static void
h4bc_control(void)
{
	uuid_t uuid = { 0 };
	size_t n = sizeof(uuid);
	struct program_termios settings = { .c_cflag = CS8, .c_ispeed = 115200, .c_ospeed = 115200 }, got = { 0 };

	started();
	CHECK(publications == 1 && !strcmp(registered.ctl_name, "com.apple.uart.sk.bluetooth") &&
	    (registered.ctl_flags & CTL_FLAG_REG_SOCK_STREAM), "service and H4BC stream socket");
	CHECK(connect_unit(1) == 0, "connect");
	CHECK(registered.ctl_getopt(&registered, 2, NULL, 0x40105412, uuid, &n) == ENOTCONN && n == 0,
	    "another socket cannot get the channel");
	n = sizeof(uuid);
	CHECK(registered.ctl_getopt(&registered, 1, NULL, 0x40105412, uuid, &n) == 0 && n == 16 &&
	    !uuid_is_null(uuid) && !memcmp(uuid, pipe_instance, n), "the UUID of the channel made for this service");
	CHECK(registered.ctl_setopt(&registered, 1, NULL, (int)0x80487414u, &settings, sizeof(settings)) == 0,
	    "set arm64 termios");
	n = sizeof(got);
	CHECK(registered.ctl_getopt(&registered, 1, NULL, 0x40487413, &got, &n) == 0 && n == 72 &&
	    !memcmp(&got, &settings, n) && !sent_packets, "the UART settings are local to the bridge");
	CHECK(disconnect_unit(1) == 0, "close");
}

/* bluetoothd has the socket and is half-way through a packet: a second socket is refused, and the packet arrives whole */
static void
a_second_socket(void)
{
	started();
	CHECK(connect_unit(1) == 0, "the first socket connects");
	CHECK(write_unit(1, acl, 6) == 0, "the start of a packet");
	CHECK(connect_unit(2) == EBUSY, "a second socket is refused while the first is connected");
	CHECK(logged("refused: unit 1 has it"), "said: %s", log_text);
	CHECK(write_unit(1, acl + 6, sizeof(acl) - 6) == 0, "the rest of the packet, from the first socket (still connected)");
	EVENTUALLY(sent_exactly(acl, sizeof(acl)), 2000, "the controller is sent the packet, whole (%u bytes in %u packets)",
	    sent_length, sent_packets);
	/* once the first has gone, another may have it */
	CHECK(disconnect_unit(1) == 0 && connect_unit(2) == 0, "the first gone, the second connects");
	CHECK(connect_unit(3) == EBUSY, "and a third is refused while it is there");
	CHECK(write_unit(2, acl, sizeof(acl)) == 0, "the second's packet");
	EVENTUALLY(sent_packets == 2, 2000, "it reaches the controller (%u packets)", sent_packets);
}

/* what comes from a socket that is not the connected one -- a write, the UART's settings -- is refused, and changes nothing */
static void
not_the_connected_socket(void)
{
	struct program_termios set = { .c_cflag = CS8, .c_ispeed = 115200, .c_ospeed = 115200 }, got;
	size_t length = sizeof(got);

	started();
	CHECK(write_unit(1, acl, sizeof(acl)) == ENOTCONN, "nothing connected: a write is refused");
	CHECK(connect_unit(1) == 0, "the first socket connects");
	CHECK(write_unit(2, acl, sizeof(acl)) == ENOTCONN, "a write from another unit is refused");
	CHECK(registered.ctl_setopt(&registered, 2, NULL, (int)OPTION_TIOCSETA, &set, sizeof(set)) == ENOTCONN,
	    "the UART's settings from another unit are refused");
	CHECK(registered.ctl_getopt(&registered, 2, NULL, (int)OPTION_TIOCGETA, &got, &length) == ENOTCONN && length == 0,
	    "and asking for them");
	length = sizeof(got);
	CHECK(registered.ctl_getopt(&registered, 1, NULL, (int)OPTION_TIOCGETA, &got, &length) == 0 && length == sizeof(got) &&
	    got.c_ispeed == 3000000, "the connected socket's settings are as they were (%llu baud)",
	    (unsigned long long)got.c_ispeed);
	usleep(100000);
	CHECK(sent_length == 0, "nothing reaches the controller (%u bytes)", sent_length);
	/* a refused unit's disconnect does not let the connected one go */
	CHECK(disconnect_unit(2) == 0 && write_unit(1, acl, sizeof(acl)) == 0, "the connected socket's write");
	EVENTUALLY(sent_exactly(acl, sizeof(acl)), 2000, "only it reaches the controller (%u bytes)", sent_length);
}

static bool
unregistered(void)
{
	return !controller && !control && !host_online() && !pipe_ready && !pipe_controller &&
	    uuid_is_null(pipe_instance) && uuid_is_null(pipe_provider) && uuid_is_null(pipe_domain) &&
	    node_major < 0 && fake_dev_open("btwake", 0) == -1;
}

static void
handoff_rollback(void)
{
	CHECK(board_bt_start(NULL) == EINVAL && board_bt_start(&monitored) == ENXIO && unregistered(),
	    "no registration before the link is up");
	radio_up = 1;
	fail_attr = true;
	CHECK(board_bt_start(&monitored) == EINVAL && unregistered() && !publications, "a failed Skywalk attribute rolls back");
	fail_attr = false;
	fail_control = true;
	CHECK(board_bt_start(&monitored) == ENOMEM && unregistered() && !publications, "control registration rollback");
	fail_control = false;
	fail_publish = true;
	CHECK(board_bt_start(&monitored) == ENXIO && unregistered() && !publications && !withdrawals &&
	    deregistrations == 1, "publish failure removes only what we made");
	fail_publish = false;
	fail_thread = true;
	CHECK(board_bt_start(&monitored) == ENOMEM && unregistered() && publications == 1 && withdrawals == 1 &&
	    deregistrations == 2 && !fake_threads_started && connect_unit(1) == ENXIO, "no service without a carrier");
}

static void
handoff_fault(bool transmit)
{
	void *context = NULL;
	uint8_t data[2 * sizeof(acl)];
	uuid_t uuid;
	size_t n = sizeof(uuid);
	struct program_termios settings = { 0 };
	kern_channel_ring_t ring = (kern_channel_ring_t)(uintptr_t)1;

	boot_args = "bt_trace=32";
	busy_control = transmit;    /* XNU returns EBUSY from ctl_deregister while a socket remains. */
	radio_up = 1;
	CHECK(board_bt_start(&monitored) == 0 && publications == 1 && connect_unit(1) == 0 &&
	    board_bt_start(&monitored) == EBUSY, "one live bridge");
	CHECK(try_as_root("bt_trace", 4) == EPERM && get("bt_trace") == 0, "no boot or live packet trace");
	CHECK(pipe_connected(NULL, NULL, NULL) == 0 && pipe_ring_init(NULL, NULL, NULL, ring, true, &context) == 0 &&
	    pipe_sync_tx(NULL, NULL, ring, 0) == 0 && pipe_sync_rx(NULL, NULL, ring, 0) == 0, "fake channel online");
	CHECK(write_unit(1, acl, sizeof(acl)) == 0, "live socket accepts traffic");
	EVENTUALLY(sent_exactly(acl, sizeof(acl)), 2000, "healthy packet reached the controller");
	deliver(acl, sizeof(acl));
	if (transmit) {
		memcpy(data, acl, sizeof(acl));
		memcpy(data + sizeof(acl), acl, sizeof(acl));
		__atomic_store_n(&lose_tx, 1, __ATOMIC_RELEASE);
		CHECK(write_unit(1, data, sizeof(data)) == 0, "queued pair, first send fails");
	} else {
		CHECK(disconnect_unit(1) == 0, "client already closed");
		__atomic_store_n(&lose_rx, 1, __ATOMIC_RELEASE);
	}
	EVENTUALLY(__atomic_load_n(&carrier_done, __ATOMIC_ACQUIRE), 2000, "carrier exited");
	CHECK(!host_online() && !radio_online() && !channel_open && !client_connected && !pipe_ready && !pipe_controller &&
	    uuid_is_null(pipe_instance) && !tx_line.count && !rx_ring_queue.count && sent_packets == 1 &&
	    withdrawals == 1 && deregistrations == 1 && (control != NULL) == busy_control &&
	    fake_threads_started == 1 && fake_threads_released == 1, "one teardown, no further traffic");
	CHECK(fake_dev_open("btwake", 0) == -1 && fake_dev_open("btreset", 0) == -1 &&
	    fake_dev_open("btpoweroff", 0) == -1 && node_open(0, 0, 0, NULL) == ENXIO, "retire device nodes");
	CHECK(connect_unit(2) == ENXIO && write_unit(1, acl, sizeof(acl)) == ENXIO &&
	    registered.ctl_getopt(&registered, 1, NULL, OPTION_CHANNEL_UUID, uuid, &n) == ENXIO && !n &&
	    registered.ctl_setopt(&registered, 1, NULL, (int)OPTION_TIOCSETA, &settings, sizeof(settings)) == ENXIO &&
	    disconnect_unit(1) == 0, "no socket revival or UUID after loss");
	CHECK(pipe_pre_connect(NULL, NULL, NULL, 0, NULL, &context) == ENXIO && pipe_connected(NULL, NULL, NULL) == ENXIO &&
	    pipe_ring_init(NULL, NULL, NULL, ring, false, &context) == ENXIO &&
	    pipe_sync_tx(NULL, NULL, ring, 0) == ENXIO && pipe_sync_rx(NULL, NULL, ring, 0) == ENXIO,
	    "stale and new channel callbacks fail closed");
	pipe_ring_fini(NULL, NULL, ring);
	pipe_disconnected(NULL, NULL, NULL);
	CHECK(logged("H4BC socket connected") && logged("H4BC channel connected") && !logged("bt: >#") && !logged("pid ") && !logged("bytes: ") && !said &&
	    logged("carrier offline") && board_bt_start(&controller_model) == EBUSY, "no packet data or reuse after a fault");
}

static void handoff_tx_fault(void) { handoff_fault(true); }
static void handoff_rx_fault(void) { handoff_fault(false); }

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "alioth_probe", alioth_probe }, { "alioth_precedence", alioth_precedence }, { "h4bc_control", h4bc_control },
		{ "handoff_rollback", handoff_rollback }, { "handoff_tx_fault", handoff_tx_fault }, { "handoff_rx_fault", handoff_rx_fault },
		{ "a_second_socket", a_second_socket }, { "not_the_connected_socket", not_the_connected_socket },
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
