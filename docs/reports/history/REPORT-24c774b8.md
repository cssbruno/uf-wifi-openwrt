# UF-WIFI rev. A · Queue draining and service confirmation

**RAM 24c774b8 · 22 December 2026** · [Backlog](../../planning/BACKLOG.md) · [Roadmap](../../planning/ROADMAP.md) · [Preparation matrices](../../bench/PREPARATION.md)

The [ONU driver](../../../openwrt/gpon/rtl9607c_onu.c) requires independent admission and activity signals for RX and TX. Closing the queues prevents new frames from entering. The idle confirmation tells whether the engines have already finished the accesses that depend on the service tables. Publication now also requires a new read of the GEM assignment and state after checking the CAMs and the rings.

**The physical GPON connection remains unproven. Keep the fiber disconnected.** Still missing are the electrical control of the transceiver, the physical signals and queues of the GMAC, the board scheduler and registration on a test OLT. This step used the PC, emulated MIPS and QEMU without an external interface. There was no access to the board, the physical serial port or the flash. The last documented installed image remains `9c457380`.

## GPON-18 · When the tables can change

The [scheduler](../../../openwrt/gpon/rtl9607c_controller.h) must supply the four indicators in the same read as the reserved route. The [data contract](../../../openwrt/gpon/rtl9607c_data.h) distinguishes the activity of the scheduler engines from the return of descriptors to the processor by the GMAC. A generation may have a descriptor waiting for completion in the CPU even after the scheduler has finished using the table.

| Moment of the check | What the driver requires | Response to a mismatch |
| --- | --- | --- |
| Reservation | RX and TX closed and idle | Stops before the first command to the tables |
| Programming and check | Same generation and route, both closed and idle | Suspends the reservation before releasing the flows |
| Publication and supervision | Both open and valid activity indications | Withdraws the rejected generation |
| Stop | Both closed and idle after the suspend command | Preserves the VLAN and CAM entries and blocks new reservations if the stop is uncertain |

In the [withdrawal test](../../../openwrt/gpon/test_release.c), each indicator took four conditions. The function received 0, 1, an out-of-range value or a read that omitted the field. Across the three internal phases, there were 768 checks per architecture. Only one combination passed with the flows closed before publishing, four passed during service and one passed after the stop. The 25 withdrawal tests also checked whether the controller preserved the tables in the face of a failure.

The [shared test](../../../openwrt/gpon/test_shared.py) reproduced the decisions of the C function in the six stages of the `v3` record. At each stage, it replaced the four indications in the queue file with all 256 combinations of the test. On each architecture, the 1,536 decisions matched `--filas`. Twelve cases were valid, four in the closed phases and eight in the two service phases.

In [QEMU](../../../openwrt/gpon/vm/fixture.c), there were 25 failures in each of the three closed checks and 23 in each of the two checks with the service open. The 121 failures stopped the operation. The four valid activity combinations with the service open passed. The guest also rejected four offers outside the authorized list, three inconsistent reservations and 39 failures in the check of tables, VLAN and GMAC.

## GPON-24 · GEM assignment and state

The controller compares the current assignment with the reserved service and requests an independent read from whoever is responsible for the GEM. It repeats the comparison after the GMAC checks, while the flows are still closed. It then checks the queues before publishing. In the tests, the 30 failures of the two closed stages prevented the publish call. The other 30 occurred at the first confirmation after opening or at revalidation. The controller rejected the reuse of withdrawn generations.

The [virtual device](../../../openwrt/gpon/vm/tables.h) supplies simulated indications. An unknown state remains pending in the comparison with the OLT. The test does not measure encryption negotiation or traffic on the fiber.

## GPON-18 and GPON-24 · Reservation record

The [queue capture](../../../openwrt/gpon/exemplo-filas.json) came from the virtual device during session 2, revision 4, generation 9. The [comparator](../../../openwrt/queue_routes.py) selected the second of the three routes by the offer and the binding. The `v3` format tracks activity per direction in the six observations. The previous `v2` format is still accepted for the sequence and admission, with `drenagem_conferida` equal to `false`.

| Stage | RX and TX admission | RX engine | TX engine | Instant on the guest monotonic clock in ns |
| --- | --- | --- | --- | ---: |
| Reservation | Closed | Idle | Idle | 83938384858 |
| Programming | Closed | Idle | Idle | 83938522880 |
| Check | Closed | Idle | Idle | 83938561468 |
| Publication | Open | Idle | Idle | 83938575480 |
| Supervision | Open | Idle | Idle | 154213340745 |
| Stop | Closed | Idle | Idle | 154214326894 |

