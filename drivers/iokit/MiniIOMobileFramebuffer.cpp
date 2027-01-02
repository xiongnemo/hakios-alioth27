/*
 * MiniIOMobileFramebuffer: a stand-in for Apple's display driver family, as seen by
 * IOMobileFramebuffer.framework (and through it by CoreAnimation's window server).
 *
 * The display is the framebuffer the boot loader left us (the one the kernel's text console
 * draws on). There is no hardware behind it that we drive: a "swap" copies the pixels of the
 * surfaces of its layers into that memory, and "vsync" is a timer.
 *
 * The protocol (selectors and the layout of the swap request) was worked out from the
 * user-space side of Darwin 16.5. Everything not implemented is logged once.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSCollectionIterator.h>
#include <kern/thread_call.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <sys/proc.h>

extern "C" {
#include <console/video_console.h>
#include "../../bsd/dev/board/board.h"   /* (the board's table: flipping's pipe, control path and reservation) */
extern struct vc_info vinfo;            /* the boot framebuffer, as the text console knows it */
}

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOKernelReporters.h>

#include "MiniIOSurface.h"
#include "MiniIOMobileFramebuffer.h"
#include "MiniIOUbwc.h"
#include "MiniIOHealth.h"
#include "MiniIOBlack.h"
#include "../../bsd/sys/board/cpu_mhz.h"     /* (not on the include paths here) */
extern "C" bool hakios_alioth_dark(void);
extern "C" void hakios_health_cpu(struct hakios_cpu_mhz_v1 *);
extern "C" uint32_t hakios_health_gpu(void);
extern "C" uint32_t hakios_health_ddr(void);

extern "C" void hakios_tl(const char * format, ...) __printflike(1, 2);
/* hakios: once user space owns the console the kernel's IOLog reaches no log we can read: say it in the loader's */
#define IOLog(...) hakios_tl(__VA_ARGS__)


/* IOConnectCallMethod selectors of the framebuffer user client (Darwin 16.5) */
enum {
	kFBMethodGetLayerDefaultSurface = 3,
	kFBMethodSwapBegin              = 4,
	kFBMethodSwapEnd                = 5,
	kFBMethodSwapWait               = 6,
	kFBMethodGetID                  = 7,
	kFBMethodGetDisplaySize         = 8,
	kFBMethodRequestPowerChange     = 12,
	kFBMethodSwapSignal             = 20,
	kFBMethodGetDigitalOutState     = 25,
	kFBMethodGetDotPitch            = 28,
	kFBMethodGetDisplayArea         = 29,
	kFBMethodSwapCancel             = 52,
	kFBMethodGetColorRemapMode      = 57,
	kFBMethodNotifications          = 72,
	kFBMethodChangeFrameInfo        = 73,
	kFBMethodSupportedFrameInfo     = 74,
	kFBMethodGetCurrentAbsoluteTime = 77,
	kFBMethodGetBlock               = 79,
	kFBMethodSwapCancelAll          = 81,
	kFBMethodGetProtectionOptions   = 82,
};

/* The swap request (IOMobileFramebufferSwapEnd): 0x46c bytes, of which we read these. */
#define SWAP_SIZE               0x46c
#define SWAP_ID                 0x50
#define SWAP_SURFACE(layer)     (0x54 + 4 * (layer))    /* surface number, 0 = none */
#define SWAP_SOURCE(layer)      (0x64 + 16 * (layer))   /* x, y, width, height in the surface */
#define SWAP_ENABLED(layer)     (0xa4 + 4 * (layer))
#define SWAP_DEST(layer)        (0xc4 + 16 * (layer))   /* x, y, width, height on the display */
#define SWAP_LAYERS_SET         0x104                   /* bit per layer given in this swap */
#define SWAP_LAYERS_CLEARED     0x108
#define SWAP26_SIZE             0x588                   /* Darwin 26's request ... */
#define SWAP26_SHIFT            0x48                    /* ... with these fields that much further on */
#define SWAP_LAYERS             4

#define kFBNotifyVSync          5
#define kFBNotifyInfo           3
#define kFBNotifyTypes          8
#define kFBRefreshHz            60                      /* matches the 60 Hz hardware scanout left by DisplayDxe; overridable via fb_hz */

#define FRAME_TIMES             64                      /* milliseconds told apart between two frames */
#define FRAME_PAUSE             90                      /* from so many on, nothing was moving: not a slow frame */
#define SWAP_GPU_MS             500                     /* drop a frame that still has not completed */
#define SWAP_NEW_MS             33                      /* ... and one not yet given to the GPU at all is waited for this long (show()) */
#define SHOWN_SLOTS             8                       /* the surfaces whose last shown submission is kept (fShown) */
#define SWAP_HELD_MS            700                     /* a swap that cannot be taken by then is not shown at all */

#define FOURCC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

static uint64_t gFBLogged[2];           /* selectors already reported */
static uint8_t  gFBCalls[128];          /* how many calls of each selector were traced */

/*
 * The display user space is told about. The system carries the identity of an iPhone (the loader's
 * identity.h, from the IPSW's device tree), and Darwin knows what screen that phone has: with any other
 * size MobileGestalt reports an unknown screen class and the user interface has no layout for it.
 * So the display is always the iPhone's -- the loader puts its pixels in /chosen/display-size and its
 * scale in /chosen/display-scale -- and a swap scales the picture to the panel that is really there
 * (in QEMU the loader makes the panel exactly this size and nothing is scaled). Without the loader's
 * word it is the iPhone X's. Boot-args fbwidth= and fbheight= change the size reported (0: the panel's).
 */
#define kFBDefaultWidth         1125
#define kFBDefaultHeight        2436
#define kFBDotsPerInch          458             /* the iPhone X's: other widths are given in proportion */
#define kFBNotGiven             0xffffffffu

static TUNABLE(uint32_t, gFBWidth, "fbwidth", kFBNotGiven);
static TUNABLE(uint32_t, gFBHeight, "fbheight", kFBNotGiven);
/*
 * Boot-arg fbscale=N: the same points drawn at N pixels a point instead of the iPhone's own scale (fbscale=2 on
 * an iPhone X's 375 x 812 points). Everything that is drawn is drawn by the processor, and this is that many
 * fewer pixels to draw; the picture is then enlarged to the panel and is that much less sharp.
 */
#define kFBDefaultScale         3
static TUNABLE(uint32_t, gFBScale, "fbscale", 0);
/* Boot-arg fbtrace=N: log the first N calls of every selector (default 3). */
static TUNABLE(uint32_t, gFBTrace, "fbtrace", 3);

/*
 * A recording of the screen, for a machine one cannot look at while it runs (the phone is
 * reached only through the boot loader, before and after the kernel).
 * Boot-args rec_secs=N [rec_start=S] [rec_mb=M]: from S seconds after the first frame, for N
 * seconds, every frame that is shown is also kept -- one pixel of every REC_STEP in each
 * direction, three bytes a pixel -- in a piece of memory of M megabytes (default 480, which
 * is 520 frames) that is left in place when the kernel returns to the loader. The loader
 * hands it to the host ("bench recording"), where tools/recording.py makes a video of it.
 *
 *   struct rec_header, then per frame: struct rec_frame, width * height pixels (R, G, B)
 *
 * Boot-arg rec_ring=1: when the memory is full the recording does not stop but goes on over its
 * oldest frames, so that what it holds at the end is the last of the run: for something that
 * happens once in a long session, the run is ended right after it (five fingers) and the frames
 * before it are there. The header ("RWREC003") says where the oldest frame is (frames are all
 * the same size, one after the other) and when the recording began, in the kernel's time, for the
 * frames to be matched with what the window server's per-frame lines (glframes=1,
 * userland/src/eagl.c) say. rec_step=N (2 to 8, default 3) keeps one pixel of every N instead of 3:
 * N = 4 holds 1.8 times as many frames, 6 four times. The memory is taken from the system's for the
 * whole run: 640 MB of it under a long session of applications had Darwin killing processes for
 * memory, SpringBoard and the window server among them (two respring in one run); 256 did not.
 */
static TUNABLE(uint32_t, gRecSeconds, "rec_secs", 0);
static TUNABLE(uint32_t, gRecStart, "rec_start", 0);
static TUNABLE(uint32_t, gRecMegabytes, "rec_mb", 480);
static TUNABLE(uint32_t, gRecRing, "rec_ring", 0);
static TUNABLE(uint32_t, gRecStep, "rec_step", 3);
static TUNABLE(uint32_t, gDiff, "fb_diff", 0);
/*
 * Boot-arg fb_filter=0: the picture is scaled to the panel nearest neighbour, as it once was. The
 * iPhone's 1125 x 2436 on this panel's 1080 x 2400 is 45 columns and 36 rows fewer: nearest
 * neighbour leaves out every 25th column and every 67th row, and where one of them goes through a
 * letter or a slanting line, that is a step in it or a stroke a pixel thinner -- text and lines a
 * little crooked, here and there and never in the same places twice. By default every pixel of the
 * panel is worked out from the four of the picture around where it falls (bilinear).
 */
static TUNABLE(uint32_t, gFilter, "fb_filter", 1);
static TUNABLE(uint32_t, gRefreshHz, "fb_hz", kFBRefreshHz);
static TUNABLE(uint32_t, gOnTheBeat, "fb_beat", 0);
/*
 * Boot-arg fb_double=1: the frame is scaled into a copy in ordinary memory first and copied to the
 * panel's memory afterwards. Without a tearing-effect signal or a page flip that hides no tear, and on
 * the phone (30 October, rc.jobs.latency-bench, tools/smoothness.py) it cost the window server: the
 * presenter took 5.4 ms a frame instead of 3.1 (median) and twice as many of the window server's own
 * frames took over 16.7 ms, the copy's memory traffic beside the GPU's. Off by default.
 */
static TUNABLE(uint32_t, gDoubleBuffer, "fb_double", 0);
/*
 * Boot-arg fb_threads=N (1 to 8): so many processors scale a frame onto the panel together (see
 * drawRows()). Three by default: a frame is in the panel's memory 3 ms after its turn instead of 9
 * to 10 (the phone, 15 October; fb_threads=1 is how it was).
 */
static TUNABLE(uint32_t, gThreads, "fb_threads", 4);
/*
 * Boot-arg fb_yuv=1: a swap layer of two planes ('420f', '420v': a video's frames, the camera's preview) is drawn as
 * well, under the others, and the four-byte layers drawn after it in that swap are laid over it by their alpha
 * (premultiplied, as CoreAnimation renders them). iOS hands a video to the display as a layer of its own and leaves a
 * transparent hole for it in the layer of everything else; without, the hole is a black one (Camera.app's preview).
 * On by default (fb_yuv=0: such a layer is left out, as before); a swap without one is drawn as before either way.
 */
static TUNABLE(uint32_t, gYUV, "fb_yuv", 1);
/*
 * Boot-arg fb_small=0: the drawers anywhere, as before. By default, on a phone with slower cores
 * (three Cortex-A55 beside four A78 on a Snapdragon 780G), the presenter and its helpers are bound to those, one
 * each, and there are no more of them than there are such cores. Kernel threads run above every
 * thread of the user interface: drawing a frame on four of the fast cores at once took them from
 * SpringBoard, the window server and the application for 5 to 9 ms of every frame, and during a
 * launch interrupted by the home gesture all seven cores were busy (the phone, 30 October). The
 * scaling streams through memory and keeps up on the small cores.
 * That was with the frame written behind the panel's readout, band by band, which paced the copy whichever core
 * did it. Shown by address (flipping) the copy is as fast as its cores: 10-13 ms a frame on the A55s, 2-4 on the
 * A78s, and with the Edge scheduler keeping the interface on the A78s the frames came faster with the copy there --
 * the home screen's pages 63 a second against 55, Settings' list 89 against 73, Notification Center 83 against 62
 * (the display driver's fps lines, 25 November). So 0 by default now; fb_small=1 binds them to the A55s again.
 */
static TUNABLE(uint32_t, gSmallCores, "fb_small", 0);
extern "C" unsigned hakios_slow_cores(void);           /* osfmk/arm64/psci_smp.c */
extern "C" int hakios_bind_slow_core(unsigned n);

static void
bindDrawer(unsigned index, const char * who)
{
	int cpu;

	if (!gSmallCores || hakios_slow_cores() < 2) {
		return;
	}
	cpu = hakios_bind_slow_core(index);
	if (cpu >= 0) {
		IOLog("MiniIOMobileFramebuffer: %s on cpu %d, a slower core\n", who, cpu);
	} else {
		IOLog("MiniIOMobileFramebuffer: %s anywhere: no slower core up for it\n", who);
	}
}
#define SWAP_QUEUE              2                       /* frames that may wait for the panel at most (fb_queue) */
static TUNABLE(uint32_t, gQueue, "fb_queue", 2);
static inline unsigned
swapQueue(void)
{
	return gQueue >= 1 && gQueue <= SWAP_QUEUE ? gQueue : 1;
}
/*
 * Boot-arg touch_lat=1: a line for every swap handed over ("tl: s ID at US") and for every frame
 * put on the panel ("tl: v ID ready US shown US done US": the GPU done with it, its beat come, the
 * pixels in the panel's memory), in microseconds of mach_absolute_time, for measuring how long a
 * touch takes to show (tools/latency.py; the touch's own lines: bsd/dev/board/input.c).
 */
static TUNABLE(uint32_t, gTouchLat, "touch_lat", 0);
/* boot-arg fb_fps (1, the default): a line a second while something moves, the frames shown in it ("fps:") */
static TUNABLE(uint32_t, gFps, "fb_fps", 1);
/* Boot-arg fb_cadence=1 logs the last swap number, advertised rate and eight driver completion
 * times per line for darwin/tools/cadence.py. Off by default. See panel transfers for scanout. */
static TUNABLE(uint32_t, gCadence, "fb_cadence", 0);
/*
 * Flipping (boot-arg fb_flip, 1 by default where the board names the pipe the firmware scans its framebuffer out through,
 * soc: [display] scanout_pipe, ctl0; board: [screen] flip_region). Written into the one buffer the panel is read from,
 * each frame had to wait for the readout band by band -- some 9 ms of every frame's 16 in this driver, the window
 * server's frames held behind it (logs/195040-run.log: 15.8 ms a frame here, 4 of them waiting for the GPU). Instead
 * the frame is drawn into a buffer the panel is not reading, as fast as it can be written, and shown by its address:
 * the pipe's SRC0_ADDR, which takes at the next refresh once the control path's flush has the pipe's bit (Linux's
 * dpu_hw_sspp / dpu_hw_ctl). FLIP_BUFFERS of them in the firmware's reservation (Android's cont_splash_region,
 * outside the loader's window for this kernel): the one on the panel, the one flushed and not yet taken, and the one
 * drawn into.
 */
static TUNABLE(uint32_t, gFlip, "fb_flip", 1);
/* Boot-arg fb_alioth_flip=0 keeps the firmware buffer (default), 1 opts into checked 60 Hz VIG0 flips
 * on alioth, 2 additionally permits direct scanout after a copied frame has latched. */
static TUNABLE(uint32_t, gAliothFlip, "fb_alioth_flip", 0);
/* Boot-arg fb_alioth_pool=1 (K40 loader default, =0 disables it) permits use of the display pool after
 * the measured scan, loader handoff and physical range checks, including with audio, sensors and QCA6390. */
static TUNABLE(uint32_t, gAliothPool, "fb_alioth_pool", 0);
/* fb_alioth_native=1 enables 1080x2400 or 1125x2436 direct scanout with the loader pool on alioth.
 * It also centres the scaler at 828x1792. Select the geometry with the usual display arguments. */
static TUNABLE(uint32_t, gAliothNative, "fb_alioth_native", 0);
#define FLIP_BUFFERS            3
#define FLIP_NONE               (~0u)
#define SSPP_SRC0_ADDR          0x14
#define CTL_FLUSH               0x18
#define INTF_INTR_STATUS        0x1c4                   /* (DPU 7's interface interrupts, dpu_hw_interrupts.c: bit 0 an underrun) */
/* the pipe's fetch and its scaler (dpu_hw_sspp.c, dpu_hw_util.c: QSEED3, whose layout QSEED3LITE keeps; the device tree's
 * qcom,sde-sspp-qseed-off 0xa00, version 0x3000 as the pipe answers) */
#define SSPP_SRC_SIZE           0x00
#define SSPP_SRC_XY             0x08
#define SSPP_OUT_SIZE           0x0c
#define SSPP_SRC_YSTRIDE0       0x24
#define SSPP_SW_PIX_EXT         0x100                   /* C0, C1C2, C3 at 0x10 apart: LR, TB, REQ_PIXELS */
#define QSEED                   0xa00
#define QSEED_OP_MODE           (QSEED + 0x04)
#define QSEED_PHASE_STEP_Y_H    (QSEED + 0x10)
#define QSEED_PHASE_STEP_Y_V    (QSEED + 0x14)
#define QSEED_PHASE_STEP_UV_H   (QSEED + 0x18)
#define QSEED_PHASE_STEP_UV_V   (QSEED + 0x1c)
#define QSEED_PRELOAD           (QSEED + 0x20)
#define QSEED_SRC_SIZE_Y_RGB_A  (QSEED + 0x40)
#define QSEED_SRC_SIZE_UV       (QSEED + 0x44)
#define QSEED_DST_SIZE          (QSEED + 0x48)
#define QSEED_PHASE_INIT_Y_H    (QSEED + 0x90)          /* ... Y_V, UV_H, UV_V after it */
/*
 * Boot-arg fb_scanout (1 by default, with flipping): a frame that is the window server's one surface over the whole
 * display, made in one piece for it (MiniIOSurfaceSetScanout), is not copied at all -- the pipe fetches the surface
 * itself and its scaler stretches it to the panel, as Android's display driver shows its frames. The copy took the
 * presenter 2-4 ms of a frame on the A78s (its helpers on several of them at once, above the interface's threads) and
 * kept the kernel at a second of processor time in two; the phone ran at 85 C, its cores held at 1.2-1.5 GHz.
 */
static TUNABLE(uint32_t, gScanout, "fb_scanout", 1);
/*
 * Boot-arg fb_default_direct (1 by default): the display's default surface is made in one piece for the display controller too,
 * as the window server's own frames are. CoreAnimation takes it as the second of its buffers since it redraws only what changed
 * (it had refused it for its pixel format before): with 0 every other frame is copied to the panel, 1.5 ms of a processor each,
 * 120 Hz falls to 107 to 113 frames a second (HZQ1 of 2026-12-28), and the two roads enlarge the picture half a pixel apart, so
 * that the home screen's icons and names shake (seen by eye the same evening, gone with 1).
 */
static TUNABLE(uint32_t, gDefaultDirect, "fb_default_direct", 1);
/*
 * Boot-arg fb_swap_wait=2 (default) reports presentation and retirement only on the K40 with verified 120 Hz,
 * native 1080x2400 and at least three direct scanout slots. 0 answers immediately, 1 forces tracking on all paths.
 * CoreAnimation can rotate a third surface in the existing pool. The display reader hold applies in every mode.
 */
static TUNABLE(uint32_t, gSwapWait, "fb_swap_wait", FB_WAIT_DEFAULT);
/* Boot-arg fb_swap_grace=US: a question whether a frame is on the panel, asked without waiting while that frame is with the
 * display controller, is held up to US microseconds (2000 at most) for the panel to take it. 0 (default) answers at once. */
static TUNABLE(uint32_t, gSwapGrace, "fb_swap_grace", 0);
/* Boot-arg fb_rotation=1 counts distinct direct surface IDs and their reuse distances on alioth in each flip report.
 * With gpu_cost_at, also identify the held page and account for the flushed ranges. Off by default. */
static TUNABLE(uint32_t, gRotation, "fb_rotation", 0);
/* Boot-arg fb_planes=1 counts retained swap layers and native two-plane layout candidates on alioth (read only, default off). */
static TUNABLE(uint32_t, gPlanes, "fb_planes", 0);
/* Boot-arg fb_hwc=1 audits DMA0 and LM0 without writes. =2 enables checked full-screen
 * two-plane BGRA on alioth at native 60 Hz with fb_swap_guard=2 and fb_swap_wait=1. Off by default. */
static TUNABLE(uint32_t, gHwc, "fb_hwc", 0);
/* Boot-arg fb_ubwc=0 forces linear, omitted means =2 with the K40 loader outside HWC, linear with
 * older loaders, =1 keeps the manual trial including 60 Hz, =2 selects
 * native GPU-only BGRA only at verified 120 Hz with four direct slots, matching loader and engine,
 * with fb_swap_guard=2 and no HWC, recording or diff. */
static TUNABLE(uint32_t, gUbwc, "fb_ubwc", 0);
static bool gUbwcAuto;
static bool aliothDisplayClock(void);
/* Boot-arg fb_pulse=1 reports half-second per-client VSync sends, SwapEnd and SwapWait costs on verified alioth 120 Hz. */
static TUNABLE(uint32_t, gPulse, "fb_pulse", 0);
/* Boot-arg fb_vsync_lock=1 gives backboardd confirmed Presentation_time samples on verified
 * alioth 120 Hz and times subscribed refresh callbacks from the panel. Nominal Hz is unchanged. */
static TUNABLE(uint32_t, gVsyncLock, "fb_vsync_lock", 0);
/* Boot-arg fb_black=1 (K40, off by default) checks exact black at up to 24 by 28 points of the
 * viewfinder on each confirmed linear 1080x2400 front (use fb_ubwc=0, no pixel reads on UBWC). */
static TUNABLE(uint32_t, gFbBlack, "fb_black", 0);
/* Boot-arg fb_health=1 (K40, off by default) reports TOP0 status OR, underruns, passive MISR comparisons, DSI0
 * errors and MDP busy/write pointer times every 5 s, clearing only TOP0 bit 26. */
static TUNABLE(uint32_t, gFbHealth, "fb_health", 0);
/* Boot-arg fb_60_after=N (K40 test only, off by default) tries panel 60 Hz once N seconds
 * (10 to 3600) after display service startup at verified 120 Hz, keeping 400 MHz MDP,
 * the published mode and GPU policy unchanged, without HWC or phase lock. */
static TUNABLE(uint32_t, gCompare60, "fb_60_after", 0);
static uint32_t gTimeInfo;
/* Boot-arg fb_color_trace=1 on alioth logs backboardd colour request shapes and changes without programming the display. */
static TUNABLE(uint32_t, gFBColorTrace, "fb_color_trace", 0);
/* Boot-arg fb_swap_guard=1: on alioth distinguish repeated front/pending layers from swaps still missing
 * a write, and time actual GPU submissions from SwapEnd. =2 also keeps the previous picture instead of
 * presenting a different stale full-screen page after 33 ms. Multi-layer swaps keep their old policy.
 * Off by default. Independently of fb_swap_wait, never signal a latch on a drop. */
static TUNABLE(uint32_t, gSwapGuard, "fb_swap_guard", 0);
/* Boot-arg fb_swap_repeat=1: with fb_swap_guard=2 on alioth, skip the wait for a new
 * submission on an unchanged direct repeat of the front or pending page. Still wait
 * for GPU completion and a real display latch. Off by default. */
static TUNABLE(uint32_t, gSwapRepeat, "fb_swap_repeat", 0);
/* Boot-arg fb_swap_return=0 (default 1): with fb_swap_guard=2 on alioth, a page that was shown before and has not been drawn
 * since is shown at once. 0 waits for it 33 ms, as before: with the camera open the GPU then drew into the page on the panel.
 * 2 keeps the picture on the panel, also at once. +4 compares 2880 points of the page with the panel's (linear pages). */
static TUNABLE(uint32_t, gSwapReturn, "fb_swap_return", 1);
/* Boot-arg fb_time_at=N records four seconds of direct flips, observed latches, waits,
 * VSync sends and coordinate-free input starting at uptime N seconds (1 to 86400, default off,
 * verified alioth 120 Hz with fb_swap_guard=2, use the matching input library). */
static TUNABLE(uint32_t, gTimeAt, "fb_time_at", 0);
static uint32_t gTimeFlips, gTimeLatches, gTimeWaits, gTimeVbl;
/* Boot-arg fb_swap_pairs=1: with fb_swap_guard, relate an old or late
 * layer-zero fence to the preceding swap that consumed it. Off by default. */
static TUNABLE(uint32_t, gSwapPairs, "fb_swap_pairs", 0);
#define INTF_INTR_CLEAR         0x1c8
extern "C" void loader_screen_shown(uint64_t phys);
extern "C" void loader_screen_shown_frame(uint64_t phys, uint32_t width, uint32_t height, uint32_t stride);
extern "C" void hakios_mmio_watch(const char * name, uint32_t phys);
extern "C" void hakios_cpufreq_hint(void);   /* board/adreno.c: "THE BUS HUNG" */
#define CTL_INTF_FLUSH          0x110
class IOMobileFramebuffer;
static IOMobileFramebuffer * gFlipping;         /* the one that flips, for hakios_display_quiesce() */

static inline uint64_t
micros(uint64_t absolute)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(absolute, &ns);
	return ns / 1000;
}

/* Set once before publishing modes. A boot argument alone never advertises the
 * experimental panel timing to the compositor. Other boards retain fb_hz. */
static bool gAliothFast;

static inline uint32_t
refreshHz(void)
{
	if (gAliothFast) {
		return 120;
	}
	return gRefreshHz >= 1 && gRefreshHz <= 240 ? gRefreshHz : kFBRefreshHz;
}
static inline uint32_t
recStep(void)
{
	return gRecStep >= 2 && gRecStep <= 8 ? gRecStep : 3;
}
#define REC_STEP        recStep()

/*
 * The panel's own refresh (boot-arg fb_scan, on by default; bsd/dev/board/adreno.c says where it is
 * read from). A command-mode panel: at each of its refreshes the display controller
 * reads this framebuffer out to it, top to bottom, in about half a refresh, and leaves it alone the
 * rest. Redwood's is a video one, read out all the time but its blanking (8.23 of 8.34 ms): a band then
 * has a refresh's time between its two readouts, the next band a line later. Without this its frames
 * were written whenever they came, and with frames coming faster than 60 a second the panel showed
 * bands of the frame before. Two things follow from knowing when:
 *   - the refresh told to the window server (the "vsync" of the user client below) is the panel's,
 *     not a timer of ours that drifts against it: a frame now and then shown twice and the next not
 *     at all is what such a drift looks like;
 *   - every band of rows of a frame is written only between the readout of it before (already
 *     read, the band may change) and the next (it must be done by then), all bands for the same
 *     next readout, the frame's target: that readout shows all of the new frame, none of it torn.
 * The model: a readout began at `start` (the counter said `frame`), they come every `period`, and a
 * line takes `line_ticks` to read out. It is kept up to date from the counters (scanObserve()).
 */
extern "C" bool hakios_display_scan_start(void);
extern "C" bool hakios_alioth_flip_ready(void);
extern "C" bool hakios_alioth_fast_requested(void);
extern "C" bool hakios_alioth_fast_start(void);
extern "C" uint32_t hakios_alioth_compare60(uint32_t *, uint64_t *);
extern "C" uint32_t hakios_alioth_period_us(void);
extern "C" void hakios_alioth_panel_quiesce(void);
extern "C" bool hakios_display_scan(uint32_t * frame, uint32_t * line);
extern "C" bool hakios_display_scan_video(void);
static TUNABLE(uint32_t, gScan, "fb_scan", 1);
/* fb_scan_lead=US: the first lead from a frame's start to its target, 1000 to 8000 microseconds (default 2000) */
static TUNABLE(uint32_t, gScanLeadUs, "fb_scan_lead", 2000);

struct panel_scan {
	bool            ok;
	uint32_t        lines;          /* lines a readout */
	uint64_t        line_ticks;     /* absolute time a line */
	uint64_t        period;         /* absolute time from one readout to the next */
	uint64_t        start;          /* when the latest readout seen began */
	uint32_t        frame;          /* ... and the frame counter during it */
	uint64_t        ref_start;      /* the first readout seen, for the period */
	uint32_t        ref_frame;
};
static struct panel_scan gPanel;
#define SCAN_MARGIN_US  250             /* kept between a band's writing and the readout of it */

static inline uint64_t
usToAbs(uint64_t us)
{
	uint64_t t;

	nanoseconds_to_absolutetime(us * NSEC_PER_USEC, &t);
	return t;
}

/* Read the counters once; while a readout is going on, it says exactly when it began. */
static void
scanObserve(void)
{
	uint32_t frame, line;
	uint64_t now;

	if (!gPanel.ok || !hakios_display_scan(&frame, &line)) {
		gPanel.ok = false;
		return;
	}
	now = mach_absolute_time();
	if (line < 8 || line > gPanel.lines) {
		return;                         /* between two readouts (the counter stands at 1) */
	}
	gPanel.start = now - (uint64_t) line * gPanel.line_ticks;
	gPanel.frame = frame;
	if (frame - gPanel.ref_frame >= 240) {   /* four seconds and more: the period, to a part in 10^5 */
		gPanel.period = (gPanel.start - gPanel.ref_start) / (frame - gPanel.ref_frame);
	}
}

/* The first readout to begin at `after` or later. */
static uint64_t
scanNextStart(uint64_t after)
{
	uint64_t start = gPanel.start, period = gPanel.period;

	if (after <= start) {
		return start;
	}
	return start + (after - start + period - 1) / period * period;
}

/*
 * Before rows [y0, y1) are written for the readout that begins at `target`: wait until the readout
 * before it has read them. Says false if it is too late for them to be in time (the readout of
 * them in `target` begun or about to): written then, the frame is torn there.
 */
static bool
scanWaitRows(int32_t y0, int32_t y1, uint64_t target)
{
	uint64_t open, now = mach_absolute_time(), margin = usToAbs(SCAN_MARGIN_US);

	if (target == 0 || y1 <= y0) {
		return true;
	}
	open = target - gPanel.period + (uint64_t) y1 * gPanel.line_ticks + margin;
	if (now < open && open - now < gPanel.period) {
		clock_delay_until(open);
		now = mach_absolute_time();
	}
	return now + margin < target + (uint64_t) y0 * gPanel.line_ticks;
}

/* ... and after: were they written in time? */
static inline bool
scanInTime(int32_t y0, uint64_t target)
{
	return target == 0 || mach_absolute_time() <= target + (uint64_t) y0 * gPanel.line_ticks;
}

struct rec_header {
	char     magic[8];              /* "RWREC003" */
	uint32_t width, height;
	uint32_t frames;
	uint32_t oldest;                /* the place of the oldest frame (rec_ring; 0 until the memory has once been full) */
	uint64_t began;                 /* when the first frame was recorded, in nanoseconds of the kernel's time */
};
struct rec_frame {
	uint64_t nanoseconds;           /* since the first frame of the recording */
};

extern "C" uint64_t loader_recording[3];        /* { physical address, bytes, kernel address }: osfmk/arm64/loader_return.c */

/*
 * The panel's light made in software (bsd/dev/board/backlight.c, backend soft: a machine whose panel's
 * light cannot be set, QEMU among them): the frame is drawn into a copy in memory (as with fb_double)
 * and darkened on its way to the panel, so that a new level can be shown at once from that copy, also
 * when no new frame comes.
 */
extern "C" bool hakios_backlight_soft(void);
extern "C" uint32_t hakios_backlight_dim(void);
extern "C" void hakios_backlight_set_redraw(void (*redraw)(void));

static inline uint32_t
dimPixel(uint32_t pixel, uint32_t dim)
{
	uint32_t rb = ((pixel & 0x00ff00ffu) * dim >> 8) & 0x00ff00ffu;
	uint32_t ga = (((pixel >> 8) & 0x00ff00ffu) * dim) & 0xff00ff00u;

	return rb | ga;
}

/* Rows from the copy in memory to the panel: as they are, or darkened (aligned 32-bit stores only). */
static void
toPanel(uint8_t * to, const uint8_t * from, size_t bytes)
{
	uint32_t dim = hakios_backlight_dim();

	if (dim >= 256) {
		memcpy(to, from, bytes);
		return;
	}
	volatile uint32_t * out = (volatile uint32_t *) to;
	const uint32_t * in = (const uint32_t *) from;

	for (size_t i = 0, n = bytes / 4; i < n; i++) {
		out[i] = dimPixel(in[i], dim);
	}
}

