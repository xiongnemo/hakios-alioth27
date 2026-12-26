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
