# UF-WIFI bench results

This bench UF-WIFI boots OpenWrt with LuCI from bank 0. Only one firmware image is installed. The original is in a private PC backup. GPON events, optical power and OLT registration remain unverified.

## Current build

Run `python3 -B scripts/bench_kit.py` from the repository root to assemble the RAM image and USB tools. It verifies the extracted files and runs the image checker without a device. The [Portuguese bench guide](gpon/BANCADA.md) is included in the archive.

| Check | Result |
| --- | --- |
| RAM image | `UF-WIFI-RAM.uImage`, 4,138,919 bytes, CRC32 `21d1b9a1`. Host and guest tests only |
| Installed image | Bank 0, 4,110,823 bytes, CRC32 `9c457380` |
| Device tree | `UF-WIFI.dtb`, 9,511 bytes. Compared with `fadc6046`, only the switch interrupt parent, input and name changed |
| Rebuild | Image, device tree and [checksums](SHA256SUMS) matched byte for byte on a local rebuild |
| Kernel | Linux 6.18.68 for big-endian MIPS32r2, with the read-only GPON monitor and native ONU driver including the automatic serial slot and threaded GTC interrupt handler |
| Initramfs | 459 entries. Radio disabled, no embedded Wi-Fi key, identity or flash tools. LuCI over HTTPS on the management LAN, with DHCP leases and no gateway or DNS advertisement |
| Hardware validation | `9c457380` passed the bank 0 trial and two automatic startups. The profile and VLAN 600 loaded. HTTPS login worked after the old image was removed. LAN3 answered 3/3 local pings at 1 Gb/s full duplex. No optical service. |

The build checks the compiled monitor for the `regmap_read` dependency and rejects register write helpers. It also checks the compiled GPIO validation and the early return in the generic regmap debugfs registration function. The [image verifier](image.py) checks CRCs, the load addresses, the embedded kernel configuration, radio files, device tree and initramfs.

### OMCC RX preparation on 21d1b9a1

The [current report](RELATORIO-21d1b9a1.md) covers the shared GMAC layout and the dedicated source before descriptor initialization, before publishing the base address and after readback. The [ring tests](gpon/test_omcc_ring.c) cover 50 refusals each on the PC and MIPS. The [queue readings](gpon/exemplo-filas.json), [traffic records](gpon/exemplo-trafego.json) and [four recoveries](QEMU-21d1b9a1.zip) are from the virtual controller. The physical ring selector, completion source and idle indication still require board integration.

### Supply timing and cutoff on a45748e5

The [earlier report](RELATORIO-a45748e5.md) covers the minimum settling interval, the deadline for two power-off readings and the simulated protection traces. The [driver tests](gpon/test_supply.c) exercise 56 cases each on the host and emulated MIPS. The [four recoveries](QEMU-a45748e5.zip) belong to the earlier run. Hardware timing and optical feedback still require measurements on the identified board revision.

### Data queue shutdown and grant checks on 24c774b8

The [earlier report](RELATORIO-24c774b8.md) compares six queue readings with the traffic records and [four recoveries](QEMU-24c774b8.zip) from the same run. While gated, the driver now requires independent idle indications in both directions. Before publication it checks the active assignment and GEM observation again after the CAM and GMAC checks. Queue admission and completion on the physical scheduler still need board measurements.

### OMCC receive ring checks on 5f7b69aa

The [earlier report](RELATORIO-5f7b69aa.md) links queue and traffic observations to its [recovery series](QEMU-5f7b69aa.zip). The driver binds both receive allocations at attachment. It checks the binding across the shutdown fence and takes two independent layout readings before processing each management request and before submitting the reply. Four changes during Set processing in the guest stopped the channel before a reply was posted. The host comparison used synthetic descriptor words. Physical GMAC writeback, IRQ delivery and the scheduler remain unverified.

### Data queue reservation and switch checks on 630fff48

The [earlier report](RELATORIO-630fff48.md) covers six virtual queue observations and traffic measurements for its [recovery series](QEMU-630fff48.zip). Before opening either direction, the driver checks the allocation and GEM tables again, verifies the VLAN policy and checks both GMAC rings. The guest refused 39 faults in this interval without calling the scheduler's publish operation. A physical scheduler and measurements on the board are still required.

### Lane and MAC reset checks on b7b0a20e

The [earlier report](RELATORIO-b7b0a20e.md) covers five phase cutoffs and checks of actual register changes in the memory-backed reset test. The simulated controller rechecks the assertion, lane mode, clock and transmitter settings before release. The shared reader rejected 150 incomplete or unexpected read responses on each architecture. The [earlier recovery series](QEMU-b7b0a20e.zip) belongs to that build. The MIPS kernel still excludes the physical reset writer.

### Startup DMA validation and optical shutdown on 3b14c203

The [earlier report](RELATORIO-3b14c203.md) covers 192 rejected GMAC read faults before O2. At all four simulated outages the controller requested optical shutdown while the poller was still attached, after closing queue admission and masking the management interrupt. The [earlier recovery series](QEMU-3b14c203.zip) belongs to that build. The board still needs an independent interlock and instrumented timing checks.

### PON TX descriptor validation on 24b6e91e

The [earlier report](RELATORIO-24b6e91e.md) covers CPU-side checks of the pending OMCI replies and the shared transmit ring. The [MIPS and host tests](gpon/test_omcc_tx.c) compare 36,720 valid layouts and 1,893,120 inconsistent cases per architecture. The [guest](gpon/vm/guest_dma.h) exercises return of ownership and single-bit changes separately for PON data and management. The [earlier recovery series](QEMU-24b6e91e.zip) belongs to that build. The physical writeback behavior remains unverified.

### Management RX feedback on 6a1be235

The [earlier report](RELATORIO-6a1be235.md) covers independent admission, mask and idle readback for the dedicated management queue. The controller checks both sides of the ACK, initial gate opening, polling, live service and retirement. A positive stop callback alone cannot release the buffers. The host and emulated MIPS tests each checked 384 state combinations and 33 protected retirement cases. The [earlier series](QEMU-6a1be235.zip) belongs to that build. Board register integration remains open.

### Optical client lifetime on e1e151e9

The [validation report](RELATORIO-e1e151e9.md) covers the driver's pre-power checks, exclusive SMBus status passes and exact lengths for four logical calibration inputs. The virtual adapter exercised 39 rejection cases. The host and emulated MIPS tests each rejected 644 incorrect lengths. The two physical masters remain disabled. The [synthetic trace](gpon/exemplo-protecao.json) illustrates the offline protection checker with invented times. The [earlier report](RELATORIO-e1e151e9.md) records the traffic measurements for the [earlier guest recoveries](QEMU-e1e151e9.zip).

### Bidirectional traffic on bd2e7550

