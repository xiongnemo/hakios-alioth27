<p align="center">
  <img src="assets/banner.jpg" alt="Arcturus Engine Banner" width="100%">
</p>

# Arcturus Engine

High-throughput userspace GPU execution engine, PM4 command stream compiler, and adaptive tile-memory scheduler targeting Qualcomm Adreno A6xx/A7xx GPUs on **hakios**.

Arcturus Engine translates high-level graphics and compute workloads directly into native Adreno PM4 Indirect Buffer streams, driving hardware submission via the kernel DRM/MSM transport (`iokit_transport.cpp` / `gpu.cpp`) without an intermediate Vulkan or OpenGL driver layer.

---

## Architecture Overview

```
  Application / CoreAnimation / UIKit Frame
                    │
        ┌───────────▼───────────┐
        │  ArcturusEngineCA.m   │  Platform plugin, surface & cache coordinator
        │  ArcturusEngine.m     │  Shader specialization & stage/fold persistence
        └───────────┬───────────┘
                    │ C ABI (arcturus_engine.h)
        ┌───────────▼───────────┐
        │   Command & Render    │  Adaptive GMEM vs sysmem planner, draw-state
        │ command.cpp/render.cpp│  groups, static state deduplication, UBWC 2D ops
        └───────────┬───────────┘
                    │ AIR → NIR → ir3
        ┌───────────▼───────────┐
        │  Compiler & Linker    │  In-process AIR/NIR frontend + Mesa ir3 backend
        │ compiler.cpp/link.cpp │  & persistent .stage / .kernel / -fold-.stage cache
        └───────────┬───────────┘
                    │ PM4 Type 4 / Type 7 streams
        ┌───────────▼───────────┐
        │   GPU / DRM Transport │  BO pooling (128 MB / 192 MB kernel kept), fence
        │  gpu.cpp / pm4.cpp    │  waiter, GPU recovery & zero-trap telemetry
        └───────────────────────┘
```

---

## Key Capabilities

### 1. Adaptive GMEM Tile & Sysmem Scheduler (`render.cpp`, `command.cpp`)
- **Dual-Mode Pass Recording**: Records light/unknown passes efficiently without CPU overhead (`peakDraws` hysteresis + draw-tier classification `tier 0..3`) and automatically promotes bandwidth-heavy sysmem passes (`>= 2000 us`) via `CommandQueue::likeVerdict` once hardware completion telemetry confirms tile wins (`13–56` GMEM tiles vs DRAM blending).
- **Zero-Redundancy Draw-State Grouping (`appendGrouped`)**: Extracts static pipeline/pass register groups once per draw signature (`STATICS`), deduplicates unchanged per-draw register packets via a thread-local `Mirror` cache (`value + gen`), and emits compact `CP_SET_DRAW_STATE` packets across binned tiles.
- **Zeroed-Free Hot Table Slabs (`piece(..., zero=false)`)**: Allocates 256-byte aligned descriptor/timestamp slices inside 256 KB write-combined slabs and skips redundant whole-table `memset` over uncached WC memory on hot draw paths and `passStart`.

### 2. In-Process Shader Compiler & Persistent Stage Cache (`compiler.cpp`, `link.cpp`, `ArcturusEngineCA.m`)
- Compiles Apple IR (`.metallib` / bitcode) through hakios's AIR-to-NIR frontend and Mesa's `ir3` backend (`tools/mesa/`), linking VS/FS varyings and register allocations natively (`render::link`).
- **Control-Byte Folding & Async Specialization**: Analyses constant-buffer control flow (`arcturus_engine_function_control_bytes`) to fold large uber-shaders (57k+ instruction words) down to compact specialized variants (~64–128 words) on dedicated `QOS_CLASS_USER_INITIATED` specialization queues with lock-free/mutex `_specFast[32]` lookup and `QOS_CLASS_USER_INTERACTIVE` window-server promotion.
- **Persistent `.stage`, `.kernel` & `-fold-.stage` Seed Cache**: Caches both graphics stages and compute kernels (`compileAir`) in memory and on disk by compiler generation and AIR/constant hash, paired with a native iOS 27 `Arcturus Shader Cache` dialog (`Start`/`Hide`) so UI transitions (Lock Screen, Home paging, Control Center glass blur, folders, app launches) start warm without runtime compilation hitches.

### 3. Memory, Surface & UBWC Management (`texture.cpp`, `gpu.cpp`, `ArcturusEngineCA.m`)
- **UBWC Compression (`fdl6_layout`)**: Compresses 2D render targets and sampled `RGBA8`/`BGRA8`/`RGBA16Float` textures via flag buffers and hardware 2D engine blits (`compress` / `freshen`).
- **BO & Surface Pooling**: Reuses freed write-combined GPU buffers (`kMaxPoolBytes = 128 MiB`, `kMaxPoolCount = 256`), caches recently bound `IOSurface` mappings (`kRecentSurfaces = 16`), and deduplicates submission BO lists in `Gpu::submit`.
- **Memoryless Target Recycling**: Keeps transient GMEM depth/stencil/color attachments pooled across frames without backing DRAM allocation unless spilled.

### 4. Hardware Validation & Fake GPU Harness (`fake_gpu.hpp`, `tools/`)
- Includes a strict cycle-independent PM4 packet/state interpreter (`fake_gpu.cpp`) verifying every register write, `LOAD_STATE6` preload, texture/sampler descriptor, `RB_MRT`/`SP_FS` linkage, and GPU hang/reset fence semantics on host builds (`x86_64` / `arm64` macOS & Linux).
- `tools/check-a6xx.py` cross-checks 1,652 Adreno A6xx register/field constants directly against Mesa's XML register definitions.

---

## Repository Layout

| Path | Description |
|---|---|
| `assets/` | Project branding & banners (`banner.jpg`, `banner.svg`) |
| `include/arcturus-engine/` | Public C ABI (`arcturus_engine.h`) and internal C++ headers (`a6xx.hpp`, `pm4.hpp`, `gpu.hpp`, `command.hpp`, `render.hpp`, `compute.hpp`, `texture.hpp`, `compiler.hpp`, `kernel.hpp`, `metallib.hpp`, `fake_gpu.hpp`) |
| `src/` | Core C++17 implementation (`render.cpp`, `command.cpp`, `compute.cpp`, `texture.cpp`, `compiler.cpp`, `link.cpp`, `metallib.cpp`, `pm4.cpp`, `gpu.cpp`, `iokit_transport.cpp`, `c_api.cpp`, `fake_gpu.cpp`) |
| `runtime/` | Apple OS compositor/graphics runtime layer (`ArcturusEngine.m`, `ArcturusEngineCA.m`, `ArcturusEngine.plist`) and runtime integration checks (`runtime/validation/`) |
| `validation/` | Host unit & regression validation suite (`render_test.cpp`, `a6xx_test.cpp`, `command_test.cpp`, `texture_test.cpp`, `ubwc_test.cpp`, etc.) plus IR/bitcode test fixtures |
| `helper/` | Rust CLI & library (`arcturus-helper`) for `.stage`/`.kernel` cache inspection, pruning, warmup status, and live log analysis |
| `tools/` | `probe.cpp` (on-device hardware bring-up & microbenchmark probe), `sweep.cpp`, `check-a6xx.py`, `ir3-kernel.cc`, Mesa `ir3` build scripts & patches |

---

## Building & Testing

### Host Unit Tests (macOS / Linux, C++17)
```sh
make test -j4        # Build and execute unit suite against FakeGpu
make check -j4       # Run unit tests + plugin integration tests (macOS)
make helper-test     # Run Rust helper unit tests (cargo test)
make helper          # Build release binary of arcturus-helper
make tsan            # Run suite under ThreadSanitizer
make asan            # Run suite under AddressSanitizer
```

With a host Mesa build (`tools/mk-mesa-host.sh`):
```sh
make test MESA=1 -j4
```

### Completion handlers

The experimental `metal_async=ArcAsync` setting moves source-library and render/compute pipeline
completion-handler requests from ArcAsync onto a worker queue. A comma-separated list names more
processes. Use `metal_async=1` for all processes or omit the option for inline delivery. The synchronous
error-returning entry points keep their original behavior. The plug-in copies mutable descriptors, source
and compile options before submission. A completed request delivers its state or error once on a worker.

Use `metal_fps` for slow main-thread calls and `metal_phases=1` for compiler timings. Moving a callback
off the calling thread can shorten that thread's stall even when compiling the source takes just as long.

### Memory pressure on alioth

Use `metal_trim=ArcCheck` to trim a single process on the A650. The experiment defaults to off.
A bare option, a list, a duplicate, 0, 1 or a different process name leaves it off.
For a service such as `backboardd`, the enabled plug-in listens for VM pressure through libdispatch.
If UIKit is present it also observes the application's memory warning and background/foreground notifications.

A warning drops idle GPU buffers, memoryless textures and the in-memory copies of compiled stages and kernels.
The active pipelines, commands and cache files survive. A background app or a process under sustained VM pressure
also stops pooling released buffers and textures until both conditions have cleared.

Check `metal-trim: armed pressure=1` and `app_observers=3` in a UIKit app. A service can have zero UIKit observers.
Look for `reason=background paused=1` and then `reason=foreground paused=0` when pressure is normal.
The line reports idle BO bytes and estimated texture storage in KiB, cache entry counts and process footprint
in KiB before and after the event. A footprint of -1 means the kernel did not provide that field.
References held by pending commands can delay an actual reduction in footprint.

### Read-only shader cache on alioth

