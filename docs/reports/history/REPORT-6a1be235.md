# UF-WIFI rev. A · Confirmation of the management queue state

**RAM 6a1be235 · 22 December 2026** · [Backlog](../../planning/BACKLOG.md) · [Roadmap](../../planning/ROADMAP.md) · [Readiness matrices](../../bench/PREPARATION.md)

The driver now requires an independent reading of the reception opening, the interrupt mask and the DMA activity. A stop confirmation without this reading keeps the descriptors and buffers reserved. The change applies to the ONU's management channel.

**The physical GPON connection is still unavailable.** The party responsible for the GMAC still needs to implement the reading of the physical indicators and the control of the queues on the board. The image keeps the radio and the two I²C masters disabled. Keep the fiber disconnected. This round used the PC, emulated MIPS and a virtual machine without an external network. There was no access to the physical serial, the flash, the board or an OLT. The last known installed version is `9c457380`.

## Changes in stages 17, 21 and 27

The [controller interface](../../../openwrt/gpon/rtl9607c_controller.h) requires `rx_state` when associating the management queue. The [reception code](../../../openwrt/gpon/rtl9607c_controller.c) initializes the three fields with invalid values. The operation must fill all of them with 0 or 1 without clearing events, without waiting and without relying on the copy of the last command. The reading takes place under the same lock that protects the queue interrupt.

| Moment | What the controller requires | Result on mismatch |
| --- | --- | --- |
| Before arming the ring | Stop confirmed by the owner, NAPI unbound, admission closed, interrupt masked and engine idle | Stops before writing descriptors |
| Before and after queuing the Configure_Port-ID confirmation | Configuration unchanged, queue closed, ring intact, DMA idle and interrupt masked with no pending event | Prevents the first confirmation or ends the session without repeating the one already queued |
| Opening | Ring configuration preserved, admission open and interrupt still masked | Stops before accepting requests |
| Interrupt and processing | Reads the mask before acknowledging the event and after rearming. The state must follow NAPI | Records a queue failure and requests shutdown |
| Active service | Queue open, mask consistent with the NAPI state, complete engine reading | Stops the session if the state diverges |
| Withdrawal | NAPI unbound, stop confirmation and new reading of queue closed, interrupt masked and engine idle | Preserves the buffers and prevents new association while the condition is uncertain |

### Failures exercised in the guest

The [activation test](../../../openwrt/gpon/vm/guest_activation.h) used 60 sessions with management channel failures. They are part of the 66 automatic entries into O5 observed in the full test.

| Group | Cases | Condition checked |
| --- | ---: | --- |
| Before queuing the confirmation | 25 | No confirmation queued and queue closed |
| After queuing the confirmation | 25 | Exactly one confirmation and queue closed |
| Third word of the response | 1 | Supervision deadline expired before transmission |
| After the open command | 4 | Queue that stayed closed, mismatched mask, configuration change or read error |
| Channel already active | 5 | TX binding change, shared reception failure, admission change, mismatched mask or read error |

The [virtual device](../../../openwrt/gpon/vm/fixture.c) also rejected an association without a reader, two mask commands that returned success with no effect and six inconclusive readings after a positive stop confirmation. These tests occur at other moments of the test. The final observation was `guard=blocked last=shutdown phase=0 trips=209` after a simulated transceiver shutdown failure.

### Memory retention

The [ring test](../../../openwrt/gpon/test_omcc_ring.c) exercised on the PC and on MIPS the same publication, readback and withdrawal routines as the driver. The numbers below apply to each architecture.

- 384 combinations of phase, expected mask and three observed fields, including omitted fields and invalid values.
- 33 withdrawal attempts without premature release, spread across publication failure, readback failure and completed publication.
- 128 individual alterations of the configuration bits and four omissions, including when the expected value was zero.
- 4,088 late completions detected between two ownership readings at the nine ring sizes from 8 to 2,048 positions.

The tests used local memory. The real order of accesses, the deadlines and memory coherence on the board still need measurement.


## Local validation

