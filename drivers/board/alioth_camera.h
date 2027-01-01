/*
 * K40, Titan 480 lite and one sensor at a time: cell 0, the Sony IMX582, or
 * with cam_lens another of the four for a trial. Included by camera.c only.
 * Adapted from the K40 16.5 port (hakios.camera.c, umi_camera.c,
 * umi_camera_dma.c). The SM7325 clock tree, PHY addresses, IFE IRQs
 * and SMMU context format do not describe this board.
 */
#ifndef HAKIOS_ALIOTH_CAMERA_H
#define HAKIOS_ALIOTH_CAMERA_H
#include "alioth_camera_power.h"
#include "alioth_camera_votes.h"
#include "alioth_camera_dma.h"
#include "alioth_camera_isp.h"
#include "alioth_camera_bars.h"

static struct alioth_cam_power kp;
static struct kona_progress kprog;
static bool kona_off_error;
static bool kona_prepare(void);
static bool kona_prepared;
static bool kona_take(unsigned sensor);

static bool
kona_send(const uint8_t *bytes, unsigned n)
{
	return !leaving && !broken && alioth_cam_cci(&kp, bytes, n, NULL, 0);
}

static bool
kona_addr(unsigned n, uint32_t *addr)
{
	return ring && frames == ring && frames_bytes == ring_bytes && kona_dma.active &&
	    kona_slot(FRAME_ADDRESSES, ring_bytes, ring_place_bytes, RING, n, ring_frame_bytes, addr);
}

/* A trial of one module: another lens than the main one, or any one's own
 * colour bars. More frames than cam=4 takes, and the last of them looked at. */
#define KONA_TRIAL_FRAMES 8
static struct {
	unsigned slot, again, gaps;     /* the last whole frame's place; frames seen twice, or begun with none seen done */
	unsigned shorts;                /* frames with fewer bytes than the picture's, or after one that had */
	uint64_t first, last;           /* when the first and the last were done */
} kona_seen;

static bool
kona_trial(void)
{
	return level == 4 && (kr.lens || kr.bars);
}

static bool
kona_up(unsigned step)
{
	const bool test = level == 3;
	const uint32_t w = test ? 1600 : darwin_mode ? darwin_mode->width : 0;
	const uint32_t h = test ? 1200 : darwin_mode ? darwin_mode->height : 0;
	const uint32_t stride = RAW10_STRIDE(w);
	uint32_t addr;
	if (broken || leaving) return false;
	switch (step) {
	case K_SENSOR:
		kp.part = kona_part;
		kp.limit = kr.limit;
		return test ? alioth_cam_domain_on(&kp) : alioth_cam_power_on(&kp, hakios_board(), true);
	case K_INIT: return kp.verified && sensor_table("init");
	case K_MODE: return sensor_table(darwin_res());
	case K_CLOCKS: return kona_nom_taken && kona_clocks_up();
	case K_DMA:
		if (ring || page_tables || !w || !h || stride > 0xffffffffu / h || !ring_alloc(stride * h)) return false;
		if (kona_dma_up()) return true;
		if (kona_live() && kona_dma.no_tables) kona_issue = KONA_NO_PAGES;
		return false;
	case K_CSID:
		return kona_csid_reset() && (test ? kona_csid_config(-1, 4, 0x3210, K_TPG_VC, w, h, false) :
		    kona_csid_config((int)kona_phy, kona_lanes, kona_lane_order(), 0, w, h, false));
	case K_IFE:
		return kona_addr(0, &addr) && kona_ife_config(addr, stride, 0);
	case K_PHY:
		return csiphy_up(kona_lanes, false, kona_lane_order(), darwin_mode->settle, (uint64_t)darwin_mode->pixel_clock * 10 / kona_lanes);
	case K_START:
		if (test) return kona_tpg_start();
		/* SMIA's test_pattern_mode, two bytes, 2 the eight bars, as 16.5 sets it: the
		 * modules' files have no more than its "off". Gone with the sensor's power. */
		if (kr.bars && !sensor_write(0x0600, 2, true)) {
			give_up("a sensor write nobody acknowledged");
			return false;
		}
		darwin_sensor_on = true; /* even a failed last byte can have started the sensor */
		return sensor_table("on") && exposure_write(darwin_now.lines, darwin_now.gain, darwin_now.frame_lines);
	default: return false;
	}
}

