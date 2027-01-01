/*
 * K40 cam=5 only. One service, one live lease: the IFE must not see its
 * slot until the client's read-only mapping has been revoked. All state
 * below except the allocation itself is protected by darwin_lock.
 */
#ifndef HAKIOS_ALIOTH_CAMERA_MAP_H
#define HAKIOS_ALIOTH_CAMERA_MAP_H

#if defined(HAKIOS_MMIO_TEST) && !defined(KONA_CAMERA_MAP_TEST)
/* The old camera_driver_test exercises the other SoC. No raw mapping
 * without a mapping provider, including on a simulated K40. */
static void *hakios_cam_storage(uint64_t n __unused, vm_offset_t *a __unused) { return NULL; }
static void hakios_cam_drop(void *m __unused) { }
static void *hakios_cam_readonly(void *m __unused, uint64_t o __unused, uint64_t n __unused,
    uint64_t *a __unused) { return NULL; }
static bool hakios_cam_direct(uint32_t sid __unused) { return false; }
static bool hakios_cam_revoke(void *m __unused) { return false; }
#else
extern void *hakios_cam_storage(uint64_t, vm_offset_t *);
extern void hakios_cam_drop(void *);
extern void *hakios_cam_readonly(void *, uint64_t, uint64_t, uint64_t *);
extern bool hakios_cam_revoke(void *);
extern bool hakios_cam_direct(uint32_t);
#endif

#define KONA_CAMERA_UID HAKIOS_CAMERA_LOAN_UID
_Static_assert(RING == HAKIOS_CAMERA_SLOTS, "RAW lease slot count");

static struct {
	void *memory, *map;
	uint64_t owner, token;
	int version;
	unsigned slot, sensor;
	bool detached, publishing, serving, gpu, selected;
	bool lost;              /* a mapping nobody confirmed the end of */
	int read_error;
} kona_loan;

/* Only the camera worker sets this. A hardware refusal or incomplete
 * restore must never be converted into a retry just because close raced it. */
enum kona_start_issue { KONA_START_OK, KONA_OWNER_GONE, KONA_NO_PAGES, KONA_INTERRUPTED };
static enum kona_start_issue kona_issue;

static bool
kona_live(void)
{
	return kona && level == 5 && !fake;
}

/* No more frames in this run. A fault under a session, where a reader has
 * a choice of modules, is not yet that: kona_session() decides it when the
 * session is down in every step, and its reader waits for the answer. */
static bool
kona_ended(void)
{
	return leaving || (broken && (!kona_choice() || !kona_loan.serving || kona_loan.lost));
}

/* Memory a client or the GPU may still read: no session of any module after
 * this one. The caller holds darwin_lock. */
static void
kona_lost(const char *why)
{
	kona_loan.lost = true;
	give_up(why);
}

/* The mode bits alone would also admit arbitrary applications of mobile.
 * Pin the read-only executable at open and its process generation thereafter. */
static bool
kona_camera_service(proc_t who)
{
	vnode_t expected, executable;
	bool ok = false;
	if (!who || who != current_proc() || kauth_getuid() != KONA_CAMERA_UID || proc_ppid(who) != 1)
		return false;
	executable = proc_getexecutablevnode(who);
	if (!executable) return false;
	if (!vnode_lookup("/usr/libexec/cameracaptured", VNODE_LOOKUP_NOFOLLOW_ANY, &expected, vfs_context_kernel())) {
		ok = executable == expected && vnode_isreg(expected) && vnode_vfsisrdonly(expected);
		vnode_put(expected);
	}
	vnode_put(executable);
	return ok;
}

static bool
kona_owner(void)
{
	proc_t p = current_proc();
	return p && darwin_open && kona_loan.owner && kauth_getuid() == KONA_CAMERA_UID &&
	    proc_uniqueid(p) == kona_loan.owner && proc_pidversion(p) == kona_loan.version;
}

static int
kona_camera_open(proc_t p)
{
	if (!kona_camera_service(p)) return EPERM;
	lck_mtx_lock(&darwin_lock);
	/* A relaunch can reach open while the old session is still powering
	 * down. No handoff during that interval, even to the very same pid. */
	for (unsigned n = 0; n < 20 && !darwin_open && kona_loan.serving && !kona_ended(); ++n) {
		struct timespec ts = { 0, 100 * NSEC_PER_MSEC };
		int rc = msleep(&kona_loan.serving, &darwin_lock, PZERO | PCATCH, "camera-drain", &ts);
		if (rc && rc != EWOULDBLOCK) {
			lck_mtx_unlock(&darwin_lock);
			return rc;
		}
	}
	int e = kona_ended() ? EIO : (darwin_open || kona_loan.serving || darwin_streaming || kona_loan.memory ||
	    kona_loan.publishing || kona_loan.map || darwin_readers) ? EBUSY : 0;
	if (!e) {
		kona_loan.read_error = 0;
		kona_loan.sensor = 0;
		kona_loan.selected = false;
		kona_loan.owner = proc_uniqueid(p);
		kona_loan.version = proc_pidversion(p);
		darwin_open = true;
	}
	lck_mtx_unlock(&darwin_lock);
	return e;
}

