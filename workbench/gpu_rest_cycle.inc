/* Exercise slumber and the first client in one instance of the driver.
 * Lose the CP registers, ring cursors and SCACHE route on every collapse.
 * Deliberately keep all pages including the old self-test success word. */
static uint32_t gx_model_ring[RING_WORDS];
static unsigned gx_model_commands;
static bool gx_omit_write, gx_no_halt, gx_inject, gx_drop_req;
enum gx_after_req {
	GX_OK, GX_HANDSHAKE, GX_NOT_HELD, GX_NO_CLOCK, GX_NO_CONTEXT,
	GX_PLAIN_MAIR, GX_DOMAIN_ON, GX_LOST_TLB
};
static enum gx_after_req gx_fault;
static bool gx_req, gx_wrong_read;
static vm_offset_t gx_lose;
static uint32_t *gx_done;

static bool
gx_reg(vm_offset_t addr)
{
	return addr >= gpu.base && addr < gpu.base + gpu.size && !(addr >= gbif.base && addr < gbif.base + gbif.size);
}

static void
gx_model_read(vm_offset_t addr)
{
	if (gx_fault == GX_NO_CLOCK && gx_req && addr >= SMMU && addr < SMMU + 0x10000) gx_wrong_read = true;
	if (gx_reg(addr)) CHECK(*reg(GPUCC + GPUCC_GX_GDSCR) & GDSC_POWER_ON, "GX read while asleep %#lx", (unsigned long)addr);
}

static void
gx_model_write(vm_offset_t addr, uint32_t value)
{
	static const uint32_t lost[] = { CP_RB_BASE, CP_RB_BASE + 4, CP_RB_CNTL, CP_RB_RPTR, CP_RB_WPTR,
	    CP_SQE_INSTR_BASE, CP_SQE_INSTR_BASE + 4, CP_APRIV_CNTL, CP_SQE_CNTL };
	gx_model_read(addr);
	rest_hfi_write(addr, value);
	llc_write(addr, value);
	if (addr == gpu.base + RBBM_GBIF_HALT) *reg(gpu.base + RBBM_GBIF_HALT_ACK) = value;
	if (addr == gbif.base + GBIF_HALT) {
		*reg(gbif.base + GBIF_HALT_ACK) = gx_no_halt ? 0 : 3;
		if (gx_inject && value == 1) {
			gx_inject = false;
			/* Also fail closed if called directly while the timer owns the lock. */
			CHECK(!hakios_gpu_submit(NULL, NULL, 0, false), "no interleaved ring write");
		}
	}
	if (addr == GMU + GMU_HOST2GMU_INTR_SET && value == 1 &&
	    !(*reg(GPUCC + GPUCC_GX_GDSCR) & GDSC_POWER_ON)) {
		for (unsigned i = 0; i < sizeof(lost) / sizeof(*lost); ++i) *reg(gpu.base + lost[i]) = 0;
		*reg(gbif.base + GBIF_SCACHE_CNTL1) = kll.route;
	}
	if (gx_drop_req && addr == GMU + GMU_RSCC_CONTROL_REQ && value == 1)
		*reg(rscc.base + RSCC_RSC_STATUS0_DRV0) &= ~RSCC_ASLEEP;
	if (addr == GMU + GMU_RSCC_CONTROL_REQ && value == 1) {
		gx_req = true;
		if (gx_fault == GX_HANDSHAKE) *reg(rscc.base + RSCC_SEQ_BUSY_DRV0) = 0x11;
	}
	if (addr == GMU + GMU_RSCC_CONTROL_REQ && !value && gx_req) {
		vm_offset_t cb = SMMU + smmu_context(&core_space);
		switch (gx_fault) {
		case GX_NOT_HELD: *reg(rscc.base + RSCC_RSC_STATUS0_DRV0) = 0x1000000; break;
		case GX_NO_CLOCK: *reg(GPUCC + GPUCC_SMMU_VOTE_CBCR) = CBCR_OFF; break;
		case GX_NO_CONTEXT: *reg(cb + SMMU_CB_TCR) = 0x4; break;
		case GX_PLAIN_MAIR: *reg(cb + SMMU_CB_MAIR1) = 0x55; break;
		case GX_DOMAIN_ON: *reg(GPUCC + GPUCC_GX_GDSCR) = GDSC_POWER_ON; break;
		case GX_LOST_TLB: kll_tlb_failed = true; break;
		default: break;
		}
	}
	if (addr == gx_lose) *reg(addr) ^= 1;
	if (addr == gpu.base + CP_RB_WPTR) {
		CHECK(*reg(gpu.base + CP_SQE_CNTL) == 1 && rest_llc_ready(), "route and SQE before commands");
		*reg(gpu.base + CP_RB_RPTR) = value;
		if (gx_rest.phase == GX_WAKING) {
			unsigned n = ++gx_model_commands % 3;
			CHECK(value == (n == 1 ? 9 : n == 2 ? 11 : 15), "restart from zero, packet end %u", value);
			if (!n) {
				CHECK(!*(uint32_t *)core_scratch.memory && gx_model_ring[14] == 0x600dc0de, "fresh scratch");
				if (!gx_omit_write) *(uint32_t *)core_scratch.memory = gx_model_ring[14];
			}
		} else {
			CHECK(gx_rest.phase == GX_UP && !dvfs_blocked, "submission after resume");
		}
	}
}

