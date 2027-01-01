/*
 * The phone's sensors, from Qualcomm's sensor hub (SSC, "Snapdragon Sensor Core"): boot-arg sensors=1, with the
 * audio DSP up (adsp=1), on whose router the hub is QMI service 400. The hub knows them once its sensors' domain has
 * read its registry from us (board/fastrpc.c). On K40 the caller supplies the SLPI router instead. The SLPI
 * client below runs only when explicitly opened and polled.
 *
 * On redwood the accelerometer and gyroscope (Bosch BMI3x0), the magnetometer and the rest hang on a bus
 * of the DSP's own; the application processor reaches them only through the hub, as Android does (sensors.ssc.so).
 * The hub speaks QMI with one request and two indications (libqmi's description of the service: data/
 * qmi-service-ssc.json):
 *   Control 0x20      in:  0x01 the request, bytes with a 16-bit count; 0x10 the report type (1: large)
 *                     out: the result (0x02), the client id (0x10), the hub's answer (0x11)
 *   Report 0x21/0x22  0x01 the client id; 0x02 the events, bytes with a 16-bit count
 * and what travels in those bytes is protobuf (proto2) of the hub's own (the shapes as the open libssc has them,
 * data/ssc-*.proto, under its names):
 *   request   1 the sensor's id {1 low, 2 high: fixed64}, 2 the message id (fixed32), 3 who asks {1 processor:
 *             1 = the application processor, 2 suspend mode: 0 = wake it}, 4 the body {2 the message's own bytes}
 *   events    1 the sensor's id, 2 each event {1 message id (fixed32), 2 the hub's time (fixed64), 3 its bytes}
 * A sensor is found by its data type ("accel", "gyro", "mag") from the hub's lookup sensor, whose id is fixed
 * (0xabab...ab twice): message 512 {1 the type, 2 default only, 3 updates}, answered by event 768
 * {1 the type, 2 the ids}. Its attributes: message 1, answered by event 128 {1 each: {1 id, 2 values {1 each: {2 a
 * string, 3 a float, 4 an integer, 5 a boolean}}}}. A stream: message 513 {1 the rate, Hz, float}, answered by event
 * 768 {1 the rate it runs at, 5 the mode} and then event 1025 for every sample {1 each value (float), 2 accuracy}.
 * A sensor that reports on change (the light sensor, the proximity sensor: their attribute 16, stream type, is 1) is
 * started by message 514 with no body; the proximity sensor's events are 769 {1 near (1) or far (0), 2 its raw
 * reading}, or on Xiaomi's phones 1025 {1 bytes: floats, the first 1.0 near and 0.0 far, the second its reading}.
 * Message 10 stops what this client asked of a sensor.
 *
 * Nothing here is in floating point (the kernel is built without it): rates go out as their IEEE bits, values are
 * kept as their bits (sys/board/motion.h), and printed through integers.
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/board/motion.h>
#include <sys/board/qrtr.h>

extern kern_return_t thread_terminate(thread_t thread);
/* the panel's automatic brightness (board/backlight.c): the light sensor's every reading goes there */
extern void hakios_als_report(uint32_t millilux, const char *source);

#define QMI_SSC                 400u
#define SSC_CONTROL             0x20u
#define SSC_REPORT_SMALL        0x21u
#define SSC_REPORT_LARGE        0x22u

#define SSC_LOOKUP_ID           0xababababababababull   /* the lookup sensor's id, low and high alike */
#define MSG_ATTRIBUTES          1u
#define MSG_LOOKUP              512u
#define MSG_STREAM              513u
#define MSG_DISABLE             10u
#define MSG_ON_CHANGE           514u
#define EVENT_ATTRIBUTES        128u
#define EVENT_LOOKUP            768u            /* from the lookup sensor */
#define EVENT_CONFIG            768u            /* from a sensor: the stream as it runs */
#define EVENT_SAMPLE            1025u
#define EVENT_PROXIMITY         769u

#define RATE_50_HZ              0x42480000u     /* 50.0f */

static LCK_GRP_DECLARE(ssc_lock_group, "hakios-ssc");
/* Open, poll and close are serialized. QRTR callbacks use ssc_lock only, including synchronous replies. */
static LCK_MTX_DECLARE(ssc_owner, &ssc_lock_group);
static LCK_MTX_DECLARE(ssc_lock, &ssc_lock_group);       /* what the receive side writes and the rest reads */

static const struct {
	const char *type;               /* the hub's data type */
	const char *name;               /* ours, for the log */
	bool on_change;                 /* reports when its value changes (514), not at a rate (513) */
} kinds[HAKIOS_MOTION_SENSORS] = {
	[HAKIOS_MOTION_ACCEL] = { "accel", "accelerometer", false },
	[HAKIOS_MOTION_GYRO] = { "gyro", "gyroscope", false },
	[HAKIOS_MOTION_MAG] = { "mag", "magnetometer", false },
	[HAKIOS_MOTION_LIGHT] = { "ambient_light", "light sensor", true },
	[HAKIOS_MOTION_PROXIMITY] = { "proximity", "proximity sensor", true },
	[HAKIOS_MOTION_STEPS] = { "pedometer", "step counter", true },
	[HAKIOS_MOTION_PICKUP] = { "pickup", "pick-up gesture", true },
};

/* what streams: the sensors' users say (kern.hakios.sensors_wanted); the orientation and the brightness at the start */
static volatile uint32_t wanted = 1u << HAKIOS_MOTION_ACCEL | 1u << HAKIOS_MOTION_LIGHT | 1u << HAKIOS_MOTION_STEPS |
    1u << HAKIOS_MOTION_PICKUP;
static uint32_t active;                 /* what streams now (follow_wanted()); a single-shot sensor's bit is cleared when it fires */
static uint32_t single_shot;            /* the sensors whose stream type (attribute 16) is 2: one event, then off */

static struct {
	const struct hakios_qrtr_ops *transport;
	struct hakios_qrtr_port *port;
	uint32_t node, peer;            /* the hub's node and port; peer 0: not there */
	uint16_t transaction;
	volatile bool wanted, runs;
	uint32_t answers, refusals, reports, events, bad;
	struct {
		uint64_t low, high;
		bool found;             /* its id is known */
		uint32_t lookups;       /* answers to its lookup */
		bool told;              /* its attributes were said */
		uint32_t raw_said;      /* its unknown events said in full so far */
		char name[40], vendor[40];
	} sensor[HAKIOS_MOTION_SENSORS];
	struct hakios_motion motion;
	struct hakios_motion_ring ring;
} ssc;

static void say_raw(unsigned s, uint32_t message, const uint8_t *data, size_t length);

/* The hub's stamps count 19.2 MHz, whatever our own clock is told to count: iOS is given 24 MHz (platform: hakios_timebase_24). */
static uint64_t
hub_ticks(uint64_t hub_time)
{
	uint64_t ticks;

	nanoseconds_to_absolutetime(hub_time / 12 * 625 + hub_time % 12 * 625 / 12, &ticks);
	return ticks;
}

/* The hub stamps a sample when it was taken; a message takes its time, now more, now less. The quickest so far says how far
 * its clock and ours are apart. 200 ms late: the hub began again. HUB_TIME in our ticks. */
struct hub_clock {
	uint64_t apart, last;
	bool known;
};

static uint64_t
hub_clock_at(struct hub_clock *c, uint64_t hub_time, uint64_t now)
{
	static uint64_t hub_late;       /* (200 ms in our ticks) */
	uint64_t apart = now - hub_time, time;

	if (hub_late == 0) {
		nanoseconds_to_absolutetime(200000000, &hub_late);
	}
	if (!c->known || (int64_t)(apart - c->apart) < 0 || apart - c->apart > hub_late) {
		c->apart = apart;
		c->known = true;
	}
	time = hub_time + c->apart;
	if (time <= c->last && c->last < now) {
		time = c->last + 1;             /* (never back) */
	}
	c->last = time;
	return time;
}

/* A sample into the latest and into the ring. With ssc_lock held. */
static uint32_t
keep_sample_at(unsigned s, uint64_t hub_time, uint64_t now, const uint32_t v[3], int32_t accuracy)
{
	uint32_t count = ++ssc.motion.sample[s].count, at = (count - 1) % HAKIOS_MOTION_RING;

	ssc.motion.sample[s].time = now;
	ssc.motion.sample[s].hub_time = hub_time;
	memcpy(ssc.motion.sample[s].v, v, sizeof(ssc.motion.sample[s].v));
	ssc.motion.sample[s].accuracy = accuracy;
	ssc.ring.count[s] = count;
	ssc.ring.sample[s][at].time = now;
	memcpy(ssc.ring.sample[s][at].v, v, sizeof(ssc.ring.sample[s][at].v));
	ssc.ring.sample[s][at].accuracy = accuracy;
	return count;
}