/* Selection is local to one open. The first read publishes it to the
 * worker. Do not switch underneath a queued request, DMA or a GPU loan.
 * The caller holds darwin_lock. This function never touches the hardware. */
static int
kona_select_live(const struct hakios_camera_command *c)
{
	if (!kona_owner()) return EPERM;
	if (c->bytes || c->b != ~0u || c->c || c->d || c->a > 2) return EINVAL;
	if (broken || leaving) return EIO;
	if (kona_loan.selected || kona_loan.serving || darwin_wanted || darwin_streaming ||
	    darwin_readers || kona_loan.memory || kona_loan.publishing || kona_loan.map || kona_loan.gpu) return EBUSY;
	kona_loan.sensor = c->a;
	kona_loan.selected = true;
	return 0;
}

/* Called under darwin_lock when taking a read and after ALL steps have
 * been unwound. A read while starting must not enqueue a second start. */
static void
kona_begin_request(void)
{
	kona_issue = KONA_START_OK;
	kona_loan.selected = true;
	darwin_wanted = false;
	kona_loan.serving = true;
}

static void
kona_end_request(void)
{
	kona_loan.serving = false;
	if (darwin_open && !broken && !leaving && kona_issue == KONA_NO_PAGES)
		kona_loan.read_error = ENOMEM;
	if (darwin_open && !broken && !leaving && kona_issue == KONA_INTERRUPTED)
		kona_loan.read_error = EPIPE;
	wakeup(&kona_loan.serving);
	wakeup(&darwin_frames_done);
}

static bool
kona_can_retry(bool restored)
{
	return restored && !broken && !leaving &&
	    (kona_issue == KONA_OWNER_GONE || kona_issue == KONA_NO_PAGES);
}

static bool
kona_storage_alloc(vm_offset_t *out)
{
	const uint64_t bytes = hakios_camera_raw_bytes(kona_loan.sensor);
	if (PAGE_SIZE != HAKIOS_CAMERA_PAGE || ring_frame_bytes != bytes ||
	    ring_place_bytes != round_page(bytes) + PLACE_SPARE ||
	    ring_bytes != RING * ring_place_bytes || ring_bytes > (48u << 20)) return false;
	vm_offset_t addr = 0;
	/* No owner change between these checks: serving covers the entire
	 * attempt, including allocation with darwin_lock dropped. */
	lck_mtx_lock(&darwin_lock);
	bool live = darwin_open && !broken && !leaving;
	lck_mtx_unlock(&darwin_lock);
	if (!live) {
		kona_issue = KONA_OWNER_GONE;
		return false;
	}
	void *m = hakios_cam_storage(ring_bytes, &addr);
	lck_mtx_lock(&darwin_lock);
	bool idle = !kona_loan.memory && !kona_loan.map && !kona_loan.publishing;
	if (!darwin_open) kona_issue = KONA_OWNER_GONE;
	else if (idle && !m) kona_issue = KONA_NO_PAGES;
	bool ok = darwin_open && idle && !broken && !leaving && m &&
	    addr && !(addr & PAGE_MASK) && addr + ring_bytes > addr;
	if (ok) {
		kona_loan.memory = m;
		*out = addr;
	}
	lck_mtx_unlock(&darwin_lock);
	if (!ok && m) hakios_cam_drop(m);
	return ok;
}

/* Called after the IFE stopped, the SMMU is down and short read pins
 * have drained. An idle timeout is not permission to unmap the image
 * while the ISP is working. The lease retains the old allocation. */
static void *
kona_storage_detach(void)
{
	void *m = kona_loan.memory;
	kona_loan.memory = NULL;
	kona_loan.detached = kona_loan.map != NULL;
	return m;
}

static bool
kona_revoke(void)
{
	if (!kona_loan.map) return true;
	bool ok = hakios_cam_revoke(kona_loan.map);
	kona_loan.map = NULL;
	if (!ok) {
		kona_lost("camera mapping release unconfirmed");
		return false;
	}
	if (!kona_loan.detached && place[kona_loan.slot].state == PLACE_READING)
		place[kona_loan.slot].state = PLACE_FREE;
	kona_loan.detached = false;
	return true;
}

