/*
 * The modem's GNSS receiver (QMI LOC, board/loc.c) for the GPS daemon, whichever modem it is in: components/location/gnss_device.cpp
 * writes kern.hakios.gnss_run 1 when gpsd starts a session and 0 when it stops it, and reads
 * kern.hakios.gnss once a second while it runs. The session itself is started and stopped by the owner of the
 * modem's link (board/mpss.c, board/sdx55.c), which calls hakios_gnss_advance() from the one thread that is to send,
 * every two seconds and at once when hakios_gnss_poked() says so; it is kept on a minute past gpsd's stop.
 * kern.hakios.gnss answers ENODEV while the modem's location service is not there, so that gpsd's device knows
 * there is no receiver rather than no fix. No position is ever said: how good it is, and the satellites.
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/board/gnss.h>
#include <sys/board/loc.h>

#include "time.h"

static struct hakios_loc_client loc;      /* the modem's GNSS (QMI LOC); see hakios_gnss_advance() */
static bool loc_opened;
static void (*gnss_line)(const char *line);     /* where the link's owner wants what is said here */

static int __printflike(1, 2)
say(const char *format, ...)
{
	char line[400];
	va_list list;
	int length;

	va_start(list, format);
	length = vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	if (gnss_line != NULL) {
		gnss_line(line);
	}
	return length;
}

SYSCTL_DECL(_kern_hakios);

#define LOC_SESSION_TIMEOUT     3               /* a report's session status: the session is over, without a fix */

static volatile int gnss_wanted;
/*
 * The receiver goes on for a while after gpsd's session ends. locationd tries GNSS in short sessions -- three
 * seconds, again a few seconds later, while the phone lies still --, and the modem's receiver needs from
 * twenty seconds to a minute and a half after it starts to have the satellites (a fix of 8 satellites after
 * 90 s, the first 3 after 20, on a test here). Stopped and started again at every short session it never got
 * there; kept on between them it does, and the next session has a fix at once.
 */
#define GNSS_LINGER_US          (60ull * 1000 * 1000)
static volatile uint64_t gnss_linger_until;     /* now_us(): the receiver is kept on until then */
static volatile bool gnss_poke;                 /* hakios_gnss_advance() is wanted now, not at the link's next round */
static struct hakios_gnss_fix gnss_fix;          /* the last report, as kern.hakios.gnss gives it */
static struct hakios_loc_state gnss_seen;        /* for kern.hakios.gnss_state */
/* help for the receiver from kern.hakios.gnss_inject, sent by hakios_gnss_advance(): the latest of each kind */
static struct hakios_gnss_hint gnss_hint_position, gnss_hint_time;
static bool gnss_hint_position_pending, gnss_hint_time_pending;
/*
 * XTRA, the predicted orbits (board/loc.h): darwin/userland/xtra_fetch.m writes the file into kern.hakios.gnss_xtra, and the
 * link's owner gives it to the receiver a part at a time, each after the receiver has said it took the one before. Once the
 * location service is there the receiver is asked what it has and where more is (kern.hakios.gnss_xtra_info).
 */
#define GNSS_XTRA_MAX           (256 * 1024)
#define GNSS_XTRA_WAIT_US       (5ull * 1000 * 1000)    /* for the receiver's word on a part */
static uint8_t *gnss_xtra;                       /* the file being given, or NULL */
static uint32_t gnss_xtra_size, gnss_xtra_part_size, gnss_xtra_parts;
static uint32_t gnss_xtra_next;                  /* the part to send next, 1 to parts */
static uint32_t gnss_xtra_taken_before;          /* the receiver's count of parts taken when the last one went */
static uint32_t gnss_xtra_refused_before;        /* and of requests refused */
static uint64_t gnss_xtra_sent_us;               /* when it went */
static bool gnss_xtra_asked;                     /* the receiver was asked what it has, since its service came */
static bool gnss_ended;                          /* the session ended by itself, its last report said (see loc.unlock) */
static LCK_GRP_DECLARE(gnss_lck_grp, "hakios-gnss");
static LCK_MTX_DECLARE(gnss_lock, &gnss_lck_grp);

