/*
 * SM8250 IFE-lite0 on the APPS MMU-500. Included by camera.c, after
 * ring_alloc(). The K40 stream pair and context format follow the
 * 16.5 alioth driver. The IFE must be stopped before kona_dma_down().
 * ring_free() owns the storage, and must never run after a failed down.
 */
#ifndef HAKIOS_ALIOTH_CAMERA_DMA_H
#define HAKIOS_ALIOTH_CAMERA_DMA_H

#define KONA_IFE_SID(i)   ((i) ? 0x840u : 0x800u)
#define KONA_IFE_MASK     0x400u
#define KONA_DMA_GRANULE  4096u

/* The records are in programming order. On release we first remove both
 * routes, disable the bank, then drain the TLB before restoring its tables. */
enum {
	KONA_DMA_ATTR2, KONA_DMA_ATTR, KONA_DMA_TCR2, KONA_DMA_TCR,
	KONA_DMA_LO, KONA_DMA_HI, KONA_DMA_LO1, KONA_DMA_HI1, KONA_DMA_MAIR0, KONA_DMA_MAIR1,
	KONA_DMA_CTRL, KONA_DMA_ROUTE0, KONA_DMA_MATCH0, KONA_DMA_ROUTE1, KONA_DMA_MATCH1, KONA_DMA_REGS
};

static struct {
	struct {
		vm_offset_t addr;
		uint32_t prior, written, mask, seen;
	} reg[KONA_DMA_REGS];
	uint32_t matches, match[2], taken;
	bool active, quarantine, no_tables;
} kona_dma;

/* A 16K host page contains four independent 4K IO pages. Do not give
 * the IFE the alignment padding or PLACE_SPARE between ring slots. */
static bool
kona_dma_page(vm_offset_t addr, uint64_t *entry, uint64_t flags)
{
	uint64_t pa = kvtophys(addr);
	if (!pa || pa >> 36 || (pa & (KONA_DMA_GRANULE - 1))) {
		return false;
	}
	*entry = pa | flags;
	return true;
}

static bool
kona_dma_tables(void)
{
	if (PAGE_SIZE != 16384 || !frames || (frames & PAGE_MASK) || !ring_frame_bytes ||
	    ring_place_bytes != (uint64_t)round_page((uint64_t)ring_frame_bytes) + PLACE_SPARE ||
	    frames_bytes != RING * ring_place_bytes || frames_bytes > (1ull << 30) ||
	    frames + frames_bytes < frames || (FRAME_ADDRESSES & ((1ull << 30) - 1))) {
		return false;
	}
	uint32_t thirds = (uint32_t)((frames_bytes + 0x1fffff) >> 21);
	if (ring_tables_bytes != (2 + thirds) * KONA_DMA_GRANULE) {
		return false;
	}
	vm_offset_t tables = 0;
	if (kmem_alloc(kernel_map, &tables, ring_tables_bytes, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT)
	    != KERN_SUCCESS || !tables) {
		kona_dma.no_tables = true;
		return false;
	}
	page_tables = tables;
	uint64_t *root = (uint64_t *)tables;
	uint64_t *middle = (uint64_t *)(tables + KONA_DMA_GRANULE);
	if (!kona_dma_page((vm_offset_t)middle, &root[FRAME_ADDRESSES >> 30], 3)) {
		return false;
	}
	uint64_t *leaves = middle + 512;
	for (unsigned i = 0; i < thirds; i++) {
		if (!kona_dma_page((vm_offset_t)(leaves + 512 * i), &middle[i], 3)) {
			return false;
		}
	}
	for (unsigned slot = 0; slot < RING; slot++) {
		for (uint32_t p = 0; p < ring_frame_bytes; p += KONA_DMA_GRANULE) {
			uint64_t at = slot * ring_place_bytes + p;
			if (!kona_dma_page(frames + at, &leaves[at >> 12], CAM_PTE)) {
				return false;
			}
		}
	}
	hakios_cache_flush(tables, tables + ring_tables_bytes);
	return true;
}

static bool
kona_dma_overlap(uint32_t smr)
{
	uint32_t relevant = 0x7fffu & ~(smr >> 16 | KONA_IFE_MASK);
	return !((smr ^ KONA_IFE_SID(0)) & relevant) || !((smr ^ KONA_IFE_SID(1)) & relevant);
}

