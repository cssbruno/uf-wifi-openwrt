# UF-WIFI rev. A · Management reception and queue scheduling

**RAM 21d1b9a1 · 22 and 23 December 2026** · [Backlog](../planning/BACKLOG.md) · [Roadmap](../planning/ROADMAP.md) · [Preparation](../bench/PREPARATION.md)

The [controller](../../openwrt/gpon/rtl9607c_controller.c) now interrupts the preparation of the OMCI receive ring when it detects a pending interrupt, a change in the shared rings or an early DMA completion. If the error occurs after the descriptors are armed, the controller retains the memory until it confirms a new stop.

**The physical GPON connection is still pending. Keep the fiber disconnected.** This validation used the PC, emulated MIPS and QEMU without an external interface. There was no access to the board, the physical serial port or the flash. The last documented installed image remains `9c457380`. Still missing are the electrical identification of the revision, transceiver control, the physical queues and interrupts, the scheduler and registration on a test OLT.

## GPON-17 · Where the controller closes reception

| Time of the check | Required state | Effect of a rejection |
| --- | --- | --- |
| After waiting for the stop | Same controller and same NAPI consumer after the wait. Queue free, closed and idle, with the interrupt masked and no pending event. | The controller leaves the descriptors untouched. |
| After arming the descriptors | Each slot keeps the expected address, size, end-of-ring flag and ownership. | The controller keeps the memory binding and interrupts publication. |
| After publishing and reading back the configuration twice | The base, the number of slots, the stride and the offset match. The queue remains closed and the ring remains intact. | Reception stays closed. The controller keeps the reservation until it confirms the stop. |

At all three points, the controller checks the binding between the interface, the GMAC port and the NAPI consumer. It reads the eight registers of the shared rings twice and verifies that the memory regions are distinct. Before starting NAPI and opening reception, it checks the queue and the interrupt again. The pending-event query never clears the interrupt. A return value equal to 1 prevents progress with `EBUSY`, larger positive values indicate a read error and negative errors preserve the cause.

The [queue test](../../openwrt/gpon/test_omcc_ring.c) provoked 50 rejections per architecture on the PC and on emulated MIPS. The [test in the virtual kernel](../../openwrt/gpon/vm/fixture.c) injected four types of failure into each of the 16 reads of the common rings at each point, totaling 192 failures. In the [dedicated queue](../../openwrt/gpon/vm/guest_dma.h), there were nine occurrences related to the interrupt and two descriptor completions before opening. In all three cases with a management interrupt pending, the LAN serviced its own interrupt and the management event remained pending.

### GMAC interrupt and memory retention

The [interrupt adapter](../../openwrt/gpon/rtl9607c_rx_irq.h) reads the mask and the event through the 32-bit map. It reserves ROK1 for the LAN. The GMAC owner separately reports the enable bit in IMR0 and the event bit in ISR1. The acknowledgment requires an active mask and its own pending event. The write contains only that event's bit. A new read completes the operation without repeating the write if another event arrives.

The [MIPS build](../../openwrt/build.sh) compared the offsets and masks with the driver header and verified the references to `regmap` and `synchronize_irq`. The object stayed out of the RAM kernel. The first build of the [PC test](../../openwrt/gpon/test_rx_irq.c) detected that the simulator could return success without filling in the value. Failure injection now requires a nonzero error. One execution of the suites ended with a read error because the script was changed while in use. The repeat with the stable script passed.

On the PC and on emulated MIPS, each architecture went through 5,120 combinations of enable, event and neighboring bits. The test preserved the event that occurred again during the acknowledgment. It checked 23 binding rejections, 18 access errors, two mask changes with no effect, five invalid synchronization calls and 13 failures on each side of the IRQ wait.

In both executions of the [virtual GMAC](../../openwrt/gpon/vm/guest_rx_irq.h), the binding rejected an enabled source and a pending interrupt without modifying the map. The simultaneity column counts the management acknowledgments while there was also a LAN interrupt. The numbers are from the guest and do not identify the board's bits.

| Execution | Enables | Blocks | ISR1 reads | Acknowledgments | Simultaneous | Events serviced by the LAN |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 73 | 73 | 821 | 50 | 9 | 37 |
| 2 | 73 | 73 | 821 | 50 | 9 | 37 |

The second execution added the wait for the GMAC IRQ between two stop checks. The [virtual controller](../../openwrt/gpon/vm/fixture.c) confirmed the stop 508 times. In six tests, the second read indicated open admission, a busy engine, a read error, an invalid return, a missing field or an out-of-domain value. In all six cases, the controller kept the owner, the descriptor and the buffer contents and rejected reallocation. Waiting for IRQ handling to complete preserved the pending events before the queue was opened.

Each execution ended with 71 simulated entries into O5, 352 UDP echoes, 14 DNS queries and four recoveries. The kit's reference files are still those of the previously published series.

The simulation covers the contract that the board implementation must fulfill. Still missing are the physical indicators of admission, mask, pending interrupt and idle engine, as well as proof that the reads preserve the events. The three checks are samples. The guarantee that the engine stays stopped between them depends on the physical GMAC.

### Publication of the second ring and readback

The [publication adapter](../../openwrt/gpon/rtl9607c_rx_ring.h) is optional and was compiled separately for MIPS. The offsets of the four registers and the ROK2 enable matched the GMAC header. The board owner must prove that the two count fields accept the number of descriptors minus one, supply their masks and identify the origin of the buffer stride and offset. The adapter does not change the threshold, the route or the queue admission. The RAM image does not select a physical profile.

In the first build of the [local test](../../openwrt/gpon/test_rx_ring.c), the compiler warned that the value preceding the masked write could be uninitialized in the simulator. The test now initializes it with the complement of the requested value. On the PC and on emulated MIPS, each execution went through 4,356 configurations between 8 and 2,048 descriptors. In service, 62 changes to relevant bits caused rejection and 66 changes outside the masks were tolerated. Also verified were 52 access errors, three writes with no effect, 29 changes during publication and 38 rejections before any write. In three new tests, the adapter detected the open queue, the busy engine or the pending interrupt before reading the first descriptor.

The [virtual GMAC](../../openwrt/gpon/vm/guest_rx_ring.h) replaced the copy of the request with independent reads of simulated registers. The first execution recorded 204 writes, 159 of them to the base, and 3,775 complete reads. The second added two cursor failures, one in each read after publication. In both cases, the controller kept the queue closed and retained the allocation until the confirmed stop. Both executions rejected each of the 26 errors injected into the accesses of the publication and of the two following reads. One write failure occurred after the simulated device received the value.

The table reproduces the second execution with the new adapter. The [GMAC record](../../openwrt/GMAC-21d1b9a1.txt) keeps the image CRC and three lines of counters. The base writes are included in the total writes. The stops include the preparation and withdrawal checks. The totals depend on the path taken by the guest.

| Virtual GMAC counter | Total |
| --- | ---: |
| IRQ enables | 73 |
| IRQ blocks | 73 |
| ISR1 reads | 1535 |
| Selective acknowledgments | 50 |
| Acknowledgments with LAN pending | 9 |
| Events serviced by the LAN | 37 |
| Confirmed stops | 566 |
| Writes to the second ring | 206 |
| Base writes | 161 |
| Complete configuration reads | 3742 |

The new console reading reproduced the three traffic, queue and recovery files from that execution. The [exporter](../../openwrt/gpon/test_vm.py) accepts `--gmac` with a new file. The current validation requires the two cursor tests at shutdown. Earlier captures without these counters remain in the history and do not pass the new validation.

### Management admission after the virtual OLT's acknowledgment

The [RX2 control](../../openwrt/gpon/rtl9607c_rx_gate.h) compares the map of eight priorities and verifies that the reserved selector receives exactly the authorized priorities. The adapter changes only the enable of the second ring. The owner still needs to program and qualify the classifier, the multiple-ring mode and transmit admission. The receive control remains outside the RAM kernel.

On the PC and on emulated MIPS, the [test](../../openwrt/gpon/test_rx_ring.c) went through 2,032 maps per architecture. These are eight selectors and 254 priority sets. It checked the 24 route bits, eight reserved bits, 25 rejections before a write, 16 failures on opening and three on closing. The adapter verified the state before reading the descriptors and again before the write. In the first series, a change during the read prevented opening in six cases involving the route, NAPI, the pending interrupt, engine activity, the mask and the session generation.

The second series added the check of the ring configuration at both times, under the same lock used by NAPI. The seven additional cases changed the base, the cursor, one of the two counts, the stride, the offset or the threshold. The adapter rejected all 13 cases. Another 16 errors simulated unexpected positive returns and read failures in each of the four registers, before and after examining the descriptors. None of these errors produced an admission write. When the device received the opening but failed to respond, the adapter requested closing. If that request also failed, the next opening was blocked until closing was confirmed.

The [guest](../../openwrt/gpon/vm/guest_rx_gate.h) simulated five failures after queuing the management acknowledgment. There was a priority change, loss of the multiple-ring mode, a write applied with a return error, a write with no effect and a route mismatch after opening. The sixth failure changed the route during service. Each failure stopped the session. The controller did not repeat the acknowledgment. The 77 entries into O5 included 71 management channel failure tests. The guest completed 11 traffic rounds, 352 UDP echoes without loss, 14 DNS queries and four recoveries.

The [second GMAC record](../../openwrt/GMAC-ADMISSAO-21d1b9a1.txt) includes the admission transitions. The 23 commanded openings and the nine flows that were already open in the isolated NAPI tests explain the 32 closings. In that round, the `--gmac` option exported the v2 format. Even without that option, validation required the four counter groups in the order `rxgate`, `rxirq`, `rxfence` and `rxring`, immediately before `UF_ONU_VM_OK`. The verifier checks the previous table against the v1 record and this table against the v2 record. Old captures without the admission tests remain in the history. The current verifier requires those tests when reprocessing the console.

| Counter with second-ring admission | Total |
| --- | ---: |
| IRQ enables | 74 |
| IRQ blocks | 74 |
| ISR1 reads | 1824 |
| Selective acknowledgments | 50 |
| Acknowledgments with LAN pending | 9 |
| Events serviced by the LAN | 37 |
| Confirmed stops | 578 |
| Writes to the second ring | 212 |
| Base writes | 167 |
| Complete configuration reads | 3778 |
| Openings by the adapter | 23 |
| Flows already open in the test | 9 |
| Closings by the adapter | 32 |

When reprocessing a complete capture without requesting the counter file, the verifier rejected 35 changes to the four final lines. The original sequence passed. The other 23 orderings failed, as did the removal, duplication or insertion of text after each of the four lines. The [reprocessing tests](../../openwrt/gpon/test_replay.py) repeat these cases with and without export.

## GPON-17 · Exclusive reservation of the second ring

The [RX2 adapter](../../openwrt/gpon/rtl9607c_rx2.c) binds a controller to the DMA device, the queue, the interrupt and the original allocation of descriptors and buffers. The adapter was compiled for MIPS outside the RAM image. The [test in the guest Linux](../../openwrt/gpon/vm/guest_rx2.h) used a fictitious platform device, a GMAC IRQ distinct from the switch IRQ and an in-memory register map.

On the first attempt, activation ended with error `-67` and a return to O1. The opening condition required the data path to be active during the service revision, when the controller keeps it suspended. The fix requires supervised O5 with data suspended, without failure and with current generation and revision. The second execution completed activation. The third added two tests of contention for the device and the loss of the IRQ reference after synchronization.

* The 20 invalid bindings left the queue and the events intact. Among them were an IRQ without a handler, a conflicting route, a busy engine and a missing allocation.
* In 14 stop failures, the controller retained the memory. The test checked the descriptor ownership bit and the buffer contents. The five attempts to open in an invalid state failed before any command.
* The second controller could not reserve the same GMAC, including after a pending event prevented the release. A new binding passed when the device returned to idle and the release finished.

The [v3 record](../../openwrt/GMAC-RX2-21d1b9a1.txt) contains the five GMAC lines. In the console, `rxowner` precedes the GPIO and scheduling summaries. The next four GMAC lines precede the final marker. The `--gmac` option wrote the v3 format in that execution. The backlog verifier also checks the two earlier records in their own tables.

| Counter with GMAC binding | Total |
| --- | ---: |
| IRQ enables | 74 |
| IRQ blocks | 74 |
| ISR1 reads | 1841 |
| Selective acknowledgments | 50 |
| Acknowledgments with LAN pending | 9 |
| Events serviced by the LAN | 37 |
| Confirmed stops | 578 |
| Writes to the second ring | 212 |
| Base writes | 167 |
| Complete configuration reads | 3774 |
| Openings by the adapter | 23 |
| Flows already open in the test | 9 |
| Closings by the adapter | 32 |
| Rejected bindings | 20 |
| Retentions due to binding mismatch | 14 |
| Openings rejected before the command | 5 |
| Conflicts between controllers | 2 |
| New bindings after release | 1 |

Reprocessing the third execution reproduced the queue, traffic, recovery, scheduler and GMAC files, byte for byte. The verifier rejected five omissions, five duplications, five position changes, five alterations of the binding counters and two consoles with a failure, without exporting the GMAC or the scheduler. The 11 virtual rounds had 352 UDP responses without loss, 14 DNS queries and four recoveries. The timing table of the archived series remains bound to the original ZIP.

### Memory swap during binding and release

The controller now stores the identity of the allocation before the initial reads. On the PC and on emulated MIPS, the [ring test](../../openwrt/gpon/test_rx_ring.c) removed the ring or replaced it with a copy of the same format during the read of the engine or of the format. Each architecture rejected all eight cases, four during publication and four during readback. The first test expected the format check to precede the descriptor reads. The corrected test considers the actual order and requires zero writes on both failure paths. The isolated test on the PC also passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer.

In the fourth QEMU execution, the buffer swap prevented all four bindings and preserved the reservation in the ten release attempts. These failures are in addition to those in the previous table. The line `rxstorage=v1 bind=4 unbind=10` appears in the console immediately before `rxowner`. The self-test stays out of the compact v3 file. The verifier requires the line when reprocessing the current console. It reproduced the five files of the fourth execution and rejected 25 alterations in the six test lines and two consoles with a failure.

Still missing are the classifier and masks of the physical revision, confirmation of the origin and duration of the IRQ registration, independent reading of DMA activity and confirmation of the coordination with TX under load from the physical LAN. The presence of an interrupt handler in Linux, on its own, does not identify who registered it.

### GPON-10 and GPON-17 · Binding of RX2 to the controller and the status client

The [RX2 adapter](../../openwrt/gpon/rtl9607c_rx2.c) fills in the seven receive operations of the management channel. Before requesting power, `uf_rx2_attach` checks that the ring and the status client belong to the same controller and that the target matches the calibration. In this test, the virtual profile supplied the frame classification, the deadlines and the function that coordinated the opening and stopping of both directions. The TX and RX coordination section describes the later integration of this function into the adapter.

The first test module did not compile because two structures used the name `guest_rx2_ops`. After the names were separated, the guest stopped in O1 on receiving a missing reservation. The adapter now distinguishes a missing argument from an expired reservation. The third execution confirmed the rejections and the 11 traffic rounds with the operations mediated by the test.

In the first resumption with direct binding, the loss of signal left a management interrupt pending. The controller rejected the next session at event 30. The fix in `uf_rx2_retire_irq` allows the holder of the ended session to acknowledge only that cause before releasing the reservation. The function checks the 64-bit epoch, the failure state, the DMA stop, the mask, NAPI and the descriptors. A write with an uncertain result or a new interrupt prevents repeating the write in the same epoch.

| Test in the [guest](../../openwrt/gpon/vm/guest_rx2.h) | Result of the fifth execution |
| --- | --- |
| Preparation of the operations | 20 invalid configurations rejected without changing the output |
| Ownership | 16 calls from another controller and eight after release rejected |
| Joint binding | 36 rejections before the power request, with no new I²C transfers |
| Service resumption | Four direct bindings completed |
| Late interrupt | 28 improper acknowledgments rejected. Three events handled and one resumption with nothing pending |
| LAN on the same IRQ | All four events remained available to the LAN handler |

The [test of the acknowledgment routine](../../openwrt/gpon/test_rx_retire.h) exercised eight occupied descriptors and 18 access failures on each architecture, on the PC and on emulated MIPS. The case of the interrupt reappearing verified that the second event was not cleared. The test on the PC also passed with AddressSanitizer and UndefinedBehaviorSanitizer.

The [verifier](../../openwrt/gpon/test_vm.py) requires the `rxops=v1` summary before export. Reprocessing the console reproduced the six traffic, recovery, queue, scheduler, GMAC and endpoint files. Thirteen alterations of the summary and the console from before the direct binding were rejected without generating partial files. The first export used the GMAC v3 and endpoint v4 formats. When the same console was reprocessed with the new exporter version, only the GMAC changed format. The five lines of the previous version remain identical.

The [GMAC v4 record](../../openwrt/GMAC-OMCC-21d1b9a1.txt) gathers the eight counter lines of the fifth execution. The three late acknowledgments are included in the 12 acknowledgments with the LAN pending. The four preserved events also appear in the 41 LAN servicings. The two I²C bindings count bindings of the client to the controller. The four resumptions reuse the already reserved client.

| Counter with binding of RX2 to the status client | Total |
| --- | ---: |
| IRQ enables | 74 |
| IRQ blocks | 74 |
| ISR1 reads | 1899 |
| Selective acknowledgments | 53 |
| Acknowledgments with LAN pending | 12 |
| Events serviced by the LAN | 41 |
| Confirmed stops | 578 |
| Writes to the second ring | 212 |
| Base writes | 167 |
| Complete configuration reads | 3888 |
| Openings by the adapter | 23 |
| Flows already open in the test | 9 |
| Closings by the adapter | 32 |
| Rejected bindings | 20 |
| Retentions due to binding mismatch | 14 |
| Openings rejected before the command | 5 |
| Conflicts between controllers | 2 |
| New bindings after release | 1 |
| Receive configurations rejected | 20 |
| Calls from another controller | 16 |
| Calls after release | 8 |
| Joint bindings rejected | 36 |
| Direct bindings completed | 4 |
| Late interrupts acknowledged | 3 |
| LAN events preserved | 4 |
| Improper acknowledgments rejected | 28 |
| I²C reservations rejected | 11 |
| I²C address conflicts | 2 |
| I²C reservations released | 3 |
| I²C bindings completed | 2 |
| Failures in the preliminary client check | 5 |
| Client removals blocked | 2 |
| Memory swaps on binding | 4 |
| Memory swaps on release | 10 |