/* The whole part of a non-negative float given as its bits (the kernel uses no floating point). */
static uint32_t
float_bits_whole(uint32_t bits)
{
	int exponent = (int)((bits >> 23) & 0xff) - 127;
	uint32_t mantissa = (bits & 0x7fffff) | 0x800000;

	if ((bits & 0x80000000u) || exponent < 0) return 0;
	if (exponent > 30) return UINT32_MAX;
	return exponent >= 23 ? mantissa << (exponent - 23) : mantissa >> (23 - exponent);
}

/* From the link's thread, when what LOC says has changed. */
static void
loc_changed(__unused void *context, const struct hakios_loc_state *state)
{
	static uint32_t told_reports;
	static int32_t told_engine = -1, told_error;

	lck_mtx_lock(&gnss_lock);
	gnss_ended |= loc.unlock && state->reports != gnss_seen.reports && state->fix.session_status == LOC_SESSION_TIMEOUT;
	gnss_fix = state->fix;
	gnss_seen = *state;
	lck_mtx_unlock(&gnss_lock);
	if (state->engine != told_engine) {
		told_engine = state->engine;
		say("loc: the GNSS engine is %s\n", state->engine == 1 ? "ON" : state->engine == 2 ? "off" : "?");
	}
	if (state->last_error != told_error) {
		told_error = state->last_error;
		say("loc: a request was refused: QMI error %d\n", state->last_error);
	}
	{
		static int32_t told_mode = -1, told_position = -1, told_time = -1;
		static uint32_t told_sky, told_tracked;

		if (state->mode_status != told_mode) {
			told_mode = state->mode_status;
			say("loc: standalone operation: %s (status %d)\n", told_mode == 0 ? "set" : "REFUSED", told_mode);
		}
		if (state->position_status != told_position) {
			told_position = state->position_status;
			say("loc: the rough position: %s (status %d)\n", told_position == 0 ? "taken" : "REFUSED", told_position);
		}
		if (state->time_status != told_time) {
			told_time = state->time_status;
			say("loc: the time: %s (status %d)\n", told_time == 0 ? "taken" : "REFUSED", told_time);
		}
		if (state->sky_reports != told_sky && (state->sky_reports <= 3 || state->sky_reports % 30 == 0 ||
		    (state->sky.tracked != 0) != (told_tracked != 0))) {
			const struct hakios_loc_sky *k = &state->sky;
			told_sky = state->sky_reports;
			told_tracked = k->tracked;
			say("loc: satellites %u: %u listed, %u heard, %u tracked, the strongest %u dB-Hz; heard by system: GPS %u, "
			    "Galileo %u, GLONASS %u, BeiDou %u, QZSS %u, SBAS %u (list of %u bytes)\n", state->sky_reports, k->listed,
			    k->heard, k->tracked, float_bits_whole(k->best_snr), k->by_system[1], k->by_system[2], k->by_system[5],
			    k->by_system[6] + k->by_system[4], k->by_system[7], k->by_system[3], state->sky_tlv_size);
		}
	}
	{
		static uint32_t told_taken, told_part, told_servers, told_requests, told_hours;
		static int32_t told_part_status = -1, told_validity = -1;
		static uint64_t told_from;
		const struct hakios_loc_xtra *x = &state->xtra;

		if (x->parts_taken != told_taken || x->part_number != told_part || x->part_status != told_part_status) {
			told_taken = x->parts_taken;
			told_part = x->part_number;
			told_part_status = x->part_status;
			gnss_poke = true;       /* the next part, now */
		}
		if (x->validity_status != told_validity || x->valid_from != told_from || x->valid_hours != told_hours) {
			told_validity = x->validity_status;
			told_from = x->valid_from;
			told_hours = x->valid_hours;
			say("loc: XTRA the receiver has: from %llu (s since 1970) for %u hours (status %d)\n",
			    (unsigned long long)x->valid_from, x->valid_hours, x->validity_status);
		}
		if (x->servers != told_servers || x->requests != told_requests) {
			told_servers = x->servers;
			told_requests = x->requests;
			say("loc: XTRA: %u server%s named, the first %s; files of %u bytes at most, parts of %u; asked for %u time%s\n",
			    x->servers, x->servers == 1 ? "" : "s", x->servers != 0 ? x->server[0] : "-", x->max_file, x->max_part,
			    x->requests, x->requests == 1 ? "" : "s");
		}
	}
	if (state->reports != told_reports && (state->reports <= 5 || state->reports % 60 == 0 ||
	    (state->fixes == 1 && state->fix.valid))) {
		told_reports = state->reports;
		say("loc: position report %u: session status %u, %s, %u satellites, technology %#x (%u with a position)\n",
		    state->reports, state->fix.session_status, state->fix.valid ? "A POSITION" : "no position", state->fix.satellites,
		    state->technology, state->fixes);
		if (state->fix.valid) {
			say("loc: that position is good to %u m (the position itself is not said)\n", float_bits_whole(state->fix.hacc));
		}
	}
}

