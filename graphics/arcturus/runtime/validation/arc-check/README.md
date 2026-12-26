# ArcCheck for the K40

ArcCheck makes two independent clients of the system Metal framework. Both call
`MTLCreateSystemDefaultDevice` and expect the K40's A650 Arcturus name. Neither
links the engine directly. The console executable needs no UIKit launch.

## Local build and small-image test

Use the same local SDK and environment as `darwin/userland/arcturus.sh`.
From the repository root, set `OBJ` to the desired local output directory.

```sh
check=$PWD/graphics/arcturus/runtime/validation/arc-check
bash "$check/build.sh"
EXTRA_BIN="$OBJ/arc-check/ArcCheck" RC_JOBS="$check/rc.jobs" bash darwin/userland/root26-darwin.sh
```

The last command rebuilds the small image in the selected test workspace.
Keep the run's other environment variables, including its setup and board
settings. If the run already has extra binaries, append this one to the list.
For an existing job sequence, add the two lines from `rc.jobs` only once.
The delay starts when the job runner reaches that line.

Use a Metal-enabled system image and GPU firmware. Set
`gpu=1 metal=1 metal_procs=ArcCheck keep_words=ArcCheck`. Append ArcCheck to
existing comma-separated lists and remove it from `metal_not`. A binary in
`/hakios/bin` requires the process list even when `metal_apps=1`.
Use a 600 s cap and stop when the result appears. Check a single run's log:

```sh
python3 "$check/verify.py" "$log"
```

The two render passes clear a private BGRA8 texture to yellow then cyan.
A blit copies each into a shared buffer. The test compares 2,079 pixels per
pass, skipping the four padding bytes on each row. The compute test compiles
a small Metal kernel from source and checks 1,024 words in 64 groups. A
compiler service failure shows up as `FAIL compute-library`. To isolate
clear/blit, omit `--compute` from the job and use `verify.py --mode clear`.
A skipped computation cannot pass the normal test. Missing end markers,
including an interrupted compilation, fail verification.

Give the verifier the whole loader log. The first ring may contain only
the last steps, followed by saved lines that repeat them. The verifier
checks each replay separately and can match an overlapping saved prefix
and ring tail. It rejects missing evidence, explicit failures, mixed PIDs
and multiple boots. Avoid adding broad log filters to the 96 KiB saved
buffer. Once full, it can miss commands later in the run.

## Draw and read back triangles

Use the console binary above with the separate draw job. Keep the same
device selection, existing extra binaries and boot settings. Use one job
per run. No UIKit installation or network access is needed.

```sh
EXTRA_BIN="$OBJ/arc-check/ArcCheck" RC_JOBS="$check/rc.draw" bash darwin/userland/root26-darwin.sh
python3 -I -B "$check/verify.py" "$log" --mode draw
```

The job runs `ArcCheck --draw`. A single `newLibraryWithSource` compiles a
vertex and a fragment shader. One render pipeline draws 31, 32 and 33
triangles in separate passes on a private 1536 × 448 BGRA8 target. Each
pass has its own command buffer, a Depth32Float attachment cleared to 1,
and a blit to a shared buffer filled with a sentinel before submission.

The color target alone uses more space than one A650 GMEM tile. A height
below 512 keeps the engine's large-target heuristic from lowering the
default 32-draw threshold. The pixel check is valid for both sysmem and
GMEM. Establish which path ran with the driver's own counters.

For each pass the test checks the blue border outside an inset viewport,
the filled and empty halves of a grid of cells, and half-alpha red over
blue. Opaque cells swap red and green on successive passes so that stale
data fails. Only the blended red and blue channels allow one UNORM step
of rounding. Cell edges and diagonals have a two-pixel exclusion band.
In pass three a yellow triangle behind the first triangle must fail the
depth test in the overlap and remain visible on the other side.

A successful log includes three `PASS draw-blit completed` lines and
three `PASS triangles` lines, with 620736, 620736 and 619738 checked
pixels respectively. The last reports `depth-rejected=3520 far=3376`
before `END draw PASS`. The first bad pixel is logged with coordinates
and expected and actual BGRA words. A timeout or a missing pass fails.

To exercise the vertex and pixel fixtures on a host without a device,
compile and run `test_draw.c` as C11. It rasterizes the actual triangles
in software and checks that deliberately damaged pixels are rejected.
The host test below also compares those counts with the log verifier.

## Add the UIKit bundle to a RAM test image

Use `--predict` for the expected SHA256 without saving a second image. Compare
it with the copy before a run. Leave the input files and the source image's
modification time unchanged between calls. Omit both switches for a quick
space check.

The system image's existing `/Applications` directory is scanned at startup.
Use a fresh RAM boot without a persistent LaunchServices database. The
following Linux host commands require a C compiler, zlib, libcrypto, ldid,
and apfsprogs' apfsck on PATH. Keep all images and SDKs local.

```sh
bundle=$OBJ/arc-check/ArcCheck.app
python3 -I -B "$check/test_image.py" "$bundle"
python3 -I -B "$check/system_image.py" "$base" "$bundle" --predict
python3 -I -B "$check/system_image.py" "$base" "$bundle" --output "$candidate"
RC_JOBS="$check/rc.ui" bash darwin/userland/root26-darwin.sh
```

