/* A hung queue, no slumber message. Model the GDSC dropping GX and
 * the halted CP retiring one last submission on the bus, if requested. */
static bool recovery_progress, recovery_power_stuck;
static void
recovery_write(vm_offset_t a, uint32_t v)
{
	gx_model_write(a, v);
	if (a == GPUCC + GPUCC_GX_GDSCR && recovery_power_stuck) *reg(a) |= GDSC_POWER_ON;
	if (a == gbif.base + GBIF_HALT && v == 2 && recovery_progress) *gx_done = 42;
	if (a == GPUCC + GPUCC_GX_GDSCR && (v & GDSC_SW_COLLAPSE) && !recovery_power_stuck) {
		*reg(a) = GDSC_SW_COLLAPSE;
		*reg(GMU + GMU_SPTPRAC_PWR_CLK_STATUS) = 0xc0;
		*reg(gpu.base + CP_RB_RPTR) = 0;
		*reg(gpu.base + CP_HW_FAULT) = 0;
		*reg(gpu.base + RBBM_STATUS) = 0;
	}
}

static void
restart_setup(bool lease)
{
	gx_setup(true, lease);
	observe_write = recovery_write;
	gx_rest.mode = 0;
	gpu_health_started = adreno_recover = true;
	gpu_fence = 44;
	*reg(gpu.base + RBBM_STATUS) = 0x100000;
	gmu_space.tables = gmu_space.original;
	gmu_space.table_count = 1;
	static uint64_t table[512];
	gmu_space.tables[0].table = gmu_space.root = table;
	gmu_space.tables[0].phys = 0x345000;
	vm_offset_t cb = SMMU + smmu_context(&gmu_space);
	*reg(SMMU + SMMU_SMR(GMU_MATCH)) = 0x84000005;
	*reg(SMMU + SMMU_S2CR(GMU_MATCH)) = 1;
	*reg(SMMU + smmu_page + SMMU_CBAR(1)) = SMMU_CBAR_STAGE_1;
	*reg(SMMU + smmu_page + SMMU_CBA2R(1)) = SMMU_CBA2R_64_BIT;
	*reg(cb + SMMU_CB_TTBR0) = 0x345000;
	*reg(cb + SMMU_CB_TTBR0 + 4) = 1u << 16;
	*reg(cb + SMMU_CB_SCTLR) = SMMU_SCTLR_ON;
	*reg(cb + SMMU_CB_TCR) = SMMU_TCR_39_BITS;
	*reg(cb + SMMU_CB_TCR2) = SMMU_TCR2 | 0x60;
	*reg(cb + SMMU_CB_MAIR0) = SMMU_MAIR0;
	*reg(cb + SMMU_CB_FSR) = 0x400;
	CHECK(restart_gmu_context(), "CB1 live");
}

static void
recovery_cycle(bool lease)
{
	restart_setup(lease);
	uint32_t done = 0;
	unsigned start = write_count;
	recovery_progress = lease;
	gx_inject = true;
	const char *failed = hakios_gpu_restart(&done);
	CHECK(!failed, "failed at %s", failed);
	CHECK(done == (lease ? 42u : 41u) && gpu_completed_fence() == 44 && gpu_timed == 44 &&
	    gpu_restarts == 1 && gpu_hangs == 1 && gpu_recovery_health_ok(), "retire exactly the suffix");
	CHECK(gx_rest.phase == GX_UP && !gx_rest_no_measure && !dvfs_blocked && kll.online == lease &&
	    restart_gmu_context() && rest_llc_ready() && gx_model_commands == 3 && ring_at == 15 && ring_sent == 15,
	    "contexts, lease, SQE and fresh sentinel");
	int clear = written(GMU + GMU_AHB_FENCE_STATUS_CLR, 7, start);
	int open = written(GMU + GMU_AO_AHB_FENCE_CTRL, 0, start);
	int stop = written(GMU + GMU_CM3_SYSRESET, 1, start);
	int halt = written(gpu.base + RBBM_GBIF_HALT, 1, start);
	int reset = written(gpu.base + RBBM_SW_RESET_CMD, 1, start);
	int off = written(GPUCC + GPUCC_GX_GDSCR, GDSC_POWER_ON | GDSC_SW_COLLAPSE, start);
	int release = written(gbif.base + GBIF_HALT, 0, start);
	int rs = written(GMU + GMU_RSCC_CONTROL_REQ, 1, start);
	int wake = written(GMU + GMU_CM3_SYSRESET, 0, start);
	int sqe = written(gpu.base + CP_SQE_CNTL, 1, start);
	CHECK(clear >= 0 && clear < open && open < stop && stop < halt && halt < reset && reset < off &&
	    off < release && release < rs && rs < wake && wake < sqe, "AHB, CM3, halt, reset, collapse, RSCC, wake, SQE");
	uint64_t faults, cap;
	CHECK(hakios_gpu_parameter(9, &faults) && faults == 1 && hakios_gpu_parameter(0x48524631, &cap) &&
	    cap == 1, "publish both the fault and the wait contract");
	CHECK(hakios_gpu_submit(NULL, NULL, 0, false) == 45 && !hakios_gpu_done(45), "new submission, no stale completion");
	*gx_done = 45;
	CHECK(hakios_gpu_done(45) && !gx_wrong_read, "new completion");
}

static void recovery_plain(void) { recovery_cycle(false); }
static void recovery_llc(void) { recovery_cycle(true); }

static void
recovery_off(void)
{
	restart_setup(true);
	adreno_recover = false;
	unsigned start = write_count;
	uint32_t done = 0;
	CHECK(hakios_gpu_restart(&done) && write_count == start && !gpu_restarts, "disabled");
	adreno_recover = true;
	*gx_done = 44;
	const char *late = hakios_gpu_restart(&done);
	CHECK(late && !strcmp(late, "late") && write_count == start && !gpu_hangs, "completion at timeout");
}

static void
recovery_bad(const char *stage)
{
	uint32_t done = 0;
	const char *failed = hakios_gpu_restart(&done);
	CHECK(failed && !strcmp(failed, stage), "stop at %s, saw %s", stage, failed ? failed : "success");
	CHECK(!gpu_restarts && *gx_done == 41 && gpu_timed == 41 && gx_rest.phase == GX_FAILED &&
	    !hakios_gpu_submit(NULL, NULL, 0, false) && dvfs_blocked && !gx_wrong_read,
	    "no fake completion, no new work, no unsafe read");
}
static void recovery_halt(void) { restart_setup(true); gx_no_halt = true; recovery_bad("halt"); }
static void recovery_power(void) { restart_setup(false); recovery_power_stuck = true; recovery_bad("gx"); }
static void recovery_cb0(void) { restart_setup(true); gx_fault = GX_NO_CONTEXT; recovery_bad("rscc"); }
static void recovery_cb1(void) { restart_setup(false); *reg(SMMU + SMMU_SMR(GMU_MATCH)) = 0; recovery_bad("contexts"); }
static void recovery_gmu(void) { restart_setup(true); rest_hfi_fault = REST_HFI_BAD_FW; recovery_bad("gmu"); }
static void recovery_stale(void) { restart_setup(true); gx_omit_write = true; recovery_bad("selftest"); }
