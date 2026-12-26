# GPON-13 to 15 · Reset and interrupts

The [reset model](../../openwrt/gpon/reset_flow.h) requires identification, isolation, TX block and reference before the transitions. Whoever is responsible for the lane must specify, on the same monotonic time base, the five absolute limits for mode, synchronization, reset command, release and completion. The global deadline also limits each phase. A repeated wait does not extend the deadline. The maximum number of polls does not serve as a deadline in seconds. At each phase, keep a LAN reference with link, errors, drops and round-trip counters. A change in the LAN invalidates the isolation hypothesis.

The [lane adapter](../../openwrt/gpon/rtl9607c_lane.c) uses the Linux boot clock, `CLOCK_BOOTTIME`, in nanoseconds. Each read must carry a timestamp obtained during the collection itself. The controller confirms power and inhibition before and after each valid read and the lane operations. The shortest deadline among the phase, the reset and the startup limits the wait. Electrical confirmation is still necessary, even if the bus stops responding.

The [in-memory test](../../tests/driver/test_lane.c) goes through the 16 possible MAC states. The [guest](../../tests/vm/guest_lane.h) interrupts the attempt after the selector change, the reset command, the release and the final read. Record the last clock effect and the last reset effect separately. If the confirmation of a write is missing, preserve the inhibition and treat the state as uncertain. In case of failure between the command and the release, the MAC may stay in reset. The LAN measurements and the board-specific recovery procedure are still missing.

[Startup](../../openwrt/gpon/rtl9607c_rxtx.c) verifies the shared DMA immediately before preparing the lane, after rereading the profile and after the VLAN and interrupt checks. The [virtual test](../../tests/vm/fixture.c) alters or omits each read and simulates two types of return error. The two passes over the eight registers at each step generate 192 cases. The failure must prevent the new session, preserve the tables and request shutdown. Another seven cases simulate a different RX ring, a busy ring or NAPI, data and management reservations and pending transmissions of each type. None of them allows starting the reset or releasing the previous session's resources. The physical LAN test is still necessary.

| Phase | What to compare | Failure to distinguish |
| --- | --- | --- |
| `WAIT_MODE` and `WAIT_LANE` | Reference mode and selection, observed synchronization and copper link | Missing reference, stopped lane or event from another port |
| `WAIT_ASSERT` and `WAIT_RELEASE` | Confirmation of the change on each command. Two new reset reads around the mode verification before release. Independent synchronization maintained | Interrupted reset, stale confirmation or read failure |
| `WAIT_DONE` and `MAC_CONFIRMED` | End of the new cycle, MAC state and new profile comparison | Old completion bit, failure after reset or effect on the switch |
| `hold`, `resume` and `halt` | Block during adjustments and return of timing control to the MAC only after checking | Loss of the block or of power in any phase. The stop does not depend on the bus succeeding |

| Source | Identification in the project | Samples expected before, during and after the event |
| --- | --- | --- |
| Module | Pin 8 suggested by the factory file | Line state, cause and independent confirmation. The actual route remains unknown. |
| Switch and GTC | Input 15 on the interrupt controller of the compiled tree | Copper and GPON masks, pending bits of each source, passage of the superframe counter, LOS, LOF, LOM, events handled by IRQ or supervision. A LAN event cannot be consumed as an optical event. |
| GMAC0 | Input 36 in the compiled tree | Management pending bit, mask, acknowledgment, NAPI work and return of descriptors. Also compare LAN delivery during simultaneous events. |

## GPON-15 · How to distinguish a receive failure from a pending event

The [receive profile](../../openwrt/gpon/rtl9607c_receiver.h) needs the optical and clock and data recovery (CDR) levels with normal signal, enables, polarities, filter, burst controls and maximum collection duration. Compare these fields with the independent indications of reference, synchronization, signal, module alarm and TX inhibition. Record the origin of each value per revision. No value from the guest serves as board configuration.

| Case | Reads and events to compare | Required result |
| --- | --- | --- |
| Change between the two samples | Configuration and raw signal level, reset state and digital burst parameters | Stop the attempt. Preserve the cause and state which reading changed. |
| Qualification failure during supervision | GPON event and copper link change pending at the same time | Before dispatch, both pending bits and the event history remain available. |
| Transient LOS, LOF or LOM | Normal current state and history with a single alarm. Compare IRQ delivery with periodic polling | Dispatch reads the upstream and downstream histories once each. The protection stops the session and preserves the copper pending bit. |
| Interrupt polarity changed | Route, Linux line, masks and polarity control before and after the sample | Stop using the route. In the periodic test, preserve both pending bits and do not read the history. |

The [in-memory test](../../tests/driver/test_receiver.c) covers the read in both orders and the sample deadline. The [virtual test](../../tests/vm/guest_activation.h) separates qualification from the event read. On the IRQ actually delivered, the dispatcher acknowledges the GPON pending bit before qualifying reception. The test of preservation of both pending bits uses periodic supervision before that acknowledgment.

The tree inputs are not fixed Linux IRQ numbers. Record the association at runtime. The [switch test](../../openwrt/gpon/rtl9607c_irq.c) with a copper event does not demonstrate the arrival of a GPON event.
