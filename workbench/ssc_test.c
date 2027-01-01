/*
 * The SSC protocol on a fake QRTR port. All ids and samples below are synthetic.
 * Neither a DSP nor a kernel worker starts. Run ssc_test SCENARIO.
 */
#include "fakekernel.h"
#define KERNEL 1

/* our clock as iOS is given it: 24 MHz */
static void
ticks_24(uint64_t nanoseconds, uint64_t *ticks)
{
	*ticks = nanoseconds * 3 / 125;
}
#define nanoseconds_to_absolutetime ticks_24
#include "board/ssc.c"

static int failures;
#define CHECK(cond) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); } } while (0)

enum { LIGHT = HAKIOS_MOTION_LIGHT, ACCEL = HAKIOS_MOTION_ACCEL, GYRO = HAKIOS_MOTION_GYRO };
struct hakios_qrtr_port { unsigned live; };
static struct hakios_qrtr_port endpoint;
static hakios_qrtr_receive_t receive;
static hakios_qrtr_server_t server;
static uint8_t sent[224];
static size_t sent_size;
static unsigned sends, opens, closes, reports;
static uint32_t light;
static int lookup_error, send_error;
static bool inline_reply;

void
hakios_als_report(uint32_t millilux, const char *source)
{
	CHECK(!strcmp(source, "slpi"));
	light = millilux;
	reports++;
}

static void
answer(unsigned result, unsigned hub_result)
{
	uint8_t reply[] = { 2, sent[1], sent[2], 0x20, 0, 25, 0, 2, 4, 0, result, 0, 0, 0,
	    0x10, 8, 0, 42, 0, 0, 0, 0, 0, 0, 0, 0x11, 4, 0, hub_result, 0, 0, 0 };

	receive(NULL, 5, 8, reply, sizeof(reply));
}

static struct hakios_qrtr_port *
open_port(hakios_qrtr_receive_t incoming, hakios_qrtr_server_t notify, void *context)
{
	CHECK(!endpoint.live);
	receive = incoming;
	server = notify;
	opens++;
	endpoint.live = 1;
	return &endpoint;
}

static int
send_packet(struct hakios_qrtr_port *port, uint32_t node, uint32_t peer, const void *data, size_t length)
{
	CHECK(port == &endpoint && endpoint.live && node == 5 && peer == 8);
	CHECK(length <= sizeof(sent));
	if (length > sizeof(sent)) return EMSGSIZE;
	memset(sent, 0, sizeof(sent));
	memcpy(sent, data, length);
	sent_size = length;
	sends++;
	if (inline_reply) answer(0, 0);
	return send_error;
}

static int
lookup(struct hakios_qrtr_port *port, uint32_t service, uint32_t version, uint32_t instance)
{
	CHECK(port == &endpoint && endpoint.live && service == 400 && version == 1 && instance == 0);
	server(NULL, true, 400, 1, 0, 5, 8);
	return lookup_error;
}

static void
close_port(struct hakios_qrtr_port *port)
{
	CHECK(port == &endpoint && endpoint.live);
	endpoint.live = 0;
	closes++;
}

static const struct hakios_qrtr_ops ops = { open_port, send_packet, lookup, close_port };

/* Construct reports without the driver's encoder. The source is either the lookup service or a
 * test sensor whose low half is id and whose high half is 0x20. */
static uint8_t packet[256];
static size_t
event(unsigned id, unsigned message, const uint8_t *body, size_t n)
{
	uint8_t head[] = { 4, 0, 0, id ? 0x22 : 0x21, 0, 54 + n, 0, 1, 8, 0, 42, 0, 0, 0, 0, 0, 0, 0,
	    2, 40 + n, 0, 38 + n, 0, 0x0a, 18, 9, id, 0, 0, 0, 0, 0, 0, 0, 0x11, 0x20, 0, 0, 0, 0, 0, 0, 0,
	    0x12, 16 + n, 0x0d, message & 255, message >> 8, 0, 0, 0x11, 6, 0, 0, 0, 0, 0, 0, 1, 0x1a, n };

	CHECK(n < 100 && sizeof(head) == 61);
	memcpy(packet, head, sizeof(head));
	if (!id) {
		memset(packet + 26, 0xab, 8);
		memset(packet + 35, 0xab, 8);
	}
	memcpy(packet + sizeof(head), body, n);
	return sizeof(head) + n;
}