static bool
kona_down(unsigned step)
{
	switch (step) {
	case K_START:
		if (darwin_sensor_on) {
			const uint8_t off[4] = { 1, 0, 0, 0 };
			/* A normal table write refuses a broken session. Standby must
			 * still be attempted before the reset pin is driven low. */
			if (!alioth_cam_cci(&kp, off, 2u + kona_part->data_bytes, NULL, 0)) kona_off_error = true;
			if (kona_part->stop_us) sensor_delay(kona_part->stop_us);
			darwin_sensor_on = false;
		}
		return true;
	case K_PHY:
		csiphy_down();
		return true;
	case K_IFE:
	case K_CSID:
		return kona_paths_down();
	case K_DMA:
		if (!kona_dma_down()) return false;
		if (!leaving && (ring || page_tables)) ring_free();
		return true;
	case K_CLOCKS: return kona_clocks_down();
	case K_SENSOR: return !kp.active ? !kp.ahb_set || kp.restored : alioth_cam_power_off(&kp);
	default: return true; /* reset and power removal release the sensor table */
	}
}

static bool
kona_release(void)
{
	return kona_unwind(&kprog, &kr, kona_down) && !kona_off_error;
}

/* Nothing of a session's is left: its steps, its receiver, its supplies, its memory. */
static bool
kona_at_rest(void)
{
	return !kprog.last && !kprog.quarantine && !kona_dma.quarantine && !kona_dma.active && !kona_dma.taken &&
	    !ring && !page_tables && !kp.active && !darwin_sensor_on;
}

/* RDI0 RUP and composite DONE share the low IRQ word on Titan 480.
 * As in the K40 16.5 driver, poll the latched status. No CPU interrupt
 * handler owns these lines. Never publish a range which may still be
 * the current or next DMA destination. */
