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
	uint64_t touch_at;
	bool sampled, tested, published, touch_enabled, frame_top;
} dvfs;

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
dvfs_live(void)
{
	return !__atomic_load_n(&dvfs_quiesced, __ATOMIC_ACQUIRE) && hakios_alioth_gpu_guard_requested() &&
	    __atomic_load_n(&gpu_opp_state, __ATOMIC_ACQUIRE) == OPP_READY &&
	    gpu_kept && gmu_talks && gmu_runs && core_is_on && core_runs && !gpu_gx_lost && hfi && gmu.base;
}

/* The two windows take about 0.11 and 0.85 ms. Keep a time bound and a
 * poll bound even on a broken counter. Unlike a bring-up measurement,
 * no sleeps, logging, changes to quiet, or waiting on the thermal task. */
static uint32_t
dvfs_count(uint32_t control, uint32_t ticks, uint64_t began)
{
	const vm_offset_t ctl = gcc.base + GCC_MEASURE_CTL;
	control &= ~(MEASURE_RUN | MEASURE_CLEAR | 0xfffffu);
	wr(ctl, control | MEASURE_CLEAR);
	spin_us(10);
	if (!dvfs_live()) return MEASURE_FAILED;
	wr(ctl, control | ticks);
	if (!dvfs_live()) return MEASURE_FAILED;
	wr(ctl, control | ticks | MEASURE_RUN);
	uint64_t start = now_us();
	for (unsigned i = 0; i < 500 && dvfs_live(); i++) {
		spin_us(5);
		uint64_t now = now_us();
		if (!dvfs_live() || now - start > 2500 || now - began > 5000) break;
		uint32_t status = rd(gcc.base + GCC_MEASURE_STATUS);
		if (!dvfs_live()) break;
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
dvfs_clock(struct dvfs_reading *r, uint64_t began)
{
	*r = (struct dvfs_reading){ .reason = "inactive" };
	const vm_offset_t regs[] = { gpucc.base + GPUCC_DEBUG_MUX, gpucc.base + GPUCC_DEBUG_DIV,
	    gpucc.base + GPUCC_DEBUG_CBCR, gcc.base + GCC_DEBUG_MUX, gcc.base + GCC_DEBUG_DIV,
	    gcc.base + GCC_DEBUG_CBCR, gcc.base + GCC_XO_DIV4_CBCR, gcc.base + GCC_MEASURE_CTL };
	uint32_t old[8];
	if (!dvfs_live() || !gcc.base || !gpucc.base) return 0;
	for (unsigned i = 0; i < 8; i++) {
		if (!dvfs_live()) return 0;
		old[i] = rd(regs[i]);
	}
	if (old[7] & MEASURE_RUN) {
		r->reason = "counter-busy";
		return 0;
	}
	uint32_t mux[] = { (old[0] & ~0xffu) | GPUCC_DEBUG_GX_GFX3D, (old[1] & ~0xfu) | 1,
	    old[2] | CBCR_ENABLE, (old[3] & ~0x3ffu) | GCC_DEBUG_MUX_GPUCC, (old[4] & ~0xfu) | 1,
	    old[5] | CBCR_ENABLE, old[6] | CBCR_ENABLE };
	for (unsigned i = 0; i < 7 && dvfs_live(); i++) wr(regs[i], mux[i]);
	uint32_t brief = dvfs_live() ? dvfs_count(old[7], 512, began) : MEASURE_FAILED;
	uint32_t full = brief != MEASURE_FAILED && dvfs_live() ? dvfs_count(old[7], 4096, began) : MEASURE_FAILED;
	/* A panic resets the GMU and cannot wait for this lock. No device
	 * access after reset. Ordinary teardown waits for the service lock. */
	for (int i = 7; i >= 0 && gmu_runs && core_is_on && !gpu_gx_lost; --i) {
		if (__atomic_load_n(&dvfs_quiesced, __ATOMIC_ACQUIRE)) return 0;
		wr(regs[i], old[i]);
	}
	if (!dvfs_live()) return 0;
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
	uint32_t hz = ack && dvfs_live() ? dvfs_clock(&first, start + reply) : 0;
	/* The reply can precede a settled GX clock. Only reacquire a failed
	 * count, never the vote. Each attempt saves and restores the whole
	 * mux. No retry for a busy counter, a coherent wrong row or a stop. */
	if (ack && !hz && first.repeatable && !fallback && level > dvfs.confirmed &&
	    dvfs_live() && now_us() - start - reply < 3500) {
		spin_us(50);
		if (dvfs_live()) hz = dvfs_clock(&next, start + reply);
	}
	bool ok = ack && dvfs_live() && dvfs_good_rate(level, hz);
	if (!fallback) ok = hfi_vote_record(&dvfs.epoch, &tx, ok);
	if (rest_enabled()) rest_change_at(ok ? level : 0, mach_absolute_time());
	if (ok) {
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
	if (dvfs_live()) {
		printf("alioth-dvfs: locked reason=%s confirmed=%u hz=%u blocked=%u\n",
		    why, dvfs.confirmed, dvfs.measured, (unsigned)dvfs_blocked);
	}
}

/* Called before a recovery attempt, with the same IOKit lock. Even if
 * recovery succeeds, never re-enable dynamic votes until the next boot. */
static void
alioth_runtime_fault(void)
{
	if (dvfs.policy.mode && !dvfs.policy.locked && dvfs_live()) {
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
	if (!dvfs_live() || policy->locked) return;
	if (!core_scratch.memory || gpu_recoveries || !__atomic_load_n(&gpu_health_started, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&gpu_hangs, __ATOMIC_RELAXED) || __atomic_load_n(&gpu_dropped, __ATOMIC_RELAXED)) {
		dvfs_lock_floor("health", false, false);
		return;
	}

	uint32_t done = gpu_completed_fence();
	if ((int32_t)(done - gpu_fence) > 0) {
		dvfs_lock_floor("fence", false, false);
		return;
	}
	gpu_times();    /* preserve the interval counters consumed by hakios_gpu_worked */
	uint64_t elapsed = ms - dvfs.at, ticks = dvfs_ticks - dvfs.ticks;
	bool progress = dvfs.sampled && (int32_t)(done - dvfs.completed) > 0;
	if (!touched && dvfs.touch_enabled) {
		dvfs.touch_at = hakios_alioth_touch_at();
		touched = dvfs_recent(dvfs.touch_at, mach_absolute_time());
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
	struct alioth_gpu_sample sample = { .time_ms = ms, .tenths = { pair[0], pair[1] }, .valid = valid };
	uint64_t previous = policy->last_ms;
	unsigned target = alioth_gpu_policy_step(policy, dvfs.confirmed, ms, &sample, &load);
	if (alioth_frame_enabled && policy->last_ms != previous) {
		frame_peak_us = frame_latest_slow_us = 0;
	}
	if (policy->locked) {
		dvfs_lock_floor("temperature or sampling", false, false);
		return;
	}

	bool probe = !dvfs.tested && policy->mode == ALIOTH_GPU_FIXED && policy->max_level == 1;
	bool promote = probe || target > dvfs.confirmed;
	/* Fixed trials still start at an idle boundary. In load mode the
	 * GMU can service a vote while commands run. Require an advancing
	 * completion fence before promoting a nonempty queue. A stalled
	 * workload cannot earn a boost by merely accumulating work. */
	bool allow_busy = policy->mode == ALIOTH_GPU_LOAD && progress;
	if (promote && (!gpu_fence || (load.pending && !allow_busy) || !dvfs_live() ||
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
	unsigned valid = hakios_alioth_gpu_tenths(pair);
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
	if (!at || at == dvfs.touch_at) return true;
	uint64_t now = mach_absolute_time();
	if (!dvfs_recent(at, now) || dvfs_recent(dvfs.touch_at, now)) return true;
	int32_t pair[2];
	uint64_t ms = now_us() / 1000;
	if (ms <= dvfs.at) return true;
	dvfs.touch_at = at;
	unsigned valid = hakios_alioth_gpu_tenths(pair);
	dvfs_tick(ms, valid, pair, true);
	return !dvfs_blocked && dvfs_live();
}

#endif /* HAKIOS_ALIOTH_GPU_RUNTIME_H */
