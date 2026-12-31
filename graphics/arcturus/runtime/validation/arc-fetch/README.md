# ArcFetch

This CLI checks mixed-precision framebuffer fetch using the system Metal device on alioth.
It creates two RGBA16Float targets with a separate RG32Float attachment between them.
It binds four ordinary input textures and requests the three saved colours in order 0, 2, 1.
The optional route check verifies the actual fetch slots rather than assuming the compiler
preserved that order.

## Build and run

Use the local toolchain and output environment of `darwin/userland/arcturus.sh`.
Build the executable and supply both files to the test image builder.

```sh
check=$PWD/graphics/arcturus/runtime/validation/arc-fetch
bash "$check/build.sh"
EXTRA_BIN="$OBJ/arc-fetch/ArcFetch" RC_JOBS="$check/rc.jobs" bash darwin/userland/root26-darwin.sh
```

The jobs file keeps the three usual helpers and starts ArcFetch after 185 seconds.
Use `gpu=1 metal=1 metal_procs=ArcFetch metal_color=ArcFetch`, adding ArcFetch to any
existing lists and removing it from `metal_not`. Include `ArcFetch,metal-color:` in
`keep_words`. Leave `metal_color_match` unset. Compare two boots with identical
images and `metal_fb=gmem:ArcFetch` or `metal_fb=sysmem:ArcFetch`. For the former,
keep GMEM enabled and check `metal_fps=1` logs for actual tile counts.
The normal eligibility checks still apply.

## Interpret the output

Run `python3 verify.py run.log` on one complete log. Add `--route` to require the
green-only additive draw and the three fetch slots 4, 6, 5 in `metal-color:` lines.
Missing trace lines or a different slot allocation make the route inconclusive even
when every pixel matches. A timeout, failed setup, duplicate case within one
section or missing result fails verification. The loader can replay a subset of
the same process's lines in its kept section. The two sections must agree.
Run the verifier with --self-test to check replay and rejection cases.

Each row of the log counts bad pixels separately for targets 0, 1 and 2. The first
mismatch per target includes its coordinates, channel, observed and expected values.

| Case | Operation under test |
| --- | --- |
| `seed` | Three outputs with mixed precision and RG-only writes to target 1 |
| `green` | Negative additive coverage into target 1 green, keeping red |
| `clear-fetch` | Fetch from three cleared targets with four live texture inputs |
| `seed-fetch` | Fetch values written by a previous draw |
| `green-fetch` | Read back the green-only coverage change |
| `overlap` | Read the result of another fetching draw in the same pass |
| `reload` | Repeat the overlap across a store and load boundary |
| `highlight` | Premultiplied source-over on target 0 while the other two keep their contents |

All draws have deterministic inputs and all computed channel values are exactly representable
in binary16. Each case reads back all 25,600 pixels, including the unmodified border.
The checks use shared textures after command buffer completion. They exercise no IOSurface
conversion or system artwork. A passing run covers these operations and does not test the
complete system icon renderer.

For an independent host check of the reference arithmetic and scissor rectangles, run
`cc -std=c11 -O2 -Wall -Wextra -Werror test_reference.c -o /tmp/test_arc_fetch && /tmp/test_arc_fetch`
in this directory.

## Fetching an attachment without writing it

ArcFetch --switch keeps the eight original checks and adds four trials.
No argument keeps the original shader library, pipelines and log format.
Use the same build with rc.switch in place of rc.jobs. For a combined boot,
run /hakios/bin/ArcFetch --switch once after the compiler service starts.

~~~sh
EXTRA_BIN="$OBJ/arc-fetch/ArcFetch" RC_JOBS="$check/rc.switch" bash darwin/userland/root26-darwin.sh
python3 -IB "$check/verify.py" --switch --route "$log"
~~~

Use a plugin with the ordered trace enabled for ArcFetch. For a first run
add these settings to the usual Metal image. Merge the process and keep
lists. Leave metal_flow_skip and metal_color_match unset.

~~~
gpu=1 metal=1 metal_procs=ArcFetch metal_color=ArcFetch metal_flow=ArcFetch metal_fb=sysmem:ArcFetch keep_words=ArcFetch,metal-color:,metal-flow:
~~~

Each trial seeds all three targets and adds negative coverage to green on
the RG32Float target. The next draws only write target 0. The CPU checks
each pixel of all three targets, including retained coverage on target 1
and the unchanged half4 on target 2. All values are exact binary fractions.

| Case | Operation after seed and green |
| --- | --- |
| mask-fixed | Read target 1. Blend a premultiplied source with One and OneMinusSourceAlpha on target 0. |
| mask-manual | Read targets 1 and 0. Compute source-over in the shader with a distinct source and fixed blending disabled. |
| mask-switch | Alternate fixed and manual three times on overlapping scissors in a single encoder. |
| mask-reload | Repeat that sequence, storing and loading all three attachments after the third source-over draw. |

The verifier requires 12/12 and the 14 source-over draws in the ordered
metal-flow trace for the same PID. It checks the encoder boundaries, texture
IDs, format, masks, framebuffer reads, fetch slots and RGB and alpha factors.
The fixed draw uses writes=1 reads=2 with attachment 1 in slot 0. The manual
draw uses writes=1 reads=3 with attachment 1 in slot 0 and attachment 0 in
slot 1. A missing trace or a different slot assignment fails verification
even if all numerical cases pass. The separate --route option retains the
original green-only and three-target checks in metal-color. If only the
switch case fails, compare the transition to the reload case. For a tile
comparison repeat with metal_fb=gmem:ArcFetch and confirm GMEM use locally.

