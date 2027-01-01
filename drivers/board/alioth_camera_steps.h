/* SM8250 only. A launch is explicit, monotonic and confined to one cell:
 * the main module's, or another named by cam_lens for a trial.
 * The old cam=0 probes do not enter the live backend. */
#ifndef HAKIOS_ALIOTH_CAMERA_STEPS_H
#define HAKIOS_ALIOTH_CAMERA_STEPS_H

enum kona_step {
	K_SENSOR = 1, K_INIT, K_MODE, K_CLOCKS, K_DMA, K_CSID, K_IFE, K_PHY, K_START
};
struct kona_request {
	unsigned cam, limit, last;
	unsigned lens;          /* Android's cell: 0 main, 1 front, 2 ultra-wide, 3 macro */
	bool fake, nom, gpu, bars, front, wide;
};
static inline bool
kona_request_parse(const char *s, struct kona_request *r)
{
	unsigned seen = 0, step = 0;
	*r = (struct kona_request){0};
	while (s && *s) {
		if (*s == ' ' || *s == '\t') { ++s; continue; }
		const char *key = s;
		while (*s && *s != '=' && *s != ' ' && *s != '\t') ++s;
		size_t n = (size_t)(s - key);
		const char *v = s;
		while (*s && *s != ' ' && *s != '\t') ++s;
#define KONA_KEY(k) (n == sizeof(k) - 1 && !memcmp(key, k, n))
		unsigned bit = KONA_KEY("alioth_cam") ? 1 : KONA_KEY("cam") ? 2 :
		    KONA_KEY("cam_step") ? 4 : KONA_KEY("cam_fake") ? 8 : KONA_KEY("alioth_cam_nom") ? 16 :
		    KONA_KEY("cam_noiris") ? 32 : KONA_KEY("cam_isp4") ? 64 : KONA_KEY("cam_ae30") ? 128 :
		    KONA_KEY("cam_43") ? 256 : KONA_KEY("cam_photo_trace") ? 512 : KONA_KEY("cam_gpu") ? 1024 :
		    KONA_KEY("cam_lens") ? 2048 : KONA_KEY("cam_bars") ? 4096 : KONA_KEY("cam_video_trace") ? 8192 :
		    KONA_KEY("cam_front") ? 16384 : KONA_KEY("cam_video_drain") ? 32768 :
		    KONA_KEY("cam_video_avc") ? 65536 : KONA_KEY("cam_gpu_video") ? 131072 :
		    KONA_KEY("cam_wide") ? 262144 : 0;
		/* the capture service's and the Camera application's own switches (components/camera): nothing of the hardware's */
		bool user = KONA_KEY("cam_noprimary") || KONA_KEY("cam_noover") || KONA_KEY("cam_preview_trace") ||
		    KONA_KEY("cam_graph_trace") || KONA_KEY("cam_zoom") || KONA_KEY("cam_photo_jpeg");
#undef KONA_KEY
		if (user) {
			if (s - v != 2 || v[0] != '=' || v[1] < '0' || v[1] > '9') return false;
			continue;
		}
		if (!bit) {
			if ((n >= 4 && !memcmp(key, "cam_", 4)) || (n >= 10 && !memcmp(key, "alioth_cam", 10))) return false;
			continue;
		}
		if ((seen & bit) || s - v != 2 || v[0] != '=' || v[1] < '0' || v[1] > '9') return false;
		seen |= bit;
		unsigned x = v[1] - '0';
		if (bit == 1 && x != 1) return false;
		if ((bit == 128 && x > 3) || (bit == 1024 && x > 2)) return false; /* user space only */
		if ((bit == 2048 && x > 3) || (bit == 4096 && x > 1)) return false;
		if (bit == 1024) r->gpu = x == 1;
		if (bit == 2048) r->lens = x;
		if (bit == 4096) r->bars = x;
		if (bit == 16384 || bit == 262144) {
			if (x > 1) return false;
			if (bit == 16384) r->front = x != 0;
			else r->wide = x != 0;
		}
		if (bit == 2) r->cam = x;
		if (bit == 4) step = x;
		if ((bit & (32 | 64 | 256 | 512 | 8192 | 32768 | 65536 | 131072)) && x > 1) return false; /* user space only, boolean, no duplicates */
		if (bit == 8 || bit == 16) {
			if (x > 1) return false;
			if (bit == 8) r->fake = x;
			else r->nom = x;
		}
	}
	if ((seen & 3) != 3 || !r->cam || r->cam > 5 || (r->fake && r->cam != 5) ||
	    r->nom != (r->cam >= 3 && !r->fake) || ((seen & 4) && !step)) return false;
	/* cam_lens is a single-module test. The live ports use an
	 * explicit selection per open, never a forced diagnostic lens. */
	if ((r->front || r->wide) && (r->cam != 5 || r->fake || r->lens)) return false;
	if ((r->lens && (r->cam == 3 || r->cam == 5)) || (r->bars && (r->cam != 4 || step))) return false;
	/* The lease command is only for a real main-camera stream. Keep
	 * cam_gpu=0 (off) and 2 (CPU timings) distinct from an absent key. */
	r->gpu = r->cam == 5 && !r->fake && !r->lens && (!(seen & 1024) || r->gpu);
	r->limit = r->cam == 1 && step ? step : 4;
	switch (r->cam) {
	case 1: r->last = K_SENSOR; return step <= 4;
	case 2: r->last = step == 1 ? K_INIT : K_MODE; return step <= 2;
	case 3: case 4:
		if (step > (r->cam == 3 ? 4u : 5u)) return false;
		r->last = step ? K_CLOCKS + step - 1 : K_START;
		return true;
	default: r->last = K_START; return step == 0;
	}
}

/* Claim a step before its first possible write. A partial start therefore
 * takes exactly the same unwind path as a successful start. */
struct kona_progress { unsigned last; bool quarantine; };
static inline bool
kona_advance(struct kona_progress *p, const struct kona_request *r, bool (*up)(unsigned))
{
	if (p->last || p->quarantine || r->fake) return false;
	for (unsigned i = K_SENSOR; i <= r->last; ++i) {
		if (r->cam == 3 && (i == K_INIT || i == K_MODE || i == K_PHY)) continue;
		p->last = i;
		if (!up(i)) return false;
	}
	return true;
}

static inline bool
kona_unwind(struct kona_progress *p, const struct kona_request *r, bool (*down)(unsigned))
{
	while (p->last) {
		unsigned i = p->last;
		if (!(r->cam == 3 && (i == K_INIT || i == K_MODE || i == K_PHY)) && !down(i)) {
			/* A lower stage still backs this one. Do not unmap live DMA. */
			p->quarantine = true;
			return false;
		}
		--p->last;
	}
	return true;
}

/* The next address is programmed on a register-update acknowledgement.
 * DMA may only target a whole slot in this session's ring. */
static inline bool
kona_slot(uint64_t base, uint64_t span, uint64_t slot, unsigned slots,
    unsigned index, uint32_t bytes, uint32_t *adr)
{
	if (!slots || index >= slots || !bytes || bytes > slot || slot > span / slots ||
	    (base & 15) || (slot & 15) || base > 0xffffffffu || span > 0x100000000ull - base) return false;
	*adr = (uint32_t)(base + slot * index);
	return true;
}
#endif
