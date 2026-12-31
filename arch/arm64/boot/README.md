# Loader

A UEFI application that plays iBoot's part for the kernel: it finds the payload (kernel, images, boot
arguments) in RAM, picks XNU's memory window, builds the Apple-format device tree and `boot_args`,
and jumps to the kernel. It stays resident: when the kernel is done it returns here with its log, and
the loader takes commands over USB (the fastboot protocol) for the next run.

| File | What it is |
| --- | --- |
| `loader.c` | The loader: its entry point, and the list of its parts. One compilation unit. |
| `src/` | The parts, by topic (below). `src/platform.h` has `struct platform`, which says what the loader needs to know of a machine. |
| `platforms.h` | The boards it knows. **Generated** at build time, not in the repository: `build.sh` runs `tools/boards.py gen`, which writes it into `build/boards/` from the device packages that are present (`loader { }` of `arch/arm64/boot/dts/NAME/board.dts`, `platform { }` of the `soc.dtsi` beside it). |
| `efi.h` | The parts of UEFI it uses. |
| `identity.h`, `mkidentity.py` | Which iPhone Darwin is told it runs on, taken from that iPhone's own device tree: `build.sh` makes `identity.h` from the `DeviceTree.bin` that `darwin/tools/unpack.sh` leaves beside the IPSW (`IDENTITY=FILE` for another). It is Apple's data and is never in the repository; without it the loader is built with a placeholder, and iOS does not start. |
| `mkpayload.py` | Packs the "XNUP" payload: kernel + images + boot arguments (and `identity=FILE`, the identity made from your own IPSW). |
| `mkboot.py` | Packs a phone's UEFI and a payload into the Android boot image `fastboot boot` takes. The board's `[uefi]` section says where the UEFI runs; its build (`SILICIUM_UEFI.fd`, `BootShim.bin`, `device-tree.dtb`) is in `firmware/NAME/uefi/`, which is never published. |
| `build.sh` | Makes `platforms.h`, then builds `loader.efi` with clang and lld. No EDK2. The build is reproducible. |

The Redwood board package and its U-Boot/Mu-Silicium port are maintained outside the kernel in the sibling
`poco-x5-pro-device` and `poco-x5-pro-uefi` repositories. Set `HAKIOS_DEVICES` to the device repository when
building the shared loader. The UEFI repository boots this same generic `loader.efi` through U-Boot's `bootefi`
service; it holds the board-specific menu, USB fastboot and UEFI integration.

At EFI entry, the loader clears the text screen and shows the colored HakiOS banner before its hardware and recovery status lines.
Under the banner is the board's own line, `banner` in its `loader { }` (without one, "Open XNU boot environment" and the
board's `description`); the loader knows the board before it says anything. A `<3` in that line is drawn as a heart, in
red, where the firmware has a display and its font can be given one: the loader adds the glyph to the UEFI's HII
database as EDK2's graphics console adds its own letters. The log, and a console without a display, keep the `<3`.

Once the loader takes commands over USB, the screen is the kernel's, and what the loader says goes to its log alone,
save one thing: a download of 16 MB or more says on the screen too how it goes, as a system image of 4 GB takes minutes.
Its size as it begins, the amount and the rate every 256 MB, and the time at the end:

```
download: 3993 MB
download: 256 / 3993 MB, 25 MB/s
...
download: 3840 / 3993 MB, 25 MB/s
download: 3993 MB in 159.7 s, 25 MB/s
```

The same lines are in the log (`fastboot oem log`, then `get_staged`): 17 for 4 GB. A download that stops short says
where, whatever its size.

## Timed wall-charger observation on alioth

Only for a supervised RAM test, with a matching loader and kernel. The host first enables
the SoC watchdog. Use `alioth_wall=1 battery=1 charger_look=1 bootcpu=7`, `rd=md0`
and one `loader_return_after=N` (60 to 1200 seconds). A missing, duplicate or incompatible
required setting refuses the run. The storage service and log partition writes must be off.

Normally the watchdog stops being fed after 180 seconds of USB silence. During this
test the loader can keep feeding it until N + 60 seconds after arming, even with no cable.
The hardware still has a 30 second bite. No USB message renews this trial deadline.
On kernel return the loader asks EFI for a cold reset without waiting for USB.
The RAM log is lost on reset. Reconnect before the deadline to fetch the live log if wanted.
Do not use a host loop that resets the phone when USB goes quiet.

## The parts

`loader.c` includes them in this order; a part may use what the parts before it define. They are not
compiled alone: one unit keeps every function local to it, and the binary is the same byte for byte
as when it was one file.