The adapter's MIPS object was compiled separately. The passive RAM image kept CRC32 `21d1b9a1`. The interrupt map, the DMA stop signals and the transceiver parameters still need to be confirmed on the board. The test used a simulated bus and a virtual OLT.

### GPON-17 and GPON-21 · Coordination of the management channel in both directions

In the previous execution, the board still had to supply the whole TX and RX opening sequence. The [RX2 adapter](../../openwrt/gpon/rtl9607c_rx2.c) now coordinates both directions. In the series below, the board had to supply the two methods of the [transmit control](../../openwrt/gpon/rtl9607c_omcc_gate.h). The alternative with the switch SID retains the requirement for independent admission and idle signals from the management queue. The control remains separate from the physical block of the transceiver.

1. Before preparing power, the controller checks the ring, the access lock and the absence of a pending management reservation or response. The LAN can keep using the shared queue.
2. In O5, after the configuration acknowledgment, the controller checks the transmit binding and opens RX with the interrupt masked. It then enables TX. The queue only accepts requests after the final check. A TX failure in this window closes RX admission.
3. On stop, the lane owner requests the independent physical block. The adapter tries to close TX and RX, even if the first close fails. When there is doubt about the TX close, the controller keeps the reservation. A new call checks two idle samples without repeating the command. Descriptor returns remain the GMAC's responsibility.

On the PC and on emulated MIPS, the [in-memory test](../../openwrt/gpon/test_omcc_gate.c) exercised 24 read failures and eight write failures per architecture. On the PC, AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer also passed. The MIPS build checked the reference to `uf_rx2_halt` in the optional object. The RAM image remained with CRC32 `21d1b9a1`.

The first execution with the new adapter repeated the 77 previous activations. The second added ten scenarios in the [guest](../../openwrt/gpon/vm/guest_activation.h). The 87 simulated entries into O5 included 81 management channel failure cases. The third repeated the cases with local capture of the console.

| Checkpoint | Result in QEMU |
| --- | --- |
| Before binding | 12 rejections without changing the output or commanding transmission |
| After the acknowledgment | Six opening failures closed RX without repeating the acknowledgment |
| During service | Four failures stopped the session |
| When closing TX | In two of the four cases, an uncertain write or the busy engine prevented release until an independent stop |
| Transmission | 28 admissions and 28 closings observed |
| Reception | 33 openings by the adapter and nine preexisting test flows for 42 closings |

The five additional RX openings occurred before TX went into service. Two failed in the RX control itself. The other three found TX busy, an incomplete observation or a write with no effect. The table in the [GMAC v4 record](../../openwrt/GMAC-OMCC-21d1b9a1.txt) preserves the counters of the execution that preceded the new TX control. The `omcctx` summary of that execution stayed in the console. The simulated executions do not demonstrate registration on the physical OLT or prove the electrical behavior of the queues.

### GPON-17 · IRQ continuity and idle memory

The [optional GMAC adapter](../../openwrt/gpon/gmac-owner.patch) records an [opening sequence](../../openwrt/gpon/rtl9607c_gmac_irq.h) after Linux reserves the interrupt. Closing invalidates the sequence before removing the handler. The [RX2 controller](../../openwrt/gpon/rtl9607c_rx2.c) allows stopping the session that has just lost the IRQ, but prevents the old session from using the queue after reopening, even if the IRQ number and the Linux structure are the same. When the counter is exhausted, the adapter rejects new reservations of the management queue.

On each architecture, the [IRQ tests](../../openwrt/gpon/test_gmac_owner.c) covered 4,099 cycles and seven invalid transitions. The [ring test](../../openwrt/gpon/test_omcc_ring.c) separately altered each of the 512 bytes of the smallest ring in the test, five control fields and eight bindings to the memory. Both tests also passed with memory, undefined behavior and leak checking on the PC.

Three QEMU executions confirmed two reservations of the same virtual IRQ by Linux and the rejection of another handler. The [guest test](../../openwrt/gpon/vm/guest_rx2.h) presented the binding of the previous opening again and verified the rejection of the 11 operations. In the last execution, `rxclean=v1` confirmed ten rejections on reservation, ten on binding and ten on release. The controller preserved the residual contents. Only the test removed the synthetic data to repeat the operation.

The [GMAC v5 record](../../openwrt/GMAC-IRQ-21d1b9a1.txt) contains the counters of the third round of the IRQ reopening series. The capture header also requires the memory summary in the console. [Reprocessing](../../openwrt/gpon/test_vm.py) reproduced the nine original outputs, including in the earlier capture with GMAC v4. The check rejected 24 alterations in the two new blocks and ten destination or option conflicts without replacing the original records.

| GMAC after IRQ reopening | Total |
| --- | ---: |
| IRQ enables | 163 |
| IRQ blocks | 163 |
| ISR1 reads | 2473 |
| Selective acknowledgments | 137 |
| Acknowledgments with LAN pending | 12 |
| Events serviced by the LAN | 41 |
| Confirmed stops | 600 |
| Writes to the second ring | 223 |
| Base writes | 178 |
| Complete configuration reads | 4394 |
| Openings by the adapter | 34 |
| Flows already open in the test | 9 |
| Closings by the adapter | 43 |
| Rejected bindings | 20 |
| Retentions due to binding mismatch | 14 |
| Openings rejected before the command | 5 |
| Conflicts between controllers | 2 |
| New bindings after release | 1 |
| Receive configurations rejected | 20 |
| Calls from another controller | 16 |
| Calls after release | 8 |
| Joint bindings rejected | 36 |
| Direct bindings completed | 4 |
| Late interrupts acknowledged | 3 |
| LAN events preserved | 4 |
| Improper acknowledgments rejected | 28 |
| I²C reservations rejected | 11 |
| I²C address conflicts | 2 |
| I²C reservations released | 3 |
| I²C bindings completed | 2 |
| Failures in the preliminary client check | 5 |
| Client removals blocked | 2 |
| Memory swaps on binding | 4 |
| Memory swaps on release | 10 |
| GMAC registrations on the IRQ | 2 |
| Registrations of another handler rejected | 1 |
| Operations with the previous registration rejected | 11 |
| First sequence | 1 |
| Sequence after reopening | 3 |

Rebuilding the RAM image and the device tree preserved the original files. The adapter remains outside the image. The interrupt source, buffer coherency and the end of transfers still need to be measured on the board.

### GPON-17 · Independent reading of the engine and of the RX2 format

The [adapter](../../openwrt/gpon/rtl9607c_rx_ring.h) gained an option to read through two GMAC registers. In the [guest](../../openwrt/gpon/vm/guest_rx_ring.h), the first reservation used the external functions. The second used two fictitious words. One indicated whether the queue admitted frames and whether the engine was busy. The other reported the stride and offset in bytes. Later changing the input profile did not affect the copy kept by the [binding](../../openwrt/gpon/rtl9607c_rx2.c).

In the failure tests, the guest simulated an access error and a sample without a validity indication on each read. The four positions on entry produced eight rejections. On release, ten read positions produced 20 reservation retentions. The test included samples before and after IRQ synchronization. Unloading the module confirmed the return of the original pointer after release.

On the PC and on emulated MIPS, the [C test](../../openwrt/gpon/test_rx_ring.c) verified 15,872 combinations of position, state and polarity per architecture. Of the 90 format field layouts, each was accepted with the correct values and rejected when the stride or offset changed. Also rejected were 18 profiles, 40 uses of reserved addresses and ten invalid reads. On the PC, the test passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer.

The [GMAC v6 record](../../openwrt/GMAC-RETORNO-21d1b9a1.txt) came from the reproduction of this capture. Both reprocessings generated the same nine outputs, byte for byte. The initial export used the v5 format. The nine counter lines of that file were preserved in version 6, which adds one RX2 feedback line. The other eight outputs also matched the originals.

| GMAC with independent reading of RX2 | Total |
| --- | ---: |
| IRQ enables | 163 |
| IRQ blocks | 163 |
| ISR1 reads | 2520 |
| Selective acknowledgments | 137 |
| Acknowledgments with LAN pending | 12 |
| Events serviced by the LAN | 41 |
| Confirmed stops | 600 |
| Writes to the second ring | 223 |
| Base writes | 178 |
| Complete configuration reads | 4440 |
| Openings by the adapter | 34 |
| Flows already open in the test | 9 |
| Closings by the adapter | 43 |
| Rejected bindings | 20 |
| Retentions due to binding mismatch | 14 |
| Openings rejected before the command | 5 |
| Conflicts between controllers | 2 |
| New bindings after release | 1 |
| Receive configurations rejected | 20 |
| Calls from another controller | 16 |
| Calls after release | 8 |
| Joint bindings rejected | 36 |
| Direct bindings completed | 4 |
| Late interrupts acknowledged | 3 |
| LAN events preserved | 4 |
| Improper acknowledgments rejected | 28 |
| I²C reservations rejected | 11 |
| I²C address conflicts | 2 |
| I²C reservations released | 3 |
| I²C bindings completed | 2 |
| Failures in the preliminary client check | 5 |
| Client removals blocked | 2 |
| Memory swaps on binding | 4 |
| Memory swaps on release | 10 |
| GMAC registrations on the IRQ | 2 |
| Registrations of another handler rejected | 1 |
| Operations with the previous registration rejected | 11 |
| First sequence | 1 |
| Sequence after reopening | 3 |
| Bindings rejected due to read failure | 8 |
| Releases retained due to read failure | 20 |
| Engine state reads | 11298 |
| Buffer format reads | 5320 |
| Samples with admission open | 6209 |
| Samples with engine busy | 46 |

Samples with admission open and with engine busy may coincide. The reads include checks before publication, during service and in the four simulated recoveries. The channel opening count measures transitions. The sample count measures state queries. The RAM image remains passive, with CRC32 `21d1b9a1`. The board still needs a proven map, confirmation of the polarities, evidence of the units of the fields and observation of the end of DMA accesses.

### GPON-17, GPON-18 and GPON-23 · TX confirmation by the OMCC SID

The [TX reader](../../openwrt/gpon/rtl9607c_tx_feedback.h) checks in a single sample the seven-bit SID, validity, admission and engine idleness. The [adapter](../../openwrt/gpon/rtl9607c_rx2.c) keeps the profile and SID of the reservation. The test first used the simulated board command and then the switch command. In both cases the engine indication came from an independent word of the virtual GMAC. The fictitious word needs to identify the flow even during the stop.

The [C test](../../openwrt/gpon/test_rx_ring.c) passed on the PC and on emulated MIPS. Each execution checked 53,248 combinations of position, SID, state and polarity and rejected 23,296 observations of another SID. Twenty invalid inputs were rejected before accessing the map. Six failed reads preserved both outputs. On the PC, the test also passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer.

The [guest](../../openwrt/gpon/vm/guest_rx2.h) simulated an access error, a missing validity indication, another SID, open admission, a busy engine and a read with all bits at 1. The six conditions prevented the initial preparation. Repeated before and after IRQ synchronization, they prevented 12 releases of the reservation. Four read errors with the channel active preserved the RX output and the command count. The execution recovered the service in the four simulated outages.

The [GMAC v7 record](../../openwrt/GMAC-TX-21d1b9a1.txt) includes `txfeedback` and `omcctx` from the same execution. The 3,849 samples with admission open are queries, whereas the 29 openings are confirmed transitions. On the switch there were 30 open commands and 30 close commands. One opening deliberately without effect on the engine explains the difference. The nine reprocessing outputs matched the originals byte for byte. The reader accepted the six original header and console pairs and rejected the 30 swapped combinations.

| GMAC with TX feedback by SID | Total |
| --- | ---: |
| IRQ enables | 163 |
| IRQ blocks | 163 |
| ISR1 reads | 2551 |
| Selective acknowledgments | 137 |
| Acknowledgments with LAN pending | 12 |
| Events serviced by the LAN | 41 |
| Confirmed stops | 600 |
| Writes to the second ring | 223 |
| Base writes | 178 |
| Complete configuration reads | 4394 |
| Openings by the adapter | 34 |
| Flows already open in the test | 9 |
| Closings by the adapter | 43 |
| Rejected bindings | 20 |
| Retentions due to binding mismatch | 14 |
| Openings rejected before the command | 5 |
| Conflicts between controllers | 2 |
| New bindings after release | 1 |
| Receive configurations rejected | 20 |
| Calls from another controller | 16 |
| Calls after release | 8 |
| Joint bindings rejected | 36 |
| Direct bindings completed | 4 |
| Late interrupts acknowledged | 3 |
| LAN events preserved | 4 |
| Improper acknowledgments rejected | 28 |
| I²C reservations rejected | 11 |
| I²C address conflicts | 2 |
| I²C reservations released | 3 |
| I²C bindings completed | 2 |
| Failures in the preliminary client check | 5 |
| Client removals blocked | 2 |
| Memory swaps on binding | 4 |
| Memory swaps on release | 10 |
| GMAC registrations on the IRQ | 2 |
| Registrations of another handler rejected | 1 |
| Operations with the previous registration rejected | 11 |
| First sequence | 1 |
| Sequence after reopening | 3 |
| Bindings rejected due to read failure | 8 |
| Releases retained due to read failure | 20 |
| Engine state reads | 11233 |
| Buffer format reads | 5278 |
| Samples with admission open | 6144 |
| Samples with engine busy | 46 |
| Bindings rejected on the initial TX read | 6 |
| Mismatched TX controls rejected | 10 |
| Overlaps with the RX2 feedback rejected | 2 |
| Releases retained due to TX failure | 12 |
| TX read failures in service | 4 |
| TX reads by SID | 5477 |
| Samples with TX open | 3849 |
| Samples with TX busy | 3 |
| Openings confirmed on the OMCC TX | 29 |
| Closings confirmed on the OMCC TX | 29 |

The CRC32 of the passive image remained `21d1b9a1`. The read option requires a real register qualified for the board revision. Still pending are the address, the masks, the polarity, the persistence of the SID after closing and the comparison of the idle signal with the end of DMA transfers.

### GPON-17 and GPON-27 · RX2 release on GMAC shutdown

In the [GMAC variant](../../openwrt/gpon/gmac-owner.patch), the stop routine tries to return the RX2 reservation before revoking the IRQ registration. The [adapter](../../openwrt/gpon/rtl9607c_rx2.c) checks port, interface, controller and registration sequence under RTNL. Queue servicing is unlocked during synchronization. Release requires a disconnected controller, no data binding and no pending GPON transmissions, stopped engines, a masked interrupt and memory without residue. A failure keeps the reservation. The IRQ is revoked even if the release fails.

The [local test](../../openwrt/gpon/test_gmac_owner.c) passed on the PC and on emulated MIPS through 4,099 reopening cycles and seven invalid transitions. The stop routine was tested with five release errors, four invalid registrations and one sequence change. The [build](../../openwrt/build.sh) linked 16 MIPS objects into a separate relocatable file, including GMAC, RX2, controller, switch and the board adapters. There was no pending internal reference between these components. This verification does not load the file on the equipment. The passive image kept CRC32 `21d1b9a1`.

In the [guest](../../openwrt/gpon/vm/guest_rx2.h), the first reservation was released before swapping the IRQ handler. The second followed the service until `ufpeer0` went down. The kernel disconnected the controller and called `ndo_stop`. The third reservation reused the same memory areas, with a new IRQ registration. The startup block due to power failure persisted. The last stop left the sequence at 6, with no active binding.

The [GMAC v8 record](../../openwrt/GMAC-PARADA-21d1b9a1.txt) distinguishes the two IRQ requests made up to the first interface drop from the third request, made on resumption. Three returns with active service and eight attempts with injected failures were rejected before the final stop. The rejections kept the binding, with no writes to the ring and no acknowledgment of the pending interrupt. The nine outputs matched byte for byte a reproduction in new files. The check of the simulated OLT profile accepted the 11 original header and console pairs and rejected the 110 swapped combinations. Qualification of the real device, of the DMA end signals and of the LAN reopening conditions is still pending.

| GMAC with RX2 release before IRQ removal | Total |
| --- | ---: |
| IRQ enables | 163 |
| IRQ blocks | 163 |
| ISR1 reads | 2563 |
| Selective acknowledgments | 137 |
| Acknowledgments with LAN pending | 12 |
| Events serviced by the LAN | 41 |
| Confirmed stops | 600 |
| Writes to the second ring | 223 |
| Base writes | 178 |
| Complete configuration reads | 4416 |
| Openings by the adapter | 34 |
| Flows already open in the test | 9 |
| Closings by the adapter | 43 |
| Rejected bindings | 20 |
| Retentions due to binding mismatch | 14 |
| Openings rejected before the command | 5 |
| Conflicts between controllers | 2 |
| New bindings after release | 1 |
| Receive configurations rejected | 20 |
| Calls from another controller | 16 |
| Calls after release | 8 |
| Joint bindings rejected | 36 |
| Direct bindings completed | 4 |
| Late interrupts acknowledged | 3 |
| LAN events preserved | 4 |
| Improper acknowledgments rejected | 28 |
| I²C reservations rejected | 11 |
| I²C address conflicts | 2 |
| I²C reservations released | 3 |
| I²C bindings completed | 2 |
| Failures in the preliminary client check | 5 |
| Client removals blocked | 2 |
| Memory swaps on binding | 4 |
| Memory swaps on release | 10 |
| GMAC registrations until the first interface stop | 2 |
| Registrations of another handler rejected | 1 |
| Operations with the previous registration rejected | 11 |
| First sequence | 1 |
| Sequence after reopening | 3 |
| Bindings rejected due to read failure | 8 |
| Releases retained due to read failure | 20 |
| Engine state reads | 11272 |
| Buffer format reads | 5304 |
| Samples with admission open | 6177 |
| Samples with engine busy | 46 |
| Bindings rejected on the initial TX read | 6 |
| Mismatched TX controls rejected | 10 |
| Overlaps with the RX2 feedback rejected | 2 |
| Releases retained due to TX failure | 12 |
| TX read failures in service | 4 |
| TX reads by SID | 5501 |
| Samples with TX open | 3871 |
| Samples with TX busy | 3 |
| Openings confirmed on the OMCC TX | 29 |
| Closings confirmed on the OMCC TX | 29 |
| Releases rejected with active service | 3 |
| Retentions before the last stop | 8 |
| Reservations released with the IRQ registered | 3 |
| Interface stops by the kernel | 2 |
| Reopenings with a new reservation | 1 |
| Sequence after the last stop | 6 |

