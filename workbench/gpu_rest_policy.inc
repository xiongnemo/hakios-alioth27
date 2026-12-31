/* Runtime rest under the service lock. Use the real cold-start exchange
 * and normal vote model. Model only the boundary presented to the governor
 * by a successful, independently verified GMU restart and command test. */
static uint32_t *rp_done;
static struct hfi_cursor rp_boot[HFI_QUEUES];
static unsigned rp_counts, rp_bad_pairs;
static bool rp_wrong_clock;

static void
rp_write(vm_offset_t address, uint32_t value)
{
	if (!clock_test.bells && address == GCC + GCC_MEASURE_CTL && (value & MEASURE_RUN)) {
		unsigned full = rp_counts++ & 1;
		CHECK((value & 0xfffff) == (full ? 4096u : 512u), "independent GX count, brief then full");
		uint32_t count = rp_wrong_clock ? (full ? 85405 : 10738) : (full ? 65121 : 8187);
		if (!full && rp_counts / 2 < rp_bad_pairs) count = 10738;
		*reg(GCC + GCC_MEASURE_STATUS) = MEASURE_DONE | count;
		return;
	}
	runtime_clock_write(address, value);
}

static void
rp_start(bool armed)
{
	uint32_t *scratch = gpu_hfi_start_args(armed ? "adreno_touch=1" : "adreno_gov=0");
	rp_done = &scratch[GPU_FENCE_AT / 4];
	*reg(GMU + GMU_CM3_FW_INIT_RESULT) = GMU_STARTED;
	speed_bin = 2;
	cmd_model = true;
	cmd_us = 0;
	clock_test.scenario = CLOCK_FRAME;
	observe_write = rp_write;
	observe_read = runtime_clock_read;
	alioth_runtime_start(hakios_board());
	runtime_clock_tick(0);
	gpu_opp_service(true);
	gpu_fence = *rp_done = 1;
	CHECK(runtime_clock_tick(250) == (armed ? 50u : 0u) && dvfs_armed == armed && !clock_test.bells,
	    "runtime at entry, armed=%u", armed);
	CHECK(hfi_number == 5 && hfi_watch_heads(rp_boot), "retain the startup queue boundaries");
}

static void
rp_restart(void)
{
	for (unsigned i = 0; i < HFI_QUEUES; i++) {
		hfi->queue[i].read = rp_boot[i].read;
		hfi->queue[i].write = rp_boot[i].write;
	}
	hfi_number = 5;
	rest_gmu_hz = 304999640;
	bzero(&clock_test, sizeof(clock_test));
	clock_test.scenario = CLOCK_FRAME;
	cmd_us = 30250000;
}

static void
rp_boost(void)
{
	cmd_us += 2000;
	*rp_done = ++gpu_fence;
	alioth_frame_tag(gpu_fence, true);
	cmd_us += 14000;
	alioth_frame_done(gpu_fence, 192000);
	CHECK(alioth_frame_submit() && dvfs.confirmed == 2 && clock_test.bells == 1 &&
	    hfi_number == 6 && dvfs.epoch.acknowledged == 6 && !dvfs.epoch.failed, "fresh sequence 6 at 400 MHz");
}

static void
rest_policy_clock(void)
{
	rp_start(false);
	core_runs = gpu_kept = false;
	gpu_opp_state = OPP_STAGED;
	*reg(GMU + GMU_CM3_FW_INIT_RESULT) = GMU_STARTED;
	uint32_t hz = rest_wake_clock();
	CHECK(hz >= 304500000 && hz < 305500000 && rp_counts == 2 && !dvfs_armed, "pre-SQE short count");
	*reg(GMU + GMU_CM3_FW_INIT_RESULT) = GMU_STARTED | GMU_FAILED;
	CHECK(!rest_wake_clock(), "bad firmware");
	*reg(GMU + GMU_CM3_FW_INIT_RESULT) = GMU_STARTED;
	*reg(GMU + GMU_SPTPRAC_PWR_CLK_STATUS) = 0x80;
	CHECK(!rest_wake_clock(), "no GX grant");
	*reg(GMU + GMU_SPTPRAC_PWR_CLK_STATUS) = 0;
	gpu_gx_lost = true;
	CHECK(!rest_wake_clock() && rp_counts == 2 && !clock_test.bells, "no reads after loss of GX");
}