## Capturing a later draw or dispatch

When tracing an application by exact process name with metal_flow, an
optional metal_flow_from=TOKEN waits for a program name containing TOKEN
(case sensitive, up to 63 bytes). The matching call is event 1. The
following calls are kept regardless of name, so consumers of its results
stay visible. metal_flow_skip counts from this first match. Up to 192
events after the skip are logged. An absent match gives no event lines.
The trace describes bound resources. It cannot identify which texels were
read, establish a dependency on an unbound resource or prove GPU completion.
Leave both options unset for the standard ArcFetch checks.

## Packed intermediates and extended colour

Use the same build with rc.layers, or run /hakios/bin/ArcFetch --layers
once. This mode is separate from both the original suite and --switch.
Use a GPU and Metal image with ArcFetch in metal_procs. Set
metal_flow=ArcFetch with metal_flow_skip unset and keep ArcFetch,metal-flow:.
The ordered trace is sufficient here. Start with metal_fb=sysmem:ArcFetch
to isolate the memory path.

~~~sh
EXTRA_BIN="$OBJ/arc-fetch/ArcFetch" RC_JOBS="$check/rc.layers" bash darwin/userland/root26-darwin.sh
python3 -IB "$check/verify.py" --layers --route "$log"
cc -std=c11 -O2 -Wall -Wextra -Werror "$check/test_layers.c" -o "$OBJ/arc-fetch/test_layers"
"$OBJ/arc-fetch/test_layers"
~~~

Five cases use synthetic textures and six draws. Each draw reads and writes
three initialized targets. The colour outputs are half4, float2 and half4.
The middle target always stores RG32Float. The samples use unnormalized
coordinates and clamp-to-edge addressing.

| Case | Target 0 | Check |
| --- | --- | --- |
| pack10 | 130 by 130 RGB10A2Unorm | Sample an RGBA16Float source at texel centres. Clip only the normalized output, retain negative and extended blue on target 2 and exercise all four alpha codes. |
| to8 | 96 by 96 BGRA8Unorm | Linearly sample the packed output at fractional weights 1/4 horizontally and 3/4 vertically. |
| relay8 | 128 by 128 BGRA8Unorm | Repeat on the previous BGRA8 output. The second filter changes every red code. |
| alpha-over | 130 by 130 RGBA16Float | Sample A8Unorm and BGRA8Unorm at slots 0 and 3. Apply premultiplied source-over to signed, extended colour. |
| alpha-twice | 130 by 130 RGBA16Float | Repeat source-over in an overlapping scissor and check the unaffected border. |

The last two cases map interpolated mask and tint codes to binary fractions.
The mask uses 32/256 or 96/256 opacity. The tint represents extended RGB
as code/64 minus one. Slot 1 reads the packed alpha and slot 2 reads the
relay alpha as independent tags on target 2. The CPU checks every stored
channel after each command buffer, using raw integer codes for normalized
targets and exact finite values for the floats. The host test checks
the code tables and a closed-form two-layer result.

Require PASS done cases=5/5. The --route option also requires all ordered
writes=7 reads=7 records with the expected formats and texture dependencies,
including slots 4,6,5 for the last three draws. A different slot assignment
can fail the route check separately from the numerical result. Inspect the
first failing case before attributing a downstream mismatch. This test
covers shared textures with defined loads. It does not test IOSurface
conversion, unspecified attachment contents, or system shaders.

## A8 view of an R8 drawing

Use the opt-in command `/hakios/bin/ArcFetch --alpha-view`. Keep
`gpu=1 metal=1 metal_procs=ArcFetch keep_words=ArcFetch`. For the optional
route check, add `metal_flow=ArcFetch` without a filter or skip count.

~~~sh
EXTRA_BIN="$OBJ/arc-fetch/ArcFetch" RC_JOBS="$check/rc.alpha-view" bash darwin/userland/root26-darwin.sh
python3 -IB "$check/verify.py" --alpha-view "$log"
python3 -IB "$check/verify.py" --alpha-view --route "$log"
cc -std=c11 -O2 -Wall -Wextra -Werror "$check/test_alpha.c" -o "$OBJ/arc-fetch/test_alpha"
"$OBJ/arc-fetch/test_alpha"
~~~

Require `PASS done cases=4/4`. The first command buffer draws a 129 by 67
R8Unorm mask with pixel format view usage, then consumes its A8Unorm view
without a CPU round trip. `r8-write` checks all 8,643 original bytes after
completion. `a8-view`, `a8-direct` and `r8-direct` test the view, an
independent A8 upload and the original R8 texture. The three `bad` counts
refer to integer texel reads, linear samples at texel centres and
premultiplied magenta over opaque green using the sampled alpha.
The A8 results must be (0, 0, 0, r) and (r, 255 - r, r, 255) after blending.
R8 must return (r, 0, 0, 255) and produce opaque magenta. Compare every
channel as an exact RGBA8Unorm code. The pattern visits all 256 values.
`--route` additionally checks the four draw records, separate texture
handles, input formats, blend state and reuse of the original R8 handle.

## Coverage, discard and masking

Use `--coverage` to exercise RG32Float as a two-component mask. The first
draw writes R and G in a scissor. A second draw adds a negative value to G
alone in an overlapping scissor. The last draw reads those values, discards
the fragment when R is below one half, and uses R minus G as the weight.
Every pixel of a stored target is checked against the CPU result, including
scissor boundaries and regions where the previous value should survive.

