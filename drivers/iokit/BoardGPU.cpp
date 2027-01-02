/*
 * HakiosGPU: the phone's Adreno for programs to draw with.
 *
 * bsd/dev/board/adreno.c wakes the GPU and, with boot-arg adreno_keep=1, keeps it on and
 * starts this service. A program that opens it speaks the interface of Linux's msm DRM driver,
 * the one Mesa's freedreno knows: every request of that interface is a call of the user client
 * with the request's number as the selector and the request's structure passed in and back
 * (userland: components/metal/tools/mesa/darwin-drm, which stands in for libdrm inside Mesa). What Linux does
 * with mmap() on the device is the client memory of the type that is the buffer's handle.
 *
 * What there is of the interface is what freedreno uses to draw: parameters, buffers (made,
 * told their address in the GPU's address space, mapped, given back), submission of command
 * buffers, and waiting for one to be done. A buffer is wired kernel memory entered into the 3D
 * core's SMMU context; it is zero when made, and write-combined: what the program writes goes to
 * memory, where the GPU reads it, and not into this processor's cache (as Linux maps them for
 * freedreno; boot-arg gpu_cached=1 makes them ordinary memory, pushed out of the cache whenever
 * the GPU is given something to do: see submit()).
 *
 * One request is not Linux's: a buffer that is the memory of an IOSurface (surfaceBuffer()), for
 * drawing into what the display shows and for reading pictures where other programs have drawn
 * them. Linux hands such memory around as file descriptors; here it has a name already. That
 * memory is ordinary, cached memory, which everybody else reads and writes as such.
 *
 * Not here yet: interrupts (waiting is asking again five times a millisecond), more than one
 * program's worth of care (every client's buffers are in the one address space; a client that
 * goes takes its own away), fences and buffers as file descriptors. A GPU that has stopped
 * answering is reported (hakios_gpu_report()) and, with boot-arg gpu_recover=1, reset and
 * started again, so that the submission that hung is all that is lost: what that does and
 * which source says so is at hakios_gpu_recover() in bsd/dev/board/adreno.c. Without the
 * boot-arg it stays stopped and nothing is waited for again.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOSubMemoryDescriptor.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <mach/vm_param.h>
extern "C" void flush_dcache64(addr64_t addr, unsigned count, int phys);
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/signal.h>

#include "MiniIOSurface.h"
#include "GPUCost.h"
#include "SurfaceSnapshot.h"
#include "GPUHost.h"
#include "GPURecovery.h"
extern "C" uint64_t proc_uniqueid(proc_t);
#include "GPUDisjoint.h"
#include "MiniIOShot.h"
#include <vm/vm_kern_xnu.h>             /* kmem_alloc for the allocation diagnostic (gemNew) */
extern "C" unsigned int vm_page_free_count, vm_page_wire_count;

extern "C" void hakios_tl(const char * format, ...) __printflike(1, 2);

extern "C" {
/* bsd/dev/board/adreno.c ("the GPU kept on"; declared in bsd/sys/board/input.h, which is not seen from here) */
bool hakios_gpu_ready(void);
bool hakios_gpu_timer_requested(void);
unsigned hakios_alioth_gpu_guard_tick(void);
bool hakios_alioth_gpu_boost_enabled(void);
bool hakios_alioth_gpu_boost_tick(void);
void hakios_alioth_set_down_wake(void (*wake)(void));
bool hakios_gpu_parameter(uint32_t which, uint64_t * value);
uint64_t hakios_gpu_address(uint64_t size);
void hakios_gpu_address_free(uint64_t address, uint64_t size);
void hakios_gpu_space(uint64_t * used, uint32_t * live, uint64_t * largest, unsigned * holes, unsigned * most,
    uint64_t * lost, uint32_t * refused);
extern uint32_t gpu_va;                 /* boot-arg gpu_va: 0 as before, 1 describe the addresses, 2 also guard them */
bool hakios_gpu_map(uint64_t address, uint64_t phys, bool read_only);
bool hakios_gpu_llc_quarantined(void);
bool hakios_gpu_map_owned(uint64_t address, uint64_t phys, bool read_only);
void hakios_gpu_map_reason(char * out, unsigned room, bool no_page);
void hakios_gpu_mapped(void);
bool hakios_gpu_unmap(uint64_t address, uint64_t size);
void hakios_gpu_to_memory(void * start, uint64_t size);
uint32_t hakios_gpu_submit(const uint64_t * addresses, const uint32_t * words, uint32_t count, bool compositor);
extern uint32_t gpu_log;
extern bool gpu_smmu_watching;
void hakios_gpu_smmu_idle(void);
void hakios_gpu_smmu_submit(uint32_t fence, int pid, const char *name, uint32_t peak_kb, bool surface);
bool hakios_gpu_done(uint32_t fence);
uint32_t hakios_gpu_last(void);
void hakios_gpu_worked(uint64_t * microseconds, uint32_t * submissions, uint32_t by[7]);
void hakios_gpu_report(const char * why);
void hakios_gpu_submission_dropped(void);
void hakios_gpu_ib(uint64_t ib[2]);
static void gpuSayWhose(void);
bool hakios_gpu_recover(void);
bool hakios_gpu_restart_enabled(void);
const char *hakios_gpu_restart(uint32_t *done);
void hakios_gpu_stop(void);

bool HakiosGPUStart(void);
void HakiosGPUStop(void);
void MiniIOMobileFramebufferShow(const uint8_t * pixels, uint32_t width, uint32_t height, uint32_t rowBytes);
void MiniIOMobileFramebufferPanel(uint32_t * width, uint32_t * height);
}

/* Linux's include/uapi/drm/msm_drm.h and drm.h: the requests' numbers and structures. */
enum {
	kDrmGemClose            = 0x09,
	kMsmGetParam            = 0x40,
	kMsmSetParam            = 0x41,
	kMsmGemNew              = 0x42,
	kMsmGemInfo             = 0x43,
	kMsmGemCpuPrep          = 0x44,
	kMsmGemCpuFini          = 0x45,
	kMsmGemSubmit           = 0x46,
	kMsmWaitFence           = 0x47,
	kMsmGemMadvise          = 0x48,
	kMsmSubmitQueueNew      = 0x4a,
	kMsmSubmitQueueClose    = 0x4b,
	kMsmSubmitQueueQuery    = 0x4c,
	kHakiosScanout         = 0x78,         /* pre-allocation UBWC v1 negotiation */
	kHakiosShot            = 0x79,         /* dedicated backboardd connection, GPU decode on loader request */
	kHakiosBootProgress    = 0x7a,         /* ours: how far the window server's shaders are, for the boot screen's bar */
	kHakiosUserMemory      = 0x7b,         /* ours: pages of the caller's own as a buffer (Linux's userptr: hakios-metal, Turnip) */
	kHakiosHost            = 0x7c,         /* ours: pages of the caller's own memory as a buffer (Metal's no-copy buffers) */
	kHakiosGPUWorked       = 0x7d,         /* ours: how long the 3D core itself has worked, and on how many */
	kHakiosSurface         = 0x7e,         /* ours: an IOSurface's memory as a buffer */
	kHakiosShow            = 0x7f,         /* ours: pixels of the caller's onto the panel, to see a test's result */
};

struct msm_timespec {
	int64_t seconds, nanoseconds;           /* of the clock that goes on while the machine sleeps */
};
struct msm_param {
	uint32_t pipe, param;
	uint64_t value;
	uint32_t len, pad;
};
struct msm_gem_new {
	uint64_t size;
	uint32_t flags, handle;
};
struct msm_gem_info {
	uint32_t handle, info;
	uint64_t value;
	uint32_t len, pad;
};
struct msm_gem_cpu_prep {
	uint32_t handle, op;
	struct msm_timespec timeout;
};
struct msm_gem_submit_cmd {
	uint32_t type, submit_idx, submit_offset, size, pad, nr_relocs;
	uint64_t relocs;
};
struct msm_gem_submit_bo {
	uint32_t flags, handle;
	uint64_t presumed;
};
struct msm_gem_submit {
	uint32_t flags, fence, nr_bos, nr_cmds;
	uint64_t bos, cmds;
	int32_t fence_fd;
	uint32_t queueid;
	uint64_t in_syncobjs, out_syncobjs;
	uint32_t nr_in_syncobjs, nr_out_syncobjs, syncobj_stride, pad;
};
struct msm_wait_fence {
	uint32_t fence, flags;
	struct msm_timespec timeout;
	uint32_t queueid;
};
struct msm_gem_madvise {
	uint32_t handle, madv, retained;
};
struct msm_submitqueue {
	uint32_t flags, prio, id;
};
struct msm_submitqueue_query {
	uint64_t data;
	uint32_t id, param, len, pad;
};
struct drm_gem_close {
	uint32_t handle, pad;
};
struct hakios_user_memory {
	uint64_t address, size;                 /* in the caller, in whole pages */
	uint32_t handle;                        /* back: the buffer */
	uint32_t flags;
};
/*
 * kHakiosHost: `bytes` of the caller's memory from `address` (4 KB aligned, length in bytes) as a buffer: the pages are wired and entered
 * into the GPU's address space for as long as the buffer is there, and pushed out of the cache before every submission that
 * names the buffer (the memory is the program's ordinary, cached memory). Back: the buffer.
 */
struct hakios_host {
	uint64_t address;
	uint64_t bytes;
	uint32_t handle;
	uint32_t flags;                         /* MSM_BO_GPU_READONLY, or 0 */
};

struct hakios_surface {
	uint32_t surface;                       /* the IOSurface's ID */
	uint32_t handle;                        /* kHakiosDescribe: no buffer is wanted; else, back: the buffer, */
	uint64_t size;                          /* how big it is, */
	uint32_t offset, rowBytes;              /* where the pixels start in it and how long a row of them is, */
	uint32_t width, height, pixelFormat, planes;    /* and what they are */
};
struct hakios_show {
	uint64_t pixels;
	uint32_t width, height, rowBytes, pad;
};
/* kHakiosBootProgress: DONE of EXPECTED of the window server's shaders, looked up or compiled before its first frame:
 * the bar under the boot logo (osfmk/console/video_console.c, hakios_boot_progress; nothing where there is none) */
struct hakios_boot_progress {
	uint32_t done, expected;
};
extern "C" void hakios_boot_progress(uint32_t done, uint32_t expected);
/*
 * kHakiosGPUWorked: the GPU's own side of a measurement a program makes with its own clock.
 *
 * A program timing this driver (components/metal/src/metal_drv_test.m --time) can measure only wall
 * time: the whole of a draw, which is its own work, this ioctl, the submission, the core's
 * execution and the wait. Nothing it can reach says how much of that was the core -- and the
 * kernel has known all along, because bsd/dev/board/adreno.c times every submission off
 * CP_ALWAYS_ON_COUNTER (19.2 ticks a microsecond) and until now only ever printed it. This
 * request hands the same three numbers to the program, so the subtraction happens where the
 * two halves are both in hand instead of in whoever reads the log afterwards.
 *
 * It RESETS what it reports, which is hakios_gpu_worked()'s own contract ("since this was
 * last asked") and is what makes it useful: a caller reads once to zero the counters, does the
 * work it wants to price, and reads again. Two consequences, and they are the whole of the
 * sharp edge: two programs asking at once each get a part of the truth, and the kernel's own
 * five-second report in submit() below shares the same counters -- so a boot that reads this
 * will see gaps in those lines, and that is expected rather than a fault.
 */
struct hakios_worked {
	uint64_t microseconds;                  /* the core's own time on the submissions counted here */
	uint32_t submissions;                   /* how many of them it timed; 0 means nothing finished since */
	uint32_t by[7];                         /* ... of which under 0.1, 0.25, 0.5, 1, 2, 4 ms, and longer */
};

#define kHakiosDescribe        0xffffffffu

#define MSM_INFO_GET_OFFSET     0
#define MSM_INFO_GET_IOVA       1
#define MSM_INFO_SET_NAME       2
#define MSM_INFO_SET_IOVA       4
#define MSM_INFO_GET_FLAGS      5
#define MSM_PREP_NOSYNC         0x04
#define MSM_SUBMIT_CMD_BUF      1
#define MSM_SUBMIT_FENCE_FD_OUT 0x20000000

#define GPU_BUFFERS             8192            /* a client's, at most */
#define GPU_SUBMIT_CMDS         128
#define GPU_IB_WORDS_MOST       0xfffffu        /* CP_INDIRECT_BUFFER's size field: 20 bits */

/*
 * Whether a refusal of a client's request is still said in the log: the first 64 of a boot. Any program may open the GPU
 * and ask what it likes as often as it likes, and every refusal was a line -- the kernel's log filled by one loop.
 */
static bool
gpuRefusalSaid(void)
{
	static volatile uint32_t said;

	return OSIncrementAtomic((volatile SInt32 *) &said) < 64;
}
#define GPU_SUBMIT_BOS          8192
#define GPU_SUBMIT_BO_TRACK     0x8000u         /* a submission's buffer flag (Turnip's darwin transport): named for the surface's
                                                 * "drawn" mark only, not to be pushed out of the cache here (the plugin does) */
#define GPU_PATIENCE_MS         5000            /* for a buffer or a submission that somebody waits for without a limit */
#define GPU_ASK_AGAIN_US        200             /* while waiting for the core: how long between two looks at how far it is */
#define GPU_PUSH_AGAIN_MS       16              /* a surface is pushed out of the cache again for a submission this long after the last (4 ms was 8 MB a submission, 2.4 GB/s on the home screen; 100 ms left a writer that does not say so stale for a tenth of a second, black or old blocks that flicker: one frame) */

static IOLock * gGPULock;                       /* around everything that is the GPU's (hakios_gpu_...) */
static bool gGPUReported;
static struct gpu_history gHistory;
static uint64_t gpuCostUs(void);

static bool
gpuProduced(uint32_t fence)
{
	return hakios_gpu_done(fence) && gpu_history_result(&gHistory, fence) == GPU_WAIT_OK;
}
static uint64_t gShotEpoch;
static MiniIOSurface *gShotPin;
static uint32_t gShotFence;
static IOMemoryDescriptor *gShotOutput;
static uint64_t gShotPublished, gShotTaken;
extern "C" struct scan_shot_link *loader_scan_shot(void);

/* Under gGPULock, including after a timeout or a client exit. The read
 * ends only on real GPU retirement. No unbounded wait on the presenter. */
static void
gpuShotCollect(void)
{
	if (gShotPin && (!hakios_gpu_ready() || hakios_gpu_done(gShotFence))) {
		fb_pair_leave(&gShotPin->pairAccess);
		OSDecrementAtomic((volatile SInt32 *)&gShotPin->shownReading);
		MiniIOSurfaceDrop(gShotPin);
		gShotPin = NULL;
	}
	/* An in-flight USB upload uses the loader's own staging area. Only
	 * the short page gather below needs this prepared memory. */
	if (gShotOutput && __atomic_load_n(&loader_scan_shot()->request, __ATOMIC_ACQUIRE) != gShotPublished)
		OSSafeReleaseNULL(gShotOutput);
}
static uint32_t gGPURotation;                  /* fb_rotation=1 adds a breakdown within gpu_cost_at only. */
static uint32_t gGPUCostNext;                  /* gpu_cost_next=S optionally sample a second four seconds at S, after the first window. */
static uint32_t gGPUCostAt;                    /* gpu_cost_at=S times backboardd submissions for four seconds at uptime S (gpu_log=1). */
static bool gGPUTraceOwner;                     /* gpu_log_owner=1 adds client name, pid and guard timing in us to gpu_log=1. */
static bool gGPUCached;                         /* boot-arg gpu_cached=1 */
/*
 * boot-arg gpu_fair_ms=N: the GPU has one ring and no preemption, so a program that hands it frame after frame (the wallpaper's
 * 40-55 ms ones, widgets) has the window server's frames wait behind all of them. Every program but the window server
 * (backboardd) then submits only once its last submission is done, or N milliseconds have gone by: at most one of its
 * submissions is ahead of the window server's next. (0: off; 30 by default -- board/adreno.c has the numbers.)
 */
extern "C" uint32_t hakios_gpu_fair_ms;       /* (board/adreno.c, where sysctl kern.hakios.gpu_fair_ms changes it) */
#define gGPUFairMs hakios_gpu_fair_ms
extern "C" void hakios_cputop_start(void);
extern "C" void hakios_display_poll_settle(void);
extern "C" uint32_t hakios_display_swaps_waiting(void);
static uint64_t gGPUFairWaits, gGPUFairWaited;  /* submissions that waited so, and for how long together (absolute time) */
static TUNABLE(uint32_t, gGPUClientSnapshot, "gpu_client_snapshot", 1);
static bool gGPUSaidSetIova;                    /* MSM_INFO_SET_IOVA has been refused out loud once */

/* What the last seconds' submissions were and cost here, for the log. */
static struct {
	uint64_t since, flushing, waiting, taking;      /* times of the processor's clock */
	uint64_t flushed;                       /* bytes sent out of the cache */
	uint32_t submissions, commands, buffers, surfaces, waits, over;
	uint32_t made, given_again;             /* buffers of their own made for programs, and of those kept ones given again */
	uint64_t making;                        /* ... and the time it took to make the others */
	uint32_t shownWaits;                    /* submissions that waited for the display's copy of a surface they draw into */
	uint32_t shownOver;                     /* ... and went on all the same, into the picture on the panel */
	uint64_t shownMost;                     /* ... the longest of these waits */
} gGPUStat;

/*
 * Track which pid submitted each recent fence so repeated GPU hangs from an app/daemon can terminate the
 * offending process instead of leaving the GPU wedged for WindowServer. Protected by gGPULock.
 */
#define GPU_OWNERS              512
#define GPU_BLAME_S             60
static struct {
	uint32_t fence;
	int32_t pid;
	uint64_t client, issued;
	char name[32];
} gGPUOwners[GPU_OWNERS];
/* Same lifetime as gGPUOwners. The caller of submit and the swapper may
 * differ. Record the former, not the process that opened the user client. */
bool gMiniTraceSubmits;
static struct mini_submit_stamp gStamps[GPU_OWNERS];

static int32_t gGPUGuiltyPid = -1;
static uint64_t gGPUGuiltyAt;
extern "C" void loader_log_line(const char *line);

static void
gpuOwnerNote(uint32_t fence, int pid, uint64_t client, const char *name)
{
	if (fence != 0) {
		gGPUOwners[fence % GPU_OWNERS].fence = fence;
		auto &owner = gGPUOwners[fence % GPU_OWNERS];
		owner.pid = pid;
		if (client) {
			owner.issued = gpuCostUs();
			owner.client = client;
			strlcpy(owner.name, name, sizeof(owner.name));
			gpu_history_sent(&gHistory, fence);
		}
	}
}

