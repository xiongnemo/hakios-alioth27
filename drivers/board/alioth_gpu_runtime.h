/*
 * K40 only. Included in adreno.c below the watch-only queue checks.
 * The guard timer runs under BoardGPU's submission lock. No HFI interrupt
 * handler shares these queues. Do not wait on a busy GPU to boost it.
 */
#ifndef HAKIOS_ALIOTH_GPU_RUNTIME_H
#define HAKIOS_ALIOTH_GPU_RUNTIME_H

static struct {
	struct alioth_gpu_policy policy;
	struct hfi_vote_epoch epoch;
	unsigned confirmed, transitions;
	uint32_t fence, pending, completed, measured, last_request, last_level;
	uint64_t ticks, at, report;
	struct alioth_gpu_sample observed;
	int32_t raw[2];
	uint64_t gap_ms, sensor_gap_ms, age_ms;
	unsigned prior, asked;
	uint64_t touch_at, touch_cutoff;
	bool sampled, tested, published, touch_enabled, frame_top, resumed;
} dvfs;

/* gGPULock serialises all calls, including the guard timer. The only
 * permitted unguarded operation is a readback on a board running solely
 * at its boot frequency. It never permits a vote. */
static bool rest_policy_prepared, rest_policy_disabled, rest_guard_restart;
static uint32_t rest_policy_fence;

/* The timing ring is shared by all clients. A tag is only valid for
 * one complete fence at one confirmed rate. Reusing a slot, changing
 * rates or waiting more than a guard timeout invalidates its evidence.
 * Keep this outside the counters reset by the statistics readers. */
static struct {
	uint32_t fence, generation;
	uint64_t issued_ms;
} frame_jobs[GPU_TIMES];
static unsigned frame_peak_us, frame_latest_slow_us;
static uint64_t frame_seen_ms, frame_latest_slow_ms;

static void
alioth_frame_tag(uint32_t fence, bool compositor)
{
	unsigned slot = fence % GPU_TIMES;
	frame_jobs[slot].fence = compositor ? fence : 0;
	if (compositor) {
		frame_jobs[slot].generation = dvfs.transitions;
		frame_jobs[slot].issued_ms = now_us() / 1000;
	}
}

static unsigned
alioth_frame_hz(void)
{
	return __atomic_load_n(&alioth_panel_fast, __ATOMIC_ACQUIRE) ? 120 : 60;
}

static bool dvfs_live(void);

static void
alioth_frame_done(uint32_t fence, uint64_t ticks)
{
	unsigned slot = fence % GPU_TIMES;
	if (!fence || frame_jobs[slot].fence != fence) return;
	frame_jobs[slot].fence = 0;
	uint64_t ms = now_us() / 1000;
	bool valid = !dvfs.policy.locked && dvfs.transitions == frame_jobs[slot].generation &&
	    ticks <= 19200u * ALIOTH_GPU_TIMEOUT_MS && ms - frame_jobs[slot].issued_ms <= ALIOTH_GPU_TIMEOUT_MS;
	if (alioth_frame_log) {
		/* Last verified GX clock, not a fresh count. A vote anywhere
		 * between tagging and collection makes attribution ambiguous,
		 * even if two votes returned to the original level. */
		bool known = valid && dvfs_live() && dvfs.confirmed && dvfs.measured;
		hakios_tl("tl: GX %u hz=%u level=%u gen=%u\n", fence, known ? dvfs.measured : 0,
		    known ? dvfs.confirmed : 0, dvfs.transitions);
	}
	if (!alioth_frame_enabled || !valid) return;
	unsigned us = (unsigned)(ticks * 10 / 192);
	/* The old maximum can age out just before the poll. Preserve the
	 * latest qualifying completion without refreshing it on a cheap job. */
	if (alioth_gpu_frame_slow(us, alioth_frame_hz())) {
		frame_latest_slow_us = us;
		frame_latest_slow_ms = ms;
	}
	if (ms - frame_seen_ms > ALIOTH_GPU_PERIOD_MS || us > frame_peak_us) {
		frame_peak_us = us;
		frame_seen_ms = ms;
	}
}

static unsigned
alioth_frame_peak(uint64_t ms)
{
	if (ms - frame_seen_ms <= ALIOTH_GPU_PERIOD_MS) return frame_peak_us;
	return ms - frame_latest_slow_ms <= ALIOTH_GPU_PERIOD_MS ? frame_latest_slow_us : 0;
}

/* A gesture is one DOWN, not every motion sample. A burst gets one
 * request on its second compositor job. Fast lightweight redraws alone
 * cannot keep renewing it. Both times are in the now_us() time base. */
static struct {
	uint32_t duration_us;
	uint64_t down, last_submit, start, report;
	bool fast, finger, pending;
	unsigned downs, pairs, late, blocked;
} boost;

bool
hakios_alioth_gpu_boost_enabled(void)
{
	return boost.duration_us != 0;
}

/* A CPU thermal cut cancels the extra request, including its tail.
 * The independent GPU sensor ceiling is checked in policy_step too. */
static bool
boost_active(uint64_t now)
{
	if (!boost.start || now < boost.start || now - boost.start >= boost.duration_us) return false;
	return hakios_thermal_step(NULL) == 0;
}

/* The board policy and explicit trials share the same start checks,
 * guard timer, reply validation, measured clock and locked fallback. */
