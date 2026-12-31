/*
 * Included by adreno.c. Only the A650 on alioth. A stop is a transaction
 * under gGPULock (or before HakiosGPUStart). The timer takes that lock too.
 * No timer writes a client's ring and no exit or panic wakes GX.
 */
#ifndef HAKIOS_ALIOTH_GPU_REST_H
#define HAKIOS_ALIOTH_GPU_REST_H

static void
gx_rest_report(uint64_t now, const char *where)
{
	uint64_t total = gx_rest.asleep;
	if (gx_rest.phase == GX_SLEEP && now >= gx_rest.since) total += now - gx_rest.since;
	hakios_say("gpu-rest: %s ms=%llu sleeps=%u wakes=%u asleep_ms=%llu longest_us=%llu sleeping=%u fence=%u\n",
	    where, (unsigned long long)(now / 1000), gx_rest.sleeps, gx_rest.wakes,
	    (unsigned long long)(total / 1000), (unsigned long long)gx_rest.longest,
	    (unsigned)(gx_rest.phase == GX_SLEEP), gpu_fence);
	gx_rest.report = now;
}

static void
gx_measure_gate(bool block)
{
	lck_mtx_lock(&measure_lock);
	gx_rest_no_measure = block;
	lck_mtx_unlock(&measure_lock);
}

static bool
gx_rest_fail(const char *where)
{
	/* No second slumber or re-use of a partially consumed HFI queue.
	 * If the GMU did not answer, leave its power state alone. A late
	 * answer could still remove GX. Only a final teardown may reset it. */
	gmu_talks = false;
	if (core_runs) core_stuck = true;
	gx_rest.phase = GX_FAILED;
	gx_rest.mode = 0;
	dvfs_blocked = true;
	__atomic_store_n(&alioth_guard_enabled, false, __ATOMIC_RELEASE);
	__atomic_store_n(&gpu_opp_state, OPP_CLOSED, __ATOMIC_RELEASE);
	if (rest_enabled()) rest_change_at(0, mach_absolute_time());
	int on = rest_cx_live() ? !!(rd(gpucc.base + GPUCC_GX_GDSCR) & GDSC_POWER_ON) : -1;
	hakios_say("gpu-rest: FAILED %s gx_on=%d gmucpu=%u fence=%u blocked=1, stop run\n",
	    where, on,
	    (unsigned)gmu_runs, gpu_fence);
	return false;
}

/* Before giving up OOB the same running command processor can be
 * retained on a refusal. Do not retry a refused operation on every tick. */
static bool
gx_rest_cancel(const char *where)
{
	if (rest_policy_prepared) rest_policy_cancel();
	if (dvfs_blocked) return gx_rest_fail(where);
	gx_measure_gate(false);
	gx_rest.phase = GX_UP;
	gx_rest.mode = 0;
	hakios_say("gpu-rest: refused %s, left on, no retry\n", where);
	return false;
}

static bool
gx_queues_idle(void)
{
	struct hfi_cursor a[HFI_QUEUES], b[HFI_QUEUES];
	if (!hfi || !hfi_watch_heads(a)) return false;
	hakios_barrier();
	return hfi_watch_heads(b) && hfi_watch_compare(a, b) == HFI_WATCH_READY;
}

/* CP_RB_RPTR alone does not mean the render backend has finished.
 * The ordered fence, the pointer and the idle check of ring_run must agree. */
static bool
gx_quiet(void)
{
	return !dvfs_blocked && !core_stuck && !gpu_gx_lost && core_runs && zap_is_loaded &&
	    gmu_space_is_on && core_space_is_on && core_ring.memory && core_scratch.memory &&
	    !__atomic_load_n(&dvfs_quiesced, __ATOMIC_ACQUIRE) &&
	    gpu_recovery_health_ok() &&
	    gpu_completed_fence() == gpu_fence && ring_at == ring_sent && rest_llc_ready() &&
	    gx_queues_idle() && rd(rscc.base + RSCC_SEQ_MEM_0_DRV0) == 0xeaaae5a0 &&
	    !(rd(rscc.base + RSCC_RSC_STATUS0_DRV0) & RSCC_ASLEEP) && !rd(rscc.base + RSCC_SEQ_BUSY_DRV0) &&
	    !rd(gbif.base + GBIF_HALT) && !space_faulted(&gmu_space) &&
	    rd(gpu.base + CP_RB_RPTR) == ring_at && !(rd(gpu.base + RBBM_STATUS) & ~1u) && !rd(gpu.base + CP_HW_FAULT);
}

static void
gx_note(const char *s)
{
	if (gx_rest.mode == 1 || gx_rest.wakes == 0) hakios_say("gpu-rest: %s\n", s);
}

/* Same 100 ms bound and last sample as wait_for(). Preserve that exact
 * sample for diagnostics, including on the timeout path. */