Use `metal_cache_readonly=backboardd` for one exact process on the A650. The option defaults to off.
Look for `metal-cache: read-only enabled for backboardd`. This process can read image seeds and existing
private cache files. Its newly compiled stages, kernels and fold maps stay in memory. It skips directory
creation, mode repairs, pruning and the warmup status file. Other processes keep their own write policy.

Compare runs of the same build and seed generation. A seed hit already avoids a new file. Only misses
that would otherwise create files in the RAM filesystem can save space. Another process, a restart or
a cache trim may require another compile. Leave the option off when collecting new seeds.

### Per-process defaults on alioth

On the Adreno 650 (chip `0x06050002`) the following six options are on for
every Metal client by default. Leave them out of the boot arguments for
ordinary use, including System Check. The device still reports Apple1,
Apple2 and Common1 under its default feature profile. Applications that
require a positive `supportsFamily:` result for Apple3 still see `NO`.

Set an option to `0` to disable it, `1` for all clients or one exact executable
name to enable it only there. For example, `metal_nocopy=0 metal_nocopy_tex=SystemCheck`
disables buffer import and limits texture import to SystemCheck. A bare,
empty or repeated key disables that option.

| Option | Operation and cost |
|---|---|
| `metal_isam_ssbo` | On for the A650. Direct read-only device arguments are loaded through the texture cache. Set to 0 to keep LDIB, or to a process name for that client alone. This changes the shader cache generation. |
| `metal_apple3` | Selected Apple3 features including patch draws, depth resolves and 16 KiB of memory per threadgroup. Draws that write device buffers use sysmem. Explicit stage barriers and encoder boundaries preserve ordering. |
| `metal_archive` | Private binary archives on request. A strict miss fails pipeline creation. |
| `metal_icb_gpu` | GPU-encoded indirect commands and GPU-selected ranges. Each range selection adds a compute dispatch. The [compute and render options](#indirect-command-buffers-on-alioth) still apply. |
| `metal_xr_round` | Standalone XR textures with per-write quantization. Blending can read the destination. Each XR resolve adds a draw. With rounding off, `metal_xr` can still enable standalone XR textures separately. |
| `metal_nocopy` | Map eligible caller pages directly for buffers. |
| `metal_nocopy_tex` | Map eligible linear 2D textures directly. |

The two import options are independent. An import can fall back to a copy if
the kernel cannot wire the pages or the texture layout is unsuitable.
Look for `copied instead`, `a no-copy buffer was asked for` or
`metal-nocopy-tex: copy fallback` in the process log. With a copy, later
writes to the caller's memory and to the GPU resource are independent.

### Read-only upload trial

`metal_upload_ro=NAME` or `metal_upload_ro=1` requires buffer import on the
A650. It defaults off. A 4 KiB-aligned subpage or a partial final GPU page
uses read-only GPU mappings. Whole aligned inputs try read/write first,
then read-only on a protection failure. Blit sources can use those pages.
CPU access, addresses, shader bindings, depth/stencil plane copies and
destinations require a private copy, shared by all subsequent uses.
An earlier recorded blit submitted later reads the copy too. The original
owner is released after the last user of either allocation. This mode is
intended for uploads. After promotion, edits through the caller's original
pointer and edits to the private copy are independent. Check `metal-upload:`
for the route taken and the layout of a rejected 1080 by 2400 texture.

### Linear views used only for source blits

For one A650 process with read-only buffer uploads enabled, add
`metal_upload_view=NAME`. This trial is off by default. A linear 2D
texture over imported, read-only pages can serve as the source of a
texture-to-texture blit without making a writable mirror first. It
requires a single layer, sample and level, RGBA8 or BGRA8 (including
sRGB), usage read or unknown, 64-byte aligned offset and pitch, and all
rows within the buffer. A 992-byte IOSurface pitch is a separate path.

CPU transfers, a new view, resource ID or GPU address, shader bindings,
a destination or an in-place blit still use the buffer's writable copy.
An earlier source blit follows that copy if promotion precedes submission.

Use `metal_copy_log=NAME` on both sides of a comparison. Match `via=N`
to `seq=N` in the same process. The first use explains each
`upload-writable` copy and the plane details explain each shadow upload.
`view=deferred` and `view=source` describe opportunities, not byte savings.
Compare actual `seq` totals with the same workload and check GPU faults.

### Optional ASTC host import and copy counters on A650

`metal_host_astc=NAME` or `=1` additionally tries the caller's own pages
for single-level, shared, sample-only ASTC 4x4 LDR and sRGB textures. This
requires texture import and defaults off. The block rows must have exactly
the same pitch as an engine allocation. Only the normal GPU footprint or
its 16 KiB page rounding is accepted, at a Darwin page boundary. The
existing format, single-plane and device checks still apply. Failed imports
keep the original packed layout and copy by block rows. A 1080 by 2400
image has 4320 bytes per block row. Its page padding cannot supply the
native 5120-byte pitch. Look for `metal-astc: mapped` or the reason in
`metal-nocopy-tex: fallback`. No change to the file layout or watermark.

The A650 misreads tight 4320-byte ASTC rows. The guarded negative
control `metal_astc_tight=astc_probe` remains probe-only. The compositor
cannot opt into this pitch.

The separate `metal_astc_repack=astc_probe` experiment uses two raw 2D
copies into ordinary 5120-byte rows. A single submission covers even
and odd rows, waits for completion, and preserves the snapshot semantics
of the CPU fallback. It accepts a single-sample, one-level, shared,
sample-only 1080 by 2400 ASTC 4x4 LDR image in a 16 KiB-aligned
2,605,056-byte allocation. It defaults off. A global 1, `gpu_cached=1`,
`metal_host_astc=0`, `metal_nocopy_tex=0` and the tight trial veto it.

Include `ASTC_PROBE=1` in the small RAM image and select
`gpu=1 metal=1 metal_procs=astc_probe metal_astc_repack=astc_probe gpu_smmu_watch=1`.
Execute `/hakios/bin/astc_probe repack` once.
Require two `metal-astc: path=gpu` rows with `blits=2`, then `raw_bad=0 bad=0`,
exit 0 and clean SMMU checks through shutdown. CPU fallback invalidates
the trial. Stop on a fault, timeout, STOP line or mismatch.
Only after this probe, compare `metal_astc_repack=backboardd` with the
unchanged CPU route. Each `metal-astc: path=` line includes the reason,
payload, pitches, sequence and elapsed microseconds including any queue
wait. The GPU still moves the payload. Compare end-to-end costs and
verify image quality before considering any change to the default.

`metal_copy_log=NAME` or `=1` logs sizes of individual buffer promotions,
fallback uploads and CPU surface shadows. It defaults off. Use short runs
and check for gaps in the per-process sequence. The texture uploads count
payload bytes requested, excluding final page padding. Shadow baselines
include row padding. A diff write counts just the changed bytes. A YCbCr
conversion and its upload are separate operations. No pixel data or
pointers are included. This trace measures neither GPU cache maintenance
nor the kernel's own IOSurface snapshots. Use `surf_snapshot=1` to count
the latter and `=2` to also reuse a still-current creation image. At GPU
shutdown `surf-snap:` prints cumulative counts and byte totals by reason.
The first-reuse bytes are avoided copies. The writer count is a deferral.

### Negative base vertices and dynamic vertex strides on alioth

An indexed draw takes a negative `baseVertex` (Apple3), and a vertex buffer layout whose stride is
`MTLBufferLayoutStrideDynamic` gets it from the encoder's `attributeStride:` calls (Apple4, iOS 17). Both are on for
every process of the A650. `metal_signed_base=0` and `metal_vertex_stride=0` turn them off, `=NAME` leaves one to that
process alone.

### Indirect command buffers on alioth

The A650 enables both compute and render indirect command buffers (ICBs).
`metal_icb_compute=0` and `metal_icb_render=0` disable dispatches and draws
separately. `metal_icb_gpu=0` leaves CPU recording and fixed ranges available.
Request shared storage with options zero and set `supportIndirectCommandBuffers`
on the pipeline. Each buffer holds up to 4096 slots. Use one recording method
per buffer.

- **CPU recording.** Record dispatches by threadgroup or thread, or record
  ordinary and indexed draws. Pipeline and buffer inheritance are independent.
  For a fixed range the encoder snapshots the commands at
  `executeCommandsInBuffer:withRange:`. It skips holes and commands with zero
  vertices, instances or threads. Invalid commands fail the range.
- **GPU recording.** Inherit the pipeline and choose one command type per
  buffer. Supported commands are triangle draws, indexed triangle draws and
  dispatches with one thread per threadgroup. The GPU supplies scalar arguments.
  The driver validates the index stream and per-slot buffer bindings on the CPU.
  Blit reset clears selected records in GPU order. Blit copy, patch commands,
  ray tracing and dynamic attribute strides remain unsupported in an ICB.

For either recording method, a GPU-selected range uses a compute pass to
read the start and count at execution time. Non-uniform thread grids require
a fixed range. After an earlier draw, resuming the render pass requires a
single stored and reloadable colour target with one sample, without depth,
stencil, visibility queries, resolves or parallel encoding.

### Compile timings

On A650, use `metal_phases=counts` instead for a private cold/warm comparison.
The `seed-stat:` records omit shader names. Each process reports its device
start time, cumulative timed compiler hits, compiles, cold microseconds,
refusals and invalid records. The first successful drawing completion adds
its fence and submit and completion uptime in microseconds. Copies and
compute-only buffers do not count. Hits include memory and local caches.
The completion timestamp precedes any wait for the physical display.
Leave instrumentation off for throughput measurements.

Use `metal_phases=1` in the boot arguments for a local diagnostic run. Each `compile phases:` line
reports one graphics stage or compute kernel, including cached and refused requests. The iOS plug-in also
reports `pipeline: render` and `pipeline: compute` from entry through the compiler call. On the host, run
`ARCTURUS_ENGINE_PHASES=1 out/host-mesa-a650/tests compiler_links_the_two_programs` after the Mesa build.
Timing is off by default.

All durations are monotonic wall-clock milliseconds. Concurrent requests overlap. For specialisations, compare
`air_ms` (AIR to NIR), `kept_lock_ms` (acquiring the translation table lock), `kept_wait_ms` (waiting for a
worker translating the same module, including reacquiring the lock), and `copy_ms` (cloning NIR). The first
worker publishes the immutable shader before cloning it. Its copy counts in both `copies` and `copy_ms`.
The remaining passes report `fold_ms`, `lower_ms`, `finalize_ms` (ir3_finalize_nir), `post_ms` (framebuffer
lowering and ir3_nir_post_finalize), `ir3_ms` (ir3_compile_shader_nir) and `asm_ms` (assembly).
`other_ms` includes cache I/O, waiting for an identical request, metadata and result packing. A retry without
a preamble increases `attempts` and contributes to the same totals. Cache hits have zero attempts.

### Multisampling on alioth

Chip 0x06050002 advertises support for up to four samples per pixel.
One- and two-sample requests still allocate one and two samples respectively.
Use `metal_max_samples=2` to restore the two-sample cap. Other chips retain
a two-sample cap unless `metal_max_samples=4` is supplied. The existing
local test file `/private/var/tmp/hakios-max-samples` takes precedence
when it holds a valid 2 or 4. The device picks its limit once, before any
texture planning or allocation. With `metal_fps` the `msaa: maximum`
line reports the cap. Verify the multisample resolve, stencil, depth,
tile reload and sample-position cases together.

### A process's pictures, step by step

`metal_shots=PROCESS` keeps colour attachment 0 as each render pass of that process left it, one file a pass beside its
shader cache (`shot-CB-ENCODER-N.bin`), for `init/to_bench.c` to hand to the host. `metal_shots_cb=FROM[-TO]` takes the
command buffers of those numbers draw by draw instead: the bound buffers' bytes, the fragment textures and samplers, and
every colour attachment after each draw. A copy after a draw ends the pass, so keep the process out of tiles beside it:
`metal_fb=sysmem:PROCESS`. RenderBox's own words for each display list it is
handed go into `list-N.txt` beside them. Off without the boot-arg; the files hold the process's own pictures and stay local.

### Icon rendering diagnostics

On alioth, `metal_compat=iconservicesagent:0x00` records the unmodified
compiler settings and the first matching fragment program. Only that
process and chip 0x06050002 accept the option. Supply one or two hex digits.
Duplicate keys, invalid bytes and process lists leave the diagnostic off.

| Bit | Change for this process |
| --- | --- |
| 01 | Disable early preambles |
| 02 | Disable the ir3 preamble pass |
| 04 | Disable mediump lowering to fp16. Explicit half operations remain |
| 08 | Disable UBO promotion |
| 10 | Add ir3 instruction synchronisation after dependency producers |
| 20 | Keep local arrays in scratch, skipping splitting and promotion |
| 40 | Force the s2en texture addressing path |
| 80 | Expand ir3 repeat instructions where supported |

Compare the same build and input with and without each group of bits.
Require `metal-compat:` with `applied=1` and a matching fragment line.
Check that the process ran on the GPU and drew the complete scene. The
raw ir3 flags exclude bit 20's front-end choice. For all eight options
the expected ir3 value in Mesa 25.0.7 is `0xaa700`. Each nonzero mask
changes the stage, compute and fold cache generation. Omit the option
to return to normal operation.

### Small local arrays

The alioth chip (0x06050002) splits eligible arrays by default. Use
`metal_split_locals=0` to disable the transformation or
`metal_split_locals=SystemCheck` to restrict it to a single process.
A comma-separated list selects several. Other chips retain their original
default. The kernel chip ID selects the mode before the window server
prunes the cache or starts its warmup. On a host build, set `ARCTURUS_ENGINE_SPLIT_LOCALS=1`. The existing
`ARCTURUS_ENGINE_KEEP_SCRATCH` override takes precedence.

An entry function with more than 256 bytes of fixed allocations can give ir3 its
small arrays separately. Only arrays of up to 256 bytes with aligned 32-bit accesses
qualify. Pointer merges, escapes and volatile accesses keep the array in scratch.
Shaders with split arrays also simplify 32-bit scalar arithmetic before common
subexpression elimination. A contiguous low-bit mask lets the compiler reduce
a constant addend modulo a power of two. A single low bit multiplied by a
constant can select that constant or zero. A circular index initialized with
`x % n` needs only one conditional subtraction after each increment if the
compiler proves that every step around the loop is at most `n`.
The two modes have separate cache generations within one build. Compare the
`metal.perf.arrays` GPU time and pixel checks in System Check with the same image and
sample count. Also run `metal.local.arrays` for the compute path.

### Target Device Build (iOS / arm64e for hakios)
From the parent kernel workspace (`hakios-gpu`):
```sh
bash ./darwin/userland/arcturus.sh
```
Or standalone with an iOS SDK:
```sh
make ios SDK=/path/to/iPhoneOS16.5.sdk IOS_ARCH=arm64e
```

---

## License & Attribution

Licensed under the **MIT License** (see [LICENSE](LICENSE) and [NOTICE](NOTICE)).  
Hardware register definitions and PM4 encoding conventions are cross-referenced against [Mesa Freedreno](https://gitlab.freedesktop.org/mesa/mesa) (MIT).

### Release checks for Alioth graphics candidates

Keep the scanout regression checks separate from the pending merge and
rename experiments. The button and rename checks require an engine and ArcFetch
built with the six-case merge experiment.

| Candidate | Runs and required observations |
| --- | --- |
| `fb_ubwc` | Use SWX/SWQ for the linear and manual baselines. Repeat with `fb_ubwc=0` versus `fb_ubwc=2` on matching images. Require four slots, verified 120 Hz, engine and loader v1, increasing verified latches, two correct screenshots of different frames and `exit restored=1 latched=N error=0` with N positive. Test a mismatched engine and loader separately, three slots, 60 Hz and HWC. Automatic selection must stay linear in each negative control. Require owner approval of live motion and colour. |
| `metal_merge` | On FILL24 repeat `--merge-check` with the option disabled, on its own and with forced GMEM. Require 6/6 for each, zero bad pixels and bytes on every plane, zero joins for hazards and 19 joins for the independent buttons when enabled. Verify the first frame of `feeds` separately. With forced GMEM prove one join in each of six buffers before accepting six instead of the usual five. For gestures compare MGC with only `metal_merge=backboardd` added. Require joins in the measured heavy frames. |
| `metal_merge_stamp` | Only with A650 merge. Use the driver’s page sets at import. Set to 0 for the per-pair control on the same binaries. Require actual joins and renames, the same pixel checks, no budget refusals and at most 300 µs of first comparisons per reached submission. |
| `metal_merge_rename` | Only consider it after merge qualifies. In the same suite require 19 joins on private clear-and-reuse, zero for ordinary reuse, zero wrong bytes including the last image read in a later buffer. Reject shared or aliased storage and fall back at the 32-slot pool limit. Compare merge alone against MGM with `metal_merge_rename=backboardd` added. Require actual renames in the measured frames. Disabling merge must also disable renaming. |

Use A/B/B/A with identical binaries, cache, clocks, display mode and eight
bottom-bar gestures. Freeze the other options, including VSync. For each
ordering, compare backboardd GPU jobs of at least 28,000 words inside the
gesture marks. Require the median to fall by at least 10% for scanout or
5% for each merge step, beyond the difference between controls. Require
no increase in p95 or the share of display intervals over 12 ms during
motion. A missing counter or incomplete trace leaves the result open.
Run the same System Check suite on both sides with no new failures or
skips. Abort on any new hang, GPU fault, decoder error or incorrect image.

### Alioth compressed scanout

The K40 loader now supplies `fb_ubwc=2` when omitted, except for HWC.
Use `fb_ubwc=0` to keep linear scanout. Older loaders that omit the
option still get linear scanout.
The original manual trial `fb_ubwc=1` still works at 60 Hz and requires a
matching set of images. For automatic selection rebuild the loader, kernel
and arm64e engine with Mesa. The loader reports the screenshot ABI under
`/chosen/hakios,ubwc-shot` only for a matching live mailbox on another core.

The kernel requires a verified 120 Hz transition, four direct native slots,
`fb_swap_guard=2`, a matching decoder and no HWC, recording or diff.
The engine checks the actual A650 layout and requests v1 on backboardd's
GPU connection before its first display allocation. Each compressed slot
requires the registered task. If allocation wins the race, that boot stays
linear. `fb-ubwc: linear reason=` reports the refusal. Look for
`fb-ubwc: armed slots=4 v=1 engine=1 loader=1 verified=120`, a ready
screenshot worker and increasing verified latches before measuring.
CPU access to compressed pixels is refused. Screenshots require a fenced
GPU decode.

### Command buffer times

With `metal_fps`, command buffers record the A6xx 19.2 MHz counter before
encoding work runs and after the final wait for idle. Pass and draw profiling
use separate slots. The queue maps the counter interval onto host uptime
using its own successful fence observations. The absolute offset depends on
host wakeup latency. A buffer that finished during submit can have a zero
length interval after clamping to the host bounds.

Without a valid counter pair the GPU properties report ordered host bounds.
The unadjusted submit and fence observations remain available from
`arcturus_engine_cb_host_times`. Failed or unfinished buffers expose no
timings. Check `metal.status`, `metal.gputime` and the counter diagnostic
before comparing GPU workloads. These timings do not measure panel refresh.

### Slow GPU passes

The iOS pass log is off by default. To compare repeated 11-draw compositor passes, add these boot arguments.

```text
metal_passlog=backboardd metal_passlog_size=832x1856 metal_passlog_draws=11 metal_passlog_ms=4 metal_passlog_n=16
```

`metal_passlog` selects exact process names separated by commas. Omit the size and draw filters to see all
pass types. The minimum duration is 15 ms by default and 0 includes every valid interval.
`metal_passlog_after=100` starts recording 100 seconds after the process first creates a command buffer.
Each process writes at most `metal_passlog_n` matching passes (default 16, range 0–32). Use `metal_fps`
for additional summaries if needed. Leave `metal_fps=draws` off to avoid its per-draw waits.

Use one line per heavy command buffer to see how much work falls outside its longest pass.

```text
metal_passlog=backboardd metal_passlog_summary=1 metal_passlog_after=150 metal_passlog_ms=6 metal_passlog_n=160
```

Summary mode takes no size, draw-count or specialization filter. Its duration threshold applies to the
whole stream. The line limit is 384. Each `joblog:` line carries `f`, `cb`, the recorded pass count `n`,
the `sum` of the pass durations and the remaining `gaps` in 19.2 MHz ticks. The three longest passes
appear in descending order as `p=index@offset+duration/route/WxH/draws/fetches/tiles`. Offsets are
relative to `cb` start. Routes are G (GMEM), H (sysmem by low draw history), S (other sysmem), B (copy),
C (clear), K (dispatch). `first` identifies the first draw of the longest pass when recorded. Its
name alone cannot identify the most expensive draw. Exclude `incomplete` lines from comparisons.
`gpu_log=1 gpu_log_owner=1 gpu_log_hz=1` add the per-fence kernel evidence.

These settings bring the A650 close to the same phone's own driver, compared layer by layer and
command by command (2026-12-30). A full 1080×2400 layer in tiles took 462 µs plain, 478 with a new program
at every draw and 559 with a framebuffer fetch. It now takes 163, 163 and 182.

| Setting | Default on the A650 | What the default does | The old way |
|---|---|---|---|
| `metal_tile_nowait` | on | A fetch in tiles gets `CACHE_INVALIDATE` alone. A wait for idle before a tile's first draw left the fragment stage running one wave at a time for the rest of the tile | `=0` |
| `metal_tile_quiet` | on | A pass that fetches has no cache invalidate at each tile's start; the first fetch has its own. The plain layers straight behind the event ran at a third of their speed: 11 full layers with one fetch in the middle took 5.83 ms, 4.60 without it | `=0` |
| `metal_fs_wave=N` | 256 in every process | Run fragment stages of at most 256 32-bit words in waves of 64. Longer stages keep the compiler's choice. Short stages in waves of 128 slowed down after an ordered fetch | `=0` |
| `metal_frag_coord` | on | A stage that reads only its position's x and y asks for no barycentric with them | `=0` |
| `metal_mrt_count` | on | The output count stops at the last target a draw writes. Counting every output a stage declares made a layer of a three-output stage into one target take 392 µs instead of 161 | `=0` |
| `metal_gmem_off` | 512 in every process | The window server puts only its fetching draws in raster order | `=640` in the window server |
| `metal_sync_prog` | 1024 in the window server, 1 elsewhere | The window server waits for idle only next to a program of more than 1024 words. Other processes wait at every program change, which cured a game's GPU hang | `=1` |

`metal_tile_nowait`, `metal_tile_quiet`, `metal_frag_coord` and `metal_mrt_count` also take the name of one process.

`metal_fs_wave` takes a number for all A650 clients. Use `0` for the compiled width,
`1` to narrow only framebuffer-fetch stages, `2` for the other fragment stages,
`3` for both or a larger N for stages of at most N words. The setting leaves stages
already compiled for 64 unchanged. ArcFetch can override the boot value with `ARC_ARGS`.

`metal_merge=backboardd` is off by default. CoreAnimation draws the screen in several passes a
frame with small blurs between them, and the uncompressed 1080×2400 surface takes about 1 ms to
load and store each time. With this setting a pass in tiles stays open while passes that do not
touch the same memory are recorded, and the next pass into the same attachments joins it. The
passes between run first. One that reads or draws what the open pass draws, or draws what it
read, ends it, and so does a copy, a dispatch, a clear, a device buffer write or the commit.
For a native BGRA8 Load/Store target with a half-float second attachment, the A650
automatic policy keeps the tiled recording available even after a light history. It
can choose tiles when at least ten draws, including five framebuffer reads, precede
an independent half-float producer up to 448×448. The tile cap still applies.
Normally a producer overwriting even a single earlier texture, vertex or index
allocation stays after that reader. No source is copied to make a merge possible.

`metal-merge: q=` reports candidate boundaries, routes, promotions, joins and refusal
counts per command buffer. The first 1,024 submissions of at least 28,000 words
have their own log quota, including buffers with zero recognised boundaries.
`side` counts the first reason at each refusal. Its breakdown is `shader`
(device buffers), `query`, `indirect`, `patch`, `image`, `missing`, `binding`
(disjointness unproven) and `unknown`. The legacy `ssbo` count overlaps
`shader`. `reached` counts candidate rewrites considered for renaming,
while `rename` counts the versions actually moved. `isolated` counts
successful binding checks using the protected scanout's state-only CPU
mapping. The same draw can be checked both at resume and during recording.
The cumulative joined count also appears as it crosses powers of two.

The merge check compares whole allocations on one connection. Equal handles,
equal surface IDs, unknown or overlapping GPU ranges and CPU overlaps fail.
For ordinary imports a different virtual address alone cannot prove separation.
The GPU client checks both wired page sets. Only a complete, positive reply
permits the pair. This includes linear targets with host constants and
separately imported intermediate surfaces. Older kernels, incomplete descriptors
and comparison limits keep the passes separate. The comparison has a 500 µs
budget and admits up to 2,048 page fragments per side. The GPU extent can
include padding that repeats the last page. For merge only, compare the CPU
mapping length reported by IOKit, then require the page proof. An invalid
mapping length fails closed.

On A650, with merge enabled, the engine requests a stamp in the existing
GET_IOVA call. Set `metal_merge_stamp=0` to disable it. Each connection
assigns increasing serials to live kernel mappings. Each page accumulates
two bits per serial until its reference count goes to zero. The later
mapping sees a union of all bits already present across its pages. If
either bit of the earlier mapping is absent, the two cannot share a page.
Any ambiguity falls through to the full pair test. No physical page
numbers cross the interface. The book grows on demand to at most 4096
banks of 2 KiB per participating connection. Closing a handle retires
its references. Returning a mapped allocation to the engine pool keeps
its stamp until the underlying handle closes. Changing the contents of
an arena does not change its backing. An IOSurface ID or user address on
its own never authorizes reuse.

Each command buffer may issue 192 fresh comparisons. A GPU connection
remembers up to 16,384 definitive pairs until either BO dies, including
when its handle goes back to a pool. Failures stay local. A hit needs no
budget, even after 192 calls. The log counts `proved`, `unproved` and
`alias` decisions separately from `calls`, `cached` hits (including
`stamped`), `budget` refusals and `page_ns` spent inside fresh transport
calls. `proof_ns` times the first decisions including fallback. The
kernel's `map_fence` line counts stamp work on import and close since
this connection's last submission when it reaches 50 µs, with occasional
samples below that. This includes concurrent encoders. A `dropBudget` or
`dropBinding` retired an unsafe rename candidate. `noSource` and
`noSamples` explain `untracked` refusals.

Keep `metal-merge:` for the first 24 `bind=` refusals of **each** submission
even outside the summary quota. Read `site` (recording or resume), `end`
(screen, producer or other), zero-based draw, `slot` (`vb/fb` buffers,
`vt/ft` textures, index, indirect or attachment), `why` and `vs=cN`.
Each side gives its kind, protected scanout bit and whole GPU base in hex
plus length in decimal bytes. Only the matching kernel distinguishes linear
scanout from other surfaces. No CPU address, physical page, application name
or payload is included in a binding detail. Keep these diagnostics local.

`n` counts transitions from the native multi-attachment button target to
a small half-float producer. A zero count says nothing about command size.
`raw` counts a conflicting reader found while deciding whether to park
or keep a pass parked. Either shader stage's texture and buffer bindings
and the index buffer are checked against **every** earlier colour target.
A conservative alias rejection also counts. A single draw can bind several
conflicting resources and only the first conflict counts for that check.

For a backdrop read, follow `frP:` records **within one submission**.
Bit P of `src` identifies the most recent colour-zero producer P for a
bound texture. A smaller target binding the preceding full-size result,
followed by connected blur and downsample draws, is consistent with a
backdrop filter. These labels and bindings do not establish actual shader
loads. Preserve that dependency. Moving a real reader ahead of its writer
would sample an old image even with fresh output storage. A sequence of
independent cleared masks whose composites all sample a separate common
background is a different case. Check each producer's inputs and all of
the consumer's attachments before considering it for reordering.

Run `ArcFetch --merge-check --args metal_merge=0` and repeat with
`metal_merge=ArcFetch`. In addition to the three ordering checks this compares every
pixel of twenty button composites and their producers. Require 19 joins with
distinct sources when enabled, zero for a reused Load source and zero when disabled.
Check each of the six command buffers independently. With merging on, `feeds`
expects 0/1/1/1/1/1 on automatic routing and 1/1/1/1/1/1 with
`metal_fb=gmem:ArcFetch`. The other two orders and all disabled runs expect
zero on every frame. A missing counter or ignored force request fails the run.

An additional A650 trial requires both `metal_merge=backboardd` and
`metal_merge_rename=backboardd`. Both are off by default. Only a private,
single-level, single-sample RGBA16Float mask up to 448×448 with a full
Clear and Store and a single direct producer draw can qualify. The driver
first relinquishes the CPU mapping. Views, heap textures, external storage,
another owner or any unaccounted read prevent relocation. When the next
full clear overwrites this mask, the previous producer and its delayed
sampler descriptors can use a private allocation instead. The last version
remains at the application's original GPU address. A queue keeps at most
32 such allocations of at most 2 MiB each. A refusal ends the merge.

A bound higher attachment can stay in place if the only effective write
is to c0. Additional clears, resolves, fetches, writes, subresources and
unproved dependencies veto the move. The `idleAux` count is the number of
such candidates reaching relocation. `multi` counts previous producers with
multiple draws. Other nonzero fields explain rejected candidates by shape,
ownership, usage, mapping, program or dependency. A `pre_` field is a
shape rejection before the rename check. The named rename test also runs
`buttons-idle-aux` and requires all 19 joins and every sentinel byte intact.

For the additional test run
`ArcFetch --merge-check --args metal_merge=ArcFetch+metal_merge_rename=ArcFetch`.
Require `PASS merge cases=6/6` and 19 joins for `buttons-rename`, including
verification of the last version from another command buffer. Check the
`metal-merge: q=` line for actual renames and refusal counts.

For a separate A650 experiment, add `metal_gmem_heavy=backboardd` to a second run. This is off
by default. Keep automatic GMEM and its default draw threshold. Explicit GMEM draw, cycle or
policy overrides disable this comparison. A single-sample 828×1792 pass that would otherwise
stay in sysmem solely because recent passes were light records both paths until the pass closes.
Only a pass of at least 60 draws with half or more reading the framebuffer may switch to tiles.
All eligibility checks still apply. The extra recording costs CPU time even on a prediction
that turns out to be right, so compare both submission gaps and GPU time with the same workload.
Look for `gmem-heavy: startup active=1` and one `gmem-heavy: completed` per changed pass. A
startup message alone gives no evidence of a route change.

#### A650 compositor options

| Option | Default | Effect |
| --- | --- | --- |
| `metal_cover` | `backboardd` | Prove overwrites and remove covered work |
| `metal_cover_part` | on with cover | Drop a draw fully hidden by a later rectangle, even if the rectangle covers only part of the pass |
| `metal_gmem_native` | `backboardd` | Reconsider full-screen passes with a light draw history |
| `metal_gmem_split` | off | Try a colour-zero tail on a 44-tile pass in backboardd |
| `metal_gmem_split30` | off | Try the 30-tile variant in backboardd with native routing |

Use `metal_cover=0 metal_gmem_native=0 metal_fs_wave=0` to restore the
previous defaults. Omit both split options for the control run.
To keep full-pass cover alone, use `metal_cover_part=0`. Part cannot
activate cover. Look for `frP: cover startup active=1 part=1` and
`metal-fs-wave: 256` to verify the defaults.

For cover and native routing individually use `=0` to disable, `=NAME`
to replace the default client with one exact executable name or `=1`
for all clients on A650. Bare, empty and duplicate keys disable that
option. ArcFetch can override cover and part independently via `ARC_ARGS`.
Cover checks can read shared geometry at commit and add CPU work. Games
with dynamic buffers need separate pixel and timing checks.

An explicit `metal_gmem_off` (even `=512`), `metal_gmem_cycle` or
`metal_gmem_draws` disables native routing and splitting. Both require
automatic GMEM selection. The older `metal_gmem_heavy=backboardd`
overrides implicit native routing and excludes splitting. Explicitly
requesting both screen routes disables both. Active `metal_merge`
prevents splitting. Specify at most one of `metal_gmem_grid`,
`metal_gmem_single`, `metal_gmem_scroll`, `metal_gmem_split` and
`metal_gmem_split30`. Setting `metal_gmem_native=0` still allows the 44-tile trial on
passes that already use GMEM. Cover works independently.

Native routing requires a 1080×2400 or padded 1088×2432 BGRA8Unorm colour
target at level and slice zero, one sample, no depth, stencil or primary
resolve. A deep stack of layers can qualify before the usual 60-draw and
fetch checks.
Expect `gmem-heavy: startup active=1` with `native=1`. Only `completed` with `1080x2400`
identifies an actual change. Timed passes already using GMEM, small passes, and ineligible
passes cannot establish a gain. Compare at the same clock with the same gesture and seed.

For a separate, off-by-default A650 trial add `metal_gmem_grid=backboardd`.
Keep the native routing option the same on both runs. A full 1080×2400
single-sample BGRA8 GMEM pass of at least 60 draws with at least half fetching
can use 4×10 bins of 288×240 in place of 2×22 bins of 576×112. This is decided
after clipping, attachment sharing and the choice between GMEM and sysmem.
It requires a complete list of writable private fetch table entries and room
for the new bin in each live attachment. It leaves the load and store masks,
ordering, pixel math and visibility policy intact. More columns can change
which bins a primitive reaches, so fewer bins alone do not establish a gain.

Look for `gmem-grid: startup active=1`, then `gmem-grid: completed` for an
actual change. With `metal_frame_map=backboardd` the selected timing windows
include fence numbers for comparison with `frP:` and `tl: q`. The `changed` flag
in `frP:` still refers to the native or heavy route. Check the tile count
and completed fence separately. Reject a run with wrong pixels, faults,
missing frames or a failed return to the boot display mode.

A separate A650 trial uses `metal_gmem_scroll=backboardd` on a native
1080×2400 single-sample BGRA8 pass of at least 60 draws. Leave
`metal_gmem_grid` absent. Giving both disables both. Keep the native
routing and flip policy unchanged across the comparison. At close, an
eligible full-screen GMEM pass with 2×15 bins of 576×160 can run in
3×10 bins of 384×240. Both layouts use 30 bins. The trial keeps the strip
layout if the sum of viewport/scissor rectangles counted per bin would
increase. These are upper bounds before visibility culling. All active
attachments must fit and every framebuffer fetch must have a private
descriptor that can take the new pitch. Load/store, ordering and shading
stay unchanged.

Check for `gmem-scroll: startup active=1`. For a matching fence,
`gmem-scroll: completed` reports changed passes, rejections due to extra
crossings and `clip_bins` for the changed passes in the original and
new layouts. Compare only with a matched `frP:` entry and its fence
time. A count of 30 bins by itself says nothing about which shape ran.
The trial is off by default.

On A650 the compositor uses `metal_cover` by default. It uses
immutable inline vertex data to estimate the clipped area of six-vertex
rectangles. When a single-sample rectangle overwrites every pixel of
colour zero, earlier side-effect-free draws in that pass can be omitted
along with the tile load. Unknown inputs keep the scissor estimate.
For mutable geometry the queue checks the vertices, transform and any
first six indices at submission. GPU-written or unreadable inputs cannot
prove an overwrite. After removing the complete draw prefix, an intact
full-size single-sample GMEM plan can also skip the colour-zero load in
each tile. This keeps predicates, register writes, waits, other attachments
and stores. Partial tiles crossing the last row, narrowed attachment plans,
resolves and continued passes retain their loads.

In `frP: cover late`, `dropped` counts draws and `loads` counts load events
replaced at submission, including conditional ones. These counts do not
measure bus traffic. A first draw can save loads on its own. Use
`metal_frame_map=backboardd` with a timing window to see `known`, `full`,
`dead` and the resulting colour-zero `load` bit in each pass. The `gm`
masks retain the other attachments and `ls` records the requested actions.
See `runtime/validation/arc-fetch/rc.cover` for the isolated pixel check.

The A650 trial `metal_gmem_prefix=backboardd` is off by default.
It needs the ordered policy, `metal_gmem_off=640`, optionally with NoStatics.
For ArcFetch use `metal_gmem_prefix=ArcFetch metal_gmem_off=640`.
A single-sample GMEM pass runs its leading ordinary draws without
per-overlap flushing. Before its first framebuffer reader, an invalidate
and a wait cover those earlier writes even with program waits disabled.
That reader and all later draws retain raster ordering. A pass starting
with a reader, a sysmem recording, and MSAA keep their previous commands.
This switch does not alter the program-switch or tile-load waits.
The first command buffer logs `frP: order startup`. In a sampled frame
map, `frP: order` reports the prefix and ordered draw counts and whether
the pass needed a transition. These count encoded draws before binning.

GMEM reserves space from recent attachment history. Every actual colour
write and framebuffer fetch takes priority over the prediction, including
a read and write to the same slot. A first use outside that plan ends
the current piece before the draw and starts a full plan. A colour written
or cleared earlier survives this internal boundary even if its final
store is DontCare. Bit 31 of `metal_gmem_off` is now redundant.

For a separate A650 trial use `metal_gmem_split=backboardd` (off by
default). Leave automatic GMEM, normal draw thresholds and static groups
at their shipping settings. Keep `metal_gmem_native=backboardd` identical
in both arms when testing promotion from a light history. Omit
`metal_merge` and other layout trials. Split and merge both require exclusive
control of the open pass. The engine gives merge precedence. ArcFetch rejects
an explicit conflicting `--split-check` request before the first arm. Use
`metal_gmem_split=ArcFetch+metal_merge=0` in `--args` to test the split.

A native BGRA8 Load/Store pass must still have its original 44-tile grid,
at least 96 draws, auxiliary writes and a fetch in the first 16 draws
and at least 40 draws left for colour zero alone. The recorder marks
a possible cut after the last auxiliary draw. It checks the entire pass
before issuing either half. A later auxiliary use keeps one grid. The
queue tracks the cut by attachment kind, ordinal and draw tier. After a
change three matching passes must agree. A new kind can use its first
verified cut. Each half clips transfers to its own aligned draw area.
The first stores all written colours even with DontCare. The second
reloads colour zero and retains the pitch used by its fetch descriptors.

Use `metal_frame_map=backboardd` in a cost window. Look for
`frP: split startup active=1` then `frP: split` with `why=split last=8
cut=9 tiles=44+10 gm=1/3+1/1` on a full-screen 114-draw pass. Draw
indices start at zero. The parent pass reports combined time and tiles.
Compare the whole cost including stores and binning. A zero cut means
the original grid ran. The split is vetoed for unproven bindings,
untrimmed outputs, depth/stencil, clears, resolves, multisampling,
visibility queries, device writes and partial or ambiguous layouts.

For the two-colour variant set `metal_gmem_split30=backboardd` alone.
Keep native routing active. The same cut checks apply to 30 tiles (576×160)
with BGRA8 and RGBA16F, at least 96 draws and at least 80 fetching draws.
A bound R32F third target must have no tile allocation and no draw using it.
This variant uses the same bounded physical page checks as merge, even
though merge stays off. A 114-draw hit replays 9 draws in 30 tiles and
105 in 10. It preserves the colour-zero pitch and adds a store and reload.
Measure both sections together. With `metal_pass_time` in a cost window,
retain `frP:` as well as `pT:`. Check `frP: split30 startup active=1`
and a matching fence with `why=split last=8 cut=9 tiles=30+10`.
Detailed multi-pass samples also emit `frP: dep` with the same local
colour-zero producer indices as the frame map. These links describe
bindings only and cannot rule out aliased resources.

The A650 compositor trial `metal_gmem_single=backboardd` is off by
default. Use the automatic GMEM policy. The native policy can be on in
both arms. Omit other layout trials. The trial keeps a system-memory
recording of short native BGRA8 passes with a single read of colour zero.
It can select that recording only for 8 to 11 draws with one fetching
draw, at most 128 words per fragment program, single sampling, Load and
Store, full render area and a final ten-tile plan. A second fetch, another
active attachment or an unsafe binding vetoes the change. The existing
system-memory feedback ordering, compression and image ownership stay
intact. The control may already choose system memory.

With `metal_frame_map=backboardd` and a cost window, look for
`frP: single q=… p=… from=10 changed=1!` with `t=0 route=S` for that pass.
The optional `frP: rt` line records the first output's UBWC, IOSurface and
host flags, the number of draws with a half colour output and a hex mask
of the eligible prefix. The `frP: plain` masks describe input bindings.
Use `tools/pass-preview.py --action return --require single` on a control
trace before running a pair. A possible match still depends on actual
bindings. Compare matched passes, CPU encoding time and the whole frame.

Use the same `metal_frame_map=backboardd` windows in both runs. Each
window reserves a sample for a native BGRA8 first pass with 30 tiles
and at least 60 draws including some feedback below half the draw count.
Short native Load/Store passes have separate samples for 5 draws with
no fetch and 8 or 11 draws with one fetch. An earlier system-memory
sample cannot spend these slots. A pass redirected from ten tiles by
the single-fetch policy still qualifies.
Match `frP: plain` to the original `frP:` by fence and pass index. In each hex
mask bit zero is draw zero, through bit 15 at most. The `normal=0` field
keeps older readers compatible. `fetch` and `blend`
indicate framebuffer reads and fixed-function blending. `tex` indicates
a sampled fragment texture binding, with `ubwc`, `surf` and `native`
showing compressed, IOSurface and 1080×2400 bindings. `clip` means the
clip bounds span the target. Geometry and shader control flow determine
actual coverage and sampling. `first` lists a source ordinal, size, format,
and masks for this source and any other sources. The ordinal is the first
pass index plus one using the same first fragment input (buffer, offset,
size and format), or zero for none. Compare only within a fence. This
does not detect a second import or prove that pixel contents are unchanged.

Each `passlog:` line identifies the submitted fence `f` used by the kernel's `tl: Q` and `tl: q` records.
`cb` brackets the command stream and `pt` brackets one pass. Both are raw 19.2 MHz GPU counter pairs.
Multiply each endpoint by 5/96 to compare with `tl: q` in microseconds. `us` gives the pass duration.
`host_us` gives host submit and fence observations on a separate uptime clock. `p` is the zero-based
index and number of recorded passes. The log reuses the pass and stream stamps, enabling them if needed.
No per-draw counters or waits are added. A GMEM interval covers all tiles together.

The dimensions, final GMEM or sysmem choice, tile count, draw count and framebuffer fetch count precede
the draw list. For example, `0:tri_flat/64w/6v/64x64` describes draw 0, its program name, fragment code
length in words, vertex or index count and clipped area. A name ending in `~` was shortened. `omitted`
counts entries left out by the 880-byte line budget or the recording limits of 16 draws per pass and 128
per buffer. Only the first 64 passes have slots. If more are recorded, the shared last slot is discarded.
Failed buffers and invalid counter intervals are skipped.

### Draw cost estimates

Add `metal_passlog_cost=1` to an active pass log to replace the draw list with the three largest
estimates in descending order. Equal scores retain submission order. Every encoded draw in the
recorded pass contributes to the totals, including those beyond the ordinary draw-list limits.
Pass filters, the line budget, selection labels and the GPU timestamps remain the same.

| Field | Meaning |
| --- | --- |
| `clip_px` | Sum of pixel counts in the intersections of the viewport, scissor and render window, including overlaps |
| `est_wp` | Sum of each draw’s clipped pixel count multiplied by its fragment program length in words, saturating at UINT64_MAX |
| `in` | Sampled slots bound across vertex and fragment stages, as total / UBWC / IOSurface counts. Repeated bindings count each time. Excludes null slots, unused bindings and framebuffer fetches |
| `out` | Hex masks of bound colour attachments, UBWC attachments and IOSurface attachments, in that order |
| `lscr` | GMEM only. Final encoded load / store / clear / resolve masks in hex. Colour slots occupy bits 0–7. Clear also uses bits 8 and 9 for depth and stencil |
| `bin`, `cond`, `cont` | GMEM only. Hardware binning, conditional transfer policy for empty bins, and a pass continuing after this segment |
| `:wp=…,in=…` | Individual estimate and sampled-slot counts for the named draw. The index is its original ordinal |

The rectangles give a rough ranking. Geometry, overdraw, sample count, branches and cache behaviour
all affect actual cost. Conditional transfers may skip empty tiles. Only `us` measures elapsed GPU
time for the whole pass. No extra waits or timestamps separate binning, loading, shading and resolve.

### Fragment specialisation decisions

For a local diagnostic run, add `metal_passlog_spec=1` to an active `metal_passlog` process list.
The pass log appends a label such as `@137.4Q` to an eligible draw. The numbers identify pipeline
137 in this process and variant 4 in that pipeline. The same folded buffer key keeps its number.
A zero variant has no recorded key. No buffer values, object addresses or hashes are part of the label.

| Code | Program selected for this draw |
| --- | --- |
| H, D, S | Specialised program from memory, the stage cache, or synchronous compilation |
| Q | Base program, first request queued after a cache miss |
| W | Base program, existing request awaiting a lookup or worker |
| C | Base program, worker started and has yet to publish the result |
| R | Base program, specialisation refused |
| F, B, L | Base program, control mask pending, buffer unavailable, or variant limit reached |

With `metal_fps`, existing successful background `specialise:` messages also include the pipeline
and variant label and `queue_ms`, the delay from enqueue to worker start. The existing compile time
excludes that delay. A completion line can precede publication of the result. To see a later hit on
a now fast draw, narrow the target size and draw count and use `metal_passlog_ms=0` for that window.
The selection rules, frame scheduling and variant limit stay unchanged. The trace adds host bookkeeping
and no GPU waits.

### Colour pass provenance

Use `metal_passlog_colour=1` with `metal_passlog=backboardd` and the ordinary pass log.
Leave the draw count filter out to compare passes of different lengths. The cost and
summary modes cannot be combined with this mode. It never reads pixels.

Each draw shows the colour-zero level, view serial, submission-local backing ordinal
(S for a surface, B for other storage), Metal format and colour tag. Then come the number
of sampled fragment slots and the same fields for the first slot, with its dimensions.
A missing input has count zero. The import-time IOSurfaceColorSpace tags are 0 unobserved,
1 missing, 2 unrecognised, 3 sRGB, 4 Display P3, 5 extended linear sRGB and 6 extended
linear Display P3. A view may have no tag. These tags identify explicit names only.
Compare ordinals only inside one submission. Shared backing does not imply identical
samples, transforms or destination contents.

### Check the compositor's luminance pass on alioth

Leave `metal_luma_boost` unset to preserve the current skip. With the same display settings and
picture, compare two A650 runs. Keep `metal-luma:` lines from the engine.

* `metal_luma_boost=probe` inspects backboardd's bindings and still skips the draw.
* `metal_luma_boost=backboardd` submits only the checked `std_vert1_lph+luma_boost_lph`
  draw. It must fetch and write a single BGRA8 target, have a separate 2D lookup texture
  in slot 3 and at least six bytes from the offset of fragment buffer 1. The trial uses the
  compositor's own program and data. A failed check leaves the skip in place. The older
  `=1` experiment is unrestricted and unsuitable for this comparison.
* Compare `action=skip check=ok` with `action=encode check=ok`. The latter is a decision to
  continue down the normal encoding path. Confirm completion and compare the visible image
  separately. Counts are per result and logged for the first three draws, then at 60, 600
  and 6000. No lookup data, colour values, buffer contents or addresses appear in the trace.

Optionally add kernel argument `fb_color_trace=1` on both runs. `fb-color:` reports the first
request and changes in selected inline backboardd display calls, up to 24 lines per selector.
The trace leaves existing replies unchanged. Gamma queries still return zero and writes
are ignored. `equal-diagonal64` means only that a 72-byte payload has three equal nonzero
eight-byte diagonal groups and zeros elsewhere. This does not identify the numeric format
or calibrate a panel. Neither switch changes display capabilities, backlight or panel commands.

### K40 camera preview

On A650, `alioth_cam=1 cam=5 alioth_cam_nom=1` also shows the device to
`cameracaptured` at its first Metal lookup. The 24B119 preview builder
can return success without an image queue when no device is available.
The camera and its clocks remain off unless explicitly requested. Sensor
diagnostics and `cam_fake=1` do not enable this path. Use `metal_camera=0`
to suppress this implicit request or `metal_camera=1` for the independent
enumeration trial. Explicit exclusions still win. Check `metal-camera:`
and the image queue in the live graph, then verify the viewfinder on screen.

### Sample individual draws in a heavy compositor submission

On A650, `gpu_cost_at=S metal_glass=N` instruments only the Nth backboardd
submission with at least 28,000 primary words in the four-second window.
`gpu_cost_next=T` gives a second window with a separate counter. Use positive
N, at most 65535. Set `metal_glass=0` to disable sampling.
Keep `glD:`. Use a separate control run without instrumentation.

Each executed drawing replay gets its own counter pair. Binning uses the original
body. A culled draw and an unused tile have no stamps. Compare the summed
19.2 MHz ticks, CP cycles, RB and HLSQ pixel counters, full and half ALU
counts and texture instructions by variant within the same submission. The
pixel counters can include overdraw. The clip is an upper bound on the
rectangle. The filters are bound sampler settings. The injected waits serialize
the pipeline and can change throughput, so measure frame times on the control.

A complete sample includes `begin`, all variants and draws, and `end bad=0`
under one fence number. Each part ends with `!`. Reject incomplete records.
The probe skips incompatible recording modes, indirect draws, unsupported
bodies and jobs over 512 draws, 8192 replay slots or 12 MiB of new command
storage. A `skip` leaves the original stream intact. Leave merge, split,
per-draw profiling and other counter probes off for this run.

### Check interpolated inputs of native framebuffer reads

With `metal_input_probe=1` keep `inp:` instead of `glD:`. Use the same windows
and `metal_glass=N` (first eligible submission if N is omitted). Rebuild the
seed with this compiler so the VS output descriptions survive a cache hit.
The counter stream and its overhead are the same as above. The extra CPU time
in ns covers descriptor collection and the selected submission's analysis
separately, excluding log output. Reject a missing trailer or nonzero bad count.

For 1080×2400 draws with framebuffer reads, the CPU reads the indexed or
sequential triangle pair at submission. Direct attributes and scaled/biased UV
use linked VS slots and the observed A650 float MAD order. C means bit-identical
values, including copies of the shared vertices. A means the six values agree
with one affine plane, N means neither. U covers unsupported inputs, geometry,
unavailable or still-written storage. Z has no interpolated input. Count each
draw's `r` once, including all its executed tiles. Only all-C draws contribute
to the constant estimate. No vertex bytes or uniform values are printed.

Per input, h/f give the maximum corner residual from the first triangle's
plane in binary16/32 ULP. dh/df compare the two diagonals at their intersection,
including duplicate endpoints. All are observations of the CPU model. GPU
subpixel snapping, coefficient rounding, derivatives and pixel-centre arithmetic
would need separate verification before replacing an interpolation.

### Repeated private colour maps

On A650, `metal_same_probe=N` opts backboardd into observation at
`gpu_cost_at` and optionally `gpu_cost_next`. Start at the Nth submission
of at least 28,000 words, then keep that and eleven consecutive submissions
on its queue, even the short ones. Leave other probes and merge off.
Use `same:` to retain the lines. The default is off. The probe changes
neither emitted packets nor shader cache format. It costs CPU time and
can repeat the front end on a seed hit to establish constant ranges.

Each `frame` lists counts and full target pixels. The wide key reads
the declared constant extents. The narrow one reads the union of
statically addressed loads in optimized NIR. Both include specialization,
draw and attachment state, the index sequence and referenced vertices.
Unbounded dynamic reads, other writers, external buffers, reserved or
aliased storage, multiple draws and unproved resources stay unknown.

* A matches the previous completed write to this private backing.
* C matches an earlier producer in this submission, otherwise B matches
  another still-live, intact backing from a prior submission.
* D has no equal key in the window. Differences are counted in bytes
  against the nearest earlier key. The first four offsets are qualified
  by slot, with finite float interpretations where available.
* U includes equal keys without proof that the old pixels survive.
  Each reason has its own count. Retain a complete window with `bad=0`.

No class suppresses work. These records contain local geometry and
should be kept private.

### Time a heavy compositor pass

On A650, use `gpu_cost_at=S metal_pass_time=N` with pass profiling enabled.
Keep `pT:` and the `tl: q` timeline. The first four seconds starting at S and
the optional second window at `gpu_cost_next=T` each select the Nth backboardd
buffer of at least 28,000 primary words. N is 1 through 65535, default zero.
`metal_glass` takes precedence. Use one probe per run.

By default this reads existing pass and command buffer timestamps. `a` and `z`
are ticks since buffer start at 19.2 MHz. Packet counts cover the primary
stream, including conditional bodies whether executed or skipped. `ib` counts
draw list references. `dual` flags both routes recorded on the CPU. Only the
selected route reaches the GPU. `ubwc` describes colour zero of a draw pass.
The hexadecimal masks describe the pass tail, tile loads and stores, and
the same extra flags as `edP`.

For a second run add `metal_pass_parts=1`. This inserts clock reads without
new waits. Each row partitions the CP timeline into setup, binning with
visibility synchronization, tile load or clear, draw replay, store, idle
waits and cache operations with their polls. In sysmem all draws including
inter-draw barriers share one span. In tiles a conditional body stays intact.
Earlier asynchronous work may drain in a later interval. A clock read has a
cost of its own. Check comparable pass shapes against the first run before
interpreting the breakdown. Out-of-order or saturated profiles and oversized
samples are rejected. Neither mode logs shader data or addresses.

### Glass background specialisation

On A650, `metal_glass_fold=backboardd` (off by default, `=0` disables) tries
specialising the large SDF glass background program on binding 1. It requires
a full 288-byte constant block copied by `setFragmentBytes:`. Rebinding, moving
the offset or replaying an indirect command clears that proof. Four observations
select stable control words in the first 256 bytes. Each draw must still match
the exact values baked into its variant. The final 32 bytes and all excluded
loads stay dynamic. At most four keys per pipeline can start background compiles.
An unavailable mask or a variant no shorter than the original keeps the original.
Use `glass-fold:` to distinguish activation, a mutable or short binding, control
byte count, compile size, disk hits and reuse. Compare like-for-like passes and
check the moving edges against the original before considering any default.

For a local pixel check, rebuild both the plug-in and ArcFetch and run
`ArcFetch --glass-check`. Only this program can request the short synthetic
fixture via its own environment. The production size and name checks
stay in force for backboardd.

### A650 small colour passes

`metal_small_tile=1` or `=NAME` opts in. It defaults to off. Use
`=0` to disable it. The following limits never enable the path.

| Word | Default | Effect |
| --- | --- | --- |
| `metal_small_tile_max=N` | 1 | Cap the actual tile count at 1, 2 or 3. At 3 the longer edge can reach 640 pixels. Otherwise both edges must fit 448. |
| `metal_small_tile_draws=N` | 1 | Accept 1 through 4 ordinary draws, each safe to run in every tile. |

An absent, duplicate, malformed or out-of-range limit gives 1. The
single-sample level-zero 2D target must be RGBA8/BGRA8 unorm or
RGBA16Float with Clear and Store. External targets, alias hazards,
fetches, queries, indirect draws, storage writes, depth, stencil,
resolves, merge and forced sysmem stay out. Clear alone is unchanged.
At caps 2 and 3 the encoder can also accept bound auxiliary colours
that the entire pass leaves untouched. It sizes c0 on a trial layout,
retains the complete layout while recording and checks every later draw.
A read, write, clear or resolve of another attachment disqualifies
the shortcut. Direct fallback retains the whole pass. Forced GMEM
retains bins for the actual dependencies.

Every tile executes the draw buffer without a visibility stream. The
draws drain before the store and each intermediate store drains before
the next clear reuses GMEM. A series keeps the GMEM CCU partition.
The last store's resolve clean precedes colour and cache flush
timestamps. A consumer waits for the resolve word before sampling,
including when the first texture access arrives on a later draw.
The final boundary restores sysmem after an idle wait. RB_CCU_CNTL
and RB_BLIT_INFO retain their original values.

Start with `metal_small_tile=backboardd metal_small_tile_max=2`.
Check the existing sampled pass log for `frP: small`. Match q and p
with `pT:` or the frame map. The hexadecimal att, clear and need
masks identify bound, cleared and drawn or fetched colours.
`why=taken` confirms the shortcut. Use the corresponding t field
for actual tiles. A candidate exceeding the draw cap reports count,
a later incompatible access reports later. No reads or writes to the
device are added for this log.

ArcFetch's `rc.fill-fixed-tile` checks the original single-tile path.
`rc.fill-fixed-caps` checks two- and three-tile FP16 passes with
per-pixel seam checks on shared and compressed textures. See the
[fixture and expected counts](runtime/validation/arc-fetch/README.md#two-and-three-tile-rows).

### A second processor for long command buffers

`metal_recorder=backboardd` is off by default. In three traces of the bar gestures the window server's thread needed
7.9 ms in the middle, and 15 ms one time in ten, from the tick that starts a frame to its submission. The GPU took 4.6
and 9.4, and no frame was over a period on the GPU alone. About half of the former is this engine's encoding, some 30 us
a draw. With the switch a thread of the queue's own does it, while the caller goes on with the copies of the arguments.

- A buffer stays with its caller for its first twelve draws, or for none when the queue's last one had 32 or more.
- The commit waits until the kernel has the submission, as the caller's own would, five seconds at most. A swap right
  after it finds the surface written, as without the switch. Blits, dispatches and everything asked back wait as well.
  (At first it waited a tenth of a second. Under `scstress` 372 commits of 10080 gave up, and the lock screen flickered
  with wrong tiles.)
- The recorder takes its caller's policy and priority. CoreAnimation's threads run at SCHED_FIFO 54 and 55, above every
  quality-of-service class.
- The submission is the same to the byte (`c_api_a_recorded_buffer_is_the_callers_own_to_the_byte`).

`recorder: commits= draws= behind= wait_us=MEAN/LONGEST late= slow= woken= on= sched=!` comes with the first hand-in and then every
five seconds. `behind` counts the jobs a commit still found before it. A `wait_us` of milliseconds means that the
recorder is the slower of the two. `on` has its jobs by logical processor (0 the prime core, 1 to 3 the big ones, 4 to 6 the
small ones). `late` above 0 is a fault. `slow` counts the commits that waited a tenth of a second or longer.

`metal_recorder_turn=MS` (0, at most 60000) gives the recorder every other turn of that length, by the clock of the kernel's
`tl:` lines. `recorder: turn on=1 at=US!` marks each change, so one boot holds both ways of the same gestures.

### Clearing the border of an opaque quad

On A650 this is on for the window server. `metal_clear_around=0` turns it off,
`metal_clear_around=NAME` opts one process in, `=1` opts all in. A direct Clear + Store (including the selected
direct arm of a dual recording) may clear up to four rectangles if the
first draw overwrites at least 30% of the target. Only single-sample
RGBA8/BGRA8 unorm and RGBA16Float colour 0 at level and slice zero
qualify. Other bound colours must be idle with no clear or resolve.
A parked/merged pass, the 3D clear, fetching, blending, clipping in Z,
discard, tests or a possible target alias keep the ordinary clear.

At submit the engine rereads the actual four strip vertices or six
triangle vertices and any indices and transformation. It requires two
triangles sharing an exact diagonal, no pending writer, and clips the
interior to the scissor. The inset protects sample centres. UBWC fills
meet on block boundaries. Any remaining fill keeps the original flush,
poll, invalidate and idle wait. Complete coverage removes that sequence
with the fill. The pass start and end remain intact.

Use `rc.fill-around` in `runtime/validation/arc-fetch` for the two
pixel checks. Keep `clear-around:` for counts per sampled submission.
`asked` and `cleared` are colour-zero pixel counts, charging refused
routes in full. `hit` includes the `empty` subset with no fill.

### Small direct-render clears

On A650, `metal_small_clear=backboardd` (default off, `=0` off, `=1`
or `=NAME` to select clients) tests a full-viewport triangle for a
single Clear/Store colour target instead of a 2D fill. It uses the
2D clear's quantized colour, covers the entire attachment before
the application scissor, and leaves the pass tail intact. The triangle
and the next draw use the same colour cache. A first draw which can
read that storage via another binding keeps the 2D fill. A later
alias forces a pass boundary before the read.

Only single-sample 2D level-zero RGBA8/BGRA8 unorm or RGBA16Float at
most 448 on each side and at least 65,536 pixels qualify. No depth,
stencil, resolve, external targets, dual recording or pass merging.
The switch also covers standalone clears, which are direct even
under forced GMEM. Ordinary draws in GMEM keep their tile clears.
Check `small-clear: alone=` and `head=` for hits. Use ArcFetch
`rc.fill-fixed16` and `rc.fill-fixed-ab` for the isolated comparison.
This experiment has no measured speedup yet.

### Trim repeated depth events

On A650, `metal_pass_trim=backboardd` (off by default, `=0` disables,
`=1` or `=NAME` selects clients) tests two consecutive sysmem draw passes.
Both must have only colour targets up to 448×448, one sample, no resolve,
depth or stencil and LRZ disabled. No parked, merged or dual route qualifies.
Only the quick start of the second pass omits the depth CCU invalidate and
the LRZ flush already issued at the first pass's tail. All waits, the colour
clean and invalidate, and the texture cache invalidate remain. In frame maps
`x` is hexadecimal. Bit `0x20` marks an actual trim. Check the frame maps
before comparing times. Startup alone does not show a hit.

### Inspect a short compositor submission

On the A650 add `metal_frame_map=backboardd` alongside `gpu_cost_at=S gpu_log=1 metal_fps`
to use the existing four-second submit sampling window. S is the kernel uptime in seconds.
Capture `frP:` in addition to `edU:` and `edK:`. This replaces the editor-only `edP:`
selection for that run. The probe changes no GPU commands and does not force profiling,
synchronous recording, or a tile layout. Only completed, fully timestamped command buffers
of at most 64 passes qualify. The first command for each of the following cases is listed
once per process, at most five commands in total.

* 1080×2400, at least 60 draws, separately for sysmem, normal tiles and a changed decision.
* 1088×2432, at least 10 draws, for the padded pass at application launch.
* The first remaining command spanning over 1/120 second between pass stamps.

To compare two movements in one boot, add `gpu_cost_next=T` to the same line.
Both the kernel and the plug-in must include the change. T is a second uptime in
seconds, at least S + 4 and at most 86400. It has no effect by itself. The driver
times submissions in either interval. The plug-in assigns each buffer at creation,
so a late completion cannot spend the next interval's allowance. Match complete
records by fence and check both sides at a window edge.

With both times and the frame map enabled, each interval gets its own five slots
and four more for the first pass spans in [7.5, 1000/120], (1000/120, 12.5),
[12.5, 15) and [15, infinity) ms. One buffer can fill several slots and is printed
only once. These spans run from the first pass start to the last pass end. They
exclude the rest of the GPU job and do not measure the time a frame was on screen.

The three fx counts are draws whose program names contain blur, downsample and glass.
A draw can count towards more than one. Follow src and the target sizes to trace candidate
levels. Neither a number in a name nor the draw count determines the number of levels.

Join q to the kernel fence. p is zero-based. Route uses the joblog codes above, so H
distinguishes a light prediction from other sysmem draws even without joblog. fmt and s are the primary colour's pixel format
and sample count. in is the largest bound texture, including vertex bindings. src is a bit
mask of earlier colour producers in this command, prev the last writer index plus one (0 if
unknown). Bindings do not prove sampling, full coverage or identical contents. gm contains
the actual GMEM load/store slot masks in hex. px counts the aligned event region in pixels,
including row padding. cond indicates that empty bins may skip transfers. These fields are
not external memory counters or separate transfer timers. Zero fields for a copy, dispatch,
or missing colour attachment do not imply a zero cost. changed=1 marks an actual switch from
the sysmem prediction. Check the pass count, stamps and full records before drawing conclusions.

### Read-only device buffers on A650

Unless `metal_isam_ssbo=0`, AIR may mark 16- and 32-bit device loads reorderable when the parameter explicitly permits only reads.
A device writer anywhere in the stage, ambiguous or computed bindings, ordered or volatile accesses, fetch and oversized tables keep the original path.
Byte loads stay on LDIB. The subword lowering reads a word and selects a half, so both widths use the same R32_UINT descriptor.
The IBO and each extra slot assigned by ir3 share the 64-byte aligned base, starting texel and count of complete words.
Offsets 4 through 60 work without a copy. A buffer that ends inside a word counts that word.
Loads of three or four components stay on LDIB: this GPU samples a buffer one component at a time. So does a whole stage that
would spill otherwise, whose slots a render target's fetch needs, or that does not fit the 31 shared buffer slots.
Encoding rejects sampled views of more than 2^27 words. A view of no words reads zeros.
Unbound sparse graphics slots retain the existing null descriptor.

Compute invalidates before sampling even when the optional invalidation is off. Render buffer barriers and encoder boundaries
order prior writes independently of the Apple3 switch. Rebuild AIR with the engine. The descriptor map changes the binary
cache layout even with the switch off. Generate separate seeds for the two settings.

### Device buffers of bytes and halves

Metal asks that the offset of a `device` buffer be a multiple of its type's alignment: two for `ushort`, one for `uchar`.
A descriptor here begins at a word. The front end therefore reads `air.arg_type_align_size` of each device argument and
argument-buffer member. Below four, the shader adds the two lost bits to every offset into that buffer. They come from a
constant buffer no binding has (`Kernel::byteOffsetsUbo`), which each draw and dispatch pushes: two words, two bits a buffer.
Buffers of words pay nothing. If ir3 has no room to push it, or all 31 indices are taken, an offset off a word is refused as
before. Indirect command buffers and tessellation control points still ask for a multiple of four.

The descriptor counts the word a buffer ends in, where the object's pages have it: the last `ushort` of 510 bytes is readable.
Narrow stores change their own bytes only (a pair of atomics on the word).
