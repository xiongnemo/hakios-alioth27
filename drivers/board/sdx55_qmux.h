/*
 * Alioth, read-only QMUX over the X55's QRTR. Protocol reference: the K40
 * 16.5 coachz_bb_qmux.h (UniXNU/QcomBaseband dd0199cf, Trogdor-ipadOS
 * contributors HoshinoYumeka and chiba233) and Otávio Henrique's K40 port.
 * Independent, deliberately smaller implementation. No pooled ports, private
 * services, implicit success, or passthrough. Included by sdx55.c after QRTR
 * and the inventory parsers. Only the modem thread calls it.
 *
 * A channel owns one client per service. A client owns one local QRTR port
 * until release, including while a reply is being consumed. No request body
 * crosses this boundary, even if a sender labels a write as a read.
 */
enum {
	QM_VERSION = 0x21, QM_GET = 0x22, QM_RELEASE = 0x23, QM_SYNC = 0x27,
	QM_CHANS = 2, QM_SERVICES = 2, QM_REPLY_MAX = 13 + 7 + 3 + 255
};

struct qm_endpoint {
	uint32_t node, number;
	uint8_t version;
};
struct qm_client {
	struct hakios_qrtr_port *port;
	struct qm_endpoint peer;
	uint8_t service, cid;
	uint16_t serial, txn, request;
	uint64_t sent;
	unsigned length;
	uint8_t bytes[QM_REPLY_MAX];
};
struct qm_channel {
	struct qm_client client[QM_SERVICES];
	uint8_t ctl[33];
	unsigned length;
};
struct qm_table {
	struct qm_channel channel[QM_CHANS];
	unsigned issued;
	bool failed;
};

static struct qm_table qm;
static const uint8_t qm_services[] = { DMS_SERVICE, PROBE_UIM };

static unsigned
qm_get16(const uint8_t *p)
{
	return p[0] | p[1] << 8;
}