static bool
kona_frames(void)
{
	const bool live = level == 5;
	const bool trial = kona_trial();
	const uint32_t payload = level == 3 ? 1600u * 1200 * 10 / 8 : kona_part == &alioth_cam_parts[0] ? 4000u * 3000 * 10 / 8 :
	    darwin_mode->width * 10 / 8 * darwin_mode->height;
	const unsigned want = trial ? KONA_TRIAL_FRAMES : 2;
	uint64_t last = darwin_ms(), polled = last, ae_ms = 0;
	int writing = 0, next = 0;
	bool started = false, complete = false, discard = false, gap = false;
	unsigned drops = 0;
	bool resync = false;
	if (live) {
		lck_mtx_lock(&darwin_lock);
		darwin_streaming = true;
		darwin_last_read = last;
		lck_mtx_unlock(&darwin_lock);
	}
	while (!broken && !leaving && (!live || darwin_open)) {
		wait_ms(1);
		if (leaving) return false;
		uint64_t now = darwin_ms();
		uint64_t poll_ms = now - polled;
		polled = now;
		uint32_t bus = rd(ife + K_BUS_IRQ_STATUS0);
		uint32_t rdi = rd(csid + K_CSID_RDI0_IRQ_STATUS);
		/* All 736 successful 16.5 K40 captures reported STATUS1=1,
		 * DONE0 and zero violations. Leave bit 0 alone as on 16.5.
		 * It neither proves completion nor permits retiring a slot. */
		uint32_t status1 = rd(ife + K_BUS_IRQ_STATUS1);
		uint32_t v0 = rd(ife + K_BUS_VIOLATION0), v1 = rd(ife + K_BUS_VIOLATION1);
		uint32_t fsr;
		bool fault = kona_dma_fault(&fsr);
		if (bus == ~0u || (rdi & K_RDI_IRQ_OVERFLOW) || (status1 & ~1u) || v0 || v1 || fault) {
			uint32_t offset = fault ? rd(smmu_context + SMMU_CB_FAR) & (KONA_DMA_GRANULE - 1) : 0;
			uint32_t syn = fault ? rd(smmu_context + SMMU_CB_FSYNR0) : 0;
			say("camera: alioth: DMA or path fault bus=%#x rdi=%#x status1=%#x violation0=%#x violation1=%#x "
			    "fsr=%#x far_off=%#x fsynr0=%#x\n", bus, rdi, status1, v0, v1, fsr, offset, syn);
			return false;
		}
		if (now - last > MAX((uint64_t)FRAME_TIMEOUT_MS,
		    2ull * darwin_longest_lines * darwin_line_ns / 1000000)) {
			say("camera: alioth: frame timeout bus=%#x rdi=%#x\n", bus, rdi);
			return false;
		}
		if (live && now - darwin_last_read > IDLE_MS) return true;
		bus &= K_BUS_RUP0 | K_BUS_DONE0;
		if (!bus) continue;
		wr(ife + K_BUS_IRQ_CLEAR0, bus);
		wr(ife + K_BUS_IRQ_GLOBAL_CLEAR, 1);
		bool done = (bus & K_BUS_DONE0) != 0, rup = (bus & K_BUS_RUP0) != 0;
		if (done) {
			uint32_t ping = rd(csid + K_CSID_RDI0_BYTES_PING);
			uint32_t pong = rd(csid + K_CSID_RDI0_BYTES_PONG);
			/* A second DONE before retirement cannot prove whose bytes
			 * completed. With frame_inc=0 the WM can only stay put or
			 * latch the queued address. Quarantine this one result up
			 * to RUP, without advancing time, exposure or sequence. */
			if (trial && started && complete && ping == payload && pong == payload) {
				++kona_seen.again;      /* (one frame, whose bit was up twice) */
				done = false;
			} else if (live && started && complete && ping == payload && pong == payload) {
				discard = true;
				resync = true;
				done = false;
				++drops;
				if (drops <= 4 || !(drops & 63)) {
					lck_mtx_lock(&darwin_lock);
					unsigned readers = 0;
					for (unsigned i = 0; i < RING; ++i)
						readers += place[i].state == PLACE_READING;
					lck_mtx_unlock(&darwin_lock);
					say("camera: alioth: drop duplicate DONE n=%u rup=%u elapsed=%llu ms "
					    "poll_ms=%llu ae_ms=%llu held=%u frame=%llu\n",
					    drops, (unsigned)rup, now - last, poll_ms, ae_ms, readers, darwin_frames_done);
				}
			} else if (trial && started && !complete && kona_seen.shorts < KONA_TRIAL_FRAMES &&
			    (ping != payload || (darwin_frames_done && pong != payload))) {
				/* A trial goes on past a few, for what comes after them: it fails all the same. */
				if (!kona_seen.shorts++)
					say("camera: %s trial: a short frame after %llu: bytes=%u/%u need=%u\n", kona_part->at.chip, darwin_frames_done,
					    ping, pong, payload);
				complete = true;
				done = false;
				last = now;
			} else if (!started || complete || ping != payload || (darwin_frames_done && pong != payload)) {
				say("camera: alioth: frame refused started=%u complete=%u rup=%u bytes=%u/%u need=%u\n",
				    (unsigned)started, (unsigned)complete, (unsigned)rup, ping, pong, payload);
				return false;
			}
		}
		if (done) {
			last = now;
			++darwin_frames_done;
			if (trial) {
				complete = true;
				kona_seen.slot = (unsigned)writing;
				absolutetime_to_nanoseconds(mach_absolute_time(), &kona_seen.last);
				if (darwin_frames_done == 1) kona_seen.first = kona_seen.last;
			}
			if (!live && darwin_frames_done >= want) return true;
		}
		if (trial) {
			/* As the live stream: an address is taken at a frame's start, and the next
			 * one goes out then. The frame just done is so never the one written. */
			if (rup) {
				uint32_t addr;
				if (started) {
					kona_seen.gaps += !complete;
					writing = next;
				}
				next = (writing + 1) % RING;
				started = true;
				complete = false;
				if (!kona_addr((unsigned)next, &addr)) return false;
				wr(ife + K_WM0_IMAGE_ADDR, addr);
				wr(ife + K_IFE_REG_UPDATE, 1);
			}
			continue;
		}
		if (!live) {
			if (rup) started = true;
			if (done) {
				uint32_t addr;
				if (!kona_addr(1, &addr)) return false;
				wr(ife + K_WM0_IMAGE_ADDR, addr);
				wr(ife + K_IFE_REG_UPDATE, 1);
			}
			continue;
		}
		lck_mtx_lock(&darwin_lock);
		bool ok = true;
		if (done) {
			if (darwin_next.from && darwin_frames_done >= darwin_next.from) {
				darwin_now = darwin_next;
				darwin_next.from = 0;
				darwin_longest_lines = darwin_now.frame_lines;
			}
			complete = true;
		}
		/* DONE alone is not a safe hand-off. Only the next RUP proves
		 * the address changed. The lock covers retirement and selection. */
		bool publish = false;
		if (rup) {
			uint32_t addr;
			if (started) {
				/* The two IRQ bits are latches, not counts. A repeated
				 * DONE and a register update can have coalesced across
				 * a frame. Allow one following RUP without a fresh DONE
				 * to retire (never lend) that destination as well. RUP
				 * still has to acknowledge an actual queued slot. */
				bool missing = gap && !complete;
				if ((!complete && !missing) || (unsigned)next >= RING || next == writing ||
				    place[next].state != PLACE_QUEUED || place[writing].state != PLACE_WRITING) {
					lck_mtx_unlock(&darwin_lock);
					say("camera: alioth: RUP refused complete=%u gap=%u writer=%d next=%d\n",
					    (unsigned)complete, (unsigned)gap, writing, next);
					return false;
				}
				if (discard || missing) {
					place[writing].state = PLACE_FREE;
				} else {
					publish = place_written(writing, next);
				}
				gap = discard;
				discard = complete = false;
			}
			started = true;
			place_started(&writing, &next);
			ok = place[writing].state == PLACE_WRITING && next >= 0 && kona_addr((unsigned)next, &addr);
			if (ok) {
				wr(ife + K_WM0_IMAGE_ADDR, addr);
				wr(ife + K_IFE_REG_UPDATE, 1);
			}
		}
		bool ask = done && darwin_ask.pending;
		uint32_t lines = darwin_ask.lines, gain = darwin_ask.gain, length = darwin_ask.frame_lines;
		if (ask) darwin_ask.pending = false;
		lck_mtx_unlock(&darwin_lock);
		if (!ok) {
			say("camera: alioth: cannot queue next writer=%d next=%d\n", writing, next);
			return false;
		}
		if (publish) {
			wakeup(&darwin_frames_done);
			if (resync && (drops <= 4 || !(drops & 63)))
				say("camera: alioth: DONE resynced drops=%u frame=%llu\n", drops, darwin_frames_done);
			resync = false;
		}
		ae_ms = 0;
		if (ask) {
			uint64_t before = darwin_ms();
			exposure_limits(&lines, &gain, &length);
			if (!exposure_write(lines, gain, length)) return false;
			ae_ms = darwin_ms() - before;
			darwin_next.lines = lines;
			darwin_next.gain = gain;
			darwin_next.frame_lines = length;
			darwin_next.from = darwin_frames_done + 2;
			darwin_longest_lines = MAX(length, darwin_longest_lines);
		}
	}
	return live && !broken;
}

