/*
 * FastRPC with the sensors' process on the Redmi K40's sensor DSP: how that process reads its registry, its sensors'
 * JSON files and the SoC's identity through us. Included once, by board/slpi.c, after the link (board/dsp_link.h).
 *
 * FastRPC (Linux: drivers/misc/fastrpc.c; the user's side as the open hexagonrpcd has it) is a message on the GLINK
 * channel "fastrpcglink-apps-dsp" that names a buffer of ours with a call's arguments, in memory the DSP reaches through
 * its stream of the SMMU; the DSP answers on the channel with the call's context and result, the outputs written into the
 * buffer. The DSP's own calls ride on one of ours that it holds until it has one (adsp_listener's next2): what that call
 * brings out is the call to be answered, what the next one takes in is the answer. What is answered, and that nothing
 * else is, is board/slpi_fastrpc_core.h's; the files are the records of fw/slpi.registry (board/slpi_catalog.h).
 *
 * From this phone's 16.5 port (devices/redmi-k40, hakios.slpi.c), where the DSP takes these very calls every day; the
 * numbers are the device tree's (qcom,msm_fastrpc_compute_cb13 "sdsprpc-smd": stream 0x541, addresses from 0x80000000).
 *
 * The DSP writes into the buffer whenever it likes: the lengths and places used here are our own copies, and what it
 * wrote is copied out before any of it is looked at. One thread makes calls at a time: the steps' until the listener's
 * thread has started, that one from then on.
 */
#ifndef HAKIOS_SLPI_RPC_H
#define HAKIOS_SLPI_RPC_H

#include "smmu.h"
#include "slpi_catalog.h"
#include "slpi_fastrpc_core.h"

#define RPC_STREAM              0x0541u
#define RPC_ADDRESSES           0x80000000ull
#define RPC_STREAM_BITS         ((uint64_t)(RPC_STREAM & 0xf) << 32)    /* (fastrpc.c: buf->phys += sid << 32) */
#define RPC_MESSAGE_BYTES       (512u << 10)    /* one call's arguments: the next2 with our longest answer fits (below) */
#define RPC_PROCESS             0x4b40          /* the "process" we are to the DSP (Linux: the caller's tgid) */
#define RPC_SENSORS_PD          2               /* fastrpc.c SENSORS_PD, what INIT_ATTACH_SNS attaches to */
#define RPC_INIT_HANDLE         1
#define RPC_LISTENER_HANDLE     3               /* adsp_listener (hexagonrpcd/interface/adsp_listener.h) */
#define RPC_ALIGN               128u
#define RPC_ARGS_MAX            4
#define RPC_LIMIT_MS            5000u           /* how long a call of the steps' may take; next2 may take for ever */
#define RPC_SCALARS(method, in, out)    ((uint32_t)(method) << 24 | (uint32_t)(in) << 16 | (uint32_t)(out) << 8)
#define RPC_SCTLR_ON            (1u << 0 | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 8 | 1u << 12)    /* as board/sound.c's */
#define RPC_PTE                 (3ull | 1ull << 6 | 2ull << 8 | 1ull << 10 | 1ull << 11)

struct rpc_message {                            /* struct fastrpc_msg */
	int32_t process, thread;
	uint64_t context;
	uint32_t handle, scalars;
	uint64_t address, size;
};
struct rpc_remote { uint64_t at, length; };     /* what lies at the head of the buffer: a list of each argument's place, */
struct rpc_list { uint32_t count, page; };      /* of its pages' numbers, */
struct rpc_page { uint64_t address, size; };    /* and of its pages */
struct rpc_arg {
	const void *in;                         /* an input's bytes are taken from here, */
	void *out;                              /* an output's put here */
	uint32_t length;
};
/* (fastrpc_get_meta_size(): the three lists, FASTRPC_MAX_FDLIST and FASTRPC_MAX_CRCLIST) */
#define RPC_META(n)             ((uint32_t)((sizeof(struct rpc_remote) + sizeof(struct rpc_list) + sizeof(struct rpc_page)) * (n)) + \
	                         8 * 16 + 4 * 64)
_Static_assert(RPC_META(4) + 4 * RPC_ALIGN + 2 * 16 + sizeof(struct slpi_rpc_buffers) <= RPC_MESSAGE_BYTES, "a next2 fits");

/* ---- where the arguments of a call lie in the buffer ---- */

