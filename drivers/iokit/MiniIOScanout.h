/*
 * Layout shared by the K40 framebuffer and IOSurface. The loader claims 128 MiB
 * at 0xe8000000. Only its tail belongs to the display. The alternate firmware
 * frame is always 10 MiB. Four equal scanout slots follow, each with its own
 * IOSurface header page. Never take a second frame from the firmware's RAM.
 */
#ifndef HAKIOS_MINI_IO_SCANOUT_H
#define HAKIOS_MINI_IO_SCANOUT_H

#define FB_ALIOTH_POOL_END       0xf0000000ULL
#define FB_ALIOTH_XNU_BASE       (FB_ALIOTH_POOL_END + 0x04000000ULL)
#define FB_ALIOTH_COPY_SIZE      (10u << 20)
#define FB_ALIOTH_SLOT_SIZE      (6u << 20)
#define FB_ALIOTH_BIG_SLOT       (11u << 20)
#define FB_ALIOTH_SLOTS          4u
#define FB_ALIOTH_POOL_BASE      (FB_ALIOTH_POOL_END - FB_ALIOTH_COPY_SIZE - FB_ALIOTH_SLOTS * FB_ALIOTH_SLOT_SIZE)
#define FB_ALIOTH_BIG_BASE       (FB_ALIOTH_POOL_END - FB_ALIOTH_COPY_SIZE - FB_ALIOTH_SLOTS * FB_ALIOTH_BIG_SLOT)

/* A zero stride asks only which slot fits the geometry. Frame validation must
 * require an actual row. Both 64- and 256-byte alignment occur on this port. */
static inline uint32_t
fb_alioth_slot(uint32_t enabled, uint32_t width, uint32_t height, uint32_t stride)
{
	if (width == 828 && height == 1792 && (!stride || stride == 3328)) {
		return FB_ALIOTH_SLOT_SIZE;
	}
	if (enabled == 1 && ((width == 1080 && height == 2400 && (!stride || stride == 4352)) ||
	    (width == 1125 && height == 2436 && (!stride || stride == 4544 || stride == 4608)))) {
		return FB_ALIOTH_BIG_SLOT;
	}
	return 0;
}

/* Zero slots means copying only, at the old address. Reject arbitrary sizes. */
static inline uint64_t
fb_alioth_pool_base(uint32_t slot)
{
	return slot == 0 || slot == FB_ALIOTH_SLOT_SIZE ? FB_ALIOTH_POOL_BASE :
	    slot == FB_ALIOTH_BIG_SLOT ? FB_ALIOTH_BIG_BASE : 0;
}

static inline uint64_t
fb_alioth_pool_limit(uint32_t slot, uint64_t copy)
{
	const uint64_t first = fb_alioth_pool_base(slot);
	if (!first || copy != FB_ALIOTH_COPY_SIZE) {
		return 0;
	}
	const uint64_t tail = first + copy;
	if (!slot) {
		return tail;
	}
	return FB_ALIOTH_POOL_END - tail == FB_ALIOTH_SLOTS * slot ? FB_ALIOTH_POOL_END : 0;
}

/* Same 256-byte pitch bound, header and 64 KiB spare as the system allocator.
 * Limit the arithmetic to a listed size before doing any multiplications. */
static inline bool
fb_alioth_pieces(uint32_t width, uint32_t height, uint64_t phys, uint64_t length, uint64_t spacing,
    uint64_t bytes, uint32_t page)
{
	const uint32_t slot = fb_alioth_slot(1, width, height, 0);
	return slot && (page == 16384 || page == 4096) && spacing == slot &&
	    phys == fb_alioth_pool_base(slot) + FB_ALIOTH_COPY_SIZE && length == FB_ALIOTH_SLOTS * spacing &&
	    phys + length == FB_ALIOTH_POOL_END && !(phys % page) && !(spacing % page) &&
	    bytes >= page + ((width * 4 + 255u) & ~255u) * height + 65536u && !(bytes % page) && bytes <= spacing;
}

/* Private scanout ABI v1. The shared state page stays CPU accessible.
 * Only a layout-aware GPU client can import the following two regions.
 * No tail-page aliasing: both the flag plane and payload are real RAM. */
