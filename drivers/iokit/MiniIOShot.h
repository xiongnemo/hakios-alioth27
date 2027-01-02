/*
 * On-demand transfer of one GPU-decompressed frame. The loader owns
 * request, the kernel owns reply and the physical page list. Only the
 * loader can release the list (clear request, including on timeout).
 * An ordinary shot, an old loader or an old kernel never uses this ABI.
 */
#ifndef HAKIOS_SCAN_SHOT_H
#define HAKIOS_SCAN_SHOT_H
/* /chosen capability from the loader that implements this screenshot protocol. */
#define SCAN_SHOT_PROPERTY "hakios,ubwc-shot"
#define SCAN_SHOT_MAGIC   0x354556494c554e58ULL
#define SCAN_SHOT_PAGE    16384u
#define SCAN_SHOT_STRIDE  4352u
#define SCAN_SHOT_BYTES   (SCAN_SHOT_STRIDE * 2400u)
#define SCAN_SHOT_PAGES   ((SCAN_SHOT_BYTES + SCAN_SHOT_PAGE - 1) / SCAN_SHOT_PAGE)
#define SCAN_SHOT_ALLOC   (SCAN_SHOT_PAGES * SCAN_SHOT_PAGE)
#define SCAN_SHOT_WC      0x00020000u
/* (a program that keeps the GPU busy has its work before the picture's: scstress had it wait longer than 180 ms, and then no
 * picture was taken for the rest of the run, 2027-01-03) */
#define SCAN_SHOT_TIMEOUT_MS 3000u

struct scan_shot_link {
	uint64_t magic;
	uint64_t request, reply;
	uint64_t pages[SCAN_SHOT_PAGES];
};

struct scan_shot_call {
	uint64_t ticket;
	uint32_t op, sid, handle, fence;
};

static inline int
scan_shot_page(uint64_t address, uint64_t base, uint64_t size)
{
	return address && !(address & (SCAN_SHOT_PAGE - 1)) && address >= base &&
	    size >= SCAN_SHOT_PAGE && address - base <= size - SCAN_SHOT_PAGE &&
	    address <= ~0ULL - SCAN_SHOT_PAGE;
}

static inline int
scan_shot_pending(uint64_t ticket, uint64_t answer)
{
	return ticket && !(ticket >> 63) && answer != ticket && answer != ~ticket;
}

static inline int
scan_shot_result(const struct scan_shot_call *r, uint64_t request, uint32_t issued,
    uint32_t written, int complete, int same_epoch, int owned, uint64_t bytes, uint32_t flags)
{
	return r->op == 1 && r->ticket && r->ticket == request && r->sid && r->handle &&
	    issued && r->fence == issued && written == issued && complete && same_epoch &&
	    owned && bytes == SCAN_SHOT_ALLOC && flags == SCAN_SHOT_WC;
}
#endif
