/* A CX-retained GMU cycle, after the ordinary five startup messages.
 * Only the existing host register model and synthetic firmware are used. */
enum rest_hfi_failure {
	REST_HFI_GOOD, REST_HFI_NO_ACK, REST_HFI_BUSY, REST_HFI_ASLEEP,
	REST_HFI_BAD_FW, REST_HFI_NO_Q, REST_HFI_NO_GX, REST_HFI_BAD_HZ,
	REST_HFI_NO_REPLY, REST_HFI_BAD_ECHO, REST_HFI_DUPLICATE, REST_HFI_REFUSE,
};
static enum rest_hfi_failure rest_hfi_fault;
static unsigned rest_hfi_at;

static void
rest_hfi_write(vm_offset_t address, uint32_t value)
{
	if (address == GMU + GMU_HOST2GMU_INTR_SET && value == 1 &&
	    rest_hfi_at == hfi_number && rest_hfi_fault == REST_HFI_NO_REPLY) {
		return;
	}
	boot_hfi_write(address, value);
	if (address == GMU + GMU_RSCC_CONTROL_REQ) {
		*reg(GMU + GMU_RSCC_CONTROL_ACK) = rest_hfi_fault == REST_HFI_NO_ACK ? 0 : value;
		/* (as on the phone: busy as long as the channel sleeps) */
		if (value == 1) *reg(rscc.base + RSCC_RSC_STATUS0_DRV0) |= RSCC_ASLEEP;
		if (value == 1) *reg(rscc.base + RSCC_SEQ_BUSY_DRV0) = 1;
		if (value == 2) *reg(rscc.base + RSCC_SEQ_BUSY_DRV0) = 0;
		if (value == 2 && rest_hfi_fault != REST_HFI_ASLEEP) *reg(rscc.base + RSCC_RSC_STATUS0_DRV0) &= ~RSCC_ASLEEP;
		if (value == 2 && rest_hfi_fault == REST_HFI_BUSY) *reg(rscc.base + RSCC_SEQ_BUSY_DRV0) = 1;
	}
	if (address == GMU + GMU_CM3_SYSRESET) {
		*reg(GMU + GMU_HFI_CTRL_STATUS) = 0;
		*reg(GMU + GMU_CM3_FW_INIT_RESULT) = value ? 0 :
		    GMU_STARTED | (rest_hfi_fault == REST_HFI_BAD_FW ? 0x200 : 0);
	}
	if (address == GMU + GMU_HFI_CTRL_INIT && rest_hfi_fault != REST_HFI_NO_Q) {
		*reg(GMU + GMU_HFI_CTRL_STATUS) = 1;
	}
	if (address == GMU + GMU_HOST2GMU_INTR_SET && value == GMU_CORE_REQUEST && rest_hfi_fault != REST_HFI_NO_GX) {
		*reg(GMU + GMU_SPTPRAC_PWR_CLK_STATUS) = 0;
		*reg(GPUCC + GPUCC_GX_GDSCR) = GDSC_POWER_ON;
	}
	if (address == GMU + GMU_HOST2GMU_INTR_SET && value == 1) {
		volatile uint32_t *data = (volatile uint32_t *)((vm_offset_t)hfi + HFI_QUEUE_AT(1));
		uint32_t at = hfi->queue[1].read;
		if (rest_hfi_at == hfi_number) {
			if (rest_hfi_fault == REST_HFI_BAD_ECHO) data[at + 1] ^= 1;
			if (rest_hfi_fault == REST_HFI_REFUSE) data[at + 2] = 1;
			if (rest_hfi_fault == REST_HFI_DUPLICATE) {
				uint32_t duplicate[] = { data[at], data[at + 1], data[at + 2] };
				answer(duplicate, 3);
			}
		}
		if ((data[at + 1] & 255) == HFI_PREPARE_SLUMBER && !data[at + 2]) {
			*reg(GMU + GMU_SPTPRAC_PWR_CLK_STATUS) = 0xc0;
			*reg(GPUCC + GPUCC_GX_GDSCR) = 0;
		}
	}
	if (address == GCC + GCC_MEASURE_CTL && (value & MEASURE_RUN)) {
		uint32_t ticks = value & 0xfffff;
		CHECK(ticks == 512 || ticks == 4096, "short wake windows only");
		*reg(GCC + GCC_MEASURE_STATUS) = MEASURE_DONE | (ticks == 512 ? 8187 : rest_hfi_fault == REST_HFI_BAD_HZ ? 85405 : 65121);
	}
}