/* What the receiver has counted, for a trial whose frames did not come. */
static void
kona_why_no_frames(void)
{
	say("camera: %s trial: no whole frames after %llu: rx irq=%#x packets=%u ecc=%#x crc=%u rdi=%#x measured=%#x bytes=%u/%u\n",
	    kona_part->at.chip, darwin_frames_done, rd(csid + K_CSID_CSI2_RX_IRQ_STATUS), rd(csid + K_CSID_CSI2_RX_PKTS),
	    rd(csid + K_CSID_CSI2_RX_ECC), rd(csid + K_CSID_CSI2_RX_CRC), rd(csid + K_CSID_RDI0_IRQ_STATUS), rd(csid + K_CSID_RDI0_FORMAT),
	    rd(csid + K_CSID_RDI0_BYTES_PING), rd(csid + K_CSID_RDI0_BYTES_PONG));
	show_csiphy("with no whole frames");
}

/* What a trial has shown: its frames whole, without an error on the wires, and
 * at what rate; and the last of them, read where the write master left it (it
 * has had another place's address since before that frame was done). */
static bool
kona_report(void)
{
	static struct alioth_cam_look look;
	const char *chip = kona_part->at.chip;
	const uint32_t w = darwin_mode->width, h = darwin_mode->height, stride = RAW10_STRIDE(w);
	const uint32_t packets = rd(csid + K_CSID_CSI2_RX_PKTS), ecc = rd(csid + K_CSID_CSI2_RX_ECC), crc = rd(csid + K_CSID_CSI2_RX_CRC);
	const uint64_t span = kona_seen.last - kona_seen.first;
	const uint32_t rate = span ? (uint32_t)((darwin_frames_done - 1) * 1000000000000ull / span) : 0;
	char line[160];
	size_t n = 0;

	if (kona_seen.slot >= RING || ring_frame_bytes != stride * h || (w & 3)) return false;
	say("camera: %s trial: frames=%llu/%u %ux%u rate=%u.%03u want=%u.%03u packets=%u ecc=%#x crc=%u short=%u again=%u gaps=%u\n", chip,
	    darwin_frames_done, KONA_TRIAL_FRAMES, w, h, rate / 1000, rate % 1000, darwin_mode->fps_milli / 1000, darwin_mode->fps_milli % 1000,
	    packets, ecc, crc, kona_seen.shorts, kona_seen.again, kona_seen.gaps);
	alioth_cam_look((const uint8_t *)(ring + kona_seen.slot * ring_place_bytes), w, h, stride, &look);
	say("camera: %s picture in place %u, %u lines read there, copied 0: low=%u high=%u sites=%u/%u/%u/%u\n", chip, kona_seen.slot,
	    2 * AC_BANDS, look.low, look.high, look.mean[0], look.mean[1], look.mean[2], look.mean[3]);
	if (kr.bars) {
		const unsigned red = look.order >= 0 ? (unsigned)look.order : kona_part->bayer, green = red == 0 || red == 3 ? 1 : 0;
		line[0] = 0;
		for (unsigned e = 0; e < 8 && n < sizeof(line); e++) {
			n += (size_t)snprintf(line + n, sizeof(line) - n, " %u/%u/%u", look.eighth[e][red],
			    (look.eighth[e][green] + look.eighth[e][3 - green]) / 2u, look.eighth[e][3 - red]);
		}
		say("camera: %s bars=%u order=%d want=%u mirrored=%u runs=%u strange=%u/1000 drift=%u, R/G/B by eighths:%s\n", chip,
		    (unsigned)look.bars, look.order, kona_part->bayer, (unsigned)look.mirrored, look.runs, look.strange, look.drift, line);
	}
	const bool ok = !ecc && !crc && !kona_seen.shorts && (!kr.bars || look.bars);
	say("camera: %s trial: id=%#06x whole=%u bars=%s ok=%u\n", chip, (unsigned)kp.id, (unsigned)!kona_seen.shorts,
	    !kr.bars ? "not-asked" : look.bars ? "1" : "0", (unsigned)ok);
	return ok;
}

