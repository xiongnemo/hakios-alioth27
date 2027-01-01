# 每个功能需要什么

> 英文原文：[features.md](features.md)，译自提交 9f856822。译文如与原文不一致，以原文为准。

板子在其 `board.dts` 的 `features` 中列出它可以启动的驱动。每个驱动首先需要知道东西在哪里：SoC 文件中的某些
section（同一 SoC 的所有手机共用），以及对于板上的部件，板级文件中的某个 section。板子列出了某个功能却缺少这些
section 时，`tools/boards.py check` 拒绝它；`tools/boards.py status NAME` 对单台手机给出同样的结论。

原文由 `tools/boards.py features` 根据检查器使用的表格生成，有测试保证两者一致；本译文中的表格是翻译时的样子，
以原文为准。每个键的含义见 `arch/arm64/boot/dts/_template/soc.dtsi` 和 `arch/arm64/boot/dts/_template/board.dts`。

| 功能 | SoC 文件 | 板级文件 | 启动参数 |
|---|---|---|---|
| `cpufreq-epss` | `cpufreq { }` | 无 | `cpufreq=1` |
| `ddr-rpmh` | `rpmh { }` | 无 | `ddr=1` 只观察；`ddr=2` 配合 `cpufreq=1` 投票 |
| `battery-uefi` | 无 | 无 | `battery=1` |
| `battery-fg-gen4` | `spmi { }` | `fuel-gauge { }`：`charge`、`info`、`charger`、`usb` | `battery=1` |
| `buttons-pmic` | `spmi { }` | `buttons { }`：`pon`、`volume-up` | `buttons=1` |
| `adsp` | `rpmh { }`；`ipc { }` | `adsp { }`：`firmware`、`memory`、`memory-size` | `adsp=1` |
| `slpi` | `rpmh { }`；`ipc { }`；`smmu { }` | `slpi { }`：`firmware`、`memory`、`memory-size` | `slpi=1 sensors=1 slpi_step=1`（只看不启动）；`slpi_step=4` 到 `8` 启动它并读取传感器 |
| `venus` | `video { }`；`clocks { }`；`rpmh { }`；`smmu { }`：`venus-stream` | `venus { }`：`firmware`、`memory`、`memory-size` | `venus=1 venus_step=1` 给视频单元供电并读取其版本；`venus_step=2` 及以上启动它的固件并与之通信 |
| `touch-goodix` | `pins { }`；`clocks { }`；`rpmh { }` | `touch { }`：`serial-engine`、`clocks`、`vote-register`、`votes`、`bus-pins`、`interrupt`、`reset`、`io-supply`、`analog-enable`、`vendor-pins`、`coordinates` | `touchscreen=1` |
| `touch-ft3658u` | `pins { }`；`clocks { }`；`rpmh { }` | `touch { }`：`serial-engine`、`clocks`、`vote-register`、`votes`、`bus-pins`、`interrupt`、`reset`、`io-supply`、`analog-supply` | `touchscreen=1` |
| `speaker-aw88261` | `pins { }`；`clocks { }`；`rpmh { }`；`smmu { }`：`audio-stream` | `speaker { }`：`sda`、`scl`、`addresses`、`interrupts`、`sound-pins`、`sound-function` | `speaker_probe=N` 只观察；`sound=N` 配合 `adsp=1` |
| `speaker-cs35l41` | `pins { }`；`smmu { }`：`audio-stream` | `speaker { }`：`sda`、`scl`、`addresses`、`interrupts`、`sound-pins`、`sound-function`、`mi2s`、`mi2s-line`、`reset` | `speaker_probe=N` 只观察；`sound=N` 配合 `adsp=1` |
| `haptic-aw86927` | `pins { }` | `haptic { }`：`sda`、`scl`、`reset`、`interrupt`、`f0-calibration` | `haptic=N` |
| `haptic-aw8697` | `pins { }` | `haptic { }`：`sda`、`scl`、`reset`、`interrupt`、`f0-calibration` | `haptic=N` |
| `nfc-sn100` | `pins { }` | `nfc { }`：`sda`、`scl`、`enable`、`download`、`interrupt`、`clock-request`、`address` | `nfc=1`；`nfc=2` |
| `ir-geni-spi` | `pins { }`；`clocks { }`；`smmu { }` | `ir { }`：`serial-engine`、`wrapper`、`vote-register`、`clocks`、`clock-source`、`votes`、`pins`、`function`、`stream` | `ir=1` 只观察；`ir=2` 发送程序给的红外帧 |
| `torch-pm8350c` | `spmi { }`：`channels` | `torch { }`：`flash`、`alarm` | `torch=1` 只观察；`torch=3` 是给 Darwin 用的手电筒 |
| `torch-pm8150l` | `spmi { }`：`channels` | `torch { }`：`flash`、`alarm` | `torch=1` 只观察；`torch=3` 是给 Darwin 用的手电筒 |
| `camera-sm7325` | `spmi { }`：`channels`；`pins { }`；`clocks { }`；`rpmh { }`；`smmu { }`：`camera-stream`；`camera { }` | `camera { }`：`pmic-pins`、`pmic-reset`、`sensors` | `cam=N` |
| `wifi-wcn6750` | `rpmh { }`；`pins { }`；`spmi { }`；`ipc { }`；`smmu { }`：`wifi-stream` | `wifi { }`：`radio-model`、`dsp-memory`、`dsp-memory-size` | `wifi=1` |
| `wifi-qca6390` | `pcie { }`；`clocks { }`；`rpmh { }`；`pins { }`；`smmu { }`：`wifi-stream` | `wifi { }`：`radio-model`、`enable`、`perst`、`clkreq`、`wake`、`rails`、`rails-mv`、`firmware`、`image`、`m3` | `wifi_step=1` 只观察；`wifi_step=2` 到 `5` 逐步前进，直到一次扫描；`wifi=1` 是给 Darwin 用的全部 |
| `mic-wcd938x` | `pins { }`；`lpass { }` | `mic { }`：`codec-reset` | `mic=N` 配合 `adsp=1` |
| `display-scan` | `display { }`：`intf1`；`clocks { }`：`gcc-disp-ahb-cbcr`、`dispcc`、`dispcc-mdss-gdscr`、`dispcc-mdss-ahb-cbcr` | 无 | `fb_scan=1`，默认值 |
| `gpu-a660` | `adreno { }`；`clocks { }`：`gcc-disp-ahb-cbcr`；`rpmh { }` | `gpu { }`：`model`、`chip-id`、`firmware`、`gmem-kb`、`primitive-fifo`、`hang-cycles`、`speed-fuse`、`gaming-fuse`、`highest-bank-bit`、`gcc-debug-gpucc`、`speeds-khz`、`speed-levels`、`default-speed` | `gpu=1` |
| `virtio` | `virtio { }` | 无 | `virtio_net=1`、`virtio_input=1` |
| `cpufreq-scmi` | `scmi-perf { }` | 无 | `scmi_perf=1` |
| `bluetooth-wcn-uart` | `pins { }`；`clocks { }`；`rpmh { }`；`spmi { }`：`channels` | `bluetooth { }`：`serial-engine`、`wrapper`、`clocks`、`clock-source`、`vote-register`、`votes`、`uart-pins`、`uart-function`、`enable-ppid`、`sw-ctrl`、`supplies`、`supply-mv`、`rf-clock` | `bt=-1` 只观察；`bt=1` 上电并识别；`bt=2` 再交给 Darwin |
| `modem-sm7325` | 无 | 无 | `modem=1` |
| `modem-sdx55` | `pcie-modem { }`；`clocks { }`；`rpmh { }`；`pins { }`；`spmi { }`：`channels`；`smmu { }`：`modem-stream` | `modem { }`：`pon`、`status-out`、`error-out`、`status-in`、`error-in`、`perst`、`clkreq`、`wake`、`rails`、`rails-mv`、`bus`、`window`、`firmware`、`files` | `mdm=1` 只观察；`mdm=2` 到 `6` 逐步前进，直到调制解调器的服务；`mdm=7` 是给 Darwin 用的 GNSS 接收器 |
| `imu-lsm6dso` | `pins { }` | `imu { }`：`sda`、`scl`、`interrupt`、`address`、`full-scale`、`mount` | `sensors=1` 只观察；`sensors=2` 跟随屏幕方向 |
| `imu-bmi160` | `pins { }` | `imu { }`：`sda`、`scl`、`interrupt`、`address`、`full-scale`、`mount` | `sensors=1` 只观察；`sensors=2` 跟随屏幕方向 |
| `touch-ft5x06` | `pins { }` | `touch-i2c { }`：`sda`、`scl`、`interrupt`、`reset`、`address`、`contacts`、`coordinates` | `touchscreen=-1` 只观察；`touchscreen=1` |
| `bluetooth-wcn6750` | `pins { }`；`clocks { }`；`rpmh { }` | `bt-wcn6750 { }`：`serial-engine`、`wrapper` | `bt=-1` 只观察；`bt=1` 识别控制器；`bt=2` 是给 Darwin 用的蓝牙 |

亮度（`backlight { }`）、温度下限（`thermal { }`）、PMIC 的时钟（`rtc { }`，需要 SoC 文件中有 `spmi { }`）以及
允许写入的分区（`storage { }`）不是功能：板子给出相应的 section 就拥有它们。`display-scan` 也跟随视频模式面板的
读出。当 `touch-ft5x06` 的 `touch-i2c { }` 指定了稳压器（`io-supply`，或带 `analog-millivolts` 的
`analog-supply`）时，SoC 文件中也需要 `rpmh { }`：常开的电源不写出来。

“无”是检查器的要求，而不是驱动对手机的需要。`modem-sm7325` 在代码中写有 SM7325 存放共享内存、命令数据库和
调制解调器内存的位置（`drivers/board/mpss.c`）：它适用于这颗芯片上、内存映射相同的手机。`battery-uefi` 显示加载器
从固件中读到的内容：使用这里的加载器时，即板级文件 `loader { }` 中的 `uefi-charger`。
