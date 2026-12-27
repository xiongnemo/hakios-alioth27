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
