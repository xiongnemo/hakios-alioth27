/*
 * The other radio board/wifi.c brings up: a QCA6390, which has its firmware's processor on the chip itself, behind a PCIe
 * port of the SoC (feature "wifi-qca6390": the Redmi K40). No DSP of the SoC's has a part in it, and TrustZone none: the
 * port is trained (board/qca6390_pcie.h), the radio is given a context of the SMMU, its boot ROM the firmware over MHI
 * (board/mhi.h), and from there on it is as with the WCN6750: QRTR over a channel, QMI, ath11k (kernel/lx), the station.
 * Part of board/wifi.c, whose log, SMMU context, QRTR and way to Darwin it uses.
 *
 * Boot-arg wifi_step=N performs steps 1 to N of these, then quiets the radio and lets the system start:
 *
 *   1  reads   the port's switches in the global clock controller, the radio's pins, whether RPMh knows its supplies, the
 *              SMMU's match registers; and the port's own registers only if they would answer
 *   2  writes  the radio's six supplies asked for, its enable, the port's clocks and PHY; the link trained and the radio
 *              asked who it is. It can reach no memory
 *   3  writes  a context of the SMMU for the radio's stream, and its firmware given to it, until that says that it runs
 *   4  talks   to the firmware, over MHI's one channel and through ath11k itself: capabilities, memory for it, board data,
 *              calibration, its restart after that. The radio's own registers are not touched, and it is not asked to be a
 *              Wi-Fi radio yet
 *   5  drives  the radio: ath11k for real, up to a scan that only listens. The log has how many access points were heard,
 *              on which channel, how strong and how protected; never a name or an address
 *
 * wifi=1 is all of it for whoever uses the phone, on a thread beside the system's start: 2 to 5 without the scan, the
 * station given to Darwin, the network of fw/network joined if there is that file. Neither is on by itself.
 *
 *   wifi_pause=MS      how long a new step waits after it has said what it is about to do (default 2200: the loader notes the
 *                      end of our log every two seconds, and after a bus that hangs that is all there is)
 *   wifi_new=K         steps K and later are new and wait (default: the last one asked for)
 *   wifi_return=1      when the steps are over, back to the loader instead of starting the system
 *   wifi_mhi_start=1   QCA6390 only (default off, the K40's board.dts turns it on): wait for the QCA6390 mission event and M0, refresh event
 *                      doorbells, start the channels directly and allow one full retry before the driver's handoff.
 *   wifi_off_guard=0   QCA6390 only (default 1): 0 disables the OFF and WLFW endpoint gate, panic GPIO path and checked
 *                      cold reset before training (for comparison only).
 *   wifi_loud=1        with wifi=1: nothing of what the steps and the driver say is kept back
 *
 * Memory: none of the SoC's low addresses is needed and none of a reservation's: ordinary memory of the kernel's, in
 * pieces that are each in one piece, behind the SMMU context, where the radio has 256 MB of addresses from 0xa0000000 and
 * sees nothing else: 5 MB for MHI and the firmware's file, 7.5 MB the firmware runs in, 64 MB for ath11k's rings and
 * buffers. The GPU has an SMMU of its own, and the DSPs contexts of their own in this one.
 *
 * The way out is one, qca_stop(): the driver down (its "mode off"), the link's thread ended, the radio off the
 * bus and in reset with its enable low, the port reset, and only then its context of the SMMU taken away. It is taken after
 * the steps however far they went, at a run's end and, without sleeping or a lock, on a panic's way back to the loader.
 */

/* (board/tlmm.h names a pin's two registers as step 5's constants above do, which end there) */
#undef GPIO_CFG
#undef GPIO_IO
static vm_offset_t qca_pins;
#define HAKIOS_TLMM             qca_pins

#include <kern/sched_prim.h>
#include "mhi.h"
#include "qca6390_pcie.h"
#include "qca6390_power.h"

#define QCA_STEPS               5u

/* Where in the radio's addresses its firmware has the memory it asks for, as the phone's own driver places it; what is
 * handed out one after another goes on behind it. Type 1 it runs in, 4 its calibration (kept over its restart), 3 the
 * program for its smallest sleep (m3.bin). */
static struct {
	uint32_t type, address, size;
	uint8_t *memory;
} qca_firmware_memory[] = {
	{ 1, 0xa1000000u, 0x600000u, NULL }, { 4, 0xa1600000u, 0x100000u, NULL }, { 3, 0xa1880000u, 0x80000u, NULL },
};

static struct {
	bool found;                     /* this board has the radio */
	bool on;                        /* a run of ours is on its way or the radio is up: there is something to stop */
	struct pcie_port port;
	struct hakios_mhi mhi;
	uint8_t *memory;                /* MHI's and the firmware file's, kept for the restarts */
	unsigned long long address;
	uint32_t memory_size;
	struct qca_packet *first, *last;        /* what the radio has said and nobody has read yet */
	unsigned attempt;               /* includes a failed port train */
	bool sync_start, retried;
	unsigned starts;                /* of the firmware, in this run */
	bool off_asked;                 /* the driver has asked the firmware for the mode "off": what it says after is no fault */
} qca;

struct qca_packet {
	struct qca_packet *next;
	uint32_t length;
	uint8_t data[];
};

static LCK_MTX_DECLARE(qca_lock, &wifi_lock_group);     /* MHI's rings, and the list of what came */

/* (for the pieces of this file that are used further up in board/wifi.c) */
static bool
on_pcie(void)
{
	return hakios_board_has(HAKIOS_HAS_WIFI_QCA6390);
}

/* What the driver is told of the kernel's options for this radio: the steps say, not the options for the WCN6750's. */
static bool
qca_option(const char *name, uint32_t *value)
{
	if (strcmp(name, "wifi_lx") == 0) {
		*value = whole || last_step >= QCA_STEPS ? 2 : 1;
	} else if (strcmp(name, "wifi_mhi_start") == 0) {
		*value = qca.sync_start;
	} else if (strcmp(name, "wifi_scan") == 0) {
		*value = !whole && last_step >= QCA_STEPS;
	} else if (strcmp(name, "wifi_station") == 0) {
		*value = whole;
	} else if (strcmp(name, "wifi_join") == 0 || strcmp(name, "wifi_hold") == 0) {
		*value = 0;
	} else {
		return false;
	}
	return true;
}

/* ---- the link's two ends ------------------------------------------------------------------------------ */

/* wifi_irq=1 uses CE and data IRQs. On alioth wifi_irq=2 adds MHI after RX and a transfer edge coincide.
 * After ten quiet looks, wait up to 100 ms. A missed edge restores polling.
 * Attach only after a whole session's calibration and final restart.
 * alioth's PCIe0 MSI controller gives 32 rising-edge SPIs from 768.
 * pcie_msi_on already routes and unmasks vectors 0..2. The copy engines
 * and data path start at vectors 3 and 14, handled separately by lx. */
extern kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *, uint32_t), void *context);
extern void gic_v3_spi_detach(uint32_t intid);
#define QCA_MHI_FIRST   (768u + 32u)
#define QCA_MHI_IDLE_MS 100u
#define QCA_MHI_PROBE   2500u            /* polling looks, about 10 seconds at idle */