#define FB_SCAN_CAP_V1       0x55425731u
#define FB_SCAN_PLANES_V1    0x80000000u
#define FB_SCAN_HEADER       16384u
#define FB_SCAN_FLAGS        (128u * 608u)
#define FB_SCAN_BODY         (4352u * 2400u)
#define FB_SCAN_GPU          ((FB_SCAN_FLAGS + FB_SCAN_BODY + FB_SCAN_HEADER - 1u) & ~(FB_SCAN_HEADER - 1u))
#define FB_SCAN_MAPPING      (FB_SCAN_HEADER + FB_SCAN_GPU)

/* Automatic mode is negotiated before the first display allocation.
 * The GPU connection holds a reference to its task. Never infer a match
 * from a process name, a recycled pid or a later surface import. The
 * scanout lock serializes registration, disconnection and allocation. */
struct fb_scan_gate {
	const void *client, *task;
	bool ready, linear;
};

static inline bool
fb_scan_register(struct fb_scan_gate *g, const void *client, const void *task, uint32_t abi)
{
	if (!g->ready || g->linear || !client || !task || abi != FB_SCAN_CAP_V1 ||
	    (g->client && (g->client != client || g->task != task))) return false;
	g->client = client;
	g->task = task;
	return true;
}

static inline void
fb_scan_unregister(struct fb_scan_gate *g, const void *client)
{
	if (g->client == client) g->client = g->task = NULL;
}

static inline bool
fb_scan_authorized(struct fb_scan_gate *g, const void *task)
{
	if (g->ready && !g->linear && g->client && task && g->task == task) return true;
	/* A late hello cannot turn an existing linear pool into GPU-only slots. */
	g->linear = true;
	return false;
}

static inline bool
fb_scan_v1_compatible(uint32_t format, uint32_t width, uint32_t height, uint32_t row,
    uint32_t offset, uint32_t size, uint32_t page)
{
	return format == 0x42475241u && width == 1080 && height == 2400 && row == 4352 &&
	    offset == 0 && size >= FB_SCAN_BODY && size <= FB_SCAN_GPU && page == FB_SCAN_HEADER;
}

static inline bool
fb_scan_import_ok(uint32_t handle, uint64_t bytes, uint32_t page)
{
	return (handle == FB_SCAN_CAP_V1 || handle == 0xffffffffu /* describe */) &&
	    page == FB_SCAN_HEADER && bytes == FB_SCAN_MAPPING;
}

static inline uint64_t
fb_scan_user_base(bool known, bool compressed, uint64_t linear)
{
	return known ? ~0ULL : compressed ? 0 : linear;
}

/* The display and CPU write locks live under different mutexes.
 * Publish intent before observing the other side in one total order.
 * A write lock permanently excludes this IOSurface from the experiment.
 * Like IOSurfaceLock itself this cannot prevent unannounced raw stores. */
struct fb_pair_access {
	uint32_t readers, written;
	bool eligible;
};

static inline bool
fb_pair_gpu_only(const struct fb_pair_access *p, uint32_t unlocked)
{
	return p->eligible && !unlocked && !__atomic_load_n(&p->written, __ATOMIC_SEQ_CST);
}

static inline bool
fb_pair_cpu_write(struct fb_pair_access *p)
{
	__atomic_store_n(&p->written, 1u, __ATOMIC_SEQ_CST);
	return __atomic_load_n(&p->readers, __ATOMIC_SEQ_CST) == 0;
}

static inline void
fb_pair_leave(struct fb_pair_access *p)
{
	__atomic_sub_fetch(&p->readers, 1u, __ATOMIC_SEQ_CST);
}

static inline bool
fb_pair_enter(struct fb_pair_access *a, struct fb_pair_access *b, uint32_t unlock_a, uint32_t unlock_b)
{
	__atomic_add_fetch(&a->readers, 1u, __ATOMIC_SEQ_CST);
	__atomic_add_fetch(&b->readers, 1u, __ATOMIC_SEQ_CST);
	if (fb_pair_gpu_only(a, unlock_a) && fb_pair_gpu_only(b, unlock_b)) return true;
	fb_pair_leave(a);
	fb_pair_leave(b);
	return false;
}

#endif