### GPON-29 · Check of the console and of the nine exports

In the second execution with TX feedback by SID, the [capture program](../../openwrt/gpon/test_vm.py) recorded in the header the size of 61,382 bytes and the SHA-256 of the console when shutting down the virtual machine. The round completed the four recoveries. The comparison of the nine original outputs with those rebuilt in memory passed. A new export also generated nine files identical to those of the execution.

The test altered in memory one open-admission count, preserving the width of the number and the limits accepted by the GMAC verifier. The copy passed the guest consistency tests. The new check against the original header detected the difference. The procedure depends on preserving that header and does not authenticate the origin of the files.

In the first execution, the [check mode](../bench/PREPARATION.md) accepted the nine original outputs and rejected nine copies with one byte changed, one per file. The examined files remained intact. The command line also rejected seven invalid uses, including a missing destination, a symbolic link and a repeated path. The [virtual OLT capture reader](../../openwrt/gpon/olt_profile.py) accepted seven original header and console pairs and rejected the 42 swapped combinations. The previous formats keep their original checks.

### GPON-17 · Memory before the first RX2 reservation

Previously, the controller stored the identity of the memory at the first reservation. An earlier swap could pass the check if it kept the same dimensions. Now the [GMAC](../../openwrt/gpon/rtl9607c_gmac_rx.h) records the DMA device, the descriptor and data areas, the addresses and the dimensions at allocation time. Releasing the queue keeps this record in the GMAC.

The [`uf_rx2_acquire`](../../openwrt/gpon/rtl9607c_rx2.c) operation verifies the device, the interrupt and the shared rings. After a new allocation, it checks whether the addresses overlap the LAN rings. If the readback fails, the memory stays with the GMAC, the queue is left without a controller and no address is published to the engine. The [test with a simulated allocator](../../openwrt/gpon/test_shared.c) confirmed one allocation failure, one successful allocation and 4,096 cycles of rejection and reuse on the PC and on emulated MIPS. It also rejected ten substitutions, including the swap of the DMA device.

In the following QEMU round, the [guest](../../openwrt/gpon/vm/guest_rx2.h) injected a failure into the first read of the rings after allocation. The next attempt reused the same area. Before each of the two reservations, nine swaps of the ring, pointers, addresses and dimensions were rejected. In three resumptions with active service, the [scheduler](../../openwrt/gpon/vm/fixture.c) rejected five operations per resumption when the test presented the previous IRQ registration. The queue reads, the write counters, the service offer and the test outputs remained unchanged.

The console of the new execution recorded `rxclean=v2 bind=10 attach=10 release=10 cold=8 replaced=18 reused=2 stale=15`. This summary stays in the private console. The table above keeps the counters of the execution with `rxclean=v1`. Reprocessing both versions reproduced the nine original outputs of each capture. The check rejected 29 alterations in version 2 without writing partial outputs. The board still needs to confirm memory coherency and the DMA stop deadlines.

## GPON-04 · Device tree on the PC

The [local comparator](../../openwrt/offline.py) and the [monitor](../../openwrt/gpon/board_check.py) use the same [verification](../../openwrt/verify.py). The kit's DTB contains 64 nodes and 323 properties. The [tests](../../openwrt/test_offline.py) detected 64 node removals, 323 alterations and 323 property removals, one at a time. The test of the extracted kit also identified a `status` change without reproducing the altered value.

A copy with both initrd limits in `/chosen` passed with 325 properties. A missing limit, reversed address order, wrong size and an unknown additional property produced mismatches. Incomplete data and repeated properties aborted the comparison. Still missing are a capture of the board's active tree and the GPIO, MTD, radio and network observations from the same boot.

## GPON-08 · Pin reservations and overlapping functions

The [comparator](../../openwrt/gpon/wiring.py) checked the DTB reservations and the groups in the OpenWrt pinctrl source used in the build. The original file and the copy in the kernel tree have the same SHA-256 `e62243d614075904b8b012b2542a00c3b0700173a6c0fd88152e5e7ab5f7c8f1`. The last column reproduces the software assignments verified by the [factory script reader](../../openwrt/gpon/check_init.py). The dash indicates the absence of an assignment among the references consulted.

| Reserved pin | Groups consulted | Script parameter |
| ---: | --- | --- |
| 0 | i2c0 | — |
| 1 | i2c0 | — |
| 2 | dis_tx | txdis |
| 3 | tx_sd | — |
| 4 | — | txpwr |
| 8 | i2c1, pled2 | interrupcao |
| 9 | i2c1, pled3 | — |

The I²C1 group includes pin 8, also cited by the script as an interrupt. Both I²C masters remain disabled. The driver lists `dis_tx` and `tx_sd` without a confirmed enable field. These names do not prove the electrical function of pin 3, the active level of pin 2 or the presence of independent feedbacks.

The [map template](../../openwrt/gpon/mapa-transceptor.json) separates document and measurement. Each source keeps 51 fields without evidence. The ten [comparison tests](../../openwrt/gpon/test_wiring.py) cover the reservations, the conflict with the radio, the separation of the feedbacks, the route and the clock divider, as well as missing or invalid fields. The real assembly remains unidentified.

## GPON-09 · How to interpret the timings

The [v3 example](../../openwrt/gpon/exemplo-protecao.json) contains seven attempts and 73 **fictitious** events. The [comparator](../../openwrt/measurements.py) includes the uncertainty of both ends of each interval. In case of failure, the total time starts at the observed failure. The controller time starts on entry to the stop routine. Both end at the second confirmation of the cutoff. The startup maxima cover the milestones of each attempt up to the event before the stop.

| Fictitious test | Events | Minimum settling in µs | Maximum startup in µs | Maximum total shutdown in µs | Maximum controller stop in µs | Maximum time to presence (µs) | Maximum time to absence (µs) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `partida` | 9 | 71 | 129 | 35 | 35 | 29 | 19 |
| `reset` | 11 | 71 | 179 | 35 | 35 | 29 | 19 |
| `erro_i2c` | 9 | 71 | 129 | 54 | 35 | 29 | 19 |
| `perda_alimentacao` | 9 | 71 | 129 | 54 | 35 | 29 | 19 |
| `dma_antes_reset` | 10 | 71 | 154 | 36 | 30 | 29 | 14 |
| `dma_apos_reset` | 12 | 71 | 189 | 36 | 30 | 29 | 14 |
| `dma_antes_o2` | 13 | 71 | 202 | 36 | 30 | 29 | 14 |

The last two columns measure from the request to the first independent confirmation, including the uncertainty of both instants. In `perda_alimentacao` the power was already absent when the cutoff was requested. The 19 µs represent the time observed to confirm that absence. The record does not allow the drop to be attributed to the command.

The protection examples contain no board GPIO limits. In the [local tests](../../openwrt/test_offline.py), 14 of 100 fictitious combinations of three deadlines met the measurements. The comparator rejects a confirmation at the exact instant of expiry. The observed times do not measure the interval between processor polls.

The [timing matrix](../../openwrt/test_offline.py) checked 396 combinations of limits with these same records. Twenty simultaneously met the controller constraints, the fictitious documented limits and the adjusted measurements. The other 376 showed mismatches.

In the I²C error, 19 µs elapsed between the failure and the entry into the simulated stop. Measuring only the controller time would omit this stretch. The previous formats remain readable and contain a single cutoff confirmation. The [guide](../bench/BENCH-GUIDE.md) describes the units and the independent records.

## GPON-10 · Reservation of the status client on I²C0

The [optional adapter](../../openwrt/gpon/rtl8290_status.c) resolves the channel by the tree node and reserves only address `0x55` required by the reader. The address remains a hypothesis for this board. The object compiled for MIPS stayed out of the RAM monitor. The check of the imports showed that the adapter only uses the I²C operations to obtain and return the bus and to create and remove the client. The reads remain in the controller. The first check tried to locate an external symbol for `fwnode_handle_put`. The kernel inlines this function directly. We fixed the verification and tested the return of the references.

The [divider test](../../openwrt/gpon/test_optical_route.c) checked the range from 1 to 1,024, both invalid ends, 1,026 fractional ratios and the 128 seven-bit addresses. The [route test](../../openwrt/gpon/test_status_route.c) rejected 46 invalid configurations on the PC and another 46 on emulated MIPS, including an active second master and a change of the reference. Both tests passed on the PC with AddressSanitizer and UndefinedBehaviorSanitizer.

In the first execution of the [virtual bus](../../openwrt/gpon/vm/guest_status_bus.h), shutdown failed after the summary. The adapter's reference still belonged to the very module the guest was trying to remove. The code now releases the client outside RTNL after the controller is removed and before the module is removed. The second execution returned the references to the initial value and ended with `UF_ONU_VM_OK`.

The record of the second test was `statusbus=v1 refused=11 conflicts=2 released=3 bound=2 preflight=5 retained=2`.

* The 11 rejections include the absence of the adapter, the master node instead of the channel and invalid parameters. The two additional busy-address rejections preserved the existing client.
* There were two bindings of the client to the controller and five rejections before power. Removal was blocked with the profile prepared and with the service started.
* The three releases cover normal removal, cleanup after an externally removed client and the final shutdown. External removal was simulated before binding. The bus owner must still prevent concurrent removals during use.

Reprocessing reproduced the five files of the second execution and rejected 12 alterations in the bus summary and two consoles with a failure. The test still depends on measurements to validate the route, the frequencies, the effects of enabling the master and the semantics of each read on the board.

## GPON-11 · Power with GPIO and independent confirmation

The [optional power control](../../openwrt/gpon/rtl9607c_supply_gpio.h) uses two commands and two state feedbacks. The [build process](../../openwrt/build.sh) generated a 32-bit MIPS object with the five required GPIO operations and confirmed that the monitoring image remained identical. The actuation code remains outside that image. The board's optical GPIOs remain reserved.

The [in-memory tests](../../openwrt/gpon/test_supply_gpio.c) rejected 40 configurations or initial states and completed 64 cycles on each architecture, crossing 16 polarity combinations and four delays. The test also provoked 18 read errors and six late returns. An error when confirming the block prevents another startup even when the cutoff request works and a following read returns to normal.

The first build of the guest module failed due to a name collision with a DMA function. After the names were separated, two complete executions used the [virtual GPIO chip](../../openwrt/gpon/vm/guest_gpio.h) through the Linux GPIO subsystem. The second added a transient read failure before starting the controller. Even after a new confirmation of the inhibit, the attempt to power the model with the binding that failed was rejected.

| Execution with GPIO | Initial rejections | Power requests | Cutoff requests | Inhibit requests | Power reads | Inhibit reads |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 12 | 435 | 435 | 682 | 58592 | 56422 |
| 2 | 12 | 435 | 435 | 682 | 58531 | 56418 |

The operation counters exclude the isolated transient failure test. The controller ended both executions with a new startup blocked after the intentional failure of shutdown confirmation. Each execution confirmed 352 UDP echoes, 14 DNS queries, 11 traffic rounds and four resumptions. The traffic and queue tables below remain bound to the original series published for this image. The two additional GPIO tests were compared separately with their respective recovery records.

These tests do not determine pins, electrical levels, real timings or independence of the signals on the UF-WIFI. Still missing are confirmation of the revision, the electrical interlock, the connection to the transceiver, application of the profile to the part and verification of the power. The power control does not implement TX enabling.

## GPON-11 and GPON-12 · Calibration translation and readback

On 23 December 2026, the [optional adapter](../../openwrt/gpon/rtl8290_calibration.h) was compiled for MIPS as a separate object. The only external references of this object were `memcmp`, `memcpy` and `memset`. The passive kernel kept CRC `21d1b9a1`. The adapter connects the calibration interface to the controller before reserving the status client. Power, inhibit, the revision and the operating limits need confirmation by the board owner.

The [guest map](../../openwrt/gpon/vm/calibration_map.h) distributed A0, A2, A4 and APC into eight segments of four volatile areas. The first two areas interleave segments of A0 and A2. Each operation respected the page and the destination limit. The [guest](../../openwrt/gpon/vm/guest_calibration.h) directly checked the 640 bytes, the 384 unused bytes and the cleanup of the temporary copy. The writes reached only the model's memory. The virtual I²C client remained restricted to status reads.

In the last simulated startup, the `calmap=v1` summary recorded 52 writes and 312 reads. The controller applied 640 bytes once. It read the four blocks in forward and reverse order at three times, totaling 3,840 bytes read. There were 730 revision and protection checks, two when validating the data and two per successful transfer. After removal, the guest verified that the contents of the volatile areas had been discarded.

The 14 QEMU failures included six revision changes, loss of power and inhibit confirmation, expired deadline, profile rejection and four transfer failures. Each case preserved the previous session, prevented startup and cleared the temporary area. The first test stopped because the script still required 333 protection triggers. After accounting for the 14 failures, both complete executions confirmed 347 at that point. The round with direct binding had 523 power cycles and 821 inhibit requests.

The [C test](../../openwrt/gpon/test_calibration.c) rejected 97 maps and 16 binding attempts per architecture. At the 730 check positions, seven incorrect conditions per position produced 5,110 rejections. In 364 transfers, short, excessive or erroneous returns produced 1,092 rejections. Each of the 640 bytes was also altered at the source after approval, altered on read or omitted by a reader that claimed success.

The first build of the test with the new binding detected two incomplete initializers. The test passed after the fix. The initial instrumentation did not find the GCC libraries and then the default linker in the isolated environment. Clang with `ld.bfd` ran the test with the three memory checkers, without network and with the sources read-only. The console reproduction confirmed the eight outputs and rejected 11 summary alterations before writing.

This model only serves volatile areas that preserve the received bytes. Identification of the part, equivalence of the fields, optical calibration, electrical levels and the response of the loss-of-signal detector are still pending.

## GPON-13 and GPON-14 · Supervision during reset

The [optional adapter](../../openwrt/gpon/rtl9607c_lane.c) combines observation of the lane with the controller's power and block confirmation. The limits of the five phases use the same initialization clock. A wait cannot extend the original startup deadline. The MIPS object was compiled separately and the passive image remained identical.

The [in-memory test](../../openwrt/gpon/test_lane.c) rejected ten failures in each of 28 observations and four failures in each of six calls. There were 304 rejections on the PC and another 304 on emulated MIPS. In each case, repeating the call kept the error and the write count. Only the O2 wait state passed among the 16 possible MAC values. On the PC, the same test passed with AddressSanitizer and UndefinedBehaviorSanitizer, without leak checking in this test.

The [Linux guest](../../openwrt/gpon/vm/fixture.c) simulated seven problems after the clock change, the reset command, the release and the final read. The cases cover loss of reference, of synchronization, of isolation, of power or of inhibit, expiry of the global deadline and a stale sample. An additional attempt ended in O1. The controller blocked all 29 startups, preserved the cause, kept the output inhibited, cut the simulated power and rejected a new startup on the same binding. When the failure came after the reset command, the bit remained active.

In the first execution, the script still expected 304 accumulated occurrences before O2. The sum of the previous cases with the 29 new ones came to 333 and interrupted the check with no exports. This count is independent of the 304 rejections of the in-memory test. With the script updated, the second execution confirmed `laneguard=v1 clock=7 assert=7 release=7 final=7 state=1` and ended with `UF_ONU_VM_OK`. Reprocessing reproduced the five files and rejected 11 summary alterations and two consoles with a failure.

Still missing are the identification of the real signals, the measured deadlines, burst control, recovery after a write with uncertain effect and the comparison of the copper links on the board.

## GPON-15 · Receiver supervision and simultaneous events

The [optional adapter](../../openwrt/gpon/rtl9607c_receiver.c) requires a profile obtained by measurement and an independent source of reference, synchronization, signal, module alarm and TX inhibit. It compares two observations with the readings of the lane, reset, optical state, clock recovery (CDR) and burst controls. It checks the polarity of the switch interrupt when the route is active. The time check detects a delayed operation, but does not interrupt a hung read. The MIPS object stayed out of the passive monitor.

The first [PC test](../../openwrt/gpon/test_receiver.c) detected a late rejection. The inhibit requirement changed during the first collection and the code made 26 more reads before returning an error. Now it checks the startup window, the inhibit, the supervision and the route on returning from each collection. If the first confirmation is invalid, it ends the attempt before reading the switch.

On the PC and on emulated MIPS, each execution covered 128 synthetic combinations of the seven optical and CDR fields. At the 26 bus positions, it simulated an error, a missing value, a positive return, a response with all bits active and a delay. There were 80 rejections in the two confirmations and 66 transient single-bit alterations. The receiver test also passed on the PC with AddressSanitizer and UndefinedBehaviorSanitizer, without leak checking in this execution.

Both runs of the [guest](../../openwrt/gpon/vm/guest_activation.h) produced `receiver=v1 feedback=14 changed=8 polarity=1 threaded=3 polled=3`. The second used the immediate check of the startup conditions and of the route.

* Supervision rejected 14 failures of the independent confirmations, seven changes of optical and CDR level or configuration, one of burst and one of interrupt polarity. In all 23 cases, the two events remained pending. The routine did not consume the upstream or downstream history.
* LOS, LOF and LOM were injected only into the history, with the current state normal. In three IRQ deliveries and three periodic polls, the dispatcher acknowledged the GPON, preserved the copper event, read each direction once and interrupted the session in O2.
* Each run ended with `UF_ONU_VM_OK`, 352 UDP echoes without loss and four recoveries. The five files of each run could be reproduced byte for byte. Eleven changes to the receiver summary and two records of failed runs were rejected before export.

These simulations do not identify the pinout, electrical levels and clock of the board. Physical correlation with the OLT and the LAN is still pending.

## GPON-24 · Two observations of the GEM state

### GPON-24 and GPON-27 · Engine readout between the withdrawal and the resumption of traffic

The [RX2 adapter](../../openwrt/gpon/rtl9607c_rx2.c) captured the start, the two observation instants and the end of each read. The test used the virtual engine in the three recoveries with the integrated scheduler. The three samples identified ONU-ID 42, Alloc-ID 1451, GEM 1724 and SIDs 53 and 87, with encryption inactive as per the fictitious service. The initial recovery from loss of signal uses a different path and is left out of this table.