static void
rest_hfi_fixture(void)
{
	static const struct { struct gmu_firmware_block block; uint32_t word; } firmware = {
		{ GMU_ITCM_ADDRESS, 4, 0, 0 }, 0xaabbccdd,
	};
	cmd_model = true;
	gpu_hfi_start_args("adreno_gov=0");
	gpu_opp_service(true);
	observe_write = rest_hfi_write;
	gmu_firmware = (const uint8_t *)&firmware;
	gmu_firmware_size = sizeof(firmware);
	gmu_hfi = (struct gpu_block){ GMU_HFI_ADDRESS, HFI_QUEUE_AT(HFI_QUEUES), (vm_offset_t)hfi };
	gpu.base = gpu.phys;
	rscc.base = rscc.phys;
	gbif.base = gbif.phys;
	smmu.base = smmu.phys;
	smmu_page = 4096;
	smmu_pages = 8;
	pdc.base = pdc.phys;
	*reg(GMU + GMU_CM3_FW_INIT_RESULT) = GMU_STARTED;
	*reg(GMU + GMU_HFI_CTRL_STATUS) = 1;
	*reg(GPUCC + GPUCC_GX_GDSCR) = GDSC_POWER_ON;
	*reg(GCC + GCC_GPU_CFG_AHB_CBCR) = CBCR_ENABLE;
	*reg(rscc.base + RSCC_SEQ_MEM_0_DRV0) = 0xeaaae5a0;
	*reg(rscc.base + RSCC_HIDDEN_TCS_CMD0_DATA + 4 * 4) = 0x80000021;
	rsc_awake = gmu_space_is_on = true;
}

/* The caller released the keep-on request and owns RSC sleep. */
static void
rest_hfi_down(void)
{
	core_is_on = core_runs = false;
	CHECK(rest_prepare_slumber() && hfi_number == 6, "slumber exactly once: %s", log_text);
	gmu_talks = false;
	wr(GMU + GMU_CM3_SYSRESET, 1);
	gmu_runs = false;
	wr(GMU + GMU_RSCC_CONTROL_REQ, 1);
	wr(GMU + GMU_RSCC_CONTROL_REQ, 0);
	rsc_awake = false;
}

static void
gpu_rest_hfi_ok(void)
{
	rest_hfi_fixture();
	volatile struct hfi_table *alias = hfi;
	struct gpu_opp_v1 evidence = gpu_opp;
	boot_args = "adreno_speed=4";  /* never reinterpret a boot override on wake */
	step = 21;
	newest_step = 20;
	for (unsigned i = 0; i < 2; ++i) {
		rest_hfi_down();
		/* Old slumber packets plus an apparent ACK for the new first
		 * message. CM3 is now in reset, so these are safe to discard. */
		uint32_t stale[] = { HFI_ANSWER << 16 | 3 << 8, 0x103b04, 0 };
		answer(stale, 3);
		hfi->queue[2].write = 4;
		hfi->queue[0].unused[3] = 1;
		*reg(GMU + GMU_GMU2HOST_INTR_INFO) = 1;
		unsigned mapped = tsens_maps;
		watch_tsens = true;
		bool ok = rest_gmu_restart();
		watch_tsens = false;
		CHECK(ok && hfi == alias && tsens_maps == mapped && !hfi->queue[0].unused[3],
		    "retained alias and fresh queues: %s", log_text);
		CHECK(rsc_awake && gmu_runs && gmu_talks && core_is_on && !core_runs, "only steps 14..17");
		CHECK(hfi_number == 5 && hfi->queue[1].read == 20 && hfi->queue[1].write == 20 &&
		    !hfi->queue[2].read && !hfi->queue[2].write && rest_gmu_hz >= 304500000 && rest_gmu_hz < 305500000,
		    "five fresh replies, independent floor %u Hz", rest_gmu_hz);
		CHECK(gpu_opp_state == OPP_READY && !memcmp(&gpu_opp, &evidence, sizeof(evidence)) &&
		    boot_ack_level == 1 && boot_core_hz == 305000080 && step == 21 && newest_step == 20 &&
		    !quiet && canary_whole(), "publication and diagnostics preserved");
		if (!ok) break;
	}
}