/* qca_lock protects the link state. Only the edge counts and wakeup
 * generation are shared with the interrupt handlers, which never touch
 * the device, take the lock or process packets. */
static struct {
	unsigned attached, looks, survey_mode;
	uint32_t edges[3], generation, transfers, received, waits;
	bool verified, survey;
} qca_irq;

static void
qca_irq_kick(void)
{
	__atomic_add_fetch(&qca_irq.generation, 1, __ATOMIC_RELEASE);
	thread_wakeup((event_t)&qca_irq.generation);
}

static void
qca_irq_edge(__unused void *context, uint32_t intid)
{
	unsigned v = intid - QCA_MHI_FIRST;

	if (v < 3) {
		__atomic_add_fetch(&qca_irq.edges[v], 1, __ATOMIC_RELAXED);
		qca_irq_kick();
	}
}

/* Normal thread context only. Detach masks and drains each handler.
 * On panic gic_v3_irq_quiesce masks all attached SPIs without waiting. */
static void
qca_irq_off(const char *why)
{
	if (!qca_irq.attached) {
		return;
	}
	while (qca_irq.attached) {
		gic_v3_spi_detach(QCA_MHI_FIRST + --qca_irq.attached);
	}
	qca_irq_kick();
	tell("wifi: wifi_irq=2 MHI %s, edges=%u/%u/%u verified=%u idle_waits=%u\n", why,
	    qca_irq.edges[0], qca_irq.edges[1], qca_irq.edges[2], (unsigned)qca_irq.verified,
	    __atomic_load_n(&qca_irq.waits, __ATOMIC_RELAXED));
	qca_irq.verified = false;
}

static void
qca_irq_start(void)
{
	const struct hakios_board *b = hakios_board();
	uint32_t requested = 0;
	bool survey = hakios_wifi_option("wifi_irq_stats") != 0;

	if (!whole || !PE_parse_boot_argn("wifi_irq", &requested, sizeof(requested)) ||
	    (requested != 2 && !(requested <= 1 && survey)) ||
	    !b || !b->name || strcmp(b->name, "alioth") || !b->soc || strcmp(b->soc, "sm8250") ||
	    !(b->features & HAKIOS_HAS_WIFI_QCA6390) || b->wifi.radio_model != LX_RADIO_QCA6390 ||
	    b->pcie.msi_register != 0x17a10040 ||
	    b->pcie.msi_spi != QCA_MHI_FIRST - 32 || mhi_event_rings[MHI_CHANNEL_EVENTS].vector != 2) {
		return;
	}
	lck_mtx_lock(&qca_lock);
	if (!ending && !leaving && link_wanted && link_runs && qca.on && qca.mhi.open && qca.mhi.ready &&
	    qca.port.master && qca.port.msi && !qca_irq.attached) {
		qca_irq.survey = survey;
		qca_irq.survey_mode = requested;
		if (requested != 2) {
			lck_mtx_unlock(&qca_lock);
			return;
		}
		for (unsigned v = 0; v < 3; v++) {
			if (gic_v3_spi_attach(QCA_MHI_FIRST + v, true, qca_irq_edge, NULL) != KERN_SUCCESS) {
				qca_irq_off("partial attachment");
				tell("wifi: wifi_irq=2 cannot attach MHI vector %u, keep polling\n", v);
				lck_mtx_unlock(&qca_lock);
				return;
			}
			qca_irq.attached++;
		}
		qca_irq.transfers = __atomic_load_n(&qca_irq.edges[2], __ATOMIC_ACQUIRE);
		qca_irq.received = qca.mhi.received;
		qca_irq.looks = 0;
		tell("wifi: wifi_irq=2 MHI INTIDs 800-802 attached, polling until a transfer edge and RX coincide\n");
	}
	lck_mtx_unlock(&qca_lock);
}

/* An edge alone may be a send completion. A receive alone may have
 * been found by polling. Require both since the previous look before
 * extending the idle wait. A missed receive revokes that extension. */
static bool
qca_irq_idle(unsigned quiet_looks)
{
	if (!qca_irq.attached) {
		return false;
	}
	if (!qca.mhi.open || qca.mhi.broken) {
		qca_irq_off("link down");
		return false;
	}
	uint32_t transfers = __atomic_load_n(&qca_irq.edges[2], __ATOMIC_ACQUIRE);
	if (qca.mhi.received != qca_irq.received) {
		if (transfers == qca_irq.transfers && qca_irq.verified) {
			qca_irq_off("RX without transfer edge, keep polling");
			return false;
		}
		if (!qca_irq.verified && transfers != qca_irq.transfers) {
			qca_irq.verified = true;
			tell("wifi: wifi_irq=2 MHI transfer edge and RX observed, idle wait at most %u ms\n", QCA_MHI_IDLE_MS);
		}
		qca_irq.received = qca.mhi.received;
	}
	qca_irq.transfers = transfers;
	if (!qca_irq.verified && ++qca_irq.looks >= QCA_MHI_PROBE) {
		qca_irq_off("unconfirmed, keep polling");
	}
	return qca_irq.verified && quiet_looks > 10 && !ending;
}

static void
qca_irq_wait(uint32_t before)
{
	/* An edge or send between the look and the wait must not be lost. */
	assert_wait_timeout((event_t)&qca_irq.generation, THREAD_UNINT, QCA_MHI_IDLE_MS, NSEC_PER_MSEC);
	if (link_wanted && __atomic_load_n(&qca_irq.generation, __ATOMIC_ACQUIRE) == before) {
		__atomic_add_fetch(&qca_irq.waits, 1, __ATOMIC_RELAXED);
		thread_block(THREAD_CONTINUE_NULL);
	} else {
		clear_wait(current_thread(), THREAD_AWAKENED);
	}
}

/* qca_lock is the common gate for the window, MHI worker and QRTR
 * senders. A hard IRQ only schedules work. The lock also drains any
 * window transaction that passed the earlier off_asked test. Keep the
 * ring memory pinned until PERST, but retire ALL device access now. */
static void
qca_seal(const char *reason)
{
	if (qca.port.sealed) return;
	qca.port.sealed = true;
	qca.mhi.ready = false;
	(void)mhi_break(&qca.mhi, reason);
	hakios_barrier();
	tell("wifi-start: attempt=%u endpoint closed (%s)\n", qca.attempt, reason);
}

/* lx_qmi_send_request marks OFF before draining CE/DP workers. A racing
 * RESUME_TX or another service's message must not consume the last send.
 * ath11k qmi.c puts mandatory mode TLV 1 first, optional HW debug after it.
 * The bytes here are our own v1 QRTR frame (qrtr_out_packet). */
static bool
qca_is_off(const void *data, uint32_t length)
{
	const struct qrtr_header *h = data;
	const uint8_t *qmi = (const uint8_t *)(h + 1);
	static const uint8_t mode[] = { 1, 4, 0, 4, 0, 0, 0 };

	return length >= sizeof(*h) + 14 && h->type == QRTR_DATA && h->size >= 14 &&
	    h->size <= length - sizeof(*h) && qmi[0] == 0 && qmi[3] == 0x22 && qmi[4] == 0 &&
	    (uint32_t)(qmi[5] | qmi[6] << 8) == h->size - 7 && !memcmp(qmi + 7, mode, sizeof(mode));
}