static uint32_t
swapWord(const uint8_t * swap, unsigned offset)
{
	uint32_t value;

	memcpy(&value, swap + offset, sizeof(value));
	return value;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

struct RowJob;

class IOMobileFramebuffer : public IOService
{
	OSDeclareDefaultStructors(IOMobileFramebuffer);

public:
	IOLock *        fLock;
	IOLock *        fFlipLock;
	/* Protected by fFlipLock. The service never takes a client lock. */
	struct fb_phase fPhase;
	bool            fPhaseActive;
	thread_call_t   fInfoSink;
	uint64_t        fInfoTime, fInfoDue;
	uint32_t        fInfoSwap;
	bool            fFlipQuiescing;
	uint8_t *       fBase;                  /* the boot framebuffer: the panel */
	uint8_t *       fBackBuffer;            /* RAM backbuffer for tear-free double buffering */
	IOBufferMemoryDescriptor * fBackBufferDescriptor;
	/*
	 * A frame of more than one layer is put together here, in RAM, and copied to the panel once (copyBackBuffer()):
	 * a layer over another reads what is under it, and read from the panel's memory -- device memory -- the frame of
	 * Maps' map under the window server's took 100-115 ms. Made the first time such a frame comes; fBackBuffer is this
	 * for that frame alone (fComposing), unless there is a back buffer anyway (fb_double, the soft backlight).
	 */
	uint8_t *       fComposeBuffer;
	IOBufferMemoryDescriptor * fComposeDescriptor;
	bool            fComposing;
	uint32_t        fPanelWidth, fPanelHeight, fRowBytes;
	uint32_t        fWidth, fHeight;        /* the display as user space sees it */
	MiniIOSurface * fDefaultSurface;
	uint32_t        fSwapID;
	uint32_t        fSwapsShown;
	uint64_t        fCadence[8];
	uint32_t        fLayersShown;           /* which layers the last swap had a surface in */
	bool            fGraphics;              /* the text console has been told to stop */
	/*
	 * A frame goes to the panel when the GPU is done with it: a thread of ours waits for that
	 * and copies it there, and whoever made the frame is back at the next one meanwhile. One
	 * frame waits at a time: the swap after it is held, in SwapEnd, until this one is being
	 * copied to the panel. Whoever draws is so at most two frames ahead of the panel, and
	 * needs a third surface to be that: CoreAnimation makes itself a new one for every frame.
	 * By default two frames may wait (boot-arg fb_queue=1: one, as before): CoreAnimation draws on a
	 * clock of its own, and a SwapEnd held past its next tick makes that tick late, the clock going
	 * on from there (rc.jobs.fps: 28% of the frames over 16.7 ms with two, 33% with one).
	 */
	IOLock *        fSwapLock;              /* around the next five */
	uint8_t         fSwap[SWAP_QUEUE][SWAP_SIZE];   /* the swaps on their way to the panel (fb_queue), from fSwapFirst on */
	MiniIOSurface * fSwapSurfaces[SWAP_QUEUE][SWAP_LAYERS]; /* ... their surfaces, held from SwapEnd on: their maker may let go of them */
	uint32_t        fSwapFresh[SWAP_QUEUE];         /* ... and the layers each one gave anew (its own SWAP_LAYERS_SET) */
	/*
	 * The layers as they stand. A swap gives the layers it sets and takes away those it clears; the others stay as the
	 * swap before left them -- the window server hands an app's Metal layer (Maps: VectorKit's drawable) to the display
	 * as layer 0 under its own frame, layer 1, then swaps layer 1 alone while the app's picture stands still. Each swap
	 * queued here is made whole from this: every layer's surface and rectangles, SWAP_LAYERS_SET all of them.
	 */
	uint8_t         fLayers[SWAP_SIZE];
	uint64_t        fSwapAt[SWAP_QUEUE], fShowAt, fGuardSince;
	int32_t         fSwapPid[SWAP_QUEUE], fShowPid;
	struct mini_event_sample fSwapEvent[SWAP_QUEUE], fShowEvent;
	uint32_t        fGuard;
	struct {
		uint64_t tid, queued;
		uint32_t waiting, fence;
	} fPairIn[SWAP_QUEUE], fPairOut;
	struct fb_pairs fPairs;
	struct {
		uint32_t seen[FB_ROLES], timeout[FB_ROLES], late[6];
		uint32_t drops, cpu, held, beforeShow, unknown, probes, sameRepeat, nextRepeat, pairs;
		uint32_t back, backKept, backTaken, backSame, backApart, backMost;  /* fb_swap_return */
		uint64_t maxUs, holdUs;
		int32_t swapPid, writePid, signaller;
		uint32_t events[ME_STATES], unchanged[ME_STATES];
	}               fStale;
	uint32_t        fShowFresh;                     /* show(): the layers the swap being shown gave anew */
	unsigned        fSwapFirst, fSwapsWaiting;
	/*
	 * ... and not whenever the GPU happens to be done, but on a beat of the refresh rate
	 * (boot-arg fb_beat=0: at once): frames then follow each other at an even pace whatever
	 * each took to draw, as long as there is one for every beat. The beat is this driver's own.
	 * (CoreAnimation does not go by the refresh notifications of this driver -- it never asks
	 * for them -- but by a clock of its own at the rate it reads here; and where the panel's
	 * scan is nobody can read: the display block's register clock is off.) It starts with a
	 * frame that comes later than a beat and a half after the one before -- the first after a
	 * pause, or every one of a renderer that does not keep up, the software one: such a frame
	 * is shown at once, a beat would only make it later still -- and gives way by an eighth of
	 * what a frame is early or late, so that frames are ready some six milliseconds before
	 * their beat: neither a slow one nor a quick one then lands on the wrong side of it.
	 */
	uint64_t        fBeat;                  /* the beat the last frame was shown on */
	uint64_t        fReady;                 /* when the last frame was ready to be shown */
	uint32_t        fStatOnBeat;            /* frames that waited for a refresh, and for how long together */
	uint64_t        fStatBeatWait;
	uint32_t        fStatSurfaces[8];       /* the first different surfaces the bottom layer was given */
	uint32_t        fStatHeld, fStatLost;   /* swaps that waited for the one before; that gave up waiting */
	uint64_t        fSwapTime;              /* when the last swap was handed over */
	uint32_t        fStatSwapsLate;         /* swaps that came more than a refresh and a quarter after the one before (and no pause) */
	/*
	 * The same three for IOReport (MiniIOReport.cpp), as a phone's display driver has them: a channel group
	 * "Display", subgroup "Swaps", in the Field category (counts worth keeping in the device's analytics). These are
	 * never set back to zero; the ones above are, at every line of statistics.
	 */
	IOSimpleReporter * fReporter;
	uint64_t        fReportLate, fReportLost;
	uint64_t        fStatWaiting;           /* how long frames waited for the GPU here */
	struct {
		uint32_t sid, drawn;
	}               fShown[SHOWN_SLOTS];    /* show(): the GPU submission each surface was last shown after */
	unsigned        fShownNext;
	uint32_t        fStatStale, fStatStaleShown; /* swaps of a surface not drawn again since shown; still not after SWAP_NEW_MS */
	/* how the display is doing: frames and time spent drawing them here since fStatSince */
	uint32_t        fStatFrames;
	uint64_t        fStatSince, fStatDrawing;
	/* ... and how evenly: the time from each frame to the next, counted by the millisecond (the last count: longer) */
	uint64_t        fLastFrame;
	uint32_t        fFrameTimes[FRAME_TIMES + 1], fFramePauses, fFrameLongest;
	/* ... and second by second ("fps:" lines, fb_fps=1, the default): the frames shown in it, the time they moved
	 * (the frame-to-frame times under FRAME_PAUSE), the longest of those, how many were over 20 ms (a refresh
	 * missed at 60 a second) and over 34 (two missed) */
	uint64_t        fSecStart, fSecMoving;
	uint32_t        fSecFrames, fSecMovingFrames, fSecLongest, fSecLate, fSecLate2;
	/* flipping (gFlip): the buffers, the pipe's and the control path's registers, which buffer is on the panel and which
	 * is flushed and not yet taken; how many flips, how many of them flushed over one not yet taken */
	uint8_t *       fFlipVirt[FLIP_BUFFERS];
	uint64_t        fFlipPhys[FLIP_BUFFERS];
	size_t          fFlipBytes;
	unsigned        fFlipCount, fFront, fPending;
	volatile uint32_t * fPipeRegs;
	volatile uint32_t * fCtlRegs;
	volatile uint32_t * fIntfRegs;
	uint32_t        fPipePhys, fCtlPhys, fIntfPhys;
	IOBufferMemoryDescriptor * fFlipMemory[FLIP_BUFFERS];
	struct fb_flush fFlush;
	struct fb_black *fBlack;
	thread_call_t fBlackCall;
	uint32_t fBlackSid, fBlackFence;
	void blackStart(void);
	void blackLatch(struct fb_black_event &e, uint64_t at);
	static void blackFired(thread_call_param_t self, thread_call_param_t unused);
	struct fb_health fHealth;
	struct fb_link fLink;
	const volatile uint32_t *fHealthDsi, *fHealthCc;
	uint32_t fHealthPeriod;
	uint64_t fHealthRead;
	volatile uint32_t *fHealthTop, *fHealthIntf, *fHealthLm;
	thread_call_t fHealthCall;
	uint64_t fHealthNext;
	bool fHealthStop;
	uint64_t fCompareAt;
	uint32_t fComparePeriod;
	bool fCompareStop;
	void compare60(void);
	void healthStart(void);
	void healthTick(void);
	static void healthFired(thread_call_param_t self, thread_call_param_t unused);
	bool            fAliothLatched;
	uint32_t        fAliothExpected, fAliothLatches, fAliothDirect;
	uint32_t        fAliothLastFrame;
	uint64_t        fAliothLastTime;
	/* swap numbers (SWAP_ID): of the frame show() has in hand, of the flush not yet taken, of what is on the panel (gSwapWait) */
	uint32_t        fShowingSwap, fPendingSwap;
	uint64_t        fIssueUs;
	uint32_t        fIssueFrame, fIssueLine;
	volatile uint32_t fPanelSwap;
	unsigned        fWaitSlots;
	bool swapWaitEnabled() const
	{
		if (gSwapWait != 2) return gSwapWait != 0;
		return fb_wait_enabled(gSwapWait, fFlush.alioth, gAliothFast, fScanoutOK && fFlipCount != 0,
		    fWaitSlots, fWidth, fHeight);
	}
	uint32_t        fSwapAsked, fSwapNotYet;        /* how often it was asked, and answered "not yet" */
	uint32_t        fStatFlips, fStatFlipsOver, fStatUnderruns, fFlipChecks, fStatFlushPending;
	/* scanout (gScanout): the window server's surface on the panel, or flushed and not yet taken (each held, and its
	 * shownReading up, so that no GPU work draws into it while the controller may fetch it); the pipe as the firmware left it,
	 * and whether it is set for a scaled surface now (of what size and stride) */
	MiniIOSurface * fFrontSurface;
	MiniIOSurface * fPendingSurface;
	MiniIOSurface * fFrontUpper;
	MiniIOSurface * fPendingUpper;
	struct fb_hwc   fHwc;
	struct fb_ubwc  fUbwc;
	volatile uint32_t *fUbwcMdss;
	bool            fUbwcStop;
	uint32_t        fUbwcFrames, fUbwcRefusals;
	void hwcStart(void);
	bool hwcPair(const uint8_t *swap, MiniIOSurface **surfaces, const struct mini_submit_stamp *stamps,
	    const uint32_t *prior, MiniIOSurface **held);
	static void releaseFront(MiniIOSurface *bottom, MiniIOSurface *upper);
	static void readPlanes(const uint8_t *swap, MiniIOSurface **surfaces, struct fb_plane_set &s);
	uint32_t        fPipeSaved[13];
	bool            fPipeScaled, fStrideOnly, fScanoutOK;
	uint32_t        fScaledW, fScaledH, fScaledStride;
	uint32_t        fStatScanned, fStatFlushLate;
	struct fb_plane_stats fPlanes;         /* seen by the presenter, including attempts rejected by the guard */
	uint32_t fPlaneShapes;
	uint64_t fPlaneBucket;
	void countPlanes(const uint8_t *swap, MiniIOSurface **surfaces);
	struct fb_rotation fRotation;           /* presenter thread only */
	/* boot-arg fb_diff=1: which pixels of the panel each frame changed (it costs: the panel's memory is slow to read) */
	bool            fDiff;
	uint64_t        fDiffPixels;
	uint32_t        fDiffLeft, fDiffTop, fDiffRight, fDiffBottom;
	/* the screen recording, if one was asked for */
	bool            fOver;                  /* fb_yuv: the layer drawn now goes over what is there, by its alpha */
	uint32_t *      fColumn;                /* drawLayer(): source column for every panel column */
	uint16_t *      fColumnWeight;          /* ... with fb_filter: how much of the column after it, of 256 */
	uint32_t *      fBlendRow;              /* ... and a row of the picture blended from two (fBlendRowSize pixels) */
	uint32_t        fBlendRowSize;
	uint8_t *       fRecBase;
	IOBufferMemoryDescriptor * fRecMemory;  /* (whose bytes those are: kept for as long as the kernel runs, the loader reads them after) */
	uint64_t        fRecSize, fRecUsed;
	uint64_t        fFirstFrame, fRecFirst; /* when the first frame was shown, and the first recorded */
	bool            fRecDone;
	bool            fRecWrapped;            /* (rec_ring) the memory has been full once: frames go over the oldest */

	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
	void publishModes(void);
	MiniIOSurface * defaultSurface(void);
	void present(const uint8_t * swap, struct mini_event_sample sample, uint64_t entered);
	bool show(const uint8_t * swap, MiniIOSurface ** surfaces);
	void releaseConsole(void);
	bool wholePage(const uint8_t * swap, MiniIOSurface * s);
	enum fb_scan_role scanRole(MiniIOSurface * s);
	void returnLook(MiniIOSurface * s);
	void swapReport(void);
	void swapPair(MiniIOSurface *s, uint64_t began, uint32_t first, const struct mini_submit_stamp *stamp);
	void discardSwap(uint64_t began);
	IOReturn swapWait(uint32_t swap, uint32_t options);
	void presenter(void);
	static void presenterMain(void * self, wait_result_t result);
	void reportFrameTimes(void);
	void drawLayer(MiniIOSurface * s, const int32_t * src, const int32_t * dst);
	bool drawYUV(MiniIOSurface * s, const int32_t * src, const int32_t * dst);
	void drawRows(const struct RowJob * job, int32_t y0, int32_t y1, uint32_t * blendRow);
	void drawShare(const struct RowJob * job, unsigned share, uint32_t * blendRow);
	static void helperMain(void * self, wait_result_t result);
	void copyBackBuffer(void);
	void redrawForLight(void);
	static void lightChanged(void);
	static void lightCall(thread_call_param_t self, thread_call_param_t unused);
	thread_call_t   fLightCall;             /* (backend soft) the copy shown again at a new light */
	/* the scaling shared out (fb_threads): fThreads drawers, the presenter and fThreads - 1 helpers */
	unsigned        fThreads;
	IOLock *        fHelperLock;
	const struct RowJob * fHelperJob;
	uint64_t        fHelperGeneration;
	unsigned        fHelpersBusy, fHelpersStarted;
	uint32_t *      fHelperBlend[7];
	/* the panel's readout this frame is written for (0: no model, write at once), and how far ahead */
	uint64_t        fScanTarget, fScanLastTarget;
	uint64_t        fScanLead;
	volatile uint32_t fScanLate;            /* bands of the frame written too late for their readout */
	uint32_t        fScanCleanFrames, fStatScanLate, fStatScanFrames;
	void scanCalibrate(void);
	void record(MiniIOSurface * s);
	void flipStart(void);
	bool flushAddress(uint64_t address, uint32_t upper = 0, bool restore = false, uint32_t meta = 0);
	void aliothStop(void);
	void aliothDisableLocked(void);
	void aliothRecover(void);
	bool aliothLatch(uint64_t address);
	bool flipTaken(void);
	MiniIOSurface * acceptFlip(MiniIOSurface **upper);
	unsigned flipBack(void);
	void pollFlipSettle(void);
	uint32_t swapsWaiting(void) const { return __atomic_load_n(&fSwapsWaiting, __ATOMIC_RELAXED); }
	enum fb_flip_action checkFlip(unsigned waited);
	void flipSettle(void);
	void flipShow(unsigned buffer, uint32_t sid = 0, uint32_t fence = 0);
	void flipShowSurface(MiniIOSurface * s, uint64_t address, MiniIOSurface **pair, uint32_t fence);
	void pipeWrite(uint32_t offset, uint32_t value, const char * name);
	void pipeScaled(MiniIOSurface * s);
	void pipeUnscaled(void);
	MiniIOSurface * scanoutOf(const uint8_t * swap, MiniIOSurface ** surfaces, uint64_t * address);
public:
	void flipQuiesce(void);
	virtual IOReturn configureReport(IOReportChannelList * channels, IOReportConfigureAction action, void * result,
	    void * destination) APPLE_KEXT_OVERRIDE;
	virtual IOReturn updateReport(IOReportChannelList * channels, IOReportUpdateAction action, void * result,
	    void * destination) APPLE_KEXT_OVERRIDE;
private:
	void startReporting(void);
};

OSDefineMetaClassAndStructors(IOMobileFramebuffer, IOService);

#define kReportSwapsShown       IOREPORT_MAKEID('S', 'w', 'a', 'p', 's', ' ', ' ', ' ')
#define kReportSwapsLate        IOREPORT_MAKEID('S', 'w', 'a', 'p', 'L', 'a', 't', 'e')
#define kReportSwapsLost        IOREPORT_MAKEID('S', 'w', 'a', 'p', 'L', 'o', 's', 't')

void
IOMobileFramebuffer::startReporting(void)
{
	fReporter = IOSimpleReporter::with(this, kIOReportCategoryField, kIOReportUnitEvents);
	if (fReporter == NULL) {
		return;
	}
	fReporter->addChannel(kReportSwapsShown, "Swaps shown");
	fReporter->addChannel(kReportSwapsLate, "Swaps late");
	fReporter->addChannel(kReportSwapsLost, "Swaps given up");
	if (IOReportLegend::addReporterLegend(this, fReporter, "Display", "Swaps") != kIOReturnSuccess) {
		OSSafeReleaseNULL(fReporter);
	}
}

IOReturn
IOMobileFramebuffer::configureReport(IOReportChannelList * channels, IOReportConfigureAction action, void * result,
    void * destination)
{
	IOReturn ret = IOService::configureReport(channels, action, result, destination);

	if (fReporter != NULL) {
		(void) fReporter->configureReport(channels, action, result, destination);
	}
	return ret;
}

IOReturn
IOMobileFramebuffer::updateReport(IOReportChannelList * channels, IOReportUpdateAction action, void * result,
    void * destination)
{
	IOReturn ret = IOService::updateReport(channels, action, result, destination);

	if (fReporter != NULL) {
		fReporter->setValue(kReportSwapsShown, (int64_t) fSwapsShown);
		fReporter->setValue(kReportSwapsLate, (int64_t) fReportLate);
		fReporter->setValue(kReportSwapsLost, (int64_t) fReportLost);
		(void) fReporter->updateReport(channels, action, result, destination);
	}
	return ret;
}

static IOMobileFramebuffer * gLightFramebuffer;      /* (backend soft) whom a new light is shown by */

static void
setNumber(OSDictionary * dict, const char * key, uint64_t value)
{
	OSNumber * n = OSNumber::withNumber(value, 32);

	if (n != NULL) {
		dict->setObject(key, n);
		n->release();
	}
}

/*
 * The modes of the display, the way CoreAnimation reads them (the properties TimingElements
 * and ColorElements; without a mode it draws nothing). One timing, the panel's size at
 * 60 Hz (boot-arg fb_hz=N: at N), with one colour mode, 8-bit RGB. The identifiers are what "the current mode"
 * (block 0x40) answers with.
 */
#define kFBTimingID     1
#define kFBColorID      1

void
IOMobileFramebuffer::publishModes(void)
{
	/*
	 * Darwin 26 takes the modes the way a real phone's display driver lays them out (an M1's AppleCLCD2,
	 * read with ioreg, is the model here): besides the attributes, each element carries its binary
	 * description (ElementData), and the timing says it is the preferred one. With only the attributes
	 * Darwin 16.5 was content; Darwin 26 found no preferred mode ("preferred mode (0 x 0)", current mode
	 * 16383 x 16383) and never drew. The porches are made up, the pixel clock follows from them.
	 */
	const uint32_t hz = refreshHz();
	const uint32_t hSync = 32, hBack = 42, hFront = 8, vSync = 8, vBack = 42, vFront = 32;
	const uint32_t hTotal = fWidth + hSync + hBack + hFront, vTotal = fHeight + vSync + vBack + vFront;
	const uint64_t pixelClock = (uint64_t) hTotal * vTotal * hz;
	const uint32_t lineRate = (uint32_t) (((pixelClock << 16) / hTotal) / 1000);     /* kHz, 16.16 */
	const uint32_t frameRate = hz << 16;                                            /* Hz, 16.16 */
	uint32_t timingData[20] = {
		0, hTotal, fWidth, hSync, hBack, hFront, lineRate, 1, 0,
		vTotal, fHeight, vSync, vBack, vFront, frameRate, 1, 0,
		(uint32_t) pixelClock, 13, 0,
	};
	uint8_t colorData[32] = { 8 };
	OSDictionary * timing = OSDictionary::withCapacity(24);
	OSDictionary * horizontal = OSDictionary::withCapacity(9);
	OSDictionary * vertical = OSDictionary::withCapacity(9);
	OSDictionary * color = OSDictionary::withCapacity(12);
	OSDictionary * refresh = OSDictionary::withCapacity(6);
	OSDictionary * attributes = OSDictionary::withCapacity(1);
	OSDictionary * product = OSDictionary::withCapacity(1);
	OSArray * timings = OSArray::withCapacity(1);
	OSArray * colors = OSArray::withCapacity(1);
	OSArray * none = OSArray::withCapacity(1);
	OSData * data;
	uint64_t frameTicks;

	if (timing == NULL || horizontal == NULL || vertical == NULL || color == NULL || refresh == NULL ||
	    attributes == NULL || product == NULL || timings == NULL || colors == NULL || none == NULL) {
		goto out;                       /* (what was made is let go again) */
	}
	colorData[12] = 16;                                     /* colorimetry */
	setNumber(color, "ID", kFBColorID);
	setNumber(color, "ElementType", 1);
	setNumber(color, "StandardType", 0);
	setNumber(color, "PixelEncoding", 0);                   /* RGB 4:4:4 */
	setNumber(color, "Depth", 8);
	setNumber(color, "Colorimetry", 16);
	setNumber(color, "EOTF", 0);
	setNumber(color, "DynamicRange", 0);
	setNumber(color, "SupportsDSC", 0);
	setNumber(color, "Score", 240999);
	color->setObject("IsVirtual", kOSBooleanFalse);
	if ((data = OSData::withBytes(colorData, sizeof(colorData))) != NULL) {
		color->setObject("ElementData", data);
		data->release();
	}
	colors->setObject(color);

	setNumber(horizontal, "Active", fWidth);
	setNumber(horizontal, "Total", hTotal);
	setNumber(horizontal, "SyncWidth", hSync);
	setNumber(horizontal, "BackPorch", hBack);
	setNumber(horizontal, "FrontPorch", hFront);
	setNumber(horizontal, "SyncPolarity", 1);
	setNumber(horizontal, "PixelRepetition", 0);
	setNumber(horizontal, "SyncRate", lineRate);
	setNumber(horizontal, "PreciseSyncRate", lineRate);
	setNumber(vertical, "Active", fHeight);
	setNumber(vertical, "Total", vTotal);
	setNumber(vertical, "SyncWidth", vSync);
	setNumber(vertical, "BackPorch", vBack);
	setNumber(vertical, "FrontPorch", vFront);
	setNumber(vertical, "SyncPolarity", 1);
	setNumber(vertical, "PixelRepetition", 0);
	setNumber(vertical, "SyncRate", frameRate);
	setNumber(vertical, "PreciseSyncRate", frameRate);
	setNumber(timing, "ID", kFBTimingID);
	setNumber(timing, "ElementType", 0);
	setNumber(timing, "StandardType", 0);
	setNumber(timing, "TimingType", 3);
	setNumber(timing, "ScanInformation", 0);
	setNumber(timing, "Score", 16346);
	setNumber(timing, "AspectRatio", 13);
	setNumber(timing, "PreciseAspectRatio", (uint64_t) fWidth * 65536 / fHeight);
	setNumber(timing, "ValidPixelEncodings", 1);
	setNumber(timing, "MinimumVariableRefreshRate", 0);
	setNumber(timing, "MaximumVariableRefreshRate", 0);
	timing->setObject("IsPreferred", kOSBooleanTrue);
	timing->setObject("IsVirtual", kOSBooleanFalse);
	timing->setObject("IsOverscanned", kOSBooleanFalse);
	timing->setObject("IsInterlaced", kOSBooleanFalse);
	timing->setObject("IsSplit", kOSBooleanFalse);
	timing->setObject("IsPromoted", kOSBooleanFalse);
	timing->setObject("HorizontalAttributes", horizontal);
	timing->setObject("VerticalAttributes", vertical);
	timing->setObject("ColorModes", colors);
	timing->setObject("DiscreteMediaRefreshRates", none);
	timing->setObject("UnsafeColorElementIDs", none);
	timing->setObject("DSCRequiredColorElementIDs", none);
	if ((data = OSData::withBytes(timingData, sizeof(timingData))) != NULL) {
		timing->setObject("ElementData", data);
		data->release();
	}
	timings->setObject(timing);

	setProperty("TimingElements", timings);
	setProperty("ColorElements", colors);
	setProperty("DPTimingModeId", kFBTimingID, 32);
	setProperty("DisplayWidth", fWidth, 32);
	setProperty("DisplayHeight", fHeight, 32);
	setProperty("PixelClock", pixelClock, 64);
	attributes->setObject("ProductAttributes", product);
	setProperty("DisplayAttributes", attributes);
	nanoseconds_to_absolutetime(NSEC_PER_SEC / hz, &frameTicks);
	setNumber(refresh, "displayMinRefreshInterval", (1ULL << 32) / hz);
	setNumber(refresh, "displayMaxRefreshInterval", (1ULL << 32) / hz);
	setNumber(refresh, "displayMinRefreshIntervalMachTime", frameTicks);
	setNumber(refresh, "displayMaxRefreshIntervalMachTime", frameTicks);
	setNumber(refresh, "displayRefreshStep", 0);
	setNumber(refresh, "displayRefreshStepMachTime", 0);
	setProperty("IOMFBDisplayRefresh", refresh);
out:
	OSSafeReleaseNULL(timings);
	OSSafeReleaseNULL(colors);
	OSSafeReleaseNULL(none);
	OSSafeReleaseNULL(timing);
	OSSafeReleaseNULL(horizontal);
	OSSafeReleaseNULL(vertical);
	OSSafeReleaseNULL(color);
	OSSafeReleaseNULL(refresh);
	OSSafeReleaseNULL(attributes);
	OSSafeReleaseNULL(product);
}

bool
IOMobileFramebuffer::start(IOService * provider)
{
	thread_t thread;

	if (!IOService::start(provider)) {
		return false;
	}
	if (vinfo.v_baseaddr == 0 || vinfo.v_width == 0 || vinfo.v_height == 0 || vinfo.v_depth != 32) {
		IOLog("MiniIOMobileFramebuffer: no usable boot framebuffer (%ux%u, depth %u)\n", vinfo.v_width, vinfo.v_height,
		    vinfo.v_depth);
		return false;
	}
	fLock = IOLockAlloc();
	fFlipLock = IOLockAlloc();
	fSwapLock = IOLockAlloc();
	bzero(&fPlanes, sizeof(fPlanes));
	bzero(&fHwc, sizeof(fHwc));
	fFrontUpper = fPendingUpper = NULL;
	fPlaneShapes = 0;
	fPlaneBucket = 0;
	bzero(fLayers, sizeof(fLayers));        /* no layer yet */
	if (kernel_thread_start(&IOMobileFramebuffer::presenterMain, this, &thread) != KERN_SUCCESS) {
		IOLog("MiniIOMobileFramebuffer: no thread to put frames on the panel with\n");
		return false;
	}
	thread_set_thread_name(thread, "frames to the panel");
	thread_deallocate(thread);
	fThreads = gThreads >= 1 && gThreads <= 8 ? gThreads : 1;
	if (gSmallCores && hakios_slow_cores() >= 2 && fThreads > hakios_slow_cores()) {
		fThreads = hakios_slow_cores();
	}
	fHelperLock = IOLockAlloc();
	for (unsigned i = 0; i + 1 < fThreads; i++) {
		if (kernel_thread_start(&IOMobileFramebuffer::helperMain, this, &thread) != KERN_SUCCESS) {
			fThreads = i + 1;
			break;
		}
		thread_set_thread_name(thread, "frames to the panel: a helper");
		thread_deallocate(thread);
	}
	fBase = (uint8_t *) vinfo.v_baseaddr;
	fPanelWidth = vinfo.v_width;
	fPanelHeight = vinfo.v_height;
	fRowBytes = vinfo.v_rowbytes;
	uint32_t width = kFBDefaultWidth, height = kFBDefaultHeight, ownScale = kFBDefaultScale;
	uint64_t loaderShot = 0;
	{
		IORegistryEntry * chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
		OSData * size = chosen ? OSDynamicCast(OSData, chosen->getProperty("display-size")) : NULL;
		OSData * scale = chosen ? OSDynamicCast(OSData, chosen->getProperty("display-scale")) : NULL;
		OSData * shot = chosen ? OSDynamicCast(OSData, chosen->getProperty(SCAN_SHOT_PROPERTY)) : NULL;
		if (shot && shot->getLength() == sizeof(loaderShot)) memcpy(&loaderShot, shot->getBytesNoCopy(), sizeof(loaderShot));

		if (size != NULL && size->getLength() == 2 * sizeof(uint32_t)) {
			const uint32_t * pixels = (const uint32_t *) size->getBytesNoCopy();
			width = pixels[0];
			height = pixels[1];
		}
		if (scale != NULL && scale->getLength() == sizeof(uint32_t) && *(const uint32_t *) scale->getBytesNoCopy() != 0) {
			ownScale = *(const uint32_t *) scale->getBytesNoCopy();
		}
		OSSafeReleaseNULL(chosen);
	}
	if (gFBWidth != kFBNotGiven) {
		width = gFBWidth;
	}
	if (gFBHeight != kFBNotGiven) {
		height = gFBHeight;
	}
	fWidth = width ? width : fPanelWidth;
	fHeight = height ? height : fPanelHeight;
	if (gFBScale != 0 && gFBScale != ownScale) {
		static const char * const places[][2] = { { "/chosen", "display-scale" }, { "/product", "artwork-scale-factor" } };
		uint32_t scale = gFBScale;

		fWidth = fWidth / ownScale * scale;
		fHeight = fHeight / ownScale * scale;
		/* what the loader's device tree says about the scale is where MobileGestalt has it from */
		for (unsigned i = 0; i < sizeof(places) / sizeof(places[0]); i++) {
			IORegistryEntry * node = IORegistryEntry::fromPath(places[i][0], gIODTPlane);

			if (node != NULL) {
				node->setProperty(places[i][1], &scale, sizeof(scale));
				node->release();
			}
		}
	}
	fColumn = IONewZero(uint32_t, fPanelWidth);
	fColumnWeight = IONewZero(uint16_t, fPanelWidth);
	fDiff = gDiff != 0;
	fDiffLeft = fDiffTop = ~0u;
	printf("MiniIOMobileFramebuffer: display %ux%u on a panel of %ux%u (%u bytes per row)\n", fWidth, fHeight,
	    fPanelWidth, fPanelHeight, fRowBytes);
	if (gSwapGuard == 1 || gSwapGuard == 2) {
		const struct hakios_board *board = hakios_board();
		if (board && board->name && !strcmp(board->name, "alioth")) {
			fGuard = gSwapGuard;
			if (fGuard == 2 && (gHwc == 1 || gHwc == 2)) {
				__atomic_store_n(&gMiniCheckPair, true, __ATOMIC_RELEASE);
			}
			__atomic_store_n(&gMiniTraceSubmits, true, __ATOMIC_RELAXED);
			IOLog("fb-stale: armed mode=%u bound_ms=%u\n", fGuard, SWAP_NEW_MS);
		}
	}
	/* A versioned /chosen property belongs to the running loader. The
	 * boot line is neither evidence of a matching loader nor of 120 Hz. */
	const bool automatic = gUbwc == 2;
	gUbwcAuto = automatic && loaderShot == SCAN_SHOT_MAGIC;
	flipStart();
	if (gUbwc && !automatic && !fUbwc.saved) {
		IOLog("fb-ubwc: refused mode=%u hwc=%u guard=%u native=%u slots=%u, keeping linear\n",
		    gUbwc, gHwc, fGuard, gAliothNative, fWaitSlots);
	}
	if (fFlipCount != 0) {
		gFlipping = this;
		/* Exercise both directions before the first timing change. The alternate is a copy
		 * of the boot frame. No surface has been published or handed to the pipe yet. */
		if (fFlush.alioth && fFlipCount == 2 && (fUbwc.saved || hakios_alioth_fast_requested())) {
			if (aliothLatch(fFlipPhys[1]) && aliothLatch(fFlipPhys[0])) {
				/* A compressed first frame cannot establish the normal copy latch. */
				if (fUbwc.saved && !gUbwcAuto) {
					fAliothLatched = true;
					IOLog("fb-ubwc: armed slots=4 v=1 map_kib=%u flags=%u pitch=%u/%u, CPU access refused\n",
					    FB_UBWC_MAP >> 10, FB_UBWC_META, FB_UBWC_PITCH, FB_UBWC_META_PITCH);
				}
				if (hakios_alioth_fast_requested()) gAliothFast = hakios_alioth_fast_start();
			} else {
				IOLog("MiniIOMobileFramebuffer: alioth: failed 60 Hz latch trial, no timing change\n");
				aliothStop();
			}
		}
	}
	if (gVsyncLock == 1) {
		fPhaseActive = fb_phase_start(&fPhase, gVsyncLock,
		    fFlush.alioth && fFlipLock && gAliothFast && fFlipCount, hakios_alioth_period_us());
		IOLog("fb-vsync: active=%u period=%u nominal=%u delay=%u!\n", fPhaseActive, fPhase.period,
		    refreshHz(), FB_PHASE_DELAY_US);
	}
	const struct hakios_board *scanBoard = hakios_board();
	if (automatic && scanBoard && scanBoard->name && !strcmp(scanBoard->name, "alioth")) {
		const char *reason = fb_ubwc_auto_refusal(loaderShot, gAliothFast, fWaitSlots,
		    fFlipCount == 2 && fScanoutOK, fUbwc.saved);
		if (!reason) {
			fAliothLatched = true; /* both linear latch trials succeeded before 120 Hz */
			if (MiniIOSurfaceScanoutReady())
				IOLog("fb-ubwc: auto verified=120 slots=4 loader=1 awaiting engine ABI\n");
			else reason = "early linear allocation";
		}
		if (reason)
			IOLog("fb-ubwc: linear reason=%s fast=%u slots=%u hwc=%u guard=%u native=%u\n",
			    reason, (unsigned)gAliothFast, fWaitSlots, gHwc, fGuard, gAliothNative);
	}
	if (gPlanes == 1 && fFlush.alioth) {
		IOLog("fb-planes: observing %ux%u slots=%u direct=%u hz=%u!\n", (unsigned)fWidth, (unsigned)fHeight,
		    fWaitSlots, (unsigned)fScanoutOK, refreshHz());
	}
	if (gSwapWait == 2 && fFlush.alioth) {
		IOLog("MiniIOMobileFramebuffer: swap policy 2 active=%u slots=%u fast=%u direct=%u %ux%u\n",
		    (unsigned)swapWaitEnabled(), fWaitSlots, (unsigned)gAliothFast, (unsigned)fScanoutOK,
		    (unsigned)fWidth, (unsigned)fHeight);
	}
	/* (the frame: rows of 4 bytes a pixel, padded to 64 bytes as IOSurface pads them, and a little to spare) */
	fScanLead = usToAbs(gScanLeadUs >= 1000 && gScanLeadUs <= 8000 ? gScanLeadUs : 2000);
	if (gScan) {
		scanCalibrate();
	}
	if (gDoubleBuffer || hakios_backlight_soft()) {
		vm_size_t backBufferSize = (vm_size_t) fPanelHeight * fRowBytes;
		IOBufferMemoryDescriptor * memory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
		    kIODirectionInOut, backBufferSize, 64);
		if (memory != NULL) {
			fBackBufferDescriptor = memory;
			fBackBuffer = (uint8_t *) memory->getBytesNoCopy();
			bzero(fBackBuffer, backBufferSize);
			IOLog("MiniIOMobileFramebuffer: backbuffer allocated (%u KB) for double buffering\n",
			    (unsigned) (backBufferSize >> 10));
		} else {
			IOLog("MiniIOMobileFramebuffer: backbuffer allocation failed, using direct framebuffer\n");
			fBackBuffer = NULL;
			fBackBufferDescriptor = NULL;
		}
	} else {
		fBackBuffer = NULL;
		fBackBufferDescriptor = NULL;
	}
	if (fBackBuffer != NULL && hakios_backlight_soft()) {
		fLightCall = thread_call_allocate(&IOMobileFramebuffer::lightCall, this);
		gLightFramebuffer = this;
		hakios_backlight_set_redraw(&IOMobileFramebuffer::lightChanged);
		IOLog("MiniIOMobileFramebuffer: the panel's light is made here (hw.backlight, backend soft)\n");
	}

	if (gRecSeconds != 0) {
		/* one piece of physical memory: the loader will send it over USB as it lies */
		IOBufferMemoryDescriptor * memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIODirectionInOut | kIOMemoryPhysicallyContiguous, (mach_vm_size_t) gRecMegabytes << 20, ~0ULL);

		if (memory != NULL) {
			struct rec_header * header = (struct rec_header *) memory->getBytesNoCopy();

			fRecMemory = memory;
			fRecBase = (uint8_t *) header;
			fRecSize = (uint64_t) gRecMegabytes << 20;
			fRecUsed = sizeof(*header);
			bzero(header, sizeof(*header));
			memcpy(header->magic, "RWREC003", 8);
			header->width = fWidth / REC_STEP;
			header->height = fHeight / REC_STEP;
			loader_recording[0] = memory->getPhysicalSegment(0, NULL);
			loader_recording[1] = fRecUsed;
			loader_recording[2] = (uint64_t) (uintptr_t) fRecBase;
			IOLog("MiniIOMobileFramebuffer: recording %u s of the screen at %ux%u from second %u, into %u MB at %#llx%s\n",
			    gRecSeconds, header->width, header->height, gRecStart, gRecMegabytes, loader_recording[0],
			    gRecRing ? ", the last of it kept (rec_ring)" : "");
		} else {
			IOLog("MiniIOMobileFramebuffer: no memory for a recording of %u MB\n", gRecMegabytes);
		}
	}

	setProperty(kIOUserClientClassKey, "IOMobileFramebufferUserClient");
	/* for who draws with the GPU (userland/src/eagl.c): a frame need not be waited for before it is handed over */
	setProperty("HakiosWaitsForGPU", kOSBooleanTrue);
	publishModes();
	if (gHwc && fFlush.alioth && !gUbwc) hwcStart();
	setName("disp0");
	startReporting();
	if (gCompare60) {
		if (gCompare60 >= 10 && gCompare60 <= 3600 && fFlush.alioth && gAliothFast &&
		    fFlipCount == 2 && fFlipLock && fScanoutOK && fWaitSlots == 4 && !gHwc && !fPhaseActive &&
		    !fRecBase && !fDiff && gAliothNative == 1 && fGuard == 2) {
			fCompareAt = micros(mach_absolute_time()) + gCompare60 * 1000000ull;
			IOLog("alioth-panel: compare60 armed after=%u s, panel only, MDP400 published=120\n", gCompare60);
		} else {
			IOLog("alioth-panel: compare60 refused after=%u fast=%u phase=%u hwc=%u\n",
			    gCompare60, (unsigned)gAliothFast, (unsigned)fPhaseActive, gHwc);
		}
	}
	blackStart();
	healthStart();
	registerService();
	return true;
}

