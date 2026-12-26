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

## Foreground and resume

`$OBJ/arc-check/ArcCheck.app` is a local UIKit bundle with an ad hoc executable
and no special entitlements. For the foreground test, deploy it as an app
using the test system's normal local installation process. The small-image
command above only runs the console binary. For this separate run omit the
console job. For an installed app under the user application containers, test
with `metal_apps=1` and **without** the ArcCheck process override to exercise
normal device selection. For a system app, retain the process override.

For an unattended test on a passcode-free lock screen, select `RC_JOBS="$check/rc.ui"`.
It swipes up after 180 s, opens the bundle by identifier 10 s later,
then returns home and reopens it after 120 s. Confirm a green field on the
first activation and blue on the second, with the cycle number incremented,
and run `verify.py --mode resume` on the log. This requires the same process
across both cycles. Use `--mode ui` for a single foreground launch.
Command completion only confirms a presentation request. The two visible
frames need screenshot or panel confirmation separately.
