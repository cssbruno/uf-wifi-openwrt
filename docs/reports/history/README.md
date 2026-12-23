# Earlier UF-WIFI RAM builds

[Current bench results](../../bench/RESULTS.md) · [Current validation report](../REPORT-21d1b9a1.md) · [Earlier attempt log](ATTEMPTS-a45748e5.csv)

Use the CRC32 from a run to find its report. The reports are in Portuguese. The English summaries below include earlier runs without a standalone report. Each result applies to the named build and test environment.

The local `artifacts/` directory holds older RAM kits and QEMU recovery archives. Git excludes these files. Paths in command examples start at the repository root.

## Reports

| RAM CRC32 | Main check |
| --- | --- |
| [a45748e5](REPORT-a45748e5.md) | Settling and cutoff of the optical power |
| [24c774b8](REPORT-24c774b8.md) | Queue draining and service confirmation |
| [5f7b69aa](REPORT-5f7b69aa.md) | OMCI reception memory and configuration |
| [630fff48](REPORT-630fff48.md) | Queue check before releasing traffic |
| [b7b0a20e](REPORT-b7b0a20e.md) | Reset deadlines, controller reads and LAN recovery |
| [3b14c203](REPORT-3b14c203.md) | DMA startup and optical shutdown |
| [24b6e91e](REPORT-24b6e91e.md) | Return of TX descriptors and OMCI responses |
| [6a1be235](REPORT-6a1be235.md) | Management queue state confirmation |
| [e1e151e9](REPORT-e1e151e9.md) | Transceiver protection and profile application |
| [bd2e7550](REPORT-bd2e7550.md) | Data queues, traffic and recovery |
| [0ab3345a](REPORT-0ab3345a.md) | GMAC rings and service recovery |
| [5ea9a3a5](REPORT-5ea9a3a5.md) | Service check and recovery |
| [b936d0e2](REPORT-b936d0e2.md) | Opening of the GPON management channel |
| [d07e6f0b](REPORT-d07e6f0b.md) | Check after reset and loss of supervision |
| [74855386](REPORT-74855386.md) | Service change and DHCP renewal |
| [b36d6d9e](REPORT-b36d6d9e.md) | Offline WAN test on image b36d6d9e |
| [9bdd34fa](REPORT-9bdd34fa.md) | Offline test of image 9bdd34fa |
| [2dbadb40](REPORT-2dbadb40.md) | Offline test of image 2dbadb40 |
| [c79d0149](REPORT-c79d0149.md) | Offline test of image c79d0149 |

## Earlier results

### Supply timing and cutoff on a45748e5

The [earlier report](REPORT-a45748e5.md) covers the minimum settling interval, the deadline for two power-off readings and the simulated protection traces. The [driver tests](../../../openwrt/gpon/test_supply.c) exercise 56 cases each on the host and emulated MIPS. The four recoveries (`artifacts/QEMU-a45748e5.zip`) belong to the earlier run. Hardware timing and optical feedback still require measurements on the identified board revision.

### Data queue shutdown and grant checks on 24c774b8

The [earlier report](REPORT-24c774b8.md) compares six queue readings with the traffic records and four recoveries (`artifacts/QEMU-24c774b8.zip`) from the same run. While gated, the driver now requires independent idle indications in both directions. Before publication it checks the active assignment and GEM observation again after the CAM and GMAC checks. Queue admission and completion on the physical scheduler still need board measurements.

### OMCC receive ring checks on 5f7b69aa

The [earlier report](REPORT-5f7b69aa.md) links queue and traffic observations to its recovery series (`artifacts/QEMU-5f7b69aa.zip`). The driver binds both receive allocations at attachment. It checks the binding across the shutdown fence and takes two independent layout readings before processing each management request and before submitting the reply. Four changes during Set processing in the guest stopped the channel before a reply was posted. The host comparison used synthetic descriptor words. Physical GMAC writeback, IRQ delivery and the scheduler remain unverified.

### Data queue reservation and switch checks on 630fff48

The [earlier report](REPORT-630fff48.md) covers six virtual queue observations and traffic measurements for its recovery series (`artifacts/QEMU-630fff48.zip`). Before opening either direction, the driver checks the allocation and GEM tables again, verifies the VLAN policy and checks both GMAC rings. The guest refused 39 faults in this interval without calling the scheduler's publish operation. A physical scheduler and measurements on the board are still required.

### Lane and MAC reset checks on b7b0a20e

The [earlier report](REPORT-b7b0a20e.md) covers five phase cutoffs and checks of actual register changes in the memory-backed reset test. The simulated controller rechecks the assertion, lane mode, clock and transmitter settings before release. The shared reader rejected 150 incomplete or unexpected read responses on each architecture. The earlier recovery series (`artifacts/QEMU-b7b0a20e.zip`) belongs to that build. The MIPS kernel still excludes the physical reset writer.

### Startup DMA validation and optical shutdown on 3b14c203

