# K11A panel fault tests

[`alioth_panel_test.c`](alioth_panel_test.c) runs the [panel helpers](../drivers/board/alioth_panel.h)
on the host. The clock, command database, RPMh, DSI, counters and elapsed time come from a model.
No device is connected. A successful run checks driver decisions under these inputs. It cannot
verify a physical clock rate, panel identity, visible image, power or thermal behaviour.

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

The last invocation runs a separate fault audit. Its exit status is 1 if the driver reports success
with a different clock applied in the model, 0 if the fault is detected or the clock is correct.
A bad command line returns 2. Keep the two results separate.

## What must happen on failure

| Phase | Fault | Expected behaviour |
| --- | --- | --- |
| Preflight | Invalid layout, no flip buffers, backlight access, mapping failure, unexpected firmware, busy FIFO or frozen 60 Hz baseline | No writes. A read-only survey also ends before voting. |
| MMCX | Another slot becomes busy after IRQ masking | Restore the mask, leave the other IRQ alone and stop. |
| MMCX | Drop each of the 15 writes in turn, including the trigger, cleanup and interrupt unmask | Stop with the slot quarantined. Do not retry the vote or start changing timing. A failure after the grant leaves the shared vote held. |
| After the vote | A new flush is armed on the boot frame | Refuse the changed frame without sending a packet. |
| MDP clock | Configuration write ignored or update stuck busy | No fast packet. If an update stays busy, keep restoration pending. |
| DSI setup and transfer | Length write ignored, missing completion, display clock lost, DMA busy or foreign error IRQ | Do not consume a foreign event. If the FIFO is safe, attempt both vendor closing commands after a failed vendor command. Otherwise leave recovery pending. |
| Fast timing | Tear setting ignored, transfer count too low, nonzero TE count disagrees or write pointer freezes | Reject the fast mode and attempt the full 60 Hz sequence. |
| Restore | Packet failure, tear setting ignored, no 60 Hz transfers, lost PLL, ignored clock configuration or stuck update | Keep restoration pending. Do not request the slower clock before confirming 60 Hz transfers. A retry after confirmation only finishes the clock. |

The packet matrix covers seven packet positions in each direction and four faults at every position.
It checks payload order, attempted and completed counts, closing commands, restored FIFO state
and the absence of new RPMh access, mappings or sleeps in the exit helper. A successful restore
retains the shared MMCX vote and makes another restore a no-op. The simulated retry clears one
injected fault and explicitly calls the helper again. The kernel's final quiesce calls it once.

## Reading a log

The driver records `alioth-panel: <stage>, vote N quarantine N packets N pending restore N` at startup.
The packet count includes completed rollback packets. A verified switch has seven completed packets
and a pending restore. A failed switch can also have a pending restore. Check the stage and the
before/after transfer and period samples together. That startup line cannot establish how the final
return to the loader went. The exit helper counts transfers in a shorter window, without a second
pointer-period or TE cross-check.

## Audit of dropped clock updates

The model can accept an MDP configuration write but drop only the update request. The shadow
configuration then reads as requested and the busy bit stays clear. An independent model variable
changes only when an update completes. The audit checks the fast clock helper separately and
then the full return from a clean simulated switch. The current helpers report success in both cases
even though the model retains the previous clock.

```text
alioth_panel_test: lost fast clock strobe, acknowledged=1 applied=300 MHz
alioth_panel_test: lost return strobe, restore=1 pending=0 applied=400 MHz
```

Here `acknowledged` is the helper's return value. No claim is made that this bus fault occurs on
hardware. Requiring a sampled busy bit alone could reject an update that completed before the first
read. An independent, documented indication of the active clock would resolve the ambiguity.