/* Keep a small copy of the frame that is about to be shown (the surface is the whole screen). */

/* physical memory outside the kernel's (registers, the firmware's reservation) mapped for good, its address or NULL */
static void *
mapPhysical(uint64_t phys, uint64_t length, IOOptionBits cache)
{
	IOMemoryDescriptor * md = IOMemoryDescriptor::withAddressRange(phys, length, kIODirectionInOut | kIOMemoryMapperNone, NULL);
	IOMemoryMap * map = md != NULL ? md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | cache) : NULL;

	OSSafeReleaseNULL(md);
	return map != NULL ? (void *) map->getVirtualAddress() : NULL;     /* (the map is kept: never released) */
}

extern "C" {
extern unsigned long gPhysBase;
extern uint64_t hakios_normal_nc_lo, hakios_normal_nc_hi;
extern boolean_t pmap_valid_page(ppnum_t pn);
}

/* The memory belongs to the loader for its entire lifetime, outside XNU's RAM.
 * Reserve only the exact range in use. The WCOMB pmap patch selects Normal NC
 * for this interval so ordinary pixel stores and zero-fill are valid here. */
static uint8_t *
aliothPool(const struct hakios_board *board, size_t length, uint32_t slot)
{
	/* Match zap_region() in adreno.c for firmware with a different layout.
	 *   soc_pil_gpu=ADDRESS       exclude the overridden zap shader region from scanout
	 *   soc_pil_gpu_size=BYTES    check the full size the GPU driver uses
	 */
	uint64_t zap = board->gpu.zap_memory;
	uint32_t zapSize = board->gpu.zap_memory_size;
	PE_parse_boot_argn("soc_pil_gpu", &zap, sizeof(zap));
	PE_parse_boot_argn("soc_pil_gpu_size", &zapSize, sizeof(zapSize));
	if (!fb_alioth_pool_ok(board, PE_boot_args(), gPhysBase, length, slot, zap, zapSize) ||
	    hakios_normal_nc_lo || hakios_normal_nc_hi) {
		IOLog("MiniIOMobileFramebuffer: alioth: no exclusive low DMA pool, XNU at %#lx\n", gPhysBase);
		return NULL;
	}
	const uint64_t first = fb_alioth_pool_base(slot), end = fb_alioth_pool_limit(slot, length);
	if (!end) {
		return NULL;
	}
	for (uint64_t pa = first; pa < end; pa += PAGE_SIZE) {
		if (pmap_valid_page((ppnum_t)(pa >> PAGE_SHIFT))) {
			IOLog("MiniIOMobileFramebuffer: alioth: pool overlaps managed RAM\n");
			return NULL;
		}
	}
	hakios_normal_nc_lo = first;
	hakios_normal_nc_hi = end;
	uint8_t *base = (uint8_t *)mapPhysical(first, end - first, kIOMapWriteCombineCache);
	if (base == NULL) {
		hakios_normal_nc_lo = hakios_normal_nc_hi = 0;
		return NULL;
	}
	IOLog("MiniIOMobileFramebuffer: alioth: loader pool %#llx to %#llx for the display\n",
	    (unsigned long long)first, (unsigned long long)end);
	return base;
}

/*
 * Flipping's buffers and registers (gFlip), once the panel's geometry is known. Off -- frames written into the one buffer
 * as before -- unless the board names the pipe, the control path and the reservation, and the pipe is seen fetching the
 * firmware's framebuffer (so that what is written there is what this driver takes it for).
 */
void
IOMobileFramebuffer::flipStart(void)
{
	const struct hakios_board * board = hakios_board();
	size_t frame;
	unsigned count;

	fFront = 0;
	fPending = FLIP_NONE;
	if (!gFlip || vinfo.v_physaddr == 0 || !fb_flush_for_board(board, gAliothFlip, &fFlush)) {
		return;
	}
	/* Do not let adding the pipe to the board table turn on the video-panel path for alioth. The
	 * board probe must have seen the firmware's command-mode path, with TE and transfers in step. */
	if (fFlush.alioth && (!gScan || fFlipLock == NULL ||
	    !fb_alioth_boot(vinfo.v_physaddr, fPanelWidth, fPanelHeight, fRowBytes, gRefreshHz) ||
	    !hakios_alioth_flip_ready())) {
		IOLog("MiniIOMobileFramebuffer: alioth: no verified 60 Hz command scan, keeping the firmware buffer\n");
		return;
	}
	/* the display block's registers have a clock only once it is turned on (the firmware takes it away: a read of the
	 * pipe without it was an SError, 205615-run.log): the panel scan's own start turns it on, as display_probe does */
	if (!hakios_display_scan_start()) {
		IOLog("MiniIOMobileFramebuffer: flipping: the display block's registers have no clock: off\n");
		return;
	}
	if (fFlush.alioth && hakios_display_scan_video()) {
		return;
	}
	frame = ((size_t) fPanelHeight * fRowBytes + 0xfffff) & ~(size_t) 0xfffff;
	count = (unsigned) (board->display.flip_region / frame);
	count = count > FLIP_BUFFERS ? FLIP_BUFFERS : count;
	if (count < 2) {
		IOLog("MiniIOMobileFramebuffer: flipping: the reservation of %#x bytes holds %u frames of %zu: off\n", board->display.flip_region,
		    count, frame);
		return;
	}
	fPipeRegs = (volatile uint32_t *) mapPhysical(board->display.scanout_pipe, 0x1000, kIOMapInhibitCache);
	fCtlRegs = (volatile uint32_t *) mapPhysical(board->display.ctl0, 0x1000, kIOMapInhibitCache);
	fPipePhys = board->display.scanout_pipe;
	fCtlPhys = board->display.ctl0;
	fIntfPhys = board->display.intf;
	if (fPipeRegs == NULL || fCtlRegs == NULL) {
		IOLog("MiniIOMobileFramebuffer: flipping: the pipe's or the control path's registers not mapped: off\n");
		return;
	}
	{
		hakios_mmio_watch("the scanout pipe's SRC0_ADDR", fPipePhys + SSPP_SRC0_ADDR);
		const uint32_t fetched = fPipeRegs[SSPP_SRC0_ADDR / 4];
		hakios_mmio_watch(NULL, 0);

		if (fetched != (uint32_t) vinfo.v_physaddr) {
			IOLog("MiniIOMobileFramebuffer: flipping: the pipe at %#x fetches %#x, not the framebuffer at %#llx: off\n",
			    board->display.scanout_pipe, fetched, (unsigned long long) vinfo.v_physaddr);
			return;
		}
	}
	/* The interface interrupts below belong to DPU 7. On DPU 6 leave INTF entirely to the board
	 * driver. Recheck VIG0 and CTL0 here before allocating or changing anything. */
	if (fFlush.alioth && !fb_alioth_source(fPipeRegs[SSPP_SRC_SIZE / 4], fPipeRegs[SSPP_SRC_XY / 4],
	    fPipeRegs[SSPP_SRC_YSTRIDE0 / 4], fPipeRegs[SSPP_OUT_SIZE / 4], fPipeRegs[QSEED_OP_MODE / 4],
	    fCtlRegs[0], fCtlRegs[CTL_FLUSH / 4])) {
		IOLog("MiniIOMobileFramebuffer: alioth: unexpected VIG0 or CTL0 state, keeping the firmware buffer\n");
		return;
	}
	fIntfRegs = !fFlush.alioth && board->display.intf != 0 ?
	    (volatile uint32_t *) mapPhysical(board->display.intf, 0x1000, kIOMapInhibitCache) : NULL;
	fFlipPhys[0] = vinfo.v_physaddr;
	fFlipVirt[0] = fBase;
	/*
	 * The window server's frames first (scanout): the kernel's memory below 4 GB in one piece is some 25 MB by now, at the top
	 * of it -- the two buffers below took 21 MB of it, and then no piece of 5.8 MB was left for a frame of the window server's
	 * (scan3's run). Those frames are shown as they are; the buffers are for the frames drawn here, and with none of them a
	 * frame drawn here goes into the firmware's buffer: while one of the window server's is on the panel, at once, or else
	 * behind the panel's readout, as before flipping.
	 */
	unsigned scanSlots = gScanout && !fFlush.alioth ? MiniIOSurfaceSetScanout(fWidth, fHeight) : 0;
	/* Never try to allocate a large direct surface from ordinary kernel RAM. */
	const uint32_t slot = fFlush.alioth && gAliothFlip == 2 && gScanout && !gRecSeconds && !gDiff ?
	    fb_alioth_slot(gAliothPool == 1 ? gAliothNative : 0, fWidth, fHeight, 0) : 0;
	if (fFlush.alioth) {
		count = 2;      /* first prove one alternate. No write past the boot framebuffer */
	}
	/*
	 * (The rest of the firmware's reservation is not this kernel's: the first write into its second frame was an SError,
	 * 205354-run.log -- the hypervisor maps the framebuffer alone. The other buffers are this kernel's memory, in one piece
	 * each and below 4 GB, for the pipe's 32-bit address; whether the display controller may fetch from it is seen at the
	 * first flips: an underrun at the interface, and flipping is undone, the firmware's buffer shown again.)
	 */
	for (unsigned i = 1; i < count; i++) {
		if (fFlush.alioth && gAliothPool == 1 && i == 1) {
			fFlipVirt[i] = aliothPool(board, frame, slot);
			fFlipPhys[i] = fFlipVirt[i] ? fb_alioth_pool_base(slot) : 0;
		} else {
			fFlipMemory[i] = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
			    kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMapWriteCombineCache, frame, 0x00000000fffff000ULL);
			fFlipPhys[i] = fFlipMemory[i] != NULL ? fFlipMemory[i]->getPhysicalSegment(0, NULL, kIOMemoryMapperNone) : 0;
			fFlipVirt[i] = fFlipMemory[i] != NULL ? (uint8_t *) fFlipMemory[i]->getBytesNoCopy() : NULL;
		}
		if (fFlipVirt[i] == NULL || fFlipPhys[i] == 0 || fFlipPhys[i] + frame > 0x100000000ULL ||
		    (fFlush.alioth && !fb_alioth_dma(fFlipPhys[i], frame))) {
			IOLog("MiniIOMobileFramebuffer: flipping: no %zu KB in one piece below 4 GB for buffer %u (%#llx)%s\n", frame >> 10, i,
			    (unsigned long long) fFlipPhys[i], scanSlots != 0 ? ": the window server's frames shown as they are, and the firmware's "
			    "buffer" : ": off");
			OSSafeReleaseNULL(fFlipMemory[i]);
			fFlipVirt[i] = NULL;
			fFlipPhys[i] = 0;
			if (scanSlots == 0) {
				return;
			}
			count = i;
			break;
		}
		/* (what the panel shows now, in every buffer: what a frame does not cover stays the same whichever is shown;
		 * aligned 8-byte loads and stores alone, as the panel's memory under the hypervisor wants them) */
		for (uint32_t y = 0; y < fPanelHeight; y++) {
			const volatile uint64_t * from = (const volatile uint64_t *) (fBase + (size_t) y * fRowBytes);
			volatile uint64_t * to = (volatile uint64_t *) (fFlipVirt[i] + (size_t) y * fRowBytes);

			for (uint32_t x = 0; x < fPanelWidth / 2; x++) {
				to[x] = from[x];
			}
		}
	}
	fFlipBytes = frame;
	if (slot) {
		if (gAliothPool == 1) {
			const minisurf_pool pool = { fFlipPhys[1] + frame, FB_ALIOTH_POOL_END - fFlipPhys[1] - frame,
				slot, fFlipVirt[1] + frame };
			/* No new register access until all board and ownership checks pass. */
			const unsigned mode = fb_ubwc_request(gUbwc, gUbwcAuto, hakios_alioth_fast_requested());
			if (mode && fGuard == 2 && PAGE_SIZE == FB_UBWC_PAGE && count == 2 &&
			    fb_ubwc_allowed(mode, fFlush.alioth, gAliothNative == 1 && fb_alioth_unscaled(fWidth, fHeight),
			    (unsigned)(pool.length / slot), gHwc) && aliothDisplayClock() &&
			    !fCtlRegs[CTL_FLUSH / 4] && fCtlRegs[0] == FB_HWC_ROUTE &&
			    fPipeRegs[SSPP_SRC0_ADDR / 4] == fFlipPhys[0]) {
				/* The decoder is shared. Inspect only while the DPU is awake.
				 * Never rewrite global settings to make a mismatched pipe fit. */
				fUbwcMdss = (volatile uint32_t *)mapPhysical(FB_UBWC_MDSS, 0x1000, kIOMapInhibitCache);
				if (!fUbwcMdss || !aliothDisplayClock()) {
					IOLog("fb-ubwc: refused MDSS mapping or clock\n");
				} else {
					hakios_mmio_watch("MDSS UBWC global", FB_UBWC_MDSS);
					IOLog("fb-ubwc: mdss=%#x decoder=%#x config=%#x/%#x/%#x\n", fUbwcMdss[0],
					    fUbwcMdss[0x58/4], fUbwcMdss[0x144/4], fUbwcMdss[0x150/4], fUbwcMdss[0x154/4]);
					hakios_mmio_watch("VIG0 UBWC preflight", fPipePhys);
					if (!fb_ubwc_global_ok(fUbwcMdss) || !fb_ubwc_save(&fUbwc, fPipeRegs)) {
						IOLog("fb-ubwc: refused global or pipe layout format=%#x unpack=%#x op=%#x\n",
						    fPipeRegs[0x30/4], fPipeRegs[0x34/4], fPipeRegs[0x38/4]);
					}
					hakios_mmio_watch(NULL, 0);
				}
			}
			scanSlots = MiniIOSurfaceSetScanout(fWidth, fHeight, &pool, fUbwc.saved, gUbwcAuto);
			if (scanSlots != FB_ALIOTH_SLOTS) fUbwc.saved = false;
		} else {
			scanSlots = MiniIOSurfaceSetScanout(fWidth, fHeight);
		}
	}
	fFlipCount = count;
	fFront = 0;
	fPending = FLIP_NONE;
	/* the pipe's registers scanout changes, as the firmware left them (the pipe's own, which answer while it fetches; of
	 * its scaler only the switch, the one register of it that answers while it is off) */
	{
		static const uint32_t at[13] = { SSPP_SRC_SIZE, SSPP_SRC_XY, SSPP_SRC_YSTRIDE0, 0x100, 0x104, 0x108, 0x110, 0x114, 0x118,
						 0x120, 0x124, 0x128, QSEED_OP_MODE };

		for (unsigned i = 0; i < 13; i++) {
			hakios_mmio_watch("the scanout pipe (saved)", fPipePhys + at[i]);
			fPipeSaved[i] = fPipeRegs[at[i] / 4];
			hakios_mmio_watch(NULL, 0);
		}
		IOLog("MiniIOMobileFramebuffer: flipping: the pipe as the firmware left it: size %#x xy %#x stride %u, pixel extension %#x %#x "
		    "%#x, scaler %#x\n", fPipeSaved[0], fPipeSaved[1], fPipeSaved[2], fPipeSaved[3], fPipeSaved[4], fPipeSaved[5], fPipeSaved[12]);
	}
	fWaitSlots = scanSlots;
	fScanoutOK = fFlush.alioth ? scanSlots >= 2 : scanSlots != 0;
	if (fFlush.alioth) {
		IOLog("MiniIOMobileFramebuffer: alioth: VIG0 command flips, %u scanout slots, direct after latch %u\n",
		    scanSlots, (unsigned) fScanoutOK);
	}
	IOLog("MiniIOMobileFramebuffer: flipping: %u frames of %zu KB at %#llx %#llx %#llx, shown through the pipe at %#x (its flush bit "
	    "%u in the control path at %#x)\n", count, frame >> 10, (unsigned long long) fFlipPhys[0], (unsigned long long) fFlipPhys[1],
	    (unsigned long long) (count > 2 ? fFlipPhys[2] : 0), board->display.scanout_pipe, board->display.scanout_flush_bit, board->display.ctl0);
	if (fIntfRegs != NULL) {
		IOLog("MiniIOMobileFramebuffer: flipping: the interface's interrupt status %#x before the first flip\n", fIntfRegs[INTF_INTR_STATUS / 4]);
		fIntfRegs[INTF_INTR_CLEAR / 4] = 1;
	}
}

/* a register of the scanout pipe written, watched for a bus that does not answer (board/adreno.c) */
void
IOMobileFramebuffer::pipeWrite(uint32_t offset, uint32_t value, const char * name)
{
	hakios_mmio_watch(name, fPipePhys + offset);
	fPipeRegs[offset / 4] = value;
	hakios_mmio_watch(NULL, 0);
}

/*
 * The pipe set to fetch S, the window server's surface (its own size and stride), and to stretch it to the panel with its
 * scaler: what Linux's dpu_plane writes for a scaled RGB plane (_dpu_plane_setup_scaler3, dpu_hw_setup_scaler3) --
 * bilinear, the phase steps the source's size over the panel's in 21 fractional bits, the default preload, the pixel
 * extension asking for the whole source -- the scaler's switch last, as there. The registers are double-buffered: they
 * take with the address at the flush's refresh.
 */
void
IOMobileFramebuffer::pipeScaled(MiniIOSurface * s)
{
	const uint32_t w = s->info.width, h = s->info.height, stride = s->info.bytesPerRow;
	const uint32_t stepX = fb_phase_step(w, fPanelWidth), stepY = fb_phase_step(h, fPanelHeight);
	/* enable, Y/RGB filter bilinear (3 << 16), blend (bit 31), not a DX format (bit 14), alpha on (bit 10) filtered bilinear (1 << 29) */
	const uint32_t op = 1u | 3u << 16 | 1u << 31 | 1u << 14 | (fFlush.alioth ? 0 : (1u << 10 | 1u << 29));
	/* SM8250 VIG0 QSEED3 v0x3000: H4/V2 for both scale directions. */
	const uint32_t preload = fFlush.alioth ? FB_ALIOTH_PRELOAD : 0x03040304u;

	/* Firmware geometry is already 1080x2400. For that layout the only
	 * difference is the pitch. No access to the disabled scaler's state. */
	if (fFlush.alioth && fb_alioth_unscaled(w, h)) {
		if (!fStrideOnly) {
			pipeUnscaled();
			fStrideOnly = true;
			pipeWrite(SSPP_SRC_YSTRIDE0, (fPipeSaved[2] & 0xffff0000u) | stride, "native stride");
			if (!fStatScanned) {
				IOLog("fb-native: %ux%u stride=%u unscaled, QSEED off\n", w, h, stride);
			}
		}
		return;
	}
	if (fStrideOnly) {
		pipeUnscaled();
	}
	if (fPipeScaled && w == fScaledW && h == fScaledH && stride == fScaledStride) {
		return;
	}
	const bool centre = fFlush.alioth && gAliothNative == 1;
	const uint32_t initX = centre ? fb_alioth_initial(stepX) : 0;
	const uint32_t initY = centre ? fb_alioth_initial(stepY) : 0;
	for (uint32_t i = 0; i < 4; i++) {
		pipeWrite(QSEED_PHASE_INIT_Y_H + 4 * i, (i & 1) ? initY : initX, "qseed phase init");
	}
	pipeWrite(QSEED_PHASE_STEP_Y_H, stepX, "qseed phase step y h");
	pipeWrite(QSEED_PHASE_STEP_Y_V, stepY, "qseed phase step y v");
	pipeWrite(QSEED_PHASE_STEP_UV_H, stepX, "qseed phase step uv h");
	pipeWrite(QSEED_PHASE_STEP_UV_V, stepY, "qseed phase step uv v");
	pipeWrite(QSEED_PRELOAD, preload, "qseed preload");
	pipeWrite(QSEED_SRC_SIZE_Y_RGB_A, w | h << 16, "qseed source size");
	pipeWrite(QSEED_SRC_SIZE_UV, w | h << 16, "qseed source size uv");
	pipeWrite(QSEED_DST_SIZE, fPanelWidth | fPanelHeight << 16, "qseed destination size");
	for (uint32_t c = 0; c < 3; c++) {
		pipeWrite(SSPP_SW_PIX_EXT + 0x10 * c, 0, "pixel extension lr");
		pipeWrite(SSPP_SW_PIX_EXT + 0x10 * c + 4, 0, "pixel extension tb");
		pipeWrite(SSPP_SW_PIX_EXT + 0x10 * c + 8, h << 16 | w, "pixel extension request");
	}
	pipeWrite(SSPP_SRC_SIZE, h << 16 | w, "source size");
	pipeWrite(SSPP_SRC_XY, 0, "source xy");
	pipeWrite(SSPP_SRC_YSTRIDE0, stride, "source stride");
	pipeWrite(QSEED_OP_MODE, op, "qseed op mode");
	fPipeScaled = true;
	fScaledW = w;
	fScaledH = h;
	fScaledStride = stride;
	if (fStatScanned == 0) {
		if (centre) {
			IOLog("fb-native: %ux%u stride=%u step=%#x/%#x init=%#x/%#x preload=%#x\n",
			    w, h, stride, stepX, stepY, initX, initY, preload);
		}
		IOLog("MiniIOMobileFramebuffer: scanout: the window server's %ux%u surfaces (stride %u) stretched to the panel by the pipe's "
		    "scaler, phase steps %#x %#x\n", w, h, stride, stepX, stepY);
	}
}

/* ...and back as the firmware left it, for a frame of this driver's own buffers: the panel's size, unscaled */
void
IOMobileFramebuffer::pipeUnscaled(void)
{
	if (fStrideOnly) {
		pipeWrite(SSPP_SRC_YSTRIDE0, fPipeSaved[2], "firmware stride");
		fStrideOnly = false;
		return;
	}
	if (!fPipeScaled) {
		return;
	}
	pipeWrite(SSPP_SRC_SIZE, fPipeSaved[0], "source size");
	pipeWrite(SSPP_SRC_XY, fPipeSaved[1], "source xy");
	pipeWrite(SSPP_SRC_YSTRIDE0, fPipeSaved[2], "source stride");
	for (uint32_t i = 0; i < 9; i++) {
		pipeWrite(SSPP_SW_PIX_EXT + 0x10 * (i / 3) + 4 * (i % 3), fPipeSaved[3 + i], "pixel extension");
	}
	pipeWrite(QSEED_OP_MODE, fPipeSaved[12], "qseed op mode");
	fPipeScaled = false;
}

/* The board checks its bus clock before reading the counters. Never poll the pipe on a lost clock. */
static bool
aliothDisplayClock(void)
{
	uint32_t frame, line;
	return hakios_display_scan(&frame, &line);
}

/* A single, permanent display service. The timer only reports counters.
 * All pixel reads happen in checkFlip, synchronously in a presenter,
 * SwapWait or GPU-submit thread, never from a display interrupt. */
void
IOMobileFramebuffer::blackStart(void)
{
	if (gFbBlack != 1 || !fFlush.alioth) return;
	if (!fb_black_enable(gFbBlack, fFlush.alioth, fWidth, fHeight) ||
	    !fFlipLock || !fFlipCount || !fb_alioth_unscaled(fPanelWidth, fPanelHeight)) {
		IOLog("fb-black: unavailable, requires native 1080x2400 flips\n");
		return;
	}
	fBlack = IONewZero(struct fb_black, 1);
	if (!fBlack) {
		IOLog("fb-black: unavailable memory\n");
		return;
	}
	fBlackCall = thread_call_allocate_with_options(&IOMobileFramebuffer::blackFired, this,
	    THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
	if (!fBlackCall) {
		IODelete(fBlack, struct fb_black, 1);
		fBlack = NULL;
		IOLog("fb-black: unavailable timer\n");
		return;
	}
	IOLog("fb-black: armed 1080x2400 24x28 limit_us=300\n");
}

void
IOMobileFramebuffer::blackFired(thread_call_param_t self, thread_call_param_t unused __unused)
{
	IOMobileFramebuffer *fb = (IOMobileFramebuffer *)self;
	if (__atomic_load_n(&fb->fHealthStop, __ATOMIC_ACQUIRE)) return;
	IOLockLock(fb->fFlipLock);
	struct fb_black &b = *fb->fBlack;
	struct fb_black_window &w = b.w;
	unsigned n = w.zero + w.low + w.high;
	unsigned mid = fb_black_mid(&w);
	unsigned zero = w.zero, low = w.low, high = w.high, race = w.race, skip = w.skip;
	unsigned edges = w.edges, back = w.back, min = w.min, max = w.max, lost = w.lost;
	unsigned win = ++b.windows, total = b.events, points = 672u >> b.step;
	bzero(&w, sizeof(w));
	b.armed = false;
	IOLockUnlock(fb->fFlipLock);
	IOLog("fb-black: win=%u n=%u zero=%u low=%u high=%u race=%u skip=%u edge=%u back=%u total=%u us=%u/%u/%u lost=%u points=%u\n",
	    win, n, zero, low, high, race, skip, edges, back, total, min, mid, max, lost, points);
}

/* fFlipLock keeps the accepted generation and its reader alive. Take no
 * surface/GPU locks here. The boot-lifetime scanout pool is mapped Normal
 * NC throughout. Never use a compressed surface's CPU alias or fBase (the
 * latter can already point at a back buffer). Check the stamp we actually
 * waited for even though a later writer normally waits for shownReading. */
void
IOMobileFramebuffer::blackLatch(struct fb_black_event &e, uint64_t at)
{
	MiniIOSurface *s = fFrontSurface;
	const unsigned front = fFront, latch = fAliothLatches;
	e.swap = fPanelSwap;
	e.sid = s ? s->sid : fBlackSid;
	e.fence = fBlackFence;
	e.copy = !s;
	enum fb_black_kind kind = FB_BLACK_SKIP;
	const void *pixels = NULL;
	unsigned pitch = 0, elapsed = 0;
	uint64_t bytes = 0;
	if (s && s->ubwcOwner) {
		kind = FB_BLACK_UBWC;
	} else if (!fFrontUpper) {
		if (s && s->scanoutWComb && s->kpixels && fb_alioth_unscaled(s->info.width, s->info.height) &&
		    s->info.offset == 0 && s->info.pixelFormat == 0x42475241 && s->info.bytesPerRow == 4352 &&
		    s->holds(0, 2400ull * 4352)) {
			pixels = s->pixels();
			pitch = s->info.bytesPerRow;
			bytes = s->info.allocSize;
		} else if (!s && front < fFlipCount && fRowBytes == 4320) {
			pixels = fFlipVirt[front];
			pitch = fRowBytes;
			bytes = fFlipBytes;
		}
	}
	if (pixels) {
		const uint32_t seed = s ? __atomic_load_n(&s->shared()->seed, __ATOMIC_ACQUIRE) : 0;
		const uint32_t writing = s ? __atomic_load_n(&s->writers, __ATOMIC_ACQUIRE) : 0;
		const uint32_t first = s ? __atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE) : 0;
		kind = FB_BLACK_BUSY;
		if (!s || (!writing && first && first == e.fence)) {
			kind = FB_BLACK_RACE;
			uint64_t begin = mach_absolute_time();
			bool valid = fb_black_map(&e.frame, pixels, pitch, bytes, fBlack->step);
			__builtin_arm_dmb(0xf); /* order pixel reads before checking the generation again */
			elapsed = (unsigned)micros(mach_absolute_time() - begin);
			if (valid && !__atomic_load_n(&fHealthStop, __ATOMIC_ACQUIRE) && !fFlipQuiescing &&
			    fFlipCount && fFrontSurface == s && fFront == front && fPanelSwap == e.swap &&
			    fAliothLatches == latch && (!s || fb_black_stable(first, __atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE),
			    seed, __atomic_load_n(&s->shared()->seed, __ATOMIC_ACQUIRE), writing,
			    __atomic_load_n(&s->writers, __ATOMIC_ACQUIRE)))) kind = FB_BLACK_OK;
		}
	}
	fb_black_record(fBlack, &e, &e.frame, kind, at, elapsed);
	if (!fBlack->armed && kind != FB_BLACK_UBWC && !__atomic_load_n(&fHealthStop, __ATOMIC_ACQUIRE)) {
		fBlack->armed = true;
		thread_call_enter_delayed(fBlackCall, mach_absolute_time() + usToAbs(5000000));
	}
}

/* Outside fFlipLock. Keep each line below hakios_tl's 192-byte limit. */
static void
blackLog(const struct fb_black_event &e, bool compressed)
{
	if (e.layout) {
		if (compressed) IOLog("fb-black: ubwc=1 skip, use fb_ubwc=0\n");
		else IOLog("fb-black: ubwc=0 linear\n");
	}
	if (e.end) IOLog("fb-black: next=%u swap=%u whole=%d stood_us=%llu points=%u\n",
	    e.end, e.swap, e.whole, e.stood, 672u >> e.step);
	if (!e.start) return;
	IOLog("fb-black: event=%u at_us=%llu swap=%u sid=%u fence=%u copy=%u black=%u points=%u\n",
	    e.start, e.at, e.swap, e.sid, e.fence, e.copy, e.frame.black, 672u >> e.step);
	for (unsigned i = 0; i < 28; i += 14) {
		const uint32_t *r = e.frame.row + i;
		IOLog("fb-black: event=%u row=%u %06x %06x %06x %06x %06x %06x %06x %06x %06x %06x %06x %06x %06x %06x\n",
		    e.start, i, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13]);
	}
}

/* Independent of CA's subscription. Watch the command panel's transfer
 * counter, not the number of swaps the compositor submitted. fFlipLock
 * protects the front reference and the accepted swap as one snapshot. */
void
IOMobileFramebuffer::healthStart(void)
{
	if (gFbHealth != 1 || !fFlush.alioth || !fFlipCount || !fFlipLock || !aliothDisplayClock()) return;
	/* fb_flush_for_board verified the SM8250 addresses. INTF1 is the
	 * upper half of this 4K region, NOT the DPU7 interrupt block. */
	fHealthTop = (volatile uint32_t *)mapPhysical(FB_HWC_TOP, 0x1000, kIOMapInhibitCache);
	fHealthLm = (volatile uint32_t *)mapPhysical(FB_HWC_LM, 0x1000, kIOMapInhibitCache);
	volatile uint32_t *page = (volatile uint32_t *)mapPhysical(fIntfPhys & ~0xfffu, 0x1000, kIOMapInhibitCache);
	if (!page || !fHealthLm || !fHealthTop) {
		IOLog("fb-health: unavailable mapping\n");
		return;
	}
	fHealthIntf = page + (fIntfPhys & 0xfff) / 4;
	/* alioth_layout checked these exact addresses and command mode.
	 * Keep the TOP0 probe if either optional mapping is unavailable. */
	fHealthDsi = (const volatile uint32_t *)mapPhysical(0x0ae94000, 0x400, kIOMapInhibitCache);
	fHealthCc = (const volatile uint32_t *)mapPhysical(0x0af00000, 0x4000, kIOMapInhibitCache);
	fHealthPeriod = gAliothFast ? hakios_alioth_period_us() : 16667;
	bzero(&fLink, sizeof(fLink));
	fHealthCall = thread_call_allocate_with_options(&IOMobileFramebuffer::healthFired, this,
	    THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);
	if (!fHealthCall) {
		IOLog("fb-health: unavailable timer\n");
		return;
	}
	/* Permanent board service, like gFlipping. Stop rearming on shutdown. */
	fHealthNext = micros(mach_absolute_time()) + 5000000;
	IOLog("fb-health: armed hz=%u TOP0.26 W1C only, MISR passive, DSI0 passive=%u period_us=%u\n",
	    refreshHz(), (unsigned)(fHealthCc && fHealthDsi), fHealthPeriod);
	thread_call_enter_delayed(fHealthCall, mach_absolute_time() + usToAbs(8000));
}

