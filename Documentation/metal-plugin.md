# Metal on the Adreno, Darwin 27: Liquid Glass drawn by the GPU (the hakios-metal driver)

Liquid Glass, CASDF shapes and the large lock-screen clock are drawn by CoreAnimation's **Metal** renderer, in
backboardd. iOS 27 has no OpenGL renderer left, and its software renderer leaves these effects out. That is what
`gpu=0` shows: the glass incomplete (`Documentation/darwin26-boot.md`, item 10).

With `gpu=1 metal=1` and the pieces below, backboardd takes a Metal device of ours, and CoreAnimation draws
the screen on the Adreno.

## Alioth on iOS 27.2

Build Arcturus for the K40 with `ARCTURUS_CHIP=650` and use a Metal system
image and a matching plug-in. With `gpu=1 metal=1 metal_fps` check that
the kernel and the plug-in both report Adreno 650 and chip 0x06050002.
The device is obtained through `MTLCreateSystemDefaultDevice()`. Do not
reuse device registration addresses from an older OS.

Three defaults follow the chip reported by the kernel. They apply to
clients that already receive a device. They do not expand the process list.

| Default on 0x06050002 | Control for a comparison | What to verify |
| --- | --- | --- |
| Up to four samples per pixel | `metal_max_samples=2` | Resolve colours, sample positions, depth, stencil and reloading stored samples |
| Native FP32 filtering for both capability queries | `metal_fp32_native=0` | R16 and R32 scaling, adjacent mip levels and the sampler LOD range |
| Split eligible local arrays before shader compilation | `metal_split_locals=0` | Array digests, rendered pixels, GPU time and the cache generation |

The filtering override requires both inherited methods with their expected
Boolean signatures. Test an individual process with `metal_fp32_native=NAME`
or `metal_split_locals=NAME`. An explicit name limits that feature to the
selected process. Switching array lowering changes the shader cache
generation. Compare cold starts separately from warm starts.

On alioth at the 305 MHz boot setting, the Metal page of a local iOS 27
adaptation of System Check build 74 reported 133 passes, five skips and
no failures or crashes in each of two RAM boots. The first specified
`metal_max_samples=4`. The second used all three defaults. The 100-draw
local-array test at 4x measured 57.11 and 57.12 ms against its 60 ms limit.
The skips were two older registration checks, the older supply-table
check and two opt-in workloads. This run does not measure display refresh
or establish support for every Metal feature. Check the Home icons, widgets
and app transitions independently.

## Submitting an enqueued command buffer on the A650

On chip `0x06050002` the display compositor (`backboardd`) can submit
its sole explicit reservation on the calling thread. This is the default
for that process. Set `metal_inline=0` to use the serial worker again.
An explicit list **replaces** the default. For example,
`metal_inline=backboardd,ArcCheck` selects two clients that already have a
device. An invalid or repeated selection disables this path. The separate
`metal_queue_qos=NAME` experiment raises the two serial queues to interactive
priority for a single process. It is off by default.

The fast path requires a single pending reservation at the head, no job
attached to it and no event wait. A job that has left the list but is
waiting on the worker still counts. The unready head stays in place until
the engine has received the commit. An error callback may run before
commit returns. Only one of the callback and the caller signals submission,
posts the scheduled handlers and releases the reservation for later jobs.
Buffers without an explicit reservation still use the usual paths.

With `metal_fps`, the `queue:` line counts direct submissions, explicit
reservations sent on the caller, and arrivals at the serial worker.
`waits` counts arrivals that have event dependencies. `to-worker-ms`
sums the time from committing those queued buffers until the worker starts,
before their own event waits. It includes delays behind earlier tickets.
`max` is the largest such delay. Arrivals and GPU completions can belong
to different reporting intervals.

For a local check, see `graphics/arcturus/runtime/validation/arc-order`.
A phone trial at 305 MHz passed all four cases including reentry and
an earlier event wait. Two cold boots with the same 60 Hz scanout settings
measured a median interval between driver completions of 48.57 ms with the
worker and 16.73 ms on the caller while scrolling Settings. The corresponding
median GPU work intervals were 10.81 and 10.35 ms. Both boots ran the same
gesture sequence, one observation per configuration. These rates do not
measure the physical panel. Cold full-screen shader variants still affect
other animations.

