# Readings on the board

The page **GPON** of the panel and the `uf-gpon` commands on the [console](../develop/CONSOLE.md) show the same counters.

## Startup and rings

On the virtual machine, the controller confirms the TX block and the power before applying the profile. If the switch interrupt is busy or the polarity is incompatible, it turns off the simulated power without changing the interrupt. If the shutdown is not confirmed, a new association stays blocked. On the board the [line owner](../driver/LASER.md#fiber-image) does the same with the real laser chip.

The `uf-gpon test-reset` self-test uses only memory and artificial data. The line `UF RESET SIM ONLY` identifies the verification of five deadlines, three operations without a confirmed change and six incompatible reads during reset. The separate QEMU test interrupted each of the five phases before opening a session. These results do not prove the reset on the board.

The controller compares the configuration of the Ethernet rings before preparing the optical path, after the reset and on finishing the VLAN and interrupt checks. Each check reads eight registers twice. If there is a mismatch, startup is interrupted before O2. The diagnostic `last=dma phase=0` may also indicate a previous reservation or a pending PON transfer. Preserve the record and check the phase and the cause before interpreting the result.

In preparing management RX, the controller checks the shared rings again before arming the descriptors, immediately before publishing the address and after the configuration readback. It requires admission closed, engine idle, interrupt masked and no pending event. The indication `shared=matched` alone does not confirm these conditions. A pending event interrupts preparation and remains unacknowledged. Note the stage and the state of each interrupt source.

On a service loss that requires a complete stop, the controller closes the management queue and prevents rearming of the interrupt. It then requests and verifies the optical shutdown before waiting for NAPI to finish. The four interruptions in the virtual test confirm this order. The physical cutoff time remains unmeasured.

## Management reception state

The driver requires the party responsible for the GMAC to report separately whether the queue admits frames, whether the management interrupt is masked and whether the DMA has completed its accesses. An incomplete return interrupts the operation. The read must work with local interrupts disabled and preserve pending LAN events.

Before confirming the channel configuration and again after enqueuing the confirmation, the controller requires closed queue, masked interrupt and idle DMA. On opening the queue, it checks the ring configuration and the opening before accepting requests. During service the mask tracked by NAPI must match the read. On stop, it only erases the descriptors and the buffers after receiving confirmation from the party responsible for the DMA and rereading the three indicators in the idle state.

The controller keeps the identity of the ring, the two memory areas and their dimensions from the association onward. Before processing each OMCI request and sending the response, it requires two complete reads of base, count, stride and offset. A mismatch interrupts the session. If the memory changes while the controller waits for the stop, the binding is retained to avoid clearing the wrong buffer.

QEMU uses a virtual device and includes faults in which the command appears to succeed but the interrupt keeps the previous state.

## Reservation and stop of the data queues

The controller requires a route profile supplied by whoever is responsible for the hardware. A new offer outside that profile does not replace an active grant. At reservation, the T-CONT position, the traffic type and the switch map must match before any command to the flow tables. The driver checks that both directions are closed at reservation and before publishing, open after publication and during supervision, and closed again before removing the entries. Before the first command, the publication and the release of the tables, the controller requires confirmation that the engines have no pending work. It rereads both CAMs with the queues closed and checks the OLT assignment and the independent GEM state again before calling `publish`. It does not send commands to the CAM with the flows open. An uncertain stop, loss of the association with the GMAC or an error in the CAM withdrawal blocks new reservations. The image does not include the fictitious QEMU routes.

## Shared GMAC rings

`uf-gpon gmac` looks for a single `/sys/class/net/*/uf_gmac_rings` file. Reading it requires `CAP_NET_ADMIN`. The diagnostic does not bring the interface up, does not configure queues and does not write registers. The driver twice compares the stable fields of eight registers with the format, the RX capacity and the ring addresses of the GMAC itself. It omits the addresses from the report.

| Return | Interpretation |
| --- | --- |
| `gmac=v1 shared=matched` | Both reads match. Traffic delivery and the OMCI queue still need their own tests. |
| `gmac=v1 shared=waiting_rx` | IO_CMD1 bit 16 read zero at Ethernet startup. Connect a device to a LAN socket and generate traffic to the router. A valid ring 1 reception must occur on this open before the next automatic GPON attempt can proceed. |
| `gmac=v1 shared=down` | The interface is down. |
| `gmac=v1 shared=layout` | The ring layout or capacity is invalid. |
| `gmac=v1 shared=mismatch` | A field differs from the expected configuration. Newer builds append the first field that failed. |
| `gmac=v1 shared=unavailable` | Controller data is missing or there was a read error. |

Without a single readable file, the command returns `gmac=unavailable` and code 1. A denied or busy read also invalidates the collection.

For `field=io_cmd`, `io_cmd1`, `cmd`, `cputagcr`, `rx_size` or `rx_num`, compare the hexadecimal values in `seen` and `expected`. Only the bits checked by the driver appear. For `field=rx_base` or `tx_base` the driver withholds both addresses. The reading describes the moment of the query. It can change after a refused order.

On the [UF-WIFI that returned zero for bit 16](RESULTS.md#gmac-startup-trace-626c8dc3), a wired frame is needed once per Ethernet start. Wi-Fi traffic alone cannot establish that the Ethernet receive ring works. A later change to the original readback pattern still blocks GPON. The driver never changes modes on a retry.

## PON data reception

In LuCI, open **Network / GPON** and check **Frames received from the PON** and **Drops from service change or loss**. The local read `uf-gpon ingress` queries the same counters. While the laser is off, the expected result is `ingress=unavailable`.

| Field | What the GMAC records |
| --- | --- |
| `accepted` | Port 5 frames admitted on `pon0` after checking the generation, flow, tag and VLAN. |
| `stale` | Frames from that port already completed before the new grant, including after a gap in the queue. |
| `inactive` | Port 5 frames that arrived with no active service. |
| `rejected` | Frames rejected in data validation, such as a mismatched SID or an improper VLAN. |

These counts follow the GMAC and stop at 4,294,967,295. Copper frames go on to DSA. Descriptor errors before classification stay in the GMAC statistics. The revision discards in `uf-gpon dma` belong to the OMCI queue. The `accepted` field does not prove delivery to the application. It still remains to be measured whether the board really interrupts and drains the previous flow before the replacement.

## PON data transmission

In **Network / GPON**, see **PON transmit DMA descriptors** and **Transmit DMA events**. The read command `uf-gpon data` shows the same data. Without an associated GMAC, the command returns `data=unavailable` and LuCI shows **No reading**. This is the normal state while the laser is off or the provider has opened no service.

| Field | Meaning |
| --- | --- |
| `posted` | Data descriptors handed to the DMA, including when the send command failed after the handover. |
| `completed` | Valid returns in the active session, within the scheduler deadline. |
| `discarded` | Rejected returns or cancellations after a confirmed stop. |
| `pending` | Descriptors still reserved. The value can decrease. |
| `busy` | Data sends refused for lack of a free slot. Eight positions are reserved for OMCI while the channel is associated. |
| `faults` | Mapping, send command, address, descriptor format or deadline failures. A single descriptor can generate more than one event. |

The totals follow the GMAC ring across sessions and stop at 4,294,967,295. Before saturation, `posted` must equal `completed + discarded + pending`. A completion indicates that the controller recovered the buffer. Reception at the other end requires independent measurement. A service change waits for the old descriptors to be returned even if the flow identifier and the VLAN are reused.

The software in this version requires the GMAC to preserve the TX descriptor fields when returning ownership. Check this assumption on the board revision for PON data and management frames. Record only the verified fields and the mismatch totals. If the hardware writes status information over these fields, the format must be revised before enabling the path.

The controller also compares the pending OMCI responses with their positions in the GMAC queue, including when there is copper traffic between two responses. A mismatch stops the session. The `faults` indicator above is exclusive to PON data. Check separately the counters in `uf-gpon dma` and the protection state in `uf-gpon guard`.

## OMCI reception

In **Network / GPON**, see **OMCI since startup** and **Receive DMA events**. The `uf-gpon dma` command reads the same counters on OpenWrt. The read is local and does not start a session. The values persist between attempts until the controller is recreated. Each counter stops at 4,294,967,295.

| Field | What the controller counts |
| --- | --- |
| `rx` | Requests accepted into the software queue, including those later discarded. |
| `tx` | Responses with completion confirmed in send order. |
| `stalled` | Descriptors that had to wait for a free slot in the queue. |
| `stale` | Descriptors discarded after a revision or binding change, plus queued requests rejected with `ESTALE` after dequeue. |
| `recovered` | Resumptions by the monitor on finding a completed descriptor with no interrupt delivered. |
| `expired` | Failures due to expiry of the reception deadline in the queue or in the held descriptor. |

Compare two reads of the same controller during the test. A difference between RX and TX may include invalid messages, frames withdrawn at shutdown or sends still in progress. These numbers do not prove registration or traffic on the fiber.

## Startup and session supervision

Whoever is responsible for the hardware must define a startup deadline. Counting begins at the power request and includes the wait between profile preparation and session start. The controller checks the power and the TX block during this wait, including before an interrupt is available. If a confirmation fails or the deadline expires, it requests shutdown. The controller checks the four profile blocks before and after the lane reset. A mismatch stops the startup before O2.

After entry into O2, a second deadline limits the interval between complete checks. The value `last=watchdog` indicates that session supervision has expired. The controller refuses new data and OMCI admissions. Withdrawing the service and releasing the descriptors depend on the kernel running and on confirmation that the DMA has stopped. The deadline used in QEMU serves only for emulation. The board still needs independent electrical protection and timing measurements.

In **Network / GPON**, see **Transceiver protection** and **Last monitored fault**. On OpenWrt, the equivalent read is `uf-gpon guard`. The command reads the controller state in memory. It does not request power and does not start the session.

| State | Meaning |
| --- | --- |
| `idle` | No active supervision. Check `last` and `trips` to distinguish a fresh boot from the pause after a failed attempt. |
| `prepared` | Profile prepared and awaiting startup, with TX block required. |
| `running` | The controller is following the session. Registration on the OLT needs independent confirmation. |
| `blocked` | The shutdown was left unconfirmed. New association is blocked. Keep the fiber disconnected. |

The `last` field holds the first monitored failure of the most recent attempt that had a failure. Phase 0 indicates an occurrence outside the session. The `trips` field counts the attempts with a monitored failure since the controller was created. A successful resumption preserves the previous reading. For example, `guard=running last=supply phase=5 trips=2` indicates active supervision after a power confirmation failure in O5. The history stays in RAM and does not identify the subscriber.

On [build 1fbcfd67](RESULTS.md#bank-1-build-1fbcfd67), `state=waiting error=0` meant the request was accepted. The simultaneous `last=profile phase=0`, `releases=0` and `registration=0` showed that optical startup had failed before registration. The [isolated chip check](RESULTS.md#rtl8290-profile-check-87b55c4c) confirmed an unexpected byte. The [later RAM test](RESULTS.md#rtl8290-profile-validation-26d91a80) confirmed both corrected checks with the fiber disconnected. Its deliberate stop before optical startup accounts for `last=lane` in that diagnostic only.

The [optics command](../../openwrt/gpon/rtl9607c_onu.c) reports whether the factory files match. Its `calibration=unverified` field is a fixed label. Consult the driver state, guard, and kernel log for profile errors. Output power needs independent measurement.

## GPON activation and interrupts

See **Activation since startup** and **GPON events** in **Network / GPON**. On OpenWrt, `uf-gpon gtc` shows the same counters in memory. The query does not change the controller. The initial value of each field is zero.

| Field | How to interpret |
| --- | --- |
| `o5` | Automatic entries into O5 after confirmation from the MAC and the lane. |
| `to1` | Attempts ended due to expiry of the activation deadline. |
| `polled` | GPON events handled by the periodic monitor before the interrupt routine. |
| `irq_faults` | Failures in checking the masks, the route or the interrupt acknowledgment. |

The ten-second TO1 deadline begins with the reading of the preparation message and continues through O3 and O4. The transition to O5 only finishes after confirmation from the MAC and the lane. In `uf-gpon guard`, `last=activation phase=5` may indicate that the deadline expired during that confirmation. In this case, the `o5` counter does not increase. The entry into O5 on the local controller still needs to be checked on the OLT.

The monitor handles only events that the switch still indicates as pending. A rise in `polled` can also occur if the monitor arrives before the interrupt routine. In case of `last=irq`, record the phase and the counters before rebooting. The values stay in RAM and are zeroed when the controller is recreated.

## Switch VLANs

The controller requires global and port 5 ingress filtering, PVID 0 on that port and tag preservation on ports 5 and 9. These conditions depend on whoever is responsible for the physical switch configuration. The image does not force them at startup. VLAN association only happens with the service reserved and the data queues stopped.

In the virtual test, the driver looks for port 5 in the 4,096 entries before powering the transceiver and again after the lane reset. On the second read, the controller reconfirms the TX block, the power and the startup deadline between groups of 32 entries. A failure ends the startup without correcting the table. During service, the monitor checks the authorized VLANs plus 32 more entries per round. The full sweep requires 128 successful rounds. There is no guarantee of instant detection. If the removal cannot be confirmed, a new association remains blocked. In case of `last=isolation`, preserve the protection readings and stop the test.

## Service and DMA

The DMA test checks the address, the number of descriptors, the space per buffer and the frame offset. The ring is held as long as there is doubt about the DMA stop. The controller checks the isolation between port 5 and the CPU and ends the session if the counter stops or goes backwards or if there is an optical alarm.

In **Network / GPON**, check **GPON management**, **OMCI queues** and **Data service**. On this board, the expected result is **No controller attached**. A reading that is missing or incompatible with the driver state appears as **No reading**. The queues show how many of the eight slots are occupied in each direction. The MIB counter tracks configuration changes. With an active service and a stable reading, the page also shows the service identifiers, T-CONT, Alloc-ID, queues, last OMCI format, encryption and authorized VLANs. The received traffic counters appear separately.

The QEMU profile includes a virtual ONU, two fictitious software images and an Ethernet service. It allows testing the basic and extended OMCI formats. The board image does not advertise the extended format without confirmation from the GMAC and the inventory. Querying the software versions does not change the flash.

If the service reservation is busy before any change to the hardware, the controller tries again after 50, 100 and 200 ms. A service withdrawal invalidates the attempts. If the reservation remains busy, the controller waits for a new assignment. This mechanism does not drive the transceiver.

Entry into O5 can happen before the OMCI channel becomes available. On receiving a new management port assignment, the controller checks the path before queuing the acknowledgment and repeats the check before opening the channel. If the second read fails, the queued acknowledgment may already have been transmitted. The controller stops the session without repeating the send.

These checks cover the transmit reservation, the ring configuration and each receive descriptor, the pending interrupt, the GEM mapping and the switch isolation. A descriptor already completed with the channel closed prevents opening. During operation, the monitor also checks whether the transmit reservation is still associated with the session.

This version includes two queues of eight frames for the OMCI management channel. The controller automatically processes the received frames. When the transmit queue fills, it waits for a send to complete before resuming processing. A send failure or expiry of the acknowledgment deadline stops the session. If a frame arrives after expiry, the queue rejects the frame and requests that the session be ended without waiting for the next periodic check. The component that controls the queue defines the deadline. The value used in the virtual test has not been validated on the board.

Analysis of the original 4.0.4 and 4.11.1 kernels confirmed reception code 229 for the RTL9607 path, the 48-byte send and the control bits of the OMCI flow. The virtual machine uses these values. The original queue 4 uses the same send command as the OpenWrt LAN. The Ethernet driver now clears the destination fields on each send to prevent a reused descriptor from keeping a previous route.

The Ethernet driver uses the same DMA routine tested in the virtual kernel. On reception, it checks the buffer address, the size and the frame completion before delivering it to the network. On transmission, it keeps the address of each buffer until the hardware returns the descriptor. The LAN still uses tags inside the frames.

The controller includes a DMA receive ring exclusively for OMCI. In the virtual machine, eight descriptors receive the frames. If the software queue fills, the controller waits for a free slot and checks whether the service revision is still the same. When the revision changes, the controller marks all the already completed descriptors it finds in the ring, including after an empty position. It erases those frames before returning the descriptors to the DMA. The periodic monitor resumes reception if a completion is left without an interrupt. The wait for space and the entry into the queue preserve the original deadline. If the deadline expires, the controller ends the session. If a buffer address or the end-of-ring mark changes, the controller stops the session. The board still needs a driver that reserves this channel in hardware and confirms the received format.

The controller associates the management NAPI with the GMAC while the OMCI queue is reserved. LAN interrupt handling remains separate. When re-enabling notifications, the controller queries the queue state and the next descriptor again. This way it can receive a frame that arrived while the interrupt was blocked. On the board, the operations to read, block and acknowledge the specific source are missing. Without these operations, the association is rejected.

On losing the signal, the controller ends the data service, stops reception and discards the activation state, the assignments, the MIB and the stored responses. LuCI reports a session failure. The driver preserves the counters that distinguish old requests and responses. The release of each buffer still depends on DMA confirmation.

Reactivation in the virtual machine requires a new preparation of the lane, including the simulated reset of the management table and of the pending interrupt. This behavior still needs to be verified on the board. The test uses the same VLAN 600 and repeats the provisioning transactions to check that the new service was actually configured.

The controller now reserves space for eight OMCI responses before acknowledging the management channel assignment. With the channel active, the LAN can only use the remaining capacity. If the controller ends the session with a send pending, the driver keeps the buffer until it receives confirmation of completion. A new session waits for that release. The LAN can continue using the other slots.

The MIPS kernel connects the reservation, sending and release of OMCI responses to the GMAC transmit queue. The LAN and the management channel share the queue lock and the send command. If that command fails after the descriptor is handed to the DMA, the controller ends the session without repeating the send. The queue remains exclusive to the LAN on this board until the format is validated and the optical control is integrated.

In the virtual test, eight OMCI responses and seven LAN frames occupy the 15 usable slots of a queue with 16 descriptors. The ninth response waits for the release of the first OMCI descriptor. The simulation tests the late return of that descriptor and the continuity of the LAN. The virtual kernel performs the memory mapping. On the board, sending through the queue remains restricted to the LAN. Still pending are confirmation of the received format, CRC handling, transceiver control and registration on a test OLT.

Before requesting power, the controller checks that the client belongs to the registered adapter and that the segment is available. At startup, each group of four status reads keeps the segment reserved. Whoever is responsible for the board must prevent removal of the device during use and confirm the block and the power through an independent path. The controller releases the references on ending or failing.

The controller checks the RTL8290 profile and the two startup indicators again before starting the session. This step only performs reads. The test with a virtual I²C adapter verified failures in the eight status reads, a profile change and loss of the TX block. The tests also stopped activation on losing this block during preparation of the serial response and the ONU-ID update.

The controller requires confirmation of the four profile blocks before accepting the optical lane connection. The driver expects 256, 256, 125 and 3 logical bytes, respectively, for A0, A2, A4 and APC. A different count stops the application before the next step. The driver reads the four blocks in forward and reverse order. In the virtual machine, a change to the first block between reads stops the attempt and discards the prepared data. A new attempt with intact data can proceed.

The passive monitor leaves both I²C masters disabled. The UF-WIFI fiber image uses I²C0 for the [physical profile check](../driver/LASER.md#rtl8290-settings-readback). The local RX/TX test uses only software.