static void
deliver(unsigned id, unsigned message, const uint8_t *body, size_t n)
{
	size_t size = event(id, message, body, n);

	receive(NULL, 5, 8, packet, size);
}

static void
name(const char *type, unsigned id)
{
	uint8_t b[64] = { 10 }, entry[] = { 0x12, 18, 9, id, 0, 0, 0, 0, 0, 0, 0, 0x11, 0x20, 0, 0, 0, 0, 0, 0, 0 };
	size_t n = strlen(type);

	b[1] = (uint8_t)n;
	memcpy(b + 2, type, n);
	memcpy(b + n + 2, entry, sizeof(entry));
	deliver(0, 768, b, n + 2 + (id ? sizeof(entry) : 0));
}

/* Exact lookup datagram. SLPI uses one counted TLV. ADSP also asks for large reports. */
static void
wire_format(void)
{
	const uint8_t expected[] = {
	    0, 1, 0, 0x20, 0, 59, 0, 1, 56, 0, 54, 0, 0x0a, 18,
	    9, 0xab, 0xab, 0xab, 0xab, 0xab, 0xab, 0xab, 0xab,
	    0x11, 0xab, 0xab, 0xab, 0xab, 0xab, 0xab, 0xab, 0xab,
	    0x15, 0, 2, 0, 0, 0x1a, 4, 8, 1, 16, 0, 0x22, 21, 0x12, 19,
	    10, 13, 'a','m','b','i','e','n','t','_','l','i','g','h','t', 16, 0, 24, 1
	};
	const uint8_t adsp[] = { 16, 1, 24, 1, 16, 1, 0, 1 };

	wanted = 1u << LIGHT;
	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_GIVE) == 0);
	CHECK(hakios_ssc_slpi_tick() == 0);
	CHECK(sent_size == sizeof(expected) && !memcmp(expected, sent, sizeof(expected)));
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 1);
	answer(0, 0);
	name("ambient_light", 0);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 1 && ssc.motion.found == 0);
	name("ambient_light", 7);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 2);
	CHECK(sent_size == 45 && sent[15] == 7 && sent[24] == 32 && sent[33] == 2 && sent[34] == 2 && !sent[44]);
	CHECK(!hub.enabled);
	answer(0, 0);
	CHECK(hub.enabled == 1u << LIGHT);
	hakios_ssc_slpi_close();

	ssc.port = ops.open(ssc_receive, ssc_server, NULL);
	ssc.transport = &ops;
	ssc.node = 5;
	ssc.peer = 8;
	CHECK(ask_lookup("ambient_light", true) == 0);
	CHECK(sent_size == sizeof(expected) + 4 && sent[5] == 63 && !memcmp(sent + 7, expected + 7, sizeof(expected) - 11));
	CHECK(!memcmp(sent + sent_size - sizeof(adsp), adsp, sizeof(adsp)));
	hakios_ssc_dsp_down();
}

static void
streams(void)
{
	uint8_t packed[] = { 10, 12, 0, 0, 0x80, 0x3f, 0, 0, 0, 0xc0, 0, 0, 0x40, 0x40, 16, 3 };
	uint8_t single[] = { 13, 0, 0, 0x80, 0x3f, 13, 0, 0, 0, 0xc0, 13, 0, 0, 0x40, 0x40 };
	const uint8_t freq[] = { 13, 0, 0, 0x48, 0x42 }, value[] = { 10, 4, 0, 0, 0x48, 0x41 };
	struct hakios_motion_sample *a = &ssc.motion.sample[ACCEL];

	CHECK(hakios_ssc_slpi_open(&ops, 100, HAKIOS_SSC_GIVE) == 0);
	inline_reply = true;
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 1);
	name("ambient_light", 0);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 2);
	CHECK(sent_size == 58 && !memcmp(sent + 49, "accel\020\001\030\001", 9));
	name("accel", 5);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 3);
	CHECK(sent_size == 52 && sent[33] == 1 && sent[34] == 2 && !memcmp(sent + 47, freq, sizeof(freq)));
	deliver(5, 768, freq, sizeof(freq));
	CHECK(ssc.motion.rate[ACCEL] == 0x42480000 && ssc.motion.streaming == 1u << ACCEL);
	for (unsigned j = 0; j < 33; j++) deliver(5, 1025, packed, sizeof(packed));
	CHECK(a->count == 33 && a->hub_time == 0x0100000000000006ull && a->accuracy == 3);
	CHECK(a->v[0] == 0x3f800000 && a->v[1] == 0xc0000000 && a->v[2] == 0x40400000);
	CHECK(ssc.ring.count[ACCEL] == 33 && ssc.ring.sample[ACCEL][0].time == a->time && a->time);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 3);
	name("ambient_light", 7);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 4);
	CHECK(sent_size == 52 && !memcmp(sent + 47, "\015\000\000\310\102", 5));
	deliver(7, 1025, value, sizeof(value));
	CHECK(reports == 1 && light == 12500 && ssc.motion.sample[LIGHT].v[0] == 0x41480000);
	wanted |= 1u << GYRO;
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 5 && !memcmp(sent + 49, "gyro\020\001\030\001", 8));
	name("gyro", 6);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 6 && !memcmp(sent + 47, freq, sizeof(freq)));
	deliver(6, 1025, single, sizeof(single));
	CHECK(!memcmp(ssc.motion.sample[GYRO].v, a->v, sizeof(a->v)) && ssc.motion.sample[GYRO].accuracy == -1);
	wanted &= ~(1u << GYRO);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 7 && sent_size == 45 && sent[33] == 10 && !sent[34]);
	deliver(6, 1025, single, sizeof(single));
	CHECK(!(ssc.motion.streaming & 1u << GYRO) && ssc.ring.count[GYRO] == 1);
	hakios_ssc_slpi_close();
}

