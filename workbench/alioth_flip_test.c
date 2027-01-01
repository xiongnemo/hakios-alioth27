/* Host checks for the flip and scanout guards. No hardware registers are mapped. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../drivers/board/board.h"
#include "../drivers/iokit/MiniIOMobileFramebuffer.h"
#include "../drivers/iokit/MiniIOUbwc.h"
#include "../arch/arm64/kernel/boot_picture.h"

static const struct hakios_board k40 = {
	.name = "alioth",
	.soc = "sm8250",
	.features = HAKIOS_HAS_DISPLAY_SCAN | HAKIOS_HAS_ADSP | HAKIOS_HAS_SLPI | HAKIOS_HAS_WIFI_QCA6390,
	.ipc = { .smem = 0x80900000, .smem_size = 0x00200000 },
	.rpmh = { .cmd_db = 0x80860000, .cmd_db_size = 0x20000 },
	.adsp = { .memory = 0x8bb00000, .memory_size = 0x02500000 },
	.slpi = { .memory = 0x88c00000, .memory_size = 0x02f00000 },
	.wifi = { .radio_model = 2 },
	.gpu = { .zap_memory = 0x8681a000, .zap_memory_size = 0x2000 },
	.display = { .intf = 0x0ae6b800, .scanout_pipe = 0x0ae05000, .ctl0 = 0x0ae02000,
	             .scanout_flush_bit = 0, .flip_region = 0x2300000 },
	.backlight = { .type = HAKIOS_BACKLIGHT_DCS, .dsi = 0x0ae94000 },
};

/* fb_vsync_lock=1 cannot promote a 60 Hz display, even with a stale fast
 * sample. Swap policy 2 has the same verified-panel requirement. */
static void
test_lock_60hz(void)
{
	struct fb_phase p = {0};
	assert(!fb_phase_start(&p, 1, false, 16667));
	assert(!fb_phase_start(&p, 1, false, 8244));
	assert(!fb_phase_start(&p, 1, true, 16667));
	assert(!fb_phase_latch(&p, 10000, 41, 12));
	assert(!fb_phase_next(&p, 10000, 0));
	assert(!fb_wait_enabled(FB_WAIT_DEFAULT, true, false, true, 4, 1080, 2400));
}

/* Model a dark display with no new surface, then wake on a fresh scan.
 * The old hardware frame counter need not survive the gap. */
static void
test_lock_dark_and_wake(void)
{
	struct fb_phase p = {0};
	const uint64_t on = 100000, wake = on + 5000000;
	assert(fb_phase_start(&p, 1, true, 8244));
	assert(fb_phase_latch(&p, on, 777, 24));
	uint64_t last = fb_phase_next(&p, on, 0);
	assert(last == on + 350);
	assert(!fb_info_ready(true, true, true, true, 1));
	assert(!fb_info_ready(true, true, true, false, 0));
	assert(!fb_phase_latch(&p, wake - 100, 1, 2400) && p.anchor == on);
	assert(fb_info_ready(true, true, true, false, 1));
	assert(fb_phase_latch(&p, wake, 1, 36));
	assert(p.base == wake && p.first == 1 && p.frame == 1);
	assert(!fb_phase_latch(&p, wake + 20, 1, 45));
	last = fb_phase_next(&p, wake, last);
	assert(last == wake + 350 && fb_phase_next(&p, wake + 1, last) == last + 8244);
	assert(fb_phase_latch(&p, wake + 8244, 2, 45));
	assert(fb_phase_next(&p, wake + 8244, last) == last + 8244);
}

/* Slow producers on a fast panel and a failed fast-mode trial differ.
 * A restart after fallback must not leave a latch writer armed just
 * because the previous trial had a valid period. */
static void
test_lock_panel_rollback(void)
{
	struct fb_phase p = {0};
	assert(fb_phase_start(&p, 1, true, 8244));
	assert(fb_phase_latch(&p, 50000, 50, 16));
	assert(fb_phase_latch(&p, 66488, 52, 16));
	assert(!fb_phase_latch(&p, 83155, 53, 16));
	assert(p.period == 8244 && p.anchor == 66488);
	assert(!fb_phase_start(&p, 1, false, 8244));
	assert(!p.period && !p.anchor && !p.base && !p.first && !p.frame);
	assert(!fb_phase_latch(&p, 99822, 54, 16) && !fb_phase_next(&p, 99822, 0));
	assert(fb_phase_start(&p, 1, true, 8235));
	assert(fb_phase_latch(&p, 100000, 1, 32));
	assert(fb_phase_next(&p, 100000, 0) == 100350);
}

/* SwapWait may poll at 50 us intervals for a swap already handed to the
 * panel. This never fabricates completion or moves the phase deadline. */
static void
test_lock_swap_grace(void)
{
	struct fb_phase p = {0};
	const uint32_t ask = 0x80000001u;
	assert(fb_phase_start(&p, 1, true, 8244));
	assert(fb_phase_latch(&p, 10000, 40, 24));
	const uint64_t due = fb_phase_next(&p, 17944, 10350);
	assert(due == 18594);
	for (unsigned waited = 0; waited < 300; waited += 50) {
		assert(fb_swap_answer(10, 11, ask, waited / 50, waited) == FB_SWAP_BUSY);
		assert(fb_swap_lingers(11, ask, true, 11, waited, 500));
		assert(fb_phase_next(&p, 17944 + waited, 10350) == due);
	}
	assert(fb_phase_latch(&p, 18244, 41, 24));
	assert(fb_swap_answer(11, 11, ask, 6, 300) == FB_SWAP_DONE);
	assert(fb_swap_answer(11, 11, ask - 1, 6, 300) == FB_SWAP_BUSY);
	assert(fb_phase_next(&p, 18244, 10350) == due);
	assert(!fb_swap_lingers(12, ask, true, 11, 0, 500));
	assert(!fb_swap_lingers(12, ask, true, 12, 2000, 9000));
	assert(fb_swap_answer(11, 12, ask, 40, 2000) == FB_SWAP_BUSY);
	assert(fb_phase_next(&p, due + 2000, due) == due + 8244);
}

static void
test_phase(void)
{
	struct fb_phase p = {0};
	assert(!fb_phase_start(&p, 0, true, 8244));
	assert(!fb_phase_start(&p, 1, false, 8244));
	assert(!fb_phase_start(&p, 1, true, 16666));
	assert(fb_phase_start(&p, 1, true, 8244));
	assert(fb_phase_next(&p, 500, 0) == 8744);
	uint64_t last = 0, next = 0;
	for (unsigned i = 0; i < 512; ++i) {
		uint64_t ideal = 1000000ull + i * 8244;
		uint64_t at = ideal + (i % 2 ? 100 : -100);
		uint32_t frame = 0xffffff80u + i;
		if (i == 220) {
			assert(!fb_phase_latch(&p, at, frame, 2400));
			assert(next > at && next < at + 600);
		} else {
			assert(fb_phase_latch(&p, at, frame, 32));
			assert(!fb_phase_latch(&p, at + 1, frame, 32));
		}
		uint64_t when = fb_phase_next(&p, at, last);
		assert(when >= ideal + 200 && when <= ideal + 500 && when > at);
		if (last) assert(when - last >= 8000 && when - last <= 8500);
		assert(fb_phase_next(&p, at + 1, when) == when + p.period);
		next = fb_phase_next(&p, when + 40, when);
		assert(next > ideal + 8244 && next < ideal + 8244 + 600);
		last = when;
	}
	assert(last < 1000000ull + 511 * 8333);
	assert(p.period >= 8237 && p.period <= 8251);
	assert(fb_phase_next(&p, last + 10000000, last) > last + 10000000);
	assert(fb_phase_latch(&p, last + 11000000, 12, 38));
	assert(fb_phase_next(&p, last + 11000000, last) == last + 11000350);
	assert(!fb_phase_latch(&p, last + 11000050, 13, 10));
	assert(!fb_phase_latch(&p, last + 11008244, 13, 0));
	assert(fb_info_ready(true, true, true, false, 1));
	assert(!fb_info_ready(true, true, false, false, 1));
	assert(!fb_info_ready(true, true, true, true, 1));
	assert(!fb_info_ready(true, true, true, false, 2));
	assert(!fb_info_ready(false, true, true, false, 1));
	assert(!fb_info_ready(true, false, true, false, 1));
}

static void
test_route(void)
{
	struct fb_flush f;
	struct hakios_board board;

	assert(!fb_flush_for_board(NULL, 1, &f));
	assert(!fb_flush_for_board(&k40, 0, &f));      /* adding the DTS alone cannot turn on flips */
	assert(!fb_flush_for_board(&k40, 3, &f));
	assert(!fb_flush_for_board(&k40, ~0u, &f));
	for (unsigned mode = 1; mode <= 2; mode++) {
		assert(fb_flush_for_board(&k40, mode, &f));
		assert(f.alioth && f.pipe == 1 && f.trigger == 1 && f.intf == 0);
	}

#define REFUSE(field, value) do { board = k40; board.field = (value); assert(!fb_flush_for_board(&board, 1, &f)); } while (0)
	REFUSE(name, NULL);
	REFUSE(name, "other");           /* the old DPU 7 calculation shifted a 32-bit quantity by 55 */
	REFUSE(soc, "other");
	REFUSE(soc, NULL);
	REFUSE(features, 0);
	REFUSE(backlight.type, HAKIOS_BACKLIGHT_SOFT);
	REFUSE(backlight.video_mode, 1);
	REFUSE(backlight.dsi, 0);
	REFUSE(display.intf, 0x0ae35000);
	REFUSE(display.scanout_pipe, 0x0ae06000);
	REFUSE(display.ctl0, 0x0ae03000);
	REFUSE(display.scanout_flush_bit, 1);
	REFUSE(display.scanout_flush_bit, 32);
	REFUSE(display.flip_region, 0);
	REFUSE(display.flip_region, 0x2000000);
#undef REFUSE

	/* A video path still triggers its pipe and its interface. */
	board = k40;
	board.name = "video";
	board.backlight.video_mode = 1;
	board.display.intf = 0x0ae35000;
	board.display.scanout_flush_bit = 3;
	assert(fb_flush_for_board(&board, 0, &f));
	assert(!f.alioth && f.pipe == 8 && f.trigger == 0x80000008 && f.intf == 2);
	board.display.intf = 0x0ae54000;
	assert(!fb_flush_for_board(&board, 0, &f));
}

static void
test_boot(void)
{
	const uint32_t panel = (2400u << 16) | 1080u;

	assert(fb_alioth_boot(0x9c000000, 1080, 2400, 4320, 60));
	assert(!fb_alioth_boot(0x19c000000ULL, 1080, 2400, 4320, 60));
	assert(!fb_alioth_boot(0x9c000000, 1080, 2400, 4320, 120));
	assert(!fb_alioth_boot(0x9c000000, 1080, 2400, 4352, 60));
	assert(!fb_alioth_boot(0x9c000000, 828, 1792, 4320, 60));
	assert(fb_alioth_source(panel, 0, 4320, panel, 0, 1, 0));
	assert(!fb_alioth_source(panel + 1, 0, 4320, panel, 0, 1, 0));
	assert(!fb_alioth_source(panel, 1, 4320, panel, 0, 1, 0));
	assert(!fb_alioth_source(panel, 0, 4352, panel, 0, 1, 0));
	assert(!fb_alioth_source(panel, 0, 4320, panel - 1, 0, 1, 0));
	assert(!fb_alioth_source(panel, 0, 4320, panel, 1, 1, 0));
	assert(!fb_alioth_source(panel, 0, 4320, panel, 0, 0, 0));
	assert(!fb_alioth_source(panel, 0, 4320, panel, 0, 1, 1));
}

