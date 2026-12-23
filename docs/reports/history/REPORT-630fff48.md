# UF-WIFI rev. A · Check of the queues before releasing traffic

**RAM 630fff48 · 22 December 2026** · [Backlog](../../planning/BACKLOG.md) · [Roadmap](../../planning/ROADMAP.md) · [Readiness matrices](../../bench/PREPARATION.md)

The [ONU driver](../../../openwrt/gpon/rtl9607c_onu.c) now checks the data path once more with both directions closed. In QEMU, none of the 39 failures introduced during this check reached the publication call. The kit includes the offer of one generation and six readings of the virtual scheduler.

**The physical GPON connection remains unproven. Keep the fiber disconnected.** The board's scheduler, the transceiver controls, physical DMA integration and registration on a test OLT are still pending. This stage used the PC, emulated MIPS and QEMU without an external interface. There was no access to the board, the physical serial or the flash. The last documented installed image remains `9c457380`.

## GPON-18 · Before publication and at withdrawal

The driver requires the queues to remain closed after the installation of the tables and the association with the GMAC. Only then does it reread the Alloc-ID and the GEM in the [CAM](../../../openwrt/gpon/rtl9607c_tables.c), compare the reception type and the transmit GEM, verify the VLAN policy and check the shared rings. A last reading from the scheduler must confirm the same reservation and both directions closed. After opening, flow supervision uses the direct fields without starting operations on the CAM.

| Failure injected with the flows closed | Cases rejected |
| --- | ---: |
| Mismatch in the two CAM results or in the two direct fields | 4 |
| Bus error on each of the accesses of the new flow table check | 10 |
| Global filtering, PON ingress, PVID or tag preservation on ports 5 and 9 | 5 |
| Mismatched VLAN, missing physical reading or LAN copy, or unexpected positive return | 4 |
| Error in each of the eight GMAC fields in both passes | 16 |

The [grant test](../../../openwrt/gpon/vm/fixture.c) also rejected four combinations outside the profile, three mismatched reservations and 19 read failures in each of the five queue checks, totaling 95 read failures. On each withdrawal due to error, the guest required restoration of the LAN, rejection of the withdrawn generation and preservation of the management channel.

The [withdrawal test](../../../openwrt/gpon/test_release.c) ran 19 cases on the PC and another 19 on emulated MIPS. The controller tries to suspend the scheduler even when it has lost the association with the GMAC. If it does not confirm ownership of the tables or the stop, it preserves the entries and blocks new reservations. An uncertain CAM removal also blocks the controller.

## GPON-18 and GPON-24 · Reservation record

The [queue capture](../../../openwrt/gpon/exemplo-filas.json) came from the virtual device during session 2, revision 4, generation 9. The [comparator](../../../openwrt/queue_routes.py) uses the offer and the binding to select the second of the three routes. SIDs 53 and 87 must persist during the six observations. SIDs 57 and 88 belong to another route and cannot replace the offered one. The proof of the reservation is valid only for the in-memory model.

| Stage | RX e TX | Instant on the guest monotonic clock in ns |
| --- | --- | ---: |
| Reservation | Closed | 123640674285 |
| Programming | Closed | 123640906164 |
| Check | Closed | 123640931454 |
| Publication | Open | 123640955771 |
| Supervision | Open | 203800319099 |
| Stop | Closed | 203801141727 |

The verifier compares the publication and stop window with the network events. The path and DNS records on the `pon0`, `pon0.600` and `pon0.303` interfaces fell within it. Generation 10 only started the traffic tests after generation 9 stopped. The timestamps include the cost of emulation and do not serve to define hardware deadlines.

## Local validation