static void
alioth_runtime_start(const struct hakios_board *b)
{
	uint32_t mode = 0, cap = 0;
	if (!alioth_board(b) || !alioth_runtime_args(&mode, &cap)) return;
	if (!cap || !hakios_alioth_gpu_guard_requested() || alioth_hfi_watch || speed_bin != 2 ||
	    __atomic_load_n(&gpu_opp_state, __ATOMIC_ACQUIRE) != OPP_STAGED || gpu_opp.boot_index != 1 ||
	    gpu_opp.requested_khz != ALIOTH_GPU_FLOOR_KHZ || gpu_opp.measured_hz < 304500000 ||
	    gpu_opp.measured_hz >= 305500000 || hfi_number != 5 || !hfi ||
	    !alioth_gpu_policy_init(&dvfs.policy, b, mode, cap)) {
		printf("alioth-dvfs: refused mode=%u max=%u bin=%u, check startup evidence and guard options\n",
		    mode, cap, speed_bin);
		return;
	}
	/* Boot-arg adreno_hot=N: the GPU's speed is held back from N degrees on (60 to 80, default 70), not raised above N - 5,
	 * and drops to the floor at N + 10. */
	/* Boot-arg adreno_rearm=1 (default) permits eight K40 sensor recoveries at 305 MHz (40 cool polls, at least 10 s after STOP), 0 latches the floor. */
	uint32_t rearm = 1;
	if (PE_parse_boot_argn("adreno_rearm", &rearm, sizeof(rearm))) dvfs.policy.rearm = rearm == 1;
	uint32_t trip = 0;
	(void)alioth_gpu_policy_warmer(&dvfs.policy, ALIOTH_GPU_HOT);
	if (PE_parse_boot_argn("adreno_hot", &trip, sizeof(trip))) {
		printf("alioth-dvfs: adreno_hot=%u %s\n", trip, alioth_gpu_policy_warmer(&dvfs.policy, trip) ? "taken" : "refused (60 to 80)");
	}
	/* Boot-arg adreno_boost=MS in K40 load mode requests the safe ceiling for 1..500 ms on physical DOWN
	 * or the first two backboardd submissions less than 12 ms apart. Default 0. Thermal cuts take priority. */
	bzero(&boost, sizeof(boost));
	uint32_t duration = 0;
	if (mode == ALIOTH_GPU_LOAD && PE_parse_boot_argn("adreno_boost", &duration, sizeof(duration)) && duration) {
		if (duration <= 500) boost.duration_us = duration * 1000;
		printf("alioth-boost: %s ms=%u max=%u pair_us=12000\n",
		    boost.duration_us ? "armed" : "refused", duration, cap);
	}
	dvfs.touch_enabled = mode == ALIOTH_GPU_LOAD && alioth_runtime_touch_requested();
	alioth_frame_enabled = mode == ALIOTH_GPU_LOAD && gpu_exact && alioth_runtime_frame_requested();
	dvfs.frame_top = alioth_frame_enabled && alioth_runtime_frame_top();
	alioth_frame_log = alioth_runtime_log_hz();
	dvfs.confirmed = 1;
	dvfs.measured = gpu_opp.measured_hz;
	__atomic_store_n(&dvfs_last_hz, dvfs.measured, __ATOMIC_RELEASE);
	__atomic_store_n(&dvfs_armed, true, __ATOMIC_RELEASE);
	if (dvfs.frame_top) printf("adreno_frame_top=1 enabled for verified 120 Hz compositor demand\n");
	printf("alioth-dvfs: armed mode=%u max=%u bin=%u period_ms=%u boot_hz=%u\n",
	    mode, cap, speed_bin, ALIOTH_GPU_PERIOD_MS, dvfs.measured);
}

static bool
dvfs_running(void)
{
	return !__atomic_load_n(&dvfs_quiesced, __ATOMIC_ACQUIRE) &&
	    __atomic_load_n(&gpu_opp_state, __ATOMIC_ACQUIRE) == OPP_READY &&
	    gpu_kept && gmu_talks && gmu_runs && core_is_on && core_runs && !gpu_gx_lost && hfi && gmu.base;
}

static bool
dvfs_live(void)
{
	return hakios_alioth_gpu_guard_requested() && dvfs_running();
}

static bool
dvfs_counter_live(bool restarting)
{
	if (!restarting) return dvfs_live();
	/* The command processor and IOKit service need not be running
	 * during the pre-SQE restart test. Never apply this to a vote. */
	return !__atomic_load_n(&dvfs_quiesced, __ATOMIC_ACQUIRE) &&
	    gmu_runs && gmu_talks && core_is_on && !gpu_gx_lost && gmu.base;
}

/* The two windows take about 0.11 and 0.85 ms. Keep a time bound and a
 * poll bound even on a broken counter. Unlike a bring-up measurement,
 * no sleeps, logging, changes to quiet, or waiting on the thermal task. */
static uint32_t
dvfs_count(uint32_t control, uint32_t ticks, uint64_t began, bool restarting)
{
	const vm_offset_t ctl = gcc.base + GCC_MEASURE_CTL;
	control &= ~(MEASURE_RUN | MEASURE_CLEAR | 0xfffffu);
	wr(ctl, control | MEASURE_CLEAR);
	spin_us(10);
	if (!dvfs_counter_live(restarting)) return MEASURE_FAILED;
	wr(ctl, control | ticks);
	if (!dvfs_counter_live(restarting)) return MEASURE_FAILED;
	wr(ctl, control | ticks | MEASURE_RUN);
	uint64_t start = now_us();
	for (unsigned i = 0; i < 500 && dvfs_counter_live(restarting); i++) {
		spin_us(5);
		uint64_t now = now_us();
		if (!dvfs_counter_live(restarting) || now - start > 2500 || now - began > 5000) break;
		uint32_t status = rd(gcc.base + GCC_MEASURE_STATUS);
		if (!dvfs_counter_live(restarting)) break;
		if (status & MEASURE_DONE) {
			wr(ctl, control | ticks);
			return status & 0x1ffffff;
		}
	}
	return MEASURE_FAILED;
}

struct dvfs_reading {
	uint32_t brief, full;
	const char *reason;
	bool repeatable;
};

/* Same selects, dividers and arithmetic as measure_locked(). Caller owns
 * measure_lock. This counter measures GX, independently of the HFI reply. */