/* Only select. No writes here and no cleanup obligation for candidates. */
static bool
kona_dma_find(void)
{
	static vm_offset_t banks[128];
	bool used[256] = { false };
	unsigned found = 0;
	if (SMMU_PHYS != 0x15000000 || (!smmu && !(smmu = ml_io_map(SMMU_PHYS, 4096)))) {
		return false;
	}
	uint32_t id0 = rd(smmu + SMMU_IDR0), id1 = rd(smmu + SMMU_IDR1);
	unsigned page = id1 >> 31 ? 65536 : 4096, pages = 2u << (id1 >> 28 & 7), count = id1 & 255;
	/* No global enable changes. Extended stream IDs have a different valid bit. */
	if ((rd(smmu + SMMU_SCR0) & 9) || page * pages != 0x80000 || count > pages || count > 128) {
		return false;
	}
	kona_dma.matches = id0 & 255;
	for (unsigned n = 0; n < kona_dma.matches; n++) {
		uint32_t smr = rd(smmu + SMMU_SMR(n));
		if (smr >> 31) {
			if (kona_dma_overlap(smr)) {
				return false;
			}
			used[rd(smmu + SMMU_S2CR(n)) & 255] = true;
		} else if (found < 2) {
			kona_dma.match[found++] = n;
		}
	}
	if (found != 2 || (!smmu_second && !(smmu_second = ml_io_map(SMMU_PHYS + page, 4096)))) {
		return false;
	}
	for (unsigned n = 0; n < count; n++) {
		if (used[n]) {
			continue;
		}
		if (!banks[n]) {
			banks[n] = ml_io_map(SMMU_PHYS + (pages + n) * page, 4096);
		}
		if (banks[n] && !(rd(banks[n] + SMMU_CB_SCTLR) & 1) &&
		    !(rd(banks[n] + SMMU_CB_FSR) & SMMU_FSR_ALL) && !(rd(banks[n] + SMMU_CB_TLBSTATUS) & 1)) {
			smmu_context_n = n;
			smmu_context = banks[n];
			return true;
		}
	}
	return false;
}

static bool
kona_dma_sync(void)
{
	/* These are command registers. The architectural readback for both is TLBSTATUS. */
	wr(smmu_context + SMMU_CB_TLBIASID, smmu_context_n);
	wr(smmu_context + SMMU_CB_TLBSYNC, 1);
	for (unsigned i = 0; i < 1000; i++) {
		if (!(rd(smmu_context + SMMU_CB_TLBSTATUS) & 1)) {
			return true;
		}
		spin_us(10);
	}
	say("camera: alioth DMA TLB timeout\n");
	return false;
}

static bool
kona_dma_fault(uint32_t *status)
{
	uint32_t fsr = kona_dma.active ? rd(smmu_context + SMMU_CB_FSR) : 0;
	if (status) *status = fsr;
	return (fsr & SMMU_FSR_ALL) != 0;
}

static void
kona_dma_save(unsigned i, vm_offset_t addr, uint32_t value, uint32_t mask)
{
	kona_dma.reg[i].addr = addr;
	kona_dma.reg[i].prior = rd(addr);
	kona_dma.reg[i].written = value;
	kona_dma.reg[i].mask = mask;
}

/* Both borrowed slots were invalid on entry. Check again immediately before
 * each attribute write, even on partial setup and at lockless final quiesce.
 * As in kona_dma_find, reject extended stream IDs and any live reference. */
static bool
kona_dma_bank_idle(void)
{
	if ((rd(smmu + SMMU_SCR0) & 9) || (rd(smmu_context + SMMU_CB_SCTLR) & 1) ||
	    (rd(smmu_context + SMMU_CB_FSR) & SMMU_FSR_ALL) || (rd(smmu_context + SMMU_CB_TLBSTATUS) & 1)) {
		return false;
	}
	for (unsigned n = 0; n < kona_dma.matches; n++) {
		if ((rd(smmu + SMMU_SMR(n)) >> 31) && (n == kona_dma.match[0] || n == kona_dma.match[1] ||
		    (rd(smmu + SMMU_S2CR(n)) & 255) == smmu_context_n)) {
			return false;
		}
	}
	return true;
}

/* Arm IHI 0062D.c 10.2.1-2. Only tolerate fields marked Reserved in the
 * restored format of an idle bank. Section 9.5 does not promise read-as-zero.
 * Keep TYPE, both VMIDs, IRQ index and even SBZ strict. For TYPE 01 the
 * upper fields are allocation/shareability controls, for 11 [15:8] is CBNDX. */
