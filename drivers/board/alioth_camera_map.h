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
static bool hakios_cam_revoke(void *m __unused) { return false; }
#else
extern void *hakios_cam_storage(uint64_t, vm_offset_t *);
extern void hakios_cam_drop(void *);
extern void *hakios_cam_readonly(void *, uint64_t, uint64_t, uint64_t *);
extern bool hakios_cam_revoke(void *);
#endif

#define KONA_CAMERA_UID HAKIOS_CAMERA_LOAN_UID
_Static_assert(RING == HAKIOS_CAMERA_SLOTS, "RAW lease slot count");

static struct {
	void *memory, *map;
	uint64_t owner, token;
	int version;
	unsigned slot;
	bool detached, publishing;
} kona_loan;

static bool
kona_live(void)
{
	return kona && level == 5 && !fake;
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
	int e = broken || leaving ? EIO : (darwin_open || darwin_streaming || kona_loan.memory ||
	    kona_loan.publishing || kona_loan.map || darwin_readers) ? EBUSY : 0;
	if (!e) {
		kona_loan.owner = proc_uniqueid(p);
		kona_loan.version = proc_pidversion(p);
		darwin_open = true;
	}
	lck_mtx_unlock(&darwin_lock);
	return e;
}

static bool
kona_storage_alloc(vm_offset_t *out)
{
	if (PAGE_SIZE != HAKIOS_CAMERA_PAGE || ring_frame_bytes != HAKIOS_CAMERA_RAW ||
	    ring_place_bytes != round_page((uint64_t)HAKIOS_CAMERA_RAW) + PLACE_SPARE ||
	    ring_bytes != RING * ring_place_bytes || ring_bytes > (48u << 20)) return false;
	vm_offset_t addr = 0;
	void *m = hakios_cam_storage(ring_bytes, &addr);
	if (!m) return false;
	lck_mtx_lock(&darwin_lock);
	bool ok = darwin_open && !kona_loan.memory && !kona_loan.map && !kona_loan.publishing &&
	    addr && !(addr & PAGE_MASK) && addr + ring_bytes > addr;
	if (ok) {
		kona_loan.memory = m;
		*out = addr;
	}
	lck_mtx_unlock(&darwin_lock);
	if (!ok) hakios_cam_drop(m);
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
		give_up("camera mapping release unconfirmed");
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
	(void)kona_revoke();
	lck_mtx_unlock(&darwin_lock);
	wakeup(&darwin_frames_done);
	wakeup(DARWIN_OPEN_CHANNEL);
}

static int
kona_check_read(uint64_t size)
{
	if (!kona_owner()) return EPERM;
	if (kona_loan.publishing || kona_loan.map) return EBUSY;
	return size == sizeof(struct hakios_camera_frame) || size == sizeof(struct hakios_camera_lease) ? 0 : EINVAL;
}

static int
kona_lease_release(const struct hakios_camera_command *c)
{
	if (!kona_owner()) return EPERM;
	if (!kona_loan.map || c->bytes || c->d || c->c != kona_loan.slot ||
	    (((uint64_t)c->b << 32) | c->a) != kona_loan.token) return EINVAL;
	return kona_revoke() ? 0 : EIO;
}

/* darwin_lock held on both sides. darwin_readers pins storage between
 * them. Only the lease header crosses uiomove, never the RAW pixels. */
static int
kona_lend(const struct hakios_camera_frame *f, unsigned slot, struct uio *uio)
{
	const uint64_t size = round_page((uint64_t)HAKIOS_CAMERA_RAW);
	const uint64_t offset = slot * ring_place_bytes;
	int e = kona_check_read((uint64_t)uio_resid(uio));
	if (e) return e;
	if (uio_resid(uio) != (user_ssize_t)sizeof(struct hakios_camera_lease) ||
	    !hakios_camera_loan_shape(f) || slot >= RING || place[slot].state != PLACE_READING ||
	    !darwin_readers || !kona_loan.memory || !ring || ring_frame_bytes != HAKIOS_CAMERA_RAW ||
	    ring_place_bytes != size + PLACE_SPARE || ring_bytes != RING * ring_place_bytes ||
	    offset > ring_bytes || size > ring_bytes - offset || ring + ring_bytes < ring) return EIO;
	struct hakios_camera_lease reply = { .frame = *f, .bytes = HAKIOS_CAMERA_RAW, .slot = slot };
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
		give_up("camera mapping rollback unconfirmed");
	}
	return e;
}
#endif