/* The link may also disappear unsolicited. Notice the control packet
 * before returning the RX slot or acknowledging the event ring, not
 * later when qrtr_input delivers the queued service notification. */
static bool
qca_disconnect(const uint8_t *data, uint32_t length)
{
	struct qrtr_header h;
	uint32_t at;
	struct qrtr_control ctl = { 0 };

	if (qrtr_frame(data, length, &h, &at) != QRTR_FRAME_OK || h.to_port != QRTR_CONTROL ||
	    h.size < sizeof(ctl.command)) return false;
	memcpy(&ctl, data + at, h.size < sizeof(ctl) ? h.size : sizeof(ctl));
	return ctl.command == QRTR_BYE || (ctl.command == QRTR_DEL_SERVER &&
	    h.size >= sizeof(ctl) && ctl.words[0] == SERVICE_WLFW);
}

/* (from mhi_look(), with the lock held) */
static void
qca_message(__unused void *context, const uint8_t *data, uint32_t length)
{
	if (qca.port.guard && qca_disconnect(data, length)) qca_seal("WLFW disconnect");
	struct qca_packet *packet = kalloc_data(sizeof(*packet) + length, Z_WAITOK);

	if (packet == NULL) {
		return;                         /* (the router's messages are asked for again, or run out) */
	}
	packet->next = NULL;
	packet->length = length;
	memcpy(packet->data, data, length);
	if (qca.last != NULL) {
		qca.last->next = packet;
	} else {
		qca.first = packet;
	}
	qca.last = packet;
}

/* One of QRTR's messages to the radio: five seconds at the most for a free place. 0, or an errno. */
static int
qca_send(const void *data, uint32_t length)
{
	const char *problem = NULL;

	if (length > MHI_MESSAGE_MOST) {
		return EMSGSIZE;
	}
	for (unsigned ms = 0; ms < 5000; ms++) {
		lck_mtx_lock(&qca_lock);
		bool final = qca.port.guard && qca.off_asked;
		if (!qca.mhi.open || (final && !qca_is_off(data, length))) {
			lck_mtx_unlock(&qca_lock);
			return ENOTCONN;
		}
		problem = mhi_send(&qca.mhi, data, length);
		if (!problem && qca_irq.attached) {
			qca_irq_kick();
		}
		if (problem != NULL && strcmp(problem, MHI_SAYS_FULL) == 0) {
			(void)mhi_look(&qca.mhi);    /* not posted yet */
		} else if (final) {
			/* The low TX doorbell is the last MMIO. Never unlock
			 * between it and sealing, even on an ambiguous error. */
			qca_seal(problem ? "OFF failed" : "OFF sent");
		}
		lck_mtx_unlock(&qca_lock);
		if (problem == NULL) {
			return 0;
		}
		if (strcmp(problem, MHI_SAYS_FULL) != 0) {
			return EIO;
		}
		sleep_ms(1);
	}
	return EAGAIN;
}

/* The services the radio had are gone with its firmware: whoever looked one up is told. Not from the link's thread. */
static void
qca_services_gone(void)
{
	lck_mtx_lock(&qrtr_calling);
	for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {
		bool gone;

		lck_mtx_lock(&qrtr_lock);
		gone = qrtr_servers[i].there;
		qrtr_servers[i].there = false;
		lck_mtx_unlock(&qrtr_lock);
		if (gone) {
			qrtr_tell(qrtr_servers[i].service, qrtr_servers[i].instance, qrtr_servers[i].node, qrtr_servers[i].port, false);
		}
	}
	qrtr_peer = 0;
	lck_mtx_unlock(&qrtr_calling);
}

/* One reader, the MHI link thread. Neither a timer nor another wakeup.
 * MHI entries are control-link events, not ath11k data packets. CE and
 * DP count delivered interrupts, including those coalesced by the worker.
 * Durations are in us. wait_us spans the explicit polling sleep or IRQ
 * wait, including scheduler delay, and is not subtracted to estimate CPU. */
struct qca_sample {
	struct hakios_lx_irq_stats lx;
	uint64_t at;
	uint32_t mode, starts, edges, entries, rx, waits, attached, verified;
};

struct qca_survey {
	struct qca_sample last;
	uint64_t wait_us;
	uint32_t looks;
	bool primed;        /* Mode 0 and a zero timestamp are both valid. */
};

/* Capture only the link's counters under qca_lock. */
static bool
qca_survey_look(struct qca_survey *s, struct qca_sample *next, uint64_t at)
{
	if (s->primed && s->last.starts == qca.starts && s->last.mode == qca_irq.survey_mode) {
		s->looks++;
		if (at - s->last.at < 10000000) return false;
	}
	*next = (struct qca_sample){
		.at = at, .mode = qca_irq.survey_mode, .starts = qca.starts,
		.attached = qca_irq.attached, .verified = qca_irq.verified,
		.entries = qca.mhi.events_taken, .rx = qca.mhi.received,
		.waits = __atomic_load_n(&qca_irq.waits, __ATOMIC_RELAXED),
	};
	for (unsigned v = 0; v < 3; v++) {
		next->edges += __atomic_load_n(&qca_irq.edges[v], __ATOMIC_RELAXED);
	}
	return true;
}

/* -1 means the source was absent, restarted or moved backwards. */
static long long
qca_delta(uint64_t prev, uint64_t cur)
{
	return cur == UINT64_MAX || cur < prev ? -1 : (long long)(cur - prev);
}

static void
qca_survey_report(struct qca_survey *s, struct qca_sample *n)
{
	const struct qca_sample *p = &s->last;

	hakios_lx_irq_snapshot(&n->lx);       /* no qca_lock while sampling worker threads or printing */
	if (s->primed && n->starts == p->starts && n->mode == p->mode) {
		bool same = n->lx.vectors == p->lx.vectors;
		tell("wifi-irq: mode=%u span_us=%llu looks=%u wait_us=%llu idle_waits=%u mhi_irq=%u mhi_entries=%u mhi_rx=%u "
		    "attached=%u verified=%u ce_irq=%lld dp_irq=%lld link_cpu_us=%lld irq_cpu_us=%lld rings_cpu_us=%lld\n",
		    n->mode, (unsigned long long)(n->at - p->at), s->looks, (unsigned long long)s->wait_us,
		    n->waits - p->waits, n->edges - p->edges, n->entries - p->entries, n->rx - p->rx,
		    n->attached, n->verified,
		    same && (n->lx.vectors & 0x1ff8) ? qca_delta(p->lx.ce, n->lx.ce) : -1LL,
		    same && (n->lx.vectors >> 14) ? qca_delta(p->lx.dp, n->lx.dp) : -1LL,
		    qca_delta(p->lx.link_us, n->lx.link_us), qca_delta(p->lx.irq_us, n->lx.irq_us),
		    n->lx.rings_generation == p->lx.rings_generation ? qca_delta(p->lx.rings_us, n->lx.rings_us) : -1LL);
	}
	s->last = *n;
	s->primed = true;
	s->wait_us = s->looks = 0;
}