A second pair of boots used the same 332-entry local shader seed. The
median interval between driver completions while scrolling went from
48.17 ms on the worker to 16.53 ms with the compositor default. The latter
run counted 133 of 136 intervals under 25 ms during the scroll. Returning
to the calculator still had an interval over 500 ms. A 60 Hz mode and a
high fraction of direct scans do not imply stable animation at that rate.

The ArcCheck comparison in
`graphics/arcturus/runtime/validation/arc-check` tested the application
separately. Each boot produced 360 callbacks per six-second phase. With
explicit enqueue in phase B, 359 of 359 submitted commands completed with
the worker and 360 of 360 with the caller. One callback found the client
busy on the first boot. Within the six-second window 358 and 360 commands
respectively had completed. The median time from commit to the handler was
1.312 and 1.162 ms. Drawable wait times also changed in the control phases.
Keep application caller submission opt-in while comparing heavier workloads.

## State (redwood, iOS 27.2 24B119)

Drawn by the GPU, as CoreAnimation means them to look:
- the lock screen with its glass clock;
- the home screen with its widgets and icons, the dock's and the search field's glass;
- a system alert's blurred glass over the home screen.

Four boots of 240–300 s ran with no crash of backboardd. The last one, with every fix below, had no refusal by
the plug-in before the run's end, except an accounting setter it takes without keeping.

Speed, measured with `rc.jobs.fps` and `darwin/tools/frames.py` (the 0.7 s after each gesture), with redwood's
defaults (`fb_hz=120`, `atm_diagnostic_config`, `metal_gmem_binning=1` in its `board.dts`; `logs/080215-run.log`,
`logs/081352-run.log`, `logs/082525-run.log`):

| Scene | Frames a second | Within 18 ms | GPU per frame |
| --- | --- | --- | --- |
| The lock screen, its clock and glass | 60 | | |
| The home screen's pages swiped | 66–70 | 87–89% | 10.1–10.6 ms |
| Settings' list flung under the glass search field | 80–82 | 95–97% | 9.7–10.1 ms |
| An app opening or closing (not measured again) | 12–20 | | up to 0.5 s |

The day before, the same scenario gave 51 and 57. Each frame now starts while the GPU still has the one before:
the window server's render thread used to wait for the GPU's end between frames on the plug-in's surface lock
(next section, item 6). In a long burst a frame is made every 10.5 ms, its GPU work done 19 ms after it was made
and on the panel at 30 ms; what paces that burst is the presenter's copy (What is next, 120 Hz).

At rest the home screen's frame is 16–19 ms of GPU time, drawn when the clock icon's hand moves (10 a second). A
week before these were 20 frames a second everywhere and 31–36 ms for the home screen's main pass alone.

## GPU health on alioth

After the 3D service starts, two read-only 32-bit sysctls count events since boot.
`kern.hakios.gpu_hangs` counts a stall when the service reports a failed long wait
or a ring that stayed full, including a stall followed by successful recovery.
`kern.hakios.gpu_dropped` counts validated submissions that never obtained a fence
after any retry. A command already in the ring when recovery begins has a fence
and does not count as a dropped submission. Neither counter includes requests
after shutdown. Reading a counter does not clear it. Compare readings before
and after an operation, allowing time for an outstanding wait to time out.

### Startup operating points on alioth

`kern.hakios.gpu_opp_v1` returns a read-only snapshot. Read 64 bytes with
`sysctlbyname` and check the length, version and chip before decoding the
16 native-endian `uint32_t` words. The index column below starts at zero.

| Word | Meaning |
| --- | --- |
| 0 | Version 1 |
| 1 | GPU chip ID `0x06050002` |
| 2 | Five active entries, excluding the GMU off entry |
| 3 | Startup selection, counting from 1 |
| 4 | Requested GPU clock in kHz |
| 5 | Counter measurement at startup in Hz, without rounding |
| 6–15 | Five pairs of frequency in kHz and supply level, in GMU order |

The expected pairs are `305000/64`, `400000/128`, `490000/192`, `587000/256`
and `670000/320`. Each supply value is the `qcom,level` in the high 16 bits
of the packed GPU vote. It is a rail level, with no conversion to millivolts.