| Case | Initial RG | Last draw | Stored attachments |
| --- | --- | --- | --- |
| cov-cut | 0, 0 | Multiply a colour by the weight | All |
| cov-bias | 0.625, 0.5 | Same with nonzero initial coverage | All |
| cov-mrt | 0, 0 | Fetch three targets and mix two colours | All |
| cov-drop | 0, 0 | Same mix in a single encoder | Colour 0 only |
| cov-reload | 0, 0 | End the encoder after the G update, reload, then mix | All |

Run the CPU reference test as above. For the device run, use the same build,
`rc.coverage` and these additional boot arguments on a diagnostic image.

```text
metal_procs=ArcFetch metal_flow=ArcFetch metal_flow_from=arc_cov_rg metal_history=ArcFetch keep_words=ArcFetch,metal-flow:,metal-before:
```

```sh
python3 -IB "$check/verify.py" --coverage --route "$log"
```

The route check requires fifteen draws on six encoders with consistent
attachment identities, masks, fetch slots, clear and store actions. In this
trial the trigger matches the first draw. In a trace that begins in the
middle of an encoder, a reported load can refer to a preceding draw in the
same encoder. The driver consumes the original clears once, then marks the
remaining draws as loads. The test makes no assertion about the contents
of a discarded store or an uninitialized load.

## Overlap inside a single draw

Use `rc.prim-order` for a RAM-only ArcFetch run. Use the same image twice,
with `metal_procs=ArcFetch metal_flow=ArcFetch metal_fps` and one of
`metal_fb=sysmem:ArcFetch` or `metal_fb=gmem:ArcFetch`. Keep the
`ArcFetch`, `metal-color:` and `metal-flow:` records. Leave the flow
start trigger unset. Check each log with
`python3 verify.py --prim-order --route RUN.log`. The path check verifies
the process policy, first command buffer and six attachment traces.
Eligibility for GMEM alone cannot establish where a specific pass ran.
Check the pass counters or capture the pass trace for a placement claim.

Each trial draws four nested squares covering the intervals [0,256),
[16,240), [40,216) and [72,184) on each axis. One call uses 24 vertices,
the other uses four instances of six vertices. Each fragment reads its
target, multiplies the key by five and appends the layer number. A second
channel counts the contributing layers. The correct keys from outside in
are 1, 7, 38 and 194. All four-digit permutations fit exactly in half
precision. A half target also checks the reverse digits. The three-target
trial uses RGBA16Float, RG32Float with the red/green mask and RGBA16Float.

A passing run checks all 65,536 pixel centres per target. A mismatch reports
the first position per failing target and classifies the remaining errors by
short counts, wrong key with correct count, or other errors. The number of
short pixels counts affected locations, not the number of missing fragments.
The independent CPU control uses signed triangle edges with a shared-edge
tie break. Run it with `cc -std=c11 -Wall -Wextra -Werror test_prim.c -o
/tmp/test_prim && /tmp/test_prim`.

## `--winding`: the front face a fragment function reads

`rc.winding` runs it. A star with a hole is filled by a fan from one centre, +1 where a triangle faces front and -1 where
it faces back, through programmable blending: what the fan covers outside the shape cancels only if every fragment is
told its triangle's side. The draw is made as RenderBox's path fill makes it (a 16-bit vertex id over one index buffer, 21
segments an instance). Two target layouts, both contours' directions, both `setFrontFacingWinding:` values: 8 cases, every
pixel but those within 1/50 pixel of an edge. `test_winding.c` checks the reference itself against the even-odd rule.

Run with `metal_flow=ArcFetch` and either `metal_fb=sysmem:ArcFetch` or
`metal_fb=gmem:ArcFetch`. Keep `ArcFetch,metal-flow:,metal-color:` and use
`python3 verify.py --winding --route RUN.log`. Each of the eight cases checks
65,426 pixel centres per attachment. Route checking also verifies the process
policy, the first command buffer and reuse of each set of attachments across
all four directions. The selected policy alone cannot confirm where every
individual pass ran.

## Initial contents in the mixed-target fan

Use `rc.winding-init` with the same process and tracing options as
`--winding`. Add `metal_passlog=ArcFetch metal_passlog_size=256x256
metal_passlog_ms=0 metal_passlog_n=32` and retain `passlog:` for the
actual path of each draw. Run `python3 verify.py --winding-init --route
RUN.log` to require all 32 cases to pass.

The shader, indices and geometry are unchanged. The three textures are
reused for the whole sweep. Each group draws the four fan directions.
The groups clear to zero, clear to an integer tag, upload zero then load,
and upload a tag then load. A second sweep reverses the group order.
Each nonzero tag is unique to a trial and attachment. The sums are exact
in binary16. The logged sample gives four 16-bit words in memory order.

For each failing attachment, `prior` counts pixels whose entire tuple
equals the previous readback plus this draw's contribution. Coincidental
matches are possible, especially with a zero background. `nonfinite`
counts pixels with NaN or infinity. `other` counts the remaining errors.
All three count as failures. The first draw has no previous sample.

## Unsigned colour feedback

Run `rc.winding-u8` with the same tracing options as the initialisation
sweep. Check the capture with `python3 verify.py --winding-u8 --route RUN.log`
and confirm all 32 actual paths in the pass log. Slot 0 holds RGBA8Unorm
and slot 2 holds BGRA8Unorm. The middle slot still accumulates the signed
winding in RG32Float. The two byte targets count front faces, back faces,
all triangles and twice that total, in units of 1/255. Each nonzero tag
is a byte from 1 to 96, leaving room for the counts without saturation.
The four sample fields for byte targets are unpacked RGBA byte values,
printed in hexadecimal. This checks the linear UNORM formats only.