void
IOMobileFramebuffer::healthFired(thread_call_param_t self, thread_call_param_t unused __unused)
{
	((IOMobileFramebuffer *)self)->healthTick();
}

void
IOMobileFramebuffer::healthTick(void)
{
	if (__atomic_load_n(&fHealthStop, __ATOMIC_ACQUIRE)) return;
	struct fb_health &h = fHealth;
	uint32_t frame = 0, line = 0, pending = 0;
	unsigned events = 0, linkEvents = 0;
	struct fb_link_window &w = fLink.w;
	unsigned delay = 300;
	bool compressed = false;
	const uint64_t now = micros(mach_absolute_time());
	struct fb_health_key k = {};
	if (hakios_alioth_dark()) {
		fLink.valid = false;
		h.active = false;
		delay = 100000;
	} else if (IOLockTryLock(fFlipLock)) {
		if (!fFlipQuiescing && fFlipCount && !__atomic_load_n(&fHealthStop, __ATOMIC_ACQUIRE) &&
		    hakios_display_scan(&frame, &line)) {
			if (fComparePeriod && fComparePeriod != fHealthPeriod) {
				/* The switch held fFlipLock. Never join two rates into
				 * one pulse, one error window or one MISR comparison. */
				fHealthPeriod = fComparePeriod;
				fLink.valid = h.active = false;
				h.top_or = h.enable_or = 0;
				bzero(&w, sizeof(w));
				fHealthNext = now + 5000000;
			}
			const bool fresh = !h.active || h.frame != frame;
			/* Same live-clock predicate as k11a_live after the board's
			 * scan check. Bound sampling skew under preemption. */
			if (fHealthDsi && fHealthCc && fHealthCc[0x3000/4] != ~0u &&
			    (fHealthCc[0x200c/4] & 0x80000001u) == 1 &&
			    fHealthDsi[0] == 0x20040000 && fHealthDsi[1] == 0x1f5) {
				const uint32_t rd = fHealthIntf[0x298/4] & 0xffff;
				const uint32_t status = fHealthDsi[8/4];
				const uint64_t at = micros(mach_absolute_time());
				if (at - now <= FB_LINK_SKEW_US) {
					linkEvents = fb_link_tick(&fLink, at, fHealthPeriod, rd, line, status);
				} else {
					fLink.valid = false;
					++w.gaps;
				}
				/* Still look for errors when INTF has stopped. */
				if (status != ~0u && (fresh || at - fHealthRead >= 2 * fHealthPeriod)) {
					fHealthRead = at;
					if (fb_link_errors(&fLink, fHealthDsi, status)) linkEvents |= FB_LINK_ERROR;
				}
			} else {
				fLink.valid = false;
				++w.invalid;
				delay = 1000;
			}
			if (fresh) {
				MiniIOSurface *front = fFrontSurface;
				k.latch = fAliothLatches;
				k.swap = fPanelSwap;
				bool quiet = front && !fFrontUpper && fPending == FLIP_NONE && !fPendingSurface &&
				    !fPendingUpper && !(fCtlRegs[CTL_FLUSH / 4] & fFlush.pipe);
				if (front) {
					k.sid = front->sid;
					k.writer = __atomic_load_n(&front->drawn, __ATOMIC_ACQUIRE);
					k.seed = __atomic_load_n(&front->shared()->seed, __ATOMIC_ACQUIRE);
					if (!k.writer || __atomic_load_n(&front->writers, __ATOMIC_ACQUIRE)) quiet = false;
					compressed = front->ubwcOwner != 0;
				}
				pending = (fPending != FLIP_NONE || fPendingSurface) ? fPendingSwap : 0;
				events = fb_health_sample(&h, fHealthTop, fHealthIntf, fHealthLm, frame, k, quiet);
			}
		} else {
			fLink.valid = false;
			h.active = false;
			delay = 100000;
		}
		IOLockUnlock(fFlipLock);
	}
	if (__atomic_load_n(&fHealthStop, __ATOMIC_ACQUIRE)) return;
	if (((events & FB_HEALTH_UNDER) && h.under <= 4) || ((events & FB_HEALTH_CHANGE) && h.changed <= 4)) {
		struct hakios_cpu_mhz_v1 cpu = {};
		hakios_health_cpu(&cpu);
		IOLog("fb-health: first t_us=%llu events=%u under=%u change=%u frame=%u line=%u latch=%u swap=%u pending=%u sid=%u fence=%u ubwc=%u src=%u ddr=%u gpu_mhz=%u cpu_asked=%u/%u/%u limit=%u/%u/%u\n",
		    now, events, h.under, h.changed, frame, line, k.latch, k.swap, pending, k.sid, k.writer, (unsigned)compressed,
		    h.source, hakios_health_ddr(), hakios_health_gpu(), cpu.asked[0], cpu.asked[1], cpu.asked[2],
		    cpu.limit[0], cpu.limit[1], cpu.limit[2]);
	}
	if (linkEvents) {
		IOLog("fb-health: link-first t_us=%llu events=%#x frame=%u rd=%u wr=%u latch=%u swap=%u fifo=%#x ack=%#x timeout=%#x phy=%#x clk=%#x clash=%#x\n",
		    now, linkEvents, frame, fLink.rd, line, h.last.latch, h.last.swap, w.fifo, w.ack,
		    w.timeout, w.phy, w.clk, w.conflict);
	}
	if (now >= fHealthNext) {
		fHealthNext = now + 5000000;
		fb_link_close(&fLink);
		const struct fb_link_times &b = w.mdp, &p = w.pp;
		IOLog("fb-health: dsi win=%u bad_win=%u prior=%u top_or=%#x en=%#x err=%u/%u fifo=%#x ack=%#x timeout=%#x phy=%#x clk=%#x clash=%#x lp=%#x hs=%#x invalid=%u\n",
		    fLink.windows, fLink.bad_windows, fLink.prior, h.top_or, h.enable_or, w.errors, w.reads, w.fifo, w.ack,
		    w.timeout, w.phy, w.clk, w.conflict, w.lp, w.hs, w.invalid);
		IOLog("fb-health: link win=%u period_us=%u te=%u wr=%u late=%u cross=%u restart=%u pending=%u busy=%u/%u gaps=%u\n",
		    fLink.windows, fHealthPeriod, w.te, w.wr, w.late, w.cross, w.restart, w.pending, w.busy, w.ticks, w.gaps);
		IOLog("fb-health: tx win=%u mdp=%u us=%u/%u/%u pm=%u over=%u near=%u lost=%u pp=%u us=%u/%u/%u pm=%u over=%u near=%u lost=%u\n",
		    fLink.windows, b.n, b.min, fb_link_median(&b), b.max, b.uncertainty, b.over, b.near, b.lost,
		    p.n, p.min, fb_link_median(&p), p.max, p.uncertainty, p.over, p.near, p.lost);
		h.top_or = h.enable_or = 0;
		bzero(&w, sizeof(w));
		IOLog("fb-health: samples=%u missed=%u prior=%u under=%u irq_en=%u intf=%u lm=%u unavailable=%u compared=%u change=%u race=%u invalid=%u ctrl=%#x/%#x\n",
		    h.polls, h.missed, h.previous, h.under, h.irq_enabled, h.intf_frames, h.lm_frames, h.unavailable,
		    h.compared, h.changed, h.raced, h.invalid, h.intf_mode, h.lm_mode);
	}
	if (!__atomic_load_n(&fHealthStop, __ATOMIC_ACQUIRE))
		thread_call_enter_delayed(fHealthCall, mach_absolute_time() + usToAbs(delay));
}

void
IOMobileFramebuffer::hwcStart(void)
{
	if (!fb_hwc_allowed(gHwc, fFlush.alioth, gAliothNative == 1 && fb_alioth_unscaled(fWidth, fHeight),
	    refreshHz(), gAliothFast || hakios_alioth_fast_requested(), fWaitSlots, fGuard, gSwapWait) ||
	    !fScanoutOK || fFlipCount != 2 || !fFlipLock || fRecBase || fDiff || fBackBuffer || !aliothDisplayClock()) {
		IOLog("fb-hwc: refused mode=%u preconditions\n", gHwc);
		return;
	}
	fHwc.ctl = fCtlRegs;
	fHwc.vig = fPipeRegs;
	fHwc.top = (volatile uint32_t *)mapPhysical(FB_HWC_TOP, 0x1000, kIOMapInhibitCache);
	fHwc.dma = (volatile uint32_t *)mapPhysical(FB_HWC_DMA, 0x1000, kIOMapInhibitCache);
	fHwc.lm = (volatile uint32_t *)mapPhysical(FB_HWC_LM, 0x1000, kIOMapInhibitCache);
	if (!fHwc.top || !fHwc.dma || !fHwc.lm || !aliothDisplayClock()) {
		IOLog("fb-hwc: refused mapping or clock\n");
		return;
	}
	hakios_mmio_watch("LM0 and DMA0 preflight", FB_HWC_LM);
	const bool routing = fb_hwc_routes(&fHwc, FB_HWC_ROUTE);
	const bool layout = routing && fb_hwc_layout(&fHwc);
	const bool saved = layout && fb_hwc_save(&fHwc) && fb_hwc_matches(&fHwc, 0);
	hakios_mmio_watch(NULL, 0);
	IOLog("fb-hwc: audit mode=%u route=%u layout=%u saved=%u hz=%u\n", gHwc, routing, layout, saved, refreshHz());
	fHwc.audited = saved;
	if (!saved || gHwc != 2) return;

	OSDictionary *caps = OSDictionary::withCapacity(2);
	if (caps) {
		setNumber(caps, "MaxNumLayers", 2);
		fHwc.enabled = caps->getObject("MaxNumLayers") && caps->setObject("FullFrameRequired", kOSBooleanTrue) &&
		    setProperty("IOMFBNumLayers", caps);
		caps->release();
	}
	IOLog("fb-hwc: armed=%u layers=2 full=1\n", fHwc.enabled);
}

bool
IOMobileFramebuffer::flipTaken(void)
{
	if (fFlush.alioth && !aliothDisplayClock()) {
		return false;
	}
	hakios_mmio_watch("ctl0 CTL_FLUSH", fCtlPhys + CTL_FLUSH);
	bool taken = (fCtlRegs[CTL_FLUSH / 4] & fFlush.pipe) == 0;
	if (taken && fUbwc.dirty) {
		uint32_t frame, line;
		taken = fCtlRegs[0] == FB_HWC_ROUTE && hakios_display_scan(&frame, &line) &&
		    fb_ubwc_latched(&fUbwc, frame, fAliothExpected);
	}
	if (taken && fHwc.dirty) {
		uint32_t frame, line;
		const uint32_t stride = fStrideOnly ? (fPipeSaved[2] & 0xffff0000u) | 4352 : fPipeSaved[2];
		taken = hakios_display_scan(&frame, &line) && fb_hwc_latched(&fHwc, frame, fAliothExpected, stride);
	}
	if (taken && fFlush.alioth) {
		hakios_mmio_watch("VIG0 SRC0_ADDR (latch)", fPipePhys + SSPP_SRC0_ADDR);
		taken = fPipeRegs[SSPP_SRC0_ADDR / 4] == fAliothExpected;
	}
	hakios_mmio_watch(NULL, 0);
	return taken;
}

/* Synchronous command-mode flush for the boot trial and restoration only. These
 * paths do not compete with the window server. At exit only the boot CPU remains.
 * Check both CTL_FLUSH and the source address, and require INTF to advance. */
bool
IOMobileFramebuffer::aliothLatch(uint64_t address)
{
	uint32_t first, frame, line;
	if (!hakios_display_scan(&first, &line)) {
		return false;
	}
	/* Exit can preempt the presenter between issue and verification.
	 * Wait without locks. Never flush over an outstanding transaction. */
	if (fHwc.dirty || fUbwc.dirty) {
		for (unsigned i = 0; fCtlRegs[CTL_FLUSH / 4]; i++) {
			if (i == 250) return false;
			IODelay(100);
			if (!hakios_display_scan(&first, &line)) return false;
		}
	}
	pipeUnscaled();
	if (!flushAddress(address, 0, true)) return false;
	for (unsigned i = 0; i < 250; i++) {
		if (!hakios_display_scan(&frame, &line)) {
			return false;
		}
		if (frame != first && flipTaken()) {
			/* A matching address alone cannot prove that the firmware will
			 * see its own pitch after the last direct frame. */
			if (gAliothNative == 1 && address == fFlipPhys[0]) {
				const uint32_t src = fPipeRegs[SSPP_SRC_SIZE / 4];
				const uint32_t stride = fPipeRegs[SSPP_SRC_YSTRIDE0 / 4];
				const uint32_t op = fPipeRegs[QSEED_OP_MODE / 4];
				const bool ok = src == fPipeSaved[0] && stride == fPipeSaved[2] && op == fPipeSaved[12];
				if (ok && fUbwc.dirty && !fUbwc.meta) fUbwc.dirty = false;
				if (ok && fHwc.dirty) {
					fHwc.dirty = false;
					IOLog("fb-hwc: firmware restored=1 exit=%u\n", fFlipQuiescing);
				}
				IOLog("fb-native: firmware source=%#x stride=%u scaler=%#x restored=%u exit=%u\n",
				    src, stride & 0xffff, op, ok, fFlipQuiescing);
				return ok;
			}
			return true;
		}
		IODelay(100);
	}
	return false;
}

/* Retire reader counts under the flip lock. Release the holds afterwards. */
void
IOMobileFramebuffer::releaseFront(MiniIOSurface *bottom, MiniIOSurface *upper)
{
	if (upper) {
		fb_pair_leave(&upper->pairAccess);
		fb_pair_leave(&bottom->pairAccess);
		OSDecrementAtomic((volatile SInt32 *)&upper->shownReading);
	}
	if (bottom && bottom->ubwcOwner) fb_pair_leave(&bottom->pairAccess);
	if (bottom) OSDecrementAtomic((volatile SInt32 *)&bottom->shownReading);
}

/* Prevent subsequent polls from accepting a flip claimed for recovery. */
void
IOMobileFramebuffer::aliothDisableLocked(void)
{
	fFlipCount = 0;
	fScanoutOK = false;
	fBase = fFlipVirt[0];
}

void
IOMobileFramebuffer::aliothStop(void)
{
	IOLockLock(fFlipLock);
	aliothDisableLocked();
	IOLockUnlock(fFlipLock);
	aliothRecover();
}

/* Keep both generations of both planes on an unconfirmed firmware latch. */
void
IOMobileFramebuffer::aliothRecover(void)
{
	const bool compressed = fUbwc.saved && MiniIOSurfaceScanoutCompressed();
	const uint32_t error = compressed && aliothDisplayClock() ? fb_ubwc_error(&fUbwc) : 0;
	bool restored = aliothLatch(fFlipPhys[0]);
	if (compressed) {
		fUbwcStop = true;
		IOLog("fb-ubwc: STOP error=%#x restored=%u keeping_readers=%u\n", error, restored, !restored);
	}
	if (restored) {
		IOLockLock(fFlipLock);
		MiniIOSurface * held[4] = { fFrontSurface, fFrontUpper, fPendingSurface, fPendingUpper };
		releaseFront(fFrontSurface, fFrontUpper);
		releaseFront(fPendingSurface, fPendingUpper);
		fFrontSurface = fPendingSurface = fFrontUpper = fPendingUpper = NULL;
		IOLockUnlock(fFlipLock);
		for (unsigned i = 0; i < 4; i++) {
			if (held[i]) MiniIOSurfaceDrop(held[i]);
		}
	} else if (fHwc.enabled) {
		fHwc.quarantine = true;
		IOLog("fb-hwc: STOP firmware unconfirmed, retaining all readers\n");
	}
	loader_screen_shown(0);
	IOLog("MiniIOMobileFramebuffer: alioth: flip stopped, firmware buffer %s\n",
	    restored ? "latched" : "unconfirmed, retaining DMA sources");
}

/*
 * The frame flushed last taken by the panel: waited for until the flush's bit clears (the hardware clears it as the new
 * address takes, at a refresh), then what was on the panel before it leaves it -- a surface of the window server's let
 * go (its shownReading down: the GPU may draw into it again). One flip is outstanding at most, so the next frame can go
 * into any buffer but the one on the panel. With the lock held.
 */
MiniIOSurface *
IOMobileFramebuffer::acceptFlip(MiniIOSurface **upper)
{
	MiniIOSurface * drop = fFrontSurface;

	if (fFlush.alioth) {
		if (!fFlipQuiescing && fPhase.period && fPendingSurface && fPendingSwap) {
			uint32_t frame, line;
			if (hakios_display_scan(&frame, &line)) {
				const uint64_t now = mach_absolute_time();
				if (fb_phase_latch(&fPhase, micros(now), frame, line) && fInfoSink) {
					/* The timestamp is the observation, never a prediction or the delivery time.
					 * Like a display timer, coalesce stale samples if the callout fell behind. */
					fInfoTime = mach_continuous_time();
					fInfoSwap = fPendingSwap;
					fInfoDue = now + usToAbs(FB_PHASE_DELAY_US);
					thread_call_enter_delayed_with_leeway(fInfoSink, NULL, fInfoDue, 0,
					    THREAD_CALL_DELAY_SYS_CRITICAL);
				}
			}
		}
		if (gTimeAt && gAliothFast && fPendingSurface && fGuard == 2) {
			const uint64_t at = micros(mach_absolute_time());
			if (fb_time_take(gTimeAt, at, &gTimeLatches, 512)) {
				uint32_t frame, line;
				if (!hakios_display_scan(&frame, &line)) frame = line = ~0u;
				hakios_tl("ft: l %u %llu %u %u!\n", fPendingSwap, at, frame, line);
			}
		}
		fAliothLatches++;
		fAliothDirect += fPendingSurface != NULL;
		if (fUbwc.dirty) {
			if (!fUbwc.meta) {
				fUbwc.dirty = false;
			} else {
				++fUbwcFrames;
				if (fUbwcFrames <= 3 || !(fUbwcFrames % 600)) {
					IOLog("fb-ubwc: latched=%u format=BGRA8 src=0/2 pitch=4352/128 verified=1 error=0\n", fUbwcFrames);
				}
			}
		}
		if (fPending == 1) {
			fAliothLatched = true;
		}
	}
	*upper = fFrontUpper;
	releaseFront(drop, fFrontUpper);
	fFrontUpper = fPendingUpper;
	fPendingUpper = NULL;
	if (fHwc.dirty) {
		if (fFrontUpper) {
			fHwc.pairs++;
		} else {
			fHwc.retired++;
			fHwc.dirty = false;
		}
	}
	fFront = fPending;
	fFrontSurface = fPendingSurface;
	fPending = FLIP_NONE;
	fPendingSurface = NULL;
	fPanelSwap = fPendingSwap;
	return drop;
}

void
IOMobileFramebuffer::pollFlipSettle(void)
{
	if (fFlipQuiescing || !fFlipLock || !fGraphics || !fCtlRegs) return;
	checkFlip(0);       /* SwapWait and GPU submission may accept, only the presenter may time out. */
}

/* There is only one issuer. Take the final hardware sample and claim
 * acceptance or recovery under the same lock as every other poll. */
enum fb_flip_action
IOMobileFramebuffer::checkFlip(unsigned waited)
{
	MiniIOSurface *drop = NULL, *upper = NULL;
	struct fb_black_event event;
	bool sampled = false, compressed = false;

	if (fFlipQuiescing) return FB_FLIP_IDLE;
	if (fFlipLock) IOLockLock(fFlipLock);
	const bool pending = fFlipCount && !fFlipQuiescing && (fPending != FLIP_NONE || fPendingSurface != NULL);
	const enum fb_flip_action action = fb_flip_check(pending, pending && flipTaken(), waited);
	if (action == FB_FLIP_TIMEOUT && fFlush.alioth) {
		aliothDisableLocked();
	} else if (action == FB_FLIP_ACCEPT || action == FB_FLIP_TIMEOUT) {
		/* Preserve the video panel's fallback on a late flush. */
		uint64_t at = fBlack ? micros(mach_absolute_time()) : 0;
		drop = acceptFlip(&upper);
		if (fBlack && action == FB_FLIP_ACCEPT && !__atomic_load_n(&fHealthStop, __ATOMIC_ACQUIRE)) {
			compressed = fFrontSurface && fFrontSurface->ubwcOwner;
			blackLatch(event, at);
			sampled = true;
		}
	}
	if (fFlipLock) IOLockUnlock(fFlipLock);
	if (sampled) blackLog(event, compressed);
	if (upper) MiniIOSurfaceDrop(upper);
	if (drop) MiniIOSurfaceDrop(drop);
	return action;
}

void
IOMobileFramebuffer::flipSettle(void)
{
	if (fFlush.alioth && !aliothDisplayClock()) {
		aliothStop();
		return;
	}
	for (unsigned waited = 0;; ++waited) {
		const enum fb_flip_action action = checkFlip(waited);
		if (action == FB_FLIP_TIMEOUT) {
			++fStatFlushLate;
			if (fFlush.alioth) aliothRecover();
		}
		if (action != FB_FLIP_WAIT) break;
		delay_for_interval(100, NSEC_PER_USEC);
	}
	if (fFlush.alioth) {
		return;
	}
	/* the interface starved since the last look (its underrun): counted, and in the first frames after the first flips the
	 * sign that the controller cannot fetch this kernel's memory -- flipping undone */
	hakios_mmio_watch("intf INTR_STATUS (flipSettle)", fIntfPhys + INTF_INTR_STATUS);
	const uint32_t intr = fIntfRegs != NULL ? fIntfRegs[INTF_INTR_STATUS / 4] : 0;
	hakios_mmio_watch(NULL, 0);
	if (fIntfRegs != NULL && (intr & 1) != 0) {
		fIntfRegs[INTF_INTR_CLEAR / 4] = 1;
		fStatUnderruns++;
		if (fFlipChecks < 30) {
			IOLog("MiniIOMobileFramebuffer: flipping: AN UNDERRUN after %u flips (%s on the panel): undone, the firmware's buffer shown "
			    "again\n", fFlipChecks, fFrontSurface != NULL ? "the window server's surface" : "a buffer of this driver's");
			pipeUnscaled();
			fPipeRegs[SSPP_SRC0_ADDR / 4] = (uint32_t) fFlipPhys[0];
			fCtlRegs[CTL_INTF_FLUSH / 4] = fFlush.intf;
			fCtlRegs[CTL_FLUSH / 4] = fFlush.trigger;
			fBase = fFlipVirt[0];
			fFlipCount = 0;
			loader_screen_shown(0);
			return;
		}
	}
	fFlipChecks++;
}

/* The presenter is the only issuer. Run once between a confirmed
 * latch and the next shadow write. Neither retire the held surface
 * nor change the scanout layout. On an uncertain transition keep
 * the front held and drop subsequent swaps until normal teardown. */
void
IOMobileFramebuffer::compare60(void)
{
	fCompareAt = 0;
	IOLockLock(fFlipLock);
	hakios_dsi_fifo_take();
	const bool ready = !__atomic_load_n(&fHealthStop, __ATOMIC_ACQUIRE) && !fFlipQuiescing &&
	    fFlipCount == 2 && fScanoutOK && fAliothLatched && !fPendingSurface &&
	    fPending == FLIP_NONE && !fPendingUpper && !fFrontUpper && !fUbwcStop &&
	    !hakios_alioth_dark();
	uint32_t sent = 0;
	uint64_t elapsed = 0;
	uint32_t period = ready ? hakios_alioth_compare60(&sent, &elapsed) : 0;
	if (period == ~0u) {
		fCompareStop = true;
		__atomic_store_n(&fHealthStop, true, __ATOMIC_RELEASE);
	} else fComparePeriod = period;
	hakios_dsi_fifo_give();
	IOLockUnlock(fFlipLock);
	IOLog("alioth-panel: compare60 %s idle_lit=%u transfers=%u elapsed_us=%llu ref_us=%u\n",
	    period == ~0u ? "STOP" : period ? "verified" : "refused",
	    (unsigned)ready, sent, elapsed, fComparePeriod);
}

/* The buffer the next frame is drawn into: not the one on the panel (flipSettle first). With the lock held. */
unsigned
IOMobileFramebuffer::flipBack(void)
{
	for (unsigned i = 1; i <= fFlipCount; i++) {
		const unsigned b = (fFront == FLIP_NONE ? 0 : fFront + i) % fFlipCount;

		if (b != fFront) {
			return b;
		}
	}
	return 0;
}

/* The source address is double buffered. VIG0 on K11A needs its own bit alone at the
 * next auto-refresh. The video path also flushes its interface at frame start. */
bool
IOMobileFramebuffer::flushAddress(uint64_t address, uint32_t upper, bool restore, uint32_t meta)
{
	const bool layout = meta || fUbwc.dirty;
	if (layout) {
		uint32_t frame, line;
		if (upper || fHwc.dirty || !fUbwc.saved || !hakios_display_scan(&frame, &line) ||
		    (!restore && fUbwc.dirty && fb_ubwc_error(&fUbwc)) ||
		    (meta && !fb_ubwc_global_ok(fUbwcMdss)) ||
		    fCtlRegs[0] != FB_HWC_ROUTE || fCtlRegs[CTL_FLUSH / 4] ||
		    (meta ? address != fb_ubwc_pixels(meta) : (address != fFlipPhys[0] && address != fFlipPhys[1]))) return false;
		/* Never publish SRC2 to hardware separately from its matching SRC0. */
		hakios_mmio_watch("VIG0 UBWC shadow", fPipePhys);
		bool ok = fb_ubwc_stage(&fUbwc, meta);
		hakios_mmio_watch(NULL, 0);
		if (!ok) return false;
	}
	const bool pairFlush = upper || fHwc.dirty;
	if (pairFlush) {
		uint32_t frame, line;
		if (!hakios_display_scan(&frame, &line)) return false;
		if (restore) {
			/* A failed read-back may have taken only some fields.
			 * Permit only the two known routes, never another owner. */
			const uint32_t route = fCtlRegs[0];
			if ((route != FB_HWC_ROUTE && route != FB_HWC_PAIR) || !fb_hwc_routes(&fHwc, route) ||
			    !fb_hwc_layout(&fHwc)) return false;
		} else if (!fb_hwc_matches(&fHwc, fHwc.upper)) {
			return false;
		}
		hakios_mmio_watch("DMA0 and LM0 shadow", FB_HWC_DMA);
		fb_hwc_stage(&fHwc, upper, frame);
		hakios_mmio_watch(NULL, 0);
	}
	if (fFlush.alioth) {
		fAliothExpected = (uint32_t) address;
	}
	__builtin_arm_dsb(0xf);
	pipeWrite(SSPP_SRC0_ADDR, (uint32_t) address, "the scanout pipe's SRC0_ADDR");
	if (fFlush.intf != 0) {
		hakios_mmio_watch("ctl0 CTL_INTF_FLUSH", fCtlPhys + CTL_INTF_FLUSH);
		fCtlRegs[CTL_INTF_FLUSH / 4] = fFlush.intf;
	}
	hakios_mmio_watch("ctl0 CTL_FLUSH", fCtlPhys + CTL_FLUSH);
	fCtlRegs[CTL_FLUSH / 4] = pairFlush ? FB_HWC_BITS : fFlush.trigger;
	__builtin_arm_dsb(0xf);
	hakios_mmio_watch(NULL, 0);
	if (layout) {
		uint32_t frame, line;
		fUbwc.timed = hakios_display_scan(&frame, &line);
		if (fUbwc.timed) fUbwc.frame = frame;
	}
	if (pairFlush) {
		uint32_t frame, line;
		/* The trigger has already been issued. Without a post-trigger
		 * reference count, no poll can release either pair of readers. */
		fHwc.timed = hakios_display_scan(&frame, &line);
		if (fHwc.timed) fHwc.frame = frame;
	}
	return true;
}

/* BUFFER, drawn, to the panel at the next refresh */
void
IOMobileFramebuffer::flipShow(unsigned buffer, uint32_t sid, uint32_t fence)
{
	if (fFlush.alioth && !aliothDisplayClock()) {
		if (!fFlipQuiescing) {
			aliothStop();
		}
		return;
	}
	pipeUnscaled();
	if (!flushAddress(fFlipPhys[buffer])) {
		aliothStop();
		return;
	}
	if (!fFlipQuiescing && fFlipLock != NULL) {
		IOLockLock(fFlipLock);
	}
	fPending = buffer;
	fPendingSurface = NULL;
	if (fBlack) {
		fBlackSid = sid;
		fBlackFence = fence;
	}
	fPendingSwap = fShowingSwap;
	if (!fFlipQuiescing && fFlipLock != NULL) {
		IOLockUnlock(fFlipLock);
	}
	fStatFlips++;
	if (gRotation == 1 && fFlush.alioth) fb_rotation_issue(&fRotation, 0);
	/* Without geometry the loader accepts only addresses near the firmware
	 * framebuffer. A copy at the far end of low DMA is not in that range. */
	if (fFlush.alioth && gAliothNative == 1 && buffer != 0) {
		loader_screen_shown_frame(fFlipPhys[buffer], fPanelWidth, fPanelHeight, fRowBytes);
	} else {
		loader_screen_shown(fFlipPhys[buffer]);
	}
}

/* the window server's surface S itself (at ADDRESS) to the panel at the next refresh, stretched by the pipe: held, and its
 * shownReading up, until another frame has taken its place on the panel (flipSettle) */
void
IOMobileFramebuffer::flipShowSurface(MiniIOSurface * s, uint64_t address, MiniIOSurface **pair, uint32_t fence)
{
	MiniIOSurface * held = pair[0] ? pair[0] : MiniIOSurfaceCopy(s->sid);
	if (!held) return;
	if (!pair[0]) OSIncrementAtomic((volatile SInt32 *)&held->shownReading);
	const bool clock = !fFlush.alioth || aliothDisplayClock();
	const uint32_t meta = held->ubwcOwner ? (uint32_t)address : 0;
	if (clock && !meta) pipeScaled(held);
	if (!clock || !flushAddress(meta ? fb_ubwc_pixels(meta) : address,
	    pair[1] ? (uint32_t)MiniIOSurfaceScanoutAddress(pair[1]) : 0, false, meta)) {
		/* No flush was issued. The previous (possibly double) scanout
		 * still owns its own holds until the firmware latch succeeds. */
		releaseFront(held, pair[1]);
		if (pair[1]) MiniIOSurfaceDrop(pair[1]);
		MiniIOSurfaceDrop(held);
		aliothStop();
		return;
	}
	/* Timestamp after the CTL trigger, before a polling SwapWait can accept it.
	 * These counters are observations only. Do not change the scan model. */
	if (gTimeAt && gAliothFast && fGuard == 2) {
		const uint64_t at = micros(mach_absolute_time());
		if (fb_time_take(gTimeAt, at, &gTimeFlips, 512)) {
			fIssueUs = at;
			if (!hakios_display_scan(&fIssueFrame, &fIssueLine)) fIssueFrame = fIssueLine = ~0u;
		}
	}
	if (!fFlipQuiescing && fFlipLock != NULL) {
		IOLockLock(fFlipLock);
	}
	fPending = FLIP_NONE;
	fPendingSurface = held;
	fPendingUpper = pair[1];
	if (fBlack) fBlackFence = fence;
	fPendingSwap = fShowingSwap;
	if (!fFlipQuiescing && fFlipLock != NULL) {
		IOLockUnlock(fFlipLock);
	}
	fStatFlips++;
	fStatScanned++;
	if (gRotation == 1 && fFlush.alioth) fb_rotation_issue(&fRotation, s->sid);
	/* (the loader's screenshot is of this surface then, at its own size: "oem screenshot") */
	/* Never send a physical address for an encoded frame. Even an older
	 * loader can only fall back to its linear firmware image. */
	if (meta) loader_screen_shown(~0ULL);
	else loader_screen_shown_frame(address, s->info.width, s->info.height, s->info.bytesPerRow);
}

/* Under fLock, once the first drawable is known to be usable. */
void
IOMobileFramebuffer::releaseConsole(void)
{
	if (fGraphics) return;
	fGraphics = true;
	PE_initialize_console(NULL, kPEGraphicsMode);
	PE_initialize_console(NULL, kPEReleaseScreen);
}

/*
 * Whether this swap's frame can be shown as it is: the one layer, at the bottom, a surface of the window server's made in
 * one piece for the controller (BGRA, its whole picture over the whole display), and nothing that reads the frame as
 * drawn here (a recording, fb_diff; a video's layer of two planes is one more layer). Its address, or NULL.
 */
bool
IOMobileFramebuffer::wholePage(const uint8_t * swap, MiniIOSurface * s)
{
	int32_t src[4], dst[4];

	if (!s || !swapWord(swap, SWAP_SURFACE(0)) || s->info.bytesPerElement != 4 || s->info.planeCount) return false;
	for (unsigned layer = 1; layer < SWAP_LAYERS; layer++) {
		if (swapWord(swap, SWAP_SURFACE(layer))) return false;
	}
	memcpy(src, swap + SWAP_SOURCE(0), sizeof(src));
	memcpy(dst, swap + SWAP_DEST(0), sizeof(dst));
	return fb_full_rect(src, s->info.width, s->info.height) && fb_full_rect(dst, fWidth, fHeight);
}

MiniIOSurface *
IOMobileFramebuffer::scanoutOf(const uint8_t * swap, MiniIOSurface ** surfaces, uint64_t * address)
{
	MiniIOSurface * s = surfaces[0];
	if (!fScanoutOK || fRecBase != NULL || fDiff || !wholePage(swap, s)) return NULL;
	*address = MiniIOSurfaceScanoutAddress(s);
	if (s->ubwcOwner) {
		if (!fUbwc.saved || !fb_ubwc_slot(*address)) return NULL;
	} else if (fUbwc.saved && MiniIOSurfaceScanoutCompressed()) return NULL;
	if (fFlush.alioth && (!fAliothLatched || s->drawn == 0 || s->info.width != fWidth || s->info.height != fHeight ||
	    !fb_alioth_frame(gAliothNative, *address, s->info.width, s->info.height, s->info.bytesPerRow, s->info.pixelFormat,
	    s->info.offset, s->info.allocSize) || (fWidth != 828 && !fb_alioth_big_frame(*address, s->info.allocSize, PAGE_SIZE)))) {
		/* (why, once the display has been shown a frame of its own: HZ3 of 2026-12-28 copied every third) */
		static uint32_t told, last;

		if (fAliothLatched && s->sid != last && told < 12) {
			told++;
			last = s->sid;
			IOLog("MiniIOMobileFramebuffer: alioth: a frame of surface %u is copied: address %#llx, drawn %u, %ux%u stride %u\n", s->sid,
			    *address, s->drawn != 0, s->info.width, s->info.height, (uint32_t) s->info.bytesPerRow);
		}
		return NULL;
	}
	return *address != 0 && (*address & 63) == 0 ? s : NULL;
}