| Environment | Result |
| --- | --- |
| RAM image | Identical rebuild with `bash openwrt/build.sh --recheck`. MIPS kernel of 9,277,952 bytes, 459 entries in the initramfs and DTB of 9,511 bytes. The tree's compiler still emits the inherited `unit_address_vs_reg` warning at `/soc`. |
| PC | 257 tests in the full suite and 235 in the quick one, with cases in common. Both check the management DMA history, including counts of missing or improper responses after withdrawal. |
| Backlog | Nine checker tests passed. The four tables of queues, traffic, interrupts and OMCI counters were compared with the exported values, including units and order of the rounds. The check included the 20 CSV columns, the linking of the 29 items to the seven stages, the dependencies and the local links of the backlog. The kernel identification was also compared with the report and with the three simulated reads. |
| Memory | Eight C tests passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer on the PC, with read-only sources and an isolated network. |
| PC and emulated MIPS | The [shared test](../../../openwrt/gpon/test_shared.py) checked the queues and the rings, 30 I²C route failures, 644 invalid profile application counts and the OMCI sequences of 13 and 42 requests. Each architecture tested 12 creation and removal orders and 20 expected rejections. |
| MIPS on isolated network | 38 tests of Wi-Fi, GPON, VLAN and LuCI. The virtual bridge delivered per run 480 sequential frames, 1,920 in the set of per-pair tests and 4,800 with the concurrent senders, without copies to the PON. The AP's Ethernet pair represents the bridge. There was no measurement of the radio. |
| QEMU | The [test](../../../openwrt/gpon/test_vm.py) finished with `UF_ONU_VM_OK`. Reprocessing the log reproduced exactly the queue and traffic records and the recovery ZIP. The first run was interrupted before the four resumptions. The data presented are from the following full run. |
| Kit | Two generations produced identical files. After extraction, the 64 files, the manifest, the individual comparisons, the complete series and the kit examples were checked. The comparison with the previous series rejected the ZIP replacement. |

### Recovery and management counters

The [comparator](../../../openwrt/offline.py) reports the change in accepted requests and completed responses up to the failure and during the resumption. The accumulated difference between these counters does not measure how many descriptors are pending. An individual record may have a different load. The test of two requests and two responses per resumption applies to the programmed QEMU sequence.

| Failure | Requests up to the failure | Responses completed up to the failure | Requests in the resumption | Responses in the resumption |
| --- | ---: | ---: | ---: | ---: |
| Signal | 1 | 0 | 2 | 2 |
| Power | 1 | 0 | 2 | 2 |
| Isolation | 0 | 0 | 2 | 2 |
| Supervision deadline | 1 | 0 | 2 | 2 |

The guest delays one response in three of the four tests and invalidates the previous completion after the withdrawal. In each resumption, it programs the T-CONT and creates the GEM. The series confirms that no new full-queue blocks, old management drops, interrupt recoveries, expirations, TO1 timeouts or IRQ failures appeared during those windows. The test also verifies that completed responses never exceed accepted requests in the guest records.

| Simulated failure | Rounds | Session | Generation | Closing in ms | Resumption in s |
| --- | --- | --- | --- | ---: | ---: |
| Signal | 6 → 7 | 126 → 127 | 11 → 12 | 2.396 | 9.451 |
| Power | 8 → 9 | 127 → 128 | 209 → 210 | 1.838 | 9.047 |
| Isolation | 9 → 10 | 128 → 129 | 210 → 211 | 1.999 | 9.133 |
| Supervision deadline | 10 → 11 | 129 → 130 | 211 → 212 | 1.884 | 9.669 |

The intervals start at the failure request. Closing ends when the interface becomes inactive and resumption ends after the 1,472-byte UDP exchange. In each failure there was one pending TX data descriptor, one frame dropped without service and one residual IPv4 address. The new generation waited for the address to be removed.

### Traffic in the guest

The 11 rounds delivered 352 of 352 UDP echoes of 1,024 bytes. The test confirmed eight DHCP leases on VLAN 600, 14 DNS queries and IPv4 MTU of 1,500 bytes. In each direction, the guest transferred 32,768 bytes in the sequential TCP test and 26,624 UDP bytes and 131,072 TCP bytes in the simultaneous tests.

