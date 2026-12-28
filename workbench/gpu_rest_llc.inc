/* Host-only register model. Actual GMU slumber and data retention on
 * the phone are not covered. Every positive case keeps a real PTE. */
static unsigned llc_rest_cx_reads, llc_rest_bank_reads;

static void
llc_rest_read(vm_offset_t addr)
{
	if (addr >= KLL_BANK(0) && addr <= KLL_BCAST + KLL_VERSION) llc_rest_bank_reads++;
	if (addr >= gbif.base && addr < gbif.base + gbif.size) llc_rest_cx_reads++;
	else if (addr >= gpu.phys && addr < gpu.phys + 0x60000) CHECK(false, "read from 3D core");
	if (addr >= smmu.base && addr < smmu.base + smmu.size) llc_rest_cx_reads++;
}

static void
llc_rest_setup(bool lease)
{
	if (lease) {
		llc_firmware(K_OK);
		CHECK(kll_start(), "active slices");
	} else {
		llc_setup();
		boot_args = "gpu_llc=0";
	}
	gcc.base = gcc.phys;
	gpucc.base = gpucc.phys;
	gmu.base = gmu.phys;
	gmu_runs = gmu_talks = rsc_awake = core_runs = true;
	*reg(GCC + GCC_GPU_CFG_AHB_CBCR) = CBCR_ENABLE;
	*reg(GPUCC + GPUCC_AHB_CBCR) = *reg(GPUCC + GPUCC_CX_GMU_CBCR) = CBCR_ENABLE;
	*reg(GPUCC + GPUCC_SMMU_VOTE_CBCR) = CBCR_ENABLE;
	*reg(GPUCC + GPUCC_CX_GDSCR) = *reg(GPUCC + GPUCC_GX_GDSCR) = GDSC_POWER_ON;

	CHECK(hakios_gpu_map_owned(GPU_ADDRESSES_START, 0x80000000, false), "client buffer");
	hakios_gpu_mapped();
	uint64_t root = core_space.tables[0].phys;
	vm_offset_t cb = SMMU + smmu_context(&core_space);
	*reg(SMMU + SMMU_SMR(CORE_MATCH)) = 0x84010000;
	*reg(SMMU + smmu_page + SMMU_CBAR(0)) = SMMU_CBAR_STAGE_1;
	*reg(SMMU + smmu_page + SMMU_CBA2R(0)) = SMMU_CBA2R_64_BIT;
	*reg(cb + SMMU_CB_TTBR0) = (uint32_t)root;
	*reg(cb + SMMU_CB_TTBR0 + 4) = (uint32_t)(root >> 32);
	*reg(cb + SMMU_CB_TCR2) = 0x38071;
	*reg(cb + SMMU_CB_FSR) = 0x400;
	observe_read = llc_rest_read;
}

static void
gpu_rest_llc_cycle(void)
{
	llc_rest_setup(true);
	unsigned before = write_count;
	uint64_t pte = core_space.last_table[0];
	vm_offset_t route = gbif.base + GBIF_SCACHE_CNTL1;
	CHECK(rest_llc_ready() && !rest_llc_resume(), "live CP: preflight only");
	core_runs = false;
	CHECK(rest_llc_resume() && write_count == before, "retained route needs no write");
	*reg(route) = kll.route;
	core_runs = true;
	CHECK(!rest_llc_ready() && !rest_llc_resume() && write_count == before, "no fix under a live CP");
	core_runs = false;
	CHECK(rest_llc_resume() && write_count == before + 1 &&
	    written(route, 0xa0c6318c, before) == (int)before && rest_llc_resume() && write_count == before + 1,
	    "only the lost route, once, high bits retained");
	core_runs = true;
	CHECK(rest_llc_ready() && kll.online && kll_mapping && kll.pages == 1 && (pte & KLL_INDEX) &&
	    pte == core_space.last_table[0] && !hakios_gpu_map(GPU_ADDRESSES_START + 4096, 0x80000000, false),
	    "same private PTE still excludes aliases");
}

static void
gpu_rest_llc_off(void)
{
	llc_rest_setup(false);
	unsigned before = write_count;
	CHECK(rest_llc_ready() && !rest_llc_can_release(), "clean CB0 without a lease");
	core_runs = false;
	CHECK(rest_llc_resume() && !(core_space.last_table[0] & KLL_INDEX), "plain mapping survives");
	kll_mair = true;
	CHECK(!rest_llc_resume(), "no partial setup");
	kll_mair = false;
	kll_mapping = true;
	CHECK(!rest_llc_resume(), "stale mapping flag");
	kll_mapping = false;
	*reg(gbif.base + GBIF_SCACHE_CNTL1) = KLL_IDS;
	CHECK(!rest_llc_resume() && !llc_rest_bank_reads && write_count == before, "unowned route left alone");
}

