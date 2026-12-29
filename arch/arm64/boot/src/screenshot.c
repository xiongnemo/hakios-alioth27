/* Part of the loader (included by loader.c, not compiled alone): "oem screenshot", the frame on the panel, for the host.
 *
 * A kernel that shows the window server's surfaces as they are has them drawn into again as soon as the next one is on the
 * panel, and the host takes some tenths of a second to fetch 10 MB. Sent from where it lies, a picture that moves came out
 * as pieces of several frames, some of them half drawn (iOS 27's wallpaper editor, 29 December). So the frame is copied
 * first, right after a page change: at 120 Hz that leaves 8 ms. This is the one copy, and the log says how long it took and
 * whether a page change fell into it. A kernel that does not say when it changes its frame, and a loader the firmware has no
 * memory for, send the frame from where it lies.
 */
#define SHOT_TRIES      6               /* (a copy a page change fell into is made again) */
#define SHOT_WAIT_US    40000           /* no page change for so long: a picture that stands still */
#define SHOT_PIECE      65536u

struct shown_frame {
	uint64_t at, width, height, stride;
	uint64_t seq;                   /* the kernel's count of its page changes, twice; 0: it does not count them */
};

/* the frame the kernel says is on the panel (a buffer past the firmware's, in its reservation; or, a newer kernel, any frame
 * with its own geometry: the window server's surface the pipe scans out and stretches), else the firmware's framebuffer */
static struct shown_frame
shown_frame_now(void)
{
	struct shown_frame f = { SCREEN.base, SCREEN.width, SCREEN.height, SCREEN.stride, 0 };
	const volatile struct kernel_live *live = running_live;

	if (live == NULL || live->magic2 != KERNEL_LIVE_MAGIC2 || live->magic3 != KERNEL_LIVE_MAGIC3) {
		return f;
	}
	int counts = live->magic4 == KERNEL_LIVE_MAGIC4, steady = 0;
	uint64_t at = 0, geometry = 0, seq = 0;
	for (int tries = 0; tries < 1000 && !steady; tries++) {
		seq = counts ? live->screen_seq : 0;
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		at = live->screen;
		geometry = counts ? live->screen_geometry : 0;
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		steady = (seq & 1) == 0 && (!counts || live->screen_seq == seq);
	}
	if (!steady) {
		if (counts && live->shot.magic == SCAN_SHOT_MAGIC) f.at = 0;
		return f;
	}
	/* The kernel deliberately withholds the address of a non-linear
	 * frame. Do not serve a stale shot or substitute the firmware image. */
	if (at == ~0ULL) {
		f.at = 0;
		return f;
	}
	uint64_t gw = geometry & 0xffff, gh = (geometry >> 16) & 0xffff, gs = geometry >> 32;
	if (geometry != 0 && at >= 0x80000000ULL && gw != 0 && gh != 0 && gw <= 8192 && gh <= 8192 && gs >= 4 * gw && gs <= 65536) {
		f.at = at, f.width = gw, f.height = gh, f.stride = gs, f.seq = seq;
	} else if (at > SCREEN.base && at < SCREEN.base + 0x4000000ULL) {
		f.at = at, f.seq = seq;
	}
	return f;
}

/* the memory for the copy, kept for the next one */
static uint8_t *
shot_room(uint64_t bytes)
{
	static uint64_t room, room_bytes;

	if (room_bytes < bytes) {
		uint64_t at = 0;

		if (room_bytes != 0) {
			BS->free_pages(room, room_bytes >> 12);
			room_bytes = 0;
		}
		bytes = (bytes + 0xFFF) & ~0xFFFULL;
		if (EFI_ERROR(BS->allocate_pages(AllocateAnyPages, EfiLoaderData, bytes >> 12, &at))) {
			return NULL;
		}
		room = at, room_bytes = bytes;
	}
	return (uint8_t *)(uintptr_t)room;
}

/* stages the frame; its geometry is in shot_width, shot_height and shot_stride */
static int
shot_refused(void)
{
	staged_data = NULL;
	staged_len = shot_width = shot_height = shot_stride = 0;
	print("screenshot: refused UBWC, no linear frame\n");
	return 0;
}

/* A live compressed page is never a loader input. Ask the kernel for
 * an independently fenced linear image. Copy only that image into the
 * ordinary USB staging area. No physical page comes from the user client. */
