# 启动参数

> 英文原文：[boot-args.md](boot-args.md)，译自提交 465efb99。译文如与原文不一致，以原文为准。

英文原文列出内核读取的每一个启动参数（三百多个），按读取它们的文件分组。它由 `tools/bootargs.py` 根据
`kernel/overlay` 和 `kernel/patches` 生成（`make docs`），每个参数的说明就是代码旁边的注释原文。因此那张表没有
翻译：它随源码变化，注释也以英文写成。本文翻译它的说明部分，并列出移植一部新手机时最先用到的参数。

- 参数用 `--boot-arg NAME=VALUE` 传给启动工具，或者写在加载器的命令行中。板级文件 `boot { }` 节的 `bootargs`
  是一次普通运行使用的参数，`--boot-arg NAME=VALUE` 会添加到其中或替换其中的一个
  （`arch/arm64/boot/dts/_template/board.dts`）。
- 没有给出的参数会让它的功能保持关闭，除非说明中另有说法：手机硬件的驱动在被要求之前什么也不做。
- 还没有注释提到的参数，在原文中显示为“—”（原文写出了个数）。
- 要为一个参数写说明，在读取它的地方旁边写一条含有 `name=` 的注释，然后运行 `make docs`。
- Apple 自己的启动参数（`debug=`、`serial=`、`-v` 等）与任何 XNU 中一样有效，不在列表中。

## A650 片元波宽

A650 上所有进程默认 `metal_fs_wave=256`。片元阶段不超过 256 个 32 位字时使用 64 宽的波，较长的阶段保留编译器的选择。
`=0` 恢复编译时的波宽，`=1` 只缩窄读底色的片元阶段，`=2` 只缩窄其余片元阶段，`=3` 两者都选。
大于 3 的 N 是包含端点的字数上限。

## A650 合成器

以下参数由用户态引擎读取。`metal_cover` 和 `metal_gmem_native` 可分别用 `=0` 关闭、用 `=进程名` 改为只给该进程开启，或用 `=1` 给所有进程开启。

| 参数 | 默认值 | 作用 |
| --- | --- | --- |
| `metal_cover` | `backboardd` | 省去已证明完全被覆盖的绘制和符合条件的颜色 0 瓦片装入 |
| `metal_cover_part` | 随 cover 开启 | 覆盖矩形只占部分画面时也可省去被它完全遮住的绘制。用 `metal_cover_part=0` 只保留整趟覆盖判定 |
| `metal_gmem_native` | `backboardd` | 为原生大小和补齐尺寸的全屏目标重新判断是否用 GMEM |
| `metal_gmem_split` | 关 | 用 `metal_gmem_split=backboardd` 试验在最后一次使用辅助颜色附件后拆趟 |