| Environment | Result |
| --- | --- |
| RAM image | Identical rebuild with `bash openwrt/build.sh --recheck`. MIPS kernel of 9,265,664 bytes, 459 entries in the initramfs and DTB of 9,511 bytes. The tree's compiler still emits the inherited `unit_address_vs_reg` warning in `/soc`. |
| PC | 246 tests in the full suite and 224 in the quick one, with cases in common. The additional tests include saturation of the protection, management and GTC counters. |
| Backlog | Six verifier tests passed. The check included the 20 CSV columns, the binding of the 29 items to the seven stages, the dependencies and the local links in the backlog. |
| Memory | Six C tests passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer on the PC, with read-only sources and isolated network. |
| PC and emulated MIPS | The [shared test](../../../openwrt/gpon/test_shared.py) checked the queues and the rings, 30 I²C route failures, 644 invalid profile application counts and the OMCI sequences of 13 and 42 requests. Each architecture tested 12 creation and removal orders and 20 expected rejections. |
| MIPS on isolated network | 38 Wi-Fi, GPON, VLAN and LuCI tests. The virtual bridge delivered 480 sequential frames and 1,920 in the pairwise tests and 4,800 with all senders active concurrently per run, with no copies to the PON. The AP's Ethernet pair represents the bridge. There was no radio measurement. |
| QEMU | The [test](../../../openwrt/gpon/test_vm.py) finished with `UF_ONU_VM_OK`. Reprocessing the log with the updated comparator reproduced exactly the traffic JSON and the recovery ZIP. |
| Kit | Two identical generations. After extraction, the 63 files, the manifest, the individual comparisons, the complete series and the kit examples were checked. The comparison with the previous series rejected the ZIP replacement. |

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
| Signal | 6 → 7 | 125 → 126 | 11 → 12 | 3.564 | 14.553 |
| Power | 8 → 9 | 126 → 127 | 151 → 152 | 5.655 | 19.776 |
| Isolation | 9 → 10 | 127 → 128 | 152 → 153 | 3.627 | 18.853 |
| Supervision deadline | 10 → 11 | 128 → 129 | 153 → 154 | 2.848 | 16.386 |

The intervals start at the failure request. Closing ends when the interface becomes inactive and resumption ends after the 1,472-byte UDP exchange. In each failure there was one pending TX data descriptor, one frame dropped without service and one residual IPv4 address. The new generation waited for the address to be removed.

### Traffic in the guest

The 11 rounds delivered 352 of 352 UDP echoes of 1,024 bytes. The test confirmed eight DHCP leases on VLAN 600, 14 DNS queries and IPv4 MTU of 1,500 bytes. In each direction, the guest transferred 32,768 bytes in the sequential TCP test and 26,624 UDP bytes and 131,072 TCP bytes in the simultaneous tests.

| Round | Interface | Session / generation | DNS | Echo p50 in ms | Echo p95 in ms | Simultaneous UDP per direction in Mbit/s | Simultaneous TCP per direction in Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0.060 | 0.181 | 55.525 | 72.255 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0.057 | 0.185 | 13.570 | 84.634 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0.055 | 0.157 | 85.070 | 115.958 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0.052 | 0.145 | 66.354 | 97.148 |
| 5 | `pon0` | 2 / 10 | 1 | 0.053 | 0.169 | 78.661 | 116.269 |
| 6 | `pon0.600` | 125 / 11 | 1 | 0.049 | 0.098 | 15.384 | 85.597 |
| 7 | `pon0.600` | 126 / 12 | 1 | 0.067 | 0.210 | 12.247 | 60.637 |
| 8 | `pon0.600` | 126 / 151 | 1 | 0.148 | 0.287 | 30.555 | 29.359 |
| 9 | `pon0.600` | 127 / 152 | 1 | 0.121 | 0.336 | 10.244 | 54.770 |
| 10 | `pon0.600` | 128 / 153 | 1 | 0.111 | 0.373 | 19.048 | 44.776 |
| 11 | `pon0.600` | 129 / 154 | 1 | 0.126 | 0.382 | 6.785 | 67.102 |

The times include virtual machine scheduling and the peer's response. They do not estimate the latency or capacity of the fiber.

### Virtual bridge resumption

The [isolated test](../../../openwrt/test_bridge.py) passed three times with the same image. The table shows the median of each time from the command to re-enable the interface. The simultaneous exchange ends when the test receives a frame of 1,514 bytes in each direction.

| Interface | Forwarding in ms | DHCP in ms | Simultaneous exchange in ms |
| --- | ---: | ---: | ---: |
| lan1 | 2.319 | 17.353 | 17.471 |
| lan2 | 4.220 | 25.534 | 25.599 |
| lan3 | 2.347 | 20.113 | 20.170 |
| lan4 | 4.509 | 22.323 | 22.378 |
| ap0 | 2.440 | 23.342 | 23.371 |

### Concurrent traffic during the drops

Each active interface sent 48 frames to **each one** of the others. A barrier synchronized the senders in four bursts. The test verified the bytes and the order per path, rejected extra copies and kept listening on `pon0` and on the disabled interface. It also checked the packet, byte, error and drop counters at both ends of each active virtual pair. The counters include other protocols, so they serve as a floor for packets and bytes. The exact count uses the test frames.