/* A millisecond between looks, four after ten quiet ones, unless there is a verified wakeup. */
static void
qca_thread(__unused void *parameter, __unused wait_result_t result)
{
	struct qca_survey survey = { 0 };
	unsigned quiet_looks = 0;
	bool said = false;

	while (link_wanted) {
		struct qca_packet *packet;
		const char *broken = NULL;

		lck_mtx_lock(&qca_lock);
		uint32_t generation = qca_irq.attached ? __atomic_load_n(&qca_irq.generation, __ATOMIC_ACQUIRE) : 0;
		if (qca.mhi.open) {
			rest_count(REST_MHI_LOOK);
			broken = mhi_look(&qca.mhi);
		}
		packet = qca.first;
		qca.first = qca.last = NULL;
		quiet_looks = packet != NULL ? 0 : quiet_looks + 1;
		bool wait_for_irq = qca_irq_idle(quiet_looks) && !broken;
		struct qca_sample sample;
		bool measure = qca_irq.survey && !ending;
		bool due = measure && qca_survey_look(&survey, &sample, now_us());
		lck_mtx_unlock(&qca_lock);
		if (due) qca_survey_report(&survey, &sample);
		if (broken != NULL && !said) {
			said = true;
			printf("wifi: the radio's link: %s (state %#x, environment %u)%s\n", broken, qca.mhi.state, qca.mhi.environment,
			    qca.off_asked ? ": it was asked to switch off, and this is how it does" : "");
			if (!qca.off_asked) {
				tell("wifi: THE RADIO'S LINK IS GONE: %s\n", broken);
			}
		}
		said = said && broken != NULL;
		while (packet != NULL) {
			struct qca_packet *next = packet->next;

			lck_mtx_lock(&qrtr_calling);
			qrtr_input(packet->data, packet->length);
			lck_mtx_unlock(&qrtr_calling);
			kfree_data(packet, sizeof(*packet) + packet->length);
			packet = next;
		}
		lck_mtx_lock(&qrtr_calling);
		qrtr_fresh();
		lck_mtx_unlock(&qrtr_calling);
		uint64_t before = measure ? now_us() : 0;
		if (wait_for_irq) {
			qca_irq_wait(generation);
		} else {
			sleep_ms(quiet_looks > 10 ? 4 : 1);
		}
		if (measure) survey.wait_us += now_us() - before;
	}
	link_thread_is = NULL;                  /* (see link_thread()) */
	link_runs = false;
	thread_terminate(current_thread());
}

/* ---- the radio, started and stopped ------------------------------------------------------------------- */

static struct cmd_db_entry const *
qca_supply(unsigned i)
{
	return cmd_db_there() ? hakios_cmd_db_find(cmd_db, CMD_DB_SIZE, hakios_board()->wifi.rail[i], CMD_DB_VRM, NULL) : NULL;
}

/*
 * The radio's supplies asked for, each at the voltage the phone's tree has and on; the mode is left as it is, as some of
 * them feed others too. Asked for until the phone restarts: a supply taken away from under somebody else's part is worse
 * than one that stays on. (All looked up before the first is asked for.)
 */
static bool
qca_supplies(void)
{
	if (!cmd_db_there()) {
		return false;
	}
	need(&rsc);
	return qca6390_power(cmd_db, rsc.base, false, step);
}

/* The link up and the radio found: from the pins on, as after a restart of the phone or after pcie_quiet(). */
static const char *
qca_port_up(void)
{
	const char *problem;

	lck_mtx_lock(&qca_lock);
	qca.attempt++;
	tell("wifi-start: attempt=%u step=%u port reset and train sync=%u\n", qca.attempt, step, (unsigned)qca.sync_start);
	problem = pcie_hold(&qca.port);

	if (problem == NULL && !qca_supplies()) {
		problem = "the radio's supplies are not all there";
	}
	if (problem == NULL && (problem = pcie_train(&qca.port)) == NULL) {
		printf("wifi: %u: the port's domain and clocks are on, its PHY is ready, THE LINK IS UP: Gen%u, %u lane (status %#x)\n",
		    step, qca.port.link >> 16 & 0xf, qca.port.link >> 20 & 0x3f, qca.port.link);
		problem = pcie_find_radio(&qca.port);
	}
	if (problem != NULL) {
		printf("wifi: %u: the port: %s (the last word looked at: %#x at %#x)\n", step, problem, qca.port.read, qca.port.at);
	}
	tell("wifi-start: attempt=%u port %s\n", qca.attempt, problem ? problem : "link up, enumerated");
	lck_mtx_unlock(&qca_lock);
	return problem;
}

/* This is also the gate for the last status read after a timeout. */
static bool
qca_access(void)
{
	return qca.port.enumerated && pcie_endpoint(&qca.port);
}

/* The radio off the bus and in reset, whatever it was doing; its context of the SMMU stays (qca_stop() takes it away). */
static void
qca_port_down(void)
{
	bool answered = false, asked = qca.port.master;        /* (it may have been reading and writing our memory) */

	if (!leaving) {
		qca_irq.survey = false;       /* mhi_begin() clears the ring counters on restart */
		qca_irq_off("radio down");
	}
	/* The 300 ms mode-off timeout is translated to ENETRESET in lx.
	 * It is not permission to poll RESET for a further 250 ms. Also
	 * cover an aborted send and shutdown during an unfinished start. */
	if (qca.port.guard && (qca.off_asked || qca.port.spin || (ending && whole)))
		qca_seal(qca.port.spin ? "panic" : "shutdown");
	bool skip = qca.port.sealed;
	if (asked && !qca.port.spin && !skip) {
		answered = mhi_stop(&qca.mhi);
		if (qca.port.lost) tell("wifi: MHI reset: link lost, skipping the remaining BAR accesses\n");
	}
	qca.mhi.open = qca.mhi.ready = false;
	pcie_quiet(&qca.port);
	if (!leaving && whole)
		tell("wifi-start: attempt=%u port down lost=%u MHI reset=%s\n", qca.attempt, (unsigned)qca.port.lost,
		    !asked ? "unused" : skip ? "skipped" : answered ? "answered" : "unconfirmed");
	if (asked) {
		if (qca.port.spin) {
			tell("wifi: %u: the radio is off the bus: MHI reset skipped on panic\n", step);
			return;
		}
		if (skip) return;
		printf("wifi: %u: the radio is off the bus: MHI's reset %s, the radio in reset, its enable low, the port reset\n", step,
		    answered ? "answered" : "not answered (its reset pin ends it all the same)");
	}
}

/*
 * The radio's stream given its context of the SMMU, and MHI's memory shown to it: once, and used again by a restart, as the
 * radio is in reset between. The port's clocks run (the SMMU's part for it runs from them), and the radio may make no
 * request yet. Where it raises its interrupts goes to *msi and *data.
 */
