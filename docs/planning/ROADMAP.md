# UF-WIFI rev. A · Roadmap to the GPON connection

**Bench goal** — register the ONU on an authorized test OLT, provision the service and prove traffic in both directions. Registration, service configuration and internet access are three separate verifications.

**Current status** — the known installed version is `9c457380`. The last documented physical test with the RAM image `fc70664e` found the optical lane powered off. The new version `21d1b9a1` passed the software tests. In the previous verification, the bench account did not have access to the USB port. At this stage there was no access to the serial or the flash. The physical scheduler is still absent. Keep the fiber disconnected.

Mark a hardware item only with evidence from the board and the version under test. For each test, note date, CRC32, board revision, equipment, result and observed error. Keep the records locally, without passwords or subscriber identifiers.

## Software checklist without the board

Version `21d1b9a1` checks the correspondence between the OMCI path, the flow identifiers, the queues and the exact list of VLANs. Data transmission and reception are bound to the service generation. When opening a new grant, the GMAC identifies the already completed descriptors across the whole ring. It discards the old frames from port 5 and preserves the copper ones. The session change waits for the old descriptors to be returned. The driver checks the transmission deadline, the PON VLANs in the DSA table and the activation deadline until O5 is confirmed. QEMU recorded 71 entries into O5, including 65 failure tests on the management channel, nine TO1 expiries and six failures on the interrupt path. In one of the activations, the monitor handled three pending GPON events without depending on the interrupt being delivered.

The controller deactivates the VLANs in use when the service is withdrawn and prevents a PON VLAN from being attached to the LAN bridge. LuCI and the manager accept only customer IDs between 1 and 4083. The test uses a bidirectional Ethernet service and a virtual inventory. OLT support and the board's physical characteristics remain open in stages 1 to 7.