| State | Paths | Frames | Bytes per port and direction | 1st test in ms | 2º em ms | 3º em ms | Median in Mbit/s per port and direction |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Before the drops | 20 | 960 | 131,072 | 5.304 | 7.424 | 4.685 | 197.7 |
| lan1 down | 12 | 576 | 98,304 | 3.740 | 3.528 | 3.533 | 222.6 |
| lan2 down | 12 | 576 | 98,304 | 4.039 | 3.542 | 3.698 | 212.7 |
| lan3 down | 12 | 576 | 98,304 | 3.603 | 3.911 | 3.379 | 218.2 |
| lan4 down | 12 | 576 | 98,304 | 3.849 | 3.508 | 3.528 | 222.9 |
| ap0 down | 12 | 576 | 98,304 | 3.236 | 3.356 | 3.343 | 235.2 |
| After the resumptions | 20 | 960 | 131,072 | 6.155 | 5.444 | 4.889 | 192.6 |

Each run delivered 4,800 of 4,800 frames in seven windows of concurrent traffic, with 2,880 during the five drops. No test frame appeared on the wrong interface. The counters of the active ends indicated no new errors or drops. The AP's Ethernet pair took part in 1,920 of those frames. The previous per-pair and sequential tests remain separate from this count.

The rate uses the bytes after the 14-byte Ethernet header and the common interval up to the last reception. It includes PC scheduling, synchronization and processing in Python. It is a reference for repeating this virtual test. LAN negotiation, the board DMA and the radio remain unmeasured in this version.

### How to check without accessing the board

To repeat the virtual network test, use the [bridge procedure](../../../openwrt/README.md) with Bubblewrap and the local MIPS executable.

At the repository root, with both ZIP files present, run the following commands.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-6a1be235.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-6a1be235.zip --json
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --artefatos
```

## Artifacts

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` in this version's kit | 4134615 | `f6e136d2641e28eb201beeb6582e344bcdba5c0bd6222053a54dcb9e560da634` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-6a1be235.zip` | 4272407 | `72c8f0adc1d4da5f5282bee7d808be172b547b3c4b49f0780f7b0018b768dab6` |
| `artifacts/QEMU-6a1be235.zip` | 10966 | `5ef8d9bd88341d04cf1603f555a45d97ad923e0695ed718f9578899617e6a00e` |
| [gpon/exemplo-trafego.json](../../../openwrt/gpon/exemplo-trafego.json) | 19619 | `b2b9c3f420dbcac2a21404df7f98e325403b8ce6c2aea69d4e5cab0e541ad84b` |
| [gpon/exemplo-protecao.json](../../../openwrt/gpon/exemplo-protecao.json) | 3931 | `8393aa042d58bcd7a846b9ab4aa27c21cb13cdd6a57405c29fd620cef2b16c7c` |

The kernel notes have SHA-256 `05197969dfae5c1045fa4196b00d0a5c6b879300a126a1ab87cbc61f4cf5ae29`. The kit includes the traffic records and the fictitious protection example. The recoveries ZIP is separate.

## Coverage by item

The [29 items](../../planning/BACKLOG.md) remain open. Each row identifies the scope of the available evidence.