static uint32_t
kona_dma_reserved(unsigned step, uint32_t prior)
{
	if (step == KONA_DMA_ATTR2) {
		return 0x0000fffcu; /* [15:2], excluding MONC and VA64 */
	}
	unsigned type = (prior >> 16) & 3;
	if (type == 1) {
		return 0;
	}
	return 0x00f00000u | (type == 3 ? 0 : 0x0000ff00u);
}

/* Never undo a mapping we merely found. Never restore over a later owner,
 * including one that has acquired a stream we already let go. A failed
 * rollback cannot be retried after releasing the SMMU lock. */
static bool
kona_dma_restore(void)
{
	if (kona_dma.quarantine) {
		return false;
	}
	for (unsigned i = 0; i < kona_dma.taken; i++) {
		if (rd(kona_dma.reg[i].addr) != kona_dma.reg[i].seen) {
			say("camera: alioth DMA restore precheck step=%u\n", i);
			goto fail;
		}
	}
	for (unsigned n = 0; n < kona_dma.matches; n++) {
		if (n == kona_dma.match[0] || n == kona_dma.match[1]) {
			continue;
		}
		if ((rd(smmu + SMMU_SMR(n)) >> 31) && (rd(smmu + SMMU_S2CR(n)) & 255) == smmu_context_n) {
			say("camera: alioth DMA restore extra stream index=%u\n", n);
			goto fail;
		}
	}
	while (kona_dma.taken) {
		unsigned i = kona_dma.taken - 1;
		vm_offset_t addr = kona_dma.reg[i].addr;
		if (rd(addr) != kona_dma.reg[i].seen) {
			say("camera: alioth DMA restore changed step=%u\n", i);
			goto fail;
		}
		bool attr = i == KONA_DMA_ATTR || i == KONA_DMA_ATTR2;
		if (attr && !kona_dma_bank_idle()) {
			say("camera: alioth DMA restore bank busy step=%u\n", i);
			goto fail;
		}
		uint32_t prior = kona_dma.reg[i].prior;
		wr(addr, prior);
		uint32_t back = rd(addr), diff = prior ^ back;
		if (diff && attr) {
			uint32_t reserved = kona_dma_reserved(i, prior);
			say("camera: alioth DMA restore attr step=%u prior=%#x readback=%#x diff=%#x reserved=%#x\n",
			    i, prior, back, diff, reserved);
			diff &= ~reserved;
			/* The bank's kind can be a one-way door: on the K40 CBAR read 0 before us and kept our stage 1 value when 0
			 * was written back. Such a bank is off and no stream points at it (just checked), and whoever takes it next
			 * writes its kind first, as Linux does (arm_smmu_write_context_bank only clears SCTLR of a bank given back).
			 * Exactly the value we left passes, nothing else. */
			if (diff && back == kona_dma.reg[i].seen) {
				say("camera: alioth DMA restore attr step=%u keeps our value, the bank is off\n", i);
				diff = 0;
			}
		}
		if (diff) {
			say("camera: alioth DMA restore readback step=%u\n", i);
			goto fail;
		}
		kona_dma.taken--;
		if (i == KONA_DMA_CTRL) {
			if (!kona_dma_sync()) {
				goto fail;
			}
			uint32_t fsr = rd(smmu_context + SMMU_CB_FSR) & SMMU_FSR_ALL;
			if (fsr) {
				say("camera: alioth DMA fault %#x\n", fsr);
				wr(smmu_context + SMMU_CB_FSR, fsr);
				if (rd(smmu_context + SMMU_CB_FSR) & SMMU_FSR_ALL) {
					say("camera: alioth DMA restore sticky fault step=%u\n", i);
					goto fail;
				}
			}
		}
	}
	kona_dma.active = false;
	return true;
fail:
	kona_dma.quarantine = true;
	say("camera: alioth DMA restore refused, keep ring and tables\n");
	return false;
}