/* XTRA's part of hakios_gnss_advance(): the question once the service is there, and the next part of a file being given. */
static void
gnss_xtra_advance(void)
{
	struct hakios_loc_xtra x;
	const char *end = NULL;
	bool have;

	/* (the file, its size and the first part number are set together, under the lock, by sysctl_gnss_xtra) */
	lck_mtx_lock(&gnss_lock);
	x = gnss_seen.xtra;
	have = gnss_xtra != NULL;
	lck_mtx_unlock(&gnss_lock);
	if (!gnss_xtra_asked) {
		gnss_xtra_asked = true;
		(void)hakios_loc_client_xtra_query(&loc);
	}
	if (!have) {
		return;
	}
	if (gnss_xtra_next > 1) {
		/* the part sent last: taken, refused, or not answered yet */
		if (x.parts_taken > gnss_xtra_taken_before && x.part_number == gnss_xtra_next - 1) {
			if (gnss_xtra_next > gnss_xtra_parts) {
				end = "the receiver took every part";
			}
		} else if (x.part_status > 0 && x.part_number == gnss_xtra_next - 1) {
			end = "the receiver REFUSED a part";
		} else if (x.refused > gnss_xtra_refused_before) {
			end = "the receiver REFUSED the request";
		} else if (now_us() - gnss_xtra_sent_us > GNSS_XTRA_WAIT_US) {
			end = "the receiver said NOTHING of a part";
		} else {
			return;
		}
	} else {
		gnss_xtra_part_size = x.max_part != 0 && x.max_part < 1024 ? x.max_part : 1024;
		gnss_xtra_parts = (gnss_xtra_size + gnss_xtra_part_size - 1) / gnss_xtra_part_size;
		if (gnss_xtra_parts > 0xffff) {
			end = "too many parts";
		}
	}
	if (end == NULL) {
		uint32_t at = (gnss_xtra_next - 1) * gnss_xtra_part_size;
		uint32_t size = gnss_xtra_size - at < gnss_xtra_part_size ? gnss_xtra_size - at : gnss_xtra_part_size;

		gnss_xtra_taken_before = x.parts_taken;
		gnss_xtra_refused_before = x.refused;
		gnss_xtra_sent_us = now_us();
		if (hakios_loc_client_xtra_part(&loc, gnss_xtra_size, (uint16_t)gnss_xtra_parts, (uint16_t)gnss_xtra_next,
		    gnss_xtra + at, (uint16_t)size) != 0) {
			end = "a part could not be sent";
		} else {
			gnss_xtra_next++;
			return;
		}
	}
	say("loc: XTRA of %u bytes in %u parts of %u: %s (part %u, status %d; QMI error %d)\n", gnss_xtra_size,
	    gnss_xtra_parts, gnss_xtra_part_size, end, x.part_number, x.part_status, x.refused_error);
	lck_mtx_lock(&gnss_lock);
	kfree_data(gnss_xtra, gnss_xtra_size);
	gnss_xtra = NULL;
	gnss_xtra_size = gnss_xtra_next = 0;
	lck_mtx_unlock(&gnss_lock);
	(void)hakios_loc_client_xtra_query(&loc);       /* what the receiver has now */
}