/* A program that fuses wants the accelerometer 100 and the gyroscope 200 times a second, and takes each sample for that long:
 * a stream that runs is asked for again at the new rate, and back at 50 Hz when nobody wants more. */
static void
faster(void)
{
	const uint8_t hz50[] = { 13, 0, 0, 0x48, 0x42 }, hz100[] = { 13, 0, 0, 0xc8, 0x42 }, hz200[] = { 13, 0, 0, 0x48, 0x43 };
	int value = 100 | 200 << 8;
	struct sysctl_req req = { .newptr = &value, .newlen = sizeof(value) };

	inline_reply = true;
	wanted = 1u << ACCEL | 1u << GYRO;
	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_GIVE) == 0);
	CHECK(hakios_ssc_slpi_tick() == 0);
	name("accel", 5);
	CHECK(hakios_ssc_slpi_tick() == 0 && !memcmp(sent + 47, hz50, sizeof(hz50)));
	CHECK(hakios_ssc_slpi_tick() == 0);
	name("gyro", 6);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 4 && !memcmp(sent + 47, hz50, sizeof(hz50)));
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 4);
	CHECK(sysctl_sensors_hz(NULL, NULL, 0, &req) == 0);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 5 && sent[15] == 5 && !memcmp(sent + 47, hz100, sizeof(hz100)));
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 6 && sent[15] == 6 && !memcmp(sent + 47, hz200, sizeof(hz200)));
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 6 && hub.enabled == (1u << ACCEL | 1u << GYRO));
	value = 0;
	inline_reply = false;
	CHECK(sysctl_sensors_hz(NULL, NULL, 0, &req) == 0);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 7 && !memcmp(sent + 47, hz50, sizeof(hz50)));
	answer(1, 0);                                         /* refused: as fast as before, and asked again later */
	CHECK(hub.enabled & 1u << ACCEL);
	inline_reply = true;
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 8 && sent[15] == 6);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 8);
	hub.sensor[ACCEL].retry = 0;
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 9 && sent[15] == 5 && !memcmp(sent + 47, hz50, sizeof(hz50)));
	for (unsigned i = 0; i < 3; i++) {
		const int odd[] = { 201, 60 << 8, 1 << 16 };
		value = odd[i];
		CHECK(sysctl_sensors_hz(NULL, NULL, 0, &req) == EINVAL);
	}
	value = 100;
	hakios_ssc_slpi_close();
	boot_args = "motion_rate=0";
	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_GIVE) == 0);
	CHECK(sysctl_sensors_hz(NULL, NULL, 0, &req) == ENOTSUP);
	hakios_ssc_slpi_close();
}

