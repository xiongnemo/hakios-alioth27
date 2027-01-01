/*
 * The sensor DSP started, linked, served, read and stopped (drivers/board/slpi.c with slpi_rpc.h, dsp_link.h and the
 * hub's client, ssc.c), all of it unchanged and as a boot runs it: hakios_slpi_init() with slpi_step=4 to 8, on a model of
 * the registers it touches -- the doorbells, the always-on processor's mailbox, RPMh's command slots, the SMMU --, of the
 * shared memory, and of TrustZone, whose "start" sets a sensor DSP going that this file plays on a thread of its own:
 * SMP2P, GLINK, QRTR, FastRPC through the SMMU's tables, a start-up that reads the sensors' files as the real one was
 * seen to, and the sensor hub behind it. What is tested: each step does its part and nothing of the next; however a step
 * ends, and wherever the run ends, the DSP is asked to stop, shut down once and only if it was started, its rails given
 * back, "off" said and the SMMU put back; on a panic's way that is done without a lock; the sensors reach the system with
 * slpi_step=8 alone; and lengths of the DSP's that are not true are not believed. Every id, file and value here is made up.
 *
 *   slpi_start_test SCENARIO       one scenario a process: the driver keeps its state in statics
 */
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include "fakekernel.h"

extern char log_text[];

#pragma GCC diagnostic ignored "-Wformat"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define __offsetof offsetof
#define KERNEL 1
#define HAKIOS_MMIO_TEST 1
#define PAGE_SHIFT 14
typedef unsigned int ppnum_t;

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)
#define WAIT_FOR(cond, ms) do { for (int waited = 0; !(cond) && waited < (ms); waited += 5) usleep(5000); } while (0)

/* On a panic's way back the other processors stand still: here the driver's other threads do, where they next look. */
static volatile bool in_quiesce;
static pthread_t quiescer;
static unsigned quiesce_locks;

static void
stand_still(void)
{
	while (in_quiesce && !pthread_equal(pthread_self(), quiescer)) {
		pause();
	}
}

static void
test_lock(lck_mtx_t *lock)
{
	stand_still();
	quiesce_locks += in_quiesce;
	pthread_mutex_lock(&lock->mutex);
}
#undef lck_mtx_lock
#define lck_mtx_lock(lock) test_lock(lock)

/* the hub's client first, two names of its own kept apart from the driver's */
#define tell ssc_tell
#define sleep_ms ssc_sleep_ms
#include "board/ssc.c"
#undef tell
#undef sleep_ms
#include "board/board.c"
#include "board/soc.c"
#include "board/scm.h"
static int test_scm(uint64_t function, uint64_t arguments, uint64_t first, uint64_t second, uint64_t third, uint64_t *answer);
#define hakios_scm_call test_scm
#define SLPI_WATCH_US 60000ull
bool hakios_alioth_dark(void) { abort(); } /* no display policy during bring-up */
#include "board/slpi.c"
#undef hakios_scm_call
#undef printf

static unsigned als_reports;
void hakios_als_report(uint32_t millilux __unused, const char *source __unused) { als_reports++; }

/* ---- the registers ------------------------------------------------------------------------------------ */

#define IPCC_AT         0x00408000u
#define AOSS_AT         0x0c300000u
#define LOCK_AT         0x01f43000u
#define RSC_AT          0x18220000u
#define SMMU_AT         0x15000000u
#define SMEM_BYTES      0x200000u
#define DSP_BYTES       0x02f00000u

static pthread_mutex_t model = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *smem_bytes, *db_bytes, *dsp_bytes;
static uint32_t pending[8], rung[8][4];         /* who rang us; how often we rang whom (client, signal) */
static unsigned pending_count;
static bool heard[2];                           /* the sensor DSP's signals 0 and 2 enabled */
static uint32_t aoss_words[0x100], rsc_words[0x4000], smmu_words[0x40000], smmu_first[0x40000], lock_owner;
static bool mailbox_deaf;
static char aop_said[8][64];
static unsigned aop_messages, smmu_writes;
static uint32_t rail_asked[16][2];              /* lcx, lmx */
static unsigned rail_requests;

static bool
in_smem(vm_offset_t at)
{
	return smem_bytes != NULL && at >= (vm_offset_t)smem_bytes && at < (vm_offset_t)smem_bytes + SMEM_BYTES;
}

uint32_t
hakios_test_rd(vm_offset_t at)
{
	uint32_t value = 0;

	stand_still();
	if (in_smem(at)) {
		return __atomic_load_n((uint32_t *)at, __ATOMIC_SEQ_CST);
	}
	pthread_mutex_lock(&model);
	if (at == IPCC_AT + IPCC_RECEIVED) {
		value = pending_count ? pending[0] : IPCC_NOBODY;
	} else if (at >= AOSS_AT && at < AOSS_AT + 0x400) {
		value = aoss_words[(at - AOSS_AT) / 4];
	} else if (at == LOCK_AT) {
		value = lock_owner;
	} else if (at >= RSC_AT && at < RSC_AT + 0x10000) {
		value = at == RSC_AT + 0xd00 + 0x18 ? 1 : rsc_words[(at - RSC_AT) / 4];
	} else if (at >= SMMU_AT && at < SMMU_AT + 0x100000) {
		value = smmu_words[(at - SMMU_AT) / 4];
	} else {
		CHECK(false, "a read of nobody's register %#lx", at);
	}
	pthread_mutex_unlock(&model);
	return value;
}

/* The always-on processor when it is rung: it follows our side of the mailbox, and takes a message. */
static void
aop_rung(void)
{
	uint32_t box = aoss_words[QMP_OUR_BOX / 4];

	if (mailbox_deaf) {
		return;
	}
	aoss_words[QMP_OUR_LINK_ACK / 4] = aoss_words[QMP_OUR_LINK / 4];
	aoss_words[QMP_THEIR_CHANNEL / 4] = aoss_words[QMP_OUR_CHANNEL / 4];
	aoss_words[QMP_OUR_CHANNEL_ACK / 4] = aoss_words[QMP_THEIR_CHANNEL_ACK / 4];
	if (aoss_words[box / 4] != 0) {
		memcpy(aop_said[aop_messages++ % 8], &aoss_words[box / 4 + 1], 64);
		aoss_words[box / 4] = 0;
	}
}

void
hakios_test_wr(vm_offset_t at, uint32_t value)
{
	stand_still();
	if (in_smem(at)) {
		__atomic_store_n((uint32_t *)at, value, __ATOMIC_SEQ_CST);
		return;
	}
	pthread_mutex_lock(&model);
	if (at == IPCC_AT + IPCC_SEND) {
		rung[value >> 16 & 7][value & 3]++;
		if (value >> 16 == IPCC_AOP) {
			aop_rung();
		}
	} else if (at == IPCC_AT + IPCC_ENABLE || at == IPCC_AT + IPCC_DISABLE) {
		CHECK(value >> 16 == 4 && ((value & 0xffff) == 0 || (value & 0xffff) == 2), "somebody else's doorbell: %#x", value);
		heard[(value & 0xffff) / 2] = at == IPCC_AT + IPCC_ENABLE;
	} else if (at == IPCC_AT + IPCC_CLEAR) {
		CHECK(pending_count != 0 && value == pending[0] && value >> 16 == 4, "cleared: %#x", value);
		memmove(pending, pending + 1, --pending_count * sizeof(pending[0]));
	} else if (at >= AOSS_AT && at < AOSS_AT + 0x400) {
		aoss_words[(at - AOSS_AT) / 4] = value;
	} else if (at == LOCK_AT) {
		lock_owner = value == 0 || lock_owner == 0 ? value : lock_owner;
	} else if (at >= RSC_AT + 0xd00 && at < RSC_AT + 0xd00 + 672) {
		uint32_t *tcs = rsc_words + 0xd00 / 4;

		tcs[(at - RSC_AT - 0xd00) / 4] = value;
		if (at == RSC_AT + 0xd00 + 0x14 && (value & 1u << 24)) {
			CHECK(tcs[0x34 / 4] == 0x30030 && tcs[0x48 / 4] == 0x30040 && tcs[0x1c / 4] == 3, "the two rails: %#x %#x", tcs[0x34 / 4],
			    tcs[0x48 / 4]);
			rail_asked[rail_requests % 16][0] = tcs[0x38 / 4];
			rail_asked[rail_requests++ % 16][1] = tcs[0x4c / 4];
			tcs[1] = 1;
		} else if (at == RSC_AT + 0xd00 + 8) {
			tcs[1] = 0;
		}
	} else if (at >= SMMU_AT && at < SMMU_AT + 0x100000) {
		if (at >= SMMU_AT + 0x80000 && at % 0x1000 == SMMU_CB_FSR) {
			value = smmu_words[(at - SMMU_AT) / 4] & ~value;        /* (what it refused, cleared by writing it back) */
		}
		smmu_words[(at - SMMU_AT) / 4] = value;
		smmu_writes++;
	} else {
		CHECK(false, "a write to nobody's register %#lx: %#x", at, value);
	}
	pthread_mutex_unlock(&model);
}