| Round | Interface | Session / generation | DNS | Echo p50 in ms | Echo p95 in ms | Simultaneous UDP per direction in Mbit/s | Simultaneous TCP per direction in Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0.104 | 0.308 | 71.738 | 86.293 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0.059 | 0.189 | 10.447 | 103.351 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0.052 | 0.117 | 86.702 | 118.689 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0.045 | 0.097 | 78.705 | 124.976 |
| 5 | `pon0` | 2 / 10 | 1 | 0.043 | 0.102 | 22.011 | 146.446 |
| 6 | `pon0.600` | 126 / 11 | 1 | 0.049 | 0.129 | 20.286 | 101.074 |
| 7 | `pon0.600` | 127 / 12 | 1 | 0.047 | 0.104 | 17.676 | 110.484 |
| 8 | `pon0.600` | 127 / 209 | 1 | 0.047 | 0.113 | 20.972 | 149.064 |
| 9 | `pon0.600` | 128 / 210 | 1 | 0.046 | 0.122 | 33.823 | 106.588 |
| 10 | `pon0.600` | 129 / 211 | 1 | 0.046 | 0.127 | 32.127 | 99.927 |
| 11 | `pon0.600` | 130 / 212 | 1 | 0.047 | 0.135 | 16.721 | 122.896 |

The times include virtual machine scheduling and the peer's response. They do not estimate the latency or capacity of the fiber.

### Virtual bridge resumption

The [isolated test](../../../openwrt/test_bridge.py) passed three times with the same image. The table shows the median of each time from the command to re-enable the interface. The simultaneous exchange ends when the test receives a frame of 1,514 bytes in each direction.

| Interface | Forwarding in ms | DHCP in ms | Simultaneous exchange in ms |
| --- | ---: | ---: | ---: |
| lan1 | 2.739 | 27.015 | 27.059 |
| lan2 | 2.506 | 24.867 | 24.929 |
| lan3 | 2.552 | 19.979 | 20.012 |
| lan4 | 4.310 | 20.997 | 21.039 |
| ap0 | 2.455 | 19.221 | 19.280 |

### Concurrent traffic during the drops

Each active interface sent 48 frames to **each one** of the others. A barrier synchronized the senders in four bursts. The test verified the bytes and the order per path, rejected extra copies and kept listening on `pon0` and on the disabled interface. It also checked the packet, byte, error and drop counters at both ends of each active virtual pair. The counters include other protocols, so they serve as a floor for packets and bytes. The exact count uses the test frames.

| State | Paths | Frames | Bytes per port and direction | 1st test in ms | 2º em ms | 3º em ms | Median in Mbit/s per port and direction |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Before the drops | 20 | 960 | 131,072 | 4.980 | 4.750 | 5.291 | 210.5 |
| lan1 down | 12 | 576 | 98,304 | 3.791 | 3.009 | 3.262 | 241.1 |
| lan2 down | 12 | 576 | 98,304 | 3.703 | 4.719 | 3.986 | 197.3 |
| lan3 down | 12 | 576 | 98,304 | 3.178 | 3.697 | 4.720 | 212.7 |
| lan4 down | 12 | 576 | 98,304 | 3.597 | 3.718 | 3.166 | 218.6 |
| ap0 down | 12 | 576 | 98,304 | 4.447 | 3.792 | 3.807 | 206.6 |
| After the resumptions | 20 | 960 | 131,072 | 6.012 | 5.020 | 5.606 | 187.1 |

Each run delivered 4,800 of 4,800 frames in seven windows of concurrent traffic, with 2,880 during the five drops. No test frame appeared on the wrong interface. The counters of the active ends indicated no new errors or drops. The AP's Ethernet pair took part in 1,920 of those frames. The previous per-pair and sequential tests remain separate from this count.

The rate uses the bytes after the 14-byte Ethernet header and the common interval up to the last reception. It includes PC scheduling, synchronization and processing in Python. It is a reference for repeating this virtual test. LAN negotiation, the board DMA and the radio remain unmeasured in this version.

### How to check without accessing the board

To reproduce the service and ring withdrawal tests with an already built tree, run `python3 -B openwrt/gpon/test_shared.py` with `UF_QEMU_MIPS` pointing to the static emulator. For the bridge and controller tests, see the [execution guide](../../../openwrt/README.md).