static uint32_t
dvfs_clock(struct dvfs_reading *r, uint64_t began, bool restarting)
{
	*r = (struct dvfs_reading){ .reason = "inactive" };
	const vm_offset_t regs[] = { gpucc.base + GPUCC_DEBUG_MUX, gpucc.base + GPUCC_DEBUG_DIV,
	    gpucc.base + GPUCC_DEBUG_CBCR, gcc.base + GCC_DEBUG_MUX, gcc.base + GCC_DEBUG_DIV,
	    gcc.base + GCC_DEBUG_CBCR, gcc.base + GCC_XO_DIV4_CBCR, gcc.base + GCC_MEASURE_CTL };
	uint32_t old[8];
	if (!dvfs_counter_live(restarting) || !gcc.base || !gpucc.base) return 0;
	for (unsigned i = 0; i < 8; i++) {
		if (!dvfs_counter_live(restarting)) return 0;
		old[i] = rd(regs[i]);
	}
	if (old[7] & MEASURE_RUN) {
		r->reason = "counter-busy";
		return 0;
	}
	uint32_t mux[] = { (old[0] & ~0xffu) | GPUCC_DEBUG_GX_GFX3D, (old[1] & ~0xfu) | 1,
	    old[2] | CBCR_ENABLE, (old[3] & ~0x3ffu) | GCC_DEBUG_MUX_GPUCC, (old[4] & ~0xfu) | 1,
	    old[5] | CBCR_ENABLE, old[6] | CBCR_ENABLE };
	for (unsigned i = 0; i < 7 && dvfs_counter_live(restarting); i++) wr(regs[i], mux[i]);
	uint32_t brief = dvfs_counter_live(restarting) ? dvfs_count(old[7], 512, began, restarting) : MEASURE_FAILED;
	uint32_t full = brief != MEASURE_FAILED && dvfs_counter_live(restarting) ? dvfs_count(old[7], 4096, began, restarting) : MEASURE_FAILED;
	/* A panic resets the GMU and cannot wait for this lock. No device
	 * access after reset. Ordinary teardown waits for the service lock. */
	for (int i = 7; i >= 0 && gmu_runs && core_is_on && !gpu_gx_lost; --i) {
		if (__atomic_load_n(&dvfs_quiesced, __ATOMIC_ACQUIRE)) return 0;
		wr(regs[i], old[i]);
	}
	if (!dvfs_counter_live(restarting)) return 0;
	r->brief = brief;
	r->full = full;
	r->repeatable = true;
	if (full == MEASURE_FAILED) {
		r->reason = brief == MEASURE_FAILED ? "short-no-done" : "long-no-done";
		return 0;
	}
	if (!brief || full <= brief) {
		r->reason = "stale-count";
		return 0;
	}
	uint64_t hz = ((uint64_t)full * 10 + 15) * 4800000 / (4096 * 10 + 35) * 4;
	uint64_t initial = ((uint64_t)brief * 10 + 15) * 4800000 / (512 * 10 + 35) * 4;
	/* Reject a stale first sample or a clock still slewing between windows. */
	if (hz > 1000000000) {
		r->reason = "range";
		r->repeatable = false;
		return 0;
	}
	if (initial < hz - hz / 50 || initial > hz + hz / 50) {
		r->reason = "windows-apart";
		return 0;
	}
	r->repeatable = false;
	r->reason = "ok";
	return (uint32_t)hz;
}

/* The firmware has accepted the startup request, but the service may
 * still be unpublished. This is a readback only; never arm a policy. */
static bool
rest_clock_powered(void)
{
	return dvfs_counter_live(true) &&
	    (rd(gmu.base + GMU_CM3_FW_INIT_RESULT) & (GMU_STARTED_MASK | GMU_FAILED)) == GMU_STARTED &&
	    dvfs_counter_live(true) && !(rd(gmu.base + GMU_SPTPRAC_PWR_CLK_STATUS) & 0xc0);
}

static uint32_t
rest_wake_clock(void)
{
	struct dvfs_reading count = { .reason = "inactive" };
	if (!lck_mtx_try_lock(&measure_lock)) return 0;
	uint64_t began = now_us();
	uint32_t hz = rest_clock_powered() ? dvfs_clock(&count, began, true) : 0;
	/* A GX grant can lead the settled clock. Repeat only a disagreeing
	 * pair of completed windows, never a missing ACK, a missing DONE,
	 * a coherent wrong clock or a vote. Keep the original deadline. */
	bool again = !hz && !strcmp(count.reason, "windows-apart") &&
	    now_us() - began < 3500 && rest_clock_powered();
	if (again) {
		spin_us(50);
		if (rest_clock_powered()) hz = dvfs_clock(&count, began, true);
	}
	if (hz && !rest_clock_powered()) hz = 0;
	lck_mtx_unlock(&measure_lock);
	if (again || hz < 304500000 || hz >= 305500000)
		hakios_say("gpu-rest: restart count=%s second_pair=%u hz=%u\n", count.reason, (unsigned)again, hz);
	return hz;
}

static bool
dvfs_good_rate(unsigned level, uint32_t hz)
{
	uint32_t want = gpu_opp.levels[level - 1].khz * 1000u;
	/* One percent is much smaller than any spacing in the five-row table. */
	return hz >= want - want / 100 && hz <= want + want / 100;
}

/* One command, one deadline, one exact echo. The fallback can be behind an
 * unread command. Change epochs only with confirmed, empty queues. Leave
 * a sequence for the final floor request and one for PREPARE_SLUMBER. */