| GEM resumption | Session | Revision | Generation | First read in ns | Second read in ns | Total duration in ns |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Power | 177 | 4 | 255 | 213849896624 | 213849901399 | 23274 |
| Isolation | 178 | 4 | 256 | 224266406104 | 224266410797 | 22380 |
| Supervision | 179 | 4 | 257 | 234458439991 | 234458445268 | 24235 |

The total duration includes the check of the queues at both ends. The times come from the virtual machine's clock, which was never suspended. The [engine record](../../openwrt/GEM-21d1b9a1.json) references the [traffic](../../openwrt/GEM-TRAFEGO-21d1b9a1.json) by SHA-256. The traffic, in turn, identifies the [recovery series](../../openwrt/GEM-RETOMADAS-21d1b9a1.zip). The [checker](../../openwrt/gpon/gem_history.py) compares each session, binding and route, and also checks that the whole measurement took place after the loss of the previous route and before the confirmation of the new IP path. The virtual machine rejected three queries with the previous IRQ and three after the queue was stopped. The ten exports were reproduced byte for byte. Twelve local captures passed reproduction and the 132 combinations of headers and consoles from different runs were rejected.

On the PC and on emulated MIPS, the [reader test](../../openwrt/gpon/test_gem.c) inserted delay into each of the 32 operations. At every point, one unit before the deadline passed and the exact instant of the deadline was rejected without partial output. The passive image kept CRC32 `21d1b9a1`.

The [three-source comparison example](../../openwrt/gpon/exemplo-serie-servico.json) uses other times, entirely fictitious, and covers one reconfiguration and one new registration. The QEMU OLT represents the simulated service contract. Still missing are an independent reading from the bench OLT, the physical indication from the engine and the measurement of the clock alignment error.

### Reader and reservation checks

The [optional reader](../../openwrt/gpon/rtl9607c_gem.h) uses the reservation from the [scheduler](../../openwrt/gpon/rtl9607c_qmap.h). It checks the queues, collects the first independent indication, reads the RX decoder and the TX GEM in forward and reverse order, collects the second indication and checks the queues again. Each indication must carry the complete route identification and a timestamp within its own collection. The generation and the VLAN grant must remain valid until the end. The two direct values identify the traffic and the GEM. The observed state comes from the data engine. The [driver](../../openwrt/gpon/rtl9607c_onu.c) compares that state with the offer.

The [scheduler tests](../../openwrt/gpon/test_qmap.c) now cover responses without a value at the 13 positions of the query. Previously, an initial value equal to zero could match the expected selector even without a read. The check now initializes the field with an incompatible value. Each architecture rejected 13 empty responses and 13 read errors, without changing the output.

In the [reader test](../../openwrt/gpon/test_gem.c), the PC and emulated MIPS produced the same results per architecture.

* There were 512 valid reads for 128 pairs of SIDs, with the queues closed and in service, in both known states. The test included identifiers with value zero and GEM 4095.
* In each phase there were 160 rejections at 32 access points, 60 alterations of the observations or of the context and 18 failures in the RX and TX fields. There were 476 rejections in total, plus six invalid inputs. The queries preserved the previous content of the output in case of error and made no writes to the registers.
* Both tests also passed on the PC with AddressSanitizer and UndefinedBehaviorSanitizer, with leak checking disabled. The reader's MIPS object used only `regmap_read` to access the registers. It was left out of the passive image.

The [virtual controller](../../openwrt/gpon/vm/fixture.c) recorded `gemstatus=v1 pairs=60 queues=24 words=8 timestamps=6`. There were 15 failures on the second observation in each of the four stages. After programming, after the check with admission closed, after publication and during revalidation, the rejected generation remained invalid. On an active route, the [simulated device](../../openwrt/gpon/vm/tables.h) also injected 24 queue read errors, four errors and four changes in the direct fields and six timestamps that were missing or outside the collection. The following query passed without reprogramming the CAM or the queues.

QEMU completed 11 rounds, 352 UDP echoes without loss, 14 DNS queries and four recoveries. Reprocessing reproduced the five files for traffic, recovery, queues, GMAC and scheduler byte for byte. The [checker](../../openwrt/gpon/test_vm.py) rejected ten changes to the summary and two failure records before exporting the GMAC and scheduler data.

Still missing are the independent physical source, the measurement of the maximum operation time and the comparison with the bench OLT. The guest's five-second limit applies only to emulation. The deadline check detects a late return, but does not interrupt a hung transaction.

## GPON-25 · Counters at both ends

The [guest](../../openwrt/gpon/vm/guest_path.h) reads the RX and TX packets, errors and drops on the Linux base interfaces `pon0` and `ufwan0`. During an untagged test, the peer changes network namespace. In the VLAN tests, the base interface stays in the original namespace. The [simulated peer](../../openwrt/gpon/vm/fixture.c) counts delivery to the input ring and reception by Linux. The kernel already records drops in the receive queue.

* In the first run, the DMA recorded 222 receptions in the third round and both ends recorded 221 packets in that direction. In the fifth, the DMA recorded 221 and the peer transmitted 220 in the observed interval. The application tests passed, but reprocessing rejected the counters.
* In the second run, the code stopped double counting a possible drop in the Linux queue. In the third round, the peer's transmission still advanced 248 packets and the DMA recorded 249 receptions. The export was rejected.
* In the third run, the collection read each peer before and after the DMA counters. The code requires the same generation, two equal reads and no pending descriptor. If the reads change, there are up to ten attempts to obtain a stable sample. A change of binding ends the collection. The [local test](../../openwrt/gpon/test_monitor.py) checked eight cases, including persistent change and truncated response.

The corrected run had **2543 upstream and 2481 downstream packets** across the 11 rounds. Upstream, `pon0` TX matched `ufwan0` RX and the number of completed descriptors. Downstream, `ufwan0` TX matched `pon0` RX and the admitted frames. No error or drop counter advanced within the windows. The counts include control traffic. The throughput table in this report comes from the previous run included in the kit.

The [checker](../../openwrt/gpon/endpoint_history.py) associates the 44 reads with the image CRC and with the SHA-256 of the traffic JSON, which identifies the ZIP from the same run. The six files were reproduced byte for byte. The absence of each of the 44 reads and 11 error indications prevented the export. The first position test contained an extra line before the DNS query. We fixed the test to insert the line between the query and the final read, within the checked interval. The 17 reprocessing tests passed. The `--pontas-qemu` command also rejected three combinations of files from different runs.

The local files of the corrected collection are in `work/onu-vm/protection/`, separate from the kit examples. The counters file has 5,492 bytes and SHA-256 `1828416d5a390c46e8eaabc0f8a2fee14948ca99174ab5bfb4cd14d5c65c8e91`. To repeat the comparison from the project root, use the three files from run `ends3`.

```sh
p=work/onu-vm/protection
python3 -B scripts/check_backlog.py --pontas-qemu "$p/ends3-endpoints.txt" "$p/ends3.json" "$p/ends3-recoveries.zip"
```

These numbers describe the virtual devices only. The bench needs targets, a reference on the LAN and counters from the physical interfaces collected over the same interval.

### GPON-25 · TCP payload and segments without data

The [counter collector](../../openwrt/gpon/uf_tcp_stats.h) reads `TCP_INFO` on the two sockets of the test connection. On QEMU without segment aggregation, the output counts of one end matched the input counts of the other. Each round uses the same connection from the initial measurement, after opening, to the final read, before closing. The intermediate read separates the sequential transfer from the simultaneous one. The program waits for the data to be acknowledged before closing each interval. The load time measures sending and delivery by the application and excludes the additional wait for the acknowledgments.

The totals below come from one specific run of 11 rounds on `pon0`, `pon0.600` and `pon0.303`. The sum of the load durations serves as the denominator for the goodput in each row. In simultaneous sending, both directions share the same interval.

| TCP mode | Direction | Payload bytes | Repeated bytes | Segments with data | Segments without data | Load time in ns | Goodput in kbit/s |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Sequential | upstream | 360448 | 0 | 253 | 253 | 82798574 | 34826 |
| Sequential | downstream | 360448 | 0 | 253 | 253 | 15217070 | 189496 |
| Simultaneous | upstream | 1441792 | 0 | 1056 | 257 | 100180154 | 115135 |
| Simultaneous | downstream | 1441792 | 0 | 1056 | 193 | 100180154 | 115135 |

Each direction delivered 1,802,240 payload bytes. The field for segments with data includes any repetitions. Segments without data were counted as the difference between the total segments and the segments with payload. The difference between the DMA counters and those of this interval includes other packets, such as ARP, UDP and the opening of the connection. The test does not measure the physical capacity of the link.

The [per-round table](../../openwrt/TCP-MEDICOES-21d1b9a1.csv) reproduces the 44 measurements of the [endpoint record](../../openwrt/TCP-PONTAS-21d1b9a1.txt) in v5 format, cross-referenced with the [traffic](../../openwrt/TCP-TRAFEGO-21d1b9a1.json) and the [four recoveries](../../openwrt/TCP-RETOMADAS-21d1b9a1.zip) from the same run. The TCP measurements of that round were reconstructed from the original console. Previous versions of the endpoint records remain readable and do not provide these counts.

A second run generated the v5 format directly. The payload remained at 1,802,240 bytes per direction, with no retransmissions. The totals of segments without data changed to 559 upstream and 395 downstream. The ten exported files matched the reproduction of this second run byte for byte. Each test has its own row in the [history](ATTEMPTS-21d1b9a1.csv).

The [in-memory test](../../openwrt/gpon/test_tcp_stats.c) rejected 48 inconsistent combinations and four invalid inputs on the PC and on emulated MIPS. The [reproduction test](../../openwrt/gpon/test_replay.py) individually altered the nine counters of each of the 44 measurements and confirmed rejection of the 396 changes. It also injected a consistent retransmission into each measurement and confirmed the rate calculation with the payload bytes.

## GPON-26 · HTTPS access over the LAN during interruptions

The test module applied the [optional filter](../../openwrt/gpon/onu-management.patch) to 120 synthetic IPv4 and ARP frames, in both directions. The check included untagged traffic, VLAN 600 in the frame and tag in metadata, with linear and fragmented data in memory. The filter accepted the 24 controls and rejected the 96 cases of source or destination in the management network, short header or invalid format. The separate MIPS link contains the filter. The passive image kept CRC32 21d1b9a1.

In the first run, the client rejected the certificate's IPv4 identity. Local reproduction with the MIPS generator showed a 16-byte address field for 192.168.58.1. Verification of the IP remains pending. In the second, the client validated the test name, but the read ended before receiving the complete page. The copy of the HTML had permission 0700. After restoring mode 0644 of the original file, the [client](../../openwrt/gpon/vm/guest_https.h) validated the test name, the HTTP 200 response and the 664 bytes on each query. The MIPS server used a temporary certificate for `uf-wifi-ram`, with a direct connection to 192.168.58.1 through the virtual LAN.

| Service failure | Before in ns | During in ns | After in ns |
| --- | ---: | ---: | ---: |
| Signal | 1971124526 | 759702447 | 268881895 |
| Power | 512469707 | 643377780 | 465097675 |
| Isolation | 433862927 | 648377515 | 423130923 |
| Supervision | 406592879 | 546431057 | 472870942 |

Each interval starts before the creation of the client's network namespace and ends after the page is read. It includes LAN configuration, eight UDP datagrams per direction and the HTTPS request. The times depend on QEMU scheduling. The [v6 record](../../openwrt/HTTPS-PONTAS-21d1b9a1.txt) is associated with the [traffic](../../openwrt/HTTPS-TRAFEGO-21d1b9a1.json) and with the [four recoveries](../../openwrt/HTTPS-RETOMADAS-21d1b9a1.zip) from the same run. The 12 samples verify the static page. Authenticated access, continuous availability, isolation on the physical switch, IPv6 and other encapsulations are outside this measurement.

## GPON-26 · Routes before and after the grant

The [IPv4 reader](../../openwrt/gpon/uf_ipv4_route.h) queries the kernel by destination, without specifying the interface or the source. It first queries the data peer and then the DNS. It repeats in reverse order. With the service active, the four responses must indicate the PON interface and the expected address in the main table. The peer is directly connected. The DNS can be direct or use the specified next hop. To confirm the withdrawal, all responses must return `ENETUNREACH` with the complete original query. A read error leaves the result inconclusive.

The first build found two headers called `route_check.h`. The IPv4 reader was renamed to `uf_ipv4_route.h`. The optical lane selection test compiled again and rejected 30 mismatches. The [route test](../../openwrt/gpon/test_route.c) rejected 104 malformed responses and 64 query failures both on the PC and on emulated MIPS. On the PC it also passed with the memory and undefined behavior sanitizers. The [MIPS executable](../../openwrt/gpon/uf-route.c) is produced separately, outside the RAM image.

In three runs, the guest checked the path before and after the 14 DNS queries of each run, including the renewal. During the four failures, it confirmed the absence of routes to both destinations. The [test](../../openwrt/gpon/vm/verify.sh) installed and removed one temporary route at a time through management, first for the peer and then for the DNS. It repeated the sequence before the first grant and in each interruption. In the last two runs the native version of the tool explicitly distinguished these ten mismatches from a read failure. It also accepted the two valid DNS paths and rejected five mismatched configurations.

The test covers IPv4 in the main table of the virtual Linux. Still to be verified are the contracted profile, route selection on the board and the exposure of management and LuCI from the service network. The [preparation guide](../bench/PREPARATION.md) describes the inputs and exit codes.

## GPON-27 · Shared reception across the four interruptions

In the third route test the [simulated receiver](../../openwrt/gpon/vm/guest_ingress.h) prepared a frame of the session in use before each failure. After the withdrawal, it completed the descriptor and waited for the new session before processing the queue. The marker of the previous generation is used only by the test. The controller decides based on the descriptors that were already ready at the change of binding.

* In each failure the receiver rejected a PON probe with the service inactive and passed an Ethernet frame to Linux. It left the delayed PON frame and another Ethernet frame pending.
* After each new grant, normal queue processing dropped the delayed PON frame and delivered the second Ethernet frame to the Linux stack. The two descriptors returned to the ring with no new PON admission in that window.
* The balance was four late drops, in addition to the 60 from the previous binding change test in the same boot, and eight Ethernet frames forwarded to Linux. Delivery at the other end of the LAN, total power interruption and the behavior of the physical DMA are still pending.

The 11 traffic rounds recorded 2515 upstream and 2517 downstream packets on both interfaces and on the DMA, with 352 UDP echoes out of 352. Reprocessing reproduced the five files for traffic, recoveries, queues, scheduler and GMAC. In the [interface export](../../openwrt/gpon/endpoint_history.py), version v3 preserved the v2 data and added four rows checked against the reception counters of the ZIP. v1 contains only the reads from both ends. v2 also records routes and alternative paths.

The test removed, duplicated and changed the version of each of the 28 records of routes, tool execution and reception. The 84 alterations prevented the export without leaving partial files. The check also rejected three combinations of files from different runs. To check the local set of this run, from the repository root, use the command below. The working files of this run are outside the distributed kit.

```sh
p=work/onu-vm/protection
python3 -B scripts/check_backlog.py --pontas-qemu "$p/fib3-checked-endpoints.txt" "$p/fib3.json" "$p/fib3-recoveries.zip"
```

### UDP traffic on the LAN during the PON withdrawal

The [virtual Ethernet pair](../../openwrt/gpon/vm/fixture.c) uses the `uflan0` interface in a separate network namespace. The [test program](../../openwrt/gpon/vm/ip.c) sends data over UDP to the application on `ufpeer0`. Ingress goes through the shared receive ring. The return uses a software link in the guest module. The PON withdrawal keeps LAN processing active. The pause to complete the old descriptor occurs immediately before reactivation.

In each failure there was one measurement before the withdrawal, another without service and the last after the new grant. Each measurement alternated four 64-byte and four 1,472-byte datagrams per direction, with its own marker. Both applications compared the sizes and the content. The twelve 10 ms intervals after the changes ended with no extra datagram on either socket. The binding and the PON reception counters remained equal in the reads surrounding each change.

**Virtual result** — 96 datagrams and 73,728 payload bytes were delivered per direction. The 11 PON rounds in the same run confirmed 352 UDP echoes, 14 DNS queries and the four withdrawals. The LAN samples demonstrate delivery at the observed instants. Continuity between samples, GMAC DMA transmission and the board connectors require their own measurement.

The additional package `REDE-QEMU-21d1b9a1.zip` gathers the six exports of this run, a guide and the `SHA256SUMS` manifest. It has 8,412 bytes and SHA-256 `05d0b404f1b422b1d7c70905f2646aff557c7cd706feb84cdd1236aa2414f201`. A check in a temporary folder confirmed the seven hashes of the manifest and the match of the three network files. The RAM kit remains separate.

The v4 interfaces file contains 84 rows. The checker verifies the position of each change in the log, the sequence of timestamps and the intervals of the IP rounds. Previous versions remain readable with their original coverage. Reprocessing preserved the v3 interface records and reproduced the five other files. The negative test rejected 72 alterations without partial output and three cross-run combinations.

```sh
p=work/onu-vm/protection
python3 -B scripts/check_backlog.py --pontas-qemu "$p/lan1-checked-endpoints.txt" "$p/lan1.json" "$p/lan1-recoveries.zip"
```

## GPON-19 · From the requested profile to the virtual measurement

The [example record sheet](../../openwrt/gpon/exemplo-perfil-olt.json) describes a fictitious OLT. The [checker](../../openwrt/gpon/olt_profile.py) compared the plan with the OMCI sequence, the guest's queue table and the archived readings. The sequence of 13 requests tests the structure of the service and leaves the MIB read partial. It is independent of the messages of the session that produced the measurements. The registration method is a hypothesis of the example. The contracted profile, authentication and the enrollment of the ONU on the physical OLT remain unconfirmed.

On PC and emulated MIPS, the selector in C and the planner in Python agreed on the 22,528 offers of each architecture. These were 16,384 pairs of SIDs, 4,096 VLAN values and 2,048 combinations of position, local queue and Alloc-ID rule. The 1,005 offers accepted in each run agreed on route, position, traffic type and selectors. The tests used the virtual table, without accessing the board registers.

The table uses the reference exports. Round 2 was the first DHCPv4 lease on VLAN 600. The timestamps of the three rounds of the first reservation and of the DNS queries fell between the publication and the stopping of the queues. The next generation started after the stop. The fictitious targets use an MTU of 1,500 bytes, at least 1,000 kbit/s in each direction, no echo loss and p95 RTT of up to 300,000 µs. The test compares the original integers before rounding the rates.

