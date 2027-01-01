# Alioth camera preflight

The two scripts in this directory run on the host. They add no boot argument,
board feature or kernel code. Keep the phone's DTB and converted module files
outside the source tree. For an offline check with Python 3 and `fdtget` from
device-tree-compiler, run from the repository root

```sh
python3 -B components/camera/tools/test_alioth_camera.py
python3 -B components/camera/tools/alioth_camera.py --dtb "$DTB" --tables "$TABLES"
```

Use the **fitted Android DTB**, including its overlays. The table directory is
the one with the four local `camera-*.tab` files produced by the 16.5 alioth
converter. The reference for chip names, addresses, wiring and operation is
`hakios.camera.c` in the earlier [alioth port](https://github.com/xiongnemo/hakios-alioth/tree/alioth/devices/redmi-k40).
The UMI diagnostic in that tree belongs to a different phone.

## Fitted modules

Here the index is Android's sensor cell. The 16.5 port lists the same sensors
in cell order 3, 0, 1, 2. The I2C addresses below are seven-bit. The DT
identifies the slots and rails. Module identity comes from the 16.5 port and
is checked against each table header.

| Cell | Lens | Chip | CCI.master and SDA/SCL | Slave | ID register, expected | Reset | MCLK, GPIO | CSI PHY, D-PHY lanes |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 0 | Primary wide | IMX582 | 0.0 101/102 | 0x10 | 0x16, 0x0582 | 93 | 0, 94 | 1, 4 |
| 1 | Front | S5K3T2 | 1.1 107/108 | 0x10 | 0, 0x3142 | 109 | 3, 97 | 4, 4 |
| 2 | Ultra-wide | IMX355 | 1.0 105/106 | 0x1a | 0x16, 0x0355 | 78 | 2, 96 | 2, 4 |
| 3 | Macro | S5K5E9 | 0.1 103/104 | 0x2d | 0, 0x559b | 92 | 1, 95 | 0, 2 |

The rear module sometimes called telemacro is the macro slot. The tree
references actuator nodes on slots 0 and 3 with a shared `ldoc7` supply.
Only the primary has a verified DW9800 lens path in the earlier port.
No actuator operation is part of the power check.

## Checks and limits

* Resolve the supplies by phandle in each tree. Compare both ends of each
  sensor voltage request and the regulator limits. The PM8008 is on SE16,
  GPIO 48/49, with reset on TLMM 77. The L6 and L7 nodes have misleading
  unit addresses in the fitted tree. Their actual register offsets are
  0x4500 and 0x4600.
* Check each RWCTAB02 header, lane wiring and exact power-up and power-down
  order, values, reserved fields and waits. The primary has an extra
  CUSTOM1 rail. The ultra-wide stops its clock before asserting reset.
  The front and macro stop the clock last. The reader stops at the end
  of the power-down block. It cannot validate mode settings, register
  writes, streaming or the rest of the container.
* Exercise the one-owner model separately in the synthetic tests. The
  sensors and EEPROMs share VIO (`ldoc5`). Macro VDIG (`ldoc2`, 1.2 V) is
  also panel DVDD. Preserve an acknowledged vote on that rail even after
  a later fault. Leave all pre-existing rails alone.
* **Even reading CAMCC with its bus gated can cause an external abort.**
  The model rejects access unless the GCC camera AHB and XO branch
  readbacks (offsets 0xb008 and 0xb040) both show enable and no CLK_OFF.
  It refuses an in-use MCLK. Model inputs are synthetic. There is no
  evidence here of clock, regulator or sensor state under the new kernel.

Before live integration the existing camera driver needs a Kona clock
layout, a TLMM PMIC reset path, support for the four sensor identities,
CUSTOM1 and RPMh supply ownership. Leave the existing camera feature
disabled with this profile.

## Optional GCC observation on alioth

The regular kernel calls the camera entry point at boot. On alioth that
entry now returns before the SM7325 driver. The read-only option is
`cam=0 alioth_cam_gcc=1` (`cam=0` is optional). Both arguments
refer to kernel boot options. Leave `cam_fake` absent. A build without
the camera entry point skips this observation entirely.

A successful observation has one line containing `camera: alioth GCC ahb=`,
`xo=`, `both_enabled_and_running=` and `CAMCC untouched`. The two raw values
come from one temporary read-only page mapping of GCC. The summary is
one only when both bit 0 values are set and both bit 31 values are clear.
Zero is a valid observation. Neither value authorises a CAMCC access.
A refusal, mapping failure or missing line provides no clock evidence.
This path does not request power, configure a pin, map CAMCC or create
a camera thread. The host scenario `camera_wiring_test alioth_gates`
checks the actual entry point and both MMIO addresses.

## Optional bus check before identifying a sensor

The earlier observation on alioth found both branches disabled, with
only CLK_OFF set. A separate, synchronous trial follows the order in
the 16.5 K40 driver's gcc_camera_bus and gcc_camera_bus_back functions.
It requires the exact pair `cam=0 alioth_cam_bus=1`. Omit the GCC
observation option and leave the generic camera feature off on this
board. The regular build still needs the camera entry point.

The trial only accepts two idle readings of 0x80000000, one per branch.
It requests AHB before XO, checks for both clocks running, releases its
requests in reverse order even after a timeout, then checks for the
original idle state. Each check polls at most ten times at 10 us
intervals. The camera bus check never maps CAMCC and has no GPIO,
regulator, sensor or streaming operations.

The only successful result is
`camera: alioth bus running=1 restored=1 CAMCC untouched`.
Treat a missing result or any zero as a failed trial. Stop if restoration
is unconfirmed. Even success establishes neither a powered camera
domain nor a sensor identity. The host scenario
`camera_wiring_test alioth_bus` exercises the driver with simulated
gate ownership, dropped writes and a clock that never starts.

## Primary ID model on the host

Run `camera_driver_test alioth_imx582` under the workbench. This scenario
uses synthetic power observations and an in-memory module prefix. There
is no kernel entry point for the model. No sensor tables, camera modules
or phone are needed.

The checks follow the K40 16.5 driver's `sensors[]`, `power_step`,
`healthy` and `read_chip_id`. Cell 0 needs the following sequence.

1. Hold the sole camera lease and verify the idle pins. The PM8008
   control bus uses the south tile, its reset and CCI0.0 use north.
   Require an enabled PM8008, then hold the sensor in reset for 1 ms.
2. Enable PM8008 L7 at 2900 mV, L6 at 1800 mV and L2 at 1100 mV,
   followed by PM8150A L5 at 1800 mV. Wait 1 ms. L2 here belongs
   to PM8008, never the display's supply. The shared L5 vote needs
   its own owner and acknowledgement.
3. With both GCC clocks verified, power the Titan top domain, start
   MCLK0 at 19.2 MHz and wait 1 ms. Release reset, wait 2 ms and
   check the three PM8008 outputs for ready and no overcurrent.
4. On the model only, the existing driver sends the two address bytes
   00 16 to slave 0x10 and reads 05 82 after a repeated start. An
   unanswered address gets at most 20 attempts, 2 ms apart. A different
   answer fails immediately. The model catches any payload write and
   checks restoration of both pins.
5. The power-down block must specify reset low for 2 ms, MCLK off and
   then the four supplies in reverse order. Release only acquired
   votes, preserve prior owners, and verify restoration even on error.

A successful run validates the prefix, guards and simulated transfer
only. Live use still needs exclusive ownership of both buses, a TLMM
reset implementation for PM8008, verified voltage and clock handling,
and rollback including partially acknowledged requests. The generic
I2C helper overwrites high TLMM bits. This model refuses those and pins
already configured as outputs. It does not model brownouts, actuator
power, mode register tables or streaming.

## One of the other sensors, for a trial

`alioth_cam=1` works on the primary sensor. `cam_lens=N` names another by
its cell above, 1 front, 2 ultra-wide, 3 macro, for three stages.

| Arguments | What is done |
| --- | --- |
| `alioth_cam=1 cam=1 cam_lens=N` | power up, read the ID, power down |
| `alioth_cam=1 cam=2 cam_lens=N` | also the initialisation and the picture's own table, no stream |
| `alioth_cam=1 cam=4 alioth_cam_nom=1 cam_lens=N cam_bars=1` | also eight frames of the sensor's own colour bars |

`cam_bars=1` works with `cam=4` alone and for `cam_lens=0` too: the primary
sensor's bars are the ones already seen on this phone, a check of the check.
`cam=3` and `cam=5` refuse another lens. Without either word nothing of the
primary sensor's start, stream or stop differs (`camera_lens_test main_*`).

The rows of `drivers/board/alioth_camera_parts.h` decide what is written.
The board's row must equal the module's, and the module's file has to match
its row before any register is touched, for `cam=1` as well. The file's own
power-down order is kept on every way out. The sizes are 2592x1940, 3280x2464
and 2592x1944 at about 30 frames a second.

Two things differ from the primary. VDIG of the ultra-wide and the macro
sensor is a rail of RPMh's. The macro one's, `ldoc2`, is asked for at 1.2 V,
the panel's own request, because its sensor held the bus down on 16.5 when
it was not. It is never withdrawn. A module with another macro sensor fails
the ID check, and so does a file that was made for another module.

The last of the eight frames is read where the write master left it, seven
pairs of lines and no copy. The line with `trial:` and `ok=1` needs eight whole
frames, no ECC or CRC error and, with `cam_bars=1`, all eight bars in their turn
with their edges at the same place from top to bottom. The session's line with
`restored=1 quarantine=0` says that everything else is as it was found.