static void
rest_policy_settle(void)
{
	rp_start(false);
	core_runs = gpu_kept = false;
	gpu_opp_state = OPP_STAGED;
	rp_bad_pairs = 1;
	uint32_t hz = rest_wake_clock();
	CHECK(hz >= 304500000 && hz < 305500000 && rp_counts == 4 &&
	    !clock_test.bells && hfi_number == 5, "one unsettled short window, repeat the pair only");
	rp_counts = 0;
	rp_bad_pairs = 2;
	CHECK(!rest_wake_clock() && rp_counts == 4 && !clock_test.bells, "no third measurement");
	rp_counts = rp_bad_pairs = 0;
	rp_wrong_clock = true;
	hz = rest_wake_clock();
	CHECK(hz >= 390000000 && rp_counts == 2, "do not retry a coherent wrong clock");
}

static void
rest_policy_cycle(void)
{
	rp_start(true);
	rp_boost();
	CHECK(rest_policy_prepare() && dvfs.confirmed == 1 && dvfs.policy.target == 1 &&
	    clock_test.bells == 2 && clock_test.counts[1] == 2 && hfi_number == 7 &&
	    !dvfs_last_hz && !rest_gmu_hz && !rest_policy_prepare(), "single verified floor then freeze");
	physical_touch = mach_absolute_time();
	dvfs.policy.cool_ms = 490;
	dvfs.policy.ceiling = 3;
	dvfs.policy.idle_ms = dvfs.policy.low_ms = 75;
	dvfs.pending = 8;
	dvfs_ticks += 920000;
	frame_peak_us = frame_latest_slow_us = 12000;
	alioth_frame_tag(11, true);
	rp_restart();
	CHECK(rest_policy_resume() && dvfs.confirmed == 1 && !dvfs.policy.locked && !dvfs_blocked &&
	    dvfs_last_hz == rest_gmu_hz && dvfs.measured == rest_gmu_hz && gpu_opp.measured_hz == boot_core_hz &&
	    boot_core_hz == 305000080 && gpu_opp_state == OPP_READY, "fresh measured floor, immutable startup");
	CHECK(!dvfs.epoch.acknowledged && !dvfs.epoch.last_us && !dvfs.published && !dvfs.last_request &&
	    !dvfs.pending && dvfs.ticks == dvfs_ticks && dvfs.completed == gpu_fence && dvfs.fence == gpu_fence &&
	    !frame_peak_us && !frame_latest_slow_us && !frame_jobs[11].fence && !dvfs.policy.frame_ms &&
	    !dvfs.policy.idle_ms && !dvfs.policy.low_ms && !dvfs.policy.cool_ms && dvfs.policy.ceiling == 3 &&
	    dvfs.at == 30250 && dvfs.policy.sample_ms == 30250 && dvfs.transitions == 2, "fresh baselines, cap retained");
	cmd_us += 1000;
	CHECK(alioth_runtime_new_touch() && runtime_clock_tick(30300) == 50 && !clock_test.bells &&
	    !dvfs.policy.locked && dvfs.policy.ceiling == 3, "no sleep credit, stale gesture or artificial load");
	rp_boost();
}

static void
rest_policy_floor(void)
{
	rp_start(true);
	CHECK(rest_policy_prepare() && rp_counts == 2 && !clock_test.bells && hfi_number == 5,
	    "already at floor: verify, never re-vote");
	rp_restart();
	*reg(0x0c2630dc) = TSENS_VALID | (10 * ALIOTH_GPU_HOT + 5);
	CHECK(rest_policy_resume() && dvfs.policy.ceiling == 1 && !dvfs.policy.locked, "warm restart capped");
	CHECK(runtime_clock_tick(30250) == 50 && !dvfs.policy.locked && dvfs.policy.ceiling == 1,
	    "the deferred poll can share the first warm millisecond");
	*reg(0x0c2630dc) = TSENS_VALID | 400;
	runtime_clock_tick(30300);
	CHECK(!clock_test.bells && !dvfs.policy.locked && dvfs.policy.cool_ms == 50, "only awake time cools");
	runtime_clock_tick(30501);
	CHECK(dvfs.policy.locked && !clock_test.bells && !rest_policy_prepare(), "stale after wake still locks");
}