static int
gpuStuckOwner(uint32_t * stuck)
{
	uint32_t best = 0;
	int pid = -1;

	for (unsigned i = 0; i < GPU_OWNERS; i++) {
		uint32_t f = gGPUOwners[i].fence;

		if (f != 0 && !hakios_gpu_done(f) && (best == 0 || (int32_t)(f - best) < 0)) {
			best = f;
			pid = gGPUOwners[i].pid;
		}
	}
	*stuck = best;
	return pid;
}

static void __printflike(1, 2)
blameSay(const char * format, ...)
{
	char line[300];
	va_list list;

	va_start(list, format);
	vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	loader_log_line(line);
	IOLog("%s", line);
}

static void
gpuBlame(int pid, uint32_t fence)
{
	uint64_t now = mach_absolute_time(), ns = 0;
	char name[32] = "?";

	if (pid <= 0) {
		blameSay("HakiosGPU: hang blame: submission %u has no pid recorded\n", fence);
		return;
	}
	proc_name(pid, name, sizeof(name));
	if (gGPUGuiltyAt != 0) {
		absolutetime_to_nanoseconds(now - gGPUGuiltyAt, &ns);
	}
	if (pid == gGPUGuiltyPid && gGPUGuiltyAt != 0 && ns < (uint64_t)GPU_BLAME_S * NSEC_PER_SEC) {
		if (pid > 1 && strncmp(name, "backboardd", 10) != 0) {
			blameSay("HakiosGPU: hang blame: %s[%d] hung GPU twice (fence %u, %llu s after first): killing\n",
			    name, pid, fence, (unsigned long long)(ns / NSEC_PER_SEC));
			proc_signal(pid, SIGKILL);
		} else {
			blameSay("HakiosGPU: hang blame: %s[%d] hung GPU twice (fence %u): protected system pid kept\n",
			    name, pid, fence);
		}
		gGPUGuiltyPid = -1;
		gGPUGuiltyAt = 0;
		return;
	}
	blameSay("HakiosGPU: hang blame: GPU hung on %s[%d] fence %u (repeat within %us terminates client)\n",
	    name, pid, fence, GPU_BLAME_S);
	gGPUGuiltyPid = pid;
	gGPUGuiltyAt = now;
}

static void
gpuStopped(const char * why)
{
	if (hakios_gpu_restart_enabled()) {
		const uint64_t began = gpuCostUs();
		const uint32_t sent = hakios_gpu_last();
		uint32_t done = sent;
		const char *failure = hakios_gpu_restart(&done);
		if (failure && !strcmp(failure, "late")) return;
		++gShotEpoch;
		gGPUReported = failure != NULL;
		const uint32_t fence = done != sent ? gpu_next_fence(done) : 0;
		const auto &owner = gGPUOwners[fence % GPU_OWNERS];
		const bool known = fence && owner.fence == fence && owner.client;
		const unsigned strikes = !failure ? gpu_history_drop(&gHistory, done, known ? owner.client : 0, began) : 0;
		/* Elapsed since the doorbell includes any work queued in
		 * front of this fence. The GPU timer has another epoch. */
		blameSay("gpu-recover: pid=%d name=%s fence=%u sent=%u run_us=%llu stage=%s pause_us=%llu strikes=%u\n",
		    known ? owner.pid : -1, known ? owner.name : "?", fence, sent,
		    (unsigned long long)(known && began >= owner.issued ? began - owner.issued : 0),
		    failure ? failure : "ready", (unsigned long long)(gpuCostUs() - began), strikes);
		return;
	}
	uint32_t stuck = 0;
	int guilty = gpuStuckOwner(&stuck);

	hakios_gpu_report(why);
	gpuSayWhose();
	++gShotEpoch;  /* no pre-reset capture can be published */
	gGPUReported = !hakios_gpu_recover();
	if (!gGPUReported) {
		gpuBlame(guilty, stuck);
	} else if (guilty > 0) {
		blameSay("HakiosGPU: hang blame: core stopped on pid %d fence %u\n", guilty, stuck);
	}
}

/* Wait for the 3D core to be done with submission `fence`; with the lock held, which is let go of while waiting. */
static bool
gpuWait(uint32_t fence, uint64_t milliseconds)
{
	uint64_t began = mach_absolute_time(), patience;

	nanoseconds_to_absolutetime(milliseconds * NSEC_PER_MSEC, &patience);
	for (uint32_t iter = 0;; iter++) {
		if (hakios_gpu_done(fence)) {
			if (gpu_history_result(&gHistory, fence) != GPU_WAIT_OK) return false;
			if (gpu_smmu_watching) hakios_gpu_smmu_idle();
			if (iter != 0) {
				gGPUStat.waits++;
				gGPUStat.waiting += mach_absolute_time() - began;
			}
			return true;
		}
		if (mach_absolute_time() - began >= patience || gGPUReported) {
			break;                  /* (a GPU that has stopped answering is not waited for again) */
		}
		const uint32_t askUs = iter < 8 ? 50 : iter < 16 ? 100 : GPU_ASK_AGAIN_US;
		IOLockUnlock(gGPULock);
		delay_for_interval(askUs, NSEC_PER_USEC);
		IOLockLock(gGPULock);
	}
	/*
	 * A wait of a second or more that came to nothing: the core has stopped answering. What it
	 * and its SMMU context say is put down, and then, with boot-arg gpu_recover=1, the core is
	 * reset and started again, which gives up the submission that hung and leaves later ones
	 * the core's own. Without that -- or if it does not work -- nothing is waited for again in
	 * this run: a GPU that may yet write memory of ours is given nothing more. Either way this
	 * wait has failed, and says so: the submission did not finish.
	 */
	if (milliseconds >= 1000 && !gGPUReported) {
		if (hakios_gpu_restart_enabled() && gpuProduced(fence)) return true;
		gpuStopped("no answer");
		if (hakios_gpu_restart_enabled() && !gGPUReported) return gpuProduced(fence);
	}
	return false;
}

/*
 * With two rings: every one of `fences` (0s left out) done, in `milliseconds` together -- as gpuWait, of which this is
 * one call a fence, each with what is left of the time.
 */
static bool
gpuWaitList(const uint32_t * fences, unsigned count, uint64_t milliseconds)
{
	uint64_t began = mach_absolute_time(), ns, used;

	for (unsigned i = 0; i < count; i++) {
		if (fences[i] == 0) {
			continue;
		}
		absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
		used = ns / NSEC_PER_MSEC;
		if (!gpuWait(fences[i], used < milliseconds ? milliseconds - used : 0)) {
			return false;
		}
	}
	return true;
}

/* Freeze a completed v1 frame and exclude later writers under the submit lock. */
bool
MiniIOSurfacePinScanout(MiniIOSurface *s, uint32_t fence)
{
	if (!gGPULock || !s || !s->ubwcOwner || !fence) return false;
	IOLockLock(gGPULock);
	const bool ok = hakios_gpu_ready() && !gGPUReported &&
	    __atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE) == fence && gpuProduced(fence);
	if (ok) {
		__atomic_add_fetch(&s->pairAccess.readers, 1u, __ATOMIC_SEQ_CST);
		OSIncrementAtomic((volatile SInt32 *)&s->shownReading);
	}
	IOLockUnlock(gGPULock);
	return ok;
}

/* Serialize the last generation check and the two reader claims with submit.
 * Both objects already have independent kernel holds. Do not wait here. */
bool
MiniIOSurfacePinPair(MiniIOSurface *bottom, MiniIOSurface *upper, uint32_t first, uint32_t second)
{
	if (!gGPULock || bottom == upper || !first || !second) return false;
	IOLockLock(gGPULock);
	const bool ok = hakios_gpu_ready() && !gGPUReported &&
	    gpu_pair_ready(first, second, __atomic_load_n(&bottom->drawn, __ATOMIC_ACQUIRE),
	    __atomic_load_n(&upper->drawn, __ATOMIC_ACQUIRE), gpuProduced(first), gpuProduced(second)) &&
	    fb_pair_enter(&bottom->pairAccess, &upper->pairAccess, __atomic_load_n(&bottom->fbUnlocked, __ATOMIC_ACQUIRE),
	    __atomic_load_n(&upper->fbUnlocked, __ATOMIC_ACQUIRE));
	if (ok) {
		OSIncrementAtomic((volatile SInt32 *)&bottom->shownReading);
		OSIncrementAtomic((volatile SInt32 *)&upper->shownReading);
	}
	IOLockUnlock(gGPULock);
	return ok;
}

bool
MiniIOSurfaceDrawn(MiniIOSurface * surface, uint64_t milliseconds, struct mini_submit_stamp * stamp)
{
	uint32_t fence = __atomic_load_n(&surface->drawn, __ATOMIC_ACQUIRE);
	bool done = true;

	if (fence != 0 && gGPULock != NULL) {
		IOLockLock(gGPULock);
		if (stamp != NULL) {
			*stamp = gStamps[fence % GPU_OWNERS];
			if (stamp->fence != fence) {
				stamp->at = stamp->held = 0;   /* slot reused: never attribute to a different job */
				stamp->pid = 0;
			}
			stamp->fence = fence;
		}
		done = !hakios_gpu_ready() || gpuWait(fence, milliseconds);
		IOLockUnlock(gGPULock);
	}
	return done;
}

/*
 * Boot-arg touch_lat=1: a line for every wait of a program's for the GPU that took a millisecond or
 * more ("tl: f KIND US at US"), for telling apart what holds a frame up (tools/frames.py).
 */
static TUNABLE(uint32_t, gWaitLines, "touch_lat", 0);

static void
slowWait(const char * kind, uint64_t began)
{
	uint64_t now = mach_absolute_time(), ns, at;

	if (!gWaitLines) {
		return;
	}
	absolutetime_to_nanoseconds(now - began, &ns);
	if (ns >= NSEC_PER_MSEC) {
		absolutetime_to_nanoseconds(now, &at);
		hakios_tl("tl: f %s %llu at %llu\n", kind, ns / 1000, at / 1000);
	}
}

/* How long from now a time of msm's is, in milliseconds; 0: now or past. */
static uint64_t
millisecondsUntil(const struct msm_timespec * when)
{
	uint64_t now;
	int64_t left, end;

	absolutetime_to_nanoseconds(mach_continuous_time(), &now);
	/* the seconds are the caller's: a number too big to be nanoseconds is a time far ahead (or far behind), not a wrapped one */
	if (__builtin_mul_overflow(when->seconds, (int64_t) NSEC_PER_SEC, &end) || __builtin_add_overflow(end, when->nanoseconds, &end)) {
		return when->seconds > 0 && when->nanoseconds >= 0 ? GPU_PATIENCE_MS : 0;
	}
	if (end <= 0) {
		return 0;                       /* (the clock's reading is never negative: this is past) */
	}
	left = end - (int64_t) now;
	if (left <= 0) {
		return 0;
	}
	return (uint64_t) left / NSEC_PER_MSEC > GPU_PATIENCE_MS ? GPU_PATIENCE_MS : (uint64_t) left / NSEC_PER_MSEC;
}

/*
 * A wait that was to end at a time that had passed when it was asked for, and the GPU was not
 * done: whoever asked goes on as if it were (a picture is shown half drawn). That is what comes
 * of a caller whose clock is not this one, so the first few are told.
 */