static int
shot_decompressed(void)
{
	static uint64_t next;
	struct kernel_live *live = (struct kernel_live *)(uintptr_t)running_live;
	if (!live || live->magic4 != KERNEL_LIVE_MAGIC4 || live->shot.magic != SCAN_SHOT_MAGIC ||
	    live->stop || live->screen != ~0ULL || next >= 0x7fffffffffffffffULL) return shot_refused();
	struct scan_shot_link *link = &live->shot;
	uint8_t *copy = shot_room(SCAN_SHOT_BYTES);
	if (!copy) return shot_refused();
	uint64_t ticket = ++next;
	const uint64_t start = READ_SYSREG(CNTVCT_EL0);
	const uint64_t limit = READ_SYSREG(CNTFRQ_EL0) * SCAN_SHOT_TIMEOUT_MS / 1000;
	__atomic_store_n(&link->request, ticket, __ATOMIC_RELEASE);
	int ok = 0;
	while (READ_SYSREG(CNTVCT_EL0) - start < limit) {
		uint64_t reply = __atomic_load_n(&link->reply, __ATOMIC_ACQUIRE);
		if (reply == ~ticket || *(volatile uint64_t *)&live->stop) break;
		if (reply != ticket) continue;
		uint32_t done = 0;
		for (unsigned i = 0; i < SCAN_SHOT_PAGES; ++i) {
			uint64_t phys = link->pages[i];
			if (!scan_shot_page(phys, win_base, win_size)) break;
			uint32_t n = SCAN_SHOT_BYTES - done;
			if (n > SCAN_SHOT_PAGE) n = SCAN_SHOT_PAGE;
			flush_dcache(phys, phys + n);
			memcpy(copy + done, (const void *)(uintptr_t)phys, n);
			done += n;
		}
		ok = done == SCAN_SHOT_BYTES && READ_SYSREG(CNTVCT_EL0) - start < limit &&
		    !*(volatile uint64_t *)&live->stop && __atomic_load_n(&link->reply, __ATOMIC_ACQUIRE) == ticket;
		break;
	}
	/* Even a failed transfer must relinquish the pages. The producer
	 * cannot recycle them until this store is visible. */
	__atomic_store_n(&link->request, 0, __ATOMIC_RELEASE);
	if (!ok) return shot_refused();
	shot_width = 1080;
	shot_height = 2400;
	shot_stride = SCAN_SHOT_STRIDE;
	staged_len = SCAN_SHOT_BYTES;
	staged_data = (const char *)copy;
	print("screenshot: staged GPU linear frame ticket=%d bytes=%d reason=oem-screenshot\n", ticket, staged_len);
	return 1;
}

static int
take_screenshot(void)
{
	uint64_t freq = READ_SYSREG(CNTFRQ_EL0), took = 0, changes = 0;
	struct shown_frame f = shown_frame_now();
	if (!f.at) return shot_decompressed();
	uint8_t *copy = f.seq != 0 ? shot_room(f.stride * f.height) : NULL;
	unsigned tries = 0;

	while (copy != NULL && tries < SHOT_TRIES) {
		struct shown_frame next;
		uint64_t began = READ_SYSREG(CNTVCT_EL0);

		do {
			next = shown_frame_now();
			if (!next.at) return shot_refused();
		} while (next.seq == f.seq && READ_SYSREG(CNTVCT_EL0) - began < freq / 1000 * SHOT_WAIT_US / 1000);
		f = next;
		if (f.seq == 0 || (copy = shot_room(f.stride * f.height)) == NULL) {
			break;
		}
		tries++;
		began = READ_SYSREG(CNTVCT_EL0);
		for (uint64_t done = 0, bytes = f.stride * f.height; done < bytes; done += SHOT_PIECE) {
			uint64_t n = bytes - done < SHOT_PIECE ? bytes - done : SHOT_PIECE;

			/* (what the GPU drew went to memory past our cache: the lines we still hold of it are dropped) */
			flush_dcache(f.at + done, f.at + done + n);
			memcpy(copy + done, (const void *)(uintptr_t)(f.at + done), n);
		}
		took = (READ_SYSREG(CNTVCT_EL0) - began) * 1000 / (freq / 1000);
		next = shown_frame_now();
		if (!next.at) return shot_refused();
		changes = (next.seq - f.seq) / 2;
		if (changes == 0) {
			break;
		}
	}
	shot_width = f.width, shot_height = f.height, shot_stride = f.stride;
	staged_len = f.stride * f.height;
	if (copy != NULL && f.seq != 0) {
		staged_data = (const char *)copy;
		print("screenshot: the frame copied in %d us, try %d, %d page changes meanwhile\n", took, (uint64_t)tries, changes);
	} else {
		staged_data = (const char *)(uintptr_t)f.at;
		flush_dcache(f.at, f.at + staged_len);
		print("screenshot: sent from the frame itself: one that changes comes out in pieces\n");
	}
	return 1;
}