- [x] Extend OMCI with creation, modification, query and deletion of GEM, Ethernet interworking and GAL profile. Validate references, repetition and administrative lock.
- [x] Cover the nine mandatory GPON classes of table 8-1 of [ITU-T G.988](https://www.itu.int/rec/T-REC-G.988-202211-I/en) in the test inventory. Classes 2, 5, 7, 256, 257, 262, 263, 266 and 268 have reading and participation in the MIB. The two software records are informative only. Class 272 complements the Ethernet service. The `--perfil-omci` checker compares classes, instances, operations and masks with the declared inventory. The `--sequencia-omci` mode checks the order of operations and the MIB reading. The 42-request example was compared with the C driver on the PC and on emulated MIPS.
- [x] Process extended OMCI messages when the controller declares support. Check size, CRC and repetition of the complete frame up to 1,980 bytes. Test reads and changes in both formats.
- [x] Recover the service automatically when the reservation is busy before any write. Limit the attempts and prevent the reactivation of an expired generation.
- [x] Prepare the management RX buffers and descriptors in the GMAC. Reject a busy ring, incompatible dimensions and unsupported format. Bind the ring memory and check two readings of the configuration before the OMCI request and the response. Programming the physical queue depends on stage 5.
- [x] Check the receive traffic type and the transmit GEM after publication and at each revalidation. Withdraw the rejected generation and preserve entries that changed owner.
- [x] Export an active service reading without credentials. Distinguish the format of the last OMCI change from the advertised capability and treat unconfirmed encryption as an open item. Check the GEM observation twice before publishing, after opening the queues and during the session. Reject 60 simulated read failures at four moments.
- [x] Display in LuCI the session phase, the OMCC channel, the MIB synchronization, the RX and TX queues and the service state. Reject contradictory readings.

In the development tree, see `docs/bench/RESULTS.md` for the results and `openwrt/gpon/README.md` for the profile limits. The kit contains the image and the bench tools.

## Coverage of the 29 open items in 21d1b9a1

The ranges follow the order of the open boxes below. The middle column records what was run on the PC. The boxes remain open until there is evidence from the board.

| Items | Implemented and verified without the board | Still to do to close |
| --- | --- | --- |
| 1–3 · Console and RAM | Local check of image, addresses and hashes. YMODEM transfer between processes and reception on a pseudoterminal. | Exclusive access to the UART, console and real RAM boot with CRC. |
| 4–7 · Board and LAN | Verification of the kernel without MTD, GPIO, I²C, DSA ports, radio and bridge. The `--arvore` comparator checked the 64 nodes and 323 properties of the DTB and recognized the additional pair of initrd limits. Connector matrix, negotiation, losses, throughput and return time tested with 16 fictitious measurements and four reports. Check of the 23 SoC bus regions, of the connection from GMAC0 to CPU port 9 and of the interrupt, clock and reset references. Four virtual ports went through link loss and return. The bridge delivered 480 frames over 20 paths and another 1,920 in per-pair tests before and after the drops. With all senders active concurrently, each run delivered another 4,800 frames, including 2,880 during the drops. The five virtual interfaces recovered DHCP and traffic. The Ethernet diagnostic saves the PC and LAN counters and compares the GMAC rings before and after the three probes. The `--portas` checker compares four reports with test data. Local check of three samples with LuCI and of the return sequence with fictitious records. | Check the profile, readings, DMA, numbering and performance of the ports. Prove the return to the installed image. |
| 8–12 · Transceiver | Comparison of 73 fictitious protection events and of the failure history with `--protecao`. The controller checks the settling and shutdown times. The simulated clock test covers 56 scenarios per architecture. The optional GPIO code compiled for the MIPS kernel, outside the image. The tests with four simulated lines cover 40 rejections and 64 cycles per architecture. Cut requested before the NAPI wait in the four simulated service losses. TX block sequence, power with independent confirmation, startup deadline and check of the four blocks with a virtual transceiver before and after reset. Supervision of the wait even without IRQ and blocking of a new startup after an uncertain shutdown. Local comparison of RX and TX power with independent reference, uncertainty, tolerance and LOS sequence in fictitious files. | Identify the component, pins and polarities. Implement the electrical operations and the translation of the profile for the measured revision. Validate calibration and power. |
| 13–15 · Lane and MAC | Preparation, reference, synchronization and reset in the virtual kernel. Deadline tests in the five phases, confirmation of the clock and reset change and rejection of a release after an unexpected change. Three GMAC checks during startup with 192 read failures rejected before O2. Deadline for session supervision from O2. Detection of a stopped or regressing counter, wraparound through zero and LOS, LOF and LOM alarms. Verification of the interrupt masks and recovery of pending GPON events without changing the LAN ones. | Confirm the reference, timing and recovery of the SerDes. Connect the controls and events to the board and verify the optical IRQ. |
| 16–18 · DMA and switch | Comparison of four simulated OMCI descriptors with `--descritores-omci`. Protection against RX memory replacement and four configuration failures in the virtual NAPI. Check of the TX reservation and of all RX descriptors before opening the OMCI channel. The `rx_state` function reports DMA admission, mask and activity. The test on the PC and on MIPS also checks 384 read combinations, 33 retention cases and 50 preparation failures. Before arming the descriptors, before publishing and after reading back, the controller checks the binding, the state of the common rings and the absence of pending management interrupts. The TX check covers 36,720 queue arrangements, 1,026 format combinations and 128 bit changes per format. Two readings of eight registers of the shared rings in the driver. Six independent readings from reservation to stop. Separate confirmation of admission and activity in RX and TX. The controller rejected 121 queue read failures and 39 failures in the check of the CAM, the flows, the switch and the GMAC before publishing. Emulation of 64 read failures and seven memory layout failures. Publication and read-back of the OMCI ring, shared GMAC interrupt, NAPI, resumption without IRQ and retention until confirmed stop. CPU–PON isolation, new full scan after reset, programming and read-back of the per-service VLANs in a virtual table, preservation of the LAN and check of the data flows. Reuse of SID and VLAN with old descriptors in both directions. Test of a full queue, TX failures, expired deadlines and out-of-order reception through NAPI. | Confirm the GMAC format, queues and registers. Integrate the physical interrupt source. Validate the port 5 mode and the VLAN assignment of the OLT profile. Measure isolation and stop under load. |
| 19–24 · Registration and service | Activation up to O5, loss of the signal or of the power confirmation with pending DMA and new registration with OMCI provisioning in a virtual environment. Comparison of eight captures of the virtual ONU and verification of four failure and recovery sequences, with the simulated GEM state confirmed at both ends of each test. The `--serie-qemu` command also checks the continuity between records. | Define OLT, profile and instrumentation. Integrate timing, provisioned authentication and real inventory. Check registration and recovery on both sides. |
| 25–29 · Network and report | Local UDP, TCP, MTU, route and DNS. DHCP lease renewal and loss on the MIPS client, DNS change and blocking of old IPv4 on `pon0` and on virtual VLANs 0, 202, 303, 600 and 4083. DHCP on four ports and on the Ethernet side of a simulated AP. Loss of signal, power, isolation and supervision deadline with open sockets. The `--trafego` command checks eleven rounds with MTU, UDP and simultaneous TCP, 14 DNS queries and the duration of the four recoveries. With `--serie-qemu`, it compares the ZIP, the WAN and the counters of the same run. Test guide and record in the kit. | Measure real access, power and signal failures, recovery and Wi-Fi over radio. Record the results and the proven return procedure. |

After extracting the kit, run `sh onu-id offline`. The example `sh onu-id offline --comparar openwrt/gpon/exemplo-servico.json --json` uses fictitious data. To compare the OLT example with a capture from the virtual driver, use `sh onu-id offline --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --json`. To verify a fictitious recovery sequence, use `sh onu-id offline --recuperacao openwrt/gpon/exemplo-recuperacao.json --json`. The result does not update the boxes. See the format in the kit's `README.md` or in `docs/bench/BENCH-GUIDE.md` in the development tree.

**Planned return for a future RAM test** — keep the fiber disconnected and do not write the image to flash or change the persistent environment. On restart, check the installed version `9c457380`, the profile and the LAN before repeating the test. On a mismatch, stop the test and preserve the records. Resumption after this RAM version still needs confirmation.

## 1. Prepare the PC and the image

- [x] Build the MIPS kernel and OpenWrt with LuCI, check the CRC32 and repeat the build with a byte-for-byte comparison.
- [x] Test the controller in QEMU without a network card, LuCI on MIPS and the isolated Linux bridge.
- [x] Identify the CP2102 on the PC and verify the presence of `fuser`, `sb` and pySerial.
- [x] Provide `./onu-id diagnostico` to check the kit and the port without opening the serial. In the ZIP, use `sh onu-id diagnostico` after configuring `UF_SERIAL`.
- [x] Distinguish the `077b2c6c` and `15685690` kernels on the PC, even with the GPON utility identical in both images.
- [ ] Grant the bench account access to the serial port and confirm that no other terminal is using the adapter.
- [ ] Confirm the UART console at 115200 8N1 and record whether the board is in Linux or in U-Boot. If there are reception errors, resolve them before transferring the image.
- [ ] Load the kit's RAM version in U-Boot, verify the received CRC and check the boot without persistent writes.

## 2. Check the board without fiber

- [x] Confirm on a previous version two intact and identical copies of the factory optical profile, LAN3, the switch interrupt and VLAN 600.
- [ ] Repeat the verifications on the current image. Check device tree, reserved GPIOs, absence of MTD, radio off and `pon0` outside the bridge.
- [x] Display the lane, the reset and the digital controls in LuCI and reject contradictory readings in the MIPS test.
- [ ] Run `sh onu-id conferir` in the kit. Compare the three readings of the profile, lane mode, reset and clock and burst selectors with LuCI. Record the result.
- [ ] Validate the new Ethernet DMA path on the four ports. Note physical numbering, negotiation, loss, errors, throughput and recovery after a link drop.
- [ ] Confirm that the restart brings back the installed version and preserves the original profile. Keep the recovery procedure available.

## 3. Identify and control the transceiver

- [x] Reread A0, A2, A4 and APC after reset with TX blocked, without reapplying the profile. Test mismatches in the four blocks, eight SMBus read errors and loss of the block or of the deadline on the last sample.

- [x] Validate the structure of the Europa profile, the reading of blocks A0, A2, A4 and APC and the discarding of partial state in the virtual test.
- [x] Validate the client before requesting power, reserve the segment in each group of four readings and require the exact length of the blocks. Test SMBus reads in the virtual kernel, check the profile again before startup and end the simulated session if the TX block fails.
- [x] Limit the time between the power request and the interrupt preparation. Verify the deadline, power and TX block at 22 points of the application and 18 of the profile reread.
- [x] Supervise the virtual transceiver while startup is not requested. Test expired deadline, loss of power confirmation and failure of the TX block before the IRQ.
- [x] Display the protection state, the last monitored failure, the phase and the total occurrences in LuCI and in `uf-gpon guard`. Keep the new binding blocked after an unconfirmed shutdown.
- [ ] Identify the mounted component, its revision and the electrical map of TXDIS, TXPWR, interrupt and I²C. Obtain a schematic or measurements of the board.
- [ ] Confirm polarity, power sequence and independent physical blocking of the laser during startup, failure and shutdown. Record measurements with suitable instruments.
- [ ] Verify the I²C0 route and compatibility with the other pins. Integrate the transceiver client after confirming address, timing and side-effect-free reading.
- [ ] Implement the physical power and blocking control, the translation of the profile for the confirmed revision and the independent reading of the applied values.
- [ ] Validate calibration, loss of signal detection and optical measurements on the isolated bench. A software indicator does not prove the power.

## 4. Initialize the lane and the MAC

- [x] Reject startup without a session supervision deadline. Test renewal after a complete verification and expiry before and during a verification in O2. Confirm the interrupt polarity after reset.

- [x] Test in memory the order of operations, the wait limits, bus errors and loss of synchronization.
- [ ] Measure the reference and determine how to verify SerDes synchronization. Confirm dependencies with the switch and recovery after an interrupted reset.
- [ ] Integrate the preparation of lane 0, the MAC reset and the clock and burst controls with confirmed physical blocking. Verify the reset transition and the state of the copper links.
- [ ] Confirm stable reception, LOS, LOF and LOM alarms, frame counter and GPON IRQ. The LAN interrupt tests only the shared route.

## 5. Integrate DMA and switch isolation

- [x] Validate the GMAC transmission reservation, the management ring configuration, each descriptor and the pending interrupt with the channel closed. Check the reservation again during the session.

- [x] Repeat the isolation verification after the lane reset. Test mask, five port conditions, presence of the PON in the last VLAN entry, bus error and expired deadline halfway through the scan. Confirm that no entry was changed by the controller.

- [x] Reject binding `pon0` and the PON VLANs to the bridge in virtual Linux. Reject 802.1ad interfaces, stacked ones or those with an ID reserved by the switch.
- [x] Validate IDs from 1 to 4083 and the counters in LuCI, in the manager and in the PC reader. Preserve an interface replaced by another with the same name and a different index.
- [x] Validate in software the reservation of eight OMCI responses, the dedicated RX queue, the return of descriptors, saturation, the revision change and shutdown with pending frames.
- [x] Check all receive descriptors before opening a new generation. Process PON within the session and keep the LAN on the DSA path. Reject a direct delivery to the lower interface without the corresponding descriptor.
- [x] Test in QEMU a mixed queue with 64 slots, a gap, a copper frame, and address and end-of-ring errors. Check that earlier frames are discarded and that the new service reuses the slots.
- [x] Validate the generation, SID and VLAN on every data transmission through the GMAC. Block the service change in QEMU while descriptors are pending and keep the OMCI reservation during queue saturation.
- [x] Detect a TX command failure, an address change and an expired deadline in the service verification and in the descriptor return. Keep the LAN, OMCI and PON data counters separate in the driver.
- [x] Test in QEMU OMCI reception through the Linux NAPI, waiting with the interrupt masked and resumption after a queue slot is freed.
- [x] Recover in QEMU two DMA completions with no interrupt delivered, with and without a recorded management event. Preserve the LAN event and check for a single response per request.
- [x] Keep the original deadline of the held frame until it is admitted to the queue. Stop the virtual session if the deadline of a held descriptor or of a copy in the queue expires.
- [x] Discard completions from the previous revision when reprovisioning the service. Test a full ring and an out-of-order frame after a gap. Check the accumulated counters in LuCI and in `uf-gpon dma`.
- [x] Integrate interrupt dispatch with the GMAC in the MIPS kernel. Test in QEMU events simultaneous with the LAN, two cases of frames arriving while the interrupt is being re-enabled and five failures of the simulated source.
- [x] Connect the controller to the GMAC transmit driver in the MIPS kernel. Test in QEMU the space reservation, LAN suspend and resume, transmit command failure, late completion and interface shutdown. Check the order of responses in the shared queue and reject 159 single-bit changes in the return of PON data descriptors and another 159 in management descriptors.
- [x] In the virtual controller, reject an unexpected receive type when opening the service and a mismatched transmit GEM when renewing the offer. Test shutdown by the periodic monitor with the lane still synchronized. Verify the queue map on the PC and on emulated MIPS, including table retention after an unconfirmed stop and the block after loss of the GMAC association or uncertain CAM removal.
- [ ] Confirm on the GMAC the received OMCI format, source, reason, SID, size, offset, FCS, CRC handling and TX bit 27. Preserve the LAN DSA tags.
- [ ] Reserve the physical queues and integrate the GMAC interrupts with NAPI on the board. Validate DMA publication, acknowledgment and stop. Measure deadlines and ensure memory is not reused before the stop is confirmed.
- [x] Integrate the VLAN table into the DSA driver in the MIPS build. In the virtual controller, examine 4,096 entries and verify five port conditions, 20 bus failures, loss of acknowledgment, owner change and LAN update.
- [x] Check the PON entries before and after the service is published and on renewal. Also sweep the entries without a grant and withdraw the session if port 5 appears in reserved VLAN 4084.
- [ ] Confirm the control of port 5, of the flow tables and of the VLANs on the physical switch. Integrate the authorized OLT profile with the board scheduler. Check isolation between LAN, management and data under load and during failures.

## 6. Register the ONU and provision the service

- [x] Test 25 failures before and after queuing the Configure_Port-ID acknowledgment. Keep the channel closed and do not repeat the acknowledgment. Test expiry in the middle of the message, four mismatches on opening and six failures with the channel in service, including the mismatch between the response queue and the GMAC.

- [x] Simulate a monitor delay in O5 while the kernel waits for the network lock to be released. Reject data and OMCI before cleanup. Check the withdrawal of the grant, the discarding of old DMA and the new activation.

- [x] Test the TO1 deadline during preparation and the wait in O3 and O4 and up to the final O5 confirmation. Check the virtual controller counters in `uf-gpon gtc` and validate the reading in LuCI with simulated data.
- [x] Simulate O1 to O5, serial number response, ONU-ID assignment, ranging, registration request with fictitious data and activation failures.
- [x] Test basic OMCI, discovery, MIB read and reset, T-CONT, GEM, and service withdrawal and restoration.
- [x] Simulate loss of signal in O5 with a reception still without an interrupt and a response in transit. Confirm the return to O1, MIB cleanup and new registration up to O5. Repeat the OMCI transactions and reject events from the previous session.
- [x] Check the `uf-gpon binding` capture during service, after reprovisioning and after the simulated loss of signal. Invalidate the previous reading and reject encryption changes in the same generation.
- [ ] Identify the bench OLT, version, service profile and registration method. Confirm that the ONU is enrolled with its own authorized identifier.
- [ ] Record the meter model, attenuation, power at the test point and ability to measure bursts. Confirm with the technician the isolated setup and the return procedure.
- [ ] Confirm the byte order of the automatic slot and the burst timings. Integrate the physical events into the controller, test O2, O3, O4 and O5 and check the result on the OLT.
- [ ] Integrate the provisioned authentication method, if required. Keep secrets out of reports and discard temporary data when the session ends.
- [ ] Validate the management channel with the OLT. Confirm the real inventory, the instances, the attributes, the chosen OMCI format and the additional objects required by the contracted profile.
- [ ] Verify OMCC, Alloc-ID, T-CONT, GEM, queues, negotiated encryption and VLANs on the OLT and the ONU. Validate reconfiguration, signal drop and new registration.

## 7. Demonstrate traffic and close out the test

- [x] Block the reopening of each direct VLAN with IPv4 from the previous session and the untagged grant with residual IPv4 on `pon0`. The WAN reading is specific to VLAN 600. Keep the protection after partial withdrawal of two addresses, accept a new configuration after cleanup and signal the block in LuCI and in the offline verifier.
- [x] Test the MIPS DHCP client without terminating the process after the first lease. Check timer-driven renewal, DNS change, unanswered attempts, removal of the IPv4 address and routes, new discovery and explicit release in the same virtual GPON session.

- [x] Obtain eight distinct addresses with the MIPS DHCP client on QEMU VLAN 600. Check the address, the route to the local DNS and the service withdrawal in four failures. Verify the residual IPv4 before removing only the test address.
- [x] Expose the status of VLAN 600 in LuCI and in `uf-gpon wan`. Compare the generation and the authorization with the ONU reading and check the OLT service in local files with `onu-id offline --olt … --onu … --wan …`.
- [x] Check that VLANs 303 and 600 in use are disabled when the OMCI service changes, even when both IDs remain authorized in the new generation.
- [x] Inject loss of signal and of power confirmation with sockets open on `pon0.600`. Check the interruption of UDP traffic and the loss of the route to the peer. Close the test connections, reactivate the VLAN after a new virtual registration and repeat the traffic on the same ports.
- [x] Test bidirectional ARP, UDP and TCP on the virtual interfaces `pon0`, `pon0.600` and `pon0.303`.
- [x] Verify traffic, MTU, temporary route and DNS on VLAN 600 before and after the simulated loss of signal. Reject VLAN activation while the session is inactive.
- [x] Repeat the IP traffic on VLAN 600 after inconsistent offers are discarded in QEMU. Include in the kit the examples and the local file comparator with JSON output.
- [x] Simulate loss of the power confirmation in O5, with management RX and TX pending and no GPON alarm. Check the discarding of the previous state, new provisioning and IP traffic on VLAN 600.
- [x] Compare three complete readings of the virtual controller in each signal, power, isolation and supervision failure. Check the service withdrawal, the session change and the progress of the queues. Keep encryption pending if there is no confirmation.
- [x] Audit reception in the interval between the failure and the resumption of traffic. Check `uf-gpon ingress` in QEMU and the equivalent readings in LuCI. Validate v1, v2 and v3 recovery files on the PC.
- [x] Cross-check the lease readings against the same WAN interface before, during and after each failure in the v4 format. Require blocking of the residual IPv4 and verify the pause before reopening VLAN 600 in the new generation.
- [x] Check the data descriptor balance in the four failures. Show the counters in `uf-gpon data` and in LuCI. Verify on the PC that the pending items were discarded before resumption, with support for the earlier reports.
- [x] Measure in QEMU the round-trip time of identified datagrams and the TCP transfer in both directions. Verify the loss of the route and the interruption of traffic after an isolation failure with connections open.
- [ ] Confirm the service VLAN and the access method. Measure real traffic in both directions, MTU, loss, latency and throughput with an authorized test destination.
- [ ] Test the service's addressing, route and DNS without depending on another interface of the PC. Confirm that the administration network remains isolated.
- [ ] Repeat with power cuts, loss of signal, saturation and service change. Check for the absence of packets from the previous session and for LAN recovery.
- [ ] If Wi-Fi is part of the delivery, test AP association, DHCP, traffic and recovery. Validate repeater operation only in the mode used on the bench.
- [ ] Consolidate the results, limitations and recovery instructions. Permanent installation is a separate decision and is not part of the RAM test.

## Bench record

| Date and CRC32 | Stage | Equipment and revision | Observed result | Next action |
| --- | --- | --- | --- | --- |
| | | | | |