Set `base` to the original unsealed, unencrypted `mkapfs.py` System test
image. Set `candidate` to a **new** path. Leave room on the host for one
additional copy of the base image. The command without `--output` computes
the entire APFS transaction in memory to check for sufficient blocks. It
creates no image. With `--output`, the tool merges those blocks into one
sequential copy. Only after `apfsck -cw` and a byte comparison through the
independent Python APFS reader does the new path appear. Existing destinations
and previously present apps are refused. The source stays read-only.

The same helper accepts other small, self-built `.app` directories with a
code directory, an executable, an Info.plist and optionally nested resources,
up to 1 MiB combined. No symlinks. Available APFS space can impose a smaller
limit. This packages files only. Signing and device policy still determine
whether LaunchServices can register and open them.

## Foreground and resume

Run the candidate system image with the new small image on a passcode-free
test screen. Keep `gpu=1 metal=1 metal_procs=ArcCheck keep_words=ArcCheck`.
Use only the UI job for this run. It swipes up after 180 seconds, asks
SpringBoard to open `com.hakios.ArcCheck`, then returns home and reopens it
after 120 seconds. Capture the screen every 30 seconds. The executable
reports first activation, background transition and reactivation. A new
process on the second launch fails the resume check.

```sh
python3 -I -B "$check/verify.py" "$log" --mode resume --shots
```

Use a final `k27-*-run.log` with the runner's unmodified `-shot-*.png` files
beside it. The check requires a green field and then a blue field from
that run in addition to the ordered GPU markers. Use `--mode ui` for a
single foreground launch without checking screenshots. If only the
rwtouch request is logged, check registration and launch errors before
investigating the GPU. SpringBoard's FBSSystemService path logs an open
request before the application has started. Require the application's
own markers to confirm launch.

The system path exercises the explicit process list. To test automatic
device selection separately, install the app through a supported user
application workflow, enable `metal_apps=1`, and omit the ArcCheck process
override. Keep the same resume and screen checks.

## Diagnose a stale status label on resume

The worker writes the final GPU result before it queues the UI update.
A green field followed by a blue one proves a visible change to the Metal
layer. To check the overlaid label separately on either build, run

```sh
python3 -I -B "$check/verify.py" "$log" --mode resume --check-label
```

The check compares the last green frame before the transition with the
last blue frame. The first green frame can still show Testing while the
compiler works. It isolates three groups of white marks across the centre
strip, aligns them and compares their shapes. The two outer groups must
match closely and the middle one must change. Blank fields, a translated
copy of the same label and frames from different phases fail. This checks
a visible difference only. It cannot determine what the text says.

For more evidence, build with a **new** local output directory and add the
diagnostic bundle to a fresh test image using the procedure above.

```sh
OBJ="$probe_obj" ARC_UI_PROBE=1 bash "$check/build.sh"
bundle=$probe_obj/arc-check/ArcCheck.app
python3 -I -B "$check/system_image.py" "$base" "$bundle" --predict
```

Use the same resume job and keep the ArcCheck log filter. The diagnostic
build retains one label across both activations. It observes the label's
text drawing method and adds a solid Core Animation layer independent of
the Metal drawable. At the main queue's result update the square moves
from red on the left to yellow on the right. Check this independently with

```sh
python3 -I -B "$check/verify.py" "$log" --mode resume --check-layer
```

Both switches imply `--shots` and can be combined. To narrow down a
failure, inspect the process's `UI` records in the same capture.

| Evidence | Interpretation |
| --- | --- |
| `callback` with the expected cycle and `main=1` | The worker's completion reached the main queue. A different current cycle suppresses the stale update. |
| `assigned` with `match=1`, then `committed` | The label model contains the requested text and the explicit transaction returned. |
| `completion` and `later` | Core Animation called the completion handler and the main queue ran again. A missing presentation layer gives `unknown`. Screenshots remain the evidence of display. |
| `draw` with the new text | The label subclass returned from UIKit's text drawing method. Without this record, check log truncation and label invalidation. |
| New square, old glyph, new text drawn | Examine the label backing surface and its reuse by the compositor. The independent layer did update. |
| Both overlays stale after commit | Check the wider layer transaction and composition path. |

The diagnostic build does not request an extra redraw, take a snapshot or
force a flush. A subclass or an explicit transaction can affect UIKit
behaviour. Repeat the label check with the ordinary build as a control.

## Stock application tour

Set `RC_JOBS` to `rc.tour` in the small image. Use a configured RAM boot
with `gpu=1 metal=1 metal_fps keep_words=open:,[Calculator,[Preferences,ci-overlay,rwtouch`.
Allow 600 s and take a screenshot every 30 s. The job swipes up, asks
SpringBoard for Calculator, switches to Settings, scrolls its list,
returns to Calculator and goes Home. It leaves permission alerts alone.

Run `python3 -I -B "$check/tour.py" "$log"` on one final log. The launch
check only establishes that SpringBoard accepted those requests. Confirm
the views, scrolling and return to Home in the screenshots. To require
device creation and command buffers from each app itself, also use
`--require-app-gpu`. System composition can run entirely in backboardd.
A missing app log leaves that app's GPU work unconfirmed. Run
`python3 -I -B "$check/test_tour.py"` for the parser tests.