static void
waitOver(const struct msm_timespec * when, uint32_t fence)
{
	static uint32_t told;
	uint64_t now;

	gGPUStat.over++;
	if (told < 4) {
		told++;
		absolutetime_to_nanoseconds(mach_continuous_time(), &now);
		IOLog("HakiosGPU: a wait for submission %u, which is not done, until %lld.%09lld s, asked for at %llu.%09llu s: "
		    "over before it began\n", fence, when->seconds, when->nanoseconds, now / NSEC_PER_SEC, now % NSEC_PER_SEC);
	}
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

class HakiosGPU : public IOService
{
	OSDeclareDefaultStructors(HakiosGPU);

public:
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(HakiosGPU, IOService);

bool
HakiosGPU::start(IOService * provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	setProperty(kIOUserClientClassKey, "HakiosGPUUserClient");
	setName("HakiosGPU");
	registerService();
	return true;
}

/* Single service lifetime, same locking as stop and recovery. No wait for a
 * callback while holding gGPULock. A pending callback after stop sees the
 * disabled flag and neither reads the sensors nor schedules another call. */
static thread_call_t gGPUGuardCall;

/*
 * One timer (THREAD_CALL_OPTIONS_ONCE), rearmed after this returns. Aggregate
 * outside gGPULock. Flush a slow tick right away so the end of that interval
 * can be placed on the same time axis as Q and display completions. Wait is
 * time spent acquiring the lock, held is only the work inside the lock.
 */
static void
gpuGuardTime(uint64_t start, uint64_t acquired, uint64_t done)
{
	static uint64_t first, wait, held, maxWait, maxHeld;
	static unsigned count;
	uint64_t w, h, at;

	absolutetime_to_nanoseconds(acquired - start, &w);
	absolutetime_to_nanoseconds(done - acquired, &h);
	if (!count) {
		first = start;
	}
	wait += w;
	held += h;
	maxWait = MAX(maxWait, w);
	maxHeld = MAX(maxHeld, h);
	if (++count == 20 || MAX(w, h) >= 500000) {
		uint64_t from;
		absolutetime_to_nanoseconds(first, &from);
		absolutetime_to_nanoseconds(done, &at);
		hakios_tl("tl: G %u from %llu at %llu: wait=%llu max=%llu held=%llu max=%llu\n",
		    count, from / 1000, at / 1000, wait / 1000, maxWait / 1000, held / 1000, maxHeld / 1000);
		count = 0;
		wait = held = maxWait = maxHeld = 0;
	}
}

static void
gpuGuardTick(thread_call_param_t unused0 __unused, thread_call_param_t unused1 __unused)
{
	uint64_t deadline;
	bool trace = gGPUTraceOwner && gpu_log;
	uint64_t start = trace ? mach_absolute_time() : 0;

	IOLockLock(gGPULock);
	uint64_t acquired = trace ? mach_absolute_time() : 0;
	unsigned ms = gGPUReported ? 0 : hakios_alioth_gpu_guard_tick();
	uint64_t done = trace ? mach_absolute_time() : 0;
	IOLockUnlock(gGPULock);
	if (ms) {
		if (trace) {
			gpuGuardTime(start, acquired, done);
		}
		clock_interval_to_deadline(ms, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(gGPUGuardCall, deadline);
	}
}

/* Never vote from the touch path or move the periodic watchdog's deadline.
 * Like gGPUGuardCall this lives for the boot. The stop path takes gGPULock. */
static thread_call_t gGPUBoostCall;

static void
gpuBoostWake(void)
{
	thread_call_enter(gGPUBoostCall);
}

static void
gpuBoostTick(thread_call_param_t unused0 __unused, thread_call_param_t unused1 __unused)
{
	IOLockLock(gGPULock);
	bool retry = !gGPUReported && hakios_alioth_gpu_boost_tick();
	IOLockUnlock(gGPULock);
	if (retry) {
		uint64_t deadline;
		clock_interval_to_deadline(1, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(gGPUBoostCall, deadline);
	}
}

static void spareStart(void);

bool
HakiosGPUStart(void)
{
	IOService * provider = IOService::getPlatform();
	HakiosGPU * gpu;
	uint32_t cached = 0, owner = 0;

	(void)PE_parse_boot_argn("fb_rotation", &gGPURotation, sizeof(gGPURotation));
	(void)PE_parse_boot_argn("gpu_cost_at", &gGPUCostAt, sizeof(gGPUCostAt));
	if (gGPUCostAt) {
		(void)PE_parse_boot_argn("gpu_cost_next", &gGPUCostNext, sizeof(gGPUCostNext));
	}
	gGPUTraceOwner = PE_parse_boot_argn("gpu_log_owner", &owner, sizeof(owner)) && owner == 1;
	gGPUCached = PE_parse_boot_argn("gpu_cached", &cached, sizeof(cached)) && cached != 0;
	(void)PE_parse_boot_argn("gpu_fair_ms", &gGPUFairMs, sizeof(gGPUFairMs));
	hakios_cputop_start();                         /* (boot-arg cputop=S: who the CPUs work for; bsd/dev/board/cputop.c) */
	gGPUFairMs = MIN(gGPUFairMs, 500u);             /* (a wait of a second is taken for a GPU that has stopped: gpuWait) */
	gGPULock = IOLockAlloc();
	spareStart();
	gpu = OSTypeAlloc(HakiosGPU);
	if (gpu == NULL || provider == NULL || !gpu->init() || !gpu->attach(provider)) {
		OSSafeReleaseNULL(gpu);
		IOLog("HakiosGPU: cannot create the service\n");
		return false;
	}
	bool started = gpu->start(provider);
	if (!started) {
		gpu->detach(provider);
		IOLog("HakiosGPU: the service did not start\n");
	} else if (gGPULock && hakios_gpu_timer_requested() && !gGPUGuardCall) {
		gGPUGuardCall = thread_call_allocate_with_options(gpuGuardTick, NULL, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
		if (gGPUGuardCall) {
			gpuGuardTick(NULL, NULL);
			if (hakios_alioth_gpu_boost_enabled()) {
				gGPUBoostCall = thread_call_allocate_with_options(gpuBoostTick, NULL,
				    THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
				if (gGPUBoostCall) {
					hakios_alioth_set_down_wake(gpuBoostWake);
				} else {
					IOLog("alioth-boost: no deferred call, submission checks only\n");
				}
			}
		} else {
			IOLog("HakiosGPU: no GPU timer, guard and runtime rest unavailable\n");
		}
	}
	gpu->release();
	return started && gGPULock != NULL;
}

/* The run is ending (board/adreno.c): nobody is in the middle of anything when the GPU goes. */
void
HakiosGPUStop(void)
{
	IOLockLock(gGPULock);
	MiniIOSurface::snapshotReport();
	hakios_gpu_stop();
	IOLockUnlock(gGPULock);
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

struct gpu_buffer {
	struct gpu_stamp                stamp;          /* for this live mapping only */
	IOMemoryDescriptor *            memory;         /* NULL: this handle is free */
	uint8_t *                       kernel;         /* where it is in the kernel */
	MiniIOSurface *                 surface;        /* whose memory it is, when not its own */
	bool                            client;         /* the client's own pages (no kernel view: out of the cache by their physical addresses) */
	uint64_t                        address;        /* the GPU's for it */
	uint64_t                        size;
	uint32_t                        flags;
	uint32_t                        seed;           /* the surface's when it was last pushed out of the cache, */
	uint64_t                        pushed;         /* ... and when that was */
	bool                            seen;           /* by the program: mapped, and from then on written by it */
	uint32_t                        fence;          /* the last submission that names it (0: none has) */
	uint64_t                        flushSize;      /* what of it is pushed out of the cache, when not all (0: all) */
	IOMemoryMap *                   map;            /* a kHakiosHost buffer's pages in the kernel (for the cache pushes) */
	uint32_t                        flushed;        /* the submission (fFlushes) that last looked at it for the cache: once a submission */
};

/*
 * A buffer given back while the GPU is still at it: its memory and its place in the GPU's
 * address space are kept until the submission is done, and nobody waits for that. (A window
 * server that makes a surface for every frame gives the last frame's back while the GPU draws
 * this one: waiting there, for all the GPU had been given, cost it some five milliseconds a
 * frame.)
 */
struct gpu_left {
	IOMemoryDescriptor *            memory;
	IOMemoryMap *                   map;            /* gpu_buffer's */
	MiniIOSurface *                 surface;
	bool                            client;
	uint64_t                        address, size;
	uint32_t                        fence, flags;
};
#define GPU_LEFT                64
/*
 * ...and as many as that again, and again, up to GPU_LEFT_MOST, rather than wait: with all GPU_LEFT taken the buffer given
 * back was waited for (up to a second, gGPULock let go), and the program's thread with it -- the window server's, which
 * gives back the textures of a frame as the frame completes: an application closing for the first time (its snapshot,
 * the blur's textures) filled the 64, and its completions stopped for 700-880 ms while the GPU went on drawing, each
 * frame after it reported in a burst (setc2, 26.11). Waited for only at GPU_LEFT_MOST.
 */
#define GPU_LEFT_MOST           4096

/*
 * A buffer of the program's own given back, and done with: kept, memory and place in the GPU's
 * address space, for the next one of the same size and kind. CoreAnimation makes a new texture to
 * draw a blur into for every frame of an animation with one (Search: 1082 x 1226, 6 MB with Mesa's
 * rounding), and gives them back only later, a score at a time; Mesa keeps what is given back for
 * a second and then lets it go. Each made afresh here took 2 to 3.5 ms of the window server's frame
 * (memory got, cleared, made write-combined, and entered page by page into the GPU's address
 * space). A buffer kept is given again as it is, not cleared: it was the same program's (Mesa's own
 * cache gives buffers back the same way). At most GPU_KEPT_BYTES are kept (the one kept longest
 * makes way), none for longer than GPU_KEPT_SECONDS. rc.jobs.fps, Search: 8 such textures made
 * slowly instead of 77, the window server's frames drawn in 6.8 ms instead of 9.3-10 (median).
 */
struct gpu_kept {
	IOMemoryDescriptor *            memory;         /* NULL: this place is free */
	uint8_t *                       kernel;
	uint64_t                        address, size, since;
	uint32_t                        flags;
};
#define GPU_KEPT                96
#define GPU_KEPT_BYTES          (192ull << 20)
#define GPU_KEPT_SECONDS        60              /* a buffer not asked for again in so long is let go */
#define GPU_KEEP_FROM           (16u << 10)     /* bytes: smaller ones are not worth it */
static TUNABLE(uint32_t, gGPUKeep, "gpu_keep", 1);      /* boot-arg gpu_keep=0 (a test): none kept; gpu_keep=2: kept ones cleared when given again */

/*
 * Pre-allocated spare GPU buffers (1..32 MiB): a background thread keeps recently allocated sizes wired,
 * zeroed, cache-flushed, and mapped into the GPU SMMU so gemNew serves hot allocations without blocking frames.
 */
#define GPU_SPARE_SIZES         6
#define GPU_SPARE_EACH          2
#define GPU_SPARES              (GPU_SPARE_SIZES * GPU_SPARE_EACH)
#define GPU_SPARE_FROM          (1ull << 20)
#define GPU_SPARE_TO            (32ull << 20)
#define GPU_SPARE_BYTES         (96ull << 20)
#define GPU_SPARE_SECONDS       300
#define GPU_SPARE_RUN           256
#define GPU_SPARE_PRIORITY      20
static TUNABLE(uint32_t, gGPUSpare, "gpu_spare", 1);
struct gpu_spare_size {
	uint64_t                        size, last;
	uint32_t                        asked;
};
struct gpu_spare {
	IOBufferMemoryDescriptor *      memory;
	uint64_t                        address, size;
	bool                            making;
};
static struct gpu_spare_size gSpareSizes[GPU_SPARE_SIZES];
static struct gpu_spare gSpares[GPU_SPARES];
static uint64_t gSpareBytes;
static uint32_t gSpareGiven, gSpareMissed, gSpareMade;
extern "C" kern_return_t kernel_thread_start_priority(thread_continue_t continuation, void * parameter, integer_t priority,
    thread_t * new_thread);
extern "C" void thread_deallocate(thread_t thread);

extern "C" uint64_t hakios_gpu_trim_all(void);

static IOBufferMemoryDescriptor *
gpuMakeMemory(uint64_t size)
{
	IOBufferMemoryDescriptor * memory = NULL;

	for (int attempt = 0; attempt < 2; attempt++) {
		memory = IOBufferMemoryDescriptor::inTaskWithOptions(NULL, kIODirectionInOut |
		    kIOMemoryPageable | (gGPUCached ? 0 : kIOMapWriteCombineCache), (vm_size_t) size, PAGE_SIZE);
		if (memory != NULL && memory->prepare() != kIOReturnSuccess) {
			memory->release();
			memory = NULL;
		}
		if (memory != NULL || attempt != 0 || hakios_gpu_trim_all() == 0) {
			break;
		}
	}
	if (memory != NULL) {
		IOMemoryMap * passing = memory->map(kIOMapAnywhere | kIOMapDefaultCache);
		if (passing != NULL) {
			bzero((void *) passing->getVirtualAddress(), (size_t) size);
			hakios_gpu_to_memory((void *) passing->getVirtualAddress(), size);
			passing->release();
		}
	}
	return memory;
}

static void
spareAsked(uint64_t size, bool missed)
{
	struct gpu_spare_size * e = NULL, * least = NULL;

	if (gGPUSpare == 0 || size < GPU_SPARE_FROM || size > GPU_SPARE_TO) {
		return;
	}
	for (uint32_t i = 0; i < GPU_SPARE_SIZES && e == NULL; i++) {
		struct gpu_spare_size * s = &gSpareSizes[i];

		if (s->size == size) {
			e = s;
		} else if (least == NULL || (least->size != 0 && (s->size == 0 || s->last < least->last))) {
			least = s;
		}
	}
	if (e == NULL) {
		if (!missed) {
			return;
		}
		e = least;
		e->size = size;
		e->asked = 0;
	}
	e->last = mach_absolute_time();
	if (missed) {
		e->asked++;
		gSpareMissed++;
	}
	IOLockWakeup(gGPULock, &gSpares, false);
}

static void
spareDrop(struct gpu_spare * s)
{
	if (hakios_gpu_ready()) {
		if (hakios_gpu_unmap(s->address, s->size)) {
			hakios_gpu_address_free(s->address, s->size);
		} else {
			s->memory->retain();
		}
	}
	s->memory->release();
	s->memory = NULL;
	gSpareBytes -= s->size;
	s->size = 0;
}

static void
spareThread(void * parameter __unused, wait_result_t result __unused)
{
	IOLockLock(gGPULock);
	for (;;) {
		uint64_t now = mach_absolute_time(), old, size = 0, deadline;
		struct gpu_spare * slot = NULL;

		nanoseconds_to_absolutetime(GPU_SPARE_SECONDS * NSEC_PER_SEC, &old);
		for (uint32_t i = 0; i < GPU_SPARE_SIZES; i++) {
			if (gSpareSizes[i].size != 0 && now - gSpareSizes[i].last > old) {
				bzero(&gSpareSizes[i], sizeof(gSpareSizes[i]));
			}
		}
		for (uint32_t i = 0; i < GPU_SPARES; i++) {
			bool wanted = false;

			if (gSpares[i].memory == NULL || gSpares[i].making) {
				continue;
			}
			for (uint32_t j = 0; j < GPU_SPARE_SIZES; j++) {
				wanted |= gSpareSizes[j].size == gSpares[i].size;
			}
			if (!wanted) {
				spareDrop(&gSpares[i]);
			}
		}
		for (uint32_t j = 0; size == 0 && j < GPU_SPARE_SIZES && hakios_gpu_ready(); j++) {
			struct gpu_spare_size * e = &gSpareSizes[j];
			uint32_t have = 0;

			if (e->size == 0 || gSpareBytes + e->size > GPU_SPARE_BYTES) {
				continue;
			}
			for (uint32_t i = 0; i < GPU_SPARES; i++) {
				have += (gSpares[i].memory != NULL || gSpares[i].making) && gSpares[i].size == e->size;
			}
			if (have < MIN(e->asked, (uint32_t) GPU_SPARE_EACH)) {
				size = e->size;
			}
		}
		for (uint32_t i = 0; size != 0 && slot == NULL && i < GPU_SPARES; i++) {
			if (gSpares[i].memory == NULL && !gSpares[i].making) {
				slot = &gSpares[i];
			}
		}
		if (slot == NULL) {
			clock_interval_to_deadline(30, NSEC_PER_SEC, &deadline);
			(void) IOLockSleepDeadline(gGPULock, &gSpares, deadline, THREAD_UNINT);
			continue;
		}
		slot->making = true;
		slot->size = size;
		gSpareBytes += size;
		IOLockUnlock(gGPULock);

		IOBufferMemoryDescriptor * memory = gpuMakeMemory(size);
		uint64_t address = 0;
		bool mapped = memory != NULL;

		IOLockLock(gGPULock);
		if (mapped && (!hakios_gpu_ready() || (address = hakios_gpu_address(size)) == 0)) {
			mapped = false;
		}
		for (uint64_t offset = 0; mapped && offset < size; offset += 4096) {
			IOByteCount got = 0;
			addr64_t phys = memory->getPhysicalSegment(offset, &got, kIOMemoryMapperNone);

			mapped = phys != 0 && hakios_gpu_map_owned(address + offset, phys, false);
			if (mapped && ((offset >> 12) + 1) % GPU_SPARE_RUN == 0 && offset + 4096 < size) {
				hakios_gpu_mapped();
				IOLockUnlock(gGPULock);
				IOLockLock(gGPULock);
				mapped = hakios_gpu_ready();
			}
		}
		if (mapped) {
			hakios_gpu_mapped();
			slot->memory = memory;
			slot->address = address;
			gSpareMade++;
		} else {
			if (address != 0 && hakios_gpu_ready()) {
				if (hakios_gpu_unmap(address, size)) {
					hakios_gpu_address_free(address, size);
				} else {
					memory->retain();
				}
			}
			if (memory != NULL) {
				memory->release();
			}
			slot->size = 0;
			gSpareBytes -= size;
			clock_interval_to_deadline(5, NSEC_PER_SEC, &deadline);
			slot->making = false;
			(void) IOLockSleepDeadline(gGPULock, &gSpareMade, deadline, THREAD_UNINT);
			continue;
		}
		slot->making = false;
	}
}

static void
spareStart(void)
{
	thread_t thread;

	if (gGPUSpare != 0 &&
	    kernel_thread_start_priority((thread_continue_t) spareThread, NULL, GPU_SPARE_PRIORITY, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
		IOLog("HakiosGPU: pre-allocated spare buffers enabled (%llu-%llu MiB, %u each, %llu MiB max; gpu_spare=0 to disable)\n",
		    GPU_SPARE_FROM >> 20, GPU_SPARE_TO >> 20, GPU_SPARE_EACH, GPU_SPARE_BYTES >> 20);
	}
}

class HakiosGPUUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(HakiosGPUUserClient);

	task_t                  fTask;
	struct gpu_buffer *     fBuffers;               /* handle n is fBuffers[n - 1] */
	struct gpu_stamp_book   fStamps;                /* optional, under gGPULock */
	uint64_t                fStampTicks;
	uint32_t                fStampImports, fStampDrops, fStampMisses;
	bool                    fClosed;                /* clientClose() gives everything back: nothing more is made (under gGPULock) */
	bool                    fScanoutClient;
	bool                    fShotClient;
	MiniIOSurface *         fShotSource;
	uint64_t                fShotTicket, fShotEpoch;
	uint32_t                fShotWriter, fShotFence, fShotHandle, fShotSid;
	IOReturn shot(struct scan_shot_call *r);
	void shotEnd(void);
	uint32_t                fNextQueue;
	uint32_t                fNextBuffer;            /* where the search for a free handle starts: one given back is not the next given */
	uint32_t                fBufferCount;
	uint64_t                fBufferBytes;
	uint32_t                fSubmits;
	uint32_t                fFlushes;               /* submissions that pushed buffers out of the cache (gpu_buffer.flushed; never 0) */
	uint32_t                fStrangers;             /* requests that named a buffer the client does not have */
	uint32_t                fLastFence;             /* this client's last submission */
	bool                    fYields;                /* ... which the next waits for (gpu_fair_ms): not the window server */
	char                    fName[32];              /* the program's, for what the log says of a submission that hangs */
	char                    fLogName[32];           /* a single token made once, outside gGPULock */
	int                     fPid;
	struct gpu_left *       fLeft;                  /* fLeftRoom of them (GPU_LEFT, grown up to GPU_LEFT_MOST) */
	uint32_t                fLeftCount, fLeftRoom;
	struct gpu_kept         fKept[GPU_KEPT];
	uint64_t                fKeptBytes;

	struct gpu_buffer * buffer(uint32_t handle);
	struct gpu_buffer * newBuffer(IOMemoryDescriptor * memory, uint64_t from, uint64_t size, uint32_t flags, uint32_t * handle,
	    uint64_t shift = 0, uint64_t length = 0, bool owned = false, bool * pinned = NULL);
	void freeBuffer(struct gpu_buffer * b);
	void giveBack(void);
	bool keep(IOMemoryDescriptor * memory, uint8_t * kernel, uint64_t address, uint64_t size, uint32_t flags);
	IOReturn hostBuffer(struct hakios_host * request);
	IOReturn userBuffer(struct hakios_user_memory * request);
	void dropKept(struct gpu_kept * k);
	void reap(void);
	IOReturn gemNew(struct msm_gem_new * request);
	IOReturn surfaceBuffer(struct hakios_surface * request);
	IOReturn clientSurfaceBuffer(MiniIOSurface * s, struct hakios_surface * request, uint64_t began);
	IOReturn gemInfo(struct msm_gem_info * request);
	IOReturn submit(struct msm_gem_submit * request);
	IOReturn show(const struct hakios_show * request);

public:
	bool says(uint64_t address, const char * which);
	void memoryUse(uint64_t * own, uint64_t * surfaces, uint32_t * buffers, uint64_t * kept) const;
	const char * line(uint64_t own, uint64_t surfaces, uint32_t buffers, uint64_t kept)
	{
		static char text[96];   /* (with gGPULock held: one caller at a time) */

		snprintf(text, sizeof(text), "%6d %-20s %5u buffers, own %5llu MB, surfaces %4llu MB, kept %4llu MB", fPid, fName, buffers,
		    own >> 20, surfaces >> 20, kept >> 20);
		return text;
	}
	uint64_t trimKept(uint64_t now, uint64_t age);
	virtual bool initWithTask(task_t owningTask, void * securityID, UInt32 type, OSDictionary * properties) APPLE_KEXT_OVERRIDE;
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits * options, IOMemoryDescriptor ** memory) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments * args,
	    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(HakiosGPUUserClient, IOUserClient);

/*
 * The clients there are, for a submission the core does not finish: whose command buffers it was in (gpuSayWhose). A
 * hang during the control centre's animation (scan2's run, 25.11) left a submission and two addresses, and nothing to
 * say which program's work it was.
 */
#define GPU_CLIENTS     64
static HakiosGPUUserClient * gGPUClients[GPU_CLIENTS];

/* With the lock held: what the client has -- its own buffers' bytes, the surfaces' it draws into, how many, what it keeps */
void
HakiosGPUUserClient::memoryUse(uint64_t * own, uint64_t * surfaces, uint32_t * buffers, uint64_t * kept) const
{
	*own = *surfaces = 0;
	*buffers = 0;
	for (uint32_t i = 0; fBuffers != NULL && i < GPU_BUFFERS; i++) {
		if (fBuffers[i].memory != NULL) {
			(*buffers)++;
			*(fBuffers[i].surface != NULL ? surfaces : own) += fBuffers[i].size;
		}
	}
	*kept = fKeptBytes;
}

/* With the lock held: the kept buffers given back longer than AGE ago let go (AGE 0: all of them); the bytes let go */
uint64_t
HakiosGPUUserClient::trimKept(uint64_t now, uint64_t age)
{
	uint64_t freed = 0;

	for (uint32_t i = 0; i < GPU_KEPT; i++) {
		if (fKept[i].memory != NULL && (age == 0 || now - fKept[i].since > age)) {
			freed += fKept[i].size;
			dropKept(&fKept[i]);
		}
	}
	return freed;
}

/*
 * The kept buffers (struct gpu_kept) were let go only when their own program asked for a buffer again: a program gone to
 * the background, or one that stopped animating, held up to GPU_KEPT_BYTES of them for good -- memory that is no
 * task's, which the memory status (jetsam) neither counts against anybody nor can take back. After a few tours of the
 * system the IOKit's wired memory had grown 620 -> 857 MB (28.11, warm2-4). Now every GPU_TRIM_EVERY seconds, those given
 * back longer than hakios_gpu_kept_seconds ago go, and all of them while the system's memory is low (memorystatus_level
 * under GPU_TRIM_LOW per cent) -- and all of them, every program's, before a buffer or a surface is refused for want of
 * memory (hakios_gpu_trim_all).
 */
#define GPU_TRIM_EVERY  5
#define GPU_TRIM_LOW    15
extern "C" uint32_t hakios_gpu_kept_seconds;    /* (board/adreno.c: sysctl kern.hakios.gpu_kept_seconds; 0: no trimming) */
extern "C" unsigned int memorystatus_level;     /* (bsd/kern/kern_memorystatus.c: the memory available, per cent) */
static thread_call_t gGPUTrimCall;
static uint64_t gGPUTrimmed;                    /* bytes let go so, for the report */

extern "C" uint64_t
hakios_gpu_trim_all(void)
{
	uint64_t freed = 0, now = mach_absolute_time();

	if (gGPULock == NULL) {
		return 0;
	}
	IOLockLock(gGPULock);
	for (unsigned i = 0; i < GPU_CLIENTS; i++) {
		if (gGPUClients[i] != NULL) {
			freed += gGPUClients[i]->trimKept(now, 0);
		}
	}
	gGPUTrimmed += freed;
	IOLockUnlock(gGPULock);
	return freed;
}

static void
gpuTrim(thread_call_param_t unused0 __unused, thread_call_param_t unused1 __unused)
{
	uint32_t seconds = hakios_gpu_kept_seconds;
	uint64_t deadline;

	if (memorystatus_level != 0 && memorystatus_level < GPU_TRIM_LOW) {
		hakios_gpu_trim_all();
	} else if (seconds != 0) {
		uint64_t now = mach_absolute_time(), age, freed = 0;

		nanoseconds_to_absolutetime((uint64_t) seconds * NSEC_PER_SEC, &age);
		IOLockLock(gGPULock);
		for (unsigned i = 0; i < GPU_CLIENTS; i++) {
			if (gGPUClients[i] != NULL) {
				freed += gGPUClients[i]->trimKept(now, age);
			}
		}
		gGPUTrimmed += freed;
		IOLockUnlock(gGPULock);
	}
	clock_interval_to_deadline(GPU_TRIM_EVERY, NSEC_PER_SEC, &deadline);
	thread_call_enter_delayed(gGPUTrimCall, deadline);
}

/*
 * What the GPU's clients hold, for sysctl kern.hakios.gpu_memory (board/adreno.c): a line a client -- its pid
 * and name, its buffers, the bytes of its own and of the surfaces it draws into, what it keeps for later --, the
 * totals, and the surfaces' (MiniIOSurfaceReport). Asked rarely: every buffer of every client is looked at.
 */
extern "C" int
hakios_gpu_memory_report(char * out, size_t room)
{
	size_t at = 0;
	uint64_t allOwn = 0, allSurfaces = 0, allKept = 0;
	uint32_t clients = 0;

	if (gGPULock == NULL || room == 0) {
		return 0;
	}
	IOLockLock(gGPULock);
	for (unsigned i = 0; i < GPU_CLIENTS; i++) {
		HakiosGPUUserClient * c = gGPUClients[i];
		uint64_t own, surfaces, kept;
		uint32_t buffers;

		if (c == NULL) {
			continue;
		}
		c->memoryUse(&own, &surfaces, &buffers, &kept);
		clients++;
		allOwn += own;
		allSurfaces += surfaces;
		allKept += kept;
		if (at < room) {
			at += (size_t) snprintf(out + at, room - at, "%s\n", c->line(own, surfaces, buffers, kept));
		}
	}
	if (at < room) {
		at += (size_t) snprintf(out + at, room - at, "gpu: %u clients, own %llu MB, surfaces %llu MB, kept %llu MB; trimmed %llu MB so far\n",
		    clients, allOwn >> 20, allSurfaces >> 20, allKept >> 20, gGPUTrimmed >> 20);
	}
	IOLockUnlock(gGPULock);
	if (at < room) {
		uint64_t count, bytes, keptBytes;

		MiniIOSurfaceReport(&count, &bytes, &keptBytes);
		at += (size_t) snprintf(out + at, room - at, "surfaces: %llu, %llu MB; %llu MB of memory kept for the next\n", count, bytes >> 20,
		    keptBytes >> 20);
		uint64_t syncs, waits, waited;
		MiniIOSurfaceLockReport(&syncs, &waits, &waited);
		if (at < room) {
			at += (size_t) snprintf(out + at, room - at, "surface locks after the GPU drew: %llu, %llu of them waited for it, %llu us in all\n",
			    syncs, waits, waited);
		}
	}
	return (int) (at < room ? at : room - 1);
}

/* With the lock held: the program whose buffer ADDRESS (the GPU's) is in, said, and whether there was one */
bool
HakiosGPUUserClient::says(uint64_t address, const char * which)
{
	for (uint32_t i = 0; fBuffers != NULL && i < GPU_BUFFERS; i++) {
		const struct gpu_buffer * b = &fBuffers[i];

		if (b->memory != NULL && address >= b->address && address < b->address + b->size) {
			hakios_tl("HakiosGPU: %s at %#llx is %s's (pid %d): its buffer %u of %llu KB, %#llx into it%s; its submissions %u, the last %u\n",
			    which, (unsigned long long) address, fName, fPid, i + 1, (unsigned long long) (b->size >> 10),
			    (unsigned long long) (address - b->address), b->surface != NULL ? ", a surface's" : "", fSubmits, fLastFence);
			return true;
		}
	}
	return false;
}

static void
gpuSayWhose(void)
{
	uint64_t ib[2] = { 0, 0 };
	static const char * const which[2] = { "the first command buffer", "the second command buffer" };

	hakios_gpu_ib(ib);
	for (unsigned k = 0; k < 2; k++) {
		bool said = false;

		for (unsigned i = 0; i < GPU_CLIENTS && !said && ib[k] != 0; i++) {
			said = gGPUClients[i] != NULL && gGPUClients[i]->says(ib[k], which[k]);
		}
		if (!said && ib[k] != 0) {
			hakios_tl("HakiosGPU: %s at %#llx is in no client's buffers\n", which[k], (unsigned long long) ib[k]);
		}
	}
}

bool
HakiosGPUUserClient::initWithTask(task_t owningTask, void * securityID, UInt32 type, OSDictionary * properties)
{
	if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) {
		return false;
	}
	/* (held: the requests that wire its pages name it, and a request from whoever has the connection may come after it is gone) */
	fTask = owningTask;
	task_reference(fTask);
	return true;
}

bool
HakiosGPUUserClient::start(IOService * provider)
{
	if (!hakios_gpu_ready() || !IOUserClient::start(provider)) {
		return false;
	}
	fStamps = {};
	fStampTicks = fStampImports = fStampDrops = fStampMisses = 0;
	fBuffers = IONewZero(struct gpu_buffer, GPU_BUFFERS);
	fLeft = IONewZero(struct gpu_left, GPU_LEFT);
	fLeftRoom = fLeft != NULL ? GPU_LEFT : 0;
	fPid = proc_selfpid();
	proc_name(fPid, fName, sizeof(fName));
	if (gGPUTraceOwner) {
		/* The kernel's process name may contain whitespace and delimiters. Preserve
		 * fName itself for exact comparisons and never let a client add a line. */
		size_t i = 0;
		for (; i < sizeof(fLogName) - 1 && fName[i]; i++) {
			char c = fName[i];
			fLogName[i] = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
			    (c >= '0' && c <= '9') || c == '-' || c == '.') ? c : '_';
		}
		if (i == 0) {
			fLogName[i++] = '_';
		}
		fLogName[i] = 0;
	}
	fYields = strcmp(fName, "backboardd") != 0;
	if (fBuffers != NULL) {
		bool first = false;

		IOLockLock(gGPULock);
		for (unsigned i = 0; i < GPU_CLIENTS; i++) {
			if (gGPUClients[i] == NULL) {
				gGPUClients[i] = this;
				break;
			}
		}
		if (gGPUTrimCall == NULL) {
			gGPUTrimCall = thread_call_allocate_with_options(gpuTrim, NULL, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
			first = gGPUTrimCall != NULL;
		}
		IOLockUnlock(gGPULock);
		if (first) {
			uint64_t deadline;

			clock_interval_to_deadline(GPU_TRIM_EVERY, NSEC_PER_SEC, &deadline);
			thread_call_enter_delayed(gGPUTrimCall, deadline);
		}
	}
	return fBuffers != NULL;
}

static void gpuStampBuffer(struct gpu_stamp_book *book, struct gpu_buffer *b, bool add);

/*
 * With the lock held, and the GPU done with everything it has been given (`idle`). If it is
 * not -- it has stopped answering -- the buffer's memory stays the GPU's for good: it may yet be
 * written, and must not be somebody else's by then.
 */
void
HakiosGPUUserClient::freeBuffer(struct gpu_buffer * slot)
{
	/*
	 * gpuWait() below lets go of the lock: take the buffer out of its handle first and work on a copy, so that
	 * a second close of the same handle (or the client's closing) cannot free the same memory and address twice.
	 */
	struct gpu_buffer saved = *slot;
	struct gpu_buffer * b = &saved;

	if (slot->stamp.serial) {
		const uint64_t start = mach_absolute_time();
		gpuStampBuffer(&fStamps, slot, false);
		fStampTicks += mach_absolute_time() - start;
		++fStampDrops;
	}
	slot->memory = NULL;
	slot->surface = NULL;
	slot->map = NULL;
	slot->client = false;
	fBufferCount--;
	fBufferBytes -= b->size;

	bool busy = hakios_gpu_ready() && b->fence != 0 && !hakios_gpu_done(b->fence);

	if (busy && fLeftCount == fLeftRoom) {
		reap();                                 /* (those the GPU is done with by now make room first) */
	}
	if (busy && fLeftCount == fLeftRoom && fLeftRoom < GPU_LEFT_MOST) {
		/* (more room, not a wait: GPU_LEFT_MOST. IONew with gGPULock held: a mutex, which may sleep) */
		const uint32_t room = MIN(fLeftRoom != 0 ? 2 * fLeftRoom : (uint32_t) GPU_LEFT, (uint32_t) GPU_LEFT_MOST);
		struct gpu_left * more = IONewZero(struct gpu_left, room);

		if (more != NULL) {
			if (fLeft != NULL) {
				memcpy(more, fLeft, sizeof(*fLeft) * fLeftCount);
				IODelete(fLeft, struct gpu_left, fLeftRoom);
			}
			fLeft = more;
			fLeftRoom = room;
		}
	}
	if (busy && fLeftCount == fLeftRoom) {
		busy = !gpuWait(b->fence, 1000);        /* (nowhere to keep it: this one is waited for) */
	}
	if (busy && fLeftCount < fLeftRoom) {
		struct gpu_left * left = &fLeft[fLeftCount++];

		left->memory = b->memory;
		left->map = b->map;
		left->surface = b->surface;
		left->client = b->client;
		left->address = b->address;
		left->size = b->size;
		left->fence = b->fence;
		left->flags = b->flags;
	} else {
		if (busy) {
			static uint32_t said;

			/*
			 * The GPU may still write it, its SMMU mapping is left: the pages under it are kept for good -- the buffer's own
			 * memory (for a surface made around its maker's memory that is the snapshot or the maker's pages, not the
			 * surface's state page), and the surface itself, whose going would free the snapshot and let the maker's
			 * pages go
			 */
			b->memory->retain();
			if (b->surface != NULL) {
				b->surface->retain();
			}
			if (said++ < 8) {
				IOLog("HakiosGPU: the GPU is not done with what it was given: a buffer of %llu bytes stays its own\n", b->size);
			}
		} else if (!fShotClient && b->surface == NULL && !b->client && hakios_gpu_ready() &&
		    keep(b->memory, b->kernel, b->address, b->size, b->flags)) {
			b->memory = NULL;               /* (now the kept one's) */
		} else if (hakios_gpu_ready()) {
			if (hakios_gpu_unmap(b->address, b->size)) {
				hakios_gpu_address_free(b->address, b->size);
			} else {
				if (b->memory != NULL) b->memory->retain();    /* (the 3D core may still reach them: the pages, and the addresses, stay its own) */
				/* MiniIOSurface::free can complete the client descriptor even with another reference to it. */
				if (b->surface != NULL && hakios_gpu_llc_quarantined()) b->surface->retain();
			}
		}
		if (b->map != NULL) {
			b->map->release();
		}
		if (b->memory != NULL) {
			b->memory->release();
		}
		if (b->surface != NULL) {
			MiniIOSurfaceDrop(b->surface);
		}
	}
}

/* The buffers that were given back early and that the GPU is done with now: freed. With the lock held. */
void
HakiosGPUUserClient::reap(void)
{
	for (uint32_t i = 0; i < fLeftCount;) {
		struct gpu_left * left = &fLeft[i];

		if (hakios_gpu_ready() && !hakios_gpu_done(left->fence)) {
			i++;
			continue;
		}
		if (left->surface == NULL && !left->client && hakios_gpu_ready() &&
		    keep(left->memory, NULL, left->address, left->size, left->flags)) {
			left->memory = NULL;
		} else if (hakios_gpu_ready()) {
			if (hakios_gpu_unmap(left->address, left->size)) {
				hakios_gpu_address_free(left->address, left->size);
			} else {
				if (left->memory != NULL) left->memory->retain(); /* (the 3D core may still reach them: the pages, and the addresses, stay its own) */
				if (left->surface != NULL && hakios_gpu_llc_quarantined()) left->surface->retain();
			}
		}
		if (left->map != NULL) {
			left->map->release();
		}
		if (left->memory != NULL) {
			left->memory->release();
		}
		if (left->surface != NULL) {
			MiniIOSurfaceDrop(left->surface);
		}
		*left = fLeft[--fLeftCount];
	}
}

/*
 * Everything of the client's given back, with the lock held (which freeBuffer() may let go of for a while): its buffers,
 * those given back early that the GPU is done with now, and those kept for it.
 */
void
HakiosGPUUserClient::giveBack(void)
{
	for (uint32_t i = 0; i < GPU_BUFFERS; i++) {
		if (fBuffers[i].memory != NULL) {
			freeBuffer(&fBuffers[i]);
		}
	}
	reap();
	for (uint32_t i = 0; i < GPU_KEPT; i++) {
		dropKept(&fKept[i]);
	}
}

IOReturn
HakiosGPUUserClient::clientClose(void)
{
	if (fBuffers != NULL) {
		IOLockLock(gGPULock);
		for (unsigned i = 0; i < GPU_CLIENTS; i++) {
			if (gGPUClients[i] == this) {
				gGPUClients[i] = NULL;
			}
		}
		/*
		 * Closed before anything is given back, not after: the waits here and in freeBuffer() let go of the lock, and a call
		 * on its way that took it then put its buffer into a place already passed, which nobody gave back -- wired pages,
		 * GPU addresses and a surface held for good. Now nothing is put into the table once this is set (newBuffer,
		 * gemNew) and nothing more is kept (keep).
		 */
		fClosed = true;
		if (fScanoutClient) MiniIOSurfaceScanoutUnregister(this);
		if (fShotClient) shotEnd();
		/*
		 * what the client had the GPU do last may still be going on, in these buffers (its own last submission: every fence
		 * of its buffers is one of its own. Not all the GPU had been given -- another program's second of work queued behind
		 * it was waited for here, and then said to be a GPU that had stopped answering, reset or given up for the run)
		 */
		if (hakios_gpu_ready() && fLastFence != 0) {
			gpuWait(fLastFence, 1000);
		}
		giveBack();
		if (fLeftCount != 0) {
			IOLog("HakiosGPU: the GPU is not done with %u buffers of a program that is gone: they stay its own\n", fLeftCount);
		}
		IOLockUnlock(gGPULock);
	}
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

void
HakiosGPUUserClient::free(void)
{
	if (fBuffers != NULL) {
		/*
		 * (what is still here: a buffer given back by a call that was waiting for the GPU while the client closed -- early,
		 * to be freed once the GPU is done -- or everything, for a client that never was closed. Given back as at close;
		 * the table is empty after clientClose() otherwise, as nothing is put into it once it has closed.)
		 */
		if (gGPULock != NULL) {
			IOLockLock(gGPULock);
			fClosed = true;
			if (fScanoutClient) MiniIOSurfaceScanoutUnregister(this);
			giveBack();
			IOLockUnlock(gGPULock);
		}
		IODelete(fBuffers, struct gpu_buffer, GPU_BUFFERS);
		fBuffers = NULL;
	}
	if (fTask != NULL) {
		task_deallocate(fTask);
		fTask = NULL;
	}
	if (fLeft != NULL) {
		IODelete(fLeft, struct gpu_left, fLeftRoom);
		fLeft = NULL;
		fLeftRoom = 0;
	}
	if (fStamps.banks) {
		for (unsigned i = 0; i < GPU_STAMP_BANKS; ++i) {
			if (fStamps.banks[i]) IODelete(fStamps.banks[i], struct gpu_stamp_bank, 1);
		}
		IODelete(fStamps.banks, gpu_stamp_bank_ptr, GPU_STAMP_BANKS);
		fStamps = {};
	}
	IOUserClient::free();
}

struct gpu_buffer *
HakiosGPUUserClient::buffer(uint32_t handle)
{
	if (handle == 0 || handle > GPU_BUFFERS || fBuffers[handle - 1].memory == NULL) {
		/* (a program that names a buffer it has given back draws into somebody else's next: worth knowing) */
		if (handle != 0 && fStrangers++ < 16) {
			IOLog("HakiosGPU: buffer %u is asked for and is not there\n", handle);
		}
		return NULL;
	}
	return &fBuffers[handle - 1];
}

/*
 * A handle and addresses of the GPU's for `size` bytes of a memory descriptor, from byte `from`
 * of it on (wired memory; both in whole pages). With the lock held; NULL: there is no room.
 */
struct gpu_buffer *
HakiosGPUUserClient::newBuffer(IOMemoryDescriptor * memory, uint64_t from, uint64_t size, uint32_t flags, uint32_t * handle,
    uint64_t shift, uint64_t length, bool owned, bool * pinned)
{
	struct gpu_buffer * b = NULL;
	bool mapped = true;

	/*
	 * (the client has closed: clientClose() is giving its buffers back, or has, and one put in now -- the memory of a call
	 * that was on its way, prepared before the lock was taken -- would be nobody's to give back: wired pages, GPU addresses
	 * and a surface held for good. The caller undoes what it made, as for no room.)
	 */
	if (fClosed) {
		return NULL;
	}
	for (uint32_t n = 0; n < GPU_BUFFERS; n++) {
		uint32_t i = (fNextBuffer + n) % GPU_BUFFERS;

		if (fBuffers[i].memory == NULL) {
			b = &fBuffers[i];
			*handle = i + 1;
			fNextBuffer = i + 1;
			break;
		}
	}
	if (b == NULL || (b->address = hakios_gpu_address(size)) == 0) {
		if (gpuRefusalSaid()) {
			IOLog("HakiosGPU: no %s left for a buffer of %llu bytes\n", b ? "addresses" : "handles", size);
		}
		return NULL;
	}
	for (uint64_t offset = 0; offset < size && mapped; offset += 4096) {
		IOByteCount got = 0;
		addr64_t phys;

		/*
		 * `shift`: memory that does not start on a page of the GPU's (a program's own, which a
		 * surface was made around): GPU page n holds the physical page that byte n * 4096 - shift
		 * of the memory is in, so the memory's first byte is at the buffer's `shift`. No byte past
		 * `length` is asked for: the last page is the one the last byte is in.
		 */
		if (shift != 0 || length != 0) {
			uint64_t at = offset > shift ? offset - shift : 0;

			if (length != 0 && at >= length) {
				at = length - 1;
			}
			phys = memory->getPhysicalSegment(from + at, &got, kIOMemoryMapperNone) & ~(addr64_t) 4095;
		} else {
			phys = memory->getPhysicalSegment(from + offset, &got, kIOMemoryMapperNone);
		}

		mapped = phys != 0 && (owned ? hakios_gpu_map_owned(b->address + offset, phys, flags & MSM_BO_GPU_READONLY) :
		    hakios_gpu_map(b->address + offset, phys, flags & MSM_BO_GPU_READONLY));
		if (!mapped && gpuRefusalSaid()) {
			char reason[80];

			hakios_gpu_map_reason(reason, sizeof(reason), phys == 0);
			IOLog("HakiosGPU: a buffer of %llu bytes cannot be entered into the GPU's address space: "
			    "%s offset=%llu clientMB=%llu\n", size, reason, offset, fBufferBytes >> 20);
		}
	}
	hakios_gpu_mapped();
	if (!mapped) {
		if (hakios_gpu_unmap(b->address, size) || !hakios_gpu_llc_quarantined()) {
			hakios_gpu_address_free(b->address, size);
		} else {
			/* Do not let a failed experiment release the VA or unwire
			 * the pages while their old translation might survive. */
			memory->retain();
			if (pinned != NULL) *pinned = true;
		}
		return NULL;
	}
	b->stamp = {};
	b->size = size;
	b->flags = flags;
	b->seed = 0;
	b->pushed = 0;
	b->seen = false;
	b->fence = 0;
	b->flushSize = 0;
	b->flushed = 0;
	b->surface = NULL;
	b->map = NULL;
	b->client = false;
	fBufferCount++;
	fBufferBytes += size;
	return b;
}

/* With the lock held. */
void
HakiosGPUUserClient::dropKept(struct gpu_kept * k)
{
	if (k->memory == NULL) {
		return;
	}
	if (hakios_gpu_ready()) {
		if (hakios_gpu_unmap(k->address, k->size)) {
			hakios_gpu_address_free(k->address, k->size);
		} else {
			k->memory->retain();    /* (the 3D core may still reach them: the pages, and the addresses, stay its own) */
		}
	}
	k->memory->release();
	k->memory = NULL;
	fKeptBytes -= k->size;
}

/* With the lock held, the GPU done with the buffer: kept if it is worth it (those kept longest make way). */
bool
HakiosGPUUserClient::keep(IOMemoryDescriptor * memory, uint8_t * kernel, uint64_t address, uint64_t size, uint32_t flags)
{
	if (fShotClient) return false;
	if (flags & GPU_BUFFER_HOST) {
		return false;                   /* the program's own pages: never another's */
	}
	if (fClosed) {
		return false;                   /* (the kept ones were given back as the client closed: none is kept after) */
	}
	struct gpu_kept * place = NULL;

	if (gGPUKeep == 0 || size < GPU_KEEP_FROM || size > GPU_KEPT_BYTES / 4 || memory == NULL ||
	    (kernel == NULL && OSDynamicCast(IOBufferMemoryDescriptor, memory) == NULL)) {
		return false;
	}
	for (;;) {
		struct gpu_kept * oldest = NULL;

		place = NULL;
		for (uint32_t i = 0; i < GPU_KEPT; i++) {
			if (fKept[i].memory == NULL) {
				place = place != NULL ? place : &fKept[i];
			} else if (oldest == NULL || fKept[i].since < oldest->since) {
				oldest = &fKept[i];
			}
		}
		if (place != NULL && fKeptBytes + size <= GPU_KEPT_BYTES) {
			break;
		}
		dropKept(oldest);
	}
	place->memory = memory;
	place->kernel = kernel != NULL ? kernel : (uint8_t *) OSDynamicCast(IOBufferMemoryDescriptor, memory)->getBytesNoCopy();
	place->address = address;
	place->size = size;
	place->flags = flags;
	place->since = mach_absolute_time();
	fKeptBytes += size;
	return true;
}

IOReturn
HakiosGPUUserClient::gemNew(struct msm_gem_new * request)
{
	uint64_t size = round_page_64(request->size), began = mach_absolute_time();
	struct gpu_buffer * b;
	IOBufferMemoryDescriptor * memory;

	if (size == 0 || size > GPU_BUFFER_MAX) {
		return kIOReturnBadArgument;
	}
	/* one kept of this size and kind, if there is one (the one kept last: likeliest still in the caches' way) */
	IOLockLock(gGPULock);
	if (fClosed) {
		IOLockUnlock(gGPULock);
		return kIOReturnNotOpen;                /* (nothing is put in the table once the client has closed: newBuffer) */
	}
	struct gpu_kept * found = NULL;
	uint64_t old;

	nanoseconds_to_absolutetime(GPU_KEPT_SECONDS * NSEC_PER_SEC, &old);
	for (uint32_t i = 0; !fShotClient && i < GPU_KEPT; i++) {
		struct gpu_kept * k = &fKept[i];

		if (k->memory != NULL && began - k->since > old) {
			dropKept(k);
		}

		if (k->memory != NULL && k->size == size && k->flags == request->flags && (found == NULL || k->since > found->since)) {
			found = k;
		}
	}
	for (uint32_t n = 0; found != NULL && n < GPU_BUFFERS; n++) {
		uint32_t h = (fNextBuffer + n) % GPU_BUFFERS;

		if (fBuffers[h].memory == NULL) {
			b = &fBuffers[h];
			bzero(b, sizeof(*b));
			b->memory = found->memory;
			b->kernel = found->kernel;
			b->address = found->address;
			b->size = found->size;
			b->flags = found->flags;
			fNextBuffer = h + 1;
			fBufferCount++;
			fBufferBytes += size;
			request->handle = h + 1;
			found->memory = NULL;
			fKeptBytes -= size;
			gGPUStat.given_again++;
			IOLockUnlock(gGPULock);
			if (gGPUKeep == 2 && b->kernel != NULL) {
				bzero(b->kernel, (size_t) b->size);
			}
			return kIOReturnSuccess;
		}
	}
	for (uint32_t i = 0; !fShotClient && gGPUSpare != 0 && !(request->flags & MSM_BO_GPU_READONLY) && i < GPU_SPARES; i++) {
		struct gpu_spare * s = &gSpares[i];

		if (s->memory == NULL || s->making || s->size != size) {
			continue;
		}
		for (uint32_t n = 0; n < GPU_BUFFERS; n++) {
			uint32_t h = (fNextBuffer + n) % GPU_BUFFERS;

			if (fBuffers[h].memory == NULL) {
				b = &fBuffers[h];
				bzero(b, sizeof(*b));
				b->memory = s->memory;
				b->kernel = NULL;
				b->address = s->address;
				b->size = size;
				b->flags = request->flags;
				fNextBuffer = h + 1;
				fBufferCount++;
				fBufferBytes += size;
				request->handle = h + 1;
				s->memory = NULL;
				s->size = 0;
				gSpareBytes -= size;
				gSpareGiven++;
				spareAsked(size, false);
				IOLockUnlock(gGPULock);
				return kIOReturnSuccess;
			}
		}
		break;
	}
	IOLockUnlock(gGPULock);
	memory = gpuMakeMemory(size);
	if (memory == NULL) {
		/* Why: the same size from the kernel's shared data range directly, for its error */
		static uint32_t asked;
		if (asked++ < 6) {
			vm_offset_t probe = 0;
			kern_return_t kr = kmem_alloc(kernel_map, &probe, (vm_size_t) size, (kma_flags_t)(KMA_DATA_SHARED | KMA_ZERO), VM_KERN_MEMORY_IOKIT);
			IOLog("HakiosGPU: kmem_alloc of the same %llu bytes: %d; free pages %u, wired %u\n", size, kr, vm_page_free_count,
			    vm_page_wire_count);
			if (kr == KERN_SUCCESS) {
				kmem_free(kernel_map, probe, (vm_size_t) size);
			}
		}
		blameSay("HakiosGPU: no memory for a buffer of %llu bytes (%u buffers, %llu MB with this client)\n", size, fBufferCount,
		    fBufferBytes >> 20);
		return kIOReturnNoMemory;
	}
	IOLockLock(gGPULock);
	b = newBuffer(memory, 0, size, request->flags, &request->handle, 0, 0, true);
	if (b != NULL) {
		b->memory = memory;
		b->kernel = NULL;               /* (no kernel mapping is kept: gpu_cached=1 and gpu_keep=2 have nothing to clear) */
		gGPUStat.made++;
		gGPUStat.making += mach_absolute_time() - began;
		if (!fShotClient) spareAsked(size, true);
	}
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		memory->release();
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

IOReturn
HakiosGPUUserClient::hostBuffer(struct hakios_host * request)
{
	struct gpu_host_span span;
	struct gpu_buffer * b;
	IOMemoryDescriptor * memory;
	IOReturn ret;

	if (!gpu_host_range(request->address, request->bytes, request->flags, PAGE_SIZE, &span)) {
		return kIOReturnBadArgument;
	}
	/* A producer may only have read access to these pages. Match the
	 * direction, cache alias and GPU PTE, including the last partial page. */
	memory = IOMemoryDescriptor::withAddressRange(span.start, span.length,
	    span.readOnly ? kIODirectionOut : kIODirectionInOut, fTask);
	if (memory == NULL) {
		return kIOReturnNoMemory;
	}
	if ((ret = memory->prepare()) != kIOReturnSuccess) {
		memory->release();
		return ret;
	}
	IOMemoryMap * map = memory->map(kIOMapAnywhere | (span.readOnly ? kIOMapReadOnly : 0));
	if (!map || !map->getVirtualAddress() || map->getLength() < span.length) {
		if (map) map->release();
		memory->complete();
		memory->release();
		return kIOReturnVMError;
	}
	bool pinned = false;
	IOLockLock(gGPULock);
	b = newBuffer(memory, span.from, span.size, GPU_BUFFER_HOST | (request->flags & MSM_BO_GPU_READONLY), &request->handle, 0, 0, false, &pinned);
	if (b != NULL) {
		b->memory = memory;
		b->map = map;
		b->kernel = (uint8_t *) map->getVirtualAddress() + span.from;
		b->flushSize = request->bytes;
		MiniIOSurface::snapshotPath(SNAP_MAP_HOST, request->bytes);
		b->seen = true;                 /* the program writes it whenever it likes: pushed out for every submission */
	}
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		map->release();
		if (!pinned) memory->complete();
		memory->release();
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

/* Record success while the request still holds the surface. A second
 * take on the same connection returns the first handle unchanged. */
static inline void
gpuSurfacePath(MiniIOSurface *s, enum snapshot_action action, bool copy = false)
{
	MiniIOSurface::snapshotPath(snapshot_path_for(action, s->client != NULL, s->scanoutPhys != 0,
	    s->snapshot != NULL, copy), s->info.allocSize);
}

/*
 * The memory of an IOSurface as a buffer: its pixels, from the page after the surface's shared
 * state on (MiniIOSurface.h). The surface is held for as long as the buffer is there. A surface
 * that is a buffer of this client's already is that buffer again, as with Linux's handles: so
 * the client must not be giving that buffer back at the same moment (freedreno asks under the
 * lock it gives buffers back under). Asked only to describe (kHakiosDescribe), no buffer is made.
 */
IOReturn
HakiosGPUUserClient::surfaceBuffer(struct hakios_surface * request)
{
	MiniIOSurface * s = MiniIOSurfaceCopy(request->surface);
	struct gpu_buffer * b = NULL;
	bool pinned = false;
	IOMemoryDescriptor * memory;
	uint64_t size, began = mach_absolute_time();

	if (s == NULL) {
		return kIOReturnNotFound;
	}
	if (s->client != NULL) {
		IOReturn result = clientSurfaceBuffer(s, request, began);
		if (result != kIOReturnSuccess) MiniIOSurface::snapshotPath(SNAP_FAIL_MAP, 0);
		return result;
	}
	const bool compressed = s->ubwcOwner != 0;
	if (compressed && (!fb_scan_import_ok(request->handle, s->memory->getLength(), PAGE_SIZE) ||
	    !fb_scan_v1_compatible(s->info.pixelFormat, s->info.width, s->info.height, s->info.bytesPerRow,
	    s->info.offset, s->info.allocSize, PAGE_SIZE))) {
		IOLog("fb-ubwc: STOP sid=%u GPU layout or client version refused\n", s->sid);
		MiniIOSurfaceDrop(s);
		return kIOReturnUnsupported;
	}
	const bool readOnly = compressed && (fShotClient || fPid != s->ubwcOwner);
	size = compressed ? FB_SCAN_GPU : round_page_64(s->info.allocSize);
	memory = IOSubMemoryDescriptor::withSubRange(s->memory, PAGE_SIZE, size, kIODirectionInOut);
	if (memory == NULL || size == 0 || size > GPU_BUFFER_MAX) {
		MiniIOSurface::snapshotPath(SNAP_FAIL_MAP, 0);
		OSSafeReleaseNULL(memory);
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}
	/*
	 * (the GPU's buffer runs past the surface: freedreno lays an image out with its height aligned to four
	 * rows, and SpringBoard's 2622x1206 surfaces -- 1208 rows of 10496 bytes -- were refused for wanting
	 * 14 KB more than they have; the pages past the end repeat the last one, as for a program's memory)
	 */
	uint64_t mapped = compressed ? size : round_page_64(size + 4 * (uint64_t)s->info.bytesPerRow) + PAGE_SIZE;

	request->size = mapped;
	request->offset = s->info.offset;
	request->rowBytes = s->info.bytesPerRow;
	request->width = s->info.width;
	request->height = s->info.height;
	request->pixelFormat = s->info.pixelFormat;
	request->planes = compressed ? FB_SCAN_PLANES_V1 : s->info.planeCount;
	if (request->handle == kHakiosDescribe) {
		request->handle = 0;
		gpuSurfacePath(s, SNAP_DESCRIBE);
		memory->release();
		MiniIOSurfaceDrop(s);
		return kIOReturnSuccess;
	}

	IOLockLock(gGPULock);
	for (uint32_t i = 0; i < GPU_BUFFERS; i++) {
		if (fBuffers[i].memory != NULL && fBuffers[i].surface == s) {
			b = &fBuffers[i];
			request->handle = i + 1;
			break;
		}
	}
	if (b != NULL) {
		gpuSurfacePath(s, SNAP_RETAIN);
		memory->release();
		MiniIOSurfaceDrop(s);
	} else if ((b = newBuffer(s->memory, PAGE_SIZE, mapped, readOnly ? MSM_BO_GPU_READONLY : 0, &request->handle, 0, size, false, &pinned)) != NULL) {
		b->memory = memory;
		/* GPU-only, no CPU mapping or cache push over the encoded pixels. */
		b->kernel = compressed ? NULL : s->kbase + PAGE_SIZE;
		if (compressed) IOLog("fb-ubwc: GPU import sid=%u v=1 bytes=%llu ro=%u\n", s->sid, size, readOnly);
		b->flushSize = size;
		b->surface = s;
		gpuSurfacePath(s, SNAP_MAP);
		gGPUStat.surfaces++;
	} else {
		MiniIOSurface::snapshotPath(SNAP_FAIL_MAP, 0);
	}
	if (pinned) s->retain();  /* keep the surface owner too if rollback could not flush this mapping */
	gGPUStat.taking += mach_absolute_time() - began;
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		memory->release();
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

/*
 * A surface made around memory of a program's own (IOSurfaceAddress): its pages are held in place
 * already (MiniIOSurface's prepare()), so they are entered into the GPU's address space as they
 * are. The memory need not start on a page of the GPU's: the buffer starts on the page its first
 * byte is in, and the pixels at that byte's place in it, which goes back to the program as more of
 * the offset. The rows are the program's and the GPU may not take them; that is for the program's
 * side to see in the description (rowBytes). iconservicesagent and SpringBoard hand the window
 * server every icon this way; refused, the home screen's draws had no textures and it stayed black.
 */
IOReturn
HakiosGPUUserClient::clientSurfaceBuffer(MiniIOSurface * s, struct hakios_surface * request, uint64_t began)
{
	struct gpu_buffer * b = NULL;
	bool pinned = false;
	uint64_t length = s->info.allocSize, shift = s->clientAddress & 4095, size;

	/* (a page more than the memory: freedreno lays an image out with its height aligned to four
	 * rows, and a 41-row icon was refused for wanting 44; the page past the end repeats the last
	 * one of the memory, so whatever reads there reads the program's own bytes) */
	size = round_page_64(shift + length) + PAGE_SIZE;
	if (length == 0 || size > GPU_BUFFER_MAX) {
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}
	request->size = size;
	request->offset = (uint32_t) (s->info.offset + shift);
	if (gGPUClientSnapshot && s->kpixels != NULL) {          /* (as the copy below will be) */
		request->size = round_page_64(length + 4 * (uint64_t) s->info.bytesPerRow) + PAGE_SIZE;
		request->offset = (uint32_t) s->info.offset;
	}
	request->rowBytes = s->info.bytesPerRow;
	request->width = s->info.width;
	request->height = s->info.height;
	request->pixelFormat = s->info.pixelFormat;
	request->planes = s->info.planeCount;
	if (request->handle == kHakiosDescribe) {
		request->handle = 0;
		gpuSurfacePath(s, SNAP_DESCRIBE);
		MiniIOSurfaceDrop(s);
		return kIOReturnSuccess;
	}

	IOLockLock(gGPULock);
	for (uint32_t i = 0; i < GPU_BUFFERS; i++) {
		if (fBuffers[i].memory != NULL && fBuffers[i].surface == s) {
			b = &fBuffers[i];
			request->handle = i + 1;
			break;
		}
	}
	if (b != NULL) {
		gpuSurfacePath(s, SNAP_RETAIN);
		MiniIOSurfaceDrop(s);
	} else if (gGPUClientSnapshot && s->snapshot != NULL) {
		/* the copy made with the surface (MiniIOSurface.h `snapshot`), again if its maker has written it since */
		IOBufferMemoryDescriptor * copy = s->snapshot;

		s->refreshSnapshot(true);
		uint64_t mapped = copy->getLength();

		request->size = mapped;
		request->offset = (uint32_t) s->info.offset;
		if ((b = newBuffer(copy, 0, mapped, 0, &request->handle, 0, 0, false, &pinned)) != NULL) {
			copy->retain();
			b->memory = copy;
			b->kernel = (uint8_t *) copy->getBytesNoCopy();
			b->surface = s;
			b->seed = s->snapshotSeed;
			gpuSurfacePath(s, SNAP_MAP, true);
			gGPUStat.surfaces++;
		}
	} else if (gGPUClientSnapshot && s->kpixels != NULL) {
		/*
		 * (boot-arg gpu_client_snapshot, default 1) The pixels as they are now, copied into memory of the GPU's
		 * own, rather than the program's pages themselves: iconservicesagent hands the window server an icon
		 * made around its own memory and then draws the next picture -- a label -- into that same memory, and the
		 * icons on the home screen had the labels of other icons in their lower part. The
		 * window server takes such a surface when it has been drawn; what it is to show is what was there then.
		 */
		IOBufferMemoryDescriptor * copy = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
		    kIODirectionInOut | kIOMemoryKernelUserShared | (gGPUCached ? 0 : kIOMapWriteCombineCache),
		    (vm_size_t) round_page_64(length + 4 * (uint64_t) s->info.bytesPerRow) + PAGE_SIZE, PAGE_SIZE);

		if (copy != NULL) {
			uint64_t mapped = copy->getLength();

			memcpy(copy->getBytesNoCopy(), s->kpixels, (size_t) length);
			MiniIOSurface::snapshotFallback(length);
			request->size = mapped;
			request->offset = (uint32_t) s->info.offset;
			if ((b = newBuffer(copy, 0, mapped, 0, &request->handle, 0, 0, false, &pinned)) != NULL) {
				b->memory = copy;
				b->kernel = (uint8_t *) copy->getBytesNoCopy();
				b->surface = s;
				gpuSurfacePath(s, SNAP_MAP, true);
				gGPUStat.surfaces++;
			} else {
				copy->release();
			}
		}
	} else if ((b = newBuffer(s->client, 0, size, s->clientReadOnly ? MSM_BO_GPU_READONLY : 0, &request->handle, shift,
	    length, false, &pinned)) != NULL) {
		/* (pages its maker may only read are the GPU's to read only: it reaches them past the maker's mapping, and they
		 * may be a file's, shared with every other program that maps it) */
		s->client->retain();
		b->memory = s->client;
		b->kernel = s->kpixels;
		b->flushSize = length;
		b->surface = s;
		gpuSurfacePath(s, SNAP_MAP);
		gGPUStat.surfaces++;
	}
	if (pinned) s->retain();  /* keep the surface owner too if rollback could not flush this mapping */
	gGPUStat.taking += mach_absolute_time() - began;
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

/*
 * Pages of the client's own as a buffer, as Linux's userptr: wired for as long as the buffer is there,
 * entered into the GPU's address space, and seen by the kernel through a mapping of its own (for the
 * cache: they are ordinary memory, pushed out of this processor's cache at every submission that
 * names them). Vulkan's VK_EXT_external_memory_host over it (Turnip, components/metal/tools/mesa/darwin-drm): Metal's
 * no-copy buffers, CoreAnimation's backing stores.
 */
IOReturn
HakiosGPUUserClient::userBuffer(struct hakios_user_memory * request)
{
	IOMemoryDescriptor * memory = NULL;
	struct gpu_buffer * b;
	uint64_t began = mach_absolute_time();

	if ((request->address & PAGE_MASK) || (request->size & PAGE_MASK) || request->size == 0 ||
	    request->size > GPU_BUFFER_MAX) {
		static uint32_t said;

		if (said++ < 8) {
			IOLog("HakiosGPU: pages at %#llx (%llu bytes) of the client's: not whole pages of %u bytes\n",
			    request->address, request->size, (unsigned) PAGE_SIZE);
		}
		return kIOReturnBadArgument;
	}
	/* pages the client may only read (a window server's view of another program's backing store): the GPU reads them only */
	IOReturn prepared = kIOReturnNoMemory;
	for (int pass = 0; pass < 2 && prepared != kIOReturnSuccess; pass++) {
		memory = IOMemoryDescriptor::withAddressRange(request->address, request->size,
		    pass == 0 ? kIODirectionInOut : kIODirectionOut, fTask);
		if (memory == NULL) {
			IOLog("HakiosGPU: pages at %#llx (%llu bytes) of the client's: no descriptor\n", request->address, request->size);
			return kIOReturnNoMemory;
		}
		prepared = memory->prepare();
		if (prepared != kIOReturnSuccess) {
			memory->release();
			memory = NULL;
		} else if (pass == 1) {
			request->flags |= MSM_BO_GPU_READONLY;
		}
	}
	if (memory == NULL) {
		static uint32_t said;

		if (said++ < 8) {
			IOLog("HakiosGPU: pages at %#llx (%llu bytes) of the client's cannot be wired: %#x\n",
			    request->address, request->size, prepared);
		}
		return kIOReturnVMError;
	}
	bool pinned = false;
	IOLockLock(gGPULock);
	b = newBuffer(memory, 0, request->size, request->flags, &request->handle, 0, 0, false, &pinned);
	if (b != NULL) {
		b->memory = memory;             /* (its pages unwired as it goes: IOGeneralMemoryDescriptor::free) */
		b->kernel = NULL;
		b->client = true;
		b->seen = true;
		MiniIOSurface::snapshotPath(SNAP_MAP_USER, request->size);
		gGPUStat.surfaces++;
	}
	gGPUStat.taking += mach_absolute_time() - began;
	IOLockUnlock(gGPULock);
	if (b == NULL) {
		static uint32_t said;

		if (said++ < 8) {
			IOLog("HakiosGPU: pages at %#llx (%llu bytes) of the client's: no room for them in the GPU\n",
			    request->address, request->size);
		}
		if (!pinned) memory->complete();
		memory->release();
		return kIOReturnNoMemory;
	}
	return kIOReturnSuccess;
}

/* gGPULock holds both live handles through the walk. While live, GEM
 * (including spare and kept allocations), host and user pages stay
 * prepared. A surface holds either wired pixels, its prepared client
 * pages or a wired snapshot. Use the descriptor installed on the GPU
 * buffer, never the original address supplied by the surface maker. */
static uint64_t
gpuBackingLength(const struct gpu_buffer *b)
{
	if (!b->address || !b->size || !b->memory) return 0;
	uint64_t length = b->memory->getLength();
	if (b->map) {
		/* hostBuffer maps a slice of the enclosing wired descriptor. */
		uint64_t base = b->map->getVirtualAddress(), start = (uintptr_t)b->kernel;
		if (!base || start < base || b->map->getLength() < length ||
		    b->size > length || start - base > length - b->size) return 0;
	} else if (b->surface && b->flushSize) {
		/* Linear surfaces and direct imports repeat their last physical
		 * page for GPU padding. flushSize is their real pixel extent. */
		if (length != b->flushSize || length > b->size) return 0;
	} else if (length != b->size) {
		return 0;
	}
	return length;
}

static uint64_t
gpuBackingSegment(void *descriptor, uint64_t offset, uint64_t *length)
{
	IOByteCount bytes = 0;
	uint64_t phys = ((IOMemoryDescriptor *)descriptor)->getPhysicalSegment(offset, &bytes, kIOMemoryMapperNone);
	*length = bytes;
	return phys;
}

static struct gpu_stamp_bank *
gpuStampAllocate(void)
{
	return IONewZero(struct gpu_stamp_bank, 1);
}

static void
gpuStampBuffer(struct gpu_stamp_book *book, struct gpu_buffer *b, bool add)
{
	uint64_t budget = 0;
	nanoseconds_to_absolutetime(500 * NSEC_PER_USEC, &budget);
	(void)gpu_stamp_walk(book, &b->stamp, b->memory, gpuBackingLength(b), PAGE_SIZE,
	    gpuBackingSegment, mach_absolute_time, budget, add ? gpuStampAllocate : NULL);
}

static IOReturn
gpuCompareBackings(const struct gpu_buffer *a, const struct gpu_buffer *b, uint64_t *value)
{
	/* One bounded scratch set for the entire driver, serialized by
	 * gGPULock. Do not allocate, fault pages in or wait for GPU work. */
	static struct gpu_page_set pages;
	uint64_t budget = 0;
	nanoseconds_to_absolutetime(500 * NSEC_PER_USEC, &budget);
	switch (gpu_compare_pages(&pages, a->memory, gpuBackingLength(a), b->memory, gpuBackingLength(b),
	    PAGE_SIZE, gpuBackingSegment, mach_absolute_time, budget)) {
	case GPU_PAGES_SEPARATE:
		*value = GPU_DISJOINT;
		return kIOReturnSuccess;
	case GPU_PAGES_SHARED:
		*value = 0;
		return kIOReturnSuccess;
	case GPU_PAGES_TIMEOUT:
		return kIOReturnTimeout;
	default:
		return kIOReturnUnsupported;
	}
}

IOReturn
HakiosGPUUserClient::gemInfo(struct msm_gem_info * request)
{
	struct gpu_buffer * b;
	IOReturn ret = kIOReturnSuccess;

	IOLockLock(gGPULock);
	b = buffer(request->handle);
	if (b == NULL) {
		ret = kIOReturnBadArgument;
	} else if (request->info == GPU_INFO_DISJOINT || request->info == GPU_INFO_SCANOUT) {
		if (fClosed || !hakios_gpu_ready() || hakios_gpu_llc_quarantined()) {
			ret = kIOReturnUnsupported;
		} else if (request->len || request->pad) {
			ret = kIOReturnBadArgument;
		} else if (request->info == GPU_INFO_SCANOUT) {
			/* Diagnostics only. Never return a physical address. */
			if (request->value) ret = kIOReturnBadArgument;
			else request->value = b->surface && b->surface->scanoutPhys;
		} else {
			struct gpu_buffer *peer = buffer(gpu_pair_handle(request->value, GPU_BUFFERS));
			ret = peer ? gpuCompareBackings(b, peer, &request->value) : kIOReturnBadArgument;
		}
	} else if (request->info == MSM_INFO_GET_OFFSET) {
		request->value = (uint64_t) request->handle << 32;      /* nobody maps by it here */
	} else if (request->info == MSM_INFO_GET_IOVA) {
		/*
		 * The address the buffer was given when it was made, and the buffer's until it is
		 * given back. Nothing here ever moves a live buffer, so a caller may ask once and
		 * keep the answer -- which is what freedreno does (fd_bo_init_common).
		 */
		request->value = b->address;
		if (!request->len && request->pad == GPU_STAMP_REQUEST && !fClosed &&
		    hakios_gpu_ready() && !hakios_gpu_llc_quarantined()) {
			if (!b->stamp.serial) {
				const uint64_t start = mach_absolute_time();
				if (!fStamps.banks) fStamps.banks = IONewZero(gpu_stamp_bank_ptr, GPU_STAMP_BANKS);
				if (fStamps.banks) gpuStampBuffer(&fStamps, b, true);
				fStampTicks += mach_absolute_time() - start;
				++fStampImports;
				if (!b->stamp.serial) ++fStampMisses;
			}
			if (b->stamp.serial) {
				request->len = GPU_STAMP_VERSION | b->stamp.serial;
				request->pad = GPU_STAMP_VALID | b->stamp.prior;
			}
		}
	} else if (request->info == MSM_INFO_SET_IOVA) {
		/*
		 * Where a buffer goes is not the program's to choose here: every client is in the
		 * one SMMU context 0, so an address one program picked would be a place in every
		 * other program's space as well. Linux draws the line in the same place for the
		 * two parameters that describe a space -- VA_START and VA_SIZE are refused unless
		 * the client has page tables of its own (adreno_gpu.c, adreno_get_param) -- and
		 * placing a buffer is the stronger request of the two. Said once, by name, rather
		 * than returned as a bare code nobody can look up.
		 */
		if (!gGPUSaidSetIova) {
			gGPUSaidSetIova = true;
			IOLog("HakiosGPU: a program asked to place buffer %u at %#llx itself: refused. There is one "
			    "page table here for every client, so addresses are the kernel's to give and "
			    "MSM_INFO_GET_IOVA is how to learn them\n", request->handle, request->value);
		}
		ret = kIOReturnUnsupported;
	} else if (request->info == MSM_INFO_GET_FLAGS) {
		request->value = b->flags;
	} else if (request->info != MSM_INFO_SET_NAME) {            /* a name for somebody's debugger: not kept */
		ret = kIOReturnUnsupported;
	}
	IOLockUnlock(gGPULock);
	return ret;
}

static uint64_t
gpuCostUs(void)
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / NSEC_PER_USEC;
}

IOReturn
HakiosGPUUserClient::submit(struct msm_gem_submit * request)
{
	struct msm_gem_submit_bo * bos = NULL;
	struct msm_gem_submit_cmd * cmds = NULL;
	uint64_t addresses[GPU_SUBMIT_CMDS];
	uint32_t words[GPU_SUBMIT_CMDS], count = 0;
	uint64_t began, nanos, again, held = 0;
	bool shotRead = false;
	uint32_t shotHandle = 0;
	struct gpu_cost cost;
	const bool sample = gGPUCostAt && gpu_log && !fYields && proc_selfpid() == fPid &&
	    gpu_cost_begin_pair(&cost, gGPUCostAt, gGPUCostNext, gpuCostUs());
	const bool ranges = sample && gGPURotation == 1;
	struct gpu_cost_ranges pushed;
	if (ranges) bzero(&pushed, sizeof(pushed));
	uint64_t flushed = 0;
	const bool traceSwap = MiniIOSurfaceTracing();
	uint64_t watchMax = 0;
	bool watchSurface = false;
	uint32_t heldSid = 0;
	uint64_t client = 0;
	int callerPid = fPid;
	char callerName[32] = {};
	if (hakios_gpu_restart_enabled()) {
		proc_t p = proc_self();
		if (!p) return kIOReturnNotReady;
		client = proc_uniqueid(p);
		callerPid = proc_pid(p);
		proc_rele(p);
		if (!client) return kIOReturnNotReady;
		strlcpy(callerName, callerPid == fPid ? fName : "transferred", sizeof(callerName));
	}
	IOReturn ret = kIOReturnBadArgument;

	if (request->nr_cmds == 0 || request->nr_cmds > GPU_SUBMIT_CMDS || request->nr_bos == 0 || request->nr_bos > GPU_SUBMIT_BOS) {
		if (gpuRefusalSaid()) {
			IOLog("HakiosGPU: a submission of %u command buffers in %u buffers: not taken\n", request->nr_cmds, request->nr_bos);
		}
		return kIOReturnBadArgument;
	}
	bos = IONew(struct msm_gem_submit_bo, request->nr_bos);
	cmds = IONew(struct msm_gem_submit_cmd, request->nr_cmds);
	if (bos == NULL || cmds == NULL) {
		ret = kIOReturnNoMemory;
		goto out;
	}
	if (copyin((user_addr_t) request->bos, bos, request->nr_bos * sizeof(*bos)) != 0 ||
	    copyin((user_addr_t) request->cmds, cmds, request->nr_cmds * sizeof(*cmds)) != 0) {
		ret = kIOReturnVMError;
		goto out;
	}
	if (sample) gpu_cost_mark(&cost, GPU_COST_COPY, gpuCostUs());
	IOLockLock(gGPULock);
	if (sample) gpu_cost_mark(&cost, GPU_COST_LOCK, gpuCostUs());
	/*
	 * A surface this submission draws into that the display's driver is copying to the panel right now, or that is on the
	 * panel itself: waited for, the lock let go meanwhile (MiniIOSurface shownReading). Past gpu_shown_wait() the submission
	 * goes on all the same (GPUHost.h).
	 */
	uint64_t shownFrom;                     /* no initializer: the jumps to out above pass this line */

	shownFrom = mach_absolute_time();
	for (uint32_t waited = 0;; waited++) {
		bool reading = false, compressed = false;
		uint64_t shownFor;
		if (gShotPin) gpuShotCollect();

		for (uint32_t i = 0; i < request->nr_bos && !reading; i++) {
			struct gpu_buffer * b = buffer(bos[i].handle);
			uint32_t flags = bos[i].flags;

			reading = b != NULL && b->surface != NULL && b->surface->shownReading != 0 &&
			    ((flags & MSM_SUBMIT_BO_WRITE) != 0 || (flags & (MSM_SUBMIT_BO_READ | MSM_SUBMIT_BO_WRITE)) == 0);
			if (reading) compressed = b->surface->ubwcOwner != 0;
			if ((traceSwap || ranges) && reading && !heldSid) heldSid = b->surface->sid;
		}
		if (!reading) {
			if (waited != 0 && mach_absolute_time() - shownFrom > gGPUStat.shownMost) gGPUStat.shownMost = mach_absolute_time() - shownFrom;
			break;
		}
		absolutetime_to_nanoseconds(mach_absolute_time() - shownFrom, &shownFor);
		if (shownFor >= gpu_shown_wait(compressed, hakios_display_swaps_waiting()) * (uint64_t)NSEC_PER_MSEC) {
			gGPUStat.shownOver++;
			break;
		}
		if ((traceSwap || sample) && waited == 0) held = mach_absolute_time();
		if (waited == 1) {
			gGPUStat.shownWaits++;
		}
		IOLockUnlock(gGPULock);
		if (shownFor >= 3 * NSEC_PER_MSEC) {
			IOSleep(1);             /* (a page's own turn is over in less: this is another program's work) */
		} else if (waited != 0) {
			delay_for_interval(100, NSEC_PER_USEC);
		}
		hakios_display_poll_settle();
		IOLockLock(gGPULock);
	}
	if (held) held = mach_absolute_time() - held;
	if (sample) gpu_cost_mark(&cost, GPU_COST_SCAN, gpuCostUs());
	if (gGPUFairMs != 0 && fYields && fLastFence != 0 && !hakios_gpu_done(fLastFence)) {
		uint64_t waited = mach_absolute_time();

		(void)gpuWait(fLastFence, gGPUFairMs);
		gGPUFairWaits++;
		gGPUFairWaited += mach_absolute_time() - waited;
	}
	if (sample) {
		gpu_cost_mark(&cost, GPU_COST_FAIR, gpuCostUs());
		flushed = gGPUStat.flushed;
	}
	/*
	 * The GPU reads memory and writes memory. What this processor's cache holds of an IOSurface
	 * (somebody has written it, or has read it, as the display's driver does, and the GPU is to
	 * draw into it again) goes out of the cache now: when the surface is said to have changed
	 * (its seed: who writes one is to lock it, and so does a program that has had the GPU draw
	 * into one: userland/src/eagl.c), and in any case once in a few milliseconds, which is once
	 * a frame and not once a submission: not everybody who draws into a surface says so (an
	 * application drawing a picture that is on the screen meanwhile). A surface this program
	 * has mapped, every time. The buffers made here need none of that, unless they are
	 * ordinary memory (gpu_cached=1).
	 */
	began = mach_absolute_time();
	nanoseconds_to_absolutetime(GPU_PUSH_AGAIN_MS * NSEC_PER_MSEC, &again);
	if (++fFlushes == 0) {
		fFlushes = 1;
	}
	for (uint32_t i = 0; i < request->nr_bos; i++) {
		struct gpu_buffer * b = buffer(bos[i].handle);

		if (fShotClient && gShotOutput && b && b->memory == gShotOutput) {
			IOLockUnlock(gGPULock);
			goto out;
		}
		if (fShotClient && b) {
			const uint32_t access = bos[i].flags & (MSM_SUBMIT_BO_READ | MSM_SUBMIT_BO_WRITE);
			if (b->surface && b->surface == fShotSource && access == MSM_SUBMIT_BO_READ) shotRead = true;
			if (!b->surface && !b->client && b->size == SCAN_SHOT_ALLOC && b->flags == SCAN_SHOT_WC &&
			    (access & MSM_SUBMIT_BO_WRITE)) shotHandle = bos[i].handle;
		}
		/* gpuWait can drop the lock. Recheck after the fair wait and even
		 * after the ordinary reader bound. Never draw into either
		 * half of a live pair, including an unconfirmed rollback. */
		if (b && b->surface && gpu_shown_refused(__atomic_load_n(&b->surface->pairAccess.readers, __ATOMIC_ACQUIRE), bos[i].flags,
		    (b->flags & MSM_BO_GPU_READONLY) != 0, b->surface->ubwcOwner != 0)) {
			const bool compressed = b->surface->ubwcOwner != 0;
			IOLockUnlock(gGPULock);
			if (compressed) IOLog("fb-ubwc: STOP write to active or read-only slot refused\n");
			else IOLog("fb-hwc: STOP write to active pair refused\n");
			ret = kIOReturnBusy;
			goto out;
		}
		/* Check even a second use of the same handle before skipping its cache flush. */
		if (b && !gpu_host_permits(b->flags, bos[i].flags)) {
			IOLockUnlock(gGPULock);
			goto out;
		}
		/*
		 * (a buffer named again in the same submission is not pushed out again: one 256 MB buffer of the program's own named
		 * 8192 times would be 2 TB pushed out of the cache, with the lock every program's GPU work waits for held all along)
		 */
		if (b == NULL || (bos[i].flags & GPU_SUBMIT_BO_TRACK) || b->flushed == fFlushes) {
			continue;
		}
		b->flushed = fFlushes;
		/* Observe the first scanout read/write even if the push is elided. */
		if (ranges && b->surface && b->surface->scanoutPhys) {
			const uint32_t access = bos[i].flags & (MSM_SUBMIT_BO_READ | MSM_SUBMIT_BO_WRITE);
			gpu_cost_page(&pushed, b->surface->sid, access != MSM_SUBMIT_BO_READ);
		}
		bool unchanged = false;
		if (b->surface != NULL) {
			MiniIOSurface * s = b->surface;
			uint32_t seed = s->shared()->seed;
			unchanged = seed == b->seed;

			/* a snapshot of its maker's memory (MiniIOSurface.h): taken again only when the maker has written the
			 * surface under a lock since, and then out of the cache; never merely because time has passed, which
			 * would copy whatever the maker has drawn into that memory since */
			if (s->snapshot != NULL && b->memory == s->snapshot) {
				if (!s->refreshSnapshot(false)) {
					continue;
				}
				b->seed = s->snapshotSeed;
				b->pushed = began;
			} else if (unchanged && !b->seen && began - b->pushed < again) {
				continue;
			} else {
				b->seed = seed;
				b->pushed = began;
			}
		} else if (b->client) {
			/* the client's own pages are ordinary memory: out of the cache every time, by their physical addresses */
			for (uint64_t offset = 0; offset < b->size;) {
				IOByteCount length = 0;
				addr64_t phys = b->memory->getPhysicalSegment(offset, &length, kIOMemoryMapperNone);

				if (phys == 0 || length == 0) {
					break;
				}
				length = MIN(length, b->size - offset);
				flush_dcache64(phys, (unsigned) length, TRUE);
				offset += length;
			}
			gGPUStat.flushed += b->size;
			if (ranges) pushed.client += b->size;
			continue;
		} else if (!(b->flags & GPU_BUFFER_HOST) && (!b->seen || !gGPUCached)) {
			continue;               /* (a kHakiosHost buffer is the program's cached memory: pushed out every time) */
		}
		if (b->kernel == NULL) {
			continue;               /* (a buffer of no kernel mapping: write-combined for the program, nothing cached) */
		}
		const uint64_t bytes = b->flushSize ? b->flushSize : b->size;
		hakios_gpu_to_memory(b->kernel, bytes);
		gGPUStat.flushed += bytes;
		if (ranges) {
			MiniIOSurface *s = b->surface;
			if (s) {
				gpu_cost_surface(&pushed, bytes, s->scanoutWComb,
				    s->snapshot != NULL && b->memory == s->snapshot, b->seen, unchanged);
			} else {
				pushed.other += bytes;
			}
		}
	}
	hakios_gpu_to_memory(NULL, 0);                 /* (and what was written last is in memory: a barrier) */
	gGPUStat.flushing += mach_absolute_time() - began;
	if (sample) {
		gpu_cost_mark(&cost, GPU_COST_FLUSH, gpuCostUs());
		flushed = gGPUStat.flushed - flushed;
	}
	gGPUStat.buffers += request->nr_bos;
	for (uint32_t i = 0; i < request->nr_cmds; i++) {
		struct gpu_buffer * b = cmds[i].submit_idx < request->nr_bos ? buffer(bos[cmds[i].submit_idx].handle) : NULL;

		if (cmds[i].type != MSM_SUBMIT_CMD_BUF) {
			continue;                               /* the other kinds are for a GPU shared between address spaces */
		}
		/*
		 * (and no more words than an indirect buffer's size field holds, 20 bits: the ring takes the count as it is, and
		 * the GPU would run it modulo 2^20 -- draws dropped, or a packet cut in two and the rest read as commands)
		 */
		if (b == NULL || cmds[i].nr_relocs != 0 || (cmds[i].size & 3) || (cmds[i].submit_offset & 3) ||
		    (uint64_t) cmds[i].submit_offset + cmds[i].size > b->size || cmds[i].size / 4 > GPU_IB_WORDS_MOST) {
			if (gpuRefusalSaid()) {
				IOLog("HakiosGPU: command buffer %u of a submission: buffer %u, offset %u, %u bytes, %u relocations: not taken\n",
				    i, cmds[i].submit_idx, cmds[i].submit_offset, cmds[i].size, cmds[i].nr_relocs);
			}
			IOLockUnlock(gGPULock);
			goto out;
		}
		addresses[count] = b->address + cmds[i].submit_offset;
		words[count++] = cmds[i].size / 4;
	}
	if (count == 0) {
		/* (every one of another kind: nothing for this GPU to run, and nothing to say it ran) */
		if (gpuRefusalSaid()) {
			IOLog("HakiosGPU: a submission of %u command buffers, none of them for this GPU: not taken\n", request->nr_cmds);
		}
		IOLockUnlock(gGPULock);
		goto out;
	}
	if (sample) gpu_cost_mark(&cost, GPU_COST_CHECK, gpuCostUs());
	/* The held object can have rotated off screen during packet creation.
	 * Under the same lock as every writer, reject any such reuse before
	 * placing the decode on the ring. The caller cannot name a different
	 * read generation or substitute a client or surface as staging. */
	if (fShotClient && (!fShotSource || !fShotTicket || fShotFence || gShotPin || fShotEpoch != gShotEpoch ||
	    !shotHandle || !shotRead || !MiniDisplayShotsEnabled() ||
	    __atomic_load_n(&loader_scan_shot()->request, __ATOMIC_ACQUIRE) != fShotTicket ||
	    __atomic_load_n(&fShotSource->drawn, __ATOMIC_ACQUIRE) != fShotWriter ||
	    !gpuProduced(fShotWriter))) {
		IOLockUnlock(gGPULock);
		goto out;
	}
	/* The fairness and scanout waits above can both drop the lock.
	 * Check identity here and again on the ring-full retry. Never
	 * evict a live owner even if the CP prefetches past a hang. */
	if (client) {
		const auto &slot = gGPUOwners[gpu_next_fence(hakios_gpu_last()) % GPU_OWNERS];
		if (gGPUReported || gpu_history_blocked(&gHistory, client) ||
		    (slot.fence && !hakios_gpu_done(slot.fence))) {
			ret = gGPUReported ? kIOReturnNotReady :
			    gpu_history_blocked(&gHistory, client) ? kIOReturnNotPermitted : kIOReturnBusy;
			IOLockUnlock(gGPULock);
			goto out;
		}
	}
	request->fence = hakios_gpu_submit(addresses, words, count, !fYields && proc_selfpid() == fPid);
	/*
	 * The ring is full and the core is not reading it: it has stopped. With gpu_recover=1 it is
	 * reset and given this submission again -- after a reset the ring is empty, so there is
	 * room for it. (A wait of a second or more notices a stopped core first, as a rule; this is
	 * for a program that submits without waiting.)
	 */
	if (request->fence == 0 && !gGPUReported) {
		gpuStopped("the ring is full");
		if (!gGPUReported && !fShotClient && (!client || !gpu_history_blocked(&gHistory, client))) {
			request->fence = hakios_gpu_submit(addresses, words, count, !fYields && proc_selfpid() == fPid);
		}
	}
	if (request->fence == 0 && (!client || !gpu_history_blocked(&gHistory, client))) {
		hakios_gpu_submission_dropped();
	}
	if (sample) gpu_cost_mark(&cost, GPU_COST_RING, gpuCostUs());
	if (traceSwap && request->fence != 0) {
		struct mini_submit_stamp * stamp = &gStamps[request->fence % GPU_OWNERS];
		stamp->at = mach_absolute_time();
		stamp->held = held;
		stamp->pid = proc_selfpid();
		stamp->fence = request->fence;
	}
	if (fShotClient && request->fence) {
		/* Transfer the held reference. It outlives even a client killed
		 * before the completion message. No future writer can pass it. */
		gShotPin = fShotSource;
		fShotSource = NULL;
		gShotFence = fShotFence = request->fence;
		fShotHandle = shotHandle;
		__atomic_add_fetch(&gShotPin->pairAccess.readers, 1u, __ATOMIC_SEQ_CST);
		OSIncrementAtomic((volatile SInt32 *)&gShotPin->shownReading);
	}
	gpuOwnerNote(request->fence, callerPid, client, callerName);
	/* (after the submission given again, too: clientClose() and gpu_fair_ms wait for this one) */
	fLastFence = request->fence != 0 ? request->fence : fLastFence;
	if (gpu_log && request->fence != 0) {
		/* "tl: Q FENCE at US: N buffers, B of 4 MB or more, W words of commands": what was given (tl: q: what it took) */
		uint32_t big = 0, all_words = 0;
		uint64_t ns;

		for (uint32_t i = 0; i < request->nr_bos; i++) {
			struct gpu_buffer * b = buffer(bos[i].handle);

			big += b != NULL && b->size >= (4u << 20);
		}
		for (uint32_t i = 0; i < count; i++) {
			all_words += words[i];
		}
		absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
		if (gGPUTraceOwner) {
			/* Keep the original prefix and timestamp. A transferred connection
			 * still belongs to its opener, so report the calling pid too. */
			hakios_tl("tl: Q %u at %llu: %u buffers, %u big, %u words client=%s[%d] pid=%d\n",
			    request->fence, ns / 1000, request->nr_bos, big, all_words, fLogName, fPid, proc_selfpid());
		} else {
			hakios_tl("tl: Q %u at %llu: %u buffers, %u big, %u words\n", request->fence, ns / 1000, request->nr_bos, big, all_words);
		}
	}
	if (request->flags & MSM_SUBMIT_FENCE_FD_OUT) {
		request->fence_fd = -1;
	}
	/*
	 * The surfaces named are being drawn into, or read, until this submission is done: the
	 * display's driver waits for that before it puts one on the panel (MiniIOSurfaceDrawn()).
	 * A surface's "drawn" mark is the last submission that WRITES it, where the client says
	 * which (hakios-metal does: an attachment or a copy's destination is written, a texture read).
	 * Marked by a read too, a surface that a later submission only read looked drawn again when
	 * it was swapped before its own frame's submission had come (show() waits for a newer mark
	 * only when there is none), and the panel showed a picture some frames old: a dismissed alert
	 * back for one frame. freedreno names every buffer for reading and writing alike, and a buffer
	 * with neither flag is taken as written, as before.
	 */
	for (uint32_t i = 0; request->fence != 0 && i < request->nr_bos; i++) {
		struct gpu_buffer * b = buffer(bos[i].handle);
		uint32_t flags = bos[i].flags;

		if (b != NULL) {
			if (gpu_smmu_watching) {
				if (b->size > watchMax) watchMax = b->size;
				watchSurface |= b->surface != NULL;
			}
			b->fence = request->fence;
			if (b->surface != NULL && ((flags & (MSM_SUBMIT_BO_WRITE | GPU_SUBMIT_BO_TRACK)) != 0 ||
			    (flags & (MSM_SUBMIT_BO_READ | MSM_SUBMIT_BO_WRITE)) == 0)) {
				MiniIOSurface * s = b->surface;
				__atomic_store_n(&s->drawn, request->fence, __ATOMIC_RELEASE);
				if (traceSwap && __atomic_load_n(&s->fbProbeAt, __ATOMIC_ACQUIRE)) {
					const uint64_t at = __atomic_exchange_n(&s->fbProbeAt, 0, __ATOMIC_ACQ_REL);
					const struct mini_submit_stamp &stamp = gStamps[request->fence % GPU_OWNERS];
					if (at && stamp.at >= at) {
						/* Next write to this object, possibly a later frame. */
						uint64_t start, ns, hold;
						absolutetime_to_nanoseconds(at, &start);
						absolutetime_to_nanoseconds(stamp.at - at, &ns);
						absolutetime_to_nanoseconds(held, &hold);
						hakios_tl("fb-stale: next sid=%u start_us=%llu fence=%u pid=%d dt_us=%llu wait_sid=%u hold_us=%llu reading=%u flags=%#x\n",
						    s->sid, start / 1000, request->fence, stamp.pid, ns / 1000, heldSid, hold / 1000, s->shownReading, flags);
					}
				}
			}
		}
	}
	if (gpu_smmu_watching && request->fence) {
		int caller = proc_selfpid();
		hakios_gpu_smmu_submit(request->fence, caller, caller == fPid ? fName : "transferred",
		    (uint32_t)(watchMax >> 10), watchSurface);
	}
	reap();
	/* Include the cost paid earlier. This is the interval on this
	 * connection ending at this submit, not attribution to its encoder. */
	if (fStampImports || fStampDrops) {
		uint64_t elapsed = 0;
		absolutetime_to_nanoseconds(fStampTicks, &elapsed);
		if (elapsed >= 50000 || fSubmits < 4 || !(fSubmits & 127)) {
			IOLog("metal-merge: map_fence=%u imports=%u close=%u missed=%u stamp_ns=%llu\n",
			    request->fence, fStampImports, fStampDrops, fStampMisses, elapsed);
		}
		fStampTicks = fStampImports = fStampDrops = fStampMisses = 0;
	}
	if (fSubmits++ < 4 && !gpu_smmu_watching) {
		/* (addresses and words are only set up to `count`: with no command buffer among the commands, the first would be stack garbage) */
		IOLog("HakiosGPU: submission %u: %u command buffers, the first at %#llx, %u words\n", request->fence, count,
		    count != 0 ? addresses[0] : 0ull, count != 0 ? words[0] : 0u);
	}
	/* every five seconds in which something was submitted: how much, and what it cost here */
	gGPUStat.submissions++;
	gGPUStat.commands += count;
	if (gGPUStat.since == 0) {
		gGPUStat.since = began;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - gGPUStat.since, &nanos);
	if (nanos >= 5 * NSEC_PER_SEC) {
		uint64_t flushing, waiting, taking, worked;
		uint32_t timed, by[7];

		absolutetime_to_nanoseconds(gGPUStat.flushing, &flushing);
		absolutetime_to_nanoseconds(gGPUStat.waiting, &waiting);
		absolutetime_to_nanoseconds(gGPUStat.taking, &taking);
		hakios_gpu_worked(&worked, &timed, by);
		uint64_t making;

		absolutetime_to_nanoseconds(gGPUStat.making, &making);
		IOLog("HakiosGPU: buffers: %u made in %llu us each, %u kept ones given again (%llu MB kept)\n", gGPUStat.made,
		    gGPUStat.made ? making / NSEC_PER_USEC / gGPUStat.made : 0, gGPUStat.given_again, fKeptBytes >> 20);
		IOLog("HakiosGPU: %u submissions in %llu ms: %u command buffers and %u buffers named, %llu KB out of the cache "
		    "in %llu us a submission; the GPU worked %llu us on each of %u (%u under 0.1 ms, %u under 0.25, %u under 0.5, "
		    "%u under 1, %u under 2, %u under 4, %u longer; %llu ms in all); %u waits of %llu us, %u over before they "
		    "began; %u IOSurfaces taken as buffers in %llu us each; %u buffers, %llu MB; %u submissions waited for the display's "
		    "copy of a surface they draw into\n",
		    gGPUStat.submissions, nanos / NSEC_PER_MSEC, gGPUStat.commands, gGPUStat.buffers,
		    (gGPUStat.flushed >> 10) / gGPUStat.submissions, flushing / NSEC_PER_USEC / gGPUStat.submissions,
		    timed ? worked / timed : 0, timed, by[0], by[1], by[2], by[3], by[4], by[5], by[6], worked / 1000,
		    gGPUStat.waits, gGPUStat.waits ? waiting / NSEC_PER_USEC / gGPUStat.waits : 0, gGPUStat.over,
		    gGPUStat.surfaces, gGPUStat.surfaces ? taking / NSEC_PER_USEC / gGPUStat.surfaces : 0, fBufferCount,
		    fBufferBytes >> 20, gGPUStat.shownWaits);
		if (gGPUStat.shownWaits) {
			uint64_t most;

			absolutetime_to_nanoseconds(gGPUStat.shownMost, &most);
			IOLog("HakiosGPU: on the panel: %u waited, the longest %llu us, %u drew into it after %u ms\n",
			    gGPUStat.shownWaits, most / NSEC_PER_USEC, gGPUStat.shownOver, (unsigned)GPU_SHOWN_WAIT_MS);
		}
		if (gGPUFairMs != 0) {
			uint64_t waited;

			absolutetime_to_nanoseconds(gGPUFairWaited, &waited);
			IOLog("HakiosGPU: %llu submissions waited for their program's last first (gpu_fair_ms=%u), %llu us each\n",
			    gGPUFairWaits, gGPUFairMs, gGPUFairWaits ? waited / 1000 / gGPUFairWaits : 0);
			gGPUFairWaits = gGPUFairWaited = 0;
		}
		if (gpu_va != 0) {
			/*
			 * The address space itself, because nothing else said anything about it: what
			 * argument buffers and heaps are built on is that this allocator holds, and
			 * "lost" and "refused" are the two ways it stops holding (bsd/dev/
			 * board/adreno.c, hakios_gpu_address_free).
			 */
			uint64_t used, largest, lost;
			uint32_t live, refused;
			unsigned holes, most;

			hakios_gpu_space(&used, &live, &largest, &holes, &most, &lost, &refused);
			IOLog("HakiosGPU: addresses: %llu MB in %u buffers, longest run free %llu MB, %u holes "
			    "(%u at most, of 1024), %llu KB lost, %u allocations refused\n", used >> 20, live,
			    largest >> 20, holes, most, lost >> 10, refused);
		}
		bzero(&gGPUStat, sizeof(gGPUStat));
	}
	IOLockUnlock(gGPULock);
	ret = request->fence != 0 ? kIOReturnSuccess : kIOReturnTimeout;
out:
	if (bos != NULL) {
		IODelete(bos, struct msm_gem_submit_bo, request->nr_bos);
	}
	if (cmds != NULL) {
		IODelete(cmds, struct msm_gem_submit_cmd, request->nr_cmds);
	}
	/* Emit outside gGPULock. The user client's measured round trip includes
	 * the cost of emitting these lines. The eight intervals do not. */
	if (sample && ret == kIOReturnSuccess) {
		gpu_cost_mark(&cost, GPU_COST_TAIL, gpuCostUs());
		absolutetime_to_nanoseconds(held, &nanos);
		if (cost.next == GPU_COST_COUNT)
			hakios_tl("edK: q=%u in=%u lock=%u scan=%u held=%u fair=%u flush=%u check=%u ring=%u tail=%u kb=%u!\n",
			    request->fence, cost.us[GPU_COST_COPY], cost.us[GPU_COST_LOCK], cost.us[GPU_COST_SCAN],
			    (unsigned)(nanos / NSEC_PER_USEC), cost.us[GPU_COST_FAIR], cost.us[GPU_COST_FLUSH],
			    cost.us[GPU_COST_CHECK], cost.us[GPU_COST_RING], cost.us[GPU_COST_TAIL], (unsigned)(flushed >> 10));
		if (ranges && cost.next == GPU_COST_COUNT)
			hakios_tl(GPU_COST_RANGES_LINE, request->fence, heldSid, pushed.firstRead, pushed.firstWrite,
			    (unsigned)(pushed.surface >> 10), (unsigned)(pushed.scan >> 10), (unsigned)(pushed.seen >> 10),
			    (unsigned)(pushed.expired >> 10), (unsigned)(pushed.snapshot >> 10), (unsigned)(pushed.client >> 10),
			    (unsigned)(pushed.other >> 10));
	}
	return ret;
}

/*
 * Pixels of the caller's (32 bits each, blue first) copied to the panel: for a test to show what it has drawn.
 *
 * Only for root (the tests run as root, from launchd's demo job): any other program could paint what it liked over
 * every other's on the panel -- a password prompt, say -- and have the kernel take as much memory as it asked for each
 * time. And no more of the picture is taken in than the panel shows: the rows and columns past its edges, which
 * MiniIOMobileFramebufferShow() would cut off, are not copied in at all.
 */
IOReturn
HakiosGPUUserClient::show(const struct hakios_show * request)
{
	uint32_t panelWidth = 0, panelHeight = 0, columns, rows;
	uint64_t size;
	uint8_t * pixels;
	IOReturn ret = kIOReturnSuccess;

	if (request->width == 0 || request->width > 4096 || request->height == 0 || request->height > 4096 ||
	    request->rowBytes < 4 * request->width) {
		return kIOReturnBadArgument;
	}
	if (clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess) {
		static uint32_t said;

		if (said++ < 4) {
			char name[32] = "?";

			proc_name(proc_selfpid(), name, sizeof(name));
			IOLog("HakiosGPU: %s[%d] asks to put pixels on the panel and is not root: refused\n", name, proc_selfpid());
		}
		return kIOReturnNotPrivileged;
	}
	MiniIOMobileFramebufferPanel(&panelWidth, &panelHeight);
	if (panelWidth == 0 || panelHeight == 0) {
		return kIOReturnSuccess;                /* (no panel to show it on: nothing is shown, as before) */
	}
	columns = MIN(request->width, panelWidth);
	rows = MIN(request->height, panelHeight);
	size = (uint64_t) columns * 4 * rows;           /* (at most the panel's own size) */
	pixels = (uint8_t *) IOMallocData(size);
	if (pixels == NULL) {
		return kIOReturnNoMemory;
	}
	if (request->rowBytes == 4 * columns) {
		/* (rows that follow each other without a gap: all of them at once) */
		if (copyin((user_addr_t) request->pixels, pixels, size) != 0) {
			ret = kIOReturnVMError;
		}
	} else {
		for (uint32_t y = 0; y < rows && ret == kIOReturnSuccess; y++) {
			if (copyin((user_addr_t) (request->pixels + (uint64_t) y * request->rowBytes), pixels + (size_t) y * columns * 4,
			    (size_t) columns * 4) != 0) {
				ret = kIOReturnVMError;
			}
		}
	}
	if (ret == kIOReturnSuccess) {
		MiniIOMobileFramebufferShow(pixels, columns, rows, columns * 4);
	}
	IOFreeData(pixels, size);
	return ret;
}

IOReturn
HakiosGPUUserClient::clientMemoryForType(UInt32 type, IOOptionBits * options, IOMemoryDescriptor ** memory)
{
	struct gpu_buffer * b;
	IOReturn ret = kIOReturnBadArgument;

	IOLockLock(gGPULock);
	b = fClosed ? NULL : buffer(type);
	/* No second user mapping of a read-only upload's enclosing pages. */
	if (b && b->surface && b->surface->ubwcOwner) {
		IOLog("fb-ubwc: CPU GEM mapping refused sid=%u\n", b->surface->sid);
		ret = kIOReturnUnsupported;
	} else if (b != NULL && !gpu_host_read_only(b->flags)) {
		b->memory->retain();
		b->seen = true;
		*memory = b->memory;
		*options = 0;
		ret = kIOReturnSuccess;
	}
	IOLockUnlock(gGPULock);
	return ret;
}

/* The FBO is borrowed only for the read fence. The GPU's separate WC
 * output is held until the loader has staged all pages, even if the
 * worker exits early. It cannot enter either the spare or kept pool. */
void
HakiosGPUUserClient::shotEnd(void)
{
	if (fShotSource) {
		MiniIOSurfaceDrop(fShotSource);
		fShotSource = NULL;
	}
	if (fShotTicket) {
		struct scan_shot_link *link = loader_scan_shot();
		if (__atomic_load_n(&link->request, __ATOMIC_ACQUIRE) == fShotTicket &&
		    scan_shot_pending(fShotTicket, __atomic_load_n(&link->reply, __ATOMIC_RELAXED)))
			__atomic_store_n(&link->reply, ~fShotTicket, __ATOMIC_RELEASE);
	}
	fShotTicket = fShotFence = fShotHandle = fShotSid = 0;
	gpuShotCollect();
}

IOReturn
HakiosGPUUserClient::shot(struct scan_shot_call *r)
{
	static_assert(sizeof(*r) == 24, "scanout capture ABI");
	if (fPid != proc_selfpid() || fTask != current_task() || strcmp(fName, "backboardd") ||
	    gGPUCached || PAGE_SIZE != SCAN_SHOT_PAGE) return kIOReturnNotPermitted;
	struct scan_shot_link *link = loader_scan_shot();
	if (!r->op) {
		if (r->ticket || r->sid || r->handle || r->fence || !MiniDisplayShotsEnabled())
			return kIOReturnBadArgument;
		/* No frame polling. The loader does not send an interrupt.
		 * Sleep on a separate connection, without either device lock. */
		IOLockLock(gGPULock);
		if (fClosed || fShotTicket || (!fShotClient && (fBufferCount || fLastFence))) {
			IOLockUnlock(gGPULock);
			return kIOReturnNotReady;
		}
		fShotClient = true;
		gpuShotCollect();
		IOLockUnlock(gGPULock);
		uint64_t ticket = __atomic_load_n(&link->request, __ATOMIC_ACQUIRE);
		if (!ticket) {
			IOSleep(80);
			ticket = __atomic_load_n(&link->request, __ATOMIC_ACQUIRE);
		}
		if (!scan_shot_pending(ticket, __atomic_load_n(&link->reply, __ATOMIC_ACQUIRE))) {
			if (ticket) IOSleep(1);
			return kIOReturnSuccess;
		}
		uint32_t writer = 0;
		MiniIOSurface *front = MiniDisplayShot(fPid, &writer);
		IOLockLock(gGPULock);
		gpuShotCollect();
		if (!fClosed && !fShotTicket && !gShotPin && !gShotOutput && ticket > gShotTaken &&
		    ticket == __atomic_load_n(&link->request, __ATOMIC_ACQUIRE)) {
			gShotTaken = ticket;
			if (front && !gGPUReported && hakios_gpu_ready() && gpuProduced(writer)) {
				fShotSource = front;
				fShotWriter = writer;
				fShotEpoch = gShotEpoch;
				r->ticket = fShotTicket = ticket;
				r->sid = fShotSid = front->sid;
				front = NULL;
			} else {
				__atomic_store_n(&link->reply, ~ticket, __ATOMIC_RELEASE);
			}
		}
		IOLockUnlock(gGPULock);
		if (front) MiniIOSurfaceDrop(front);
		if (!r->ticket) IOSleep(1);
		return kIOReturnSuccess;
	}

	IOLockLock(gGPULock);
	if (!fShotClient || fClosed || !fShotTicket || r->ticket != fShotTicket ||
	    fShotSid != r->sid || (r->op != 1 && r->op != 2)) {
		IOLockUnlock(gGPULock);
		return kIOReturnBadArgument;
	}
	gpuShotCollect();
	struct gpu_buffer *out = r->op == 1 && r->handle == fShotHandle && r->handle ? buffer(r->handle) : NULL;
	bool good = out && !gShotOutput && MiniDisplayShotsEnabled() && !gGPUReported && hakios_gpu_ready() &&
	    scan_shot_result(r, __atomic_load_n(&link->request, __ATOMIC_ACQUIRE),
	    fShotFence, out->fence, hakios_gpu_done(fShotFence), fShotEpoch == gShotEpoch,
	    !out->surface && !out->client && !out->map && out->memory &&
	    OSDynamicCast(IOBufferMemoryDescriptor, out->memory) && out->memory->getLength() == SCAN_SHOT_ALLOC,
	    out->size, out->flags);
	for (unsigned i = 0; good && i < SCAN_SHOT_PAGES; ++i) {
		IOByteCount length = 0;
		addr64_t p = out->memory->getPhysicalSegment(i * SCAN_SHOT_PAGE, &length, kIOMemoryMapperNone);
		good = length >= SCAN_SHOT_PAGE && scan_shot_page(p, 0, ~0ULL);
		if (good) link->pages[i] = p;
	}
	if (good && __atomic_load_n(&link->request, __ATOMIC_ACQUIRE) == r->ticket) {
		/* Memory came from gpuMakeMemory() and stays prepared until
		 * release. Do not let a second submit target these pages. */
		gShotOutput = out->memory;
		gShotOutput->retain();
		gShotPublished = r->ticket;
		__atomic_store_n(&link->reply, r->ticket, __ATOMIC_RELEASE);
	} else good = false;
	shotEnd();
	IOLockUnlock(gGPULock);
	if (!good) IOLog("fb-ubwc: screenshot refused op=%u expired, failed or incomplete\n", r->op);
	return good || r->op == 2 ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn
HakiosGPUUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments * args,
    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference)
{
	union {
		struct msm_param param;
		struct msm_gem_new gemNew;
		struct msm_gem_info gemInfo;
		struct msm_gem_cpu_prep cpuPrep;
		struct msm_gem_submit submit;
		struct msm_wait_fence waitFence;
		struct msm_gem_madvise madvise;
		struct msm_submitqueue queue;
		struct msm_submitqueue_query query;
		struct drm_gem_close close;
		struct hakios_surface surface;
		struct hakios_host host;
		struct hakios_user_memory user;
		struct hakios_show show;
		struct hakios_worked worked;
		struct hakios_boot_progress progress;
		uint32_t scanout;
		struct scan_shot_call shot;
	} r;
	size_t size = args->structureInputSize;
	struct gpu_buffer * b;
	IOReturn ret = kIOReturnSuccess;
	uint64_t zero = 0, patience, waitBegan;

	if (args->structureInput == NULL || size > sizeof(r) || fBuffers == NULL) {
		return kIOReturnBadArgument;
	}
	if (fClosed) {
		/* (its buffers were all given back. Read without the lock, this is only the quick answer: a call that passed it as
		 * the client closed is refused under the lock, where a buffer would go into the table: newBuffer, gemNew) */
		return kIOReturnNotOpen;
	}
	if (!hakios_gpu_ready() && selector != kHakiosShow) {
		return kIOReturnNotReady;                       /* given back: the run is ending */
	}
	bzero(&r, sizeof(r));
	memcpy(&r, args->structureInput, size);

	switch (selector) {
	case kMsmGetParam:
		ret = hakios_gpu_parameter(r.param.param, &r.param.value) ? kIOReturnSuccess : kIOReturnBadArgument;
		break;
	case kMsmSetParam:                              /* the program's name, for Linux's lists of who uses the GPU */
	case kMsmGemCpuFini:
	case kMsmSubmitQueueClose:
		break;
	case kMsmGemNew:
		ret = gemNew(&r.gemNew);
		break;
	case kMsmGemInfo:
		if ((r.gemInfo.info == GPU_INFO_DISJOINT || r.gemInfo.info == GPU_INFO_SCANOUT) &&
		    (size != sizeof(r.gemInfo) || !args->structureOutput || args->structureOutputSize < size))
			return kIOReturnBadArgument;
		ret = gemInfo(&r.gemInfo);
		break;
	case kMsmGemCpuPrep:                            /* is the GPU done with a buffer: with every submission that named it */
		/*
		 * (with all the GPU had been given, before: anybody's -- a widget's wait for its own buffer waited for the wallpaper's
		 * 40-55 ms frames too. A surface's last submission may be another program's: the later of the two.)
		 */
		waitBegan = mach_absolute_time();
		IOLockLock(gGPULock);
		patience = (r.cpuPrep.op & MSM_PREP_NOSYNC) ? 0 : millisecondsUntil(&r.cpuPrep.timeout);
		{
			struct gpu_buffer * b = buffer(r.cpuPrep.handle);
			uint32_t fence = b != NULL ? b->fence : hakios_gpu_last();
			bool done;

			if (b != NULL && b->surface != NULL && (int32_t)(b->surface->drawn - fence) > 0) {
				fence = b->surface->drawn;
			}
			done = gpuWait(fence, patience);
			if (!done) {
				ret = kIOReturnBusy;
				if (patience == 0 && !(r.cpuPrep.op & MSM_PREP_NOSYNC)) {
					waitOver(&r.cpuPrep.timeout, fence);
				}
			}
		}
		IOLockUnlock(gGPULock);
		slowWait("cpu-prep", waitBegan);
		break;
	case kMsmGemSubmit:
		ret = submit(&r.submit);
		break;
	case kMsmWaitFence:
		waitBegan = mach_absolute_time();
		IOLockLock(gGPULock);
		/* a fence that was never issued is never done: refuse it, so that waiting for it cannot make gpuWait() declare the GPU dead for every client */
		if ((int32_t)(r.waitFence.fence - hakios_gpu_last()) > 0) {
			IOLockUnlock(gGPULock);
			ret = kIOReturnBadArgument;
			break;
		}
		patience = millisecondsUntil(&r.waitFence.timeout);
		if (!gpuWait(r.waitFence.fence, patience)) {
			/* Timeout alone cannot release buffers to the allocator.
			 * A confirmed reset reports the head and its suffix
			 * separately to every waiter, including late arrivals. */
			switch (gpu_history_result(&gHistory, r.waitFence.fence)) {
			case GPU_WAIT_TIMEOUT: ret = kIOReturnNotResponding; break;
			case GPU_WAIT_CANCEL: ret = kIOReturnAborted; break;
			default: ret = kIOReturnTimeout; break;
			}
			if (patience == 0) {
				waitOver(&r.waitFence.timeout, r.waitFence.fence);
			}
		}
		IOLockUnlock(gGPULock);
		slowWait("fence", waitBegan);
		break;
	case kMsmGemMadvise:
		r.madvise.retained = 1;
		break;
	case kMsmSubmitQueueNew:
		r.queue.id = ++fNextQueue;
		break;
	case kMsmSubmitQueueQuery:                      /* how often the GPU has faulted on this client's commands */
		if (r.query.data != 0 && r.query.len >= sizeof(zero)) {
			copyout(&zero, (user_addr_t) r.query.data, sizeof(zero));
		}
		break;
	case kDrmGemClose:
		IOLockLock(gGPULock);
		b = buffer(r.close.handle);
		if (b == NULL) {
			ret = kIOReturnBadArgument;
		} else {
			freeBuffer(b);
			reap();
		}
		IOLockUnlock(gGPULock);
		break;
	case kHakiosGPUWorked:
		/*
		 * Under gGPULock because hakios_gpu_worked() calls gpu_times(), which reads the
		 * scratch page and advances the same counters the submit path advances -- and
		 * submit() holds this lock while it does exactly that. The output goes back
		 * through the common copy at the end of this method, so a caller that passes a
		 * struct of this size in gets it filled on the way out; one that passes fewer
		 * bytes gets as many as it asked for, and the rest of the numbers are lost with
		 * the reset, which is the one way to misuse this request.
		 */
		IOLockLock(gGPULock);
		hakios_gpu_worked(&r.worked.microseconds, &r.worked.submissions, r.worked.by);
		IOLockUnlock(gGPULock);
		break;
	case kHakiosSurface: {
		static uint32_t said;
		uint32_t asked = r.surface.handle;

		ret = surfaceBuffer(&r.surface);
		/* (the first few, and every refusal of the first forty: which surfaces a program could not have) */
		if (said < 40 && (ret != kIOReturnSuccess || said < 12)) {
			said++;
			IOLog("HakiosGPU: surface %u%s for pid %d: %#x (%ux%u '%c%c%c%c', %u a row, offset %u, %llu bytes)\n",
			    r.surface.surface, asked == kHakiosDescribe ? " described" : "", proc_selfpid(), ret, r.surface.width,
			    r.surface.height, (char) (r.surface.pixelFormat >> 24), (char) (r.surface.pixelFormat >> 16),
			    (char) (r.surface.pixelFormat >> 8), (char) r.surface.pixelFormat, r.surface.rowBytes,
			    r.surface.offset, r.surface.size);
		}
		break;
	}
	case kHakiosShow:
		ret = show(&r.show);
		break;
	case kHakiosScanout:
		if (size != sizeof(r.scanout) || !args->structureOutput || args->structureOutputSize != size ||
		    r.scanout != FB_SCAN_CAP_V1) return kIOReturnBadArgument;
		if (fPid != proc_selfpid() || fTask != current_task() || strcmp(fName, "backboardd"))
			return kIOReturnNotPermitted;
		IOLockLock(gGPULock);
		if (!fClosed && !fShotClient && !gGPUCached && !gGPUReported &&
		    MiniIOSurfaceScanoutRegister(this, fTask, r.scanout)) {
			fScanoutClient = true;
			r.scanout = FB_SCAN_PLANES_V1;
			IOLog("fb-ubwc: armed slots=4 v=1 engine=1 loader=1 verified=120 CPU access refused\n");
		} else {
			r.scanout = 0;
			if (gGPUCached) IOLog("fb-ubwc: linear reason=gpu_cached incompatible with shot worker\n");
		}
		IOLockUnlock(gGPULock);
		break;
	case kHakiosShot:
		if (size != sizeof(r.shot) || !args->structureOutput || args->structureOutputSize < size)
			return kIOReturnBadArgument;
		ret = shot(&r.shot);
		break;
	case kHakiosBootProgress:
		hakios_boot_progress(r.progress.done, r.progress.expected);
		break;
	case kHakiosHost:
		ret = hostBuffer(&r.host);
		break;
	case kHakiosUserMemory:
		ret = userBuffer(&r.user);
		break;
	default:
		if (gpuRefusalSaid()) {
			IOLog("HakiosGPU: request %#x (%zu bytes) is not known here\n", selector, size);
		}
		ret = kIOReturnUnsupported;
		break;
	}
	if (ret == kIOReturnSuccess && args->structureOutput != NULL) {
		if (args->structureOutputSize > size) {
			args->structureOutputSize = (uint32_t) size;
		}
		memcpy(args->structureOutput, &r, args->structureOutputSize);
	}
	return ret;
}