static void
rest_policy_unarmed(void)
{
	rp_start(false);
	CHECK(rest_policy_prepare() && rp_counts == 2 && !clock_test.bells, "measure without adding a governor");
	gx_rest_no_measure = true;
	CHECK(!hakios_adreno_core_mhz() && rp_counts == 2, "thermal reader cannot touch a sleeping mux");
	rp_restart();
	CHECK(rest_policy_resume() && !dvfs_armed && !dvfs.policy.mode && !dvfs.confirmed &&
	    !clock_test.bells && !runtime_clock_tick(30300), "no dynamic votes or guard added");
}

static void
rest_policy_refuse(void)
{
	rp_start(true);
	*rp_done = 0;
	CHECK(!rest_policy_prepare(), "not drained");
	*rp_done = gpu_fence;
	hfi->queue[2].write += 4;
	CHECK(!rest_policy_prepare(), "pending debug queue");
	hfi->queue[2].write -= 4;
	hfi_number++;
	CHECK(!rest_policy_prepare(), "unaccounted command");
	hfi_number--;
	dvfs.policy.locked = true;
	CHECK(!rest_policy_prepare() && !rest_policy_resume() && dvfs.policy.locked && !clock_test.bells &&
	    !rp_counts, "no changes to queues, clock or existing lock");
}

static void
rest_policy_cancelled(void)
{
	rp_start(true);
	rp_boost();
	CHECK(rest_policy_prepare(), "measured floor");
	rest_policy_cancel();
	CHECK(!dvfs_blocked && dvfs.policy.locked && !rest_policy_prepare() && hakios_adreno_core_mhz() == 305,
	    "before slumber, keep rendering at 305 without another rest");
	dvfs_ticks += 920000;
	runtime_clock_tick(320);
	CHECK(clock_test.bells == 2 && dvfs.confirmed == 1, "cannot re-boost");
}

static void
rest_policy_bad_count(void)
{
	rp_start(true);
	rp_wrong_clock = true;
	CHECK(!rest_policy_prepare() && dvfs_blocked && dvfs.policy.locked && !dvfs_last_hz &&
	    !clock_test.bells && rp_counts == 2, "no cached rate or redundant vote on a bad floor");
}

static void
rest_policy_bad_vote(void)
{
	rp_start(true);
	rp_boost();
	clock_test.scenario = CLOCK_NO_FLOOR;
	CHECK(!rest_policy_prepare() && dvfs_blocked && dvfs.policy.locked && !dvfs_last_hz &&
	    clock_test.bells == 2 && dvfs.epoch.failed, "no slumber or retry on floor NACK");
}

static void
rp_invalid(unsigned what)
{
	rp_start(true);
	CHECK(rest_policy_prepare(), "enter");
	rp_restart();
	if (what == 0) rest_gmu_hz = 0;
	if (what == 1) hfi->queue[1].write += 4;
	if (what == 2) *reg(0x0c2650c0) = 0;
	if (what == 3) *reg(0x0c2650c0) = TSENS_VALID | (10 * ALIOTH_GPU_HOT + 100);
	if (what == 4) hfi_number = 6;
	if (what == 5) dvfs.policy.locked = true;
	if (what == 6) gpu_fence = *rp_done = gpu_timed = 0;
	CHECK(!rest_policy_resume() && dvfs.policy.locked && dvfs_blocked && !dvfs_last_hz,
	    "reject invalid restart %u", what);
	rp_restart();
	*reg(0x0c2650c0) = TSENS_VALID | 410;
	CHECK(!rest_policy_resume() && !clock_test.bells && dvfs.policy.locked, "no automatic re-arm");
}

static void rest_policy_unmeasured(void) { rp_invalid(0); }
static void rest_policy_stale_reply(void) { rp_invalid(1); }
static void rest_policy_no_sensor(void) { rp_invalid(2); }
static void rest_policy_hot(void) { rp_invalid(3); }
static void rest_policy_sequence(void) { rp_invalid(4); }
static void rest_policy_locked(void) { rp_invalid(5); }
static void rest_policy_fence_lost(void) { rp_invalid(6); }

static void
rest_policy_fast_trip(void)
{
	rp_start(true);
	CHECK(rest_policy_prepare(), "enter");
	rp_restart();
	CHECK(rest_policy_resume(), "exit");
	*reg(0x0c2630dc) = TSENS_VALID | (10 * ALIOTH_GPU_HOT + 100);
	runtime_clock_tick(30250);
	CHECK(dvfs.policy.locked && !clock_test.bells && dvfs.confirmed == 1,
	    "an immediate hard trip overrides the resume sample");
}

/* Model the full restart boundary, including the synthetic retirement.
 * Each case starts from the normal cold boot in its own process. */