| ID | Result |
| --- | --- |
| [GPON-01](../../planning/BACKLOG.md#gpon-01) | PC · Diagnostic with a simulated adapter distinguished permission denied, port busy and missing tool. No real port was queried. |
| [GPON-02](../../planning/BACKLOG.md#gpon-02) | PC · The reader kept the invalid byte warning and the prompt in test data. |
| [GPON-03](../../planning/BACKLOG.md#gpon-03) | PC · Identical rebuild and CRC of the RAM load checked by simulation. |
| [GPON-04](../../planning/BACKLOG.md#gpon-04) | PC · 23 register regions, GMAC0 route to CPU 9, GPIO, radio and configuration without MTD checked in the image. |
| [GPON-05](../../planning/BACKLOG.md#gpon-05) | PC and emulated MIPS · Three simulated reads, eight selector combinations and LuCI texts checked. Boot change rejected. |
| [GPON-06](../../planning/BACKLOG.md#gpon-06) | Virtual LAN · Four LANs and the AP peer recovered DHCP and traffic. In each of the three tests, 480 sequential frames arrived, 1,920 in the per-pair tests and 4,800 of 4,800 with concurrent senders. |
| [GPON-07](../../planning/BACKLOG.md#gpon-07) | PC · Fictitious records before, in RAM and after the return compared. No physical reboot. |
| [GPON-08](../../planning/BACKLOG.md#gpon-08) | Local code · Parameters of the archived script identified in check_init.py. The physical revision remains unknown. |
| [GPON-09](../../planning/BACKLOG.md#gpon-09) | PC and QEMU · The comparator checked 30 fictitious protection events. The virtual controller blocked a new startup after uncertain shutdown. |
| [GPON-10](../../planning/BACKLOG.md#gpon-10) | PC and emulated MIPS · 30 invalid combinations of devices and properties rejected. QEMU · Four invalid I²C bindings, seven contentions for the segment and 24 invalid SMBus completions rejected. |
| [GPON-11](../../planning/BACKLOG.md#gpon-11) | PC and emulated MIPS · 644 invalid application counts rejected on each architecture. QEMU · Four partial applications stopped before the reread. |
| [GPON-12](../../planning/BACKLOG.md#gpon-12) | PC · Fictitious power levels with a maximum error of 0.3 dB in RX and 0.2 dB in TX. Limits and LOS checked. |
| [GPON-13](../../planning/BACKLOG.md#gpon-13) | QEMU · 24 failures after reset rejected before O2. Physical reference pending. |
| [GPON-14](../../planning/BACKLOG.md#gpon-14) | CPU simulation · Clock and reset sequence with artificial controls checked. |
| [GPON-15](../../planning/BACKLOG.md#gpon-15) | QEMU · LOS, LOF and LOM alarms and five interrupt route failures exercised. |
| [GPON-16](../../planning/BACKLOG.md#gpon-16) | PC and emulated MIPS · The 97 bit changes covered by the masks were detected. QEMU exercised mixed traffic, OMCI metadata and 1,980-byte RX. |
| [GPON-17](../../planning/BACKLOG.md#gpon-17) | PC and emulated MIPS · 384 state read combinations, 33 memory holds, 128 configuration alterations and 4,088 late completions on each architecture. QEMU · NAPI, IRQ and stop simulated. |
| [GPON-18](../../planning/BACKLOG.md#gpon-18) | QEMU · Four offers outside the profile, 76 queue read failures and three incorrect reservations rejected. PC and emulated MIPS · 19 withdrawal cases per architecture. |
| [GPON-19](../../planning/BACKLOG.md#gpon-19) | PC · The three fictitious routes in the queue file matched the table in the guest's C code. Real OLT profile pending. |
| [GPON-20](../../planning/BACKLOG.md#gpon-20) | PC · Record format tested with attenuation and the ability to measure bursts declared in fictitious data. |
| [GPON-21](../../planning/BACKLOG.md#gpon-21) | QEMU · 66 automatic entries into O5, including 60 management channel failure tests. |
| [GPON-22](../../planning/BACKLOG.md#gpon-22) | PC · Simulated request in O5, provider failure and handling without repetition tested. Real method undefined. |
| [GPON-23](../../planning/BACKLOG.md#gpon-23) | PC and emulated MIPS · The 13 and the 42 OMCI requests matched the C code. The 12 creation and withdrawal orders and the 20 expected rejections were checked per architecture. |
| [GPON-24](../../planning/BACKLOG.md#gpon-24) | PC and QEMU · Queue matching by generation, 45 GEM read failures rejected and eight virtual observations in clear mode checked. |
| [GPON-25](../../planning/BACKLOG.md#gpon-25) | QEMU · 352 of 352 UDP echoes and IPv4 MTU of 1,500 bytes. In the 11 rounds, each direction transferred 32,768 TCP bytes in sequence and 131,072 in the simultaneous test. |
| [GPON-26](../../planning/BACKLOG.md#gpon-26) | QEMU and emulated MIPS · Eight leases on VLAN 600 and 14 DNS queries with confirmed source and return interface. Old IPv4 blocked on pon0 and five VLANs. |
| [GPON-27](../../planning/BACKLOG.md#gpon-27) | QEMU · Four timed withdrawals and resumptions. Each resumption confirmed two OMCI requests and two responses. The bindings, the WAN and the counters matched the traffic rounds. |
| [GPON-28](../../planning/BACKLOG.md#gpon-28) | Isolated bridge · Per test, the AP peer took part in 192 frames in sequence, 768 per pair and 1,920 with concurrent senders. It recovered DHCP and traffic. Radio without a physical test. |
| [GPON-29](../../planning/BACKLOG.md#gpon-29) | PC · Kit of 63 files reproduced and checked. The local check cross-checked six artifacts. The 29 physical criteria remain open. |