/* The arguments' offsets behind the lists, each on a boundary of 128; the bytes of it all, or 0 if there is no room. */
static uint32_t
rpc_places(const struct rpc_arg *args, unsigned n, uint32_t offset[RPC_ARGS_MAX])
{
	uint64_t at = RPC_META(n);

	if (n > RPC_ARGS_MAX) {
		return 0;
	}
	for (unsigned i = 0; i < n; i++) {
		if (args[i].length != 0) {
			at = (at + RPC_ALIGN - 1) & ~(uint64_t)(RPC_ALIGN - 1);
		}
		offset[i] = (uint32_t)at;
		at += args[i].length;
		if (at > RPC_MESSAGE_BYTES) {
			return 0;
		}
	}
	return (uint32_t)at;
}

static struct {
	volatile bool gone;                     /* no more answers: the DSP is going (rpc_end()) */
	volatile bool answered;
	volatile uint64_t waits;                /* the context of the call that waits for its answer; 0: none */
	volatile int32_t result;
	uint32_t serial, calls, strays;
	volatile bool listens;                  /* the listener's thread runs */
	struct slpi_rpc session;
	struct slpi_catalog files;
} rpc;

/* ---- the DSP's view of our memory: stream 0x541 of the SMMU ---- */

static struct block apps_smmu = { "apps smmu", 0, 0x2000, 0 };
static struct block apps_smmu_second = { "apps smmu", 0, 0x1000, 0 };          /* the second page: a word per context */
static struct block apps_smmu_context = { "apps smmu, the sensors' context", 0, 0x1000, 0 };

static const uint16_t rpc_context_registers[] = {
	SMMU_CB_TCR2, SMMU_CB_TCR, SMMU_CB_TTBR0, SMMU_CB_TTBR0 + 4, SMMU_CB_TTBR1, SMMU_CB_TTBR1 + 4, SMMU_CB_MAIR0, SMMU_CB_MAIR1,
};
#define RPC_CONTEXT_REGISTERS   (sizeof(rpc_context_registers) / sizeof(rpc_context_registers[0]))

static struct {
	bool on;                                /* ours is written: to be put back */
	uint32_t match, context;
	uint32_t old_smr, old_s2cr, old_sctlr, old_cbar, old_cba2r, old[RPC_CONTEXT_REGISTERS];
	vm_offset_t tables, buffer;             /* three tables of 4 KB; RPC_MESSAGE_BYTES where a call's arguments are put */
} rpc_space;
#define RPC_TABLES_BYTES        (3 * 4096u)

static bool
rpc_tlb_sync(void)
{
	wr(apps_smmu_context.base + SMMU_CB_TLBIASID, rpc_space.context);
	wr(apps_smmu_context.base + SMMU_CB_TLBSYNC, 1);
	for (unsigned ms = 0; rd(apps_smmu_context.base + SMMU_CB_TLBSTATUS) & 1; ms++) {
		if (ms == 100) {
			printf("slpi: rpc: the SMMU does not finish forgetting translations\n");
			return false;
		}
		sleep_ms(1);
	}
	return true;
}