static uint32_t
keep_sample(unsigned s, uint64_t hub_time, const uint32_t v[3], int32_t accuracy)
{
	return keep_sample_at(s, hub_time, mach_absolute_time(), v, accuracy);
}

/* A line to the loader's log (what the run's log keeps) and to the kernel's own. */
extern void loader_log_putc(char c);
static LCK_MTX_DECLARE(tell_lock, &ssc_lock_group);
static int tell(const char *format, ...) __printflike(1, 2);

static int
tell(const char *format, ...)
{
	char line[400];
	va_list list;
	int length;

	va_start(list, format);
	length = vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	lck_mtx_lock(&tell_lock);
	for (const char *c = line; *c != 0; c++) {
		loader_log_putc(*c);
	}
	printf("%s", line);
	lck_mtx_unlock(&tell_lock);
	return length;
}

static void
sleep_ms(uint32_t ms)
{
	delay_for_interval(ms, NSEC_PER_MSEC);
}

static uint64_t
now_ns(void)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

static long long
magnitude(long long v)
{
	return v < 0 ? -v : v;
}

/* A float's bits as thousandths, through integers: what printf can say (|value| below 2^31 / 1000). */
static long long
milli(uint32_t bits)
{
	int exponent = (int)((bits >> 23) & 0xff) - 127;
	uint64_t mantissa = (bits & 0x7fffff) | 0x800000;
	long long value;

	if (exponent < -40) {      /* smaller values would shift right by at least 64 */
		return 0;
	}
	if (exponent > 30) {
		value = 2147483647;
	} else {
		/* value = mantissa * 2^(exponent - 23); times 1000 */
		int shift = exponent - 23;

		value = (long long)(shift >= 0 ? (mantissa * 1000) << shift : (mantissa * 1000) >> -shift);
	}
	return (bits & 0x80000000u) ? -value : value;
}

static const char *
sign_of(long long v)
{
	return v < 0 ? "-" : "";
}

#define MILLI(bits) sign_of(milli(bits)), (magnitude(milli(bits)) / 1000), (int)(magnitude(milli(bits)) % 1000)

/* ---- protobuf, as much of it as the hub's messages use ------------------------------------------------- */

struct pb {
	uint8_t *at;
	size_t room, length;
	bool overflow;
};

static void
pb_byte(struct pb *p, uint8_t b)
{
	if (p->length < p->room) {
		p->at[p->length++] = b;
	} else {
		p->overflow = true;
	}
}

static void
pb_varint(struct pb *p, uint64_t v)
{
	do {
		pb_byte(p, (uint8_t)((v & 0x7f) | (v > 0x7f ? 0x80 : 0)));
		v >>= 7;
	} while (v != 0);
}

static void
pb_tag(struct pb *p, unsigned field, unsigned wire)
{
	pb_varint(p, (uint64_t)field << 3 | wire);
}

static void
pb_fixed(struct pb *p, unsigned field, uint64_t v, unsigned bytes)
{
	pb_tag(p, field, bytes == 8 ? 1 : 5);
	for (unsigned i = 0; i < bytes; i++) {
		pb_byte(p, (uint8_t)(v >> (8 * i)));
	}
}

static void
pb_bytes(struct pb *p, unsigned field, const void *data, size_t n)
{
	pb_tag(p, field, 2);
	pb_varint(p, n);
	for (size_t i = 0; i < n; i++) {
		pb_byte(p, ((const uint8_t *)data)[i]);
	}
}

struct pr {
	const uint8_t *at, *end;
};

static bool
pr_varint(struct pr *r, uint64_t *v)
{
	*v = 0;
	for (unsigned shift = 0; shift < 64 && r->at < r->end; shift += 7) {
		uint8_t b = *r->at++;

		if (shift == 63 && b > 1) {
			return false;
		}
		*v |= (uint64_t)(b & 0x7f) << shift;
		if ((b & 0x80) == 0) {
			return true;
		}
	}
	return false;
}

/* The next field: its number and wire type, and its value (0, 1, 5) or its bytes (2). False at the end, or if broken. */
static bool
pr_field(struct pr *r, unsigned *field, unsigned *wire, uint64_t *value, const uint8_t **data, size_t *length)
{
	uint64_t key;

	if (r->at >= r->end || !pr_varint(r, &key) || key < 8 || key > UINT32_MAX) {
		return false;
	}
	*field = (unsigned)(key >> 3);
	*wire = (unsigned)(key & 7);
	*value = 0;
	*data = NULL;
	*length = 0;
	switch (*wire) {
	case 0:
		return pr_varint(r, value);
	case 1:
	case 5: {
		unsigned bytes = *wire == 1 ? 8 : 4;

		if ((size_t)(r->end - r->at) < bytes) {
			return false;
		}
		for (unsigned i = 0; i < bytes; i++) {
			*value |= (uint64_t)r->at[i] << (8 * i);
		}
		r->at += bytes;
		return true;
	}
	case 2:
		if (!pr_varint(r, value) || *value > (uint64_t)(r->end - r->at)) {
			return false;
		}
		*data = r->at;
		*length = (size_t)*value;
		r->at += *length;
		return true;
	default:
		return false;
	}
}

/* An id message {1 low, 2 high}. */
static bool
pr_id(const uint8_t *data, size_t length, uint64_t *low, uint64_t *high)
{
	struct pr r = { data, data + length };
	unsigned field, wire;
	uint64_t value;
	const uint8_t *bytes;
	size_t n;
	unsigned seen = 0;

	while (r.at < r.end) {
		if (!pr_field(&r, &field, &wire, &value, &bytes, &n) ||
		    ((field == 1 || field == 2) && (wire != 1 || (seen & field)))) {
			return false;
		}
		if (field == 1 && wire == 1) {
			*low = value;
			seen |= 1;
		} else if (field == 2 && wire == 1) {
			*high = value;
			seen |= 2;
		}
	}
	return seen == 3;
}

/* ---- requests ------------------------------------------------------------------------------------------ */

/* One request to the hub: message MESSAGE to the sensor (LOW, HIGH), with BODY's bytes as its own. */
static size_t
ssc_encode(uint8_t frame[224], uint16_t transaction, bool large, uint64_t low, uint64_t high, uint32_t message,
    const uint8_t *body, size_t body_length)
{
	uint8_t id[24], who[8], wrapped[96], request[192];
	struct pb pid = { id, sizeof(id), 0, false }, pwho = { who, sizeof(who), 0, false };
	struct pb pwrapped = { wrapped, sizeof(wrapped), 0, false }, preq = { request, sizeof(request), 0, false };
	size_t n;

	if (body_length > sizeof(wrapped) || (body_length && !body)) {
		return 0;
	}
	pb_fixed(&pid, 1, low, 8);
	pb_fixed(&pid, 2, high, 8);
	pb_tag(&pwho, 1, 0);
	pb_varint(&pwho, 1);                    /* the application processor */
	pb_tag(&pwho, 2, 0);
	pb_varint(&pwho, 0);                    /* wake it for these */
	if (body_length != 0) {
		pb_bytes(&pwrapped, 2, body, body_length);
	}
	pb_bytes(&preq, 1, id, pid.length);
	pb_fixed(&preq, 2, message, 4);
	pb_bytes(&preq, 3, who, pwho.length);
	pb_bytes(&preq, 4, wrapped, pwrapped.length);
	if (pid.overflow || pwho.overflow || pwrapped.overflow || preq.overflow) {
		return 0;
	}
	/* the QMI frame: header (request, transaction, message, length), the request's bytes (TLV 0x01: a 16-bit count
	 * and the bytes), ADSP also asks for large reports (TLV 0x10) */
	n = 7;
	frame[n++] = 0x01;
	frame[n++] = (uint8_t)(preq.length + 2);
	frame[n++] = (uint8_t)((preq.length + 2) >> 8);
	frame[n++] = (uint8_t)preq.length;
	frame[n++] = (uint8_t)(preq.length >> 8);
	memcpy(frame + n, request, preq.length);
	n += preq.length;
	if (large) {
		frame[n++] = 0x10;
		frame[n++] = 1;
		frame[n++] = 0;
		frame[n++] = 1;
	}
	frame[0] = 0;
	frame[1] = (uint8_t)transaction;
	frame[2] = (uint8_t)(transaction >> 8);
	frame[3] = (uint8_t)SSC_CONTROL;
	frame[4] = 0;
	frame[5] = (uint8_t)(n - 7);
	frame[6] = (uint8_t)((n - 7) >> 8);
	return n;
}