static void
kona_camera_close(void)
{
	lck_mtx_lock(&darwin_lock);
	darwin_open = darwin_wanted = false;
	kona_loan.owner = 0;
	kona_loan.version = 0;
	/* The caller vanished with a live GPU reader or could not confirm
	 * completion. Keep the descriptor and its mapping, including across
	 * ring_free, and never lend the slot again. No device write here. */
	if (kona_loan.gpu) kona_lost("unconfirmed GPU reader, RAW ring quarantined");
	else (void)kona_revoke();
	lck_mtx_unlock(&darwin_lock);
	wakeup(&darwin_frames_done);
	wakeup(DARWIN_OPEN_CHANNEL);
}

static int
kona_check_read(uint64_t size)
{
	if (!kona_owner()) return EPERM;
	if (kona_loan.publishing || kona_loan.map) return EBUSY;
	/* No read can restart the failed stream. Only a successful new
	 * open resets this error. ENOMEM remains a one-read notification. */
	if (kona_loan.read_error == EPIPE) return EPIPE;
	return size == sizeof(struct hakios_camera_frame) || size == sizeof(struct hakios_camera_lease) ? 0 : EINVAL;
}

static int
kona_lease_gpu(const struct hakios_camera_command *c)
{
	if (!kona_owner()) return EPERM;
	/* The direct RAW import and Bayer shader have IMX582 geometry. */
	if (kona_loan.sensor) return EPERM;
	if (!kona_loan.map || c->bytes || c->c != kona_loan.slot ||
	    (((uint64_t)c->b << 32) | c->a) != kona_loan.token) return EINVAL;
	if (kona_loan.gpu == (bool)c->d) return EBUSY;
	if (c->d && (kona_loan.detached || broken || leaving || place[c->c].state != PLACE_READING)) return EIO;
	if (c->d && !hakios_cam_direct(c->d)) return EINVAL;
	kona_loan.gpu = c->d != 0;
	return 0;
}

static int
kona_lease_release(const struct hakios_camera_command *c)
{
	if (!kona_owner()) return EPERM;
	if (!kona_loan.map || c->bytes || c->d || c->c != kona_loan.slot ||
	    (((uint64_t)c->b << 32) | c->a) != kona_loan.token) return EINVAL;
	if (kona_loan.gpu) return EBUSY;
	return kona_revoke() ? 0 : EIO;
}

/* darwin_lock held on both sides. darwin_readers pins storage between
 * them. Only the lease header crosses uiomove, never the RAW pixels. */
static int
kona_lend(const struct hakios_camera_frame *f, unsigned slot, struct uio *uio)
{
	const uint32_t bytes = hakios_camera_raw_bytes(kona_loan.sensor);
	const uint64_t size = round_page((uint64_t)bytes);
	const uint64_t offset = slot * ring_place_bytes;
	int e = kona_check_read((uint64_t)uio_resid(uio));
	if (e) return e;
	if (uio_resid(uio) != (user_ssize_t)sizeof(struct hakios_camera_lease) ||
	    f->sensor != kona_loan.sensor || !hakios_camera_loan_shape(f) || slot >= RING || place[slot].state != PLACE_READING ||
	    !darwin_readers || !kona_loan.memory || !ring || ring_frame_bytes != bytes ||
	    ring_place_bytes != size + PLACE_SPARE || ring_bytes != RING * ring_place_bytes ||
	    offset > ring_bytes || size > ring_bytes - offset || ring + ring_bytes < ring) return EIO;
	struct hakios_camera_lease reply = { .frame = *f, .bytes = bytes, .slot = slot };
	void *memory = kona_loan.memory;
	if (++kona_loan.token == 0) ++kona_loan.token;
	reply.token = kona_loan.token;
	kona_loan.publishing = true;
	lck_mtx_unlock(&darwin_lock);
	hakios_cache_flush(ring + offset, ring + offset + reply.bytes);
	void *mapping = hakios_cam_readonly(memory, offset, size, &reply.address);
	e = !mapping ? ENOMEM : !hakios_camera_lease_valid(&reply) ? EIO :
	    uiomove((caddr_t)&reply, sizeof(reply), uio);
	lck_mtx_lock(&darwin_lock);
	kona_loan.publishing = false;
	if (!e && (!kona_owner() || broken || leaving)) e = EIO;
	if (!e) {
		kona_loan.map = mapping;
		kona_loan.slot = slot;
		kona_loan.detached = false;
		if (f->sequence <= 3 || !(f->sequence % 300))
			say("camera: RAW10 wired frame %llu, %u bytes, read-only, copied 0\n", f->sequence, reply.bytes);
	} else if (mapping && !hakios_cam_revoke(mapping)) {
		kona_lost("camera mapping rollback unconfirmed");
	}
	return e;
}
#endif