static void
gpu_rest_llc_bad(void)
{
	llc_rest_setup(true);
	unsigned before = write_count;
	core_runs = false;
	CHECK(!rest_llc_ready(), "preflight is before CP shutdown");
	vm_offset_t route = gbif.base + GBIF_SCACHE_CNTL1;
	*reg(route) = kll.route;
	*reg(GPUCC + GPUCC_GX_GDSCR) = 0;
	CHECK(!rest_llc_resume(), "GX off");
	*reg(GPUCC + GPUCC_GX_GDSCR) = GDSC_POWER_ON;
	*reg(GMU + GMU_SPTPRAC_PWR_CLK_STATUS) = 0x80;
	CHECK(!rest_llc_resume(), "GX clock off");
	*reg(GMU + GMU_SPTPRAC_PWR_CLK_STATUS) = 0;
	*reg(GPUCC + GPUCC_SMMU_VOTE_CBCR) = CBCR_OFF;
	CHECK(!rest_llc_resume() && !llc_rest_cx_reads && !llc_rest_bank_reads, "no context or lease reads while off");
	*reg(GPUCC + GPUCC_SMMU_VOTE_CBCR) = CBCR_ENABLE;
	vm_offset_t cb = SMMU + smmu_context(&core_space);
	const struct { vm_offset_t addr; uint32_t mask; } faults[] = {
		{ SMMU + SMMU_SMR(CORE_MATCH), 1u << 16 }, { SMMU + SMMU_S2CR(CORE_MATCH), 1 },
		{ cb + SMMU_CB_MAIR0, 1 }, { cb + SMMU_CB_MAIR1, 1 }, { cb + SMMU_CB_TCR, 1 },
		{ cb + SMMU_CB_TTBR0, 4096 }, { cb + SMMU_CB_TTBR0 + 4, 1 }, { cb + SMMU_CB_TLBSTATUS, 1 },
		{ cb + SMMU_CB_SCTLR, 1 }, { cb + SMMU_CB_FSR, 2 },
		{ KLL_BANK(0) + KLL_STATE(11), 3 }, { KLL_BANK(1) + KLL_STATE(12), 3 },
		{ KLL_BANK(2) + KLL_A1(12), 1 }, { KLL_BANK(3) + KLL_DIS, 1u << 11 },
		{ KLL_BANK(1) + KLL_PCB, 1u << 11 }, { KLL_BANK(0) + KLL_WRSC, 1u << 12 },
		{ gbif.base + GBIF_SCACHE_CNTL0, 1 }, { route, 1 }, { route, 1u << 31 },
	};
	for (unsigned i = 0; i < sizeof(faults) / sizeof(*faults); i++) {
		*reg(faults[i].addr) ^= faults[i].mask;
		CHECK(!rest_llc_resume() && before == write_count, "fault %u refused before route write", i);
		*reg(faults[i].addr) ^= faults[i].mask;
	}
	kll_tlb_failed = true;
	CHECK(!rest_llc_resume(), "quarantine");
	kll_tlb_failed = false;
	cache_fault = K_ROUTE;
	CHECK(!rest_llc_resume() && write_count == before + 1 && *reg(route) == kll.route &&
	    kll_mapping && kll.online && kll.started == 2, "failed readback, no retry or deactivation");
}

static void
gpu_rest_llc_release(void)
{
	llc_rest_setup(true);
	unsigned before = write_count;
	CHECK(!rest_llc_can_release(), "active CP");
	core_runs = core_is_on = gmu_runs = gmu_talks = false;
	*reg(GMU + GMU_CM3_SYSRESET) = 1;
	CHECK(!rest_llc_can_release(), "GX still powered");
	*reg(GPUCC + GPUCC_GX_GDSCR) = 0;
	*reg(GMU + GMU_CM3_SYSRESET) = 0;
	CHECK(!rest_llc_can_release(), "reset missing");
	*reg(GMU + GMU_CM3_SYSRESET) = 1;
	*reg(GPUCC + GPUCC_CX_GDSCR) = 0;
	CHECK(!rest_llc_can_release() && !llc_rest_cx_reads && !llc_rest_bank_reads, "CX missing");
	*reg(GPUCC + GPUCC_CX_GDSCR) = GDSC_POWER_ON;
	*reg(KLL_BANK(2) + KLL_STATE(11)) = 2;
	CHECK(!rest_llc_can_release(), "lost bank remains quarantined");
	*reg(KLL_BANK(2) + KLL_STATE(11)) = 1;
	CHECK(rest_llc_can_release() && write_count == before, "read-only release check");
	CHECK(core_bus_halt(false), "original CX drain and release with GX off");
	llc_firmware_restored();
	CHECK(written(gbif.base + GBIF_HALT, 2, before) < written(gbif.base + GBIF_SCACHE_CNTL1, kll.route, before) &&
	    !writes_to(gpu.phys, gbif.base) && !writes_to(SMMU, SMMU + smmu.size), "release after halt, no GX/CB writes");
}