/* A free match register and context for the stream, and what is in them. With hakios_smmu_lock held; only reads. */
static bool
rpc_space_find(void)
{
	bool used[256] = { false };
	uint32_t users[256] = { 0 }, covered = ~0u, scr0, matches, contexts, idr1, page, pages, match = ~0u, context;

	need(&apps_smmu);
	scr0 = rd(apps_smmu.base + SMMU_SCR0);
	matches = rd(apps_smmu.base + SMMU_IDR0) & 0xff;
	idr1 = rd(apps_smmu.base + SMMU_IDR1);
	contexts = idr1 & 0xff;
	page = idr1 >> 31 ? 0x10000 : 0x1000;
	pages = 2u << (idr1 >> 28 & 7);
	if ((scr0 & 1u << 3) || page != 0x1000 || 2 * pages * page != 0x100000) {
		printf("slpi: rpc: this SMMU (scr0 %#x, idr1 %#x) is not of the shape this is written for\n", scr0, idr1);
		return false;
	}
	for (uint32_t n = 0; n < matches && SMMU_SMR(n) < 0xc00; n++) {
		uint32_t smr = rd(apps_smmu.base + SMMU_SMR(n)), s2cr = rd(apps_smmu.base + SMMU_S2CR(n));

		if (!(smr >> 31)) {
			match = match == ~0u ? n : match;
			continue;
		}
		used[s2cr & 0xff] = true;
		users[s2cr & 0xff] += (s2cr >> 16 & 3) == 0;
		if ((((smr & 0x7fff) ^ RPC_STREAM) & ~(smr >> 16 & 0x7fff)) != 0) {
			continue;
		}
		/* a kernel before this one, on its way back after a panic, may have left ours set: that one is taken over */
		if (covered != ~0u || smr != (1u << 31 | RPC_STREAM) || (s2cr >> 16 & 3) != 0 || (s2cr & 0xff) >= contexts) {
			printf("slpi: rpc: match register %u covers stream %#x already (smr %#x, s2cr %#x): somebody's, left alone\n", n,
			    RPC_STREAM, smr, s2cr);
			return false;
		}
		covered = n;
	}
	for (context = 0; context < contexts && used[context]; context++) {
	}
	if (covered != ~0u) {
		match = covered;
		context = rd(apps_smmu.base + SMMU_S2CR(covered)) & 0xff;
		if (users[context] != 1) {
			printf("slpi: rpc: context %u, which the stream goes through, is not its alone: left alone\n", context);
			return false;
		}
	}
	if (match == ~0u || context >= contexts) {
		printf("slpi: rpc: the SMMU has no match register or no context left\n");
		return false;
	}
	rpc_space.match = match;
	rpc_space.context = context;
	rpc_space.old_smr = rd(apps_smmu.base + SMMU_SMR(match));
	rpc_space.old_s2cr = rd(apps_smmu.base + SMMU_S2CR(match));
	apps_smmu_second.phys = apps_smmu.phys + page;
	apps_smmu_context.phys = apps_smmu.phys + (pages + context) * page;
	need(&apps_smmu_second);
	need(&apps_smmu_context);
	rpc_space.old_sctlr = rd(apps_smmu_context.base + SMMU_CB_SCTLR);
	rpc_space.old_cbar = rd(apps_smmu_second.base + SMMU_CBAR(context));
	rpc_space.old_cba2r = rd(apps_smmu_second.base + SMMU_CBA2R(context));
	for (unsigned i = 0; i < RPC_CONTEXT_REGISTERS; i++) {
		rpc_space.old[i] = rd(apps_smmu_context.base + rpc_context_registers[i]);
	}
	if (covered != ~0u) {
		/* (what is put back then is a free match register and a context switched off, not that kernel's tables) */
		rpc_space.old_smr = 0;
		rpc_space.old_s2cr = 2u << 16 | 0xff;
		rpc_space.old_sctlr &= ~1u;
	} else if (rpc_space.old_sctlr & 1) {
		printf("slpi: rpc: context %u is switched on although no stream goes through it: somebody's, left alone\n", context);
		return false;
	}
	printf("slpi: rpc: %s for stream %#x: match register %u and context %u\n", covered != ~0u ? "a kernel before this one's, taken over" :
	    "free", RPC_STREAM, match, context);
	return true;
}