static void
rp_recover(void)
{
	adreno_recover = true;
	++gpu_hangs;
	rp_restart();
	*rp_done = gpu_timed = ++gpu_fence;
	++gpu_restarts;
}

static void
recovery_policy_cycle(void)
{
	rp_start(true);
	rp_boost();
	dvfs.policy.ceiling = 3;
	dvfs.policy.recoveries = 2;
	dvfs.pending = gpu_fence;
	alioth_frame_tag(gpu_fence, true);
	frame_peak_us = frame_latest_slow_us = 12000;
	boost.pending = true;
	boost.start = cmd_us;
	dvfs_ticks += 1800000;
	rp_recover();
	CHECK(recovery_policy_resume() && !dvfs_blocked && !dvfs.policy.locked && dvfs.policy.need_progress &&
	    dvfs.confirmed == 1 && dvfs_last_hz == rest_gmu_hz && dvfs.policy.target == 1 &&
	    !dvfs.pending && dvfs.completed == gpu_fence && dvfs.ticks == dvfs_ticks &&
	    !frame_peak_us && !frame_jobs[gpu_fence - 1].fence && !boost.start && !boost.pending &&
	    dvfs.policy.ceiling == 3 && dvfs.policy.recoveries == 2 && !dvfs.epoch.acknowledged &&
	    gpu_hangs == 1 && gpu_restarts == 1, "verified restart preserves health, limits and rearm budget");
	cmd_us += 2000;
	physical_touch = mach_absolute_time();
	CHECK(alioth_runtime_new_touch() && !clock_test.bells && dvfs.policy.need_progress,
	    "even fresh input cannot promote before a new completion");
	physical_touch = 0;
	dvfs_ticks += 900000;
	CHECK(runtime_clock_tick(30302) == 50 && !clock_test.bells && dvfs.confirmed == 1 &&
	    !dvfs.policy.locked, "no boost from lost work or elapsed time");
	rp_boost();
	CHECK(!dvfs.policy.need_progress && !gpu_dropped && gpu_hangs == 1, "only fresh progress unlocks votes");
	++gpu_hangs;
	runtime_clock_tick(30350);
	CHECK(dvfs.policy.locked && !dvfs.policy.cooling && dvfs.confirmed == 1,
	    "an unacknowledged hang still locks the floor");
}

static void
recovery_policy_rearm(void)
{
	rp_start(true);
	rp_recover();
	*reg(0x0c2650c0) = 0;
	CHECK(recovery_policy_resume() && dvfs.policy.locked && dvfs.policy.cooling &&
	    dvfs.confirmed == 1 && !dvfs_blocked && !clock_test.bells, "sensor loss keeps verified floor");
	*reg(0x0c2650c0) = TSENS_VALID | 410;
	for (unsigned i = 1; i <= ALIOTH_GPU_REARM_SAMPLES; ++i) runtime_clock_tick(30250 + 50 * i);
	CHECK(!dvfs.policy.locked && dvfs.policy.recoveries == 1 && dvfs.policy.ceiling == 2 &&
	    dvfs.policy.need_progress && !clock_test.bells, "sensor rearm needs 40 new samples and new progress");
	rp_boost();
}

static void
recovery_policy_cooling(void)
{
	rp_start(true);
	*reg(0x0c2630dc) = TSENS_VALID | (10 * ALIOTH_GPU_HOT + 100);
	runtime_clock_tick(300);
	*reg(0x0c2630dc) = TSENS_VALID | 420;
	for (unsigned i = 1; i < 40; ++i) runtime_clock_tick(300 + 50 * i);
	CHECK(dvfs.policy.stopped && dvfs.policy.cooling && dvfs.policy.good == 39, "cooldown underway");
	rp_recover();
	CHECK(recovery_policy_resume() && dvfs.policy.locked && dvfs.policy.stopped &&
	    dvfs.policy.cooling && !dvfs.policy.good, "restart preserves STOP and resets cool time");
	for (unsigned i = 1; i <= 200; ++i) runtime_clock_tick(30250 + 50 * i);
	CHECK(dvfs.policy.locked && !clock_test.bells, "less than ten seconds since the first fresh sample");
	runtime_clock_tick(40300);
	CHECK(!dvfs.policy.locked && dvfs.policy.need_progress && !clock_test.bells,
	    "normal thermal recovery still requires a new fence");
}