The driver takes the pairs from the sent table, checks them against the board
and requires a single successful full request echo for both the table and the
startup vote. With `alioth_hfi_trace=1`, `alioth-opp` reports these two checks
and whether the snapshot was staged. The snapshot becomes readable only after
the 3D service starts. Other boards, missing evidence, a failed clock measurement,
a failed start and shutdown return `ENOENT`. A successful reading is immutable
across recovery. Reading issues no new hardware requests. Compare words 4 and 5
after accounting for units. A difference between them remains visible.

With `alioth_hfi_trace=1` the `alioth-hfi-ack` lines describe the existing
non-speed requests. On a normal GPU boot these are the frequency table,
the bus table, core firmware start, HFI start and finally slumber. Compare
`request` and `echo` and check for one complete answer with verdict zero,
`failed 0` and `echo-ok 1`. The answer packet's own `header` can have a
different sequence number. The speed request retains its separate
`alioth-hfi: level` line. Tracing changes no acceptance rule.

### Observing the 305 MHz request on alioth

Add `alioth_gpu_guard=1 alioth_hfi_trace=1 alioth_hfi_watch=1` to a GPU boot.
The watch is off by default and needs all three switches. It shares the
250 ms guard timer and its sensor readings. The synchronous first callback
runs before the service publishes the startup record and is excluded.

Every 10 s the `alioth_hfi_watch=1` line counts each callback in that
window once. Check `samples = ready + busy + queued + invalid` against the
adjacent guard summary. `longest_unready` counts the longest consecutive
run of non-ready samples within that window. Use the guard's `max_gap_ms`
and `late` to check for delays.

* `ready` requires two valid temperatures within 1 s of the previous callback,
  the confirmed level 1 startup record and a measured clock rounding to
  305 MHz, no hangs, recovery or dropped submissions, a completed nonzero
  last fence and three stable empty HFI queues. The next four-word header
  after the five startup requests must fit in a private copy of the state.
* `busy` means the last submitted fence is still outstanding.
* `queued` means the fence finished and at least one stable queue holds data.
* `invalid` includes incomplete or late readings, missing startup evidence,
  no submission yet, a GPU fault, malformed or moving queue indices and
  an unexpected sequence number.

Normal stop, recovery and the observer share the service lock. Panic
disarms the observer without waiting for it. The watch reads the retained
fence and HFI memory, leaves every packet and queue index alone, and never
rings the doorbell. Two snapshots cannot detect a complete producer lap.
A ready sample proves neither the current speed nor that firmware would
accept a request. No request is submitted and no frequency changes.

### Same-level HFI replay on the host

There is no runtime voting switch. The `hfi_repeat_*` scenarios in
`workbench/adreno_driver_test.c` replay the step 17 level 1 payload once
against the fake register bank. They run the existing sender and normal stop
and compare the replies with the private transaction model. A 1 ms deadline
in these tests is synthetic. Startup confirms the original choice only.
Repeating its bytes cannot establish that the live clock would stay unchanged.

| Host case | Observation |
| --- | --- |
| `ok` | Request 6 and its reply wrap the queues. A full echo allows slumber 7 in the model. Without the extra request, slumber remains 6. |
| `late` | The startup sender accepts an exact echo at the model deadline. The bounded transaction expires. |
| `unread`, `drained` | The same missing reply can leave the request queued or consumed. The normal stop sends slumber in both cases, even behind an unread vote. The model blocks further submissions. |
| `panic` | Quiescing after the doorbell resets the model GMU. The sender still attempts another register read. |

Before a device trial, the following questions need hardware or driver evidence.

* How can the current operating point and the effect of repeating a vote
  be verified without overriding a firmware reduction?
* Who owns the command and reply queues after a missed or ambiguous ACK?
  The service lock serializes normal stop and recovery with the observer.
  Recovery abandons fences and resets the 3D core. It does not resolve GMU
  transactions. A safe handoff to slumber or independent shutdown needs
  an explicit outcome for the unresolved case, without retries.
* How is each register access bounded through panic? The sender uses direct
  accesses outside the 300 ms bus logger. A poll count cannot bound a stalled
  access. The hypervisor watchdog can still be fed by another thread.
  `psci_smp_stop_others()` can time out with a CPU still running, and
  `loader_return()` then quiesces the GPU without the service lock.

## The pieces