vm_offset_t
ml_io_map(vm_offset_t phys, vm_size_t size __unused)
{
	CHECK(!in_quiesce, "nothing is mapped on a panic's way");
	return phys;
}

static unsigned maps, unmaps;

vm_offset_t
ml_io_map_unmappable(vm_offset_t phys, vm_size_t size, unsigned int flags)
{
	CHECK(flags == VM_WIMG_WCOMB && !in_quiesce, "how, and when");
	maps++;
	return phys == 0x80900000 && size == SMEM_BYTES ? (vm_offset_t)smem_bytes : phys == 0x80860000 && size == 0x20000 ?
	       (vm_offset_t)db_bytes : phys == 0x88c00000 && size == DSP_BYTES ? (vm_offset_t)dsp_bytes : 0;
}

void ml_io_unmap(vm_offset_t at __unused, vm_size_t size __unused) { unmaps++; }
uint64_t kvtophys(vm_offset_t va) { return va; }
boolean_t pmap_valid_page(ppnum_t pn __unused) { return false; }
void hakios_rpmh_lock(void) { lck_mtx_lock(&hakios_rsc_lock); }
void hakios_rpmh_unlock(void) { lck_mtx_unlock(&hakios_rsc_lock); }

/* memory the driver has asked for and not given back */
static int kernel_memory;

int
kmem_alloc(void *map, vm_offset_t *address, vm_size_t size, int flags, int tag)
{
	__atomic_fetch_add(&kernel_memory, 1, __ATOMIC_SEQ_CST);
	return kmem_alloc_contig(map, address, size, PAGE_MASK, 0, 0, flags, tag);
}

void
kmem_free(void *map __unused, vm_offset_t address, vm_size_t size)
{
	CHECK(!in_quiesce, "no memory is given back on a panic's way");
	__atomic_fetch_sub(&kernel_memory, 1, __ATOMIC_SEQ_CST);
	memset((void *)address, 0xdd, size);    /* (whoever still looks sees it) */
	free((void *)address);
}

/* ---- the small image ---- */

enum { TABLE_BYTES = MDT_ELF_HEADER + 4 * MDT_SEGMENT, HASHES = 40 };
static uint8_t mdt[TABLE_BYTES + HASHES], first_part[0x1804], second_part[0x7c];
#define DIR_CONFIG      "vendor/etc/sensors/config"
#define FILE_BYTES      "{\"made\":\"up\"}"
static uint8_t registry[1024];
static size_t registry_size;

static void
registry_adds(const char *key, const char *data)
{
	uint32_t n = (uint32_t)strlen(key) + 1, length = (uint32_t)strlen(data);

	if (registry_size == 0) {
		memcpy(registry, "SLPIFW01", 8);
		registry_size = 12;
	}
	registry[8]++;
	registry[registry_size] = (uint8_t)n;
	memcpy(registry + registry_size + 1, &length, 4);
	memcpy(registry + registry_size + 5, key, n);
	memcpy(registry + registry_size + 5 + n, data, length);
	registry_size += 5 + n + length;
}

dev_t mdevlookup(int disk __unused) { return (dev_t)1; }

const uint8_t *
hakios_image_plain_file(int disk, const char *dir, const char *name, uint64_t *size)
{
	CHECK(disk == 1 && !strcmp(dir, "fw"), "from the small image");
	*size = !strcmp(name, "slpi.mdt") ? sizeof(mdt) : !strcmp(name, "slpi.b02") ? sizeof(first_part) : !strcmp(name, "slpi.b03") ?
	    sizeof(second_part) : !strcmp(name, "slpi.registry") ? registry_size : 0;
	return *size == 0 ? NULL : *size == sizeof(mdt) ? mdt : *size == sizeof(first_part) ? first_part : *size == sizeof(second_part) ?
	       second_part : registry;
}

/* ---- the sensor DSP ----------------------------------------------------------------------------------- */

static struct {
	bool never_up, dies, deaf_to_stop, says_nonsense, bad_lengths, no_files_wanted;
} as;                                           /* what this scenario's DSP is like */
static volatile bool dsp_on;
static pthread_t dsp_thread;
static uint32_t smp2p_at, descriptor_at, ours_at, theirs_at;    /* where its items and our queue are in the shared memory */
static volatile bool stop_seen, files_read;
static unsigned calls_checked;                  /* answers of ours the DSP has looked at and found right */

static uint32_t dsp_smem(uint32_t at) { return __atomic_load_n((uint32_t *)(smem_bytes + at), __ATOMIC_SEQ_CST); }
static void dsp_smem_set(uint32_t at, uint32_t value) { __atomic_store_n((uint32_t *)(smem_bytes + at), value, __ATOMIC_SEQ_CST); }

static void
dsp_rings(uint32_t signal)
{
	uint32_t who = 4u << 16 | signal;
	bool there = false;

	pthread_mutex_lock(&model);
	for (unsigned i = 0; i < pending_count; i++) {
		there = there || pending[i] == who;
	}
	if (!there && heard[signal / 2] && pending_count < 8) {
		pending[pending_count++] = who;
	}
	pthread_mutex_unlock(&model);
}

/* An item of our partition, found, or made by the DSP at its mark if `bytes' says how long. */
#define PARTITION       0x17f000u
static uint32_t
dsp_item(uint32_t item, uint32_t bytes)
{
	const struct hakios_smem area = { smem_bytes, SMEM_BYTES };
	struct smem_partition *header = (struct smem_partition *)(smem_bytes + PARTITION);
	struct smem_entry entry = { .canary = SMEM_CANARY, .item = (uint16_t)item, .size = (bytes + 7) & ~7u,
		                    .padding_data = (uint16_t)(((bytes + 7) & ~7u) - bytes) };
	uint32_t size = 0, at = hakios_smem_item(&area, 0, 3, item, &size);

	if (at != 0 || bytes == 0) {
		return at;
	}
	at = header->free_uncached;
	memcpy(smem_bytes + PARTITION + at, &entry, sizeof(entry));
	header->free_uncached = at + (uint32_t)sizeof(entry) + entry.size;
	return PARTITION + at + (uint32_t)sizeof(entry);
}

/* A message into the DSP's queue, and the head moved. */
static void
dsp_says(uint16_t command, uint16_t param1, uint32_t param2, const void *more, uint32_t more_length)
{
	struct glink_message message = { command, param1, param2 };
	uint32_t head = dsp_smem(descriptor_at + GLINK_THEIR_HEAD), bytes = (8 + more_length + 7) & ~7u;

	for (unsigned ms = 0; ms < 2000 && dsp_on && glink_queue_room(head, dsp_smem(descriptor_at + GLINK_THEIR_TAIL), 0x4000) < bytes; ms++) {
		usleep(1000);
	}
	head = glink_queue_after(head, glink_queue_put(smem_bytes + theirs_at, 0x4000, head, &message, 8, more, more_length), 0x4000);
	dsp_smem_set(descriptor_at + GLINK_THEIR_HEAD, head);
	dsp_rings(0);
}

static void
dsp_opens(uint16_t channel, const char *name)
{
	char padded[40] = { 0 };

	strcpy(padded, name);
	dsp_says(GLINK_OPEN, channel, (uint32_t)strlen(name) + 1, padded, ((uint32_t)strlen(name) + 1 + 7) & ~7u);
}