static void
gx_setup(bool service, bool lease)
{
	rest_hfi_fixture();
	llc_rest_setup(lease);
	observe_read = gx_model_read;
	observe_write = gx_model_write;
	smmu_pages = 8;
	smmu_page = 4096;
	quiet = true;
	fake_delay_divisor = 100;
	zap_is_loaded = true;
	core_ring.memory = (vm_offset_t)gx_model_ring;
	gx_done = (uint32_t *)(core_scratch.memory + GPU_FENCE_AT);
	*(uint32_t *)core_scratch.memory = 0x600dc0de;
	*gx_done = gpu_timed = gpu_fence = service ? 41 : 0;
	*reg(gpu.base + CP_RB_RPTR) = ring_at = ring_sent = 79;
	*reg(gpu.base + CP_SQE_CNTL) = 1;
	gpu_kept = service;
	gpu_opp_state = OPP_STAGED;
	boot_args = service ? "gpu_rest=2 adreno_gov=0" : "gpu_rest=1";
	CHECK(gx_quiet() && rest_gmu_ready(), "ready to stop");
	if (service) {
		CHECK(gx_rest_start() && gx_rest.mode == 2 && gx_rest.seconds == 2 && hakios_gpu_timer_requested(), "armed");
		gpu_opp_service(true);
	}
}

static void
gx_boot(void)
{
	gx_setup(false, true);
	CHECK(gx_rest_start() && logged("cycle PASS") && gx_rest.phase == GX_UP && !gx_rest.mode,
	    "one pre-service cycle: %s", log_text);
	CHECK(gx_model_commands == 3 && !gpu_kept && gpu_opp_state == OPP_STAGED &&
	    gpu_opp.measured_hz == 305000080 && rest_llc_ready() && !gpu_fence, "original evidence, no client");
}

static void
gx_cycle(void)
{
	gx_setup(true, true);
	hakios_rest_enabled = true;
	uint64_t leaf = core_space.last_table[0];
	*gx_done = 40;
	gx_idle_tick(1000);
	gx_idle_tick(3000000);
	CHECK(!gx_rest.idle && !gx_rest.sleeps, "outstanding work");
	*gx_done = 41;
	cmd_us = 3100000;
	CHECK(hakios_alioth_gpu_guard_tick() && gx_rest.idle == cmd_us, "observed completion");
	cmd_us += 1999999;
	CHECK(hakios_alioth_gpu_guard_tick() && !gx_rest.sleeps, "no early stop");
	gx_inject = true;
	cmd_us++;
	CHECK(hakios_alioth_gpu_guard_tick() && gx_rest.phase == GX_SLEEP && !gx_inject &&
	    hakios_rest_gpu.level == REST_GX_ASLEEP,
	    "slept at the deadline: %s", log_text);
	uint64_t ib[2] = {1,1};
	unsigned before = write_count;
	cmd_us += 30000000;
	hakios_gpu_ib(ib);
	CHECK(hakios_alioth_gpu_guard_tick() && logged("sleeping=1") && !ib[0] && !ib[1] &&
	    !hakios_adreno_core_mhz() && write_count == before && gpu_kept, "quiet while asleep");
	CHECK(hakios_gpu_submit(NULL, NULL, 0, true) == 42 && gx_rest.wakes == 1 &&
	    hakios_rest_gpu.level == 1 && gx_rest.longest && *gx_done == 41 && core_space.last_table[0] == leaf,
	    "new fence after a verified cycle: %s", log_text);
	*gx_done = 42;
	CHECK(!gx_rest.idle && gx_sleep() && hakios_gpu_submit(NULL, NULL, 0, false) == 43 &&
	    gx_model_commands == 6 && gx_rest.wakes == 2, "two independent restarts");
}