void
hakios_gnss_advance(void)
{
	if (!loc_opened || !loc.connected) {
		gnss_xtra_asked = false;
		return;
	}
	gnss_xtra_advance();
	{
		struct hakios_gnss_hint position, time;
		bool give_position, give_time;

		lck_mtx_lock(&gnss_lock);
		position = gnss_hint_position;
		time = gnss_hint_time;
		give_position = gnss_hint_position_pending;
		give_time = gnss_hint_time_pending;
		gnss_hint_position_pending = gnss_hint_time_pending = false;
		lck_mtx_unlock(&gnss_lock);
		/* (no coordinates in the log) */
		if (give_time) {
			int error = hakios_loc_client_hint(&loc, &time);
			say("loc: the time is given to the receiver (to %u ms): %s\n", time.unc_ms, error == 0 ? "sent" : "NOT SENT");
		}
		if (give_position) {
			int error = hakios_loc_client_hint(&loc, &position);
			say("loc: a rough position is given to the receiver (from %s, to %u m): %s\n",
			    position.source == HAKIOS_GNSS_HINT_FROM_WIFI ? "Wi-Fi" : "elsewhere", float_bits_whole(position.hacc),
			    error == 0 ? "sent" : "NOT SENT");
		}
	}
	bool wanted = gnss_wanted || now_us() < gnss_linger_until;
	if (wanted && !loc.running) {
		int error = hakios_loc_client_start(&loc);
		say("loc: a session is asked for: %s\n", error == 0 ? "started" : "the request could not be sent");
	} else if (!wanted && loc.running) {
		(void)hakios_loc_client_stop(&loc);
		say("loc: the session is stopped\n");
	} else if (loc.running && gnss_ended) {
		say("loc: the session ended in a timeout: started again (%s)\n", hakios_loc_client_again(&loc) == 0 ? "sent" : "NOT SENT");
	}
	gnss_ended = false;
}

static int
sysctl_gnss SYSCTL_HANDLER_ARGS
{
	struct hakios_gnss_fix fix;

#pragma unused(oidp, arg1, arg2)
	if (!loc_opened || !loc.connected) {
		return ENODEV;
	}
	lck_mtx_lock(&gnss_lock);
	fix = gnss_fix;
	lck_mtx_unlock(&gnss_lock);
	fix.version = 2;
	return SYSCTL_OUT(req, &fix, sizeof(fix));
}

static int
sysctl_gnss_run SYSCTL_HANDLER_ARGS
{
	int value = gnss_wanted, error;

#pragma unused(oidp, arg1, arg2)
	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == USER_ADDR_NULL) {
		return error;
	}
	if (gnss_wanted && value == 0) {
		gnss_linger_until = MAX(gnss_linger_until, now_us() + GNSS_LINGER_US);
	}
	gnss_wanted = value != 0;
	gnss_poke = true;
	return 0;
}

/* gpsd's device gives the receiver help: struct hakios_gnss_hint, version 1 */
static int
sysctl_gnss_inject SYSCTL_HANDLER_ARGS
{
	struct hakios_gnss_hint hint;
	int error;

#pragma unused(oidp, arg1, arg2)
	if (req->newptr == USER_ADDR_NULL) {
		return EINVAL;
	}
	if (req->newlen != sizeof(hint)) {
		return EINVAL;
	}
	error = SYSCTL_IN(req, &hint, sizeof(hint));
	if (error != 0) {
		return error;
	}
	if (hint.version != 1) {
		return EINVAL;
	}
	lck_mtx_lock(&gnss_lock);
	if (hint.kind == HAKIOS_GNSS_HINT_POSITION) {
		gnss_hint_position = hint;
		gnss_hint_position_pending = true;
	} else if (hint.kind == HAKIOS_GNSS_HINT_TIME) {
		gnss_hint_time = hint;
		gnss_hint_time_pending = true;
	} else {
		error = EINVAL;
	}
	lck_mtx_unlock(&gnss_lock);
	gnss_poke = error == 0;
	return error;
}

static int
sysctl_gnss_state SYSCTL_HANDLER_ARGS
{
	char line[480];
	struct hakios_loc_state s;
	int n;

#pragma unused(oidp, arg1, arg2)
	lck_mtx_lock(&gnss_lock);
	s = gnss_seen;
	lck_mtx_unlock(&gnss_lock);
	n = snprintf(line, sizeof(line), "service %s, session %s (wanted %d), engine %d, reports %u, with a position %u, "
	    "last: status %u, %u satellites, technology %#x, valid %u; last error %d; sky %u: %u listed, %u heard, %u tracked, "
	    "best %u dB-Hz; mode %d, position given %u (status %d), time given %u (status %d)",
	    loc_opened && loc.connected ? "there" : "not there", loc.running ? "running" : "stopped", gnss_wanted, s.engine, s.reports,
	    s.fixes, s.fix.session_status, s.fix.satellites, s.technology, s.fix.valid, s.last_error, s.sky_reports, s.sky.listed,
	    s.sky.heard, s.sky.tracked, float_bits_whole(s.sky.best_snr), s.mode_status, s.positions_given, s.position_status,
	    s.times_given, s.time_status);
	return SYSCTL_OUT(req, line, (size_t)n + 1);
}