/* The buffer behind the stream's addresses from RPC_ADDRESSES on. With hakios_smmu_lock held. */
static bool
rpc_space_on(void)
{
	const uint32_t values[RPC_CONTEXT_REGISTERS] = { SMMU_TCR2, SMMU_TCR_39_BITS, 0, 0, 0, 0, SMMU_MAIR0, 0 };
	const uint32_t match = rpc_space.match, context = rpc_space.context, sees = 1u << 31 | RPC_STREAM;
	uint64_t *root = (uint64_t *)rpc_space.tables, *second = root + 512, *third = second + 512, table;

	bzero(root, RPC_TABLES_BYTES);
	root[RPC_ADDRESSES >> 30 & 0x1ff] = kvtophys((vm_offset_t)second) | 3;
	second[RPC_ADDRESSES >> 21 & 0x1ff] = kvtophys((vm_offset_t)third) | 3;
	for (uint32_t page = 0; page < RPC_MESSAGE_BYTES / 4096; page++) {
		third[page] = kvtophys(rpc_space.buffer + 4096 * page) | RPC_PTE;
	}
	hakios_cache_flush(rpc_space.tables, rpc_space.tables + RPC_TABLES_BYTES);
	table = kvtophys(rpc_space.tables) | (uint64_t)context << 48;
	printf("slpi: rpc: the SMMU is about to be written: context %u gets tables of ours for %u KB at %#llx, and match register %u "
	    "sends stream %#x through it\n", context, RPC_MESSAGE_BYTES >> 10, RPC_ADDRESSES, match, RPC_STREAM);
	snprintf(last_write, sizeof(last_write), "step %u wrote the SMMU's context %u", step, context);
	rpc_space.on = true;                    /* (even a setup that fails is undone) */
	wr(apps_smmu_context.base + SMMU_CB_SCTLR, 0);
	wr(apps_smmu_second.base + SMMU_CBA2R(context), SMMU_CBA2R_64_BIT);
	wr(apps_smmu_second.base + SMMU_CBAR(context), SMMU_CBAR_STAGE_1);
	for (unsigned i = 0; i < RPC_CONTEXT_REGISTERS; i++) {
		wr(apps_smmu_context.base + rpc_context_registers[i], i == 2 ? (uint32_t)table : i == 3 ? (uint32_t)(table >> 32) : values[i]);
	}
	wr(apps_smmu_context.base + SMMU_CB_FSR, SMMU_FSR_ALL);
	hakios_barrier();
	if (!rpc_tlb_sync()) {
		return false;
	}
	wr(apps_smmu_context.base + SMMU_CB_SCTLR, RPC_SCTLR_ON);
	wr(apps_smmu.base + SMMU_S2CR(match), context);
	wr(apps_smmu.base + SMMU_SMR(match), sees);
	hakios_barrier();
	if (rd(apps_smmu.base + SMMU_SMR(match)) != sees || (rd(apps_smmu.base + SMMU_S2CR(match)) & 0x300ff) != context ||
	    !(rd(apps_smmu_context.base + SMMU_CB_SCTLR) & 1)) {
		printf("slpi: rpc: THE SMMU DID NOT TAKE WHAT WAS WRITTEN: stream %#x does not go through context %u\n", RPC_STREAM, context);
		return false;
	}
	return true;
}

/*
 * Once the DSP is down, and not before: what the SMMU refused it said, the stream and the context put back as they were
 * found, and our memory ours again. On a panic's way back without the lock, and without giving memory back.
 */
static void
rpc_space_off(void)
{
	const uint32_t match = rpc_space.match, context = rpc_space.context;

	if (!leaving) {
		lck_mtx_lock(&hakios_smmu_lock);
	}
	if (rpc_space.on) {
		uint32_t status = rd(apps_smmu_context.base + SMMU_CB_FSR), global = rd(apps_smmu.base + SMMU_SGFSR);

		if ((status & SMMU_FSR_ALL) != 0 || global != 0) {
			printf("slpi: rpc: THE SMMU HAS REFUSED A REQUEST: context %u: status %#x, address %#x%08x, syndrome %#x; the SMMU as a "
			    "whole: status %#x, stream %#x\n", context, status, rd(apps_smmu_context.base + SMMU_CB_FAR + 4),
			    rd(apps_smmu_context.base + SMMU_CB_FAR), rd(apps_smmu_context.base + SMMU_CB_FSYNR0), global,
			    rd(apps_smmu.base + SMMU_SGFSYNR1));
		}
		wr(apps_smmu.base + SMMU_S2CR(match), 2u << 16 | context);      /* (the stream faults while its context is put back) */
		wr(apps_smmu_context.base + SMMU_CB_SCTLR, 0);
		hakios_barrier();
		(void)rpc_tlb_sync();
		for (unsigned i = 0; i < RPC_CONTEXT_REGISTERS; i++) {
			wr(apps_smmu_context.base + rpc_context_registers[i], rpc_space.old[i]);
		}
		wr(apps_smmu_second.base + SMMU_CBA2R(context), rpc_space.old_cba2r);
		wr(apps_smmu_second.base + SMMU_CBAR(context), rpc_space.old_cbar);
		wr(apps_smmu.base + SMMU_S2CR(match), rpc_space.old_s2cr);
		wr(apps_smmu.base + SMMU_SMR(match), rpc_space.old_smr);
		wr(apps_smmu_context.base + SMMU_CB_SCTLR, rpc_space.old_sctlr);
		hakios_barrier();
		rpc_space.on = false;
		printf("slpi: rpc: the stream and context %u of the SMMU are put back as they were found\n", context);
	}
	if (leaving) {
		return;
	}
	if (!rpc.listens) {                     /* (a listener that did not end may still look into the buffer: kept) */
		if (rpc_space.buffer != 0) {
			kmem_free(kernel_map, rpc_space.buffer, RPC_MESSAGE_BYTES);
		}
		if (rpc_space.tables != 0) {
			kmem_free(kernel_map, rpc_space.tables, round_page(RPC_TABLES_BYTES));
		}
		rpc_space.buffer = rpc_space.tables = 0;
	}
	lck_mtx_unlock(&hakios_smmu_lock);
}

