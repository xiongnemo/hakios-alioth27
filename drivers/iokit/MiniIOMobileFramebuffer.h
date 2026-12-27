/*
 * Selecting the display path and checking the bytes the display controller may read.
 * Included after board.h by the framebuffer and by workbench/alioth_flip_test.c.
 */
#ifndef HAKIOS_MINI_IO_MOBILE_FRAMEBUFFER_H
#define HAKIOS_MINI_IO_MOBILE_FRAMEBUFFER_H

struct fb_flush {
	uint32_t pipe;          /* the bit to wait for in CTL_FLUSH */
	uint32_t intf;          /* CTL_INTF_FLUSH, zero when this register must not be touched */
	uint32_t trigger;       /* CTL_FLUSH */
	bool alioth;
};

/* DPU 6 on alioth uses the command panel's auto-refresh. Only the VIG0 flush bit is written.
 * Deriving an interface index as for DPU 7 would give 55 for this board's INTF1. */
static inline bool
fb_flush_for_board(const struct hakios_board * board, uint32_t mode, struct fb_flush * flush)
{
	if (board == NULL || board->name == NULL || board->display.scanout_pipe == 0 || board->display.ctl0 == 0 ||
	    board->display.flip_region == 0 || board->display.scanout_flush_bit >= 32) {
		return false;
	}
	flush->alioth = strcmp(board->name, "alioth") == 0;
	flush->pipe = 1u << board->display.scanout_flush_bit;
	if (flush->alioth) {
		if ((mode != 1 && mode != 2) || board->soc == NULL || strcmp(board->soc, "sm8250") != 0 ||
		    !(board->features & HAKIOS_HAS_DISPLAY_SCAN) || board->backlight.type != HAKIOS_BACKLIGHT_DCS ||
		    board->backlight.video_mode || board->backlight.dsi != 0x0ae94000 || board->display.intf != 0x0ae6b800 ||
		    board->display.scanout_pipe != 0x0ae05000 || board->display.ctl0 != 0x0ae02000 ||
		    board->display.flip_region != 0x2300000 || flush->pipe != 1) {
			return false;
		}
		flush->intf = 0;
		flush->trigger = flush->pipe;
	} else {
		/* DPU 7: interfaces 0x1000 apart from 0x34000 in the display block. */
		const uint32_t offset = board->display.intf & 0xfffff;
		const uint32_t index = offset >= 0x34000 ? (offset - 0x34000) >> 12 : 1;

		if (index >= 32) {
			return false;
		}
		flush->intf = 1u << index;
		flush->trigger = flush->pipe | (1u << 31);
	}
	return true;
}

static inline bool
fb_alioth_boot(uint64_t base, uint32_t width, uint32_t height, uint32_t stride, uint32_t hz)
{
	return base == 0x9c000000 && width == 1080 && height == 2400 && stride == 4320 && hz == 60;
}

static inline bool
fb_alioth_source(uint32_t src, uint32_t xy, uint32_t stride, uint32_t dst, uint32_t scaler, uint32_t layer, uint32_t pending)
{
	const uint32_t panel = (2400u << 16) | 1080u;
	return src == panel && xy == 0 && (stride & 0xffff) == 4320 && dst == panel &&
	    (scaler & 1u) == 0 && (layer & 7u) != 0 && (pending & 1u) == 0;
}

/* Only kernel allocations in the 32-bit part of XNU's RAM. No second frame is assumed accessible in
 * the firmware reservation. Use subtraction so an untrusted address cannot wrap past the limit. */
static inline bool
fb_alioth_dma(uint64_t phys, uint64_t bytes)
{
	return phys >= 0xc0000000ULL && phys < 0x100000000ULL && (phys & 63) == 0 &&
	    bytes != 0 && bytes <= 0x100000000ULL - phys;
}

/* The alioth test loader claims 128 MiB from EFI below the payload. The XNU
 * window follows the 64 MiB payload (boot/src/conventions.h). Accept only the loader prefix,
 * never a physical address supplied by the payload. Retain the first 94 MiB.
 * The last 34 MiB can hold a 10 MiB copy and four 6 MiB compositor buffers. */