/* When a sample was taken is the hub's word, put on our clock by the quickest of them; how long the message took is no part of it. */
static void
hub_clock(void)
{
	struct hub_clock c = { 0 };

	CHECK(hub_clock_at(&c, 1000, 5000) == 5000);
	CHECK(hub_clock_at(&c, 1100, 5230) == 5100);          /* 130 late */
	CHECK(hub_clock_at(&c, 1200, 5190) == 5190);          /* quicker than the first: that is the lag now */
	CHECK(hub_clock_at(&c, 1300, 5400) == 5290);
	CHECK(hub_clock_at(&c, 1310, 5300) == 5300 && hub_clock_at(&c, 1311, 5301) == 5301);
	CHECK(hub_clock_at(&c, 7, 9000000) == 9000000);       /* the hub began again */
	CHECK(hub_clock_at(&c, 107, 9000100) == 9000100);

	/* iOS counts 24 MHz, the hub 19.2: ten minutes of samples 9.8 ms apart, each up to 2 ms under way, keep their distances */
	memset(&c, 0, sizeof(c));
	CHECK(hub_ticks(19200000) == 24000000 && hub_ticks(7) == 8);
	uint64_t first = 0, before = 0, wrong = 0;
	for (uint64_t i = 1; i <= 61000; i++) {
		uint64_t taken = i * 188160, now = 5000000 + taken * 5 / 4 + i * 7919 % 48 * 1000;
		uint64_t time = hub_clock_at(&c, hub_ticks(taken), now);

		wrong += time > now || now - time > 48000 || (i > 1000 && (time - before < 235199 || time - before > 235201));
		if (i == 1000) first = time;
		before = time;
	}
	CHECK(wrong == 0 && before - first == 60000ull * 235200);
}

/* The system asks for the compass once a client sets a positive report interval. */
static void
compass(void)
{
	const uint8_t xyz[] = { 10, 12, 0, 0, 0x80, 0x3f, 0, 0, 0, 0xc0, 0, 0, 0x40, 0x40, 16, 3 };
	const uint8_t freq[] = { 13, 0, 0, 0x48, 0x42 };
	const unsigned mag = HAKIOS_MOTION_MAG, bit = 1u << mag;
	struct hakios_motion_ring ring;
	struct sysctl_req req = { .oldptr = &ring, .oldlen = sizeof(ring) };

	inline_reply = true;
	wanted = bit;
	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_GIVE) == 0);
	CHECK(hakios_ssc_slpi_tick() == 0 && !sends);       /* unchanged unless opted in */
	hakios_ssc_slpi_close();

	boot_args = "slpi_mag=1";
	wanted = 1u << HAKIOS_MOTION_STEPS | 1u << HAKIOS_MOTION_PICKUP;
	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_GIVE) == 0);
	CHECK(hakios_ssc_slpi_tick() == 0 && !sends);
	wanted |= bit;
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 1 && !memcmp(sent + 49, "mag\020\001\030\001", 7));
	name("mag", 9);
	CHECK(ssc.motion.found == bit && !ssc.motion.streaming);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 2 && sent[15] == 9 && !memcmp(sent + 47, freq, sizeof(freq)));
	deliver(9, 768, freq, sizeof(freq));
	deliver(9, 1025, freq, sizeof(freq));                 /* no one-axis compass */
	CHECK(!ssc.ring.count[mag]);
	deliver(9, 1025, xyz, sizeof(xyz));
	CHECK(ssc.motion.streaming == bit && ssc.motion.rate[mag] == 0x42480000 && !reports);
	CHECK(sysctl_motion_ring(NULL, NULL, 0, &req) == 0);
	CHECK(ring.count[mag] == 1 && !memcmp(ring.sample[mag][0].v, xyz + 2, 12));
	CHECK(ssc.motion.sample[mag].accuracy == 3);
	wanted &= ~bit;
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 3 && sent[15] == 9 && sent[33] == 10);
	deliver(9, 1025, xyz, sizeof(xyz));                   /* delayed sample after disable */
	CHECK(!ssc.motion.streaming && !ssc.motion.rate[mag] && ssc.ring.count[mag] == 1);
	wanted |= bit;
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 4 && hub.enabled == bit);
	hakios_ssc_slpi_close();

	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_TRY) == 0);
	for (unsigned i = 0; i < 4; i++) CHECK(hakios_ssc_slpi_tick() == 0);
	CHECK(sends == 7 && !(hub.subscribed & bit));         /* step 7 still tries just three sensors */
	hakios_ssc_slpi_close();
}

