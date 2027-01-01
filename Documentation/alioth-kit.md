# Try iOS 27.2 in RAM on a Redmi K40, POCO F3 or Mi 11X

**Pre-release · One phone, one USB cable, one computer.** Start in Android. Assemble the images on your computer once, then start the phone from them whenever you want to try iOS. To return to Android, hold the power key for about ten seconds. **A reboot discards everything you did in iOS.**

These steps load iOS into RAM. They do not flash a boot partition, install iOS on the phone's storage or create a data volume. The project's separate storage experiments are outside this guide. The team has run iOS on a Redmi K40. A complete first run on someone else's computer and the other two phone variants have not been verified.

## 1. Before you start

- Check the model. This port is for `alioth` or `aliothin` only. Use a phone with an **already unlocked bootloader** and rooted Android. The kit does neither task. Back up anything important before testing.
- Boot Android fully, unlock the screen and enable USB debugging in Developer options. Connect just this phone with a **data** cable. Disconnect other phones and stop Android emulators. Keep the phone charged. It can use more power than a computer USB port supplies.
- Use Linux or Windows with a working Linux distribution in WSL. A recent Debian or Ubuntu installation is the easiest path. On Windows, check `wsl -l -v` in PowerShell. If no distribution is ready, follow [Microsoft's WSL setup](https://learn.microsoft.com/windows/wsl/install), open the distribution once and finish creating the Linux account. The kit was assembled and started here with WSL 1 on Windows 10. WSL 2 and plain Linux have not been tried by the team.
- Allow **at least 60 GiB free in the Linux workspace** for the current fresh-build check, plus about 5 GB for the finished folder. On Windows check the drive holding WSL as well as the destination. Use a private directory outside cloud sync. Choose a short path without spaces. Linux needs a case-sensitive file system.
- Stay online for assembly. The script downloads the iPhone 11 IPSW for iOS 27.2 (24B119, about 11 GB) from Apple, tools and UEFI files. It may offer to install missing Linux packages with `apt`. The Linux password prompt is for your computer.

**Keep the files private.** The work directory, extracted kit after use, firmware directory, images and finished folder can contain Apple files, this phone's firmware, calibration data, network addresses and your Wi-Fi password. Keep them on this computer. Share the [release page](https://github.com/xiongnemo/hakios-alioth27/releases), never your assembled files.

## 2. Choose one way to assemble

### A. Pre-release ZIP

Download the `alioth27-kit-…zip` asset for the chosen release. Compare its SHA-256 with the matching entry in the published checksum file. Use `Get-FileHash` in PowerShell or `sha256sum` on Linux with the actual filename. Stop on a mismatch. Extract the whole ZIP. You should see `assemble.bat`, `assemble.sh`, `source` and `prebuilt` together.

**Windows** — Double-click `assemble.bat`. Leave the window open. When the kit is on a Windows drive, assembly uses a working copy under your Linux home directory. Look for the `assemble: working in` message. The finished `ios27-alioth` folder appears **beside** the extracted kit.

**Linux** — Open a terminal in the extracted kit on a Linux file system and run the assembly script.

```sh
./assemble.sh
```

If the archive extractor lost the executable bit, use `bash assemble.sh`. Keep the extracted directory for future starts.

### B. From a checkout

Use the checkout for the release you want. On WSL, clone under your Linux home directory. Run both commands from the repository root, in order. Read section 3 before starting.

```sh
scripts/alioth.sh all
scripts/alioth.sh start
```

`all` stops after packaging. It uses matching prebuilt project binaries when available. If the checkout reports that it has no ready-made programs, use the matching kit, or set `PREBUILT` to the absolute path of its extracted `prebuilt` directory in the same shell before both commands. Mixing releases can produce an unusable boot. Building every binary from source needs a separate development toolchain.

## 3. During assembly

1. Watch the stage headings. A first run downloads and expands the system. Building the system image alone can take half an hour or more. Check the most recent heading before interrupting a quiet terminal.
2. At `firmware`, keep Android unlocked. Confirm [USB debugging](https://developer.android.com/tools/adb) for this computer, then allow **Shell** to use root in the phone's root manager. The script reads the hardware files from your phone. Use a fresh workspace for another phone, even the same model.
3. Press Enter at the Wi-Fi network prompt to skip it, or enter the network name and password privately. The password is saved for the local build. Do not put it in a command you will share.
4. Wait for `done` and check the printed output path. In a checkout the default work directory is `ios27` beside the repository. The starting folder is normally `ios27-alioth` beside the repository on Linux or in your Windows profile under WSL.

## 4. Start and leave iOS

Start with the same phone in Android. On Windows double-click `start.bat` in the finished folder. On Linux run `./assemble.sh start` from the extracted kit, or `scripts/alioth.sh start` from the checkout. Leave the terminal open.

The phone switches to fastboot. The computer starts a temporary loader and transfers the system image, then the kernel. **Keep the cable in during transfer.** This can take several minutes. Allow another minute or two for the lock screen. No step calls for flashing, erasing or formatting a partition. If you see such a request, stop.

Open Settings and try scrolling. Apps can pause while shaders compile on first use. A 120 Hz panel does not guarantee 120 frames per second. Switching apps can still drop frames. The camera is off by default. It is still being tested. Cellular service and app installation are unavailable. The speakers play at the 16.5 port's level, below Android's. If they are very quiet, the kit did not find the phone's own speaker calibration. Use Android for calls and anything you need to keep.

Hold the power key until the phone restarts into Android. To try again with the same setup, repeat only the start step.

**White text running over a black screen is normal while iOS starts.** If no lock screen has come after five minutes, go back
to Android and start again. In our last test Wi-Fi came up in 25 of 25 starts, about six seconds after the kernel began, and
another 25 starts cut off after four seconds ended cleanly. Version 0.1 started without Wi-Fi about once in forty.

## 5. Retry or report a problem

Rerun assembly in the same directory after correcting the first error. Completed stages with valid cached inputs can be reused. Some steps rebuild their output. You can also run `scripts/alioth.sh firmware` in a checkout or `./assemble.sh firmware` in the kit, for example. After fixing an earlier step, run `all` again before starting.

| Stage in order | What to check |
|---|---|
| `check` | Missing packages, disk space or a path with spaces. In WSL keep the working files under Linux, away from `/mnt/c`. |
| `tools` | Check the first failed download or missing program. On Linux the phone needs both `adb` and `fastboot`. |
| `ipsw` | A failed transfer can resume. On a checksum error stop and retry from the original source. Never disable verification. |
| `unpack` | Confirm space and a case-sensitive working directory. Keep the exact IPSW version. |
| `firmware` | For `unauthorized` unlock the phone and approve the computer. For `su gave no root shell` check the grant for Shell. For several devices disconnect the others. |
| `uefi` | Check connectivity and the named file's checksum. Do not substitute another model's build. |
| `programs` | On a manifest error extract a fresh copy of the matching kit to a new directory. |
| `images` | Read the end of `small-image.log` or `system-image.log` in the Linux `ios27` directory. |
| `package` | Check destination space. Use a fresh output directory and keep your previous working copy. |
| `start` | Android debugging and fastboot are separate USB modes. Check cable and drivers. If the loader stops responding or the screen stays black, hold power to return to Android before retrying. |

For an [issue](https://github.com/xiongnemo/hakios-alioth27/issues), include model, Android version, computer OS, WSL version if used, kit version or Git commit, stage, first error and about 20 surrounding lines. On Windows copy the error before closing the window. On Linux include a short excerpt from the corresponding `logs/*-run.log` if one exists.

**Read and redact the excerpt first.** Remove names, home paths, device serials, IMEI, network names and passwords, IP and MAC addresses, tokens, location and personal content. Avoid full logs, console traces, screenshots with notifications, `settings.txt`, firmware, crash dumps and images. If unsure, report just the stage and the error.
