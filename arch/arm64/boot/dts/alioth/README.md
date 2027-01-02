# Redmi K40 / POCO F3 (`alioth`)

| | |
| --- | --- |
| Device | Redmi K40 / POCO F3 |
| SoC | Snapdragon 870 (sm8250, SM8250-AC); `soc.dtsi` |
| State | **Boots iOS 27.2 from RAM to the home screen** (2026-12-27), the system and its apps drawn by the GPU. Pictures: the [top README](../../../../../README.md#screenshots). |

The same phone runs iOS 16.5 on the earlier HakiOS kernel (xnu-8796) in
[hakios-alioth](https://github.com/xiongnemo/hakios-alioth), with its own drivers for this phone. This package is the
start of the phone on this branch's kernel (xnu-12377, iOS 27.2). Nothing in it writes to the phone's storage: the
UEFI is started with `fastboot boot`, everything runs from RAM, and a reboot brings Android back.

## State

| What | Feature / boot argument | State |
| --- | --- | --- |
| Loader recognises the phone | `loader { }` | Works |
| Boot to the home screen | | Works. A RAM boot keeps no data across reboots. See the separate storage trial below |
| RAM taken by iOS's automatic assets | `ASSET_ROOM_MB=` of `darwin/userland/root26-darwin.sh`: 100 unless given, `0` leaves it out | Works (2026-12-29): mobileassetd is told it has 100 MB of room, so the 330 to 480 MB it fetched over Wi-Fi at every start (Siri's language models the most) are no longer unpacked into RAM; the RAM file system after 9 minutes: 1230 MB untold, 608 MB told |
| Buttons | `buttons-pmic` / `buttons=1` | Works. The owner checked screen sleep and wake with the side button and both volume keys |
| Touch (FT3658U) | `touch-ft3658u` / `touchscreen=1` | Works (2026-12-26). `soc.dtsi` gives SM8250's three pin blocks (`tiles`, `tile-of`), which `board/tlmm.h` takes; `touch { coordinates }` are the panel's pixels |
| CPU speeds, heat | `cpufreq-epss`, `thermal { }` / `cpufreq=1`, `thermal=2` | Works (2026-12-27): the big cores from 710 MHz, where the firmware leaves them, to 2419, the prime one from 844 to 2841; the same loop runs 3.4 times as fast and the lock screen is up by the screenshot at 61 s, 123 to 154 s before. 69 C at most in a ten-minute run, held back only while booting. By their load (`cpu_gov`, on by default) the animations were as smooth. `thermal=1` only reads |
| Memory bandwidth | `ddr-rpmh` / on with `cpufreq=1`, `ddr=0` off | Works (2026-12-27): the vote at its most; the same GPU frames took 2 to 20 % less time |
| The GPU's system cache | `gpu-a660` / on in `boot { }`, `gpu_llc=0` off | Works (2026-12-28): two slices of the system cache for the GPU's own buffers, put back at the end. At 120 Hz and the same GPU clock a frame took 11 % less time in the calculator's opening, 7 % on the way home, 4 % while scrolling (one run each) |
| Battery | `battery-fg-gen4` / `battery=1` | Works (2026-12-27): the charge, voltage, current and charger from the PM8150B, read over SPMI, shown in the status bar. No temperature |
| Brightness | `backlight { }` / `backlight=2` | Works (2026-12-28): DCS 0x51 as the 16.5 port sends it, iOS's automatic brightness and the slider in Control Center. The daily profile enables the backlight |
| Display without copies, 120 Hz | `display-scan` / `fb_hz=60 fb_scan=1 fb_flip=1 fb_alioth_flip=2 fb_scanout=1 fb_alioth_pool=1`, and `alioth_panel=120` | Works (2026-12-27, 28): the panel shows the finished frames themselves. With `alioth_panel=120` the panel's own commands and a 400 MHz display clock, checked by measuring both, and 60 Hz again at the end; twelve runs of about five minutes on 28 December, some with Wi-Fi, Bluetooth, sound, sensors and brightness on, each back at 60 Hz by itself; 12,317 of 12,322 frames without a copy in the first. `fb_hz` stays 60: 120 there would only claim it. The daily profile and loader supply these settings. See the overrides below |
| GPU (Adreno 650) | `gpu-a660` / `gpu=1` | Works (2026-12-27): the home screen and apps are drawn by it, through the Arcturus Engine, at 305 to 670 MHz by its load (28 December 2026, 58.8 °C at most at the top speed). Icons need IconRendering's metallibs in the system image (`METAL=1 mkimage26.py` keeps them). `board/adreno.c` runs the A650 by its chip ID: the POCO F4 fork's commit, what the 16.5 port does on this phone, Linux's A650 register protection; `gpu { zap-memory }` is this phone's `pil_gpu_region`. Needs `a650_gmu.bin`, `a650_sqe.fw` and this phone's `a650_zap.*` in the small image's `fw/` (never published) |
| Storage, experimental | Android DSU | Partly. Logs show a boot from the iOS 27 slot to the home screen with a writable 48 GiB data volume. A saved note was still there after reboot. |
| Vibration motor (AW8697) | `haptic-aw8697` / `haptic=` | Found, set up and its waveforms loaded (`haptic=3`, 2026-12-27); with `haptic=5` iOS plays on it, felt in the hand (2026-12-28), not in the first minutes of a run. The 16.5 port's driver for this chip. Needs the phone's own `aw8697_haptic.bin` in the small image's `fw/` (never published) |
| Sensors (light, accelerometer, gyroscope) | `slpi` / `slpi=1 sensors=1 slpi_step=N` | The accelerometer and the gyroscope work (2026-12-27): the sensor DSP starts in 100 ms, is served its files, samples both (gravity 9.78 m/s2 at rest) and stops when asked; step 8 gives iOS what it asks for, the accelerometer for the whole of a run. iOS reads the light sensor. The owner checked automatic brightness. Off unless asked for. Needs the phone's own `slpi.mdt`, its parts and `slpi.registry` in the small image's `fw/` (never published) |
| Video unit (H.264 and HEVC encoder) | `venus` / `venus=1 venus_step=N`, `venus=2` | In steps, each undone at its end: 1 powers it and reads its version, 2 has TrustZone check and start its firmware, 3 speaks to it, 4 reads what it can do, 5 encodes one made-up picture. All five work on the phone (2027-01-02: version 6.16.10, the firmware's first answer after 0.3 ms, H.264 and HEVC up to 8192 x 8192, the picture 51 dB from the one drawn). `venus=2`, the default (`venus=0`: none), offers the encoder to programs as `/dev/hakios-video0` and `1`, and to VideoToolbox in every program that encodes (`components/camera/src/video_encoder.c`). H.264 and HEVC of five sizes, and two sessions at once, came out right by Apple's own decoder. A movie by the Camera application at 1920 x 1080: 464 pictures, 30 a second, none copied or left out, 9 ms each, where the encoder in software made 16 to 21 a second. The first start of its firmware after it was switched off often comes to nothing (4 of 5; why is not known) and is tried again 0.3 s later. An application's movies in H.264 and in HEVC, an export, and two at once: every picture the one that was written (`movie_check`), with `surface_port_use=1`. Without that a picture can be drawn over before the other program has taken it, in writing and in reading. From step 2 on it needs the phone's own `venus.mdt` and its parts in the small image's `fw/` (never published) |
| Audio DSP | `adsp` / `adsp=1` | Works (2026-12-27): TrustZone takes its image, it starts, GLINK and QRTR come up and its audio services answer; it stops when asked. `glink-queue` in `adsp { }` is what it had waited for. Run with `battmgr=0 mic=0` |
| Microphone (WCD938x) | `mic-wcd938x` / `adsp=1 battmgr=0 sound=0 mic=1` | Disabled by default. Observation and link probe verified; with `mic=2 mic_alioth_probe=1 mic_zero=1` the codec path's own zeros arrive in memory (2026-12-28, 7,680 frames). Real input is experimental and requires a separate opt-in below. |
| Speakers (two CS35L41) | `speaker-cs35l41` / `sound=4` with `adsp=1 battmgr=0 mic=0` | Works (2026-12-27): iOS's own sounds come out of both, the amplifiers' protection running, with a 40 dB cut in that test. The loudest is 12 dB under full scale, as on the 16.5 port, and 30 dB under it when the phone's own calibration files are not there. `sound_below=` asks for less, in eighths of a dB (`sound_below=240`: 30 dB). The 16.5 port's driver for these amplifiers and its MI2S port. Off unless asked for. Needs the phone's own files in the small image's `fw/cs35l41/` (below) |
| Wi-Fi (QCA6390) | `wifi-qca6390` / `wifi_step=N`, `wifi=1` | Works (2026-12-27): joins a network and carries traffic, with the display, sound and sensors on as well; it favours 5 GHz (a router that steers there refused and dropped it on 2.4 GHz); a download of 328 MB went at 25 Mbit/s, on either band: the 16.5 port's way to this radio (its PCIe port, MHI, the firmware started again after its calibration) under this tree's ath11k. Off unless asked for. Needs the phone's own files in the small image's `fw/qca6390/` (below) |
| Bluetooth (QCA6390) | `bluetooth-qca6390` / `bt_step=1` | Partly. With `bt=2` the firmware goes into the controller's RAM, iOS's bluetoothd takes it over H4BC and Settings says "On", at 921600 baud and beside the touch screen; at 115200 beside Wi-Fi and 120 Hz too; no packet lost. The owner paired and connected a second phone. Headsets remain untested. Off unless asked for. `bt_step=5` loads the firmware and powers down. See [Bluetooth](../../../../../Documentation/bluetooth.md). |
| NFC (SN100U) | `nfc-sn100` / `nfc=1`, `nfc=2` | `nfc=1` works (2026-12-28): the chip says who it is, an SN100 with firmware 10.36, and is switched off again. The owner and logs confirmed repeated card reads with the `nfc=2` test reader. Core NFC and payments remain unverified. Off unless asked for |
| Infrared LED | `ir-geni-spi` / `ir=1`, `ir=2` | Works as far as it can be seen without a receiver (2026-12-28): with `ir=2 ir_test=1` a frame of 300 us went out in 343 us, the pins, the clock vote and the SMMU as found afterwards; not tried on a television with this kernel. `ir=1` looks at the engine once; `ir=2` sends the frames programs give it (`/dev/hakios-ir`). Off unless asked for |
| Flashlight (PM8150L) | `torch-pm8150l` / `torch=1`, `torch=3` | `torch=1`, which only reads, passes (2026-12-28): the module and the PMIC's temperature alarm answer. With `torch=3` the owner confirmed the flashlight worked. Logs show requests from Control Center, limited to 125 mA. Off unless asked for |
| Modem (SDX55): its GNSS receiver | `modem-sdx55` / `mdm=1` to `mdm=7` | The receiver works (2026-12-28): all seven steps pass; the modem's own system runs 2.7 s after its reset, and indoors, with no help data, the first position came after four minutes and 12 to 14 satellites were tracked. The iOS location tests on 28 and 29 December returned no positions. The 16.5 port's way to this modem (its PCIe port, its programs over MHI, its files), for the satellite receiver in it. No telephony: it is held in its low power mode. Off unless asked for. Needs the phone's own files in the image's `fw/sdx55m/` and `fw/mdm/` (below) |
| Camera | `alioth_cam=1 cam=5 alioth_cam_nom=1` | Partly. Logs show preview and capture on the IMX582. With `cam_zoom=1`, 1× and a 2× crop both saved photos. Default still size 4224 × 2376. A 1× still can get an extra crop. The 4:3 mode is experimental. Camera is off in the RAM kit. |

The native preset uses `statusbar_native=1` for the clock and shifts the compact right-hand items inward by 55 pixels.
`statusbar_trailing=PT` selects 0–32 points of shift. Zero restores the old position. With verified 120 Hz at
1080 × 2400 and at least three direct slots, the default `fb_swap_wait=2` reports when each frame reaches and leaves
the panel. Elsewhere it answers immediately. Use `0` for immediate replies everywhere or `1` to force tracking.

`tools/boards.py status alioth` lists every feature with what it still needs.

## K40 display defaults

The USB loader and iOS 27 menu child add missing options at the XNU handoff.
This lets the kernel, brightness service and Metal read the same policy.
Rebuild the loader for the new defaults. The caller can still set each value.

| K40 option | Evidence on this board | Override |
| --- | --- | --- |
| `bl_auto=1` | DIM2 held level 130 in a dark room through the system’s initial 0.5 setting | `bl_auto=0`, add `bl_level=300` for the previous fixed level |
| `alioth_panel=120` | Over 100 runs with the measured 60 to 120 Hz transition | `alioth_panel=0` keeps firmware timing |
| `fb_alioth_pool=1` | Four slots at 1080 × 2400, including 597/597 direct frames in hands6 | `fb_alioth_pool=0` |
| `fb_ubwc=2` | SWX/SWQ median for heavy frames 12.50 to 9.43 ms and over 20 verified runs with manual compression | `fb_ubwc=0` forces linear |

Automatic compression still needs a verified 120 Hz panel, four slots,
a matching loader and engine and `fb_swap_guard=2`. Check for an armed
engine and increasing verified latches. Other configurations stay linear.
Nonzero `fb_hwc` leaves both the refresh and compression options alone.
`fb_vsync_lock`, `metal_merge` and `metal_merge_rename` remain off.
The daily profile keeps the sensor service and `backlight=2` enabled.
Selecting `CONFIG_LOADER_DISPLAY_DEFAULTS=n` at loader build time skips
the defaults for every board. Oversized lines fail before starting XNU.

## Experimental GPU clocks

The K40 starts the GPU at 305 MHz. With `gpu=1` the board's `governor-max`
selects guarded load control and compositor frame timing up to row 5. It
does not turn the GPU on. The default uses both temperature sensors and
checks replies and actual clock rates without requiring `alioth_hfi_trace`.
It reports arming and errors. Detailed vote and temperature logs are for
explicit trials. Touch boost remains off.

* `adreno_gov=0` leaves the boot clock alone. `adreno_max=2` alone limits
  the board policy to 400 MHz. `adreno_frame=0` leaves only the load
  response. Inexact GPU timing also disables the frame response.
* An explicit `adreno_speed`, manual bring-up or `adreno_dirty=1` bypasses
  the board policy. The standalone guard, temperature and queue probes
  (`alioth_gpu_guard`, `alioth_tsens`, `alioth_hfi_watch`) also bypass it.
  This keeps old observation runs passive.
* Explicit `adreno_gov=1` and `adreno_gov=2` require `alioth_gpu_guard=1`
  and `adreno_max` as before. Add `adreno_frame=1` to the latter to test
  the same frame policy with detailed logs. `alioth_hfi_trace=1` adds
  startup and shutdown diagnostics.

The five local
rows are 305, 400, 490, 587 and 670 MHz. Use the row number in **this** table.
The older seven-row table also contains 441.6 and 525 MHz. The GMU receives
the existing rail votes and an unchanged bandwidth selector of 0xff. The
board's DDR vote remains independent.

For a RAM trial, keep the loader watchdog and the 60 Hz display. Start with
`alioth_gpu_guard=1 alioth_hfi_trace=1 adreno_gov=1 adreno_max=1` and omit
`adreno_speed` and `alioth_hfi_watch`. Check that the boot clock matches 305,
then look for a separate `alioth-dvfs: vote level=1` with `state=2 echo_ok=1`,
`match=1 fallback=0`. This exercises a second request at the same rate.
Compare fixed rows 2 through 5 only in separate, successful trials in ascending
order. Use the same workload and inspect the 10 s temperature windows and
the final slumber reply. A missing change or a truncated log is inconclusive.

* Mode 1 asks for the selected row after the first completed submission.
  Mode 2 uses that row as a ceiling. It samples about every 50 ms and steps
  up at 80% busy or sustained pending work. When work is in flight a
  promotion also needs progress on the completion fence. Mode 1 still
  waits for an idle boundary.
  It drops a row after 150 ms under 30% and releases to 305 after 100 ms idle.
  Check both rising and falling votes under load before increasing the ceiling.
  An optional `adreno_touch=1` in mode 2 requests the thermal ceiling for
  500 ms after a physical finger goes down or moves. A new gesture can
  trigger a fresh sensor check on the next submission. Buttons, lifts and
  injected events never extend this window.
* For a separate load trial, `adreno_frame=1` considers the longest
  completed submission from backboardd since the previous sample. Leave
  exact GPU timing enabled. An individual job using at least 60% of a
  refresh can request one more row on the next compositor submission
  or timer tick. This leaves room for other work in the same refresh.
  The threshold is 10 ms at 60 Hz, 5 ms only after verified 120 Hz.
  While the 300 ms hold is active, light load alone cannot lower the
  rate. Heat can still lower it immediately. A hold alone cannot boost.
  The trigger measures GPU execution, excluding time waiting in the
  queue. It does not measure the presentation time of a whole frame.
  Compare `frame_us`, `frame_hz` and `frame_hold` with the trace from
  the same workload without this option. Check the two temperature
  streams and every acknowledgement as in the ordinary load trial.
* The hotter of the two GPU sensors sets the cap. At 60 °C the cap falls
  one row per sample. A ceiling can rise one row after 500 ms at or below
  55 °C. At 70 °C, invalid sensors or a gap over 200 ms the trial locks to
  row 1. A 305 MHz run also reached 54.1 °C during the fixed-row tests. The software guard needs the kernel to keep scheduling work.
* Each transition needs one matching GMU reply and two consistent counts
  of the live GX clock. The longer count must be within 1% of the target.
  A stale count, a missing DONE or disagreeing short and long windows
  on an acknowledged promotion allow one new pair after 50 microseconds
  within a shared 5 ms polling budget. Never delay a downshift or a
  fallback for a second pair. No GMU command is repeated. A busy counter, a coherent
  wrong frequency or an invalid reply fails immediately. Check
  `alioth-count:` for raw counts and the result of each attempt.
  The thermal log during a trial reports the last verified transition.
  The startup OPP record always describes boot. After 4088 normal requests
  (6 through 4093) the next request can start at 6 again only with a complete
  history of single, ordered replies and two matching empty queue snapshots.
  This assumes a single reply per request from the GMU. IDs 4094 and 4095
  remain available for fallback and shutdown.
* End the trial on refusal, a locked policy, an invalid reading, a hang
  or a dropped submission. Uncertain votes get at most one fresh floor
  request. A failed floor check blocks new submissions and reports the clock
  as unknown. Earlier work can still be outstanding. Return to the loader.
  No further promotion is allowed during that boot.

## Checking the microphone wiring

The first check uses the same ADSP image as the speakers. Leave playback off. After both LPASS votes and
both 19.2 MHz clocks are acknowledged, the driver reads the TX and VA macros, LPASS pins 0–2, the codec reset
(GPIO32 on the south tile), and the TX SoundWire master. Version 1.5.1 has no HCTL. There are no GPIO, codec
or SoundWire writes. The temporary votes and clock requests still go through the DSP.

Check for `mic: alioth: observed`, the master version (`COMP_HW_VERSION`), both clocks off and votes returned.
A refused, missing or malformed reply is a failure even if the thread says `mic: done`. During shutdown the
retained log may repeat these lines.

### Optional TX SoundWire probe

Use `adsp=1 battmgr=0 sound=0 mic=2 mic_alioth_probe=1` on alioth for a single link probe.
The explicit `sound=0` and `adsp=1` arguments are required. Remove the probe argument and return to `mic=1`
for observation, or omit both microphone arguments to leave the microphone off. Modes 3 and 4 on their own leave the K40 microphone off.

The `mic` node records the main microphone route from the same board's 16.5 port. `tx-port` gives WCD938x
DP1, master port 2, sample interval field 1, offset1 1, lane 0 and the AMIC divider reset field 6 seen in
both registers during the 27 survey. `tx-path` gives ADC1, normal mode 3, gain 20, TX ADC mux 0, DEC0
and channel mask 1 on TX_CDC_DMA_TX_3. The `PLAN ONLY` line reports this configuration. The probe leaves
the dividers, ports, ADC path, bias, DMA and recording services untouched.

After the two LPASS votes and TX core and NPL clocks, the driver checks the idle layout and dividers.
Only then can it pulse GPIO32, borrow LPASS pins 0–2, start the macro clocks and bring up the TX master
without HCTL. It relies on existing rail power and never changes PMIC settings. It waits for the expected
TX device and reads its digital identity twice, then reads bias, ADC request, mode and gain. No codec
register writes are issued. A missing device could still indicate missing power.

Require `observed idle v1.5.1 without HCTL, AMIC reset fields 6/6`, `the SoundWire link IS UP`,
`observed TX identity stable, bias=0 ADC request=0` and finally
`mic: alioth: probe=OK stage=read complete release=acknowledged no capture`. Observed mode and gain can
differ from the planned values. The driver resets the master, stops the macro clocks, restores the
pins and reset, then releases the two clocks and votes. It checks readable idle state and DSP replies.
FREQ_MCLK reads zero regardless of writes, so its reset write cannot be verified by readback. Any
`probe=FAILED`, `release=unconfirmed`, refusal, missing result or stop is inconclusive for the link test.
Keep playback off and investigate the reported stage before any further probe. No microphone samples
are taken and this test cannot verify the analog path.

### Optional muted DMA check

The link probe above passed on hardware. To test the path from the digital zero source to DSP memory,
add `mic_zero=1` to that exact line. Do not provide input, ADC, tap or recording options. This separate
experiment is off by default. It keeps the ADC, bias and SoundWire data ports off, selects ZERO on MUX0,
keeps DEC0 muted and selects channel mask 1 on port 0xb037. The DSP receives eight requests for 20 ms each.
Only validated completion metadata is counted. No data is sent to the audio service, loader or log.

Require `zero DMA frames=7680 periods=8` and `probe=OK stage=zero complete release=acknowledged no capture`.
These show digital transfer completion and cleanup only. They establish neither analog input nor audio quality.
If closure is uncertain the memory stays reserved until reset. Stop and investigate any failure.

### Experimental main microphone input

The two choices below enable the **real bottom microphone**. Both are off by default.
Use only with permission and with the person at the device aware of the test.
Each needs exactly one of each of `adsp=1 battmgr=0 sound=0` and the matching pair
below. Omit the link probe, zero test, recording, tap, routing and duration options.
Playback and input together have not been qualified.

* `mic=3 mic_alioth=3` runs once at startup. After 25 warm-up periods it computes
  one peak magnitude over 48,000 mono frames. It publishes no device and writes
  no samples to a file, the loader or the log. Require both a complete
  `meter frames=48000` line and `live OK stage=complete release=acknowledged`.
  A nonzero peak alone establishes neither the signal source nor audio quality.
* `mic=4 mic_alioth=4` makes the node available to the system audio service.
  Input starts only when it opens the device. The driver checks the configured
  UID, launch parent and executable on a read-only volume, and binds reads to
  the opener's process and exec generation. The iOS audio service handles app
  permissions. An application granted input can save it. Test with a consenting
  foreground client and the rebuilt audio plug-in. The four logical channels
  repeat the same microphone. Silence alone may indicate a failed open or a short read.

For an attended first input use `mic=4 mic_alioth=4 mic_trial=1` together with
`adsp=1 battmgr=0 sound=0`. This explicit trial lowers ADC1 to code 4, checks
the gain before starting the data path and restricts input to one service
session. The driver stops at close, 400 periods or eight seconds of streaming,
whichever comes first. Shutdown acknowledgements are separate. The summary
gives the number of frames and a single aggregate peak after warm-up. A
second open requires a new boot. Use a foreground, non-recording meter. Do
not collect audio or memory dumps. The input service can open the microphone
before an app requests it. Stay with the phone from startup. Omit both
`mic_alioth` and `mic_trial` for an initial silent service check.

ADC1 feeds TX DP1, master port 2 and DEC0. The driver checks each period's
identity and metadata. Closing clears the ring and stops the stream. If the
DSP release cannot be verified the pages stay reserved until reset. Stop on
any missing acknowledgement, failed stage, or unexpected audio client.
The live paths have host model coverage only. The hardware result above is
for the muted digital path.

## The speakers' files and levels

The amplifiers' own DSPs protect the speakers, with firmware and settings that are the phone's: read from it as root in
Android, put into `firmware/alioth/fw/cs35l41/`, and never published.

| File | From the phone's | What it is |
| --- | --- | --- |
| `cs35l41-dsp1-spk-prot-revb2.wmfw` | `/vendor/firmware/` | the protection's firmware, for both |
| `cs35l41-dsp1-spk-prot-RCV-revb2.bin` | `/vendor/firmware/` | its tuning for the top speaker |
| `cs35l41-dsp1-spk-prot-revb2.bin` | `/vendor/firmware/` | its tuning for the bottom speaker |
| `cs35l41_cal_right.bin` | `/mnt/vendor/persist/` (where a search finds it) | the top speaker's calibration, made in the factory |
| `cs35l41_cal.bin` | `/mnt/vendor/persist/` (likewise) | the bottom speaker's calibration |

Without the first three nothing is started. Without a calibration sound is played, but never louder than 30 dB under full scale.

| Boot argument | What it does |
| --- | --- |
| `speaker_probe=1` | reads the pins; `2` also asks both chips who they are, a thousand times; `3` also writes the firmware into them and reads it back. No output is switched on, and no `sound=` beside it |
| `adsp=1 sound=1` | the MI2S port alone, for `sound_secs` seconds; the amplifiers are not touched |
| `adsp=1 sound=2` | the port and a stream with a test tone nobody hears: the amplifiers are not touched |
| `adsp=1 sound=3` | the amplifiers set up, and the tone for one second at 40 dB under full scale |
| `adsp=1 sound=4` | what iOS plays, 12 dB under full scale at the loudest (`sound_below=`, in eighths of a dB) |

The set-up takes some seconds of one core, as the firmware goes in by hand over I2C: give the kernel more than one.


## The Wi-Fi radio's files and steps

The radio's firmware and what belongs to it are the phone's: put into `firmware/alioth/fw/qca6390/`, and never published.

| File | From the phone's | What it is |
| --- | --- | --- |
| `amss20.bin` | `/vendor/firmware_mnt/image/qca6390/`, or `/vendor/firmware/qca6390/` | the radio's firmware, both of its parts |
| `m3.bin` | the same | the program for its smallest sleep |
| `bd_k11a.elf` | the same | this phone's board data |
| `regdb.bin` | the same | the regulatory database |

The kernel wants ath11k in it for steps 4 and 5 and for `wifi=1`: `kernel/lx/build.sh` before `kernel/build.sh`.

| Boot argument | What it does |
| --- | --- |
| `wifi_step=1` | reads only; ends with `wifi: step 1: done` |
| `wifi_step=2` | the supplies, the PCIe link and the radio's name: `A QCA6390 IS BEHIND THE LINK`; the radio reaches no memory |
| `wifi_step=3` | the firmware given and started: `THE RADIO'S FIRMWARE RUNS` |
| `wifi_step=4` | the exchange with it, calibrated and started again: `THE FIRMWARE IS READY for a driver` |
| `wifi_step=5` | one scan, listening: `THE SCAN HEARD ...`, with channels and strengths and never a name or an address |
| `wifi=1` | all of it for iOS, beside the system's start; `wifi_mac=` is the radio's address, without which iOS gets no interface |

Every step ends with the radio in reset and the system going on; `wifi_return=1` goes back to the loader instead. Steps wait 2.2 s
after each thing they announce (`wifi_pause=0`: not). The other PCIe port in use on this phone is the modem's, and is not touched.

## The modem's files and steps

The modem has no storage of its own that is used here: every program it runs is given to it at each start. The files are the phone's and
hold its identity and calibration, so they are never published. They take 150 MB, 63 compressed, more than the loader has room for beside
the small image and the kernel (64 MB for all), so they belong into the system image's `/fw/` (`MODEM_FW=DIR` of `darwin/tools/mkimage26.py`, with `sdx55m/` and
`mdm/` in DIR); the kernel looks there after the small image's.

| File | From the phone's | What it is |
| --- | --- | --- |
| `fw/sdx55m/sahara.txt` | written by hand | which file each program the modem asks for is: `bhi FILE` for the first, then `NUMBER FILE` a line |
| `fw/sdx55m/*.mbn`, `*.elf` | `/vendor/firmware_mnt/image/sdx55m/` | the modem's programs, as its first one asks for them by number |
| `fw/sdx55m/mdm1m9kefs1.img` to `3`, `mdmddr.img` | the partitions of those names | copies of the modem's file systems and its memory's training. Given from memory; what the modem writes is thrown away |
| `fw/mdm/modem_pr/`, `fw/mdm/h/` | `/vendor/firmware_mnt/image/modem_pr/` | the modem's own configurations, which it reads over TFTP: without them it stays offline and its receiver off. Names in lower case; one longer than 80 characters (`modem_pr/...`) lies as `h/` and the FNV-1a hash of it in eight digits |

| Boot argument | What it does |
| --- | --- |
| `mdm=1` | reads only: the modem's PMIC, the port, the pins, the SMMU, and whether the files are there; ends with `mdm: step 1: done` |
| `mdm=2` | the modem's reset, and its two pins watched for two seconds |
| `mdm=3` | the supplies, the PCIe link and who is behind it: `behind the link is 17cb:0306: THE SDX55`; it reaches no memory |
| `mdm=4` | its first program given and started: `THE MODEM'S FIRST PROGRAM RUNS, MHI IN M0` |
| `mdm=5` | the other programs, as it asks for them: `THE MODEM IS IN MISSION MODE` |
| `mdm=6` | its services and its files; it stays on until the run ends |
| `mdm=7` | the receiver for iOS (`kern.hakios.gnss`, which gpsd's device reads), on by itself for the first 15 minutes, then while gpsd asks. The log says how many satellites and how good a fix is, never where |

Steps 1 to 5 alone, and any that fails, end with the modem in reset and the system going on (`mdm: over after step N of N`).

## Where the values come from

- `board.dts`, `soc.dtsi`: started by `tools/boards.py new` from the phone's own device tree (never committed). Then
  checked by hand against the 16.5 port's drivers for this phone and against Linux's `sm8250.dtsi`,
  `pinctrl-sm8250.c`, `gcc-sm8250.c` and `dispcc-sm8250.c`. Each correction of the generator's output says so in a
  comment: the keys' power-on block, the pin controller.
- The layout follows the POCO F4 (`munch`) package of [olzhas0986](https://github.com/olzhas0986) (same SoC, PMICs,
  touch wiring and framebuffer address). The kernel fork in the same account has the pin blocks and the Adreno 650
  changes this phone will need. Its pin controller in blocks, recount fix, arm64e CPU subtype fix and Adreno 650
  commit are on this branch as its own commits, with its author (`NOTICE.md`).
  [hakios-r8q](https://github.com/LeSteakDePoulet/hakios-r8q) (Galaxy S20 FE, SM8250) shows the Adreno 650 under
  Metal; its kernel fork computes the UBWC registers from the highest bank bit, as `board/adreno.c` does now.
- `gpu { }` and `adreno { }`: the phone's tree (`qcom,kgsl-3d0`, `qcom,gmu`, `kgsl-smmu`, `pil_gpu_region`, the
  speed bin's `qcom,gpu-pwrlevels`), with the 16.5 port's driver for this phone (`hakios.adreno.c`) beside it.

## What a boot needs besides this package

- The phone's UEFI build in `firmware/alioth/uefi/`: the 16.5 port's Mu-Silicium package. It carries the vendor's
  drivers, so it is not published.
- The firmware files taken from the same phone, for the parts that need them: never published.
- Apple's files (IPSW): never in this repository.

## Making the images

The small image and the system image, from this repository, an IPSW of Apple's and the phone's own Android. Run whole on
29 December 2026 under WSL 1 (Debian) with the kernel, theos and the IPSW's files already there; what came out has the same
files as the images the port was developed with. Not tried on another computer yet.

You need what [darwin/README.md](../../../../../darwin/README.md) lists (the kernel built once, theos with the iPhoneOS 16.5
SDK, `ldid`, `ipsw`), Python 3, 7-Zip, about 40 GB, and the IPSW of iOS 27.2 for the iPhone 11
(`iPhone12,1_27.2_24B119_Restore.ipsw`, from Apple's servers).

```sh
export BOARD=alioth HAKIOS_BOARD=alioth BUILD=24B119 IOS=$PWD/../ios27

# once: Apple's files unpacked, and their pointer authentication taken out (this CPU has none)
darwin/tools/unpack.sh iPhone12,1_27.2_24B119_Restore.ipsw "$IOS"
arch/arm64/tools/pacstrip cache "$IOS/dyld-strip" "$IOS"/dyld/dyld_shared_cache_arm64e{,.[0-9]*}
python3 darwin/tools/fips26.py "$IOS/dyld-strip" \
    AE2C707EB9149A03BA76C9B332CA5C2FBF758191271C221E28EACA40D8065C18 \
    F0BBB5196E13FC74FEF80014965B915B0882AD557535BCAA07E34BA4959771D1

# the phone's firmware, with the phone in Android and root given to the shell: nothing on it is written
darwin/tools/pull-alioth-firmware.sh

# our libraries, the Metal driver for the Adreno 650, and the small image
bash darwin/userland/inj26.sh
IOS_ARCH=arm64e ARCTURUS_CHIP=650 bash darwin/userland/arcturus.sh
SETUP=0 JB=0 SLPI_FW_DIR=$PWD/firmware/alioth/slpi SLPI_REGISTRY=1 bash darwin/userland/root26-darwin.sh

# the system image: 4,282,834,944 bytes, 12 MB under what one download takes
METAL=1 JB=0 LAUNCHDAEMONS=$IOS/jobs26 WORK=$IOS/image-tree python3 darwin/tools/mkimage26.py --prune \
    --leave-out arch/arm64/boot/dts/alioth/ram-image.txt "$IOS/system27.apfs"

# the loader, told which iPhone Darwin is to run on
arch/arm64/boot/build.sh
```

`SETUP=0` marks the setup assistant as done; `JB=0` leaves the package manager's files out. A network for iOS to join by
itself goes into `firmware/alioth/fw/network`: a line with its name, a line with its passphrase, more of them below.

**Keep the images to yourself.** They hold Apple's files, the vendor's firmware, this phone's calibration and Bluetooth
address, and the passphrase of your Wi-Fi when you gave one.
## Starting it

With the phone's UEFI in `firmware/alioth/uefi/`, and the phone in Android with USB debugging on or in its own fastboot:

```sh
export BENCH_BOARD=alioth BENCH_DEFCONFIG=alioth
./bench enter                                   # the loader, by `fastboot boot`: nothing is written to the phone
./bench ramdisk "$IOS/system27.apfs"            # the system image into its RAM, two to three minutes
BENCH_SECS=0 ./bench run                        # iOS; hold the power key for ten seconds to go back to Android
```

From Windows, `./bench` being for Linux and macOS: `scripts/ram-package.py OUT --board alioth --defconfig alioth --kernel FILE`
makes a folder with `start.bat`, which does the same with Google's adb and fastboot (rehearsed, not tried with a phone yet).

[`alioth_defconfig`](../../../configs/alioth_defconfig) has what is on from day to day, each argument with its reason. For
one run something else is asked for with `BENCH_CMDLINE`, e.g. `BENCH_CMDLINE="alioth_panel=0"` for 60 Hz. Everything is in
RAM: settings, notes and applications are gone after a restart. The runs this page speaks of were started by a script of ours
that sends the same commands; `./bench` itself has not been tried with a K40 yet.
## Notes

- `loader { fb-base }` is the POCO F4's as well. The loader tells boards apart by that address alone, so a build must
  not have both packages present.
- `loader { banner }` is the line the loader shows under its HakiOS banner: the three names the phone is sold under
  (Redmi K40, POCO F3, Xiaomi Mi 11X) and the port's author, its `<3` drawn as a heart on the phone's screen.
- No `storage { }`: this phone has no `darwin` partition. Its system image is to live in an Android DSU image, which
  the loader serves as the partition `dsu` (`init/stage0dsu.c`, or `root_apfs=ufs_dsu`).