static int
ssc_request(uint64_t low, uint64_t high, uint32_t message, const uint8_t *body, size_t body_length)
{
	uint8_t frame[224];
	uint16_t tx = ssc.transaction == 0xffff ? 1 : ssc.transaction + 1;
	size_t n;

	if (!ssc.peer) return ENXIO;
	n = ssc_encode(frame, tx, true, low, high, message, body, body_length);
	if (!n) return EMSGSIZE;
	ssc.transaction = tx;
	return ssc.transport->send(ssc.port, ssc.node, ssc.peer, frame, n);
}

/* Ask for sensors of data type TYPE, including updates as they register. */
static int
ask_lookup(const char *type, bool default_only)
{
	uint8_t body[48];
	struct pb p = { body, sizeof(body), 0, false };

	pb_bytes(&p, 1, type, strlen(type));
	pb_tag(&p, 2, 0);
	pb_varint(&p, default_only ? 1 : 0);
	pb_tag(&p, 3, 0);
	pb_varint(&p, 1);                       /* register_updates */
	return p.overflow ? EMSGSIZE : ssc_request(SSC_LOOKUP_ID, SSC_LOOKUP_ID, MSG_LOOKUP, body, p.length);
}

static int
ask_attributes(unsigned s)
{
	uint8_t body[4];
	struct pb p = { body, sizeof(body), 0, false };

	pb_tag(&p, 2, 0);
	pb_varint(&p, 0);                       /* no updates */
	return ssc_request(ssc.sensor[s].low, ssc.sensor[s].high, MSG_ATTRIBUTES, body, p.length);
}

static int
ask_stream(unsigned s, uint32_t rate_bits)
{
	uint8_t body[8];
	struct pb p = { body, sizeof(body), 0, false };

	if (kinds[s].on_change) {
		return ssc_request(ssc.sensor[s].low, ssc.sensor[s].high, MSG_ON_CHANGE, NULL, 0);
	}
	pb_fixed(&p, 1, rate_bits, 4);
	return ssc_request(ssc.sensor[s].low, ssc.sensor[s].high, MSG_STREAM, body, p.length);
}

/* ---- what the hub sends -------------------------------------------------------------------------------- */

/* Which of ours the id is, or -1. */
static int
sensor_of(uint64_t low, uint64_t high)
{
	for (unsigned s = 0; s < HAKIOS_MOTION_SENSORS; s++) {
		if (ssc.sensor[s].found && ssc.sensor[s].low == low && ssc.sensor[s].high == high) {
			return (int)s;
		}
	}
	return -1;
}

/* The lookup's answer {1 the type, 2 the ids}: the first id is the type's sensor. */
static void
lookup_event(const uint8_t *data, size_t length)
{
	struct pr r = { data, data + length };
	unsigned field, wire;
	uint64_t value, low = 0, high = 0;
	const uint8_t *bytes, *type = NULL;
	size_t n, type_length = 0;
	unsigned ids = 0;

	while (pr_field(&r, &field, &wire, &value, &bytes, &n)) {
		if (field == 1 && wire == 2) {
			type = bytes;
			type_length = n;
		} else if (field == 2 && wire == 2 && ids++ == 0) {
			pr_id(bytes, n, &low, &high);
		}
	}
	{
		/* (every answer said once per type and count: the probes of other types as well as ours) */
		static struct { char type[24]; unsigned ids; } said[16];
		char name[24];
		size_t k = type_length < sizeof(name) - 1 ? type_length : sizeof(name) - 1;
		bool known = false;

		memcpy(name, type != NULL ? (const char *)type : "", type != NULL ? k : 0);
		name[type != NULL ? k : 0] = 0;
		for (unsigned i = 0; i < 16; i++) {
			if (said[i].type[0] != 0 && strcmp(said[i].type, name) == 0) {
				known = said[i].ids == ids;
				said[i].ids = ids;
				break;
			}
			if (said[i].type[0] == 0) {
				strlcpy(said[i].type, name, sizeof(said[i].type));
				said[i].ids = ids;
				break;
			}
		}
		if (!known) {
			tell("ssc: lookup \"%s\": %u sensor(s)%s\n", name, ids, ids ? "" : " (none)");
		}
	}
	for (unsigned s = 0; s < HAKIOS_MOTION_SENSORS && type != NULL; s++) {
		if (strlen(kinds[s].type) == type_length && memcmp(kinds[s].type, type, type_length) == 0) {
			ssc.sensor[s].lookups++;
			if (ids != 0 && !ssc.sensor[s].found) {
				ssc.sensor[s].low = low;
				ssc.sensor[s].high = high;
				ssc.sensor[s].found = true;
			}
			if (ids != 0) {
				tell("ssc: the hub's %s (\"%s\"): id %#llx %#llx\n", kinds[s].name, kinds[s].type,
				    (unsigned long long)low, (unsigned long long)high);
			}
		}
	}
}

/* A string attribute's text into TO (NAME and VENDOR are wanted for the log). */
static void
attribute_string(const uint8_t *values, size_t length, char *to, size_t room)
{
	struct pr r = { values, values + length };
	unsigned field, wire;
	uint64_t value;
	const uint8_t *bytes;
	size_t n;

	while (pr_field(&r, &field, &wire, &value, &bytes, &n)) {
		if (field == 1 && wire == 2) {
			struct pr v = { bytes, bytes + n };
			unsigned f, w;
			uint64_t x;
			const uint8_t *b;
			size_t m;

			while (pr_field(&v, &f, &w, &x, &b, &m)) {
				if (f == 2 && w == 2) {
					size_t k = m < room - 1 ? m : room - 1;

					memcpy(to, b, k);
					to[k] = 0;
					return;
				}
			}
		}
	}
}

/* Attributes {1 each: {1 id, 2 values}}: the name and the vendor, said once. */
static void
attributes_event(unsigned s, const uint8_t *data, size_t length)
{
	struct pr r = { data, data + length };
	unsigned field, wire;
	uint64_t value;
	const uint8_t *bytes;
	size_t n, count = 0;

	while (pr_field(&r, &field, &wire, &value, &bytes, &n)) {
		struct pr a;
		unsigned f, w;
		uint64_t x, id = ~0ull;
		const uint8_t *b, *values = NULL;
		size_t m, values_length = 0;

		if (field != 1 || wire != 2) {
			continue;
		}
		count++;
		a = (struct pr){ bytes, bytes + n };
		while (pr_field(&a, &f, &w, &x, &b, &m)) {
			if (f == 1 && w == 0) {
				id = x;
			} else if (f == 2 && w == 2) {
				values = b;
				values_length = m;
			}
		}
		if (id == 16 && values != NULL) {
			/* the stream type: 0 at a rate, 1 on change, 2 one event and off (a gesture) */
			struct pr v = { values, values + values_length };
			unsigned f2, w2;
			uint64_t x2;
			const uint8_t *b2;
			size_t m2;

			while (pr_field(&v, &f2, &w2, &x2, &b2, &m2)) {
				if (f2 == 1 && w2 == 2) {
					struct pr e = { b2, b2 + m2 };
					unsigned f3, w3;
					uint64_t x3;
					const uint8_t *b3;
					size_t m3;

					while (pr_field(&e, &f3, &w3, &x3, &b3, &m3)) {
						if (f3 == 4 && w3 == 1) {
							single_shot = x3 == 2 ? single_shot | 1u << s : single_shot & ~(1u << s);
						}
					}
				}
			}
		}
		if (id == 0 && values != NULL) {
			attribute_string(values, values_length, ssc.sensor[s].name, sizeof(ssc.sensor[s].name));
		} else if (id == 1 && values != NULL) {
			attribute_string(values, values_length, ssc.sensor[s].vendor, sizeof(ssc.sensor[s].vendor));
		}
	}
	if (!ssc.sensor[s].told) {
		ssc.sensor[s].told = true;
		tell("ssc: the %s is \"%s\" of \"%s\" (%zu attributes)\n", kinds[s].name, ssc.sensor[s].name, ssc.sensor[s].vendor, count);
	}
}