/* what the driver has given the DSP to send into, by our number for the channel and the intent's */
static struct { uint32_t size; bool used; } given[3][25];

/* a packet on a channel (ours: our number for it; its: the DSP's) into the smallest free intent that holds it */
static void
dsp_sends(unsigned ours, uint16_t its, const void *data, uint32_t length)
{
	uint8_t more[1024] = { 0 };
	const uint32_t words[2] = { length, 0 };
	unsigned best = 0;

	for (unsigned i = 1; i < 25; i++) {
		if (given[ours][i].size >= length && !given[ours][i].used && (best == 0 || given[ours][i].size < given[ours][best].size)) {
			best = i;
		}
	}
	if (best == 0) {
		return;                 /* (a sample more or less) */
	}
	given[ours][best].used = true;
	memcpy(more, words, 8);
	memcpy(more + 8, data, length);
	dsp_says(GLINK_DATA, its, best, more, 8 + length);
}

/* ---- its router (node 9), and the sensor hub on port 11 ---- */

#define ITS_RPC         2u                      /* the DSP's numbers for the two channels it is answered on */
#define ITS_ROUTER      3u

static void
router_sends(uint32_t type, uint32_t from, uint32_t to, const void *data, uint32_t length)
{
	uint8_t packet[600] = { 0 };
	const struct qrtr_header header = { 1, type, 9, from, 0, length, QRTR_US, to };

	memcpy(packet, &header, sizeof(header));
	memcpy(packet + sizeof(header), data, length);
	dsp_sends(1, ITS_ROUTER, packet, (uint32_t)sizeof(header) + ((length + 3) & ~3u));
}

static struct {
	const char *type;
	uint8_t id;                             /* 0: the hub has none */
	bool asked, streams;
} hub_has[] = { { "ambient_light", 7 }, { "accel", 5 }, { "gyro", 6 }, { "mag", 8 }, { "proximity", 0 }, { "pedometer", 9 }, { "pickup", 0 } };
#define HUB_HAS         (sizeof(hub_has) / sizeof(hub_has[0]))
static uint32_t hub_port;                       /* its client's port */
static unsigned hub_disabled;

/* A report of one event (as workbench/ssc_test.c builds one): from the lookup (id 0) or a sensor. */
static void
hub_reports(unsigned id, unsigned message, const uint8_t *body, size_t n)
{
	uint8_t packet[256];
	const uint8_t head[] = { 4, 0, 0, id ? 0x22 : 0x21, 0, (uint8_t)(54 + n), 0, 1, 8, 0, 42, 0, 0, 0, 0, 0, 0, 0,
		2, (uint8_t)(40 + n), 0, (uint8_t)(38 + n), 0, 0x0a, 18, 9, (uint8_t)id, 0, 0, 0, 0, 0, 0, 0, 0x11, 0x20, 0, 0, 0, 0, 0, 0, 0,
		0x12, (uint8_t)(16 + n), 0x0d, (uint8_t)message, (uint8_t)(message >> 8), 0, 0, 0x11, 6, 0, 0, 0, 0, 0, 0, 1, 0x1a, (uint8_t)n };

	memcpy(packet, head, sizeof(head));
	if (id == 0) {
		memset(packet + 26, 0xab, 8);
		memset(packet + 35, 0xab, 8);
	}
	memcpy(packet + sizeof(head), body, n);
	router_sends(QRTR_DATA, 11, hub_port, packet, (uint32_t)(sizeof(head) + n));
}

/* What the hub has under a type; none before the registry has been read, as the real one. */
static void
hub_names(unsigned i)
{
	uint8_t body[64] = { 10 };
	const uint8_t entry[] = { 0x12, 18, 9, hub_has[i].id, 0, 0, 0, 0, 0, 0, 0, 0x11, 0x20, 0, 0, 0, 0, 0, 0, 0 };
	size_t n = strlen(hub_has[i].type);

	body[1] = (uint8_t)n;
	memcpy(body + 2, hub_has[i].type, n);
	memcpy(body + 2 + n, entry, sizeof(entry));
	hub_reports(0, 768, body, 2 + n + (files_read && hub_has[i].id ? sizeof(entry) : 0));
}

static void
hub_asked(const uint8_t *request, uint32_t length)
{
	const uint8_t ack[] = { 2, request[1], request[2], 0x20, 0, 25, 0, 2, 4, 0, 0, 0, 0, 0, 0x10, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0x11, 4, 0, 0, 0, 0, 0 };
	uint32_t message;

	CHECK(length >= 45 && request[0] == 0 && request[3] == 0x20, "a request of %u bytes", length);
	memcpy(&message, request + 33, 4);
	router_sends(QRTR_DATA, 11, hub_port, ack, sizeof(ack));
	for (unsigned i = 0; i < HUB_HAS; i++) {
		if (message == 512 && request[48] == strlen(hub_has[i].type) && !memcmp(request + 49, hub_has[i].type, request[48])) {
			hub_has[i].asked = true;
			hub_names(i);
		} else if (message != 512 && hub_has[i].id != 0 && request[15] == hub_has[i].id) {
			hub_has[i].streams = message == 513 || message == 514;
			hub_disabled += message == 10;
		}
	}
}

static void
router_told(const uint8_t *data, uint32_t length)
{
	static const uint32_t services[][4] = { { 66, 1 | 90 << 8, 9, 3 }, { 400, 1, 9, 11 }, { 15, 1 | 48 << 8, 9, 1 } };
	struct qrtr_header header;

	memcpy(&header, data, sizeof(header));
	CHECK(header.version == 1 && header.size + sizeof(header) <= length, "a datagram");
	if (header.type == QRTR_HELLO) {
		for (unsigned i = 0; i < 3; i++) {
			const struct qrtr_control control = { QRTR_NEW_SERVER, { services[i][0], services[i][1], services[i][2], services[i][3] } };

			router_sends(QRTR_NEW_SERVER, QRTR_CONTROL, QRTR_CONTROL, &control, sizeof(control));
		}
	} else if (header.type == QRTR_DATA && header.to_port == 11) {
		hub_port = header.from_port;
		hub_asked(data + sizeof(header), header.size);
	}
}

/* ---- FastRPC: our calls, read and answered through the SMMU's tables ---- */

/* `length' bytes at the DSP's address, read or written page by page as the tables say. */
static bool
dsp_memory(uint64_t address, void *buffer, uint32_t length, bool write)
{
	uint8_t *at = buffer;

	for (uint32_t done = 0; done < length;) {
		uint32_t n = 4096 - (uint32_t)((address + done) & 0xfff), context = ~0u;
		uint64_t a = address + done, entry;

		n = n > length - done ? length - done : n;
		pthread_mutex_lock(&model);
		for (unsigned m = 0; m < 0x57; m++) {
			if (smmu_words[(0x800 + 4 * m) / 4] == (0x80000000u | 0x541)) {
				context = smmu_words[(0xc00 + 4 * m) / 4];
			}
		}
		if (context < 0x4a) {
			const uint32_t *bank = smmu_words + (128 + context) * 0x400;

			entry = (bank[0] & 1) ? ((uint64_t)bank[0x24 / 4] << 32 | bank[0x20 / 4]) & 0xffffffffffffull : 0;
		} else {
			entry = 0;
		}
		pthread_mutex_unlock(&model);
		for (int shift = 30; shift >= 12 && entry != 0; shift -= 9) {
			entry = ((uint64_t *)(uintptr_t)(entry & ~0xfffull))[(a & 0xffffffff) >> shift & 0x1ff];
			entry = entry & 1 ? entry & 0xfffffffff000ull : 0;
		}
		if (a >> 32 != 1 || entry == 0) {
			CHECK(false, "the SMMU refuses %#llx", (unsigned long long)a);
			return false;
		}
		if (write) {
			memcpy((uint8_t *)(uintptr_t)entry + (a & 0xfff), at + done, n);
		} else {
			memcpy(at + done, (uint8_t *)(uintptr_t)entry + (a & 0xfff), n);
		}
		done += n;
	}
	return true;
}

