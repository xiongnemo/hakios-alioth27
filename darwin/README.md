# Darwin user space

What Darwin 26 and 27 need to run on a Qualcomm phone. It is in two directories:
- `darwin/userland/`: small libraries inserted into a few of Darwin's processes, the Metal plug-in's build, and the
  scripts that build the small image;
- `darwin/tools/`: the tools that make Apple's arm64e code runnable, build the system image and put it on the phone.

Darwin itself is not here: it is unpacked on your machine from Apple's IPSW.

For the App Store catalog, use the [tested `STORE_CONF` settings and ramdisk command](../tools/sapd/README.md#app-store-catalog).

**What the scripts need.** Everything for a boot of Darwin 27 is built from this repository, with:
- the kernel built first (`kernel/build.sh`): `darwin/userland/env.sh` takes the cross compiler from it;
- theos, for the iPhoneOS 16.5 SDK and `ldid`;
- an unpacked IPSW (`darwin/tools/unpack.sh`).

Four older pieces of the renoir work still need the team's unpublished tree, `darwin-renoir`: `mesa26e.sh`,
`gl26.sh`, `root26.sh` and `boot26.py`. The "Needs" columns say which is which.

`IOS` is the unpacked IPSW (`rootfs/`, `cryptex/os/`, `cryptex/app/`, `dyld/`, `var.skel`, `DeviceTree.bin`).
It defaults to `ios27/` beside the repository. The images and the launchd jobs are written into it, and
`OBJ` (default `$IOS/obj`) holds what is built for it.

## `darwin/userland/`

| File | What it is | Inserted into / used by | Needs |
| --- | --- | --- | --- |
| `env.sh` | What the scripts share: `IOS`, `OBJ`, `BOARD`, `LDID`, the user-space sources of the first generation (`userland/userland`), the cross compiler, `pacstrip` (built when missing). | Every script below | The kernel built. |
| `inject_backlight.c` | `libhakios-backlight.dylib`: tells SpringBoard that a display-mode change is complete (no display driver does), makes the idle timer's timeouts a day longer (boot-arg `idle_timer=1`: as Darwin has them), and has the panel follow the mode through `hw.backlight.power`. | SpringBoard | Built by `inj26.sh`. |
| `inject_brightness.c` | `libhakios-brightness.dylib`: the brightness slider and the Auto-Brightness switch, to the kernel's `hw.backlight.level` and `hw.backlight.auto`. | SpringBoard, backboardd, Preferences | Built by `inj26.sh`. Does nothing where the kernel has no backlight (`backlight=0`). |
| `inject_capture.c` | `libhakios-capture.dylib`: the flashlight's server (`FigFlashlightLocal`) given a device and stream of ours whose torch level goes to the kernel's `/dev/hakios-torch`; the capture stack's device vendor made with the first generation's capture device (`camera_device.c`, `camera_isp.c`, with the iPhone 11's stream formats: `HAKIOS_IOS27`), whose frames come from `/dev/hakios-camera`; and what the capture graph asks of an iPhone's ISP refused or passed by. | cameracaptured | Built by `inj26.sh`. `torch=3` for the flashlight; `cam=5`, `metal_procs=cameracaptured` and `camera-*.tab`/`.isp` in `firmware/BOARD/fw/` for the camera. |
| `video_encoder.c` | `libhakios-video.dylib`: the encoders for movies and HEIC pictures. The phone's video unit for H.264 and HEVC where the kernel offers it (`/dev/hakios-video0`), and Apple's own HEVC encoder in software, which Apple's registration leaves out. | Every program that encodes, by VideoToolbox itself: it opens `/System/Library/VideoEncoders/H264H7.videoencoder` as it makes its list, which iOS 27 no longer has, and init mounts `share/video-encoders` there. | Built by `inj26.sh`. `video_encoders=0` leaves it out. |
| `inject_poster.c` | `libhakios-poster.dylib`: Without GPU Metal a new device starts with the collections poster. With GPU Metal the system chooses. For temporary directories during store setup, `poster_tmp=1` reports error codes and `poster_tmp=2` also retries transient creation failures once. Both are off by default. | PosterBoard | Built by `inj26.sh`. The default wallpaper is the one `mkimage26.py` sets. |
| `inject_wallpaper.m` | `libhakios-wallpaper.dylib`: the default wallpaper's stripes, six SwiftUI shape layers, rasterized, so that the window server draws them once into a texture rather than by its path renderer every frame. `wallpaper_raster=0` leaves them alone. | CollectionsPoster | Built by `inj26.sh`. |
| `inject_statusbar.c` | Moves the status bar's leading items past a hole-punch camera at the top left, by the points the board gives. | SpringBoard, as part of `libhakios-sb.dylib`. Also built alone, as `libhakios-statusbar.dylib`. | Built by `inj26.sh`, with the generated `hakios_boards.h`. |
| `heic_vt.c` | HEIC pictures decoded at all: CMPhoto's software path goes through VideoToolbox's tile decoder, which fails here (-12902, every pixel of the picture empty -- the App Store's icons among them); its decode options get `UseVTDecompression`, and a plain VideoToolbox session decodes the HEVC in software. | Every application, as part of `libhakios-statusbar.dylib`; SpringBoard, as part of `libhakios-sb.dylib`; CollectionsPoster (the wallpapers in layers), as `libhakios-heic.dylib`. | Built by `inj26.sh` (CMPhoto weakly linked). |
| `console_log.c` | `libhakios-console.dylib`: the standard error of its program goes to the console, so into the loader's log. | The programs named in `CONSOLE_LOG="NAME ..."` for `root26-darwin.sh`. | Built by `inj26.sh`. |
| `tweak_test.c`, `tweak_test.plist` | `hakios-tweaktest.dylib`: a tweak as a package installs it, to check the tweak path: the tweak loader (`libhakios-tweaks.dylib`, `components/tweaks/inject_tweaks.c`) finds it in `/var/jb/usr/lib/TweakInject` by its filter (Settings), opens it, and it hooks `-[UIViewController viewDidLoad]` through ElleKit's `MSHookMessageEx`, saying each step on the console. The loader opens no tweak with the boot-arg `notweaks=1`, and none in a SpringBoard started after one that did not run 30 s past opening them. | Settings, once a job list has copied both into `/var/jb/usr/lib/TweakInject` | Built by `inj26.sh`; the package manager's prefix in the system image (`components/tweaks/tools/mk-jb.sh`, then `mkimage26.py`). |
| `inj26.sh` | Builds the libraries above and the first generation's (`libhakios`, `libhakios-sb`, `libhakios-app`) and the audio plug-in, arm64e. It puts SpringBoard's addresses for the Darwin build in (`BUILD`), then runs `pacstrip` and `ldid` over each. Output: `OBJ`. | `root26-darwin.sh` | `env.sh`'s. |
| `arcturus.sh` | Builds the arm64e Metal plug-in from `graphics/arcturus/runtime/ArcturusEngineCA.m` and Mesa (`graphics/arcturus/tools/mk-mesa.sh`), then runs `pacstrip` and `ldid` on `$OBJ/ArcturusEngine`. [Metal on the Adreno](../Documentation/metal-plugin.md) | `root26-darwin.sh` | `env.sh`'s, meson, ninja. |
| `root26-darwin.sh` | The small image (`/hakios`) for a boot towards SpringBoard: `init`, `stage0`, the libraries, the Metal plug-in when built, `net_test`, `rwtouch`, the phone's firmware (`firmware/BOARD/fw/`; its `network`, the Wi-Fi passphrase, not with `SHARE=1`, and otherwise an image readable by its owner alone), the lines of `inject.conf`, and what Darwin expects in `/private/var`. Every Mach-O is signed ad hoc. It also makes the launchd jobs from Darwin's own plists. Writes `$IOS/root26-darwin.apfs`, `$IOS/jobs26` and `$IOS/flashboot.apfs` (the RAM disk of a boot whose system image is on the flash). `RC_JOBS=FILE`: the commands the demo job runs. | `mkimage26.py` (the jobs), `bench` (the images) | `env.sh`'s, the IPSW, `inj26.sh` run. |
| `ssh.sh` | An SSH server and a shell for a running Darwin, arm64e: dropbear 2026.94 (keys only, patched by `ssh/dropbear-ios.patch` for a system without `/bin/sh` or `/etc/shells`) with its `scp`, and mksh R59c, downloaded once and checked against their SHA-256. The keys are this machine's `../ssh/` (`authorized_keys`, `ssh_host_ed25519_key`, converted to dropbear's format here), never the repository's. Output: `$OBJ/dropbear`, `scp`, `sh`, `ssh-keys/`. | `root26-darwin.sh`, which puts them into `/hakios/bin` and `/hakios/etc/ssh` (no keys with `SHARE=1`) | `env.sh`'s, curl, a C compiler for this machine. |
| `rc.jobs.ssh` | The server started as soon as Wi-Fi is asked for, the lock screen swiped away, the address in the log. Then `ssh -i ../ssh/id_phone root@ADDRESS`, and `scp -O` for files. Darwin has almost no commands of its own (no `ls`, `uname`): the shell's built-ins (`cat` among them), `ps`, `netstat`, `ifconfig`, `ioreg`, and what is in `/hakios/bin`. `net_test announce en0 5` beside it says the phone's address to everybody every 5 s: a router may not pass a computer's ARP request on to the phone (one on 2.4 GHz asking for one on 5 GHz), and `ssh` then says "no route to host" although the phone is there. | `RC_JOBS=` for `root26-darwin.sh` | `ssh.sh` run, `wifi=1`, a long `BENCH_SECS`. |
| `rc.jobs.haptic` | Gestures Darwin answers with its haptics: Settings' icon held until its menu opens, twice, and the home screen held until the icons wiggle. The audio plug-in's "the actuator plays" lines and the motor driver's "haptic:" lines say what was felt. | `RC_JOBS=` for `root26-darwin.sh` | `haptic=5`, the phone's `aw8697_haptic.bin` in `firmware/BOARD/fw/`. |
| `rc.jobs.torch` | The flashlight as an application reaches it: `torch_test` (built by `root26-darwin.sh`, `torch_test.c`) makes an AVFlashlight, lights it at full and at a quarter for 3 s each, then puts it out, saying each step; `libhakios-capture.dylib` says each level it hands the kernel. | `RC_JOBS=` for `root26-darwin.sh` | `torch=3`. |
| `rc.jobs.unlock` | The default commands, plus a swipe up from the bottom edge 100 s after the start: the home screen. | `RC_JOBS=` for `root26-darwin.sh` | Nothing. |
| `rc.jobs.fps` | Frame pacing with something moving: unlock, the home screen's pages swiped both ways, Settings opened and its list flung under the glass search field, then closed. The display driver's "from one frame to the next" lines and `metal_fps=1`'s give the frame times; with `gpu_log=1 touch_lat=1`, `darwin/tools/frames.py` gives them per gesture. | `RC_JOBS=` for `root26-darwin.sh` | Nothing; the default home screen layout (Settings the third row's second icon). |
| `mesa26e.sh` | Mesa 26.2.5 (softpipe and freedreno, OSMesa) for arm64e: `libOSMesa.8.dylib`. | `gl26.sh` | darwin-renoir (`xnu-env.sh`, `xnu-deps/`, its `mk-mesa.sh` run once), theos, meson, ninja. |
| `gl26.sh` | `libhakios-gl.dylib` and `gl_test` on that Mesa, from darwin-renoir's sources: OpenGL ES for Darwin 26, whose CoreAnimation still had a renderer for it. | The root images | darwin-renoir, `mesa26e.sh` run. |
| `root26.sh` | A small image for the first boots of Darwin 26: darwin-renoir's root tree as it is, with `rc.jobs.ios26-probe`. Writes `$IOS/root26.apfs`. | No other script here. | darwin-renoir (`userland/root`, `mkapfs.py`), `OBJ` filled. |
| `rc.jobs.ios26-probe` | What the first boots ran, to the console: `uname`, `sw_vers`, `ps`, `id`. | `root26.sh` | Nothing. |

A line of the small image's `etc/inject.conf` names a library and the executables that get it. The kernel
inserts it when one of them starts (`kern.exec_inject`). A library that replaces methods finds them by name,
checks their types, and leaves alone what is not as it expects.

## `darwin/tools/`

| File | What it does | Needs |
| --- | --- | --- |
| `unpack.sh` | Unpacks an IPSW into `IOS`: the system volume and both cryptexes (encrypted images opened with `ipsw fw aea`), LZBITMAP files expanded, links 7z leaves empty made again, `var.skel`, the decoded device tree. | unzip, 7-Zip 23 or newer, `ipsw`, a C compiler. |
| `fips26.py` | Puts the HMAC that corecrypto computes over its rewritten code in place of the stored one, so that the FIPS self test at boot passes; then `pacstrip resign`. The values in the file are Darwin 26.6.2's (23G90); another build's are given as arguments. | Python, `pacstrip` built beside it. Its input is the rewritten cache. |
| `select-system.py` | Which files of the system volume an image takes (16.5's rules, applied to 26 and 27). | Python. |
| `leave_out.py` | What a board leaves out of a RAM image besides `--prune` (`mkimage26.py --prune --leave-out FILE`), and whether anything that stays would miss it. The K40's list: `arch/arm64/boot/dts/alioth/ram-image.txt`. | Python. |
| `pull-alioth-firmware.sh` | The firmware the K40's drivers load, from the phone's own Android (root; nothing on it is written) into `firmware/alioth/`. | adb, a phone in Android. |
| `cs35l41_trims.py` | Where the fuses of the CS35L41 amplifiers go, out of `drivers/board/cs35l41_otp.h` (Linux's tables, GPL-2.0-only) into the file the speakers' driver reads, so that they are not in the kernel. | Python. Run by `root26-darwin.sh`. |
| `mkvarskel.py` | The template of `/private/var` with its owners and modes, from a `7z l -slt` listing of the system volume. | Python. Run by `unpack.sh`. |
| `mkimage26.py` | The system image: the chosen files of the IPSW, every arm64e Mach-O through `pacstrip`, the rewritten cache, the launchd jobs and job cache (`LAUNCHDAEMONS=DIR`), the links to the small image's plug-ins. `--min`: a few programs only. `--prune`: smaller for 6 GB of RAM. `--metal`: with the system's Metal libraries. An image above fastboot's 4 GiB - 1 is refused, unless it is `--metal`'s, which is for the flash. | Python, the IPSW with `dyld-strip/`, `$OBJ/stage0`, `pacstrip` built. |
| `darwin-write.py` | Writes a system image into the phone's own partition `darwin`, from Android, and reads it back. It checks the partition against `firmware/BOARD/darwin.json` and the GPT, and writes nothing else. `plan` shows the command without running it. | adb with root on the phone, `firmware/BOARD/darwin.json`. |
| `boot26.py` | Boots renoir from RAM through stock fastboot and darwin-renoir's resident loader. redwood boots with `bench` instead. | darwin-renoir (`recovery/payload.py`, `prebuilt/NAME/resident-usb.img`), a device package with `[boot]`, fastboot. |
| `metal-cache-pull.sh` | Metal's compiled stages off a running phone (the server of `rc.jobs.ssh`), into `$OBJ/metal-cache-seed`; `root26-darwin.sh` puts them into the next small image, where the plug-in looks after its own cache, which starts empty at every boot. | `scp`, the key of `../ssh/`. |
| `frames.py` | Frame pacing while something moves, from a run with `gpu_log=1 touch_lat=1` (and `rc.jobs.fps`): per phase of gestures, the frames a second, the share within 18 ms, the gaps over 50 ms and the GPU time, over the 0.7 s after each gesture. It reads the run's `.live` snapshots too (`BENCH_FOLLOW_KEEP=1`): the log itself keeps only the last minute or two of `tl:` lines. | Python. |
| `ram-budget/` | The measurements behind [Documentation/ram-budget.md](../Documentation/ram-budget.md). Their intermediate files go to `/tmp`; `rootfs_select.py` and the two after it take darwin-renoir's `ios165/select-system.py`. | Python, the IPSW. |

## What depends on the phone

The libraries and the images are the same for every phone. These things are not:

- **Application and scrolling frame rates on alioth (24B119, off by default).**
  `app_120=2` observes third-party applications and extensions. `app_120=1` opts them
  into both minimum-frame-duration exceptions in QuartzCore. The bundle dictionary
  stays unchanged. `scroll_fixed=2` observes UIKit in applications and SpringBoard.
  `scroll_fixed=1` selects its fixed maximum-refresh scroll timer, including deceleration.
  Leave `scroll_rate` out for this test. Both experiments leave initialized decisions,
  unknown builds and explicit application frame limits alone. The single `app-120:`
  line per process reports the original keys, cached decisions, applied bits (1 and 2
  for the two app exceptions, 4 for the fixed timer), and main screen maximum.
  A value of -1 is unknown or absent. Measure actual delivery after finger lift separately.
  Rebuild the kernel, init, and the small image with the statusbar, sb and rate libraries.
  The last library covers app bundles outside the image's program list. Remove the options to revert.
- **Settings scroll cadence on alioth (off by default).** With the matching `libhakios-statusbar.dylib`,
  `scroll_rate=1` observes the scroll view's own smooth-scroll callbacks in Preferences. Each
  `scroll-rate:` line covers eight calls, up to 48 lines. `in` encodes 48/60/80 requests as 4/6/8,
  adaptive 120 as c, fixed 120 as a, a different reason as x and another range as ?. `dt` counts
  120 Hz periods between target timestamps (x for a break). Verify that the calls are eligible
  before comparing with `scroll_rate=2`. Only the latter requests a fixed 120 on the main 120 Hz
  screen for the three lower adaptive ranges with the known scroll reason. `kept` means immediate
  setter readback. Check actual pacing separately. Remove the option to undo the experiment.
- **The status bar's shift:** `[screen] statusbar_leading_shift` of the board file, in points. `inj26.sh` runs
  `tools/boards.py gen` and compiles the generated `hakios_boards.h` into the library. The library finds its
  row at run time by the name in `/chosen/darwin-board`. So it knows the boards whose packages were present
  when it was built; on a board that is not in the table, or gives no shift, it does nothing.
- **The phone's firmware** (GPU, Wi-Fi DSP), from `firmware/BOARD/fw/` into the small image.
- **The boot arguments:** `[boot]` of the board file, which `bench run` reads (`BENCH_CMDLINE` adds or replaces one).
- **Which iPhone Darwin is told it is,** and through that the screen layout: `identity.h`, which `arch/arm64/boot/build.sh`
  makes from the IPSW's device tree (`arch/arm64/boot/mkidentity.py`).

The SpringBoard addresses in `inj26.sh` and the values in `fips26.py` belong to a Darwin build, not to a phone.

## Building and booting Darwin 27

The kernel built and `HAKIOS_DEVICES` as for its build, the phone's files in `firmware/BOARD/`:

```sh
darwin/tools/unpack.sh iPhone12,1_27.2_24B119_Restore.ipsw ../ios27
arch/arm64/tools/pacstrip cache ../ios27/dyld-strip ../ios27/dyld/dyld_shared_cache_arm64e{,.[0-9]*}
python3 darwin/tools/fips26.py ../ios27/dyld-strip \
    AE2C707EB9149A03BA76C9B332CA5C2FBF758191271C221E28EACA40D8065C18 \
    F0BBB5196E13FC74FEF80014965B915B0882AD557535BCAA07E34BA4959771D1
bash darwin/userland/inj26.sh
bash darwin/userland/arcturus.sh                 # for metal=1
bash darwin/userland/root26-darwin.sh            # $IOS/root26-darwin.apfs, $IOS/flashboot.apfs, $IOS/jobs26
LAUNCHDAEMONS=../ios27/jobs26 WORK=../ios27/image-tree-prune \
    python3 darwin/tools/mkimage26.py --prune --metal ../ios27/system27-metal.apfs
DARWIN_WRITE=yes python3 darwin/tools/darwin-write.py write ../ios27/system27-metal.apfs 0     # from Android
./bench enter && ./bench ramdisk ../ios27/flashboot.apfs
BENCH_RAMDISK=../ios27/root26-darwin.apfs BENCH_CMDLINE="root_apfs=ufs_darwin ufs=2 bootcpu=7" ./bench run
```

The two FIPS values are 27.2's; another build's come from the first boot's log ("In variable" and "MAC
generated"). The phone's own steps, and what it runs, are in its package's README.

## Preloading the Arcturus cache on alioth

Use a local RAM volume without `var_store`, the same chip-tagged plug-in, `metal_apps=0 metal_phases=1 arcturus_hud=0`
and the same lock-screen sequence for both runs. Leave user apps closed. For the cold image point
`ARCTURUS_CACHE_SEED` at an empty directory so the builder cannot pick up a previous seed from `$OBJ`.
Set `RC_JOBS` to a local file with this command on one line. The root job waits 360 seconds before copying
the two system users' private directories and the three possible fallback locations.

```text
/hakios/bin/to_bench --wait 360 /private/var/db/arcturus-engine-cache/501 /private/var/db/arcturus-engine-cache/0 /private/var/tmp/arcturus-engine-cache /private/var/tmp/arcturus-engine-cache-501 /private/var/tmp/arcturus-engine-cache-0
```

For a 600 s cold run add `out_mb=64` without `rec_sound`. Check for `hakios-out: /dev/hakios-out takes 64 MB`
and `to_bench: ... so far N files` with a nonzero count. Some fallback directories can be absent. If the
device is full, discard the capture. Before leaving the loader, fetch `$RAW` with `bench out "$RAW"`.
Files use the loader's `oem sound` slot. The capture starts with `RWOUT001`.
Set `GEN` to the eight hexadecimal digits in `cache: chip=0x06050002 generation=...` and `SEED` to a fresh
local path. Rebuild the small image in the original build environment.

```sh
python3 darwin/tools/bench-out.py "$RAW" "$SEED" --seed-generation "$GEN" --chip 0x06050002
ARCTURUS_CACHE_SEED="$SEED" RC_JOBS= bash darwin/userland/root26-darwin.sh
diff -qr "$SEED" "$IOS/root26-darwin-tree/share/arcturus-engine-cache"
```

The seed contains the matching generation's chip-tagged stages and kernels and their raw fold masks.
The default limit is 16 MiB. A truncated record, invalid header or conflicting duplicate stops the import.
Keep the capture, seed and seeded image local.

To extend a lock-screen capture with programs first used during interaction, collect a second
capture after unlocking, opening applications and scrolling. Use the same chip and generation.
The second run can use the first seed. Its writable cache can contain only the extra variants.
Repeat the option for additional captures. Each capture must have matching records. Identical
entries count once toward the combined limit. Choose a new output directory for each merge.

```sh
python3 darwin/tools/bench-out.py "$RAW" "$COMBINED" --seed-generation "$GEN" --chip 0x06050002 \
    --merge-capture "$INTERACTION"
```

Use the combined directory as the next image's `ARCTURUS_CACHE_SEED`. This reuses the local
captures across RAM boots without writing to a persistent phone volume.

For the warm run omit `out_mb`. Check for the same generation and `cache warmup: preloaded N stages (M folds)`.
That count includes files found during the scan. To measure reuse, compare the first `compile phases:` result
for the same process and stage name in each run. Look for `status=compiled` becoming `status=hit`, and compare
`pipeline: render` times for the same name. Count all hits as a fraction of hits plus compiles in the same
time window, with `status=refused` reported separately. Later hits in one run can come from its own cache.

## More

- [Documentation/architecture.md](../Documentation/architecture.md): "Darwin user space", and "What is not in this repository".
- [Documentation/darwin26-boot.md](../Documentation/darwin26-boot.md): what stood between Darwin and its home screen, in order.
- [Documentation/metal-glass.md](../Documentation/metal-glass.md): Metal on the Adreno, and CoreAnimation drawn by it.
- [Documentation/ram-budget.md](../Documentation/ram-budget.md): does the image fit in 6 GB of RAM.
- [Documentation/backlight.md](../Documentation/backlight.md): what `inject_backlight.c` and `inject_brightness.c` talk to.
- [Documentation/porting.md](../Documentation/porting.md), step 7: the user-space side of a new phone.
- [arch/arm64/boot/dts/README.md](../arch/arm64/boot/dts/README.md): the board file, and the tables made of it.

### Diagnostics on an existing 24B119 DSU data volume

For a pruned system already installed without the two Wallet notification
sources, build the small image with `KEPT_NOTIFY=1`. Its builder checks both
stock bundles against the local IPSW. Keep this image private.
On an already initialized Data boot, unless `kept_notify=0`, init compares the installed
SystemVersion to the one in the small image. Before launchd, init adds
two temporary APFS names and read-only bind mounts at the missing bundle
paths in /System/Library/UserNotifications/Bundles. It leaves other entries
and the saved notification decisions alone. Check for `kept: notify mounted=2 readonly=1`.
On failure the mounts are rolled back. A synthetic directory lasts until
unmount. Without the bundles in the small image, or with another system, nothing is mounted and the log says so.

Separately, unless `kept_chrono=0`, init mounts a fresh writable ramfs over the existing
mobile chronod directory for this boot. It requires a mobile-owned directory,
restores its owner and mode on the new mount and excludes the persistent
`kept_widgets` rename test. Check for `kept: chrono ram=1`. Changes there vanish
on reboot. Other Data writes persist normally. Both are on by themselves since 31 December 2026: without the first the
question "Wallet Would Like to Send You Notifications" comes back at every start, without the second the widgets of a kept
home screen stay grey.