/* After a failed capture, permit a new open, never a restart behind
 * an outstanding read. The worker owns this budget for the whole boot,
 * each module its own: one that does not answer must not spend the others'.
 * An unconfirmed shutdown, a failed revoke, or an outstanding write
 * cannot be made safe by clearing the error on the descriptor. */
static bool
kona_allow_reopen(bool restored)
{
	static unsigned reopens[3];
	unsigned *spent = &reopens[kona_loan.sensor % 3];
	if (!kona_live() || !restored || broken || leaving || !kona_at_rest() || kona_issue != KONA_START_OK) return false;
	if (*spent >= 3) {
		say("camera: alioth: clean restart limit reached (3)\n");
		return false;
	}
	kona_issue = KONA_INTERRUPTED;
	++*spent;
	say("camera: alioth: stream interrupted, restored, close and reopen (%u/3)\n", *spent);
	return true;
}

/* A module that failed for good, where a reader has a choice: it alone is
 * refused from here on, at the command that asks for it, and the others
 * are served as before. Its reader is told as at any end of a session.
 * Only when every step of its session is confirmed down. Its standby may
 * be the one thing that is not (a sensor that no longer answers cannot
 * acknowledge it either): its supplies are off, which ends its stream too.
 * A fault of the shared blocks is judged the same way, and is not tried
 * again with this module. Nothing is forgiven that left memory lent. */