/* The stream as it runs {1 the rate, 5 the mode}. */
static void
config_event(unsigned s, const uint8_t *data, size_t length)
{
	struct pr r = { data, data + length };
	unsigned field, wire;
	uint64_t value;
	const uint8_t *bytes;
	size_t n;
	char mode[24] = "";

	while (pr_field(&r, &field, &wire, &value, &bytes, &n)) {
		if (field == 1 && wire == 5) {
			lck_mtx_lock(&ssc_lock);
			ssc.motion.rate[s] = (uint32_t)value;
			ssc.motion.streaming |= 1u << s;
			lck_mtx_unlock(&ssc_lock);
		} else if (field == 5 && wire == 2) {
			size_t k = n < sizeof(mode) - 1 ? n : sizeof(mode) - 1;

			memcpy(mode, bytes, k);
			mode[k] = 0;
		}
	}
	tell("ssc: the %s streams at %s%lld.%03d Hz%s%s\n", kinds[s].name, MILLI(ssc.motion.rate[s]), mode[0] ? ", mode " : "", mode);
}

/* A sample {1 each value: a float, one by one or packed; 2 accuracy}. */
static unsigned
sample_values(const uint8_t *data, size_t length, uint32_t v[3], int32_t *accuracy, bool strict)
{
	struct pr r = { data, data + length };
	unsigned field, wire, k = 0;
	uint64_t value;
	const uint8_t *bytes;
	size_t n;

	while (r.at < r.end) {
		if (!pr_field(&r, &field, &wire, &value, &bytes, &n)) return strict ? 0 : k;
		if (strict && ((field == 1 && wire != 5 && (wire != 2 || n % 4)) || (field == 2 && wire != 0))) return 0;
		if (field == 1 && wire == 5 && k < 3) {
			v[k++] = (uint32_t)value;
		} else if (field == 1 && wire == 2) {
			for (size_t i = 0; i + 4 <= n && k < 3; i += 4) {
				v[k++] = (uint32_t)bytes[i] | (uint32_t)bytes[i + 1] << 8 | (uint32_t)bytes[i + 2] << 16 | (uint32_t)bytes[i + 3] << 24;
			}
		} else if (field == 2 && wire == 0) {
			*accuracy = (int32_t)value;
		}
	}
	return k;
}

static void
sample_event(unsigned s, uint64_t hub_time, const uint8_t *data, size_t length)
{
	uint32_t v[3] = { 0, 0, 0 };
	int32_t accuracy = -1;
	uint32_t count;
	unsigned k = sample_values(data, length, v, &accuracy, false);

	if (s == HAKIOS_MOTION_PROXIMITY && k >= 2) {
		/* (Xiaomi's: the event's bytes are floats, near as 1.0, then its reading: kept as whole numbers) */
		v[0] = milli(v[0]) >= 500 ? 1 : 0;
		v[1] = (uint32_t)(milli(v[1]) / 1000);
	} else if (k < (s == HAKIOS_MOTION_LIGHT || s == HAKIOS_MOTION_STEPS ? 1u : 3u)) {
		say_raw(s, EVENT_SAMPLE, data, length);
		ssc.bad++;
		return;
	}
	lck_mtx_lock(&ssc_lock);
	count = keep_sample(s, hub_time, v, accuracy);
	lck_mtx_unlock(&ssc_lock);
	if (s == HAKIOS_MOTION_LIGHT) {
		long long millilux = milli(v[0]);

		hakios_als_report(millilux < 0 ? 0 : millilux > 0xffffffffll ? 0xffffffffu : (uint32_t)millilux, "stk3a5x");
	}
	if (count <= 2 && s == HAKIOS_MOTION_PROXIMITY) {
		tell("ssc: proximity %u: %s (reading %u)\n", count, v[0] ? "near" : "far", v[1]);
	} else if (count <= 2) {
		tell("ssc: %s sample %u: %s%lld.%03d %s%lld.%03d %s%lld.%03d, accuracy %d (hub time %llu, ours %llu)\n", kinds[s].name, count,
		    MILLI(v[0]), MILLI(v[1]), MILLI(v[2]), accuracy, (unsigned long long)hub_time,
		    (unsigned long long)mach_absolute_time());
	}
}

/* An event said in full, the first few of each sensor's that are not understood (to learn them). */
static void
say_raw(unsigned s, uint32_t message, const uint8_t *data, size_t length)
{
	char hex[3 * 48 + 1];
	size_t n = 0;

	if (ssc.sensor[s].raw_said++ >= 4) {
		return;
	}
	for (size_t i = 0; i < length && i < 48; i++) {
		n += (size_t)snprintf(hex + n, sizeof(hex) - n, "%02x ", data[i]);
	}
	hex[n] = 0;
	tell("ssc: the %s's event %u, %zu bytes: %s\n", kinds[s].name, message, length, hex);
}

/* A gesture's event (the pick-up): one more of them; a single-shot sensor is started again by follow_wanted(). */
static void
gesture_event(unsigned s, uint32_t message, uint64_t hub_time, const uint8_t *data, size_t length)
{
	uint32_t v[3] = { message, 0, 0 }, count;

	say_raw(s, message, data, length);
	lck_mtx_lock(&ssc_lock);
	count = keep_sample(s, hub_time, v, 3);
	if (single_shot & 1u << s) {
		active &= ~(1u << s);
	}
	lck_mtx_unlock(&ssc_lock);
	if (count <= 8) {
		tell("ssc: the %s fired (%u)\n", kinds[s].name, count);
	}
}

/* The proximity sensor's own event {1 near (1) or far (0), 2 its raw reading}. */
static void
proximity_event(uint64_t hub_time, const uint8_t *data, size_t length)
{
	struct pr r = { data, data + length };
	unsigned field, wire;
	uint64_t value;
	const uint8_t *bytes;
	size_t n;
	uint32_t near = 0, raw = 0, count;

	while (pr_field(&r, &field, &wire, &value, &bytes, &n)) {
		if (field == 1 && wire == 0) {
			near = value == 1;
		} else if (field == 2 && wire == 0) {
			raw = (uint32_t)value;
		}
	}
	{
		uint32_t v[3] = { near, raw, 0 };

		lck_mtx_lock(&ssc_lock);
		count = keep_sample(HAKIOS_MOTION_PROXIMITY, hub_time, v, 3);
		lck_mtx_unlock(&ssc_lock);
	}
	if (count <= 4) {
		tell("ssc: proximity %u: %s (reading %u)\n", count, near ? "near" : "far", raw);
	}
}

/* The events of one report {1 the sensor's id, 2 each event {1 message, 2 time, 3 bytes}}. */
static void
report(const uint8_t *data, size_t length)
{
	struct pr r = { data, data + length };
	unsigned field, wire;
	uint64_t value, low = 0, high = 0;
	const uint8_t *bytes;
	size_t n;
	bool have_id = false;

	ssc.reports++;
	while (pr_field(&r, &field, &wire, &value, &bytes, &n)) {
		if (field == 1 && wire == 2) {
			have_id = pr_id(bytes, n, &low, &high);
		} else if (field == 2 && wire == 2 && have_id) {
			struct pr e = { bytes, bytes + n };
			unsigned f, w;
			uint64_t x, message = ~0ull, hub_time = 0;
			const uint8_t *b, *body = NULL;
			size_t m, body_length = 0;
			int s;

			while (pr_field(&e, &f, &w, &x, &b, &m)) {
				if (f == 1 && w == 5) {
					message = x;
				} else if (f == 2 && w == 1) {
					hub_time = x;
				} else if (f == 3 && w == 2) {
					body = b;
					body_length = m;
				}
			}
			ssc.events++;
			if (low == SSC_LOOKUP_ID && high == SSC_LOOKUP_ID && message == EVENT_LOOKUP && body != NULL) {
				lookup_event(body, body_length);
			} else if ((s = sensor_of(low, high)) >= 0 && body != NULL) {
				if (s == HAKIOS_MOTION_PICKUP && message != EVENT_CONFIG && message != EVENT_ATTRIBUTES && message != 1022) {
					gesture_event((unsigned)s, (uint32_t)message, hub_time, body, body_length);
				} else if (message == EVENT_PROXIMITY && s == HAKIOS_MOTION_PROXIMITY) {
					proximity_event(hub_time, body, body_length);
				} else if (message == EVENT_SAMPLE) {
					sample_event((unsigned)s, hub_time, body, body_length);
				} else if (message == EVENT_ATTRIBUTES) {
					attributes_event((unsigned)s, body, body_length);
				} else if (message == EVENT_CONFIG) {
					config_event((unsigned)s, body, body_length);
				} else if (s == HAKIOS_MOTION_STEPS || s == HAKIOS_MOTION_PICKUP) {
					say_raw((unsigned)s, (uint32_t)message, body, body_length);
				} else if (ssc.events <= 200) {
					tell("ssc: the %s says event %llu (%zu bytes)\n", kinds[s].name, (unsigned long long)message, body_length);
				}
			} else if (ssc.events <= 200) {
				tell("ssc: event %llu of sensor %#llx %#llx (%zu bytes): not one of ours\n", (unsigned long long)message,
				    (unsigned long long)low, (unsigned long long)high, body_length);
			}
		}
	}
}