static void
bad_frames(void)
{
	const uint8_t valid[] = { 13, 0, 0, 0x80, 0x3f };
	const uint8_t broken[] = { 10, 5, 0, 0, 0x80, 0x3f, 0 };
	const uint8_t tiny[] = { 13, 0, 0, 0, 1 }, infinity[] = { 13, 0, 0, 0x80, 0x7f };
	uint8_t reply[] = { 2, 1, 0, 0x20, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0 };
	size_t n;

	wanted = 1u << LIGHT;
	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_GIVE) == 0);
	CHECK(hakios_ssc_slpi_tick() == 0);
	name("ambient_light", 3);
	CHECK(ssc.motion.found == 0);
	for (size_t i = 0; i < sizeof(reply); i++) receive(NULL, 5, 8, reply, i);
	receive(NULL, 6, 8, reply, sizeof(reply));
	receive(NULL, 5, 9, reply, sizeof(reply));
	reply[1]++;
	receive(NULL, 5, 8, reply, sizeof(reply));
	reply[1]--;
	reply[8]++;
	receive(NULL, 5, 8, reply, sizeof(reply));
	CHECK(!hub.subscribed && hub.pending == 512 && !ssc.motion.found);
	answer(0, 0);
	CHECK(ssc.motion.found == 1u << LIGHT && hakios_ssc_slpi_tick() == 0);
	deliver(3, 1025, valid, sizeof(valid));
	answer(0, 1);
	CHECK(!hub.enabled && !reports && !ssc.motion.streaming);
	hub.sensor[LIGHT].retry = 0;
	CHECK(hakios_ssc_slpi_tick() == 0);
	answer(0, 0);
	name("accel", 5);
	CHECK(ssc.motion.found == 1u << LIGHT);
	deliver(4, 1025, valid, sizeof(valid));
	deliver(3, 1025, broken, sizeof(broken));
	deliver(3, 1025, infinity, sizeof(infinity));
	n = event(3, 1025, valid, sizeof(valid));
	for (size_t i = 0; i < n; i++) receive(NULL, 5, 8, packet, i);
	const unsigned offsets[] = { 5, 10, 19, 21, 24, 25, 35, 44, 45, 50, 60 };
	for (unsigned j = 0; j < sizeof(offsets) / sizeof(offsets[0]); j++) {
		packet[offsets[j]]++;
		receive(NULL, 5, 8, packet, n);
		packet[offsets[j]]--;
	}
	CHECK(!reports && !ssc.ring.count[LIGHT] && !ssc.motion.streaming);
	deliver(3, 1025, tiny, sizeof(tiny));
	CHECK(reports == 1 && light == 0);
	deliver(3, 1025, valid, sizeof(valid));
	CHECK(reports == 2 && light == 1000);
	server(NULL, false, 400, 1, 0, 9, 8);
	CHECK(ssc.motion.streaming == 1u << LIGHT);
	server(NULL, false, 400, 1, 0, 5, 8);
	deliver(3, 1025, valid, sizeof(valid));
	CHECK(!ssc.motion.found && !ssc.motion.streaming && !ssc.ring.count[LIGHT] && reports == 2);
	server(NULL, true, 400, 1, 0, 5, 8);
	CHECK(hakios_ssc_slpi_tick() == 0 && hub.pending == 512 && sent[1] == 4);
	hakios_ssc_slpi_close();
}

/* One jumbo datagram with two samples and the source field last. */
static void
batch(void)
{
	const uint8_t v[] = { 10, 12, 0, 0, 0x80, 0x3f, 0, 0, 0, 0xc0, 0, 0, 0x40, 0x40 };
	uint8_t id[20];
	size_t n, record;

	wanted = 1u << GYRO;
	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_GIVE) == 0);
	server(NULL, false, 400, 1, 0, 5, 8);
	server(NULL, true, 401, 1, 0, 5, 8);
	CHECK(hakios_ssc_slpi_tick() == 0 && !sends);
	server(NULL, true, 400, 2, 3, 5, 8);
	inline_reply = true;
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 1);
	name("gyro", 6);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 2);
	n = event(6, 1025, v, sizeof(v));
	record = n - 43;
	memcpy(id, packet + 23, sizeof(id));
	memmove(packet + 23, packet + 43, record);
	memcpy(packet + 23 + record, packet + 23, record);
	packet[23 + record + 8] = 7;
	memcpy(packet + 23 + 2 * record, id, sizeof(id));
	packet[5] += record;
	packet[19] += record;
	packet[21] += record;
	receive(NULL, 5, 8, packet, n + record);
	CHECK(ssc.ring.count[GYRO] == 2 && ssc.motion.sample[GYRO].hub_time == 0x0100000000000007ull);
	packet[n + record] = 0;
	packet[5]++;
	packet[19]++;
	packet[21]++;
	receive(NULL, 5, 8, packet, n + record + 1);
	CHECK(ssc.ring.count[GYRO] == 2);
	hakios_ssc_slpi_close();
}