static void
gx_options(void)
{
	gx_setup(false, false);
	const char *reject[] = { "", "gpu_rest=0", "gpu_rest=3", "gpu_rest=1 gpu_hwcg=1",
	    "gpu_rest=2 gpu_rest_s=0", "gpu_rest=2 gpu_rest_s=3601", "gpu_rest=1 adreno_dirty=1",
	    "gpu_rest=2 alioth_hfi_watch=1" };
	unsigned before = write_count;
	for (unsigned i = 0; i < sizeof(reject)/sizeof(*reject); i++) {
		boot_args = reject[i];
		CHECK(gx_rest_start() && !gx_rest.mode && write_count == before, "inert with %s", boot_args);
	}
	boot_args = "gpu_rest=2 gpu_rest_s=11";
	CHECK(gx_rest_start() && gx_rest.mode == 2 && gx_rest.seconds == 11 && write_count == before,
	    "runtime selection does not force a boot cycle");
}

static void
gx_exit(bool panic)
{
	gx_setup(true, true);
	CHECK(gx_sleep() && !core_is_on && !gmu_runs && kll.online, "GX asleep, tables retained");
	CHECK(hakios_gpu_unmap(GPU_ADDRESSES_START, 4096) &&
	    written(SMMU + smmu_context(&core_space) + SMMU_CB_TLBSYNC, 1, 0) >= 0, "live CX invalidation");
	unsigned before = write_count;
	if (panic) hakios_adreno_quiesce();
	else hakios_gpu_stop();
	CHECK(!core_space_is_on && !gmu_space_is_on && !kll.changed && !kll.poisoned &&
	    !kll_mair && !*reg(SMMU + 0x803c), "lease and both streams returned, panic=%d", panic);
	CHECK(written(GMU + GMU_RSCC_CONTROL_REQ, 2, before) < 0 &&
	    written(GMU + GMU_HOST2GMU_INTR_SET, 1, before) < 0 &&
	    !hakios_gpu_submit(NULL, NULL, 0, false) && !hakios_alioth_gpu_guard_tick() &&
	    !gx_model_commands && !gx_rest.wakes, "neither wake nor queue a shutdown vote");
	CHECK(panic ? !scm_calls : !zap_is_loaded, "no SCM on panic, unload zap at normal stop");
}
static void gx_end(void) { gx_exit(false); }
static void gx_panic(void) { gx_exit(true); }

static void
gx_halt_refused(void)
{
	gx_setup(true, false);
	gx_no_halt = true;
	unsigned before = write_count;
	CHECK(!gx_sleep() && !gx_rest.mode && gx_rest.phase == GX_UP && !dvfs_blocked &&
	    !*reg(gbif.base + GBIF_HALT) && written(GMU + GMU_HOST2GMU_INTR_SET, 1u<<31, before) < 0 &&
	    logged("left on, no retry") && hakios_gpu_submit(NULL,NULL,0,false) == 42,
	    "cancel before OOB release leaves the original GPU usable: %s", log_text);
}

static void
gx_stop_failed(enum rest_hfi_failure fault, bool rsc)
{
	gx_setup(true, false);
	gx_drop_req = rsc;
	rest_hfi_fault = fault;
	rest_hfi_at = 6;
	unsigned before = write_count;
	CHECK(!gx_sleep() && gx_rest.phase == GX_FAILED && !gx_rest.sleeps &&
	    !hakios_gpu_submit(NULL,NULL,0,false) && dvfs_blocked && !gx_model_commands,
	    "no new work after uncertain slumber");
	CHECK(written(GPUCC + GPUCC_GX_GDSCR, 1, before) < 0 && !core_runs &&
	    written(GMU + GMU_RSCC_CONTROL_REQ, 2, before) < 0, "no forced collapse or wake");
	if (!rsc) CHECK(written(GMU + GMU_CM3_SYSRESET, 1, before) < 0 &&
	    written(GMU + GMU_RSCC_CONTROL_REQ, 1, before) < 0 &&
	    logged("gx_on=1"), "GMU and GX left powered on missing or negative ACK");
}
static void gx_no_reply(void) { gx_stop_failed(REST_HFI_NO_REPLY, false); }
static void gx_rejected(void) { gx_stop_failed(REST_HFI_REFUSE, false); }
static void gx_no_rscc(void) {
	gx_stop_failed(REST_HFI_GOOD, true);
	CHECK(logged("FAILED RSCC asleep") && logged("status_req=0 ") && !*reg(GMU + GMU_RSCC_CONTROL_REQ),
	    "report the missing sleep bit, release the request");
}