/* A QMI frame from the hub: an answer to a request, or a report. From the DSP link's thread. */
static void
ssc_receive(__unused void *context, __unused uint32_t node, __unused uint32_t port, const void *data, size_t length)
{
	const uint8_t *frame = data;
	size_t at = 7, end;
	uint16_t message, result = 0, error = 0;
	uint32_t answer = 0;
	bool answered = false;

	if (length < 7) {
		return;
	}
	message = (uint16_t)(frame[3] | frame[4] << 8);
	end = 7 + (size_t)(frame[5] | frame[6] << 8);
	end = end < length ? end : length;
	while (at + 3 <= end) {
		uint8_t type = frame[at];
		size_t size = (size_t)(frame[at + 1] | frame[at + 2] << 8);
		const uint8_t *value = frame + at + 3;

		if (at + 3 + size > end) {
			break;
		}
		if (frame[0] == 2 && type == 0x02 && size >= 4) {
			result = (uint16_t)(value[0] | value[1] << 8);
			error = (uint16_t)(value[2] | value[3] << 8);
			answered = true;
		} else if (frame[0] == 2 && type == 0x11 && size >= 4) {
			answer = (uint32_t)value[0] | (uint32_t)value[1] << 8 | (uint32_t)value[2] << 16 | (uint32_t)value[3] << 24;
		} else if (frame[0] == 4 && type == 0x02 && size >= 2) {
			size_t n = (size_t)(value[0] | value[1] << 8);

			if (n + 2 <= size && (message == SSC_REPORT_SMALL || message == SSC_REPORT_LARGE)) {
				report(value + 2, n);
			}
		}
		at += 3 + size;
	}
	if (answered) {
		ssc.answers++;
		if (result != 0 || answer != 0) {
			ssc.refusals++;
			if (ssc.refusals <= 16) {
				tell("ssc: the hub refused a request: result %u, error %u, its answer %u\n", result, error, answer);
			}
		}
	}
}

static void
ssc_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance,
    uint32_t node, uint32_t port)
{
	if (service != QMI_SSC) {
		return;
	}
	if (arrived && ssc.peer == 0) {
		ssc.node = node;
		ssc.peer = port;
		tell("ssc: the sensor hub is there (node %u port %u)\n", node, port);
	} else if (!arrived && node == ssc.node && port == ssc.peer) {
		ssc.peer = 0;
		lck_mtx_lock(&ssc_lock);
		ssc.motion.streaming = 0;
		lck_mtx_unlock(&ssc_lock);
		tell("ssc: the sensor hub has gone\n");
	}
}

/* ---- the thread: the hub found, the sensors found and started, a word on them now and then ------------- */

static void
say_state(const char *when)
{
	struct hakios_motion m;

	lck_mtx_lock(&ssc_lock);
	m = ssc.motion;
	lck_mtx_unlock(&ssc_lock);
	tell("ssc: %s: streaming %#x of %#x (wanted %#x); accelerometer %u (%s%lld.%03d %s%lld.%03d %s%lld.%03d m/s2), gyroscope %u, "
	    "magnetometer %u (%s%lld.%03d %s%lld.%03d %s%lld.%03d uT), light %u (%s%lld.%03d lux), proximity %u (%s, %u), steps %u "
	    "(%s%lld.%03d), pick-ups %u; %u reports, %u answers, %u refused, %u odd\n", when, m.streaming, m.found, wanted,
	    m.sample[0].count, MILLI(m.sample[0].v[0]), MILLI(m.sample[0].v[1]), MILLI(m.sample[0].v[2]), m.sample[1].count,
	    m.sample[2].count, MILLI(m.sample[2].v[0]), MILLI(m.sample[2].v[1]), MILLI(m.sample[2].v[2]), m.sample[3].count,
	    MILLI(m.sample[3].v[0]), m.sample[4].count, m.sample[4].v[0] ? "near" : "far", m.sample[4].v[1], m.sample[5].count,
	    MILLI(m.sample[5].v[0]), m.sample[6].count, ssc.reports, ssc.answers, ssc.refusals, ssc.bad);
}

/* What streams follows what is wanted: a sensor started (at 50 Hz, or on change) or stopped, each as it changes. */
static void
follow_wanted(uint32_t *now_active)
{
	uint32_t *active_bits = now_active;

	uint32_t want = wanted;

	for (unsigned s = 0; s < HAKIOS_MOTION_SENSORS; s++) {
		bool on = (*active_bits >> s) & 1, should = ((want >> s) & 1) && ssc.sensor[s].found;

		if (on == should || ssc.peer == 0) {
			continue;
		}
		if (should) {
			if (!ssc.sensor[s].told) {
				ask_attributes(s);
				sleep_ms(20);
			}
			ask_stream(s, RATE_50_HZ);
			lck_mtx_lock(&ssc_lock);
			*active_bits |= 1u << s;
			lck_mtx_unlock(&ssc_lock);
		} else {
			ssc_request(ssc.sensor[s].low, ssc.sensor[s].high, MSG_DISABLE, NULL, 0);
			lck_mtx_lock(&ssc_lock);
			*active_bits &= ~(1u << s);
			ssc.motion.streaming &= ~(1u << s);
			lck_mtx_unlock(&ssc_lock);
		}
		if (!(single_shot & 1u << s) || ssc.sensor[s].raw_said == 0) {
			tell("ssc: the %s %s\n", kinds[s].name, should ? (kinds[s].on_change ? "started (on change)" : "started at 50 Hz") : "stopped");
		}
	}
}

static void
ssc_thread(__unused void *parameter, __unused wait_result_t result)
{
	unsigned waited, found = 0, round = 0;
	uint64_t last_said = 0, last_lookup = 0;

	for (waited = 0; waited < 1000 && ssc.peer == 0 && ssc.wanted; waited++) {
		sleep_ms(10);
	}
	if (ssc.peer == 0) {
		tell("ssc: no sensor hub (service %u) on the audio DSP's router after %u ms: no sensors\n", QMI_SSC, waited * 10);
		goto out;
	}
	/*
	 * The hub knows its sensors only once its registry is read (board/fastrpc.c: some 35 s after the DSP is up, here):
	 * they are looked up every 5 s for 3 minutes, with updates on, until all are found. Each that is found streams as
	 * soon as it is wanted.
	 */
	while (ssc.wanted) {
		if (found < HAKIOS_MOTION_SENSORS && round < 36 && (last_lookup == 0 || now_ns() - last_lookup > 5000000000ull)) {
			last_lookup = now_ns();
			round++;
			for (unsigned s = 0; s < HAKIOS_MOTION_SENSORS; s++) {
				if (!ssc.sensor[s].found) {
					ask_lookup(kinds[s].type, true);
				}
			}
		}
		found = 0;
		for (unsigned s = 0; s < HAKIOS_MOTION_SENSORS; s++) {
			found += ssc.sensor[s].found;
			if (ssc.sensor[s].found && !((ssc.motion.found >> s) & 1)) {
				lck_mtx_lock(&ssc_lock);
				ssc.motion.found |= 1u << s;
				lck_mtx_unlock(&ssc_lock);
				tell("ssc: the %s is there (after %u s)\n", kinds[s].name, round * 5);
			}
		}
		follow_wanted(&active);
		if (last_said == 0 || now_ns() - last_said > 60000000000ull) {
			say_state(last_said == 0 ? "the first word" : "now");
			last_said = now_ns();
		}
		sleep_ms(100);
	}
	for (unsigned s = 0; s < HAKIOS_MOTION_SENSORS && ssc.peer != 0; s++) {
		if ((active >> s) & 1) {
			ssc_request(ssc.sensor[s].low, ssc.sensor[s].high, MSG_DISABLE, NULL, 0);
		}
	}
	say_state("stopped");
out:
	ssc.runs = false;
	thread_terminate(current_thread());
}

