# GPON-16 to 18 · Descriptors, queues and isolation

## Format per direction

The table describes the [data model](../../openwrt/gpon/rtl9607c_data.h), the [DMA control](../../openwrt/gpon/rtl9607c_dma.h) and the [guest examples](../../tests/vm/guest_dma.h). SID identifies a seven-bit flow. The GEM port number has twelve bits. A queue of the vendor's API does not by itself identify the Linux ring.

| Flow | Fields the code requires | Test case and pending physical hypothesis |
| --- | --- | --- |
| OMCI RX, PON → CPU | 16-byte RX descriptor. OWN returned, expected address, start and end in the same descriptor, no DMA errors. Reason 229 in `opts2[28:21]`, port 5 in `opts3[19:16]`, SID in `opts3[28:22]`. No extracted VLAN tag. Session and GEM of the queue must match. | Virtual ring with eight slots, stride of 2,048 bytes and offset of 2. Baseline message of 48 bytes, reported as 48 or 52, or extended of 14 to 1,980 with declared capacity. The model rejects an incorrect reason, size or address. Confirm on the board the alignment, port, reason, extraction and FCS. Also record the raw length and bytes 44 to 47. The driver compares all four bytes with the calculated CRC, including an all-zero field. |
| OMCI TX, CPU → PON | 20-byte descriptor. `opts1` uses the base `0x30800000` plus length and end of ring, as Ethernet does. The stock driver clears bits 27 and 26 for this flow. Records of older images have `0x38800000` and stay valid for those images. `opts2` selects port 5 and `opts3` combines `0x00b00000` and SID. The owner publishes OWN last. | The archived reference uses index 4 and a query by bit 0. Confirm queue, CRC and FCS, without projecting Ethernet handling onto the message. Verify full queue, late completion and address change. |
| Ethernet RX, switch → CPU | Shared ring with in-band ApolloPro tag. Separate copper from port 5. The PON data path checks SID, generation, service and VLAN before delivery. | The MIPS configuration test uses 1,024 descriptors. The guest uses a smaller ring. Check sizes, FCS removal, tag position and copper preservation when there is an old completion. |
| Ethernet TX, CPU → switch | Shared transmit ring. The data path uses an eight-byte ApolloPro tag, port 5 mask, SID and active grant. Copper cannot indicate a PON destination. | The MIPS test uses 2,048 descriptors. The model reserves capacity for OMCI responses. Measure interference between queues, errors and return deadline under load. |

For each direction, keep counts of sent, accepted, rejected, pending and returned, with the instant and reason of the first mismatch. Discard the frame contents. The table fields explain the current parser, without attesting to the format delivered by the hardware.