static void
test_dma(void)
{
	const uint32_t bgra = 0x42475241, bytes = 3328 * 1792;
	const uint64_t last = 0x100000000ULL - bytes;

	assert(fb_alioth_dma(0xc0000000, 0xa00000));
	assert(!fb_alioth_dma(0x9ca00000, 0xa00000));
	assert(!fb_alioth_dma(0xffffffffffffffc0ULL, 128));
	assert(!fb_alioth_dma(0xc0000000, 0));
	assert(!fb_alioth_dma(0xc0000000, ~0ULL));
	assert(!fb_alioth_dma(0xc0000001, bytes));
	assert(fb_alioth_frame(0, last, 828, 1792, 3328, bgra, 0, bytes));
	assert(!fb_alioth_frame(0, last + 64, 828, 1792, 3328, bgra, 0, bytes));
	assert(!fb_alioth_frame(0, last, 828, 1792, 3328, bgra, 0, bytes - 1));
	assert(!fb_alioth_frame(0, last, 828, 1792, 3328, bgra, 64, bytes + 64));
	assert(!fb_alioth_frame(0, last, 828, 1792, 3328, 0, 0, bytes));
	assert(!fb_alioth_frame(0, last, 828, 1792, 3312, bgra, 0, bytes));
	assert(!fb_alioth_frame(0, last, 829, 1792, 3328, bgra, 0, bytes));
	assert(!fb_alioth_frame(0, last, 828, 1791, 3328, bgra, 0, bytes));
}

static void
test_loader_pool(void)
{
#define PREFIX "debug=0x8 lowdma=0xe8000000 lowdma_mb=128 "
#define CLIENTS "wifi=0 sound=0 adsp=0"
#define ALL_ON "wifi=1 adsp=1 sound=4 slpi=1 slpi_step=8 sensors=1"
#define CHECK_POOL(b, s, base, length, direct) fb_alioth_pool_ok(&(b), s, base, length, (direct) ? FB_ALIOTH_SLOT_SIZE : 0, (b).gpu.zap_memory, (b).gpu.zap_memory_size)
#define ALLOWED(s) CHECK_POOL(k40, s, 0xf4000000, 10u << 20, true)
	assert(ALLOWED(PREFIX CLIENTS));
	assert(ALLOWED(PREFIX "abc=1 sound=0  adsp=0\twifi=0 wifi_verbose=1"));
	assert(!ALLOWED(NULL) && !ALLOWED("") && !ALLOWED(CLIENTS));
	assert(!ALLOWED("x " PREFIX CLIENTS));
	assert(!ALLOWED("debug=0x8 lowdma=0xe8000000 lowdma_mb=64 " CLIENTS));
	assert(!ALLOWED("debug=0x8 lowdma=0xe0000000 lowdma_mb=128 " CLIENTS));
	assert(!ALLOWED(PREFIX CLIENTS " lowdma_mb=128"));
	assert(!ALLOWED(PREFIX ALL_ON "\t lowdma=0xe8000000"));
	assert(ALLOWED(PREFIX));
	assert(ALLOWED(PREFIX ALL_ON));
	assert(ALLOWED(PREFIX "adsp=1 sound=4 slpi=1 sensors=1 wifi=0"));
	assert(CHECK_POOL(k40, PREFIX ALL_ON, 0xf4000000, FB_ALIOTH_COPY_SIZE, false));
	const uint64_t wrong[] = { 0xe8000000, 0xf0000000, 0xf2000000, 0xf6000000 };
	for (unsigned i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++) {
		assert(!CHECK_POOL(k40, PREFIX CLIENTS, wrong[i], FB_ALIOTH_COPY_SIZE, false));
	}
	assert(!CHECK_POOL(k40, PREFIX CLIENTS, 0xf4000000, FB_ALIOTH_COPY_SIZE + 1, true));

	struct hakios_board b;
#define REJECT(field, v) do { b = k40; b.field = (v); assert(!CHECK_POOL(b, PREFIX ALL_ON, 0xf4000000, FB_ALIOTH_COPY_SIZE, true)); } while (0)
	REJECT(name, "other");
	REJECT(soc, NULL);
	REJECT(ipc.smem, 0xeddfffff);
	REJECT(rpmh.cmd_db, 0xefffffff);
	REJECT(adsp.memory, 0xede00000);
	REJECT(slpi.memory_size, 0);
	REJECT(gpu.zap_memory, 0xede00000);
	REJECT(wifi.radio_model, 0);
	REJECT(wifi.dsp_memory, 0xede00000);
	REJECT(features, k40.features | HAKIOS_HAS_WIFI_WCN6750);
	REJECT(adsp.memory, 0xffffffff);
#undef REJECT
	b = k40;
	b.adsp.memory = FB_ALIOTH_POOL_BASE - b.adsp.memory_size;
	assert(CHECK_POOL(b, PREFIX ALL_ON, 0xf4000000, FB_ALIOTH_COPY_SIZE, true));
	b.adsp.memory++;
	assert(!CHECK_POOL(b, PREFIX CLIENTS, 0xf4000000, FB_ALIOTH_COPY_SIZE, true));
	b = k40;
	b.slpi.memory = FB_ALIOTH_POOL_BASE + FB_ALIOTH_COPY_SIZE;
	assert(CHECK_POOL(b, PREFIX ALL_ON, 0xf4000000, FB_ALIOTH_COPY_SIZE, false));
	assert(!CHECK_POOL(b, PREFIX ALL_ON, 0xf4000000, FB_ALIOTH_COPY_SIZE, true));
	assert(fb_alioth_separate(FB_ALIOTH_POOL_BASE, FB_ALIOTH_POOL_END, FB_ALIOTH_POOL_END, 0x1000));
	assert(!fb_alioth_separate(FB_ALIOTH_POOL_BASE, FB_ALIOTH_POOL_END, ~0ULL - 3, 8));
	assert(!fb_alioth_separate(FB_ALIOTH_POOL_BASE, FB_ALIOTH_POOL_END, 1, ~0ULL));
	assert(!fb_alioth_pool_ok(&k40, PREFIX ALL_ON, 0xf4000000, FB_ALIOTH_COPY_SIZE, FB_ALIOTH_SLOT_SIZE, 0xee800000, 0x2000));
	assert(FB_ALIOTH_POOL_BASE + FB_ALIOTH_COPY_SIZE + 4 * FB_ALIOTH_SLOT_SIZE == FB_ALIOTH_POOL_END);
	assert(!fb_alioth_pool_limit(FB_ALIOTH_SLOT_SIZE, 0) && !fb_alioth_pool_limit(0, ~0ULL));
	assert(fb_alioth_pool_limit(0, 10u << 20) == 0xee800000);
	assert(fb_alioth_pool_limit(FB_ALIOTH_SLOT_SIZE, 10u << 20) == 0xf0000000);
	for (unsigned slot = 0; slot < 4; slot++) {
		uint64_t at = 0xee800000ULL + slot * FB_ALIOTH_SLOT_SIZE;
		assert(at >= FB_ALIOTH_POOL_BASE + FB_ALIOTH_COPY_SIZE && (at & 16383) == 0);
		assert(at + FB_ALIOTH_SLOT_SIZE <= fb_alioth_pool_limit(FB_ALIOTH_SLOT_SIZE, FB_ALIOTH_COPY_SIZE));
		assert(fb_alioth_frame(0, at + 16384, 828, 1792, 3328, 0x42475241, 0, FB_ALIOTH_SLOT_SIZE - 16384));
	}
	/* Only a larger direct scanout may touch the 20 MiB before the old pool. */
#define LARGE(board, args) fb_alioth_pool_ok(&(board), args, 0xf4000000, FB_ALIOTH_COPY_SIZE, FB_ALIOTH_BIG_SLOT, \
	(board).gpu.zap_memory, (board).gpu.zap_memory_size)
	assert(LARGE(k40, PREFIX ALL_ON));
	assert(!LARGE(k40, PREFIX ALL_ON " lowdma_mb=128"));
	assert(!LARGE(k40, "debug=0x8 lowdma=0xe9000000 lowdma_mb=128 " ALL_ON));
	assert(!fb_alioth_pool_ok(&k40, PREFIX ALL_ON, 0xf4000000, FB_ALIOTH_COPY_SIZE, 1, k40.gpu.zap_memory, 8192));
	b = k40;
	b.adsp.memory = FB_ALIOTH_BIG_BASE - b.adsp.memory_size;
	assert(LARGE(b, PREFIX ALL_ON));
	b.adsp.memory++;
	assert(!LARGE(b, PREFIX ALL_ON));
	assert(CHECK_POOL(b, PREFIX ALL_ON, 0xf4000000, FB_ALIOTH_COPY_SIZE, true));
	b = k40;
	b.gpu.zap_memory = FB_ALIOTH_BIG_BASE;
	assert(!LARGE(b, PREFIX ALL_ON));
	b = k40;
	b.wifi.dsp_memory = FB_ALIOTH_BIG_BASE + 0x100000;
	b.wifi.dsp_memory_size = 0x1000;
	assert(!LARGE(b, PREFIX CLIENTS));
#undef LARGE
#undef CHECK_POOL
#undef ALL_ON
#undef ALLOWED
#undef CLIENTS
#undef PREFIX
}