要退回旧默认值，使用 `metal_cover=0 metal_gmem_native=0 metal_fs_wave=0` 并省略拆趟参数。
显式指定 `metal_gmem_off`、`metal_gmem_draws` 或 `metal_gmem_cycle` 会关闭原生选路和拆趟。
启用 `metal_merge` 或指定 grid、single、scroll 布局试验时关闭拆趟。遮挡判定独立。详见[引擎说明](../graphics/arcturus/README.md#a650-compositor-options)。

## A650 压缩屏幕

K40 的 EFI 加载器按 `board.dts` 补齐缺失的 `bl_auto=1 alioth_panel=120 fb_alioth_pool=1 fb_ubwc=2`。各项独立，显式值优先。
`bl_auto=0` 关闭自动亮度，原来的固定初值另加 `bl_level=300`。`alioth_panel=0` 保持固件时序，`fb_alioth_pool=0` 停用加载器显示池。
非零 `fb_hwc` 不自动补刷新率和压缩参数，保留 60 Hz 线性实验。锁拍、合并和改名仍默认关闭。
`CONFIG_LOADER_DISPLAY_DEFAULTS=n` 重新构建加载器可整体停用。旧加载器不会补参数。

`fb_ubwc=2` 发起自动协商，alioth 要先核实 120 Hz、四个原生直扫槽、`fb_swap_guard=2` 和显示管线状态。
加载器须提供匹配的截图协议，`backboardd` 的引擎须在首次分配显示面前确认布局。未满足条件时保留线性，日志给出原因。
`fb_ubwc=0` 强制线性。`fb_ubwc=1` 保留原手动试验，包括 60 Hz 路径，需自行配齐加载器、内核和引擎。

`fb_black=1` 仅供 K40 排查取景黑块，默认关。需原生 1080×2400 和线性换面，建议显式传 `fb_ubwc=0`。
每次确认换面后，在取景区按 24×28 网格读 RGB，忽略透明度。遇压缩面或双层直扫就跳过。读数超过 300 微秒，后续减半，最低 42 点。
有换面时每 5 秒报黑点为零、1 至 20、超过 20 的帧数和读取耗时。前 20 次从零跳到 9 点以上，另报位图和紧接一次换面是否恢复。
采样时写者或前缓冲变化会作废这帧。仅用于测量内存中的显示源，不能据此排除网格间或面板自身的闪烁。

`fb_health=1` 仅用于 K40，默认关。每 5 秒汇总显示欠载和重复扫描的签名变化。只清 TOP0 中断的第 26 位。
每窗的 `top_or` 为有效状态的按位或，`bad_win` 为看到 DSI0 错误的累计窗口数。共享的 DSI 错误不清除，同一错误可能跨窗。
`tx` 给出 DSI 送帧忙和写指针传输时间的最小值、中位数、最大值（微秒），`pm` 为最大采样半宽。
`over` 的下界已超过周期，`near` 跨越判定边界。忙时遇到下一次写回绕也可能是漏采空闲。
`late` 是连续两个周期以上未见读指针回绕的次数。息屏、失钟或采样间隔超过四分之一周期会放弃当前计时。
不会启动 MISR。若 `compared=0`，就没有可比样本，不能由 `change=0` 判断扫描正常。

`fb_60_after=N` 只供 K40 同轮目视对照，默认关。N 取 10 到 3600，单位秒，从显示服务启动计时。
已验证 120 Hz、原生四槽直扫、保护等级 2、无 HWC 和锁拍时，到点后下一次呈现先等前帧锁存，再独占命令队列切面板与 TE 到 60 Hz。
切换期间保留前帧，短暂停顿。MDP 仍为 400 MHz，显示给应用的 120 Hz 模式、GPU 调频策略和扫描面布局不变。
看 `alioth-panel: compare60 verified` 和随后每秒约 60 次传输。拒绝时不切换，结果未知时停止新换面并保留退出恢复。
只开 `fb_health=1` 不会切换。

`fb_bw=1` 仅用于 K40，默认关，与 `fb_health` 独立。切换 120 Hz 前一次请求 MM0、MM1 的最大平均和峰值带宽。
查表失败不发送。超时表示结果未知，停止切换且不重试。请求保留至复位，回到加载器也不撤销。开关对照须分别从复位开始。

## K40 主摄分级试验

默认关闭。仅在机主在场时试写硬件。把原有的 `cam=0` 替换为本次的级别，不能追加同名参数。

| 参数 | 用途 |
|---|---|
| `cam_zoom=1` | K40 后摄的普通照片模式用全幅 1× 和 2× 数码裁切两个点，保留滑杆上限。有 `alioth_cam=1 cam=5` 时默认开，`=0` 恢复原来的倍率，`=2` 只记录原来的两组倍率和请求。 |
| `alioth_cam=1` | 选择 K40 的 IMX582。`cam=1` 上电读芯片号，`2` 写预览表，`3` 产生内部色条，`4` 验证传感器两帧，`5` 按应用请求取帧。 |
| `cam_lens=N` | 让 `cam=1`、`2`、`4` 试验另一颗传感器：`0` 主摄（与不写相同），`1` 前置，`2` 超广角，`3` 微距。`cam=3` 和 `cam=5` 带非零值时拒绝。 |
| `cam_bars=1` | 仅用于 `cam=4`：让所选传感器发出自带的八条彩条，取 8 帧，在最后一帧的原位内存里核对彩条。默认关。 |
| `cam_step=N` | 在该级的指定子步停下并回退。`cam=1` 的子步 1 只切换两道相机时钟门，2 加电源域，3 加 PM8008，4 读芯片号。 |
| `alioth_cam_nom=1` | 仅对实际使用 IFE 的 3 至 5 级，明确允许将共用的 MMCX、MX 票保持到复位。`cam=5 cam_fake=1` 不带此项，使用软件色条。 |
| `cam_43=1` | 仅为 IMX582 单后摄在照片模式使用的全幅 FES 30 帧格式提供 4032×3024 静态图，保留两路缩放器尺寸和显式宽幅输出池。默认关，`cam_43=0` 保留原 4224×2376 裁切。 |
| `cam_gpu=1` | K40 实拍主摄（alioth_cam=1 cam=5 alioth_cam_nom=1，cam_lens 省略或为 0）默认由 A650 处理 1×、2× 的 1504×1128 420f 取景。两档共用纹理表，2× 另复用相邻 RAW 字。已完成的迟帧照常交付。连续 8 帧超期或最近 60 次 GPU 取景中超过 20 次超期，改用 CPU 五秒后重试。提交前拒绝仍在本次流内保持 CPU。内核、相机库、引擎需配套。`cam_gpu=2` 只量等帧、租约交付、线程耗时和传感器周期。`cam_gpu=0` 关闭 GPU 取景。0 和 2 均用 CPU。各档都不改曝光和拍照。 |
| `camera_card=1` | 仅供测试，默认关。CPU 和 A650 取景显示同一张移动灰卡，配合 `cam_gpu=1` 可检查黑块和断条。照片保持原样。 |
| `cam_ae30=N` | K40 主摄实拍默认 3，其余默认关。1 在 16× 模拟增益内尝试回到 30 帧，2 允许回快档时数字增益到 2.25×、保持快档到 2.375×。3 按光线连续调到约 15–30 帧，单次帧长变化不超过 10%，数字增益最高 3.2×。照片沿用取景曝光，可能增加噪点。需配套内核。0 恢复原曝光策略。 |
| `cam_isp4=1` | 仅在 K40 的 IMX582 1× 主预览（1504×1128，420f）按 2×2 像素成组计算。保留原帧率、尺寸和照片处理。默认关。 |
| `cam_noiris=0` | K40 后摄只给静态照片，没有配套影片，所以采集格式和相机应用都报告不支持实况照片。有 `alioth_cam=1 cam=5` 时默认开，`=0` 恢复原样，`=1` 可在没有这两个词时打开。 |
| `cam_photo_jpeg=1` | 默认关。仅 K40 相机应用。让 CameraUI 像“设置 > 相机 > 格式 > 兼容性最佳”那样请求 JPEG，不改已保存的设置。由苹果的软件 JPEG 编码器代替软件 HEVC 编码器，后者每张 1200 万像素照片约用 1.5 秒、五个多核心。文件会更大，全景照片同样改用 JPEG，RAW 和录像不变。需配合识别此参数的内核及更新后的相机应用库。 |
| `cam_photo_trace=1` | 默认关。每个进程最多跟踪八次单拍。按毫秒记录请求至交图、交图至已旁路的降噪节点、编码节点输入至对应输出，以及 CameraUI 的本地保存回调。编码阶段另报相机服务进程的用户态和内核态 CPU 总耗时、平均占用核数与多张编码是否重叠，随后一行给出成品的编码、容器、文件头和字节数，JPEG 另报是否找到硬件编码器。两端独立编号。仅记录耗时和状态，不能据此判定图库同步完成。需配合识别此参数的内核及更新后的两个相机库。 |
| `cam_noover=1` | IMX582 单摄关闭主画幅修改时同时关闭来源的空间过采集，默认关。`cam_noprimary=0` 保留两项原值。`cam_preview_trace=1` 仅限量记录围栏、旋转和裁剪请求。 |

## 原文的分组

英文原文按以下六组排列，每组下面是读取参数的源文件，每个文件一张表：

| 原文标题 | 内容 |
| --- | --- |
| Display, graphics and input | 显示、GPU、触摸、按键、传感器 |
| Power, CPU and temperature | 电池、CPU 频率、温度、内存带宽、核心 |
| Sound, camera, haptics, flashlight | 音频 DSP、声音、麦克风、扬声器功放、相机、振动、闪光灯 |
| Wi-Fi, Bluetooth and network | Wi-Fi、蓝牙、基带、网络 |
| Storage and file systems | UFS、稀疏镜像、APFS、ramfs |
| Kernel core, processes and diagnostics | 系统调用、进程、返回加载器、诊断 |

要查某个参数的完整说明，在原文中搜索它的名称，再看表格所在标题中的源文件。

## 移植时最先用到的参数

这些是 [porting.zh.md](porting.zh.md) 第 4、5 步使用的参数，按尝试的顺序排列。每个驱动还要求板子列入它的功能，
否则日志中是 `...: disabled: this board's board.dts lists no "FEATURE"`（[troubleshooting.zh.md](troubleshooting.zh.md)）。

| 参数 | 作用 | 读取它的文件 |
| --- | --- | --- |
| `cpus=1` | 只用一个核心启动。这是 XNU 自己的参数；第一次启动用它，之后再用全部核心。 | XNU |
| `fb_scan=1` | 命令模式面板按面板自己的刷新写入画面，默认开启。 | `iokit/Kernel/MiniIOMobileFramebuffer.cpp` |
| `backlight=1`、`backlight=2` | 1 只读取 DSI 控制器的版本和状态并记录日志；2 通过 DCS 设置亮度。 | `bsd/dev/board/backlight.c` |
| `thermal=1`、`thermal=2` | 1（默认）只查看，每十秒记录一次最高温度，什么也不写；2 在过热时限制 CPU 频率。 | `bsd/dev/board/thermal.c` |
| `cpufreq=1` | 让每个核心分组运行在频率表中的一行上。没有它，所有核心都在 300 MHz。之后加上 `thermal=2`。 | `bsd/dev/board/cpufreq.c` |
| `cpuload=MS` | 每 MS 毫秒把每个核心的繁忙程度写进加载器的日志。 | `bsd/dev/board/bench.c` |
| `ddr=1`、`ddr=2` | 1 只读取命令数据库中内存总线的时钟管理器；2（与 `cpufreq=1` 一起）为带宽投票。 | `bsd/dev/board/ddr.c` |
| `buttons=1` | 读取 PMIC 上的按键并记录每次按下和松开。这个驱动只读取。 | `bsd/dev/board/buttons.c` |
| `battery=1` | 读取手机常驻 UEFI 报告的电池状态（功能 `battery-uefi`）。 | `bsd/dev/board/battery.c` |
| `touchscreen=-1`、`touchscreen=1` | -1 只查看引脚和芯片的身份，什么也不改；1 给触摸控制器上电、复位并读取触摸。 | `bsd/dev/board/goodix.c`、`fts.c`、`ft5x06.c` |
| `ft5x06_steps=N` | FT5x06 系列的启动在第 N 步之后停止，并关闭为这几步打开的电源。 | `bsd/dev/board/ft5x06.c` |
| `adsp=1` | 启动音频 DSP；声音（`sound=N`）、麦克风（`mic=N`）和传感器（`sensors=N`）都需要它。 | `bsd/dev/board/adsp.c` |
| `gpu=1` | 启动 GPU，交给窗口服务器绘制；需要小镜像中有 GPU 的固件。显示画面不需要它。 | `bsd/dev/board/adreno.c` |
| `bt=-1`、`bt=1`、`bt=2` | -1 只读取并记录；1 上电并读取控制器的版本，运行结束时断电；2 把控制器交给 Darwin（bluetoothd）。 | `bsd/dev/board/bt_uart.c`、`bt_wcn6750.c` |
| `wifi=1` | 启动 Wi-Fi 的全部所需步骤，把站点交给 Darwin。 | `bsd/dev/board/wifi.c` |
| `ufs_write=1` | 只有移植自己的分区（`/dev/rufs_darwin`）接受写入，且只接受整块；需要板级文件中的 `storage { }`。 | `bsd/dev/board/ufs.c` |
| `memfloor=MB` | 几个系统守护进程内存限制的下限；`memfloor=0` 关闭它。 | `bsd/kern/kern_exec.c` |

各个级别的确切含义以原文表格中的注释为准。