| Piece | Where | What it does |
| --- | --- | --- |
| GPU service | `drivers/iokit/BoardGPU.cpp`, `bsd/dev/board/adreno.c` | msm-shaped buffers, submissions and fences through IOKit; an IOSurface's memory or a program's own pages as a GPU buffer (requests 0x7e, 0x7d); recovery after a hang (`gpu_recover`) |
| The plug-in's name | `IOAcceleratorES` in `MiniIOMobileFramebuffer.cpp` | with `metal=1`: `MetalPluginName` = HakiosMetal, `MetalPluginClassName` = HakiosMetalDevice. User space may remove them (an empty string) to go back to the software renderer without a reboot |
| The driver | `components/metal/plugin/` (hakios-metal, with its history) | Metal's command model on the Adreno: blits, compute, the render pass, textures, IOSurface textures. Its tests run against a fake GPU; `make test` |
| The compiler | `components/metal/plugin/tools/mesa/air` and `components/metal/plugin/src/compiler.cpp` | Apple's AIR to NIR (our front end), NIR to ir3 (Mesa), inside the driver, at pipeline creation |
| The plug-in | `components/metal/plugin/plugin/HakiosMetalCA.m` | the `MTLDevice` and its objects as Metal's private base classes want them, over the driver; the one that serves CoreAnimation |
| Mesa for the phone | `components/metal/plugin/tools/mk-mesa.sh` | Mesa 25.0.7's compiler archives, cross-built arm64e |
| Mesa for this machine | `components/metal/plugin/tools/mk-mesa-host.sh` | the same with the front end, for `make test MESA=1` and `make sweep MESA=1` |
| The bundle | `darwin/userland/metal.sh` | the plug-in over the driver and Mesa, arm64e, pacstrip, ldid → `$OBJ/HakiosMetal` |
| The images | `darwin/userland/root26-darwin.sh`, `darwin/tools/mkimage26.py --metal` | the bundle in the small image (`/hakios/lib/HakiosMetal.bundle`); in the system image the link `/System/Library/Extensions/HakiosMetal.bundle` to it, and the system's `.metallib` files |