/* xtra_fetch gives the file: the receiver gets it a part at a time from hakios_gnss_advance() */
static int
sysctl_gnss_xtra SYSCTL_HANDLER_ARGS
{
	uint8_t *data;
	size_t size = req->newlen;
	int error;

#pragma unused(oidp, arg1, arg2)
	if (req->newptr == USER_ADDR_NULL) {
		return EINVAL;
	}
	if (!loc_opened || !loc.connected) {
		return ENODEV;
	}
	if (size == 0 || size > GNSS_XTRA_MAX) {
		return EINVAL;
	}
	data = kalloc_data(size, Z_WAITOK);
	if (data == NULL) {
		return ENOMEM;
	}
	error = SYSCTL_IN(req, data, size);
	if (error != 0) {
		kfree_data(data, size);
		return error;
	}
	lck_mtx_lock(&gnss_lock);
	if (gnss_xtra != NULL) {
		error = EBUSY;
	} else {
		gnss_xtra = data;
		gnss_xtra_size = (uint32_t)size;
		gnss_xtra_next = 1;
		data = NULL;
	}
	lck_mtx_unlock(&gnss_lock);
	if (data != NULL) {
		kfree_data(data, size);
	}
	gnss_poke = error == 0;
	return error;
}

/* what the receiver says of XTRA: struct hakios_loc_xtra, version 1 */
static int
sysctl_gnss_xtra_info SYSCTL_HANDLER_ARGS
{
	struct hakios_loc_xtra x;

#pragma unused(oidp, arg1, arg2)
	if (!loc_opened || !loc.connected) {
		return ENODEV;
	}
	lck_mtx_lock(&gnss_lock);
	x = gnss_seen.xtra;
	lck_mtx_unlock(&gnss_lock);
	return SYSCTL_OUT(req, &x, sizeof(x));
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, gnss_xtra, CTLTYPE_OPAQUE | CTLFLAG_WR | CTLFLAG_LOCKED, NULL, 0,
    sysctl_gnss_xtra, "S", "an XTRA file (Qualcomm's predicted orbits) for the receiver");
SYSCTL_PROC(_kern_hakios, OID_AUTO, gnss_xtra_info, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, NULL, 0,
    sysctl_gnss_xtra_info, "S,hakios_loc_xtra", "what the receiver says of XTRA (struct hakios_loc_xtra, version 1)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, gnss, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, NULL, 0,
    sysctl_gnss, "S,hakios_gnss_fix", "the modem's last GNSS position report (struct hakios_gnss_fix, version 2)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, gnss_run, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, NULL, 0,
    sysctl_gnss_run, "I", "1: a GNSS session is wanted (gpsd's device writes it)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, gnss_state, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
    sysctl_gnss_state, "A", "the modem's location service, its session and its reports");
SYSCTL_PROC(_kern_hakios, OID_AUTO, gnss_inject, CTLTYPE_OPAQUE | CTLFLAG_WR | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, NULL, 0,
    sysctl_gnss_inject, "S,hakios_gnss_hint", "help for the receiver: a rough position or the time (struct hakios_gnss_hint, version 1)");

/* ---- for the link's owner ------------------------------------------------------------------------------ */

int
hakios_gnss_open(const struct hakios_qrtr_ops *transport, void (*line)(const char *line), bool unlock)
{
	int error;

	if (loc_opened) {
		return EBUSY;
	}
	gnss_line = line;
	error = hakios_loc_client_open(&loc, transport, loc_changed, NULL);
	if (error == 0) {
		loc.unlock = unlock;
		loc_opened = true;
	}
	return error;
}

bool
hakios_gnss_poked(void)
{
	bool poked = gnss_poke;

	if (poked) {
		gnss_poke = false;
	}
	return poked;
}

void
hakios_gnss_keep_on(uint32_t seconds)
{
	gnss_linger_until = now_us() + (uint64_t)seconds * 1000 * 1000;
	gnss_poke = true;
}

void
hakios_gnss_close(void)
{
	if (loc_opened) {
		if (loc.running) {
			(void)hakios_loc_client_stop(&loc);
		}
		hakios_loc_client_close(&loc);
		loc_opened = false;
	}
}