static void
test_native(void)
{
	static const struct {
		uint32_t w, h, row, slot, x, y, x0, y0;
	} cases[] = {
		{ 828, 1792, 3328, 6, 0x188888, 0x17e4b1, 0x1c4444, 0x1bf259 },
		{ 1080, 2400, 4352, 11, 0x200000, 0x200000, 0, 0 },
		{ 1125, 2436, 4544, 11, 0x215555, 0x207ae1, 0xaaaa, 0x3d70 },
		{ 1125, 2436, 4608, 11, 0x215555, 0x207ae1, 0xaaaa, 0x3d70 },
	};
	assert(FB_ALIOTH_POOL_BASE == 0xede00000 && FB_ALIOTH_BIG_BASE == 0xeca00000);
	assert(FB_ALIOTH_BIG_BASE - 0xe8000000 == (74u << 20));
	assert(fb_alioth_pool_base(0) == 0xede00000 && !fb_alioth_pool_base(12u << 20));
	assert(!fb_alioth_pool_limit(~0u, FB_ALIOTH_COPY_SIZE));
	assert(FB_ALIOTH_PRELOAD == 0x02040204);
	assert(!fb_alioth_slot(1, 1125, 2400, 4544) && !fb_alioth_slot(1, 1080, 2400, 4320));
	assert(!fb_alioth_slot(1, 1080, 2400, 4608) && !fb_alioth_slot(1, 1125, 2436, 4500));
	for (unsigned k = 0; k < sizeof(cases) / sizeof(cases[0]); ++k) {
		const uint32_t w = cases[k].w, h = cases[k].h, row = cases[k].row;
		const uint32_t slot = cases[k].slot << 20, pixels = row * h;
		uint64_t base = fb_alioth_pool_base(slot) + FB_ALIOTH_COPY_SIZE, length = 4ULL * slot;
		assert(fb_alioth_slot(1, w, h, 0) == slot && fb_alioth_slot(1, w, h, row) == slot);
		assert(fb_alioth_slot(0, w, h, row) == (k ? 0u : FB_ALIOTH_SLOT_SIZE));
		assert(fb_alioth_slot(2, w, h, row) == (k ? 0u : FB_ALIOTH_SLOT_SIZE));
		assert(fb_alioth_pool_limit(slot, FB_ALIOTH_COPY_SIZE) == base + length);
		assert(base == (k ? 0xed400000 : 0xee800000));
		assert(fb_alioth_unscaled(w, h) == (k == 1));
		assert(fb_phase_step(w, 1080) == cases[k].x && fb_phase_step(h, 2400) == cases[k].y);
		assert(fb_alioth_initial(cases[k].x) == cases[k].x0 && fb_alioth_initial(cases[k].y) == cases[k].y0);
		for (unsigned page = 4096; page <= 16384; page *= 4) {
			uint32_t bytes = page + (((w * 4 + 255) / 256 * 256 * h + 65536 + page - 1) / page) * page;
			assert(fb_alioth_pieces(w, h, base, length, slot, bytes, page));
			if (w == 1080 && page == 16384) {
				/* The third direct surface uses an existing slot. */
				assert(bytes == 10288u * 1024);
				assert(FB_ALIOTH_COPY_SIZE + FB_ALIOTH_SLOTS * slot == (54u << 20));
			}
			assert(!fb_alioth_pieces(w, h, base, length - 1, slot, bytes, page));
			assert(!fb_alioth_pieces(w, h, base, length, slot, bytes - page, page));
			assert(!fb_alioth_pieces(w, h, base, length, slot, slot + page, page));
			assert(!fb_alioth_pieces(w, h, base, length, slot - page, bytes, page));
			assert(!fb_alioth_pieces(w, h, base + 64, length, slot, bytes, page));
			assert(!fb_alioth_pieces(w, h, base, length, slot, bytes, 0));
			for (unsigned i = 0; i < 4; ++i) {
				uint64_t pa = base + i * slot + page;
				assert(pa + pixels <= base + (i + 1) * slot);
				assert(fb_alioth_frame(1, pa, w, h, row, 0x42475241, 0, pixels));
				assert(!fb_alioth_frame(1, pa, w, h, row, 0x42475241, 0, pixels - 1));
				assert(!fb_alioth_frame(1, pa, w, h, 0, 0x42475241, 0, pixels));
				assert(!fb_alioth_frame(1, pa, w, h, row, 0x42475241, 4, pixels + 4));
				if (k) {
					assert(!fb_alioth_frame(0, pa, w, h, row, 0x42475241, 0, pixels));
					assert(fb_alioth_big_frame(pa, pixels, page));
					assert(!fb_alioth_big_frame(pa - page, pixels, page));
					assert(!fb_alioth_big_frame(pa + 64, pixels, page));
					assert(!fb_alioth_big_frame(pa, slot - page + 1, page));
					assert(!fb_alioth_big_frame(pa + length, pixels, page));
				}
			}
		}
	}
}

static void
test_swap_guard(void)
{
	uint8_t storage[0x6e0 + 1] = { 0 }, *raw = storage + 1;
	uint32_t port = 0, input = 123;
	uint64_t value = 0, goal = 0x100000007ull;
	assert(!fb_wait_event(NULL, 0x6e0, &port, &value));
	assert(!fb_wait_event(raw, 0x588, &port, &value));
	assert(!fb_wait_event(raw, 0x6e1, &port, &value));
	assert(fb_wait_event(raw, 0x6e0, &port, &value) && !port);
	/* Kernel backend offsets, relative to its object, not to the packet.
	 * Its signal and the next layer's wait must not leak into layer 0. */
	memcpy(raw + 0x2c0 - 0x18, &input, sizeof(input));
	memcpy(raw + 0x68 - 0x18, &goal, sizeof(goal));
	raw[0x2c4 - 0x18] = raw[0x2d4 - 0x18] = raw[0x90 - 0x18] = 0xff;
	assert(fb_wait_event(raw, 0x6e0, &port, &value) && port == input && value == goal);
	/* A on the panel, B pending. A is retiring, B is about to become the
	 * front, C has not been drawn again. Dropping C must not retire A. */
	assert(fb_scan_role_of(true, false, false) == FB_SAME);
	assert(fb_scan_role_of(false, true, true) == FB_NEXT);
	assert(fb_scan_role_of(true, true, true) == FB_NEXT);
	assert(fb_scan_role_of(true, false, true) == FB_ELSE);
	assert(fb_scan_role_of(false, false, true) == FB_ELSE);
	assert(fb_scan_role_of(false, false, false) == FB_ELSE);
	const int32_t full[] = { 0, 0, 1080, 2400 }, half[] = { 0, 0, 540, 2400 };
	const int32_t moved[] = { 1, 0, 1080, 2400 }, implicit[] = { 0, 0, 0, 0 };
	assert(fb_full_rect(full, 1080, 2400) && fb_full_rect(implicit, 1080, 2400));
	assert(!fb_full_rect(moved, 1080, 2400) && !fb_full_rect(half, 1080, 2400));
	assert(!fb_swap_reject(0, FB_ELSE, true, 7, 7, 2, 2));
	assert(!fb_swap_reject(1, FB_ELSE, true, 7, 7, 2, 2));
	assert(!fb_swap_reject(2, FB_ELSE, true, 0, 0, 0, 0)); /* no GPU writer */
	assert(!fb_swap_reject(2, FB_NEXT, true, 7, 7, 2, 2));
	assert(!fb_swap_reject(2, FB_SAME, true, 7, 7, 2, 2));
	assert(!fb_swap_reject(2, FB_ELSE, false, 7, 7, 2, 2)); /* static overlay or crop */
	assert(!fb_swap_reject(2, FB_ELSE, true, 7, 7, 2, 3)); /* CPU write unlock */
	assert(fb_swap_reject(2, FB_ELSE, true, 7, 7, 2, 2)); /* used to show this */
	assert(!fb_swap_reject(2, FB_ELSE, true, 7, 8, 2, 2)); /* final check sees a late submission */
	assert(!fb_swap_reject(2, FB_ELSE, true, 0xffffffff, 1, 2, 2));
	/* Only the last consumption of this surface and fence can be paired. */
	struct fb_pairs pairs = {0};
	struct fb_pair accepted = { 100, 190, 150, 22, 9059, 7624 };
	assert(!fb_pair_prior(&pairs, 22, 9059));
	fb_pair_accept(&pairs, accepted);
	assert(fb_pair_prior(&pairs, 22, 9059)->swap == 7624);
	assert(!fb_pair_prior(&pairs, 23, 9059) && !fb_pair_prior(&pairs, 22, 0));
	accepted.swap = 7628;
	fb_pair_accept(&pairs, accepted);
	assert(fb_pair_prior(&pairs, 22, 9059)->swap == 7628);
	accepted.fence++;
	fb_pair_accept(&pairs, accepted);
	assert(!fb_pair_prior(&pairs, 22, 9059));
	for (unsigned i = 0; i < 8; i++) {
		accepted.sid++;
		fb_pair_accept(&pairs, accepted);
	}
	assert(!fb_pair_prior(&pairs, 22, 9060));
	assert(fb_pair_prior(&pairs, 30, 9060)->written == 150);

	/* SG2, A retires after B, then another B and a new C. Only B may
	 * skip the wait. Neither kind of repeat is a timeout or a drop. */
	assert(fb_repeat_direct(1, 2, FB_NEXT, true, true, true, 7, 7, 5, 5));
	assert(fb_repeat_direct(1, 2, FB_SAME, true, true, true, 7, 7, 5, 5));
	assert(!fb_repeat_direct(1, 2, fb_scan_role_of(true, false, true), true, true, true, 7, 7, 5, 5));
	assert(!fb_repeat_direct(1, 2, FB_ELSE, true, true, true, 7, 7, 5, 5));
	assert(!fb_repeat_direct(0, 2, FB_NEXT, true, true, true, 7, 7, 5, 5));
	assert(!fb_repeat_direct(2, 2, FB_NEXT, true, true, true, 7, 7, 5, 5));
	assert(!fb_repeat_direct(1, 1, FB_NEXT, true, true, true, 7, 7, 5, 5));
	assert(!fb_repeat_direct(1, 2, FB_NEXT, false, true, true, 7, 7, 5, 5));
	assert(!fb_repeat_direct(1, 2, FB_NEXT, true, false, true, 7, 7, 5, 5));
	assert(!fb_repeat_direct(1, 2, FB_NEXT, true, true, false, 7, 7, 5, 5));
	assert(!fb_repeat_direct(1, 2, FB_NEXT, true, true, true, 0, 0, 5, 5));
	assert(!fb_repeat_direct(1, 2, FB_NEXT, true, true, true, 7, 8, 5, 5));
	assert(!fb_repeat_direct(1, 2, FB_NEXT, true, true, true, 7, 7, 5, 6));
	/* A page of two or three pictures ago comes round with nothing new drawn: at once, one way or the other. Only as a whole
	 * page straight to the panel, not drawn into since, and never for the one on the panel or next (they have their rule). */
	assert(fb_return_direct(0, 2, FB_ELSE, true, true, true, 7, 7, 5, 5) == FB_RETURN_WAIT);
	assert(fb_return_direct(1, 2, FB_ELSE, true, true, true, 7, 7, 5, 5) == FB_RETURN_SHOW);
	assert(fb_return_direct(5, 2, FB_ELSE, true, true, true, 7, 7, 5, 5) == FB_RETURN_SHOW);
	assert(fb_return_direct(2, 2, FB_ELSE, true, true, true, 7, 7, 5, 5) == FB_RETURN_KEEP);
	assert(fb_return_direct(6, 2, FB_ELSE, true, true, true, 7, 7, 5, 5) == FB_RETURN_KEEP);
	const unsigned wrong[] = { 3, 4, 7, 8, 9, ~0u };
	for (unsigned i = 0; i < 6; i++) assert(!fb_return_direct(wrong[i], 2, FB_ELSE, true, true, true, 7, 7, 5, 5));
	assert(!fb_return_direct(1, 1, FB_ELSE, true, true, true, 7, 7, 5, 5));
	assert(!fb_return_direct(1, 2, FB_SAME, true, true, true, 7, 7, 5, 5) && !fb_return_direct(1, 2, FB_NEXT, true, true, true, 7, 7, 5, 5));
	assert(!fb_return_direct(1, 2, FB_ELSE, false, true, true, 7, 7, 5, 5) && !fb_return_direct(1, 2, FB_ELSE, true, false, true, 7, 7, 5, 5));
	assert(!fb_return_direct(1, 2, FB_ELSE, true, true, false, 7, 7, 5, 5) && !fb_return_direct(1, 2, FB_ELSE, true, true, true, 0, 0, 5, 5));
	assert(!fb_return_direct(1, 2, FB_ELSE, true, true, true, 7, 8, 5, 5)); /* (its GPU work is here: the ordinary way) */
	assert(!fb_return_direct(1, 2, FB_ELSE, true, true, true, 7, 7, 5, 6));
	{
		enum { W = 1080, H = 2400, PITCH = 4352 };
		uint8_t *one = calloc(H, PITCH), *two = calloc(H, PITCH);
		assert(one && two && !fb_points_apart(one, two, PITCH, W, H));
		for (unsigned y = 0; y < H; y++) for (unsigned x = 0; x < W; x++) ((uint32_t *)(two + y * PITCH))[x] = 1;
		assert(fb_points_apart(one, two, PITCH, W, H) == 48 * 60);
		for (unsigned y = 0; y < H; y++) for (unsigned x = 0; x < W; x++) ((uint32_t *)(two + y * PITCH))[x] = y >= 400 && y < 2000;
		assert(fb_points_apart(one, two, PITCH, W, H) == 48 * 40);
		free(one);
		free(two);
	}
	const unsigned lim[] = { 1000, 4000, 8000, 16000, 33000 };
	for (unsigned i = 0; i < 5; i++) {
		assert(fb_submit_bucket(lim[i] - 1) == i);
		assert(fb_submit_bucket(lim[i]) == i + 1);
	}
}

