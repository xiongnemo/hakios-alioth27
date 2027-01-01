/*
 * (hakios) This is vcvkk's plug-in (github.com/vcvkk/darwin-redwood, branch hakios-workspace, userland/src/ArcturusEngine.m
 * at eb9fdf5), the one that serves CoreAnimation's window server, with what this tree adds for it: CoreAnimation's
 * shaders chosen by pipeline (hm_bitcode_for()), QuartzCore's pipeline library given a default.metallib, stand-ins for
 * functions the library lacks (hm_stand_ins), and the device shown to the window server alone (metal_all=1: all).
 * Built instead of arcturus-engine's plug-in with METAL_PLUGIN=ca (userland/userland/build.sh); the library it needs comes from
 * tools/ca-metallib.py.
 */
/*
 * ArcturusEngine: the Metal plug-in of hakios, over the C interface of arcturus-engine.
 *
 * Metal.framework finds a GPU by reading MetalPluginName and MetalPluginClassName off the IOAcceleratorES service
 * (docs: the kernel's IOAcceleratorES::setProperties, behind boot-arg metal=1), opens
 * /System/Library/Extensions/<name>.bundle with NSBundle, takes the class the second property names and sends it
 * -initWithAcceleratorPort:. That object is the device; everything Metal does afterwards it does by sending that object
 * and the objects it hands out the selectors of its protocols. This file is those objects. The GPU work itself -- memory,
 * the compiler, command buffers, the ring -- is arcturus-engine's (include/arcturus-engine/arcturus_engine.h), linked in as a
 * static library; nothing here touches a register or a packet.
 *
 * What is written here is written against MEASUREMENTS, taken with an earlier Gallium-based plug-in on the same
 * phone (iOS 16.5, Metal 306.6.4). Each one is a thing that aborted a process before it was known:
 *
 *   - the device class subclasses Metal's private _MTLDevice DIRECTLY. The symbol _OBJC_CLASS_$__MTLDevice links
 *     because IOGPU.framework imports it; IOGPUMetalDevice, the class Apple's own driver subclasses, cannot be used
 *     because its init opens the accelerator with IOServiceOpen type 1, which this kernel refuses.
 *   - the contract MTLAddDevice puts on that object is FOUR methods and one protocol: -initWithAcceleratorPort: not
 *     nil, -featureProfile (0 is the lowest value whose limits table fills; 2, 3 and 10-12 abort inside Apple's
 *     initLimits), -maxBufferLength non-zero, -supportsVertexAmplificationCount:, and conformance to <MTLDeviceSPI>,
 *     which is private, requires 337 methods and is declared here at runtime with class_addProtocol. Both
 *     conformsToProtocol: checks in MTLAddDevice are asserts: a class without the protocol does not get a nil, it
 *     gets abort(), and a daemon that aborts is restarted by launchd (88 crashes in 100 s, measured).
 *   - Apple's own ivars are never laid out here: the few that have to be touched are found BY NAME with
 *     class_getInstanceVariable, in the Metal this code is actually running against.
 *   - -[_MTLCommandQueue initWithDevice:descriptor:] and -[_MTLComputePipelineState
 *     initWithDevice:pipelineStateDescriptor:] assert a non-nil descriptor; the first version of each in the earlier
 *     plug-in passed nil and was killed by it.
 *   - -[_MTLCommandBuffer initWithQueue:retainedReferences:synchronousDebugMode:] waits on the queue's 64-slot
 *     semaphore, and nothing in Metal signals it for a driver that does its own completion: the 65th -commandBuffer
 *     blocked for four minutes. The slot is given back here when the command buffer completes.
 *   - -[_MTLCommandEncoder initWithCommandBuffer:] retains the command buffer and -endEncoding is the only thing that
 *     releases it; -[_MTLCommandEncoder dealloc] aborts with "Command encoder released without endEncoding" (43 times
 *     in one boot). Every -endEncoding here calls super.
 *   - -commitWithDeadline: is an abstract method of _MTLCommandBuffer (its body is doesNotRecognizeSelector:), so it
 *     has to be overridden; so is -setThreadgroupPackingDisabled: of _MTLCommandEncoder.
 *   - -[_MTLDevice compiler] is a nil-stub and both pipeline entry points route through it, so a driver that leaves
 *     them alone gets nil and no reason. Metal parses .metallib containers itself (newLibraryWithData: asks the driver
 *     nothing) and the function's AIR is one call away: -[_MTLFunction bitcodeData] (<MTLFunctionSPI>) returns the
 *     function's module in LLVM's 0x0B17C0DE wrapper, the same bytes arcturus-engine's own reader finds (checked by
 *     checksum on every function of a system library). So the pipeline-state entry points are overridden, as Apple's
 *     own AGX driver overrides them, and the bitcode goes to arcturus_engine_kernel_compile_bitcode.
 *   - -targetDeviceInfo is a nil-stub of _MTLDevice that respondsToSelector: says yes to, and its one caller
 *     (QuartzCore asking for its precompiled pipeline library) dereferences the answer: 44 crashes in one boot. It is
 *     answered with a real struct, as Apple's own branch for a device that does not respond would fill one.
 *   - rendering (read off the shared cache of this image, 20F66, with the earlier work's tools): the render pipeline
 *     state's base class is _MTLRenderPipelineState, whose designated initialiser -initWithDevice:pipelineStateDescriptor:
 *     (0x181a294dc) opens the validation context "Render Pipeline Descriptor Validation", asserts "device must not be
 *     nil." / "device is not a MTLDevice." / "desc must not be nil." / "desc is not a MTLRenderPipelineDescriptor." and
 *     one rule about tessellationFactorScaleEnabled with indirect command buffers, then reads label (copied),
 *     supportIndirectCommandBuffers, textureWriteRoundingMode, meshFunction and, with one, the two mesh threadgroup
 *     limits -- and NOT the vertex or fragment function, the colour attachments, the vertex descriptor or the sample
 *     counts. Every one of those is this plug-in's to read, so the pipeline is validated here before super sees the
 *     descriptor (the context's end is the abort of the sampler lesson). There is no _MTLRenderCommandEncoder: Apple's
 *     render encoder descends from _MTLCommandEncoder through IOGPUMetalCommandEncoder, so the plug-in's descends from
 *     _MTLCommandEncoder directly, as the compute one does; -[_MTLCommandBuffer renderCommandEncoderWithDescriptor:]
 *     does not exist (the selector is the public protocol's and the driver's command buffer answers it, as
 *     AGXA11FamilyCommandBuffer does), and -[IOGPUMetalRenderCommandEncoder initWithCommandBuffer:descriptor:] drops
 *     the pass descriptor: the attachments are read here, in full, and nothing of Metal's reads them again.
 *
 * And one rule that is a measurement too: EVERYTHING THIS FILE DOES NOT IMPLEMENT REFUSES OUT LOUD. Of the 563
 * methods the earlier plug-in grew, 181 answered nil, zero or nothing without a line anywhere, and a nil without a
 * line was the failure mode that cost the most boots: a blit encoder answering nil silently hid that the window
 * server asked for a texture copy in every boot anybody had read. So every selector a Metal protocol declares and this
 * file does not answer goes through -forwardInvocation: (hm_forward below), which prints the selector, the class and
 * the caller once (then on powers of two, with the count) and returns zeros, which is what Metal's own nil-stubs
 * return; a selector no protocol declares prints the same line and then raises, which is what Metal's own abstract
 * methods do. Nil-stubs INHERITED from Metal's base classes stay silent -- the runtime cannot tell them from a real
 * method, and only reading the cache can (the private tree's components/metal/tools/metal/absmeth.py did) -- which is why the ones
 * known to matter are overridden by name here.
 *
 * Every line carries the process it was written by: a driver is a library, several Metal clients may be alive in one
 * boot, and a refusal nobody can attribute is half a refusal. Manual reference counting throughout (no ARC): the file
 * sends objc_msgSend by hand and installs protocols at runtime, and the private base classes are declared by name
 * only, nothing of their layout.
 *
 * SPDX-License-Identifier: MIT
 */

#import <Foundation/Foundation.h>
#include <sys/sysctl.h>
#include <sys/stat.h>
#include <fcntl.h>
#import <Metal/Metal.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <IOKit/IOKitLib.h>
#include <dlfcn.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <execinfo.h>
#include <ptrauth.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <os/lock.h>
#include <stdatomic.h>
#include <unistd.h>

#include "arcturus-engine/arcturus_engine.h"
#include "arcturus-engine/archive.h"
#include "arcturus-engine/msaa_policy.h"
#include "arcturus-engine/commit_order.h"
#include "arcturus-engine/stencil_copy.h"
#include "ca_paths.h"
#include "gmem_heavy.h"
#include <sys/mount.h>
#include "fp32_probe.h"
#include "fetch_option.h"
#include "linked_fc.h"
#include "flow_history.h"
#include "poster_idle.h"
#include "swap_engine.h"
#include "seed_stats.h"

static void hm_prewarm_start(void);

/* --- printing ----------------------------------------------------------------------------------------------- */

static void hm_print(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static int hm_print_fd = -1;    /* where hm_print writes: stderr or the console */

static void
hm_write_line(const char *line)
{
	/* An application's stderr is /dev/null (a launchd job's is the log); there the line goes to the console instead, as
	 * libhakios.sb.dylib's does in the programs it is given to, so that what this plug-in says inside Maps is read too */
	{
		int fd = hm_print_fd;

		if (fd < 0) {
			struct stat err, null;

			fd = 2;
			if (fstat(2, &err) == 0 && stat("/dev/null", &null) == 0 && S_ISCHR(err.st_mode) && err.st_rdev == null.st_rdev) {
				int console = open("/dev/console", O_WRONLY | O_NOCTTY);

				if (console >= 0) fd = console;
			}
		}
		hm_print_fd = fd;
		(void)!write(fd, line, strlen(line));
	}
}

/* To stderr, as one write: a launchd job's stderr is the console (userland/userland/mkjobs.py sets StandardErrorPath) and its
 * stdout is nowhere, so the window server's lines -- the client this plug-in is for -- reached no log while they went
 * to stdout; one write keeps two threads' lines from interleaving. Flushed every time for the same reason as before:
 * the processes that reach a refusal are the ones that then abort, and a line not written dies with them. */
static void
hm_print(const char *fmt, ...)
{
	static char who[96];
	char line[1024];
	va_list ap;
	int n;

	if (who[0] == '\0') {
		snprintf(who, sizeof(who), "ArcturusEngine[%s %d]", getprogname(), getpid());
	}
	n = snprintf(line, sizeof(line), "%s: ", who);
	va_start(ap, fmt);
	if (vsnprintf(line + n, sizeof(line) - (size_t)n, fmt, ap) >= (int)(sizeof(line) - (size_t)n)) {
		line[sizeof(line) - 2] = '\n';   /* (cut: the line still ends where a line ends) */
	}
	va_end(ap);
	hm_write_line(line);
}

/* a sentence that is true every time and says nothing new after the first */
#define HM_ONCE(...)							\
	do {								\
		static BOOL hm_said_;					\
									\
		if (!hm_said_) {					\
			hm_said_ = YES;					\
			hm_print(__VA_ARGS__);				\
		}							\
	} while (0)

/*
 * Who sent the selector. backtrace(3) gives the frames; the ones inside this image, libobjc and CoreFoundation (the
 * forwarding machinery itself) are skipped, and the first frame beyond them is named by image and address, the
 * address also unslid (the shared cache's load address taken off), because every measurement of Metal on this port
 * is written in the cache's own addresses.
 */
static void
hm_caller(char *out, size_t size)
{
	void *frames[16];
	int n = backtrace(frames, (int)(sizeof(frames) / sizeof(frames[0])));

	for (int i = 1; i < n; i++) {
		Dl_info info;
		const char *image;
		intptr_t slide = 0;

		if (dladdr(frames[i], &info) == 0 || info.dli_fname == NULL) {
			continue;
		}
		image = strrchr(info.dli_fname, '/');
		image = image != NULL ? image + 1 : info.dli_fname;
		if (strcmp(image, "ArcturusEngine") == 0 || strcmp(image, "libobjc.A.dylib") == 0 ||
		    strcmp(image, "CoreFoundation") == 0 || strcmp(image, "Foundation") == 0) {
			continue;
		}
		for (uint32_t k = 0; k < _dyld_image_count(); k++) {
			if ((const void *)_dyld_get_image_header(k) == info.dli_fbase) {
				slide = _dyld_get_image_vmaddr_slide(k);
				break;
			}
		}
		snprintf(out, size, "%s%s%s at %#lx (unslid %#lx)", image, info.dli_sname != NULL ? " " : "",
			 info.dli_sname != NULL ? info.dli_sname : "", (unsigned long)(uintptr_t)frames[i],
			 (unsigned long)((uintptr_t)frames[i] - (uintptr_t)slide));
		return;
	}
	snprintf(out, size, "(no frame outside the runtime among %d)", n);
}

/*
 * One refusal line per (class, selector), then again on powers of two of that pair's count. Per pair and not per call
 * site, because one -forwardInvocation: is the call site of every refused selector of a class; and not on every call,
 * because the window server asked the earlier plug-in for one thing 862 times in a boot and the repetitions pushed
 * the rest of the log out of the loader's window.
 */
static void
hm_refusal(id self, SEL sel, const char *how)
{
	static struct {
		Class cls;
		SEL sel;
		unsigned long times;
	} seen[64];
	static unsigned nseen;
	static unsigned long beyond;
	Class cls = object_getClass(self);
	unsigned long *times = NULL;
	char caller[256];

	for (unsigned i = 0; i < nseen; i++) {
		if (seen[i].cls == cls && seen[i].sel == sel) {
			times = &seen[i].times;
			break;
		}
	}
	if (times == NULL && nseen < sizeof(seen) / sizeof(seen[0])) {
		seen[nseen].cls = cls;
		seen[nseen].sel = sel;
		times = &seen[nseen].times;
		nseen++;
	}
	if (times == NULL) {
		times = &beyond;
	}
	if ((++*times & (*times - 1)) != 0) {
		return;
	}
	hm_caller(caller, sizeof(caller));
	hm_print("refused: -[%s %s] %s; asked by %s\n", class_getName(cls), sel_getName(sel), how, caller);
	if (*times > 1) {
		hm_print("  ... and that is the %lu'th time%s\n", *times,
			 times == &beyond ? ", counting every pair past the 64 this keeps apart" : "");
	}
}

/* --- the catch-all for selectors nobody here answers -------------------------------------------------------- */

/* the type encoding a protocol (or one it adopts) declares for SEL, or NULL */
static const char *
hm_protocol_types(Protocol *protocol, SEL sel, unsigned depth)
{
	struct objc_method_description d = protocol_getMethodDescription(protocol, sel, YES, YES);
	const char *types = d.types;
	unsigned n = 0;
	Protocol *__unsafe_unretained *adopted;

	if (types == NULL) {
		d = protocol_getMethodDescription(protocol, sel, NO, YES);
		types = d.types;
	}
	if (types != NULL || depth > 8) {
		return types;
	}
	adopted = protocol_copyProtocolList(protocol, &n);
	for (unsigned i = 0; i < n && types == NULL; i++) {
		types = hm_protocol_types(adopted[i], sel, depth + 1);
	}
	free(adopted);
	return types;
}

/*
 * The signature of a selector this class does not implement but one of its protocols declares. That is what makes a
 * refusal SAFE to return from: a method returning a struct is handed a hidden pointer to the caller's buffer, one
 * returning a float is read out of d0, and only the declared encoding says which -- a guessed signature would leave
 * the caller reading what happened to be there. <MTLDeviceSPI>'s 337 encodings are in Metal.framework's metadata, so
 * they are found here; a selector of a protocol that is not in this process at all (the AGX bundle's SPIs) has no
 * signature and goes to -doesNotRecognizeSelector: instead, which raises.
 */
static NSMethodSignature *
hm_protocol_signature(Class cls, SEL sel)
{
	for (Class c = cls; c != Nil; c = class_getSuperclass(c)) {
		unsigned n = 0;
		Protocol *__unsafe_unretained *protocols = class_copyProtocolList(c, &n);
		const char *types = NULL;

		for (unsigned i = 0; i < n && types == NULL; i++) {
			types = hm_protocol_types(protocols[i], sel, 0);
		}
		free(protocols);
		if (types != NULL) {
			return [NSMethodSignature signatureWithObjCTypes:types];
		}
	}
	return nil;
}

/*
 * A setter no protocol here declares: -setX: (and -setX:y:...) of a later Metal's, sent without -respondsToSelector:.
 * iOS 26 and 27's CoreAnimation sends its command buffers and resources such setters for its accounting
 * (-setResponsibleTaskIDs:count:, -setResponsibleProcess:), and each one raised and ended backboardd at its first
 * frame. A setter returns nothing, so the one thing a guessed signature could get wrong -- where the caller reads the
 * answer from -- does not arise, and this plug-in reads none of the arguments: the signature is void and an integer
 * per argument, the call is refused out loud like any other and nothing is kept. Anything else still raises.
 */
static NSMethodSignature *
hm_setter_signature(SEL sel)
{
	const char *name = sel_getName(sel);
	char types[24] = "v@:";
	size_t args = 0;

	if (strncmp(name, "set", 3) != 0 || !(name[3] >= 'A' && name[3] <= 'Z') || name[strlen(name) - 1] != ':') {
		return nil;
	}
	for (const char *c = name; *c != '\0'; c++) {
		args += *c == ':';
	}
	if (args > sizeof(types) - 4) {
		return nil;
	}
	memset(types + 3, 'q', args);
	types[3 + args] = '\0';
	return [NSMethodSignature signatureWithObjCTypes:types];
}

/* what a selector this file does not implement is answered with: a protocol's declared signature, else a setter's */
static NSMethodSignature *
hm_signature(Class cls, SEL sel)
{
	NSMethodSignature *s = hm_protocol_signature(cls, sel);

	return s != nil ? s : hm_setter_signature(sel);
}

/* the refusal itself: the line, then zeros of the declared return width, which is what Metal's own nil-stubs return */
static void
hm_forward(id self, NSInvocation *invocation)
{
	NSMethodSignature *signature = [invocation methodSignature];
	NSUInteger length = [signature methodReturnLength];

	hm_refusal(self, [invocation selector], hm_protocol_signature(object_getClass(self), [invocation selector]) != nil
			? "is not implemented in this plug-in; it returns zeros"
			: "is a setter no protocol in this process declares (a newer runtime version's); what it sets is not kept");
	if (length > 0) {
		void *zero = calloc(1, length);

		if (zero != NULL) {
			[invocation setReturnValue:zero];
			free(zero);
		}
	}
}

/* The three methods every class of this file carries. -methodSignatureForSelector: asks super first so that a method
 * that exists is never forwarded; -doesNotRecognizeSelector: prints before super raises, so that the exception's
 * sentence -- which names the RECEIVER and reads exactly like a missing method -- has a line beside it that names the
 * sender. */
#define HM_REFUSES_OUT_LOUD								\
- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel			\
{										\
	NSMethodSignature *s = [super methodSignatureForSelector:sel];		\
										\
	return s != nil ? s : hm_signature([self class], sel);			\
}										\
- (void)forwardInvocation:(NSInvocation *)invocation				\
{										\
	hm_forward(self, invocation);						\
}										\
- (void)doesNotRecognizeSelector:(SEL)sel					\
{										\
	hm_refusal(self, sel, "is declared by no protocol in this process and "	\
		   "implemented by nothing in its class chain; it raises");	\
	[super doesNotRecognizeSelector:sel];					\
}

/* a protocol declared on a class at runtime: the compiler put the protocol object into this image by the @protocol()
 * reference, so it exists in the process whether or not Metal's own metadata declares it (the public MTLCommandQueue,
 * for one, is declared only in the AGX bundle on this phone, which never loads here) */
static void
hm_adopt(Class cls, Protocol *protocol, const char *name)
{
	if (protocol == NULL) {
		hm_print("protocol %s is not in this process; %s cannot declare it\n", name, class_getName(cls));
		return;
	}
	if (!class_conformsToProtocol(cls, protocol) && !class_addProtocol(cls, protocol)) {
		hm_print("class_addProtocol(%s, %s) refused\n", class_getName(cls), name);
	}
}

/* an ivar of Apple's, by name, in the Metal this process runs: never an offset written down */
static Ivar
hm_ivar(const char *className, const char *ivarName)
{
	Class cls = objc_getClass(className);

	return cls != Nil ? class_getInstanceVariable(cls, ivarName) : NULL;
}

/* what the map of CoreAnimation's path mask did (hm_mask_*, ca_paths.h), for metal_fps's lines: path_blit and path_clear
 * cut (into how many rectangles), left out, drawn as they came; and how often something it cannot follow marked every
 * column, the last by which program */
static struct {
	unsigned cut, rects, left, asIs, fills;
	char fillBy[96];
} hm_paths_stat;

/* host time as Metal's CFTimeInterval reports it (seconds of mach_absolute_time) */
static double
hm_now(void)
{
	static mach_timebase_info_data_t timebase;

	if (timebase.denom == 0) {
		mach_timebase_info(&timebase);
	}
	return (double)mach_absolute_time() * timebase.numer / timebase.denom / 1e9;
}

/*
 * (metal_fps, a process other than the window server) a call into this plug-in on the main thread that took 16 ms or
 * more -- a frame at 60 Hz -- said with its name, how long and when it began, in microseconds of mach_absolute_time as
 * the "tl:" lines are (inject_sb.c: tl: a, SpringBoard's main-loop turns): "main-slow: WHAT took N ms from US". A
 * turn of SpringBoard's over 100 ms with such a line inside it is this plug-in's; one without, somebody else's
 * (waitstack=sbfull and darwin/tools/sbtree.py for what that was). HM_MAIN_TIMED("name") at the top of a method.
 */
static BOOL hm_fps_on(void);
static bool hm_window_server(void);

struct hm_main_timed {
	const char *what;
	uint64_t began;                 /* us; 0: not timed (not the main thread, or metal_fps off) */
};

static uint64_t
hm_now_us(void)
{
	return (uint64_t)(hm_now() * 1e6);
}

/* metal_sg_at=N, backboardd on A650 with the kernel's pair trace.
 * Record in place. No console IO or queue drains in the measured paths.
 * A slot belongs to one buffer or callback, never wraps, and is published
 * once. Keep storage for this opt-in process's lifetime: a callback that
 * outlives the dump may still return into its slot. */
static uint64_t hm_cost_epoch, hm_cost_next;
static bool hm_frame_map;
static unsigned hm_glass, hm_pass_time, hm_pass_parts;
static bool hm_input_probe;
static unsigned hm_same_probe, hm_same_skip, hm_same_us = 100;
static bool hm_same_arc;

static bool
hm_same_tracking(void)
{
	return hm_same_probe || hm_same_skip;
}

struct hm_sg_cb {
	uint64_t caller;
	uint32_t born, commit, issue, submit, accepted, fence, done;
	unsigned sid, q, state, handlers, waits, signals;
	char route;
	unsigned ready;
};
struct hm_sg_call {
	uint64_t tid;
	uint32_t queued, dispatched, enter, leave;
	unsigned cb, q, state;
	char kind;
	unsigned ready;
};
static struct hm_sg_log {
	uint64_t epoch;
	unsigned buffers, calls;
	struct hm_sg_cb jobs[HM_SG_CBS];
	struct hm_sg_call events[HM_SG_CALLS];
} *hm_sg;

static uint64_t
hm_sg_tid(void)
{
	uint64_t tid = 0;
	return pthread_threadid_np(NULL, &tid) ? 0 : tid;
}

static uint32_t
hm_sg_now(void)
{
	return hm_sg_delta(hm_sg->epoch, hm_now_us());
}

static void
hm_sg_dump(void)
{
	const unsigned n = __atomic_load_n(&hm_sg->buffers, __ATOMIC_ACQUIRE);
	const unsigned m = __atomic_load_n(&hm_sg->calls, __ATOMIC_ACQUIRE);
	unsigned jobs = 0, events = 0;
	hm_print("sgE: begin %llu %u %u!\n", (unsigned long long)hm_sg->epoch, n, m);
	for (unsigned i = 0; i < n && i < HM_SG_CBS; i++) {
		struct hm_sg_cb *b = &hm_sg->jobs[i];
		if (!__atomic_load_n(&b->ready, __ATOMIC_ACQUIRE)) continue;
		hm_print(HM_SG_CB, i + 1, b->q, __atomic_load_n(&b->sid, __ATOMIC_RELAXED), (unsigned long long)b->caller,
		    b->born, b->commit, b->issue, b->submit, b->accepted, b->fence, b->done,
		    b->route, b->handlers, b->waits, b->signals, b->state);
		jobs++;
	}
	for (unsigned i = 0; i < m && i < HM_SG_CALLS; i++) {
		struct hm_sg_call *h = &hm_sg->events[i];
		if (!__atomic_load_n(&h->ready, __ATOMIC_ACQUIRE)) continue;
		hm_print(HM_SG_CALL, i + 1, h->cb, h->kind, (unsigned long long)h->tid,
		    h->queued, h->dispatched, h->enter, h->leave, h->state, h->q);
		events++;
	}
	hm_print("sgE: end %llu %u %u %u %u!\n", (unsigned long long)hm_sg->epoch,
	    jobs, events, __atomic_load_n(&hm_sg->buffers, __ATOMIC_ACQUIRE), __atomic_load_n(&hm_sg->calls, __ATOMIC_ACQUIRE));
}

static void
hm_sg_arm(uint64_t epoch)
{
	if (!epoch) return;
	uint64_t now = hm_now_us();
	if (now > epoch || !(hm_sg = calloc(1, sizeof(*hm_sg)))) {
		hm_print("sgE: unavailable!\n");
		return;
	}
	hm_sg->epoch = epoch;
	hm_print("sgE: armed %llu %u!\n", (unsigned long long)epoch, HM_SG_WINDOW);
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(epoch - now) * 1000 +
	    (int64_t)(HM_SG_WINDOW + HM_SG_GRACE) * NSEC_PER_SEC),
	    dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ hm_sg_dump(); });
}

static struct hm_sg_cb *
hm_sg_new(void)
{
	uint64_t now = hm_now_us();
	if (!hm_sg_inside(hm_sg->epoch, now)) return NULL;
	const unsigned i = __atomic_fetch_add(&hm_sg->buffers, 1, __ATOMIC_RELAXED);
	if (i >= HM_SG_CBS) return NULL;
	struct hm_sg_cb *b = &hm_sg->jobs[i];
	b->born = hm_sg_delta(hm_sg->epoch, now);
	return b;
}

static void
hm_sg_done(struct hm_sg_cb *b, arcturus_engine_cb *cb)
{
	b->done = hm_sg_now();
	struct arcturus_engine_host_times t = arcturus_engine_cb_host_times(cb);
	b->submit = hm_sg_delta(hm_sg->epoch, t.submit / 1000);
	b->accepted = hm_sg_delta(hm_sg->epoch, t.accepted / 1000);
	b->fence = hm_sg_delta(hm_sg->epoch, t.fence / 1000);
	b->state = arcturus_engine_cb_observe(cb, &b->q);
	__atomic_store_n(&b->ready, 1u, __ATOMIC_RELEASE);
}

static struct hm_sg_call *
hm_sg_enter(struct hm_sg_cb *b, arcturus_engine_cb *cb, char kind, uint32_t queued, uint32_t dispatched)
{
	const unsigned i = __atomic_fetch_add(&hm_sg->calls, 1, __ATOMIC_RELAXED);
	if (i >= HM_SG_CALLS) return NULL;
	struct hm_sg_call *h = &hm_sg->events[i];
	h->cb = (unsigned)(b - hm_sg->jobs) + 1;
	h->kind = kind;
	h->tid = hm_sg_tid();
	h->queued = queued;
	h->dispatched = dispatched;
	h->state = arcturus_engine_cb_observe(cb, &h->q);
	h->enter = hm_sg_now();
	return h;
}

static void
hm_sg_leave(struct hm_sg_call *h)
{
	if (!h) return;
	h->leave = hm_sg_now();
	__atomic_store_n(&h->ready, 1u, __ATOMIC_RELEASE);
}

static void
hm_main_timed_end(struct hm_main_timed *timed)
{
	if (timed->began == 0) return;
	const uint64_t took = hm_now_us() - timed->began;
	if (took >= 16000) {
		hm_print("main-slow: %s took %.1f ms from %llu\n", timed->what, took / 1e3, (unsigned long long)timed->began);
	}
}

static uint64_t
hm_main_timed_begin(void)
{
	static int on = -1;

	if (!pthread_main_np()) return 0;
	if (on < 0) on = hm_fps_on() && !hm_window_server();
	return on ? hm_now_us() : 0;
}

#define HM_MAIN_TIMED(name) \
	struct hm_main_timed hm_timed_ __attribute__((cleanup(hm_main_timed_end), unused)) = { (name), hm_main_timed_begin() }

/* --- the private base classes, by name only ---------------------------------------------------------------- */

/* The designated initialisers are the ones Apple's own driver sends to super (IOGPUMetalCommandQueue,
 * IOGPUMetalCommandEncoder, AGXA11FamilyComputePipeline), read out of the cache by the earlier work; nothing of any
 * layout is declared. */
@interface _MTLDevice : NSObject
- (instancetype)init;
@end

@interface _MTLObjectWithLabel : NSObject
- (instancetype)init;
- (NSString *)label;   /* the base's own: ivar _label under _labelLock */
- (void)setLabel:(NSString *)label;
@end

@interface _MTLResource : _MTLObjectWithLabel
@end

@interface _MTLCommandQueue : _MTLObjectWithLabel
- (instancetype)initWithDevice:(id)device descriptor:(id)descriptor;
- (NSUInteger)maxCommandBufferCount;
@end

@interface _MTLCommandBuffer : _MTLObjectWithLabel
- (instancetype)initWithQueue:(id)queue retainedReferences:(BOOL)retained synchronousDebugMode:(BOOL)synchronous;
@end

@interface _MTLCommandEncoder : _MTLObjectWithLabel
- (instancetype)initWithCommandBuffer:(id)commandBuffer;
- (void)endEncoding;
@end

@interface _MTLComputePipelineState : NSObject
- (instancetype)initWithDevice:(id)device pipelineStateDescriptor:(id)descriptor;
@end

/* The render pipeline state's base (what AGXA11FamilyRenderPipeline sends to super). It answers <MTLRenderPipelineState>
 * itself: -label and -device are ivars its initialiser fills, -gpuResourceID is -gpuHandle is the resourceIndex ivar,
 * and allocatedSize, imageblockSampleLength, imageblockMemoryLengthForDimensions:, maxTotalThreadsPerThreadgroup and
 * uniqueIdentifier are nil-stubs (components/metal/tools/metal/absmeth.py over the class: 65 selectors, 5 nil-stubs, 21 ivars). The
 * initialiser asserts a non-nil _MTLDevice and a non-nil MTLRenderPipelineDescriptor (see the header) and reads six
 * properties none of which is a function or an attachment, so what is handed to it has been checked here first. */
@interface _MTLRenderPipelineState : NSObject
- (instancetype)initWithDevice:(id)device pipelineStateDescriptor:(id)descriptor;
@end

/* The sampler HAS a base class (ivars _device, _label, _pixelFormat, _resourceIndex, _gpuAddress; it answers its whole
 * protocol itself), and its designated initialiser -- what AGXA11FamilySampler sends to super -- VALIDATES: it opens Metal's
 * "New Sampler State Validation" context and records "device must not be nil.", "desc must not be nil.", "desc is not a
 * MTLSamplerDescriptor.", "filter is not a valid MTLSamplerMinMagFilter." (minFilter, magFilter, mipFilter each < 3),
 * "addressMode is not a valid MTLSamplerAddressMode." (s, t, r each < 7), the border colour (< 4) and the compare function;
 * the context's end is _MTLReportFailure, which aborts the process (the frame the earlier plug-in read as
 * _MTLReportFailure.cold.1 above abort). So every one of those is checked HERE before super is given the descriptor. */
@interface _MTLSamplerState : NSObject
- (instancetype)initWithDevice:(id)device samplerDescriptor:(id)descriptor;
@end

/*
 * The one struct Metal reads out of a device by raw pointer. Name and field types are Apple's own, from the type
 * encoding MTLDeviceSPI records for -targetDeviceInfo (r^{MTLTargetDeviceArch=QI*}16@0:8); which field means what was
 * read off its readers: +0x08 pairs with 1 into a pipeline cache version, +0x10 is formatted into
 * "<pipelinelib>/pipelines.%s" and must be a C string, +0x00 is read by nothing on that path.
 */
struct MTLTargetDeviceArch {
	uint64_t target;
	uint32_t version;
	char *name;
};

_Static_assert(sizeof(struct MTLTargetDeviceArch) == 24 && __builtin_offsetof(struct MTLTargetDeviceArch, version) == 8 &&
	       __builtin_offsetof(struct MTLTargetDeviceArch, name) == 16, "Metal reads the name at +0x10 and the version at +0x8");

/* Metal's buffer table has 31 entries per stage (profile 0's maxVertexBuffers); the compute encoder's is the same size */
#define HM_MAX_BUFFERS 31
/* The texture and sampler tables: 128 and 16 are what Apple's AIR modules declare for this phone (air.max_textures 128,
 * air.max_samplers 16 in every .metallib of the image). The engine accepts 32 texture indices for compute, and 16 for
 * graphics (31 on the A650 Apple3 trial). Keep the full table so an out-of-range binding gets a named refusal. */
#define HM_MAX_TEXTURES 128
#define HM_MAX_SAMPLERS 16

/* --- the classes ------------------------------------------------------------------------------------------- */

@class ArcturusCommandQueue;
@class ArcturusCommandBuffer;

/* _MTLDevice answers this one itself (it sends the source to MTLCompilerService); the SDK's headers do not say so */
@interface _MTLDevice (ArcturusSource)
- (id)newLibraryWithSource:(NSString *)source options:(MTLCompileOptions *)options error:(NSError **)error;
@end

/* and this one (MTLPipelineLibraryBuilder::newLibraryWithFile), reading the .pipelinelib directory */
@interface _MTLDevice (ArcturusPipelineLibrary)
- (id)newPipelineLibraryWithFilePath:(NSString *)path error:(NSError **)error;
@end

@class ArcturusTrim;

/* what a no-copy resource owes its caller, told by the engine once neither the GPU nor the kernel has the pages */
struct hm_host_caller {
	void (^deallocator)(void *, NSUInteger);
	void *bytes;
	NSUInteger length;
};

static void
hm_host_released(void *context)
{
	struct hm_host_caller *c = context;

	if (c->deallocator != nil) {
		c->deallocator(c->bytes, c->length);
		[c->deallocator release];
	}
	free(c);
}

struct hm_host_texture {
	void *bytes;
	NSUInteger length;
	void (^deallocator)(void *, NSUInteger);
};

@interface ArcturusDevice : _MTLDevice {
	io_service_t _acceleratorService;        /* the IOAcceleratorES service Metal handed us */
	arcturus_engine_device *_gpu;               /* arcturus-engine's device: the kernel's HakiosGPU client */
	struct MTLTargetDeviceArch _target;      /* answered by pointer: see -targetDeviceInfo */
	unsigned _hmMaxSamples;                  /* fixed for the lifetime of this device, including its pipeline workers */
	char _targetName[96];                    /* the bytes _target.name points at, inside the object */
	id _architecture;                        /* iOS 26 and later: -targetDeviceArchitecture's object, made once */
	NSString *_name;
@package
	ArcturusTrim *_trim;  /* nil unless metal_trim selected this process */
}
- (arcturus_engine_device *)hakiosDevice;
- (id)hakiosNewTextureWithDescriptor:(MTLTextureDescriptor *)descriptor host:(const struct hm_host_texture *)host;
@end

@interface ArcturusBuffer : _MTLResource {
	ArcturusDevice *_device;
	arcturus_engine_buffer *_buffer;
	/* a no-copy buffer's own pages and the block Metal promises to call when the buffer goes (see
	 * -newBufferWithBytesNoCopy:...) */
	void (^_deallocator)(void *, NSUInteger);
	void *_callerBytes;
	NSUInteger _callerLength;
	BOOL _uploadOnly;       /* immutable after init, never hand this handle to a writer */
	arcturus_engine_buffer *_writable; /* published under the object lock, retained to dealloc */
	BOOL _host;             /* the caller's own pages, not the driver's memory (metal_nocopy) */
}
- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device length:(NSUInteger)length;
- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device host:(void *)bytes length:(NSUInteger)length
			 deallocator:(void (^)(void *, NSUInteger))deallocator;
- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device length:(NSUInteger)length zero:(BOOL)zero;
- (void)hakiosSetDeallocator:(void (^)(void *, NSUInteger))deallocator bytes:(void *)bytes length:(NSUInteger)length;
- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device indices:(arcturus_engine_buffer *)indices;
- (arcturus_engine_buffer *)hakiosBuffer;
- (arcturus_engine_buffer *)hakiosUploadSource;
- (BOOL)hakiosUploadPromoted;
- (arcturus_engine_buffer *)hakiosBufferFor:(const char *)reason;
- (void *)contents;
@end

/*
 * A texture: arcturus-engine's, one 2D level in GPU memory of its own, laid out as the GPU reads it (linear rows of
 * -bufferBytesPerRow bytes). Metal has no _MTLTexture base class to inherit from -- Apple's chain is AGXTexture :
 * IOGPUMetalTexture : IOGPUMetalResource : _MTLResource, and IOGPU never loads here -- so the class subclasses _MTLResource
 * directly and declares <MTLTexture>, <MTLTextureSPI>, <MTLTextureImplementation> and <MTLResourceSPI> at +load, the road
 * the other classes take. Metal reads no ivar of a texture: every fact about one is asked by selector, which is why every
 * member of those protocols that has a value here answers it below and none is left to the catch-all's zeros -- a width of
 * zero, pixel format 0 (Invalid), a swizzle of four zeros (every channel reads 0) and NO to isComplete would each be
 * wrong without a word.
 */
@interface ArcturusTexture : _MTLResource {
	ArcturusDevice *_device;
	arcturus_engine_texture *_texture;
	ArcturusBuffer *_uploadOwner;        /* immutable blit view, held until the texture dies */
	NSUInteger _uploadOffset;
	arcturus_engine_texture *_uploadWritable; /* only for that view, shared with the buffer's private copy */
	MTLTextureUsage _usage;             /* what arcturus-engine was given: ShaderRead, ShaderWrite, or both */
	MTLResourceOptions _askedOptions;   /* the descriptor's, for -unfilteredResourceOptions; what was GIVEN is shared memory */
	BOOL _unmappedMask;
	BOOL _memoryless;                   /* asked for with MTLStorageModeMemoryless: nothing of it is kept past a pass */
	BOOL _poolable;                     /* ... and made by arcturus_engine_texture_new_levels: its memory goes to hm_memoryless_give */
	unsigned _shape[5];                 /* ... its type, format, width, height and levels there */
	BOOL _allowGPUOptimizedContents;    /* the descriptor's word; the layout is linear either way */
	uint64_t _uniqueIdentifier;         /* from a counter, never 0 and never the object's address: see hm_next_resource_id */
	IOSurfaceRef _iosurface;            /* the surface whose pixels the texture's rows are (retained), NULL for one of its own */
	NSUInteger _iosurfacePlane;
	BOOL _shadow;                       /* the rows are a copy of _iosurface's, refreshed when its seed moves (see below) */
	uint32_t _shadowSeed;
	uint8_t *_shadowBase;               /* ... and, for a copy something writes, the surface's rows as the copy last took them */
	arcturus_engine_texture *_turnedSurface; /* a framebuffer with a rotation: the surface itself, upright, that _texture is turned into */
	unsigned _turn;                     /* ... by this a6xx_rotation (the 2D engine's, probe "2D rotation") */
	ArcturusTexture *_parent;        /* a view: _texture is the parent's and is freed with it, not with the view... */
	BOOL _ownsView;                     /* ...unless the view names a level or slices of it: then _texture is the core's
	                                     * own view of the parent's memory (Texture::view), and is the view's to free */
	NSUInteger _parentLevel, _parentSlice;
	BOOL _swizzled;                     /* a swizzled view: _texture is the core's, read through _swizzle */
	MTLTextureSwizzleChannels _swizzle;
	void (^_deallocator)(void *, NSUInteger);   /* a no-copy texture's: its caller's bytes are given back at dealloc */
	int _ycbcr;                         /* a two-plane surface read as RGBA8 converted from it: 0 not, 1 BT.601, 2 BT.709 */
	BOOL _ycbcrFull;                    /* ... '420f' (full range) rather than '420v' (video range) */
	MTLPixelFormat _ycbcrFormat;        /* ... and the private format it was asked as (500, 540), which it answers */
	void *_deallocBytes;
	NSUInteger _deallocLength;
	MTLPixelFormat _askedFormat;        /* a Depth16Unorm texture, kept as Depth32Float (hm_depth16): the format it answers */
}
- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device texture:(arcturus_engine_texture *)texture
			  descriptor:(MTLTextureDescriptor *)descriptor usage:(MTLTextureUsage)usage;
- (arcturus_engine_texture *)hakiosTexture;
- (arcturus_engine_texture *)hakiosBlitSource;
- (void)hakiosDeferUpload:(ArcturusBuffer *)owner offset:(NSUInteger)offset;
- (void)hakiosSetIOSurface:(IOSurfaceRef)surface plane:(NSUInteger)plane;
- (IOSurfaceRef)hakiosTraceSurface;
- (void)hakiosShadow:(IOSurfaceRef)surface;
- (BOOL)hakiosIsShadow;
- (BOOL)hakiosIsTurned;
- (void)hakiosTurnInto:(arcturus_engine_cb *)cb;
- (void)hakiosSetTurned:(arcturus_engine_texture *)surface rotation:(unsigned)rotation;
- (void)hakiosWriteBackShadow;
static void hm_fps_shadow(BOOL in, double seconds);   /* metal_fps's count of the copies below */
static void hm_fps_encoded(double seconds, BOOL held);   /* metal_fps: a buffer's making to its commit */
static BOOL hm_timeline_on(void);   /* metal_fps=timeline */
static void hm_fps_waited(double seconds);   /* metal_fps: time in -waitUntilCompleted */
static void hm_fps_drew(double seconds, unsigned cpu);   /* metal_fps: our time in a draw call */
static void hm_fps_core(double seconds);   /* metal_fps: the core's time in a draw call */
static BOOL hm_fps_on(void);                          /* metal_fps: command buffers timed pass by pass */
#define HM_CACHE_DIR  "/private/var/db/arcturus-engine-cache"     /* compiled stages, kept across boots by var_store */
/* where the small image is mounted, every path of it below: /hakios as common's mkimage26.py mounts it; a tree that mounts
 * it elsewhere says so when it builds the plug-in (-DHM_IMAGE_ROOT=...) -- with the path written out, the seed of the
 * stage cache, QuartzCore-default.metallib and the Vulkan driver were looked for where that tree had nothing */
#ifndef HM_IMAGE_ROOT
#define HM_IMAGE_ROOT "/hakios"
#endif
#define HM_CACHE_SEED HM_IMAGE_ROOT "/share/arcturus-engine-cache"     /* the same, baked into the image (read-only) */
static BOOL hm_gmem_on(void);                         /* metal_gmem=1: tiled rendering where a pass allows it */
static BOOL hm_binning_on(void);                      /* metal_gmem_binning=1: the hardware's binning in GMEM passes */
static int hm_sync_prog(void);                        /* metal_sync_prog=0/1: a wait for idle where a draw's program changes */
static unsigned hm_gmem_off(void);                    /* metal_gmem_off=N: GMEM's refinements off, by bit */
static unsigned hm_gmem_draws(void);
static unsigned hm_gmem_max_tiles(void);              /* metal_gmem_max_tiles=N: tile cap for single-sample GMEM */
- (void)hakiosShadowYCbCr:(IOSurfaceRef)surface format:(MTLPixelFormat)format;
- (void)hakiosRefreshShadow;
- (void)hakiosSetDeallocator:(void (^)(void *, NSUInteger))deallocator bytes:(void *)bytes length:(NSUInteger)length;
- (unsigned)hakiosStorageKind;   /* metal_fps=timeline: 0 a surface's, else 1 + its storage mode */
- (BOOL)hakiosMemoryless;         /* asked for with MTLStorageModeMemoryless */
- (BOOL)hakiosApplySwizzle:(MTLTextureSwizzleChannels)swizzle;
- (void)hakiosPrepareMask;
- (void)hakiosKeepMemoryAs:(const unsigned *)shape;   /* its memory to hm_memoryless_give at dealloc, as a texture of SHAPE */
- (void)hakiosAskedFormat:(MTLPixelFormat)format;   /* a Depth16Unorm texture kept as Depth32Float: the format it answers */
@end

/* A sampler state: arcturus-engine's four TEX_SAMP words, computed once from the descriptor, under Metal's own base class
 * (which keeps the device, the label and the pixel format and answers <MTLSamplerState> itself). The ivar names are
 * prefixed so that none can shadow the base's own _device/_label/_pixelFormat/_resourceIndex/_gpuAddress. */
/* A depth/stencil state: the descriptor's depth half as arcturus-engine takes it (the compare function and the write), read
 * by this plug-in's render encoder alone. A plain object adopting <MTLDepthStencilState>: nothing in Metal's own code
 * looks inside one on this road (the encoder that binds it is ours), and _MTLDepthStencilState's initialiser is not one
 * this plug-in knows the contract of. */
/* A fence: a name for an ordering this device already keeps. Every encoder of a command buffer runs in the order it
 * was encoded and every command buffer of the queue in enqueue order, each dispatch and pass flushing what it wrote
 * before the next begins, so -updateFence: and -waitForFence: have nothing to add and the encoders take them as
 * no-ops. What Metal requires of the object is a device and a label. */
@interface ArcturusFence : NSObject <MTLFence> {
	id<MTLDevice> _device;
	NSString *_label;
}
- (instancetype)initWithDevice:(id<MTLDevice>)device;
@end

@implementation ArcturusFence
- (instancetype)initWithDevice:(id<MTLDevice>)device
{
	self = [super init];
	if (self != nil) {
		_device = [device retain];
	}
	return self;
}
- (void)dealloc
{
	[_label release];
	[_device release];
	[super dealloc];
}
- (id<MTLDevice>)device { return _device; }
- (NSString *)label { return _label; }
- (void)setLabel:(NSString *)label
{
	[label retain];
	[_label release];
	_label = label;
}
@end

/* MTLEvent and MTLSharedEvent: a 64-bit value that command buffers signal when they complete and wait for before they
 * run, and that the processor may read, set and listen to (a shared event). The GPU never touches it: this plug-in's
 * queue runs command buffers one after another, so a signal is applied when its buffer completes and a buffer that
 * waits is committed to the GPU once the value has come (ArcturusCommandBuffer). Values only rise, as Metal's do. One
 * class for both: an MTLEvent is a shared event no one shares. A handle for another process is not served. */
@interface ArcturusEvent : NSObject <MTLSharedEvent> {
	id<MTLDevice> _device;
	NSString *_label;
	uint64_t _value;                     /* under _lock */
	NSCondition *_lock;
	NSMutableArray *_listeners;          /* { value, listener, block }, under _lock */
}
- (instancetype)initWithDevice:(id<MTLDevice>)device;
- (void)hakiosSignal:(uint64_t)value;
- (BOOL)hakiosReached:(uint64_t)value;
- (void)hakiosWaitFor:(uint64_t)value;
@end

@implementation ArcturusEvent
- (instancetype)initWithDevice:(id<MTLDevice>)device
{
	self = [super init];
	if (self != nil) {
		_device = [device retain];
		_lock = [[NSCondition alloc] init];
		_listeners = [[NSMutableArray alloc] init];
	}
	return self;
}
- (void)dealloc
{
	[_listeners release];
	[_lock release];
	[_label release];
	[_device release];
	[super dealloc];
}
- (id<MTLDevice>)device { return _device; }
- (NSString *)label { return _label; }
- (void)setLabel:(NSString *)label
{
	[label retain];
	[_label release];
	_label = label;
}
- (uint64_t)signaledValue
{
	uint64_t v;

	[_lock lock];
	v = _value;
	[_lock unlock];
	return v;
}
- (void)setSignaledValue:(uint64_t)value { [self hakiosSignal:value]; }

/* the value set (a completing command buffer's signal, or the processor's), the waiters woken, and every listener whose
 * value it reaches called on its own dispatch queue, once */
- (void)hakiosSignal:(uint64_t)value
{
	NSMutableArray *due = [NSMutableArray array];

	[_lock lock];
	_value = value;
	for (NSArray *l in [[_listeners copy] autorelease]) {
		if ([[l objectAtIndex:0] unsignedLongLongValue] <= value) {
			[due addObject:l];
			[_listeners removeObject:l];
		}
	}
	[_lock broadcast];
	[_lock unlock];
	for (NSArray *l in due) {
		MTLSharedEventListener *listener = [l objectAtIndex:1];
		MTLSharedEventNotificationBlock block = [l objectAtIndex:2];
		dispatch_queue_t q = [listener respondsToSelector:@selector(dispatchQueue)] ? [listener dispatchQueue] : nil;

		[self retain];
		dispatch_async(q != nil ? q : dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
			block((id<MTLSharedEvent>)self, value);
			[self release];
		});
	}
}
- (BOOL)hakiosReached:(uint64_t)value
{
	return [self signaledValue] >= value;
}
- (void)hakiosWaitFor:(uint64_t)value
{
	[_lock lock];
	while (_value < value) {
		[_lock wait];
	}
	[_lock unlock];
}
- (void)notifyListener:(MTLSharedEventListener *)listener atValue:(uint64_t)value block:(MTLSharedEventNotificationBlock)block
{
	BOOL now;

	if (block == nil) {
		return;
	}
	[_lock lock];
	now = _value >= value;
	if (!now) {
		[_listeners addObject:@[ @(value), listener != nil ? (id)listener : (id)[NSNull null], [[block copy] autorelease] ]];
	}
	[_lock unlock];
	if (now) {
		dispatch_queue_t q = [listener respondsToSelector:@selector(dispatchQueue)] ? [listener dispatchQueue] : nil;
		const uint64_t v = [self signaledValue];

		[self retain];
		dispatch_async(q != nil ? q : dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
			block((id<MTLSharedEvent>)self, v);
			[self release];
		});
	}
}
- (BOOL)waitUntilSignaledValue:(uint64_t)value timeoutMS:(uint64_t)milliseconds
{
	HM_MAIN_TIMED("waitUntilSignaledValue");
	NSDate *until = [NSDate dateWithTimeIntervalSinceNow:(double)milliseconds / 1000.0];
	BOOL reached;

	[_lock lock];
	while (_value < value && [_lock waitUntilDate:until]) {
	}
	reached = _value >= value;
	[_lock unlock];
	return reached;
}
- (id)newSharedEventHandle
{
	hm_refusal(self, _cmd, "has no handle another process could open (the value lives in this process alone); it returns nil");
	return nil;
}
@end

/* A texture layout (-newTextureLayoutWithDescriptor:isHeapOrBufferBacked:): how this device wants a texture's bytes in
 * memory a client fills ahead of the texture. ImageIO's ASTCTwiddler asks for one to stage an asset catalogue's ASTC
 * image ("twiddled" into the GPU's order on an Apple GPU), and the bytes reach Metal again through
 * -newTextureWithBytesNoCopy:length:descriptor:deallocator:. Here the order is the plainest: the levels one after
 * another, each in rows of whole blocks (or pixels) packed tight -- and the no-copy texture reads exactly that, so the two
 * agree by construction. -watermark is zero, the name of the plain layout (below). */
@interface ArcturusTextureLayout : NSObject {
	unsigned _blockW, _blockH, _bytes;   /* arcturus_engine_format_block's */
	NSUInteger _width, _height, _levels;
}
- (instancetype)initWithDescriptor:(MTLTextureDescriptor *)descriptor blockW:(unsigned)bw blockH:(unsigned)bh bytes:(unsigned)bytes;
@end

/* the tight layout's numbers for one level: its rows of blocks, a row's bytes, and where the level starts */
static void
hm_tight_level(NSUInteger width, NSUInteger height, NSUInteger levels, unsigned bw, unsigned bh, unsigned bytes, NSUInteger level,
	       NSUInteger *offset, NSUInteger *rowBytes, NSUInteger *rows)
{
	NSUInteger at = 0;

	for (NSUInteger l = 0; l < levels; l++) {
		const NSUInteger w = MAX(width >> l, (NSUInteger)1), h = MAX(height >> l, (NSUInteger)1);
		const NSUInteger row = (w + bw - 1) / bw * bytes, down = (h + bh - 1) / bh;

		if (l == level) {
			*offset = at;
			*rowBytes = row;
			*rows = down;
			return;
		}
		at += row * down;
	}
	*offset = at;   /* (LEVEL past the last: where the next would start, the whole size) */
	*rowBytes = 0;
	*rows = 0;
}

@implementation ArcturusTextureLayout
- (instancetype)initWithDescriptor:(MTLTextureDescriptor *)descriptor blockW:(unsigned)bw blockH:(unsigned)bh bytes:(unsigned)bytes
{
	self = [super init];
	if (self != nil) {
		_blockW = bw;
		_blockH = bh;
		_bytes = bytes;
		_width = [descriptor width];
		_height = [descriptor height];
		_levels = MAX([descriptor mipmapLevelCount], (NSUInteger)1);
	}
	return self;
}

- (NSUInteger)size
{
	NSUInteger offset, row, rows;

	hm_tight_level(_width, _height, _levels, _blockW, _blockH, _bytes, _levels, &offset, &row, &rows);
	return offset;
}

- (NSUInteger)alignment { return 64; }
- (void)initializeTextureMemory:(void *)memory { (void)memory; }   /* nothing to set up: the bytes are rows, nothing else */
- (void)finalizeTextureMemory:(void *)memory { (void)memory; }

/* The name ImageIO writes into a file it staged through this layout (an ATX's header keeps the 16 bytes) and checks a
 * file's bytes against before it hands them over untouched. Zero, the name of no layout at all: what a process without
 * a Metal device writes, a plain ATX. This layout IS plain -- blocks in rows, levels one after another -- so the two
 * are the same bytes, and a file staged here must read as one by every process. With a name of its own
 * ("hakios-tight-v1" until 30.11) a poster's snapshot, written by its extension (shown the device), was a twiddled
 * ATX of an unknown GPU to PosterBoard and Settings (not shown it), which drew nothing: Astronomy's previews in the
 * wallpaper gallery, black. */
struct hm_watermark { uint64_t a, b; };
- (struct hm_watermark)watermark
{
	struct hm_watermark w = { 0, 0 };

	return w;
}

/* REGION of LEVEL (slice 0, depth 1) between the caller's rows and the tight layout's, in whole blocks either way */
static BOOL
hm_layout_rows(ArcturusTextureLayout *l, unsigned bw, unsigned bh, unsigned bytes, NSUInteger width, NSUInteger height, NSUInteger levels,
	       NSUInteger slice, NSUInteger level, MTLRegion r, NSUInteger *at, NSUInteger *rowBytes, NSUInteger *rows, NSUInteger *pitch)
{
	NSUInteger offset, row, down;

	(void)l;
	if (slice != 0 || level >= levels || r.origin.z != 0 || r.size.depth != 1 || r.origin.x % bw != 0 || r.origin.y % bh != 0) {
		hm_print("refused: a texture layout's copy of %lux%lu at (%lu, %lu) of level %lu, slice %lu: one slice, depth 1, whole blocks\n",
			 (unsigned long)r.size.width, (unsigned long)r.size.height, (unsigned long)r.origin.x, (unsigned long)r.origin.y,
			 (unsigned long)level, (unsigned long)slice);
		return NO;
	}
	hm_tight_level(width, height, levels, bw, bh, bytes, level, &offset, &row, &down);
	*at = offset + r.origin.y / bh * row + r.origin.x / bw * bytes;
	*rowBytes = (r.size.width + bw - 1) / bw * bytes;
	*rows = (r.size.height + bh - 1) / bh;
	*pitch = row;
	return YES;
}

- (void)copyFromLinearBytes:(const void *)linear linearOffset:(NSUInteger)linearOffset linearBytesPerRow:(NSUInteger)linearBytesPerRow
	linearBytesPerImage:(NSUInteger)linearBytesPerImage toTextureMemory:(void *)memory textureSlice:(NSUInteger)slice
	       textureLevel:(NSUInteger)level textureRegion:(MTLRegion)region
{
	NSUInteger at, rowBytes, rows, pitch;

	(void)linearBytesPerImage;
	if (!hm_layout_rows(self, _blockW, _blockH, _bytes, _width, _height, _levels, slice, level, region, &at, &rowBytes, &rows, &pitch)) return;
	for (NSUInteger r = 0; r < rows; r++) {
		memcpy((uint8_t *)memory + at + r * pitch, (const uint8_t *)linear + linearOffset + r * linearBytesPerRow, rowBytes);
	}
}

- (void)copyFromTextureMemory:(const void *)memory textureSlice:(NSUInteger)slice textureLevel:(NSUInteger)level
		textureRegion:(MTLRegion)region toLinearBytes:(void *)linear linearOffset:(NSUInteger)linearOffset
	    linearBytesPerRow:(NSUInteger)linearBytesPerRow linearBytesPerImage:(NSUInteger)linearBytesPerImage
{
	NSUInteger at, rowBytes, rows, pitch;

	(void)linearBytesPerImage;
	if (!hm_layout_rows(self, _blockW, _blockH, _bytes, _width, _height, _levels, slice, level, region, &at, &rowBytes, &rows, &pitch)) return;
	for (NSUInteger r = 0; r < rows; r++) {
		memcpy((uint8_t *)linear + linearOffset + r * linearBytesPerRow, (const uint8_t *)memory + at + r * pitch, rowBytes);
	}
}
@end

/* A heap (MTLHeapTypeAutomatic): a budget of SIZE bytes that resources are made from. Every buffer and texture here is a
 * kernel allocation of its own, so one made from the heap is the device's own, counted against the budget (and not given
 * back when it goes: the budget only grows, so a heap refuses early rather than late);
 * what a heap adds on an Apple GPU -- resources aliasing one another's memory after -makeAliasable -- is the one part a
 * resource here cannot do (its -makeAliasable says so).
 * A placement heap (MTLHeapTypePlacement) is served the same way: a resource asked for at an offset is an allocation of
 * its own, checked only to fit the heap there, and nothing aliases -- more memory than Apple's, the same contents, since
 * aliasing is for reusing memory whose old contents nobody reads. CMCapture's FigMetalAllocator makes its textures so
 * (cameracaptured's preview and photographs): refused, it had no texture, and the camera's preview stayed black. */
@interface ArcturusHeap : NSObject <MTLHeap> {
	id<MTLDevice> _device;
	NSString *_label;
	MTLHeapDescriptor *_descriptor;
	NSUInteger _used;
}
- (instancetype)initWithDevice:(id)device descriptor:(MTLHeapDescriptor *)descriptor;
@end

/* An argument encoder (MTLArgumentEncoder) over the layout the AIR front end reads back (nir_air.h, air_argbuf): the
 * set as the struct it is in the shader, its members in order of their [[id(n)]] at their natural alignment -- a
 * descriptor eight bytes (a buffer's GPU address plus its offset, a texture's or sampler's gpuResourceID), a number its
 * own size (constantDataAtIndex:, which the shader reads out of the set itself: WeatherUI's VFX scene keeps `dt` and
 * `time` so). A draw or dispatch reads the descriptor words when it is recorded (arcturus-engine's bindArgumentBuffers)
 * and binds what they name, and binds the set itself for the numbers. Nested argument buffers and indirect command
 * buffers are refused by name where they are asked for. */
@interface ArcturusArgumentEncoder : NSObject {
	id<MTLDevice> _device;
	NSString *_label;
	NSUInteger _count;
	NSUInteger *_ids, *_offsets, *_lengths;   /* by position, sorted by id: the member's id, byte offset, array length */
	NSUInteger *_strides;                     /* bytes an element: eight for a descriptor, a number's own size */
	BOOL *_data;                              /* a number (constantDataAtIndex:), not a descriptor */
	NSUInteger _alignment;                    /* the widest member's: the set's own */
	NSUInteger _length;
	id _buffer;
	NSUInteger _base;
	char _source[96];                         /* where the layout came from, for a refusal to say */
}
- (instancetype)initWithDevice:(id)device arguments:(NSArray *)arguments;
- (void)hakiosSetSource:(const char *)source;
- (instancetype)initWithDevice:(id)device ids:(const unsigned *)ids offsets:(const unsigned *)offsets count:(NSUInteger)count;
- (instancetype)initWithDevice:(id)device ids:(const NSUInteger *)ids offsets:(const NSUInteger *)offsets strides:(const NSUInteger *)strides
			lengths:(const NSUInteger *)lengths data:(const BOOL *)data count:(NSUInteger)count length:(NSUInteger)length
		      alignment:(NSUInteger)alignment;
@end

static id<MTLBuffer> hm_icb_storage(id object, id device);

@implementation ArcturusArgumentEncoder
HM_REFUSES_OUT_LOUD

+ (void)load
{
	hm_adopt(self, @protocol(MTLArgumentEncoder), "MTLArgumentEncoder");
}

/* The size and alignment of a member of DATATYPE as the shader's struct has it (Metal's scalar and vector types: a
 * three-component vector takes a four's room), 8 and 8 for a descriptor; NO for a type no table here has. */
static BOOL
hm_argument_size(MTLDataType type, NSUInteger *size, NSUInteger *align, BOOL *data)
{
	/* base scalar bytes and component count by MTLDataType, the scalar and vector runs of the enum */
	static const struct { MTLDataType first; unsigned bytes; } runs[] = {
		{ MTLDataTypeFloat, 4 }, { MTLDataTypeHalf, 2 }, { MTLDataTypeInt, 4 }, { MTLDataTypeUInt, 4 },
		{ MTLDataTypeShort, 2 }, { MTLDataTypeUShort, 2 }, { MTLDataTypeChar, 1 }, { MTLDataTypeUChar, 1 },
		{ MTLDataTypeBool, 1 }, { MTLDataTypeLong, 8 }, { MTLDataTypeULong, 8 },
	};

	*data = YES;
	switch (type) {
	case MTLDataTypePointer: case MTLDataTypeTexture: case MTLDataTypeSampler: case MTLDataTypeIndirectCommandBuffer:
	case MTLDataTypeRenderPipeline: case MTLDataTypeComputePipeline: case MTLDataTypeVisibleFunctionTable:
	case MTLDataTypeIntersectionFunctionTable: case MTLDataTypePrimitiveAccelerationStructure:
	case MTLDataTypeInstanceAccelerationStructure:
		*size = 8;
		*align = 8;
		*data = NO;
		return YES;
	default:
		break;
	}
	for (size_t r = 0; r < sizeof(runs) / sizeof(runs[0]); r++) {
		if (type >= runs[r].first && type < runs[r].first + 4) {
			const unsigned comps = (unsigned)(type - runs[r].first) + 1, room = comps == 3 ? 4 : comps;

			*size = *align = runs[r].bytes * room;
			return YES;
		}
	}
	/* float matrices: columns of a float vector of ROWS, a three-row column four floats */
	if (type >= MTLDataTypeFloat2x2 && type <= MTLDataTypeFloat4x4) {
		const unsigned k = (unsigned)(type - MTLDataTypeFloat2x2), cols = 2 + k / 3, rows = 2 + k % 3;

		*align = 4 * (rows == 3 ? 4 : rows);
		*size = *align * cols;
		return YES;
	}
	return NO;
}

- (instancetype)initWithDevice:(id)device arguments:(NSArray *)arguments
{
	self = [super init];
	if (self == nil) return nil;
	NSArray *sorted = [arguments sortedArrayUsingComparator:^NSComparisonResult(MTLArgumentDescriptor *a, MTLArgumentDescriptor *b) {
		return [a index] < [b index] ? NSOrderedAscending : [a index] > [b index] ? NSOrderedDescending : NSOrderedSame;
	}];
	NSUInteger widest = 8;

	_device = [device retain];
	_count = [sorted count];
	_ids = calloc(_count + 1, sizeof(NSUInteger));
	_offsets = calloc(_count + 1, sizeof(NSUInteger));
	_lengths = calloc(_count + 1, sizeof(NSUInteger));
	_strides = calloc(_count + 1, sizeof(NSUInteger));
	_data = calloc(_count + 1, sizeof(BOOL));
	for (NSUInteger i = 0; i < _count; i++) {
		MTLArgumentDescriptor *d = sorted[i];
		NSUInteger size = 8, align = 8;
		BOOL data = NO;

		if (!hm_argument_size([d dataType], &size, &align, &data)) {
			hm_print("refused: an argument encoder's member %lu of data type %lu, which no size here is known for; it is laid "
				 "out as a descriptor, eight bytes\n", (unsigned long)[d index], (unsigned long)[d dataType]);
		}
		if ([d dataType] == MTLDataTypeStruct || [d dataType] == MTLDataTypeArray) {
			/* (a struct of numbers: its size is the shader's to know; the block alignment the application gives) */
			align = MAX((NSUInteger)[d constantBlockAlignment], (NSUInteger)1);
		}
		_ids[i] = [d index];
		_offsets[i] = (_length + align - 1) / align * align;
		_lengths[i] = [d arrayLength] != 0 ? [d arrayLength] : 1;
		_strides[i] = (size + align - 1) / align * align;
		_data[i] = data;
		_length = _offsets[i] + _strides[i] * _lengths[i];
		widest = MAX(widest, align);
	}
	_length = (_length + widest - 1) / widest * widest;
	_alignment = widest;
	return self;
}

/* a function's set as its metadata lays it out (arcturus_engine_argument_buffer_layout): each member at its own offset,
 * one element each -- the front end reads an array member as members of their own -- and the set eight bytes a member */
- (instancetype)initWithDevice:(id)device ids:(const unsigned *)ids offsets:(const unsigned *)offsets count:(NSUInteger)count
{
	self = [super init];
	if (self == nil) return nil;
	_device = [device retain];
	_count = count;
	_ids = calloc(_count + 1, sizeof(NSUInteger));
	_offsets = calloc(_count + 1, sizeof(NSUInteger));
	_lengths = calloc(_count + 1, sizeof(NSUInteger));
	_strides = calloc(_count + 1, sizeof(NSUInteger));
	_data = calloc(_count + 1, sizeof(BOOL));
	for (NSUInteger i = 0; i < _count; i++) {
		_ids[i] = ids[i];
		_offsets[i] = offsets[i];
		_lengths[i] = 1;
		_strides[i] = 8;
		_length = MAX(_length, (NSUInteger)offsets[i] + 8);
	}
	return self;
}

/* a set as a pipeline's reflection lays it out (HakiosReflBufferBinding): every member's own offset, element size,
 * array length and whether it is a number, and the set's size and alignment as the shader has them */
- (instancetype)initWithDevice:(id)device ids:(const NSUInteger *)ids offsets:(const NSUInteger *)offsets strides:(const NSUInteger *)strides
			lengths:(const NSUInteger *)lengths data:(const BOOL *)data count:(NSUInteger)count length:(NSUInteger)length
		      alignment:(NSUInteger)alignment
{
	self = [super init];
	if (self == nil) return nil;
	_device = [device retain];
	_count = count;
	_ids = calloc(_count + 1, sizeof(NSUInteger));
	_offsets = calloc(_count + 1, sizeof(NSUInteger));
	_lengths = calloc(_count + 1, sizeof(NSUInteger));
	_strides = calloc(_count + 1, sizeof(NSUInteger));
	_data = calloc(_count + 1, sizeof(BOOL));
	for (NSUInteger i = 0; i < _count; i++) {
		_ids[i] = ids[i];
		_offsets[i] = offsets[i];
		_strides[i] = strides[i] != 0 ? strides[i] : 8;
		_lengths[i] = lengths[i] != 0 ? lengths[i] : 1;
		_data[i] = data[i];
		_length = MAX(_length, _offsets[i] + _strides[i] * _lengths[i]);
	}
	_alignment = MAX(alignment, (NSUInteger)8);
	_length = MAX(_length, length);
	_length = (_length + _alignment - 1) / _alignment * _alignment;
	snprintf(_source, sizeof(_source), "a pipeline's reflection");
	return self;
}

- (void)dealloc
{
	free(_ids);
	free(_offsets);
	free(_lengths);
	free(_strides);
	free(_data);
	[_buffer release];
	[_label release];
	[_device release];
	[super dealloc];
}

- (id<MTLDevice>)device { return _device; }
- (NSString *)label { return _label; }
- (void)setLabel:(NSString *)label { [label retain]; [_label release]; _label = label; }
- (void)hakiosSetSource:(const char *)source { snprintf(_source, sizeof(_source), "%s", source); }
- (NSUInteger)encodedLength { return _length; }
- (NSUInteger)alignment { return _alignment != 0 ? _alignment : 8; }

- (void)setArgumentBuffer:(id)buffer offset:(NSUInteger)offset
{
	[buffer retain];
	[_buffer release];
	_buffer = buffer;
	_base = offset;
}

- (void)setArgumentBuffer:(id)buffer startOffset:(NSUInteger)startOffset arrayElement:(NSUInteger)arrayElement
{
	[self setArgumentBuffer:buffer offset:startOffset + arrayElement * _length];
}

/* the eight bytes of member ID's element ELEMENT in the buffer set above, or NULL (said once) */
- (uint64_t *)hakiosSlot:(NSUInteger)index element:(NSUInteger)element
{
	if (_buffer == nil) {
		HM_ONCE("an argument encoder was given a member before an argument buffer; nothing is written\n");
		return NULL;
	}
	for (NSUInteger i = 0; i < _count; i++) {
		if (index >= _ids[i] && index < _ids[i] + _lengths[i]) {
			const NSUInteger at = _base + _offsets[i] + _strides[i] * (index - _ids[i] + element);
			if (at + MIN(_strides[i], (NSUInteger)8) > [(id<MTLBuffer>)_buffer length]) return NULL;
			uint8_t *base = [(id<MTLBuffer>)_buffer contents];
			return base ? (uint64_t *)(base + at) : NULL;
		}
	}
	{
		/* which encoder: where its layout came from and the ids it has, so that a member missing from it is told from a
		 * member missing from the function's own set */
		char ids[160] = "";
		size_t n = 0;

		for (NSUInteger i = 0; i < _count && n < sizeof(ids); i++) {
			n += (size_t)snprintf(ids + n, sizeof(ids) - n, "%s%lu", i ? "," : "", (unsigned long)_ids[i]);
		}
		hm_print("refused: an argument encoder's member %lu, which its layout has not got (ids %s, from %s); nothing is written\n",
			 (unsigned long)index, ids, _source[0] ? _source : "a descriptor array");
	}
	return NULL;
}

- (void)hm_setIndirectCommandBuffer:(id)icb atIndex:(NSUInteger)index
{
	for (NSUInteger i=0; i<_count; ++i) {
		if (index < _ids[i] || index - _ids[i] >= _lengths[i]) continue;
		if (_data[i] || _strides[i]!=8 || !_buffer || [(id<MTLBuffer>)_buffer device] != _device ||
		    _base > [(id<MTLBuffer>)_buffer length] || _length > [(id<MTLBuffer>)_buffer length]-_base) break;
		uint64_t *word = [self hakiosSlot:index element:0];
		if (!word) break;
		const uint64_t address = icb ? hm_icb_storage(icb,_device).gpuAddress : 0;
		memcpy(word,&address,sizeof(address));
		if (icb && !address) hm_print("metal-icb-gpu: refused incompatible command storage\n");
		return;
	}
	hm_print("metal-icb-gpu: invalid argument slot\n");
}

- (void)setBuffer:(id)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index
{
	uint64_t *w = [self hakiosSlot:index element:0];
	if (w != NULL) {
		uint64_t address = buffer ? [(id<MTLBuffer>)buffer gpuAddress] : 0;
		*w = address && offset <= UINT64_MAX - address ? address + offset : 0;
	}
}

- (void)setBuffers:(const id *)buffers offsets:(const NSUInteger *)offsets withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) [self setBuffer:buffers[i] offset:offsets[i] atIndex:range.location + i];
}

- (void)setTexture:(id)texture atIndex:(NSUInteger)index
{
	uint64_t *w = [self hakiosSlot:index element:0];
	if (w != NULL) *w = texture != nil ? [(id<MTLTexture>)texture gpuResourceID]._impl : 0;
}

- (void)setTextures:(const id *)textures withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) [self setTexture:textures[i] atIndex:range.location + i];
}

- (void)setSamplerState:(id)sampler atIndex:(NSUInteger)index
{
	uint64_t *w = [self hakiosSlot:index element:0];
	if (w != NULL) *w = sampler != nil ? [(id<MTLSamplerState>)sampler gpuResourceID]._impl : 0;
}

- (void)setSamplerStates:(const id *)samplers withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) [self setSamplerState:samplers[i] atIndex:range.location + i];
}

/* where the number with [[id(INDEX)]] lies in the set: the shader reads it there (the set is bound whole for it) */
- (void *)constantDataAtIndex:(NSUInteger)index
{
	for (NSUInteger i = 0; i < _count; i++) {
		if (index >= _ids[i] && index < _ids[i] + _lengths[i] && !_data[i]) {
			hm_print("refused: -[MTLArgumentEncoder constantDataAtIndex:%lu]: the member is a descriptor, not a number; it "
				 "returns NULL\n", (unsigned long)index);
			return NULL;
		}
	}
	return [self hakiosSlot:index element:0];
}

- (id)newArgumentEncoderForBufferAtIndex:(NSUInteger)index
{
	hm_print("refused: a nested argument encoder (member %lu): argument buffers inside argument buffers are not served; it returns nil\n",
		 (unsigned long)index);
	return nil;
}
@end

/*
 * Pipeline reflection (MTLRenderPipelineReflection, MTLComputePipelineReflection) out of each function's own metadata
 * (arcturus_engine_function_reflection, the AIR front end's air_module_reflection). Apple's compiler writes reflection
 * beside a function and this device has none; VFX -- WeatherUI's skies and clouds -- builds every material's bindings
 * from it, and with nil says "Missing reflection in RenderPipelineDescriptor(...)" and skips the draw. The bindings
 * (MTLBinding and its buffer, texture and threadgroup forms) and the types under them (MTLStructType, MTLStructMember,
 * MTLArrayType, MTLPointerType, MTLTextureReferenceType) are Metal's public classes subclassed, read-only, filled from
 * the text's lines. An argument buffer's binding carries the set's layout as well, so that the device's
 * -newArgumentEncoderWithBufferBinding: makes an encoder of it.
 */
@interface HakiosReflTexture : MTLTextureReferenceType {
@public
	MTLDataType _textureDataType;
	MTLTextureType _textureType;
	MTLArgumentAccess _access;
	BOOL _depth;
}
@end

@implementation HakiosReflTexture
- (MTLDataType)dataType { return MTLDataTypeTexture; }
- (MTLDataType)textureDataType { return _textureDataType; }
- (MTLTextureType)textureType { return _textureType; }
- (MTLArgumentAccess)access { return _access; }
- (BOOL)isDepthTexture { return _depth; }
@end

@interface HakiosReflStruct : MTLStructType {
@public
	NSArray *_members;
}
@end

@implementation HakiosReflStruct
- (void)dealloc { [_members release]; [super dealloc]; }
- (MTLDataType)dataType { return MTLDataTypeStruct; }
- (NSArray *)members { return _members; }
- (MTLStructMember *)memberByName:(NSString *)name
{
	for (MTLStructMember *m in _members) {
		if ([[m name] isEqualToString:name]) return m;
	}
	return nil;
}
@end

@interface HakiosReflPointer : MTLPointerType {
@public
	MTLDataType _elementType;
	MTLArgumentAccess _access;
	NSUInteger _alignment, _dataSize;
	BOOL _argumentBuffer;
	MTLStructType *_struct;
}
@end

@implementation HakiosReflPointer
- (void)dealloc { [_struct release]; [super dealloc]; }
- (MTLDataType)dataType { return MTLDataTypePointer; }
- (MTLDataType)elementType { return _elementType; }
- (MTLArgumentAccess)access { return _access; }
- (NSUInteger)alignment { return _alignment; }
- (NSUInteger)dataSize { return _dataSize; }
- (BOOL)elementIsArgumentBuffer { return _argumentBuffer; }
- (MTLStructType *)elementStructType { return _struct; }
- (MTLArrayType *)elementArrayType { return nil; }
@end

@interface HakiosReflArray : MTLArrayType {
@public
	MTLDataType _elementType;
	NSUInteger _length, _stride, _indexStride;
	MTLStructType *_struct;
	MTLTextureReferenceType *_texture;
	MTLPointerType *_pointer;
}
@end

@implementation HakiosReflArray
- (void)dealloc { [_struct release]; [_texture release]; [_pointer release]; [super dealloc]; }
- (MTLDataType)dataType { return MTLDataTypeArray; }
- (MTLDataType)elementType { return _elementType; }
- (NSUInteger)arrayLength { return _length; }
- (NSUInteger)stride { return _stride; }
- (NSUInteger)argumentIndexStride { return _indexStride; }
- (MTLStructType *)elementStructType { return _struct; }
- (MTLArrayType *)elementArrayType { return nil; }
- (MTLTextureReferenceType *)elementTextureReferenceType { return _texture; }
- (MTLPointerType *)elementPointerType { return _pointer; }
@end

@interface HakiosReflMember : MTLStructMember {
@public
	NSString *_name;
	NSUInteger _offset, _argumentIndex, _size;   /* _size: an element's bytes (the reflection's own, not Metal's) */
	MTLDataType _dataType;
	MTLStructType *_struct;
	MTLArrayType *_array;
	MTLTextureReferenceType *_texture;
	MTLPointerType *_pointer;
}
@end

@implementation HakiosReflMember
- (void)dealloc { [_name release]; [_struct release]; [_array release]; [_texture release]; [_pointer release]; [super dealloc]; }
- (NSString *)name { return _name; }
- (NSUInteger)offset { return _offset; }
- (MTLDataType)dataType { return _dataType; }
- (MTLStructType *)structType { return _struct; }
- (MTLArrayType *)arrayType { return _array; }
- (MTLTextureReferenceType *)textureReferenceType { return _texture; }
- (MTLPointerType *)pointerType { return _pointer; }
- (NSUInteger)argumentIndex { return _argumentIndex; }
- (NSString *)description
{
	return [NSString stringWithFormat:@"<%@ %@ at %lu, type %lu, id %lu>", [self class], _name, (unsigned long)_offset,
					  (unsigned long)_dataType, (unsigned long)_argumentIndex];
}
@end

@interface HakiosReflBinding : NSObject <MTLBinding> {
@public
	NSString *_name;
	MTLBindingType _type;
	MTLArgumentAccess _access;
	NSUInteger _index, _arrayLength;
	BOOL _used;
}
@end

@implementation HakiosReflBinding
- (void)dealloc { [_name release]; [super dealloc]; }
- (NSString *)name { return _name; }
- (MTLBindingType)type { return _type; }
- (MTLArgumentAccess)access { return _access; }
- (NSUInteger)index { return _index; }
- (BOOL)isUsed { return _used; }
- (BOOL)isArgument { return NO; }
- (NSString *)description
{
	return [NSString stringWithFormat:@"<%@ %@ type %ld at %lu%s>", [self class], _name, (long)_type, (unsigned long)_index,
					  _used ? "" : ", unused"];
}
@end

@interface HakiosReflBufferBinding : HakiosReflBinding <MTLBufferBinding> {
@public
	NSUInteger _alignment, _dataSize;
	MTLDataType _dataType;
	MTLStructType *_struct;
	MTLPointerType *_pointer;
	/* a set's layout, for an encoder: by member its [[id]], byte offset, element bytes, elements, and whether a number */
	BOOL _isSet;
	NSUInteger _setCount;
	NSUInteger *_ids, *_offsets, *_strides, *_lengths;
	BOOL *_data;
}
- (void)hakiosLayOut:(NSArray *)members;
- (id)hakiosEncoderWithDevice:(id)device;
@end

@implementation HakiosReflBufferBinding
- (void)dealloc
{
	free(_ids);
	free(_offsets);
	free(_strides);
	free(_lengths);
	free(_data);
	[_struct release];
	[_pointer release];
	[super dealloc];
}
- (NSUInteger)bufferAlignment { return _alignment; }
- (NSUInteger)bufferDataSize { return _dataSize; }
- (MTLDataType)bufferDataType { return _dataType; }
- (MTLStructType *)bufferStructType { return _struct; }
- (MTLPointerType *)bufferPointerType { return _pointer; }

static BOOL
hm_refl_descriptor(MTLDataType type)
{
	return type == MTLDataTypeTexture || type == MTLDataTypeSampler || type == MTLDataTypePointer;
}

/* the set's members as an encoder lays them out: a member a row; a struct member that holds descriptors -- VFX's
 * texture2d_wrapper -- its members, each a row at the struct's offset plus its own (their ids are already absolute),
 * as the front end flattens it (argbuf_members) */
- (void)hakiosLayOut:(NSArray *)members
{
	NSUInteger cap = 0;

	for (HakiosReflMember *m in members) {
		cap += 1 + (m->_struct != nil ? [[m->_struct members] count] : 0);
	}
	_isSet = YES;
	_ids = calloc(cap + 1, sizeof(NSUInteger));
	_offsets = calloc(cap + 1, sizeof(NSUInteger));
	_strides = calloc(cap + 1, sizeof(NSUInteger));
	_lengths = calloc(cap + 1, sizeof(NSUInteger));
	_data = calloc(cap + 1, sizeof(BOOL));
	_setCount = 0;
	for (HakiosReflMember *m in members) {
		const MTLDataType element = m->_array != nil ? [m->_array elementType] : m->_dataType;
		const NSUInteger length = m->_array != nil ? [m->_array arrayLength] : 1;
		BOOL inner = NO;

		if (m->_struct != nil) {
			for (HakiosReflMember *i in [m->_struct members]) inner |= hm_refl_descriptor(i->_dataType);
		}
		if (inner) {
			for (HakiosReflMember *i in [m->_struct members]) {
				const BOOL descriptor = hm_refl_descriptor(i->_dataType);

				_ids[_setCount] = i->_argumentIndex;
				_offsets[_setCount] = m->_offset + i->_offset;
				_strides[_setCount] = descriptor ? 8 : i->_size;
				_lengths[_setCount] = 1;
				_data[_setCount] = !descriptor;
				_setCount++;
			}
			continue;
		}
		_ids[_setCount] = m->_argumentIndex;
		_offsets[_setCount] = m->_offset;
		_strides[_setCount] = hm_refl_descriptor(element) ? 8 : m->_size;
		_lengths[_setCount] = length;
		_data[_setCount] = !hm_refl_descriptor(element);
		_setCount++;
	}
}

- (id)hakiosEncoderWithDevice:(id)device
{
	return [[ArcturusArgumentEncoder alloc] initWithDevice:device ids:_ids offsets:_offsets strides:_strides lengths:_lengths
							       data:_data count:_setCount length:_dataSize alignment:_alignment];
}
@end

@interface HakiosReflTextureBinding : HakiosReflBinding <MTLTextureBinding> {
@public
	MTLTextureType _textureType;
	MTLDataType _textureDataType;
	BOOL _depth;
}
@end

@implementation HakiosReflTextureBinding
- (MTLTextureType)textureType { return _textureType; }
- (MTLDataType)textureDataType { return _textureDataType; }
- (BOOL)isDepthTexture { return _depth; }
- (NSUInteger)arrayLength { return _arrayLength; }
@end

@interface HakiosReflThreadgroupBinding : HakiosReflBinding <MTLThreadgroupBinding> {
@public
	NSUInteger _alignment, _dataSize;
}
@end

@implementation HakiosReflThreadgroupBinding
- (NSUInteger)threadgroupMemoryAlignment { return _alignment; }
- (NSUInteger)threadgroupMemoryDataSize { return _dataSize; }
@end

/* SceneKit and SpriteKit enumerate the older argument arrays by name. An MTLBinding is not
 * an MTLArgument: in particular, the latter asks for isActive rather than isUsed. Keep a
 * reference to the exact binding (and its type graph), including unused declarations. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
@interface HakiosReflArgument : MTLArgument {
@public
	HakiosReflBinding *_hmBinding;
	MTLArgumentType _hmType;
}
@end

@implementation HakiosReflArgument
- (void)dealloc { [_hmBinding release]; [super dealloc]; }
- (NSString *)name { return [_hmBinding name]; }
- (MTLArgumentType)type { return _hmType; }
- (MTLArgumentAccess)access { return [_hmBinding access]; }
- (NSUInteger)index { return [_hmBinding index]; }
- (BOOL)isActive { return [_hmBinding isUsed]; }
- (NSUInteger)arrayLength { return _hmBinding->_arrayLength; }

- (HakiosReflBufferBinding *)hmBuffer
{
	return _hmType == MTLArgumentTypeBuffer ? (HakiosReflBufferBinding *)_hmBinding : nil;
}
- (HakiosReflThreadgroupBinding *)hmThreadgroup
{
	return _hmType == MTLArgumentTypeThreadgroupMemory ? (HakiosReflThreadgroupBinding *)_hmBinding : nil;
}
- (HakiosReflTextureBinding *)hmTexture
{
	return _hmType == MTLArgumentTypeTexture ? (HakiosReflTextureBinding *)_hmBinding : nil;
}
- (NSUInteger)bufferAlignment { return [[self hmBuffer] bufferAlignment]; }
- (NSUInteger)bufferDataSize { return [[self hmBuffer] bufferDataSize]; }
- (MTLDataType)bufferDataType { return [[self hmBuffer] bufferDataType]; }
- (MTLStructType *)bufferStructType { return [[self hmBuffer] bufferStructType]; }
- (MTLPointerType *)bufferPointerType { return [[self hmBuffer] bufferPointerType]; }
- (NSUInteger)threadgroupMemoryAlignment { return [[self hmThreadgroup] threadgroupMemoryAlignment]; }
- (NSUInteger)threadgroupMemoryDataSize { return [[self hmThreadgroup] threadgroupMemoryDataSize]; }
- (MTLTextureType)textureType { return [[self hmTexture] textureType]; }
- (MTLDataType)textureDataType { return [[self hmTexture] textureDataType]; }
- (BOOL)isDepthTexture { return [[self hmTexture] isDepthTexture]; }
@end

static NSArray *
hm_refl_arguments(NSArray *bindings, const char *stage)
{
	/* Cache on the immutable array. The wrappers retain its elements, never the array. */
	static char key;
	NSArray *kept;
	NSMutableArray *args;
	NSUInteger active = 0;

	if (![bindings count]) return @[];
	if ((kept = objc_getAssociatedObject(bindings, &key)) != nil) return kept;
	args = [NSMutableArray arrayWithCapacity:[bindings count]];
	for (HakiosReflBinding *b in bindings) {
		MTLArgumentType type;
		switch ([b type]) {
		case MTLBindingTypeBuffer: type = MTLArgumentTypeBuffer; break;
		case MTLBindingTypeTexture: type = MTLArgumentTypeTexture; break;
		case MTLBindingTypeSampler: type = MTLArgumentTypeSampler; break;
		case MTLBindingTypeThreadgroupMemory: type = MTLArgumentTypeThreadgroupMemory; break;
		default: continue; /* no legacy representation */
		}
		HakiosReflArgument *a = [[HakiosReflArgument alloc] init];
		a->_hmBinding = [b retain];
		a->_hmType = type;
		active += [a isActive] != NO;
		[args addObject:a];
		[a release];
	}
	if (hm_fps_on()) {
		hm_print("reflection: %s %lu arguments, %lu active\n", stage, (unsigned long)[args count], (unsigned long)active);
	}
	kept = [NSArray arrayWithArray:args];
	objc_setAssociatedObject(bindings, &key, kept, OBJC_ASSOCIATION_RETAIN);
	return kept;
}
#pragma clang diagnostic pop

@interface HakiosReflRender : MTLRenderPipelineReflection {
@public
	NSArray *_vertex, *_fragment;
}
@end

@implementation HakiosReflRender
- (void)dealloc { [_vertex release]; [_fragment release]; [super dealloc]; }
- (NSArray *)vertexBindings { return _vertex; }
- (NSArray *)fragmentBindings { return _fragment; }
- (NSArray *)tileBindings { return @[]; }
- (NSArray *)objectBindings { return @[]; }
- (NSArray *)meshBindings { return @[]; }
- (NSArray *)vertexArguments { return hm_refl_arguments(_vertex, "vertexArguments"); }
- (NSArray *)fragmentArguments { return hm_refl_arguments(_fragment, "fragmentArguments"); }
- (NSArray *)tileArguments { return @[]; }
@end

@interface HakiosReflCompute : MTLComputePipelineReflection {
@public
	NSArray *_bindings;
}
@end

@implementation HakiosReflCompute
- (void)dealloc { [_bindings release]; [super dealloc]; }
- (NSArray *)bindings { return _bindings; }
- (NSArray *)arguments { return hm_refl_arguments(_bindings, "arguments"); }
@end

/* a number's MTLDataType from its MSL name ("float4x4", "packed_half3", "uchar"); None for anything else */
static MTLDataType
hm_refl_number(const char *name)
{
	static const struct { const char *name; MTLDataType type; } scalars[] = {
		{ "float", MTLDataTypeFloat }, { "half", MTLDataTypeHalf }, { "int", MTLDataTypeInt }, { "uint", MTLDataTypeUInt },
		{ "short", MTLDataTypeShort }, { "ushort", MTLDataTypeUShort }, { "char", MTLDataTypeChar }, { "uchar", MTLDataTypeUChar },
		{ "bool", MTLDataTypeBool }, { "long", MTLDataTypeLong }, { "ulong", MTLDataTypeULong },
	};
	size_t alpha = 0;

	if (name == NULL) return MTLDataTypeNone;
	if (strncmp(name, "packed_", 7) == 0) name += 7;
	if (strncmp(name, "metal::", 7) == 0) name += 7;
	while ((name[alpha] >= 'a' && name[alpha] <= 'z') || name[alpha] == '_') alpha++;
	for (size_t i = 0; i < sizeof(scalars) / sizeof(scalars[0]); i++) {
		const char *rest = name + alpha;

		if (strlen(scalars[i].name) != alpha || strncmp(scalars[i].name, name, alpha) != 0) continue;
		if (rest[0] == 0) return scalars[i].type;
		if (rest[0] >= '2' && rest[0] <= '4' && rest[1] == 0) return scalars[i].type + (MTLDataType)(rest[0] - '1');
		if (rest[0] >= '2' && rest[0] <= '4' && rest[1] == 'x' && rest[2] >= '2' && rest[2] <= '4' && rest[3] == 0) {
			const unsigned k = (unsigned)(rest[0] - '2') * 3 + (unsigned)(rest[2] - '2');

			if (scalars[i].type == MTLDataTypeFloat) return MTLDataTypeFloat2x2 + k;
			if (scalars[i].type == MTLDataTypeHalf) return MTLDataTypeHalf2x2 + k;
		}
		return MTLDataTypeNone;
	}
	return MTLDataTypeNone;
}

/* a texture's type, its elements' type, access and depth from its MSL name ("texture2d_array<half, sample>") */
static HakiosReflTexture *
hm_refl_texture(const char *name)
{
	static const struct { const char *name; MTLTextureType type; BOOL depth; } kinds[] = {
		{ "texture1d", MTLTextureType1D, NO }, { "texture1d_array", MTLTextureType1DArray, NO },
		{ "texture2d", MTLTextureType2D, NO }, { "texture2d_array", MTLTextureType2DArray, NO },
		{ "texture2d_ms", MTLTextureType2DMultisample, NO }, { "texture2d_ms_array", MTLTextureType2DMultisampleArray, NO },
		{ "texture3d", MTLTextureType3D, NO }, { "texturecube", MTLTextureTypeCube, NO },
		{ "texturecube_array", MTLTextureTypeCubeArray, NO }, { "texture_buffer", MTLTextureTypeTextureBuffer, NO },
		{ "depth2d", MTLTextureType2D, YES }, { "depth2d_array", MTLTextureType2DArray, YES },
		{ "depth2d_ms", MTLTextureType2DMultisample, YES }, { "depth2d_ms_array", MTLTextureType2DMultisampleArray, YES },
		{ "depthcube", MTLTextureTypeCube, YES }, { "depthcube_array", MTLTextureTypeCubeArray, YES },
	};
	HakiosReflTexture *t = [[[HakiosReflTexture alloc] init] autorelease];
	const char *lt = name != NULL ? strchr(name, '<') : NULL;
	const size_t head = lt != NULL ? (size_t)(lt - name) : (name != NULL ? strlen(name) : 0);

	t->_textureType = MTLTextureType2D;
	t->_textureDataType = MTLDataTypeFloat;
	t->_access = MTLArgumentAccessReadOnly;
	if (name == NULL) return t;
	if (strncmp(name, "metal::", 7) == 0) name += 7;
	for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
		if (strlen(kinds[i].name) == head && strncmp(kinds[i].name, name, head) == 0) {
			t->_textureType = kinds[i].type;
			t->_depth = kinds[i].depth;
		}
	}
	if (lt != NULL) {
		char element[32] = "";
		const char *comma = strchr(lt, ',');
		size_t n = comma != NULL ? (size_t)(comma - lt - 1) : strcspn(lt + 1, ">");
		MTLDataType dt;

		snprintf(element, sizeof(element), "%.*s", (int)MIN(n, sizeof(element) - 1), lt + 1);
		if ((dt = hm_refl_number(element)) != MTLDataTypeNone) t->_textureDataType = dt;
		if (comma != NULL) {
			while (*++comma == ' ') {}
			t->_access = strncmp(comma, "read_write", 10) == 0 ? MTLArgumentAccessReadWrite :
				     strncmp(comma, "write", 5) == 0 ? MTLArgumentAccessWriteOnly : MTLArgumentAccessReadOnly;
		}
	}
	return t;
}

static HakiosReflStruct *
hm_refl_struct(NSArray *members)
{
	HakiosReflStruct *st = [[[HakiosReflStruct alloc] init] autorelease];

	st->_members = [members copy];
	return st;
}

static NSUInteger
hm_refl_uint(NSArray *f, NSUInteger i)
{
	return i < [f count] ? (NSUInteger)strtoull([f[i] UTF8String], NULL, 10) : 0;
}

/* the M lines at DEPTH from *AT on, as members; *AT is left at the first line that is not one of them */
static NSArray *
hm_refl_members(NSArray *lines, NSUInteger *at, NSUInteger depth)
{
	NSMutableArray *members = [NSMutableArray array];

	while (*at < [lines count]) {
		NSArray *f = lines[*at];
		NSUInteger d;

		if ([f count] < 12 || ![f[0] isEqualToString:@"M"]) break;
		if ((d = hm_refl_uint(f, 1)) < depth) break;
		(*at)++;
		if (d > depth) continue;   /* (deeper lines under a member that takes none) */
		{
			const NSUInteger offset = hm_refl_uint(f, 2), size = hm_refl_uint(f, 3), count = hm_refl_uint(f, 4);
			const long long ident = strtoll([f[5] UTF8String], NULL, 10);
			const char kind = [f[6] length] ? [f[6] characterAtIndex:0] : 'o', *type = [f[8] UTF8String];
			NSArray *inner = kind == 'x' || kind == 'b' ? hm_refl_members(lines, at, depth + 1) : nil;
			HakiosReflMember *m = [[HakiosReflMember alloc] init];
			MTLDataType element;
			id st = nil, tex = nil, ptr = nil;

			m->_name = [f[7] copy];
			m->_offset = offset;
			m->_size = size;
			m->_argumentIndex = ident >= 0 ? (NSUInteger)ident : 0;
			switch (kind) {
			case 'x':
				element = MTLDataTypeStruct;
				st = hm_refl_struct(inner);
				break;
			case 't':
				element = MTLDataTypeTexture;
				tex = hm_refl_texture(type);
				break;
			case 's':
				element = MTLDataTypeSampler;
				break;
			case 'b': {
				HakiosReflPointer *p = [[[HakiosReflPointer alloc] init] autorelease];

				element = MTLDataTypePointer;
				p->_struct = [inner count] ? [hm_refl_struct(inner) retain] : nil;
				p->_elementType = p->_struct != nil ? MTLDataTypeStruct : hm_refl_number(type);
				p->_access = MTLArgumentAccessReadOnly;
				p->_dataSize = hm_refl_uint(f, 9);
				p->_alignment = hm_refl_uint(f, 10);
				p->_argumentBuffer = hm_refl_uint(f, 11) != 0;
				ptr = p;
				break;
			}
			default:
				element = hm_refl_number(type);
				break;
			}
			if (count > 0) {
				HakiosReflArray *a = [[HakiosReflArray alloc] init];

				a->_elementType = element;
				a->_length = count;
				a->_stride = size;
				a->_indexStride = 1;
				a->_struct = [st retain];
				a->_texture = [tex retain];
				a->_pointer = [ptr retain];
				m->_dataType = MTLDataTypeArray;
				m->_array = a;
				m->_struct = [st retain];   /* (kept for the encoder's layout; Metal's own answers nil here) */
			} else {
				m->_dataType = element;
				m->_struct = [st retain];
				m->_texture = [tex retain];
				m->_pointer = [ptr retain];
			}
			[members addObject:m];
			[m release];
		}
	}
	return members;
}

/* a function's bindings, as its reflection lists them; nil (said) when its metadata cannot be read */
static NSArray *
hm_refl_bindings(NSData *air, NSString *function, BOOL typeInfo)
{
	NSMutableArray *lines = [NSMutableArray array], *bindings = [NSMutableArray array];
	NSUInteger at = 0;
	char *text;
	int n;

	if (air == nil || [air length] == 0) return nil;
	if ((n = arcturus_engine_function_reflection([air bytes], [air length], NULL, 0)) < 0) {
		hm_print("refused: the reflection of %s: %s; it is nil\n", [function UTF8String], arcturus_engine_error());
		return nil;
	}
	text = malloc((size_t)n + 1);
	if (text == NULL || arcturus_engine_function_reflection([air bytes], [air length], text, (size_t)n + 1) != n) {
		free(text);
		return nil;
	}
	for (NSString *l in [[NSString stringWithUTF8String:text] componentsSeparatedByString:@"\n"]) {
		if ([l length] != 0) [lines addObject:[l componentsSeparatedByString:@"\t"]];
	}
	free(text);
	while (at < [lines count]) {
		NSArray *f = lines[at++];
		const unichar tag = [f[0] length] ? [f[0] characterAtIndex:0] : 0;

		if ((tag == 'A' || tag == 'B') && [f count] >= 10) {
			NSArray *members = hm_refl_members(lines, &at, 0);
			HakiosReflBufferBinding *b = [[HakiosReflBufferBinding alloc] init];

			b->_name = [f[8] copy];
			b->_type = MTLBindingTypeBuffer;
			b->_index = hm_refl_uint(f, 1);
			b->_arrayLength = MAX(hm_refl_uint(f, 2), (NSUInteger)1);
			b->_access = (MTLArgumentAccess)hm_refl_uint(f, 3);
			b->_used = hm_refl_uint(f, 4) != 0;
			b->_dataSize = hm_refl_uint(f, 5);
			b->_alignment = hm_refl_uint(f, 6);
			b->_dataType = [members count] ? MTLDataTypeStruct : hm_refl_number([f[9] UTF8String]);
			if (typeInfo) {
				HakiosReflPointer *p = [[HakiosReflPointer alloc] init];

				b->_struct = [members count] ? [hm_refl_struct(members) retain] : nil;
				p->_elementType = b->_dataType;
				p->_access = b->_access;
				p->_alignment = b->_alignment;
				p->_dataSize = b->_dataSize;
				p->_argumentBuffer = tag == 'A';
				p->_struct = [b->_struct retain];
				b->_pointer = p;
			}
			if (tag == 'A') [b hakiosLayOut:members];
			[bindings addObject:b];
			[b release];
		} else if (tag == 'T' && [f count] >= 7) {
			HakiosReflTextureBinding *t = [[HakiosReflTextureBinding alloc] init];
			HakiosReflTexture *tt = hm_refl_texture([f[6] UTF8String]);

			t->_name = [f[5] copy];
			t->_type = MTLBindingTypeTexture;
			t->_index = hm_refl_uint(f, 1);
			t->_arrayLength = MAX(hm_refl_uint(f, 2), (NSUInteger)1);
			t->_access = (MTLArgumentAccess)hm_refl_uint(f, 3);
			t->_used = hm_refl_uint(f, 4) != 0;
			t->_textureType = tt->_textureType;
			t->_textureDataType = tt->_textureDataType;
			t->_depth = tt->_depth;
			[bindings addObject:t];
			[t release];
		} else if (tag == 'S' && [f count] >= 5) {
			HakiosReflBinding *b = [[HakiosReflBinding alloc] init];

			b->_name = [f[4] copy];
			b->_type = MTLBindingTypeSampler;
			b->_index = hm_refl_uint(f, 1);
			b->_arrayLength = MAX(hm_refl_uint(f, 2), (NSUInteger)1);
			b->_used = hm_refl_uint(f, 3) != 0;
			[bindings addObject:b];
			[b release];
		} else if (tag == 'G' && [f count] >= 5) {
			HakiosReflThreadgroupBinding *g = [[HakiosReflThreadgroupBinding alloc] init];

			g->_name = [f[4] copy];
			g->_type = MTLBindingTypeThreadgroupMemory;
			g->_index = hm_refl_uint(f, 1);
			g->_arrayLength = 1;
			g->_dataSize = hm_refl_uint(f, 2);
			g->_alignment = hm_refl_uint(f, 3);
			g->_used = [f count] < 6 || hm_refl_uint(f, 5) != 0;
			if ([f count] >= 7) g->_access = (MTLArgumentAccess)hm_refl_uint(f, 6);
			[bindings addObject:g];
			[g release];
		}
	}
	return [NSArray arrayWithArray:bindings];
}

/* A function may be reused with and without BufferTypeInfo. Never let the first request
 * determine the presence of type details in subsequent reflection objects. */
static NSArray *
hm_refl_function(id function, MTLPipelineOption options)
{
	static char keys[2];
	const BOOL typeInfo = (options & MTLPipelineOptionBufferTypeInfo) != 0;
	const void *key = &keys[typeInfo];
	SEL bitcode = sel_getUid("bitcodeData");
	NSArray *kept;

	if (!(options & (MTLPipelineOptionArgumentInfo | MTLPipelineOptionBufferTypeInfo))) return nil;
	if (function == nil) return @[];
	if ((kept = objc_getAssociatedObject(function, key)) != nil) return kept;
	if (![function respondsToSelector:bitcode]) return nil;
	kept = hm_refl_bindings(((NSData *(*)(id, SEL))objc_msgSend)(function, bitcode), [function name], typeInfo);
	if (kept != nil) objc_setAssociatedObject(function, key, kept, OBJC_ASSOCIATION_RETAIN);
	return kept;
}

static MTLRenderPipelineReflection *
hm_refl_render(MTLRenderPipelineDescriptor *descriptor, MTLPipelineOption options)
{
	NSArray *vertex = hm_refl_function([descriptor vertexFunction], options);
	NSArray *fragment = hm_refl_function([descriptor fragmentFunction], options);
	HakiosReflRender *r;

	if (vertex == nil || fragment == nil) return nil;
	r = [[[HakiosReflRender alloc] init] autorelease];
	r->_vertex = [vertex retain];
	r->_fragment = [fragment retain];
	return r;
}

static MTLComputePipelineReflection *
hm_refl_compute(id function, MTLPipelineOption options)
{
	NSArray *bindings = hm_refl_function(function, options);
	HakiosReflCompute *r;

	if (bindings == nil) return nil;
	r = [[[HakiosReflCompute alloc] init] autorelease];
	r->_bindings = [bindings retain];
	return r;
}

/* the types whose slices Metal numbers as layers (a 2D or 1D array's, a cube's or cube array's faces): copied a layer
 * at a time by the core's slice copy, Z the slice */
static BOOL
hm_layered(unsigned type)
{
	return type == MTLTextureType2DArray || type == MTLTextureTypeCube || type == MTLTextureType1DArray || type == MTLTextureTypeCubeArray;
}

/* Return zero for an invalid cube. Check the face count before multiplying or narrowing a
 * descriptor's NSUInteger. Creation and heap sizing must agree on the core's 2048-layer limit. */
static unsigned
hm_cube_faces(MTLTextureDescriptor *descriptor)
{
	const NSUInteger count = [descriptor arrayLength];

	if (count == 0 || count > 2048 / 6 || ([descriptor textureType] == MTLTextureTypeCube && count != 1) ||
	    [descriptor width] != [descriptor height]) {
		return 0;
	}
	return (unsigned)count * 6;
}

/* The heap methods implement even placement by calling back into the
 * device allocator. They may not grant private mask ownership. */
static __thread unsigned hm_heap_texture;
@implementation ArcturusHeap
/* MPS asks a heap Apple's SPI (-protectionOptions first, which raised and took mediaserverd down once heaps were sized
 * and made): what MTLHeapSPI declares is answered or named by the forwarding below, never an unrecognized selector */
HM_REFUSES_OUT_LOUD

- (instancetype)initWithDevice:(id)device descriptor:(MTLHeapDescriptor *)descriptor
{
	if (objc_getProtocol("MTLHeapSPI") != NULL) {
		hm_adopt([self class], objc_getProtocol("MTLHeapSPI"), "MTLHeapSPI");
	}
	self = [super init];
	if (self != nil) {
		_device = [device retain];
		_descriptor = [descriptor copy];
	}
	return self;
}
- (void)dealloc
{
	[_descriptor release];
	[_label release];
	[_device release];
	[super dealloc];
}
- (id<MTLDevice>)device { return _device; }
- (NSString *)label { return _label; }
- (void)setLabel:(NSString *)label { [label retain]; [_label release]; _label = label; }
- (MTLStorageMode)storageMode { return [_descriptor storageMode]; }
- (MTLCPUCacheMode)cpuCacheMode { return [_descriptor cpuCacheMode]; }
- (MTLHazardTrackingMode)hazardTrackingMode { return [_descriptor hazardTrackingMode]; }
- (MTLResourceOptions)resourceOptions { return [_descriptor resourceOptions]; }
- (MTLHeapType)type { return [_descriptor type]; }
- (NSUInteger)protectionOptions { return 0; }   /* no protected memory on this port, as a texture answers */
- (NSUInteger)size { return [_descriptor size]; }
- (NSUInteger)usedSize { return _used; }
- (NSUInteger)currentAllocatedSize { return [_descriptor size]; }
- (NSUInteger)maxAvailableSizeWithAlignment:(NSUInteger)alignment
{
	(void)alignment;
	return [_descriptor size] > _used ? [_descriptor size] - _used : 0;
}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state { (void)state; return MTLPurgeableStateNonVolatile; }

/* a resource from the budget: the device's own allocation, refused (nil) when it would overrun the heap, as Metal's is */
- (id)hakiosCounted:(id)resource
{
	NSUInteger size = resource != nil ? [(id<MTLResource>)resource allocatedSize] : 0;

	if (resource == nil) return nil;
	if (_used + size > [_descriptor size]) {
		[resource release];
		return nil;
	}
	_used += size;
	return resource;
}
- (id)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options
{
	HM_MAIN_TIMED("newBufferWithLength");
	return [self hakiosCounted:[_device newBufferWithLength:length options:options]];
}
- (id)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
{
	hm_heap_texture++;
	@try {
		return [self hakiosCounted:[_device newTextureWithDescriptor:descriptor]];
	} @finally {
		hm_heap_texture--;
	}
}
/* a resource at an offset of a placement heap: its own allocation, refused (nil) only where it would not fit the heap there */
- (id)hakiosPlaced:(id)resource offset:(NSUInteger)offset
{
	NSUInteger size = resource != nil ? [(id<MTLResource>)resource allocatedSize] : 0;

	if (resource == nil) return nil;
	if ([_descriptor type] != MTLHeapTypePlacement || offset > [_descriptor size] || size > [_descriptor size] - offset) {
		hm_print("refused: a resource of %lu bytes at offset %lu of a %s heap of %lu bytes; it returns nil\n", (unsigned long)size,
			 (unsigned long)offset, [_descriptor type] == MTLHeapTypePlacement ? "placement" : "non-placement",
			 (unsigned long)[_descriptor size]);
		[resource release];
		return nil;
	}
	HM_ONCE("a placement heap's resource: an allocation of its own, at no offset of a shared one (nothing aliases)\n");
	return resource;
}
- (id)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options offset:(NSUInteger)offset
{
	HM_MAIN_TIMED("newBufferWithLength");
	return [self hakiosPlaced:[_device newBufferWithLength:length options:options] offset:offset];
}
- (id)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor offset:(NSUInteger)offset
{
	hm_heap_texture++;
	@try {
		return [self hakiosPlaced:[_device newTextureWithDescriptor:descriptor] offset:offset];
	} @finally {
		hm_heap_texture--;
	}
}
/* acceleration structures belong to ray tracing, which this GPU's path does not have (the device has none either) */
- (id)newAccelerationStructureWithSize:(NSUInteger)size { (void)size; return [self hakiosNoRayTracing]; }
- (id)newAccelerationStructureWithDescriptor:(MTLAccelerationStructureDescriptor *)d { (void)d; return [self hakiosNoRayTracing]; }
- (id)newAccelerationStructureWithSize:(NSUInteger)size offset:(NSUInteger)offset { (void)size; (void)offset; return [self hakiosNoRayTracing]; }
- (id)newAccelerationStructureWithDescriptor:(MTLAccelerationStructureDescriptor *)d offset:(NSUInteger)offset
{
	(void)d; (void)offset;
	return [self hakiosNoRayTracing];
}
- (id)hakiosNoRayTracing
{
	hm_print("refused: an acceleration structure from a heap: no ray tracing on this GPU's path; it returns nil\n");
	return nil;
}
@end

@interface ArcturusDepthStencilState : NSObject <MTLDepthStencilState> {
	id<MTLDevice> _device;
	NSString *_label;
	unsigned _compare;
	BOOL _write;
	BOOL _stencil;
	struct arcturus_engine_stencil_face _front, _back;
}
- (instancetype)initWithDevice:(id<MTLDevice>)device descriptor:(MTLDepthStencilDescriptor *)descriptor;
- (unsigned)hakiosDepthCompare;
- (BOOL)hakiosDepthWrite;
- (BOOL)hakiosStencil;
- (const struct arcturus_engine_stencil_face *)hakiosStencilFront;
- (const struct arcturus_engine_stencil_face *)hakiosStencilBack;
@end

@interface ArcturusSamplerState : _MTLSamplerState {
	arcturus_engine_sampler *_hakiosSampler;
	uint64_t _hakiosUniqueIdentifier;   /* -[_MTLSamplerState uniqueIdentifier] is a nil-stub, and gpuResourceID is built on it */
}
- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device sampler:(arcturus_engine_sampler *)sampler
			  descriptor:(MTLSamplerDescriptor *)descriptor;
- (arcturus_engine_sampler *)hakiosSampler;
@end

/* A direct binding keeps the original state alive. Ranged bindings own a private four-word copy instead;
 * a draw or dispatch copies those words before returning. No aliases in the other stages or slots change. */
struct hm_sampler_slot {
	ArcturusSamplerState *state;
	arcturus_engine_sampler *ranged;
};

static arcturus_engine_sampler *
hm_slot_sampler(const struct hm_sampler_slot *slot)
{
	return slot->ranged != NULL ? slot->ranged : [slot->state hakiosSampler];
}

static void
hm_slot_reset(struct hm_sampler_slot *slot)
{
	[slot->state release];
	if (slot->ranged != NULL) arcturus_engine_sampler_free(slot->ranged);
	slot->state = nil;
	slot->ranged = NULL;
}

static BOOL
hm_slot_bind(struct hm_sampler_slot *slot, ArcturusSamplerState *state, const float *lod)
{
	if (state != nil && lod != NULL) {
		arcturus_engine_sampler *ranged = arcturus_engine_sampler_with_lod([state hakiosSampler], lod[0], lod[1]);
		if (ranged == NULL) return NO;
		hm_slot_reset(slot);
		slot->ranged = ranged;
	} else if (slot->ranged != NULL || slot->state != state) {
		[state retain];
		hm_slot_reset(slot);
		slot->state = state;
	}
	return YES;
}

@interface ArcturusComputePipelineState : _MTLComputePipelineState {
	ArcturusDevice *_device;
	arcturus_engine_kernel *_kernel;
	BOOL _hmSupportsICB;
	NSString *_label;
}
- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device kernel:(arcturus_engine_kernel *)kernel descriptor:(id)descriptor;
- (arcturus_engine_kernel *)hakiosKernel;
@end

struct hm_spec_note {
	unsigned pipeline, variant;
	char decision;
};

/* A render pipeline state: a vertex and a fragment function compiled and linked by arcturus-engine for one colour
 * attachment (arcturus_engine_program), under Metal's own base class. The ivar names are prefixed so that none shadows the
 * base's _device and _label, which its designated initialiser fills from the descriptor. */
@interface ArcturusRenderPipelineState : _MTLRenderPipelineState {
	struct arcturus_engine_patch_pipeline _patch;
	ArcturusDevice *_hakiosDevice;
	arcturus_engine_program *_program;
	uint64_t _hakiosUniqueIdentifier;   /* the base's uniqueIdentifier is a nil-stub; see the sampler */
	/* an uber shader's specialisations (hakiosProgramFor:): its fragment bitcode and constants, the constant buffer
	 * whose bytes choose its path, and the programs compiled for each content seen (NSNull while one compiles) */
	NSData *_fsAir;
	arcturus_engine_constant _fsConstants[64];
	unsigned _fsConstantCount;
	int _specBinding;
	unsigned _specLength;
	NSMutableDictionary *_specialised;
	/* metal_passlog_spec only. Same keys as _specialised, independent of
	 * its selection. Low 16 bits are ordinals, high bits indicate a worker
	 * started or refused the variant. All accesses under _specLock. */
	NSMutableDictionary *_specTrace;
	struct {
		uint64_t hash;
		arcturus_engine_program *prog;
		uint8_t bytes[64];
		uint8_t len;
		uint16_t variant;
	} _specFast[32];
	uint8_t _specFastNext;
	pthread_mutex_t _specLock;
	/* which of those bytes choose the path (arcturus_engine_function_control_bytes, once: 1 each), when known; the rest --
	 * colours, opacities, sizes, which change every frame of an animation -- are read by the specialised program as by
	 * the uber shader, and a specialisation is one for each content of the bytes that choose */
	uint8_t _specFold[256];
	struct hm_glass_history *_glassHistory;
	BOOL _glassReference;
	BOOL _specFoldKnown, _specFoldAsked;
	/* the specialisations compiled so far, and the time they took together (hakiosProgramFor:: cheap ones are compiled in
	 * the draw that first needs them) */
	unsigned _specCompiled;
	uint64_t _specCompileNs;
	uint32_t _specRecentNs[8];   /* the last 8 compiles' times (cheap: most of them under HM_SPEC_SYNC_US) */
	/* (metal_fps) the draws since the last line: specialised, and drawn by the pipeline's own program -- the buffer missing or
	 * short, the bytes that choose not known yet, the content's program compiling, HM_SPEC_MAX reached */
	unsigned _specDraws[6];
	/* what it is to CoreAnimation's path renderer (ca_paths.h): CA_PATH_NONE for every other pipeline */
	unsigned _pathRole, _pathShift;
	BOOL _pathKeepsOnZero;   /* path_blit: its colour times a coverage of 0 leaves the attachments as they were */
	BOOL _pathZeroes;        /* path_blit, path_clear: it writes the mask, unblended: 0 wherever it draws */
	unsigned _colorWrites;   /* the colour attachments it writes (arcturus_engine_program_color_writes) */
}
- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device program:(arcturus_engine_program *)program
			  descriptor:(MTLRenderPipelineDescriptor *)descriptor;
- (arcturus_engine_program *)hakiosProgram;
- (void)hakiosSetPatch:(const struct arcturus_engine_patch_pipeline *)patch;
- (const struct arcturus_engine_patch_pipeline *)hakiosPatch;
- (unsigned)hakiosPathRole;
- (unsigned)hakiosPathShift;
- (BOOL)hakiosPathKeepsOnZero;
- (BOOL)hakiosPathZeroes;
- (unsigned)hakiosColorWrites;
- (void)hakiosKeepFragment:(NSData *)air constants:(const arcturus_engine_constant *)constants count:(unsigned)count;
- (arcturus_engine_program *)hakiosProgramFor:(arcturus_engine_buffer *const *)buffers copied:(NSUInteger)copied offsets:(const uint64_t *)offsets count:(unsigned)count trace:(struct hm_spec_note *)note;
- (void)hakiosSpecSaid:(unsigned)why;
@end

@interface ArcturusCommandQueue : _MTLCommandQueue {
	ArcturusDevice *_device;
	arcturus_engine_queue *_queue;
	NSUInteger _gpuPriority, _backgroundGPUPriority;
	dispatch_queue_t _completionQueue;       /* only where Apple's own ivar is missing */
	dispatch_queue_t _deferred;              /* submissions held for an event or an earlier reservation */
	dispatch_queue_t _scheduleDelivery;      /* serial handler delivery independent of the submission worker */
	struct arc_order _order;
	long _deferring;                         /* reservations and pending submissions (atomic) */
}
- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device descriptor:(id)descriptor;
- (arcturus_engine_queue *)hakiosQueue;
- (dispatch_queue_t)hakiosCompletionQueue;
- (BOOL)hakiosReserve:(struct arc_ticket *)ticket required:(BOOL)required;
- (BOOL)hakiosCanSubmitHere:(struct arc_ticket *)ticket waits:(BOOL)waits;
- (void)hakiosWithdraw:(struct arc_ticket *)ticket;
- (void)hakiosReady:(struct arc_ticket *)ticket commit:(dispatch_block_t)commit;
- (dispatch_queue_t)hakiosScheduleDelivery;
@end

@interface ArcturusCommandBuffer : _MTLCommandBuffer {
	ArcturusCommandQueue *_queue;
	arcturus_engine_cb *_cb;
	NSMutableArray *_scheduled, *_completed; /* handler blocks, copied to the heap */
	NSError *_error;
	BOOL _committed, _enqueued;
	unsigned _inlinePending;                 /* sole reservation, published once on submission or early completion */
	struct arc_ticket _ticket;
	dispatch_group_t _scheduledGroup;         /* scheduled handlers for a queued submission */
	BOOL _completedTaken;                    /* (under @synchronized) hakiosCompletedNow has taken _completed: a handler now is run at once */
	BOOL _owesSlot;                          /* holds one of the queue's maxCommandBufferCount slots */
	double _committedAt;                     /* caller clock for the commit latency diagnostics */
	double _createdAt;                       /* ...and when it was made: metal_fps's encoding time */
	NSUInteger _protectionOptions;
	NSMutableArray *_signals, *_waits;       /* { ArcturusEvent, value }: applied at completion / met before the GPU sees it */
	dispatch_semaphore_t _sent;              /* a held commit: signalled once it has reached the GPU */
	NSMutableArray *_turned;                 /* ArcturusTexture: turned framebuffers drawn here, copied into their surfaces at commit */
	NSMutableArray *_arenas;                 /* ArcturusBuffer: the arenas its encoders' small bytes are in (hm_arena_*) */
	NSUInteger _arenaUsed;                   /* ...of the last of them */
	struct hm_canary *_canary;               /* metal_canary: the draws' buffer bytes, fingerprinted at commit (hm_canary_*) */
	unsigned _canaryCount;
	uint64_t _commitSeq;                     /* (metal_canary) this process's commits, in order */
	BOOL _wasHeld;                           /* (metal_canary) its commit was held for an event */
	struct hm_sg_cb *_sg;                  /* metal_sg_at: one bounded trace slot, or NULL */
	struct hm_shot **_shots;                 /* (metal_shots) taken in it, written as it completes */
	unsigned _shotCount, _shotCb, _shotEncoders, _shotDraws;
}
- (instancetype)initWithHakiosQueue:(ArcturusCommandQueue *)queue;
- (void)hakiosCanaryNote:(id)buffer offset:(uint64_t)offset stage:(unsigned)stage index:(unsigned)index;
- (ArcturusBuffer *)hakiosArenaBytes:(const void *)bytes length:(NSUInteger)length offset:(NSUInteger *)offset;
- (void)hakiosTurnAtCommit:(id)texture;
- (void)hakiosTraceTarget:(arcturus_engine_texture *)texture;
- (arcturus_engine_cb *)hakiosCommandBuffer;
- (double)hakiosCreatedAt;
- (double)hakiosCommittedAt;
- (void)hakiosPublishInline;
- (void)hakiosDeliverScheduled;
@end

/* A parallel render encoder: one pass whose draws come from several sub-encoders, filled on any thread in any order and
 * run in the order they were made. Each records into a core command buffer of its own; -endEncoding appends them to
 * this command buffer in that order (arcturus_engine_cb_append). The first takes the pass's load actions and the rest load
 * what came before; every one stores, and the pass's resolves run once at the end, over the whole of it. */
@interface ArcturusParallelRenderCommandEncoder : _MTLCommandEncoder {
	ArcturusCommandBuffer *_commandBuffer;   /* not retained: the base class retains it until -endEncoding */
	struct arcturus_engine_render_pass _pass;
	ArcturusTexture *_colorTexture;
	MTLRenderPassDescriptor *_descriptor;       /* copied: its resolves are read at -endEncoding */
	MTLRenderPassDepthAttachmentDescriptor *_depthResolve;   /* borrowed from _descriptor */
	NSMutableArray *_subs;                      /* NSValue (pointer) of each sub-encoder's arcturus_engine_cb, in creation order */
	NSLock *_lock;
}
- (instancetype)initWithHakiosCommandBuffer:(ArcturusCommandBuffer *)commandBuffer pass:(const struct arcturus_engine_render_pass *)pass
			       colorTexture:(ArcturusTexture *)texture descriptor:(MTLRenderPassDescriptor *)descriptor;
@end

@interface ArcturusBlitCommandEncoder : _MTLCommandEncoder {
	ArcturusCommandBuffer *_commandBuffer;   /* not retained: the base class retains it until -endEncoding */
}
- (instancetype)initWithHakiosCommandBuffer:(ArcturusCommandBuffer *)commandBuffer;
@end

@interface ArcturusComputeCommandEncoder : _MTLCommandEncoder {
	unsigned _flowEncoder;
	ArcturusCommandBuffer *_commandBuffer;   /* not retained, as above */
	ArcturusComputePipelineState *_pipeline;
	ArcturusBuffer *_buffers[HM_MAX_BUFFERS];
	uint64_t _offsets[HM_MAX_BUFFERS];
	unsigned _highest;                          /* one past the highest index bound */
	ArcturusTexture *_textures[HM_MAX_TEXTURES];         /* by Metal texture index: a sampled texture or an image, the kernel decides */
	unsigned _highestTexture;
	struct hm_sampler_slot _samplers[HM_MAX_SAMPLERS];    /* by Metal sampler index */
	unsigned _highestSampler;
	NSMutableArray *_scratch;                   /* the buffers -setBytes: made, alive until -endEncoding */
	NSUInteger _threadgroupLength;              /* setThreadgroupMemoryLength: at index 0, given to each dispatch */
	NSUInteger _threadgroupLengths[8];          /* ... and at every index (0 the same as above) */
	char _refused[160];                         /* a binding this encoder could not take: the dispatch is failed by it */
}
- (instancetype)initWithHakiosCommandBuffer:(ArcturusCommandBuffer *)commandBuffer;
@end

/*
 * The render encoder: one colour attachment read off the pass descriptor at creation (Metal reads nothing of it
 * afterwards), the pipeline, viewport, scissor and per-stage buffer tables stored as the compute encoder stores its
 * bindings, and each -drawPrimitives: one whole pass of arcturus-engine's (begin, state, draw, end: arcturus_engine_cb_draw).
 * No _MTLRenderCommandEncoder exists to inherit from; the base is _MTLCommandEncoder, as for the compute encoder.
 */
@interface ArcturusRenderCommandEncoder : _MTLCommandEncoder {
	ArcturusBuffer *_patchFactors;
	NSUInteger _patchOffset, _patchStride;
	float _patchScale;
	unsigned _flowEncoder;
	unsigned _shotEncoder, _shotDrawn;         /* (metal_shots) its number in the command buffer from 1, and its draws */
	ArcturusCommandBuffer *_commandBuffer;   /* not retained: the base class retains it until -endEncoding */
	arcturus_engine_cb *_sub;                      /* a parallel encoder's sub-encoder: its own core command buffer, which
	                                             * the parallel encoder appends in creation order; NULL otherwise */
	ArcturusTexture *_colorTexture;          /* colour attachment 0, retained until the encoder goes */
	ArcturusTexture *_resolveFrom[8], *_resolveTo[8];   /* each colour attachment's samples and its resolveTexture, retained */
	unsigned _resolveLevel[8];
	MTLRenderPassDepthAttachmentDescriptor *_depthResolve;   /* serial pass snapshot, nil on a parallel child */
	BOOL _resolving[8];                         /* the store action resolves (2, 3, or Unknown with a resolveTexture): at -endEncoding */
	struct arcturus_engine_render_pass _pass;      /* its hakios texture, load and store actions, clear colour */
	ArcturusRenderPipelineState *_pipeline;
	struct arcturus_engine_viewport _viewport;
	struct arcturus_engine_scissor _scissor;
	BOOL _hasViewport, _hasScissor;             /* unset: arcturus-engine takes the whole attachment (NULL) */
	id _indirectArgs;                           /* the next draw is indirect: its words at _indirectOffset of this buffer */
	NSUInteger _indirectOffset;
	ArcturusBuffer *_vsBuffers[HM_MAX_BUFFERS];
	ArcturusBuffer *_fsBuffers[HM_MAX_BUFFERS];
	arcturus_engine_buffer *_vsBufPtr[HM_MAX_BUFFERS];
	arcturus_engine_buffer *_fsBufPtr[HM_MAX_BUFFERS];
	NSUInteger _fsOneBytes;   /* only encoder-owned setFragmentBytes: at binding 1 */
	uint64_t _vsOffsets[HM_MAX_BUFFERS], _fsOffsets[HM_MAX_BUFFERS];
	unsigned _vsHighest, _fsHighest;            /* one past the highest index bound, per stage */
	ArcturusTexture *_fsTextures[HM_MAX_TEXTURES];         /* the fragment stage's [[texture(n)]], retained */
	struct hm_sampler_slot _fsSamplers[HM_MAX_SAMPLERS];    /* ... and [[sampler(n)]] */
	arcturus_engine_texture *_fsTexPtr[HM_MAX_TEXTURES];
	arcturus_engine_sampler *_fsSampPtr[HM_MAX_SAMPLERS];
	unsigned _fsHighestTexture, _fsHighestSampler;
	ArcturusTexture *_vsTextures[HM_MAX_TEXTURES];         /* the vertex stage's, the same way */
	struct hm_sampler_slot _vsSamplers[HM_MAX_SAMPLERS];
	arcturus_engine_texture *_vsTexPtr[HM_MAX_TEXTURES];
	arcturus_engine_sampler *_vsSampPtr[HM_MAX_SAMPLERS];
	unsigned _vsHighestTexture, _vsHighestSampler;
	NSMutableArray *_scratch;                   /* the buffers -setVertexBytes:/-setFragmentBytes: made */
	MTLWinding _frontFacingWinding;             /* -setFrontFacingWinding:'s, also in _pass.winding for the draws */
	char _refused[160];                         /* a binding or state this encoder could not take: the next draw is failed by it */
	NSMutableIndexSet *_visibilityCounted;      /* the result words (offset / 8) a draw of this encoder has counted into */
	struct ca_paths_map _mask;                  /* CoreAnimation's path mask: each band's columns where it may not be 0 */
	BOOL _inPathDraw;                           /* -hakiosPathDraw: is drawing (its draw is not judged again) */
	BOOL _vsTexDirty;                           /* vertex textures/samplers need syncing to core before draw */
}
- (instancetype)initWithHakiosCommandBuffer:(ArcturusCommandBuffer *)commandBuffer pass:(const struct arcturus_engine_render_pass *)pass
			       colorTexture:(ArcturusTexture *)texture;
- (instancetype)initWithHakiosCommandBuffer:(ArcturusCommandBuffer *)commandBuffer pass:(const struct arcturus_engine_render_pass *)pass
			       colorTexture:(ArcturusTexture *)texture sub:(arcturus_engine_cb *)sub;
- (void)hakiosTakeResolves:(MTLRenderPassDescriptor *)descriptor;
- (void)hakiosDrawOnce:(MTLPrimitiveType)primitive vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count instanceCount:(NSUInteger)instances
	   indexBuffer:(id)indexBuffer indexType:(MTLIndexType)indexType indexOffset:(NSUInteger)indexOffset baseVertex:(NSInteger)baseVertex
	  baseInstance:(NSUInteger)baseInstance patch:(const struct arcturus_engine_patch_draw *)patch;
@end

/* ============================================================================================================
 * The device
 * ============================================================================================================ */

/* boot-arg metal_dump=refused (a diagnostic, beside metal_dump=FNV): the bitcode of each function in a pipeline the
 * compiler refused, into the log in hex, labelled, for the host's front end to take apart. What it prints is the
 * system's code: it stays in the log. metal_dump=refused:NAME[,NAME...] dumps those functions alone -- a process
 * refusing a dozen pipelines at once overruns the console ring, and a module with lines missing cannot be read back.
 * metal_dump=fn:NAME[,NAME...] dumps those functions when a pipeline is made of them though nothing was refused, with
 * the function constants they were specialised by: a pipeline that compiles and draws the wrong thing (VideoToolbox's
 * converter over the live wallpaper's frames) is read the same way. */
/* What a draw, dispatch or copy this device refuses does to its command buffer. Apple's driver validates nothing and runs
 * a frame whatever is wrong in it, so by default the refused piece of work is left out -- said, as every refusal is --
 * and the rest of the buffer runs: Resident Evil 4 has, every frame, one dispatch this does not serve yet, and failing
 * the buffer for it showed nothing at all. Boot-arg metal_strict ends the buffer in error instead, as the plug-in
 * always did: what to boot with to find the first refusal of a frame; and ARCTURUS_ENGINE_STRICT=1 in a process's
 * environment, read at each command buffer, for the tests whose refusals are checked by the buffer's error. */
static BOOL
hm_strict(void)
{
	static int strict = -1;
	const char *env = getenv("ARCTURUS_ENGINE_STRICT");

	if (env != NULL) {
		return strcmp(env, "1") == 0;
	}
	if (strict < 0) {
		char args[1024] = {0};
		size_t size = sizeof(args) - 1;

		strict = sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 && strstr(args, "metal_strict") != NULL;
	}
	return strict != 0;
}

/*
 * CoreAnimation's shaders, chosen (hakios): this image is the iPhone X's, whose QuartzCore carries no default.metallib
 * of its functions -- only default.pipelinelib, a library of pipelines precompiled for Apple's GPU. Its "functions"
 * file holds every pipeline's functions all the same, as AIR: 451 single-function metallibs, the four uber shaders
 * (fixed_vert_lph_gen, fixed_vert_lph_spc, fixed_frag_lph_cpf, fixed_frag_lph_cph) each already specialised for one
 * set of CoreAnimation's constants, and pipelines.desc names them: its section 1 the label of each (in the order of the
 * functions file, "com.apple.coreanimation.frag.A2Xghfc"), its section 7 each pipeline's label with the labels of its
 * two functions. The window server is handed a default.metallib of one variant of each uber shader (ca_metallib=,
 * the kernel's inject.c); here, when a pipeline is made of one of them, the variant its label names is the one
 * compiled -- by the function's own label, or by the pipeline's (draw label -> vertex and fragment labels).
 */
#define HM_CA_PIPELINELIB "/System/Library/Frameworks/QuartzCore.framework/default.pipelinelib"
static NSData *hm_ca_functions;                 /* the functions file, mapped */
static NSMutableDictionary *hm_ca_variants;     /* function label -> NSData of its module (the 0x0B17C0DE wrapper) */
static NSMutableDictionary *hm_ca_pipelines;    /* draw label -> @[vertex label, fragment label] */
static NSMutableDictionary *hm_ca_frag_vert;    /* fragment label -> the vertex label every pipeline of it has */

static NSData *
hm_ca_module(const uint8_t *lib, size_t size)
{
	uint64_t funcs, bc;
	uint32_t entry;

	/* the one function's bitcode: the bitcode section at +0x48 plus the function's OFFT, MDSZ long */
	if (size < 0x58 || memcmp(lib, "MTLB", 4) != 0) {
		return nil;
	}
	memcpy(&funcs, lib + 0x18, 8);
	memcpy(&bc, lib + 0x48, 8);
	if (funcs + 8 > size) {
		return nil;
	}
	memcpy(&entry, lib + funcs + 4, 4);
	for (uint64_t q = funcs + 8, end = funcs + 4 + entry, offt = ~0ull, mdsz = 0; q + 6 <= end && q + 6 <= size;) {
		uint16_t len;

		if (memcmp(lib + q, "ENDT", 4) == 0) {
			break;
		}
		memcpy(&len, lib + q + 4, 2);
		if (memcmp(lib + q, "OFFT", 4) == 0 && len == 24 && q + 6 + 24 <= size) {
			memcpy(&offt, lib + q + 6 + 16, 8);
		} else if (memcmp(lib + q, "MDSZ", 4) == 0 && len == 8 && q + 6 + 8 <= size) {
			memcpy(&mdsz, lib + q + 6, 8);
		}
		q += 6 + len;
		if ((offt != ~0ull && mdsz != 0) && bc + offt + mdsz <= size) {
			return [NSData dataWithBytes:lib + bc + offt length:(NSUInteger)mdsz];
		}
	}
	return nil;
}

static void
hm_ca_load(void)
{
	static dispatch_once_t once;

	dispatch_once(&once, ^{
		NSData *desc = [NSData dataWithContentsOfFile:@HM_CA_PIPELINELIB "/pipelines.desc"];
		const uint8_t *d = [desc bytes], *f;
		size_t dn = [desc length], fn, at = 0;
		uint32_t sections, off[16], n;
		NSMutableArray *labels = [NSMutableArray array];

		hm_ca_functions = [[NSData alloc] initWithContentsOfFile:@HM_CA_PIPELINELIB "/functions"
								 options:NSDataReadingMappedIfSafe error:NULL];
		hm_ca_variants = [[NSMutableDictionary alloc] init];
		hm_ca_pipelines = [[NSMutableDictionary alloc] init];
		hm_ca_frag_vert = [[NSMutableDictionary alloc] init];
		if (desc == nil || hm_ca_functions == nil || dn < 8) {
			hm_print("CoreAnimation's pipeline library is not at " HM_CA_PIPELINELIB ": no variants to choose from\n");
			return;
		}
		memcpy(&sections, d, 4);
		if (sections > 16 || 4 + 4 * sections > dn) {
			return;
		}
		memcpy(off, d + 4, 4 * sections);
		/* section 1: the functions' labels, in the order of the functions file */
		if (sections > 7 && off[1] + 4 <= dn) {
			memcpy(&n, d + off[1], 4);
			for (uint32_t i = 0; i < n && off[1] + 8 + 4 * i <= dn; i++) {
				uint32_t r;

				memcpy(&r, d + off[1] + 4 + 4 * i, 4);
				if (off[1] + r + 16 < dn) {
					const char *label = (const char *)d + off[1] + r + 16;

					[labels addObject:[NSString stringWithUTF8String:strnlen(label, dn - off[1] - r - 16) < 200 ? label : ""]];
				}
			}
		}
		/* the functions file: the metallibs one after the other, in that order */
		f = [hm_ca_functions bytes];
		fn = [hm_ca_functions length];
		for (NSUInteger i = 0; i < [labels count]; i++) {
			const uint8_t *m = at < fn ? memmem(f + at, fn - at, "MTLB", 4) : NULL;
			uint64_t total;
			NSData *module;

			if (m == NULL || (size_t)(m - f) + 0x18 > fn) {
				break;
			}
			memcpy(&total, m + 0x10, 8);
			if ((size_t)(m - f) + total > fn) {
				break;
			}
			if ((module = hm_ca_module(m, (size_t)total)) != nil) {
				hm_ca_variants[labels[i]] = module;
			}
			at = (size_t)(m - f) + (size_t)total;
		}
		/* section 7: each pipeline's label with its functions' (draw, vert, frag), as strings in its entry */
		if (sections > 8 && off[7] + 4 <= dn) {
			memcpy(&n, d + off[7], 4);
			for (uint32_t i = 0; i < n && off[7] + 8 + 4 * i <= dn; i++) {
				uint32_t r, next = i + 1 < n ? 0 : off[8] - off[7];
				NSString *draw = nil, *vert = nil, *frag = nil;

				memcpy(&r, d + off[7] + 4 + 4 * i, 4);
				if (i + 1 < n) {
					memcpy(&next, d + off[7] + 4 + 4 * (i + 1), 4);
				}
				for (uint32_t q = r; q + 24 < next && off[7] + q + 24 < dn; q++) {
					const char *s = (const char *)d + off[7] + q;

					if (strncmp(s, "com.apple.coreanimation.", 24) != 0) {
						continue;
					}
					NSString *label = [NSString stringWithUTF8String:s];
					if ([label hasPrefix:@"com.apple.coreanimation.draw."]) draw = label;
					else if ([label hasPrefix:@"com.apple.coreanimation.vert."]) vert = label;
					else if ([label hasPrefix:@"com.apple.coreanimation.frag."]) frag = label;
					q += (uint32_t)strlen(s);
				}
				if (draw != nil && vert != nil) {
					hm_ca_pipelines[draw] = frag != nil ? @[vert, frag] : @[vert];
					if (frag != nil) hm_ca_frag_vert[frag] = vert;
				}
			}
		}
		hm_print("CoreAnimation's shaders: %lu labelled variants of its uber shaders, %lu pipelines (" HM_CA_PIPELINELIB ")\n",
			 (unsigned long)[hm_ca_variants count], (unsigned long)[hm_ca_pipelines count]);
	});
}

/*
 * The nearest variant to a fragment function the library does not have. CoreAnimation makes pipelines at run time that no
 * precompiled one is: TimgA2S1Xhf_Ixrg (an opaque image, for a compositing filter, the default wallpaper's head) or
 * TimgBdsoA2Xhfn_Isrc (darkenSourceOver, the status bar's legibility gradient). Compiled from the one variant the window server's
 * library holds, those drew something else altogether: the head nothing, the gradient solid white (4 November).
 * A label is T(what is sampled) B(the blend) A(the varyings) S(a second sampler) X(flags)_(the inputs): what is sampled, the blend
 * and the varyings must be the same, or it is another program. Then the fewest inputs changed, and a flag left out (a feature the
 * program did not ask for is not fed) before a flag added. What the letters mean is read from the labels, not from a document.
 */
static NSString *
hm_ca_nearest(NSString *frag)
{
	static NSMutableDictionary *told;
	static NSRegularExpression *form;
	static NSString *const prefix = @"com.apple.coreanimation.frag.";
	NSString *best = nil;
	NSInteger bestCost = NSIntegerMax;

	if (![frag hasPrefix:prefix]) {
		return nil;
	}
	static dispatch_once_t once;

	dispatch_once(&once, ^{
		form = [[NSRegularExpression alloc] initWithPattern:@"^(T[a-z0-9]{3})?(B[a-z]{3})?(D[a-z]{2})?(A[0-9])(S[0-9])?(L[a-z]{2})?X([a-z]*)((?:_[A-Za-z0-9]+)*)$"
							    options:0 error:NULL];
		told = [[NSMutableDictionary alloc] init];
	});
	NSString *(^part)(NSTextCheckingResult *, NSUInteger, NSString *) = ^NSString *(NSTextCheckingResult *m, NSUInteger i, NSString *of) {
		NSRange r = [m rangeAtIndex:i];

		return r.location == NSNotFound ? @"" : [of substringWithRange:r];
	};
	NSString *want = [frag substringFromIndex:[prefix length]];
	NSTextCheckingResult *w = [form firstMatchInString:want options:0 range:NSMakeRange(0, [want length])];

	if (w == nil) {
		return nil;
	}
	for (NSString *candidate in hm_ca_frag_vert) {
		if (![candidate hasPrefix:prefix] || hm_ca_variants[candidate] == nil) {
			continue;
		}
		NSString *have = [candidate substringFromIndex:[prefix length]];
		NSTextCheckingResult *h = [form firstMatchInString:have options:0 range:NSMakeRange(0, [have length])];
		BOOL same = h != nil;
		NSInteger cost = 0;

		for (NSUInteger i = 1; same && i <= 6; i++) {
			same = [part(w, i, want) isEqualToString:part(h, i, have)];
		}
		if (!same) {
			continue;
		}
		NSString *wantFlags = part(w, 7, want), *haveFlags = part(h, 7, have);
		NSArray *wantIn = [part(w, 8, want) componentsSeparatedByString:@"_"], *haveIn = [part(h, 8, have) componentsSeparatedByString:@"_"];

		if ([wantIn count] != [haveIn count]) {
			continue;
		}
		for (NSUInteger i = 0; i < [wantIn count]; i++) {
			/* (an input that does more than was asked for last: IsrcN3Oc3mtc4 is a colour matrix, not a plain sample) */
			cost += [wantIn[i] isEqualToString:haveIn[i]] ? 0 : 100 + labs((long)[haveIn[i] length] - (long)[wantIn[i] length]);
		}
		for (NSUInteger i = 0; i < [wantFlags length]; i++) {
			cost += [haveFlags rangeOfString:[wantFlags substringWithRange:NSMakeRange(i, 1)]].location == NSNotFound ? 3 : 0;
		}
		for (NSUInteger i = 0; i < [haveFlags length]; i++) {
			cost += [wantFlags rangeOfString:[haveFlags substringWithRange:NSMakeRange(i, 1)]].location == NSNotFound ? 10 : 0;
		}
		if (cost < bestCost || (cost == bestCost && [candidate compare:best] == NSOrderedAscending)) {
			best = candidate;
			bestCost = cost;
		}
	}
	@synchronized (told) {
		if (told[frag] == nil) {
			told[frag] = @YES;
			hm_print("CoreAnimation's %s is not in the library: %s stands in for it\n", [want UTF8String],
				 best != nil ? [[best substringFromIndex:[prefix length]] UTF8String] : "nothing of the same kind");
		}
	}
	return best;
}

/* The module to compile for FUNCTION (of the pipeline labelled PIPELINE, vertex stage or not): its variant when
 * CoreAnimation's labels name one, else what the function itself has. */
static NSData *
hm_bitcode_for(id function, NSString *pipeline, BOOL vertex)
{
	static unsigned said;
	NSString *name = [function respondsToSelector:@selector(name)] ? [function name] : nil, *label = nil, *chosen = nil;
	NSData *own = ((NSData *(*)(id, SEL))objc_msgSend)(function, sel_getUid("bitcodeData")), *variant = nil;

	if (name != nil && [name hasPrefix:@"edr_scale_"]) {
		/* the stand-in at compile time too: the window server gets edr_scale by a road the library hooks do not see,
		 * and the later CoreAnimation's reads buffers iOS 16.5's never binds (see hm_stand_ins) */
		static NSData *copies[2];
		static dispatch_once_t once;
		const int lpf = [name hasSuffix:@"_lpf"];

		dispatch_once(&once, ^{
			id<MTLDevice> device = [function respondsToSelector:@selector(device)] ? [function device] : nil;

			if (device == nil) device = MTLCreateSystemDefaultDevice();   /* (the function's own answered nil) */
			NSError *e = nil;
			id lib = [device newLibraryWithURL:[NSURL fileURLWithPath:@HM_IMAGE_ROOT "/share/ca-share/QuartzCore-default.metallib"]
						     error:&e];
			hm_print("inplace_copy for edr_scale: device %s, library %s%s\n", device ? "yes" : "nil", lib ? "opened" : "not opened: ",
				 lib ? "" : [[e description] UTF8String]);
			for (int i = 0; i < 2 && lib != nil; i++) {
				id f = [lib newFunctionWithName:i ? @"inplace_copy_lpf" : @"inplace_copy_lph"];

				if (f != nil && [f respondsToSelector:sel_getUid("bitcodeData")]) {
					copies[i] = [((NSData *(*)(id, SEL))objc_msgSend)(f, sel_getUid("bitcodeData")) retain];
				}
				[f release];
			}
			[lib release];
		});
		static unsigned told;
		if (told++ < 3 || (told & (told - 1)) == 0) {
			hm_print("CoreAnimation's %s: %s (%u times)\n", [name UTF8String], copies[lpf] != nil ?
				 "compiled as inplace_copy, the source as it is" : "no inplace_copy to stand in, its own module", told);
		}
		if (copies[lpf] != nil) {
			return copies[lpf];
		}
		return own;
	}
	if (name == nil || ![name hasPrefix:@"fixed_"]) {
		return own;
	}
	hm_ca_load();
	if ([function respondsToSelector:@selector(label)]) {
		label = [function label];
	}
	if (label != nil && (variant = hm_ca_variants[label]) != nil) {
		chosen = label;
	} else if (pipeline != nil && hm_ca_pipelines[pipeline] != nil) {
		NSArray *pair = hm_ca_pipelines[pipeline];

		chosen = vertex ? pair[0] : ([pair count] > 1 ? pair[1] : nil);
		variant = chosen != nil ? hm_ca_variants[chosen] : nil;
	} else if (pipeline != nil && [pipeline hasPrefix:@"com.apple.coreanimation.draw."]) {
		/* a pipeline CoreAnimation makes at run time, which the library does not name: its fragment function is the
		 * spec after the first '_' (so in all 986 the library names) and its vertex one the one every pipeline of that
		 * fragment function has (one each, in all 444) -- picked apart, a pipeline got the wrong vertex variant and
		 * the link refused it ("reads varying slot 33, which the vertex stage does not write"), and CoreAnimation
		 * aborted the window server */
		NSString *spec = [pipeline substringFromIndex:[@"com.apple.coreanimation.draw." length]];
		NSRange under = [spec rangeOfString:@"_"];
		NSString *frag = under.location != NSNotFound ?
			[@"com.apple.coreanimation.frag." stringByAppendingString:[spec substringFromIndex:NSMaxRange(under)]] : nil;

		if (frag != nil && hm_ca_variants[frag] == nil) {
			frag = hm_ca_nearest(frag);
		}
		chosen = frag == nil ? nil : (vertex ? hm_ca_frag_vert[frag] : frag);
		variant = chosen != nil ? hm_ca_variants[chosen] : nil;
	}
	if (variant == nil || said++ < 40) {
		hm_print("CoreAnimation's %s (label %s, pipeline %s): %s%s\n", [name UTF8String], label ? [label UTF8String] : "none",
			 pipeline ? [pipeline UTF8String] : "none", variant ? "the variant " : "no variant: its own module",
			 variant ? [chosen UTF8String] : "");
	}
	return variant != nil ? variant : own;
}

static void
hm_dump_function(const char *label, id function, const char *key, const arcturus_engine_constant *constants, unsigned count)
{
	char args[1024] = {0};
	size_t size = sizeof(args) - 1;
	const char *at;

	if (function == nil || sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0 || (at = strstr(args, key)) == NULL ||
	    ![function respondsToSelector:sel_getUid("bitcodeData")]) {
		return;
	}
	at += strlen(key);
	if (*at == ':') {
		const char *name = [[function name] UTF8String];
		bool listed = false;

		for (const char *p = at + 1; name != NULL && *p != '\0' && *p != ' ' && !listed; p += strcspn(p, ", ") + (p[strcspn(p, ", ")] == ',')) {
			size_t len = strcspn(p, ", ");

			listed = strlen(name) == len && strncmp(p, name, len) == 0;
		}
		if (!listed) {
			return;
		}
	}
	NSData *air = hm_bitcode_for(function, nil, NO);
	const uint8_t *b = (const uint8_t *)[air bytes];

	for (NSUInteger o = 0; o < [air length]; o += 64) {
		char line[160];
		size_t n = 0;

		for (NSUInteger i = o; i < o + 64 && i < [air length]; i++) n += (size_t)snprintf(line + n, sizeof(line) - n, "%02x", b[i]);
		hm_print("dump refused-%s %s %06lx %s\n", label, [[function name] UTF8String], (unsigned long)o, line);
	}
	for (unsigned i = 0; i < count; i++) {
		hm_print("dump constant-%s %s %u %#llx\n", label, [[function name] UTF8String], constants[i].index,
			 (unsigned long long)constants[i].bits);
	}
}

/* boot-arg metal_air_dump=1: BYTES (a module of LENGTH) as "airdump: FNV LENGTH OFFSET HEX" lines of 400 bytes, which
 * tools/airdump.py puts together again on the host -- for a module no metallib holds (a linked stitched function) */
static void
hm_air_dump_bytes(const uint8_t *bytes, size_t length)
{
	static int dump = -1;
	uint64_t fnv = 0xcbf29ce484222325ull;

	if (dump < 0) {
		char args[1024] = "";
		size_t size = sizeof(args) - 1;

		dump = sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 && strstr(args, "metal_air_dump=1") != NULL;
	}
	if (!dump || bytes == NULL) {
		return;
	}
	for (size_t i = 0; i < length; i++) {
		fnv = (fnv ^ bytes[i]) * 0x100000001b3ull;
	}
	for (size_t off = 0; off < length; off += 400) {
		char hex[801];
		const size_t end = MIN(length, off + 400);

		for (size_t i = off; i < end; i++) {
			snprintf(hex + 2 * (i - off), 3, "%02x", bytes[i]);
		}
		hm_print("airdump: %016llx %lu %lu %s\n", (unsigned long long)fnv, (unsigned long)length, (unsigned long)off, hex);
	}
}

static void
hm_dump_refused(const char *label, id function)
{
	hm_dump_function(label, function, "metal_dump=refused", NULL, 0);
}

#include "indirect_commands.h"

/* The callbacks retain the observer, never the Metal device. Teardown synchronises
 * with a callback before closing the GPU. Already queued callbacks then see NULL. */
@interface ArcturusTrim : NSObject {
@public
	bool pauseTextures;                        /* only under hm_memoryless_lock */
@private
	arcturus_engine_device *_device;
	dispatch_source_t _pressure;
	id _tokens[3];
	struct hm_trim_state _state;
}
- (instancetype)initWithGPU:(arcturus_engine_device *)device;
- (void)invalidate;
@end

static uint64_t hm_memoryless_pause(ArcturusTrim *owner, bool pause);
static bool hm_trim_enabled;

static long long
hm_trim_footprint(void)
{
	task_vm_info_data_t info;
	mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
	if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &n) != KERN_SUCCESS ||
	    n < TASK_VM_INFO_REV1_COUNT) return -1;
	return (long long)(info.phys_footprint >> 10);
}

@implementation ArcturusTrim
- (void)event:(enum hm_trim_event)event
{
	@synchronized (self) {
		if (!_device) return;
		if (event == HM_TRIM_PRESSURE) {
			const unsigned long data = dispatch_source_get_data(_pressure);
			if (!(data & (DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL))) {
				if (!(data & DISPATCH_MEMORYPRESSURE_NORMAL)) return;
				event = HM_TRIM_NORMAL;
			}
		}
		static const char *names[] = { "warning", "pressure", "normal", "background", "foreground" };
		const bool paused = hm_trim_pause(&_state, event);
		const bool reclaim = event != HM_TRIM_NORMAL && event != HM_TRIM_FOREGROUND;
		struct arcturus_engine_trim dropped = { 0 };
		uint64_t textures = 0;
		const long long before = hm_trim_footprint();
		if (reclaim) {
			/* Keep the texture releases from just moving their buffers to the BO pool. */
			dropped = arcturus_engine_device_trim(_device, 1);
			textures = hm_memoryless_pause(self, true);
		}
		if (!paused) {
			hm_memoryless_pause(self, false);
			arcturus_engine_device_trim(_device, 0);
		}
		hm_print("metal-trim: reason=%s paused=%d bo_KiB=%llu texture_est_KiB=%llu stages=%u kernels=%u "
		    "footprint_KiB=%lld->%lld\n", names[event], paused, (unsigned long long)(dropped.pool_bytes >> 10),
		    (unsigned long long)(textures >> 10), dropped.stages, dropped.kernels, before, hm_trim_footprint());
	}
}

- (instancetype)initWithGPU:(arcturus_engine_device *)device
{
	self = [super init];
	if (!self) return nil;
	_device = device;
	ArcturusTrim *target = self;
	_pressure = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0,
	    DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL | DISPATCH_MEMORYPRESSURE_NORMAL,
	    dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
	if (_pressure) {
		dispatch_source_set_event_handler(_pressure, ^{ [target event:HM_TRIM_PRESSURE]; });
		dispatch_resume(_pressure);
	}
	/* No UIKit dependency in backboardd or other services. In apps observe the
	 * process-wide notifications, not the state of just one scene. */
	static const char *symbols[] = { "UIApplicationDidEnterBackgroundNotification",
	    "UIApplicationWillEnterForegroundNotification", "UIApplicationDidReceiveMemoryWarningNotification" };
	static const enum hm_trim_event events[] = { HM_TRIM_BACKGROUND, HM_TRIM_FOREGROUND, HM_TRIM_WARNING };
	unsigned installed = 0;
	for (unsigned i = 0; i < 3; i++) {
		NSString **name = dlsym(RTLD_DEFAULT, symbols[i]);
		if (!name || !*name) continue;
		const enum hm_trim_event event = events[i];
		_tokens[i] = [[[NSNotificationCenter defaultCenter] addObserverForName:*name object:nil queue:nil
		    usingBlock:^(__unused NSNotification *note) { [target event:event]; }] retain];
		if (_tokens[i]) installed++;
	}
	hm_print("metal-trim: armed pressure=%d app_observers=%u\n", _pressure != NULL, installed);
	return self;
}

- (void)invalidate
{
	@synchronized (self) {
		_device = NULL;
		hm_memoryless_pause(self, true);
	}
	if (_pressure) {
		dispatch_source_cancel(_pressure);
		dispatch_release(_pressure);
	}
	for (unsigned i = 0; i < 3; i++) {
		if (_tokens[i]) {
			[[NSNotificationCenter defaultCenter] removeObserver:_tokens[i]];
			[_tokens[i] release];
		}
	}
}
@end

@interface ArcturusBinaryArchive : NSObject <MTLBinaryArchive> {
@package
	ArcturusDevice *_device;
	arcturus_engine_archive *_records;
}
@end

static BOOL
hm_archive_error(NSError **error, MTLBinaryArchiveError code, NSString *why)
{
	if (error) *error = [NSError errorWithDomain:MTLBinaryArchiveDomain code:code
	                                    userInfo:@{NSLocalizedDescriptionKey: why}];
	return NO;
}

static const char *
hm_archive_path(NSURL *url)
{
	return [url isFileURL] && ![url hasDirectoryPath] ? [url fileSystemRepresentation] : NULL;
}

/* Only a descriptor's archives participate. In particular, a hot entry in
 * the process cache cannot satisfy FailOnBinaryArchiveMiss. */
static arcturus_engine_archive *
hm_archive_records(id archive, ArcturusDevice *device)
{
	if (![archive isKindOfClass:[ArcturusBinaryArchive class]]) return NULL;
	ArcturusBinaryArchive *a = archive;
	return a->_device == device ? a->_records : NULL;
}

static bool
hm_archive_links(MTLLinkedFunctions *links)
{
	return [[links functions] count] || [[links binaryFunctions] count] || [[links groups] count] ||
	       ([links respondsToSelector:@selector(privateFunctions)] && [[links privateFunctions] count]);
}

@implementation ArcturusDevice

/* Declared at +load because Metal loads this bundle and is therefore already in the process; -initWithAcceleratorPort:
 * declares it again for a process that loaded the bundle by hand before asking Metal anything. */
static void
hm_ensure_spi(Class cls)
{
	hm_adopt(cls, objc_getProtocol("MTLDeviceSPI"), "MTLDeviceSPI");
}

+ (void)load
{
	hm_ensure_spi(self);
}

HM_REFUSES_OUT_LOUD

/* An argument encoder for buffer INDEX of FUNCTION, from what the function's AIR says the set holds; nil, said, when it has
 * no set there or the front end refused it. */
static id
hm_function_argument_encoder(id function, NSUInteger index)
{
	NSData *air = hm_bitcode_for(function, nil, NO);
	NSString *name = [(id<MTLFunction>)function name];
	unsigned *ids, *offsets;
	int n;

	n = air != nil ? arcturus_engine_argument_buffer_layout([air bytes], [air length], (unsigned)index, NULL, NULL, 0) : -1;
	if (n <= 0) {
		hm_print("refused: an argument encoder for buffer %lu of %s: %s; it returns nil\n", (unsigned long)index,
			 name != nil ? [name UTF8String] : "a function", air != nil ? arcturus_engine_error() : "no bitcodeData");
		return nil;
	}
	ids = calloc((size_t)n, sizeof(unsigned));
	offsets = calloc((size_t)n, sizeof(unsigned));
	{
		const int filled = arcturus_engine_argument_buffer_layout([air bytes], [air length], (unsigned)index, ids, offsets, (unsigned)n);

		if (filled != n) {
			hm_print("refused: an argument encoder for buffer %lu of %s: its layout read %d members, then %d: %s; it returns nil\n",
				 (unsigned long)index, name != nil ? [name UTF8String] : "a function", n, filled, filled < 0 ? arcturus_engine_error() : "");
			free(ids);
			free(offsets);
			return nil;
		}
	}
	id encoder = [[ArcturusArgumentEncoder alloc] initWithDevice:[(id<MTLFunction>)function device] ids:ids offsets:offsets
								     count:(NSUInteger)n];
	char source[96];

	snprintf(source, sizeof(source), "buffer %lu of %s", (unsigned long)index, name != nil ? [name UTF8String] : "a function");
	[encoder hakiosSetSource:source];
	free(ids);
	free(offsets);
	return encoder;
}

/*
 * MTLFunction's -newArgumentEncoderWithBufferIndex: (and its reflection: form), for functions of this device. Metal's
 * own builds the encoder from the reflection Apple's GPU compiler writes beside a function; no function here has any,
 * so for every index it asserts "bufferIndex 0 does not identify an argument buffer" and aborts the process -- which
 * is how Resident Evil 4 ended, before its first frame. The class's two methods are wrapped once: a function whose
 * device is this one gets an encoder laid out by the metadata, any other the original's answer.
 */
static void
hm_functions_encode_from_metadata(void)
{
	static dispatch_once_t once;

	dispatch_once(&once, ^{
		Class c = objc_getClass("_MTLFunction");
		SEL plain = sel_getUid("newArgumentEncoderWithBufferIndex:");
		SEL reflected = sel_getUid("newArgumentEncoderWithBufferIndex:reflection:");
		Method m;

		if (c == Nil) {
			hm_print("no _MTLFunction class: argument encoders from functions stay Metal's own\n");
			return;
		}
		if ((m = class_getInstanceMethod(c, plain)) != NULL) {
			id (*original)(id, SEL, NSUInteger) = (id (*)(id, SEL, NSUInteger))method_getImplementation(m);
			method_setImplementation(m, imp_implementationWithBlock(^id(id self, NSUInteger index) {
				if (![[(id<MTLFunction>)self device] isKindOfClass:[ArcturusDevice class]]) return original(self, plain, index);
				return hm_function_argument_encoder(self, index);
			}));
		}
		if ((m = class_getInstanceMethod(c, reflected)) != NULL) {
			id (*original)(id, SEL, NSUInteger, id *) = (id (*)(id, SEL, NSUInteger, id *))method_getImplementation(m);
			method_setImplementation(m, imp_implementationWithBlock(^id(id self, NSUInteger index, id *reflection) {
				if (![[(id<MTLFunction>)self device] isKindOfClass:[ArcturusDevice class]]) {
					return original(self, reflected, index, reflection);
				}
				if (reflection != NULL) *reflection = nil;   /* no reflection here: the encoder is the whole answer */
				return hm_function_argument_encoder(self, index);
			}));
		}
	});
}

/*
 * Functions CoreAnimation of iOS 16.5 asks its library for that the library given it (QuartzCore-default.metallib:
 * this image's uber shaders and a later CoreAnimation's other functions) does not have under that name, each answered
 * with the nearest one it has: luma_boost (a picture's luminance raised) by inplace_copy, the picture as it is -- both
 * read only the source at texture 3 beside std_vert1 (Metal's reflection on a Mac); edr_scale, tried first, reads
 * buffers 5 and 7 that CoreAnimation binds for neither, and its draws were refused. A function asked for that the
 * library has is never touched. (hakios)
 */
static const char *const hm_stand_ins[][3] = {
	/* asked for, given instead, "always" when the library's own is the wrong one (not just missing) */
	{ "luma_boost_lph", "inplace_copy_lph", "" },
	{ "luma_boost_lpf", "inplace_copy_lpf", "" },
	/* the later CoreAnimation's edr_scale reads buffers 5 and 7 and texture 9; iOS 16.5's binds three fragment
	 * buffers and its source at 3, and 3 259 of its draws were refused in one run (logs/163451-run.log) */
	{ "edr_scale_lph", "inplace_copy_lph", "always" },
	{ "edr_scale_lpf", "inplace_copy_lpf", "always" },
};
static id (*hm_orig_fn_name)(id, SEL, NSString *);
static id (*hm_orig_fn_constants)(id, SEL, NSString *, MTLFunctionConstantValues *, NSError **);

static NSString *
hm_stand_in(NSString *name, BOOL found)
{
	for (size_t i = 0; name != nil && i < sizeof(hm_stand_ins) / sizeof(hm_stand_ins[0]); i++) {
		if (strcmp([name UTF8String], hm_stand_ins[i][0]) == 0 && (!found || hm_stand_ins[i][2][0] != 0)) {
			return [NSString stringWithUTF8String:hm_stand_ins[i][1]];
		}
	}
	return nil;
}

static id
hm_fn_name(id self, SEL sel, NSString *name)
{
	id f = hm_orig_fn_name(self, sel, name);
	NSString *other = hm_stand_in(name, f != nil);

	if (other != nil) {
		[f release];
		f = hm_orig_fn_name(self, sel, other);
	}
	if (other != nil && f != nil) {
		HM_ONCE("the library has no %s: %s stands in for it\n", [name UTF8String], [other UTF8String]);
	}
	return f;
}

static id
hm_fn_constants(id self, SEL sel, NSString *name, MTLFunctionConstantValues *values, NSError **error)
{
	id f = hm_orig_fn_constants(self, sel, name, values, error);
	NSString *other = hm_stand_in(name, f != nil);

	if (other != nil) {
		[f release];
		f = hm_orig_fn_constants(self, sel, other, values, error);
	}
	if (other != nil && f != nil) {
		if (error != NULL) *error = nil;
		HM_ONCE("the library has no %s: %s stands in for it (with constants)\n", [name UTF8String], [other UTF8String]);
	}
	return f;
}

static void
hm_library_stand_ins(void)
{
	static dispatch_once_t once;

	dispatch_once(&once, ^{
		Class library = NSClassFromString(@"_MTLLibrary");
		Method a = library ? class_getInstanceMethod(library, @selector(newFunctionWithName:)) : NULL;
		Method b = library ? class_getInstanceMethod(library, @selector(newFunctionWithName:constantValues:error:)) : NULL;

		if (a != NULL) hm_orig_fn_name = (id (*)(id, SEL, NSString *))method_setImplementation(a, (IMP)hm_fn_name);
		if (b != NULL) hm_orig_fn_constants = (id (*)(id, SEL, NSString *, MTLFunctionConstantValues *, NSError **))
			method_setImplementation(b, (IMP)hm_fn_constants);
	});
}

/*
 * (hakios) boot-arg ca_prof=US, the window server: every US microseconds every thread of the process is looked at
 * -- running or waiting -- and its stack taken (the program counter, the link register, the frame chain); every
 * CA_PROF_DUMP looks the most frequent stacks of each named thread go to the log as "ca-prof: THREAD N%: ...", with
 * the image and offset of each address. Where CoreAnimation's render loop waits on the Metal road is what this is for.
 */
#define CA_PROF_SLOTS   4096
#define CA_PROF_DUMP    400
#define CA_PROF_DEPTH   10
static unsigned ca_prof_us;
static struct {
	char name[32];
	uint64_t stack[CA_PROF_DEPTH];
	unsigned count;
} ca_prof_table[CA_PROF_SLOTS];

static int
ca_prof_order(const void *a, const void *b)
{
	const typeof(ca_prof_table[0]) *x = a, *y = b;
	int byname = strcmp(x->name, y->name);

	return byname != 0 ? byname : (int)y->count - (int)x->count;
}

static void *
ca_prof_main(__unused void *argument)
{
	unsigned looks = 0;
	thread_t self = mach_thread_self();

	for (;;) {
		thread_act_array_t threads;
		mach_msg_type_number_t n = 0;

		usleep(ca_prof_us);
		if (task_threads(mach_task_self(), &threads, &n) != KERN_SUCCESS) {
			continue;
		}
		looks++;
		for (mach_msg_type_number_t t = 0; t < n; t++) {
			thread_extended_info_data_t ext;
			mach_msg_type_number_t count = THREAD_EXTENDED_INFO_COUNT;
			arm_thread_state64_t state;
			mach_msg_type_number_t state_count = ARM_THREAD_STATE64_COUNT;
			uint64_t stack[CA_PROF_DEPTH] = { 0 }, hash = 0;

			if (threads[t] == self || thread_info(threads[t], THREAD_EXTENDED_INFO, (thread_info_t)&ext, &count) != KERN_SUCCESS ||
			    thread_suspend(threads[t]) != KERN_SUCCESS) {
				mach_port_deallocate(mach_task_self(), threads[t]);
				continue;
			}
			kern_return_t got = thread_get_state(threads[t], ARM_THREAD_STATE64, (thread_state_t)&state, &state_count);
			if (got == KERN_SUCCESS) {
				uint64_t sp = arm_thread_state64_get_sp(state), fp = arm_thread_state64_get_fp(state), top = 0;
				pthread_t pt = pthread_from_mach_thread_np(threads[t]);

				/* the frame chain is followed only within the thread's own stack (another thread's frame pointer
				 * read blindly faulted the window server: SIGSEGV, logs/155201-run.log) */
				if (pt != NULL) top = (uint64_t)(uintptr_t)pthread_get_stackaddr_np(pt);
				stack[0] = arm_thread_state64_get_pc(state);
				stack[1] = arm_thread_state64_get_lr(state);
				for (unsigned d = 2; d < CA_PROF_DEPTH && top != 0 && fp >= sp && fp + 16 <= top && (fp & 15) == 0; d++) {
					const uint64_t *record = (const uint64_t *)(uintptr_t)fp;

					stack[d] = record[1];
					if (record[0] <= fp) break;
					fp = record[0];
				}
			}
			thread_resume(threads[t]);
			mach_port_deallocate(mach_task_self(), threads[t]);
			if (got != KERN_SUCCESS) continue;
			for (unsigned d = 0; d < CA_PROF_DEPTH; d++) hash = (hash ^ stack[d]) * 0x9e3779b97f4a7c15ull;
			for (size_t c = 0; ext.pth_name[c] != 0; c++) hash = (hash ^ (uint8_t)ext.pth_name[c]) * 0x100000001b3ull;
			for (unsigned i = (unsigned)(hash >> 32) % CA_PROF_SLOTS, probes = 0; probes < CA_PROF_SLOTS; i = (i + 1) % CA_PROF_SLOTS, probes++) {
				if (ca_prof_table[i].count == 0 || (memcmp(ca_prof_table[i].stack, stack, sizeof(stack)) == 0 &&
				    strncmp(ca_prof_table[i].name, ext.pth_name, sizeof(ca_prof_table[i].name)) == 0)) {
					memcpy(ca_prof_table[i].stack, stack, sizeof(stack));
					strlcpy(ca_prof_table[i].name, ext.pth_name[0] ? ext.pth_name : "(unnamed)", sizeof(ca_prof_table[i].name));
					ca_prof_table[i].count++;
					break;
				}
			}
		}
		vm_deallocate(mach_task_self(), (vm_address_t)threads, n * sizeof(thread_t));
		if (looks < CA_PROF_DUMP) continue;
		qsort(ca_prof_table, CA_PROF_SLOTS, sizeof(ca_prof_table[0]), ca_prof_order);
		hm_print("ca-prof: %u looks at every thread\n", looks);
		for (unsigned i = 0, shown = 0; i < CA_PROF_SLOTS; i++) {
			char line[1400];
			int at;

			if (ca_prof_table[i].count == 0 || (i > 0 && strcmp(ca_prof_table[i].name, ca_prof_table[i - 1].name) == 0 && ++shown > 4)) continue;
			if (i == 0 || strcmp(ca_prof_table[i].name, ca_prof_table[i - 1].name) != 0) shown = 0;
			if (strstr(ca_prof_table[i].name, "render") == NULL && strstr(ca_prof_table[i].name, "coreanimation") == NULL &&
			    strstr(ca_prof_table[i].name, "hakios") == NULL && strcmp(ca_prof_table[i].name, "(unnamed)") != 0) continue;
			at = snprintf(line, sizeof(line), "ca-prof: %s %.0f%%:", ca_prof_table[i].name, 100.0 * ca_prof_table[i].count / looks);
			for (unsigned d = 0; d < CA_PROF_DEPTH && ca_prof_table[i].stack[d] != 0 && at < (int)sizeof(line) - 80; d++) {
				Dl_info where = { 0 };
				const char *image = "?", *slash;
				uint64_t offset = ca_prof_table[i].stack[d];

				if (dladdr((void *)(uintptr_t)offset, &where) != 0 && where.dli_fname != NULL) {
					image = (slash = strrchr(where.dli_fname, '/')) != NULL ? slash + 1 : where.dli_fname;
					offset -= (uint64_t)(uintptr_t)where.dli_fbase;
				}
				at += snprintf(line + at, sizeof(line) - (size_t)at, " %s+0x%llx(%s)", image, (unsigned long long)offset,
					       where.dli_sname != NULL ? where.dli_sname : "?");
			}
			hm_print("%s\n", line);
		}
		memset(ca_prof_table, 0, sizeof(ca_prof_table));
		looks = 0;
	}
	return NULL;
}

static void
ca_prof_start(void)
{
	static dispatch_once_t once;

	dispatch_once(&once, ^{
		char args[1024] = "";
		size_t size = sizeof(args) - 1;
		const char *at;
		pthread_t sampler;

		if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0 || (at = strstr(args, "ca_prof=")) == NULL) return;
		ca_prof_us = (unsigned)atoi(at + 8);
		if (ca_prof_us == 0) return;
		pthread_create(&sampler, NULL, ca_prof_main, NULL);
		hm_print("ca-prof: every thread looked at every %u us\n", ca_prof_us);
	});
}

/*
 * The processes shown the device besides the window server: those whose Metal was seen to work (a comma-separated
 * list). iconservicesagent draws iOS 26's icons with RenderBox (SwiftUI's renderer) and IconRendering's effects.
 * Without the device it draws them on the processor, and there half of Settings' rows come out EMPTY: the 56x56
 * pictures Preferences is handed (_SwiftUIProxyImage's _image) hold not one pixel with any alpha -- Wi-Fi,
 * Bluetooth, Battery, Camera and Control Center in one boot, the same five on every opening of Settings, with the
 * icon cache moved aside or the agent restarted. With the device (since the visible functions its custom effects
 * call are linked, and RenderBox's coverage draws are kept in raster order) every row has its icon and the home
 * screen's icons are whole, so it is shown the device by default.
 * Weather too: its animated skies are VFX's (Metal), and with no device the app ends at launch in VFX
 * (swift_getObjectType of the nil device); shown it, it opens and draws them.
 * Maps as well: VectorKit draws the whole map with Metal, and with no device the map stays empty.
 * The wallpapers: Astronomy (AegirPoster) and iOS 27's (MercuryPosterExtension, its Celosia scene) draw with Metal
 * and nothing else -- Astronomy ended at launch without it, iOS 27 stayed black but for the clock -- and PosterBoard
 * itself makes the home screen's preview with a CARenderer on the system device: with none it put a nil command
 * queue into the renderer's options and ended ("attempt to insert nil object", -[PBFHomeScreenPreviewImageBuilder
 * _imageForView:]), the gallery closing under the finger and Settings' current wallpapers grey.
 *
 * And WidgetRenderer (WidgetRenderer_Default), which draws the home screen's widgets: while an application is open its
 * widgets' pictures are let go of, and as the application closes they are drawn again -- on the processor that took
 * the whole of the close animation, the widgets' text missing until the home screen stood still (30.11, every close).
 * With the device the text is there from the first frames (with the static groups off: -[ArcturusCommandBuffer initWithHakiosQueue:]).
 *
 * And SBRendererService, SpringBoard's helper that renders a wallpaper to find its main colour (iOS 27). It renders
 * with the system device as PosterBoard does and aborted without one (12-28, once, in a boot whose GPU was off).
 */
#define HM_POSTERS      "PosterBoard,AegirPoster,MercuryPosterExtension,CollectionsPoster,EmojiPosterExtension,GradientPosterExtension,PhotosPosterProvider,ClockPosterExtension"
#define HM_SHOWN        "iconservicesagent,Weather,Maps," HM_POSTERS ",WidgetRenderer_Default,SBRendererService,SpringBoard,Spotlight,Preferences,faceunlockd,com.apple.WebKit.GPU,MediaRemoteUI,Games,Health,FitnessWidget,MobileCal,MobileSMS,MobileSafari,MobileMail,MobileNotes,MobileTimer,MobilePhone,Music,AppStore,Photos,Files,Calculator"

/* whether this process is the window server, the client the CoreAnimation-only parts of this plug-in were made for */
static bool
hm_window_server(void)
{
	static int is = -1;

	if (is < 0) {
		const char *name = getprogname();

		is = name != NULL && strcmp(name, "backboardd") == 0;
	}
	return is != 0;
}

/* whether NAME is one of the comma-separated words of LIST (ending at space or NUL) */
static bool
hm_listed(const char *list, const char *name)
{
	size_t length = strlen(name), word;

	for (const char *at = list; at != NULL && *at != 0 && *at != ' '; at += word + (at[word] == ',')) {
		word = strcspn(at, ", ");
		if (word == length && strncmp(at, name, length) == 0) {
			return true;
		}
	}
	return false;
}

/* Whether this process is a user-installed app bundle (excluding .appex extensions). */
static bool
hm_owner_app(void)
{
	char path[1024];
	uint32_t size = sizeof(path);

	return _NSGetExecutablePath(path, &size) == 0 && strstr(path, "/containers/Bundle/Application/") != NULL &&
	       strstr(path, ".appex/") == NULL;
}

/* whether the process NAME is shown the device: window server, HM_SHOWN, boot-arg metal_procs=/arcturus_procs=,
 * installed app bundles (metal_apps=0 to disable), or every process with metal_all=1. metal_not= overrides (except backboardd). */
static bool
hm_shown(const char *name)
{
	char args[1024] = "";
	size_t size = sizeof(args) - 1;
	const char *at;

	if (name == NULL) {
		return false;
	}
	if (strcmp(name, "backboardd") == 0) {
		return true;
	}
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0) {
		args[0] = 0;
	}
	if ((at = strstr(args, "metal_not=")) != NULL && hm_listed(at + 10, name)) {
		return false;
	}
	if ((at = strstr(args, "arcturus_not=")) != NULL && hm_listed(at + 13, name)) {
		return false;
	}
	if (hm_camera_requested(arcturus_engine_chip_known(0x06050002u), name, args)) {
		const char *manual;
		size_t length;
		hm_device_option(args, "metal_camera", &manual, &length);
		HM_ONCE("metal-camera: cameracaptured admitted by %s\n", manual ? "metal_camera=1" : "K40 cam=5");
		return true;
	}
	if (strstr(args, "metal_all=1") != NULL || strstr(args, "arcturus_all=1") != NULL || hm_listed(HM_SHOWN, name)) {
		return true;
	}
	if ((at = strstr(args, "metal_procs=")) != NULL && hm_listed(at + 12, name)) {
		return true;
	}
	if ((at = strstr(args, "arcturus_procs=")) != NULL && hm_listed(at + 15, name)) {
		return true;
	}
	return strstr(args, "metal_apps=0") == NULL && strstr(args, "arcturus_apps=0") == NULL && hm_owner_app();
}

static bool
hm_boot_arg_value(const char *what, char *out, size_t outCap)
{
	char args[1024] = "";
	size_t size = sizeof(args) - 1;
	const char *at = NULL;
	size_t prefixLen = 0;

	/* The test program alone (validation/arc-fetch): ARC_ARGS in its environment goes before the boot's arguments, so
	 * that one boot tries a row of settings, each in a process of its own. */
	const char *name = getprogname();
	const char *own = name != NULL && strcmp(name, "ArcFetch") == 0 ? getenv("ARC_ARGS") : NULL;
	if (own != NULL && strlen(own) < sizeof(args) && strstr(own, what) != NULL) {
		strlcpy(args, own, sizeof(args));
	} else if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0) {
		return false;
	}
	if ((at = strstr(args, what)) != NULL) {
		prefixLen = strlen(what);
	} else if (strncmp(what, "metal_", 6) == 0) {
		char alt[96];
		snprintf(alt, sizeof(alt), "arcturus_%s", what + 6);
		if ((at = strstr(args, alt)) != NULL) {
			prefixLen = strlen(alt);
		}
	}
	if (at == NULL) {
		return false;
	}
	if (out != NULL && outCap > 0) {
		const char *v = at + prefixLen;
		size_t n = strcspn(v, " \t\r\n");
		if (n >= outCap) n = outCap - 1;
		memcpy(out, v, n);
		out[n] = '\0';
	}
	return true;
}

// The process must be named explicitly. Reserve a bounded number of
// single-line writes across its command queues, without a GPU round trip.
static struct {
	unsigned width, height, draws, minUs, limit, spec, summary, cost, colour;
	double after;
} hm_passlog;
static unsigned hm_passlog_written;

static unsigned
hm_passlog_number(const char *arg, unsigned fallback, unsigned max)
{
	char val[24], *end;
	if (!hm_boot_arg_value(arg, val, sizeof(val)) || !val[0] || strlen(val) >= sizeof(val) - 1)
		return fallback;
	unsigned long n = strtoul(val, &end, 10);
	return !*end && n <= max ? (unsigned)n : fallback;
}

static BOOL
hm_passlog_active(void)
{
	static dispatch_once_t once;
	dispatch_once(&once, ^{
		char list[256], size[32], tail;
		const char *name = getprogname();
		if (!name || !hm_boot_arg_value("metal_passlog=", list, sizeof(list)) ||
		    strlen(list) >= sizeof(list) - 1 || !hm_listed(list, name)) return;
		if (hm_boot_arg_value("metal_passlog_size=", size, sizeof(size)) &&
		    (strlen(size) >= sizeof(size) - 1 || sscanf(size, "%ux%u%c", &hm_passlog.width, &hm_passlog.height, &tail) != 2 ||
		     !hm_passlog.width || !hm_passlog.height)) return;
		hm_passlog.draws = hm_passlog_number("metal_passlog_draws=", 0, 65535);
		hm_passlog.minUs = hm_passlog_number("metal_passlog_ms=", 15, 5000) * 1000;
		hm_passlog.summary = hm_passlog_number("metal_passlog_summary=", 0, 1);
		hm_passlog.cost = hm_passlog_number("metal_passlog_cost=", 0, 1);
		hm_passlog.spec = hm_passlog_number("metal_passlog_spec=", 0, 1);
		hm_passlog.colour = hm_passlog_number("metal_passlog_colour=", 0, 1);
		if (hm_passlog.colour && (hm_passlog.summary || hm_passlog.cost)) return;
		if (hm_passlog.summary && (hm_passlog.width || hm_passlog.draws || hm_passlog.spec || hm_passlog.cost)) {
			hm_print("joblog: incompatible size, draw count, spec filter or cost ranking\n");
			return;
		}
		hm_passlog.limit = hm_passlog_number("metal_passlog_n=", 16, hm_passlog.summary ? 384 : 32);
		if (hm_passlog.cost) hm_print("passlog: cost ranking enabled n=%u\n", hm_passlog.limit);
		if (hm_passlog.summary) hm_print("joblog: enabled min_us=%u n=%u\n", hm_passlog.minUs, hm_passlog.limit);
		hm_passlog.after = hm_now() + hm_passlog_number("metal_passlog_after=", 0, 86400);
	});
	return hm_passlog.limit && __atomic_load_n(&hm_passlog_written, __ATOMIC_RELAXED) < hm_passlog.limit &&
	       hm_now() >= hm_passlog.after;
}

static int
hm_passlog_emit(const char *line, void *unused)
{
	(void)unused;
	unsigned n = __atomic_fetch_add(&hm_passlog_written, 1u, __ATOMIC_RELAXED);
	if (n < hm_passlog.limit) hm_print("%s\n", line);
	return n + 1 < hm_passlog.limit;
}

/* Read both switches once. A change takes effect on the next device, never between
 * heap sizing, creating a texture and compiling its pipeline (possibly asynchronously). */
static unsigned
hm_device_sample_limit(uint32_t chip)
{
	char boot[8] = {0}, file[8] = {0};
	hm_boot_arg_value("metal_max_samples=", boot, sizeof(boot));
	const int fd = open("/private/var/tmp/hakios-max-samples", O_RDONLY);
	if (fd >= 0) {
		const ssize_t n = read(fd, file, sizeof(file));
		close(fd);
		if (n <= 0 || (size_t)n == sizeof(file) || memchr(file, '\0', (size_t)n) != NULL) file[0] = '\0';
	}
	return hm_msaa_limit(chip, boot, file);
}

/* The stage timings follow the plug-in into the console even in apps whose stderr is /dev/null. */
/* Diagnostics are opt-in by exact process name. Keep them separate: a descriptor label is supplied by the app,
 * while a colour trace needs only the shader entry point and the formats the encoder actually binds. */
static bool hm_color_on, hm_vertex_log_on, hm_flow_on, hm_aux_zero;
static unsigned hm_flow_skip;
static struct hm_origins *hm_history;
static char hm_color_match[64], hm_flow_from[64];
static enum hm_fb_path { HM_FB_AUTO, HM_FB_SYSMEM, HM_FB_GMEM } hm_fb_path;

/* One exact process. Keep the others on their usual policy, including the compositor that displays the
 * result. A malformed or truncated argument must not change rendering. */
static enum hm_fb_path
hm_color_fb_path(const char *arg, const char *name)
{
	if (name == NULL || !*name || arg == NULL) return HM_FB_AUTO;
	if (strncmp(arg, "sysmem:", 7) == 0 && strcmp(arg + 7, name) == 0) return HM_FB_SYSMEM;
	if (strncmp(arg, "gmem:", 5) == 0 && strcmp(arg + 5, name) == 0) return HM_FB_GMEM;
	return HM_FB_AUTO;
}

static bool hm_gmem_prefix;
static bool hm_merge_rename;
static bool hm_merge_stamps;
static bool hm_glass_fold, hm_glass_probe;
static bool hm_small_clear, hm_small_tile, hm_clear_around;
static bool hm_recorder;   /* metal_recorder=NAME: a thread of the engine's own encodes the draws of a long command buffer (hm_device_policy) */
static unsigned hm_recorder_turn;   /* metal_recorder_turn=MS, here in us: the recorder on and off by turns of it, to compare within one boot */
static unsigned hm_small_tile_max, hm_small_draw_max;
static bool hm_pass_merge;   /* metal_merge=NAME, or 1: a pass in tiles left open past passes that do not meet it (hm_device_policy) */
static bool hm_cover, hm_cover_part, hm_cover_probe;
static unsigned hm_split_probe;
static bool hm_gmem_heavy, hm_gmem_native, hm_gmem_grid, hm_gmem_scroll, hm_gmem_single, hm_gmem_split, hm_gmem_split30;

static void
hm_gmem_heavy_completed(unsigned peak, unsigned draws, unsigned fetches, unsigned tiles)
{
	static unsigned total;
	const unsigned n = __atomic_add_fetch(&total, 1, __ATOMIC_RELAXED);
	/* (in the hand there are some twenty a second, and each line is processor time: the first ones, then one in 1024) */
	if (n > 64 && n % 1024 != 0) return;
	hm_print("gmem-heavy: completed n=%u %s peak=%u draws=%u fetch=%u tiles=%u\n",
	    n, hm_gmem_native ? "1080x2400" : "828x1792", peak, draws, fetches, tiles);
}

static void
hm_color_init(void)
{
	static dispatch_once_t once;

	dispatch_once(&once, ^{
		const char *name = getprogname();
		char list[256];

		if (name == NULL || !*name) return;
		if (hm_boot_arg_value("metal_fb=", list, sizeof(list)) && strlen(list) < sizeof(list) - 1) {
			hm_fb_path = hm_color_fb_path(list, name);
			if (hm_fb_path == HM_FB_GMEM && !hm_gmem_on()) {
				hm_print("metal-color: metal_fb=gmem ignored with metal_gmem=0\n");
				hm_fb_path = HM_FB_AUTO;
			}
			if (hm_fb_path != HM_FB_AUTO) {
				hm_print("metal-color: this process uses %s\n", hm_fb_path == HM_FB_GMEM ?
				    "GMEM wherever eligible (no threshold or tuner)" : "sysmem only");
			}
		}
		hm_flow_on = hm_boot_arg_value("metal_flow=", list, sizeof(list)) &&
		    strlen(list) < sizeof(list) - 1 && !strcmp(list, name);
		if (hm_flow_on) {
			hm_aux_zero = hm_boot_arg_value("metal_aux_zero=", list, sizeof(list)) &&
			    strlen(list) < sizeof(list) - 1 && !strcmp(list, name);
			if (hm_aux_zero) hm_print("metal-aux: clearing discarded RG32Float and RGBA16Float auxiliary targets\n");
			hm_flow_skip = hm_passlog_number("metal_flow_skip=", 0, 100000);
			if (hm_boot_arg_value("metal_flow_from=", list, sizeof(list)) && *list) {
				if (strlen(list) >= sizeof(hm_flow_from)) {
					hm_print("metal-flow: start token too long, trace disabled\n");
					hm_flow_on = false;
				} else {
					strlcpy(hm_flow_from, list, sizeof(hm_flow_from));
					hm_print("metal-flow: waiting for a matching program\n");
				}
			}
			if (hm_flow_on && (hm_flow_from[0] || hm_flow_skip) &&
			    hm_boot_arg_value("metal_history=", list, sizeof(list)) &&
			    strlen(list) < sizeof(list) - 1 && !strcmp(list, name)) {
				hm_history = calloc(1, sizeof(*hm_history));
				if (hm_history) hm_print("metal-before: tracking pre-trigger writers\n");
			}
			if (hm_flow_on) hm_print("metal-flow: enabled after %u events (192 at most)\n", hm_flow_skip);
		}
		hm_color_on = hm_boot_arg_value("metal_color=", list, sizeof(list)) && hm_listed(list, name);
		hm_vertex_log_on = hm_boot_arg_value("metal_vertex_log=", list, sizeof(list)) && hm_listed(list, name);
		if (hm_color_on) {
			hm_boot_arg_value("metal_color_match=", hm_color_match, sizeof(hm_color_match));
			hm_print("metal-color: enabled (80 distinct states at most, rgb/a=op:src,dst, swizzle after views)\n");
		}
	});
}

#include "shots.h"

/* Read only the first 64 units of a label or function name. Never call -description on application objects. */
static void
hm_color_token(NSString *name, char out[65])
{
	if (![name isKindOfClass:[NSString class]] || [name length] == 0) {
		strcpy(out, "-");
		return;
	}
	NSUInteger n = MIN([name length], (NSUInteger)64);
	unichar text[64];

	[name getCharacters:text range:NSMakeRange(0, n)];
	for (NSUInteger i = 0; i < n; i++) {
		const unichar c = text[i];

		if (c == '/' || c == '\\' || c == '@' ||
		    (i && text[i - 1] == '0' && (c == 'x' || c == 'X'))) {
			strcpy(out, "<redacted>");
			return;
		}
		out[i] = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		    (c != 0 && c < 128 && strchr("_-.:+", (int)c) != NULL) ? (char)c : '_';
	}
	out[n] = 0;
}

static void
hm_vertex_log(MTLRenderPipelineDescriptor *descriptor)
{
	static unsigned seen;
	char label[65], fragment[65];

	if (!hm_vertex_log_on || __atomic_fetch_add(&seen, 1u, __ATOMIC_RELAXED) >= 12) return;
	hm_color_token([descriptor label], label);
	id function = [descriptor fragmentFunction];
	hm_color_token([function respondsToSelector:@selector(name)] ? [function name] : nil, fragment);
	hm_print("metal-vertex: no vertex, label=%s fragment=%s\n", label, fragment);
}

/* The first matching program claims ordinal zero. Keep the following draws
 * and dispatches regardless of their names so their dependencies remain
 * visible. A counter shared with admission avoids a second thread racing
 * ahead of the trigger between setting a flag and recording its ordinal. */
static bool
hm_flow_event(unsigned *events, const char *from, const char *name, unsigned skip, unsigned *ordinal)
{
	unsigned n = __atomic_load_n(events, __ATOMIC_RELAXED);
	if (n == 0 && *from && (!name || !strstr(name, from))) return false;
	while (n < skip + 192) {
		if (__atomic_compare_exchange_n(events, &n, n + 1, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
			if (n < skip) return false;
			*ordinal = n;
			return true;
		}
	}
	return false;
}

/* A candidate is an encoding site. Nothing here commits a command buffer,
 * inserts a barrier, reads a resource, or assumes a bound texture was read. */
static pthread_mutex_t hm_origin_lock = PTHREAD_MUTEX_INITIALIZER;

static void
hm_origin_store(arcturus_engine_texture *out, arcturus_engine_texture *input, unsigned slot, const char *name)
{
	if (!hm_history || !out) return;
	uint64_t id = arcturus_engine_texture_resource_id(out);
	uint64_t src = input ? arcturus_engine_texture_resource_id(input) : 0;
	pthread_mutex_lock(&hm_origin_lock);
	hm_origin_note(hm_history, id, src, slot, name);
	pthread_mutex_unlock(&hm_origin_lock);
}

static void
hm_origin_before(const char *name, arcturus_engine_program *program, const struct arcturus_engine_render_pass *pass,
                 arcturus_engine_kernel *kernel, arcturus_engine_texture *const *textures, unsigned count)
{
	if (!hm_history) return;
	@autoreleasepool {
		char token[65];
		hm_color_token(name ? [[[NSString alloc] initWithBytes:name length:strnlen(name, 64)
		    encoding:NSUTF8StringEncoding] autorelease] : nil, token);
		arcturus_engine_texture *input = count ? textures[0] : NULL;
		if (pass && program) {
			unsigned writes = arcturus_engine_program_color_writes(program);
			for (unsigned i = 0; i < 8; i++) {
				if (!(writes & (1u << i))) continue;
				hm_origin_store(i ? pass->more[i - 1].texture : pass->color0, input, i, token);
			}
		} else if (kernel) {
			for (unsigned i = 0; i < arcturus_engine_kernel_resource_count(kernel); i++) {
				unsigned kind, slot;
				if (arcturus_engine_kernel_resource(kernel, i, &kind, &slot, NULL) == 0 &&
				    kind == ARCTURUS_ENGINE_RESOURCE_IMAGE && slot < count)
					hm_origin_store(textures[slot], input, slot, token);
			}
		}
	}
}

static void
hm_origin_report(unsigned event, unsigned slot, arcturus_engine_texture *texture)
{
	if (!texture) return;
	struct hm_origin record;
	pthread_mutex_lock(&hm_origin_lock);
	bool found = hm_origin_lookup(hm_history, arcturus_engine_texture_resource_id(texture), &record);
	pthread_mutex_unlock(&hm_origin_lock);
	if (found) hm_print("metal-before: %u t%u=#%llu previously=%s slot=%u src0=#%llu\n",
	    event, slot, (unsigned long long)record.id, record.writer, record.slot, (unsigned long long)record.input);
}

static void
hm_origin_start(unsigned event, unsigned encoder, const struct arcturus_engine_render_pass *pass,
                arcturus_engine_texture *const *textures, unsigned count)
{
	pthread_mutex_lock(&hm_origin_lock);
	hm_history->frozen = true;
	pthread_mutex_unlock(&hm_origin_lock);
	for (unsigned i = 0; i < count; i++) hm_origin_report(event, i, textures[i]);
	if (!encoder || !pass || !pass->more[0].texture || encoder > 48) return;
	const struct arcturus_engine_color_attachment *a = &pass->more[0], *b = &pass->more[1];
	if (arcturus_engine_texture_format(a->texture) != MTLPixelFormatRG32Float) return;
	char rg[64] = "-";
	if (a->load_action == MTLLoadActionClear)
		snprintf(rg, sizeof(rg), "%.9g,%.9g", a->clear_color[0], a->clear_color[1]);
	hm_print("metal-before: %u e%u coverage=#%llu load=%u store=%u clear=%s aux_load=%d aux_store=%d\n",
	    event, encoder, (unsigned long long)arcturus_engine_texture_resource_id(a->texture),
	    a->load_action, a->store_action, rg, b->texture ? (int)b->load_action : -1, b->texture ? (int)b->store_action : -1);
}

/* Connect mask views to their owners even when the draw trace starts
 * later. Both IDs are descriptor serials, including a swizzled child's. */
static void
hm_mask_view(const char *kind, arcturus_engine_texture *src, arcturus_engine_texture *dst,
             unsigned level, unsigned slice)
{
	static unsigned reports;
	if (!hm_flow_on || src == NULL || dst == NULL || src == dst) return;
	const unsigned a = arcturus_engine_texture_format(src), b = arcturus_engine_texture_format(dst);
	if (a != MTLPixelFormatA8Unorm && a != MTLPixelFormatR8Unorm &&
	    b != MTLPixelFormatA8Unorm && b != MTLPixelFormatR8Unorm) return;
	if (!hm_linkfc_reserve(&reports)) return;
	char from[96], to[96];
	arcturus_engine_texture_color_info(src, from, sizeof(from));
	arcturus_engine_texture_color_info(dst, to, sizeof(to));
	hm_print("metal-view: %s #%llu %s -> #%llu %s level=%u slice=%u\n", kind,
	    (unsigned long long)arcturus_engine_texture_resource_id(src), from,
	    (unsigned long long)arcturus_engine_texture_resource_id(dst), to, level, slice);
}

/* A bound texture is not necessarily sampled. No readback: the names, hardware swizzles and blend factors
 * distinguish coverage masks and framebuffer fetch from ordinary alpha blending, even for half-float targets.
 * Bound the work and the retained strings separately. The optional filter selects by shader name before either. */
static void
hm_color_trace(unsigned *encoder, const char *name, arcturus_engine_program *program, const struct arcturus_engine_render_pass *pass,
	       arcturus_engine_kernel *kernel,
	       arcturus_engine_texture *const *textures, unsigned count)
{
	static unsigned attempts, events, encoders;
	static NSMutableSet *seen;
	unsigned seq = 0;

	/* In ordered mode avoid deduplication. Texture::adopt assigns a process-local
	 * serial. Never print an address, IOSurface ID or texture contents. */
	if (encoder) {
		if (!hm_flow_event(&events, hm_flow_from, name, hm_flow_skip, &seq)) {
			if (hm_history && __atomic_load_n(&events, __ATOMIC_RELAXED) <= hm_flow_skip)
				hm_origin_before(name, program, pass, kernel, textures, count);
			return;
		}
		bool first = !*encoder;
		if (first) *encoder = __atomic_add_fetch(&encoders, 1u, __ATOMIC_RELAXED);
		if (hm_history) hm_origin_start(seq + 1, first ? *encoder : 0, pass, textures, count);
	} else {
		if (hm_color_match[0] && (name == NULL || strstr(name, hm_color_match) == NULL)) return;
		if (__atomic_load_n(&attempts, __ATOMIC_RELAXED) >= 4096 ||
		    __atomic_fetch_add(&attempts, 1u, __ATOMIC_RELAXED) >= 4096) return;
	}
	@autoreleasepool {
		char token[65], tex[96], state[128];
		unsigned serial;

		hm_color_token(name ? [[[NSString alloc] initWithBytes:name length:strnlen(name, 64)
		    encoding:NSUTF8StringEncoding] autorelease] : nil, token);
		NSMutableString *line = [NSMutableString stringWithFormat:@"%s %s", pass ? "draw" : "compute", token];
		if (pass) {
			const unsigned writes = arcturus_engine_program_color_writes(program);

			const unsigned reads = arcturus_engine_program_color_reads(program);

			[line appendFormat:@" writes=%x reads=%x", writes, reads];
			for (unsigned i = 0; i < 8; i++) {
				arcturus_engine_texture *rt = i ? pass->more[i - 1].texture : pass->color0;
				if (rt == NULL || !((writes | reads) & (1u << i))) continue;
				arcturus_engine_texture_color_info(rt, tex, sizeof(tex));
				arcturus_engine_program_color_info(program, i, state, sizeof(state));
				if (encoder) [line appendFormat:@" #%llu", (unsigned long long)arcturus_engine_texture_resource_id(rt)];
				[line appendFormat:@" out%u=%s load=%u %s", i, tex, i ? pass->more[i - 1].load_action : pass->load_action, state];
				if ([line length] > 440) {
					if (encoder) [line appendString:@" ..."];
					break;
				}
			}
		}
		for (unsigned i = 0; i < count; i++) {
			if (textures[i] == NULL) continue;
			if ([line length] > 480) {
				[line appendString:@" ..."];
				break;
			}
			if (encoder) {
				[line appendFormat:@" t%u=#%llu/%u", i, (unsigned long long)arcturus_engine_texture_resource_id(textures[i]),
				    arcturus_engine_texture_format(textures[i])];
			} else {
				arcturus_engine_texture_color_info(textures[i], tex, sizeof(tex));
				[line appendFormat:@" t%u=%s", i, tex];
			}
		}
		if (encoder) {
			hm_print("metal-flow: %u e%u %s\n", seq + 1, *encoder, [line UTF8String]);
			return;
		}
		@synchronized ([ArcturusDevice class]) {
			if (seen == nil) seen = [[NSMutableSet alloc] init];
			if ([seen count] >= 80 || [seen containsObject:line]) return;
			[seen addObject:line];
			serial = (unsigned)[seen count];
			if (serial == 80) __atomic_store_n(&attempts, 4096u, __ATOMIC_RELAXED);
		}
		hm_print("metal-color: %u %s\n", serial, [line UTF8String]);
	}
}

/* Cumulative snapshots tolerate interleaved workers and a dropped middle
 * of the console log. The compiler emits one phase result per timed lookup. */
static bool hm_seed_stats;
static os_unfair_lock hm_seed_lock = OS_UNFAIR_LOCK_INIT;
static struct hm_seed_counts hm_seed_totals;

static void
hm_seed_report(const char *phase, uint32_t fence, unsigned draws, uint64_t submit, uint64_t done)
{
	os_unfair_lock_lock(&hm_seed_lock);
	if (phase) hm_seed_add(&hm_seed_totals, phase);
	const struct hm_seed_counts c = hm_seed_totals;
	os_unfair_lock_unlock(&hm_seed_lock);
	hm_print("seed-stat: %s at=%llu hit=%u cold=%u us=%llu refused=%u invalid=%u q=%u draws=%u submit=%llu done=%llu!\n",
	    phase ? "lookup" : "first", (unsigned long long)hm_now_us(), c.hits, c.cold, (unsigned long long)c.cold_us,
	    c.refused, c.invalid, fence, draws, (unsigned long long)submit, (unsigned long long)done);
}

static void
hm_seed_log(const char *line)
{
	hm_seed_report(line, 0, 0, 0, 0);
}

static void
hm_seed_first(arcturus_engine_cb *cb)
{
	static unsigned seen;
	if (__atomic_load_n(&seen, __ATOMIC_RELAXED)) return;
	const unsigned draws = arcturus_engine_cb_completed_draws(cb);
	if (!draws) return;
	uint32_t fence;
	(void)arcturus_engine_cb_observe(cb, &fence);
	const struct arcturus_engine_host_times t = arcturus_engine_cb_host_times(cb);
	if (fence && t.submit && t.fence >= t.submit && !__atomic_exchange_n(&seen, 1, __ATOMIC_RELAXED))
		hm_seed_report(NULL, fence, draws, t.submit / 1000, t.fence / 1000);
}

static void
hm_phase_log(const char *line)
{
	hm_print("%s\n", line);
}

static bool
hm_phases_on(void)
{
	static dispatch_once_t once;
	static bool on;

	dispatch_once(&once, ^{
		char value[8];

		on = hm_boot_arg_value("metal_phases=", value, sizeof(value)) && strcmp(value, "1") == 0;
		if (on) arcturus_engine_set_phase_log(hm_phase_log);
	});
	return on;
}

static bool
hm_boot_arg_set(const char *what)
{
	return hm_boot_arg_value(what, NULL, 0);
}

/* boot-arg metal_perfctr=NAME: the GPU's performance counters round every command buffer of the program NAME, read with
 * -arcturusPerf (a test program's: the counters are the whole GPU's). Off by default. */
static bool
hm_perfctr_on(void)
{
	static dispatch_once_t once;
	static bool on;

	dispatch_once(&once, ^{
		char list[64] = "";
		const char *name = getprogname();

		on = name != NULL && *name && hm_boot_arg_value("metal_perfctr=", list, sizeof(list)) && strcmp(list, name) == 0;
		if (on) hm_print("metal_perfctr: counters round every command buffer of %s\n", name);
		/* (metal_regs=REG:VALUE,...: the same test program tries register values, from its own ARC_ARGS alone) */
		char regs[400] = "";
		const char *own = getenv("ARC_ARGS");
		if (on && strcmp(name, "ArcFetch") == 0 && own != NULL && strstr(own, "metal_dump=1") != NULL)
			arcturus_engine_set_stream_dump(hm_scanout_report);
		if (on && strcmp(name, "ArcFetch") == 0 && own != NULL && strstr(own, "metal_regs=") != NULL &&
		    hm_boot_arg_value("metal_regs=", regs, sizeof(regs))) {
			hm_print("metal_regs: %u taken of %s\n", arcturus_engine_override_registers(regs), regs);
		}
	});
	return on;
}

/*
 * CAMetalLayer drawable deadlock recovery ("unstick"): apps/games using a 3-drawable pool can block inside
 * -nextDrawable when CAImageQueueCollect_ retains superseded images until the layer flushes. When -nextDrawable
 * stalls for >= 400 ms, toggling textureUsage via public selectors forces a queue flush so rendering resumes cleanly
 * instead of hitting watchdog aborts (0x8badf00d) or black frames. Boot-arg arcturus_unstick=0 / m2v_unstick=0 disables.
 */
static _Atomic uint64_t hmd_calls, hmd_got, hmd_nil, hmd_presented, hmd_waits, hmd_longest_us, hmd_unstuck;
static _Atomic uint64_t hmd_inflight_since;
static _Atomic int hmd_inflight_main;
static os_unfair_lock hmd_lock = OS_UNFAIR_LOCK_INIT;
static void *hmd_layer;
static IMP hmd_orig_next, hmd_orig_present, hmd_orig_present_at, hmd_orig_present_after;
static bool hmd_unstick_on = true;

static uint64_t
hmd_us(uint64_t ticks)
{
	static mach_timebase_info_data_t tb;

	if (tb.denom == 0) {
		mach_timebase_info(&tb);
	}
	return ticks * tb.numer / tb.denom / 1000;
}

static id
hmd_next(id self, SEL cmd)
{
	uint64_t began = mach_absolute_time(), none = 0, us;
	bool mine = atomic_compare_exchange_strong(&hmd_inflight_since, &none, began);
	id drawable;

	if (mine) {
		atomic_store(&hmd_inflight_main, pthread_main_np());
	}
	os_unfair_lock_lock(&hmd_lock);
	if (hmd_layer != (void *)self) {
		void *old = hmd_layer;

		hmd_layer = (void *)CFRetain((CFTypeRef)self);
		if (old != NULL) {
			CFRelease((CFTypeRef)old);
		}
	}
	os_unfair_lock_unlock(&hmd_lock);
	drawable = ((id (*)(id, SEL))hmd_orig_next)(self, cmd);
	us = hmd_us(mach_absolute_time() - began);
	if (mine) {
		atomic_store(&hmd_inflight_since, 0);
	}
	atomic_fetch_add(&hmd_calls, 1);
	if (us >= 4000) {
		atomic_fetch_add(&hmd_waits, 1);
	}
	for (uint64_t longest = atomic_load(&hmd_longest_us);
	     us > longest && !atomic_compare_exchange_weak(&hmd_longest_us, &longest, us);) {
	}
	if (drawable == nil) {
		atomic_fetch_add(&hmd_nil, 1);
		return drawable;
	}
	atomic_fetch_add(&hmd_got, 1);
	return drawable;
}

static void hmd_present(id self, SEL cmd) { atomic_fetch_add(&hmd_presented, 1); ((void (*)(id, SEL))hmd_orig_present)(self, cmd); }
static void hmd_present_at(id self, SEL cmd, CFTimeInterval t) { atomic_fetch_add(&hmd_presented, 1); ((void (*)(id, SEL, CFTimeInterval))hmd_orig_present_at)(self, cmd, t); }
static void hmd_present_after(id self, SEL cmd, CFTimeInterval t) { atomic_fetch_add(&hmd_presented, 1); ((void (*)(id, SEL, CFTimeInterval))hmd_orig_present_after)(self, cmd, t); }

static void
hmd_unstick(void *layer, uint64_t blocked_ms)
{
	SEL get = @selector(textureUsage), set = @selector(setTextureUsage:);
	id l = (__bridge id)layer;
	uint64_t n;

	if (![l respondsToSelector:get] || ![l respondsToSelector:set]) {
		return;
	}
	{
		NSUInteger usage = ((NSUInteger (*)(id, SEL))objc_msgSend)(l, get);

		((void (*)(id, SEL, NSUInteger))objc_msgSend)(l, set, usage ^ MTLTextureUsagePixelFormatView);
		((void (*)(id, SEL, NSUInteger))objc_msgSend)(l, set, usage);
	}
	n = atomic_fetch_add(&hmd_unstuck, 1) + 1;
	if (n <= 8 || n % 32 == 0) {
		hm_print("drawables: unstick #%llu after %llu ms%s\n", (unsigned long long)n,
		    (unsigned long long)blocked_ms, atomic_load(&hmd_inflight_main) ? " (main thread)" : "");
	}
}

static void
hmd_tick(void)
{
	static uint64_t last_unstick;
	uint64_t since = atomic_load(&hmd_inflight_since), now = mach_absolute_time(), blocked_ms = 0;
	void *layer;

	os_unfair_lock_lock(&hmd_lock);
	layer = hmd_layer != NULL ? (void *)CFRetain((CFTypeRef)hmd_layer) : NULL;
	os_unfair_lock_unlock(&hmd_lock);
	if (layer == NULL) {
		return;
	}
	if (since != 0 && now > since) {
		blocked_ms = hmd_us(now - since) / 1000;
	}
	if (hmd_unstick_on && blocked_ms >= 400 && (last_unstick == 0 || hmd_us(now - last_unstick) >= 1000000)) {
		last_unstick = now;
		hmd_unstick(layer, blocked_ms);
	}
	CFRelease((CFTypeRef)layer);
}

static void
hmd_install(void)
{
	static bool done;
	Class layer = objc_getClass("CAMetalLayer"), drawable = objc_getClass("CAMetalDrawable");
	Method m;

	if (done || hm_window_server() || layer == Nil || drawable == Nil) {
		return;
	}
	done = true;
	hmd_unstick_on = !hm_boot_arg_set("m2v_unstick=0") && !hm_boot_arg_set("arcturus_unstick=0");
	if ((m = class_getInstanceMethod(layer, @selector(nextDrawable))) == NULL) {
		return;
	}
	hmd_orig_next = method_setImplementation(m, (IMP)hmd_next);
	if ((m = class_getInstanceMethod(drawable, @selector(present))) != NULL) {
		hmd_orig_present = method_setImplementation(m, (IMP)hmd_present);
	}
	if ((m = class_getInstanceMethod(drawable, @selector(presentAtTime:))) != NULL) {
		hmd_orig_present_at = method_setImplementation(m, (IMP)hmd_present_at);
	}
	if ((m = class_getInstanceMethod(drawable, @selector(presentAfterMinimumDuration:))) != NULL) {
		hmd_orig_present_after = method_setImplementation(m, (IMP)hmd_present_after);
	}
	{
		dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0,
		    dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));

		dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 250 * NSEC_PER_MSEC),
		    250 * NSEC_PER_MSEC, 20 * NSEC_PER_MSEC);
		dispatch_source_set_event_handler(timer, ^{ hmd_tick(); });
		dispatch_resume(timer);
	}
}

/* metal_poster_trace=1: correlate renders from Mercury with texture bindings
 * in backboardd. A binding is not evidence that any fragment sampled it.
 * No extra wakeups, texture retains, pixel reads or changes to the display link. */
static enum hm_poster_role hm_poster;
static struct hm_poster_bins hm_poster_ids;
static uint64_t hm_poster_last_ms;
static _Atomic unsigned hm_poster_draws, hm_poster_done, hm_poster_errors, hm_poster_queries;

static _Atomic unsigned hm_poster_ticks[HM_TICKS];

/* In Mercury (24B119) this callback requests a display on every tick.
 * Count the producer's requests independently of GPU work and the layer.
 * No replacement of CADisplayLink, no object retained and no timer. */
static bool
hm_poster_watch_ticks(void)
{
	Class view = objc_lookUpClass("_TtC22MercuryPosterExtension18WallpaperMetalView");
	if (!view) return false;
	SEL fired = sel_registerName("displayLinkFired");
	Method m = class_getInstanceMethod(view, fired);
	Class parent = class_getSuperclass(view);
	if (!parent || !m || class_getInstanceMethod(parent, fired) == m) return false;
	const char *abi = method_getTypeEncoding(m);
	if (!abi || strcmp(abi, "v16@0:8")) return false;
	Ivar want = class_getInstanceVariable(view, "wantsIndefiniteContinuousRendering");
	Ivar live = class_getInstanceVariable(view, "linkActive");
	if (!want || !live) return false;
	size_t w = ivar_getOffset(want), l = ivar_getOffset(live);
	if (!hm_poster_offsets(class_getInstanceSize(parent), class_getInstanceSize(view), w, l)) return false;
	void (*original)(id, SEL) = (void (*)(id, SEL))method_getImplementation(m);
	IMP observed = imp_implementationWithBlock(^(id obj) {
		const unsigned char *base = (const unsigned char *)obj;
		enum hm_poster_tick kind = hm_poster_tick_kind(base[w], base[l]);
		atomic_fetch_add_explicit(&hm_poster_ticks[kind], 1, memory_order_relaxed);
		original(obj, fired);
	});
	if (!observed) return false;
	method_setImplementation(m, observed);
	return true;
}

static void
hm_poster_start(void)
{
	static dispatch_once_t once;
	dispatch_once(&once, ^{
		unsigned mask = 0;
		hm_poster_last_ms = (uint64_t)(hm_now() * 1000);
		if (hm_poster == HM_POSTER_PRODUCER) {
			hm_print("poster-idle: view_hook=%u\n", (unsigned)hm_poster_watch_ticks());
			/* The extension need not have UIApplication. Observe only names
			 * UIKit actually exports, never ask for a shared application. */
			static const char *symbols[] = {
				"UIApplicationDidBecomeActiveNotification", "UIApplicationWillResignActiveNotification",
				"UIApplicationWillEnterForegroundNotification", "UIApplicationDidEnterBackgroundNotification",
				"UISceneDidActivateNotification", "UISceneWillDeactivateNotification",
				"UISceneWillEnterForegroundNotification", "UISceneDidEnterBackgroundNotification",
				"UISceneDidDisconnectNotification"
			};
			for (unsigned i = 0; i < sizeof(symbols)/sizeof(*symbols); ++i) {
				NSString **key = dlsym(RTLD_DEFAULT, symbols[i]);
				if (!key || !*key) continue;
				const char *event = symbols[i];
				/* One process-lifetime observer per name. The block retains
				 * neither the device nor any notification object. */
				id token = [[NSNotificationCenter defaultCenter] addObserverForName:*key object:nil queue:nil
				    usingBlock:^(__unused NSNotification *note) {
					hm_print("poster-idle: at_ms=%.0f event=%s\n", hm_now() * 1000, event);
				}];
				if (token) mask |= 1u << i;
			}
		}
		hm_print("poster-idle: armed at_ms=%llu observers=%#x next_hook=%u present_hook=%u\n",
		    (unsigned long long)hm_poster_last_ms, mask, hmd_orig_next != NULL, hmd_orig_present != NULL);
	});
}

static void
hm_poster_draw(arcturus_engine_texture *out, arcturus_engine_texture *const *inputs, unsigned count)
{
	atomic_fetch_add_explicit(&hm_poster_draws, 1, memory_order_relaxed);
	if (hm_poster == HM_POSTER_PRODUCER) {
		if (out) hm_poster_note(&hm_poster_ids, arcturus_engine_texture_iosurface(out));
	} else {
		for (unsigned i = 0; i < count; ++i) {
			if (inputs[i]) hm_poster_note(&hm_poster_ids, arcturus_engine_texture_iosurface(inputs[i]));
		}
	}
}

/* These are concurrent approximate windows, not frame IDs. The two processes
 * count draws as encoded and command buffers separately as they finish. */
static void
hm_poster_completed(arcturus_engine_cb *cb)
{
	const uint64_t now = (uint64_t)(hm_now() * 1000);
	atomic_fetch_add_explicit(&hm_poster_done, 1, memory_order_relaxed);
	if (arcturus_engine_cb_status(cb) == ARCTURUS_ENGINE_ERROR)
		atomic_fetch_add_explicit(&hm_poster_errors, 1, memory_order_relaxed);
	const uint64_t elapsed = hm_poster_window(&hm_poster_last_ms, now);
	if (!elapsed) return;

	if (hm_poster == HM_POSTER_PRODUCER) {
		hm_print("poster-idle: at_ms=%llu link indefinite=%u other=%u inactive=%u unknown=%u\n",
		    (unsigned long long)now, atomic_exchange(&hm_poster_ticks[HM_INDEFINITE], 0),
		    atomic_exchange(&hm_poster_ticks[HM_NO_TOKEN], 0), atomic_exchange(&hm_poster_ticks[HM_LINK_IDLE], 0),
		    atomic_exchange(&hm_poster_ticks[HM_UNKNOWN], 0));
	}
	char ids[480] = "";
	size_t at = 0;
	unsigned missed = __atomic_exchange_n(&hm_poster_ids.missed, 0, __ATOMIC_RELAXED);
	for (unsigned i = 0; i < HM_POSTER_BINS; ++i) {
		uint64_t pair = __atomic_exchange_n(&hm_poster_ids.slot[i], 0, __ATOMIC_RELAXED);
		if (!pair) continue;
		if (sizeof(ids) - at < 24) {
			missed += (uint32_t)pair;
			continue;
		}
		at += (size_t)snprintf(ids + at, sizeof(ids) - at, "%s%u:%u", at ? "," : "", (unsigned)(pair >> 32), (unsigned)pair);
	}
	hm_print("poster-idle: at_ms=%llu dt_ms=%llu done=%u err=%u draws=%u next_total=%llu nil_total=%llu presented_total=%llu isDrawable=%u missed=%u %s=%s\n",
	    (unsigned long long)now, (unsigned long long)elapsed, atomic_exchange(&hm_poster_done, 0),
	    atomic_exchange(&hm_poster_errors, 0), atomic_exchange(&hm_poster_draws, 0),
	    (unsigned long long)atomic_load(&hmd_calls), (unsigned long long)atomic_load(&hmd_nil),
	    (unsigned long long)atomic_load(&hmd_presented),
	    atomic_exchange(&hm_poster_queries, 0), missed, hm_poster == HM_POSTER_PRODUCER ? "out0" : "fs",
	    at ? ids : "-");
}

static bool hm_cache_readonly;

static void
hm_cache_policy(void)
{
	/* Before touching any directory. The device open itself consults the
	 * local cache for the boot progress count. */
	static dispatch_once_t once;
	dispatch_once(&once, ^{
		char args[2048] = "";
		size_t size = sizeof(args);
		if (arcturus_engine_chip_known(0x06050002u) &&
		    sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 &&
		    size && size <= sizeof(args) && args[size - 1] == 0 &&
		    hm_readonly_requested(getprogname(), args)) {
			hm_cache_readonly = true;
			arcturus_engine_cache_readonly(1);
			hm_print("metal-cache: read-only enabled for %s\n", getprogname());
		}
	});
}

/*
 * Whether DIR is a directory the system made for every user to keep a cache of their own in: root's, open to all and
 * sticky (01777), as the image's var.skel makes HM_CACHE_DIR, which the window server may not make itself in
 * /private/var/db. hm_own_cache_dir() refuses it to every user but root -- and root would close it (0700) on everyone
 * else -- so each user's stages go into a directory of its own inside it (HM_CACHE_DIR/UID), made 0700 and taken only
 * as hm_own_cache_dir() takes any: one someone else made there first (the sticky bit leaves it theirs) or a link is
 * passed over, never used. Without it the window server's cache went to /var/tmp, empty at every boot, and every boot
 * compiled CoreAnimation's warm-up anew (28 to 40 s, with chronod and three others aborting meanwhile).
 */
static bool
hm_shared_cache_parent(const char *dir)
{
	struct stat st;

	return lstat(dir, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == 0 && (st.st_mode & 07777) == 01777;
}

/* Mesa advertises linear filtering of these three float formats on A6xx
 * (tu_formats.cc). Test that path through Metal before changing app policy.
 * Install the selector on our own subclass only in this diagnostic process.
 * Other processes retain the framework's inherited implementation, including
 * its response to respondsToSelector: when the selector is absent. */
static BOOL
hm_probe_float_filtering(__unused id self, __unused SEL cmd)
{
	return YES;
}

/* Both calls are BOOL instance methods with no explicit arguments.
 * Use the framework's type encoding and keep inherited answers
 * unchanged when the format query is absent or has another signature. */
static Method
hm_fp32_query(Class parent, SEL query)
{
	Method m = class_getInstanceMethod(parent, query);
	char type[8] = "";
	if (m == NULL || method_getNumberOfArguments(m) != 2) return NULL;
	method_getReturnType(m, type, sizeof(type));
	return strcmp(type, @encode(BOOL)) == 0 ? m : NULL;
}

/* A partially installed pair must still answer as the superclass does. */
static bool hm_fp32_pair_ready;

static BOOL
hm_fp32_pair(id device, SEL query)
{
	if (__atomic_load_n(&hm_fp32_pair_ready, __ATOMIC_ACQUIRE)) return YES;
	struct objc_super super_info = { device, class_getSuperclass([ArcturusDevice class]) };
	return ((BOOL (*)(struct objc_super *, SEL))objc_msgSendSuper)(&super_info, query);
}

static bool hm_fp32_probe, hm_linkfc_on, hm_linkscope_on;

static bool hm_inline, hm_queue_qos, hm_compat_stats;
static NSUInteger hm_dynamic_stride;

/* The build SDK predates these selectors. Install the four public entry points
 * together, before handing out a device, only for the requested client. */
static NSUInteger
hm_install_dynamic_stride(void)
{
	/* MTLBufferLayoutStrideDynamic: a constant of the headers (NSUIntegerMax), compiled into the application. Metal
	 * exports no symbol of that name. */
	const NSUInteger dynamic = NSUIntegerMax;
	Class encoder = [ArcturusRenderCommandEncoder class];
	static const struct { const char *api, *impl; } names[] = {
		{"setVertexBuffer:offset:attributeStride:atIndex:", "hm_buffer:offset:attributeStride:atIndex:"},
		{"setVertexBufferOffset:attributeStride:atIndex:", "hm_offset:attributeStride:atIndex:"},
		{"setVertexBuffers:offsets:attributeStrides:withRange:", "hm_buffers:offsets:attributeStrides:withRange:"},
		{"setVertexBytes:length:attributeStride:atIndex:", "hm_bytes:length:attributeStride:atIndex:"},
	};
	Method methods[sizeof names / sizeof names[0]];
	for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
		methods[i] = class_getInstanceMethod(encoder, sel_registerName(names[i].impl));
		if (!methods[i]) return 0;
	}
	for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
		if (!class_addMethod(encoder, sel_registerName(names[i].api), method_getImplementation(methods[i]),
				     method_getTypeEncoding(methods[i]))) return 0;
	}
	return dynamic;
}

/* Leave both selectors to the existing refusal path outside the Apple3 trial. */
static bool hm_patch_setters;

static bool
hm_install_patch_setters(void)
{
	Class cls = [ArcturusRenderCommandEncoder class];
	Method factors = class_getInstanceMethod(cls, sel_registerName("hm_factors:offset:instanceStride:"));
	Method scale = class_getInstanceMethod(cls, sel_registerName("hm_factorScale:"));
	return factors && scale &&
	    class_addMethod(cls, sel_registerName("setTessellationFactorBuffer:offset:instanceStride:"),
			    method_getImplementation(factors), method_getTypeEncoding(factors)) &&
	    class_addMethod(cls, sel_registerName("setTessellationFactorScale:"),
			    method_getImplementation(scale), method_getTypeEncoding(scale));
}

static bool hm_skip_import;
_Static_assert((MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget |
    MTLTextureUsagePixelFormatView) == 23, "shared shadow usage bits");
static uint32_t hm_trace_row;

static void
hm_trace_surface_use(ArcturusTexture *texture, const char *where)
{
	static atomic_uint said;
	IOSurfaceRef surface = [texture hakiosTraceSurface];
	if (surface && IOSurfaceGetBytesPerRow(surface) == hm_trace_row && atomic_fetch_add(&said, 1) < 64)
		hm_print("surf-row: use sid=%u as=%s row=%u\n", IOSurfaceGetID(surface), where, hm_trace_row);
}

static bool hm_archive;
static bool hm_apple3, hm_isam_ssbo;
static bool hm_cam_raw;
static bool hm_nocopy;     /* metal_nocopy */
static bool hm_upload_ro;  /* metal_upload_ro */
static bool hm_upload_view; /* metal_upload_view */
static bool hm_xr; /* metal_xr */
static bool hm_ms_stencil; /* metal_ms_stencil */
static bool hm_nocopy_tex; /* metal_nocopy_tex */
static bool hm_host_astc;  /* sampled native block rows only */
static bool hm_astc_tight, hm_astc_guarded, hm_astc_repack;
static bool hm_copy_log;

/* Opt-in per-event sizes, no content, addresses or object identifiers. Gaps
 * in seq mean that a retained console stream cannot give exact totals. */
static unsigned
hm_copy_event(const char *reason, uint64_t bytes)
{
	static atomic_uint serial;
	const unsigned seq = atomic_fetch_add(&serial, 1) + 1;
	hm_print("metal-copy: seq=%u reason=%s bytes=%llu\n", seq, reason, (unsigned long long)bytes);
	return seq;
}


static bool
hm_apple3_enabled(void)
{
	return hm_apple3;
}

/* No selector on ArcturusDevice unless explicitly selected. With a plain
 * boot even respondsToSelector: must continue to consult the base class. */
static NSUInteger
hm_threadgroup_capacity(id device, SEL cmd)
{
	(void)device;
	(void)cmd;
	return hm_apple3_shared_bytes(hm_apple3_enabled());
}

static bool hm_fetch_blend;
static enum hm_luma_mode hm_luma;

static void
hm_scanout_report(const char *line)
{
	hm_print("%s\n", line);
}

static void *
hm_scanout_shots(void *unused)
{
	(void)unused;
	pthread_setname_np("fb-ubwc-shot");
	arcturus_engine_scanout_shots(hm_scanout_report);
	return NULL;
}

/* The boot flag belongs to backboardd alone. ArcFetch opts in through
 * its own arguments and chooses the arm before recording each buffer. */
static unsigned
hm_same_mode(uint32_t chip, const char *name, const char *args)
{
	const char *value = NULL;
	size_t len = 0;
	if (chip != 0x06050002u || !name || (strcmp(name, "backboardd") && strcmp(name, "ArcFetch"))) return 0;
	/* On by itself in the window server since 2027-01-01, metal_same_skip=0 leaves it out. */
	if (!hm_device_option(args, "metal_same_skip", &value, &len)) return 0;	/* (malformed or named twice) */
	if (!value) return !strcmp(name, "backboardd");
	if (len == strlen(name) && !memcmp(value, name, len)) return 1;
	if (!strcmp(name, "backboardd") && len == sizeof("check:backboardd") - 1 && !memcmp(value, "check:backboardd", len)) return 2;
	return 0;
}

static void
hm_device_policy(uint32_t chip)
{
	static dispatch_once_t once;

	dispatch_once(&once, ^{
		const char *name = getprogname();
		if (!name) return;
		char args[2048] = "";
		size_t size = sizeof(args);
		if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0 ||
		    !size || size > sizeof(args) || args[size - 1] != 0) return;
		if (hm_seed_counts_requested(chip, args)) {
			hm_seed_stats = true;
			const uint64_t begin = hm_now_us();
			hm_print("seed-stat: begin=%llu!\n", (unsigned long long)begin);
			arcturus_engine_set_phase_log(hm_seed_log);
		}
		hm_sg_arm(hm_sg_epoch(chip, name, args));
		hm_cost_epoch = hm_trace_epoch(chip, name, args, "gpu_cost_at");
		if (hm_cost_epoch && chip == 0x06050002u && !strcmp(name, "backboardd")) {
			const char *probe = NULL;
			size_t len = 0;
			hm_same_probe = hm_passlog_number("metal_same_probe=", 0, 65535);
			if (hm_same_probe) {
				arcturus_engine_same_probe(1);
				hm_print("same: armed nth=%u frames=12 min=28000!\n", hm_same_probe);
			}
			hm_input_probe = hm_device_option(args, "metal_input_probe", &probe, &len) && probe && len == 1 && *probe == '1';
			hm_glass = hm_passlog_number("metal_glass=", hm_input_probe ? 1 : 0, 65535);
			hm_pass_time = hm_glass ? 0 : hm_passlog_number("metal_pass_time=", 0, 65535);
			hm_pass_parts = hm_passlog_number("metal_pass_parts=", 0, 1);
			if (hm_pass_time) hm_print("pT: armed nth=%u min=28000 parts=%u!\n", hm_pass_time, hm_pass_parts);
			if (hm_glass) hm_print("%s: armed nth=%u min=28000\n", hm_input_probe ? "inp" : "glD", hm_glass);
		}
		hm_frame_map = hm_cost_epoch && hm_metal_opt_in(chip, name, args, "metal_frame_map");
		if (hm_cost_epoch) hm_cost_next = hm_cost_second(hm_cost_epoch, hm_trace_epoch(chip, name, args, "gpu_cost_next"));
		if (hm_frame_map && hm_cost_next)
			hm_print("frP: armed paired windows, up to nine commands each, enable metal_fps for pass timing\n");
		else if (hm_frame_map)
			hm_print("frP: armed native screen, up to five commands, enable metal_fps for pass timing\n");
		if (hm_cost_next) hm_print("edU: second start_us=%llu duration=4\n", (unsigned long long)hm_cost_next);
		if (hm_cost_epoch) hm_print("edU: armed start_us=%llu duration=4\n", (unsigned long long)hm_cost_epoch);
		hm_luma = hm_luma_requested(chip, name, args);
		if (hm_luma == HM_LUMA_CHECKED || hm_luma == HM_LUMA_OBSERVE)
			hm_print("metal-luma: backboardd armed mode=%s\n", hm_luma == HM_LUMA_CHECKED ? "checked" : "probe");
		hm_gmem_heavy = hm_gmem_heavy_requested(chip, name, args);
		hm_gmem_native = hm_gmem_screen_requested(chip, name, args, true);
		hm_gmem_grid = hm_gmem_grid_requested(chip, name, args);
		hm_gmem_prefix = hm_gmem_prefix_requested(chip, name, args,
		    !strcmp(name, "ArcFetch") ? getenv("ARC_ARGS") : NULL);
		const char *coverArgs = !strcmp(name, "ArcFetch") ? getenv("ARC_ARGS") : NULL;
		hm_same_skip = hm_same_mode(chip, name, !strcmp(name, "ArcFetch") ? coverArgs : args);
		if (hm_same_skip) {
			hm_same_arc = !strcmp(name, "ArcFetch");
			hm_same_us = hm_passlog_number("metal_same_skip_us=", 1000, 2000);
			arcturus_engine_same_probe(1);
			hm_print("same-skip: armed check=%u!\n", (unsigned)(hm_same_skip == 2));
		}
		hm_split_probe = hm_split_probe_tiles(chip, name, coverArgs);
		hm_cover = hm_cover_requested(chip, name, args, coverArgs);
		hm_cover_part = hm_cover_part_requested(name, args, coverArgs, hm_cover);
		hm_cover_probe = hm_cover_probe_requested(chip, name, coverArgs, hm_cover);
		if (hm_cover || hm_cover_probe) hm_print("frP: cover startup active=%u part=%u in %s\n", (unsigned)hm_cover, (unsigned)hm_cover_part, name);
		hm_gmem_single = hm_gmem_single_requested(chip, name, args);
		hm_gmem_split = hm_gmem_split_requested(chip, name, args);
		hm_gmem_split30 = hm_gmem_split30_requested(chip, name, args);
		hm_gmem_scroll = hm_gmem_scroll_requested(chip, name, args);
		hm_poster = hm_poster_role_for(chip, name, args);
		if (chip == 0x06050002u) {
			hm_trim_enabled = hm_trim_requested(chip, name, args);
			hm_trace_row = hm_surface_row(args);
			hm_skip_import = hm_skip_import_requested(chip, name, args);
			if (hm_skip_import) hm_print("surf-row: skip failed 992 imports enabled for %s\n", name);
			hm_archive = hm_archive_requested(chip, name, args);
			if (hm_archive) hm_print("metal-archive: enabled for %s\n", name);
			hm_apple3 = hm_apple3_requested(chip, name, args);
			arcturus_engine_compiler_apple3(hm_apple3);
			hm_isam_ssbo = hm_isam_requested(chip, name, args);
			arcturus_engine_compiler_isam_ssbo(hm_isam_ssbo);
			if (hm_apple3) hm_patch_setters = hm_install_patch_setters();
			if (hm_apple3_shared_bytes(hm_apple3) &&
			    !class_addMethod([ArcturusDevice class], @selector(maxThreadgroupMemoryLength),
			                     (IMP)hm_threadgroup_capacity, "Q@:"))
				hm_print("metal-apple3: threadgroup capacity selector already present, left unchanged\n");
			if (hm_apple3) hm_print("metal-apple3: enabled for %s (family unchanged)\n", name);
			hm_icb_install(chip, name, args);
			hm_signed_base = hm_metal_option(chip, name, args, "metal_signed_base");
			unsetenv("ARCTURUS_ENGINE_RECIPE_AIR");
			if (hm_metal_opt_in(chip, name, args, "metal_recipe") &&
			    setenv("ARCTURUS_ENGINE_RECIPE", "1", 1) == 0) {
				hm_print("metal-recipe: private R1 sidecars for %s (cold writes only)\n", name);
				struct statfs fs;
				if (hm_recipe_air_requested(chip, name, args) && !statfs("/private/var", &fs) &&
				    !strcmp(fs.f_mntfromname, "ramfs") &&
				    !setenv("ARCTURUS_ENGINE_RECIPE_AIR", name, 1))
					hm_print("metal-recipe: private A1 inputs for %s (RAM only)\n", name);
			}
			hm_cam_raw = hm_camera_raw_requested(chip, name, args);
			hm_nocopy = hm_nocopy_requested(chip, name, args);
			hm_ms_stencil = hm_metal_option(chip, name, args, "metal_ms_stencil");
			if (chip == 0x06050002u && !hm_ms_stencil) hm_print("metal-ms-stencil: off for %s\n", name);
			bool roundXR = hm_xr_round_requested(chip, name, args);
			hm_xr = roundXR || hm_metal_opt_in(chip, name, args, "metal_xr");
			arcturus_engine_enable_xr_round(roundXR);
			if (roundXR) hm_print("metal-xr: per-write rounding enabled for %s\n", name);
			if (hm_xr) hm_print("metal-xr: standalone 2D XR for %s\n", name);
			hm_nocopy_tex = hm_nocopy_tex_requested(chip, name, args);
			hm_host_astc = hm_host_astc_requested(chip, name, args);
			hm_astc_tight = hm_astc_tight_requested(chip, name, args);
			hm_astc_repack = hm_astc_repack_requested(chip, name, args);
			if (hm_astc_repack) hm_print("metal-astc: repack enabled for %s\n", name);
			hm_astc_guarded = hm_astc_tight && !strcmp(name, "astc_probe");
			hm_copy_log = hm_astc_tight || hm_metal_opt_in(chip, name, args, "metal_copy_log");
			if (hm_astc_tight) hm_print("metal-astc: tight enabled for %s guarded=%d\n", name, hm_astc_guarded);
			if (hm_host_astc) hm_print("metal-astc: native rows enabled for %s\n", name);
			if (hm_copy_log) hm_print("metal-copy: recording for %s\n", name);
			hm_upload_ro = hm_upload_ro_requested(chip, name, args);
			hm_upload_view = hm_upload_view_requested(chip, name, args);
			if (hm_upload_view) hm_print("metal-copy: blit source views enabled for %s\n", name);
			if (hm_upload_ro) hm_print("metal-upload: read-only sources enabled for %s\n", name);
			if (hm_nocopy_tex) hm_print("metal-nocopy-tex: enabled for %s\n", name);
			if (hm_nocopy) hm_print("metal-nocopy: enabled for %s\n", name);
			if (hm_metal_option(chip, name, args, "metal_vertex_stride")) {
				hm_dynamic_stride = hm_install_dynamic_stride();
				if (!hm_dynamic_stride) hm_print("metal-family: dynamic stride unavailable for %s\n", name);
			}
			hm_fetch_blend = hm_fetch_requested(chip, name, args);
			if (hm_fetch_blend) hm_print("metal-fetch-blend: enabled for %s, single-sample RGBA8/BGRA8\n", name);
			hm_inline = hm_queue_option(chip, name, args, false);
			hm_queue_qos = hm_queue_option(chip, name, args, true);
			if (hm_inline || hm_queue_qos) hm_print("queue: caller=%d qos=%d\n", hm_inline, hm_queue_qos);
		}
		hm_linkfc_on = hm_linkfc_requested(name, args);
		hm_linkscope_on = hm_linkscope_requested(chip, name, args);
		if (hm_linkscope_on) hm_print("metal-linkscope: enabled\n");
		if (hm_linkfc_on) hm_print("metal-linkfc: enabled limit=%u\n", (unsigned)HM_LINKFC_LIMIT);
		/* The compiler generation depends on the array lowering mode.
		 * Set it once using the kernel's chip ID, before pruning or warming. */
		/* On for the A650, as its vendor's driver does both; metal_frag_coord=0 and metal_tile_nowait=0 bring the old way
		 * back, =NAME leaves it to that process alone. A fragment's x and y without a barycentric, and in tiles only the
		 * events the vendor sends round a framebuffer fetch, no wait for idle (render::fragCoordAlone, render::tileWaits). */
		const char *mine = strcmp(name, "ArcFetch") == 0 ? getenv("ARC_ARGS") : NULL;
		hm_pass_merge = mine != NULL && strstr(mine, "metal_merge=") != NULL ? hm_metal_opt_in(chip, name, mine, "metal_merge") :
		    hm_metal_opt_in(chip, name, args, "metal_merge");
		hm_merge_stamps = (hm_pass_merge || hm_gmem_split30) && hm_vendor_way(chip, name, args, mine, "metal_merge_stamp");
		hm_merge_rename = hm_pass_merge && hm_rename_requested(chip, name, mine ? mine : args);
		if (hm_merge_rename) hm_print("metal-merge: private mask versions enabled for %s\n", name);
		if (hm_pass_merge) hm_print("metal-merge: passes into the same attachments joined in %s\n", name);
		const bool alone = hm_vendor_way(chip, name, args, mine, "metal_frag_coord");
		const bool nowait = hm_vendor_way(chip, name, args, mine, "metal_tile_nowait");
		/* (metal_mrt_count=0: all the outputs a stage declares counted, written or not, as Mesa does and as before) */
		const bool counted = hm_vendor_way(chip, name, args, mine, "metal_mrt_count");
		if (counted) arcturus_engine_set_mrt_count(1);
		if (hm_vendor_way(chip, name, args, mine, "metal_tile_quiet")) arcturus_engine_set_tile_quiet(1);
		hm_clear_around = hm_device_process(name) && hm_a650_way(chip, name, args, mine, "metal_clear_around", !strcmp(name, "backboardd"));
		if (hm_clear_around) hm_print("clear-around: A650 direct clear at submit enabled\n");
		hm_recorder = hm_device_process(name) && hm_a650_way(chip, name, args, mine, "metal_recorder", false);
		hm_recorder_turn = hm_recorder ? hm_passlog_number("metal_recorder_turn=", 0, 60000) * 1000 : 0;
		if (hm_recorder) hm_print("recorder: armed for %s turn_ms=%u!\n", name, hm_recorder_turn / 1000);
		hm_small_tile = hm_device_process(name) && hm_a650_way(chip, name, args, mine, "metal_small_tile", false);
		if (hm_small_tile) {
			hm_small_tile_max = hm_small_cap(args, mine, "metal_small_tile_max", 3);
			hm_small_draw_max = hm_small_cap(args, mine, "metal_small_tile_draws", 4);
			hm_print("small-tile: A650 single colour clear and draw requested max=%u draws=%u\n",
			    hm_small_tile_max, hm_small_draw_max);
		}
		hm_small_clear = chip == 0x06050002u && hm_metal_opt_in(chip, name,
		    mine && strstr(mine, "metal_small_clear=") ? mine : args, "metal_small_clear");
		/* metal_clear_2d_bit=1, metal_clear_2d_marker=1: a clear by the 2D engine as the vendor's driver writes it (off) */
		const unsigned clear2d = chip != 0x06050002u ? 0 :
		    (hm_metal_opt_in(chip, name, mine && strstr(mine, "metal_clear_2d_bit=") ? mine : args, "metal_clear_2d_bit") ? 1 : 0) |
		    (hm_metal_opt_in(chip, name, mine && strstr(mine, "metal_clear_2d_marker=") ? mine : args, "metal_clear_2d_marker") ? 2 : 0);
		if (clear2d) {
			arcturus_engine_set_clear_2d(clear2d);
			hm_print("clear-2d: %u (1 the word's bit 18, 2 the marker)\n", clear2d);
		}
		if (hm_small_clear) {
			arcturus_engine_set_small_clear(1);
			hm_print("small-clear: direct 3D enabled\n");
		}
		if (hm_metal_opt_in(chip, name, mine && strstr(mine, "metal_pass_trim=") ? mine : args, "metal_pass_trim")) {
			arcturus_engine_set_pass_trim(1);
			hm_print("metal-pass-trim: trimming redundant depth events in %s\n", name);
		}
		hm_glass_fold = hm_glass_fold_requested(chip, name, args);
		hm_glass_probe = hm_glass_probe_requested(chip, name, coverArgs);
		if (hm_glass_fold) hm_print("glass-fold: armed prefix=%u limit=%u\n", HM_GLASS_PREFIX, HM_GLASS_LIMIT);
		const unsigned wave = hm_fs_wave(chip, args, mine);
		if (wave != 0) {
			arcturus_engine_set_fs_waves(wave);
			hm_print("metal-fs-wave: %u in %s\n", wave, name);
		}
		if (alone) arcturus_engine_set_frag_coord(1);
		if (nowait) arcturus_engine_set_tile_waits(0);
		if (chip == 0x06050002u) {
			hm_print("metal-coord: %s in %s, a fetch in tiles %s, %s\n", alone ? "x and y alone" : "a barycentric with x and y",
			    name, nowait ? "without a wait for idle" : "with waits for idle", counted ? "written outputs counted" : "declared outputs counted");
		}
		const char *own = strcmp(name, "ArcFetch") == 0 ? getenv("ARC_ARGS") : NULL;
		int mask = hm_compat_mask(chip, name, own != NULL && strstr(own, "metal_compat=") != NULL ? own : args);
		if (mask >= 0) {
			unsigned flags = 0;
			hm_compat_stats = arcturus_engine_compiler_probe((unsigned)mask, &flags);
			hm_print("metal-compat: mask=0x%02x ir3=0x%x applied=%d\n", (unsigned)mask, flags, hm_compat_stats);
		}
		if (!(mask >= 0 && (mask & 0x20) && hm_compat_stats) &&
		    hm_split_locals_requested(chip, name, args) && !getenv("ARCTURUS_ENGINE_KEEP_SCRATCH") &&
		    setenv("ARCTURUS_ENGINE_SPLIT_LOCALS", "1", 1) == 0) {
			hm_print("split locals: enabled for %s\n", name);
		}
		SEL sel = @selector(supports32BitFloatFiltering);
		if (hm_fp32_native_requested(chip, name, args)) {
			/* In addition to the public device capability, Metal asks its
			 * feature-set query whether a float format is filterable. Answer
			 * both on our device. Do not rewrite a sampler or an AIR sample. */
			Class cls = [ArcturusDevice class], parent = class_getSuperclass(cls);
			SEL fmt = sel_getUid("isFloat32FilteringSupported");
			Method a = hm_fp32_query(parent, sel), b = hm_fp32_query(parent, fmt);
			if (!a || !b || class_getInstanceMethod(cls, sel) != a || class_getInstanceMethod(cls, fmt) != b) {
				hm_print("fp32-native: incompatible capability methods for %s\n", name);
				return;
			}
			bool device = class_addMethod(cls, sel, (IMP)hm_fp32_pair, method_getTypeEncoding(a));
			bool format = device && class_addMethod(cls, fmt, (IMP)hm_fp32_pair, method_getTypeEncoding(b));
			__atomic_store_n(&hm_fp32_pair_ready, device && format, __ATOMIC_RELEASE);
			hm_print("fp32-native: %s device=%d format=%d\n", name, device, format);
			return;
		}
		if (!hm_fp32_probe_requested(chip, name, args)) return;
		hm_fp32_probe = class_addMethod([ArcturusDevice class], sel, (IMP)hm_probe_float_filtering, "B@:");
		hm_print("fp32-probe: %s for ArcMPS\n", hm_fp32_probe ? "enabled" : "unable to install");
	});
}

- (instancetype)initWithAcceleratorPort:(io_service_t)port
{
	/* (hakios) the window server is shown the device, and the processes of hm_shown(): every other client of this
	 * image's Metal (SpringBoard through SiriUICore, mediaserverd, ...) finds pipeline libraries made for Apple's GPUs
	 * with no default.metallib beside them and aborts, while without a device it takes the road it takes today.
	 * Boot-arg metal_all=1: all. */
	{
		const char *name = getprogname();

		if (!hm_shown(name)) {
			HM_ONCE("%s is not shown the device: the window server is%s%s (metal_all=1: every process; "
			    "metal_procs=NAME,NAME: those too)\n", name ? name : "?", HM_SHOWN[0] ? ", and " : "", HM_SHOWN);
			return nil;     /* (not released: before -init, _MTLDevice's -dealloc reads what -init never set) */
		}
	}
	(void)hm_phases_on();
	hm_color_init();
	hm_library_stand_ins();
	ca_prof_start();
	/* (hakios) the window server's compiled stages kept on disk (arcturus-engine: compileStage's cache), so that a
	 * CoreAnimation shader compiled once is not compiled again by the next window server; and no listings.
	 * In /var/db, not /var/tmp: var_store (var_store=1 ufs_write=1) keeps /private/var across boots but leaves tmp
	 * out by design, so a cache in /var/tmp started empty at every boot and the first minute of every boot paid the
	 * 66 to 103 compiles again. A cache in the image (HM_CACHE_SEED, read-only, put there by
	 * tools/metal-cache-seed.sh from an earlier boot's) is looked in after it and never written. */
	/* (a process that may not use HM_CACHE_DIR -- the window server's sandbox, or one of hm_shown()'s that is not root --
	 * falls back on /var/tmp as before, and past a directory there that another user holds on one of its own: a cache
	 * for this boot only is better than none, and one shared with another user is worse than none) */
	/* (HM_CACHE_DIR made by the system for all, root's and sticky: this user's directory inside it, HM_CACHE_DIR/UID --
	 * hm_shared_cache_parent()) */
	{
		hm_cache_policy();
		char mine[64], shared[sizeof(HM_CACHE_DIR) + 16];
		const char *dir = NULL;
		const bool parent = hm_shared_cache_parent(HM_CACHE_DIR);

		snprintf(mine, sizeof(mine), "/var/tmp/arcturus-engine-cache-%u", (unsigned)geteuid());
		snprintf(shared, sizeof(shared), "%s/%u", HM_CACHE_DIR, (unsigned)geteuid());
		if (hm_own_cache_dir(parent ? shared : HM_CACHE_DIR, hm_cache_readonly)) {
			dir = parent ? shared : HM_CACHE_DIR;
		} else if (hm_own_cache_dir("/var/tmp/arcturus-engine-cache", hm_cache_readonly)) {
			dir = "/var/tmp/arcturus-engine-cache";
		} else if (hm_own_cache_dir(mine, hm_cache_readonly)) {
			dir = mine;
		}
		if (dir != NULL) {
			setenv("ARCTURUS_ENGINE_CACHE", dir, 0);
		} else if (!hm_cache_readonly) {
			HM_ONCE("shader cache: no writable directory selected (all three candidates unavailable)\n");
		}
	}
	{
		struct stat st;

		if (stat(HM_CACHE_SEED, &st) == 0 && S_ISDIR(st.st_mode)) {
			setenv("ARCTURUS_ENGINE_CACHE_SEED", HM_CACHE_SEED, 0);
		}
	}
	setenv("ARCTURUS_ENGINE_LISTING", "0", 0);
	hm_ensure_spi([self class]);
	hm_functions_encode_from_metadata();
	self = [super init];
	if (self == nil) {
		return nil;
	}
	_acceleratorService = port;
	if (port != IO_OBJECT_NULL) {
		IOObjectRetain(port);
	}
	/*
	 * No GPU, no device. arcturus-engine opens the kernel's HakiosGPU client, which exists only when the kernel has
	 * started the Adreno (boot-arg gpu=1, firmware in fw/). Returning nil here makes Metal skip the service -- its
	 * MTLRegisterDevices does so silently, which is why the reason is printed first -- and every process then takes
	 * the software road it takes today. The alternative, a device that exists and refuses every buffer, was measured
	 * worse than none: it lets CoreAnimation choose the Metal road and abort on it.
	 */
	_gpu = arcturus_engine_open();
	if (_gpu == NULL) {
		hm_print("no device: %s\n", arcturus_engine_error());
		[self release];
		return nil;
	}
	hm_shot_setup();   /* (metal_shots: before the process draws its first display list) */
	/* Without this the device inherits _MTLDevice's own name, "Apple GPU": true of the code, false of the hardware.
	 * The chip id is asked of the kernel (arcturus-engine reads it off the GPU's parameters), not written down. */
	const uint32_t chip = (uint32_t)arcturus_engine_gpu_id(_gpu);
	hm_device_policy(chip);
	arcturus_engine_device_set_page_stamps(_gpu, hm_merge_stamps);
	arcturus_engine_device_set_xr(_gpu, hm_xr);
	arcturus_engine_device_set_ms_stencil(_gpu, hm_ms_stencil);
	arcturus_engine_device_set_apple3(_gpu, hm_apple3_enabled());
	/* All Metal clients must decode the same kernel-selected layout. */
	char scanoutUBWC[8];
	if (chip == 0x06050002u) {
		const bool producer = getprogname() && !strcmp(getprogname(), "backboardd");
		bool shots = false;
		if (hm_boot_arg_value("fb_ubwc=", scanoutUBWC, sizeof(scanoutUBWC))) {
			if (!strcmp(scanoutUBWC, "1")) {
				arcturus_engine_device_set_scanout_ubwc(_gpu, 1);
				shots = producer;
			} else if (!strcmp(scanoutUBWC, "2")) {
				shots = arcturus_engine_device_auto_scanout(_gpu, producer);
				if (producer) hm_print("fb-ubwc: engine auto v=1 accepted=%u\n", (unsigned)shots);
			}
		}
		if (shots) {
			static dispatch_once_t shot;
			dispatch_once(&shot, ^{
				pthread_t t;
				int e = pthread_create(&t, NULL, hm_scanout_shots, NULL);
				if (e) hm_print("fb-ubwc: shot worker creation failed %d\n", e);
				else pthread_detach(t);
			});
		}
	}
	if (hm_trim_enabled) _trim = [[ArcturusTrim alloc] initWithGPU:_gpu];
	/* (the window server, once a boot, takes away the stages of other builds of the compiler, in the background: they
	 * can never be found again, and the cache lives in memory with the rest of /private/var) */
	if (strcmp(getprogname(), "backboardd") == 0) {
		static dispatch_once_t pruned;

		dispatch_once(&pruned, ^{
			dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
				const unsigned gone = arcturus_engine_cache_prune();

				if (gone != 0) {
					hm_print("the stage cache: %u stages of other builds of the compiler taken away\n", gone);
				}
				hm_prewarm_start();
			});
		});
	}
	_hmMaxSamples = hm_device_sample_limit(chip);
	_name = [[NSString alloc] initWithFormat:@"%s (Arcturus Engine 2.0, chip %#x)", arcturus_engine_chip_name(chip), chip];
	/* The struct -targetDeviceInfo answers by pointer, filled once here where nobody can have asked yet: the name
	 * with its spaces removed is Apple's own rule for a device that does not answer, and the bytes are copied into
	 * the object because the pointer is handed out for as long as the device lives. */
	snprintf(_targetName, sizeof(_targetName), "%s",
		 [[_name stringByReplacingOccurrencesOfString:@" " withString:@""] UTF8String]);
	_target.target = 0;
	_target.version = 0;
	_target.name = _targetName;
	hm_print("device: %s on IOAcceleratorES service %#x; the compiler is %s; feature profile 1 (Apple1, Apple2 and "
		 "Common1); pipelines.%s is the precompiled pipeline library the framework will look for and not find\n",
		 [_name UTF8String], (unsigned)port,
		 arcturus_engine_has_compiler() ? "in this build" : "NOT in this build (make ios MESA=1): every pipeline will be refused",
		 _targetName);
	hm_print("cache: chip=0x%08x generation=%08x\n", chip, arcturus_engine_cache_generation());
	if (hm_fps_on()) hm_print("msaa: maximum %u samples per pixel\n", _hmMaxSamples);
	hmd_install();
	if (hm_poster) hm_poster_start();
	return self;
}

- (void)dealloc
{
	if (_trim) {
		[_trim invalidate];
		[_trim release];
	}
	if (_gpu != NULL) {
		arcturus_engine_close(_gpu);
	}
	if (_acceleratorService != IO_OBJECT_NULL) {
		IOObjectRelease(_acceleratorService);
	}
	[_name release];
	[_architecture release];
	[super dealloc];
}

- (arcturus_engine_device *)hakiosDevice { return _gpu; }

/* The profile is what -[_MTLDevice initLimits] switches on: measured on the phone, 0, 1 and 4 to 9 fill the limits
 * table and 2, 3 and 10 to 12 abort inside Apple on _limits.maxColorAttachments > 0. 0 claims only Apple1 and Common1
 * in -supportsFamily:, and that cost SpringBoard its life: MPSDevice::GetMPSDevice asks for Apple8 down to Apple2
 * (1008 .. 1002) and, with none, MPSKernel's init reports "device is not supported" through MTLReportFailure, which
 * aborts -- from the Siri orb SpringBoard builds at startup (logs/202838-run.log, seven crashes in a row). 1 claims
 * Apple1, Apple2 and Common1 (measured: the line at the first queue), the least that MPS takes; the render test passes
 * as with 0, and SpringBoard then finishes its startup and stays up (logs/203759-run.log). What Apple2 promises beyond
 * Apple1 that is not served -- ASTC, say -- is refused where it is asked for, by name, as everything else is. */
- (NSUInteger)featureProfile
{
	/*
	 * Boot-arg metal_profile=NAME:N gives the process NAME profile N instead (an experiment, one process at a time):
	 * Weather's VFX asks for Apple3 to Apple5 and Metal3 and, told no, never loads its scene -- the sky is a gradient
	 * with no clouds. Which profile serves it, and what it then asks that is not served, is what this measures.
	 */
	static long asked = -2;

	if (asked == -2) {
		char args[1024] = "";
		size_t size = sizeof(args) - 1;
		const char *name = getprogname(), *at;

		asked = -1;
		if (name != NULL && sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 && (at = strstr(args, "metal_profile=")) != NULL) {
			size_t length = strlen(name);

			at += strlen("metal_profile=");
			if (strncmp(at, name, length) == 0 && at[length] == ':') {
				asked = strtol(at + length + 1, NULL, 10);
				HM_ONCE("%s is given feature profile %ld (metal_profile=)\n", name, asked);
			}
		}
	}
	return asked >= 0 ? (NSUInteger)asked : 1;
}

/*
 * Argument buffers: the base class answers Tier1 from the profile's limits. What is served here is more than that --
 * a draw or dispatch reads the buffer's words when it is recorded and binds the textures, samplers and buffers they name
 * by gpuResourceID / address (ArcturusArgumentEncoder, arcturus-engine's bindArgumentBuffers) -- and Weather's VFX will
 * not load its scene below Tier2. Boot-arg metal_argbuf=NAME answers Tier2 to that one process, to see what it then asks.
 */
- (MTLArgumentBuffersTier)argumentBuffersSupport
{
	static int tier2 = -1;

	if (tier2 < 0) {
		char args[1024] = "";
		size_t size = sizeof(args) - 1;
		const char *name = getprogname(), *at;

		tier2 = 0;
		if (name != NULL && sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 && (at = strstr(args, "metal_argbuf=")) != NULL) {
			size_t length = strlen(name);

			at += strlen("metal_argbuf=");
			tier2 = strncmp(at, name, length) == 0 && (at[length] == ' ' || at[length] == ',' || at[length] == 0);
			if (tier2) {
				HM_ONCE("%s is told argument buffers Tier2 (metal_argbuf=)\n", name);
			}
		}
	}
	return tier2 ? MTLArgumentBuffersTier2 : MTLArgumentBuffersTier1;
}

/* Not measured: nothing has asked the kernel what one allocation may be. It only has to be non-zero for initLimits
 * to accept it; a buffer longer than the kernel gives is refused at -newBufferWithLength:options:, with the reason. */
- (uint64_t)maxBufferLength { return 256ULL << 20; }

/* profile 0's own maxVertexAmplificationCount is 1 */
- (BOOL)supportsVertexAmplificationCount:(NSUInteger)count { return count <= 1; }

/* No render target here is rotated: the RB writes rows as they lie, and a turned framebuffer is drawn upright and laid
 * in by the 2D engine (-newTextureWithDescriptor:iosurface:plane:). backboardd does not ask this before it makes one --
 * it set rotation 3 over the display surface with NO answered here as well -- so the answer is the truth for whoever
 * does ask, not what keeps backboardd going. */
- (BOOL)supportsRenderTargetTextureRotation { return NO; }
/* the extended-range formats (550-555): -[CAMetalLayer setPixelFormat:] raises "unsupported extended range format" for
 * them unless the layer's device answers YES (layer_private_check_pixel_format), and ClockKitUI's quad views ask for
 * one on a wide-gamut screen -- the Astronomy wallpaper ended in that exception at every launch, 614 times a boot.
 * Served by the core as BGRA8 or half floats (texture.hpp says how). */
- (BOOL)supportsExtendedXR { return YES; }
- (BOOL)supportsExtendedXR10Formats { return YES; }

/* where a texture over a buffer's bytes may start, and its rows' pitch: what the texture processor takes from memory as
 * it lies (-[ArcturusBuffer newTextureWithDescriptor:offset:bytesPerRow:]). IconRendering lays its textures out by
 * these; the zeros a missing method returned told it any offset would do. */
- (NSUInteger)minimumLinearTextureAlignmentForPixelFormat:(MTLPixelFormat)format { (void)format; return 64; }
- (NSUInteger)minimumTextureBufferAlignmentForPixelFormat:(MTLPixelFormat)format { (void)format; return 64; }

/* The answer that cannot be nil: see the header. A zeroed struct with an empty name is what Metal's own second cache
 * (the one for `functions`) builds for itself, which is the measurement that says this shape is acceptable; the pipeline
 * cache file then fails to open, Metal fills an NSError "Could not open pipeline cache file" and QuartzCore carries on. */
- (const struct MTLTargetDeviceArch *)targetDeviceInfo
{
	if (_target.name == NULL) {
		_target.name = _targetName;   /* an object built with plain -init: the array is zeroed, so it spells "" */
	}
	HM_ONCE("targetDeviceInfo was asked for (pipelines.%s); answered with a real struct because _MTLDevice's own "
		"answer is a NULL its caller dereferences\n", _target.name);
	return &_target;
}

/*
 * iOS 26 and 27 ask this where 16.5 asked -targetDeviceInfo: +[MTLLoader sliceIDForDevice:legacyDriverVersion:
 * airntDriverVersion:] sends -targetDeviceArchitecture and asserts "Target device architecture is nil" on a nil -- the
 * first thing backboardd's CoreAnimation did with a device of ours on iOS 26, 117 ms into its life (measured with the
 * first generation's plug-in, components/metal/src/metal_driver.m, whose answer this is). The answer is Metal's own
 * MTLTargetDeviceArchitecture, of which the loader reads the cpu type and subtype (the slice of a binary archive to
 * take) and the driver version: a cpu type of 0 is no Apple GPU's, so every precompiled slice misses and each pipeline
 * is compiled from its AIR, which is what this driver does anyway.
 */
- (id)targetDeviceArchitecture
{
	if (_architecture == nil) {
		Class arch = NSClassFromString(@"MTLTargetDeviceArchitecture");
		id a = arch != Nil ? [[arch alloc] init] : nil;

		if ([a respondsToSelector:sel_getUid("setCpuType:")]) {
			((void (*)(id, SEL, uint32_t))objc_msgSend)(a, sel_getUid("setCpuType:"), 0);
		}
		if ([a respondsToSelector:sel_getUid("setSubType:")]) {
			((void (*)(id, SEL, uint32_t))objc_msgSend)(a, sel_getUid("setSubType:"), 0);
		}
		if ([a respondsToSelector:sel_getUid("setDriverVersion:")]) {
			((void (*)(id, SEL, uint64_t))objc_msgSend)(a, sel_getUid("setDriverVersion:"), 0);
		}
		_architecture = a;
		hm_print("targetDeviceArchitecture answers %s (cpu type 0: no precompiled slice is this device's)\n",
			 a != nil ? "a MTLTargetDeviceArchitecture" : "NIL: Metal has no such class here");
	}
	return _architecture;
}

- (NSString *)name { return _name != nil ? _name : @"Adreno (arcturus-engine; no GPU)"; }

/* what, then the images and offsets of the calls that led here: for finding whose object a refusal or a free is */
static void
hm_print_callers(const char *what)
{
	void *frames[12];
	int n = backtrace(frames, 12);
	char line[1024];
	size_t at = (size_t)snprintf(line, sizeof(line), "%s", what);

	for (int i = 2; i < n && at < sizeof(line) - 64; i++) {
		Dl_info info;
		if (dladdr(frames[i], &info) != 0 && info.dli_fname != NULL) {
			const char *base = strrchr(info.dli_fname, '/');
			at += (size_t)snprintf(line + at, sizeof(line) - at, " %s+%#lx", base != NULL ? base + 1 : info.dli_fname,
					       (unsigned long)((uintptr_t)frames[i] - (uintptr_t)info.dli_fbase));
		}
	}
	hm_print("%s\n", line);
}

/* A pipeline library (a .pipelinelib directory: pipelines.desc naming each pipeline's functions, formats and state, and
 * one file of compiled pipelines per Apple GPU) is how ActivityRingsUI -- the Fitness widget's rings -- and QuartzCore
 * build their pipelines: -newRenderPipelineStateWithName:... turns pipelines.desc into an ordinary descriptor and hands
 * it to -newRenderPipelineStateWithDescriptor:options:reflection:error:, which this plug-in serves from the functions.
 * Metal's loader will not get that far without a compiled-pipeline file for this GPU, which no library has: it fails
 * with "Could not open pipeline cache file: <path>", the widget gets nil and draws with no pipeline.
 *
 * So the library is opened again from a copy of its directory in this process's temporary directory: pipelines.desc,
 * functions and the .metallib files beside it as symbolic links, and as the missing file an empty cache that Metal's own
 * _MTLPipelineCache writes (readOnly:NO, then -write), so no byte of its format is spelled here. An empty cache answers
 * every lookup with a miss, which is the truth: nothing is precompiled for this GPU. */
- (id)newPipelineLibraryWithFilePath:(NSString *)path error:(NSError **)error
{
	NSError *first = nil;
	id library = [super newPipelineLibraryWithFilePath:path error:&first];
	NSString *message, *missing, *mirror, *parent;
	NSFileManager *fm = [NSFileManager defaultManager];
	NSRange at;
	Class cacheClass = NSClassFromString(@"_MTLPipelineCache");
	id cache;

	if (library != nil || path == nil) {
		if (error != NULL) *error = first;
		return library;
	}
	message = [first localizedDescription];
	at = message != nil ? [message rangeOfString:@"Could not open pipeline cache file: "] : NSMakeRange(NSNotFound, 0);
	if (at.location == NSNotFound || cacheClass == Nil) {
		/* no pipelines.desc is a directory that is no pipeline library (mediaserverd asks of a .bundle holding a
		 * default.metallib alone): Metal's own answer, as an Apple GPU would get, and nothing this device lacks */
		const BOOL notALibrary = message != nil && [message rangeOfString:@"pipelines.desc"].location != NSNotFound;
		hm_print("%s a pipeline library at %s: %s\n", notALibrary ? "no" : "refused:", [path fileSystemRepresentation],
			 message != nil ? [message UTF8String] : "no reason given");
		if (error != NULL) *error = first;
		return nil;
	}
	missing = [[message substringFromIndex:NSMaxRange(at)] lastPathComponent];
	parent = [path stringByDeletingLastPathComponent];
	mirror = [[NSTemporaryDirectory() stringByAppendingPathComponent:@"hakios-pipelinelib"]
		  stringByAppendingPathComponent:[NSString stringWithFormat:@"%lx", (unsigned long)[path hash]]];
	NSString *frame = [mirror stringByAppendingPathComponent:[parent lastPathComponent]];
	NSString *copy = [frame stringByAppendingPathComponent:[path lastPathComponent]];
	[fm createDirectoryAtPath:copy withIntermediateDirectories:YES attributes:nil error:NULL];
	/* the library's own files, and the libraries its descriptions name, which are found beside it */
	for (NSString *entry in [fm contentsOfDirectoryAtPath:path error:NULL]) {
		if ([entry isEqualToString:@"pipelines.desc"] || [entry isEqualToString:@"functions"]) {
			[fm createSymbolicLinkAtPath:[copy stringByAppendingPathComponent:entry]
				 withDestinationPath:[path stringByAppendingPathComponent:entry] error:NULL];
		}
	}
	for (NSString *entry in [fm contentsOfDirectoryAtPath:parent error:NULL]) {
		if ([[entry pathExtension] isEqualToString:@"metallib"]) {
			[fm createSymbolicLinkAtPath:[frame stringByAppendingPathComponent:entry]
				 withDestinationPath:[parent stringByAppendingPathComponent:entry] error:NULL];
		}
	}
	/* QuartzCore's of this image (the iPhone X's) has no default.metallib beside it; the one made of its own functions
	 * file (hakios: merge_metallib.py, the four uber shaders, one variant each -- hm_bitcode_for() picks the variant a
	 * pipeline needs) stands in for it, from where the image puts it */
	NSString *ours = @HM_IMAGE_ROOT "/share/ca-share/QuartzCore-default.metallib";
	NSString *beside = [frame stringByAppendingPathComponent:@"default.metallib"];
	if ([path rangeOfString:@"QuartzCore.framework"].location != NSNotFound && ![fm fileExistsAtPath:beside] &&
	    [fm fileExistsAtPath:ours]) {
		[fm createSymbolicLinkAtPath:beside withDestinationPath:ours error:NULL];
		hm_print("QuartzCore's pipeline library is given %s as its default.metallib\n", [ours fileSystemRepresentation]);
	}
	NSString *cachePath = [copy stringByAppendingPathComponent:missing];
	if (![fm fileExistsAtPath:cachePath]) {
		cache = ((id (*)(id, SEL, NSString *, BOOL, const struct MTLTargetDeviceArch *))objc_msgSend)(
			[cacheClass alloc], sel_registerName("initWithFilePath:readOnly:deviceInfo:"), cachePath, NO, [self targetDeviceInfo]);
		if (cache != nil && [cache respondsToSelector:sel_registerName("write")]) {
			((void (*)(id, SEL))objc_msgSend)(cache, sel_registerName("write"));
		}
		[cache release];
	}
	NSError *second = nil;
	library = [super newPipelineLibraryWithFilePath:copy error:&second];
	hm_print("a pipeline library at %s had no %s; opened through %s with an empty cache ArcturusEngine wrote: %s\n",
		 [path fileSystemRepresentation], [missing UTF8String], [copy fileSystemRepresentation],
		 library != nil ? "it opened" : (second != nil ? [[second localizedDescription] UTF8String] : "nil, no reason given"));
	if (error != NULL) *error = library != nil ? nil : (second != nil ? second : first);
	return library;
}

- (uint64_t)registryID
{
	uint64_t entry = 0;

	if (_acceleratorService != IO_OBJECT_NULL && IORegistryEntryGetRegistryEntryID(_acceleratorService, &entry) == KERN_SUCCESS) {
		return entry;
	}
	return 0;
}

/* true of this SoC: the GPU reads the same DRAM the processor does, and every buffer here is mapped on both sides */
- (BOOL)hasUnifiedMemory { return YES; }

/* CoreImage sizes its caches by these two (asked in iconservicesagent at its first context): all of the phone's memory
 * is shared with the GPU and none of it is the GPU's alone, as hasUnifiedMemory says. The zeros a missing method gave
 * told it the GPU had no memory at all. */
- (uint64_t)sharedMemorySize
{
	uint64_t bytes = 0;
	size_t size = sizeof(bytes);

	return sysctlbyname("hw.memsize", &bytes, &size, NULL, 0) == 0 ? bytes : 0;
}
- (uint64_t)dedicatedMemorySize { return 0; }

/* the GPU memory this device has allocated and not given back (arcturus-engine counts every buffer it asks the kernel
 * for); Resident Evil 4 sizes what it keeps resident by it */
- (NSUInteger)currentAllocatedSize
{
	return _gpu != NULL ? (NSUInteger)arcturus_engine_device_allocated_bytes(_gpu) : 0;
}

/* 1024 is the A6xx threadgroup limit and the NDRANGE fields' width (arcturus-engine's compute::kMaxLocalThreads); each
 * dimension alone may be that large, the product may not, and the dispatch refuses one that is, by name */
- (MTLSize)maxThreadsPerThreadgroup { return MTLSizeMake(1024, 1024, 1024); }

/* --- command queues --- */

/* Apple's own -newCommandQueue and -newCommandQueueWithMaxCommandBufferCount: build a descriptor and end here. The
 * base class validates the descriptor and refuses nil, so a direct call with nil gets one made for it. The descriptor
 * class is private in iOS 16.5 (the SDK only forward-declares it), so it is taken from the runtime by name. */
- (id)newCommandQueueWithDescriptor:(id)descriptor
{
	{
		/* what the profile makes the base class claim, once: the families an MPS or a CoreAnimation decides by (asked at the
		 * first queue, not in init: the base class answers from limits MTLAddDevice has not filled yet there -- a NULL read) */
		static const NSInteger families[] = { 1001, 1002, 1003, 1004, 1005, 1006, 1007, 1008, 1009, 2001, 2002, 3001, 3002, 3003, 5001 };
		char yes[160] = "";

		for (size_t i = 0; i < sizeof(families) / sizeof(families[0]); i++) {
			if ([(id<MTLDevice>)self supportsFamily:(MTLGPUFamily)families[i]]) {
				char one[8];

				snprintf(one, sizeof(one), " %ld", (long)families[i]);
				strlcat(yes, one, sizeof(yes));
			}
		}
		HM_ONCE("feature profile %lu: supportsFamily answers YES for%s; maxColorAttachments-limited features follow it\n",
			(unsigned long)[self featureProfile], yes[0] ? yes : " none");
	}
	id use = descriptor;

	if (use == nil) {
		Class cls = objc_getClass("MTLCommandQueueDescriptor");

		use = cls != Nil ? [[[cls alloc] init] autorelease] : nil;
		if (use == nil) {
			hm_print("refused: a command queue: no MTLCommandQueueDescriptor class in this Metal to build one from\n");
			return nil;
		}
	}
	return [[ArcturusCommandQueue alloc] initWithHakiosDevice:self descriptor:use];
}

- (id)newCommandQueue { return [self newCommandQueueWithDescriptor:nil]; }

- (id)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)count
{
	Class cls = objc_getClass("MTLCommandQueueDescriptor");
	id descriptor = cls != Nil ? [[[cls alloc] init] autorelease] : nil;

	if (descriptor != nil && [descriptor respondsToSelector:@selector(setMaxCommandBufferCount:)]) {
		((void (*)(id, SEL, NSUInteger))objc_msgSend)(descriptor, @selector(setMaxCommandBufferCount:), count);
	}
	return [self newCommandQueueWithDescriptor:descriptor];
}

/* --- buffers --- */

/* every allocation here is one kind of memory -- shared, write-combined -- and the buffer says so; the options are
 * read for what cannot be given, so that a request for private storage is not silently given something else */
- (id)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options
{
	HM_MAIN_TIMED("newBufferWithLength");
	if ((options & MTLResourceStorageModeMask) == MTLResourceStorageModePrivate) {
		HM_ONCE("a buffer was asked for with private storage; every buffer here is shared memory, and that is what "
			"is given (the GPU reads the same pages the processor maps)\n");
	}
	return [[ArcturusBuffer alloc] initWithHakiosDevice:self length:length];
}

- (id)newBufferWithBytes:(const void *)bytes length:(NSUInteger)length options:(MTLResourceOptions)options
{
	HM_MAIN_TIMED("newBufferWithBytes");
	if ((options & MTLResourceStorageModeMask) == MTLResourceStorageModePrivate) {
		HM_ONCE("a buffer was asked for with private storage; every buffer here is shared memory, and that is what "
			"is given (the GPU reads the same pages the processor maps)\n");
	}
	ArcturusBuffer *buffer = [[ArcturusBuffer alloc] initWithHakiosDevice:self length:length zero:NO];

	if (buffer != nil && bytes != NULL && [buffer contents] != NULL) {
		memcpy([buffer contents], bytes, length);
	}
	return buffer;
}

/* IMX582 lease. Do not call the public no-copy API: its fallback copies
 * the RAW image and a shader binding can promote an upload to a new BO.
 * The last page is partial, so hostBo requests read-only on the FIRST
 * attempt. The texture retains that BO. The caller owns the lease until
 * completion. This selector never promotes or retries with copied data. */
- (id)newHakiosRAW10Texture:(const void *)raw length:(NSUInteger)bytes
{
	if (!hm_cam_raw || !raw || ((uintptr_t)raw & 16383u) || bytes != 5008u * 3000u) return nil;
	MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR32Uint
	    width:5008 height:750 mipmapped:NO];
	desc.usage = MTLTextureUsageShaderRead;
	if (!desc) return nil;
	int ro = 0;
	arcturus_engine_buffer *b = arcturus_engine_buffer_new_upload(_gpu, (void *)raw, bytes, NULL, NULL, &ro);
	if (!b) return nil;
	arcturus_engine_texture *rawView = ro ? arcturus_engine_texture_new_buffer(b, MTLTextureType2D, MTLPixelFormatR32Uint,
	    5008, 750, MTLTextureUsageShaderRead, 0, 4u * 5008u) : NULL;
	arcturus_engine_buffer_free(b);
	if (!rawView) return nil;
	return [[ArcturusTexture alloc] initWithHakiosDevice:self texture:rawView descriptor:desc usage:MTLTextureUsageShaderRead];
}

/* Boot-arg metal_nocopy (=0 to disable, =NAME to restrict on A650): the application's own pages are the buffer, as Metal
 * promises: the kernel wires them and gives them to the GPU (kHakiosHost). Without it, or when the kernel does not take
 * them, the bytes are copied into GPU memory as the buffer is made, and the deallocator is kept and called when
 * the buffer goes, as Metal promises. What the copy loses is the sharing: a write by the GPU is not seen in the caller's
 * pages, nor a later write by the caller in the GPU's. QuartzCore's one caller (CA::OGL::MetalContext::
 * copy_image_to_texture) wraps a decoded image to blit it into a texture at once, which loses neither; refusing it had
 * left those textures as whatever memory they were given. */
- (id)newBufferWithBytesNoCopy:(void *)bytes length:(NSUInteger)length options:(MTLResourceOptions)options
		   deallocator:(void (^)(void *, NSUInteger))deallocator
{
	ArcturusBuffer *buffer = nil;

	if (hm_nocopy && bytes != NULL && length != 0) {
		buffer = [[ArcturusBuffer alloc] initWithHakiosDevice:self host:bytes length:length deallocator:deallocator];
		if (buffer != nil) {
			HM_ONCE("a no-copy buffer of %lu bytes: the program's own pages, nothing copied\n", (unsigned long)length);
			return buffer;
		}
	}
	buffer = [self newBufferWithBytes:bytes length:length options:options];
	if (hm_copy_log && buffer && bytes) hm_copy_event(hm_nocopy ? "host-buffer-rejected" : "host-buffer-off", length);
	HM_ONCE("a no-copy buffer was asked for; its bytes are copied into GPU memory, so neither side sees the other's later "
		"writes\n");
	if (buffer != nil && deallocator != nil) {
		[buffer hakiosSetDeallocator:deallocator bytes:bytes length:length];
	}
	return buffer;
}

/* the layout of a texture's bytes as -newTextureWithBytesNoCopy: here reads them (ArcturusTextureLayout says what) */
- (id)newTextureLayoutWithDescriptor:(MTLTextureDescriptor *)descriptor isHeapOrBufferBacked:(BOOL)backed
{
	unsigned bw, bh, bytes;

	(void)backed;
	if (descriptor == nil || !arcturus_engine_format_block((unsigned)[descriptor pixelFormat], &bw, &bh, &bytes) ||
	    ([descriptor textureType] != MTLTextureType2D && [descriptor textureType] != MTLTextureType1D) || [descriptor arrayLength] != 1 ||
	    [descriptor depth] != 1) {
		hm_print("refused: a texture layout for pixel format %lu, type %lu: a 1D or 2D texture of a format this device serves\n",
			 (unsigned long)[descriptor pixelFormat], (unsigned long)[descriptor textureType]);
		return nil;
	}
	return [[ArcturusTextureLayout alloc] initWithDescriptor:descriptor blockW:bw blockH:bh bytes:bytes];
}

/* metal_nocopy_tex=NAME limits direct import of tight 2D rows to one client.
 * A failed import leaves ownership here. Keep the previous length/height
 * convention for copied rows and the packed block layout for levels. */
- (id)newTextureWithBytesNoCopy:(void *)bytes length:(NSUInteger)length descriptor:(MTLTextureDescriptor *)descriptor
		   deallocator:(void (^)(void *, NSUInteger))deallocator
{
	const struct hm_host_texture host = { bytes, length, deallocator };
	ArcturusTexture *texture = hm_nocopy_tex ? [self hakiosNewTextureWithDescriptor:descriptor host:&host] :
						 [self newTextureWithDescriptor:descriptor];
	NSUInteger height = [descriptor height], width = [descriptor width];
	NSUInteger pitch = height != 0 ? length / height : 0;
	unsigned bw = 1, bh = 1, bytesPer = 0;

	if (texture == nil) {
		return nil;   /* refused by name in -newTextureWithDescriptor: */
	}
	if (hm_nocopy_tex) {
		if (arcturus_engine_texture_is_host([texture hakiosTexture])) {
			if (hm_astc_tight && width == 1080 && height == 2400 && [descriptor pixelFormat] == MTLPixelFormatASTC_4x4_LDR) {
				static atomic_uint mapped;
				hm_print("metal-astc: tight mapped row=%lu rows=600 payload=2592000 length=%lu guarded=%d seq=%u\n",
				    (unsigned long)arcturus_engine_texture_bytes_per_row([texture hakiosTexture]), (unsigned long)length,
				    hm_astc_guarded, atomic_fetch_add(&mapped, 1) + 1);
			} else if (hm_host_astc && ([descriptor pixelFormat] == MTLPixelFormatASTC_4x4_LDR ||
			    [descriptor pixelFormat] == MTLPixelFormatASTC_4x4_sRGB)) {
				HM_ONCE("metal-astc: mapped %lux%lu length=%lu\n", (unsigned long)width, (unsigned long)height, (unsigned long)length);
			}
			HM_ONCE("metal-nocopy-tex: mapped %lux%lu, %lu bytes\n", (unsigned long)width, (unsigned long)height, (unsigned long)length);
			return texture;
		}
		if (hm_upload_ro && width == 1080 && height == 2400 &&
		    arcturus_engine_format_block((unsigned)[descriptor pixelFormat], &bw, &bh, &bytesPer) && bw && bh) {
			/* length includes any allocation padding. For block formats the
			 * copied layout uses block rows, not length / pixel height. */
			const NSUInteger row = ((width + bw - 1) / bw) * bytesPer;
			const NSUInteger rows = (height + bh - 1) / bh;
			HM_ONCE("metal-upload: texture 1080x2400 fmt=%lu type=%lu storage=%lu levels=%lu usage=%lu block=%ux%ux%u tight=%lu rows=%lu bytes=%lu aligned64=%u page16=%u\n",
			    (unsigned long)[descriptor pixelFormat], (unsigned long)[descriptor textureType],
			    (unsigned long)[descriptor storageMode], (unsigned long)[descriptor mipmapLevelCount],
			    (unsigned long)[descriptor usage], bw, bh, bytesPer, (unsigned long)row, (unsigned long)rows,
			    (unsigned long)length, (unsigned)(!(row & 63)), (unsigned)(!((uintptr_t)bytes & 16383)));
		}
		if (!hm_astc_repack || width != 1080 || height != 2400 || [descriptor pixelFormat] != MTLPixelFormatASTC_4x4_LDR)
			HM_ONCE("metal-nocopy-tex: copy fallback %lux%lu, %lu bytes\n", (unsigned long)width, (unsigned long)height, (unsigned long)length);
	}
	/* a compressed format, or levels: the bytes are in the layout -newTextureLayoutWithDescriptor: described (each level
	 * in turn, rows of blocks packed tight), as ImageIO staged them through it */
	if (arcturus_engine_format_block((unsigned)[descriptor pixelFormat], &bw, &bh, &bytesPer) && (bw > 1 || bh > 1 || [descriptor mipmapLevelCount] > 1)) {
		const NSUInteger levels = MAX([descriptor mipmapLevelCount], (NSUInteger)1);
		NSUInteger offset, row, rows;

		/* (one image a level is what the layout describes: an array's other slices or a volume's planes have no place) */
		if ([descriptor textureType] != MTLTextureType1D && [descriptor textureType] != MTLTextureType2D) {
			hm_print("refused: no-copy layout is only defined for 1D and 2D textures\n");
			[texture release];
			return nil;
		}
		hm_tight_level(width, height, levels, bw, bh, bytesPer, levels, &offset, &row, &rows);
		if (bytes == NULL || length < offset) {
			hm_print("refused: a no-copy %s texture of %lux%lu, %lu levels over %lu bytes: its layout takes %lu\n", bw > 1 ? "compressed" : "mipmapped",
				 (unsigned long)width, (unsigned long)height, (unsigned long)levels, (unsigned long)length, (unsigned long)offset);
			[texture release];
			return nil;
		}
		const BOOL wallpaper = width == 1080 && height == 2400 && [descriptor pixelFormat] == MTLPixelFormatASTC_4x4_LDR;
		static atomic_uint astcSerial;
		const unsigned serial = wallpaper ? atomic_fetch_add(&astcSerial, 1) + 1 : 0;
		const NSUInteger payload = offset;
		const uint64_t began = wallpaper ? hm_now_us() : 0;
		const char *fallback = "block-pitch";
		if (wallpaper && hm_astc_repack) {
			fallback = "descriptor";
			if (levels == 1 && [descriptor textureType] == MTLTextureType2D && [descriptor arrayLength] == 1 &&
			    [descriptor sampleCount] == 1 && [descriptor storageMode] == MTLStorageModeShared &&
			    [descriptor usage] == MTLTextureUsageShaderRead) {
				int result = arcturus_engine_texture_repack_astc(_gpu, [texture hakiosTexture], bytes, length);
				if (result < 0) {
					hm_print("metal-astc: STOP reason=%s\n", arcturus_engine_error());
					[texture release];
					return nil;
				}
				if (result) {
					const uint64_t elapsed = hm_now_us() - began;
					if (hm_history) hm_origin_store([texture hakiosTexture], NULL, 0, "astc-repack");
					if (deallocator != nil) [texture hakiosSetDeallocator:deallocator bytes:bytes length:length];
					hm_print("metal-astc: path=gpu reason=block-pitch bytes=2592000 src=4320 dst=5120 blits=2 seq=%u us=%llu\n",
					    serial, (unsigned long long)elapsed);
					return texture;
				}
				fallback = arcturus_engine_error();
			}
		}
		/* lastError is thread local and replaceRegion may change it. */
		char reason[48];
		if (wallpaper) snprintf(reason, sizeof(reason), "%s", levels > 1 ? "texture-levels" : fallback);
		for (NSUInteger l = 0; l < levels; l++) {
			hm_tight_level(width, height, levels, bw, bh, bytesPer, l, &offset, &row, &rows);
			[(id<MTLTexture>)texture replaceRegion:MTLRegionMake2D(0, 0, MAX(width >> l, (NSUInteger)1), MAX(height >> l, (NSUInteger)1))
						   mipmapLevel:l withBytes:(const uint8_t *)bytes + offset bytesPerRow:row];
		}
		if (wallpaper) {
			const uint64_t elapsed = hm_now_us() - began;
			hm_print("metal-astc: path=cpu reason=%s bytes=%lu src=4320 dst=%lu blits=0 seq=%u us=%llu\n",
			    reason, (unsigned long)payload, (unsigned long)arcturus_engine_texture_bytes_per_row([texture hakiosTexture]),
			    serial, (unsigned long long)elapsed);
		}
		if (hm_copy_log) {
			const NSUInteger tight = ((width + bw - 1) / bw) * bytesPer;
			hm_copy_event(levels > 1 ? "texture-levels" :
			    (hm_astc_tight && width == 1080 && height == 2400 && [descriptor pixelFormat] == MTLPixelFormatASTC_4x4_LDR) ?
			    "tight-import-rejected" : (tight & 63) ? "block-pitch" : "block-not-imported", payload);
		}
		if (deallocator != nil) {
			[texture hakiosSetDeallocator:deallocator bytes:bytes length:length];
		}
		return texture;
	}
	if (bytes == NULL || pitch < width * arcturus_engine_texture_bytes_per_pixel([texture hakiosTexture])) {
		hm_print("refused: a no-copy texture of %lux%lu over %lu bytes: rows of %lu bytes do not hold the width\n",
			 (unsigned long)width, (unsigned long)height, (unsigned long)length, (unsigned long)pitch);
		[texture release];
		return nil;
	}
	if (hm_copy_log) hm_copy_event(hm_nocopy_tex ? "linear-not-imported" : "host-texture-off",
	    width * height * arcturus_engine_texture_bytes_per_pixel([texture hakiosTexture]));
	HM_ONCE("a no-copy texture was asked for; its bytes are copied into GPU memory, so neither side sees the other's later writes\n");
	[(id<MTLTexture>)texture replaceRegion:MTLRegionMake2D(0, 0, width, height) mipmapLevel:0 withBytes:bytes bytesPerRow:pitch];
	if (deallocator != nil) {
		[texture hakiosSetDeallocator:deallocator bytes:bytes length:length];
	}
	return texture;
}

/* --- pipeline states: where arcturus-engine's compiler is asked to work --- */

/* The nil this device returns, with the sentence that goes with it: an NSError for the caller and a printed line for the
 * log, because a caller that swallows the NSError (QuartzCore does) would otherwise swallow the reason with it. */
/* The values a pipeline's function was specialised with (-[MTLLibrary newFunctionWithName:constantValues:error:]), as
 * arcturus-engine's compiler takes them: each constant the function declares (functionConstantsDictionary: name to
 * MTLFunctionConstant, its index and type) with the value -[_MTLFunctionInternal baseFunctionConstantValues] holds
 * for it (-constantValueWithFunctionConstant:, a pointer to the value's bytes, or NULL when none was given). The bytes
 * go into the 64-bit word as they lie, which is the component-at-i-times-width packing the C interface asks for; a
 * constant the function declares and nobody set is left out, which tells the front end it is not defined. *COUNT
 * the number written, at most MAX. Read off this Metal's own classes by selector (Metal.framework's class dump):
 * nothing of their layout is assumed. */
static unsigned
hm_data_type_bytes(MTLDataType t)
{
	switch (t) {
	case MTLDataTypeBool: case MTLDataTypeChar: case MTLDataTypeUChar: return 1;
	case MTLDataTypeBool2: case MTLDataTypeChar2: case MTLDataTypeUChar2: case MTLDataTypeShort: case MTLDataTypeUShort: case MTLDataTypeHalf: return 2;
	case MTLDataTypeBool3: case MTLDataTypeChar3: case MTLDataTypeUChar3: return 3;
	case MTLDataTypeBool4: case MTLDataTypeChar4: case MTLDataTypeUChar4: case MTLDataTypeShort2: case MTLDataTypeUShort2: case MTLDataTypeHalf2:
	case MTLDataTypeInt: case MTLDataTypeUInt: case MTLDataTypeFloat: return 4;
	case MTLDataTypeShort3: case MTLDataTypeUShort3: case MTLDataTypeHalf3: return 6;
	case MTLDataTypeShort4: case MTLDataTypeUShort4: case MTLDataTypeHalf4: case MTLDataTypeInt2: case MTLDataTypeUInt2: case MTLDataTypeFloat2:
	case MTLDataTypeLong: case MTLDataTypeULong: return 8;
	case MTLDataTypeInt3: case MTLDataTypeUInt3: case MTLDataTypeFloat3: return 12;
	case MTLDataTypeInt4: case MTLDataTypeUInt4: case MTLDataTypeFloat4: case MTLDataTypeLong2: case MTLDataTypeULong2: return 16;
	case MTLDataTypeLong3: case MTLDataTypeULong3: return 24;
	case MTLDataTypeLong4: case MTLDataTypeULong4: return 32;
	default: return 0;   /* a type no function constant has: left out */
	}
}

/* A specialised function's values as Metal hands them to its compiler: -[_MTLFunctionInternal specializationAirScript],
 * a FlatBuffers buffer with the file identifier "AIRC" (MTLFunctionConstantValuesInternal's newConstantScriptForFunction:
 * makes it). Read off the bytes of CoreAnimation's own functions on the phone, not a published schema: the root's
 * third field a table whose first field is the function's name and whose third a vector of tables, one per constant,
 * each with the constant's index (u16, field 0, absent for 0), its MTLDataType (a byte, field 1) and, at the forward
 * offset in field 2, the value's bytes. fixed_frag_lph_cph's 58 entries read as plausible values throughout -- every
 * bool 0 or 1, fc_attachment_count 2 where the pass has two targets, fc_framebuffer_fetch 1 where it reads one -- and
 * that is the whole of the evidence. Every offset is checked against the size; a buffer that does not hold together
 * gives no constants, and says so. */
static unsigned hm_function_constants_declared(id function, arcturus_engine_constant *out, unsigned max, bool quiet);

/* a value's BYTES (at most 32, hm_data_type_bytes) as the constant's bits: the low word, then the rest */
static void
hm_constant_bits(arcturus_engine_constant *c, const void *value, unsigned bytes)
{
	uint64_t words[4] = { 0, 0, 0, 0 };

	memcpy(words, value, MIN(bytes, (unsigned)sizeof(words)));
	c->bits = words[0];
	c->more[0] = words[1];
	c->more[1] = words[2];
	c->more[2] = words[3];
}
static void hm_note_constants(const void *program, NSString *constants);
static BOOL hm_tracing(void);

static unsigned
hm_script_constants(const uint8_t *b, size_t size, arcturus_engine_constant *out, unsigned max, bool quiet)
{
#define HM_FITS(o, n) ((uint64_t)(o) + (n) <= size)
	uint32_t root, sub, vec, n, count = 0;

	if (size < 8 || memcmp(b + 4, "AIRC", 4) != 0) {
		return 0;
	}
	/* field K of the table at T: its absolute position, or 0 when absent */
	uint64_t (^field)(uint64_t, unsigned) = ^uint64_t(uint64_t t, unsigned k) {
		int32_t so;
		uint64_t vt;
		uint16_t vlen, off;

		if (!HM_FITS(t, 4)) return 0;
		memcpy(&so, b + t, 4);
		vt = t - (int64_t)so;
		if (!HM_FITS(vt, 4)) return 0;
		memcpy(&vlen, b + vt, 2);
		if (4 + 2 * k + 2 > vlen || !HM_FITS(vt + 4 + 2 * k, 2)) return 0;
		memcpy(&off, b + vt + 4 + 2 * k, 2);
		return off != 0 ? t + off : 0;
	};
	/* the forward offset stored at position P, followed */
	uint64_t (^follow)(uint64_t) = ^uint64_t(uint64_t p) {
		uint32_t o;

		if (p == 0 || !HM_FITS(p, 4)) return 0;
		memcpy(&o, b + p, 4);
		return HM_FITS(p + o, 1) ? p + o : 0;
	};
	memcpy(&root, b, 4);
	sub = (uint32_t)follow(field(root, 2));
	vec = sub != 0 ? (uint32_t)follow(field(sub, 2)) : 0;
	if (vec == 0 || !HM_FITS(vec, 4)) {
		if (!quiet) HM_ONCE("a specialization script that does not hold together (%zu bytes): its function is compiled with no constants\n", size);
		return 0;
	}
	memcpy(&n, b + vec, 4);
	for (uint32_t e = 0; e < n && count < max && HM_FITS(vec + 4 + 4 * e, 4); e++) {
		uint64_t et = follow(vec + 4 + 4 * e), fi, ft, fv;
		uint16_t index = 0;
		unsigned bytes;

		if (et == 0) break;
		fi = field(et, 0);
		ft = field(et, 1);
		fv = follow(field(et, 2));
		if (ft == 0 || fv == 0) continue;
		if (fi != 0 && HM_FITS(fi, 2)) memcpy(&index, b + fi, 2);
		bytes = hm_data_type_bytes((MTLDataType)b[ft]);
		if (bytes == 0 || !HM_FITS(fv, bytes)) continue;
		out[count].index = index;
		hm_constant_bits(&out[count], b + fv, bytes);
		count++;
	}
	return count;
#undef HM_FITS
}

static unsigned
hm_read_function_constants(id function, arcturus_engine_constant *out, unsigned max, bool quiet)
{
	SEL scriptSel = sel_getUid("specializationAirScript");

	if (function != nil && [function respondsToSelector:scriptSel]) {
		dispatch_data_t script = ((dispatch_data_t(*)(id, SEL))objc_msgSend)(function, scriptSel);

		if (script != nil) {
			const void *bytes = NULL;
			size_t size = 0;
			dispatch_data_t map = dispatch_data_create_map(script, &bytes, &size);
			unsigned n = hm_script_constants(bytes, size, out, max, quiet);

			dispatch_release(map);
			if (!quiet) HM_ONCE("function constants: %s was specialised by a script of %zu bytes giving %u values (the first such function)\n",
				[[function name] UTF8String], size, n);
			return n;
		}
	}
	return hm_function_constants_declared(function, out, max, quiet);
}

static unsigned
hm_function_constants_declared(id function, arcturus_engine_constant *out, unsigned max, bool quiet)
{
	SEL baseSel = sel_getUid("baseFunctionConstantValues"), valueSel = sel_getUid("constantValueWithFunctionConstant:");
	NSDictionary *declared;
	id values;
	unsigned n = 0;

	if (function == nil || ![function respondsToSelector:@selector(functionConstantsDictionary)] || ![function respondsToSelector:baseSel]) {
		return 0;
	}
	declared = [function functionConstantsDictionary];
	values = ((id(*)(id, SEL))objc_msgSend)(function, baseSel);
	if ([declared count] == 0 || values == nil || ![values respondsToSelector:valueSel]) {
		return 0;
	}
	for (NSString *name in declared) {
		MTLFunctionConstant *c = [declared objectForKey:name];
		const void *v = ((const void *(*)(id, SEL, id))objc_msgSend)(values, valueSel, c);
		unsigned bytes = hm_data_type_bytes([c type]);

		if (v == NULL || bytes == 0 || n >= max) {
			continue;
		}
		out[n].index = (unsigned)[c index];
		hm_constant_bits(&out[n], v, bytes);
		n++;
	}
	if (!quiet) HM_ONCE("function constants: %s declares %lu and was given %u of them (the first function seen with constants)\n",
		[[function name] UTF8String], (unsigned long)[declared count], n);
	return n;
}

static unsigned
hm_function_constants(id function, arcturus_engine_constant *out, unsigned max)
{
	return hm_read_function_constants(function, out, max, false);
}

/* Observe only descriptor metadata. The slot is local to this stage,
 * with private functions after public ones. This is independent of the
 * compiler's filtering and does not imply that a function was called. */
static void
hm_linkfc_trace(const char *stage, id entry, const arcturus_engine_constant *values, unsigned n, id links)
{
	static unsigned used;
	if (!links || !entry || __atomic_load_n(&used, __ATOMIC_RELAXED) >= HM_LINKFC_LIMIT) return;

	unsigned slot = 0;
	for (unsigned kind = 0; kind < 2; ++kind) {
		SEL sel = kind ? @selector(privateFunctions) : @selector(functions);
		if (![links respondsToSelector:sel]) continue;
		NSArray *functions = ((id (*)(id, SEL))objc_msgSend)(links, sel);
		for (id f in functions) {
			if (slot >= HM_LINKFC_SLOTS || !hm_linkfc_reserve(&used)) return;
			arcturus_engine_constant linked[HM_LINKFC_CONSTANTS];
			const unsigned m = hm_read_function_constants(f, linked, HM_LINKFC_CONSTANTS, true);
			const struct hm_linkfc_counts c = hm_linkfc_compare(values, n, linked, m);
			const char *name = [[entry name] UTF8String];
			if (!name || !*name || name[strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.$:+-")])
				name = "unknown";
			hm_print("metal-linkfc: stage=%s entry=%.80s slot=%u entry_n=%u linked_n=%u "
			         "same=%u conflict=%u missing=%u full=%u\n", stage, name, slot++, n, m,
			         c.same, c.conflict, c.missing, (unsigned)(n == HM_LINKFC_CONSTANTS || m == HM_LINKFC_CONSTANTS));
		}
	}
}

- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor *)descriptor error:(NSError **)error
{
	if (!hm_archive) {
		hm_archive_error(error, MTLBinaryArchiveErrorUnexpectedElement, @"Arcturus binary archives are disabled");
		return nil;
	}
	NSURL *url = [descriptor url];
	const char *path = hm_archive_path(url);
	arcturus_engine_archive *records = descriptor && (!url || path) ? arcturus_engine_archive_open(path) : NULL;
	if (!records) {
		hm_archive_error(error, MTLBinaryArchiveErrorInvalidFile, @"Invalid or incompatible Arcturus binary archive");
		return nil;
	}
	ArcturusBinaryArchive *a = [[ArcturusBinaryArchive alloc] init];
	a->_device = [self retain];
	a->_records = records;
	return a;
}

- (id)hakiosRefuse:(NSError **)error what:(const char *)what why:(NSString *)why
{
	hm_print("refused: %s: %s\n", what, [why UTF8String]);
	if (error != NULL) {
		*error = [NSError errorWithDomain:@"ArcturusEngine" code:1 userInfo:@{ NSLocalizedDescriptionKey: why }];
	}
	return nil;
}

- (id)hakiosPipelineForFunction:(id)function descriptor:(id)descriptor options:(MTLPipelineOption)options
                       record:(ArcturusBinaryArchive *)record error:(NSError **)error
{
	HM_MAIN_TIMED("newComputePipelineState");
	const double compileBegan = hm_phases_on() ? hm_now() : 0.0;
	SEL bitcode = sel_getUid("bitcodeData");
	NSData *air;
	arcturus_engine_kernel *kernel;

	if (function == nil) {
		return [self hakiosRefuse:error what:"a compute pipeline" why:@"the descriptor names no compute function"];
	}
	if (!arcturus_engine_has_compiler()) {
		return [self hakiosRefuse:error what:"a compute pipeline"
				      why:@"libarcturus-engine was built without the compiler (make ios MESA=1)"];
	}
	if (![function respondsToSelector:bitcode]) {
		return [self hakiosRefuse:error what:"a compute pipeline"
				      why:@"the function does not answer bitcodeData, so its AIR cannot be read"];
	}
	air = hm_bitcode_for(function, nil, NO);
	if (air == nil || [air length] == 0) {
		return [self hakiosRefuse:error what:"a compute pipeline" why:@"the function has no bitcode"];
	}
	{
		arcturus_engine_constant constants[65];
		unsigned count = hm_function_constants(function, constants, hm_archive ? 65 : 64);
		if (count > 64) return [self hakiosRefuse:error what:"a compute pipeline" why:@"too many function constants"];
		if (hm_linkfc_on && [descriptor respondsToSelector:@selector(linkedFunctions)])
			hm_linkfc_trace("cs", function, constants, count, [(MTLComputePipelineDescriptor *)descriptor linkedFunctions]);
		/* the descriptor's stageInputDescriptor, for a kernel with [[stage_in]] (its attributes are fetched from the
		 * buffers it names): every attribute and layout described, Metal's numbers as they are */
		arcturus_engine_stage_in stageIn;
		BOOL haveStageIn = NO;

		memset(&stageIn, 0, sizeof(stageIn));
		if (descriptor != nil && [descriptor respondsToSelector:@selector(stageInputDescriptor)]) {
			MTLStageInputOutputDescriptor *sd = [(MTLComputePipelineDescriptor *)descriptor stageInputDescriptor];

			for (NSUInteger i = 0; sd != nil && i < 31; i++) {
				MTLAttributeDescriptor *a = [[sd attributes] objectAtIndexedSubscript:i];
				MTLBufferLayoutDescriptor *l = [[sd layouts] objectAtIndexedSubscript:i];

				if (a != nil && [a format] != MTLAttributeFormatInvalid) {
					stageIn.attributes[stageIn.num_attributes].location = (unsigned)i;
					stageIn.attributes[stageIn.num_attributes].format = (unsigned)[a format];
					stageIn.attributes[stageIn.num_attributes].offset = (unsigned)[a offset];
					stageIn.attributes[stageIn.num_attributes].buffer_index = (unsigned)[a bufferIndex];
					stageIn.num_attributes++;
				}
				if (l != nil && [l stride] != 0) {
					stageIn.layouts[stageIn.num_layouts].buffer_index = (unsigned)i;
					stageIn.layouts[stageIn.num_layouts].stride = (unsigned)[l stride];
					stageIn.layouts[stageIn.num_layouts].step_function = (unsigned)[l stepFunction];
					stageIn.layouts[stageIn.num_layouts].step_rate = (unsigned)[l stepRate];
					stageIn.num_layouts++;
				}
			}
			if (sd != nil) {
				stageIn.index_type = (unsigned)[sd indexType];
				stageIn.index_buffer_index = (unsigned)[sd indexBufferIndex];
				haveStageIn = stageIn.num_attributes != 0;
			}
		}
		const BOOL strict = hm_archive && (options & MTLPipelineOptionFailOnBinaryArchiveMiss);
		MTLComputePipelineDescriptor *d = descriptor;
		NSArray *archives = hm_archive && !record ? [d binaryArchives] : nil;
		kernel = NULL;
		if (record || strict || [archives count]) {
			const bool supported = !hm_archive_links([d linkedFunctions]) && ![[d preloadedLibraries] count];
			arcturus_engine_binary_function f = { [air bytes], [air length], constants, count };
			if (record) {
				if (!supported) return [self hakiosRefuse:error what:"a binary archive"
				    why:@"archives do not serve linked compute functions"];
				kernel = arcturus_engine_archive_kernel(record->_records, ARCTURUS_ARCHIVE_ADD, f, haveStageIn ? &stageIn : NULL);
				if (!kernel) return [self hakiosRefuse:error what:"a binary archive" why:@(arcturus_engine_error())];
			} else if (supported) {
				for (id archive in archives) {
					arcturus_engine_archive *a = hm_archive_records(archive, self);
					if (a && (kernel = arcturus_engine_archive_kernel(a, ARCTURUS_ARCHIVE_LOOKUP, f, haveStageIn ? &stageIn : NULL))) break;
				}
			}
			if (!kernel && strict) return [self hakiosRefuse:error what:"a compute pipeline" why:@"compute binary archive miss"];
		}
		if (!kernel) {
			kernel = arcturus_engine_kernel_compile_bitcode_stage_in([air bytes], [air length], constants, count,
			    haveStageIn ? &stageIn : NULL);
		} else if (!record && hm_tracing()) hm_print("metal-archive: compute hit\n");
		if (hm_phases_on()) {
			hm_print("pipeline: compute name=%.96s total_ms=%.3f\n",
				 kernel != NULL ? arcturus_engine_kernel_name(kernel) : "refused", (hm_now() - compileBegan) * 1e3);
		}
		if (kernel != NULL) {
			hm_dump_function("cs", function, "metal_dump=fn", constants, count);
		}
	}
	if (kernel == NULL) {
		/* the compiler's own sentence, passed through: it names the construct it refused */
		hm_dump_refused("cs", function);
		return [self hakiosRefuse:error what:"a compute pipeline"
				      why:[NSString stringWithFormat:@"%@: %s", [function name], arcturus_engine_error()]];
	}
	if (hm_fps_on() || hm_tracing() || hm_boot_arg_set("metal_skip=")) {
		hm_print("compiled %s: %u resources, %u threads a threadgroup at most, execution width %u, %u bytes of threadgroup memory\n",
			 arcturus_engine_kernel_name(kernel), arcturus_engine_kernel_resource_count(kernel), arcturus_engine_kernel_max_threads(kernel),
			 arcturus_engine_kernel_execution_width(kernel), arcturus_engine_kernel_threadgroup_memory(kernel));
	}
	return [[ArcturusComputePipelineState alloc] initWithHakiosDevice:self kernel:kernel descriptor:descriptor];
}

/* The base class demands a descriptor; Apple's own -newComputePipelineStateWithFunction: builds a
 * MTLComputePipelineDescriptorInternal, so that class is used when it is there and the public one otherwise. */
- (id)newComputePipelineStateWithFunction:(id)function error:(NSError **)error
{
	Class internal = objc_getClass("MTLComputePipelineDescriptorInternal");
	id descriptor = internal != Nil ? [[internal alloc] init] : (id)[[MTLComputePipelineDescriptor alloc] init];
	id state;

	if (descriptor == nil) {
		return [self hakiosRefuse:error what:"a compute pipeline" why:@"no pipeline descriptor class to build one from"];
	}
	[descriptor setComputeFunction:function];
	state = [self hakiosPipelineForFunction:function descriptor:descriptor options:0 record:nil error:error];
	[descriptor release];
	return state;
}

- (id)newComputePipelineStateWithFunction:(id)function options:(MTLPipelineOption)options
			       reflection:(MTLComputePipelineReflection **)reflection error:(NSError **)error
{
	if (hm_archive && (options & MTLPipelineOptionFailOnBinaryArchiveMiss)) {
		if (reflection) *reflection = nil;
		return [self hakiosRefuse:error what:"a compute pipeline" why:@"compute binary archive miss"];
	}
	id state = [self newComputePipelineStateWithFunction:function error:error];

	if (reflection != NULL) {
		*reflection = state != nil ? hm_refl_compute(function, options) : nil;   /* read off the function's metadata */
	}
	return state;
}

/* The base device has no compiler for these callbacks. Keep the synchronous
 * builders as the single path for errors, reflection and the retained result.
 * The experimental worker path snapshots mutable inputs before returning.
 * dispatch_async copies its block, retaining self, the inputs and the handler.
 * Use the system pool so a callback can start more work on the same device. */
static bool
hm_async_compilation(void)
{
	static dispatch_once_t once;
	static bool enabled;

	dispatch_once(&once, ^{
		char value[256];
		const char *name = getprogname();

		if (hm_boot_arg_value("metal_async=", value, sizeof(value))) {
			enabled = strcmp(value, "1") == 0 || (name != NULL && hm_listed(value, name));
		}
		if (enabled) {
			hm_print("async compilation: source and pipeline handlers on workers\n");
		}
	});
	return enabled;
}

static void
hm_compile_request(bool async, dispatch_block_t request)
{
	if (!async) {
		request();
		return;
	}
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
		@autoreleasepool {
			request();
		}
	});
}

- (void)newComputePipelineStateWithFunction:(id)function completionHandler:(MTLNewComputePipelineStateCompletionHandler)handler
{
	hm_compile_request(hm_async_compilation(), ^{
		NSError *error = nil;
		id state = [self newComputePipelineStateWithFunction:function error:&error];

		if (handler != NULL) {
			handler(state, error);
		}
		[state release];
	});
}

- (void)newComputePipelineStateWithFunction:(id)function options:(MTLPipelineOption)options
			  completionHandler:(MTLNewComputePipelineStateWithReflectionCompletionHandler)handler
{
	hm_compile_request(hm_async_compilation(), ^{
		NSError *error = nil;
		MTLComputePipelineReflection *reflection = nil;
		id state = [self newComputePipelineStateWithFunction:function options:options reflection:&reflection error:&error];

		if (handler != NULL) {
			handler(state, reflection, error);
		}
		[state release];
	});
}

- (id)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)descriptor options:(MTLPipelineOption)options
				 reflection:(MTLComputePipelineReflection **)reflection error:(NSError **)error
{
	id state = [self hakiosPipelineForFunction:[descriptor computeFunction] descriptor:descriptor options:options record:nil error:error];

	if (reflection != NULL) {
		*reflection = state != nil ? hm_refl_compute([descriptor computeFunction], options) : nil;
	}
	return state;
}

- (id)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)descriptor error:(NSError **)error
{
	return [self hakiosPipelineForFunction:[descriptor computeFunction] descriptor:descriptor options:0 record:nil error:error];
}

- (void)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)descriptor options:(MTLPipelineOption)options
			    completionHandler:(MTLNewComputePipelineStateWithReflectionCompletionHandler)handler
{
	const bool async = hm_async_compilation();
	MTLComputePipelineDescriptor *snapshot = async ? [descriptor copy] : descriptor;

	hm_compile_request(async, ^{
		NSError *error = nil;
		MTLComputePipelineReflection *reflection = nil;
		id state = [self newComputePipelineStateWithDescriptor:snapshot options:options reflection:&reflection error:&error];

		if (handler != NULL) {
			handler(state, reflection, error);
		}
		[state release];
	});
	if (async) {
		[snapshot release];
	}
}

/* --- render pipeline states: a vertex and a fragment function linked for one colour attachment --- */

/* Metal's buffer tables have 31 entries (profile 0's maxVertexBuffers) and a vertex descriptor as many attribute and
 * layout slots; the SDK's MTLVertexDescriptor arrays are indexed up to that. */
#define HM_MAX_VERTEX_ATTRIBUTES 31

/* A vertex descriptor that fetches nothing: nil, or one whose attributes are all MTLVertexFormatInvalid and whose layouts
 * all have stride 0 (what -[MTLVertexDescriptor init] gives). Metal hands the pipeline a copy of whatever the application
 * set, so "no vertex descriptor" arrives in either shape. Anything else names a vertex fetch ([[stage_in]] attributes
 * through VFD_DECODE/VFD_FETCH); the first such attribute is named, for the log line that says a pipeline fetches. */
static NSString *
hm_vertex_descriptor_fetch(MTLVertexDescriptor *vd)
{
	if (vd == nil) {
		return nil;
	}
	for (NSUInteger i = 0; i < HM_MAX_VERTEX_ATTRIBUTES; i++) {
		MTLVertexAttributeDescriptor *a = [[vd attributes] objectAtIndexedSubscript:i];
		MTLVertexBufferLayoutDescriptor *l = [[vd layouts] objectAtIndexedSubscript:i];

		if (a != nil && [a format] != MTLVertexFormatInvalid) {
			return [NSString stringWithFormat:@"a vertex descriptor with attribute %lu (format %lu, offset %lu, buffer %lu)",
							  (unsigned long)i, (unsigned long)[a format], (unsigned long)[a offset], (unsigned long)[a bufferIndex]];
		}
		if (l != nil && [l stride] != 0) {
			return [NSString stringWithFormat:@"a vertex descriptor with layout %lu (stride %lu)", (unsigned long)i, (unsigned long)[l stride]];
		}
	}
	return nil;
}

/* The descriptor's attributes and layouts, Metal's numbers straight through (arcturus_engine.h): every slot, described or
 * not, so that a pipeline state made from a reused descriptor carries no stale attribute. NO with the core's sentence. */
static BOOL
hm_set_vertex_descriptor(arcturus_engine_program *program, MTLVertexDescriptor *vd)
{
	for (unsigned i = 0; i < HM_MAX_VERTEX_ATTRIBUTES; i++) {
		MTLVertexAttributeDescriptor *a = vd != nil ? [[vd attributes] objectAtIndexedSubscript:i] : nil;
		MTLVertexBufferLayoutDescriptor *l = vd != nil ? [[vd layouts] objectAtIndexedSubscript:i] : nil;

		if (arcturus_engine_program_set_vertex_attribute(program, i, a != nil ? (unsigned)[a format] : 0, a != nil ? (unsigned)[a offset] : 0,
							      a != nil ? (unsigned)[a bufferIndex] : 0) != 0 ||
		    arcturus_engine_program_set_vertex_layout(program, i, hm_layout_stride([l stride], hm_dynamic_stride),
							   l != nil ? (unsigned)[l stepFunction] : 1, l != nil ? (unsigned)[l stepRate] : 1) != 0) {
			return NO;
		}
	}
	return YES;
}

/* Metal calls the domain function its vertex function. The generated VS
 * reads the control point and per-patch streams, and the HS reads half factors.
 * Never hand a patch descriptor to the ordinary vertex fetch. */
_Static_assert(MTLVertexFormatFloat == 28 && MTLVertexFormatFloat2 == 29 &&
               MTLVertexFormatFloat3 == 30 && MTLVertexFormatFloat4 == 31 &&
               MTLVertexStepFunctionPerPatch == 3 && MTLVertexStepFunctionPerPatchControlPoint == 4,
               "the AIR patch input table uses Metal format and step numbers");
_Static_assert(MTLPatchTypeTriangle == 1 && MTLPatchTypeQuad == 2 &&
               MTLWindingClockwise == 0 && MTLWindingCounterClockwise == 1, "patch type and output winding ABI");
_Static_assert(MTLTessellationPartitionModePow2 == 0 && MTLTessellationPartitionModeInteger == 1 &&
               MTLTessellationPartitionModeFractionalOdd == 2 && MTLTessellationPartitionModeFractionalEven == 3,
               "the hull rounds Pow2, the tessellator chooses spacing by partition mode");
_Static_assert(MTLTessellationFactorStepFunctionConstant == 0 && MTLTessellationFactorStepFunctionPerPatch == 1 &&
               MTLTessellationFactorStepFunctionPerInstance == 2 && MTLTessellationFactorStepFunctionPerPatchAndPerInstance == 3,
               "the patch planner uses one stepping bit per dimension");

static NSString *
hm_patch_descriptor(MTLRenderPipelineDescriptor *d, struct arcturus_engine_patch_pipeline *p)
{
	id<MTLFunction> domain = [d vertexFunction];
	if (![domain respondsToSelector:@selector(patchType)]) return nil;
	const MTLPatchType type = [domain patchType];
	if (type == MTLPatchTypeNone) return nil;
	if (!hm_patch_setters) return @"tessellation factor setters are unavailable";
	if (type != MTLPatchTypeTriangle && type != MTLPatchTypeQuad) return @"unknown patch type";
	if (![domain respondsToSelector:@selector(patchControlPointCount)] ||
	    [domain patchControlPointCount] < 1 || [domain patchControlPointCount] > 32)
		return @"a patch function must declare 1 to 32 control points";
	if ([d supportIndirectCommandBuffers]) return @"indirect command buffers cannot encode patches";
	if ([d tessellationFactorFormat] != MTLTessellationFactorFormatHalf ||
	    [d tessellationFactorStepFunction] > MTLTessellationFactorStepFunctionPerPatchAndPerInstance ||
	    [d tessellationPartitionMode] > MTLTessellationPartitionModeFractionalEven ||
	    [d tessellationOutputWindingOrder] > MTLWindingCounterClockwise)
		return @"unknown tessellation factor format, step, partition or winding";
	if (![d maxTessellationFactor] || [d maxTessellationFactor] > 16)
		return @"the Apple3 trial serves a maximum tessellation factor from 1 to 16";

	p->patch_type = (unsigned)type;
	p->points = (unsigned)[domain patchControlPointCount];
	p->maximum = (unsigned)[d maxTessellationFactor];
	p->factor_step = (unsigned)[d tessellationFactorStepFunction];
	p->partition = (unsigned)[d tessellationPartitionMode];
	p->winding = (unsigned)[d tessellationOutputWindingOrder];
	p->scale_enabled = [d isTessellationFactorScaleEnabled] ? 1 : 0;
	switch ([d tessellationControlPointIndexType]) {
	case MTLTessellationControlPointIndexTypeNone: break;
	case MTLTessellationControlPointIndexTypeUInt16: p->index_bytes = 2; break;
	case MTLTessellationControlPointIndexTypeUInt32: p->index_bytes = 4; break;
	default: return @"unknown tessellation control point index type";
	}
	MTLVertexDescriptor *vd = [d vertexDescriptor];
	for (unsigned i = 0; i < HM_MAX_VERTEX_ATTRIBUTES; ++i) {
		MTLVertexAttributeDescriptor *a = [[vd attributes] objectAtIndexedSubscript:i];
		if ([a format] == MTLVertexFormatInvalid) continue;
		if ([a format] < MTLVertexFormatFloat || [a format] > MTLVertexFormatFloat4 || [a bufferIndex] >= HM_MAX_BUFFERS)
			return @"patch attributes must use float, float2, float3 or float4";
		const unsigned bytes = 4 * ((unsigned)[a format] - MTLVertexFormatFloat + 1);
		MTLVertexBufferLayoutDescriptor *layout = [[vd layouts] objectAtIndexedSubscript:[a bufferIndex]];
		const BOOL perPatch = [layout stepFunction] == MTLVertexStepFunctionPerPatch;
		if ((!perPatch && [layout stepFunction] != MTLVertexStepFunctionPerPatchControlPoint) || [layout stepRate] != 1 ||
		    [layout stride] < bytes || [layout stride] > UINT32_MAX || [a offset] > [layout stride] - bytes ||
		    (([a offset] | [layout stride]) & 3))
			return @"patch input needs aligned floats inside a fixed stride per patch or control point";
		p->inputs[p->attributes++] = (struct arcturus_engine_patch_attribute){
		    (unsigned)[a bufferIndex], (unsigned)[layout stride], (unsigned)[a offset], i, (unsigned)[a format], perPatch ? 1u : 0u};
	}
	if (!p->attributes && p->index_bytes) {
		return @"indexed control points require a vertex stream";
	}
	return nil;
}

/*
 * Why a render pipeline descriptor cannot be served, or nil. Everything the base initialiser does not read is read here,
 * by name, BEFORE any compilation and before super is given the descriptor: the step-one contract (arcturus_engine.h) is one
 * colour attachment of a served format, no depth, no stencil, one sample, no dual-source blend, and a vertex
 * plus a fragment function; a descriptor asking for more gets nil with the sentence that names the first thing it asked
 * for, rather than a pipeline that silently draws without it. Each check is one a client can trip on purpose (the test
 * program's blendingEnabled line is one of them).
 */
- (NSString *)hakiosRenderPipelineWhy:(MTLRenderPipelineDescriptor *)d
{

	if (d == nil || ![d isKindOfClass:[MTLRenderPipelineDescriptor class]]) {
		return [NSString stringWithFormat:@"the descriptor is %s, not an MTLRenderPipelineDescriptor (Metal's own init would abort on it)",
						  d != nil ? class_getName(object_getClass(d)) : "nil"];
	}
	if ([d vertexFunction] == nil) {
		hm_vertex_log(d);
		return @"the descriptor names no vertex function";
	}
	if ([[d vertexFunction] functionType] != MTLFunctionTypeVertex) {
		return [NSString stringWithFormat:@"the vertex function %@ is of type %lu, not a vertex function (1)", [[d vertexFunction] name],
						  (unsigned long)[[d vertexFunction] functionType]];
	}
	/* no fragment function is a depth-only pipeline: arcturus-engine draws a built-in one that writes nothing */
	if ([d fragmentFunction] != nil && [[d fragmentFunction] functionType] != MTLFunctionTypeFragment) {
		return [NSString stringWithFormat:@"the fragment function %@ is of type %lu, not a fragment function (2)", [[d fragmentFunction] name],
						  (unsigned long)[[d fragmentFunction] functionType]];
	}
	/* colour attachment 0 may be Invalid: a pipeline drawing depth alone (a shadow map's), or one whose first target is a
	 * later index -- its [[color(0)]], if the function writes one, goes nowhere, as Metal discards it */
	/* Attachments past 0 are arcturus-engine's to judge at the draw: one the fragment function writes ([[color(n)]]) is
	 * drawn into, its output's class against the attachment's format; one it does not write -- QuartzCore's
	 * downsample_4_frag_lph pass names a second target and writes colour 0 alone -- is left unwritten, as Metal leaves
	 * an output the function does not write. Their blends are handed over after the compile. */
	/* blending and the write mask are arcturus-engine's (arcturus_engine_program_set_blend after the compile), dual-source
	 * factors included: the draw takes a stage's [[color(0), index(1)]] as the second source */
	/* (Depth16Unorm as well: its textures are Depth32Float here, hm_depth16 at -newTextureWithDescriptor:) */
	if ([d depthAttachmentPixelFormat] != MTLPixelFormatInvalid && [d depthAttachmentPixelFormat] != MTLPixelFormatDepth32Float &&
	    [d depthAttachmentPixelFormat] != MTLPixelFormatDepth32Float_Stencil8 && [d depthAttachmentPixelFormat] != MTLPixelFormatDepth16Unorm) {
		return [NSString stringWithFormat:@"a depth attachment pixel format of %lu; Depth32Float (252), Depth32Float_Stencil8 "
						  "(260) and Depth16Unorm (250, kept as Depth32Float) are the depth formats served",
				 (unsigned long)[d depthAttachmentPixelFormat]];
	}
	/* Independent Stencil8 is backed by the same S8 plane layout as D32S8. */
	if ([d stencilAttachmentPixelFormat] == MTLPixelFormatStencil8) {
		if ([d depthAttachmentPixelFormat] != MTLPixelFormatInvalid && [d depthAttachmentPixelFormat] != MTLPixelFormatDepth32Float) {
			return @"a Stencil8 attachment is served alone or beside a separate Depth32Float";
		}
	} else if ([d stencilAttachmentPixelFormat] != MTLPixelFormatInvalid && [d stencilAttachmentPixelFormat] != MTLPixelFormatDepth32Float_Stencil8) {
		return [NSString stringWithFormat:@"a stencil attachment pixel format of %lu; Stencil8 (253) and Depth32Float_Stencil8 "
						  "(260) are served", (unsigned long)[d stencilAttachmentPixelFormat]];
	}
	if (!hm_target_samples(_hmMaxSamples, [d rasterSampleCount])) {
		return [NSString stringWithFormat:@"rasterSampleCount %lu; 1, 2 and 4 samples are served", (unsigned long)[d rasterSampleCount]];
	}
	/* the vertex descriptor is not judged here: it is handed to arcturus-engine after the compile (hm_set_vertex_descriptor),
	 * which knows which attributes the vertex function reads and refuses an unserved one at the draw, by name */
	if ([d isAlphaToCoverageEnabled] || [d isAlphaToOneEnabled]) {
		return @"alphaToCoverage or alphaToOne is enabled; neither is served";
	}
	if (![d isRasterizationEnabled]) {
		return @"rasterizationEnabled is NO; a pipeline that rasterizes nothing has nothing to draw here (no stream-out)";
	}
	/* The draw selects the actual list or strip. The linker already routes
	 * point size and replaces point coordinates for the rasterizer. */
	switch ([d inputPrimitiveTopology]) {
	case MTLPrimitiveTopologyClassUnspecified:
	case MTLPrimitiveTopologyClassPoint:
	case MTLPrimitiveTopologyClassLine:
	case MTLPrimitiveTopologyClassTriangle:
		break;
	default:
		return [NSString stringWithFormat:@"unknown input primitive topology class %lu",
						  (unsigned long)[d inputPrimitiveTopology]];
	}
	if ([d maxVertexAmplificationCount] > 1) {
		return [NSString stringWithFormat:@"maxVertexAmplificationCount %lu; profile 0 amplifies nothing (1)", (unsigned long)[d maxVertexAmplificationCount]];
	}
	/* linked functions are compiled into the stage that calls them (hm_linked_of); binary ones are a GPU's own code */
	if ([[[d vertexLinkedFunctions] binaryFunctions] count] != 0 || [[[d fragmentLinkedFunctions] binaryFunctions] count] != 0) {
		return @"linked binary functions are not served (another GPU's code); visible functions given as AIR are";
	}
	if ([[d vertexPreloadedLibraries] count] != 0 || [[d fragmentPreloadedLibraries] count] != 0) {
		return @"preloaded dynamic libraries are not served";
	}
	if (!hm_icb_render && [d supportIndirectCommandBuffers]) {
		HM_ONCE("a render pipeline was asked to support indirect command buffers; the flag is kept by the base class, and the "
			"encoder refuses -executeCommandsInBuffer: by name\n");
	}
	if (!hm_archive && [[d binaryArchives] count] != 0) {
		HM_ONCE("a render pipeline descriptor carries %lu binary archives; none is consulted, the AIR is compiled here\n",
			(unsigned long)[[d binaryArchives] count]);
	}
	return nil;
}

/* What a function a pipeline is handed is made of, once per class: its class chain with each class's ivars, and the
 * public functionConstantsDictionary. Which of them carries the values a pipeline specialised the function with
 * (-[MTLLibrary newFunctionWithName:constantValues:error:]) is not known from the SDK, and the compiler here takes
 * every constant as unsupplied until it is: this is the reading that says where they are. */
static void
hm_describe_function(id f)
{
	if (!hm_fps_on() && !hm_tracing()) {
		return;
	}
	static Class said[8];
	Class c = f != nil ? object_getClass(f) : Nil;

	if (c == Nil) {
		return;
	}
	for (int i = 0; i < 8; i++) {
		if (said[i] == c) {
			return;
		}
		if (said[i] == Nil) {
			said[i] = c;
			break;
		}
	}
	for (Class k = c; k != Nil && k != [NSObject class]; k = class_getSuperclass(k)) {
		unsigned n = 0;
		Ivar *ivars = class_copyIvarList(k, &n);
		char names[768] = "";

		for (unsigned i = 0; i < n; i++) {
			strlcat(names, i ? ", " : "", sizeof(names));
			strlcat(names, ivar_getName(ivars[i]), sizeof(names));
		}
		free(ivars);
		hm_print("a pipeline's function %s: class %s, ivars: %s\n", [[f name] UTF8String], class_getName(k), names);
	}
	if ([f respondsToSelector:@selector(functionConstantsDictionary)]) {
		NSDictionary *fc = [f functionConstantsDictionary];

		hm_print("  ... functionConstantsDictionary: %lu entries%s%s\n", (unsigned long)[fc count], [fc count] ? ", e.g. " : "",
			 [fc count] ? [[[[fc allKeys] firstObject] description] UTF8String] : "");
	}
}

/*
 * The one entry point every form below ends in. The order is: the descriptor's own rules (above), then the compiler
 * (arcturus_engine_program_new_bitcode: AIR to NIR to ir3 for both stages, the link, the format against the fragment
 * output's class -- its refusals name the construct), then Metal's base initialiser with a descriptor already known to
 * pass its asserts. Nothing is asked of Metal's -compiler, which this device has not got.
 */
/*
 * The visible functions a render pipeline links -- its stages' MTLLinkedFunctions, functions and privateFunctions --
 * as names and AIR, into OUT (at most MOST); how many. A stage calls one by name through a function it only declares
 * (RenderBox's custom effects: custom_fn, custom_blend, the stitched wrappers of IconRendering's glass), and the
 * compiler links it in (arcturus_engine_program_new_bitcode_linked). Their AIR is kept alive by KEEP.
 */
struct hm_scoped_links {
	arcturus_engine_linked_scoped items[HM_LINKFC_SLOTS];
	unsigned vertex, assignments;
};

/* Return MOST + 1 if a scoped descriptor cannot be captured in full.
 * Both stages may name the same link. Each gets its own function and
 * constants. KEEP owns the bytes until synchronous compilation returns. */
static unsigned
hm_linked_of(MTLRenderPipelineDescriptor *d, NSString *label, arcturus_engine_linked *out, unsigned most,
             NSMutableArray *keep, struct hm_scoped_links *scoped)
{
	unsigned n = 0;
	SEL bitcode = sel_getUid("bitcodeData");

	NSArray *stages = @[ [d vertexLinkedFunctions] ?: [NSNull null], [d fragmentLinkedFunctions] ?: [NSNull null] ];
	for (unsigned i = 0; i < 2; i++) {
		id lf = [stages objectAtIndex:i];
		if (lf == [NSNull null]) {
			continue;
		}
		NSMutableArray *all = [NSMutableArray arrayWithArray:[lf functions] ?: @[]];
		if ([lf respondsToSelector:@selector(privateFunctions)]) {
			[all addObjectsFromArray:[lf privateFunctions] ?: @[]];
		}
		for (id f in all) {
			NSData *air = [f respondsToSelector:bitcode] ? hm_bitcode_for(f, label, NO) : nil;
			const char *name = [[f name] UTF8String];

			if (n == most || air == nil || [air length] == 0 || name == NULL) {
				if (scoped) return most + 1;
				HM_ONCE("a linked function %s was not taken (%s)\n", name ? name : "?",
				    n == most ? "too many" : "no AIR to read");
				continue;
			}
			[keep addObject:air];
			[keep addObject:[f name]];
			out[n].name = name;
			out[n].bitcode = [air bytes];
			out[n].size = [air length];
			if (scoped) {
				arcturus_engine_constant values[HM_LINKFC_CONSTANTS + 1];
				unsigned m = hm_read_function_constants(f, values, HM_LINKFC_CONSTANTS + 1, true);
				if (m > HM_LINKFC_CONSTANTS) return most + 1;
				arcturus_engine_linked_scoped *link = &scoped->items[n];
				link->function = out[n];
				link->count = m;
				if (m) {
					NSData *storage = [NSData dataWithBytes:values length:m * sizeof(*values)];
					if (!storage) return most + 1;
					[keep addObject:storage];
					link->constants = [storage bytes];
				}
				scoped->assignments += m;
				if (i == 0) scoped->vertex++;
			}
			n++;
		}
	}
	return n;
}

- (id)hakiosRenderPipeline:(MTLRenderPipelineDescriptor *)descriptor options:(MTLPipelineOption)options
                    record:(ArcturusBinaryArchive *)record error:(NSError **)error
{
	HM_MAIN_TIMED("newRenderPipelineState");
	const double linkBegan = hm_now();   /* (the "linked" line says how long making the pipeline took: a frame waits for it) */
	SEL bitcode = sel_getUid("bitcodeData");
	NSString *why = [self hakiosRenderPipelineWhy:descriptor];
	struct arcturus_engine_patch_pipeline patch = {0};
	if (!why && hm_apple3_enabled()) why = hm_patch_descriptor(descriptor, &patch);
	if (!why && patch.patch_type && !hm_supports_samples(_hmMaxSamples, [descriptor rasterSampleCount]))
		why = @"the requested patch sample count exceeds this device's configured limit";
	id vs, fs;
	NSData *vsAir, *fsAir;
	arcturus_engine_program *program;
	unsigned format;

	hm_describe_function([descriptor fragmentFunction]);
	if (why != nil) {
		return [self hakiosRefuse:error what:"a render pipeline" why:why];
	}
	if (!arcturus_engine_has_compiler()) {
		return [self hakiosRefuse:error what:"a render pipeline" why:@"libarcturus-engine was built without the compiler (make ios MESA=1)"];
	}
	const unsigned samples = hm_target_samples(_hmMaxSamples, [descriptor rasterSampleCount]);
	BOOL linkedFragment = NO, fetchTrial = NO;
	vs = [descriptor vertexFunction];
	fs = [descriptor fragmentFunction];
	if (![vs respondsToSelector:bitcode] || (fs != nil && ![fs respondsToSelector:bitcode])) {
		return [self hakiosRefuse:error what:"a render pipeline"
				      why:@"a function does not answer bitcodeData, so its AIR cannot be read (not an _MTLFunction of this Metal?)"];
	}
	vsAir = hm_bitcode_for(vs, [descriptor label], YES);
	fsAir = fs != nil ? hm_bitcode_for(fs, [descriptor label], NO) : nil;   /* nil: the built-in fragment function */
	if (vsAir == nil || [vsAir length] == 0 || (fs != nil && (fsAir == nil || [fsAir length] == 0))) {
		return [self hakiosRefuse:error what:"a render pipeline"
				      why:[NSString stringWithFormat:@"%@ or %@ has no bitcode", [vs name], [fs name]]];
	}
	format = (unsigned)[[[descriptor colorAttachments] objectAtIndexedSubscript:0] pixelFormat];
	{
		arcturus_engine_constant vsConstants[HM_LINKFC_CONSTANTS + 1], fsConstants[HM_LINKFC_CONSTANTS + 1];
		const unsigned cap = (hm_linkscope_on || hm_archive) ? HM_LINKFC_CONSTANTS + 1 : HM_LINKFC_CONSTANTS;
		unsigned vsCount = hm_function_constants(vs, vsConstants, cap), fsCount = hm_function_constants(fs, fsConstants, cap);
		if (vsCount > HM_LINKFC_CONSTANTS || fsCount > HM_LINKFC_CONSTANTS)
			return [self hakiosRefuse:error what:"a render pipeline" why:@"too many entry function constants"];

		arcturus_engine_linked linked[HM_LINKFC_SLOTS];
		struct hm_scoped_links scoped = {0};
		NSMutableArray *keep = [NSMutableArray array];
		const unsigned linkedCount = hm_linked_of(descriptor, [descriptor label], linked, HM_LINKFC_SLOTS,
		    keep, hm_linkscope_on ? &scoped : NULL);
		fetchTrial = hm_fetch_blend && samples == 1 && !linkedCount && fsAir != nil &&
		    (format == MTLPixelFormatRGBA8Unorm || format == MTLPixelFormatBGRA8Unorm);
		if (linkedCount > HM_LINKFC_SLOTS)
			return [self hakiosRefuse:error what:"a render pipeline" why:@"incomplete linked function descriptor"];
		if (hm_linkfc_on) {
			hm_linkfc_trace("vs", vs, vsConstants, vsCount, [descriptor vertexLinkedFunctions]);
			hm_linkfc_trace("fs", fs, fsConstants, fsCount, [descriptor fragmentLinkedFunctions]);
		}

		if (linkedCount != 0 && (hm_fps_on() || hm_tracing())) {
			static unsigned told;

			if (told++ < 8) {
				NSMutableString *names = [NSMutableString string];

				for (unsigned i = 0; i < linkedCount; i++) {
					[names appendFormat:@" %s (%zu bytes of AIR)", linked[i].name, linked[i].size];
				}
				hm_print("a render pipeline, %s + %s, links%s\n", [[vs name] UTF8String], [[fs name] UTF8String], [names UTF8String]);
			}
		}
		/* for the pipeline's sample count: a fragment function that reads a multisample target (VectorKit's roads,
		 * shores and hillshade blend with what is under them by fetching it) reads its own sample of it */
		const BOOL strict = hm_archive && (options & MTLPipelineOptionFailOnBinaryArchiveMiss);
		NSArray *archives = hm_archive && !record ? [descriptor binaryArchives] : nil;
		program = NULL;
		if (record || strict || [archives count]) {
			const bool supported = !patch.patch_type && !linkedCount &&
			    !hm_archive_links([descriptor vertexLinkedFunctions]) && !hm_archive_links([descriptor fragmentLinkedFunctions]);
			arcturus_engine_binary_function v = { [vsAir bytes], [vsAir length], vsConstants, vsCount };
			arcturus_engine_binary_function f = { [fsAir bytes], [fsAir length], fsConstants, fsCount };
			if (record) {
				if (!supported) return [self hakiosRefuse:error what:"a binary archive"
				    why:@"archives do not serve patches or linked functions"];
				program = arcturus_engine_archive_program(record->_records, ARCTURUS_ARCHIVE_ADD, v, f, format, samples);
				if (!program) return [self hakiosRefuse:error what:"a binary archive" why:@(arcturus_engine_error())];
			} else if (supported) {
				for (id archive in archives) {
					arcturus_engine_archive *a = hm_archive_records(archive, self);
					if (a && (program = arcturus_engine_archive_program(a, ARCTURUS_ARCHIVE_LOOKUP, v, f, format, samples))) break;
				}
			}
			if (!program && strict) return [self hakiosRefuse:error what:"a render pipeline" why:@"render binary archive miss"];
		}
		if (program) {
			if (!record && hm_tracing()) hm_print("metal-archive: render hit\n");
		} else if (patch.patch_type) {
			if (linkedCount)
				return [self hakiosRefuse:error what:"a render pipeline" why:@"linked functions on a tessellation pipeline are not served"];
			program = arcturus_engine_program_new_patches([vsAir bytes], [vsAir length], vsConstants, vsCount,
			    [fsAir bytes], [fsAir length], fsConstants, fsCount, &patch, format, samples);
		} else if (hm_linkscope_on && linkedCount) {
			unsigned fragment = linkedCount - scoped.vertex;
			linkedFragment = fragment != 0;
			program = arcturus_engine_program_new_bitcode_scoped([vsAir bytes], [vsAir length], vsConstants, vsCount,
			    [fsAir bytes], [fsAir length], fsConstants, fsCount, scoped.items, scoped.vertex,
			    fragment ? scoped.items + scoped.vertex : NULL, fragment, format, samples);
			static unsigned reports;
			if (hm_linkfc_reserve(&reports))
				hm_print("metal-linkscope: vertex=%u fragment=%u assignments=%u compiled=%d\n",
				    scoped.vertex, fragment, scoped.assignments, program != NULL);
		} else {
			program = arcturus_engine_program_new_bitcode_samples([vsAir bytes], [vsAir length], vsConstants, vsCount,
			    [fsAir bytes], [fsAir length], fsConstants, fsCount, linked, linkedCount, format, samples);
		}
		if (hm_phases_on()) {
			hm_print("pipeline: render name=%.96s total_ms=%.3f\n",
				 program != NULL ? arcturus_engine_program_name(program) : "refused", (hm_now() - linkBegan) * 1e3);
		}
		if (program != NULL) {
			hm_dump_function("vs", vs, "metal_dump=fn", vsConstants, vsCount);
			if (fs != nil) hm_dump_function("fs", fs, "metal_dump=fn", fsConstants, fsCount);
		}
		if (program == NULL) {
			/* the core's sentence, passed through: the stage and the construct it refused, or the format by name -- and the
			 * fragment function's constants, which decide what it is */
			NSMutableString *fc = [NSMutableString string];

			for (unsigned i = 0; i < fsCount; i++) {
				if (fsConstants[i].bits != 0) [fc appendFormat:@" %u=%llu", fsConstants[i].index, (unsigned long long)fsConstants[i].bits];
			}
			/* ...and the vertex function's, which decide what IT is (VFX's custom_mesh_vert writes its position or
			 * not by them) */
			[fc appendString:@"; vertex constants not 0:"];
			for (unsigned i = 0; i < vsCount; i++) {
				if (vsConstants[i].bits != 0) [fc appendFormat:@" %u=%llu", vsConstants[i].index, (unsigned long long)vsConstants[i].bits];
			}
			hm_dump_refused("vs", vs);
			hm_dump_refused("fs", fs);
			for (unsigned i = 0; i < linkedCount; i++) {
				hm_print("airdump of the linked %s follows\n", linked[i].name);
				hm_air_dump_bytes(linked[i].bitcode, linked[i].size);
			}
			if (linkedCount != 0 && fsAir != nil) {
				hm_print("airdump of the fragment function %s follows\n", [[fs name] UTF8String]);
				hm_air_dump_bytes([fsAir bytes], [fsAir length]);
			}
			return [self hakiosRefuse:error what:"a render pipeline"
					      why:[NSString stringWithFormat:@"%@ + %@ for pixel format %u (fragment constants not 0:%@): %s", [vs name], [fs name],
							       format, fc, arcturus_engine_error()]];
		}
	}
	arcturus_engine_program_set_samples(program, samples);   /* 1, 2 or 4: judged above */
	if (!patch.patch_type && !hm_set_vertex_descriptor(program, [descriptor vertexDescriptor])) {
		NSString *why2 = [NSString stringWithFormat:@"the vertex descriptor: %s", arcturus_engine_error()];
		arcturus_engine_program_free(program);
		return [self hakiosRefuse:error what:"a render pipeline" why:why2];
	}
	{
		MTLRenderPipelineColorAttachmentDescriptor *c0 = [[descriptor colorAttachments] objectAtIndexedSubscript:0];

		arcturus_engine_program_set_blend(program, [c0 isBlendingEnabled] ? 1 : 0, (unsigned)[c0 rgbBlendOperation], (unsigned)[c0 alphaBlendOperation],
					       (unsigned)[c0 sourceRGBBlendFactor], (unsigned)[c0 destinationRGBBlendFactor],
					       (unsigned)[c0 sourceAlphaBlendFactor], (unsigned)[c0 destinationAlphaBlendFactor], (unsigned)[c0 writeMask]);
		for (unsigned i = 1; i < 8; i++) {
			MTLRenderPipelineColorAttachmentDescriptor *c = [[descriptor colorAttachments] objectAtIndexedSubscript:i];

			if (c == nil || [c pixelFormat] == MTLPixelFormatInvalid) {
				continue;
			}
			fetchTrial = NO;
			arcturus_engine_program_set_blend_at(program, i, [c isBlendingEnabled] ? 1 : 0, (unsigned)[c rgbBlendOperation],
							  (unsigned)[c alphaBlendOperation], (unsigned)[c sourceRGBBlendFactor],
							  (unsigned)[c destinationRGBBlendFactor], (unsigned)[c sourceAlphaBlendFactor],
							  (unsigned)[c destinationAlphaBlendFactor], (unsigned)[c writeMask]);
		}
	}
	if (hm_fps_on() || hm_tracing()) {
		NSString *fetches = hm_vertex_descriptor_fetch([descriptor vertexDescriptor]);

		if (fetches != nil) {
			hm_print("%s fetches through %s\n", arcturus_engine_program_name(program), [fetches UTF8String]);
		}
	}
	if (hm_fps_on() || hm_tracing() || hm_boot_arg_set("metal_skip=")) {
		/* the fragment function's constants beside the line: one function (fixed_frag_lph_cph) is most of what
		 * CoreAnimation draws, and its constants are what tell one of its pipelines from another in a log */
		arcturus_engine_constant fc[64];
		unsigned count = hm_function_constants([descriptor fragmentFunction], fc, 64);
		NSMutableString *set = [NSMutableString string];
		NSMutableString *zero = [NSMutableString string];

		for (unsigned i = 0; i < count; i++) {
			if (fc[i].bits != 0) [set appendFormat:@" %u=%llu", fc[i].index, (unsigned long long)fc[i].bits];
			else [zero appendFormat:@",%u", fc[i].index];
		}
		hm_note_constants(program, set);
		if (hm_tracing()) {
			/* the module this Metal hands over is the function already specialised (a few KB, not the library's
			 * 100), so its size and hash, not the library's, say which code a pipeline runs */
			NSData *air = hm_bitcode_for([descriptor fragmentFunction], [descriptor label], NO);
			uint32_t h = 2166136261u;
			const uint8_t *b = (const uint8_t *)[air bytes];

			for (NSUInteger i = 0; i < [air length]; i++) h = (h ^ b[i]) * 16777619u;
			hm_print("trace: %s (%p) defines %u constants; the zero ones%s; fragment bitcode %lu bytes, fnv %08x\n", arcturus_engine_program_name(program),
				 (void *)program, count, [zero UTF8String], (unsigned long)[air length], h);
			/* boot-arg metal_dump=FNV (a diagnostic): that module's bytes into the log in hex, for the host's own
			 * front end and compiler to take apart. What it prints is the system's code: it stays in the log. */
			{
				char args[1024] = {0}, *at;
				size_t size = sizeof(args) - 1;

				if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 && (at = strstr(args, "metal_dump=")) != NULL &&
				    (uint32_t)strtoul(at + 11, NULL, 16) == h) {
					for (NSUInteger o = 0; o < [air length]; o += 64) {
						char line[160];
						size_t n = 0;

						for (NSUInteger i = o; i < o + 64 && i < [air length]; i++) n += (size_t)snprintf(line + n, sizeof(line) - n, "%02x", b[i]);
						hm_print("dump %08x %06lx %s\n", h, (unsigned long)o, line);
					}
				}
			}
		}
		if (hm_fps_on() || hm_tracing()) {
			hm_print("linked %s (%p) in %.1f ms for pixel format %u: the vertex stage binds %u resources, the fragment stage %u; fragment "
				 "constants not 0:%s\n", arcturus_engine_program_name(program), (void *)program, (hm_now() - linkBegan) * 1e3, format,
				 arcturus_engine_program_resource_count(program, 0), arcturus_engine_program_resource_count(program, 1), [set UTF8String]);
		}
	}
	{
		ArcturusRenderPipelineState *state = [[ArcturusRenderPipelineState alloc] initWithHakiosDevice:self program:program descriptor:descriptor];
		arcturus_engine_constant fc[64];
		unsigned count = fs != nil ? hm_function_constants(fs, fc, 64) : 0;

		/* The buffer specialiser recompiles the entry alone after the link
		 * scope ends. A linked fragment must keep its original program. */
		if (patch.patch_type) [state hakiosSetPatch:&patch];
		else if (state != nil && fsAir != nil && !linkedFragment &&
		         !(hm_archive && (options & MTLPipelineOptionFailOnBinaryArchiveMiss))) {
			if (fetchTrial && count <= 64)
				arcturus_engine_program_trial_fetch(program, [fsAir bytes], [fsAir length], fc, count);
			[state hakiosKeepFragment:fsAir constants:fc count:count];
		}
		return state;
	}
}

- (id)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor error:(NSError **)error
{
	return [self hakiosRenderPipeline:descriptor options:0 record:nil error:error];
}

/* reflection read off the functions' own metadata (hm_refl_render): VFX skips every draw of a pipeline without it */
- (id)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor options:(MTLPipelineOption)options
				reflection:(MTLAutoreleasedRenderPipelineReflection *)reflection error:(NSError **)error
{
	id state = [self hakiosRenderPipeline:descriptor options:options record:nil error:error];

	if (reflection != NULL) {
		*reflection = state != nil ? hm_refl_render(descriptor, options) : nil;
	}
	return state;
}

/* Use the same handler scheduling and input lifetime as the compute paths above. */
- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor
			   completionHandler:(MTLNewRenderPipelineStateCompletionHandler)handler
{
	const bool async = hm_async_compilation();
	MTLRenderPipelineDescriptor *snapshot = async ? [descriptor copy] : descriptor;

	hm_compile_request(async, ^{
		NSError *error = nil;
		id state = [self newRenderPipelineStateWithDescriptor:snapshot error:&error];

		if (handler != NULL) {
			handler(state, error);
		}
		[state release];
	});
	if (async) {
		[snapshot release];
	}
}

- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor options:(MTLPipelineOption)options
			   completionHandler:(MTLNewRenderPipelineStateWithReflectionCompletionHandler)handler
{
	const bool async = hm_async_compilation();
	MTLRenderPipelineDescriptor *snapshot = async ? [descriptor copy] : descriptor;

	hm_compile_request(async, ^{
		NSError *error = nil;
		MTLRenderPipelineReflection *reflection = nil;
		id state = [self newRenderPipelineStateWithDescriptor:snapshot options:options reflection:&reflection error:&error];

		if (handler != NULL) {
			handler(state, reflection, error);
		}
		[state release];
	});
	if (async) {
		[snapshot release];
	}
}

/* The mesh and tile forms are _MTLDevice's own, and the mesh ones RE-ENTER the plain forms above on self with a render
 * descriptor derived from the mesh descriptor (the earlier plug-in read those four entry points): inherited, they would
 * hand a mesh pipeline to the vertex-plus-fragment builder and get something compiled rather than a refusal. Overridden
 * to refuse by name, every form, handlers called at once with the error. */
- (id)newRenderPipelineStateWithMeshDescriptor:(MTLMeshRenderPipelineDescriptor *)descriptor options:(MTLPipelineOption)options
				    reflection:(MTLAutoreleasedRenderPipelineReflection *)reflection error:(NSError **)error
{
	(void)descriptor; (void)options;
	if (reflection != NULL) {
		*reflection = nil;
	}
	return [self hakiosRefuse:error what:"a mesh render pipeline" why:@"mesh and object stages are not served; vertex + fragment pipelines are"];
}

- (id)newRenderPipelineStateWithMeshDescriptor:(MTLMeshRenderPipelineDescriptor *)descriptor error:(NSError **)error
{
	return [self newRenderPipelineStateWithMeshDescriptor:descriptor options:0 reflection:NULL error:error];
}

- (void)newRenderPipelineStateWithMeshDescriptor:(MTLMeshRenderPipelineDescriptor *)descriptor options:(MTLPipelineOption)options
			       completionHandler:(MTLNewRenderPipelineStateWithReflectionCompletionHandler)handler
{
	NSError *error = nil;
	id state = [self newRenderPipelineStateWithMeshDescriptor:descriptor options:options reflection:NULL error:&error];

	if (handler != NULL) {
		handler(state, nil, error);
	}
}

- (void)newRenderPipelineStateWithMeshDescriptor:(MTLMeshRenderPipelineDescriptor *)descriptor
			       completionHandler:(MTLNewRenderPipelineStateCompletionHandler)handler
{
	NSError *error = nil;
	id state = [self newRenderPipelineStateWithMeshDescriptor:descriptor options:0 reflection:NULL error:&error];

	if (handler != NULL) {
		handler(state, error);
	}
}

- (id)newRenderPipelineStateWithTileDescriptor:(MTLTileRenderPipelineDescriptor *)descriptor options:(MTLPipelineOption)options
				    reflection:(MTLAutoreleasedRenderPipelineReflection *)reflection error:(NSError **)error
{
	(void)descriptor; (void)options;
	if (reflection != NULL) {
		*reflection = nil;
	}
	return [self hakiosRefuse:error what:"a tile render pipeline"
			      why:@"tile shaders and imageblocks are Apple-GPU tile memory; this GPU draws straight to memory (sysmem) and has none"];
}

- (id)newRenderPipelineStateWithTileDescriptor:(MTLTileRenderPipelineDescriptor *)descriptor error:(NSError **)error
{
	return [self newRenderPipelineStateWithTileDescriptor:descriptor options:0 reflection:NULL error:error];
}

- (void)newRenderPipelineStateWithTileDescriptor:(MTLTileRenderPipelineDescriptor *)descriptor options:(MTLPipelineOption)options
			       completionHandler:(MTLNewRenderPipelineStateWithReflectionCompletionHandler)handler
{
	NSError *error = nil;
	id state = [self newRenderPipelineStateWithTileDescriptor:descriptor options:options reflection:NULL error:&error];

	if (handler != NULL) {
		handler(state, nil, error);
	}
}

- (void)newRenderPipelineStateWithTileDescriptor:(MTLTileRenderPipelineDescriptor *)descriptor
			       completionHandler:(MTLNewRenderPipelineStateCompletionHandler)handler
{
	NSError *error = nil;
	id state = [self newRenderPipelineStateWithTileDescriptor:descriptor options:0 reflection:NULL error:&error];

	if (handler != NULL) {
		handler(state, error);
	}
}

/* Metal Shading Language source is Metal's own to compile into AIR: _MTLDevice sends it to MTLCompilerService, which
 * runs under launchd, and the library that comes back holds AIR like any .metallib, which this plug-in's compiler then
 * takes function by function (bitcodeData). Without the service -- a program run before launchd -- there is no library,
 * and the base's NSError says so. */
- (id)newLibraryWithSource:(NSString *)source options:(MTLCompileOptions *)options error:(NSError **)error
{
	HM_MAIN_TIMED("newLibraryWithSource");
	NSError *mine = nil;
	id library = [super newLibraryWithSource:source options:options error:&mine];

	if (library == nil) {
		hm_print("refused: a library from source: the compiler service gave none: %s\n",
			 mine != nil ? [[mine localizedDescription] UTF8String] : "no error said");
	}
	if (error != NULL) {
		*error = mine;
	}
	return library;
}

/* A stitched library -- a graph of visible functions made into one, as RenderBox wraps IconRendering's glass effects
 * into custom_fn -- is the base class's to make (Metal's compiler service makes AIR of the graph); said here, what came
 * of it, since a pipeline then links its functions (hm_linked_of) */
- (id)newLibraryWithStitchedDescriptor:(id)descriptor error:(NSError **)error
{
	HM_MAIN_TIMED("newLibraryWithStitchedDescriptor");
	struct objc_super up = { self, [self superclass] };
	NSError *mine = nil;
	id library = nil;

	if ([[self superclass] instancesRespondToSelector:_cmd]) {
		library = ((id (*)(struct objc_super *, SEL, id, NSError **))objc_msgSendSuper)(&up, _cmd, descriptor, &mine);
	}
	{
		static unsigned told;

		if (told++ < 6) {
			hm_print("a stitched library (%lu functions, %lu graphs): %s%s\n",
			    (unsigned long)[[descriptor functions] count], (unsigned long)[[descriptor functionGraphs] count],
			    library != nil ? "made; its functions: " : "NONE: ",
			    library != nil ? [[[library functionNames] componentsJoinedByString:@", "] UTF8String]
					   : mine != nil ? [[mine localizedDescription] UTF8String]
							 : "the base class does not make them");
		}
	}
	if (error != NULL) {
		*error = mine;
	}
	return library;
}

- (void)newLibraryWithSource:(NSString *)source options:(MTLCompileOptions *)options
	   completionHandler:(MTLNewLibraryCompletionHandler)handler
{
	const bool async = hm_async_compilation();
	NSString *text = async ? [source copy] : source;
	MTLCompileOptions *settings = async ? [options copy] : options;

	hm_compile_request(async, ^{
		NSError *error = nil;
		id library = [self newLibraryWithSource:text options:settings error:&error];

		if (handler != NULL) {
			handler(library, error);
		}
		[library release];
	});
	if (async) {
		[text release];
		[settings release];
	}
}

/* --- textures --- */

/* The number a texture (gpuResourceID, uniqueIdentifier, gpuHandle) is told apart by for as long as it lives. A counter,
 * never the object's address: the allocator reuses addresses, and UIKit's image caches key on this number, so a texture
 * at a dead one's address would be served the dead one's picture. From 1, so that 0 stays "never set". */
static uint64_t
hm_next_resource_id(void)
{
	static uint64_t next;

	return __atomic_add_fetch(&next, 1, __ATOMIC_RELAXED);
}

/* the nil this device returns for a texture it cannot make, with the sentence that says why: Metal validates nothing before
 * this call (the base class has no -newTextureWithDescriptor: at all), so this line is the only account of the refusal */
static id
hm_refuse_texture(NSString *why)
{
	hm_print("refused: a texture: %s\n", [why UTF8String]);
	return nil;
}

/*
 * Whether a texture is made compressed (UBWC, arcturus_engine_texture_new_compressed): one the GPU only samples, which the
 * CPU fills through -replaceRegion: and reads through -getBytes: -- a 2D, one-level, single-sampled RGBA8 or BGRA8
 * texture of shared storage, used for ShaderRead alone, of 256x256 pixels or more. CoreAnimation's large
 * read-only textures are most of what its heavy frames read, and compressed they read in half the time (probe "UBWC").
 * Boot-arg metal_noubwc makes every texture linear as before.
 */
static BOOL
hm_compress_ok(void)
{
	static int off = -1;

	if (off < 0) {
		char args[1024] = {0};
		size_t size = sizeof(args) - 1;

		off = sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 && strstr(args, "metal_noubwc") != NULL;
	}
	return !off;
}

/*
 * ...and with boot-arg metal_ubwc_rt=1, CoreAnimation's offscreen render targets too: private, drawn into and sampled
 * (RenderTarget | ShaderRead, nothing else: no kernel stores into a compressed texture on this GPU, and a view in
 * another format than its sRGB pair would not read its bytes reinterpreted, the tiles holding every 8-bit format in one
 * order), of 65536 pixels or more -- the 832x1792, 896x1856 and 448x960 textures its
 * backdrop and blur passes draw and then read. An app-open frame is 31 passes, 17.8 ms on the GPU, eight of them over
 * the whole screen at 1-2.6 ms with 1 to 12 draws: some 18 MB a blended full-screen draw at ~14 GB/s, at the memory's
 * ceiling, and the same in GMEM. Compression is what moves fewer bytes. Private storage, because this processor never
 * reads such a texture (Metal forbids -getBytes: and -replaceRegion: on one; the core refuses both on a compressed render
 * target by name). Off: measured on the phone (05.12, logs/124423-run.log against logs/111626-run.log) it made two of
 * backboardd's render targets compressed in a whole run, a 258x258 and an 828x1792 -- the 832x1792, 832x1856 and 448x960
 * ones stayed linear, why not yet known -- and the passes into that 828x1792 (3 attachments, 13 to 56
 * tiles) took 2.8 ms at the median against 1.7, no frame more. metal_noubwc still turns every compressed texture off.
 */
static BOOL
hm_compress_rt_ok(void)
{
	static int on = -1;

	if (on < 0) {
		on = !hm_boot_arg_set("metal_ubwc_rt=0");
	}
	return on;
}

static BOOL
hm_compress(MTLTextureDescriptor *descriptor, MTLTextureUsage usage)
{
	const MTLPixelFormat fmt = [descriptor pixelFormat];
	const BOOL is8bit = fmt == MTLPixelFormatRGBA8Unorm || fmt == MTLPixelFormatRGBA8Unorm_sRGB ||
			    fmt == MTLPixelFormatBGRA8Unorm || fmt == MTLPixelFormatBGRA8Unorm_sRGB;
	const BOOL isRtFmt = is8bit || fmt == MTLPixelFormatRGBA16Float;

	if (!hm_compress_ok() || [descriptor textureType] != MTLTextureType2D || [descriptor mipmapLevelCount] != 1 || [descriptor sampleCount] != 1 ||
	    !isRtFmt || [descriptor width] * [descriptor height] < 65536) {
		return NO;
	}
	if (usage == MTLTextureUsageShaderRead && [descriptor storageMode] == MTLStorageModeShared) {
		return fmt == MTLPixelFormatRGBA8Unorm || fmt == MTLPixelFormatBGRA8Unorm;
	}
	/* Render targets in Private storage (8-bit and HDR RGBA16Float) */
	return hm_compress_rt_ok() && usage == (MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget) &&
	       [descriptor storageMode] == MTLStorageModePrivate;
}

/*
 * Memoryless textures' memory, kept for the next one. iOS 27's window server asks for its main pass's colour attachments
 * 1 and 2 (RGBA16F and the path renderer's R32F mask, 828x1792 here) memoryless, and anew for every frame: 17.5 MB a
 * frame from the kernel, zeroed and mapped for the GPU and given back, 40 buffers and 350 MB in 2 s at 10 frames a second
 * on the home screen at rest (fps: ... buffers, logs/102547-run.log). Nothing of a memoryless texture outlives its pass,
 * so the memory of one given up is as good as new for the next of the same shape: it is kept here (up to
 * HM_MEMORYLESS_KEEP bytes) and handed out again, uncleared, as Metal leaves a memoryless texture's contents undefined. A
 * command buffer still drawing into the old one is no hazard: the GPU takes passes one after the other off one ring, as
 * it does two passes into the same texture.
 */
#define HM_MEMORYLESS_KEEP      (96u << 20)
#define HM_MEMORYLESS_SLOTS     32

struct hm_memoryless {
	arcturus_engine_texture *texture;  /* NULL: an empty slot */
	unsigned type, format, width, height, levels;
	MTLTextureUsage usage;
	uint64_t bytes, given;          /* its size, and when it was given up (a count): the oldest makes way */
	ArcturusTrim *owner;            /* nil on the ordinary path. Drained before owner goes away. */
};
static uint64_t hm_memoryless_gives;
static struct hm_memoryless hm_memoryless_kept[HM_MEMORYLESS_SLOTS];
static uint64_t hm_memoryless_bytes;
static pthread_mutex_t hm_memoryless_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
	unsigned made, again;           /* for metal_fps: memoryless textures given new memory, and given kept memory */
	unsigned kept, freed;           /* ... and of those given up, the memory kept and the memory freed for want of room */
} hm_memoryless_stat;

/* Take only this device's idle references. A command buffer using a texture
 * still holds its own reference. Do not close anything under the texture lock. */
static uint64_t
hm_memoryless_pause(ArcturusTrim *owner, bool pause)
{
	arcturus_engine_texture *out[HM_MEMORYLESS_SLOTS];
	unsigned n = 0;
	uint64_t bytes = 0;
	pthread_mutex_lock(&hm_memoryless_lock);
	owner->pauseTextures = pause;
	if (pause) {
		for (unsigned i = 0; i < HM_MEMORYLESS_SLOTS; i++) {
			struct hm_memoryless *k = &hm_memoryless_kept[i];
			if (k->texture && k->owner == owner) {
				out[n++] = k->texture;
				bytes += k->bytes;
				*k = (struct hm_memoryless){ 0 };
			}
		}
		hm_memoryless_bytes -= bytes;
	}
	pthread_mutex_unlock(&hm_memoryless_lock);
	for (unsigned i = 0; i < n; i++) arcturus_engine_texture_free(out[i]);
	return bytes;
}

static uint64_t
hm_memoryless_size(unsigned format, unsigned width, unsigned height, unsigned levels)
{
	unsigned bw = 1, bh = 1, bytes = 0;
	uint64_t total = 0;

	if (!arcturus_engine_format_block(format, &bw, &bh, &bytes) || bytes == 0) return 0;
	for (unsigned l = 0; l < levels; l++) {
		const unsigned w = MAX(1u, width >> l), h = MAX(1u, height >> l);
		total += (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * bytes;
	}
	return total;
}

/* a kept texture of this shape, the caller's now; NULL when there is none */
static arcturus_engine_texture *
hm_memoryless_take(ArcturusTrim *owner, unsigned type, unsigned format, unsigned width, unsigned height, unsigned levels, MTLTextureUsage usage)
{
	arcturus_engine_texture *t = NULL;

	pthread_mutex_lock(&hm_memoryless_lock);
	for (unsigned i = 0; i < HM_MEMORYLESS_SLOTS; i++) {
		struct hm_memoryless *k = &hm_memoryless_kept[i];
		if (k->texture != NULL && k->owner == owner && k->type == type && k->format == format && k->width == width && k->height == height &&
		    k->levels == levels && k->usage == usage) {
			t = k->texture;
			hm_memoryless_bytes -= k->bytes;
			k->texture = NULL;
			break;
		}
	}
	if (t != NULL) hm_memoryless_stat.again++;
	else hm_memoryless_stat.made++;
	pthread_mutex_unlock(&hm_memoryless_lock);
	return t;
}

/* T, of that shape, kept for the next memoryless texture like it, the ones kept longest freed to make room (the lock
 * screen's shapes are not asked for again on the home screen, and kept they took the room of the home screen's) */
static void
hm_memoryless_give(ArcturusTrim *owner, arcturus_engine_texture *t, unsigned type, unsigned format, unsigned width, unsigned height, unsigned levels,
		   MTLTextureUsage usage)
{
	const uint64_t bytes = hm_memoryless_size(format, width, height, levels);
	arcturus_engine_texture *out[HM_MEMORYLESS_SLOTS];
	unsigned outs = 0;

	pthread_mutex_lock(&hm_memoryless_lock);
	while ((!owner || !owner->pauseTextures) && bytes != 0 && bytes <= HM_MEMORYLESS_KEEP) {
		struct hm_memoryless *free_slot = NULL, *oldest = NULL;
		for (unsigned i = 0; i < HM_MEMORYLESS_SLOTS; i++) {
			struct hm_memoryless *k = &hm_memoryless_kept[i];
			if (k->texture == NULL) {
				if (free_slot == NULL) free_slot = k;
			} else if (k->owner == owner && (oldest == NULL || k->given < oldest->given)) {
				oldest = k;
			}
		}
		if (free_slot != NULL && hm_memoryless_bytes + bytes <= HM_MEMORYLESS_KEEP) {
			*free_slot = (struct hm_memoryless){ t, type, format, width, height, levels, usage, bytes, ++hm_memoryless_gives, owner };
			hm_memoryless_bytes += bytes;
			t = NULL;
			break;
		}
		if (oldest == NULL) break;
		out[outs++] = oldest->texture;
		hm_memoryless_bytes -= oldest->bytes;
		oldest->texture = NULL;
	}
	if (t != NULL) hm_memoryless_stat.freed++;
	else hm_memoryless_stat.kept++;
	pthread_mutex_unlock(&hm_memoryless_lock);
	if (t != NULL) arcturus_engine_texture_free(t);
	for (unsigned i = 0; i < outs; i++) arcturus_engine_texture_free(out[i]);
}

/*
 * The one gate a texture descriptor passes here, by hand. Metal's own validator (-[MTLTextureDescriptorInternal
 * validateWithDevice:]) is an assert that ends in abort(), like every validation context of this Metal, so it is never
 * called; and _MTLDevice has no -newTextureWithDescriptor: of its own to fall back on. What is served is what arcturus-engine's
 * texture.hpp serves: one 2D level, one slice, one sample, shared memory, read and/or written by a kernel. The type, the
 * pixel format and the usage bits go to arcturus_engine_texture_new as Metal's own numbers, so a format outside its table is
 * refused by the core with the format's name, and nothing here translates them a second time.
 */
- (id)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
{
	return [self hakiosNewTextureWithDescriptor:descriptor host:NULL];
}

- (id)hakiosNewTextureWithDescriptor:(MTLTextureDescriptor *)descriptor host:(const struct hm_host_texture *)host
{
	HM_MAIN_TIMED("newTextureWithDescriptor");
	arcturus_engine_texture *texture;
	MTLTextureUsage usage;
	MTLTextureSwizzleChannels swizzle;

	if (descriptor != nil && [descriptor pixelFormat] == MTLPixelFormatDepth16Unorm) {
		/* Depth16Unorm, kept as Depth32Float (hm_depth16): the same tests, depths from 0 to 1 when sampled, finer steps */
		MTLTextureDescriptor *wide = [[descriptor copy] autorelease];
		id made;

		[wide setPixelFormat:MTLPixelFormatDepth32Float];
		HM_ONCE("a Depth16Unorm texture was asked for; it is made Depth32Float, the depth format the hardware path here has, "
			"and answers Depth16Unorm\n");
		made = [self newTextureWithDescriptor:wide];
		if (made != nil) {
			[made hakiosAskedFormat:MTLPixelFormatDepth16Unorm];
		}
		return made;
	}
	if (hm_timeline_on() && descriptor != nil && [descriptor width] * [descriptor height] >= 500000) {
		hm_print("timeline: a texture of %lux%lu, format %lu, storage %lu, usage %#lx (not a surface)\n", (unsigned long)[descriptor width],
			 (unsigned long)[descriptor height], (unsigned long)[descriptor pixelFormat], (unsigned long)[descriptor storageMode],
			 (unsigned long)[descriptor usage]);
	}
	if (descriptor == nil || ![descriptor isKindOfClass:[MTLTextureDescriptor class]]) {
		return hm_refuse_texture([NSString stringWithFormat:@"the descriptor is %s, not an MTLTextureDescriptor",
							    descriptor != nil ? class_getName(object_getClass(descriptor)) : "nil"]);
	}
	if ([descriptor textureType] > MTLTextureType3D) {
		return hm_refuse_texture([NSString stringWithFormat:@"texture type %lu is past 3D (7): a multisample array or a texture buffer, "
							    "not served", (unsigned long)[descriptor textureType]]);
	}
	if ([descriptor arrayLength] != 1 && [descriptor textureType] != MTLTextureType2DArray && [descriptor textureType] != MTLTextureType1DArray &&
	    [descriptor textureType] != MTLTextureTypeCubeArray) {
		return hm_refuse_texture([NSString stringWithFormat:@"an array of %lu slices; one slice is served",
							    (unsigned long)[descriptor arrayLength]]);
	}
	/* a multisample texture is a render target of 2 or 4 samples a pixel, resolved at the end of its pass (the core's
	 * arcturus_engine_texture_new_multisample refuses another count or use by name) */
	const unsigned samples = hm_target_samples(_hmMaxSamples, [descriptor sampleCount]);
	if (!samples || (samples != 1) != ([descriptor textureType] == MTLTextureType2DMultisample)) {
		return hm_refuse_texture([NSString stringWithFormat:@"%lu samples for texture type %lu; 2 or 4 for a 2D multisample "
							    "texture (4), 1 otherwise", (unsigned long)[descriptor sampleCount], (unsigned long)[descriptor textureType]]);
	}
	if ([descriptor depth] != 1 && [descriptor textureType] != MTLTextureType3D) {
		return hm_refuse_texture([NSString stringWithFormat:@"depth %lu for a 2D texture (it has depth 1)", (unsigned long)[descriptor depth]]);
	}
	if ([descriptor textureType] == MTLTextureType1D && [descriptor height] != 1) {
		return hm_refuse_texture([NSString stringWithFormat:@"a 1D texture %lu high (it has height 1)", (unsigned long)[descriptor height]]);
	}
	if ([descriptor width] > 0xffffffffUL || [descriptor height] > 0xffffffffUL) {
		return hm_refuse_texture([NSString stringWithFormat:@"%lux%lu does not fit the core's 32-bit sizes",
							    (unsigned long)[descriptor width], (unsigned long)[descriptor height]]);
	}
	usage = [descriptor usage];
	/* the right to make views of it later: the view that changes nothing is made, one that reinterprets the format is
	 * refused by name where it is asked for (-newTextureViewWithPixelFormat:...), so the bit is nothing to refuse here */
	usage &= ~(MTLTextureUsage)MTLTextureUsagePixelFormatView;
	/* 0x10000 and 0x20000: the two private hints a later Metal names after PixelFormatView in its usage strings,
	 * MTLTextureUsageNoConcurrentAccess and MTLTextureUsageBlockWritesOnly (iOS 27.2's shared cache). They promise the
	 * driver how a texture will be used, so that it may compress it or skip synchronisation; a texture here is linear
	 * and uncompressed, and there is nothing either promise changes. iOS 27's window server asks for 0x10005 (2470
	 * refusals in one boot while they were refused, and with them part of every frame). */
	if (usage & 0x30000) {
		HM_ONCE("a texture was asked for with usage %#lx: the private hints 0x10000 and 0x20000 change nothing for a linear "
			"uncompressed texture, and are dropped\n", (unsigned long)usage);
		usage &= ~(MTLTextureUsage)0x30000;
	}
	/* ShaderRead, ShaderWrite and RenderTarget (4) all go to arcturus_engine_texture_new as Metal's bits: the layout is the
	 * same linear one for all three, and the usage decides what a dispatch (write) or a draw (render target) may do to
	 * the texture, each refused by name without its bit */
	if (usage & ~(MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget)) {
		return hm_refuse_texture([NSString stringWithFormat:@"usage %#lx has bits this plug-in does not know", (unsigned long)usage]);
	}
	if (usage == MTLTextureUsageUnknown) {
		/* Metal's pre-iOS 9 default, which lets a texture be used every way; here that is read and written by a
		 * kernel and drawn into by a render pass */
		HM_ONCE("a texture was asked for with usage Unknown (0); it is given shader read, shader write and render target, the "
			"three uses one has here\n");
		usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget;
		if ([descriptor pixelFormat] == MTLPixelFormatDepth32Float || [descriptor pixelFormat] == MTLPixelFormatDepth32Float_Stencil8 ||
		    [descriptor pixelFormat] == MTLPixelFormatStencil8) {
			usage = MTLTextureUsageRenderTarget;   /* a depth texture is tiled and is an attachment alone (arcturus-engine's texture.hpp) */
		}
		{
			unsigned bw = 1, bh = 1, bytes = 0;

			if ([descriptor pixelFormat] == MTLPixelFormatA1BGR5Unorm || [descriptor pixelFormat] == MTLPixelFormatABGR4Unorm ||
			    [descriptor pixelFormat] == MTLPixelFormatRGB9E5Float ||
			    (arcturus_engine_format_block((unsigned)[descriptor pixelFormat], &bw, &bh, &bytes) && (bw > 1 || bh > 1))) {
				usage = MTLTextureUsageShaderRead;   /* only a sampling view is available */
			} else if ([descriptor textureType] == MTLTextureTypeCubeArray || [descriptor textureType] == MTLTextureType1DArray) {
				/* their faces and layers are drawn into and sampled; a kernel does not store into them here */
				usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
			}
		}
	}
	if ([descriptor pixelFormat] == MTLPixelFormatStencil8 && (usage & MTLTextureUsageShaderWrite)) {
		return hm_refuse_texture(@"Stencil8 cannot be a shader write target");
	}
	/* Memoryless is a render target an Apple GPU keeps in tile memory alone, its contents undefined past the pass. This GPU
	 * draws into memory (sysmem), so the texture is given memory like any other: what Metal leaves undefined is kept, which
	 * is one of the things undefined allows. CoreAnimation asks for these for its blur and backdrop passes, and a refusal
	 * here was a pass with no texture and a layer drawn from nothing. */
	if ([descriptor storageMode] == MTLStorageModeMemoryless) {
		HM_ONCE("a texture was asked for with memoryless storage; this GPU has no tile memory to keep it in, so it is given "
			"memory as any other texture is\n");
	}
	if ([descriptor storageMode] == MTLStorageModePrivate) {
		HM_ONCE("a texture was asked for with private storage; every texture here is shared memory, and that is what is "
			"given (the GPU reads the same pages the processor maps)\n");
	}
	if ([descriptor compressionType] != MTLTextureCompressionTypeLossless) {
		return hm_refuse_texture([NSString stringWithFormat:@"compression type %ld; this GPU's linear layout is not compressed "
							    "(lossless, 0, is what every texture here is)", (long)[descriptor compressionType]]);
	}
	swizzle = [descriptor swizzle];
	const BOOL remap = swizzle.red != MTLTextureSwizzleRed || swizzle.green != MTLTextureSwizzleGreen ||
	    swizzle.blue != MTLTextureSwizzleBlue || swizzle.alpha != MTLTextureSwizzleAlpha;
	/* Validate against the same descriptor rules as a regular texture, then
	 * try the caller's pages before allocating any backing or choosing UBWC.
	 * Leave the callback disarmed until both wrappers have succeeded. */
	if (host && host->bytes && host->length && !remap && [descriptor textureType] == MTLTextureType2D &&
	    [descriptor storageMode] == MTLStorageModeShared && [descriptor mipmapLevelCount] == 1 &&
	    [descriptor pixelFormat] <= UINT32_MAX && [descriptor sampleCount] == 1) {
		struct hm_host_caller *c = host->deallocator ? calloc(1, sizeof(*c)) : NULL;
		if (!host->deallocator || c) {
			BOOL astc = hm_host_astc && ([descriptor pixelFormat] == MTLPixelFormatASTC_4x4_LDR ||
			    [descriptor pixelFormat] == MTLPixelFormatASTC_4x4_sRGB);
			BOOL tight = hm_astc_tight && [descriptor pixelFormat] == MTLPixelFormatASTC_4x4_LDR &&
			    [descriptor width] == 1080 && [descriptor height] == 2400;
			if (tight)
				texture = arcturus_engine_texture_new_host_astc_tight(
				    _gpu, host->bytes, host->length, (unsigned)[descriptor pixelFormat], (unsigned)[descriptor width],
				    (unsigned)[descriptor height], (unsigned)usage, c ? hm_host_released : NULL, c, hm_astc_guarded);
			else
				texture = (astc ? arcturus_engine_texture_new_host_astc : arcturus_engine_texture_new_host)(
				    _gpu, host->bytes, host->length, (unsigned)[descriptor pixelFormat], (unsigned)[descriptor width],
				    (unsigned)[descriptor height], (unsigned)usage, c ? hm_host_released : NULL, c);
			if (!texture && (astc || hm_copy_log))
				hm_print("metal-nocopy-tex: fallback fmt=%lu %lux%lu reason=%s\n", (unsigned long)[descriptor pixelFormat],
				    (unsigned long)[descriptor width], (unsigned long)[descriptor height], arcturus_engine_error());
			if (texture) {
				ArcturusTexture *made = [ArcturusTexture alloc];
				if (!made) {
					arcturus_engine_texture_free(texture);
					return nil;
				}
				made = [made initWithHakiosDevice:self texture:texture descriptor:descriptor usage:usage];
				if (made && c) *c = (struct hm_host_caller){ [host->deallocator copy], host->bytes, host->length };
				return made;
			}
			free(c);
		}
	}
	/* (a memoryless texture of one 1D or 2D slice: its memory from hm_memoryless_take, and back there at its dealloc) */
	const BOOL memoryless = [descriptor storageMode] == MTLStorageModeMemoryless && !hm_compress(descriptor, usage) &&
				([descriptor textureType] == MTLTextureType2D || [descriptor textureType] == MTLTextureType1D);
	/* (metal_ubwc_rt=1 with metal_fps: a large render target left linear says what of it hm_compress turned down, the first 12) */
	static unsigned linearSaid;
	if (hm_compress_rt_ok() && hm_fps_on() && linearSaid < 12 && ([descriptor usage] & MTLTextureUsageRenderTarget) != 0 &&
	    [descriptor width] * [descriptor height] >= 65536 && !hm_compress(descriptor, usage)) {
		linearSaid++;
		hm_print("a render target left linear: %lux%lu, type %lu, format %lu, levels %lu, samples %lu, storage %lu, usage %#lx (asked %#lx)\n",
			 (unsigned long)[descriptor width], (unsigned long)[descriptor height], (unsigned long)[descriptor textureType],
			 (unsigned long)[descriptor pixelFormat], (unsigned long)[descriptor mipmapLevelCount], (unsigned long)[descriptor sampleCount],
			 (unsigned long)[descriptor storageMode], (unsigned long)usage, (unsigned long)[descriptor usage]);
	}
	const unsigned shape[5] = { (unsigned)[descriptor textureType], (unsigned)[descriptor pixelFormat], (unsigned)[descriptor width],
				    (unsigned)[descriptor height], (unsigned)[descriptor mipmapLevelCount] };
	/* the mip levels are the core's (texture.hpp: fdl6_layout's rule, which the TP follows): it refuses a count past the
	 * bottom of the chain with the numbers */
	if ([descriptor textureType] == MTLTextureType2DMultisample) {
		/* drawn into and resolved, never read or written by a shader here: the shader bits Metal's Unknown default
		 * gives are dropped rather than refused */
		texture = arcturus_engine_texture_new_multisample(_gpu, (unsigned)[descriptor pixelFormat], (unsigned)[descriptor width],
							       (unsigned)[descriptor height], samples,
							       (unsigned)(usage & ~(MTLTextureUsage)MTLTextureUsageShaderWrite));
		if (hm_ms_stencil && texture && [descriptor pixelFormat] == MTLPixelFormatDepth32Float_Stencil8 &&
		    (([descriptor height] + 15) & 16)) {
			HM_ONCE("metal-ms-stencil: short D32S8 plane %lux%lu samples=%u\n",
			    (unsigned long)[descriptor width], (unsigned long)[descriptor height], samples);
		}
		if (texture != NULL && [descriptor sampleCount] == 4 && hm_fps_on()) {
			static dispatch_once_t firstFour;
			dispatch_once(&firstFour, ^{
				hm_print("msaa: requested 4, allocated %u samples per pixel\n", arcturus_engine_texture_samples(texture));
			});
		}
	} else if ([descriptor textureType] == MTLTextureType1DArray || [descriptor textureType] == MTLTextureTypeCubeArray ||
		   [descriptor textureType] == MTLTextureTypeCube || [descriptor textureType] == MTLTextureType2DArray) {
		/* the layered types, with their mip levels (each layer the chain of them). A cube's and a cube array's slices
		 * are its faces, six a cube, as Metal's slice numbering has them; a 1D array is one row high */
		const MTLTextureType type = [descriptor textureType];
		const BOOL faces = type == MTLTextureTypeCube || type == MTLTextureTypeCubeArray;
		const NSUInteger layers = faces ? hm_cube_faces(descriptor) : [descriptor arrayLength];
		if (faces && layers == 0) {
			return hm_refuse_texture(@"a cube needs six square faces per cube and at most 2048 faces in total");
		}
		texture = arcturus_engine_texture_new_layered(_gpu, (unsigned)type, (unsigned)[descriptor pixelFormat], (unsigned)[descriptor width],
							   faces ? (unsigned)[descriptor width] : type == MTLTextureType1DArray ? 1 : (unsigned)[descriptor height],
							   (unsigned)layers, (unsigned)[descriptor mipmapLevelCount], (unsigned)usage);
	} else if ([descriptor textureType] == MTLTextureType3D) {
		if ([descriptor depth] > UINT32_MAX || [descriptor mipmapLevelCount] > UINT32_MAX)
			return hm_refuse_texture(@"the volume depth or level count exceeds 32 bits");
		texture = arcturus_engine_texture_new_layered(_gpu, MTLTextureType3D, (unsigned)[descriptor pixelFormat], (unsigned)[descriptor width],
							   (unsigned)[descriptor height], (unsigned)[descriptor depth],
							   (unsigned)[descriptor mipmapLevelCount], (unsigned)usage);
		/* (a chain of levels this GPU's descriptor cannot hold -- MIN_LAYERSZ, texture.cpp -- as the one level every volume
		 * had until 2027-01-01, and said) */
		if (texture == NULL && [descriptor mipmapLevelCount] > 1) {
			HM_ONCE("a %lux%lux%lu volume of %lu levels has only its first: %s\n", (unsigned long)[descriptor width],
				(unsigned long)[descriptor height], (unsigned long)[descriptor depth], (unsigned long)[descriptor mipmapLevelCount],
				arcturus_engine_error());
			texture = arcturus_engine_texture_new_layered(_gpu, MTLTextureType3D, (unsigned)[descriptor pixelFormat],
								   (unsigned)[descriptor width], (unsigned)[descriptor height],
								   (unsigned)[descriptor depth], 1, (unsigned)usage);
		}
	} else if (hm_compress(descriptor, usage)) {
		texture = arcturus_engine_texture_new_compressed(_gpu, (unsigned)[descriptor pixelFormat], (unsigned)[descriptor width],
							      (unsigned)[descriptor height], (unsigned)usage);
		if (hm_timeline_on()) {
			hm_print("timeline: a compressed texture of %lux%lu, format %lu, usage %#lx: %s\n", (unsigned long)[descriptor width],
				 (unsigned long)[descriptor height], (unsigned long)[descriptor pixelFormat], (unsigned long)usage,
				 texture != NULL ? "made" : arcturus_engine_error());
		}
		/* (a render target made compressed, metal_ubwc_rt=1: the first 6 said, with metal_fps) */
		static unsigned rtSaid;
		if (texture != NULL && (usage & MTLTextureUsageRenderTarget) != 0 && hm_fps_on() && rtSaid < 6) {
			rtSaid++;
			hm_print("a compressed render target of %lux%lu, format %lu\n", (unsigned long)[descriptor width], (unsigned long)[descriptor height],
				 (unsigned long)[descriptor pixelFormat]);
		}
		/* (a layout the core does not give -- a build without Mesa's, a size it has none for -- is a linear texture, as
		 * before compression: the same pixels, more bytes) */
		if (texture == NULL) {
			HM_ONCE("a compressed %lux%lu texture was not made (%s): one that is not is made linear instead\n", (unsigned long)[descriptor width],
				(unsigned long)[descriptor height], arcturus_engine_error());
			texture = arcturus_engine_texture_new_levels(_gpu, (unsigned)[descriptor textureType], (unsigned)[descriptor pixelFormat],
								  (unsigned)[descriptor width], (unsigned)[descriptor height], 1, (unsigned)usage);
		}
	} else {
		texture = NULL;
		if (memoryless) {
			texture = hm_memoryless_take(_trim, shape[0], shape[1], shape[2], shape[3], shape[4], usage);
		}
		if (texture == NULL) {
			texture = arcturus_engine_texture_new_levels(_gpu, (unsigned)[descriptor textureType], (unsigned)[descriptor pixelFormat],
								  (unsigned)[descriptor width], (unsigned)[descriptor height],
								  (unsigned)[descriptor mipmapLevelCount], (unsigned)usage);
		}
	}
	if (texture == NULL) {
		/* the core's own sentence: the format by name, a size outside 1..32767, or no memory */
		return hm_refuse_texture([NSString stringWithFormat:@"%lux%lu, pixel format %lu, usage %#lx: %s", (unsigned long)[descriptor width],
							    (unsigned long)[descriptor height], (unsigned long)[descriptor pixelFormat],
							    (unsigned long)usage, arcturus_engine_error()]);
	}
	/* (private and memoryless memory is the GPU's alone: what a pass in tiles leaves undefined there is not loaded again) */
	arcturus_engine_texture_set_gpu_only(texture, [descriptor storageMode] == MTLStorageModePrivate || memoryless);
	/* The probe needs creation provenance. The public storageMode answer
	 * alone cannot distinguish this allocation from memoryless or heap use. */
	if (hm_same_tracking() && !hm_heap_texture && !memoryless && !remap &&
	    [descriptor storageMode] == MTLStorageModePrivate && [descriptor textureType] == MTLTextureType2D &&
	    [descriptor depth] == 1 && [descriptor arrayLength] == 1 &&
	    [descriptor usage] == (MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead))
		arcturus_engine_texture_same_private(texture);
	if (hm_merge_rename) {
		arcturus_engine_texture_mask_origin(texture, hm_heap_texture != 0, [descriptor storageMode] == MTLStorageModePrivate,
		    remap, [descriptor usage] == (MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead));
	}
	ArcturusTexture *made = [[ArcturusTexture alloc] initWithHakiosDevice:self texture:texture descriptor:descriptor usage:usage];
	/* The pool key has no swizzle. A remapped handle must never return as an identity texture. */
	if (remap && made != nil && ![made hakiosApplySwizzle:swizzle]) {
		[made release];
		return nil;
	}
	if (hm_merge_rename && !remap && !hm_heap_texture && [descriptor storageMode] == MTLStorageModePrivate &&
	    [descriptor pixelFormat] == MTLPixelFormatRGBA16Float && [descriptor textureType] == MTLTextureType2D &&
	    [descriptor sampleCount] == 1 && [descriptor mipmapLevelCount] == 1 && [descriptor depth] == 1 &&
	    [descriptor arrayLength] == 1 && [descriptor width] <= 448 && [descriptor height] <= 448 &&
	    [descriptor usage] == (MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead)) [made hakiosPrepareMask];
	if (!remap && memoryless && made != nil) [made hakiosKeepMemoryAs:shape];
	return made;
}

/* An IOSurface is the window server's memory, and what CAMetalLayer makes its drawables of: the texture is the
 * surface's own pixels (arcturus-engine asks the kernel for the surface's memory as a GPU buffer), so drawing into it is
 * drawing into what the compositor reads. A refusal here is LOUD and named, never a quiet nil: the earlier plug-in's
 * nil became a drawable with a nil texture that CoreAnimation asserted on somewhere else. */
- (id)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor iosurface:(IOSurfaceRef)surface plane:(NSUInteger)plane
{
	HM_MAIN_TIMED("newTextureWithDescriptor:iosurface:");
	if (hm_timeline_on() && descriptor != nil && [descriptor width] * [descriptor height] >= 500000) {
		hm_print("timeline: a texture of %lux%lu, format %lu, usage %#lx, over surface %u\n", (unsigned long)[descriptor width],
			 (unsigned long)[descriptor height], (unsigned long)[descriptor pixelFormat], (unsigned long)[descriptor usage],
			 surface != NULL ? IOSurfaceGetID(surface) : 0);
	}
	/* (and with metal_ubwc_rt=1 and metal_fps: a large render target over a surface, the first 6) */
	static unsigned surfaceSaid;
	if (hm_compress_rt_ok() && hm_fps_on() && surfaceSaid < 6 && descriptor != nil && ([descriptor usage] & MTLTextureUsageRenderTarget) != 0 &&
	    [descriptor width] * [descriptor height] >= 65536) {
		surfaceSaid++;
		hm_print("a render target over surface %u: %lux%lu, format %lu, usage %#lx\n", surface != NULL ? IOSurfaceGetID(surface) : 0,
			 (unsigned long)[descriptor width], (unsigned long)[descriptor height], (unsigned long)[descriptor pixelFormat],
			 (unsigned long)[descriptor usage]);
	}
	MTLTextureUsage usage;
	arcturus_engine_texture *texture;
	ArcturusTexture *t;

	/* The kernel hands the surface's memory to the GPU by its ID (arcturus-engine: Texture::wrapSurface), so the texture's
	 * rows are the surface's: what the display or another process reads is what is drawn. Only the descriptor's shape is
	 * checked here; the rows, the FourCC against the format and the size are arcturus-engine's to judge, by name. */
	if (descriptor == nil || ![descriptor isKindOfClass:[MTLTextureDescriptor class]] || surface == NULL) {
		return hm_refuse_texture(@"an IOSurface texture needs an MTLTextureDescriptor and a surface");
	}
	if ([descriptor textureType] != MTLTextureType2D || [descriptor mipmapLevelCount] != 1 || [descriptor sampleCount] != 1 ||
	    [descriptor arrayLength] != 1) {
		return hm_refuse_texture([NSString stringWithFormat:@"an IOSurface texture of type %lu, %lu levels, %lu samples, %lu slices: a "
							    "single-level 2D texture is what a surface takes", (unsigned long)[descriptor textureType],
							    (unsigned long)[descriptor mipmapLevelCount], (unsigned long)[descriptor sampleCount],
							    (unsigned long)[descriptor arrayLength]]);
	}
	if (hm_trace_row && IOSurfaceGetBytesPerRow(surface) == hm_trace_row) {
		static atomic_uint said;
		if (atomic_fetch_add(&said, 1) < 64)
			hm_print("surf-row: import sid=%u %ux%u fmt=%u usage=%x plane=%u row=%u\n", IOSurfaceGetID(surface),
			    (unsigned)[descriptor width], (unsigned)[descriptor height], (unsigned)[descriptor pixelFormat],
			    (unsigned)[descriptor usage], (unsigned)plane, hm_trace_row);
	}
	usage = [descriptor usage];
	if (usage == MTLTextureUsageUnknown) {
		usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
	}
	usage &= MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget;
	/*
	 * A framebuffer with a rotation (MTLTextureDescriptor's private -rotation, 1 to 3 quarter turns): backboardd makes
	 * one when an application turns the screen, a 2436 x 1125 texture over the 1125 x 2436 display surface, and draws
	 * it landscape whatever the device answers for render target rotation. The RB writes rows as they lie, so it draws
	 * into a texture of its own of the descriptor's size, kept with the surface's texture so that a pass loading the
	 * last frame finds it there, and the 2D engine lays it into the surface turned (-hakiosTurnInto:, at the command
	 * buffer's commit).
	 */
	{
		const NSUInteger rotation = [descriptor respondsToSelector:sel_getUid("rotation")] ?
						    ((NSUInteger (*)(id, SEL))objc_msgSend)(descriptor, sel_getUid("rotation")) : 0;

		if (rotation >= 1 && rotation <= 3 && IOSurfaceGetPlaneCount(surface) <= 1 && plane == 0) {
			const BOOL quarter = rotation != 2;
			const size_t sw = IOSurfaceGetWidth(surface), sh = IOSurfaceGetHeight(surface);

			if (quarter ? ([descriptor width] == sh && [descriptor height] == sw) : ([descriptor width] == sw && [descriptor height] == sh)) {
				arcturus_engine_texture *upright = arcturus_engine_texture_new_iosurface(_gpu, IOSurfaceGetID(surface), 0, (unsigned)[descriptor pixelFormat],
												   (unsigned)sw, (unsigned)sh,
												   (unsigned)(MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget));
				arcturus_engine_texture *drawn = upright == NULL ? NULL :
							      arcturus_engine_texture_new_levels(_gpu, 2, (unsigned)[descriptor pixelFormat], (unsigned)[descriptor width],
											      (unsigned)[descriptor height], 1,
											      (unsigned)(MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget));

				if (drawn != NULL) {
					HM_ONCE("a framebuffer turned by rotation %lu over IOSurface %u (%zux%zu) is drawn %lux%lu and turned into the "
						"surface by the 2D engine at each commit\n", (unsigned long)rotation, IOSurfaceGetID(surface), sw, sh,
						(unsigned long)[descriptor width], (unsigned long)[descriptor height]);
					t = [[ArcturusTexture alloc] initWithHakiosDevice:self texture:drawn descriptor:descriptor
										       usage:MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget];
					[t hakiosSetIOSurface:surface plane:0];
					/* Metal's rotation n is the 2D engine's a6xx_rotation n (a guess the display settles: see the
					 * screenshots of a turned screen) */
					[t hakiosSetTurned:upright rotation:(unsigned)rotation];
					return t;
				}
				if (upright != NULL) {
					arcturus_engine_texture_free(upright);
				}
			}
		}
	}
	/*
	 * One plane of a surface of several as a plain texture: an R8 view of a '420f' surface's luma, an RG8 one of its
	 * chroma -- what a kernel writes a frame through (PosterBoard's, over a 1024x2048 '420f': refused as "2 planes" until
	 * 30.11). The plane where the surface's own description puts it, at the GPU's alignment or refused by name. (The
	 * private two-plane formats, 500 and 540, below: both planes as one texture, sampled.)
	 */
	if (IOSurfaceGetPlaneCount(surface) > 1 && plane < IOSurfaceGetPlaneCount(surface) && [descriptor pixelFormat] != 500 &&
	    [descriptor pixelFormat] != 540) {
		const uint8_t *base = IOSurfaceGetBaseAddress(surface), *at = IOSurfaceGetBaseAddressOfPlane(surface, plane);
		arcturus_engine_texture *one = base != NULL && at != NULL && at >= base ?
			arcturus_engine_texture_new_iosurface_plane(_gpu, IOSurfaceGetID(surface), (unsigned)[descriptor pixelFormat],
								 (unsigned)[descriptor width], (unsigned)[descriptor height], (unsigned)usage,
								 (uint64_t)(at - base), (unsigned)IOSurfaceGetBytesPerRowOfPlane(surface, plane),
								 (unsigned)IOSurfaceGetWidthOfPlane(surface, plane),
								 (unsigned)IOSurfaceGetHeightOfPlane(surface, plane),
								 (unsigned)IOSurfaceGetBytesPerElementOfPlane(surface, plane)) : NULL;

		if (one == NULL) {
			return hm_refuse_texture([NSString stringWithFormat:@"plane %lu of IOSurface %u ('%c%c%c%c', %zu planes) as format %lu: %s",
								    (unsigned long)plane, IOSurfaceGetID(surface),
								    (char)(IOSurfaceGetPixelFormat(surface) >> 24), (char)(IOSurfaceGetPixelFormat(surface) >> 16),
								    (char)(IOSurfaceGetPixelFormat(surface) >> 8), (char)IOSurfaceGetPixelFormat(surface),
								    IOSurfaceGetPlaneCount(surface), (unsigned long)[descriptor pixelFormat],
								    base == NULL || at == NULL ? "the surface has no address for the plane" : arcturus_engine_error()]);
		}
		HM_ONCE("a texture over plane %lu of a surface of %zu planes ('%c%c%c%c'), format %lu: the plane's rows as they lie\n",
			(unsigned long)plane, IOSurfaceGetPlaneCount(surface), (char)(IOSurfaceGetPixelFormat(surface) >> 24),
			(char)(IOSurfaceGetPixelFormat(surface) >> 16), (char)(IOSurfaceGetPixelFormat(surface) >> 8),
			(char)IOSurfaceGetPixelFormat(surface), (unsigned long)[descriptor pixelFormat]);
		t = [[ArcturusTexture alloc] initWithHakiosDevice:self texture:one descriptor:descriptor usage:usage];
		[t hakiosSetIOSurface:surface plane:plane];
		return t;
	}
	if (([descriptor pixelFormat] == 500 || [descriptor pixelFormat] == 540) && IOSurfaceGetPlaneCount(surface) == 2 && plane == 0) {
		/* the private two-plane formats a decoded picture is sampled through, read and never drawn into: 500,
		 * CoreAnimation's for a photo, sampled as RGB; and 540 (MTLPixelFormatRGB8_420_2P by the descriptor's own
		 * description), VideoToolbox's for the live wallpaper's 512x512 '420f' frames, sampled as the planes'
		 * own values (-hakiosConvertYCbCr) */
		/* as an RGBA8 copy converted from the planes (-hakiosShadowYCbCr:): the texture unit here does not convert
		 * as Apple's does */
		/* (compressed where it is large enough, as hm_compress decides for a texture of its own: the copy is sampled
		 * and only ever written through replace, and SpringBoard's heavy frames read a 1105x1160 one most after the
		 * wallpaper) */
		arcturus_engine_texture *copy = NULL;
		if (hm_compress_ok() && [descriptor width] * [descriptor height] >= 65536) {
			copy = arcturus_engine_texture_new_compressed(_gpu, 70, (unsigned)[descriptor width], (unsigned)[descriptor height],
								   (unsigned)MTLTextureUsageShaderRead);
		}
		if (copy == NULL) {
			copy = arcturus_engine_texture_new_levels(_gpu, 2, 70, (unsigned)[descriptor width], (unsigned)[descriptor height], 1,
								(unsigned)MTLTextureUsageShaderRead);
		}
		if (copy == NULL) {
			return hm_refuse_texture([NSString stringWithFormat:@"a %lux%lu RGBA8 copy of a two-plane surface: %s",
							    (unsigned long)[descriptor width], (unsigned long)[descriptor height], arcturus_engine_error()]);
		}
		HM_ONCE("a two-plane YCbCr surface sampled as format %lu is read through an RGBA8 copy converted from it, made again "
			"when the surface changes\n", (unsigned long)[descriptor pixelFormat]);
		t = [[ArcturusTexture alloc] initWithHakiosDevice:self texture:copy descriptor:descriptor usage:MTLTextureUsageShaderRead];
		[t hakiosShadowYCbCr:surface format:[descriptor pixelFormat]];
		return t;
	} else if (hm_skip_import && hm_skip_import_992(IOSurfaceGetBytesPerRow(surface), IOSurfaceGetPlaneCount(surface),
	    plane, [descriptor width], [descriptor height], [descriptor pixelFormat], [descriptor usage])) {
		/* BoardGPU returns info.bytesPerRow unchanged for either kind of
		 * surface. Avoid making a GPU mapping (or a client snapshot) just
		 * to learn that a 992-byte row has a remainder of 32. */
		texture = NULL;
		HM_ONCE("surf-row: skipped 992 import sid=%u shadow required\n", IOSurfaceGetID(surface));
	} else {
		/* A surface is drawn into whatever usage its texture was asked with: CoreAnimation renders a material's
		 * snapshot (the App Library's blurred wallpaper) into a texture it made with ShaderRead alone, and Apple's
		 * driver does not hold it to the usage. A surface's rows are linear, so a render target costs nothing here;
		 * one is added wherever the core takes it for the format, and the usage asked for is the fallback. */
		texture = NULL;
		if ((usage & MTLTextureUsageRenderTarget) == 0) {
			texture = arcturus_engine_texture_new_iosurface(_gpu, IOSurfaceGetID(surface), (unsigned)plane, (unsigned)[descriptor pixelFormat],
								     (unsigned)[descriptor width], (unsigned)[descriptor height],
								     (unsigned)(usage | MTLTextureUsageRenderTarget));
			if (texture != NULL) {
				usage |= MTLTextureUsageRenderTarget;
			}
		}
		if (texture == NULL) {
			texture = arcturus_engine_texture_new_iosurface(_gpu, IOSurfaceGetID(surface), (unsigned)plane, (unsigned)[descriptor pixelFormat],
								     (unsigned)[descriptor width], (unsigned)[descriptor height], (unsigned)usage);
		}
	}
	if (texture == NULL && IOSurfaceGetPlaneCount(surface) <= 1 && IOSurfaceGetBytesPerRow(surface) % 64 != 0 &&
	    ([descriptor usage] == MTLTextureUsageUnknown ||
	     ([descriptor usage] & ~MTLTextureUsagePixelFormatView & ~MTLTextureUsageShaderRead & ~MTLTextureUsageRenderTarget &
	      ~MTLTextureUsageShaderWrite) == 0) &&
	    plane == 0) {
		/* rows the GPU cannot take where they lie: a copy of them (-hakiosShadow:), made again when the surface
		 * changes. Whatever writes the copy -- a kernel, or a pass drawing into it, which backboardd does with the
		 * App Library's snapshot (4512-byte rows) whatever usage it asked for -- goes back into the surface when its
		 * command buffer completes (-hakiosWriteBackShadow); a render target is given wherever the format takes one,
		 * as over an aligned surface above */
		const MTLTextureUsage writes = [descriptor usage] & MTLTextureUsageShaderWrite;
		MTLTextureUsage copyUsage = MTLTextureUsageShaderRead | writes | MTLTextureUsageRenderTarget;
		arcturus_engine_texture *copy = arcturus_engine_texture_new_levels(_gpu, 2, (unsigned)[descriptor pixelFormat], (unsigned)[descriptor width],
									     (unsigned)[descriptor height], 1, (unsigned)copyUsage);

		if (copy == NULL) {
			copyUsage = MTLTextureUsageShaderRead | writes;
			copy = arcturus_engine_texture_new_levels(_gpu, 2, (unsigned)[descriptor pixelFormat], (unsigned)[descriptor width],
							       (unsigned)[descriptor height], 1, (unsigned)copyUsage);
		}
		if (copy != NULL) {
			HM_ONCE("a texture over an IOSurface of rows the GPU cannot take (%zu bytes) is a copy of them, made again when the "
				"surface changes\n", IOSurfaceGetBytesPerRow(surface));
			t = [[ArcturusTexture alloc] initWithHakiosDevice:self texture:copy descriptor:descriptor usage:copyUsage];
			[t hakiosShadow:surface];
			return t;
		}
	}
	if (texture == NULL) {
		/* what the surface is, beside the core's sentence: a format the core does not take is most often a layout of
		 * the surface's (a FourCC and its planes) that it has not been taught, and these are what teach it */
		OSType fourcc = IOSurfaceGetPixelFormat(surface);
		size_t planes = IOSurfaceGetPlaneCount(surface);
		char shape[160];

		snprintf(shape, sizeof(shape), "'%c%c%c%c', %zux%zu, %zu rows of %zu bytes, %zu plane(s)", (char)(fourcc >> 24), (char)(fourcc >> 16),
			 (char)(fourcc >> 8), (char)fourcc, IOSurfaceGetWidth(surface), IOSurfaceGetHeight(surface), IOSurfaceGetHeight(surface),
			 IOSurfaceGetBytesPerRow(surface), planes);
		if (planes > 1) {
			size_t l = strlen(shape);

			snprintf(shape + l, sizeof(shape) - l, "; plane 1 %zux%zu, rows of %zu bytes", IOSurfaceGetWidthOfPlane(surface, 1),
				 IOSurfaceGetHeightOfPlane(surface, 1), IOSurfaceGetBytesPerRowOfPlane(surface, 1));
		}
		/* and the pixel format by Metal's own name for it: the private ones (500 and up) are numbered nowhere public,
		 * and the descriptor's description is the one place the system names them */
		NSString *named = @"";
		for (NSString *line in [[descriptor description] componentsSeparatedByString:@"\n"]) {
			if ([line rangeOfString:@"pixelFormat"].location != NSNotFound) {
				named = [line stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
				break;
			}
		}
		const unsigned long rotation = [descriptor respondsToSelector:sel_getUid("rotation")] ?
						   ((NSUInteger (*)(id, SEL))objc_msgSend)(descriptor, sel_getUid("rotation")) : 0;
		return hm_refuse_texture([NSString stringWithFormat:@"over IOSurface %u (%s), plane %lu, usage %#lx, %@, rotation %lu: %s",
								    IOSurfaceGetID(surface), shape, (unsigned long)plane, (unsigned long)[descriptor usage], named,
								    rotation, arcturus_engine_error()]);
	}
	/*
	 * A ten-bit view (RGB10A2Unorm, BGR10A2Unorm) of a surface asked for as 'w30r', which the kernel made BGRA and marked
	 * (MiniIOSurface.cpp, HakiosAskedPixelFormat): the pixels are what the surface's maker wrote, ten bits a colour and
	 * two bits of padding, and VideoToolbox reads them so -- the padding as alpha, zero, and its pictures came out
	 * transparent. On Apple's GPU the surface keeps its FourCC and its driver reads no alpha in it; here the view reads
	 * alpha as one (a swizzle, which reads alone see: what is drawn into the surface is drawn as it is).
	 */
	if (([descriptor pixelFormat] == MTLPixelFormatRGB10A2Unorm || [descriptor pixelFormat] == MTLPixelFormatBGR10A2Unorm) && plane == 0) {
		CFTypeRef asked = IOSurfaceCopyValue(surface, CFSTR("HakiosAskedPixelFormat"));
		uint32_t four = 0;

		if (asked != NULL && CFGetTypeID(asked) == CFNumberGetTypeID()) {
			CFNumberGetValue((CFNumberRef)asked, kCFNumberSInt32Type, &four);
		}
		if (asked != NULL) {
			CFRelease(asked);
		}
		if (four == 'w30r' || four == 'w30R') {
			arcturus_engine_texture *opaque = arcturus_engine_texture_new_swizzled(texture, MTLTextureSwizzleRed, MTLTextureSwizzleGreen,
											  MTLTextureSwizzleBlue, MTLTextureSwizzleOne);

			if (opaque != NULL) {
				HM_ONCE("a ten-bit view of a surface asked for as '%c%c%c%c' reads alpha as one: its two top bits are padding\n",
					(char)(four >> 24), (char)(four >> 16), (char)(four >> 8), (char)four);
				arcturus_engine_texture_free(texture);
				texture = opaque;
			}
		}
	}
	/* Read only whitelisted strings, never dump arbitrary attachment data. */
	static BOOL colourImport;
	static dispatch_once_t colourOnce;
	dispatch_once(&colourOnce, ^{
		char list[256];
		colourImport = getprogname() && hm_boot_arg_value("metal_passlog=", list, sizeof(list)) &&
		    strlen(list) < sizeof(list) - 1 && hm_listed(list, getprogname()) &&
		    hm_passlog_number("metal_passlog_colour=", 0, 1) == 1;
	});
	if (colourImport && surface && texture) {
		CFTypeRef v = IOSurfaceCopyValue(surface, CFSTR("IOSurfaceColorSpace"));
		unsigned tag = 1;  /* queried, no value */
		if (v) {
			tag = 2;  /* unknown or not a string */
			if (CFGetTypeID(v) == CFStringGetTypeID()) {
				if (CFEqual(v, CFSTR("kCGColorSpaceSRGB"))) tag = 3;
				else if (CFEqual(v, CFSTR("kCGColorSpaceDisplayP3"))) tag = 4;
				else if (CFEqual(v, CFSTR("kCGColorSpaceExtendedLinearSRGB"))) tag = 5;
				else if (CFEqual(v, CFSTR("kCGColorSpaceExtendedLinearDisplayP3"))) tag = 6;
			}
			CFRelease(v);
		}
		arcturus_engine_texture_colour_tag(texture, tag);
	}
	if (arcturus_engine_texture_scanout_ubwc(texture)) {
		HM_ONCE("fb-ubwc: engine imported v1 BGRA8 1080x2400 pitch=4352 flags=77824 gpu-only\n");
	}
	t = [[ArcturusTexture alloc] initWithHakiosDevice:self texture:texture descriptor:descriptor usage:usage];
	[t hakiosSetIOSurface:surface plane:plane];
	return t;
}

/* The other resource kinds, each refused by name: the base class answers these with nil-stubs that say nothing. */

/* --- samplers --- */

static id
hm_refuse_sampler(NSString *why)
{
	hm_print("refused: a sampler state: %s\n", [why UTF8String]);
	return nil;
}

/*
 * The descriptor's fields, checked against the ranges -[_MTLSamplerState initWithDevice:samplerDescriptor:] asserts on
 * (see its declaration above), BEFORE the sampler is made and before super is called: an invalid value handed to super
 * kills the process, and this method is the only gate in front of it (_MTLDevice has no -newSamplerStateWithDescriptor:
 * of its own). Then the fields go to arcturus_engine_sampler_new in Metal's own numbering (MTLSampler.h, MTLDepthStencil.h),
 * and what the core does not serve -- a value outside Metal's enums, or ClampToZero beside a coloured border on one
 * sampler (its one BCOLOR) -- comes back as NULL with the core's sentence, which is printed and turned into nil. Only a
 * descriptor that passed both is given to super.
 */
- (id)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)descriptor
{
	struct arcturus_engine_sampler_desc desc;
	arcturus_engine_sampler *sampler;

	if (descriptor == nil || ![descriptor isKindOfClass:[MTLSamplerDescriptor class]]) {
		return hm_refuse_sampler([NSString stringWithFormat:@"the descriptor is %s, not an MTLSamplerDescriptor (Metal's own init would abort on it)",
							    descriptor != nil ? class_getName(object_getClass(descriptor)) : "nil"]);
	}
	memset(&desc, 0, sizeof(desc));
	desc.min_filter = (unsigned)[descriptor minFilter];
	desc.mag_filter = (unsigned)[descriptor magFilter];
	desc.mip_filter = (unsigned)[descriptor mipFilter];
	desc.s_address = (unsigned)[descriptor sAddressMode];
	desc.t_address = (unsigned)[descriptor tAddressMode];
	desc.r_address = (unsigned)[descriptor rAddressMode];
	desc.normalized_coordinates = [descriptor normalizedCoordinates] ? 1 : 0;
	desc.lod_min_clamp = [descriptor lodMinClamp];
	desc.lod_max_clamp = [descriptor lodMaxClamp];
	desc.max_anisotropy = (unsigned)[descriptor maxAnisotropy];
	desc.compare_function = (unsigned)[descriptor compareFunction];
	desc.border_color = (unsigned)[descriptor borderColor];
	if (hm_fp32_probe) {
		static unsigned seen;
		unsigned index = __atomic_fetch_add(&seen, 1, __ATOMIC_RELAXED);
		if (index < 24) hm_print("fp32-probe: sampler %u min=%u mag=%u mip=%u normalised=%u address=%u,%u\n",
		    index, desc.min_filter, desc.mag_filter, desc.mip_filter, desc.normalized_coordinates, desc.s_address, desc.t_address);
	}
	if (desc.min_filter >= 3 || desc.mag_filter >= 3) {
		return hm_refuse_sampler([NSString stringWithFormat:@"min filter %u, mag filter %u: MTLSamplerMinMagFilter is Nearest 0 or "
							    "Linear 1 (invalid from 3 up)", desc.min_filter, desc.mag_filter]);
	}
	if (desc.mip_filter >= 3) {
		return hm_refuse_sampler([NSString stringWithFormat:@"mip filter %u: MTLSamplerMipFilter is 0, 1 or 2", desc.mip_filter]);
	}
	if (desc.s_address >= 7 || desc.t_address >= 7 || desc.r_address >= 7) {
		return hm_refuse_sampler([NSString stringWithFormat:@"address modes %u %u %u: MTLSamplerAddressMode is 0 to 5 (invalid "
							    "asserts from 7 up)", desc.s_address, desc.t_address, desc.r_address]);
	}
	if (desc.border_color >= 4) {
		return hm_refuse_sampler([NSString stringWithFormat:@"border colour %u: MTLSamplerBorderColor is 0, 1 or 2", desc.border_color]);
	}
	if (desc.compare_function > 7) {
		return hm_refuse_sampler([NSString stringWithFormat:@"compare function %u: MTLCompareFunction is Never 0 to Always 7", desc.compare_function]);
	}
	if ([descriptor supportArgumentBuffers]) {
		HM_ONCE("a sampler was asked for with supportArgumentBuffers; this plug-in has no argument buffers, and the sampler is "
			"made for the encoder's -setSamplerState: alone\n");
	}
	sampler = arcturus_engine_sampler_new(_gpu, &desc);
	if (sampler == NULL) {
		/* the core's sentence names the mode it does not serve */
		return hm_refuse_sampler([NSString stringWithFormat:@"filters %u/%u/%u, address modes %u/%u/%u, border %u, compare %u, "
							    "anisotropy %u: %s", desc.min_filter, desc.mag_filter, desc.mip_filter, desc.s_address,
							    desc.t_address, desc.r_address, desc.border_color, desc.compare_function,
							    desc.max_anisotropy, arcturus_engine_error()]);
	}
	return [[ArcturusSamplerState alloc] initWithHakiosDevice:self sampler:sampler descriptor:descriptor];
}

/* Both halves of a depth/stencil state are served (arcturus-engine's DepthState and StencilState): the faces are read into
 * the state once and each draw that binds it carries them. */
- (id)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)descriptor
{
	if (descriptor == nil || ![descriptor isKindOfClass:[MTLDepthStencilDescriptor class]]) {
		hm_refusal(self, _cmd, "was given no MTLDepthStencilDescriptor; it returns nil");
		return nil;
	}
	return [[ArcturusDepthStencilState alloc] initWithDevice:(id<MTLDevice>)self descriptor:descriptor];
}

/* The whole of -supportsTextureSampleCount: as well: _MTLDevice's is one instruction that tail-calls this selector
 * (iOS 27.2's Metal, 0x1a5b45acc -> 0x1a8088c20), so this must not ask that one back -- it would be the other half of
 * an endless loop. The wallpaper needs two. Advertise four only when the texture and the pipeline really use four. */
- (BOOL)supportsSampleCount:(NSUInteger)count
{
	const BOOL supported = hm_supports_samples(_hmMaxSamples, count);
	if (count == 4 && _hmMaxSamples && hm_fps_on()) {
		static dispatch_once_t firstQuery;
		dispatch_once(&firstQuery, ^{
			hm_print("msaa: supports 4 samples per pixel: %s\n", supported ? "YES" : "NO");
		});
	}
	return supported;
}

/* MTLArgumentDescriptor members, in the layout the front end reads back (ArcturusArgumentEncoder) */
- (id)newArgumentEncoderWithArguments:(NSArray *)arguments
{
	return [[ArcturusArgumentEncoder alloc] initWithDevice:self arguments:arguments];
}

/* a set as a pipeline's reflection lays it out (hm_refl_bindings): VFX encodes its materials' sets so */
- (id)newArgumentEncoderWithBufferBinding:(id)binding
{
	if (![binding isKindOfClass:[HakiosReflBufferBinding class]] || !((HakiosReflBufferBinding *)binding)->_isSet) {
		hm_print("refused: -newArgumentEncoderWithBufferBinding: %s, which is not an argument buffer of this device's reflection; "
			 "it returns nil\n", [[binding description] UTF8String]);
		return nil;
	}
	return [(HakiosReflBufferBinding *)binding hakiosEncoderWithDevice:self];
}

/* What a heap has to hold a texture or a buffer made from it: the core's plan of the texture, the same one creation
 * allocates by, so a heap sized from these (MPS sizes its temporary-texture heaps so) has room for what it is then asked
 * to make; ArcturusHeap counts each resource's allocatedSize, which is the same number. 4 KiB alignment: every
 * layout here starts on a page. */
- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:(MTLTextureDescriptor *)descriptor
{
	if (descriptor != nil && [descriptor pixelFormat] == MTLPixelFormatDepth16Unorm) {
		MTLTextureDescriptor *wide = [[descriptor copy] autorelease];   /* (made as Depth32Float, hm_depth16) */

		[wide setPixelFormat:MTLPixelFormatDepth32Float];
		return [self heapTextureSizeAndAlignWithDescriptor:wide];
	}
	MTLTextureUsage usage = [descriptor usage] & ~(MTLTextureUsage)MTLTextureUsagePixelFormatView;
	const MTLTextureType type = [descriptor textureType];
	const BOOL depth = [descriptor pixelFormat] == MTLPixelFormatDepth32Float || [descriptor pixelFormat] == MTLPixelFormatDepth32Float_Stencil8 ||
			   [descriptor pixelFormat] == MTLPixelFormatStencil8;
	const unsigned layers = type == MTLTextureType2DArray || type == MTLTextureType1DArray ? (unsigned)[descriptor arrayLength] :
				type == MTLTextureTypeCubeArray || type == MTLTextureTypeCube ? hm_cube_faces(descriptor) :
				type == MTLTextureType3D ? (unsigned)[descriptor depth] : 1;
	uint64_t bytes = 0;

	/* (the usage only decides what the plan accepts, not its bytes: Unknown is resolved as creation resolves it) */
	if (usage == MTLTextureUsageUnknown) {
		usage = depth || type == MTLTextureType2DMultisample ? MTLTextureUsageRenderTarget : MTLTextureUsageShaderRead;
	}
	if (type == MTLTextureType2DMultisample && [descriptor pixelFormat] != MTLPixelFormatStencil8) {
		usage &= ~(MTLTextureUsage)MTLTextureUsageShaderWrite;
	}
	if (type == MTLTextureType3D && ([descriptor depth] > UINT32_MAX || [descriptor width] > UINT32_MAX ||
	    [descriptor height] > UINT32_MAX || [descriptor mipmapLevelCount] > UINT32_MAX)) return (MTLSizeAndAlign){ 0, 4096 };
	if (arcturus_engine_device_texture_plan_bytes(_gpu, (unsigned)type, (unsigned)[descriptor pixelFormat], (unsigned)[descriptor width],
					    (unsigned)[descriptor height], layers, (unsigned)[descriptor mipmapLevelCount],
					    hm_target_samples(_hmMaxSamples, [descriptor sampleCount]), (unsigned)usage, &bytes) != 0) {
		hm_print("refused: -heapTextureSizeAndAlignWithDescriptor: of %lux%lu, pixel format %lu, type %lu: %s; it answers 0 bytes\n",
			 (unsigned long)[descriptor width], (unsigned long)[descriptor height], (unsigned long)[descriptor pixelFormat],
			 (unsigned long)type, arcturus_engine_error());
		return (MTLSizeAndAlign){ 0, 4096 };
	}
	return (MTLSizeAndAlign){ (NSUInteger)bytes, 4096 };
}

- (MTLSizeAndAlign)heapBufferSizeAndAlignWithLength:(NSUInteger)length options:(MTLResourceOptions)options
{
	(void)options;
	return (MTLSizeAndAlign){ length, 256 };   /* a buffer's allocatedSize is its length */
}

- (id)newHeapWithDescriptor:(MTLHeapDescriptor *)descriptor
{
	if (descriptor == nil) {
		hm_print("refused: a heap without a descriptor; it returns nil\n");
		return nil;
	}
	return [[ArcturusHeap alloc] initWithDevice:self descriptor:descriptor];      /* (placement too: see ArcturusHeap) */
}

/* A resource group is a residency set of Apple's GPU drivers: what it names is made resident together through the
 * command buffer that is handed it. Every allocation here is resident for as long as it exists, so a group would say
 * nothing; and its protocol (MTLResourceGroupSPI) is the GPU bundle's, not in this process. nil is the answer callers
 * already take as "no group": AppleCVAPhoto in mediaserverd tests it before each use and skips the call. */
- (id)newResourceGroupFromResources:(const id *)resources count:(NSUInteger)count
{
	(void)resources; (void)count;
	return nil;
}

- (id)newFence
{
	return [[ArcturusFence alloc] initWithDevice:(id<MTLDevice>)self];
}

- (id)newEvent
{
	return [[ArcturusEvent alloc] initWithDevice:(id<MTLDevice>)self];
}

- (id)newSharedEvent
{
	return [[ArcturusEvent alloc] initWithDevice:(id<MTLDevice>)self];
}

@end

@implementation ArcturusBinaryArchive

@synthesize label = _label;

- (id<MTLDevice>)device { return (id<MTLDevice>)_device; }

- (void)dealloc
{
	arcturus_engine_archive_free(_records);
	[_device release];
	[_label release];
	[super dealloc];
}

- (BOOL)serializeToURL:(NSURL *)url error:(NSError **)error
{
	const char *path = hm_archive_path(url);
	if (!path || !arcturus_engine_archive_save(_records, path))
		return hm_archive_error(error, MTLBinaryArchiveErrorInvalidFile, @"Could not write Arcturus binary archive");
	return YES;
}

- (BOOL)addRenderPipelineFunctionsWithDescriptor:(MTLRenderPipelineDescriptor *)d error:(NSError **)error
{
	NSError *reason = nil;
	id state = [_device hakiosRenderPipeline:d options:0 record:self error:&reason];
	if (!state) return hm_archive_error(error, MTLBinaryArchiveErrorCompilationFailure,
	    [reason localizedDescription] ?: @"Could not archive render functions");
	[state release];
	return YES;
}

- (BOOL)addComputePipelineFunctionsWithDescriptor:(MTLComputePipelineDescriptor *)d error:(NSError **)error
{
	NSError *reason = nil;
	id state = [_device hakiosPipelineForFunction:[d computeFunction] descriptor:d options:0 record:self error:&reason];
	if (!state) return hm_archive_error(error, MTLBinaryArchiveErrorCompilationFailure,
	    [reason localizedDescription] ?: @"Could not archive compute function");
	[state release];
	return YES;
}

- (BOOL)addTileRenderPipelineFunctionsWithDescriptor:(MTLTileRenderPipelineDescriptor *)d error:(NSError **)error
{
	(void)d;
	return hm_archive_error(error, MTLBinaryArchiveErrorUnexpectedElement, @"Tile pipelines are not served");
}

- (BOOL)addFunctionWithDescriptor:(MTLFunctionDescriptor *)d library:(id<MTLLibrary>)library error:(NSError **)error
{
	(void)d; (void)library;
	return hm_archive_error(error, MTLBinaryArchiveErrorUnexpectedElement, @"Archive a complete compute or render pipeline");
}
@end

/* ============================================================================================================
 * The buffer: arcturus-engine's GPU memory with its CPU mapping
 * ============================================================================================================ */

@implementation ArcturusBuffer

/* Conformance is a static property of the class and callers test it (MPS tests the command buffer's before anything
 * else); it is declared for the one protocol this class does answer. */
+ (void)load
{
	hm_adopt(self, @protocol(MTLBuffer), "MTLBuffer");
}

HM_REFUSES_OUT_LOUD

- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device length:(NSUInteger)length
{
	return [self initWithHakiosDevice:device length:length zero:YES];
}

- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device length:(NSUInteger)length zero:(BOOL)zero
{
	self = [super init];
	if (self == nil) {
		return nil;
	}
	_buffer = zero ? arcturus_engine_buffer_new([device hakiosDevice], length) : arcturus_engine_buffer_new_unzeroed([device hakiosDevice], length);
	if (_buffer == NULL) {
		hm_print("refused: a buffer of %lu bytes: %s\n", (unsigned long)length, arcturus_engine_error());
		[self release];
		return nil;
	}
	_device = [device retain];
	return self;
}

- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device indices:(arcturus_engine_buffer *)indices
{
	self = [super init];
	if (self == nil) {
		arcturus_engine_buffer_free(indices);
		return nil;
	}
	_buffer = indices;
	_device = [device retain];
	return self;
}

- (void)dealloc
{
	if (_writable) arcturus_engine_buffer_free(_writable);
	if (_buffer != NULL) {
		arcturus_engine_buffer_free(_buffer);   /* a command buffer still using it keeps its own reference */
	}
	if (_deallocator != nil) {
		_deallocator(_callerBytes, _callerLength);
		[_deallocator release];
	}
	[_device release];
	[super dealloc];
}

- (void)hakiosSetDeallocator:(void (^)(void *, NSUInteger))deallocator bytes:(void *)bytes length:(NSUInteger)length
{
	_deallocator = [deallocator copy];
	_callerBytes = bytes;
	_callerLength = length;
}

/* nil when the kernel does not take the pages (not the start of a page, not wirable): the caller copies then */
- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device host:(void *)bytes length:(NSUInteger)length
			 deallocator:(void (^)(void *, NSUInteger))deallocator
{
	struct hm_host_caller *c = NULL;

	self = [super init];
	if (self == nil) {
		return nil;
	}
	if (deallocator != nil) {
		if ((c = malloc(sizeof(*c))) == NULL) {
			[self release];
			return nil;
		}
		*c = (struct hm_host_caller){ [deallocator copy], bytes, length };
	}
	int ro = 0;
	_buffer = arcturus_engine_buffer_new_upload([device hakiosDevice], bytes, length,
						   c != NULL ? hm_host_released : NULL, c, hm_upload_ro ? &ro : NULL);
	_uploadOnly = ro != 0;
	if (ro) {
		if (((uintptr_t)bytes & 16383) || (length & 4095)) {
			HM_ONCE("metal-upload: subpage read only, %lu bytes\n", (unsigned long)length);
		} else {
			HM_ONCE("metal-upload: protection retry read only, %lu bytes\n", (unsigned long)length);
		}
	}
	if (_buffer == NULL) {
		if (hm_copy_log) {
			const char *error = arcturus_engine_error();
			const char *kind = !error ? "unknown" : strstr(error, "Input/output error") ? "io" :
			    strstr(error, "Invalid argument") ? "layout" : strstr(error, "Cannot allocate memory") ? "memory" : "other";
			hm_print("metal-copy: import-refused=%s bytes=%lu\n", kind, (unsigned long)length);
		}
		HM_ONCE("a no-copy buffer of %lu bytes: %s; copied instead\n", (unsigned long)length, arcturus_engine_error());
		if (c != NULL) {
			[c->deallocator release];
			free(c);
		}
		[self release];
		return nil;
	}
	_host = YES;
	_device = [device retain];
	return self;
}

/* A buffer can also be promoted by accesses outside a texture view.
 * Keep both handles valid for readers that already recorded a command. */
- (BOOL)hakiosUploadPromoted
{
	@synchronized (self) { return _writable != NULL; }
}

- (arcturus_engine_buffer *)hakiosUploadSource
{
	if (!_uploadOnly) return _buffer;
	@synchronized (self) {
		if (_writable) return _writable;
		HM_ONCE("metal-upload: source used without copy, %lu bytes\n", (unsigned long)arcturus_engine_buffer_length(_buffer));
		return _buffer;
	}
}

- (arcturus_engine_buffer *)hakiosBuffer { return [self hakiosBufferFor:"binding"]; }

- (arcturus_engine_buffer *)hakiosBufferFor:(const char *)reason
{
	if (!_uploadOnly) return _buffer;
	@synchronized (self) {
		if (!_writable) {
			_writable = arcturus_engine_buffer_upload_copy([_device hakiosDevice], _buffer);
			if (!_writable) {
				hm_print("metal-upload: writable allocation failed, no write submitted\n");
				return NULL;
			}
			if (hm_copy_log) {
				unsigned seq = hm_copy_event("upload-writable", arcturus_engine_buffer_length(_buffer));
				hm_print("metal-copy: via=%u first=%s\n", seq, reason);
			}
			HM_ONCE("metal-upload: writable fallback, %lu bytes\n", (unsigned long)arcturus_engine_buffer_length(_buffer));
		}
		return _writable;
	}
}

- (void *)contents
{
	arcturus_engine_buffer *b = [self hakiosBufferFor:"contents"];
	return b ? arcturus_engine_buffer_contents(b) : NULL;
}
- (NSUInteger)length        { return (NSUInteger)arcturus_engine_buffer_length(_buffer); }
- (uint64_t)gpuAddress
{
	arcturus_engine_buffer *b = [self hakiosBufferFor:"gpu-address"];
	return b ? arcturus_engine_buffer_gpu_address(b) : 0;
}
- (NSUInteger)allocatedSize { return [self length]; }
- (id)device                { return _device; }

/* The memory is write-combined and the GPU reads it through no cache of the processor's, so there is nothing to push
 * out: a no-op that is the truth about this memory, not an omission (and the method is macOS-only in any case). */
- (void)didModifyRange:(NSRange)range { (void)range; }

/* what was asked for does not change what was given: one kind of memory, described as what it is */
- (MTLStorageMode)storageMode               { return MTLStorageModeShared; }
- (MTLCPUCacheMode)cpuCacheMode             { return _host && !_uploadOnly ? MTLCPUCacheModeDefaultCache : MTLCPUCacheModeWriteCombined; }
- (MTLResourceOptions)resourceOptions       { return MTLResourceStorageModeShared | (_host && !_uploadOnly ? MTLResourceCPUCacheModeDefaultCache : MTLResourceCPUCacheModeWriteCombined); }
- (MTLHazardTrackingMode)hazardTrackingMode { return MTLHazardTrackingModeDefault; }
- (id)heap                                  { return nil; }   /* every buffer is its own allocation; nil is Metal's answer for that */
- (NSUInteger)heapOffset                    { return 0; }
- (BOOL)isAliasable                         { return NO; }
/* a buffer is its own kernel allocation, as a texture is: there is nothing to alias within (a placement heap's included) */
- (void)makeAliasable
{
	HM_ONCE("a buffer was asked to become aliasable; every buffer here is its own allocation and none aliases another\n");
}

/* the kernel holds the pages from allocation to release, so a buffer here is never volatile, whatever was asked */
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state
{
	if (state == MTLPurgeableStateVolatile || state == MTLPurgeableStateEmpty) {
		HM_ONCE("a buffer was asked to become purgeable; the kernel does not purge GPU memory here, so it stays non-volatile\n");
	}
	return MTLPurgeableStateNonVolatile;
}

/* A texture over the buffer's own bytes (arcturus-engine: Texture::overBuffer), when the rows are ones the TP takes from
 * memory as they lie: a pitch and a start that are multiples of 64 bytes. Rows that are not -- QuartzCore's
 * copy_image_to_texture hands an image's own row bytes, whatever its width made them -- are copied into a texture of
 * the GPU's layout instead, as the texture is made: a copy then, not a view, so a later write to the buffer is not seen
 * through it. Its one caller writes the buffer before and never after. */
- (id)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor offset:(NSUInteger)offset bytesPerRow:(NSUInteger)bytesPerRow
{
	MTLTextureUsage usage;
	arcturus_engine_texture *texture;

	if (descriptor == nil || ![descriptor isKindOfClass:[MTLTextureDescriptor class]]) {
		hm_refusal(self, _cmd, "was given no MTLTextureDescriptor; it returns nil");
		return nil;
	}
	usage = [descriptor usage] == MTLTextureUsageUnknown ? (MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget)
							      : [descriptor usage];
	usage &= MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget;
	/* A buffer view used only as the source of a 2D blit can keep
	 * the original read-only mapping. Never hand that descriptor to
	 * a shader, render pass, destination or CPU store. */
	if (hm_upload_view && _uploadOnly && [descriptor textureType] == MTLTextureType2D &&
	    [descriptor arrayLength] == 1 && [descriptor sampleCount] == 1 && [descriptor mipmapLevelCount] == 1 &&
	    [descriptor width] <= UINT32_MAX && [descriptor height] <= UINT32_MAX &&
	    [descriptor pixelFormat] <= UINT32_MAX && [descriptor usage] <= UINT32_MAX &&
	    [descriptor storageMode] != MTLStorageModeMemoryless) {
		texture = arcturus_engine_texture_new_upload_view(_buffer, (unsigned)[descriptor pixelFormat],
		    (unsigned)[descriptor width], (unsigned)[descriptor height], (unsigned)[descriptor usage], offset, bytesPerRow);
		if (texture) {
			ArcturusTexture *view = [[ArcturusTexture alloc] initWithHakiosDevice:_device texture:texture descriptor:descriptor usage:usage];
			[view hakiosDeferUpload:self offset:offset];
			if (view && hm_copy_log) hm_print("metal-copy: view=deferred bytes=%lu row=%lu\n",
			    (unsigned long)[self length], (unsigned long)bytesPerRow);
			return view;
		}
	}
	arcturus_engine_buffer *backing = [self hakiosBufferFor:(bytesPerRow % 64 || offset % 64) ? "view-pitch" : "view"];
	if (!backing) return nil;
	texture = arcturus_engine_texture_new_buffer(backing, (unsigned)[descriptor textureType], (unsigned)[descriptor pixelFormat],
						  (unsigned)[descriptor width], (unsigned)[descriptor height], (unsigned)usage, (uint64_t)offset,
						  (uint64_t)bytesPerRow);
	if (texture == NULL && (bytesPerRow % 64 != 0 || offset % 64 != 0)) {
		const uint8_t *base = arcturus_engine_buffer_contents(backing);

		HM_ONCE("a texture over a buffer's rows of %lu bytes from %lu, which the GPU cannot take as they lie, is a copy of them, "
			"made now\n", (unsigned long)bytesPerRow, (unsigned long)offset);
		texture = arcturus_engine_texture_new_levels([_device hakiosDevice], (unsigned)[descriptor textureType], (unsigned)[descriptor pixelFormat],
							  (unsigned)[descriptor width], (unsigned)[descriptor height], 1, (unsigned)usage);
		/* (the rows the copy reads, from the caller's offset at the caller's stride, inside the buffer first) */
		if (texture != NULL && (arcturus_engine_buffer_holds_region(backing, (uint64_t)offset, texture, (unsigned)[descriptor width],
									 (unsigned)[descriptor height], 0, (uint64_t)bytesPerRow, 0) != 0 ||
					arcturus_engine_texture_replace(texture, 0, 0, (unsigned)[descriptor width], (unsigned)[descriptor height], base + offset,
								     (uint64_t)bytesPerRow) != 0)) {
			arcturus_engine_texture_free(texture);
			texture = NULL;
		}
		if (texture && hm_copy_log) hm_copy_event("view-pitch", (uint64_t)[descriptor width] *
		    [descriptor height] * arcturus_engine_texture_bytes_per_pixel(texture));
	}
	if (texture == NULL) {
		hm_print("refused: a texture over a buffer (%lux%lu, pixel format %lu, rows of %lu bytes from %lu): %s; nil\n",
			 (unsigned long)[descriptor width], (unsigned long)[descriptor height], (unsigned long)[descriptor pixelFormat],
			 (unsigned long)bytesPerRow, (unsigned long)offset, arcturus_engine_error());
		return nil;
	}
	return [[ArcturusTexture alloc] initWithHakiosDevice:_device texture:texture descriptor:descriptor usage:usage];
}

/* the SPI form QuartzCore sends: the image size beside the rows, which a single 2D level does not need */
- (id)newLinearTextureWithDescriptor:(MTLTextureDescriptor *)descriptor offset:(NSUInteger)offset bytesPerRow:(NSUInteger)bytesPerRow
			bytesPerImage:(NSUInteger)bytesPerImage
{
	(void)bytesPerImage;
	return [self newTextureWithDescriptor:descriptor offset:offset bytesPerRow:bytesPerRow];
}

/* debug markers name ranges for a GPU debugger; there is none here, and keeping nothing loses nothing */
- (void)addDebugMarker:(NSString *)marker range:(NSRange)range { (void)marker; (void)range; }
- (void)removeAllDebugMarkers { }
- (void)setResponsibleProcess:(int)pid { (void)pid; }
- (void)setResponsibleTaskIDs:(const unsigned int *)ids count:(NSUInteger)count { (void)ids; (void)count; }

@end

/* ============================================================================================================
 * The texture: arcturus-engine's GPU memory in the GPU's own layout, with Metal's vocabulary for a texture over it
 * ============================================================================================================ */

@implementation ArcturusTexture

- (void)hakiosPrepareMask
{
	_unmappedMask = arcturus_engine_texture_prepare_rename(_texture);
}
- (BOOL)hakiosMemoryless { return _memoryless; }

- (void)hakiosKeepMemoryAs:(const unsigned *)shape
{
	_poolable = YES;
	memcpy(_shape, shape, sizeof(_shape));
}

- (unsigned)hakiosStorageKind
{
	return _iosurface != NULL ? 0 : 1 + (unsigned)((_askedOptions >> MTLResourceStorageModeShift) & 0xf);
}

/* The four protocols a texture answers, declared at runtime because no base class brings them: the public <MTLTexture>
 * (compiled into this image by the @protocol() reference) and three of Metal.framework's own, which are in every process
 * that loaded Metal. Where Metal tests a texture's conformance at all it tests MTLTextureImplementation, not MTLTexture
 * (-[MTLRenderPassColorAttachmentDescriptorInternal setTexture:], a render path); the compute path tests nothing. */
+ (void)load
{
	hm_adopt(self, @protocol(MTLTexture), "MTLTexture");
	hm_adopt(self, objc_getProtocol("MTLTextureSPI"), "MTLTextureSPI");
	hm_adopt(self, objc_getProtocol("MTLTextureImplementation"), "MTLTextureImplementation");
	hm_adopt(self, objc_getProtocol("MTLResourceSPI"), "MTLResourceSPI");
}

HM_REFUSES_OUT_LOUD

- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device texture:(arcturus_engine_texture *)texture
			  descriptor:(MTLTextureDescriptor *)descriptor usage:(MTLTextureUsage)usage
{
	/* -[_MTLObjectWithLabel init] is the designated initialiser of a resource: _MTLResource adds no ivars and no
	 * initialiser of its own, and Apple's own texture chain ends in the same init */
	self = [super init];
	if (self == nil) {
		arcturus_engine_texture_free(texture);
		return nil;
	}
	_device = [device retain];
	_texture = texture;
	_usage = usage;
	_askedOptions = [descriptor resourceOptions];
	_memoryless = [descriptor storageMode] == MTLStorageModeMemoryless;
	_allowGPUOptimizedContents = [descriptor allowGPUOptimizedContents];
	_uniqueIdentifier = hm_next_resource_id();
	return self;
}

- (void)dealloc
{
	/* A deferred recorder can still retain the engine descriptor after
	 * its Metal owner ends. Expire it before any return to the pool. */
	if (hm_same_skip && _texture && !_parent) arcturus_engine_texture_same_exclude(_texture);
	if (_texture != NULL && _parent == nil && _poolable && _iosurface == NULL) {
		hm_memoryless_give(_device->_trim, _texture, _shape[0], _shape[1], _shape[2], _shape[3], _shape[4], _usage);
	} else if (_texture != NULL && (_parent == nil || _ownsView)) {
		arcturus_engine_texture_free(_texture);   /* a command buffer still using it keeps its memory */
	}
	if (_iosurface != NULL) {
		CFRelease(_iosurface);
	}
	free(_shadowBase);
	if (_uploadWritable) arcturus_engine_texture_free(_uploadWritable);
	[_uploadOwner release];
	if (_turnedSurface != NULL) {
		arcturus_engine_texture_free(_turnedSurface);
	}
	[_parent release];
	if (_deallocator != nil) {
		_deallocator(_deallocBytes, _deallocLength);
		Block_release(_deallocator);
	}
	[_device release];
	[super dealloc];
}

- (void)hakiosDeferUpload:(ArcturusBuffer *)owner offset:(NSUInteger)offset
{
	_uploadOwner = [owner retain];
	_uploadOffset = offset;
}

/* Keep both descriptors alive. A prior blit may already reference the
 * original. CommandBuffer::resolveUploads redirects that packet on submit
 * if this view or another user of the buffer has since needed a write. */
- (arcturus_engine_texture *)hakiosBlitSource
{
	if (!_uploadOwner) return _texture;
	if ([_uploadOwner hakiosUploadPromoted]) return [self hakiosTexture];
	@synchronized (self) {
		if (_uploadWritable) return _uploadWritable;
		if (hm_copy_log) hm_print("metal-copy: view=source bytes=%lu\n", (unsigned long)[_uploadOwner length]);
		return _texture;
	}
}

- (BOOL)arcturusSplitCompressed
{
	return (hm_split_probe || hm_same_arc) && _texture && arcturus_engine_texture_origin(_texture) == 3;
}
- (arcturus_engine_texture *)hakiosTexture
{
	if (!_uploadOwner) return _texture;
	@synchronized (self) {
		if (!_uploadWritable) {
			arcturus_engine_buffer *copy = [_uploadOwner hakiosBufferFor:"view-access"];
			if (!copy) return NULL;
			_uploadWritable = arcturus_engine_texture_new_buffer(copy, MTLTextureType2D,
			    (unsigned)[self pixelFormat], (unsigned)[self width], (unsigned)[self height], (unsigned)_usage,
			    _uploadOffset, arcturus_engine_texture_bytes_per_row(_texture));
			if (!_uploadWritable) hm_print("metal-copy: refused writable view, source remains read only\n");
		}
		return _uploadWritable;
	}
}

- (void)hakiosSetDeallocator:(void (^)(void *, NSUInteger))deallocator bytes:(void *)bytes length:(NSUInteger)length
{
	_deallocator = Block_copy(deallocator);
	_deallocBytes = bytes;
	_deallocLength = length;
}

/* --- <MTLResource>: one kind of memory, described as what it is (the buffer says the same) --- */

- (id)device                                { return _device; }
- (MTLStorageMode)storageMode               { return _unmappedMask ? MTLStorageModePrivate : MTLStorageModeShared; }
- (MTLCPUCacheMode)cpuCacheMode             { return !_uploadOwner && arcturus_engine_texture_is_host(_texture) ? MTLCPUCacheModeDefaultCache : MTLCPUCacheModeWriteCombined; }
- (MTLResourceOptions)resourceOptions       { return (_unmappedMask ? MTLResourceStorageModePrivate : MTLResourceStorageModeShared) | ((MTLResourceOptions)[self cpuCacheMode] << MTLResourceCPUCacheModeShift); }
- (MTLHazardTrackingMode)hazardTrackingMode { return MTLHazardTrackingModeDefault; }
- (id)heap                                  { return nil; }
- (NSUInteger)heapOffset                    { return 0; }
- (BOOL)isAliasable                         { return NO; }

/* the layout's own bytes, every level and slice of it (the core's plan, which -heapTextureSizeAndAlignWithDescriptor:
 * answers with too, so that a heap counts a texture as it sized it); a view's are its parent's memory */
- (NSUInteger)allocatedSize
{
	return (NSUInteger)arcturus_engine_texture_allocated_bytes(_texture);
}

/* a texture is its own kernel allocation, as a buffer is; there is no heap to alias within */
- (void)makeAliasable
{
	if (hm_same_tracking() && _texture) arcturus_engine_texture_same_exclude(_texture);
	HM_ONCE("a texture was asked to become aliasable; every texture here is its own allocation and none aliases another\n");
}

- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state
{
	if (state == MTLPurgeableStateVolatile || state == MTLPurgeableStateEmpty) {
		if (hm_same_tracking() && _texture) arcturus_engine_texture_same_exclude(_texture);
		HM_ONCE("a texture was asked to become purgeable; the kernel does not purge GPU memory here, so it stays non-volatile\n");
	}
	return MTLPurgeableStateNonVolatile;
}

/* --- <MTLResourceSPI> --- */

/* complete the moment it exists: the memory is mapped and -replaceRegion: has copied when it returns; nothing is deferred
 * (CoreAnimation's finish_image waits on this, and NO would be a wait for ever) */
- (BOOL)isComplete                               { return YES; }
- (void)waitUntilComplete                        { }
- (MTLResourceOptions)unfilteredResourceOptions  { return _askedOptions; }
- (NSUInteger)protectionOptions                  { return 0; }   /* no protected memory on this port */
- (BOOL)isPurgeable                              { return NO; }
- (BOOL)doesAliasResource:(id)resource           { (void)resource; return NO; }
- (BOOL)doesAliasAnyResources:(const id *)resources count:(NSUInteger)count { (void)resources; (void)count; return NO; }
- (BOOL)doesAliasAllResources:(const id *)resources count:(NSUInteger)count { (void)resources; (void)count; return NO; }
- (int)responsibleProcess                        { return 0; }   /* no accounting of GPU memory by process in this kernel */
- (void)setResponsibleProcess:(int)pid           { (void)pid; }

/* --- <MTLTexture>: the shape --- */

- (NSUInteger)width                 { return arcturus_engine_texture_width(_texture); }
- (NSUInteger)height                { return arcturus_engine_texture_height(_texture); }
- (NSUInteger)depth                 { return arcturus_engine_texture_type(_texture) == MTLTextureType3D ? arcturus_engine_texture_depth(_texture) : 1; }
- (MTLPixelFormat)pixelFormat       { return _ycbcr != 0 ? _ycbcrFormat : _askedFormat != 0 ? _askedFormat : (MTLPixelFormat)arcturus_engine_texture_format(_texture); }
- (void)hakiosAskedFormat:(MTLPixelFormat)format { _askedFormat = format; }
- (MTLTextureType)textureType       { return (MTLTextureType)arcturus_engine_texture_type(_texture); }
- (MTLTextureUsage)usage            { return _usage; }
- (NSUInteger)mipmapLevelCount      { return arcturus_engine_texture_levels(_texture); }
- (NSUInteger)arrayLength
{
	const unsigned type = arcturus_engine_texture_type(_texture);

	return type == MTLTextureType2DArray || type == MTLTextureType1DArray ? arcturus_engine_texture_depth(_texture) :
	       type == MTLTextureTypeCubeArray ? arcturus_engine_texture_depth(_texture) / 6 : 1;
}
- (NSUInteger)sampleCount           { return arcturus_engine_texture_samples(_texture); }
- (BOOL)isFramebufferOnly           { return NO; }    /* every texture here can be read back and written by the processor */
- (BOOL)allowGPUOptimizedContents   { return _allowGPUOptimizedContents; }
- (id)parentTexture                 { return _parent; }
- (NSUInteger)parentRelativeLevel   { return _parentLevel; }
- (NSUInteger)parentRelativeSlice   { return _parentSlice; }
- (id)rootResource                  { return self; }
- (id)buffer                        { return nil; }   /* not a view of an MTLBuffer either: the memory is the texture's own */
- (NSUInteger)bufferOffset          { return 0; }
- (NSUInteger)bufferBytesPerRow     { return (NSUInteger)arcturus_engine_texture_bytes_per_row(_texture); }   /* the GPU's pitch */
- (IOSurfaceRef)hakiosTraceSurface { return _iosurface ? _iosurface : [_parent hakiosTraceSurface]; }
- (IOSurfaceRef)iosurface           { return _iosurface; }
- (NSUInteger)iosurfacePlane        { return _iosurfacePlane; }
/* A surface whose rows the GPU cannot take as they lie (a pitch that is not a multiple of 64 bytes: a client that chose
 * its own bytesPerRow, 480 for a 120-pixel BGRA picture) is read through a copy of its rows in a texture of the GPU's
 * layout. The copy is made again whenever the surface's seed has moved, which IOSurface does on every unlock after a
 * write, at the moment the texture is bound for a draw -- so a draw sees the surface as it was when the draw was encoded,
 * which is what a sample of a surface another program is still writing could show anyway. */
- (BOOL)hakiosIsShadow { return _shadow; }
- (BOOL)hakiosIsTurned { return _turnedSurface != NULL; }

- (void)hakiosSetTurned:(arcturus_engine_texture *)surface rotation:(unsigned)rotation
{
	_turnedSurface = surface;
	_turn = rotation;
}

/* the framebuffer as drawn, turned into the surface the display scans out */
- (void)hakiosTurnInto:(arcturus_engine_cb *)cb
{
	if (_turnedSurface != NULL && arcturus_engine_cb_blit_rotated(cb, _texture, _turnedSurface, _turn) != 0) {
		HM_ONCE("refused: a turned framebuffer's copy into its surface: %s\n", arcturus_engine_error());
	}
}

/* A copy a kernel or a pass may have written: its rows back into the surface, the surface's seed moving as for any
 * write, and the copy then current with it (the next refresh does not read back what was just written). */
- (void)hakiosWriteBackShadow
{
	if (_parent != nil) {
		[_parent hakiosWriteBackShadow];
		return;
	}
	if (!_shadow || _iosurface == NULL || (_usage & (MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget)) == 0) {
		return;
	}
	/* Only the bytes the GPU changed from the base go back. CoreAnimation draws one surface (the App Library's
	 * snapshot) in several passes through several textures, each a copy of its own, and the next pass's copy is taken
	 * when it is encoded -- before the last one's command buffer has written back when the GPU is busy. Writing a
	 * whole copy back then put its stale rows over what the other pass drew: black bands that moved from frame to
	 * frame. Against the base, each copy carries only its own drawing, and passes into different parts merge. */
	const size_t bytes = IOSurfaceGetBytesPerRow(_iosurface) * IOSurfaceGetHeight(_iosurface);
	const double began = hm_now();
	uint8_t *now = malloc(bytes);

	if (now == NULL || IOSurfaceLock(_iosurface, 0, NULL) != kIOReturnSuccess) {
		free(now);
		return;
	}
	uint8_t *surface = IOSurfaceGetBaseAddress(_iosurface);

	memcpy(now, _shadowBase != NULL ? _shadowBase : surface, bytes);
	if (hm_copy_log) hm_copy_event("shadow-merge-base", bytes);
	int readStatus = arcturus_engine_texture_read(_texture, 0, 0, arcturus_engine_texture_width(_texture),
	    arcturus_engine_texture_height(_texture), now, (uint64_t)IOSurfaceGetBytesPerRow(_iosurface));
	if (hm_copy_log && !readStatus) hm_copy_event("shadow-readback", (uint64_t)arcturus_engine_texture_width(_texture) *
	    arcturus_engine_texture_height(_texture) * arcturus_engine_texture_bytes_per_pixel(_texture));
	if (_shadowBase == NULL) {
		memcpy(surface, now, bytes);
		if (hm_copy_log) hm_copy_event("shadow-full-write", bytes);
	} else {
		size_t written = 0;
		for (size_t i = 0; i < bytes; i++) {
			if (now[i] != _shadowBase[i]) {
				surface[i] = now[i];
				if (hm_copy_log) written++;
			}
		}
		if (hm_copy_log) hm_copy_event("shadow-diff-write", written);
	}
	IOSurfaceUnlock(_iosurface, 0, NULL);
	free(_shadowBase);
	_shadowBase = now;
	_shadowSeed = IOSurfaceGetSeed(_iosurface);
	hm_fps_shadow(NO, hm_now() - began);
}

- (void)hakiosShadow:(IOSurfaceRef)surface
{
	[self hakiosSetIOSurface:surface plane:0];
	_shadow = YES;
	_shadowSeed = IOSurfaceGetSeed(surface) + 1;   /* (not the surface's seed: the first refresh copies) */
	[self hakiosRefreshShadow];
}

/* A '420f' or '420v' surface sampled as Metal's private format 500. Apple's texture unit converts YCbCr to RGB as it
 * samples, and CoreAnimation's shader (fixed_frag_lph_cph) takes the sample as the colour: it does no conversion of
 * its own. The A6xx texture unit has no such conversion -- it returns (Y, Cb, Cr) as they are (probe 9m2), which drew
 * the home screen's wallpaper with its orange pink and its teal olive. So such a texture is an RGBA8 copy converted
 * here, from the surface's matrix (its IOSurfaceYCbCrMatrix attachment: BT.709 when it says so, BT.601 otherwise,
 * which is what the wallpaper's own HEIC declares) and range, made again when the surface's seed moves as the other
 * copies are. Each 2x2 block of luma takes its one chroma sample (the 4:2:0 siting). */
- (void)hakiosShadowYCbCr:(IOSurfaceRef)surface format:(MTLPixelFormat)format
{
	CFTypeRef matrix = IOSurfaceCopyValue(surface, CFSTR("IOSurfaceYCbCrMatrix"));

	_ycbcr = 1;
	_ycbcrFormat = format;
	if (matrix != NULL) {
		if (CFGetTypeID(matrix) == CFStringGetTypeID() && CFStringFind((CFStringRef)matrix, CFSTR("709"), 0).location != kCFNotFound) {
			_ycbcr = 2;
		}
		CFRelease(matrix);
	}
	_ycbcrFull = IOSurfaceGetPixelFormat(surface) != 0x34323076;   /* not '420v' */
	[self hakiosShadow:surface];
}

static uint8_t hm_clamp8(float v) { return v <= 0 ? 0 : v >= 255 ? 255 : (uint8_t)(v + 0.5f); }

- (void)hakiosConvertYCbCr
{
	const size_t w = arcturus_engine_texture_width(_texture), h = arcturus_engine_texture_height(_texture);
	const uint8_t *luma = IOSurfaceGetBaseAddressOfPlane(_iosurface, 0), *chroma = IOSurfaceGetBaseAddressOfPlane(_iosurface, 1);
	const size_t lumaRow = IOSurfaceGetBytesPerRowOfPlane(_iosurface, 0), chromaRow = IOSurfaceGetBytesPerRowOfPlane(_iosurface, 1);
	const size_t cw = IOSurfaceGetWidthOfPlane(_iosurface, 1), ch = IOSurfaceGetHeightOfPlane(_iosurface, 1);
	/* Kr, Kb of the matrix; G from Y = Kr R + Kg G + Kb B */
	const float kr = _ycbcr == 2 ? 0.2126f : 0.299f, kb = _ycbcr == 2 ? 0.0722f : 0.114f, kg = 1.0f - kr - kb;
	const float ys = _ycbcrFull ? 1.0f : 255.0f / 219.0f, yo = _ycbcrFull ? 0.0f : 16.0f, cs = _ycbcrFull ? 1.0f : 255.0f / 224.0f;
	uint8_t *rows = malloc(w * h * 4);

	if (rows == NULL || luma == NULL || chroma == NULL || cw == 0 || ch == 0) {
		free(rows);
		return;
	}
	for (size_t j = 0; j < h; j++) {
		const uint8_t *yl = luma + j * lumaRow, *cl = chroma + MIN(j / 2, ch - 1) * chromaRow;
		uint8_t *out = rows + j * w * 4;

		for (size_t i = 0; i < w; i++) {
			const size_t c = MIN(i / 2, cw - 1) * 2;

			/* RGB8_420_2P (540) is the planes as they are, the chroma at each pixel: R Cr, G Y, B Cb. VideoToolbox's
			 * converter samples it, takes (G, B, R) as (Y, Cb, Cr) and applies the matrix itself; converted here
			 * too, the live wallpaper came out in colours it never had. */
			if (_ycbcrFormat == (MTLPixelFormat)540) {
				out[4 * i] = cl[c + 1];
				out[4 * i + 1] = yl[i];
				out[4 * i + 2] = cl[c];
				out[4 * i + 3] = 255;
				continue;
			}
			const float y = (yl[i] - yo) * ys, cb = (cl[c] - 128.0f) * cs, cr = (cl[c + 1] - 128.0f) * cs;
			const float r = y + 2.0f * (1.0f - kr) * cr, b = y + 2.0f * (1.0f - kb) * cb;
			const float g = (y - kr * r - kb * b) / kg;

			out[4 * i] = hm_clamp8(r);
			out[4 * i + 1] = hm_clamp8(g);
			out[4 * i + 2] = hm_clamp8(b);
			out[4 * i + 3] = 255;
		}
	}
	int status = arcturus_engine_texture_replace(_texture, 0, 0, (unsigned)w, (unsigned)h, rows, (uint64_t)w * 4);
	if (hm_copy_log) {
		hm_copy_event("ycbcr-converted", w * h * 4);
		if (!status) hm_copy_event("ycbcr-upload", w * h * 4);
	}
	free(rows);
}

- (void)hakiosRefreshShadow
{
	if (_parent != nil) {
		[_parent hakiosRefreshShadow];   /* the rows a view reads are its parent's, copy included */
		return;
	}
	uint32_t seed;

	if (!_shadow || _iosurface == NULL || (seed = IOSurfaceGetSeed(_iosurface)) == _shadowSeed) {
		return;
	}
	if (IOSurfaceLock(_iosurface, kIOSurfaceLockReadOnly, NULL) != kIOReturnSuccess) {
		return;
	}
	const double began = hm_now();
	if (_ycbcr != 0) {
		[self hakiosConvertYCbCr];
	} else {
		int status = arcturus_engine_texture_replace(_texture, 0, 0, arcturus_engine_texture_width(_texture),
		    arcturus_engine_texture_height(_texture), IOSurfaceGetBaseAddress(_iosurface), (uint64_t)IOSurfaceGetBytesPerRow(_iosurface));
		if (hm_copy_log && !status) {
			const unsigned w = arcturus_engine_texture_width(_texture), h = arcturus_engine_texture_height(_texture);
			unsigned seq = hm_copy_event("shadow-pitch", (uint64_t)w * h * arcturus_engine_texture_bytes_per_pixel(_texture));
			hm_print("metal-copy: via=%u plane=shadow row=%zu w=%u h=%u fmt=%u usage=%lu\n",
			    seq, IOSurfaceGetBytesPerRow(_iosurface), w, h, arcturus_engine_texture_format(_texture), (unsigned long)_usage);
		}
		/* a copy something writes keeps what it took, for -hakiosWriteBackShadow to tell its own drawing from */
		if ((_usage & (MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget)) != 0) {
			const size_t bytes = IOSurfaceGetBytesPerRow(_iosurface) * IOSurfaceGetHeight(_iosurface);

			if (_shadowBase == NULL) {
				_shadowBase = malloc(bytes);
			}
			if (_shadowBase != NULL) {
				memcpy(_shadowBase, IOSurfaceGetBaseAddress(_iosurface), bytes);
				if (hm_copy_log) hm_copy_event("shadow-write-base", bytes);
			}
		}
	}
	IOSurfaceUnlock(_iosurface, kIOSurfaceLockReadOnly, NULL);
	_shadowSeed = seed;
	hm_fps_shadow(YES, hm_now() - began);
}

- (void)hakiosSetIOSurface:(IOSurfaceRef)surface plane:(NSUInteger)plane
{
	if (surface != NULL) {
		CFRetain(surface);
	}
	if (_iosurface != NULL) {
		CFRelease(_iosurface);
	}
	_iosurface = surface;
	_iosurfacePlane = plane;
}
- (BOOL)isShareable                 { return NO; }
- (BOOL)isSparse                    { return NO; }
- (NSUInteger)firstMipmapInTail     { return 0; }
- (NSUInteger)tailSizeInBytes       { return 0; }
- (MTLTextureCompressionType)compressionType { return MTLTextureCompressionTypeLossless; }
/* the identity: red 2, green 3, blue 4, alpha 5 (MTLTextureSwizzle). The catch-all's zeros would be four
 * MTLTextureSwizzleZero, a texture every channel of which reads 0. */
- (MTLTextureSwizzleChannels)swizzle { return _swizzled ? _swizzle : MTLTextureSwizzleChannelsDefault; }

/* what an argument buffer holds for this texture: the core's id, which a draw or dispatch reading the buffer finds the
 * texture by (a view of a level or slices is a texture of its own, with its own) */
- (MTLResourceID)gpuResourceID
{
	arcturus_engine_texture *storage = [self hakiosTexture];
	MTLResourceID rid = { storage ? arcturus_engine_texture_resource_id(storage) : 0 };

	return rid;
}

/* A shared texture handle names GPU memory to another process; the kernel's allocations are per client here. */
- (id)newSharedTextureHandle
{
	hm_refusal(self, _cmd, "has no shared textures to hand across processes; it returns nil");
	return nil;
}

/* Both a descriptor and a view can specify sampled channels. Replace the handle only after
 * the core has retained the shared allocation. Stores and CPU transfers keep the original layout. */
- (BOOL)hakiosApplySwizzle:(MTLTextureSwizzleChannels)swizzle
{
	if (_uploadOwner) return NO; /* swizzle the child's promoted view only */
	arcturus_engine_texture *next = arcturus_engine_texture_new_swizzled(_texture, swizzle.red, swizzle.green,
	    swizzle.blue, swizzle.alpha);
	if (next == NULL) {
		hm_print("refused: a texture swizzled (%u %u %u %u): %s\n", swizzle.red, swizzle.green,
		    swizzle.blue, swizzle.alpha, arcturus_engine_error());
		return NO;
	}
	hm_mask_view("swizzle", _texture, next, 0, 0);
	if (_parent == nil || _ownsView) arcturus_engine_texture_free(_texture);
	_texture = next;
	_ownsView = _parent != nil;
	_swizzled = YES;
	_swizzle = swizzle;
	return YES;
}

/* A view has its own descriptor when the format, level range, slices or channel mapping change. */
- (id)hakiosViewWithPixelFormat:(MTLPixelFormat)pixelFormat textureType:(MTLTextureType)type levels:(NSRange)levels
			 slices:(NSRange)slices asked:(SEL)cmd
{
	arcturus_engine_texture *storage = [self hakiosTexture];
	if (!storage) return nil;
	ArcturusTexture *view;
	arcturus_engine_texture *own = NULL;
	if (levels.location > UINT32_MAX || levels.length > UINT32_MAX || slices.location > UINT32_MAX || slices.length > UINT32_MAX) {
		return hm_refuse_texture(@"a view range exceeds the GPU's 32-bit level or slice count");
	}
	/* the texture's slices, as Metal counts a view's: a 2D array's layers, a cube's six faces, one for the rest */
	const NSUInteger allSlices = [self textureType] == MTLTextureType2DArray || [self textureType] == MTLTextureType1DArray ? [self arrayLength] :
				     [self textureType] == MTLTextureTypeCubeArray ? 6 * [self arrayLength] : [self textureType] == MTLTextureTypeCube ? 6 : 1;

	/* the whole texture as it is shares its handle; anything else (a level, a slice, another format of the same size a
	 * pixel -- MPS takes each level of a pyramid so) is the core's own view of the same memory */
	if (pixelFormat != [self pixelFormat] || type != [self textureType] || levels.location != 0 ||
	    levels.length != [self mipmapLevelCount] || slices.location != 0 || slices.length != allSlices) {
		own = arcturus_engine_texture_new_view(storage, (unsigned)pixelFormat, (unsigned)type, (unsigned)levels.location, (unsigned)levels.length,
						    (unsigned)slices.location, (unsigned)slices.length);
		if (own == NULL) {
			hm_print("refused: -[%s %s] format %lu type %lu levels %lu+%lu slices %lu+%lu of a texture of format %lu type %lu "
				 "with %lu levels: %s; it returns nil\n",
				 class_getName(object_getClass(self)), sel_getName(cmd), (unsigned long)pixelFormat, (unsigned long)type,
				 (unsigned long)levels.location, (unsigned long)levels.length, (unsigned long)slices.location,
				 (unsigned long)slices.length, (unsigned long)[self pixelFormat], (unsigned long)[self textureType],
				 (unsigned long)[self mipmapLevelCount], arcturus_engine_error());
			return nil;
		}
	}
	view = [[ArcturusTexture alloc] init];   /* -[_MTLObjectWithLabel init], as the designated initialiser above */
	if (view == nil) {
		if (own != NULL) arcturus_engine_texture_free(own);
		return nil;
	}
	/* A full-range identity view bypasses Texture::adopt. Its descriptor
	 * aliases the original storage for the rest of this BO's lifetime. */
	if (_unmappedMask) arcturus_engine_texture_exclude_rename(storage);
	if (hm_same_tracking()) arcturus_engine_texture_same_exclude(storage);
	view->_parent = [self retain];
	view->_device = [_device retain];
	view->_texture = own != NULL ? own : storage;
	view->_ownsView = own != NULL;
	if (own != NULL) hm_mask_view("view", storage, own, (unsigned)levels.location, (unsigned)slices.location);
	view->_parentLevel = levels.location;
	view->_parentSlice = slices.location;
	view->_usage = _usage;
	view->_askedOptions = _askedOptions;
	view->_memoryless = _memoryless;
	view->_unmappedMask = _unmappedMask;
	view->_allowGPUOptimizedContents = _allowGPUOptimizedContents;
	view->_uniqueIdentifier = hm_next_resource_id();
	if (_iosurface != NULL) {
		view->_iosurface = (IOSurfaceRef)CFRetain(_iosurface);
		view->_iosurfacePlane = _iosurfacePlane;
	}
	return view;
}

- (id)newTextureViewWithPixelFormat:(MTLPixelFormat)pixelFormat
{
	return [self hakiosViewWithPixelFormat:pixelFormat textureType:[self textureType]
					levels:NSMakeRange(0, [self mipmapLevelCount]) slices:NSMakeRange(0, 1) asked:_cmd];
}

- (id)newTextureViewWithPixelFormat:(MTLPixelFormat)pixelFormat textureType:(MTLTextureType)type levels:(NSRange)levels slices:(NSRange)slices
{
	return [self hakiosViewWithPixelFormat:pixelFormat textureType:type levels:levels slices:slices asked:_cmd];
}

- (id)newTextureViewWithPixelFormat:(MTLPixelFormat)pixelFormat textureType:(MTLTextureType)type levels:(NSRange)levels slices:(NSRange)slices
			    swizzle:(MTLTextureSwizzleChannels)swizzle
{
	ArcturusTexture *view = [self hakiosViewWithPixelFormat:pixelFormat textureType:type levels:levels slices:slices asked:_cmd];
	if (view != nil && (swizzle.red != MTLTextureSwizzleRed || swizzle.green != MTLTextureSwizzleGreen ||
	    swizzle.blue != MTLTextureSwizzleBlue || swizzle.alpha != MTLTextureSwizzleAlpha) &&
	    ![view hakiosApplySwizzle:swizzle]) {
		[view release];
		return nil;
	}
	return view;
}

/* --- <MTLTexture>: the bytes --- */

/* a level or slice this texture has not got, a region with depth, or no bytes at all: refused by name and nothing is
 * copied, because a copy into level 0 instead would read as a result */
- (BOOL)hakiosRegion:(MTLRegion)region level:(NSUInteger)level slice:(NSUInteger)slice bytes:(const void *)bytes isFor:(const char *)what
{
	const BOOL layered = hm_layered(arcturus_engine_texture_type(_texture));
	if (level >= arcturus_engine_texture_levels(_texture) || (slice != 0 && !(layered && slice < arcturus_engine_texture_depth(_texture)))) {
		hm_print("refused: %s of level %lu, slice %lu: this texture has %u level(s) and one slice; nothing is copied\n",
			 what, (unsigned long)level, (unsigned long)slice, arcturus_engine_texture_levels(_texture));
		return NO;
	}
	if (region.origin.x > UINT32_MAX || region.origin.y > UINT32_MAX || region.origin.z > UINT32_MAX ||
	    region.size.width > UINT32_MAX || region.size.height > UINT32_MAX || region.size.depth > UINT32_MAX) {
		hm_print("refused: %s of a region outside the core's 32-bit range\n", what);
		return NO;
	}
	if ((region.origin.z != 0 || region.size.depth != 1) && arcturus_engine_texture_type(_texture) != MTLTextureType3D) {
		hm_print("refused: %s of a region at z %lu with depth %lu: a 2D texture has z 0 and depth 1; nothing is copied\n",
			 what, (unsigned long)region.origin.z, (unsigned long)region.size.depth);
		return NO;
	}
	if (bytes == NULL) {
		hm_print("refused: %s with no bytes; nothing is copied\n", what);
		return NO;
	}
	return YES;
}

/* The 4-argument form is Apple's own convenience over the 6-argument one: -[IOGPUMetalTexture replaceRegion:mipmapLevel:
 * withBytes:bytesPerRow:] sends the 6-argument form with slice 0 and bytesPerImage 0, and AGXTexture overrides only the
 * 6-argument forms. The same shape here, so that one implementation holds every rule. */
- (void)replaceRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level withBytes:(const void *)bytes bytesPerRow:(NSUInteger)bytesPerRow
{
	[self replaceRegion:region mipmapLevel:level slice:0 withBytes:bytes bytesPerRow:bytesPerRow bytesPerImage:0];
}

- (void)replaceRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice withBytes:(const void *)bytes
	  bytesPerRow:(NSUInteger)bytesPerRow bytesPerImage:(NSUInteger)bytesPerImage
{
	HM_MAIN_TIMED("replaceRegion");
	if (![self hakiosRegion:region level:level slice:slice bytes:bytes isFor:"replaceRegion"]) {
		return;
	}
	arcturus_engine_texture *storage = [self hakiosTexture];
	if (!storage) return;
	if (hm_same_tracking()) arcturus_engine_texture_same_exclude(storage);
	/* a 2D array's layer SLICE, or a cube's face: the core's slice copy, one slice at the layer */
	if (hm_layered(arcturus_engine_texture_type(storage))) {
		if (arcturus_engine_texture_replace_3d(storage, (unsigned)level, (unsigned)region.origin.x, (unsigned)region.origin.y, (unsigned)slice, (unsigned)region.size.width,
						    (unsigned)region.size.height, 1, bytes, bytesPerRow, bytesPerImage) != 0) {
			hm_print("refused: replaceRegion of %lux%lu of layer %lu of a 2D array: %s; nothing is copied\n", (unsigned long)region.size.width,
				 (unsigned long)region.size.height, (unsigned long)slice, arcturus_engine_error());
		}
		return;
	}
	/* a 3D texture's slices, each image BYTES_PER_IMAGE further on in the caller's memory (ignored for one image) */
	if (arcturus_engine_texture_type(storage) == MTLTextureType3D) {
		if (arcturus_engine_texture_replace_3d(storage, (unsigned)level, (unsigned)region.origin.x, (unsigned)region.origin.y, (unsigned)region.origin.z,
						    (unsigned)region.size.width, (unsigned)region.size.height, (unsigned)region.size.depth, bytes,
						    bytesPerRow, bytesPerImage) != 0) {
			hm_print("refused: replaceRegion of %lux%lux%lu of a 3D texture: %s; nothing is copied\n", (unsigned long)region.size.width,
				 (unsigned long)region.size.height, (unsigned long)region.size.depth, arcturus_engine_error());
		}
		return;
	}
	/* BYTES_PER_ROW is the CALLER's stride for the caller's memory; the texture's rows are arcturus-engine's pitch apart, and
	 * the core copies row by row between the two (a region outside the texture, or a stride shorter than its rows, is
	 * its refusal, with the numbers) */
	if (arcturus_engine_texture_replace_level(storage, (unsigned)level, (unsigned)region.origin.x, (unsigned)region.origin.y,
					       (unsigned)region.size.width, (unsigned)region.size.height, bytes, bytesPerRow) != 0) {
		hm_print("refused: replaceRegion of %lux%lu at (%lu, %lu), the caller's rows %lu bytes apart: %s; nothing is copied\n",
			 (unsigned long)region.size.width, (unsigned long)region.size.height, (unsigned long)region.origin.x,
			 (unsigned long)region.origin.y, (unsigned long)bytesPerRow, arcturus_engine_error());
	} else if (hm_history) {
		hm_origin_store(storage, NULL, 0, "replaceRegion");
	}
}

- (void)getBytes:(void *)bytes bytesPerRow:(NSUInteger)bytesPerRow fromRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level
{
	[self getBytes:bytes bytesPerRow:bytesPerRow bytesPerImage:0 fromRegion:region mipmapLevel:level slice:0];
}

- (void)getBytes:(void *)bytes bytesPerRow:(NSUInteger)bytesPerRow bytesPerImage:(NSUInteger)bytesPerImage fromRegion:(MTLRegion)region
     mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice
{
	HM_MAIN_TIMED("getBytes");
	if (![self hakiosRegion:region level:level slice:slice bytes:bytes isFor:"getBytes"]) {
		return;
	}
	arcturus_engine_texture *storage = [self hakiosTexture];
	if (!storage) return;
	if (hm_layered(arcturus_engine_texture_type(storage))) {
		if (arcturus_engine_texture_read_3d(storage, (unsigned)level, (unsigned)region.origin.x, (unsigned)region.origin.y, (unsigned)slice, (unsigned)region.size.width,
						 (unsigned)region.size.height, 1, bytes, bytesPerRow, bytesPerImage) != 0) {
			hm_print("refused: getBytes of %lux%lu of layer %lu of a 2D array: %s; nothing is copied\n", (unsigned long)region.size.width,
				 (unsigned long)region.size.height, (unsigned long)slice, arcturus_engine_error());
		}
		return;
	}
	if (arcturus_engine_texture_type(storage) == MTLTextureType3D) {
		if (arcturus_engine_texture_read_3d(storage, (unsigned)level, (unsigned)region.origin.x, (unsigned)region.origin.y, (unsigned)region.origin.z,
						 (unsigned)region.size.width, (unsigned)region.size.height, (unsigned)region.size.depth, bytes, bytesPerRow,
						 bytesPerImage) != 0) {
			hm_print("refused: getBytes of %lux%lux%lu of a 3D texture: %s; nothing is copied\n", (unsigned long)region.size.width,
				 (unsigned long)region.size.height, (unsigned long)region.size.depth, arcturus_engine_error());
		}
		return;
	}
	if (arcturus_engine_texture_read_level(storage, (unsigned)level, (unsigned)region.origin.x, (unsigned)region.origin.y,
					    (unsigned)region.size.width, (unsigned)region.size.height, bytes, bytesPerRow) != 0) {
		hm_print("refused: getBytes of %lux%lu at (%lu, %lu), the caller's rows %lu bytes apart: %s; nothing is copied\n",
			 (unsigned long)region.size.width, (unsigned long)region.size.height, (unsigned long)region.origin.x,
			 (unsigned long)region.origin.y, (unsigned long)bytesPerRow, arcturus_engine_error());
	}
}

/* --- <MTLTextureSPI> --- */

- (BOOL)isCompressed                      { return NO; }   /* linear rows; no lossless compression on this GPU's path */
- (NSInteger)compressionFeedback          { return 0; }
- (BOOL)isDrawable
{
	if (hm_poster == HM_POSTER_PRODUCER) atomic_fetch_add_explicit(&hm_poster_queries, 1, memory_order_relaxed);
	return NO;     /* no CAMetalLayer hands these out */
}
- (unsigned)swizzleKey                    { return 0; }    /* the identity swizzle's key */
- (NSUInteger)numFaces                    { return 1; }    /* a cube has six; this is not one */
- (NSUInteger)rotation                    { return 0; }
- (uint64_t)uniqueIdentifier              { return _uniqueIdentifier; }
- (uint64_t)gpuHandle                     { return _uniqueIdentifier; }
- (uint64_t)gpuAddress
{
	arcturus_engine_texture *storage = [self hakiosTexture];
	return storage ? arcturus_engine_texture_gpu_address(storage) : 0;
}
- (uint64_t)sparseSurfaceDefaultValue     { return 0; }    /* nothing is sparse, so nothing is unmapped */

/* the index in a resource table, for argument buffers: there is no table here (the dispatch binds by descriptor), so the
 * answer is 0 and the line is what makes a caller that writes it somewhere readable in the log */
- (NSUInteger)resourceIndex
{
	HM_ONCE("a texture's resourceIndex was asked for; this plug-in has no resource table (no argument buffers), and answers 0\n");
	return 0;
}

/* --- <MTLTextureImplementation> --- */

/* what Metal's diagnostics print for this texture; the argument is Apple's indent level */
- (NSString *)formattedDescription:(NSUInteger)level
{
	(void)level;
	return [NSString stringWithFormat:@"<%s %p \"%@\": %lux%lu, pixel format %lu, usage %#lx, rows %lu bytes apart (the GPU's "
					  "pitch), GPU address %#llx, id %llu>", class_getName(object_getClass(self)), self, [self label],
					  (unsigned long)[self width], (unsigned long)[self height], (unsigned long)[self pixelFormat],
					  (unsigned long)_usage, (unsigned long)[self bufferBytesPerRow],
					  (unsigned long long)arcturus_engine_texture_gpu_address(_texture), (unsigned long long)_uniqueIdentifier];
}

@end

/* ============================================================================================================
 * The sampler state: four TEX_SAMP words of arcturus-engine's, under Metal's own base class
 * ============================================================================================================ */

@implementation ArcturusDepthStencilState

- (instancetype)initWithDevice:(id<MTLDevice>)device descriptor:(MTLDepthStencilDescriptor *)descriptor
{
	self = [super init];
	if (self == nil) {
		return nil;
	}
	_device = [device retain];
	_label = [[descriptor label] copy];
	_compare = (unsigned)[descriptor depthCompareFunction];
	_write = [descriptor isDepthWriteEnabled];
	/* a face Metal leaves nil is its default, Always / Keep / Keep / Keep with all-ones masks; the test is on only when
	 * some face can change a pixel's fate or the stencil, so that a state with the default faces costs no stencil
	 * registers and binds on a pass with no stencil attachment as Metal lets it */
	{
		MTLStencilDescriptor *faces[2] = { [descriptor frontFaceStencil], [descriptor backFaceStencil] };
		struct arcturus_engine_stencil_face *out[2] = { &_front, &_back };

		for (int i = 0; i < 2; i++) {
			MTLStencilDescriptor *f = faces[i];
			struct arcturus_engine_stencil_face *o = out[i];

			o->compare = f != nil ? (unsigned)[f stencilCompareFunction] : (unsigned)MTLCompareFunctionAlways;
			o->stencil_fail = f != nil ? (unsigned)[f stencilFailureOperation] : (unsigned)MTLStencilOperationKeep;
			o->depth_fail = f != nil ? (unsigned)[f depthFailureOperation] : (unsigned)MTLStencilOperationKeep;
			o->pass = f != nil ? (unsigned)[f depthStencilPassOperation] : (unsigned)MTLStencilOperationKeep;
			o->read_mask = f != nil ? (unsigned)[f readMask] & 0xff : 0xff;
			o->write_mask = f != nil ? (unsigned)[f writeMask] & 0xff : 0xff;
			if (o->compare != (unsigned)MTLCompareFunctionAlways || o->stencil_fail != (unsigned)MTLStencilOperationKeep ||
			    o->depth_fail != (unsigned)MTLStencilOperationKeep || o->pass != (unsigned)MTLStencilOperationKeep) {
				_stencil = YES;
			}
		}
	}
	return self;
}

- (void)dealloc
{
	[_device release];
	[_label release];
	[super dealloc];
}

- (NSString *)label { return _label; }
- (id<MTLDevice>)device { return _device; }
- (MTLResourceID)gpuResourceID { MTLResourceID r = { 0 }; return r; }   /* argument buffers are not served */
- (unsigned)hakiosDepthCompare { return _compare; }
- (BOOL)hakiosDepthWrite { return _write; }
- (BOOL)hakiosStencil { return _stencil; }
- (const struct arcturus_engine_stencil_face *)hakiosStencilFront { return &_front; }
- (const struct arcturus_engine_stencil_face *)hakiosStencilBack { return &_back; }

@end

@implementation ArcturusSamplerState

/* the base declares <MTLSamplerStateSPI>, which adopts the public protocol; declared again here so that a
 * conformsToProtocol: on the public name is a static yes whatever the SPI's adoption list says in this Metal */
+ (void)load
{
	hm_adopt(self, @protocol(MTLSamplerState), "MTLSamplerState");
}

HM_REFUSES_OUT_LOUD

- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device sampler:(arcturus_engine_sampler *)sampler descriptor:(MTLSamplerDescriptor *)descriptor
{
	/* the designated initialiser, given only what -newSamplerStateWithDescriptor: has already checked it accepts: it
	 * keeps the device (retained), the label (copied) and the pixel format, and answers <MTLSamplerState> from them */
	self = [super initWithDevice:device samplerDescriptor:descriptor];
	if (self == nil) {
		arcturus_engine_sampler_free(sampler);
		return nil;
	}
	_hakiosSampler = sampler;
	_hakiosUniqueIdentifier = hm_next_resource_id();
	return self;
}

- (void)dealloc
{
	if (_hakiosSampler != NULL) {
		arcturus_engine_sampler_free(_hakiosSampler);   /* a dispatch copied its four words; nothing in flight points at it */
	}
	[super dealloc];
}

- (arcturus_engine_sampler *)hakiosSampler { return _hakiosSampler; }

/* The base's -gpuResourceID is -gpuHandle is -uniqueIdentifier, and the last is a nil-stub: a sampler would have
 * gpuResourceID 0, which an argument-buffer encoder would write as a handle. uniqueIdentifier is answered from the
 * textures' counter (never 0, never an address); gpuResourceID is the core's id, what an argument buffer holds for the
 * sampler and a draw or dispatch reading it finds the sampler by. */
- (uint64_t)uniqueIdentifier { return _hakiosUniqueIdentifier; }
- (MTLResourceID)gpuResourceID
{
	MTLResourceID rid = { arcturus_engine_sampler_resource_id(_hakiosSampler) };

	return rid;
}

@end

/* ============================================================================================================
 * The compute pipeline state: one compiled kernel
 * ============================================================================================================ */

@implementation ArcturusComputePipelineState

+ (void)load
{
	hm_adopt(self, @protocol(MTLComputePipelineState), "MTLComputePipelineState");
}

HM_REFUSES_OUT_LOUD

- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device kernel:(arcturus_engine_kernel *)kernel descriptor:(id)descriptor
{
	self = [super initWithDevice:device pipelineStateDescriptor:descriptor];
	if (self == nil) {
		arcturus_engine_kernel_free(kernel);
		return nil;
	}
	_device = [device retain];
	_kernel = kernel;
	_hmSupportsICB = hm_icb_compute && [descriptor isKindOfClass:[MTLComputePipelineDescriptor class]] &&
	                 [(MTLComputePipelineDescriptor *)descriptor supportIndirectCommandBuffers];
	_label = [[descriptor label] copy];
	return self;
}

- (void)dealloc
{
	if (_kernel != NULL) {
		arcturus_engine_kernel_free(_kernel);   /* a dispatch in flight keeps its own reference */
	}
	[_device release];
	[_label release];
	[super dealloc];
}

- (arcturus_engine_kernel *)hakiosKernel { return _kernel; }

/* the three numbers the base class answers with nothing: they come from whoever compiled the kernel */
- (NSUInteger)maxTotalThreadsPerThreadgroup { return arcturus_engine_kernel_max_threads(_kernel); }
- (NSUInteger)threadExecutionWidth          { return arcturus_engine_kernel_execution_width(_kernel); }
- (NSUInteger)staticThreadgroupMemoryLength { return arcturus_engine_kernel_threadgroup_memory(_kernel); }
- (id)device                                { return _device; }
- (NSString *)label                         { return _label; }
- (BOOL)supportIndirectCommandBuffers       { return _hmSupportsICB; }

@end

/* ============================================================================================================
 * The command queue
 * ============================================================================================================ */

/* Apple's own semaphore on the queue, by name. A Metal that keeps it elsewhere is said out loud: the right answer then
 * is to find out, not to run with a queue that blocks on its 64th command buffer without a word. */
static dispatch_semaphore_t
hm_queue_semaphore(id queue)
{
	static Ivar ivar;
	static BOOL looked;

	if (!looked) {
		looked = YES;
		ivar = hm_ivar("_MTLCommandQueue", "_commandBufferSemaphore");
		if (ivar == NULL) {
			hm_print("_MTLCommandQueue has no _commandBufferSemaphore in this Metal: the slot every command buffer "
				 "takes cannot be given back, and a queue will block on its maxCommandBufferCount'th buffer\n");
		}
	}
	return ivar != NULL ? (dispatch_semaphore_t)object_getIvar(queue, ivar) : nil;
}

/* Apple's own completion-queue ivar, for the same reason: the base class's getter reads it, so a queue made from a
 * descriptor that carried one must read back as what it is */
static Ivar
hm_completion_ivar(void)
{
	static Ivar ivar;
	static BOOL looked;

	if (!looked) {
		looked = YES;
		ivar = hm_ivar("_MTLCommandQueue", "_completionQueue");
		if (ivar == NULL) {
			hm_print("_MTLCommandQueue has no _completionQueue in this Metal; -setCompletionQueue: keeps it in the plug-in's own field\n");
		}
	}
	return ivar;
}

@implementation ArcturusCommandQueue

+ (void)load
{
	hm_adopt(self, @protocol(MTLCommandQueue), "MTLCommandQueue");
}

HM_REFUSES_OUT_LOUD

- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device descriptor:(id)descriptor
{
	/* the initialiser IOGPUMetalCommandQueue sends to super; the descriptor must not be nil (the base asserts) */
	self = [super initWithDevice:device descriptor:descriptor];
	if (self == nil) {
		return nil;
	}
	_queue = arcturus_engine_queue_new([device hakiosDevice]);
	if (_queue == NULL) {
		hm_print("refused: a command queue: %s\n", arcturus_engine_error());
		[self release];
		return nil;
	}
	{
		/* boot-arg metal_defer=1: deferred recording by a thread of arcturus-engine's own (off by default: backboardd's
		 * swap runs right after -commit before a deferred thread reaches BoardGPU, causing scanout/shownWaits races). */
		if (hm_boot_arg_set("metal_defer=1")) {
			arcturus_engine_queue_set_deferred(_queue, 1);
			HM_ONCE("command buffers recorded deferred, by a thread of arcturus-engine's (metal_defer=1)\n");
		} else if (hm_recorder) {
			/* (metal_recorder: the same thread, and -commit returns once the kernel has the work, so that the swap after it
			 * finds the surface written. The window server took 12 to 17 ms of one processor for a frame of the bar
			 * gestures, the GPU 9 beside it: half of the former is this encoding) */
			arcturus_engine_queue_set_deferred(_queue, 2);
		}
	}
	_device = [device retain];
	HM_ONCE("a command queue takes %lu command buffers at a time (maxCommandBufferCount); each one waits on the queue's "
		"semaphore in -[_MTLCommandBuffer initWithQueue:...], and this plug-in gives the slot back when the buffer "
		"completes%s\n", (unsigned long)[self maxCommandBufferCount],
		hm_queue_semaphore(self) != nil ? "" : ", EXCEPT that the semaphore was not found and it cannot");
	return self;
}

- (void)dealloc
{
	if (_queue != NULL) {
		arcturus_engine_queue_free(_queue);
	}
	[_device release];
	[_completionQueue release];   /* only the plug-in's own copy; Apple's ivar is -[_MTLCommandQueue dealloc]'s */
	if (_scheduleDelivery != NULL) dispatch_release(_scheduleDelivery);
	if (_deferred != NULL) {
		dispatch_release(_deferred);   /* every block on it holds a command buffer, which holds this queue: none is left */
	}
	[super dealloc];
}

- (arcturus_engine_queue *)hakiosQueue { return _queue; }
- (id)device { return _device; }

- (id)commandBuffer
{
	return [[[ArcturusCommandBuffer alloc] initWithHakiosQueue:self] autorelease];
}

/* retained and unretained references are the same here: arcturus-engine keeps every buffer and kernel a command buffer
 * names alive until the GPU is done with it, whatever the application releases meanwhile */
- (id)commandBufferWithUnretainedReferences { return [self commandBuffer]; }

- (id)commandBufferWithDescriptor:(MTLCommandBufferDescriptor *)descriptor
{
	if (descriptor != nil && [descriptor errorOptions] != MTLCommandBufferErrorOptionNone) {
		HM_ONCE("a command buffer was asked for with error options %lu (encoder execution status); the error this "
			"plug-in reports is arcturus-engine's sentence, without per-encoder status\n", (unsigned long)[descriptor errorOptions]);
	}
	return [self commandBuffer];
}

- (void)insertDebugCaptureBoundary { }   /* there is no GPU capture tool to mark a boundary for */

/*
 * What the system's daemons send a queue first (backboardd and mediaserverd: 58 -setGPUPriority: and 30
 * -setCompletionQueue: in a hundred seconds, each one an unrecognized-selector abort until answered). Both are required
 * members of <MTLCommandQueueSPI>, which is declared in the AGX bundle and so in no process here. -setGPUPriority: is
 * not bookkeeping in Apple's driver -- the number goes to the GPU's scheduler -- but arcturus-engine has one ring and one
 * priority, so the number is remembered, reported back and said once not to schedule anything. The range check is
 * Apple's own (0..5, and 3 is background-only), and like Apple's it reports rather than refuses.
 */
- (BOOL)setGPUPriority:(NSUInteger)priority
{
	if (priority > 5 || priority == 3) {
		HM_ONCE("GPU priority %lu is outside what Apple's _validateGPUPriority allows (0..5, 3 background-only); kept as asked\n",
			(unsigned long)priority);
	}
	HM_ONCE("a GPU priority of %lu was asked for; this plug-in has one ring and one priority, so the number is remembered "
		"and reported back but nothing schedules by it\n", (unsigned long)priority);
	_gpuPriority = priority;
	return YES;
}

- (BOOL)setGPUPriority:(NSUInteger)priority offset:(unsigned short)offset
{
	if (offset != 0) {
		HM_ONCE("a GPU priority offset of %u is ignored: one ring has no bands to be placed in\n", (unsigned)offset);
	}
	return [self setGPUPriority:priority];
}

- (BOOL)setBackgroundGPUPriority:(NSUInteger)priority
{
	HM_ONCE("a background GPU priority of %lu was asked for; remembered, not honoured, as the foreground one\n",
		(unsigned long)priority);
	_backgroundGPUPriority = priority;
	return YES;
}

- (BOOL)setBackgroundGPUPriority:(NSUInteger)priority offset:(unsigned short)offset
{
	(void)offset;
	return [self setBackgroundGPUPriority:priority];
}

- (NSUInteger)getGPUPriority           { return _gpuPriority; }
- (NSUInteger)getBackgroundGPUPriority { return _backgroundGPUPriority; }

/* SERVED: the dispatch queue a daemon wants its completion handlers on, so that none runs on its render thread. Kept
 * in Apple's own ivar so that the base class's getter and this plug-in read the same thing. */
- (void)setCompletionQueue:(dispatch_queue_t)queue
{
	Ivar ivar = hm_completion_ivar();
	dispatch_queue_t held = ivar != NULL ? (dispatch_queue_t)object_getIvar(self, ivar) : _completionQueue;

	if (held == queue) {
		return;
	}
	[queue retain];
	[held release];
	if (ivar != NULL) {
		object_setIvar(self, ivar, queue);
	} else {
		_completionQueue = queue;
	}
}

- (dispatch_queue_t)hakiosCompletionQueue
{
	Ivar ivar = hm_completion_ivar();

	return ivar != NULL ? (dispatch_queue_t)object_getIvar(self, ivar) : _completionQueue;
}

/* An explicit enqueue reserves its place immediately. Later commits join the same order, including
 * those held for an event. No worker waits for the caller to commit a reserved buffer. A queue with
 * no outstanding reservations or events keeps the synchronous path used for scanout. */
- (BOOL)hakiosReserve:(struct arc_ticket *)ticket required:(BOOL)required
{
	if (!required && __atomic_load_n(&_deferring, __ATOMIC_ACQUIRE) == 0) return NO;
	@synchronized (self) {
		__atomic_add_fetch(&_deferring, 1, __ATOMIC_ACQ_REL);
		arc_reserve(&_order, ticket);
	}
	return YES;
}

- (BOOL)hakiosCanSubmitHere:(struct arc_ticket *)ticket waits:(BOOL)waits
{
	@synchronized (self) {
		return arc_can_submit_here(&_order, ticket, __atomic_load_n(&_deferring, __ATOMIC_ACQUIRE), waits);
	}
}

static dispatch_queue_attr_t
hm_submission_attr(void)
{
	return hm_queue_qos ? dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0)
	    : DISPATCH_QUEUE_SERIAL;
}

/* Caller holds the queue lock. The copied block keeps the committed buffer and its ticket alive. */
- (void)hakiosDrain
{
	dispatch_block_t commit;

	while ((commit = (dispatch_block_t)arc_next_ready(&_order)) != NULL) {
		if (_deferred == NULL) {
			_deferred = dispatch_queue_create("org.arcturus.engine.deferred-commits", hm_submission_attr());
		}
		dispatch_async(_deferred, ^{
			commit();
			__atomic_sub_fetch(&_deferring, 1, __ATOMIC_ACQ_REL);
		});
		[commit release];
	}
}

- (void)hakiosWithdraw:(struct arc_ticket *)ticket
{
	@synchronized (self) {
		arc_withdraw(&_order, ticket);
		__atomic_sub_fetch(&_deferring, 1, __ATOMIC_ACQ_REL);
		[self hakiosDrain];
	}
}

- (void)hakiosReady:(struct arc_ticket *)ticket commit:(dispatch_block_t)commit
{
	@synchronized (self) {
		ticket->job = (void *)[commit copy];
		[self hakiosDrain];
	}
}

static char hm_delivery_key;
- (dispatch_queue_t)hakiosScheduleDelivery
{
	@synchronized (self) {
		if (_scheduleDelivery == NULL) {
			_scheduleDelivery = dispatch_queue_create("org.arcturus.engine.scheduled", hm_submission_attr());
			dispatch_queue_set_specific(_scheduleDelivery, &hm_delivery_key, self, NULL);
		}
		return _scheduleDelivery;
	}
}

@end

/* ============================================================================================================
 * The command buffer: arcturus-engine's, with Metal's handlers and slot bookkeeping around it
 * ============================================================================================================ */

/*
 * Small bytes for a stage -- -setVertexBytes:, -setFragmentBytes:, -setBytes:, the path renderer's cut rectangles -- in
 * arenas of HM_ARENA_BYTES that a command buffer takes from a pool and gives back when it is freed, its GPU work done.
 * Each had a buffer of its own before, made through the kernel at about a millisecond: once path_blit's rectangles came
 * this way that was 25 buffers a frame, and every draw of the home screen paid 70 us for them on average
 * (logs/063415-run.log: 520 to 546 buffers made in 2 s, 45 before).
 */
#define HM_ARENA_BYTES ARCTURUS_ENGINE_ARENA_BYTES
#define HM_ARENA_ALIGN 256          /* (as a constant buffer's binding wants it) */
#define HM_ARENA_POOL 64
static pthread_mutex_t hm_arena_lock = PTHREAD_MUTEX_INITIALIZER;
static NSMutableArray *hm_arena_pool;

/* an arena, retained: the pool's or a new one */
static ArcturusBuffer *
hm_arena_take(id<MTLDevice> device)
{
	ArcturusBuffer *arena = nil;

	pthread_mutex_lock(&hm_arena_lock);
	if ([hm_arena_pool count] != 0) {
		arena = [[hm_arena_pool lastObject] retain];
		[hm_arena_pool removeLastObject];
	}
	pthread_mutex_unlock(&hm_arena_lock);
	if (arena) return arena;
	arena = [device newBufferWithLength:HM_ARENA_BYTES options:0];
	if (hm_pass_merge) arcturus_engine_buffer_mark_arena([arena hakiosUploadSource]);
	return arena;
}

static void
hm_arenas_give(NSArray *arenas)
{
	pthread_mutex_lock(&hm_arena_lock);
	if (hm_arena_pool == nil) hm_arena_pool = [[NSMutableArray alloc] init];
	for (ArcturusBuffer *arena in arenas) {
		/* cb_free drained the recorder. Do not pool storage still referenced
		 * by an ICB or a quarantined command. The caller releases its array. */
		if (hm_cover && !arcturus_engine_buffer_scratch_alone([arena hakiosUploadSource])) continue;
		if ([hm_arena_pool count] < HM_ARENA_POOL) [hm_arena_pool addObject:arena];
	}
	pthread_mutex_unlock(&hm_arena_lock);
}

/*
 * metal_canary (a diagnostic: boot-arg metal_canary=1, or /private/var/tmp/arcturus-engine-canary present): every draw's
 * vertex and fragment buffers -- the first HM_CANARY_BYTES from where each is bound -- fingerprinted when the command
 * buffer is committed and again when the GPU is done with it, before its handlers run. Bytes that differ were written
 * while the GPU had them: a client reusing a buffer before its frame is done, or this plug-in handing memory on early.
 * (Metal lets a client fill a buffer after encoding a draw, up to the commit; after the commit it is a race.) Looked for
 * when an app's card in the close animation lost its lower part or one triangle of its quad (30.11).
 */
#define HM_CANARY_MAX 512
#define HM_CANARY_BYTES 256
struct hm_canary {
	id buffer;                      /* retained */
	uint64_t offset, hash;
	uint32_t length;
	uint8_t stage, index;
};

/* /private/var/tmp/arcturus-engine-statics-exclude: the static groups' blocks kept out of them (render.hpp's kStatics*) */
static unsigned
hm_statics_exclude(void)
{
	static uint32_t polls;
	static int v = 0;

	if ((__atomic_fetch_add(&polls, 1, __ATOMIC_RELAXED) & 127u) == 0) {
		FILE *f = fopen("/private/var/tmp/arcturus-engine-statics-exclude", "r");
		int n = 0;
		if (f != NULL) {
			if (fscanf(f, "%d", &n) != 1) n = 0;
			fclose(f);
		}
		if (n != v) hm_print("statics: blocks %d kept out of the static groups\n", n);
		__atomic_store_n(&v, n, __ATOMIC_RELAXED);
	}
	return (unsigned)__atomic_load_n(&v, __ATOMIC_RELAXED);
}

/* /private/var/tmp/arcturus-engine-statics: the static groups on (off by default: -[ArcturusCommandBuffer initWithHakiosQueue:]) */
static BOOL
hm_statics_on(void)
{
	static uint32_t polls;
	static BOOL file;

	if ((__atomic_fetch_add(&polls, 1, __ATOMIC_RELAXED) & 127u) == 0) {
		__atomic_store_n(&file, access("/private/var/tmp/arcturus-engine-statics", F_OK) == 0, __ATOMIC_RELAXED);
	}
	return __atomic_load_n(&file, __ATOMIC_RELAXED);
}

static BOOL
hm_canary_on(void)
{
	static int boot = -1;
	static uint32_t polls;
	static BOOL file;

	if (boot < 0) {
		char args[1024] = "";
		size_t size = sizeof(args) - 1;

		boot = sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 && strstr(args, "metal_canary=1") != NULL;
	}
	if (boot) return YES;
	if ((__atomic_fetch_add(&polls, 1, __ATOMIC_RELAXED) & 2047u) == 0) {
		__atomic_store_n(&file, access("/private/var/tmp/arcturus-engine-canary", F_OK) == 0, __ATOMIC_RELAXED);
	}
	return __atomic_load_n(&file, __ATOMIC_RELAXED);
}

static uint64_t
hm_canary_hash(const uint8_t *p, uint32_t n)
{
	uint64_t h = 1469598103934665603ull;

	for (uint32_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
	return h;
}

static unsigned hm_canary_checked, hm_canary_changed;
/*
 * ... and the exact question: when a command buffer is committed, for each range its draws bind, the last command
 * buffer that bound the same range -- has the GPU passed its submission? If not, the bytes the client has just
 * written for this one are bytes that one is still going to read: a reuse before the GPU is done, with no doubt about
 * late completion handlers (the fingerprint above can be fooled by those).
 */
#define HM_REUSE_SLOTS 8192
static struct { const void *buffer; uint64_t offset, hash; uint32_t fence; arcturus_engine_queue *queue; double at; } hm_reuse[HM_REUSE_SLOTS];
static pthread_mutex_t hm_reuse_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned hm_reuse_checked, hm_reuse_racing;

/*
 * (an A/B on the phone: /private/var/tmp/arcturus-engine-depth holding K, 1..8 -- a commit waits, 100 ms at most, until
 * at most K of this process's earlier command buffers are still on the GPU. CoreAnimation draws for a 120 Hz panel
 * while the GPU takes 20 ms and more for an animation's frames; whether it then writes per-draw constants the GPU has
 * not read yet is what this asks.)
 */
static unsigned
hm_depth_limit(void)
{
	static uint32_t polls;
	static unsigned k;

	if ((__atomic_fetch_add(&polls, 1, __ATOMIC_RELAXED) & 127u) == 0) {
		FILE *f = fopen("/private/var/tmp/arcturus-engine-depth", "r");
		unsigned v = 0;
		if (f != NULL) {
			if (fscanf(f, "%u", &v) != 1) v = 0;
			fclose(f);
		}
		__atomic_store_n(&k, v > 8 ? 8 : v, __ATOMIC_RELAXED);
	}
	return __atomic_load_n(&k, __ATOMIC_RELAXED);
}

static pthread_mutex_t hm_depth_lock = PTHREAD_MUTEX_INITIALIZER;
static id hm_depth_ring[9];
static unsigned hm_depth_at;
static unsigned hm_depth_waits;
static double hm_depth_waited;

/* (an A/B on the phone: /private/var/tmp/hakios-sched-old present -- -waitUntilScheduled and the scheduled handlers as
 * before 30.11, at once after the commit call, whether the commit has reached the kernel or not) */
static BOOL
hm_sched_old(void)
{
	static uint32_t polls;
	static BOOL file;

	if ((__atomic_fetch_add(&polls, 1, __ATOMIC_RELAXED) & 127u) == 0) {
		__atomic_store_n(&file, access("/private/var/tmp/hakios-sched-old", F_OK) == 0, __ATOMIC_RELAXED);
	}
	return __atomic_load_n(&file, __ATOMIC_RELAXED);
}
static uint64_t hm_commit_seq, hm_completed_max_seq;    /* (metal_canary) commits numbered; the highest whose completion has come */
static unsigned hm_completed_out_of_order;              /* completions that came after a later commit's */

@implementation ArcturusCommandBuffer

- (void)hakiosCanaryNote:(id)buffer offset:(uint64_t)offset stage:(unsigned)stage index:(unsigned)index
{
	const uint8_t *base = buffer != nil ? (const uint8_t *)[(id<MTLBuffer>)buffer contents] : NULL;
	const NSUInteger length = buffer != nil ? [(id<MTLBuffer>)buffer length] : 0;

	if (base == NULL || offset >= length) return;
	@synchronized (self) {
		if (_committed) return;
		for (unsigned k = _canaryCount > 8 ? _canaryCount - 8 : 0; k < _canaryCount; k++) {
			if (_canary[k].buffer == buffer && _canary[k].offset == offset) return;   /* (the same as a draw just before) */
		}
		if (_canary == NULL) _canary = calloc(HM_CANARY_MAX, sizeof(*_canary));
		if (_canary == NULL || _canaryCount >= HM_CANARY_MAX) return;
		struct hm_canary *c = &_canary[_canaryCount++];
		c->buffer = [buffer retain];
		c->offset = offset;
		c->length = (uint32_t)MIN((NSUInteger)HM_CANARY_BYTES, length - offset);
		c->stage = (uint8_t)stage, c->index = (uint8_t)index;
	}
}

/* at commit: the fingerprints */
- (void)hakiosCanaryCommit
{
	for (unsigned k = 0; k < _canaryCount; k++) {
		struct hm_canary *c = &_canary[k];
		c->hash = hm_canary_hash((const uint8_t *)[(id<MTLBuffer>)c->buffer contents] + c->offset, c->length);
	}
}

/* (metal_shots) whether this command buffer's draws are taken one by one, or its passes */
- (BOOL)hakiosShotDraws { return hm_shots == 2 && _shotCb >= hm_shot_from && _shotCb <= hm_shot_to; }

/* (metal_shots) a new shot of this command buffer, or NULL; ENCODER is its encoder's number, 0 for one not numbered yet */
- (struct hm_shot *)hakiosShot:(unsigned *)encoder
{
	struct hm_shot **grown, *s;

	if (*encoder == 0) *encoder = ++_shotEncoders;
	s = calloc(1, sizeof(*s));
	grown = s != NULL ? realloc(_shots, (_shotCount + 1) * sizeof(*_shots)) : NULL;
	if (grown == NULL) {
		free(s);
		return NULL;
	}
	_shots = grown;
	_shots[_shotCount++] = s;
	s->enc = *encoder;
	s->draw = ++_shotDraws;
	hm_shot_say(s, "shot cb=%u encoder=%u n=%u\n", _shotCb, s->enc, s->draw);
	return s;
}

- (void)hakiosShotsWrite
{
	for (unsigned k = 0; k < _shotCount; k++) hm_shot_write(_shots[k], _shotCb);
	free(_shots);
	_shots = NULL;
	_shotCount = 0;
}

/* at completion, before the handlers: the same bytes again */
- (void)hakiosCanaryCheck
{
	for (unsigned k = 0; k < _canaryCount; k++) {
		struct hm_canary *c = &_canary[k];
		const uint8_t *p = (const uint8_t *)[(id<MTLBuffer>)c->buffer contents] + c->offset;

		__atomic_add_fetch(&hm_canary_checked, 1, __ATOMIC_RELAXED);
		if (hm_canary_hash(p, c->length) != c->hash) {
			const unsigned n = __atomic_add_fetch(&hm_canary_changed, 1, __ATOMIC_RELAXED);
			if (n <= 40 || (n & (n - 1)) == 0) {
				NSString *bl = [(id<MTLBuffer>)c->buffer label], *cl = [self label];
				hm_print("canary: %s buffer %u's bytes %llu..+%u (%s, %lu bytes) changed while the GPU had them; command buffer "
					 "\"%s\" (commit %llu, %s, queue \"%s\"), %.1f ms after its commit; %u of %u checked so far\n",
					 c->stage ? "fragment" : "vertex", c->index,
					 c->offset, c->length, bl != nil ? [bl UTF8String] : "no label", (unsigned long)[(id<MTLBuffer>)c->buffer length],
					 cl != nil ? [cl UTF8String] : "", _commitSeq, _wasHeld ? "held" : "not held",
					 [_queue label] != nil ? [[_queue label] UTF8String] : "", (hm_now() - _committedAt) * 1000, n, hm_canary_checked);
			}
		}
	}
	for (unsigned k = 0; k < _canaryCount; k++) {
		[_canary[k].buffer release];
		_canary[k].buffer = nil;
	}
	_canaryCount = 0;
	{
		static double lastSaid;
		const double now = hm_now();
		if (now - lastSaid >= 5.0) {
			lastSaid = now;
			hm_print("canary: so far %u changed of %u checked; %u completions after a later commit's; depth limit %u, %u waits; "
				 "reuse before the GPU was done %u of %u\n", hm_canary_changed, hm_canary_checked, hm_completed_out_of_order,
				 hm_depth_limit(), hm_depth_waits, hm_reuse_racing, hm_reuse_checked);
		}
	}
}

/* LENGTH bytes copied into this buffer's arena: the arena, and where in it at *OFFSET; nil for more than an arena holds
 * (the caller makes a buffer of its own then) */
- (ArcturusBuffer *)hakiosArenaBytes:(const void *)bytes length:(NSUInteger)length offset:(NSUInteger *)offset
{
	const NSUInteger room = (length + HM_ARENA_ALIGN - 1) & ~(NSUInteger)(HM_ARENA_ALIGN - 1);
	ArcturusBuffer *arena;

	if (length == 0 || room > HM_ARENA_BYTES) return nil;
	@synchronized (self) {
		arena = [_arenas lastObject];
		if (arena == nil || _arenaUsed + room > HM_ARENA_BYTES) {
			arena = hm_arena_take([self device]);
			if (arena == nil) return nil;
			if (_arenas == nil) _arenas = [[NSMutableArray alloc] init];
			[_arenas addObject:arena];
			[arena release];
			_arenaUsed = 0;
		}
		*offset = _arenaUsed;
		_arenaUsed += room;
	}
	memcpy((uint8_t *)[arena contents] + *offset, bytes, length);
	return arena;
}

/* _MTLCommandBuffer declares conformance to nothing, and MPSCommandBufferImageCache tests conformsToProtocol: before it
 * asks the buffer anything else; a NO there ended mediaserverd 59 times. */
+ (void)load
{
	hm_adopt(self, @protocol(MTLCommandBuffer), "MTLCommandBuffer");
}

HM_REFUSES_OUT_LOUD

static BOOL
hm_touch_lat_on(void)
{
	static int on = -1;

	if (on < 0) {
		on = hm_boot_arg_set("touch_lat=1");
	}
	return on != 0;
}

/* (metal_recorder_turn) whether the recorder has its turn: by the clock of the kernel's tl: lines, the odd turns. Each
 * change is told, so that a log says which frames are which. */
static BOOL
hm_recorder_now(void)
{
	static uint64_t last;
	const uint64_t now = hm_now_us(), turn = now / hm_recorder_turn;

	if (__atomic_exchange_n(&last, turn, __ATOMIC_RELAXED) != turn) hm_print("recorder: turn on=%u at=%llu!\n", (unsigned)(turn & 1), (unsigned long long)now);
	return turn & 1;
}

- (instancetype)initWithHakiosQueue:(ArcturusCommandQueue *)queue
{
	if (hm_window_server()) {
		static __thread BOOL qosSet;
		if (!qosSet) {
			qosSet = YES;
			pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
		}
	}
	/* what IOGPUMetalCommandBuffer sends to super. THIS CALL BLOCKS when the queue's semaphore is empty, so by the
	 * time it returns a slot is held and owed (see -hakiosPaySlot) */
	self = [super initWithQueue:queue retainedReferences:YES synchronousDebugMode:NO];
	if (self == nil) {
		return nil;
	}
	_queue = [queue retain];
	_cb = arcturus_engine_cb_new([queue hakiosQueue]);
	if (hm_recorder_turn && _cb && !hm_recorder_now()) arcturus_engine_cb_keep_here(_cb);
	if (hm_sg && _cb) _sg = hm_sg_new();
	hm_shot_setup();
	if (hm_shots) _shotCb = __atomic_add_fetch(&hm_shot_cbs, 1, __ATOMIC_RELAXED);
	if (hm_fps_on() || hm_timeline_on() || hm_touch_lat_on()) {
		_createdAt = hm_now();
	}
	if (_cb != NULL) {
		arcturus_engine_cb_skip_refused(_cb, !hm_strict());
		arcturus_engine_cb_set_profile(_cb, hm_fps_on() || hm_cover_probe);
		if (hm_same_skip && !hm_same_arc) arcturus_engine_cb_set_same_limit(_cb, hm_same_skip, hm_same_us);
		if (hm_cover || hm_cover_probe) arcturus_engine_cb_set_cover(_cb, hm_cover_part ? 3 : hm_cover, hm_cover_probe);
		if (hm_cost_epoch && !hm_cover_probe) {
			unsigned window = hm_cost_window(hm_cost_epoch, hm_cost_next, hm_now_us());
			if (window && hm_same_probe) arcturus_engine_cb_set_same_probe(_cb, hm_same_probe, window);
			if (window && hm_pass_time) arcturus_engine_cb_set_pass_clock(_cb, hm_pass_time, window, hm_pass_parts);
			if (window && hm_glass && hm_input_probe) arcturus_engine_cb_set_input_probe(_cb, hm_glass, window);
			else if (window && hm_glass) arcturus_engine_cb_set_glass(_cb, hm_glass, window);
			if (window && hm_cost_next && hm_frame_map) arcturus_engine_cb_enable_window_cost(_cb, window);
			else if (window) arcturus_engine_cb_enable_submit_cost(_cb);
		}
		if (hm_passlog_active()) {
			if (hm_passlog.summary) arcturus_engine_cb_enable_job_log(_cb);
			else if (hm_passlog.cost) arcturus_engine_cb_enable_pass_cost_log(_cb, hm_passlog.width, hm_passlog.height);
			else if (hm_passlog.colour) arcturus_engine_cb_enable_colour_log(_cb, hm_passlog.width, hm_passlog.height);
			else arcturus_engine_cb_enable_pass_log(_cb, hm_passlog.width, hm_passlog.height);
		}
		if (hm_perfctr_on()) arcturus_engine_cb_set_perf_counters(_cb);
		/* The draw threshold selects passes only after GMEM has been enabled. */
		const BOOL gmem = hm_gmem_on() && hm_fb_path != HM_FB_SYSMEM;
		const unsigned minDraws = hm_fb_path == HM_FB_GMEM ? 0u : hm_gmem_draws();
		const BOOL binning = gmem && hm_binning_on();
		arcturus_engine_cb_set_gmem(_cb, gmem);
		if (hm_clear_around) arcturus_engine_cb_set_clear_around(_cb, 1);
		if (hm_small_tile) {
			arcturus_engine_cb_set_small_tile(_cb, 1);
			arcturus_engine_cb_set_small_tile_limits(_cb, hm_small_tile_max, hm_small_draw_max);
		}
		arcturus_engine_cb_set_gmem_min_draws(_cb, minDraws);
		if (hm_fetch_blend) arcturus_engine_cb_set_fetch_log(_cb);
		arcturus_engine_cb_set_gmem_max_tiles(_cb, hm_gmem_max_tiles());
		arcturus_engine_cb_set_gmem_binning(_cb, binning);
		if (hm_fps_on()) {
			static dispatch_once_t report;
			dispatch_once(&report, ^{
				hm_print("first command buffer: gmem=%d binning=%d min_draws=%u\n", (int)gmem, (int)binning, minDraws);
			});
		}
		if (hm_sync_prog() >= 0) {
			arcturus_engine_cb_set_sync_prog(_cb, hm_sync_prog());
		}
		arcturus_engine_cb_set_null_fs_textures(_cb, (hm_gmem_off() & 32) != 0);   /* 32: no texture reads, to time the shaders alone */
		/*
		 * The static groups (the core's appendGrouped: a draw's program-and-pass state set as one draw-state group,
		 * kept per pass) are off: on the phone's command processor they lose draws that the GPU model draws the same
		 * with them and without (render_test's static_groups_leave_each_draw_the_registers_it_has_without_them).
		 * In WidgetRenderer RenderBox's large text -- the weather widget's temperature and the lines under it -- was
		 * never drawn; in the window server the first application launched after a boot zoomed in as a white shape
		 * from the screen's corner or with a vertex at its middle (every first launch; launches after it, and the first
		 * after SpringBoard alone restarted, were whole). NoStatics (1 << 26) brought both back, every time.
		 * Ruled out on the phone (01.12): a found group's words differing from the draw's own (0 in 41802, kGmemVerifyStatics
		 * with the canary), registers in both a static group and another (0), the group set again before every draw
		 * (1 << 28), every other group set again after one (1 << 29), a new copy at every switch (1 << 30), and any
		 * one part of the static state kept out of it (arcturus-engine-statics-exclude: with every part out it draws, with
		 * any part in it does not). /private/var/tmp/arcturus-engine-statics turns them on again, to go on looking.
		 */
		const unsigned bits = hm_gmem_off() | (hm_statics_on() ? 0u : 1u << 26) | (hm_canary_on() ? 1u << 27 : 0u);
		arcturus_engine_cb_set_gmem_off(_cb, bits);
		if (hm_pass_merge) arcturus_engine_cb_set_pass_merge(_cb, 1);
		if (hm_merge_rename) arcturus_engine_cb_set_merge_rename(_cb, 1);
		if (hm_gmem_prefix) {
			const bool active = gmem && (bits & ~(1u << 26)) == (512u | 128u);
			static dispatch_once_t reportPrefix;
			dispatch_once(&reportPrefix, ^{
				hm_print("frP: order startup active=%u off=%#x\n", (unsigned)active, bits);
			});
			if (active) arcturus_engine_cb_set_gmem_prefix(_cb, 1);
		}
		if (hm_gmem_split || hm_gmem_split30) {
			const bool active = !hm_pass_merge && bits == 0x04000200u &&
			    hm_gmem_heavy_armed(getprogname(), gmem, hm_fb_path == HM_FB_AUTO, bits);
			static dispatch_once_t reportSplit;
			dispatch_once(&reportSplit, ^{
				hm_print("frP: split%s startup active=%u native=%u off=%#x merge=%u\n", hm_gmem_split30 ? "30" : "",
				    (unsigned)active, (unsigned)hm_gmem_native, bits, (unsigned)hm_pass_merge);
			});
			if (active && hm_gmem_split30) arcturus_engine_cb_set_gmem_split30(_cb, 1);
			else if (active) arcturus_engine_cb_set_gmem_split(_cb, 1);
		}
		if (hm_gmem_grid || hm_gmem_scroll || hm_gmem_single) {
			const bool active = hm_gmem_heavy_armed(getprogname(), gmem, hm_fb_path == HM_FB_AUTO, bits);
			static dispatch_once_t reportGrid;
			dispatch_once(&reportGrid, ^{
				hm_print("%s: startup active=%u native=%u\n", hm_gmem_single ? "frP: single" : hm_gmem_scroll ? "gmem-scroll" : "gmem-grid",
				    (unsigned)active, (unsigned)hm_gmem_native);
			});
			if (active && hm_gmem_single) arcturus_engine_cb_set_gmem_single(_cb, 1);
			if (active && hm_gmem_grid) arcturus_engine_cb_set_gmem_grid(_cb, 1);
			if (active && hm_gmem_scroll) arcturus_engine_cb_set_gmem_scroll(_cb, 1);
		}
		if (hm_gmem_heavy || hm_gmem_native) {
			const bool active = hm_gmem_route_armed(getprogname(), gmem, hm_fb_path == HM_FB_AUTO, bits);
			static dispatch_once_t reportHeavy;
			dispatch_once(&reportHeavy, ^{
				hm_print("gmem-heavy: startup active=%u gmem=%u auto=%u off=%#x canary=%u native=%u\n",
				    (unsigned)active, (unsigned)gmem, (unsigned)(hm_fb_path == HM_FB_AUTO), bits, (bits >> 27) & 1u, (unsigned)hm_gmem_native);
			});
			if (active && hm_gmem_native) arcturus_engine_cb_set_gmem_native(_cb, 1);
			else if (active) arcturus_engine_cb_set_gmem_heavy(_cb, 1);
		}
		arcturus_engine_cb_set_statics_exclude(_cb, hm_statics_exclude());
		arcturus_engine_cb_set_gmem_tuned(_cb, hm_fb_path != HM_FB_GMEM && (hm_gmem_off() & 8) == 0);   /* metal_gmem_off's 8: GMEM wherever a pass can have it */
		arcturus_engine_cb_set_profile_draws(_cb, hm_fps_draws());
	}
	_owesSlot = YES;
	return self;
}

/*
 * Give the queue's slot back, exactly once: at completion, which is when Metal's own drivers give it back, or at
 * -dealloc for a buffer that was never committed. Apple's own "this buffer still owes a signal" flag is cleared at the
 * same time, so that its bookkeeping and this one cannot disagree about a debt that has been settled.
 */
- (void)hakiosPaySlot
{
	static Ivar flag;
	static BOOL looked;
	dispatch_semaphore_t semaphore;

	if (!_owesSlot) {
		return;
	}
	_owesSlot = NO;
	if (!looked) {
		looked = YES;
		flag = hm_ivar("_MTLCommandBuffer", "_needsCommandBufferSemaphoreSignal");
	}
	if (flag != NULL) {
		*(unsigned char *)((char *)self + ivar_getOffset(flag)) = 0;
	}
	semaphore = hm_queue_semaphore(_queue);
	if (semaphore != nil) {
		dispatch_semaphore_signal(semaphore);
	}
}

- (void)dealloc
{
	if (_enqueued && !_committed) [_queue hakiosWithdraw:&_ticket];
	if (_scheduledGroup != NULL) dispatch_release(_scheduledGroup);
	[self hakiosPaySlot];
	if (_cb != NULL) {
		arcturus_engine_cb_free(_cb);   /* one in flight is waited for inside; one completed is not */
	}
	for (unsigned k = 0; k < _canaryCount; k++) [_canary[k].buffer release];
	free(_canary);
	/* (its GPU work is over now: the arenas may be written again) */
	if (_arenas != nil) hm_arenas_give(_arenas);
	[_arenas release];
	[_scheduled release];
	[_completed release];
	[_signals release];
	[_turned release];
	[_waits release];
	if (_sent != NULL) {
		dispatch_release(_sent);
	}
	[_error release];
	[_queue release];
	[super dealloc];
}

/* Only the IMX582 worker requests these stamps. Without a validated
 * pair the public Metal times bound the work on the host instead. */
- (void)hakiosCameraBeginTiming
{
	if (hm_cam_raw && _cb && !_committed) arcturus_engine_cb_set_profile(_cb, 1);
}
- (BOOL)hakiosCameraDispatchMS:(double *)ms fence:(uint32_t *)fence
{
	if (!hm_cam_raw || !_cb || !ms || !fence) return NO;
	*fence = arcturus_engine_cb_fence(_cb);
	if (!arcturus_engine_cb_device_times(_cb).sampled) return NO;
	/* The raw dispatch interval is independent of projection onto uptime
	 * and any clipping of GPUStartTime at kernelEndTime. */
	unsigned kind = 0;
	double us = 0;
	if (arcturus_engine_cb_pass_time(_cb, 0, &kind, NULL, NULL, NULL, &us) != 1 || kind != 3 || !(us > 0))
		return NO;
	*ms = us / 1000;
	return YES;
}

/* An ordinary command may complete after omitting refused work. The
 * camera must decide before commit whether it needs its CPU path. */
- (BOOL)hakiosCameraDispatchReady
{
	if (!hm_cam_raw || !_cb) return NO;
	unsigned dispatched = 0;
	arcturus_engine_cb_counts(_cb, NULL, NULL, &dispatched, NULL, NULL);
	return dispatched == 1 && !arcturus_engine_cb_skipped(_cb, NULL) && !*arcturus_engine_cb_error(_cb);
}

- (arcturus_engine_cb *)hakiosCommandBuffer { return _cb; }

- (id)device               { return [_queue device]; }
- (id)commandQueue         { return _queue; }
- (BOOL)retainedReferences { return YES; }
- (MTLCommandBufferErrorOption)errorOptions { return MTLCommandBufferErrorOptionNone; }

/* Metal's own numbers, which arcturus_engine_status copies: not enqueued 0, enqueued 1, committed 2, scheduled 3,
 * completed 4, error 5 */
- (MTLCommandBufferStatus)status
{
	MTLCommandBufferStatus status = (MTLCommandBufferStatus)arcturus_engine_cb_status(_cb);
	if (status != MTLCommandBufferStatusNotEnqueued) return status;
	@synchronized (self) {
		if (_committed) return MTLCommandBufferStatusCommitted;
		return _enqueued ? MTLCommandBufferStatusEnqueued : status;
	}
}

/* The status and the sentence are read before the lock is taken: with deferred recording they wait for the commit
 * still queued on the recording thread, and a commit that fails there completes the buffer on that thread, where
 * hakiosCompletedNow asks for this error -- under the lock, which this thread would be holding while it waited. */
- (NSError *)error
{
	NSString *why = nil;
	BOOL failed = arcturus_engine_cb_status(_cb) == ARCTURUS_ENGINE_ERROR;

	if (failed) {
		why = [NSString stringWithUTF8String:arcturus_engine_cb_error(_cb)];
	}
	@synchronized (self) {
		if (_error == nil && failed) {
			MTLCommandBufferError code = arcturus_engine_cb_fence_timed_out(_cb) ? MTLCommandBufferErrorTimeout : MTLCommandBufferErrorInternal;
			_error = [[NSError errorWithDomain:MTLCommandBufferErrorDomain code:code
						  userInfo:@{ NSLocalizedDescriptionKey: why != nil ? why : @"(no reason recorded)" }] retain];
		}
		return _error;
	}
}

/* no logs: the kernels this plug-in runs have no logging to collect; said once rather than answered nil quietly */
- (id)logs
{
	HM_ONCE("a command buffer's logs were asked for; there is no shader logging here, and nil is answered\n");
	return nil;
}

/* Kernel times bracket submit. With metal_fps, the queue maps the command processor's
 * interval to host uptime. Without a valid counter pair, use ordered host bounds. */
- (double)hakiosCreatedAt         { return _createdAt; }
- (double)hakiosCommittedAt       { return _committedAt; }
- (CFTimeInterval)kernelStartTime { return (double)arcturus_engine_cb_host_times(_cb).submit / 1e9; }
- (CFTimeInterval)kernelEndTime   { return (double)arcturus_engine_cb_host_times(_cb).accepted / 1e9; }
- (CFTimeInterval)GPUStartTime
{
	struct arcturus_engine_device_times t = arcturus_engine_cb_device_times(_cb);
	if (t.sampled && hm_fps_on()) {
		HM_ONCE("GPU time: command processor counter, 19.2 MHz\n");
	}
	return (double)t.start / 1e9;
}
- (NSString *)arcturusPerf
{
	char line[1024];

	return arcturus_engine_cb_perf_counters(_cb, line, sizeof(line)) > 0 ? @(line) : nil;
}
/* ArcFetch owns both arms and calls this before any encoder. */
- (BOOL)arcturusSameEnabled:(BOOL)enabled
{
	if (!hm_same_arc || !_cb || _committed) return NO;
	arcturus_engine_cb_skip_refused(_cb, 0);
	arcturus_engine_cb_set_same_limit(_cb, enabled ? 1 : 0, hm_same_us);
	return YES;
}
- (BOOL)arcturusSameStats:(uint64_t *)out
{
	return hm_same_arc && arcturus_engine_cb_same_stats(_cb, out);
}
- (unsigned)arcturusSameHits
{
	return hm_same_arc ? arcturus_engine_cb_same_hits(_cb) : 0;
}
/* Explicitly scoped to the ArcFetch pixel check, before any commands. */
- (BOOL)arcturusSplitTrial:(BOOL)enable
{
	if (hm_pass_merge) {
		hm_print("split trial refused: pass merging owns the open pass, set metal_merge=0\n");
		return NO;
	}
	if (!hm_split_probe || !_cb || hm_fb_path != HM_FB_AUTO) return NO;
	arcturus_engine_cb_skip_refused(_cb, 0);
	if (hm_split_probe == 30) arcturus_engine_cb_set_gmem_split30(_cb, enable);
	else arcturus_engine_cb_set_gmem_split(_cb, enable);
	return YES;
}
- (BOOL)arcturusSplitResult:(struct arcturus_split_result *)out
{
	return hm_split_probe && arcturus_engine_cb_split_result(_cb, out);
}
/* (a completed buffer's passes that joined one left open before them: validation/arc-fetch) */
- (BOOL)arcturusMergeForcedGMEM { return hm_fb_path == HM_FB_GMEM; }
- (NSUInteger)arcturusMergedPasses { return arcturus_engine_cb_merged_passes(_cb); }
- (NSUInteger)arcturusSmallBlocks { return _cb ? arcturus_engine_cb_small_blocks(_cb) : 0; }
- (unsigned long long)arcturusClearAroundPasses { return _cb ? arcturus_engine_cb_clear_around(_cb).accepted : 0; }
- (unsigned long long)arcturusClearAroundPixels { return _cb ? arcturus_engine_cb_clear_around(_cb).cleared : 0; }
- (NSUInteger)arcturusSmallTiles { return _cb ? arcturus_engine_cb_small_tiles(_cb) : 0; }
- (NSUInteger)arcturusSmallClears
{
	unsigned alone = 0, heads = 0;
	if (hm_small_clear && _cb) arcturus_engine_cb_small_clear(_cb, &alone, &heads);
	return (NSUInteger)alone + heads;
}
- (CFTimeInterval)GPUEndTime      { return (double)arcturus_engine_cb_device_times(_cb).end / 1e9; }

/* --- the encoders --- */

- (id)computeCommandEncoder
{
	return [[[ArcturusComputeCommandEncoder alloc] initWithHakiosCommandBuffer:self] autorelease];
}

/* serial and concurrent dispatch are the same thing on one ring that runs a buffer's commands in order */
- (id)computeCommandEncoderWithDispatchType:(MTLDispatchType)type
{
	(void)type;
	return [self computeCommandEncoder];
}

- (id)computeCommandEncoderWithDescriptor:(MTLComputePassDescriptor *)descriptor
{
	(void)descriptor;   /* its sample buffer attachments name counters this GPU does not publish */
	return [self computeCommandEncoder];
}

- (id)blitCommandEncoder
{
	return [[[ArcturusBlitCommandEncoder alloc] initWithHakiosCommandBuffer:self] autorelease];
}

- (id)blitCommandEncoderWithDescriptor:(MTLBlitPassDescriptor *)descriptor
{
	(void)descriptor;
	return [self blitCommandEncoder];
}

/*
 * The pass descriptor, read in full and once: colour attachment 0 (texture, load action, store action, clear colour)
 * becomes arcturus-engine's render pass, and everything else the descriptor can carry is either harmless here or refused by
 * name. Metal reads none of it on this road (IOGPUMetalRenderCommandEncoder's init drops the descriptor), and the one
 * place Metal does look is -[MTLRenderPassColorAttachmentDescriptorInternal setTexture:], which asserts conformance to
 * MTLTextureImplementation -- declared by ArcturusTexture at +load for exactly this. NO: *why says what, and the pass
 * is not begun.
 */

static BOOL
hm_resolves_depth(MTLStoreAction a)
{
	return a == MTLStoreActionMultisampleResolve || a == MTLStoreActionStoreAndMultisampleResolve;
}

static BOOL
hm_needs_depth_resolve(MTLRenderPassDepthAttachmentDescriptor *a)
{
	return hm_resolves_depth([a storeAction]) || ([a storeAction] == MTLStoreActionUnknown && [a resolveTexture] != nil);
}

/* Keep a backed depth image through the last draw. Its Store also rules out a
 * GMEM pass that can discard the samples before the separate resolve. */
static BOOL
hm_check_depth_resolve(MTLRenderPassDescriptor *d, id device, char *why, size_t size)
{
	MTLRenderPassDepthAttachmentDescriptor *a = [d depthAttachment];
	id<MTLTexture> from = [a texture], to = [a resolveTexture];

	if (!hm_apple3_enabled()) {
		snprintf(why, size, "depth resolve is disabled");
		return NO;
	}
	if (![from isKindOfClass:[ArcturusTexture class]] || ![to isKindOfClass:[ArcturusTexture class]] ||
	    [from device] != device || [to device] != device || [(ArcturusTexture *)to hakiosMemoryless] ||
	    ([from pixelFormat] != MTLPixelFormatDepth32Float && [from pixelFormat] != MTLPixelFormatDepth32Float_Stencil8) ||
	    [to pixelFormat] != [from pixelFormat] || hm_resolves_depth([[d stencilAttachment] storeAction]) ||
	    [from textureType] != MTLTextureType2DMultisample || [to textureType] != MTLTextureType2D ||
	    ([from sampleCount] != 2 && [from sampleCount] != 4) || [to sampleCount] != 1 || [from mipmapLevelCount] != 1 ||
	    !hm_depth_transient_action([(ArcturusTexture *)from hakiosMemoryless], [a loadAction], [a storeAction]) ||
	    !([from usage] & MTLTextureUsageRenderTarget) || !([to usage] & MTLTextureUsageRenderTarget) ||
	    !hm_depth_target_level([from width], [from height], [to width], [to height], [to mipmapLevelCount], [a resolveLevel]) ||
	    ([d renderTargetWidth] && [d renderTargetWidth] != [from width]) || ([d renderTargetHeight] && [d renderTargetHeight] != [from height]) ||
	    [a level] || [a slice] || [a depthPlane] || [a resolveSlice] || [a resolveDepthPlane] ||
	    !hm_depth_resolve_filter([from pixelFormat], [a depthResolveFilter]) || [a storeActionOptions] || [d getSamplePositions:NULL count:0]) {
		snprintf(why, size, "depth resolve needs a matching backed D32F or D32F_S8 destination level, 2x or 4x to 1x, standard positions, Sample0 or D32F Min/Max");
		return NO;
	}
	return YES;
}

/* An Unknown store can be cancelled by Store or DontCare. Keep the pass in
 * sysmem in all cases because a late change can follow any number of draws. */
static BOOL
hm_set_depth_resolve(arcturus_engine_cb *cb, MTLRenderPassDepthAttachmentDescriptor *a, MTLStoreAction action)
{
	if (!a && !hm_resolves_depth(action)) return NO;
	if (!a || !hm_depth_transient_action([(ArcturusTexture *)[a texture] hakiosMemoryless], [a loadAction], action) ||
	    !(hm_resolves_depth(action) || action == MTLStoreActionDontCare || action == MTLStoreActionStore))
		arcturus_engine_cb_fail(cb, "invalid depth resolve action or no validated resolve target");
	else
		[a setStoreAction:action];
	return YES;
}

static void
hm_end_depth_resolve(arcturus_engine_cb *cb, MTLRenderPassDepthAttachmentDescriptor *a)
{
	if (!a || arcturus_engine_cb_error(cb)[0]) return;
	if ([a storeAction] == MTLStoreActionUnknown) {
		arcturus_engine_cb_fail(cb, "depth resolve store action left undecided");
		return;
	}
	if (!hm_resolves_depth([a storeAction])) return;
	arcturus_engine_texture *from = [(ArcturusTexture *)[a texture] hakiosTexture];
	arcturus_engine_texture *to = [(ArcturusTexture *)[a resolveTexture] hakiosTexture];
	const MTLMultisampleDepthResolveFilter filter = [a depthResolveFilter];
	const BOOL combined = [[a texture] pixelFormat] == MTLPixelFormatDepth32Float_Stencil8;
	if (!hm_depth_resolve_filter([[a texture] pixelFormat], filter)) {
		arcturus_engine_cb_fail(cb, "invalid depth resolve filter");
		return;
	}
	int result = arcturus_engine_cb_resolve_depth_level(cb, from, to, (unsigned)filter, (unsigned)[a resolveLevel]);
	if (result != 0) {
		arcturus_engine_cb_fail(cb, arcturus_engine_error());
		return;
	}
	static dispatch_once_t first[2][2][3];
	const unsigned samples = (unsigned)[[a texture] sampleCount];
	dispatch_once(&first[combined][samples == 4][filter], ^{
		const char *name = filter == MTLMultisampleDepthResolveFilterMin ? "Min" :
		                   filter == MTLMultisampleDepthResolveFilterMax ? "Max" : "Sample0";
		hm_print("encoded depth resolve %s %ux to 1x %s\n", combined ? "D32F_S8" : "D32F", samples, name);
	});
}

/* A colour attachment's store action as the core takes it, and its resolve: a texture of one sample, the attachment's
 * size. MultisampleResolve (2) and StoreAndMultisampleResolve (3) are the core's (the pass's RESOLVE[i]): in tiles the
 * store averages the bin's samples into the resolveTexture and keeps the samples only for 3 -- Maps' 4x pass never
 * writes its 23 MB of samples -- and in sysmem the 2D engine resolves after the pass. Unknown (4) with a resolveTexture
 * is a Store, and the resolve the plug-in's copy at -endEncoding, until -setColorStoreAction: decides. */
static BOOL
hm_store_of(MTLRenderPassColorAttachmentDescriptor *c, NSUInteger i, unsigned *store, char *why, size_t size, struct arcturus_engine_render_pass *pass)
{
	MTLStoreAction a = [c storeAction];
	id<MTLTexture> r = [c resolveTexture], t = [c texture];
	BOOL resolves = a == MTLStoreActionMultisampleResolve || a == MTLStoreActionStoreAndMultisampleResolve;

	if (r != nil || resolves) {
		if (r == nil || ![r isKindOfClass:[ArcturusTexture class]] || [r sampleCount] != 1 || [t sampleCount] < 2 ||
		    [c resolveSlice] != 0 || [c resolveDepthPlane] != 0 || [r width] != [t width] || [r height] != [t height]) {
			snprintf(why, size, "colour attachment %lu asks for a resolve (store action %lu) %s; a multisample attachment resolved into a "
				 "texture of this device of one sample, its size, one slice, is what is served", (unsigned long)i, (unsigned long)a,
				 r == nil ? "with no resolveTexture" : "of an attachment or into a texture that does not fit");
			return NO;
		}
	}
	*store = a == MTLStoreActionStoreAndMultisampleResolve || a == MTLStoreActionUnknown ? (unsigned)MTLStoreActionStore
		 : a == MTLStoreActionMultisampleResolve ? (unsigned)MTLStoreActionDontCare : (unsigned)a;
	if (resolves && (hm_gmem_off() & 0x20000) == 0) {   /* (metal_gmem_off's 0x20000: resolved by the plug-in's copy, as before) */
		pass->resolve[i] = [(ArcturusTexture *)r hakiosTexture];
		pass->resolve_level[i] = (unsigned)[c resolveLevel];
	} else if (resolves) {
		*store = (unsigned)MTLStoreActionStore;
	}
	return YES;
}

/* Diagnostic only. Limit the experiment to the pair of extra targets made
 * by the icon renderer. Change the private pass copy before deciding which
 * clears to issue. Leave explicit loads and the caller's descriptors alone. */
static unsigned
hm_zero_discarded_aux(struct arcturus_engine_render_pass *pass)
{
	unsigned mask = 0;

	if (!pass->color0 || !pass->more[0].texture || !pass->more[1].texture ||
	    arcturus_engine_texture_format(pass->more[0].texture) != MTLPixelFormatRG32Float ||
	    arcturus_engine_texture_format(pass->more[1].texture) != MTLPixelFormatRGBA16Float) {
		return 0;
	}
	for (unsigned i = 0; i < 2; i++) {
		struct arcturus_engine_color_attachment *a = &pass->more[i];
		if (a->load_action == MTLLoadActionDontCare) {
			a->load_action = MTLLoadActionClear;
			memset(a->clear_color, 0, sizeof(a->clear_color));
			mask |= 1u << (i + 1);
		}
	}
	return mask;
}

static BOOL
hm_read_render_pass(MTLRenderPassDescriptor *d, id device, struct arcturus_engine_render_pass *pass, ArcturusTexture **texture, char *why, size_t size)
{
	MTLRenderPassColorAttachmentDescriptor *c0;
	id t0, depth, stencil;
	MTLClearColor clear;

	memset(pass, 0, sizeof(*pass));
	*texture = nil;
	if (d == nil || ![d isKindOfClass:[MTLRenderPassDescriptor class]]) {
		snprintf(why, size, "the pass descriptor is %s, not an MTLRenderPassDescriptor", d != nil ? class_getName(object_getClass(d)) : "nil");
		return NO;
	}
	if (hm_needs_depth_resolve([d depthAttachment])) {
		if (!hm_check_depth_resolve(d, device, why, size)) return NO;
		pass->depth_resolve = 1;
	}
	c0 = [[d colorAttachments] objectAtIndexedSubscript:0];
	t0 = c0 != nil ? [c0 texture] : nil;   /* nil: a pass of depth alone, or one whose first target is a later index */
	/* the targets past 0, read as attachment 0 is (arcturus-engine draws into the ones the function writes and clears the
	 * ones that ask for a Clear; the ones it does not write it leaves as they are) */
	for (NSUInteger i = 1; i < 8; i++) {
		MTLRenderPassColorAttachmentDescriptor *c = [[d colorAttachments] objectAtIndexedSubscript:i];
		id t = c != nil ? [c texture] : nil;

		if (t == nil) {
			continue;
		}
		if (![t isKindOfClass:[ArcturusTexture class]] || ([t usage] & MTLTextureUsageRenderTarget) == 0) {
			snprintf(why, size, "colour attachment %lu is a %s%s", (unsigned long)i, class_getName(object_getClass(t)),
				 [t isKindOfClass:[ArcturusTexture class]] ? " made without MTLTextureUsageRenderTarget" : ", not a texture of this device");
			return NO;
		}
		/* (a 2D array's layer or a cube's face is its slice, a 3D texture's plane its depth plane: arcturus-engine draws
		 * into that one, and refuses one past the texture's) */
		{
			MTLClearColor cc = [c clearColor];
			struct arcturus_engine_color_attachment *m = &pass->more[i - 1];
			unsigned store;

			if (!hm_store_of(c, i, &store, why, size, pass)) {
				return NO;
			}
			/* A memoryless texture is not kept past its pass, whatever the store action says: in GMEM it is not
			 * stored. CoreAnimation's main pass has two (RGBA16Float and its path mask, R32Float) and stores both,
			 * 12 bytes a pixel, 18 MB a frame out of the tiles for nothing */
			if ([(ArcturusTexture *)t hakiosMemoryless] && store != 0 && (hm_gmem_off() & 4096) == 0) {   /* (4096: stored) */
				HM_ONCE("a memoryless colour attachment asked to be stored: not stored, as ArcturusEngine keeps nothing of one past its pass\n");
				store = 0;
			}
			m->texture = [(ArcturusTexture *)t hakiosTexture];
			m->level = (unsigned)[c level];
			m->slice = (unsigned)([t textureType] == MTLTextureType3D ? [c depthPlane] : [c slice]);
			m->load_action = (unsigned)[c loadAction];
			m->store_action = store;
			m->clear_color[0] = cc.red;
			m->clear_color[1] = cc.green;
			m->clear_color[2] = cc.blue;
			m->clear_color[3] = cc.alpha;
		}
	}
	if (t0 != nil && ![t0 isKindOfClass:[ArcturusTexture class]]) {
		snprintf(why, size, "the texture of colour attachment 0 is a %s, not a texture of this device", class_getName(object_getClass(t0)));
		return NO;
	}
	if (t0 != nil && ([t0 usage] & MTLTextureUsageRenderTarget) == 0) {
		snprintf(why, size, "the texture of colour attachment 0 was made with usage %#lx, without MTLTextureUsageRenderTarget (4); a "
			 "draw into it is refused", (unsigned long)[t0 usage]);
		return NO;
	}
	/* (colour attachment 0's slice or depth plane as the others', below) */
	if (t0 != nil && !hm_store_of(c0, 0, &pass->store_action, why, size, pass)) {
		return NO;
	}
	if ([c0 storeAction] == MTLStoreActionCustomSampleDepthStore) {
		snprintf(why, size, "colour attachment 0 has store action CustomSampleDepthStore (5), a depth store action, on a colour attachment");
		return NO;
	}
	if ([c0 storeActionOptions] != MTLStoreActionOptionNone) {
		HM_ONCE("a colour attachment carries store action options %#lx (custom sample positions); one sample here, nothing to position\n",
			(unsigned long)[c0 storeActionOptions]);
	}
	depth = [[d depthAttachment] texture];
	stencil = [[d stencilAttachment] texture];
	if (depth != nil && (![depth isKindOfClass:[ArcturusTexture class]] || [depth pixelFormat] == MTLPixelFormatStencil8)) {
		snprintf(why, size, "the depth attachment is not a depth texture of this device");
		return NO;
	}
	if (stencil != nil) {
		MTLRenderPassStencilAttachmentDescriptor *sa = [d stencilAttachment];
		const BOOL ours = [stencil isKindOfClass:[ArcturusTexture class]];
		const BOOL combined = ours && stencil == depth && [stencil pixelFormat] == MTLPixelFormatDepth32Float_Stencil8;
		const BOOL separate = ours && [stencil pixelFormat] == MTLPixelFormatStencil8 &&
			(depth == nil || [depth pixelFormat] == MTLPixelFormatDepth32Float);
		if ((!combined && !separate) || [sa level] || [sa slice] || [sa depthPlane] || [sa resolveTexture] != nil) {
			snprintf(why, size, "stencil needs the shared D32S8 texture or Stencil8 alone or beside Depth32Float, "
				 "at level and slice zero without a stencil resolve");
			return NO;
		}
	}
	if ([d visibilityResultBuffer] != nil) {
		/* occlusion queries: each draw's -setVisibilityResultMode:offset: counts into it (arcturus-engine's draw) */
		if (![[d visibilityResultBuffer] isKindOfClass:[ArcturusBuffer class]]) {
			snprintf(why, size, "the visibility result buffer is a %s, not a buffer of this device",
				 class_getName(object_getClass([d visibilityResultBuffer])));
			return NO;
		}
		pass->visibility = [(ArcturusBuffer *)[d visibilityResultBuffer] hakiosBuffer];
	}
	if ([d renderTargetArrayLength] > 1) {
		snprintf(why, size, "renderTargetArrayLength %lu (layered rendering); one layer is served", (unsigned long)[d renderTargetArrayLength]);
		return NO;
	}
	if ([d defaultRasterSampleCount] > 1) {
		snprintf(why, size, "defaultRasterSampleCount %lu; one sample is served", (unsigned long)[d defaultRasterSampleCount]);
		return NO;
	}
	if ([d rasterizationRateMap] != nil) {
		snprintf(why, size, "a rasterization rate map is set (variable rate shading); not served");
		return NO;
	}
	if ([d imageblockSampleLength] != 0 || [d threadgroupMemoryLength] != 0 || [d tileWidth] != 0 || [d tileHeight] != 0) {
		HM_ONCE("a render pass asks for tile shading state (imageblock %lu bytes, threadgroup memory %lu, tile %lux%lu); this GPU has no "
			"tile memory and no tile pipeline can be made, so the numbers decide nothing\n", (unsigned long)[d imageblockSampleLength],
			(unsigned long)[d threadgroupMemoryLength], (unsigned long)[d tileWidth], (unsigned long)[d tileHeight]);
	}
	/* Unknown (4) is Metal's "decided later by -setColorStoreAction:"; until then it is a store, which is what sysmem does
	 * anyway: the RB writes the memory as it draws, there is no tile to store from */
	if (t0 == nil && depth == nil && stencil == nil && pass->more[0].texture == NULL && pass->more[1].texture == NULL && pass->more[2].texture == NULL &&
	    pass->more[3].texture == NULL && pass->more[4].texture == NULL && pass->more[5].texture == NULL && pass->more[6].texture == NULL) {
		snprintf(why, size, "the pass has no attachment at all (no colour texture, no depth); nothing to draw into");
		return NO;
	}
	pass->color0 = t0 != nil ? [(ArcturusTexture *)t0 hakiosTexture] : NULL;
	pass->color0_level = (unsigned)[c0 level];   /* the core refuses a level past the texture's, with the numbers */
	pass->color0_slice = t0 != nil ? (unsigned)([t0 textureType] == MTLTextureType3D ? [c0 depthPlane] : [c0 slice]) : 0;
	/* (with no texture at 0 its actions say nothing; a Load spends no Clear on an attachment that is not there) */
	pass->load_action = t0 != nil ? (unsigned)[c0 loadAction] : (unsigned)MTLLoadActionLoad;
	if (t0 != nil && hm_timeline_on() && [t0 width] >= 1000 && [t0 height] >= 2000) {
		static unsigned seen[3], told, formats[8][2];
		if (pass->load_action < 3) seen[pass->load_action]++;
		for (unsigned f = 0; f < 8; f++) {
			if (formats[f][0] == (unsigned)[t0 pixelFormat] || formats[f][1] == 0) {
				formats[f][0] = (unsigned)[t0 pixelFormat];
				formats[f][1]++;
				break;
			}
		}
		static unsigned acts[3][2];
		if (pass->more[0].texture != NULL && pass->more[0].load_action < 3) acts[pass->more[0].load_action][pass->more[0].store_action ? 1 : 0]++;
		if (told % 200 == 199) {
			hm_print("timeline: attachment 1's load/store: dontcare %u/%u, load %u/%u, clear %u/%u (not stored/stored)\n", acts[0][0], acts[0][1], acts[1][0],
				 acts[1][1], acts[2][0], acts[2][1]);
		}
		static unsigned more[4];
		unsigned extra = 0;
		for (unsigned i = 0; i < 7; i++) extra += pass->more[i].texture != NULL;
		more[extra < 3 ? extra : 3]++;
		if (told % 200 == 199) hm_print("timeline: full-screen passes with 0, 1, 2, 3+ more colour attachments: %u %u %u %u\n", more[0], more[1], more[2], more[3]);
		if (++told % 200 == 0) {
			hm_print("timeline: full-screen passes by load action: dontcare %u load %u clear %u; by format: %u x%u, %u x%u, %u x%u, %u x%u\n", seen[0], seen[1],
				 seen[2], formats[0][0], formats[0][1], formats[1][0], formats[1][1], formats[2][0], formats[2][1], formats[3][0], formats[3][1]);
		}
	}
	/* (pass->store_action is hm_store_of's, read above with the resolve) */
	clear = [c0 clearColor];
	pass->clear_color[0] = clear.red;
	pass->clear_color[1] = clear.green;
	pass->clear_color[2] = clear.blue;
	pass->clear_color[3] = clear.alpha;
	if (hm_aux_zero) {
		static unsigned count;
		unsigned mask = hm_zero_discarded_aux(pass);
		if (mask) {
			unsigned n = __atomic_add_fetch(&count, 1u, __ATOMIC_RELAXED);
			if (n <= 4 || (n & (n - 1)) == 0)
				hm_print("metal-aux: pass %u changed mask=%x\n", n, mask);
		}
	}
	if (depth != nil) {
		/* the depth attachment: Metal's actions passed through (Unknown, 4, is a store until -setDepthStoreAction: says
		 * otherwise, as for colour), the clear depth read only for a Clear; arcturus-engine judges the format and size */
		MTLRenderPassDepthAttachmentDescriptor *da = [d depthAttachment];

		pass->depth = [(ArcturusTexture *)depth hakiosTexture];
		pass->depth_level = (unsigned)[da level];   /* the core refuses one past the texture's */
		pass->depth_slice = (unsigned)[da slice];   /* a depth 2D array's layer (a shadow cascade); the core refuses one past them */
		pass->depth_load_action = (unsigned)[da loadAction];
		pass->depth_store_action = [da storeAction] == MTLStoreActionUnknown || hm_resolves_depth([da storeAction]) ? (unsigned)MTLStoreActionStore : (unsigned)[da storeAction];
		/* Resolve is part of this pass. Keep scratch samples until the separate reduction can read them. */
		if (!pass->depth_resolve && [(ArcturusTexture *)depth hakiosMemoryless] && (hm_gmem_off() & 4096) == 0) pass->depth_store_action = (unsigned)MTLStoreActionDontCare;
		pass->clear_depth = [da clearDepth];
	}
	if (stencil != nil) {
		MTLRenderPassStencilAttachmentDescriptor *sa = [d stencilAttachment];

		pass->stencil = [(ArcturusTexture *)stencil hakiosTexture];
		pass->stencil_load_action = (unsigned)[sa loadAction];
		pass->stencil_store_action = [sa storeAction] == MTLStoreActionUnknown ? (unsigned)MTLStoreActionStore : (unsigned)[sa storeAction];
		if ([(ArcturusTexture *)stencil hakiosMemoryless] && (hm_gmem_off() & 4096) == 0) pass->stencil_store_action = (unsigned)MTLStoreActionDontCare;
		pass->clear_stencil = [sa clearStencil] & 0xff;
	}
	/* (metal_fps: each new shape of a multisample or depth pass said once, 16 of them -- what a pass in tiles would load,
	 * store and resolve) */
	if (hm_fps_on() && ((t0 != nil && [t0 sampleCount] > 1) || depth != nil)) {
		static char seen[16][160];
		static unsigned told;
		static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
		char line[160], more[64] = "";
		id r0 = [c0 resolveTexture];
		unsigned extra = 0;
		BOOL fresh = YES, say = NO;

		for (NSUInteger i = 1; i < 8; i++) extra += [[[d colorAttachments] objectAtIndexedSubscript:i] texture] != nil;
		if (extra) snprintf(more, sizeof(more), " +%u colour", extra);
		snprintf(line, sizeof(line), "c0 %lux%lu f%lu x%lu L%lu S%lu ml%d r%lu/x%lu ml%d | d f%lu x%lu L%lu S%lu ml%d | s L%lu S%lu%s",
			 (unsigned long)[t0 width], (unsigned long)[t0 height], (unsigned long)[t0 pixelFormat], (unsigned long)[t0 sampleCount],
			 (unsigned long)[c0 loadAction], (unsigned long)[c0 storeAction], t0 != nil && [(ArcturusTexture *)t0 hakiosMemoryless],
			 (unsigned long)[r0 pixelFormat], (unsigned long)[r0 sampleCount], r0 != nil && [(ArcturusTexture *)r0 hakiosMemoryless],
			 (unsigned long)[depth pixelFormat], (unsigned long)[depth sampleCount], (unsigned long)[[d depthAttachment] loadAction],
			 (unsigned long)[[d depthAttachment] storeAction], depth != nil && [(ArcturusTexture *)depth hakiosMemoryless],
			 (unsigned long)[[d stencilAttachment] loadAction], (unsigned long)[[d stencilAttachment] storeAction], more);
		pthread_mutex_lock(&lock);
		for (unsigned i = 0; i < told && i < 16; i++) fresh = fresh && strcmp(seen[i], line) != 0;
		/* (once 16 were said, none: "told <= 16" after the count had stopped at 16 said every shape not among them at
		 * every pass -- iconservicesagent's icons, one line 296 times in 80 s, and the loader stopped under the log) */
		if (fresh && told < 16) strlcpy(seen[told++], line, sizeof(seen[0])), say = YES;
		pthread_mutex_unlock(&lock);
		if (say) hm_print("fps: ... a pass: %s\n", line);
	}
	/* (metal_ubwc_rt=1 with metal_fps: each new shape of a large pass's colour attachments said once, 16 of them -- size,
	 * format, where its memory is (o0 its own, o1 an IOSurface, o2 a buffer's rows, o3 compressed), memoryless, load and
	 * store: what hm_compress would have to take for the pass to move fewer bytes) */
	if (hm_fps_on() && hm_compress_rt_ok() && t0 != nil && [t0 width] * [t0 height] >= 65536) {
		static char seen[16][256];
		static unsigned told;
		static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
		char line[256];
		size_t n = 0;
		BOOL fresh = YES, say = NO;

		line[0] = 0;
		for (NSUInteger i = 0; i < 8 && n + 64 < sizeof(line); i++) {
			MTLRenderPassColorAttachmentDescriptor *a = [[d colorAttachments] objectAtIndexedSubscript:i];
			id t = [a texture];
			if (t == nil) continue;
			n += (size_t)snprintf(line + n, sizeof(line) - n, "%sc%lu %lux%lu f%lu o%u ml%d L%lu S%lu", n != 0 ? " | " : "", (unsigned long)i,
					      (unsigned long)[t width], (unsigned long)[t height], (unsigned long)[t pixelFormat],
					      arcturus_engine_texture_origin([(ArcturusTexture *)t hakiosTexture]), [(ArcturusTexture *)t hakiosMemoryless],
					      (unsigned long)[a loadAction], (unsigned long)[a storeAction]);
		}
		pthread_mutex_lock(&lock);
		for (unsigned i = 0; i < told && i < 16; i++) fresh = fresh && strcmp(seen[i], line) != 0;
		if (fresh && told < 16) strlcpy(seen[told++], line, sizeof(seen[0])), say = YES;
		pthread_mutex_unlock(&lock);
		if (say) hm_print("fps: ... a large pass: %s\n", line);
	}
	*texture = t0;
	return YES;
}

/* whether a pass still owes a Clear -- of any colour attachment or of the depth -- and its Clears spent (made Loads) once
 * a draw or the pass's own clear has recorded them: one fill per attachment and pass, however many draws follow */
static BOOL
hm_owes_clear(const struct arcturus_engine_render_pass *pass)
{
	if (pass->load_action == (unsigned)MTLLoadActionClear || (pass->depth != NULL && pass->depth_load_action == (unsigned)MTLLoadActionClear) ||
	    (pass->stencil != NULL && pass->stencil_load_action == (unsigned)MTLLoadActionClear)) {
		return YES;
	}
	for (int i = 0; i < 7; i++) {
		if (pass->more[i].texture != NULL && pass->more[i].load_action == (unsigned)MTLLoadActionClear) {
			return YES;
		}
	}
	return NO;
}

static void
hm_spend_clears(struct arcturus_engine_render_pass *pass)
{
	pass->load_action = (unsigned)MTLLoadActionLoad;
	pass->depth_load_action = (unsigned)MTLLoadActionLoad;
	pass->stencil_load_action = (unsigned)MTLLoadActionLoad;
	for (int i = 0; i < 7; i++) {
		pass->more[i].load_action = (unsigned)MTLLoadActionLoad;
	}
}

/* A surface drawn into through a copy of its rows (-hakiosShadow:): the copy as the surface is now, for a Load, and
 * what the pass drew back into the surface once the command buffer is done -- as for a kernel's writes */
static void
hm_shadow_target(id t, id<MTLCommandBuffer> cb)
{
	if (t != nil && [t isKindOfClass:[ArcturusTexture class]] && [(ArcturusTexture *)t hakiosIsTurned]) {
		[(ArcturusCommandBuffer *)cb hakiosTurnAtCommit:t];
		return;
	}
	if (t == nil || ![t isKindOfClass:[ArcturusTexture class]] || ![(ArcturusTexture *)t hakiosIsShadow]) {
		return;
	}
	if (hm_trace_row) hm_trace_surface_use(t, "target");
	[(ArcturusTexture *)t hakiosRefreshShadow];
	{
		ArcturusTexture *drawn = [(ArcturusTexture *)t retain];

		[cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
			(void)done;
			[drawn hakiosWriteBackShadow];
			[drawn release];
		}];
	}
}

/*
 * Each colour attachment, and each resolveTexture a multisample one is resolved into at -endEncoding: that is written
 * as much as an attachment is, and a resolve into a surface of rows the GPU cannot take where they lie went into the
 * copy and never back into the surface.
 */
static void
hm_shadow_targets(MTLRenderPassDescriptor *d, id<MTLCommandBuffer> cb)
{
	for (NSUInteger i = 0; i < 8; i++) {
		MTLRenderPassColorAttachmentDescriptor *c = [[d colorAttachments] objectAtIndexedSubscript:i];
		MTLStoreAction a = [c storeAction];

		hm_shadow_target([c texture], cb);
		if ([c texture] != nil && [c resolveTexture] != nil &&
		    (a == MTLStoreActionMultisampleResolve || a == MTLStoreActionStoreAndMultisampleResolve || a == MTLStoreActionUnknown)) {
			hm_shadow_target([c resolveTexture], cb);
		}
	}
}

/* A pass that cannot be served ends the command buffer in error and gives NO encoder: a caller then sends its draws
 * to nil, and -commit reports the sentence. (The alternative, an encoder that fails its draws one by one, was measured
 * no clearer in the earlier plug-in, and a nil texture in a drawable was what cost it most -- here the nil is said.) */
- (id)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)descriptor
{
	struct arcturus_engine_render_pass pass;
	ArcturusTexture *texture = nil;
	char why[256];

	if (!hm_read_render_pass(descriptor, [self device], &pass, &texture, why, sizeof(why))) {
		hm_print("refused: a render pass: %s; the command buffer is failed and no encoder is returned\n", why);
		if ([descriptor isKindOfClass:[MTLRenderPassDescriptor class]] && hm_needs_depth_resolve([descriptor depthAttachment]))
			arcturus_engine_cb_fail(_cb, why);
		else
			arcturus_engine_cb_refuse(_cb, why);
		return nil;
	}
	{
		ArcturusRenderCommandEncoder *encoder = [[[ArcturusRenderCommandEncoder alloc] initWithHakiosCommandBuffer:self pass:&pass
													     colorTexture:texture] autorelease];

		hm_shadow_targets(descriptor, (id<MTLCommandBuffer>)self);

		[encoder hakiosTakeResolves:descriptor];   /* hm_read_render_pass judged them */
		return encoder;
	}
}

/* a parallel encoder splits one pass across threads, each sub-encoder its own object (ArcturusParallelRenderCommandEncoder) */
- (id)parallelRenderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)descriptor
{
	struct arcturus_engine_render_pass pass;
	ArcturusTexture *texture = nil;
	char why[256];

	if (!hm_read_render_pass(descriptor, [self device], &pass, &texture, why, sizeof(why))) {
		hm_print("refused: a parallel render pass: %s; the command buffer is failed and no encoder is returned\n", why);
		if ([descriptor isKindOfClass:[MTLRenderPassDescriptor class]] && hm_needs_depth_resolve([descriptor depthAttachment]))
			arcturus_engine_cb_fail(_cb, why);
		else
			arcturus_engine_cb_refuse(_cb, why);
		return nil;
	}
	hm_shadow_targets(descriptor, (id<MTLCommandBuffer>)self);
	return [[[ArcturusParallelRenderCommandEncoder alloc] initWithHakiosCommandBuffer:self pass:&pass colorTexture:texture
											descriptor:descriptor] autorelease];
}

- (id)resourceStateCommandEncoder
{
	hm_refusal(self, _cmd, "has no sparse textures to map; it returns nil");
	return nil;
}

- (id)accelerationStructureCommandEncoder
{
	hm_refusal(self, _cmd, "has no ray tracing; it returns nil");
	return nil;
}

/* --- ordering --- */

- (void)enqueue
{
	@synchronized (self) {
		if (!_committed && !_enqueued) _enqueued = [_queue hakiosReserve:&_ticket required:YES];
	}
}

/*
 * The work goes to the GPU here. arcturus_engine_cb_commit submits synchronously (the status is 'scheduled' when it
 * returns) and runs the one callback on the queue's thread after completion or error -- or on THIS thread, inside
 * the call, for a buffer whose recording already failed, which is why nothing after the call assumes the callback has
 * not run yet. The object is retained across its own flight and released by the callback, so a buffer an application
 * released right after -commit lives until its handlers have run, as Metal's do.
 */
/*
 * boot-arg metal_fps (a diagnostic): every two seconds of a process's command buffers, how many frames it presented, how
 * many buffers it committed, how long the GPU was busy with them, how long -commit kept the caller's thread and how
 * long a buffer took from commit to completion. Which of the three is near the two seconds says where a low frame
 * rate comes from: the GPU, the driver's own work on the caller's thread, or the waiting between them.
 */
static struct {
	pthread_mutex_t lock;
	double since;
	unsigned presents, buffers;
	double gpu, commit, latency, latencyMax;
	unsigned directCount, inlineCount, queuedCount, eventCount;
	double queuedTime, queuedMax;
	unsigned passes, draws, dispatches, copies, gmemPasses, tiles;
	double shadowIn, shadowOut;   /* seconds in surface copies: taken from the surface, written back into it */
	unsigned shadowIns, shadowOuts;
	struct { unsigned kind, width, height, draws, tiles; double us; char why[96]; } slowest[4];   /* the slowest passes of the period (WHY: a sysmem pass's reason) */
	double passUs;                /* all passes timed, together */
	char gmemWhy[160];            /* the last reason a pass stayed in sysmem */
	struct { char name[96]; unsigned count; double us; } programs[48];   /* metal_fps=draws: GPU time by program */
	BOOL heavyShown;              /* metal_fps=draws: a heavy pass's draws printed this period */
	/* the gaps between one commit and the next, where something moves (under 0.25 s): on time for 60 Hz (20 ms at
	 * most), a frame missed (to 50), a stall (past 50) -- what a user sees as smooth or not, which the GPU's busy
	 * time alone does not say */
	double lastCommit;
	unsigned gapsOnTime, gapsLate, gapsStall;
	double encode, encodeMax;
	unsigned held;
	double waited;
	unsigned waits;
	double drawCpu, coreCpu;
	unsigned drawCalls;
	unsigned drawsOn[8];   /* the draw calls on each processor (TPIDR_EL0's number), and their time there */
	double drawUsOn[8];
	uint64_t lastTpidr;
	double sampledBytes[6];   /* metal_fps=timeline: the bound fragment textures' sizes, by hakiosStorageKind */
	struct { unsigned w, h, origin; double bytes; } bySize[16];
	unsigned binnedPasses;   /* of the GMEM passes, those binned (arcturus_engine_cb_binned_passes) */
} hm_fps = { .lock = PTHREAD_MUTEX_INITIALIZER };

/* Hybrid rendering is on by default. metal_gmem=0 forces sysmem even with a nonzero draw threshold. */
static BOOL
hm_gmem_on(void)
{
	static int on = -1;

	if (on < 0) {
		char val[64] = "";

		on = 1;
		if (hm_boot_arg_value("metal_gmem=", val, sizeof(val))) {
			on = atoi(val) != 0;
		}
	}
	return on != 0;
}

/*
 * The hardware's binning in a GMEM pass -- a pass over the draws first, so that each tile is given only the draws that
 * reach it -- on by default with ArcturusEngine hybrid GMEM (metal_gmem_binning=0 turns it off). */
static BOOL
hm_binning_on(void)
{
	static int on = -1;

	if (on < 0) {
		char val[64] = "";

		on = 1;
		if (hm_boot_arg_value("metal_gmem_binning=", val, sizeof(val))) {
			on = atoi(val) != 0;
		}
	}
	return on != 0 && (hm_gmem_off() & 16) == 0;
}

/*
 * boot-arg metal_sync_prog=0 (or arcturus_sync_prog=0): no wait for idle before a draw whose programs are not the draw
 * before's (CommandBuffer::setSyncProg); metal_sync_prog=1 has them where the engine's default does not. That default is
 * on for the A650 alone: hakios 16.5's Mesa waits so there (metal_fd_sync_prog, since 24.12), as two draws of different
 * programs in flight hung its GPU. metal_sync_prog=N, N over 1: the wait only where one of the two draws has a program of
 * more than N words (CommandBuffer::setSyncProgLong), which is what the window server has by itself
 * (hm_sync_prog_default). -1 when not given to any other process: the engine's default stands.
 */
static int
hm_sync_prog(void)
{
	static int on = -2;

	if (on == -2) {
		char val[64] = "";

		on = hm_sync_prog_default(arcturus_engine_chip_known(0x06050002u), getprogname());
		if (hm_boot_arg_value("metal_sync_prog=", val, sizeof(val))) {
			const int n = atoi(val);

			on = n < 0 ? 0 : n;
			hm_print("metal_sync_prog=%d: %s\n", on, on == 0 ? "no wait for idle where the program changes" :
			    on == 1 ? "a wait for idle where the program changes" : "that wait only next to a program of more words");
		}
	}
	return on;
}

/* metal_fps=draws: each draw of a sysmem pass timed alone, by program (only sysmem passes are: without metal_gmem=1) */
static BOOL
hm_fps_draws(void)
{
	static int on = -1;

	if (on < 0) {
		/* (or metal_fps=timeline,draws: both, a pass's draws listed under its buffer's timeline -- xl keeps one
		 * metal_fps= of a line) */
		on = hm_boot_arg_set("metal_fps=draws") || hm_boot_arg_set("metal_fps=timeline,draws");
	}
	return on != 0;
}

/* boot-arg metal_gmem_off=N: GMEM's refinements off by the bits of N (arcturus_engine_cb_set_gmem_off; 8: the choice of GMEM
 * or sysmem by what each costs, arcturus_engine_cb_set_gmem_tuned; 16: the hardware's binning, where metal_gmem_binning=1
 * turns it on (hm_binning_on), arcturus_engine_cb_set_gmem_binning; 32: every fragment texture the null one, wrong pictures but each draw's time without
 * its texture reads, arcturus_engine_cb_set_null_fs_textures; 64: no barrier before a tile's fetch, the rasterizer's
 * ordering alone; 128: every draw of a GMEM pass in that ordering, no barrier (27.11: the Control Center 0.8 ms of GPU a
 * frame less, its pictures the same, but no frame more, and Maps' pan 62 -> 50); 256: CoreAnimation's path_blit and path_clear
 * as it asks for them, as metal_paths=0 does; 512: a pass's fetching draws counted as any other against metal_gmem_draws,
 * not weighted; 1024: a tile's fetch barrier with a wait for idle before its CACHE_INVALIDATE too, as before; 2048: the path
 * renderer's draws left out, a wrong picture, to time what they cost; 4096: a memoryless colour attachment stored when its
 * pass asks for that, as before; 16384: a fetching draw in sysmem with the barrier alone, its own primitives unordered,
 * as before -- RenderBox's icons then lose rows; 32768: a pass whose like cleared metal_gmem_draws last time recorded
 * both ways all the same, as before; 65536: GMEM shared among all of a pass's attachments, not those its like touched
 * lately, as before; 524288: every tile of a binned pass loaded and stored, primitives in it or not, as before;
 * 16777216: such a tile's draws run there as well, as before; 33554432: bins about as tall as wide, not strips of the
 * screen's width), for a bisect.
 * metal_gmem_cycle=N,N,...@SECONDS instead: each of those values in turn, SECONDS (20 when not given) each, from the
 * first command buffer on, and around again -- several settings timed in one boot, each change printed */
static unsigned
hm_gmem_off(void)
{
	static int bits = -1;
	static unsigned cycle[8], cycleCount, cycleSeconds = 20, shown = ~0u;
	static double cycleFrom;

	if (bits < 0) {
		char val[128] = "";

		bits = (int)hm_gmem_default_off(getprogname());
		if (hm_boot_arg_value("metal_gmem_off=", val, sizeof(val))) {
			bits = atoi(val);
		}
		if (hm_boot_arg_value("metal_gmem_cycle=", val, sizeof(val))) {
			const char *at = val;
			while (cycleCount < 8 && *at >= '0' && *at <= '9') {
				cycle[cycleCount++] = (unsigned)strtoul(at, (char **)&at, 10);
				at += *at == ',' ? 1 : 0;
			}
			if (*at == '@' && atoi(at + 1) > 0) {
				cycleSeconds = (unsigned)atoi(at + 1);
			}
			cycleFrom = hm_now();
		}
	}
	/* (and /private/var/tmp/hakios-gmem-off, when it is there, a number: in its place from then on, looked at periodically
	 * without trapping the timer on every command buffer) */
	{
		static uint32_t polls;
		static int fromFile = -1;
		if ((__atomic_fetch_add(&polls, 1, __ATOMIC_RELAXED) & 127u) == 0) {
			FILE *f = fopen("/private/var/tmp/hakios-gmem-off", "r");
			int v = -1;
			if (f != NULL) {
				if (fscanf(f, "%d", &v) != 1) v = -1;
				fclose(f);
			}
			const int prev = __atomic_exchange_n(&fromFile, v, __ATOMIC_RELAXED);
			if (v != prev && v >= 0) {
				hm_print("metal_gmem_off=%d from /private/var/tmp/hakios-gmem-off\n", v);
			}
		}
		const int cur = __atomic_load_n(&fromFile, __ATOMIC_RELAXED);
		if (cur >= 0) return (unsigned)cur;
	}
	if (cycleCount == 0) {
		return (unsigned)bits;
	}
	const unsigned i = (unsigned)((hm_now() - cycleFrom) / cycleSeconds) % cycleCount;
	if (i != shown) {
		shown = i;
		static unsigned turns;
		hm_print("metal_gmem_cycle: turn %u: metal_gmem_off=%u from now, for %u s\n", ++turns, cycle[i], cycleSeconds);
	}
	return cycle[i];
}

/* boot-arg metal_gmem_draws=N: GMEM for a pass whose like had at least N draws in the frame before
 * (arcturus_engine_cb_set_gmem_min_draws), sysmem for the rest. The default is 32, and 0 removes the threshold. SpringBoard's tour: its
 * heavy passes in GMEM 14 ms where 80 draws took 12 to 32 in sysmem, 18 where 141 took 19 to 23, the light ones left
 * in sysmem, the GPU's whole time the same (4.48 s against 4.43). */
static unsigned
hm_gmem_draws(void)
{
	static int draws = -1;

	if (draws < 0) {
		char val[64] = "";

		draws = 32;
		if (hm_boot_arg_value("metal_gmem_draws=", val, sizeof(val))) {
			draws = atoi(val);
		}
	}
	return (unsigned)draws;
}

static unsigned
hm_gmem_max_tiles(void)
{
	static int tiles = -1;

	if (tiles < 0) {
		char val[64] = "";

		tiles = 0;
		if (hm_boot_arg_value("metal_gmem_max_tiles=", val, sizeof(val))) {
			tiles = atoi(val);
		}
	}
	return (unsigned)tiles;
}

static BOOL
hm_fps_on(void)
{
	static int on = -1;

	if (on < 0) {
		on = hm_boot_arg_set("metal_fps");
	}
	return on != 0;
}

/* metal_merge: the passes a completed buffer joined, said as their sum passes each power of two: that it happens, and how
 * often, without a line a frame */
static void
hm_merge_note(arcturus_engine_cb *cb)
{
	static unsigned long long joined;
	const unsigned n = arcturus_engine_cb_merged_passes(cb);
	arcturus_merge_stats m;
	if (arcturus_engine_cb_merge_stats(cb, &m)) {
		/* Exact refusal samples have their own per-command-buffer cap. No
		 * process prefix, CPU pointer, surface name or contents in these lines. */
		if (m.binding) {
			const unsigned q = arcturus_engine_cb_fence(cb);
			char detail[288], line[384];
			for (unsigned i = 0; i < m.binding && arcturus_engine_cb_merge_detail(cb, i, detail, sizeof(detail)); ++i) {
				snprintf(line, sizeof(line), "metal-merge: q=%u bind=%u %s!\n", q, i + 1, detail);
				hm_write_line(line);
			}
		}
		/* A heavy submission can have no recognised button boundaries.
		 * Keep a separate budget so small producers cannot crowd it out. */
		static unsigned heavy, ordinary;
		const bool big = m.words >= 28000;
		const unsigned seq = __atomic_add_fetch(big ? &heavy : &ordinary, 1, __ATOMIC_RELAXED);
		if (m.reached || (big && seq <= 1024) || (!big && m.boundaries >= 8) || seq <= 4 || (seq & (seq - 1)) == 0) {
			const unsigned q = arcturus_engine_cb_fence(cb);
			hm_print("metal-merge: q=%u n=%u sys=%u dual=%u promote=%u join=%u war=%u raw=%u waw=%u "
			    "side=%u action=%u block=%u c1=%u c2=%u other=%u ssbo=%u!\n",
			    q, m.boundaries, m.sys, m.dual, m.promoted, m.joined, m.war, m.raw, m.waw,
			    m.side, m.action, m.blocked, m.aux1, m.aux2, m.other, m.ssbo);
			hm_print("metal-merge: q=%u words=%u reached=%u isolated=%u shader=%u query=%u indirect=%u patch=%u "
			    "image=%u missing=%u binding=%u unknown=%u proved=%u unproved=%u alias=%u!\n", q, m.words, m.reached, m.isolated, m.shader,
			    m.query, m.indirect, m.patch, m.image, m.missing, m.binding, m.unknown, m.proved, m.unproved, m.aliases);
			if (m.pageCalls || m.pageHits || m.budget)
				hm_print("metal-merge: q=%u calls=%u cached=%u budget=%u page_ns=%llu stamped=%u proof_ns=%llu!\n",
				    q, m.pageCalls, m.pageHits, m.budget, (unsigned long long)m.pageNs,
				    m.stamped, (unsigned long long)m.proofNs);
			if (hm_merge_rename && (m.reached || m.multi || m.reasons[0]))
				hm_print("metal-merge: q=%u idleAux=%u multi=%u%s!\n", q, m.auxIdle, m.multi, m.reasons);
			if (hm_merge_rename)
				hm_print("metal-merge: q=%u rename=%u ineligible=%u untracked=%u external=%u decline=%u pool=%u!\n",
				    q, m.renamed, m.ineligible, m.untracked, m.external, m.declined, m.pool);
		}
	}

	if (n != 0) {
		const unsigned long long was = __atomic_fetch_add(&joined, n, __ATOMIC_RELAXED), is = was + n;
		if (was == 0 || (63 - __builtin_clzll(was)) != (63 - __builtin_clzll(is))) hm_print("metal-merge: %llu passes joined\n", is);
	}
}

/* one buffer done (GPU seconds, commit-to-completion seconds, what it held) or one frame presented (present set) */
static void
hm_fps_note(BOOL present, double gpu, double latency, arcturus_engine_cb *cb)
{
	const double now = hm_now();

	if (!hm_fps_on()) {
		return;
	}
	pthread_mutex_lock(&hm_fps.lock);
	if (hm_fps.since == 0) {
		hm_fps.since = now;
	}
	if (present) {
		hm_fps.presents++;
	} else {
		hm_fps.buffers++;
		hm_fps.gpu += gpu;
		hm_fps.latency += latency;
		hm_fps.latencyMax = MAX(hm_fps.latencyMax, latency);
		if (cb != NULL) {
			unsigned passes = 0, draws = 0, dispatches = 0, copies = 0, clears = 0;

			arcturus_engine_cb_counts(cb, &passes, &draws, &dispatches, &copies, &clears);
			hm_fps.passes += passes + copies + clears + dispatches;
			hm_fps.draws += draws;
			hm_fps.dispatches += dispatches;
			hm_fps.copies += copies + clears;
			{
				unsigned gp = 0, tl = 0;

				arcturus_engine_cb_gmem_counts(cb, &gp, &tl);
				hm_fps.gmemPasses += gp;
				hm_fps.tiles += tl;
				hm_fps.binnedPasses += arcturus_engine_cb_binned_passes(cb);
				if (arcturus_engine_cb_gmem_refusal(cb)[0] != 0) {
					strlcpy(hm_fps.gmemWhy, arcturus_engine_cb_gmem_refusal(cb), sizeof(hm_fps.gmemWhy));
				}
			}
			/* (diagnostic, metal_fps=passes) every pass of one command buffer in 200 that took the GPU 4 ms or more: what a
			 * frame in motion is made of, pass by pass */
			{
				static int passesOn = -1;
				static unsigned seen;
				if (passesOn < 0) {
					passesOn = hm_boot_arg_set("metal_fps=passes");
				}
				int n = passesOn ? arcturus_engine_cb_pass_time(cb, 0, NULL, NULL, NULL, NULL, NULL) : 0;
				double total = 0, us;
				unsigned kind, width, height, draws;
				for (int i = 0; i < n; i++) {
					arcturus_engine_cb_pass_time(cb, (unsigned)i, &kind, &width, &height, &draws, &us);
					total += us;
				}
				if (n > 0 && total >= 4000 && seen++ % 200 == 0) {
					hm_print("passes: %d passes, %.2f ms on the GPU\n", n, total / 1e3);
					for (int i = 0; i < n; i++) {
						arcturus_engine_cb_pass_time(cb, (unsigned)i, &kind, &width, &height, &draws, &us);
						unsigned attached = 0, touched = 0, fetches = 0, barriers = 0;
						arcturus_engine_cb_pass_attachments(cb, (unsigned)i, &attached, &touched);
						arcturus_engine_cb_pass_fetches(cb, (unsigned)i, &fetches, &barriers);
						hm_print("passes:   %2d kind %u %ux%u draws %u (%u fetching, %u barriers) tiles %d attached %#x touched %#x %.3f ms\n", i,
							 kind, width, height, draws, fetches, barriers, arcturus_engine_cb_pass_tiles(cb, (unsigned)i), attached, touched,
							 us / 1e3);
					}
				}
			}
			/* the draws of the slowest pass over 20 ms, once a period: what a heavy frame is made of */
			/* (and with metal_fps=timeline every pass of a few draws over 8 ms, 15 of them: a few draws that cost so much
			 * are a shader's doing, not the pass's) */
			static unsigned fewShown;
			if (hm_fps_draws() && (!hm_fps.heavyShown || hm_timeline_on())) {
				unsigned slow = 0, kind, width, height, draws, slowDraws = 0;
				double slowUs = 0, us;
				int n = arcturus_engine_cb_pass_time(cb, 0, NULL, NULL, NULL, NULL, NULL);

				for (int i = 0; i < n; i++) {
					arcturus_engine_cb_pass_time(cb, (unsigned)i, &kind, &width, &height, &draws, &us);
					if (us > slowUs) slowUs = us, slow = (unsigned)i, slowDraws = draws;
				}
				const BOOL few = hm_timeline_on() && slowUs > 8000 && slowDraws <= 20 && fewShown < 15;
				fewShown += few ? 1 : 0;
				/* (metal_fps=draws,mainpass: the draws of a pass of 40 draws or more over 4 ms, 6 of them -- a frame in
				 * motion's full-screen pass, which is under the 20 ms a heavy pass is shown from; the draws listed need
				 * metal_fps=draws, and xl keeps one metal_fps= of a line, so both in the one value) */
				static int mainOn = -1;
				static unsigned mainShown;
				if (mainOn < 0) {
					mainOn = hm_boot_arg_set("metal_fps=mainpass") || hm_boot_arg_set("metal_fps=draws,mainpass");
				}
				const BOOL main = mainOn && slowUs > 4000 && slowDraws >= 40 && mainShown < 6;
				mainShown += main ? 1 : 0;
				/* (boot-arg metal_heavy_ms=N: a heavy pass from N ms, not 20) */
				static double heavyUs = -1;
				if (heavyUs < 0) {
					char val[64] = "";

					heavyUs = 20000;
					if (hm_boot_arg_value("metal_heavy_ms=", val, sizeof(val))) {
						heavyUs = atoi(val) * 1000.0;
					}
				}
				if ((slowUs > heavyUs && !hm_fps.heavyShown) || few || main) {
					hm_fps.heavyShown = YES;
					hm_print("fps: ... a heavy pass, %.1f ms%s%s; its draws:\n", slowUs / 1e3,
						 arcturus_engine_cb_pass_sysmem_why(cb, slow)[0] != 0 ? ", in sysmem: " : "", arcturus_engine_cb_pass_sysmem_why(cb, slow));
					for (unsigned i = 0;; i++) {
						const char *name = NULL;
						unsigned pass, area[4];
						double dus = 0;

						if (arcturus_engine_cb_draw_place(cb, i, &pass, area) <= (int)i || arcturus_engine_cb_draw_time(cb, i, &name, &dus) <= (int)i) {
							break;
						}
						if (pass == slow) {
							hm_print("fps: ...   %s %.0f us over %ux%u at (%u,%u)\n", name, dus, area[2] - area[0] + 1, area[3] - area[1] + 1, area[0], area[1]);
						}
					}
				}
			}
			/* (metal_fps=draws: the draws of a sysmem pass of 4 draws or fewer over 0.5 ms, 24 such passes -- one draw that
			 * costs a millisecond is its shader's doing or its size's) */
			static unsigned lightShown;
			if (hm_fps_draws() && lightShown < 24) {
				const int n = arcturus_engine_cb_pass_time(cb, 0, NULL, NULL, NULL, NULL, NULL);
				for (int p = 0; p < n && lightShown < 24; p++) {
					unsigned kind, width, height, draws;
					double us;

					arcturus_engine_cb_pass_time(cb, (unsigned)p, &kind, &width, &height, &draws, &us);
					if (draws == 0 || draws > 4 || us < 500 || arcturus_engine_cb_pass_tiles(cb, (unsigned)p) > 0) continue;
					lightShown++;
					hm_print("fps: ... a light pass %d of %u draws, %ux%u, %.2f ms; its draws:\n", p, draws, width, height, us / 1e3);
					for (unsigned i = 0;; i++) {
						const char *name = NULL;
						unsigned pass, area[4];
						double dus = 0;

						if (arcturus_engine_cb_draw_place(cb, i, &pass, area) <= (int)i || arcturus_engine_cb_draw_time(cb, i, &name, &dus) <= (int)i) {
							break;
						}
						if (pass == (unsigned)p) {
							hm_print("fps: ...   %s %.0f us over %ux%u at (%u,%u)\n", name, dus, area[2] - area[0] + 1, area[3] - area[1] + 1,
								 area[0], area[1]);
						}
					}
				}
			}
			for (unsigned i = 0; hm_fps_draws(); i++) {
				const char *name = NULL;
				double us = 0;
				int k;

				if (arcturus_engine_cb_draw_time(cb, i, &name, &us) <= (int)i || name == NULL) {
					break;
				}
				for (k = 0; k < 48 && hm_fps.programs[k].name[0] != 0 && strcmp(hm_fps.programs[k].name, name) != 0; k++) {
				}
				if (k == 48) {
					continue;
				}
				if (hm_fps.programs[k].name[0] == 0) {
					strlcpy(hm_fps.programs[k].name, name, sizeof(hm_fps.programs[k].name));
				}
				hm_fps.programs[k].count++;
				hm_fps.programs[k].us += us;
			}
			/* metal_fps=timeline: a heavy buffer's every pass, the first 80 such buffers (metal_timeline_from=SECONDS: from
			 * so long after the first buffer timed, past the lock screen's say; metal_timeline_from=file: while a file says so) */
			static unsigned heavyListed, listMost = 80;
			static double listFrom = -1, listOver = 0.015, lastLook = -1;
			static BOOL byFile, fileThere;
			if (listFrom < 0) {
				char val[64] = "";

				listFrom = hm_now();
				if (hm_boot_arg_value("metal_timeline_from=", val, sizeof(val))) {
					/* (metal_timeline_from=file: while /private/var/tmp/hakios-timeline is there, looked for every
					 * quarter second -- a tour's script says when, whatever the boot took) */
					byFile = strncmp(val, "file", 4) == 0;
					listFrom += byFile ? 0 : atoi(val);
				}
				/* (metal_timeline_ms=N: a buffer is heavy from N ms of commit to completion, not 15; metal_timeline_n=N: N
				 * buffers listed, not 80) */
				if (hm_boot_arg_value("metal_timeline_ms=", val, sizeof(val))) listOver = atoi(val) / 1e3;
				if (hm_boot_arg_value("metal_timeline_n=", val, sizeof(val))) listMost = (unsigned)atoi(val);
			}
			if (byFile && hm_now() - lastLook >= 0.25) {
				lastLook = hm_now();
				fileThere = access("/private/var/tmp/hakios-timeline", F_OK) == 0;
			}
			const BOOL listAll = gpu > listOver && heavyListed < listMost && hm_timeline_on() && (byFile ? fileThere : hm_now() >= listFrom);
			NSMutableString *all = listAll ? [NSMutableString string] : nil;

			heavyListed += listAll ? 1 : 0;
			for (unsigned i = 0;; i++) {
				unsigned kind, width, height, draws;
				double us;

				if (arcturus_engine_cb_pass_time(cb, i, &kind, &width, &height, &draws, &us) <= (int)i) {
					/* (in pieces of 8 passes: the console cuts a line at 1023 bytes, and a buffer of CoreAnimation's
					 * has 37 passes) */
					if (all != nil) {
						NSArray *each = [all componentsSeparatedByString:@"|"];
						static unsigned listed;
						listed++;
						for (NSUInteger k = 1; k < [each count]; k += 8) {
							NSRange r = NSMakeRange(k, MIN((NSUInteger)8, [each count] - k));
							/* (done at US: the microseconds of mach_absolute_time the tl: lines use, as their M's done) */
							hm_print("timeline: buffer %u of %.1f ms on the GPU, done at %.0f, %lu passes, from %lu:%s\n", listed, gpu * 1e3,
								 hm_now() * 1e6, (unsigned long)[each count] - 1, (unsigned long)k - 1,
								 [[[each subarrayWithRange:r] componentsJoinedByString:@""] UTF8String]);
						}
						/* (with metal_fps=draws as well: every draw of a buffer of 20 passes or more -- an application
						 * opening or closing -- by pass, the first 12 such: a sysmem pass's draws timed, a GMEM pass's
						 * listed with 0) */
						static unsigned drawsListed;
						if (hm_fps_draws() && [each count] - 1 >= 20 && drawsListed < 12) {
							drawsListed++;
							for (unsigned d = 0;; d++) {
								const char *name = NULL;
								unsigned pass, area[4];
								double dus = 0;

								if (arcturus_engine_cb_draw_time(cb, d, &name, &dus) <= (int)d || arcturus_engine_cb_draw_place(cb, d, &pass, area) <= (int)d) {
									break;
								}
								hm_print("timeline: buffer %u pass %u: %.0f us over %ux%u: %.200s\n", listed, pass, dus,
									 area[2] - area[0] + 1, area[3] - area[1] + 1, name);
							}
						}
					}
					break;
				}
				if (all != nil) {
					unsigned attached = 0, touched = 0;
					arcturus_engine_cb_pass_attachments(cb, i, &attached, &touched);

					[all appendFormat:@"| [%u %ux%u %ud%@ %.2f]", kind, width, height, draws,
							  arcturus_engine_cb_pass_tiles(cb, i) > 0 ? [NSString stringWithFormat:@" %dt %#x/%#x",
														      arcturus_engine_cb_pass_tiles(cb, i), attached, touched] : @"",
							  us / 1e3];
				}
				hm_fps.passUs += us;
				for (int k = 0; k < 4; k++) {
					if (us > hm_fps.slowest[k].us) {
						memmove(&hm_fps.slowest[k + 1], &hm_fps.slowest[k], (size_t)(3 - k) * sizeof(hm_fps.slowest[0]));
						hm_fps.slowest[k].kind = kind;
						hm_fps.slowest[k].width = width;
						hm_fps.slowest[k].height = height;
						hm_fps.slowest[k].draws = draws;
						hm_fps.slowest[k].tiles = (unsigned)MAX(arcturus_engine_cb_pass_tiles(cb, i), 0);
						strlcpy(hm_fps.slowest[k].why, arcturus_engine_cb_pass_sysmem_why(cb, i), sizeof(hm_fps.slowest[k].why));
						hm_fps.slowest[k].us = us;
						break;
					}
				}
			}
		}
	}
	if (now - hm_fps.since >= 2.0) {
		const double span = now - hm_fps.since;

		const double per = hm_fps.buffers ? (double)hm_fps.buffers : 1.0;

		hm_print("fps: %.1f frames/s over %.1f s (%u presented, %u command buffers); GPU busy %.0f ms (%.0f%%), -commit on the "
			 "caller's thread %.0f ms, commit to completion %.1f ms on average, %.1f at most; a buffer holds %.1f passes "
			 "(each with its flush and wait for idle), %.1f draws, %.1f dispatches, %.1f copies or clears; %.1f passes in GMEM "
			 "(%.1f tiles, %.1f of the passes binned)\n",
			 hm_fps.presents / span, span, hm_fps.presents, hm_fps.buffers, hm_fps.gpu * 1e3, 100.0 * hm_fps.gpu / span,
			 hm_fps.commit * 1e3, hm_fps.buffers ? hm_fps.latency * 1e3 / hm_fps.buffers : 0.0, hm_fps.latencyMax * 1e3,
			 hm_fps.passes / per, hm_fps.draws / per, hm_fps.dispatches / per, hm_fps.copies / per, hm_fps.gmemPasses / per,
			 hm_fps.tiles / per, hm_fps.binnedPasses / per);
		if (hm_fps.directCount || hm_fps.inlineCount || hm_fps.queuedCount) {
			hm_print("queue: direct=%u caller=%u worker=%u waits=%u to-worker-ms=%.2f max=%.2f\n",
			    hm_fps.directCount, hm_fps.inlineCount, hm_fps.queuedCount, hm_fps.eventCount,
			    hm_fps.queuedTime * 1000.0, hm_fps.queuedMax * 1000.0);
			hm_fps.directCount = hm_fps.inlineCount = hm_fps.queuedCount = hm_fps.eventCount = 0;
			hm_fps.queuedTime = hm_fps.queuedMax = 0;
		}
		if (hm_fps.gapsOnTime + hm_fps.gapsLate + hm_fps.gapsStall != 0) {
			hm_print("fps: ... gaps between commits while something moves: %u on time (20 ms at most), %u a frame late (to 50 ms), "
				 "%u stalls (past 50); a buffer made to committed %.1f ms on average, %.1f at most; %u held for an event; "
				 "%u waits for completion, %.0f ms in them; %u draw calls, %.0f us of ours each (%.0f of them the core's)\n",
				 hm_fps.gapsOnTime, hm_fps.gapsLate, hm_fps.gapsStall, hm_fps.encode * 1e3 / per, hm_fps.encodeMax * 1e3, hm_fps.held,
				 hm_fps.waits, hm_fps.waited * 1e3, hm_fps.drawCalls, hm_fps.drawCalls ? hm_fps.drawCpu * 1e6 / hm_fps.drawCalls : 0.0,
				 hm_fps.drawCalls ? hm_fps.coreCpu * 1e6 / hm_fps.drawCalls : 0.0);
		}
		if (hm_sampling()) hm_sample_report();
		if (hm_timeline_on() && hm_fps.sampledBytes[0] + hm_fps.sampledBytes[1] + hm_fps.sampledBytes[2] + hm_fps.sampledBytes[3] + hm_fps.sampledBytes[4] +
		    hm_fps.sampledBytes[5] > 0) {
			hm_print("fps: ... textures bound to draws (MB, by their size): surfaces %.0f, shared %.0f, over buffers %.0f, private %.0f, memoryless %.0f, "
				 "compressed %.0f\n",
				 hm_fps.sampledBytes[0] / 1e6, hm_fps.sampledBytes[1] / 1e6, hm_fps.sampledBytes[2] / 1e6, hm_fps.sampledBytes[3] / 1e6,
				 hm_fps.sampledBytes[4] / 1e6, hm_fps.sampledBytes[5] / 1e6);
			memset(hm_fps.sampledBytes, 0, sizeof(hm_fps.sampledBytes));
			for (unsigned k = 0; k < 16 && hm_fps.bySize[k].bytes != 0; k++) {
				hm_print("fps: ... sampled: %ux%u origin %u: %.0f MB\n", hm_fps.bySize[k].w, hm_fps.bySize[k].h, hm_fps.bySize[k].origin,
					 hm_fps.bySize[k].bytes / 1e6);
			}
			memset(hm_fps.bySize, 0, sizeof(hm_fps.bySize));
		}
		{
			unsigned made, reused;
			unsigned long long bytes;

			arcturus_engine_buffer_counts(&made, &reused, &bytes);
			hm_print("fps: ... buffers: %u made (%llu KB), %u taken again from the pool; memoryless textures: %u new, %u over kept memory, "
				 "%u given up and kept, %u freed\n", made, bytes >> 10, reused, hm_memoryless_stat.made, hm_memoryless_stat.again,
				 hm_memoryless_stat.kept, hm_memoryless_stat.freed);
			memset(&hm_memoryless_stat, 0, sizeof(hm_memoryless_stat));
			if (hm_paths_stat.cut + hm_paths_stat.left + hm_paths_stat.asIs + hm_paths_stat.fills != 0) {
				hm_print("fps: ... paths: %u path_blit/path_clear cut to %u rectangles, %u left out, %u as they came; the whole mask marked "
					 "%u times (the last by %s)\n", hm_paths_stat.cut, hm_paths_stat.rects, hm_paths_stat.left, hm_paths_stat.asIs,
					 hm_paths_stat.fills, hm_paths_stat.fillBy[0] ? hm_paths_stat.fillBy : "-");
				memset(&hm_paths_stat, 0, sizeof(hm_paths_stat));
			}
		}
		if (hm_fps.drawCalls != 0) {
			char by[200] = "";
			size_t at = 0;

			for (unsigned c = 0; c < 8; c++) {
				if (hm_fps.drawsOn[c] != 0 && at < sizeof(by)) {
					at += (size_t)snprintf(by + at, sizeof(by) - at, " cpu%u %u at %.0f us", c, hm_fps.drawsOn[c], hm_fps.drawUsOn[c] / hm_fps.drawsOn[c]);
				}
			}
			hm_print("fps: ... draw calls by processor:%s (TPIDR_EL0 %#llx)\n", by, (unsigned long long)hm_fps.lastTpidr);
			memset(hm_fps.drawsOn, 0, sizeof(hm_fps.drawsOn));
			memset(hm_fps.drawUsOn, 0, sizeof(hm_fps.drawUsOn));
		}
		if (hm_fps.slowest[0].us > 0) {
			static const char *const kinds[] = {"draw", "copy", "clear", "dispatch"};
			char line[1024];
			size_t n = 0;

			for (int k = 0; k < 4 && hm_fps.slowest[k].us > 0 && n < sizeof(line) - 1; k++) {
				char tiles[128] = "";

				if (hm_fps.slowest[k].tiles != 0) {
					snprintf(tiles, sizeof(tiles), " in %u tiles", hm_fps.slowest[k].tiles);
				} else if (hm_fps.slowest[k].kind == 0 && hm_fps.slowest[k].why[0] != 0) {
					/* (why it stayed in sysmem: SpringBoard's "home" pass, 1127x2438 and 33 draws, did with no reason seen) */
					snprintf(tiles, sizeof(tiles), " in sysmem (%s)", hm_fps.slowest[k].why);
				}
				n += (size_t)snprintf(line + n, sizeof(line) - n, "%s %s %ux%u%s%u%s %.2f ms", k ? ";" : "",
						      kinds[hm_fps.slowest[k].kind & 3], hm_fps.slowest[k].width, hm_fps.slowest[k].height,
						      hm_fps.slowest[k].kind == 0 ? " draws " : " ", hm_fps.slowest[k].kind == 0 ? hm_fps.slowest[k].draws : 0,
						      tiles, hm_fps.slowest[k].us / 1e3);
				n = MIN(n, sizeof(line) - 1);   /* (snprintf says what it would have written: never past the line) */
			}
			hm_print("fps: ... passes timed by the GPU: %.0f ms in all; the slowest:%s\n", hm_fps.passUs / 1e3, line);
		}
		for (int shown = 0; shown < 8; shown++) {
			int best = -1;

			for (int k = 0; k < 48 && hm_fps.programs[k].name[0] != 0; k++) {
				if (hm_fps.programs[k].count != 0 && (best < 0 || hm_fps.programs[k].us > hm_fps.programs[best].us)) {
					best = k;
				}
			}
			if (best < 0) {
				break;
			}
			hm_print("fps: ... draws of %s: %u, %.2f ms on the GPU (%.0f us each)\n", hm_fps.programs[best].name,
				 hm_fps.programs[best].count, hm_fps.programs[best].us / 1e3, hm_fps.programs[best].us / hm_fps.programs[best].count);
			hm_fps.programs[best].count = 0;
		}
		memset(hm_fps.programs, 0, sizeof(hm_fps.programs));
		hm_fps.heavyShown = NO;
		if (hm_fps.gmemWhy[0] != 0) {
			hm_print("fps: ... a pass left in sysmem: %s\n", hm_fps.gmemWhy);
			hm_fps.gmemWhy[0] = 0;
		}
		memset(hm_fps.slowest, 0, sizeof(hm_fps.slowest));
		hm_fps.passUs = 0;
		if (hm_fps.shadowIns + hm_fps.shadowOuts != 0) {
			hm_print("fps: ... surface copies on the processor: %u taken from their surfaces in %.0f ms, %u written back in %.0f ms\n",
				 hm_fps.shadowIns, hm_fps.shadowIn * 1e3, hm_fps.shadowOuts, hm_fps.shadowOut * 1e3);
		}
		hm_fps.passes = hm_fps.draws = hm_fps.dispatches = hm_fps.copies = hm_fps.gmemPasses = hm_fps.tiles = hm_fps.binnedPasses = 0;
		hm_fps.shadowIn = hm_fps.shadowOut = 0;
		hm_fps.shadowIns = hm_fps.shadowOuts = 0;
		hm_fps.since = now;
		hm_fps.presents = hm_fps.buffers = 0;
		hm_fps.gpu = hm_fps.commit = hm_fps.latency = hm_fps.latencyMax = 0;
		hm_fps.gapsOnTime = hm_fps.gapsLate = hm_fps.gapsStall = hm_fps.held = 0;
		hm_fps.encode = hm_fps.encodeMax = hm_fps.waited = 0;
		hm_fps.waits = hm_fps.drawCalls = 0;
		hm_fps.drawCpu = hm_fps.coreCpu = 0;
	}
	pthread_mutex_unlock(&hm_fps.lock);
}

/* time spent copying a surface's rows into its copy (IN) or back (OUT) */
static void
hm_fps_shadow(BOOL in, double seconds)
{
	if (!hm_fps_on()) {
		return;
	}
	pthread_mutex_lock(&hm_fps.lock);
	if (in) {
		hm_fps.shadowIn += seconds;
		hm_fps.shadowIns++;
	} else {
		hm_fps.shadowOut += seconds;
		hm_fps.shadowOuts++;
	}
	pthread_mutex_unlock(&hm_fps.lock);
}

/*
 * boot-arg metal_fps=sample (a diagnostic): where a draw call's time goes on this phone, sampled. A thread of its own
 * stops the thread that is inside a draw call every 200 us, reads its program counter and lets it go on; the counts by
 * function (dladdr) are printed with metal_fps's lines. The host's run of the same encoding takes 5 us a draw where
 * this phone took 40 on a fast core, so the difference is something the host does not show.
 */
static volatile mach_port_t hm_sample_thread;   /* the thread inside a draw call, or 0 */
static uint64_t hm_samples[16384], hm_samplesBy[16384], hm_samplesBy2[16384];   /* the PC, and the first caller outside the system's libraries */
/* (and each sample's whole chain of return addresses, 15 at most, written out with the report for a profile on the host:
 * /var/tmp/hakios-samples-PID.bin, records of 16 addresses -- the PC first, 0 after the last --, preceded once by the
 * plug-in's load address) */
static uint64_t hm_stacks[16384][16];
static volatile unsigned hm_sampled;
static uint64_t hm_draw_faults, hm_draw_faulted_calls;   /* page faults of the process across draw calls, and the calls */

static BOOL
hm_sampling(void)
{
	static int on = -1;

	if (on < 0) {
		on = hm_boot_arg_set("metal_fps=sample") || hm_boot_arg_set("metal_sample=1");
	}
	return on != 0;
}

static void *
hm_sampler(void *unused)
{
	(void)unused;
	for (;;) {
		usleep(200);
		const mach_port_t t = hm_sample_thread;
		if (t == 0 || hm_sampled >= sizeof(hm_samples) / sizeof(hm_samples[0])) continue;
		if (thread_suspend(t) != KERN_SUCCESS) continue;
		arm_thread_state64_t st;
		mach_msg_type_number_t n = ARM_THREAD_STATE64_COUNT;
		if (thread_get_state(t, ARM_THREAD_STATE64, (thread_state_t)&st, &n) == KERN_SUCCESS && hm_sample_thread == t) {
			/* (the frame chain, for the first return address in this plug-in: who called into the system) */
			static uintptr_t lo, hi;
			if (hi == 0) {
				Dl_info me;
				if (dladdr((const void *)hm_sampler, &me)) lo = (uintptr_t)me.dli_fbase, hi = lo + (64u << 20);
			}
			uint64_t by = 0, by2 = 0, fp = __darwin_arm_thread_state64_get_fp(st), lr = __darwin_arm_thread_state64_get_lr(st);
			if (lr >= lo && lr < hi) by = lr;
			for (int d = 0; d < 24 && by2 == 0 && fp != 0 && (fp & 7) == 0; d++) {
				const uint64_t *f = (const uint64_t *)fp;
				const uint64_t ret = f[1] & 0x0000007fffffffffull;
				if (ret >= lo && ret < hi && ret != by) {
					if (by == 0) by = ret;
					else by2 = ret;
				}
				fp = f[0];
			}
			hm_samplesBy[hm_sampled] = by;
			hm_samplesBy2[hm_sampled] = by2;
			{
				uint64_t *k = hm_stacks[hm_sampled];
				uint64_t f2 = __darwin_arm_thread_state64_get_fp(st);
				int d = 0;
				k[d++] = __darwin_arm_thread_state64_get_pc(st);
				k[d++] = __darwin_arm_thread_state64_get_lr(st) & 0x0000007fffffffffull;
				for (; d < 16 && f2 != 0 && (f2 & 7) == 0; d++) {
					const uint64_t *f = (const uint64_t *)f2;
					k[d] = f[1] & 0x0000007fffffffffull;
					f2 = f[0];
				}
				for (; d < 16; d++) k[d] = 0;
			}
			hm_samples[hm_sampled++] = __darwin_arm_thread_state64_get_pc(st);
		}
		thread_resume(t);
	}
	return NULL;
}

/* the samples so far by function, the 12 most, into the log; then from nothing again */
static void
hm_sample_report(void)
{
	static struct { const char *name; unsigned count; } by[256];
	unsigned kinds = 0, total = hm_sampled;

	if (total == 0) return;
	for (unsigned i = 0; i < total; i++) {
		Dl_info info;
		const char *name = dladdr((const void *)hm_samples[i], &info) && info.dli_sname ? info.dli_sname : "?";
		/* (in the system's code: named by the caller of ours it was reached from) */
		static char named[256][160];
		Dl_info caller;
		static uintptr_t mine;
		if (mine == 0) {
			Dl_info me;
			if (dladdr((const void *)hm_sampler, &me)) mine = (uintptr_t)me.dli_fbase;
		}
		if (hm_samplesBy[i] != 0 && (uintptr_t)info.dli_fbase != mine &&
		    dladdr((const void *)hm_samplesBy[i], &caller) && caller.dli_sname) {
			char buf[160];
			Dl_info caller2;
			const char *n2 = hm_samplesBy2[i] != 0 && dladdr((const void *)hm_samplesBy2[i], &caller2) && caller2.dli_sname ? caller2.dli_sname : "";
			snprintf(buf, sizeof(buf), "%.24s <- %.60s <- %.60s", name, caller.dli_sname, n2);
			unsigned k = 0;
			while (k < 256 && named[k][0] != 0 && strcmp(named[k], buf) != 0) k++;
			if (k < 256) {
				if (named[k][0] == 0) strlcpy(named[k], buf, sizeof(named[k]));
				name = named[k];
			}
		}
		unsigned k = 0;
		while (k < kinds && by[k].name != name && strcmp(by[k].name, name) != 0) k++;
		if (k == kinds) {
			if (kinds == 256) continue;
			by[kinds].name = name, by[kinds].count = 0, kinds++;
		}
		by[k].count++;
	}
	for (unsigned r = 0; r < 12 && r < kinds; r++) {
		unsigned best = r;
		for (unsigned k = r + 1; k < kinds; k++) if (by[k].count > by[best].count) best = k;
		const typeof(by[0]) t = by[r]; by[r] = by[best]; by[best] = t;
		hm_print("fps: ... sampled in draw calls: %4.1f%% %s\n", 100.0 * by[r].count / total, by[r].name);
	}
	/* (and inside the two commonest functions of this image, the places: offsets from the image's start, for
	 * llvm-symbolizer against the plug-in's file) */
	for (unsigned r = 0; r < 2 && r < kinds; r++) {
		static struct { uint64_t off; unsigned count; } at[64];
		unsigned places = 0;
		for (unsigned i = 0; i < total; i++) {
			Dl_info info;
			if (!dladdr((const void *)hm_samples[i], &info) || info.dli_sname == NULL || strcmp(info.dli_sname, by[r].name) != 0) continue;
			const uint64_t off = hm_samples[i] - (uint64_t)info.dli_fbase;
			unsigned k = 0;
			while (k < places && at[k].off != off) k++;
			if (k == places) {
				if (places == 64) continue;
				at[places].off = off, at[places].count = 0, places++;
			}
			at[k].count++;
		}
		for (unsigned q = 0; q < 10 && q < places; q++) {
			unsigned best = q;
			for (unsigned k = q + 1; k < places; k++) if (at[k].count > at[best].count) best = k;
			const typeof(at[0]) t = at[q]; at[q] = at[best]; at[best] = t;
			hm_print("fps: ... sampled at: %4.1f%% +%#llx in %.60s\n", 100.0 * at[q].count / total, (unsigned long long)at[q].off, by[r].name);
		}
	}
	{
		char path[64];
		snprintf(path, sizeof(path), "/var/tmp/hakios-samples-%d.bin", getpid());
		FILE *f = fopen(path, "ab");
		if (f != NULL) {
			fseek(f, 0, SEEK_END);
			if (ftell(f) == 0) {
				Dl_info me;
				uint64_t base = dladdr((const void *)hm_sampler, &me) ? (uint64_t)me.dli_fbase : 0;
				fwrite(&base, sizeof(base), 1, f);
			}
			fwrite(hm_stacks, sizeof(hm_stacks[0]), total, f);
			fclose(f);
		}
	}
	{
		uint64_t d[13];
		arcturus_engine_draw_stats(d);
		if (d[0] != 0) {
			hm_print("fps: ... tiled draws %llu: words %.0f a draw, register packets %.1f (kept %.1f), registers held %.1f (place "
				 "missed %.1f), groups looked at %.2f (same words %.2f, same contents %.2f, built %.2f), contents %.0f words, "
				 "to the GPU %.0f words a draw; joined %llu\n", (unsigned long long)d[0], (double)d[1] / d[0], (double)d[2] / d[0],
				 (double)d[3] / d[0], (double)d[4] / d[0], (double)d[5] / d[0], (double)d[6] / d[0], (double)d[7] / d[0],
				 (double)d[8] / d[0], (double)d[9] / d[0], (double)d[12] / d[0], (double)d[10] / d[0], (unsigned long long)d[11]);
		}
		uint64_t b[8], w[8], o[8];
		arcturus_engine_draw_group_stats(b, w, o);
		if (d[0] != 0) {
			char line[512];
			size_t at = 0;
			for (int g = 0; g < 8; g++) {
				at += (size_t)snprintf(line + at, sizeof(line) - at, " g%d %.2f x %.0f (own %.0f)", g, (double)b[g] / d[0],
						       b[g] ? (double)w[g] / b[g] : 0.0, b[g] ? (double)o[g] / b[g] : 0.0);
			}
			hm_print("fps: ... groups built a draw x their words:%s (g7: the static groups set); static registers written elsewhere %llu\n",
				 line, (unsigned long long)arcturus_engine_draw_static_overlap());
		}
		uint32_t regs[24], counts[24];
		const int got = arcturus_engine_draw_changed(regs, counts, 24);
		if (d[0] != 0 && got > 0) {
			char line[1024];
			size_t at = 0;
			for (int k = 0; k < got; k++) at += (size_t)snprintf(line + at, sizeof(line) - at, " %#x:%.2f", regs[k], (double)counts[k] / d[0]);
			hm_print("fps: ... registers written anew a draw:%s\n", line);
		}
		uint32_t loads[256];
		arcturus_engine_draw_loads(loads);
		if (d[0] != 0) {
			char line[1024];
			size_t at = 0;
			for (int k = 0; k < 256; k++) {
				if (loads[k] != 0) at += (size_t)snprintf(line + at, sizeof(line) - at, " %#x:%.2f", k, (double)loads[k] / d[0]);
			}
			hm_print("fps: ... loads a draw by kind:%s\n", line);
		}
	}
	if (hm_draw_faulted_calls != 0) {
		hm_print("fps: ... page faults across draw calls: %llu in %llu calls (%.2f a call)\n", (unsigned long long)hm_draw_faults,
			 (unsigned long long)hm_draw_faulted_calls, (double)hm_draw_faults / (double)hm_draw_faulted_calls);
		hm_draw_faults = hm_draw_faulted_calls = 0;
	}
	hm_sampled = 0;
}

/* the driver's own time in a draw call (the plug-in's and the core's encoding), of the caller's thread */
static void
hm_fps_drew(double seconds, unsigned cpu)
{
	pthread_mutex_lock(&hm_fps.lock);
	hm_fps.drawCpu += seconds;
	hm_fps.drawCalls++;
	if (cpu < 8) {
		hm_fps.drawsOn[cpu]++;
		hm_fps.drawUsOn[cpu] += seconds * 1e6;
	}
	pthread_mutex_unlock(&hm_fps.lock);
}

/* ...and of that, the core's (arcturus_engine_cb_draw*) */
static void
hm_fps_core(double seconds)
{
	pthread_mutex_lock(&hm_fps.lock);
	hm_fps.coreCpu += seconds;
	pthread_mutex_unlock(&hm_fps.lock);
}

/* time a client spent in -waitUntilCompleted: a renderer that waits there cannot draw its next frame meanwhile */
static void
hm_fps_waited(double seconds)
{
	if (!hm_fps_on()) {
		return;
	}
	pthread_mutex_lock(&hm_fps.lock);
	hm_fps.waited += seconds;
	hm_fps.waits++;
	pthread_mutex_unlock(&hm_fps.lock);
}

/* a command buffer's life from its making to -commit (the client's encoding, ours included), and whether it was held
 * for an event it waits on */
static void
hm_fps_encoded(double seconds, BOOL held)
{
	if (!hm_fps_on()) {
		return;
	}
	pthread_mutex_lock(&hm_fps.lock);
	hm_fps.encode += seconds;
	if (seconds > hm_fps.encodeMax) hm_fps.encodeMax = seconds;
	hm_fps.held += held ? 1 : 0;
	pthread_mutex_unlock(&hm_fps.lock);
}

/* Arrival at the serial worker, before waiting for this buffer's own events.
 * Includes time blocked behind earlier reservations and their waits. */
static void
hm_fps_worker(double seconds, BOOL waits)
{
	pthread_mutex_lock(&hm_fps.lock);
	hm_fps.queuedCount++;
	if (waits) hm_fps.eventCount++;
	hm_fps.queuedTime += seconds;
	if (seconds > hm_fps.queuedMax) hm_fps.queuedMax = seconds;
	pthread_mutex_unlock(&hm_fps.lock);
}

static void
hm_fps_commit(double seconds, BOOL inlineTicket)
{
	if (!hm_fps_on()) {
		return;
	}
	pthread_mutex_lock(&hm_fps.lock);
	hm_fps.commit += seconds;
	if (inlineTicket) hm_fps.inlineCount++;
	else hm_fps.directCount++;
	{
		const double now = hm_now(), gap = now - hm_fps.lastCommit;

		if (hm_fps.lastCommit != 0 && gap < 0.25) {
			if (gap <= 0.020) hm_fps.gapsOnTime++;
			else if (gap <= 0.050) hm_fps.gapsLate++;
			else hm_fps.gapsStall++;
		}
		hm_fps.lastCommit = now;
	}
	pthread_mutex_unlock(&hm_fps.lock);
}

/* boot-arg metal_fps=timeline (a diagnostic): each command buffer of the first 400 after the 30th second, as when it was
 * made, committed and completed (ms of this process's clock) and what the GPU spent on it -- where a frame's time goes
 * between the client, the driver and the GPU */
static BOOL
hm_timeline_on(void)
{
	static int on = -1;

	if (on < 0) {
		on = hm_boot_arg_set("metal_fps=timeline");
	}
	return on != 0;
}

static void
hm_timeline(double created, double committed, double completed, double gpu)
{
	static unsigned printed;
	static double first;

	if (first == 0) first = hm_now();
	if (!hm_timeline_on() || created - first < 30.0 || printed >= 400) return;
	printed++;
	hm_print("timeline: made %.1f committed %.1f done %.1f gpu %.2f\n", created * 1e3, committed * 1e3, completed * 1e3, gpu * 1e3);
}

- (void)hakiosTraceDone
{
	if (_sg) hm_sg_done(_sg, _cb);
}

- (void)hakiosTraceTarget:(arcturus_engine_texture *)texture
{
	if (!_sg || !texture) return;
	const unsigned sid = arcturus_engine_texture_iosurface(texture);
	if (!sid) return;
	unsigned old = __atomic_load_n(&_sg->sid, __ATOMIC_RELAXED);
	while (old != sid && old != UINT32_MAX &&
	    !__atomic_compare_exchange_n(&_sg->sid, &old, hm_sg_target(old, sid), false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

/* A failed commit can deliver completion on the submitting thread. Release
 * the head before running application handlers, which may reenter this queue.
 * No queue or buffer lock is held across the call into the engine. */
- (void)hakiosPublishInline
{
	if (!arc_claim_submission(&_inlinePending)) return;
	dispatch_semaphore_signal(_sent);
	[self hakiosDeliverScheduled];
	[_queue hakiosWithdraw:&_ticket];
}

static void
hm_cost_emit(const char *line)
{
	hm_print("%s\n", line);
}

static void
hm_completed(arcturus_engine_cb *cb, void *context)
{
	ArcturusCommandBuffer *self = (ArcturusCommandBuffer *)context;
	if (hm_seed_stats) hm_seed_first(cb);
	if (hm_sg) [self hakiosTraceDone];
	if (hm_poster) hm_poster_completed(cb);
	const BOOL needTime = hm_fps_on() || hm_timeline_on() || hm_touch_lat_on();
	const double now = needTime ? hm_now() : 0.0;

	if (hm_timeline_on()) {
		hm_timeline([self hakiosCreatedAt], [self hakiosCommittedAt], now, (double)arcturus_engine_cb_gpu_nanoseconds(cb) / 1e9);
	}
	if (hm_touch_lat_on()) {
		fprintf(stderr, "tl: M made %.0f committed %.0f done %.0f gpu %.0f\n", [self hakiosCreatedAt] * 1e6,
			[self hakiosCommittedAt] * 1e6, now * 1e6, (double)arcturus_engine_cb_gpu_nanoseconds(cb) / 1e3);
	}
	if (hm_cover || hm_cover_probe) arcturus_engine_cb_log_cover(cb, hm_cost_emit);
	if (hm_pass_time) arcturus_engine_cb_log_pass_clock(cb, hm_cost_emit);
	if (hm_same_probe) arcturus_engine_cb_log_same(cb, hm_cost_emit);
	if (hm_same_skip) arcturus_engine_cb_log_same_skip(cb, hm_cost_emit);
	if (hm_glass) arcturus_engine_cb_log_glass(cb, hm_cost_emit);
	if (!hm_cover_probe && hm_frame_map) arcturus_engine_cb_log_frame_map(cb, hm_cost_emit);
	else if (!hm_cover_probe && hm_cost_epoch) arcturus_engine_cb_log_submit_cost(cb, hm_cost_emit);
	if (hm_gmem_scroll) {
		unsigned rejected = 0;
		uint64_t strips = 0, compact = 0;
		unsigned changed = arcturus_engine_cb_scroll_stats(cb, &rejected, &strips, &compact);
		if (changed || rejected) {
			static unsigned total;
			unsigned first = __atomic_fetch_add(&total, changed + rejected, __ATOMIC_RELAXED);
			if (first < 8 || (first >> 6) != ((first + changed + rejected) >> 6) ||
			    (hm_frame_map && hm_cost_window(hm_cost_epoch, hm_cost_next, hm_now_us()))) {
				uint32_t q = 0;
				(void)arcturus_engine_cb_observe(cb, &q);
				hm_print("gmem-scroll: completed q=%u changed=%u rejected=%u clip_bins=%llu/%llu\n",
				    q, changed, rejected, (unsigned long long)strips, (unsigned long long)compact);
			}
		}
	}
	if (hm_gmem_grid) {
		unsigned count = arcturus_engine_cb_grid_changes(cb);
		if (count) {
			static unsigned total;
			unsigned first = __atomic_fetch_add(&total, count, __ATOMIC_RELAXED);
			if (first < 8 || (first >> 6) != ((first + count) >> 6) ||
			    (hm_frame_map && hm_cost_window(hm_cost_epoch, hm_cost_next, hm_now_us()))) {
				uint32_t q = 0;
				(void)arcturus_engine_cb_observe(cb, &q);
				hm_print("gmem-grid: completed q=%u passes=%u total=%u tiles=44->40\n", q, count, first + count);
			}
		}
	}
	if (hm_gmem_heavy || hm_gmem_native) arcturus_engine_cb_log_gmem_heavy(cb, hm_gmem_heavy_completed);
	if (hm_passlog_active()) {
		arcturus_engine_cb_log_passes(cb, hm_passlog.minUs, hm_passlog.draws, hm_passlog_emit, NULL);
	}
	if (hm_small_clear) {
		static unsigned long long total[2];
		unsigned n[2];
		arcturus_engine_cb_small_clear(cb, &n[0], &n[1]);
		for (unsigned i = 0; i < 2; ++i) {
			if (!n[i]) continue;
			unsigned long long was = __atomic_fetch_add(&total[i], n[i], __ATOMIC_RELAXED), now = was + n[i];
			if (!was || __builtin_clzll(was) != __builtin_clzll(now))
				hm_print("small-clear: %s=%llu\n", i ? "head" : "alone", now);
		}
	}
	if (hm_clear_around) {
		static unsigned heavy, light;
		const arcturus_clear_around a = arcturus_engine_cb_clear_around(cb);
		if (a.passes) {
			const unsigned n = __atomic_add_fetch(a.passes >= 16 ? &heavy : &light, 1, __ATOMIC_RELAXED);
			if (n <= (a.passes >= 16 ? 128u : 8u) || !(n & 255))
				hm_print("clear-around: n=%u passes=%llu asked=%llu cleared=%llu hit=%llu empty=%llu route=%llu state=%llu shader=%llu alias=%llu source=%llu busy=%llu shape=%llu cost=%llu moved=%llu\n",
				    n, a.passes, a.asked, a.cleared, a.accepted, a.empty, a.route, a.state, a.shader, a.alias, a.source, a.busy, a.shape, a.cost, a.moved);
		}
	}
	if (hm_pass_merge) hm_merge_note(cb);
	if (hm_fps_on()) {
		hm_fps_note(NO, (double)arcturus_engine_cb_gpu_nanoseconds(cb) / 1e9, now - [self hakiosCommittedAt], cb);
	}
	/* arcturus-engine's queue thread has no autorelease pool of its own, and the NSError built here and whatever a
	 * handler autoreleases would otherwise leak, silently, once per command buffer */
	@autoreleasepool {
		if (hm_inline) [self hakiosPublishInline];
		[self hakiosCompletedNow];
	}
	[self release];
}

- (void)hakiosTurnAtCommit:(id)texture
{
	if (_turned == nil) _turned = [[NSMutableArray alloc] init];
	if (![_turned containsObject:texture]) [_turned addObject:texture];
}

/* a line about the queue's recorder every five seconds (metal_recorder) */
static void
hm_recorder_line(ArcturusCommandQueue *queue)
{
	char line[256];

	if (hm_recorder && arcturus_engine_queue_recorder_line([queue hakiosQueue], line, sizeof(line))) hm_print("%s\n", line);
}

- (void)commit
{
	HM_MAIN_TIMED("commit");
	BOOL met = YES;
	const uint32_t start = _sg ? hm_sg_now() : 0;

	@synchronized (self) {
		if (_committed) {
			HM_ONCE("a command buffer was committed twice; ArcturusEngine ignores duplicate commits\n");
			return;
		}
		for (NSArray *w in _waits) {
			met = met && [[w objectAtIndex:0] hakiosReached:[[w objectAtIndex:1] unsignedLongLongValue]];
		}
		if (_enqueued || [_queue hakiosReserve:&_ticket required:!met]) {
			_sent = dispatch_semaphore_create(0);
			if ([_scheduled count]) {
				_scheduledGroup = dispatch_group_create();
				dispatch_group_enter(_scheduledGroup);
			}
		}
		if (_sg) {
			_sg->commit = start;
			_sg->caller = hm_sg_tid();
			_sg->handlers = (unsigned)[_scheduled count];
			_sg->waits = (unsigned)[_waits count];
			_sg->signals = (unsigned)[_signals count];
		}
		_committed = YES;
	}
	const BOOL trackCommitTime = hm_fps_on() || hm_timeline_on() || hm_touch_lat_on() || hm_canary_on();
	_committedAt = trackCommitTime ? hm_now() : 0.0;
	if (hm_canary_on()) {
		/* (metal_canary: registers a draw's other words wrote that its static group holds -- appendGrouped's invariant, 0) */
		/* (and kGmemVerifyStatics, on with the canary: draws whose static group held other words than their own) */
		static double lastSaid;
		static uint64_t overlap, checked, mismatched;
		static char first[600];
		uint64_t c = 0;
		char f[600];
		overlap += arcturus_engine_draw_static_overlap();
		f[0] = 0;
		mismatched += arcturus_engine_draw_static_mismatch(&c, f, sizeof(f));
		checked += c;
		if (first[0] == 0 && f[0] != 0) memcpy(first, f, sizeof(first));
		if (_committedAt - lastSaid >= 5.0) {
			lastSaid = _committedAt;
			hm_print("statics: %llu registers written both in a static group and in the draw's other groups so far; %llu of %llu draws "
				 "found a static group of other words than their own%s%s\n", (unsigned long long)overlap, (unsigned long long)mismatched,
				 (unsigned long long)checked, first[0] ? ": " : "", first);
			first[0] = 0;
		}
	}
	_commitSeq = __atomic_add_fetch(&hm_commit_seq, 1, __ATOMIC_RELAXED);
	if (_canaryCount != 0) [self hakiosCanaryCommit];
	/* each turned framebuffer drawn into, laid into its surface by the 2D engine after everything that drew it */
	for (ArcturusTexture *t in _turned) {
		[t hakiosTurnInto:_cb];
	}
	[self retain];
	const BOOL here = hm_inline && _enqueued && _sent != NULL &&
	    [_queue hakiosCanSubmitHere:&_ticket waits:[_waits count] != 0];
	if (hm_fps_on()) {
		hm_fps_encoded(_committedAt - _createdAt, _sent != NULL && !here);
	}
	if (here) {
		static unsigned logged;
		if (__atomic_load_n(&logged, __ATOMIC_RELAXED) < 4) {
			const unsigned n = __atomic_add_fetch(&logged, 1u, __ATOMIC_RELAXED);
			if (n <= 4) hm_print("queue: caller submit %u\n", n);
		}
		[self retain];
		__atomic_store_n(&_inlinePending, 1u, __ATOMIC_RELEASE);
		const double began = hm_fps_on() ? hm_now() : 0.0;
		if (_sg) { _sg->route = 'i'; _sg->issue = hm_sg_now(); }
		arcturus_engine_cb_commit(_cb, hm_completed, self);
		if (began != 0.0) hm_fps_commit(hm_now() - began, YES);
		hm_recorder_line(_queue);
		[self hakiosPublishInline];
		[self release];
		return;
	}
	if (_sent != NULL) {
		/* Submit in reservation order once every event this buffer waits for has arrived. */
		NSArray *waits = [_waits copy];

		_wasHeld = YES;
		[self retain];
		const double heldAt = hm_now();
		const BOOL ownWait = !met;
		[_queue hakiosReady:&_ticket commit:^{
			if (hm_fps_on()) hm_fps_worker(hm_now() - heldAt, [waits count] != 0);
			for (NSArray *w in waits) {
				[[w objectAtIndex:0] hakiosWaitFor:[[w objectAtIndex:1] unsignedLongLongValue]];
			}
			{
				/* (how often and how long the GPU gets a command buffer later than its commit: whatever was shown meanwhile
				 * did not have it -- metal_canary says each one) */
				static unsigned held;
				const unsigned n = __atomic_add_fetch(&held, 1, __ATOMIC_RELAXED);
				if (hm_canary_on() && (n <= 60 || (n & (n - 1)) == 0)) {
					NSString *cl = [self label];
					hm_print("held: command buffer \"%s\" (queue \"%s\") reached the GPU %.1f ms after its commit, %s %lu event "
						 "values (%u so)\n", cl != nil ? [cl UTF8String] : "", [_queue label] != nil ? [[_queue label] UTF8String] : "",
						 (hm_now() - heldAt) * 1000, ownWait ? "waiting itself for" : "behind a held one; its own waits",
						 (unsigned long)[waits count], n);
				}
			}
			[waits release];
			if (_sg) { _sg->route = 'w'; _sg->issue = hm_sg_now(); }
			arcturus_engine_cb_commit(_cb, hm_completed, self);
			dispatch_semaphore_signal(_sent);
			[self hakiosDeliverScheduled];
			[self release];
		}];
		return;
	}
	{
		const double began = hm_fps_on() ? hm_now() : 0.0;

		if (_sg) { _sg->route = 'd'; _sg->issue = hm_sg_now(); }
		arcturus_engine_cb_commit(_cb, hm_completed, self);
		if (began != 0.0) hm_fps_commit(hm_now() - began, NO);
		hm_recorder_line(_queue);
	}
	if (_canaryCount != 0) {
		const uint32_t fence = arcturus_engine_cb_fence(_cb);
		arcturus_engine_queue *q = [_queue hakiosQueue];
		const double now = hm_now();

		pthread_mutex_lock(&hm_reuse_lock);
		for (unsigned k = 0; k < _canaryCount && fence != 0; k++) {
			const void *b = (const void *)_canary[k].buffer;
			const uint64_t o = _canary[k].offset;
			const unsigned slot = (unsigned)(((uintptr_t)b >> 4) * 2654435761u ^ (o >> 4) * 40503u) % HM_REUSE_SLOTS;
			if (hm_reuse[slot].buffer == b && hm_reuse[slot].offset == o && hm_reuse[slot].fence != 0 && hm_reuse[slot].fence != fence) {
				hm_reuse_checked++;
				/* (the same bytes bound again, unchanged -- a table -- is no reuse at all) */
				if (hm_reuse[slot].hash != _canary[k].hash &&
				    !arcturus_engine_queue_fence_passed(hm_reuse[slot].queue, hm_reuse[slot].fence)) {
					const unsigned n = ++hm_reuse_racing;
					if (n <= 30 || (n & (n - 1)) == 0) {
						NSString *bl = [(id<MTLBuffer>)_canary[k].buffer label];
						hm_print("reuse: %s buffer %u's bytes at %llu (%s) written for submission %u while submission %u, which "
							 "binds them too and was committed %.1f ms ago, is not done on the GPU (%u so, of %u checked)\n",
							 _canary[k].stage ? "fragment" : "vertex", _canary[k].index, o, bl != nil ? [bl UTF8String] : "no label",
							 fence, hm_reuse[slot].fence, (now - hm_reuse[slot].at) * 1000, n, hm_reuse_checked);
					}
				}
			}
			hm_reuse[slot].buffer = b, hm_reuse[slot].offset = o, hm_reuse[slot].fence = fence, hm_reuse[slot].queue = q;
			hm_reuse[slot].hash = _canary[k].hash;
			hm_reuse[slot].at = now;
		}
		pthread_mutex_unlock(&hm_reuse_lock);
	}
	{
		const unsigned k = hm_depth_limit();
		id older = nil;

		if (k != 0) {
			pthread_mutex_lock(&hm_depth_lock);
			const unsigned slot = hm_depth_at % (k + 1);
			older = hm_depth_ring[slot];          /* the one committed K + 1 commits ago (taken over: released below) */
			hm_depth_ring[slot] = [self retain];
			hm_depth_at++;
			pthread_mutex_unlock(&hm_depth_lock);
		}
		if (older != nil) {
			const double began = hm_now();
			BOOL waited = NO;
			while ([(id<MTLCommandBuffer>)older status] < MTLCommandBufferStatusCompleted && hm_now() - began < 0.1) {
				waited = YES;
				usleep(200);
			}
			if (waited) {
				const unsigned n = __atomic_add_fetch(&hm_depth_waits, 1, __ATOMIC_RELAXED);
				hm_depth_waited += hm_now() - began;
				if ((n & (n - 1)) == 0) {
					hm_print("depth: %u commits waited for the GPU to come within %u command buffers, %.1f ms each\n", n, k,
						 hm_depth_waited * 1000 / n);
				}
			}
			[older release];
		}
	}
	[self hakiosDeliverScheduled];
}

/* abstract in _MTLCommandBuffer (its body is doesNotRecognizeSelector:), so inheriting it aborts. The deadline is
 * for a GPU scheduler to order by; there is one ring here and nothing to tell, but the COMMIT must happen: a late
 * frame is a late frame, a frame never committed is a daemon waiting for ever. */
- (void)commitWithDeadline:(NSUInteger)deadline
{
	(void)deadline;
	HM_ONCE("a command buffer was committed with a deadline; one ring, no scheduler to tell: committed, deadline not promised\n");
	[self commit];
}

/* Pair a wait with publication of the submission semaphore and handler group by -commit. */
- (BOOL)hakiosCommitStarted
{
	@synchronized (self) { return _committed; }
}

/* A scheduled handler can call a wait itself. Never wait for its own serial delivery queue. */
- (void)hakiosWaitScheduledHandlers
{
	if (_scheduledGroup && dispatch_get_specific(&hm_delivery_key) != _queue) {
		dispatch_group_wait(_scheduledGroup, DISPATCH_TIME_FOREVER);
	}
}

- (void)waitUntilScheduled
{
	HM_MAIN_TIMED("waitUntilScheduled");
	if (![self hakiosCommitStarted]) {
		HM_ONCE("a command buffer was waited on for scheduling before it was committed; ArcturusEngine returns "
			"immediately\n");
		return;
	}
	/*
	 * Not "committed, so scheduled": a commit held for an event goes to the GPU from the queue's serial queue later
	 * (_sent), and with deferred recording even an immediate one is only posted to the queue's recording thread. A
	 * caller that hands the drawing on after this -- CoreAnimation does with an app's snapshot -- had another queue's
	 * frame reach the kernel first and show the picture half drawn: the first frames of an app's close, the card's
	 * lower part missing below a straight line (30.11, filmed; the switcher's snapshot without its title, 29.11, the
	 * same race seen from the processor's side). So: until the commit has run and reached the kernel.
	 */
	if (hm_sched_old() && _sent == NULL) {
		return;
	}
	if (_sent != NULL) {
		dispatch_semaphore_wait(_sent, DISPATCH_TIME_FOREVER);
		dispatch_semaphore_signal(_sent);
	}
	arcturus_engine_cb_wait_scheduled(_cb);
	[self hakiosWaitScheduledHandlers];
}

- (void)waitUntilCompleted
{
	HM_MAIN_TIMED("waitUntilCompleted");
	if (![self hakiosCommitStarted]) {
		HM_ONCE("a command buffer was waited on before it was committed; ArcturusEngine returns immediately\n");
		return;
	}
	if (_sent != NULL) {
		/* a held commit: first that it has reached the GPU (passed on to the next waiter) */
		dispatch_semaphore_wait(_sent, DISPATCH_TIME_FOREVER);
		dispatch_semaphore_signal(_sent);
	}
	{
		const double began = hm_now();

		arcturus_engine_cb_wait(_cb);   /* returns after the completion callback has run: the handlers are delivered by then */
		[self hakiosWaitScheduledHandlers];
		hm_fps_waited(hm_now() - began);
	}
}

/* --- handlers --- */

/* where a handler runs: on the completion queue the daemon named, if it named one, else right here */
- (void)hakiosDeliver:(MTLCommandBufferHandler)handler
{
	dispatch_queue_t queue = [_queue hakiosCompletionQueue];

	if (queue != nil) {
		dispatch_async(queue, ^{ handler((id<MTLCommandBuffer>)self); });   /* the block retains the buffer and the handler */
		return;
	}
	handler((id<MTLCommandBuffer>)self);
}

/* Mark the block itself on its final delivery queue. Enclosing
 * hakiosDeliver: instead would time dispatch_async, not its callback. */
- (void)hakiosDeliver:(MTLCommandBufferHandler)handler sgKind:(char)kind queued:(uint32_t)queued
{
	if (!_sg) {
		[self hakiosDeliver:handler];
		return;
	}
	const uint32_t dispatched = hm_sg_now();
	[self hakiosDeliver:^(id<MTLCommandBuffer> delivered) {
		struct hm_sg_call *h = hm_sg_enter(_sg, _cb, kind, queued, dispatched);
		@try {
			handler(delivered);
		} @finally {
			hm_sg_leave(h);
		}
	}];
}

- (void)hakiosDeliverScheduled
{
	NSArray *scheduled;

	@synchronized (self) {
		scheduled = _scheduled;
		_scheduled = nil;
	}
	if ([scheduled count] == 0) {
		[scheduled release];
		return;
	}
	const uint32_t queued = _sg ? hm_sg_now() : 0;
	if (hm_sched_old() && !_scheduledGroup) {
		for (id handler in scheduled) {
			[self hakiosDeliver:(MTLCommandBufferHandler)handler sgKind:'o' queued:queued];
		}
		[scheduled release];
		return;
	}
	/* (once the commit has reached the kernel, as -waitUntilScheduled waits for: off this thread, which a deferred
	 * recording leaves free to go on, and in order with whatever the handlers tell) */
	[self retain];
	dispatch_queue_t delivery = _scheduledGroup ? [_queue hakiosScheduleDelivery] : dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0);
	dispatch_async(delivery, ^{
		arcturus_engine_cb_wait_scheduled(_cb);
		for (id handler in scheduled) {
			[self hakiosDeliver:(MTLCommandBufferHandler)handler sgKind:'s' queued:queued];
		}
		[scheduled release];
		if (_scheduledGroup) dispatch_group_leave(_scheduledGroup);
		[self release];
	});
}

- (void)hakiosCompletedNow
{
	NSArray *completed;

	if (hm_canary_on() && _commitSeq != 0) {
		uint64_t max = __atomic_load_n(&hm_completed_max_seq, __ATOMIC_RELAXED);
		if (_commitSeq < max) {
			const unsigned n = __atomic_add_fetch(&hm_completed_out_of_order, 1, __ATOMIC_RELAXED);
			if (n <= 20 || (n & (n - 1)) == 0) {
				NSString *ql = [_queue label];
				hm_print("canary: commit %llu completes after commit %llu's has (%u so); %s, %lu event waits, queue \"%s\", "
					 "%.1f ms after its commit\n", _commitSeq, max, n, _wasHeld ? "HELD for an event" : "not held",
					 (unsigned long)[_waits count], ql != nil ? [ql UTF8String] : "", (hm_now() - _committedAt) * 1000);
			}
		}
		while (max < _commitSeq && !__atomic_compare_exchange_n(&hm_completed_max_seq, &max, _commitSeq, NO, __ATOMIC_RELAXED,
									 __ATOMIC_RELAXED)) {
		}
	}
	if (_canaryCount != 0) [self hakiosCanaryCheck];
	if (_shotCount != 0) [self hakiosShotsWrite];

	[self error];   /* built now, on the completing thread, so that a handler reading -error gets the sentence */
	/* the events this buffer signals, now that its work is done: before its handlers, which may read them */
	for (NSArray *sg in _signals) {
		[[sg objectAtIndex:0] hakiosSignal:[[sg objectAtIndex:1] unsignedLongLongValue]];
	}
	@synchronized (self) {
		completed = _completed;
		_completed = nil;
		_completedTaken = YES;
	}
	for (id handler in completed) {
		[self hakiosDeliver:(MTLCommandBufferHandler)handler sgKind:'c' queued:(_sg ? hm_sg_now() : 0)];
	}
	[completed release];
	[self hakiosPaySlot];
}

/*
 * boot-arg metal_handlers=1 (a diagnostic): each different handler a process puts on its command buffers, said once --
 * the block's function and the three calls that added it, as unslid addresses of the shared cache (ipsw dyld a2s names
 * them) or IMAGE+OFFSET -- so that what the window server does when a frame's GPU work is scheduled or done can be read.
 * (iOS 27.2's window server: MetalContext::prepare_new_command_buffer's block counts completed buffers,
 * MetalContext::flush's reads GPUStartTime and GPUEndTime, MetalContext::delete_image's is a scheduled one.)
 */
extern const void *_dyld_get_shared_cache_range(size_t *length);

static void
hm_where(char *out, size_t size, uintptr_t address)
{
	size_t length = 0;
	const uintptr_t cache = (uintptr_t)_dyld_get_shared_cache_range(&length);
	Dl_info info;

	if (address >= cache && address < cache + length) {
		snprintf(out, size, " %lx", (unsigned long)(address - cache + 0x180000000UL));
	} else if (dladdr((const void *)address, &info) != 0 && info.dli_fname != NULL) {
		const char *base = strrchr(info.dli_fname, '/');

		snprintf(out, size, " %s+%lx", base != NULL ? base + 1 : info.dli_fname, (unsigned long)(address - (uintptr_t)info.dli_fbase));
	} else {
		snprintf(out, size, " ?%lx", (unsigned long)address);
	}
}

static void
hm_note_handler(const char *kind, id handler)
{
	static int on = -1;
	static uintptr_t seen[96];
	static unsigned count;
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	void *frames[5];
	char line[512];
	size_t at;
	uintptr_t invoke, key;
	int n;

	if (on < 0) {
		on = hm_boot_arg_set("metal_handlers=1");
	}
	if (!on || handler == NULL) {
		return;
	}
	invoke = (uintptr_t)ptrauth_strip(((void **)(__bridge void *)handler)[2], ptrauth_key_function_pointer);
	n = backtrace(frames, 5);
	key = invoke ^ (uintptr_t)kind ^ (n > 2 ? (uintptr_t)frames[2] : 0);
	pthread_mutex_lock(&lock);
	for (unsigned i = 0; i < count; i++) {
		if (seen[i] == key) {
			pthread_mutex_unlock(&lock);
			return;
		}
	}
	if (count < sizeof(seen) / sizeof(seen[0])) {
		seen[count++] = key;
	}
	pthread_mutex_unlock(&lock);
	at = (size_t)snprintf(line, sizeof(line), "handler: %s, its function", kind);
	hm_where(line + at, sizeof(line) - at, invoke);
	at += strlen(line + at);
	at += (size_t)snprintf(line + at, sizeof(line) - at, "; added from");
	for (int i = 2; i < n && at < sizeof(line) - 40; i++) {
		hm_where(line + at, sizeof(line) - at, (uintptr_t)ptrauth_strip(frames[i], ptrauth_key_return_address));
		at += strlen(line + at);
	}
	hm_print("%s\n", line);
}

/* A handler added once the stage it is about has passed is delivered at once rather than dropped: Metal calls that
 * undefined, and losing it would be exactly the kind of silence this file exists to stop having. */
- (void)addScheduledHandler:(MTLCommandBufferHandler)handler
{
	if (handler == NULL) {
		return;
	}
	hm_note_handler("scheduled", handler);
	@synchronized (self) {
		if (!_committed) {
			if (_scheduled == nil) {
				_scheduled = [[NSMutableArray alloc] init];
			}
			[_scheduled addObject:[[handler copy] autorelease]];
			return;
		}
	}
	[self hakiosDeliver:handler sgKind:'l' queued:(_sg ? hm_sg_now() : 0)];
}

- (void)addCompletedHandler:(MTLCommandBufferHandler)handler
{
	if (handler == NULL) {
		return;
	}
	hm_note_handler("completed", handler);
	/* (whether the completion has taken the handlers, and not the status: the status waits for a deferred commit, whose
	 * failure completes the buffer on the recording thread under this lock -- see -error) */
	@synchronized (self) {
		if (!_completedTaken) {
			if (_completed == nil) {
				_completed = [[NSMutableArray alloc] init];
			}
			[_completed addObject:[[handler copy] autorelease]];
			return;
		}
	}
	[self hakiosDeliver:handler sgKind:'x' queued:(_sg ? hm_sg_now() : 0)];
}

/* --- presenting --- */

/* Metal's definition is a scheduled handler that sends the drawable -present (MTLCommandBuffer.h): its display then
 * waits for the GPU's work on the surface before it shows it. Nothing here waits so: the compositor and the display
 * read the surface as soon as it is presented, and a drawable presented when its buffer was merely scheduled was
 * shown half resolved -- sokol's clear sample, a band of black rows in some frames. So it is presented when the
 * buffer has COMPLETED, which is what Metal's display waits for anyway; the drawable is kept until then */
- (void)presentDrawable:(id)drawable
{
	if (drawable == nil) {
		return;
	}
	if (![drawable respondsToSelector:@selector(present)]) {
		hm_print("refused: -presentDrawable: of a %s, which does not answer -present; nothing is presented\n", class_getName(object_getClass(drawable)));
		return;
	}
	[drawable retain];
	[self addCompletedHandler:^(id<MTLCommandBuffer> cb) {
		(void)cb;
		[drawable present];
		[drawable release];
		hm_fps_note(YES, 0, 0, NULL);
	}];
}

- (void)presentDrawable:(id)drawable atTime:(CFTimeInterval)time
{
	(void)time;
	[self presentDrawable:drawable];
}

- (void)presentDrawable:(id)drawable afterMinimumDuration:(CFTimeInterval)duration
{
	(void)duration;
	[self presentDrawable:drawable];
}

/* MTLEvent orders work across command buffers and queues (ArcturusEvent): a signal is applied when this buffer
 * completes, a wait holds the buffer back from the GPU until the value has come. An event of another kind -- another
 * device's, another process's handle -- has no value here to wait for, and fails the buffer by name. */
- (void)encodeSignalEvent:(id)event value:(uint64_t)value
{
	if (![event isKindOfClass:[ArcturusEvent class]]) {
		hm_print("refused: a signal of a %s, not an event of this device; the command buffer is failed\n", class_getName(object_getClass(event)));
		arcturus_engine_cb_refuse(_cb, "a signal of an event that is not this device's");
		return;
	}
	if (_signals == nil) _signals = [[NSMutableArray alloc] init];
	[_signals addObject:@[ event, @(value) ]];
}

- (void)encodeWaitForEvent:(id)event value:(uint64_t)value
{
	if (![event isKindOfClass:[ArcturusEvent class]]) {
		hm_print("refused: a wait for a %s, not an event of this device; the command buffer is failed\n", class_getName(object_getClass(event)));
		arcturus_engine_cb_refuse(_cb, "a wait for an event that is not this device's");
		return;
	}
	if (_waits == nil) _waits = [[NSMutableArray alloc] init];
	[_waits addObject:@[ event, @(value) ]];
}

/* Sent by the window server to every command buffer it makes (78 unrecognized-selector aborts in one boot): declared on
 * IOGPUMetalCommandBuffer, a class and not a protocol. Protected content is memory the GPU reads and the processor
 * cannot, which this port has none of, so the value is kept and not honoured -- the window server asks for it on
 * buffers that carry no protected content at all. */
- (void)setProtectionOptions:(NSUInteger)options
{
	if (options != 0 && _protectionOptions != options) {
		HM_ONCE("a command buffer was asked for protection options %lu; there is no protected memory here, so the "
			"request is kept and not honoured\n", (unsigned long)options);
	}
	_protectionOptions = options;
}

- (NSUInteger)protectionOptions { return _protectionOptions; }

/* iOS 26 and 27: CA::OGL::MetalContext::start_command_buffer names the tasks a command buffer's GPU time is billed to
 * (memory and energy accounting, Apple's GPU driver), on every command buffer of the window server; declared by no
 * protocol, so the forwarder raised and backboardd ended at its first frame (iOS 27.2: 5 times in 180 s). There is no
 * such accounting here: the tasks are not kept. */
- (void)setResponsibleTaskIDs:(const unsigned int *)ids count:(NSUInteger)count
{
	(void)ids;
	HM_ONCE("command buffers name %lu responsible task(s) for their GPU time; there is no accounting of it here\n",
		(unsigned long)count);
}

@end

/* ============================================================================================================
 * The blit encoder: copy and fill, by the GPU's command processor
 * ============================================================================================================ */

@implementation ArcturusBlitCommandEncoder

+ (void)load
{
	hm_adopt(self, @protocol(MTLBlitCommandEncoder), "MTLBlitCommandEncoder");
}

HM_REFUSES_OUT_LOUD

- (instancetype)initWithHakiosCommandBuffer:(ArcturusCommandBuffer *)commandBuffer
{
	self = [super initWithCommandBuffer:commandBuffer];   /* retains the buffer; -endEncoding gives it back */
	if (self == nil) {
		return nil;
	}
	_commandBuffer = commandBuffer;
	return self;
}

- (id)device { return [_commandBuffer device]; }

/* a buffer of another device, or an object standing in for one, cannot be bound here; said by name */
static arcturus_engine_buffer *
hm_buffer_of(id self, id object, const char *what, BOOL upload)
{
	if (object == nil) {
		hm_print("refused: a blit on %s without a %s buffer\n", class_getName(object_getClass(self)), what);
		return NULL;
	}
	if (![object isKindOfClass:[ArcturusBuffer class]]) {
		hm_print("refused: the %s buffer is a %s, not a buffer of this device\n", what, class_getName(object_getClass(object)));
		return NULL;
	}
	return upload ? [(ArcturusBuffer *)object hakiosUploadSource] : [(ArcturusBuffer *)object hakiosBufferFor:"blit-write"];
}

- (void)copyFromBuffer:(id)source sourceOffset:(NSUInteger)sourceOffset toBuffer:(id)destination
     destinationOffset:(NSUInteger)destinationOffset size:(NSUInteger)size
{
	arcturus_engine_buffer *from = hm_buffer_of(self, source, "source", source != destination);
	arcturus_engine_buffer *to = hm_buffer_of(self, destination, "destination", NO);
	arcturus_engine_cb *cb = [_commandBuffer hakiosCommandBuffer];

	if (from == NULL || to == NULL) {
		arcturus_engine_cb_refuse(cb, "a buffer copy named a buffer that is not this device's");
		return;
	}
	if (arcturus_engine_cb_copy(cb, from, sourceOffset, to, destinationOffset, size) != 0) {
		hm_print("refused: a copy of %lu bytes: %s\n", (unsigned long)size, arcturus_engine_error());   /* the buffer ends in error */
	}
}

- (void)fillBuffer:(id)buffer range:(NSRange)range value:(uint8_t)value
{
	arcturus_engine_buffer *target = hm_buffer_of(self, buffer, "fill", NO);
	arcturus_engine_cb *cb = [_commandBuffer hakiosCommandBuffer];

	if (target == NULL) {
		arcturus_engine_cb_refuse(cb, "a fill named a buffer that is not this device's");
		return;
	}
	if (arcturus_engine_cb_fill(cb, target, range.location, range.length, value) != 0) {
		hm_print("refused: a fill of %lu bytes: %s\n", (unsigned long)range.length, arcturus_engine_error());
	}
}

/* Correct as nothing, and a statement about this device rather than a shortcut: a fence orders passes within a queue,
 * and this queue runs every command buffer, and every command in it, in order -- arcturus-engine invalidates the GPU's
 * caches before a dispatch and flushes them after it, so what a blit wrote is what the next dispatch reads. */
- (void)updateFence:(id)fence  { (void)fence; }
- (void)waitForFence:(id)fence { (void)fence; }

/* a texture of this device, or a refusal by name (the command buffer ends in error) */
static arcturus_engine_texture *
hm_blit_access(arcturus_engine_cb *cb, id object, const char *what, BOOL uploadSource)
{
	if (object == nil || ![object isKindOfClass:[ArcturusTexture class]]) {
		char why[160];

		snprintf(why, sizeof(why), "a texture copy's %s is %s, not a texture of this device", what,
			 object != nil ? class_getName(object_getClass(object)) : "nil");
		hm_print("refused: %s\n", why);
		arcturus_engine_cb_refuse(cb, why);
		return NULL;
	}
	if (hm_trace_row) hm_trace_surface_use(object, what);
	arcturus_engine_texture *texture = uploadSource ? [(ArcturusTexture *)object hakiosBlitSource] :
	    [(ArcturusTexture *)object hakiosTexture];
	if (!texture) arcturus_engine_cb_refuse(cb, "no writable blit texture");
	return texture;
}

static arcturus_engine_texture *
hm_blit_texture(arcturus_engine_cb *cb, id object, const char *what)
{
	return hm_blit_access(cb, object, what, NO);
}

/* Texture copies are arcturus-engine's 2D engine (arcturus_engine_cb_blit: turnip's r2d copy, one pixel format, texel for
 * texel). One slice is what a texture here has; a region with depth other than 1 is refused by name. */
- (void)copyFromTexture:(id)sourceTexture sourceSlice:(NSUInteger)sourceSlice sourceLevel:(NSUInteger)sourceLevel
	   sourceOrigin:(MTLOrigin)sourceOrigin sourceSize:(MTLSize)sourceSize toTexture:(id)destinationTexture
       destinationSlice:(NSUInteger)destinationSlice destinationLevel:(NSUInteger)destinationLevel
      destinationOrigin:(MTLOrigin)destinationOrigin
{
	arcturus_engine_cb *cb = [_commandBuffer hakiosCommandBuffer];
	arcturus_engine_texture *from, *to;
	if (hm_upload_view) {
		/* A second view of the same buffer may itself promote it. */
		to = hm_blit_texture(cb, destinationTexture, "destination");
		from = to ? hm_blit_access(cb, sourceTexture, "source", sourceTexture != destinationTexture) : NULL;
	} else {
		from = hm_blit_texture(cb, sourceTexture, "source");
		to = from ? hm_blit_texture(cb, destinationTexture, "destination") : NULL;
	}
	if (!from || !to) {
		return;
	}
	if (sourceLevel > UINT32_MAX || destinationLevel > UINT32_MAX || sourceOrigin.x > UINT32_MAX || sourceOrigin.y > UINT32_MAX ||
	    destinationOrigin.x > UINT32_MAX || destinationOrigin.y > UINT32_MAX || sourceSize.width > UINT32_MAX || sourceSize.height > UINT32_MAX) {
		arcturus_engine_cb_refuse(cb, "a texture copy's level, origin or size exceeds the GPU's 32-bit limits");
		return;
	}
	if (sourceSlice != 0 || destinationSlice != 0 || sourceOrigin.z != 0 || destinationOrigin.z != 0 || sourceSize.depth != 1) {
		char why[160];

		snprintf(why, sizeof(why), "a texture copy of slice %lu into slice %lu, depth %lu at z %lu: one slice and depth 1 are served",
			 (unsigned long)sourceSlice, (unsigned long)destinationSlice, (unsigned long)sourceSize.depth, (unsigned long)sourceOrigin.z);
		hm_print("refused: %s\n", why);
		arcturus_engine_cb_refuse(cb, why);
		return;
	}
	if (arcturus_engine_cb_blit(cb, from, (unsigned)sourceLevel, (unsigned)sourceOrigin.x, (unsigned)sourceOrigin.y, (unsigned)sourceSize.width,
				 (unsigned)sourceSize.height, to, (unsigned)destinationLevel, (unsigned)destinationOrigin.x,
				 (unsigned)destinationOrigin.y, (unsigned)sourceSize.width, (unsigned)sourceSize.height, 0) != 0) {
		/* the buffer ends in error; what was asked, for telling a copy of a texture onto itself from two textures that
		 * share their memory */
		hm_print("refused: a texture copy: %s (%s texture %p, level %lu, %lux%lu at (%lu, %lu), into %p level %lu at (%lu, %lu))\n",
			 arcturus_engine_error(), sourceTexture == destinationTexture ? "one" : "two", (void *)sourceTexture,
			 (unsigned long)sourceLevel, (unsigned long)sourceSize.width, (unsigned long)sourceSize.height,
			 (unsigned long)sourceOrigin.x, (unsigned long)sourceOrigin.y, (void *)destinationTexture,
			 (unsigned long)destinationLevel, (unsigned long)destinationOrigin.x, (unsigned long)destinationOrigin.y);
	} else {
		if (arcturus_engine_texture_scanout_ubwc(from) && !arcturus_engine_texture_scanout_ubwc(to))
			hm_print("fb-ubwc: GPU copy encoded reason=explicit-texture-blit %lux%lu\n",
			    (unsigned long)sourceSize.width, (unsigned long)sourceSize.height);
		if (hm_history) hm_origin_store(to, from, 0, "blit");
	}
}

/* levelCount levels from sourceLevel, each whole, into the same levels from destinationLevel */
- (void)copyFromTexture:(id)sourceTexture sourceSlice:(NSUInteger)sourceSlice sourceLevel:(NSUInteger)sourceLevel
	      toTexture:(id)destinationTexture destinationSlice:(NSUInteger)destinationSlice
       destinationLevel:(NSUInteger)destinationLevel sliceCount:(NSUInteger)sliceCount levelCount:(NSUInteger)levelCount
{
	if (sliceCount != 1) {
		arcturus_engine_cb_refuse([_commandBuffer hakiosCommandBuffer], "a texture copy of several slices: one slice is served");
		hm_print("refused: a texture copy of %lu slices: one slice is served\n", (unsigned long)sliceCount);
		return;
	}
	for (NSUInteger l = 0; l < levelCount; l++) {
		NSUInteger w = [sourceTexture width] >> (sourceLevel + l), h = [sourceTexture height] >> (sourceLevel + l);

		[self copyFromTexture:sourceTexture sourceSlice:sourceSlice sourceLevel:sourceLevel + l sourceOrigin:MTLOriginMake(0, 0, 0)
			   sourceSize:MTLSizeMake(w ? w : 1, h ? h : 1, 1) toTexture:destinationTexture destinationSlice:destinationSlice
		     destinationLevel:destinationLevel + l destinationOrigin:MTLOriginMake(0, 0, 0)];
	}
}

/* every level, each whole: the two textures of one size and level count (Metal's own rule for this form) */
- (void)copyFromTexture:(id)sourceTexture toTexture:(id)destinationTexture
{
	NSUInteger levels = MIN([sourceTexture mipmapLevelCount], [destinationTexture mipmapLevelCount]);

	[self copyFromTexture:sourceTexture sourceSlice:0 sourceLevel:0 toTexture:destinationTexture destinationSlice:0 destinationLevel:0
		   sliceCount:1 levelCount:levels];
}

/* each level from the one above, halved with linear filtering (arcturus_engine_cb_generate_mipmaps) */
- (void)generateMipmapsForTexture:(id)texture
{
	arcturus_engine_cb *cb = [_commandBuffer hakiosCommandBuffer];
	arcturus_engine_texture *t = hm_blit_texture(cb, texture, "texture");

	if (t != NULL && arcturus_engine_cb_generate_mipmaps(cb, t) != 0) {
		hm_print("refused: generateMipmaps of a %lux%lu texture of %lu levels: %s\n", (unsigned long)[texture width],
			 (unsigned long)[texture height], (unsigned long)[texture mipmapLevelCount], arcturus_engine_error());
	}
}

/* Buffer-texture copies go through the 2D engine too: the buffer's rows are a texture of the other side's format over the
 * same memory (arcturus_engine_texture_new_buffer), and that texture is blitted. The GPU takes such rows only at a pitch and
 * a start that are multiples of 64 bytes; rows that are not are first copied, one GPU copy per row in the same command
 * buffer, through a staging buffer laid out that way -- sokol-gfx uploads a 320-byte-wide picture from wherever its
 * staging ring puts it. The command buffer keeps every buffer and texture it names, so the handles go at once. */
static arcturus_engine_texture *
hm_rows_texture(ArcturusBlitCommandEncoder *self, arcturus_engine_cb *cb, arcturus_engine_buffer *buffer, uint64_t offset,
		uint64_t bytesPerRow, unsigned rowFormat, MTLSize size, arcturus_engine_buffer **staging, uint64_t *stagedPitch)
{
	arcturus_engine_texture *rows;

	*staging = NULL;
	*stagedPitch = bytesPerRow;
	if (offset % 64 != 0 || bytesPerRow % 64 != 0) {
		*stagedPitch = (bytesPerRow + 63) & ~(uint64_t)63;
		*staging = arcturus_engine_buffer_new([(ArcturusDevice *)[self device] hakiosDevice], *stagedPitch * size.height);
		if (*staging == NULL) {
			return NULL;
		}
		offset = 0;
	}
	rows = arcturus_engine_texture_new_buffer(*staging != NULL ? *staging : buffer, MTLTextureType2D, rowFormat,
					       (unsigned)size.width, (unsigned)size.height, 1 | 2 | 4, offset, *stagedPitch);
	(void)cb;
	return rows;
}

/* A D32S8 buffer copy selects exactly one aspect. Keep the no-options calls on their ordinary paths. */
static void
hm_blit_ds_plane(ArcturusBlitCommandEncoder *self, arcturus_engine_cb *cb, id texture, NSUInteger slice, NSUInteger level,
		 MTLOrigin origin, MTLSize size, id buffer, NSUInteger offset, NSUInteger stride, MTLBlitOption options, BOOL upload)
{
	if ((options != MTLBlitOptionDepthFromDepthStencil && options != MTLBlitOptionStencilFromDepthStencil) ||
	    slice || level || origin.z || size.depth != 1 || origin.x > UINT32_MAX || origin.y > UINT32_MAX ||
	    size.width > UINT32_MAX || size.height > UINT32_MAX) {
		arcturus_engine_cb_refuse(cb, "a plane copy needs one depth or stencil option and a 2D region at level and slice zero");
		return;
	}
	arcturus_engine_texture *image = hm_blit_texture(cb, texture, upload ? "destination" : "source");
	if (!image) return;
	arcturus_engine_buffer *rows = hm_buffer_of(self, buffer, upload ? "source" : "destination", NO);
	if (!rows) {
		arcturus_engine_cb_refuse(cb, "a depth/stencil copy named a buffer that is not this device's");
		return;
	}
	if (arcturus_engine_cb_copy_plane(cb, image, (unsigned)origin.x, (unsigned)origin.y, (unsigned)size.width, (unsigned)size.height,
					     rows, offset, stride, (unsigned)options, upload) != 0) {
		hm_print("refused: a depth/stencil plane copy: %s\n", arcturus_engine_error());
	}
}

- (void)copyFromTexture:(id)sourceTexture sourceSlice:(NSUInteger)sourceSlice sourceLevel:(NSUInteger)sourceLevel
	   sourceOrigin:(MTLOrigin)sourceOrigin sourceSize:(MTLSize)sourceSize toBuffer:(id)destinationBuffer
      destinationOffset:(NSUInteger)destinationOffset destinationBytesPerRow:(NSUInteger)destinationBytesPerRow
    destinationBytesPerImage:(NSUInteger)destinationBytesPerImage options:(MTLBlitOption)options
{
	if (options != MTLBlitOptionNone) {
		hm_blit_ds_plane(self, [_commandBuffer hakiosCommandBuffer], sourceTexture, sourceSlice, sourceLevel, sourceOrigin,
				 sourceSize, destinationBuffer, destinationOffset, destinationBytesPerRow, options, NO);
		return;
	}
	[self copyFromTexture:sourceTexture sourceSlice:sourceSlice sourceLevel:sourceLevel sourceOrigin:sourceOrigin sourceSize:sourceSize
		    toBuffer:destinationBuffer destinationOffset:destinationOffset destinationBytesPerRow:destinationBytesPerRow
	    destinationBytesPerImage:destinationBytesPerImage];
}

- (void)copyFromBuffer:(id)sourceBuffer sourceOffset:(NSUInteger)sourceOffset sourceBytesPerRow:(NSUInteger)sourceBytesPerRow
   sourceBytesPerImage:(NSUInteger)sourceBytesPerImage sourceSize:(MTLSize)sourceSize toTexture:(id)destinationTexture
      destinationSlice:(NSUInteger)destinationSlice destinationLevel:(NSUInteger)destinationLevel
     destinationOrigin:(MTLOrigin)destinationOrigin options:(MTLBlitOption)options
{
	if (options != MTLBlitOptionNone) {
		hm_blit_ds_plane(self, [_commandBuffer hakiosCommandBuffer], destinationTexture, destinationSlice, destinationLevel,
				 destinationOrigin, sourceSize, sourceBuffer, sourceOffset, sourceBytesPerRow, options, YES);
		return;
	}
	[self copyFromBuffer:sourceBuffer sourceOffset:sourceOffset sourceBytesPerRow:sourceBytesPerRow sourceBytesPerImage:sourceBytesPerImage
		  sourceSize:sourceSize toTexture:destinationTexture destinationSlice:destinationSlice destinationLevel:destinationLevel
	   destinationOrigin:destinationOrigin];
}

- (void)copyFromBuffer:(id)sourceBuffer sourceOffset:(NSUInteger)sourceOffset sourceBytesPerRow:(NSUInteger)sourceBytesPerRow
   sourceBytesPerImage:(NSUInteger)sourceBytesPerImage sourceSize:(MTLSize)sourceSize toTexture:(id)destinationTexture
      destinationSlice:(NSUInteger)destinationSlice destinationLevel:(NSUInteger)destinationLevel
     destinationOrigin:(MTLOrigin)destinationOrigin
{
	arcturus_engine_cb *cb = [_commandBuffer hakiosCommandBuffer];
	arcturus_engine_buffer *from = hm_buffer_of(self, sourceBuffer, "source", YES);
	arcturus_engine_texture *to = from != NULL ? hm_blit_texture(cb, destinationTexture, "destination") : NULL;
	arcturus_engine_buffer *staging;
	arcturus_engine_texture *rows;
	uint64_t pitch;
	int failed = 0;

	(void)sourceBytesPerImage;   /* one image: depth 1 is all a texture here has */
	if (from == NULL) {
		arcturus_engine_cb_refuse(cb, "a buffer-to-texture copy named a buffer that is not this device's");
		return;
	}
	if (to == NULL) {
		return;
	}
	/* a layer of an array or cube, or planes of a 3D texture: the processor copies them out of the buffer's shared memory
	 * when the copy is encoded, as for block formats below -- the 2D copy writes one 2D image, and Resident Evil 4 fills
	 * its 64-layer and 3D tables so */
	if ((destinationSlice != 0 || destinationOrigin.z != 0 || sourceSize.depth != 1 ||
	     hm_layered(arcturus_engine_texture_type(to)) || arcturus_engine_texture_type(to) == MTLTextureType3D) &&
	    sourceSize.width != 0 && sourceSize.height != 0 && sourceSize.depth != 0) {
		const uint8_t *base = arcturus_engine_buffer_contents(from);
		const BOOL planes = arcturus_engine_texture_type(to) == MTLTextureType3D;

		/* (the offset and the strides are the caller's: what the copy reads is checked against the buffer before it is read) */
		if (base == NULL || (!planes && sourceSize.depth != 1) || (planes && destinationSlice != 0) ||
		    destinationLevel > UINT32_MAX || destinationSlice > UINT32_MAX || destinationOrigin.x > UINT32_MAX ||
		    destinationOrigin.y > UINT32_MAX || destinationOrigin.z > UINT32_MAX || sourceSize.width > UINT32_MAX ||
		    sourceSize.height > UINT32_MAX || sourceSize.depth > UINT32_MAX ||
		    arcturus_engine_buffer_holds_region(from, sourceOffset, to, (unsigned)sourceSize.width, (unsigned)sourceSize.height,
						     (unsigned)sourceSize.depth, sourceBytesPerRow, sourceBytesPerImage) != 0 ||
		    arcturus_engine_texture_replace_3d(to, (unsigned)destinationLevel, (unsigned)destinationOrigin.x, (unsigned)destinationOrigin.y,
						    (unsigned)(planes ? destinationOrigin.z : destinationSlice), (unsigned)sourceSize.width,
						    (unsigned)sourceSize.height, (unsigned)sourceSize.depth, base + sourceOffset, sourceBytesPerRow,
						    sourceBytesPerImage) != 0) {
			char why[200];

			snprintf(why, sizeof(why), "a buffer-to-texture copy of %lux%lux%lu into slice %lu at z %lu: %s", (unsigned long)sourceSize.width,
				 (unsigned long)sourceSize.height, (unsigned long)sourceSize.depth, (unsigned long)destinationSlice,
				 (unsigned long)destinationOrigin.z, base == NULL ? "the buffer is mapped nowhere" :
				 (!planes && sourceSize.depth != 1) ? "several slices in one copy are not served" : arcturus_engine_error());
			hm_print("refused: %s\n", why);
			arcturus_engine_cb_refuse(cb, why);
		}
		return;
	}
	if (sourceSize.width == 0 || sourceSize.height == 0) {
		char why[160];

		snprintf(why, sizeof(why), "a buffer-to-texture copy of %lux%lux%lu into slice %lu at z %lu: one slice, depth 1 and a size are served",
			 (unsigned long)sourceSize.width, (unsigned long)sourceSize.height, (unsigned long)sourceSize.depth,
			 (unsigned long)destinationSlice, (unsigned long)destinationOrigin.z);
		hm_print("refused: %s\n", why);
		arcturus_engine_cb_refuse(cb, why);
		return;
	}
	/* A block-compressed format (BC 130-143, PVRTC 160-167, ETC2/EAC 170-183, ASTC 186-236): the 2D engine copies texels,
	 * and a buffer's rows of blocks are no texture it can read, so the blocks are copied by the processor out of the
	 * buffer's memory, which it shares with the GPU -- PVRTC decoded to the RGBA8 its texture holds -- when the copy is
	 * encoded, not when it runs: what an engine wrote into its staging buffer before encoding the upload, as engines do.
	 * Resident Evil 4 loads its ASTC and ETC2 textures so, and drew its missing-texture magenta while these were refused. */
	{
		const unsigned format = arcturus_engine_texture_format(to);

		if (format >= 130 && format <= 236) {
			const uint8_t *base = arcturus_engine_buffer_contents(from);

			if (base == NULL || arcturus_engine_buffer_holds_region(from, sourceOffset, to, (unsigned)sourceSize.width,
									     (unsigned)sourceSize.height, 0, sourceBytesPerRow, 0) != 0 ||
			    arcturus_engine_texture_replace_level(to, (unsigned)destinationLevel, (unsigned)destinationOrigin.x,
									       (unsigned)destinationOrigin.y, (unsigned)sourceSize.width,
									       (unsigned)sourceSize.height, base + sourceOffset, sourceBytesPerRow) != 0) {
				hm_print("refused: a buffer-to-texture copy of %lux%lu at (%lu, %lu) into block format %u: %s\n", (unsigned long)sourceSize.width,
					 (unsigned long)sourceSize.height, (unsigned long)destinationOrigin.x, (unsigned long)destinationOrigin.y, format,
					 base == NULL ? "the buffer is mapped nowhere" : arcturus_engine_error());
				arcturus_engine_cb_refuse(cb, "a buffer-to-texture copy into a block-compressed texture");
			}
			return;
		}
	}
	rows = hm_rows_texture(self, cb, from, sourceOffset, sourceBytesPerRow, arcturus_engine_texture_format(to),
			       sourceSize, &staging, &pitch);
	if (rows == NULL) {
		hm_print("refused: a buffer-to-texture copy of %lux%lu from offset %lu, %lu bytes a row: %s\n", (unsigned long)sourceSize.width,
			 (unsigned long)sourceSize.height, (unsigned long)sourceOffset, (unsigned long)sourceBytesPerRow, arcturus_engine_error());
		arcturus_engine_cb_refuse(cb, "a buffer-to-texture copy's rows could not be made a texture");
		if (staging != NULL) {
			arcturus_engine_buffer_free(staging);
		}
		return;
	}
	if (staging != NULL) {
		uint64_t length = arcturus_engine_buffer_length(from);

		for (NSUInteger y = 0; y < sourceSize.height && !failed; y++) {
			uint64_t at = sourceOffset + (uint64_t)y * sourceBytesPerRow;
			uint64_t n = at < length ? MIN((uint64_t)sourceBytesPerRow, length - at) : 0;   /* the last row may end early */

			failed = arcturus_engine_cb_copy(cb, from, at, staging, (uint64_t)y * pitch, n) != 0;
		}
	}
	if (!failed) {
		failed = arcturus_engine_cb_blit(cb, rows, 0, 0, 0, (unsigned)sourceSize.width, (unsigned)sourceSize.height, to,
					      (unsigned)destinationLevel, (unsigned)destinationOrigin.x, (unsigned)destinationOrigin.y,
					      (unsigned)sourceSize.width, (unsigned)sourceSize.height, 0) != 0;
	}
	if (failed) {
		hm_print("refused: a buffer-to-texture copy of %lux%lu: %s\n", (unsigned long)sourceSize.width,
			 (unsigned long)sourceSize.height, arcturus_engine_error());   /* the buffer ends in error */
	}
	arcturus_engine_texture_free(rows);
	if (staging != NULL) {
		arcturus_engine_buffer_free(staging);
	}
}

- (void)copyFromTexture:(id)sourceTexture sourceSlice:(NSUInteger)sourceSlice sourceLevel:(NSUInteger)sourceLevel
	   sourceOrigin:(MTLOrigin)sourceOrigin sourceSize:(MTLSize)sourceSize toBuffer:(id)destinationBuffer
      destinationOffset:(NSUInteger)destinationOffset destinationBytesPerRow:(NSUInteger)destinationBytesPerRow
    destinationBytesPerImage:(NSUInteger)destinationBytesPerImage
{
	arcturus_engine_cb *cb = [_commandBuffer hakiosCommandBuffer];
	arcturus_engine_texture *from = hm_blit_texture(cb, sourceTexture, "source");
	arcturus_engine_buffer *to = from != NULL ? hm_buffer_of(self, destinationBuffer, "destination", NO) : NULL;
	arcturus_engine_buffer *staging;
	arcturus_engine_texture *rows;
	uint64_t pitch;
	int failed;

	(void)destinationBytesPerImage;
	if (from == NULL) {
		return;
	}
	if (to == NULL) {
		arcturus_engine_cb_refuse(cb, "a texture-to-buffer copy named a buffer that is not this device's");
		return;
	}
	if (sourceSlice != 0 || sourceOrigin.z != 0 || sourceSize.depth != 1 || sourceSize.width == 0 || sourceSize.height == 0) {
		char why[160];

		snprintf(why, sizeof(why), "a texture-to-buffer copy of %lux%lux%lu from slice %lu at z %lu: one slice, depth 1 and a size are served",
			 (unsigned long)sourceSize.width, (unsigned long)sourceSize.height, (unsigned long)sourceSize.depth,
			 (unsigned long)sourceSlice, (unsigned long)sourceOrigin.z);
		hm_print("refused: %s\n", why);
		arcturus_engine_cb_refuse(cb, why);
		return;
	}
	unsigned rowFormat = arcturus_engine_texture_format(from);
	if (rowFormat == MTLPixelFormatStencil8) {
		const NSUInteger width = arcturus_engine_texture_width(from), height = arcturus_engine_texture_height(from);
		if (arcturus_engine_texture_samples(from) != 1 || sourceLevel != 0 ||
		    sourceOrigin.x >= width || sourceSize.width > width - sourceOrigin.x ||
		    sourceOrigin.y >= height || sourceSize.height > height - sourceOrigin.y ||
		    !hm_stencil_rows_fit(sourceSize.width, sourceSize.height, destinationBytesPerRow,
		                         destinationOffset, arcturus_engine_buffer_length(to))) {
			arcturus_engine_cb_refuse(cb, "Stencil8 readback needs one sample, level zero and complete rows inside both resources");
			return;
		}
		/* Its plane in the source is tiled. Only the destination buffer has linear R8Uint rows. */
		rowFormat = MTLPixelFormatR8Uint;
	}
	rows = hm_rows_texture(self, cb, to, destinationOffset, destinationBytesPerRow, rowFormat, sourceSize, &staging, &pitch);
	if (rows == NULL) {
		hm_print("refused: a texture-to-buffer copy of %lux%lu to offset %lu, %lu bytes a row: %s\n", (unsigned long)sourceSize.width,
			 (unsigned long)sourceSize.height, (unsigned long)destinationOffset, (unsigned long)destinationBytesPerRow, arcturus_engine_error());
		arcturus_engine_cb_refuse(cb, "a texture-to-buffer copy's rows could not be made a texture");
		if (staging != NULL) {
			arcturus_engine_buffer_free(staging);
		}
		return;
	}
	failed = arcturus_engine_cb_blit(cb, from, (unsigned)sourceLevel, (unsigned)sourceOrigin.x, (unsigned)sourceOrigin.y,
				      (unsigned)sourceSize.width, (unsigned)sourceSize.height, rows, 0, 0, 0, (unsigned)sourceSize.width,
				      (unsigned)sourceSize.height, 0) != 0;
	if (staging != NULL) {
		uint64_t length = arcturus_engine_buffer_length(to);

		/* only the row's own bytes: what lies between rows in the destination is the caller's and is not written */
		uint64_t rowBytes = (uint64_t)arcturus_engine_texture_bytes_per_pixel(from) * sourceSize.width;

		for (NSUInteger y = 0; y < sourceSize.height && !failed; y++) {
			uint64_t at = destinationOffset + (uint64_t)y * destinationBytesPerRow;
			uint64_t n = at < length ? MIN(MIN(rowBytes, (uint64_t)destinationBytesPerRow), length - at) : 0;

			failed = arcturus_engine_cb_copy(cb, staging, (uint64_t)y * pitch, to, at, n) != 0;
		}
	}
	if (failed) {
		hm_print("refused: a texture-to-buffer copy of %lux%lu: %s\n", (unsigned long)sourceSize.width,
			 (unsigned long)sourceSize.height, arcturus_engine_error());
	} else if (arcturus_engine_texture_scanout_ubwc(from)) {
		hm_print("fb-ubwc: GPU decompress encoded reason=explicit-buffer-blit %lux%lu staging=%u\n",
		    (unsigned long)sourceSize.width, (unsigned long)sourceSize.height, staging != NULL);
	}
	arcturus_engine_texture_free(rows);
	if (staging != NULL) {
		arcturus_engine_buffer_free(staging);
	}
}

/* Blit operations execute in GPU order. Resetting or copying CPU slots here
 * would change the contents before the corresponding GPU operation runs. */
- (void)hm_resetCommandsInBuffer:(id)buffer withRange:(NSRange)range
{
	arcturus_engine_cb *cb = [_commandBuffer hakiosCommandBuffer];
	ArcturusIndirectBuffer *icb = buffer;
	uint64_t start, length;
	if (!hm_icb_gpu || ![buffer isKindOfClass:[ArcturusIndirectBuffer class]] ||
	    icb->_owner != [self device] || !hm_icb_reset_span(icb->_layout.count, range.location,
	        range.length, &start, &length) || !hm_icb_storage(icb,[self device])) {
		arcturus_engine_cb_fail(cb, "blit reset needs GPU ICB storage and a valid range");
		return;
	}
	/* Retain the resource plan. A previously recorded dispatch may still
	 * refer to it. Only the GPU clears the selected records in this CB. */
	if (length && arcturus_engine_cb_fill(cb,[(ArcturusBuffer *)icb->_encoded hakiosBuffer], start,length,0))
		arcturus_engine_cb_fail(cb, "could not encode the ICB slot reset");
}
- (void)hm_copyIndirectCommandBuffer:(id)src sourceRange:(NSRange)range destination:(id)dst destinationIndex:(NSUInteger)i
{
	(void)src; (void)range; (void)dst; (void)i;
	arcturus_engine_cb_fail([_commandBuffer hakiosCommandBuffer], "blit copy of an indirect command buffer");
}
- (void)hm_optimizeIndirectCommandBuffer:(id)buffer withRange:(NSRange)range
{
	/* A CPU range already skips holes. There is no GPU layout to compact. */
	ArcturusIndirectBuffer *icb = buffer;
	if (![buffer isKindOfClass:[ArcturusIndirectBuffer class]] || icb->_owner != [self device] ||
	    !hm_binding_range(range.location, range.length, icb->_layout.count))
		arcturus_engine_cb_fail([_commandBuffer hakiosCommandBuffer], "invalid indirect command optimisation range");
}

/* the base class retains the command buffer in its initialiser and releases it only here; its -dealloc aborts on an
 * encoder released without this */
- (void)endEncoding
{
	[super endEncoding];
}

@end

/* ============================================================================================================
 * The compute encoder: bindings and dispatches, each dispatch recorded into arcturus-engine's command buffer
 * ============================================================================================================ */

@implementation ArcturusComputeCommandEncoder

+ (void)load
{
	hm_adopt(self, @protocol(MTLComputeCommandEncoder), "MTLComputeCommandEncoder");
}

- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
	NSMethodSignature *s = [super methodSignatureForSelector:sel];

	return s != nil ? s : hm_signature([self class], sel);
}

/* A refused binding (a function table, a stage-in region, an acceleration structure ...) is remembered, and the next
 * dispatch is FAILED by it: a kernel run without one of its inputs computes something, and that something would look
 * like a result. Textures and samplers no longer come this way: they have methods below. */
- (void)forwardInvocation:(NSInvocation *)invocation
{
	hm_forward(self, invocation);
	if (_refused[0] == '\0') {
		snprintf(_refused, sizeof(_refused), "-%s was refused on this encoder", sel_getName([invocation selector]));
	}
}

- (void)doesNotRecognizeSelector:(SEL)sel
{
	hm_refusal(self, sel, "is declared by no protocol in this process and implemented by nothing in its class chain; it raises");
	[super doesNotRecognizeSelector:sel];
}

- (instancetype)initWithHakiosCommandBuffer:(ArcturusCommandBuffer *)commandBuffer
{
	self = [super initWithCommandBuffer:commandBuffer];
	if (self == nil) {
		return nil;
	}
	_commandBuffer = commandBuffer;
	return self;
}

- (void)dealloc
{
	[_pipeline release];
	for (unsigned i = 0; i < HM_MAX_BUFFERS; i++) {
		[_buffers[i] release];
	}
	for (unsigned i = 0; i < HM_MAX_TEXTURES; i++) {
		[_textures[i] release];
	}
	for (unsigned i = 0; i < HM_MAX_SAMPLERS; i++) {
		hm_slot_reset(&_samplers[i]);
	}
	[_scratch release];
	[super dealloc];
}

- (id)device { return [_commandBuffer device]; }
- (MTLDispatchType)dispatchType { return MTLDispatchTypeSerial; }

- (void)setComputePipelineState:(id)state
{
	if (state != nil && ![state isKindOfClass:[ArcturusComputePipelineState class]]) {
		hm_print("refused: a pipeline state of class %s is not this device's\n", class_getName(object_getClass(state)));
		snprintf(_refused, sizeof(_refused), "the pipeline state is not this device's");
		return;
	}
	[state retain];
	[_pipeline release];
	_pipeline = state;
}

- (void)setBuffer:(id)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index
{
	if (index >= HM_MAX_BUFFERS) {
		hm_print("refused: buffer index %lu is past ArcturusEngine's table of %d\n", (unsigned long)index, HM_MAX_BUFFERS);
		snprintf(_refused, sizeof(_refused), "a buffer index past %d", HM_MAX_BUFFERS);
		return;
	}
	if (buffer != nil && ![buffer isKindOfClass:[ArcturusBuffer class]]) {
		hm_print("refused: the buffer at index %lu is a %s, not a buffer of this device\n", (unsigned long)index,
			 class_getName(object_getClass(buffer)));
		snprintf(_refused, sizeof(_refused), "the buffer at index %lu is not this device's", (unsigned long)index);
		return;
	}
	[buffer retain];
	[_buffers[index] release];
	_buffers[index] = buffer;
	_offsets[index] = offset;
	if (buffer != nil && index + 1 > _highest) {
		_highest = (unsigned)index + 1;
	}
}

/* Metal's rule: this moves a buffer already bound at the index, so with nothing bound there is nothing to move */
- (void)setBufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index
{
	if (index < HM_MAX_BUFFERS && _buffers[index] != nil) {
		_offsets[index] = offset;
	}
}

- (void)setBuffers:(const id *)buffers offsets:(const NSUInteger *)offsets withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) {
		[self setBuffer:buffers[i] offset:offsets[i] atIndex:range.location + i];
	}
}

/* Metal's shorthand for small constant data: a buffer here, because that is what the kernel's binding is: a piece of the
 * command buffer's arena (hm_arena_*), or for more than an arena holds a buffer of its own, the encoder's until
 * -endEncoding; arcturus-engine keeps either alive past that until the GPU is done with it. */
- (void)setBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index
{
	NSUInteger at = 0;
	ArcturusBuffer *arena = [_commandBuffer hakiosArenaBytes:bytes length:length offset:&at];

	if (arena != nil) {
		[self setBuffer:arena offset:at atIndex:index];
		return;
	}
	ArcturusBuffer *buffer = [[self device] newBufferWithBytes:bytes length:length options:0];

	if (buffer == nil) {
		snprintf(_refused, sizeof(_refused), "no scratch buffer for %lu bytes at index %lu", (unsigned long)length, (unsigned long)index);
		return;
	}
	if (_scratch == nil) {
		_scratch = [[NSMutableArray alloc] init];
	}
	[_scratch addObject:buffer];
	[self setBuffer:buffer offset:0 atIndex:index];
	[buffer release];
}

/*
 * Textures and samplers, stored BY INDEX and nothing more: Metal allows -setTexture: before -setComputePipelineState:, so
 * the kernel cannot be consulted here, and it is the dispatch (arcturus_engine_cb_dispatch2, from the kernel's own declaration
 * of each index as a sampled texture or a written image) that routes a Metal texture index to a TEX_CONST slot or an IBO
 * slot, matches the texture's format against the kernel's element class and refuses by name what does not fit. The class
 * check is the one -setBuffer: makes: an object of another device, or one standing in for a texture, fails the dispatch.
 * Bound objects are retained until the encoder goes, as the buffers are; the dispatch keeps its own references past that.
 */
- (void)setTexture:(id)texture atIndex:(NSUInteger)index
{
	if (index >= HM_MAX_TEXTURES) {
		hm_print("refused: texture index %lu is past ArcturusEngine's table of %d\n", (unsigned long)index, HM_MAX_TEXTURES);
		snprintf(_refused, sizeof(_refused), "a texture index past %d", HM_MAX_TEXTURES);
		return;
	}
	if (texture != nil && ![texture isKindOfClass:[ArcturusTexture class]]) {
		hm_print("refused: the texture at index %lu is a %s, not a texture of this device\n", (unsigned long)index,
			 class_getName(object_getClass(texture)));
		snprintf(_refused, sizeof(_refused), "the texture at index %lu is not this device's", (unsigned long)index);
		return;
	}
	[texture retain];
	[_textures[index] release];
	_textures[index] = texture;
	/* a surface read through a copy: the copy as the surface is now, and what a kernel writes back into the surface
	 * once the command buffer is done */
	if (hm_trace_row) hm_trace_surface_use(texture, "compute");
	[(ArcturusTexture *)texture hakiosRefreshShadow];
	if ([(ArcturusTexture *)texture hakiosIsShadow] && ([(ArcturusTexture *)texture usage] & MTLTextureUsageShaderWrite) != 0) {
		ArcturusTexture *written = [(ArcturusTexture *)texture retain];
		[_commandBuffer addCompletedHandler:^(id<MTLCommandBuffer> cb) {
			(void)cb;
			[written hakiosWriteBackShadow];
			[written release];
		}];
	}
	if (texture != nil && index + 1 > _highestTexture) {
		_highestTexture = (unsigned)index + 1;
	}
}

- (void)setTextures:(const id *)textures withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) {
		[self setTexture:textures[i] atIndex:range.location + i];
	}
}

- (void)hakiosSetSampler:(id)sampler atIndex:(NSUInteger)index lod:(const float *)lod
{
	if (index >= HM_MAX_SAMPLERS) {
		hm_print("refused: sampler index %lu is past ArcturusEngine's table of %d\n", (unsigned long)index, HM_MAX_SAMPLERS);
		snprintf(_refused, sizeof(_refused), "a sampler index past %d", HM_MAX_SAMPLERS);
		return;
	}
	if (sampler != nil && ![sampler isKindOfClass:[ArcturusSamplerState class]]) {
		hm_print("refused: the sampler at index %lu is a %s, not a sampler state of this device\n", (unsigned long)index,
			 class_getName(object_getClass(sampler)));
		snprintf(_refused, sizeof(_refused), "the sampler at index %lu is not this device's", (unsigned long)index);
		return;
	}
	if (!hm_slot_bind(&_samplers[index], sampler, lod)) {
		snprintf(_refused, sizeof(_refused), "compute sampler %lu: %s", (unsigned long)index, arcturus_engine_error());
		return;
	}
	if (sampler != nil && index + 1 > _highestSampler) {
		_highestSampler = (unsigned)index + 1;
	}
}

- (void)setSamplerState:(id)sampler atIndex:(NSUInteger)index
{
	[self hakiosSetSampler:sampler atIndex:index lod:NULL];
}

- (void)setSamplerStates:(const id *)samplers withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) {
		[self setSamplerState:samplers[i] atIndex:range.location + i];
	}
}

- (void)setSamplerState:(id)sampler lodMinClamp:(float)lodMinClamp lodMaxClamp:(float)lodMaxClamp atIndex:(NSUInteger)index
{
	const float lod[] = {lodMinClamp, lodMaxClamp};
	[self hakiosSetSampler:sampler atIndex:index lod:lod];
}

- (void)setSamplerStates:(const id *)samplers lodMinClamps:(const float *)lodMinClamps lodMaxClamps:(const float *)lodMaxClamps withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) {
		[self setSamplerState:samplers[i] lodMinClamp:lodMinClamps[i] lodMaxClamp:lodMaxClamps[i] atIndex:range.location + i];
	}
}

/*
 * Threadgroup memory a kernel declares without a size, for the encoder to supply ([[threadgroup(n)]] with no bound).
 * The front end places the arguments past the kernel's static arrays, end to end in index order (each rounded up to
 * 16, Metal's rule for the lengths), and each dispatch that follows is given the lengths
 * (arcturus_engine_cb_set_threadgroup_length_at); the second and later read their bases from constants the dispatch
 * fills. Eight indices are kept; a length past them fails the encoder's dispatches rather than have the kernel read
 * memory nobody gave it. (The compositor sends index 0 for its display-dimming kernel; VFX's bounding-box kernels 0
 * and 1.)
 */
- (void)setThreadgroupMemoryLength:(NSUInteger)length atIndex:(NSUInteger)index
{
	if (index < 8) {
		_threadgroupLengths[index] = length;
		if (index == 0) {
			_threadgroupLength = length;
		}
		return;
	}
	if (length != 0) {
		hm_print("refused: %lu bytes of threadgroup memory at index %lu: indices 0 to 7 are served; "
			 "this encoder's dispatches are failed\n", (unsigned long)length, (unsigned long)index);
		snprintf(_refused, sizeof(_refused), "%lu bytes of dynamic threadgroup memory at index %lu cannot be given",
			 (unsigned long)length, (unsigned long)index);
	}
}

- (void)dispatchThreadgroups:(MTLSize)groups threadsPerThreadgroup:(MTLSize)threads
{
	[self hakiosDispatch:groups indirect:nil offset:0 threads:threads gridInThreads:NO];
}

/* Direct counts are in groups or threads. An indirect dispatch reads three group counts on the GPU. */
- (void)hakiosDispatch:(MTLSize)groups indirect:(id)args offset:(NSUInteger)offset threads:(MTLSize)threads gridInThreads:(BOOL)gridInThreads
{
	arcturus_engine_cb *cb = [_commandBuffer hakiosCommandBuffer];
	arcturus_engine_buffer *buffers[HM_MAX_BUFFERS];
	uint64_t offsets[HM_MAX_BUFFERS];
	arcturus_engine_texture *textures[HM_MAX_TEXTURES];
	arcturus_engine_sampler *samplers[HM_MAX_SAMPLERS];
	if (groups.width > UINT32_MAX || groups.height > UINT32_MAX || groups.depth > UINT32_MAX ||
	    threads.width > UINT32_MAX || threads.height > UINT32_MAX || threads.depth > UINT32_MAX) {
		arcturus_engine_cb_refuse(cb, "a compute grid dimension exceeds 32 bits");
		return;
	}
	const unsigned g[3] = { (unsigned)groups.width, (unsigned)groups.height, (unsigned)groups.depth };
	const unsigned t[3] = { (unsigned)threads.width, (unsigned)threads.height, (unsigned)threads.depth };

	if (_pipeline == nil) {
		hm_print("refused: a dispatch with no pipeline state; the command buffer is failed\n");
		arcturus_engine_cb_refuse(cb, "a dispatch with no pipeline state");
		return;
	}
	if (_refused[0] != '\0') {
		hm_print("refused: this dispatch, because %s; the command buffer is failed\n", _refused);
		arcturus_engine_cb_refuse(cb, _refused);
		return;
	}
	for (unsigned i = 0; i < _highest; i++) {
		buffers[i] = _buffers[i] != nil ? [_buffers[i] hakiosBuffer] : NULL;
		offsets[i] = _offsets[i];
	}
	for (unsigned i = 0; i < _highestTexture; i++) {
		textures[i] = _textures[i] != nil ? [_textures[i] hakiosTexture] : NULL;
	}
	if (hm_flow_on) hm_color_trace(&_flowEncoder, arcturus_engine_kernel_name([_pipeline hakiosKernel]), NULL, NULL, [_pipeline hakiosKernel], textures, _highestTexture);
	if (hm_color_on) {
		hm_color_trace(NULL, arcturus_engine_kernel_name([_pipeline hakiosKernel]), NULL, NULL, NULL, textures, _highestTexture);
	}
	for (unsigned i = 0; i < _highestSampler; i++) {
		samplers[i] = hm_slot_sampler(&_samplers[i]);
	}
	/* arcturus-engine judges the bindings against the kernel's own declaration (a missing buffer, texture or sampler, an
	 * offset that is not a multiple of 4, a size the metadata contradicts, a texture whose format is not the kernel's
	 * element class or that was made without write usage where the kernel writes) and refuses by name; the command
	 * buffer then ends in error with that sentence, and it is printed here as well. The arrays go up to their
	 * watermarks: an entry past what the kernel declares is ignored there, as Metal ignores it. */
	arcturus_engine_cb_set_threadgroup_length(cb, (unsigned)_threadgroupLength);
	for (unsigned i = 1; i < 8; i++) {
		arcturus_engine_cb_set_threadgroup_length_at(cb, i, (unsigned)_threadgroupLengths[i]);
	}
	if (args != nil && ![args respondsToSelector:@selector(hakiosBuffer)]) {
		hm_print("refused: an indirect dispatch whose argument buffer is not this device's; the command buffer is failed\n");
		arcturus_engine_cb_refuse(cb, "an indirect dispatch's argument buffer from another device");
		return;
	}
	int result;
	if (args != nil) {
		result = arcturus_engine_cb_dispatch_indirect(cb, [_pipeline hakiosKernel], [(ArcturusBuffer *)args hakiosBuffer], (uint64_t)offset, t,
		    buffers, offsets, _highest, textures, _highestTexture, samplers, _highestSampler);
	} else if (gridInThreads) {
		result = arcturus_engine_cb_dispatch_threads(cb, [_pipeline hakiosKernel], g, t, buffers, offsets, _highest,
		    textures, _highestTexture, samplers, _highestSampler);
	} else {
		result = arcturus_engine_cb_dispatch2(cb, [_pipeline hakiosKernel], g, t, buffers, offsets, _highest,
		    textures, _highestTexture, samplers, _highestSampler);
	}
	if (result != 0) {
		hm_print("refused: a dispatch of %s over %ux%ux%u %s with groups of %ux%ux%u, %u buffer, %u texture and %u sampler slots: %s\n",
			 arcturus_engine_kernel_name([_pipeline hakiosKernel]), g[0], g[1], g[2], gridInThreads ? "threads" : "groups",
			 t[0], t[1], t[2], _highest, _highestTexture, _highestSampler, arcturus_engine_error());
		arcturus_engine_cb_refuse(cb, arcturus_engine_error());
	}
}

- (void)dispatchThreads:(MTLSize)threads threadsPerThreadgroup:(MTLSize)size
{
	if (threads.width == 0 || threads.height == 0 || threads.depth == 0) return;
	[self hakiosDispatch:threads indirect:nil offset:0 threads:size gridInThreads:YES];
}

/* An indirect dispatch reads its grid out of GPU memory as it runs (CP_EXEC_CS_INDIRECT): an earlier dispatch may
 * write it, so nothing here reads it; the core copies it where the kernel's own grid constants load from */
- (void)dispatchThreadgroupsWithIndirectBuffer:(id)buffer indirectBufferOffset:(NSUInteger)offset threadsPerThreadgroup:(MTLSize)size
{
	[self hakiosDispatch:MTLSizeMake(0, 0, 0) indirect:buffer offset:offset threads:size gridInThreads:NO];
}

- (void)hm_executeICB:(id)buffer range:(NSRange)range gpuRange:(id)gpuRange at:(NSUInteger)at
{
	arcturus_engine_cb *cb = [_commandBuffer hakiosCommandBuffer];
	uint16_t *slots = NULL;
	if (gpuRange) {
		if (!hm_icb_gpu || ![buffer isKindOfClass:[ArcturusIndirectBuffer class]] ||
		    !hm_icb_buffer(gpuRange, [self device]) || !hm_icb_range_buffer([(id<MTLBuffer>)gpuRange length],at)) {
			arcturus_engine_cb_fail(cb,"GPU-selected ICB range disabled or invalid");
			return;
		}
		range = NSMakeRange(0,[(ArcturusIndirectBuffer *)buffer size]);
		slots = __builtin_alloca(sizeof(*slots)*HM_ICB_SLOTS);
	}
	struct hm_icb_rebind rebound = {0};
	if (hm_icb_replay_encoded(buffer, (id)_commandBuffer, self, _pipeline, YES, range,
	                          gpuRange, at, &rebound, _refused, cb)) return;
	NSArray *commands = rebound.commands ?: hm_icb_commands(buffer, range, [self device], YES, _pipeline, cb, slots);
	if (![commands count]) return;
	if (((ArcturusIndirectCommand *)[commands firstObject])->_inheritBuffers &&
	    (!hm_icb_inherited(_buffers, _offsets, _highest, [self device], YES))) {
		arcturus_engine_cb_fail(cb, "invalid inherited buffers in an indirect command");
		return;
	}
	HM_ONCE("metal-icb: compute range=%lu+%lu active=%lu\n",
		(unsigned long)range.location, (unsigned long)range.length, (unsigned long)[commands count]);
	if (_refused[0]) {
		arcturus_engine_cb_fail(cb, _refused);
		return;
	}

	/* Borrow from the immutable snapshot. No setters: the encoder keeps
	 * ownership of its original objects while the snapshot owns the
	 * temporary ones. Dispatch records its own GPU resource references.
	 * Both inheritance decisions are relative to the parent, never to
	 * the previous slot. The serial dispatch path already orders barriers. */
	ArcturusComputePipelineState *pipeline = _pipeline;
	ArcturusBuffer *buffers[HM_MAX_BUFFERS];
	uint64_t offsets[HM_MAX_BUFFERS];
	unsigned highest = _highest;
	NSUInteger lengths[8], length = _threadgroupLength;
	memcpy(buffers, _buffers, sizeof(buffers));
	memcpy(offsets, _offsets, sizeof(offsets));
	memcpy(lengths, _threadgroupLengths, sizeof(lengths));
	id args = rebound.args ?: (gpuRange ? hm_icb_arguments(buffer, commands, slots, YES, (id)_commandBuffer, gpuRange, at, cb) : nil);
	if (gpuRange && !args) return;
	NSUInteger record = 0;
	unsigned skipped = arcturus_engine_cb_skipped(cb, NULL);
	for (ArcturusIndirectCommand *cmd in commands) {
		@try {
			if (cmd->_pipeline) _pipeline = cmd->_pipeline;
			if (!cmd->_inheritBuffers) {
				memcpy(_buffers, cmd->_buffers, sizeof(_buffers));
				memcpy(_offsets, cmd->_offsets, sizeof(_offsets));
				_highest = cmd->_highest;
			}
			memcpy(_threadgroupLengths, cmd->_lengths, sizeof(_threadgroupLengths));
			_threadgroupLength = _threadgroupLengths[0];
			if (args) [self dispatchThreadgroupsWithIndirectBuffer:args indirectBufferOffset:(rebound.args ? cmd->_gpuAt : 32*record++) threadsPerThreadgroup:cmd->_group];
			else [self hakiosDispatch:cmd->_grid indirect:nil offset:0 threads:cmd->_group gridInThreads:cmd->_threads];
		} @finally {
			_pipeline = pipeline;
			memcpy(_buffers, buffers, sizeof(buffers));
			memcpy(_offsets, offsets, sizeof(offsets));
			_highest = highest;
			memcpy(_threadgroupLengths, lengths, sizeof(lengths));
			_threadgroupLength = length;
		}
		if (arcturus_engine_cb_error(cb)[0]) return;
		if (arcturus_engine_cb_skipped(cb, NULL) != skipped) {
			arcturus_engine_cb_fail(cb, "a compute command in an indirect command buffer was refused");
			return;
		}
	}
}

- (void)hm_executeCommandsInBuffer:(id)buffer withRange:(NSRange)range
{
	[self hm_executeICB:buffer range:range gpuRange:nil at:0];
}

- (void)hm_executeCommandsInBuffer:(id)buffer indirectBuffer:(id)indirectBuffer indirectBufferOffset:(NSUInteger)offset
{
	if (!indirectBuffer) {
		arcturus_engine_cb_fail([_commandBuffer hakiosCommandBuffer],"missing GPU ICB range");
		return;
	}
	[self hm_executeICB:buffer range:NSMakeRange(0,0) gpuRange:indirectBuffer at:offset];
}

/*
 * Served by construction, every one of these: arcturus-engine invalidates the GPU's caches before each dispatch and
 * flushes them after it, one queue runs its command buffers in enqueue order, and every allocation is resident for its
 * whole life. A barrier, a fence or a residency request asks for an ordering that is already the only one there is.
 */
- (void)memoryBarrierWithScope:(MTLBarrierScope)scope { (void)scope; }
- (void)memoryBarrierWithResources:(const id *)resources count:(NSUInteger)count { (void)resources; (void)count; }
- (void)updateFence:(id)fence  { (void)fence; }
- (void)waitForFence:(id)fence { (void)fence; }
- (void)useResource:(id)resource usage:(MTLResourceUsage)usage { (void)resource; (void)usage; }
- (void)useResources:(const id *)resources count:(NSUInteger)count usage:(MTLResourceUsage)usage { (void)resources; (void)count; (void)usage; }
- (void)useHeap:(id)heap { (void)heap; }
- (void)useHeaps:(const id *)heaps count:(NSUInteger)count { (void)heaps; (void)count; }

/* abstract in _MTLCommandEncoder (inheriting it aborts); a packing hint the compiler decides for itself here */
- (void)setThreadgroupPackingDisabled:(BOOL)disabled { (void)disabled; }

/* The three the AGX compute context answers and <MTLComputeCommandEncoderSPI> declares (a protocol not in this
 * process): substreams are an Apple GPU's several independent streams, ordered by progress counters. There is one
 * stream here, replayed in record order, so selecting another cannot move work, a signal has nobody to reach and a
 * wait is already satisfied -- stricter ordering than asked for, which is the safe direction. A non-zero substream is
 * the case where that argument stops being true, hence the line. */
- (void)setSubstream:(unsigned)substream
{
	if (substream != 0) {
		HM_ONCE("a dispatch was directed to substream %u; one stream here, so it runs in record order instead\n", substream);
	}
}
- (void)signalProgress:(unsigned)value { (void)value; }
- (void)waitForProgress:(unsigned)value { (void)value; }

/* function tables, acceleration structures, stage-in regions, imageblocks and indirect command buffers are declared by
 * <MTLComputeCommandEncoder> and refused through -forwardInvocation: above, by name */

- (void)endEncoding
{
	/* the bindings were handed to arcturus-engine at each dispatch, which holds them until the GPU is done */
	[_scratch release];
	_scratch = nil;
	[super endEncoding];   /* MUST: the base class retains the command buffer and this is what releases it */
}

@end

/* ============================================================================================================
 * The render pipeline state: one linked vertex + fragment program
 * ============================================================================================================ */

/* --- CoreAnimation's path renderer: where its coverage mask can be other than 0 (plugin/ca_paths.h says what and why)
 * ---------------------------------------------------------------------------------------------------------------------
 * The home screen's main pass, path_blit and path_clear over the whole screen for each stripe of the wallpaper: 36 ms on
 * the GPU; cut to the map, 18 (metal_gmem_cycle=0,256@20, logs/075602-run.log), 220 of their 480 draws in 2 s left out
 * and the rest cut to some 53 rectangles each. The picture is the same to the pixel. Boot-arg metal_paths=0 draws them as
 * CoreAnimation asks. */
#define HM_MASK_CUT_MAX 512         /* rectangles a cut draw may have; more and it goes as it is */


static BOOL
hm_paths_on(void)
{
	static int on = -1;

	if (on < 0) {
		char args[1024] = "";
		size_t size = sizeof(args) - 1;

		on = !(sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 && strstr(args, "metal_paths=0") != NULL);
	}
	return on == 1;
}

/* a blend that leaves the attachment as it was where the fragment's colour is 0: the source times anything is 0, so an
 * addition (or the source taken from the destination) with a destination factor that is 1 for a source of 0 */
static BOOL
hm_blend_keeps_on_zero(MTLRenderPipelineColorAttachmentDescriptor *c)
{
	if (c == nil || [c pixelFormat] == MTLPixelFormatInvalid || [c writeMask] == MTLColorWriteMaskNone) return YES;
	if (![c isBlendingEnabled]) return NO;
	const MTLBlendOperation ops[2] = {[c rgbBlendOperation], [c alphaBlendOperation]};
	const MTLBlendFactor dst[2] = {[c destinationRGBBlendFactor], [c destinationAlphaBlendFactor]};
	for (int i = 0; i < 2; i++) {
		if (ops[i] != MTLBlendOperationAdd && ops[i] != MTLBlendOperationReverseSubtract) return NO;
		if (dst[i] != MTLBlendFactorOne && dst[i] != MTLBlendFactorOneMinusSourceAlpha && dst[i] != MTLBlendFactorOneMinusSourceColor) return NO;
	}
	return YES;
}

/* what a pipeline is to the path renderer, by its functions' names; WRITES the attachments it writes */
static void
hm_path_judge(MTLRenderPipelineDescriptor *d, unsigned writes, unsigned *role, unsigned *shift, BOOL *keeps, BOOL *zeroes)
{
	NSString *v = [[d vertexFunction] name], *f = [[d fragmentFunction] name];
	MTLRenderPipelineColorAttachmentDescriptor *mask = [[d colorAttachments] objectAtIndexedSubscript:CA_PATHS_MASK];

	*role = CA_PATH_NONE, *shift = 0, *keeps = NO, *zeroes = NO;
	if (v == nil || f == nil || !(writes >> CA_PATHS_MASK & 1)) {
		return;
	}
	if ([v hasPrefix:@"path_rect_vert"] && [f hasPrefix:@"path_rect_frag"]) {
		*role = CA_PATH_RECT;
	} else if ([v hasPrefix:@"path_cubic_vert_0"] && [f hasPrefix:@"path_cubic_frag"]) {
		*role = CA_PATH_CUBIC, *shift = 1;   /* (each cubic in two pieces: the instance over 2 is the cubic) */
	} else if ([v hasPrefix:@"path_cubic_vert_1"] && [f hasPrefix:@"path_cubic_frag"]) {
		*role = CA_PATH_CUBIC, *shift = 3;   /* (in eight) */
	} else if ([v hasPrefix:@"path_blit_vert"] && [f hasPrefix:@"path_blit_frag"]) {
		*role = CA_PATH_BLIT;
	} else if ([v hasPrefix:@"path_blit_vert"] && [f hasPrefix:@"path_clear_frag"] && writes == 1u << CA_PATHS_MASK) {
		*role = CA_PATH_CLEAR;
	}
	*zeroes = (*role == CA_PATH_BLIT || *role == CA_PATH_CLEAR) && ![mask isBlendingEnabled] && ([mask writeMask] & MTLColorWriteMaskRed) != 0;
	if (*role == CA_PATH_BLIT) {
		/* every colour it writes kept where the coverage is 0, and the mask either written 0 (where it is 0) or kept */
		*keeps = *zeroes || hm_blend_keeps_on_zero(mask);
		for (unsigned i = 0; i < 8; i++) {
			if (i != CA_PATHS_MASK && (writes >> i & 1) && !hm_blend_keeps_on_zero([[d colorAttachments] objectAtIndexedSubscript:i])) *keeps = NO;
		}
	}
	if (*role == CA_PATH_CLEAR) {
		*keeps = *zeroes;   /* (0 written where it is 0) */
	}
	if ([v hasPrefix:@"path_"]) {
		hm_print("paths: %s+%s is %s: writes %#x; the mask %s, write mask %#lx; %s%s\n", [v UTF8String], [f UTF8String],
			 (const char *[]){"none of the four", "path_rect", "path_cubic", "path_blit", "path_clear"}[*role], writes,
			 [mask isBlendingEnabled] ? "blended" : "not blended", (unsigned long)[mask writeMask],
			 *keeps ? "cut to the map" : "drawn as it is", *zeroes ? ", the mask 0 after it" : "");
	}
}

/* the map at an encoder's start: when its pass has an attachment for the mask, every column of every band unless the
 * pass clears the mask to 0 */
static void
hm_mask_begin(const struct arcturus_engine_render_pass *pass, struct ca_paths_map *map)
{
	const struct arcturus_engine_color_attachment *a = &pass->more[CA_PATHS_MASK - 1];

	memset(map, 0, sizeof(*map));
	if (!hm_paths_on() || (hm_gmem_off() & 256) != 0 || a->texture == NULL) {   /* (metal_gmem_off's 256: as metal_paths=0, to cycle) */
		return;
	}
	const unsigned w = MAX(1u, arcturus_engine_texture_width(a->texture) >> a->level), h = MAX(1u, arcturus_engine_texture_height(a->texture) >> a->level);
	const BOOL cleared = a->load_action == 2 && a->clear_color[0] == 0;

	ca_paths_begin(map, w, h, cleared);
	static unsigned told;
	if (told < 3 && (hm_fps_on() || hm_tracing())) {
		told++;
		hm_print("paths: a pass with a mask attachment, %ux%u: %u bands, %s; attachments 0 format %u load %u store %u, 1 format %u load %u "
			 "store %u, 2 format %u load %u store %u\n", w, h, map->bands, cleared ? "cleared" : "every column marked",
			 pass->color0 ? arcturus_engine_texture_format(pass->color0) : 0, pass->load_action, pass->store_action,
			 pass->more[0].texture ? arcturus_engine_texture_format(pass->more[0].texture) : 0, pass->more[0].load_action, pass->more[0].store_action,
			 arcturus_engine_texture_format(a->texture), a->load_action, a->store_action);
	}
}

/* NEED bytes of the vertex stage's buffer I from its offset, or NULL */
static const void *
hm_vs_bytes(arcturus_engine_buffer *const *vs, const uint64_t *offsets, unsigned count, unsigned i, uint64_t need)
{
	if (i >= count || vs[i] == NULL || arcturus_engine_buffer_contents(vs[i]) == NULL || arcturus_engine_buffer_length(vs[i]) < offsets[i] + need) return NULL;
	return (const uint8_t *)arcturus_engine_buffer_contents(vs[i]) + offsets[i];
}

@implementation ArcturusRenderPipelineState

/* the base declares the public protocol itself; declared again so that a conformsToProtocol: is a static yes whatever
 * this Metal's adoption list says, as the sampler does */
+ (void)load
{
	hm_adopt(self, @protocol(MTLRenderPipelineState), "MTLRenderPipelineState");
}

/* boot-arg metal_trace_release (a diagnostic): the release that frees a render pipeline state says so, with its label
 * and who called -- each frame as its image and the offset in it, for the host to name (ipsw dyld a2s). A state freed
 * while a client still draws with it is otherwise seen only as some other object at its address. */
- (oneway void)release
{
	static int traced = -1;

	if (traced < 0) {
		char args[1024] = {0};
		size_t size = sizeof(args) - 1;
		traced = sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 && strstr(args, "metal_trace_release") != NULL;
	}
	if (traced && [self retainCount] == 1) {
		char what[128];
		NSString *label = [(id<MTLRenderPipelineState>)self label];
		snprintf(what, sizeof(what), "trace: freeing render pipeline state %p \"%s\":", (void *)self,
			 label != nil ? [label UTF8String] : "-");
		hm_print_callers(what);
	}
	[super release];
}

HM_REFUSES_OUT_LOUD

- (instancetype)initWithHakiosDevice:(ArcturusDevice *)device program:(arcturus_engine_program *)program
			  descriptor:(MTLRenderPipelineDescriptor *)descriptor
{
	/* the designated initialiser, given a descriptor -newRenderPipelineStateWithDescriptor:error: has already checked
	 * (non-nil, the right class, no tessellation-with-ICB): it keeps the label (copied) and the device, reads
	 * supportIndirectCommandBuffers, textureWriteRoundingMode and meshFunction (nil here), and answers <MTLRenderPipelineState> from them */
	self = [super initWithDevice:device pipelineStateDescriptor:descriptor];
	if (self == nil) {
		arcturus_engine_program_free(program);
		return nil;
	}
	_hakiosDevice = [device retain];
	_program = program;
	_hakiosUniqueIdentifier = hm_next_resource_id();
	_colorWrites = arcturus_engine_program_color_writes(program);
	pthread_mutex_init(&_specLock, NULL);
	hm_path_judge(descriptor, _colorWrites, &_pathRole, &_pathShift, &_pathKeepsOnZero, &_pathZeroes);
	return self;
}

- (void)hakiosSetPatch:(const struct arcturus_engine_patch_pipeline *)patch { _patch = *patch; }
- (const struct arcturus_engine_patch_pipeline *)hakiosPatch { return _patch.patch_type ? &_patch : NULL; }
- (unsigned)hakiosPathRole { return _pathRole; }
- (unsigned)hakiosPathShift { return _pathShift; }
- (BOOL)hakiosPathKeepsOnZero { return _pathKeepsOnZero; }
- (BOOL)hakiosPathZeroes { return _pathZeroes; }
- (unsigned)hakiosColorWrites { return _colorWrites; }

- (void)dealloc
{
	for (id v in [_specialised objectEnumerator]) {
		if ([v isKindOfClass:[NSValue class]]) arcturus_engine_program_free((arcturus_engine_program *)[v pointerValue]);
	}
	free(_glassHistory);
	[_specTrace release];
	[_specialised release];
	[_fsAir release];
	if (_program != NULL) {
		arcturus_engine_program_free(_program);   /* a draw in flight keeps its own reference */
	}
	[_hakiosDevice release];
	pthread_mutex_destroy(&_specLock);
	[super dealloc];
}

- (arcturus_engine_program *)hakiosProgram { return _program; }

/* boot-arg metal_nospec: every draw with the pipeline's own program, no uber shader specialised */
static BOOL
hm_spec_off(void)
{
	static int off = -1;

	if (off < 0) {
		off = hm_boot_arg_set("metal_nospec");
	}
	return off != 0;
}

static bool
hm_spec_process_excluded(void)
{
	static int excluded = -1;

	if (excluded < 0) {
		const char *name = getprogname();

		excluded = name != NULL && strcmp(name, "iconservicesagent") == 0;
	}
	return excluded != 0;
}

/* boot-arg arcturus_spec_words=N (or metal_spec_words=N): fragment stage size in instruction words from which a pipeline's
 * program is specialised for its deciding buffer (1200 by default: catches CoreAnimation uber shaders and
 * glass_background_cr_lph ~1600 words so first-open glass passes don't fall back to unspecialised multi-ms shaders). */
static unsigned
hm_spec_words(void)
{
	static int words = -1;

	if (words < 0) {
		char val[64] = {0};

		words = 1200;
		if (hm_boot_arg_value("metal_spec_words=", val, sizeof(val))) {
			words = atoi(val);
			if (words < 64) words = 64;
		}
	}
	return (unsigned)words;
}

/* ArcFetch encodes serially on a single pipeline. The reference draw
 * must bypass the cache even when the corresponding key is already hot. */
- (BOOL)arcturusGlassTrial:(BOOL)enabled
{
	if (!hm_glass_probe || !_glassHistory) return NO;
	_glassReference = !enabled;
	return YES;
}

- (unsigned)arcturusGlassHits
{
	return hm_glass_probe && _glassHistory ? __atomic_load_n(&_glassHistory->uses, __ATOMIC_RELAXED) : 0;
}

/* An uber shader -- a fragment stage of thousands of instructions that reads a small constant buffer -- takes its path
 * through them by that buffer's bytes in every fragment: CoreAnimation's fixed_frag_lph_cpf is 15 000 instructions and
 * one of its draws took 9.6 ms over 1.2 million pixels with its textures' reads gone or not, when the path its
 * configuration takes is 16 to 48 instructions. Such a pipeline keeps its fragment function so that a program can be
 * compiled for each content of the buffer (arcturus_engine_program_specialize). */
- (void)hakiosKeepFragment:(NSData *)air constants:(const arcturus_engine_constant *)constants count:(unsigned)count
{
	_specBinding = -1;
	/* (Exclude iconservicesagent explicitly and non-window-server buffers above index 1 so RenderBox's uber_fragment buffer 6
	 * never specialises into partial icons, while SpringBoard/Preferences/Control Center uber shaders do.) */
	const bool fixture = hm_glass_probe && hm_glass_fixture(arcturus_engine_program_name(_program));
	if (hm_spec_off() || (!fixture && arcturus_engine_program_stage_words(_program, 1) < hm_spec_words()) ||
	    hm_spec_process_excluded()) return;
	for (unsigned i = 0; i < arcturus_engine_program_resource_count(_program, 1); i++) {
		unsigned kind, index, size;

		if (arcturus_engine_program_resource(_program, 1, i, &kind, &index, &size) != 0 ||
		    kind != ARCTURUS_ENGINE_RESOURCE_CONSTANT_BUFFER) continue;
		if (count <= 64 && ((hm_glass_fold && hm_glass_block(arcturus_engine_program_name(_program),
		        arcturus_engine_program_stage_words(_program, 1), index, size)) ||
		        (fixture && index == 1 && size == HM_GLASS_BLOCK)) && !hm_boot_arg_set("metal_spec_whole=1")) {
			_glassHistory = calloc(1, sizeof(*_glassHistory));
			if (_glassHistory) {
				_specBinding = (int)index;
				_specLength = HM_GLASS_PREFIX;
				break;
			}
		}
		if (size != 0 && size <= 256 && (_specBinding < 0 || (unsigned)index < (unsigned)_specBinding)) {
			_specBinding = (int)index;
			_specLength = size;
		}
	}
	if (_specBinding < 0 || (!hm_window_server() && _specBinding > 1)) {
		_specBinding = -1;
		return;
	}
	_fsAir = [air retain];
	_fsConstantCount = count < 64 ? count : 64;
	memcpy(_fsConstants, constants, _fsConstantCount * sizeof(*constants));
	_specialised = [[NSMutableDictionary alloc] init];
}

/* the program for a draw whose fragment buffers are BUFFERS: the one compiled for what the deciding buffer holds, or
 * the pipeline's own while that one compiles (on queues of their own: a compilation is 0.4 s on the host and 1 to 2.5 s
 * on the phone, and a frame must not wait for it). HM_SPEC_QUEUES of them, a variant to each in turn: Settings asked
 * for 140 in a minute, one queue took them one after another, and its draws went unspecialised (3 to 8 ms each instead
 * of tens of microseconds) all that time; every thread has its own compiler (arcturus-engine's compiler.cpp), so they
 * compile at once on the cores the window server leaves. HM_SPEC_MAX contents at most a pipeline; past them the pipeline's
 * own.
 *
 * Once a pipeline's specialisations have shown themselves cheap (HM_SPEC_SYNC_AFTER of them, HM_SPEC_SYNC_US each on average
 * at most), a new content's is compiled in the draw that first needs it, not behind it. The glass over Maps (VfxXgh+A3Xghfc)
 * is an uber shader of 57504 instruction words whose specialisations take 64 to 480 and 0 to 5 ms to compile; its contents
 * change as the map moves, and with 64 at most and each new one drawn first by the uber shader, the pass that draws it
 * took 25-27 ms of the GPU in frame after frame once the 64 were spent (tour drw1, 25.11: exactly 64 of them in half a
 * minute of Maps). */
#define HM_SPEC_QUEUES 3
#define HM_SPEC_MAX 1024
#define HM_SPEC_SYNC_AFTER 8
#define HM_SPEC_SYNC_US 1200
/*
 * The bytes of an uber shader's buffer that choose its path (arcturus_engine_function_control_bytes), by its module, its
 * constants, the binding, the length and the compiler: one answer for every pipeline of that shader in the process, and
 * kept beside the compiled stages for the next boot (fold-KEY in the stage cache's directory). Asked by each pipeline
 * anew, a translation of CoreAnimation's uber shader on a queue of its own (0.15-1 s), a pipeline new to the process --
 * an application's snapshot surface as it closed, a format not seen yet -- drew with the uber shader itself meanwhile:
 * 22-30 ms a pass of 6 to 11 draws over 832x1792, the first frames of Settings closing (setc1, 26.11).
 */
static pthread_mutex_t hm_folds_lock = PTHREAD_MUTEX_INITIALIZER;
static NSMutableDictionary *hm_folds;

static uint64_t
hm_fold_key(NSData *air, const arcturus_engine_constant *constants, unsigned count, int binding, unsigned length)
{
	uint64_t h = 0xcbf29ce484222325ull;
	const uint8_t *a = [air bytes];
	const char *build = arcturus_engine_compiler_build();

	for (NSUInteger i = 0; i < [air length]; i++) h = (h ^ a[i]) * 0x100000001b3ull;
	for (unsigned i = 0; i < count; i++) {
		h = (h ^ constants[i].index) * 0x100000001b3ull;
		h = (h ^ constants[i].bits) * 0x100000001b3ull;
	}
	h = (h ^ (uint32_t)binding) * 0x100000001b3ull;
	h = (h ^ length) * 0x100000001b3ull;
	for (const char *c = build != NULL ? build : ""; *c != 0; c++) h = (h ^ (uint8_t)*c) * 0x100000001b3ull;
	return h;
}

/*
 * The file of a fold in DIR (the writable cache when NULL): named as a stage of this compiler's generation is, GEN-fold-KEY.stage, so
 * that it goes where the stages go -- bench-out.py's --stages keeps the generation's *.stage files in the seed, and
 * root26-darwin.sh puts the seed's *.stage into the next image. As "fold-KEY" it stayed in /private/var, which starts empty at every
 * boot: every boot translated CoreAnimation's uber shaders again to find their folds, and the glass's (VfxXgh+A3Xghfc, 57024 words)
 * drew with its own program meanwhile -- 456 to 817 of its draws, a full-screen one 16 to 25 ms, a pass of 42 ms
 * (logs/113610-run.log, logs/124854-run.log). Boot-arg metal_fold_seed=0: the image's seed not looked in for one, as before.
 */
static BOOL
hm_fold_path_in(const char *dir, uint64_t key, char *path, size_t size)
{
	if (dir == NULL) dir = getenv("ARCTURUS_ENGINE_CACHE");
	return dir != NULL && *dir != 0 &&
	       snprintf(path, size, "%s/%08x-fold-%016llx.stage", dir, arcturus_engine_cache_generation(), (unsigned long long)key) < (int)size;
}

static BOOL
hm_fold_path(uint64_t key, char *path, size_t size)
{
	return hm_fold_path_in(NULL, key, path, size);
}

/* a fold's LENGTH bytes from PATH: the file exactly that long */
static BOOL
hm_fold_read(const char *path, uint8_t *fold, unsigned length)
{
	FILE *f = fopen(path, "rb");
	if (f == NULL) return NO;
	const size_t got = fread(fold, 1, length, f);
	const int more = fgetc(f);
	fclose(f);
	return got == length && more == EOF;
}

static BOOL
hm_fold_known(uint64_t key, uint8_t *fold, unsigned length)
{
	NSData *d;
	char path[512];

	pthread_mutex_lock(&hm_folds_lock);
	d = [[hm_folds objectForKey:@(key)] retain];
	pthread_mutex_unlock(&hm_folds_lock);
	if (d != nil) {
		BOOL ok = [d length] == length;
		if (ok) memcpy(fold, [d bytes], length);
		[d release];
		return ok;
	}
	BOOL found = hm_fold_path(key, path, sizeof(path)) && hm_fold_read(path, fold, length);
	/* (then the image's seed, read-only, its directories ':' between them, as the stages' are: compiler.cpp's compileStageCached) */
	const char *seed = getenv("ARCTURUS_ENGINE_CACHE_SEED");
	static int seedOff = -1;
	if (seedOff < 0) seedOff = hm_boot_arg_set("metal_fold_seed=0");
	for (const char *p = seed; !found && !seedOff && p != NULL && *p != 0;) {
		const char *colon = strchr(p, ':');
		char dir[400];
		const size_t n = colon != NULL ? (size_t)(colon - p) : strlen(p);
		const BOOL fits = n != 0 && n < sizeof(dir);
		if (fits) memcpy(dir, p, n), dir[n] = 0;
		p = colon != NULL ? colon + 1 : NULL;
		if (!fits) continue;
		found = hm_fold_path_in(dir, key, path, sizeof(path)) && hm_fold_read(path, fold, length);
	}
	if (!found) return NO;
	pthread_mutex_lock(&hm_folds_lock);
	if (hm_folds == nil) hm_folds = [[NSMutableDictionary alloc] init];
	[hm_folds setObject:[NSData dataWithBytes:fold length:length] forKey:@(key)];
	pthread_mutex_unlock(&hm_folds_lock);
	return YES;
}

static void
hm_fold_keep(uint64_t key, const uint8_t *fold, unsigned length)
{
	char path[512], tmp[540];

	pthread_mutex_lock(&hm_folds_lock);
	if (hm_folds == nil) hm_folds = [[NSMutableDictionary alloc] init];
	[hm_folds setObject:[NSData dataWithBytes:fold length:length] forKey:@(key)];
	pthread_mutex_unlock(&hm_folds_lock);
	if (hm_cache_readonly || !hm_fold_path(key, path, sizeof(path))) return;
	snprintf(tmp, sizeof(tmp), "%s.%d", path, getpid());
	FILE *f = fopen(tmp, "wb");
	if (f == NULL) return;
	const BOOL ok = fwrite(fold, 1, length, f) == length;
	if (fclose(f) == 0 && ok) {
		rename(tmp, path);
	} else {
		unlink(tmp);
	}
}

static void
hm_warmup_write_status(uint32_t done, uint32_t total, int running, uint32_t folds, const char *label)
{
	if (hm_cache_readonly) return;
	const char *path = "/private/var/tmp/arcturus_warmup.status";
	char tmp[96];
	snprintf(tmp, sizeof(tmp), "%s.%d", path, getpid());
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) return;
	char buf[160];
	int len = snprintf(buf, sizeof(buf), "%u/%u/%d/%u/%s\n", done, total, running, folds,
	                   (label != NULL && *label != 0) ? label : "arcturus");
	if (len > 0) (void)write(fd, buf, (size_t)len);
	fchmod(fd, 0644);
	close(fd);
	rename(tmp, path);
}

static void
hm_prewarm_scan_dir(const char *dir, const char *prefix, size_t prefixLen, NSMutableArray *paths)
{
	if (dir == NULL || *dir == 0) return;
	DIR *d = opendir(dir);
	if (d == NULL) return;
	struct dirent *ent;
	while ((ent = readdir(d)) != NULL) {
		const size_t nlen = strlen(ent->d_name);
		if (nlen <= prefixLen + 6) continue;
		if (strncmp(ent->d_name, prefix, prefixLen) != 0) continue;
		const BOOL isStage = strcmp(ent->d_name + nlen - 6, ".stage") == 0;
		const BOOL isKernel = nlen > prefixLen + 7 && strcmp(ent->d_name + nlen - 7, ".kernel") == 0;
		if (!isStage && !isKernel) continue;
		NSString *full = [[NSString alloc] initWithFormat:@"%s/%s", dir, ent->d_name];
		[paths addObject:full];
		[full release];
	}
	closedir(d);
}

/* Preload all current-generation fold masks into hm_folds and stream .stage binaries into the OS page
 * cache while publishing real progress to /private/var/tmp/arcturus_warmup.status for SpringBoard's HUD. */
static void
hm_prewarm_start(void)
{
	const uint32_t gen = arcturus_engine_cache_generation();
	char prefix[16], foldPrefix[24];
	snprintf(prefix, sizeof(prefix), "%08x-", gen);
	snprintf(foldPrefix, sizeof(foldPrefix), "%08x-fold-", gen);
	const size_t prefixLen = strlen(prefix), foldPrefixLen = strlen(foldPrefix);

	NSMutableArray *paths = [[NSMutableArray alloc] init];
	const char *seed = getenv("ARCTURUS_ENGINE_CACHE_SEED");
	for (const char *p = seed; p != NULL && *p != 0;) {
		const char *colon = strchr(p, ':');
		char dir[400];
		const size_t n = colon != NULL ? (size_t)(colon - p) : strlen(p);
		if (n != 0 && n < sizeof(dir)) {
			memcpy(dir, p, n);
			dir[n] = 0;
			hm_prewarm_scan_dir(dir, prefix, prefixLen, paths);
		}
		p = colon != NULL ? colon + 1 : NULL;
	}
	hm_prewarm_scan_dir(getenv("ARCTURUS_ENGINE_CACHE"), prefix, prefixLen, paths);

	const uint32_t total = (uint32_t)[paths count];
	if (total == 0) {
		hm_print("cache warmup: 0 stages found in seed/cache paths\n");
		hm_warmup_write_status(0, 0, 0, 0, "none");
		[paths release];
		return;
	}
	hm_warmup_write_status(0, total, 0, 0, "waiting_for_start");
	/* No status file in read-only mode, so the HUD will have nothing to acknowledge. */
	if (!hm_cache_readonly && !hm_boot_arg_set("arcturus_hud=0")) {
		for (unsigned waitMs = 0; waitMs < 300000; waitMs += 40) {
			if (access("/private/var/tmp/arcturus_warmup.go", F_OK) == 0) break;
			if (access("/private/var/tmp/arcturus_warmup.done", F_OK) == 0) {
				[paths release];
				return;
			}
			usleep(40000);
		}
		if (access("/private/var/tmp/arcturus_warmup.go", F_OK) != 0) {
			[paths release];
			return;
		}
	}
	hm_warmup_write_status(0, total, 1, 0, "init");
	uint8_t scratch[16384];
	uint32_t done = 0, folds = 0;
	for (NSString *full in paths) {
		const char *cpath = [full UTF8String];
		const char *base = strrchr(cpath, '/');
		base = base != NULL ? base + 1 : cpath;
		char stageLabel[48] = "stage";
		if (strncmp(base, foldPrefix, foldPrefixLen) == 0) {
			unsigned long long key = 0;
			if (sscanf(base + foldPrefixLen, "%16llx.stage", &key) == 1 && key != 0) {
				snprintf(stageLabel, sizeof(stageLabel), "fold_%08llx", key & 0xffffffffull);
				int fd = open(cpath, O_RDONLY);
				if (fd >= 0) {
					uint8_t fold[256];
					ssize_t got = read(fd, fold, sizeof(fold));
					close(fd);
					if (got > 0 && got < (ssize_t)sizeof(fold)) {
						pthread_mutex_lock(&hm_folds_lock);
						if (hm_folds == nil) hm_folds = [[NSMutableDictionary alloc] init];
						[hm_folds setObject:[NSData dataWithBytes:fold length:(NSUInteger)got] forKey:@((uint64_t)key)];
						pthread_mutex_unlock(&hm_folds_lock);
						folds++;
					}
				}
			}
		} else {
			const char *dash = strchr(base, '-');
			const char *dot = strstr(base, ".stage");
			if (dot == NULL) dot = strstr(base, ".kernel");
			if (dash != NULL && dot != NULL && dot > dash + 1) {
				size_t len = (size_t)(dot - (dash + 1));
				if (len > 16) len = 16;
				snprintf(stageLabel, sizeof(stageLabel), "ir3_%.*s", (int)len, dash + 1);
			}
			int fd = open(cpath, O_RDONLY);
			if (fd >= 0) {
				while (read(fd, scratch, sizeof(scratch)) > 0) {}
				close(fd);
			}
		}
		done++;
		if (done == total || (done & 15u) == 0) {
			hm_warmup_write_status(done, total, done < total ? 1 : 0, folds, stageLabel);
		}
	}
	hm_print("cache warmup: preloaded %u stages (%u folds) into memory\n", total, folds);
	[paths release];
}

- (arcturus_engine_program *)hakiosProgramFor:(arcturus_engine_buffer *const *)buffers copied:(NSUInteger)copied offsets:(const uint64_t *)offsets count:(unsigned)count trace:(struct hm_spec_note *)note
{
	static dispatch_queue_t compiling[HM_SPEC_QUEUES];
	static unsigned turn;
	static dispatch_once_t once;

	if (_specBinding < 0 || _glassReference) return _program;
	if (note) {
		note->pipeline = (unsigned)_hakiosUniqueIdentifier;
		note->decision = 'B';
	}
	if ((unsigned)_specBinding >= count || buffers[_specBinding] == NULL) return [self hakiosSpecSaid:1], _program;
	const uint64_t length = arcturus_engine_buffer_length(buffers[_specBinding]), at = offsets[_specBinding];
	if (_glassHistory && !hm_glass_bytes(copied, length, at)) {
		const unsigned n = __atomic_add_fetch(&_glassHistory->skipped, 1, __ATOMIC_RELAXED);
		if (n == 1 || !(n % 120)) hm_print("glass-fold: skipped=%u reason=mutable-or-short\n", n);
		return _program;
	}
	const uint8_t *bytes = (const uint8_t *)arcturus_engine_buffer_contents(buffers[_specBinding]);
	if (bytes == NULL || at > length || length - at < _specLength) return [self hakiosSpecSaid:1], _program;
	dispatch_once(&once, ^{
		/* Run background shader specialization at USER_INITIATED so missing glass variants finish rapidly on A78 cores
		 * instead of starving on utility queues while frames fall back to unspecialized uber shaders. */
		dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0);
		for (unsigned i = 0; i < HM_SPEC_QUEUES; i++) {
			compiling[i] = dispatch_queue_create("org.arcturus.engine.specialise", attr);
		}
	});
	/* the bytes that choose the path, found once (a translation of the uber shader: on a queue of the compiles, the frame
	 * drawn meanwhile by its own program); with boot-arg metal_spec_whole=1, every byte, as before */
	BOOL ask = NO;
	pthread_mutex_lock(&_specLock);
	if (!_specFoldKnown && !_specFoldAsked) _specFoldAsked = ask = YES;
	pthread_mutex_unlock(&_specLock);
	/* (said before, by this process or on an earlier boot: hm_fold_known) */
	const uint64_t foldKey = ask ? hm_fold_key(_fsAir, _fsConstants, _fsConstantCount, _specBinding, _specLength) : 0;
	if (ask && !hm_boot_arg_set("metal_spec_whole=1")) {
		uint8_t fold[256];
		if (hm_fold_known(foldKey, fold, _specLength)) {
			pthread_mutex_lock(&_specLock);
			memcpy(_specFold, fold, _specLength);
			_specFoldKnown = YES;
			pthread_mutex_unlock(&_specLock);
			ask = NO;
		}
	}
	if (ask) {
		[self retain];
		dispatch_async(compiling[__atomic_fetch_add(&turn, 1, __ATOMIC_RELAXED) % HM_SPEC_QUEUES], ^{
			uint8_t fold[256];
			static int whole = -1;
			if (whole < 0) whole = hm_boot_arg_set("metal_spec_whole=1");
			int ok = !whole ? arcturus_engine_function_control_bytes([_fsAir bytes], [_fsAir length], _fsConstants, _fsConstantCount,
									      (unsigned)_specBinding, _specLength, fold) : -1;
			unsigned control = 0;
			for (unsigned i = 0; i < _specLength; i++) {
				if (ok != 0) fold[i] = _glassHistory ? 0 : 1;   /* abandon the trial if the compiler cannot prove a mask */
				control += fold[i] != 0;
			}
			if (!_glassHistory && hm_fps_on()) {
				hm_print("specialise: %s: %u of the %u bytes of its buffer %d choose its path%s\n", arcturus_engine_program_name(_program),
					 control, _specLength, _specBinding, ok != 0 ? (whole ? " (metal_spec_whole=1)" : " (not said: all of them)") : "");
			}
			pthread_mutex_lock(&_specLock);
			memcpy(_specFold, fold, _specLength);
			__atomic_store_n(&_specFoldKnown, YES, __ATOMIC_RELEASE);
			pthread_mutex_unlock(&_specLock);
			if (ok == 0 && !whole) hm_fold_keep(foldKey, fold, _specLength);
			[self release];
		});
	}
	if (!__atomic_load_n(&_specFoldKnown, __ATOMIC_ACQUIRE)) {
		if (note) note->decision = 'F';
		return [self hakiosSpecSaid:2], _program;
	}
	uint8_t chosen[256];
	uint64_t fastHash = 0xcbf29ce484222325ull;
	const uint8_t *compileFold = _specFold;
	if (_glassHistory) {
		pthread_mutex_lock(&_specLock);
		const bool last = _glassHistory->samples == 3;
		const bool ready = hm_glass_key(_glassHistory, bytes + at, _specFold, chosen);
		pthread_mutex_unlock(&_specLock);
		if (last) hm_print("glass-fold: controls=%u/%u after=4\n", _glassHistory->controls, HM_GLASS_PREFIX);
		if (!ready) return _program;
		compileFold = _glassHistory->mask;
	} else {
		for (unsigned i = 0; i < _specLength; i++) {
			const uint8_t v = _specFold[i] != 0 ? bytes[at + i] : 0;
			chosen[i] = v;
			fastHash = (fastHash ^ v) * 0x100000001b3ull;
		}
	}
	arcturus_engine_program *found = _program;
	BOOL start = NO, cheap = NO, capped = NO;
	const BOOL useFast = _specLength <= 64;
	enum { SpecRunning = 1u << 16, SpecRefused = 1u << 17 };
	unsigned variant = 0, progress = 0;

	pthread_mutex_lock(&_specLock);
	if (useFast) {
		for (unsigned i = 0; i < 32; i++) {
			if (_specFast[i].prog != NULL && _specFast[i].hash == fastHash && _specFast[i].len == _specLength &&
			    memcmp(_specFast[i].bytes, chosen, _specLength) == 0) {
				found = _specFast[i].prog;
				if (note) variant = _specFast[i].variant;
				break;
			}
		}
	}
	if (found != _program) {
		/* Fast cache hit: no NSData allocation, no NSDictionary hash. */
	} else {
		NSData *key = [[NSData alloc] initWithBytes:chosen length:_specLength];
		id have = [_specialised objectForKey:key];
		if (note) {
			progress = [[_specTrace objectForKey:key] unsignedIntValue];
			variant = progress & 0xffffu;
		}

		if ([have isKindOfClass:[NSValue class]]) {
			found = (arcturus_engine_program *)[have pointerValue];
			if (useFast && found != _program) {
				const unsigned slot = _specFastNext++ & 31u;
				_specFast[slot].hash = fastHash;
				_specFast[slot].prog = found;
				_specFast[slot].len = (uint8_t)_specLength;
				_specFast[slot].variant = (uint16_t)variant;
				memcpy(_specFast[slot].bytes, chosen, _specLength);
			}
		} else if (have == nil && [_specialised count] < (_glassHistory ? HM_GLASS_LIMIT : HM_SPEC_MAX)) {
			[_specialised setObject:[NSNull null] forKey:key];
			if (note) {
				if (!_specTrace) _specTrace = [[NSMutableDictionary alloc] init];
				variant = (unsigned)[_specialised count];
				[_specTrace setObject:@(variant) forKey:key];
			}
			start = YES;
			unsigned fast = 0;
			for (unsigned i = 0; i < 8; i++) fast += _specRecentNs[i] != 0 && _specRecentNs[i] <= (uint32_t)HM_SPEC_SYNC_US * 1000;
			/* (most of the last 8: the first of a module is its translation, 0.15-1 s, and a few miss the stage cache) */
			cheap = !_glassHistory && _specCompiled >= HM_SPEC_SYNC_AFTER && fast >= 6;
		} else if (have == nil) {
			capped = YES;
		}
		[key release];
	}
	pthread_mutex_unlock(&_specLock);
	if (note) {
		note->variant = variant;
		note->decision = found != _program ? 'H' : start ? 'Q' : capped ? 'L' :
			(progress & SpecRefused) ? 'R' : (progress & SpecRunning) ? 'C' : 'W';
	}
	if (found != _program) {
		if (_glassHistory) {
			const unsigned n = __atomic_add_fetch(&_glassHistory->uses, 1, __ATOMIC_RELAXED);
			if (n == 1 || !(n % 60)) hm_print("glass-fold: hits=%u words=%u\n", n, arcturus_engine_program_stage_words(found, 1));
		}
		[self hakiosSpecSaid:0];
		return found;
	}
	NSData *key = start ? [NSData dataWithBytes:chosen length:_specLength] : nil;
	if (start && cheap) {
		/* (here and now: cheaper than a frame of the uber shader) */
		struct timespec t0, t1;

		clock_gettime(CLOCK_MONOTONIC, &t0);
		arcturus_engine_program *p = arcturus_engine_program_specialize_part(_program, [_fsAir bytes], [_fsAir length], _fsConstants,
									      _fsConstantCount, (unsigned)_specBinding, [key bytes], compileFold,
									      [key length]);
		clock_gettime(CLOCK_MONOTONIC, &t1);
		pthread_mutex_lock(&_specLock);
		if (p != NULL) {
			const uint64_t ns = (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000ull + (uint64_t)(t1.tv_nsec - t0.tv_nsec);
			[_specialised setObject:[NSValue valueWithPointer:p] forKey:key];
			if (useFast) {
				const unsigned slot = _specFastNext++ & 31u;
				_specFast[slot].hash = fastHash;
				_specFast[slot].prog = p;
				_specFast[slot].len = (uint8_t)_specLength;
				_specFast[slot].variant = (uint16_t)variant;
				memcpy(_specFast[slot].bytes, chosen, _specLength);
			}
			_specRecentNs[_specCompiled % 8] = (uint32_t)MIN(ns, (uint64_t)UINT32_MAX);
			_specCompiled++;
			_specCompileNs += ns;
		}
		if (note) note->decision = p ? 'S' : 'R';
		if (!p && variant) [_specTrace setObject:@(variant | SpecRefused) forKey:key];
		/* (a refusal leaves its NSNull: that content is drawn by the pipeline's own program from now on) */
		pthread_mutex_unlock(&_specLock);
		if (p == NULL) {
			hm_print("specialise: %s for its buffer %d: %s; its own program goes on for that content\n", arcturus_engine_program_name(_program),
				 _specBinding, arcturus_engine_error());
		} else {
			[self hakiosSpecSaid:0];
			return p;
		}
		start = NO;
	}
	if (start) {
		/* (one the stage cache holds, from this boot or an earlier one, taken here and now: no compile, a file read, the
		 * frame not drawn by the uber shader meanwhile) */
		arcturus_engine_program *p = arcturus_engine_program_specialize_cached(_program, [_fsAir bytes], [_fsAir length], _fsConstants,
										 _fsConstantCount, (unsigned)_specBinding, [key bytes], compileFold,
										 [key length]);
		if (p && _glassHistory && !hm_glass_shorter(arcturus_engine_program_stage_words(_program, 1),
		        arcturus_engine_program_stage_words(p, 1))) {
			arcturus_engine_program_free(p);
			hm_print("glass-fold: rejected cache reason=length\n");
			return _program;
		}
		if (p != NULL) {
			pthread_mutex_lock(&_specLock);
			[_specialised setObject:[NSValue valueWithPointer:p] forKey:key];
			if (useFast) {
				const unsigned slot = _specFastNext++ & 31u;
				_specFast[slot].hash = fastHash;
				_specFast[slot].prog = p;
				_specFast[slot].len = (uint8_t)_specLength;
				_specFast[slot].variant = (uint16_t)variant;
				memcpy(_specFast[slot].bytes, chosen, _specLength);
			}
			if (_glassHistory) hm_print("glass-fold: disk hit words=%u\n", arcturus_engine_program_stage_words(p, 1));
			if (note) note->decision = 'D';
			pthread_mutex_unlock(&_specLock);
			[self hakiosSpecSaid:0];
			return p;
		}
	}
	if (start) {
		const double queuedAt = variant ? hm_now() : 0;
		[self retain];
		dispatch_async(compiling[__atomic_fetch_add(&turn, 1, __ATOMIC_RELAXED) % HM_SPEC_QUEUES], ^{
			struct timespec t0, t1;
			const double queueMs = variant ? (hm_now() - queuedAt) * 1e3 : 0;
			if (variant) {
				pthread_mutex_lock(&_specLock);
				[_specTrace setObject:@(variant | SpecRunning) forKey:key];
				pthread_mutex_unlock(&_specLock);
			}

			clock_gettime(CLOCK_MONOTONIC, &t0);
			arcturus_engine_program *p = arcturus_engine_program_specialize_part(_program, [_fsAir bytes], [_fsAir length], _fsConstants,
										      _fsConstantCount, (unsigned)_specBinding, [key bytes], compileFold,
										      [key length]);
			clock_gettime(CLOCK_MONOTONIC, &t1);
			if (_glassHistory) {
				const unsigned base = arcturus_engine_program_stage_words(_program, 1);
				const unsigned words = p ? arcturus_engine_program_stage_words(p, 1) : 0;
				if (p && !hm_glass_shorter(base, words)) {
					arcturus_engine_program_free(p);
					p = NULL;
				}
				hm_print("glass-fold: base=%u words=%u kept=%u\n", base, words, p != NULL);
			} else if (p == NULL) {
				hm_print("specialise: %s for its buffer %d: %s; its own program goes on\n", arcturus_engine_program_name(_program), _specBinding,
					 arcturus_engine_error());
			} else if (hm_fps_on()) {
				/* (and what it was compiled from, for metal/tools/sweep on the host: -f fnv:HEX, -k BINDING=the
				 * bytes in hex, -c each constant as INDEX=0xBITS) */
				char what[512];
				size_t n = 0;
				const uint8_t *k = [key bytes];
				for (NSUInteger i = 0; i < [key length] && n + 3 < sizeof(what); i++) n += (size_t)snprintf(what + n, sizeof(what) - n, "%02x", k[i]);
				for (unsigned i = 0; i < _fsConstantCount && n + 24 < sizeof(what); i++) {
					n += (size_t)snprintf(what + n, sizeof(what) - n, " %u=%llx", _fsConstants[i].index, (unsigned long long)_fsConstants[i].bits);
				}
				uint64_t fnv = 0xcbf29ce484222325ull;
				const uint8_t *a = [_fsAir bytes];
				for (NSUInteger i = 0; i < [_fsAir length]; i++) fnv = (fnv ^ a[i]) * 0x100000001b3ull;
				/* (boot-arg metal_air_dump=1: the module itself, once for each, in lines of 400 bytes as hex --
				 * "airdump: FNV LENGTH OFFSET HEX" -- for the host to put together again: CoreAnimation builds its uber
				 * shader at run time, and no metallib on the disk holds it. 400 bytes a line: the console cuts a line at
				 * 1022 characters, and 480 lost the last three of each) */
				static uint64_t dumped[8];
				static int dump = -1;
				if (dump < 0) {
					char args[1024] = "";
					size_t size = sizeof(args) - 1;
					dump = sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 && strstr(args, "metal_air_dump=1") != NULL;
				}
				for (unsigned d = 0; dump && d < 8; d++) {
					if (dumped[d] == fnv) break;
					if (dumped[d] != 0) continue;
					dumped[d] = fnv;
					for (NSUInteger off = 0; off < [_fsAir length]; off += 400) {
						char hex[801];
						const NSUInteger end = MIN([_fsAir length], off + 400);
						for (NSUInteger i = off; i < end; i++) snprintf(hex + 2 * (i - off), 3, "%02x", a[i]);
						hm_print("airdump: %016llx %lu %lu %s\n", (unsigned long long)fnv, (unsigned long)[_fsAir length], (unsigned long)off, hex);
					}
					break;
				}
				char stamp[64] = "";
				if (variant) snprintf(stamp, sizeof(stamp), " @%u.%u queue_ms=%.1f", (unsigned)_hakiosUniqueIdentifier, variant, queueMs);
				hm_print("specialise: %s for %u bytes of its buffer %d: %u instruction words, not %u, in %.0f ms; from AIR of %lu bytes "
					 "fnv %016llx, %s%s\n", arcturus_engine_program_name(_program), _specLength, _specBinding, arcturus_engine_program_stage_words(p, 1),
					 arcturus_engine_program_stage_words(_program, 1), (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6,
					 (unsigned long)[_fsAir length], (unsigned long long)fnv, what, stamp);
			}
			pthread_mutex_lock(&_specLock);
			if (p != NULL) {
				const uint64_t ns = (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000ull + (uint64_t)(t1.tv_nsec - t0.tv_nsec);
				[_specialised setObject:[NSValue valueWithPointer:p] forKey:key];
				if (useFast) {
					const unsigned slot = _specFastNext++ & 31u;
					_specFast[slot].hash = fastHash;
					_specFast[slot].prog = p;
					_specFast[slot].len = (uint8_t)_specLength;
					_specFast[slot].variant = (uint16_t)variant;
					memcpy(_specFast[slot].bytes, [key bytes], _specLength);
				}
				_specRecentNs[_specCompiled % 8] = (uint32_t)MIN(ns, (uint64_t)UINT32_MAX);
				_specCompiled++;
				_specCompileNs += ns;
			} else if (variant) {
				[_specTrace setObject:@(variant | SpecRefused) forKey:key];
			}
			pthread_mutex_unlock(&_specLock);
			[self release];
		});
	}
	[self hakiosSpecSaid:found != _program ? 0 : capped ? 4 : 3];
	return found;
}

/* (metal_fps) a draw counted by how its program was chosen (see _specDraws), and every 600 of them a line */
- (void)hakiosSpecSaid:(unsigned)why
{
	if (!hm_fps_on()) return;
	unsigned all = 0;
	pthread_mutex_lock(&_specLock);
	_specDraws[why]++;
	for (unsigned i = 0; i < 6; i++) all += _specDraws[i];
	if (all < 600) {
		pthread_mutex_unlock(&_specLock);
		return;
	}
	hm_print("specialise: %s: of %u draws %u specialised; by its own program %u (buffer missing or short), %u (the choosing bytes not "
		 "known yet), %u (their program compiling), %u (%u contents, no more); %u compiled, %llu us each on average\n",
		 arcturus_engine_program_name(_program), all, _specDraws[0], _specDraws[1], _specDraws[2], _specDraws[3], _specDraws[4],
		 HM_SPEC_MAX, _specCompiled, _specCompiled ? (unsigned long long)(_specCompileNs / _specCompiled / 1000) : 0ull);
	memset(_specDraws, 0, sizeof(_specDraws));
	pthread_mutex_unlock(&_specLock);
}

/* The base's uniqueIdentifier is a nil-stub and its gpuResourceID is the resourceIndex ivar (0): a pipeline would be
 * told apart from every other by nothing. Answered from the textures' counter, for the same reason (never 0, never an
 * address). Matters only to argument buffers and indirect command buffers, neither of which is here. */
- (uint64_t)uniqueIdentifier { return _hakiosUniqueIdentifier; }

- (MTLResourceID)gpuResourceID
{
	MTLResourceID rid = { _hakiosUniqueIdentifier };

	return rid;
}

@end

/* ============================================================================================================
 * The render encoder: one colour attachment, state by value, each draw one pass of arcturus-engine's
 * ============================================================================================================ */

@implementation ArcturusRenderCommandEncoder

/* The public protocol is defined only in the AGX bundle on this phone (as MTLComputeCommandEncoder is); the @protocol()
 * reference compiles it into this image, and the catch-all finds every member's encoding through it. */
+ (void)load
{
	hm_adopt(self, @protocol(MTLRenderCommandEncoder), "MTLRenderCommandEncoder");
}

- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
	NSMethodSignature *s = [super methodSignatureForSelector:sel];

	return s != nil ? s : hm_signature([self class], sel);
}

/* A refused binding or state (tile buffers, function tables, imageblocks ...) is remembered and the next draw is FAILED
 * by it, as the compute encoder does: a pass drawn without one of its inputs draws something, and that something would
 * look like a result. */
- (void)forwardInvocation:(NSInvocation *)invocation
{
	hm_forward(self, invocation);
	if (_refused[0] == '\0') {
		snprintf(_refused, sizeof(_refused), "-%s was refused on this encoder", sel_getName([invocation selector]));
	}
}

/* Reached for the 34 methods _MTLCommandEncoder declares ABSTRACT (their bodies are doesNotRecognizeSelector:): the
 * object and mesh stage setters, invalidateCompressedTexture: and setThreadgroupPackingDisabled: (overridden below).
 * They are members of <MTLRenderCommandEncoder>, so the usual sentence would be false; this one says what they are. */
- (void)doesNotRecognizeSelector:(SEL)sel
{
	hm_refusal(self, sel, hm_protocol_signature([self class], sel) != nil
			       ? "is abstract in the base command encoder (an object/mesh stage or compressed-texture method); "
				 "mesh shading is not served here"
			       : "is declared by no protocol in this process and implemented by nothing in its class chain; it raises");
	[super doesNotRecognizeSelector:sel];
}

- (instancetype)initWithHakiosCommandBuffer:(ArcturusCommandBuffer *)commandBuffer pass:(const struct arcturus_engine_render_pass *)pass
			       colorTexture:(ArcturusTexture *)texture
{
	return [self initWithHakiosCommandBuffer:commandBuffer pass:pass colorTexture:texture sub:NULL];
}

/* where this encoder's work is recorded: the command buffer's, or a sub-encoder's own */
- (arcturus_engine_cb *)hakiosCb
{
	return _sub != NULL ? _sub : [_commandBuffer hakiosCommandBuffer];
}

- (instancetype)initWithHakiosCommandBuffer:(ArcturusCommandBuffer *)commandBuffer pass:(const struct arcturus_engine_render_pass *)pass
			       colorTexture:(ArcturusTexture *)texture sub:(arcturus_engine_cb *)sub
{
	self = [super initWithCommandBuffer:commandBuffer];   /* retains the buffer; -endEncoding gives it back */
	if (self == nil) {
		return nil;
	}
	_commandBuffer = commandBuffer;
	_sub = sub;
	_colorTexture = [texture retain];
	_pass = *pass;
	_pass.vertex.allow_signed_base = hm_signed_base;
	_patchScale = 1.0f;
	_frontFacingWinding = MTLWindingClockwise;   /* Metal's default */
	_vsTexDirty = YES;
	hm_mask_begin(&_pass, &_mask);
	return self;
}

- (void)hakiosTakeResolves:(MTLRenderPassDescriptor *)descriptor
{
	if (hm_needs_depth_resolve([descriptor depthAttachment])) {
		_depthResolve = [[descriptor depthAttachment] copy];
		if (!_depthResolve) arcturus_engine_cb_fail([self hakiosCb], "could not snapshot depth resolve");
	}
	for (NSUInteger i = 0; i < 8; i++) {
		MTLRenderPassColorAttachmentDescriptor *c = [[descriptor colorAttachments] objectAtIndexedSubscript:i];
		MTLStoreAction a = [c storeAction];

		if (c == nil || [c texture] == nil || [c resolveTexture] == nil) {
			continue;
		}
		_resolveFrom[i] = [(ArcturusTexture *)[c texture] retain];
		_resolveTo[i] = [(ArcturusTexture *)[c resolveTexture] retain];
		_resolveLevel[i] = (unsigned)[c resolveLevel];
		/* (the pass resolves into it itself when the descriptor said so: hm_store_of gave the core its RESOLVE) */
		_resolving[i] = _pass.resolve[i] == NULL &&
				(a == MTLStoreActionMultisampleResolve || a == MTLStoreActionStoreAndMultisampleResolve || a == MTLStoreActionUnknown);
	}
}

- (void)dealloc
{
	for (unsigned i = 0; i < 8; i++) {
		[_resolveFrom[i] release];
		[_resolveTo[i] release];
	}
	[_patchFactors release];
	[_depthResolve release];
	[_colorTexture release];
	[_pipeline release];
	for (unsigned i = 0; i < HM_MAX_BUFFERS; i++) {
		[_vsBuffers[i] release];
		[_fsBuffers[i] release];
	}
	for (unsigned i = 0; i < HM_MAX_TEXTURES; i++) {
		[_fsTextures[i] release];
		[_vsTextures[i] release];
	}
	for (unsigned i = 0; i < HM_MAX_SAMPLERS; i++) {
		hm_slot_reset(&_fsSamplers[i]);
		hm_slot_reset(&_vsSamplers[i]);
	}
	[_scratch release];
	[_visibilityCounted release];
	ca_paths_end(&_mask);
	[super dealloc];
}

- (id)device { return [_commandBuffer device]; }

/* --- the pipeline --- */

- (void)setRenderPipelineState:(id)state
{
	if (state != nil && ![state isKindOfClass:[ArcturusRenderPipelineState class]]) {
		static int told;
		char what[160];
		snprintf(what, sizeof(what), "refused: a render pipeline state %p of class %s is not this device's:", (void *)state,
			 class_getName(object_getClass(state)));
		if (told++ < 4) hm_print_callers(what);
		else hm_print("%s\n", what);
		snprintf(_refused, sizeof(_refused), "the render pipeline state is not this device's");
		return;
	}
	[state retain];
	[_pipeline release];
	_pipeline = state;
}

/* --- viewport and scissor: stored, handed to the draw; unset means the whole attachment (znear 0, zfar 1) --- */

- (void)setViewport:(MTLViewport)viewport
{
	_viewport.x = viewport.originX;
	_viewport.y = viewport.originY;
	_viewport.width = viewport.width;
	_viewport.height = viewport.height;
	_viewport.znear = viewport.znear;
	_viewport.zfar = viewport.zfar;
	_hasViewport = YES;
}

- (void)setViewports:(const MTLViewport *)viewports count:(NSUInteger)count
{
	if (count != 1 || viewports == NULL) {
		hm_print("refused: %lu viewports; one viewport is served (no viewport arrays, no layer/viewport index output); the next draw is failed\n",
			 (unsigned long)count);
		snprintf(_refused, sizeof(_refused), "%lu viewports were set; one is served", (unsigned long)count);
		return;
	}
	[self setViewport:viewports[0]];
}

- (void)setScissorRect:(MTLScissorRect)rect
{
	_scissor.x = (unsigned)rect.x;
	_scissor.y = (unsigned)rect.y;
	_scissor.width = (unsigned)rect.width;
	_scissor.height = (unsigned)rect.height;
	_hasScissor = YES;
}

- (void)setScissorRects:(const MTLScissorRect *)rects count:(NSUInteger)count
{
	if (count != 1 || rects == NULL) {
		hm_print("refused: %lu scissor rectangles; one is served; the next draw is failed\n", (unsigned long)count);
		snprintf(_refused, sizeof(_refused), "%lu scissor rectangles were set; one is served", (unsigned long)count);
		return;
	}
	[self setScissorRect:rects[0]];
}

/* --- the buffer tables, one per stage, stored by index as the compute encoder stores its own --- */

/* a buffer of this device at INDEX of TABLE, or the reason it cannot be; nil unbinds */
- (void)hakiosBind:(id)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index stage:(const char *)stage
	     table:(ArcturusBuffer **)table ptrs:(arcturus_engine_buffer **)ptrs offsets:(uint64_t *)offsets highest:(unsigned *)highest
{
	if (index >= HM_MAX_BUFFERS) {
		hm_print("refused: %s buffer index %lu is past ArcturusEngine's table of %d\n", stage, (unsigned long)index, HM_MAX_BUFFERS);
		snprintf(_refused, sizeof(_refused), "a %s buffer index past %d", stage, HM_MAX_BUFFERS);
		return;
	}
	if (buffer != nil && ![buffer isKindOfClass:[ArcturusBuffer class]]) {
		hm_print("refused: the %s buffer at index %lu is a %s, not a buffer of this device\n", stage, (unsigned long)index,
			 class_getName(object_getClass(buffer)));
		snprintf(_refused, sizeof(_refused), "the %s buffer at index %lu is not this device's", stage, (unsigned long)index);
		return;
	}
	if (table[index] != buffer) {
		[buffer retain];
		[table[index] release];
		table[index] = buffer;
		ptrs[index] = buffer != nil ? [(ArcturusBuffer *)buffer hakiosBuffer] : NULL;
	}
	offsets[index] = offset;
	if (buffer != nil && index + 1 > *highest) {
		*highest = (unsigned)index + 1;
	}
}

- (void)setVertexBuffer:(id)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index
{
	/* A new ordinary binding (including nil or bytes) cannot inherit an old dynamic stride.
	 * Moving the offset of the same binding leaves its stride in place. */
	if (index < HM_MAX_BUFFERS) {
		_pass.vertex.strides[index] = 0;
		_pass.vertex.vertexBytes[index] = 0;
	}
	[self hakiosBind:buffer offset:offset atIndex:index stage:"vertex" table:_vsBuffers ptrs:_vsBufPtr offsets:_vsOffsets highest:&_vsHighest];
}

- (void)setFragmentBuffer:(id)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index
{
	if (index == 1) _fsOneBytes = 0;
	[self hakiosBind:buffer offset:offset atIndex:index stage:"fragment" table:_fsBuffers ptrs:_fsBufPtr offsets:_fsOffsets highest:&_fsHighest];
}

/* Metal's rule: this moves a buffer already bound at the index, so with nothing bound there is nothing to move */
- (void)setVertexBufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index
{
	if (index < HM_MAX_BUFFERS && _vsBuffers[index] != nil) {
		_pass.vertex.vertexBytes[index] = 0;
		_vsOffsets[index] = offset;
	}
}

- (void)setFragmentBufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index
{
	if (index < HM_MAX_BUFFERS && _fsBuffers[index] != nil) {
		if (index == 1) _fsOneBytes = 0;
		_fsOffsets[index] = offset;
	}
}

- (void)setVertexBuffers:(const id *)buffers offsets:(const NSUInteger *)offsets withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) {
		[self setVertexBuffer:buffers[i] offset:offsets[i] atIndex:range.location + i];
	}
}

- (void)setFragmentBuffers:(const id *)buffers offsets:(const NSUInteger *)offsets withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) {
		[self setFragmentBuffer:buffers[i] offset:offsets[i] atIndex:range.location + i];
	}
}

/* Metal's shorthand for small constant data: a buffer here, because that is what a stage's binding is: a piece of the
 * command buffer's arena (hm_arena_*), or for more than an arena holds a buffer of its own, the encoder's until
 * -endEncoding; arcturus-engine keeps either alive past that until the GPU is done with it. */
- (ArcturusBuffer *)hakiosScratch:(const void *)bytes length:(NSUInteger)length stage:(const char *)stage index:(NSUInteger)index
			      offset:(NSUInteger *)offset
{
	ArcturusBuffer *arena = [_commandBuffer hakiosArenaBytes:bytes length:length offset:offset];

	if (arena != nil) {
		return arena;
	}
	*offset = 0;
	ArcturusBuffer *buffer = [[self device] newBufferWithBytes:bytes length:length options:0];

	if (buffer == nil) {
		snprintf(_refused, sizeof(_refused), "no scratch buffer for %lu %s bytes at index %lu", (unsigned long)length, stage, (unsigned long)index);
		return nil;
	}
	if (_scratch == nil) {
		_scratch = [[NSMutableArray alloc] init];
	}
	[_scratch addObject:buffer];
	[buffer release];
	return buffer;
}

- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index
{
	NSUInteger offset = 0;
	ArcturusBuffer *buffer = [self hakiosScratch:bytes length:length stage:"vertex" index:index offset:&offset];

	if (buffer != nil) {
		[self setVertexBuffer:buffer offset:offset atIndex:index];
		/* hakiosScratch copied exactly this range into command-private storage.
		 * Do not extend the proof into padding, another binding, or a path rewrite. */
		if (hm_cover && !_inPathDraw && index < HM_MAX_BUFFERS && bytes && length && length <= HM_ARENA_BYTES &&
		    _vsBuffers[index] == buffer && _vsOffsets[index] == offset && _vsBufPtr[index])
			_pass.vertex.vertexBytes[index] = (uint32_t)length;
	}
}

- (BOOL)hm_strideOK:(NSUInteger)stride index:(NSUInteger)index bound:(BOOL)bound
{
	if (!hm_dynamic_stride || index >= HM_MAX_BUFFERS || (bound && !hm_binding_stride(stride))) {
		snprintf(_refused, sizeof(_refused), "invalid attribute stride %lu at vertex buffer %lu", (unsigned long)stride, (unsigned long)index);
		return NO;
	}
	return YES;
}

- (void)hm_buffer:(id)buffer offset:(NSUInteger)offset attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index
{
	if (![self hm_strideOK:stride index:index bound:buffer != nil]) return;
	[self setVertexBuffer:buffer offset:offset atIndex:index];
	if (buffer) _pass.vertex.strides[index] = (uint16_t)stride;
}

- (void)hm_offset:(NSUInteger)offset attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index
{
	if (![self hm_strideOK:stride index:index bound:YES] || !_vsBuffers[index]) return;
	[self setVertexBufferOffset:offset atIndex:index];
	_pass.vertex.strides[index] = (uint16_t)stride;
}

- (void)hm_buffers:(const id *)buffers offsets:(const NSUInteger *)offsets attributeStrides:(const NSUInteger *)strides withRange:(NSRange)range
{
	if (!hm_binding_range(range.location, range.length, HM_MAX_BUFFERS) ||
	    (range.length && (!buffers || !offsets || !strides))) {
		snprintf(_refused, sizeof(_refused), "invalid vertex binding range or missing offset/stride array");
		return;
	}
	for (NSUInteger i = 0; i < range.length; i++) {
		if (![self hm_strideOK:strides[i] index:range.location + i bound:buffers[i] != nil]) return;
	}
	for (NSUInteger i = 0; i < range.length; i++)
		[self hm_buffer:buffers[i] offset:offsets[i] attributeStride:strides[i] atIndex:range.location + i];
}

- (void)hm_bytes:(const void *)bytes length:(NSUInteger)length attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index
{
	if (![self hm_strideOK:stride index:index bound:YES]) return;
	if (!bytes || !length) {
		snprintf(_refused, sizeof(_refused), "missing vertex bytes for a dynamic stride");
		return;
	}
	[self setVertexBytes:bytes length:length atIndex:index];
	_pass.vertex.strides[index] = (uint16_t)stride;
}

- (void)setFragmentBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index
{
	NSUInteger offset = 0;
	ArcturusBuffer *buffer = [self hakiosScratch:bytes length:length stage:"fragment" index:index offset:&offset];

	if (buffer != nil) {
		[self setFragmentBuffer:buffer offset:offset atIndex:index];
		if (index == 1) _fsOneBytes = length;
	}
}

/* --- textures and samplers in a render stage: the fragment stage's go to the draw calls (SB6_FS_TEX, the prefetch), the
 * vertex stage's to arcturus_engine_cb_set_vertex_textures before each draw (SB6_VS_TEX); one path for both --- */
- (void)hakiosSetTexture:(id)texture atIndex:(NSUInteger)index vertex:(BOOL)vertex
{
	const char *stage = vertex ? "vertex" : "fragment";
	if (index >= HM_MAX_TEXTURES) {
		hm_print("refused: %s texture index %lu is past ArcturusEngine's table of %d\n", stage, (unsigned long)index, HM_MAX_TEXTURES);
		snprintf(_refused, sizeof(_refused), "a %s texture index past %d", stage, HM_MAX_TEXTURES);
		return;
	}
	if (texture != nil && ![texture isKindOfClass:[ArcturusTexture class]]) {
		hm_print("refused: the %s texture at index %lu is a %s, not a texture of this device\n", stage, (unsigned long)index,
			 class_getName(object_getClass(texture)));
		snprintf(_refused, sizeof(_refused), "the %s texture at index %lu is not this device's", stage, (unsigned long)index);
		return;
	}
	ArcturusTexture **table = vertex ? _vsTextures : _fsTextures;
	arcturus_engine_texture **ptrs = vertex ? _vsTexPtr : _fsTexPtr;
	unsigned *highest = vertex ? &_vsHighestTexture : &_fsHighestTexture;
	if (table[index] != texture) {
		[texture retain];
		[table[index] release];
		table[index] = texture;
		ptrs[index] = texture != nil ? [(ArcturusTexture *)texture hakiosTexture] : NULL;
	}
	if (vertex) {
		_vsTexDirty = YES;
	}
	if (hm_trace_row) hm_trace_surface_use(texture, stage);
	[(ArcturusTexture *)texture hakiosRefreshShadow];
	if (texture != nil && index + 1 > *highest) {
		*highest = (unsigned)index + 1;
	}
}
- (void)hakiosSetSampler:(id)sampler atIndex:(NSUInteger)index vertex:(BOOL)vertex lod:(const float *)lod
{
	const char *stage = vertex ? "vertex" : "fragment";
	if (index >= HM_MAX_SAMPLERS) {
		hm_print("refused: %s sampler index %lu is past ArcturusEngine's table of %d\n", stage, (unsigned long)index, HM_MAX_SAMPLERS);
		snprintf(_refused, sizeof(_refused), "a %s sampler index past %d", stage, HM_MAX_SAMPLERS);
		return;
	}
	if (sampler != nil && ![sampler isKindOfClass:[ArcturusSamplerState class]]) {
		hm_print("refused: the %s sampler at index %lu is a %s, not a sampler state of this device\n", stage, (unsigned long)index,
			 class_getName(object_getClass(sampler)));
		snprintf(_refused, sizeof(_refused), "the %s sampler at index %lu is not this device's", stage, (unsigned long)index);
		return;
	}
	struct hm_sampler_slot *table = vertex ? _vsSamplers : _fsSamplers;
	arcturus_engine_sampler **ptrs = vertex ? _vsSampPtr : _fsSampPtr;
	unsigned *highest = vertex ? &_vsHighestSampler : &_fsHighestSampler;
	if (!hm_slot_bind(&table[index], sampler, lod)) {
		snprintf(_refused, sizeof(_refused), "%s sampler %lu: %s", stage, (unsigned long)index, arcturus_engine_error());
		return;
	}
	ptrs[index] = hm_slot_sampler(&table[index]);
	if (sampler != nil && index + 1 > *highest) {
		*highest = (unsigned)index + 1;
	}
	if (vertex) {
		_vsTexDirty = YES;
	}
}
- (void)setVertexTexture:(id)texture atIndex:(NSUInteger)index           { [self hakiosSetTexture:texture atIndex:index vertex:YES]; }
- (void)setFragmentTexture:(id)texture atIndex:(NSUInteger)index         { [self hakiosSetTexture:texture atIndex:index vertex:NO]; }
- (void)setVertexSamplerState:(id)sampler atIndex:(NSUInteger)index      { [self hakiosSetSampler:sampler atIndex:index vertex:YES lod:NULL]; }
- (void)setFragmentSamplerState:(id)sampler atIndex:(NSUInteger)index    { [self hakiosSetSampler:sampler atIndex:index vertex:NO lod:NULL]; }

- (void)setVertexSamplerState:(id)sampler lodMinClamp:(float)lodMinClamp lodMaxClamp:(float)lodMaxClamp atIndex:(NSUInteger)index
{
	const float lod[] = {lodMinClamp, lodMaxClamp};
	[self hakiosSetSampler:sampler atIndex:index vertex:YES lod:lod];
}

- (void)setFragmentSamplerState:(id)sampler lodMinClamp:(float)lodMinClamp lodMaxClamp:(float)lodMaxClamp atIndex:(NSUInteger)index
{
	const float lod[] = {lodMinClamp, lodMaxClamp};
	[self hakiosSetSampler:sampler atIndex:index vertex:NO lod:lod];
}

- (void)setVertexTextures:(const id *)textures withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) {
		[self setVertexTexture:textures[i] atIndex:range.location + i];
	}
}

- (void)setFragmentTextures:(const id *)textures withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) {
		[self setFragmentTexture:textures[i] atIndex:range.location + i];
	}
}

- (void)setVertexSamplerStates:(const id *)samplers withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) {
		[self setVertexSamplerState:samplers[i] atIndex:range.location + i];
	}
}

- (void)setFragmentSamplerStates:(const id *)samplers withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) {
		[self setFragmentSamplerState:samplers[i] atIndex:range.location + i];
	}
}

- (void)setVertexSamplerStates:(const id *)samplers lodMinClamps:(const float *)lodMinClamps lodMaxClamps:(const float *)lodMaxClamps withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) {
		[self setVertexSamplerState:samplers[i] lodMinClamp:lodMinClamps[i] lodMaxClamp:lodMaxClamps[i] atIndex:range.location + i];
	}
}

- (void)setFragmentSamplerStates:(const id *)samplers lodMinClamps:(const float *)lodMinClamps lodMaxClamps:(const float *)lodMaxClamps withRange:(NSRange)range
{
	for (NSUInteger i = 0; i < range.length; i++) {
		[self setFragmentSamplerState:samplers[i] lodMinClamp:lodMinClamps[i] lodMaxClamp:lodMaxClamps[i] atIndex:range.location + i];
	}
}

/* The SPI that binds a texture and its sampler in one message (QuartzCore's image passes send it): the two public
 * setters, each with its own index, as the selector's words say */
- (void)setFragmentTexture:(id)texture atTextureIndex:(NSUInteger)textureIndex samplerState:(id)sampler atSamplerIndex:(NSUInteger)samplerIndex
{
	[self setFragmentTexture:texture atIndex:textureIndex];
	[self setFragmentSamplerState:sampler atIndex:samplerIndex];
}

- (void)setVertexTexture:(id)texture atTextureIndex:(NSUInteger)textureIndex samplerState:(id)sampler atSamplerIndex:(NSUInteger)samplerIndex
{
	[self setVertexTexture:texture atIndex:textureIndex];
	[self setVertexSamplerState:sampler atIndex:samplerIndex];
}

/* --- rasterizer state: what step one fixes, said once when asked to change --- */

/* Culling and the front face: the pass struct's CULL_MODE and WINDING, which every draw after reads (arcturus-engine's
 * GRAS_SU_CNTL; which winding FRONT_CW is was measured on the phone, probe 9cu) */
- (void)setCullMode:(MTLCullMode)cullMode
{
	_pass.cull_mode = (unsigned)cullMode;
}

- (void)setFrontFacingWinding:(MTLWinding)winding
{
	_frontFacingWinding = winding;
	_pass.winding = (unsigned)winding;
}

- (void)setTriangleFillMode:(MTLTriangleFillMode)fillMode
{
	if (fillMode != MTLTriangleFillModeFill) {
		hm_print("refused: triangle fill mode %lu (1 lines); VPC/PC_POLYGON_MODE are fixed at triangles in step one; the next draw is failed\n",
			 (unsigned long)fillMode);
		snprintf(_refused, sizeof(_refused), "triangle fill mode %lu is not served", (unsigned long)fillMode);
	}
}

- (void)setDepthClipMode:(MTLDepthClipMode)mode
{
	if (mode != MTLDepthClipModeClip && mode != MTLDepthClipModeClamp) {
		snprintf(_refused, sizeof(_refused), "invalid depth clip mode %lu", (unsigned long)mode);
		return;
	}
	_pass.depth_clip_mode = (unsigned)mode;
}

/* The depth test each later draw runs (nil: Metal's default, no test). A foreign object fails the next draw by name;
 * a test with no depth attachment is arcturus-engine's refusal at the draw. */
- (void)setDepthStencilState:(id)state
{
	if (state == nil) {
		_pass.depth_state_set = 0;
		_pass.stencil_state_set = 0;
		return;
	}
	if (![state isKindOfClass:[ArcturusDepthStencilState class]]) {
		hm_print("refused: a depth/stencil state that is a %s, not one of this device's; the next draw is failed\n", class_getName(object_getClass(state)));
		snprintf(_refused, sizeof(_refused), "a depth/stencil state that is not this device's was bound");
		return;
	}
	_pass.depth_state_set = 1;
	_pass.depth_compare = [(ArcturusDepthStencilState *)state hakiosDepthCompare];
	_pass.depth_write = [(ArcturusDepthStencilState *)state hakiosDepthWrite] ? 1 : 0;
	/* Metal ignores the stencil half on a pass with no stencil attachment; so does this, rather than fail the draw */
	_pass.stencil_state_set = [(ArcturusDepthStencilState *)state hakiosStencil] && _pass.stencil != NULL;
	_pass.stencil_front = *[(ArcturusDepthStencilState *)state hakiosStencilFront];
	_pass.stencil_back = *[(ArcturusDepthStencilState *)state hakiosStencilBack];
}

/* the blend colour is the encoder's state each later draw reads (the BlendColor / BlendAlpha factors) */
- (void)setBlendColorRed:(float)red green:(float)green blue:(float)blue alpha:(float)alpha
{
	_pass.blend_color[0] = red;
	_pass.blend_color[1] = green;
	_pass.blend_color[2] = blue;
	_pass.blend_color[3] = alpha;
}

/* inert given the fixed state, each said once: there is no depth and no stencil, so a depth bias or a stencil reference
 * changes nothing a draw here could show */

- (void)setDepthBias:(float)depthBias slopeScale:(float)slopeScale clamp:(float)clamp
{
	if (depthBias != 0.0f || slopeScale != 0.0f || clamp != 0.0f) {
		HM_ONCE("a depth bias (%g, slope %g, clamp %g) was set; there is no depth attachment, so it is not applied\n",
			(double)depthBias, (double)slopeScale, (double)clamp);
	}
}

/* Preserve both full references. The render backend saturates to 255 when it emits RB_STENCILREF. */
- (void)setStencilReferenceValue:(uint32_t)value
{
	_pass.stencil_front_reference = value;
	_pass.stencil_back_reference = value;
}

- (void)setStencilFrontReferenceValue:(uint32_t)front backReferenceValue:(uint32_t)back
{
	_pass.stencil_front_reference = front;
	_pass.stencil_back_reference = back;
}

/* the draws after this count into the pass's visibility result buffer at OFFSET (arcturus-engine checks the mode, the
 * buffer and the offset at each draw, and refuses by name) */
- (void)setVisibilityResultMode:(MTLVisibilityResultMode)mode offset:(NSUInteger)offset
{
	_pass.visibility_mode = (unsigned)mode;
	_pass.visibility_offset = offset;
}

- (void)setVertexAmplificationCount:(NSUInteger)count viewMappings:(const MTLVertexAmplificationViewMapping *)mappings
{
	(void)mappings;
	if (count > 1) {
		hm_print("refused: vertex amplification count %lu; profile 0 amplifies nothing; the next draw is failed\n", (unsigned long)count);
		snprintf(_refused, sizeof(_refused), "vertex amplification count %lu is not served", (unsigned long)count);
	}
}

/* --- store actions set during the pass (Metal allows them when the descriptor said Unknown) --- */

- (void)setColorStoreAction:(MTLStoreAction)action atIndex:(NSUInteger)index
{
	if (hm_fps_on()) {
		static unsigned told;
		if (told++ < 6) hm_print("fps: ... -setColorStoreAction:%lu atIndex:%lu\n", (unsigned long)action, (unsigned long)index);
	}
	BOOL resolves = action == MTLStoreActionMultisampleResolve || action == MTLStoreActionStoreAndMultisampleResolve;
	unsigned store;

	if (index >= 8 || (index == 0 ? _pass.color0 == NULL : _pass.more[index - 1].texture == NULL)) {
		hm_print("refused: a store action for colour attachment %lu, which this pass does not have; the next draw is failed\n", (unsigned long)index);
		snprintf(_refused, sizeof(_refused), "a store action for colour attachment %lu, which the pass does not have", (unsigned long)index);
		return;
	}
	if ((action != MTLStoreActionStore && action != MTLStoreActionDontCare && action != MTLStoreActionUnknown && !resolves) ||
	    (resolves && _resolveTo[index] == nil)) {
		hm_print("refused: colour store action %lu at %lu%s; Store, DontCare and a resolve into the pass's resolveTexture are served; the next "
			 "draw is failed\n", (unsigned long)action, (unsigned long)index, resolves ? " with no resolveTexture" : "");
		snprintf(_refused, sizeof(_refused), "colour store action %lu at %lu is not served", (unsigned long)action, (unsigned long)index);
		return;
	}
	if (_pass.resolve[index] != NULL) {
		/* the core resolves this one (the descriptor's resolve: hm_store_of): a resolve keeps it so, the samples kept or
		 * not by the action; a plain Store or DontCare takes the resolve away */
		store = action == MTLStoreActionMultisampleResolve ? (unsigned)MTLStoreActionDontCare
		      : action == MTLStoreActionStoreAndMultisampleResolve || action == MTLStoreActionUnknown ? (unsigned)MTLStoreActionStore : (unsigned)action;
		if (!resolves && action != MTLStoreActionUnknown) _pass.resolve[index] = NULL;
	} else {
		_resolving[index] = resolves;
		/* (the samples a resolve reads are stored: hm_store_of) */
		store = resolves || action == MTLStoreActionUnknown ? (unsigned)MTLStoreActionStore : (unsigned)action;
	}
	if (index == 0) {
		_pass.store_action = store;
	} else {
		_pass.more[index - 1].store_action = store;
	}
}

- (void)setDepthStoreAction:(MTLStoreAction)action
{
	if (hm_fps_on()) {
		static unsigned told;
		if (told++ < 3) hm_print("fps: ... -setDepthStoreAction:%lu\n", (unsigned long)action);
	}
	if (hm_set_depth_resolve([self hakiosCb], _depthResolve, action)) return;
	if (_pass.depth == NULL) {
		HM_ONCE("a depth store action (%lu) was set on a pass with no depth attachment; nothing to store\n", (unsigned long)action);
		return;
	}
	_pass.depth_store_action = action == MTLStoreActionUnknown ? (unsigned)MTLStoreActionStore : (unsigned)action;
}

- (void)setStencilStoreAction:(MTLStoreAction)action
{
	if (hm_fps_on()) {
		static unsigned told;
		if (told++ < 3) hm_print("fps: ... -setStencilStoreAction:%lu\n", (unsigned long)action);
	}
	if (_pass.stencil == NULL) {
		HM_ONCE("a stencil store action (%lu) was set on a pass with no stencil attachment; nothing to store\n", (unsigned long)action);
		return;
	}
	_pass.stencil_store_action = action == MTLStoreActionUnknown ? (unsigned)MTLStoreActionStore : (unsigned)action;
}

- (void)setColorStoreActionOptions:(MTLStoreActionOptions)options atIndex:(NSUInteger)index
{
	HM_ONCE("colour store action options %#lx at index %lu; one sample here, no custom sample positions to keep\n", (unsigned long)options, (unsigned long)index);
}

- (void)setDepthStoreActionOptions:(MTLStoreActionOptions)options
{
	if (_depthResolve) {
		if (options) arcturus_engine_cb_fail([self hakiosCb], "unsupported depth resolve options");
		return;
	}
	HM_ONCE("depth store action options %#lx on a pass with no depth attachment\n", (unsigned long)options);
}

- (void)setStencilStoreActionOptions:(MTLStoreActionOptions)options
{
	HM_ONCE("stencil store action options %#lx on a pass with no stencil attachment\n", (unsigned long)options);
}

/* --- the draws --- */

/*
 * One whole pass of arcturus-engine's per call (begin, the state, the draw, the flushes that put the colour in memory): the
 * C interface's shape, chosen over a pass object because the private tree measured 41 us of fixed cost per draw and
 * nothing here yet draws more than once per pass. In sysmem mode Load and DontCare are the same thing (the RB writes the
 * memory as it draws, there is no tile to load into). A Clear belongs to the pass, not to each draw: the first draw
 * carries it (arcturus-engine fills the attachment with the 2D engine before that draw), and once it is recorded the
 * stored action becomes Load, so a second draw does not wipe the first; an encoder that ends with the Clear unspent
 * records it alone at -endEncoding. arcturus-engine judges the rest -- the program against the attachment's format, the primitive,
 * a zero vertex count, an instance count other than 1, a viewport or scissor outside the target, the buffer tables (step
 * one: empty) -- and refuses by name; the command buffer then ends in error with that sentence, printed here as well.
 */
- (void)hakiosDraw:(MTLPrimitiveType)primitive vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count instanceCount:(NSUInteger)instances
{
	[self hakiosDraw:primitive vertexStart:start vertexCount:count instanceCount:instances indexBuffer:nil indexType:MTLIndexTypeUInt16
	     indexOffset:0 baseVertex:0 baseInstance:0];
}

/* the fragment constants each program was linked with, for the trace's lines (metal_trace, metal_skip) */
static NSMutableDictionary *hm_program_constants;

static void
hm_note_constants(const void *program, NSString *constants)
{
	@synchronized ([NSMutableDictionary class]) {
		if (hm_program_constants == nil) hm_program_constants = [[NSMutableDictionary alloc] init];
		[hm_program_constants setObject:constants forKey:[NSValue valueWithPointer:program]];
	}
}

static NSString *
hm_constants_of(const void *program)
{
	@synchronized ([NSMutableDictionary class]) {
		NSString *c = [hm_program_constants objectForKey:[NSValue valueWithPointer:program]];
		return c != nil ? c : @"";
	}
}

/* boot-arg metal_trace=1: each kind of draw said once -- its program, its target and the textures it samples -- so that
 * a wrong picture can be traced to the pass that made it. Off by default: a boot draws thousands. */
static BOOL
hm_tracing(void)
{
	static int on = -1;

	if (on < 0) {
		char args[1024] = "";
		size_t size = sizeof(args) - 1;

		on = sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 && strstr(args, "metal_trace=1") != NULL;
	}
	return on == 1;
}

/* boot-arg metal_skip=WORD (a diagnostic, beside metal_trace): a draw whose trace line holds WORD, its spaces written
 * as '_', is not drawn -- to find which kind of draw makes a part of the picture by taking it away */
static const char *
hm_skip_word(void)
{
	static char word[128];
	static int read;

	if (!read) {
		char args[1024] = "";
		size_t size = sizeof(args) - 1;
		const char *at;

		read = 1;
		if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 && (at = strstr(args, "metal_skip=")) != NULL) {
			at += strlen("metal_skip=");
			for (size_t i = 0; i + 1 < sizeof(word) && at[i] != '\0' && at[i] != ' '; i++) {
				word[i] = at[i] == '_' ? ' ' : at[i];
			}
		}
	}
	return word[0] != '\0' ? word : NULL;
}

/* boot-arg metal_dump=cfg:NAME (a diagnostic): for draws whose program's name holds NAME, the first 128 bytes of each
 * fragment buffer, each content once (40 at most). An uber shader's loops run as many times as its configuration's bytes
 * say, so what one of its draws costs is in this buffer, not in its code */
static void
hm_dump_config(const char *program, arcturus_engine_buffer *const *buffers, const uint64_t *offsets, unsigned count)
{
	static char name[64];
	static int state = -1;
	static NSMutableSet *seen;

	if (state < 0) {
		char args[1024] = {0};
		size_t size = sizeof(args) - 1;
		const char *at;

		state = 0;
		if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 && (at = strstr(args, "metal_dump=cfg:")) != NULL) {
			at += strlen("metal_dump=cfg:");
			for (size_t i = 0; i + 1 < sizeof(name) && at[i] != '\0' && at[i] != ' '; i++) name[i] = at[i];
			state = name[0] != '\0';
			seen = [[NSMutableSet alloc] init];
		}
	}
	if (state != 1 || program == NULL || strstr(program, name) == NULL || [seen count] >= 40) return;
	for (unsigned i = 0; i < count; i++) {
		if (buffers[i] == NULL) continue;
		const uint8_t *bytes = (const uint8_t *)arcturus_engine_buffer_contents(buffers[i]);
		const uint64_t length = arcturus_engine_buffer_length(buffers[i]);
		if (bytes == NULL || offsets[i] >= length) continue;
		const uint64_t n = length - offsets[i] < 128 ? length - offsets[i] : 128;
		char hex[2 * 128 + 1];
		for (uint64_t k = 0; k < n; k++) snprintf(hex + 2 * k, 3, "%02x", bytes[offsets[i] + k]);
		NSString *key = [NSString stringWithFormat:@"%u:%s", i, hex];
		if ([seen containsObject:key]) continue;
		[seen addObject:key];
		hm_print("cfg: %s fragment buffer %u (%llu bytes from %llu): %s\n", program, i, (unsigned long long)(length - offsets[i]),
			 (unsigned long long)offsets[i], hex);
	}
}

/*
 * The original metal_luma_boost=1 draws every matching program. The
 * backboardd trial only submits the observed SDR path with its own
 * resources. The probe makes the same checks and leaves the draw out.
 * Neither reads the LUT, constants or target pixels back to the CPU.
 */
static BOOL
hm_luma_boost_left_out(const char *name, arcturus_engine_program *program,
    const struct arcturus_engine_render_pass *pass, arcturus_engine_texture *lut,
    arcturus_engine_buffer *coeff, uint64_t offset)
{
	if (hm_luma == HM_LUMA_OFF || hm_luma == HM_LUMA_ALL) {
		HM_ONCE("luma_boost: %s (metal_luma_boost=1 draws it)\n",
		    hm_luma == HM_LUMA_ALL ? "drawn" : "left out, the picture as it is");
		return hm_luma == HM_LUMA_OFF;
	}
	struct hm_luma_bindings b = {0};
	arcturus_engine_texture *out = pass->color0;
	if (out && program) {
		b.format = arcturus_engine_texture_format(out);
		b.samples = arcturus_engine_texture_samples(out);
		b.reads = arcturus_engine_program_color_reads(program);
		b.writes = arcturus_engine_program_color_writes(program);
		b.single_target = !pass->color0_level && !pass->color0_slice && !pass->resolve[0];
		for (unsigned i = 0; i < 7; i++)
			if (pass->more[i].texture || pass->resolve[i + 1]) b.single_target = false;
	}
	if (lut && out) {
		b.lut_type = arcturus_engine_texture_type(lut);
		b.lut_samples = arcturus_engine_texture_samples(lut);
		const unsigned sid = arcturus_engine_texture_iosurface(out);
		b.separate = lut != out && (!sid || sid != arcturus_engine_texture_iosurface(lut)) &&
		    arcturus_engine_texture_gpu_address(lut) != arcturus_engine_texture_gpu_address(out);
	}
	b.coeff_size = coeff ? arcturus_engine_buffer_length(coeff) : 0;
	b.coeff_offset = offset;
	const enum hm_luma_check check = hm_luma_check_draw(name, &b);
	const bool draw = hm_luma_draw(hm_luma, check);
	static unsigned counts[HM_LUMA_BUFFER + 1];
	const unsigned n = __atomic_add_fetch(&counts[check], 1u, __ATOMIC_RELAXED);
	if (n <= 3 || n == 60 || n == 600 || n == 6000) {
		static const char *const reason[] = { "ok", "program", "target", "lut", "buffer" };
		hm_print("metal-luma: action=%s check=%s n=%u out=%ux%u fmt=%u samples=%u rw=%x/%x t3=%ux%u t3_fmt=%u b1_ok=%u\n",
		    draw ? "encode" : "skip", reason[check], n, out ? arcturus_engine_texture_width(out) : 0,
		    out ? arcturus_engine_texture_height(out) : 0, b.format, b.samples, b.reads, b.writes,
		    lut ? arcturus_engine_texture_width(lut) : 0, lut ? arcturus_engine_texture_height(lut) : 0,
		    lut ? arcturus_engine_texture_format(lut) : 0, (unsigned)(offset <= b.coeff_size && b.coeff_size - offset >= 6));
	}
	return !draw;
}

/* boot-arg metal_geom=SECONDS (a diagnostic): from SECONDS after the first draw on, 400 draws said with their vertices and
 * instances, and for CoreAnimation's path renderer the pixels each draw covers, read from its vertex buffers: path_blit's
 * rectangles (AxisAlignedRect at buffer 1) and path_rect's (PathRect at buffer 1, its clip-space padding in buffer 5) through the
 * matrix at buffer 2 -- what a draw of the pass costs is mostly how many pixels it covers, which its scissor does not say */
static void
hm_geom(const char *program, arcturus_engine_buffer *const *vs, const uint64_t *offsets, unsigned count, unsigned vertices, unsigned instances,
	unsigned baseInstance, const struct arcturus_engine_render_pass *pass)
{
	static int from = -2;
	static double start;
	static unsigned said;

	if (from == -2) {
		char args[1024] = "";
		size_t size = sizeof(args) - 1;
		const char *at;

		from = -1;
		if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0 && (at = strstr(args, "metal_geom=")) != NULL) {
			from = atoi(at + strlen("metal_geom="));
			start = hm_now();
		}
	}
	if (from < 0 || said >= 400 || hm_now() - start < from || program == NULL) return;
	said++;
	const double W = pass->color0 != NULL ? arcturus_engine_texture_width(pass->color0) : 0;
	const double H = pass->color0 != NULL ? arcturus_engine_texture_height(pass->color0) : 0;
	const float *m = NULL;
	if (count > 2 && vs[2] != NULL && arcturus_engine_buffer_length(vs[2]) >= offsets[2] + 64) {
		m = (const float *)((const uint8_t *)arcturus_engine_buffer_contents(vs[2]) + offsets[2]);
	}
	double pixels = 0;
	BOOL known = NO;
	const BOOL blitRects = strstr(program, "path_blit_vert") != NULL, pathRects = strstr(program, "path_rect_vert") != NULL;
	if (m != NULL && count > 1 && vs[1] != NULL && W > 0 && (blitRects || pathRects)) {
		const unsigned stride = blitRects ? 24 : 20;
		const uint8_t *at = (const uint8_t *)arcturus_engine_buffer_contents(vs[1]) + offsets[1];
		const uint64_t room = arcturus_engine_buffer_length(vs[1]) - offsets[1];
		float pad = 0;
		if (pathRects && count > 5 && vs[5] != NULL && arcturus_engine_buffer_length(vs[5]) >= offsets[5] + 16) {
			pad = ((const float *)((const uint8_t *)arcturus_engine_buffer_contents(vs[5]) + offsets[5]))[3];
		}
		known = YES;
		for (unsigned i = baseInstance; i < baseInstance + instances && (uint64_t)(i + 1) * stride <= room; i++) {
			const float *r = (const float *)(at + (size_t)i * stride);
			/* (path_rect's corners go through the matrix's diagonal alone; path_blit's through its first two columns) */
			const double x0 = r[0] * m[0] + r[1] * (blitRects ? m[4] : 0) + m[12], x1 = r[2] * m[0] + r[3] * (blitRects ? m[4] : 0) + m[12];
			const double y0 = r[0] * (blitRects ? m[1] : 0) + r[1] * m[5] + m[13], y1 = r[2] * (blitRects ? m[1] : 0) + r[3] * m[5] + m[13];
			double w = fabs(x1 - x0) * W / 2, h = (fabs(y1 - y0) + 2 * pad) * H / 2;   /* (the padding in clip space) */
			pixels += w * h;
		}
	}
	/* path_cubic: of its pieces, how many have a quad of any height on the target, and how many cubics have one */
	const unsigned shift = strstr(program, "path_cubic_vert_1") != NULL ? 3 : strstr(program, "path_cubic_vert_0") != NULL ? 1 : 0;
	if (shift != 0 && m != NULL && count > 1 && vs[1] != NULL && W > 0) {
		const uint64_t room = arcturus_engine_buffer_length(vs[1]) - offsets[1];
		const float *c0 = (const float *)((const uint8_t *)arcturus_engine_buffer_contents(vs[1]) + offsets[1]);
		unsigned live = 0, liveCubics = 0, lastCubic = ~0u;
		for (unsigned i = baseInstance; i < baseInstance + instances && (uint64_t)((i >> shift) + 1) * 40 <= room; i++) {
			const float *c = c0 + (size_t)(i >> shift) * 10;
			double ey[2];
			for (int k = 0; k < 2; k++) {
				const double t = (double)((i & ((1u << shift) - 1)) + k) / (1u << shift);
				const double x = ((c[2] * t + c[4]) * t + c[6]) * t + c[8], y = ((c[3] * t + c[5]) * t + c[7]) * t + c[9];
				ey[k] = (1 - (x * m[1] + y * m[5] + m[13])) * 0.5 * H;
			}
			const BOOL some = fabs(ey[1] - ey[0]) > 1e-3 && MAX(ey[0], ey[1]) > 0 && MIN(ey[0], ey[1]) < H;
			live += some;
			if (some && (i >> shift) != lastCubic) liveCubics++, lastCubic = i >> shift;
		}
		hm_print("geom: %s %u vertices x %u instances: %u pieces with height on the target, of %u cubics\n", program, vertices, instances, live, liveCubics);
		return;
	}
	if (known) {
		hm_print("geom: %s %u vertices x %u instances: %.0f pixels (%.2f screens)\n", program, vertices, instances, pixels, pixels / (W * H));
	} else {
		hm_print("geom: %s %u vertices x %u instances\n", program, vertices, instances);
	}
}

/* YES when the draw is to be left out (metal_skip); prints the kind once when tracing */
static BOOL
hm_trace_draw(const void *which, const char *program, const struct arcturus_engine_render_pass *pass, arcturus_engine_texture *const *textures, unsigned count,
	      unsigned primitive, unsigned blend)
{
	static NSMutableSet *seen;
	static unsigned printed;
	NSMutableString *line;
	const char *skip = hm_skip_word();
	BOOL skipped;

	if (!hm_tracing() && skip == NULL) {
		return NO;
	}
	line = [NSMutableString stringWithFormat:@"%s (%p fc%@) prim %u into %ux%u fmt %u load %u%s%s", program, which, hm_constants_of(which), primitive,
		pass->color0 != NULL ? arcturus_engine_texture_width(pass->color0) : 0, pass->color0 != NULL ? arcturus_engine_texture_height(pass->color0) : 0,
		pass->color0 != NULL ? arcturus_engine_texture_format(pass->color0) : 0, pass->load_action,
		pass->color0 != NULL && arcturus_engine_texture_iosurface(pass->color0) != 0 ? " (surface)" : "", blend ? " blend" : ""];
	for (unsigned i = 0; i < count; i++) {
		if (textures[i] == NULL) continue;
		[line appendFormat:@" t%u=%ux%u fmt %u%s", i, arcturus_engine_texture_width(textures[i]), arcturus_engine_texture_height(textures[i]),
			arcturus_engine_texture_format(textures[i]), arcturus_engine_texture_iosurface(textures[i]) != 0 ? " (surface)" : ""];
	}
	skipped = skip != NULL && strstr([line UTF8String], skip) != NULL;
	if (!hm_tracing() || printed >= 3000) {
		return skipped;
	}
	@synchronized ([NSMutableSet class]) {
		if (seen == nil) seen = [[NSMutableSet alloc] init];
		if ([seen containsObject:line]) return skipped;
		[seen addObject:line];
		printed++;
	}
	hm_print("trace: %s%s\n", [line UTF8String], skipped ? " (skipped)" : "");
	return skipped;
}

/* the draws in one: INDEX_BUFFER non-nil is an indexed draw (COUNT its indices, START unread); timed for metal_fps */
- (void)hakiosDraw:(MTLPrimitiveType)primitive vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count instanceCount:(NSUInteger)instances
       indexBuffer:(id)indexBuffer indexType:(MTLIndexType)indexType indexOffset:(NSUInteger)indexOffset baseVertex:(NSInteger)baseVertex
      baseInstance:(NSUInteger)baseInstance
{
	const double began = hm_fps_on() ? hm_now() : 0;
	uint64_t tpidr = 0;

	if (began != 0) __asm__ volatile("mrs %0, TPIDR_EL0" : "=r"(tpidr));   /* (the processor number: set_thread_registers, cswitch.s) */
	if (began != 0 && hm_sampling()) {
		static dispatch_once_t once;
		dispatch_once(&once, ^{
			pthread_t th;
			pthread_create(&th, NULL, hm_sampler, NULL);
		});
		hm_sample_thread = mach_thread_self();
	}
	/* (and the process's page faults across the call: a draw call's words written into memory malloc gave back to the
	 * system fault the pages in again -- time the sampler counts at the writing instruction) */
	task_events_info_data_t ev0 = {0}, ev1 = {0};
	mach_msg_type_number_t evn = TASK_EVENTS_INFO_COUNT;
	if (began != 0 && hm_sampling()) task_info(mach_task_self(), TASK_EVENTS_INFO, (task_info_t)&ev0, &evn);
	[self hakiosDrawOnce:primitive vertexStart:start vertexCount:count instanceCount:instances indexBuffer:indexBuffer indexType:indexType
		 indexOffset:indexOffset baseVertex:baseVertex baseInstance:baseInstance patch:NULL];
	if (began != 0 && hm_sampling()) {
		evn = TASK_EVENTS_INFO_COUNT;
		if (task_info(mach_task_self(), TASK_EVENTS_INFO, (task_info_t)&ev1, &evn) == KERN_SUCCESS) {
			__atomic_add_fetch(&hm_draw_faults, (uint64_t)(ev1.faults - ev0.faults), __ATOMIC_RELAXED);
			__atomic_add_fetch(&hm_draw_faulted_calls, 1, __ATOMIC_RELAXED);
		}
		const mach_port_t me = hm_sample_thread;
		hm_sample_thread = 0;
		mach_port_deallocate(mach_task_self(), me);
	}
	if (began != 0) hm_fps_drew(hm_now() - began, (unsigned)(tpidr & 0xfff));
	if (began != 0) hm_fps.lastTpidr = tpidr;
}

/* A draw of CoreAnimation's path renderer, or one that writes its mask, against the map (ca_paths.h): YES when it has
 * been drawn here (path_blit and path_clear, cut to the map, or not at all), NO when it is to be drawn as it is (the map
 * brought up to date with it first) */
- (BOOL)hakiosPathDraw:(MTLPrimitiveType)primitive vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count
	 instanceCount:(NSUInteger)instances baseInstance:(NSUInteger)baseInstance
{
	const unsigned role = [_pipeline hakiosPathRole];
	const struct ca_paths_viewport vp = _hasViewport ? (struct ca_paths_viewport){_viewport.x, _viewport.y, _viewport.width, _viewport.height}
						      : (struct ca_paths_viewport){0, 0, _mask.width, _mask.height};
	arcturus_engine_buffer *vs[HM_MAX_BUFFERS];

	for (unsigned i = 0; i < _vsHighest; i++) {
		vs[i] = _vsBuffers[i] != nil ? [_vsBuffers[i] hakiosBuffer] : NULL;
	}
	if (role == CA_PATH_NONE) {
		if ([_pipeline hakiosColorWrites] >> CA_PATHS_MASK & 1) {
			ca_paths_fill(&_mask);
			hm_paths_stat.fills++;
			strlcpy(hm_paths_stat.fillBy, arcturus_engine_program_name([_pipeline hakiosProgram]), sizeof(hm_paths_stat.fillBy));
		}
		return NO;
	}
	/* (metal_gmem_off's 2048, a measurement: the path renderer's draws left out, to time the pass without them) */
	if ((hm_gmem_off() & 2048) != 0) {
		return YES;
	}
	const float *m = hm_vs_bytes(vs, _vsOffsets, _vsHighest, 2, 64);
	if (role == CA_PATH_RECT || role == CA_PATH_CUBIC) {
		const uint8_t *edges = hm_vs_bytes(vs, _vsOffsets, _vsHighest, 1, 1);
		const uint64_t room = edges != NULL ? arcturus_engine_buffer_length(vs[1]) - _vsOffsets[1] : 0;

		if (!ca_paths_cover(&_mask, (enum ca_path_role)role, [_pipeline hakiosPathShift], &vp, m, hm_vs_bytes(vs, _vsOffsets, _vsHighest, 5, 16),
				    edges, room, (unsigned)instances, (unsigned)baseInstance)) {
			ca_paths_fill(&_mask);
			hm_paths_stat.fills++;
			strlcpy(hm_paths_stat.fillBy, "(edges it could not read)", sizeof(hm_paths_stat.fillBy));
		}
		return NO;
	}
	/* path_blit, path_clear: four vertices a rectangle (buffer 1), through the matrix at buffer 2 */
	const uint8_t *rects = hm_vs_bytes(vs, _vsOffsets, _vsHighest, 1, (uint64_t)(baseInstance + instances) * 24);
	if (m == NULL || rects == NULL || count != 4 || primitive != MTLPrimitiveTypeTriangleStrip || start != 0) {
		return NO;
	}
	rects += (size_t)baseInstance * 24;
	uint8_t cut[HM_MASK_CUT_MAX * 24];
	const int n = [_pipeline hakiosPathKeepsOnZero] ? ca_paths_cut(&_mask, &vp, m, rects, (unsigned)instances, cut, HM_MASK_CUT_MAX) : -1;
	_inPathDraw = YES;
	hm_paths_stat.cut += n > 0, hm_paths_stat.rects += n > 0 ? (unsigned)n : 0, hm_paths_stat.left += n == 0, hm_paths_stat.asIs += n < 0;
	if (n > 0) {
		ArcturusBuffer *old = [_vsBuffers[1] retain];
		const uint64_t oldOffset = _vsOffsets[1];

		[self setVertexBytes:cut length:(NSUInteger)n * 24 atIndex:1];
		[self hakiosDrawOnce:primitive vertexStart:start vertexCount:count instanceCount:(NSUInteger)n indexBuffer:nil indexType:MTLIndexTypeUInt16
			 indexOffset:0 baseVertex:0 baseInstance:0 patch:NULL];
		[self setVertexBuffer:old offset:oldOffset atIndex:1];
		[old release];
	} else if (n < 0) {
		[self hakiosDrawOnce:primitive vertexStart:start vertexCount:count instanceCount:instances indexBuffer:nil indexType:MTLIndexTypeUInt16
			 indexOffset:0 baseVertex:0 baseInstance:baseInstance patch:NULL];
	}
	/* (n 0: the mask is 0 under every rectangle, so the draw would change nothing) */
	_inPathDraw = NO;
	if ([_pipeline hakiosPathZeroes]) {
		const unsigned scissor[4] = {_scissor.x, _scissor.y, _scissor.width, _scissor.height};
		static unsigned told;
		unsigned before = 0, after = 0;
		if (told < 2) {
			for (unsigned b = 0; b < _mask.bands; b++) before += _mask.hi[b] > _mask.lo[b];
		}
		ca_paths_zeroed(&_mask, &vp, m, rects, (unsigned)instances, _hasScissor ? scissor : NULL);
		/* (once or twice: a draw that wrote 0 and emptied no band of the map -- its rectangles, as the map read them) */
		if (told < 2) {
			for (unsigned b = 0; b < _mask.bands; b++) after += _mask.hi[b] > _mask.lo[b];
		}
		if (before != 0 && after == before && told < 2) {
			told++;
			NSMutableString *line = [NSMutableString string];
			for (unsigned i = 0; i < instances && i < 16; i++) {
				const float *r = (const float *)(rects + (size_t)i * 24);
				[line appendFormat:@" (%.4f,%.4f)-(%.4f,%.4f)", vp.x + (r[0] * m[0] + m[12] + 1) * 0.5 * vp.w, vp.y + (1 - (r[1] * m[5] + m[13])) * 0.5 * vp.h,
					vp.x + (r[2] * m[0] + m[12] + 1) * 0.5 * vp.w, vp.y + (1 - (r[3] * m[5] + m[13])) * 0.5 * vp.h];
			}
			hm_print("paths: %s wrote 0 and emptied none of %u bands; viewport %g,%g %gx%g, scissor %s %u,%u %ux%u; its %lu rectangles:%s\n",
				 role == CA_PATH_BLIT ? "path_blit" : "path_clear", before, vp.x, vp.y, vp.w, vp.h, _hasScissor ? "set" : "none", _scissor.x,
				 _scissor.y, _scissor.width, _scissor.height, (unsigned long)instances, [line UTF8String]);
		}
	}
	return YES;
}

- (void)hakiosDrawOnce:(MTLPrimitiveType)primitive vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count instanceCount:(NSUInteger)instances
	   indexBuffer:(id)indexBuffer indexType:(MTLIndexType)indexType indexOffset:(NSUInteger)indexOffset baseVertex:(NSInteger)baseVertex
	  baseInstance:(NSUInteger)baseInstance patch:(const struct arcturus_engine_patch_draw *)patch
{
	if (!patch && hm_apple3_enabled() && [_pipeline hakiosPatch]) {
		_indirectArgs = nil;
		arcturus_engine_cb_fail([self hakiosCb], "a post-tessellation vertex function requires a patch draw");
		return;
	}
	if (!patch && _mask.bands != 0 && !_inPathDraw && _pipeline != nil && indexBuffer == nil && _indirectArgs == nil && _refused[0] == '\0' &&
	    [self hakiosPathDraw:primitive vertexStart:start vertexCount:count instanceCount:instances baseInstance:baseInstance]) {
		return;
	}
	arcturus_engine_cb *cb = [self hakiosCb];
	int drawn;
	/* an indirect draw's buffer, taken here so that no return below leaves it for the next draw */
	id indirectArgs = _indirectArgs;
	NSUInteger indirectOffset = _indirectOffset;
	_indirectArgs = nil;

	if (_pipeline == nil) {
		hm_print("refused: a draw with no render pipeline state; the command buffer is failed\n");
		arcturus_engine_cb_refuse(cb, "a draw with no render pipeline state");
		return;
	}
	if (_refused[0] != '\0') {
		hm_print("refused: this draw, because %s; the command buffer is failed\n", _refused);
		arcturus_engine_cb_refuse(cb, _refused);
		return;
	}
	if (hm_canary_on()) {
		for (unsigned i = 0; i < _vsHighest; i++) {
			if (_vsBuffers[i] != nil) [_commandBuffer hakiosCanaryNote:_vsBuffers[i] offset:_vsOffsets[i] stage:0 index:i];
		}
		for (unsigned i = 0; i < _fsHighest; i++) {
			if (_fsBuffers[i] != nil) [_commandBuffer hakiosCanaryNote:_fsBuffers[i] offset:_fsOffsets[i] stage:1 index:i];
		}
	}
	if (hm_timeline_on()) {
		for (unsigned i = 0; i < _fsHighestTexture; i++) {
			if (_fsTextures[i] != nil) {
				unsigned kind = [_fsTextures[i] hakiosStorageKind];
				const unsigned origin = arcturus_engine_texture_origin(_fsTexPtr[i]);
				if (origin == 2) kind = 2;   /* (over a buffer's rows: counted where managed was, which iOS has not) */
				if (origin == 3) kind = 5;   /* (compressed) */
				const double bytes = 4.0 * [_fsTextures[i] width] * [_fsTextures[i] height];
				if (kind < 6 && bytes >= 65536) {
					pthread_mutex_lock(&hm_fps.lock);
					hm_fps.sampledBytes[kind] += bytes;
					/* ...and by size and origin, the 16 first kinds seen */
					const unsigned w = (unsigned)[_fsTextures[i] width], h = (unsigned)[_fsTextures[i] height];
					unsigned k = 0;
					while (k < 16 && hm_fps.bySize[k].bytes != 0 && !(hm_fps.bySize[k].w == w && hm_fps.bySize[k].h == h && hm_fps.bySize[k].origin == origin)) k++;
					if (k < 16) {
						hm_fps.bySize[k].w = w, hm_fps.bySize[k].h = h, hm_fps.bySize[k].origin = origin;
						hm_fps.bySize[k].bytes += bytes;
					}
					pthread_mutex_unlock(&hm_fps.lock);
				}
			}
		}
	}
	if (_vsTexDirty || _vsHighestTexture != 0 || _vsHighestSampler != 0) {
		arcturus_engine_cb_set_vertex_textures(cb, _vsTexPtr, _vsHighestTexture, _vsSampPtr, _vsHighestSampler);
		_vsTexDirty = NO;
	}
	struct hm_spec_note note = {0};
	/* Start assigning ordinals before the capture window so a warm hit
	 * can be matched to its earlier compile. No extra GPU work or waits. */
	const BOOL trace = hm_passlog.spec && __atomic_load_n(&hm_passlog_written, __ATOMIC_RELAXED) < hm_passlog.limit;
	arcturus_engine_program *program = patch ? [_pipeline hakiosProgram]
	    : [_pipeline hakiosProgramFor:_fsBufPtr copied:_fsOneBytes offsets:_fsOffsets count:_fsHighest trace:trace ? &note : NULL];

	if (hm_compat_stats && strstr(arcturus_engine_program_name(program), "fa16dhipa4")) {
		static dispatch_once_t first;
		dispatch_once(&first, ^{
			char info[192];
			arcturus_engine_program_fragment_info(program, info, sizeof(info));
			hm_print("metal-compat: fs=fa16dhipa4 %s\n", info);
		});
	}
	if (hm_flow_on) hm_color_trace(&_flowEncoder, arcturus_engine_program_name(program), program, &_pass, NULL, _fsTexPtr, _fsHighestTexture);
	if (hm_color_on) {
		hm_color_trace(NULL, arcturus_engine_program_name(program), program, &_pass, NULL, _fsTexPtr, _fsHighestTexture);
	}
	hm_dump_config(arcturus_engine_program_name(program), _fsBufPtr, _fsOffsets, _fsHighest);
	hm_geom(arcturus_engine_program_name(program), _vsBufPtr, _vsOffsets, _vsHighest, (unsigned)count, (unsigned)instances, (unsigned)baseInstance, &_pass);
	if (hm_trace_draw([_pipeline hakiosProgram], arcturus_engine_program_name([_pipeline hakiosProgram]), &_pass, _fsTexPtr, _fsHighestTexture, (unsigned)primitive, 0)) {
		return;
	}
	const char *lumaName = arcturus_engine_program_name([_pipeline hakiosProgram]);
	if (lumaName && strstr(lumaName, "+luma_boost_l") &&
	    hm_luma_boost_left_out(lumaName, program, &_pass, _fsHighestTexture > 3 ? _fsTexPtr[3] : NULL,
	        _fsHighest > 1 ? _fsBufPtr[1] : NULL, _fsHighest > 1 ? _fsOffsets[1] : 0)) {
		return;
	}
	if (indexBuffer != nil && ![indexBuffer isKindOfClass:[ArcturusBuffer class]]) {
		hm_print("refused: an indexed draw from a %s, not a buffer of this device; the command buffer is failed\n", class_getName(object_getClass(indexBuffer)));
		arcturus_engine_cb_refuse(cb, "an indexed draw from a buffer that is not this device's");
		return;
	}
	/* Validate before a deferred recorder can consume the load action. A rejected first draw still
	 * owes the clear at -endEncoding, and a later valid draw can spend it as usual. */
	if (arcturus_engine_program_check_offsets(program, 0, _vsBufPtr, _vsOffsets, _vsHighest) != 0 ||
	    arcturus_engine_program_check_offsets(program, 1, _fsBufPtr, _fsOffsets, _fsHighest) != 0) {
		hm_print("refused: a draw of %s: %s\n", arcturus_engine_program_name(program), arcturus_engine_error());
		arcturus_engine_cb_refuse(cb, arcturus_engine_error());
		return;
	}
	/* a word this encoder has not counted into yet starts from zero: Metal's result is the pass's count */
	if (_pass.visibility_mode != 0) {
		if (_visibilityCounted == nil) _visibilityCounted = [[NSMutableIndexSet alloc] init];
		_pass.visibility_reset = ![_visibilityCounted containsIndex:(NSUInteger)(_pass.visibility_offset / 8)];
	}
	if (indirectArgs != nil) {
		if (![indirectArgs isKindOfClass:[ArcturusBuffer class]]) {
			hm_print("refused: an indirect draw whose arguments are in a %s, not a buffer of this device; the command buffer is failed\n",
				 class_getName(object_getClass(indirectArgs)));
			arcturus_engine_cb_refuse(cb, "an indirect draw's arguments in a buffer that is not this device's");
			return;
		}
		arcturus_engine_cb_set_indirect(cb, [(ArcturusBuffer *)indirectArgs hakiosBuffer], (uint64_t)indirectOffset);
	}
	if (note.decision && hm_passlog_active()) arcturus_engine_cb_note_selection(cb, note.pipeline, note.variant, note.decision);
	struct hm_shot *shot = hm_shots == 2 && [_commandBuffer hakiosShotDraws] ? [_commandBuffer hakiosShot:&_shotEncoder] : NULL;
	if (shot != NULL) {
		hm_shot_say(shot, "draw %s primitive=%u start=%u count=%u instances=%u base_instance=%u base_vertex=%d index=%d index_offset=%llu "
			    "cull=%u winding=%u viewport=%s%g,%g,%g,%g scissor=%s%u,%u,%u,%u\n", arcturus_engine_program_name(program), (unsigned)primitive,
			    (unsigned)start, (unsigned)count, (unsigned)instances, (unsigned)baseInstance, (int)baseVertex,
			    indexBuffer != nil ? (int)indexType : -1, (unsigned long long)indexOffset, _pass.cull_mode, _pass.winding,
			    _hasViewport ? "" : "none:", (double)_viewport.x, (double)_viewport.y, (double)_viewport.width, (double)_viewport.height,
			    _hasScissor ? "" : "none:", _scissor.x, _scissor.y, _scissor.width, _scissor.height);
		if (indexBuffer != nil) hm_shot_bytes(shot, (id<MTLBuffer>)indexBuffer, indexOffset, "index", 0);
		for (unsigned i = 0; i < _vsHighest; i++) hm_shot_bytes(shot, (id<MTLBuffer>)_vsBuffers[i], _vsOffsets[i], "vs", i);
		for (unsigned i = 0; i < _fsHighest; i++) hm_shot_bytes(shot, (id<MTLBuffer>)_fsBuffers[i], _fsOffsets[i], "fs", i);
		for (unsigned i = 0; i < _fsHighestTexture; i++) {
			char info[160];

			if (_fsTexPtr[i] == NULL) continue;
			arcturus_engine_texture_color_info(_fsTexPtr[i], info, sizeof(info));
			hm_shot_say(shot, "view in%u %s\n", i, info);
			hm_shot_image(shot, [(ArcturusDevice *)[self device] hakiosDevice], cb, _fsTexPtr[i], 0, 0, "in", i);
		}
		for (unsigned i = 0; i < _fsHighestSampler; i++) {
			const uint32_t *w = _fsSampPtr[i] != NULL ? arcturus_engine_sampler_words(_fsSampPtr[i]) : NULL;

			if (w != NULL) hm_shot_say(shot, "sampler %u %08x %08x %08x %08x\n", i, w[0], w[1], w[2], w[3]);
		}
		for (unsigned i = 0; i < 8; i++) {
			const unsigned load = i ? _pass.more[i - 1].load_action : _pass.load_action, store = i ? _pass.more[i - 1].store_action : _pass.store_action;
			const double *clear = i ? _pass.more[i - 1].clear_color : _pass.clear_color;
			char info[160];

			if ((i ? _pass.more[i - 1].texture : _pass.color0) == NULL) continue;
			arcturus_engine_program_color_info(program, i, info, sizeof(info));
			hm_shot_say(shot, "target %u load=%u store=%u clear=%g,%g,%g,%g %s\n", i, load, store, clear[0], clear[1], clear[2], clear[3], info);
		}
	}
	const double coreBegan = hm_fps_on() ? hm_now() : 0;
	if (patch) {
		drawn = arcturus_engine_cb_draw_patches(cb, program, &_pass, _hasViewport ? &_viewport : NULL, _hasScissor ? &_scissor : NULL,
		    patch, _vsBufPtr, _vsOffsets, _vsHighest, _fsBufPtr, _fsOffsets, _fsHighest, _fsTexPtr, _fsHighestTexture,
		    _fsSampPtr, _fsHighestSampler);
	} else if (indexBuffer != nil) {
		drawn = arcturus_engine_cb_draw_indexed(cb, program, &_pass, _hasViewport ? &_viewport : NULL, _hasScissor ? &_scissor : NULL,
						     (unsigned)primitive, (unsigned)count, (unsigned)indexType, [(ArcturusBuffer *)indexBuffer hakiosBuffer],
						     (uint64_t)indexOffset, (unsigned)instances, (int)baseVertex, (unsigned)baseInstance, _vsBufPtr, _vsOffsets, _vsHighest, _fsBufPtr,
						     _fsOffsets, _fsHighest, _fsTexPtr, _fsHighestTexture, _fsSampPtr, _fsHighestSampler);
	} else {
		drawn = arcturus_engine_cb_draw3(cb, program, &_pass, _hasViewport ? &_viewport : NULL, _hasScissor ? &_scissor : NULL,
					      (unsigned)primitive, (unsigned)start, (unsigned)count, (unsigned)instances, (unsigned)baseInstance,
					      _vsBufPtr, _vsOffsets, _vsHighest, _fsBufPtr, _fsOffsets, _fsHighest, _fsTexPtr, _fsHighestTexture, _fsSampPtr, _fsHighestSampler);
	}
	if (coreBegan != 0) hm_fps_core(hm_now() - coreBegan);
	if (drawn == 0 && _pass.visibility_mode != 0) {
		[_visibilityCounted addIndex:(NSUInteger)(_pass.visibility_offset / 8)];
	}
	if (drawn != 0) {
		if (patch) {
			hm_print("refused: a patch draw of %s: %s\n", arcturus_engine_program_name(program), arcturus_engine_error());
			arcturus_engine_cb_fail(cb, arcturus_engine_error());
			return;
		}
		hm_print("refused: a draw of %s, primitive %lu, %lu vertices from %lu, %lu instance(s), load %u store %u, %u vertex and %u fragment "
			 "buffer slots: %s\n", arcturus_engine_program_name([_pipeline hakiosProgram]), (unsigned long)primitive, (unsigned long)count,
			 (unsigned long)start, (unsigned long)instances, _pass.load_action, _pass.store_action, _vsHighest, _fsHighest, arcturus_engine_error());
		arcturus_engine_cb_refuse(cb, arcturus_engine_error());
		return;
	}
	if (hm_sg) [_commandBuffer hakiosTraceTarget:_pass.color0];
	if (hm_poster) hm_poster_draw(_pass.color0, _fsTexPtr, _fsHighestTexture);
	hm_spend_clears(&_pass);   /* the fills are recorded: the pass's later draws load what they left */
	_shotDrawn++;
	if (shot != NULL) [self hakiosShotTargets:shot count:8];
}

/* (metal_shots) the first COUNT colour attachments as they are now */
- (void)hakiosShotTargets:(struct hm_shot *)shot count:(unsigned)count
{
	arcturus_engine_device *device = [(ArcturusDevice *)[self device] hakiosDevice];
	arcturus_engine_cb *cb = [self hakiosCb];

	hm_shot_image(shot, device, cb, _pass.color0, _pass.color0_level, _pass.color0_slice, "out", 0);
	for (unsigned i = 1; i < count; i++) {
		hm_shot_image(shot, device, cb, _pass.more[i - 1].texture, _pass.more[i - 1].level, _pass.more[i - 1].slice, "out", i);
	}
}

- (void)drawPrimitives:(MTLPrimitiveType)primitive vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count
{
	[self hakiosDraw:primitive vertexStart:start vertexCount:count instanceCount:1];
}

- (void)drawPrimitives:(MTLPrimitiveType)primitive vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count instanceCount:(NSUInteger)instances
{
	[self hakiosDraw:primitive vertexStart:start vertexCount:count instanceCount:instances];
}

- (void)drawPrimitives:(MTLPrimitiveType)primitive vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count instanceCount:(NSUInteger)instances
	  baseInstance:(NSUInteger)baseInstance
{
	[self hakiosDraw:primitive vertexStart:start vertexCount:count instanceCount:instances indexBuffer:nil indexType:MTLIndexTypeUInt16
	     indexOffset:0 baseVertex:0 baseInstance:baseInstance];
}

/* The draws still outside the selected profile are refused by name. */
- (void)hakiosRefuseDraw:(SEL)sel what:(const char *)what
{
	hm_refusal(self, sel, what);
	arcturus_engine_cb_refuse([self hakiosCb], "a draw of a kind that is not served (indexed, indirect, patches or mesh)");
}

/* Indexed draws: arcturus-engine's 7-word CP_DRAW_INDX_OFFSET with Metal's primitive restart; it refuses by name what it
 * does not serve (a negative base vertex, an offset that is not a multiple of the index size) */
- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitive indexCount:(NSUInteger)indexCount indexType:(MTLIndexType)indexType
		  indexBuffer:(id)indexBuffer indexBufferOffset:(NSUInteger)indexBufferOffset
{
	if (indexBuffer == nil) {
		hm_print("refused: an indexed draw with no index buffer; the command buffer is failed\n");
		arcturus_engine_cb_refuse([self hakiosCb], "an indexed draw with no index buffer");
		return;
	}
	[self hakiosDraw:primitive vertexStart:0 vertexCount:indexCount instanceCount:1 indexBuffer:indexBuffer indexType:indexType
	     indexOffset:indexBufferOffset baseVertex:0 baseInstance:0];
}

- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitive indexCount:(NSUInteger)indexCount indexType:(MTLIndexType)indexType
		  indexBuffer:(id)indexBuffer indexBufferOffset:(NSUInteger)indexBufferOffset instanceCount:(NSUInteger)instances
{
	if (indexBuffer == nil) {
		hm_print("refused: an indexed draw with no index buffer; the command buffer is failed\n");
		arcturus_engine_cb_refuse([self hakiosCb], "an indexed draw with no index buffer");
		return;
	}
	[self hakiosDraw:primitive vertexStart:0 vertexCount:indexCount instanceCount:instances indexBuffer:indexBuffer indexType:indexType
	     indexOffset:indexBufferOffset baseVertex:0 baseInstance:0];
}

- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitive indexCount:(NSUInteger)indexCount indexType:(MTLIndexType)indexType
		  indexBuffer:(id)indexBuffer indexBufferOffset:(NSUInteger)indexBufferOffset instanceCount:(NSUInteger)instances
		   baseVertex:(NSInteger)baseVertex baseInstance:(NSUInteger)baseInstance
{
	if (!hm_base_fits(baseVertex)) {
		arcturus_engine_cb_refuse([self hakiosCb], "indexed base vertex does not fit in 32 signed bits");
		return;
	}
	if (indexBuffer == nil) {
		hm_print("refused: an indexed draw with no index buffer; the command buffer is failed\n");
		arcturus_engine_cb_refuse([self hakiosCb], "an indexed draw with no index buffer");
		return;
	}
	[self hakiosDraw:primitive vertexStart:0 vertexCount:indexCount instanceCount:instances indexBuffer:indexBuffer indexType:indexType
	     indexOffset:indexBufferOffset baseVertex:baseVertex baseInstance:baseInstance];
}

/* Indirect draws: the counts, starts and bases are read by the GPU as it runs the draw (CP_DRAW_INDIRECT_MULTI), so
 * the counts handed on here are placeholders the core does not read */
- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitive indexType:(MTLIndexType)indexType indexBuffer:(id)indexBuffer
	    indexBufferOffset:(NSUInteger)indexBufferOffset indirectBuffer:(id)indirectBuffer indirectBufferOffset:(NSUInteger)indirectBufferOffset
{
	if (indexBuffer == nil || indirectBuffer == nil) {
		hm_print("refused: an indirect indexed draw with no %s; the command buffer is failed\n", indexBuffer == nil ? "index buffer" : "argument buffer");
		arcturus_engine_cb_refuse([self hakiosCb], "an indirect indexed draw with a buffer missing");
		return;
	}
	_indirectArgs = indirectBuffer;
	_indirectOffset = indirectBufferOffset;
	[self hakiosDraw:primitive vertexStart:0 vertexCount:1 instanceCount:1 indexBuffer:indexBuffer indexType:indexType
	     indexOffset:indexBufferOffset baseVertex:0 baseInstance:0];
}

- (void)drawPrimitives:(MTLPrimitiveType)primitive indirectBuffer:(id)indirectBuffer indirectBufferOffset:(NSUInteger)indirectBufferOffset
{
	if (indirectBuffer == nil) {
		hm_print("refused: an indirect draw with no argument buffer; the command buffer is failed\n");
		arcturus_engine_cb_refuse([self hakiosCb], "an indirect draw with no argument buffer");
		return;
	}
	_indirectArgs = indirectBuffer;
	_indirectOffset = indirectBufferOffset;
	[self hakiosDraw:primitive vertexStart:0 vertexCount:1 instanceCount:1 indexBuffer:nil indexType:MTLIndexTypeUInt16
	     indexOffset:0 baseVertex:0 baseInstance:0];
}

/* Installed for metal_apple3 only. A binding is owned by its encoder until
 * replaced. The C draw takes its own references before returning, as for
 * ordinary indexed draws. No factor or index bytes are read by the CPU. */
- (void)hm_factors:(id)buffer offset:(NSUInteger)offset instanceStride:(NSUInteger)stride
{
	if (buffer && (![buffer isKindOfClass:[ArcturusBuffer class]] || [buffer device] != [self device])) {
		arcturus_engine_cb_fail([self hakiosCb], "the tessellation factors must be a buffer of this device");
		buffer = nil;
	}
	[buffer retain];
	[_patchFactors release];
	_patchFactors = buffer;
	_patchOffset = offset;
	_patchStride = stride;
}

- (void)hm_factorScale:(float)scale
{
	_patchScale = scale;
}

- (void)hakiosPatches:(NSUInteger)points start:(NSUInteger)first count:(NSUInteger)count indices:(id)indices offset:(NSUInteger)offset
		indexed:(BOOL)indexed control:(id)control controlOffset:(NSUInteger)controlOffset
	      instances:(NSUInteger)instances base:(NSUInteger)base
{
	if (!count || !instances) return;
	arcturus_engine_cb *cb = [self hakiosCb];
	const struct arcturus_engine_patch_pipeline *p = [_pipeline hakiosPatch];
	if (!p || [(id<MTLRenderPipelineState>)_pipeline device] != [self device] || points != p->points) {
		arcturus_engine_cb_fail(cb, "patch draw needs a tessellation pipeline of this device with the same control point count");
		return;
	}
	if (_refused[0]) {
		arcturus_engine_cb_fail(cb, _refused);
		return;
	}
	if (!_patchFactors || (indexed != (p->index_bytes != 0)) || (indexed && !control) ||
	    (control && (![control isKindOfClass:[ArcturusBuffer class]] || [control device] != [self device])) ||
	    (indices && (![indices isKindOfClass:[ArcturusBuffer class]] || [indices device] != [self device])) || (!indices && offset)) {
		arcturus_engine_cb_fail(cb, "missing tessellation factors, foreign indices or mismatched control point indexing");
		return;
	}
	for (unsigned i = 0; i < p->attributes; ++i) {
		const unsigned slot = p->inputs[i].buffer;
		if (slot >= _vsHighest || !_vsBufPtr[slot] || [(id<MTLBuffer>)_vsBuffers[slot] device] != [self device] ||
		    _pass.vertex.strides[slot]) {
			arcturus_engine_cb_fail(cb, "patch input needs bound control point buffers of this device and fixed strides");
			return;
		}
	}
	struct arcturus_engine_patch_draw patch = {
		.factors = [_patchFactors hakiosBuffer], .factor_offset = _patchOffset, .instance_stride = _patchStride,
		.patch_indices = [(ArcturusBuffer *)indices hakiosBuffer], .patch_offset = offset,
		.control_indices = [(ArcturusBuffer *)control hakiosBuffer], .control_offset = controlOffset,
		.first = first, .count = count, .instances = instances, .base_instance = base, .points = (unsigned)points, .scale = _patchScale
	};
	/* Carry the complete render state through the same recording path, including
	 * a parallel encoder's own command buffer, visibility and outstanding Clears.
	 * Only the diagnostic counters use the primitive and vertex counts below. */
	[self hakiosDrawOnce:MTLPrimitiveTypeTriangle vertexStart:first vertexCount:count instanceCount:instances
	    indexBuffer:nil indexType:MTLIndexTypeUInt16 indexOffset:0 baseVertex:0 baseInstance:base patch:&patch];
}

- (void)drawPatches:(NSUInteger)patches patchStart:(NSUInteger)patchStart patchCount:(NSUInteger)patchCount patchIndexBuffer:(id)patchIndexBuffer
     patchIndexBufferOffset:(NSUInteger)patchIndexBufferOffset instanceCount:(NSUInteger)instances baseInstance:(NSUInteger)baseInstance
{
	if (!hm_apple3_enabled()) {
		[self hakiosRefuseDraw:_cmd what:"has no tessellation stages (HS and DS are off); the command buffer is failed"];
		return;
	}
	[self hakiosPatches:patches start:patchStart count:patchCount indices:patchIndexBuffer offset:patchIndexBufferOffset
	    indexed:NO control:nil controlOffset:0 instances:instances base:baseInstance];
}

- (void)drawPatches:(NSUInteger)patches patchIndexBuffer:(id)patchIndexBuffer patchIndexBufferOffset:(NSUInteger)patchIndexBufferOffset
     indirectBuffer:(id)indirectBuffer indirectBufferOffset:(NSUInteger)indirectBufferOffset
{
	(void)patches; (void)patchIndexBuffer; (void)patchIndexBufferOffset; (void)indirectBuffer; (void)indirectBufferOffset;
	if (hm_apple3_enabled()) arcturus_engine_cb_fail([self hakiosCb], "indirect patch draws are not served");
	else [self hakiosRefuseDraw:_cmd what:"has no tessellation stages (HS and DS are off); the command buffer is failed"];
}

- (void)drawIndexedPatches:(NSUInteger)patches patchStart:(NSUInteger)patchStart patchCount:(NSUInteger)patchCount patchIndexBuffer:(id)patchIndexBuffer
    patchIndexBufferOffset:(NSUInteger)patchIndexBufferOffset controlPointIndexBuffer:(id)controlPointIndexBuffer
 controlPointIndexBufferOffset:(NSUInteger)controlPointIndexBufferOffset instanceCount:(NSUInteger)instances baseInstance:(NSUInteger)baseInstance
{
	if (!hm_apple3_enabled()) {
		[self hakiosRefuseDraw:_cmd what:"has no tessellation stages (HS and DS are off); the command buffer is failed"];
		return;
	}
	[self hakiosPatches:patches start:patchStart count:patchCount indices:patchIndexBuffer offset:patchIndexBufferOffset
	    indexed:YES control:controlPointIndexBuffer controlOffset:controlPointIndexBufferOffset instances:instances base:baseInstance];
}

- (void)drawIndexedPatches:(NSUInteger)patches patchIndexBuffer:(id)patchIndexBuffer patchIndexBufferOffset:(NSUInteger)patchIndexBufferOffset
   controlPointIndexBuffer:(id)controlPointIndexBuffer controlPointIndexBufferOffset:(NSUInteger)controlPointIndexBufferOffset
	    indirectBuffer:(id)indirectBuffer indirectBufferOffset:(NSUInteger)indirectBufferOffset
{
	(void)patches; (void)patchIndexBuffer; (void)patchIndexBufferOffset; (void)controlPointIndexBuffer; (void)controlPointIndexBufferOffset;
	(void)indirectBuffer; (void)indirectBufferOffset;
	if (hm_apple3_enabled()) arcturus_engine_cb_fail([self hakiosCb], "indirect patch draws are not served");
	else [self hakiosRefuseDraw:_cmd what:"has no tessellation stages (HS and DS are off); the command buffer is failed"];
}

/* the mesh draws are REAL in _MTLCommandEncoder (they re-send themselves), so they are overridden rather than left to
 * reach code written for Apple's mesh encoder */
- (void)drawMeshThreadgroups:(MTLSize)groups threadsPerObjectThreadgroup:(MTLSize)objectThreads threadsPerMeshThreadgroup:(MTLSize)meshThreads
{
	(void)groups; (void)objectThreads; (void)meshThreads;
	[self hakiosRefuseDraw:_cmd what:"has no mesh or object stages; the command buffer is failed"];
}

- (void)drawMeshThreads:(MTLSize)threads threadsPerObjectThreadgroup:(MTLSize)objectThreads threadsPerMeshThreadgroup:(MTLSize)meshThreads
{
	(void)threads; (void)objectThreads; (void)meshThreads;
	[self hakiosRefuseDraw:_cmd what:"has no mesh or object stages; the command buffer is failed"];
}

- (void)drawMeshThreadgroupsWithIndirectBuffer:(id)indirectBuffer indirectBufferOffset:(NSUInteger)indirectBufferOffset
		   threadsPerObjectThreadgroup:(MTLSize)objectThreads threadsPerMeshThreadgroup:(MTLSize)meshThreads
{
	(void)indirectBuffer; (void)indirectBufferOffset; (void)objectThreads; (void)meshThreads;
	[self hakiosRefuseDraw:_cmd what:"has no mesh or object stages; the command buffer is failed"];
}

- (void)hm_executeICB:(id)buffer range:(NSRange)range gpuRange:(id)gpuRange at:(NSUInteger)at
{
	if (!hm_icb_render) {
		[self hakiosRefuseDraw:_cmd what:"has no indirect command buffers (the GPU reads no draw arguments here); the command buffer is failed"];
		return;
	}
	arcturus_engine_cb *cb = [self hakiosCb];
	uint16_t *slots = NULL;
	if (gpuRange) {
		if (!hm_icb_gpu || ![buffer isKindOfClass:[ArcturusIndirectBuffer class]] ||
		    !hm_icb_buffer(gpuRange, [self device]) || !hm_icb_range_buffer([(id<MTLBuffer>)gpuRange length],at)) {
			arcturus_engine_cb_fail(cb,"GPU-selected ICB range disabled or invalid");
			return;
		}
		range = NSMakeRange(0,[(ArcturusIndirectBuffer *)buffer size]);
		slots = __builtin_alloca(sizeof(*slots)*HM_ICB_SLOTS);
	}
	if (gpuRange && _shotDrawn) {
		BOOL complex = !_pass.color0 || _pass.depth || _pass.stencil || _pass.visibility ||
		    _pass.resolve[0] || _resolving[0];
		for (unsigned i = 0; i < 7; ++i) complex |= _pass.more[i].texture != NULL;
		id<MTLTexture> color = (id)_colorTexture;
		if (!hm_icb_can_split(_sub != NULL,complex,(unsigned)color.sampleCount,
		    color.storageMode == MTLStorageModeMemoryless,_pass.load_action,_pass.store_action)) {
			arcturus_engine_cb_fail(cb,"GPU selection after a draw needs one reloadable stored colour");
			return;
		}
		HM_ONCE("metal-icb-gpu: resume stored colour after range filter\n");
	}
	struct hm_icb_rebind rebound = {0};
	if (hm_icb_replay_encoded(buffer, (id)_commandBuffer, self, _pipeline, NO, range,
	                          gpuRange, at, &rebound, _refused, cb)) return;
	NSArray *commands = rebound.commands ?: hm_icb_commands(buffer, range, [self device], NO, _pipeline, cb, slots);
	if (![commands count]) return;
	if (((ArcturusIndirectCommand *)[commands firstObject])->_inheritBuffers &&
	    (!hm_icb_inherited(_vsBuffers, _vsOffsets, _vsHighest, [self device], NO) ||
	     !hm_icb_inherited(_fsBuffers, _fsOffsets, _fsHighest, [self device], NO))) {
		arcturus_engine_cb_fail(cb, "invalid inherited buffers in an indirect command");
		return;
	}
	HM_ONCE("metal-icb: render range=%lu+%lu active=%lu\n",
		(unsigned long)range.location, (unsigned long)range.length, (unsigned long)[commands count]);
	if (_refused[0]) {
		arcturus_engine_cb_fail(cb, _refused);
		return;
	}

	/* Move the encoder's owned bindings to the stack while drawing. Each
	 * slot gets its own retains via the ordinary setters: even a path draw
	 * that temporarily replaces vertex bytes can safely release them.
	 * Inherit from the outer encoder, never from the previous slot. Only
	 * strides belong to this snapshot of the pass. Clears, visibility
	 * counters and path coverage must advance with the emitted draws. */
	ArcturusRenderPipelineState *pipeline = _pipeline;
	id indirect = _indirectArgs;
	NSUInteger offset = _indirectOffset;
	unsigned nv = _vsHighest, nf = _fsHighest;
	ArcturusBuffer *vs[HM_MAX_BUFFERS], *fs[HM_MAX_BUFFERS];
	arcturus_engine_buffer *vp[HM_MAX_BUFFERS], *fp[HM_MAX_BUFFERS];
	uint64_t vo[HM_MAX_BUFFERS], fo[HM_MAX_BUFFERS];
	uint16_t strides[HM_MAX_BUFFERS];
	memcpy(vs, _vsBuffers, sizeof(vs));
	memcpy(fs, _fsBuffers, sizeof(fs));
	memcpy(vp, _vsBufPtr, sizeof(vp));
	memcpy(fp, _fsBufPtr, sizeof(fp));
	memcpy(vo, _vsOffsets, sizeof(vo));
	memcpy(fo, _fsOffsets, sizeof(fo));
	memcpy(strides, _pass.vertex.strides, sizeof(strides));
	id args = rebound.args ?: (gpuRange ? hm_icb_arguments(buffer, commands, slots, NO, (id)_commandBuffer, gpuRange, at, cb) : nil);
	if (gpuRange && !args) return;
	/* ICB replay replaces the tables directly. Also forget inherited ranges
	 * after replay, even when the original buffer handles are restored. */
	_fsOneBytes = 0;
	memset(_pass.vertex.vertexBytes, 0, sizeof(_pass.vertex.vertexBytes));
	NSUInteger record = 0;
	unsigned skipped = arcturus_engine_cb_skipped(cb, NULL);
	for (ArcturusIndirectCommand *cmd in commands) {
		BOOL inherit = cmd->_inheritBuffers;
		_pipeline = nil;
		_indirectArgs = nil;
		_indirectOffset = 0;
		_vsHighest = _fsHighest = 0;
		memset(_vsBuffers, 0, sizeof(_vsBuffers));
		memset(_fsBuffers, 0, sizeof(_fsBuffers));
		memset(_vsBufPtr, 0, sizeof(_vsBufPtr));
		memset(_fsBufPtr, 0, sizeof(_fsBufPtr));
		memset(_vsOffsets, 0, sizeof(_vsOffsets));
		memset(_fsOffsets, 0, sizeof(_fsOffsets));
		memset(_pass.vertex.strides, 0, sizeof(strides));
		@try {
			[self setRenderPipelineState:cmd->_pipeline ?: pipeline];
			for (unsigned i = 0; i < (inherit ? nv : cmd->_highest); ++i)
				[self setVertexBuffer:(inherit ? vs[i] : cmd->_buffers[i]) offset:(inherit ? vo[i] : cmd->_offsets[i]) atIndex:i];
			for (unsigned i = 0; i < (inherit ? nf : cmd->_fragHighest); ++i)
				[self setFragmentBuffer:(inherit ? fs[i] : cmd->_fragment[i]) offset:(inherit ? fo[i] : cmd->_fragOffsets[i]) atIndex:i];
			if (inherit) memcpy(_pass.vertex.strides, strides, sizeof(strides));
			if (args && cmd->_indexBuffer) {
				[self drawIndexedPrimitives:cmd->_primitive indexType:cmd->_indexType indexBuffer:cmd->_indexBuffer
				     indexBufferOffset:cmd->_indexOffset indirectBuffer:args indirectBufferOffset:(rebound.args ? cmd->_gpuAt : 32*record++)];
			} else if (args) {
				[self drawPrimitives:cmd->_primitive indirectBuffer:args indirectBufferOffset:(rebound.args ? cmd->_gpuAt : 32*record++)];
			} else if (cmd->_indexBuffer) {
				[self drawIndexedPrimitives:cmd->_primitive indexCount:cmd->_count indexType:cmd->_indexType
				    indexBuffer:cmd->_indexBuffer indexBufferOffset:cmd->_indexOffset instanceCount:cmd->_instances
				    baseVertex:cmd->_baseVertex baseInstance:cmd->_baseInstance];
			} else {
				[self drawPrimitives:cmd->_primitive vertexStart:cmd->_start vertexCount:cmd->_count
				    instanceCount:cmd->_instances baseInstance:cmd->_baseInstance];
			}
		} @finally {
			[_pipeline release];
			for (unsigned i = 0; i < _vsHighest; ++i) [_vsBuffers[i] release];
			for (unsigned i = 0; i < _fsHighest; ++i) [_fsBuffers[i] release];
			_pipeline = pipeline;
			_indirectArgs = indirect;
			_indirectOffset = offset;
			_vsHighest = nv;
			_fsHighest = nf;
			memcpy(_vsBuffers, vs, sizeof(vs));
			memcpy(_fsBuffers, fs, sizeof(fs));
			memcpy(_vsBufPtr, vp, sizeof(vp));
			memcpy(_fsBufPtr, fp, sizeof(fp));
			memcpy(_vsOffsets, vo, sizeof(vo));
			memcpy(_fsOffsets, fo, sizeof(fo));
			memcpy(_pass.vertex.strides, strides, sizeof(strides));
		}
		if (arcturus_engine_cb_error(cb)[0]) return;
		if (arcturus_engine_cb_skipped(cb, NULL) != skipped) {
			arcturus_engine_cb_fail(cb, "a render command in an indirect command buffer was refused");
			return;
		}
	}
}

- (void)executeCommandsInBuffer:(id)buffer withRange:(NSRange)range
{
	[self hm_executeICB:buffer range:range gpuRange:nil at:0];
}

- (void)executeCommandsInBuffer:(id)buffer indirectBuffer:(id)indirectBuffer indirectBufferOffset:(NSUInteger)offset
{
	if (!indirectBuffer) {
		arcturus_engine_cb_fail([_commandBuffer hakiosCommandBuffer],"missing GPU ICB range");
		return;
	}
	[self hm_executeICB:buffer range:NSMakeRange(0,0) gpuRange:indirectBuffer at:offset];
}

/*
 * Within an encoder the two Metal stage bits describe buffer ordering. One
 * cache barrier covers every buffer. Do not impose it on texture-only calls.
 * The queue already executes different encoders in order. No cross-queue fence.
 */
- (void)updateFence:(id)fence afterStages:(MTLRenderStages)stages
{
    if (fence && (hm_apple3_enabled() || hm_isam_ssbo)) arcturus_engine_cb_render_barrier([self hakiosCb], (unsigned)stages, 3);
}
- (void)waitForFence:(id)fence beforeStages:(MTLRenderStages)stages
{
    if (fence && (hm_apple3_enabled() || hm_isam_ssbo)) arcturus_engine_cb_render_barrier([self hakiosCb], 3, (unsigned)stages);
}
- (void)memoryBarrierWithScope:(MTLBarrierScope)scope afterStages:(MTLRenderStages)after beforeStages:(MTLRenderStages)before
{
    if ((hm_apple3_enabled() || hm_isam_ssbo) && (scope & MTLBarrierScopeBuffers))
        arcturus_engine_cb_render_barrier([self hakiosCb], (unsigned)after, (unsigned)before);
}
- (void)memoryBarrierWithResources:(const id *)resources count:(NSUInteger)count afterStages:(MTLRenderStages)after beforeStages:(MTLRenderStages)before
{
    if (!(hm_apple3_enabled() || hm_isam_ssbo) || !resources) return;
    for (NSUInteger i = 0; i < count; ++i) {
        if ([resources[i] isKindOfClass:[ArcturusBuffer class]]) {
            arcturus_engine_cb_render_barrier([self hakiosCb], (unsigned)after, (unsigned)before);
            break;
        }
    }
}
- (void)useResource:(id)resource usage:(MTLResourceUsage)usage { (void)resource; (void)usage; }
- (void)useResource:(id)resource usage:(MTLResourceUsage)usage stages:(MTLRenderStages)stages { (void)resource; (void)usage; (void)stages; }
- (void)useResources:(const id *)resources count:(NSUInteger)count usage:(MTLResourceUsage)usage { (void)resources; (void)count; (void)usage; }
- (void)useResources:(const id *)resources count:(NSUInteger)count usage:(MTLResourceUsage)usage stages:(MTLRenderStages)stages
{
	(void)resources; (void)count; (void)usage; (void)stages;
}
- (void)useHeap:(id)heap { (void)heap; }
- (void)useHeap:(id)heap stages:(MTLRenderStages)stages { (void)heap; (void)stages; }
- (void)useHeaps:(const id *)heaps count:(NSUInteger)count { (void)heaps; (void)count; }
- (void)useHeaps:(const id *)heaps count:(NSUInteger)count stages:(MTLRenderStages)stages { (void)heaps; (void)count; (void)stages; }

/* abstract in _MTLCommandEncoder (inheriting it aborts); a packing hint the compiler decides for itself here */
- (void)setThreadgroupPackingDisabled:(BOOL)disabled { (void)disabled; }

/* The tile an Apple GPU's imageblock covers, which the protocol lets a client read at any time. This GPU draws straight
 * into memory and has no tile here; the honest number is 0, and a READER is not a binding -- left to the catch-all it
 * would fail the next draw, which only a dropped input deserves -- so both are answered here, with a line once. */
- (NSUInteger)tileWidth
{
	HM_ONCE("a render encoder's tile width or height was asked for; this GPU draws in sysmem with no tile memory, and 0 is answered\n");
	return 0;
}

- (NSUInteger)tileHeight
{
	HM_ONCE("a render encoder's tile width or height was asked for; this GPU draws in sysmem with no tile memory, and 0 is answered\n");
	return 0;
}

/* tile shading (setTileBytes:, dispatchThreadsPerTile:, setThreadgroupMemoryLength:offset:atIndex:), function tables,
 * counter sampling and the object/mesh setters are declared by <MTLRenderCommandEncoder>
 * and refused through -forwardInvocation: (or Metal's own abstract bodies) above, by name */

- (void)endEncoding
{
	/* a Clear no draw spent: the pass still owes it (a pass that only clears is how many clients wipe a drawable) */
	/* (not on a command buffer a refused draw already failed -- it holds an error before commit: its first sentence is the one that matters) */
	if (hm_owes_clear(&_pass) && arcturus_engine_cb_error([self hakiosCb])[0] == '\0' &&
	    arcturus_engine_cb_clear([self hakiosCb], &_pass) != 0) {
		hm_print("refused: a pass that only clears: %s\n", arcturus_engine_error());
		arcturus_engine_cb_refuse([self hakiosCb], arcturus_engine_error());
	}
	hm_spend_clears(&_pass);
	if ((hm_apple3_enabled() || hm_isam_ssbo)) arcturus_engine_cb_end_render_encoder([self hakiosCb]);
	/* the resolves, after the pass: each multisample attachment's samples into its resolveTexture, pixel for pixel (the
	 * blit closes the pass first, so it reads what the draws wrote) */
	for (unsigned i = 0; i < 8; i++) {
		if (!_resolving[i] || arcturus_engine_cb_error([self hakiosCb])[0] != '\0') {
			continue;
		}
		if (arcturus_engine_cb_blit([self hakiosCb], [_resolveFrom[i] hakiosTexture], 0, 0, 0, (unsigned)[_resolveFrom[i] width],
					 (unsigned)[_resolveFrom[i] height], [_resolveTo[i] hakiosTexture], _resolveLevel[i], 0, 0,
					 (unsigned)[_resolveFrom[i] width], (unsigned)[_resolveFrom[i] height], 0) != 0) {
			hm_print("refused: the resolve of colour attachment %u: %s\n", i, arcturus_engine_error());
			arcturus_engine_cb_refuse([self hakiosCb], arcturus_engine_error());
		}
	}
	if (_depthResolve) hm_end_depth_resolve([self hakiosCb], _depthResolve);
	if (hm_shots != 0 && ![_commandBuffer hakiosShotDraws] && arcturus_engine_cb_error([self hakiosCb])[0] == '\0') {
		struct hm_shot *shot = [_commandBuffer hakiosShot:&_shotEncoder];

		if (shot != NULL) {
			hm_shot_say(shot, "pass draws=%u last=%s\n", _shotDrawn, _pipeline != nil ? arcturus_engine_program_name([_pipeline hakiosProgram]) : "-");
			[self hakiosShotTargets:shot count:1];
		}
	}
	/* the bindings were handed to arcturus-engine at each draw, which holds them until the GPU is done */
	[_scratch release];
	_scratch = nil;
	[super endEncoding];   /* MUST: the base class retains the command buffer and this is what releases it */
}

@end

@implementation ArcturusParallelRenderCommandEncoder

+ (void)load
{
	hm_adopt(self, @protocol(MTLParallelRenderCommandEncoder), "MTLParallelRenderCommandEncoder");
}

HM_REFUSES_OUT_LOUD

- (instancetype)initWithHakiosCommandBuffer:(ArcturusCommandBuffer *)commandBuffer pass:(const struct arcturus_engine_render_pass *)pass
			       colorTexture:(ArcturusTexture *)texture descriptor:(MTLRenderPassDescriptor *)descriptor
{
	self = [super initWithCommandBuffer:commandBuffer];   /* retains the buffer; -endEncoding gives it back */
	if (self == nil) {
		return nil;
	}
	_commandBuffer = commandBuffer;
	_pass = *pass;
	_colorTexture = [texture retain];
	_descriptor = [descriptor copy];
	if (hm_needs_depth_resolve([descriptor depthAttachment])) {
		_depthResolve = [_descriptor depthAttachment];
		if (!_depthResolve) arcturus_engine_cb_fail([_commandBuffer hakiosCommandBuffer], "could not snapshot parallel depth resolve");
	}
	_subs = [[NSMutableArray alloc] init];
	_lock = [[NSLock alloc] init];
	return self;
}

- (void)dealloc
{
	for (NSValue *v in _subs) arcturus_engine_cb_free((arcturus_engine_cb *)[v pointerValue]);
	[_subs release];
	[_lock release];
	[_descriptor release];
	[_colorTexture release];
	[super dealloc];
}

- (id)device { return [_commandBuffer device]; }

/* a sub-encoder: the pass as the descriptor gave it for the first, loading what came before for the rest; storing
 * always, since the next one (or the resolve) reads it */
- (id)renderCommandEncoder
{
	struct arcturus_engine_render_pass pass = _pass;
	arcturus_engine_cb *sub = arcturus_engine_cb_new([(ArcturusCommandQueue *)[_commandBuffer commandQueue] hakiosQueue]);
	if (sub != NULL) {
		arcturus_engine_cb_skip_refused(sub, !hm_strict());
	}

	[_lock lock];
	const BOOL first = [_subs count] == 0;
	[_subs addObject:[NSValue valueWithPointer:sub]];
	[_lock unlock];
	if (!first) {
		pass.load_action = MTLLoadActionLoad;
		pass.depth_load_action = MTLLoadActionLoad;
		pass.stencil_load_action = MTLLoadActionLoad;
		for (unsigned i = 0; i < 7; i++) pass.more[i].load_action = MTLLoadActionLoad;
	}
	pass.store_action = MTLStoreActionStore;
	pass.depth_store_action = MTLStoreActionStore;
	pass.stencil_store_action = MTLStoreActionStore;
	for (unsigned i = 0; i < 7; i++) pass.more[i].store_action = MTLStoreActionStore;
	return [[[ArcturusRenderCommandEncoder alloc] initWithHakiosCommandBuffer:_commandBuffer pass:&pass colorTexture:_colorTexture
										  sub:sub] autorelease];
}

/* every sub-encoder stores (above); a resolve asked for here is read from the descriptor's store action at the end */
- (void)setColorStoreAction:(MTLStoreAction)action atIndex:(NSUInteger)index
{
	if (index < 8) [[[_descriptor colorAttachments] objectAtIndexedSubscript:index] setStoreAction:action];
}
- (void)setColorStoreActionOptions:(MTLStoreActionOptions)options atIndex:(NSUInteger)index { (void)options; (void)index; }
- (void)setDepthStoreAction:(MTLStoreAction)action
{
	hm_set_depth_resolve([_commandBuffer hakiosCommandBuffer], _depthResolve, action);
}
- (void)setDepthStoreActionOptions:(MTLStoreActionOptions)options
{
	if (_depthResolve && options) arcturus_engine_cb_fail([_commandBuffer hakiosCommandBuffer], "unsupported parallel depth resolve options");
}
- (void)setStencilStoreAction:(MTLStoreAction)action { (void)action; }
- (void)setStencilStoreActionOptions:(MTLStoreActionOptions)options { (void)options; }

- (void)endEncoding
{
	arcturus_engine_cb *cb = [_commandBuffer hakiosCommandBuffer];

	[_lock lock];
	for (NSValue *v in _subs) {
		arcturus_engine_cb *sub = (arcturus_engine_cb *)[v pointerValue];

		if (arcturus_engine_cb_append(cb, sub) != 0) {
			hm_print("refused: a parallel render pass's sub-encoder: %s\n", arcturus_engine_error());
		}
		arcturus_engine_cb_free(sub);
	}
	const BOOL none = [_subs count] == 0;
	[_subs removeAllObjects];
	[_lock unlock];
	/* no sub-encoder at all: the pass's own Clear is still owed */
	if (none && hm_owes_clear(&_pass) && arcturus_engine_cb_error(cb)[0] == '\0' && arcturus_engine_cb_clear(cb, &_pass) != 0) {
		hm_print("refused: a parallel pass that only clears: %s\n", arcturus_engine_error());
		arcturus_engine_cb_refuse(cb, arcturus_engine_error());
	}
	/* the resolves, once, over everything the sub-encoders drew */
	for (NSUInteger i = 0; i < 8; i++) {
		MTLRenderPassColorAttachmentDescriptor *c = [[_descriptor colorAttachments] objectAtIndexedSubscript:i];
		const MTLStoreAction a = [c storeAction];
		ArcturusTexture *from = (ArcturusTexture *)[c texture], *to = (ArcturusTexture *)[c resolveTexture];

		if (from == nil || to == nil || arcturus_engine_cb_error(cb)[0] != '\0' ||
		    !(a == MTLStoreActionMultisampleResolve || a == MTLStoreActionStoreAndMultisampleResolve || a == MTLStoreActionUnknown)) {
			continue;
		}
		if (arcturus_engine_cb_blit(cb, [from hakiosTexture], 0, 0, 0, (unsigned)[from width], (unsigned)[from height], [to hakiosTexture],
					 (unsigned)[c resolveLevel], 0, 0, (unsigned)[from width], (unsigned)[from height], 0) != 0) {
			hm_print("refused: the resolve of colour attachment %lu: %s\n", (unsigned long)i, arcturus_engine_error());
			arcturus_engine_cb_refuse(cb, arcturus_engine_error());
		}
	}
	hm_end_depth_resolve(cb, _depthResolve);
	[super endEncoding];   /* MUST: the base class retains the command buffer and this is what releases it */
}

@end