| Simulated OLT profile | Result |
| --- | ---: |
| Blank fields in the template | 37 |
| OMCI requests in the plan | 13 |
| Rows read and available in the MIB | 1 of 10 |
| Expected and observed route | 2 and 2 |
| T-CONT position | 17 |
| Simulated upstream physical queue | 75 |
| Downstream selector | 2 |
| Generation | 9 |
| DHCPv4 round | 2 |
| DNS queries | 4 |
| IPv4 MTU in bytes | 1500 |
| UDP echoes lost and sent | 0 of 32 |
| RTT p95 in ns | 98144 |
| TCP bytes per direction | 32768 |
| Upstream in ns | 8717362 |
| Downstream in ns | 1194862 |

In a separate check, the PC reread three header and console pairs from previous runs. A relative path with `..` prevented the initial comparison with the header's absolute path. After resolving the path, each pair reproduced its own files for traffic, queues and recoveries. The checker rejected the six crossed combinations. The times vary between runs, even when the generation number repeats.

## GPON-17 and GPON-18 · Management SID control

The [new scheduler record](../../openwrt/AGENDADOR-OMCC-21d1b9a1.txt) preserves the four generations and the data totals of the previous version. It adds the transitions observed on the virtual switch and the independent feedback from the TX engine. The [RX2 adapter](../../openwrt/gpon/rtl9607c_rx2.c) requires a command source and an independent read of admission and idleness. In the simulation, management SID 64 shares the control word with data SIDs 87 and 88.

| Management SID control | Total |
| --- | ---: |
| Configurations rejected before the reservation | 11 |
| Queue conflicts rejected | 1 |
| Openings in the SID selector | 30 |
| Closings in the SID selector | 30 |
| Data commands with the management SID active | 188 |
| Data commands with the management SID inactive | 15 |
| Data commands with no effect | 1 |
| TX control rejections | 12 |
| TX control interrupts | 6 |
| Failures with TX active | 4 |
| Reservations held until confirmation | 2 |
| Openings confirmed by the engine | 29 |
| Closings confirmed by the engine | 29 |

The simulator accepted an opening in the register without admitting the channel in the engine. This explains the 30 cycles of the bit and the 29 of the engine. In two cases of uncertain stop, the controller held the reservation until the independent confirmation. On the data channel there were 203 commands, of which 202 changed the admission. A data write with no effect was injected separately. The 101 openings and the 101 closings preserved the management bit.

The [in-memory test](../../openwrt/gpon/test_qmap.c) went through 128 SIDs and 32 T-CONT positions per architecture. On the PC and on emulated MIPS, 4,064 combinations admitted the route and 32 were rejected for reaching special queue 127. The test also identified 12 conflicts, 46 access or readback failures and two writes with no effect. On the PC, the run with Clang passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer.

### Incidents during validation

1. In the first run, the DHCP client lost the lease before the expected renewal. The guest failed. The two repetitions renewed the address with no change in the deadlines. The initial cause remains open. The diagnosis identified one unicast request and three broadcast ones before the initial loss. With five complete records, the client sequence matched the server's observations. The removal, duplication and individual alteration of the seven client messages in the third run produced 21 rejections.
2. The second run ended the guest successfully. The checker expected 192 writes with the SID active and observed 188. The estimate used only the first scheduler milestone. The third run measured the writes in both states and compared the sum with the data transitions and the discarded write.
3. An incompatible version test left the marker intact while looking for the previous version. The test now reads the version present before changing it. The 48 reproduction tests passed. The nine exports of the third run matched byte for byte on reproduction. The comparison with the fictitious OLT profile accepted four original header and console pairs and rejected the 12 swapped pairs.

The test included 14 responses scheduled on the OMCC and 84 descriptors in each direction in the inventory. The map, the identifiers, the electrical function of the bit and the physical reservation of the queue still require confirmation on the board revision. The passive image remained with CRC32 `21d1b9a1`.

## GPON-28 · Wi-Fi record check

The [Wi-Fi checker](../../openwrt/wifi_record.py) reads only the local file and the RAM image reference. The [fictitious example](../../openwrt/gpon/exemplo-wifi.json) separates the AP with a LAN from the WDS repeater without a cable. In both modes there are three phases with confirmation of association, external DHCP, DNS and traffic from the same client. The interruption runs from the drop to the return of the link or of the AP. The resumption runs from that return to the confirmation of both directions. The unit of the four counters is the test packet.

| Fictitious Wi-Fi | Phase | Limit (ms) | Interruption (ms) | Resumption (ms) | Received upstream | Lost upstream | Received downstream | Lost downstream |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| AP | Initial | 5000 | — | — | 64 | 0 | 64 | 0 |
| AP | After the link | 5000 | 2000 | 1500 | 64 | 0 | 63 | 1 |
| AP | After the AP | 5000 | 3000 | 2200 | 64 | 0 | 64 | 0 |
| WDS | Initial | 5000 | — | — | 64 | 0 | 64 | 0 |
| WDS | After the link | 5000 | 2000 | 2150 | 63 | 1 | 63 | 1 |
| WDS | After the AP | 5000 | 3000 | 2850 | 62 | 2 | 64 | 0 |

The [11 tests](../../openwrt/test_wifi_record.py) checked the scope decision, the binding to the image, the order of the phases, the losses, the two forms of resumption and the restoration of the powered-off radio. A justified waiver produces an empty list of tests. An undefined scope remains pending. The limit of 5,000 ms is fictitious. The file does not prove radio association, WDS support or the decision to include Wi-Fi in the delivery.

## GPON-29 · Recorded attempts

The [history of this round](ATTEMPTS-21d1b9a1.csv) contains 283 records for the 29 items. The [matrix by item, version and environment](MATRIX-21d1b9a1.csv) keeps the failures alongside the successful repetitions. The 238 passes are limited to the simulated conditions. The five inconclusive checks on the PC need identification of the transceiver, confirmation of the OLT profile, assembly of the bench and definition of the scope of the additional authentication and of the radio.

| Test environment | Passed | Failed | Inconclusive | Not applicable |
| --- | ---: | ---: | ---: | ---: |
| PC | 110 | 24 | 5 | 0 |
| Emulated MIPS | 39 | 0 | 0 | 0 |
| QEMU | 89 | 16 | 0 | 0 |

In the first QEMU run, the read of `onu_binding` returned `EBUSY` during the address change. The [driver](../../openwrt/gpon/rtl9607c_onu.c) uses a single attempt to get the RTNL lock to avoid waiting for the removal of the interface during the sysfs read. The sequence stopped. No data from that partial run entered the traffic, queue or recovery files.

The [guest reader](../../openwrt/gpon/vm/guest_status.h) now repeats only the first read of predetermined state attributes when it receives `EBUSY` with no data. It allows up to ten attempts at 10 ms intervals. The [in-memory test](../../openwrt/gpon/test_guest_status.c) confirmed the limit and the rejection of lines that are incomplete, empty, multiple or contain null bytes. An error opening or closing the file also ends the query. The content and generation comparisons remain mandatory. No write or diagnostic operation is repeated.

The [template of the 29 items](../planning/ATTEMPTS.csv) contains the acceptance criteria and the expected data. The result fields are empty. The [checker](../../scripts/check_backlog.py) keeps the totals separate by environment and result. An attempt passed in simulation does not close a physical requirement.

### Preservation of the QEMU records

The external redirection of a new run replaced the temporary log of a previous test before the [program](../../openwrt/gpon/test_vm.py) rejected the repeated output paths. The previous console was not recovered. The comparison of the preserved JSON and ZIP, from version `bd2e7550`, confirmed the binding and the 11 rounds with 352 UDP echoes. That data is not included in the measurements of the current version.

The `--capture` option creates an exclusive folder for `host.log` and `console.log`. The latter file remains available even if the test stops before the export. [Reprocessing](../../openwrt/gpon/test_replay.py) requires the guest to have completed, the original path and the CRC of the verified image. Both files stay on the PC, outside the kit. Use new paths for each run and avoid redirecting output over an existing file.

In the repetition prior to the OMCI matrix, the six files generated by `--replay` matched the original outputs byte for byte. Four attempts with repeated destinations or incompatible options preserved the records. The check also rejected 11 alterations of the TX management summary and a previous console, without generating partial outputs.

## GPON-18 and GPON-24 · State of the data engines by SID

The [optional reader](../../openwrt/gpon/rtl9607c_data_feedback.h) verifies the route of the reservation, reads one GMAC word with the two SIDs and the four engine signals, and queries the reservation again. The sample is delivered only when the two reads of session, revision, generation and route match within the deadline. The scheduler also checks the T-CONT association and the switch selectors. The encryption state still requires an independent read of the GEM.

On the PC and on emulated MIPS, the [test](../../openwrt/gpon/test_rx_ring.c) checked 128 × 128 pairs of SIDs per architecture, with 16 combinations of signals and 16 of polarities. There were 4,194,304 valid reads and 229,376 rejections when changing one of the 14 identification bits. The test also rejected 23 invalid inputs, five failed reads and 38 failures in the two reservation queries. The outputs remained intact on errors. The test passed on the PC with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer.

The [guest](../../openwrt/gpon/vm/guest_data_feedback.h) used the integrated reader in the resumptions after power loss, isolation and supervision. The first run rejected eight profiles and 16 failures per resumption in each of the two queries, queues and GEM. In the second, the guest also varied the four signals with the service active and after the stop, before removing the tables. In each resumption it accepted the four occupancy states with RX and TX open and rejected the 12 states without full admission. After the stop, it accepted only both engines closed and idle. The other 15 states kept the previous output.

The [scheduler record v3](../../openwrt/AGENDADOR-DADOS-21d1b9a1.txt) belongs to the second run. It preserves the four generations and the totals of the previous tables. The reservation interrupted before the first write was also returned. That is why there were four returns for three complete cycles. The check of the nine outputs and the reproduction into new files matched the capture byte for byte.

| Data engine feedback | Total |
| --- | ---: |
| Scheduler profiles rejected | 24 |
| Requests with old binding rejected | 7 |
| Contention rejections | 1 |
| Reservations interrupted before the write | 1 |
| Reservations obtained | 4 |
| Reservations returned | 4 |
| Services with GEM read | 3 |
| Engine read profiles rejected | 8 |
| Failures in the queue query | 48 |
| Failures in the GEM query | 48 |
| Cycles with RX and TX observed | 3 |
| States rejected after stop | 45 |
| Idle states confirmed | 3 |
| States accepted with the service active | 12 |
| States rejected due to loss of admission | 36 |

The profile uses a fictitious address and a five-second limit exclusive to QEMU. The board revision still requires evidence of atomic read, signal mapping, collection duration and persistence of the identifications until the return. The passive RAM kept CRC32 `21d1b9a1`.

## GPON-17, GPON-18 and GPON-27 · Waiting for the data queues to stop

The [scheduler](../../openwrt/gpon/rtl9607c_qmap.h) allows waiting for accesses to end with a deadline counted from before closing TX and RX. Each of the two commands is attempted once. If both engines are already idle, the routine finishes without waiting. If there is activity, it requires two consecutive idle reads separated by the configured interval. On each read it checks the generation, the route, the admission, the T-CONT association and the switch selectors. The provider checks the stop again before removing the tables.

In the [test](../../openwrt/gpon/test_qmap.c) of each architecture, PC and emulated MIPS, 2,048 RX and TX sequences and 84 checks at the deadline limit passed. There were 42 query failures, 39 incomplete reads, five invalid profiles, 26 changes during observation, six interrupts of the wait, ten vetoes by the protection and two cases of persistent or late activity. A query error, including `-EBUSY`, prevents the return. The test on the PC also passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer.

The [guest](../../openwrt/gpon/vm/guest_data_feedback.h) simulated RX delay, TX delay and activity in both directions in three stops. In the third, one read indicated idle before the activity returned. The reservation and the allocation and port entries remained present during the 13 observations. The [v4 history](../../openwrt/AGENDADOR-PARADA-21d1b9a1.txt) preserves the previous totals and adds the table below. Each cycle starts with one read and adds one per interval. Of the seven idle reads, six formed the three final pairs.

| Data queue stop | Total |
| --- | ---: |
| Profiles with invalid deadlines rejected | 5 |
| Stops with waiting | 3 |
| Reads with RX or TX busy | 6 |
| Reads with both idle | 7 |
| Wait intervals | 10 |
| Returns to activity after idle | 1 |

The 1 ms interval and the 5 s deadline are exclusive to the guest. With both parameters at zero, the check remains immediate. The wait must fit within the current supervision window or occur with the lane turned off. The deadline prevents accepting late samples and does not interrupt a hung call. It remains to measure the times and correlate the bits with the last DMA access of the board. The CRC32 of the passive image remained `21d1b9a1`.

## GPON-18 · Queue scheduler on QEMU

### GPON-18, GPON-19 and GPON-24 · Binding of the scheduler to the controller

The [optional adapter](../../openwrt/gpon/rtl9607c_rx2.c) connects the RX2 reservation to the lower device and to the switch map. Before preparing the power, it validates the whole table and copies the routes and the selector pairs. The controller receives the reservation, publication, stop and return operations and the two queue and GEM readers. The device provides arbitration, observation of the engines, downstream admission and the independent GEM indication.

On the PC and on emulated MIPS, the [reservation test](../../openwrt/gpon/test_qmap.c) exercised contention with no effect and the loss of validity of the offer before and after the reservation. In each architecture, two failures on reserving, three on returning before the write, three on returning after the restore, one write with no effect and one quarantined withdrawal prevented reuse. On the PC, the queue and GEM tests passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer. The MIPS build resolved the reference to `uf_rx2_attach_queues` in the optional object. The RAM image kept 4,138,919 bytes and CRC `21d1b9a1`.

The first build of the [comparator in C](../../openwrt/gpon/test_queue_profile.c) stopped because the test's alternative device was unused. The fixed version requires each route to reject that device. On both architectures, the three routes and the twelve selector fields matched the [fictitious profile](../../openwrt/gpon/vm/queue-profile.json). The [file comparator](../../openwrt/gpon/queue_profile.py) also verifies the inactive routes, the generation and the draining of the cycle. For the generation 9 data, it identified route 2, upstream queue 75 and downstream selector 2.

Two isolated QEMU runs completed the test. In each one, the [virtual device](../../openwrt/gpon/vm/fixture.c) confirmed the following summary before releasing the controller.

```text
queueowner=v1 invalid=24 stale=7 busy=1 aborted=1 claims=4 drops=4 gem=3
```

- The 24 invalid configurations were rejected without requesting power or writing to the queues. One altered offer and six publication or stop requests with an old generation were rejected.
- One contention did not obtain a reservation. The read failure prior to the first write returned the first reservation without changing the selectors.
- The other three reservations corresponded to the resumptions after power loss, isolation failure and supervision expiry. Each one had GEM confirmation and return of the selectors. A mismatch induced in the TX GEM ended the last service.
- The bus total remained at 1,218 writes, 101 TX openings and 101 closings and 254 restores. Each run completed 11 IP rounds, 352 UDP echoes without loss, 14 DNS queries and four recoveries from O5.

[Reprocessing](../../openwrt/gpon/test_vm.py) reproduced the six exports of each capture byte for byte. Twelve alterations of the summary and a previous console without the evidence were rejected before the export. The totals record the behavior of the guest. The board still lacks a qualified queue profile, activity signals and GEM reader. The laboratory OLT still needs identification and authorization.

### Operations on the simulated bus

The [adapter](../../openwrt/gpon/rtl9607c_qmap.h) checks whether the upstream queue belongs only to the authorized T-CONT in the group of eight. Before opening TX, it confirms the opening of RX. On withdrawal of the service, it verifies the stop and returns the two selectors in reverse order. The [virtual switch](../../openwrt/gpon/vm/guest_qmap.h) checks the complete values of each register, including the neighboring fields.

On the PC and on emulated MIPS, the [scheduler test](../../openwrt/gpon/test_qmap.c) completed 16,256 cycles per architecture. In each one, it rejected 128 uses of special queue 127, simulated 471 access failures and six writes with no effect. There were 25 rejections before the first write, nine reuse blocks and 13 incomplete reads that preserved the destination content.

QEMU detected 12 read failures and six mismatches during supervision. They affected the two selectors, TX admission, T-CONT enablement and missing or duplicated ownership of the queue. Four tests interrupted the publication of the service. The first applied the RX command before returning an error. The second expired the grant after opening RX. The third applied the TX command before returning an error. The fourth accepted the TX command without changing the register.

The [scheduler record](../../openwrt/AGENDADOR-21d1b9a1.txt) tracks four moments of the service. The last read still includes the reservation in use by generation 254. That reservation and the following three were returned by shutdown.

| Active generation | Cumulative installations | Reservations returned |
| ---: | ---: | ---: |
| 7 | 5 | 4 |
| 11 | 8 | 8 |
| 12 | 9 | 9 |
| 254 | 97 | 250 |

| Writes to the selectors and to admission | TX openings | TX closings | Returns |
| ---: | ---: | ---: | ---: |
| 1218 | 101 | 101 | 254 |

The test installed the service 100 times. The additional opening came from the TX command applied before the error. Each opening had a closing. The 254 reservations required four writes per reservation to program and return the two selectors. The 202 admission changes made up the 1,218 effective writes.

The first two runs failed the check of the totals by the PC. The third measured the four generations and detected a kernel warning after the module was removed. The shutdown check still assumed four activations in the final phase. With the recovery after the supervision deadline, there are five. The [test module](../../openwrt/gpon/vm/fixture.c) requires 22 confirmations, six registration batches and 31 basic OMCI responses outside the repetition tests. The fourth run went through the removal without triggering `TAINT_WARN`. The guest's Linux 7.3 kernel also flagged the deprecated use of `system_wq` in the supervision timer. That warning is independent of the shutdown counters.

The `--scheduler` option of the [test](../../openwrt/gpon/test_vm.py) exports the five measurement lines and the image identification. The check requires each read in the corresponding phase, including when the file is not requested. Old consoles without this data remain as history. The new read of the console reproduced the scheduler, GMAC, queue, traffic and recovery files.

The adapter was compiled separately for MIPS and exercised in the guest with simulated registers. The RAM image remains without an associated physical scheduler. The board revision still needs confirmation of the selectors, admission, queue ownership and engine stop signals.