Only the window server is shown the device (the plug-in's default). `metal_all=1` shows it to every process.

## Building and booting

On top of the iOS 27 steps in `Documentation/darwin26-boot.md`, with the kernel built:

```sh
bash darwin/userland/metal.sh            # Mesa's compiler, the driver, the plug-in: $OBJ/HakiosMetal
bash darwin/userland/root26-darwin.sh       # the small image, with lib/HakiosMetal.bundle
LAUNCHDAEMONS="$IOS/jobs26" WORK="$IOS/image-tree-prune" \
    python3 darwin/tools/mkimage26.py --prune --metal "$IOS/system27-metal.apfs"
python3 darwin/tools/darwin-write.py plan "$IOS/system27-metal.apfs" 0
DARWIN_WRITE=yes python3 darwin/tools/darwin-write.py write "$IOS/system27-metal.apfs" 0
./bench enter; ./bench ramdisk "$IOS/flashboot.apfs"
BENCH_RAMDISK="$IOS/root26-darwin.apfs" BENCH_CMDLINE="gpu=1 metal=1 wifi=1 root_apfs=ufs_darwin ufs=2 bootcpu=7" ./bench run
```

Notes:
- `root_apfs=ufs_darwin ufs=2 bootcpu=7` make the system on the flash the root (init's flash_root): the kernel reads
  the `darwin` partition through the loader (`ufs=2`) from a core of its own (`bootcpu=7`). Without them init runs
  the small image's rc as for a RAM boot and stops at `/sbin/launchd.darwin: No such file or directory`.
- A FocalTech unit of redwood (straps gpio96=1, gpio68=0) needs its touch firmware built into the kernel:
  `tools/mk-focaltech-fw.py focaltech_ts_fw_m20.bin $XNU_SRC/bsd/dev/board/focaltech_fw.h` from the phone's
  `/vendor/firmware`, then `kernel/build.sh`; without it the log says `focaltech: no firmware built in`.
- `--metal` keeps 280 Metal libraries, CoreAnimation's among them. That puts the image past fastboot's
  4 GiB - 1, so it is for the flash (`darwin-write.py`).
- A new plug-in needs only a new small image. The system image links to it and does not change.
- `RC_JOBS=darwin/userland/rc.jobs.unlock` for `root26-darwin.sh` swipes the lock screen away 100 s after the jobs
  start, which shows the home screen.

## Finding what is not served

**On the phone.** Every line of the plug-in starts `HakiosMetal[PROCESS PID]:`. Every selector or descriptor it
does not serve says `refused:` with the caller. Lines near the end of a run are not refusals of the plug-in's:
there the kernel answers its requests "not ready" because the run is ending (`--- loader_return_after expired ---`
in the log).

**On this machine.** The sweep compiles every function of a library, then lists the refusals by how often they
occur, in seconds:

```sh
components/metal/plugin/tools/mk-mesa-host.sh
make -C metal sweep MESA=1
metal/out/host-mesa/sweep "$IOS/rootfs/System/Library/Frameworks/QuartzCore.framework/default.metallib"
```

For iOS 27.2's QuartzCore (249 functions):

| Kind | Compiled |
| --- | --- |
| Vertex | 39 of 39 |
| Fragment | 154 of 156 |
| Kernel | 8 of 54 |

The 46 kernels left are tile shaders, which CoreAnimation asks only of a device that supports them. The two
fragment functions are the uber shaders `fixed_frag_lph_cph`/`_cpf`, whose pipelines specialise them first.

## What iOS 27 asked that 16.5 had not

Each item was found on the phone, in this order:

1. `-targetDeviceArchitecture` (Metal's loader asserts on nil): a `MTLTargetDeviceArchitecture` of cpu type 0, so
   no precompiled slice is ours and every pipeline is compiled from AIR.
2. `-setResponsibleTaskIDs:count:` on every command buffer, and `-setResponsibleProcess:` on buffers. These are
   accounting setters that no protocol declares. Setters like these are now taken and logged instead of raising.
3. Texture usage `0x10005`: the private hints 0x10000/0x20000. They change nothing for a linear texture and are
   dropped.
4. `air.get_read_sampler()`: a texel read takes a sampler and an offset (16 functions, `compute_average_luma`
   among them). Also `llvm.umax` and its kin (2 functions).
5. 48 bytes of constants bound at the last 48 of a page, for a range ir3 pads to 64. The driver now loads such a
   range itself, from the processor, instead of refusing the draw.

## Where the time went

What made the frames faster, in the order it was found (each commit has its measurements):

1. **The path renderer** (iOS 27's, not in 16.5): its coverage mask blitted and cleared over whole bands of the
   screen for every path. `ca_paths.c` keeps a map of where the mask can be non-zero and cuts `path_blit` and
   `path_clear` to it. The default wallpaper's six stripes are rasterized once
   (`components/wallpaper/inject_wallpaper.m`) rather than drawn by the path renderer every frame.
2. **The driver's per-draw cost**: small bytes in an arena of the command buffer, CoreAnimation's buffers read
   with `memcpy` from write-combined memory, each thread its own compiler.
3. **GMEM**: a fetch barrier as turnip's; fetching passes weigh toward GMEM; an attachment the draws do not touch
   has no bin; memoryless attachments are neither stored nor made anew each frame.
4. **Specialisation**: while a pipeline's uber shader is specialised for its buffer, CoreAnimation draws with the
   uber shader itself, 17.7 ms for one full-screen draw. A specialisation took 1.3–6 s on the phone; now about
   0.3 s (the folded branches taken away early, unread scratch dropped, the front end's NIR kept per module).
5. **Binning** in GMEM passes (the hardware gives each tile only the draws that reach it), redwood's default;
   a pass tiled over a corner of the screen is not binned, which had left the low-battery alert out of frames.
6. **One frame at a time no more.** The window server wraps its display's page in a texture anew every frame;
   the plug-in opened the surface's buffer in the kernel and closed it after the frame, and the close waited for
   the GPU's lock with the next frame's wrap waiting behind it. The last four surface buffers are kept now
   (found with `waitstack=1`: the render thread's waits, sampled in backboardd).

To measure: `metal_fps=1` (every two seconds), `metal_fps=timeline` (a heavy frame's passes), `metal_fps=draws`
(each draw of a sysmem pass timed), `gpu_log=1 touch_lat=1` with `frames.py`. To reproduce a specialisation on
this machine: `metal_air_dump=1`, `components/metal/plugin/tools/airdump.py`, `sweep -a MODULE.air -k 0=HEX -c ...`
(`HAKIOS_METAL_PHASES=1` times each phase).

## Testing four samples per pixel

Alioth advertises 1, 2 and 4 samples by default. To test the same cap on other chips,
boot with `metal_max_samples=4 metal_fps`.
Its heap plans, texture allocation, fragment compiler and render pipeline all use the requested count.
The device reads its limit once at creation. A local `/private/var/tmp/hakios-max-samples` containing
`2` or `4` overrides the boot argument. Restart the application after changing that file.

The two-sample mode (`metal_max_samples=2`, the default on other chips) keeps the cheaper path for Maps. The device advertises
only 1 and 2 samples. A client that requests four anyway gets a two-sample target and pipeline. The texture
reports its actual count. Invalid counts such as 3 or 8 are refused in either mode.

With `metal_fps` the first four-sample query and allocation in each process report the answer and backing
sample count. Check for `msaa: supports 4 samples per pixel: YES` and `msaa: requested 4, allocated 4 samples per pixel`.
Also verify a resolved 64×64 white triangle on black. For an edge on `x = y`, the interior must be white,
the exterior black and the diagonal must include grey pixels. The two 2x sample locations both lie on that
diagonal, so the two-sample control has no grey edge. The engine probe's `9ms` case also checks the two-sample
path at slope 0.625. Host tests cover the policy and backing allocation. Pixel coverage requires the GPU.

## What is next

- **Opening and closing an app.** The rasterized wallpaper is drawn again into its 896x1856 texture, by the path
  renderer, in a pass of a handful of draws: 293 ms when it went to sysmem.
- **The small cores.** This kernel's scheduler (Clutch, without SMT) puts the window server's threads on the
  Cortex-A55s as often as on the A78s; with `cpus=4` (the big cores alone) the home screen's pages ran at 51.5
  frames a second against 47.8, with a third of the long gaps.
- **120 Hz.** The panel runs at 120 Hz (`display_probe=1`: 2432 lines at 119.926 Hz) and the window server is
  told so (`fb_hz=120`, redwood's default). 16.5 reached 100–118 frames a second. What stands in the way now is the
  presenter's copy of each frame to the panel: scaled 828x1792 to 1080x2400 on the processor, in stripes behind
  the panel's readout so that no picture tears, it takes 10.7–11 ms a frame however few frames come -- a ceiling
  near 92 a second; at 69 a second 271 of 346 swaps waited for the frame before. Past it: the display block
  scanning the surface out itself, scaled by its own scaler, with no copy. (`bench screenshot` reads the panel's
  memory while a copy writes it, so a screenshot in motion holds rows of two frames; the recording does not.)
- **Compiled stages across boots.** `/private/var` starts empty at every boot of iOS 27 here. The stages a run
  compiled are taken off the phone over SSH (`darwin/tools/metal-cache-pull.sh`) into the next small image, where
  the plug-in reads them after its own cache (`/hakios/share/hakios-metal-cache`).
- **IOSurface pitch.** With `surf_row=992` the kernel prints up to 64 matching makers
  and the A650 plug-in prints up to 64 imports and 64 direct uses per process. Join
  `surf-row:` by sid and time, since IDs can be reused. The maker's `arg` is the
  explicit row size. `wrap` marks existing user memory. `room64` only measures
  capacity for an aligned packed layout. Even where it fits, the producer must
  choose the stride before it writes. No pixel data or addresses are logged.
  A separate A650 trial, `metal_skip_import=backboardd`, bypasses doomed 992-byte
  single-plane imports before making the same aligned shadow. This saves GPU
  mapping attempts and can save copying a client snapshot. The texture still
  needs its own aligned rows and retains the same write-back behaviour.
- **Camera service on the A650.** The opt-in `metal_camera=1` shows cameracaptured the device
  without changing `metal_procs`. A matching `metal_not` or `arcturus_not` still excludes it.
  A missing or repeated option leaves the existing visibility rules in effect. The
  `metal-camera:` line confirms admission. Device creation still needs a working GPU.
  This switch does not start a camera or enable capture.
- **Other processes.** The window server, iconservicesagent, Weather and Maps are shown the device (`metal_procs=NAME,NAME`
  shows it to others). Weather draws its skies with VFX on Metal and, without a device, ends at launch.
  iconservicesagent draws iOS 26's icons with RenderBox, SwiftUI's renderer, and downsamples them with CoreImage.
  With `metal_procs=iconservicesagent` every pipeline it asks for now compiles: its custom effects link the visible
  functions they call (`custom_fn`, through the pipeline's linked functions), and CoreImage's stitched kernels
  (`ci_asgDownH_affine_nearest` and its kin) build their samplers in a function that returns them. RenderBox
  accumulates a path's coverage by programmable blending, every edge of the path in one draw; in a sysmem pass
  those draws are now kept in raster order (`FLUSH_PER_OVERLAP_AND_OVERWRITE`), without which the icons lost rows
  and had their right edges cut straight. The Settings rows looked at then have their icons, after some 20 s of
  compiles on the first look. It is the default since: without the device it draws on the processor, and the
  pictures it hands Settings for some rows (Wi-Fi, Bluetooth, Battery, Camera, Control Center in one boot) hold no
  pixel with any alpha at all -- measured inside Preferences, on the `_image` of each row's `_SwiftUIProxyImage`;
  the same rows on every opening, with the icon cache moved aside or the agent restarted. With the device all ten
  rows of the first screen have their icons and the home screen's are whole.
- **Tile shaders** stay refused while `supportsTileShaders` is NO, as it is.
- **Other phones' GPUs.** Build the tables for one target, either A635
  (`ARCTURUS_CHIP=635`, redwood's 0x06030500) or A650
  (`ARCTURUS_CHIP=650`, alioth's 0x06050002). `arcturus_engine_chip_known`
  rejects a different nonzero chip ID. Renoir's Adreno 642 (0x06060010)
  still needs its registers checked against `a6xx.hpp`.

### Checking command buffers

Explicit `-enqueue` reserves a place before commit. A later commit on the same queue waits behind that
reservation, including when it also waits for an event. Releasing an uncommitted buffer withdraws the
reservation. The ordinary path with neither a reservation nor a pending event still submits synchronously.

The command buffer reports zero times until successful completion. Kernel start and end bracket the host's
submission call. GPU start and end report when that call returned successfully and when the host observed its
fence. These are host uptime boundaries. Hardware may already be executing at the first observation and may
finish before the waiter runs. The GPU counter used by per-pass profiling has a separate time origin.

For a direct device vector argument such as `device const float4 *`, the render encoder checks the alignment of
the declared type before recording the draw. A 16-byte offset is valid for that declaration. An offset of
4 is valid for a scalar float, but misaligned for the vector. The usual skip or `metal_strict=1` policy applies.
A skipped first draw leaves its clear pending for the encoder.

### Following a colour error

To compare function constants supplied on pipeline entries and their linked functions,
use `metal_linkfc=iconservicesagent` and keep `metal-linkfc:` lines. The diagnostic
is off by default. It accepts one exact process name and reports up to 64 linked
functions per process. Each `vs`, `fs` or `cs` descriptor stage has its own slots
starting at zero, with private functions after public ones and a limit of 16 slots.
The trace names only the entry point. It omits values, indices, labels and shader data.

`entry_n` and `linked_n` count supplied records visible to the plug-in. Each linked
record contributes to `same`, `conflict` or `missing` according to the last entry
value for its index. The comparison uses all 256 zero-padded bits, independent
of type. A missing entry value can be distinct from an explicit zero. `full=1`
means either input reached the 64-record cap. The trace observes descriptor
metadata, including compute descriptors, without changing compiler inputs or
cache keys. A conflict does not establish that the shader read that constant.

On chip `0x06050002`, set `metal_linkscope=iconservicesagent` to test per-function
bindings for one named process. Omit the option to restore the shared entry bindings.
The vertex and fragment stages take separate lists. Each linked function gets its
own assignments, even when its list is empty or another function uses the same index.
The compiler includes these assignments in both stage caches. The limit is 16 links
across a render descriptor and 64 assignments per function. A linked fragment keeps
the linked program when the entry-only buffer specialiser runs. Compute is unchanged.

Keep `metal-linkscope:` to see the link counts, total assignments and compile result.
The optional `metal-linkfc:` comparison still runs on the original descriptor, so
`missing` counts differences from the entry even after a successful scoped link.

Use `metal_flow=iconservicesagent` and keep `metal-flow:` for the ordered trace. This separate diagnostic is
off by default. It takes one exact process name and records up to 192 draw and dispatch events. Set
`metal_flow_skip=N` to omit the first N events (up to 100000). Sort by event number within one process.
The e number groups events by encoder. Match an output `#ID outN` with later `tN=#ID/format` inputs to follow
a texture through successive passes. IDs are texture object serials. Views can have separate IDs, bindings
do not prove sampling, and encoding order may differ from execution order. Ellipses mark truncated binding
lists. For R8Unorm or A8Unorm views, keep `metal-view:` to connect source and
view serials. A later swizzle can create another serial. These messages include up
to 64 view changes per process from device creation, even if the draw trace starts
later. No pixels are read back.

With a start token or a skipped prefix, set `metal_history=iconservicesagent`
for the same process to trace inputs across the start of a capture. Keep
`metal-before:` alongside `metal-flow:`. The first 48 input matches can name a
pre-trigger draw, compute image binding, 2D upload or texture blit. Each match
uses the exact serial in a bounded table. A later collision drops the old entry.
The table freezes at the trigger. These are candidate encoding sites only.
Other views, clear-only passes, and subsequent writes can affect the same storage.
For the first 48 encoders, the first captured draw with an RG32Float target in
slot one also reports its load and store actions and the requested clear when
present. No pixel values, shader constants or resource addresses are captured.

For an A/B test, use `metal_flow=iconservicesagent` alone, then repeat with
`metal_aux_zero=iconservicesagent` as well. Both flags must name the same process.
For passes with a colour target at zero and an RG32Float, RGBA16Float pair at one and two,
the second run changes only `DontCare` loads of that pair to transparent black clears.
Keep `metal-aux:` to check that the experiment ran. Bits 1 and 2 of `changed mask`
identify the affected targets. The first target, explicit loads and clears, and store actions
are left intact. Compare the same screen crop after each cold boot. This probes dependence
on unspecified initial contents. A bound target alone does not establish that a shader read it.

For one diagnostic boot, add `metal_color=iconservicesagent` and include `metal-color:` in `keep_words`. The
value of `metal_color` is a comma-separated list of exact process names. The plug-in logs up to 80 distinct states from the first
4096 matching draws and dispatches per process. Add `metal_color_match=custom_effect` to narrow it to program
names containing that string, or `metal_color_match=ci_` for Core Image kernels. Both diagnostics are off by default.

- `writes` and `reads` are hexadecimal attachment masks for colour writes and framebuffer fetch. `outN` names an
  attached target in either mask. `fetch` on that target is a hexadecimal mask of the internal texture slots
  used for the fetch, so `fetch=4` means slot 2. `fb` applies to the entire fragment stage. The separate
  `tN` entries are fragment or compute textures bound by the app. Dimensions and Metal format are
  followed by the channel selectors of the sampling view (`rgb1` supplies constant alpha one). `+srgb` records the
  hardware sRGB bit. Bound textures may go unused. A compute binding may be a destination. The trace does no
  pixel readback and cannot infer the colour profile of the source image.
- `half` describes the compiled fragment output. `mask` gives the Metal colour write mask, with `c` selecting
  red and green. With blending enabled, `rgb` and `a` give operation, source and destination factor in Metal's enum
  values. Thus `rgb=0:1,5` adds the source to the destination scaled by one minus source alpha.
- Separately, `metal_vertex_log=SpringBoard` includes a sanitised pipeline label and fragment name in at most
  12 `metal-vertex:` lines for descriptors lacking a vertex function. Use only for local diagnostics since these
  strings come from the application. The normal pipeline error is unchanged.

To compare tile and system memory on the same scene, leave `metal_gmem=1` and all other settings unchanged.
Boot once with `metal_fb=gmem:iconservicesagent` and once with `metal_fb=sysmem:iconservicesagent`. Each selects a
single exact process name and applies to its command buffers, including passes without a fetch. Both keep Metal
enabled. `gmem` drops the draw threshold and tuner, while retaining tile size, attachment and alignment checks.
`sysmem` disables tiling in that process. With `metal_gmem=0`, a request for `gmem` is ignored.

Look for `metal-color: this process uses` and use `metal_fps=1` to check that relevant passes actually changed
paths. Ineligible passes remain in system memory, so an unchanged image alone cannot rule out a path-specific
problem. Omit `metal_fb` for the normal policy. This comparison does not require `metal_color` tracing.

## The first generation

`components/metal/src/metal_driver.m` and `components/metal/tools/mesa/air` are the Gallium-based plug-in and its front end
of the iOS 16/26 work. That plug-in found most of what iOS 26 asks (items 1, 2 and 4 above came from it). Neither
is built for iOS 27. The glass validation tools are with them: `components/metal/tools/air/glassref.m`, `glasscase.c`.