/* ---- calls to the DSP ---- */

/* An answer from the DSP, {context, result} in 12 bytes or more. From the link's thread. */
static void
rpc_input(const uint8_t *data, uint32_t length)
{
	uint64_t context;
	int32_t result;

	if (length < sizeof(context) + sizeof(result)) {
		printf("slpi: rpc: %u bytes on the channel, too few for an answer\n", length);
		return;
	}
	memcpy(&context, data, sizeof(context));
	memcpy(&result, data + sizeof(context), sizeof(result));
	/* (fastrpc.c matches the context's bits 4-11 only: FASTRPC_CTXID_MASK) */
	if (rpc.waits != 0 && (context & 0xff0) == (rpc.waits & 0xff0) && !rpc.answered) {
		rpc.result = result;
		hakios_barrier();
		rpc.answered = true;
		thread_wakeup((event_t)&rpc.answered);
	} else if (rpc.strays++ < 8) {
		printf("slpi: rpc: an answer for context %#llx (%d), which no call waits for\n", (unsigned long long)context, result);
	}
}

/* A call that waits gives up, and none is made any more. */
static void
rpc_end(void)
{
	rpc.gone = true;
	thread_wakeup((event_t)&rpc.answered);
}

/*
 * One call: the inputs first in `args', then the outputs. kernel: one of the driver's own (attach), with process 0, as
 * fastrpc.c makes them. limit_ms: how long its answer may take, 0: for ever. Returns an errno for a call not made or not
 * answered; the DSP's result in *result.
 */
static int
rpc_call(uint32_t handle, uint32_t scalars, const struct rpc_arg *args, bool kernel, uint32_t limit_ms, int32_t *result)
{
	const unsigned in = scalars >> 16 & 0xff, n = in + (scalars >> 8 & 0xff);
	struct rpc_remote *remote = (struct rpc_remote *)rpc_space.buffer;
	struct rpc_list *list = (struct rpc_list *)(remote + n);
	struct rpc_page *pages = (struct rpc_page *)(list + n);
	const uint64_t address = RPC_ADDRESSES | RPC_STREAM_BITS;
	uint32_t offset[RPC_ARGS_MAX], bytes;
	struct rpc_message message;
	uint64_t began;
	int error;

	if (rpc_space.buffer == 0 || !rpc_space.on || n > RPC_ARGS_MAX || (bytes = rpc_places(args, n, offset)) == 0) {
		return EINVAL;
	}
	if (rpc.gone) {
		return ENOTCONN;
	}
	bzero(remote, RPC_META(n));
	for (unsigned i = 0; i < n; i++) {
		uint64_t from = address + offset[i], first = from & ~0xfffull;

		remote[i].at = rpc_space.buffer + offset[i];    /* (fastrpc.c: the kernel's address; its place in the page is the DSP's) */
		remote[i].length = args[i].length;
		list[i].page = i;
		if (args[i].length != 0) {
			list[i].count = 1;
			pages[i].address = first;
			pages[i].size = ((from + args[i].length - 1) & ~0xfffull) - first + 4096;
			if (i < in) {
				memcpy((void *)(rpc_space.buffer + offset[i]), args[i].in, args[i].length);
			}
		}
	}
	hakios_cache_clean(rpc_space.buffer, rpc_space.buffer + bytes);         /* (the DSP reads memory, not our caches) */
	rpc.serial = rpc.serial % 255 + 1;
	message = (struct rpc_message){
		.process = kernel ? 0 : RPC_PROCESS, .thread = RPC_PROCESS, .context = (uint64_t)rpc.serial << 4 | RPC_SENSORS_PD,
		.handle = handle, .scalars = scalars, .address = n ? address : 0, .size = n ? (bytes + 4095) & ~4095u : 0,
	};
	rpc.answered = false;
	hakios_barrier();
	rpc.waits = message.context;
	rpc.calls++;
	error = glink_send(&glink.channel[CHANNEL_FASTRPC], &message, sizeof(message));
	began = now_us();
	while (error == 0) {
		/* (armed first, then looked at: an answer in between ends the wait before it begins) */
		assert_wait_timeout((event_t)&rpc.answered, THREAD_UNINT, 200, NSEC_PER_MSEC);
		if (rpc.answered || rpc.gone || glink.given_up || (limit_ms != 0 && now_us() - began > limit_ms * 1000ull)) {
			clear_wait(current_thread(), THREAD_AWAKENED);
			break;
		}
		thread_block(THREAD_CONTINUE_NULL);
	}
	rpc.waits = 0;
	if (error != 0) {
		return error;
	}
	if (!rpc.answered) {
		return rpc.gone || glink.given_up ? ENOTCONN : ETIMEDOUT;
	}
	hakios_barrier();
	*result = rpc.result;
	hakios_cache_flush(rpc_space.buffer, rpc_space.buffer + bytes);         /* (what the DSP wrote, not what our caches kept) */
	for (unsigned i = in; i < n; i++) {
		/* (our own lengths and places: the lists in the buffer are the DSP's to write by now) */
		memcpy(args[i].out, (const void *)(rpc_space.buffer + offset[i]), args[i].length);
	}
	return 0;
}

