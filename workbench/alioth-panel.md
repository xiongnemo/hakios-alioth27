# K11A panel fault tests

[`alioth_panel_test.c`](alioth_panel_test.c) runs the [panel helpers](../drivers/board/alioth_panel.h)
on the host. The clock, command database, RPMh, DSI, counters and elapsed time come from a model.
No device is connected. A successful run checks driver decisions under these inputs. It cannot
verify a physical clock rate, panel identity, visible image, power or thermal behaviour.

## Optional multimedia bandwidth trial

On alioth with `fb_bw=1`, the 120 Hz path asks for MM0 and MM1 after
verifying the 60 Hz and 300 MHz baseline, before the MMCX request.
The default is off. No survey or standalone meter run sends the request.
The SM8250 bus topology places MDP0/1 on MM1 and the shared high-frequency
outlet on MM0. This experiment leaves the existing DDR votes alone.

The driver logs each BCM address, unit, width and VCD. Both 14-bit fields
are 16383. ACTIVE1 sends one request in VCD order, committing only
the last command of each domain. An acknowledged vote remains through
panel rollback and loader exit until reset. The previous APPS vote is
unknown. Elevated power and temperature can persist after returning to
60 Hz. The model verifies the commands and their lifetime only.

If a resource is absent, aliased or lacks bandwidth data, the driver
sends nothing and stays at 60 Hz. A timeout leaves the vote unknown,
with ACTIVE1 isolated and no mode change or retry. Both commands must
complete before freeing the slot for MMCX. ACTIVE0 remains with DDR.
The tests drop each of the 18 writes, inject a late reply, invalid IRQ,
stale completion and partial response. The log distinguishes a timeout
case from acknowledgment. The tests also check the disabled option,
shared and separate VCDs, repeated calls and failure after acknowledgment.

## Running the tests

The regression checks run in `workbench/run.sh`. To run this test alone, from the repository root
in Bash, use the following commands. Leave assertions enabled.

```sh
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
tools/kernel-view.sh "$out/kernel"
cc -std=gnu11 -O2 -pthread -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unknown-pragmas \
   -Iworkbench -Iworkbench/fakekernel -I"$out/kernel/bsd/dev" -I"$out/kernel/bsd" \
   workbench/fakekernel/fakekernel.c workbench/alioth_panel_test.c -o "$out/panel"
"$out/panel"
"$out/panel" --audit-strobe
```

The regular run includes both lost clock updates. The last invocation selects just this
audit. It returns 0 if both faults are detected, 1 for a missed fault and 2 for bad arguments.

## What must happen on failure

| Phase | Fault | Expected behaviour |
| --- | --- | --- |
| Preflight | Invalid layout, no flip buffers, backlight access, mapping failure, unexpected firmware, busy FIFO or frozen 60 Hz baseline | No writes. A read-only survey also ends before voting. |
| Counter preflight | Absent pages, busy debug output, busy counter, held lock, bad or stale count | Refuse timing before any MMCX vote. Mode 1 never programs the counter. |
| MMCX | Another slot becomes busy after IRQ masking | Restore the mask, leave the other IRQ alone and stop. |
| MMCX | Drop each of the 15 writes in turn, including the trigger, cleanup and interrupt unmask | Stop with the slot quarantined. Do not retry the vote or start changing timing. A failure after the grant leaves the shared vote held. |
| After the vote | A new flush is armed on the boot frame | Refuse the changed frame without sending a packet. |
| MDP clock | Configuration ignored, update stuck or lost, clock absent, wrong rate or meter write lost | No fast packet. Request 300 MHz again if safe. Keep restoration pending until measured. |
| DSI setup and transfer | Length write ignored, missing completion, display clock lost, DMA busy or foreign error IRQ | Do not consume a foreign event. If the FIFO is safe, attempt both vendor closing commands after a failed vendor command. Otherwise leave recovery pending. |
| Fast timing | Tear setting ignored, transfer count too low, nonzero TE count disagrees or write pointer freezes | Reject the fast mode and attempt the full 60 Hz sequence. |
| Restore | Packet failure, tear setting ignored, no 60 Hz transfers, lost PLL, ignored clock configuration or stuck update | Keep restoration pending. Do not request the slower clock before confirming 60 Hz transfers. A retry after confirmation only finishes the clock. |

The packet matrix covers seven packet positions in each direction and four faults at every position.
It checks payload order, attempted and completed counts, closing commands, restored FIFO state
and the absence of new RPMh access, mappings or sleeps in the exit helper.