/* The DSP's own calls, one at a time in the order of its start: what it asks next, once it has looked at the last answer. */
static unsigned script_at, names_listed;
static uint32_t script_fd;
static uint8_t request[8192];
static uint32_t request_bytes;

static void
script_arg(const void *data, uint32_t size)
{
	uint32_t at = size ? (request_bytes + 4 + 7) & ~7u : request_bytes + 4;

	memcpy(request + request_bytes, &size, 4);
	memcpy(request + at, data, size);
	request_bytes = at + size;
}

#define SC(method, in, out) ((uint32_t)(method) << 24 | (uint32_t)(in) << 16 | (uint32_t)(out) << 8)
#define SCRATCH "/mnt/vendor/persist/sensors/registry/registry/../temp.json"

static bool
script(const uint32_t told[4], const uint8_t *answer, uint32_t *handle, uint32_t *scalars)
{
	static const char made[] = "/mnt/vendor/persist/sensors/registry/registry/made";
	const char *file = "/" DIR_CONFIG "/a.json", *how = "r", *open = NULL;
	uint32_t word[80] = { 0 }, expected = script_at == 0 ? ~0u : script_at == 9 ? 1 : script_at == 2 && as.bad_lengths ? 14 : 0;

	memcpy(word, answer, told[2] < sizeof(word) ? told[2] : sizeof(word));
	CHECK(told[1] == expected && told[3] == 4096, "call %u: answered with %d", script_at, (int)told[1]);
	calls_checked += told[1] == expected;
	request_bytes = 0;
	*handle = 1;
	switch (script_at++) {
	case 0: {
		uint32_t in[2] = { 9, 255 };

		*handle = 0;
		*scalars = SC(0, 2, 2);
		script_arg(in, 8);
		script_arg("apps_std", 9);
		return true;
	}
	case 1:
		CHECK(told[2] == 24 + 255 && word[2] == 1, "apps_std is handle %u", word[2]);
		if (as.bad_lengths) {   /* a request longer than there is room for */
			request_bytes = 5000;
			*scalars = SC(4, 1, 2);
			return true;
		}
		script_at++;            /* fall through */
	case 2: {
		uint32_t in = sizeof("/" DIR_CONFIG);

		*scalars = SC(26, 2, 1);
		script_arg(&in, 4);
		script_arg("/" DIR_CONFIG, in);
		script_at = 3;
		return true;
	}
	case 3:
		script_fd = word[2];    /* fall through */
	case 4:
		if (script_at == 5) {
			names_listed += word[2 + 65] == 0;
			if (word[2 + 65] != 0) {
				uint32_t in[2] = { script_fd, 0 };

				*scalars = SC(27, 1, 0);
				script_arg(in, 8);
				return true;
			}
		}
		{
			uint32_t in[2] = { script_fd, 0 };

			*scalars = SC(28, 1, 1);
			script_arg(in, 8);
			script_at = 4;
			return true;
		}
	case 5: {
		uint32_t in[2] = { 31, (uint32_t)strlen(file) + 1 };

		*scalars = SC(31, 2, 1);
		script_arg(in, 8);
		script_arg(file, in[1]);
		return true;
	}
	case 6:
		CHECK(told[2] == 104 && word[2 + 10] == strlen(FILE_BYTES), "stat: %u bytes", word[2 + 10]);
		open = file;
		break;
	case 7: {
		uint32_t in[2] = { script_fd = word[2], 200 };

		*scalars = SC(4, 1, 2);
		script_arg(in, 8);
		return true;
	}
	case 8:
		CHECK(told[2] == 224 && word[2] == strlen(FILE_BYTES) && word[3] == 1 && !memcmp(&word[6], FILE_BYTES, word[2]), "the file's bytes");
		open = "oemconfig.so";
		break;
	case 9:
		open = SCRATCH, how = "w";
		break;
	case 10: {
		uint32_t in[2] = { script_fd = word[2], 5 };

		*scalars = SC(5, 2, 1);
		script_arg(in, 8);
		script_arg("12345", 5);
		return true;
	}
	case 11:
		CHECK(word[2] == 5, "written: %u", word[2]);
		*scalars = SC(3, 1, 0);
		script_arg(&script_fd, 4);
		return true;
	case 12: {
		uint32_t in[3] = { 33, sizeof(SCRATCH), sizeof(made) };

		*scalars = SC(31, 3, 0);
		script_arg(in, 12);
		script_arg(SCRATCH, sizeof(SCRATCH));
		script_arg(made, sizeof(made));
		return true;
	}
	default:
		return false;           /* its start is over: next2 is held, as the real one holds it */
	}
	{
		uint32_t in[4] = { 4, 2, (uint32_t)strlen(open) + 1, 2 };

		*scalars = SC(19, 5, 1);
		script_arg(in, 16);
		script_arg("ENV", 4);
		script_arg(";", 2);
		script_arg(open, in[2]);
		script_arg(how, 2);
	}
	return true;
}

static bool attached, listener_open, registered, listening;

static void
rpc_asked(const uint8_t *data, uint32_t length)
{
	struct rpc_message m;
	uint8_t head[RPC_META(4)], in0[4096] = { 0 }, reply[4096] = { 0 };
	struct rpc_remote *remote = (struct rpc_remote *)head;
	struct { uint64_t context; int32_t result, pad; } answer = { 0 };
	uint32_t n, at[4] = { 0 };
	uint64_t place[4] = { 0 };

	CHECK(length == sizeof(m) && sizeof(m) == 40, "a call of %u bytes", length);
	memcpy(&m, data, sizeof(m));
	n = (m.scalars >> 16 & 0xff) + (m.scalars >> 8 & 0xff);
	CHECK((m.context & 0xf) == 2 && n <= 4, "for the sensors' process");
	answer.context = m.context;
	if (n != 0) {
		if (!dsp_memory(m.address, head, RPC_META(n), false)) {
			return;
		}
		for (unsigned i = 0; i < n; i++) {
			const struct rpc_page *page = (struct rpc_page *)((struct rpc_list *)(remote + n) + n) + i;

			at[i] = (uint32_t)remote[i].length;
			place[i] = page->address + (remote[i].at & 0xfff);
			CHECK(at[i] == 0 || place[i] + at[i] <= page->address + page->size, "argument %u within its pages", i);
		}
		if (as.bad_lengths) {   /* the lists are the DSP's to scribble on once the call is made */
			uint8_t junk[RPC_META(4)];

			memset(junk, 0xff, sizeof(junk));
			dsp_memory(m.address, junk, RPC_META(n), true);
		}
	}
	if (m.handle == 1 && m.scalars == SC(0, 1, 0)) {
		CHECK(m.process == 0, "attached to by the driver itself");
		attached = true;
	} else if (m.handle == 0 && m.scalars == SC(0, 2, 2)) {
		const uint32_t out[2] = { 77, 0 };

		dsp_memory(place[1], in0, at[1], false);
		listener_open = !strcmp((char *)in0, "adsp_default_listener");
		dsp_memory(place[2], (void *)(uintptr_t)out, 8, true);
	} else if (m.handle == 77 && m.scalars == 0) {
		registered = listener_open;
	} else if (m.handle == 0 && m.scalars == SC(1, 1, 2)) {
		listener_open = false;
	} else if (m.handle == 3 && m.scalars == SC(3, 0, 0)) {
		listening = registered && attached;
	} else if (m.handle == 3 && m.scalars == SC(4, 2, 2) && listening) {
		static uint32_t context = 100;
		uint32_t out[4] = { ++context };

		CHECK(at[0] == 16 && at[2] == 16 && at[3] == 4096 && at[1] <= sizeof(reply), "next2: %u %u %u %u", at[0], at[1], at[2], at[3]);
		dsp_memory(place[0], in0, 16, false);
		dsp_memory(place[1], reply, at[1], false);
		if (as.no_files_wanted || !script((uint32_t *)in0, reply, &out[1], &out[2])) {
			files_read = true;
			for (unsigned i = 0; i < HUB_HAS; i++) {
				if (hub_has[i].asked) {
					hub_names(i);   /* (they were asked for with updates) */
				}
			}
			return;
		}
		out[3] = request_bytes;
		dsp_memory(place[2], out, 16, true);
		dsp_memory(place[3], request, request_bytes < 4096 ? request_bytes : 4096, true);
	} else {
		CHECK(false, "a call this DSP does not know: handle %u, scalars %#x", m.handle, m.scalars);
		answer.result = 20;
	}
	dsp_sends(2, ITS_RPC, &answer, sizeof(answer));
}