/* Asleep, the sequencer stands in its program and stays busy until the
 * wake request: on the phone it read 1 for 128 ms and the restart after
 * a hang gave up over it (rec163, 12-31). Linux does not look at it here
 * either. The sleep bit must still hold. */
static void
gx_release_first(void)
{
	gx_setup(false, false);
	gx_fault = GX_HANDSHAKE;
	CHECK(gx_rest_start() && logged("cycle PASS") && logged("seq_req=0x11") &&
	    logged("seq_end=0x11 ") && logged("CB0 ok llc=0 mair1=0") &&
	    gx_rest.wakes == 1 && !kll.changed && !kll.online && !kll_mapping,
	    "no LLC, sequencer busy while asleep: %s", log_text);
}
static void
gx_after_drop(enum gx_after_req fault, bool lease, const char *cause, const char *value)
{
	gx_setup(true, lease);
	gx_fault = fault;
	unsigned before = write_count;
	CHECK(!gx_sleep() && !gx_wrong_read && gx_rest.phase == GX_FAILED && dvfs_blocked &&
	    !gx_rest.sleeps && !gx_rest.wakes && !core_runs && !gmu_runs && !*reg(GMU + GMU_RSCC_CONTROL_REQ) &&
	    written(GMU + GMU_RSCC_CONTROL_REQ, 2, before) < 0 &&
	    !hakios_gpu_submit(NULL, NULL, 0, false) && logged(cause) && logged(value),
	    "named failure on drop: %s", log_text);
}
/* ...and after the wake request it must come to rest, or nothing more is written to the GMU. */
static void
gx_seq_stuck(void)
{
	gx_setup(true, false);
	CHECK(gx_sleep() && gx_rest.phase == GX_SLEEP, "asleep with a busy sequencer: %s", log_text);
	rest_hfi_fault = REST_HFI_BUSY;
	CHECK(!gx_wake() && gx_rest.phase == GX_FAILED && dvfs_blocked && !gx_rest.wakes && !core_runs &&
	    !*reg(GMU + GMU_RSCC_CONTROL_REQ), "a sequencer that never rests: %s", log_text);
}
static void gx_not_held(void) { gx_after_drop(GX_NOT_HELD, true, "FAILED RSCC lost sleep", "status_end=0x1000000"); }
static void gx_cx_gate(void) { gx_after_drop(GX_NO_CLOCK, false, "FAILED CX clocks", "SMMU_VOTE_CBCR=0x80000000"); }
static void gx_cb_tcr(void) { gx_after_drop(GX_NO_CONTEXT, true, "FAILED CB0", "TCR=0x4 "); }
static void gx_cb_plain(void) { gx_after_drop(GX_PLAIN_MAIR, false, "FAILED CB0", "MAIR1=0x55 "); }
static void gx_did_not_stay_off(void) { gx_after_drop(GX_DOMAIN_ON, true, "FAILED GX power", "gx_gdscr=0x80000000"); }
static void gx_tlb_lost(void) { gx_after_drop(GX_LOST_TLB, true, "FAILED CX clocks", "tlb_failed=1"); }