static const uint8_t *
qca_shown(uint64_t *size, unsigned long long *msi, uint32_t *data)
{
	const struct hakios_board *b = hakios_board();
	const uint8_t *file = hakios_image_file(b->wifi.firmware, b->wifi.image, size, NULL);
	uint32_t spi = 0;

	if (file == NULL || mhi_memory_size(*size) == 0) {
		printf("wifi: %u: the radio's firmware is not in the small image, or no such file: %s/%s, %llu bytes\n", step,
		    b->wifi.firmware, b->wifi.image, file == NULL ? 0 : *size);
		return NULL;
	}
	if (!hakios_wifi_radio_msi(msi, data, &spi)) {
		printf("wifi: %u: the SMMU gives the radio no context\n", step);
		return NULL;
	}
	if (qca.memory == NULL) {
		qca.memory = lx_os_radio_memory(mhi_memory_size(*size), &qca.address);
		qca.memory_size = qca.memory != NULL ? mhi_memory_size(*size) : 0;
	}
	if (qca.memory_size != mhi_memory_size(*size)) {
		printf("wifi: %u: no memory in one piece for the firmware\n", step);
		return NULL;
	}
	return file;
}

/* The firmware loaded and running, its link not opened yet. The port is up. */
static const char *
qca_firmware_up(void)
{
	unsigned long long msi = 0;
	uint32_t data = 0;
	uint64_t size = 0, began = now_us();
	const uint8_t *file = qca_shown(&size, &msi, &data);
	const char *problem;

	if (file == NULL) {
		return "no firmware, or no memory for it";
	}
	lck_mtx_lock(&qca_lock);
	if (qca.port.guard && (qca.port.sealed || !qca.port.enumerated || ending)) {
		lck_mtx_unlock(&qca_lock);
		return "the port is closed";
	}
	problem = mhi_begin(&qca.mhi, qca.port.bar, qca.memory, qca.address, size, RADIO_ADDRESSES, RADIO_ADDRESSES + RADIO_ADDRESSES_SIZE,
	    qca_access, qca.sync_start);
	qca.mhi.ending = &ending;
	qca.mhi.message = qca_message;
	if (problem == NULL && (problem = pcie_radio_power(&qca.port)) == NULL && (problem = pcie_msi_on(&qca.port, msi, data)) == NULL &&
	    (problem = pcie_let_go(&qca.port, RADIO_STREAM)) == NULL) {
		tell("wifi-start: attempt=%u firmware BHI\n", qca.attempt);
		problem = mhi_load(&qca.mhi, file);
	}
	tell("wifi-start: attempt=%u firmware %s ee=%u status=%#x\n", qca.attempt,
	    problem ? problem : "running", qca.mhi.environment, qca.mhi.status);
	if (problem != NULL) {
		uint32_t at = qca.mhi.bhi + BHI_ERROR;

		printf("wifi: %u: MHI: %s (its last word %#x, environment %u)\n", step, problem, qca.mhi.status, qca.mhi.environment);
		if (qca.mhi.bhi <= 0x1000 - 0x40 && !(qca.mhi.bhi & 3) && qca_access()) {
			printf("wifi: %u: the boot ROM's error %#x, and %#x %#x %#x\n", step, mhi_reg(&qca.mhi, at), mhi_reg(&qca.mhi, at + 4),
			    mhi_reg(&qca.mhi, at + 8), mhi_reg(&qca.mhi, at + 12));
		}
		lck_mtx_unlock(&qca_lock);
		return problem;
	}
	qca.starts++;
	qca.off_asked = false;
	lck_mtx_unlock(&qca_lock);
	printf("wifi: %u: THE RADIO'S FIRMWARE RUNS (%llu bytes in %u pieces; environment %u), %llu ms after its first piece was given\n",
	    step, size, (qca.mhi.image_size + MHI_PIECE - 1) / MHI_PIECE, qca.mhi.environment, (now_us() - began) / 1000);
	return NULL;
}

/* The channel opened, and hello said to everybody on it. The services the firmware has come by themselves after that. */
static const char *
qca_channel_up(void)
{
	struct qrtr_control hello = { .command = QRTR_HELLO };
	const char *problem;
	int error;

	lck_mtx_lock(&qca_lock);
	tell("wifi-start: attempt=%u open channels\n", qca.attempt);
	problem = mhi_open(&qca.mhi);
	if (problem) {
		struct hakios_mhi *m = &qca.mhi;
		uint32_t *cmd = mhi_words(m, m->commands), *er = mhi_words(m, m->events);

		tell("wifi-start: attempt=%u %s lost=%u cmd=%u ch=%u status=%#x ee=%u event=%u state=%u CR=%u/%u ER0=%u/%u\n",
		    qca.attempt, problem, (unsigned)qca.port.lost, m->cmd, m->channel, m->status, m->environment,
		    m->ee_event, m->state, mhi_slot(m, m->command_ring, MHI_COMMAND_SLOTS, mhi_get_address(cmd + 7)),
		    m->command_slot, mhi_slot(m, m->event_ring[0], mhi_event_rings[0].entries, mhi_get_address(er + 7)), m->event_read[0]);
	}
	lck_mtx_unlock(&qca_lock);
	if (problem != NULL) {
		printf("wifi: %u: MHI's channel: %s (status %#x)\n", step, problem, qca.mhi.status);
		return problem;
	}
	qrtr_hellos = 1;                                /* (ours goes first; the radio's is not answered with another) */
	error = qrtr_out_packet(QRTR_HELLO, QRTR_CONTROL, 0xffffffffu, QRTR_CONTROL, &hello, sizeof(hello));
	tell("wifi-start: attempt=%u open, hello=%d\n", qca.attempt, error);
	printf("wifi: %u: MHI's channel is open (%u from us, %u to us), and hello is %s\n", step, MHI_OUT, MHI_IN,
	    error == 0 ? "said" : "NOT said");
	return error == 0 ? NULL : "hello cannot be said";
}

/* The memory the firmware runs in, at its places; once, and before what is handed out behind it. */
static bool
qca_memory_up(void)
{
	for (unsigned i = 0; i < sizeof(qca_firmware_memory) / sizeof(qca_firmware_memory[0]); i++) {
		unsigned long long address = 0;

		if (qca_firmware_memory[i].memory != NULL) {
			continue;
		}
		if (RADIO_ADDRESSES + radio_space.next > qca_firmware_memory[i].address) {
			printf("wifi: %u: the radio's addresses are taken past %#x already\n", step, qca_firmware_memory[i].address);
			return false;
		}
		radio_space.next = qca_firmware_memory[i].address - RADIO_ADDRESSES;
		qca_firmware_memory[i].memory = lx_os_radio_memory(qca_firmware_memory[i].size, &address);
		if (qca_firmware_memory[i].memory == NULL || address != qca_firmware_memory[i].address) {
			printf("wifi: %u: no memory in one piece for the firmware to run in (%u KB)\n", step, qca_firmware_memory[i].size >> 10);
			return false;
		}
	}
	return true;
}

/*
 * The run's end for the radio, from wherever it is: see the top. With `leaving' it is the panic's way: no lock, no sleep,
 * and nobody to speak to.
 */