#define FB_ALIOTH_POOL_BASE    0xede00000ULL
#define FB_ALIOTH_POOL_END     0xf0000000ULL
#define FB_ALIOTH_XNU_BASE     (FB_ALIOTH_POOL_END + 0x04000000ULL)
#define FB_ALIOTH_COPY_SIZE    (10u << 20)
#define FB_ALIOTH_SLOT_SIZE    (6u << 20)

/* Only expose the tail to the compositor in a direct scanout run. The first
 * copy uses the same bytes in both modes. Nothing overlaps the XNU window. */
static inline uint64_t
fb_alioth_pool_limit(bool direct, uint64_t copy)
{
	if (copy != FB_ALIOTH_COPY_SIZE) {
		return 0;
	}
	const uint64_t tail = FB_ALIOTH_POOL_BASE + copy;
	if (!direct) {
		return tail;
	}
	return FB_ALIOTH_POOL_END - tail == 4 * FB_ALIOTH_SLOT_SIZE ? FB_ALIOTH_POOL_END : 0;
}

/* Disjoint half-open physical ranges in the 32-bit part of RAM. Do not
 * mistake the radio's or the audio DSP's device addresses for physical RAM. */
static inline bool
fb_alioth_separate(uint64_t end, uint64_t start, uint64_t size)
{
	return start && start < 0x100000000ULL && size && size <= 0x100000000ULL - start &&
	    (start >= end || start + size <= FB_ALIOTH_POOL_BASE);
}

/* The parts that can use fixed physical memory are checked even if their
 * drivers start later. The QCA6390 uses lx_os_radio_memory (kernel pages
 * mapped into the radio's SMMU), and sound uses kmem_alloc. The page walk
 * in aliothPool excludes those allocations, including future ones. */
static inline bool
fb_alioth_pool_ok(const struct hakios_board *b, const char *args, uint64_t base, uint64_t length,
    bool direct, uint64_t zap, uint32_t zap_size)
{
	static const char prefix[] = "debug=0x8 lowdma=0xe8000000 lowdma_mb=128 ";
	const uint64_t end = fb_alioth_pool_limit(direct, length);
	if (base != FB_ALIOTH_XNU_BASE || !end || !args || strncmp(args, prefix, sizeof(prefix) - 1) != 0 ||
	    !b || !b->name || strcmp(b->name, "alioth") || !b->soc || strcmp(b->soc, "sm8250")) {
		return false;
	}
	/* Accept only the loader's single reservation, never a second handoff
	 * appended by the payload. Client on/off switches do not own memory. */
	for (const char *c = args + sizeof(prefix) - 1; *c;) {
		if (!strncmp(c, "lowdma", 6)) {
			return false;
		}
		while (*c && *c != ' ' && *c != '\t') {
			c++;
		}
		if (*c) {
			c++;
		}
	}
	if ((b->features & HAKIOS_HAS_WIFI_WCN6750) ||
	    ((b->features & HAKIOS_HAS_WIFI_QCA6390) && b->wifi.radio_model != 2)) {
		return false;
	}
	return fb_alioth_dma(FB_ALIOTH_POOL_BASE, end - FB_ALIOTH_POOL_BASE) &&
	    fb_alioth_separate(end, b->ipc.smem, b->ipc.smem_size) &&
	    fb_alioth_separate(end, b->rpmh.cmd_db, b->rpmh.cmd_db_size) &&
	    fb_alioth_separate(end, zap, zap_size) &&
	    (!(b->features & HAKIOS_HAS_ADSP) || fb_alioth_separate(end, b->adsp.memory, b->adsp.memory_size)) &&
	    (!(b->features & HAKIOS_HAS_SLPI) || fb_alioth_separate(end, b->slpi.memory, b->slpi.memory_size)) &&
	    ((!b->wifi.dsp_memory && !b->wifi.dsp_memory_size) ||
	    fb_alioth_separate(end, b->wifi.dsp_memory, b->wifi.dsp_memory_size));
}

/* The compositor's single layer observed on this port. Other sizes, formats and layouts use the copy. */
static inline bool
fb_alioth_frame(uint64_t address, uint32_t width, uint32_t height, uint32_t stride, uint32_t format,
    uint32_t offset, uint32_t allocation)
{
	const uint64_t bytes = (uint64_t) height * stride;
	return width == 828 && height == 1792 && stride == 3328 && format == 0x42475241u /* BGRA */ &&
	    offset == 0 && bytes <= allocation && fb_alioth_dma(address, bytes);
}

#endif