## Binned reload with a sparse resolve

Run ArcFetch --tile-load under metal_fb=gmem:ArcFetch. Its six cases span
1x, 2x and 4x, each with a full quad and a central 64x64 quad in a 512x512
viewport. A first command buffer stores location tags. A second loads them,
clears another target, fetches both, discards alternating pixels and stores
(1x) or resolves (2x and 4x) both entire targets. Every channel is 0 or 255.

Expect twelve tile-load result rows with outside_bad, killed_bad and
shaded_bad all zero, PASS tile-load cases=6/6, and exit 0. Confirm actual
GMEM binning on the device. Compare identical runs with and without the
wait policy under test. If only the sparse MSAA target 0 fails outside
the quad in both runs, repeat with 524288 added to metal_gmem_off (if
absent, OR it into the existing mask). That forces tile loads and stores
even in bins with no primitives. Keep the same full viewport throughout.

## Fragment coordinates without the extra linear input

ArcFetch --xy-check checks 1024x384 absolute pixel tags and fractional
coordinates. Run each line in a separate process on an engine with the
metal_frag_coord option. Leave every other setting unchanged.

~~~sh
/hakios/bin/ArcFetch --xy-check --args metal_fb=gmem:ArcFetch+metal_frag_coord=0
/hakios/bin/ArcFetch --xy-check --args metal_fb=gmem:ArcFetch+metal_frag_coord=ArcFetch
~~~

Expect ten rows with tag_bad=0 and fraction_bad=0, PASS xy cases=10/10
and exit 0 in each. Look for the metal-coord line only in the second
process. Check that the GPU actually used tiles. Red, green and blue
encode the pixel index. Alpha is 255 only when the fractional check
succeeds before sample averaging.

* xy_center checks pixel centres at 1x, 2x and 4x.
* xy_linear adds a center_no_perspective control at each count. Varying
  clip w makes incorrect perspective interpolation visible.
* xy_sample uses the invoking sample ID to compare the fractional part
  against get_sample_position at 2x and 4x. xy_z also reads the known
  depth to keep the implicit linear input on the same sample path.

Require the baseline to pass before attributing a failure to the option.
The program leaves the image and all shader outputs on the device.

## Opaque coverage and late vertex changes

Use `RC_JOBS="$check/rc.cover"` with the ArcFetch executable above. Leave
`metal_cover` unset on the boot line. The job runs four separate processes
in this order. Each row gives the value of the process-local `--args` option
for `ArcFetch --cover`.

| Requested path | Coverage | Arguments |
|---|---|---|
| GMEM | Off | `metal_fb=gmem:ArcFetch+metal_cover=0` |
| GMEM | On | `metal_fb=gmem:ArcFetch+metal_cover=ArcFetch` |
| System memory | Off | `metal_fb=sysmem:ArcFetch+metal_cover=0` |
| System memory | On | `metal_fb=sysmem:ArcFetch+metal_cover=ArcFetch` |

Keep `ArcFetch,frP:` in the log and confirm the
actual route on the GPU. The opt-in names only the diagnostic executable.
Each case loads a 256 by 128 BGRA8Unorm target filled with cyan, draws
overlapping blue, green and white rectangles with a gap for the original
cyan, then draws red. The reference checks all four bytes at every pixel.
The colours and additive blend use only zero and one after saturation.

| Case | Last draw | Pixels outside the last draw or discarded |
|---|---|---:|
| opaque | Full opaque rectangle from inline vertex bytes | 0 |
| edge | One column short at the right edge | 128 |
| blend | Adds red to the existing destination | 0 |
| discard | Discards alternating pixels | 16384 |
| mask | Preserves destination green | 0 |
| late | Shared buffer narrowed to 32 columns after endEncoding and before commit | 28672 |

Require six `cover case=` lines with `pixels=32768`, the listed
`unshaded` counts and `bad=0`, followed by `PASS cover cases=6/6` and
exit 0 in each process. Only the enabled opaque case may report three
omitted draws. In GMEM this should also skip the load. System memory has no tile load. Check the engine counters independently.
A clean image alone cannot prove the optimisation ran. Treat any mismatch
with the feature off as a baseline failure.

## Native split comparison

Run `ArcFetch --split-check` with automatic GMEM and UBWC enabled. With no
explicit arguments the program sets `ARC_ARGS=metal_gmem_split=ArcFetch`
before asking Metal for a device. The equivalent explicit invocation is
`ArcFetch --split-check --args metal_gmem_split=ArcFetch`. Do not force
`metal_fb=gmem:ArcFetch`, which bypasses the normal 32-draw threshold.
Keep merge and the other tile experiments off for this process.

Each arm starts with a fresh queue. Both draw 114 times to a native
BGRA8 target with two memoryless auxiliary attachments. The test reads
every pixel through an explicit blit into a shared texture. It checks the
actual compressed layout, compares the two arms, and checks a separate
integer reference even if both arms agree. Linear and private UBWC must
each pass all five cases. The control must run one 44-tile grid.

| Case | proposed | last | splitAt | tiles |
| --- | ---: | ---: | ---: | --- |
| exact, blend-fetch | 9 | 9 | 9 | 44+10 |
| clip | 9 | 9 | 9 | 1+10 |
| late-read, late-write-read | 9 | 58 | 0 | 44+0 |