static void
qca_stop(const char *why)
{
	if (!qca.on) {
		return;
	}
	printf("wifi: %u: %s: the radio is stopped\n", step, why);
	if (!leaving) {
		hakios_lx_stop();                       /* (the driver, if it is up: the network left, the firmware's mode "off") */
		link_wanted = false;
		if (hakios_wifi_option("wifi_irq") == 2) {
			qca_irq_kick();
		}
		for (unsigned ms = 0; ms < 8000 && link_runs; ms++) {
			sleep_ms(1);
		}
		printf("wifi: %u: the link: %s; MHI sent %u and received %u messages, QRTR %u and %u datagrams; the firmware was started %u "
		    "time(s)\n", step, link_runs ? "THE THREAD DOES NOT END" : "down", qca.mhi.sent, qca.mhi.received, qrtr_out, qrtr_in,
		    qca.starts);
		lck_mtx_lock(&qca_lock);
	}
	qca.port.spin = qca.mhi.spin = leaving;
	qca_port_down();
	if (!leaving) {
		while (qca.first != NULL) {
			struct qca_packet *packet = qca.first;

			qca.first = packet->next;
			kfree_data(packet, sizeof(*packet) + packet->length);
		}
		qca.last = NULL;
		lck_mtx_unlock(&qca_lock);
		qca_services_gone();
	}
	/* nobody is left on the stream: what still came would go nowhere, then the context is given back */
	radio_stream_to_fault();
	radio_space_off();
	qca.on = false;
}

/* ---- for the driver (board/lx.c) ---------------------------------------------------------------------- */

/* The firmware's processor: up, or started now (after hakios_wifi_radio_down()). 0, or an errno. */
int
hakios_wifi_radio_up(void)
{
	if (!on_pcie() || !qca.on || ending) return ENXIO;
	lck_mtx_lock(&qca_lock);
	bool already = qca.mhi.open;
	lck_mtx_unlock(&qca_lock);
	if (already) return 0;
	printf("wifi: %u: the driver wants the firmware started again\n", step);
	if (qca_port_up() != NULL || ending || qca_firmware_up() != NULL || ending || qca_channel_up() != NULL) {
		lck_mtx_lock(&qca_lock);
		qca_port_down();
		lck_mtx_unlock(&qca_lock);
		return EIO;
	}
	return 0;
}

/* ... and stopped, its memory kept: the driver has no more to say to it, or will start it again. */
void
hakios_wifi_radio_down(void)
{
	if (!on_pcie() || !qca.on) {
		return;
	}
	lck_mtx_lock(&qca_lock);
	qca_port_down();
	lck_mtx_unlock(&qca_lock);
	qca_services_gone();
}

/* The driver asks for the mode "off" next: the firmware's answer to that is that it falls silent. */
void
hakios_wifi_radio_off_asked(void)
{
	lck_mtx_lock(&qca_lock);
	qca.off_asked = true;
	lck_mtx_unlock(&qca_lock);
}

/* The radio's window, mapped; 0: the link is not up. */
uintptr_t
hakios_wifi_radio_registers(uint32_t *size)
{
	*size = BAR_SIZE;
	uintptr_t bar = 0;

	lck_mtx_lock(&qca_lock);
	if (on_pcie() && qca.mhi.open && !(qca.port.guard && qca.off_asked) && qca_access()) bar = qca.port.bar;
	lck_mtx_unlock(&qca_lock);
	return bar;
}

/* Only from the sleeping ath11k bus path, never a hard IRQ. A cached
 * BAR from before calibration confers no permission. Serialize with
 * qca_port_down and re-check the link at each endpoint transaction. */
int
lx_os_radio_io(unsigned select, unsigned offset, unsigned write, unsigned *value)
{
	int error = ENXIO;

	if ((offset & 3) || offset >= BAR_SIZE || !value) return EINVAL;
	lck_mtx_lock(&qca_lock);
	if (!qca.mhi.open || qca.off_asked || !qca.port.master || !qca.port.enumerated) goto out;
	if (select) {
		pcie_ep_write(&qca.port, qca.port.bar + RADIO_WINDOW_SELECT, select);
		(void)pcie_ep_read(&qca.port, qca.port.bar + RADIO_WINDOW_SELECT);
	}
	if (write) {
		hakios_barrier();
		pcie_ep_write(&qca.port, qca.port.bar + offset, *value);
	} else {
		uint32_t word = pcie_ep_read(&qca.port, qca.port.bar + offset);
		*value = qca.port.lost ? 0 : word;
	}
	if (!qca.port.lost) {
		error = 0;
	} else {
		(void)mhi_break(&qca.mhi, "PCIe link lost");
		tell("wifi-start: attempt=%u lost link in the driver, window closed\n", qca.attempt);
	}
out:
	lck_mtx_unlock(&qca_lock);
	return error;
}

/* Memory the firmware has asked for, by its type: ours, and its address for the radio. The same each time. 0, or an errno. */
int
hakios_wifi_radio_firmware_memory(uint32_t type, uint64_t size, void **memory, unsigned long long *address)
{
	for (unsigned i = 0; i < sizeof(qca_firmware_memory) / sizeof(qca_firmware_memory[0]); i++) {
		if (qca_firmware_memory[i].type == type) {
			if (qca_firmware_memory[i].memory == NULL || size == 0 || size > qca_firmware_memory[i].size) {
				printf("wifi: %u: the firmware wants %llu KB of memory of type %u; there are %u\n", step, size >> 10, type,
				    qca_firmware_memory[i].memory != NULL ? qca_firmware_memory[i].size >> 10 : 0);
				return ENOMEM;
			}
			*memory = qca_firmware_memory[i].memory;
			*address = qca_firmware_memory[i].address;
			return 0;
		}
	}
	printf("wifi: %u: the firmware wants memory of type %u, which nothing here knows\n", step, type);
	return ENODEV;
}

/* ---- the steps ---------------------------------------------------------------------------------------- */

static void
qca_show_pin(const char *what, unsigned pin)
{
	uint32_t cfg = rd(GPIO_CFG(pin)), io = rd(GPIO_IO(pin));

	printf("wifi: %u: gpio%u (%s): configuration %#x: function %u, pull %u, %u mA, %s; reads %u\n", step, pin, what, cfg,
	    (cfg >> 2) & 15, cfg & 3, (((cfg >> 6) & 7) + 1) * 2, (cfg & CFG_OUTPUT) ? (io & 2 ? "DRIVES HIGH" : "DRIVES LOW") :
	    "an input", io & 1);
}