The [earlier report](REPORT-3b14c203.md) covers 192 rejected GMAC read faults before O2. At all four simulated outages the controller requested optical shutdown while the poller was still attached, after closing queue admission and masking the management interrupt. The earlier recovery series (`artifacts/QEMU-3b14c203.zip`) belongs to that build. The board still needs an independent interlock and instrumented timing checks.

### PON TX descriptor validation on 24b6e91e

The [earlier report](REPORT-24b6e91e.md) covers CPU-side checks of the pending OMCI replies and the shared transmit ring. The [MIPS and host tests](../../../openwrt/gpon/test_omcc_tx.c) compare 36,720 valid layouts and 1,893,120 inconsistent cases per architecture. The [guest](../../../openwrt/gpon/vm/guest_dma.h) exercises return of ownership and single-bit changes separately for PON data and management. The earlier recovery series (`artifacts/QEMU-24b6e91e.zip`) belongs to that build. The physical writeback behavior remains unverified.

### Management RX feedback on 6a1be235

The [earlier report](REPORT-6a1be235.md) covers independent admission, mask and idle readback for the dedicated management queue. The controller checks both sides of the ACK, initial gate opening, polling, live service and retirement. A positive stop callback alone cannot release the buffers. The host and emulated MIPS tests each checked 384 state combinations and 33 protected retirement cases. The earlier series (`artifacts/QEMU-6a1be235.zip`) belongs to that build. Board register integration remains open.

### Optical client lifetime on e1e151e9

The [validation report](REPORT-e1e151e9.md) covers the driver's pre-power checks, exclusive SMBus status passes and exact lengths for four logical calibration inputs. The virtual adapter exercised 39 rejection cases. The host and emulated MIPS tests each rejected 644 incorrect lengths. The two physical masters remain disabled. The [synthetic trace](../../../openwrt/gpon/exemplo-protecao.json) illustrates the offline protection checker with invented times. The [earlier report](REPORT-e1e151e9.md) records the traffic measurements for the earlier guest recoveries (`artifacts/QEMU-e1e151e9.zip`).

### Bidirectional traffic on bd2e7550