/* Only looked for: every sensor above is asked after, one at a time, and none is started or shown. */
static void
look_only(void)
{
	static const char *const types[] = { "ambient_light", "accel", "gyro", "mag", "proximity", "pedometer", "pickup" };
	struct hakios_motion m;

	wanted = 1u << ACCEL;
	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_LOOK) == 0);
	inline_reply = true;
	for (unsigned i = 0; i < 7; i++) {
		CHECK(hakios_ssc_slpi_tick() == 0 && sends == i + 1);
		CHECK(!memcmp(sent + 49, types[i], strlen(types[i])));
		name(types[i], i % 2 ? 0 : 3 + i);
	}
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 7);
	hakios_ssc_slpi_read(&m);
	CHECK(m.found == (1u << LIGHT | 1u << GYRO | 1u << HAKIOS_MOTION_PROXIMITY | 1u << HAKIOS_MOTION_PICKUP) && !m.streaming);
	CHECK(slpi_private());
	hakios_ssc_slpi_close();
	CHECK(!slpi_private() && opens == closes);
}

/* For the caller alone: the three stream whatever the system wants, and neither the sysctls nor the brightness has them. */
static void
try_alone(void)
{
	const uint8_t value[] = { 10, 4, 0, 0, 0x48, 0x41 }, accel[] = { 13, 0, 0, 0x80, 0x3f, 13, 0, 0, 0, 0xc0, 13, 0, 0, 0x40, 0x40 };
	struct sysctl_req req = { 0 };
	struct hakios_motion m, shown;
	static struct hakios_motion_ring ring;

	wanted = 0;
	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_TRY) == 0);
	inline_reply = true;
	CHECK(hakios_ssc_slpi_tick() == 0);
	name("ambient_light", 7);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 2 && sent[33] == 2 && sent[34] == 2);
	CHECK(hakios_ssc_slpi_tick() == 0);
	name("accel", 5);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 4 && sent[33] == 1 && sent[34] == 2);
	deliver(7, 1025, value, sizeof(value));
	deliver(5, 1025, accel, sizeof(accel));
	hakios_ssc_slpi_read(&m);
	CHECK(m.sample[LIGHT].count == 1 && m.sample[ACCEL].count == 1 && m.streaming == (1u << LIGHT | 1u << ACCEL));
	CHECK(reports == 0);
	memset(&shown, 0xee, sizeof(shown));
	req.oldptr = &shown;
	req.oldlen = sizeof(shown);
	CHECK(sysctl_motion(NULL, NULL, 0, &req) == 0);
	CHECK(shown.version == HAKIOS_MOTION_VERSION && !shown.found && !shown.streaming && !shown.sample[ACCEL].count && !shown.sample[ACCEL].v[0]);
	memset(&ring, 0xee, sizeof(ring));
	req = (struct sysctl_req){ .oldptr = &ring, .oldlen = sizeof(ring) };
	CHECK(sysctl_motion_ring(NULL, NULL, 0, &req) == 0 && ring.version == HAKIOS_MOTION_VERSION && !ring.count[ACCEL] && !ring.sample[ACCEL][0].v[0]);
	hakios_ssc_slpi_say("now");
	CHECK(logged("accelerometer 1.000 -2.000 3.000 m/s2 (1)") && logged("light 12.500 lux (1)"));
	hakios_ssc_slpi_close();
}

/* A sensor the hub has not got yet is asked for again: the next type's question took its updates away. */
static void
asked_again(void)
{
	wanted = 1u << LIGHT | 1u << ACCEL;
	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_GIVE) == 0);
	inline_reply = true;
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 1);       /* the light: taken, and not named */
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 2);       /* the accelerometer does not wait for it */
	name("accel", 5);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 3 && ssc.motion.found == 1u << ACCEL);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 3);       /* not at once */
	hub.sensor[LIGHT].retry = 1;                            /* later */
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 4 && sent[15] == 0xab && sent[33] == 0 && sent[34] == 2);
	name("ambient_light", 7);
	CHECK(hakios_ssc_slpi_tick() == 0 && sends == 5 && sent[15] == 7);
	CHECK(ssc.motion.found == (1u << LIGHT | 1u << ACCEL) && hub.enabled == (1u << LIGHT | 1u << ACCEL));
	hakios_ssc_slpi_close();
}