static void
test_swap_pair_lines(void)
{
	/* Same 192-byte envelope that clipped SG3 in the middle of pend.
	 * Check both the final field and the newline at maximum widths. */
	char line[192];
	const unsigned u = 0xffffffffu;
	const unsigned long long t = 0xffffffffffffffffULL;
	int n = snprintf(line, sizeof(line), FB_PAIR_LINE_A, u, u, t, t, u, t, t, t, u, u);
	assert(n > 2 && n < (int)sizeof(line) && !strcmp(line + n - 2, "!\n"));
	n = snprintf(line, sizeof(line), FB_PAIR_LINE_B, u, u, t, u, t, u, u, t, t, t, 1u);
	assert(n > 2 && n < (int)sizeof(line) && !strcmp(line + n - 2, "!\n"));
	/* Values used by the reader's interleaving test. */
	snprintf(line, sizeof(line), FB_PAIR_LINE_A, 40u, 6u, 10000ULL, 900ULL, 1u,
	    10200ULL, 10300ULL, 43500ULL, 23u, 23u);
	assert(!strcmp(line, "fb-pair: 2a 40 6 10000 900 1 10200 10300 43500 23 23!\n"));
	snprintf(line, sizeof(line), FB_PAIR_LINE_B, 40u, 6u, 10000ULL, 23u, 9890ULL,
	    23u, 39u, 9300ULL, 10100ULL, 9890ULL, 0u);
	assert(!strcmp(line, "fb-pair: 2b 40 6 10000 23 9890 23 39 9300 10100 9890 0!\n"));
}

static void
test_planes(void)
{
	const unsigned page = 16384, bgra = 0x42475241u;
	const uint64_t first = FB_ALIOTH_BIG_BASE + FB_ALIOTH_COPY_SIZE + page, second = first + FB_ALIOTH_BIG_SLOT;
	const int32_t whole[] = { 0, 0, 1080, 2400 }, full[] = { 0, 0, 0, 0 }, crop[] = { 1, 0, 1079, 2400 };
	struct fb_plane_stats totals = {0};
	const int32_t bad[] = { 0, 0, -1, 2400 };
	assert(!fb_plane_whole(bad));
	for (unsigned mask = 0; mask < 16; mask++) {
		/* SWAP_LAYERS_SET may be 0xf for all of these. Count surfaces. */
		struct fb_plane_set s = { .mask = mask };
		for (unsigned i = 0; i < 4; i++) {
			if (mask & (1u << i)) fb_plane_layer(&s, i, first + i * FB_ALIOTH_BIG_SLOT, page,
			    bgra, 0, 4, 1080, 2400, 4352, 0, 4352 * 2400, 0, whole, full);
		}
		assert(fb_plane_note(&totals, &s, true) == (mask == 3));
	}
	assert(totals.count[0] == 1 && totals.count[1] == 4 && totals.count[2] == 6 &&
	    totals.count[3] == 4 && totals.count[4] == 1 && totals.upper == 14);
	assert(totals.pair01 == 1 && totals.fit == 1 && !totals.missing);
	/* A retained base plus a changed upper layer. A lost lookup still counts. */
	struct fb_plane_set base = { .mask = 3 };
	fb_plane_layer(&base, 0, first, page, bgra, 0, 4, 1080, 2400, 4352, 0, 4352 * 2400, 0, full, whole);
	assert(!fb_plane_note(&totals, &base, true) && totals.missing == 1);
	for (unsigned n = 0; n < 12; n++) {
		struct fb_plane_set s = base;
		fb_plane_layer(&s, 1, n == 0 ? first : n == 1 ? 0 : n == 2 ? second + page : second, page,
		    n == 3 ? 0x34323066 : n == 4 ? 0x34323076 : bgra, n == 3 || n == 4 ? 2 : 0, 4,
		    1080, 2400, n == 5 ? 4320 : 4352, n == 6 ? 64 : 0, 4352 * 2400 - (n == 7), n == 11,
		    n == 8 ? crop : whole, n == 9 ? crop : whole);
		assert(!fb_plane_note(&totals, &s, n != 10));
	}
	assert(totals.fit == 1 && totals.alias == 1 && totals.video == 2 && totals.format == 3 &&
	    totals.rect == 2 && totals.pool == 7 && totals.pair01 == 14);
	/* Two YUV planes are still just one compositor layer. */
	struct fb_plane_set y = { .mask = 1 };
	fb_plane_layer(&y, 0, 0, page, 0x34323076, 2, 1, 1080, 2400, 1088, 0, 4000000, 0, full, full);
	assert(!fb_plane_note(&totals, &y, true) && totals.video == 3 && totals.count[1] == 5 && totals.pair01 == 14);
}

static void
test_pulse(void)
{
	struct fb_pulse a = {0}, b = {0}, out = {0};
	for (unsigned i = 0; i < 60; i++) {
		uint64_t due = 412000000ull + 8240 * i;
		assert(!fb_pulse_note(&a, &out, FB_PULSE_VBL, due + 30, due, 120, i == 3));
		if (!(i & 1)) {
			assert(!fb_pulse_note(&a, &out, FB_PULSE_END, due + 230, due + 30, 120, false));
			assert(!fb_pulse_note(&b, &out, FB_PULSE_VBL, due + 1, due, 120, false));
		}
	}
	assert(!fb_pulse_note(&a, &out, FB_PULSE_WAIT, 412499998, 412499498, 120, false));
	assert(!fb_pulse_note(&a, &out, FB_PULSE_WAIT, 412499999, 412499989, 120, true));
	assert(fb_pulse_note(&a, &out, FB_PULSE_END, 412500000, 412499950, 120, false));
	assert(out.bucket == 824 && out.sends == 60 && out.errors == 1 && out.late_us == 30);
	assert(out.single == 59 && out.twice == 0 && out.other == 0 && out.ends == 30 && out.end_us == 6000);
	assert(out.waits == 2 && out.busy == 1 && out.blocked == 1 && out.wait_us == 510);
	assert(a.ends == 1 && a.sends == 0 && a.end_us == 50 && !a.waits);
	assert(fb_pulse_note(&b, &out, FB_PULSE_VBL, 414000000, 414000001, 120, false));
	assert(out.single == 0 && out.twice == 29 && out.other == 0 && !out.ends);
	assert(!b.late_us && !b.other && !b.twice);
	assert(!fb_pulse_note(&b, &out, FB_PULSE_VBL, 414010000, 414000001, 120, false));
	assert(b.other == 1 && b.late_us == 9999);
}

static void
test_rotation(void)
{
	struct fb_rotation r = {0};
	const unsigned two[] = {8,9,8,9,8,9};
	for (unsigned i = 0; i < 6; i++) fb_rotation_issue(&r, two[i]);
	assert(r.count == 2 && !r.overflow && r.distance[2] == 4 && r.distance[0] == 2);
	fb_rotation_issue(&r, 0); /* copied frame, no issue counted */
	fb_rotation_issue(&r, 8);
	assert(r.count == 2 && r.distance[0] == 3 && r.distance[2] == 4);
	memset(&r, 0, sizeof(r));
	for (unsigned i = 0; i < 30; i++) fb_rotation_issue(&r, 8 + i % 3);
	assert(r.count == 3 && r.distance[3] == 27 && r.distance[0] == 3);
	fb_rotation_issue(&r, 10);
	fb_rotation_issue(&r, 11);
	fb_rotation_issue(&r, 9);
	assert(r.distance[1] == 1 && r.distance[4] == 1);
	for (unsigned i = 12; i < 20; i++) fb_rotation_issue(&r, i);
	assert(r.count == 8 && r.overflow == 4 && r.id[7] == 15);
	fb_rotation_issue(&r, 19);
	assert(r.overflow == 5 && r.distance[1] == 2);
}

static void
test_swap_wait(void)
{
	const uint32_t ask = 0x80000000u;
	/* Both the bare command line and the alioth preset omit the override.
	 * The enlarged and downscaled sizes still answer immediately at 120 Hz. */
	static const unsigned sizes[][2] = {
		{1080, 2400}, {828, 1792}, {1125, 2436}, {1080, 2436}, {1125, 2400}
	};
	assert(FB_WAIT_DEFAULT == 2);
	for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
		for (unsigned flags = 0; flags < 8; ++flags) {
			const bool alioth = flags & 1, fast = flags & 2, direct = flags & 4;
			for (unsigned slots = 0; slots <= FB_ALIOTH_SLOTS; ++slots) {
				const unsigned w = sizes[i][0], h = sizes[i][1];
				const bool active = i == 0 && flags == 7 && slots >= 3;
				assert(fb_wait_enabled(FB_WAIT_DEFAULT, alioth, fast, direct, slots, w, h) == active);
				assert(!fb_wait_enabled(0, alioth, fast, direct, slots, w, h));
				assert(fb_wait_enabled(1, alioth, fast, direct, slots, w, h));
			}
		}
	}
	assert(fb_swap_answer(8, 0, ask, 0, 0) == FB_SWAP_DONE);
	assert(fb_swap_answer(8, 8, ask|1, 0, 0) == FB_SWAP_DONE);
	assert(fb_swap_answer(8, 8, ask, 0, 200000) == FB_SWAP_BUSY);
	assert(fb_swap_answer(9, 8, ask, 0, 0) == FB_SWAP_DONE);
	assert(fb_swap_answer(8, 9, ask|1, 0, 100000) == FB_SWAP_BUSY);
	assert(fb_swap_answer(8, 9, ask|1, 0, 100001) == FB_SWAP_DONE);
	assert(fb_swap_answer(8, 8, 0, 99, 200000) == FB_SWAP_SLEEP);
	assert(fb_swap_answer(8, 8, 0, 100, 0) == FB_SWAP_DONE);
	assert(fb_swap_answer(8, 8, ask, 100, 0) == FB_SWAP_BUSY);
	assert(fb_swap_answer(1, 0xffffffffu, ask, 0, 0) == FB_SWAP_DONE);
	assert(fb_swap_answer(0xffffffffu, 1, ask|1, 0, 0) == FB_SWAP_BUSY);
	/* fb_swap_grace: the shown question about the very frame that is with the controller, for as long as was asked, no more */
	assert(!fb_swap_lingers(9, ask|1, true, 9, 0, 0));
	assert(fb_swap_lingers(9, ask|1, true, 9, 0, 500) && fb_swap_lingers(9, ask|1, true, 9, 499, 500));
	assert(!fb_swap_lingers(9, ask|1, true, 9, 500, 500));
	assert(!fb_swap_lingers(9, ask|1, false, 9, 0, 500) && !fb_swap_lingers(9, ask|1, true, 8, 0, 500));
	assert(!fb_swap_lingers(9, ask, true, 9, 0, 500) && !fb_swap_lingers(9, 1, true, 9, 0, 500));
	assert(!fb_swap_lingers(0, ask|1, true, 0, 0, 500));
	assert(fb_swap_lingers(9, ask|1, true, 9, 1999, 9000) && !fb_swap_lingers(9, ask|1, true, 9, 2000, 9000));
}

