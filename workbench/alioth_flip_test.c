/* Host checks for the flip and scanout guards. No hardware registers are mapped. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../drivers/board/board.h"
#include "../drivers/iokit/MiniIOMobileFramebuffer.h"

static const struct hakios_board k40 = {
	.name = "alioth",
	.soc = "sm8250",
	.features = HAKIOS_HAS_DISPLAY_SCAN,
	.display = { .intf = 0x0ae6b800, .scanout_pipe = 0x0ae05000, .ctl0 = 0x0ae02000,
	             .scanout_flush_bit = 0, .flip_region = 0x2300000 },
	.backlight = { .type = HAKIOS_BACKLIGHT_DCS, .dsi = 0x0ae94000 },
};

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
	assert(fb_alioth_frame(last, 828, 1792, 3328, bgra, 0, bytes));
	assert(!fb_alioth_frame(last + 64, 828, 1792, 3328, bgra, 0, bytes));
	assert(!fb_alioth_frame(last, 828, 1792, 3328, bgra, 0, bytes - 1));
	assert(!fb_alioth_frame(last, 828, 1792, 3328, bgra, 64, bytes + 64));
	assert(!fb_alioth_frame(last, 828, 1792, 3328, 0, 0, bytes));
	assert(!fb_alioth_frame(last, 828, 1792, 3312, bgra, 0, bytes));
	assert(!fb_alioth_frame(last, 829, 1792, 3328, bgra, 0, bytes));
	assert(!fb_alioth_frame(last, 828, 1791, 3328, bgra, 0, bytes));
}

static void
test_loader_pool(void)
{
#define PREFIX "debug=0x8 lowdma=0xe8000000 lowdma_mb=128 "
#define CLIENTS "wifi=0 sound=0 adsp=0"
#define ALLOWED(s) fb_alioth_pool_ok((s), 0xf4000000, 10u << 20)
	assert(ALLOWED(PREFIX CLIENTS));
	assert(ALLOWED(PREFIX "abc=1 sound=0  adsp=0\twifi=0 wifi_verbose=1"));
	assert(!ALLOWED(NULL) && !ALLOWED("") && !ALLOWED(CLIENTS));
	assert(!ALLOWED("x " PREFIX CLIENTS));
	assert(!ALLOWED("debug=0x8 lowdma=0xe8000000 lowdma_mb=64 " CLIENTS));
	assert(!ALLOWED("debug=0x8 lowdma=0xe0000000 lowdma_mb=128 " CLIENTS));
	assert(!ALLOWED(PREFIX CLIENTS " lowdma_mb=128"));
	assert(!ALLOWED(PREFIX "sound=0 adsp=0"));
	assert(!ALLOWED(PREFIX "wifi=0 sound=1 adsp=0"));
	assert(!ALLOWED(PREFIX "wifi=0 sound=0 adsp=1"));
	assert(!ALLOWED(PREFIX CLIENTS " wifi=1"));
	assert(!ALLOWED(PREFIX CLIENTS " adsp"));
	assert(!ALLOWED(PREFIX CLIENTS " sound=0"));
	assert(!fb_alioth_pool_ok(PREFIX CLIENTS, 0xe8000000, FB_ALIOTH_COPY_SIZE));
	assert(!fb_alioth_pool_ok(PREFIX CLIENTS, 0xf0000000, FB_ALIOTH_COPY_SIZE));
	assert(!fb_alioth_pool_ok(PREFIX CLIENTS, 0xf2000000, FB_ALIOTH_COPY_SIZE));
	assert(!fb_alioth_pool_ok(PREFIX CLIENTS, 0xf6000000, FB_ALIOTH_COPY_SIZE));
	assert(!fb_alioth_pool_ok(PREFIX CLIENTS, 0xf4000000, FB_ALIOTH_COPY_SIZE + 1));
	assert(FB_ALIOTH_POOL_BASE + FB_ALIOTH_COPY_SIZE + 4 * FB_ALIOTH_SLOT_SIZE == FB_ALIOTH_POOL_END);
	assert(!fb_alioth_pool_limit(true, 0) && !fb_alioth_pool_limit(false, ~0ULL));
	assert(fb_alioth_pool_limit(false, 10u << 20) == 0xee800000);
	assert(fb_alioth_pool_limit(true, 10u << 20) == 0xf0000000);
	for (unsigned slot = 0; slot < 4; slot++) {
		uint64_t at = 0xee800000ULL + slot * FB_ALIOTH_SLOT_SIZE;
		assert(at >= FB_ALIOTH_POOL_BASE + FB_ALIOTH_COPY_SIZE && (at & 16383) == 0);
		assert(at + FB_ALIOTH_SLOT_SIZE <= fb_alioth_pool_limit(true, FB_ALIOTH_COPY_SIZE));
		assert(fb_alioth_frame(at + 16384, 828, 1792, 3328, 0x42475241, 0, FB_ALIOTH_SLOT_SIZE - 16384));
	}
#undef ALLOWED
#undef CLIENTS
#undef PREFIX
}

int
main(void)
{
	test_loader_pool();
	test_route();
	test_boot();
	test_dma();
	puts("alioth_flip_test: ok");
	return 0;
}
