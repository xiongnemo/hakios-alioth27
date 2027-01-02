# 在 Redmi K40 / POCO F3 / 小米 Mi 11X（`alioth`）上运行 iOS 27

[English](README.md) · 中文

> 英文原文：[README.md](README.md)，译自提交 b00ca9c0。译文如与原文不一致，以原文为准。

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
[hakios-alioth](https://github.com/xiongnemo/hakios-alioth)。这台手机的驱动先在那边开发和验证。

## 快速开始

**从内存试用 iOS 27.2。** [预发布 kit](https://github.com/xiongnemo/hakios-alioth27/releases) 在自己的电脑上组装镜像。
手机的引导加载程序要已解锁，Android 已有 root 权限并打开 USB 调试，另需一根 USB 数据线。
先看[准备步骤和返回 Android 的方法](Documentation/alioth-kit.zh.md)。

- **Windows 加 WSL** — 解压 kit，双击 `assemble.bat`，完成后在新生成的 `ios27-alioth` 文件夹里双击 `start.bat`。
- **Linux** — 在解压后的 kit 目录运行 `./assemble.sh`，完成后运行 `./assemble.sh start`。
- **从代码树启动** — 在 Linux 或 WSL 中先运行 `scripts/alioth.sh all`，完成后运行 `scripts/alioth.sh start`。

重启回 Android，本次 iOS 的数据会全部丢失。**不要转发组装产物。** 里面有 Apple 文件、本机固件和你填过的 Wi-Fi 密码。请分享发布页链接。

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
    <td width="25%">设置 > 通用 > 关于本机。系统把这台手机当成 iPhone 11。截图时从内存启动，序列号已遮住。</td>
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

截至 2027 年 1 月 1 日，**Redmi K40 上的 iOS 27.2 能启动到主屏幕**。内存启动重启后不保留改动。kit 只从内存启动。下表也列出存储启动和相机等单独的开发试验。下表区分**机主**亲手试过的操作和真机**日志**记录的结果。只在电脑上测过的功能不算通过。

| 项目 | 状态 | 真机验证范围 |
| --- | --- | --- |
| 内存启动 | 能用 | 日志 · 内核启动后约一分钟到锁屏，重启回到 Android。 |
| 从存储启动 | 部分可用 | 日志 · 实验性 Android DSU 方案。加载器从存储读出系统镜像，iOS 挂载 48 GiB 数据卷后进入主屏幕，重启后仍能打开写过的备忘录。 |
| 显示 | 能用 | 机主、日志 · 1080 × 2400，120 Hz 直扫，匹配的版本可以压缩直扫。退出时恢复 60 Hz。切换 App 仍有卡顿。 |
| 屏幕亮度 | 能用 | 机主 · 控制中心手动调节和自动亮度都试过。 |
| 触控 | 能用 | 机主、日志 · 在触摸屏上点按、滚动和切换 App。 |
| 侧边键和音量键 | 能用 | 机主 · 熄屏、亮屏、调高和调低音量。 |
| Adreno 650 / Metal | 能用 | 日志 · Arcturus 绘制主屏幕和 App。2027 年 1 月 1 日 [System Check](https://github.com/xiongnemo/ios-system-check) 共测 214 项图形功能，**208 通过、0 失败、6 跳过**，无崩溃。这一轮里，GPU 画完后 0.25 毫秒内就通知到 App。GPU 卡死约五秒后会重新启动，系统继续运行，试了三次都成功。 |
| CPU 调频和温控 | 能用 | 日志 · 两个 CPU 簇分别达到 2419 和 2841 MHz，升温后会降频。 |
| Wi-Fi | 能用 | 机主、日志 · 入网，在两个频段传输过数据，用 Safari 浏览网页。 |
| 蓝牙 | 部分可用 | 机主 · 与另一台手机配对并连接。耳机和其他配件未测。 |
| 音频输出 | 部分可用 | 机主、日志 · 两个扬声器都能播放系统声音。功放数字增益上限为相对满刻度 −12 dB，缺少手机自带的校准文件时为 −30 dB。未测实际声压。 |
| 麦克风输入 | 未测试 | 日志 · 只收到编解码器生成的数字零，尚未验证真实采音。 |
| 后置相机 | 部分可用 | 机主、日志 · IMX582 主摄能实时取景，1× 和 2× 裁切拍的照片都进了图库。白天室内取景每秒 30 帧，由 GPU 出图。有一次看到画面里闪黑块，之后还没再抓到。kit 默认关闭相机。成片为 4:3，视野与取景一致。 |
| 其他镜头 | 还不行 | 日志 · 相机 App 默认只用后置主摄。各加一个开机参数（`cam_wide=1`、`cam_front=1`）后，超广角和前置在开发试验里能取景、能拍照，颜色还没有人看过。微距还没试过。 |
| 录像 | 部分可用 | 日志 · 相机 App 能录 1920 × 1080、每秒 30 帧的视频，由手机自带的编码器编码，能在图库里播放。其他 App 也能写入和导出 H.264、HEVC 视频，但个别画面可能出错，修复还在测试。带声音的录像还没测过。kit 默认关闭相机。 |
| 手电筒 | 能用 | 机主、日志 · 在控制中心开关并调节亮度。 |
| NFC | 部分可用 | 机主、日志 · 测试读卡程序连续多次读到非接触式卡。Core NFC 和支付未验证。 |
| 定位和 GPS | 部分可用 | 日志 · 前台 App 能收到位置：靠 Wi-Fi 马上就有，误差约 18 米。靠卫星约四分钟后出现，室内最好 12 米。GPS 接收机默认关闭（`mdm=7`）。 |
| 蜂窝通信 | 不能用 | 日志 · 只做过无 SIM 卡、低功率状态下的基带诊断。电话、短信和蜂窝数据均不可用。 |
| 电量计 | 能用 | 日志 · iOS 读取手机的电量计，百分比可能与 Android 不同。 |
| 充电 | 部分可用 | 日志 · 能识别电脑 USB 口，输入限流 500 mA。负载高时电量仍可能下降。墙充和快充未测。 |
| 加速度计和陀螺仪 | 能用 | 日志 · 两者都有读数。 |
| 指南针方向和设备姿态 | 部分可用 | 日志 · 喂入“手机在转”的模拟数据后，iOS 给 App 的方向会跟着转（每 10 秒 281–290 度，喂入的是 286 度），App 自己算的姿态也对（286–287 度）。之后还没有人看过指南针 App。 |
| 光线传感器 | 能用 | 机主、日志 · iOS 收到读数并自动调节亮度。 |
| 振动 | 部分可用 | 机主 · 开机几分钟后能感觉到振动。 |
| 红外发射 | 部分可用 | 日志 · 控制器发出过测试帧，未用接收器检查。 |
| 备忘录和日历小组件 | 部分可用 | 日志 · 从内存启动时有内容，从存储启动并沿用上次的数据时也有。 |
| 锁屏自定 | 部分可用 | 日志 · 能打开编辑页，尚未验证修改并保存。 |

面板刷新率和 App 实际帧率是两个指标。打开设置时曾出现短暂撕裂。显示时序、固件和启动参数见[板级 README](arch/arm64/boot/dts/alioth/README.md)（英文）。GPU 按负载和温度在 305–670 MHz 间调节。Arcturus 报告 Apple2 家族，[默认启用的 Metal 功能](graphics/arcturus/README.md#per-process-defaults-on-alioth)另有说明。

在 60 Hz 下[测量显示时钟](workbench/alioth-panel.md)可用 `alioth_scan_probe=1 alioth_panel=2`。
这项检查默认关闭。开启后会暂时把 MDP 时钟接到计数器，本轮停用翻页显示。检查过程不向屏幕发送命令，也不申请调整电压。

## 这台手机比 HakiOS 多需要的

- **没有指针认证（PAC）。** K40 的 CPU 是 ARMv8.2：这台手机上 Android 的 `/proc/cpuinfo` 里没有 PAC（也没有 JSCVT 和
  ILRCPC）。HakiOS 为这类手机准备了办法：在电脑上用 `arch/arm64/tools/pacstrip.c` 改写 Darwin 文件里的 PAC 指令，剩下的由内核
  陷入后模拟（`arch/arm64/kernel/a64emu.c`）。本分支加了统计：按 CPU、类别和地址给这些陷入计数，写进引导程序的日志
  （`a64emu_stats.c`），用来看模拟的开销有多大。
- **没有单独的 `darwin` 分区。** 内存试验要求系统镜像能一次传完，大小须低于 4 GiB。
  存储试验使用独立的 Android DSU 分区，分别存放 iOS 27 系统镜像和数据卷。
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