static void
test_color_requests(void)
{
	uint8_t bytes[3085] = {0};
	uint8_t *v = bytes + 1; /* the inline input need not be naturally aligned */
	uint64_t in[2] = {9, 0};
	struct fb_color_note n;
	assert(fb_color_note_make(27, NULL, 0, 0, NULL, 0, 3084, &n) && !strcmp(n.shape, "query"));
	assert(fb_color_note_make(57, NULL, 0, 1, NULL, 0, 0, &n));
	assert(!fb_color_note_make(27, NULL, 0, 0, NULL, 0, 3083, &n));
	assert(!fb_color_note_make(17, NULL, 0, 0, NULL, 3084, 0, &n));
	assert(fb_color_note_make(17, NULL, 0, 0, v, 3084, 0, &n) && !strcmp(n.shape, "zero"));
	unsigned signature = n.signature;
	v[3083] = 2;
	assert(fb_color_note_make(17, NULL, 0, 0, v, 3084, 0, &n) && signature != n.signature);
	assert(fb_color_note_make(84, NULL, 0, 0, v, 4, 0, &n));
	assert(!fb_color_note_make(55, in, 1, 0, v, 71, 0, &n));
	assert(!fb_color_note_make(55, NULL, 1, 0, v, 72, 0, &n));
	v[7] = v[39] = v[71] = 1;
	assert(fb_color_note_make(55, in, 1, 0, v, 72, 0, &n));
	assert(n.key == 9 && !strcmp(n.shape, "equal-diagonal64"));
	signature = n.signature;
	v[16] = 7;
	assert(fb_color_note_make(55, in, 1, 0, v, 72, 0, &n));
	assert(strcmp(n.shape, "equal-diagonal64") && n.signature != signature);
	assert(!fb_color_note_make(68, in, 1, 0, v, 8, 0, &n));
	in[0] = 6;
	assert(fb_color_note_make(68, in, 1, 0, v, 8, 0, &n));
	in[0] = 0x10000;
	assert(fb_color_note_make(50, in, 2, 0, NULL, 0, 0, &n) && !strcmp(n.shape, "65536/0"));
	assert(!fb_color_note_make(50, in, 1, 0, NULL, 0, 0, &n));
	assert(!fb_color_note_make(5, in, 2, 0, v, 72, 0, &n));
}

static void
test_hwc_claim(void)
{
	struct fb_pair_access a = {0}, b = { .eligible = true }, c = { .eligible = true };
	assert(!fb_pair_enter(&a, &b, 0, 0) && !a.readers && !b.readers);
	a.eligible = true;
	assert(!fb_pair_enter(&a, &b, 0, 1));
	assert(!fb_pair_enter(&a, &b, 1, 0));
	assert(fb_pair_cpu_write(&c));
	assert(!fb_pair_enter(&b, &c, 0, 0));
	assert(!b.readers && !c.readers);
	assert(fb_pair_enter(&a, &b, 0, 0));
	assert(fb_pair_enter(&b, &a, 0, 0));
	fb_pair_leave(&b);
	fb_pair_leave(&a);
	assert(a.readers == 1 && b.readers == 1);
	assert(!fb_pair_cpu_write(&a));
	assert(!fb_pair_enter(&a, &b, 0, 0));
	assert(a.readers == 1 && b.readers == 1);
	fb_pair_leave(&a);
	fb_pair_leave(&b);
	assert(fb_pair_cpu_write(&a));
	assert(!fb_pair_gpu_only(&a, 0) && fb_pair_gpu_only(&b, 0));
}

static void
test_hwc_offer(void)
{
	struct fb_plane_set pair = { .mask = 3, .found = 3 };
	uint8_t raw[0x6e0] = {0};
	uint32_t port;
	uint64_t target;
	assert(fb_hwc_allowed(1, true, true, 60, false, 4, 2, 1));
	assert(fb_hwc_allowed(2, true, true, 60, false, 4, 2, 1));
	assert(!fb_hwc_allowed(0, true, true, 60, false, 4, 2, 1));
	assert(!fb_hwc_allowed(3, true, true, 60, false, 4, 2, 1));
	assert(!fb_hwc_allowed(2, false, true, 60, false, 4, 2, 1));
	assert(!fb_hwc_allowed(2, true, false, 60, false, 4, 2, 1));
	assert(!fb_hwc_allowed(2, true, true, 120, false, 4, 2, 1));
	assert(!fb_hwc_allowed(2, true, true, 60, true, 4, 2, 1));
	assert(!fb_hwc_allowed(2, true, true, 60, false, 3, 2, 1));
	assert(!fb_hwc_allowed(2, true, true, 60, false, 4, 1, 1));
	assert(!fb_hwc_allowed(2, true, true, 60, false, 4, 2, 2));
	assert(fb_wait_event(raw, sizeof(raw), &port, &target) && !port);
	assert(fb_hwc_events_clear(raw + 0x48, 0x46c, 0x48, true));
	assert(!fb_hwc_events_clear(raw + 0x48, 0x46c, 0x48, false));
	assert(!fb_hwc_events_clear(raw + 0x48, 0x46b, 0x48, true));
	assert(!fb_hwc_events_clear(raw, 0x46c, 0, true));
	for (unsigned i = 0; i < 4; i++) {
		unsigned at = (i & 2 ? 0x2bc : 0x2a8) + 4 * (i & 1);
		raw[at] = 3;
		assert(!fb_hwc_events_clear(raw + 0x48, 0x46c, 0x48, true));
		raw[at] = 0;
	}
	for (unsigned fresh = 0; fresh < 16; fresh++)
		assert(fb_hwc_frame(&pair, fresh, true, 1, 1, 10, 11, 14, 15) == ((fresh & 3) == 3));
	assert(!fb_hwc_frame(&pair, 3, false, 1, 1, 10, 11, 14, 15));
	assert(!fb_hwc_frame(&pair, 3, true, 1, 0, 10, 11, 14, 15));
	assert(!fb_hwc_frame(&pair, 3, true, 0, 1, 10, 11, 14, 15));
	assert(!fb_hwc_frame(&pair, 3, true, 1, 1, 10, 11, 10, 15));
	assert(!fb_hwc_frame(&pair, 3, true, 1, 1, 10, 11, 14, 11));
	assert(!fb_hwc_frame(&pair, 3, true, 1, 1, 10, 11, 14, 0));
#define DENY(field) do { pair.field = 1; assert(!fb_hwc_frame(&pair, 3, true, 1, 1, 10, 11, 14, 15)); pair.field = 0; } while (0)
	DENY(alias);
	DENY(pool);
	DENY(rect);
	DENY(format);
	DENY(yuv);
	DENY(found);
	pair.found = 3;
	DENY(mask);
#undef DENY
}

/* Volatile shadow registers. A read-back of either address is insufficient
 * until every bit of the atomic flush cleared and a new transfer began. */
static void
test_hwc_latch(void)
{
	uint32_t ctl[1024] = {0}, vig[256] = {0}, dma[256] = {0}, lm[256] = {0}, top[256] = {0};
	uint32_t before[256], mix[256];
	struct fb_hwc h = { .ctl = ctl, .vig = vig, .dma = dma, .lm = lm, .top = top };
	const uint32_t first = 0xed404000u, second = first + FB_ALIOTH_BIG_SLOT;
	assert(FB_HWC_DMA == 0xae25000 && FB_HWC_LM == 0xae45000 && FB_HWC_BITS == 0x20841);
	ctl[0] = 0x01000005;
	lm[1] = vig[0] = vig[3] = (2400 << 16) | 1080;
	vig[0x30/4] = 0x237ff;
	vig[0x34/4] = 0x03020001;
	vig[0x24/4] = 4352;
	lm[0] = 0x10;
	lm[0x80/4] = 0x100;
	lm[0x84/4] = 0x100001;
	for (unsigned i = 0; i < FB_HWC_FIELDS; i++) dma[fb_hwc_dma[i].offset/4] = 0x1110+i;
	dma[0x38/4] = 0;
	dma[0x14/4] = 0x123400;
	memcpy(before, dma, sizeof(before));
	memcpy(mix, lm, sizeof(mix));
	assert(fb_hwc_save(&h) && fb_hwc_matches(&h, 0));
#define REJECT(reg) do { reg ^= 1; assert(!fb_hwc_save(&h)); reg ^= 1; } while (0)
	REJECT(ctl[0]);
	REJECT(ctl[0x18/4]);
	REJECT(ctl[(5*0x200+0x24)/4]);
	REJECT(ctl[(3*0x200+0xa0)/4+2]);
	REJECT(dma[0x170/4]);
	REJECT(dma[0x70/4]);
	REJECT(dma[0x38/4]);
	REJECT(dma[0xb4/4]);
	REJECT(lm[1]);
	REJECT(vig[0x34/4]);
	REJECT(vig[0x70/4]);
#undef REJECT
	top[0x2ac/4] = 1u << 8;
	assert(!fb_hwc_save(&h));
	top[0x2ac/4] = 0;
	assert(!memcmp(before, dma, sizeof(before)) && !memcmp(mix, lm, sizeof(mix)));
	assert(fb_hwc_save(&h));
	fb_hwc_stage(&h, second, 8);
	assert(h.dirty && ctl[0] == 0x01180005 && ctl[0x18/4] == 0);
	assert(lm[0] == 0x30 && lm[0x80/4] == 0x600 && lm[0x84/4] == 0xff0000);
	assert(dma[0x14/4] == second && dma[0x24/4] == 4352 && dma[0x30/4] == 0x237ff);
	assert(dma[0x34/4] == 0x03020001 && dma[0x38/4] == 0x80000000u);
	assert(dma[0x74/4] == 0x22335777 && dma[0x78/4] == 0x00112222);
	assert(dma[0x0c/4] == vig[0] && dma[0x128/4] == vig[0]);
	vig[0x14/4] = first;
	assert(!fb_hwc_latched(&h, 9, first, 4352)); /* clock lost after issue */
	h.timed = true;
	for (unsigned bit = 1; bit <= (1u << 17); bit <<= 1) {
		if (!(bit & FB_HWC_BITS)) continue;
		ctl[0x18/4] = bit;
		assert(!fb_hwc_latched(&h, 9, first, 4352));
	}
	ctl[0x18/4] = 0;
	assert(!fb_hwc_latched(&h, 8, first, 4352));
	assert(!fb_hwc_latched(&h, 9, second, 4352));
	assert(!fb_hwc_latched(&h, 9, first, 4320));
	assert(fb_hwc_latched(&h, 9, first, 4352));
	assert(!fb_hwc_matches(&h, first));
	for (unsigned i = 0; i < FB_HWC_FIELDS; i++) {
		const unsigned r = fb_hwc_dma[i].offset / 4;
		dma[r] ^= 1;
		assert(!fb_hwc_latched(&h, 9, first, 4352));
		dma[r] ^= 1;
	}
	/* Both generations can rotate before leaving paired mode. */
	fb_hwc_stage(&h, first, 9);
	vig[0x14/4] = second;
	assert(!h.timed);
	h.timed = true;
	assert(fb_hwc_latched(&h, 10, second, 4352));
	fb_hwc_stage(&h, 0, 10);
	vig[0x14/4] = 0x9c000000u;
	vig[0x24/4] = 4320;
	h.timed = true;
	assert(!fb_hwc_latched(&h, 10, 0x9c000000u, 4320));
	assert(fb_hwc_latched(&h, 11, 0x9c000000u, 4320));
	assert(ctl[0] == 0x01000005);
	assert(!memcmp(before, dma, sizeof(before)) && !memcmp(mix, lm, sizeof(mix)));
	lm[0x84/4] ^= 1;
	assert(!fb_hwc_latched(&h, 11, 0x9c000000u, 4320));
}

