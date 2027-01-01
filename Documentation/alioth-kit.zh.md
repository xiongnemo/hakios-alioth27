# 在 Redmi K40、POCO F3 或 Mi 11X 上从内存试用 iOS 27.2

> 英文原文：[alioth-kit.md](alioth-kit.md)，译自提交 da601bd4。译文如与原文不一致，以原文为准。

**预发布版。** 准备一台手机、一台电脑和一根 USB 数据线。先让手机进入 Android，在电脑上组装一次镜像。以后想试 iOS，直接从电脑启动即可。长按电源键约十秒就能重启回 Android。**重启会丢失本次 iOS 里的所有数据。**

本指南只把 iOS 加载到手机内存，不刷启动分区，不向手机存储写入 iOS，也不创建数据卷。项目另有存储启动试验，与本指南无关。开发者已经在 Redmi K40 上启动过 iOS。尚未在别人的电脑上从零走完这套流程，另外两款手机也未逐一验证。

## 1. 先检查条件

- 核对机型，只适用于 `alioth` 或 `aliothin`。手机必须**已经解锁引导加载程序**，Android 已有 root 权限。kit 不负责解锁或获取 root。试机前先备份重要数据。
- 等 Android 完全启动，解锁屏幕，在开发者选项中打开 USB 调试。用能传数据的线连接这台手机，拔掉其他手机，关闭安卓模拟器。先充足电，电脑 USB 口的供电可能抵不过手机耗电。
- 电脑用 Linux，或有可用 WSL 发行版的 Windows。推荐近期的 Debian 或 Ubuntu。Windows 用户先在 PowerShell 运行 `wsl -l -v`。还没有可用发行版时，按[微软的 WSL 安装说明](https://learn.microsoft.com/zh-cn/windows/wsl/install)操作，首次打开 Linux 时完成账户设置。我们是在 Windows 10 的 WSL 1 上组装和启动的，WSL 2 和纯 Linux 还没试过。
- 按当前脚本的首次检查，**Linux 工作区至少留 60 GiB**，成品文件夹另留约 5 GB。Windows 下也要检查存放 WSL 的磁盘和成品所在盘。选自己独用、不做云同步的目录，路径尽量短、不带空格。Linux 工作区必须区分文件名大小写。
- 组装期间保持联网。脚本从 Apple 下载 iPhone 11 对应的 iOS 27.2 系统包（IPSW，24B119，约 11 GB），另行下载工具和 UEFI 文件。电脑缺少依赖时，脚本可能询问是否用 `apt` 安装。此时的 Linux 密码提示属于电脑。

**不要转发组装产物。** 工作目录、用过的 kit 解压目录、固件、镜像和成品文件夹里可能包含 Apple 文件、手机固件、校准数据、网络地址和你填过的 Wi-Fi 密码。请把这些文件留在自己的电脑上。想推荐给别人，请发[发布页链接](https://github.com/xiongnemo/hakios-alioth27/releases)。

## 2. 选一种组装方法

### A. 用预发布 ZIP

在发布页下载名字形如 `alioth27-kit-…zip` 的附件。用 PowerShell 的 `Get-FileHash` 或 Linux 的 `sha256sum` 加实际文件名，和同一版校验表里的 SHA-256 对照。不一致就停。完整解压 ZIP，确认 `assemble.bat`、`assemble.sh`、`source` 和 `prebuilt` 在同一个目录。

**Windows** — 双击 `assemble.bat`，保留窗口。如果 kit 放在 Windows 盘上，脚本会把工作文件复制到 Linux 主目录。看 `assemble: working in` 这一行就知道实际位置。成品 `ios27-alioth` 在解压目录的**旁边**。

**Linux** — 把 kit 解压到 Linux 文件系统。在解压目录打开终端，运行组装脚本。

```sh
./assemble.sh
```

解压工具没保留执行权限时，运行 `bash assemble.sh`。组装后保留解压目录，后续还要从这里启动。

### B. 从代码树启动

选用和发布版匹配的代码。在 WSL 里建议把仓库克隆到 Linux 主目录。先看第 3 节，再在仓库根目录依次执行下面两行，等第一行成功后再执行第二行。

```sh
scripts/alioth.sh all
scripts/alioth.sh start
```

`all` 做完打包就停。默认使用匹配的预编译程序。如果当前提交提示没有配套程序，可直接用同版 kit，或在同一个终端用 `export PREBUILT=绝对路径` 指向同版 kit 解压出来的 `prebuilt` 目录，再执行两行命令。不要混搭不同版本。自行编译全部程序另需开发工具链。

## 3. 组装过程中

1. 留意终端的阶段名。首次要下载并展开系统，单是制作系统镜像就可能需要半小时以上。若一段时间没有输出，先看最后的阶段名。
2. 到 `firmware` 时保持 Android 解锁。先在手机上允许这台电脑进行 [USB 调试](https://developer.android.com/tools/adb?hl=zh-cn)，然后在手机的 root 管理器中允许 **Shell** 使用 root。脚本会读取这台手机的硬件文件。即使同一型号，换手机时也要用新的工作目录。
3. 问到 Wi-Fi 网络名时，直接回车可跳过。也可以私下输入网络名和密码，密码会保存在本地构建文件里。别把密码写进准备分享的命令行。
4. 等终端显示 `done`，记下输出路径。从代码树组装时，默认工作目录是仓库旁的 `ios27`。成品目录 `ios27-alioth` 在 Linux 下一般位于仓库旁，在 WSL 下一般位于 Windows 用户目录。

## 4. 试用和退出

让同一台手机先进入 Android。Windows 双击成品目录的 `start.bat`。Linux 用 kit 时在解压目录运行 `./assemble.sh start`，用代码树时在仓库根目录运行 `scripts/alioth.sh start`。保留终端窗口。

手机先进入 fastboot。电脑送入临时加载器，再传系统镜像和内核。**传输期间别拔线**，这一步可能需要几分钟。内核启动后，再等约一两分钟看锁屏。全程无需刷写、擦除或格式化任何分区，遇到这类要求请停下。

进入主屏幕后可以先打开“设置”试试滚动。第一次开 App 要编译着色器，可能卡一下。屏幕刷新率为 120 Hz 时，应用帧率也可能更低，切换应用仍会掉帧。相机默认关闭，还在单独测试。蜂窝通信不可用，不能安装应用。扬声器最大音量与 16.5 版相同，比 Android 小一些。如果声音特别小，说明 kit 没找到手机自带的扬声器校准文件。打电话或要长期保存的内容请用 Android。

长按电源键，直到手机重启回 Android。以后在同一台手机上试用相同版本，只需重复启动这一步。

**启动时黑底白字滚动是正常的。** 五分钟后还没有锁屏，就回到 Android 再启动一次。
最近一次测试里，25 次启动 Wi-Fi 全部连上，大约在内核启动后六秒。另外 25 次在第四秒强行中断，也都正常结束。0.1 版大约四十次里有一次没有 Wi-Fi。

## 5. 中断、重试和反馈

先处理第一条报错，再从同一目录重新组装。已完成且缓存仍有效的步骤可以复用，部分输出会重新制作。也可以单独运行某一步，例如代码树用 `scripts/alioth.sh firmware`，kit 用 `./assemble.sh firmware`。修好前面的步骤后，启动前再跑一遍 `all`。

| 按执行顺序排列的阶段 | 先看什么 |
|---|---|
| `check` | 缺少的包、磁盘空间、路径空格。WSL 工作区请放在 Linux 文件系统，避开 `/mnt/c`。 |
| `tools` | 看第一个下载失败的文件或缺少的工具。Linux 需要 `adb` 和 `fastboot`。 |
| `ipsw` | 网络中断后可以续传。若校验失败，停下并从原来源重试，不要跳过校验。 |
| `unpack` | 确认空间充足，目录区分大小写，IPSW 版本完全相同。 |
| `firmware` | `unauthorized` 时解锁手机并批准这台电脑。`su gave no root shell` 时检查 Shell 的 root 授权。检测到多台请拔掉其余设备。 |
| `uefi` | 核对网络和报错文件的校验值。不要拿其他机型的文件代替。 |
| `programs` | 清单校验失败时把同一版 kit 重新解压到新目录。 |
| `images` | 查看 Linux 的 `ios27` 工作目录下 `small-image.log` 或 `system-image.log` 的末尾。 |
| `package` | 查看成品盘剩余空间。换空目录输出，留好上次能用的文件夹。 |
| `start` | Android 调试和 fastboot 是两种 USB 模式。检查线和驱动。加载器无响应或长时间黑屏时，长按电源键回 Android 再试。 |

[反馈问题](https://github.com/xiongnemo/hakios-alioth27/issues)时，请写机型、Android 版本、电脑系统、WSL 版本（如有）、kit 版本或 Git 提交、出错阶段、第一条错误和前后约 20 行。Windows 请在关闭窗口前复制错误文字。Linux 若生成了 `logs/*-run.log`，可节选对应片段。

**先读一遍并删掉隐私信息。** 去掉姓名、用户目录、设备序列号、IMEI、网络名和密码、IP 和 MAC 地址、令牌、位置和个人内容。不要直接上传整份日志、命令跟踪、带通知的截图、`settings.txt`、固件、崩溃转储或镜像。拿不准时，只报阶段和错误即可。