static void
gx_lost(uint32_t offset)
{
	gx_setup(true, true);
	CHECK(gx_sleep(), "entered slumber");
	if (offset == 1) gx_omit_write = true;
	else if (offset == 2) gx_lose = gbif.base + GBIF_SCACHE_CNTL1;
	else if (offset == 3) *reg(SMMU + smmu_context(&core_space) + SMMU_CB_MAIR1) = 0;
	else gx_lose = gpu.base + offset;
	CHECK(!hakios_gpu_submit(NULL,NULL,0,false) && dvfs_blocked && !gx_rest.wakes &&
	    *gx_done == 41 && gpu_fence == 41 && gx_model_commands == (offset == 1 ? 3u : 0u),
	    "lost restore %#x cannot publish a client packet", offset);
	unsigned before = write_count;
	CHECK(!hakios_gpu_submit(NULL,NULL,0,false) && !hakios_gpu_recover() &&
	    write_count == before, "no replay after failure");
}
static void gx_no_word(void) { gx_lost(1); }
static void gx_no_route(void) { gx_lost(2); }
static void gx_no_mair(void) { gx_lost(3); }
static void gx_no_ring(void) { gx_lost(CP_RB_BASE); }
static void gx_no_sqe(void) { gx_lost(CP_SQE_INSTR_BASE); }
static void gx_no_ctrl(void) { gx_lost(CP_RB_CNTL); }
static void gx_no_apriv(void) { gx_lost(CP_APRIV_CNTL); }

static void
gx_lost_cx(void)
{
	gx_setup(true, true);
	CHECK(gx_sleep(), "asleep");
	*reg(GCC + GCC_GPU_CFG_AHB_CBCR) = CBCR_OFF;
	unsigned before = write_count;
	uint64_t leaf = core_space.last_table[0];
	CHECK(!hakios_gpu_unmap(GPU_ADDRESSES_START, 4096) && hakios_gpu_llc_quarantined() &&
	    core_space.last_table[0] == leaf && !hakios_gpu_submit(NULL,NULL,0,false), "retain mapping");
	hakios_adreno_quiesce();
	CHECK(write_count == before && logged("exit CX unreachable"), "no bus access after a lost clock");
}

static void
gx_bad_wake(void)
{
	gx_setup(true, true);
	CHECK(gx_sleep(), "asleep");
	rest_hfi_at = 3;
	rest_hfi_fault = REST_HFI_BAD_ECHO;
	CHECK(!hakios_gpu_submit(NULL,NULL,0,false) && !gmu_talks && dvfs_blocked, "startup ACK lost");
	unsigned before = write_count;
	hakios_gpu_stop();
	CHECK(written(GMU + GMU_HOST2GMU_INTR_SET, 1, before) < 0 && !gx_model_commands,
	    "never use the failed queue during teardown");
}

static void
gx_exit_stalled(bool lease)
{
	gx_setup(true, lease);
	CHECK(gx_sleep(), "sleep before restart");
	gx_omit_write = true;
	CHECK(!hakios_gpu_submit(NULL,NULL,0,false) && gx_rest.phase == GX_FAILED && core_runs,
	    "unconfirmed CP command despite the retired client fence");
	unsigned before = write_count;
	hakios_gpu_stop();
	int halt = written(gpu.base + RBBM_GBIF_HALT, 1, before);
	CHECK(halt >= 0 && written(GMU + GMU_CM3_SYSRESET, 1, before) > halt &&
	    written(GMU + GMU_HOST2GMU_INTR_SET, 1, before) < 0 && !kll.changed && !kll.poisoned,
	    "hard halt without another HFI request before teardown");
}
static void gx_exit_llc(void) { gx_exit_stalled(true); }
static void gx_exit_plain(void) { gx_exit_stalled(false); }

/* Cover a real intermediate perf vote and a floor vote between the
 * initial five commands and slumber. Next boot of the GMU must start
 * with a fresh number one, not continue the old vote history. */
static void
gx_governor_write(vm_offset_t addr, uint32_t value)
{
	if (gx_rest.phase == GX_UP &&
	    ((addr == GMU + GMU_HOST2GMU_INTR_SET && value == 1) || addr == GCC + GCC_MEASURE_CTL)) {
		runtime_clock_write(addr, value);
		return;
	}
	if (gx_rest.phase == GX_DOWN && addr == GMU + GMU_HOST2GMU_INTR_SET && value == 1) {
		volatile struct hfi_queue *q = &hfi->queue[0];
		volatile uint32_t *ring = (volatile uint32_t *)((vm_offset_t)hfi + HFI_QUEUE_AT(0));
		CHECK(ring[q->read] == 0x800321 && hfi_number == 8, "slumber follows the two votes");
		uint32_t reply[] = { 0x710321, ring[q->read], 0 };
		q->read = q->write;
		answer(reply, 3);
		*reg(GMU + GMU_GMU2HOST_INTR_INFO) |= 1;
		*reg(GMU + GMU_SPTPRAC_PWR_CLK_STATUS) = 0xc0;
		*reg(GPUCC + GPUCC_GX_GDSCR) = 0;
		*reg(gpu.base + CP_RB_RPTR) = 0;
		return;
	}
	gx_model_write(addr, value);
}