Each read describes the instant of the observation. An idle engine in the sample does not mean absence of traffic throughout the interval. The records of the first three rounds and of the DNS queries on the `pon0`, `pon0.600` and `pon0.303` interfaces fell between the opening and the stop. Generation 10 started its traffic tests after generation 9 stopped.

## Local validation

| Environment | Result |
| --- | --- |
| RAM image | Identical rebuild with `bash openwrt/build.sh --recheck`. MIPS kernel of 9,277,952 bytes, 459 entries in the initramfs and DTB of 9,511 bytes. The tree's compiler still emits the inherited `unit_address_vs_reg` warning at `/soc`. |
| PC | 267 tests in the full suite and 245 in the quick one, with cases in common. Both suites include the check of the four queue indicators and compatibility with the two previous formats. |
| Backlog | Nine checker tests passed. The four tables of queues, traffic, interrupts and OMCI counters were compared with the exported values, including units and order of the rounds. The check included the 20 CSV columns, the linking of the 29 items to the seven stages, the dependencies and the local links of the backlog. The kernel identification was also compared with the report and with the three simulated reads. |
| Memory | Eight C tests passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer on the PC, with read-only sources and an isolated network. |
| PC and emulated MIPS | The [shared test](../../../openwrt/gpon/test_shared.py) checked the queues and the rings, 30 I²C route failures, 644 invalid profile application counts and the OMCI sequences of 13 and 42 requests. Each architecture tested 12 creation and removal orders and 20 expected rejections. |
| MIPS on isolated network | 38 tests of Wi-Fi, GPON, VLAN and LuCI. The virtual bridge delivered per run 480 sequential frames, 1,920 in the set of per-pair tests and 4,800 with the concurrent senders, without copies to the PON. The AP's Ethernet pair represents the bridge. There was no measurement of the radio. |
| QEMU | The [test](../../../openwrt/gpon/test_vm.py) finished with `UF_ONU_VM_OK`. Reprocessing the record reproduced exactly the queue and traffic records and the recovery ZIP. |
| Kit | Two generations produced identical files. After extraction, the 66 files, the manifest, the individual comparisons, the complete series and the kit examples were checked. The comparison with the previous series rejected the ZIP replacement. The kit detected improper occupancy on RX and on TX at the stop and accepted the previous record without attesting to draining. |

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
| Signal | 6 → 7 | 130 → 131 | 11 → 12 | 3.879 | 15.896 |
| Power | 8 → 9 | 131 → 132 | 250 → 251 | 1.867 | 11.412 |
| Isolation | 9 → 10 | 132 → 133 | 251 → 252 | 2.748 | 12.122 |
| Supervision deadline | 10 → 11 | 133 → 134 | 252 → 253 | 2.559 | 9.817 |

The intervals start at the failure request. Closing ends when the interface becomes inactive and resumption ends after the 1,472-byte UDP exchange. In each failure there was one pending TX data descriptor, one frame dropped without service and one residual IPv4 address. The new generation waited for the address to be removed.

### Traffic in the guest

The 11 rounds delivered 352 of 352 UDP echoes of 1,024 bytes. The test confirmed eight DHCP leases on VLAN 600, 14 DNS queries and IPv4 MTU of 1,500 bytes. In each direction, the guest transferred 32,768 bytes in the sequential TCP test and 26,624 UDP bytes and 131,072 TCP bytes in the simultaneous tests.

| Round | Interface | Session / generation | DNS | Echo p50 in ms | Echo p95 in ms | Simultaneous UDP per direction in Mbit/s | Simultaneous TCP per direction in Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0.058 | 0.140 | 39.809 | 101.821 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0.063 | 0.171 | 9.249 | 88.598 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0.048 | 0.142 | 8.709 | 135.245 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0.047 | 0.119 | 17.571 | 85.626 |
| 5 | `pon0` | 2 / 10 | 1 | 0.043 | 0.106 | 106.789 | 145.245 |
| 6 | `pon0.600` | 130 / 11 | 1 | 0.070 | 0.239 | 62.113 | 81.600 |
| 7 | `pon0.600` | 131 / 12 | 1 | 0.271 | 0.572 | 15.740 | 55.428 |
| 8 | `pon0.600` | 131 / 250 | 1 | 0.049 | 0.116 | 20.903 | 90.590 |
| 9 | `pon0.600` | 132 / 251 | 1 | 0.054 | 0.145 | 15.244 | 85.168 |
| 10 | `pon0.600` | 133 / 252 | 1 | 0.046 | 0.108 | 9.548 | 142.840 |
| 11 | `pon0.600` | 134 / 253 | 1 | 0.049 | 0.131 | 8.601 | 137.826 |