static bool
dvfs_exchange(unsigned level, bool fallback, struct hfi_transaction *tx)
{
	static uint32_t copy[HFI_RING_WORDS]; /* under gGPULock, off kernel stack */
	struct hfi_cursor a[HFI_QUEUES], b[HFI_QUEUES];
	dvfs.published = false;
	if (!dvfs_live() || !hfi_watch_heads(a)) return false;
	hakios_barrier();
	if (!hfi_watch_heads(b) || hfi_watch_compare(a, b) == HFI_WATCH_INVALID ||
	    hfi_ring_used(a[2]) || (!fallback && (hfi_ring_used(a[0]) || hfi_ring_used(a[1]))) ||
	    hfi_number >= (fallback ? 0xffeu : HFI_VOTE_LAST + 1u) ||
	    !dvfs_live() || (rd(gmu.base + GMU_CM3_FW_INIT_RESULT) & GMU_FAILED)) return false;

	volatile uint32_t *out = (volatile uint32_t *)((vm_offset_t)hfi + HFI_QUEUE_AT(0));
	const volatile uint32_t *in = (const volatile uint32_t *)((vm_offset_t)hfi + HFI_QUEUE_AT(1));
	/* A timeout may leave the previous command unread, or its answer
	 * queued. Never accept an answer present before its own request. */
	if (hfi_ring_used(a[0])) {
		unsigned p = a[0].read;
		if (!dvfs.last_request || hfi_ring_used(a[0]) != 4 || out[p] != dvfs.last_request ||
		    out[p + 1] != 1 || out[p + 2] != dvfs.last_level || out[p + 3] != HFI_NO_INDEX) return false;
	}
	if (hfi_ring_used(a[1])) {
		if (!dvfs.last_request || hfi_ring_used(a[1]) != 4 || (in[a[1].read + 1] >> 20) != hfi_number) return false;
	}
	/* Reuse follows a full epoch of confirmed, strictly ordered commands.
	 * No timeout, fallback, nonempty queue or unexpected reply can wrap. */
	if (!fallback && hfi_number == HFI_VOTE_LAST) {
		if (!hfi_vote_rollover(&dvfs.epoch, &hfi_number, dvfs_live(), a, b)) return false;
		if (!alioth_default_cap) printf("alioth-dvfs: rollover previous=%u next=%u changes=%u\n",
		    HFI_VOTE_LAST, HFI_VOTE_SEED + 1, dvfs.transitions);
	}
	tx->issued = hfi_number;
	if (!hfi_tx_begin(tx, dvfs_live(), a[0], HFI_GX_BW_PERF_VOTE, 4, now_us(), 3000)) return false;
	const uint32_t pos = a[0].write;
	/* All slots start on a four-word boundary. Only one DDR table row,
	 * as on the K40's earlier port. The CPU-side DDR vote is separate. */
	out[pos] = tx->request;
	out[pos + 1] = 1;
	out[pos + 2] = level;
	out[pos + 3] = HFI_NO_INDEX;
	hakios_barrier();
	uint64_t now = now_us();
	if (!dvfs_live() || now >= tx->deadline_us ||
	    (level > dvfs.confirmed && now / 1000 - dvfs.at >= ALIOTH_GPU_PERIOD_MS)) return false;
	dvfs.published = true;
	dvfs.last_request = tx->request;
	dvfs.last_level = level;
	hfi_number = tx->issued;
	hfi->queue[0].write = tx->next_write;
	hakios_barrier();
	if (!dvfs_live()) return false;
	wr(gmu.base + GMU_HOST2GMU_INTR_SET, 1);

	for (unsigned polls = 0; polls < 300 && dvfs_live(); ++polls) {
		spin_us(10);
		if (!dvfs_live() || now_us() >= tx->deadline_us) break;
		uint32_t irq = rd(gmu.base + GMU_GMU2HOST_INTR_INFO);
		if (!dvfs_live() || (rd(gmu.base + GMU_CM3_FW_INIT_RESULT) & GMU_FAILED)) return false;
		if (!dvfs_live()) return false;
		if (!(irq & 1)) continue;
		wr(gmu.base + GMU_GMU2HOST_INTR_CLR, 1);
		hakios_barrier();
		if (!hfi_watch_heads(a)) return false;
		uint32_t used = hfi_ring_used(a[1]);
		if (used == HFI_RING_WORDS) return false;
		hakios_barrier();
		for (uint32_t i = 0; i < used; ++i) {
			uint32_t index = (a[1].read + i) % HFI_RING_WORDS;
			copy[index] = in[index];
		}
		hakios_barrier();
		if (!dvfs_live() || !hfi_watch_heads(b) || hfi_watch_compare(a, b) == HFI_WATCH_INVALID) return false;
		enum hfi_tx_state state = hfi_tx_poll(tx, true, now_us(), a[1], copy, HFI_RING_WORDS);
		if (state == HFI_TX_EXPIRED || state == HFI_TX_INVALID) return false;
		hakios_barrier();
		hfi->queue[1].read = a[1].write;
		hakios_barrier();
		if (state != HFI_TX_WAIT) return state == HFI_TX_ACK && !hfi_ring_used(a[0]) && !hfi_ring_used(a[2]);
	}
	tx->state = HFI_TX_EXPIRED;
	return false;
}

/* A valid ACK means the GMU accepted the request. Record a new operating
 * point only when the independent GX clock is also in range. */
static bool
dvfs_vote(unsigned level, bool fallback)
{
	struct hfi_transaction tx = { 0 };
	uint64_t start = now_us();
	bool ack = dvfs_exchange(level, fallback, &tx);
	uint64_t reply = now_us() - start;
	struct dvfs_reading first = { .reason = "no-ack" }, next = { .reason = "none" };
	uint32_t hz = ack && dvfs_live() ? dvfs_clock(&first, start + reply, false) : 0;
	/* The reply can precede a settled GX clock. Only reacquire a failed
	 * count, never the vote. Each attempt saves and restores the whole
	 * mux. No retry for a busy counter, a coherent wrong row or a stop. */
	if (ack && !hz && first.repeatable && !fallback && level > dvfs.confirmed &&
	    dvfs_live() && now_us() - start - reply < 3500) {
		spin_us(50);
		if (dvfs_live()) hz = dvfs_clock(&next, start + reply, false);
	}
	bool ok = ack && dvfs_live() && dvfs_good_rate(level, hz);
	if (!fallback) ok = hfi_vote_record(&dvfs.epoch, &tx, ok);
	if (rest_enabled()) rest_change_at(ok ? level : 0, mach_absolute_time());
	if (ok) {
		if (level > 1) dvfs.policy.need_progress = false;
		dvfs.confirmed = level;
		dvfs.measured = hz;
		frame_peak_us = frame_latest_slow_us = 0;
		dvfs.transitions++;
		__atomic_store_n(&dvfs_last_hz, hz, __ATOMIC_RELEASE);
	}
	if (dvfs_live() && (!alioth_default_cap || !ok || fallback)) {
		uint64_t elapsed = now_us() - start;
		if (!ok || first.repeatable) {
			printf("alioth-count: request=%#x first=%s %u/%u second=%s %u/%u check=%s\n",
			    tx.request, first.reason, first.brief, first.full, next.reason, next.brief, next.full,
			    ok ? "ok" : !ack ? "no-ack" : !hz ? "invalid" : !dvfs_good_rate(level, hz) ? "wrong-rate" : "history");
		}
		printf("alioth-dvfs: vote level=%u khz=%u request=%#x state=%u echo_ok=%u ack_us=%llu hz=%u match=%u fallback=%u elapsed_us=%llu\n",
		    level, gpu_opp.levels[level - 1].khz, tx.request, (unsigned)tx.state, (unsigned)ack,
		    (unsigned long long)reply, hz, (unsigned)ok, (unsigned)fallback, (unsigned long long)elapsed);
	}
	return ok;
}

static void
dvfs_lock_report(const char *why, const char *condition)
{
	const struct alioth_gpu_sample *s = &dvfs.observed;
	printf("alioth-dvfs: locked reason=%s confirmed=%u hz=%u blocked=%u condition=%s gap_ms=%llu "
	    "sample_gap_ms=%llu age_ms=%llu valid=%u temp=%d/%d prior=%u target=%u cooling=%u recovered=%u\n",
	    why, dvfs.confirmed, dvfs.measured, (unsigned)dvfs_blocked, condition, dvfs.gap_ms, dvfs.sensor_gap_ms,
	    dvfs.age_ms, s->valid, dvfs.raw[0], dvfs.raw[1],
	    dvfs.prior, dvfs.asked, (unsigned)dvfs.policy.cooling, dvfs.policy.recoveries);
}

/* At most one fresh, separately acknowledged floor command. An unknown
 * clock is never reported as 305. Do not accept more rendering if the
 * floor cannot be confirmed. Teardown has its own slumber/reset path. */
