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
and proven. This one is a side track: **there is nothing to install here yet.**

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
    <td width="25%">Settings > General > About. The system takes the phone for an iPhone 11. It runs from RAM, so there is no storage to show; the serial number is covered.</td>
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

As of 29 December 2026. **iOS 27.2 boots to the home screen and its apps open, all drawn by the GPU.** It runs from RAM
only: nothing is written to the phone, nothing is kept over a reboot, and the reboot brings Android back.

| What | State |
| --- | --- |
| Boot | To the lock screen in about a minute after the kernel starts, from RAM. |
| Touch | Works. |
| GPU (Adreno 650), Metal | Works, through the Arcturus Engine, HakiOS's own Metal driver. The Metal tests of our app [System Check](https://github.com/xiongnemo/ios-system-check): 189 passed, 0 failed, 5 skipped of 194 (build 84, 29 December, nothing switched on for them). Tessellation, depth resolves, extended colours, binary archives and commands written by the GPU are there for every application ([what is on by default](graphics/arcturus/README.md#per-process-defaults-on-alioth)), and memory is shared with the GPU without a copy where its layout allows it; the driver still calls itself an Apple2 device. Its speed follows the load, 305 to 670 MHz, and is held back when it gets warm. |
| Smoothness | With no display options the screen runs at 60 Hz. The [alioth preset](arch/arm64/configs/alioth_defconfig) requests 120 Hz and keeps `fb_hz=60` until the panel timing is verified. At 120 Hz the frame rate still depends on the scene. In one native scrolling test, letting CoreAnimation use a third surface raised driver completions from 61 to 86 per second. On 28 December, twelve tests of 120 Hz all returned to 60 Hz at exit. |
| Picture size | The preset uses 1080 x 2400 direct scanout and `statusbar_native=1` for the clock. At this size the compact right-hand items move 55 px inward. `statusbar_trailing=PT` sets the shift in screen points (0–32, 0 restores the old position). With verified 120 Hz at this size and at least three direct slots, `fb_swap_wait=2` (default) reports when a frame reaches and leaves the panel. Elsewhere it answers immediately, including at 60 Hz and the standard 828 x 1792. Use `fb_swap_wait=0` to answer immediately everywhere, or `1` to force tracking. The pool stays the same size. A brief tear was seen when opening Settings. |
| Brightness | Works, from Control Center and by itself, without visible steps with `bl_tick=16`; off unless asked for. |
| CPU speeds and heat | Work: up to 2419 and 2841 MHz, by load, held back when the phone gets warm. |
| Battery | The real charge, from the phone's fuel gauge. |
| Speakers | iOS's own sounds come out of both, only at a low level so far. Off unless asked for. |
| Accelerometer, gyroscope | Work, off unless asked for. |
| Light sensor | Found, and gives iOS its reading; tried only in the dark. Off unless asked for. |
| Vibration motor | Felt in the hand (28 December), though not in the first minutes of a run: not understood yet. Off unless asked for. |
| Side and volume keys | Work: the side button turns the screen off and on, the volume keys are taken. |
| Wi-Fi | Joins a network, on 5 GHz where there is one, and carries traffic. Off unless asked for. |
| Bluetooth | iOS has the chip and Settings says it is on, beside the touch screen, Wi-Fi, sound and 120 Hz. Another phone was found, paired with the code on both screens, and connected (28 December). No headphones, keyboard or other accessory tried yet. Off unless asked for. |
| NFC | The chip answers; no card has been read yet with iOS 27. Off unless asked for. |
| Infrared LED, flashlight | The infrared LED's engine sends a test signal, not tried on a television. The flashlight's module answers and has not been lit yet. Both off unless asked for. |
| GPS | The receiver in the modem works: indoors, without any help data, the first position came after four minutes. iOS's own location service has not been tried with it yet. Off unless asked for. |
| Microphones, cameras, telephony | Not working. |
| Notes and Calendar widgets | Have their content since 29 December. |
| The lock screen's Customize | Opens since 29 December; nothing has been changed and kept with it yet. |

"Seen on the phone", "runs in QEMU" and "passes the host tests" are three different things here, as upstream says. The
table above is what was seen on the phone, unless it says otherwise. Details, boot arguments and the files each part needs:
[the board's README](arch/arm64/boot/dts/alioth/README.md).

For a [display clock check](workbench/alioth-panel.md) at 60 Hz, set `alioth_scan_probe=1 alioth_panel=2`.
This temporarily routes the MDP clock to a counter and disables page flips for that run.
It sends no panel commands and makes no voltage request. The check is off by default.

## What this phone needs beyond HakiOS

- **No pointer authentication.** The K40's CPU is ARMv8.2: Android's `/proc/cpuinfo` on this phone lists no PAC
  (and no JSCVT or ILRCPC). HakiOS has a route for such phones: `arch/arm64/tools/pacstrip.c` rewrites the PAC
  instructions in Darwin's files on your computer, and the kernel emulates the rest by trapping them
  (`arch/arm64/kernel/a64emu.c`). This branch adds counts of those traps by CPU, kind and address, in the loader's log
  (`a64emu_stats.c`), to see what the emulation costs.
- **No `darwin` partition.** The system image is meant to live in an Android DSU image, which the loader serves as the
  partition `dsu`, as the 16.5 port does. Not tried with iOS 27: the boots so far take the image into RAM, which is why
  it has to stay under 4 GiB.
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