static void
qm_put16(uint8_t *p, unsigned v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void
qm_header(uint8_t *p, unsigned n, uint8_t service, uint8_t cid)
{
	p[0] = 1;
	qm_put16(p + 1, n - 1);
	p[3] = 0x80;
	p[4] = service;
	p[5] = cid;
}

static bool
qm_peer(unsigned service, struct qm_endpoint *out)
{
	/* Only instance zero, at the address the prior low-power inventory
	 * actually used. The router table is updated on this same thread. */
	uint32_t node = service == PROBE_UIM ? inventory.node : dms.node;
	uint32_t number = service == PROBE_UIM ? inventory.number : dms.number;
	if (!node || !number || node == ROUTER_ALL || number == QRTR_CONTROL || !dms.there ||
	    dms.mode != DMS_LOW_POWER || dms.waiting || (service != DMS_SERVICE && service != PROBE_UIM)) {
		return false;
	}
	for (unsigned i = 0; i < SERVERS_MOST; i++) {
		if (router_servers[i].there && router_servers[i].service == service &&
		    router_servers[i].node == node && router_servers[i].port == number && !(router_servers[i].instance >> 8)) {
			*out = (struct qm_endpoint){ node, number, (uint8_t)router_servers[i].instance };
			return true;
		}
	}
	return false;
}

static void
qm_release(struct qm_client *c)
{
	if (c->port) {
		qrtr_close(c->port);
	}
	memset(c, 0, sizeof(*c));
}

static void
qm_reset(struct qm_channel *channel)
{
	for (unsigned i = 0; i < QM_SERVICES; i++) {
		qm_release(&channel->client[i]);
	}
	channel->length = 0;
}

/* Keep only one mandatory response field. Other TLVs, even those next to a
 * valid firmware version, must never be returned, cached, or printed. */
static void
qm_receive(void *context, uint32_t node, uint32_t port_number, const void *data, size_t n)
{
	struct qm_client *c = context;
	const uint8_t *p = data;
	if (qm.failed || !c->port || !c->request || n < 7 || p[0] != 2 || node != c->peer.node ||
	    port_number != c->peer.number || qm_get16(p + 1) != c->serial || qm_get16(p + 3) != c->request) {
		return;
	}
	uint8_t tag = c->service == PROBE_UIM ? 0x10 : 1;
	size_t size = 0;
	const uint8_t *v = n - 7 == qm_get16(p + 5) ? inventory_field(p + 7, n - 7, tag, &size) : NULL;
	if (!v || !size || size > 255 || since_reset_ms() - c->sent >= DMS_ANSWER_MS) {
		qm.failed = true;
		return;
	}
	unsigned present;
	if (c->service == PROBE_UIM) {
		if (!inventory_cards(v, size, &present) || present || v[8] != inventory.slots) {
			qm.failed = true;
			return;
		}
	} else if (c->request == DMS_GET_OPERATING_MODE) {
		if (size != 1 || *v != DMS_LOW_POWER) {
			qm.failed = true;
			return;
		}
	} else if (c->request != PROBE_REVISION || !inventory_revision(v, size) || size != inventory.revision) {
		qm.failed = true;
		return;
	}

	uint8_t *out = c->bytes;
	c->length = 23 + (unsigned)size;
	qm_header(out, c->length, c->service, c->cid);
	out[6] = 2;
	qm_put16(out + 7, c->txn);
	qm_put16(out + 9, c->request);
	qm_put16(out + 11, c->length - 13);
	out[13] = 2;
	qm_put16(out + 14, 4);
	memset(out + 16, 0, 4);
	out[20] = tag;
	qm_put16(out + 21, (unsigned)size);
	memcpy(out + 23, v, size);
	c->request = 0;
}

/* CTL is local, 8-bit transactions. An invalid request has no response and
 * no effect. CTL never forwards a request, even for a known service. */
static bool
qm_control(struct qm_channel *ch, const uint8_t *f, size_t n)
{
	unsigned id = qm_get16(f + 8);
	if (f[5] || !f[7] || n - 12 != qm_get16(f + 10) || ch->length) {
		return false;
	}
	uint8_t *out = ch->ctl;
	unsigned size = 0;
	if (id == QM_GET || id == QM_RELEASE) {
		if (n != (id == QM_GET ? 16u : 17u) || f[12] != 1 || qm_get16(f + 13) != n - 15 ||
		    (f[15] != DMS_SERVICE && f[15] != PROBE_UIM)) {
			return false;
		}
		struct qm_client *c = &ch->client[f[15] == PROBE_UIM];
		if (id == QM_GET) {
			struct qm_endpoint peer;
			if (c->port || qm.issued >= 254 || !qm_peer(f[15], &peer)) {
				return false;
			}
			c->port = qrtr_open(qm_receive, NULL, c);
			if (!c->port) {
				return false;
			}
			c->service = f[15];
			c->cid = (uint8_t)++qm.issued;
			c->peer = peer;
		} else if (!c->port || f[16] != c->cid) {
			return false;
		}
		out[22] = c->service;
		out[23] = c->cid;
		size = 2;
		if (id == QM_RELEASE) {
			qm_release(c);
		}
	} else if (id == QM_SYNC && n == 12) {
		qm_reset(ch);
	} else if (id == QM_VERSION && n == 12) {
		out[22] = QM_SERVICES;
		for (unsigned i = 0; i < QM_SERVICES; i++) {
			struct qm_endpoint peer;
			if (!qm_peer(qm_services[i], &peer)) {
				return false;
			}
			uint8_t *row = out + 23 + 5 * i;
			row[0] = qm_services[i];
			qm_put16(row + 1, peer.version);
			qm_put16(row + 3, 0);
		}
		size = 1 + 5 * QM_SERVICES;
	} else {
		return false;
	}
	ch->length = size ? 22 + size : 19;
	qm_header(out, ch->length, 0, 0);
	out[6] = 1;
	out[7] = f[7];
	qm_put16(out + 8, id);
	qm_put16(out + 10, ch->length - 12);
	out[12] = 2;
	qm_put16(out + 13, 4);
	memset(out + 15, 0, 4);
	if (size) {
		out[19] = 1;
		qm_put16(out + 20, size);
	}
	return true;
}

static bool
qm_write(unsigned chan, const uint8_t *f, size_t n, uint64_t now)
{
	if (chan >= QM_CHANS || !f || n < 12 || n > 17 || qm.failed || ending || !router_up ||
	    f[0] != 1 || qm_get16(f + 1) != n - 1 || f[3] || f[6]) {
		return false;
	}
	struct qm_channel *ch = &qm.channel[chan];
	if (f[4] == 0) {
		return qm_control(ch, f, n);
	}
	if (n != 13 || ch->length || !qm_get16(f + 7) || qm_get16(f + 11)) {
		return false;
	}
	struct qm_client *c = &ch->client[f[4] == PROBE_UIM];
	unsigned id = qm_get16(f + 9);
	struct qm_endpoint peer;
	if (!c->port || c->request || c->length || c->cid != f[5] || c->service != f[4] || c->serial == UINT16_MAX ||
	    (f[4] == PROBE_UIM ? id != PROBE_CARD_STATUS : id != DMS_GET_OPERATING_MODE && id != PROBE_REVISION) ||
	    !qm_peer(c->service, &peer) || c->peer.node != peer.node || c->peer.number != peer.number || c->peer.version != peer.version) {
		return false;
	}
	/* Construct the whole datagram from the three permitted operations.
	 * A host transaction may repeat. A wire transaction on this port cannot. */
	uint8_t q[7] = {0};
	qm_put16(q + 1, ++c->serial);
	qm_put16(q + 3, id);
	c->request = (uint16_t)id;
	c->txn = (uint16_t)qm_get16(f + 7);
	c->sent = now;
	if (qrtr_send(c->port, c->peer.node, c->peer.number, q, sizeof(q))) {
		qm.failed = true;
		return false;
	}
	return true;
}

static size_t
qm_read(unsigned chan, uint8_t *out, size_t room)
{
	if (chan >= QM_CHANS || !out || qm.failed || ending || !router_up) {
		return 0;
	}
	struct qm_channel *ch = &qm.channel[chan];
	if (ch->length) {
		if (room < ch->length) {
			return 0;
		}
		size_t n = ch->length;
		memcpy(out, ch->ctl, n);
		ch->length = 0;
		return n;
	}
	for (unsigned i = 0; i < QM_SERVICES; i++) {
		struct qm_client *c = &ch->client[i];
		if (c->length) {
			if (room < c->length) {
				return 0;
			}
			size_t n = c->length;
			memcpy(out, c->bytes, n);
			memset(c->bytes, 0, n);
			c->length = 0;
			return n;
		}
	}
	return 0;
}

/* mdm_qmux=1 drives both channels in the kernel. Keep all four local ports
 * distinct until the last reply, then release each through its own channel.
 * No open by a program and no public ABI required for this trial. */
static struct {
	bool running;
	unsigned next, mode, revision_bytes, slots, present;
	uint8_t cid[QM_CHANS][QM_SERVICES];
} qm_trial;

static bool
qm_trial_ctl(unsigned chan, unsigned id, unsigned index, uint64_t now)
{
	uint8_t f[17] = { 1, 0, 0, 0, 0, 0, 0, 1, (uint8_t)id, 0, 0, 0, 1, 0, 0 };
	uint8_t reply[33];
	size_t length = id == QM_GET ? 16 : id == QM_RELEASE ? 17 : 12;
	f[1] = (uint8_t)(length - 1);
	f[10] = (uint8_t)(length - 12);
	if (length > 12) {
		f[13] = (uint8_t)(length - 15);
		f[15] = qm_services[index];
		f[16] = qm_trial.cid[chan][index];
	}
	if (!qm_write(chan, f, length, now)) {
		return false;
	}
	size_t n = qm_read(chan, reply, sizeof(reply));
	if (n < 19 || reply[0] != 1 || qm_get16(reply + 1) != n - 1 || reply[3] != 0x80 || reply[4] || reply[5] ||
	    reply[6] != 1 || reply[7] != f[7] || qm_get16(reply + 8) != id || qm_get16(reply + 10) != n - 12 ||
	    reply[12] != 2 || qm_get16(reply + 13) != 4 || qm_get16(reply + 15) || qm_get16(reply + 17)) {
		return false;
	}
	if (id == QM_VERSION) {
		return n == 33 && reply[22] == 2 && reply[23] == DMS_SERVICE && reply[28] == PROBE_UIM;
	}
	if (n != 24 || reply[19] != 1 || qm_get16(reply + 20) != 2 || reply[22] != f[15] || !reply[23]) {
		return false;
	}
	if (id == QM_GET) {
		qm_trial.cid[chan][index] = reply[23];
		return true;
	}
	return reply[23] == f[16];
}

static void
qm_end(void)
{
	for (unsigned i = 0; i < QM_CHANS; i++) {
		qm_reset(&qm.channel[i]);
	}
	qm_trial.running = false;
}

static void
qm_withdrawn(uint32_t service, uint32_t node, uint32_t number)
{
	if (inventory.qmux && (qm_trial.running || inventory.publish) &&
	    ((service == DMS_SERVICE && node == dms.node && number == dms.number) ||
	    (service == PROBE_UIM && node == inventory.node && number == inventory.number))) {
		qm.failed = true; /* even when the address is advertised again in the same batch */
	}
}

static void
qm_tick(uint64_t now)
{
	static const unsigned ids[] = { DMS_GET_OPERATING_MODE, PROBE_REVISION, PROBE_CARD_STATUS };
	const char *bad = "service or reply";
	if (!qm_trial.running) {
		if (!inventory.publish) {
			return;
		}
		inventory.publish = false;
		qm_trial.running = true;
		for (unsigned i = 0; i < QM_CHANS; i++) {
			if (!qm_trial_ctl(i, QM_VERSION, 0, now) || !qm_trial_ctl(i, QM_GET, 0, now) ||
			    !qm_trial_ctl(i, QM_GET, 1, now)) {
				bad = "CTL or port";
				goto fail;
			}
		}
		say("mdm-qmux: CTL qmux1+qmux2, DMS+UIM, four local clients\n");
	}
	if (qm.failed || !router_up || ending) {
		goto fail;
	}
	while (qm_trial.next < 6) {
		unsigned chan = qm_trial.next / 3;
		unsigned id = ids[qm_trial.next % 3];
		unsigned i = id == PROBE_CARD_STATUS;
		uint8_t cid = qm_trial.cid[chan][i];
		struct qm_client *c = &qm.channel[chan].client[i];
		if (c->request) {
			if (now - c->sent < DMS_ANSWER_MS) {
				return;
			}
			bad = "timeout";
			goto fail;
		}
		unsigned txn = 0x100 + qm_trial.next;
		if (!c->length) {
			uint8_t f[13] = { 1, 12, 0, 0, qm_services[i], cid, 0, (uint8_t)txn, 1, (uint8_t)id, 0, 0, 0 };
			if (!qm_write(chan, f, sizeof(f), now)) {
				bad = "send";
				goto fail;
			}
			return;
		}
		uint8_t r[QM_REPLY_MAX];
		size_t n = qm_read(chan, r, sizeof(r));
		size_t size = 0;
		if (n < 23 || r[0] != 1 || qm_get16(r + 1) != n - 1 || r[3] != 0x80 || r[4] != qm_services[i] ||
		    r[5] != cid || r[6] != 2 || qm_get16(r + 7) != txn || qm_get16(r + 9) != id ||
		    qm_get16(r + 11) != n - 13 || !inventory_field(r + 13, n - 13, i ? 0x10 : 1, &size)) {
			bad = "framing";
			goto fail;
		}
		/* Numeric, immutable observations only. Neither revision text nor
		 * card records become IORegistry properties. */
		if (id == DMS_GET_OPERATING_MODE) {
			qm_trial.mode = r[23];
		} else if (id == PROBE_REVISION) {
			qm_trial.revision_bytes = (unsigned)size;
		} else {
			if (!inventory_cards(r + 23, size, &qm_trial.present) || qm_trial.present) {
				bad = "card";
				goto fail;
			}
			qm_trial.slots = r[31];
		}
		qm_trial.next++;
	}
	for (unsigned i = 0; i < QM_CHANS; i++) {
		if (!qm_trial_ctl(i, QM_RELEASE, 0, now) || !qm_trial_ctl(i, QM_RELEASE, 1, now)) {
			bad = "release";
			goto fail;
		}
	}
	qm_end();
	inventory.publish = true;
	say("mdm-qmux: 6 replies mode=%u revision_present=%u slots=%u present=%u local_clients=0 done\n",
	    qm_trial.mode, (unsigned)(qm_trial.revision_bytes > 0), qm_trial.slots, qm_trial.present);
	return;
fail:
	qm_end();
	qm.failed = true;
	say("mdm-qmux: stopped (%s), replies=%u local_clients=0\n", bad, qm_trial.next);
}
