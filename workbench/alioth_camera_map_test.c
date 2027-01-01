#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
/* Host model of the private K40 frame lease. No RAW allocation or camera needed. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/types.h>
#include <time.h>
#define PZERO 0
#define PCATCH 1
#define NSEC_PER_MSEC 1000000
#include "../include/board/camera_map.h"

static unsigned checks;
#define CHECK(x) do { checks++; if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define RING 3
#define PLACE_SPARE (256u << 10)
#define PAGE_SIZE 16384u
#define PAGE_MASK (PAGE_SIZE - 1)
#define round_page(n) (((n) + PAGE_MASK) & ~(uint64_t)PAGE_MASK)
#define VNODE_LOOKUP_NOFOLLOW_ANY 1
#define DARWIN_OPEN_CHANNEL (&darwin_open)
#define KONA_CAMERA_MAP_TEST 1
typedef int *proc_t, *vnode_t;
typedef uint64_t vm_offset_t;
typedef int64_t user_ssize_t;
struct uio { struct hakios_camera_lease reply; user_ssize_t n; };
static int who, service, other, darwin_lock, parent = 1, version = 123, uid = 501;
static vnode_t executable = &service;
static uint64_t id = 1234567;
static bool readonly = true, broken, leaving, darwin_open, darwin_streaming, darwin_wanted;
static bool kona = true, fake, choice;
static int level = 5, darwin_readers;
static uint64_t darwin_frames_done, ring_bytes, ring_frame_bytes = HAKIOS_CAMERA_RAW;
static vm_offset_t ring;
static uint64_t ring_place_bytes;
enum { PLACE_FREE, PLACE_WRITING, PLACE_READY, PLACE_READING };
static struct { unsigned state; } place[RING];
static struct uio reply;
static int refs, maps, calls, fail;
enum { FAIL_ALLOC = 1, FAIL_ALIGN, FAIL_MAP, FAIL_VA, FAIL_COPY, FAIL_EXEC, FAIL_UNMAP, CLOSE_DURING_ALLOC };
static void lck_mtx_lock(int *l) { CHECK(!*l); *l = 1; }
static void lck_mtx_unlock(int *l) { CHECK(*l); *l = 0; }
static void wakeup(void *c) { (void)c; }
static void give_up(const char *why) { (void)why; broken = true; }
static bool kona_choice(void) { return choice; }
#define say(...) ((void)0)
static proc_t current_proc(void) { return &who; }
static int kauth_getuid(void) { return uid; }
static int proc_ppid(proc_t p) { (void)p; return parent; }
static int proc_pidversion(proc_t p) { (void)p; return version; }
static uint64_t proc_uniqueid(proc_t p) { (void)p; return id; }
static vnode_t proc_getexecutablevnode(proc_t p) { (void)p; return executable; }
static void *vfs_context_kernel(void) { return NULL; }
static int vnode_lookup(const char *path, int flags, vnode_t *v, void *ctx)
{
	CHECK(!strcmp(path, "/usr/libexec/cameracaptured") && flags == VNODE_LOOKUP_NOFOLLOW_ANY && !ctx);
	*v = &service;
	return 0;
}
static void vnode_put(vnode_t v) { (void)v; }
static int vnode_isreg(vnode_t v) { return v != NULL; }
static int vnode_vfsisrdonly(vnode_t v) { (void)v; return readonly; }
static void hakios_cache_flush(vm_offset_t from, vm_offset_t to)
{
	CHECK(!darwin_lock && from == ring + 2 * ring_place_bytes && to - from == ring_frame_bytes);
}
static user_ssize_t uio_resid(struct uio *io) { return io->n; }
static int uiomove(caddr_t bytes, int n, struct uio *io)
{
	CHECK(!darwin_lock && n == sizeof(io->reply) && io->n == n);
	if (fail == FAIL_COPY) return EFAULT;
	if (fail == FAIL_EXEC) version++;
	memcpy(&io->reply, bytes, (size_t)n);
	io->n = 0;
	calls++;
	return 0;
}
static unsigned sleeps;
static int msleep(void *channel, int *lock, int flags, const char *why, struct timespec *ts)
{
	CHECK(channel && lock == &darwin_lock && *lock && flags == PCATCH && why);
	CHECK(ts && !ts->tv_sec && ts->tv_nsec == 100000000);
	sleeps++;
	return EWOULDBLOCK;
}
#include "../drivers/board/alioth_camera_map.h"

void *hakios_cam_storage(uint64_t size, vm_offset_t *address)
{
	CHECK(size == ring_bytes && !darwin_lock);
	if (fail == FAIL_ALLOC) return NULL;
	if (fail == CLOSE_DURING_ALLOC) {
		kona_camera_close();
		CHECK(kona_camera_open(&who) == EBUSY && sleeps == 20);
	}
	*address = 0x40000000 + (fail == FAIL_ALIGN);
	refs++;
	return &refs;
}
void hakios_cam_drop(void *storage)
{
	CHECK(storage == &refs && refs > 0);
	refs--;
}
void *hakios_cam_readonly(void *storage, uint64_t offset, uint64_t length, uint64_t *out)
{
	CHECK(storage == &refs && refs && maps == 0 && !darwin_lock);
	CHECK(offset == 2 * ring_place_bytes && length == round_page(ring_frame_bytes));
	CHECK(offset + length == ring_bytes - PLACE_SPARE);
	if (fail == FAIL_MAP) return NULL;
	*out = 0x50000000 + (fail == FAIL_VA);
	refs++;
	maps++;
	return &maps;
}
bool hakios_cam_direct(uint32_t sid) { return sid == 17; }
bool hakios_cam_revoke(void *m)
{
	CHECK(m == &maps && maps == 1 && refs);
	maps--;
	refs--;
	return fail != FAIL_UNMAP;
}

static int lend(struct hakios_camera_frame *f)
{
	reply.n = sizeof(reply.reply);
	return kona_lend(f, 2, &reply);
}

int main(void)
{
	struct hakios_camera_frame f = { .magic = HAKIOS_CAMERA_MAGIC, .width = 4000, .height = 3000,
	    .header_bytes = sizeof(f), .stride = 5008, .format = 1, .chip = "IMX582", .gain_unity = 256,
	    .line_ns = 16466, .sequence = 10, .unused = HAKIOS_CAMERA_LOAN };
	struct hakios_camera_frame front = { .magic = HAKIOS_CAMERA_MAGIC, .width = 2592, .height = 1940,
	    .header_bytes = sizeof(front), .stride = 3248, .format = 1, .chip = "S5K3T2", .sensor = 1,
	    .line_ns = 16080, .sequence = 10, .unused = HAKIOS_CAMERA_LOAN, .bayer = 2, .gain_unity = 32,
	    .gain_max = 512, .frame_lines_min = 2064, .upside_down = 1, .darwin_front = 1, .focus = HAKIOS_CAMERA_NO_FOCUS, .margin = 40 };
	CHECK(hakios_camera_loan_shape(&front));
	front.stride = 5008; CHECK(!hakios_camera_loan_shape(&front)); front.stride = 3248;
	front.bayer = 0; CHECK(!hakios_camera_loan_shape(&front)); front.bayer = 2;
	front.sensor = 0; CHECK(!hakios_camera_loan_shape(&front)); front.sensor = 1;
	front.chip[5] = '3'; CHECK(!hakios_camera_loan_shape(&front)); front.chip[5] = '2';
	const struct hakios_camera_frame wide = { .magic = HAKIOS_CAMERA_MAGIC, .width = 3280, .height = 2464,
	    .header_bytes = sizeof(wide), .stride = 4112, .format = 1, .chip = "IMX355", .sensor = 2,
	    .line_ns = 13292, .sequence = 10, .unused = HAKIOS_CAMERA_LOAN, .bayer = 0, .gain_unity = 256, .gain_max = 4096,
	    .frame_lines_min = 2506, .darwin_front = HAKIOS_CAMERA_NONE, .focus = HAKIOS_CAMERA_NO_FOCUS, .margin = 40 };
	CHECK(hakios_camera_loan_shape(&wide));
	for (unsigned i = 0; i < 18; i++) {
		struct hakios_camera_frame o = wide;
		uint32_t *const word[] = { &o.width, &o.height, &o.stride, &o.format, &o.bayer, &o.line_ns, &o.gain_unity, &o.gain_max,
		    &o.frame_lines_min, &o.margin, &o.focus, &o.header_bytes };

		if (i < 12) ++*word[i];
		else if (i < 14) o.sensor = i - 12;             /* (its picture under another's number) */
		else if (i == 14) o.sensor = 3;
		else if (i == 15) o.chip[3] = '5';              /* IMX555 */
		else if (i == 16) o.upside_down = 1;
		else o.unused = 0;
		CHECK(!hakios_camera_loan_shape(&o));
	}
	struct hakios_camera_frame either = wide;
	either.darwin_front = 1;                                /* (the front module is there too) */
	CHECK(hakios_camera_loan_shape(&either));
	CHECK(hakios_camera_raw_bytes(0) == 15024000 && hakios_camera_raw_bytes(1) == 6301120 && hakios_camera_raw_bytes(2) == 10131968);
	CHECK(kona_live());
	fake = true; CHECK(!kona_live()); fake = false;
	level = 4; CHECK(!kona_live()); level = 5;
	kona = false; CHECK(!kona_live()); kona = true;
	CHECK(kona_camera_open(&other) == EPERM);
	uid = 0; CHECK(kona_camera_open(&who) == EPERM); uid = 501;
	parent = 2; CHECK(kona_camera_open(&who) == EPERM); parent = 1;
	executable = &other; CHECK(kona_camera_open(&who) == EPERM); executable = &service;
	readonly = false; CHECK(kona_camera_open(&who) == EPERM); readonly = true;
	CHECK(!kona_camera_open(&who));
	CHECK(kona_camera_open(&who) == EBUSY);
	lck_mtx_lock(&darwin_lock);
	kona_begin_request();
	kona_issue = KONA_INTERRUPTED;
	CHECK(!kona_can_retry(true)); /* never retry on the same descriptor */
	kona_end_request();
	CHECK(kona_check_read(sizeof(f)) == EPIPE && kona_check_read(sizeof(f)) == EPIPE);
	lck_mtx_unlock(&darwin_lock);
	kona_camera_close();
	CHECK(!kona_camera_open(&who) && !kona_check_read(sizeof(f)));
	version++; CHECK(kona_check_read(sizeof(f)) == EPERM); version--;
	id++; CHECK(kona_check_read(sizeof(f)) == EPERM); id--;
	CHECK(!kona_check_read(sizeof(f)));
	CHECK(kona_check_read(sizeof(f) + HAKIOS_CAMERA_RAW) == EINVAL);
	CHECK(kona_check_read(sizeof(reply.reply) - 1) == EINVAL);
	ring_place_bytes = round_page(ring_frame_bytes) + PLACE_SPARE;
	ring_bytes = RING * ring_place_bytes;
	/* A process can die with the worker between clock setup and
	 * publishing the ring. Even a matching process cannot open mid-drain. */
	darwin_wanted = true;
	lck_mtx_lock(&darwin_lock);
	kona_begin_request();
	lck_mtx_unlock(&darwin_lock);
	CHECK(!darwin_wanted && kona_loan.serving);
	fail = CLOSE_DURING_ALLOC;
	CHECK(!kona_storage_alloc(&ring) && !refs && !ring && !darwin_open);
	CHECK(kona_issue == KONA_OWNER_GONE && kona_can_retry(true) && !kona_can_retry(false));
	lck_mtx_lock(&darwin_lock);
	kona_end_request();
	lck_mtx_unlock(&darwin_lock);
	CHECK(!kona_loan.serving && !kona_loan.read_error && !kona_camera_open(&who));
	lck_mtx_lock(&darwin_lock);
	kona_begin_request();
	lck_mtx_unlock(&darwin_lock);
	fail = FAIL_ALLOC;
	CHECK(!kona_storage_alloc(&ring) && !refs && kona_issue == KONA_NO_PAGES);
	CHECK(kona_can_retry(true) && !kona_can_retry(false));
	broken = true;
	CHECK(!kona_can_retry(true));
	broken = false;
	lck_mtx_lock(&darwin_lock);
	kona_end_request();
	CHECK(kona_loan.read_error == ENOMEM && !broken);
	kona_loan.read_error = 0;
	kona_begin_request();
	lck_mtx_unlock(&darwin_lock);
	fail = FAIL_ALIGN;
	CHECK(!kona_storage_alloc(&ring) && !refs && !kona_can_retry(true));
	fail = 0;
	CHECK(kona_storage_alloc(&ring) && refs == 1 && ring);
	hakios_cam_drop(kona_storage_detach());
	ring = 0;
	lck_mtx_lock(&darwin_lock);
	kona_end_request();
	lck_mtx_unlock(&darwin_lock);
	CHECK(!kona_loan.read_error && !refs);

	/* The sensor is the owner's to choose, once an open and before its first read. */
	struct hakios_camera_command pick = { .command = HAKIOS_CAMERA_SENSOR, .a = 1, .b = ~0u };
	lck_mtx_lock(&darwin_lock);
	CHECK(kona_select_live(&pick) == EBUSY);        /* (a request was begun on this open) */
	lck_mtx_unlock(&darwin_lock);
	kona_camera_close();
	lck_mtx_lock(&darwin_lock);
	CHECK(kona_select_live(&pick) == EPERM);
	lck_mtx_unlock(&darwin_lock);
	CHECK(!kona_camera_open(&who) && !kona_loan.sensor);
	lck_mtx_lock(&darwin_lock);
	id++; CHECK(kona_select_live(&pick) == EPERM); id--;
	pick.a = 3; CHECK(kona_select_live(&pick) == EINVAL); pick.a = 1;
	pick.b = 0; CHECK(kona_select_live(&pick) == EINVAL); pick.b = ~0u;
	pick.c = 1; CHECK(kona_select_live(&pick) == EINVAL); pick.c = 0;
	pick.d = 1; CHECK(kona_select_live(&pick) == EINVAL); pick.d = 0;
	pick.bytes = 1; CHECK(kona_select_live(&pick) == EINVAL); pick.bytes = 0;
	broken = true; CHECK(kona_select_live(&pick) == EIO); broken = false;
	darwin_wanted = true; CHECK(kona_select_live(&pick) == EBUSY); darwin_wanted = false;
	darwin_streaming = true; CHECK(kona_select_live(&pick) == EBUSY); darwin_streaming = false;
	darwin_readers = 1; CHECK(kona_select_live(&pick) == EBUSY); darwin_readers = 0;
	kona_loan.serving = true; CHECK(kona_select_live(&pick) == EBUSY); kona_loan.serving = false;
	CHECK(!kona_loan.selected && !kona_loan.sensor && !kona_select_live(&pick) && kona_loan.sensor == 1);
	CHECK(kona_select_live(&pick) == EBUSY);
	lck_mtx_unlock(&darwin_lock);
	/* Its memory and its loans are the front module's shape, and no other's. No picture of it goes to the GPU. */
	CHECK(!kona_storage_alloc(&ring) && !refs);
	ring_frame_bytes = HAKIOS_CAMERA_FRONT_RAW;
	ring_place_bytes = round_page(ring_frame_bytes) + PLACE_SPARE;
	ring_bytes = RING * ring_place_bytes;
	CHECK(kona_storage_alloc(&ring) && refs == 1);
	lck_mtx_lock(&darwin_lock);
	darwin_readers = 1;
	place[2].state = PLACE_READING;
	CHECK(lend(&f) == EIO && !maps);                /* (the main one's frame on the front one's stream) */
	CHECK(!lend(&front) && maps && hakios_camera_lease_valid(&reply.reply) && reply.reply.bytes == HAKIOS_CAMERA_FRONT_RAW);
	struct hakios_camera_command loan = { .command = HAKIOS_CAMERA_GPU, .a = (uint32_t)reply.reply.token, .b = (uint32_t)(reply.reply.token >> 32), .c = 2, .d = 17 };
	CHECK(kona_lease_gpu(&loan) == EPERM && !kona_loan.gpu);
	loan.command = HAKIOS_CAMERA_RELEASE;
	loan.d = 0;
	CHECK(!kona_lease_release(&loan) && !maps && place[2].state == PLACE_FREE);
	darwin_readers = 0;
	void *front_ring = kona_storage_detach();
	lck_mtx_unlock(&darwin_lock);
	hakios_cam_drop(front_ring);
	ring = 0;
	calls = 0;
	kona_camera_close();
	CHECK(!kona_camera_open(&who) && !kona_loan.sensor && !kona_loan.selected && !refs);

	/* The ultra-wide module the same way: its own shape, and neither of the other two's. */
	pick.a = 2;
	lck_mtx_lock(&darwin_lock);
	CHECK(!kona_select_live(&pick) && kona_loan.sensor == 2 && kona_select_live(&pick) == EBUSY);
	lck_mtx_unlock(&darwin_lock);
	CHECK(ring_frame_bytes == HAKIOS_CAMERA_FRONT_RAW && !kona_storage_alloc(&ring) && !refs);
	ring_frame_bytes = HAKIOS_CAMERA_WIDE_RAW;
	ring_place_bytes = round_page(ring_frame_bytes) + PLACE_SPARE;
	ring_bytes = RING * ring_place_bytes;
	CHECK(round_page(ring_frame_bytes) == 10141696 && kona_storage_alloc(&ring) && refs == 1);
	lck_mtx_lock(&darwin_lock);
	darwin_readers = 1;
	place[2].state = PLACE_READING;
	CHECK(lend(&f) == EIO && lend(&front) == EIO && !maps);
	struct hakios_camera_frame lent = wide;
	CHECK(!lend(&lent) && maps && hakios_camera_lease_valid(&reply.reply) && reply.reply.bytes == HAKIOS_CAMERA_WIDE_RAW);
	reply.reply.bytes = HAKIOS_CAMERA_RAW; CHECK(!hakios_camera_lease_valid(&reply.reply));
	loan = (struct hakios_camera_command){ .command = HAKIOS_CAMERA_GPU, .a = (uint32_t)reply.reply.token, .b = (uint32_t)(reply.reply.token >> 32), .c = 2, .d = 17 };
	CHECK(kona_lease_gpu(&loan) == EPERM && !kona_loan.gpu);
	loan.command = HAKIOS_CAMERA_RELEASE;
	loan.d = 0;
	CHECK(!kona_lease_release(&loan) && !maps && place[2].state == PLACE_FREE);
	darwin_readers = 0;
	void *wide_ring = kona_storage_detach();
	lck_mtx_unlock(&darwin_lock);
	hakios_cam_drop(wide_ring);
	ring = 0;
	calls = 0;
	kona_camera_close();
	CHECK(!kona_camera_open(&who) && !kona_loan.sensor && !kona_loan.selected && !refs);
	ring_frame_bytes = HAKIOS_CAMERA_RAW;
	ring_place_bytes = round_page(ring_frame_bytes) + PLACE_SPARE;
	ring_bytes = RING * ring_place_bytes;

	for (fail = FAIL_ALLOC; fail <= FAIL_ALIGN; fail++) CHECK(!kona_storage_alloc(&ring) && !refs);
	fail = 0;
	ring_bytes--; CHECK(!kona_storage_alloc(&ring)); ring_bytes++;
	CHECK(kona_storage_alloc(&ring) && refs == 1);
	CHECK(!kona_storage_alloc(&ring) && refs == 1);
	lck_mtx_lock(&darwin_lock);
	darwin_readers = 1;
	place[2].state = PLACE_WRITING; CHECK(lend(&f) == EIO);
	place[2].state = PLACE_READING;
	CHECK(kona_lend(&f, 3, &reply) == EIO);
	f.stride = 5000; CHECK(lend(&f) == EIO); f.stride = 5008;
	f.chip[0] = 'X'; CHECK(lend(&f) == EIO); f.chip[0] = 'I';
	f.magic[0] = 'X'; CHECK(lend(&f) == EIO); f.magic[0] = 'R';
	ring_bytes--; CHECK(lend(&f) == EIO); ring_bytes++;
	for (fail = FAIL_MAP; fail <= FAIL_EXEC; ++fail) {
		CHECK(lend(&f) != 0 && !maps && refs == 1 && !kona_loan.publishing);
		if (fail == FAIL_EXEC) version--;
	}
	CHECK(calls == 1);
	fail = 0;
	kona_loan.token = UINT32_MAX;
	CHECK(!lend(&f) && maps && refs == 2 && calls == 2);
	CHECK(kona_check_read(sizeof(f)) == EBUSY && lend(&f) == EBUSY);
	struct hakios_camera_lease *l = &reply.reply;
	CHECK(hakios_camera_lease_valid(l) && l->address == 0x50000000 && l->bytes == 15024000 && l->slot == 2);
	CHECK(l->token == (1ull << 32));
	struct hakios_camera_command c = { .command = HAKIOS_CAMERA_RELEASE, .b = 1, .c = 2 };
	c.b = 0; CHECK(kona_lease_release(&c) == EINVAL); c.b = 1;
	c.c = 1; CHECK(kona_lease_release(&c) == EINVAL); c.c = 2;
	id++; CHECK(kona_lease_release(&c) == EPERM); id--;
	CHECK(place[2].state == PLACE_READING && maps == 1);
	struct hakios_camera_command g = c;
	g.command = HAKIOS_CAMERA_GPU;
	CHECK(kona_lease_gpu(&g) == EBUSY);
	g.d = 91; CHECK(kona_lease_gpu(&g) == EINVAL && !kona_loan.gpu);
	g.d = 17;
	g.a++; CHECK(kona_lease_gpu(&g) == EINVAL); g.a--;
	g.c--; CHECK(kona_lease_gpu(&g) == EINVAL); g.c++;
	id++; CHECK(kona_lease_gpu(&g) == EPERM); id--;
	CHECK(!kona_lease_gpu(&g) && kona_lease_gpu(&g) == EBUSY);
	CHECK(kona_lease_release(&c) == EBUSY && maps && place[2].state == PLACE_READING);
	g.d = 0;
	CHECK(!kona_lease_gpu(&g) && !kona_lease_release(&c) && !maps && place[2].state == PLACE_FREE);
	CHECK(kona_lease_release(&c) == EINVAL);
	place[2].state = PLACE_READING;
	CHECK(!lend(&f));
	CHECK(kona_lease_release(&c) == EINVAL);
	void *storage = kona_storage_detach();
	lck_mtx_unlock(&darwin_lock);
	hakios_cam_drop(storage);
	CHECK(maps == 1 && refs == 1 && !kona_storage_alloc(&ring));
	lck_mtx_lock(&darwin_lock);
	place[2].state = PLACE_WRITING;
	c.a = 1;
	CHECK(!kona_lease_release(&c) && !maps && !refs && place[2].state == PLACE_WRITING);
	lck_mtx_unlock(&darwin_lock);
	CHECK(kona_storage_alloc(&ring));
	lck_mtx_lock(&darwin_lock);
	place[2].state = PLACE_READING;
	CHECK(!lend(&f));
	lck_mtx_unlock(&darwin_lock);
	kona_camera_close();
	CHECK(!maps && !darwin_open && !kona_owner() && refs == 1);
	CHECK(kona_camera_open(&who) == EBUSY);
	hakios_cam_drop(kona_storage_detach());
	darwin_readers = 0;
	CHECK(!kona_camera_open(&who) && kona_storage_alloc(&ring));
	lck_mtx_lock(&darwin_lock);
	place[2].state = PLACE_READING;
	darwin_readers = 1;
	CHECK(!lend(&f));
	if (getenv("TEST_LOST_FENCE")) {
		g.a = (uint32_t)l->token; g.d = 17;
		CHECK(!kona_lease_gpu(&g));
		lck_mtx_unlock(&darwin_lock);
		kona_camera_close();
		hakios_cam_drop(kona_storage_detach());
		CHECK(maps && refs == 1 && !darwin_open && broken && place[2].state == PLACE_READING);
		return 0;
	}
	fail = FAIL_UNMAP;
	c.a = (uint32_t)l->token;
	CHECK(kona_lease_release(&c) == EIO && broken && place[2].state == PLACE_READING);

	/* A fault is final at once where there is one module. With a choice it is the session's until that is down, unless memory is still
	 * lent, and then no module's reader is let in. */
	for (unsigned i = 0; i < 16; i++) {
		broken = i & 1;
		choice = i & 2;
		kona_loan.serving = i & 4;
		kona_loan.lost = i & 8;
		CHECK(kona_ended() == (broken && !(choice && kona_loan.serving && !kona_loan.lost)));
		leaving = true;
		CHECK(kona_ended());
		leaving = false;
	}
	lck_mtx_unlock(&darwin_lock);
	kona_camera_close();
	hakios_cam_drop(kona_storage_detach());
	CHECK(!maps && !refs && !darwin_open);
	printf("alioth_camera_map_test: %u checks passed\n", checks);
	return 0;
}