/* ---- its side of GLINK, and its life ---- */

static void
dsp_reads(void)
{
	static uint32_t next_intent = 1;
	uint8_t more[0x2000];

	for (;;) {
		uint32_t head = dsp_smem(descriptor_at + GLINK_OUR_HEAD), tail = dsp_smem(descriptor_at + GLINK_OUR_TAIL), length, words[2] = { 0 };
		struct glink_message message;

		if (glink_queue_unread(head, tail, 0x4000) < 8) {
			return;
		}
		glink_queue_peek(smem_bytes + ours_at, 0x4000, tail, 0, &message, 8);
		if (message.command == GLINK_DATA) {
			glink_queue_peek(smem_bytes + ours_at, 0x4000, tail, 8, words, 8);
		}
		length = (uint32_t)glink_message_length(&message, words[0]);
		CHECK(length <= sizeof(more), "a message of %u bytes", length);
		glink_queue_peek(smem_bytes + ours_at, 0x4000, tail, 8, more, length - 8);
		dsp_smem_set(descriptor_at + GLINK_OUR_TAIL, glink_queue_after(tail, length, 0x4000));
		switch (message.command) {
		case GLINK_VERSION:
			dsp_says(GLINK_VERSION_ACK, 1, message.param2 & 7, NULL, 0);
			break;
		case GLINK_VERSION_ACK:
			dsp_opens(1, "mhi_sat");
			dsp_opens(ITS_RPC, "fastrpcglink-apps-dsp");
			dsp_opens(ITS_ROUTER, "IPCRTR");
			break;
		case GLINK_OPEN:
			dsp_says(GLINK_OPEN_ACK, message.param1, 0, NULL, 0);
			break;
		case GLINK_INTENT: {
			bool first = given[message.param1][1].size == 0;

			for (uint32_t i = 0; i < message.param2; i++) {
				uint32_t *entry = (uint32_t *)more + 2 * i;

				given[message.param1][entry[1]].size = entry[0];
			}
			if (message.param1 == 1 && first) {
				const struct qrtr_control hello = { .command = QRTR_HELLO };

				if (as.says_nonsense) {         /* a message longer than the queue it came through */
					dsp_says(GLINK_INTENT, ITS_ROUTER, 0x20000001, NULL, 0);
				}
				router_sends(QRTR_HELLO, QRTR_CONTROL, QRTR_CONTROL, &hello, sizeof(hello));
			}
			break;
		}
		case GLINK_INTENT_REQUEST: {
			uint32_t entry[2] = { message.param2, next_intent++ };
			uint16_t its = message.param1 == 1 ? ITS_ROUTER : ITS_RPC;

			dsp_says(GLINK_INTENT, its, 1, entry, 8);
			dsp_says(GLINK_INTENT_REQUEST_ACK, its, 1, NULL, 0);
			break;
		}
		case GLINK_OPEN_ACK:
			break;
		case GLINK_DONE_REUSE:
			given[message.param1][message.param2].used = false;
			break;
		case GLINK_DATA:
			dsp_says(GLINK_DONE_REUSE, message.param1 == 1 ? ITS_ROUTER : ITS_RPC, message.param2, NULL, 0);
			if (message.param1 == 1) {
				router_told(more + 8, words[0]);
			} else {
				rpc_asked(more + 8, words[0]);
			}
			break;
		default:
			CHECK(false, "a message the DSP does not know: %u", message.command);
			break;
		}
	}
}

static void
dsp_state_set(uint32_t value)
{
	dsp_smem_set(smp2p_at + SMP2P_AT_VALUE(1), value);
	dsp_rings(2);
}

static void *
dsp_lives(void *unused __unused)
{
	static const uint8_t accel[] = { 10, 12, 0xcd, 0xcc, 0xcc, 0x3d, 0xcd, 0xcc, 0x4c, 0x3e, 0xcd, 0xcc, 0x1c, 0x41, 16, 3 };
	static const uint8_t lux[] = { 10, 16, 0x33, 0x33, 0x1b, 0x42, 0x33, 0x33, 0x1b, 0x42, 0xd8, 0x19, 3, 0xb2, 8, 0x1b, 3, 0xb2, 16, 3 };
	struct smp2p words = { .magic = SMP2P_MAGIC, .version = 0x101, .local = 3, .remote = 0, .total = 16, .valid = 1 };
	uint32_t ours = dsp_item(430, 0), tick = 0;
	bool lit = false;

	usleep(3000);
	strcpy(words.entry[0].name, "smp2p");
	strcpy(words.entry[1].name, "slave-kernel");
	smp2p_at = dsp_item(481, sizeof(words));
	memcpy(smem_bytes + smp2p_at, &words, sizeof(words));
	dsp_rings(2);
	usleep(2000);
	descriptor_at = dsp_item(478, 32);
	ours_at = dsp_item(479, 0);
	theirs_at = dsp_item(480, 0x4000);
	CHECK(ours != 0 && ours_at != 0, "our two items were there before the DSP");
	dsp_smem_set(descriptor_at + GLINK_OUR_TAIL, 0);
	dsp_smem_set(descriptor_at + GLINK_THEIR_HEAD, 0);
	if (!as.never_up) {
		dsp_smem_set(smp2p_at + SMP2P_AT_COUNTS, 16 | 2u << 16);
		dsp_state_set(DSP_READY | DSP_HANDOVER);
		dsp_says(GLINK_VERSION, 1, 7, NULL, 0);
	}
	while (dsp_on) {
		usleep(300);
		tick++;
		if (as.dies && tick == 30) {
			memcpy(smem_bytes + dsp_item(424, 80), "made up\x1b.c:1:asserted", 22);
			dsp_state_set(DSP_READY | DSP_HANDOVER | DSP_FATAL);
		}
		if ((dsp_smem(ours + SMP2P_AT_VALUE(0)) & DSP_STOP) && !stop_seen && !as.deaf_to_stop) {
			stop_seen = true;
			dsp_state_set(DSP_READY | DSP_HANDOVER | DSP_STOP_ACK);
		}
		if (stop_seen || as.never_up || as.dies) {
			continue;
		}
		dsp_reads();
		if (tick % 12 == 0 && hub_has[1].streams) {
			hub_reports(5, 1025, accel, sizeof(accel));
		}
		if (tick % 12 == 6 && hub_has[2].streams) {
			hub_reports(6, 1025, accel, sizeof(accel));
		}
		if (hub_has[0].streams && (!lit || tick % 200 == 0)) {
			lit = true;
			hub_reports(7, 1025, lux, sizeof(lux));
		}
	}
	return NULL;
}

/* ---- TrustZone ---- */

static char asked[32];                          /* the calls it was asked, a letter each */
static char refuses;                            /* the one it refuses */