bool
MiniDisplayShotsEnabled(void)
{
	return gFlipping && gFlipping->fUbwc.saved && MiniIOSurfaceScanoutCompressed() &&
	    !gFlipping->fUbwcStop && !gFlipping->fFlipQuiescing;
}

/* Do not involve a new DPU transfer or wait for a new swap. The last
 * confirmed frame may be stationary. Release the flip lock before taking
 * the GPU lock. No pixel address goes to the caller. */
MiniIOSurface *
MiniDisplayShot(int pid, uint32_t *writer)
{
	IOMobileFramebuffer *fb = gFlipping;
	if (!fb || !MiniDisplayShotsEnabled() || !fb->fFlipLock) return NULL;
	IOLockLock(fb->fFlipLock);
	MiniIOSurface *s = fb->fFrontSurface;
	uint32_t sid = 0;
	if (MiniDisplayShotsEnabled() && fb->fFlipCount && !fb->fFrontUpper && s &&
	    pid > 0 && s->ubwcOwner == pid && __atomic_load_n(&s->pairAccess.readers, __ATOMIC_ACQUIRE)) {
		*writer = __atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE);
		if (*writer) sid = s->sid;
	}
	IOLockUnlock(fb->fFlipLock);
	/* Do not nest the surface table lock inside the flip lock. Reject
	 * SID reuse and recheck the writer again under gGPULock at submit. */
	MiniIOSurface *hold = sid ? MiniIOSurfaceCopy(sid) : NULL;
	if (hold && (hold != s || hold->ubwcOwner != pid ||
	    __atomic_load_n(&hold->drawn, __ATOMIC_ACQUIRE) != *writer)) {
		MiniIOSurfaceDrop(hold);
		return NULL;
	}
	return hold;
}

/* Before the kernel gives the phone back to the loader: the frame on the panel put into the firmware's buffer, which is
 * shown again -- the loader and the UEFI draw into that one (loader_return.c) */
void
IOMobileFramebuffer::flipQuiesce(void)
{
	/* May be called on panic. No wait for a timer or a stopped CPU. */
	__atomic_store_n(&fHealthStop, true, __ATOMIC_RELEASE);
	MiniIOSurface * surface;
	unsigned shown;
	const bool audit = fHwc.audited;
	const bool active = fHwc.dirty;
	if (fFlipCount == 0 && !fHwc.quarantine && !fUbwc.dirty) {
		return;
	}
	fFlipQuiescing = true;
	if (fUbwc.saved && MiniIOSurfaceScanoutCompressed()) {
		/* No CPU draw or reader retirement on return, including a panic
		 * between the shadow writes and their CTL trigger. */
		const uint32_t error = aliothDisplayClock() ? fb_ubwc_error(&fUbwc) : ~0u;
		const bool ok = aliothLatch(fFlipPhys[0]) && fb_ubwc_matches(&fUbwc);
		IOLog("fb-ubwc: exit restored=%u latched=%u error=%#x%s\n", ok, fUbwcFrames, error,
		    ok && !error ? "" : " STOP");
		fFlipCount = 0;
		loader_screen_shown(0);
		return;
	}
	if (fHwc.dirty || fHwc.quarantine) {
		/* No lock, allocation or drawing into a possibly live boot
		 * buffer. Use the firmware image already there. No reader is
		 * released at hand-back, including when the clock was lost. */
		const bool returned = aliothLatch(fFlipPhys[0]);
		IOLog("fb-hwc: exit restored=%u pairs=%u retired=%u active=%u fallback=%u!%s\n",
		    returned, fHwc.pairs, fHwc.retired, active, fHwc.fallback, returned ? "" : " STOP");
		fFlipCount = 0;
		loader_screen_shown(0);
		return;
	}
	surface = fPendingSurface != NULL ? fPendingSurface : fPending == FLIP_NONE ? fFrontSurface : NULL;
	shown = fPending != FLIP_NONE ? fPending : fFront;
	if (surface != NULL) {
		/* (the window server's surface on the panel: drawn into the firmware's buffer, scaled, as a frame was before) */
		int32_t whole[4] = { 0, 0, 0, 0 };

		fBase = fFlipVirt[0];
		/*
		 * by this thread alone: the other processors are stopped by now and nothing may wait here (preemption is off) --
		 * handed out to the helpers, the rows waited on a lock, and the end of every run that the clock ended
		 * (loader_return_after, two hours) was a panic, "Attempt to take mutex with preemption disabled", and a hung phone
		 */
		fThreads = 1;
		drawLayer(surface, whole, whole);
	} else if (shown != 0 && shown != FLIP_NONE) {
		for (uint32_t y = 0; y < fPanelHeight; y++) {
			const volatile uint64_t * from = (const volatile uint64_t *) (fFlipVirt[shown] + (size_t) y * fRowBytes);
			volatile uint64_t * to = (volatile uint64_t *) (fFlipVirt[0] + (size_t) y * fRowBytes);

			for (uint32_t x = 0; x < fPanelWidth / 2; x++) {
				to[x] = from[x];
			}
		}
	}
	if (fFlush.alioth) {
		const bool returned = aliothLatch(fFlipPhys[0]);
		if (audit) {
			const bool exact = returned && aliothDisplayClock() && fb_hwc_matches(&fHwc, 0);
			IOLog("fb-hwc: exit restored=%u pairs=%u retired=%u active=%u fallback=%u!%s\n",
			    exact, fHwc.pairs, fHwc.retired, active, fHwc.fallback, exact ? "" : " STOP");
		}
		if (!returned && gAliothNative == 1) {
			IOLog("fb-native: firmware latch unconfirmed restored=0 exit=1\n");
		}
	} else {
		flipShow(0);
	}
	fBase = fFlipVirt[0];
	fFlipCount = 0;
	loader_screen_shown(0);
}

extern "C" void
hakios_display_poll_settle(void)
{
	if (gFlipping != NULL) {
		gFlipping->pollFlipSettle();
	}
}

/* pictures handed over and not shown yet: while there is one, the page on the panel will be left (BoardGPU.cpp submit()) */
extern "C" uint32_t
hakios_display_swaps_waiting(void)
{
	return gFlipping != NULL ? gFlipping->swapsWaiting() : 0;
}

extern "C" void
hakios_display_quiesce(void)
{
	if (gFlipping != NULL) {
		gFlipping->flipQuiesce();
	}
	/* Also covers a failed timing trial or a flip that stopped during the run. */
	hakios_alioth_panel_quiesce();
}

void
IOMobileFramebuffer::record(MiniIOSurface * s)
{
	struct rec_header * header = (struct rec_header *) fRecBase;
	uint64_t now = mach_absolute_time(), since_first, since_start = 0, frame_size;
	struct rec_frame * frame;
	uint8_t * to;

	if (fFirstFrame == 0) {
		fFirstFrame = now;
	}
	if (fRecBase == NULL || fRecDone || s->info.width < fWidth || s->info.height < fHeight) {
		return;
	}
	absolutetime_to_nanoseconds(now - fFirstFrame, &since_first);
	if (since_first < (uint64_t) gRecStart * NSEC_PER_SEC) {
		return;
	}
	if (fRecFirst == 0) {
		uint64_t began;

		fRecFirst = now;
		absolutetime_to_nanoseconds(now, &began);
		header->began = began;
		IOLog("MiniIOMobileFramebuffer: the recording begins at %llu.%03llu s of the kernel's time (mach_absolute_time)\n",
		    began / NSEC_PER_SEC, began / NSEC_PER_MSEC % 1000);
	}
	absolutetime_to_nanoseconds(now - fRecFirst, &since_start);
	frame_size = sizeof(*frame) + (uint64_t) header->width * header->height * 3;
	if (since_start > (uint64_t) gRecSeconds * NSEC_PER_SEC || (fRecUsed + frame_size > fRecSize && !gRecRing)) {
		fRecDone = true;
		IOLog("MiniIOMobileFramebuffer: recording finished: %u frames, %llu MB\n", header->frames, fRecUsed >> 20);
		return;
	}
	if (fRecUsed + frame_size > fRecSize) {
		/* (rec_ring) round again: over the oldest, which is the next one */
		fRecUsed = sizeof(*header);
		fRecWrapped = true;
	}
	frame = (struct rec_frame *) (fRecBase + fRecUsed);
	/*
	 * The surface it came from and the low bits of its last GPU submission ride in the time's top bits -- a run is far
	 * shorter than 2^40 ns -- for telling which buffer a frame that flickers was: tools/recording.py writes them to tags.txt
	 */
	frame->nanoseconds = (since_start & ((1ull << 40) - 1)) | (uint64_t) (s->sid & 0xffff) << 40 | (uint64_t) (s->drawn & 0xff) << 56;
	to = (uint8_t *) (frame + 1);
	/* (a frame of another surface than the first, smaller, or one whose rows are not in its memory: not recorded) */
	if (header->width == 0 || header->height == 0 ||
	    !s->holds((uint64_t) ((header->height - 1) * REC_STEP + 1) * s->info.bytesPerRow,
	    (uint64_t) ((header->width - 1) * REC_STEP + 2) * 4)) {
		return;
	}
	for (uint32_t y = 0; y < header->height; y++) {
		const uint32_t * from = (const uint32_t *) (s->pixels() + (size_t) (y * REC_STEP + 1) * s->info.bytesPerRow);

		for (uint32_t x = 0; x < header->width; x++) {
			uint32_t pixel = from[x * REC_STEP + 1];        /* B G R A in memory */

			*to++ = (uint8_t) (pixel >> 16);
			*to++ = (uint8_t) (pixel >> 8);
			*to++ = (uint8_t) pixel;
		}
	}
	fRecUsed += frame_size;
	if (!fRecWrapped) {
		header->frames++;
		loader_recording[1] = fRecUsed;
	} else {
		/* the memory full of frames: all of them are handed over, from the one after this */
		header->oldest = (uint32_t) ((fRecUsed - sizeof(*header)) / frame_size);
		if (header->oldest >= header->frames) {
			header->oldest = 0;
		}
		loader_recording[1] = sizeof(*header) + (uint64_t) header->frames * frame_size;
	}
}

MiniIOSurface *
IOMobileFramebuffer::defaultSurface(void)
{
	IOLockLock(fLock);
	if (fDefaultSurface == NULL) {
		fDefaultSurface = MiniIOSurfaceCreateSimple(fWidth, fHeight, FOURCC('B', 'G', 'R', 'A'), gDefaultDirect != 0);
	}
	IOLockUnlock(fLock);
	return fDefaultSurface;
}

/*
 * Two pixels mixed: `w` of 256 of the second. Two of the four channels at a time, in one word.
 */
static inline uint32_t
blend(uint32_t a, uint32_t b, uint32_t w)
{
	uint32_t rb = ((a & 0xff00ff) * (256 - w) + (b & 0xff00ff) * w) >> 8 & 0xff00ff;
	uint32_t ga = ((a >> 8 & 0xff00ff) * (256 - w) + (b >> 8 & 0xff00ff) * w) & 0xff00ff00;

	return rb | ga;
}

/* A premultiplied pixel `s` over `d` (fb_yuv). */
static inline uint32_t
over(uint32_t s, uint32_t d)
{
	uint32_t a = s >> 24, k = 255 - a;

	if (a == 255) {
		return s;
	}
	if (a == 0 && (s & 0xffffff) == 0) {
		return d;
	}
	uint32_t rb = (s & 0xff00ff) + (((d & 0xff00ff) * k + 0x800080) >> 8 & 0xff00ff);
	uint32_t ga = (s >> 8 & 0xff00ff) + (((d >> 8 & 0xff00ff) * k + 0x800080) >> 8 & 0xff00ff);

	/* (premultiplied: a channel is at most the alpha, so each sum stays within its byte) */
	return (rb & 0xff00ff) | (ga & 0xff00ff) << 8;
}

/*
 * Where the middle of the `i`th of `out` pixels falls among `in` of them, in 256ths of a pixel,
 * kept within the first and the last.
 */
static inline int64_t
sample_at(int64_t i, int64_t in, int64_t out)
{
	int64_t at = ((2 * i + 1) * in - out) * 128 / out;

	return at < 0 ? 0 : at > (in - 1) * 256 ? (in - 1) * 256 : at;
}

/*
 * The rows of one layer, from `y0` to `y1` (panel rows), as drawLayer() has worked them out:
 * scaling a whole frame takes one processor some 9 ms, so with boot-arg fb_threads=N it is shared
 * out between N of them, each with rows of its own and a row of blending of its own.
 */
struct RowJob {
	const uint8_t * pixels;
	uint32_t        stride;
	int32_t         sx, sy, sw, sh, px0, py0, px1, py1, cx0, cx1;
	int32_t         cy0, cy1;               /* the rows of [py0, py1) that are on the panel (as cx0, cx1 its columns) */
	bool            filter, unscaled, over;
	uint64_t        target;                 /* the panel's readout it is for (scanWaitRows()) */
};

void
IOMobileFramebuffer::drawRows(const RowJob * job, int32_t y0, int32_t y1, uint32_t * blendRow)
{
	const uint8_t * pixels = job->pixels;
	uint32_t stride = job->stride;
	int32_t sx = job->sx, sy = job->sy, sw = job->sw, sh = job->sh;
	int32_t px0 = job->px0, py0 = job->py0, py1 = job->py1, cx0 = job->cx0, cx1 = job->cx1;
	bool filter = job->filter;
	bool timely = scanWaitRows(y0 > 0 ? y0 : 0, y1, job->target);

	for (int32_t y = y0; y < y1; y++) {
		const uint32_t * from;
		uint32_t * to;

		if (y < 0 || (uint32_t) y >= fPanelHeight) {
			continue;
		}
		to = (uint32_t *) ((fBackBuffer ? fBackBuffer : fBase) + (size_t) y * fRowBytes);
		if (job->unscaled) {
			/* not scaled at all */
			if (job->over) {
				const uint32_t * row = (const uint32_t *) (pixels + (size_t) (sy + y - py0) * stride) + sx;

				for (int32_t x = 0; x < sw; x++) {
					to[px0 + x] = over(row[x], to[px0 + x]);
				}
				continue;
			}
			memcpy(to + px0, pixels + (size_t) (sy + y - py0) * stride + (size_t) sx * 4, (size_t) sw * 4);
			continue;
		}
		if (filter) {
			int64_t at = sample_at(y - py0, sh, py1 - py0);
			uint32_t row = (uint32_t) (at >> 8), weight = (uint32_t) (at & 255);
			const uint32_t * upper = (const uint32_t *) (pixels + (size_t) (sy + row) * stride) + sx;

			if (weight == 0 || row + 1 >= (uint32_t) sh) {
				from = upper;
			} else {
				const uint32_t * lower = (const uint32_t *) (pixels + (size_t) (sy + row + 1) * stride) + sx;
				uint32_t first = fColumn[cx0], last = fColumn[cx1 - 1] + 1 < (uint32_t) sw ? fColumn[cx1 - 1] + 1 : fColumn[cx1 - 1];

				uint32_t * __restrict mixed = blendRow;

				for (uint32_t c = first; c <= last; c++) {
					uint32_t a = upper[c], b = lower[c];

					mixed[c] = a == b ? a : blend(a, b, weight);           /* (most of a screen is the same as next to it) */
				}
				from = blendRow;
			}
		} else {
			from = (const uint32_t *) (pixels + (size_t) (sy + (int64_t) (y - py0) * sh / (py1 - py0)) * stride);
		}
		if (fDiff) {
			for (int32_t x = cx0; x < cx1; x++) {
				uint32_t value = filter ? blend(from[fColumn[x]], from[fColumn[x] + (fColumnWeight[x] != 0)], fColumnWeight[x]) :
				    from[fColumn[x]];

				if (to[x] != value) {
					fDiffPixels++;
					fDiffLeft = (uint32_t) x < fDiffLeft ? (uint32_t) x : fDiffLeft;
					fDiffRight = (uint32_t) x > fDiffRight ? (uint32_t) x : fDiffRight;
					fDiffTop = (uint32_t) y < fDiffTop ? (uint32_t) y : fDiffTop;
					fDiffBottom = (uint32_t) y > fDiffBottom ? (uint32_t) y : fDiffBottom;
				}
			}
		}
		if (filter) {
			const uint32_t * __restrict column = fColumn + cx0;
			const uint16_t * __restrict weights = fColumnWeight + cx0;
			uint32_t * __restrict out = to + cx0;

			for (uint32_t i = 0, n = (uint32_t) (cx1 - cx0); i < n; i++) {
				uint32_t c = column[i], w = weights[i], a = from[c];
				uint32_t value = w == 0 || a == from[c + 1] ? a : blend(a, from[c + 1], w);

				out[i] = job->over ? over(value, out[i]) : value;
			}
		} else if (job->over) {
			for (int32_t x = cx0; x < cx1; x++) {
				to[x] = over(from[fColumn[x]], to[x]);
			}
		} else {
			for (int32_t x = cx0; x < cx1; x++) {
				to[x] = from[fColumn[x]];
			}
		}
	}
	if (!timely || !scanInTime(y0 > 0 ? y0 : 0, job->target)) {
		__atomic_fetch_add(&fScanLate, 1, __ATOMIC_RELAXED);
	}
}

/*
 * Share `share` of fThreads of a layer's rows. Written for a readout of the panel (job->target), the
 * shares are stripes taken in turn, so that all the drawers go down the frame together, top first,
 * ahead of the readout that comes down after them: the top of the frame is done almost at once and
 * the frame needs to be begun only a little before its readout. Without, each share is one block.
 */
#define SCAN_STRIPE     16

void
IOMobileFramebuffer::drawShare(const RowJob * job, unsigned share, uint32_t * blendRow)
{
	int32_t rows = job->cy1 - job->cy0;

	if (job->target == 0) {
		drawRows(job, job->cy0 + (int32_t) ((int64_t) rows * share / fThreads),
		    job->cy0 + (int32_t) ((int64_t) rows * (share + 1) / fThreads), blendRow);
		return;
	}
	for (int32_t y = job->cy0 + (int32_t) share * SCAN_STRIPE; y < job->cy1; y += (int32_t) fThreads * SCAN_STRIPE) {
		drawRows(job, y, y + SCAN_STRIPE < job->cy1 ? y + SCAN_STRIPE : job->cy1, blendRow);
	}
}

/* A helper of the scaling (fb_threads): waits for rows to do, does them, says so. */
void
IOMobileFramebuffer::helperMain(void * self, wait_result_t result __unused)
{
	IOMobileFramebuffer * fb = (IOMobileFramebuffer *) self;
	unsigned index;
	uint64_t done = 0;
	bool bound = false;

	IOLockLock(fb->fHelperLock);
	index = fb->fHelpersStarted++;
	IOLockUnlock(fb->fHelperLock);
	for (;;) {
		const RowJob * job;
		uint32_t * blend;

		IOLockLock(fb->fHelperLock);
		while (fb->fHelperGeneration == done) {
			IOLockSleep(fb->fHelperLock, &fb->fHelperGeneration, THREAD_UNINT);
		}
		done = fb->fHelperGeneration;
		job = fb->fHelperJob;
		IOLockUnlock(fb->fHelperLock);
		if (!bound) {
			bound = true;           /* (at the first frame: every core is up by then) */
			bindDrawer(index + 1, "a helper");
		}
		if (job->pixels == NULL) {
			int32_t y0 = (int32_t) ((int64_t) fb->fPanelHeight * (index + 1) / fb->fThreads);
			int32_t y1 = (int32_t) ((int64_t) fb->fPanelHeight * (index + 2) / fb->fThreads);
			if (y1 > y0 && fb->fBackBuffer != NULL && fb->fBase != NULL) {
				bool timely = scanWaitRows(y0, y1, job->target);

				toPanel(fb->fBase + (size_t) y0 * fb->fRowBytes, fb->fBackBuffer + (size_t) y0 * fb->fRowBytes, (size_t) (y1 - y0) * fb->fRowBytes);
				if (!timely || !scanInTime(y0, job->target)) {
					__atomic_fetch_add(&fb->fScanLate, 1, __ATOMIC_RELAXED);
				}
			}
		} else {
			blend = fb->fHelperBlend[index];
			fb->drawShare(job, index + 1, blend);
		}
		IOLockLock(fb->fHelperLock);
		fb->fHelpersBusy--;
		if (fb->fHelpersBusy == 0) {
			IOLockWakeup(fb->fHelperLock, &fb->fHelpersBusy, true);
		}
		IOLockUnlock(fb->fHelperLock);
	}
}

/*
 * The model of the panel's readouts (gPanel), from its counters, watched for up to a tenth of a second:
 * two lines of one readout give the time a line takes, the beginnings of two readouts the period.
 * Anything that does not look like a command-mode panel's readout leaves the model off, and this
 * driver as it was without one.
 */
void
IOMobileFramebuffer::scanCalibrate(void)
{
	uint64_t deadline = mach_absolute_time() + usToAbs(100000), at[2] = { 0, 0 }, start = 0, now;
	uint32_t frame, line, frames[2] = { 0, 0 }, lines[2] = { 0, 0 }, firstFrame = 0;
	bool counting = false;

	if (!hakios_display_scan_start()) {
		printf("MiniIOMobileFramebuffer: panel scan: no readout counters on this board: frames written at once\n");
		return;
	}
	gPanel.lines = fPanelHeight;
	while ((now = mach_absolute_time()) < deadline) {
		if (!hakios_display_scan(&frame, &line)) {
			return;
		}
		now = mach_absolute_time();
		if (line >= 100 && line + 100 < fPanelHeight) {
			if (!counting || frame != frames[0] || line < lines[0]) {
				at[0] = now, lines[0] = line, frames[0] = frame, counting = true;    /* (a readout of its own) */
			} else if (line >= lines[0] + 400) {
				at[1] = now, lines[1] = line, frames[1] = frame;
				gPanel.line_ticks = (at[1] - at[0]) / (lines[1] - lines[0]);
				start = at[1] - (uint64_t) lines[1] * gPanel.line_ticks;
				firstFrame = frame;
				break;
			}
		}
		IODelay(40);
	}
	if (start == 0) {
		printf("MiniIOMobileFramebuffer: panel scan: no readout seen in 100 ms: frames written at once\n");
		return;
	}
	/* the beginning of a later readout, for the period */
	while ((now = mach_absolute_time()) < deadline) {
		if (!hakios_display_scan(&frame, &line)) {
			return;
		}
		now = mach_absolute_time();
		if (frame != firstFrame && line >= 100 && line + 100 < fPanelHeight) {
			uint64_t later = now - (uint64_t) line * gPanel.line_ticks, period = (later - start) / (frame - firstFrame);
			uint64_t ns;

			absolutetime_to_nanoseconds(period, &ns);
			/* (a command-mode panel's readout takes half a refresh or so; a video panel's is the refresh but its blanking) */
			if (ns < NSEC_PER_SEC / 130 || ns > NSEC_PER_SEC / 45 ||
			    gPanel.line_ticks * fPanelHeight >= (hakios_display_scan_video() ? period : period * 9 / 10)) {
				printf("MiniIOMobileFramebuffer: panel scan: implausible (%llu us a refresh, %llu us a readout): "
				    "frames written at once\n", ns / 1000, micros(gPanel.line_ticks * fPanelHeight));
				return;
			}
			gPanel.period = period;
			gPanel.start = gPanel.ref_start = later;
			gPanel.frame = gPanel.ref_frame = frame;
			gPanel.ok = true;
			printf("MiniIOMobileFramebuffer: panel scan: a refresh every %llu us, read out in %llu us (%llu ns a line): "
			    "frames go to the panel between its readouts, the window server's refresh is the panel's\n", ns / 1000,
			    micros(gPanel.line_ticks * fPanelHeight), micros(gPanel.line_ticks * 1000));
			return;
		}
		IODelay(40);
	}
	printf("MiniIOMobileFramebuffer: panel scan: no second readout in 100 ms: frames written at once\n");
}
/*
 * (backend soft) The light has changed: the frame in memory shown again, darkened as it now is, at
 * once and not only with the next frame (a still screen may not get one for minutes). Under the lock
 * show() draws under, one processor: the helpers belong to show().
 */
void
IOMobileFramebuffer::lightChanged(void)
{
	if (gLightFramebuffer != NULL && gLightFramebuffer->fLightCall != NULL) {
		thread_call_enter(gLightFramebuffer->fLightCall);
	}
}

void
IOMobileFramebuffer::lightCall(thread_call_param_t self, thread_call_param_t unused __unused)
{
	((IOMobileFramebuffer *) self)->redrawForLight();
}

void
IOMobileFramebuffer::redrawForLight(void)
{
	IOLockLock(fLock);
	if (fBackBuffer != NULL && fGraphics) {
		toPanel(fBase, fBackBuffer, (size_t) fPanelHeight * fRowBytes);
	}
	IOLockUnlock(fLock);
}

void
IOMobileFramebuffer::copyBackBuffer(void)
{
	if (fBackBuffer == NULL || !fGraphics) {
		return;
	}
	if (fThreads <= 1 || fHelpersStarted + 1 < fThreads) {
		bool timely = scanWaitRows(0, (int32_t) fPanelHeight, fScanTarget);

		toPanel(fBase, fBackBuffer, (size_t) fPanelHeight * fRowBytes);
		if (!timely || !scanInTime(0, fScanTarget)) {
			__atomic_fetch_add(&fScanLate, 1, __ATOMIC_RELAXED);
		}
		return;
	}
	RowJob copyJob;
	bzero(&copyJob, sizeof(copyJob));
	copyJob.pixels = NULL;
	copyJob.target = fScanTarget;

	IOLockLock(fHelperLock);
	fHelperJob = &copyJob;
	fHelpersBusy = fThreads - 1;
	fHelperGeneration++;
	IOLockWakeup(fHelperLock, &fHelperGeneration, false);
	IOLockUnlock(fHelperLock);

	/* Thread 0 takes partition 0 */
	int32_t y0 = 0;
	int32_t y1 = (int32_t) ((int64_t) fPanelHeight / fThreads);
	bool timely = scanWaitRows(y0, y1, fScanTarget);

	toPanel(fBase, fBackBuffer, (size_t) (y1 - y0) * fRowBytes);
	if (!timely || !scanInTime(y0, fScanTarget)) {
		__atomic_fetch_add(&fScanLate, 1, __ATOMIC_RELAXED);
	}

	IOLockLock(fHelperLock);
	while (fHelpersBusy != 0) {
		IOLockSleep(fHelperLock, &fHelpersBusy, THREAD_UNINT);
	}
	IOLockUnlock(fHelperLock);
}


/* A layer whose rows would be read past its surface's memory (MiniIOSurface::holds()): said, a few times, and not drawn. */
static void
outside(MiniIOSurface * s, const char * what)
{
	static unsigned told;

	if (told++ < 8) {
		IOLog("MiniIOMobileFramebuffer: %s of surface %u (%ux%u, %u bytes a row, at %u of %u bytes) would be read past its "
		    "memory: not drawn\n", what, s->sid, s->info.width, s->info.height, s->info.bytesPerRow, s->info.offset,
		    s->info.allocSize);
	}
}

/*
 * A span of a layer's destination on the display, `at` and `length` long, as a span of the panel, [*p0, *p1). Worked out in
 * 64 bits, and a span more than 2^30 pixels off is not drawn: what is worked out from it (x - px0, px1 - px0) stays within
 * 32 bits, where a span of the client's numbers wrapped round onto the panel in 32 bits would read past the layer's rows
 * (fb_filter=0) when the panel is larger than the display (fbscale=). Whether there is a span at all.
 */
static bool
panelSpan(int32_t at, int32_t length, uint32_t display, uint32_t panel, int32_t * p0, int32_t * p1)
{
	int64_t from = (int64_t) at * panel / display, to = ((int64_t) at + length) * panel / display;

	if (to <= from || from < -(1LL << 30) || to > (1LL << 30)) {
		return false;
	}
	*p0 = (int32_t) from;
	*p1 = (int32_t) to;
	return true;
}

/*
 * fb_yuv: a rectangle of a two-plane YCbCr surface ('420f' full range, '420v' video range: luma, then interleaved
 * Cb Cr at half size each way) on the screen, by nearest neighbour, on this thread, BT.601 as CoreVideo's camera
 * buffers say. Where the layer's numbers do not make sense nothing is drawn. Whether it drew anything.
 */
bool
IOMobileFramebuffer::drawYUV(MiniIOSurface * s, const int32_t * src, const int32_t * dst)
{
	const struct minisurf_plane * luma = &s->planes[0], * chroma = &s->planes[1];
	const uint8_t * base = s->pixels();
	const bool video = s->info.pixelFormat == FOURCC('4', '2', '0', 'v');
	int32_t sx = src[0], sy = src[1], sw = src[2], sh = src[3];
	int32_t dx = dst[0], dy = dst[1], dw = dst[2], dh = dst[3];
	int32_t px0, py0, px1, py1;

	if (base == NULL || s->info.planeCount != 2 || luma->width == 0 || luma->height == 0 || chroma->width == 0 ||
	    chroma->height == 0) {
		return false;
	}
	if (sw <= 0 || sh <= 0) {
		sx = sy = 0;
		sw = (int32_t) luma->width;
		sh = (int32_t) luma->height;
	}
	if (dw <= 0 || dh <= 0) {
		dx = dy = 0;
		dw = (int32_t) fWidth;
		dh = (int32_t) fHeight;
	}
	{
		static unsigned told;

		if (told < 3) {
			told++;
			IOLog("MiniIOMobileFramebuffer: fb_yuv: surface %u '%c%c%c%c' %ux%u row %u, planes: %ux%u row %u at %u, %ux%u row %u at "
			    "%u (%u bytes an element); from %d,%d %dx%d to %d,%d %dx%d\n", s->sid, (int) (s->info.pixelFormat >> 24 & 0xff),
			    (int) (s->info.pixelFormat >> 16 & 0xff), (int) (s->info.pixelFormat >> 8 & 0xff), (int) (s->info.pixelFormat & 0xff),
			    s->info.width, s->info.height, s->info.bytesPerRow, luma->width, luma->height, luma->bytesPerRow, luma->offset,
			    chroma->width, chroma->height, chroma->bytesPerRow, chroma->offset, chroma->bytesPerElement, sx, sy, sw, sh, dx, dy,
			    dw, dh);
		}
	}
	if (sx < 0 || sy < 0 || (uint32_t) (sx + sw) > luma->width || (uint32_t) (sy + sh) > luma->height) {
		return false;
	}
	/* (the luma rows read, and the chroma rows -- half as many, the last one again past its height -- in the surface's memory) */
	{
		uint64_t chroma_row = MIN((uint32_t) (sy + sh - 1) / 2, chroma->height - 1);
		uint64_t chroma_bytes = (uint64_t) MIN((uint32_t) (sx + sw - 1) / 2, chroma->width - 1) * 2 + 2;

		if (!s->holds(luma->offset + (uint64_t) (sy + sh - 1) * luma->bytesPerRow, (uint64_t) (sx + sw)) ||
		    !s->holds(chroma->offset + chroma_row * chroma->bytesPerRow, chroma_bytes)) {
			outside(s, "a YCbCr layer");
			return false;
		}
	}
	if (!panelSpan(dx, dw, fWidth, fPanelWidth, &px0, &px1) || !panelSpan(dy, dh, fHeight, fPanelHeight, &py0, &py1)) {
		return false;
	}
	for (int32_t y = py0 > 0 ? py0 : 0; y < py1 && (uint32_t) y < fPanelHeight; y++) {
		const int32_t row = sy + (int32_t) ((int64_t) (y - py0) * sh / (py1 - py0));
		const uint8_t * yl = base + luma->offset + (size_t) row * luma->bytesPerRow;
		const uint8_t * cl = base + chroma->offset + (size_t) (row / 2 < (int32_t) chroma->height ? row / 2 :
		    (int32_t) chroma->height - 1) * chroma->bytesPerRow;
		uint32_t * to = (uint32_t *) ((fBackBuffer ? fBackBuffer : fBase) + (size_t) y * fRowBytes);

		for (int32_t x = px0 > 0 ? px0 : 0; x < px1 && (uint32_t) x < fPanelWidth; x++) {
			const int32_t column = sx + (int32_t) ((int64_t) (x - px0) * sw / (px1 - px0));
			const int32_t c2 = (column / 2 < (int32_t) chroma->width ? column / 2 : (int32_t) chroma->width - 1) * 2;
			int32_t yv = yl[column], cb = cl[c2] - 128, cr = cl[c2 + 1] - 128;
			int32_t r, g, b;

			if (video) {
				yv = (yv - 16) * 298 >> 8;
				cb = cb * 255 / 224;
				cr = cr * 255 / 224;
			}
			r = yv + (359 * cr >> 8);
			g = yv - ((88 * cb + 183 * cr) >> 8);
			b = yv + (454 * cb >> 8);
			r = r < 0 ? 0 : r > 255 ? 255 : r;
			g = g < 0 ? 0 : g > 255 ? 255 : g;
			b = b < 0 ? 0 : b > 255 ? 255 : b;
			to[x] = 0xff000000u | (uint32_t) r << 16 | (uint32_t) g << 8 | (uint32_t) b;
		}
	}
	return true;
}

/*
 * Put a rectangle of a 32-bit surface on the screen. `dst` is in display coordinates; the
 * panel may be of another size, and the layer itself may be scaled: both are done in one
 * step, bilinear (or nearest neighbour: fb_filter=0).
 */