static void
test_ubwc_auto(void)
{
	assert(!fb_ubwc_auto_refusal(SCAN_SHOT_MAGIC, true, 4, true, true));
	assert(fb_ubwc_auto_refusal(0, true, 4, true, true));
	assert(fb_ubwc_auto_refusal(SCAN_SHOT_MAGIC ^ 1, true, 4, true, true));
	assert(fb_ubwc_auto_refusal(SCAN_SHOT_MAGIC, false, 4, true, true));
	assert(fb_ubwc_auto_refusal(SCAN_SHOT_MAGIC, true, 3, true, true));
	assert(fb_ubwc_auto_refusal(SCAN_SHOT_MAGIC, true, 5, true, true));
	assert(fb_ubwc_auto_refusal(SCAN_SHOT_MAGIC, true, 4, false, true));
	assert(fb_ubwc_auto_refusal(SCAN_SHOT_MAGIC, true, 4, true, false));

	int a = 0, b = 1, process = 2, other = 3;
	struct fb_scan_gate g = {0};
	assert(!fb_scan_register(&g, &a, &process, FB_SCAN_CAP_V1));
	g.ready = true;
	assert(!fb_scan_register(&g, NULL, &process, FB_SCAN_CAP_V1));
	assert(!fb_scan_register(&g, &a, NULL, FB_SCAN_CAP_V1));
	assert(!fb_scan_register(&g, &a, &process, FB_SCAN_CAP_V1 + 1));
	assert(fb_scan_register(&g, &a, &process, FB_SCAN_CAP_V1));
	assert(fb_scan_register(&g, &a, &process, FB_SCAN_CAP_V1));
	assert(!fb_scan_register(&g, &b, &other, FB_SCAN_CAP_V1));
	assert(!fb_scan_register(&g, &a, &other, FB_SCAN_CAP_V1));
	assert(fb_scan_authorized(&g, &process));
	fb_scan_unregister(&g, &b);
	assert(fb_scan_authorized(&g, &process));
	fb_scan_unregister(&g, &a);
	assert(!fb_scan_authorized(&g, &process));
	assert(!fb_scan_register(&g, &b, &other, FB_SCAN_CAP_V1));
	struct fb_scan_gate early = { .ready = true };
	assert(!fb_scan_authorized(&early, &process));
	assert(!fb_scan_register(&early, &a, &process, FB_SCAN_CAP_V1));
	struct fb_scan_gate stale = { .ready = true };
	assert(fb_scan_register(&stale, &a, &process, FB_SCAN_CAP_V1));
	assert(!fb_scan_authorized(&stale, &other));
	assert(!fb_scan_authorized(&stale, &process));
}

static void
test_ubwc_slot(void)
{
	assert(FB_SCAN_GPU == 10534912 && FB_SCAN_MAPPING == 10304 * 1024);
	assert(fb_scan_import_ok(FB_SCAN_CAP_V1, FB_SCAN_MAPPING, 16384));
	assert(fb_scan_import_ok(0xffffffffu, FB_SCAN_MAPPING, 16384));
	assert(!fb_scan_import_ok(0, FB_SCAN_MAPPING, 16384));
	assert(!fb_scan_import_ok(FB_SCAN_CAP_V1, 10288 * 1024, 16384));
	assert(!fb_scan_import_ok(FB_SCAN_CAP_V1, FB_SCAN_MAPPING, 4096));
	assert(fb_scan_user_base(false, false, 0x204000) == 0x204000);
	assert(!fb_scan_user_base(false, true, 0x204000));
	assert(fb_scan_user_base(true, true, 0x204000) == ~0ULL);
	assert(fb_scan_v1_compatible(0x42475241,1080,2400,4352,0,FB_SCAN_BODY,16384));
	assert(!fb_scan_v1_compatible(0x42475241,1080,2400,4352,1,FB_SCAN_BODY,16384));
	assert(!fb_scan_v1_compatible(0x42475241,1080,2400,4320,0,FB_SCAN_BODY,16384));
	assert(!fb_scan_v1_compatible(0x52474241,1080,2400,4352,0,FB_SCAN_BODY,16384));
	assert(!fb_scan_v1_compatible(0x42475241,1080,2400,4352,0,FB_SCAN_BODY - 1,16384));
	const uint64_t first = 0xed404000ULL;
	const unsigned regs[] = {0, 0x58, 0x144, 0x150, 0x154};
	uint32_t globals[1024] = {[0] = 0x60000000, [0x58/4] = 0x40000001,
	                          [0x144/4] = 0x103e, [0x150/4] = 2, [0x154/4] = 1};
	assert(!fb_ubwc_global_ok(NULL));
	assert(fb_ubwc_global_ok(globals));
	for (unsigned i = 0; i < sizeof(regs)/sizeof(regs[0]); ++i) {
		const uint32_t old = globals[regs[i]/4];
		globals[regs[i]/4] = 0;
		assert(!fb_ubwc_global_ok(globals));
		globals[regs[i]/4] = old;
	}
	globals[0x144/4] = 0x102e; /* another DRAM bank configuration */
	assert(!fb_ubwc_global_ok(globals));
	assert(FB_UBWC_PAGE == 16384 && FB_UBWC_PITCH == 4352);
	assert(FB_UBWC_META_PITCH == 128 && FB_UBWC_META == 77824);
	assert(FB_UBWC_PAYLOAD == 10444800 && FB_UBWC_MAP == 10304 * 1024);
	assert(FB_UBWC_MAP < FB_ALIOTH_BIG_SLOT);
	assert(fb_ubwc_allowed(1, true, true, 4, 0));
	assert(!fb_ubwc_allowed(2, true, true, 4, 0));
	assert(!fb_ubwc_request(0, true, true));
	assert(fb_ubwc_request(1, false, false));
	assert(!fb_ubwc_request(2, false, true));
	assert(!fb_ubwc_request(2, true, false));
	assert(fb_ubwc_request(2, true, true));
	assert(!fb_ubwc_request(3, true, true));
	assert(!fb_ubwc_allowed(1, false, true, 4, 0));
	assert(!fb_ubwc_allowed(1, true, false, 4, 0));
	assert(!fb_ubwc_allowed(1, true, true, 3, 0));
	assert(!fb_ubwc_allowed(1, true, true, 4, 1));
	assert(!fb_ubwc_allowed(1, true, true, 4, 2));
	for (uint64_t i = 0; i < 4; ++i) {
		const uint64_t meta = first + i * (11u << 20);
		assert(fb_ubwc_slot(meta) && fb_ubwc_pixels(meta) == meta + 0x13000);
		assert(!fb_ubwc_slot(meta - FB_UBWC_PAGE) && !fb_ubwc_slot(meta + 4096));
		assert(!fb_ubwc_slot(meta + FB_UBWC_META) && !fb_ubwc_slot(meta + (1ULL << 32)));
		assert(fb_ubwc_pixels(meta + 1) == 0);
	}
	assert(!fb_ubwc_slot(first - FB_ALIOTH_BIG_SLOT));
	assert(!fb_ubwc_slot(first + 4 * FB_ALIOTH_BIG_SLOT));
	assert(!fb_ubwc_slot(~0ULL));
}

static void
test_ubwc_first_frame(void)
{
	/* Starting in the console, no CPU frame may bootstrap compressed
	 * scanout. This is eligibility only, never proof of a latch. */
	assert(fb_try_direct(false, 2, true, true, true, 17, false));
	assert(!fb_try_direct(false, 2, false, true, true, 17, false));
	assert(!fb_try_direct(false, 2, true, false, true, 17, false));
	assert(!fb_try_direct(false, 2, true, true, false, 17, false));
	assert(!fb_try_direct(false, 2, true, true, true, 0, false));
	assert(!fb_try_direct(false, 2, true, true, true, 17, true));
	assert(!fb_try_direct(false, 1, true, true, true, 17, false));
	assert(!fb_try_direct(false, 0, true, true, true, 17, false));
	for (unsigned n = 0; n <= 3; ++n) {
		assert(!fb_try_direct(false, n, false, true, false, 17, false));
		assert(fb_try_direct(true, n, false, true, false, 0, false) == (n != 0));
	}
}

/* The first valid direct frame ends the right to paint diagnostics. No
 * timing change, rejected page or busy fence is itself a handover. */
static void
test_boot_picture(void)
{
	volatile uint64_t word = 0;
	boot_picture_publish(&word, false);
	assert(word == 1);
	boot_picture_publish(&word, true);
	assert(word == 2);
	boot_picture_publish(&word, false);
	assert(word == 2);

	struct boot_picture p = {0};
	assert(boot_picture_reserved(0xf7000000, 0x200000000ULL));
	assert(boot_picture_reserved(0x80000000, 0x1c000000));
	assert(!boot_picture_reserved(0x80000000, 0x1c000001));
	assert(!boot_picture_reserved(0x9c000000, 0x1000));
	assert(!boot_picture_reserved(0x9c000000 + 4320 * 2400 - 1, 0x10000));
	assert(!boot_picture_reserved(0xf7000000, UINT64_MAX));
	assert(boot_picture_native(0x9c000000, 1080, 2400, 4320, 32, 0));
	assert(!boot_picture_native(0x19c000000ULL, 1080, 2400, 4320, 32, 0));
	assert(!boot_picture_native(0x9c000000, 1080, 2400, 4352, 32, 0));
	assert(!boot_picture_native(0x9c000000, 1080, 2400, 4320, 32, 1));
	assert(!boot_picture_native(0x9c000000, 1080, 2400, 4320, 16, 0));
	assert(!boot_picture_arm(&p, 0, true, true, true));
	assert(!boot_picture_arm(&p, 2, true, true, true));
	assert(!boot_picture_arm(&p, 1, false, true, true)); /* -v */
	assert(!boot_picture_arm(&p, 1, true, false, true));
	assert(!boot_picture_arm(&p, 1, true, true, false));
	assert(!boot_picture_due(&p, 200, 10) && !boot_picture_claim(&p, true));

	assert(boot_picture_arm(&p, 1, true, true, true));
	assert(!boot_picture_due(&p, 1, 10));
	assert(!boot_picture_due(&p, 10, 10));
	boot_picture_stage(&p, 3);
	assert(!boot_picture_due(&p, 11, 10));
	boot_picture_stage(&p, 101);
	assert(!boot_picture_due(&p, 20, 10));
	boot_picture_stage(&p, 101);
	boot_picture_stage(&p, 6);
	assert(!boot_picture_due(&p, 29, 10));
	assert(boot_picture_due(&p, 30, 10));
	assert(boot_picture_claim(&p, false));
	assert(!boot_picture_claim(&p, true)); /* interrupted writer cannot block panic */
	boot_picture_done(&p);
	assert(!boot_picture_due(&p, 50, 10) && !boot_picture_claim(&p, false));
	assert(boot_picture_claim(&p, true)); /* replaces the delay warning */
	boot_picture_done(&p);
	assert(!boot_picture_claim(&p, true));
	boot_picture_close(&p);
	assert(!boot_picture_owned(&p) && !boot_picture_busy(&p));

	struct boot_picture race = {0};
	assert(boot_picture_arm(&race, 1, true, true, true));
	assert(!fb_try_direct(false, 2, true, true, true, 0, false));
	assert(boot_picture_owned(&race) && boot_picture_claim(&race, false));
	assert(fb_try_direct(false, 2, true, true, true, 17, false));
	boot_picture_close(&race); /* completed, pinned first fence */
	assert(!boot_picture_owned(&race) && boot_picture_busy(&race));
	boot_picture_done(&race);
	assert(!boot_picture_busy(&race));
	assert(!boot_picture_claim(&race, true) && !boot_picture_claim(&race, false));

	struct boot_picture late = {0};
	assert(boot_picture_arm(&late, 1, true, true, true));
	assert(!boot_picture_due(&late, 1, 10) && boot_picture_due(&late, 11, 10));
	boot_picture_close(&late); /* first linear frame won, before timeout took the gate */
	assert(!boot_picture_claim(&late, false) && !boot_picture_claim(&late, true));

	static uint32_t frame[1080 * 2400];
	static unsigned char font[256 * 16];
	font['N' * 16] = 1;
	font['K' * 16] = 128;
	const unsigned first = 1600 * 1080 + 108;
	memset(frame, 0xa5, sizeof(frame));
	boot_picture_line(frame, font, false);
	assert(frame[first] == 0x00b0b0b0 && !frame[first + 3]);
	boot_picture_line(frame, font, true);
	assert(!frame[first] && frame[first + 21] == 0x00b0b0b0);
	for (unsigned y = 0; y < 2400; ++y) {
		for (unsigned x = 0; x < 1080; ++x) {
			bool banner = y >= 1600 && y < 1648 && x >= 108 && x < 972;
			assert((frame[y * 1080 + x] != 0xa5a5a5a5u) == banner);
		}
	}
}