/* ---- the DSP's calls, answered ---- */

static bool
rpc_next2(__unused void *transport, const uint32_t previous[4], const uint8_t *answer, uint32_t next[4], uint8_t *request)
{
	const struct rpc_arg args[4] = { { .in = previous, .length = 16 }, { .in = answer, .length = previous[2] },
		                         { .out = next, .length = 16 }, { .out = request, .length = SLPI_RPC_INPUT } };
	int32_t result = -1;
	int error = rpc_call(RPC_LISTENER_HANDLE, RPC_SCALARS(4, 2, 2), args, false, 0, &result);

	if ((error != 0 || result != 0) && !rpc.gone) {
		tell("slpi: rpc: THE LISTENER'S NEXT2 FAILED (%d, the DSP's %d): no more of the DSP's calls are answered\n", error, result);
	}
	return error == 0 && result == 0;
}

static void
rpc_listener(__unused void *parameter, __unused wait_result_t wait)
{
	struct slpi_rpc *s = &rpc.session;
	struct slpi_rpc_buffers *buffers = s->buffers;
	uint32_t unserved = 0, absent = 0;

	while (slpi_rpc_step(s)) {
		if (s->unserved != unserved) {
			unserved = s->unserved;
			if (unserved <= 16) {
				printf("slpi: rpc: call %u, our handle %u, scalars %#x, %u bytes with inputs of %d, %d and %d: answered with "
				    "error %d\n", s->calls, s->handle, s->scalars, s->bytes, (int)s->sizes[0], (int)s->sizes[1], (int)s->sizes[2],
				    (int)s->previous[1]);
			}
		}
		if (s->absent != NULL && absent++ < 8) {
			char name[100];

			printf("slpi: rpc: \"%s\" is not there\n", printable(name, sizeof(name), s->absent, sizeof(name) - 1));
		}
	}
	kfree_data(buffers, sizeof(*buffers));
	rpc.listens = false;
	thread_terminate(current_thread());
}

static bool
rpc_done(const char *what, int error, int32_t result)
{
	printf("slpi: %u: %s: %s (%d, the DSP's %d)\n", step, what, error == 0 && result == 0 ? "DONE" : "NOT DONE", error, result);
	return error == 0 && result == 0;
}

/*
 * The channel, the buffer behind the DSP's stream, our attach to its sensors' process, us registered as its listener
 * and the thread that answers from then on, out of fw/slpi.registry's records.
 */