static void
dvfs_lock_floor(const char *why, bool uncertain, bool own_mux)
{
	(void)alioth_gpu_policy_fail(&dvfs.policy);
	if (!dvfs_live()) return;
	bool known = !uncertain && dvfs.confirmed == 1;
	if (!known) {
		bool take = !own_mux && lck_mtx_try_lock(&measure_lock);
		if (own_mux || take) {
			known = dvfs_vote(1, true);
		} else {
			/* Never hold off a safety vote for the shared debug counter. */
			struct hfi_transaction tx = { 0 };
			(void)dvfs_exchange(1, true, &tx);
		}
		if (take) lck_mtx_unlock(&measure_lock);
	}
	if (!known) {
		dvfs_blocked = true;
		dvfs.confirmed = dvfs.measured = 0;
		if (rest_enabled()) rest_change_at(0, mach_absolute_time());
		__atomic_store_n(&dvfs_last_hz, 0, __ATOMIC_RELEASE);
	}
	if (dvfs_live()) dvfs_lock_report(why, why);
}

/* The emergency fallback is terminal: its reply never enters the normal
 * HFI history. A recoverable cut must use an ordinary sequenced vote,
 * including the independent counter. Any failure takes the old hard path. */
static void
dvfs_sensor_floor(void)
{
	struct alioth_gpu_policy *p = &dvfs.policy;

	for (unsigned i = 0; i < 2; ++i) {
		if (!(dvfs.observed.valid & (1u << i)) && dvfs.raw[i] != TH_NONE && !p->stopped)
			p->reason = "range";
	}
	if (!p->cooling) {
		dvfs_lock_floor(p->reason, false, false);
		return;
	}
	if (dvfs.confirmed != 1) {
		if (!lck_mtx_try_lock(&measure_lock)) {
			dvfs_lock_floor("counter busy", false, false);
			return;
		}
		bool ok = dvfs_vote(1, false);
		if (!ok) dvfs_lock_floor("vote or counter", dvfs.published, true);
		lck_mtx_unlock(&measure_lock);
		if (!ok) return;
	}
	if (!dvfs_live() || !dvfs_good_rate(1, dvfs.measured)) {
		dvfs_lock_floor("floor", true, false);
		return;
	}
	dvfs_lock_report("temperature or sampling", p->reason);
}

/* Both runtime sleep and a full restart must prove the live queues,
 * completed fence and immutable boot OPP before trusting the new GMU. */
static bool
policy_transport_ready(bool restarted)
{
	const struct hfi_vote_epoch *e = &dvfs.epoch;
	struct hfi_cursor a[HFI_QUEUES], b[HFI_QUEUES];
	bool armed = __atomic_load_n(&dvfs_armed, __ATOMIC_ACQUIRE);
	if (dvfs_blocked || alioth_hfi_watch || !dvfs_running() || !core_scratch.memory ||
	    !__atomic_load_n(&gpu_health_started, __ATOMIC_ACQUIRE) || !gpu_recovery_health_ok() ||
	    gpu_opp.boot_index != 1 || gpu_opp.requested_khz != ALIOTH_GPU_FLOOR_KHZ ||
	    gpu_opp.measured_hz < 304500000 || gpu_opp.measured_hz >= 305500000 ||
	    armed != (dvfs.policy.mode != ALIOTH_GPU_OFF) || (armed && !dvfs_live()) ||
	    gpu_completed_fence() != gpu_fence || !hfi_watch_heads(a)) return false;
	hakios_barrier();
	if (!hfi_watch_heads(b) || hfi_watch_compare(a, b) != HFI_WATCH_READY || !rest_clock_powered() ||
	    (rest_policy_prepared && (gpu_fence != rest_policy_fence || gpu_timed != rest_policy_fence))) return false;
	if (restarted || !e->acknowledged) return hfi_number == HFI_VOTE_SEED;
	return armed && hfi_number == e->acknowledged && hfi_number <= HFI_VOTE_LAST &&
	    a[0].write == e->command_end && a[1].read == e->answer_end;
}

static bool
rest_policy_ready(bool restarted)
{
	return !rest_policy_disabled && !dvfs.policy.locked && !dvfs.epoch.failed && policy_transport_ready(restarted);
}

/* Read both sensors when monitoring is configured. Never count the
 * sleeping interval towards the 500 ms cool-down or relax a previous cap. */
static bool
rest_policy_temperature(void)
{
	if (!dvfs.policy.mode && !hakios_alioth_gpu_guard_requested() && !alioth_gpu_status[0] &&
	    !alioth_gpu_status[1]) return true;
	int32_t pair[2];
	if (hakios_alioth_gpu_tenths(pair) != 3) return false;
	int32_t hot = th_hottest(pair, 2);
	if (hot > alioth_gpu_policy_limit(&dvfs.policy, ALIOTH_GPU_POLICY_CLEAR) && dvfs.policy.mode) dvfs.policy.ceiling = 1;
	return hot < alioth_gpu_policy_limit(&dvfs.policy, ALIOTH_GPU_POLICY_STOP);
}

/* A failed readback, unknown queue or unsuccessful wake cannot be
 * repaired by issuing another command on this transport. */
static bool
rest_policy_failed(void)
{
	(void)alioth_gpu_policy_fail(&dvfs.policy);
	rest_policy_disabled = dvfs_blocked = true;
	dvfs.confirmed = dvfs.measured = 0;
	__atomic_store_n(&dvfs_last_hz, 0, __ATOMIC_RELEASE);
	if (rest_enabled()) rest_change_at(0, mach_absolute_time());
	return false;
}

static bool
rest_policy_prepare(void)
{
	if (rest_policy_prepared || !rest_policy_ready(false)) return false;
	bool armed = dvfs.policy.mode != ALIOTH_GPU_OFF;
	if (armed && (!dvfs.confirmed || dvfs.confirmed > dvfs.policy.max_level ||
	    dvfs.confirmed != dvfs.policy.target || !dvfs_good_rate(dvfs.confirmed, dvfs.measured))) {
		return rest_policy_failed();
	}
	/* A stale pre-sleep guard is a real stall. Do not forgive it on wake. */
	if ((armed && (!dvfs.policy.sampled || now_us() / 1000 - dvfs.policy.last_ms > ALIOTH_GPU_TIMEOUT_MS)) ||
	    !rest_policy_temperature()) {
		if (armed) dvfs_lock_floor("rest guard", false, false);
		rest_policy_disabled = true;
		return false;
	}
	gpu_times();
	if (!lck_mtx_try_lock(&measure_lock)) {
		if (armed && dvfs.confirmed > dvfs.policy.ceiling) dvfs_lock_floor("rest counter busy", false, false);
		return false;
	}
	uint32_t hz;
	if (armed && dvfs.confirmed != 1) {
		hz = dvfs_vote(1, false) ? dvfs.measured : 0;
	} else {
		struct dvfs_reading count;
		hz = dvfs_clock(&count, now_us(), !armed);
	}
	lck_mtx_unlock(&measure_lock);
	if (hz < 304500000 || hz >= 305500000 || !rest_policy_ready(false)) return rest_policy_failed();
	if (armed) {
		dvfs.policy.target = dvfs.confirmed = 1;
		dvfs.measured = hz;
	}
	rest_gmu_hz = 0;   /* require a new, independently measured restart */
	rest_policy_fence = gpu_fence;
	rest_policy_prepared = true;
	__atomic_store_n(&dvfs_last_hz, 0, __ATOMIC_RELEASE);
	return true;
}