The times include virtual machine scheduling and the peer's response. They do not estimate the latency or capacity of the fiber.

### Virtual bridge resumption

The [isolated test](../../../openwrt/test_bridge.py) passed three times with the same image. The table shows the median of each time from the command to re-enable the interface. The simultaneous exchange ends when the test receives a frame of 1,514 bytes in each direction.

| Interface | Forwarding in ms | DHCP in ms | Simultaneous exchange in ms |
| --- | ---: | ---: | ---: |
| lan1 | 4.405 | 23.620 | 23.724 |
| lan2 | 4.998 | 25.473 | 25.543 |
| lan3 | 5.146 | 24.697 | 24.842 |
| lan4 | 5.094 | 22.425 | 22.491 |
| ap0 | 3.028 | 28.381 | 28.482 |

### Concurrent traffic during the drops

Each active interface sent 48 frames to **each one** of the others. A barrier synchronized the senders in four bursts. The test verified the bytes and the order per path, rejected extra copies and kept listening on `pon0` and on the disabled interface. It also checked the packet, byte, error and drop counters at both ends of each active virtual pair. The counters include other protocols, so they serve as a floor for packets and bytes. The exact count uses the test frames.

| State | Paths | Frames | Bytes per port and direction | 1st test in ms | 2º em ms | 3º em ms | Median in Mbit/s per port and direction |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Before the drops | 20 | 960 | 131,072 | 5.948 | 6.965 | 7.995 | 150.6 |
| lan1 down | 12 | 576 | 98,304 | 3.700 | 9.646 | 3.663 | 212.6 |
| lan2 down | 12 | 576 | 98,304 | 3.939 | 4.217 | 5.078 | 186.5 |
| lan3 down | 12 | 576 | 98,304 | 5.026 | 4.678 | 4.724 | 166.5 |
| lan4 down | 12 | 576 | 98,304 | 3.347 | 4.697 | 4.516 | 174.1 |
| ap0 down | 12 | 576 | 98,304 | 4.393 | 4.105 | 5.089 | 179.0 |
| After the resumptions | 20 | 960 | 131,072 | 5.474 | 16.408 | 6.496 | 161.4 |

Each run delivered 4,800 of 4,800 frames in seven windows of concurrent traffic, with 2,880 during the five drops. No test frame appeared on the wrong interface. The counters of the active ends indicated no new errors or drops. The AP's Ethernet pair took part in 1,920 of those frames. The previous per-pair and sequential tests remain separate from this count.

The rate uses the bytes after the 14-byte Ethernet header and the common interval up to the last reception. It includes PC scheduling, synchronization and processing in Python. It is a reference for repeating this virtual test. LAN negotiation, the board DMA and the radio remain unmeasured in this version.

### How to check without accessing the board

To reproduce the service and ring withdrawal tests with an already built tree, run `python3 -B openwrt/gpon/test_shared.py` with `UF_QEMU_MIPS` pointing to the static emulator. For the bridge and controller tests, see the [execution guide](../../../openwrt/README.md).

At the repository root, with both ZIP files present, run the following commands.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-24c774b8.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-24c774b8.zip --json
python3 -B openwrt/offline.py --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --filas openwrt/gpon/exemplo-filas.json --wan openwrt/gpon/exemplo-wan.txt --descritores-omci openwrt/gpon/exemplo-descritores.json --json
python3 -B openwrt/offline.py --matriz-lan openwrt/gpon/exemplo-lan.json --json
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --artefatos
```

## Artifacts

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` in this version's kit | 4138215 | `b4c825a5b64d3c515fb7d5c89ec2511c91451031815feb7e08151ca8ff6b9746` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-24c774b8.zip` | 4288574 | `d48a071574a2da6129252aaf8f43f9de75152222b2049cdbd99a775ee005badc` |
| `artifacts/QEMU-24c774b8.zip` | 10966 | `e7c5113bb8bff5d536fb14c96db88d32a078122e78f5d4f5fac94ba8ee2f594f` |
| [gpon/exemplo-trafego.json](../../../openwrt/gpon/exemplo-trafego.json) | 19612 | `55bd7b7d33c9cf874f31165ed51bfb91d39a09a51a33c153b9a9433f136c6874` |
| [gpon/exemplo-protecao.json](../../../openwrt/gpon/exemplo-protecao.json) | 7290 | `4f349dc66f1c6f8f77f5689e633f9b2867410e0d819a0982d09558ab40e420f8` |
| [gpon/exemplo-filas.json](../../../openwrt/gpon/exemplo-filas.json) | 3944 | `fd35491da87058896ff5fe493ee9e8ff29d0fe122145d2da2ccb047a0942998d` |
| [gpon/exemplo-descritores.json](../../../openwrt/gpon/exemplo-descritores.json) | 2144 | `d31ea3fbcbf040224e32f0840367315f4d0b0980c40bd1af46d0894f93e6443a` |

