# 在 Redmi K40 / POCO F3 / 小米 Mi 11X（`alioth`）上运行 iOS 27

[English](README.md) · 中文

> 英文原文：[README.md](README.md)，译自提交 d5abda80。

> **欢迎提 issue，也欢迎贡献修复。** 发现问题、有疑问，或者知道某处该怎么改，欢迎开
> [issue](https://github.com/xiongnemo/hakios-alioth27/issues)。修复也可以直接放在 issue 里：文字描述、diff 或附上补丁文件都行。
> 我们会手动合入（改变手机行为的放在开机参数后面），并在提交说明、下面的[致谢](#致谢)和它所加开关的文档里写上你的名字。
> 本仓库关闭了 PR 功能，只是因为这个移植的开发方式，并不是不欢迎贡献：放在 issue 里的补丁会得到同样认真的对待。
> 和原装 K40 不一样的手机（换过的屏幕、其他非原装配件）只能尽力支持：我们这边没法测试，这类修复要靠你的日志和测试。
> 仓库作者现实生活十分忙碌，大概两天左右看一次 issue，回复周期约 48 小时。

把 iOS 27 移植到 Redmi K40 / POCO F3 / 小米 Mi 11X（骁龙 870，代号 `alioth`），基于
[HakiOS kernel](https://github.com/oosexgang/hakios-xnu-kernel)：让 Apple 的 XNU（`xnu-12377.121.6`，Darwin 26 和 27）在高通手机和
QEMU 上启动。这个仓库是 HakiOS 的副本，带完整历史：

- `alioth`（本分支，默认）：HakiOS 加上这台手机。
- `common`：HakiOS 的 `common` 分支，原样跟随，不做改动。它的 README 介绍整个 HakiOS。
- `w26-joint`：目前的工作都在这个分支上，在手机上跑通一步就合进 `alioth` 一步。

这台手机日常跑的是 iOS 16.5，用的是更早的 HakiOS 内核（xnu-8796），见
[hakios-alioth](https://github.com/xiongnemo/hakios-alioth)；这台手机的驱动都是在那边做出来、验证过的。这个仓库是旁支：
**目前还没有可以安装的东西。**

仓库里没有任何 Apple 的文件：没有固件、IPSW 或系统镜像。仅有的 iOS 画面是下面几张手机截图。

## 截图

Redmi K40 上的 iOS 27.2，2026 年 12 月 27 日到 29 日，画面由手机的 GPU 绘制。

<table>
  <tr>
    <td align="center"><img src="Documentation/assets/alioth/ios27-lock-screen-2026-12-27.jpg" width="195" alt="Redmi K40 上的 iOS 27.2 锁屏"></td>
    <td align="center"><img src="Documentation/assets/alioth/ios27-home-screen-2026-12-29.jpg" width="195" alt="Redmi K40 上的 iOS 27.2 主屏幕"></td>
    <td align="center"><img src="Documentation/assets/alioth/ios27-calculator-2026-12-27.jpg" width="195" alt="Redmi K40 上 iOS 27.2 的计算器"></td>
    <td align="center"><img src="Documentation/assets/alioth/ios27-about-2026-12-28.jpg" width="195" alt="Redmi K40 上 iOS 27.2 的「关于本机」"></td>
  </tr>
  <tr>
    <td width="25%">锁屏。</td>
    <td width="25%">主屏幕，屏幕原生的 1080 x 2400，带「备忘录」和「日历」小组件。</td>
    <td width="25%">计算器。</td>
    <td width="25%">设置 > 通用 > 关于本机。系统把这台手机当成 iPhone 11。目前在内存里运行，所以没有容量可显示；序列号已遮住。</td>
  </tr>
  <tr>
    <td align="center"><img src="Documentation/assets/alioth/ios27-bluetooth-2026-12-28.jpg" width="195" alt="Redmi K40 上 iOS 27.2 的蓝牙设置，已连接另一台手机"></td>
    <td align="center"><img src="Documentation/assets/alioth/ios27-safari-2026-12-28.jpg" width="195" alt="Redmi K40 上 iOS 27.2 的 Safari，打开谷歌"></td>
    <td align="center"><img src="Documentation/assets/alioth/ios27-notes-2026-12-28.jpg" width="195" alt="Redmi K40 上 iOS 27.2 的备忘录和键盘"></td>
    <td align="center"><img src="Documentation/assets/alioth/ios27-customize-2026-12-29.jpg" width="195" alt="Redmi K40 上 iOS 27.2 的锁屏编辑"></td>
  </tr>
  <tr>
    <td width="25%">设置 > 蓝牙，刚和另一台手机配对并连接上。</td>
    <td width="25%">Safari 通过 Wi-Fi 打开谷歌，画面是屏幕自己的 1080 x 2400。热搜列表已模糊处理。</td>
    <td width="25%">备忘录和键盘，同样是 1080 x 2400。</td>
    <td width="25%">锁屏编辑页（长按锁屏，再点「自定」）。</td>
  </tr>
</table>

## 状态

截至 2026 年 12 月 29 日。**iOS 27.2 可以启动到主屏幕，App 能打开，画面全部由 GPU 绘制。** 只在内存里运行：不往手机里写任何
东西，重启后什么都不保留，手机回到 Android。

| 项目 | 状态 |
| --- | --- |
| 启动 | 从内存启动，内核启动后约一分钟到锁屏。 |
| 触摸 | 能用。 |
| GPU（Adreno 650）、Metal | 能用，走的是 HakiOS 自己的 Metal 驱动 Arcturus Engine。用我们的 [System Check](https://github.com/xiongnemo/ios-system-check) 跑 Metal 测试：194 项里 189 项通过，0 项失败，5 项跳过（build 84，12 月 29 日，没有为它们打开任何开关）。曲面细分、深度解析、扩展颜色、二进制归档、由 GPU 写入的绘制命令，所有应用[默认就能用](graphics/arcturus/README.md#per-process-defaults-on-alioth)；应用的内存只要布局合适，就直接和 GPU 共用，不再复制。驱动对外仍自称 Apple2 级别的设备。频率按负载在 305 到 670 MHz 之间自动调节，发热时会降频。 |
| 流畅度 | 不带显示参数时为 60 Hz。[alioth 预设](arch/arm64/configs/alioth_defconfig) 保留 `fb_hz=60` 并请求 120 Hz，实测面板切换成功后才上报 120 Hz。实际帧率随场景变化。在一组原生尺寸滚动对照中，允许 CoreAnimation 轮换第三张面后，驱动每秒完成的帧数从 61 提高到 86。12 月 28 日跑的 12 轮 120 Hz 测试，结束后都恢复了 60 Hz。 |
| 画面尺寸 | 预设使用 1080 x 2400 直扫，已带 `statusbar_native=1` 显示时钟。此尺寸下紧凑状态栏右侧整体向内移 55 像素。用 `statusbar_trailing=PT` 指定内移点数（0–32，0 恢复旧位置）。在这个尺寸下，实测面板为 120 Hz 且至少有三个直扫槽时，默认的 `fb_swap_wait=2` 会报告一帧何时上屏、何时退出。其他情况包括 60 Hz 和常规的 828 x 1792 均立即答复。用 `fb_swap_wait=0` 可始终立即答复，`1` 强制跟踪。面池大小不变。打开设置时曾短暂出现画面撕裂。 |
| 屏幕亮度 | 能用，可以在控制中心调，也能自动调节；加上 `bl_tick=16` 后变化平滑。默认关闭。 |
| CPU 频率和发热 | 能用：最高 2419 和 2841 MHz，按负载调节，手机发热时会降频。 |
| 电量 | 真实电量，读自手机的电量计。 |
| 扬声器 | iOS 自己的声音能从两个扬声器放出来，目前只试过较小的音量。默认关闭。 |
| 加速度计、陀螺仪 | 能用，默认关闭。 |
| 光线传感器 | 能找到，也会把读数交给 iOS；目前只在黑暗中试过。默认关闭。 |
| 振动马达 | 手上能感觉到振动（12 月 28 日），但每次启动后的头几分钟没有，原因还不清楚。默认关闭。 |
| 侧边键、音量键 | 能用：侧边键可以熄屏、亮屏，音量键有反应。 |
| Wi-Fi | 能连上网络（有 5 GHz 时优先连 5 GHz）、能收发数据。默认关闭。 |
| 蓝牙 | 芯片已经交给 iOS，设置里显示「打开」，可以和触摸屏、Wi-Fi、声音、120 Hz 同时用。已经搜到另一台手机，核对两边的数字后配对并连接成功（12 月 28 日）。还没试过耳机、键盘等配件。默认关闭。 |
| NFC | 芯片有应答；在 iOS 27 上还没读过卡。默认关闭。 |
| 红外发射、手电筒 | 红外发射电路能发出测试信号，还没对着电视试过；手电筒模块有应答，还没点亮过。两个都默认关闭。 |
| GPS | 基带里的接收机能用：在室内、没有任何辅助数据时，四分钟得到第一个位置。iOS 自己的定位服务还没试过。默认关闭。 |
| 麦克风、相机、电话 | 不能用。 |
| 「备忘录」和「日历」小组件 | 12 月 29 日起能显示内容。 |
| 锁屏的「自定」 | 12 月 29 日起能打开；还没用它改过并保存壁纸。 |

和上游一样，「在手机上看到」「在 QEMU 里能跑」「电脑上的测试通过」是三回事。上表除非另外注明，写的都是在手机上看到的。细节、
启动参数和每个部分需要的文件，见[板级 README](arch/arm64/boot/dts/alioth/README.md)（英文）。

在 60 Hz 下[测量显示时钟](workbench/alioth-panel.md)可用 `alioth_scan_probe=1 alioth_panel=2`。
这项检查默认关闭。开启后会暂时把 MDP 时钟接到计数器，本轮停用翻页显示。检查过程不向屏幕发送命令，也不申请调整电压。

## 这台手机比 HakiOS 多需要的

- **没有指针认证（PAC）。** K40 的 CPU 是 ARMv8.2：这台手机上 Android 的 `/proc/cpuinfo` 里没有 PAC（也没有 JSCVT 和
  ILRCPC）。HakiOS 为这类手机准备了办法：在电脑上用 `arch/arm64/tools/pacstrip.c` 改写 Darwin 文件里的 PAC 指令，剩下的由内核
  陷入后模拟（`arch/arm64/kernel/a64emu.c`）。本分支加了统计：按 CPU、类别和地址给这些陷入计数，写进引导程序的日志
  （`a64emu_stats.c`），用来看模拟的开销有多大。
- **没有 `darwin` 分区。** 系统镜像打算放在 Android 的 DSU 镜像里，由引导程序当作 `dsu` 分区提供，和 16.5 移植的做法一样。
  iOS 27 还没试过这条路：到目前为止都是把镜像装进内存启动，所以镜像必须小于 4 GiB。
- **手机的 UEFI**（Mu-Silicium 构建）里带有厂商的驱动，所以不公开。

你知道吗？[为什么备忘录横过来有时像 iPad，有时像 iPhone](Documentation/did-you-know.md#你知道吗)。

## 本分支的内容

在 `common` 之上：

- `arch/arm64/boot/dts/alioth/`：板级包。先由 `tools/boards.py new` 根据手机自己的设备树生成（设备树从不提交），再对照 16.5
  移植里这台手机的驱动和 Linux 的 SM8250 文件逐项手工核对。
- `.github/workflows/alioth.yml`：编译内核、引导程序和这台手机的第一个镜像，在 QEMU 的 UEFI 里启动引导程序，在 QEMU 里把内核
  启动到第一个进程，并跑本分支改动部分的主机测试。HakiOS 自己的检查流程不在这里运行。
- `arch/arm64/kernel/a64emu_stats.c`：陷入模拟的计数。
- 内核 GPU 驱动和 Arcturus Engine 里的 Adreno 650 支持、按负载调频，以及由显示硬件直接输出画好的画面。
- 这台手机各个部件的驱动，大多参照 16.5 移植：触摸屏、扬声器功放、振动马达、传感器、电量计、Wi-Fi、蓝牙、NFC、红外发射、手电筒、屏幕亮度。
- 来自 [olzhas0986](https://github.com/olzhas0986) 的 POCO F4（`munch`，同样是骁龙 870）移植，保留原提交和作者：分块的引脚控制器、
  recount 的数组，以及用 theos 的 ld64 链接的文件所需的 arm64e CPU 子类型（[NOTICE.md](NOTICE.md)）。

## 编译

- 用 CI：每次推送到 `alioth` 都会编译，也可以在 Actions > alioth > Run workflow 手动启动。产物 `alioth-dev` 里有内核、引导程序和
  `alioth.payload`，绝不包含 IPSW、iPhone 身份信息或固件。
- 手动编译：按 HakiOS 的步骤（[Documentation/building.zh.md](Documentation/building.zh.md)），板子选这一块，例如
  `tools/image.py build --board alioth --defconfig phone_first`。

启动还需要一些永远不会放进仓库的东西：放在 `firmware/alioth/uefi/` 的手机 UEFI 构建、从你自己手机里取出的固件，以及 Apple 的文件
（在你自己的电脑上做成系统镜像）。UEFI 用 `fastboot boot` 启动。

## 致谢

- [HakiOS kernel](https://github.com/oosexgang/hakios-xnu-kernel) 及其开发者：@oodze、@netusd、@chainarb、@wryzzew、@hxfuxyyXD、
  @hualuo520（Rhaenja Hun｜杭润嘉）。除了上面列出的内容，这个仓库都是他们在 Apple 的 XNU 上做的工作。
- [olzhas0986](https://github.com/olzhas0986)：POCO F4 移植，以及本分支上来自该移植的提交。
- [hakios-r8q](https://github.com/LeSteakDePoulet/hakios-r8q)（Galaxy S20 FE，同样是 SM8250）：展示了 Adreno 650 在 Metal 下运行。

## 许可证

和 HakiOS 相同：我们自己的工作用 MIT（`LICENSES/preferred/MIT`）；扩展 Apple 内核的部分和来自 HakiOS 的部分用 APSL 2.0
（`LICENSES/other/APSL-2.0`）。清单见 [NOTICE.md](NOTICE.md)。