/* Only before issuing slumber, if the caller can still guarantee the
 * same live GX, queues and measured floor. No more votes or rest cycles. */
static void
rest_policy_cancel(void)
{
	if (!rest_policy_prepared || !rest_policy_ready(false)) {
		(void)rest_policy_failed();
		return;
	}
	(void)alioth_gpu_policy_fail(&dvfs.policy);
	rest_policy_disabled = true;
	rest_policy_prepared = false;
	__atomic_store_n(&dvfs_last_hz, dvfs.measured, __ATOMIC_RELEASE);
}

static void
policy_restart_baseline(void)
{
	/* rest_gmu_restart has reset the firmware and all three queues and
	 * consumed exactly five startup answers. Do not reset the event
	 * generation, health counts, user statistics or the guard's ceiling. */
	if (!dvfs.epoch.failed) dvfs.epoch = (struct hfi_vote_epoch){ 0 };
	dvfs.last_request = dvfs.last_level = dvfs.pending = 0;
	dvfs.published = false;
	dvfs.fence = dvfs.completed = gpu_fence;
	dvfs.ticks = dvfs_ticks;
	dvfs.report = dvfs.touch_at = 0;
	dvfs.touch_cutoff = mach_absolute_time();
	boost.last_submit = boost.start = 0;
	boost.pending = boost.fast = false;
	bzero(frame_jobs, sizeof(frame_jobs));
	frame_peak_us = frame_latest_slow_us = 0;
	frame_seen_ms = frame_latest_slow_ms = 0;
	if (dvfs.policy.mode) {
		struct alioth_gpu_policy *p = &dvfs.policy;
		dvfs.measured = rest_gmu_hz;
		dvfs.confirmed = p->target = 1;
		p->idle_ms = p->low_ms = p->cool_ms = 0;
		p->frame_ms = 0;
		p->sampled = dvfs.sampled = dvfs.resumed = true;
		p->last_ms = p->sample_ms = dvfs.at = now_us() / 1000;
		__atomic_store_n(&dvfs_last_hz, dvfs.measured, __ATOMIC_RELEASE);
	}
	rest_guard_restart = true;
	rest_policy_prepared = false;
	if (rest_enabled()) rest_change_at(1, mach_absolute_time());
}

static bool
rest_policy_resume(void)
{
	if (!rest_policy_prepared || !rest_policy_ready(true) || rest_gmu_hz < 304500000 ||
	    rest_gmu_hz >= 305500000 || !rest_policy_temperature() || !dvfs_running()) {
		return rest_policy_failed();
	}
	policy_restart_baseline();
	return true;
}

/* gGPULock held. The caller has verified the ring, retired lost work
 * and accounted for the hang. The synthetic fence earns no promotion.
 * A governor lock survives the restart, even at a newly verified floor. */
static bool
recovery_policy_resume(void)
{
	if (!adreno_recover || !__atomic_load_n(&gpu_restarts, __ATOMIC_ACQUIRE) ||
	    rest_policy_prepared || gpu_timed != gpu_fence ||
	    rest_gmu_hz < 304500000 || rest_gmu_hz >= 305500000 || !policy_transport_ready(true))
		return rest_policy_failed();
	policy_restart_baseline();
	struct alioth_gpu_policy *p = &dvfs.policy;
	if (!p->mode) return true;
	p->need_progress = true;
	p->good = 0;  /* time spent restarting cannot count towards sensor recovery */
	if (rest_policy_disabled || dvfs.epoch.failed) (void)alioth_gpu_policy_fail(p);
	if (p->locked && !p->cooling) return true;

	/* A sensor fault can still render at the measured floor. Only the
	 * ordinary cooldown rules may lift a thermal lock, never this reset. */
	struct alioth_gpu_sample sample = { .time_ms = dvfs.at };
	sample.valid = alioth_gpu_pair(sample.tenths, dvfs.raw);
	if (!dvfs_running()) return rest_policy_failed();
	bool stop = alioth_gpu_at_stop(p, &sample);
	const char *bad = stop ? "stop" : alioth_gpu_bad_sample(p, dvfs.at, &sample);
	if (bad) (void)alioth_gpu_cooldown(p, dvfs.at, &sample, bad, stop);
	else if (th_hottest(sample.tenths, 2) > alioth_gpu_policy_limit(p, ALIOTH_GPU_POLICY_CLEAR)) p->ceiling = 1;
	return true;
}

/* Legacy GX-only recovery cannot verify a new firmware epoch. Keep
 * its original terminal floor lock until the next boot. */
static void
alioth_runtime_fault(void)
{
	if (dvfs.policy.mode && (!dvfs.policy.locked || dvfs.policy.cooling)) {
		dvfs_lock_floor("gpu fault", false, false);
	}
}

/* A ring-space waiter owns the service lock. Proactively give up the
 * boost after two sample periods without a tick, before the stale limit. */
static bool
alioth_runtime_ring_ok(void)
{
	if (!dvfs.policy.mode || __atomic_load_n(&gpu_opp_state, __ATOMIC_ACQUIRE) == OPP_STAGED) return true;
	if (!dvfs_live() || dvfs_blocked) return false;
	if (dvfs.confirmed > 1 && now_us() / 1000 - dvfs.at >= 2 * ALIOTH_GPU_PERIOD_MS) {
		dvfs_lock_floor("ring wait", false, false);
	}
	return !dvfs_blocked && dvfs_live();
}

/* Absolute time, never wall clock. Input publishes only active physical
 * touches. A missing or future sample is not an interaction. */
static bool
dvfs_recent(uint64_t at, uint64_t now)
{
	uint64_t ns;
	if (!at || at > now) return false;
	absolutetime_to_nanoseconds(now - at, &ns);
	return ns < (uint64_t)ALIOTH_GPU_TOUCH_MS * NSEC_PER_MSEC;
}