The kernel notes have SHA-256 `990dd13b7e0f968d6a84e1b3d4ba40d36a3db4acf4cbea5b7ecb0ae887146e25`. The kit includes the traffic and queue records and the synthetic examples of protection and OMCI descriptors. The recovery ZIP is separate.

## Coverage by item

The [29 items](../../planning/BACKLOG.md) remain open. Each row identifies the scope of the available evidence.

| ID | Result |
| --- | --- |
| [GPON-01](../../planning/BACKLOG.md#gpon-01) | PC · With the simulated adapter, the terminal rejected a mismatched selector, port change, lack of permission, busy port and inconclusive query. The diagnostics and the utilities stopped the operation on error. No real port was queried. |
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
| [GPON-16](../../planning/BACKLOG.md#gpon-16) | PC and emulated MIPS · 1,026 TX formats with 128 alterations per format. QEMU · 159 altered returns rejected per traffic type, two intact returns accepted and 1,980-byte RX. PC · Comparison with the driver on four synthetic descriptors, eight intact controls and 896 one-bit alterations. |
| [GPON-17](../../planning/BACKLOG.md#gpon-17) | PC and emulated MIPS · 36,720 TX configurations and 1,893,120 mismatches per architecture. RX · Two passes of 128 bits, eight omissions, 18 memory or configuration replacements, 384 state readings, 33 holds and 4,088 late completions. QEMU · Four configuration failures during an OMCI request prevented the response. |
| [GPON-18](../../planning/BACKLOG.md#gpon-18) | QEMU · Four offers without authorization, 121 queue read failures, three incorrect reservations and 39 failures before publication rejected. The four in-service activity combinations were accepted. PC and emulated MIPS · 768 admission and activity combinations and 25 withdrawal cases per architecture. |
| [GPON-19](../../planning/BACKLOG.md#gpon-19) | PC · The three fictitious routes in the queue file matched the table in the guest's C code. Real OLT profile pending. |
| [GPON-20](../../planning/BACKLOG.md#gpon-20) | PC · Record format tested with attenuation and the ability to measure bursts declared in fictitious data. |
| [GPON-21](../../planning/BACKLOG.md#gpon-21) | QEMU · 71 automatic entries into O5, including 65 management channel failure tests. One of them simulated a pending response with no position in the GMAC ring. PC and emulated MIPS · 70 invalid readings rejected during the check of the simulated assignment. |
| [GPON-22](../../planning/BACKLOG.md#gpon-22) | PC · Simulated request in O5, provider failure and handling without repetition tested. Real method undefined. |
| [GPON-23](../../planning/BACKLOG.md#gpon-23) | PC and emulated MIPS · The 13 and the 42 OMCI requests matched the C code. The 12 creation and withdrawal orders and the 20 expected rejections were checked per architecture. |
| [GPON-24](../../planning/BACKLOG.md#gpon-24) | PC and QEMU · Six queue readings with admission and activity in each direction. Three rounds of traffic within the first grant. The controller rejected 60 GEM read failures and confirmed eight virtual observations in clear mode. |
| [GPON-25](../../planning/BACKLOG.md#gpon-25) | QEMU · 352 of 352 UDP echoes and IPv4 MTU of 1,500 bytes. In the 11 rounds, each direction transferred 32,768 TCP bytes in sequence and 131,072 in the simultaneous test. |
| [GPON-26](../../planning/BACKLOG.md#gpon-26) | QEMU and emulated MIPS · Eight leases on VLAN 600 and 14 DNS queries with confirmed source and return interface. Old IPv4 blocked on pon0 and five VLANs. |
| [GPON-27](../../planning/BACKLOG.md#gpon-27) | QEMU · Four timed withdrawals and resumptions. Each resumption confirmed two OMCI requests and two responses. The bindings, the WAN and the counters matched the traffic rounds. |
| [GPON-28](../../planning/BACKLOG.md#gpon-28) | Isolated bridge · Per test, the AP peer took part in 192 frames in sequence, 768 per pair and 1,920 with concurrent senders. It recovered DHCP and traffic. Radio without a physical test. |
| [GPON-29](../../planning/BACKLOG.md#gpon-29) | PC · 66-file kit reproduced and checked. The local check cross-checked eight artifacts. The 29 physical criteria remain open. |
