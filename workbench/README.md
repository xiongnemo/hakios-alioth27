# Tests

Everything here runs on the machine you build on: no phone, no Darwin files, no kernel toolchain.

```sh
make check          # the lint, the board files, the generated reference, and workbench/run.sh
workbench/run.sh        # the tests alone
```

They need a C compiler, Python 3.12 or newer and git. On the host the driver tests run under the
address and undefined-behaviour sanitizers where the compiler has them (a read or write past a buffer,
or an unaligned load, fails the scenario). With `gcc-aarch64-linux-gnu` and `qemu-user` they are also
built for arm64 and run under `qemu-aarch64`; with `clang` and `lld` the loader is built. What is not
installed is left out, and said.

## What is tested

| Test | What it runs | What it shows |
| --- | --- | --- |
| `loader_test.c` | The loader's parts that are plain C (`arch/arm64/boot/src/base.c`, `devicetree.c`, `nvram.c`, `payload.c`), as they are | Its own `memcpy`, `memset` and `memcmp` at every alignment; the device tree it writes, read back by a reader written from the format's description: counts, names, padding, nesting; the iPhone's properties copied but the display's gamut; the firmware's clock as seconds, with leap years and time zones, and a clock that was never set; the NVRAM image's two checksums; the payload's directory, also as `arch/arm64/boot/mkpayload.py` packs one: the packer is run and the loader's reader takes what it wrote; its printf subset, `%u` beside `%s`, `%x` and `%d`. |
| `loader_boot_test.sh` | The loader as it boots: built for the emulator, started by a real UEFI in QEMU's `virt` machine with a stand-in kernel | The identity it makes of `identity=SEED` is the one `tools/identity.py` says of that seed, it is taken as given, without a seed it makes a random one of the right form and another at the next boot, and it goes on to the kernel. Left out where `qemu-system-aarch64` or an aarch64 UEFI firmware is missing. |
| `loader_pick_test.c` | K40 EFI picker | Board display defaults, per-key overrides, size and HWC fallback, three choices, the drawn cards, timed RAM rehearsal, 16.5 prefix, independent Boot and Data LP checks, APFS bounds and SHA-256. |
| `loader_tcs_test.c` | The alioth loader's optional APPS RSC snapshots | Board and argument gating, mapping attributes, exact DRV2 geometry, only ACTIVE read offsets, stable and changing hardware, invalid reads. |
| `loader_usb_test.c` | The loader's USB commands while a kernel runs on another core (`arch/arm64/boot/src/usb.c`), as they are, with a controller that forgets | After a cable that moved, a receive the controller dropped or an answer the host never took, the next command is taken; a phone unplugged for minutes is tried once a second; a controller that nothing else wakes is started again, five times a run at most; the core that watches the kernel is never held for more than three seconds. |
| `loader_screenshot_test.c` | The loader's screenshot (`arch/arm64/boot/src/screenshot.c`), as it is, with a made-up kernel that shows three surfaces in turn and draws into the one that has just left the panel | A picture that moves at 120 Hz comes out as one frame, and sent from the frame itself it does not; a picture that stands still is copied once; a copy slower than a page stays is given up after some tries and said; an older kernel's frame, no kernel and a geometry that cannot be. Encoded frames need a complete, matching GPU reply. Reordered pages, stale tickets, timeouts, invalid pages and an absent decoder cannot expose an old shot. |
| `loader_watchdog_test.c` | The loader's watchdogs (`arch/arm64/boot/src/watchdog.c`), as they are, with a hypervisor that has one or has not and a model of the SoC's own | Nothing is touched unless the host asks (`oem watchdog`); a loader that stands still, or that the host has left for three minutes, is reset; one that feeds it is not; a block that does not count is not trusted; a kernel that takes the loader's core finds it off. The timed alioth wall test validates its RAM-only inputs, still bites on a stall and cannot be extended by further host commands. |
| `loader_window_test.c` | The loader's choice of the kernel's memory (`arch/arm64/boot/src/window.c`), as it is, with a made-up firmware | Given memory maps a firmware might report: the largest free range is taken, clear of the payload on whichever side is larger, cut to whole 32 MB and to what the kernel's first page tables cover, and claimed from the firmware exactly; descriptors longer than the fields known; no free range, a claim refused, no map, no memory under 4 GB. A port's own memory map can be tried here. |
| `loader_download_test.c` | Where the loader puts a download over USB and how much it lets come (`arch/arm64/boot/src/download.c`), as it is | The payload's area has its own size; the resident image's area is the window less what the kernel keeps, from its start or after what an image holds; a patch stays inside the image from where it was asked for; a patch whose image has gone, an offset near 2^64 or a window smaller than what the kernel keeps gives no room, not a size that wrapped |
| `loader_data_test.c` | K40 DSU data and protected ranges, metadata checksums, copy disagreement, boundary writes, explicit flush negotiation, simulated loss of unflushed data and flush/readback errors. The kernel half is in `ufs_driver_test.c` and PID 1 in `init_test.c`. |
| `tools/apfs/test_dsu_template.py` | Sparse Data seeds for the 256 MiB trial and the 48 GiB volume. |
| `loader_dsu_test.c` | Where the loader finds the Darwin system image on the phone (`arch/arm64/boot/src/dsu_extents.c`, `dsu_place.c`), as they are, with an `lp_metadata` built the way Android lays one out and two made-up partitions | The extents of `system_gsi` and of no partition with a similar name; an extent that does not lie in userdata is refused however it is written, also where start and length wrap around; a description cut short or with a table outside itself; a copy found wherever it lies and counted once where the loader's reads overlap; two copies that differ; the image read through its extents in whole blocks. Writing into it (`dsu_write.c`): every block written lies inside the image's extents, is flushed and read back; a request past the image's end or not in whole blocks writes nothing; a write that fails or does not read back is said and nothing more is written; a long piece goes in pieces of 8 MB; an extent the patch reaches that does not begin or end on a block of the storage writes nothing, not even the pieces before it; nothing is written while the kernel's own UFS transfer list is in the controller. |
| `loader_log_partition_test.c` | The loader's log written into the phone's `logdump` partition (`arch/arm64/boot/src/logstore.c`), as it is, with a made-up firmware of three partitions (`logdump_b`, `logdump`, `modem`) | The loader's and the kernel's logs go into `logdump` from its first block, are flushed and read back, and no other partition is written; without a `logdump` nothing is written; a log larger than the partition, or a medium that gives no block size, is not written at all rather than past its end; after a flush that fails the log is not said to read back the same; nothing is written while the kernel's own UFS transfer list is in the controller. |
| `loader_own_partition_test.c` | The loader's answer to "is this the one partition a write may reach?" (`arch/arm64/boot/src/own_partition.c`), as it is, with the tests' boards | The partition the board's `storage { }` describes is it, with the numbers that used to be in the loader's code; every field of the answer alone off by the least there is, and it is not; a partition of another name is not asked about; a board that names none has none, also not one whose entry is all zeros; another board's partition is not this board's. |
| `board_test.c` | The kernel's board code (`board/board.c`) with a table generated for the tests | The row is found by the loader's name; an unknown board has no feature; `hw.board.*`; the GPU profile a driver is handed. |
| `drivers_list_test.c` | The list the kernel's drivers are started from (`board/drivers.c`), with a stand-in for every start function | Each is called once, in the order they depend on each other, on every board, also one the kernel does not know; a board gets the driver of the touch controller it lists and no other, and is told when it asked for one it does not have. |
| `drivers_kconfig_test.c` | `board/drivers.c` with a configuration set before `kconfig.h` is read (the GPU, the Goodix touch screen, the modem and QEMU's disk off) | What is off is not started and the rest is; the kernel says first what it was made without; a board whose touch controller's driver is off says so. |
| `touch_goodix_wiring_test.c`, `touch_fts_wiring_test.c` | The two touch controllers' drivers, compiled as they are; nothing of a controller is modelled | Where each takes its wiring from: every address, clock, vote and pin is the board's `touch { }`; for the phone the driver was written on they are the numbers that used to be in its code; for a board wired otherwise they are that board's; without `touch { }`, or without the boot argument, nothing is mapped or touched. What the drivers do with a controller's answers is `touch_reports_test.c`'s. |
| `touch_goodix_poll_test.c` | The Goodix driver, compiled as it is, its SPI transfer replaced by a model of the chip's memory | A poll: the header and two fingers in one read, the rest read after it, the chip told it has been read; no report, a header or fingers whose sum is wrong, more than ten fingers: nothing believed; a finger at the edge; the chip's request to be reset honoured, another request not; a finger lifted. The FocalTech variant on a model that follows its reset line: a warm start found once the chip is let out of reset, and a kernel without its firmware does not start it. |
| `touch_fts_read_test.c` | The FocalTech driver, compiled as it is, its SPI transfer replaced by a model of the controller | A read: the header (register, 0xa0, length), the bytes on the wire, the data; the lengths refused; a wrong CRC (either byte), a busy status or a failed transfer read again, three times at most, then given up and counted; when the clock controller's bus clocks count as running; and, over a model of the clock controller, the engine's clock: the lowest of eight presets at or above the rate asked for (the first of two alike), none high enough, the crystal without presets, and each way the clocks are refused. |
| `touch_reports_test.c` | The Goodix and FocalTech driver, compiled as it is, given the reports a controller sends | A report's fingers become touch-downs, moves (either way) and lifts, each finger by its number, a lift once; positions scaled to 0..65535 and mirrored as the board asks; a stylus, a finger numbered 10 or more, and a panel of no size left out; Goodix's 16-bit sum (a block of all zeros or all ones is no answer) and FocalTech's CRC-16. |
| `synaptics_report_test.c` | The parsing of a Synaptics touch controller's reports (`board/synaptics_report.h`), as it is | Each report's fingers, their positions and states, read as the controller writes them |
| `touch_fts_reports_test.c` | The FT3658U driver and its protocol (`board/fts_protocol.h`), compiled as they are, given the reports the controller sends | A report decoded whole before any finger moves: the wrong length, more fingers than there are, a finger twice, an event that is none, a position off the panel, or a count that is not its fingers' refused, changing nothing; the first slot without a finger's number ends it; fingers become touch-downs, moves either way and a lift once, scaled and mirrored; the CRC-16, and all 0xff that is no report. |
| `touch_fts_thread_test.c` | The FT3658U driver's thread, compiled as it is, against a model of the controller behind its SPI transfer, of the pins' and the clock controller's registers, and of RPMh | A finger whose reads fail, at once or slowly, is lifted after a quarter of a second, not after 125 failed polls, and one bad read lifts nothing; the resets counted against the controller are forgotten after a minute without a failure, the phone idle, and four troubles in a row still end the polling; when bring-up fails, the analog supply is refused or the polling gives up, and at the run's end (`hakios_fts_quiesce()`), the controller is powered off: in reset, the analog then the I/O supply's vote withdrawn (at the run's end without RPMh's lock), only the clock votes it added dropped, the pins as found; at the run's end no more polling, a transfer the thread was stopped in ended (the engine's command cancelled, or chip select raised by hand), within a bounded time; the panel's size is the board's coordinates (1080 x 2400 without), and the transfer by hand never drives the chip's data output. |
| `touch_ft5x06_test.c` | The FT5x06 family's I2C driver, compiled as it is, against the model of the pins with the controller on two of them (an I2C device that answers only while it has its supplies and its reset is let go, and not for a while after; its identity, mode and reports), and a stand-in for RPMh | Nothing without the boot argument or `touch-i2c { }`; `touchscreen=-1` reads the identity and powers, configures and writes nothing; the bring-up's steps in order, the supplies and the reset as the driver's head says, stopped where `ft5x06_steps` says; a chip without firmware, in its factory mode, of an unnamed identity, a supply RPMh refuses; one finger and up to ten with exact positions, numbers and down, move and up, mirrored by `touch_flip`; a second phone with the part at another address on other pins, five fingers and no regulator; reports that cannot be ones change nothing; a silent finger is lifted after a quarter of a second, not by a few bad reads; a chip that stops answering is given up and powered off, one that a reset brings back is read again, four troubles end it; a bus not at rest is not driven; at the run's end (`hakios_ft5x06_quiesce()`) no more reads, nothing posted, the chip powered off without RPMh's lock and the pins as found, also with the thread stopped in the middle of a byte or of taking the pins. |
| `geni_se_test.c` | What every serial engine of the QUP has (`board/geni_se.h`), against `geni_model.h` | Refused, nothing written, for firmware of another protocol, no FIFO interface, FIFOs too small or narrow; the FIFO's depth read from the wider field from QUP 3.10 on; set up for FIFO mode as `qcom-geni-se.c`'s `geni_se_init()` sets it, and every register it wrote put back as it was found, once though set up twice; the packing vectors of `geni_se_config_packing()` for bytes either way round, 16- and 32-bit words, and what four vectors cannot say refused; the clock's preset rate and divider for a rate, exact or nearest from below, never faster, none past 12 bits; a command cancelled, aborted when it takes no cancel, and said when it takes neither; an engine not mapped, nothing read or written. |
| `geni_i2c_test.c` | I2C through a serial engine, polled (`board/geni_i2c.h`), against `geni_model.h` with a device on the bus | Set up at 100 kHz, 400 kHz or 1 MHz from 19.2 or 32 MHz with the divider and SCL counts of Linux's `i2c-qcom-geni.c`, FIFO mode, bytes most significant bit first; refused, nothing written, for a rate or clock without counts and for other firmware; registers written and read back, the bus held between the two and stopped after; 100 bytes each way, never more than the TX FIFO holds; reads of 1 to 7 bytes, nothing past their end; no device at the address said apart from one that stops taking data, and only the second cancelled; a stray start or stop, arbitration lost, an illegal command; a device that holds the bus, cancelled, aborted, or said; a read ended short; a FIFO status past its depth; a busy engine, a message of no bytes, refused before anything is written; everything it wrote put back on release; an engine not mapped, nothing read or written. |
| `geni_uart_test.c` | A UART through a serial engine, polled (`board/geni_uart.h`), against `geni_model.h` with UART firmware | Set up as Linux's `qcom_geni_serial.c` sets one up -- 8N1, CTS minded or not, sixteen characters' silence, the RX watermarks, both sequencers' clocks -- and the read started, stopped first when set up again; 16 or 32 samples a bit by the QUP's version; refused, nothing written, for other firmware or a clock there is not; bytes sent as one command, more than the TX FIFO holds and never past it, an old done not taken for a new command's; an error, a line held, a FIFO that stays full, each said and cancelled; bytes read, a last word part full, one that says five bytes thrown away, the read's errors cleared; the read stopped and started again with nothing of before left, aborted when it takes no cancel, not started over one that takes neither; everything put back on release; an engine not mapped, nothing read or written. |
| `geni_spi_test.c` | SPI through a serial engine (`board/geni_spi.h`), which both touch drivers use, against a model of the engine in its FIFO mode | It is set up for SPI at a rate no higher than asked, with watermarks by its FIFO's depth; refused without SPI firmware or a FIFO; transfers of any length go out a word at a time, never more than the FIFO holds, and the device's bytes come in, a last part word too; an error fails a transfer, is said and the engine is cancelled; a busy engine is cancelled, and one that takes no cancel aborted. |
| `backlight_driver_test.c` | The backlight driver, unchanged, against a model of a DSI controller and a panel | What is written to the registers and when: both panel modes, the read-only level, Auto-Brightness, a controller that does not answer. On alioth the lit rehearsal checks readiness, refuses a gated clock, busy or foreign commands and a mismatched brightness profile, and never issues brightness writes even at exit. The model refuses a command sent in the middle of a frame, in low power mode, or into a FIFO not emptied after the one before. What the firmware left in the controller's setup is put back after each command; a controller before 2.2 or one the firmware left off is not written at all; a board file that says the other panel mode than the controller runs is overruled by the controller. |
| `adreno_hfi_test.c` | Bounded HFI request and reply checks on host snapshots | Aligned ring capacity, wrapping, exact request echo, partial or duplicate replies, timeout, sequence exhaustion and stop. No device messages. |
| `gpu_cost_test.c` | GPU submit timing | Four-second opt-in window, disjoint submission phases, missing and reversed timestamps, per-surface cache range accounting, record length, and client snapshot publication, writer, direct imports, scanout, repeated handles and copy accounting. For an optional device control, build the small RAM image with SNAPSHOT_PROBE=1, boot with surf_snapshot=1 or 2 and run /hakios/bin/snapshot_probe once. Compare the 16 KiB synthetic pair against the kernel path counters at exit. Only the wrapped member should reach the snapshot counters. Engine timing and boot argument scope are also checked by the Arcturus suite. |
| `gpu_host_test.c` | GPU host imports | CPU and GPU page bounds, overflow, read-only access and ambiguous submissions. Connection-local page stamps are checked against exact comparisons over 600 changes of mapping, including collisions, partial walks, reuse and exhaustion. Physical page comparisons cover unrelated imports, shared subpages, repeated and fragmented pages, incomplete descriptors and bounded work. Compressed screenshots check ticket, reset epoch, fence, output size, ownership and page bounds. Paired scanout checks both fence generations and blocks writes until both hardware readers retire. Arcturus command and C API tests cover protection retries, reverse commit order, byte and texture blits, lifetime and rejected pitches. |
| `alioth_gpu_policy_test.c` | K40 runtime GPU targets with its generated five-row table | Fixed and load modes, idle intervals, pending work, thermal ceiling, hysteresis, bounded recovery from stale or hot samples, STOP cooldown and permanent fallback. The Adreno driver scenarios separately simulate the GMU and the independent clock counter. |
| `alioth_gpu_guard_test.c` | Offline GPU temperature policy against the generated K40 speed table | Both sensors at every plausible temperature, missing and stale pairs, repeated samples, unconfirmed reductions and cooling. The model can only lower the ceiling. It does not call the driver. |
| `thermal_driver_test.c` | The thermal limiter, unchanged, against models of the sensors and the CPU frequency block | Query the read-only EPSS limits and requests between thermal ticks and check the unavailable case. Heating and cooling, the critical temperature, sensors that fall silent, tuning while running. Each step is said; a group is written only when its row changes; a sensor caught between two readings is asked again (up to four times) and not taken for absent. |
| `spmi_test.c` | What the drivers of PMICs share (`board/spmi.h`), by itself, against the model of the arbiter | The arbiter, of version 5, of version 7 (either of its two buses, the channels of the second after the first's and a chip of the same address on the other bus left alone) or of version 8 (its tables of channels apart), is mapped where the SoC file says and for the system it names; what a read and a write put on the bus; a peripheral's channel, the one this system writes through before another system's, or another's to read; several registers written in one transfer; what each status is said to mean (refused, nobody there, dropped, no answer); a board nobody described has no arbiter and nothing is touched. |
| `cmd_db_test.c` | The lookup in RPMh's command database that the drivers share (`board/cmd_db.h`), against databases built in the test | A resource is found by its whole name, among one kind or any; its own data; names of eight letters; a database that says wrong things of itself (entries or data outside what was mapped, a count nobody believes) is not followed there. |
| `rpmh_test.c` | A request to RPMh as the drivers share it (`board/rpmh.h`), against a model of the sequencer's first slot set (`rsc_model.h`) | What is sent; that the slot set is as it was found, also when RPMh does not answer; that one in use is not written to; that a trigger left set is taken down before the commands change; that a request sent through `hakios_rpmh_send_shared()` holds the lock and lets it go also when RPMh does not answer, and does not take it on the way out. |
| `qcom_cc_test.c` | Qualcomm's clock controllers as the drivers share them (`board/qcom_cc.h`), against a model of one | A branch, a vote, an RCG and a power domain switched on and waited for; what was on already left alone and not journaled; a branch, an RCG or a domain that does not answer refused after a bounded wait; M/N written as Linux writes it and read back as the same rate; the undo putting back exactly what was there, last first; a full journal; nothing touched through a controller that is not mapped. |
| `qcom_pll_test.c` | Qualcomm's alpha PLLs as the drivers share them (`board/qcom_pll.h`), against a model of them in a clock controller (`pll_model.h`) | Each kind (the default, Fabia, Trion, Lucid, Lucid 5LPE, EVO and OLE, Zonda) configured as Linux configures it, started in Linux's order -- the run mode, the lock, then the outputs -- and its rate and its outputs' read back; a Zonda in CFA waited for by its frequency lock; a PLL that never locks refused after a bounded wait with its outputs off; one that runs already, or that its voters run, left alone, its vote cast and withdrawn; the journal putting every register back; L and the fraction for a rate rounded as Linux rounds them; nothing touched through a controller that is not mapped. |
| `qcom_icc_test.c` | The SoC's bus votes as the drivers share them (`board/qcom_icc.h`), against a command database built in the test and the model of the sequencer's first slot set | A bus clock manager found with its unit, width and domain (none without them); what parts need counted into its units as Linux's `bcm-voter.c` counts it -- the largest average and peak, a small demand never 0, 14 bits at most, a manager switched by its mask, one kept alive; the commands sorted by domain, each domain's last with the commit; the memory's vote as `ddr.c` casts it, the same commands, and given back as no request; a manager not found refusing the request; a vote unanswered held to be in force; a busy slot set, nothing sent. |
| `qcom_vreg_test.c` | The SoC's supplies as the drivers share them (`board/qcom_vreg.h`), against a command database built in the test, the model of the sequencer's first slot set and the model of the PMIC arbiter | A regulator found only among regulators, on at its voltage (rounded up to its kind's step) in its mode -- voltage, mode, enable in one request -- and given back, its enable alone to 0 as Linux leaves it; a rail at the place of the first level at or above the one asked, CX and MX in one request; a voltage outside a regulator's range, a mode there is not, a level past a rail's top or a seventeenth write refusing the whole request, nothing sent; a vote unanswered held to be in force until RPMh says it is withdrawn; a busy slot set, nothing sent and nothing voted. A PMIC's regulator over SPMI (the model of the arbiter beside the sequencer's): read as it is, its set point in one transfer, its mode, on and waited for until ready, and put back as found; a set point outside its range, a peripheral that is no regulator or a channel that is not ours refused, nothing written; one never ready said after a bounded wait. |
| `tlmm_test.c` | The SoC's pins as the part drivers share them (`board/tlmm.h`), against a model of the pin controller | What is written into a pin's configuration; an output has its level before it drives; only the pin asked for is touched; pins at another address; a pin controller in blocks (sm8250's west, south and north): each pin's registers in its block, the mapping to the end of the last block, every pin in one block as before when no blocks are given. |
| `i2c_gpio_test.c` | I2C by hand on two of the SoC's pins as the part drivers share it (`board/i2c_gpio.h`), against the model of the pins with a device on the two lines that speaks I2C | A register written and several read back; bytes of every shape both ways; nobody at the address; a bus that is not at rest is not taken; a device cut off in the middle of a byte is clocked out of it; a device that holds the clock; a line is never driven high; the pins are given back as found; registers read and written in one call each (`i2c_gpio_read_regs()`, `_write_regs()`), a value not acknowledged and nobody there each false, nothing clocked out after an address unanswered, values left as they were. |
| `smem_test.c` | The reading of the processors' shared memory that the drivers share (`board/smem.h`, and an SMP2P item's words of `board/smp2p.h`), against areas built in the test | The partition of two processors and the global one; items from both ends of a partition, each where its bytes are; headers that say wrong things of themselves (a partition over the table, free space past the end, an item longer than its partition) are not followed outside the area. |
| `glink_queue_test.c` | The arithmetic of GLINK's two queues that the drivers share (`board/glink_queue.h`) | How much is unread and how much room there is; bytes put in and taken out around a queue's end; marks the other processor wrote nonsense into never lead outside the queue; how long a message is, with counts that 32 bits would wrap. |
| `ipc_test.c` | What the drivers share of the way to the always-on processor (`board/ipc.h`) | The mailbox that processor says is ours is one a message fits in, after the words before the boxes, on a word and inside its block; a place or a size whose sum would wrap is refused. |
| `mdt_test.c` | The checks of a processor's firmware image the DSP drivers share (`board/mdt.h`) | A header file is a 32-bit ELF of three to as many segments as the driver takes, its table inside it and no larger than what is handed over; which segments are loaded; a segment before, over the end of, or larger in its file than in the processor's memory is refused, sizes that would wrap among them; the header file is its three parts and nothing else. |
| `qrtr_frame_test.c` | QRTR's framing the drivers share (`board/qrtr_frame.h`) | A datagram in either version of the header, with what follows it and with options before it; one byte short, empty, or with a size whose sum with its offset would wrap, is not taken. |
| `cell_driver_test.c` | The modem's interface (`board/cell.c`), unchanged, with the IPA's data path and the interface it stands on replaced by stand-ins that note every packet to the modem, every frame handed to the stack and every change of the link | Only what is sent to the router's Ethernet address goes to the modem: mDNS, SSDP, the limited and the subnet's broadcast, a frame to another station or one too short for its IPv4 header are dropped and counted. A DHCP request is a whole datagram from port 68 to 67 of everyone or the router: a fragment whose bytes read 67 where a port would be, or UDP to port 67 of a host on the internet, goes to the modem, and a discover and a renewal are still answered; one not answered (a release, or before the session) is counted. Once the IPA's data path is stopped under a session the link goes down, once, and a session after it brings it up again. A packet from the modem on another mux than the session's is dropped and counted. A new session with the same address but other DNS servers or another MTU takes the link down and up, so that DHCP is asked again; the same one does not. |
| `mpss_driver_test.c` | The modem's bring-up and its link (`board/mpss.c`), unchanged, its parts that need no TrustZone and no running modem called one at a time: against IPCC's doorbells and the shared memory with GLINK's queues, the modem's side played by the test, and its QMI answers handed to the driver's receivers | A QRTR hello on "IPCRTR" closed and opened again is answered as the first was. An intent of the modem's told again is known once, at its new size, and nothing longer is sent into it. A packet too long for our intent is dropped whole, its last piece not handed on as a datagram, and the intent given back. A late answer to an INIT_DRIVER sent before the modem's IPA service came back is not taken for the answer to the one sent last. A request for the modem's files with no pieces reads nothing past the datagram. Starting and stopping the modem, DMS, WDS, UIM, TFTP and the service registry are not covered. |
| `nas_test.c` | The QMI NAS parser (`board/nas.c`), compiled as it is, given the serving system's answer as the modem sends it | The network's name (TLV 0x10) as it was sent, cut to what is kept; an escape, a line's end, a byte of UTF-8 or DEL in it a '?', and a zero the end of it, before it reaches the log or `kern.hakios.cellular_operator`. |
| `sdx55_driver_test.c` | An SDX55 modem behind a PCIe port (`board/sdx55.c` with `board/sdx55_pcie.h`, `board/mhi_sdx55.h` and `board/sahara.h`), unchanged, on a test phone wired otherwise than the one that has it, with made-up files: against models of the arbiter and the modem's PMIC, the clock controller, the pins, RPMh, the port with its PHY and link, the SMMU and the modem itself. A register reached while nobody would answer, a write before the reads of step 1 are over, or a request of the modem's outside what it was given, fails any scenario | Nothing asked for, nothing touched. Step 1 writes nothing, and says no to a power-on block that is not ours or not one. Each step alone, and the modem off after it. The whole way: the first program through the boot ROM, the others over Sahara, the system's start, its services, its files read over TFTP and written to nowhere, its file system's copies, its low power mode and the receiver, none of whose positions is in the log. Fifteen ways it can break on the way in, each said and the modem off after it: supplies, domain, clock, PHY, link, the name of what is behind it, the stream, the boot ROM's error, a modem that never gets ready or never answers. Requests of the loader's past a file's end, or for one there is none of; places and lengths in the rings that are not to be believed; datagrams cut short; a modem that restarts; more messages than a ring has room for; a run that ends meanwhile; and a panic at every fifth write of the way in and one in 29 after it. Sahara's words alone, and what the K40's board says. |
| `loc_xtra_test.c` | XTRA in the QMI LOC client (`board/loc.c`), compiled as it is, given the modem's indications and responses | What the receiver says of the predicted orbits it has (0x37), where it would get more (0x36, its own request 0x29) and of each part (0xa7, 0x35), a request refused outright, a server list cut short left out whole, and a part's request as it goes out. |
| `cpufreq_driver_test.c` | The CPU frequency driver, unchanged, against a model of the EPSS block | Every group with a core of the kernel's is asked for the top row of its own table, a group without one is left alone; a chip with two groups at another address; tables of one row and of every row; nothing written without the boot argument or the feature. |
| `ddr_driver_test.c` | The memory bandwidth vote, unchanged, against a model of the RPMh sequencer's first slot set and a command database built in the test | What is sent, to which resources (the memory's bus clock managers, found by name among those of their kind), the vote left for the loader on the way out, and that the slot set is as it was found, also when RPMh does not answer; nothing is written into a slot set that is in use; a chip with RPMh elsewhere. |
| `haptic_driver_test.c` | The vibration motor's driver, unchanged, for either of its chips, against the model of the pins with the motor's chip on them: an I2C device that answers only while its reset pin is driven high | A look leaves the chip in reset; the reset is released once and nothing is written; a chip that is another, or nobody answering, and the chip is back in reset. Configuring it writes Android's values and no other register, the analog ones only while their lock is open; a write that does not read back, or a fault the chip reports, and it is back in reset; back in reset at the run's end. Loading waveforms and playing are not covered. |
| `nfc_driver_test.c` | The NFC chip's driver, unchanged, against the model of the pins with a chip that speaks NCI over I2C on them: it answers only while its enable pin is driven high and says with its interrupt pin that it has a packet. Off unless asked; who the chip is, then off again; nobody there; the pin that would open its firmware stuck high; the reader without a card, with one, a command to it and let go; and that nothing of a card is in the log. |
| `ir_driver_test.c` | The infrared LED's driver, unchanged, against a model of the clock controller, the pins, the serial engine with its DMA and the SMMU. Off unless asked; the look writes nothing but the clocks' votes; the engine touched only with its clocks on and only in its first page; the pins lent only for a transfer and back at rest before its status is read; the engine's address leads through the SMMU to the waveform, read-only, and to nothing else; the wrapper's votes never cleared; every way a frame can fail; the vote and the SMMU as they were found at the run's end. The waveform is compared with a second one worked out another way. No light is seen by it. |
| `imu_driver_test.c` | The motion sensor's driver, unchanged, against the model of the pins with an LSM6DSO on them: an I2C device with the chip's identity, its control registers (a software reset puts them back) and its output bytes, which a scenario sets | A look reads the identity and writes nothing; another chip, nobody answering, a bus that is not at rest, a write that does not read back or a reset that does not end, and nothing more is done. Configured: reset, then BDU and IF_INC, then 104 Hz at the board's range, nothing else written; samples come out through the board's turned mounting as the right orientation and milli-g in `hw.sensors.*`. At the run's end the reading stops and the accelerometer is powered down, also after the chip stopped answering and when it holds the bus's data line down; the pins are as they were found. The driver's thread stopped (as the run's end stops the other cores) inside its take of the pins, or in a byte the chip is sending with the data line held low, at a look as well: the bus is clocked free and the pins are given back as the run found them. While the orientation is followed `hw.sensors.hid` says 1 (for backboardd's library), 0 before, once the chip is lost and from the run's end on; with `orientation_hid=0` the orientation is followed and `hw.sensors.hid` stays 0. `hw.sensors.motion` (the samples for Darwin's motion stack) says 1 with it and goes back to 0 at the run's end, and never with `motion_hid=0` or `orientation_hid=0`; `hw.sensors.sample` says "0 0 0 0 0" before the first sample, then one sample's number, the time it was read and its milli-g together, the number and the time growing. The same driver on a board that lists a BMI160 instead, against a model of that chip as `bmi160_core.h` has it (commands that take some reads of PMU_STATUS to be carried out and are dropped if they come while another is, a reset during which it does not answer): its identity, the order it is configured in and each register read back, the samples and the rates through the mounting in exact milli-g and milli-rad/s, the gyroscope never commanded when its rates are not for Darwin, nothing given before it is configured, the orientation not known once it is lost, both halves suspended at the run's end -- also when the run ends while the gyroscope is still starting, or the chip drops the command. A model of the datasheet as remembered, not a chip. |
| `adreno_driver_test.c` | Recovery needs a verified floor, fresh fence progress and a continuous HFI history. A contact or a pair of compositor jobs can request a short boost subject to both thermal guards, progress and measured clocks. Also checks the opt-in CB0 fault window, mixed submitters, missing clocks, read-only sampling without FAR and the last sample before context removal. The GPU's driver, unchanged, its pieces called one at a time against a model of the registers they touch: the clock controllers' (a power switch that follows its collapse bit, the frequency counter counting what is selected onto it), the SMMU's, the GMU's message queues in memory of the test's, the display interface's counters | A panic's quiesce takes the core's second stream away before context 0 stops translating. A page table made for a mapping that then fails at the level below is in memory, or goes there with the next commit; an unmap where nothing was mapped makes no tables and asks for no memory. The next kernel's stop of a GPU block left running judges the register bus's clock by measuring it, not by its control register (which reads 0), and stops the GMU and the SMMU's streams; without that clock CX alone is switched off. A run whose step failed after it switched CX on switches CX off again, and the bus clock it voted for; one that stopped where `adreno=N` asked keeps CX on (for `adreno_only=N+1`); CX it found on and could not switch off is left alone. The GMU's answer of two words is no yes; its error text reaches the log without what is not printable. A zap shader header of three bytes is refused without a byte read past it; `display_probe=1` on a frame counter that never holds still gives up. The gpu_rest_*.inc scenarios model a quiet GX stop, five fresh GMU replies, retained translations, clock and heat policy, a new SQE and scratch write before submission, and exit or panic from slumber. They do not emulate firmware execution or measure physical power. |
| [`alioth_panel_test.c`](alioth-panel.md) | K11A command-mode timing and clock model | Read-only survey, P0 meter write limits, faults at each MMCX write and packet, dropped clock updates and return to 60 Hz |
| `alioth_flip_test.c` | Command-mode VIG0 flips on the Redmi K40 | TOP0 bit 26 only, pending-at-start and missed scans, passive one-frame MISR comparisons, board identity, firmware scan geometry, flush bits, DMA bounds and direct scanout with 6 or 11 MiB slots, including scaler phases, row pitches, rejection cases, both swap trace lines, direct surface reuse, automatic native wait policy and explicit overrides, per-client VSync and wait buckets, 60 Hz exclusion, dark-to-light phase recovery, fast-mode rollback and bounded swap grace with the phase lock, serial wrap, retirement and timeout bounds. Plane tracing counts retained layers and rejects aliases, cropped, unbacked and multi-planar scanout pairs. The DMA0 model checks the native 60 Hz gate, pending flush bits, upper-layer events, both addresses, blending and exact register restoration. The UBWC trial checks first-frame eligibility before console release, slot limits, BGRA payload and flag addresses, full VIG0 state, refusal and exact restoration. Its automatic path also checks the loader capability, exact engine registration, task mismatch and late-registration fallbacks. Colour observation rejects unexpected selector sizes and never reads beyond inline data. |
| `speaker_driver_test.c` | The speaker amplifiers' driver, unchanged, against the model of the pins with two amplifiers on them (two I2C addresses, registers of two bytes) and a command database | Its look reads and nothing else: level 1 shows the pins and the supplies' names without one write and without using the bus; level 2 reads each amplifier's own registers; one or both not answering, another chip of the family, a bus that is not at rest; nothing is written into an amplifier, the pins are left as found. Preparing them from a configuration file built in the test: each is reset first and gets its Music profile and no other register, interrupts masked, transmitter off, calibration from its own fuses, lowest volume, still powered down; another chip, a missing amplifier, a write that does not stick, a file whose sum is off, that is cut short or that writes a fuse. Starting them: powered up and unmuted only once the PLL has locked, an amplifier without a clock never gets its power stage on. The volume moves 6 dB a step at most and never above Android's level; a slow fade looks at the status after every step, and a fault in its middle ends it with both powered down; stopping fades, mutes and powers down; a fault while playing, or the run's end, and both are powered down at once and nothing more is written. The monitor: the average of three looks picks a row of the file's table, a row holds from its lowest to its highest, both included, between rows the last one holds, the larger of the two amplifiers' reductions is returned, nothing is written; a table whose sum is off is not used. |
| `speaker_cs35l41_test.c` | The same driver on a board with two CS35L41 (`board/speaker_cs35l41.h`), unchanged, against the pins with both chips on them: registers of four bytes, a reset pin that clears them, a DSP that runs once a firmware is in its memory and its core started; the files made up in the test | The looks read, and give the reset pin back as found; the set-up's order and values, each speaker's own tuning and calibration, the default where one is missing; no output ever has its power without its protection running, and none is heard before that has answered; the volume in steps of 6 dB, never at 0 dB; a fault, an error of the protection, a chip that no longer answers, words of all ones, a held line, a power that does not go off, a start or a set-up that fails half way: both in reset, and set up again from there; one bad transfer is no fault; a set-up given up, and a panic in the middle of one. A model of what the driver relies on, not a chip. |
| `cs35l41_test.c` | What `board/cs35l41_core.h` works out without the chip | The volume register over its whole range and its steps; where a firmware's and a tuning's records go in the DSP's memory, and that none can go anywhere else or past an end; files cut short at every byte; the calibration's range; the fuses taken apart, and that both layouts' fields fit. |
| `guard_test.c` | The speakers' guard (`board/guard.c`), unchanged: integer arithmetic with no hardware under it, fed tones | A full-scale tone is held at once to 6 dB under a square wave's power, after seconds to 9, after minutes to 12, and never further than the limit asks; no sample over the peak limit, a single spike turned down at that very sample, nothing clipped; sound of ordinary loudness passes untouched; 50 Hz and a constant are taken out; the level comes back when it is quiet; the amplifiers' level and the monitor's reduction are counted in; the decibel arithmetic. |
| `memory_floor_test.c` | The floor under the memory limits of lsd, installd, pkd, fileproviderd and containermanagerd (`kernel/overlay/bsd/kern/memory_floor.h`, applied by `kern_exec.c`) | Apple's 16 and 12 MB for lsd raised to the floor; each of the five and no other name (not one that only begins like one); a limit of the system's (-1, 0) and a limit at the floor or above left; `memfloor=0` and a floor that does not fit raise nothing. |
| `sandbox_blastdoor_test.c` | Which "is this process sandboxed?" questions the sandbox stand-in answers yes (`kernel/overlay/bsd/kern/sandbox_blastdoor.h`, asked by `kern_minimac.c` for request 2) | Messages' BlastDoor, by its long name and the kernel's short one, is sandboxed; no other name (not one with only part of it, nor one in another case), and no process that is gone; a question that names an operation, no place for the answer and a pid no process can have are left as before; `sandbox_blastdoor=0` answers nothing. |
| `amfi_jit_test.c` | Which mappings of anonymous memory the AMFI stand-in refuses (`kernel/overlay/bsd/kern/amfi_jit.h`, asked by `kern_minimac.c`'s map_anon hook), and which refusals it says | A region for a JIT (MAP_JIT), with a fixed address or not, is refused; every other mapping, every flag but MAP_JIT, is left alone; `amfi_jit=1` (any value but 0) allows the JIT; the first refusal to each process is said and a second is not; after 16 processes nothing more is said, and nothing is written past the table. |
| `gic_v3_irq_test.c` | The interrupt controller of the generic boards (`arch/arm64/kernel/gic_v3_irq.c`), compiled as it is, against plain memory for the distributor and the redistributors and a stand-in for the CPU interface's system registers (a queue of what an acknowledge reads, a note of every write) | An extended SPI or an LPI that is acknowledged is counted, masked where the distributor can (an extended SPI, when it says it has them) and ended, and the interrupts behind it are taken; only 1020 to 1023 end the loop, with nothing ended; a core switched off and started again is set up again (Group 1 on, every priority, its timer enabled); a `redistributor-stride` that is not whole 64 KB frames is not used, and said; a stride past the region's end stops the walk; a distributor smaller than 64 KB is refused before anything is mapped. |
| `psci_smp_test.c` | The other processors of the generic boards (`arch/arm64/kernel/psci_smp.c`), compiled as it is, against a firmware the test plays (CPU_ON, CPU_OFF and AFFINITY_INFO go to the test instead of SMC or HVC, and what a started core does the test does in its place) and a clock that moves only when it is read or waited on | A start the firmware refuses (ALREADY_ON) fails and is not counted, by the conduit the loader named, to the kernel's reset vector; a core that ends the system before CPU_ON has come back hands the return to the boot processor and switches itself off, not taking itself for the only one; the exception note of a core given up on earlier, left while another core is waited for, is not taken for that one's: it is started, counted, and told to stop at the end. |
| `psci_idle_test.c` | Idle cores taken down by the firmware (`arch/arm64/kernel/psci_idle.c`), compiled as it is, one thread playing every core: when one goes down, what the SoC's timer is set to, who is woken, and what is put back | The timer is set to the earliest deadline, early by what coming back takes, in the timer's own ticks; a core the firmware sends straight back has lost nothing and is given nothing; the boot processor never goes down; without `cpu_suspend=` nothing starts |
| `frames_test.c` | What iOS tells of each frame's deadline (`drivers/board/frames.c`), compiled as it is: the program's message is a buffer, the clock the test's | A late one is said with how long it ran and waited; an id nobody was given, one done twice and one whose place was taken count nothing; without `frames=` the calls are refused as before |
| `core_lists_test.c` | Which big core a thread is put on with `sched_prime=` (`arch/arm64/kernel/core_lists.h`), put through the order XNU chooses in | A frame's thread goes to the fastest core and stays; every other takes it only when no other is idle, and leaves it as soon as one is |
| `a64emu_test.c` | The emulator of the arm64e instructions an ARMv8.2 core lacks (`arch/arm64/kernel/a64emu.c`), compiled as it is, handed a trapped thread's saved registers, with the program's memory an array and models of the kernel's `copyin()`/`copyout()` (a byte at a time under 16 bytes, as the kernel's are) and of `copy{in,out}_atomic{32,64}` | Each instruction's effect on the registers, the memory and the PC; an aligned load or store of 4 or 8 bytes (LDAPUR, STLUR, LDRAA), or a load of 2, is one access, so a value another thread replaces meanwhile is read or written whole, never half old and half new; an unaligned one is still made, a bad address stays the undefined instruction with nothing changed; PACIZA..AUTDZB with a register other than 31 are left undefined, as pacstrip leaves them; the log is the first three of a kind and the thousandth; each trap of a 64-bit thread is told to the trap counters once, emulated or not. Under qemu-aarch64 its FJCVTZS and LDAPURS* are compared with the processor's, value by value. |
| `a64emu_stats_test.c` | The emulator's trap counters (`arch/arm64/kernel/a64emu_stats.c`), compiled as they are, told of traps as `a64emu.c` tells them from the CPUs and processes the test says, with the line's call entered and run by the test | Each trap counted once by its class and its CPU, with preemption off around it and on after; the misses and faults said one by one with the word read where the process is, in the loader's log and not on the console; the addresses that trap most merged over the CPUs by address and process, most first, and the one that traps all the time kept with its whole count while 500 others go through the table; the line made when there were traps since the last, its call entered by the first trap and by no other while it is entered, and not at all with `a64emu_secs=0`; nothing counted with `a64emu_stats=0`; kinds the counters do not name said by number. |
| `user_exception_trace_test.c` | What the kernel says of a user thread's exception (`systrace=1`) and of an `abort()` (`arch/arm64/kernel/user_exception_trace.c`), compiled as it is, with the thread's registers, the program's memory, the clock and the console the test's | A report as before: who, the registers, the shared cache's slide, the text a register points at, the frames; the text cut before the first character that is not printable (a newline would make a line that looks like the kernel's, an escape would work the terminal); a program that takes exceptions or aborts in a loop gets ten reports in ten seconds, and the next one says how many were left out. The kernel thread CPU samples exclude idle time, follow thread IDs across exits and report incomplete snapshots. |
| `qemu_helpers_test.py` | `tone_in_wav.py` and `screen_shows_draw.py`, which `qemu_boot_test.sh` judges the sound and the screen with | A tone's frequency found in a WAV file, another refused, silence and a short sound no tone; the shell's picture told from the text console. |
| `qmi/` (`run.sh`, `test_qmi.c`) | The QMI helpers the Wi-Fi driver talks to the radio's firmware with (`board/qmi.c`), compiled for the host under the address and undefined-behaviour sanitizers | The coding against bytes written out by hand, with tables that have every kind of element; requests and replies over a made-up router: in time, late, never, crossed, undecodable; indications; a server coming and going. With `ATH11K=DIR` (ath11k's sources) also every one of its tables, filled at random and to the brim, and a hundred thousand damaged messages. |
| `../Documentation/examples/example_led_test.c` | The example driver of [Documentation/writing-a-driver.md](../Documentation/writing-a-driver.md), against the model of the pins | That the guide's code compiles and does what the guide says: nothing without its boot argument, a look that writes nothing, a pin in use left alone, the pin given back. |
| `buttons_driver_test.c` | The buttons' driver, unchanged, against a model of the PMIC arbiter and the two peripherals the keys are on | Each key is read where the board says it is, on two different wirings; a key held at the start, a part of another kind, an arbiter of another version; a volume-up pin with no pull, pulled down, an output or switched off is not taken, and is said as it is; that the driver writes nothing but read commands. A key is believed when two looks agree: a single look that differs is neither a press nor a release. The presses are counted in the driver's summary. A PMIC that stops answering is said eight times, then the driver gives up and leaves the bus alone. |
| `rtc_driver_test.c` | The PMIC clock's driver, unchanged, against the same arbiter with the clock's block (and its alarm's) behind it | The count is read where the board says, through this system's channel, on two wirings, and `hw.rtc_seconds` counts on from it; a carry out of the low byte between the reads is caught and the count read again, and no second read is made without one; a board without `rtc { }`, `rtc=0`, a stopped clock, a block of another kind, nobody there, no channel and a dropped transfer give no count and no `hw.rtc_seconds`; nothing is ever written to the PMIC. |
| `torch_driver_test.c` | The flashlight's driver, unchanged, against the same arbiter with a flash LED module and the PMIC's temperature alarm behind it | What a driver that writes to a PMIC must never do: a write outside the module's six registers, a current above Android's, a light left on after a fault, past its time limit or at the run's end. Also `/dev/hakios-torch` as Darwin uses it, and the same part on another chip. Each thing the module can say is wrong puts the light out on its own: its fault flag, a channel open or shorted, either temperature threshold, a drooping supply; so does an alarm that can no longer be read. A channel of the arbiter that has become another peripheral's is not written through. |
| `battery_driver_test.c` | The battery's driver, unchanged, against the page of memory the loader publishes the firmware's readings in | The readings reach the sysctls and a change is followed; an update caught half written, a charge that cannot be, a page that is not the loader's are not taken; what the audio DSP reports instead is handed on. USB family changes reach the power source even at constant charge. |
| `fuel_gauge_driver_test.c` | The fuel gauge's driver, unchanged, against the arbiter with gauge and charger blocks behind it | The charge on the vendor's scale, the voltage, a small charge current with its sign, each state of the charger; two copies that differ and a transfer dropped twice hand nothing on; a missed port reading keeps the charger in. Alioth charger observation covers APSD, limits, signed current, thermal bits, timing, invalid results and edges. The optional USB family follows late or lost APSD readings and shares one sample with observation. No PMIC writes. The wall test replays up to 24 observations on a new plug without extra reads. |
| `plug_watch_test.c` | When a charger plugged in or pulled out between two of the battery manager's rounds calls for a round at once (`board/plug_watch_core.h`, used by `board/adsp.c`) | A look that finds the port not as the last round read it calls for a round now, and two more a second and three seconds after; the same port, a look without an answer, or one before any round decides nothing; a late round does for both rounds after that are past; a second change counts from itself; `battmgr_plug=` 0 never looks, anything else 100 to 5000 ms. |
| `ufs_driver_test.c` | The storage's driver (`board/ufs.c`), unchanged, against a loader: a thread that answers its page over a made-up disk and notes every request (`board/ufshc.c`, its own controller driver, is left out: there and not used) | Partitions become devices and whole units do not; reads of any offset and length go a bufferful at a time; without `ufs_write=1` nothing takes a write; with it only darwin does, whole blocks from `storage { }`'s `write-first` to the partition's end, and only for the process that holds the claim; a loader offer or a partition that differs from the board's in anything makes no write possible; a loader that fails or goes silent is an error and is asked nothing more; a page whose buffer or block sizes no request could be made with makes no devices. DSU Data tests model hardware modification on writable mapping, repeated idle pushes, concurrent writes, a failed map, a partial block and a writable page-in. In every scenario the loader is never asked for a write outside what the port may write |
| `var_store_test.c` | The data volume's store (`init/var_store.c`), as it is, built against libmini's header with the host's C library behind it, over a sparse file standing in for the partition darwin | `var_store erase` zeroes the archive of each slot whose header checks out, a last part block too, then the header, and writes nothing past what the header said; a header that claims more than a slot holds is no header; the keychain is packed only with `var_store_keychain=1`, nothing else by that name is left out, and the rest of the directories left out stay so. |
| `init_test.c` | Process 1 (`init/init.c`), as it is, built against libmini's header with the host's C library behind it: its paths under `/private` in a directory of the test's, its children only noted, the boot line the test's | On DSU Data the first system identity survives the second boot, a real update is noticed, and the optional chronod comparison preserves both copies, including a failed restore. The notification trace reports only metadata. Test both read-only source mounts, rollback and a temporary timeline directory without touching the original. A preferences file a boot argument asks for (`dark=1`, `btnolpcore=1`) is made anew where it is named and given to mobile: a symbolic link, a second name of a file of root's or a linked directory that the store put back in its way is not followed, and root's file is left as it was. A job line of more words than there is room for is not run, rather than run with its `&` lost; a job list longer than its buffer runs no half line; a directory record of length 0 ends each of the walks; `sleep` and `epoch=` with more digits than a number holds give a day and no clock; the kernel's build date is read from its version string as the kernel reads it (`drivers/iokit/build_date.h`), and the clock is raised to the newest time of the volumes, left when it is ahead of them, and not taken to a stamp more than ten years past the build; the PMIC clock's count (`hw.rtc_seconds`) and the host's `epoch=` give the difference saved in `/private/var/db/rtc-offset` (made anew, not written through a link the store put back), and a boot without the host raises the clock to the count plus it, never back, never past ten years after the build, with a difference below 0 taken and a file of words or none left alone; an exec that fails with `etc/quiet` gives process 1 its standard error back, and `>>` on an exec line is refused. |
| `rwtouch_test.c` | Timed multi-point paths in rwtouch | One down and one up, 120 Hz deadlines, continuous arc, horizontal motion, 600 ms hold, dropped late samples and refusal before touching on invalid input. |
| `darwin_tools_test.py` | The parts of the Darwin image tool (`darwin/tools/mkimage26.py`) that need no IPSW | Which files a pruned image leaves out and keeps; a thin or fat Mach-O is arm64e by its subtype, whatever its capability bits; a file with the fat magic that is no Mach-O (a Java class file, a header cut short) is not one and does not stop the tool; a string table keeps English, Base and its `Loc` keys; of `MODEM_FW` an SDX55 modem's files go in as they are, another's as its driver looks for them. NotificationOverlay checks the two stock bundle names, membership, links and resource hashes. The ActionMarks cases check the annotated tours, unchanged gestures and waits, distinct labels and the argument limit. |
| `to_bench_test.c` | Export a nested directory tree with the RAM test helper | Sibling directories survive traversal and each regular file appears exactly once |
| `jb_preinstall_test.py` | `components/tweaks/tools/jb-preinstall.py`, run on a prefix and .debs made in the test | A package goes into the prefix and into dpkg's database, through a link the prefix has inside itself; a .deb whose SHA256 is not the index's, a file under a link that leads out of the prefix (the package's own or the prefix's) and a hard link to a file outside it are refused, and nothing is written outside |
| `apfs_image_test.sh`, `image_file_test.c` | The image builder (`tools/apfs/mkapfs.py`) and the kernel's APFS reader (`bsd/miscfs/apfs/apfs_lib.c`, built here as `apfs-tool`) against each other, and the drivers' lookup of firmware in the RAM disks (`board/image.c`) on what they make | Every entry of every volume of two made-up images (firmware stored as it is, compressed text, a file in its attribute, a link, a second volume) reads back as it was made; firmware stored as it is is used where it lies in the RAM disk, a compressed file is read out once and kept; md1 is looked in before md0; a directory, an empty file, a missing one and a path too long for the lookup are nothing; a directory record whose name has a zero byte or a '/' in it (its block summed again) is reported as damage, not listed, and one that names the root again is not walked into |
| `apfs_commit_test.sh`, `apfs_commit_test.c` | The deferred APFS writer on the 48 GiB Data layout | Counts block types, requests and flushes, reopens every prefix of an atomic replacement and checks the file contents. |
| `apfs_group_test.sh` | The kernel fsync gate with simultaneous callers and a second wave during I/O | One bounded collection window, no success before the covering commit and no loss of an earlier success on failure. Per-vnode push accounting excludes concurrent writes to other files and counts immediate retries, scan time and errors. Pageout covers a busy mount, abort ownership, a failed mapping and retry, and a 16 KiB page across a short EOF. |
| `apfs_sync_test.sh` | The end of a run on a read-write APFS volume (`apfs_rw_sync_all()` of `fs/apfs/apfs_rw.c`, cut out unchanged) while the system goes on changing it | One commit a volume and then back, whatever changes meanwhile; a broken volume and a clean one left alone; a commit that fails keeps none of the others from theirs; more volumes than it remembers end too |
| `input_queue_test.c` | The queue between the touch and key drivers and Darwin (`board/input.c`, `/dev/hakios-touch`), unchanged | Only a physical DOWN wakes the GPU worker. What a driver posts reaches a reader whole, in order and with its time, a read taking as many records as it has room for; a position past the panel is held at its edge; a queue nobody reads keeps the newest 512; a program may write samples and nothing that is not one; five of a driver's fingers held for a second and a half give the GPU back and end the run, one lifted in time does not, and fingers a program writes never count |
| `backboard_input_test.c` | backboardd's touch screen and buttons on Darwin 26 (`userland/userland/src/inject26.c`), its input part cut out of the file unchanged by `run.sh`, with just enough of CoreFoundation, IOKit's HID events, dispatch and notify, the events it makes kept and counted, and `/dev/hakios-touch` a script of samples and errors | A frame of the screen has the fingers that touch and the one just lifted, the hand touching while one of them does; 65535 is the screen's far edge; a finger past the ten, or lifted or moved without having landed, changes nothing; every event made is let go of. A read a signal interrupts is read again; a read that fails lifts the finger that was down, lets the side button go and opens the device again, whose touches then go on; a device another program reads (EBUSY) is opened once it has let go The phone's orientation (`hid_orientation.h`, included by the part), the kernel's sysctls a script: the service is made only once `hw.sensors.hid` says 1, and not at all within a minute of its not saying so, or without IOKit's two calls; each known orientation it changes to is sent once as its usage (0x65 portrait ... 0x6a face down), built in, with its time in its one child and later than the last; never "not known" nor a read that failed; the same again only after ten seconds; the looking stops when the kernel says 0; a kernel without `hw.sensors.hid` gets the touch screen and the buttons alone. The accelerometer's samples (`hid_motion.h`), the kernel's `hw.sensors.sample` a script of texts and a client's "ReportInterval" set through the service's own callbacks: the service (page 0xff00, usage 3) is made only while `hw.sensors.hid` and `hw.sensors.motion` both say 1, not within a minute of the first not saying so, and not without `IOHIDEventCreateAccelerometerEvent`; each sample the kernel has read is sent once as an accelerometer event, in g, built in, dated when it was read, not one not read yet, a read that failed or a text that is not five numbers; every one while nobody has asked or what was asked is "not configured", every other at 200 ms, every one at 100 ms or less, none (and the kernel not looked at) at 0. |
| `backboard_input16_test.c` | Bounded coordinate-free input timing under `fb_time_at`. The same on the main Darwin 26/27 image, where backboardd's library is `libhakios.dylib` built from `userland/userland/src/inject.c` (`darwin/userland/inj26.sh`), not `inject26.c`: its input part (from "---- backboardd: the touch screen and the buttons" to "---- containermanagerd") cut out of the file unchanged by `run.sh`, in `backboard_input_test.c`'s stubs and scenarios | As `backboard_input_test.c`: two fingers down, moved and lifted as ever; a read a signal interrupts is read again; a read that fails lifts the finger that was down, lets the side button go and opens the device again, whose touches then go on; a device another program reads (EBUSY) is opened once it has let go |
| `springboard_remote_test.c` | What SpringBoard's library (`userland/userland/src/inject_sb.c`) does on two notifications of its remote control that any program can post, `com.hakios.layers` and `com.hakios.switcher`: its part from the `SEND` macros to Control Center's fades cut out by `run.sh` unchanged but for those two macros, against an Objective-C runtime of the test's whose `objc_msgSend` looks the method up and ends the program on a selector the class has not got, as SpringBoard's does | A layer tree of an ordinary depth is said whole, masks included; one deeper than `LAYERS_DEPTH_MAX` (sublayers or a chain of masks), walked on a stack of SpringBoard's main thread's 1 MB, is said down to that depth with a line that it was cut, never overflowing the stack. The switcher's sources are tried in turn until one is taken; a coordinator class without `+sharedInstance` or without the method is not asked for it, and a method of that name that takes anything but an integer and a BOOL is not given the numbers for a source |
| `ufs_whitelist_test.c` | The one check every command of the kernel's own UFS driver passes before it reaches the controller (`board/ufshc.c`), as it is | The driver's own cases, and its verdict said in a line kept whole; every SCSI operation with every flag and data direction: what passes is only ever on the list of reads, never with the W flag or data to the device; only SCSI commands of the SCSI set, of the UFS type, to a unit reads may go to; a read whose length is not what is expected, of no block, without the R flag or without data from the device does not pass. Mutations that let a WRITE through, drop the direction check or the unit check are each caught. |
| `ufs_native_read_test.c` | How the kernel's own UFS driver reads (`board/ufshc.c`, `ufshc_read()`), against a model of the controller: registers of the test's memory and a thread that does what slot 0's command says when its doorbell bit is set | The bytes asked for and no others, across a part of a block; a bufferful a command; the doorbell rung only while this kernel's list is the one in and running and the loader does not take it back; an answer that is not good is an error, counted, with nothing copied; a controller slower than the spin is waited for by the poller; nothing before the driver is usable or once it is off or closed. |
| `bt_uart_test.c` | QCA6390 clock, supply, loopback, ROM, RAM firmware, H4BC handoff, in-band sleep and rollback checks on alioth and the Bluetooth controller's power, UART and identification (`board/bt_uart.c`), its firmware sent and the controller handed to Darwin (`bt=2`), against models of GENI, GCC, RPMh, TLMM, SPMI and a controller | Nothing is written before everything is inspected; each refusal says why; the four UART configurations in turn; HCI_Reset and the version read; a patch and a configuration sent whole, each segment answered as the patch's mode says, a refusal, a missing or unknown file and an unanswered reset each stopping the bring-up; packets longer than the FIFO sent as it empties, whole packets read and the line brought back in step |
| `bt_hci_test.c`, `bt_qca_test.c`, `bt_queue_test.c` | What is answered or changed between bluetoothd and the controller (`board/bt_hci.h`), the firmware's files and segments (`board/bt_qca.h`), the two queues between them (`board/bt_queue.h`) | Packets' lengths; the vendor commands' answers with what bluetoothd's parsers read; the controller's events as bluetoothd is to see them; a TLV patch, a configuration and an ELF file told apart, every byte in segments of 243, the answers each mode leaves out; the line and the ring held to a plain list over twenty thousand steps |
| `bt_host_test.c` | Darwin's side of Bluetooth (`board/bt_host.c`): its kernel control com.apple.uart.sk.bluetooth called as XNU's sockets call it, in front of a controller that keeps what it is sent (Skywalk model with socket, registration rollback and permanent offline checks) | One socket at a time: a second refused while one is connected, the first one's half-written packet reaching the controller whole; a write, or the UART's settings, from a socket that is not the connected one refused and changing nothing |
| `bt_wcn6750_test.c` | redwood's WCN6750 driver's plain parts (`board/bt_wcn6750_qca.h`, with `board/bt_queue.h`), on the phone's own byte strings | The controller's version answer and its fields; the NVM made fit (the address tag, the transport, deep sleep kept or left as the phone's file has it) in a file with and without its outer header; the patch's segments and their answers; the ring across its end |
| `scmi_perf_test.c` | The CPU performance diagnostics over SCMI (`board/scmi_perf.c`), unchanged, against a firmware behind the channel's shared memory and doorbell | The version, the domains and each one's level and limits are read and said; no more than four domains; a firmware that does not answer, answers with an error, with another message's token, refuses, or answers longer than the shared memory (by a word, or more) is believed in nothing; an answer that fills it is taken; a channel the board describes wrong (no shared memory, no mailbox, a doorbell past the page or off a word) is said and nothing is asked, a doorbell in the page's last word is rung; a level read back with an error after a set is said as none; only when asked, on a board that lists it. In every scenario every message asked is one that only reads. |
| `audio_device_test.c` | `/dev/hakios-audio` (`board/audio.c`), unchanged | What a program writes goes to the driver that plays it, 1024 frames a pass, whole frames only; once the writer stops a line says how long, how much of it was sound and how loud, and what the sink did not take; a recording keeps the first seconds asked for, a block a write, and never runs past its memory, even when one-frame writes bring more block headers than it was made for; the volume Darwin sets is kept with how many times it was set. |
| `appcheck_test.c` | The read-only look at the application registry (`userland/userland/src/appcheck.c`), with the frameworks played by the test | A framework, a class or a method that is not there is named and counted, and the exit code says so; nothing is registered, installed or created. |
| `install27_test.c`, `install27_test.py` | The trial that has the system install one application of ours in RAM (`darwin/userland/install27.h`, `install27.py`) | It starts only on 24B119 from RAM with `ipa_test=1` once; done means a user application, installed, no placeholder, the version asked for, both containers there. Of a package: one application, no links, no path out of it, the size and checksum built into the tool. The same test checks ramfs_install gating, the three exact executable names and build IDs, and the data mount. |
| `poster_tmp_test.c` | Temporary directories in PosterBoard (`components/wallpaper/poster_tmp.h`) | With `poster_tmp=1` errors pass through. With `=2` the framework gets one retry on a transient error from parent creation or mkdtemp. Attribute failures, a full disk and denials pass through. |
| `native_layout_test.c` | Native status bar and rate policies (`components/statusbar/`) | Only the selected 1080 × 2400 compact provider shifts the right-hand icons. Check the 55 px correction, the gap to the cutout with four signal bars and charging, overrides, rollback and frame rate opt-ins. |
| `dial_test.c` | Compass magnetic dial (`components/statusbar/`) | Check tilt, rotation, stale or weak data, explicit opt-in and immediate return to native device motion. |
| `app_motion_test.c` | Device motion in applications (`components/statusbar/app_motion.h`) | Check that only the known build is changed, all five words or none, and when it is wanted. |
| `motion_fake_test.c` | The made-up movement of `motion_fake=1` (`userland/userland/src/motion_fake.h`) | Check that the three sensors tell of one and the same movement. |
| `motion_pace_test.c` | How often the sensor hub gives its samples (`userland/userland/src/motion_pace.h`) | A chip faster than asked, in bunches and unevenly, still gives 100 samples a second and none ahead of its time. Who gets that rate. |
| `chrono_reply_test.c` | What the widget service is told when replicatord does not answer (`components/chrono/reply.h`) | Only chronod, with `chrono_repl=1` once among the boot arguments, and only the two clients and the method types of 24B119; callers share one question and its bound; past it every one of them gets the empty answer, and a late real one goes to those who ask in the two seconds after it. |
| `audio_plugin_test.c` | The audio server's plug-in (`components/audio/audio_plugin.c`), unchanged, included with just enough of CoreFoundation, CoreAudio and the Mach clock, its devices never opened, called through its own table as the HAL calls it | The speaker's volume reaches the kernel in eighths of a dB under the loudest, 48 dB from top to bottom, 0 as silence; a volume that is not a number -- as a scalar, in decibels or to be converted -- is silence, never the loudest, and reads back as a number. The actuator started and stopped while the speaker plays leaves the speaker's count of frames, and the line at its stop, as they were; only the speaker is said to play. Both input builds check first open, last close and silence on short reads. The iOS 27 build also checks four logical channels and scratch erasure. |
| `record_analysis_test.c` | What the phone's recording test (`components/audio/record_test.c`), unchanged, makes of its WAV file, included with just enough of CoreFoundation and the Objective-C runtime that it compiles | A recording shorter than the vibration's time is measured over the samples it has, never past the end of its data; one at -6 dBFS says -6.0 before the vibration and while it lasts. |
| `brightness_slider_test.c` | The brightness slider's library (`components/brightness/inject_brightness.c`), unchanged, included with just enough of CoreFoundation, the Objective-C runtime and `sysctlbyname()`, its constructor replacing CoreBrightness's methods in the test's own classes | The slider's 0 to 1 is the kernel's `hw.backlight.level` 0 to 1000, and CoreBrightness's own setter is still called with what it was given; a value past either end -- infinite, or past what an int holds -- is that end, and one that is not a number tells the kernel nothing, never a dark panel; Auto-Brightness is `hw.backlight.auto`; what is asked is the kernel's level, or the panel's while automatic, and any other key CoreBrightness's; a setter of other types is left alone. |
| `station_test.c` | The Wi-Fi station layer (`board/sta.c`), unchanged, between Darwin's Wi-Fi side and a model of the radio's driver | Nothing is asked of a radio that is not there; a scan's networks are read by index, 128 at most however many the radio hears; the radio's channels are held to the room there is; a join, the link, a leave; the standing network joined again whenever the radio comes on, and again after a join that fails; a network lost by itself; nothing reaches a radio that has gone. |
| `apple80211_test.c` | Darwin's Wi-Fi requests, SIOCGA80211 and SIOCSA80211 (`board/apple80211.c`), unchanged, answered from a model of the station layer whose records may say more than there is room for | A scan's networks in Apple's layout, one a request, and EIO once all are given; a network's name held to 32 bytes and its elements to the room the layout and the caller have; nothing copied past the length a request gives; a join's name and passphrase checked and kept out of the log; a scan of the channels named, or of every channel; how a join went in Apple80211's numbers; what is not built refused as that. |
| `lx_test.c` | The kernel's side of the Wi-Fi driver's object (`board/lx.c`), unchanged, with a stand-in for the network stack that can refuse the radio's link | An attach the stack refused is tried again, and only the attach: the queue of frames to send and its thread are made once, so that one thread takes each frame out of the queue once; a link that is attached is not attached again. The driver's object itself (`kernel/lx`) is not built here. |
| `lx_ht_test.c` | The HT fields the station sends at association | All capability words, both stream masks, A-MPDU spacing and factor, including unchanged defaults and invalid requests. |
| `lx_early_test.c` | The handshake's first message while the driver is being told of the association (`kernel/lx/src/lx_early.h`) | Left alone, or kept and answered once, the last of several; none after a new join; one that is too long; the switch off. |
| `lx_prefer_test.c` | K40 station selection during a join | 5 GHz scoring, fixed access point, refusal type, duplicates and bounded retries. |
| `lx_wpa_test.c` | The WPA2 handshake of the Wi-Fi driver's object (`kernel/lx/src/lx_wpa.c`), unchanged, as the station's side, against an access point's frames made beforehand with Python's hashlib and cryptography | The passphrase's key and the unwrapping of a key are the standards' examples; messages 1 and 3 are answered with messages 2 and 4 the access point can check, and the keys are its; a forged message 1 between the access point's and its message 3 does not have the genuine message 3 refused, and once the keys are proven changes none; a message 3 or group message sent again is answered without a key to install again, and the group's packet number is not taken back; a message 3 whose RSN element is not the beacons' is refused and nothing of it taken; the passphrase's key is wiped once the keys are proven. The rest of the object (`lx_80211.c`) is not built here. |
| `lx_base_test.c` | The layer under the Wi-Fi driver (`kernel/lx/src/lx_base.c`), unchanged, on the host's threads, with the little of FreeBSD's LinuxKPI headers it uses and their names empty files | A delayed work that is pending -- on its queue, or waiting for its time -- is not queued again: false, and it runs once, as Linux's; `kfree(NULL)` is nothing, and finds no size in front of NULL; a ring or a socket buffer so large that the layer's rounding would come round past 0 is none. The rest of the object (`lx_80211.c`, `lx_bus.c`) is not built here. |
| `test_alioth_camera.py` | K40 camera module extraction in `components/camera/tools/` | Synthetic tables exercise sensor identity, wiring, power steps, register settings and ISP tuning. No vendor files are needed. |
| `alioth_camera_bars_test.c` | What a RAW10 picture of the K40's sensors says of the way it came (`board/alioth_camera_bars.h`) | The eight bars of a sensor's own test pattern are found in the four modules' sizes, in each order of colours and either way round, and the range and the means are the picture's. Seven bars, bars that lean, a wrong stride, a lower half that differs, a dead lane, two lanes exchanged, a ramp, black and noise are none. |
| `alioth_camera_dma_test.c` | K40 IFE address translation | Check frame page bounds, inherited routes and context ownership, both stream matches, invalidation and rollback. Preserve live mappings when release cannot be verified. |
| `alioth_camera_isp_test.c` | Titan 480 Lite clocks, CSI decoder and IFE | Exercise clock ownership, PLL and branch failure recovery, pattern and sensor inputs, RAW10 geometry, write master readback and reset acknowledgements before shutdown. Each of the four sensors' PHYs takes its own timer root and branches and no other's, and the decoder only the PHY and the lanes whose clocks are on. |
| `alioth_camera_map_test.c` | K40 live RAW frame mapping | Check one read-only slot per lease, token and process identity, ABI and range checks, close, stop and mapping failures. |
| `alioth_camera_parts_test.c` | The K40's four camera modules (`board/alioth_camera_parts.h`) | Each module's row against the phone's wiring, supplies and power sequences, written down a second time in `alioth_modules.h`; its file (made up, with the phone's timing) is taken by its own row and by no other, and refused with any byte of its identity or its power sequences changed, cut short, starting the stream or holding its registers anywhere but in the commands for it, or with a size or a number of lanes its registers do not say. The main module's older check and the rows' say the same of every changed bit. |
| `alioth_camera_power_test.c` | K40 IMX582 power, pins and clocks | Model the two bus gates, Titan domain, PM8008 supplies, RPMh vote, MCLK0 and sensor ID. Interrupt startup at each stage and verify restoration in reverse order. |
| `alioth_camera_steps_test.c` | K40 camera startup and teardown | Check explicit stage selection, unwind on failure, retention after a failed release and complete frame slots within the mapped ring. Validate the optional cam_43 and cam_isp4 booleans and cam_ae30 modes alongside the capture words. |
| `alioth_camera_table_test.c` | K40 IMX582 module table | Reject truncated or inconsistent RWCTAB02 blocks, power or streaming commands and image dimensions before hardware access. |
| `alioth_camera_votes_test.c` | K40 camera memory and multimedia power levels | Model the command database and shared RPMh slots, including ownership conflicts, stale acknowledgements and failures during restoration. |
| `camera_driver_test.c` | The camera driver (`board/camera.c`), unchanged, against the pins with the PM8008i and a sensor on an I2C bus of them, the PMIC arbiter, RPMh, and the camera's blocks as registers that keep what is written, the IFE's frames coming at the sensor's frame length | `/dev/hakios-camera` as Darwin reads it: a frame length any process may ask for, up to the longest (1.7 s a frame), is waited for and the frames go on, nothing given up; a sensor whose tables cannot be used leaves the node refusing opens and reads (EIO) at once, not waiting for frames nobody makes. The alioth IMX582 scenario checks its module prefix and power preconditions, then reads the ID over simulated CCI pins with no register writes. A match register of the SMMU found free and never written is not put back over the driver that took it meanwhile, and one the camera took is; a sensor with two supplies switched by pins gets each pin back as it was found. The K40 completion test checks separate and coalesced DONE and RUP events, short frames, overflow and SMMU faults. |
| `camera_front_app_test.c` | What the Camera application is told of the K40's front camera with `cam_front=1`: one fixed-focus colour module, no depth and no lamp, and nothing changed without the exact request, the live node or a matching method. |
| `camera_wide_app_test.c` | What the Camera application is told of the K40's two rear cameras with `cam_wide=1`, and the dial it then has (`components/camera/src/camera_iris.h`, `camera_zoom.h`) | No dual wide camera and an ultra-wide one, when AVFoundation has the device; else the model's own answers, as without the exact request, the live node or both matching methods. From either lens the buttons 0.5x, 1x and 2x lead, by CameraUI's own rules, to the lens and the part of its picture their labels say, and so does every step between them; points in other units are left alone. |
| `camera_photo_test.c` | Replay the device handoff, GNR bypass, asynchronous encoder output and CameraUI local persistence callbacks with synthetic sample times and request pointers. Check opt-in, typed methods, missing and out-of-order events, failure reporting, elapsed milliseconds and the log limit. Ask the JPEG preference for every answer CameraUI can give, and name a finished file by its attachments and its first bytes. The service and app use separate counters on the phone. |
| `camera_video_app_test.c` | Count primary, encoder and movie input samples in synthetic one-second windows at 15 fps. Check drops, duplicate timestamps, typed CameraUI forwarding, warnings on a completed movie and slow encoder drain at 15/30 fps. Exercise the AVC preference with normal video, other modes and formats, and mismatched method signatures. |
| `camera_device_test.c` | Darwin's capture device in cameracaptured (`components/camera/src/camera_device.c`, with `camera_isp.c`), unchanged, included with just enough of CoreFoundation, CoreMedia, CoreVideo and the vendor's `dlsym()`, every CF object and allocation counted, against a `/dev/hakios-camera` of the test's; built with clang (`-fblocks`), left out without it | The preview's pictures come from the graph's pool at its size, and a frame leaves no CF object behind; the camera opened is closed. Started and stopped again and again with a tuning for its sensor, nothing of a worker's is left once it has ended. The K40's front camera is shown only where the kernel says it serves that module. After the kernel's fault (EIO, for the rest of the run) no worker is made again by the graph's reservations and a start fails, not one that never gives a frame. A K40 port that is only reserved takes nothing from the one that runs, and one the kernel refuses for good stops nothing. A zoom that is not a number is no zoom, and a focus window not a number or wider than the frame is one within it. The K40 test covers still output from a leased frame, rear photo zoom points, graph units and matching preview and still crops. The Live Photo test checks the format and CameraUI together and rejects mismatched getters. Its live_preview scenario passes real model frames through the trace callback with a silent still sink. Focus movement and the quality of the resulting photographs need a phone. Check exact opt-in for the four-pixel preview, one frequency read per primary render, and timing by sensor crop and actual path including partial fallback, unavailable frequencies and window reset. The photo43 scenario checks the live FES format, renders 4032x3024 stills at 1x and 2x with synthetic edge bands and verifies an explicit 4224x2376 crop. The preview tests cover a GPU loan, photo tracing in the same session, pre-submit refusal, a late fence and unconfirmed completion. With `cam_wide=1` the ultra-wide module is a second rear stream with the iPhone's port, ID, formats and no motor, only where the kernel serves it; the three modules are taken in turn, one at a time, a refused or another module's frame is no picture, and for each rear camera at 1x and 2x the viewfinder and the photograph show the same field. |
| `camera_isp_test.c` | The cameras' picture processor of Darwin's capture device (`components/camera/src/camera_isp.c`), as libhakios-media builds it, its allocations counted | Check the optional IMX582 cadence policy, delayed exposure feedback, gain budget and failed writes, and the same policy for the front and the ultra-wide module in their own lines and gains. A frame is taken only in RAW10, at least 4x4, with lines of at least five bytes for every four pixels, the last group's whole (a width one more than a multiple of 4 needs a group more than its cells do); a frame refused is neither read nor drawn, and the smallest frame of every shape taken, odd widths and heights among them, is drawn within its lines, still and in full. A photograph drawn in eight pieces on threads that then end is the picture drawn in one, and nothing it allocated is left once each piece is done; each of its allocations refused in turn, nothing is drawn and nothing is left allocated. Compare the IMX582 preview byte for byte in eight pieces, including padding, shading, rotation and fallback. Check the route returned by each piece, including allocation refusal and bilinear zoom. Compare both live integer preview kernels and the host-only baseline against the CPU reference, including both output plane pitches, rounded group tails, texture tables and RAW word reuse. |
| `camera_lens_test.c` | The K40's camera stages (`board/camera.c` with its `alioth_camera_*.h`), unchanged, from the boot arguments to the last register put back, on a model of the phone with a clock of its own: the two bus gates, the clock controller, the pins with four sensors and the PM8008 as I2C devices on them, RPMh, the SMMU's tables, the CSI receiver and the write master | The main camera leaves the accesses and the log it left before the other sensors were known, hashes recorded with that driver (`LENS_RECORD=1` prints them anew). A register asked while its clock or its domain is off, a pin or a PHY that is not the sensor's, a supply at another voltage and a frame past its memory fail any scenario; at the end every gate, pin, regulator and stream is as it was found. Each of the other three sensors comes up and goes down in the steps of its own module, none sooner than the wait before it, speaks on its own pins only, and leaves nothing on but the panel's supply the macro one asked for; another sensor in its place, a rail RPMh never answers for, and a clock, a pin or an LDO in use stop it with the reason said. Where the PMIC arbiter shows the rails, VDIG found on at the sensor's voltage is left to whoever has it, and at another voltage the sensor stays off. `cam_lens` and `cam_bars`: the ID, the tables, and eight frames of each sensor's picture or bars through the driver's page tables, the last one looked at where it lies; bars that lean, seven of them, black, short or missing frames and errors on the wires are no success, and are put back like one; the kernel leaving in the middle; and arguments, a board's row, a file or a power step that is another's touch no register. The live modules in turn (`cam_front=1`, `cam_wide=1`): the capture service is played with its real calls, so each session is an open, a module by its number, a header the service takes, frames lent read-only and looked at where they lie, an exposure, each given back, and a close; a module starts only when the one before is wholly put back, also where the service dies with a frame lent or while the sensor is set up; a module that loses an acknowledgement, stops answering, never answers or meets a fault, and is put back in every step, costs its own restarts and then is refused alone, and only a step not confirmed down or a frame still lent ends them all; a module without its file, or whose pictures would not be those the service takes, or not asked for at the start, is never switched to. |
| `camera_wiring_test.c` | Where the camera driver (`board/camera.c`), unchanged, takes its sensors from | Each sensor is put together from the board's `camera { }` and `sensor@N` nodes, its chip's ways and the SoC's clock registers; for the test phone with the first phone's cameras that is, field for field, the table the driver used to carry; a chip or a clock it does not know, and a `camera { }` with no sensor, are refused with the reason, and no register is touched. The clocks' rates and dividers it works out of the SoC file's PLL configurations are the ones it had written in, and a PLL that cannot make them is refused. The PM8008i's registers a write may reach are its chip enable and the sensor's own LDOs' set point, mode and enable, and no other, refused before the bus is touched; a sensor's table (RWCTAB02) is taken only with its magic, 1 to 16 modes and all its parts within the file. |
| `sound_driver_test.c` | The sound driver (`board/sound.c`), unchanged: its pins, the SMMU and the stream's events | The four pins of the speakers' TDM interface are the board's `speaker { }` `sound-pins`, each with the board's function, and no other pin is touched; the bit clock and frame sync it watches are the first two of them, and a bit clock without frames is no interface running; a free match register and context of the apps SMMU are set up with page tables of the DSP's buffers and put back as found, and what the boot chain set up for somebody else is left alone; the DSP's events give a write's period back and count its errors and underflows. On a board with two CS35L41: the MI2S interface's three pins and what the DSP is told of its port, `sound=1` to `3` from the pins to the tone with the amplifiers shut down before their clock, the first sound held back for them, a set-up again after a fault, and how loud they may be with and without the speakers' calibration. Also checks the optional CS35L41 listening trial, including omitted and excessive level requests, missing calibration a requested pre-gain and no restart after failure. |
| `wifi_driver_test.c` | The Wi-Fi DSP's bring-up (`board/wifi.c`), unchanged, its parts that need no TrustZone and no running DSP called one at a time: against the apps SMMU's registers, IPCC's doorbells and the shared memory with GLINK's queues and the DSP's items, the DSP's side played by the test | A free match register and context are taken for the radio's stream and put back as found; one a kernel before left for the stream is taken over with its context -- the stream sent to fault first -- not doubled, and given back invalid and off; one that covers the stream and is somebody's is left, nothing written. Only the Wi-Fi DSP's doorbells are heard and cleared, by the link's look and by the sweep before the start; the modem's and the audio DSP's are left. A channel the DSP closes and opens again three times starts afresh each time: our open and close sent, our ten intents offered once a session, the DSP's last ones forgotten. The DSP's last words, its entries' names and the channels it opens reach the log as printable text. Once the DSP says it has given up, a message to it fails at once and the link comes down. Starting and stopping the DSP, and the steps that talk to it, are not covered. |
| `wifi_qca6390_test.c` | A Wi-Fi radio behind a PCIe port (`board/wifi.c` with `board/wifi_qca6390.h`, `board/qca6390_pcie.h` and `board/mhi.h`), unchanged, on a test phone wired otherwise than the one that has it: against models of the clock controller, the pins, RPMh, the port with its PHY and link, the SMMU and the radio itself. A register reached while nobody would answer, a request of the radio's outside the pages it was shown, or one it makes while it may not, fails any scenario | Nothing asked for, nothing touched. Step 1 writes nothing and leaves a dark port alone. Step 2 asks for the supplies the board names and finds the radio, without the SMMU. A port that wakes up with its table of streams passed by and full of something. Steps 3 and 4 give the firmware in its pieces, open the channel, say hello, hand a service's words to the driver above (played by the test) and start the firmware again twice in the same memory. `wifi=1` beside the system's start, and its end in order. Nineteen ways it can break on the way in, each said and the radio off after it; restarts that fail; MHI's reset unanswered; a firmware that gives up in use; places, lengths and messages of the radio's that are not to be believed; a full ring; 700 messages; a run that ends meanwhile; and a panic at every seventh write of a whole run. After each the radio is in reset, off the bus, and the SMMU as it was found. ath11k (`kernel/lx`) is not built here, and no scan. |
| `mic_driver_test.c` | The microphones' driver (`board/mic.c`), unchanged: its blocks and pins, the DSP's answers, SoundWire and the codec | On a made-up SoC whose `lpass { }` is no real chip's: the SoundWire pins it sets up are `swr-tx-pins`, their slew fields `swr-tx-slew`, and the hardware control register is the one `tx-swr-hctl` names, all put back as found; the DSP's refusals are named and its votes given back with their handles; the SoundWire link comes up, reads go with their ids and an answer for another read is not taken; the codec is found by its ID and set up as Android sets it up, and a register that does not take a write stops it there; the digital codec's version is its own ID's (2.1: the SoundWire mics' clocks in the VA macro, 2.0: in the TX macro, another or half of one: not taken, nothing written), and the decimator's high-pass filter is put at 150 Hz while it settles only when it was elsewhere; what the DSP says of each read it was given is taken only from the recording's service, for a read's token and a period there is, and an error or a short event is counted; the ring Darwin reads gives nothing for half a frame and one frame for one; the run's lines are said again at its end. The alioth model checks the ADC1 path, DEC0 DMA, the one-second peak window, service identity, session isolation, low-gain one-shot capture, stream timeout and retention on failed shutdown. |
| `slpi_driver_test.c` | The sensor DSP survey with synthetic tables | Verify the three opt-in arguments, physical layout, page ownership, SMEM bounds and rail levels without writing to either mapping. Check the optional catalogue boundaries, empty files and exact lookups. Replay the empty sensor partition and read back both proposed AP items in separate scratch memory. |
| `slpi_start_test.c` | The sensor DSP started, linked, served, read and stopped (`board/slpi.c`, `slpi_rpc.h`, `dsp_link.h`, `ssc.c`), unchanged and as a boot runs it, on a model of the registers, the shared memory and TrustZone, with a sensor DSP the test plays on a thread of its own: SMP2P, GLINK, QRTR, FastRPC through the SMMU's tables and the sensor hub | Each `slpi_step` does its part and nothing of the next; however a step ends and wherever the run ends, the DSP is asked to stop, shut down once and only if it was started, its rails given back, "off" said and the SMMU put back; the audio DSP's request for the same rails stands; on a panic's way that is done without a lock; the system has the sensors with `slpi_step=8` alone; lengths of the DSP's that are not true are not believed. |
| `slpi_fastrpc_test.c` | Sensor registry listener exchanges | Verify request boundaries, read-only handles, listed directories, temporary write sinks, the one interface the DSP is given and clean disconnect on a mock transport. |
| `ssc_test.c` | Sensor service 400 | Compare audio and sensor DSP framing. Exercise late discovery, accelerometer, gyroscope and light reports, on-demand K40 compass lookup, samples and disable with `slpi_mag=1`, malformed packets and reconnects. |
| `slpi_registry_test.c` | Names used by the sensor DSP | Accept bounded names under sensor roots and the version query. Reject unrelated paths, short buffers and embedded terminators. |
| `venus_hfi_test.c` | What is said between us and the video unit's firmware (`board/venus_hfi.h`) | The shared region as Linux's and the phone's own kernel lay it out; packets word for word; a ring's end, a full ring, one that says it is not ours; a message whose length is none, or longer than what was written, is not believed; the properties behind the first answer, known, unknown and cut short. |
| `venus_driver_test.c` | The video unit switched on, its firmware started, spoken to, given a picture to encode and stopped (`board/venus.c`, `venus_encode.h`), unchanged and as a boot runs it, on a model of the two clock controllers, RPMh, the SMMU, TrustZone, memory behind caches, the unit and a firmware the test plays on a thread of its own | Each `venus_step` does its part and nothing of the next, and everything is as it was found after it, however it ended; a register without its clock or domain, a clock switched while nothing drives it, TrustZone's calls out of order, memory the unit was not shown, a session's command out of turn and memory given back too early fail it. Every refusal and silence of the hardware, TrustZone and the firmware ends the step it is in; a firmware that is not shut down keeps its clocks, its tables and its memory; on a panic's way all of it is undone without a lock. |
| `venus_service_test.c` | The video unit's encoder offered to programs (`board/venus_service.h`), on the model of `venus_driver_test.c` with a firmware that encodes for two sessions, and surfaces of several layouts | What the unit gives back is the checksum of the picture it has seen in memory, through the SMMU and beneath the caches: every picture of a movie is the right one, and comes in order with its time. Two sessions at once; a full queue, a surface that cannot be read, a picture left out. A page is never given back while the unit sees it. One session's error leaves the other alone; a firmware that breaks down or falls silent ends in the unit switched off and started anew, three times; the run's end and a panic with a picture on its way. |
| `video_unit_test.c` | What the video unit writes, made ready for a movie file (`components/camera/src/video_unit.h`) | H.264's and HEVC's parameters found and left apart, delimiters left out, a length before each unit; 20000 made-up pictures come out as they went in, and noise is read no further than it goes. On the phone `components/camera/src/video_check.c` encodes drawn pictures, has Apple's decoder decode them and compares. |
| `adsp_driver_test.c` | The audio DSP's bring-up and its link (`board/adsp.c`), unchanged, its parts that need no TrustZone and no running DSP called one at a time: against IPCC's doorbells and the shared memory with GLINK's queues and the DSP's items, the DSP's side played by the test | The DSP's answer to a request for an intent is taken for the channel it names by its own number, not for ours of the same number; an intent of the DSP's told again is known once, at its new size, and nothing longer is sent into it. Once the DSP says it has given up, a message to it fails at once, a question over APR is not waited on, and the link comes down. The DSP's last words, its entries' names and the channels it opens reach the log as printable text. A QRTR hello on "IPCRTR" closed and opened again is answered as the first was. A normal stop retires the sensor and file ports. On a panic, quiesce skips both handlers and takes no mutex, with the shutdown call modelled on the host. Real DSP startup and shutdown and the battery manager still need a phone. |
| `ramfs_ledger_test.c` | RAM file page attribution | Known classes, exact component lengths, clones, truncation, peaks, overflow, and no writeback credited to a writer PID |
| `ramfs_guard_test.py` | RAM file growth and page-in space | Run the allocator, writes, clones and pager against bounded maps in `ramfs_guard_host.c`. Cover concurrent reservations, allocation failures, short writes, reads and dirty retries. |
| `sparse_driver_test.c` | The sparse image's driver (`board/sparse.c`), unchanged, against the RAM disk's memory with an image at its end; the fake kernel's block devices take its requests as a file system's | The blocks that are in the image are served at their own addresses, across block borders and up to the last sector; one that is not reads as zeros and is counted; nothing writes it; a table entry that points past the image's blocks reads as zeros and is reported, not as the memory after the disk; a header whose sizes do not fit the disk, or fit it only because a sum wraps, makes no disk; a disk that cannot be made after all (no character major left, its node's name taken) gives back the majors it took |
| `minicrypto_test.c` | The kernel's stand-in for corecrypto (`crypto/mc_aes.c`, `mc_digests.c`), as the kernel has them, with the parts of XNU's own corecrypto they rest on, from the kernel tree `kernel/env.sh` names (left out without it); on the host and under `qemu-aarch64` | AES-128, -192 and -256 through the ECB, CBC and CTR descriptors the kernel calls give FIPS 197's and SP 800-38A's answers, CBC in place and CTR in uneven pieces; MD5, SHA-1, SHA-384, SHA-512 and their HMACs give RFC 1321's, FIPS 180's, RFC 2202's and RFC 4231's; the boot self-tests pass. A key of a length AES does not take fails and leaves the whole context zeroed, also the key before it, and every mode refuses a context with no key (after such a key, zeroed, or garbage): an error and zeros out, never the plaintext and never a read past the key. |
| `backlight_test.c`, `thermal_test.c`, `orientation_test.c`, `sensor_axes_test.c`, `sensors_test.c`, `lsm6dso_test.c`, `bmi160_test.c` | The arithmetic of these drivers (`*_core.h`) | Curves, ranges and steps; the orientation detector's low-pass gravity and the dead zone on the diagonal that stops auto-rotate flapping; a sensor chip's mounting turned onto Darwin's axes and its counts scaled to Darwin's units, over every input. |
| `boards_test.py` | `tools/boards.py` and `tools/devicetree.py` | What a board file may say and what is refused, with the reason and, for a slip, what was meant; what is read from a device tree; where packages are found; the tables written; what `doctor` says of a package at each step. |
| `qupclocks_test.py` | `tools/qupclocks.py`, on clocks written the way Linux's `gcc-*.c` writes them | A serial engine's clocks for `touch { }` found by its name, the votes and their bits |
| `device_test.py` | `tools/device.py`, in a repository of its own | A package is brought in from a branch or a directory, listed, exported and removed; work that is not the tool's is left alone. |
| `mkboot_test.py` | `arch/arm64/boot/mkboot.py`, on a made-up UEFI | The boot image a phone's bootloader is given: the shim, the UEFI and the payload compressed, the device tree after them, Android's header and digest; a shim built for another memory map, a UEFI of another size and what is not a payload are refused. |
| `identity_test.py` | `tools/identity.py` | A phone's seed made once and kept outside any checkout, and what the loader (`arch/arm64/boot/src/unit.c`) makes of it: the serial number, the ECID, the addresses, as `loader_test.c` holds the loader to |
| `image_test.py` | `tools/image.py`, on a phone and an iPhone device tree of the test's own | One image of the loader, the kernel and the boot arguments, its payload byte for byte mkpayload.py's; the boot image with the phone's UEFI; what publish puts into a phone's repository and what it refuses (Apple's data, a changed file); an image given the identity of an IPSW, once and again; what an image holds |
| `ram_package_test.py` | `scripts/ram-package.py` with small made-up files, `scripts/ram-start.ps1` rehearsed where there is a PowerShell | What the folder holds and what is refused; the start script's steps in their order, none that writes the phone's storage. Left out in part without the phone's UEFI build. |
| `maintainers_test.py` | `MAINTAINERS` and `scripts/tests-for.py` | Every pattern names a file, every test and document is there, every driver, tool, script and test belongs to a part; what tests-for.py says to run for a file |
| `logcheck_test.py`, `phone_day_test.py` | `tools/logcheck.py` on logs written there; `scripts/phone-day.sh` with a stand-in for `./bench` | Each part's state from its driver's own words, a panic and a kernel that never started; what changed from one run to the other; the day's runs in order, its summary, the stop at the first that did not go or not, a run that left no log |
| `bench_test.py` | `./bench` in a copy of what it uses, with a made-up phone and one stand-in for fastboot and adb that plays Android, the phone's bootloader and the resident loader | Where the phone is, as `bench state` says it; a run from Android to its log: the phone sent to its bootloader, the resident loader booted there, the payload with the kernel, the identity and the board's arguments with the defconfig's in their place, the log fetched and looked at; another phone's bootloader, a loader that took the phone for another board, no kernel and a second command while a run holds the phone refused; a kernel that does not know the phone and a second run in one session of the loader warned of |
| `release_test.py` | `scripts/release.sh` in a git repository of its own | The tarball of a commit with the list of its files in it, and that list what `tools/files.py` goes over in the unpacked tree, which has no git (what `make check` runs on there); without the list, what is on disk less the build's output; the same commit, the same tarball; release notes from the sections not released yet; the tag; changes not committed, a version that is not one, a tag that is there and a firmware file are refused |
| `kconfig_test.py` | `tools/kconfig.py` and `tools/gen_headers.py`, on a Kconfig tree of the test's own and on the repository's | The language as this tree uses it (depends on, select, default if, def_bool, menus, if blocks, source) gives Linux's values; what a fragment asks and cannot have is said; what is not this language is refused; savedefconfig gives back the same configuration; kconfig.h defines every symbol under #ifndef and names what is off; the tree's Kconfig, its fragments and drivers.c hold together; the headers user space shares come out without the kernel's part, each compiling on its own. |
| `phone_ready_test.py` | `scripts/phone-ready.py` in a checkout of its own: one phone, a kernel and a loader of a few bytes, adb and fastboot as scripts, a git history | All of it here; nothing built; a kernel or a loader older than its sources' last commit or a file not committed; a loader that does not know the phone; the identity built in, given or missing; the Bluetooth firmware of a run at `bt=2`; the radio's address at `wifi=`; which phone, which run |
| `porting_test.sh` | `Documentation/porting.md`, on a made-up phone with a made-up SoC | The guide's tool and data steps work for a device nobody has described, with none of the addresses of the phones the code was written on. |
| `qemu_boot_test.sh KERNEL` | The built kernel in QEMU, through the loader, to its first process, and what is typed on that process's shell (`make qemu`; left out without a kernel or QEMU). `qemu_host.py` is this computer's side of the network, `tone_in_wav.py` and `screen_shows_draw.py` judge the sound and the screen | The kernel starts on two processors and the emulator's board, takes its virtio devices, mounts a root of nothing of Apple's and runs its `/sbin/launchd`; then TCP both ways, UDP, ICMP, the virtio disk, sound and input, processes, signals, pipes, sockets, threads, Mach messages, kqueue, files in ramfs, memory, IOKit's registry and a picture swapped onto the screen; no panic ([Documentation/qemu.md](../Documentation/qemu.md) lists all of it). |
| `qemu_post_test.sh KERNEL` | The built kernel in QEMU with `kernPOST=1`: XNU's own tests before the first process (`make qemu`) | Some thirty of the kernel's tests and over a thousand checks pass, none fails, and the first process starts after them. |
| `qemu_smp_test.sh KERNEL` | The built kernel in QEMU on four processors (`make qemu`) | All four start through PSCI and run, and programs are told four; four threads of a program run side by side (on a computer with four processors, in well under half the time of one doing it all); eight threads take turns under one lock and lose no count; nothing panics. Then on one processor: it starts, and threads and the lock work there too. |
| `place_kernel_test.py` | `kernel/host/llvm/place-kernel.py` on a Mach-O shaped as `ld64.lld` makes the kernel | The image moves to the kernel's address with its pointers, its symbols and nothing else; the segments get their names and protections back; the entry is a thread state; what only dyld reads is gone; what cannot be a kernel is refused. |
| `kernel_tools_test.sh` | `kernel/assemble.sh`, `export.sh`, `verify.sh`, `import-patch.sh`, `syntax-check.sh`, on a small made-up release | A tree is what the repository says; work in a tree is never run over; an export brings it back. |
| `bootargs_test.py` | `tools/bootargs.py` | Kernel arguments, A650 defaults and single-camera options survive regeneration of `Documentation/boot-args.md`. |
| `tools_test.py` | `tools/check-links.py`, `tools/components.py`, `tools/translations.py` | The repository's own checks find what they are for; a translation is in step until its original changes. |

## How a driver runs without a kernel

`fakekernel/` has just enough of XNU's interfaces for a driver's own source file to be compiled as a
host program: threads are pthreads, the clock is the host's, sysctls go into a table the test reads
and writes, boot arguments are a string the test sets, the kernel has as many cores as the test says.
A driver reaches hardware through one seam: its `rd()` and `wr()` are `board/mmio.h`'s, and built
with `HAKIOS_MMIO_TEST` they are the test's `hakios_test_rd()` and `hakios_test_wr()`, behind which
the test puts a model of the registers. A driver's `/dev` node is read and written by its name
(`fake_dev_read()`, `fake_dev_write()`). The file that is tested is the file the kernel compiles.

The models that several tests use are headers:

| Header | What it models |
| --- | --- |
| `spmi_model.h` | The PMIC arbiter, of version 5, (with `spmi_version_7()`) of version 7 with its two buses, or (with `channel_map`) of version 8, with the peripherals a test puts behind it, written one to eight registers a transfer. It can refuse a write, fail or drop a transfer, or never answer, and counts reads past the channels it says it has. A test can be called before each read (`looked_at`), to give a register a value for exactly one. |
| `rsc_model.h` | The first command slot set of an RPMh sequencer. It records what is triggered, can be deaf or busy, and notices commands written while the set is triggered. |
| `cc_model.h` | A Qualcomm clock controller: branches whose halt bit follows their enable or their vote, RCGs whose update bit clears, power domains whose status follows their collapse bit; each can be made to never answer. Writes to registers nobody declared are counted. |
| `pll_model.h` | Qualcomm's alpha PLLs of every kind, in `cc_model.h`'s controller, laid out as Linux's `clk-alpha-pll.c` has them: a PLL locks when it is out of reset and in its run mode (a Zonda in CFA in frequency), runs for its voters, or never. It notices an output turned on before the lock and a running PLL's configuration written, and keeps every write in order. |
| `geni_model.h` | A serial engine of the QUP in its FIFO mode: what its firmware and FIFOs say of themselves, a command cancelled or aborted (or neither), and with I2C firmware a bus with one device whose registers are written and read from the register a write's first byte names. The device can be away (not acknowledged), stop taking data after so many bytes, or hold the bus; an error of the bus can be made to come with a command, a read to end short, the TX FIFO's status to read all ones. With UART firmware, what goes out is kept, the line's bytes are fed into the RX FIFO while the read on the secondary sequencer runs, and the read can take no cancel, or neither a cancel nor an abort; the line can be slower than the writes. It counts reads and writes, notices a word into a full TX FIFO, a command or a read started while one runs, and an access outside the engine. |
| `tlmm_model.h` | The SoC's pins. It counts reads and writes, notices a pin made an output before its level was set, and accesses outside a pin's two registers. A test can put a device on the pins (`after_write`). |
| `i2c_device_model.h` | A device on two of the model's pins that speaks I2C: it takes its address and bytes, gives bytes back, can hold the clock or be stuck in the middle of a byte, and counts a line driven high. A second device can sit at another address; registers can be two bytes wide; it can refuse values after so many. |
| `cmd_db_image.h` | A command database built in the test's memory, with a canary behind it. |

Each takes its addresses from the board the driver under test reads, so a wrong address in a driver
is an access to nothing, which the model counts.

A scenario is a process: a driver looks its board up once and starts its threads once, as in the
kernel. Run without an argument a test lists its scenarios; `workbench/run.sh` runs each.

## The tests' phones

The repository describes no phone, so the tests have their own in `workbench/devices`:

| Board | What it stands for |
| --- | --- |
| `phone-cmd` | A phone with a command-mode panel on an SM7350, with the keys, the audio DSP, a GPU profile and boot defaults. |
| `phone-video` | A phone with a video-mode panel on an SM7325, every part driver listed, known to the loader by its framebuffer. |
| `phone-keys` | A phone wired unlike the real ones: its keys on other PMIC peripherals, behind an arbiter at other addresses that knows this system as its third, on a made-up chip (its `soc.dtsi`). What is still written into a driver shows here. |
| `phone-buses` | A phone on a made-up chip whose PMIC arbiter is of version 7: its keys, clock and flashlight on PMICs of the arbiter's second bus, this system the arbiter's second. The camera's, Bluetooth's and Wi-Fi's tests put its arbiter under `phone-video` for their scenario on the second bus. |
| `phone-scmi` | A phone on a made-up chip without EPSS, whose cores' speeds are the firmware's, asked over SCMI (as on an SM8845): the temperature driver's other path. |
| `phone-i2c` | A phone on a made-up chip with pins, RPMh, an SMMU a PCIe port with a QCA6390 behind it and another with an SDX55 modem, whose touch controller is a FocalTech chip of the FT5x06 family on I2C, its two supplies RPMh's (`phone-keys` has the same part wired otherwise, without a feature: the driver's test reads it). |

The first two carry the values of real phones, so that a test computes what a phone computes; their
names are not real, so that a real package beside them never collides. `workbench/run.sh` generates the tables the
tests are built with from these and the repository's own boards.

## Adding a test

- **For a driver:** keep its arithmetic in a header of its own and test that directly; put hardware
  behind one seam and model it. `backlight_driver_test.c` is the example.
- **For a tool:** a small repository or directory of its own for each test, never the checkout
  (`boards_test.py`: `Sandbox`).
- **For a part of the loader:** a part that is plain C is included by a host program as it is, with
  a made-up firmware behind the calls it makes (`loader_window_test.c`: a memory map; `loader_dsu_test.c`:
  two partitions). A part that cannot be included alone can be cut where its plain C ends; the built
  `loader.efi` has to stay the same byte for byte (`arch/arm64/boot/README.md`).
- A test says what it is for in its first lines, and a check says what was expected when it fails.
- **One scenario a process.** Drivers keep their state in statics; a test's `main` lists its
  scenarios when called without one, and `run.sh` runs each in a process of its own, on the host and
  under qemu-aarch64.
- **Let the driver's threads finish.** A scenario that returns while a thread of the driver still writes
  to the log or to stdout ends its process under that thread: now and then (more often under
  qemu-aarch64) the C library aborts on the way out. Wait for the driver's last word before returning.
- **Wait for everything you then check.** A driver's thread writes its values one after another. A
  test that waits for the first and then compares the second passes a thousand times and fails once
  on a busy machine: `WAIT_FOR(a && b, ms)` before `CHECK(a && b, ...)`, not `WAIT_FOR(a, ms)`. `EVENTUALLY(cond, ms,
  ...)` (`fakekernel/fakekernel.h`) is the two with one condition, so that they cannot differ.
- **Break the code on purpose.** Change the driver one line at a time and see that a scenario fails
  each time: `workbench/mutate.sh TEST SOURCE OLD NEW` does it in a copy and says which scenarios caught
  the change, or that none did. A check that no such change can fail checks nothing; a change no
  scenario notices is a scenario to write, or a line that does nothing.

  ```sh
  workbench/mutate.sh ddr_driver_test board/ddr.c 'level == 0 ||' ''
  # caught by: not_listed_not_asked
  ```

  The same text as OLD and NEW changes nothing: the test as it is, with what each scenario that fails
  says -- the first thing to run on a test being written, one test and not all of `run.sh`.

  `workbench/mutants.py TEST SOURCE` makes the simple changes itself -- each comparison turned the other
  way or made inclusive, each `&&` made `||` -- runs every one, and prints those no scenario noticed.
  Some of those change nothing (a `>` that may as well be `>=` when two equal values give the same
  result); the rest are scenarios to write. A change that leaves a scenario waiting forever is caught when
  its time runs out, two minutes by default: `MUTATE_SECONDS=20 workbench/mutants.py ...` makes a run over a
  driver whose scenarios wait take minutes and not hours.
- Add it to `workbench/run.sh` (`make lint` says so of a test that no script of `workbench/` runs).

### A650 linear upload views

The existing `graphics/arcturus/validation/fp32_probe_test.cpp` and
`graphics/arcturus/validation/c_api_test.cpp` suites cover the named
`metal_upload_view` trial, unsupported pitches and access modes, exact
last-row bounds, deferred source blits, later writes before submission,
caller lifetimes and preservation of adjacent bytes. Run the tests
matching `upload_view` and `only_plain_aligned`.

### A650 draw encoding cost

`graphics/arcturus/validation/draw_cost_test.cpp` uses the repository's shader fixtures.
It times the window server's approximate draw counts, pipeline changes and bindings at the
C++ encoder, including pass changes. The timer ends before the final commit and excludes
the packet inspector. Compare on the same host with the same fixtures and flags.

```sh
cd graphics/arcturus
make -j1 ARCTURUS_CHIP=650 CXXFLAGS=-O2 out/host-a650/tests
ARCTURUS_DRAW_ROUNDS=31 ARCTURUS_DRAW_CAPTURE=/tmp/before.bin out/host-a650/tests draw_cost_two
# Rebuild after the edit, repeat with /tmp/after.bin, then compare
cmp /tmp/before.bin /tmp/after.bin
```

The optional capture saves the first submission of each workload in full, including the
buffers with tile bodies, group state and descriptor tables. It needs about 50 MiB per
build. The test checks completion and binning in both routes. Timing has no pass mark.

### A650 scanout negotiation

`graphics/arcturus/validation/ubwc_test.cpp` checks the Mesa layout and
the kernel reply before automatic scanout. The display and screenshot
tests above exercise the matching kernel and loader protocol.

### A650 compositor defaults

`graphics/arcturus/validation/fp32_probe_test.cpp` checks the A650 process
selection, native routing exclusions, explicit split trial and the 256-word
fragment policy. `graphics/arcturus/validation/ca_paths_test.cpp` checks the
cover and part switches together, including ArcFetch overrides.
`bootargs_test.py` verifies the documented defaults and rollback arguments.

### A650 optional pass diagnostics

The two `order_default_` cases in `graphics/arcturus/validation/render_test.cpp`
check a 30-tile scrolling frame and a 10-tile pass mixing feedback and sampled
textures. Each runs without binning, with binning and with some draws skipped.
The tests compare the ordering register on every visible draw and the complete
model image including row padding. `ARCTURUS_NATIVE_CAPTURE` saves the six
submissions when running this filter. Use a separate file for each filter.

The three `native_default_` tests in `graphics/arcturus/validation/render_test.cpp`
exercise eight A650 submissions. They check BGRA loads and stores with both
light and heavy history, the complete tile layout with a late MRT read,
and the clear outside a clipped RGBA16F draw. Set `ARCTURUS_NATIVE_CAPTURE`
to a file path to save each submission before execution, including its
command and BO tables and all referenced buffer bytes. Compare captures
from the same synthetic inputs across revisions, just as for
`ARCTURUS_DRAW_CAPTURE` in the draw timing tests.

The `frame_map_samples_the_first_tiled_shape_in_each_window` test checks
that a system-memory pass cannot hide a later tiled sample, even after the
ordinary frame timing buckets are exhausted. The single-fetch tests in
`graphics/arcturus/validation/fp32_probe_test.cpp` and
`graphics/arcturus/validation/render_test.cpp` cover activation and final
routing, including a vertex binding that aliases either attachment on the
last draw. Timing and physical cache coherence require a device.

The A650 Mesa host target also runs the coverage cases in
`graphics/arcturus/validation/ca_paths_test.cpp`, `fetch_nir_test.cpp`
and `render_test.cpp`. They check the transform proof, inline vertex
lifetime, packet and buffer identity on refusal, and pixel coverage.
Use ArcFetch `--cover` for the six on-device comparisons.

The Mesa target below runs the three `pass_cost_` cases in
`graphics/arcturus/validation/render_test.cpp` and
`graphics/arcturus/validation/ubwc_test.cpp`. They check the three
highest estimates across the whole draw list, ties, the masks of
the final tile plan, and unchanged command streams and waits. For
example, `metal_passlog=backboardd metal_passlog_cost=1 metal_passlog_ms=6`
estimates work from clip area and fragment words. It excludes the
job summary mode. It cannot measure fragment coverage or elapsed time
of individual draws.

The experimental `metal_fetch_blend=backboardd` is disabled by default.
It can affect rounding visibly across many layers. On A650 it tries a
companion shader only for single-sample BGRA8/RGBA8 Unorm. A pass log
with `converted=0 over=0` saw no rewritten draw. The same Mesa suite runs
`graphics/arcturus/validation/fetch_nir_test.cpp` and
`graphics/arcturus/validation/fetch_policy_test.cpp` for recognition,
denied shapes, blend factors and option parsing. The compiler and render
tests check cache isolation and draw counts in GMEM and sysmem.

### A650 read-only buffer loads

`graphics/arcturus/validation/fake_isam_test.cpp` validates the sampler and R32 buffer view, offsets 0 through 60,
byte bounds and seven broken descriptors. With Mesa, `graphics/arcturus/tools/kernels/isam_read.ll`
tests word and halfword reads, byte loads, prior writes and image alias rejection. The fake device checks packets.
Use System Check on hardware for execution and cache coherence.

### A650 Apple3 graphics validation

The Arcturus Engine host tests in `graphics/arcturus/validation/compiler_test.cpp` and
`graphics/arcturus/validation/render_test.cpp` run with
`make -C graphics/arcturus -j1 ARCTURUS_CHIP=650 MESA=1 test` when the Mesa host compiler
archive is available. The `apple3_draw_patches_reaches_the_packet_decoder_with_and_without_binning`
case checks triangle and quad patch command streams, tessellation ring addresses, HS/DS state, and
the sysmem fallback. The case is a packet/model check and does not claim that a phone produced
pixels. The factor bounds and ring calculations are covered by
`graphics/arcturus/validation/patch_test.cpp`. The companion
`graphics/arcturus/validation/patch_resources_test.cpp` exercises separate control streams,
domain and fragment bindings at the same Metal indices, sparse descriptors, deferred recording,
and 1×, 2× and 4× targets. Its hand-written fixtures are
`graphics/arcturus/tools/kernels/apple3_patch_resources.ll` and `apple3_patch_fs.ll`.
The apple3_patch_layout.ll domain adds a reverse-order float3 and float2,
sparse attribute numbers, and a per-patch stream. The tests check each
stream's step and byte span and decode a 32-control-point draw at factor
limit 16. System Check 84 checks the corresponding pixels with
metal.apple3.patch.sparse32 and metal.apple3.patch.perpatch.
System Check 82 adds `metal.apple3.patch.resources` and `metal.apple3.patch.msaa` for pixel
checks with `metal_apple3=SystemCheck` on the A650. The System Check source cases for build 80 live in the separate System Check checkout.
`metal.texture.nocopy` is the corresponding no-copy texture case on A650.
Use `metal_nocopy_tex=SystemCheck` to restrict direct imports to the test client.

The A650 compiler_test.cpp case for apple3_int64.ll checks signed and
unsigned high products, quotient and remainder, carries, borrows and
shifts through bit 63. Compile dynamic inputs with ir3, then replace
loads in a separate translation and compare every folded result against
host arithmetic. The device check also exercises generated code.

The same Mesa target runs the three `compiler_apple3_texture_arrays_` cases in
`validation/compiler_test.cpp`. Assemble `graphics/arcturus/tools/kernels/apple3_array_direct.ll` and
`graphics/arcturus/tools/kernels/apple3_array_set.ll` with the other test inputs. The host AIR archive must be
built with this checkout's `graphics/arcturus/tools/mesa/air/` sources. The tests check the disabled option,
ir3 compilation, cube samples and face reads, 3D and depth sampling, sparse argument ids
and rebinding from a nonzero buffer offset. Distinct values substituted for NIR texture
operations check the per-lane selection independently of sampling hardware. Malformed
lengths and unknown texture dimensions must fail. Run System Check with
`metal_apple3=SystemCheck` for the separate GPU readback checks.

The same render suite includes `ms_stencil_whole_clear_respects_the_last_half_tile`.
It checks the 1125 by 2436 allocation without allocating it, then tests 2x and 4x
clears in small planes with and without a short last tile. On A650 the plane is filled by
linear words in that tail case; `metal_ms_stencil=0` brings the tiled clear back.
The same render suite runs `apple3_high_texture_slots_keep_samplers_and_buffers_separate`,
checking slots 16 and 30 in both stages against sampler 15 and 31 buffer descriptors, the compact
layout's refusal, and the high-slot bounds with the A650 Apple3 trial enabled.

The Mesa host case `compiler_gpu_icb_indexed_commands` checks indexed indirect draws with
the gpu_icb_index16.ll and gpu_icb_index32.ll fixtures, including offset and
range validation, a signed base vertex and lifetime of the bound index buffer.
The companion compiler_gpu_icb_index_stream_survives_kernel_cache_roundtrip
evicts the in-process copy and checks the binding and width from disk.

The Mesa host suite also runs `compiler_gpu_icb_inherited_commands`. Rebuild the
AIR front end and its consumers with the same `nir_air.h`. The test compiles
`graphics/arcturus/tools/kernels/gpu_icb_draw.ll` and `graphics/arcturus/tools/kernels/gpu_icb_groups.ll` to ir3,
checks device-buffer binding and folds NIR with known headers and lane ids.
It checks all 16 words per record, reset, unsupported topology and local size,
invalid capacity and type, and that writes skip the header and out-of-range slots.
The producer emits only triangle draws and 1x1x1-thread workgroup dispatches
with inherited pipeline and bindings. GPU consumption needs a separate device check.

The process selection tests in `graphics/arcturus/validation/fp32_probe_test.cpp` run with the
same target. They check that `metal_camera=1` admits only cameracaptured on the A650, and
refuse missing, malformed or repeated keys.
The same suite checks that the IOSurface trace accepts only one bounded decimal row size.
It also checks the 992-byte import trial against aligned pitches and multi-plane surfaces.
The six-option matrix in `validation/fp32_probe_test.cpp` compares the A650
defaults with six explicit `=1` entries, restricts each to one client, then
checks independent opt-outs, malformed words and a different chip.
The Arcturus Makefile also runs `validation/icb_test.cpp` for `metal_icb_gpu`.
It checks the on-device range kernel's predicate on the host, including live
guards on both sides, sparse slots, uint wrap, empty ranges and misalignment.
The same suite checks the 64-byte GPU-authored records, inherited state,
unsupported topologies and the 1x1x1 workgroup limit. The A650 implementation
supports a single command handle in the
argument buffer. A GPU-selected render range can follow a draw on a stored,
reloadable single colour target. Fixed ranges consume GPU records in place.
No GPU pointer becomes a packet.

The Mesa test compiler_gpu_icb_slots_accept_bound_resources_only_with_the_experiment
compiles tools/kernels/gpu_icb_slots.ll and gpu_icb_stride.ll. It checks the
restored archive, two slots swapping real vertex and fragment buffers, four
slot-relative kernel bindings, invalid offsets, foreign resources, lifetime
and partial and full reset. The icb_test.cpp cases check header-preserving
reset ranges and the constraints for closing and resuming a render pass.
Rebuild all AIR consumers with the updated nir_air.h. Use metal_icb_gpu=SystemCheck
to restrict this feature to one client. GPU reset preserves the host-owned plan.
A CPU reset after completion releases the plan for the selected slots.

A650 tight ASTC imports have negative controls in validation/c_api_test.cpp,
validation/texture_test.cpp and validation/fp32_probe_test.cpp. They exercise
the two strides, views, bounds, release timing and per-process opt-in. Before
a compositor trial build darwin/userland/astc_probe.m with ASTC_PROBE=1.
Run /hakios/bin/astc_probe separately as described in graphics/arcturus/README.md.
This checks hardware sampling that the host descriptor test cannot exercise.

The same Arcturus target runs `validation/c_api_test.cpp` to check the nonblocking
submission observation before and after publication and on failure. The case in
`validation/fp32_probe_test.cpp` checks the `metal_sg_at` gate, time bounds,
multiple output surfaces and console line lengths. This opt-in A650 diagnostic
requires backboardd, `fb_swap_pairs=1` and `fb_swap_guard=1` or `2`. Use the
kernel uptime in whole seconds, for example `metal_sg_at=315` to sample command
buffers created from second 315 through 319 (exclusive). The engine buffers
the observations in RAM and logs them with `sgE:` after a two-second grace period.

The `apple3_limit_` tests under `graphics/arcturus/validation/` check both
16,384-texel axes in `texture_test.cpp`, the packet fields for 512 threads
and 16 KiB of shared memory in `compute_test.cpp`, and the linkage of 60
fragment inputs and eight RGBA outputs in `link_test.cpp`. These inspect
descriptors, command words and masks. System Check exercises the shader
reads and the 32 bytes per sample on the device. The same suite checks the
per-process threadgroup memory query in `fp32_probe_test.cpp`. With the
compiler present, `c_api_test.cpp` adds the static 256 bytes of `tg_arg` to
the encoder allocation and checks totals of 16 KiB, 32 KiB and 32 KiB + 16.

The same target also runs `graphics/arcturus/validation/texture_test.cpp`.
`xr_packed_rows_gpu_values_and_views` sweeps all 1,024 component codes in
each public XR format, checks linear and extended sRGB views, row padding,
regions and overflow. The render test `xr_2d_clear_preserves_extended_components_in_public_byte_order`
uses the packet decoder for the four clears. On A650 use `metal_xr=SystemCheck`
to try the one-level 2D storage path. No IOSurface or display format changes.

The A650 Mesa target runs five `xr_round_` tests in
`graphics/arcturus/validation/{compiler,render}_test.cpp`. The render test
checks clear values in the GPU plane before packing. The compiler tests
compare AIR variants, check coherent reads by colour slot and sample, and
reject unsupported factors. The packet decoder covers compute and drawing
in both GMEM and sysmem, including ordinary and XR attachments in the same
pass. The 2x and 4x cases expect one extra draw per XR resolve and check
that ordinary resolves still run.

`metal_xr_round=SystemCheck` includes `metal_xr` and enables per-store rounding
only for that process. Without the option all A650 clients get both. On hardware, use `metal.xr.round` to check
per-encoder results and `metal.xr.mrt.resolve` to check mixed targets with
a changing blend colour at 1x, 2x and 4x. The latter reads the result on
the GPU before checking packed bytes. CPU packing can hide a missing round
after averaging, and the host decoder does not execute ir3.

### A650 binary archives

Run `graphics/arcturus/validation/archive_test.cpp` through
`make -C graphics/arcturus -j1 ARCTURUS_CHIP=650 MESA=1 test` with the Mesa host
compiler and the engine's kernel fixtures. On Linux, install the development
files for libcrypto and pkg-config for the file tests. Without libcrypto the
host checks that saving unsigned files fails. The phone uses CommonCrypto.

The test adds render and compute functions and evicts both disk and memory
caches. Reopening must link without a seed or a compiler request. An empty
archive must miss even with warm caches. It checks the signed header, key
permissions, duplicate entries, bounds, tampering and compiler generation.
Version 2 carries a kernel or both stages for each entry, up to 4096 entries
and 16 MiB including the HMAC. On first save the client needs its own writable
Library directory in HOME to keep a 0600 key outside the shader cache. Losing
that key invalidates the files. Never package or export the key.

`metal_archive=NAME` selects one process, `metal_archive=1` every one. Run the separate System Check
cases `metal.binary.archive` and `metal.binary.archive.payload` with
`metal_archive=SystemCheck` to check strict misses, ordinary fallback, a hit
in the second archive, GPU readback and file refusal. These are Arcturus
files for the same private user directory, compiler generation and
device. Linked functions, patch pipelines, standalone functions and tile
pipelines are outside the trial. No GPU family selector changes.

### A650 private seed replay

In graphics/arcturus, set MESA_HOST to the matching host Mesa tree (with
build/build.ninja) and SEED_IOS_CXX to the iOS clang++ command including
-arch arm64e and the SDK. Use a fresh private directory outside the checkout.
The size probe emits target assembly only. Run one build at a time.

    python3 -IB tools/build-seed-host.py . test-only "$private/test"
    python3 -IB tools/seed_replay_test.py "$private/test/seed-host" out/host/kernels

The same fixture test checks private seed publication. It rejects a wrong
target generation, changed bytes, a foreign file, another build or engine,
and damage after publication. For a local A650 image run from this checkout
with the same build environment as above. Use a private directory (0700)
outside Git containing only local inputs and outputs. The capture files
are raw.bin and run.clean.log (0600). Use a new destination per build.

    python3 -IB tools/seed-image.py "$sha" "$private" --builds "$engine_builds" --generation "$target_gen" --root "$system" --libraries "$catalog"
    python3 -IB tools/seed-image.py "$sha" "$private" --builds "$engine_builds" --generation "$target_gen" --check

For a paired RAM boot measurement with A650, use metal_phases=counts on
both boots. Save cache generation, preload and seed-stat lines. Compare
cold count and accumulated time per process, then elapsed time from
device setup to the first completed draw. Ignore incomplete logs, invalid
snapshots and restarted clients. The host tests include the option and
status parser in fp32_probe_test.cpp and completions in c_api_test.cpp.

The binary must be at $engine_builds/$sha/ArcturusEngine. The new worker
uses the Git source at that revision with --device-order --apple3 1
--icb-gpu 1. When the capture belongs to another revision, explicitly
supply --from-engine "$capture_sha" at build time. Recovery uses that
revision's keys. An unresolvable input stays out. A generation mismatch
stops publication. Nothing here proves which stages a later device run
will request.

A program is admitted on two findings. The capture's own compiler, built
on this PC, makes the phone's record of it again, every byte: then the PC
compiles this request as the phone does. And the target's compiler comes
to the same bytes twice, the second time with other garbage in memory
nobody initialised, blocks elsewhere and the equal elements of every sort
in the other order (`seed-host --disturb 1`): then the result does not
hang on the machine. That the new record differs from the phone's old one
is no reason to leave it out. The reasons, counted in the output and in
manifest.json (`left_out`):

* `unproved`: the capture's compiler makes something else of the request
  here. The recipe lacks an input, or this PC does not compile as the phone.
* `unsteady`: the target's compiler did not come to the same bytes twice.
* `compile_failed`, and `unreadable`: a record the engine itself refuses.
* `missing_source`: no library and no private module holds the bitcode.

`--leave N` lets at most N programs out for the first three, 0 by
default. `admitted` counts the rest: `identical`, or `changed:` with the
parts of the record the newer compiler makes otherwise, `layout` for a
record with fields the tool was not told of. `changed` names those
programs: they rest on this PC's compiler alone, so doubt them first
when a picture is wrong. --strict is the older gate, which admits only
a record equal to the phone's, fields of --inserted aside.

The order in which a C compiler evaluates arguments decides the order of
instructions, and GCC's is not the phone's. --device-order builds the
passes known to care with Clang. Another pass could begin to matter when
the front end emits something new. `--second-mesa DIR` has the second
compile done on a Mesa built by Clang throughout, for which set
CC=clang-19 CXX=clang++-19 and an XNUDEPS of its own, then run
tools/mk-mesa-host.sh. build-seed-host.py refuses a Mesa whose patches
are not those of the engine's revision.

Read-only buffers through the texture cache are a setting with a
generation of its own (`metal_isam_ssbo`, on by default). Pass
`--isam-ssbo` for a target with the setting on. For the capture
seed-image.py finds the setting from the generation in its log. With
seed-capture.py and seed-replay.py give `--isam-ssbo 1` after
`--host WORKER` yourself.

For a private RAM test only, pass the verified image-$sha/share/arcturus-engine-cache
directory as ARCTURUS_CACHE_SEED. Keep manifest.json outside the seed. Do
not distribute the cache or include the private capture in a build log.

The fixture inputs are chain_fs.bc, thread_grid.bc and isam_read.bc from
the existing host test build. The last one compiles otherwise with the
read-only buffer setting, which stands for a newer compiler in the test. The test captures plain, folded, mask-only and compute
requests. It checks a private sidecar, masked bytes, the original filename
and every byte on replay. Changing the library or a descriptor while leaving
the instruction stream intact must prevent admission.

To replay the arm64e build using a GCC-built Mesa 25.0.7 on Linux, add
`--device-order` to build-seed-host.py. This requires clang-19 and clang++-19.
It builds AIR and the engine plus three order-sensitive Mesa passes from
the matching host sources, retaining the host ABI. Objects stay private and
the shared Mesa build is unchanged. The generation is only an input check.
On its own seed-replay.py admits only a byte match to the device
reference, seed-image.py what the gate above admits. In a private
capture, `incomplete` counts failed tagged captures, `untagged` counts
requests without an owner marker and `missing_raw` counts requests missing
at least one raw module. Recover may still find those in local libraries.
Use `recover --embedded-air` to search those libraries for bounded,
padded LLVM wrappers omitted by the named index. The option requires
the same reference keys and does not allow unverified cache entries.

For a real build replace test-only with the matching target engine, built
from exactly the source checkout given as argument one. The embedded stamp
selects the namespace, it cannot attest to the provenance of the checkout or
its Mesa archives. A650 normal split-locals builds only. No probe flags.

For the A650 defaults since the Apple3 and GPU ICB trials, append
`--apple3 1 --icb-gpu 1` to the build command. Without the flags a build
retains the older profile. `seed-host --apple3 0 --icb-gpu 1 info` overrides
the two settings for one command. The same overrides can follow
`--host WORKER` in capture, recover and replay. Capture checks the selected
worker against the phone's generation before extracting. Recovery indexes
embedded MTLB images as well as standalone libraries. Add the IPSW-relative
paths of the corresponding `.pipelinelib/functions` files to the library
list where available. A missing source or a difference in any byte of the
output excludes the entry from the verified seed.

* Cold diagnostic only, metal_recipe=NAME or metal_recipe=1. Capture the
  cache root with to_bench (includes the UID directories one level down)
  and retain the engine's R1 marker, chip, generation and to_bench totals.
  Use python3 -IB tools/seed-capture.py OUT.bin RUN.log NEW_PRIVATE_DIR
  [--generation 8HEX] to import one 64 MiB or smaller cold run. It checks
  transfer length, duplicate names, generation, cache headers and R1 rows.
  A partial directory (missing requests or unrelated records) gives exit
  3. Unpaired requests, conflicts or bad framing fail before publishing.
  Exit 0 confirms matching records, not compiler output equality. Use
  bench-out.py --seed-generation separately for a cache without requests.
  Test with python3 -B workbench/darwin_tools_test.py ShaderSeed from the
  repository root, including missing records at an exact record boundary.
  Keep the .req files private. They contain function constants and selected
  control bytes. Full unmasked uniforms are omitted. Never publish the
  reference, a sidecar or a generated cache. Review any recipe before sharing.
* For a private RAM-only run of the local system renderer, keep metal_recipe=1,
  out_mb=64 and explicitly select e.g. metal_recipe_air=backboardd,SpringBoard.
  The small client allowlist is in runtime/fp32_probe.h. No wildcard or storage
  option is accepted. No extra files by default. The process must report
  metal-recipe: private A1 inputs. This mode keeps raw AIR, including linked
  modules, beside R1 requests and adds a cold writer tag per key. The bounds
  per process are 2 MiB per module, 12 MiB total and 4096 extra records.
  All captures, manifests and raw bytes stay in a private development
  directory (0700) off-tree. Do not share, log, publish or seed these files.
  Use --private-air on seed-capture.py and on both seed-replay.py steps,
  always with the same private reference. Only a missing IPSW span may use
  this source. Verify the whole output. Exit 3 includes an incomplete tagged
  request. seed_replay_test.py also tests deduplication, owner tags, corrupt
  inputs, explicit opt-in, and replay without the synthetic metallibs.
* seed-replay.py recover needs --host, --root (the unpacked IPSW),
  --libraries (relative metallib names, one per line), --recipe (new file)
  and --reference (directory of records). Without a sidecar only provable
  default requests are recovered. Missing input is counted, not guessed.
* seed-replay.py replay uses --host, --root, --recipe, --reference and
  --out (new). It rechecks the library and module digests and runs a fresh
  compiler per entry. Only files identical to the reference are written,
  under the current compiler's keys. --report writes a private verdict per
  key. --candidates instead of --reference is an unverified experiment.
  Exit 3 means partial recovery, a difference or unverified output. A
  successful replay of a partial recipe does not imply a complete harvest.

The A650 Mesa test fetch_blend_and_xr_choose_the_right_fragment_in_one_queue
uses tools/kernels/tri_over83_fs.ll with reassociation explicitly allowed.
With the fetch trial and per-write XR rounding active together it alternates
BGRA8, XR and RGBA8 in one queue, in sysmem and in GMEM. Check the recorded
pass after releasing the pipeline. Only the ordinary target can select the
fixed-blend companion. The XR blend must still read its destination. The
packet test checks selection and lifetime, not hardware rounding accuracy.

The A650 msaa_test.cpp and render_test.cpp depth cases cover memoryless
source actions, late resolves, odd-sized destination levels and rejection
before narrowing. They check the R2D base and pitch for both D32 formats,
the bytes on either side and D32 Min and Max encoding under metal_apple3.
The host does not execute the reduction shader.

### Timing a gesture tour

With an unmarked foreground tour such as RC_JOBS=darwin/userland/rc.jobs.fps,
set ACTION_MARKS=1 while building the private image. To annotate a staged job
list instead, use the following command on a fresh output path and stage the
result as etc/rc.jobs before packing the image.

    python3 -IB darwin/tools/mark_actions.py rc.jobs rc.jobs.marked

Each rwtouch action gains an fb-mark pair using mach_absolute_time in
microseconds. The end includes the original wait after the action. Names
identify the requested gesture, so confirm the screen or the application's
open acknowledgement too. A foreground to_bench export is bracketed by two
short marker jobs. A long touch command is split between actions when the
markers would exceed the runner's 63 words. RC_JOBS with its own marks, such
as rc.jobs.cadence, needs no annotation. No touches are added by the tool.

Test the transformation without a device with
python3 -IB workbench/darwin_tools_test.py ActionMarks.


### Switching between applications

Set `RC_JOBS=darwin/userland/rc.jobs.switch ACTION_MARKS=0` on a private test
image with the four named applications and a prompt-free launcher after
unlock. The tour already marks a home-screen round trip and two runs of the
same thirteen actions. Reopen the four apps in order before each run.
Use the normal GPU governor and `fb_cadence=1` and retain `fb-mark:`,
`fb-cad:` and `rwtouch:` in the log. Check the launches and actual transitions
before interpreting the timings. A skipped sample means the requested
path could not be delivered on time.

`rwtouch path 0.25,0.99@0 0.45,0.72@200 0.9,0.93@450` sends one continuous
contact sampled at 120 Hz. Each point gives screen fractions and elapsed
milliseconds from touchdown. Repeat a position to hold it. The last point
is the release. Test with `cc -std=c11 -Wall -Wextra -Werror -O2
workbench/rwtouch_test.c -o /tmp/rwtouch-test && /tmp/rwtouch-test` and
`python3 -IB workbench/darwin_tools_test.py ActionMarks`.


### A650 compositor scroll layout

The A650 host suite runs three `scroll_bins_` cases in
`graphics/arcturus/validation/fp32_probe_test.cpp` and
`graphics/arcturus/validation/render_test.cpp`. They cover the named
compositor switch, layout vetoes, mixed draw types, private feedback
pitches, binning on and off, and a byte comparison of the full BGRA
surface including row padding. The row model checks tiling and overlap.
Only a device can measure the resulting GPU cost.

### A650 pass clocks and short passes

The `pass_clock_` and `pass_trim_` cases in `graphics/arcturus/validation/render_test.cpp`
check stream identity at boundaries, conditional bodies, recorded clock spans,
the colour dependency and vetoes for trimming depth events. Run the reference
checks in `graphics/arcturus/runtime/validation/arc-fetch` with
`cc -std=c11 -Wall -Wextra -Werror -O2 test_glass.c -lm -o /tmp/test-glass && /tmp/test-glass`.
`test_glass.c` checks the expected order and pixel values. Device timings
require `ArcFetch --fill fixed` from `fixed.h`. The `rc.fill-fixed` job runs
the same targets twice with different rendering routes.

### A650 glass specialisation

Run `glass_probe_` in the A650 host suite
and build `graphics/arcturus/runtime/validation/arc-fetch/test_glass.c` with C11 and
`-lm`. The host oracle checks both keys, changing tail bytes and
identical corruption in both arms. Use `ArcFetch --glass-check` with
the matching plug-in for actual device pixels. Require 5/5 including
four specialised draws and a mutable-buffer rejection.

### A650 auxiliary attachment split

The device companion in `graphics/arcturus/runtime/validation/arc-fetch/split_check.h`
runs as `ArcFetch --split-check`. Require ten passes including the
late-use vetoes. Rebuild both ArcFetch and the plug-in. See the ArcFetch
README for the expected tile counts.

Run `gmem_auxiliary_` in the A650 host suite. After a frame touching
only c0, the next one writes c1 three times and fetches it. Check every
c0 byte and the recorded read and write counts, including a late first
write and dual recording. A separate c2 miss must preserve c1 across
the internal store and reload for a read-modify-write.

Run `gmem_split_` in the A650 host suite. The cases in
`graphics/arcturus/validation/render_test.cpp` compare tiled output
against a linear row model for a full prefix, offset scissors and a
late auxiliary fetch, with binning on and off. They also check the
transfer counts, trimmed outputs, layout vetoes, cut history and frame
map. `graphics/arcturus/validation/fp32_probe_test.cpp` checks the
process selector and conflicts with other layout trials.

### A650 full-cover loads

Run the `cover_` tests in `graphics/arcturus/validation/render_test.cpp`
in the A650 host suite. The `cover_load_` cases compare visible BGRA
bytes with and without load removal on the fake GPU, check conditional
packet lengths word by word, and exercise two targets, narrowed layouts,
late geometry, appending a stream, MSAA and resolves. The fake shades
scissored rows. Use the device pixel checks for hardware rasterization.

### A650 pass trace replay

Run the synthetic tests and preview a single experimental policy from the
repository root. Keep captures outside the checkout.

    python3 -IB graphics/arcturus/tools/pass_preview_test.py
    python3 -IB graphics/arcturus/tools/pass-preview.py --detail --action return --require single "$private/run.log"

The reader also accepts historical diagnostic records for retired trials.
Each input is one final log with its optional adjacent .live file. Only
complete, non-conflicting frP tables count. Unobserved per-draw checks
remain unknown. Times are ceilings assuming free passes, never additive
across switches. Use --json for pass IDs. Exit 1 means zero candidates
for --require, 2 bad data,
3 missing coverage. A candidate is no guarantee of a change or a win.

### Glass button passes on A650

The `merge_swm_aux` case in `graphics/arcturus/validation/render_test.cpp`
uses the two recorded sequences of twenty masks and rejects auxiliary writes,
clears and multi-draw producers. `merge_surface_cpu_span` checks actual CPU
extent, overlap and the independent page proof. `merge_page_generations` and
`merge_page_budget` check proof reuse, failed comparisons and recycled handles.
Run the A650 host suite with Mesa enabled. The device pixel check for the
named rename trial includes the unused auxiliary attachment.