| Part | What it is |
| --- | --- |
| `src/conventions.h` | What the boot shim, the packer and the kernel agree on with the loader. |
| `src/xnu.h` | The kernel's own structures the loader fills in or reads. |
| `src/base.c` | The loader's globals, memory and strings. |
| `src/console.c` | What the loader says, on the screen and into its log; the caches. |
| `src/logstore.c` | The log kept across runs: a raw write to a partition (phone only). |
| `src/devicetree.c` | The writer of the Apple-format device tree. |
| `src/identity_given.c` | Which iPhone Darwin is told it runs on: the one built in (`identity.h`), or the payload's `identity` entry (`mkidentity.py --blob`), so that a loader built with the placeholder -- one that is passed around -- carries no Apple data and is given it at boot. |
| `src/platform.h` | `struct platform`: what the loader needs to know of a machine; includes the generated `platforms.h`. |
| `src/return.c` | The reset, the way back from the kernel, the jump into it. |
| `src/othercore.c` | The kernel on another core: the stub it starts in, its log read while it runs. |
| `src/charger.c` | The battery, read through the firmware's charger protocols. |
| `src/ufs_survey.c` | `ufs=1`: what the phone's storage holds, read only. |
| `src/block_page.h` | The page through which the kernel asks for the storage's blocks, as both sides lay it out. |
| `src/ufs_block.c` | `ufs=2`: the kernel reads the phone's storage through the loader: the page's place, the controller, the firmware's tables. |
| `src/own_partition.c` | The one partition a write may reach: is this it? |
| `src/partition_named.c` | A partition of the phone's storage, by its name. |
| `src/dsu_extents.c` | Where the DSU image lies in userdata: Android's `lp_metadata`, read. |
| `src/dsu_place.c` | The DSU image found on the phone, and read through its extents. |
| `src/dsu_data.c` | Alioth only. The optional Data mailbox uses the checked LP map and hash routines in `shared/`. |
| `src/ufs_service.c` | `ufs=2`, the service itself: the storage's units and partitions listed, the kernel's requests answered. |
| `src/charger_start.c` | The firmware's charger protocols found, the first reading (`charger.c` reads). |
| `src/othercore_start.c` | The kernel on another core: started through the firmware's power interface, watched. |
| `src/alioth_tcs.c` | On alioth, `alioth_tcs=1` with the SoC watchdog and the kernel on another core records APPS DRV2 immediately before handoff and after normal return. Off by default. |
| `src/watchdog.c` | The hypervisor's watchdog. |
| `src/exception.c` | A fault of the loader into the log instead of onto the screen. |
| `src/payload.c` | The payload: kernel, images and boot arguments, found and taken apart. |
| `src/nvram.c` | The NVRAM image the kernel is given. |
| `src/unit.c` | This unit's identity: serial number, MLB serial, ECID, the Wi-Fi and Bluetooth addresses, the boot manifest's hash, all from one seed (`identity=` among the boot arguments, which `tools/identity.py` keeps per phone; a random one without it). |
| `src/window.c` | The kernel's memory: the firmware's map and the block chosen from it. |
| `src/pac.c` | Pointer authentication of the kernel image: keys, and the image's pointers signed. |
| `src/run.c` | The kernel loaded, given its device tree and boot arguments, and run. |
| `src/usb.c` | The USB command channel: a small server of the fastboot protocol. |
| `src/dsu_write.c` | The system image written through its extents, and nowhere else. |
| `src/dsu.c` | The Darwin system image as an Android DSU image ("oem dsu"). |
| `src/download.c` | Where a download over USB goes, and how much of it fits. |
| `src/screenshot.c` | The frame on the panel, copied right after a page change and staged for the host (`oem screenshot`). |
| `src/commands.c` | The commands taken over USB. |
| `shared/pick_draw.h`, `shared/pick_text.h` | The K40 menu's cards, drawn with the firmware's Blt, and its words as pictures (`mkpicktext.py` makes them from Noto Sans SC). Where a Blt fails the menu is in the console's letters. |
| `src/pick_system.c` | K40 menu child only. Read `darwin27_gsi` into the resident system reservation. |
| `src/ramfb.c` | QEMU's display in the shape of the phone's screen. |