At the repository root, with both ZIP files present, run the following commands.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-630fff48.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-630fff48.zip --json
python3 -B openwrt/offline.py --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --filas openwrt/gpon/exemplo-filas.json --wan openwrt/gpon/exemplo-wan.txt --json
python3 -B openwrt/offline.py --matriz-lan openwrt/gpon/exemplo-lan.json --json
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --artefatos
```

## Artifacts

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` in this version's kit | 4137863 | `a5cc1b9dfa37e9f1dd152b3d6c2fa3c60e73aeb946b10c09fc04cb5117d8d166` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-630fff48.zip` | 4282194 | `4167089ea67023477b47cf24a3d6a2693e6cf6220ca84605e25c76e7e79be2ad` |
| `artifacts/QEMU-630fff48.zip` | 10966 | `062ae8f2b6efcffcb100511f5ccef263dc8c95316747731e23ca3223fda272ed` |
| [gpon/exemplo-trafego.json](../../../openwrt/gpon/exemplo-trafego.json) | 19604 | `19ce814644c111a9ccf57173123a7dc5a3a4dc6246c26ce599f3ae425c3efeb1` |
| [gpon/exemplo-protecao.json](../../../openwrt/gpon/exemplo-protecao.json) | 7290 | `c4b4d2f02d10dd312df86fcca87f7e7d072a35e05bf6f1be6225ab45850225de` |
| [gpon/exemplo-filas.json](../../../openwrt/gpon/exemplo-filas.json) | 3648 | `28e25718d6a352ada69a48206d8e5f2587aef1949a65c23475166bb1df68c8f5` |

The kernel notes have SHA-256 `77caa96dd11e44d5e987c60c52cfb0190ca8cd80de26c0a74755d2117fbcd11d`. The kit includes the traffic and queue records and the fictitious protection example. The recoveries ZIP is separate.

## Coverage by item

The [29 items](../../planning/BACKLOG.md) remain open. Each row identifies the scope of the available evidence.