## GPON-18 and GPON-24 · Reservation record

The [queue capture](../../openwrt/gpon/exemplo-filas.json) came from the virtual device during session 2, revision 4, generation 9. The [comparator](../../openwrt/queue_routes.py) selected the second of the three routes by the offer and the binding. The `v3` format tracks the activity per direction in the six observations. The previous `v2` format is still accepted for the sequence and the admission, with `drenagem_conferida` equal to `false`.

| Stage | RX and TX admission | RX engine | TX engine | Instant on the guest monotonic clock in ns |
| --- | --- | --- | --- | ---: |
| Reservation | Closed | Idle | Idle | 80985195846 |
| Programming | Closed | Idle | Idle | 80985324276 |
| Check | Closed | Idle | Idle | 80985360838 |
| Publication | Open | Idle | Idle | 80985374757 |
| Supervision | Open | Idle | Idle | 147684791399 |
| Stop | Closed | Idle | Idle | 147685712959 |

Each read describes the instant of the observation. An idle engine in the sample does not mean absence of traffic throughout the interval. The records of the first three rounds and of the DNS queries on the `pon0`, `pon0.600` and `pon0.303` interfaces fell between the opening and the stop. Generation 10 started its traffic tests after generation 9 stopped.

## GPON-03 and GPON-27 · Supervision compatibility

On QEMU's Linux 7.3, the supervisor timer now uses `system_percpu_wq`. The first repetition used a version condition in the controller itself. The second used the [compatibility header](../../openwrt/gpon/vm/guest_workqueue.h) only in the build of the guest transport. Both completed the four recoveries without the deprecated queue warning and reproduced the same scheduling record. In each run, the 11 virtual rounds delivered 352 UDP echoes without loss and 14 DNS queries.

Three attempts to keep the adaptation in the shared sources produced candidates with CRC32 `07e9053e`, `1675ad84` and `78637b8f`. The byte-for-byte comparison rejected all of them. The values identify only the temporary files, and the history reference remains `21d1b9a1`. The final version restricts the adaptation to QEMU. Rebuilding with Linux 6.18.68 for MIPS reproduced the published image, the DTB and the manifest.

On the PC, reprocessing a QEMU capture rejected five omissions, five duplications, five shifts to another phase and five value changes. It also rejected two consoles with a shutdown failure. In the 22 cases, the test confirmed that no GMAC or scheduler counter file was created.

## GPON-23 · OMCI inventory through the guest DMA

On 23 December 2026, the [guest](../../openwrt/gpon/vm/guest_mib.h) opened session 180 after shutting down the service due to a GEM mismatch. It was the 88th automatic entry into O5 in the round. The scenario kept the 81 OMCC failure tests and the four previous recoveries. The initial counters were 56 on RX and 39 on TX.

The guest sent the [42 example requests](../../openwrt/gpon/exemplo-sequencia-omci.json) through the virtual RX2 ring, with interrupt, NAPI and TX completion. It repeated each request with the same identifier and compared the responses byte for byte. The repetitions preserved the MIB, the revision, the session and the number of changes. The ten basic rows, eleven extended rows and eleven direct reads added up to 368 attribute bytes checked against [fictitious values](../../openwrt/gpon/vm/guest_mib_values.h). The sequence applied eight changes, including the MIB reset.

The [matrix of 42 requests](../../openwrt/OMCI-21d1b9a1.csv) contains only metadata. Each row of the table below shows the counters after the last repetition of the range and the longest times observed in each pass. The repetition time includes checking the first response. The duration in the guest depends on virtual machine scheduling and does not determine an OLT's deadline.

| OMCI requests | Revision | MIB sync | RX | TX | Max. initial in µs | Max. repetition in µs |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1–11 | 2 | 0 | 78 | 61 | 903 | 536 |
| 12–17 | 2 | 0 | 90 | 73 | 736 | 509 |
| 18–21 | 6 | 4 | 98 | 81 | 522 | 416 |
| 22–25 | 6 | 4 | 106 | 89 | 507 | 438 |
| 26–37 | 6 | 4 | 130 | 113 | 434 | 440 |
| 38–40 | 9 | 7 | 136 | 119 | 482 | 374 |
| 41–42 | 10 | 0 | 140 | 123 | 476 | 435 |

On the PC and on emulated MIPS, the [channel test](../../openwrt/gpon/test_omci_sequence.h) compared 237 bytes per pass between 21 inventory rows and 21 direct reads. In each architecture, 15 clock scenarios covered the two priorities of the basic format and the extended format. A read 1 ns before 60 s preserved the inventory. At the limit, 1 ns after or with the clock going backwards, the read required a new inventory. The identical repetition, the identifier conflict and the format change did not renew the deadline.

The [matrix checker](../../openwrt/gpon/omci_history.py) verifies the sequence, the masks, the lengths, the counters and the eight expected changes. With `--console`, it also compares the session and the times of each request with the capture. Reprocessing reproduced the seven exports byte for byte. Validation rejected 588 field alterations, 42 deletions and 42 duplications. Four incomplete or mismatched captures and one previous capture without the attribute count were rejected before creating any output file.

```sh
python3 -B openwrt/gpon/omci_history.py openwrt/OMCI-21d1b9a1.csv
```

The bench still needs to confirm the physical queues, the times, the classes and the attributes required by the authorized OLT. The roadmap is in [PREPARATION.md](../bench/PREPARATION.md).

## GPON-16 · Inventory descriptors on the virtual GMAC

The [record of 168 descriptors](../../openwrt/DESCRITORES-21d1b9a1.json) comes from the first round completed with the [guest observer](../../openwrt/gpon/vm/guest_descriptors.h). The test repeated the plan of session 180. The CSV of the previous section preserves the times of an earlier round. The check of the lengths used the CSV generated in the observer's own run.

Before the first message, the guest read the RX configuration twice and compared the base, the eight positions, the 2,048-byte stride and the two-byte offset with the reserved memory. On TX, queue 4 and query value 1 came from the driver's plan. The ring had 16 positions. The scenario used management GEM 427 and SID 64.

Each request has four consecutive records. The first pair shows the request and the response. The second shows the repetition and its response. The observer read the control words before and after the change of ownership. The ten constant words were compared at each change and recorded once on the console. The [decoder](../../openwrt/gpon/descriptor_history.py) reconstituted the records and checked the lengths, the index sequence, the ring limits and the SID. The JSON omits DMA addresses and frame content.

| OMCI ring | Format | Samples | OMCI bytes | First index | Last index | Ring wraps |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| RX | Basic | 40 | 1920 | 0 | 1 | 4 |
| RX | Extended | 44 | 688 | 4 | 3 | 6 |
| TX | Basic | 40 | 1920 | 2 | 3 | 1 |
| TX | Extended | 44 | 1334 | 14 | 5 | 4 |

The formats are interleaved. The initial and final indexes refer to the first and last occurrence of each format. On the PC, the check of the guest rules rejected 1,792 single-bit alterations in eight sets of control words, combining direction, format and final or intermediate position. The [generic comparator](../../openwrt/omci_descriptors.py) accepted the 168 samples. The test does not yet prove the control fields, the FCS or the routing of the board.

```sh
python3 -B openwrt/offline.py --descritores-omci openwrt/DESCRITORES-21d1b9a1.json --json
```

In the first build, copying the observer header to the module's temporary directory was missing. The file list was fixed. One reprocessing test still expected the previous call of the exporter. After the update, the tests confirmed the reading of captures with and without descriptors. The run with the new block reproduced the eight outputs byte for byte and rejected eight conflicts of destinations and options. The checker rejected 684 deletions, duplications or field alterations in the control block. Three corrupted blocks and a descriptor request for a previous capture were rejected without partial files.

## GPON-12, 15, 20, 21 and 27 · From loss of signal to resumption

Two QEMU runs completed the loss and return sequence. The [signal record](../../openwrt/SINAL-21d1b9a1.json), the [traffic](../../openwrt/SINAL-TRAFEGO-21d1b9a1.json) and the [four recoveries](../../openwrt/SINAL-RETOMADAS-21d1b9a1.zip) of this section come from the second run. The [observer](../../openwrt/gpon/vm/guest_signal.h) recorded 13 events and five superframe reads. The acknowledgment cleared the PON pending item and preserved the LAN one. The history recorded one delta read per direction.

| QEMU interval | Duration in ns |
| --- | ---: |
| LOS to selective acknowledgment | 79400 |
| LOS to inhibit | 169464 |
| LOS to cutoff | 199332 |
| LOS to stop | 1514814 |
| O2 to O5 | 777453 |
| O5 to service | 2743945 |
| Start of interruption to network ready | 10123425893 |

The [virtual clock check](../../openwrt/gpon/signal_history.py) placed the route withdrawal between the stop and the restart request. Generation 12 entered service before the network became ready. The network interval includes preparing the failure, waiting for the script and reconfiguring IPv4. The other intervals measure internal guest events. None of them defines a hardware limit.

The [ONU example](../../openwrt/gpon/exemplo-serie-onu.json) and the [meter example](../../openwrt/gpon/exemplo-serie-medidor.json) use fictitious powers, measurement clocks, optical return instant and tolerances. The [comparator](../../openwrt/gpon/optical_series.py) considers the uncertainty at each end of the window and adds the power uncertainty to the absolute deviation of each pair. The commands are in the [preparation guide](../bench/PREPARATION.md).

| Simulated pair | Phase | Maximum RX error in dB | Maximum TX error in dB |
| ---: | --- | ---: | ---: |
| 1 | before | 0.3 | 0.2 |
| 2 | before | 0.2 | 0.2 |
| 3 | after | 0.3 | 0.1 |
| 4 | after | 0.4 | 0.3 |

Reprocessing the nine outputs preserved all the bytes. The checker rejected 101 alterations in the events, including omissions, duplications and inversions, without leaving partial outputs. It also rejected three combinations of rounds, ten conflicts of options and destinations and the signal export from a capture without those events. That old capture reproduced the eight original files.

### GPON-20 · Range and duration of the meter reads

The [public template](../../openwrt/gpon/instrumento.json) leaves 29 values blank. The [simulated record sheet](../../openwrt/gpon/exemplo-instrumento.json) uses fictitious dates, identifiers, measurement ranges and durations. The range margin is the smallest distance from the power interval, including the uncertainty, to an end of the instrument's range. The time margin subtracts the declared minimum from the shortest guaranteed duration. Each of the four 10,000 ns windows lost 10 ns at each end in the calculation of the guaranteed duration.

| Fictitious meter | Range margin in dB | Shortest guaranteed window in ns | Declared minimum in ns | Time margin in ns |
| --- | ---: | ---: | ---: | ---: |
| RX | 0.4 | 9980 | 9500 | 480 |
| TX | 0.1 | 9980 | 9900 | 80 |

On the PC, each power limit varied from −8 to +8 thousandths of a dB around the interval of the reads. The required duration varied from −8 to +8 ns around the guaranteed window. The independent integer calculation agreed with the 4,913 combinations per direction. Of the 729 combinations within the limits per direction, all reproduced the expected margins. The other 4,184 remained pending, with no aggregate results. These values describe the comparison with a fictitious instrument. Still missing are the real instrument, its documentation and the confirmed bench procedure.

## Local validation