static void
recovery_policy_guards(void)
{
	rp_start(true);
	rp_recover();
	dvfs.policy.rearm = false;
	*reg(0x0c2630dc) = TSENS_VALID | (10 * ALIOTH_GPU_HOT + 100);
	CHECK(recovery_policy_resume() && dvfs.policy.locked && !dvfs.policy.cooling &&
	    dvfs.policy.stopped && !dvfs_blocked && !clock_test.bells, "hard trip with rearm off stays at 305");
	*reg(0x0c2630dc) = TSENS_VALID | 420;
	rp_recover();
	CHECK(recovery_policy_resume() && dvfs.policy.locked && !dvfs_blocked &&
	    dvfs.confirmed == 1 && !clock_test.bells && gpu_hangs == 2, "prior floor lock survives another reset");
}

static void
recovery_policy_unarmed(void)
{
	rp_start(false);
	rp_recover();
	CHECK(recovery_policy_resume() && !dvfs_armed && !dvfs.policy.mode && !dvfs.confirmed &&
	    !clock_test.bells && !runtime_clock_tick(30300), "no governor added on recovery");
}

static void
recovery_policy_failed_epoch(void)
{
	rp_start(true);
	dvfs.epoch.failed = true;
	rp_recover();
	CHECK(recovery_policy_resume() && dvfs.policy.locked && !dvfs.policy.cooling &&
	    !dvfs_blocked && dvfs.epoch.failed && dvfs.confirmed == 1 && !clock_test.bells,
	    "old vote failure stays terminal with fresh verified floor");
}

static void
rp_invalid_recovery(unsigned what)
{
	rp_start(true);
	rp_recover();
	if (what == 0) rest_gmu_hz = 305500000;
	if (what == 1) hfi->queue[1].write += 4;
	if (what == 2) gpu_dropped++;
	if (what == 3) gpu_timed--;
	if (what == 4) hfi_number = 6;
	CHECK(!recovery_policy_resume() && dvfs_blocked && dvfs.policy.locked &&
	    !dvfs_last_hz && !clock_test.bells, "unverified restart %u cannot vote", what);
}

static void recovery_policy_bad_count(void) { rp_invalid_recovery(0); }
static void recovery_policy_reply(void) { rp_invalid_recovery(1); }
static void recovery_policy_drop(void) { rp_invalid_recovery(2); }
static void recovery_policy_timed(void) { rp_invalid_recovery(3); }
static void recovery_policy_sequence(void) { rp_invalid_recovery(4); }

#define GPU_REST_POLICY_SCENARIOS \
	{ "recovery_policy_cycle", recovery_policy_cycle }, \
	{ "recovery_policy_rearm", recovery_policy_rearm }, \
	{ "recovery_policy_cooling", recovery_policy_cooling }, \
	{ "recovery_policy_guards", recovery_policy_guards }, \
	{ "recovery_policy_unarmed", recovery_policy_unarmed }, \
	{ "recovery_policy_failed_epoch", recovery_policy_failed_epoch }, \
	{ "recovery_policy_bad_count", recovery_policy_bad_count }, \
	{ "recovery_policy_reply", recovery_policy_reply }, \
	{ "recovery_policy_drop", recovery_policy_drop }, \
	{ "recovery_policy_timed", recovery_policy_timed }, \
	{ "recovery_policy_sequence", recovery_policy_sequence }, \
	{ "rest_policy_settle", rest_policy_settle }, \
	{ "rest_policy_cycle", rest_policy_cycle }, { "rest_policy_floor", rest_policy_floor }, \
	{ "rest_policy_unarmed", rest_policy_unarmed }, { "rest_policy_refuse", rest_policy_refuse }, \
	{ "rest_policy_cancelled", rest_policy_cancelled }, { "rest_policy_bad_count", rest_policy_bad_count }, \
	{ "rest_policy_bad_vote", rest_policy_bad_vote }, { "rest_policy_unmeasured", rest_policy_unmeasured }, \
	{ "rest_policy_stale_reply", rest_policy_stale_reply }, { "rest_policy_no_sensor", rest_policy_no_sensor }, \
	{ "rest_policy_hot", rest_policy_hot }, { "rest_policy_sequence", rest_policy_sequence }, \
	{ "rest_policy_locked", rest_policy_locked }, { "rest_policy_clock", rest_policy_clock }, \
	{ "rest_policy_fence_lost", rest_policy_fence_lost }, { "rest_policy_fast_trip", rest_policy_fast_trip },