static int
test_scm(uint64_t function, uint64_t arguments, uint64_t first, uint64_t second, uint64_t third, uint64_t *answer)
{
	const char what = function == (SCM_64 | SCM_SIP | SCM_PAS_INIT_IMAGE) ? 'I' : function == (SCM_64 | SCM_SIP | SCM_PAS_MEM_SETUP) ?
	    'M' : function == (SCM_64 | SCM_SIP | SCM_PAS_AUTH_AND_RESET) ? 'A' : function == (SCM_64 | SCM_SIP | SCM_PAS_SHUTDOWN) ? 'S' : '?';

	stand_still();
	CHECK(first == 12, "image %llu", (unsigned long long)first);
	asked[strlen(asked)] = what;
	*answer = what == refuses;
	if (*answer) {
		return 0;
	}
	if (what == 'I') {
		CHECK(arguments == SCM_VALUE_AND_BUFFER && !memcmp((void *)(uintptr_t)second, mdt, sizeof(mdt)), "the header");
	} else if (what == 'M') {
		CHECK(arguments == SCM_THREE_VALUES && second == 0x88c00000 && third == 0x5000, "the place: %#llx", (unsigned long long)third);
	} else if (what == 'A') {
		bool right = !memcmp(dsp_bytes, first_part, sizeof(first_part)) && !memcmp(dsp_bytes + 0x4000, second_part, sizeof(second_part));

		for (unsigned i = sizeof(first_part); i < 0x3000; i++) {
			right = right && dsp_bytes[i] == 0;
		}
		for (unsigned i = 0; i < 0x1000; i++) {
			right = right && dsp_bytes[0x3000 + i] == 0xee && dsp_bytes[0x4000 + sizeof(second_part) + i] == 0xee;
		}
		CHECK(right, "the image is where it goes, zeroes behind it, and nothing beside it");
		CHECK(!strncmp(aop_said[(aop_messages - 1) % 8], "{class: image, res: load_state, name: slpi, val: on}", 52), "the "
		    "always-on processor knew: %s", aop_said[(aop_messages - 1) % 8]);
		CHECK(rail_requests != 0 && rail_asked[(rail_requests - 1) % 16][0] == 2 && rail_asked[(rail_requests - 1) % 16][1] == 2, "on "
		    "its rails");
		dsp_on = true;
		pthread_create(&dsp_thread, NULL, dsp_lives, NULL);
	} else if (what == 'S' && dsp_on) {
		dsp_on = false;
		pthread_join(dsp_thread, NULL);
	}
	return 0;
}

/* ---- the phone, as its loader leaves it ---- */

