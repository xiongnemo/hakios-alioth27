# HakiOS kernel for the Redmi K40 / POCO F3 (`alioth`)

An iOS 27 port to the Redmi K40 / POCO F3 / Mi 11X (Snapdragon 870, codename `alioth`), on
[HakiOS kernel](https://github.com/oosexgang/hakios-xnu-kernel): Apple's XNU (`xnu-12377.121.6`, Darwin 26 and 27)
made to boot on Qualcomm phones and in QEMU. This repository is a copy of HakiOS with its full history:

- `alioth` (this branch, the default): HakiOS plus this phone.
- `common`: HakiOS's `common` branch, unchanged, followed as it moves. Its README describes HakiOS as a whole.

The same phone runs iOS 16.5 every day on the earlier HakiOS kernel (xnu-8796), in
[hakios-alioth](https://github.com/xiongnemo/hakios-alioth). That port is where this phone's drivers are worked out
and proven. This one is a side track.

No Apple files are in this repository: no firmware, no IPSW, no system images, no screenshots.

Documentation in Simplified Chinese: [中文](#中文).

## Status

**Not booted.** Nothing on this branch has been seen to work on the phone yet.

| What | State |
| --- | --- |
| The board package (`arch/arm64/boot/dts/alioth`) | Written, not booted. What each part still needs: its [README](arch/arm64/boot/dts/alioth/README.md) and `tools/boards.py status alioth`. |
| CI (Actions > alioth) | Builds the kernel, the loader and the first image for this board, boots the loader under a UEFI in QEMU and the kernel in QEMU to its first process, and runs the host tests of what this branch changes. |
| The iOS 27.2 system image | Not in this repository (it is Apple's). One small enough for a boot from RAM (under 4 GiB) has been made on our PC; it has not been booted. |
| GPU (Adreno 650) | Not yet. The first boot is planned without it (`gpu=0`, Darwin drawn in software). |
| Wi-Fi (QCA6390) | Written, off unless asked for, passes the host tests. Not seen on the phone. Its steps, files and boot arguments: the board's [README](arch/arm64/boot/dts/alioth/README.md). |
| Sound, modem, camera, NFC | No driver on this branch yet. |

"Seen on the phone", "runs in QEMU" and "passes the host tests" are three different things here, as upstream says.

## What this phone needs beyond HakiOS

- **No pointer authentication.** The K40's CPU is ARMv8.2: Android's `/proc/cpuinfo` on this phone lists no PAC
  (and no JSCVT or ILRCPC). HakiOS has a route for such phones: `arch/arm64/tools/pacstrip.c` rewrites the PAC
  instructions in Darwin's files on your computer, and the kernel emulates the rest by trapping them
  (`arch/arm64/kernel/a64emu.c`). This branch adds counts of those traps by CPU, kind and address, in the loader's log
  (`a64emu_stats.c`), to see what the emulation costs once it runs.
- **No `darwin` partition.** The system image is meant to live in an Android DSU image, which the loader serves as the
  partition `dsu`, as the 16.5 port does.
- **The phone's UEFI** (a Mu-Silicium build) carries its vendor's drivers, so it is not published.

## What is on this branch

Over `common`:

- `arch/arm64/boot/dts/alioth/`: the board package. Started by `tools/boards.py new` from the phone's own device tree
  (never committed), then checked by hand against the 16.5 port's drivers for this phone and Linux's SM8250 files.
- `.github/workflows/alioth.yml`: the CI above. HakiOS's own check workflow does not run here; this one holds the
  branch to what it changes.
- `arch/arm64/kernel/a64emu_stats.c`: the trap emulator's counts.
- From the POCO F4 (`munch`, also Snapdragon 870) port by [olzhas0986](https://github.com/olzhas0986), as its own
  commits with its author: the pin controller in blocks, recount's arrays, and the arm64e CPU subtype for files linked
  with theos' ld64 ([NOTICE.md](NOTICE.md)).

## Building

- In CI: every push to `alioth`, or Actions > alioth > Run workflow. The artifact `alioth-dev` has the kernel, the
  loader and `alioth.payload`. No IPSW, no iPhone identity and no firmware are ever part of it.
- By hand: HakiOS's steps ([Documentation/building.md](Documentation/building.md)) with this board, e.g.
  `tools/image.py build --board alioth --defconfig phone_first`.

A boot also needs what is never in this repository: the phone's UEFI build in `firmware/alioth/uefi/`, the firmware
files taken from your own phone, and Apple's files. The plan is a boot from RAM only: the UEFI started with
`fastboot boot`, nothing written to the phone's storage, Android back after a reboot.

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

## 中文

Redmi K40 / POCO F3 / Mi 11X（骁龙 870，代号 `alioth`）的 iOS 27 移植，基于
[HakiOS kernel](https://github.com/oosexgang/hakios-xnu-kernel)（Apple 的 XNU `xnu-12377.121.6`，让 Darwin 26/27 在高通手机和
QEMU 上启动）。这个仓库是 HakiOS 的完整历史副本：`alioth` 分支（默认）是 HakiOS 加上这台手机，`common` 分支原样跟随
HakiOS 的 `common`。

这台手机日常跑的是 iOS 16.5，在更早的 HakiOS 内核（xnu-8796）上，见
[hakios-alioth](https://github.com/xiongnemo/hakios-alioth)；这个仓库是旁支。

- **状态：还没有启动过。** 这个分支上的东西都还没在手机上验证过。CI 会编译内核、loader 和这台手机的第一个镜像，在 QEMU
  里启动 loader 和内核，并跑这个分支改动部分的主机测试。
- **这台手机比 HakiOS 多需要的：** CPU 是 ARMv8.2，没有指针认证（PAC）。HakiOS 的办法是在电脑上用 `pacstrip` 改写 Darwin
  文件里的 PAC 指令，剩下的由内核陷入后模拟（`a64emu.c`）；这个分支加了按 CPU、类别和地址统计这些陷入的计数。系统镜像
  打算放在 Android 的 DSU 镜像里。手机的 UEFI 带有厂商驱动，不公开。
- **仓库里没有任何 Apple 的文件**：没有固件、IPSW、系统镜像或截图。启动还需要手机的 UEFI 构建、从自己手机取出的固件和
  Apple 的文件，都不在仓库里。计划只从内存启动，不写手机的存储，重启回到 Android。
- **致谢：** HakiOS 及其开发者；olzhas0986 的 POCO F4 移植（这个分支上有它的提交，保留作者）；hakios-r8q（Galaxy S20 FE）。
- **许可证：** 同 HakiOS，见 [NOTICE.md](NOTICE.md)。
