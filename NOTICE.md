# Licences and third-party notices

## Source and notices for the alioth pre-release

**Source for the APSL-covered software is available under the Apple Public Source License 2.0.**
The kit has a `source/` tree. For a separate prebuilt archive, use the build commit in its `BUILD` file
in the [source repository](https://github.com/xiongnemo/hakios-alioth27). Check out that exact revision.
`kernel/UPSTREAM` pins [XNU](https://github.com/apple-oss-distributions/xnu/tree/ac9718fb1af618d5ce8678d0dc6e8a58f252216f).
The changes, build scripts and dependency versions are in this repository. The loader, init programs,
HakiOS libraries and kernel changes retain their original licences, as described below. See
[APSL 2.0](LICENSES/other/APSL-2.0) and the [project MIT notice](LICENSES/preferred/MIT).

Keep this notice, the complete `LICENSES/` directory and both Arcturus files listed below together
in each distribution. Paths here are relative to the source tree or to the archive's `licenses/` directory.

| Component | Files to retain |
| --- | --- |
| Arcturus Engine | [LICENSE](graphics/arcturus/LICENSE) and [NOTICE](graphics/arcturus/NOTICE) |
| Mesa 25.0.7 compiler, Freedreno and support code linked into Arcturus | [Third-party notices](LICENSES/third-party/Mesa-25.0.7-NOTICES.txt) |
| Kernel dependencies, including libdispatch, libpthread and the Wi-Fi build's ath11k and FreeBSD headers | [Kernel dependency notices](LICENSES/third-party/kernel.txt) and [Apache 2.0](LICENSES/other/Apache-2.0) |
| XNU source inputs and individual file terms | [Selected upstream notices](LICENSES/third-party/xnu.txt) |
| OpenSolaris-derived code in XNU | [CDDL for those files](LICENSES/other/OPENSOLARIS.LICENSE) |
| APFS decompression | [libdeflate](LICENSES/third-party/libdeflate.txt) and [libzbitmap](LICENSES/third-party/libzbitmap.txt) |
| CS35L41 table sources | [GNU GPL v2](LICENSES/other/GPL-2.0) |

These notices apply to the identified components. They grant no rights to redistribute an IPSW,
device firmware, personal data or any separately licensed input. Check the terms of every input
before publishing a binary. A source file's own terms take precedence over a project summary.

## Our work

- `kernel/overlay/`, `kernel/patches/` and the parts of the kernel's tree kept at the top (`arch/arm64/kernel/`, `arch/arm64/include/`, `arch/arm64/configs/xnu/`, `crypto/`, `fs/`, `security/`; `kernel/lib.sh` lists them) modify and extend Apple's xnu, published under the Apple Public Source
  License 2.0, and are distributed under the same licence (`LICENSES/other/APSL-2.0`).
- `userland/` is HakiOS (hakios-xnu-kernel; the user space has since moved into it) with our changes; it keeps HakiOS's
  licence (`LICENSES/other/APSL-2.0`). So do `arch/arm64/boot/` and `kernel/deps/`, which were HakiOS's `xnuloader/` and
  `xnu-deps/`.
- `components/`: each file keeps the licence of where it came from. What came from `userland/` and `darwin/`
  (the camera's capture device, the audio plug-in, the libraries put into Darwin's programs) keeps HakiOS's,
  as above. Files with an `SPDX-License-Identifier` specify their own licence.
- [Arcturus Engine](graphics/arcturus/) carries its own [licence](graphics/arcturus/LICENSE) and
  [third-party notices](graphics/arcturus/NOTICE).
- `tools/`, `workbench/`, `arch/arm64/boot/dts/`, `bench`, `build.config.*` of this repository and the documentation written
  for it: MIT (`LICENSES/preferred/MIT`).

## Files inside the kernel overlay that keep their own licence

- `fs/apfs/libdeflate/` (the tree's `bsd/miscfs/apfs/libdeflate/`), `apfs_deflate.c`: libdeflate, MIT (Eric Biggers; Google LLC)
- `fs/apfs/libzbitmap/`, `apfs_zbitmap.c`: libzbitmap, GPL-2.0+ OR MIT, taken under MIT (Corellium LLC)
- `drivers/board/cs35l41_otp.h`: where the CS35L41 amplifier's fuses go, two tables of Linux's `cs35l41-tables.c`,
  GPL-2.0-only (Cirrus Logic, Inc.; `LICENSES/other/GPL-2.0`). Not compiled into the kernel: `darwin/tools/cs35l41_trims.py`
  makes a file of them on the computer that makes the small image, and the driver reads that

## Linux

Our drivers (`bsd/dev/board/*.c`, `BoardGPU.cpp`, ...) name the Linux drivers whose register layouts and bring-up
order they follow (msm/adreno, qcom clocks and PHYs, cs35l41, spi-geni, ...). They are written for xnu, not copied.
The optional Wi-Fi build script (`kernel/lx/build.sh`) fetches Linux's ath11k
(BSD-3-Clause-Clear, with an ISC header) and FreeBSD's LinuxKPI headers (BSD-2-Clause).
Those fetched sources are not in this repository. The Renoir configuration omits that object. The alioth build includes it.

The sensor hub's messages and the calls its DSP reads its files with are written from what the open libssc and hexagonrpcd
do, not from their code: `board/ssc.c`, `board/fastrpc.c`, `board/slpi_rpc.h`. The sensor DSP's bring-up on the Redmi K40
(`board/slpi.c`) is that phone's 16.5 port's (https://github.com/xiongnemo/hakios-alioth).

The Bluetooth controller's firmware is sent as Linux's Qualcomm Bluetooth driver (btqca.c) sends it (the files' TLV and ELF
forms, the segments of the vendor command 0xfc00, which answers a download mode leaves out): `board/bt_qca.h` is written
from what that driver does, not from its code.

## Other ports of Darwin to phones

What other ports found about Darwin's own side -- what its daemons ask a driver and what they do with the answer --
is credited where it is used, in the comment beside the code and in the commit: the OnePlus Nord 2 (MediaTek) port of
iOS, `frxncyyy/ios-denniz`, branch `nord2-port-20261116` (its kernel pieces under APSL-2.0, its own credits in its
LICENSES-AND-CREDITS.md), and through it HakiOS's MediaTek port: what bluetoothd opens and asks of a controller
(`board/bt_hci.h`, `board/bt_host.c`, `iokit/Kernel/BoardBluetooth.cpp`), Wi-Fi's RSSI bounds, the sandbox's
extensions, the application log's name alone. From its own findings, not its code: what holds locationd here (its FairPlay
signer waiting on fairplayd, `components/location/inject_locationd.c`) and the motor's tap as one short tick at a low
fixed gain (`board/haptic.c`, `haptic_tap_gain=`). Nothing of its GPU stack, which it says derives from sources whose licence it has not checked,
is taken; nor its device data.
Thirteen more are taken as ideas only, written anew here with nothing of its code or text, because what it wrote for them
is not, or not wholly, under the APSL by its own notes (a file of ios-sweet's, a file a patch adds, its own tools): a
floor under the clock (its piece 0530; `drivers/iokit/build_date.h`, `init/init.c`), `/private/var` named "apfs" to
fileproviderd (0734; `fs/ramfs/ramfs.c`), a container path for application extensions (0730;
`kernel/overlay/bsd/kern/kern_minimac.c`), the time of day kept by the PMIC's clock and a saved difference (0540;
`drivers/board/rtc.c`, `init/init.c`), dasd's 1970 modulation time taken out of a kept data volume (its dasdmod1;
`init/init.c`), fairplayd's restarts spaced out, where it takes the job out (its respawn1; `userland/userland/mkjobs.py`),
Messages' last build written for it (its 0277y; `darwin/userland/root26-darwin.sh`, `userland/userland/build.sh`),
Messages' BlastDoor told it is sandboxed (its 0277v; `kernel/overlay/bsd/kern/sandbox_blastdoor.h`, `kern_minimac.c`),
the IOSurfaces marked volatile counted, which its 0417 and 0418 purge (`drivers/iokit/MiniIOSurface.cpp`: only
counted here, nothing purged), the phone's orientation given to Darwin as orientation events of a sensor service, as
an iPhone's always-on processor gives it (its 0761; `userland/userland/src/hid_orientation.h`, `drivers/board/imu.c`),
the accelerometer's samples given to Darwin's motion stack as accelerometer events of Apple's own sensor service, in g
and at the rate the service is asked for, as far as the kernel reads them, and the gyroscope's rates beside them as
gyroscope events of Apple's own gyroscope service, in radians per second on the same axes (its 0760;
`userland/userland/src/hid_motion.h`, `userland/userland/src/hid_gyro.h`, `drivers/board/imu.c`), a charger plugged in or pulled out between two of the battery's rounds calling for a round at once (its 0703;
`drivers/board/plug_watch_core.h`, `drivers/board/adsp.c`), and how long the charge lasts, or until the battery is
full, said by Darwin's power source in minutes from the charge and an averaged current (its 0701;
`drivers/board/battery_core.h`, `drivers/board/battery.c`, `drivers/iokit/BoardBattery.cpp`).