The optional alioth snapshot reads only the existing device mapping. It checks the two ACTIVE
sets twice, without clearing interrupts or writing any votes. Look for `alioth-tcs: before` and
`alioth-tcs: after` with `stable=1 valid=1` in the loader log. A zero status means busy. A set
trigger (bit 24 of control), an enabled command, a wait mask or a pending ACTIVE interrupt
needs investigation. An empty idle set may retain bit 16 of control. A skipped or unstable
sample is inconclusive. The log cannot establish voltages or what survives a reset.

`workbench/loader_test.c` runs the parts that are plain C (`base.c`, `devicetree.c`, `identity_given.c`, `nvram.c`,
`payload.c`, `unit.c`) on the host, and `workbench/loader_window_test.c`, `loader_download_test.c`, `loader_dsu_test.c` and
`loader_own_partition_test.c` the choice of the kernel's memory, the bounds of a download, the finding of the
system image and the one partition a write may reach; the whole loader is compiled without a warning and linked by `make check`
where clang and lld are installed.

Where to look for a change:

- a new board needs none of them: `loader { }` in its board file and `platform { }` in its SoC file;
- something the kernel is to be told of the machine: `src/platform.h` for the value, `src/run.c` where the
  device tree and the boot arguments are made, `tools/boards.py` for the key;
- a new command over USB: `src/commands.c`;
- how the kernel's memory is chosen: `src/window.c`.

## How it knows the board

The UEFI reports a framebuffer; the loader compares its base with `fb-base` of each board and takes the
one that matches. A display that matches none is QEMU's. The board's name then goes to the kernel as
`/chosen/darwin-board`, where the kernel finds its own row (`drivers/board/board.c`).

The storage controller the loader and the kernel may use directly (`ufs_native=`) is where
`ufs` of `platform { }` says; without that key it is not touched.

So a new device needs no code here: its `loader { }` section and its SoC's `platform { }` section, then
`build.sh`. [Documentation/porting.md](../../../Documentation/porting.md) says where each value comes from.

The loader knows the boards whose packages were present when it was built. The repository describes
no phone: `tools/device.py add NAME` brings a phone's package in from the `devices` branch. Built with
none, the loader knows only the emulator's board.

No phone is named in the loader's code, and no phone's numbers are in it: the partition a write may
reach is the board file's `storage { }` as well (below). What differs between boards beyond the framebuffer is in `loader { }`
as well: `uefi-charger = true` says the firmware has Qualcomm's charger protocols, and the loader then
reads the battery through them.

## Where it runs

Under a UEFI started with `fastboot boot`: [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium)
on the phones (the `hakios-uefi` repository has the two changes the UEFI needs, and a phone's device repository its own
port), stock firmware under QEMU.

## K40 EFI menu

Use `build-pick.sh DIR` and `mkpick.py --help` for local builds. Keep both
outputs private. The picker reads the existing 16.5 bundle at its original
offset. Volume moves the highlight, Power confirms. With no key at all
the menu selects Android after six seconds. A volume key ends that countdown,
and the menu then waits a minute. The return path is a cold reset. A normal boot must still
select Android. **Use the v1 menu `boot.img` with `fastboot boot` only.**
Installing that image as the normal boot path can cause a reset loop.

| Mode | 27 payload | Data and return |
| --- | --- | --- |
| `ram` (default) | separate Boot file | original timed RAM run |
| `rehearsal` | embedded in the temporary image | timed RAM run even if Boot is absent |
| `persistent` | separate Boot file | existing 48 GiB Data, no timed return |

Persistent menus request `boot_logo=1` on 27 and show a neutral starting
message. Use `--no-boot-logo` for the original text path. RAM, rehearsal
and USB boots keep their existing displays. The 16.5 loader controls its
screen once it starts. The matching 27 kernel keeps the startup picture
until it releases the console. A timeout line is diagnostic only.

An optional private `--boot-picture FILE` replaces the message in the
local menu image. The file has a little-endian width and height (u16),
a run count (u32), and that many bytes of coverage as in `pick_text.h`.
The limit is 240 × 240 and 32,768 runs. The packer modifies a copy of
the menu's blank .picture section in memory. Keep the input and both
resulting images private. Replacing only the 27 slot cannot update an
installed menu's picture.

The separate `darwin27boot_gsi.bin` is exactly 64 MiB. Only the persistent
build's file belongs on the read-only `darwin27boot_gsi` partition. The
menu verifies XNUP size and SHA-256 before loading the child. All modes
require `darwin27_gsi` for md0. The small root is md1. The persistent
profile requires `ufs=2 dsu_data=darwin27data_gsi loader_return_after=0`.
It checks both LP tables, the three protected volumes, Boot, the Data
extent map and the APFS header. The child verifies the USB block server's
actual offer against its checked map before starting the kernel. Invalid
input stops the launch and a six-second error notice precedes reset.
There is no format option. The default write verification remains enabled.