void
IOMobileFramebuffer::drawLayer(MiniIOSurface * s, const int32_t * src, const int32_t * dst)
{
	int32_t sx = src[0], sy = src[1], sw = src[2], sh = src[3];
	int32_t dx = dst[0], dy = dst[1], dw = dst[2], dh = dst[3];
	int32_t px0, py0, px1, py1, cx0, cx1, cy0, cy1;
	bool filter = gFilter != 0;
	RowJob job;

	if (sw <= 0 || sh <= 0) {
		sx = sy = 0;
		sw = (int32_t) s->info.width;
		sh = (int32_t) s->info.height;
	}
	if (dw <= 0 || dh <= 0) {
		dx = dy = 0;
		dw = (int32_t) fWidth;
		dh = (int32_t) fHeight;
	}
	if (sx < 0 || sy < 0 || (uint32_t) (sx + sw) > s->info.width || (uint32_t) (sy + sh) > s->info.height) {
		return;
	}
	/* (the rows read are in the surface's memory: its last row's last pixel, four bytes a pixel, is) */
	if (!s->holds((uint64_t) (sy + sh - 1) * s->info.bytesPerRow, (uint64_t) (sx + sw) * 4)) {
		outside(s, "a layer");
		return;
	}
	/* the rectangle on the panel, and the part of it that is on the panel: none, nothing is drawn */
	if (!panelSpan(dx, dw, fWidth, fPanelWidth, &px0, &px1) || !panelSpan(dy, dh, fHeight, fPanelHeight, &py0, &py1)) {
		return;
	}
	/*
	 * (a layer wholly left or right of the panel has no columns, cx1 <= cx0: drawRows() would blend its rows from
	 * fColumn[cx0] to fColumn[cx1 - 1], read outside fColumn or left there by another layer -- past the surface's rows
	 * and blendRow both. One above or below the panel has no rows; of a tall one only those on the panel are gone through.)
	 */
	cx0 = px0 < 0 ? 0 : px0;
	cx1 = px1 > (int32_t) fPanelWidth ? (int32_t) fPanelWidth : px1;
	cy0 = py0 < 0 ? 0 : py0;
	cy1 = py1 > (int32_t) fPanelHeight ? (int32_t) fPanelHeight : py1;
	if (cx1 <= cx0 || cy1 <= cy0) {
		return;
	}
	/* (blending, a row of the picture mixed from two: room for it, for every one who draws rows) */
	/* The boot CPU may be alone with preemption disabled at hand-back. The
	 * first direct frame can be wider than every layer copied so far. */
	if (fFlipQuiescing && fFlush.alioth && gAliothNative == 1 && fBlendRowSize < (uint32_t) sw) {
		filter = false;
	}
	if (filter && fBlendRowSize < (uint32_t) sw) {
		if (fBlendRow != NULL) {
			IODelete(fBlendRow, uint32_t, fBlendRowSize);
		}
		for (unsigned i = 0; i + 1 < fThreads; i++) {
			if (fHelperBlend[i] != NULL) {
				IODelete(fHelperBlend[i], uint32_t, fBlendRowSize);
			}
		}
		fBlendRowSize = (uint32_t) sw;
		fBlendRow = IONew(uint32_t, fBlendRowSize);
		for (unsigned i = 0; i + 1 < fThreads; i++) {
			fHelperBlend[i] = IONew(uint32_t, fBlendRowSize);
			if (fHelperBlend[i] == NULL && fBlendRow != NULL) {
				IODelete(fBlendRow, uint32_t, fBlendRowSize);
				fBlendRow = NULL;
			}
		}
		if (fBlendRow == NULL) {
			fBlendRowSize = 0;
		}
	}
	filter = filter && fBlendRow != NULL;
	/* which pixel of a source row each pixel of a panel row takes: worked out once, not 2.6 million times */
	for (int32_t x = cx0; x < cx1; x++) {
		if (filter) {
			int64_t at = sample_at(x - px0, sw, px1 - px0);

			fColumn[x] = (uint32_t) (at >> 8);              /* (in the blended row: from sx on) */
			fColumnWeight[x] = (uint16_t) (fColumn[x] + 1 < (uint32_t) sw ? at & 255 : 0);
		} else {
			fColumn[x] = (uint32_t) (sx + (int64_t) (x - px0) * sw / (px1 - px0));
		}
	}
	job.pixels = s->pixels();
	job.stride = s->info.bytesPerRow;
	job.sx = sx;
	job.sy = sy;
	job.sw = sw;
	job.sh = sh;
	job.px0 = px0;
	job.py0 = py0;
	job.px1 = px1;
	job.py1 = py1;
	job.cx0 = cx0;
	job.cx1 = cx1;
	job.cy0 = cy0;
	job.cy1 = cy1;
	job.filter = filter;
	job.unscaled = px1 - px0 == sw && py1 - py0 == sh && px0 >= 0 && (uint32_t) px1 <= fPanelWidth;
	job.target = fComposing ? 0 : fScanTarget;      /* (into RAM: no readout to keep pace with until the copy) */
	job.over = fOver;
	if (fThreads <= 1 || fDiff || fHelpersStarted + 1 < fThreads) {
		drawRows(&job, cy0, cy1, fBlendRow);
		return;
	}
	/* shared out: the helpers take their rows, this thread the first share, then waits for them */
	IOLockLock(fHelperLock);
	fHelperJob = &job;
	fHelpersBusy = fThreads - 1;
	fHelperGeneration++;
	IOLockWakeup(fHelperLock, &fHelperGeneration, false);
	IOLockUnlock(fHelperLock);
	drawShare(&job, 0, fBlendRow);
	IOLockLock(fHelperLock);
	while (fHelpersBusy != 0) {
		IOLockSleep(fHelperLock, &fHelpersBusy, THREAD_UNINT);
	}
	IOLockUnlock(fHelperLock);
}

/*
 * How evenly the frames of the last seconds came: how many followed the one before within the
 * time of one refresh at 120, 60, 40 and 30 a second, and the times half and 95 in 100 of them
 * stayed under. With the lock held.
 */
void
IOMobileFramebuffer::reportFrameTimes(void)
{
	static const uint32_t limits[] = { 10, 18, 26, 35, FRAME_TIMES + 1 };
	uint32_t within[sizeof(limits) / sizeof(limits[0])] = { 0 }, total = 0, sum = 0, half = 0, most = 0;

	for (uint32_t ms = 0; ms <= FRAME_TIMES; ms++) {
		for (uint32_t i = 0; i < sizeof(limits) / sizeof(limits[0]); i++) {
			if (ms < limits[i]) {
				within[i] += fFrameTimes[ms];
				break;
			}
		}
		total += fFrameTimes[ms];
	}
	for (uint32_t ms = 0; ms <= FRAME_TIMES && total != 0; ms++) {
		sum += fFrameTimes[ms];
		if (half == 0 && 2 * sum >= total) {
			half = ms + 1;
		}
		if (most == 0 && 100 * sum >= 95 * total) {
			most = ms + 1;
		}
	}
	if (total != 0) {
		IOLog("MiniIOMobileFramebuffer: from one frame to the next: %u times under 10 ms, %u under 18, %u under 26, %u under 35, "
		    "%u longer (the longest %u ms); half under %u ms, 95 in 100 under %u ms; %u pauses\n", within[0], within[1],
		    within[2], within[3], within[4], fFrameLongest, half, most, fFramePauses);
	}
	bzero(fFrameTimes, sizeof(fFrameTimes));
	fFramePauses = fFrameLongest = 0;
}

/* SwapEnd: the swap is handed to the thread that puts frames on the panel, as soon as that has no other waiting. */
void
IOMobileFramebuffer::present(const uint8_t * swap, struct mini_event_sample sample, uint64_t entered)
{
	AbsoluteTime deadline;

	uint64_t now = mach_absolute_time(), period, pause;

	/* (a frame that is late on the panel was late here already, or it was not: for telling whose it is) */
	nanoseconds_to_absolutetime(NSEC_PER_SEC / refreshHz() * 5 / 4, &period);
	nanoseconds_to_absolutetime(FRAME_PAUSE * NSEC_PER_MSEC, &pause);
	clock_interval_to_deadline(SWAP_HELD_MS, kMillisecondScale, &deadline);
	if (gTouchLat) {
		hakios_tl("tl: s %u at %llu\n", swapWord(swap, SWAP_ID), micros(now));
	}
	IOLockLock(fSwapLock);
	fStatSwapsLate += fSwapTime != 0 && now - fSwapTime > period && now - fSwapTime < pause;
	fReportLate += fSwapTime != 0 && now - fSwapTime > period && now - fSwapTime < pause;
	fSwapTime = now;
	const unsigned waiting = fSwapsWaiting;
	fStatHeld += fSwapsWaiting >= swapQueue();
	while (fSwapsWaiting >= swapQueue()) {
		if (IOLockSleepDeadline(fSwapLock, &fSwapsWaiting, deadline, THREAD_UNINT) == THREAD_TIMED_OUT &&
		    fSwapsWaiting >= swapQueue()) {
			fStatLost++;                    /* (the GPU has stopped answering: the frame before is waiting for it) */
			fReportLost++;
			IOLockUnlock(fSwapLock);
			return;
		}
	}
	unsigned slot = (fSwapFirst + fSwapsWaiting) % SWAP_QUEUE;
	uint32_t set = swapWord(swap, SWAP_LAYERS_SET), cleared = swapWord(swap, SWAP_LAYERS_CLEARED);

	/* the layers as this swap leaves them (fLayers), and the swap queued as all of them */
	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		static const struct { uint32_t at, size; } words[] = {
			{ SWAP_SURFACE(0), 4 }, { SWAP_SOURCE(0), 16 }, { SWAP_ENABLED(0), 4 }, { SWAP_DEST(0), 16 },
		};
		static const uint32_t stride[] = { 4, 16, 4, 16 };

		for (unsigned w = 0; w < sizeof(words) / sizeof(words[0]); w++) {
			uint32_t at = words[w].at + stride[w] * layer;

			if (cleared & (1u << layer)) {
				bzero(fLayers + at, words[w].size);
			} else if (set & (1u << layer)) {
				memcpy(fLayers + at, swap + at, words[w].size);
			}
		}
	}
	memcpy(fSwap[slot], swap, SWAP_SIZE);
	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		memcpy(fSwap[slot] + SWAP_SURFACE(layer), fLayers + SWAP_SURFACE(layer), 4);
		memcpy(fSwap[slot] + SWAP_SOURCE(layer), fLayers + SWAP_SOURCE(layer), 16);
		memcpy(fSwap[slot] + SWAP_ENABLED(layer), fLayers + SWAP_ENABLED(layer), 4);
		memcpy(fSwap[slot] + SWAP_DEST(layer), fLayers + SWAP_DEST(layer), 16);
	}
	{
		uint32_t all = (1u << SWAP_LAYERS) - 1;

		memcpy(fSwap[slot] + SWAP_LAYERS_SET, &all, 4);
	}
	if (fGuard) {
		fSwapAt[slot] = entered ? entered : now;
		fSwapEvent[slot] = sample;
		fSwapPid[slot] = proc_selfpid();
	}
	fSwapFresh[slot] = set & ~cleared;
	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		uint32_t sid = swapWord(fSwap[slot], SWAP_SURFACE(layer));

		fSwapSurfaces[slot][layer] = sid != 0 ? MiniIOSurfaceCopy(sid) : NULL;
	}
	if (fGuard && (gSwapPairs == 1 || gTimeAt)) {
		/* Sample after lookup under the existing reference, before waking
		 * the presenter. The door time above includes queue backpressure. */
		MiniIOSurface *s = fSwapSurfaces[slot][0];
		fPairIn[slot].waiting = waiting;
		fPairIn[slot].tid = thread_tid(current_thread());
		fPairIn[slot].fence = s ? __atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE) : 0;
		fPairIn[slot].queued = mach_absolute_time();
	}
	fSwapsWaiting++;
	IOLockWakeup(fSwapLock, fSwap, true);
	IOLockUnlock(fSwapLock);
}

/*
 * OPTIONS bit 0: is SWAP on the panel (or one after it)? Without it: has the panel left it for a later one? Bit 31: do not wait for
 * it. (Read off QuartzCore 24B119's callers: a page's buffer is let go once the swap after it is on the panel.) Never a reason to
 * stand still: a swap that was dropped, or a panel that takes nothing any more, is answered by the clock.
 */
IOReturn
IOMobileFramebuffer::swapWait(uint32_t swap, uint32_t options)
{
	static uint32_t told;

	if (!swapWaitEnabled() || swap == 0) {
		return kIOReturnSuccess;
	}
	fSwapAsked++;
	const uint64_t asked = gSwapGrace ? mach_absolute_time() : 0;
	for (uint32_t waited = 0;; waited++) {
		if (fFlipCount != 0) {
			pollFlipSettle();
		}
		const uint32_t panel = fPanelSwap;

		if (told < 12 && waited == 0) {
			told++;
			IOLog("MiniIOMobileFramebuffer: swap %u asked for, options %#x: on the panel %u\n", swap, options, panel);
		}
		const uint64_t age = options & 1u ? micros(mach_absolute_time() - fSwapTime) : 0;
		const enum fb_swap_reply reply = fb_swap_answer(panel, swap, options, waited, age);
		if (reply == FB_SWAP_DONE) return kIOReturnSuccess;
		if (reply == FB_SWAP_BUSY && gSwapGrace && fb_swap_lingers(swap, options, fPendingSurface != NULL || fPending != FLIP_NONE,
		    fPendingSwap, micros(mach_absolute_time() - asked), gSwapGrace)) {
			delay_for_interval(50, NSEC_PER_USEC);
			continue;
		}
		if (reply == FB_SWAP_BUSY) {
			fSwapNotYet++;
			return kIOReturnBusy;
		}
		delay_for_interval(500, NSEC_PER_USEC);
	}
}

void
IOMobileFramebuffer::presenterMain(void * self, wait_result_t result __unused)
{
	((IOMobileFramebuffer *) self)->presenter();
}

void
IOMobileFramebuffer::presenter(void)
{
	static uint8_t swap[SWAP_SIZE];         /* (one thread) */
	MiniIOSurface * surfaces[SWAP_LAYERS];
	bool bound = false;

	for (;;) {
		IOLockLock(fSwapLock);
		while (fSwapsWaiting == 0) {
			IOLockSleep(fSwapLock, fSwap, THREAD_UNINT);
		}
		memcpy(swap, fSwap[fSwapFirst], SWAP_SIZE);
		memcpy(surfaces, fSwapSurfaces[fSwapFirst], sizeof(surfaces));
		fShowFresh = fSwapFresh[fSwapFirst];
		if (fGuard) {
			fShowAt = fSwapAt[fSwapFirst];
			if (gSwapPairs == 1 || gTimeAt) fPairOut = fPairIn[fSwapFirst];
			fShowPid = fSwapPid[fSwapFirst];
			fShowEvent = fSwapEvent[fSwapFirst];
			if (!fGuardSince) fGuardSince = fShowAt;
		}
		IOLockUnlock(fSwapLock);
		if (!bound) {
			bound = true;           /* (at the first frame: every core is up by then) */
			bindDrawer(0, "the presenter");
		}
		fShowingSwap = swapWord(swap, SWAP_ID);
		if (gPlanes == 1 && fFlush.alioth) countPlanes(swap, surfaces);
		const bool accepted = show(swap, surfaces);
		if (fFlipCount == 0 && (accepted || fGuard != 2)) {
			fPanelSwap = fShowingSwap;      /* (drawn into the panel's one buffer: there as soon as it is drawn) */
		}
		for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
			if (surfaces[layer] != NULL) {
				MiniIOSurfaceDrop(surfaces[layer]);
			}
		}
		MiniIOSurfaceClearKept();               /* (the next frame is some milliseconds away) */
	}
}

void
IOMobileFramebuffer::readPlanes(const uint8_t *swap, MiniIOSurface **surfaces, struct fb_plane_set &s)
{
	for (unsigned i = 0; i < SWAP_LAYERS; i++) {
		if (!swapWord(swap, SWAP_SURFACE(i))) continue;
		s.mask |= 1u << i;
		MiniIOSurface *p = surfaces[i];
		if (!p) continue;
		const struct minisurf_result &v = p->info;
		int32_t src[4], dst[4];
		memcpy(src, swap + SWAP_SOURCE(i), sizeof(src));
		memcpy(dst, swap + SWAP_DEST(i), sizeof(dst));
		fb_plane_layer(&s, i, MiniIOSurfaceScanoutAddress(p), PAGE_SIZE, v.pixelFormat, v.planeCount,
		    v.bytesPerElement, v.width, v.height, v.bytesPerRow, v.offset, v.allocSize, v.protectionOptions, src, dst);
	}
}

/* Only the exact 24B119 packet produces ME_NONE. present() has already
 * subtracted SWAP26_SHIFT from the original offsets (see fb_wait_event).
 * Reject every wait or signal port on either layer, not just layer zero. */
bool
IOMobileFramebuffer::hwcPair(const uint8_t *swap, MiniIOSurface **surfaces, const struct mini_submit_stamp *stamps,
    const uint32_t *prior, MiniIOSurface **held)
{
	struct fb_plane_set s = {};
	readPlanes(swap, surfaces, s);
	const bool clear = fb_hwc_events_clear(swap, SWAP_SIZE, SWAP26_SHIFT, fShowEvent.state == ME_NONE);
	if (!fAliothLatched || !fScanoutOK || !fShowingSwap || !stamps[0].at || !stamps[1].at ||
	    stamps[0].pid != fShowPid || stamps[1].pid != fShowPid ||
	    !fb_hwc_frame(&s, fShowFresh, clear, swapWord(swap, SWAP_ENABLED(0)), swapWord(swap, SWAP_ENABLED(1)),
	    prior[0], prior[1], stamps[0].fence, stamps[1].fence) ||
	    !aliothDisplayClock() || !fb_hwc_matches(&fHwc, fHwc.upper)) return false;

	for (unsigned i = 0; i < 2; i++) {
		if (!fb_pair_gpu_only(&surfaces[i]->pairAccess, __atomic_load_n(&surfaces[i]->fbUnlocked, __ATOMIC_ACQUIRE)) ||
		    surfaces[i]->shared()->tiled) return false;
	}
	if (++fHwc.candidates <= 3) {
		IOLog("fb-hwc: candidate mode=%u swap=%u fresh=%x!\n", gHwc, fShowingSwap, fShowFresh);
	}
	if (!fHwc.enabled) return false;

	/* The queue references belong to presenter(), not the scanout.
	 * Pin both generations together or neither. Never submit an address
	 * obtained for another object with a recycled ID. */
	held[0] = MiniIOSurfaceCopy(surfaces[0]->sid);
	held[1] = MiniIOSurfaceCopy(surfaces[1]->sid);
	if (held[0] == surfaces[0] && held[1] == surfaces[1] &&
	    MiniIOSurfacePinPair(held[0], held[1], stamps[0].fence, stamps[1].fence)) return true;
	if (held[0]) MiniIOSurfaceDrop(held[0]);
	if (held[1]) MiniIOSurfaceDrop(held[1]);
	held[0] = held[1] = NULL;
	return false;
}

/* present() has merged partial swaps. Read the retained references before
 * show() lets the producer reuse the queue slot. No pixel access, pin,
 * allocation, capability change or controller access. Only the first
 * instance of each mask (and the first fitting pair) needs detail. */
void
IOMobileFramebuffer::countPlanes(const uint8_t *swap, MiniIOSurface **surfaces)
{
	static_assert(SWAP_LAYERS == 4, "plane census masks");
	/* Same half-second time base as fb-pulse. Report the previous
	 * populated interval only, even after a long pause in drawing. */
	const uint64_t bucket = micros(mach_absolute_time()) / 500000;
	if (fPlaneShapes && bucket != fPlaneBucket) {
		const struct fb_plane_stats &p = fPlanes;
		IOLog("fb-planes: b=%llu n0-4=%u,%u,%u,%u,%u upper=%u absent=%u yuv=%u pair01=%u fmt=%u rect=%u pool=%u alias=%u fit=%u!\n",
		    fPlaneBucket, p.count[0], p.count[1], p.count[2], p.count[3], p.count[4],
		    p.upper, p.missing, p.video, p.pair01, p.format, p.rect, p.pool, p.alias, p.fit);
		bzero(&fPlanes, sizeof(fPlanes));
	}
	fPlaneBucket = bucket;
	struct fb_plane_set s = {};
	readPlanes(swap, surfaces, s);
	const bool fit = fb_plane_note(&fPlanes, &s, fScanoutOK && fFlipCount && !fRecBase && !fDiff &&
	    gAliothNative == 1 && fb_alioth_unscaled(fWidth, fHeight));
	const unsigned shape = 1u << (fit ? 16 : s.mask);
	if (fPlaneShapes & shape) return;
	fPlaneShapes |= shape;
	IOLog("fb-planes: b=%llu swap=%u mask=%x fresh=%x found=%x yuv=%x fmt=%x rect=%x pool=%x alias=%u fit=%u!\n",
	    fPlaneBucket, fShowingSwap, s.mask, fShowFresh, s.found, s.yuv, s.format, s.rect, s.pool, (unsigned)s.alias, (unsigned)fit);
	for (unsigned i = 0; i < SWAP_LAYERS; i++) {
		if (!(s.found & (1u << i))) continue;
		const struct minisurf_result &v = surfaces[i]->info;
		IOLog("fb-planes: swap=%u layer=%u fourcc=%x planes=%u size=%ux%u pitch=%u enabled=%x!\n",
		    fShowingSwap, i, v.pixelFormat, v.planeCount, v.width, v.height, v.bytesPerRow, swapWord(swap, SWAP_ENABLED(i)));
	}
}

/* Only the presenter samples the route. It never sleeps with the flip lock.
 * A pending flush can turn into the front while we sleep, never the reverse. */
enum fb_scan_role
IOMobileFramebuffer::scanRole(MiniIOSurface * s)
{
	if (!fFlipLock || fFlipQuiescing || !fFlipCount) return FB_ELSE;
	IOLockLock(fFlipLock);
	enum fb_scan_role role = fb_scan_role_of(fFrontSurface == s, fPendingSurface == s,
	    fPending != FLIP_NONE || fPendingSurface != NULL);
	IOLockUnlock(fFlipLock);
	return role;
}

/* Diagnostic (fb_swap_return, +4): is the page that comes round again the picture that is on the panel? */
void
IOMobileFramebuffer::returnLook(MiniIOSurface * s)
{
	IOLockLock(fFlipLock);
	MiniIOSurface * front = fPendingSurface ? fPendingSurface : fFrontSurface;
	if (front) OSIncrementAtomic((volatile SInt32 *)&front->shownReading);
	IOLockUnlock(fFlipLock);
	if (!front) return;
	if (!s->ubwcOwner && !front->ubwcOwner && s->kpixels && front->kpixels && s->info.offset == 0 && front->info.offset == 0 &&
	    s->info.bytesPerRow == front->info.bytesPerRow && s->info.width == front->info.width && s->info.height == front->info.height &&
	    s->holds(0, (uint64_t)s->info.height * s->info.bytesPerRow) && front->holds(0, (uint64_t)s->info.height * s->info.bytesPerRow)) {
		const unsigned apart = fb_points_apart((const volatile uint8_t *)s->pixels(), (const volatile uint8_t *)front->pixels(),
		    s->info.bytesPerRow, s->info.width, s->info.height);
		if (apart) fStale.backApart++;
		else fStale.backSame++;
		if (apart > fStale.backMost) fStale.backMost = apart;
	}
	OSDecrementAtomic((volatile SInt32 *)&front->shownReading);
}

static void
swapOwner(int pid, char *name, unsigned len)
{
	if (pid > 0) proc_name(pid, name, len);
	name[len - 1] = 0;
	if (!name[0]) {
		strlcpy(name, pid == -1 ? "mixed" : "-", len);
		return;
	}
	for (unsigned i = 0; i < len && name[i]; i++) {
		char c = name[i];
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		    (c >= '0' && c <= '9') || c == '-' || c == '.')) name[i] = '_';
	}
}

static void
swapPid(int32_t *slot, int32_t pid)
{
	if (pid > 0) *slot = *slot && *slot != pid ? -1 : pid;
}

/* This is fence consumption, before the flip. It does not certify a latch.
 * A guard rejection has no stamp and must not advance the history. */
void
IOMobileFramebuffer::swapPair(MiniIOSurface *s, uint64_t began, uint32_t first, const struct mini_submit_stamp *stamp)
{
	const uint64_t now = mach_absolute_time();
	const uint32_t prior = s->fbPresented;
	const struct fb_pair *p = fb_pair_prior(&fPairs, s->sid, prior);
	const bool old = prior && (fPairOut.fence == prior || first == prior);
	const bool late = stamp && stamp->at > fShowAt && stamp->fence != prior;
	if ((!stamp || old || late) && fStale.pairs < 8) {
		fStale.pairs++;
		const uint64_t entry = micros(fShowAt);
		IOLog(FB_PAIR_LINE_A, fShowingSwap, s->sid, entry, fPairOut.tid, fPairOut.waiting,
		    micros(fPairOut.queued), micros(began), micros(now), fPairOut.fence, first);
		IOLog(FB_PAIR_LINE_B, fShowingSwap, s->sid, entry, stamp ? stamp->fence : 0,
		    stamp ? micros(stamp->at) : 0, prior, p ? p->swap : 0, p ? micros(p->entered) : 0,
		    p ? micros(p->used) : 0, p ? micros(p->written) : 0, (unsigned)(stamp == NULL));
	}
	if (stamp) {
		struct fb_pair used = { fShowAt, now, stamp->at, s->sid, stamp->fence, fShowingSwap };
		fb_pair_accept(&fPairs, used);
	}
}

void
IOMobileFramebuffer::swapReport(void)
{
	char sender[17] = {}, writer[17] = {};
	auto &g = fStale;
	swapOwner(g.swapPid, sender, sizeof(sender));
	swapOwner(g.writePid, writer, sizeof(writer));
	IOLog("fb-stale: mode=%u swap=%s[%d] gpu=%s[%d] front=%u/%u pending=%u/%u other=%u/%u cpu=%u drop=%u\n",
	    fGuard, sender, g.swapPid, writer, g.writePid, g.seen[FB_SAME], g.timeout[FB_SAME],
	    g.seen[FB_NEXT], g.timeout[FB_NEXT], g.seen[FB_ELSE], g.timeout[FB_ELSE], g.cpu, g.drops);
	IOLog("fb-stale: submit_ms=<1/4/8/16/33/+ %u/%u/%u/%u/%u/%u max_us=%llu in_queue=%u reader=%u max_hold_us=%llu unknown=%u\n",
	    g.late[0], g.late[1], g.late[2], g.late[3], g.late[4], g.late[5], g.maxUs, g.beforeShow,
	    g.held, g.holdUs, g.unknown);
	char signal[17] = {};
	swapOwner(g.signaller, signal, sizeof(signal));
	IOLog("fb-stale: wait0 all/unchanged absent=%u/%u pending=%u/%u ready=%u/%u bad=%u/%u format=%u/%u last_signal=%s[%d]\n",
	    g.events[ME_NONE], g.unchanged[ME_NONE], g.events[ME_PENDING], g.unchanged[ME_PENDING],
	    g.events[ME_READY], g.unchanged[ME_READY], g.events[ME_BAD], g.unchanged[ME_BAD],
	    g.events[ME_FORMAT], g.unchanged[ME_FORMAT], signal, g.signaller);
	if (fGuard == 2 && gSwapRepeat == 1) {
		IOLog("fb-stale: repeat front=%u pending=%u\n", g.sameRepeat, g.nextRepeat);
	}
	if (fGuard == 2 && gSwapReturn) {
		IOLog("fb-stale: return mode=%u shown=%u kept=%u taken=%u same=%u differ=%u most=%u/2880\n", gSwapReturn,
		    g.back, g.backKept, g.backTaken, g.backSame, g.backApart, g.backMost);
	}
	bzero(&fStale, sizeof(fStale));
	fGuardSince = mach_absolute_time();
}

/* Return the queue slot once. The presenter still owns the surface references
 * and will drop them. Neither a flush nor a fictitious latch retires the front. */
void
IOMobileFramebuffer::discardSwap(uint64_t began)
{
	fStatWaiting += mach_absolute_time() - began;
	IOLockLock(fSwapLock);
	fSwapFirst = (fSwapFirst + 1) % SWAP_QUEUE;
	fSwapsWaiting--;
	fStatLost++;
	fReportLost++;
	IOLockWakeup(fSwapLock, &fSwapsWaiting, true);
	IOLockUnlock(fSwapLock);
}