static bool
kona_refuse(unsigned sensor)
{
	if (!kona_choice() || leaving || !kona_at_rest()) return false;
	lck_mtx_lock(&darwin_lock);
	const bool alone = !kona_loan.lost;
	if (alone) {
		kona_there &= ~(1u << sensor);
		broken = false;
		kona_issue = KONA_INTERRUPTED;
	}
	lck_mtx_unlock(&darwin_lock);
	if (alone)
		say("camera: %s is refused for the rest of this run, every step of it put back; the others are served (%#x)\n",
		    alioth_cam_parts[sensor].at.chip, kona_there);
	return alone;
}

static bool
kona_session(void)
{
	if (kprog.last || kprog.quarantine || ring || leaving || broken) return false;
	/* A daemon being launched is not a request to turn on the camera.
	 * Even the shared rail prerequisite waits for the first read. */
	if (!kona_prepared) {
		if (!kona_prepare()) {
			say("camera: alioth: prerequisites refused, nom_attempted=%u nom=%u\n",
			    (unsigned)kona_nom_attempted, (unsigned)kona_nom_taken);
			return false;
		}
		kona_prepared = true;
	}
	/* (the sensor the reader asked for before its first read: nothing of the last one's runs here) */
	if (kona_live() && !kona_take(kona_loan.sensor)) {
		say("camera: alioth: sensor %u cannot be taken\n", kona_loan.sensor);
		return kona_refuse(kona_loan.sensor);
	}
	lck_mtx_lock(&darwin_lock);
	darwin_frames_done = darwin_given = darwin_writes_late = 0;
	lck_mtx_unlock(&darwin_lock);
	darwin_longest_lines = 0;
	darwin_next.from = 0;
	kona_off_error = false;
	kona_seen.slot = kona_seen.again = kona_seen.gaps = kona_seen.shorts = 0;
	if (level >= 4) {
		lck_mtx_lock(&darwin_lock);
		for (unsigned i = 0; i < RING; ++i) {
			place[i].state = PLACE_FREE;
			place[i].sequence = 0;
		}
		place[0].state = PLACE_WRITING;
		darwin_now.lines = darwin_ask.lines;
		darwin_now.gain = darwin_ask.gain;
		darwin_now.frame_lines = darwin_ask.frame_lines;
		darwin_ask.pending = false;
		lck_mtx_unlock(&darwin_lock);
		exposure_limits(&darwin_now.lines, &darwin_now.gain, &darwin_now.frame_lines);
		darwin_longest_lines = darwin_now.frame_lines;
	}
	bool ok = kona_advance(&kprog, &kr, kona_up);
	unsigned at = kprog.last;
	if (ok && at == K_START) {
		ok = kona_frames();
		if (kona_trial() && !leaving) {
			if (!ok) kona_why_no_frames();
			else ok = kona_report();
		}
	}
	if (level == 5 && !leaving) {
		lck_mtx_lock(&darwin_lock);
		darwin_streaming = false;
		/* Discard stale READY slots, never revoke a live read pin here. */
		for (unsigned i = 0; i < RING; ++i)
			if (place[i].state == PLACE_READY) place[i].state = PLACE_FREE;
		lck_mtx_unlock(&darwin_lock);
		wakeup(&darwin_frames_done);
	}
	bool restored = kona_release();
	say("camera: alioth: cam=%u stage=%u power=%u frames=%llu lent=%llu ok=%u restored=%u quarantine=%u nom=%u\n",
	    level, at, kp.stage, darwin_frames_done, darwin_given, (unsigned)(ok && !broken),
	    (unsigned)restored, (unsigned)kprog.quarantine, (unsigned)kona_nom_taken);
	if (level == 5 && !ok && at == K_DMA && kona_can_retry(restored) && !kprog.quarantine &&
	    !kona_dma.quarantine && !ring && !page_tables) {
		say("camera: alioth: %s, restored, next read may retry\n",
		    kona_issue == KONA_OWNER_GONE ? "owner closed during start" : "out of pages");
		return true;
	}
	if (!ok && kona_allow_reopen(restored)) return true;
	return (ok && restored && !broken) || kona_refuse(kona_loan.sensor);
}