The POCO F4 (munch, Snapdragon 870) port of olzhas0986 (https://github.com/olzhas0986, its kernel fork of this tree,
under the same terms): a pin controller in blocks (`drivers/board/tlmm.h`, the SoC file's `pins { tiles; tile-of }` in
`tools/boards.py`), recount's arrays as long as the highest kind of CPU (`kernel/patches/0004-mach.patch`), and the new
arm64e CPU subtype for the files theos' ld64 links (`darwin/userland/env.sh`), and the Adreno 650 in
`drivers/board/adreno.c` (the firmware prefix, the A650's clock controller without the hub, its debug selectors, the
3D core's stream match with mask 0x401; `smmu-size`, `gcc-xo-div4-cbcr`): its commits, taken with their author on the
branch of the Redmi K40 (`arch/arm64/boot/dts/alioth`).

The Redmi K40's speakers (`drivers/board/speaker_cs35l41.h`, `drivers/board/cs35l41_core.h`, the MI2S side of
`drivers/board/sound.c`): from the iOS 16.5 port of the phone (https://github.com/xiongnemo/hakios-alioth), whose code for
these amplifiers began as that of the Mi 10 (umi) port of JopangJovan (https://github.com/JopangJovan). The amplifiers'
sequences are those of Cirrus Logic's driver, as Linux and Xiaomi's kernel for these phones have it. The firmware, tuning and
calibration are each phone's own and not here.

The Redmi K40's Wi-Fi (`drivers/board/qca6390_pcie.h`, `drivers/board/pcie_phy_sm8250.h`, `drivers/board/mhi.h`,
`drivers/board/wifi_qca6390.h`, and what `kernel/lx/src/lx_bus.c` and `lx_base.c` do for that radio): from the iOS 16.5 port
of the phone (https://github.com/xiongnemo/hakios-alioth), whose code for the PCIe port, MHI and the radio began as that of
the Mi 10 (umi) port of JopangJovan (https://github.com/JopangJovan). The driver of the radio itself
is Linux's ath11k, BSD-3-Clause-Clear (Qualcomm Innovation Center, Inc. and its other authors), as for the other phones: it is
fetched by `kernel/lx/build.sh`, not kept here. The radio's firmware, board data and regulatory database are each phone's own
and not here.

The Galaxy S20 FE (r8q, SM8250) port of LeSteakDePoulet (https://github.com/LeSteakDePoulet, its kernel fork of this
tree, branch r8q-stm-fts): the UBWC registers computed from the board's highest bank bit (`drivers/board/adreno.c`,
step 20), as it does.

## Excluded from this repository

Firmware and binaries of others are not repository content; `tools/check-publishable.sh` looks for them:
Apple's Darwin files and shaders, Qualcomm/Xiaomi firmware (ADSP, GPU, Wi-Fi, Bluetooth, touch), device trees,
prebuilt UEFI drivers, and the touch firmware header `focaltech_fw.h`
(make it from your own phone with `tools/mk-focaltech-fw.py`).