static void
dvfs_tick(uint64_t ms, unsigned valid, const int32_t pair[2], bool touched)
{
	struct alioth_gpu_policy *policy = &dvfs.policy;
	if (rest_policy_prepared || !dvfs_live() || (policy->locked && !policy->cooling)) return;
	dvfs.observed = (struct alioth_gpu_sample){ .time_ms = ms, .tenths = { pair[0], pair[1] }, .valid = valid };
	dvfs.gap_ms = policy->sampled && ms >= policy->last_ms ? ms - policy->last_ms : 0;
	dvfs.age_ms = 0;
	dvfs.prior = dvfs.confirmed;
	dvfs.asked = policy->target;
	dvfs.sensor_gap_ms = policy->sampled && ms >= policy->sample_ms ? ms - policy->sample_ms : 0;
	if (dvfs_blocked || dvfs.epoch.failed) {
		(void)alioth_gpu_policy_fail(policy);
		dvfs_lock_report("blocked", "transport");
		return;
	}
	if (!core_scratch.memory || !__atomic_load_n(&gpu_health_started, __ATOMIC_ACQUIRE) ||
	    !gpu_recovery_health_ok()) {
		dvfs_lock_floor("health", false, false);
		return;
	}

	uint32_t done = gpu_completed_fence();
	if ((int32_t)(done - gpu_fence) > 0) {
		dvfs_lock_floor("fence", false, false);
		return;
	}
	/* Resume can be followed immediately by the deferred guard at
	 * the same millisecond. Keep that single floor baseline. A lost
	 * sensor or hard trip must still reach the normal fault path. */
	if (dvfs.resumed && ms == policy->sample_ms && valid == 3 &&
	    dvfs.confirmed == 1 && policy->target == 1) {
		int32_t hot = th_hottest(pair, 2);
		if (hot < alioth_gpu_policy_limit(policy, ALIOTH_GPU_POLICY_STOP)) {
			if (hot > alioth_gpu_policy_limit(policy, ALIOTH_GPU_POLICY_CLEAR)) policy->ceiling = 1;
			return;
		}
	}
	dvfs.resumed = false;
	gpu_times();    /* preserve the interval counters consumed by hakios_gpu_worked */
	uint64_t elapsed = ms - dvfs.at, ticks = dvfs_ticks - dvfs.ticks;
	bool progress = dvfs.sampled && (int32_t)(done - dvfs.completed) > 0;
	if (!touched && dvfs.touch_enabled) {
		dvfs.touch_at = hakios_alioth_touch_at();
		if (dvfs.touch_at <= dvfs.touch_cutoff) dvfs.touch_at = 0;
		touched = dvfs_recent(dvfs.touch_at, mach_absolute_time());
	}
	if (boost.start) {
		if (boost_active(now_us())) touched = true;
		else if (!boost.pending) boost.start = 0;
	}
	unsigned peak = 0, hz = alioth_frame_hz();
	if (alioth_frame_enabled) {
		/* Completion collection may cross a millisecond boundary. Keep
		 * the earlier timestamp for the temperature guard. */
		peak = alioth_frame_peak(now_us() / 1000);
	}
	struct alioth_gpu_load load = {
		.frame = alioth_gpu_frame_slow(peak, hz),
		.frame_top = dvfs.frame_top && hz == 120,
		.touch = touched,
		.submitted = gpu_fence != dvfs.fence, .pending = done != gpu_fence,
		.pending_full = dvfs.pending && (int32_t)(done - dvfs.pending) < 0 && done != gpu_fence
	};
	if (dvfs.sampled && elapsed && elapsed <= ALIOTH_GPU_TIMEOUT_MS) {
		uint64_t total = elapsed * 19200;
		load.busy_pct = ticks >= total ? 100 : (unsigned)(ticks * 100 / total);
	}
	dvfs.ticks = dvfs_ticks;
	dvfs.completed = done;
	dvfs.fence = gpu_fence;
	dvfs.pending = done != gpu_fence ? gpu_fence : 0;
	dvfs.at = ms;
	dvfs.sampled = true;
	uint64_t previous = policy->last_ms;
	bool cooling = policy->cooling;
	uint64_t now = now_us() / 1000;
	dvfs.age_ms = now >= ms ? now - ms : 0;
	dvfs.gap_ms = policy->sampled && now >= previous ? now - previous : 0;
	if (cooling && (dvfs.confirmed != 1 || !dvfs_good_rate(1, dvfs.measured))) {
		dvfs_lock_floor("floor", true, false);
		return;
	}
	unsigned target = alioth_gpu_policy_step(policy, dvfs.confirmed, now, &dvfs.observed, &load);
	if (alioth_frame_enabled && policy->last_ms != previous) {
		frame_peak_us = frame_latest_slow_us = 0;
	}
	if (policy->locked) {
		if (!cooling || !policy->cooling) dvfs_sensor_floor();
		return;
	}
	if (cooling) {
		/* Establish a fresh fence baseline at the floor. No pre-lock
		 * frame, gesture, queue age or completion can trigger a raise. */
		dvfs.pending = 0;
		dvfs.touch_at = 0;
		dvfs.touch_cutoff = mach_absolute_time();
		boost.pending = boost.fast = false;
		boost.last_submit = boost.start = 0;
		frame_peak_us = frame_latest_slow_us = 0;
		printf("alioth-dvfs: recovered count=%u locked_ms=%llu condition=%s stop=%u confirmed=%u ceiling=%u\n",
		    policy->recoveries, now >= policy->locked_ms ? now - policy->locked_ms : 0, policy->reason, (unsigned)policy->stopped,
		    dvfs.confirmed, policy->ceiling);
		return;
	}

	bool probe = !dvfs.tested && policy->mode == ALIOTH_GPU_FIXED && policy->max_level == 1;
	dvfs.asked = target;
	bool promote = probe || target > dvfs.confirmed;
	/* Fixed trials still start at an idle boundary. In load mode the
	 * GMU can service a vote while commands run. Require an advancing
	 * completion fence before promoting a nonempty queue. A stalled
	 * workload cannot earn a boost by merely accumulating work. */
	bool allow_busy = policy->mode == ALIOTH_GPU_LOAD && progress;
	if (promote && (!gpu_fence || (policy->need_progress && !progress) ||
	    (load.pending && !allow_busy) || !dvfs_live() ||
	    (rd(gmu.base + GMU_SPTPRAC_PWR_CLK_STATUS) & 0xc0))) {
		policy->target = dvfs.confirmed;
		return;
	}
	bool change = probe || target != dvfs.confirmed;
	if (!alioth_default_cap && (change || !dvfs.report || ms - dvfs.report >= 10000)) {
		char detail[120] = "";
		if (policy->mode == ALIOTH_GPU_LOAD) {
			snprintf(detail, sizeof(detail), " advance=%u full=%u touch=%u",
			    (unsigned)progress, (unsigned)load.pending_full, (unsigned)load.touch);
		}
		if (alioth_frame_enabled) {
			size_t used = strlen(detail);
			snprintf(detail + used, sizeof(detail) - used, " frame_us=%u frame_hz=%u frame_hold=%u",
			    peak, hz, (unsigned)alioth_gpu_frame_held(policy, ms));
		}
		printf("alioth-dvfs: current=%u hz=%u target=%u ceiling=%u busy=%u pending=%u temp=%d/%d valid=%u changes=%u%s\n",
		    dvfs.confirmed, dvfs.measured, target, policy->ceiling, load.busy_pct, (unsigned)load.pending,
		    pair[0], pair[1], valid, dvfs.transitions, detail);
		dvfs.report = ms;
	}
	if (!change) return;
	if (!dvfs_live()) return;
	if (!lck_mtx_try_lock(&measure_lock)) {
		policy->target = dvfs.confirmed;
		if (!promote) dvfs_lock_floor("counter busy", false, false);
		return;
	}
	dvfs.tested = true;
	if (!dvfs_vote(target, false)) dvfs_lock_floor("vote or counter", dvfs.published, true);
	lck_mtx_unlock(&measure_lock);
}