static bool
qca_step_look(void)
{
	static const char *const clocks[6] = { "slave Q2A", "slave AXI", "master AXI", "configuration AHB", "auxiliary", "PIPE" };
	const struct hakios_board *b = hakios_board();
	unsigned missing = 0;
	const char *dark;

	announce("read the PCIe port's switches in the global clock controller and the radio's pins (both always answer); nothing "
	    "is written");
	printf("wifi: %u: the port's power domain %#x (bit 31: it has power), its reset %#x, its PHY's %#x, the votes for its clocks "
	    "%#x\n", step, rd(qca.port.gcc + b->pcie.gdscr), rd(qca.port.gcc + b->pcie.reset), rd(qca.port.gcc + b->pcie.phy_reset),
	    rd(qca.port.gcc + b->pcie.vote_register));
	for (unsigned i = 0; i < 6; i++) {
		uint32_t branch = rd(qca.port.gcc + b->pcie.branch[i]);

		printf("wifi: %u: the port's %s clock %#x: %s\n", step, clocks[i], branch, branch & PCIE_BIT(31) ? "stands still" : "runs");
	}
	qca_show_pin("the radio's enable", b->wifi.enable);
	qca_show_pin("the link's reset, low: in reset", b->wifi.perst);
	qca_show_pin("the link's clock request", b->wifi.clkreq);
	qca_show_pin("the link's wake", b->wifi.wake);

	announce("look the radio's supplies up in the boot loader's list of RPMh's resources (memory, not registers)");
	for (unsigned i = 0; i < b->wifi.rail_count; i++) {
		const struct cmd_db_entry *entry = qca_supply(i);

		missing += entry == NULL;
		printf("wifi: %u: RPMh %s \"%s\" (%#x), wanted at %u mV\n", step, entry != NULL ? "has" : "HAS NO", b->wifi.rail[i],
		    entry != NULL ? entry->address : 0, b->wifi.rail_mv[i]);
	}

	dark = pcie_dark(&qca.port);
	if (dark != NULL) {
		printf("wifi: %u: the port's own registers are NOT read: %s, and nobody would answer\n", step, dark);
	} else {
		uint32_t link;

		announce("the port has power and its clocks run (a kernel before this one, or the firmware, left them on): read its "
		    "link's state");
		link = rd(qca.port.dbi + DBI_LINK);
		printf("wifi: %u: the port's training %#x, its link's status %#x: the link is %s\n", step,
		    rd(qca.port.parf + PARF_LTSSM), link, link != PCIE_NOBODY && (link & DBI_LINK_ACTIVE) ? "UP" : "down");
	}
	smmu_look();
	printf("wifi: %u: %s\n", step, missing ? "A SUPPLY OF THE RADIO'S IS NOT RPMh's: the board file has it wrong" :
	    "the survey is done: every supply is known, and nothing was written");
	return missing == 0;
}

/* One pre-HELLO retry for the whole start. No QRTR peer, driver
 * worker or receiver exists yet. Keep the SMMU and allocated memory,
 * clear any early packets and let mhi_begin rebuild every context.
 * Calibration restarts have their own loop in lx_bus, never nest it. */
static bool
qca_retry(void)
{
	if (!whole || !qca.sync_start || qca.retried || ending || leaving || link_runs) return false;
	qca.retried = true;
	tell("wifi-start: retry 1/1 before HELLO, port reset and firmware reload\n");
	lck_mtx_lock(&qca_lock);
	qca_port_down();
	while (qca.first) {
		struct qca_packet *packet = qca.first;
		qca.first = packet->next;
		kfree_data(packet, sizeof(*packet) + packet->length);
	}
	qca.last = NULL;
	lck_mtx_unlock(&qca_lock);
	sleep_ms(100);
	return !ending && !leaving && !qca_port_up();
}

static bool
qca_step_link(void)
{
	uint32_t window;

	announce("WRITES: the radio held in reset, its supplies asked of RPMh, its enable high, the PCIe port's power domain, "
	    "clocks and PHY on, the link trained, the radio asked who it is (it may reach no memory)");
	snprintf(last_write, sizeof(last_write), "step %u switched the radio's supplies and its port on", step);
	qca.on = true;
	if (qca_port_up() && !qca_retry()) return false;
	lck_mtx_lock(&qca_lock);
	if (qca.port.guard && (ending || qca.port.sealed || !qca.port.enumerated)) {
		lck_mtx_unlock(&qca_lock);
		return false;
	}
	window = pcie_ep_read(&qca.port, qca.port.bar + MHI_REG_VERSION);
	uint32_t bhi = pcie_ep_read(&qca.port, qca.port.bar + MHI_REG_BHI);
	uint32_t ee = bhi <= 0x1000 - 0x40 && !(bhi & 3) ?
	    pcie_ep_read(&qca.port, qca.port.bar + bhi + BHI_ENVIRONMENT) : 99;
	bool lost = qca.port.lost;
	lck_mtx_unlock(&qca_lock);
	printf("wifi: %u: A QCA6390 IS BEHIND THE LINK (17cb:1101), its window open at %#x: MHI's version there %#x, environment %u\n", step,
	    hakios_board()->pcie.bar, window, ee);
	return !lost || qca_retry();
}

static bool
qca_step_firmware(void)
{
	announce("WRITES: a context of the SMMU for the radio's stream, 5 MB of ours shown to it and nothing else, then the radio's "
	    "firmware to its boot ROM: from here on the radio reads and writes that memory by itself");
	snprintf(last_write, sizeof(last_write), "step %u gave the radio a context of the SMMU and its firmware", step);
	if (whole) {
		unsigned long long msi;
		uint32_t data;
		uint64_t size;

		/* (all the memory of a whole session now, while pieces of that size are easy to find) */
		if (qca_shown(&size, &msi, &data) == NULL || !qca_memory_up() || hakios_lx_prepare() != 0) {
			tell("wifi: NO MEMORY FOR THE RADIO in one piece: it is not brought up\n");
			return false;
		}
	}
	return !qca_firmware_up() || (qca_retry() && !ending && !qca_firmware_up());
}

static bool
qca_link_up(void)
{
	thread_t thread;

	qrtr_in = qrtr_out = 0;
	if (qca.sync_start && qca_channel_up() != NULL) {
		/* An open channel means a HELLO was already attempted. */
		if (!qca.mhi.broken || qca.mhi.sent || !qca_retry() || ending || qca_firmware_up() || qca_channel_up()) return false;
	}
	link_wanted = link_runs = true;
	if (kernel_thread_start(qca_thread, NULL, &thread) != KERN_SUCCESS) {
		link_wanted = link_runs = false;
		printf("wifi: %u: no thread\n", step);
		return false;
	}
	link_thread_is = thread;
	thread_deallocate(thread);
	if (!qca.sync_start && qca_channel_up() != NULL) {
		return false;
	}
	for (unsigned ms = 0; ms < 5000 && !ending; ms++) {
		for (unsigned i = 0; i < sizeof(qrtr_servers) / sizeof(qrtr_servers[0]); i++) {
			lck_mtx_lock(&qrtr_lock);
			bool there = qrtr_servers[i].there && qrtr_servers[i].service == SERVICE_WLFW;
			uint32_t node = qrtr_servers[i].node;
			lck_mtx_unlock(&qrtr_lock);
			if (there) {
				printf("wifi: %u: THE FIRMWARE'S SERVICE FOR A WI-FI DRIVER IS THERE (%#x at node %u), %u ms after hello\n",
				    step, SERVICE_WLFW, node, ms);
				return true;
			}
		}
		sleep_ms(1);
	}
	printf("wifi: %u: the firmware does not tell of its service for a Wi-Fi driver\n", step);
	return false;
}

/* The driver: with wifi_lx=1 up to where the firmware is ready for it, with 2 for real (kernel/lx/src/lx_bus.c). */
static bool
qca_driver(void)
{
	int error = hakios_lx_start();

	radio_space_faults();
	printf("wifi: %u: the driver's start returns %d\n", step, error);
	return error == 0;
}