| ID | Result |
| --- | --- |
| [GPON-01](../../planning/BACKLOG.md#gpon-01) | PC · Diagnostic with a simulated adapter distinguished permission denied, port busy and missing tool. No real port was queried. |
| [GPON-02](../../planning/BACKLOG.md#gpon-02) | PC · The reader kept the invalid byte warning and the prompt in test data. |
| [GPON-03](../../planning/BACKLOG.md#gpon-03) | PC · Identical rebuild and CRC of the RAM load checked by simulation. |
| [GPON-04](../../planning/BACKLOG.md#gpon-04) | PC · 23 register regions, GMAC0 route to CPU 9, GPIO, radio and configuration without MTD checked in the image. |
| [GPON-05](../../planning/BACKLOG.md#gpon-05) | PC and emulated MIPS · Three simulated reads, eight selector combinations and LuCI texts checked. Boot change rejected. |
| [GPON-06](../../planning/BACKLOG.md#gpon-06) | Virtual LAN · Four LANs and the AP pair recovered DHCP and traffic. In each of the three tests, 480 sequential frames arrived, 1,920 in the per-pair tests and 4,800 of 4,800 with concurrent senders. PC · Simulated matrix with 16 throughput and loss measurements, four return times and comparison with four reports. |
| [GPON-07](../../planning/BACKLOG.md#gpon-07) | PC · Fictitious records before, in RAM and after the return compared. No physical reboot. |
| [GPON-08](../../planning/BACKLOG.md#gpon-08) | Local code · Parameters of the archived script identified in check_init.py. The physical revision remains unknown. |
| [GPON-09](../../planning/BACKLOG.md#gpon-09) | PC and QEMU · 59 fictitious protection events. The controller requested the cutoff before NAPI removal in four service losses and blocked a new startup after an uncertain shutdown. |
| [GPON-10](../../planning/BACKLOG.md#gpon-10) | PC and emulated MIPS · 30 invalid combinations of devices and properties rejected. QEMU · Four invalid I²C bindings, seven contentions for the segment and 24 invalid SMBus completions rejected. |
| [GPON-11](../../planning/BACKLOG.md#gpon-11) | PC and emulated MIPS · 644 invalid application counts rejected on each architecture. QEMU · Four partial applications interrupted before readback. Shutdown confirmation preceded the wait for NAPI in the four simulated service interruptions. |
| [GPON-12](../../planning/BACKLOG.md#gpon-12) | PC · Fictitious power levels with a maximum error of 0.3 dB in RX and 0.2 dB in TX. Limits and LOS checked. |
| [GPON-13](../../planning/BACKLOG.md#gpon-13) | PC and emulated MIPS · Independent deadlines checked at 25 points across five phases and 40 mode changes rejected. QEMU · Five expired deadlines, 24 failures after reset and 192 GMAC failures prevented O2. Physical reference pending. |
| [GPON-14](../../planning/BACKLOG.md#gpon-14) | PC and emulated MIPS · Three commands without a confirmed change and six unstable reset readings rejected. The self-test accepted completion on the first reading after release. |
| [GPON-15](../../planning/BACKLOG.md#gpon-15) | QEMU · LOS, LOF and LOM alarms and five interrupt path failures exercised. PC and emulated MIPS · Empty readings or readings with a positive return rejected at the nine GTC positions and the 31 preparation positions. |
| [GPON-16](../../planning/BACKLOG.md#gpon-16) | PC and emulated MIPS · 1,026 TX formats with 128 changes per format. QEMU · 159 altered returns rejected per traffic type, two intact returns accepted and 1,980-byte RX. |
| [GPON-17](../../planning/BACKLOG.md#gpon-17) | PC and emulated MIPS · 36,720 TX queue configurations and 1,893,120 mismatches detected per architecture. RX · 384 state readings, 33 holds and 4,088 late completions. QEMU · Seven conflicts rejected, three DMA checks before O2 and four stops with IRQ masked before the simulated optical cutoff. |
| [GPON-18](../../planning/BACKLOG.md#gpon-18) | QEMU · Four offers without authorization, 95 queue read failures, three incorrect reservations and 39 failures before publication rejected. Six readings from reservation to stop. PC and emulated MIPS · 19 withdrawal cases per architecture. |
| [GPON-19](../../planning/BACKLOG.md#gpon-19) | PC · The three fictitious routes in the queue file matched the table in the guest's C code. Real OLT profile pending. |
| [GPON-20](../../planning/BACKLOG.md#gpon-20) | PC · Record format tested with attenuation and the ability to measure bursts declared in fictitious data. |
| [GPON-21](../../planning/BACKLOG.md#gpon-21) | QEMU · 67 automatic entries into O5, including 61 management channel failure tests. One of them simulated a pending response with no position in the GMAC ring. PC and emulated MIPS · 70 invalid readings rejected during the check of the simulated assignment. |
| [GPON-22](../../planning/BACKLOG.md#gpon-22) | PC · Simulated request in O5, provider failure and handling without repetition tested. Real method undefined. |
| [GPON-23](../../planning/BACKLOG.md#gpon-23) | PC and emulated MIPS · The 13 and the 42 OMCI requests matched the C code. The 12 creation and withdrawal orders and the 20 expected rejections were checked per architecture. |
| [GPON-24](../../planning/BACKLOG.md#gpon-24) | PC and QEMU · Six queue readings compared with the offer. Three rounds of traffic within the first grant, 45 GEM read failures rejected and eight virtual observations in clear mode checked. |
| [GPON-25](../../planning/BACKLOG.md#gpon-25) | QEMU · 352 of 352 UDP echoes and IPv4 MTU of 1,500 bytes. In the 11 rounds, each direction transferred 32,768 TCP bytes in sequence and 131,072 in the simultaneous test. |
| [GPON-26](../../planning/BACKLOG.md#gpon-26) | QEMU and emulated MIPS · Eight leases on VLAN 600 and 14 DNS queries with confirmed source and return interface. Old IPv4 blocked on pon0 and five VLANs. |
| [GPON-27](../../planning/BACKLOG.md#gpon-27) | QEMU · Four timed withdrawals and resumptions. Each resumption confirmed two OMCI requests and two responses. The bindings, the WAN and the counters matched the traffic rounds. |
| [GPON-28](../../planning/BACKLOG.md#gpon-28) | Isolated bridge · Per test, the AP peer took part in 192 frames in sequence, 768 per pair and 1,920 with concurrent senders. It recovered DHCP and traffic. Radio without a physical test. |
| [GPON-29](../../planning/BACKLOG.md#gpon-29) | PC · 64-file kit reproduced and checked. The local check cross-checked seven artifacts. The 29 physical criteria remain open. |
