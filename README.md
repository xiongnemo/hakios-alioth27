# iOS 27 on the Redmi K40 / POCO F3 / Mi 11X (`alioth`)

English · [中文](README.zh.md)

> **Issues and fixes are welcome.** Found a bug, have a question, or know how something should be fixed? Please
> open an [issue](https://github.com/xiongnemo/hakios-alioth27/issues). A fix is welcome right there too: a
> description, a diff or an attached patch. We apply it by hand (behind a boot-arg if it changes how the phone
> behaves) and credit you by name: in the commit, in the [Credits](#credits) below and in the documentation of the
> switch it adds. Pull requests are turned off for this repository only because of how this port is developed, not
> because contributions are unwelcome: a patch in an issue gets the same care.
> Phones that differ from a stock K40 (a replacement screen, other non-original parts) are supported on a
> best-effort basis: we cannot test them here, so those fixes depend on your logs and tests.
> The repository's owner is very busy in real life, so issues are read about once every two days: expect a
> turnaround of roughly 48 hours.

An iOS 27 port to the Redmi K40 / POCO F3 / Mi 11X (Snapdragon 870, codename `alioth`), on
[HakiOS kernel](https://github.com/oosexgang/hakios-xnu-kernel): Apple's XNU (`xnu-12377.121.6`, Darwin 26 and 27)
made to boot on Qualcomm phones and in QEMU. This repository is a copy of HakiOS with its full history:

- `alioth` (this branch, the default): HakiOS plus this phone.
- `common`: HakiOS's `common` branch, unchanged, followed as it moves. Its README describes HakiOS as a whole.
- `w26-joint`: where the work goes on, merged into `alioth` step by step once it has run on the phone.

The same phone runs iOS 16.5 every day on the earlier HakiOS kernel (xnu-8796), in
[hakios-alioth](https://github.com/xiongnemo/hakios-alioth). That port is where this phone's drivers are worked out
and proven.

## Quick start

**Try iOS 27.2 in RAM.** The [pre-release kit](https://github.com/xiongnemo/hakios-alioth27/releases)
assembles the images on your computer. You need an unlocked bootloader, rooted Android with USB debugging
and a USB data cable. Read the [setup and recovery guide](Documentation/alioth-kit.md) first.

- **Windows with WSL** — Extract the kit ZIP, run `assemble.bat`, then `start.bat` in the new `ios27-alioth` folder.
- **Linux** — In the extracted kit run `./assemble.sh`, then `./assemble.sh start`.
- **From this tree** — In Linux or WSL run `scripts/alioth.sh all`, then `scripts/alioth.sh start`.

Rebooting returns to Android and discards the iOS session. **Keep the output private.** It contains
Apple files, firmware from your phone and any Wi-Fi password you entered. Share the release link.

No Apple files are in this repository: no firmware, no IPSW, no system images. The only pictures of iOS are the
screenshots of the phone below.

## Screenshots

iOS 27.2 on a Redmi K40, 27 to 29 December 2026, drawn by the phone's GPU.

<table>
  <tr>
    <td align="center"><img src="Documentation/assets/alioth/ios27-lock-screen-2026-12-27.jpg" width="195" alt="iOS 27.2 lock screen on the Redmi K40"></td>
    <td align="center"><img src="Documentation/assets/alioth/ios27-home-screen-2026-12-29.jpg" width="195" alt="iOS 27.2 home screen on the Redmi K40"></td>
    <td align="center"><img src="Documentation/assets/alioth/ios27-calculator-2026-12-27.jpg" width="195" alt="Calculator on iOS 27.2 on the Redmi K40"></td>
    <td align="center"><img src="Documentation/assets/alioth/ios27-about-2026-12-28.jpg" width="195" alt="Settings, General, About on iOS 27.2 on the Redmi K40"></td>
  </tr>
  <tr>
    <td width="25%">The lock screen.</td>
    <td width="25%">The home screen at the panel's own 1080 x 2400, with the Notes and Calendar widgets.</td>
    <td width="25%">Calculator.</td>
    <td width="25%">Settings > General > About. The system takes the phone for an iPhone 11. This run used RAM. The serial number is covered.</td>
  </tr>
  <tr>
    <td align="center"><img src="Documentation/assets/alioth/ios27-bluetooth-2026-12-28.jpg" width="195" alt="Bluetooth settings on iOS 27.2 on the Redmi K40, another phone connected"></td>
    <td align="center"><img src="Documentation/assets/alioth/ios27-safari-2026-12-28.jpg" width="195" alt="Google in Safari on iOS 27.2 on the Redmi K40"></td>
    <td align="center"><img src="Documentation/assets/alioth/ios27-notes-2026-12-28.jpg" width="195" alt="Notes with the keyboard on iOS 27.2 on the Redmi K40"></td>
    <td align="center"><img src="Documentation/assets/alioth/ios27-customize-2026-12-29.jpg" width="195" alt="The lock screen's editor on iOS 27.2 on the Redmi K40"></td>
  </tr>
  <tr>
    <td width="25%">Settings > Bluetooth, another phone just paired and connected.</td>
    <td width="25%">Google in Safari over Wi-Fi, at the panel's own 1080 x 2400. The list of trending searches is blurred.</td>
    <td width="25%">Notes with the keyboard, 1080 x 2400 too.</td>
    <td width="25%">The lock screen's editor (hold the lock screen, then Customize).</td>
  </tr>
</table>

## Status

As of 1 January 2027, **iOS 27.2 boots to the home screen on a Redmi K40**. The RAM setup loses its
changes on reboot. The table also covers separate development tests, including persistent storage and camera capture. The kit uses RAM only. The table distinguishes what the
**owner** tried on the phone from what the phone's **logs** recorded. A host test alone does not count.

| What | State | What was checked |
| --- | --- | --- |
| Boot from RAM | Works | Logs · About a minute from kernel start to the lock screen. Reboot returns to Android. |
| Boot from storage | Partly | Logs · Experimental Android DSU setup. The loader read the system image from storage. iOS reached the home screen with a 48 GiB data volume. A note survived a reboot. |
| Display | Works | Owner and logs · 1080 × 2400 direct scanout at 120 Hz, with compression on compatible builds. The panel returned to 60 Hz at exit. App switching can still stutter. |
| Brightness | Works | Owner · Adjusted in Control Center and automatically. |
| Touch | Works | Owner and logs · Taps, scrolling and switching apps on the touchscreen. |
| Side and volume buttons | Works | Owner · Screen off and on, volume up and down. |
| Adreno 650 / Metal | Works | Logs · Arcturus draws the home screen and apps. [System Check](https://github.com/xiongnemo/ios-system-check) ran 214 graphics tests on 1 January 2027. **208 passed, 0 failed, 6 skipped**, no crashes. In that run an app heard within 0.25 ms that its work was done. A hung GPU is restarted after about five seconds and the system carries on: three of three in tests. |
| CPU and thermal control | Works | Logs · CPU clusters reached 2,419 and 2,841 MHz. The phone reduces clocks as it warms up. |
| Wi-Fi | Works | Owner and logs · Joined a network, transferred data on both bands and browsed in Safari. |
| Bluetooth | Partly | Owner · Paired and connected with another phone. Headphones and other accessories are untested. |
| Audio output | Partly | Owner and logs · Both speakers play system sounds. The amplifiers stop at −12 dB relative to full scale, or at −30 dB without the phone's own calibration files. Room sound levels were not measured. |
| Microphone input | Not tested | Logs · The codec delivered digital test zeros. No recording from a real microphone was verified. |
| Rear camera | Partly | Owner and logs · The main IMX582 gives a live preview, and photos taken at 1× and at a 2× crop reach Photos. The preview ran at 30 frames a second in a room by day, drawn by the GPU. Black blocks were once seen flickering in it, and have not been caught since. Camera is off in the kit. Stills are 4:3 and show the same view as the viewfinder. |
| Other cameras | Not yet | Logs · The Camera app uses only the main rear camera by default. With a boot argument each (`cam_wide=1`, `cam_front=1`), the ultra-wide and the front camera drew the viewfinder and took a photo in development runs. Nobody has judged their colours. The macro camera has not been tried. |
| Video recording | Partly | Logs · The Camera app records 1920 × 1080 at 30 frames a second with the phone's own video encoder, and Photos plays the result. Apps can write and export H.264 and HEVC, but a few pictures of such a video can come out wrong; the repair is being tested. No recording with sound has been tested. Camera is off in the kit. |
| Flashlight | Works | Owner and logs · On, off and brightness changes from Control Center. |
| NFC | Partly | Owner and logs · The test reader repeatedly read a contactless card. Core NFC and payments are unverified. |
| Location and GPS | Partly | Logs · An app in front gets its position: from Wi-Fi at once, to about 18 m, and from satellites after about four minutes, 12 m at best, indoors. The GPS receiver is off by default (`mdm=7`). |
| Cellular service | No | Logs · Only low-power modem diagnostics with no SIM. No calls, texts or mobile data. |
| Battery gauge | Works | Logs · iOS reads the phone's fuel gauge. The percentage can differ from Android. |
| Charging | Partly | Logs · The phone detected a PC USB port with a 500 mA input limit. Under load the battery may still discharge. Wall and fast charging are untested. |
| Accelerometer and gyroscope | Works | Logs · Both supplied readings. |
| Compass heading and device motion | Partly | Logs · With made-up sensor samples of a turning phone, the heading iOS gives apps followed (281 to 290 degrees in ten seconds, where 286 were fed in), and so did an app's own attitude (286 to 287). The Compass app has not been checked by a person since. |
| Light sensor | Works | Owner and logs · iOS received readings and adjusted brightness. |
| Vibration | Partly | Owner · Felt after the first few minutes of a run. |
| Infrared | Partly | Logs · The controller sent a test frame. No receiver was used. |
| Notes and Calendar widgets | Partly | Logs · They show content on a RAM boot and on a storage boot with data kept from an earlier run. |
| Lock screen customization | Partly | Logs · The editor opens. Saving a change has not been verified. |

Panel refresh rate and app frame rate can differ. A brief tear was seen when opening Settings. See the
[board notes](arch/arm64/boot/dts/alioth/README.md) for timing, firmware and boot options. The GPU
runs at 305–670 MHz depending on load and temperature. Arcturus reports the Apple2 family.
See [Metal features enabled by default](graphics/arcturus/README.md#per-process-defaults-on-alioth).

For a [display clock check](workbench/alioth-panel.md) at 60 Hz, set `alioth_scan_probe=1 alioth_panel=2`.
This temporarily routes the MDP clock to a counter and disables page flips for that run.
It sends no panel commands and makes no voltage request. The check is off by default.

## What this phone needs beyond HakiOS

- **No pointer authentication.** The K40's CPU is ARMv8.2: Android's `/proc/cpuinfo` on this phone lists no PAC
  (and no JSCVT or ILRCPC). HakiOS has a route for such phones: `arch/arm64/tools/pacstrip.c` rewrites the PAC
  instructions in Darwin's files on your computer, and the kernel emulates the rest by trapping them
  (`arch/arm64/kernel/a64emu.c`). This branch adds counts of those traps by CPU, kind and address, in the loader's log
  (`a64emu_stats.c`), to see what the emulation costs.
- **No dedicated `darwin` partition.** The RAM test image must fit in a single download under 4 GiB.
  The experimental storage setup uses separate Android DSU partitions for the iOS 27 system image and its data volume.
- **The phone's UEFI** (a Mu-Silicium build) carries its vendor's drivers, so it is not published.

Did you know? [Why Notes on its side looks like an iPad's, or like an iPhone's](Documentation/did-you-know.md).

## What is on this branch

Over `common`:

- `arch/arm64/boot/dts/alioth/`: the board package. Started by `tools/boards.py new` from the phone's own device tree
  (never committed), then checked by hand against the 16.5 port's drivers for this phone and Linux's SM8250 files.
- `.github/workflows/alioth.yml`: builds the kernel, the loader and the first image for this board, boots the loader
  under a UEFI in QEMU and the kernel in QEMU to its first process, and runs the host tests of what this branch changes.
  HakiOS's own check workflow does not run here.
- `arch/arm64/kernel/a64emu_stats.c`: the trap emulator's counts.
- The Adreno 650 in the kernel's GPU driver and in the Arcturus Engine, its speed by load, and the display's own scan-out
  of the finished frames.
- Drivers for this phone's parts, most of them after the 16.5 port's: the touch screen, the speakers' amplifiers, the
  vibration motor, the sensors, the battery's gauge, Wi-Fi, Bluetooth, NFC, the infrared LED, the flashlight, the
  panel's brightness.
- From the POCO F4 (`munch`, also Snapdragon 870) port by [olzhas0986](https://github.com/olzhas0986), as its own
  commits with its author: the pin controller in blocks, recount's arrays, and the arm64e CPU subtype for files linked
  with theos' ld64 ([NOTICE.md](NOTICE.md)).

## Building

- In CI: every push to `alioth`, or Actions > alioth > Run workflow. The artifact `alioth-dev` has the kernel, the
  loader and `alioth.payload`. No IPSW, no iPhone identity and no firmware are ever part of it.
- By hand: HakiOS's steps ([Documentation/building.md](Documentation/building.md)) with this board, e.g.
  `tools/image.py build --board alioth --defconfig phone_first`.

A boot also needs what is never in this repository: the phone's UEFI build in `firmware/alioth/uefi/`, the firmware
files taken from your own phone, and Apple's files, made into a system image on your own computer. The UEFI is started
with `fastboot boot`.

## Credits

- [HakiOS kernel](https://github.com/oosexgang/hakios-xnu-kernel) and its developers: @oodze, @netusd, @chainarb,
  @wryzzew, @hxfuxyyXD, @hualuo520 (Rhaenja Hun｜杭润嘉). Apart from what is listed above, this repository is their
  work, on Apple's XNU.
- [olzhas0986](https://github.com/olzhas0986), for the POCO F4 port and its commits on this branch.
- [hakios-r8q](https://github.com/LeSteakDePoulet/hakios-r8q) (Galaxy S20 FE, also SM8250), for showing the
  Adreno 650 under Metal.

## Licence

As HakiOS: our work is MIT (`LICENSES/preferred/MIT`); what extends Apple's kernel and what came from HakiOS is
APSL 2.0 (`LICENSES/other/APSL-2.0`). The list: [NOTICE.md](NOTICE.md).