To test the two-target variant separately run
`ArcFetch --split-check --args metal_gmem_split30=ArcFetch+metal_merge=0`.
Only this program reads the probe selector from `ARC_ARGS`. Omit the
44-tile selector. This arm omits R32F and interleaves 20 additive blue
draws with the colour-zero fetches. The exact case has 114 draws and
86 fetches. Replace 44 with 30 in the table and require `base=30` in
every case. The clipped prefix still fits in one tile. Both layouts
must agree with each other and with the blue-saturated reference.

Here `last` counts draws up to and including the final auxiliary use.
The two late cases must propose a boundary and then cancel it. A missing
proposal fails even with identical pixels. Require `route=1 diff=0 bad=0`
on all ten lines, `PASS split 10/10` and exit 0.

## Button glass microbenchmark

Select `rc.fill-glass` as RC_JOBS or run the two commands separately.
Keep ArcFetch in `metal_procs` and `keep_words` as above.

```sh
/hakios/bin/ArcFetch --fill glass metal_perfctr=ArcFetch+metal_fb=gmem:ArcFetch
/hakios/bin/ArcFetch --fill glass metal_perfctr=ArcFetch+metal_fb=sysmem:ArcFetch
```

Only the exact `glass` variant runs these synthetic shaders. Each command
buffer draws one full 320 by 320 quad into shared BGRA8. Compare each
candidate with its own float control on the same route.

* `gl_edge_ref` and `gl_edge_half` use four widths of rounded contours
  before discarding outside pixels. Only the highlight weights and tint
  use half in the candidate. The magenta clear must survive the discard.
* `gl_lens_ref` and `gl_lens_cut` use two bilinear samples with explicit
  level zero. Only the latter returns transparent black early when the
  first sample's alpha is exactly zero. Nonzero masks take the same
  refraction and highlight path in both.

Every readback must agree within one code per channel with the scalar CPU
reference and with this GPU's warmed float result. The reference mask
counts use unquantized coverage. After one warm-up per pipeline, six
rounds alternate order. Require 24 timed results, four pixel summaries
with `bad=0`, four totals and `PASS done fill v=glass pairs=2/2` per
process. Missing or implausible clock pairs invalidate the comparison.
The host test runs separately with
`cc -std=c11 -O2 test_glass.c -lm -o /tmp/test_glass && /tmp/test_glass`.

`cyc_px` divides summed CP cycles by 614400 rasterized pixels per case.
This includes zero-mask invocations and the cost of the clear, draw and
store. It excludes CPU checking. The counters are GPU-wide. Check
the actual route, clock stability and repeated paired rounds before
interpreting a difference. Passing verifies this workload only. The
compiler may promote half or execute both arms of a branch.

## Clearing around the first draw

`rc.fill-around` runs `--fill around` once per process on A650. The first
process uses `metal_clear_around=0`, the second `metal_clear_around=ArcFetch`.
Both force sysmem and disable the other small-pass experiments. Include
ArcFetch in `metal_procs` and `keep_words`. The two commands in that file
also work individually. An explicit `=1` selects the same enabled check.

Each process checks shared linear and private UBWC textures in BGRA8Unorm
and RGBA16Float. Each of the four layouts gets four 448×448 passes with
a 386×385 rectangle and a fifth pass covering a 256×320 texture. The
integer rectangle starts at (31,31). The half-pixel case moves both axes
by +0.5 and checks pixel centres using the top-left rule. The blend adds
all four source and destination channels. The kill discards alternate
pixels in a checkerboard. Clear and draw colours differ across cases.
The CPU compares every channel of every pixel, including the border.
Private targets are copied to a staging buffer in a separate submission.

Require 20 `around on=` rows with `bad=0` and a final
`PASS done fill v=around` for each process. That covers 3,538,944 pixels
per process. With the switch off both diagnostic counters stay zero.
With it on, check the following per-command-buffer results.

| Case | Accepted passes (`hits`) | Pixels cleared (`filled`) |
|---|---:|---:|
| opaque | 1 | at least 52,094 and less than 200,704 |
| blend, kill | 0 | 200,704 |
| half | 0 or 1 | 200,704 on fallback, otherwise a conservative border |
| whole | 1 | 0 |

Expect 8–12 accepted passes in the enabled process. A full fallback for
the integer opaque rectangle fails the test even when the pixels agree.
This is a correctness check. Use the fixed variants for timing.

## Fixed cost of small passes

Use `rc.fill-fixed` with ArcFetch in `metal_procs` and `keep_words`. It
requests sysmem first, then GMEM. For one run use the corresponding line
from that file. Leave per-draw profiling and other counter users off.

`--fill fixed` measures shared then private BGRA8 targets at 64×64,
192×192, 448×448 and 256×320. `--fill fixed16` measures only the two
larger private targets in RGBA16Float. Use `rc.fill-fixed16` for sysmem
off/on then GMEM on/off, or `rc.fill-fixed-ab` for BGRA8 sysmem off/on.
Both A/B jobs use `metal_sync_prog=1024` throughout to match backboardd.
Pass a plus-separated argument or set `ARC_ARGS` before launch.

With an explicit `metal_small_clear=0` or `1` and a forced route, each
completed sample including warm-up must report the requested GMEM policy
and the expected count from `arcturusSmallClears`. A missing selector
fails the comparison. Off requires zero. On requires one hit per target
of at least 65536 pixels, except GMEM draws which require zero. This covers
the clear at the head of a sysmem draw and a standalone clear on either
route. Check `small-clears checked=...` before PASS. For fixed16 expect
112 batches and 0 / 2100 / 1050 / 0 hits in job order. For fixed expect
448 batches and 0 / 4200 hits. The original `rc.fill-fixed` leaves the
switch inherited and does not require the new selector.