The counter tests drop each of 63 individual writes across three measurements. The model checks
the debug gates, selectors, dividers, XO branch, counter control and unrelated fields after cleanup.
A successful restore retains the shared MMCX vote and makes another restore a no-op.
The simulated retry clears one injected fault and explicitly calls the helper again. The kernel's final quiesce calls it once.

## Measuring the firmware clock at 60 Hz

Use `alioth_scan_probe=1 alioth_panel=2` together for the P0 check. It leaves page flips
and scan tracking off for this run. After the existing 60 Hz scan passes, it checks
the firmware plane, panel timing and PLL, then measures the active MDP branch once
with two counter windows. It writes only the temporary DISPCC and GCC debug route,
the XO/4 gate and the counter control. It never maps the DSI FIFO, RPMh or command
database and sends no panel command. Mode 1 with the scan probe remains read-only.
Mode 2 alone does not start the meter.

Look for `alioth-panel: P0 verified DISPCC 0x11 GCC 0x56 MDP Hz short N full N`.
These are the selectors read back after enabling the route. Both rates must be between
294 and 306 MHz. The MDP and LUT clocks have the same parent, so frequency alone cannot
distinguish those branches. The check also verifies restoration of the debug controls
and rechecks the firmware state. A stage name in place of `verified` identifies a failed
check. Missing output gives no evidence of a valid rate.

The loader records `alioth-panel: exit P0 verified 1` with the stored selectors and rates.
This repeats the result without touching the counter again. A zero means verification failed.

## Reading a timing run log

The driver records `alioth-panel: <stage>, vote N quarantine N packets N pending restore N` at startup.
The packet count includes completed rollback packets. A verified switch has seven completed packets
and a pending restore. A failed switch can also have a pending restore. Check the stage and the
before/after transfer and period samples together. That startup line cannot establish how the final
return to the loader went. The startup line `alioth-panel: MDP Hz before N fast N rollback N`
gives the longer window's reading for each measurement reached so far. A zero means no complete
pair. A nonzero reading alone cannot establish success. Use the stage and pending state too.
The exit helper counts transfers in a shorter window, without a second pointer-period
or TE cross-check. After quiesce it records `alioth-panel: exit active N needed N pending N`
in the loader log, followed by the vote, quarantine, transfer count, elapsed microseconds
and measured MDP rate. For a successful fast run and verified 60 Hz return, expect
`active 1 needed 1 pending 0` with a restored rate near 300 MHz. A pending value of 1
means that the return remains unverified. A needed value of 0 means there was no outstanding
restore request when the loader started quiescing the panel.

## Audit of dropped clock updates

A dropped UPDATE can leave the intended CFG readable and the busy flag clear. The model
derives the hardware count from a separate divider latched only on completion. Neither the
shadow nor a sampled busy pulse decides success.

```text
alioth_panel_test: lost fast clock strobe, acknowledged=0 applied=300 MHz
alioth_panel_test: lost return strobe, restore=0 pending=1 applied=400 MHz
```

The active timing path now measures the MDP branch at baseline, before issuing the fast panel
commands, and after requesting the original rate. At exit it makes a single try for the shared
GPU measurement lock, after requesting 300 MHz. Contention leaves the return unconfirmed.
The counter waits use bounded spins. The exit record goes directly to the loader with
interrupts disabled. No DDR vote or MMCX release is added.

### SM8250 clock sources

The references below are from Xiaomi's alioth-r-oss kernel.

- [MDP branch](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/alioth-r-oss/drivers/clk/qcom/dispcc-kona.c#L1163-L1195)
  at DISPCC +0x200c. The [MDP root](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/alioth-r-oss/drivers/clk/qcom/dispcc-kona.c#L659-L687)
  lists 300 MHz. The 400 MHz trial uses the K40 port's 600 MHz PLL1 divided by 1.5.
  Xiaomi's table does not list that trial rate.
- [DISPCC mux](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/alioth-r-oss/drivers/clk/qcom/debugcc-kona.c#L312-L342)
  selects 0x11 for MDP. The [GCC input](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/alioth-r-oss/drivers/clk/qcom/debugcc-kona.c#L497-L499)
  selects 0x56. The DISPCC stage divides by four. The [GCC stage](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/alioth-r-oss/drivers/clk/qcom/debugcc-kona.c#L648-L658)
  divides by two.
- [XO/4 counting and conversion](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/alioth-r-oss/drivers/clk/qcom/clk-debug.c#L21-L108)
  supply a 4.8 MHz reference. For bounded loader return, the trial uses 0x800 and 0x1000 ticks
  (about 0.43 and 0.85 ms), shorter than Xiaomi's debugfs measurements.
  Both estimates must be within 2% of the target. Real-device precision is unverified.