static uint32_t
gx_rscc_wait(uint32_t regno, uint32_t mask, uint32_t expected)
{
	for (unsigned i = 0;; i++) {
		uint32_t v = rd(rscc.base + regno);
		if ((v & mask) == expected || i == 1000) return v;
		sleep_us(100);
	}
}

/* Neither the CX gates nor CB0 are optional when no LLC slices are
 * leased: the plain translation must survive with MAIR1 still zero. */
static bool
gx_retained(void)
{
	if (kll.poisoned || kll_tlb_failed || !rest_cx_check(true)) {
		hakios_say("gpu-rest: CX poisoned=%u tlb_failed=%u\n", (unsigned)kll.poisoned, (unsigned)kll_tlb_failed);
		return gx_rest_fail("CX clocks");
	}
	uint32_t gx = rd(gpucc.base + GPUCC_GX_GDSCR);
	if ((gx & GDSC_POWER_ON) || gx_rest.mode == 1 || !gx_rest.wakes)
		hakios_say("gpu-rest: CX clocks ok gx_gdscr=%#x\n", gx);
	if (gx & GDSC_POWER_ON) return gx_rest_fail("GX power");
	if (!rest_context_check(true)) return gx_rest_fail("CB0");
	if (gx_rest.mode == 1 || !gx_rest.wakes)
		hakios_say("gpu-rest: CB0 ok llc=%u mair1=%#x\n", (unsigned)kll.online, kll_mair ? KLL_NWA : 0u);
	return true;
}

static bool
gx_rscc_sleep(void)
{
	/* alioth 16.5 and Linux (a6xx_rpmh_stop) release REQ as soon as
	 * STATUS0[16] is seen, also on timeout. The sequencer is NOT waited
	 * for: asleep, it stands in its program until the wake request and
	 * says busy all the while (1 after 128 ms on the phone, rec163,
	 * 12-31). The wake waits for it (rest_gmu_restart's step, as
	 * a6xx_rpmh_start). Sleep must remain asserted once REQ is down.
	 * Never log while holding the request up. */
	uint64_t begin = now_us();
	wr(gmu.base + GMU_RSCC_CONTROL_REQ, 1);
	uint32_t status = gx_rscc_wait(RSCC_RSC_STATUS0_DRV0, RSCC_ASLEEP, RSCC_ASLEEP);
	uint32_t seq = rd(rscc.base + RSCC_SEQ_BUSY_DRV0);
	wr(gmu.base + GMU_RSCC_CONTROL_REQ, 0);
	rsc_awake = false;
	uint64_t release = now_us();
	uint32_t end = rd(rscc.base + RSCC_SEQ_BUSY_DRV0);
	uint32_t held = rd(rscc.base + RSCC_RSC_STATUS0_DRV0);
	const char *reason = !(status & RSCC_ASLEEP) ? "RSCC asleep" : !(held & RSCC_ASLEEP) ? "RSCC lost sleep" : NULL;
	if (reason || gx_rest.mode == 1 || !gx_rest.wakes)
		hakios_say("gpu-rest: RSCC status_req=%#x seq_req=%#x seq_end=%#x status_end=%#x req_us=%llu drain_us=%llu\n",
		    status, seq, end, held, (unsigned long long)(release - begin), (unsigned long long)(now_us() - release));
	return reason ? gx_rest_fail(reason) : gx_retained();
}