/* A swap's surfaces onto the panel, once the GPU is done with them. */
bool
IOMobileFramebuffer::show(const uint8_t * swap, MiniIOSurface ** surfaces)
{
	hakios_cpufreq_hint();                  /* (a frame: the interface moves -- board/cpufreq.c GOV_HINT_MS) */
	uint32_t set = swapWord(swap, SWAP_LAYERS_SET);
	uint64_t began = mach_absolute_time(), nanos, ready, shown, composed, drawn;
	const uint64_t presenterAt = began;
	uint32_t layers = 0;
	MiniIOSurface * recorded = NULL;
	bool report;

	/*
	 * A swap can come before the GPU work that draws its surface has reached the kernel (the render server swaps once its
	 * command buffer is scheduled, and the runtime or Turnip may hand it over later): the surface's last submission is then the one
	 * of its frame two or three swaps ago, long done, and that old picture went on the panel -- the flicker of everything that moves
	 * (still frames are the same picture). A surface whose last submission has not changed since it was last shown is waited for, up
	 * to SWAP_NEW_MS, to be named by a newer one; then for the GPU, as before.
	 */
	/* The legacy history is also used in observe mode. In guard mode only
	 * the last accepted frame counts. A page swap changes no layer geometry. */
	bool blocked = false;
	/* (a page shown again is the display's from the moment that is decided: no GPU work begins in it while it is handed over) */
	struct held_page {
		MiniIOSurface * s = NULL;
		~held_page() { if (s) OSDecrementAtomic((volatile SInt32 *)&s->shownReading); }
	} again;
	struct mini_submit_stamp stamps[SWAP_LAYERS] = {};
	const bool trace = fGuard && gSwapPairs == 1 && (fShowFresh & 1) && surfaces[0];
	const uint32_t firstFence = trace ? __atomic_load_n(&surfaces[0]->drawn, __ATOMIC_ACQUIRE) : 0;
	uint32_t seeds[SWAP_LAYERS] = {};
	uint32_t priorPair[2] = {};
	if (fCompareStop || fUbwcStop || fHwc.quarantine) {
		discardSwap(began);
		return false;
	}
	if (fHwc.audited) {
		for (unsigned i = 0; i < 2; i++) {
			if (surfaces[i]) priorPair[i] = surfaces[i]->fbPresented;
		}
	}
	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		MiniIOSurface * s = surfaces[layer];
		unsigned slot;
		bool fresh = (fShowFresh & (1u << layer)) != 0;

		if (!s || !fresh) continue;
		if (fGuard && layer == 0) {
			fStale.events[fShowEvent.state]++;
			swapPid(&fStale.signaller, fShowEvent.signaller);
		}
		for (slot = 0; slot < SHOWN_SLOTS && fShown[slot].sid != s->sid; slot++) {
		}
		const uint32_t prior = fGuard == 2 ? s->fbPresented :
		    (slot < SHOWN_SLOTS ? fShown[slot].drawn : 0);
		if (prior && prior == __atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE)) {
			uint64_t waitedUs = 0;
			const bool page = fGuard == 2 && layer == 0 && fGraphics && !fFlipQuiescing && fLayersShown == 1 &&
			    s->info.width == fWidth && s->info.height == fHeight && wholePage(swap, s);
			const bool candidate = page && gSwapRepeat == 1 && fShowEvent.state == ME_NONE && fFlipCount != 0;
			if (candidate) pollFlipSettle();
			const enum fb_scan_role role = fGuard ? scanRole(s) : FB_ELSE;
			uint64_t address;
			const bool repeat = candidate && role != FB_ELSE &&
			    fb_repeat_direct(gSwapRepeat, fGuard, role, page, scanoutOf(swap, surfaces, &address) == s,
			        fShowEvent.state == ME_NONE, prior, __atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE),
			        s->fbSeed, __atomic_load_n(&s->fbUnlocked, __ATOMIC_ACQUIRE));
			unsigned back = page && fFlipCount != 0 ?
			    fb_return_direct(gSwapReturn, fGuard, role, page, scanoutOf(swap, surfaces, &address) == s,
			        fShowEvent.state == ME_NONE, prior, __atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE),
			        s->fbSeed, __atomic_load_n(&s->fbUnlocked, __ATOMIC_ACQUIRE)) : FB_RETURN_WAIT;
			if (back) {
				OSIncrementAtomic((volatile SInt32 *)&s->shownReading);
				again.s = s;
				if (__atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE) != prior) {
					/* drawn into just now: a later picture's beginning, never to be taken for this one */
					fStale.backTaken++;
					back = FB_RETURN_KEEP;
				} else if (gSwapReturn & FB_RETURN_LOOK) {
					returnLook(s);
				}
			}
			const uint64_t limit = page ? began + usToAbs(SWAP_NEW_MS * 1000) : 0;
			while (!repeat && !back && __atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE) == prior && waitedUs < SWAP_NEW_MS * 1000) {
				if (page && role == FB_ELSE && mach_absolute_time() >= limit) break;
				delay_for_interval(200, NSEC_PER_USEC);
				waitedUs += 200;
			}
			fStatStale++;
			if (fGuard) {
				fStale.seen[role]++;
				swapPid(&fStale.swapPid, fShowPid);
			}
			if (repeat) {
				if (role == FB_NEXT) fStale.nextRepeat++;
				else fStale.sameRepeat++;
				/* Fall through to MiniIOSurfaceDrawn and the normal flip. */
			} else if (back == FB_RETURN_SHOW) {
				fStale.back++;
			} else if (back) {
				fStale.backKept++;
				blocked = true;
			} else if (__atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE) == prior) {
				/* A completed CPU write also supplies new pixels. A shared
				 * page's seed by itself changes at lock as well as unlock. */
				const bool cpu = fGuard && s->fbSeed != __atomic_load_n(&s->fbUnlocked, __ATOMIC_ACQUIRE);
				if (fGuard) {
					fStale.timeout[role]++;
					if (!layer) fStale.unchanged[fShowEvent.state]++;
					fStale.cpu += cpu;
					/* At most four live probes in this window. Never pin
					 * a surface to wait for a future submission. */
					uint64_t empty = 0;
					if (fStale.probes < 4 && __atomic_compare_exchange_n(&s->fbProbeAt, &empty, fShowAt,
					    false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
						if (__atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE) != prior) {
							/* The publisher may already have consumed the probe. */
							uint64_t ours = fShowAt;
							__atomic_compare_exchange_n(&s->fbProbeAt, &ours, 0, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
						}
						fStale.probes++;
						IOLog("fb-stale: probe sid=%u start_us=%llu swap=%u pid=%d prev=%u role=%u cpu=%u reading=%u at_us=%llu\n",
						    s->sid, micros(fShowAt), fShowingSwap, fShowPid, prior, (unsigned)role, cpu, s->shownReading,
						    micros(mach_absolute_time()));
					}
				}
				/* Recheck after tracing. A write can arrive during the log call. */
				if (page) blocked = fb_swap_reject(fGuard, role, page, prior,
				    __atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE), s->fbSeed,
				    __atomic_load_n(&s->fbUnlocked, __ATOMIC_ACQUIRE));
				if (!blocked) fStatStaleShown++;
			}
		}
		if (fGuard) seeds[layer] = __atomic_load_n(&s->fbUnlocked, __ATOMIC_ACQUIRE);
		if (slot == SHOWN_SLOTS) {
			slot = fShownNext++ % SHOWN_SLOTS;
			fShown[slot].sid = s->sid;
		}
		fShown[slot].drawn = __atomic_load_n(&s->drawn, __ATOMIC_ACQUIRE);
	}
	if (blocked) {
		if (trace) swapPair(surfaces[0], began, firstFence, NULL);
		/* A real panel ID must not advance for a discarded swap. Keep the
		 * previous frame even if nothing newer is ever submitted. */
		if (++fStale.drops <= 3) {
			IOLog("fb-stale: hold swap=%u sid=%u panel=%u after_us=%llu\n",
			    fShowingSwap, surfaces[0]->sid, fPanelSwap,
			    micros(mach_absolute_time() - fShowAt));
		}
		if (micros(mach_absolute_time() - fGuardSince) >= 5000000) swapReport();
		discardSwap(began);
		return false;
	}
	if (fFlipCount != 0 && fGraphics) {
		pollFlipSettle();
	}
	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		if (surfaces[layer] != NULL && !MiniIOSurfaceDrawn(surfaces[layer], SWAP_GPU_MS,
		    (fGuard || (fBlack && !layer)) ? &stamps[layer] : NULL)) {
			static unsigned unfinishedReports;

			if (unfinishedReports < 4) {
				unfinishedReports++;
				/* (printf, as the swap lines below: a serial console shows them) */
				printf("MiniIOMobileFramebuffer: swap %u: the GPU is not done with surface %u after %u ms; dropped, the "
				    "frame on the panel stays\n", swapWord(swap, SWAP_ID), swapWord(swap, SWAP_SURFACE(layer)), SWAP_GPU_MS);
			}
			discardSwap(began);
			return false;
		}
	}
	if (fGuard) {
		for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
			MiniIOSurface * s = surfaces[layer];
			if (!s || !(fShowFresh & (1u << layer))) continue;
			const struct mini_submit_stamp &stamp = stamps[layer];
			if (!layer && trace) swapPair(s, began, firstFence, &stamp);
			if (stamp.fence && stamp.fence != s->fbPresented) {
				if (!stamp.at) {
					fStale.unknown++;
				} else if (stamp.at > fShowAt) {
					/* Time from entry to SwapEnd, including queue backpressure.
					 * This identifies a submission, not which frame it was for. */
					uint64_t us = micros(stamp.at - fShowAt), hold = micros(stamp.held);
					fStale.late[fb_submit_bucket(us)]++;
					if (us > fStale.maxUs) fStale.maxUs = us;
					fStale.held += stamp.held != 0;
					if (hold > fStale.holdUs) fStale.holdUs = hold;
					fStale.beforeShow += stamp.at <= began;
					swapPid(&fStale.swapPid, fShowPid);
					swapPid(&fStale.writePid, stamp.pid);
				}
			}
			s->fbPresented = stamp.fence;
			s->fbSeed = seeds[layer];
		}
	}
	fStatWaiting += mach_absolute_time() - began;
	began = ready = mach_absolute_time();
	if (gOnTheBeat) {
		uint64_t period, aim, next;

		nanoseconds_to_absolutetime(NSEC_PER_SEC / refreshHz(), &period);
		aim = period * 3 / 8;
		next = fReady;
		fReady = began;
		if (fBeat == 0 || began - next > period * 3 / 2) {
			fBeat = began;
		} else {
			for (next = fBeat + period; next < began; next += period) {
			}
			if (next - began > aim) {
				next -= (next - began - aim) / 8;
			} else {
				next += (aim - (next - began)) / 8;
			}
			clock_delay_until(next);
			fBeat = next;
			fStatOnBeat++;
			fStatBeatWait += mach_absolute_time() - began;
			began = mach_absolute_time();
		}
	}
	shown = began;
	/*
	 * The panel's readout this frame is for: the first that begins a lead after now. The lead grows
	 * by half a millisecond after a frame with a stripe written too late for it, and shrinks by a
	 * tenth of one after 60 frames in a row in time (a video panel: after 10): as little delay as
	 * there is room for. (A video panel's next readout begins as this one ends; a lead grown to 4.9 ms
	 * by 4 late frames in 1591 had every other frame miss the readout after it: the home screen's pages
	 * at 56 frames a second, logs/103400-run.log.)
	 */
	fScanTarget = 0;
	fScanLate = 0;
	/* (with flipping, a frame drawn here goes into a buffer the panel is not reading -- but for the firmware's buffer alone,
	 * no other made, and that one on the panel: then, as without flipping, behind the readout) */
	uint64_t unusedAddress;
	const bool intoShown = fFlipCount == 1 && fFrontSurface == NULL && fPendingSurface == NULL &&
	    (fPending == FLIP_NONE || fPending == 0) && scanoutOf(swap, surfaces, &unusedAddress) == NULL;
	if (gPanel.ok && fGraphics && (fFlipCount == 0 || intoShown)) {
		scanObserve();
		if (gPanel.ok) {
			uint64_t target = scanNextStart(began + fScanLead);

			/*
			 * Never the readout the frame before is for: that one would never be seen, written over
			 * before its readout. The one after it, then -- its stripes wait for that readout to
			 * pass, and the window server, its swap held meanwhile, keeps to the panel's pace.
			 */
			if (fScanLastTarget != 0 && target < fScanLastTarget + gPanel.period / 2) {
				target = fScanLastTarget + gPanel.period;
			}
			fScanTarget = fScanLastTarget = target;
		}
	}
	IOLockLock(fLock);
	const auto discardLocked = [this, began]() {
		IOLockUnlock(fLock);
		discardSwap(began);
		return false;
	};
	if (gFps && (fSecStart == 0 || began - fSecStart >= usToAbs(1000000))) {
		/* a second over: said when anything moved in it (a still screen draws nothing, which is no frame rate) */
		if (fSecMovingFrames >= 2) {
			uint64_t moving_us = micros(fSecMoving), start_ms;

			absolutetime_to_nanoseconds(fSecStart, &start_ms);
			start_ms /= NSEC_PER_MSEC;
			IOLog("fps: %llu.%03llu: %u frames, %u.%u a second while moving (%u in %llu ms), longest %u ms, %u over 20 ms, %u over 34\n",
			    start_ms / 1000, start_ms % 1000, fSecFrames, moving_us ? (uint32_t) (fSecMovingFrames * 1000000ull / moving_us) : 0,
			    moving_us ? (uint32_t) (fSecMovingFrames * 10000000ull / moving_us % 10) : 0, fSecMovingFrames, moving_us / 1000,
			    fSecLongest, fSecLate, fSecLate2);
		}
		fSecStart = began;
		fSecMoving = 0;
		fSecFrames = fSecMovingFrames = fSecLongest = fSecLate = fSecLate2 = 0;
	}
	fSecFrames++;
	if (fLastFrame != 0) {
		absolutetime_to_nanoseconds(began - fLastFrame, &nanos);
		nanos /= NSEC_PER_MSEC;
		if (nanos >= FRAME_PAUSE) {
			fFramePauses++;
		} else {
			fFrameTimes[nanos < FRAME_TIMES ? nanos : FRAME_TIMES]++;
			fFrameLongest = nanos > fFrameLongest ? (uint32_t) nanos : fFrameLongest;
			fSecMoving += began - fLastFrame;
			fSecMovingFrames++;
			fSecLongest = nanos > fSecLongest ? (uint32_t) nanos : fSecLongest;
			fSecLate += nanos > 20;
			fSecLate2 += nanos > 34;
		}
	}
	fLastFrame = began;
	report = fSwapsShown < 8;
	if (report) {
		printf("MiniIOMobileFramebuffer: swap %u (#%u): surfaces %u %u %u %u, layers set 0x%x cleared 0x%x\n",
		    swapWord(swap, SWAP_ID), fSwapsShown, swapWord(swap, SWAP_SURFACE(0)), swapWord(swap, SWAP_SURFACE(1)),
		    swapWord(swap, SWAP_SURFACE(2)), swapWord(swap, SWAP_SURFACE(3)), set, swapWord(swap, SWAP_LAYERS_CLEARED));
	}
	fOver = false;
	/* flipping: the frame goes into a buffer the panel is not reading (flipBack), whole and at once -- or, the window server's
	 * one surface over the display, is not drawn here at all: the pipe shows the surface itself (scanoutOf) */
	unsigned flipTo = FLIP_NONE;
	MiniIOSurface * scanned = NULL;
	uint64_t scannedAt = 0;
	MiniIOSurface *pair[2] = {};
	if (fb_try_direct(fGraphics, fFlipCount, fUbwc.saved, fAliothLatched,
	    surfaces[0] && surfaces[0]->ubwcOwner, stamps[0].fence, fFlipQuiescing)) {
		flipSettle();
		if (fCompareAt && micros(mach_absolute_time()) >= fCompareAt) compare60();
		if (fCompareStop || fUbwcStop || fHwc.quarantine) {
			return discardLocked();
		}
		if (fFlipCount != 0) {
			scanned = scanoutOf(swap, surfaces, &scannedAt);
			if (!scanned && fHwc.audited && swapWord(swap, SWAP_SURFACE(1))) {
				if (hwcPair(swap, surfaces, stamps, priorPair, pair)) {
					scanned = pair[0];
					scannedAt = MiniIOSurfaceScanoutAddress(scanned);
				} else if (fHwc.enabled) {
					/* Use the normal complete composition, never just
					 * the base plane. A missing source cannot be read. */
					fHwc.fallback++;
					for (unsigned i = 0; i < SWAP_LAYERS; i++) {
						if (swapWord(swap, SWAP_SURFACE(i)) && !surfaces[i]) {
							return discardLocked();
						}
					}
				}
			}
			if (scanned && scanned->ubwcOwner) {
				MiniIOSurface *held = MiniIOSurfaceCopy(scanned->sid);
				if (!held || held != scanned || !MiniIOSurfacePinScanout(held, stamps[0].fence)) {
					if (held) MiniIOSurfaceDrop(held);
					IOLog("fb-ubwc: refused unconfirmed fence, retaining last frame\n");
					return discardLocked();
				}
				pair[0] = held;
				if (!fGraphics) {
					/* Whole page checked, completed generation pinned under the
					 * GPU lock. Never enter graphics on a rejected first frame. */
					releaseConsole();
					IOLog("fb-ubwc: first direct frame pinned, console released\n");
				}
			}
			if (scanned == NULL && fGraphics) {
				flipTo = flipBack();
				fBase = fFlipVirt[flipTo];
			}
		}
	}
	if (!scanned && fUbwc.saved) {
		for (unsigned layer = 0; layer < SWAP_LAYERS; ++layer) {
			if (surfaces[layer] && surfaces[layer]->ubwcOwner) {
				if (++fUbwcRefusals <= 3 || !(fUbwcRefusals % 600)) {
					IOLog("fb-ubwc: refused CPU composition or capture layer=%u, retaining last frame "
					    "n=%u graphics=%u scan=%u rec=%u diff=%u whole=%u trial=%u fence=%u\n",
					    layer, fUbwcRefusals, (unsigned)fGraphics, (unsigned)fScanoutOK,
					    (unsigned)(fRecBase != NULL), (unsigned)!!fDiff, (unsigned)wholePage(swap, surfaces[0]),
					    (unsigned)fAliothLatched, stamps[0].fence);
				}
				return discardLocked();
			}
		}
	}
	/* more than one layer of pixels: the frame is put together in RAM first (fComposeBuffer) */
	fComposing = false;
	if (scanned != NULL) {
		layers = pair[1] ? 3 : 1;
	} else {
	if (fBackBuffer == NULL) {
		unsigned drawn = 0;
		bool whole = false;

		for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
			MiniIOSurface * s = surfaces[layer];
			int32_t dst[4];

			if (s == NULL || swapWord(swap, SWAP_SURFACE(layer)) == 0) {
				continue;
			}
			drawn++;
			memcpy(dst, swap + SWAP_DEST(layer), sizeof(dst));
			whole = whole || (dst[0] <= 0 && dst[1] <= 0 && dst[2] >= (int32_t) fWidth && dst[3] >= (int32_t) fHeight) ||
			    (dst[2] <= 0 || dst[3] <= 0);
		}
		if (drawn > 1 && fComposeBuffer == NULL) {
			IOBufferMemoryDescriptor * memory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut,
			    (vm_size_t) fPanelHeight * fRowBytes, 64);

			if (memory != NULL) {
				fComposeDescriptor = memory;
				fComposeBuffer = (uint8_t *) memory->getBytesNoCopy();
				bzero(fComposeBuffer, (size_t) fPanelHeight * fRowBytes);
				IOLog("MiniIOMobileFramebuffer: frames of more than one layer are put together in RAM (%u KB)\n",
				    (unsigned) (((size_t) fPanelHeight * fRowBytes) >> 10));
			}
		}
		if (drawn > 1 && fComposeBuffer != NULL) {
			fComposing = true;
			fBackBuffer = fComposeBuffer;
			if (!whole) {
				/* (no layer covers the screen: what none covers is black, not the frame before) */
				bzero(fComposeBuffer, (size_t) fPanelHeight * fRowBytes);
			}
		}
	}
	/* fb_yuv: the video layers first, under the rest (see gYUV) */
	for (unsigned layer = 0; gYUV != 0 && layer < SWAP_LAYERS; layer++) {
		MiniIOSurface * s = surfaces[layer];
		int32_t src[4], dst[4];

		if (s == NULL || s->info.planeCount != 2) {
			continue;
		}
		memcpy(src, swap + SWAP_SOURCE(layer), sizeof(src));
		memcpy(dst, swap + SWAP_DEST(layer), sizeof(dst));
		OSIncrementAtomic((volatile SInt32 *) &s->shownReading);
		if (drawYUV(s, src, dst)) {
			fOver = true;
		}
		OSDecrementAtomic((volatile SInt32 *) &s->shownReading);
	}
	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		uint32_t sid = swapWord(swap, SWAP_SURFACE(layer));
		int32_t src[4], dst[4];
		MiniIOSurface * s;

		layers |= sid != 0 ? 1u << layer : 0;
		/* the frames' surfaces: is it a few, in turn? */
		for (unsigned i = 0; layer == 0 && sid != 0 && i < 8; i++) {
			if (fStatSurfaces[i] == 0 || fStatSurfaces[i] == sid) {
				fStatSurfaces[i] = sid;
				break;
			}
		}
		if (sid == 0) {
			/* the bottom layer taken away: nothing is shown, the screen is black */
			if (layer == 0 && (set & 1) && fGraphics && !fOver) {        /* (fb_yuv: not over the video drawn) */
				/*
				 * Plain aligned stores, not bzero: the panel's memory is device memory under the phone's
				 * hypervisor, and bzero's DC ZVA and unaligned stores fault there ("Unaligned kernel data
				 * abort" in IOMobileFramebuffer::show, the first time SpringBoard dropped the bottom layer).
				 */
				for (uint32_t y = 0; y < fPanelHeight; y++) {
					if (fBackBuffer != NULL) {
						bzero(fBackBuffer + (size_t) y * fRowBytes, (size_t) fPanelWidth * 4);
					} else {
						volatile uint64_t *row = (volatile uint64_t *) (fBase + (size_t) y * fRowBytes);
						for (uint32_t x = 0; x < fPanelWidth / 2; x++) {
							row[x] = 0;
						}
					}
				}
			}
			continue;
		}
		memcpy(src, swap + SWAP_SOURCE(layer), sizeof(src));
		memcpy(dst, swap + SWAP_DEST(layer), sizeof(dst));
		s = surfaces[layer];
		if (report) {
			printf("MiniIOMobileFramebuffer: swap %u layer %u: surface %u%s (%ux%u '%c%c%c%c') "
			    "from %d,%d %dx%d to %d,%d %dx%d, layers set 0x%x\n", swapWord(swap, SWAP_ID), layer, sid,
			    s ? "" : " MISSING", s ? s->info.width : 0, s ? s->info.height : 0,
			    s ? (int) (s->info.pixelFormat >> 24 & 0xff) : '?', s ? (int) (s->info.pixelFormat >> 16 & 0xff) : '?',
			    s ? (int) (s->info.pixelFormat >> 8 & 0xff) : '?', s ? (int) (s->info.pixelFormat & 0xff) : '?',
			    src[0], src[1], src[2], src[3], dst[0], dst[1], dst[2], dst[3], set);
		}
		if (s == NULL) {
			continue;
		}
		if (s->info.bytesPerElement == 4 && s->info.planeCount == 0 && fOver) {
			/* fb_yuv: how much of this layer lets the video through, row by row, for the first swaps with one */
			static unsigned profiled;

			if (profiled < 3 && s->info.height != 0 &&
			    s->holds((uint64_t) (s->info.height - 1) * s->info.bytesPerRow, (uint64_t) s->info.width * 4)) {
				char line[512];
				size_t n = 0;
				const uint8_t * px = s->pixels();

				profiled++;
				for (uint32_t y = 0; px != NULL && y < s->info.height && n + 16 < sizeof(line); y += s->info.height >= 24 ? s->info.height / 24 : 1) {
					const uint32_t * row = (const uint32_t *) (px + (size_t) y * s->info.bytesPerRow);
					uint32_t clear = 0, solid = 0;

					for (uint32_t x = 0; x < s->info.width; x += 8) {
						uint32_t a = row[x] >> 24;
						clear += a == 0;
						solid += a == 255;
					}
					n += (size_t) snprintf(line + n, sizeof(line) - n, " %u:%u/%u", y, clear, solid);
				}
				IOLog("MiniIOMobileFramebuffer: fb_yuv: layer %u over the video (%ux%u), row: clear/opaque of every 8th pixel:%s\n",
				    layer, s->info.width, s->info.height, line);
			}
		}
		if (s->info.bytesPerElement == 4 && s->info.planeCount == 0) {
			releaseConsole();
			OSIncrementAtomic((volatile SInt32 *) &s->shownReading);
			drawLayer(s, src, dst);
			OSDecrementAtomic((volatile SInt32 *) &s->shownReading);
			/*
			 * Every layer above goes over this one by its alpha (premultiplied), as the display's planes do: the window
			 * server leaves a hole in its frame where the layer below shows through. Copied as it was, the frame put
			 * black where Maps' map was.
			 */
			fOver = true;
			if (layer == 0) {
				recorded = s;   /* (recorded once the frame is in the panel's memory: see below) */
			}
		}
	}
	}       /* (scanned == NULL) */
	composed = mach_absolute_time();
	if (scanned == NULL) {
		copyBackBuffer();
	}
	if (fComposing) {
		fBackBuffer = NULL;
		fComposing = false;
	}
	if (scanned != NULL) {
		if (gTimeAt) fIssueUs = 0;
		flipShowSurface(scanned, scannedAt, pair, stamps[0].fence);
	} else if (flipTo != FLIP_NONE) {
		flipShow(flipTo, fBlack && surfaces[0] ? surfaces[0]->sid : 0, stamps[0].fence);
	}
	if (fUbwc.dirty && fFlipCount) flipSettle();
	if (fUbwcStop) return discardLocked();
	if (fHwc.dirty && fFlipCount) {
		/* A stationary last pair also needs a bounded verification,
		 * independent of the next swap or another GPU submission. */
		flipSettle();
		if (!fFlipCount) {
			return discardLocked();
		}
		if (fHwc.pairs <= 3 || !fHwc.dirty) {
			IOLog("fb-hwc: swap=%u active=%u pairs=%u retired=%u fallback=%u\n",
			    fShowingSwap, fHwc.dirty, fHwc.pairs, fHwc.retired, fHwc.fallback);
		}
	}
	if (fHwc.quarantine || (fHwc.enabled && (scanned || flipTo != FLIP_NONE) && !fFlipCount)) {
		return discardLocked();
	}
	if (fScanTarget != 0) {
		uint64_t up = usToAbs(500), down = usToAbs(100), floor = usToAbs(1000), ceiling = usToAbs(8000);

		fStatScanFrames++;
		if (fScanLate != 0) {
			fStatScanLate++;
			fScanCleanFrames = 0;
			fScanLead = fScanLead + up < ceiling ? fScanLead + up : ceiling;
		} else if (++fScanCleanFrames >= (hakios_display_scan_video() ? 10u : 60u)) {
			fScanCleanFrames = 0;
			fScanLead = fScanLead > floor + down ? fScanLead - down : floor;
		}
		scanObserve();
	}
	/*
	 * Only now is the frame in the panel's memory: the swap after it may be handed over. Given back any
	 * earlier, the window server would draw a frame more ahead of the panel than fb_queue says.
	 */
	IOLockLock(fSwapLock);
	fSwapFirst = (fSwapFirst + 1) % SWAP_QUEUE;
	fSwapsWaiting--;
	IOLockWakeup(fSwapLock, &fSwapsWaiting, true);
	IOLockUnlock(fSwapLock);
	drawn = mach_absolute_time();
	if (recorded != NULL) {
		record(recorded);
	}
	if (gTimeAt && scanned && fIssueUs) {
		hakios_tl("ft: p %u %u %u %llu %llu %llu %llu %llu %llu %u %u!\n",
		    fShowingSwap, scanned->sid, stamps[0].fence, micros(fShowAt), micros(fPairOut.queued),
		    micros(presenterAt), micros(ready), micros(fScanTarget), fIssueUs, fIssueFrame, fIssueLine);
	}
	fSwapsShown++;
	if (gCadence) {
		/* Same clock and completion point as "tl: v". The presenter serializes show().
		 * Keep the line within hakios_tl's 192 bytes even with the longest boot time. */
		fCadence[(fSwapsShown - 1) & 7] = micros(drawn);
		if ((fSwapsShown & 7) == 0) {
			hakios_tl("fb-cad: %u %u %llu %llu %llu %llu %llu %llu %llu %llu\n",
			    fSwapsShown, refreshHz(), fCadence[0], fCadence[1], fCadence[2], fCadence[3],
			    fCadence[4], fCadence[5], fCadence[6], fCadence[7]);
		}
	}
	if (gTouchLat) {
		hakios_tl("tl: v %u ready %llu shown %llu done %llu composed %llu target %llu late %u lead %llu\n",
		    swapWord(swap, SWAP_ID), micros(ready), micros(shown), micros(drawn), micros(composed),
		    fScanTarget != 0 ? micros(fScanTarget) : 0, fScanLate, micros(fScanLead));
	}
	if (layers != fLayersShown) {
		printf("MiniIOMobileFramebuffer: swap #%u: surfaces in layers 0x%x now (0x%x before): %u %u %u %u\n", fSwapsShown, layers,
		    fLayersShown, swapWord(swap, SWAP_SURFACE(0)), swapWord(swap, SWAP_SURFACE(1)), swapWord(swap, SWAP_SURFACE(2)),
		    swapWord(swap, SWAP_SURFACE(3)));
		fLayersShown = layers;
	}

	/* every five seconds in which something was drawn: how many frames, and what each cost here */
	fStatFrames++;
	fStatDrawing += mach_absolute_time() - began;
	if (fStatSince == 0) {
		fStatSince = began;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - fStatSince, &nanos);
	if (nanos >= 5 * NSEC_PER_SEC) {
		uint64_t drawing, waiting, beat;
		unsigned different;

		absolutetime_to_nanoseconds(fStatDrawing, &drawing);
		absolutetime_to_nanoseconds(fStatWaiting, &waiting);
		absolutetime_to_nanoseconds(fStatBeatWait, &beat);
		IOLog("MiniIOMobileFramebuffer: %u frames in %llu ms (%llu a second), %llu us each in the driver, after %llu us "
		    "waiting for the GPU and, %u of them, %llu us for the next refresh; %u swaps waited for the frame before, "
		    "%u gave up; %u swaps came a refresh late themselves\n", fStatFrames, nanos / NSEC_PER_MSEC,
		    fStatFrames * NSEC_PER_SEC / nanos, drawing / fStatFrames / NSEC_PER_USEC,
		    waiting / fStatFrames / NSEC_PER_USEC, fStatOnBeat, fStatOnBeat ? beat / fStatOnBeat / NSEC_PER_USEC : 0,
		    fStatHeld, fStatLost, fStatSwapsLate);
		IOLog("MiniIOMobileFramebuffer: %u swaps came before the GPU work of their surface, %u of them shown without it\n",
		    fStatStale, fStatStaleShown);
		if (fFlipCount != 0) {
			if (fFlush.alioth) {
				/* The DPU 7 underrun counter is unavailable here. Distinguish requests from confirmed latches. */
				IOLog("MiniIOMobileFramebuffer: alioth: %u flips issued (%u direct), VIG0 latches since boot %u (%u direct)\n",
				    fStatFlips, fStatScanned, fAliothLatches, fAliothDirect);
				if (fHwc.enabled) {
					IOLog("fb-hwc: total pairs=%u retired=%u fallback=%u active=%u\n",
					    fHwc.pairs, fHwc.retired, fHwc.fallback, fHwc.dirty);
				}
				if (gRotation == 1) {
					const struct fb_rotation &r = fRotation;
					IOLog("fb-rotation: wait=%u issued=%u ids=%u over=%u d1=%u d2=%u d3=%u d4=%u miss=%u first=%u,%u,%u,%u!\n",
					    (unsigned)swapWaitEnabled(), fStatScanned, r.count, r.overflow, r.distance[1], r.distance[2],
					    r.distance[3], r.distance[4], r.distance[0], r.id[0], r.id[1], r.id[2], r.id[3]);
					bzero(&fRotation, sizeof(fRotation));
				}
				if (swapWaitEnabled()) {
					IOLog("MiniIOMobileFramebuffer: alioth: asked %u times whether a swap is shown, %u of them \"not yet\"\n",
					    fSwapAsked, fSwapNotYet);
					fSwapAsked = fSwapNotYet = 0;
				}
				uint32_t count, line;
				if (hakios_display_scan(&count, &line)) {
					const uint64_t now = mach_absolute_time();
					if (fAliothLastTime) {
						IOLog("MiniIOMobileFramebuffer: alioth: %u panel transfers in %llu us, published %u Hz\n",
						    count - fAliothLastFrame, micros(now - fAliothLastTime), refreshHz());
					}
					fAliothLastTime = now;
					fAliothLastFrame = count;
				} else {
					fAliothLastTime = 0;
				}
			} else {
				IOLog("MiniIOMobileFramebuffer: flipping: %u frames shown by address, %u of them the window server's surfaces as they are "
				    "(scanout); %u flushes not taken in 25 ms; %u underruns\n", fStatFlips, fStatScanned, fStatFlushLate, fStatUnderruns);
			}
			fStatFlips = fStatFlipsOver = fStatUnderruns = fStatScanned = fStatFlushLate = 0;
		}
		if (surfaces[0] != NULL) {
			IOLog("MiniIOMobileFramebuffer: the last swap's surface %u: its last GPU submission %u (0: none ever named it)\n",
			    surfaces[0]->sid, surfaces[0]->drawn);
		}
		fStatSwapsLate = fStatStale = fStatStaleShown = 0;
		/*
		 * The last swap as it came, every five seconds rather than for the first eight: the
		 * first ones are lost from a long run's log, and with CoreAnimation's GPU renderer the
		 * panel stayed on the loader's picture through hundreds of swaps that each cost 0 us
		 * here -- swaps with no surface in them, or with one not found. The words of the header
		 * that are not zero, offset:value, for what the window server put where.
		 */
		{
			char words[400];
			unsigned at = 0;

			for (unsigned off = 0; off < 0x110 && at < sizeof(words) - 24; off += 4) {
				uint32_t w = swapWord(swap, off);

				if (w != 0) {
					at += (unsigned) snprintf(words + at, sizeof(words) - at, " %x:%x", off, w);
				}
			}
			words[at] = '\0';
			IOLog("MiniIOMobileFramebuffer: the last swap: surfaces %u %u %u %u (found %d %d %d %d); words%s\n",
			    swapWord(swap, SWAP_SURFACE(0)), swapWord(swap, SWAP_SURFACE(1)), swapWord(swap, SWAP_SURFACE(2)),
			    swapWord(swap, SWAP_SURFACE(3)), surfaces[0] != NULL, surfaces[1] != NULL, surfaces[2] != NULL,
			    surfaces[3] != NULL, words);
		}
		for (different = 0; different < 8 && fStatSurfaces[different] != 0; different++) {
		}
		if (different == 8 && fStatFrames > 8) {
			uint32_t made, freed, again;
			uint64_t making, freeing;

			/* (CoreAnimation has made itself a new surface for every frame: see "the frames' surfaces" above) */
			MiniIOSurfaceCost(&made, &making, &freed, &freeing, &again);
			IOLog("MiniIOMobileFramebuffer: the frames came in surfaces %u, %u, %u, %u, %u and on, none twice; in that time "
			    "%u surfaces of all kinds were made, in %llu us each (%u of them of memory kept from one before), and %u "
			    "freed, in %llu us each\n", fStatSurfaces[0], fStatSurfaces[1], fStatSurfaces[2], fStatSurfaces[3],
			    fStatSurfaces[4], made, making, again, freed, freeing);
		}
		bzero(fStatSurfaces, sizeof(fStatSurfaces));
		fStatHeld = fStatLost = fStatOnBeat = 0;
		fStatWaiting = fStatBeatWait = 0;
		reportFrameTimes();
		if (fDiff) {
			IOLog("MiniIOMobileFramebuffer: %llu pixels of the panel changed a frame, all within %u,%u to %u,%u\n",
			    fDiffPixels / fStatFrames, fDiffLeft, fDiffTop, fDiffRight, fDiffBottom);
			fDiffPixels = 0;
			fDiffLeft = fDiffTop = ~0u;
			fDiffRight = fDiffBottom = 0;
		}
		fStatFrames = 0;
		fStatDrawing = 0;
		fStatSince = 0;
	}
	IOLockUnlock(fLock);
	if (fGuard && !fStatSince) swapReport();
	return true;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

class IOMobileFramebufferUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(IOMobileFramebufferUserClient);

	task_t                  fTask;
	IOMobileFramebuffer *   fOwner;
	IOLock *                fLock;
	mach_port_t             fPorts[kFBNotifyTypes];
	mach_vm_address_t       fCallbacks[kFBNotifyTypes];
	io_user_reference_t     fRefcons[kFBNotifyTypes];
	thread_call_t           fVSyncCall;
	thread_call_t           fInfoCall;
	uint32_t                fInfoSent;
	bool                    fInfoEligible, fInfoEnabled, fInfoAnnounced;
	void updateInfo(void);
	void frameInfo(void);
	static void infoFired(thread_call_param_t self, thread_call_param_t unused);
	uint64_t                fVSyncCount;
	uint64_t                fVSyncTime;             /* when the refresh being waited for is due */
	struct fb_pulse         fPulse;                 /* serialised by fLock */
	unsigned                fPulseId, fPulsePid;
	void pulseReport(const struct fb_pulse &p, bool enabled);
	bool                    fVSyncRunning;
	bool                    fClosed;

	static void vsyncFired(thread_call_param_t self, thread_call_param_t unused);
	void vsync(void);
	void armVSync(void);

public:
	virtual bool initWithTask(task_t owningTask, void * securityID, UInt32 type, OSDictionary * properties) APPLE_KEXT_OVERRIDE;
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments * args,
	    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference) APPLE_KEXT_OVERRIDE;
private:
	IOReturn method(uint32_t selector, IOExternalMethodArguments * args);
};

OSDefineMetaClassAndStructors(IOMobileFramebufferUserClient, IOUserClient);

bool
IOMobileFramebufferUserClient::initWithTask(task_t owningTask, void * securityID, UInt32 type, OSDictionary * properties)
{
	if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) {
		return false;
	}
	/*
	 * (held, not only named: the send rights it makes go into this task's space. A program that hands its connection to
	 * another and exits is gone before the connection is, and the other's calls must not find a task that has been freed)
	 */
	fTask = owningTask;
	task_reference(fTask);
	if (gPulse == 1 || gTimeAt) {
		static volatile SInt32 serial;
		fPulseId = (unsigned)OSIncrementAtomic(&serial) + 1;
		fPulsePid = (unsigned)proc_selfpid();
		bzero(&fPulse, sizeof(fPulse));
	}
	{
		char procname[32] = "?";
		proc_selfname(procname, sizeof(procname));
		fInfoEligible = gVsyncLock == 1 && type == 0 && !strcmp(procname, "backboardd");
		IOLog("MiniIOMobileFramebuffer: opened by %s[%d], type %u\n", procname, proc_selfpid(), (unsigned) type);
	}
	return true;
}

bool
IOMobileFramebufferUserClient::start(IOService * provider)
{
	fOwner = OSDynamicCast(IOMobileFramebuffer, provider);
	if (fOwner == NULL || !IOUserClient::start(provider)) {
		return false;
	}
	fLock = IOLockAlloc();
	fVSyncCall = thread_call_allocate(&IOMobileFramebufferUserClient::vsyncFired, this);
	if (fInfoEligible && fLock && fVSyncCall && fOwner->fPhaseActive) {
		fInfoCall = thread_call_allocate_with_options(&IOMobileFramebufferUserClient::infoFired, this,
		    THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);
		if (fInfoCall) fOwner->retain();
	}
	return fLock != NULL && fVSyncCall != NULL;
}

IOReturn
IOMobileFramebufferUserClient::clientClose(void)
{
	if (fLock != NULL) {
		IOLockLock(fLock);
		fClosed = true;
		updateInfo();
		IOLockUnlock(fLock);
	}
	if (fVSyncCall != NULL) {
		thread_call_cancel_wait(fVSyncCall);
	}
	if (fInfoCall) thread_call_cancel_wait(fInfoCall);
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

void
IOMobileFramebufferUserClient::free(void)
{
	if (fInfoCall) {
		IOLockLock(fLock);
		fClosed = true;
		updateInfo();
		IOLockUnlock(fLock);
		thread_call_cancel_wait(fInfoCall);
		thread_call_free(fInfoCall);
		fInfoCall = NULL;
		fOwner->release();
	}
	if (fVSyncCall != NULL) {
		thread_call_cancel_wait(fVSyncCall);
		thread_call_free(fVSyncCall);
		fVSyncCall = NULL;
	}
	for (unsigned i = 0; i < kFBNotifyTypes; i++) {
		if (fPorts[i] != NULL) {
			releaseNotificationPort(fPorts[i]);
			fPorts[i] = NULL;
		}
	}
	if (fLock != NULL) {
		IOLockFree(fLock);
		fLock = NULL;
	}
	if (fTask != NULL) {
		task_deallocate(fTask);
		fTask = NULL;
	}
	IOUserClient::free();
}

IOReturn
IOMobileFramebufferUserClient::registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon)
{
	mach_port_t old;

	IOLog("MiniIOMobileFramebuffer: notification port for type %u\n", (unsigned) type);
	if (type >= kFBNotifyTypes) {
		return kIOReturnBadArgument;
	}
	IOLockLock(fLock);
	old = fPorts[type];
	fPorts[type] = port;
	if (type == kFBNotifyInfo) updateInfo();
	if (type == kFBNotifyVSync && port != NULL && fCallbacks[type] != 0 && !fVSyncRunning && !fClosed) {
		/* (the refreshes asked for before there was a port to send them to stopped at the first: started again) */
		fVSyncRunning = true;
		armVSync();
	}
	IOLockUnlock(fLock);
	if (old != NULL) {
		releaseNotificationPort(old);
	}
	return kIOReturnSuccess;
}