static void
test_ubwc_flip(void)
{
	uint32_t vig[1024], before[1024], expected[1024];
	const uint32_t base = 0x9c000000, size = 0x9600438, m = 0xed404000;
	struct fb_ubwc s = {0};

	/* Firmware has non-zero values in both unused source and QoS words.
	 * Sentinels outside the write set must survive every transition too. */
	for (unsigned i = 0; i < 1024; ++i) vig[i] = 0xb0000000u + i;
	vig[0] = vig[3] = size;
	vig[2] = vig[4] = vig[0x40/4] = vig[0x70/4] = vig[0xb4/4] = 0;
	vig[0x170/4] = vig[0x138/4] = vig[0xa04/4] = 0;
	vig[0x14/4] = base;
	vig[0x24/4] = 4320;
	vig[0x30/4] = 0x237ff;
	vig[0x34/4] = 0x03020001;
	vig[0x38/4] = 0;
	memcpy(before, vig, sizeof(vig));
	if (fb_ubwc_allowed(0, true, true, 4, 0)) {
		assert(fb_ubwc_save(&s, vig) && fb_ubwc_stage(&s, m));
	}
	assert(!s.saved && !fb_ubwc_stage(&s, m) && !memcmp(before, vig, sizeof(vig)));

	/* Any of these mismatches vetoes the experiment without an MMIO write. */
	const unsigned bad[] = {0, 8, 0x0c, 0x10, 0x24, 0x30, 0x34, 0x38, 0x40, 0x70, 0xb4, 0x138, 0x170, 0xa04};
	for (unsigned i = 0; i < sizeof(bad)/sizeof(bad[0]); ++i) {
		vig[bad[i]/4] ^= 1;
		assert(!fb_ubwc_save(&s, vig) && !s.saved);
		vig[bad[i]/4] ^= 1;
		assert(!memcmp(before, vig, sizeof(vig)));
	}
	assert(fb_ubwc_save(&s, vig) && !fb_ubwc_save(&s, vig));
	assert(!fb_ubwc_stage(&s, (1ULL << 32) + m) && !s.dirty);
	assert(!memcmp(before, vig, sizeof(vig)));

	/* Expected transaction from DPU 6, independent of the implementation's
	 * register table. Only SRC0 and the final CTL flush belong to the caller. */
	memcpy(expected, before, sizeof(vig));
	expected[0x18/4] = expected[0x20/4] = 0;
	expected[0x1c/4] = m;
	expected[0x24/4] = 4352;
	expected[0x28/4] = 128;
	expected[0x30/4] = 0x800237ffu;
	expected[0x34/4] = 0x03010002u;
	expected[0x38/4] = 0x80000001u;
	expected[0x44/4] = 0x40000000u;
	expected[0x48/4] = 0x000c0087u;
	expected[0x60/4] = 0xffff;
	expected[0x64/4] = 0xff00;
	expected[0x6c/4] = 1;
	expected[0x74/4] = 0x44556677;
	expected[0x78/4] = 0x00112233;
	expected[0x134/4] = 15;
	for (unsigned i = 0x100; i <= 0x120; i += 0x10) {
		expected[i/4] = expected[i/4 + 1] = 0;
		expected[i/4 + 2] = size;
	}
	assert(fb_ubwc_stage(&s, m) && s.dirty && !s.timed);
	assert(!memcmp(expected, vig, sizeof(vig)));
	const uint32_t px = m + 77824;
	vig[0x14/4] = px;
	s.frame = 9;
	assert(!fb_ubwc_latched(&s, 10, px));
	s.timed = true;
	assert(!fb_ubwc_latched(&s, 9, px) && fb_ubwc_latched(&s, 10, px));
	assert(!fb_ubwc_latched(&s, 10, m));
	for (unsigned i = 0; i < FB_UBWC_FIELDS; ++i) {
		const unsigned reg = fb_ubwc_vig[i].offset / 4;
		vig[reg] ^= 1;
		assert(!fb_ubwc_latched(&s, 10, px));
		assert(!fb_ubwc_stage(&s, m + FB_ALIOTH_BIG_SLOT));
		vig[reg] ^= 1;
	}
	const uint32_t next = m + FB_ALIOTH_BIG_SLOT;
	assert(fb_ubwc_stage(&s, next) && !s.timed);
	vig[0x14/4] = expected[0x14/4] = next + 77824;
	expected[0x1c/4] = next;
	assert(!memcmp(expected, vig, sizeof(vig)));
	s.frame = ~0u;
	s.timed = true;
	assert(fb_ubwc_latched(&s, 0, next + 77824));
	vig[0x138/4] = 4;
	assert(!fb_ubwc_latched(&s, 0, next + 77824) && !fb_ubwc_stage(&s, m));
	/* A failed read-back still permits complete linear recovery. A sticky
	 * error must remain observable. This path never clears the error. */
	vig[0x30/4] ^= 1;
	assert(fb_ubwc_stage(&s, 0) && s.dirty && !s.timed);
	vig[0x14/4] = base;
	s.frame = 1;
	s.timed = true;
	assert(fb_ubwc_latched(&s, 2, base) && fb_ubwc_error(&s) == 4);
	vig[0x138/4] = 0;
	assert(!memcmp(before, vig, sizeof(vig)));
}

/* A GPU submit or SwapWait can accept during the final delay. The
 * presenter then sees no pending flip and must neither stop nor retire twice. */
static void
test_flip_timeout(void)
{
	for (unsigned i = 0; i < FB_FLIP_POLLS; i++) {
		assert(fb_flip_check(true, false, i) == FB_FLIP_WAIT);
	}
	assert(fb_flip_check(true, true, 0) == FB_FLIP_ACCEPT);
	assert(fb_flip_check(false, false, FB_FLIP_POLLS) == FB_FLIP_IDLE);
	assert(fb_flip_check(true, true, FB_FLIP_POLLS) == FB_FLIP_ACCEPT);
	assert(fb_flip_check(true, false, FB_FLIP_POLLS) == FB_FLIP_TIMEOUT);
	/* Timeout has disabled further polls even if the registers now match. */
	assert(fb_flip_check(false, true, 0) == FB_FLIP_IDLE);
}

#include "../drivers/iokit/MiniIOHealth.h"
static unsigned
test_sample(struct fb_health *h, uint32_t *top, uint32_t *intf, uint32_t *lm, uint32_t f,
    struct fb_health_key k, bool quiet)
{
	intf[0xac/4] = f;
	return fb_health_sample(h,top,intf,lm,f,k,quiet);
}
/* DPU 6, INTF1. An unrelated pending bit must never be acknowledged. */
static void
test_health(void)
{
	uint32_t top[1024] = {0}, intf[512] = {0}, lm[1024] = {0};
	const uint32_t ur = 1u << 26, vs = 1u << 27;
	const uint32_t enabled = 0x80000301u;
	const uint32_t ih = enabled | (1u<<24);
	top[0x14/4] = vs | ur;
	struct fb_health h = {0};
	struct fb_health_key k = {1, 7, 5, 4, 9};
	assert(!test_sample(&h, top, intf, lm, 1, k, true));
	assert(top[0x18/4] == ur && h.previous == 1 && h.under == 0 && h.unavailable == 1);
	top[6] = 0;
	assert(!test_sample(&h, top, intf, lm, 1, k, true) && !top[6]);
	assert(test_sample(&h, top, intf, lm, 2, k, true) == FB_HEALTH_UNDER);
	assert(top[6] == ur && h.under == 1);
	assert(h.top_or == (vs | ur));
	top[6] = 0;
	top[5] = vs;
	intf[0x180/4] = ih;
	lm[0x310/4] = enabled;
	intf[0x184/4] = 0;
	for (unsigned i = 3; i < 6; i++) {
		lm[0x314/4] = i;
		assert(!test_sample(&h, top, intf, lm, i, k, true));
	}
	assert(h.source == 1 && h.compared == 1 && h.changed == 0 && top[6] == 0);
	intf[0x184/4] = 7;
	assert(test_sample(&h, top, intf, lm, 6, k, true) == FB_HEALTH_CHANGE);
	assert(h.compared == 2 && h.changed == 1);
	for (unsigned i = 7; i <= 13; i++) {
		if (i == 7) k.latch++;
		if (i == 8) k.writer++;
		if (i == 9) k.seed++;
		if (i == 10) k.sid++;
		if (i == 11) k.swap++;
		intf[0x184/4]++;
		assert(!test_sample(&h, top, intf, lm, i, k, i < 12));
		assert(h.consecutive == (i < 12 ? 1u : 0u));
	}
	assert(h.compared == 2 && !top[6]);
	intf[0x180/4] = ih & ~(1u<<9);
	for (unsigned i = 14; i <= 16; i++)
		assert(!test_sample(&h, top, intf, lm, i, k, true));
	assert(h.source == 2 && h.compared == 3);
	lm[0x314/4]++;
	assert(test_sample(&h, top, intf, lm, 17, k, true) == FB_HEALTH_CHANGE);
	lm[0x310/4] = enabled + 1; /* two-frame CRC */
	assert(!test_sample(&h, top, intf, lm, 20, k, true));
	assert(h.missed == 2 && h.source == 0 && h.changed == 2 && h.unavailable == 3);
	assert(!fb_health_misr(ih & ~(1u<<31),true) && !fb_health_misr(enabled,true));
	assert(!fb_health_misr(ih & ~(1u<<8),true) && !fb_health_misr(ih | 1024,true));
	assert(!fb_health_misr(0xffffffff,true));
	assert(top[5] == vs && !top[6] && intf[0x180/4] == (ih & ~(1u<<9)) && lm[0x310/4] == enabled+1);
	intf[0xac/4] = 22;
	assert(!fb_health_sample(&h,top,intf,lm,21,k,true) && h.raced == 1);
	h.frame = ~0u;
	assert(!test_sample(&h,top,intf,lm,0,k,true) && h.missed == 2);
	top[5] = ~0u;
	assert(!test_sample(&h,top,intf,lm,1,k,true) && !top[6] && h.invalid == 1);
	assert(h.top_or == (vs | ur));
	h.active = false; /* after dark: do not date a pending error */
	top[5] = ur;
	assert(!test_sample(&h,top,intf,lm,455,k,true) && h.previous == 2 && h.under == 1);
}