static bool
kona_dma_program(void)
{
	unsigned n = smmu_context_n;
	vm_offset_t c = smmu_context;
	uint64_t table;
	if (!kona_dma_page(page_tables, &table, (uint64_t)n << 48)) {
		return false;
	}
	kona_dma_save(KONA_DMA_ATTR2, smmu_second + SMMU_CBA2R(n), SMMU_CBA2R_64_BIT, 1);
	kona_dma_save(KONA_DMA_ATTR, smmu_second + SMMU_CBAR(n), SMMU_CBAR_STAGE_1, 0x30000);
	/* TCR2[6:5] read as ones on SM8250. Check PASIZE, AS and the architectural ones. */
	kona_dma_save(KONA_DMA_TCR2, c + SMMU_CB_TCR2, SMMU_TCR2, SMMU_TCR2 | 7u);
	kona_dma_save(KONA_DMA_TCR, c + SMMU_CB_TCR, SMMU_TCR_39_BITS, ~0u);
	kona_dma_save(KONA_DMA_LO, c + SMMU_CB_TTBR0, (uint32_t)table, ~0u);
	kona_dma_save(KONA_DMA_HI, c + SMMU_CB_TTBR0 + 4, (uint32_t)(table >> 32), ~0u);
	kona_dma_save(KONA_DMA_LO1, c + SMMU_CB_TTBR1, 0, ~0u);
	kona_dma_save(KONA_DMA_HI1, c + SMMU_CB_TTBR1 + 4, 0, ~0u);
	kona_dma_save(KONA_DMA_MAIR0, c + SMMU_CB_MAIR0, SMMU_MAIR0, ~0u);
	kona_dma_save(KONA_DMA_MAIR1, c + SMMU_CB_MAIR1, 0, ~0u);
	kona_dma_save(KONA_DMA_CTRL, c + SMMU_CB_SCTLR, SMMU_SCTLR_ON, 1);
	for (unsigned i = 0; i < 2; i++) {
		unsigned idx = kona_dma.match[i];
		kona_dma_save(KONA_DMA_ROUTE0 + i * 2, smmu + SMMU_S2CR(idx), n | 3u << 8, 0x300ff);
		kona_dma_save(KONA_DMA_MATCH0 + i * 2, smmu + SMMU_SMR(idx), 1u << 31 | KONA_IFE_MASK << 16 | KONA_IFE_SID(i), ~0u);
	}
	if ((kona_dma.reg[KONA_DMA_CTRL].prior & 1) ||
	    (kona_dma.reg[KONA_DMA_MATCH0].prior >> 31) || (kona_dma.reg[KONA_DMA_MATCH1].prior >> 31)) {
		return false;
	}
	for (unsigned i = 0; i < KONA_DMA_REGS; i++) {
		if (i == KONA_DMA_CTRL && !kona_dma_sync()) {
			/* The bank is still off. Do not change its tables under a pending invalidate. */
			kona_dma.quarantine = true;
			return false;
		}
		vm_offset_t addr = kona_dma.reg[i].addr;
		wr(addr, kona_dma.reg[i].written);
		kona_dma.reg[i].seen = rd(addr);
		kona_dma.taken = i + 1;
		if ((kona_dma.reg[i].seen ^ kona_dma.reg[i].written) & kona_dma.reg[i].mask) {
			say("camera: alioth DMA setup readback failed at step %u\n", i);
			return false;
		}
	}
	kona_dma.active = true;
	return true;
}

static bool
kona_dma_up(void)
{
	kona_dma.no_tables = false;
	if (leaving || kona_dma.active || kona_dma.quarantine || page_tables || !kona_dma_tables()) {
		return false;
	}
	lck_mtx_lock(&hakios_smmu_lock);
	bool ok = kona_dma_find() && kona_dma_program();
	if (!ok && kona_dma.taken) {
		(void)kona_dma_restore();
	}
	lck_mtx_unlock(&hakios_smmu_lock);
	if (ok) {
		say("camera: alioth DMA context %u streams 800/840 mask 400 slots %u data-only\n", smmu_context_n, RING);
	}
	return ok;
}

static bool
kona_dma_down(void)
{
	if (kona_dma.quarantine || (!kona_dma.active && !kona_dma.taken)) {
		return !kona_dma.quarantine;
	}
	/* At final quiesce the other CPUs may have stopped while holding this lock. */
	bool lock = !leaving;
	if (lock) {
		lck_mtx_lock(&hakios_smmu_lock);
	}
	bool ok = kona_dma_restore();
	if (lock) {
		lck_mtx_unlock(&hakios_smmu_lock);
	}
	if (ok) {
		say("camera: alioth DMA streams and context restored\n");
	}
	return ok;
}
#endif