static void
gpu_rest_hfi_state(void)
{
	rest_hfi_fixture();
	unsigned before = write_count;
	CHECK(!rest_prepare_slumber() && !rest_gmu_restart(), "reject live GX");
	core_is_on = core_runs = false;
	hfi->queue[2].write = 4;
	CHECK(!rest_prepare_slumber(), "debug traffic pending");
	hfi->queue[2].write = 0;
	uint32_t prev = hfi_number;
	hfi_number = 0xfff;
	CHECK(!rest_prepare_slumber() && hfi_number == 0xfff && write_count == before, "no epoch wrap or new writes");
	hfi_number = prev;
	rest_hfi_down();
	before = write_count;
	*reg(GMU + GMU_CM3_SYSRESET) = 0;
	CHECK(!rest_gmu_restart(), "CM3 still running");
	*reg(GMU + GMU_CM3_SYSRESET) = 1;
	gmu_hfi.size--;
	CHECK(!rest_gmu_restart(), "short retained mapping");
	gmu_hfi.size++;
	gpu_opp_state = OPP_CLOSED;
	CHECK(!rest_gmu_restart(), "never reopen a closed record");
	gpu_opp_state = OPP_STAGED;
	*reg(GPUCC + GPUCC_AHB_CBCR) = CBCR_OFF;
	CHECK(!rest_gmu_restart(), "no AHB");
	*reg(GPUCC + GPUCC_AHB_CBCR) = CBCR_ENABLE;
	*reg(rscc.base + RSCC_SEQ_MEM_0_DRV0) = 0;
	CHECK(!rest_gmu_restart(), "never reprogram a missing RSC image");
	*reg(rscc.base + RSCC_SEQ_MEM_0_DRV0) = 0xeaaae5a0;
	*reg(GMU + GMU_RSCC_CONTROL_ACK) = 2;
	CHECK(!rest_gmu_restart() && write_count == before && hfi_number == 6, "stale RSC ACK, no writes");
	*reg(GMU + GMU_RSCC_CONTROL_ACK) = 0;
	CHECK(rest_gmu_restart() && gpu_opp_state == OPP_STAGED, "pre-publication cycle stays private");
}

static void
gpu_rest_hfi_rsc(void)
{
	rest_hfi_fixture();
	rest_hfi_down();
	for (enum rest_hfi_failure f = REST_HFI_NO_ACK; f <= REST_HFI_ASLEEP; ++f) {
		rest_hfi_fault = f;
		*reg(rscc.base + RSCC_RSC_STATUS0_DRV0) = RSCC_ASLEEP;
		*reg(rscc.base + RSCC_SEQ_BUSY_DRV0) = 0;
		unsigned before = write_count;
		CHECK(!rest_gmu_restart() && !rsc_awake && !gmu_runs && !rest_gmu_hz &&
		    written(GMU + GMU_RSCC_CONTROL_REQ, 2, before) >= 0 && !*reg(GMU + GMU_RSCC_CONTROL_REQ) &&
		    *reg(GMU + GMU_CM3_SYSRESET) == 1, "RSC failure %u clears request and holds CM3", f);
	}
}

static void
rest_hfi_again(void)
{
	/* A fresh, stopped model per negative case; real failures are terminal. */
	*reg(GMU + GMU_CM3_SYSRESET) = 1;
	*reg(GMU + GMU_SPTPRAC_PWR_CLK_STATUS) = 0xc0;
	*reg(GPUCC + GPUCC_GX_GDSCR) = 0;
	*reg(rscc.base + RSCC_RSC_STATUS0_DRV0) = RSCC_ASLEEP;
	gmu_runs = gmu_talks = core_is_on = rsc_awake = false;
}

static void
gpu_rest_hfi_echo(void)
{
	rest_hfi_fixture();
	core_is_on = core_runs = false;
	rest_hfi_fault = REST_HFI_BAD_ECHO;
	rest_hfi_at = 6;
	CHECK(!rest_prepare_slumber() && hfi_number == 6, "reject bad slumber echo");
	for (unsigned n = 1; n <= 5; ++n) {
		rest_hfi_again();
		rest_hfi_at = n;
		CHECK(!rest_gmu_restart() && hfi_number == n && !rest_gmu_hz, "stop on wrong echo %u", n);
	}
	for (enum rest_hfi_failure f = REST_HFI_NO_REPLY; f <= REST_HFI_REFUSE; ++f) {
		rest_hfi_again();
		rest_hfi_at = 4;
		rest_hfi_fault = f;
		uint64_t began = cmd_us;
		CHECK(!rest_gmu_restart() && !core_is_on && hfi_number == 4 && cmd_us - began <= 101000,
		    "bounded vote refusal %u", f);
	}
}

static void
gpu_rest_hfi_power(void)
{
	rest_hfi_fixture();
	rest_hfi_down();
	for (enum rest_hfi_failure f = REST_HFI_BAD_FW; f <= REST_HFI_BAD_HZ; ++f) {
		rest_hfi_again();
		rest_hfi_fault = f;
		CHECK(!rest_gmu_restart() && !rest_gmu_hz && hfi_number == (f == REST_HFI_NO_GX ? 4u : f == REST_HFI_BAD_HZ ? 5u : 0u),
		    "fail-stop on power fault %u, sequence %u", f, hfi_number);
	}
}