static void
test_link(void)
{
	uint32_t d[256] = {0}, old[256];
	struct fb_link t = {0};
	struct fb_link_window *w = &t.w;
	const uint32_t period = 8248;
	d[0x0c/4] = 0x33330301u; /* normal FIFO flags */
	d[0x68/4] = 0x10;
	d[0xb8/4] = 123;
	d[0xbc/4] = 456;
	assert(!fb_link_errors(&t,d,2) && w->reads == 1 && !w->errors);
	assert(w->lp == 123 && w->hs == 456);
	d[0x0c/4] = 0xfffffffe;
	d[0x68/4] = 0xfffffff0;
	d[0xc0/4] = 0x111f;
	d[0xb4/4] = 0x111ff;
	d[0x120/4] = 0x12345;
	memcpy(old,d,sizeof(d));
	assert(fb_link_errors(&t,d,0x80000004u));
	assert(!fb_link_errors(&t,d,4) && w->errors == 2 && w->reads == 3);
	assert(w->fifo == 0xcccc0480u && w->ack == 0x01938000u && w->timeout == 0x111 &&
	    w->phy == 0x11111 && w->clk == 0x10000 && w->conflict == 0x80000000u);
	assert(!t.prior);
	struct fb_link sticky = {0};
	assert(fb_link_errors(&sticky,d,4) && sticky.prior);
	assert(!memcmp(old,d,sizeof(d))); /* ACK is shared. No DSI writes. */
	fb_link_close(&t);
	assert(t.bad_windows == 1 && t.windows == 1);
	memset(w,0,sizeof(*w));
	memset(d,0,sizeof(d));
	assert(!fb_link_errors(&t,d,0));
	/* DMA busy alone is a brightness command, not a frame. Three
	 * transfers with idle on both sides, duration 4.8 / 7 / 6 ms. */
	unsigned widths[] = {4800,7000,6000};
	for (unsigned i=0; i<3; ++i) {
		uint64_t at = 1000 + period*i;
		assert(!fb_link_tick(&t,at,period,2200,2400,2));
		for (unsigned j=0; j<widths[i]; j+=200)
			assert(!fb_link_tick(&t,at+200+j,period,j/4,1+j/3,4));
		for (unsigned j=widths[i]; j+200 < period; j+=200)
			assert(!fb_link_tick(&t,at+200+j,period,1800,2400,0));
	}
	assert(w->te == 3 && w->wr == 3 && w->mdp.n == 3 && w->pp.n == 3);
	assert(w->mdp.min == 4800 && w->mdp.max == 7000 && fb_link_median(&w->mdp) == 6000);
	assert(w->mdp.uncertainty == 250 && !w->cross && !w->restart && !w->mdp.over);
	fb_link_close(&t);
	assert(t.windows==2 && t.bad_windows==1);
	/* A second write pointer reset and TE edge inside a sampled busy
	 * interval. Count the ambiguous burst, never a fake double time. */
	t.valid=false;
	fb_link_tick(&t,30000,period,2000,2400,0);
	for (unsigned j=0; j<8; j++) fb_link_tick(&t,31000+j*1000,period,100+j*260,100+j*300,4);
	fb_link_tick(&t,39000,period,0,100,4);
	fb_link_tick(&t,40000,period,200,2400,0);
	assert(w->cross==1 && w->restart==1 && w->mdp.n==3 && w->pp.n==3);
	/* Overrun with no next start, then no TE for >2 periods. */
	t.valid=false;
	fb_link_tick(&t,41000,period,2000,2400,0);
	for(unsigned j=0;j<10;j++) fb_link_tick(&t,42000+j*1000,period,0,100,4);
	for(unsigned j=0;j<12;j++) fb_link_tick(&t,52000+j*1000,period,0,2400,0);
	assert(w->mdp.n==4 && w->mdp.over==1 && w->late==1);
	/* Drop partial measurements across descheduling, sleep, bad reads. */
	fb_link_tick(&t,64000,period,0,100,4);
	fb_link_tick(&t,85000,period,0,2400,0);
	assert(w->gaps==1 && w->mdp.n==4 && w->late==1);
	fb_link_tick(&t,85200,period,0,2400,~0u);
	assert(!t.valid && w->invalid==1);
	t.valid=false;
	fb_link_tick(&t,98000,period,100,1234,4);
	fb_link_tick(&t,98200,period,120,2400,0);
	assert(w->mdp.n==4 && w->pp.n==4);
	/* Sample skew alone can put the lower bound either side of TE. */
	struct fb_link_edge e = {100,200,true};
	assert(!fb_link_pulse(&w->mdp,&e,8600,8460,period,true,false,false));
	assert(w->mdp.over==1 && w->mdp.near==1);
}

#include "../drivers/iokit/MiniIOBlack.h"

static uint64_t viewfinder[2400u * 4352 / 8];
static void
test_black(void)
{
	/* Index, address, alpha and pitch each change the result. */
	struct fb_black_frame f = {0};
	struct fb_black b = {0};
	struct fb_black_event e;
	assert(fb_black_enable(1, true, 1080, 2400));
	assert(!fb_black_enable(0, true, 1080, 2400) && !fb_black_enable(2, true, 1080, 2400));
	assert(!fb_black_enable(1, false, 1080, 2400) && !fb_black_enable(1, true, 1125, 2436));
	assert(!fb_black_enable(1, true, 1080, 2399));
	assert(!fb_black_map(&f, NULL, 4352, sizeof(viewfinder), 0));
	assert(!fb_black_map(&f, viewfinder, 4352, sizeof(viewfinder)-1, 0));
	assert(!fb_black_map(&f, viewfinder, 4344, sizeof(viewfinder), 0));
	assert(!fb_black_map(&f, (const char *)viewfinder+1, 4320, sizeof(viewfinder), 0));
	assert(!fb_black_map(&f, viewfinder, 4352, sizeof(viewfinder), 5));
	for (unsigned pitch = 4320; pitch <= 4352; pitch += 32) {
		memset(viewfinder, 0, sizeof(viewfinder));
		for (unsigned r = 0; r < 28; r++)
			for (unsigned c = 0; c < 24; c++) {
				/* Put a nonblack point only at each cell centre.
				 * First 9, middle and last are black, alpha varies. */
				unsigned x = 22 + c * 45, y = 482 + (r * 1286 + 643) / 28;
				uint32_t px = 1u << ((c % 3) * 8);
				if ((!r && c < 9) || (r == 14 && c == 8) || (r == 27 && c == 23))
					px = (r+c) << 24;
				memcpy((char *)viewfinder + pitch*y + 4*x, &px, 4);
			}
		assert(fb_black_map(&f, viewfinder, pitch, sizeof(viewfinder), 0));
		assert(f.black == 11 && f.row[0] == 511 && f.row[14] == 256 && f.row[27] == 0x800000);
		for (unsigned i = 1; i < 27; i++) if (i != 14) assert(!f.row[i]);
	}
	memset(viewfinder, 0, sizeof(viewfinder));
	for (unsigned i = 0; i < 5; i++) {
		assert(fb_black_map(&f, viewfinder, 4352, sizeof(viewfinder), i));
		assert(f.black == (672u >> i));
	}
	assert(fb_black_stable(17, 17, 23, 23, 0, 0));
	assert(!fb_black_stable(17, 18, 23, 23, 0, 0));
	assert(!fb_black_stable(17, 17, 23, 24, 0, 0));
	assert(!fb_black_stable(17, 17, 23, 23, 0, 1));
	assert(!fb_black_stable(17, 17, 23, 23, 1, 0));
	uint64_t now = 21000000;
#define LATCH(n, kind, us) do { \
		f.black = (n); now += 8244; \
		fb_black_record(&b, &e, &f, (kind), now, (us)); \
	} while (0)
	LATCH(9, FB_BLACK_OK, 15); /* no previous known zero */
	LATCH(0, FB_BLACK_OK, 11);
	LATCH(8, FB_BLACK_OK, 7);
	LATCH(21, FB_BLACK_OK, 10); /* eight to 21 is not a flash from zero */
	LATCH(0, FB_BLACK_OK, 13);
	assert(!b.events && b.w.zero == 2 && b.w.low == 2 && b.w.high == 1);
	assert(b.w.min == 7 && b.w.max == 15 && fb_black_mid(&b.w) == 11);
	LATCH(9, FB_BLACK_OK, 10);
	assert(e.start == 1 && !e.end && b.events == 1);
	memset(&b.w, 0, sizeof(b.w)); /* across the five-second boundary */
	LATCH(0, FB_BLACK_OK, 10);
	assert(e.end == 1 && e.whole == 1 && e.stood == 8244);
	LATCH(20, FB_BLACK_OK, 10);
	assert(e.start == 2);
	LATCH(3, FB_BLACK_OK, 10);
	assert(e.end == 2 && e.whole == 0 && b.w.back == 1);
	LATCH(0, FB_BLACK_OK, 10);
	LATCH(58, FB_BLACK_RACE, 13);
	LATCH(12, FB_BLACK_OK, 10);
	assert(!e.start && b.w.race == 1 && b.w.high == 0);
	LATCH(0, FB_BLACK_OK, 10);
	LATCH(21, FB_BLACK_OK, 10);
	LATCH(0, FB_BLACK_UBWC, 0);
	assert(e.end == 3 && e.whole == -1 && e.layout && b.w.skip == 1);
	unsigned reads = b.w.n;
	LATCH(0, FB_BLACK_BUSY, 0);
	assert(b.w.n == reads && b.w.race == 2);
	LATCH(0, FB_BLACK_UBWC, 0);
	assert(!e.layout && b.w.skip == 2);
	LATCH(9, FB_BLACK_OK, 10);
	assert(!e.start);
	for (unsigned i = 4; i <= 23; i++) {
		LATCH(0, FB_BLACK_OK, 10);
		LATCH(9, FB_BLACK_OK, 10);
		assert(e.start == (i <= 20 ? i : 0));
	}
	assert(b.events == 23);
	LATCH(0, FB_BLACK_OK, 300);
	assert(!e.end && b.step == 0);
	for (unsigned i = 1; i <= 5; ++i) {
		LATCH(0, FB_BLACK_OK, 301);
		assert(b.step == (i < 5 ? i : 4));
	}
	assert(b.w.max == 301);
	for (unsigned i = 0; i < 810; i++) LATCH(1, FB_BLACK_OK, 9);
	assert(b.w.lost && fb_black_mid(&b.w) == 9);
#undef LATCH
	puts("alioth_flip: linear BGRA grid, alpha, thresholds, races, next latch, detail cap and budget");
}

int
main(void)
{
	test_black();
	test_health();
	test_link();
	test_flip_timeout();
	test_ubwc_first_frame();
	test_ubwc_auto();
	test_ubwc_slot();
	test_boot_picture();
	test_ubwc_flip();
	test_phase();
	test_lock_60hz();
	test_lock_dark_and_wake();
	test_lock_panel_rollback();
	test_lock_swap_grace();
	test_color_requests();
	test_swap_wait();
	test_rotation();
	test_planes();
	test_hwc_claim();
	test_hwc_offer();
	test_hwc_latch();
	test_pulse();
	test_swap_guard();
	uint32_t issued = 0;
	assert(!fb_time_take(0, 10, &issued, 1) && !fb_time_take(411, 410999999, &issued, 1));
	assert(!fb_time_take(86401, 86401000000ull, &issued, 1) && issued == 0);
	assert(fb_time_take(411, 411000000, &issued, 2) && fb_time_take(411, 414999999, &issued, 2));
	assert(!fb_time_take(411, 414999999, &issued, 2) && issued == 2);
	assert(!fb_time_take(411, 415000000, &issued, 3) && issued == 2);
	test_swap_pair_lines();
	test_loader_pool();
	test_native();
	test_route();
	test_boot();
	test_dma();
	puts("alioth_flip_test: ok");
	return 0;
}