Each sample records N independent targets in one command buffer.
`draw=0` measures Clear + Store. This standalone clear uses
`CommandBuffer::clear` in sysmem even when GMEM is requested.
`draw=1` adds one unblended quad on the middle quarter of the pixels.
Each submission and target has a distinct colour. Private outputs go
through a separate blit after sampling the counters. Every byte must
match, including all four half channels encoded as exact multiples of
1/256. The layout probe uses the per-process `metal_gmem_split=ArcFetch`
option without calling `arcturusSplitTrial:`. All 44 textures in a
group must have the expected layout. Only private targets of at least
65536 pixels should report `actual=compressed`.

After warm-up, six rounds alternate the order of the counts and the two
variants. `us` always lists the GPU times for N = 1, 8, 22, 44 in that
order. `base` and `slope` fit `us = base + N * slope`. Compare slopes at
matching clocks. A slope includes the work on each target and driver
bookkeeping on the GPU. It cannot isolate one wait or one flush. Use
the change with area to check for pixel costs. Reject a comparison if
the four samples are nonlinear or the clocks differ substantially.

| Variant | Layouts | Round lines | Totals with bad=0 | Outputs checked |
| --- | ---: | ---: | ---: | ---: |
| `fixed` | 8 | 96 | 16 | 8400 |
| `fixed16` | 2 | 24 | 4 | 2100 |

Require `PASS done fill v=VARIANT` in each process. The original shared
square groups retain their `side=` rows and totals. Other groups include
size, format, requested storage mode and observed layout. The same
`test_glass.c` command above checks the schedule, byte reference and fit.

### Two and three tile rows

Use `rc.fill-fixed-caps` for four independent `fixed16` processes in
the order off/2, on/2, on/3, off/3. To repeat one arm, run its command
from that file. Keep the automatic framebuffer route, clocks and counters
as above. An explicit `metal_small_tile_max=1`, `2` or `3` beside
`metal_small_tile=0` or `1` selects the extended test. The cap alone
cannot enable the route. The app rejects ambiguous or missing switch
values in this test. Omitting the cap retains the single-tile job above.

The FP16 workload checks the same four shapes in both shared linear and
private UBWC storage at every cap. The fixture uses the full clear area.
The expected number of tile rows per pass is one for 256×320, two for
448×448 and 384×448, and three for 448×640. Require eight layout and
plan rows, 96 timed rows, 16 totals with `bad=0`, and 1,008 checked
images including warm-up. The plan row states the expectation. In each
completed command buffer `arcturusSmallTiles` counts actual fast passes
and `arcturusSmallBlocks` counts their tiles. The measured `small_tiles`
and `blocks` pairs both follow N=1,8. A two-row hit must give
`small_tiles=1,8 blocks=2,16`, for example. Off, clear-only, forced
sysmem and shapes exceeding the cap require zero in both counters.

| FP16 policy | checked | hits | blocks |
| --- | ---: | ---: | ---: |
| Off at any cap | 224 | 0 | 0 |
| On, max 1 | 224 | 126 | 126 |
| On, max 2 | 224 | 378 | 630 |
| On, max 3 | 224 | 504 | 1008 |

The above counts exclude 12 untimed `fixed seam` rows, two per multi-row
shape and layout. Each uses a single command buffer. A scissored draw
writes pixel coordinates, a changing tag and a clear border. The next
pass immediately samples that texture one pixel diagonally away, with
clamped edges and permuted channels. The second trial reverses direction
and reuses the same textures. The CPU checks every half-float byte of
both images against independently computed values. Require `bad=0` in
every row, `passes=2 blocks=4` or `passes=2 blocks=6` on hits, and
`passes=0 blocks=0` otherwise. A missing counter, incorrect route or
pixel mismatch fails the run. Require `PASS done fill v=fixed16` for
each PID. The host `test_glass.c` checks counts and deliberate byte
errors on either side of the seams, at the outer edges and across tags.

### Small single-tile comparison

Run `rc.fill-fixed-tile` with the same process permissions and counters.
It uses the normal framebuffer policy (leave boot overrides off), keeps
`metal_small_clear=0` and `metal_sync_prog=1024` fixed, and alternates
the two orders across formats. For a single process, for example, use

```sh
ARC_ARGS="metal_perfctr=ArcFetch metal_sync_prog=1024 metal_small_clear=0 metal_small_tile=1" /hakios/bin/ArcFetch --fill fixed16
```

An explicit `metal_small_tile=0` or `1` in the job selects only 1 and 8
passes. Both formats now check 448×448 and 256×320 in shared linear and
private UBWC layouts. The warm-up and six timed rounds retain the same
colours and partial quad as the full schedule. For each submission,
`arcturusSmallTiles` on the completed buffer must return exactly the
number of passes taking this path. A missing selector or an unexpected
count fails the run. Expect `small_tiles=1,8` only for enabled draws
that fit (both BGRA8 shapes and 256×320 RGBA16Float). Off, forced
sysmem, clear-only and 448×448 RGBA16Float must show `0,0`. Zero says
nothing about which fallback ran.

Require four layouts, eight totals with `bad=0`, 504 checked outputs,
`small-tiles checked=112` including warm-up and PASS per process.
Expected hits in job order are 0, 252, 126, 0. Compare the two
`median_us` values for N=1,8 against like-for-like vendor batches at
matching clocks. Each round reports the corresponding `us`, `MHz` and
`small_tiles` pairs. The separate `slope_us` is the median of the six
paired differences (time for eight minus time for one, divided by seven).

### Manual A650 recovery check