static bool
qca_step_talk(void)
{
	announce("give the firmware the memory it runs in (7.5 MB), open MHI's channel for the IPC router and say hello; a thread of "
	    "ours listens from here on");
	if (!qca_memory_up() || hakios_lx_prepare() != 0 || !qca_link_up()) {
		return false;
	}
	if (last_step > step) {
		return true;                            /* (the driver's own exchange is the next step's: once is enough) */
	}
	announce("ath11k's own exchange with the firmware: capabilities, memory, board data, calibration, and the firmware started "
	    "again after it; the radio's registers are neither read nor written, and mission mode is not asked for");
	if (!qca_driver()) {
		return false;
	}
	printf("wifi: %u: THE FIRMWARE IS READY for a driver: exchange, calibration and restart done\n", step);
	return true;
}

static bool
qca_step_drive(void)
{
	announce(whole ? "hand the radio to ath11k" : "hand the radio to ath11k: THE RADIO'S REGISTERS ARE WRITTEN and it is a Wi-Fi "
	    "radio, for one scan that only listens; no name and no address of what it hears is said");
	snprintf(last_write, sizeof(last_write), "step %u handed the radio to ath11k", step);
	return qca_driver();
}

static bool(*const qca_steps[QCA_STEPS])(void) = { qca_step_look, qca_step_link, qca_step_firmware, qca_step_talk, qca_step_drive };

/* The steps from `first' to last_step; the last that was done, or 0. */
static uint32_t
qca_run(uint32_t first)
{
	uint32_t done = 0;

	for (step = first; step <= last_step; step++) {
		if (ending || !qca_steps[step - 1]()) {
			printf("wifi: step %u: %s\n", step, ending ? "the run ends: not done" : "FAILED; the steps after it are not attempted");
			break;
		}
		printf("wifi: step %u: done\n", step);
		done = step;
	}
	step = done;
	return done;
}

/* wifi=1, on a thread beside the system's start */
static void
qca_whole_thread(__unused void *parameter, __unused wait_result_t result)
{
	uint64_t began = now_us();

	if (qca_run(2) == QCA_STEPS) {
		qca_irq_start();
		tell("wifi: THE RADIO IS UP, %llu.%llu s after the kernel began on it\n", (now_us() - began) / 1000000,
		    (now_us() - began) / 100000 % 10);
		join_given(began);
	} else {
		if (ending) {
			tell("wifi: the run ends before the radio is up (%llu s in): it is not brought up further\n", (now_us() - began) / 1000000);
		} else {
			tell("wifi: THE RADIO DID NOT COME UP, %llu s in. The last of what was said on the way:\n", (now_us() - began) / 1000000);
			say_kept();
		}
		lck_mtx_lock(&dsp_lock);
		qca_stop("it did not come up");
		lck_mtx_unlock(&dsp_lock);
	}
	whole_runs = false;
	thread_terminate(current_thread());
}

/* Called from hakios_wifi_init() on a board with this radio: nothing is read or written unless a boot-arg asks. */
static void
qca_init(void)
{
	const struct hakios_board *b = hakios_board();
	uint32_t on = 0, back = 0, done;
	thread_t thread;

	PE_parse_boot_argn("wifi_step", &last_step, sizeof(last_step));
	PE_parse_boot_argn("wifi", &on, sizeof(on));
	if (last_step == 0 && on == 0) {
		return;
	}
	if (last_step == 0 && on != 1) {
		printf("wifi: wifi=%u is not understood: wifi=1 turns the radio on, wifi_step=N (1 to %u) goes the first N steps of that and "
		    "switches it off again\n", on, QCA_STEPS);
		return;
	}
	if (b->pcie.parf == 0 || b->clocks.gcc == 0 || b->rpmh.cmd_db == 0 || b->rpmh.rsc == 0 || b->pins.tlmm == 0 || b->smmu.apps == 0) {
		printf("wifi: disabled: the SoC file does not say where the PCIe port, the clock controller, RPMh, the pins and the SMMU are "
		    "(pcie { }, clocks { }, rpmh { }, pins { }, smmu { })\n");
		return;
	}
	apps_smmu.phys = b->smmu.apps;
	rsc.phys = b->rpmh.rsc;
	uint32_t sync = 0, guard = 1;
	qca.port.guard = !PE_parse_boot_argn("wifi_off_guard", &guard, sizeof(guard)) || guard != 0;
	qca.port.sealed = qca.port.guard;
	qca.sync_start = PE_parse_boot_argn("wifi_mhi_start", &sync, sizeof(sync)) && sync == 1;
	qca_pins = ml_io_map(b->pins.tlmm, TLMM_SIZE);
	if (qca_pins == 0 || !pcie_map(&qca.port)) {
		printf("wifi: the PCIe port's registers cannot be mapped\n");
		return;
	}
	hakios_qmi_set_transport(&qrtr_ops);
	radio_space.wanted = 2;
	if (last_step == 0) {
		uint64_t size = 0;

		if (hakios_image_file(b->wifi.firmware, b->wifi.image, &size, NULL) == NULL) {
			printf("wifi: wifi=1, but the radio's firmware is not in the small image (%s/%s): no Wi-Fi\n", b->wifi.firmware,
			    b->wifi.image);
			return;
		}
		last_step = QCA_STEPS;
		whole = whole_runs = true;
		quiet = !(PE_parse_boot_argn("wifi_loud", &back, sizeof(back)) && back);
		hakios_lx_net_early();
		pause_ms = 0;
		new_from = QCA_STEPS + 1;
		if (kernel_thread_start(qca_whole_thread, NULL, &thread) != KERN_SUCCESS) {
			whole_runs = false;
			tell("wifi: no thread: the radio is not brought up\n");
			return;
		}
		thread_deallocate(thread);
		tell("wifi: the radio is being brought up beside the system's start (wifi=1)\n");
		return;
	}
	last_step = last_step > QCA_STEPS ? QCA_STEPS : last_step;
	new_from = last_step;
	PE_parse_boot_argn("wifi_new", &new_from, sizeof(new_from));
	PE_parse_boot_argn("wifi_pause", &pause_ms, sizeof(pause_ms));
	printf("wifi: a QCA6390 on PCIe: steps up to %u of %u; from %u on each waits %u ms after it has said what it is about to do\n",
	    last_step, QCA_STEPS, new_from, pause_ms);
	whole_runs = true;                              /* (a run that ends meanwhile waits for the step, hakios_wifi_stop()) */
	done = qca_run(1);
	new_from = QCA_STEPS + 1;
	lck_mtx_lock(&dsp_lock);
	qca_stop("the steps are over");
	lck_mtx_unlock(&dsp_lock);
	whole_runs = false;
	printf("wifi: over after step %u of %u; the radio is %s; %s\n", done, last_step, last_step > 1 ? "off" : "as it was found",
	    last_write);
	back = 0;
	if (PE_parse_boot_argn("wifi_return", &back, sizeof(back)) && back) {
		printf("wifi: back to the loader (wifi_return)\n");
		loader_return();
	}
	printf("wifi: the system goes on starting\n");
}