/* ---- K40 SSC over the SLPI router -----------------------------------------------------------------------
 *
 * The SLPI owner supplies its router and calls tick from a worker. The receiver never waits for a reply.
 * Each client has at most one outstanding control request. Only an accepted request changes the subscriptions.
 * The lookup service may first return an empty set and then notify us as the registry becomes available.
 */
static const unsigned slpi_types[] = { HAKIOS_MOTION_LIGHT, HAKIOS_MOTION_ACCEL, HAKIOS_MOTION_GYRO,
	HAKIOS_MOTION_MAG, HAKIOS_MOTION_PROXIMITY, HAKIOS_MOTION_STEPS, HAKIOS_MOTION_PICKUP };
#define SLPI_TYPES (sizeof(slpi_types) / sizeof(slpi_types[0]))
#define SLPI_ASK_AGAIN 5000000000ull            /* a sensor nobody has named yet is asked for again after so long */
#define SLPI_STARTED_BITS (1u << HAKIOS_MOTION_LIGHT | 1u << HAKIOS_MOTION_ACCEL | 1u << HAKIOS_MOTION_GYRO)

/* ssc_owner protects the local port and its lifetime. ssc_lock protects the session and the two motion records.
 * Never call the router under ssc_lock: even lookup and send can call us back inline. */
static struct {
	const struct hakios_qrtr_ops *ops;
	struct hakios_qrtr_port *port;
	uint32_t light_hz;
	uint32_t allowed;               /* sensor bits for this session, independent of lookup order */
	bool faster;                    /* kern.hakios.sensors_hz may ask for more than 50 Hz */
	uint16_t tx;
	enum hakios_ssc_slpi_use use;   /* written with ssc_lock held as well */
} slpi;

/* What the client has is not the system's (LOOK, TRY): with ssc_lock held. */
static bool
slpi_private(void)
{
	return slpi.port != NULL && slpi.use != HAKIOS_SSC_GIVE;
}

static struct {
	uint32_t node, peer, subscribed, enabled;
	uint64_t client;
	bool have_client;
	struct {
		uint64_t low, high, retry;
	} sensor[HAKIOS_MOTION_SENSORS];
	unsigned pending, target;
	uint64_t deadline;
	uint32_t hz[HAKIOS_MOTION_SENSORS], asked;      /* the rate each runs at, and the pending request's */
	struct hub_clock clock[HAKIOS_MOTION_SENSORS];
} hub;

/* What the programs of the system want of the accelerometer and, in the next byte, of the gyroscope: 0 or 50, 100, 200 Hz. */
static volatile uint32_t wanted_hz;

static uint32_t
slpi_hz(unsigned s)
{
	uint32_t hz = 0;

	if (s == HAKIOS_MOTION_LIGHT) {
		return slpi.light_hz;
	}
	if (slpi.faster && (s == HAKIOS_MOTION_ACCEL || s == HAKIOS_MOTION_GYRO)) {
		hz = wanted_hz >> 8 * s & 0xff;
	}
	return hz ? hz : 50;
}

static void
slpi_reset(void)
{
	memset(&hub, 0, sizeof(hub));
	memset(&ssc.motion, 0, sizeof(ssc.motion));
	memset(&ssc.ring, 0, sizeof(ssc.ring));
	ssc.motion.version = ssc.ring.version = HAKIOS_MOTION_VERSION;
}

static void
slpi_server(__unused void *ctx, bool arrived, uint32_t service, __unused uint32_t version, __unused uint32_t instance,
    uint32_t node, uint32_t port)
{
	/* Instance zero requests every instance of service 400, regardless of the version advertised. */
	if (service != QMI_SSC || !port) return;
	lck_mtx_lock(&ssc_lock);
	if (arrived && !hub.peer) {
		hub.node = node;
		hub.peer = port;
	} else if (!arrived && node == hub.node && port == hub.peer) {
		slpi_reset();
	}
	lck_mtx_unlock(&ssc_lock);
}

/* A lookup's type and its first id. The light sensor asks for all candidates. The inertial sensors request
 * only the default. A name may arrive before the control response, so defer publishing it until accepted. */
static void
slpi_names(struct pr r)
{
	const uint8_t *type = NULL, *bytes;
	uint64_t low = 0, high = 0, value;
	size_t size = 0, n;
	unsigned field, wire;

	while (r.at < r.end) {
		if (!pr_field(&r, &field, &wire, &value, &bytes, &n)) return;
		if (field == 1) {
			if (wire != 2 || type) return;
			type = bytes;
			size = n;
		} else if (field == 2) {
			uint64_t l, h;

			if (wire != 2 || !pr_id(bytes, n, &l, &h) || !(l | h) || (l == SSC_LOOKUP_ID && h == l)) return;
			if (!(low | high)) {
				low = l;
				high = h;
			}
		}
	}
	if (!type || !(low | high)) return;
	for (unsigned i = 0; i < SLPI_TYPES; i++) {
		unsigned s = slpi_types[i];

		if (hub.sensor[s].low == low && hub.sensor[s].high == high) return;
	}
	for (unsigned i = 0; i < SLPI_TYPES; i++) {
		unsigned s = slpi_types[i], bit = 1u << s;

		if (strlen(kinds[s].type) != size || memcmp(type, kinds[s].type, size)) continue;
		if (ssc.motion.found & bit) return;
		if (!(hub.subscribed & bit) && !(hub.pending == MSG_LOOKUP && hub.target == s)) return;
		hub.sensor[s].low = low;
		hub.sensor[s].high = high;
		ssc.motion.found |= hub.subscribed & bit;
		hub.sensor[s].retry = 0;        /* (named: nothing to ask again, it can be started) */
		return;
	}
}

static void
slpi_event(uint64_t low, uint64_t high, struct pr r, int *millilux)
{
	unsigned field, wire, message = 0;
	uint64_t value, timestamp = 0;
	const uint8_t *bytes, *body = NULL;
	size_t n, size = 0;
	bool stamped = false;

	while (r.at < r.end) {
		if (!pr_field(&r, &field, &wire, &value, &bytes, &n)) return;
		if (field == 1) {
			if (wire != 5 || message || !value) return;
			message = (unsigned)value;
		} else if (field == 2) {
			if (wire != 1 || stamped) return;
			timestamp = value;
			stamped = true;
		} else if (field == 3) {
			if (wire != 2 || body) return;
			body = bytes;
			size = n;
		}
	}
	if (!body) return;
	r = (struct pr){ body, body + size };
	if (low == SSC_LOOKUP_ID && high == low && message == EVENT_LOOKUP) {
		slpi_names(r);
		return;
	}
	for (unsigned i = 0; i < SLPI_TYPES; i++) {
		unsigned s = slpi_types[i], bit = 1u << s;

		if (!(hub.enabled & bit) || low != hub.sensor[s].low || high != hub.sensor[s].high) continue;
		if (message == EVENT_CONFIG) {
			uint32_t rate = 0;

			while (r.at < r.end) {
				if (!pr_field(&r, &field, &wire, &value, &bytes, &n)) return;
				if (field == 1 && wire == 5) rate = (uint32_t)value;
			}
			if (!rate || (rate & 0x80000000u) || (rate & 0x7f800000u) == 0x7f800000u) return;
			ssc.motion.rate[s] = rate;
		} else if (message == EVENT_SAMPLE && stamped) {
			uint32_t v[3] = { 0 };
			int32_t accuracy = -1;
			unsigned count = sample_values(body, size, v, &accuracy, true);

			if (count < (s == HAKIOS_MOTION_LIGHT ? 1u : 3u)) return;
			for (unsigned j = 0; j < count; j++) {
				if ((v[j] & 0x7f800000u) == 0x7f800000u) return;
			}
			keep_sample_at(s, timestamp, hub_clock_at(&hub.clock[s], hub_ticks(timestamp), mach_absolute_time()), v, accuracy);
			if (s == HAKIOS_MOTION_LIGHT) {
				long long lux = milli(v[0]);

				*millilux = lux < 0 ? 0 : lux > 2000000000 ? 2000000000 : (int)lux;
			}
		} else {
			return;
		}
		ssc.motion.streaming |= bit;
		return;
	}
}