static bool
gx_sleep(void)
{
	if (gx_rest.phase != GX_UP || !gx_rest.mode) return false;
	if (gpu_smmu_watching) cb_watch_idle("gx-rest", gpu_completed_fence(), true);
	if (!rest_cx_live() || !rest_llc_awake() || !rest_llc_context()) return gx_rest_fail("CX or GX lost");
	if (!gx_quiet() || !rest_gmu_ready()) return gx_rest_cancel("preflight");
	if (gx_rest.mode == 2 && !rest_policy_prepare()) return gx_rest_cancel("floor");
	gx_measure_gate(true);
	gx_rest.phase = GX_DRAIN;
	gx_note("idle, 305 MHz, HFI empty, CX and CB0 verified");

	/* GBIF only. core_bus_halt(false) also releases the LLC lease and
	 * is therefore reserved for final shutdown. Release the halt before
	 * asking the GMU to read a message through the very same bus. */
	wr(gbif.base + GBIF_HALT, 1);
	bool ok = wait_for(&gbif, GBIF_HALT_ACK, 1, 1, 100);
	if (ok) {
		wr(gbif.base + GBIF_HALT, 2);
		ok = wait_for(&gbif, GBIF_HALT_ACK, 3, 3, 100);
	}
	wr(gbif.base + GBIF_HALT, 0);
	if (rd(gbif.base + GBIF_HALT)) return gx_rest_fail("GBIF release");
	if (!ok) return gx_quiet() ? gx_rest_cancel("GBIF halt") : gx_rest_fail("GBIF fault");
	if (!gx_quiet()) return gx_rest_fail("changed before slumber");
	gx_note("GBIF drained and released, sending slumber");
	/* Publish both flags before the very first write that can drop GX.
	 * A panic from here on must never try to halt RBBM. */
	gx_rest.phase = GX_DOWN;
	if (gx_rest.mode == 2 && rest_enabled()) rest_state_at(REST_GX_SWITCH, mach_absolute_time());
	core_runs = core_is_on = false;
	hakios_barrier();
	wr(gmu.base + GMU_HOST2GMU_INTR_SET, 1u << 31);
	ok = rest_prepare_slumber();
	gmu_talks = false;
	if (!ok) return gx_rest_fail("slumber ACK");
	if (!wait_for(&gmu, GMU_AO_GPU_CX_BUSY_STATUS, 1u << 23, 0, 100) ||
	    !wait_for(&gpucc, GPUCC_GX_GDSCR, GDSC_POWER_ON, 0, 100) ||
	    (rd(gmu.base + GMU_SPTPRAC_PWR_CLK_STATUS) & 0xc0) != 0xc0)
		return gx_rest_fail("slumber power");
	gx_note("slumber ACK, GX off, holding CM3");
	wr(gmu.base + GMU_CM3_SYSRESET, 1);
	if (rd(gmu.base + GMU_CM3_SYSRESET) != 1) return gx_rest_fail("CM3 reset");
	gmu_runs = false;
	if (!gx_rscc_sleep()) return false;
	gx_rest.since = now_us();
	gx_rest.phase = GX_SLEEP;
	gx_rest.sleeps++;
	if (gx_rest.mode == 2 && rest_enabled()) rest_state_at(REST_GX_ASLEEP, mach_absolute_time());
	gx_note("RSCC asleep, GX off, CX SMMU zap retained");
	return true;
}

static bool
gx_wake(void)
{
	if (gx_rest.phase != GX_SLEEP || !gx_rest.mode || __atomic_load_n(&dvfs_quiesced, __ATOMIC_ACQUIRE))
		return false;
	uint64_t began = now_us();
	gx_rest.phase = GX_WAKING;
	if (gx_rest.mode == 2 && rest_enabled()) rest_state_at(REST_GX_SWITCH, mach_absolute_time());
	gx_rest.asleep += began - gx_rest.since;
	gx_note("waking GMU and restoring HFI queues");
	if (!gx_retained()) return false;
	if (!rest_gmu_restart()) return gx_rest_fail("GMU restart");
	if (!rest_llc_resume()) return gx_rest_fail("LLC route or CB0");
	gx_note("GMU restarted at 305 MHz, LLC checked, starting SQE");
	/* The old sentinel must not pass a second self-test. The first
	 * cache line is private to the test. Never zero a client's fence or
	 * GPU_TIMES ring, even if no client is currently waiting for it. */
	*(volatile uint32_t *)core_scratch.memory = 0;
	to_memory(core_scratch.memory, 64);
	ring_at = ring_sent = 0;
	step = 20;
	if (!step_core_start()) return gx_rest_fail("SQE restart");
	step = 21;
	if (!step_core_commands() || gpu_completed_fence() != gpu_fence || !gx_quiet())
		return gx_rest_fail("ring self-test");
	if (gx_rest.mode == 2 && !rest_policy_resume()) return gx_rest_fail("resume guard");
	gx_measure_gate(false);
	gx_rest.phase = GX_UP;
	uint64_t elapsed = now_us() - began;
	if (elapsed > gx_rest.longest) gx_rest.longest = elapsed;
	++gx_rest.wakes;
	if (gx_rest.wakes <= 2)
		hakios_say("gpu-rest: awake ring=ok hz=%u llc=%u fence=%u wake_us=%llu\n", rest_gmu_hz,
		    (unsigned)kll.online, gpu_fence, (unsigned long long)elapsed);
	return true;
}

static bool
gx_before_submit(void)
{
	if (!gx_rest.mode) return gx_rest.phase == GX_UP;
	if (__atomic_load_n(&dvfs_quiesced, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&gpu_opp_state, __ATOMIC_ACQUIRE) == OPP_CLOSED) return false;
	gx_rest.idle = 0;
	if (gx_rest.phase == GX_SLEEP) return gx_wake();
	return gx_rest.phase == GX_UP;
}

static void
gx_idle_tick(uint64_t now)
{
	/* Start timing at observed completion, never at issue. A submission
	 * between two ticks resets this marker even when it finishes early. */
	if (gx_rest.mode != 2 || gx_rest.phase != GX_UP) return;
	if (!gpu_fence || gpu_completed_fence() != gpu_fence || now < gx_rest.idle) {
		gx_rest.idle = 0;
		return;
	}
	if (!gx_rest.idle) gx_rest.idle = now;
	if (now - gx_rest.idle >= (uint64_t)gx_rest.seconds * 1000000) (void)gx_sleep();
}

#endif