/* A hub that answers with the client number 0 has not told one: its reports, under another, are taken. */
static void
no_client_number(void)
{
	const uint8_t value[] = { 10, 4, 0, 0, 0x48, 0x41 };
	uint8_t reply[] = { 2, 1, 0, 0x20, 0, 18, 0, 2, 4, 0, 0, 0, 0, 0, 0x10, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

	wanted = 1u << LIGHT;
	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_GIVE) == 0);
	CHECK(hakios_ssc_slpi_tick() == 0);
	receive(NULL, 5, 8, reply, sizeof(reply));
	CHECK(!hub.pending && !hub.have_client);
	name("ambient_light", 7);               /* (its reports are for client 42) */
	CHECK(ssc.motion.found == 1u << LIGHT && hakios_ssc_slpi_tick() == 0);
	reply[1] = 2;
	receive(NULL, 5, 8, reply, sizeof(reply));
	deliver(7, 1025, value, sizeof(value));
	CHECK(reports == 1 && light == 12500);
	hakios_ssc_slpi_close();
}

static void
ownership(void)
{
	CHECK(hakios_ssc_slpi_tick() == ENXIO);
	CHECK(hakios_ssc_slpi_open(NULL, 1, HAKIOS_SSC_GIVE) == EINVAL && hakios_ssc_slpi_open(&ops, 101, HAKIOS_SSC_GIVE) == EINVAL);
	ssc.runs = true;
	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_GIVE) == EBUSY && !opens);
	ssc.runs = false;
	ssc.port = &endpoint;
	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_GIVE) == EBUSY && !opens);
	ssc.port = NULL;
	lookup_error = EIO;
	CHECK(hakios_ssc_slpi_open(&ops, 1, HAKIOS_SSC_GIVE) == EIO && closes == 1 && !endpoint.live);
	lookup_error = 0;
	CHECK(hakios_ssc_slpi_open(&ops, 1, HAKIOS_SSC_GIVE) == 0);
	CHECK(hakios_ssc_slpi_open(&ops, 2, HAKIOS_SSC_GIVE) == EBUSY && slpi.light_hz == 1 && opens == 2);
	boot_args = "sensors=1";
	hakios_ssc_dsp_up(&ops);
	hakios_ssc_dsp_down();
	CHECK(!ssc.runs && !ssc.port && endpoint.live && opens == 2 && closes == 1);
	wanted = 1u << ACCEL;
	send_error = EIO;
	CHECK(hakios_ssc_slpi_tick() == EIO && !hub.pending && !hub.enabled);
	send_error = 0;
	hub.sensor[ACCEL].retry = 0;
	CHECK(hakios_ssc_slpi_tick() == 0 && hub.pending == 512);
	hub.deadline = 0;
	CHECK(hakios_ssc_slpi_tick() == ETIMEDOUT && !hub.pending);
	answer(0, 0);
	CHECK(!hub.subscribed);
	hub.sensor[ACCEL].retry = 0;
	CHECK(hakios_ssc_slpi_tick() == 0);
	name("accel", 5);
	answer(1, 0);
	CHECK(!ssc.motion.found && !hub.subscribed && !hub.enabled && !hub.sensor[ACCEL].low);
	hakios_ssc_slpi_close();
	hakios_ssc_slpi_close();
	CHECK(opens == closes && !endpoint.live);
	CHECK(hakios_ssc_slpi_open(&ops, 0, HAKIOS_SSC_GIVE) == 0);
	CHECK(hakios_ssc_slpi_tick() == 0 && hub.pending == 512);
	hakios_ssc_slpi_close();
	CHECK(opens == closes && !endpoint.live && !hub.pending);
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "wire_format", wire_format }, { "streams", streams }, { "compass", compass }, { "faster", faster }, { "hub_clock", hub_clock }, { "bad_frames", bad_frames },
		{ "batch", batch }, { "ownership", ownership }, { "look_only", look_only }, { "try_alone", try_alone },
		{ "asked_again", asked_again }, { "no_client_number", no_client_number },
	};

	if (argc < 2) {
		for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) printf("%s\n", scenarios[i].name);
		return 0;
	}
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (!strcmp(argv[1], scenarios[i].name)) {
			scenarios[i].run();
			fprintf(stderr, "%-16s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}