/* Called under gGPULock before posting a compositor job or by the
 * independent deferred call. Preserve the original start across retries.
 * If the periodic sample just ran, wait for a distinct millisecond.
 * A busy ring must still prove progress before any promotion. */
bool
hakios_alioth_gpu_boost_tick(void)
{
	if (!boost.duration_us || rest_policy_prepared || dvfs_blocked || dvfs.policy.locked ||
	    !dvfs.sampled || !gpu_fence || !dvfs_live()) return false;
	uint64_t down = hakios_alioth_down_at();
	uint64_t now = now_us();
	if (down && down > dvfs.touch_cutoff && down > boost.down) {
		uint64_t ns;
		absolutetime_to_nanoseconds(down, &ns);
		uint64_t at = ns / NSEC_PER_USEC;
		if (at <= now) {
			boost.down = down;
			boost.downs++;
			if (at >= boost.start) {
				boost.start = at;
				boost.finger = boost.pending = true;
			}
		}
	}
	if (!boost.pending) return false;
	unsigned from = dvfs.confirmed;
	uint64_t ms = now / 1000;
	bool active = boost_active(now);
	if (active && ms > dvfs.at && from < dvfs.policy.ceiling) {
		int32_t pair[2];
		unsigned valid = alioth_gpu_pair(pair, dvfs.raw);
		dvfs_tick(ms, valid, pair, false);
	}
	now = now_us();
	uint64_t age = now - boost.start;
	if (active && age < 7000 && age < boost.duration_us && dvfs.confirmed < dvfs.policy.ceiling &&
	    !dvfs.policy.locked && !dvfs_blocked && dvfs_live()) return true;
	boost.pending = false;
	bool reached = active && dvfs.confirmed == dvfs.policy.max_level && !dvfs.policy.locked && !dvfs_blocked;
	if (!reached) boost.blocked++;
	else if (age > 8000) boost.late++;
	if (!boost.report || now - boost.report >= 1000000) {
		printf("alioth-boost: %s at=%llu age_us=%llu row=%u->%u hz=%u cap=%u thermal=%u down=%u pair=%u blocked=%u late=%u\n",
		    boost.finger ? "down" : "pair", boost.start, age, from, dvfs.confirmed, dvfs.measured,
		    dvfs.policy.ceiling, hakios_thermal_step(NULL), boost.downs, boost.pairs, boost.blocked, boost.late);
		boost.report = now;
	}
	if (!active) boost.start = 0;
	return false;
}

static bool
alioth_boost_submit(void)
{
	if (!boost.duration_us || dvfs.policy.locked || !dvfs_live()) return true;
	/* Called after the live, room and health checks. No other process
	 * contributes to this interval. A failed vote cannot re-arm. */
	uint64_t now = now_us();
	bool fast = boost.last_submit && now - boost.last_submit < 12000;
	if (fast && !boost.fast) {
		boost.start = now;
		boost.finger = false;
		boost.pending = true;
		boost.pairs++;
	}
	if (hakios_alioth_gpu_boost_tick()) hakios_alioth_wake_boost();
	if (dvfs_blocked || !dvfs_live()) return false;
	boost.fast = fast;
	boost.last_submit = now;
	return true;
}

/* gpu_times() has already collected any recent completions. Reuse
 * the timer path, including its in-flight progress requirement, with
 * fresh thermal data before publishing this compositor submission. */
static bool
alioth_frame_submit(void)
{
	if (!dvfs.sampled || dvfs.policy.locked || dvfs.confirmed >= dvfs.policy.ceiling ||
	    !frame_peak_us || !dvfs_live()) return !dvfs_blocked;
	uint64_t ms = now_us() / 1000;
	if (ms <= dvfs.at || !alioth_gpu_frame_slow(alioth_frame_peak(ms), alioth_frame_hz())) return true;
	int32_t pair[2];
	unsigned valid = alioth_gpu_pair(pair, dvfs.raw);
	dvfs_tick(ms, valid, pair, false);
	return !dvfs_blocked && dvfs_live();
}

/* A new gesture need not wait an entire 50 ms for the next poll. Only
 * the first submission after a quiet touch window gets this extra check.
 * Read both sensors again while holding the same lock as the timer. */
static bool
alioth_runtime_new_touch(void)
{
	if (!dvfs.touch_enabled || dvfs.policy.locked || !dvfs.sampled || !gpu_fence ||
	    dvfs.confirmed == dvfs.policy.ceiling || !dvfs_live()) return !dvfs_blocked;
	uint64_t at = hakios_alioth_touch_at();
	if (at <= dvfs.touch_cutoff || at == dvfs.touch_at) return true;
	uint64_t now = mach_absolute_time();
	if (!dvfs_recent(at, now) || dvfs_recent(dvfs.touch_at, now)) return true;
	int32_t pair[2];
	uint64_t ms = now_us() / 1000;
	if (ms <= dvfs.at) return true;
	dvfs.touch_at = at;
	unsigned valid = alioth_gpu_pair(pair, dvfs.raw);
	dvfs_tick(ms, valid, pair, true);
	return !dvfs_blocked && dvfs_live();
}

#endif /* HAKIOS_ALIOTH_GPU_RUNTIME_H */