static void
gx_governor(void)
{
	gx_setup(true, true);
	gpu_opp_state = OPP_STAGED;
	speed_bin = 2;
	gpu_exact = 1;
	boot_args = "gpu_rest=2";
	alioth_default_cap = alioth_service_cap(hakios_board(), true);
	alioth_gpu_temp_start(hakios_board());
	alioth_runtime_start(hakios_board());
	gpu_opp_service(true);
	clock_test.scenario = CLOCK_FRAME;
	observe_write = gx_governor_write;
	cmd_us = 250000;
	CHECK(hakios_alioth_gpu_guard_tick() == 50 && dvfs_live() && dvfs.policy.sampled, "board policy");
	rp_done = gx_done;
	rp_boost();
	CHECK(gx_sleep() && gx_rest.phase == GX_SLEEP && dvfs.confirmed == 1 &&
	    clock_test.bells == 2, "verified 400 to 305: %s", log_text);
	cmd_us += 60000000;
	CHECK(hakios_alioth_gpu_guard_tick() == 50 && gx_rest.phase == GX_SLEEP, "no votes in slumber");
	CHECK(hakios_gpu_submit(NULL,NULL,0,true) == 43 && hfi_number == 5 && !dvfs.epoch.acknowledged &&
	    dvfs_live() && dvfs.confirmed == 1 && !dvfs.policy.locked, "fresh governor history: %s", log_text);
	*gx_done = gpu_fence;
	cmd_us += 50000;
	CHECK(hakios_alioth_gpu_guard_tick() == 50 && !dvfs.policy.locked, "sleep is not a late guard");
	bzero(&clock_test, sizeof(clock_test));
	clock_test.scenario = CLOCK_FRAME;
	rp_boost();
}

static void
gx_unmap_timeout_write(vm_offset_t addr, uint32_t value)
{
	if (addr == SMMU + smmu_context(&core_space) + SMMU_CB_TLBSYNC)
		*reg(SMMU + smmu_context(&core_space) + SMMU_CB_TLBSTATUS) = 1;
}

static void
gx_unmap_timeout(void)
{
	gx_setup(true, false);
	CHECK(gx_sleep(), "entered without LLC");
	observe_write = gx_unmap_timeout_write;
	CHECK(!hakios_gpu_unmap(GPU_ADDRESSES_START, 4096) && hakios_gpu_llc_quarantined() &&
	    !hakios_gpu_submit(NULL,NULL,0,false) && !gx_model_commands,
	    "a failed invalidation must retain the buffer even without the cache");
}

#define GPU_REST_CYCLE_SCENARIOS \
	{ "gx_release_first", gx_release_first }, { "gx_seq_stuck", gx_seq_stuck }, { "gx_not_held", gx_not_held }, \
	{ "gx_cx_gate", gx_cx_gate }, { "gx_cb_tcr", gx_cb_tcr }, { "gx_cb_plain", gx_cb_plain }, \
	{ "gx_did_not_stay_off", gx_did_not_stay_off }, { "gx_tlb_lost", gx_tlb_lost }, \
	{ "gx_unmap_timeout", gx_unmap_timeout }, \
	{ "gx_governor", gx_governor }, { "gx_exit_llc", gx_exit_llc }, { "gx_exit_plain", gx_exit_plain }, \
	{ "gx_bad_wake", gx_bad_wake }, { "gx_lost_cx", gx_lost_cx }, \
	{ "gx_boot", gx_boot }, { "gx_cycle", gx_cycle }, { "gx_options", gx_options }, \
	{ "gx_end", gx_end }, { "gx_panic", gx_panic }, { "gx_halt_refused", gx_halt_refused }, \
	{ "gx_no_reply", gx_no_reply }, { "gx_rejected", gx_rejected }, { "gx_no_rscc", gx_no_rscc }, \
	{ "gx_no_word", gx_no_word }, { "gx_no_route", gx_no_route }, { "gx_no_mair", gx_no_mair }, \
	{ "gx_no_ring", gx_no_ring }, { "gx_no_sqe", gx_no_sqe }, \
	{ "gx_no_ctrl", gx_no_ctrl }, { "gx_no_apriv", gx_no_apriv },