/* Client lock first, then flip lock. Close disconnects the callout before cancel_wait. */
void
IOMobileFramebufferUserClient::updateInfo(void)
{
	if (!fInfoCall) return;
	const bool active = fb_info_ready(true, fCallbacks[kFBNotifyInfo] != 0,
	    fPorts[kFBNotifyInfo] != NULL, fClosed, fInfoEnabled);
	IOLockLock(fOwner->fFlipLock);
	if (active || fOwner->fInfoSink == fInfoCall) {
		fOwner->fInfoTime = 0;
		fOwner->fInfoSink = active ? fInfoCall : NULL;
	}
	IOLockUnlock(fOwner->fFlipLock);
}

void
IOMobileFramebufferUserClient::infoFired(thread_call_param_t self, thread_call_param_t unused)
{
	((IOMobileFramebufferUserClient *) self)->frameInfo();
}

void
IOMobileFramebufferUserClient::frameInfo(void)
{
	OSAsyncReference64 ref;
	io_user_reference_t args[3];
	uint64_t at = 0;
	uint32_t swap = 0, period = 0;
	IOLockLock(fLock);
	IOLockLock(fOwner->fFlipLock);
	if (fb_info_ready(fOwner->fInfoSink == fInfoCall, fCallbacks[kFBNotifyInfo] != 0,
	    fPorts[kFBNotifyInfo] != NULL, fClosed, fInfoEnabled) && !fOwner->fFlipQuiescing &&
	    fOwner->fInfoTime && mach_absolute_time() >= fOwner->fInfoDue) {
		at = fOwner->fPhase.anchor;
		period = fOwner->fPhase.period;
		swap = fOwner->fInfoSwap;
		args[0] = 1; /* tag zero, one full-width timestamp */
		args[1] = swap;
		args[2] = fOwner->fInfoTime;
		fOwner->fInfoTime = 0;
	}
	IOLockUnlock(fOwner->fFlipLock);
	if (!at) {
		IOLockUnlock(fLock);
		return;
	}
	setAsyncReference64(ref, fPorts[kFBNotifyInfo], fCallbacks[kFBNotifyInfo], fRefcons[kFBNotifyInfo], fTask);
	const uint64_t sent = micros(mach_absolute_time());
	const IOReturn rc = sendAsyncResult64WithOptions(ref, kIOReturnSuccess, args, 3, kIOUserNotifyOptionCanDrop);
	const uint32_t n = ++fInfoSent;
	IOLockUnlock(fLock);
	if (n <= 3 || n % 600 == 0)
		IOLog("fb-vsync: info=%u swap=%u period=%u lag=%llu result=%#x!\n", n, swap, period, sent - at, rc);
	if (gTimeAt && fb_time_take(gTimeAt, sent, &gTimeInfo, 512))
		hakios_tl("ft: f %u %llu %llu %u!\n", swap, at, sent, (unsigned)(rc == kIOReturnSuccess));
}

void
IOMobileFramebufferUserClient::vsyncFired(thread_call_param_t self, thread_call_param_t unused)
{
	((IOMobileFramebufferUserClient *) self)->vsync();
}

/* With the lock held. */
void
IOMobileFramebufferUserClient::armVSync(void)
{
	uint64_t period, now = mach_absolute_time();

	/* one refresh after the last, not after whenever we got round to this: the rate does not drift */
	if (gVsyncLock == 1 && fOwner->fPhaseActive) {
		IOLockLock(fOwner->fFlipLock);
		const struct fb_phase phase = fOwner->fPhase;
		IOLockUnlock(fOwner->fFlipLock);
		fVSyncTime = usToAbs(fb_phase_next(&phase, micros(now), micros(fVSyncTime)));
		thread_call_enter_delayed_with_leeway(fVSyncCall, NULL, fVSyncTime, 0, THREAD_CALL_DELAY_SYS_CRITICAL);
		return;
	}
	if (gPanel.ok) {
		/*
		 * The panel's own refresh: the next of its readouts to begin, at least half a refresh after
		 * the one told last (none twice, and none left out for a timer that ran late)
		 */
		scanObserve();
		period = gPanel.period;
		if (gPanel.ok) {
			uint64_t next = scanNextStart(now + usToAbs(500));

			if (fVSyncTime != 0 && next < fVSyncTime + period / 2) {
				next += period;
			}
			fVSyncTime = next;
			thread_call_enter_delayed(fVSyncCall, fVSyncTime);
			return;
		}
	}
	nanoseconds_to_absolutetime(NSEC_PER_SEC / refreshHz(), &period);
	fVSyncTime += period;
	if (fVSyncTime <= now || fVSyncTime > now + 2 * period) {
		fVSyncTime = now + period;
	}
	thread_call_enter_delayed(fVSyncCall, fVSyncTime);
}

/* The interval is [b/2, (b+1)/2) seconds of uptime. Report only
 * completed intervals with activity. Never print under the client lock. */
void
IOMobileFramebufferUserClient::pulseReport(const struct fb_pulse &p, bool enabled)
{
	IOLog("fb-pulse: b=%llu id=%u pid=%u hz=%u sub=%u attempts=%u err=%u gaps=%u,%u,%u late=%llu "
	    "end=%u/%llu wait=%u/%u/%u/%llu!\n", p.bucket, fPulseId, fPulsePid, refreshHz(), (unsigned)enabled,
	    p.sends, p.errors, p.single, p.twice, p.other, p.late_us, p.ends, p.end_us,
	    p.waits, p.busy, p.blocked, p.wait_us);
}

/*
 * One refresh: tell the client, which gets three 64-bit numbers as six 32-bit halves --
 * the time of this refresh, the same again (the time it was presented), and a counter.
 */
void
IOMobileFramebufferUserClient::vsync(void)
{
	OSAsyncReference64 ref;
	io_user_reference_t args[6];
	uint64_t now, sentAt = 0;
	bool send = false, report = false, sendOk = false;
	struct fb_pulse sample;

	IOLockLock(fLock);
	now = fVSyncTime;
	if (fClosed || fCallbacks[kFBNotifyVSync] == 0 || fPorts[kFBNotifyVSync] == NULL) {
		fVSyncRunning = false;
	} else {
		if (fOwner->fPhaseActive) {
			/* A new latch may have arrived since the prediction was armed.
			 * Retarget this tick in place. Calling armVSync here skips it. */
			IOLockLock(fOwner->fFlipLock);
			const uint64_t anchor = fOwner->fPhase.anchor;
			IOLockUnlock(fOwner->fFlipLock);
			const uint64_t due = usToAbs(anchor + FB_PHASE_DELAY_US);
			if (anchor && due > mach_absolute_time()) {
				fVSyncTime = due;
				thread_call_enter_delayed_with_leeway(fVSyncCall, NULL, due, 0, THREAD_CALL_DELAY_SYS_CRITICAL);
				IOLockUnlock(fLock);
				return;
			}
		}
		fVSyncCount++;
		setAsyncReference64(ref, fPorts[kFBNotifyVSync], fCallbacks[kFBNotifyVSync], fRefcons[kFBNotifyVSync], fTask);
		args[0] = (uint32_t) now;
		args[1] = now >> 32;
		args[2] = (uint32_t) now;
		args[3] = now >> 32;
		args[4] = (uint32_t) fVSyncCount;
		args[5] = fVSyncCount >> 32;
		send = true;
		armVSync();
		/*
		 * sent with the lock held: registerNotificationPort() swaps the port under it and lets the old one go after, and
		 * a send after the lock was let go could be to a port freed meanwhile. (The send drops rather than waits: it does
		 * not hold the lock for long.)
		 */
		const IOReturn result = sendAsyncResult64WithOptions(ref, kIOReturnSuccess, args, 6, kIOUserNotifyOptionCanDrop);
		if (gTimeAt && gAliothFast) {
			sentAt = micros(mach_absolute_time());
			sendOk = result == kIOReturnSuccess;
		}
		if (gPulse == 1 && gAliothFast)
			report = fb_pulse_note(&fPulse, &sample, FB_PULSE_VBL, micros(mach_absolute_time()),
			    micros(now), refreshHz(), result != kIOReturnSuccess);
	}
	IOLockUnlock(fLock);
	if (send) {
		if (sentAt && fb_time_take(gTimeAt, sentAt, &gTimeVbl, 1536))
			hakios_tl("ft: v %u %llu %llu %u!\n", fPulsePid, micros(now), sentAt, (unsigned)sendOk);
		uint64_t late;

		absolutetime_to_nanoseconds(mach_absolute_time() - now, &late);
		if (gTouchLat && late > NSEC_PER_MSEC) {
			/* tl: y COUNT due DUE late US: a refresh told to the window server over a millisecond late */
			hakios_tl("tl: y %llu due %llu late %llu\n", fVSyncCount, micros(now), late / NSEC_PER_USEC);
		}
	} else if (gTouchLat) {
		hakios_tl("tl: Y off at %llu\n", micros(mach_absolute_time()));
	}
	if (report) pulseReport(sample, true);
}

/*
 * A call made asynchronously hands over a send right to its wake port, which is the driver's once the call succeeds
 * (MIG takes it back only on an error). None of these calls keeps it -- the answers go to the notification ports -- so it
 * is given back here, or every such call would leave a port behind for good.
 */
IOReturn
IOMobileFramebufferUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments * args,
    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference)
{
	IOReturn result;

	/*
	 * (closed: its program is gone, or let go of it. Whoever else has the connection still -- it was handed on -- is not
	 * served in its place: the answers would be made in the space of the task that opened it)
	 */
	IOLockLock(fLock);
	result = fClosed ? kIOReturnNotOpen : kIOReturnSuccess;
	IOLockUnlock(fLock);
	if (result == kIOReturnSuccess) {
		const bool trace = gPulse == 1 && gAliothFast &&
		    (selector == kFBMethodSwapEnd || selector == kFBMethodSwapWait);
		const uint64_t before = trace ? micros(mach_absolute_time()) : 0;
		result = method(selector, args);
		if (trace) {
			struct fb_pulse sample;
			const uint64_t finish = micros(mach_absolute_time());
			IOLockLock(fLock);
			/* Bucket under the lock so a callback cannot move the counter backwards.
			 * The duration excludes acquiring this extra diagnostic lock. */
			const uint64_t now = micros(mach_absolute_time());
			const bool report = fb_pulse_note(&fPulse, &sample,
			    selector == kFBMethodSwapEnd ? FB_PULSE_END : FB_PULSE_WAIT,
			    now, now - (finish - before), refreshHz(), result == kIOReturnBusy);
			const bool enabled = fVSyncRunning;
			IOLockUnlock(fLock);
			if (report) pulseReport(sample, enabled);
		}
	}

	(void) dispatch;
	(void) target;
	(void) reference;
	if (result == kIOReturnSuccess && args->asyncWakePort != MACH_PORT_NULL) {
		releaseAsyncReference64(args->asyncReference);
	}
	return result;
}

/* No private bytes in the log. Each selector gets its own budget so a
 * rapid series of matrix requests cannot hide the initial gamma query. */
static void
fbColorTrace(uint32_t selector, const IOExternalMethodArguments *args)
{
	static uint32_t last[85], count[85];
	if (selector >= 85 || args->structureInputDescriptor || args->structureOutputDescriptor) return;
	const struct hakios_board *board = hakios_board();
	if (!board || !board->name || strcmp(board->name, "alioth")) return;
	char proc[32] = "";
	proc_selfname(proc, sizeof(proc));
	if (strcmp(proc, "backboardd")) return;
	struct fb_color_note note;
	if (!fb_color_note_make(selector, args->scalarInput, args->scalarInputCount, args->scalarOutputCount,
	    args->structureInput, args->structureInputSize, args->structureOutputSize, &note)) return;
	if (__atomic_exchange_n(&last[selector], note.signature, __ATOMIC_RELAXED) == note.signature) return;
	const unsigned n = __atomic_add_fetch(&count[selector], 1u, __ATOMIC_RELAXED);
	if (n <= 24)
		IOLog("fb-color: backboardd sel=%u key=%u n=%u shape=%s answer=%s\n", selector, note.key, n,
		    note.shape, selector == 27 || selector == 57 ? "zero" : "ignored");
}

IOReturn
IOMobileFramebufferUserClient::method(uint32_t selector, IOExternalMethodArguments * args)
{
	const uint64_t * in = args->scalarInput;
	uint64_t * out = args->scalarOutput;
	MiniIOSurface * s;

	if (selector < 128 && gFBCalls[selector] < gFBTrace) {
		char procname[32] = "?";

		gFBCalls[selector]++;
		proc_selfname(procname, sizeof(procname));
		/* printf and not IOLog: both reach the kernel's log, which the loader brings back from the
		 * phone, and only printf reaches a serial console -- QEMU's, where these lines are how one
		 * sees whether the window server swaps at all */
		printf("MiniIOMobileFramebuffer: %s[%d] selector %u (scalars %u in [0x%llx 0x%llx 0x%llx 0x%llx], %u out; "
		    "structure %u in, %u out)\n", procname, proc_selfpid(), selector, args->scalarInputCount,
		    args->scalarInputCount > 0 ? in[0] : 0, args->scalarInputCount > 1 ? in[1] : 0,
		    args->scalarInputCount > 2 ? in[2] : 0, args->scalarInputCount > 3 ? in[3] : 0, args->scalarOutputCount,
		    args->structureInputSize, args->structureOutputSize);
	}

	switch (selector) {
	case kFBMethodGetDisplaySize:                   /* out: width, height */
		if (args->scalarOutputCount < 2) {
			return kIOReturnBadArgument;
		}
		out[0] = fOwner->fWidth;
		out[1] = fOwner->fHeight;
		args->scalarOutputCount = 2;
		return kIOReturnSuccess;

	case kFBMethodGetID:
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = 1;
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	case kFBMethodGetDotPitch:                      /* out: pixels per inch */
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = kFBDotsPerInch * fOwner->fWidth / kFBDefaultWidth;
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	case kFBMethodGetLayerDefaultSurface:           /* in: size wanted (or 0, 0); out: a send right for the surface */
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		s = fOwner->defaultSurface();
		if (s == NULL) {
			return kIOReturnNoMemory;
		}
		out[0] = MiniIOSurfaceMakeSendRight(fTask, s);
		args->scalarOutputCount = 1;
		return out[0] != 0 ? kIOReturnSuccess : kIOReturnNoMemory;

	case kFBMethodSwapBegin:                        /* out: the number of the new swap */
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = OSIncrementAtomic(&fOwner->fSwapID) + 1;
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	case kFBMethodSwapEnd:
		if (args->structureInput == NULL || args->structureInputSize < SWAP_SIZE) {
			IOLog("MiniIOMobileFramebuffer: swap request of %u bytes, expected %u\n", args->structureInputSize, SWAP_SIZE);
			return kIOReturnBadArgument;
		}
		if (args->structureInputSize >= SWAP26_SIZE) {
			/*
			 * Darwin 26's request (0x588 bytes) is Darwin 16.5's with 0x48 bytes more ahead of the swap's own
			 * fields: the ID, the layers' surfaces, source rectangles, flags, destination rectangles and the
			 * masks of the layers set and cleared all sit 0x48 further on (kern_SwapBegin/SwapSetLayer in
			 * IOMobileFramebuffer.framework). Seen from there it is the old one.
			 */
			uint8_t old[SWAP_SIZE];

			memcpy(old, (const uint8_t *) args->structureInput + SWAP26_SHIFT, SWAP_SIZE);
			struct mini_event_sample sample = {};
			uint64_t entered = 0;
			if (fOwner->fGuard) {
				entered = mach_absolute_time();
				uint32_t port;
				uint64_t target;
				if (fb_wait_event((const uint8_t *) args->structureInput, args->structureInputSize, &port, &target)) {
					sample.state = port ? ME_BAD : ME_NONE;
					OSObject *obj = NULL;
					if (port && fTask == current_task() && copyObjectForPortNameInTask(fTask, port, &obj) == kIOReturnSuccess) {
						if (obj) MiniIOSurfaceSampleEvent(obj, target, &sample);
						OSSafeReleaseNULL(obj);
					}
				}
			}
			fOwner->present(old, sample, entered);
			return kIOReturnSuccess;
		}
		fOwner->present((const uint8_t *) args->structureInput, {}, 0);
		return kIOReturnSuccess;

	case kFBMethodSwapWait:                         /* in: the swap, options (fb_swap_wait=0: on the screen as soon as it is made) */
		if (gTouchLat) {
			hakios_tl("tl: w %llu %#llx %#llx at %llu\n", args->scalarInputCount > 0 ? in[0] : 0,
			    args->scalarInputCount > 1 ? in[1] : 0, args->scalarInputCount > 2 ? in[2] : 0, micros(mach_absolute_time()));
		}
		if (args->scalarInputCount < 2) return kIOReturnSuccess;
		if (gTimeAt && gAliothFast) {
			const uint64_t start = micros(mach_absolute_time());
			const IOReturn answer = fOwner->swapWait((uint32_t)in[0], (uint32_t)in[1]);
			const uint64_t end = micros(mach_absolute_time());
			if (fb_time_take(gTimeAt, start, &gTimeWaits, 1536))
				hakios_tl("ft: w %u %u %llu %llu %u %u!\n", (unsigned)in[0], (unsigned)in[1],
				    start, end, fOwner->fPanelSwap, (unsigned)(answer == kIOReturnBusy));
			return answer;
		}
		return fOwner->swapWait((uint32_t)in[0], (uint32_t)in[1]);
	case kFBMethodSwapSignal:
	case kFBMethodSwapCancel:
	case kFBMethodSwapCancelAll:
	case kFBMethodRequestPowerChange:
		return kIOReturnSuccess;

	case kFBMethodChangeFrameInfo:
		if (fInfoCall && args->scalarInputCount == 2 && in[0] == kFBNotifyInfo) {
			IOLockLock(fLock);
			fInfoEnabled = (in[1] & 1) != 0;
			updateInfo();
			IOLockUnlock(fLock);
		}
		return kIOReturnSuccess;

	case kFBMethodNotifications:                    /* in: callback (0 = off), its argument, type, 0 */
		if (args->scalarInputCount < 3 || in[2] >= kFBNotifyTypes) {
			return kIOReturnBadArgument;
		}
		IOLockLock(fLock);
		fCallbacks[in[2]] = in[0];
		fRefcons[in[2]] = in[1];
		if (in[2] == kFBNotifyInfo) updateInfo();
		if (in[2] == kFBNotifyVSync && gTouchLat) {
			hakios_tl("tl: Y %s at %llu\n", in[0] != 0 ? (fVSyncRunning ? "on-running" : "on") : "asked-off",
			    micros(mach_absolute_time()));
		}
		if (in[2] == kFBNotifyVSync && in[0] != 0 && !fVSyncRunning && !fClosed) {
			fVSyncRunning = true;
			armVSync();
		}
		IOLockUnlock(fLock);
		return kIOReturnSuccess;

	case kFBMethodSupportedFrameInfo:               /* in: tag index, out: count, transport, tag */
		if (fInfoCall && args->scalarInputCount == 1 && !in[0] &&
		    args->scalarOutputCount >= 2 && args->structureOutput && args->structureOutputSize >= 64) {
			out[0] = 1;
			out[1] = 0; /* notification port, not IODataQueue */
			args->scalarOutputCount = 2;
			bzero(args->structureOutput, 64);
			memcpy(args->structureOutput, "Presentation_time", sizeof("Presentation_time"));
			args->structureOutputSize = 64;
			IOLockLock(fLock);
			bool announce = !fInfoAnnounced;
			fInfoAnnounced = true;
			IOLockUnlock(fLock);
			if (announce) IOLog("fb-vsync: backboardd queried Presentation_time!\n");
			return kIOReturnSuccess;
		}
		if (args->scalarOutputCount >= 1) {
			out[0] = 0;
			args->scalarOutputCount = 1;
		}
		if (args->structureOutput != NULL) {
			bzero(args->structureOutput, args->structureOutputSize);
		}
		return kIOReturnSuccess;

	case kFBMethodGetBlock:                         /* in: which block; out: its bytes */
		if (args->structureOutput == NULL) {
			return kIOReturnBadArgument;
		}
		bzero(args->structureOutput, args->structureOutputSize);
		if (args->scalarInputCount >= 1 && in[0] == 0x40 && args->structureOutputSize >= 12) {
			/* the current mode: its colour and timing identifiers */
			uint32_t ids[2] = { kFBColorID, kFBTimingID };

			memcpy((uint8_t *) args->structureOutput + 4, ids, sizeof(ids));
		}
		return kIOReturnSuccess;

	case kFBMethodGetCurrentAbsoluteTime:
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = mach_absolute_time();
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	default:
		break;
	}

	if (gFBColorTrace == 1) fbColorTrace(selector, args);
	if (selector < 128 && !(gFBLogged[selector / 64] & (1ULL << (selector % 64)))) {
		gFBLogged[selector / 64] |= 1ULL << (selector % 64);
		IOLog("MiniIOMobileFramebuffer: selector %u not implemented (scalars %u in [0x%llx 0x%llx 0x%llx], %u out; "
		    "structure %u in, %u out)\n", selector, args->scalarInputCount, args->scalarInputCount > 0 ? in[0] : 0,
		    args->scalarInputCount > 1 ? in[1] : 0, args->scalarInputCount > 2 ? in[2] : 0, args->scalarOutputCount,
		    args->structureInputSize, args->structureOutputSize);
	}
	/* a request that only sets something is accepted; one that wants an answer gets zeros */
	if (args->scalarOutputCount != 0) {
		bzero(out, args->scalarOutputCount * sizeof(out[0]));
	}
	if (args->structureOutput != NULL && args->structureOutputSize != 0) {
		bzero(args->structureOutput, args->structureOutputSize);
	}
	return kIOReturnSuccess;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * IOMobileFramebuffer.framework counts the displays it should wait for by looking for
 * children of /arm-io in the device tree whose device_type is "display-subsystem".
 */
static void
publishDisplayNode(void)
{
	IORegistryEntry * armio = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
	IORegistryEntry * node;
	OSDictionary * props;
	OSData * data;

	if (armio == NULL) {
		IOLog("MiniIOMobileFramebuffer: no /arm-io in the device tree\n");
		return;
	}
	node = OSTypeAlloc(IORegistryEntry);
	props = OSDictionary::withCapacity(4);
	if (node != NULL && props != NULL) {
		data = OSData::withBytes("display-subsystem", sizeof("display-subsystem"));
		props->setObject("device_type", data);
		OSSafeReleaseNULL(data);
		data = OSData::withBytes("hakios,framebuffer", sizeof("hakios,framebuffer"));
		props->setObject("compatible", data);
		OSSafeReleaseNULL(data);
		data = OSData::withBytes("disp0", sizeof("disp0"));
		props->setObject("name", data);
		OSSafeReleaseNULL(data);
		if (node->init(props)) {
			node->setName("disp0");
			node->attachToParent(armio, gIODTPlane);
		}
	}
	OSSafeReleaseNULL(props);
	OSSafeReleaseNULL(node);
	armio->release();
}

/*
 * The graphics accelerator. There is none, but CoreAnimation waits half a minute for a
 * service of this class to appear before it looks for a GPU at all (once per process). An
 * accelerator without the properties that name its Metal and OpenGL ES drivers is passed
 * over by both, which leaves CoreAnimation with its software renderer, as before.
 *
 * With boot-arg metal=1 the service names our Metal plug-in from the start: MetalPluginName
 * "HakiosMetal", MetalPluginClassName "HakiosMetalDevice" (components/metal/plugin/plugin/HakiosMetalCA.m, installed as
 * /System/Library/Extensions/HakiosMetal.bundle), and a program that asks Metal for a device gets
 * ours -- CoreAnimation in backboardd among them, which then draws the screen with the GPU. A user
 * process may also remove the two, or put them back as they were (setProperties below): removing
 * them is the way back to the software renderer without a reboot. Without metal=1 (the default)
 * nothing changes: CoreAnimation keeps its software renderer, as in the RAM-only release. See
 * Documentation/metal-glass.md.
 */

/* Metal's step 2 reads exactly these two, in this order, off this service (docs/metal.md 1). */
#define kAcceleratorPluginNameKey      "MetalPluginName"
#define kAcceleratorPluginClassNameKey "MetalPluginClassName"
/* ... and the only values they take here: Arcturus Engine's plug-in (components/metal/plugin).
 * Keep kAcceleratorPluginName as "HakiosMetal" so existing flashed system volumes (/System/Library/Extensions/HakiosMetal.bundle)
 * resolve via /hakios/lib/HakiosMetal.bundle -> ArcturusEngine.bundle and instantiate ArcturusDevice. */
#define kAcceleratorPluginName         "HakiosMetal"
#define kAcceleratorPluginClassName    "ArcturusDevice"

static bool gAcceleratorTakesProperties;        /* boot-arg metal=1 */

class IOAcceleratorES : public IOService
{
	OSDeclareDefaultStructors(IOAcceleratorES);

public:
	virtual IOReturn setProperties(OSObject * properties) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(IOAcceleratorES, IOService);

/*
 * Switch Metal's own device discovery on, from user space: IORegistryEntrySetCFProperties() with
 * MetalPluginName and MetalPluginClassName. Metal reads the first (getMetalPluginClassForService,
 * 0x181a39ba4), builds "/System/Library/Extensions/" + it + ".bundle", opens that with NSBundle
 * and takes the class the second names; with the first missing it returns nil before it even
 * reads the second, and that single `cbz` is where the chain breaks on this port today.
 *
 * This method is the only thing that was in the way. IORegistryEntry::setProperties is
 * "return kIOReturnUnsupported" (IORegistryEntry.cpp) and IOService does not override it; the
 * MAC check in front of the call has no policy to ask, because this kernel registers no iokit
 * hook (bsd/kern/kern_minimac.c); and this service carries no property whitelist.
 *
 * Why it is gated on a boot-arg, which is a measured risk and not caution in general
 * (docs/metal.md 10.14): the conditions Metal puts on a device object are asserts, not soft
 * refusals (10.2-10.3). A process that asks Metal and is handed a half-made device does not
 * degrade to another renderer -- it aborts ("Assertion failed: ([self
 * conformsToProtocol:@protocol(MTLDeviceSPI)])", "failed assertion _limits.maxColorAttachments
 * > 0"), and an aborting daemon is restarted by launchd, which is a loop. Published instead at
 * registerService() time, the properties would exist before launchd, backboardd and SpringBoard
 * are born, so each of the three would take the Metal road on its first call, with nobody left
 * to read the log. Behind a boot-arg, a machine that has them is a machine booted on purpose to
 * have them, and the first such boot is meant to be RC=rc.darwin, where launchd is never born.
 *
 * An empty string removes a property rather than setting it. That is the way out of the loop
 * above without a reboot: the properties live only in the registry, so processes started after
 * they are gone go back to the software road.
 *
 * Everything else is refused, and refused whole, before anything is set: every process on the
 * machine can reach this method and the only thing it exists for is this one switch. That goes for
 * the values too: each property is either our plug-in's own name (kAcceleratorPluginName,
 * kAcceleratorPluginClassName) or empty. Metal makes a path of the first, so any other string
 * -- "../../../tmp/x", say -- would have every process that asks Metal for a device afterwards
 * load a bundle of the sender's choosing; compared whole with our name, no "/" or ".." gets by.
 */
IOReturn
IOAcceleratorES::setProperties(OSObject * properties)
{
	OSDictionary * dict = OSDynamicCast(OSDictionary, properties);
	OSCollectionIterator * keys;
	OSObject * next;
	char who[32] = "?";

	if (!gAcceleratorTakesProperties) {
		static unsigned said;

		if (said++ < 4) {
			proc_selfname(who, sizeof(who));
			IOLog("IOAcceleratorES: %s asks to set properties on it; boot-arg arcturus=1 was not given\n", who);
		}
		return kIOReturnUnsupported;
	}
	if (dict == NULL || dict->getCount() == 0) {
		return kIOReturnBadArgument;
	}
	keys = OSCollectionIterator::withCollection(dict);
	if (keys == NULL) {
		return kIOReturnNoMemory;
	}
	proc_selfname(who, sizeof(who));
	while ((next = keys->getNextObject()) != NULL) {
		const OSSymbol * key = OSDynamicCast(OSSymbol, next);

		if (key == NULL || (!key->isEqualTo(kAcceleratorPluginNameKey) &&
		    !key->isEqualTo(kAcceleratorPluginClassNameKey))) {
			IOLog("IOAcceleratorES: refusing what %s sent: only " kAcceleratorPluginNameKey " and "
			    kAcceleratorPluginClassNameKey " are taken here\n", who);
			keys->release();
			return kIOReturnUnsupported;
		}
		OSString * value = OSDynamicCast(OSString, dict->getObject(key));

		if (value == NULL) {
			IOLog("IOAcceleratorES: refusing \"%s\" from %s: ArcturusEngine reads it as a CFString\n",
			    key->getCStringNoCopy(), who);
			keys->release();
			return kIOReturnBadArgument;
		}
		if (value->getLength() != 0 && !value->isEqualTo(key->isEqualTo(kAcceleratorPluginNameKey) ?
		    kAcceleratorPluginName : kAcceleratorPluginClassName)) {
			IOLog("IOAcceleratorES: refusing %s from %s: it is \"%s\" or nothing\n", key->getCStringNoCopy(), who,
			    key->isEqualTo(kAcceleratorPluginNameKey) ? kAcceleratorPluginName : kAcceleratorPluginClassName);
			keys->release();
			return kIOReturnBadArgument;
		}
	}
	keys->reset();
	while ((next = keys->getNextObject()) != NULL) {
		const OSSymbol * key = OSDynamicCast(OSSymbol, next);
		OSString * value = OSDynamicCast(OSString, dict->getObject(key));

		if (value->getLength() == 0) {
			removeProperty(key);
			IOLog("IOAcceleratorES: %s removed by %s\n", key->getCStringNoCopy(), who);
		} else if (setProperty(key, value)) {
			IOLog("IOAcceleratorES: %s = %s, set by %s\n", key->getCStringNoCopy(),
			    value->getCStringNoCopy(), who);
		} else {
			IOLog("IOAcceleratorES: %s could not be set\n", key->getCStringNoCopy());
			keys->release();
			return kIOReturnNoMemory;
		}
	}
	keys->release();
	return kIOReturnSuccess;
}

static void
publishAccelerator(IOService * provider)
{
	IOAcceleratorES * accelerator = OSTypeAlloc(IOAcceleratorES);
	uint32_t metal = 0;
	bool hasMetal = PE_parse_boot_argn("metal", &metal, sizeof(metal)) && metal != 0;
	bool hasArcturus = !hasMetal && PE_parse_boot_argn("arcturus", &metal, sizeof(metal)) && metal != 0;

	gAcceleratorTakesProperties = hasMetal || hasArcturus;
	if (accelerator != NULL && accelerator->init() && accelerator->attach(provider)) {
		/* This describes the board even on a software boot. The plug-in opens the GPU separately. */
		const struct hakios_board * board = hakios_board();
		const char * model = board && board->gpu.model ? board->gpu.model : "Adreno";
		char renderer[96];

		snprintf(renderer, sizeof(renderer), "%s Tile-First", model);
		accelerator->setName("sgx");
		accelerator->setProperty("ArcturusEngineVersion", "2.0-arcturus");
		accelerator->setProperty("ArcturusRenderer", renderer);
		/* (before registerService: whoever finds the service finds it with them) */
		if (gAcceleratorTakesProperties) {
			accelerator->setProperty(kAcceleratorPluginNameKey, kAcceleratorPluginName);
			accelerator->setProperty(kAcceleratorPluginClassNameKey, kAcceleratorPluginClassName);
			/* the first line to look for in the log of such a boot */
			IOLog("ArcturusEngine: %s=%u: bound ArcturusDevice via ArcturusEngine.bundle (%s %s, chip %#x); "
			    "user space may remove or restore " kAcceleratorPluginNameKey " and " kAcceleratorPluginClassNameKey "\n",
			    hasArcturus ? "arcturus" : "metal", metal, board && board->soc ? board->soc : "unknown SoC",
			    model, board ? board->gpu.chip_id : 0);
		}
		accelerator->registerService();
	}
	OSSafeReleaseNULL(accelerator);
}

/*
 * A picture from inside the kernel (the GPU driver's first ones): rows of 32-bit pixels, put at
 * the top left corner of the panel as they are and cut to its size.
 */
extern "C" void
MiniIOMobileFramebufferShow(const uint8_t * pixels, uint32_t width, uint32_t height, uint32_t rowBytes)
{
	static bool graphics = false;
	uint32_t columns = width < vinfo.v_width ? width : (uint32_t) vinfo.v_width;
	uint32_t rows = height < vinfo.v_height ? height : (uint32_t) vinfo.v_height;

	if (vinfo.v_baseaddr == 0 || vinfo.v_depth != 32) {
		return;
	}
	if (!graphics) {
		/* Direct GPU presentation bypasses drawLayer's console handover. */
		graphics = true;
		PE_initialize_console(NULL, kPEGraphicsMode);
		PE_initialize_console(NULL, kPEReleaseScreen);
	}
	for (uint32_t y = 0; y < rows; y++) {
		memcpy((void *) (vinfo.v_baseaddr + (size_t) y * vinfo.v_rowbytes), pixels + (size_t) y * rowBytes,
		    (size_t) columns * 4);
	}
}

/* The panel's size in pixels, as MiniIOMobileFramebufferShow() cuts to it (0 x 0: there is no framebuffer to show on). */
extern "C" void
MiniIOMobileFramebufferPanel(uint32_t * width, uint32_t * height)
{
	bool usable = vinfo.v_baseaddr != 0 && vinfo.v_depth == 32;

	*width = usable ? (uint32_t) vinfo.v_width : 0;
	*height = usable ? (uint32_t) vinfo.v_height : 0;
}

void
MiniIOMobileFramebufferStart(IOService * provider)
{
	IOMobileFramebuffer * fb = OSTypeAlloc(IOMobileFramebuffer);

	if (fb == NULL || !fb->init() || !fb->attach(provider)) {
		OSSafeReleaseNULL(fb);
		return;
	}
	if (fb->start(provider)) {
		publishDisplayNode();
		publishAccelerator(provider);
	} else {
		fb->detach(provider);
	}
	fb->release();
}