The [11 measured runs for that build](RELATORIO-bd2e7550.md#medições-de-tráfego-no-convidado) and [four withdrawals](QEMU-bd2e7550.zip) share one guest lifetime. Both stacks transferred the full 131,072-byte TCP payload in each direction during the simultaneous test. Each run also covered 32 paired UDP datagrams per side, 32 echoes, the IPv4 MTU boundary and a fresh routed DNS query. The DHCP timer test added three DNS exchanges. The [offline checker](offline.py) correlates session, interface, withdrawal and DMA counters. The [bridge test](test_bridge.py) measured separate link recovery for all four virtual LANs and one Ethernet peer representing the AP. Neither test involved an optical signal or radio.

### Queue selection and release on bd2e7550

The [report for that build](RELATORIO-bd2e7550.md) covers the authorized routes and independent queue checks. A new offer must match one entire route. Before touching the CAM, the controller verifies the reserved map, slot, decoder and both gates. The data owner must confirm the gate states again before and after publication, on refresh and after quiescence. The virtual scheduler supplies all three example routes. No physical queue layout or gate mapping is assumed for the board.

### Shared GMAC readback on 0ab3345a

The [Portuguese report](RELATORIO-0ab3345a.md) records the host and guest results for that build. The pinned GMAC now exposes a read-only `uf-gpon gmac` diagnostic. The local Ethernet test requires two successful checks around the three pings. The host and emulated MIPS runs changed all 256 bits individually in a simulated register bank. Both rejected the 97 changes covered by the masks. The diskless guest exercised failures at attachment, during the management grant and with the channel active. Physical GMAC readback, separate queue ownership and optical registration remain unverified.

### GEM readback and IPv4 isolation on 5ea9a3a5

The [Portuguese report](RELATORIO-5ea9a3a5.md) records a byte-identical rebuild and two identical 54-file kits. The compiler still reports the inherited `/soc` unit address warning. The host checked all 23 register regions and the bus translation. All 215 full, 193 overlapping quick and 38 emulated MIPS tests passed. A separate private bridge test delivered 480 ordered frames across 20 paths after port recovery.

The guest rejected 45 faulty GEM observations and a later change during service. All four recovery records have matching synthetic clear indications and pass both individual and series checks. The Linux guest verified residual IPv4 handling on the parent and VIDs 0, 202, 303, 600 and 4083. All 352 UDP echoes returned. Physical GEM readback, transceiver control, GMAC queue ownership, OLT registration and radio remain unverified. The following sections describe earlier builds.

### Management channel opening on b936d0e2

The [Portuguese report](RELATORIO-b936d0e2.md) covers validation before and after the MAC queues a Configure_Port-ID acknowledgement. The controller checks the gated management ring, GMAC TX binding, pending source, mapping and switch isolation. A failed check prevents the stream from opening. The watchdog also detects changes to the active management TX reservation.

The image, device tree and manifest matched on rebuild. The existing `/soc` unit-address warning remains. The host suites passed 200 full and 178 overlapping quick tests. All 38 MIPS tests and the separate isolated bridge test passed. Two builds of the [50-entry kit](UF-WIFI-RAM-b936d0e2.zip) produced SHA-256 `54f660a7d350d1788350ab80452af9c53c5c54d71ae24d24e7c4c38e0b579317`.

The diskless guest verified the 18 paired failure cases, expiry after word three and a changed TX reservation on the active channel. The 44 automatic O5 entries include those 38 fault trials. All 352 virtual UDP probes returned across 11 traffic runs. The [four v4 records](QEMU-b936d0e2.zip) include the DMA and VLAN 600 observations. Encryption remains unconfirmed on both active observations in each record.

### Post-reset checks and session supervision on d07e6f0b

The [Portuguese report](RELATORIO-d07e6f0b.md) describes the extra optical readback, the 4,096-row VLAN scan after lane reset and the supervision deadline for an active session. The board owner must supply both time limits. The guest uses a simulated IRQ, synthetic feedback and an emulated switch. The image still lacks a physical optical controller and a verified GPON DMA binding on this board.

The RAM image, device tree and manifest matched byte for byte on rebuild. The existing `/soc` unit-address warning remains. The host suites passed 200 full and 178 overlapping quick tests. All 38 MIPS tests and the separate isolated bridge test passed. Two builds of the [50-entry kit](UF-WIFI-RAM-d07e6f0b.zip) produced SHA-256 `956fa1bfa6ab52afe9327cd7158caae02c2e0d7f6cbbf6dabd6c56faa51a1aa4`.

The guest rejected 24 post-reset faults and exercised two supervision timeouts in O2. The [four QEMU records](QEMU-d07e6f0b.zip) link each O5 withdrawal to the old and new grants, the pending descriptor and the VLAN 600 IPv4 state. Encryption remains unconfirmed on both active samples. The MIPS client obtained eight leases. All 352 virtual UDP probes returned. These measurements apply only to the guest.

### DHCP lifetime and residual IPv4 on 74855386

The [Portuguese report](RELATORIO-74855386.md) covers the MIPS client during timed renewal, loss of DHCP replies and recovery under the same virtual GPON grant. The driver blocks opening the boot VLAN when IPv4 addresses survive withdrawal of a grant. The guest exercises partial cleanup and static configuration. The `wan=v2` record includes the block state. The offline tool also accepts older v1 captures.

Two builds of the RAM image, device tree and manifest matched byte for byte. The existing `/soc` warning remains. The host suites passed 197 full and 175 overlapping quick tests. All 38 MIPS tests and the separate LAN bridge test passed. Two builds of [the RAM kit](UF-WIFI-RAM-74855386.zip) matched at SHA-256 `78fad832859d1787157ce8de48510d3fb8d4e3e975eeb5c671d117a4c58bdb0a`.

### VLAN 600 and IPv4 for b36d6d9e

The [Portuguese report](RELATORIO-b36d6d9e.md) covers the MIPS DHCP client in a diskless guest. The guest uses two isolated Linux network namespaces and a simulated PON. LuCI and `uf-gpon wan` display the permission, link state and IPv4 count for the boot VLAN. The board still starts with automatic WAN configuration disabled. No provider access method is assumed.

The RAM image, device tree and manifest matched on rebuild. The existing `/soc` unit-address warning remains. The host passed 195 full and 173 overlapping quick tests. All 38 MIPS tests and the separate LAN bridge test passed. Two builds of [the RAM kit](UF-WIFI-RAM-b36d6d9e.zip) matched at SHA-256 `d531e118d2f31c5896ba33a92fb2bd007d7242202f9545f97890acb693a93387`.

### Shared Ethernet RX and service changes for 9bdd34fa

The [Portuguese report](RELATORIO-9bdd34fa.md) records the artifacts and guest measurements. The RAM image, device tree and manifest matched on rebuild. The existing `/soc` unit-address warning remains. The host suites passed 192 full and 170 overlapping quick tests, plus 38 MIPS tests and the separate isolated bridge run. The C suites passed Clang AddressSanitizer and UndefinedBehaviorSanitizer.

The GMAC marks completed in-band slots when binding a generation. Only validated PON frames enter the synchronous receive path for `pon0`. Copper traffic keeps its DSA and GRO path. The 1,024-slot MIPS ring and the 64-slot synthetic ring share the admission and rearm code. The guest uses a NAPI budget of 16. It checks SID and VLAN reuse, an unfinished slot, a copper frame, two damaged descriptors, stale drops and reuse after wrap. The real scheduler still has to inhibit and drain old hardware traffic before publication.

Two builds of `UF-WIFI-RAM-9bdd34fa.zip` matched at SHA-256 `be2f5e8ffce2f6032b1a05ea56ea3af7584c0b44e994faa63742da779fdfc836`. The v3 recovery comparator checks RX admission and TX retirement between withdrawal and the quiet sample after reactivation. The v1 and v2 formats remain supported.

### Shared TX ring and service changes for 2dbadb40

The [Portuguese report](RELATORIO-2dbadb40.md) records the artifacts, measurements and remaining checks. The MIPS RAM image, DTB and manifest matched on rebuild. The existing device tree warning on `/soc` remains. The full suite passed 190 tests and the overlapping quick suite passed 168. The 38 MIPS tests and separate private bridge test passed. The core, channel, activation and storage tests also passed Clang AddressSanitizer and UndefinedBehaviorSanitizer.

The UF-WIFI GMAC rejects ordinary Ethernet submissions targeting port 5. PON data uses a separate producer on the shared TX ring. The guest used the same DMA helpers with a simulated device and manually returned ownership. It filled seven Ethernet slots without starving OMCI. Replacing a grant on SID 87 and VLAN 600 exhausted the retry budget while an old slot remained busy. A fresh offer succeeded after reclaim. A failed command, altered completion address and two deadline violations each retired a generation. Neither of the timeout tests reclaimed an owned buffer.

The final guest run reported 894 posted PON descriptors, 886 valid completions, eight deliberate discards and no pending slots before detach. Each of the three monitored outages held one revoked slot across the outage sample. The supply test canceled it after a simulated engine stop. The signal and isolation tests returned ownership late. All three offline comparisons flagged unconfirmed encryption on both active captures. The guest completed five automatic O5 entries and 320 UDP echoes without loss. Physical scheduling, timing and transmission remain unverified.

Two builds of `UF-WIFI-RAM-2dbadb40.zip` matched at SHA-256 `6d42150d4b6db28a4c5435d075cd2d11eec79ccb45f4311b2784753fb15347b2`. All 48 files were checked in the extracted kit. It compared seven service samples and all three recovery sequences in v1 and v2. The v2 comparisons also detected unretired descriptors in altered samples. The kit rejected an unexpected field and a damaged RAM image.

### Switch VLAN ownership and recovery for c79d0149

The [Portuguese test report](RELATORIO-c79d0149.md) lists the artifacts, measurements and remaining physical checks. The RAM image, DTB and checksums matched on a local rebuild. The existing `/soc` unit-address warning remains. The full suite passed 187 tests and the overlapping quick suite passed 165. The 38 MIPS tests and the separate isolated bridge run passed. The bridge test used four virtual copper links, DHCP, an AP peer and PON separation.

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

The [profile harness](gpon/test_europa.c) injected expiration at 22 staging boundaries and 18 recheck boundaries per profile. Eight synthetic profiles passed Clang AddressSanitizer and UndefinedBehaviorSanitizer. The guest drove six additional startup failures. They covered expiration while waiting for start, loss of supply feedback, loss of TX inhibition, an expired start request and expiration during both profile passes. Each stopped the virtual transceiver without opening the IRQ route or consuming an epoch.

The diskless guest reached `UF_ONU_VM_OK` with nine bidirectional IP tests, including six on VLAN 600. Independent supply feedback failed in O2 and O5. In O5 the controller had a completed receive descriptor and an outstanding management reply. It retired the service, rejected stale completions and needed a newly qualified attachment. The guest provisioned a fresh O5 service and resumed traffic on VLAN 600. An earlier fixture limit of 13 acknowledgements prevented this extra session. The guest now bounds acknowledgements by the number of prepared sessions and checks the final total of 16.

The host checked six binding snapshots and nine guard snapshots. The guest preserved the last trip through recovery, reported a later GEM discrepancy separately and blocked reattachment when shutdown could not be confirmed. No real supply pin, transmitter, management DMA channel or OLT participated. The [startup rules](gpon/README.md#supervising-optical-startup) require independent board protection and a measured deadline.

Two builds of `UF-WIFI-RAM-8e1a470c.zip` matched byte for byte. The 47 extracted files included the checksum manifest, updated bench guide and roadmap. The offline comparison returned the expected status for matching, unknown, conflicting, unavailable and malformed readings.

### Live data mapping and service snapshots for 37ac3c7a

The MIPS image, DTB and checksums matched a second local build. The existing `/soc` unit-address warning remains. The full host suite passed 178 tests. The overlapping quick suite passed 156. The MIPS, Wi-Fi and LuCI suites passed 33 tests. The isolated bridge test verified DHCP, link recovery and PON separation. These checks used no physical serial port or board.

The diskless QEMU guest completed eight IP tests, including five on VLAN 600. It rejected a conflicting encryption report in the same generation, a changed RX decoder during publication and a changed upstream GEM on a repeated offer. Each failure retired the affected data generation while keeping management available. VLAN 600 carried traffic again after a fresh offer. A further GEM discrepancy during periodic monitoring shut down the simulated session even though the frame counter advanced. Table tests covered different RX and TX indices, all-ones and failed reads and preservation of CAM entries when a changed TX mapping persisted after quiesce.

The host checked five [service captures](gpon/README.md#reading-a-provisioned-service) emitted by the guest. The first matched the [synthetic OLT record](gpon/exemplo-olt.json). A delete and new Create changed revision 4 to 6 and generation 9 to 10. The simulated LOS test moved from epoch 45 to 46, with a fresh VLAN 600 grant and no encryption observation. The final offer reached generation 15. The comparator returns 1 for unknown encryption and 2 for malformed or unavailable captures. Neither the synthetic observation nor the guest's O5 state confirms encryption or registration at a physical OLT.

Two builds of `UF-WIFI-RAM-37ac3c7a.zip` matched byte for byte. The extracted kit passed its checksum manifest and both comparison modes. The capture tests included a matching service, unknown encryption, a different GEM, an unavailable service and an unexpected field. No input values from the rejected field appeared in the report.

### GMAC interrupt and OMCI reception for c1e6a225

The MIPS build linked `rtl9607c_gmac_rx_poller` with the controller and verified the NAPI and IRQ entry points in the kernel map. The image, device tree and checksums matched a second build byte for byte. The existing `/soc` unit-address warning remains. The 174 host tests, 152 overlapping quick tests, 33 MIPS, Wi-Fi and LuCI tests and the private Linux bridge checks passed.

The diskless guest used a second Linux interrupt for the simulated GMAC. The [interrupt tests](gpon/vm/guest_dma.h) covered Ethernet alone, concurrent Ethernet and OMCI, a stale latch before activation and a descriptor arriving at unmask with and without a new latch. An unreadable source, failed mask, lost acknowledgement, failed unmask and stuck latch each caused a controlled shutdown. The controller kept the source masked while the software queue was full and rejected the retained request after the service revision changed.

The guest ran the baseline and extended OMCI exchanges through the management interrupt and Linux NAPI. The real GMAC handler dispatches an attached management source independently of LAN events. No board implementation supplies the interrupt mask, latch, acknowledgement or ring programming operations yet. No serial port, flash, optical hardware or OLT was used.

The first recovery run found the remote VLAN parent down after its network namespace changed. Bringing up the guest peer before creating each VLAN fixed the test setup. The full rerun reported `UF_ONU_VM_OK`. At O5 the guest injected LOS with one completed RX descriptor awaiting an interrupt and one outstanding DMA reply. The controller returned to O1 and cleared its session state. The guest supplied a fresh, inhibited MAC reset and repeated activation and OMCI provisioning with the original transaction IDs. A delayed completion, RX request and stream from the previous epoch were rejected. Seven IP exchanges passed, including VLAN 600 before and after the loss. This exercise assumes a reset that clears the guest's management table and interrupt latch. The board's behavior is unverified.

### Offline coverage of the 29 bench items for 87e80c00

The MIPS image, device tree and checksums matched the rebuild byte for byte. The upstream `/soc` unit-address warning remains. The full host suite passed 174 tests and the overlapping quick suite passed 152. The MIPS, Wi-Fi and LuCI suites passed 33 tests. The [offline command](offline.py) verified the image and compared the [synthetic service records](gpon/exemplo-servico.json). The tests covered matching VLAN sets in different orders, mismatches, invalid settings on both sides and rejection of duplicate or unknown fields.

The diskless Linux guest reported `UF_ONU_VM_OK`. A memory-backed supply and lane exercised feedback checks, seven startup faults, a busy interrupt mask and incompatible polarity. The controller shut down without changing the foreign IRQ settings. When the guest lost the power-off acknowledgement at conduit shutdown, bringing the link back up could not start another session. The reset writer remains outside the linked MIPS kernel.

The switch test rejected foreign PON paths in all eleven masks and injected a bus failure at each step of opening and closing the CPU–PON path. The guest checked RX descriptor publication, six layout and acknowledgement faults and retention of buffers during uncertain DMA shutdown. The periodic check accepted counter wrap and stopped on stalls, backward counts, lost isolation, LOS, LOF and LOM. RX and TX rejected unprovisioned and stacked tags.

Five IP exchanges across `pon0`, `pon0.600` and `pon0.303` checked bidirectional UDP and TCP, a 1,500-byte IPv4 MTU, a synthetic DNS exchange over a temporary route and loss of reachability after route removal. A separate private Linux bridge passed forwarding, port loss, recovery and DHCP checks on four virtual LAN ports and a virtual AP bridge port. All five clients recovered their original leases. The PON peer received no DHCP offer or bridge traffic.

No physical serial port, flash, radio, GMAC, transceiver or OLT was used. The [roadmap](../ROADMAP.md) lists the remaining hardware integration work and the evidence required for each group. The test results establish no optical power, real O5 state, Wi-Fi association or internet connectivity.

### OMCI, service recovery and GMAC RX preparation for 8d0c5381

The MIPS rebuild reproduced the image, device tree and checksums byte for byte. The full host suite passed 168 tests. The overlapping quick suite passed 148. The Wi-Fi, MIPS and LuCI suites passed 33 tests and the isolated bridge check passed. The channel test produced identical output on the host, under AddressSanitizer and UndefinedBehaviorSanitizer, and as a static big-endian MIPS program under QEMU.

The [test profile](gpon/README.md#common-baseline-profile) exercised the nine mandatory G.984 classes and GAL Ethernet. Baseline discovery returned ten rows before provisioning. Extended discovery returned eleven rows after provisioning. The [channel test](gpon/test_channel.c) checked all 65,536 Get masks for each of the ten classes against an independent table of field widths. It compared both formats, checked the baseline size limit and verified when Create and Set must include attribute masks. It also checked frozen values, CRC, duplicate requests, changed trailing bytes, GEM pointer updates and administrative lock.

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

The host suite passed 168 tests. The optical profile tests passed again with AddressSanitizer and UndefinedBehaviorSanitizer. The Wi-Fi, MIPS and LuCI suites passed 33 tests. The isolated bridge test passed. The LuCI test rejects inconsistent digital snapshots and distinguishes a selected GPON lane from a measured link. The PC diagnostic verified the RAM image and detected the CP2102 with insufficient permissions before opening the port. See the [bench checklist](../ROADMAP.md).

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

### Factory profile tests

For `fc70664e`, the native reader and the Python checker agreed on both copies in each of two private backups. All four archived profiles were identical across the full 1,600 bytes. The host tests also injected failures at all 152 block reads. A diskless Linux guest exercised the kernel decompressor with matching and divergent synthetic copies. The LuCI tests ran on emulated MIPS.

On December 21, 2026, U-Boot verified the header and RAM CRC after a YMODEM transfer to the UF-WIFI. Linux booted `fc70664e` with the fiber disconnected. The driver resolved the two factory files on the board, checked their integrity and compared their decompressed contents. The extracted kit's `sh onu-id optics` and the authenticated LuCI page both reported **Duas cópias conferidas em RAM**. The host pinned the HTTPS certificate using its SHA-256 digest read over UART and confirmed logout. The driver exposes only the result, so the live check compares the two on-board copies to each other. The separate PC check compares the archived copies.

The saved profile loaded in Auto mode with VLAN 600. LAN3 negotiated 1 Gb/s full duplex and answered three of three local Ethernet pings. The switch test verified IRQ 28 and restored the mask. Both local loopback runs passed with three frames and 3,092 bytes in each direction per run. The in-memory O1–O5, loss, recovery and timeout test passed.

Three digital samples agreed. Lane 0 was off (`0x1f`), `RST_DONE` and `SOFT_RST` were zero, and the GTC channel was unavailable. The driver kept TX disabled. The test did not program the transceiver, measure optical power, establish clock lock or exchange traffic with an OLT. Flash and boot selection stayed unchanged.

### DSA and VLAN handoff

The installed board reported the `rtl8_4ap` tagger on `eth0` with MTU 1508. Both `pon0` and `pon0.600` had MTU 1500. The RAM driver now checks the CPU port, switch parent, tagger, MTU and RX handler availability when running the three-frame local loopback. It classifies each synthetic frame with the GMAC's network device while holding RTNL. The packets stay in local memory.

On December 21, 2026, the UF-WIFI booted `478ba677` over UART after U-Boot verified the RAM CRC. The saved profile matched the previous session. The DSA loopback passed twice. With the certificate pinned over UART, the host logged into LuCI, added 101 and 202 alongside 600, checked the VLAN table and inactive flags, then restored Auto with only VLAN 600 and logged out. LAN3 negotiated 1,000 Mb/s full duplex and returned all three local IPv6 pings. No flash or boot selection changes were made.

Three digital samples matched those from the previous boot. Lane 0 stayed off (`0x1f`), both reset bits were zero, the burst override was selected and the GTC channel remained unavailable. This test did not measure optical power, register with an OLT or carry traffic over fiber.

The diskless guest reproduced a restart that automatically brought every VLAN up and prevented the worker from removing stale interfaces. The fixed and extra devices now use `loose_binding on`. The driver rejects attempts to open a VLAN without a live service. In the guest, VLANs 600, 101 and 202 stayed down during activation. The worker learned 303 and 4094, deduplicated 202, and ignored 304 and 305 from other paths. Replacing the service and withdrawing it both removed the learned devices. The three configured interfaces remained.

Independent guest IP stacks exchanged ARP, 1,472-byte UDP payloads and 32,768-byte TCP payloads in each direction on VLAN 600 before and after reprovisioning. They also passed the same checks on VLAN 303 after discovery and explicit activation inside the guest. Only the Linux interfaces and the synthetic switch carried that traffic. The guest did not use a subscriber line.

### LuCI and VLAN administration

The installer checked the current flash against the local backups, wrote the inactive kernel in 16 blocks, compared the result with RAM and booted it before changing the default. After a second working HTTPS login on automatic startup, it removed the previous kernel. A final comparison verified the primary image, both profile slots and the factory data. The bootloader remained in place. The board-specific flash procedure is outside the distributable tools.

On the final boot, three digital samples showed lane 0 off (`0x1f`), both MAC reset flags clear, burst override selected, and no GTC sample. Both copies of the 1600-byte optical file in each private backup passed their internal CRC checks. File integrity cannot establish the calibration of the optical transmitter. The software frame loopback used three frames and 3092 bytes per direction.

The single-image build includes the official LuCI dispatcher, Bootstrap styles, rpcd login and server-rendered GPON templates. Tests used a direct LAN3 connection. The host checked the TLS certificate digest over the USB console, then tested the HTTPS session, CSRF guard, RAM-only test SLID and logout. The profile is separate from the web credentials.

The LuCI form created VLANs 101 and 202 alongside 600. The host compared each response with the actual VLAN table over UART, removed 101 and then 202, checked rejection of 4095 and restored automatic mode. With synthetic driver counters on the disconnected device, the worker created manual VLANs 101 and 202, learned 303 and 4094, and returned to the fixed VLAN 600. No Ethernet tag was received from an OLT. The [recovery notes](RECUPERACAO.md) describe the single-image layout and the two private backups.

### VLAN on the UF-WIFI (9d037919)

On December 21 the original firmware was temporarily selected for recovery while the second kernel was updated. All 16 chunks passed readback. The kernel and mapped flash passed checksum and byte comparisons. The second rootfs including the saved profile, original firmware, configuration, bootloader and factory data matched the corresponding pre-update checks. The trial and automatic restarts verified the UCI configuration and boot script, the lower interface and inherited MAC of `pon0.600`, no bridge membership, and no stale VLAN observations. The configured serial and MAC were checked again privately. The supplied label calls the address MAC without specifying a WAN interface.

The physical switch interrupt test passed on IRQ 28 and the LAN3 link ran at 1,000 Mb/s full duplex with three out of three local IPv6 replies. The internal loopback passed with three frames and 3,092 bytes in each direction including a synthetic VID 600 frame. The GPON channel remained unavailable. The detector did not report VID 600 as observed on the physical link. No Internet path, optical power, subscriber authentication or OLT provisioning was demonstrated.

### VLAN and registration in the virtual kernel

The kernel guest detected VID 600 on the active data stream and returned no observations after service expiry. The automatic controller delivered a directed O5 authentication request to the threaded handler. The synthetic provider checked the full response and the three-copy batch before simulated service setup. Host tests covered a short credential, a replaced epoch, a failed resample, a rejected queue, foreign and broadcast IDs, both dequeue failures and an ineligible service. No operator credential was used.

### Management build in the virtual kernel

Build `75934572` includes the [management channel](gpon/README.md#management-gem-and-omci). The second activation used a dedicated management stream with a simulated queue owner and verified fourteen scheduled replies. The test rejected an incorrect session, stream, GEM port, length and CRC. It rejected both RX and TX data assignments overlapping the management stream. Service deletion and recreation retained the management allocation. The register fixture also checked the global selector and both direct table attributes. The guest transferred TCP and UDP both ways before and after the service change. All OLT transactions in this test used a virtual controller.

### Auto on the UF-WIFI

The December 21, 2026 USB transfer passed U-Boot CRC verification with `75934572`. Linux matched all 64 device tree nodes and two additional initrd properties. Both profile modes were read back through USB, first with the boot defaults and then with synthetic serial and MAC values. The interface retained the same identifiers across mode changes. Editing each field independently, interrupting an edit, simulation, restoration and local loopback all passed. The port, reset, clock, pin and transmitter readings matched before and after. The switch IRQ 28 count advanced twice. LAN3 returned to 1,000 Mb/s full duplex and three of three local IPv6 pings succeeded.

The board CPU also ran the [protocol tests](gpon/test_channel.c) from a temporary RAM file. The simulated controller passed OMCI discovery, snapshot, reset, retransmission, alternate ordering and MIB synchronization checks. The file was removed. These checks did not exercise optical signals or a physical OLT.

### Persistent boot on this unit (e1dbd81f)

An earlier long SPI read stalled before installation. After a power cycle, reads of at most 256 KiB and independent mapped checks verified both stock firmware banks. The mutable configuration already differed from the older backup and was compared against two fresh readings.

Only the inactive 4 MiB kernel partition received the new image. All 16 blocks passed SPI readback, the complete partition matched the staged bytes and the loader verified the image. A trial via the factory bank 1 command reached the Linux console and passed the driver checks before the selection was saved. The original kernel and root filesystem, factory data, bootloader and current configuration retained their checksums. The first reset returned briefly to the loader prompt and its capture ended early. Two further uninterrupted restarts both loaded `95030000` and reached the matching Linux console with Auto, empty profile storage and three local frames each way. No post-installation power removal was observed. See [recovery](RECUPERACAO.md).

### Persistent profile test (e1dbd81f)

Two 64 KiB blocks in the unused bank 1 rootfs tail were blank before testing. The first synthetic serial and WAN MAC returned in Auto after restart. A delayed console check confirmed the pair after an early monitor query failed. The writer now waits for late boot messages. Switching to bench mode produced generation 2 with the same pair and passed automatic readback. Restoring the empty profile cleared both copies. An independent read compared the entire second rootfs against the original backup, rechecked the bootloader, bank 0, configuration, hardware data and installed kernel, and confirmed both erased sectors. Linux again reported generation 0 in Auto with no serial and a random WAN MAC. LAN3 negotiated 1 Gb/s full duplex, answered three out of three local IPv6 pings and triggered switch IRQ 28. This check did not use a fiber link.

### Switch IRQ build on the UF-WIFI

On December 21, 2026, the bench UF-WIFI restarted from `fadc6046` with its fiber disconnected. U-Boot checked the image header and returned CRC32 `fa67eed4` for the RAM transfer. The live tree matched all 64 nodes with the two additional initrd properties. The kernel reported GPIO mask `0x31f`, disabled I²C controllers and no MTD interface. The board stayed in the new RAM session.

The driver mapped the switch to Linux IRQ 28. The first preflight reported active high, a pending link event and a zero interrupt mask. The [test](gpon/rtl9607c_irq.c) temporarily enabled link-change notifications and observed the threaded handler on two runs. The counter advanced from 0 to 1 to 2, the mask returned to zero and the GPON source stayed masked. These runs can use the same latched event. The GPON child IRQs were exercised only in the virtual kernel.

Combined and separate changes to synthetic serials and MACs, cancellation, simulated activation and restoration passed. Local loopback processed three frames totaling 3,092 bytes each way per run. The driver finished with the original random MAC, no serial and `pon0` down. The sampled port, reset, clock, GPIO and transmitter fields stayed unchanged. After restoring the PC's temporary Ethernet profile, LAN3 negotiated 1,000 Mb/s full duplex and the bridge replied to three out of three link-local IPv6 pings.

A separate MIPS executable ran from the board's tmpfs and passed the 82 RX and 38 TX read checks, 39 automatic-mode filter faults, and OMCI reply, error and retry tests. The bus in this executable was synthetic. The test files were removed after the run. No optical calibration data was installed and no flash write was made.

### OMCI on the UF-WIFI processor

On December 20, 2026 the board executed [test_channel.c](gpon/test_channel.c) and [onu_activation.c](gpon/onu_activation.c) as a static MIPS test binary under the existing RAM kernel. The PC checked SHA-256 after copying the executable to tmpfs over USB. The tests used memory-backed registers and synthetic frames. They verified the 48-byte Set, Create and Delete responses, every single-bit change in one 48-byte request, stale sessions, individual priority retries, both ways to clear the allocation and a changed upstream ONU-ID. The temporary executable and transfer files were removed. The board stayed in the same boot session with `pon0` down and no flash interface.

### Controller build on the UF-WIFI

On December 20, 2026, the previous `ba71d75a` bench session had no identity profile, no GPON service and one copper link. The PC restarted that session, stopped the matching U-Boot countdown and sent the new image by YMODEM. U-Boot checked the RAM image header and reported CRC32 `fadc6046`, matching the host. Linux 6.18.68 started on the RTL9607C. The board matched the 64 device tree nodes and two extra initrd properties. The reserved GPIO mask was `0x31f`. The radio was disabled and the flash subsystem absent.

| Board test | Result |
| --- | --- |
| Native `pon0` | Bound to `rtl960x-switch`, down and outside the LAN bridge |
| Temporary identities | Combined and independent serial and MAC edits passed. The kernel and Linux address agreed. An interruption at the MAC prompt preserved the previous pair. |
| Protocol exercise | Both test serials passed simulated activation and recovery on the board CPU. |
| Ethernet loopback | Four runs, at boot, after each of two test pairs and after restoration. Each processed three frames totaling 3,092 bytes per direction, including one VLAN frame. All frames stayed in the driver. |
| Cleanup | Test identities removed, serial unset and original random MAC restored. The checked port, reset, clock, pin and TX fields were unchanged. No kernel warning or fault was detected. |
| Physical LAN | LAN3 negotiated 1,000 Mb/s full duplex again. The board answered three out of three direct IPv6 pings. |

The board remained in the RAM session. No flash write was requested. The GPON lane remained off during these checks. The register queue transactions and table writes below were tested only against a simulated bus.

### Offline validation

The source suite passed 120 tests and the full suite passed 140. A separate MIPS user-mode run passed 22 inventory, Wi-Fi and Ethernet tests and ten GPON tests. These exercised the image's shell, ucode interpreter and ubus daemon with synthetic driver data. A ready sample followed by an unconfirmed reset returned no stale downstream fields. Malformed input caused the service query to fail.

The [common profile](gpon/README.md#common-baseline-profile) passed independent Get, Upload, Upload Next and Reset request/reply vectors, a snapshot across a service change, sequence expiry, unsupported attribute masks, sync wrap and failures during reset. The virtual kernel verified Auto at boot, refusal of session entry in bench mode, and refusal to change modes on a live mapping. Two simulated OLT sequences exercised reset-first and audit-first discovery. No physical OLT interoperability was measured.

The [assignment tests](gpon/test_core.c) checked all 256 ONU-ID values and bus errors at all 35 reads. The tests passed on the host, under address and undefined behavior sanitizers and on emulated big-endian MIPS. The local archives matched all 29 register groups, including both ONU-ID fields. The [profile check](gpon/README.md#olt-profile-visibility) confirmed the stock menu condition on both firmware versions.

The [GTC tests](gpon/test_channel.c) injected a bus error and an all-ones value at each of 82 RX and 38 TX reads. The automatic receive path rejected 39 cases involving alarms, missing filters and unsafe clock or output settings. The simulated controller rejected expired and repeated grants, unrequested assignments, lost signal and uncertain completions. The suite passed on the host, with address and undefined behavior sanitizers and on emulated big-endian MIPS.

The [PC editor tests](gpon/test_native_id.py) used a virtual serial port and synthetic identifiers. The image's MIPS shell also ran through a pseudoterminal. It echoed neither identifier and submitted no change when interrupted at the MAC prompt. The [RTL9607C codec](gpon/rtl9607c_ploam.h) matched both archived kernels' message layout. It passed the host, sanitizer and big-endian MIPS tests.

The [activation tests](gpon/test_activation.c) passed on the host, with address and undefined behavior sanitizers, and on emulated big-endian MIPS. They checked expected response bytes, each single-bit error in one assignment and one grant, foreign identifiers, timing boundaries, signal loss, recovery, deactivation and emergency stop. The preflight tests injected a read error at every step in the ready sequence.

### RX and TX in the virtual kernel

The guest runs the [RTL9607C controller](gpon/rtl9607c_controller.c) used in the MIPS image. Its simulated regmap supplies FIFO contents and records dequeue and enqueue writes. A separate scheduler fixture supplies grant windows and resource slots. The guest rejected a missing scheduler, an incomplete callback set, duplicate attachment, old session events and a stale expiration during a replacement service.

The driver queued seven independently checked O5 acknowledgements across two sessions. The fixture tested a bus error at each of the eight writes, a full queue both before and after staging the message, a changed upstream ID and an expired epoch. A final full queue after a downstream dequeue invalidated the session and blocked a second attempt. The physical U-Boot transfer and the software tests give no measurement of optical power or timing.

Two sessions used different serials entered through the console editor. The first consumed explicit grants, crossed the superframe counter wrap and rejected duplicate grants. The second used the [threaded interrupt handler](gpon/rtl9607c_rxtx.c) with a simulated interrupt domain. It consumed the seventh FIFO slot, staged the serial in the automatic slot, verified the two ONU-ID registers and rejected all explicit grants. Both sessions received management and allocation assignments, then processed baseline OMCI messages to configure a T-CONT and create a bidirectional GEM network CTP.

The switch IRQ test rejected an existing mask and inverted polarity. Each GPON interrupt cleared only its own status bit and preserved a link-change event. The [interrupt tests](gpon/vm/fixture.c) ended 20 failed sessions without a second submission. Eight cases interrupted serial-slot writes. Five exercised signal loss, two upstream alarms, loss of the line interlock and activation timeout. Seven more tested failed or lost writes to either ONU-ID register, failure to resume, and missing or ambiguous request history. These tests check controller decisions using a synthetic bus. They provide no optical measurements.

The [virtual kernel test](gpon/test_vm.py) ran the image's MIPS shell against the native driver compiled for an x86-64 Linux 7.3.9 guest. Local loopback checked three frames totaling 3,092 bytes in each direction without queuing packets. The simulated registration test left the original preflight output unchanged. Even with the GPON selector, completed reset and state code 5, the driver refused link-up until a virtual controller supplied a valid service.

In each round the [packet socket test](gpon/vm/traffic.c) sent five frames. Three came back on `pon0` with the expected contents, including Ethernet frames of 60 and 1,514 bytes and a 1,518-byte frame with VLAN ID 37. The driver dropped a frame from a different stream and left a copper-port frame for the lower interface. The guest refused local loopback while active and counted a TX drop immediately after invalidation.

The guest opened `pon0` on the native controller's event without a manual link-up. Repeated notifications kept the same mapping. After withdrawal, the guest rejected the retired mapping and recovered on new streams. Incorrect upstream assignment, an O6 transition, stream changes within one generation and loss of the lower Ethernet link all prevented continued use of the previous mapping. Restoring Ethernet carrier alone did not reopen the service.

A direct replacement of a live service changed both streams in one event. The fourth round brought the counters to 20 TX and 12 RX packets. The [IP test](gpon/vm/ip.c) then used independent network namespaces on opposite sides of the switch. Linux performed ARP resolution and transferred a 1,472-byte UDP payload and a 32,768-byte TCP payload in each direction. The receiver compared every byte. The test caught a receive offset error that packet sockets had missed. The driver resets the network and transport offsets after removing the switch tag.

A low-priority OMCI Delete released the live GEM mapping and closed `pon0`. A duplicate Delete returned the original response. Retrying the earlier high-priority Create left the interface down. A fresh Create and new stream generation restored the service. The second IP test verified the same payloads in both directions.

The [register bus in the guest](gpon/vm/tables.h) exercised the same Linux regmap table code as the MIPS build. It injected an error at each transfer in an install and remove cycle, then checked stale reads, a timeout, conflicting entries, a changed allocation, out-of-range slots and preservation of the management allocation. Seven services reached publication. One additional transaction rolled back after an upstream ONU-ID change during setup. An allocation withdrawal in the downstream queue closed the interface without a separate Ethernet event. The guest finished with `UF_ONU_VM_OK`.

The guest confirmed combined and separate updates, MAC changes through Linux, synthetic serial messages, boot-default restoration and driver removal. A duplicate MAC, malformed requests, unexpected chip or controller revisions, an active lane, either set reset bit and an injected read error all left the previous pair unchanged. The guest used an in-memory register bus throughout.

### Other offline checks

In a separate [bridge test](test_bridge.py), the image's MIPS BusyBox changed the MAC twice on a running Linux bridge in an isolated network namespace. An independent kernel query confirmed each change and the restoration of the original address. This test simulated the board filesystem and LAN carrier readings. The physical identity test below covered only the GPON serial and `pon0` MAC.

The packaged initialization test passed with all synthetic debugfs files absent. Its memory model verified lane selection, polling, one masked clock update and two masked reset updates. It rejected both values of a selected burst override before lane preparation. The tests injected 992 clock changes (32 bits at 31 positions) and 990 changes to transmitter settings (22 bits at 45 positions). The writer stopped on drift, including between assertion and release. A failed transaction never returned a downstream sample or retried a failed write.

The kernel build compiled the [initialization and reset code](gpon/reset_writer.c) against the Linux regmap API. A positive lane poll with no independent lock evidence stopped the test before its finish callback or any MAC write. The linked kernel contained none of the clock or MAC writer functions. The live monitor imported only the read operation from regmap.

The C decoder and reset simulation also passed as big-endian MIPS executables. The offline factory-code check matched both preparation paths on 4.11.1 and 4.0.4. It also identified the [software zero path](gpon/README.md#why-a-zero-tx-reading-is-inconclusive) in all three RTL8290 module files. Reanalysis of the nine saved v3 readings still showed no reset completion. Those readings came from the earlier hardware run below.

## Hardware observations

### Native ONU identity

On December 20, 2026, U-Boot verified the header and RAM CRC32 `cd8d87dd` after a USB YMODEM transfer. Linux 6.18.68 started with the expected 64 device tree nodes and two additional initrd properties. The host verified the console tool, reserved GPIO mask and disabled radio. The native `pon0` bound to `rtl960x-switch` and remained down outside the bridge. The session left NOR flash unchanged.

| Test on the UF-WIFI | Result |
| --- | --- |
| Set both fields over USB | The driver returned the expected eight-byte serial in text form. The MAC agreed with the independent Linux interface address. Neither input echoed to the terminal. |
| Change only the serial, then only the MAC | Each change preserved the other value. |
| Interrupt at the second prompt | Both previously configured values remained intact. |
| Run the protocol test with both serials | Both simulations passed on the board CPU. No exchange with an OLT took place. |
| Restore and reconnect the PC editor | The serial was unset and the MAC matched the original random address from this boot. |

Sampled link masks, pin routing, clock and transmitter controls matched before and after editing. Three digital samples matched the earlier monitor readings. Both sets of three startup readings, before editing and after restoration, showed lane 0 off and both reset flags clear. The controller did not report a downstream state. These discrete readings cannot establish physical transmitter inhibition.

### Earlier hardware builds

The original bench image was 4,117,147 bytes with CRC32 `6d5654a6`. The later monitor image was 4,131,467 bytes with CRC32 `184b264e`. Both used YMODEM over a CP2102 at 115200 baud. U-Boot checked the image header and RAM CRC before launching Linux. Neither test wrote the NOR flash. The inventory below includes earlier observations on this unit.

| Component | Observation |
| --- | --- |
| CPU | Two MIPS interAptiv cores, two hardware threads per core, four logical CPUs online |
| Memory | 256 MiB installed. Linux reported 251,880 KiB usable and roughly 188–195 MiB available during sampling |
| Storage | 32 MiB SPI NOR. The RAM system exposed no `/proc/mtd` |
| SoC temperature | 55–57 °C during sampling. The kernel listed a 105 °C critical trip point. These readings describe the SoC only |
| Watchdog and LEDs | The watchdog device nodes existed. The test did not open them. Only `mt76-phy0` appeared in the LED class. Front-panel LEDs and the reset button remain unmapped |

### Ethernet

After restoring the native ONU identity on the earlier build (`cd8d87dd`), `lan3` negotiated 1 Gb/s full duplex. The direct PC link received three of three IPv6 replies. GPON readiness remained unconfirmed, so the combined diagnostic returned status 2.

The monitor image (`184b264e`) negotiated 1 Gb/s full duplex on logical `lan3` and replied to three of three local IPv6 pings. The peer address matched before and after the test.

On an earlier build the first host test could not verify the Ethernet neighbor after sending its pings. The cause is unknown. The next check matched the neighbor to the bridge, received three replies and found zero RX and TX errors. The [link test](gpon/link_check.py) now rejects a conflicting neighbor before sending pings and requires a resolved matching address after the test. The updated test received three of three replies. The host retained its addresses and routes.

An earlier build also passed the ping test on `lan3` with no RX or TX errors. During a follow-up the link was still active, but the host had lost its link-local address, so the program sent no more pings.

The four copper ports share `br-lan`. The kernel includes 802.1Q, VLAN filtering, IGMP snooping, IPv6 and FQ-CoDel. The bridge reported VLAN filtering, multicast snooping and STP disabled. Use a single uplink to avoid loops. The physical socket order, throughput and internet connectivity remain unverified.

### Wi-Fi

The MT7603 negotiated a 2.5 GT/s PCIe link using GPIO 40 as its active-low reset. The radio driver read calibration data from the board. The eFuse MAC address had the group bit set on this unit, so mt76 selected a locally administered unicast address at boot. The [radio checks](wifi/uf-ap) compare EEPROM and eFuse data and inspect the chip ID, power, temperature and crystal fields.

An earlier AP test reached `ENABLED` in hostapd. The PC saw `UFiber-AP` on channel 1 with WPA2. No client associated during that test. The Ethernet measurements above came from a separate session with the radio disabled.

The radio advertised HT20/HT40, MCS 0–15, AP/VLAN and up to four interfaces sharing one 2.4 GHz channel. The AP and station must use matching beacon intervals. The [interface test](gpon/pair_check.py) created both interfaces and the driver accepted a four-address station. Both interfaces remained down and were removed afterward. Transparent WDS also requires the upstream AP to support four-address frames. See the [OpenWrt discussion of WDS](https://lists.openwrt.org/pipermail/openwrt-devel/2015-August/008893.html).

The OpenWrt [wpad package](https://git.openwrt.org/openwrt/openwrt/tree/package/network/services/hostapd/Makefile) supplies both hostapd and wpa_supplicant. The current image includes both symlinks at boot. The live inventory checks the wpad hash and client link without changing the filesystem. The earlier bench inventory reported SAE, 802.11r, automatic channel selection and OWE. WPS, EAP and mesh were not advertised.

The [controller tests](test_wifi.py) exercised wired and WDS setup, invalid input, cable detection, mismatched association details, interruption, key removal and a retry after failure. They ran on the host and under MIPS user-mode emulation with simulated network responses.

No hardware test has demonstrated wireless repeating, roaming, a DHCP lease over Wi-Fi or routed internet access. The image includes a DHCP client but omits dnsmasq, relayd, Netfilter, PPP, WireGuard, LuCI and SSH.

### GPON

The earlier monitor image had 64 matching device tree nodes. Only the initrd start and end properties were added under `/chosen`. GPIO mask `0x0000031f` was confirmed. Both I²C controllers were disabled. That build lacked `pon0`. Both the earlier monitor and the current image excluded direct GPIO or I²C devices, `/dev/mem`, generic regmap register dumps and pinmux selection files.

On the monitor image (`184b264e`), all three startup readings during the Ethernet test reported `sds0_mode=0x1f rst_done=0 soft_rst=0`. The local ubus service agreed with the final MAC reading. The host returned status 2 and skipped downstream optical fields. The preceding builds (CRC32 `7fc2adf8`, `521a7926`, `82537814` and `c7b7030b`) returned the same selector and reset flags. Nine earlier readings confirmed the same MAC and reset flags but did not measure the selector.

The [factory code check](gpon/check_init.py) found an off selection (`0x1f`) followed by GPON (`0x08`) on lane 0 in both preparation paths on both firmware versions. This is a static comparison. The factory hardware session did not record the lane selector. The current observation identifies a missing prerequisite without proving why the lane is off or whether changing its mode would complete reset.

On the preceding build (`7fc2adf8`), the initialization simulation ran on the board's MIPS processor. The physical reset bits and switch masks matched before and after the run. That build did not sample the separate burst force register. Only the model cleared the clock selector and performed the two MAC reset updates.

| Field | Original factory firmware | Native monitor |
| --- | --- | --- |
| GPON MAC version | `0x11110320` | `0x11110320` |
| Lane 0 mode | No live measurement | `0x1f` (off) |
| `RST_DONE` | 1 | 0 |
| `SOFT_RST` | 0 | 0 |
| ONU state | O1 with no fiber | Unavailable |

The [driver notes](gpon/README.md) explain why the reader stops at this point and what the reset simulation checks. A link bit, a version number or an O1 observation cannot establish working GPON service.

### Clock and transmitter readings

The first attempt stopped when a clock or pin reading differed across a transmitter query. The original error did not identify the field. The collector now names each changed field. Six follow-up groups showed no variation. The cause of the first mismatch remains unknown.

The [paired comparison](gpon/README.md#compare-the-hardware-across-a-simulation) then recorded three consistent samples and stopped before running the simulation because the burst override was selected. A separate three-sample digital check after the Ethernet test matched the first saved group. The private reports were 51 seconds apart and agreed apart from their timestamps. The fiber stayed disconnected and the radio stayed off.

| Source | Reading | Interpretation |
| --- | --- | --- |
| Linux clock framework | Reference 25 MHz, CPU 900 MHz, memory 600 MHz, LXB bus 200 MHz | The device tree supplies the reference rate. Linux did not report a GPON PLL lock indication |
| Pin routing | GPIO 2 (TXDIS) and GPIO 4 (TXPWR) both had `gpio=0 dir=0 data=1` | Neither GPIO route was selected. Bank data cannot establish the electrical state of either signal |
| 125 MHz control | `force125=1 value125=1` | The override and its value bit were both set |
| Other clock controls | `stop=0 force155=0 value155=0 force_clk=0 value_clk=0 force_gmii=0 value_gmii=0` | Clock stop and the other three overrides were clear. This gives no frequency or lock measurement |
| Digital reset controls | `rstb=1 gpon_rstb=1 ana_rstb=1 inf_rstb=1 rx_rstb=1 tx_rstb=1` | These fields are separate from the MAC completion bit, which remained clear |
| Transmitter controls | `txdis_sel=0 txdis_oe=0 txdis_inv=0 txdis_force=0 ben_oe=0 ben_inv=0 ben_cfg_inv=0 txsd_force=0 txsd_inv=0` | The TX disable and burst enable output-enable bits were clear. The actual state of the optical transmitter remains unknown |
| Burst override | `ben_force_mode=1 ben_force_value=0` | The override selector was set despite the clear burst output enable. The value bit cannot establish optical power |
| Burst and TX disable settings | `ben_sync=1 ben_pdown=1 ben_pdown_inv=0 silent_ini=1 txdis_delay=4` | The delay field is a code. Its timing units remain unknown |
| Loss input controls | `opt_los_force=0 opt_los_value=0 opt_los_inv=0 cdr_los_inv=0` | No selected optical loss override. The monitor withheld downstream data because reset was incomplete |

**The 125 MHz override was selected in every saved sample.** Both factory versions contain a conditional step that clears this selector after a positive lane poll before the last attempt. The monitor found lane 0 off, so it could not observe that transition.

The [factory startup check](gpon/check_init.py) found three differences. In both releases, both preparation routines pass 0 for burst power-down enable, 2 for the TX disable delay code and 0 for burst force mode. The idle board read 1, 4 and 1 respectively. Those arguments occur at different stages of startup. The differences do not establish the cause of the incomplete reset or justify applying the factory arguments to an idle board.

The [offline metadata check](gpon/README.md#identify-the-driver-selected-by-the-factory-script) matched the RTL8290 module selection in the 4.11.1 startup script. This predicts the branch for the backup’s file names and leaves the physical chip revision unconfirmed.

The factory helper requests GPIO routing for both pins. The RAM session observed a different routing state. Applying the GPIO data bits to the peripheral signals would give an unsupported conclusion about the laser. The test left the pins, lane selection, clocks and reset controls untouched. Physical initialization still requires a verified clock source and independent evidence that the transmitter remains inhibited through startup. See [remaining bench work](gpon/README.md#remaining-bench-work).