| Environment | Result |
| --- | --- |
| RAM image | Identical rebuild with `bash openwrt/build.sh --recheck`. MIPS kernel of 9,277,952 bytes, 459 entries in the initramfs and DTB of 9,511 bytes. The tree's compiler still emits the inherited `unit_address_vs_reg` warning at `/soc`. |
| PC | 432 tests in the full suite and 410 in the quick one, with cases in common. Both suites include 14 protection tests and the reading of previous formats. |
| Backlog | 44 checker tests passed. The [list of open items](../planning/BACKLOG.md#pendencias) organizes the 29 items into 16 dependency levels. The check rejected 87 individual changes of presence, repetition and priority. Each query by ID reproduced the pending work and the acceptance criterion. The table of inconclusive open items was compared with the IDs of the history and with the direct dependencies of the items. The check detects differences in the most recent date of each item and in the total number of attempts in the backlog. The matrix by item matches the count of attempts by environment and version. The 30 tables of history, OLT profile, GEM engine reads, fictitious Wi-Fi, pin reservations, GMAC, GMAC shutdown, admission, RX2 binding, association with the state client, IRQ reopening, independent RX2 feedback, TX feedback by SID, scheduler, management SID, data engine feedback, queue stop, protection, queues, traffic, TCP counters, HTTPS requests, interruptions, counters, inventory, OMCI descriptors, signal events, fictitious power and meter margins were compared with the exported values, including units and order of the rounds. Both suites include 27 tests of the OLT profile, ten tests of the map, 28 tests of the comparison of optical series and of the instrument and 64 tests of export recovery and of the virtual histories of the network interfaces, GEM state, reception, reset, I²C, GPIO, IRQ, scheduler, admission and DMA stop. The check included the 20 columns of the CSV, the linking of the 29 items to the seven stages, the dependencies and the local links of the backlog. The kernel identification was also compared with the report and the three simulated reads. |
| Memory | Fifteen tests in C, including calibration, GPIO, IRQ, GMAC ring, scheduler and state reader, passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer on the PC, with read-only sources and isolated network. |
| PC and emulated MIPS | The [shared test](../../openwrt/gpon/test_shared.py) checked the queues and the rings, 30 I²C route failures, 644 invalid profile application counts and the OMCI sequences of 13 and 42 requests. Each architecture tested 12 orders of creation and removal and 20 expected rejections. |
| MIPS on isolated network | 38 tests of Wi-Fi, GPON, VLAN and LuCI. The virtual bridge delivered per run 480 sequential frames, 1,920 in the set of per-pair tests and 4,800 with the concurrent senders, without copies to the PON. The AP's Ethernet pair represents the bridge. There was no measurement of the radio. |
| QEMU | The [test](../../openwrt/gpon/test_vm.py) ended with `UF_ONU_VM_OK`. Reprocessing the record reproduced exactly the queue and traffic records and the recovery ZIP. The checker rejected the absence, the duplication and an alteration of the RX preparation confirmation line, as well as three incomplete versions of the binding. |
| Kit | Two generations produced identical files. After extraction, the 66 files, the manifest, the individual comparisons, the complete series and the kit examples were checked. The comparison with the previous series rejected the ZIP replacement. The kit detected improper occupancy on RX and on TX at the stop and accepted the previous record without attesting to draining. |

### Recovery and management counters

The [comparator](../../openwrt/offline.py) reports the change in accepted requests and completed responses up to the failure and during the resumption. The cumulative difference between these counters does not measure how many descriptors are pending. An individual record may have a different payload. The test of two requests and two responses per resumption applies to the programmed QEMU sequence.

| Failure | Requests up to the failure | Responses completed up to the failure | Requests in the resumption | Responses in the resumption |
| --- | ---: | ---: | ---: | ---: |
| Signal | 1 | 0 | 2 | 2 |
| Power | 1 | 0 | 2 | 2 |
| Isolation | 0 | 0 | 2 | 2 |
| Supervision deadline | 1 | 0 | 2 | 2 |

The guest delays one response in three of the four tests and invalidates the previous completion after the withdrawal. In each resumption, it programs the T-CONT and creates the GEM. The series confirms that no new full-queue blocks, old management drops, interrupt recoveries, expirations, TO1 timeouts or IRQ failures appeared during those windows. The test also verifies that completed responses never exceed accepted requests in the guest records.

| Simulated failure | Rounds | Session | Generation | Closing in ms | Resumption in s |
| --- | --- | --- | --- | ---: | ---: |
| Signal | 6 → 7 | 130 → 131 | 11 → 12 | 2.330 | 9.531 |
| Power | 8 → 9 | 131 → 132 | 250 → 251 | 1.869 | 10.545 |
| Isolation | 9 → 10 | 132 → 133 | 251 → 252 | 2.289 | 11.177 |
| Supervision deadline | 10 → 11 | 133 → 134 | 252 → 253 | 2.324 | 10.196 |

The intervals start at the failure request. Closing ends when the interface becomes inactive and resumption ends after the 1,472-byte UDP exchange. In each failure there was one pending TX data descriptor, one frame dropped without service and one residual IPv4 address. The new generation waited for the address to be removed.

### Traffic in the guest

The 11 rounds delivered 352 of 352 UDP echoes of 1,024 bytes. The test confirmed eight DHCP leases on VLAN 600, 14 DNS queries and IPv4 MTU of 1,500 bytes. In each direction, the guest transferred 32,768 bytes in the sequential TCP test and 26,624 UDP bytes and 131,072 TCP bytes in the simultaneous tests.

| Round | Interface | Session / generation | DNS | Echo p50 in ms | Echo p95 in ms | Simultaneous UDP per direction in Mbit/s | Simultaneous TCP per direction in Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0.040 | 0.100 | 96.153 | 135.643 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0.046 | 0.098 | 27.899 | 151.581 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0.049 | 0.105 | 92.496 | 136.516 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0.046 | 0.157 | 76.017 | 120.226 |
| 5 | `pon0` | 2 / 10 | 1 | 0.046 | 0.118 | 14.240 | 116.352 |
| 6 | `pon0.600` | 130 / 11 | 1 | 0.049 | 0.150 | 92.795 | 128.227 |
| 7 | `pon0.600` | 131 / 12 | 1 | 0.049 | 0.116 | 16.371 | 94.694 |
| 8 | `pon0.600` | 131 / 250 | 1 | 0.046 | 0.122 | 17.458 | 97.443 |
| 9 | `pon0.600` | 132 / 251 | 1 | 0.112 | 0.501 | 24.913 | 130.778 |
| 10 | `pon0.600` | 133 / 252 | 1 | 0.048 | 0.192 | 9.263 | 111.223 |
| 11 | `pon0.600` | 134 / 253 | 1 | 0.049 | 0.108 | 27.069 | 127.607 |

The times include virtual machine scheduling and the peer's response. They do not estimate the latency or capacity of the fiber.

### Virtual bridge resumption

The [isolated test](../../openwrt/test_bridge.py) passed three times with the same image. The table shows the median of each time from the command to reactivate the interface. The simultaneous exchange ends when the test receives a 1,514-byte frame in each direction.

| Interface | Forwarding in ms | DHCP in ms | Simultaneous exchange in ms |
| --- | ---: | ---: | ---: |
| lan1 | 4.662 | 27.063 | 27.121 |
| lan2 | 4.704 | 24.545 | 24.591 |
| lan3 | 4.627 | 21.758 | 21.800 |
| lan4 | 2.556 | 21.873 | 21.976 |
| ap0 | 4.399 | 20.288 | 20.335 |

### Concurrent traffic during the drops

Each active interface sent 48 frames to **each one** of the others. A barrier synchronized the senders in four bursts. The test verified the bytes and the order per path, rejected extra copies and kept listening on `pon0` and on the disabled interface. It also checked the packet, byte, error and drop counters at both ends of each active virtual pair. The counters include other protocols, so they serve as a floor for packets and bytes. The exact count uses the test frames.

| State | Paths | Frames | Bytes per port and direction | 1st test in ms | 2º em ms | 3º em ms | Median in Mbit/s per port and direction |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Before the drops | 20 | 960 | 131,072 | 5.238 | 5.140 | 5.440 | 200.2 |
| lan1 down | 12 | 576 | 98,304 | 3.195 | 3.596 | 4.121 | 218.7 |
| lan2 down | 12 | 576 | 98,304 | 4.966 | 3.809 | 4.501 | 174.7 |
| lan3 down | 12 | 576 | 98,304 | 3.896 | 4.278 | 3.775 | 201.8 |
| lan4 down | 12 | 576 | 98,304 | 3.375 | 5.092 | 4.008 | 196.2 |
| ap0 down | 12 | 576 | 98,304 | 4.872 | 3.499 | 2.777 | 224.8 |
| After the resumptions | 20 | 960 | 131,072 | 5.306 | 6.374 | 5.835 | 179.7 |

Each run delivered 4,800 of 4,800 frames in seven windows of concurrent traffic, with 2,880 during the five drops. No test frame appeared on the wrong interface. The counters of the active ends indicated no new errors or drops. The AP's Ethernet pair took part in 1,920 of those frames. The previous per-pair and sequential tests remain separate from this count.

The rate uses the bytes after the 14-byte Ethernet header and the common interval up to the last reception. It includes PC scheduling, synchronization and processing in Python. It is a reference for repeating this virtual test. LAN negotiation, the board DMA and the radio remain unmeasured in this version.

### How to check without accessing the board

To reproduce the service withdrawal and ring tests with an already built tree, run `python3 -B openwrt/gpon/test_shared.py` with `UF_QEMU_MIPS` pointing to the static emulator. For the bridge and controller tests, see the [execution guide](../../openwrt/README.md).

At the repository root, with both ZIP files present, run the following commands.

```sh
python3 -B openwrt/offline.py --arvore openwrt/UF-WIFI.dtb --json
python3 -B openwrt/offline.py --serie-qemu openwrt/QEMU-21d1b9a1.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/QEMU-21d1b9a1.zip --json
python3 -B openwrt/offline.py --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --filas openwrt/gpon/exemplo-filas.json --wan openwrt/gpon/exemplo-wan.txt --descritores-omci openwrt/gpon/exemplo-descritores.json --json
python3 -B openwrt/offline.py --protecao openwrt/gpon/exemplo-protecao.json --json
python3 -B openwrt/offline.py --matriz-lan openwrt/gpon/exemplo-lan.json --json
python3 -B openwrt/gpon/test_replay.py
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --item GPON-17
python3 -B scripts/check_backlog.py --tentativas openwrt/ATTEMPTS-21d1b9a1.csv
python3 -B scripts/check_backlog.py --matriz-tentativas openwrt/ATTEMPTS-21d1b9a1.csv | cmp openwrt/MATRIX-21d1b9a1.csv -
python3 -B scripts/check_backlog.py --artefatos
```

## Artifacts

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| [gpon/instrumento.json](../../openwrt/gpon/instrumento.json) | 714 | `43ddee114e6a4cb966822800c8a9cd6eb24b183888207c5c2c3ad837f4424a01` |
| [gpon/exemplo-wifi.json](../../openwrt/gpon/exemplo-wifi.json) | 4332 | `cf30ad7a0ff6b0e0433db348392c2b598667d8ff1e58549b923be5d74bfbbc52` |
| [gpon/exemplo-instrumento.json](../../openwrt/gpon/exemplo-instrumento.json) | 873 | `db4080cdc45c0b4c169f7e652615787ea7667bdbedbb76dbbd5373fd4a9162d7` |
| [gpon/perfil-olt.json](../../openwrt/gpon/perfil-olt.json) | 958 | `947417fb6b163abe19282040b543a6efc43b89a2e2bf5fa5472aa9372a59a8fa` |
| [gpon/exemplo-perfil-olt.json](../../openwrt/gpon/exemplo-perfil-olt.json) | 1078 | `08e82ec0087a8a717416441ea418850570e925bf38d0c513358b34f2528b66d1` |
| [gpon/vm/queue-profile.json](../../openwrt/gpon/vm/queue-profile.json) | 1335 | `5402a1205607fd65afe586f632481ab402e202596b649f76499df3d8ca192213` |
| [UF-WIFI-RAM.uImage](../../openwrt/UF-WIFI-RAM.uImage) | 4138919 | `28ea87f42199d4668e3a650b7533e9871c4b0e79411824c39ee9be16631b59e8` |
| [UF-WIFI.dtb](../../openwrt/UF-WIFI.dtb) | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| [UF-WIFI-RAM-21d1b9a1.zip](../../openwrt/UF-WIFI-RAM-21d1b9a1.zip) | 4293041 | `e4683d8badf04369bb6e6ece160bced1135b3c16ace6ac0e06b2ce2dd376ccd9` |
| [QEMU-21d1b9a1.zip](../../openwrt/QEMU-21d1b9a1.zip) | 10966 | `492d1122aab3d518a71c1fc9289fb412b9b6be8aae6bcfc2d8e6e5df59db8337` |
| [gpon/exemplo-trafego.json](../../openwrt/gpon/exemplo-trafego.json) | 19600 | `ca0b256a1adb907b9038b8e5f09d6f0a3db182f2743b5cf8638f9996c2897e6a` |
| [gpon/exemplo-protecao.json](../../openwrt/gpon/exemplo-protecao.json) | 8649 | `62e4e8fcf2fe06945d2c1beeba1c817f27d36ca624cdd7b38e3993703149a8f9` |
| [gpon/exemplo-filas.json](../../openwrt/gpon/exemplo-filas.json) | 3944 | `e388690f93c90b2595eecf687fc4a18bdcaec100c6904c812619076d23ef589e` |
| [AGENDADOR-PARADA-21d1b9a1.txt](../../openwrt/AGENDADOR-PARADA-21d1b9a1.txt) | 696 | `2a589956fb19f316f3c53eca8a8f64e2f7529534ecbcc9f20a28c20b9c5002d4` |
| [AGENDADOR-DADOS-21d1b9a1.txt](../../openwrt/AGENDADOR-DADOS-21d1b9a1.txt) | 630 | `2fca56783f3af32ee40ce6589718215b98dbc08ea95e7d1e24fbe2c17a3710f5` |
| [AGENDADOR-OMCC-21d1b9a1.txt](../../openwrt/AGENDADOR-OMCC-21d1b9a1.txt) | 470 | `6fa8051c2379e973abda36de9a26be5799f764c7869565287e3954a53d7457a4` |
| [AGENDADOR-21d1b9a1.txt](../../openwrt/AGENDADOR-21d1b9a1.txt) | 316 | `09883cd07e1de8748eb22c33ab36d2b51df652d6af28a23ae2d6a9a02ec0cb6a` |
| [OMCI-21d1b9a1.csv](../../openwrt/OMCI-21d1b9a1.csv) | 6057 | `644033e11dc02b338bc432acf6b63b3123ea9a6ac4a6b471b8ed81b25bee9346` |
| [DESCRITORES-21d1b9a1.json](../../openwrt/DESCRITORES-21d1b9a1.json) | 55726 | `fd0ce507dbfeb19a2a46f2e35901bb74dff621a9099d894e739e48d9d890a6e9` |
| [gpon/mapa-transceptor.json](../../openwrt/gpon/mapa-transceptor.json) | 3149 | `61eb0db794049def16e5772ac6e1b16a57a8b5983bef1a00af7074db353b873a` |
| [SINAL-21d1b9a1.json](../../openwrt/SINAL-21d1b9a1.json) | 2113 | `643985f5819b77f56926e816b8738b7fce605ecaa510e7d13231782ba8e2c238` |
| [SINAL-TRAFEGO-21d1b9a1.json](../../openwrt/SINAL-TRAFEGO-21d1b9a1.json) | 19600 | `be0d73e9b139ca1794e8fee366ab3b858271cb8bf26249238c2b56f4ba54759f` |
| [SINAL-RETOMADAS-21d1b9a1.zip](../../openwrt/SINAL-RETOMADAS-21d1b9a1.zip) | 10966 | `e3ef1c229b9bc97854a58cf39a0dccb443718110ec9eb0ba2b5da0818b4fa99b` |
| [TCP-MEDICOES-21d1b9a1.csv](../../openwrt/TCP-MEDICOES-21d1b9a1.csv) | 5359 | `81e22e391e6cd33f0ca20c6c534ec32a411426aaefb83ae4c0f02a9ed72bf44a` |
| [HTTPS-PONTAS-21d1b9a1.txt](../../openwrt/HTTPS-PONTAS-21d1b9a1.txt) | 12606 | `57dcd7a49168f05fefc52ee31d03365eeb95b84e2c84a4d3d5a53aaa8fc07575` |
| [HTTPS-TRAFEGO-21d1b9a1.json](../../openwrt/HTTPS-TRAFEGO-21d1b9a1.json) | 19602 | `fb2e938b30d9ec2b84fde3218596d25b2240409acb3f42900975fa1376db2286` |
| [HTTPS-RETOMADAS-21d1b9a1.zip](../../openwrt/HTTPS-RETOMADAS-21d1b9a1.zip) | 10966 | `60997d04c976c5d5e456fcd20ae1c25486a0cb387b2be4c287501ab81a9d901b` |
| [TCP-PONTAS-21d1b9a1.txt](../../openwrt/TCP-PONTAS-21d1b9a1.txt) | 11561 | `0110be2b9bae32e0829987228146badb4400c5a43b80249f51b25af5e0ff39d7` |
| [TCP-RETOMADAS-21d1b9a1.zip](../../openwrt/TCP-RETOMADAS-21d1b9a1.zip) | 10966 | `07f6f52112acf133a290e0a62aecfe9445bb93036e2b9deb57c09e48541e73bf` |
| [TCP-TRAFEGO-21d1b9a1.json](../../openwrt/TCP-TRAFEGO-21d1b9a1.json) | 19602 | `296062291e2edd2e342e6ea01f72635ae8f78ad9e4901521ade6720af2f452b8` |
| [GEM-21d1b9a1.json](../../openwrt/GEM-21d1b9a1.json) | 1129 | `e1263117f914164863ddf211132f00864c62b53613fb7d5d9ad43b5c4f0c822e` |
| [GEM-TRAFEGO-21d1b9a1.json](../../openwrt/GEM-TRAFEGO-21d1b9a1.json) | 19593 | `4a9cfd5b3066a35af6e4eb8f281fdc8f30aab63219a5d181b68c96f229b9629a` |
| [GEM-RETOMADAS-21d1b9a1.zip](../../openwrt/GEM-RETOMADAS-21d1b9a1.zip) | 10966 | `596c260674fa33e53595a6b7e7af3c865275a4036203d5bbf3c1ee8404ff25c9` |
| [gpon/exemplo-serie-servico.json](../../openwrt/gpon/exemplo-serie-servico.json) | 4107 | `5d576b1404eb4ac26753a9592687fadaab01f538c25242284c2a5fbe1efcd317` |
| [gpon/exemplo-serie-onu.json](../../openwrt/gpon/exemplo-serie-onu.json) | 1769 | `5a940ed64f4287cacd1476a8b04dc6ca4e3b5684a0c228522b3d82252e0dc9e3` |
| [gpon/exemplo-serie-medidor.json](../../openwrt/gpon/exemplo-serie-medidor.json) | 1852 | `a1e304c3cc601220f4b20eb9bfddc7200d95a550ed2be58e6a4e78a8b6da48e6` |
| [GMAC-ADMISSAO-21d1b9a1.txt](../../openwrt/GMAC-ADMISSAO-21d1b9a1.txt) | 284 | `0c9dd43ced9402daadbe30bf6d5cc38240263b49d5a1719a5832ce0af46726cf` |
| [GMAC-RX2-21d1b9a1.txt](../../openwrt/GMAC-RX2-21d1b9a1.txt) | 350 | `4ae26a9ad2b6f347685d5b42ed72ff3cfeef11b14d0143fa38f34cca851e6bf4` |
| [GMAC-PARADA-21d1b9a1.txt](../../openwrt/GMAC-PARADA-21d1b9a1.txt) | 926 | `9929493c62f1fe23bb1089bfe17ef08f9670a205e55bfb2a302fc57927054e9c` |
| [GMAC-TX-21d1b9a1.txt](../../openwrt/GMAC-TX-21d1b9a1.txt) | 856 | `f788c484891323b38683cb5ccb1b4d5fbbfd278ec745f55612b52fdf401252b4` |
| [GMAC-RETORNO-21d1b9a1.txt](../../openwrt/GMAC-RETORNO-21d1b9a1.txt) | 694 | `c5a94113a00c1094f1ce7b84236e0f20234871b98ac148fb51f0d637d96db867` |
| [GMAC-IRQ-21d1b9a1.txt](../../openwrt/GMAC-IRQ-21d1b9a1.txt) | 615 | `af78dca2dd44996d34a6bb9c3574762ce0edb887a4c11fffa2af4ee5e5729358` |
| [GMAC-OMCC-21d1b9a1.txt](../../openwrt/GMAC-OMCC-21d1b9a1.txt) | 555 | `8fc2cb8ac5b189ccd70f410c1e6d01549cf6a2c29a128d5b969366e29871909c` |
| [GMAC-21d1b9a1.txt](../../openwrt/GMAC-21d1b9a1.txt) | 224 | `38aed5df2b30df98be13a17dc1238f8c1e88eebc5e95e6d1a473f3bc0e89e575` |
| [gpon/exemplo-descritores.json](../../openwrt/gpon/exemplo-descritores.json) | 2144 | `0c661a50f4f82ba44cbf918dcb5ff4a885970810b99fbe15dc40e82b7c943153` |

The kernel notes have SHA-256 `c4b05e67fe639274e6a429e94113742a27df34405d5e8b1e416f824cf4db9073`. The kit includes the traffic and queue records and the synthetic examples of protection and OMCI descriptors. The two recovery ZIPs are separate and correspond to different rounds.

## Coverage by item

The [29 items](../planning/BACKLOG.md) remain open. Each row identifies the reach of the available evidence.

| ID | Result |
| --- | --- |
| [GPON-01](../planning/BACKLOG.md#gpon-01) | PC · With the simulated adapter, the terminal rejected a mismatched selector, port change, lack of permission, busy port and inconclusive query. The diagnostics and the utilities stopped the operation on error. No real port was queried. |
| [GPON-02](../planning/BACKLOG.md#gpon-02) | PC · The reader kept the invalid byte warning and the prompt in test data. |
| [GPON-03](../planning/BACKLOG.md#gpon-03) | PC · Three candidates diverged and were discarded. The final rebuild reproduced the image, the DTB and the manifest byte for byte. The CRC of the RAM load was checked in simulation. |
| [GPON-04](../planning/BACKLOG.md#gpon-04) | PC · 23 register regions, GMAC0 route to CPU 9, GPIO, radio and configuration without MTD checked in the image. The comparator detected 64 removed nodes and 646 property changes or removals, one case at a time. |
| [GPON-05](../planning/BACKLOG.md#gpon-05) | PC and emulated MIPS · Three simulated reads, eight selector combinations and LuCI texts checked. Boot change rejected. |
| [GPON-06](../planning/BACKLOG.md#gpon-06) | Virtual LAN · Four LANs and the AP pair recovered DHCP and traffic. In each of the three tests, 480 sequential frames arrived, 1,920 in the per-pair tests and 4,800 of 4,800 with concurrent senders. PC · Simulated matrix with 16 throughput and loss measurements, four return times and comparison with four reports. |
| [GPON-07](../planning/BACKLOG.md#gpon-07) | PC · Fictitious records before, in RAM and after the return compared. No physical reboot. |
| [GPON-08](../planning/BACKLOG.md#gpon-08) | Local code · Parameters of the archived script identified in check_init.py. The hardware revision remains unknown. The checker verified seven DTB reservations and six groups in the pin controller source. Pin 8 coincides with i2c1 and pled2. The template leaves the two sources of physical evidence blank. |
| [GPON-09](../planning/BACKLOG.md#gpon-09) | PC and emulated MIPS · 28 settling scenarios and 28 shutdown scenarios on each architecture. PC · 73 fictitious events in seven tests with two confirmations of the cutoff. QEMU · Cutoff before NAPI removal in all four service losses. The comparator tested 100 combinations of simulated GPIO deadlines. QEMU · The confirmation losses interrupted the transfer after 11 and 25 writes. 523 power cycles and 821 inhibit requests were observed in the round with calibration. |
| [GPON-10](../planning/BACKLOG.md#gpon-10) | PC and emulated MIPS · 30 invalid combinations of devices and properties rejected. QEMU · Four invalid I²C bindings, seven contentions for the segment and 24 invalid SMBus completions rejected. The route test rejected another 46 mismatches per architecture. The virtual Linux confirmed 11 reservation rejections, two address conflicts and three releases. Two withdrawal attempts during use were blocked. The joint check with RX2 rejected 36 configurations before optical preparation and accepted the four recovery associations. The calibration destination was associated before the client. The writes of the last startup reached only the guest's RAM model. |
| [GPON-11](../planning/BACKLOG.md#gpon-11) | PC and emulated MIPS · 644 invalid application counts rejected per architecture. QEMU · Three invalid time configurations and four faults before calibration rejected. Four partial applications interrupted before readback. New startup blocked after an uncertain cutoff. GPIO control · 40 rejections and 64 cycles per architecture, 435 activations and 435 cutoffs in the final QEMU test with transient fault confirmation. The check on the PC and on emulated MIPS rejected 97 maps, 16 invalid bindings, 5,110 protection faults and 1,092 transfer faults per architecture. On QEMU, there were 14 rejections during preparation. The last startup had 52 writes, 312 reads and 730 checks. |
| [GPON-12](../planning/BACKLOG.md#gpon-12) | PC · Fictitious power levels with maximum error of 0.3 dB on RX and 0.2 dB on TX. Limits and LOS checked. The PC and emulated MIPS detected 1,920 alterations or omissions per architecture when verifying the integrity of the 640 bytes of the profile. Another fictitious series compared four pairs before and after LOS. The maximum error with uncertainty was 0.4 dB on RX and 0.3 dB on TX. The integer test reproduced the power and time limits in 4,913 combinations per direction. The 4,184 out-of-limit combinations in each direction were left without consolidated margins. |
| [GPON-13](../planning/BACKLOG.md#gpon-13) | PC and emulated MIPS · Independent deadlines verified at 25 points of five phases and 40 mode changes rejected. QEMU · Five expired deadlines, 24 faults after reset and 192 GMAC faults prevented O2. Physical reference pending. The new test rejected 304 faults per architecture in 28 observations and six preparation or wait calls. |
| [GPON-14](../planning/BACKLOG.md#gpon-14) | PC and emulated MIPS · Three commands without a confirmed change and six unstable reset reads rejected. The self-test accepted completion on the first read after release. Of the 16 states, only O2 passed at completion. On QEMU, 28 faults during the transaction and one return in O1 prevented the session and the repetition of startup. |
| [GPON-15](../planning/BACKLOG.md#gpon-15) | QEMU · LOS, LOF and LOM alarms and five interrupt route faults exercised. PC and emulated MIPS · Empty reads or reads with a positive return rejected at the nine GTC positions and the 31 preparation positions. The optional adapter verified 128 simulated profiles, 26 read positions, 80 confirmation faults and 66 transient changes per architecture. QEMU preserved the LAN pending state in 23 qualification rejections and in the six dispatches of transient alarms. In the LOS interrupt, the acknowledgment preserved the LAN and both delta reads preceded the virtual cutoff. |
| [GPON-16](../planning/BACKLOG.md#gpon-16) | PC and emulated MIPS · 1,026 TX formats with 128 alterations per format. QEMU · 159 altered returns rejected per traffic type, two intact returns accepted and RX of 1,980 bytes. PC · Comparison with the driver on four synthetic descriptors, eight intact controls and 896 single-bit alterations. QEMU · In each direction there were 40 basic and 44 extended descriptors. On the PC, the guest verifier rejected 1,792 bit flips in eight control sets with and without end of ring. |
| [GPON-17](../planning/BACKLOG.md#gpon-17) | PC and emulated MIPS · 36,720 TX configurations and 1,893,120 mismatches per architecture. RX · Two 128-bit passes, eight omissions, 18 memory or configuration replacements, 384 state reads, 50 preparation faults, 33 retentions and 4,088 late completions. QEMU · 192 faults of the common rings and 11 of the dedicated queue interrupted RX preparation. The LAN serviced its own interrupt in all three cases with a pending management event. Four configuration faults during an OMCI request prevented the response. Each architecture verified 5,120 IRQ combinations and 26 stop faults. In the second QEMU run, 50 selective acknowledgments preserved the LAN across 9 simultaneous events. The six read faults after synchronizing the IRQ prevented the memory from being freed. In the second-ring round, each architecture went through 4,356 configurations. On QEMU, 26 access faults and two improper cursor advances interrupted preparation without early release of the buffers. The PC and emulated MIPS rejected 13 changes while reading the descriptors and 16 faults in configuration reads. In the admission round, the second ring had 23 commanded openings, nine initial flows and 32 closings. The RX2 binding rejected 20 associations and five openings, retained memory in 14 faults and prevented two conflicts between controllers. The new association passed after confirmed release. The 14 buffer replacements during association and release were also rejected. The controller interface rejected 20 configurations and 24 calls without a valid binding. The four resumptions by direct association preserved four LAN events and handled three late interrupts. The test on the PC and on emulated MIPS covered 18 access faults per architecture. TX control faced 24 read faults and eight write faults on each architecture. On QEMU there were 12 preparation rejections, six interrupted openings, four in-service faults and two reservations held until the confirmed stop. In the inventory session, the RX and TX counters advanced 84 times each. The round ended with 29 openings and 29 closings of OMCC TX. The inventory recorded ten returns to the start of the RX ring and five to the start of the TX ring, with no jumps. Each architecture checked 4,099 reopenings of the IRQ and rejected 512 byte alterations in the inactive ring. QEMU rejected one handler without a binding, 11 operations with the previous registration and 30 ownership changes with residue in memory. The allocation test rejected ten substitutions and 4,096 preparations with the queue busy on each architecture. QEMU confirmed eight faults in initial preparation, 18 rejected substitutions and two reservations of the same area. The previous IRQ prevented 15 scheduler operations in three resumptions. The optional SID control went through 4,064 routes on the PC and on emulated MIPS. On QEMU, 30 cycles in the register corresponded to 29 cycles in the engine. The discarded opening was detected. On the PC and on emulated MIPS, the new reader verified 15,872 combinations of state and polarity, 90 formats and 180 mismatches per architecture. QEMU rejected eight bindings and kept the memory in 20 release faults. The TX return went through 53,248 samples and rejected 23,296 mismatched identifiers per architecture. The virtual machine rejected six initial reads, ten control changes and two overlaps with RX2. On QEMU, five profiles with invalid deadlines were rejected. In three stops, the entries remained reserved across the 13 reads, with one closing per direction in each cycle. Linking the 16 MIPS objects resolved the internal references of the GMAC and the adapters. On each architecture, the stop was tested with five release errors, four invalid records and one sequence change. On QEMU, the GMAC released three reservations before revoking the IRQ. |
| [GPON-18](../planning/BACKLOG.md#gpon-18) | QEMU · Four offers without authorization, 121 queue read faults, three incorrect reservations and 39 faults before publication rejected. All four combinations of in-service activity were accepted. Changing the priority before and after opening and during service interrupted the affected sessions. PC and emulated MIPS · 768 combinations of admission and activity and 25 withdrawal cases per architecture. The scheduler completed 16,256 cycles on each architecture. On QEMU, 18 supervision faults were detected and four publications were interrupted. The test confirmed 101 TX closings and 254 reservation returns. Both architectures rejected 13 reads with no value and 13 explicit errors without altering the output. On each architecture, ten reservation or return faults prevented new use. The integrated adapter rejected 24 profiles and seven outdated requests on QEMU. It returned four reservations, one before the first write. On PC and emulated MIPS, the selection in Python and C accepted the same 1,005 of 22,528 offers on each architecture, with identical positions and selectors. QEMU rejected a queue collision and preserved the management bit in 203 data commands. There were 101 openings, 101 closings and one write with no effect. The SID control recorded 30 openings and 30 closings in the switch. The engine confirmed 29 of each in the run with one opening with no effect. Each architecture checked 4,194,304 combinations and rejected 229,376 mismatched SID pairs. The guest rejected eight read profiles and 48 invalid queue queries in three resumptions. Per architecture, 2,048 activity sequences and 84 checks at the deadline limit passed. The 42 access faults, 39 incomplete reads and ten protection vetoes prevented the return. |
| [GPON-19](../planning/BACKLOG.md#gpon-19) | PC · The three fictitious routes in the queue file matched the guest's C table. Real OLT profile pending. The first build of the new test failed because of an unused variable. With the test fixed, PC and emulated MIPS confirmed the selectors of all routes and rejected another network device. The empty record sheet and the 37 individual omissions were recognized without filling in values by inference. The fictitious example passed the comparison with the OMCI plan, the queues and the traffic. PC · The series of three intervals accepted the dynamic assignments. It rejected a change of fixed ONU-ID and a port change between profiles. The record sheet for the real OLT is still missing. |
| [GPON-20](../planning/BACKLOG.md#gpon-20) | PC · Record format tested with attenuation and burst measurement capability declared in fictitious data. The series comparator pointed out the missing references, rejected the mixing of rounds and identified overlapping or uncertain windows. The template indicated 29 pending fields. The four fictitious reads per direction gave a guaranteed minimum window of 9,980 ns. The time margins were 480 ns on RX and 80 ns on TX. |
| [GPON-21](../planning/BACKLOG.md#gpon-21) | QEMU · 88 automatic entries into O5, including 81 management channel fault tests. Ten cases exercised the new transmission control. Another simulated a pending response with no position in the GMAC ring. PC and emulated MIPS · 70 invalid reads rejected during the check of the simulated assignment. QEMU started session 180 after ending service with a GEM mismatch. In the resumption from LOS, the stages from O2 to O5 took 777,453 ns of the virtual clock. The record keeps five superframe samples. |
| [GPON-22](../planning/BACKLOG.md#gpon-22) | PC · Simulated request in O5, provider failure and handling without repetition tested. Real method undefined. The record sheet distinguished the methods, rejected a password field and omitted the private labels from the output. The test OLT's requirement remains unknown. |
| [GPON-23](../planning/BACKLOG.md#gpon-23) | PC and emulated MIPS · The 13 and the 42 OMCI requests matched the C code. The 12 creation and withdrawal orders and the 20 expected rejections were checked per architecture. Each architecture checked 237 bytes per pass, 15 deadline scenarios and 15 conflicting repetitions. QEMU · 42 requests and 42 repetitions through the virtual DMA. The 32 reads checked 368 bytes of attributes. The eight changes brought the MIB to revision 10 with final sync zero. The record of the 168 descriptors confirmed 2,608 bytes on RX and 3,254 on TX, counting the repetitions. The 13-request plan read one of ten MIB rows. The verifier identified the path undone after the reset of the 42-request sequence and the uncertain format of a Set. The new SID path preserved the isolation of the OMCC and the 14 scheduled responses on QEMU. The shutdown recorded 29 openings and 29 closings in the TX engine. Four faults with TX active preserved the RX output and the command count. Of the 5,477 TX samples, 3,849 indicated open admission. 84 OMCI descriptors per direction were checked. |
| [GPON-24](../planning/BACKLOG.md#gpon-24) | PC and QEMU · Six queue reads with admission and activity in each direction. Three traffic rounds within the first grant. The controller rejected 60 GEM read faults and confirmed eight virtual observations in clear mode. The two-pass reader accepted 512 samples, rejected 476 reads with faults and rejected six invalid inputs on each architecture. QEMU confirmed the rejection of 38 additional faults during service. In the power, isolation and supervision resumptions, the integrated scheduler checked the GEM in the reservation's generation. The check detected a change from route 2 to 3 and an encryption change that both ends indicated equally, at odds with the record sheet. The guest rejected 48 GEM reads after faults in the queue sample, without publishing a partial result. The GEM state still depends on an independent source. PC and emulated MIPS · The 32 read points accepted the instant before the deadline and rejected the exact limit with no partial output. QEMU · Generations 255 to 257 had reads of 23,274, 22,380 and 24,235 ns in the virtual engine. Three queries with the old IRQ and three after the stop were rejected. |
| [GPON-25](../planning/BACKLOG.md#gpon-25) | QEMU · 352 of 352 UDP echoes and IPv4 MTU of 1,500 bytes. In the 11 rounds, each direction transferred 32,768 TCP bytes in sequence and 131,072 in the simultaneous test. Two runs differed by one packet in at least one round. After the fix, the 44 records of both interfaces matched the DMA in both directions. After the test function was fixed, round 2 met the fictitious targets with MTU 1,500, 32 echoes without loss, RTT p95 of 98,144 ns and 32,768 TCP bytes per direction. PC and emulated MIPS · The TCP counters rejected 48 inconsistent reads and four invalid inputs per architecture. QEMU · The 44 measurements of the archived round recorded 1,802,240 payload bytes per direction, without retransmission. 510 segments without data were counted upstream and 446 downstream. |
| [GPON-26](../planning/BACKLOG.md#gpon-26) | QEMU and emulated MIPS · Eight leases on VLAN 600 and 14 DNS queries with confirmed source and return interface. Old IPv4 blocked on pon0 and five VLANs. The reader rejected 104 malformed responses and 64 query faults on PC and emulated MIPS. QEMU confirmed the IPv4 routes, four withdrawals and the detection of ten routes via the management side. The DHCPv4 round had four DNS queries in the generation 9 reservation. Reads with another interface, an old generation, residual IPv4 or out of range were rejected. One run lost the lease before the first renewal. The repetition completed the renewal, the forced expiry and the removal of the route. The initial failure still has no confirmed cause. The diagnosis on the PC singled out the initial loss in one capture and checked the other five. It rejected 21 omissions, duplications and alterations of the seven client messages. The HTTPS query over IPv4 failed certificate validation. With the test name uf-wifi-ram, the VM checked 12 responses of the static page and the filter accepted 24 frames and rejected 96. The certificate by IP and the validation of isolation on the board are still missing. |
| [GPON-27](../planning/BACKLOG.md#gpon-27) | QEMU · Four timed withdrawals and resumptions. Each resumption confirmed two OMCI requests and two responses. The bindings, the WAN and the counters matched the traffic rounds. The isolation test exercised the deferral due to RTNL contention and required the withdrawal on the first effective audit. Two repetitions on Linux 7.3 confirmed the resumption with the per-CPU workqueue. The shared ring test discarded four late PON frames and forwarded eight Ethernet frames to Linux. The Ethernet pair test confirmed 96 datagrams per direction between two IP stacks in 12 measurements. GMAC transmission and delivery on the physical LAN still need to be measured. The 13 LOS events of the new round coincided with the change from session 175 to 176 and from generation 11 to 12. The route withdrawal fell between the stop and the restart request. The four recoveries in the guest with RX2 return through registers kept the grant withdrawal and the traffic resumption. The engine reads included open admission and busy engine. Six faults at each TX read position prevented 12 releases. The four virtual recoveries ended with service resumption. In three resumptions, QEMU accepted 12 observations with both admissions open and rejected 36 without complete admission. After the stop, it accepted three idle confirmations and rejected 45 mismatched states. The guest recorded six reads with activity, seven idle and ten intervals. One return to activity discarded the first idle indication. The three attempts with service active and the eight with injected fault kept the reservation. The sequence advanced from 3 to 4 at shutdown, to 5 at the new registration and to 6 after the final stop. QEMU · The virtual engine confirmed the route state in the power, isolation and supervision resumptions. In all three, the measurement ended before the confirmation of the new IP path. |
| [GPON-28](../planning/BACKLOG.md#gpon-28) | Isolated bridge · Per test, the AP's peer took part in 192 frames in sequence, 768 per pair and 1,920 with concurrent senders. It recovered DHCP and traffic. Radio without physical test. 11 consistency tests of the Wi-Fi records passed. The fictitious example covers six phases and four resumptions. The delivery scope remains undefined. |
| [GPON-29](../planning/BACKLOG.md#gpon-29) | PC · Kit of 66 files reproduced and checked. The verifier cross-checked 45 artifacts and 30 tables, generated the template for the 29 criteria and separated attempts by environment and result. The 29 queries by ID reproduced all the dependencies verified independently. The 29 physical criteria remain open. The five files from the run with the GEM reader were reproduced byte for byte. Ten alterations of the summary and two failure records prevented the export. The test with the counters of both ends reproduced six files. The verifier rejected 55 alterations without generating partial files. With the v3 export, 84 alterations in the route and reception records and three combinations of different runs were rejected. The v4 record of the interfaces preserved the v3 reads and included 12 LAN measurements. The verifier rejected 72 alterations of the log. The RX2 association summary was checked in the reproduction of the six files. 13 alterations and a previous run without the complete records were rejected. The verifier cross-checked 34 counters of GMAC v4 and detected 35 invalid files and 34 omissions of rows in the table. Reprocessing the exclusive capture reproduced the six files and rejected 11 alterations of the TX summary and a previous console. The check of the integrated scheduler rejected 12 alterations of the summary and a previous record without the new evidence. The round with OMCI inventory reproduced seven files. The check rejected 672 alterations in the request lines and five incompatible or incomplete captures without writing partial files. With the descriptors, reprocessing reproduced eight files and rejected eight conflicts of options and destinations. The previous capture still reproduced the seven original files. The calibration round reproduced the eight outputs and rejected 11 alterations in the summary without writing partial outputs. The LOS record completed nine identical outputs on reprocessing and the check rejected 101 console alterations, ten destination conflicts and three mixes of rounds. The previous capture still reproduced its eight outputs without the LOS record. The verifier compared the 39 counters of GMAC version 5. Reprocessing the captures with GMAC v4 and v5 reproduced the nine outputs of each run. 24 alterations in the IRQ and inactive memory records were rejected, without partial files. The v1 and v2 memory records reproduced the nine outputs of each round. The version 2 check rejected 29 alterations, including replacing the summary with an earlier version. The verifier generated the list by dependency order and rejected the omission, the repetition and the change of priority of each of the 29 items. Fixing the console path made it possible to reproduce three runs and reject the six swapped combinations. The report also checks the OLT record sheet against the archived series. The verification of the meter table detected alterations in the headers, units and margins, as well as the exchange between template and example. The reproduction identified the first incorrect count. The new table separately checks 13 measurements of the management control and distinguishes the two scheduler formats. Reprocessing cross-checked the new RX2 summary against the ring configuration, the admission and the IRQ. The check rejected a v5 record in place of the new measurement. Reprocessing reproduced nine outputs identical to the originals. The reader accepted six valid header and console pairs and rejected the 30 swapped combinations. In the second run, the size and SHA-256 verification detected the replacement of one counter with another valid one. The no-write comparison confirmed the nine outputs and rejected a one-byte alteration in each file. The reader reproduced both versions of the engine capture. It accepted nine original header and console pairs and rejected 72 swapped combinations. Version 4 was reproduced with the nine outputs identical to the originals. The OLT profile validator accepted ten file pairs and rejected the 90 swapped combinations. The verifier rejected four alterations in the Wi-Fi example and eight individual omissions in the table. The verifier compared the nine outputs of the GMAC capture with the reproduction and checked the six stop counts. The files of earlier versions remained readable. PC · The ten outputs matched byte for byte. The comparator accepted twelve header and console pairs and rejected the 132 combinations across different runs. PC · The verifier reproduced 44 rows of the TCP table and rejected 396 isolated counter alterations. The comparison distinguished the v4 files from the measurements available in v5. The verifier also reproduced the table of the 12 management intervals and rejected the crossing of distinct runs. |