static bool
rpc_start(const uint8_t *records, uint64_t records_size)
{
	static const char name[] = "adsp_default_listener";
	struct glink_channel *channel = &glink.channel[CHANNEL_FASTRPC];
	const struct slpi_rpc_link link = { &rpc, rpc_next2, &rpc.files, slpi_catalog_lookup, slpi_catalog_list };
	const int32_t process = RPC_PROCESS;
	uint32_t open[2] = { sizeof(name), 256 }, opened[2] = { 0, 0 }, close[2], closed = 0;
	const struct rpc_arg attach[1] = { { .in = &process, .length = sizeof(process) } };
	struct slpi_rpc_buffers *buffers;
	char said[256] = "";
	const struct rpc_arg opening[4] = { { .in = open, .length = sizeof(open) }, { .in = name, .length = sizeof(name) },
		                            { .out = opened, .length = sizeof(opened) }, { .out = said, .length = sizeof(said) } };
	const struct rpc_arg closing[3] = { { .in = close, .length = sizeof(close) }, { .out = &closed, .length = sizeof(closed) },
		                            { .out = said, .length = sizeof(said) } };
	int32_t result = -1;
	thread_t thread;
	int error;
	bool ready;

	if (!slpi_catalog_open(&rpc.files, records, records_size)) {
		printf("slpi: %u: no usable catalogue of the sensors' files (fw/slpi.registry)\n", step);
		return false;
	}
	rpc.gone = false;
	for (unsigned ms = 0; ms < 3000 && !channel->open && !ending; ms++) {
		sleep_ms(1);
	}
	if (!channel->open) {
		printf("slpi: %u: the DSP has not opened \"%s\"\n", step, channel->name);
		return false;
	}
	if (kmem_alloc(kernel_map, &rpc_space.buffer, RPC_MESSAGE_BYTES, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) !=
	    KERN_SUCCESS || kmem_alloc(kernel_map, &rpc_space.tables, round_page(RPC_TABLES_BYTES), KMA_KOBJECT | KMA_ZERO | KMA_DATA,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		printf("slpi: %u: no memory for the calls\n", step);
		return false;
	}
	announce("give the DSP's stream a free context of the SMMU, with tables of ours for the calls' buffer alone");
	lck_mtx_lock(&hakios_smmu_lock);
	ready = rpc_space_find() && rpc_space_on();
	lck_mtx_unlock(&hakios_smmu_lock);
	if (!ready) {
		return false;
	}
	announce("attach to the DSP's sensors' process, and register as its listener");
	error = rpc_call(RPC_INIT_HANDLE, RPC_SCALARS(0, 1, 0), attach, true, RPC_LIMIT_MS, &result);      /* FASTRPC_RMID_INIT_ATTACH */
	if (!rpc_done("attach to the sensors' process", error, result)) {
		return false;
	}
	error = rpc_call(0, RPC_SCALARS(0, 2, 2), opening, false, RPC_LIMIT_MS, &result);
	if (!rpc_done("open its \"adsp_default_listener\"", error, result) || opened[1] != 0) {
		return false;
	}
	error = rpc_call(opened[0], RPC_SCALARS(0, 0, 0), NULL, false, RPC_LIMIT_MS, &result);
	ready = rpc_done("register", error, result);
	close[0] = opened[0];
	close[1] = sizeof(said);
	(void)rpc_call(0, RPC_SCALARS(1, 1, 2), closing, false, RPC_LIMIT_MS, &result);
	if (!ready) {
		return false;
	}
	error = rpc_call(RPC_LISTENER_HANDLE, RPC_SCALARS(3, 0, 0), NULL, false, RPC_LIMIT_MS, &result);
	if (!rpc_done("the listener's init2", error, result)) {
		return false;
	}
	buffers = kalloc_data(sizeof(*buffers), Z_WAITOK | Z_ZERO);
	if (buffers == NULL || !slpi_rpc_begin(&rpc.session, &link, buffers)) {
		printf("slpi: %u: no memory for the listener\n", step);
		if (buffers != NULL) {
			kfree_data(buffers, sizeof(*buffers));
		}
		return false;
	}
	rpc.listens = true;
	if (kernel_thread_start(rpc_listener, NULL, &thread) != KERN_SUCCESS) {
		rpc.listens = false;
		slpi_rpc_stop(&rpc.session);
		kfree_data(buffers, sizeof(*buffers));
		printf("slpi: %u: no thread\n", step);
		return false;
	}
	thread_set_thread_name(thread, "slpi: the sensors' files");
	thread_deallocate(thread);
	return true;
}

/* After rpc_end(), with the link down: its thread ends. */
static void
rpc_wait(void)
{
	for (unsigned ms = 0; ms < 6000 && rpc.listens; ms++) {
		sleep_ms(1);
	}
	if (rpc.listens) {
		tell("slpi: rpc: THE LISTENER'S THREAD DOES NOT END\n");
	}
}

#endif /* HAKIOS_SLPI_RPC_H */