To check the [simulated sample](../../openwrt/examples/descriptors.json), run `python3 -B openwrt/offline.py --omci-descriptors openwrt/examples/descriptors.json`. The [comparator](../../openwrt/omci_descriptors.py) verifies publication and return, including at the last slot of each ring. The [field guide](OFFLINE-CHECKS.md#omci-management-descriptors) explains how to cross-reference the sample with the session and the queues without including addresses or messages. The mapping and integrity declarations depend on independent measurement.

The [transmission test](../../tests/driver/test_omcc_tx.c) goes through rings of 16 to 2,048 slots, with up to eight OMCI responses among data frames. Before processing a request, the controller compares the sequence of pending responses with the ring using CPU metadata. On return, it requires that only OWN has changed in the PON TX descriptor. Compare the hardware's write with this hypothesis for data and management separately. A mismatch requires characterization of the fields the GMAC may alter. Applying the rule to the board still depends on these measurements.

The [retention test](../../tests/driver/test_omcc_ring.c) uses the publication and withdrawal functions of the compiled controller. To reproduce the in-memory test, use `python3 -B tests/driver/test_shared.py` with `UF_QEMU_MIPS` pointing to the local emulator after building the image. The test simulates the return of each slot between two polls and verifies the preservation of the bytes on stop failures. It also covers 50 failures in ring preparation.

| Moment in RX preparation | Evidence needed in case of failure |
| --- | --- |
| Before the first descriptor | The ring remains without an owner, with no new writes to the descriptors and without publication of the address. |
| After preparing the descriptors and before reporting the base | Publication remains blocked. The ring stays reserved until the stop is confirmed. |
| After publication and the two configuration reads | The controller prevents activation of the queue and of NAPI. Confirm the stop before releasing any memory. |

At the three stages, record separately the status of the common rings, the management interrupt, the mask, admission and activity. The interrupt reader must preserve pending events. A simultaneous LAN interrupt needs to be served only by the LAN path.

## Publication of the second RX ring

The [publication adapter](../../openwrt/gpon/rtl9607c_rx_ring.h) writes the four registers of the second ring. Their fields come from the stock firmware and are listed with their source in [rtl9607c_queues.h](../../openwrt/gpon/rtl9607c_queues.h). No board has confirmed them yet. The [guest](../../tests/vm/guest_rx_ring.h) uses the same values.

1. Confirm the revision and the exclusive reservation of the second ring. Read the size, the CPU number, the thresholds and the current descriptor before anything writes them.
2. Before the first publication, confirm that the ring is off, the IRQ masked, the current descriptor at zero and NAPI removed. The test rejects a pending interrupt without clearing it.
3. Check the order of the writes and of the readbacks. The adapter writes the size, the CPU number and the thresholds, rereads each of them and publishes the base last.
4. A ring that never ran must stay at descriptor zero. A running ring may advance at any time, also between two sessions. The counts, the thresholds and the base must stay the same.
5. In case of error, assume that a write may have reached the device. Keep the memory until the GMAC has stopped. In the virtual test, use `--gmac` with a new output file to preserve the counts without storing DMA addresses.

## GPON-17 · Life of the second ring

No known register says that the second ring is idle, or reports its buffer size and offset. The driver no longer asks for such a register. It starts the ring once and keeps it until the GMAC stops.

| Moment | What the driver does | What to measure on the board |
| --- | --- | --- |
| First session after the GMAC starts | Writes the ring registers and sets bit 17 of IO_CMD1 | Whether the LAN keeps running through this write |
| Between two sessions | Drops completed frames every 10 ms and gives the buffers back | Frames that still arrive after the flow was removed. Whether LAN traffic slows down |
| Next session | Drops the rest, marks completed descriptors as stale and continues at the same place | Whether the OLT repeats a first request that was dropped |
| GMAC stop | Clears both command words and both masks, clears the events, waits for the handlers and 10 µs, then reads the four words back | Whether any buffer still changes after the stop |

If the four words do not read back as zero, the memory stays allocated. Also watch the flow control of the GMAC near the end of the ring, because the driver never moves the CPU number.

## GPON-17 · Open question about the CPU tag

The LAN needs CPUTAGCR (0x48) at 0. The stock firmware receives OMCI with `0x9022ff04` there and with CONFIG bits 23 and 22 set. Capture one frame with priority 7 in the second ring with the current settings. Record the second and third descriptor words and the first 16 bytes of the frame on the PC only. If the second word has reason 229 and the message starts at once, the current settings work. If a tag comes first and the reason is missing, both flows need the same mode. The [driver guide](../driver/RX-RING.md#what-ring-2-and-the-omcc-need-from-the-chip) has the decision table. Do not change these registers in the driver before this result.

## Admission of the second ring and LAN isolation

The [admission adapter](../../openwrt/gpon/rtl9607c_rx_gate.h) compares the eight receive priorities and checks that only the reserved priorities use the second ring's selector. The [guest model](../../tests/vm/guest_rx_gate.h) uses fictitious priorities and a fictitious selector. Before considering integration on the board, verify the points below.

- Compare the switch's classification with the route of each priority. Confirm that the LAN and the other services cannot receive the priority reserved for management.
- Confirm the RX2 polarity, the preservation of the other bits during a masked write and the independent indication of admission. The adapter requires the multiple-ring mode to be configured. It only reads the priority map.
- After the `Configure_Port-ID` confirmation, compare the base, the counts, the cursor, the format and the threshold before and after checking the descriptors. The session must be the same, with the cursor at the origin and NAPI disarmed. Confirm that the engine stayed stopped between the two reads. The first interrupt must still be masked when opening RX2. On an open failure, check the close request and the physical response. An inconclusive response blocks reopening.
- Record separately the closing of admission and the end of the DMA transfers. On the guest, nine tests start with a flow already open. The difference between commanded closes and opens must correspond to these nine flows.

## Data still missing to join the transceiver, DMA and controller

The [board module](../../openwrt/gpon/rtl9607c_board.h) joins the three parts and sets the stop order. It inhibits TX first, then closes the DMA in both directions and then cuts the supply. The values below depend on the revision. The code assumes none of them.

| Part | Value to obtain | How to confirm |
| --- | --- | --- |
| Supply and inhibition | Two commands and two independent feedback signals, with pin and polarity. Rise and fall times | Schematic and electrical measurement at the feedback points |
| Calibration | Volatile windows, pages and offsets of the RTL8290. Reference profile of the unit, obtained from a source other than the flash being compared | Component document and power measurement with a calibrated instrument |
| Lane | Reference clock, synchronization, PLOAM bit order and the `prepare_lane`, `qualify`, `hold` and `resume` routines | Independent readings with TX inhibited |
| RX2 | Admission, event and idle bits, and the format of the second ring | Frame counts and engine readings with the LAN active |
| Management and data TX | Exclusive SIDs, admission command and indication that the last access has ended | Engine readings during and after the drain |
| Queues | T-CONT, selectors, idle values and OLT profile | [Authorized profile](../../openwrt/gpon/olt-profile.json) and queue readings |

## Simultaneous interrupts and DMA stop

The [optional IRQ adapter](../../openwrt/gpon/rtl9607c_rx_irq.h) is compiled separately. The [virtual GMAC](../../tests/vm/guest_rx_irq.h) uses different positions to enable the queue and acknowledge the event. The numbers used on the guest are fictitious. Before associating the adapter with the board, record the revision, the reserved queue, the owner of each bit and the source of the indications of admission and end of memory accesses.

| Check | Condition to proceed | Reason to keep the queue closed |
| --- | --- | --- |
| Association | Uncached 32-bit map, access without waiting, interrupt masked on both reads and no own event pending between them | Shared bit, unknown polarity or read that clears the cause |
| Simultaneous event | Management acknowledges only its bit after checking the mask. The LAN serves its own event. | The acknowledgment interferes with the LAN or erases a new event |
| Stop | With NAPI removed and the mask applied before and after `synchronize_irq`. The ring may keep receiving into its own memory. | A read fails or the mask changes. Keep the binding, the descriptors and the buffers. |

The [C test](../../tests/driver/test_rx_irq.c) goes through the five enable positions and the 32 event positions with 32 combinations of the other bits. On QEMU, check the `rxirq` and `rxfence` lines at shutdown. The first records the mask transitions and the simultaneous acknowledgments. The second requires six memory retentions after failures on the second read. These checks leave open the bit mapping and the physical instant at which the DMA ends.

## Binding of the second ring to the GMAC

The [RX2 adapter](../../openwrt/gpon/rtl9607c_rx2.c) was compiled separately. The [virtual test](../../tests/vm/guest_rx2.h) uses a fictitious platform device with a Linux interrupt. The guest values do not identify the board's route.

1. Document the reservation of the classifier, the priorities, the queue and the interrupt cause. Identify the device that holds the DMA memory. Compare the ring, interrupt and priority registers with `rtl9607c_queues.h`.
2. In the driver integration, with RTNL acquired and the interface active, prepare the memory before associating the controller. The adapter queries the IRQ resource at index zero and the 32-bit map on the GMAC device. Confirm that this IRQ belongs to the driver and remains registered throughout the reservation.
3. Associate the [status client](../../openwrt/gpon/rtl8290_status.c) and RX2 with the same controller. The `uf_rx2_service` structure receives the SID, the T-CONT position, the receive reason, the deadlines and the upstream flow. The guest values serve only for simulation.
4. For each association, leave `management` empty. Use `uf_rx2_attach_queues` for the integrated scheduler or `uf_rx2_attach` for the external one. The function prepares the seven RX2 operations and verifies the shared rings, the memory, the admission, the mask and the pending events before calling `uf_status_attach`. The caller's scheduler remains unchanged.
5. Check the opening during OMCC configuration in O5, with the current revision and generation and data still suspended. The adapter opens RX with the interrupt masked and checks the reservation before and after enabling TX. The TX control must act only on the management channel. The LAN may have descriptors in the same physical queue.
6. Remove the controller before undoing the binding and before stopping the GMAC. If the IRQ disappears or the upstream flow does not come to rest, keep the memory and the reservation. An event of a running ring does not block the release. Accept another controller only after confirming the release.

## GPON-17 and GPON-18 · TX admission on the management channel

The [SID control](../../openwrt/gpon/rtl9607c_qmap.h) is optional and stays out of the passive image. Before using it, the revision documentation and an independent measurement need to confirm the function of `PON_SIDVALID`, the effect of the masked write on the other flows, the selector, the binding of the queue to the T-CONT, the drain command and the page count. The stock firmware uses SID 127, T-CONT 31 and local queue 24. The guest uses other numbers.

1. Choose one form in `uf_rx2_service`. Use the board's `tx.set` and `tx.sense`, or provide `upstream` with the `UF_OMCC_SID_EXCLUSIVE` policy, the same map as the controller, SID, T-CONT position and local queue. With `upstream` the driver reads the valid bit, the [drain command](../../openwrt/gpon/rtl9607c_drain.h) and the page count of the switch.
2. Reserve the route until RX2 is released. Check the eight positions of the group, the neighbors' bits and the queue selector before and after opening. The integrated scheduler rejects a data route that occupies the same physical queue. An external scheduler needs to guarantee this exclusion.
3. In case of grant withdrawal, check that the close reached the originally reserved SID. Keep the reservation while the flow is not at rest. A clear valid bit alone does not authorize returning the buffers.
4. On QEMU, compare `sidgate` with `omcctx`. Since `sidgate=v3` both have the same 29 opens, because the valid bit is the admission. For data, the sum of the commands with the management SID on and off must correspond to the effective opens and closes plus the command discarded by the simulator.

A closed flow is at rest when the GMAC has returned every descriptor, the drain command is not busy and the flow holds no page. The driver reads the three facts under the GMAC transmit lock, after it has stopped new traffic. No source says that zero pages means a sent or lost frame, so measure these points.

| Measurement | Why |
| --- | --- |
| Time from the drain command until its busy bit clears, with an empty and with a full queue | The driver polls 10,000 times, as the stock firmware does, and then gives up |
| Page count of the SID while it sends, right after the close and after the drain | Zero has to come after the last frame has left or was dropped |
| Time from the close until all three facts hold | The driver allows 20 ms on the management flow. This limit is our own |
| Page counts and drains of neighboring flows during LAN and data traffic | The command registers serve all queues |

If a drain times out or the pages never reach zero, the driver keeps the flow closed and the memory reserved. It never sends a second drain. The GMAC v7 record comes from the older guest, which had a status word that the chip does not document. It stays readable. New runs have `txstream` instead.

## GPON-17 · IRQ reopening and RX2 memory

The [GMAC variant](../../openwrt/gpon/gmac-owner.patch) is applied to a second copy of the driver and compiled for MIPS outside the passive image. The [IRQ record](../../openwrt/gpon/rtl9607c_gmac_irq.h) is published only after the driver obtains the interrupt. Automatic disconnection happens on `NETDEV_GOING_DOWN`. If the reservation still exists at `ndo_stop`, the driver tries to release RX2 with the original registered IRQ. Only then does it invalidate the record under the queue service lock and stop the hardware.

Compare the reservation state before and after the stop. If there is a pending transmission, an active binding or doubt about the IRQ, preserve the reservation and its objects. The GMAC shutdown proceeds even in this situation. Reopening does not give the new handler permission to release an old reservation. After a confirmed release, check that the new reservation uses the same GMAC memory with the new IRQ sequence. Verify separately the startup block after power failure and the withdrawal of the status client.

In the simulation, the first record has sequence 1. The stop advances to 2 and the reopening to 3. The IRQ number and the Linux IRQ structure remain the same. The adapter rejects the handler of another device and the requests of the previous reservation. When the 32-bit sequence is exhausted, the same GMAC instance stops accepting new RX2 reservations. This counter is independent of the GPON session and the service generation.

In the GMAC v8 record, read `irqowner` as the count up to the first interface stop with the RX2 reservation. The third request occurs at resumption. The `released` field of `irqstop` also includes the release before the first handler change. That is why the total of three releases corresponds to two interface stops and one initial release. Sequence 6 indicates that record 5 has already been revoked.

The initial association, the connection to the controller and the release also verify the ring fields and the two coherent memory areas. On release, the controller still needs to synchronize the IRQ. If a ring that never ran has a residual byte, the operation fails without clearing the data. A running ring only needs its own addresses and end mark. The [check on PC and MIPS](../../tests/driver/test_omcc_ring.c) covers separately each byte of the smallest accepted configuration.

The [allocation record](../../openwrt/gpon/rtl9607c_gmac_rx.h) begins when the GMAC receives the coherent memory. The `uf_rx2_acquire` call receives the number of slots, the size of each, the offset and the extended OMCI capacity. The GMAC provides the addresses. If the second check of the rings fails, the GMAC keeps the memory and the controller is left without a reservation. The next attempt must use the same configuration. The test verifies swaps of pointers and addresses before the first reservation and after the IRQ reopening.

In the `--gmac` export, version 5 includes the `irqowner` line. In the console, `rxclean=v1` separates the rejections at reservation, association and release. Version `rxclean=v2` adds initial preparation failures, memory replacements, confirmed reuses and scheduler calls with a previous IRQ record. Preserve the `--capture` header and the console of the same round. Reprocessing checks the declared version before writing the files. The latency, the IRQ continuity and the end of accesses on the physical bus still depend on the board.

In the physical revision, check the effect of the command source selected in the [transmission control](../../openwrt/gpon/rtl9607c_omcc_gate.h). Record the admission bit and the three rest facts separately, also during simultaneous LAN traffic. Reading back the written command does not confirm the stop.

In the lane stop routine, confirm the transceiver's independent block and call `uf_rx2_halt`. Keep the power withdrawal even if the confirmation fails. If the TX closure is uncertain, preserve the reservation and the mappings. A new call only observes TX until it obtains two consecutive readings of a closed flow at rest. It does not repeat the drain. The GMAC remains responsible for returning the pending descriptors. The [in-memory test](../../tests/driver/test_omcc_gate.c) reproduces the wait and the read and write failures.

The second ring keeps running after a failure, so it also latches events for the frames that the driver drops. Nobody acknowledges them until the next session enables its interrupt. Binding, attachment and release accept such an event only while the ring runs. On a ring that never ran, an event belongs to somebody else and blocks the reservation.

On the PC and emulated MIPS, the [ring test](../../tests/driver/test_rx_ring.c) and the [retention test](../../tests/driver/test_omcc_ring.c) use the adapter code with the in-memory bus. In QEMU, the `rxops` line identifies the configuration rejections, operations from another controller and calls after release. The `rxkept` line counts the frames dropped between sessions and the late events. The test does not confirm the physical position of the event bits.

## Who controls each resource

`rx_state` reads the enable bit of the ring and the interrupt mask from the chip, under the GMAC lock and without waiting. The read must not clear events. Admission also needs the driver's own flag, because the ring keeps running between sessions. No indicator tells that the ring has finished its memory accesses, and the absence of an interrupt does not prove it either.

| Moment | RX admission | Management interrupt | Ring 2 |
| --- | --- | --- | --- |
| Before arming and in both ACK checks | Closed | Masked | Off before the first session, running later |
| Right after opening, before the first query | Open | Masked | Running |
| During processing or the wait for space | Open | Masked | Running |
| After rearming the interrupt | Open | Enabled | Running |
| Between two sessions | Closed | Masked | Running, frames dropped |
| Before returning memory | Closed | Masked | Off, after the full GMAC stop |

| Resource | Available operation | Criterion for integrating on the board |
| --- | --- | --- |
| Common GMAC rings | `read_ring` compares the state of eight registers twice. `uf-gpon gmac` summarizes the result. | Compare `matched` with the copper delivery. A mismatched base or changed format prevents use by the PON. |
| Dedicated management RX | `gate` controls admission. `rx_publish` publishes the inactive ring. `rx_readback` compares base, count, CPU number and thresholds in two passes before processing each request and transmitting the response. | Frames that arrive before the `Configure_Port-ID` acknowledgment are dropped. Reading the common rings does not measure this. |
| GMAC interrupt and NAPI | `rx_pending`, `rx_mask`, `rx_ack` and `rx_state` belong to the dedicated source, with no waiting inside the IRQ lock. | A completion must be consumed once. Include a full queue, an event during re-enabling, a missing IRQ and a simultaneous copper event. |
| Stop | The driver checks the memory and its owner before and after `rx_fenced`. It requires NAPI to be unbound and `rx_state` to indicate access closed and IRQ masked. Memory is only freed after the full GMAC stop. | Without confirmation, retain the binding and buffers. Check RX, TX and data deadlines separately. |
| Scheduler and tables | `map_path`, `reserve`, `read_queues`, `read_encryption`, `publish`, `quiesce` and `release` associate the path, queues and service generation. | Translate the real profile into T-CONT, Alloc-ID, GEM, the SID of each direction and queues. Measure the service state on the hardware before and after publication. |

The controller cross-checks the T-CONT and GEM CTP of the OMCI path against the two queues, the two descriptors, the SIDs and the entire VLAN grant. The physical position and traffic type are results of the selection. A new offer that mixes routes does not change the service in effect. The [queue check](../../openwrt/queue_routes.py) compares the [fictitious record](../../openwrt/examples/queues.json) with the OLT and ONU files. The `v2` and `v3` formats select the route by the offer and the binding. `v3` also requires `read_queues` to report the activity of both engines. Check `drain_checked` in the result. A closed queue may have work in progress. On the hardware, the authorized table and the independent reading of each resource are still missing.

The [scheduler adapter](../../openwrt/gpon/rtl9607c_qmap.h) requires an explicit correspondence between the authorized route and the two physical selectors. To evaluate a revision, document the lower device, the register map, the exclusive ownership of the SIDs, the idle values of each selector and the effect of `PON_SIDVALID`. Check in which of the group's eight T-CONTs the upstream queue appears. A queue that is missing, duplicated or assigned to another T-CONT prevents the reservation. Physical queue 127 is outside this profile.

To use the [integrated scheduler](../../openwrt/gpon/rtl9607c_rx2.c), fill in the routes of `uf_scheduler` and the pairs of `uf_rx2_profile` in the same order. Leave free the fields for reservation, publication, stop, return and reading of the queues and GEM. Check that routes sharing a selector use the same idle value. If two T-CONTs of the same group claim the same upstream queue, fix the profile before binding.

The board must supply five operations. `claim` reserves the closed path, `receive` controls downstream admission, `gem` measures the service state and `drop` returns the reservation. For the fifth operation, choose `observe` with the complete reading, or `stage` with the independent identification of the reservation. With `stage`, leave `receive` empty too, because the driver then uses its own [data reader](../../openwrt/gpon/rtl9607c_data_feedback.h). Only use `-EAGAIN` in `claim` when the contention has caused no effect. An inconclusive return blocks the controller. In QEMU, compare `queueowner=v1` on the console with the total operations in `qmap=v1`. An interrupt before the first write returns the reservation without restoring selectors.

When using `data_feedback`, leave `observe` and `receive` empty. The driver reads the TX admission from the `PON_SIDVALID` bit of the data flow. TX is at rest when the GMAC has returned every PON data descriptor, the drain is not busy and the flow holds no page. No gate of the chip covers downstream data alone, so RX admission is a flag in the LAN receive path. The [simulator](../../tests/vm/guest_pon.h) has the same registers.

To qualify this option, measure the interval from the first `stage` reading to the route confirmation after the switch and GMAC queries. The session, revision, generation, SIDs and the other route fields must match. The reservation must remain readable until the selectors are returned. Keep RX2 and the GMAC IRQ registered during this period. If the page count turns out to mean something else, use an independent implementation of `observe` and `receive`.

Check that the selectors are returned in the reverse order of the reservation, including after an error between the RX and TX openings. Use `--scheduler` to separate the totals of this simulation from the traffic and queue files.

Keep `drain.poll_us` and `drain.timeout_us` at zero until you have measured how long a data flow needs to come to rest. This profile requires immediate rest, so one frame still on its way at the stop blocks the reservation. To evaluate a wait, account for the closing commands, the switch reads and two spaced confirmations within the deadline. An activity indication between the confirmations restarts the count without renewing the deadline. Check that the remaining time fits in the supervision window or that the lane is already powered off. A query error, including `-EBUSY`, blocks reuse of the reservation.

The [QEMU test](../../tests/vm/guest_data_feedback.h) uses a 1 ms interval and a 5 s deadline exclusive to the simulation. In the `queues=v5` record, compare the `queuedrain=v2` cycles with the `datafeedback=v3` ones. Each cycle has one initial reading and one more per interval. Separate the returns to activity from the two final idle readings per cycle. Preserve the previous records with the original version.

To compare the three local files, run from the repository root.

```sh
python3 -B openwrt/gpon/queue_profile.py \
  --profile tests/vm/queue-profile.json \
  --queues openwrt/examples/queues.json \
  --onu openwrt/examples/onu.status
```

The [comparator](../../openwrt/gpon/queue_profile.py) checks the CRC of the local image, the binding and the complete queue cycle. The `--crc32` option lets you supply the reference CRC of another capture. The [fictitious profile](../../tests/vm/queue-profile.json) contains the entire route table in the same order as the queue file, including the VLAN and traffic fields. Each route adds four numbers.

| Field | Meaning |
| --- | --- |
| `local_us` | Upstream queue from 0 to 31 within the group of eight T-CONTs. The group starts at 0, 32, 64 or 96. |
| `selector_ds` | Downstream selector from 0 to 2. Files with `format` `v1` also accept 3 |
| `idle_us` | Previous value of the upstream selector from 0 to 127 |
| `idle_ds` | Previous value of the downstream selector from 0 to 2. Files with `format` `v1` also accept 3 |

In the example, route 2 is active in generation 9. The three calculated upstream queues are 75, 75 and 93. The comparator rejects a missing or swapped route, the active queue 127, conflicts between T-CONTs and incompatible idle values. A positive result confirms the consistency of the files. Ownership of the flows and the response of the registers depend on observation on the board.

A table can include routes for several consecutive T-CONTs. The [OLT planner](PREPARE-SERVICE.md) takes the range from the OMCI inventory. For a standalone comparison or a service series, declare the range in the scheduler file, for example `"tcont_range": {"first": 32769, "count": 2}`. The count is 1 through 8 and the last ID must be below 65535. A standalone queue capture for `offline.py --queues` can carry the same field. When comparing files, all declared ranges must agree. Without an inventory or a declared range, the checker allows only the active T-CONT. Each observation must still match that T-CONT and the selected route.

| Moment | Expected result of `read_queues` |
| --- | --- |
| After reserving, before the first CAM operation | Correct generation, queues and flows, RX and TX closed and idle |
| After programming the tables and binding the GMAC | Same route, still closed and idle |
| After reading back the CAM, the flows, the VLAN policy and the rings, before publishing | Same route, with both directions closed and idle. Check the assignment and GEM state again. On a mismatch, stop before calling `publish`. |
| After publishing and in subsequent checks | Route in use with both directions open. Each engine may be idle or busy. |
| After the stop, before removing the tables | Same generation withdrawn, both directions closed and idle and reservation kept until release |

The [VLAN control](../../openwrt/gpon/vlan.patch) keeps LAN ownership with DSA. The model requires filtering, port 5 with PVID 0 and tag preservation on ports 5 and 9. A grant contains up to 17 distinct, ordered IDs from 1 to 4083. Untagged traffic and VID 0 need explicit authorization. Test the extremes 1 and 4083, the reserved 4084–4094, duplication, stacked tags, a change to a LAN VLAN and withdrawal during a bus error. Check the complete table before startup, after reset and on withdrawal. Creating the interface in LuCI does not grant traffic.