static void
phone(const char *args)
{
	const struct elf_segment made[4] = {
		{ .type = 0, .file_size = TABLE_BYTES, .flags = 7u << 24 },
		{ .type = 0, .offset = 0x1000, .paddr = 0x100000, .file_size = HASHES, .memory_size = 0x1000, .flags = 2u << 24 },
		{ .type = MDT_LOAD, .paddr = 0x88000000, .file_size = sizeof(first_part), .memory_size = 0x3000, .flags = MDT_RELOCATABLE },
		{ .type = MDT_LOAD, .paddr = 0x88004000, .file_size = sizeof(second_part), .memory_size = sizeof(second_part), .flags = MDT_RELOCATABLE },
	};
	const uint16_t levels[] = { 0, 16, 384, 0, 0, 32, 384 };
	struct smem_table *toc;
	struct smem_table_entry *entry;
	struct cmd_db_header *db;
	struct cmd_db_entry *rail;

	board = "alioth";
	boot_args = args;
	fake_delay_divisor = 5;
	smem_bytes = mmap(NULL, SMEM_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	db_bytes = mmap(NULL, 0x20000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	dsp_bytes = mmap(NULL, DSP_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	memset(dsp_bytes, 0xee, 0x10000);

	toc = (struct smem_table *)(smem_bytes + SMEM_BYTES - 0x1000);
	*toc = (struct smem_table){ .magic = "$TOC", .version = 1, .count = 2 };
	entry = (struct smem_table_entry *)(toc + 1);
	entry[0] = (struct smem_table_entry){ .offset = PARTITION, .size = 0x30000, .host0 = 0, .host1 = 3, .cacheline = 32 };
	entry[1] = (struct smem_table_entry){ .offset = 0x10000, .size = 0x20000, .host0 = 0, .host1 = 2, .cacheline = 32 };
	*(struct smem_partition *)(smem_bytes + PARTITION) = (struct smem_partition){ .magic = "$PRT", .host0 = 0, .host1 = 3,
		.size = 0x30000, .free_uncached = 32, .free_cached = 0x30000 };
	*(struct smem_partition *)(smem_bytes + 0x10000) = (struct smem_partition){ .magic = "$PRT", .host0 = 0, .host1 = 2,
		.size = 0x20000, .free_uncached = 32, .free_cached = 0x20000 };

	db = (struct cmd_db_header *)db_bytes;
	*db = (struct cmd_db_header){ .magic = { 0xdb, 0x30, 3, 0x0c } };
	db->slave[0] = (struct cmd_db_slave){ .id = CMD_DB_ARC, .count = 2, .data_offset = 512 };
	rail = (struct cmd_db_entry *)db->data;
	rail[0] = (struct cmd_db_entry){ .id = "lcx.lvl", .address = 0x30030, .length = 6 };
	rail[1] = (struct cmd_db_entry){ .id = "lmx.lvl", .address = 0x30040, .length = 6, .offset = 8 };
	memcpy(db->data + 512, levels, sizeof(levels));

	rsc_words[0] = 2u << 16;
	aoss_words[QMP_MAGIC / 4] = QMP_MAGIC_VALUE;
	aoss_words[QMP_VERSION / 4] = 1;
	aoss_words[QMP_THEIR_LINK / 4] = QMP_UP;
	aoss_words[QMP_OUR_BOX / 4] = 0x128;
	aoss_words[QMP_OUR_BOX_SIZE / 4] = 0x2d8;

	/* the SMMU as this phone's was read: 87 match registers, 74 contexts, ten streams of others through seven of them */
	smmu_words[SMMU_SCR0 / 4] = 0x2e0406;
	smmu_words[SMMU_IDR0 / 4] = 0x4c017e57;
	smmu_words[SMMU_IDR1 / 4] = 0x6000004a;
	for (unsigned n = 0; n < 0x57; n++) {
		smmu_words[SMMU_SMR(n) / 4] = n < 10 ? 0x80000000u | (0x800 + 0x20 * n) : 0;
		smmu_words[SMMU_S2CR(n) / 4] = n < 10 ? n % 7 : 0x200ff;
	}
	for (unsigned c = 0; c < 0x4a; c++) {
		smmu_words[(128 + c) * 0x400] = c < 7 ? 1 : 0x29bee710;
		smmu_words[(128 + c) * 0x400 + SMMU_CB_MAIR0 / 4] = 0xfbdd5657 + c;
	}
	memcpy(smmu_first, smmu_words, sizeof(smmu_first));

	memcpy(mdt, "\177ELF\1\1\1", 7);
	mdt[28] = MDT_ELF_HEADER;
	mdt[42] = MDT_SEGMENT;
	mdt[44] = 4;
	memcpy(mdt + MDT_ELF_HEADER, made, sizeof(made));
	for (unsigned i = 0; i < sizeof(first_part); i++) {
		first_part[i] = (uint8_t)(i * 7 + 1);
	}
	for (unsigned i = 0; i < sizeof(second_part); i++) {
		second_part[i] = (uint8_t)(i * 3 + 5);
	}
	registry_adds("mnt/vendor/persist/sensors/registry/registry/r", "1");
	registry_adds("sys/devices/soc0/id", "2");
	registry_adds(DIR_CONFIG "/a.json", FILE_BYTES);
	registry_adds(DIR_CONFIG "/b.json", "");
	registry_adds("vendor/etc/sensors/list", "3");
}

/* The SMMU as it was found, but for the registers that only make it forget or say what it refused. */
static bool
smmu_as_found(void)
{
	for (unsigned i = 0; i < sizeof(smmu_words) / 4; i++) {
		unsigned in_bank = i >= 128 * 0x400 ? i % 0x400 * 4 : 0;

		if (smmu_words[i] != smmu_first[i] && in_bank != SMMU_CB_FSR && in_bank != SMMU_CB_TLBIASID && in_bank != SMMU_CB_TLBSYNC) {
			fprintf(stderr, "smmu +%#x: %#x, was %#x\n", 4 * i, smmu_words[i], smmu_first[i]);
			return false;
		}
	}
	return true;
}

/* The way it must be left whatever happened: `calls' TrustZone was asked, and the DSP is off and nobody listens to it. */
static void
all_put_back(const char *calls)
{
	const char *last = aop_said[(aop_messages + 7) % 8];
	const bool started = strchr(calls, 'A') != NULL;

	CHECK(!strcmp(asked, calls), "TrustZone was asked %s, not %s: %s", asked, calls, log_text);
	CHECK(!dsp_on && !dsp_started, "the DSP is off");
	CHECK(!rails_asked && hakios_dsp_rails_asked[DSP_RAILS_SENSORS] == 0, "our request for the rails is given back");
	CHECK(rail_requests % 2 == 0, "each request for the rails has its end: %u", rail_requests);
	CHECK(!started || !strncmp(last, "{class: image, res: load_state, name: slpi, val: off}", 53), "the always-on processor's last "
	    "word: %s", last);
	CHECK(!heard[0] && !heard[1] && pending_count == 0, "its doorbells are not listened for");
	CHECK(lock_owner == 0, "the shared memory's lock is free");
	CHECK(smmu_as_found() && !logged("HAS REFUSED"), "the SMMU: %s", log_text);
	CHECK(((struct smem_partition *)(smem_bytes + 0x10000))->free_uncached == 32, "the audio DSP's partition is not touched");
}

/* A boot with these arguments, and its steps over by themselves. */
static void
run(const char *args)
{
	phone(args);
	hakios_slpi_init();
	WAIT_FOR(!steps_run, 60000);
	CHECK(!steps_run, "the steps end: %s", log_text);
	CHECK(kernel_memory == 0, "every piece of memory given back: %d", kernel_memory);
	CHECK(!link_runs && !rpc.listens && slpi.port == NULL, "nobody is left running");
}

/* ---- scenarios ---- */

static void
start_and_stop(void)
{
	run("slpi=1 sensors=1 slpi_step=4 slpi_pause=0");
	all_put_back("IMAS");
	CHECK(logged("slpi: step 4 ok") && !logged("slpi: step 5") && !logged("slpi: step 3"), "step 4 and no further: %s", log_text);
	CHECK(logged("master-kernel = 0; sleepstate = 0x1;"), "our item says we are awake");
	CHECK(stop_seen && logged("ACKNOWLEDGES THE STOP") && logged("over after step 4; the sensor DSP stopped when asked, and TrustZone "
	    "has shut it down"), "%s", log_text);
	CHECK(smmu_writes == 0 && rung[4][0] == 0, "neither the SMMU nor GLINK's doorbell");
	CHECK(rail_requests == 2 && rail_asked[1][0] == 0 && rail_asked[1][1] == 0, "the rails at 384, then given back");
	CHECK(aop_messages == 2, "on and off");
	CHECK(maps == 5 && unmaps == 3, "%u mapped, %u unmapped (the shared memory and the command database stay)", maps, unmaps);
}

/* The audio DSP is starting on the same two rails: ours given back leaves them where it needs them. */
static void
rails_with_the_audio_dsp(void)
{
	hakios_dsp_rails_asked[DSP_RAILS_AUDIO] = 384;
	run("slpi=1 sensors=1 slpi_step=4 slpi_pause=0");
	all_put_back("IMAS");
	CHECK(rail_requests == 2 && rail_asked[1][0] == 2 && rail_asked[1][1] == 2, "still at 384: %u %u", rail_asked[1][0], rail_asked[1][1]);
	CHECK(hakios_dsp_rails_asked[DSP_RAILS_AUDIO] == 384, "the audio DSP's request stands");
}

static void
refused(char call, const char *calls)
{
	refuses = call;
	run("slpi=1 sensors=1 slpi_step=8 slpi_pause=0");
	all_put_back(calls);
	CHECK(logged("slpi: step 4 failed") && !logged("slpi: step 5"), "%s", log_text);
}
static void header_refused(void) { refused('I', "I"); CHECK(aop_messages == 0 && rail_requests == 0, "nothing was asked for yet"); }
static void place_refused(void) { refused('M', "IM"); }
static void start_refused(void) { refused('A', "IMA"); CHECK(aop_messages == 2 && rail_requests == 2, "all of it taken back"); }

static void
mailbox_silent(void)
{
	mailbox_deaf = true;
	run("slpi=1 sensors=1 slpi_step=4 slpi_pause=0");
	all_put_back("");
	CHECK(logged("DOES NOT ACKNOWLEDGE OUR LINK") && logged("slpi: step 4 failed"), "%s", log_text);
	CHECK(aoss_words[QMP_OUR_LINK / 4] == QMP_DOWN, "our side is down again");
}

/* The shared memory's lock is another processor's and stays so: no item is made, and the DSP is not started without. */
static void
lock_held(void)
{
	phone("slpi=1 sensors=1 slpi_step=4 slpi_pause=0");
	lock_owner = 5;
	hakios_slpi_init();
	WAIT_FOR(!steps_run, 20000);
	CHECK(lock_owner == 5 && logged("HELD BY PROCESSOR 5") && logged("slpi: step 4 failed"), "%s", log_text);
	lock_owner = 0;
	all_put_back("IM");
	CHECK(((struct smem_partition *)(smem_bytes + PARTITION))->free_uncached == 32, "nothing made");
}

static void
gives_up(void)
{
	as.dies = true;
	run("slpi=1 sensors=1 slpi_step=5 slpi_pause=0");
	all_put_back("IMAS");
	CHECK(logged("failed") && logged("GIVEN UP") && logged("\"made up?.c:1:asserted\""), "its last words: %s", log_text);
	CHECK(!stop_seen && logged("DID NOT SAY IT HAD STOPPED"), "a DSP that has died is not asked");
}

static void
deaf_to_stop(void)
{
	as.deaf_to_stop = true;
	run("slpi=1 sensors=1 slpi_step=4 slpi_pause=0");
	all_put_back("IMAS");
	CHECK(logged("DOES NOT ACKNOWLEDGE THE STOP") && logged("DID NOT SAY IT HAD STOPPED"), "shut down all the same: %s", log_text);
}

/* The run ends while the DSP is still waited for: the steps end there, within a second, and what was started is stopped. */
static void
run_ends_in_the_start(void)
{
	uint64_t began;

	as.never_up = true;
	phone("slpi=1 sensors=1 slpi_step=8 slpi_pause=0");
	hakios_slpi_init();
	WAIT_FOR(dsp_on, 10000);
	usleep(50000);
	began = mach_absolute_time();
	hakios_slpi_stop();
	CHECK(!steps_run && mach_absolute_time() - began < 3000000000ull, "at once: %llu ms",
	    (unsigned long long)(mach_absolute_time() - began) / 1000000);
	all_put_back("IMAS");
	hakios_slpi_quiesce();
	hakios_slpi_stop();
	CHECK(!strcmp(asked, "IMAS"), "and nothing more on the way back");
}

/* A kernel before this one left the DSP running: asked to stop and shut down first, then started from the beginning. */
static void
left_running(void)
{
	uint32_t at;

	phone("slpi=1 sensors=1 slpi_step=4 slpi_pause=0");
	boot_args = "";
	/* (the first kernel, as far as its DSP's start) */
	{
		struct smp2p state;
		uint32_t version = slpi_ap_state(&state);

		at = dsp_item(430, sizeof(state));
		state.version = version;
		memcpy(smem_bytes + at, &state, sizeof(state));
		dsp_item(479, 0x4000);
	}
	dsp_on = true;
	pthread_create(&dsp_thread, NULL, dsp_lives, NULL);
	WAIT_FOR(smp2p_at != 0 && dsp_smem(smp2p_at + SMP2P_AT_VALUE(1)) == (DSP_READY | DSP_HANDOVER), 2000);
	usleep(20000);
	boot_args = "slpi=1 sensors=1 slpi_step=4 slpi_pause=0";
	hakios_slpi_init();
	WAIT_FOR(strlen(asked) >= 3, 10000);
	stop_seen = false;
	WAIT_FOR(!steps_run, 20000);
	all_put_back("SIMAS");
	CHECK(logged("left words in the shared memory") && logged("slpi: step 4 ok"), "%s", log_text);
	CHECK(dsp_item(430, 0) == at, "our item is the one that was there");
}

static void
link_only(void)
{
	run("slpi=1 sensors=1 slpi_step=5 slpi_pause=0");
	all_put_back("IMAS");
	CHECK(logged("slpi: step 5 ok") && !logged("slpi: step 6"), "%s", log_text);
	CHECK(logged("a service: 400 (0x190), version 1, instance 0, at node 9 port 11") && logged("told of 3 services, the sensor hub "
	    "(400) AMONG THEM") && logged("the DSP opens \"mhi_sat\" as its channel 1: left unanswered"), "%s", log_text);
	CHECK(smmu_writes == 0 && !attached, "and no call was made");
}

static void
nonsense_on_the_link(void)
{
	as.says_nonsense = true;
	run("slpi=1 sensors=1 slpi_step=6 slpi_pause=0");
	all_put_back("IMAS");
	CHECK(logged("not believed, and nothing more is read") && logged("slpi: step 5 failed") && stop_seen, "%s", log_text);
}

static void
look(void)
{
	run("slpi=1 sensors=1 slpi_step=6 slpi_pause=0");
	all_put_back("IMAS");
	CHECK(logged("slpi: step 3 ok") && logged("slpi: step 6 ok (its sensors' process attached to and served)") &&
	    logged("slpi: step 6 ok (the accelerometer"), "%s", log_text);
	CHECK(calls_checked == 15 + (as.bad_lengths != 0) && names_listed == 2 && script_at == 14, "the DSP had every answer it wanted: "
	    "%u, %u names, call %u", calls_checked, names_listed, script_at);
	CHECK(logged("\"oemconfig.so\" is not there"), "a name of nothing of ours is said");
	CHECK(logged("magnetometer: THERE") && logged("proximity: not there") && logged("step counter: THERE"), "the list: %s", log_text);
	CHECK(!hub_has[0].streams && !hub_has[1].streams && als_reports == 0, "none was started");
}
static void serve_and_look(void) { look(); }
/* the same with a DSP that scribbles over the lists of a call and tells of a request longer than there is room for */
static void lengths_not_believed(void) { as.bad_lengths = true; look(); }

static uint32_t
shown(unsigned s)
{
	struct hakios_motion m;
	struct sysctl_req req = { .oldptr = &m, .oldlen = sizeof(m) };

	sysctl_motion(NULL, NULL, 0, &req);
	return m.sample[s].count;
}

static void
samples_for_the_log(void)
{
	uint32_t most = 0;

	phone("slpi=1 sensors=1 slpi_step=7 slpi_pause=0 slpi_seconds=2");
	hakios_slpi_init();
	while (steps_run) {
		uint32_t n = shown(HAKIOS_MOTION_ACCEL);

		most = n > most ? n : most;
		usleep(5000);
	}
	all_put_back("IMAS");
	CHECK(logged("slpi: step 7 ok") && !logged("slpi: step 6 ok (the acc") && !logged("slpi: step 8"), "%s", log_text);
	CHECK(logged("accelerometer 0.100 0.200 9.800 m/s2"), "%s", log_text);
	CHECK(logged("light 38.7"), "%s", log_text);
	CHECK(most == 0 && als_reports == 0, "nobody else had them: %u, %u", most, als_reports);
	CHECK(kernel_memory == 0, "memory: %d", kernel_memory);
}

static void
given_to_the_system(void)
{
	phone("slpi=1 sensors=1 slpi_step=8");  /* (no pause: this is every day's) */
	hakios_slpi_init();
	WAIT_FOR(shown(HAKIOS_MOTION_ACCEL) >= 5 && shown(HAKIOS_MOTION_LIGHT) >= 1, 20000);
	CHECK(shown(HAKIOS_MOTION_ACCEL) >= 5 && shown(HAKIOS_MOTION_LIGHT) >= 1 && als_reports != 0, "the system has them: %s", log_text);
	CHECK(shown(HAKIOS_MOTION_GYRO) == 0 && !hub_has[2].streams, "and not the one nobody wants");
	wanted |= 1u << HAKIOS_MOTION_GYRO;
	WAIT_FOR(shown(HAKIOS_MOTION_GYRO) >= 3, 5000);
	CHECK(shown(HAKIOS_MOTION_GYRO) >= 3, "until somebody does");
	CHECK(steps_run && dsp_on && !logged("glink:") && !logged("over after"), "it stays, and says little: %s", log_text);
	hakios_slpi_stop();
	CHECK(!steps_run, "the thread ends with the run");
	all_put_back("IMAS");
	CHECK(logged("slpi: step 8 ok") && logged("over after step 8; the sensor DSP stopped when asked"), "%s", log_text);
	CHECK(shown(HAKIOS_MOTION_ACCEL) == 0 && kernel_memory == 0, "nothing is left of them, nor of its memory: %d", kernel_memory);
}

/* A panic with the sensors running: the other processors stand still, some of them with a lock in their hands. */
static void
panic_way(void)
{
	phone("slpi=1 sensors=1 slpi_step=8");
	hakios_slpi_init();
	WAIT_FOR(shown(HAKIOS_MOTION_ACCEL) >= 3, 20000);
	quiescer = pthread_self();
	in_quiesce = true;
	hakios_slpi_quiesce();
	hakios_slpi_quiesce();
	CHECK(quiesce_locks == 0, "%u locks taken", quiesce_locks);
	CHECK(stop_seen, "asked to stop first: %s", log_text);
	all_put_back("IMAS");
}

/* The DSP dies while the system has the sensors: the DSP is stopped there and then, not at the run's end. */
static void
dies_later(void)
{
	phone("slpi=1 sensors=1 slpi_step=8");
	hakios_slpi_init();
	WAIT_FOR(shown(HAKIOS_MOTION_ACCEL) >= 3, 20000);
	as.dies = true;                         /* (it falls silent, and says so) */
	dsp_state_set(DSP_READY | DSP_HANDOVER | DSP_FATAL);
	WAIT_FOR(!steps_run, 20000);
	CHECK(!steps_run && logged("slpi: step 8 failed") && logged("HAS GIVEN UP"), "%s", log_text);
	all_put_back("IMAS");
	hakios_slpi_stop();
}

/* Where the arguments of a call lie: behind the lists, each on its boundary, and never past the buffer. */
static void
places(void)
{
	struct rpc_arg a[5] = { { .length = 16 }, { .length = 0 }, { .length = 1 }, { .length = 4096 } };
	uint32_t at[RPC_ARGS_MAX];

	CHECK(rpc_places(a, 0, at) == 384, "the lists alone: %u", rpc_places(a, 0, at));
	CHECK(rpc_places(a, 4, at) == 896 + 4096 && at[0] == 640 && at[1] == 656 && at[2] == 768 && at[3] == 896, "%u %u %u %u", at[0], at[1],
	    at[2], at[3]);
	CHECK(rpc_places(a, 5, at) == 0, "too many");
	a[3].length = RPC_MESSAGE_BYTES - 896;
	CHECK(rpc_places(a, 4, at) == RPC_MESSAGE_BYTES, "to the last byte");
	a[3].length++;
	CHECK(rpc_places(a, 4, at) == 0, "and not one more");
	a[3].length = a[0].length = ~0u;
	CHECK(rpc_places(a, 4, at) == 0, "nor by wrapping");
}

static const struct {
	const char *name;
	void (*run)(void);
} scenarios[] = {
	{ "places", places },
	{ "start_and_stop", start_and_stop },
	{ "rails_with_the_audio_dsp", rails_with_the_audio_dsp },
	{ "header_refused", header_refused },
	{ "place_refused", place_refused },
	{ "start_refused", start_refused },
	{ "mailbox_silent", mailbox_silent },
	{ "lock_held", lock_held },
	{ "gives_up", gives_up },
	{ "deaf_to_stop", deaf_to_stop },
	{ "run_ends_in_the_start", run_ends_in_the_start },
	{ "left_running", left_running },
	{ "link_only", link_only },
	{ "nonsense_on_the_link", nonsense_on_the_link },
	{ "serve_and_look", serve_and_look },
	{ "lengths_not_believed", lengths_not_believed },
	{ "samples_for_the_log", samples_for_the_log },
	{ "given_to_the_system", given_to_the_system },
	{ "panic_way", panic_way },
	{ "dies_later", dies_later },
};

int
main(int argc, char **argv)
{
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (argc < 2) {
			printf("%s\n", scenarios[i].name);
		} else if (strcmp(argv[1], scenarios[i].name) == 0) {
			if (freopen("/dev/null", "w", stdout) == NULL) {
				return 2;
			}
			scenarios[i].run();
			fprintf(stderr, "%-24s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	return argc < 2 ? 0 : 2;
}