static void
slpi_report(const uint8_t *data, size_t length, int *millilux)
{
	struct pr r = { data, data + length };
	unsigned field, wire;
	size_t n;
	uint64_t value, low = 0, high = 0;
	const uint8_t *bytes;
	bool named = false;

	/* Check the whole envelope before accepting events, including when the id comes last. */
	while (r.at < r.end) {
		if (!pr_field(&r, &field, &wire, &value, &bytes, &n)) return;
		if (field == 1) {
			if (wire != 2 || named || !pr_id(bytes, n, &low, &high)) return;
			named = true;
		} else if (field == 2 && wire != 2) {
			return;
		}
	}
	if (!named) return;
	r.at = data;
	while (pr_field(&r, &field, &wire, &value, &bytes, &n)) {
		if (field == 2) slpi_event(low, high, (struct pr){ bytes, bytes + n }, millilux);
	}
}

/* A failed action remains eligible for retry. Waiting for one missing sensor must not starve the others. */
static void
slpi_complete(bool accepted)
{
	unsigned s = hub.target, bit = 1u << s;

	if (!accepted) {
		hub.sensor[s].retry = now_ns() + 2000000000ull;
		if (hub.pending == MSG_LOOKUP) hub.sensor[s].low = hub.sensor[s].high = 0;
	} else if (hub.pending == MSG_LOOKUP) {
		hub.subscribed |= bit;
		if (hub.sensor[s].low | hub.sensor[s].high) ssc.motion.found |= bit;
		/* not named yet: asked for again in a while. The lookup keeps one question of ours at a time, so the next
		 * type's took this one's updates away (the K40's light sensor registers after the inertial ones). */
		else hub.sensor[s].retry = now_ns() + SLPI_ASK_AGAIN;
	} else if (hub.pending == MSG_DISABLE) {
		hub.enabled &= ~bit;
		ssc.motion.streaming &= ~bit;
		ssc.motion.rate[s] = 0;
		hub.hz[s] = 0;
	} else {
		hub.enabled |= bit;
		hub.hz[s] = hub.asked;
	}
	hub.pending = 0;
}

static uint16_t
ssc_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static void
slpi_receive(__unused void *ctx, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *frame = data, *payload = NULL;
	bool ack, have_client = false, have_hub_result = false, refused = false;
	uint64_t client = 0;
	unsigned message;
	size_t size = 0;
	int millilux = -1;

	if (!frame || length < 7 || length != 7u + ssc_le16(frame + 5)) return;
	ack = frame[0] == 2;
	message = ssc_le16(frame + 3);
	if (ack ? message != SSC_CONTROL : frame[0] != 4 || (message != SSC_REPORT_SMALL && message != SSC_REPORT_LARGE)) return;
	for (size_t at = 7; at < length; ) {
		if (length - at < 3) return;
		unsigned tag = frame[at];
		size_t n = ssc_le16(frame + at + 1);
		const uint8_t *v = frame + at + 3;

		at += 3;
		if (n > length - at) return;
		if (tag == 2) {
			if (payload || (ack ? n != 4 : n < 2 || n != 2u + ssc_le16(v))) return;
			payload = v;
			size = n;
		} else if (tag == (ack ? 0x10u : 1u)) {
			if (have_client || n != sizeof(client)) return;
			memcpy(&client, v, sizeof(client));
			have_client = true;
		} else if (ack && tag == 0x11) {
			if (n != 4 || have_hub_result) return;
			have_hub_result = true;
			refused = ssc_le16(v) || ssc_le16(v + 2);
		}
		at += n;
	}
	if (!payload) return;
	lck_mtx_lock(&ssc_lock);
	if (port && port == hub.peer && node == hub.node && (!have_client || !hub.have_client || client == hub.client)) {
		if (ack && hub.pending && ssc_le16(frame + 1) == slpi.tx) {
			bool ok = !refused && !ssc_le16(payload) && !ssc_le16(payload + 2);

			/* (0 is no number: the K40's hub was seen to answer with it, and its reports are held against none then) */
			if (ok && have_client && client) {
				hub.client = client;
				hub.have_client = true;
			}
			slpi_complete(ok);
		} else if (!ack) {
			slpi_report(payload + 2, size - 2, &millilux);
		}
	}
	if (slpi_private()) millilux = -1;
	lck_mtx_unlock(&ssc_lock);
	if (millilux >= 0) hakios_als_report((uint32_t)millilux, "slpi");
}

/* Called with ssc_lock held. Reserve a single transaction before letting the router deliver any reply. */
static size_t
slpi_next(uint8_t frame[224], uint64_t now)
{
	uint32_t mask = slpi.use == HAKIOS_SSC_GIVE ? wanted & slpi.allowed : slpi.allowed;

	for (unsigned i = 0; i < SLPI_TYPES; i++) {
		unsigned s = slpi_types[i], bit = 1u << s, message;
		uint64_t low = hub.sensor[s].low, high = hub.sensor[s].high;
		uint8_t body[48];
		struct pb p = { body, sizeof(body), 0, false };
		size_t size;

		if (now < hub.sensor[s].retry) continue;
		if (!(mask & bit)) {
			if (!(hub.enabled & bit)) continue;
			message = MSG_DISABLE;
		} else if (!(ssc.motion.found & bit)) {
			message = MSG_LOOKUP;
			low = high = SSC_LOOKUP_ID;
			pb_bytes(&p, 1, kinds[s].type, strlen(kinds[s].type));
			pb_tag(&p, 2, 0);
			pb_varint(&p, s != HAKIOS_MOTION_LIGHT);     /* default_only */
			pb_tag(&p, 3, 0);
			pb_varint(&p, 1);                           /* register_updates */
		} else if (((hub.enabled & bit) && hub.hz[s] == slpi_hz(s)) || slpi.use == HAKIOS_SSC_LOOK) {
			continue;
		} else if (s == HAKIOS_MOTION_LIGHT && !slpi.light_hz) {
			message = MSG_ON_CHANGE;
		} else {
			uint32_t hz = slpi_hz(s);       /* (of a stream that runs: it goes on at the new rate) */
			unsigned exponent = 31u - (unsigned)__builtin_clz(hz);    /* 1..200 */

			message = MSG_STREAM;
			pb_fixed(&p, 1, ((exponent + 127) << 23) | ((hz << (23 - exponent)) & 0x7fffffu), 4);
		}
		slpi.tx = slpi.tx % 0xfff0 + 1;
		size = ssc_encode(frame, slpi.tx, false, low, high, message, body, p.length);
		if (p.overflow || !size) return 0;
		hub.pending = message;
		hub.target = s;
		hub.asked = message == MSG_STREAM ? slpi_hz(s) : 0;
		hub.deadline = now + 3000000000ull;
		return size;
	}
	return 0;
}

int
hakios_ssc_slpi_tick(void)
{
	uint8_t frame[224];
	uint32_t node, port;
	uint64_t now;
	size_t size = 0;
	int error = 0;

	lck_mtx_lock(&ssc_owner);
	lck_mtx_lock(&ssc_lock);
	node = hub.node;
	port = hub.peer;
	now = now_ns();
	if (!slpi.port) {
		error = ENXIO;
	} else if (port && !hub.pending) {
		size = slpi_next(frame, now);
	} else if (hub.pending && now >= hub.deadline) {
		slpi_complete(false);
		error = ETIMEDOUT;
	}
	lck_mtx_unlock(&ssc_lock);
	if (size) {
		error = slpi.ops->send(slpi.port, node, port, frame, size);
		if (error) {
			lck_mtx_lock(&ssc_lock);
			if (hub.pending) slpi_complete(false);
			lck_mtx_unlock(&ssc_lock);
		}
	}
	lck_mtx_unlock(&ssc_owner);
	return error;
}

static void
slpi_release(void)
{
	slpi.ops->close(slpi.port);
	lck_mtx_lock(&ssc_lock);
	slpi.port = NULL;
	slpi.ops = NULL;
	slpi_reset();
	lck_mtx_unlock(&ssc_lock);
}

