# HakiOS kernel for the Redmi K40 / POCO F3 (`alioth`)

An iOS 27 port to the Redmi K40 / POCO F3 / Mi 11X (Snapdragon 870, codename `alioth`), on
[HakiOS kernel](https://github.com/oosexgang/hakios-xnu-kernel): Apple's XNU (`xnu-12377.121.6`, Darwin 26 and 27)
made to boot on Qualcomm phones and in QEMU. This repository is a copy of HakiOS with its full history:

- `alioth` (this branch, the default): HakiOS plus this phone.
- `common`: HakiOS's `common` branch, unchanged, followed as it moves. Its README describes HakiOS as a whole.

The same phone runs iOS 16.5 every day on the earlier HakiOS kernel (xnu-8796), in
[hakios-alioth](https://github.com/xiongnemo/hakios-alioth). That port is where this phone's drivers are worked out
and proven. This one is a side track.

No Apple files are in this repository: no firmware, no IPSW, no system images. The only pictures of iOS are the two
screenshots of the phone below.

Documentation in Simplified Chinese: [中文](#中文).

## Status on the Redmi K40 (2026-12-26)

**iOS 27.2 boots on the phone: to the lock screen, and with the touchscreen on, to the home screen.** Seen on
26 December 2026, booted from RAM only (nothing written to the phone), with the GPU off.

<table>
  <tr>
    <td align="center"><img src="Documentation/assets/alioth/ios27-lock-screen-2026-12-26.jpg" width="300" alt="iOS 27.2 lock screen on the Redmi K40"></td>
    <td align="center"><img src="Documentation/assets/alioth/ios27-home-screen-2026-12-26.jpg" width="300" alt="iOS 27.2 home screen on the Redmi K40"></td>
  </tr>
  <tr>
    <td width="50%">The lock screen, drawn by the CPU. The big clock is not drawn, and the black band on the left is a drawing fault.</td>
    <td width="50%">The home screen, reached with a swipe up on the touchscreen. No wallpaper: SpringBoard had restarted by itself after the first unlock.</td>
  </tr>
</table>

- **Third boot** (`cpus=7`, `gpu=0`): iOS 27.2 reached the lock screen about 2 minutes after the kernel started, and
  stayed up for 900 seconds with no panic.
- **Fourth boot** (branch `w26-banner`: the board features `buttons-pmic` and `touch-ft3658u`, a new loader banner,
  and the download's progress on the screen): the lock screen again, and the FocalTech touchscreen (FT3658U,
  ID 0x5652) works. A swipe up reached the home screen; 155 finger positions were read, with 0 bad reports.

Not working yet:

- The GPU (Adreno 650) and Metal are off. Everything is drawn by the CPU, and the frames are scaled by the CPU. On the
  lock screen the big clock is not drawn, and a black band shows.
- SpringBoard restarts by itself after the first unlock, and again when an app (Settings) is opened. After that
  restart the wallpaper is gone.
- The keys have not been tried yet.
- No Wi-Fi, sound, camera or the rest: they are all switched off in the boot arguments.

| What | State |
| --- | --- |
| The board package (`arch/arm64/boot/dts/alioth`) | Boots iOS 27.2 from RAM to the lock screen (above). The touch and key features are on branch `w26-banner` for now. What each part still needs: its [README](arch/arm64/boot/dts/alioth/README.md) and `tools/boards.py status alioth`. |
| CI (Actions > alioth) | Builds the kernel, the loader and the first image for this board, boots the loader under a UEFI in QEMU and the kernel in QEMU to its first process, and runs the host tests of what this branch changes. |
| The iOS 27.2 system image | Not in this repository (it is Apple's). One small enough for a boot from RAM (under 4 GiB) is made on our PC; it is what booted above. |
| GPU (Adreno 650) | Not yet. The boots so far are without it (`gpu=0`, Darwin drawn by the CPU). |
| Sound, Wi-Fi, modem, camera, NFC | No driver on this branch yet. |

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

### 在 Redmi K40 上的状态（2026-12-26）

**iOS 27.2 已经在手机上启动：到了锁屏；打开触摸屏后，上滑进入了主屏幕。** 2026 年 12 月 26 日看到的：只从内存启动
（没有写入手机），GPU 关闭。

<table>
  <tr>
    <td align="center"><img src="Documentation/assets/alioth/ios27-lock-screen-2026-12-26.jpg" width="300" alt="Redmi K40 上的 iOS 27.2 锁屏"></td>
    <td align="center"><img src="Documentation/assets/alioth/ios27-home-screen-2026-12-26.jpg" width="300" alt="Redmi K40 上的 iOS 27.2 主屏幕"></td>
  </tr>
  <tr>
    <td width="50%">锁屏，由 CPU 绘制。大时钟没有画出来，左边的黑色色带是绘制错误。</td>
    <td width="50%">在触摸屏上上滑进入的主屏幕。没有壁纸：第一次解锁后 SpringBoard 自己重启过。</td>
  </tr>
</table>

- **第三次启动**（`cpus=7`，`gpu=0`）：内核启动后约 2 分钟到达锁屏，运行了 900 秒，没有 panic。
- **第四次启动**（分支 `w26-banner`：板级特性 `buttons-pmic` 和 `touch-ft3658u`，新的 loader 开机横幅，屏幕上显示下载
  进度）：再次到达锁屏，FocalTech 触摸屏（FT3658U，ID 0x5652）可以用。上滑进入了主屏幕；读到 155 个手指位置，0 个
  错误报告。
- **还不能用的：** GPU（Adreno 650）和 Metal 关闭，所有画面都由 CPU 绘制，帧也由 CPU 缩放；锁屏上的大时钟没有画出来，
  还会出现一条黑色色带。SpringBoard 在第一次解锁后、以及打开应用（设置）时会自己重启，重启后壁纸就没有了。按键还没
  试过。Wi-Fi、声音、相机等都没有：启动参数里全部关闭。

### 其他

- **CI：** 编译内核、loader 和这台手机的第一个镜像，在 QEMU 里启动 loader 和内核，并跑这个分支改动部分的主机测试。
- **这台手机比 HakiOS 多需要的：** CPU 是 ARMv8.2，没有指针认证（PAC）。HakiOS 的办法是在电脑上用 `pacstrip` 改写 Darwin
  文件里的 PAC 指令，剩下的由内核陷入后模拟（`a64emu.c`）；这个分支加了按 CPU、类别和地址统计这些陷入的计数。系统镜像
  打算放在 Android 的 DSU 镜像里。手机的 UEFI 带有厂商驱动，不公开。
- **仓库里没有任何 Apple 的文件**：没有固件、IPSW 或系统镜像；仅有的 iOS 画面是上面两张手机截图。启动还需要手机的
  UEFI 构建、从自己手机取出的固件和 Apple 的文件，都不在仓库里。计划只从内存启动，不写手机的存储，重启回到 Android。
- **致谢：** HakiOS 及其开发者；olzhas0986 的 POCO F4 移植（这个分支上有它的提交，保留作者）；hakios-r8q（Galaxy S20 FE）。
- **许可证：** 同 HakiOS，见 [NOTICE.md](NOTICE.md)。