## What it writes to the phone's storage

On a phone as it comes: nothing. The loader has four places where it writes, and each exists only
if you made it:

| Where | When | The code |
| --- | --- | --- |
| A partition named `logdump` | After a run, its log and the kernel's, so that a run that ends in a reset leaves something. A phone without such a partition keeps the log in RAM only. This fork builds the loader without the write (`LOG_PARTITION_WRITE=0`, 2026-12-25: the K40 port's rule is that a run changes nothing on the phone's storage, and the K40 has a `logdump`); the log stays in RAM and is fetched over USB. `LOADER_CFLAGS=-DLOG_PARTITION_WRITE=1` brings the write back. | `src/logstore.c` |
| The Darwin system image stored as an Android DSU image (`system_gsi`) | Only on `fastboot oem dsu patch OFFSET` followed by a download: into the image's own extents, read back. | `src/dsu_write.c` |
| `darwin27data_gsi` on the K40 | Only with `bootcpu=7 ufs=2 dsu_data=darwin27data_gsi` and matching, disjoint slot maps. Translates one bounded extent at a time. By default it flushes and reads each write back. Refuses other write modes. | `src/dsu_data.c` |
| The port's own partition `darwin` | Only for a kernel started with `ufs_write=1`, only past what the build wrote there, and only if the partition's GPT entry is in every field the one the board file's `storage { }` gives. A board without `storage { }` has no such partition. | `src/ufs_service.c`, `src/own_partition.c` |

Nothing else calls the firmware's `write_blocks`, and `make check` fails if another place appears
without a row here. No partition table is touched, nothing is erased, and no tool in this repository
flashes anything.

For K40 Data, `dsu_verify=1` is the default. Only a single exact `dsu_verify=0` asks
for explicit flushes. The loader marks the disk as requiring them and accepts no
writes until the kernel requests the map with the matching operation. An older
kernel refuses that disk. An older loader keeps checking every write.

In explicit mode the kernel prints `dsu-data: verify=0 explicit loader flushes active`.
Writes still go through the private map, media and range checks on each request.
Each kernel sync asks the firmware to flush the disk under the write lock. The
loader's final `verify=0 flushes=N` counts successful firmware flush calls. A
failed write or flush disables further writes for the run. This mode skips the
readback check and relies on firmware flushes for durability. A successful write
alone need not survive power loss.

Renoir is currently started by a resident USB loader from the team's working tree, which is not in this
repository; it passes the same board name.

### Measuring K40 Data writes

Use the same desktop workload and run length for both sides. Start with
`apfs_commit_ms=1000` to record the default policy. Change one argument at
a time. Keep `dsu_verify=1` while testing filesystem changes.

| Setting | Default | First trial | Effect and limits |
| --- | --- | --- | --- |
| `apfs_coalesce` | 0 | 1 | Order adjacent metadata blocks together only before the first flush. Up to 64 blocks per write. The block count stays the same. |
| `apfs_group_us` | 0 | 1000 | Collect synchronous callers for up to 2000 µs. Each caller pushes its pages first. An arrival after the group closes waits for the next commit. |
| `apfs_commit_ms` | 1000 | 5000 | Limit dirty age to 1–10 s. A longer interval can lose more unsynced work after power loss. Explicit sync and pressure still commit. |
| `dsu_verify` | 1 | 0, separately | Require the matching loader and kernel. Measure flush overhead with readback disabled only on replaceable test data. |

An explicit age or an active trial prints `apfs-rw: sample` after the first
commit and every 256 commits. Compare metadata bytes and write requests
per commit, then file write requests and bytes at the strategy entry.
The older `of files` counter includes reads. Sampling is cumulative and
concurrent with file I/O. Compare `apfs-rw: group` sealed callers, rounds
and collection time in microseconds. A round can find a clean transaction.
Use `apfs-rw: the flash` for the driver's write total. Lower request counts
alone do not show fewer bytes written to flash.

On a host, `workbench/apfs_commit_test.sh` creates a temporary Data file and
reopens a checkpoint after each 4 KiB write of staged replacements. Existing
allocated file data may be overwritten in place. Only a new file published
by rename is tested for whole old or new content. The test does not model a
tear within a block or a drive that acknowledges flushes prematurely.
`workbench/apfs_group_test.sh` checks concurrent syncs and failed writes.