int
hakios_ssc_slpi_open(const struct hakios_qrtr_ops *ops, uint32_t light_hz, enum hakios_ssc_slpi_use use)
{
	struct hakios_qrtr_port *port;
	int error = 0;

	if (!ops || !ops->open || !ops->lookup || !ops->send || !ops->close || light_hz > 100) return EINVAL;
	lck_mtx_lock(&ssc_owner);
	if (ssc.runs || ssc.port || slpi.port) {
		error = EBUSY;
	} else if (!(port = ops->open(slpi_receive, slpi_server, NULL))) {
		error = ENXIO;
	} else {
		uint32_t allowed = use == HAKIOS_SSC_LOOK ? ~0u : SLPI_STARTED_BITS;
		uint32_t mag = 0, rate = 1;

		/* Boot-arg motion_rate=0 keeps the K40's accelerometer and gyroscope at 50 Hz, whatever programs ask for (default 1: 100 Hz while one adds them up, and CoreMotion counts them so: motion_pace.h). */
		PE_parse_boot_argn("motion_rate", &rate, sizeof(rate));
		/* Boot-arg slpi_mag=1 enables the K40 magnetometer at 50 Hz on demand with slpi_step=8 (default off). */
		if (use == HAKIOS_SSC_GIVE && PE_parse_boot_argn("slpi_mag", &mag, sizeof(mag)) && mag == 1) {
			allowed |= 1u << HAKIOS_MOTION_MAG;
		}
		lck_mtx_lock(&ssc_lock);
		slpi.allowed = allowed;
		slpi.faster = use == HAKIOS_SSC_GIVE && rate != 0;
		slpi.port = port;
		slpi.ops = ops;
		slpi.light_hz = light_hz;
		slpi.use = use;
		slpi_reset();
		lck_mtx_unlock(&ssc_lock);
		error = ops->lookup(slpi.port, QMI_SSC, 1, 0);
		if (error) slpi_release();
	}
	lck_mtx_unlock(&ssc_owner);
	return error;
}

void
hakios_ssc_slpi_close(void)
{
	lck_mtx_lock(&ssc_owner);
	if (slpi.port) slpi_release();
	lck_mtx_unlock(&ssc_owner);
}

void
hakios_ssc_slpi_read(struct hakios_motion *motion)
{
	lck_mtx_lock(&ssc_lock);
	*motion = ssc.motion;
	lck_mtx_unlock(&ssc_lock);
}

void
hakios_ssc_slpi_say(const char *when)
{
	struct hakios_motion m;
	const struct hakios_motion_sample *a = &m.sample[HAKIOS_MOTION_ACCEL], *g = &m.sample[HAKIOS_MOTION_GYRO];
	const struct hakios_motion_sample *l = &m.sample[HAKIOS_MOTION_LIGHT];

	hakios_ssc_slpi_read(&m);
	tell("slpi: ssc: %s: found %#x, streaming %#x; accelerometer %s%lld.%03d %s%lld.%03d %s%lld.%03d m/s2 (%u), gyroscope "
	    "%s%lld.%03d %s%lld.%03d %s%lld.%03d rad/s (%u), light %s%lld.%03d lux (%u)\n", when, m.found, m.streaming, MILLI(a->v[0]),
	    MILLI(a->v[1]), MILLI(a->v[2]), a->count, MILLI(g->v[0]), MILLI(g->v[1]), MILLI(g->v[2]), g->count, MILLI(l->v[0]), l->count);
}

static void
ssc_adsp_up(const struct hakios_qrtr_ops *transport)
{
	uint32_t on = 0;
	thread_t thread;

	if (!PE_parse_boot_argn("sensors", &on, sizeof(on)) || on == 0) {
		return;
	}
	if (transport == NULL || ssc.runs || ssc.port) {
		return;
	}
	ssc.transport = transport;
	ssc.port = transport->open(ssc_receive, ssc_server, NULL);
	if (ssc.port == NULL || transport->lookup(ssc.port, QMI_SSC, 1, 0) != 0) {
		if (ssc.port) transport->close(ssc.port);
		ssc.port = NULL;
		ssc.peer = 0;
		tell("ssc: no port on the audio DSP's router: no sensors\n");
		return;
	}
	ssc.motion.version = HAKIOS_MOTION_VERSION;
	ssc.wanted = true;
	ssc.runs = true;
	if (kernel_thread_start(ssc_thread, NULL, &thread) != KERN_SUCCESS) {
		ssc.wanted = ssc.runs = false;
		transport->close(ssc.port);
		ssc.port = NULL;
		ssc.peer = 0;
		return;
	}
	thread_deallocate(thread);
}

static void
ssc_adsp_down(void)
{
	if (!ssc.runs && ssc.port == NULL) {
		return;
	}
	ssc.wanted = false;
	for (unsigned ms = 0; ms < 2000 && ssc.runs; ms += 10) {
		sleep_ms(10);
	}
	if (ssc.port != NULL) {
		ssc.transport->close(ssc.port);
		ssc.port = NULL;
	}
	ssc.peer = 0;
}

void
hakios_ssc_dsp_up(const struct hakios_qrtr_ops *transport)
{
	lck_mtx_lock(&ssc_owner);
	if (!slpi.port) ssc_adsp_up(transport);
	lck_mtx_unlock(&ssc_owner);
}

void
hakios_ssc_dsp_down(void)
{
	lck_mtx_lock(&ssc_owner);
	if (!slpi.port) ssc_adsp_down();
	lck_mtx_unlock(&ssc_owner);
}

static int
sysctl_motion SYSCTL_HANDLER_ARGS
{
	struct hakios_motion m;

#pragma unused(oidp, arg1, arg2)
	lck_mtx_lock(&ssc_lock);
	m = ssc.motion;
	if (slpi_private()) {
		memset(&m, 0, sizeof(m));
	}
	lck_mtx_unlock(&ssc_lock);
	m.version = HAKIOS_MOTION_VERSION;
	return SYSCTL_OUT(req, &m, sizeof(m));
}

/* Which sensors stream: a bit per sensor (HAKIOS_MOTION_*), set by their users (backboardd's services, inject.c). */
static int
sysctl_sensors_wanted SYSCTL_HANDLER_ARGS
{
	int value = (int)wanted, error;

#pragma unused(oidp, arg1, arg2)
	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == USER_ADDR_NULL) {
		return error;
	}
	if (value < 0 || value >= (1 << HAKIOS_MOTION_SENSORS)) {
		return EINVAL;
	}
	wanted = (uint32_t)value;
	return 0;
}

/* ... and how often, where more than 50 Hz can be had: a byte for the accelerometer, the next for the gyroscope. */
static int
sysctl_sensors_hz SYSCTL_HANDLER_ARGS
{
	int value = (int)wanted_hz, error;

#pragma unused(oidp, arg1, arg2)
	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == USER_ADDR_NULL) {
		return error;
	}
	if (!slpi.faster) {
		return ENOTSUP;
	}
	for (unsigned rest = (unsigned)value, i = 0; i < 2 || rest; i++, rest >>= 8) {
		unsigned hz = rest & 0xff;

		if (i >= 2 || (hz != 0 && hz != 50 && hz != 100 && hz != 200)) {
			return EINVAL;
		}
	}
	wanted_hz = (uint32_t)value;
	return 0;
}

static int
sysctl_motion_ring SYSCTL_HANDLER_ARGS
{
	struct hakios_motion_ring *r = kalloc_data(sizeof(*r), Z_WAITOK);
	int error;

#pragma unused(oidp, arg1, arg2)
	if (r == NULL) {
		return ENOMEM;
	}
	lck_mtx_lock(&ssc_lock);
	*r = ssc.ring;
	if (slpi_private()) {
		memset(r, 0, sizeof(*r));
	}
	lck_mtx_unlock(&ssc_lock);
	r->version = HAKIOS_MOTION_VERSION;
	error = SYSCTL_OUT(req, r, sizeof(*r));
	kfree_data(r, sizeof(*r));
	return error;
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, motion_ring, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, NULL, 0,
    sysctl_motion_ring, "S,hakios_motion_ring", "every sensor's last samples (struct hakios_motion_ring, sys/board/motion.h)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, sensors_wanted, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, NULL, 0,
    sysctl_sensors_wanted, "I", "the sensors that are to stream, a bit each (sys/board/motion.h)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, sensors_hz, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, NULL, 0,
    sysctl_sensors_hz, "I", "how often the accelerometer and, in the next byte, the gyroscope: 0 or 50, 100, 200 (sys/board/motion.h)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, motion, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, NULL, 0,
    sysctl_motion, "S,hakios_motion", "the motion sensors' latest samples (struct hakios_motion, sys/board/motion.h)");