The [11 measured runs for that build](REPORT-bd2e7550.md#traffic-measurements-in-the-guest) and four withdrawals (`artifacts/QEMU-bd2e7550.zip`) share one guest lifetime. Both stacks transferred the full 131,072-byte TCP payload in each direction during the simultaneous test. Each run also covered 32 paired UDP datagrams per side, 32 echoes, the IPv4 MTU boundary and a fresh routed DNS query. The DHCP timer test added three DNS exchanges. The [offline checker](../../../openwrt/offline.py) correlates session, interface, withdrawal and DMA counters. The [bridge test](../../../openwrt/test_bridge.py) measured separate link recovery for all four virtual LANs and one Ethernet peer representing the AP. Neither test involved an optical signal or radio.

### Queue selection and release on bd2e7550

The [report for that build](REPORT-bd2e7550.md) covers the authorized routes and independent queue checks. A new offer must match one entire route. Before touching the CAM, the controller verifies the reserved map, slot, decoder and both gates. The data owner must confirm the gate states again before and after publication, on refresh and after quiescence. The virtual scheduler supplies all three example routes. No physical queue layout or gate mapping is assumed for the board.

### Shared GMAC readback on 0ab3345a

The [Portuguese report](REPORT-0ab3345a.md) records the host and guest results for that build. The pinned GMAC now exposes a read-only `uf-gpon gmac` diagnostic. The local Ethernet test requires two successful checks around the three pings. The host and emulated MIPS runs changed all 256 bits individually in a simulated register bank. Both rejected the 97 changes covered by the masks. The diskless guest exercised failures at attachment, during the management grant and with the channel active. Physical GMAC readback, separate queue ownership and optical registration remain unverified.

### GEM readback and IPv4 isolation on 5ea9a3a5

The [Portuguese report](REPORT-5ea9a3a5.md) records a byte-identical rebuild and two identical 54-file kits. The compiler still reports the inherited `/soc` unit address warning. The host checked all 23 register regions and the bus translation. All 215 full, 193 overlapping quick and 38 emulated MIPS tests passed. A separate private bridge test delivered 480 ordered frames across 20 paths after port recovery.

The guest rejected 45 faulty GEM observations and a later change during service. All four recovery records have matching synthetic clear indications and pass both individual and series checks. The Linux guest verified residual IPv4 handling on the parent and VIDs 0, 202, 303, 600 and 4083. All 352 UDP echoes returned. Physical GEM readback, transceiver control, GMAC queue ownership, OLT registration and radio remain unverified. The following sections describe earlier builds.

### Management channel opening on b936d0e2

The [Portuguese report](REPORT-b936d0e2.md) covers validation before and after the MAC queues a Configure_Port-ID acknowledgement. The controller checks the gated management ring, GMAC TX binding, pending source, mapping and switch isolation. A failed check prevents the stream from opening. The watchdog also detects changes to the active management TX reservation.

The image, device tree and manifest matched on rebuild. The existing `/soc` unit-address warning remains. The host suites passed 200 full and 178 overlapping quick tests. All 38 MIPS tests and the separate isolated bridge test passed. Two builds of the 50-entry kit (`artifacts/UF-WIFI-RAM-b936d0e2.zip`) produced SHA-256 `54f660a7d350d1788350ab80452af9c53c5c54d71ae24d24e7c4c38e0b579317`.

The diskless guest verified the 18 paired failure cases, expiry after word three and a changed TX reservation on the active channel. The 44 automatic O5 entries include those 38 fault trials. All 352 virtual UDP probes returned across 11 traffic runs. The four v4 records (`artifacts/QEMU-b936d0e2.zip`) include the DMA and VLAN 600 observations. Encryption remains unconfirmed on both active observations in each record.

### Post-reset checks and session supervision on d07e6f0b

The [Portuguese report](REPORT-d07e6f0b.md) describes the extra optical readback, the 4,096-row VLAN scan after lane reset and the supervision deadline for an active session. The board owner must supply both time limits. The guest uses a simulated IRQ, synthetic feedback and an emulated switch. The image still lacks a physical optical controller and a verified GPON DMA binding on this board.

The RAM image, device tree and manifest matched byte for byte on rebuild. The existing `/soc` unit-address warning remains. The host suites passed 200 full and 178 overlapping quick tests. All 38 MIPS tests and the separate isolated bridge test passed. Two builds of the 50-entry kit (`artifacts/UF-WIFI-RAM-d07e6f0b.zip`) produced SHA-256 `956fa1bfa6ab52afe9327cd7158caae02c2e0d7f6cbbf6dabd6c56faa51a1aa4`.

The guest rejected 24 post-reset faults and exercised two supervision timeouts in O2. The four QEMU records (`artifacts/QEMU-d07e6f0b.zip`) link each O5 withdrawal to the old and new grants, the pending descriptor and the VLAN 600 IPv4 state. Encryption remains unconfirmed on both active samples. The MIPS client obtained eight leases. All 352 virtual UDP probes returned. These measurements apply only to the guest.

### DHCP lifetime and residual IPv4 on 74855386

The [Portuguese report](REPORT-74855386.md) covers the MIPS client during timed renewal, loss of DHCP replies and recovery under the same virtual GPON grant. The driver blocks opening the boot VLAN when IPv4 addresses survive withdrawal of a grant. The guest exercises partial cleanup and static configuration. The `wan=v2` record includes the block state. The offline tool also accepts older v1 captures.

Two builds of the RAM image, device tree and manifest matched byte for byte. The existing `/soc` warning remains. The host suites passed 197 full and 175 overlapping quick tests. All 38 MIPS tests and the separate LAN bridge test passed. Two builds of the RAM kit (`artifacts/UF-WIFI-RAM-74855386.zip`) matched at SHA-256 `78fad832859d1787157ce8de48510d3fb8d4e3e975eeb5c671d117a4c58bdb0a`.

### VLAN 600 and IPv4 for b36d6d9e

The [Portuguese report](REPORT-b36d6d9e.md) covers the MIPS DHCP client in a diskless guest. The guest uses two isolated Linux network namespaces and a simulated PON. LuCI and `uf-gpon wan` display the permission, link state and IPv4 count for the boot VLAN. The board still starts with automatic WAN configuration disabled. No provider access method is assumed.

The RAM image, device tree and manifest matched on rebuild. The existing `/soc` unit-address warning remains. The host passed 195 full and 173 overlapping quick tests. All 38 MIPS tests and the separate LAN bridge test passed. Two builds of the RAM kit (`artifacts/UF-WIFI-RAM-b36d6d9e.zip`) matched at SHA-256 `d531e118d2f31c5896ba33a92fb2bd007d7242202f9545f97890acb693a93387`.

### Shared Ethernet RX and service changes for 9bdd34fa

The [Portuguese report](REPORT-9bdd34fa.md) records the artifacts and guest measurements. The RAM image, device tree and manifest matched on rebuild. The existing `/soc` unit-address warning remains. The host suites passed 192 full and 170 overlapping quick tests, plus 38 MIPS tests and the separate isolated bridge run. The C suites passed Clang AddressSanitizer and UndefinedBehaviorSanitizer.

The GMAC marks completed in-band slots when binding a generation. Only validated PON frames enter the synchronous receive path for `pon0`. Copper traffic keeps its DSA and GRO path. The 1,024-slot MIPS ring and the 64-slot synthetic ring share the admission and rearm code. The guest uses a NAPI budget of 16. It checks SID and VLAN reuse, an unfinished slot, a copper frame, two damaged descriptors, stale drops and reuse after wrap. The real scheduler still has to inhibit and drain old hardware traffic before publication.

Two builds of `UF-WIFI-RAM-9bdd34fa.zip` matched at SHA-256 `be2f5e8ffce2f6032b1a05ea56ea3af7584c0b44e994faa63742da779fdfc836`. The v3 recovery comparator checks RX admission and TX retirement between withdrawal and the quiet sample after reactivation. The v1 and v2 formats remain supported.

### Shared TX ring and service changes for 2dbadb40

The [Portuguese report](REPORT-2dbadb40.md) records the artifacts, measurements and remaining checks. The MIPS RAM image, DTB and manifest matched on rebuild. The existing device tree warning on `/soc` remains. The full suite passed 190 tests and the overlapping quick suite passed 168. The 38 MIPS tests and separate private bridge test passed. The core, channel, activation and storage tests also passed Clang AddressSanitizer and UndefinedBehaviorSanitizer.

The UF-WIFI GMAC rejects ordinary Ethernet submissions targeting port 5. PON data uses a separate producer on the shared TX ring. The guest used the same DMA helpers with a simulated device and manually returned ownership. It filled seven Ethernet slots without starving OMCI. Replacing a grant on SID 87 and VLAN 600 exhausted the retry budget while an old slot remained busy. A fresh offer succeeded after reclaim. A failed command, altered completion address and two deadline violations each retired a generation. Neither of the timeout tests reclaimed an owned buffer.

The final guest run reported 894 posted PON descriptors, 886 valid completions, eight deliberate discards and no pending slots before detach. Each of the three monitored outages held one revoked slot across the outage sample. The supply test canceled it after a simulated engine stop. The signal and isolation tests returned ownership late. All three offline comparisons flagged unconfirmed encryption on both active captures. The guest completed five automatic O5 entries and 320 UDP echoes without loss. Physical scheduling, timing and transmission remain unverified.

Two builds of `UF-WIFI-RAM-2dbadb40.zip` matched at SHA-256 `6d42150d4b6db28a4c5435d075cd2d11eec79ccb45f4311b2784753fb15347b2`. All 48 files were checked in the extracted kit. It compared seven service samples and all three recovery sequences in v1 and v2. The v2 comparisons also detected unretired descriptors in altered samples. The kit rejected an unexpected field and a damaged RAM image.

### Switch VLAN ownership and recovery for c79d0149

The [Portuguese test report](REPORT-c79d0149.md) lists the artifacts, measurements and remaining physical checks. The RAM image, DTB and checksums matched on a local rebuild. The existing `/soc` unit-address warning remains. The full suite passed 187 tests and the overlapping quick suite passed 165. The 38 MIPS tests and the separate isolated bridge run passed. The bridge test used four virtual copper links, DHCP, an AP peer and PON separation.

The MIPS build links the VLAN callbacks to the RTL960x DSA driver. The guest tests the same transaction with a synthetic table. The initial pass inspected 4,096 rows, rejected five invalid port settings and refused a foreign membership in row 4095. The guest injected failures at all 20 table accesses in a four-row install. It tested a lost completion, a dropped write, dynamic LAN resync, a reassigned row and rejection of stale grants. The active grant was checked before and after publication, on renewal and in the watchdog. A periodic scan found PON membership on bridge VID 4084. Shutdown removed only the service entries. The foreign bit survived until the simulated owner removed it.

The final diskless run reached `UF_ONU_VM_OK` with five automatic O5 entries, nine activation expirations, three polled events and five interrupt faults. Seven binding captures and eleven protection snapshots passed the host checks. All three recovery comparisons identified unconfirmed encryption before and after the interruption. The tests measured ten IP exchanges including seven on VLAN 600, 320 UDP echoes without loss and 327,680 TCP bytes in each direction. None of the timing measurements establish physical GPON performance.

Two builds of `UF-WIFI-RAM-c79d0149.zip` matched at SHA-256 `2007816d4caebff514936e7205eb2e8317196af372116d62dc026ce7a0268a3c`. The archive contained 48 files and the extracted manifest check passed. The kit accepted the synthetic example, flagged the expected differences in the guest captures and rejected both an unexpected field and an image with a flipped bit.

### Activation deadline and GPON interrupts for 300cab57

The RAM image, DTB and checksums matched a second build. The existing `/soc` unit-address warning remains. The full host suite passed 182 tests and the overlapping quick suite passed 160. All 38 MIPS tests passed. The isolated bridge test verified four virtual LAN links, DHCP, AP connectivity, recovery and PON separation.

The diskless guest reached `UF_ONU_VM_OK` with `gtc=v1 o5=4 to1=9 polled=3 irq_faults=5`. Eight new expiration cases cover two serial slot writes, the O3 and O4 waits, the upstream ONU-ID update and three points around the final O5 transition. Together with the existing timeout case, all nine expired attempts stopped without a successful O5 entry. In five separate attempts the controller detected a changed mask, a closed switch gate or an acknowledgment failure. It preserved unrelated interrupt bits and left the pending history unread.

During one successful activation the guest withheld the interrupts for overhead, assignment and ranging. The watchdog drained each message once and left the LAN event pending. Delayed interrupts caused no duplicate reads. A real OLT, the timing of the optical bursts and the physical interrupt line remain untested.

Two builds of `UF-WIFI-RAM-300cab57.zip` matched at SHA-256 `1137a8e0a99f4b51dfab9095c47efa9c0e13d7fe33b88b263c0bf7ba37e308be`. The archive contained 47 files and the extracted manifest check passed. The offline comparison accepted the first two guest service captures and flagged the expected encryption and VLAN differences in the remaining four. It also rejected a copy of the image with one bit flipped.

### VLAN lifetime and isolation for 786d23c6

The RAM image, DTB and checksums matched a local rebuild. The existing `/soc` unit-address warning remains. The host suites passed 181 full and 159 overlapping quick tests. The MIPS suite passed 38, including five VLAN worker tests with the image's BusyBox shell. The isolated Linux bridge test passed DHCP, link recovery, AP peer and PON separation checks.

Inside QEMU a Linux bridge accepted a dummy Ethernet port and rejected both `pon0` and `pon0.600`. The kernel refused reserved VIDs 4084 and 4094, an 802.1ad upper and a nested VLAN. OMCI reprovisioning closed VLANs 303 and 600 while both were in use. A manually recreated 303 with a new interface index survived withdrawal. The worker removed its own 4083.

The guest exercises loss of signal and loss of supply feedback with open TCP and UDP sockets. The first run exposed a test fixture problem. After withdrawal an ordinary TCP close left the client port busy during reconnection. The fixture now aborts its two TCP endpoints after each forced loss. This is application cleanup. The driver closes the active VLAN and leaves address and socket management to the caller. The repeat run reached `UF_ONU_VM_OK`. Both withdrawals deactivated the VLAN, blocked the old UDP sender and left a fresh socket without a route to the peer. After each fresh O5 grant the VLAN remained down until the test explicitly opened it. Both reconnects used the same addresses and ports without `SO_REUSEADDR`. Nine IP exchanges passed, including six on VLAN 600. Physical port isolation and traffic after a real OLT reconfiguration remain unverified.

Two builds of `UF-WIFI-RAM-786d23c6.zip` matched at SHA-256 `442c9f5106da6daf681c6794d6d1498df7251a3a09366392afd26c8cb72e1656`. The 47 extracted files matched the manifest. With identical synthetic grants on both sides the offline checker accepted VIDs 1 and 4083, flagged 4084 and 4094 and rejected a damaged copy of the RAM image.

### OMCI receive recovery for 8df61b53

The local rebuild matched the image, device tree and checksums byte for byte. The kernel map includes `onu_dma_show`. The existing `/soc` unit-address warning remains. The full host suite passed 179 tests, the overlapping quick suite passed 157 and the MIPS, Wi-Fi and LuCI suite passed 33. The isolated bridge test verified DHCP, four virtual LAN links, recovery, the simulated AP peer and separation from PON.

The diskless VM filled the CPU receive queue and the DMA ring. A provisioning change invalidated eight completed descriptors. A second change invalidated one more behind a gap. The guest confirmed that retries and admission preserved the first deadline. An expired CPU copy and an expired held descriptor each stopped their session. Two later completions arrived without an interrupt. The watchdog restarted NAPI for both, acknowledged only the latched management event and left the LAN event intact. Each request produced one cached reply.

The host checks four `uf-gpon dma` snapshots alongside six service captures and nine protection snapshots. The final DMA totals include 45 RX admissions, 33 confirmed TX completions, two stalls, nine stale descriptors, two recoveries and two expired RX deadlines. The VM used a synthetic owner and a test timeout. Queue selection, interrupt registers, DMA isolation, timing and the optical path still need board evidence.

Two builds of `UF-WIFI-RAM-8df61b53.zip` produced the same 47 files and SHA-256 `c084b17f1f520255f5c5f5c3f4c53429f29f5ad6400f15c7a1628e81c8e93df8`. The extracted kit verified its manifest, compared all six guest service captures and rejected a deliberately corrupted copy of the RAM image.

### Transceiver supervision and recovery for 8e1a470c

The MIPS kernel, DTB and checksums matched the second local build. The kernel map contains the startup watchdog, supply check and `onu_guard` reader. The existing `/soc` unit-address warning remains. The full host suite passed 179 tests, the overlapping quick suite passed 157 and the MIPS, Wi-Fi and LuCI suites passed 33. DHCP, recovery and PON separation passed in the isolated bridge test.

The [profile harness](../../../openwrt/gpon/test_europa.c) injected expiration at 22 staging boundaries and 18 recheck boundaries per profile. Eight synthetic profiles passed Clang AddressSanitizer and UndefinedBehaviorSanitizer. The guest drove six additional startup failures. They covered expiration while waiting for start, loss of supply feedback, loss of TX inhibition, an expired start request and expiration during both profile passes. Each stopped the virtual transceiver without opening the IRQ route or consuming an epoch.

The diskless guest reached `UF_ONU_VM_OK` with nine bidirectional IP tests, including six on VLAN 600. Independent supply feedback failed in O2 and O5. In O5 the controller had a completed receive descriptor and an outstanding management reply. It retired the service, rejected stale completions and needed a newly qualified attachment. The guest provisioned a fresh O5 service and resumed traffic on VLAN 600. An earlier fixture limit of 13 acknowledgements prevented this extra session. The guest now bounds acknowledgements by the number of prepared sessions and checks the final total of 16.

The host checked six binding snapshots and nine guard snapshots. The guest preserved the last trip through recovery, reported a later GEM discrepancy separately and blocked reattachment when shutdown could not be confirmed. No real supply pin, transmitter, management DMA channel or OLT participated. The [startup rules](../../../openwrt/gpon/README.md#supervising-optical-startup) require independent board protection and a measured deadline.

Two builds of `UF-WIFI-RAM-8e1a470c.zip` matched byte for byte. The 47 extracted files included the checksum manifest, updated bench guide and roadmap. The offline comparison returned the expected status for matching, unknown, conflicting, unavailable and malformed readings.

### Live data mapping and service snapshots for 37ac3c7a

The MIPS image, DTB and checksums matched a second local build. The existing `/soc` unit-address warning remains. The full host suite passed 178 tests. The overlapping quick suite passed 156. The MIPS, Wi-Fi and LuCI suites passed 33 tests. The isolated bridge test verified DHCP, link recovery and PON separation. These checks used no physical serial port or board.

The diskless QEMU guest completed eight IP tests, including five on VLAN 600. It rejected a conflicting encryption report in the same generation, a changed RX decoder during publication and a changed upstream GEM on a repeated offer. Each failure retired the affected data generation while keeping management available. VLAN 600 carried traffic again after a fresh offer. A further GEM discrepancy during periodic monitoring shut down the simulated session even though the frame counter advanced. Table tests covered different RX and TX indices, all-ones and failed reads and preservation of CAM entries when a changed TX mapping persisted after quiesce.

The host checked five [service captures](../../../openwrt/gpon/README.md#reading-a-provisioned-service) emitted by the guest. The first matched the [synthetic OLT record](../../../openwrt/gpon/exemplo-olt.json). A delete and new Create changed revision 4 to 6 and generation 9 to 10. The simulated LOS test moved from epoch 45 to 46, with a fresh VLAN 600 grant and no encryption observation. The final offer reached generation 15. The comparator returns 1 for unknown encryption and 2 for malformed or unavailable captures. Neither the synthetic observation nor the guest's O5 state confirms encryption or registration at a physical OLT.

Two builds of `UF-WIFI-RAM-37ac3c7a.zip` matched byte for byte. The extracted kit passed its checksum manifest and both comparison modes. The capture tests included a matching service, unknown encryption, a different GEM, an unavailable service and an unexpected field. No input values from the rejected field appeared in the report.

### GMAC interrupt and OMCI reception for c1e6a225

The MIPS build linked `rtl9607c_gmac_rx_poller` with the controller and verified the NAPI and IRQ entry points in the kernel map. The image, device tree and checksums matched a second build byte for byte. The existing `/soc` unit-address warning remains. The 174 host tests, 152 overlapping quick tests, 33 MIPS, Wi-Fi and LuCI tests and the private Linux bridge checks passed.

The diskless guest used a second Linux interrupt for the simulated GMAC. The [interrupt tests](../../../openwrt/gpon/vm/guest_dma.h) covered Ethernet alone, concurrent Ethernet and OMCI, a stale latch before activation and a descriptor arriving at unmask with and without a new latch. An unreadable source, failed mask, lost acknowledgement, failed unmask and stuck latch each caused a controlled shutdown. The controller kept the source masked while the software queue was full and rejected the retained request after the service revision changed.

The guest ran the baseline and extended OMCI exchanges through the management interrupt and Linux NAPI. The real GMAC handler dispatches an attached management source independently of LAN events. No board implementation supplies the interrupt mask, latch, acknowledgement or ring programming operations yet. No serial port, flash, optical hardware or OLT was used.

The first recovery run found the remote VLAN parent down after its network namespace changed. Bringing up the guest peer before creating each VLAN fixed the test setup. The full rerun reported `UF_ONU_VM_OK`. At O5 the guest injected LOS with one completed RX descriptor awaiting an interrupt and one outstanding DMA reply. The controller returned to O1 and cleared its session state. The guest supplied a fresh, inhibited MAC reset and repeated activation and OMCI provisioning with the original transaction IDs. A delayed completion, RX request and stream from the previous epoch were rejected. Seven IP exchanges passed, including VLAN 600 before and after the loss. This exercise assumes a reset that clears the guest's management table and interrupt latch. The board's behavior is unverified.

### Offline coverage of the 29 bench items for 87e80c00

The MIPS image, device tree and checksums matched the rebuild byte for byte. The upstream `/soc` unit-address warning remains. The full host suite passed 174 tests and the overlapping quick suite passed 152. The MIPS, Wi-Fi and LuCI suites passed 33 tests. The [offline command](../../../openwrt/offline.py) verified the image and compared the [synthetic service records](../../../openwrt/gpon/exemplo-servico.json). The tests covered matching VLAN sets in different orders, mismatches, invalid settings on both sides and rejection of duplicate or unknown fields.

The diskless Linux guest reported `UF_ONU_VM_OK`. A memory-backed supply and lane exercised feedback checks, seven startup faults, a busy interrupt mask and incompatible polarity. The controller shut down without changing the foreign IRQ settings. When the guest lost the power-off acknowledgement at conduit shutdown, bringing the link back up could not start another session. The reset writer remains outside the linked MIPS kernel.

The switch test rejected foreign PON paths in all eleven masks and injected a bus failure at each step of opening and closing the CPU–PON path. The guest checked RX descriptor publication, six layout and acknowledgement faults and retention of buffers during uncertain DMA shutdown. The periodic check accepted counter wrap and stopped on stalls, backward counts, lost isolation, LOS, LOF and LOM. RX and TX rejected unprovisioned and stacked tags.

Five IP exchanges across `pon0`, `pon0.600` and `pon0.303` checked bidirectional UDP and TCP, a 1,500-byte IPv4 MTU, a synthetic DNS exchange over a temporary route and loss of reachability after route removal. A separate private Linux bridge passed forwarding, port loss, recovery and DHCP checks on four virtual LAN ports and a virtual AP bridge port. All five clients recovered their original leases. The PON peer received no DHCP offer or bridge traffic.

No physical serial port, flash, radio, GMAC, transceiver or OLT was used. The [roadmap](../../planning/ROADMAP.md) lists the remaining hardware integration work and the evidence required for each group. The test results establish no optical power, real O5 state, Wi-Fi association or internet connectivity.

### OMCI, service recovery and GMAC RX preparation for 8d0c5381

The MIPS rebuild reproduced the image, device tree and checksums byte for byte. The full host suite passed 168 tests. The overlapping quick suite passed 148. The Wi-Fi, MIPS and LuCI suites passed 33 tests and the isolated bridge check passed. The channel test produced identical output on the host, under AddressSanitizer and UndefinedBehaviorSanitizer, and as a static big-endian MIPS program under QEMU.

The [test profile](../../../openwrt/gpon/README.md#common-baseline-profile) exercised the nine mandatory G.984 classes and GAL Ethernet. Baseline discovery returned ten rows before provisioning. Extended discovery returned eleven rows after provisioning. The [channel test](../../../openwrt/gpon/test_channel.c) checked all 65,536 Get masks for each of the ten classes against an independent table of field widths. It compared both formats, checked the baseline size limit and verified when Create and Set must include attribute masks. It also checked frozen values, CRC, duplicate requests, changed trailing bytes, GEM pointer updates and administrative lock.

The virtual Linux kernel reported `UF_ONU_VM_OK`. Three extended OMCI replies passed through DMA alongside the fourteen baseline replies. The test included a 1,980-byte RX frame and a failed integrity check. It refused incompatible or occupied rings. The guest also exhausted the reservation retries, withdrew a pending offer and restored service after two transient failures. It verified the live and detached service snapshots and bidirectional IP traffic.

The PC identified the CP2102 on `/dev/ttyUSB0` without opening it. This account still lacked read and write access. No boot, physical DMA, optical registration or flash operation took place for this build.

### GMAC transmit integration for ac631e73

The MIPS build verifies that the controller imports `rtl9607c_gmac_reserve`, `rtl9607c_gmac_submit` and `rtl9607c_gmac_release`, that the GMAC object defines them and that all three reach the linked kernel. Management TX and Ethernet use the same descriptor ring, spinlock, timer and poll command. No board scheduler requests a management binding in this build.

The guest exercised the shared port code with a virtual netdev and a synthetic TX poll command. The reservation stopped the LAN queue when only eight slots remained. Releasing it or reclaiming an Ethernet slot woke the queue. The guest rejected a mismatched conduit, a short frame, stale submissions and a fault before publication. A simulated command failure after publication left one mapping pending, blocked duplicate submission and prevented rebinding until late reclaim. Bringing the interface down detached the automatic scheduler. Reservation and posting failed while it stayed down.

The guest reported `UF_ONU_VM_OK` and verified fourteen scheduled OMCI replies. The 168 host tests, 33 Wi-Fi, MIPS and LuCI tests and the isolated bridge test passed. The GMAC register write, IRQ, actual 48-byte framing, reception mode and physical stopping time remain unverified on the board.

### Management NAPI tests for a4de420b

The Linux guest started with one queued request and eight completed DMA descriptors. With a budget of three, NAPI took three passes to fill the eight software slots and left the ninth request in its descriptor. The simulated RX interrupt stayed masked. Dequeuing one request scheduled a fourth pass, which returned the descriptor and rearmed the interrupt. The guest rejected scheduling after shutdown. Corrupting a buffer address or the end marker stopped the session.

The guest finished with `UF_ONU_VM_OK`. The full host suite passed 168 tests. The Wi-Fi, MIPS and LuCI suites passed 33 tests, and the isolated Linux bridge test passed. The MIPS kernel includes the poll function. Only the guest binds it to a queue. Testing the physical interrupt, OMCI metadata and DMA shutdown on the UF-WIFI remains pending.

### Optical startup tests for 15685690

The guest registers a Linux I²C adapter with an SMBus byte-data callback. It checks all eight status transactions at staging and all eight again at start. Tests cover detachment without starting, a change to A0, loss of the inhibit before start and an I²C failure at each of the eight start reads. After failure, the same binding cannot start again. No interrupt is requested and no new epoch begins.

The IRQ tests include five additional inhibit failures. One interrupts the serial slot after three words. Four test the hold, upstream ID, downstream ID and resume boundaries. The guest checks the precise last accepted state and verifies that the session stops. No physical I²C master or transmitter was activated.

The host suite passed 168 tests. The optical profile tests passed again with AddressSanitizer and UndefinedBehaviorSanitizer. The Wi-Fi, MIPS and LuCI suites passed 33 tests. The isolated bridge test passed. The LuCI test rejects inconsistent digital snapshots and distinguishes a selected GPON lane from a measured link. The PC diagnostic verified the RAM image and detected the CP2102 with insufficient permissions before opening the port. See the [bench checklist](../../planning/ROADMAP.md).

The RAM kits for `077b2c6c` and `15685690` contain identical `uf-gpon` scripts. Their kernel notes differ. The image builder checks the 84-byte section against the linker symbols. The USB command `sh onu-id conferir` checks the digest of `/sys/kernel/notes` against the local kernel before and after three idle samples. This version check does not read the installed firmware or attest every byte of a running kernel. Live UART confirmation remains pending.

### Management RX ring tests for 077b2c6c

The MIPS build checks that `uf_omcc_poll` is present in the kernel. The diskless Linux guest supplies a dedicated RX ring with eight coherent 64-byte buffers. The guest checks the allocation limits, overlapping or overflowing DMA ranges and exclusive ownership. A budget of zero leaves completed descriptors untouched. A delayed head blocks later completions. A malformed length consumes one unit of budget and the next valid frame still reaches the software queue.

The ninth request waits in its DMA slot until the first dequeue. A second test changes the T-CONT while seven old requests wait in software and one waits in DMA. All eight are rejected as stale. The guest keeps an unread descriptor across shutdown and verifies that fenced cleanup clears the ring. Changes to the buffer address and end marker each trigger teardown. These tests use synthetic completions. The board still needs a verified hardware queue, framing and optical control.

The full host suite passed 163 tests. The Wi-Fi, MIPS and LuCI suites passed 33 tests under Bubblewrap. The isolated bridge test also passed. The core, activation and channel tests produced identical output as static big-endian MIPS binaries and native Clang binaries with AddressSanitizer and UndefinedBehaviorSanitizer.

### Shared TX ring tests for 84b10cb4

The host tests cover each head and tail position for power-of-two rings from 2 through 2,048 descriptors, both with and without a management reservation. The MIPS build uses the same admission check before padding a LAN frame, after posting it and when deciding whether to wake the queue.

The guest requires eight free slots before the controller programs the management route or queues its acknowledgement. The test also checks rejection of an old epoch, wrong stream, wrong GEM, repeated cookie and changed routing word. Detaching a management owner leaves one reply pending. The guest reclaims it without delivering a completion to the next owner, then verifies both Ethernet frames queued across the change. The board has no active management binding.

### DMA tests for 33b4839a

The full host suite passed 163 tests and the MIPS and LuCI suites passed 33. The isolated bridge test also passed. The descriptor tests in `test_core.c` ran separately as a big-endian MIPS binary and with Clang AddressSanitizer and UndefinedBehaviorSanitizer on the host.

The diskless guest used the Linux DMA API with synthetic RX descriptors and TX completions. It checked 4,096 RX lengths and rejected a mismatched DMA address. Eight OMCI replies and seven Ethernet frames filled the test ring. Releasing one descriptor let the pending ninth reply proceed. The guest confirmed cancellation with a reply still outstanding and finished with `UF_ONU_VM_OK`. The independent network tests passed UDP and TCP on `pon0`, `pon0.600` and `pon0.303`.

The UF-WIFI has yet to boot this revision. The board driver uses the new descriptor code for Ethernet only. Physical management traffic, transceiver control and OLT registration remain unverified.
