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

## Measure display link and Metal cadence

Build a separate variant of the same bundle with `ARC_UI_FPS=1`. It sets
`CADisableMinimumFrameDurationOnPhone` in its own Info.plist only. Use a
new output directory. The normal UIKit build and `ARC_UI_PROBE=1` are
separate controls. All three UI probes are mutually exclusive.

```sh
OBJ="$fps_obj" ARC_UI_FPS=1 bash "$check/build.sh"
bundle=$fps_obj/arc-check/ArcCheck.app
python3 -I -B "$check/system_image.py" "$base" "$bundle" --predict
```

Use that bundle in a fresh RAM test image as described above. Use the
`rc.fps` job alone, with the same display and GPU settings as the working
UIKit test. Keep `metal_procs=ArcCheck keep_words=ArcCheck` in the argument
list. Leave the app in the foreground until `END fps PASS`. Then run

```sh
python3 -I -B "$check/verify.py" "$log" --mode fps
```

Each phase creates its own CADisplayLink. Request 0 leaves its preferred
range alone. Requests 60 and 120 set the minimum, maximum and preferred
values equal. All three phases warm up for one second and count callbacks
for exactly six seconds each. The request targets are unspecified (0),
360 and 720 callbacks. The main thread records monotonic arrival times
and returns without waiting for a drawable. A serial worker changes the
clear colour and requests presentation of a CAMetalLayer drawable for
each accepted tick, with up to two commands outstanding. The next phase
waits for all the previous completion handlers.

| Record | Meaning |
| --- | --- |
| `FPS screen` | UIScreen's reported ceiling, drawable dimensions, power state, the app's Info.plist setting and the integer policy in its environment (−1 if absent). |
| `callbacks`, `callback-us` | Actual arrivals in the window and their wall-clock intervals from CACurrentMediaTime. |
| `link-stamp-us`, `link-target-span-us`, `link-duration-us` | Deltas of CADisplayLink.timestamp, targetTimestamp minus timestamp, and the duration property. |
| `link-gaps`, `extra-link-slots` | Count of gaps and estimated extra intervals on the link timeline. Divide successive timestamps' difference by the previous target span, round to the nearest integer and subtract one, clamping at zero. A change of policy can contribute here. |
| `busy`, `nil-drawable` | Ticks skipped at the in-flight limit and unsuccessful drawable requests. |
| `submitted`, `completed` | Commands from the measured callbacks, including the tail after the window drains. An error or drain timeout fails the phase. |
| `submit-in-window`, `complete-in-window` | Subset of those commands submitted or completed before the six-second deadline. |
| `callback-to-commit-us`, `commit-to-handler-us` | Lag before commit and delay until a successful completion handler. The latter includes scheduling and queueing. |

Intervals report nearest-rank P50, P95, P99 and maximum. A pass verifies
measurement coverage and consistency. A 120 request can yield 60 callbacks
per second and still produce a valid measurement. These counters do not
measure panel scans, physical dropped frames or GPU execution time alone.

For a controlled comparison, hold the panel configuration and `fb_hz`
fixed. Start without a policy override. Try each rule in a separate run.
The kernel recognises one `exec_env` rule, which replaces any existing
rule. Confirm delivery with the corresponding `exec:` records.

| Question | Optional argument |
| --- | --- |
| Does the app process respond to the policy? | `exec_env=ArcCheck:CA_FRAME_RATE_POLICY=2` |
| Does the window server respond? | `exec_env=backboardd:CA_FRAME_RATE_POLICY=2` |
| What happens when the app, window server and shell share it? | `exec_env=backboardd,SpringBoard,ArcCheck:CA_FRAME_RATE_POLICY=2` |

Test an advertised `fb_hz` change in a separate comparison. It changes
the timing published by MiniIOMobileFramebuffer and the fallback timer.
When the panel scan is available, the driver's notification schedule uses
the observed panel period. Confirm physical refresh independently.

## Compare commit paths at the same requested rate

Build the optional comparison client in its own directory. Use the same
bundle and `rc.fps` launch job for both boots. Keep the app in front through
`END compare PASS`. The viewport, layer, in-flight limit, colour sequence and
display link request stay the same throughout the test.

```sh
OBJ="$compare_obj" ARC_UI_COMPARE=1 bash "$check/build.sh"
bundle=$compare_obj/arc-check/ArcCheck.app
python3 -I -B "$check/system_image.py" "$base" "$bundle" --predict
```

Use the system image procedure above. Set `metal_procs=ArcCheck` and
`keep_words=ArcCheck`. Keep graphics, display and backboardd queue settings
fixed. Use ordinary app queue settings on boot one. Enable caller submission
for ArcCheck as well on boot two, leaving the QoS option off. Check the
backboardd setting independently in the boot log. Capture the full loader
log as soon as the job finishes. For each boot use a new CSV path.

```sh
python3 -I -B "$check/compare_frames.py" "$baseline" --csv baseline.csv
python3 -I -B "$check/compare_frames.py" "$enabled" --caller --csv enabled.csv
python3 -I -B "$check/compare_frames.py" "$baseline" --pair "$enabled"
python3 -I -B "$check/test_compare_frames.py"
```

Each boot runs A (`commit`), B (`enqueue` immediately followed by `commit`)
and C (`commit`) in one process. Each phase requests 60 callbacks per second,
warms up for one second, samples six seconds and drains both the worker and
the completion handlers. The target of 360 provides a reference. A pass
checks data integrity and the same minimum coverage as the cadence probe.
Compare B with both A and C in each log, then compare the changes between
boots. A shift between A and C indicates drift over the course of the run.

`--caller` requires `queue: caller=1 qos=0` from the same PID and a
`queue: caller submit` record during B. Driver records apply to the whole
process and only the first four submissions have markers. If the markers
are exhausted before B, the path remains unconfirmed. The baseline check
rejects an observed enabled mode or caller submission in ArcCheck.

The client prints raw ticks only after sampling. Each phase's numbered
blocks encode a zlib-compressed array of little-endian 64-bit columns in
base64. Missing, damaged or conflicting blocks invalidate the capture.
CSV records include warm-up (`measured=0`). Times are monotonic microseconds.
`stamp`, `target` and `duration` come from CADisplayLink. `acquire` and
`acquired` bracket `nextDrawable`. `enqueue` is its call time in B, `submit`
is the time just before `commit`, `returned` is just after it, and `complete`
is the handler entry, which can precede `returned`. Zero means the call did
not occur. Result codes 1, 2 and 4 mean busy, nil drawable and completed.
The host recomputes counts from the raw records and reports nearest-rank
P50/P95/P99/max for measured ticks, including any completion tail.

`--pair` validates both complete loader logs before printing any results.
F2 is the baseline, F3 the caller-enabled run. It checks the reported device
and display settings match and rejects identical raw samples across boots.
A kept prefix and ring suffix need at least one record in common. A log
that contains only phase totals lacks the timestamps needed to verify them.
For each phase the table shows both values and F3 minus F2. `drain-us`
measures the positive overrun of the last recorded acquisition, commit
return or handler past the deadline, or zero if all three stayed inside.
A warm-up callback remains outside the counts even if its command finishes
in the window. Verify the backboardd and other boot settings independently
before interpreting any difference.

On alioth, add `--check-boot` to the paired command to verify the loader
options and the compositor's queue mode as well. Use the default selection
for F2 and exactly `metal_inline=backboardd,ArcCheck` for F3. The check
expects one numeric loader epoch on each boot, identical remaining arguments
in order, and one backboardd process reporting caller submission with default
worker priority per boot. The command does not print the command lines.
Compare the image, kernel and loader hashes separately.
