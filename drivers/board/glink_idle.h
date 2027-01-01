/*
 * A private copy per DSP, included by dsp_link.h. No IPCC interrupt is
 * claimed here. Inbound traffic still needs polling, even when a different
 * client's doorbell is first. Never go beyond four milliseconds.
 */
#ifndef HAKIOS_GLINK_IDLE_H
#define HAKIOS_GLINK_IDLE_H

#define GLINK_QUIET_POLLS       10
#define GLINK_IDLE_MS           4

struct glink_idle_ops {
	uint64_t feature;
	bool (*busy)(void);
};

/* The listener owns these counters. No sender touches them. */
struct glink_poll {
	uint32_t seen, heard, quiet, fast, slow, kicked;
	uint64_t since_us, until_us;
};

static const struct glink_idle_ops *idle_ops;
static uint32_t idle_generation;
static bool idle_armed;
static bool idle_dark_only;
extern bool hakios_alioth_dark(void);

/* Boot-arg glink_idle=1 on alioth: only a link already handed to the system.
 * glink_dark=1 on alioth permits 4 ms waits after ten quiet DSP polls with the display confirmed off.
 * The original all-day option takes precedence. */
static void
glink_idle_start(const struct glink_idle_ops *ops)
{
	const struct hakios_board *b = hakios_board();
	uint32_t mode = 0, dark = 0;

	if (!b || !(b->features & ops->feature) || !b->name || strcmp(b->name, "alioth") ||
	    !b->soc || strcmp(b->soc, "sm8250")) return;
	bool always = PE_parse_boot_argn("glink_idle", &mode, sizeof(mode)) && mode == 1;
	if (!always && (!PE_parse_boot_argn("glink_dark", &dark, sizeof(dark)) || dark != 1)) return;

	/* Publish the policy together with the callbacks at handoff. */
	idle_dark_only = !always;
	__atomic_store_n(&idle_ops, ops, __ATOMIC_RELEASE);
	tell(DSP_LINK ": %s=1: %u ms after %u quiet polls\n",
	    always ? "glink_idle" : "glink_dark", GLINK_IDLE_MS, GLINK_QUIET_POLLS);
}

/* Publish the work before checking for a sleeper. With both sides in the
 * same order either it sees the new generation or we see the armed wait. */
static void
glink_idle_signal(void)
{
	__atomic_add_fetch(&idle_generation, 1, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&idle_armed, __ATOMIC_SEQ_CST)) {
		thread_wakeup((event_t)&idle_generation);
	}
}

static void
glink_idle_kick(void)
{
	if (__atomic_load_n(&idle_ops, __ATOMIC_ACQUIRE)) {
		glink_idle_signal();
	}
}

static void
glink_idle_stop(void)
{
	if (__atomic_exchange_n(&idle_ops, NULL, __ATOMIC_ACQ_REL)) {
		glink_idle_signal();
	}
}

/* Only after glink_pump() and the last queued packet, with glink_lock held.
 * Even a partial message, or an outbound message the DSP has yet to read,
 * keeps the normal cadence. A sender can also have pumped this queue. */
static void
glink_idle_polled(struct glink_poll *p, bool busy)
{
	const struct glink_idle_ops *ops = __atomic_load_n(&idle_ops, __ATOMIC_ACQUIRE);
	if (!ops) return;

	uint32_t sent = __atomic_load_n(&idle_generation, __ATOMIC_ACQUIRE);
	busy = busy || (idle_dark_only && !hakios_alioth_dark()) || p->seen != sent || p->heard != glink.heard ||
	    !glink.up || !glink.agreed || glink.broken || glink.given_up || (ops->busy && ops->busy()) ||
	    smem_word(glink.descriptor + GLINK_THEIR_HEAD) != smem_word(glink.descriptor + GLINK_THEIR_TAIL) ||
	    smem_word(glink.descriptor + GLINK_OUR_HEAD) != smem_word(glink.descriptor + GLINK_OUR_TAIL);
	p->heard = glink.heard;
	p->seen = sent;
	if (busy) {
		p->quiet = 0;
	} else if (p->quiet < GLINK_QUIET_POLLS) {
		p->quiet++;
	}
}

static void
glink_idle_wait(struct glink_poll *p)
{
	const struct glink_idle_ops *ops = __atomic_load_n(&idle_ops, __ATOMIC_ACQUIRE);
	if (!ops) {
		if (p->since_us && !p->until_us) p->until_us = now_us();
		sleep_us(1000);
		return;
	}
	if (!p->since_us) p->since_us = now_us();
	if (p->quiet && idle_dark_only && !hakios_alioth_dark()) p->quiet = 0;
	if (p->quiet < GLINK_QUIET_POLLS || (ops->busy && ops->busy())) {
		p->fast++;
		sleep_us(1000);
		return;
	}

	/* No link or QRTR lock held. A send, lookup or stop after the last
	 * empty poll, including one just before assert_wait_timeout, counts. */
	assert_wait_timeout((event_t)&idle_generation, THREAD_UNINT, GLINK_IDLE_MS, NSEC_PER_MSEC);
	__atomic_store_n(&idle_armed, true, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&idle_generation, __ATOMIC_SEQ_CST) != p->seen ||
	    !__atomic_load_n(&idle_ops, __ATOMIC_ACQUIRE) || (idle_dark_only && !hakios_alioth_dark())) {
		p->quiet = 0;
		clear_wait(current_thread(), THREAD_AWAKENED);
	} else {
		p->slow++;
		thread_block(THREAD_CONTINUE_NULL);
	}
	__atomic_store_n(&idle_armed, false, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&idle_generation, __ATOMIC_ACQUIRE) != p->seen) {
		p->kicked++;
		p->quiet = 0;
	}
}

static void
glink_idle_report(const struct glink_poll *p)
{
	if (p->fast || p->slow || p->kicked) {
		uint64_t end = p->until_us ? p->until_us : now_us();

		tell(DSP_LINK ": glink_idle: 1ms polls %u, 4ms waits %u, kicks at wait %u, elapsed %llu ms\n",
		    p->fast, p->slow, p->kicked, (end - p->since_us) / 1000);
	}
}

#endif /* HAKIOS_GLINK_IDLE_H */