/* The module's own PHY, mapped once. They are 0x2000 apart. The board file says where PHY1 is. */
static bool
kona_phy_map(void)
{
	static vm_offset_t maps[5];
	const unsigned phy = kona_part->at.phy;

	if (phy >= sizeof(maps) / sizeof(maps[0])) return false;
	if (!maps[phy]) maps[phy] = ml_io_map(hakios_board()->alioth_camera.csiphy1 - 0x2000 + 0x2000ul * phy, 0x2000);
	csiphy = maps[phy];
	return csiphy != 0;
}

/* The module the next session works on. Only between sessions, when the one
 * before is down in every step: its supplies, its receiver, its memory. */
static bool
kona_take(unsigned sensor)
{
	if (sensor >= sensor_count || sensor > 2 || !(kona_there & 1u << sensor)) return false;
	if (kona_part == &alioth_cam_parts[sensor] && hw_index == sensor && ctab) return true;
	if (!kona_at_rest() || broken || leaving) return false;
	kona_part = &alioth_cam_parts[sensor];
	return kona_receiver(kona_part->at.phy, kona_part->at.lanes) && kona_phy_map() && darwin_select(sensor, ~0u);
}

static bool
kona_prepare(void)
{
	const struct hakios_board *b = hakios_board();
	if (leaving || !alioth_cam_plan(b) || b->clocks.gcc != 0x100000 ||
	    !b->alioth_camera.camcc || !b->alioth_camera.ife_lite0 || !b->alioth_camera.csiphy1) return false;
	if (!kona_receiver(kona_part->at.phy, kona_part->at.lanes)) return false;
	gcc = ml_io_map(GCC_PHYS, 0x30000);
	if (!gcc) return false;
	if (kr.limit == 1) return true;
	camcc = ml_io_map(b->alioth_camera.camcc, 0x10000);
	if (!camcc) return false;
	if (kr.limit == 2) return true;
	if (level != 3) {
		if (TLMM_PHYS != 0xf100000 || !(tlmm = ml_io_map(TLMM_PHYS, TLMM_SIZE))) return false;
		if (kr.limit == 3) return true;
		if (!hakios_spmi_map(&arb)) return false;
	}
	if (!RSC_PHYS || !CMD_DB_PHYS || !CMD_DB_SIZE || !(rsc = ml_io_map(RSC_PHYS, 0x10000))) return false;
	cmd_db = (const struct cmd_db_header *)ml_io_map_unmappable(CMD_DB_PHYS, CMD_DB_SIZE, VM_WIMG_WCOMB);
	if (!cmd_db) return false;
	if (level < 3) return true;
	ife = ml_io_map(b->alioth_camera.ife_lite0, 0x2200);
	if (!ife) return false;
	csid = ife + 0x200;
	if (level != 3 && !kona_phy_map()) return false;
	return kr.nom && kona_ife_votes();
}