**Lab device only.** The middle step deliberately hangs the GPU. It can
freeze the display and force a reboot. Save work first. Keep an independent
console and a way to reboot available. Use one fresh boot, the matching
kernel and Metal plug-in, with no previous GPU fault. Never install this
test in an rc job, trigger it in the background or retry it in a loop.
Stop on any missing evidence, unexpected result or second hang.

Record one continuous log including ArcFetch, ArcturusEngine, gpu-recover:
and backboardd. Include ArcFetch and backboardd in the Metal process list
and enable `metal_fps=1`. Before the control, boot with exactly one
`adreno_recover=1` token. Leave register overrides out of the boot arguments.
Use a foreground shell with ARC_ARGS unset. Confirm the recovery-enabled
kernel is installed. The app reads the boot request, which by itself
cannot establish that the kernel implements recovery.

1. **Control.** Check that backboardd presents frames during a gesture.
   Note its PID and run the unmodified workload. Use exactly this command
   again after recovery.

```sh
unset ARC_ARGS
/hakios/bin/ArcFetch --fill fixed metal_perfctr=ArcFetch
```

Require exit 0 and `PASS done fill v=fixed` with the eight layouts and
16 `bad=0` totals above. No `metal_regs:` line should appear for this PID.

2. **One fault.** With the flag off or unreadable the command must print
   `SKIP recovery` and exit 77 before calling Metal. Duplicate or malformed
   flags, a missing final confirmation or an inherited ARC_ARGS also skip.
   Never try the fault on an older ArcFetch binary. Check the build first.

```sh
/hakios/bin/ArcFetch --fill fixed metal_perfctr=ArcFetch+metal_fb=gmem:ArcFetch+metal_regs=8e07:8/8 --recovery-once
printf 'one-shot exit %s\n' "$?"
```

This selects only the first 64×64 shared BGRA8 draw from the warm-up.
No later batch is submitted. Before continuing, require all of these
records for the same new PID N, exactly one reset, and exit 76.

```text
ArcFetch[N] recovery boot adreno_recover=1
ArcturusEngine[ArcFetch N]: metal_regs: 1 taken of 8e07:8/8
ArcFetch[N] recovery submit size=64x64 draw=1 n=1 tag=2
gpu-recover: pid=N name=ArcFetch fence=F sent=S run_us=R stage=ready pause_us=P strikes=1
ArcFetch[N] recovery callback status=5 metal=1 code=2 timeout=1
ArcFetch[N] recovery observed timeout only
```

Record the fence, sent fence, run time and pause from the actual kernel
line. Exit 76 means only that the completion handler and the finished
buffer reported `MTLCommandBufferErrorTimeout` in the Metal error domain.
An ordinary completion, another error, no callback within 20 seconds,
the app watchdog, missing driver record or a different culprit all fail.
A skip cannot establish recovery. There is no PASS line for the fault.

3. **Fresh process and window server.** On that same boot repeat the exact
   control command with no override. Require a third PID, exit 0, all
   control checks above and no further gpu-recover line. Move the UI and
   confirm the display updates. Require the original backboardd PID and
   two new `ArcturusEngine[backboardd PID]: fps:` intervals with positive
   presented frames and command buffers. The first interval can straddle
   the fault. Reject a reboot, process restart, static screen or stale log
   replay even if ArcFetch passes.

Host gate test from this directory, with no Metal submission or device
access, uses `cc -std=c11 -O2 -Wall -Wextra -Werror test_recovery.c -o /tmp/test_recovery && /tmp/test_recovery`.
It covers argument and boot-token rejection and the selected warm-up trial.

### Glass control words and framebuffer bytes

Run `/hakios/bin/ArcFetch --glass-check` with the matching plug-in. The
process selects `ARC_ARGS=metal_glass_fold=ArcFetch` before opening its
device. An inherited conflicting value, disabled specialisation or a
missing probe causes failure. No global boot argument is needed.

A synthetic, seeded rounded-box fragment uses the same 288-byte block,
four-observation mask, asynchronous specialiser and shorter-program check
as the compositor. Only the probe admits the short fixture. Each pair
renders to separate cleared 128×96 BGRA8 textures. A pipeline-local switch
forces the unspecialised program even on a hot key. The first two keys
can wait up to 500 draws each for a hit. The next two draws reuse the keys
with different position, radius and colour beyond byte 255. The last pair
binds an ordinary buffer at slot 1 with exactly the bytes of a hot key.

Require `PASS glass-check 5/5`. All five rows need `base=0 diff=0 bad=0`.
Rows 0–3 require `hits=1` and row 4 requires `mutable=1 hits=0`.
`diff` counts pixels differing between arms. `bad` counts pixels where
either arm differs from an independent integer reference, including
alpha. Missing specialisation, completion errors and any differing byte
fail the run. The global 120-second timeout still applies. A passing
fixture checks the mechanism. It cannot certify all system shaders.

### A650 key stack (ArcFetch --fill key)

Run the two commands in `rc.fill-key` as separate processes. The defaults
in ArcFetch request GMEM, perf counters, no program-change wait, the normal
512 ordering policy and 256-word wave policy. The split argument enables
the layout query used to check UBWC. No split trial is submitted. The
second process additionally clears only the SINGLE_PRIM_MODE bits via
the existing ArcFetch register test. Require one override accepted. Its
pixels may be wrong. Only use its time to compare with fetch. Changing
512 to 516 would insert extra invalidations as well.