static void
kona_describe(unsigned sensor, const struct alioth_cam_part *part)
{
	const struct alioth_cam_cell *cell = &part->at;
	struct sensor_hw *to = &sensors[sensor];

	*to = (struct sensor_hw){
		.tab = part->tab, .sda = cell->sda, .scl = cell->scl, .reset = cell->reset, .mclk_pin = cell->pin, .csiphy = cell->phy,
		.regs = REGS_SMIA, .bayer = part->bayer, .pattern_bayer = part->bayer, .exposure = true,
		.chip = cell->chip, .gain_unity = part->gain_unity, .gain_max = part->gain_max
	};
	snprintf(to->name, sizeof(to->name), "%s (%s)", part->name, cell->chip);
	snprintf(to->bus_name, sizeof(to->bus_name), "CCI %u master %u", cell->cci, cell->master);
}

/* A module beside the main one, held against all it has to be before the node is there to ask for it: its file against its row, and what
 * its pictures would say of themselves against what the capture service takes (camera_map.h). The service asks with the command that
 * chooses a sensor, and shows no camera the answer is not good for. Nothing is powered. */
static bool
kona_accept(unsigned i)
{
	const struct alioth_cam_part *part = &alioth_cam_parts[i];
	struct hakios_camera_frame f;
	uint64_t size = 0;
	const void *file = hakios_wifi_file(part->tab, &size);

	if (file == NULL || !alioth_cam_table_valid(part, file, size)) return false;
	kona_describe(i, part);
	kona_there |= 1u << i;
	sensor_count = i + 1;
	if (kona_take(i)) {
		frame_header(&f);
		if (hakios_camera_loan_shape(&f)) return true;
		say("camera: %s: %ux%u, %u lines of %u ns are not what the capture service takes\n", part->at.chip, f.width, f.height,
		    f.frame_lines_min, f.line_ns);
	}
	kona_there &= ~(1u << i);
	return false;
}

static void
kona_thread(__unused void *parameter, __unused wait_result_t result)
{
	kona_part = &alioth_cam_parts[kr.lens];
	kona_describe(0, kona_part);
	sensor_count = 1;
	kona_there = 1;
	for (unsigned i = 1; i <= 2 && level == 5; i++) {
		if (!(i == 1 ? kr.front : kr.wide) || kona_accept(i)) continue;
		say("camera: %s table missing or rejected: no %s camera in this run\n", alioth_cam_parts[i].at.chip, alioth_cam_parts[i].name);
	}
	kona_part = &alioth_cam_parts[kr.lens];         /* (the others were only looked at: kona_prepare() takes the receiver anew) */
	select_sensor(0);
	if (level == 5) camdev_make();
	if (level < 5) wait_ms(20000);
	/* (the main module's first stage needs no file; the others' have theirs held against their rows before any power) */
	if ((level == 2 || level == 4 || kr.lens) && !darwin_select(0, ~0u)) {
		give_up(kr.lens ? "the module's table or mode refused" : "IMX582 table or mode refused");
	} else if (level == 5) {
		serve_darwin();
	} else if (!kona_session()) {
		give_up("alioth diagnostic stopped");
	}
	thread_terminate(current_thread());
}
#endif