Each command measures a 1080 by 2400 private BGRA8 target at 670 MHz.
The run prints six counter pairs after a warm-up and the median of each
column. Divide rasterized area by CP cycles for pixels per cycle. All
ordered cases compare every byte of every final target against integer
source-over after the last repetition, including the untouched area.
The seed, explicit snapshot, final readback and CPU check are untimed.

| Compare | Variable |
|---|---|
| fetch / fixed | Shader fetch vs fixed source-over with the same alpha and layer colours |
| per, lin, xy, perxy, linxy / fetch | One perspective or linear varying, fragment coordinates, or both. Compare the corresponding fix case to fixed as well |
| tex1, tex3 / xy | One or three bilinear taps of one texture |
| snap1, snap3 / tex1, tex3 | Sample an immutable copy of initial c0 instead of a separately rendered identical image. Never bind the changing output as a sampled texture |
| multi3 / tex3 | Three separate textures in place of three bindings of one |
| alu5, alu50, alu200 | One program with a runtime count of five dependent FMAs per iteration. Loop overhead is included |
| spread / stack | Five passes of twenty disjoint vs four groups of five overlapping draws each. One screen cannot hold all 100 disjoint squares |
| large / fetch | Five 468 by 468 squares vs twenty 234 by 234 squares, five layers each |
| deriv, kill0 / xy and kill50 / kill0 | X derivative, live discard branch, and dropping half the pixels |

Every arm covers 5,475,600 raster pixels before discard. Coordinates and
varyings split a square into quadrants. Compare the fetch/ordinary ratios
to distinguish interpolation overhead shared by both. A useful run needs
both final lines (26 ordered and one timing-only), no errors, and counter
cycles divided by microseconds near 670 in all repetitions. The host
reference is checked by compiling and running test_key.c with a C11 compiler.

### UV interpolation versus fragment position (ArcFetch --fill xy)

Run `rc.fill-xy` with the same 670 MHz setup as the ordered key stack.
The command also accepts `--fill xy` without a settings argument. It keeps
the ordered GMEM policy and requires compressed private BGRA8 surfaces.
Keep `ArcFetch` in the recorded log. This command is separate from
`--xy-check`, which checks sample locations.

Both variants use the key grid, five layers and 5,475,600 raster pixels.
They fetch the destination, use the same centre position to tag quadrants
and take one linear LOD-zero sample from the same immutable striped image.
Each box has independent scale and offset per axis. The i variant evaluates
the affine function at vertices and interpolates at pixel centres. The x
variant evaluates it at the fragment position using constant-buffer values.
The second group adds another independent UV pair whose squared components
feed red and green. It still samples only once.

Each group warms both pipelines once and runs six pairs. The first variant
alternates i/x, swapping targets. Resets and full-frame readbacks are outside
the timed GPU submissions. Each pair reports microseconds, CP cycles and
the signed saving i minus x. The three total columns are separate medians,
including the median of the six paired savings. Check cycles per microsecond
on each arm before comparing. A warm-up or a clock change can skew a pair.

Require `PASS xyfill groups=2 pairs=12` and all twelve pixel checks. The
RGBA maxima and channel counts cover the full frame. Each pixel contributes
at most once to diff, even when multiple channels differ. Rows and columns
count changed pixels in the 5 by 4 grid. The TL,TR,BL,BR strip has 4,680
pixel centres on its shared diagonal across the grid and 9,320 immediately
beside it. The seam, near, rest and outside counts partition diff. A channel
error over one code or any difference outside the boxes fails. An independent
blue and alpha check also catches missing writes on the reference arm.

Run the host checks with
`cc -std=c11 -O2 test_xy_fill.c -lm -o /tmp/test_xy_fill && /tmp/test_xy_fill`.
These verify the input coordinates and pixel accounting. Compiling MSL and
measuring interpolation and sampler rounding require the target device.

### Reusing an unchanged target (ArcFetch --fill same)

Use `rc.fill-same` and keep `ArcFetch` and `same-skip:` lines. The command
without a settings argument sets the same three process options. The
probe selects system memory rendering and verifies UBWC for every private
shape target. Each target is a standalone 448 by 448 RGBA16F texture with
one slice, mip and sample. Each draw clears the target, draws a four-vertex
strip and stores it. A separate GPU blit reads every pixel back for a
binary16 comparison, including the clear border.

Require `PASS samefill cases=13 pairs=6`. A cold draw must miss. Four
identical draws and a change to byte 31 between two live constant fields
must hit. Each remaining trial must miss. The trials change a live
constant byte, a vertex byte, the clear colour, a function constant,
the target or the command queue. Other trials insert a clear-only pass,
a texture blit, a CPU overwrite or a volatile/empty purgeability request.
The CPU trial uses a shared texture and checks exclusion before and after
replaceRegion. The three overwrites must also produce an all-zero image
before the tested draw. Previous submission failure is exercised in the
host engine tests. This executable never requests a GPU failure.

The timing group warms twenty distinct targets and requires every enabled
trial to skip twenty shapes. A common 16 by 16 clear-only pass keeps the
counter interval measurable. Six pairs alternate off/on and on/off.
Each disabled trial invalidates the old versions, so a separate untimed
enabled submission redraws the targets before the next hit. Readback and
pixel checks are also outside the measured commands. The total reports
the medians of the two times and the six paired off-minus-on savings.
Check cycles per microsecond on both arms. The geometry and shader here
are synthetic and the GPU interval excludes CPU key construction.

Check the input bytes, independent pixel reference and hit-count assertions
with `cc -std=c11 -O2 test_same.c -o /tmp/test_same && /tmp/test_same`.
The executable still needs a device run for MSL compilation and hit checks.
